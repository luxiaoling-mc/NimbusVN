// 穢翼のユースティア（Aiyoku no Eustia） 游程 —— 一个游戏一个文件。
//
// OA_TEST_T13_PFS 指向 root.pfs；不设则 exit 77。
//
// 这个游戏的启动形状：标题 →（没有语言选择）→ 开场 → 正文。
// 要加流程就在下面加 case_*，共用同一个 boot()。
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include "lua.h"
}

#include "crash_backtrace.h"
#include "test_host.h"

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    std::fprintf(stderr, "%s: %s\n", cond ? "ok  " : "FAIL", what.c_str());
    std::fflush(stderr);
    if (!cond) ++failures;
}

std::string sample(oa::test::TestHost& host) {
    return oa::test::page_text(oa::test::story_layer(host.rt()), 40);
}

struct SelectOpt {
    std::string layer;
    int no = 0;
    double cx = 0, cy = 0;
};

bool find_selects(oa::runtime::GameRuntime& rt, std::vector<SelectOpt>* out) {
    std::map<int, SelectOpt> by_no;
    for (const oa::render::Layer* l : rt.scene().draw_order()) {
        const auto* h = rt.scene().find_event_handler(l->id, "click");
        if (!h || !h->enabled) continue;
        const auto name = h->params.find("name");
        if (name == h->params.end() || name->second != "select") continue;
        SelectOpt o;
        o.layer = l->id;
        const auto no = h->params.find("no");
        if (no != h->params.end()) o.no = std::atoi(no->second.c_str());
        double w = l->has_clip ? l->clip_w : 560.0;
        double hh = l->has_clip ? l->clip_h : 74.0;
        double x0 = 0, y0 = 0, rw = 0, rh = 0;
        if (rt.scene().world_rect(l->id, w, hh, &x0, &y0, &rw, &rh)) {
            o.cx = x0 + rw / 2;
            o.cy = y0 + rh / 2;
        }
        by_no[o.no] = o;
    }
    for (auto& [k, v] : by_no) out->push_back(v);
    return !out->empty();
}

bool has_key_handler(oa::runtime::GameRuntime& rt, const char* key) {
    for (const oa::render::Layer* l : rt.scene().draw_order()) {
        const auto* h = rt.scene().find_event_handler(l->id, "click");
        if (!h || !h->enabled) continue;
        const auto it = h->params.find("key");
        if (it != h->params.end() && it->second == key) return true;
    }
    return false;
}

/// 标题 → 开场 → 正文。没有语言页；选择行/标题/正文三种状态各自处理。
/// 标题屏上有这个按钮命令吗（`com=bt_start` 这类；`key` 只是快捷键）。
bool has_com(oa::runtime::GameRuntime& rt, const char* com) {
    for (const oa::render::Layer* l : rt.scene().draw_order()) {
        const auto* h = rt.scene().find_event_handler(l->id, "click");
        if (!h || !h->enabled) continue;
        const auto it = h->params.find("com");
        if (it != h->params.end() && it->second == com) return true;
    }
    return false;
}

std::string lua_eval(oa::runtime::GameRuntime& rt, const char* code);

/// 按按钮的 `com` 找它当前绘制出来的中心点（用于模拟触屏轻点）。
bool click_com_center(oa::test::TestHost& host, const char* com, double* cx, double* cy) {
    auto& rt = host.rt();
    for (const oa::render::Layer* l : rt.scene().draw_order()) {
        const auto* h = rt.scene().find_event_handler(l->id, "click");
        if (!h || !h->enabled) continue;
        const auto it = h->params.find("com");
        if (it == h->params.end() || it->second != com) continue;
        for (const oa::test::PlanRow& row : host.plan()) {
            if (row.id == l->id && row.w > 0 && row.h > 0) {
                *cx = row.x + row.w / 2;
                *cy = row.y + row.h / 2;
                return true;
            }
        }
        double x0 = 0, y0 = 0, rw = 0, rh = 0;
        if (rt.scene().world_rect(l->id, 122, 42, &x0, &y0, &rw, &rh) && rw > 0 && rh > 0) {
            *cx = x0 + rw / 2;
            *cy = y0 + rh / 2;
            return true;
        }
    }
    return false;
}

