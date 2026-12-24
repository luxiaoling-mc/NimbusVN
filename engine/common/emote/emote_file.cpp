#include "emote/emote_file.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

// BC7/BPTC atlas decode. Vendored (richgel999/bc7enc, MIT / public
// domain) and shipped beside its only consumer — provenance in bc7decomp.h.
#include "emote/bc7decomp.h"

namespace nimbus::emote {

namespace {
/// PSB string-table values in krkr-spec files occasionally carry an embedded
/// trailing NUL; the unified model stores clean names.
std::string clean_name(const std::string& s) {
    const size_t nul = s.find('\0');
    return nul == std::string::npos ? s : s.substr(0, nul);
}

double to_double(const std::optional<std::string>& s, double dflt) {
    if (!s || s->empty()) return dflt;
    try {
        size_t used = 0;
        double v = std::stod(*s, &used);
        return used == s->size() ? v : dflt;
    } catch (...) {
        return dflt;
    }
}
bool node_frame_less(const EmoteFrame& a, const EmoteFrame& b) { return a.time < b.time; }

/// Fan a [0..rows) row space across worker threads (each row writes a
/// disjoint output span, so no synchronization beyond the joins). Row
/// workers below the threshold stay inline — one-shot decodes of tiny
/// atlases gain nothing from thread startup.
template <typename Fn>
void parallel_rows(size_t rows, size_t min_rows, Fn&& fn) {
    unsigned hw = std::thread::hardware_concurrency();
    unsigned threads = std::clamp(hw ? hw : 1u, 1u, 16u);
    if (threads <= 1 || rows < min_rows) {
        fn(0, rows);
        return;
    }
    const size_t band = (rows + threads - 1) / threads;
    std::vector<std::thread> th;
    th.reserve(threads);
    for (size_t b0 = 0; b0 < rows; b0 += band) {
        const size_t b1 = std::min(rows, b0 + band);
        th.emplace_back([&fn, b0, b1] { fn(b0, b1); });
    }
    for (auto& t : th) t.join();
}
} // namespace

EmoteFile::EmoteFile() = default;
EmoteFile::~EmoteFile() = default;

bool EmoteFile::load(const std::vector<uint8_t>& data, std::string* err,
                     bool verify_header_checksum) {
    return load(data.data(), data.size(), err, verify_header_checksum);
}

bool EmoteFile::load(const uint8_t* data, size_t size, std::string* err,
                     bool verify_header_checksum) {
    auto fail = [&](const char* m) {
        if (err) *err = m;
        return false;
    };
    runtimeVariables_.clear();
    if (!psb_.load(data, size, err, verify_header_checksum)) return false;
    const uint32_t root = psb_.root_offset();
    if (psb_.kind_at(root) != Kind::Objects)
        return fail("emote: root is not an object");
    auto off = psb_.object_member(root, "spec");
    if (!off) return fail("emote: missing spec");
    auto s = psb_.read_string(*off);
    if (!s) return fail("emote: bad spec");
    if (*s == "krkr") spec = SpecKind::Krkr;
    else if (*s == "win") spec = SpecKind::Win;
    else if (*s == "common") spec = SpecKind::Common;
    else return fail("emote: unknown spec");

    if (auto v = psb_.object_member(root, "version")) {
        if (auto vs = psb_.read_string(*v)) version = to_double(vs, 0.0);
    }
    {
        off = psb_.object_member(root, "screenSize");
        if (off) {
            auto get = [&](const char* k, double* out) {
                auto o = psb_.object_member(*off, k);
                if (o) psb_.read_double(*o, out);
            };
            double w = 0, h = 0, ox = 0, oy = 0;
            get("width", &w);
            get("height", &h);
            get("originX", &ox);
            get("originY", &oy);
            screenWidth = int(w);
            screenHeight = int(h);
            screenX = int(ox);
            screenY = int(oy);
        }
    }
    off = psb_.object_member(root, "metadata");
    if (off && psb_.kind_at(*off) == Kind::Objects) {
        if (!parse_metadata(*off, err)) return false;
    } else {
        isMotionFile = true;
    }
    off = psb_.object_member(root, "stereovisionProfile");
    if (off && psb_.kind_at(*off) == Kind::Objects) {
        auto get = [&](const char* k, double* out) {
            auto o = psb_.object_member(*off, k);
            if (o) psb_.read_double(*o, out);
        };
        get("dist_e2d", &stereovision.dist_e2d);
        get("dist_eye", &stereovision.dist_eye);
        get("eye_angle_ltd", &stereovision.eye_angle_ltd);
        get("f_level", &stereovision.f_level);
        get("fov", &stereovision.fov);
        get("len_disp", &stereovision.len_disp);
    }
    off = psb_.object_member(root, "object");
    if (off) {
        std::vector<std::string> keys;
        std::vector<uint32_t> vals;
        if (!psb_.object_entries(*off, &keys, &vals)) return fail("emote: bad objects");
        objects.reserve(keys.size());
        for (size_t i = 0; i < keys.size(); ++i) {
            EmoteObject obj;
            obj.name = keys[i];
            // object: {type, motion:{name->motion}}
            if (auto t = psb_.object_member(vals[i], "type")) {
                int64_t ti = 0;
                psb_.read_int(*t, &ti);
                obj.type = int(ti);
            }
            if (auto m = psb_.object_member(vals[i], "motion")) {
                std::vector<std::string> mkeys;
                std::vector<uint32_t> mvals;
                if (psb_.object_entries(*m, &mkeys, &mvals)) {
                    for (size_t j = 0; j < mkeys.size(); ++j) {
                        const int midx = int(motions.size());
                        motions.emplace_back();
                        if (!parse_motion(mvals[j], obj.name, mkeys[j], err)) return false;
                        obj.motions.emplace_back(mkeys[j], midx);
                    }
                }
            }
            objects.push_back(std::move(obj));
        }
    }
    // attrcomp removals (krkr metadata): mark matching nodes removed before
    // playback; also the syncTime pass walks sub-motion references.
    apply_attrcomp();
    {
        // krkr syncTime: max content frame time across each motion's own nodes
        // and the motions reachable through sub-motion references. Each root
        // walks its own reachable set (cycles terminate via visited) and keeps
        // the referenced motion when descending, so sub-motion frame times are
        // counted against the right nodes.
        struct PendingNode { int motion; int node; };
        for (size_t mi = 0; mi < motions.size(); ++mi) {
            EmoteMotion& m = motions[mi];
            if (m.isParameterized) continue;
            std::vector<uint8_t> visited(motions.size(), 0);
            visited[mi] = 1;
            std::vector<PendingNode> stack;
            stack.reserve(m.nodes.size());
            for (int i = 0; i < int(m.nodes.size()); ++i)
                stack.push_back({int(mi), i});
            while (!stack.empty()) {
                const PendingNode cur = stack.back();
                stack.pop_back();
                const EmoteMotion& cm = motions[size_t(cur.motion)];
                if (cur.node < 0 || cur.node >= int(cm.nodes.size())) continue;
                const EmoteNode& node = cm.nodes[size_t(cur.node)];
                for (const auto& f : node.frames) {
                    if (!f.hasContent) continue;
                    if (!node.isParameterized && f.time > m.syncTime) m.syncTime = f.time;
                    if (!f.isSubMotion) continue;
                    const int sub = find_motion(f.subObject, f.subMotion);
                    if (sub < 0 || sub >= int(motions.size()) || visited[size_t(sub)]) continue;
                    visited[size_t(sub)] = 1;
                    const EmoteMotion& sm = motions[size_t(sub)];
                    for (int n = 0; n < int(sm.nodes.size()); ++n)
                        stack.push_back({sub, n});
                }
            }
        }
    }
    off = psb_.object_member(root, "source");
    if (off) {
        std::vector<std::string> keys;
        std::vector<uint32_t> vals;
        if (!psb_.object_entries(*off, &keys, &vals)) return fail("emote: bad sources");
        for (size_t i = 0; i < keys.size(); ++i) {
            sourceOrder.push_back(keys[i]);
            if (!parse_source(vals[i], keys[i], err)) return false;
        }
    }
    // selector initial state (krkr parity: every selector starts at option 0)
    for (auto& sel : selectors) {
        if (sel.options.empty()) continue;
        for (size_t i = 0; i < sel.options.size(); ++i) {
            const double v = i == 0 ? sel.options[i].onValue : sel.options[i].offValue;
            variableDefaults[sel.options[i].label] = v;
        }
    }
    // Standard-variable fallback for "差分なし" models (iMel-style packs):
    // 全体構造/全身変形基礎 里根本没有 body_UD 的变形参数，而作者写的 idle
    // 时间轴（待機）唯一的轨道就是 body_UD —— 结果立绘站得纹丝不动。这类模型
    // 通常保留了整体位移轴 move_UD，于是把作者写的体偏移折到该轴上
    // （EvalCtx::var_value）。有 body_UD consumer 的模型不受影响；纯数据判定。
    {
        const auto has_param = [this](const char* id) {
            for (const auto& m : motions)
                for (const auto& p : m.parameter)
                    if (p.id == id) return true;
            return false;
        };
        body_ud_to_move_ud = !has_param("body_UD") &&
                             has_param("move_UD") &&
                             variableDefaults.count("body_UD") > 0;
    }
    // fresh identity for this parse (see EmoteFile::uid): the renderer keys its
    // long-lived atlas textures on it, so a game that swaps the character file
    // behind one layer id can never be served the previous file's atlas.
    static std::atomic<uint64_t> next_uid{1};
    uid_ = next_uid.fetch_add(1, std::memory_order_relaxed);
    // legacy runtime variable table: metadata.variableList order + defaults.
    for (const auto& name : variableNames) {
        const auto it = variableDefaults.find(name);
        runtimeVariables_[name] =
            it == variableDefaults.end() ? 0.0f : static_cast<float>(it->second);
    }
    buildParameterIndex();
    return true;
}

namespace {
std::string runtime_key(const std::string& name) {
    const size_t nul = name.find('\0');
    return nul == std::string::npos ? name : name.substr(0, nul);
}
} // namespace

bool EmoteFile::getVariableValue(const std::string& name, float& out) const {
    const auto it = runtimeVariables_.find(runtime_key(name));
    if (it == runtimeVariables_.end()) return false;
    out = it->second;
    return true;
}

void EmoteFile::setVariableValue(const std::string& name, double value) {
    if (isMotionFile) return;
    const std::string key = runtime_key(name);
    for (const auto& sel : selectors) {
        if (sel.label != key) continue;
        const int opt = static_cast<int>(value);
        if (opt >= 0 && opt < static_cast<int>(sel.options.size()))
            for (size_t i = 0; i < sel.options.size(); ++i) {
                const auto& item = sel.options[i];
                setVariableValue(item.label, i == size_t(opt) ? item.onValue : item.offValue);
            }
        return;
    }
    const auto it = runtimeVariables_.find(key);
    if (it != runtimeVariables_.end()) it->second = static_cast<float>(value);
}

void EmoteFile::buildParameterIndex() {
    objectParameterIndex_.clear();
    parameterIndex_.clear();
    for (const auto& obj : objects) {
        for (const auto& entry : obj.motions) {
            const int midx = entry.second;
            if (midx < 0 || size_t(midx) >= motions.size()) continue;
            const EmoteMotion& motion = motions[size_t(midx)];
            for (const auto& param : motion.parameter) {
                auto& list = objectParameterIndex_[obj.name + "/" + param.id];
                if (std::find(list.begin(), list.end(), midx) == list.end())
                    list.push_back(midx);
            }
        }
    }
    for (size_t mi = 0; mi < motions.size(); ++mi) {
        for (const auto& param : motions[mi].parameter) {
            auto& list = parameterIndex_[param.id];
            if (list.empty() || list.back() != int(mi)) list.push_back(int(mi));
        }
    }
}

const std::vector<int>* EmoteFile::findObjectParameterMotions(const std::string& key) const {
    const auto it = objectParameterIndex_.find(key);
    return it == objectParameterIndex_.end() ? nullptr : &it->second;
}

const std::vector<int>* EmoteFile::findParameterMotions(const std::string& paramId) const {
    const auto it = parameterIndex_.find(paramId);
    return it == parameterIndex_.end() ? nullptr : &it->second;
}

bool EmoteFile::parse_metadata(uint32_t off, std::string* err) {
    if (auto b = psb_.object_member(off, "base")) {
        if (auto o = psb_.object_member(*b, "chara")) {
            if (auto s = psb_.read_string(*o)) baseChara = *s;
        }
        if (auto o = psb_.object_member(*b, "motion")) {
            if (auto s = psb_.read_string(*o)) baseMotion = *s;
        }
    }
    if (auto o = psb_.object_member(off, "scale")) psb_.read_double(*o, &scale);
    if (auto o = psb_.object_member(off, "charaProfile")) {
        if (auto h = psb_.object_member(*o, "height")) psb_.read_double(*h, &charaHeight);
        if (auto pm = psb_.object_member(*o, "pixelMarker")) {
            auto get = [&](const char* k, double* out) {
                auto p = psb_.object_member(*pm, k);
                if (p) psb_.read_double(*p, out);
            };
            get("boundsTop", &marker.top);
            get("boundsBottom", &marker.bottom);
            get("boundsLeft", &marker.left);
            get("boundsRight", &marker.right);
            get("eye", &marker.eye);
            get("mouth", &marker.mouth);
            get("bust", &marker.bust);
        }
    }
    auto read_labeled_list = [&](const char* key, std::vector<uint32_t>* out) {
        auto o = psb_.object_member(off, key);
        if (!o) return false;
        return psb_.list_items(*o, out);
    };
    std::vector<uint32_t> items;
    if (read_labeled_list("timelineControl", &items))
        for (uint32_t it : items)
            if (!parse_timeline(it, err)) return false;
    if (read_labeled_list("variableList", &items)) {
        for (uint32_t it : items) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            if (auto l = psb_.object_member(it, "label")) {
                if (auto s = psb_.read_string(*l)) {
                    variableNames.push_back(*s);
                    variableDefaults[*s] = 0.0;
                }
            }
        }
    }
    if (read_labeled_list("eyeControl", &items)) {
        for (uint32_t it : items) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            EyeControl c;
            auto get = [&](const char* k, double* out) {
                auto o = psb_.object_member(it, k);
                if (o) psb_.read_double(*o, out);
            };
            if (auto l = psb_.object_member(it, "label"))
                if (auto s = psb_.read_string(*l)) c.label = *s;
            get("beginFrame", &c.beginFrame);
            get("endFrame", &c.endFrame);
            c.hasEndFrame = psb_.object_member(it, "endFrame").has_value();
            get("blinkFrameCount", &c.blinkFrameCount);
            get("blinkIntervalMin", &c.blinkIntervalMin);
            get("blinkIntervalMax", &c.blinkIntervalMax);
            auto flag = [&](const char* k, bool* out) {
                if (auto o = psb_.object_member(it, k)) {
                    int64_t v = 1;
                    if (psb_.read_int(*o, &v)) *out = v != 0;
                }
            };
            flag("enabled", &c.enabled);
            flag("blinkEnabled", &c.blinkEnabled);
            eyeControls.push_back(std::move(c));
        }
    }
    if (read_labeled_list("eyebrowControl", &items)) {
        for (uint32_t it : items) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            EyebrowControl c;
            auto get = [&](const char* k, double* out) {
                auto o = psb_.object_member(it, k);
                if (o) psb_.read_double(*o, out);
            };
            if (auto l = psb_.object_member(it, "label"))
                if (auto s = psb_.read_string(*l)) c.label = *s;
            get("beginFrame", &c.beginFrame);
            if (psb_.object_member(it, "endFrame")) get("endFrame", &c.endFrame);
            else c.endFrame = c.beginFrame;
            eyebrowControls.push_back(std::move(c));
        }
    }
    // ---- physics rules -----------------------------------------------------
    // metadata.bustControl / hairControl / partsControl. A rule anchors on a
    // node LABEL (baseLayer) and WRITES the axis variables it names; the
    // per-frame integration lives in emote_physics.cpp.
    auto member_of = [&](uint32_t o, const char* k) { return psb_.object_member(o, k); };
    auto num_of = [&](uint32_t o, const char* k, double* out) {
        if (auto v = member_of(o, k)) psb_.read_double(*v, out);
    };
    auto str_of = [&](uint32_t o, const char* k, std::string* out) {
        if (auto v = member_of(o, k)) {
            if (auto s = psb_.read_string(*v)) *out = *s;
        }
    };
    auto bool_of = [&](uint32_t o, const char* k, bool* out, bool dflt) {
        *out = dflt;
        if (auto v = member_of(o, k)) {
            double d = dflt ? 1.0 : 0.0;
            if (psb_.read_double(*v, &d)) *out = d != 0.0;
        }
    };
    auto vec3_of = [&](uint32_t o, const char* k, double v[3]) {
        auto m = member_of(o, k);
        if (!m || psb_.kind_at(*m) != Kind::Objects) return;
        if (auto c = psb_.object_member(*m, "x")) psb_.read_double(*c, &v[0]);
        if (auto c = psb_.object_member(*m, "y")) psb_.read_double(*c, &v[1]);
        if (auto c = psb_.object_member(*m, "z")) psb_.read_double(*c, &v[2]);
    };
    if (read_labeled_list("bustControl", &items)) {
        for (uint32_t it : items) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            EmoteBustRule r;
            str_of(it, "label", &r.label);
            str_of(it, "baseLayer", &r.baseLayer);
            str_of(it, "var_lr", &r.varLR);
            str_of(it, "var_ud", &r.varUD);
            bool_of(it, "enabled", &r.enabled, true);
            num_of(it, "friction", &r.friction);
            num_of(it, "gravity", &r.gravity);
            num_of(it, "spring", &r.spring);
            num_of(it, "scale_x", &r.scaleX);
            num_of(it, "scale_y", &r.scaleY);
            if (auto prm = member_of(it, "param")) {
                if (psb_.kind_at(*prm) == Kind::Objects) {
                    num_of(*prm, "ofs", &r.ofs);
                    vec3_of(*prm, "op", r.op);
                    vec3_of(*prm, "p", r.p);
                    vec3_of(*prm, "pv", r.pv);
                }
            }
            bustControls.push_back(std::move(r));
        }
    }
    auto parse_chain_list = [&](const char* key, std::vector<EmoteChainRule>* out) {
        std::vector<uint32_t> list;
        if (!read_labeled_list(key, &list)) return;
        for (uint32_t it : list) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            EmoteChainRule r;
            str_of(it, "label", &r.label);
            str_of(it, "baseLayer", &r.baseLayer);
            str_of(it, "var_lr", &r.varLR);
            str_of(it, "var_lrm", &r.varLRM);
            str_of(it, "var_ud", &r.varUD);
            bool_of(it, "enabled", &r.enabled, true);
            num_of(it, "b_rate", &r.bRate);
            num_of(it, "gravity", &r.gravity);
            num_of(it, "friction_x", &r.frictionX);
            num_of(it, "friction_y", &r.frictionY);
            num_of(it, "bend_spd", &r.bendSpd);
            num_of(it, "bend_vol", &r.bendVol);
            num_of(it, "ud_eft", &r.udEft);
            num_of(it, "v_bound", &r.vBound);
            // scale_x / scale_y / length live on the RULE; bp / p / pv inside
            // `param` (the reference reads them from exactly those levels).
            std::vector<uint32_t> sx, sy, ln;
            if (auto v = member_of(it, "scale_x")) psb_.list_items(*v, &sx);
            if (auto v = member_of(it, "scale_y")) psb_.list_items(*v, &sy);
            if (auto v = member_of(it, "length")) psb_.list_items(*v, &ln);
            if (auto prm = member_of(it, "param")) {
                if (psb_.kind_at(*prm) == Kind::Objects) {
                    num_of(*prm, "ofs", &r.ofs);
                    num_of(*prm, "bendR", &r.bendR);
                    num_of(*prm, "bendS", &r.bendS);
                    vec3_of(*prm, "op", r.op);
                    std::vector<uint32_t> bp, pp, pv;
                    if (auto v = psb_.object_member(*prm, "bp")) psb_.list_items(*v, &bp);
                    if (auto v = psb_.object_member(*prm, "p")) psb_.list_items(*v, &pp);
                    if (auto v = psb_.object_member(*prm, "pv")) psb_.list_items(*v, &pv);
                    const size_t n = std::min({bp.size(), pp.size(), pv.size(),
                                               sx.size(), sy.size(), ln.size()});
                    auto vec_at = [&](const std::vector<uint32_t>& l, size_t i, double o[3]) {
                        if (i >= l.size() || psb_.kind_at(l[i]) != Kind::Objects) return;
                        if (auto c = psb_.object_member(l[i], "x")) psb_.read_double(*c, &o[0]);
                        if (auto c = psb_.object_member(l[i], "y")) psb_.read_double(*c, &o[1]);
                        if (auto c = psb_.object_member(l[i], "z")) psb_.read_double(*c, &o[2]);
                    };
                    for (size_t i = 0; i < n; ++i) {
                        EmoteChainSegment seg;
                        vec_at(bp, i, seg.bp);
                        vec_at(pp, i, seg.p);
                        vec_at(pv, i, seg.pv);
                        psb_.read_double(sx[i], &seg.scaleX);
                        psb_.read_double(sy[i], &seg.scaleY);
                        psb_.read_double(ln[i], &seg.length);
                        r.segments.push_back(seg);
                    }
                }
            }
            out->push_back(std::move(r));
        }
    };
    parse_chain_list("hairControl", &hairControls);
    parse_chain_list("partsControl", &partsControls);

    // krkr metadata: instantVariableList / mirror / attrcomp
    if (read_labeled_list("instantVariableList", &items)) {
        for (uint32_t it : items) {
            if (auto s = psb_.read_string(it)) instantVariables.push_back(clean_name(*s));
        }
    }
    if (auto o = psb_.object_member(off, "mirror")) {
        int64_t v = 0;
        if (psb_.read_int(*o, &v) && v == 1) isMirror = true;
    }
    if (read_labeled_list("attrcomp", &items)) {
        for (uint32_t it : items) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            auto data = psb_.object_member(it, "data");
            if (!data) continue;
            std::vector<uint32_t> removes;
            if (auto r = psb_.object_member(*data, "remove")) psb_.list_items(*r, &removes);
            for (uint32_t ro : removes) {
                if (psb_.kind_at(ro) != Kind::Objects) continue;
                PendingRemove pr;
                if (auto v = psb_.object_member(ro, "value")) psb_.read_double(*v, &pr.value);
                if (auto id = psb_.object_member(ro, "id")) {
                    if (psb_.kind_at(*id) == Kind::Objects) {
                        if (auto v = psb_.object_member(*id, "chara"))
                            if (auto s = psb_.read_string(*v)) pr.chara = *s;
                        if (auto v = psb_.object_member(*id, "motion"))
                            if (auto s = psb_.read_string(*v)) pr.motion = *s;
                        if (auto v = psb_.object_member(*id, "layer"))
                            if (auto s = psb_.read_string(*v)) pr.layer = *s;
                    }
                }
                pendingRemovals_.push_back(std::move(pr));
            }
        }
    }

    if (read_labeled_list("selectorControl", &items)) {        for (uint32_t it : items) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            SelectorControl c;
            if (auto l = psb_.object_member(it, "label"))
                if (auto s = psb_.read_string(*l)) c.label = *s;
            if (auto ol = psb_.object_member(it, "optionList")) {
                std::vector<uint32_t> opts;
                if (psb_.list_items(*ol, &opts)) {
                    for (uint32_t oo : opts) {
                        if (psb_.kind_at(oo) != Kind::Objects) continue;
                        SelectorOption so;
                        if (auto l = psb_.object_member(oo, "label"))
                            if (auto s = psb_.read_string(*l)) so.label = *s;
                        if (auto v = psb_.object_member(oo, "offValue"))
                            psb_.read_double(*v, &so.offValue);
                        if (auto v = psb_.object_member(oo, "onValue"))
                            psb_.read_double(*v, &so.onValue);
                        c.options.push_back(std::move(so));
                    }
                }
            }
            selectors.push_back(std::move(c));
        }
    }
    return true;
}

