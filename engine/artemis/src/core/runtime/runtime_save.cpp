// Save-domain glue.
//
// Save/load domain: binary SaveData through an injected SaveStore.
#include "core/runtime/runtime_internal.h"
#include "core/runtime/runtime_save.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <cstring>
#include <limits>

#include "core/util/binary_stream.h"
#include "core/runtime/runtime_save_official.h"

#include "core/media/image.h"
#include "core/render/layer.h"
#include "core/render/text.h"

namespace oa::runtime {

namespace {
constexpr const char* kSavegFile = "saveg.dat";
constexpr const char* kSystemFile = "system.dat";
constexpr const char* kAutosaveFile = "autosave.dat";

/// 引擎自己的域存档（g./s. 两个变量域）。
///
/// **不能再用 system.dat / saveg.dat**：那两个名字是**官方引擎**的
/// （BOWX / BOWG 容器，原生 exe 写、原生 exe 读）。本引擎的 syssave() 曾经直接
/// 盖在上面——`preserve_official_original()`（`.official.bak`）就是这个破坏的
/// 补丁。名字一旦抢过来，玩家搬来的官方系统档（设置、全局进度、已读表）就没了。
/// 引擎改用自己的一组名字，两边互不覆盖。
///
/// 注意：游戏自己的 `sys` 表 / `gscr` 是另两个文件（iMel: conf.dat / global.dat，
/// 由游戏的 `syssave()` / `system_save()` 用 pluto 写），与这里无关。
constexpr const char* kSavegOaFile = "saveg.oa.dat";
constexpr const char* kSystemOaFile = "system.oa.dat";

/// 判断一份文档是不是 OASB 容器（本引擎的 pluto 与域文档都用它当壳）。
/// 只用于"这份旧文件我们不认识，别动它"的日志分支。
bool is_oasb_document(const std::string& doc) {
    return doc.size() >= 4 && oa::util::is_magic(
                                   reinterpret_cast<const uint8_t*>(doc.data()));
}

bool is_input_wait(const oa::runtime::Wait* w) {
    return w && (w->waiting_click() || !w->keys.empty());
}

/// Drop dangerous/Windows-only segments from the ini SAVEPATH.
std::string sanitize_segments(const std::string& raw) {
    if (raw.empty()) return "save";
    std::string normalized = raw;
    for (char& c : normalized)
        if (c == '\\') c = '/';
    std::vector<std::string> cleaned;
    size_t start = 0;
    while (start <= normalized.size()) {
        const size_t slash = normalized.find('/', start);
        const std::string seg = normalized.substr(
            start, slash == std::string::npos ? std::string::npos : slash - start);
        start = slash == std::string::npos ? normalized.size() + 1 : slash + 1;
        std::string t = seg;
        while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
        if (t.empty() || t == "." || t == ".." || t.back() == ':') continue;
        cleaned.push_back(t);
    }
    if (cleaned.empty()) return "save";
    std::string out;
    for (size_t i = 0; i < cleaned.size(); ++i) {
        if (i) out += '/';
        out += cleaned[i];
    }
    return out;
}

bool clean_rel_path(const std::string& file, std::string* out) {
    if (file.empty()) return false;
    std::string n = file;
    while (!n.empty() && n.front() == '/') n.erase(n.begin());
    for (char& c : n)
        if (c == '\\') c = '/';
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= n.size()) {
        const size_t slash = n.find('/', start);
        const std::string seg = n.substr(
            start, slash == std::string::npos ? std::string::npos : slash - start);
        start = slash == std::string::npos ? n.size() + 1 : slash + 1;
        if (seg.empty() || seg == ".") continue;
        if (seg == ".." || seg.find(':') != std::string::npos) return false;
        parts.push_back(seg);
    }
    if (parts.empty()) return false;
    std::string joined;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) joined += '/';
        joined += parts[i];
    }
    *out = joined;
    return true;
}
long long save_i64(const std::string& v, long long dflt) {
    if (v.empty()) return dflt;
    try {
        size_t used = 0;
        const long long r = std::stoll(v, &used);
        return used == v.size() ? r : dflt;
    } catch (...) {
        return dflt;
    }
}

} // namespace

std::string sanitize_savepath(const std::string& raw) { return sanitize_segments(raw); }

std::string GameRuntime::RuntimeState::qualify_save_file(const std::string& file) const {
    std::string clean;
    if (!clean_rel_path(file, &clean)) return std::string();
    if (save_.savepath_.empty() || clean == save_.savepath_ || clean.rfind(save_.savepath_ + "/", 0) == 0) {
        return clean;
    }
    return save_.savepath_ + "/" + clean;
}

bool GameRuntime::RuntimeState::save_file_exists(const std::string& file) const {
    const std::string path = qualify_save_file(file);
    if (path.empty() || !save_.save_store_) return false;
    return save_.save_store_->exists(path);
}

// ---------------------------------------------------------------------------
// System saves
//
// 名字归属（重构后）：
//   system.dat / saveg.dat       → 官方引擎（BOWX / BOWG）
//   conf.dat / global.dat        → 游戏（pluto）
//   system.oa.dat / saveg.oa.dat → 本引擎（g./s. 变量域的 OASB 文档）
//
// 读的一侧只保留一条**只读**迁移入口：没有自己的域文档时，把官方 BOWX/BOWG
// 导入到 g./s.（这是"官方存档能直接用"的读半边）。旧版本引擎留在
// system.dat / saveg.dat 上的 OASB 原样不动——见下面 OASB 分支。
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 既読行（already read）—— g.readlines
//
// 形は「1 脚本 1 行」のテキスト表：
//     <script>\t<line>,<line>,...\n
// 原版の BOWG も同じ形（脚本 → 既読行の集合）なので、意味はそのまま。
// 規模は 1 万行でも 100KB 程度で、ドメイン文書の 1 変数に収まる。
// ---------------------------------------------------------------------------
namespace {

std::string encode_read_lines(
    const std::map<std::string, std::set<uint32_t>>& lines) {
    std::string out;
    for (const auto& [script, rows] : lines) {
        if (script.empty() || rows.empty()) continue;
        out += script;
        out += '\t';
        bool first = true;
        for (const uint32_t row : rows) {
            if (!first) out += ',';
            out += std::to_string(row);
            first = false;
        }
        out += '\n';
    }
    return out;
}

std::map<std::string, std::set<uint32_t>> decode_read_lines(const std::string& text) {
    std::map<std::string, std::set<uint32_t>> out;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        const size_t end = nl == std::string::npos ? text.size() : nl;
        const std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0) continue;
        const std::string script = line.substr(0, tab);
        auto& rows = out[script];
        size_t p = tab + 1;
        while (p < line.size()) {
            const size_t comma = line.find(',', p);
            const size_t stop = comma == std::string::npos ? line.size() : comma;
            if (stop > p) {
                try {
                    rows.insert(static_cast<uint32_t>(std::stoul(line.substr(p, stop - p))));
                } catch (const std::exception&) {
                    // 壊れた 1 行は捨てる（表全体を失うよりまし）
                }
            }
            if (comma == std::string::npos) break;
            p = comma + 1;
        }
    }
    return out;
}

} // namespace

void GameRuntime::RuntimeState::load_read_state() {
    if (!interpreter_) return;
    const auto v = interpreter_->variables().get("g.readlines");
    if (!v || v->kind != oa::runtime::ValueKind::String) return;
    interpreter_->set_read_lines(decode_read_lines(v->str_val));
    std::fprintf(stderr, "[runtime] read-state: %zu script(s) loaded\n",
                 interpreter_->read_lines().size());
}

void GameRuntime::RuntimeState::save_read_state() {
    if (!interpreter_) return;
    interpreter_->set_variable(
        "g.readlines",
        oa::runtime::Value::make_string(encode_read_lines(interpreter_->read_lines())));
}

void GameRuntime::RuntimeState::sysload() {
    if (!save_.save_store_) return;
    struct Slot {
        bool is_global;
        const char* oa_file;
        const char* legacy_file;
    };
    for (const Slot& slot : {Slot{true, kSavegOaFile, kSavegFile},
                             Slot{false, kSystemOaFile, kSystemFile}}) {
        const std::string oa_path = qualify_save_file(slot.oa_file);
        if (oa_path.empty()) continue;
        // ① 自己的域文档（权威）。
        if (const auto bytes = save_.save_store_->read(oa_path)) {
            try {
                const auto map = oa::runtime::decode_domain_map(
                    std::string(bytes->begin(), bytes->end()));
                const std::string prefix = slot.is_global ? "g." : "s.";
                for (const auto& [k, v] : map) interpreter_->set_variable(prefix + k, v);
                std::fprintf(stderr, "[runtime] sysload %s (%zu entries)\n",
                             oa_path.c_str(), map.size());
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[runtime] sysload decode %s failed: %s\n",
                             oa_path.c_str(), e.what());
            }
            continue;
        }
        // ② 没有自己的文档：看一眼旧名字，只做**导入**，绝不回写。
        const std::string legacy = qualify_save_file(slot.legacy_file);
        if (legacy.empty()) continue;
        const auto bytes = save_.save_store_->read(legacy);
        if (!bytes) continue;
        const std::string doc(bytes->begin(), bytes->end());
        // 官方（原生引擎）的 BOW* 容器：另一个格式家族（runtime_save_official.h）。
        if (oa::runtime::is_official_save(doc)) {
            try {
                const auto off = oa::runtime::decode_official_save(doc);
                const auto stats = oa::runtime::import_official_variables(
                    off, [this](const std::string& name, oa::runtime::Value v) {
                        interpreter_->set_variable(name, v);
                    });
                std::fprintf(stderr,
                             "[runtime] sysload %s: official %s v%u -> %zu variable(s), "
                             "%zu host-path key(s) skipped, %zu Pluto table(s) converted\n",
                             legacy.c_str(), slot.is_global ? "BOWG" : "BOWX", off.version,
                             stats.applied, stats.skipped_host_path, stats.pluto_converted);
                if (stats.pluto_failed) {
                    std::fprintf(stderr,
                                 "[runtime] sysload %s: %zu official Pluto table(s) could not "
                                 "be converted (kept as raw bytes)\n",
                                 legacy.c_str(), stats.pluto_failed);
                }
                if (!off.read_lines.empty()) {
                    // 原版的既読表（BOWG 的 read_lines）直接并进本引擎的
                    // 已读表：官方存档里的"读过"进度不能丢。
                    interpreter_->merge_read_lines(off.read_lines);
                    std::fprintf(stderr,
                                 "[runtime] sysload %s: %zu script(s) / %zu read-line(s) "
                                 "merged into the read table\n",
                                 legacy.c_str(), off.read_lines.size(), stats.read_lines);
                }
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[runtime] sysload official decode %s failed: %s\n",
                             legacy.c_str(), e.what());
            }
            continue;
        }
        // 旧版本引擎写的 OASB（占据着这个文件名）不去动它：OASB 容器同时是
        // 本引擎 `pluto.persist` 的载体，仅凭魔数**分不出**"引擎的域文档"和
        // "游戏自己写的 sys 表"——搬错一边就是删玩家数据。旧域文档不导入，
        // 下一次 syssave 会用 *.oa.dat 重新建立；游戏的文件原样留在原地。
        if (is_oasb_document(doc)) {
            std::fprintf(stderr,
                         "[runtime] sysload: %s is an OASB document from an older build; "
                         "left untouched (the engine now writes %s)\n",
                         legacy.c_str(), oa_path.c_str());
            continue;
        }
    }
}

bool GameRuntime::RuntimeState::syssave() {
    // 契约（重构后）：system.dat / saveg.dat 归游戏与官方引擎，本引擎一个字节都不写。
    //
    // 引擎只把自己的 g./s. 域写进 system.oa.dat / saveg.oa.dat。
    // 游戏自己的 sys 表 / gscr（conf.dat、global.dat）由游戏的 system_save() 写；
    // 数据里 `[system_save]` 总是排在 `[save]` 前面，所以这里**不要**再调一次
    // 游戏的落盘函数——那会重复弹通知、重复写盘。
    if (!save_.save_store_ || !interpreter_) return false;
    save_read_state(); // 既読表 → g.readlines（global 域として落ちる）
    const auto& vars = interpreter_->variables();
    const std::map<std::string, oa::runtime::Value> global(vars.global.begin(),
                                                          vars.global.end());
    const std::map<std::string, oa::runtime::Value> system(vars.system.begin(),
                                                          vars.system.end());
    bool all_ok = true;
    const auto write_map = [&](const char* file, const std::map<std::string,
                                                                oa::runtime::Value>& m) {
        const std::string path = qualify_save_file(file);
        if (path.empty()) return;
        // Strip the domain prefix off each key.
        std::map<std::string, oa::runtime::Value> stripped;
        for (const auto& [k, v] : m) {
            // s.status.* 是每帧刷新的瞬态（skip/avoid 标志），不进档：
            // 下次启动由 sync_control_status 重新摊平。
            if (k.rfind("s.status.", 0) == 0) continue;
            stripped[k.size() > 2 ? k.substr(2) : k] = v;
        }
        const std::string doc = oa::runtime::encode_domain_map(stripped);
        const std::vector<uint8_t> bytes(doc.begin(), doc.end());
        // 诊断：路径/条目数只在 OA_SAVE_TRACE 下打印（正常启动不刷屏）。
        static const bool trace = std::getenv("OA_SAVE_TRACE") != nullptr;
        if (trace) {
            std::fprintf(stderr, "[runtime] syssave %s (%zu entries, %zu bytes)\n",
                         path.c_str(), stripped.size(), bytes.size());
        }
        if (!save_.save_store_->write(path, bytes)) {
            if (trace) std::fprintf(stderr, "[runtime] syssave %s FAILED\n", path.c_str());
            all_ok = false;
        }
    };
    write_map(kSavegOaFile, global);
    write_map(kSystemOaFile, system);
    return all_ok;
}

