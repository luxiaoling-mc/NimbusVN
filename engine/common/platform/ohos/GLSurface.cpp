// OHOS EGL GLES 3.0 surface (OHNativeWindow -> EGLSurface).
#include "platform/GLSurface.h"

#include <EGL/egl.h>

#include <dlfcn.h>

#include <cstdio>
#include <cstring>

namespace nimbus::platform {

namespace {

std::string egl_error_text(const char* what, EGLint code) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s (EGL error 0x%x)", what, (unsigned)code);
    return buf;
}

class OhosGLSurface final : public GLSurface {
public:
    OhosGLSurface(EGLDisplay display, EGLSurface surface, EGLContext context, int width,
                  int height)
        : display_(display), surface_(surface), context_(context), width_(width), height_(height) {}

    ~OhosGLSurface() override {
        if (display_ != EGL_NO_DISPLAY) {
            eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
            if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
            eglTerminate(display_);
        }
    }

    void make_current() override {
        if (display_ != EGL_NO_DISPLAY && surface_ != EGL_NO_SURFACE && context_ != EGL_NO_CONTEXT)
            eglMakeCurrent(display_, surface_, surface_, context_);
    }

    void resize(int width, int height) override {
        if (width > 0) width_ = width;
        if (height > 0) height_ = height;
    }

    bool get_size(int* width, int* height) override {
        if (width) *width = width_;
        if (height) *height = height_;
        return width_ > 0 && height_ > 0;
    }

    void get_window_size(int* width, int* height) override { get_size(width, height); }

    void present() override {
        if (display_ != EGL_NO_DISPLAY && surface_ != EGL_NO_SURFACE)
            eglSwapBuffers(display_, surface_);
    }

    bool set_vsync(bool on) override {
        if (display_ == EGL_NO_DISPLAY) return false;
        return eglSwapInterval(display_, on ? 1 : 0) == EGL_TRUE;
    }

    void* get_proc(const char* name) override {
        using Proc = void (*)();
        Proc fn = reinterpret_cast<Proc>(eglGetProcAddress(name));
        void* out = nullptr;
        if (fn) {
            static_assert(sizeof(fn) == sizeof(out), "function pointer size");
            std::memcpy(&out, &fn, sizeof(out));
        }
        if (!out) out = dlsym(RTLD_DEFAULT, name);
        return out;
    }

private:
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
    int width_ = 0;
    int height_ = 0;
};

} // namespace

std::unique_ptr<GLSurface> GLSurface::create(void* native_handle, int width, int height,
                                             std::string* error) {
    if (!native_handle) {
        if (error) *error = "gles: native window is null";
        return nullptr;
    }
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY) {
        if (error) *error = "gles: eglGetDisplay failed";
        return nullptr;
    }
    EGLint major = 0, minor = 0;
    if (eglInitialize(display, &major, &minor) != EGL_TRUE) {
        if (error) *error = egl_error_text("gles: eglInitialize failed", eglGetError());
        return nullptr;
    }
    const EGLint attrs[] = {EGL_SURFACE_TYPE,
                            EGL_WINDOW_BIT,
                            EGL_RENDERABLE_TYPE,
                            EGL_OPENGL_ES3_BIT,
                            EGL_RED_SIZE,
                            8,
                            EGL_GREEN_SIZE,
                            8,
                            EGL_BLUE_SIZE,
                            8,
                            EGL_ALPHA_SIZE,
                            8,
                            EGL_NONE};
    EGLConfig config = nullptr;
    EGLint num_configs = 0;
    if (eglChooseConfig(display, attrs, &config, 1, &num_configs) != EGL_TRUE ||
        num_configs <= 0) {
        if (error) *error = egl_error_text("gles: eglChooseConfig failed", eglGetError());
        eglTerminate(display);
        return nullptr;
    }
    EGLSurface surface = eglCreateWindowSurface(
        display, config, reinterpret_cast<EGLNativeWindowType>(native_handle), nullptr);
    if (surface == EGL_NO_SURFACE) {
        if (error) *error = egl_error_text("gles: eglCreateWindowSurface failed", eglGetError());
        eglTerminate(display);
        return nullptr;
    }
    const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx_attrs);
    if (context == EGL_NO_CONTEXT) {
        if (error) *error = egl_error_text("gles: eglCreateContext failed", eglGetError());
        eglDestroySurface(display, surface);
        eglTerminate(display);
        return nullptr;
    }
    if (eglMakeCurrent(display, surface, surface, context) != EGL_TRUE) {
        if (error) *error = egl_error_text("gles: eglMakeCurrent failed", eglGetError());
        eglDestroyContext(display, context);
        eglDestroySurface(display, surface);
        eglTerminate(display);
        return nullptr;
    }
    eglSwapInterval(display, 1);
    return std::make_unique<OhosGLSurface>(display, surface, context, width, height);
}

} // namespace nimbus::platform