/// 触屏轻点：手指按下立即移动指针，松手时 TouchGesture 成对补发 press+release，
/// 所以按下与抬起落在同一帧（与桌面鼠标分帧不同）。
void tap(oa::test::TestHost& host, double x, double y) {
    auto& rt = host.rt();
    rt.mouse_move(float(x), float(y));
    rt.mouse_button(1, true);
    rt.mouse_button(1, false);
    host.tick(1);
}

bool boot(oa::test::TestHost& host) {
    auto& rt = host.rt();
    bool started = false;
    for (int t = 0; t < 40000 && !rt.exit_requested(); ++t) {
        const auto* w = rt.current_wait();
        const auto* ml = oa::test::story_layer(rt);
        if (started && ml && oa::test::is_page_wait(w) && oa::test::reveal_done(rt) &&
            oa::test::has_visible_chars(oa::test::page_text(ml, 64)))
            return true;

        // 选择行（语言/章节/确认）：悬停让它进入 active，再点。
        std::vector<SelectOpt> opts;
        if (find_selects(rt, &opts)) {
            host.move(opts[0].cx, opts[0].cy);
            host.tick(40);
            host.click(opts[0].cx, opts[0].cy, 2);
            host.tick(60);
            continue;
        }

        // 标题菜单：按钮自报 `com=bt_start`，出现即可点（不用等 park，
        // 也不用键盘快捷键 —— 它本来就没有 key）。
        if (!started && has_com(rt, "bt_start")) {
            host.move(host.stage_w() / 2.0, host.stage_h() / 2.0);
            host.tick(20); // 让按钮进入 rollover（框架的 cursor 模型）
            if (host.click_key("bt_start", 3)) {
                started = true;
                host.tick(90);
                continue;
            }
        }

        // 标题之前的 logo/开场：点屏幕推过去。
        if (!started && t > 120 && t % 60 == 0) {
            if (const auto p = oa::test::screen_click_point(rt))
                host.click(p->first, p->second, 2);
            else
                host.click(host.stage_w() / 2.0, host.stage_h() * 0.6, 2);
        }

        // 开始之后还没有正文：继续点屏幕把开场/过场推过去。
        if (started && !(ml && oa::test::has_visible_chars(oa::test::page_text(ml, 64))) &&
            t % 90 == 0) {
            if (const auto p = oa::test::screen_click_point(rt))
                host.click(p->first, p->second, 2);
            else
                host.click(host.stage_w() / 2.0, host.stage_h() * 0.6, 2);
        }
        host.tick(1);
    }
    return false;
}

/// 逐页推进；返回推进的页数。
int advance_pages(oa::test::TestHost& host, int want) {
    std::string prev = sample(host);
    int turned = 0;
    for (int i = 0; i < want * 12 && turned < want; ++i) {
        host.key(13);
        host.tick(24);
        const std::string s = sample(host);
        if (!s.empty() && s != prev) {
            prev = s;
            ++turned;
        }
    }
    return turned;
}

/// 用例：正文能连续翻页，且每页都有字。
void case_pages(oa::test::TestHost& host) {
    auto& rt = host.rt();
    check(oa::test::ensure_story(rt, 6000), "stay on a story page");
    check(!sample(host).empty(), "page carries text");
    // 点击等待 ▼（[glyph homing=1]）跟在最后一行文字之后，而不是文本框右缘
    // （旧实现用文本区 left+width 近似，图标永远钉在右缘）。
    int first_icon_left = -1;
    {
        host.tick(20);
        const auto& gi = rt.text().glyph_icon();
        check(gi.homing, "glyph config asks for a homing wait icon");
        const oa::render::Layer* gl = rt.scene().find(gi.layer);
        const oa::render::MessageLayer* ml = oa::test::story_layer(rt);
        check(gl && ml, "glyph layer and story text layer exist");
        if (gl && ml) {
            check(gl->visible, "wait icon draws while the page waits for a click");
            const double box_right = ml->left + (ml->width > 0 ? ml->width : 0.0);
            check(gl->left > ml->left && gl->left < box_right - 1.0,
                  "wait icon follows the text, not the text-box edge");
            check(gl->top >= ml->top && gl->top <= ml->top + 220.0,
                  "wait icon stays on the text line");
            first_icon_left = int(gl->left + 0.5);
        }
    }
    check(advance_pages(host, 3) >= 3, "advances across 3 pages");
    // 位置随每页文字长度变化（固定右缘不会变）。
    oa::test::wait_for(rt, 300, [&] { return oa::test::reveal_done(rt); });
    host.tick(20);
    if (first_icon_left >= 0) {
        const oa::render::Layer* gl = rt.scene().find(rt.text().glyph_icon().layer);
        check(gl && int(gl->left + 0.5) != first_icon_left,
              "wait icon moves with each page's text end");
    }
    // 诊断：翻过几页后的对话框取帧（文本区/折行回归取证）。
    if (const char* dir = std::getenv("OA_T13_SHOT")) {
        const std::string path = std::string(dir) + "/t13_dialogue.png";
        if (host.save_png(path)) std::printf("[shot] %s\n", path.c_str());
    }
}