bool EmoteFile::parse_motion(uint32_t off, const std::string& oname,
                             const std::string& mname, std::string* err) {
    (void)oname;
    EmoteMotion& m = motions.back();
    m.name = mname;
    if (auto v = psb_.object_member(off, "lastTime")) psb_.read_double(*v, &m.lastTime);
    if (auto v = psb_.object_member(off, "loopTime")) psb_.read_double(*v, &m.loopTime);

    auto list_of = [&](const char* key, std::vector<uint32_t>* out) {
        auto o = psb_.object_member(off, key);
        if (!o) return false;
        return psb_.list_items(*o, out);
    };
    std::vector<uint32_t> tmp;
    if (list_of("layer", &tmp)) {
        for (uint32_t it : tmp) {
            const int idx = int(m.nodes.size());
            m.nodes.emplace_back();
            m.nodeListDfs.push_back(idx);
            if (!parse_node(m, idx, it, err)) return false;
            m.layer.push_back(idx);
        }
    }
    if (list_of("parameter", &tmp)) {
        for (uint32_t it : tmp) {
            if (psb_.kind_at(it) != Kind::Objects) continue;
            EmoteVar v;
            auto o = psb_.object_member(it, "id");
            if (o)
                if (auto s = psb_.read_string(*o)) v.id = *s;
            o = psb_.object_member(it, "rangeBegin");
            if (o) psb_.read_double(*o, &v.rangeBegin);
            o = psb_.object_member(it, "rangeEnd");
            if (o) psb_.read_double(*o, &v.rangeEnd);
            o = psb_.object_member(it, "division");
            if (o)
                psb_.read_double(*o, &v.division);
            else
            {
                o = psb_.object_member(it, "discretization");
                if (o)
                    psb_.read_double(*o, &v.division);
            }
            m.parameter.push_back(std::move(v));
        }
    }
    // priority reorder (draw order; krkr parity). Win spec stores it as an
    // object {content:[...]} inside a one-element list, or a plain list.
    if (list_of("priority", &tmp) && !tmp.empty()) {
        std::vector<uint32_t> pri;
        if (psb_.kind_at(tmp[0]) == Kind::Objects) {
            if (auto c = psb_.object_member(tmp[0], "content")) psb_.list_items(*c, &pri);
        } else {
            pri = tmp;
        }
        if (!pri.empty()) {
            std::vector<int> reordered;
            reordered.reserve(pri.size());
            for (uint32_t item : pri) {
                int64_t p = -1;
                if (!psb_.read_int(item, &p) || p < 0 || p >= int64_t(m.nodeListDfs.size()))
                    continue;
                reordered.push_back(m.nodeListDfs[size_t(p)]);
            }
            // Never drop nodes from the draw order: append any nodes the
            // priority list forgot so they still render.
            if (!reordered.empty()) {
                if (reordered.size() < m.nodeListDfs.size()) {
                    std::vector<uint8_t> seen(m.nodeListDfs.size(), 0);
                    for (int idx : reordered)
                        if (idx >= 0 && idx < int(seen.size())) seen[size_t(idx)] = 1;
                    for (int idx : m.nodeListDfs)
                        if (!seen[size_t(idx)]) reordered.push_back(idx);
                }
                m.drawOrder = std::move(reordered);
            }
        }
    }
    if (m.drawOrder.empty()) m.drawOrder = m.nodeListDfs;
    // motion-level parameterize (may be int idx or object {id,rangeBegin..})
    if (auto p = psb_.object_member(off, "parameterize")) {
        if (psb_.kind_at(*p) == Kind::Objects) {
            // isMotion object-form: treat like parameter entry 0
            EmoteVar v;
            if (auto o = psb_.object_member(*p, "id"))
                if (auto s = psb_.read_string(*o)) v.id = *s;
            if (auto o = psb_.object_member(*p, "rangeBegin")) psb_.read_double(*o, &v.rangeBegin);
            if (auto o = psb_.object_member(*p, "rangeEnd")) psb_.read_double(*o, &v.rangeEnd);
            if (auto o = psb_.object_member(*p, "division")) psb_.read_double(*o, &v.division);
            else if (auto o = psb_.object_member(*p, "discretization"))
                psb_.read_double(*o, &v.division);
            if (!v.id.empty()) m.parameter.push_back(std::move(v));
            m.isParameterized = true;
            m.parameterIndex = 0;
        } else {
            int64_t idx = -1;
            if (psb_.read_int(*p, &idx)) {
                m.isParameterized = true;
                m.parameterIndex = int(idx);
            }
        }
    }
    if (m.isParameterized) {
        for (auto& n : m.nodes)
            if (!n.isParameterized) {
                n.isParameterized = true;
                n.parameterIndex = m.parameterIndex;
            }
    }
    // selfSyncTime (motion files only use this; harmless for emote)
    for (const auto& n : m.nodes)
        for (const auto& f : n.frames)
            if (f.hasContent && f.time > m.selfSyncTime) m.selfSyncTime = f.time;
    return true;
}

