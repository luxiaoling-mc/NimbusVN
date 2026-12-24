// SDL3 backend for the neutral PlatformHost API. SDL3 types stay in this file
// (and SdlEntry.cpp); engine code sees only PlatformHost.h.
#include "platform/PlatformHost.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

extern "C" void SDL_SetMainReady(void);

namespace nimbus::platform {

namespace {

struct HostState {
    const EngineAdapter* adapter = nullptr;
    HostOptions host_opts;
    WindowOptions window_opts;
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_GLContext gl_context = nullptr;
    SDL_Surface* icon_surface = nullptr;
    bool sdl_inited = false;
    bool video_ready = false;
    bool active = false;
    bool engine_inited = false;
    bool blocking = false;
    bool stop_event_sent = false;
    HostResult result = HostResult::Continue;

    std::unique_ptr<TouchGesture> gesture;
    std::vector<HostEvent> touch_events;

    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    bool left_down = false;
    bool left_dragging = false;
    float left_down_x = 0.0f;
    float left_down_y = 0.0f;
    bool window_external = false;
};

HostState g;
std::atomic<bool> g_stop{false};

uint64_t now_ms() { return static_cast<uint64_t>(SDL_GetTicks()); }

HostResult dispatch_event(HostEvent ev) {
    if (g.result != HostResult::Continue) return g.result;
    if (!g.adapter || !g.adapter->event) return g.result;
    g.result = g.adapter->event(ev);
    return g.result;
}

#if defined(__EMSCRIPTEN__)
void emscripten_persist_storage() {
    EM_ASM({
        try {
            if (typeof FS !== 'undefined' && FS.syncfs) {
                FS.syncfs(false, function(err) {
                    if (err) console.warn('[host] IDBFS syncfs(write) failed: ' + err);
                });
            }
        } catch (e) {}
    });
}

void emscripten_prepare_storage() {
    EM_ASM({
        try {
            if (typeof FS === 'undefined' || typeof IDBFS === 'undefined') return;
            if (!FS.analyzePath('/save').exists) FS.mkdir('/save');
            var mounted = false;
            try {
                var look = FS.lookupPath('/save', { follow_mount: false });
                mounted = !!(look && look.node && look.node.mounted);
            } catch (e) {}
            if (!mounted) FS.mount(IDBFS, {}, '/save');
            FS.syncfs(true, function(err) {
                if (err) console.warn('[host] IDBFS syncfs(read) failed: ' + err);
            });
        } catch (e) {
            console.warn('[host] IDBFS mount failed: ' + e);
        }
    });
}

bool emscripten_on_visibility(int, const EmscriptenVisibilityChangeEvent* ev, void*) {
    if (ev && ev->hidden) emscripten_persist_storage();
    HostEvent hev;
    hev.type = HostEvent::Type::Resume;
    dispatch_event(std::move(hev));
    return false;
}

const char* emscripten_on_beforeunload(int, const void*, void*) {
    emscripten_persist_storage();
    return nullptr;
}
#endif

void drain_touch_events() {
    size_t i = 0;
    while (i < g.touch_events.size() && g.result == HostResult::Continue) {
        HostEvent ev = std::move(g.touch_events[i++]);
        dispatch_event(std::move(ev));
    }
    g.touch_events.erase(g.touch_events.begin(),
                         g.touch_events.begin() + static_cast<long>(i));
}

HostEvent touch_event(HostEvent::Type type, float x, float y) {
    HostEvent ev;
    ev.type = type;
    ev.x = x;
    ev.y = y;
    g.mouse_x = x;
    g.mouse_y = y;
    return ev;
}

void init_gesture() {
    g.gesture = std::make_unique<TouchGesture>(TouchCallbacks{
        [](float x, float y) {
            g.touch_events.push_back(touch_event(HostEvent::Type::MouseMove, x, y));
        },
        [](int button, bool down, float x, float y, bool click) {
            HostEvent ev = touch_event(down ? HostEvent::Type::MouseButtonDown
                                            : HostEvent::Type::MouseButtonUp,
                                       x, y);
            ev.button = button;
            ev.click = click;
            g.touch_events.push_back(std::move(ev));
        },
        [](int direction, float x, float y) {
            HostEvent ev = touch_event(HostEvent::Type::MouseWheel, x, y);
            ev.wheel_y = static_cast<float>(direction);
            g.touch_events.push_back(std::move(ev));
        },
        [](float x, float y) {
            g.touch_events.push_back(touch_event(HostEvent::Type::Menu, x, y));
        },
    });
}

void destroy_renderer() {
    if (g.renderer) {
        SDL_DestroyRenderer(g.renderer);
        g.renderer = nullptr;
    }
}

void destroy_gl_context() {
    if (g.gl_context) {
        SDL_GL_DestroyContext(g.gl_context);
        g.gl_context = nullptr;
    }
}

void destroy_window() {
    destroy_renderer();
    destroy_gl_context();
    if (g.icon_surface) {
        SDL_DestroySurface(g.icon_surface);
        g.icon_surface = nullptr;
    }
    if (g.window) {
        SDL_DestroyWindow(g.window);
        g.window = nullptr;
    }
}

uint8_t map_mods(SDL_Keymod mod) {
    uint8_t m = 0;
    if (mod & SDL_KMOD_SHIFT) m |= HostModShift;
    if (mod & SDL_KMOD_CTRL) m |= HostModCtrl;
    if (mod & SDL_KMOD_ALT) m |= HostModAlt;
    if (mod & SDL_KMOD_GUI) m |= HostModGui;
    return m;
}

void handle_sdl_event(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT: {
            HostEvent ev;
            ev.type = HostEvent::Type::Quit;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            HostEvent ev;
            ev.type = e.type == SDL_EVENT_KEY_DOWN ? HostEvent::Type::KeyDown
                                                   : HostEvent::Type::KeyUp;
            ev.key = static_cast<HostKey>(static_cast<uint32_t>(e.key.scancode));
            ev.mods = map_mods(e.key.mod);
            ev.repeat = e.key.repeat;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_TEXT_INPUT: {
            HostEvent ev;
            ev.type = HostEvent::Type::TextInput;
            if (e.text.text) ev.text = e.text.text;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            if (e.motion.which == SDL_TOUCH_MOUSEID) break;
            if (g.left_down && (e.motion.state & SDL_BUTTON_LMASK)) {
                const float dx = e.motion.x - g.left_down_x;
                const float dy = e.motion.y - g.left_down_y;
                if (dx * dx + dy * dy > 16.0f) g.left_dragging = true;
            }
            HostEvent ev;
            ev.type = HostEvent::Type::MouseMove;
            ev.x = e.motion.x;
            ev.y = e.motion.y;
            ev.xrel = e.motion.xrel;
            ev.yrel = e.motion.yrel;
            g.mouse_x = ev.x;
            g.mouse_y = ev.y;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (e.button.which == SDL_TOUCH_MOUSEID) break;
            const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            HostEvent ev;
            ev.type = down ? HostEvent::Type::MouseButtonDown
                           : HostEvent::Type::MouseButtonUp;
            ev.x = e.button.x;
            ev.y = e.button.y;
            g.mouse_x = ev.x;
            g.mouse_y = ev.y;
            switch (e.button.button) {
                case SDL_BUTTON_LEFT: ev.button = 1; break;
                case SDL_BUTTON_MIDDLE: ev.button = 2; break;
                case SDL_BUTTON_RIGHT: ev.button = 3; break;
                default: ev.button = 0; break;
            }
            if (ev.button == 1) {
                if (down) {
                    g.left_down = true;
                    g.left_dragging = false;
                    g.left_down_x = ev.x;
                    g.left_down_y = ev.y;
                } else {
                    ev.click = !g.left_dragging;
                    g.left_down = false;
                    g.left_dragging = false;
                }
            }
            if (ev.button != 0) dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            if (e.wheel.which == SDL_TOUCH_MOUSEID) break;
            HostEvent ev;
            ev.type = HostEvent::Type::MouseWheel;
            ev.x = g.mouse_x;
            ev.y = g.mouse_y;
            ev.wheel_x = e.wheel.x;
            ev.wheel_y = e.wheel.y;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            if (!g.gesture) break;
            int w = 0, h = 0;
            host_get_window_size(&w, &h);
            if (w <= 0 || h <= 0) break;
            const float x = e.tfinger.x * static_cast<float>(w);
            const float y = e.tfinger.y * static_cast<float>(h);
            const int id = static_cast<int>(e.tfinger.fingerID);
            const uint64_t t = now_ms();
            if (e.type == SDL_EVENT_FINGER_DOWN)
                g.gesture->down(id, x, y, t);
            else if (e.type == SDL_EVENT_FINGER_MOTION)
                g.gesture->move(id, x, y, t);
            else if (e.type == SDL_EVENT_FINGER_UP)
                g.gesture->up(id, x, y, t);
            else
                g.gesture->cancel(id, t);
            drain_touch_events();
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_LOST: {
            if (g.gesture) {
                g.gesture->reset();
                drain_touch_events();
            }
            HostEvent ev;
            ev.type = HostEvent::Type::FocusLost;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_GAINED: {
            HostEvent ev;
            ev.type = HostEvent::Type::FocusGained;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_WINDOW_RESIZED: {
            HostEvent ev;
            ev.type = HostEvent::Type::Resize;
            ev.width = e.window.data1;
            ev.height = e.window.data2;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            HostEvent ev;
            ev.type = HostEvent::Type::Expose;
            dispatch_event(std::move(ev));
            break;
        }
        case SDL_EVENT_DID_ENTER_BACKGROUND:
        case SDL_EVENT_DID_ENTER_FOREGROUND: {
            HostEvent ev;
            ev.type = HostEvent::Type::Resume;
            dispatch_event(std::move(ev));
            break;
        }
        default:
            break;
    }
}

SDL_Renderer* ensure_renderer() {
    if (!g.renderer && g.window) g.renderer = SDL_CreateRenderer(g.window, nullptr);
    return g.renderer;
}

SDL_BlendMode to_sdl_blend(HostBlendMode m) {
    switch (m) {
        case HostBlendMode::None: return SDL_BLENDMODE_NONE;
        case HostBlendMode::Add: return SDL_BLENDMODE_ADD;
        case HostBlendMode::Mod: return SDL_BLENDMODE_MOD;
        case HostBlendMode::AlphaMultiply:
            return SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                SDL_BLENDOPERATION_ADD);
        case HostBlendMode::BlendPremult:
            return SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                SDL_BLENDOPERATION_ADD);
        case HostBlendMode::SwWrite:
            return SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ZERO,
                SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDFACTOR_SRC_ALPHA,
                SDL_BLENDOPERATION_ADD);
        case HostBlendMode::Blend: break;
    }
    return SDL_BLENDMODE_BLEND;
}

SDL_TextureAccess to_sdl_access(HostTextureAccess a) {
    switch (a) {
        case HostTextureAccess::Streaming: return SDL_TEXTUREACCESS_STREAMING;
        case HostTextureAccess::Target: return SDL_TEXTUREACCESS_TARGET;
        case HostTextureAccess::Static: break;
    }
    return SDL_TEXTUREACCESS_STATIC;
}

SDL_PixelFormat to_sdl_format(HostTextureFormat f) {
    switch (f) {
        case HostTextureFormat::Argb8: return SDL_PIXELFORMAT_ARGB8888;
        case HostTextureFormat::Abgr8: return SDL_PIXELFORMAT_ABGR8888;
        case HostTextureFormat::Rgba8: break;
    }
    return SDL_PIXELFORMAT_RGBA32;
}

HostResult host_init_impl(const EngineAdapter* adapter, void** appstate,
                          int argc, char** argv) {
    g = HostState{};
    g.adapter = adapter;
    g.active = true;
    g_stop.store(false);
    if (appstate) *appstate = &g;
    if (!adapter) return HostResult::Failure;

    HostOptions hopts;
    WindowOptions wopts;
    HostResult r = HostResult::Continue;
    if (adapter->parse_args) r = adapter->parse_args(argc, argv, hopts, wopts);
    if (r != HostResult::Continue) {
        g.result = r;
        return r;
    }
    g.host_opts = hopts;
    g.window_opts = wopts;
    g.blocking = adapter->run != nullptr;

    if (hopts.touch_gestures) SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    if (hopts.uncapped_loop)
        SDL_SetHintWithPriority(SDL_HINT_MAIN_CALLBACK_RATE, "0", SDL_HINT_OVERRIDE);
    if (hopts.dummy_audio) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");

    if (hopts.init_video || hopts.init_audio) {
        SDL_InitFlags flags = 0;
        if (hopts.init_video) flags |= SDL_INIT_VIDEO;
        if (hopts.init_audio) flags |= SDL_INIT_AUDIO;
        if (!SDL_Init(flags)) {
            if (hopts.optional_video && !hopts.init_audio) {
                fprintf(stderr, "[host] SDL video unavailable (%s); running headless\n",
                        SDL_GetError());
                g.video_ready = false;
            } else {
                fprintf(stderr, "[host] SDL_Init failed: %s\n", SDL_GetError());
                g.result = HostResult::Failure;
                return HostResult::Failure;
            }
        } else {
            g.sdl_inited = true;
            g.video_ready = hopts.init_video;
        }
    }
    if (hopts.touch_gestures) init_gesture();
#if defined(__EMSCRIPTEN__)
    emscripten_prepare_storage();
    emscripten_set_visibilitychange_callback(nullptr, true, emscripten_on_visibility);
    emscripten_set_beforeunload_callback(nullptr, emscripten_on_beforeunload);
#endif

    g.engine_inited = true;
    r = adapter->init ? adapter->init() : HostResult::Continue;
    if (r != HostResult::Continue) {
        g.result = r;
        return r;
    }
    if (adapter->run) {
        r = adapter->run();
        g.result = r;
        return r;
    }
    return HostResult::Continue;
}

HostResult host_event_impl(void* appstate, SDL_Event* event) {
    (void)appstate;
    if (!g.active) return HostResult::Continue;
    if (g.result != HostResult::Continue) return g.result;
    if (event) {
        handle_sdl_event(*event);
        drain_touch_events();
    }
    return g.result;
}

HostResult host_iterate_impl(void* appstate) {
    (void)appstate;
    if (!g.active) return HostResult::Success;
    if (g.result != HostResult::Continue) return g.result;
    if (g_stop.exchange(false)) {
        g.result = HostResult::Success;
        return g.result;
    }
    host_perf_begin_frame();
    if (g.gesture) {
        g.gesture->tick(now_ms());
        drain_touch_events();
        if (g.result != HostResult::Continue)
        {
            host_perf_end_frame();
            return g.result;
        }
    }
    if (g.adapter && g.adapter->iterate) {
        const HostResult r = g.adapter->iterate();
        if (g.result == HostResult::Continue) g.result = r;
    }
    host_perf_end_frame();
    return g.result;
}

void host_quit_impl(void* appstate, HostResult result) {
    (void)appstate;
    if (!g.active) return;
    host_perf_set_enabled(false);
    if (g.engine_inited && g.adapter && g.adapter->quit) g.adapter->quit(result);
    g.gesture.reset();
    destroy_window();
    if (g.sdl_inited) SDL_Quit();
#if defined(__EMSCRIPTEN__)
    emscripten_persist_storage();
    emscripten_set_visibilitychange_callback(nullptr, true, nullptr);
    emscripten_set_beforeunload_callback(nullptr, nullptr);
#endif
    g = HostState{};
    g_stop.store(false);
}

SDL_AppResult to_sdl_result(HostResult r) {
    switch (r) {
        case HostResult::Continue: return SDL_APP_CONTINUE;
        case HostResult::Success: return SDL_APP_SUCCESS;
        case HostResult::Failure: break;
    }
    return SDL_APP_FAILURE;
}

} // namespace

// ---------------------------------------------------------------------------
// Window / display / input helpers
// ---------------------------------------------------------------------------

void* host_window() { return g.window; }
bool host_video_ready() { return g.video_ready; }

bool host_create_window(const WindowOptions& o) {
    if (!g.video_ready) return false;
    if (g.window) return true;

    Uint64 flags = 0;
    if (o.opengl) flags |= SDL_WINDOW_OPENGL;
    if (o.vulkan) flags |= SDL_WINDOW_VULKAN;
    bool want_fullscreen = o.fullscreen;
#if defined(__ANDROID__) || defined(__IPHONEOS__) || defined(__EMSCRIPTEN__)
    want_fullscreen = true;
#endif
    if (want_fullscreen)
        flags |= SDL_WINDOW_FULLSCREEN;
    else if (o.resizable)
        flags |= SDL_WINDOW_RESIZABLE;
    if (o.hidden) flags |= SDL_WINDOW_HIDDEN;

    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, o.title.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, o.width);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, o.height);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, flags);
    g.window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!g.window) {
        fprintf(stderr, "NimbusVN: window creation failed: %s\n", SDL_GetError());
        return false;
    }
    g.window_opts = o;
    g.window_external = false;
    if (want_fullscreen && !SDL_SetWindowFullscreen(g.window, true))
        fprintf(stderr, "NimbusVN: fullscreen failed: %s\n", SDL_GetError());
    return true;
}