// ---------------------------------------------------------------------------
// Numbered saves / loads
// ---------------------------------------------------------------------------

namespace {

/// 有界 tag 队列排空的轮数上限（= 原静默 guard 128）。
constexpr size_t kTagDrainGuard = 128;

/// 层 id 合法性（A 面只存名字；恢复必须容忍"读档后该 id 不
/// 存在"，但**畸形 id 不许进 ensure_path**——那条路会物化空名/错名节点）。
/// 判据来自 Compositor::ensure_path 的前缀切分：id 自身或任一前缀为空 =
/// 物化出空名节点。空 id / 前导 '.' / 空段（".."）都命中；尾点（"a."）是
/// 合法的嵌套 id（ensure_path 对它有一致的解释），不拒。
bool layer_id_ok(const std::string& id) {
    if (id.empty()) return false;
    if (id.front() == '.') return false;
    if (id.find("..") != std::string::npos) return false;
    return true;
}

/// 宿主供帧层旧存档的保留命名空间
/// 前缀。**仅用于自检记录**（跨版本兼容当前不做，见 runtime_internal.h 的
/// 版本门契约）：不迁移、不改写 props，只在日志里点出来。
bool legacy_reserved_file(const std::string& file) {
    return file.rfind("__video_layer__:", 0) == 0 ||
           file.rfind("__emote_layer__:", 0) == 0;
}

/// Flatten a message layer's page into the one string the engine can re-issue:
/// Text/RubyBase units keep their bytes, a Newline unit becomes '\n' (push_text
/// splits it back into the same unit sequence).
void collect_text_snapshot(oa::runtime::PageState* data, const oa::render::TextEngine& text,
                           const oa::render::Compositor& scene) {
    data->has_text = true;
    const std::string active = text.active_layer_id();
    for (const auto& [id, mlp] : text.all_layers()) {
        const oa::render::MessageLayer& ml = *mlp;
        // 文本内容就存在节点上：节点没了 = 内容没了（[lydel] 之后不会有
        // 幽灵页）。
        if (scene.find(id) == nullptr) continue;
        std::string flat;
        for (const auto& u : ml.page) {
            if (u.kind == oa::render::PageUnit::Kind::Newline) flat.push_back('\n');
            else flat += u.data;
        }
        // 没有内容、又没有绘制盒的层（框架预建的槽位排版记录）不存。
        if (flat.empty() && !ml.positioned) continue;
        oa::runtime::TextLayerSnap s;
        s.id = id;
        s.active = (id == active);
        s.positioned = ml.positioned;
        s.layered = ml.layered ? 1 : 0;
        s.left = ml.left;
        s.top = ml.top;
        s.width = ml.width;
        s.height = ml.height;
        s.font = ml.font.raw;
        s.text = std::move(flat);
        s.revealed = ml.done;
        s.units_present = true;
        s.units.reserve(ml.page.size());
        for (const auto& u : ml.page) {
            oa::render::TextUnitSnap us;
            us.kind = int(u.kind);
            us.data = u.data;
            us.ruby_annotation = u.ruby_annotation;
            us.font = u.font.raw;
            s.units.push_back(std::move(us));
        }
        s.font_stack.reserve(ml.font_stack.size());
        for (const auto& f : ml.font_stack) s.font_stack.push_back(f.raw);
        s.page_font = ml.page_font;
        s.entire_x = ml.entire_x;
        s.entire_y = ml.entire_y;
        data->text_layers.push_back(std::move(s));
    }
}

/// Rebuild the message layers' pages and re-bind them to the restored scene.
/// The scene snapshot deliberately skips the engine message slots, so the
/// binding has to be re-made here exactly like the [chgmsg] handler does.
void restore_text_snapshot(oa::render::TextEngine* text, oa::render::Compositor* scene,
                           const oa::runtime::PageState& data) {
    if (!data.has_text || data.text_layers.empty()) return;
    text->clear_scene();
    std::string active;
    for (const auto& s : data.text_layers) {
        if (s.id.empty()) continue;
        if (s.units_present) {
            // 新档：逐段字体原样恢复（行内 [font] 字号/颜色不再丢）。
            text->restore_layer(s);
        } else {
            // 旧档只有展平文本 + 层当前字体：保持旧的恢复路径。
            std::map<std::string, std::string> font = s.font;
            if (s.positioned) {
                font["left"] = std::to_string(s.left);
                font["top"] = std::to_string(s.top);
                font["width"] = std::to_string(s.width);
                font["height"] = std::to_string(s.height);
            }
            text->switch_layer(s.id, /*stack=*/false,
                               s.layered >= 0 ? std::optional<int>(s.layered) : std::nullopt);
            if (!font.empty()) text->apply_font(font);
            if (!s.text.empty()) text->push_text(s.text);
            if (s.revealed) text->reveal_all();
        }
        const bool has_page = s.units_present ? !s.units.empty() : !s.text.empty();
        if (has_page) {
            // 恢复出来的这页是"存档时的样子"。框架的恢复流程随后会把当前页
            // 原样重打一遍（restoreText → mw_redraw → message_control），
            // push_text 是追加语义 —— 不拦一下就变成同一句出现两次。
            text->arm_reload_replace(s.id);
        }
        const oa::render::MessageLayer* ml = text->layer(s.id);
        const bool layered = ml && ml->layered;
        const std::string scene_id = scene->ensure_message_scene_node(s.id, layered);
        if (s.active) active = s.id;
    }
    if (!active.empty()) {
        text->switch_layer(active, /*stack=*/false, std::nullopt);
        scene->set_default_message_layer(active);
    }
}

void collect_scene_snapshot(oa::runtime::PageState* data, const oa::render::Compositor& scene) {
    data->has_scene = true;
    const oa::render::Layer& root = scene.root_props();
    data->root_props = root.props;
    for (const oa::render::Layer* l : scene.draw_order()) {
        oa::runtime::LayerSnap snap;
        snap.id = l->id;
        snap.props = l->props;
        for (const auto& [type, row] : l->event_handlers) {
            oa::runtime::LayerEventHandlerSnap h;
            h.type = type;
            h.enabled = row.enabled;
            h.penetration = row.penetration;
            h.handler = row.handler;
            h.file = row.file;
            h.label = row.label;
            h.call = row.call;
            h.params = row.params;
            h.filter_params = row.filter_params;
            snap.handlers.push_back(std::move(h));
        }
        data->layers.push_back(std::move(snap));
    }
}

/// 回顾表：脚本的 `backlog.iet` 通过 `get_backlog_size` / `backlog_tags`
/// 重建回顾页。
void collect_backlog_snapshot(oa::runtime::SaveData* data,
                              const oa::render::TextEngine& text) {
    data->has_backlog = true;
    data->backlog_write_mode = text.backlog_write_mode();
    data->backlog_allow = text.backlog_allow();
    data->backlog.clear();
    data->backlog.reserve(text.backlog_pages().size());
    for (const auto& page : text.backlog_pages()) {
        oa::runtime::BacklogPageSnap bp;
        bp.page_font = page.page_font;
        bp.tags.reserve(page.tags.size());
        for (const auto& t : page.tags) {
            oa::runtime::BacklogTagSnap ts;
            ts.kind = int(t.kind);
            ts.text = t.text;
            ts.font = t.font;
            ts.params = t.params;
            bp.tags.push_back(std::move(ts));
        }
        data->backlog.push_back(std::move(bp));
    }
}

void restore_backlog_snapshot(oa::render::TextEngine* text,
                              const oa::runtime::SaveData& data) {
    if (!data.has_backlog) return;
    std::vector<oa::render::BacklogPage> pages;
    pages.reserve(data.backlog.size());
    for (const auto& bp : data.backlog) {
        oa::render::BacklogPage page;
        page.page_font = bp.page_font;
        page.tags.reserve(bp.tags.size());
        for (const auto& ts : bp.tags) {
            oa::render::BacklogTag t;
            t.kind = oa::render::BacklogTag::Kind(ts.kind);
            t.text = ts.text;
            t.font = ts.font;
            t.params = ts.params;
            page.tags.push_back(std::move(t));
        }
        pages.push_back(std::move(page));
    }
    text->set_backlog_pages(std::move(pages));
    text->set_backlog_flags(data.backlog_write_mode, data.backlog_allow);
}

void collect_audio_snapshot(oa::runtime::PageState* data, const oa::media::AudioEngine& audio) {
    data->has_audio = true;
    const auto& st = audio.state();
    const auto snap_channel = [](const oa::media::SoundChannel& ch) {
        oa::runtime::AudioChannelSnap s;
        s.id = ch.id;
        s.file = ch.file;
        s.loop_play = ch.loop_play;
        s.gain = ch.raw_gain;
        s.pan = ch.raw_pan;
        s.skippable = ch.skippable;
        return s;
    };
    if (st.bgm_channel && st.bgm_channel->playing) {
        data->audio.bgm = snap_channel(*st.bgm_channel);
    }
    for (const auto& [id, ch] : st.se_channels) {
        (void)id;
        if (ch.playing) data->audio.se.push_back(snap_channel(ch));
    }
    for (const auto& [id, ch] : st.voice_channels) {
        (void)id;
        if (ch.playing) data->audio.voice.push_back(snap_channel(ch));
    }
    std::sort(data->audio.se.begin(), data->audio.se.end(),
              [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(data->audio.voice.begin(), data->audio.voice.end(),
              [](const auto& a, const auto& b) { return a.id < b.id; });
}

/// 场景快照恢复的显式处理统计（失效 id 跳过/重复 id 去重都必须
/// 有账可查；"缺失即物化"的入口 set_props 在这里一次都不用）。
struct SceneRestoreStats {
    size_t created = 0;
    size_t skipped_invalid = 0; // 畸形 id：不物化，跳过
    size_t skipped_dup = 0;     // 重复 id：首个生效，其余跳过（避免逐键合并）
};

SceneRestoreStats restore_scene_snapshot(oa::render::Compositor* scene,
                                        const oa::runtime::PageState& data,
                                        bool clear_scene = true,
                                        bool restore_handlers = true) {
    SceneRestoreStats st;
    if (!data.has_scene) return st;
    // Clear only the editable back tree: the displayed front tree keeps the
    // old screen as the load transition base until publish_front().
    if (clear_scene) scene->clear_editable_scene();
    if (!data.root_props.empty()) scene->set_root_props(data.root_props);
    std::set<std::string> seen;
    for (const auto& ls : data.layers) {
        // A 面数据里的 id 只当数据看：畸形 → 显式跳过 + 报告（不 ensure_path）。
        if (!layer_id_ok(ls.id)) {
            ++st.skipped_invalid;
            std::fprintf(stderr,
                         "[runtime] load: layer snapshot id '%s' is malformed; "
                         "skipped (no node materialized)\n",
                         ls.id.c_str());
            continue;
        }
        // 重复 id：collect_scene_snapshot 不会产出（draw_order 唯一），手写/损坏
        // 档可能有 ⇒ 首个生效（确定性），其余跳过并报告。
        if (!seen.insert(ls.id).second) {
            ++st.skipped_dup;
            std::fprintf(stderr,
                         "[runtime] load: duplicate layer snapshot id '%s'; "
                         "first occurrence wins, later one skipped\n",
                         ls.id.c_str());
            continue;
        }
        if (scene->find(ls.id)) {
            // merge 模式（onLoad 之后）：保留队列 tag/框架新建的层，只把
            // 快照里的属性盖回去（消息窗边框、已读图标、dock 按钮状态）。
            //
            // **显隐不盖**：快照是在存档/读档界面里取的，那一刻 UI 会把
            // 消息窗容器（1.80）显式隐藏（msg_hide），而框架的 onLoad 会
            // 按页面状态重建窗口并把它显回来。把快照里的 visible=0 盖回去
            // 就等于读档后整条消息窗/按钮栏永久消失（t13 的 auto/skip/
            // 紧急回避全部点不到）。显隐以 onLoad 重建的结果为准。
            std::map<std::string, std::string> props = ls.props;
            props.erase("visible");
            scene->set_props(ls.id, props);
        } else {
            scene->create(ls.id, ls.props);
        }
        ++st.created;
        if (!restore_handlers) continue;
        for (const auto& h : ls.handlers) {
            oa::render::LayerEventHandler row;
            row.enabled = h.enabled;
            row.penetration = h.penetration;
            row.handler = h.handler;
            row.file = h.file;
            row.label = h.label;
            row.call = h.call;
            row.params = h.params;
            row.filter_params = h.filter_params;
            scene->restore_event_handler_row(ls.id, h.type, std::move(row));
        }
    }
    return st;
}

void restore_audio_snapshot(oa::media::AudioEngine* audio, const oa::runtime::AudioSnap& snap) {
    audio->stop_all_sounds();
    if (snap.bgm) {
        oa::media::BgmConfig cfg;
        cfg.loop_play = snap.bgm->loop_play;
        cfg.gain = snap.bgm->gain;
        cfg.pan = snap.bgm->pan;
        audio->play_bgm(snap.bgm->file, cfg);
        if (snap.bgm->loop_play) {
            if (auto loop_file = oa::media::ab_loop_file(snap.bgm->file)) {
                if (audio->state().bgm_channel) {
                    audio->state().bgm_channel->loop_file = std::move(loop_file);
                }
            }
        }
    }
    for (const auto& se : snap.se) {
        oa::media::SeConfig cfg;
        cfg.loop_play = se.loop_play;
        cfg.gain = se.gain;
        cfg.pan = se.pan;
        cfg.skippable = se.skippable;
        audio->play_se(se.id, se.file, cfg);
    }
    for (const auto& v : snap.voice) {
        oa::media::SeConfig cfg;
        cfg.loop_play = v.loop_play;
        cfg.gain = v.gain;
        cfg.pan = v.pan;
        cfg.skippable = v.skippable;
        audio->play_voice(v.id, v.file, cfg);
    }
}

} // namespace

bool GameRuntime::RuntimeState::save_game_to(const std::string& file,
                                            const oa::runtime::SaveOrigin* origin) {
    if (!save_.save_store_ || !interpreter_) return false;

    // 1) 框架的 onSave（iMel `setOnSave` / FPM·t13 `store`）先跑：这是框架
    //    **声明自己还要写什么**的唯一入口（iMel 写 g.latestsave、FPM 把
    //    lua.scr/qjb/log 落进变量）。它排下的 tag 留在队列里，等这一条
    //    `[save]` 回到脚本流后按原顺序执行 —— 不能在这里 drain（会在
    //    run() 内部重入解释器）。
    std::vector<oa::runtime::Instruction> pending = interpreter_->take_tag_queue();
    (void)interpreter_->fire_event("onSave", {{"file", file}});
    interpreter_->restore_tag_queue(std::move(pending));

    oa::runtime::SaveData data;
    if (std::getenv("OA_SAVE_TRACE") && origin) {
        std::fprintf(stderr, "[runtime] save origin: %s:%zu (%zu caller frame(s))\n",
                     origin->script.c_str(), origin->line, origin->call_stack.size());
        for (const auto& [fs, fl] : origin->call_stack)
            std::fprintf(stderr, "[runtime]   origin caller: %s:%zu\n", fs.c_str(), fl);
    }
    // 2) 位置与变量取自**同一时刻**：保存瞬间的脚本执行现场 + 当刻变量。
    //    - 脚本/框架发起的存档（origin）：现场 = 触发 [save] 的执行点；
    //    - 宿主停驻存档（origin 为空）：当前脚本位置 + 调用栈。
    //    读档恢复这个现场后让脚本自己续跑：框架的 UI 收尾、按键恢复、
    //    窗口重画都是脚本流程的一部分，引擎不按脚本名判断游戏语义。
    if (origin && !origin->script.empty()) {
        data.current_script = origin->script;
        data.current_line = origin->line;
        data.call_stack = origin->call_stack;
    } else if (const std::string* cur = interpreter_->current_script()) {
        data.current_script = *cur;
        data.current_line = interpreter_->current_line();
        for (const auto& f : interpreter_->call_stack())
            data.call_stack.emplace_back(f.script, f.return_line);
    }
    data.local_variables = interpreter_->variables().local;
    data.temp_variables = interpreter_->variables().temp;

    // 停驻栈：页面等待活在 runtime 侧（不解释器行号），存档要带上当前层与
    // `[call]` 压住的外层；读档帧弹回剧情帧时由它恢复那一页的等待，而不是
    // 从停驻指令的下一行继续跑（会跳过页尾的分页/清页）。
    const auto snap_wait = [](const oa::runtime::Wait& w,
                              const std::vector<oa::runtime::Instruction>& tail) {
        SaveWaitSnap s;
        s.present = true;
        s.accept_click = w.accept_click;
        s.accept_decide = w.accept_decide;
        s.accept_auto = w.accept_auto;
        s.timer_ms = w.timer_ms;
        s.keys = w.keys;
        s.on_reveal_done = w.on_reveal_done;
        s.reveal_clear = w.reveal_clear;
        s.ends_exskip = w.ends_exskip;
        s.stage = int(w.stage);
        s.target = w.target;
        s.tween_ids = w.tween_ids;
        s.se_time_ms = w.se_time_ms ? int64_t(*w.se_time_ms) : -1;
        s.script_owned = w.script_owned;
        s.owner_script = w.owner_script;
        s.owner_line = w.owner_line;
        s.tail.reserve(tail.size());
        for (const auto& ins : tail) {
            SaveInstrSnap is;
            is.tag = ins.tag;
            is.params = ins.params;
            is.line = ins.line;
            is.origin_script = ins.origin_script;
            s.tail.push_back(std::move(is));
        }
        return s;
    };
    const auto snap_park = [&](const ParkContext& pc) {
        SaveParkSnap p;
        if (pc.wait) p.wait = snap_wait(*pc.wait, pc.tail);
        p.pending.reserve(pc.pending.size());
        for (const auto& pw : pc.pending) p.pending.push_back(snap_wait(pw.wait, pw.tail));
        p.pending_custom = pc.pending_custom;
        p.pending_sync_tweens = pc.pending_sync_tweens;
        return p;
    };
    data.park = snap_park(park_);
    data.park_stack.reserve(park_stack_.size());
    for (const auto& pc : park_stack_) data.park_stack.push_back(snap_park(pc));

    // 3) 画面/文本/音频 = 官方 BOWS 的字段 26/24/25/29（存档格式的一部分，
    //    读档时原样交还；不是"页快照"）。
    collect_scene_snapshot(&data, scene());
    collect_text_snapshot(&data, text(), scene());
    collect_audio_snapshot(&data, media_.audio_);
    collect_backlog_snapshot(&data, text());

    if (std::getenv("OA_SAVE_TRACE")) {
        std::fprintf(stderr,
                     "[runtime] save data: scene=%d layers=%zu text=%d textlayers=%zu "
                     "vars=%zu temp=%zu @ %s:%zu\n",
                     int(data.has_scene), data.layers.size(), int(data.has_text),
                     data.text_layers.size(), data.local_variables.size(),
                     data.temp_variables.size(), data.current_script.c_str(),
                     data.current_line);
        if (const auto* w = current_wait())
            std::fprintf(stderr, "[runtime] save wait owner=%s:%zu click=%d\n",
                         w->owner_script.c_str(), w->owner_line, int(w->waiting_click()));
        for (size_t i = 0; i < park_stack_.size(); ++i) {
            const auto& pc = park_stack_[i];
            if (!pc.wait) continue;
            std::fprintf(stderr,
                         "[runtime] save park_stack[%zu] owner=%s:%zu click=%d tail=%zu\n",
                         i, pc.wait->owner_script.c_str(), pc.wait->owner_line,
                         int(pc.wait->waiting_click()), pc.tail.size());
        }
        std::fprintf(stderr, "[runtime] save stable=%s:%zu\n",
                     interpreter_->stable_script().c_str(), interpreter_->stable_line());
        if (const oa::runtime::Script* sc = interpreter_->get_script(data.current_script)) {
            if (data.current_line < sc->instructions.size()) {
                const auto& ins = sc->instructions[data.current_line];
                std::fprintf(stderr, "[runtime] save resume instruction: src=%zu tag=%s\n",
                             ins.line, ins.tag.c_str());
            }
        }
        for (const auto& [fs, fl] : data.call_stack)
            std::fprintf(stderr, "[runtime] save frame: %s:%zu\n", fs.c_str(), fl);
    }
    const std::string doc = data.encode();
    const std::string path = qualify_save_file(file);
    if (path.empty()) {
        std::fprintf(stderr, "[runtime] save: illegal file name '%s'\n", file.c_str());
        return false;
    }
    if (!save_.save_store_->write(path, std::vector<uint8_t>(doc.begin(), doc.end()))) {
        std::fprintf(stderr, "[runtime] save: write failed: %s\n", path.c_str());
        return false;
    }
    std::fprintf(stderr, "[runtime] saved %s (%zu local vars, script %s:%zu)\n",
                 path.c_str(), data.local_variables.size(), data.current_script.c_str(),
                 data.current_line);
    return true;
}

// Load hardening: clear list / atomic failure / self-check / bounded drain.

size_t GameRuntime::RuntimeState::reset_ephemeral_on_load() {
    // [C] ephemeral clear list. Must stay aligned with reset_domains();
    // scene clears before the B-preserve input registry write-back.
    // Keep: interpreter tag queue, host pending_events_, script config rows.
    size_t cleared = 0;
    const auto clr = [&cleared] { ++cleared; };

    // ---- 媒体面（资源态：播放器/解码通道/宿主供帧绑定）----
    media_.audio_.stop_all_sounds(); clr();
    if (media_.media_players_) { media_.media_players_->stop_all(); clr(); }
    media_.video_.stop_all_videos(); clr();
    media_.emote_layers_.clear(); clr();
    media_.emote_view_cache_.clear();
    clear_emote_file_cache();
    media_.pending_emote_methods_.clear(); clr();

    // ---- 文本 / 场景容器 ----
    text().clear_scene(); clr();
    // Editable back tree only: the displayed front scene stays as the load
    // transition base and is replaced when the restored scene is published.
    scene().clear_editable_scene(); clr();
    drop_pending_tween_cancels(); clr();
    transition().clear(); clr();
    pointer_.hovered_.clear(); pointer_.drag_layer_.clear(); clr();
    reset_park_contexts(); clr();
    save_.screenshot_.valid = false; clr();
    renderer_.stop_all_delete();
    park_.wait.reset(); clr();
    park_.tail.clear(); clr();
    park_.pending.clear(); clr();
    park_.pending_custom.clear(); clr();
    park_.pending_sync_tweens.clear(); clr();
    save_.autosaved_current_wait_ = false;
    save_.autosave_last_seq_ = 0;

    // ---- 控制域（模式闩；配置面 [* allow] 属 ② 保留，不在此）----
    control_.skip_active_ = false; clr();
    control_.skip_enabled_ = false; clr();
    // exskip only drops the flag: end_debug_skip() would replay a quickjump
    // and overwrite the restored position.
    control_.exskip_active_ = false; clr();
    control_.control_skip_pressed_ = false; clr();
    control_.control_skip_blocked_ = false; clr();
    control_.last_control_skip_effective_ = false; clr();
    control_.automode_ = false; clr();
    control_.automode_syncse_.clear(); clr();
    control_.hide_active_ = false; clr();
    control_.hide_snapshot_.clear(); clr();
    control_.script_status_ = 0; clr();
    control_.active_wait_icon_.clear(); clr();

    // ---- 指针 / 按键瞬时态（[C]；每 tick 由 FrameInput 重算的派生量）----
    input_state_.clear_script_state(); clr();

    // Keep: script config rows, physical pointer mirror, exit latch,
    // host pending_events_, interpreter tag queue (see docs/RUNTIME_STATE.md).
    return cleared;
}

bool GameRuntime::RuntimeState::preflight_load_position(const oa::runtime::SaveData& data,
                                                       std::string* why) {
    if (!interpreter_) {
        if (why) *why = "no interpreter";
        return false;
    }
    // 空 current_script = "未定位"（合法：只有变量/场景的档）。
    if (data.current_script.empty()) return true;
    std::string err;
    if (!interpreter_->try_load_script(data.current_script, &err)) {
        if (why) *why = "script '" + data.current_script + "' unavailable: " + err;
        return false;
    }
    const oa::runtime::Script* s = interpreter_->get_script(data.current_script);
    if (s && data.current_line >= s->instructions.size()) {
        // Out-of-range line = script-completed (defined); report only.
        std::fprintf(stderr,
                     "[runtime] load: preflight: current_line %zu is beyond script '%s' "
                     "end (%zu instructions); the position resolves to script-completed\n",
                     data.current_line, data.current_script.c_str(), s->instructions.size());
    }
    return true;
}

size_t GameRuntime::RuntimeState::self_check_save_data(const oa::runtime::SaveData& data) const {
    // Log-only tolerance for bad A-side data; returns the issue count.
    size_t issues = 0;
    std::set<std::string> ids;
    for (const auto& ls : data.layers) {
        if (!layer_id_ok(ls.id)) {
            ++issues;
            std::fprintf(stderr,
                         "[runtime] load: self-check: layer id '%s' is malformed "
                         "(empty id / leading '.' / empty path segment); it will be "
                         "skipped, no node materialized\n",
                         ls.id.c_str());
            continue;
        }
        if (!ids.insert(ls.id).second) {
            ++issues;
            std::fprintf(stderr,
                         "[runtime] load: self-check: duplicate layer id '%s'; the first "
                         "occurrence wins\n",
                         ls.id.c_str());
        }
        const auto fit = ls.props.find("file");
        if (fit != ls.props.end() && legacy_reserved_file(fit->second)) {
            // 旧存档形态（宿主供帧层的保留命名空间）。跨版本兼容不做
            // ⇒ **只记录不改写**（不迁移、不剥前缀）。
            ++issues;
            std::fprintf(stderr,
                         "[runtime] load: self-check: legacy reserved file prop on layer "
                         "'%s' (legacy save form); kept verbatim — cross-version "
                         "migration is out of scope\n",
                         ls.id.c_str());
        }
    }
    if (!data.has_scene) {
        ++issues;
        std::fprintf(stderr,
                     "[runtime] load: self-check: save has no scene snapshot; the scene "
                     "is cleared and only script/Lua state is restored\n");
    } else if (data.layers.empty()) {
        ++issues;
        std::fprintf(stderr,
                     "[runtime] load: self-check: empty scene snapshot (0 layers)\n");
    }
    if (data.has_audio && data.audio.empty()) {
        ++issues;
        std::fprintf(stderr, "[runtime] load: self-check: empty audio snapshot\n");
    }
    if (data.current_script.empty() && !data.call_stack.empty()) {
        ++issues;
        std::fprintf(stderr,
                     "[runtime] load: self-check: %zu call-stack frame(s) with an empty "
                     "current script\n",
                     data.call_stack.size());
    }
    for (const auto& [script, line] : data.call_stack) {
        (void)line;
        if (script.empty()) {
            ++issues;
            std::fprintf(stderr,
                         "[runtime] load: self-check: call-stack frame with an empty "
                         "script name (frame is kept verbatim)\n");
            break;
        }
    }
    const auto check_ch = [&issues](const oa::runtime::AudioChannelSnap& c, const char* kind) {
        if (c.file.empty()) {
            ++issues;
            std::fprintf(stderr,
                         "[runtime] load: self-check: %s channel '%s' has an empty file; "
                         "replay will be a no-op\n",
                         kind, c.id.c_str());
        }
    };
    if (data.has_audio) {
        if (data.audio.bgm) check_ch(*data.audio.bgm, "bgm");
        for (const auto& c : data.audio.se) check_ch(c, "se");
        for (const auto& c : data.audio.voice) check_ch(c, "voice");
    }
    return issues;
}

size_t GameRuntime::RuntimeState::drain_tag_queue_bounded(const char* phase) {
    size_t rounds = 0;
    while (interpreter_->has_queued_tags() && rounds < kTagDrainGuard) {
        (void)interpreter_->run_queued();
        ++rounds;
    }
    if (interpreter_->has_queued_tags()) {
        // 旧实现是 `guard++ < 128` 的静默截断：超限时剩下的 tag 直接留到下一
        // tick（甚至被后续清场带走）。现在截断**可观测**（日志 + 计数）。
        ++tag_drain_truncations_;
        std::fprintf(stderr,
                     "[runtime] %s: tag queue drain hit the %zu-round guard; %zu tag(s) "
                     "still queued (they run on the next drain round)\n",
                     phase, kTagDrainGuard, interpreter_->queued_tag_count());
    }
    return rounds;
}

LoadResult GameRuntime::RuntimeState::load_game(const std::string& file, int64_t trans_type) {
    // 失败语义：**原子**。位置预检在任何清场之前完成；任一失败
    // ⇒ 运行时状态不被改动，调用方按 LoadResult 分支（不再"只打日志"）。
    if (!save_.save_store_ || !interpreter_) {
        std::fprintf(stderr, "[runtime] load: no save store / interpreter; load unavailable\n");
        return LoadResult::MissingFile;
    }
    const std::string path = qualify_save_file(file);
    const auto bytes = path.empty() ? std::optional<std::vector<uint8_t>>() : save_.save_store_->read(path);
    if (!bytes) {
        std::fprintf(stderr, "[runtime] load: missing save file: %s\n", path.c_str());
        return LoadResult::MissingFile;
    }
    oa::runtime::SaveData data;
    try {
        data = oa::runtime::SaveData::decode(std::string(bytes->begin(), bytes->end()));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[runtime] load: corrupt save %s: %s\n", path.c_str(), e.what());
        return LoadResult::Corrupt;
    }
    // ① A 面自检（只 log 不 throw）。
    load_self_check_issues_ += self_check_save_data(data);
    // 位置预检：**必须先于任何清场**（否则 = 场景已清、快照已灌、位置失败的
    // 半恢复）。
    {
        std::string why;
        if (!preflight_load_position(data, &why)) {
            std::fprintf(stderr,
                         "[runtime] load: position preflight failed (%s); runtime state "
                         "unchanged\n",
                         why.c_str());
            return LoadResult::PositionUnavailable;
        }
    }

    // ② 桶特判保留的现场：全局输入注册表必须在清场
    // 之前取，场景快照恢复之后回写（顺序契约 1）。诊断：在飞动画（冻结语义，
    // 见文件头"在飞动画契约"）在清场里连同节点消亡，只记不重放。
    const auto live_input = scene().input_handlers();
    const bool had_tweens = scene().has_tweens();
    const bool had_anime = scene().has_anime();

    // [C] 桶读档清场（逐项见 reset_ephemeral_on_load）。
    const size_t cleared = reset_ephemeral_on_load();
    // 回顾表不属于"打开着的 UI"，是读过的剧情行：整份还原（含
    // writebacklog 开关，否则读档后新页不再入表，回顾页永远停在旧内容）。
    restore_backlog_snapshot(&text(), data);
    // 场景/文本快照 = 保存瞬间的画面。先把场景与 handler 装回来，读档前
    // 排下的 tag（② 桶保留）和 onLoad 才能作用在恢复后的场景上。
    SceneRestoreStats rst = restore_scene_snapshot(
        &scene(), data, /*clear_scene=*/true, /*restore_handlers=*/true);
    for (const auto& [k, row] : live_input) {
        scene().restore_input_row(k.first, k.second, row);
    }

    // 变量：local 与 temp 都是保存现场的一部分，整域还原；g./s. 是当前
    // 会话的全局/系统域（各有独立存档），不动。
    interpreter_->variables().local.clear();
    interpreter_->variables().temp.clear();
    for (const auto& [k, v] : data.local_variables) {
        interpreter_->set_variable(k, v);
    }
    for (const auto& [k, v] : data.temp_variables) {
        interpreter_->set_variable(k, v);
    }
    std::vector<oa::runtime::CallFrame> stack;
    for (const auto& [script, line] : data.call_stack) {
        oa::runtime::CallFrame f;
        f.script = script;
        f.return_line = line;
        stack.push_back(std::move(f));
    }
    try {
        interpreter_->restore_position(data.current_script, data.current_line, stack);
    } catch (const std::exception& e) {        // 预检已保证脚本可载入 ⇒ 这里只在引擎内部不一致（如内存故障）时到达。
        // 不静默：明确报错 + 返回可判定的失败码（此时状态 = 已清场并已按快照
        // 恢复，没有第二个可回滚的现场，文档里逐字写明）。
        std::fprintf(stderr,
                     "[runtime] load: position restore failed AFTER a successful preflight "
                     "(%s); scene is the restored snapshot but the position is unset\n",
                     e.what());
        return LoadResult::PositionUnavailable;
    }
    static const bool loaddbg = std::getenv("OA_LOADDBG") != nullptr;
    if (loaddbg) {
        std::fprintf(stderr, "[loaddbg] after restore_position: %s:%zu queued=%zu\n",
                     interpreter_->current_script() ? interpreter_->current_script()->c_str() : "",
                     interpreter_->current_line(), interpreter_->queued_tag_count());
    }

    // 停驻栈：外层页面等待随 `[return]` 弹帧由 pop_park_context 交还。
    {
        const auto restore_tail = [](const std::vector<SaveInstrSnap>& src) {
            std::vector<oa::runtime::Instruction> out;
            out.reserve(src.size());
            for (const auto& s : src) {
                oa::runtime::Instruction ins;
                ins.tag = s.tag;
                ins.params = s.params;
                ins.line = s.line;
                ins.origin_script = s.origin_script;
                out.push_back(std::move(ins));
            }
            return out;
        };
        const auto restore_wait = [](const SaveWaitSnap& s)
            -> std::optional<oa::runtime::Wait> {
            if (!s.present) return std::nullopt;
            oa::runtime::Wait w;
            w.accept_click = s.accept_click;
            w.accept_decide = s.accept_decide;
            w.accept_auto = s.accept_auto;
            w.timer_ms = s.timer_ms;
            w.keys = s.keys;
            w.on_reveal_done = s.on_reveal_done;
            w.reveal_clear = s.reveal_clear;
            w.ends_exskip = s.ends_exskip;
            w.stage = oa::runtime::Wait::Stage(s.stage);
            w.target = s.target;
            w.tween_ids = s.tween_ids;
            if (s.se_time_ms >= 0) w.se_time_ms = uint64_t(s.se_time_ms);
            w.script_owned = s.script_owned;
            w.owner_script = s.owner_script;
            w.owner_line = s.owner_line;
            return w;
        };
        const auto restore_park = [&](const SaveParkSnap& p) {
            ParkContext pc;
            if (auto w = restore_wait(p.wait)) {
                pc.wait = std::move(*w);
                pc.tail = restore_tail(p.wait.tail);
            }
            for (const auto& ps : p.pending) {
                if (auto w = restore_wait(ps)) {
                    ParkedWait pw;
                    pw.wait = std::move(*w);
                    pw.tail = restore_tail(ps.tail);
                    pc.pending.push_back(std::move(pw));
                }
            }
            pc.pending_custom = p.pending_custom;
            pc.pending_sync_tweens = p.pending_sync_tweens;
            return pc;
        };
        const auto arm_restored = [this](oa::runtime::Wait& w) {
            w.seq = ++wait_seq_;
            w.armed_tick = tick_count_;
            w.auto_elapsed_ms = 0;
            w.restored = true;
            if (w.timer_ms >= 0) w.deadline_ms = now_ms_ + uint64_t(w.timer_ms);
        };
        park_ = restore_park(data.park);
        if (park_.wait) arm_restored(*park_.wait);
        park_stack_.clear();
        for (const auto& ps : data.park_stack) {
            park_stack_.push_back(restore_park(ps));
            auto& outer = park_stack_.back();
            // 外层等待在弹帧时由 pop_park_context 重新武装；计时停驻的
            // 截止时间要按当前时钟重算，不能用上个会话的绝对时刻。
            if (outer.wait && outer.wait->timer_ms >= 0)
                outer.wait->deadline_ms = now_ms_ + uint64_t(outer.wait->timer_ms);
        }
    }

    // 框架注册的 onLoad（`e:setEventHandler{onLoad=...}`）：恢复它自己的
    // 持久状态（变量→Lua 表、窗口重建）。名字由 e:setEventHandler 声明，
    // 引擎不硬编码 handler 名。
    {
        const bool fired = interpreter_->fire_event("onLoad", {{"file", file}});
        if (std::getenv("OA_LOADDBG"))
            std::fprintf(stderr, "[loaddbg] onLoad handler fired=%d\n", int(fired));
    }
    // tag 队列不清（② 特判保留）——这里排空的是"读档链自己排的" tag，
    // 顺序契约 2：Lua onLoad → 队列排空 → 引擎音频快照。有界排空可观测。
    (void)drain_tag_queue_bounded("load");
    // 文本快照在 onLoad 之后安装：onLoad 可能重建/清空消息层，而存档瞬间
    // 玩家看到的文本面必须原样回来。
    restore_text_snapshot(&text(), &scene(), data);
    if (const std::string restored_active = text().active_layer_id(); !restored_active.empty()) {
        interpreter_->set_variable("s.current_message_layer",
                                   oa::runtime::Value::make_string(restored_active));
    }
    renderer_.request_repaint();

    if (data.has_audio) restore_audio_snapshot(&media_.audio_, data.audio);
    sync_system_audio_volumes();

    // [load type=..] runs one transition after the restore (type 0 instant).
    if (trans_type == 1 || trans_type == 2) {
        std::map<std::string, std::string> params;
        params["type"] = std::to_string(trans_type);
        params["input"] = "1";
        transition_begin(params);
    } else {
        // No load transition: publish the restored back tree immediately.
        publish_layers();
    }
    std::fprintf(stderr,
                 "[runtime] loaded %s (script %s:%zu; cleared %zu ephemeral slot(s), "
                 "restored %zu layer(s)%s%s, in-flight tween=%d anime=%d dropped)\n",
                 path.c_str(), data.current_script.c_str(), data.current_line, cleared,
                 rst.created,
                 rst.skipped_invalid ? " + skipped-invalid" : "",
                 rst.skipped_dup ? " + skipped-duplicate" : "",
                 had_tweens ? 1 : 0, had_anime ? 1 : 0);
    if (rst.skipped_invalid || rst.skipped_dup) {
        std::fprintf(stderr,
                     "[runtime] load: %zu malformed and %zu duplicate layer snapshot(s) "
                     "were skipped (explicit handling; no ghost nodes)\n",
                     rst.skipped_invalid, rst.skipped_dup);
    }
    return LoadResult::Ok;
}

bool GameRuntime::RuntimeState::load_game_from(const std::string& file, int64_t trans_type) {
    return load_game(file, trans_type) == LoadResult::Ok;
}

// ---------------------------------------------------------------------------
// Event dispatch
// ---------------------------------------------------------------------------

void GameRuntime::RuntimeState::dispatch_save_events() {
    if (pending_events_.empty()) return;
    // Iterate an entry snapshot: load/onLoad may push new events. New events
    // stay at the queue tail for the next dispatch round.
    std::deque<oa::runtime::Event> in;
    in.swap(pending_events_);
    std::deque<oa::runtime::Event> keep;
    for (const auto& e : in) {
        const bool is_save =
            e.tag == "save" || e.tag == "load" || e.tag == "syssave" ||
            e.tag == "autosave" || e.tag == "takess" || e.tag == "savess" ||
            e.tag == "file";
        if (!is_save) {
            keep.push_back(e);
            continue;
        }
        handle_save_tag(e);
    }
    for (auto& e : pending_events_) keep.push_back(std::move(e));
    pending_events_.swap(keep);
}

void GameRuntime::RuntimeState::handle_save_tag(const oa::runtime::Event& e) {
    auto get = [&e](const char* k) -> std::string {
        const auto it = e.params.find(k);
        return it == e.params.end() ? std::string() : it->second;
    };
    if (e.tag == "save") {
        const std::string file = get("file");
        if (file.empty()) {
            (void)syssave(); // no-file [save] == syssave
        } else {
            (void)save_game_to(file, e.save_origin.get());
        }
        return;
    }
    if (e.tag == "syssave") {
        (void)syssave();
        return;
    }
    if (e.tag == "load") {
        const std::string file = get("file");
        int64_t type = -1; // none
        const std::string t = get("type");
        if (!t.empty()) {
            try {
                type = std::stoll(t);
            } catch (...) {
                type = -1;
            }
        }
        if (file.empty()) {
            std::fprintf(stderr, "[runtime] load: empty file ignored\n");
            return;
        }
        // 读档结果是可判定的，调用方**必须**分支处理（旧实现
        // ignore 返回值 ⇒ 预检/损坏失败时只有一行日志，界面以为已经读档）。
        switch (load_game(file, type)) {
            case LoadResult::Ok:
                break;
            case LoadResult::MissingFile:
                std::fprintf(stderr, "[runtime] load: FAILED (file missing); state unchanged\n");
                break;
            case LoadResult::Corrupt:
                std::fprintf(stderr, "[runtime] load: FAILED (corrupt/unsupported save); "
                                     "state unchanged\n");
                break;
            case LoadResult::PositionUnavailable:
                std::fprintf(stderr, "[runtime] load: FAILED (position unavailable); "
                                     "no half-restore\n");
                break;
        }
        return;
    }
    if (e.tag == "autosave") {
        const std::string allow = get("allow");
        save_.autosave_allow_ = allow.empty() ? 1 : int(save_i64(allow, 1));
        return;
    }
    if (e.tag == "takess") {
        // [takess]：把玩家此刻看到的画面存下来给缩略图用。
        //
        // 直接读渲染器的 stage 内容 —— 那就是**上一帧已经呈现出来**的画面，
        // 也正是玩家看到的画面。不需要"记 pending、等本帧画完再抓"。
        capture_screenshot();
        return;
    }
    if (e.tag == "savess") {
        handle_save_screenshot(get("file"), get("width"), get("height"));
        return;
    }
    if (e.tag == "file") {
        handle_file_operation(e.params);
        return;
    }
}

void GameRuntime::RuntimeState::handle_file_operation(const std::map<std::string, std::string>& params) {
    auto get = [&params](const char* k) -> std::string {
        const auto it = params.find(k);
        return it == params.end() ? std::string() : it->second;
    };
    const std::string command = get("command");
    if (command == "delete") {
        const std::string path = qualify_save_file(get("target"));
        if (!path.empty() && save_.save_store_) save_.save_store_->remove(path);
        return;
    }
    if (command == "copy" || command == "move") {
        const std::string src = qualify_save_file(get("src"));
        const std::string dst = qualify_save_file(get("dst"));
        if (!src.empty() && !dst.empty() && save_.save_store_) {
            if (auto data = save_.save_store_->read(src)) {
                if (save_.save_store_->write(dst, *data)) {
                    if (command == "move") save_.save_store_->remove(src);
                }
            }
        }
    }
}

namespace {
/// 可分离双线性重采样（Triangle 的实用等价：两遍一维线性插值；
/// imageops FilterType::Triangle，）。dims 相等时原样拷贝。
std::vector<uint8_t> resize_rgba(const uint8_t* src, uint32_t sw, uint32_t sh,
                                 uint32_t dw, uint32_t dh) {
    std::vector<uint8_t> out(size_t(dw) * dh * 4);
    if (sw == dw && sh == dh) {
        std::memcpy(out.data(), src, out.size());
        return out;
    }
    // Horizontal pass into tmp (dw x sh).
    std::vector<uint8_t> tmp(size_t(dw) * sh * 4);
    for (uint32_t y = 0; y < sh; ++y) {
        const uint8_t* row = src + size_t(y) * sw * 4;
        for (uint32_t x = 0; x < dw; ++x) {
            const double fx = (double(x) + 0.5) * double(sw) / double(dw) - 0.5;
            double sx = fx < 0 ? 0 : fx;
            if (sx > sw - 1) sx = sw - 1;
            const uint32_t x0 = uint32_t(sx);
            const uint32_t x1 = x0 + 1 < sw ? x0 + 1 : x0;
            const double t = sx - x0;
            uint8_t* d = tmp.data() + (size_t(y) * dw + x) * 4;
            for (int c = 0; c < 4; ++c) {
                const double v = row[x0 * 4 + c] * (1.0 - t) + row[x1 * 4 + c] * t;
                d[c] = uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v + 0.5));
            }
        }
    }
    // Vertical pass.
    for (uint32_t y = 0; y < dh; ++y) {
        const double fy = (double(y) + 0.5) * double(sh) / double(dh) - 0.5;
        double sy = fy < 0 ? 0 : fy;
        if (sy > sh - 1) sy = sh - 1;
        const uint32_t y0 = uint32_t(sy);
        const uint32_t y1 = y0 + 1 < sh ? y0 + 1 : y0;
        const double t = sy - y0;
        for (uint32_t x = 0; x < dw; ++x) {
            uint8_t* d = out.data() + (size_t(y) * dw + x) * 4;
            const uint8_t* p0 = tmp.data() + (size_t(y0) * dw + x) * 4;
            const uint8_t* p1 = tmp.data() + (size_t(y1) * dw + x) * 4;
            for (int c = 0; c < 4; ++c) {
                const double v = p0[c] * (1.0 - t) + p1[c] * t;
                d[c] = uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v + 0.5));
            }
        }
    }
    return out;
}
} // namespace