bool EmoteFile::parse_node(EmoteMotion& m, int nodeIndex, uint32_t off, std::string* err) {
    auto geti = [&](const char* k, int* out) {
        if (auto v = psb_.object_member(off, k)) {
            int64_t t = 0;
            if (psb_.read_int(*v, &t)) *out = int(t);
        }
    };
    auto& N = m.nodes[nodeIndex];
    if (auto v = psb_.object_member(off, "label"))
        if (auto s = psb_.read_string(*v)) N.label = *s;
    geti("type", &N.type);
    geti("meshCombine", &N.meshCombine);
    geti("meshDivision", &N.meshDivision);
    geti("meshTransform", &N.meshTransform);
    if (auto v = psb_.object_member(off, "transformOrder")) {
        std::vector<uint32_t> order;
        if (psb_.list_items(*v, &order) && order.size() == 4) {
            for (size_t i = 0; i < 4; ++i) {
                int64_t t = 0;
                if (psb_.read_int(order[i], &t) && t >= 0 && t <= 3)
                    N.transformOrder[i] = int(t);
            }
        }
    }
    if (auto v = psb_.object_member(off, "meshSyncChildMask")) {
        int64_t t = 0;
        if (psb_.read_int(*v, &t)) N.meshSyncChildMask = uint32_t(t);
    }
    if (auto v = psb_.object_member(off, "inheritMask")) {
        int64_t t = 0;
        if (psb_.read_int(*v, &t)) N.inheritMask = uint32_t(t);
    }
    N.isMaskNode = N.type == 12;
    if (auto p = psb_.object_member(off, "parameterize")) {
        const Kind k = psb_.kind_at(*p);
        if (k != Kind::Objects && k != Kind::Null) {
            int64_t idx = -1;
            if (psb_.read_int(*p, &idx)) {
                N.isParameterized = true;
                N.parameterIndex = int(idx);
            }
        }
    }
    if (auto v = psb_.object_member(off, "stencilType")) {
        int64_t t = 0;
        if (psb_.read_int(*v, &t)) N.stencil_type = int(t);
    }
    if (auto v = psb_.object_member(off, "stencilCompositeMaskLayerList")) {
        std::vector<uint32_t> labels;
        if (psb_.list_items(*v, &labels)) {
            for (uint32_t lo : labels) {
                if (auto s = psb_.read_string(lo))
                    N.stencil_mask_layers.push_back(*s);
            }
        }
    }
    auto list_of = [&](const char* key, std::vector<uint32_t>* out) {
        auto o = psb_.object_member(off, key);
        if (!o) return false;
        return psb_.list_items(*o, out);
    };
    std::vector<uint32_t> tmp;
    if (list_of("frameList", &tmp)) {
        for (uint32_t it : tmp) {
            EmoteFrame f;
            if (!parse_frame(it, &f, err)) return false;
            N.frames.push_back(std::move(f));
        }
        std::stable_sort(N.frames.begin(), N.frames.end(), node_frame_less);
    }
    if (list_of("children", &tmp)) {
        std::vector<int> kids;
        kids.reserve(tmp.size());
        for (uint32_t it : tmp) {
            const int idx = int(m.nodes.size());
            m.nodes.emplace_back();
            m.nodeListDfs.push_back(idx);
            if (!parse_node(m, idx, it, err)) return false;
            kids.push_back(idx);
        }
        // re-fetch: the recursion above may have reallocated m.nodes
        for (int k : kids) m.nodes[nodeIndex].children.push_back(k);
    }
    return true;
}