bool host_recreate_window(const WindowOptions& options) {
    destroy_window();
    return host_create_window(options);
}

void host_show_window() { if (g.window) SDL_ShowWindow(g.window); }
void host_hide_window() { if (g.window) SDL_HideWindow(g.window); }
void host_set_title(const char* title) {
    if (g.window && title) SDL_SetWindowTitle(g.window, title);
}
const char* host_get_title() {
    return g.window ? SDL_GetWindowTitle(g.window) : "";
}
void host_set_fullscreen(bool fullscreen) {
    if (g.window) SDL_SetWindowFullscreen(g.window, fullscreen);
}
bool host_set_window_size(int width, int height) {
    if (!g.window) return false;
    return SDL_SetWindowSize(g.window, width, height);
}
void host_get_window_size(int* w, int* h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (g.window) SDL_GetWindowSize(g.window, w, h);
}
void host_get_window_size_pixels(int* w, int* h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (g.window) SDL_GetWindowSizeInPixels(g.window, w, h);
}
void host_get_window_position(int* x, int* y) {
    if (x) *x = 0;
    if (y) *y = 0;
    if (g.window) SDL_GetWindowPosition(g.window, x, y);
}
void host_get_desktop_size(int* w, int* h) {
    int dw = 640, dh = 480;
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display);
    if (mode) {
        dw = mode->w;
        dh = mode->h;
    }
    if (w) *w = dw;
    if (h) *h = dh;
}
bool host_get_desktop_usable_bounds(int* x, int* y, int* w, int* h) {
    SDL_Rect rect{0, 0, 0, 0};
    const bool ok = SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &rect);
    if (x) *x = rect.x;
    if (y) *y = rect.y;
    if (w) *w = rect.w;
    if (h) *h = rect.h;
    return ok;
}
void host_set_icon(const void* pixels, int width, int height, int pitch) {
    if (!g.window || !pixels || width <= 0 || height <= 0) return;
    if (g.icon_surface) {
        SDL_DestroySurface(g.icon_surface);
        g.icon_surface = nullptr;
    }
    g.icon_surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_ARGB8888);
    if (!g.icon_surface) return;
    for (int y = 0; y < height; ++y) {
        std::memcpy(static_cast<uint8_t*>(g.icon_surface->pixels) +
                        static_cast<size_t>(y) * static_cast<size_t>(g.icon_surface->pitch),
                    static_cast<const uint8_t*>(pixels) +
                        static_cast<size_t>(y) * static_cast<size_t>(pitch),
                    static_cast<size_t>(width) * 4u);
    }
    SDL_SetWindowIcon(g.window, g.icon_surface);
}
void host_minimize_window() { if (g.window) SDL_MinimizeWindow(g.window); }
void host_show_cursor(bool show) {
    if (show)
        SDL_ShowCursor();
    else
        SDL_HideCursor();
}
void host_warp_mouse(float x, float y) {
    if (g.window) SDL_WarpMouseInWindow(g.window, x, y);
}
void host_get_mouse(float* x, float* y) {
    float mx = 0.0f, my = 0.0f;
    if (g.window) SDL_GetMouseState(&mx, &my);
    if (x) *x = mx;
    if (y) *y = my;
}
void host_show_ime() { if (g.window) SDL_StartTextInput(g.window); }
void host_hide_ime() { if (g.window) SDL_StopTextInput(g.window); }
bool host_window_visible() {
    return g.window && !(SDL_GetWindowFlags(g.window) & SDL_WINDOW_HIDDEN);
}
bool host_virtual_keyboard() {
#if defined(__ANDROID__) || defined(__IPHONEOS__)
    return true;
#else
    return false;
#endif
}
const char* host_last_error() { return SDL_GetError(); }

