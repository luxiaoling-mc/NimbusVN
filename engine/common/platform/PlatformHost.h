#pragma once
// Platform-neutral host layer (engine/common/platform).
//
// Platform backends (sdl3/, ohos/) implement this same API (host_* and
// run_engine); no windowing/rendering toolkit types leak through it.
//
// Engines implement EngineAdapter inside their App class (or host adapter);
// the platform backend owns window, renderer/GL/Vulkan glue, event pump,
// touch-to-mouse gesture conversion, main loop and shutdown.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace nimbus::platform {

// ---------------------------------------------------------------------------
// Launch / argument helpers
// ---------------------------------------------------------------------------
std::vector<std::string> split_args(const std::string& text);

struct EngineArgs {
    std::string raw;
    std::vector<std::string> tokens;

    bool has_flag(const char* name) const;
    bool has_option(const char* name) const;
    std::string value(const char* name, const char* def = "") const;
};
EngineArgs parse_engine_args(const std::string& raw);

struct EngineLaunch {
    std::string path;     // project entry path / game dir
    std::string save_dir; // isolated save directory (empty = engine default)
    EngineArgs args;      // launcher-provided extra arguments
};

std::vector<std::string> build_engine_argv(const char* exe_name, const EngineLaunch& launch,
                                           const char* save_dir_flag,
                                           const char* default_args = nullptr);

using EngineRunFn = int (*)(const EngineLaunch& launch);
using EngineStopFn = void (*)();

struct EngineHostEntry {
    const char* id;
    EngineRunFn run;
    EngineStopFn request_stop;
};

const EngineHostEntry* find_engine_host(const EngineHostEntry* entries, size_t count,
                                        const char* id);
int run_engine_host(const EngineHostEntry* entries, size_t count, const char* id,
                    const char* path, const char* save_dir, const char* args);
void stop_engine_host(const EngineHostEntry* entries, size_t count, const char* id);

// ---------------------------------------------------------------------------
// Shared touch gesture -> mouse/wheel translation
//   single tap / two-finger tap / two-finger drag / three-finger tap /
//   long hold / long-press drag / single-finger hover
// ---------------------------------------------------------------------------
enum class TouchPhase { Down, Move, Up, Cancel };

struct TouchCallbacks {
    std::function<void(float x, float y)> move;
    // button: 1 = left, 2 = middle, 3 = right. click=true only for taps.
    std::function<void(int button, bool down, float x, float y, bool click)> button;
    std::function<void(int direction, float x, float y)> wheel;
    // 三指触摸：在第三根手指位置触发引擎菜单
    std::function<void(float x, float y)> menu;
};

class TouchGesture {
public:
    explicit TouchGesture(TouchCallbacks callbacks);

    void down(int id, float x, float y, uint64_t now_ms);
    void move(int id, float x, float y, uint64_t now_ms);
    void up(int id, float x, float y, uint64_t now_ms);
    void cancel(int id, uint64_t now_ms);
    void tick(uint64_t now_ms);
    void reset();

private:
    struct Finger {
        float x = 0.0f;
        float y = 0.0f;
        float start_x = 0.0f;
        float start_y = 0.0f;
        uint64_t down_ms = 0;
        uint64_t last_move_ms = 0;
        bool moved = false;
        bool drag_moved = false;
        bool drag_cancelled = false;
    };
    enum class State { Idle, Single, Multi };

    void resetLocked();
    void releaseHeldButtonLocked(bool generateClick);
    void centroidLocked(float* x, float* y) const;

    TouchCallbacks cb_;
    std::mutex mu_;
    std::map<int, Finger> fingers_;
    State state_ = State::Idle;
    bool left_down_ = false;
    bool multi_scrolled_ = false;
    float anchor_y_ = 0.0f;
    float scroll_accum_ = 0.0f;
};

struct HostInputEvent {
    enum class Type { Key, Move, Button, Wheel, Menu, Text, Resume };
    Type type = Type::Move;
    int code = 0; // Key: vk. Button: 1 left/2 middle/3 right. Wheel: +1 up/-1 down.
    bool down = false;
    bool click = true;
    float x = 0.0f;
    float y = 0.0f;
    std::string text;
};

class HostInputQueue {
public:
    HostInputQueue();

    void touch(TouchPhase phase, int id, float x, float y, uint64_t now_ms);
    void mouse_move(float x, float y);
    void mouse_button(int button, bool down, float x, float y, bool click = true);
    void mouse_wheel(int direction, float x, float y);
    void menu(float x, float y);
    void key(int vk, bool down);
    void text(const std::string& utf8);
    void request_resume();
    void tick(uint64_t now_ms);

    std::vector<HostInputEvent> drain();
    void reset();

private:
    void push(const HostInputEvent& ev);

    std::mutex mu_;
    std::vector<HostInputEvent> events_;
    TouchGesture gesture_;
};

// ---------------------------------------------------------------------------
// Platform-neutral application host API
// ---------------------------------------------------------------------------
enum class HostResult { Continue, Success, Failure };