bool EmoteFile::parse_frame(uint32_t off, EmoteFrame* out, std::string* err) {
    (void)err;
    if (psb_.kind_at(off) != Kind::Objects) return true;
    if (auto v = psb_.object_member(off, "time")) psb_.read_double(*v, &out->time);
    if (auto v = psb_.object_member(off, "type")) {
        int64_t t = 0;
        psb_.read_int(*v, &t);
        out->type = int(t);
    }
    auto c = psb_.object_member(off, "content");
    if (!c || psb_.kind_at(*c) == Kind::Null) return true;
    out->hasContent = true;
    {
        // File-level sync time (krkr updateSyncTime): max content frame time.
        const float frame_time = static_cast<float>(out->time);
        if (frame_time > syncTime) syncTime = frame_time;
    }
    auto get = [&](const char* k, double* o) {
        auto v = psb_.object_member(*c, k);
        if (v) psb_.read_double(*v, o);
    };
    // Interpolation curves (krkr-spec): zcc/ccc live on content, cc inside mesh.
    auto parse_curve = [&](uint32_t obj, const char* key, bool* has,
                           std::array<double, 2>* c2, std::array<double, 4>* x4,
                           std::array<double, 4>* y4) {
        auto o = psb_.object_member(obj, key);
        if (!o || psb_.kind_at(*o) != Kind::Objects) return;
        *has = true;
        std::vector<uint32_t> l;
        if (auto v = psb_.object_member(*o, "c")) {
            if (psb_.list_items(*v, &l) && l.size() == 2)
                for (int i = 0; i < 2; ++i) psb_.read_double(l[size_t(i)], &(*c2)[size_t(i)]);
        }
        l.clear();
        if (auto v = psb_.object_member(*o, "x")) {
            if (psb_.list_items(*v, &l) && l.size() == 4)
                for (int i = 0; i < 4; ++i) psb_.read_double(l[size_t(i)], &(*x4)[size_t(i)]);
        }
        l.clear();
        if (auto v = psb_.object_member(*o, "y")) {
            if (psb_.list_items(*v, &l) && l.size() == 4)
                for (int i = 0; i < 4; ++i) psb_.read_double(l[size_t(i)], &(*y4)[size_t(i)]);
        }
    };
    parse_curve(*c, "zcc", &out->haszcc, &out->zcc_c, &out->zcc_x, &out->zcc_y);
    parse_curve(*c, "ccc", &out->hasccc, &out->ccc_c, &out->ccc_x, &out->ccc_y);

    // ---- src/icon resolution ------------------------------------------------
    // krkr spec: content.src is a ready path ("src/<source>/<icon>",
    // "motion/<object>/<motion>", "blank/<W:H:OX:OY>", "shape/...", ...),
    // missing src means "layout". win/common: src and icon are separate
    // names and a "motion" member marks a sub-motion reference.
    std::string src_member, icon_member;
    const bool has_src_member = psb_.object_member(*c, "src").has_value();
    if (has_src_member) {
        if (auto v = psb_.object_member(*c, "src"))
            if (auto s = psb_.read_string(*v)) src_member = clean_name(*s);
    }
    if (auto v = psb_.object_member(*c, "icon")) {
        if (auto s = psb_.read_string(*v)) icon_member = clean_name(*s);
    }
    bool has_motion = false;
    if (auto v = psb_.object_member(*c, "motion")) {
        has_motion = true;
        if (psb_.kind_at(*v) == Kind::Objects)
            if (auto t = psb_.object_member(*v, "timeOffset"))
                psb_.read_double(*t, &out->timeOffset);
    }
    if (spec == SpecKind::Krkr) {
        out->path = has_src_member ? src_member : std::string("layout");
        std::string q = out->path;
        const bool src_prefix = q.rfind("src/", 0) == 0;
        if (src_prefix) q = q.substr(4);
        auto starts_token = [&q](const char* tok) {
            const size_t n = std::strlen(tok);
            return q.compare(0, n, tok) == 0 &&
                   (q.size() == n || q[n] == '/' || q[n] == ':');
        };
        if (q == "layout" || q == "clip" || starts_token("shape")) {
            out->src = out->path;
        } else if (starts_token("blank")) {
            out->src = "blank";
            out->icon = q.size() > 6 ? q.substr(6) : std::string();
        } else if (q.rfind("motion/", 0) == 0) {
            const std::string rest = q.substr(7);
            const size_t sl = rest.find('/');
            out->isSubMotion = true;
            out->subObject = sl == std::string::npos ? rest : rest.substr(0, sl);
            out->subMotion = sl == std::string::npos ? std::string() : rest.substr(sl + 1);
            out->src = out->subObject;
            out->icon = out->subMotion;
        } else if (src_prefix) {
            const size_t sl = q.find('/');
            out->src = sl == std::string::npos ? q : q.substr(0, sl);
            out->icon = sl == std::string::npos ? std::string() : q.substr(sl + 1);
        } else {
            out->src = q;
        }
    } else if (!has_src_member) {
        // A content object without a src member is a layout container; the
        // reference loader never synthesises "src/" for it.
        out->path = "layout";
        out->src = "layout";
    } else {
        out->src = src_member;
        out->icon = icon_member;
        if (has_motion) {
            out->isSubMotion = true;
            out->subObject = src_member;
            out->subMotion = icon_member;
            out->path = "motion/" + src_member +
                        (icon_member.empty() ? std::string() : "/" + icon_member);
        } else if (src_member == "blank") {
            out->path = "blank" +
                        (icon_member.empty() ? std::string() : "/" + icon_member);
        } else {
            out->path = "src/" + src_member +
                        (icon_member.empty() ? std::string() : "/" + icon_member);
        }
    }

    if (out->src == "blank") {
        double v[4] = {0, 0, 0, 0};
        int n = 0;
        const char* p = out->icon.c_str();
        bool ok = true;
        while (n < 4 && *p) {
            char* end = nullptr;
            v[n] = std::strtod(p, &end);
            if (end == p) { ok = false; break; }
            ++n;
            if (*end == ':') p = end + 1;
            else if (*end == '\0') p = end;
            else { ok = false; break; }
        }
        if (ok && n == 4 && v[0] > 0 && v[1] > 0) {
            out->hasBlankRegion = true;
            out->blankW = v[0];
            out->blankH = v[1];
            out->blankOx = v[2];
            out->blankOy = v[3];
        }
    }

    if (auto v = psb_.object_member(*c, "mask")) psb_.read_int(*v, &out->mask);
    if (auto v = psb_.object_member(*c, "coord")) {
        std::vector<uint32_t> l;
        if (psb_.list_items(*v, &l) && l.size() >= 3) {
            psb_.read_double(l[0], &out->coordX);
            psb_.read_double(l[1], &out->coordY);
            psb_.read_double(l[2], &out->coordZ);
            out->hasCoord = true;
            // File-level z max (krkr updateZMax): max |coordZ| of coord keys.
            const float z = static_cast<float>(out->coordZ);
            const float az = std::abs(z);
            if (az > zMax) zMax = az;
        }
    }
    if (auto v = psb_.object_member(*c, "angle")) {
        psb_.read_double(*v, &out->angle);
        out->hasAngle = true;
    }
    get("sx", &out->sx);
    get("sy", &out->sy);
    get("zx", &out->zx);
    get("zy", &out->zy);
    get("ox", &out->ox);
    get("oy", &out->oy);
    if (auto v = psb_.object_member(*c, "opa")) {
        double raw = 1.0;
        if (psb_.read_double(*v, &raw)) {
            out->opaRaw = raw;
            out->hasOpa = true;
            // win/common opa is a 0..255 integer, krkr stores 0..1 floats
            out->opa = (spec != SpecKind::Krkr && raw > 1.0) ? raw / 255.0 : raw;
        }
    }
    if (auto v = psb_.object_member(*c, "color")) {
        int64_t t = 0;
        if (psb_.read_int(*v, &t)) {
            out->color = t;
            out->hasColor = true;
        }
    }
    if (auto v = psb_.object_member(*c, "bm")) {
        int64_t t = 0;
        psb_.read_int(*v, &t);
        out->bm = int(t);
    }
    if (auto v = psb_.object_member(*c, "mesh")) {
        if (psb_.kind_at(*v) != Kind::Null) {
            if (auto bp = psb_.object_member(*v, "bp")) {
                if (psb_.kind_at(*bp) != Kind::Null) {
                    std::vector<uint32_t> l;
                    if (psb_.list_items(*bp, &l) && l.size() == 32) {
                        bool ok = true;
                        double tmp = 0;
                        for (int i = 0; i < 32; ++i) {
                            ok = psb_.read_double(l[size_t(i)], &tmp) && ok;
                            out->bp[i] = float(tmp);
                        }
                        out->hasBp = ok;
                    }
                }
            }
            parse_curve(*v, "cc", &out->hascc, &out->cc_c, &out->cc_x, &out->cc_y);
        }
    }
    if (!out->hasBp) {
        // identity 4x4 control grid (unit patch)
        for (int gy = 0; gy < 4; ++gy)
            for (int gx = 0; gx < 4; ++gx) {
                out->bp[(gy * 4 + gx) * 2 + 0] = float(gx) / 3.0f;
                out->bp[(gy * 4 + gx) * 2 + 1] = float(gy) / 3.0f;
            }
    }
    return true;
}

