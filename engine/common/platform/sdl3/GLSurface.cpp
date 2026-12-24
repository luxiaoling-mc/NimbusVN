// SDL3 GLES 3.0 surface (desktop / Android / WASM gles backend).
#include "platform/GLSurface.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_video.h>

namespace nimbus::platform {

namespace {

class SdlGLSurface final : public GLSurface {
public:
    SdlGLSurface(SDL_Window* window, SDL_GLContext context)
        : window_(window), context_(context) {}

    ~SdlGLSurface() override {
        if (context_) {
            SDL_GL_DestroyContext(context_);
            context_ = nullptr;
        }
    }

    void make_current() override {
        if (window_ && context_) SDL_GL_MakeCurrent(window_, context_);
    }

    void resize(int, int) override {}

    bool get_size(int* width, int* height) override {
        if (!window_) return false;
        return SDL_GetWindowSizeInPixels(window_, width, height);
    }

    void get_window_size(int* width, int* height) override {
        if (!window_) {
            if (width) *width = 0;
            if (height) *height = 0;
            return;
        }
        SDL_GetWindowSize(window_, width, height);
    }

    void present() override {
        if (window_) SDL_GL_SwapWindow(window_);
    }

    bool set_vsync(bool on) override { return SDL_GL_SetSwapInterval(on ? 1 : 0) == 0; }

    void* get_proc(const char* name) override { return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name)); }

private:
    SDL_Window* window_ = nullptr;
    SDL_GLContext context_ = nullptr;
};

} // namespace

std::unique_ptr<GLSurface> GLSurface::create(void* native_handle, int, int, std::string* error) {
    SDL_Window* window = static_cast<SDL_Window*>(native_handle);
    if (!window) {
        if (error) *error = "gles: null window";
        return nullptr;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GLContext context = SDL_GL_CreateContext(window);
    if (!context) {
        if (error) *error = std::string("gles: GLES context creation failed: ") + SDL_GetError();
        return nullptr;
    }
    if (!SDL_GL_MakeCurrent(window, context)) {
        if (error) *error = std::string("gles: SDL_GL_MakeCurrent failed: ") + SDL_GetError();
        SDL_GL_DestroyContext(context);
        return nullptr;
    }
    return std::make_unique<SdlGLSurface>(window, context);
}

} // namespace nimbus::platform