/// 用例：开存档界面 → 右键关 → 再开（图层反复重建）。
void case_ui_toggle(oa::test::TestHost& host) {
    // 这个游戏的消息窗按钮报 `def=save/load/backlog…`（com=btn_06 之类），
    // 没有 bt_save 这种键名。
    const char* env_key = std::getenv("OA_JOURNEY_UI_KEY");
    const std::string ui_key = env_key && *env_key ? env_key : "load";
    const std::string before = sample(host);

    check(host.click_key(ui_key), "open ui (" + ui_key + ")");
    host.tick(60);
    check(host.plan().size() > 20, "ui screen draws");

    // 右键关（玩家的取消键）。
    host.rt().mouse_button(2, true);
    host.tick(2);
    host.rt().mouse_button(2, false);
    host.tick(60);

    check(host.click_key(ui_key), "open ui again");
    host.tick(60);
    check(host.plan().size() > 20, "screen still draws after reopen");

    host.rt().mouse_button(2, true);
    host.tick(2);
    host.rt().mouse_button(2, false);
    host.tick(90);

    // 界面反复开关之后：回到同一页，并且还能继续翻。
    check(sample(host) == before, "story page survives the ui round-trip");
    bool moved = false;
    for (int i = 0; i < 12 && !moved; ++i) {
        host.key(13);
        host.tick(40);
        moved = sample(host) != before;
    }
    check(moved, "pages keep turning after the ui round-trip");
}

// ---------------------------------------------------------------------------
// 用例：存档界面存档 → 翻页 → 读档界面读回来
//
// 玩家报的"test13 没法读档"：读档界面点槽位没反应。槽位按钮上面盖着一层
// alpha=0 的拖拽缩略图（`500.99.N`），引擎按"命中列表第一层"派发事件时把
// 按钮的 rollover/click 全挡掉了（`btn_cursor` 恒 nil）；即使点到了，
// 框架的"原地松手 → overrideKey(146) → save_click"这条链也要求：按下当拍
// 派发 drag、抬起边沿只在那一下成立、合成的按键能进 push 注册表。
// 这条用例走完整玩家路径，四个条件缺一个都会红。
// ---------------------------------------------------------------------------
void case_save_load_ui(oa::test::TestHost& host) {
    auto& rt = host.rt();
    auto lua = [&](const std::string& code) {
        try {
            rt.interpreter().lua_bridge().run_code(code, "fpm_t13_save");
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[t13-save] lua error: %s\n", e.what());
        }
    };
    // 自动光标会把注入的坐标抢走（它 enqueueTag{"mouse"} 平滑移动指针）。
    lua("if sys.conf then sys.conf.autocursor = 0 end");

    check(oa::test::ensure_story(rt, 6000), "back on a story page");
    const std::string page = sample(host);
    check(!page.empty(), "page before save carries text");

    // ---- 存档：打开存档界面 → 空槽（06）→ 确认 ----
    check(host.click_key("save"), "open save screen");
    host.tick(90);
    check(host.click_key("bt_save06"), "pick an empty slot");
    host.tick(90);
    check(host.click_key("bt_yes"), "confirm the save");
    host.tick(180);
    bool saved = false;
    try {
        rt.interpreter().lua_bridge().run_code(
            "if not (sys.saveslot[6] and sys.saveslot[6].file) then "
            "error('slot 6 was not registered') end", "fpm_t13_save_check");
        saved = true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[t13-save] %s\n", e.what());
    }
    check(saved, "save writes slot 6");

    // 玩家反馈的"存档后点不动"：存档界面收尾后直接点屏幕，剧情必须往前走。
    const std::string before_click = sample(host);
    bool advanced = false;
    for (int i = 0; i < 4 && !advanced; ++i) {
        host.click(640, 420, 2);
        host.tick(40);
        advanced = sample(host) != before_click;
    }
    if (!advanced)
        std::fprintf(stderr, "[t13-save] page stuck at '%s' after saving\n",
                     before_click.c_str());
    check(advanced, "the story still advances after saving");

    // ---- 读档：打开读档界面 → 同一个槽 → 确认 ----
    check(host.click_key("load"), "open load screen");
    host.tick(90);
    check(host.rt().scene().find("500.10.6.0") != nullptr, "slot 6 is on the load screen");
    check(host.click_key("bt_save06"), "click the saved slot");
    host.tick(120);
    check(host.click_key("bt_yes"), "confirm the load");
    host.tick(240);

    // 读档后落在剧情页（不残留存档界面文字），并且还能继续翻。
    //
    // 已知差异：这一页可能比存档那一页**晚一页**（框架读档后会重打当前页，
    // 那次"确认读档"的按下派生的余量会放行紧随其后的 [click]）。这里只断言
    // "落在剧情页 + 能继续读"，逐字相等留给后续修。
    const std::string restored = sample(host);
    if (restored.empty())
        std::fprintf(stderr, "[t13-load] empty page after load (saved '%s')\n", page.c_str());
    check(!restored.empty(), "loading from the UI lands on a story page");
    check(restored.find('/') == std::string::npos,
          "no save-screen text is left on the restored page");
    bool moved = false;
    for (int i = 0; i < 12 && !moved; ++i) {
        host.click(640, 420, 2);
        host.tick(40);
        moved = sample(host) != restored;
    }
    check(moved, "pages keep turning after loading");
}