void GameRuntime::RuntimeState::capture_screenshot() {
    save_.screenshot_.valid = false;
    if (!save_.capture_fn_) return;
    uint32_t w = 0, h = 0;
    if (auto rgba = save_.capture_fn_(&w, &h)) {
        save_.screenshot_.valid = !rgba->empty() && w > 0 && h > 0 &&
                            rgba->size() == size_t(w) * h * 4;
        save_.screenshot_.w = w;
        save_.screenshot_.h = h;
        save_.screenshot_.rgba = save_.screenshot_.valid ? std::move(*rgba) : std::vector<uint8_t>();
    }
}

void GameRuntime::RuntimeState::handle_save_screenshot(const std::string& file, const std::string& width,
                                         const std::string& height) {
    if (file.empty()) return;
    // Target size from the [savess] params; falls back to the captured frame
    // size, then the placeholder size.
    uint32_t w = 320;
    uint32_t h = 180;
    if (save_.screenshot_.valid && save_.screenshot_.w > 0) w = save_.screenshot_.w;
    if (save_.screenshot_.valid && save_.screenshot_.h > 0) h = save_.screenshot_.h;
    if (!width.empty()) {
        try {
            const long v = std::stol(width);
            if (v > 0) w = uint32_t(v);
        } catch (...) {
        }
    }
    if (!height.empty()) {
        try {
            const long v = std::stol(height);
            if (v > 0) h = uint32_t(v);
        } catch (...) {
        }
    }
    std::vector<uint8_t> rgba;
    if (save_.screenshot_.valid && !save_.screenshot_.rgba.empty()) {
        rgba = resize_rgba(save_.screenshot_.rgba.data(), save_.screenshot_.w, save_.screenshot_.h, w, h);
    } else {
        // Deterministic placeholder: slate background with a border.
        rgba.assign(size_t(w) * h * 4, 0x2A);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t i = (size_t(y) * w + x) * 4;
                if (y == 0 || y == h - 1 || x == 0 || x == w - 1) {
                    rgba[i] = rgba[i + 1] = rgba[i + 2] = uint8_t('o');
                }
                rgba[i + 3] = 255;
            }
        }
    }
    std::string name = file;
    const bool has_png = name.size() > 4 && name.rfind(".png") == name.size() - 4;
    if (!has_png) name += ".png";
    const std::vector<uint8_t> png = oa::media::encode_png(w, h, rgba);
    if (png.empty()) return;
    const std::string path = qualify_save_file(name);
    if (path.empty() || !save_.save_store_) return;
    if (!save_.save_store_->write(path, png)) return;
    // 缩略图是**原地覆盖**写的（同名文件换内容）：层按文件名缓存贴图，覆盖后
    // 框架重建缩略图层也会命中旧图。让渲染器按新文件重新上传（层 file 键不带
    // 扩展名）。
    std::string asset = path;
    if (asset.size() > 4 && asset.rfind(".png") == asset.size() - 4)
        asset.resize(asset.size() - 4);
    renderer_.forget_asset(asset);
}