// Neutral key codes use USB HID usage page 0x07 values (keyboard page).
enum class HostKey : uint32_t {
    Unknown = 0,
    A = 4, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num1 = 30, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9, Num0 = 39,
    Return = 40, Escape = 41, Backspace = 42, Tab = 43, Space = 44,
    Minus = 45, Equals = 46, LeftBracket = 47, RightBracket = 48, Backslash = 49,
    NonUsHash = 50, Semicolon = 51, Apostrophe = 52, Grave = 53, Comma = 54,
    Period = 55, Slash = 56, CapsLock = 57,
    F1 = 58, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    PrintScreen = 70, ScrollLock = 71, Pause = 72, Insert = 73, Home = 74,
    PageUp = 75, Delete = 76, End = 77, PageDown = 78,
    Right = 79, Left = 80, Down = 81, Up = 82,
    NumLock = 83, KpDivide = 84, KpMultiply = 85, KpMinus = 86, KpPlus = 87,
    KpEnter = 88, Kp1 = 89, Kp2, Kp3, Kp4, Kp5, Kp6, Kp7, Kp8, Kp9, Kp0 = 98,
    KpPeriod = 99, NonUsBackslash = 100, Application = 101, Power = 102,
    KpEquals = 103, F13 = 104, F14 = 105, F15 = 106,
    Help = 117, Menu = 118, SysReq = 154, Cancel = 155,
    LeftCtrl = 224, LeftShift = 225, LeftAlt = 226, LeftGui = 227,
    RightCtrl = 228, RightShift = 229, RightAlt = 230, RightGui = 231,
    Mode = 257, MediaPlay = 262
};

enum HostMod : uint8_t {
    HostModShift = 1u << 0,
    HostModCtrl = 1u << 1,
    HostModAlt = 1u << 2,
    HostModGui = 1u << 3
};

struct HostEvent {
    enum class Type {
        Quit, KeyDown, KeyUp, TextInput,
        MouseMove, MouseButtonDown, MouseButtonUp, MouseWheel, Menu,
        Expose, FocusGained, FocusLost, Resize, Resume
    };
    Type type = Type::Expose;
    HostKey key = HostKey::Unknown;
    uint8_t mods = 0;
    bool repeat = false;
    std::string text;
    float x = 0.0f;
    float y = 0.0f;
    float xrel = 0.0f;
    float yrel = 0.0f;
    int button = 0;      // 1 left, 2 middle, 3 right
    bool click = true;   // MouseButtonUp: synthesize click? (false after drag)
    float wheel_x = 0.0f;
    float wheel_y = 0.0f; // +1 up, -1 down
    int width = 0;
    int height = 0;
};

struct WindowOptions {
    std::string title = "NimbusVN";
    int width = 1280;
    int height = 720;
    bool resizable = true;
    bool hidden = false;
    bool fullscreen = false;
    bool opengl = false;
    bool vulkan = false;
};

struct HostOptions {
    bool init_video = true;
    bool init_audio = false;
    bool optional_video = false;
    bool touch_gestures = true;
    bool uncapped_loop = false;
    bool dummy_audio = false;
};

// Engines implement these hooks in their App; platform backend owns the rest.
// The same adapter drives every backend (sdl3 entry/run_engine, ohos entry,
// ios host) — app code must not branch on the platform.
struct EngineAdapter {
    const char* name = "engine";
    HostResult (*parse_args)(int argc, char** argv, HostOptions& host,
                             WindowOptions& window) = nullptr;
    HostResult (*init)() = nullptr;
    HostResult (*event)(const HostEvent& ev) = nullptr;
    HostResult (*iterate)() = nullptr;
    void (*quit)(HostResult result) = nullptr;
    // Optional blocking loop for pull-based script VMs (calls host_pump()).
    HostResult (*run)() = nullptr;
    // CLI switch used when a host injects an isolated save directory.
    const char* save_dir_flag = nullptr;
    // Host-supplied default options when invoked through run_engine().
    const char* default_args = nullptr;
};

// ---- Host-managed window / display / input helpers ------------------------
// Native handles are opaque; engine cores that use common GLSurface/host
// renderer never need to interpret them.
void* host_window();
bool host_video_ready();
bool host_create_window(const WindowOptions& options);
bool host_recreate_window(const WindowOptions& options);
void host_show_window();
void host_hide_window();
void host_set_title(const char* title);
const char* host_get_title();
void host_set_fullscreen(bool fullscreen);
bool host_set_window_size(int width, int height);
void host_get_window_size(int* w, int* h);
void host_get_window_size_pixels(int* w, int* h);
void host_get_window_position(int* x, int* y);
void host_get_desktop_size(int* w, int* h);
bool host_get_desktop_usable_bounds(int* x, int* y, int* w, int* h);
void host_set_icon(const void* pixels, int width, int height, int pitch);
void host_minimize_window();
void host_show_cursor(bool show);
void host_warp_mouse(float x, float y);
void host_get_mouse(float* x, float* y);
void host_show_ime();
void host_hide_ime();
bool host_window_visible();
const char* host_last_error();