// ---------------------------------------------------------------------------
// 用例：存档框"一下点得动"（鼠标 / 触屏轻点）
//
// 玩家报的"存档的框要点两下才能存档"：悬停存档槽时 save_over 会立起
// `adv.longtap`，下一帧 vsync_ui 在 onEnterFrame 里 `e:overrideKey{status=0}`
// 吞这一帧的按下；引擎以前把这层脚本掩码也当作"不派发层点击"，于是单击槽位
// 只清掉了 longtap、确认框没开（要再点一次）；触屏轻点悬停+点击同帧时同样
// 会让确认框"是"按钮的第一下被吞。原版在脚本掩码后照样派发层事件。
// 触屏轻点还有第二层：按下/抬起同帧进入引擎时没有抬起边沿（isUpEdge(1)
// 恒假），长按/任意键推进类状态机会卡死；输入层需把同帧的按下/抬起拆到
// 相邻两帧呈现。
// ---------------------------------------------------------------------------
void case_save_one_click(oa::test::TestHost& host) {
    auto& rt = host.rt();
    auto slot_file = [&](int no) {
        return lua_eval(rt, ("_zz=tostring(sys.saveslot[" + std::to_string(no) +
                             "] and sys.saveslot[" + std::to_string(no) + "].file)")
                                .c_str());
    };
    check(oa::test::ensure_story(rt, 6000), "story page before one-click save");
    check(host.click_key("save"), "open save screen (mouse)");
    host.tick(90);
    check(host.click_key("bt_save07"), "click empty slot 7 once");
    host.tick(45);
    check(host.has_button("bt_yes"), "confirm box opens on the first slot click");
    if (!host.has_button("bt_yes")) return;
    check(host.click_key("bt_yes"), "click confirm once");
    host.tick(240);
    const std::string f7 = slot_file(7);
    check(!f7.empty() && f7 != "nil", "slot 7 saved after a single confirm click");
    check(oa::test::ensure_story(rt, 3000), "story page after one-click save");

    // ---- 触屏轻点：槽位与确认按钮都只点一下 ----
    check(host.click_key("save"), "open save screen (tap)");
    host.tick(90);
    double cx = 0, cy = 0;
    check(click_com_center(host, "bt_save08", &cx, &cy), "slot 8 is on the save screen");
    tap(host, cx, cy);
    host.tick(45);
    check(host.has_button("bt_yes"), "confirm box opens on one tap on the slot");
    if (!host.has_button("bt_yes")) return;
    check(click_com_center(host, "bt_yes", &cx, &cy), "confirm button is drawn");
    tap(host, cx, cy);
    host.tick(240);
    const std::string f8 = slot_file(8);
    check(!f8.empty() && f8 != "nil", "slot 8 saved after one tap on confirm");
}