void GameRuntime::RuntimeState::maybe_autosave_for_wait() {
    // Park identity is a monotonic sequence, not a value signature: two
    // consecutive pages ending in an identical [click]/[@] are distinct parks
    // and must each get their autosave.
    const uint64_t seq = park_.wait ? park_.wait->seq : 0;
    if (seq != save_.autosave_last_seq_) {
        save_.autosave_last_seq_ = seq;
        save_.autosaved_current_wait_ = false;
    }
    // `[autosave allow]` 的既有语义：只有 2 = 引擎自动存档。iMel 的每页
    // allow=1 是"允许框架自己的 *オートセーブ 在场景点落盘"，不是让引擎
    // 在每个内部停驻都写一份（那会把 macro.iet 的每次 [stop] 都存成档）。
    if (save_.autosave_allow_ == 2 && is_input_wait(park_.wait ? &*park_.wait : nullptr) &&
        !save_.autosaved_current_wait_ && save_.save_store_ && save_.save_store_->persistent()) {
        save_.autosaved_current_wait_ = true;
        (void)save_game_to(kAutosaveFile);
    }
}

} // namespace oa::runtime

// ---------------------------------------------------------------------------
// Save format implementation: the
// binary codec for SaveData / sys-domain documents.
// ---------------------------------------------------------------------------

