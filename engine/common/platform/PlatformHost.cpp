// Shared platform-neutral host implementation: launch helpers, touch gestures, input queue.
#include "platform/PlatformHost.h"
#include "platform/PlatformInfo.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <utility>

namespace nimbus::platform {
std::vector<std::string> split_args(const std::string& text) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        const size_t start = i;
        while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i > start) out.push_back(text.substr(start, i - start));
    }
    return out;
}

bool EngineArgs::has_flag(const char* name) const {
    if (!name) return false;
    for (const auto& t : tokens) {
        if (t == name) return true;
    }
    return false;
}

bool EngineArgs::has_option(const char* name) const {
    if (!name) return false;
    const std::string key(name);
    const std::string prefix = key + "=";
    for (const auto& t : tokens) {
        if (t == key || t.rfind(prefix, 0) == 0) return true;
    }
    return false;
}

std::string EngineArgs::value(const char* name, const char* def) const {
    if (!name) return def ? def : "";
    const std::string key(name);
    const std::string prefix = key + "=";
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == key && i + 1 < tokens.size()) return tokens[i + 1];
        if (tokens[i].rfind(prefix, 0) == 0) return tokens[i].substr(prefix.size());
    }
    return def ? def : "";
}

EngineArgs parse_engine_args(const std::string& raw) {
    EngineArgs args;
    args.raw = raw;
    args.tokens = split_args(raw);
    return args;
}

LocalTime local_time(int64_t unix_secs) {
    LocalTime out;
    if (unix_secs < 0) return out;
    const std::time_t t = static_cast<std::time_t>(unix_secs);
    std::tm tm{};
#if defined(_WIN32)
    if (localtime_s(&tm, &t) != 0) return out;
#else
    if (localtime_r(&t, &tm) == nullptr) return out;
#endif
    out.year = tm.tm_year + 1900;
    out.month = tm.tm_mon + 1;
    out.day = tm.tm_mday;
    out.hour = tm.tm_hour;
    out.minute = tm.tm_min;
    out.second = tm.tm_sec;
    return out;
}

std::string local_timestamp() {
    const LocalTime t = local_time(static_cast<int64_t>(std::time(nullptr)));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  t.year, t.month, t.day, t.hour, t.minute, t.second);
    return buf;
}

// ---------------------------------------------------------------------------
// Frame performance stats
// ---------------------------------------------------------------------------
namespace {
struct PerfWindow {
    using Clock = std::chrono::steady_clock;
    Clock::time_point last_frame{};
    Clock::time_point frame_start{};
    Clock::time_point window_start{};
    bool have_last = false;
    bool frame_open = false;
    uint64_t window_frames = 0;
    uint64_t total_frames = 0;
    double sum_frame_ms = 0.0;
    double min_frame_ms = 0.0;
    double max_frame_ms = 0.0;
    double sum_work_ms = 0.0;
    double max_work_ms = 0.0;
    HostPerfStats published;
};

std::atomic<bool> g_perf_enabled{false};
std::mutex g_perf_mutex;
PerfWindow g_perf;

double to_ms(PerfWindow::Clock::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}

void publish_window_locked(PerfWindow& p, double elapsed_ms) {
    if (p.window_frames == 0 || elapsed_ms <= 0.0) return;
    HostPerfStats s;
    s.frames = p.total_frames;
    s.fps = static_cast<double>(p.window_frames) * 1000.0 / elapsed_ms;
    s.frame_ms = p.sum_frame_ms / static_cast<double>(p.window_frames);
    s.min_ms = p.min_frame_ms;
    s.max_ms = p.max_frame_ms;
    s.work_ms = p.sum_work_ms / static_cast<double>(p.window_frames);
    s.work_max_ms = p.max_work_ms;
    p.published = s;
}

void reset_window_locked(PerfWindow& p, PerfWindow::Clock::time_point now) {
    p.window_start = now;
    p.window_frames = 0;
    p.sum_frame_ms = 0.0;
    p.min_frame_ms = 0.0;
    p.max_frame_ms = 0.0;
    p.sum_work_ms = 0.0;
    p.max_work_ms = 0.0;
}
} // namespace

void host_perf_set_enabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_perf_mutex);
    g_perf_enabled.store(enabled, std::memory_order_release);
    g_perf = PerfWindow{};
    if (enabled) g_perf.published = HostPerfStats{};
}

