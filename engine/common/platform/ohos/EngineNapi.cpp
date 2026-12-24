// Shared OHOS NAPI host shell (see ohos/EngineNapi.h).
#include "platform/ohos/EngineNapi.h"

#include "platform/PlatformHost.h"
#include "platform/PlatformInfo.h"

#include <hilog/log.h>
#include <native_window/external_window.h>
#include <rawfile/raw_file_manager.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x3200
#define LOG_TAG "nimbus_host"

namespace nimbus::platform {

namespace {

std::string get_string(napi_env env, napi_value value) {
    size_t len = 0;
    napi_get_value_string_utf8(env, value, nullptr, 0, &len);
    std::string out(len, '\0');
    if (len > 0) napi_get_value_string_utf8(env, value, out.data(), len + 1, &len);
    return out;
}

napi_value bool_value(napi_env env, bool v) {
    napi_value r;
    napi_get_boolean(env, v, &r);
    return r;
}

napi_value undefined_value(napi_env env) {
    napi_value r;
    napi_get_undefined(env, &r);
    return r;
}

} // namespace

OhosEngineHost& OhosEngineHost::instance() {
    static OhosEngineHost host;
    return host;
}

OhosEngineHost::~OhosEngineHost() {
    stop_.store(true);
    if (thread_.joinable()) thread_.join();
    release_ui_callbacks();
    if (owned_native_window_)
        OH_NativeWindow_DestroyNativeWindow(static_cast<OHNativeWindow*>(owned_native_window_));
}

void OhosEngineHost::release_ui_callbacks() {
    if (title_cb_) {
        napi_release_threadsafe_function(title_cb_, napi_tsfn_release);
        title_cb_ = nullptr;
    }
    if (fullscreen_cb_) {
        napi_release_threadsafe_function(fullscreen_cb_, napi_tsfn_release);
        fullscreen_cb_ = nullptr;
    }
    if (ime_cb_) {
        napi_release_threadsafe_function(ime_cb_, napi_tsfn_release);
        ime_cb_ = nullptr;
    }
}

void OhosEngineHost::notify_title(const char* title) {
    title_ = title ? title : "";
    if (!title_cb_) return;
    char* data = strdup(title ? title : "");
    if (!data) return;
    if (napi_call_threadsafe_function(title_cb_, data, napi_tsfn_blocking) != napi_ok) free(data);
}

void OhosEngineHost::notify_fullscreen(bool fullscreen) {
    if (!fullscreen_cb_) return;
    bool* data = new bool(fullscreen);
    if (napi_call_threadsafe_function(fullscreen_cb_, data, napi_tsfn_blocking) != napi_ok)
        delete data;
}

void OhosEngineHost::notify_ime(bool show, int x, int y, int w, int h) {
    if (!ime_cb_) return;
    int* data = new int[5]{show ? 1 : 0, x, y, w, h};
    if (napi_call_threadsafe_function(ime_cb_, data, napi_tsfn_blocking) != napi_ok)
        delete[] data;
}

void* OhosEngineHost::wait_for_surface() {
    while (!stop_.load() && surface_.load() == nullptr) usleep(16000);
    if (stop_.load()) return nullptr;
    return surface_.load();
}

void* OhosEngineHost::surface_handle() const { return surface_.load(); }

void OhosEngineHost::get_window_size(int* width, int* height) const {
    if (width) *width = win_w_.load();
    if (height) *height = win_h_.load();
}

void OhosEngineHost::start(const std::string& game_path, const EngineAdapter* adapter) {
    if (thread_.joinable()) {
        if (running_.load()) return;
        thread_.join();
    }
    std::string save_dir, args;
    {
        std::lock_guard<std::mutex> lock(mu_);
        save_dir = save_dir_;
        args = engine_args_;
    }
    stop_.store(false);
    paused_.store(false);
    running_.store(false);
    resume_.store(false);
    input_.reset();
    thread_ = std::thread(&OhosEngineHost::thread_main, this, game_path, save_dir, args,
                          adapter);
}

void OhosEngineHost::thread_main(std::string game_path, std::string save_dir,
                                 std::string args, const EngineAdapter* adapter) {
    void* surface = wait_for_surface();
    if (!surface) return;
    if (!adapter) {
        OH_LOG_ERROR(LOG_APP, "no engine adapter registered");
        return;
    }
    running_.store(true);
    EngineLaunch launch;
    launch.path = game_path;
    launch.save_dir = save_dir;
    launch.args = parse_engine_args(args);
    const int rc = run_engine(adapter, launch);
    running_.store(false);
    OH_LOG_INFO(LOG_APP, "engine thread exited rc=%{public}d", rc);
}

napi_value OhosEngineHost::napi_init_engine(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    void* data = nullptr;
    napi_get_cb_info(env, info, &argc, argv, nullptr, &data);
    if (argc < 1) return bool_value(env, false);
    std::string project = get_string(env, argv[0]);
    if (project.empty()) return bool_value(env, false);
    const EngineAdapter* adapter = static_cast<const EngineAdapter*>(data);
    if (!adapter) return bool_value(env, false);

    OhosEngineHost& host = instance();
    if (host.running_.load()) return bool_value(env, false);
    host.start(project, adapter);
    OH_LOG_INFO(LOG_APP, "initEngine: %{public}s", project.c_str());
    return bool_value(env, true);
}

napi_value OhosEngineHost::napi_set_surface(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return bool_value(env, false);
    std::string id = get_string(env, argv[0]);
    uint64_t surface_id = std::strtoull(id.c_str(), nullptr, 10);
    OHNativeWindow* nw = nullptr;
    if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface_id, &nw) != 0 || !nw)
        return bool_value(env, false);
    OhosEngineHost& host = instance();
    std::lock_guard<std::mutex> lock(host.mu_);
    if (host.owned_native_window_ && !host.running_.load()) {
        OH_NativeWindow_DestroyNativeWindow(static_cast<OHNativeWindow*>(host.owned_native_window_));
        host.owned_native_window_ = nullptr;
    }
    if (!host.owned_native_window_) host.owned_native_window_ = nw;
    host.surface_.store(nw);
    return bool_value(env, true);
}