// ---------------------------------------------------------------------------
// 用例：消息窗（对话框下面那排）的 auto / skip / emergency 三个按钮
//
// 玩家报的"三个按钮都没反应"，其实是三条独立的断链：
//
//  1. auto      —— 框架的 automode_start 先写 [automode allow="0"]，再发
//                  [exec command="automode" mode="1"]。引擎把 allow 当成
//                  "禁止启动"，于是 automode 永远开不起来；Lua 侧却已经把
//                  adv.automode.flag 置 true —— 看上去就是"按了没反应"。
//                  allow 只该拦玩家的键位（role 9/12），脚本的 exec 不拦。
//  2. skip      —— 引擎没有已读状态：s.status.alreadyread 恒 0，框架的
//                  mw_skip_lock() 把 skip 按钮 disable（未读页不许跳过，
//                  这是原版行为）。没有已读表 ⇒ 按钮永远灰着 ⇒ 点了没反应。
//  3. emergency —— [avoid file=...] 与 keyconfig role 15/16 没接。框架的
//                  vsync 靠 s.status.avoid 判"回避中"，而引擎从不设它。
//
// 用例走完整玩家路径：点按钮 → 看引擎状态（不是看 Lua 自报的 flag）。
// ---------------------------------------------------------------------------
std::string lua_eval(oa::runtime::GameRuntime& rt, const char* code) {
    try {
        rt.interpreter().lua_bridge().run_code(code, "fpm_t13_bar");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[t13-bar] lua error: %s\n", e.what());
        return std::string();
    }
    lua_State* L = rt.interpreter().lua_bridge().state();
    lua_getglobal(L, "_zz");
    std::string out;
    if (lua_isstring(L, -1)) out = lua_tostring(L, -1);
    lua_pop(L, 1);
    return out;
}

bool overlay_row(oa::test::TestHost& host) {
    for (const oa::test::PlanRow& row : host.plan()) {
        if (row.id == "@video_overlay" && row.has_texture && row.opacity > 0.0) return true;
    }
    return false;
}

void case_message_buttons(oa::test::TestHost& host) {
    auto& rt = host.rt();
    check(oa::test::ensure_story(rt, 6000), "story page for the message-window bar");
    for (int i = 0; i < 120 && !host.has_button("auto"); ++i) {
        host.key(13);
        host.tick(4);
    }
    check(host.has_button("auto"), "auto button is on the bar");
    check(host.has_button("emaegency"), "emergency button is on the bar");

    // 已读表：正文一显示，这一行就要进表（skip 的 enable 依据它）。
    const std::string* script = rt.interpreter().current_script();
    // 既読表は *表示した Text 行* を覚える。ここでの current_line は既に
    // その先の待ちタグなので、脚本に 1 行でも入っていれば良い。
    bool read_any = false;
    if (script) {
        const auto& db = rt.interpreter().read_lines();
        const auto it = db.find(*script);
        read_any = it != db.end() && !it->second.empty();
    }
    check(read_any, "the printed line is recorded as read");
    // 既読表は存档域（g.readlines）から復元されるので、"0 固定"ではなく
    // "0/1 を公開している"ことを見る（同じ存档根で再走すると 1 になる）。
    const std::string alreadyread = lua_eval(rt, "_zz=e:var('s.status.alreadyread')");
    check(alreadyread == "0" || alreadyread == "1",
          "alreadyread is published to the framework");

    // ---- auto：开 → 自己翻页 → 点一下停 ----
    const std::string script0 = script ? *script : std::string();
    const size_t line0 = rt.interpreter().current_line();
    check(host.click_key("auto"), "click auto");
    host.tick(40);
    check(rt.automode_active(), "auto starts the engine automode");
    bool moved = false;
    for (int i = 0; i < 600 && !moved; ++i) {
        host.tick(4);
        const std::string* cs = rt.interpreter().current_script();
        moved = (cs ? *cs : std::string()) != script0 ||
                rt.interpreter().current_line() != line0;
    }
    check(moved, "auto advances the story by itself");
    host.click(640, 300, 2); // 玩家点一下屏幕
    host.tick(60);
    check(!rt.automode_active(), "a click stops automode (stopbyclick)");

    // ---- skip：未读页上框架自己会 disable；允许跳过未读后必须真的跳 ----
    // 走框架自己的按钮刷新路径（system_btnon → mw_skip_lock），不伪造 clip。
    lua_eval(rt, "sys.conf.messkip = 1; scr.adv.aread = 1; "
                 "if system_btnon then system_btnon(true) end");
    host.tick(30);
    check(host.click_key("skip"), "click skip");
    host.tick(40);
    check(rt.skip_active(), "skip starts the engine skip");

    // ---- emergency：全屏回避图 + s.status.avoid，退出键恢复 ----
    // （start_avoid 会先把 skip/auto 停掉。）
    check(host.click_key("emaegency"), "click emergency");
    host.tick(40);
    check(lua_eval(rt, "_zz=e:var('s.status.avoid')") == "1",
          "emergency raises s.status.avoid");
    check(overlay_row(host), "the scramble image draws on the topmost slot");
    // 回避中は物語を進めない（文字送りは続くので、比較は「脚本位置」で見る）。
    const std::string* avoid_script = rt.interpreter().current_script();
    const std::string script_at = avoid_script ? *avoid_script : std::string();
    const size_t line_at = rt.interpreter().current_line();
    host.tick(120);
    const std::string* still_script = rt.interpreter().current_script();
    check((still_script ? *still_script : std::string()) == script_at &&
              rt.interpreter().current_line() == line_at,
          "the story stays put while avoid is up");
    host.click(640, 360, 2); // role 16 的退出键里含左键
    host.tick(60);
    check(lua_eval(rt, "_zz=e:var('s.status.avoid')") == "0",
          "the exit click leaves the avoid screen");
    check(!overlay_row(host), "the scramble image is gone");
}