void host_perf_begin_frame() {
    if (!g_perf_enabled.load(std::memory_order_acquire)) return;
    const auto now = PerfWindow::Clock::now();
    std::lock_guard<std::mutex> lock(g_perf_mutex);
    PerfWindow& p = g_perf;
    p.frame_start = now;
    p.frame_open = true;
    if (!p.have_last) {
        p.have_last = true;
        p.last_frame = now;
        reset_window_locked(p, now);
        return;
    }
    const double interval_ms = to_ms(now - p.last_frame);
    p.last_frame = now;
    if (interval_ms <= 0.0) return;
    if (interval_ms > 1000.0) {
        // 切后台恢复 / 严重卡顿：丢弃异常间隔，重新开窗
        reset_window_locked(p, now);
        return;
    }
    if (p.window_frames == 0) {
        p.min_frame_ms = interval_ms;
        p.max_frame_ms = interval_ms;
    } else {
        if (interval_ms < p.min_frame_ms) p.min_frame_ms = interval_ms;
        if (interval_ms > p.max_frame_ms) p.max_frame_ms = interval_ms;
    }
    ++p.window_frames;
    ++p.total_frames;
    p.sum_frame_ms += interval_ms;
    const double elapsed_ms = to_ms(now - p.window_start);
    if (elapsed_ms >= 500.0) {
        publish_window_locked(p, elapsed_ms);
        reset_window_locked(p, now);
    }
}

void host_perf_end_frame() {
    if (!g_perf_enabled.load(std::memory_order_acquire)) return;
    const auto now = PerfWindow::Clock::now();
    std::lock_guard<std::mutex> lock(g_perf_mutex);
    PerfWindow& p = g_perf;
    if (!p.frame_open) return;
    p.frame_open = false;
    const double work_ms = to_ms(now - p.frame_start);
    if (work_ms <= 0.0) return;
    p.sum_work_ms += work_ms;
    if (work_ms > p.max_work_ms) p.max_work_ms = work_ms;
}

HostPerfStats host_get_perf_stats() {
    std::lock_guard<std::mutex> lock(g_perf_mutex);
    return g_perf.published;
}

std::vector<std::string> build_engine_argv(const char* exe_name, const EngineLaunch& launch,
                                           const char* save_dir_flag,
                                           const char* default_args) {
    std::vector<std::string> argv;
    argv.emplace_back(exe_name ? exe_name : "engine");
    if (!launch.path.empty()) argv.push_back(launch.path);
    if (default_args && *default_args) {
        // Only inject a default when the launcher did not pass that option;
        // keeps precedence independent of whether an engine parses first- or
        // last-wins options.
        for (const auto& d : split_args(default_args)) {
            const std::string key = d.substr(0, d.find('='));
            if (!launch.args.has_option(key.c_str())) argv.push_back(d);
        }
    }
    argv.insert(argv.end(), launch.args.tokens.begin(), launch.args.tokens.end());
    if (!launch.save_dir.empty() && save_dir_flag && *save_dir_flag) {
        std::string flag(save_dir_flag);
        const std::string key = flag.back() == '=' ? flag.substr(0, flag.size() - 1) : flag;
        if (!launch.args.has_option(key.c_str())) {
            if (flag.back() != '=') flag += '=';
            argv.push_back(flag + launch.save_dir);
        }
    }
    return argv;
}

const EngineHostEntry* find_engine_host(const EngineHostEntry* entries, size_t count,
                                        const char* id) {
    if (!entries || !id) return nullptr;
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].id && std::string(entries[i].id) == id) return &entries[i];
    }
    return nullptr;
}

int run_engine_host(const EngineHostEntry* entries, size_t count, const char* id,
                    const char* path, const char* save_dir, const char* args) {
    const EngineHostEntry* entry = find_engine_host(entries, count, id);
    if (!entry || !entry->run) return 1;
    EngineLaunch launch;
    launch.path = path ? path : "";
    launch.save_dir = save_dir ? save_dir : "";
    launch.args = parse_engine_args(args ? args : "");
    return entry->run(launch);
}

void stop_engine_host(const EngineHostEntry* entries, size_t count, const char* id) {
    const EngineHostEntry* entry = find_engine_host(entries, count, id);
    if (entry && entry->request_stop) entry->request_stop();
}