napi_value OhosEngineHost::napi_update_window_size(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    int32_t w = 0, h = 0;
    if (argc >= 2) {
        napi_get_value_int32(env, argv[0], &w);
        napi_get_value_int32(env, argv[1], &h);
    }
    if (w > 0 && h > 0) {
        instance().win_w_.store(w);
        instance().win_h_.store(h);
    }
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_set_save_dir(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc >= 1) {
        std::string dir = get_string(env, argv[0]);
        std::lock_guard<std::mutex> lock(instance().mu_);
        instance().save_dir_ = dir;
    }
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_set_engine_args(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc >= 1) {
        std::string args = get_string(env, argv[0]);
        std::lock_guard<std::mutex> lock(instance().mu_);
        instance().engine_args_ = args;
    }
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_send_touch_event(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    int32_t type = 0, id = 0;
    double x = 0.0, y = 0.0;
    if (argc >= 4) {
        napi_get_value_int32(env, argv[0], &type);
        napi_get_value_int32(env, argv[1], &id);
        napi_get_value_double(env, argv[2], &x);
        napi_get_value_double(env, argv[3], &y);
    }
    TouchPhase phase = TouchPhase::Cancel;
    if (type == 0) phase = TouchPhase::Down;
    else if (type == 1) phase = TouchPhase::Up;
    else if (type == 2) phase = TouchPhase::Move;
    instance().input_.touch(phase, id, float(x), float(y), rough_tick_count_ms());
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_send_mouse_event(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    int32_t type = 2, button = 1;
    double x = 0.0, y = 0.0;
    if (argc >= 4) {
        napi_get_value_int32(env, argv[0], &type);
        napi_get_value_double(env, argv[1], &x);
        napi_get_value_double(env, argv[2], &y);
        napi_get_value_int32(env, argv[3], &button);
    }
    if (type == 2) instance().input_.mouse_move(float(x), float(y));
    else instance().input_.mouse_button(button, type == 0, float(x), float(y));
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_send_key(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    int32_t vk = 0;
    bool down = false;
    if (argc >= 2) {
        napi_get_value_int32(env, argv[0], &vk);
        napi_get_value_bool(env, argv[1], &down);
    }
    instance().input_.key(vk, down);
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_send_text(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc >= 1) instance().input_.text(get_string(env, argv[0]));
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_pause(napi_env env, napi_callback_info info) {
    (void)info;
    instance().paused_.store(true);
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_resume(napi_env env, napi_callback_info info) {
    (void)info;
    instance().paused_.store(false);
    instance().resume_.store(true);
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_shutdown(napi_env env, napi_callback_info info) {
    (void)info;
    OhosEngineHost& host = instance();
    host.stop_.store(true);
    host.paused_.store(false);
    if (host.thread_.joinable()) host.thread_.join();
    {
        std::lock_guard<std::mutex> lock(host.mu_);
        if (host.owned_native_window_) {
            OH_NativeWindow_DestroyNativeWindow(
                static_cast<OHNativeWindow*>(host.owned_native_window_));
            host.owned_native_window_ = nullptr;
        }
        host.surface_.store(nullptr);
    }
    host.running_.store(false);
    host.input_.reset();
    host.release_ui_callbacks();
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_is_running(napi_env env, napi_callback_info info) {
    (void)info;
    return bool_value(env, instance().running_.load());
}

napi_value OhosEngineHost::napi_register_callbacks(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    OhosEngineHost& host = instance();
    host.release_ui_callbacks();

    napi_value rn;
    napi_create_string_utf8(env, "T", NAPI_AUTO_LENGTH, &rn);
    if (argc >= 1) {
        napi_create_threadsafe_function(
            env, argv[0], nullptr, rn, 0, 1, nullptr, nullptr, nullptr,
            [](napi_env e, napi_value cb, void*, void* d) {
                napi_value a;
                napi_create_string_utf8(e, static_cast<const char*>(d), NAPI_AUTO_LENGTH, &a);
                napi_call_function(e, nullptr, cb, 1, &a, nullptr);
                free(d);
            },
            &host.title_cb_);
    }
    napi_create_string_utf8(env, "F", NAPI_AUTO_LENGTH, &rn);
    if (argc >= 2) {
        napi_create_threadsafe_function(
            env, argv[1], nullptr, rn, 0, 1, nullptr, nullptr, nullptr,
            [](napi_env e, napi_value cb, void*, void* d) {
                napi_value a;
                napi_get_boolean(e, *static_cast<bool*>(d), &a);
                napi_call_function(e, nullptr, cb, 1, &a, nullptr);
                delete static_cast<bool*>(d);
            },
            &host.fullscreen_cb_);
    }
    napi_create_string_utf8(env, "I", NAPI_AUTO_LENGTH, &rn);
    if (argc >= 3) {
        napi_create_threadsafe_function(
            env, argv[2], nullptr, rn, 0, 1, nullptr, nullptr, nullptr,
            [](napi_env e, napi_value cb, void*, void* d) {
                int* p = static_cast<int*>(d);
                napi_value args[5];
                napi_get_boolean(e, p[0] != 0, &args[0]);
                for (int i = 1; i < 5; i++) napi_create_int32(e, p[i], &args[i]);
                napi_call_function(e, nullptr, cb, 5, args, nullptr);
                delete[] p;
            },
            &host.ime_cb_);
    }
    return undefined_value(env);
}

napi_value OhosEngineHost::napi_set_resource_manager(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return bool_value(env, false);
    NativeResourceManager* mgr = OH_ResourceManager_InitNativeResourceManager(env, argv[0]);
    instance().resource_manager_.store(mgr);
    return bool_value(env, mgr != nullptr);
}

napi_value ohos_engine_register_exports(napi_env env, napi_value exports,
                                        const EngineAdapter* adapter) {
    using H = OhosEngineHost;
    napi_property_descriptor desc[] = {
        {"initEngine", nullptr, H::napi_init_engine, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSurface", nullptr, H::napi_set_surface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"updateWindowSize", nullptr, H::napi_update_window_size, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSaveDir", nullptr, H::napi_set_save_dir, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setEngineArgs", nullptr, H::napi_set_engine_args, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendTouchEvent", nullptr, H::napi_send_touch_event, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendMouseEvent", nullptr, H::napi_send_mouse_event, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendKey", nullptr, H::napi_send_key, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendText", nullptr, H::napi_send_text, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"pause", nullptr, H::napi_pause, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"resume", nullptr, H::napi_resume, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"shutdown", nullptr, H::napi_shutdown, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"isRunning", nullptr, H::napi_is_running, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"registerCallbacks", nullptr, H::napi_register_callbacks, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setResourceManager", nullptr, H::napi_set_resource_manager, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    desc[0].data = const_cast<EngineAdapter*>(adapter);
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    return exports;
}

} // namespace nimbus::platform