bool EmoteFile::parse_timeline(uint32_t off, std::string* err) {
    (void)err;
    EmoteTimeline tl;
    auto geti = [&](const char* k, int* o) {
        auto v = psb_.object_member(off, k);
        if (v) {
            int64_t x = 0;
            if (psb_.read_int(*v, &x)) *o = int(x);
        }
    };
    if (auto v = psb_.object_member(off, "label"))
        if (auto s = psb_.read_string(*v)) tl.label = *s;
    geti("lastTime", &tl.lastTime);
    geti("loopBegin", &tl.loopBegin);
    geti("loopEnd", &tl.loopEnd);
    geti("diff", &tl.diff);
    if (auto v = psb_.object_member(off, "variableList")) {
        std::vector<uint32_t> items;
        if (psb_.list_items(*v, &items)) {
            for (uint32_t it : items) {
                if (psb_.kind_at(it) != Kind::Objects) continue;
                TimeVar tv;
                if (auto l = psb_.object_member(it, "label"))
                    if (auto s = psb_.read_string(*l)) tv.label = *s;
                if (auto fl = psb_.object_member(it, "frameList")) {
                    std::vector<uint32_t> frs;
                    if (psb_.list_items(*fl, &frs)) {
                        for (uint32_t fo : frs) {
                            if (psb_.kind_at(fo) != Kind::Objects) continue;
                            TimeVarFrame f;
                            if (auto t = psb_.object_member(fo, "time")) psb_.read_double(*t, &f.time);
                            if (auto t = psb_.object_member(fo, "type")) {
                                int64_t ti = 0;
                                psb_.read_int(*t, &ti);
                                f.type = int(ti);
                            }
                            if (auto cn = psb_.object_member(fo, "content")) {
                                if (psb_.kind_at(*cn) != Kind::Null) {
                                    f.hasContent = true;
                                    if (auto e = psb_.object_member(*cn, "easing"))
                                        psb_.read_double(*e, &f.easing);
                                    if (auto v2 = psb_.object_member(*cn, "value"))
                                        psb_.read_double(*v2, &f.value);
                                }
                            }
                            tv.frames.push_back(std::move(f));
                        }
                        std::stable_sort(tv.frames.begin(), tv.frames.end(),
                                         [](const TimeVarFrame& a, const TimeVarFrame& b) {
                                             return a.time < b.time;
                                         });
                    }
                }
                tl.variables.push_back(std::move(tv));
            }
        }
    }
    timelines.push_back(std::move(tl));
    return true;
}