namespace oa::runtime {

namespace {

using oa::util::FormatError;
using oa::util::Reader;
using oa::util::Writer;

// Payload field names.
constexpr const char* kLocalVars = "local_variables";
constexpr const char* kTempVars = "temp_variables";
constexpr const char* kCurrentScript = "current_script";
constexpr const char* kCurrentLine = "current_line";
constexpr const char* kCallStack = "call_stack";
constexpr const char* kScript = "script";
constexpr const char* kReturnLine = "return_line";
constexpr const char* kScene = "scene";
constexpr const char* kRootProps = "root_props";
constexpr const char* kLayers = "layers";
constexpr const char* kId = "id";
constexpr const char* kProps = "props";
constexpr const char* kHandlers = "handlers";
constexpr const char* kType = "type";
constexpr const char* kEnabled = "enabled";
constexpr const char* kPenetration = "penetration";
constexpr const char* kHandler = "handler";
constexpr const char* kFile = "file";
constexpr const char* kLabel = "label";
constexpr const char* kCall = "call";
constexpr const char* kParams = "params";
constexpr const char* kFilterParams = "filter_params";
constexpr const char* kAudio = "audio";
constexpr const char* kBgm = "bgm";
constexpr const char* kSe = "se";
constexpr const char* kVoice = "voice";
constexpr const char* kLoopPlay = "loop_play";
constexpr const char* kGain = "gain";
constexpr const char* kPan = "pan";
constexpr const char* kSkippable = "skippable";
constexpr const char* kText = "text";
constexpr const char* kTextLayers = "text_layers";
constexpr const char* kBacklog = "backlog";
constexpr const char* kBacklogWrite = "backlog_write";
constexpr const char* kBacklogAllow = "backlog_allow";
constexpr const char* kBacklogPages = "pages";
constexpr const char* kPageFont = "page_font";
constexpr const char* kTags = "tags";
constexpr const char* kKind = "kind";
constexpr const char* kActive = "active";
constexpr const char* kPositioned = "positioned";
constexpr const char* kLayered = "layered";
constexpr const char* kFont = "font";
constexpr const char* kFontStack = "font_stack";
constexpr const char* kUnits = "units";
constexpr const char* kRubyAnnotation = "ruby";
constexpr const char* kEntireX = "entire_x";
constexpr const char* kEntireY = "entire_y";
constexpr const char* kPark = "park";
constexpr const char* kParkStack = "park_stack";
constexpr const char* kWait = "wait";
constexpr const char* kPresent = "present";
constexpr const char* kAcceptClick = "accept_click";
constexpr const char* kAcceptDecide = "accept_decide";
constexpr const char* kAcceptAuto = "accept_auto";
constexpr const char* kTimerMs = "timer_ms";
constexpr const char* kKeys = "keys";
constexpr const char* kOnRevealDone = "on_reveal_done";
constexpr const char* kRevealClear = "reveal_clear";
constexpr const char* kEndsExskip = "ends_exskip";
constexpr const char* kStage = "stage";
constexpr const char* kTarget = "target";
constexpr const char* kTweenIds = "tween_ids";
constexpr const char* kSeTimeMs = "se_time_ms";
constexpr const char* kScriptOwned = "script_owned";
constexpr const char* kOwnerScript = "owner_script";
constexpr const char* kOwnerLine = "owner_line";
constexpr const char* kTail = "tail";
constexpr const char* kPending = "pending";
constexpr const char* kPendingCustom = "pending_custom";
constexpr const char* kPendingSyncTweens = "pending_sync_tweens";
constexpr const char* kTag = "tag";
constexpr const char* kLine = "line";
constexpr const char* kOriginScript = "origin_script";
constexpr const char* kBox = "box";
constexpr const char* kRevealed = "revealed";

/// Version gate: newer → FormatError; older → defaults (no migration).
void check_version(const Reader& r) {
    if (r.version() > uint32_t(kSaveFormatVersion)) {
        throw FormatError("save format version " + std::to_string(r.version()) +
                          " newer than supported " +
                          std::to_string(kSaveFormatVersion));
    }
}

// ---------------------------------------------------------------------------
// runtime::Value <-> binary tags (nil/bool/int/float64/string only; the raw
// tags exist at the stream level for future binary carriers).
// ---------------------------------------------------------------------------
void write_value(Writer& w, const oa::runtime::Value& v) {
    switch (v.kind) {
        case oa::runtime::ValueKind::Int:
            w.i64(v.int_val);
            break;
        case oa::runtime::ValueKind::Float:
            w.f64(v.float_val);
            break;
        case oa::runtime::ValueKind::String:
            w.str(v.str_val);
            break;
        case oa::runtime::ValueKind::Bool:
            w.boolean(v.bool_val);
            break;
        case oa::runtime::ValueKind::Null:
        default:
            w.nil();
            break;
    }
}

oa::runtime::Value read_value(Reader& r) {
    const uint8_t t = r.peek_tag();
    if (t == oa::util::kTagNil) {
        (void)r.u8();
        return oa::runtime::Value::make_null();
    }
    if (t == oa::util::kTagTrue) {
        (void)r.u8();
        return oa::runtime::Value::make_bool(true);
    }
    if (t == oa::util::kTagFalse) {
        (void)r.u8();
        return oa::runtime::Value::make_bool(false);
    }
    if (Reader::is_int_tag(t)) return oa::runtime::Value::make_int(r.i64());
    if ((t >= 0xa0 && t <= 0xbf) || t == oa::util::kTagStr8 ||
        t == oa::util::kTagStr16 || t == oa::util::kTagStr32) {
        return oa::runtime::Value::make_string(r.str());
    }
    if (t == oa::util::kTagFloat32 || t == oa::util::kTagFloat64) {
        return oa::runtime::Value::make_float(r.f64());
    }
    throw FormatError("unsupported tag in variable value position");
}

// ---------------------------------------------------------------------------
// String maps (layer props / root props / handler params).
// ---------------------------------------------------------------------------
void write_str_map(Writer& w, const std::map<std::string, std::string>& m) {
    w.map_begin(m.size());
    for (const auto& [k, v] : m) {
        w.str(k);
        w.str(v);
    }
}

std::map<std::string, std::string> read_str_map(Reader& r) {
    std::map<std::string, std::string> out;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string k = r.str();
        out[k] = r.str();
    }
    return out;
}

// ---------------------------------------------------------------------------
// Audio snapshot.
// ---------------------------------------------------------------------------
void write_channel(Writer& w, const AudioChannelSnap& c) {
    w.map_begin(6);
    w.str(kId);
    w.str(c.id);
    w.str(kFile);
    w.str(c.file);
    w.str(kLoopPlay);
    w.boolean(c.loop_play);
    w.str(kGain);
    w.i64(c.gain);
    w.str(kPan);
    w.i64(c.pan);
    w.str(kSkippable);
    w.boolean(c.skippable);
}

AudioChannelSnap read_channel(Reader& r) {
    AudioChannelSnap c;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kId) {
            c.id = r.str();
        } else if (key == kFile) {
            c.file = r.str();
        } else if (key == kLoopPlay) {
            c.loop_play = r.boolean();
        } else if (key == kGain) {
            const int64_t v = r.i64();
            if (v < std::numeric_limits<int32_t>::min() ||
                v > std::numeric_limits<int32_t>::max())
                throw FormatError("channel gain out of int32 range");
            c.gain = int32_t(v);
        } else if (key == kPan) {
            const int64_t v = r.i64();
            if (v < std::numeric_limits<int32_t>::min() ||
                v > std::numeric_limits<int32_t>::max())
                throw FormatError("channel pan out of int32 range");
            c.pan = int32_t(v);
        } else if (key == kSkippable) {
            c.skippable = r.boolean();
        } else {
            r.skip_value();
        }
    }
    return c;
}

