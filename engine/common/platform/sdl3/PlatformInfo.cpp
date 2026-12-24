// SDL3 platform identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#include <SDL3/SDL_locale.h>
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_platform.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>

#include <cstdio>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace nimbus::platform {

std::string platform_name() {
    const char* platform = SDL_GetPlatform();
    return platform ? platform : "";
}

std::string current_language() {
    SDL_Locale** locales = nullptr;
    int count = 0;
    locales = SDL_GetPreferredLocales(&count);
    std::string ret;
    if (locales && count > 0 && locales[0]->language) {
        ret = locales[0]->language;
        ret += "_";
        ret += locales[0]->country ? locales[0]->country : "ANY";
    }
    SDL_free(locales);
    return ret;
}

void open_patch_lib_url() {
    SDL_OpenURL("https://github.com/");
}

uint64_t rough_tick_count_ms() {
    return SDL_GetTicks();
}

std::string default_project_platform() {
#if defined(__EMSCRIPTEN__)
    return "wasm";
#elif defined(__ANDROID__) || defined(__IPHONEOS__)
    return "android";
#else
    return "windows";
#endif
}

std::string default_renderer_name() { return "2d"; }

bool serial_workers() {
#if defined(__EMSCRIPTEN__)
    return true;
#else
    return false;
#endif
}

void install_crash_handler() {
#if defined(_WIN32)
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* info) -> LONG {
        const unsigned long code = info && info->ExceptionRecord
                                       ? info->ExceptionRecord->ExceptionCode : 0;
        void* address = info && info->ExceptionRecord
                            ? info->ExceptionRecord->ExceptionAddress : nullptr;
        const uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
        std::fprintf(stderr,
                     "nimbus: FATAL exception 0x%08lx at %p (module+0x%llx)\n",
                     code, address, (unsigned long long)((uintptr_t)address - base));
        void* frames[32];
        const USHORT count = CaptureStackBackTrace(0, 32, frames, nullptr);
        for (USHORT i = 0; i < count; ++i) {
            std::fprintf(stderr, "nimbus: bt[%u] module+0x%llx\n", (unsigned)i,
                         (unsigned long long)((uintptr_t)frames[i] - base));
        }
        std::fflush(stderr);
        return EXCEPTION_EXECUTE_HANDLER;
    });
#endif
}

} // namespace nimbus::platform