bool EmoteFile::parse_source(uint32_t off, const std::string& name, std::string* err) {
    (void)err;
    auto src = std::make_unique<EmoteSource>();
    src->name = name;
    if (auto t = psb_.object_member(off, "type")) {
        int64_t ti = 0;
        psb_.read_int(*t, &ti);
        src->type = int(ti);
    }
    if (auto v = psb_.object_member(off, "texture")) {
        if (auto t = psb_.object_member(*v, "type"))
            if (auto s = psb_.read_string(*t)) src->textureType = *s;
        {
            double tmp = 0;
            if (auto w = psb_.object_member(*v, "width")) {
                psb_.read_double(*w, &tmp);
                src->textureWidth = int(tmp);
            }
            if (auto h = psb_.object_member(*v, "height")) {
                psb_.read_double(*h, &tmp);
                src->textureHeight = int(tmp);
            }
        }
        int32_t idx = -1;
        bool extra = false;
        if (auto p = psb_.object_member(*v, "pixel"))
            if (psb_.read_resource(*p, &idx, &extra)) {
                src->pixelChunk = idx;
                src->pixelExtra = extra;
            }
    }
    if (auto v = psb_.object_member(off, "icon")) {
        std::vector<std::string> keys;
        std::vector<uint32_t> vals;
        if (psb_.object_entries(*v, &keys, &vals)) {
            for (size_t i = 0; i < keys.size(); ++i) {
                EmoteIcon ic;
                ic.name = keys[i];
                auto get = [&](const char* k, double* o) {
                    auto m = psb_.object_member(vals[i], k);
                    if (m) psb_.read_double(*m, o);
                };
                get("originX", &ic.originX);
                get("originY", &ic.originY);
                get("width", &ic.width);
                get("height", &ic.height);
                get("left", &ic.left);
                get("top", &ic.top);
                if (spec == SpecKind::Krkr) {
                    // krkr-spec: per-icon compressed pixel chunk (+ optional palette)
                    if (auto m = psb_.object_member(vals[i], "compress")) {
                        if (auto s = psb_.read_string(*m)) ic.compress = clean_name(*s);
                    } else {
                        ic.compress = "none";
                    }
                    int32_t idx = -1;
                    bool extra = false;
                    if (auto m = psb_.object_member(vals[i], "pixel"))
                        if (psb_.read_resource(*m, &idx, &extra)) {
                            ic.pixelChunk = idx;
                            ic.pixelExtra = extra;
                        }
                    if (auto m = psb_.object_member(vals[i], "pal")) {
                        ic.hasPal = true;
                        if (psb_.read_resource(*m, &idx, &extra)) {
                            ic.palChunk = idx;
                            ic.palExtra = extra;
                        }
                    }
                }
                if (auto a = psb_.object_member(vals[i], "attr")) {
                    int64_t ai = 0;
                    psb_.read_int(*a, &ai);
                    ic.attr = int(ai);
                }
                if (auto md = psb_.object_member(vals[i], "metadata")) {
                    if (auto z = psb_.object_member(*md, "zorder")) {
                        int64_t zi = 0;
                        psb_.read_int(*z, &zi);
                        ic.zorder = int(zi);
                    }
                }
                if (auto cl = psb_.object_member(vals[i], "clip")) {
                    if (psb_.kind_at(*cl) == Kind::Objects) {
                        ic.hasClip = true;
                        auto cget = [&](const char* k, double* o) {
                            auto m = psb_.object_member(*cl, k);
                            if (m) psb_.read_double(*m, o);
                        };
                        cget("bottom", &ic.clipBottom);
                        cget("left", &ic.clipLeft);
                        cget("right", &ic.clipRight);
                        cget("top", &ic.clipTop);
                    }
                }
                src->icons.push_back(std::move(ic));
            }
        }
    }
    sources.push_back(std::move(src));
    return true;
}

void EmoteFile::apply_attrcomp() {
    for (const PendingRemove& pr : pendingRemovals_) {
        if (pr.value > 0) continue;
        const int obj = find_object(pr.chara);
        if (obj < 0) continue;
        for (const auto& [mn, midx] : objects[size_t(obj)].motions) {
            if (mn != pr.motion) continue;
            if (midx < 0 || midx >= int(motions.size())) continue;
            for (auto& n : motions[size_t(midx)].nodes)
                if (n.label == pr.layer) n.removed = true;
        }
    }
}

int EmoteFile::find_object(const std::string& name) const {
    for (size_t i = 0; i < objects.size(); ++i)
        if (objects[i].name == name) return int(i);
    return -1;
}

int EmoteFile::find_motion(const std::string& object, const std::string& motion) const {
    const int o = find_object(object);
    if (o < 0) return -1;
    for (const auto& [mn, idx] : objects[o].motions)
        if (mn == motion) return idx;
    return -1;
}

int EmoteFile::find_timeline(const std::string& label) const {
    for (size_t i = 0; i < timelines.size(); ++i)
        if (timelines[i].label == label) return int(i);
    return -1;
}

int EmoteMotion::find_node(const std::string& label) const {
    for (int idx : ordered_nodes()) {
        if (idx >= 0 && idx < int(nodes.size()) && nodes[size_t(idx)].label == label)
            return idx;
    }
    return -1;
}

int EmoteFile::find_motion_by_path(const std::string& path) const {
    if (path.rfind("motion/", 0) != 0) return -1;
    const size_t a = 7;
    const size_t slash = path.find('/', a);
    if (slash == std::string::npos) return -1;
    const std::string object = path.substr(a, slash - a);
    size_t end = path.find('/', slash + 1);
    const std::string motion = path.substr(slash + 1,
                                           end == std::string::npos ? end : end - slash - 1);
    return find_motion(object, motion);
}

const EmoteIcon* EmoteFile::find_icon_by_path(const std::string& path,
                                              const EmoteSource** source) const {
    if (source) *source = nullptr;
    if (path.rfind("src/", 0) != 0) return nullptr;
    const size_t a = 4;
    const size_t slash = path.find('/', a);
    if (slash == std::string::npos) return nullptr;
    const std::string src_name = path.substr(a, slash - a);
    size_t end = path.find('/', slash + 1);
    const std::string icon_name = path.substr(slash + 1,
                                              end == std::string::npos ? end : end - slash - 1);
    const EmoteSource* s = find_source(src_name);
    if (!s) return nullptr;
    const EmoteIcon* ic = find_icon(*s, icon_name);
    if (!ic) return nullptr;
    if (source) *source = s;
    return ic;
}

const EmoteVar* EmoteFile::find_var(const std::string& id) const {
    for (const auto& m : motions)
        for (const auto& p : m.parameter)
            if (p.id == id) return &p;
    return nullptr;
}

void EmoteFile::clear_attachments() {
    attachments_.clear();
}

void EmoteFile::add_attachment(EmoteFile* file) {
    if (!file || file == this) return;
    if (std::find(attachments_.begin(), attachments_.end(), file) == attachments_.end())
        attachments_.push_back(file);
}

void EmoteFile::set_attachments(const std::vector<EmoteFile*>& files) {
    attachments_.clear();
    for (EmoteFile* file : files) add_attachment(file);
}

std::vector<const EmoteFile*> EmoteFile::group_files() const {
    std::vector<const EmoteFile*> files;
    files.push_back(this);
    for (EmoteFile* file : attachments_)
        if (file && file != this &&
            std::find(files.begin(), files.end(), file) == files.end())
            files.push_back(file);
    return files;
}

EmoteFile::MotionLookup EmoteFile::find_group_motion(const std::string& object,
                                                     const std::string& motion) const {
    for (const EmoteFile* file : group_files()) {
        const int index = file->find_motion(object, motion);
        if (index < 0 || index >= int(file->motions.size())) continue;
        return {file, &file->motions[size_t(index)], index};
    }
    return {};
}