namespace {
// 判定"点击"允许的抖动（像素）：超出即认为用户在拖动看 hover
constexpr float kTapSlopPx = 12.0f;
// 长按判定期内（前 kLongPressMs）手指漂移超过这个距离，就认定本次是 hover 而不是拖拽
constexpr float kDragCancelPx = 4.0f;
// 长按之后，手指移动多少像素才开始真正"按住拖拽"
constexpr float kDragStartPx = 6.0f;
// 双指拖动多少像素算一格滚轮
constexpr float kScrollStepPx = 40.0f;
// 按住多少毫秒之后再移动，才算"按住左键拖拽"
constexpr uint64_t kLongPressMs = 350;
// 按住多少毫秒之后，把触摸直接当成"左键已按下"
constexpr uint64_t kHoldPressMs = 150;
// MouseMove 最小发送间隔（毫秒），避免手指高速滑动时把输入队列刷爆
constexpr uint64_t kMoveSendIntervalMs = 8;
} // namespace

// ---------------------------------------------------------------------------
// TouchGesture
// ---------------------------------------------------------------------------

TouchGesture::TouchGesture(TouchCallbacks callbacks) : cb_(std::move(callbacks)) {}

void TouchGesture::resetLocked() {
    fingers_.clear();
    state_ = State::Idle;
    left_down_ = false;
    multi_scrolled_ = false;
    anchor_y_ = 0.0f;
    scroll_accum_ = 0.0f;
}

void TouchGesture::releaseHeldButtonLocked(bool generateClick) {
    if (!left_down_) return;
    left_down_ = false;
    if (fingers_.empty()) return;
    const Finger& f = fingers_.begin()->second;
    if (cb_.button) cb_.button(1, false, f.x, f.y, generateClick);
}

void TouchGesture::centroidLocked(float* x, float* y) const {
    float sx = 0.0f, sy = 0.0f;
    for (const auto& kv : fingers_) {
        sx += kv.second.x;
        sy += kv.second.y;
    }
    const float n = fingers_.empty() ? 1.0f : float(fingers_.size());
    if (x) *x = sx / n;
    if (y) *y = sy / n;
}

void TouchGesture::reset() {
    std::lock_guard<std::mutex> lock(mu_);
    releaseHeldButtonLocked(false);
    resetLocked();
}

void TouchGesture::down(int id, float x, float y, uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fingers_.empty()) resetLocked();

    // 上一根手指还按着左键没松开就又按下新手指：先松开左键，避免按键卡住
    releaseHeldButtonLocked(false);

    Finger f;
    f.x = f.start_x = x;
    f.y = f.start_y = y;
    f.down_ms = now_ms;
    f.last_move_ms = now_ms;
    fingers_[id] = f;

    if (fingers_.size() == 1) {
        state_ = State::Single;
        // 按下即把指针移到这里：移动端没有真正的 hover，
        // 这一步让"按住不放"等价于桌面端"把鼠标停在某处"，hover 立刻可见
        if (cb_.move) cb_.move(x, y);
    } else if (fingers_.size() == 2) {
        // 双指轻点->右键；双指按住上下拖动->滚轮
        state_ = State::Multi;
        multi_scrolled_ = false;
        float cx = 0.0f, cy = 0.0f;
        centroidLocked(&cx, &cy);
        anchor_y_ = cy;
        scroll_accum_ = 0.0f;
        if (cb_.move) cb_.move(cx, cy);
    } else {
        // 三指->菜单：以第三根手指位置触发，并清空所有手指
        if (cb_.menu) cb_.menu(x, y);
        fingers_.clear();
        state_ = State::Idle;
        left_down_ = false;
        multi_scrolled_ = false;
        anchor_y_ = 0.0f;
        scroll_accum_ = 0.0f;
    }
}