// ---------------------------------------------------------------------------
// GL / Vulkan helpers
// ---------------------------------------------------------------------------

bool host_gl_create_context(int major, int minor, bool es) {
    if (!g.window) return false;
    destroy_gl_context();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE);
    g.gl_context = SDL_GL_CreateContext(g.window);
    if (!g.gl_context) return false;
    return SDL_GL_MakeCurrent(g.window, g.gl_context);
}

bool host_gl_make_current() {
    if (!g.window || !g.gl_context) return false;
    return SDL_GL_MakeCurrent(g.window, g.gl_context);
}

void host_gl_destroy_context() { destroy_gl_context(); }

bool host_gl_set_swap_interval(int interval) {
    return SDL_GL_SetSwapInterval(interval);
}

void host_gl_swap_buffers() {
    if (g.window) SDL_GL_SwapWindow(g.window);
}

void* host_gl_get_proc(const char* name) {
    return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
}

bool host_vulkan_load() { return SDL_Vulkan_LoadLibrary(nullptr); }

const char* const* host_vulkan_instance_extensions(uint32_t* count) {
    return SDL_Vulkan_GetInstanceExtensions(count);
}

bool host_vulkan_create_surface(void* instance, uint64_t* surface) {
    if (!g.window || !surface) return false;
    VkSurfaceKHR s{};
    if (!SDL_Vulkan_CreateSurface(g.window, reinterpret_cast<VkInstance>(instance),
                                  nullptr, &s))
        return false;
    uint64_t out = 0;
    std::memcpy(&out, &s, sizeof(s) < sizeof(out) ? sizeof(s) : sizeof(out));
    *surface = out;
    return true;
}