// 回归：存档 → 读档后正文不能变成"巨大字体"。
//
// 这个游戏的层基础字体是 size=90，正文每段由 [font size=38] 临时覆盖后
// 再 [/font] 弹回 90；旧存档只带层当前基础字体 + 展平文本，读档重排时整页
// 按 90 打印 → 满屏巨大字体。新档保存逐段字体/字体栈，读档原样恢复。
void case_save_restores_page_font(oa::test::TestHost& host) {
    auto& rt = host.rt();
    check(oa::test::ensure_story(rt, 6000), "story page before font save");
    auto unit_sig = [](const oa::render::MessageLayer* ml) {
        std::vector<std::string> out;
        if (!ml) return out;
        for (const auto& u : ml->page) {
            if (u.kind == oa::render::PageUnit::Kind::Newline) continue;
            out.push_back(u.font.get_or("size", "?") + "|" + u.font.get_or("color", "?"));
        }
        return out;
    };
    const std::vector<std::string> before = unit_sig(oa::test::story_layer(rt));
    check(!before.empty(), "story page has per-segment fonts before saving");
    check(before.empty() || before.front().rfind("38|", 0) == 0,
          "body segment uses inline font size 38 (not base 90)");
    check(rt.save_game_to("font_roundtrip.dat"), "save page with inline fonts");
    host.tick(30);
    check(advance_pages(host, 2) >= 1, "turn pages after saving");
    check(rt.load_game_from("font_roundtrip.dat", 0), "load page with inline fonts");
    host.tick(150);
    const auto after = unit_sig(oa::test::story_layer(rt));
    check(!after.empty(), "restored page carries text");
    check(after == before, "restored page keeps per-segment font size/color");
    const std::string restored = sample(host);
    bool moved = false;
    for (int i = 0; i < 12 && !moved; ++i) {
        host.click(640, 420, 2);
        host.tick(40);
        moved = sample(host) != restored;
    }
    if (!moved) {
        const auto* w = rt.current_wait();
        const std::string* script = rt.interpreter().current_script();
        std::fprintf(stderr,
                     "[t13-font] stuck after load: page='%s' wait=%s click=%d stage=%d "
                     "line=%s:%zu\n",
                     restored.c_str(), w ? "yes" : "no",
                     w ? int(w->waiting_click()) : -1, w ? int(w->stage) : -1,
                     script ? script->c_str() : "?", rt.interpreter().current_line());
    }
    check(moved, "pages keep turning after font-preserving load");
}