void TouchGesture::move(int id, float x, float y, uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = fingers_.find(id);
    if (it == fingers_.end()) return;
    Finger& f = it->second;

    if (state_ == State::Multi && fingers_.size() == 2) {
        // 双指按住并移动 -> 滚轮
        f.x = x;
        f.y = y;
        float cx = 0.0f, cy = 0.0f;
        centroidLocked(&cx, &cy);
        const float delta = cy - anchor_y_;
        anchor_y_ = cy;
        scroll_accum_ += delta;

        // 一次移动最多发一格，剩下的留在累加器里，避免快速滑动一次喷出十几格
        if (scroll_accum_ >= kScrollStepPx) {
            // 手指向下 = 内容跟着下来 = 相当于滚轮向上
            if (cb_.wheel) cb_.wheel(+1, cx, cy);
            scroll_accum_ -= kScrollStepPx;
            multi_scrolled_ = true;
        } else if (scroll_accum_ <= -kScrollStepPx) {
            if (cb_.wheel) cb_.wheel(-1, cx, cy);
            scroll_accum_ += kScrollStepPx;
            multi_scrolled_ = true;
        }
        if (scroll_accum_ > kScrollStepPx) scroll_accum_ = kScrollStepPx;
        else if (scroll_accum_ < -kScrollStepPx) scroll_accum_ = -kScrollStepPx;
        return;
    }

    if (state_ != State::Single) {
        // 多指状态不产生 Move，只记录位置
        f.x = x;
        f.y = y;
        return;
    }

    const float moveDx = x - f.start_x;
    const float moveDy = y - f.start_y;
    const float moveDist2 = moveDx * moveDx + moveDy * moveDy;

    // 长按判定期内就移动了 -> 本次手势是 hover，后面再怎么按住也不会变成拖拽
    if (!left_down_ && !f.moved && !f.drag_cancelled && now_ms - f.down_ms < kLongPressMs &&
        moveDist2 > kDragCancelPx * kDragCancelPx)
        f.drag_cancelled = true;

    // 拖拽期间记录是否真的拉开过距离（松手时用它决定要不要合成 Click）
    if (left_down_ && moveDist2 > kTapSlopPx * kTapSlopPx) f.drag_moved = true;

    // 按住不放超过 kLongPressMs 再移动 -> 该次手势按"按住左键拖拽"处理
    // （滑块、拖放之类需要 onMouseDown 之后才有 onMouseMove 的逻辑）
    if (!left_down_ && !f.moved && !f.drag_cancelled && now_ms - f.down_ms >= kLongPressMs) {
        if (moveDist2 < kDragStartPx * kDragStartPx)
            return; // 还没真的动，继续等
        left_down_ = true;
        f.drag_moved = moveDist2 > kTapSlopPx * kTapSlopPx;
        // 在按下的位置按下左键，再把指针移到当前位置
        if (cb_.button) cb_.button(1, true, f.start_x, f.start_y, true);
        f.moved = true;
        f.x = x;
        f.y = y;
        f.last_move_ms = now_ms;
        if (cb_.move) cb_.move(x, y);
        return;
    }

    if (!f.moved) {
        if (moveDist2 < kTapSlopPx * kTapSlopPx)
            return; // 还在点击容差内：不产生 Move，轻轻一点不会让指针乱跳
        f.moved = true;
    }

    f.x = x;
    f.y = y;

    // 节流：手指快速划动时一帧会产生多个 MOTION，全发会挤满输入队列
    if (now_ms - f.last_move_ms < kMoveSendIntervalMs) return;
    f.last_move_ms = now_ms;
    if (cb_.move) cb_.move(x, y);
}

void TouchGesture::up(int id, float x, float y, uint64_t now_ms) {
    (void)now_ms;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = fingers_.find(id);
    if (it == fingers_.end()) return;
    Finger& f = it->second;
    f.x = x;
    f.y = y;

    if (fingers_.size() == 1) {
        if (state_ == State::Single) {
            if (left_down_) {
                // 长按拖拽收尾：补一次 Move 再发 MouseUp。
                // 拖过 TAP_SLOP 就不再合成 Click，否则拖完滑块会顺手变成一次点击/翻页
                if (cb_.move) cb_.move(x, y);
                const float dx = x - f.start_x;
                const float dy = y - f.start_y;
                const bool isClick =
                    !f.drag_moved && dx * dx + dy * dy <= kTapSlopPx * kTapSlopPx;
                left_down_ = false;
                if (cb_.button) cb_.button(1, false, x, y, isClick);
            } else if (!f.moved) {
                // 轻点：先把指针落到抬起点，再补一次按下 / 抬起，等价于桌面端的一次点击
                if (cb_.move) cb_.move(x, y);
                if (cb_.button) {
                    cb_.button(1, true, x, y, true);
                    cb_.button(1, false, x, y, true);
                }
            } else {
                // 拖动结束：只把指针停在最后的位置，不发 MouseUp（避免引擎额外合成 Click）
                if (cb_.move) cb_.move(x, y);
            }
            resetLocked();
            return;
        }
        if (state_ == State::Multi) {
            // 双指轻点 -> 右键；滚动过就不再当成右键，避免双指滑一下顺手弹出右键菜单
            if (!multi_scrolled_ && cb_.button) {
                cb_.button(3, true, x, y, true);
                cb_.button(3, false, x, y, true);
            }
            resetLocked();
            return;
        }
        resetLocked();
        return;
    }

    // 还有其它手指按着：摘掉当前手指，保持 Multi 状态直到最后一根抬起
    fingers_.erase(it);
}