void host_vulkan_unload() { SDL_Vulkan_UnloadLibrary(); }

// ---------------------------------------------------------------------------
// 2D renderer helpers
// ---------------------------------------------------------------------------

bool host_renderer_ready() { return ensure_renderer() != nullptr; }

bool host_renderer_attach_window(void* native_window) {
    if (!native_window) return false;
    if (g.window && g.window != native_window) return false;
    g.window = static_cast<SDL_Window*>(native_window);
    g.window_external = true;
    return true;
}

void host_renderer_detach_window() {
    if (!g.window_external) return;
    destroy_renderer();
    g.window = nullptr;
    g.window_external = false;
}

bool host_renderer_set_logical_presentation(int w, int h, bool letterbox) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return false;
    return SDL_SetRenderLogicalPresentation(
        r, w, h, letterbox ? SDL_LOGICAL_PRESENTATION_LETTERBOX
                            : SDL_LOGICAL_PRESENTATION_DISABLED);
}

void host_renderer_get_output_size(int* w, int* h) {
    int ow = 0, oh = 0;
    if (g.renderer) SDL_GetCurrentRenderOutputSize(g.renderer, &ow, &oh);
    if (w) *w = ow;
    if (h) *h = oh;
}

void host_renderer_get_logical_presentation(int* w, int* h, int* mode) {
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation lm = SDL_LOGICAL_PRESENTATION_DISABLED;
    if (g.renderer)
        SDL_GetRenderLogicalPresentation(g.renderer, &lw, &lh, &lm);
    if (w) *w = lw;
    if (h) *h = lh;
    if (mode) *mode = static_cast<int>(lm);
}

