#pragma once
// Shared OpenGL ES 3.0 drawable surface used by the native mobile hosts
// (OHOS EGL / iOS EAGL) and by the SDL3 GLES backend on desktop/Android/WASM.
//
// The handle passed to create() is platform specific:
//   OHOS: OHNativeWindow*
//   iOS : CAEAGLLayer*
//   SDL : SDL_Window*
#include <memory>
#include <string>

namespace nimbus::platform {

class GLSurface {
public:
    virtual ~GLSurface() = default;

    static std::unique_ptr<GLSurface> create(void* native_handle, int width, int height,
                                             std::string* error);

    virtual void make_current() = 0;
    // Desired drawable size in pixels (no-op on SDL, where the window owns it).
    virtual void resize(int width, int height) = 0;
    // Current drawable size in pixels.
    virtual bool get_size(int* width, int* height) = 0;
    // Window-coordinate size (SDL window points); equals the pixel size on mobile.
    virtual void get_window_size(int* width, int* height) = 0;
    virtual void present() = 0;
    virtual bool set_vsync(bool on) = 0;
    virtual void* get_proc(const char* name) = 0;
};

} // namespace nimbus::platform