void TouchGesture::cancel(int id, uint64_t now_ms) {
    (void)now_ms;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = fingers_.find(id);
    if (it == fingers_.end()) return;

    // 拖拽过程中被系统打断：先把左键松开
    releaseHeldButtonLocked(false);

    fingers_.erase(it);
    if (fingers_.empty()) {
        resetLocked();
    } else if (fingers_.size() == 1) {
        // 还剩一根手指：继续按单指处理，但标记为已移动，抬起时不要误判成点击
        state_ = State::Single;
        left_down_ = false;
        fingers_.begin()->second.moved = true;
    } else {
        state_ = State::Multi;
    }
}

void TouchGesture::tick(uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    if (left_down_ || state_ != State::Single || fingers_.size() != 1) return;
    Finger& f = fingers_.begin()->second;
    if (f.moved || f.drag_cancelled) return;
    if (now_ms - f.down_ms < kHoldPressMs) return;
    left_down_ = true;
    // 补一次同位置的 Move：部分逻辑在 onMouseMove 里才算方向，与长按拖动路径保持一致
    if (cb_.button) cb_.button(1, true, f.start_x, f.start_y, true);
    if (cb_.move) cb_.move(f.start_x, f.start_y);
}

// ---------------------------------------------------------------------------
// HostInputQueue
// ---------------------------------------------------------------------------

HostInputQueue::HostInputQueue()
    : gesture_(TouchCallbacks{
          [this](float x, float y) { mouse_move(x, y); },
          [this](int button, bool down, float x, float y, bool click) {
              mouse_button(button, down, x, y, click);
          },
          [this](int direction, float x, float y) { mouse_wheel(direction, x, y); },
          [this](float x, float y) { menu(x, y); },
      }) {}

void HostInputQueue::push(const HostInputEvent& ev) {
    std::lock_guard<std::mutex> lock(mu_);
    events_.push_back(ev);
}

void HostInputQueue::touch(TouchPhase phase, int id, float x, float y, uint64_t now_ms) {
    switch (phase) {
        case TouchPhase::Down: gesture_.down(id, x, y, now_ms); break;
        case TouchPhase::Move: gesture_.move(id, x, y, now_ms); break;
        case TouchPhase::Up: gesture_.up(id, x, y, now_ms); break;
        case TouchPhase::Cancel: gesture_.cancel(id, now_ms); break;
    }
}

void HostInputQueue::mouse_move(float x, float y) {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Move;
    ev.x = x;
    ev.y = y;
    push(ev);
}

void HostInputQueue::mouse_button(int button, bool down, float x, float y, bool click) {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Button;
    ev.code = button;
    ev.down = down;
    ev.click = click;
    ev.x = x;
    ev.y = y;
    push(ev);
}

void HostInputQueue::mouse_wheel(int direction, float x, float y) {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Wheel;
    ev.code = direction;
    ev.x = x;
    ev.y = y;
    push(ev);
}

void HostInputQueue::menu(float x, float y) {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Menu;
    ev.x = x;
    ev.y = y;
    push(ev);
}

void HostInputQueue::key(int vk, bool down) {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Key;
    ev.code = vk;
    ev.down = down;
    push(ev);
}

void HostInputQueue::text(const std::string& utf8) {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Text;
    ev.text = utf8;
    push(ev);
}

void HostInputQueue::request_resume() {
    HostInputEvent ev;
    ev.type = HostInputEvent::Type::Resume;
    push(ev);
}

void HostInputQueue::tick(uint64_t now_ms) { gesture_.tick(now_ms); }

std::vector<HostInputEvent> HostInputQueue::drain() {
    std::vector<HostInputEvent> out;
    {
        std::lock_guard<std::mutex> lock(mu_);
        out.swap(events_);
    }
    return out;
}

void HostInputQueue::reset() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        events_.clear();
    }
    gesture_.reset();
}
} // namespace nimbus::platform