bool host_renderer_set_vsync(bool on) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return false;
    if (!SDL_SetRenderVSync(r, on ? 1 : 0)) {
        if (on) fprintf(stderr, "[render] vsync unavailable: %s\n", SDL_GetError());
        return false;
    }
    return on;
}

const char* host_renderer_name() {
    SDL_Renderer* r = ensure_renderer();
    return r ? SDL_GetRendererName(r) : "";
}

int host_render_driver_count() { return SDL_GetNumRenderDrivers(); }
const char* host_render_driver_name(int index) { return SDL_GetRenderDriver(index); }

void* host_renderer_create_texture(int w, int h, HostTextureAccess access,
                                   HostTextureFormat format) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return nullptr;
    return SDL_CreateTexture(r, to_sdl_format(format), to_sdl_access(access), w, h);
}

void host_renderer_destroy_texture(void* tex) {
    if (tex) SDL_DestroyTexture(static_cast<SDL_Texture*>(tex));
}

void host_renderer_update_texture(void* tex, const void* pixels, int pitch,
                                  const HostRect* src) {
    if (!tex) return;
    SDL_Rect rect{0, 0, 0, 0};
    SDL_Rect* prect = nullptr;
    if (src) {
        rect.x = static_cast<int>(src->x);
        rect.y = static_cast<int>(src->y);
        rect.w = static_cast<int>(src->w);
        rect.h = static_cast<int>(src->h);
        prect = &rect;
    }
    SDL_UpdateTexture(static_cast<SDL_Texture*>(tex), prect, pixels, pitch);
}