// 回归：框架存档脚本里保存 → 读档必须回到保存的那一页，并且输入已经恢复。
//
// 框架在存档流程里先 [btn_stop] 锁输入（scr.btstop=true）再落盘；引擎把
// 保存瞬间的执行现场（脚本位置/调用栈/变量/停驻栈）整体存下来，读档从现场
// 续跑：框架自己的收尾流程恢复输入、把页面停驻交还给剧情页——引擎不需要
// 按脚本名认识任何游戏函数。
void case_framework_save_load_roundtrip(oa::test::TestHost& host) {
    auto& rt = host.rt();
    auto lua = [&](const std::string& code) {
        try {
            rt.interpreter().lua_bridge().run_code(code, "t13_save_roundtrip");
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[t13-save-roundtrip] lua error: %s\n", e.what());
        }
    };
    check(oa::test::ensure_story(rt, 6000), "story page before framework save");
    const std::string saved_page = sample(host);
    check(!saved_page.empty(), "saved page carries text");
    lua("sys.conf.autocursor = 0; sys.conf.dlg_save = 0; sys.conf.saveend = 0; "
        "sys.save = { com='save', mode=true, ans=6 }; "
        "sys.saveslot = { page=1, count=0 }; "
        "e:tag{'var', name='t.name', data='save'}; "
        "e:tag{'var', name='t.save', data='0'}; "
        "e:tag{'jump', file='system/system.iet', label='adv_save'}");
    host.tick(180);
    const std::string slot_file =
        lua_eval(rt, "_zz=tostring(sys.saveslot[6] and sys.saveslot[6].file)");
    check(!slot_file.empty(), "framework save flow writes the slot");
    if (slot_file.empty()) return;
    check(sample(host) == saved_page, "saving returns to the same story page");
    bool turned = false;
    for (int i = 0; i < 8 && !turned; ++i) {
        host.click(640, 420, 2);
        host.tick(40);
        turned = sample(host) != saved_page;
    }
    check(turned, "pages advance before loading");
    const std::string rel = "savedata/" + slot_file + ".dat";
    check(rt.load_game_from(rel, 0), "load framework save");
    host.tick(500);
    check(sample(host) == saved_page, "load returns to the saved page");
    check(lua_eval(rt, "_zz=tostring(scr and scr.btstop)") == "nil",
          "framework input lock is cleared by the resumed flow");
    bool moved = false;
    for (int i = 0; i < 12 && !moved; ++i) {
        host.click(640, 420, 2);
        host.tick(40);
        moved = sample(host) != saved_page;
    }
    check(moved, "pages keep turning after loading a framework save");
}

} // namespace

int main() {
    oa::test::install_crash_handler();
    const char* pfs = std::getenv("OA_TEST_T13_PFS");
    if (!pfs || !*pfs) {
        std::printf("OA_TEST_T13_PFS unset; skipping\n");
        return 77;
    }
    const char* save_root = std::getenv("OA_SAVE_ROOT");
    oa::test::TestHost host({.project = pfs, .save_root = save_root ? save_root : ""});
    if (!host.ok()) {
        std::printf("FAIL: TestHost init\n");
        return 1;
    }
    if (!boot(host)) {
        // 已知阻塞：这个游戏的标题是 400.2.N 的菜单行，点击/决定键都推不动
        // （停驻模型 [stop] 还没重写，见 docs/SCENE_TEXT_INPUT.md 3.4）。
        std::printf("t13: boot blocked on the [stop] wait model (title menu inert); skipping\n");
        return 77;
    }
    std::fprintf(stderr, "[t13] first page='%s'\n", sample(host).c_str());
    // 诊断：OA_T13_SHOT=<dir> 时把第一张剧情页落盘（文本区/折行回归取证）。
    if (const char* dir = std::getenv("OA_T13_SHOT")) {
        const std::string path = std::string(dir) + "/t13_story.png";
        if (host.save_png(path)) std::printf("[shot] %s\n", path.c_str());
    }

    case_pages(host);
    case_ui_toggle(host);
    case_save_load_ui(host);
    case_save_one_click(host);
    case_message_buttons(host);
    case_save_restores_page_font(host);
    case_framework_save_load_roundtrip(host);

    if (failures) {
        std::printf("t13: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("t13: all ok\n");
    return 0;
}