void write_channels(Writer& w, const char* key,
                    const std::vector<AudioChannelSnap>& v) {
    w.str(key);
    w.array_begin(v.size());
    for (const auto& c : v) write_channel(w, c);
}

std::vector<AudioChannelSnap> read_channels(Reader& r) {
    std::vector<AudioChannelSnap> out;
    const size_t n = r.array_items();
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out.push_back(read_channel(r));
    return out;
}

void write_audio(Writer& w, const AudioSnap& a) {
    w.map_begin((a.bgm ? 1 : 0) + 2);
    if (a.bgm) {
        w.str(kBgm);
        write_channel(w, *a.bgm);
    }
    write_channels(w, kSe, a.se);
    write_channels(w, kVoice, a.voice);
}

AudioSnap read_audio(Reader& r) {
    AudioSnap a;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kBgm) {
            a.bgm = read_channel(r);
        } else if (key == kSe) {
            a.se = read_channels(r);
        } else if (key == kVoice) {
            a.voice = read_channels(r);
        } else {
            r.skip_value();
        }
    }
    return a;
}

// ---------------------------------------------------------------------------
// Layer event handlers + layer snapshot.
// ---------------------------------------------------------------------------
void write_handler(Writer& w, const LayerEventHandlerSnap& h) {
    w.map_begin(9);
    w.str(kType);
    w.str(h.type);
    w.str(kEnabled);
    w.boolean(h.enabled);
    w.str(kPenetration);
    w.boolean(h.penetration);
    w.str(kHandler);
    w.str(h.handler);
    w.str(kFile);
    w.str(h.file);
    w.str(kLabel);
    w.str(h.label);
    w.str(kCall);
    w.boolean(h.call);
    w.str(kParams);
    write_str_map(w, h.params);
    w.str(kFilterParams);
    write_str_map(w, h.filter_params);
}

LayerEventHandlerSnap read_handler(Reader& r) {
    LayerEventHandlerSnap h;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kType) {
            h.type = r.str();
        } else if (key == kEnabled) {
            h.enabled = r.boolean();
        } else if (key == kPenetration) {
            h.penetration = r.boolean();
        } else if (key == kHandler) {
            h.handler = r.str();
        } else if (key == kFile) {
            h.file = r.str();
        } else if (key == kLabel) {
            h.label = r.str();
        } else if (key == kCall) {
            h.call = r.boolean();
        } else if (key == kParams) {
            h.params = read_str_map(r);
        } else if (key == kFilterParams) {
            h.filter_params = read_str_map(r);
        } else {
            r.skip_value();
        }
    }
    return h;
}

void write_text_layer(Writer& w, const TextLayerSnap& ts) {
    w.map_begin(ts.layered >= 0 ? 13 : 12);
    w.str(kId);
    w.str(ts.id);
    w.str(kActive);
    w.boolean(ts.active);
    w.str(kPositioned);
    w.boolean(ts.positioned);
    w.str(kRevealed);
    w.boolean(ts.revealed);
    if (ts.layered >= 0) {
        w.str(kLayered);
        w.i64(ts.layered);
    }
    w.str(kBox);
    w.map_begin(4);
    w.str("left");
    w.f64(ts.left);
    w.str("top");
    w.f64(ts.top);
    w.str("width");
    w.f64(ts.width);
    w.str("height");
    w.f64(ts.height);
    w.str(kFont);
    write_str_map(w, ts.font);
    w.str(kText);
    w.str(ts.text);
    // 逐段字体（新档）：旧引擎读档会 skip 掉未知键；旧档没有这些键，
    // 读侧 units_present=false 走旧的展平文本恢复路径。
    w.str(kUnits);
    w.array_begin(ts.units.size());
    for (const auto& u : ts.units) {
        w.map_begin(4);
        w.str(kKind);
        w.i64(u.kind);
        w.str(kText);
        w.str(u.data);
        w.str(kRubyAnnotation);
        w.str(u.ruby_annotation);
        w.str(kFont);
        write_str_map(w, u.font);
    }
    w.str(kFontStack);
    w.array_begin(ts.font_stack.size());
    for (const auto& f : ts.font_stack) write_str_map(w, f);
    w.str(kPageFont);
    write_str_map(w, ts.page_font);
    w.str(kEntireX);
    w.f64(ts.entire_x);
    w.str(kEntireY);
    w.f64(ts.entire_y);
}

void write_layer(Writer& w, const LayerSnap& ls) {    w.map_begin(ls.handlers.empty() ? 2 : 3);
    w.str(kId);
    w.str(ls.id);
    w.str(kProps);
    write_str_map(w, ls.props);
    if (!ls.handlers.empty()) {
        w.str(kHandlers);
        w.array_begin(ls.handlers.size());
        for (const auto& h : ls.handlers) write_handler(w, h);
    }
}

TextLayerSnap read_text_layer(Reader& r) {
    TextLayerSnap ts;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kId) {
            ts.id = r.str();
        } else if (key == kActive) {
            ts.active = r.boolean();
        } else if (key == kPositioned) {
            ts.positioned = r.boolean();
        } else if (key == kLayered) {
            ts.layered = int(r.i64());
        } else if (key == kRevealed) {
            ts.revealed = r.boolean();
        } else if (key == kBox) {
            const size_t bn = r.map_entries();
            for (size_t j = 0; j < bn; ++j) {
                const std::string bkey = r.str();
                if (bkey == "left") ts.left = r.f64();
                else if (bkey == "top") ts.top = r.f64();
                else if (bkey == "width") ts.width = r.f64();
                else if (bkey == "height") ts.height = r.f64();
                else r.skip_value();
            }
        } else if (key == kFont) {
            ts.font = read_str_map(r);
        } else if (key == kText) {
            ts.text = r.str();
        } else if (key == kUnits) {
            ts.units_present = true;
            const size_t un = r.array_items();
            ts.units.reserve(un);
            for (size_t i = 0; i < un; ++i) {
                oa::render::TextUnitSnap us;
                const size_t mn = r.map_entries();
                for (size_t j = 0; j < mn; ++j) {
                    const std::string ukey = r.str();
                    if (ukey == kKind) us.kind = int(r.i64());
                    else if (ukey == kText) us.data = r.str();
                    else if (ukey == kRubyAnnotation) us.ruby_annotation = r.str();
                    else if (ukey == kFont) us.font = read_str_map(r);
                    else r.skip_value();
                }
                ts.units.push_back(std::move(us));
            }
        } else if (key == kFontStack) {
            const size_t n = r.array_items();
            ts.font_stack.reserve(n);
            for (size_t i = 0; i < n; ++i) ts.font_stack.push_back(read_str_map(r));
        } else if (key == kPageFont) {
            ts.page_font = read_str_map(r);
        } else if (key == kEntireX) {
            ts.entire_x = r.f64();
        } else if (key == kEntireY) {
            ts.entire_y = r.f64();
        } else {
            r.skip_value();
        }
    }
    return ts;
}

LayerSnap read_layer(Reader& r);

void write_backlog_page(Writer& w, const BacklogPageSnap& bp) {
    // 回顾页只存**重放命令**（print/font/rt…）。画面与脚本锚点属于框架
    // 自己的载体（backlog_N.dat / log.stack / blj），引擎不复制一份。
    w.map_begin(2);
    w.str(kPageFont);
    write_str_map(w, bp.page_font);
    w.str(kTags);
    w.array_begin(bp.tags.size());
    for (const auto& t : bp.tags) {
        w.map_begin(4);
        w.str(kKind);
        w.i64(t.kind);
        w.str(kText);
        w.str(t.text);
        w.str(kFont);
        write_str_map(w, t.font);
        w.str(kParams);
        write_str_map(w, t.params);
    }
}

