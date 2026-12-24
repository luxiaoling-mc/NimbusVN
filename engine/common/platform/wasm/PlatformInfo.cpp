// Emscripten OS identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#if defined(__EMSCRIPTEN_PTHREADS__)
#include <sched.h>
#else
#include <emscripten.h>
#endif

namespace nimbus::platform {

std::string package_version() {
    return "wasm";
}

std::string os_name() {
    return "WASM/Emscripten";
}

void relinquish_cpu() {
#if defined(__EMSCRIPTEN_PTHREADS__)
    sched_yield();
#else
    emscripten_sleep(0);
#endif
}

} // namespace nimbus::platform