EmoteFile::MotionLookup EmoteFile::find_group_motion_by_path(const std::string& path) const {
    if (path.rfind("motion/", 0) != 0) return {};
    const size_t start = 7;
    const size_t slash = path.find('/', start);
    if (slash == std::string::npos) return {};
    const std::string object = clean_name(path.substr(start, slash - start));
    const size_t end = path.find('/', slash + 1);
    const std::string motion = clean_name(
        path.substr(slash + 1, end == std::string::npos ? end : end - slash - 1));
    return find_group_motion(object, motion);
}

const EmoteTimeline* EmoteFile::find_group_timeline(const std::string& label) const {
    const std::string wanted = clean_name(label);
    for (const EmoteFile* file : group_files()) {
        for (const auto& timeline : file->timelines)
            if (clean_name(timeline.label) == wanted) return &timeline;
    }
    return nullptr;
}

const EmoteVar* EmoteFile::find_group_var(const std::string& id) const {
    const std::string key = clean_name(id);
    for (const EmoteFile* file : group_files())
        if (const EmoteVar* var = file->find_var(key)) return var;
    return nullptr;
}

float EmoteFile::group_z_max() const {
    float result = 0.0f;
    for (const EmoteFile* file : group_files())
        if (file->zMax > result) result = file->zMax;
    return result;
}

int emote_select_frame(const std::vector<EmoteFrame>& frames, double tick, bool shapeNode,
                       int* contentNext) {
    if (contentNext) *contentNext = -1;
    int cur = -1;
    int next = -1;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].time > tick) {
            next = int(i);
            break;
        }
        cur = int(i);
    }
    if (cur < 0) return -1;
    // Terminal content-less key: keep the previous content frame's geometry
    // when it is a container/shape marker, otherwise playback ends.
    if (!frames[size_t(cur)].hasContent && next < 0) {
        for (int i = cur - 1; i >= 0; --i) {
            if (!frames[size_t(i)].hasContent) continue;
            if (emote_frame_retains_geometry(frames[size_t(i)].src, shapeNode)) cur = i;
            break;
        }
    }
    if (next >= 0 && frames[size_t(next)].hasContent && contentNext)
        *contentNext = next;
    return cur;
}

int emote_timeline_last_time(const EmoteTimeline& tl) {
    int last = tl.lastTime;
    if (last < 0 && !(tl.loopBegin >= 0 && tl.loopEnd > tl.loopBegin)) {
        for (const auto& variable : tl.variables)
            for (const auto& frame : variable.frames)
                last = std::max(last, int(std::ceil(frame.time)) - 1);
    }
    return last;
}

bool emote_sample_track(const TimeVar& track, double t, double* out) {
    if (track.frames.empty()) return false;
    int cur = -1;
    for (size_t i = 0; i < track.frames.size(); ++i) {
        if (track.frames[i].time <= t) cur = int(i);
        else break;
    }
    if (cur < 0) return false;
    // A type-0 frame only marks the END of a segment; the previous content key
    while (cur >= 0 && !track.frames[size_t(cur)].hasContent) --cur;
    if (cur < 0) return false;
    const TimeVarFrame& f = track.frames[size_t(cur)];
    double v = f.value;
    if (cur + 1 < int(track.frames.size())) {
        const TimeVarFrame& g = track.frames[size_t(cur) + 1];
        // Timeline content keys interpolate toward the next content key
        // using their authored easing; node-motion hold/linear keys live on
        // EmoteFrameType instead.
        const bool interp = (f.type != 2 || g.type == 2);
        if (g.hasContent && interp && g.time > f.time) {
            v = f.value + (g.value - f.value) * (t - f.time) / (g.time - f.time);
        }
    }
    *out = v;
    return true;
}

bool emote_sample_timeline(const TimeVar& track, double tick, double initial, bool instant,
                           double* out) {
    const auto& fr = track.frames;
    if (fr.empty()) return false;
    int cur = -1;
    int next = -1;
    double prev = initial;
    for (size_t i = 0; i < fr.size(); ++i) {
        if (fr[i].time > tick) {
            next = int(i);
            break;
        }
        if (cur >= 0 && fr[size_t(cur)].hasContent) prev = fr[size_t(cur)].value;
        cur = int(i);
    }
    if (cur < 0) return false;
    // Terminal empty key only delimits the duration: the last content key's
    // value is what the loop rests on (reference timelineValue). Interior
    // empty keys hide the channel for that segment.
    if (!fr[size_t(cur)].hasContent) {
        if (cur + 1 != int(fr.size())) return false;
        for (int i = cur; i >= 0; --i)
            if (fr[size_t(i)].hasContent) {
                *out = fr[size_t(i)].value;
                return true;
            }
        return false;
    }
    double v = fr[size_t(cur)].value;
    // A timeline key names the value to REACH just before the next key, so its
    // easing interpolation spans [cur.time, next.time - 1].
    if (!instant && next >= 0 && fr[size_t(next)].time > fr[size_t(cur)].time + 1.0) {
        const double span = fr[size_t(next)].time - fr[size_t(cur)].time - 1.0;
        double r = std::clamp((tick - fr[size_t(cur)].time) / span, 0.0, 1.0);
        const double e = fr[size_t(cur)].easing;
        if (e != 0.0) r = std::pow(r, e >= 0 ? 1 + e : 1 / (1 - e));
        v = prev + (v - prev) * r;
    }
    *out = v;
    return true;
}

bool emote_sample_track_loop(const TimeVar& track, double t, double initial, double* out) {
    return emote_sample_timeline(track, t, initial, false, out);
}

const EmoteSource* EmoteFile::find_source(const std::string& name) const {
    for (const auto& s : sources)
        if (s->name == name) return s.get();
    return nullptr;
}

const EmoteIcon* EmoteFile::find_icon(const EmoteSource& src, const std::string& icon) const {
    for (const auto& ic : src.icons)
        if (ic.name == icon) return &ic;
    return nullptr;
}

bool EmoteFile::ensure_atlas(EmoteSource* src, std::string* err) const {
    if (src->rgbaDecoded) return true;
    const uint8_t* bytes = nullptr;
    size_t byte_len = 0;
    if (src->pixelChunk < 0 ||
        !psb_.chunk_bytes(size_t(src->pixelChunk), src->pixelExtra, &bytes, &byte_len))
        return false;
    if (src->textureType == "DXT5") {
        if (!decode_bc3(bytes, src->textureWidth, src->textureHeight, &src->rgba))
            return false;
    } else if (src->textureType == "BC7") {
        // 甜蜜女友3 E-mote atlases are BC7/BPTC (16 bytes per
        // 4x4 block; full-width block rows — atlases here are 4096/2048
        // wide, always a multiple of 4). Block rows are independent, so
        // the decode fans out across threads (a 4096x4096 atlas decodes
        // ~8x faster on an 8-core host).
        if (src->textureWidth % 4 != 0 || src->textureHeight % 4 != 0)
            return false;
        const size_t bw = size_t(src->textureWidth) / 4;
        const size_t bh = size_t(src->textureHeight) / 4;
        const size_t need = bw * bh * 16;
        if (byte_len < need) return false;
        src->rgba.resize(size_t(src->textureWidth) * size_t(src->textureHeight) * 4);
        uint8_t* out = src->rgba.data();
        const uint8_t* in = bytes;
        std::atomic<bool> ok{true};
        parallel_rows(bh, 16, [&](size_t by0, size_t by1) {
            for (size_t by = by0; by < by1; ++by) {
                for (size_t bx = 0; bx < bw; ++bx) {
                    uint8_t px[64];
                    const uint8_t* blk = in + (by * bw + bx) * 16;
                    if (!bc7_decode_block(blk, px)) {
                        ok.store(false, std::memory_order_relaxed);
                        return;
                    }
                    for (int ty = 0; ty < 4; ++ty) {
                        uint8_t* dst =
                            out +
                            ((by * 4 + size_t(ty)) * size_t(src->textureWidth) + bx * 4) * 4;
                        std::memcpy(dst, px + ty * 16, 16);
                    }
                }
            }
        });
        if (!ok.load(std::memory_order_relaxed)) return false;
    } else if (src->textureType == "RGBA8") {
        const size_t need = size_t(src->textureWidth) * src->textureHeight * 4;
        if (byte_len < need) return false;
        src->rgba.assign(bytes, bytes + need);
        if (spec != SpecKind::Common)
        {
            for (size_t i = 0; i < need; i += 4)
                std::swap(src->rgba[i + 0], src->rgba[i + 2]);
        }
    } else if (src->textureType == "L8" || src->textureType == "A8L8") {
        // Luminance masks (D3DFMT_L8 / A8L8): 1 or 2 bytes per texel, RGBA
        // output expands luminance to RGB and (for A8L8) the high byte to A.
        const int bpp = src->textureType == "A8L8" ? 2 : 1;
        const size_t px = size_t(src->textureWidth) * src->textureHeight;
        if (byte_len < px * size_t(bpp)) return false;
        src->rgba.resize(px * 4);
        for (size_t i = 0; i < px; ++i)
        {
            const uint8_t l = bytes[i * size_t(bpp)];
            const uint8_t a = bpp == 2 ? bytes[i * 2 + 1] : l;
            src->rgba[i * 4 + 0] = l;
            src->rgba[i * 4 + 1] = l;
            src->rgba[i * 4 + 2] = l;
            src->rgba[i * 4 + 3] = a;
        }
    } else {
        if (err) *err = "emote: unsupported atlas type " + src->textureType;
        return false;
    }
    src->rgbaDecoded = true;
    return true;
}