BacklogPageSnap read_backlog_page(Reader& r) {
    BacklogPageSnap bp;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kPageFont) {
            bp.page_font = read_str_map(r);
        } else if (key == kTags) {
            const size_t tn = r.array_items();
            bp.tags.reserve(tn);
            for (size_t j = 0; j < tn; ++j) {
                BacklogTagSnap t;
                const size_t mn = r.map_entries();
                for (size_t k = 0; k < mn; ++k) {
                    const std::string tk = r.str();
                    if (tk == kKind) t.kind = int(r.i64());
                    else if (tk == kText) t.text = r.str();
                    else if (tk == kFont) t.font = read_str_map(r);
                    else if (tk == kParams) t.params = read_str_map(r);
                    else r.skip_value();
                }
                bp.tags.push_back(std::move(t));
            }
        } else {
            // 旧档的 script/line/call_stack/visual：跳过，不迁移。
            r.skip_value();
        }
    }
    return bp;
}

LayerSnap read_layer(Reader& r) {
    LayerSnap ls;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kId) {
            ls.id = r.str();
        } else if (key == kProps) {
            ls.props = read_str_map(r);
        } else if (key == kHandlers) {
            const size_t hn = r.array_items();
            ls.handlers.reserve(hn);
            for (size_t j = 0; j < hn; ++j) ls.handlers.push_back(read_handler(r));
        } else {
            r.skip_value();
        }
    }
    return ls;
}

void write_park_instr(Writer& w, const SaveInstrSnap& ins) {
    w.map_begin(4);
    w.str(kTag);
    w.str(ins.tag);
    w.str(kParams);
    write_str_map(w, ins.params);
    w.str(kLine);
    w.i64(int64_t(ins.line));
    w.str(kOriginScript);
    w.str(ins.origin_script);
}

SaveInstrSnap read_park_instr(Reader& r) {
    SaveInstrSnap ins;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kTag) {
            ins.tag = r.str();
        } else if (key == kParams) {
            ins.params = read_str_map(r);
        } else if (key == kLine) {
            const int64_t line = r.i64();
            ins.line = line > 0 ? size_t(line) : 0;
        } else if (key == kOriginScript) {
            ins.origin_script = r.str();
        } else {
            r.skip_value();
        }
    }
    return ins;
}

void write_wait_snap(Writer& w, const SaveWaitSnap& s) {
    w.map_begin(17);
    w.str(kPresent);
    w.boolean(s.present);
    w.str(kAcceptClick);
    w.boolean(s.accept_click);
    w.str(kAcceptDecide);
    w.boolean(s.accept_decide);
    w.str(kAcceptAuto);
    w.boolean(s.accept_auto);
    w.str(kTimerMs);
    w.i64(s.timer_ms);
    w.str(kKeys);
    w.array_begin(s.keys.size());
    for (const int k : s.keys) w.i64(k);
    w.str(kOnRevealDone);
    w.boolean(s.on_reveal_done);
    w.str(kRevealClear);
    w.boolean(s.reveal_clear);
    w.str(kEndsExskip);
    w.boolean(s.ends_exskip);
    w.str(kStage);
    w.i64(s.stage);
    w.str(kTarget);
    w.str(s.target);
    w.str(kTweenIds);
    w.array_begin(s.tween_ids.size());
    for (const auto& id : s.tween_ids) w.str(id);
    w.str(kSeTimeMs);
    w.i64(s.se_time_ms);
    w.str(kScriptOwned);
    w.boolean(s.script_owned);
    w.str(kOwnerScript);
    w.str(s.owner_script);
    w.str(kOwnerLine);
    w.i64(int64_t(s.owner_line));
    w.str(kTail);
    w.array_begin(s.tail.size());
    for (const auto& ins : s.tail) write_park_instr(w, ins);
}

SaveWaitSnap read_wait_snap(Reader& r) {
    SaveWaitSnap s;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kPresent) {
            s.present = r.boolean();
        } else if (key == kAcceptClick) {
            s.accept_click = r.boolean();
        } else if (key == kAcceptDecide) {
            s.accept_decide = r.boolean();
        } else if (key == kAcceptAuto) {
            s.accept_auto = r.boolean();
        } else if (key == kTimerMs) {
            s.timer_ms = r.i64();
        } else if (key == kKeys) {
            const size_t kn = r.array_items();
            s.keys.reserve(kn);
            for (size_t j = 0; j < kn; ++j) s.keys.push_back(int(r.i64()));
        } else if (key == kOnRevealDone) {
            s.on_reveal_done = r.boolean();
        } else if (key == kRevealClear) {
            s.reveal_clear = r.boolean();
        } else if (key == kEndsExskip) {
            s.ends_exskip = r.boolean();
        } else if (key == kStage) {
            s.stage = int(r.i64());
        } else if (key == kTarget) {
            s.target = r.str();
        } else if (key == kTweenIds) {
            const size_t tn = r.array_items();
            s.tween_ids.reserve(tn);
            for (size_t j = 0; j < tn; ++j) s.tween_ids.push_back(r.str());
        } else if (key == kSeTimeMs) {
            s.se_time_ms = r.i64();
        } else if (key == kScriptOwned) {
            s.script_owned = r.boolean();
        } else if (key == kOwnerScript) {
            s.owner_script = r.str();
        } else if (key == kOwnerLine) {
            const int64_t line = r.i64();
            s.owner_line = line > 0 ? size_t(line) : 0;
        } else if (key == kTail) {
            const size_t tn = r.array_items();
            s.tail.reserve(tn);
            for (size_t j = 0; j < tn; ++j) s.tail.push_back(read_park_instr(r));
        } else {
            r.skip_value();
        }
    }
    return s;
}

void write_park_snap(Writer& w, const SaveParkSnap& p) {
    w.map_begin(4);
    w.str(kWait);
    write_wait_snap(w, p.wait);
    w.str(kPending);
    w.array_begin(p.pending.size());
    for (const auto& ps : p.pending) write_wait_snap(w, ps);
    w.str(kPendingCustom);
    w.str(p.pending_custom);
    w.str(kPendingSyncTweens);
    w.array_begin(p.pending_sync_tweens.size());
    for (const auto& id : p.pending_sync_tweens) w.str(id);
}

SaveParkSnap read_park_snap(Reader& r) {
    SaveParkSnap p;
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kWait) {
            p.wait = read_wait_snap(r);
        } else if (key == kPending) {
            const size_t pn = r.array_items();
            p.pending.reserve(pn);
            for (size_t j = 0; j < pn; ++j) p.pending.push_back(read_wait_snap(r));
        } else if (key == kPendingCustom) {
            p.pending_custom = r.str();
        } else if (key == kPendingSyncTweens) {
            const size_t sn = r.array_items();
            p.pending_sync_tweens.reserve(sn);
            for (size_t j = 0; j < sn; ++j) p.pending_sync_tweens.push_back(r.str());
        } else {
            r.skip_value();
        }
    }
    return p;
}

} // namespace

std::string SaveData::encode() const {
    if (current_line > size_t(std::numeric_limits<int64_t>::max()) ||
        call_stack.size() > size_t(std::numeric_limits<int64_t>::max())) {
        throw FormatError("save position out of int64 range");
    }
    Writer w;
    w.map_begin(6 + (has_scene ? 1 : 0) + (has_audio ? 1 : 0) + (has_text ? 1 : 0) +
                (has_backlog ? 1 : 0) + (temp_variables.empty() ? 0 : 1));
    w.str(kLocalVars);
    w.map_begin(local_variables.size());
    for (const auto& [k, v] : local_variables) {
        w.str(k);
        write_value(w, v);
    }
    if (!temp_variables.empty()) {
        w.str(kTempVars);
        w.map_begin(temp_variables.size());
        for (const auto& [k, v] : temp_variables) {
            w.str(k);
            write_value(w, v);
        }
    }
    w.str(kCurrentScript);
    w.str(current_script);
    w.str(kCurrentLine);
    w.i64(int64_t(current_line));
    w.str(kCallStack);
    w.array_begin(call_stack.size());
    for (const auto& [script, line] : call_stack) {
        if (line > size_t(std::numeric_limits<int64_t>::max())) {
            throw FormatError("return line out of int64 range");
        }
        w.map_begin(2);
        w.str(kScript);
        w.str(script);
        w.str(kReturnLine);
        w.i64(int64_t(line));
    }
    w.str(kPark);
    write_park_snap(w, park);
    w.str(kParkStack);
    w.array_begin(park_stack.size());
    for (const auto& ps : park_stack) write_park_snap(w, ps);
    if (has_scene) {
        w.str(kScene);        w.map_begin(2);
        w.str(kRootProps);
        write_str_map(w, root_props);
        w.str(kLayers);
        w.array_begin(layers.size());
        for (const auto& ls : layers) write_layer(w, ls);
    }
    if (has_audio) {
        w.str(kAudio);
        write_audio(w, audio);
    }
    if (has_text) {
        w.str(kText);
        w.map_begin(1);
        w.str(kTextLayers);
        w.array_begin(text_layers.size());
        for (const auto& ts : text_layers) write_text_layer(w, ts);
    }
    if (has_backlog) {
        w.str(kBacklog);
        w.map_begin(3);
        w.str(kBacklogWrite);
        w.boolean(backlog_write_mode);
        w.str(kBacklogAllow);
        w.boolean(backlog_allow);
        w.str(kBacklogPages);
        w.array_begin(backlog.size());
        for (const auto& bp : backlog) write_backlog_page(w, bp);
    }
    return w.data();
}

