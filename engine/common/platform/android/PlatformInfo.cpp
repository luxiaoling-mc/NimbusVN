// Android OS identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#include <sched.h>
#include <sys/system_properties.h>

#include <cstdlib>
#include <string>

namespace nimbus::platform {

std::string package_version() {
    return "android";
}

std::string os_name() {
    char sdk_ver[PROP_VALUE_MAX] = {0};
    char release[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.build.version.sdk", sdk_ver);
    __system_property_get("ro.build.version.release", release);

    std::string version = release;
    const int sdk = std::atoi(sdk_ver);
    switch (sdk) {
        case 34:
            version += " (14)";
            break;
        case 33:
            version += " (13)";
            break;
        case 32:
            version += " (12L)";
            break;
        case 31:
            version += " (12)";
            break;
        case 30:
            version += " (11)";
            break;
        case 29:
            version += " (10)";
            break;
        case 28:
            version += " (9 Pie)";
            break;
        case 27:
            version += " (8.1 Oreo)";
            break;
        case 26:
            version += " (8.0 Oreo)";
            break;
        case 25:
            version += " (7.1 Nougat)";
            break;
        case 24:
            version += " (7.0 Nougat)";
            break;
        case 23:
            version += " (6.0 Marshmallow)";
            break;
        case 22:
            version += " (5.1 Lollipop)";
            break;
        case 21:
            version += " (5.0 Lollipop)";
            break;
    }
    return "Android " + version;
}

void relinquish_cpu() {
    sched_yield();
}

} // namespace nimbus::platform