bool EmoteFile::read_icon_image(const EmoteSource& src, const EmoteIcon& ic, uint8_t* buff,
                                uint32_t buffSize, uint32_t pitch) const {
    // krkr-spec icons carry their own pixel chunk (+ optional palette); win/
    // common icons crop an RGBA8 row from the source atlas texture.
    const int32_t pixel_chunk = spec == SpecKind::Krkr ? ic.pixelChunk : src.pixelChunk;
    if (pixel_chunk < 0) return false;
    const bool pixel_extra = spec == SpecKind::Krkr ? ic.pixelExtra : src.pixelExtra;
    const uint8_t* srcbuff = nullptr;
    size_t src_len = 0;
    if (!psb_.chunk_bytes(size_t(pixel_chunk), pixel_extra, &srcbuff, &src_len)) return false;
    const std::string& compress = ic.compress;
    if (compress == "RL") {
        if (ic.palChunk > -1) {
            const uint8_t* palbuff = nullptr;
            size_t palSize = 0;
            if (!psb_.chunk_bytes(size_t(ic.palChunk), ic.palExtra, &palbuff, &palSize))
                return false;
            auto copyPaletteColor = [&](uint8_t* dst, uint8_t colorIndex) {
                const uint32_t paletteOffset = (uint32_t)colorIndex * 4;
                if (paletteOffset + 4 > palSize) {
                    std::memset(dst, 0, 4);
                    return;
                }
                std::memcpy(dst, palbuff + paletteOffset, 4);
            };
            uint32_t currSize = 0;
            const uint8_t* currPtr = srcbuff;
            const uint8_t* endPtr = currPtr + src_len;
            uint8_t* currDst = buff;
            while (currPtr < endPtr && currSize < buffSize) {
                int current = *currPtr;
                currPtr++;
                int count;
                if ((current & 0x80) != 0) { // Redundant
                    count = (current ^ 0x80) + 3;
                    if (currPtr >= endPtr) break;
                    uint8_t coloridx = *currPtr;
                    currPtr += 1;
                    for (int i = 0; i < count; i++) {
                        if (currSize + 4 > buffSize) break;
                        copyPaletteColor(currDst, coloridx);
                        currDst += 4;
                        currSize += 4;
                    }
                } else { // not redundant
                    count = (current + 1);
                    if (currSize + count * 4 > buffSize) count = (buffSize - currSize) / 4;
                    for (int i = 0; i < count; i++) {
                        if (currPtr + i >= endPtr) {
                            count = i;
                            break;
                        }
                        copyPaletteColor(currDst + i * 4, *(currPtr + i));
                    }
                    currPtr += count;
                    currDst += count * 4;
                    currSize += count * 4;
                }
            }
        } else {
            uint32_t currSize = 0;
            const uint8_t* currPtr = srcbuff;
            const uint8_t* endPtr = currPtr + src_len;
            uint8_t* currDst = buff;
            while (currPtr < endPtr && currSize < buffSize) {
                int current = *currPtr;
                currPtr++;
                int count;
                if ((current & 0x80) != 0) { // Redundant
                    count = (current ^ 0x80) + 3;
                    if (currPtr + 4 > endPtr) break;
                    uint32_t color = 0;
                    std::memcpy(&color, currPtr, 4);
                    currPtr += 4;
                    for (int i = 0; i < count; i++) {
                        if (currSize + 4 > buffSize) break;
                        std::memcpy(currDst, &color, 4);
                        currDst += 4;
                        currSize += 4;
                    }
                } else { // not redundant
                    count = (current + 1) * 4;
                    if (currSize + count > buffSize) count = buffSize - currSize;
                    if (currPtr + count > endPtr) count = int(endPtr - currPtr);
                    if (count <= 0) break;
                    std::memcpy(currDst, currPtr, size_t(count));
                    currPtr += count;
                    currDst += count;
                    currSize += count;
                }
            }
        }
    } else if (compress == "none") {
        if (ic.palChunk >= 0) {
            // Uncompressed indexed images still require palette expansion.
            if (ic.width <= 0 || ic.height <= 0 || pitch == 0) return false;
            const uint8_t* palbuff = nullptr;
            size_t palSize = 0;
            if (!psb_.chunk_bytes(size_t(ic.palChunk), ic.palExtra, &palbuff, &palSize))
                return false;
            const uint32_t width = static_cast<uint32_t>(ic.width);
            const uint32_t pixelCount = std::min(
                static_cast<uint32_t>(src_len),
                static_cast<uint32_t>(ic.width * ic.height));
            for (uint32_t i = 0; i < pixelCount; ++i) {
                const size_t destination = static_cast<size_t>(i / width) * pitch +
                                           static_cast<size_t>(i % width) * 4;
                if (destination + 4 > buffSize) break;
                const size_t paletteOffset = static_cast<size_t>(srcbuff[i]) * 4;
                if (paletteOffset + 4 <= palSize)
                    std::memcpy(buff + destination, palbuff + paletteOffset, 4);
                else
                    std::memset(buff + destination, 0, 4);
            }
        } else {
            uint32_t cpySize = std::min(static_cast<uint32_t>(src_len), buffSize);
            std::memcpy(buff, srcbuff, cpySize);
        }
    } else if (spec != SpecKind::Krkr) {
        const int bpp = src.textureType == "RGBA8" ? 4
                        : src.textureType == "A8L8" ? 2
                        : src.textureType == "L8" ? 1 : 0;
        if (bpp == 0) return false;
        const double texW = src.textureWidth;
        const double texH = src.textureHeight;
        const double left = ic.left, top = ic.top;
        const double x0 = std::min(left + ic.width, texW) - left;
        const double y0 = std::min(top + ic.height, texH) - top;
        if (left < 0 || top < 0 || x0 < 0 || y0 < 0 || pitch == 0) return false;
        const size_t start = (size_t(top * texW) + size_t(left)) * size_t(bpp);
        const uint32_t cppitch =
            std::min(static_cast<uint32_t>(x0) * 4, pitch);
        const uint32_t height = std::min(static_cast<uint32_t>(y0), buffSize / pitch);
        const size_t stride = size_t(texW) * size_t(bpp);
        const uint32_t width = cppitch / 4;
        for (uint32_t i = 0; i < height; i++) {
            if (start + size_t(i) * stride + size_t(width) * size_t(bpp) > src_len) break;
            const uint8_t* sp = srcbuff + start + i * stride;
            uint8_t* dp = buff + i * pitch;
            if (bpp == 4) {
                std::memcpy(dp, sp, cppitch);
                continue;
            }
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t l = sp[size_t(x) * size_t(bpp)];
                const uint8_t a = bpp == 2 ? sp[size_t(x) * 2 + 1] : l;
                dp[x * 4 + 0] = l;
                dp[x * 4 + 1] = l;
                dp[x * 4 + 2] = l;
                dp[x * 4 + 3] = a;
            }
        }
    } else {
        return false;
    }
    return true;
}

bool EmoteFile::decode_icon_rgba(const EmoteSource& src, const EmoteIcon& ic,
                                 std::vector<uint8_t>* rgba) const {
    if (rgba == nullptr) return false;
    const int w = static_cast<int>(ic.width);
    const int h = static_cast<int>(ic.height);
    if (w <= 0 || h <= 0) return false;
    const uint32_t pitch = static_cast<uint32_t>(w) * 4;
    const uint32_t size = pitch * static_cast<uint32_t>(h);
    rgba->assign(size, 0);
    if (!read_icon_image(src, ic, rgba->data(), size, pitch)) return false;
    // read_icon_image keeps the file's byte order (colorType 0 = BGRA, used
    // by krkr/win specs); runtime textures want RGBA.
    if (colorType() == 0) {
        for (size_t i = 0; i + 3 < rgba->size(); i += 4)
            std::swap((*rgba)[i], (*rgba)[i + 2]);
    }
    return true;
}

} // namespace nimbus::emote