// ---------------------------------------------------------------------------
// 官方 BOWS 槽位 → SaveData（尽力而为的导入）
// ---------------------------------------------------------------------------
namespace {

/// BOWS slot → engine SaveData (best-effort: variables, commands, BGM,
/// position). In-flight tween/wait timing is not recoverable.
/// Gaps: docs/OFFICIAL_SAVES.md.
oa::runtime::SaveData official_slot_to_save_data(
    const oa::runtime::OfficialSlot& slot) {
    oa::runtime::SaveData d;
    d.version = kSaveFormatVersion;

    size_t pluto_converted = 0;
    for (const auto& [key, raw] : slot.header.variables) {
        if (key.empty()) continue;
        std::string value = raw;
        if (auto doc = oa::runtime::convert_official_pluto(raw)) {
            value = std::move(*doc);
            ++pluto_converted;
        }
        d.local_variables[key] = oa::runtime::Value::make_string(std::move(value));
    }

    // 位置：内层在前（frames[0] = 当前执行位置）。
    const oa::runtime::OfficialFrame* current = nullptr;
    if (!slot.frames.empty()) {
        current = &slot.frames.front();
    } else if (slot.has_system_frame) {
        current = &slot.system_frame;
    }
    if (current) {
        d.current_script = current->script;
        d.current_line = current->line;
    }
    // Call stack pairs (frames[i].return_line, frames[i+1].script); 0 = root.
    for (size_t i = 0; i + 1 < slot.frames.size(); ++i) {
        const auto& f = slot.frames[i];
        const auto& caller = slot.frames[i + 1];
        if (caller.script.empty() || f.return_line == 0) continue;
        d.call_stack.emplace_back(caller.script, f.return_line);
    }

    if (!slot.image_layers.empty()) {
        d.has_scene = true;
        d.layers.reserve(slot.image_layers.size());
        for (const auto& layer : slot.image_layers) {
            if (layer.id.empty()) continue;
            oa::runtime::LayerSnap snap;
            snap.id = layer.id;
            for (const auto& cmd : layer.commands) {
                if (cmd.name == "lyc" || cmd.name == "lyprop") {
                    // 属性就是命令的 attrs（名字→值），"id" 由图层键给出，跳过。
                    for (const auto& [name, value] : cmd.attrs) {
                        if (name.empty() || name == "id") continue;
                        snap.props[name] = value;
                    }
                } else if (cmd.name == "lyevent") {
                    // lyevent 的 attrs 与脚本里的 [lyevent] 同构，所以按
                    // Compositor::apply_lyevent 的规则还原：已知字段进 row，
                    // **其余全部进 params**（function/name/key/lua/… 是回调要
                    // 用的注册参数），filter_params 再补上完整的那一份。
                    const auto get = [&cmd](const char* k) {
                        const auto it = cmd.attrs.find(k);
                        return it == cmd.attrs.end() ? std::string() : it->second;
                    };
                    const std::string mode = get("mode");
                    if (mode == "reset") continue; // reset = 删掉这一行
                    static const char* kKnown[] = {"id",           "type",   "mode",
                                                   "file",         "label",  "call",
                                                   "handler",      "penetration"};
                    std::map<std::string, std::string> extra;
                    for (const auto& [name, value] : cmd.attrs) {
                        if (name.empty()) continue;
                        bool known = false;
                        for (const char* k : kKnown) known = known || name == k;
                        if (!known) extra[name] = value;
                    }
                    const auto make_row = [&](const std::string& type,
                                              const std::string& function_key,
                                              const std::string& function) {
                        oa::runtime::LayerEventHandlerSnap h;
                        h.type = type;
                        h.enabled = mode != "disable";
                        const std::string handler = get("handler");
                        h.handler = handler;
                        h.file = get("file");
                        h.label = get("label");
                        const std::string call = get("call");
                        h.call = save_i64(call, 0) != 0;
                        h.penetration = save_i64(get("penetration"), 0) != 0;
                        h.params = extra;
                        if (!function_key.empty()) h.params[function_key] = function;
                        h.filter_params = extra;
                        const std::pair<const char*, std::string> fields[] = {
                            {"id", layer.id}, {"type", type},       {"mode", mode},
                            {"file", h.file}, {"label", h.label},   {"handler", handler}};
                        for (const auto& [k, v] : fields) {
                            if (!v.empty()) h.filter_params[k] = v;
                        }
                        if (h.call) h.filter_params["call"] = "1";
                        if (h.penetration) h.filter_params["penetration"] = "1";
                        return h;
                    };
                    const std::string type = get("type");
                    if (!type.empty()) {
                        snap.handlers.push_back(make_row(type, "", ""));
                        continue;
                    }
                    // type 缺席 = FPM glue（button.lua 的写法）：一个 click/over/
                    // out… 键各展开一行，与 apply_lyevent 的展开同一张表。
                    static const char* kGlue[][2] = {{"click", "click"},   {"over", "rollover"},
                                                     {"out", "rollout"},   {"dragin", "dragin"},
                                                     {"drag", "drag"},     {"dragout", "dragout"}};
                    bool expanded = false;
                    for (const auto& pair : kGlue) {
                        const auto it = cmd.attrs.find(pair[0]);
                        if (it == cmd.attrs.end()) continue;
                        expanded = true;
                        auto row = make_row(pair[1], "function", it->second);
                        if (row.handler.empty()) row.handler = "calllua";
                        snap.handlers.push_back(std::move(row));
                    }
                    (void)expanded;
                }
            }
            d.layers.push_back(std::move(snap));
        }
    }

    if (!slot.text_layers.empty()) {
        d.has_text = true;
        for (const auto& layer : slot.text_layers) {
            if (layer.id.empty()) continue;
            oa::runtime::TextLayerSnap ts;
            ts.id = layer.id;
            ts.active = layer.id == slot.current_message_layer;
            ts.revealed = true;
            // 官方 BOWS 的文本层是一串 font/print 命令：按命令顺序把每段
            // 打印时的字体记进 units，读档才不会用最后/基础字号重排整页。
            std::map<std::string, std::string> seq_font;
            auto add_units = [&](const std::string& data) {
                size_t pos = 0;
                for (;;) {
                    const size_t nl = data.find('\n', pos);
                    const size_t end = nl == std::string::npos ? data.size() : nl;
                    if (end > pos) {
                        oa::render::TextUnitSnap us;
                        us.kind = int(oa::render::PageUnit::Kind::Text);
                        us.data = data.substr(pos, end - pos);
                        us.font = seq_font;
                        ts.units.push_back(std::move(us));
                    }
                    if (nl == std::string::npos) break;
                    oa::render::TextUnitSnap nu;
                    nu.kind = int(oa::render::PageUnit::Kind::Newline);
                    nu.font = seq_font;
                    ts.units.push_back(std::move(nu));
                    pos = nl + 1;
                }
            };
            for (const auto& cmd : layer.commands) {
                if (cmd.name == "print") {
                    const auto it = cmd.attrs.find("data");
                    if (it != cmd.attrs.end() && !it->second.empty()) {
                        ts.text += it->second;
                        add_units(it->second);
                    }
                } else if (cmd.name == "font") {
                    for (const auto& [name, value] : cmd.attrs) {
                        if (name.empty() || name == "id") continue;
                        ts.font[name] = value;
                        seq_font[name] = value;
                    }
                }
            }
            ts.units_present = true;
            // 文字框几何：官方把 (left, top, width, height) 存在排版状态（f25）
            // 里，[font] 指令本身经常只带颜色/字号（test4 就是这样），只带
            // left/top 而不带宽高的也有（test13）——所以以 f25 的框为准，指令
            // 里剩下的属性照样用。
            const auto rect = slot.text_rects.find(layer.id);
            if (rect != slot.text_rects.end()) {
                ts.positioned = true;
                ts.left = rect->second.left;
                ts.top = rect->second.top;
                ts.width = rect->second.width;
                ts.height = rect->second.height;
            }
            // 只有带文本（或当前活动）的层才进快照：f24 里 40 多个层大多是
            // 名字框/ruby 框，没有正文，恢复它们只会平白多建消息槽。
            if (!ts.text.empty() || ts.active) {
                d.text_layers.push_back(std::move(ts));
            }
        }
    }

    if (!slot.bgm.empty()) {
        const auto& cmd = slot.bgm.front();
        if (cmd.name == "splay") {
            const auto attr = [&cmd](const char* k) {
                const auto it = cmd.attrs.find(k);
                return it == cmd.attrs.end() ? std::string() : it->second;
            };
            oa::runtime::AudioChannelSnap ch;
            ch.id = "bgm";
            ch.file = attr("file");
            const std::string loop = attr("loop");
            ch.loop_play = !loop.empty() && loop != "0";
            ch.gain = int(save_i64(attr("gain"), 1000));
            ch.pan = int(save_i64(attr("pan"), 0));
            if (!ch.file.empty()) {
                d.has_audio = true;
                d.audio.bgm = std::move(ch);
            }
        }
    }

    std::string tail;
    if (slot.frames.size() > 1) tail = " stack=" + std::to_string(slot.frames.size());
    if (!slot.frames.empty() && slot.frames.front().has_current) {
        tail += " at-tag=" + slot.frames.front().current.name;
        const size_t pending = slot.frames.front().pending.size();
        if (pending != 0) tail += "+" + std::to_string(pending) + " pending";
    }
    size_t boxes = 0;
    for (const auto& t : d.text_layers) {
        if (t.positioned) ++boxes;
    }
    size_t handlers = 0;
    for (const auto& l : d.layers) handlers += l.handlers.size();
    std::fprintf(stderr,
                 "[save] official BOWS v%u → SaveData: %zu variable(s) (%zu Pluto table(s) "
                 "converted), %zu layer(s)/%zu handler(s), %zu text layer(s) (%zu box(es)), "
                 "bgm=%s, at %s:%zu%s%s\n",
                 slot.header.version, d.local_variables.size(), pluto_converted, d.layers.size(),
                 handlers, d.text_layers.size(), boxes,
                 d.has_audio ? d.audio.bgm->file.c_str() : "(none)", d.current_script.c_str(),
                 d.current_line,
                 slot.frames_truncated ? " [call stack truncated: unknown frame shape]" : "",
                 tail.c_str());
    return d;
}

} // namespace

SaveData SaveData::decode(const std::string& bytes) {
    // 官方编号存档（BOWS）：容器 + 命令栈能解，但官方的模型是"每图层命令栈 +
    // 脚本栈"，与本文档的"脚本位置 + 快照"不是一对一。这里做**导入**：
    // 位置/变量/图层/文本/音频逐项搬过来（见 official_slot_to_save_data），
    // 解不出来的部分（例如字段 4 的后续帧）留在日志里，不假装成功。
    if (oa::runtime::is_official_save(bytes)) {
        const auto slot = oa::runtime::decode_official_slot(bytes);
        SaveData imported = official_slot_to_save_data(slot);
        if (imported.current_script.empty()) {
            throw FormatError(
                "official BOWS save: no script frame could be decoded, so there is no "
                "position to resume from (see docs/OFFICIAL_SAVES.md)");
        }
        return imported;
    }
    Reader r(bytes);
    check_version(r);
    SaveData d;
    d.version = int(r.version());
    const size_t n = r.map_entries();
    for (size_t i = 0; i < n; ++i) {
        const std::string key = r.str();
        if (key == kLocalVars) {
            const size_t vn = r.map_entries();
            for (size_t j = 0; j < vn; ++j) {
                const std::string name = r.str();
                d.local_variables[name] = read_value(r);
            }
        } else if (key == kTempVars) {
            const size_t vn = r.map_entries();
            for (size_t j = 0; j < vn; ++j) {
                const std::string name = r.str();
                d.temp_variables[name] = read_value(r);
            }
        } else if (key == kCurrentScript) {
            d.current_script = r.str();
        } else if (key == kCurrentLine) {
            const int64_t line = r.i64();
            if (line < 0) throw FormatError("negative current_line in save");
            d.current_line = size_t(line);
        } else if (key == kCallStack) {
            const size_t cn = r.array_items();
            d.call_stack.reserve(cn);
            for (size_t j = 0; j < cn; ++j) {
                std::string script;
                int64_t line = 0;
                const size_t fn = r.map_entries();
                for (size_t k = 0; k < fn; ++k) {
                    const std::string fkey = r.str();
                    if (fkey == kScript) {
                        script = r.str();
                    } else if (fkey == kReturnLine) {
                        line = r.i64();
                    } else {
                        r.skip_value();
                    }
                }
                if (line < 0) throw FormatError("negative return_line in save");
                d.call_stack.emplace_back(std::move(script), size_t(line));
            }
        } else if (key == kPark) {
            d.park = read_park_snap(r);
        } else if (key == kParkStack) {
            const size_t pn = r.array_items();
            d.park_stack.reserve(pn);
            for (size_t j = 0; j < pn; ++j) d.park_stack.push_back(read_park_snap(r));
        } else if (key == kScene) {
            d.has_scene = true;
            const size_t sn = r.map_entries();
            for (size_t j = 0; j < sn; ++j) {
                const std::string skey = r.str();
                if (skey == kRootProps) {
                    d.root_props = read_str_map(r);
                } else if (skey == kLayers) {
                    const size_t ln = r.array_items();
                    d.layers.reserve(ln);
                    for (size_t k = 0; k < ln; ++k) d.layers.push_back(read_layer(r));
                } else {
                    r.skip_value();
                }
            }
        } else if (key == kAudio) {
            d.has_audio = true;
            d.audio = read_audio(r);
        } else if (key == kText) {
            d.has_text = true;
            const size_t tn = r.map_entries();
            for (size_t j = 0; j < tn; ++j) {
                const std::string tkey = r.str();
                if (tkey != kTextLayers) {
                    r.skip_value();
                    continue;
                }
                const size_t ln = r.array_items();
                d.text_layers.reserve(ln);
                for (size_t k = 0; k < ln; ++k) d.text_layers.push_back(read_text_layer(r));
            }
        } else if (key == kBacklog) {
            d.has_backlog = true;
            const size_t bn = r.map_entries();
            for (size_t j = 0; j < bn; ++j) {
                const std::string bkey = r.str();
                if (bkey == kBacklogWrite) {
                    d.backlog_write_mode = r.boolean();
                } else if (bkey == kBacklogAllow) {
                    d.backlog_allow = r.boolean();
                } else if (bkey == kBacklogPages) {
                    const size_t pn = r.array_items();
                    d.backlog.reserve(pn);
                    for (size_t k = 0; k < pn; ++k) d.backlog.push_back(read_backlog_page(r));
                } else {
                    r.skip_value();
                }
            }
        } else {
            r.skip_value();
        }
    }
    r.expect_eof("save document");
    return d;
}

std::string encode_domain_map(const std::map<std::string, oa::runtime::Value>& vars) {
    Writer w;
    w.map_begin(vars.size());
    for (const auto& [k, v] : vars) {
        w.str(k);
        write_value(w, v);
    }
    return w.data();
}

std::map<std::string, oa::runtime::Value> decode_domain_map(const std::string& bytes) {
    Reader r(bytes);
    check_version(r);
    std::map<std::string, oa::runtime::Value> out;
    const size_t n = r.map_entries(); // throws when the root is not a map
    for (size_t i = 0; i < n; ++i) {
        const std::string k = r.str();
        out[k] = read_value(r);
    }
    r.expect_eof("domain map");
    return out;
}

} // namespace oa::runtime

// ---------------------------------------------------------------------------
// SaveStore implementations (moved from core/fs/store.cpp).
// ---------------------------------------------------------------------------

namespace oa::runtime {

DirSaveStore::DirSaveStore(std::string root) : root_(std::move(root)) {
    if (!root_.empty()) mount_ = std::make_unique<oa::fs::WritableMount>(root_);
}

bool DirSaveStore::write(const std::string& rel_path, const std::vector<uint8_t>& data) {
    return mount_ && mount_->write(rel_path, data);
}

std::optional<std::vector<uint8_t>> DirSaveStore::read(const std::string& rel_path) const {
    return mount_ ? mount_->read(rel_path) : std::nullopt;
}

bool DirSaveStore::remove(const std::string& rel_path) {
    return mount_ && mount_->remove(rel_path);
}

bool DirSaveStore::exists(const std::string& rel_path) const {
    return mount_ && mount_->exists(rel_path);
}

std::optional<std::array<int64_t, 6>> DirSaveStore::modification_time(
    const std::string& rel_path) const {
    return mount_ ? mount_->modification_time(rel_path) : std::nullopt;
}

} // namespace oa::runtime
