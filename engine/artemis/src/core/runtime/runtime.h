#pragma once
// Host contract: the platform host only starts the engine, feeds input, advances
// frames and shuts down. Engine internals live in runtime_game.h.
#include <cstdint>
#include <memory>
#include <string>

namespace oa::runtime {

class GameRuntime;

/// Host boot settings (CLI parsing and platform policy live in runtime.cpp).
struct AppConfig {
    std::string project;               // .pfs archive or extracted project dir
    std::string save_root;             // host-chosen writable save directory
    std::string platform = "windows";  // system.ini section / script os var
    std::string renderer = "2d";       // "2d" or "gles"
    std::string dump;                  // end-of-run PPM path (--dump)
    int fps = 0;                       // 0 = project fps + timer delay
    int fixed_delta_ms = 0;            // > 0 = deterministic tick step
    uint64_t frames_target = 0;        // > 0 = exit after N frames
    bool headless = false;             // no window/renderer
    bool mute = false;
};

enum class AppResult { Continue, Exit, Error };

/// Engine host: runtime + renderer + frame loop. Platform-neutral API;
/// shared PlatformHost converts platform/touch events before these calls.
class App {
public:
    explicit App(AppConfig config);
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    bool boot();
    bool attach_window(void* native_window);
    int stage_width() const;
    int stage_height() const;
    AppResult run_headless();
    void reset_clock();
    void request_repaint();

    void key_event(int vk, bool down);
    void mouse_move(float window_x, float window_y);
    void mouse_button(int vk, bool down); // 1 left, 2 right, 3 middle
    void mouse_wheel(int direction);      // > 0 up, < 0 down

    AppResult tick();

    /// 最近一次 tick 抛出的异常文本（空 = 没出错）。宿主用它弹窗 + 落盘，
    /// 让脚本错误不再表现为"窗口无声消失"。
    const std::string& last_error() const;

    /// 引擎本体（测试/调试用：读渲染队列、抓帧、注入状态）。
    /// 事件仍应走 mouse_*/key_event —— 与宿主适配器同一条路径。
    GameRuntime& runtime();
    const GameRuntime& runtime() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace oa::runtime
