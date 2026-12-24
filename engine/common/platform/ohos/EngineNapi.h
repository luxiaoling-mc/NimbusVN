#pragma once
// Shared OHOS NAPI host shell for engine modules (krkr / artemis /
// onscripter on OpenHarmony).
//
// Owns the common surface/window lifecycle, touch/mouse/key input queue,
// save-dir / engine-args storage and the standard NAPI export table. Each
// engine module binds its neutral EngineAdapter accessor; the engine thread
// runs the shared PlatformHost run_engine() loop (OhosHost.cpp), just like
// the SDL3 callback entry.
#include "platform/PlatformHost.h"

#include <napi/native_api.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct NativeResourceManager;

namespace nimbus::platform {

class OhosEngineHost {
public:
    static OhosEngineHost& instance();

    // ---- engine-thread API ----
    void* wait_for_surface(); // nullptr when stop was requested (or timeout in ms > 0)
    void* surface_handle() const;
    void get_window_size(int* width, int* height) const;
    HostInputQueue& input() { return input_; }
    bool stop_requested() const { return stop_.load(); }
    void request_stop() { stop_.store(true); paused_.store(false); }
    bool paused() const { return paused_.load(); }
    bool consume_resume() { return resume_.exchange(false); }
    bool running() const { return running_.load(); }

    // UI callbacks requested by ArkTS through registerCallbacks (render thread).
    void notify_title(const char* title);
    void notify_fullscreen(bool fullscreen);
    void notify_ime(bool show, int x, int y, int w, int h);
    NativeResourceManager* resource_manager() const { return resource_manager_.load(); }

    OhosEngineHost(const OhosEngineHost&) = delete;
    OhosEngineHost& operator=(const OhosEngineHost&) = delete;

private:
    OhosEngineHost() = default;
    ~OhosEngineHost();

    void start(const std::string& game_path, const EngineAdapter* adapter);
    void thread_main(std::string game_path, std::string save_dir, std::string args,
                     const EngineAdapter* adapter);
    void release_ui_callbacks();

    static napi_value napi_init_engine(napi_env env, napi_callback_info info);
    static napi_value napi_set_surface(napi_env env, napi_callback_info info);
    static napi_value napi_update_window_size(napi_env env, napi_callback_info info);
    static napi_value napi_set_save_dir(napi_env env, napi_callback_info info);
    static napi_value napi_set_engine_args(napi_env env, napi_callback_info info);
    static napi_value napi_send_touch_event(napi_env env, napi_callback_info info);
    static napi_value napi_send_mouse_event(napi_env env, napi_callback_info info);
    static napi_value napi_send_key(napi_env env, napi_callback_info info);
    static napi_value napi_send_text(napi_env env, napi_callback_info info);
    static napi_value napi_pause(napi_env env, napi_callback_info info);
    static napi_value napi_resume(napi_env env, napi_callback_info info);
    static napi_value napi_shutdown(napi_env env, napi_callback_info info);
    static napi_value napi_is_running(napi_env env, napi_callback_info info);
    static napi_value napi_register_callbacks(napi_env env, napi_callback_info info);
    static napi_value napi_set_resource_manager(napi_env env, napi_callback_info info);

    friend napi_value ohos_engine_register_exports(napi_env env, napi_value exports,
                                                   const EngineAdapter* adapter);

    std::mutex mu_;
    std::string save_dir_;
    std::string engine_args_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> resume_{false};
    std::atomic<void*> surface_{nullptr};
    void* owned_native_window_ = nullptr;
    std::atomic<int> win_w_{1280};
    std::atomic<int> win_h_{720};
    std::atomic<NativeResourceManager*> resource_manager_{nullptr};
    napi_threadsafe_function title_cb_ = nullptr;
    napi_threadsafe_function fullscreen_cb_ = nullptr;
    napi_threadsafe_function ime_cb_ = nullptr;
    std::string title_;
    HostInputQueue input_;
};

// Registers the standard export table (initEngine / setSurface / ...) on
// `exports`. `adapter` is bound to this module's initEngine function data so
// several engine modules can share the platform host in one process.
napi_value ohos_engine_register_exports(napi_env env, napi_value exports,
                                        const EngineAdapter* adapter);

} // namespace nimbus::platform