bool host_renderer_lock_texture(void* tex, void** pixels, int* pitch) {
    if (!tex) return false;
    return SDL_LockTexture(static_cast<SDL_Texture*>(tex), nullptr, pixels, pitch);
}

void host_renderer_unlock_texture(void* tex) {
    if (tex) SDL_UnlockTexture(static_cast<SDL_Texture*>(tex));
}

bool host_renderer_texture_size(void* tex, float* w, float* h) {
    if (!tex) return false;
    return SDL_GetTextureSize(static_cast<SDL_Texture*>(tex), w, h);
}

void host_renderer_set_texture_blend(void* tex, HostBlendMode mode) {
    if (tex) SDL_SetTextureBlendMode(static_cast<SDL_Texture*>(tex), to_sdl_blend(mode));
}

void host_renderer_set_texture_alpha_mod(void* tex, uint8_t a) {
    if (tex) SDL_SetTextureAlphaMod(static_cast<SDL_Texture*>(tex), a);
}

void host_renderer_set_texture_color_mod(void* tex, uint8_t r, uint8_t g, uint8_t b) {
    if (tex) SDL_SetTextureColorMod(static_cast<SDL_Texture*>(tex), r, g, b);
}

void* host_renderer_get_target() {
    SDL_Renderer* r = ensure_renderer();
    return r ? SDL_GetRenderTarget(r) : nullptr;
}