// ---- GL context (host-window bound) --------------------------------------
bool host_gl_create_context(int major, int minor, bool es);
bool host_gl_make_current();
void host_gl_destroy_context();
bool host_gl_set_swap_interval(int interval);
void host_gl_swap_buffers();
void* host_gl_get_proc(const char* name);

// ---- Vulkan window surface helpers ---------------------------------------
bool host_vulkan_load();
const char* const* host_vulkan_instance_extensions(uint32_t* count);
bool host_vulkan_create_surface(void* instance, uint64_t* surface);
void host_vulkan_unload();

// ---- Host 2D renderer (platform 2D draw primitives) -----------------------
enum class HostBlendMode {
    None, Blend, Add, Mod, AlphaMultiply, BlendPremult,
    SwWrite // RGBA write + alpha (ONE, ZERO, ADD / ONE_MINUS_SRC_ALPHA, SRC_ALPHA, ADD)
};
enum class HostTextureAccess { Static, Streaming, Target };
enum class HostTextureFormat { Rgba8, Argb8, Abgr8 };

struct HostRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};
struct HostPoint {
    float x = 0.0f;
    float y = 0.0f;
};
struct HostVertex {
    float x = 0.0f;
    float y = 0.0f;
    uint8_t r = 255, g = 255, b = 255, a = 255;
    float u = 0.0f;
    float v = 0.0f;
};

bool host_renderer_ready();
/// Adopt an externally created native window as the host window when the host
/// does not own one yet (test harnesses create their own hidden window instead
/// of going through host_create_window). True when the renderer can use it.
bool host_renderer_attach_window(void* native_window);
/// Drop an adopted external window (never touches a host-created window).
void host_renderer_detach_window();
bool host_renderer_set_logical_presentation(int w, int h, bool letterbox);
void host_renderer_get_output_size(int* w, int* h);
void host_renderer_get_logical_presentation(int* w, int* h, int* mode);
bool host_renderer_set_vsync(bool on);
const char* host_renderer_name();
int host_render_driver_count();
const char* host_render_driver_name(int index);
void* host_renderer_create_texture(int w, int h, HostTextureAccess access,
                                   HostTextureFormat format);
void host_renderer_destroy_texture(void* tex);
void host_renderer_update_texture(void* tex, const void* pixels, int pitch,
                                  const HostRect* src = nullptr);
bool host_renderer_lock_texture(void* tex, void** pixels, int* pitch);
void host_renderer_unlock_texture(void* tex);
bool host_renderer_texture_size(void* tex, float* w, float* h);
void host_renderer_set_texture_blend(void* tex, HostBlendMode mode);
void host_renderer_set_texture_alpha_mod(void* tex, uint8_t a);
void host_renderer_set_texture_color_mod(void* tex, uint8_t r, uint8_t g, uint8_t b);
void* host_renderer_get_target();
void host_renderer_set_target(void* tex);
bool host_renderer_clip_enabled();
void host_renderer_get_clip_rect(int* x, int* y, int* w, int* h);
void host_renderer_set_clip_rect(int x, int y, int w, int h);
void host_renderer_clear_clip();
void host_renderer_set_draw_blend(HostBlendMode mode);
void host_renderer_set_draw_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void host_renderer_clear();
void host_renderer_fill_rect(const HostRect& dst);
void host_renderer_draw_texture(void* tex, const HostRect* src, const HostRect* dst);
void host_renderer_draw_texture_affine(void* tex, const HostRect* src,
                                       const HostPoint& origin,
                                       const HostPoint& right,
                                       const HostPoint& down);
void host_renderer_draw_geometry(void* tex, const HostVertex* verts, int nverts,
                                 const int* indices, int nindices);
void host_renderer_present();
bool host_renderer_read_pixels(int* w, int* h, std::vector<uint8_t>* rgba);
bool host_renderer_window_to_render(float wx, float wy, float* rx, float* ry);
bool host_renderer_render_to_window(float rx, float ry, float* wx, float* wy);

// ---- Frame performance stats (used by Android FPS overlay) ----------------
struct HostPerfStats {
    double fps = 0.0;
    double frame_ms = 0.0;
    double min_ms = 0.0;
    double max_ms = 0.0;
    double work_ms = 0.0;
    double work_max_ms = 0.0;
    uint64_t frames = 0;
};
void host_perf_set_enabled(bool enabled);
void host_perf_begin_frame();
void host_perf_end_frame();
HostPerfStats host_get_perf_stats();

// ---- Lifecycle / embedded runner -----------------------------------------
bool host_pump();
void host_request_stop();
/// True on platforms where on-screen keyboards would pop up on focus (mobile).
bool host_virtual_keyboard();
/// Run an engine adapter through the current backend's host loop. Used by
/// embedded hosts (OHOS NAPI engine thread, iOS UIKit host).
int run_engine(const EngineAdapter* adapter, const EngineLaunch& launch,
               const std::vector<std::string>& extra_args = {});

} // namespace nimbus::platform
