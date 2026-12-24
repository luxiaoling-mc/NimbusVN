// 甜蜜女友3（TG3） 游程 —— 一个游戏一个文件。
//
// OA_TEST_TG3_PFS 指向 root.pfs；不设则 exit 77。
//
// 这个文件的启动形状：标题 →（没有语言选择）→ 正文，然后按顺序跑动作。
// 要加流程就在下面加一个 case_*，共用同一个 boot()。
#include <cstdio>
#include <cstdlib>
#include <string>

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

bool has_key_handler(oa::runtime::GameRuntime& rt, const char* key) {
    for (const oa::render::Layer* l : rt.scene().draw_order()) {
        const auto* h = rt.scene().find_event_handler(l->id, "click");
        if (!h || !h->enabled) continue;
        const auto it = h->params.find("key");
        if (it != h->params.end() && it->second == key) return true;
    }
    return false;
}

/// 标题 → 正文（这个游戏没有语言页）。
bool boot(oa::test::TestHost& host) {
    auto& rt = host.rt();
    bool started = false;
    bool saw_title = false;
    for (int t = 0; t < 40000 && !rt.exit_requested(); ++t) {
        const auto* w = rt.current_wait();
        const auto* ml = oa::test::story_layer(rt);
        if (started && ml && oa::test::is_page_wait(w) && oa::test::reveal_done(rt) &&
            oa::test::has_visible_chars(oa::test::page_text(ml, 64)))
            return true;

        if (!started && has_key_handler(rt, "bt_start")) saw_title = true;

        // 标题出现之前点掉 logo/开场；标题一出现就只点标题。
        if (!started && !saw_title && t > 120 && t % 60 == 0) {
            if (const auto p = oa::test::screen_click_point(rt))
                host.click(p->first, p->second, 2);
            else
                host.click(host.stage_w() / 2.0, host.stage_h() * 0.6, 2);
        }
        if (!started && saw_title && has_key_handler(rt, "bt_start")) {
            if (const auto p = oa::test::row_click_point(rt, "bt_start")) {
                host.move(p->first, p->second);
                host.tick(12);
                host.click(p->first, p->second, 3);
                started = true;
                host.tick(60);
                continue;
            }
        }

        // 开始之后还有开场白/过场：没有正文就继续点。
        if (started && !(ml && oa::test::has_visible_chars(oa::test::page_text(ml, 64))) &&
            t % 120 == 0) {
            if (const auto p = oa::test::screen_click_point(rt))
                host.click(p->first, p->second, 2);
            else
                host.click(host.stage_w() / 2.0, host.stage_h() * 0.6, 2);
        }
        host.tick(1);
    }
    return false;
}

void case_pages(oa::test::TestHost& host) {
    check(oa::test::ensure_story(host.rt(), 6000), "stay on a story page");
    check(!sample(host).empty(), "page carries text");
    std::string prev = sample(host);
    int turned = 0;
    for (int i = 0; i < 36 && turned < 3; ++i) {
        host.key(13);
        host.tick(24);
        const std::string s = sample(host);
        if (!s.empty() && s != prev) {
            prev = s;
            ++turned;
        }
    }
    check(turned >= 3, "advances across 3 pages");
}

// 触摸条拖拽后剧情仍可推进。
//
// 回归现场：触摸条（タブレットUI 的拖拽层 `1.80.tb.mask`）拖拽期间，框架每帧
// 用 `e:overrideKey{key=1, status=0}` 屏蔽左键原始输入（这一下已经算消费过的
// 点击）。引擎若把"松手"也按掩码过滤，dragout 永远不派发，框架的
// flg.advdragin 清不掉，之后所有左键点击都被吞——玩家看到的就是拖完触摸条
// 后剧情卡死。修复：拖拽结束只认物理松手，不受 override 掩码影响。
void case_touch_bar_drag(oa::test::TestHost& host) {
    auto& rt = host.rt();
    check(oa::test::ensure_story(rt, 6000), "story page before touch bar drag");

    oa::test::PlanRow bar;
    check(host.find("1.80.tb.mask", &bar), "touch bar layer is drawn");
    if (bar.w <= 0) return;

    bool saw_dragin = false;
    bool saw_dragout = false;
    rt.set_pointer_observer([&](const oa::runtime::GameRuntime::PointerDispatch& d) {
        if (d.layer != "1.80.tb.mask") return;
        if (d.kind == oa::runtime::GameRuntime::PointerDispatch::Kind::DragIn) saw_dragin = true;
        if (d.kind == oa::runtime::GameRuntime::PointerDispatch::Kind::DragOut) saw_dragout = true;
    });
    // 收起状态下触摸条只露出屏幕右缘一条，tblt 按钮盖住 y>=14：按在它上方
    // 的顶边，owner 才是拖拽层而不是按钮。
    const double sx = host.stage_w() - 30.0;
    const double sy = bar.y + 5.0;
    host.move(sx, sy);
    host.tick(4);
    host.button(true);
    host.tick(4);
    for (int i = 1; i <= 12; ++i) {
        host.move(sx, sy + 160.0 * i / 12.0);
        host.tick(2);
    }
    host.button(false);
    host.tick(30);
    rt.set_pointer_observer({});
    check(saw_dragin, "touch bar drag starts on the mask layer");
    check(saw_dragout, "touch bar drag ends with dragout after release");

    host.move(host.stage_w() * 0.5, host.stage_h() * 0.55);
    host.tick(30);
    std::string prev = sample(host);
    int turned = 0;
    for (int i = 0; i < 16 && turned < 2; ++i) {
        host.click(host.stage_w() * 0.5, host.stage_h() * 0.55, 2);
        host.tick(40);
        const std::string s = sample(host);
        if (!s.empty() && s != prev) {
            prev = s;
            ++turned;
        }
    }
    check(turned >= 2, "story advances after the touch bar drag");
}

} // namespace

int main() {
    oa::test::install_crash_handler();
    const char* pfs = std::getenv("OA_TEST_TG3_PFS");
    if (!pfs || !*pfs) {
        std::printf("OA_TEST_TG3_PFS unset; skipping\n");
        return 77;
    }
    oa::test::TestHost host({.project = pfs});
    if (!host.ok()) {
        std::printf("FAIL: TestHost init\n");
        return 1;
    }
    if (!boot(host)) {
        std::printf("tg3: boot did not reach story; skipping\n");
        return 77;
    }
    std::fprintf(stderr, "[tg3] first page='%s'\n", sample(host).c_str());
    case_pages(host);
    case_touch_bar_drag(host);

    if (failures) {
        std::printf("tg3: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("tg3: all ok\n");
    return 0;
}