void host_renderer_set_target(void* tex) {
    SDL_Renderer* r = ensure_renderer();
    if (r) SDL_SetRenderTarget(r, static_cast<SDL_Texture*>(tex));
}

bool host_renderer_clip_enabled() {
    SDL_Renderer* r = ensure_renderer();
    return r ? SDL_RenderClipEnabled(r) : false;
}

void host_renderer_get_clip_rect(int* x, int* y, int* w, int* h) {
    SDL_Rect r{0, 0, 0, 0};
    if (g.renderer) SDL_GetRenderClipRect(g.renderer, &r);
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (w) *w = r.w;
    if (h) *h = r.h;
}

void host_renderer_set_clip_rect(int x, int y, int w, int h) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return;
    SDL_Rect rect{x, y, w, h};
    SDL_SetRenderClipRect(r, &rect);
}

void host_renderer_clear_clip() {
    SDL_Renderer* r = ensure_renderer();
    if (r) SDL_SetRenderClipRect(r, nullptr);
}

void host_renderer_set_draw_blend(HostBlendMode mode) {
    SDL_Renderer* r = ensure_renderer();
    if (r) SDL_SetRenderDrawBlendMode(r, to_sdl_blend(mode));
}

void host_renderer_set_draw_color(uint8_t rr, uint8_t gg, uint8_t bb, uint8_t aa) {
    SDL_Renderer* r = ensure_renderer();
    if (r) SDL_SetRenderDrawColor(r, rr, gg, bb, aa);
}

void host_renderer_clear() {
    SDL_Renderer* r = ensure_renderer();
    if (r) SDL_RenderClear(r);
}

void host_renderer_fill_rect(const HostRect& dst) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return;
    SDL_FRect rect{dst.x, dst.y, dst.w, dst.h};
    SDL_RenderFillRect(r, &rect);
}

void host_renderer_draw_texture(void* tex, const HostRect* src, const HostRect* dst) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return;
    SDL_FRect s_sdl{0, 0, 0, 0}, d_sdl{0, 0, 0, 0};
    if (src) s_sdl = SDL_FRect{src->x, src->y, src->w, src->h};
    if (dst) d_sdl = SDL_FRect{dst->x, dst->y, dst->w, dst->h};
    SDL_RenderTexture(r, static_cast<SDL_Texture*>(tex), src ? &s_sdl : nullptr,
                      dst ? &d_sdl : nullptr);
}

void host_renderer_draw_texture_affine(void* tex, const HostRect* src,
                                       const HostPoint& origin,
                                       const HostPoint& right,
                                       const HostPoint& down) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return;
    SDL_FRect s_sdl{0, 0, 0, 0};
    if (src) s_sdl = SDL_FRect{src->x, src->y, src->w, src->h};
    const SDL_FPoint o{origin.x, origin.y}, rt{right.x, right.y}, d{down.x, down.y};
    SDL_RenderTextureAffine(r, static_cast<SDL_Texture*>(tex), src ? &s_sdl : nullptr,
                            &o, &rt, &d);
}

void host_renderer_draw_geometry(void* tex, const HostVertex* verts, int nverts,
                                 const int* indices, int nindices) {
    if (nverts <= 0 || !verts) return;
    SDL_Renderer* r = ensure_renderer();
    if (!r) return;
    std::vector<SDL_Vertex> sdl_verts;
    sdl_verts.reserve(static_cast<size_t>(nverts));
    for (int i = 0; i < nverts; ++i) {
        SDL_Vertex v;
        v.position = {verts[i].x, verts[i].y};
        v.color = {verts[i].r / 255.0f, verts[i].g / 255.0f, verts[i].b / 255.0f,
                   verts[i].a / 255.0f};
        v.tex_coord = {verts[i].u, verts[i].v};
        sdl_verts.push_back(v);
    }
    SDL_RenderGeometry(r, static_cast<SDL_Texture*>(tex), sdl_verts.data(), nverts,
                       indices, nindices);
}

void host_renderer_present() {
    SDL_Renderer* r = ensure_renderer();
    if (r) SDL_RenderPresent(r);
}

