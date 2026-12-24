#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "platform/ohos/EngineNapi.h"

#if !defined(NIMBUS_OHOS_MODULE)
#error "NIMBUS_OHOS_MODULE must name the NAPI module (e.g. krkr)"
#endif
#if !defined(NIMBUS_ADAPTER_FN)
#error "NIMBUS_ADAPTER_FN must name the engine adapter accessor"
#endif

#define NIMBUS_OHOS_STRINGIFY_IMPL(x) #x
#define NIMBUS_OHOS_STRINGIFY(x) NIMBUS_OHOS_STRINGIFY_IMPL(x)

// Same adapter accessor used by the SDL3 entry (TVPApplication.cpp / runtime.cpp / ons_main.cpp).
extern "C" const nimbus::platform::EngineAdapter* NIMBUS_ADAPTER_FN();

namespace {

napi_value nimbus_ohos_module_init(napi_env env, napi_value exports)
{
    return nimbus::platform::ohos_engine_register_exports(env, exports,
                                                          NIMBUS_ADAPTER_FN());
}

napi_module g_nimbus_ohos_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = nimbus_ohos_module_init,
    .nm_modname = NIMBUS_OHOS_STRINGIFY(NIMBUS_OHOS_MODULE),
    .nm_priv = nullptr,
    .reserved = {0},
};

} // namespace

extern "C" __attribute__((constructor)) void nimbus_ohos_module_register(void)
{
    napi_module_register(&g_nimbus_ohos_module);
}