bool host_renderer_read_pixels(int* w, int* h, std::vector<uint8_t>* rgba) {
    SDL_Renderer* r = ensure_renderer();
    if (!r || !rgba) return false;
    SDL_Surface* snap = SDL_RenderReadPixels(r, nullptr);
    if (!snap) return false;
    const bool needs_convert = snap->format != SDL_PIXELFORMAT_RGBA32;
    SDL_Surface* surf =
        needs_convert ? SDL_ConvertSurface(snap, SDL_PIXELFORMAT_RGBA32) : snap;
    if (needs_convert) SDL_DestroySurface(snap);
    if (!surf) return false;
    if (w) *w = surf->w;
    if (h) *h = surf->h;
    rgba->resize(static_cast<size_t>(surf->w) * static_cast<size_t>(surf->h) * 4);
    for (int y = 0; y < surf->h; ++y) {
        const uint8_t* src =
            static_cast<const uint8_t*>(surf->pixels) + static_cast<size_t>(y) * surf->pitch;
        uint8_t* dst = rgba->data() + static_cast<size_t>(y) * static_cast<size_t>(surf->w) * 4;
        std::memcpy(dst, src, static_cast<size_t>(surf->w) * 4);
    }
    SDL_DestroySurface(surf);
    return true;
}

bool host_renderer_window_to_render(float wx, float wy, float* rx, float* ry) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return false;
    return SDL_RenderCoordinatesFromWindow(r, wx, wy, rx, ry);
}

bool host_renderer_render_to_window(float rx, float ry, float* wx, float* wy) {
    SDL_Renderer* r = ensure_renderer();
    if (!r) return false;
    return SDL_RenderCoordinatesToWindow(r, rx, ry, wx, wy);
}

// ---------------------------------------------------------------------------
// Lifecycle / runner
// ---------------------------------------------------------------------------

bool host_pump() {
    if (!g.active) return false;
    if (g.result != HostResult::Continue) return false;

    if (g_stop.exchange(false)) {
        if (g.blocking && !g.stop_event_sent && g.adapter && g.adapter->event) {
            g.stop_event_sent = true;
            HostEvent ev;
            ev.type = HostEvent::Type::Quit;
            dispatch_event(std::move(ev));
        } else if (!g.blocking) {
            g.result = HostResult::Success;
            return false;
        }
    }

    SDL_Event ev;
    if (g.sdl_inited) {
        while (SDL_PollEvent(&ev)) {
            if (g.result != HostResult::Continue) break;
            handle_sdl_event(ev);
            drain_touch_events();
        }
    }
    if (g.gesture && g.result == HostResult::Continue) {
        g.gesture->tick(now_ms());
        drain_touch_events();
    }
    return g.result == HostResult::Continue;
}

void host_request_stop() { g_stop.store(true); }

int run_engine(const EngineAdapter* adapter, const EngineLaunch& launch,
               const std::vector<std::string>& extra_args) {
    if (!adapter) return 1;
    std::vector<std::string> argv =
        build_engine_argv(adapter->name, launch, adapter->save_dir_flag,
                          adapter->default_args);
    argv.insert(argv.end(), extra_args.begin(), extra_args.end());
    std::vector<char*> cargv;
    cargv.reserve(argv.size());
    for (auto& s : argv) cargv.push_back(s.data());

    SDL_SetMainReady();
    void* state = nullptr;
    HostResult rc =
        host_init_impl(adapter, &state, static_cast<int>(cargv.size()), cargv.data());
    while (rc == HostResult::Continue) {
        if (g_stop.exchange(false)) {
            rc = HostResult::Success;
            break;
        }
        SDL_Event ev;
        bool events_done = false;
        while (SDL_PollEvent(&ev)) {
            rc = host_event_impl(state, &ev);
            if (rc != HostResult::Continue) {
                events_done = true;
                break;
            }
        }
        if (events_done) break;
        if (g_stop.exchange(false)) {
            rc = HostResult::Success;
            break;
        }
        rc = host_iterate_impl(state);
    }
    host_quit_impl(state, rc);
    return rc == HostResult::Failure ? 1 : 0;
}

// Internal entry points used by the shared SdlEntry.cpp (SDL types stay here).
extern "C" SDL_AppResult nimbus_sdl_app_init(const EngineAdapter* adapter, void** appstate,
                                             int argc, char** argv) {
    return to_sdl_result(host_init_impl(adapter, appstate, argc, argv));
}

extern "C" SDL_AppResult nimbus_sdl_app_event(void* appstate, SDL_Event* event) {
    return to_sdl_result(host_event_impl(appstate, event));
}

extern "C" SDL_AppResult nimbus_sdl_app_iterate(void* appstate) {
    return to_sdl_result(host_iterate_impl(appstate));
}

extern "C" void nimbus_sdl_app_quit(void* appstate, SDL_AppResult result) {
    HostResult r = HostResult::Failure;
    if (result == SDL_APP_SUCCESS) r = HostResult::Success;
    else if (result == SDL_APP_CONTINUE) r = HostResult::Continue;
    host_quit_impl(appstate, r);
}

} // namespace nimbus::platform
