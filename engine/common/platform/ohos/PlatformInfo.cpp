// OHOS OS identity / host utilities (see platform/PlatformInfo.h).
#include "platform/PlatformInfo.h"

#include <sched.h>
#include <time.h>

#include <fstream>
#include <string>

namespace nimbus::platform {

std::string package_version() {
    return "ohos";
}

std::string platform_name() {
    return "OpenHarmony";
}

std::string os_name() {
    std::string fullname;
    std::ifstream file("/etc/ohos-release");
    if (file.is_open()) {
        std::string line;
        while (std::getline(file, line)) {
            if (line.find("OpenHarmony") != std::string::npos ||
                line.find("HarmonyOS") != std::string::npos) {
                fullname = line;
                break;
            }
        }
    }
    if (!fullname.empty())
        return fullname;

    std::ifstream prop("/proc/version");
    if (prop.is_open()) {
        std::string line;
        std::getline(prop, line);
        if (!line.empty())
            return "OpenHarmony (" + line.substr(0, 50) + ")";
    }
    return "OpenHarmony";
}

std::string current_language() {
    return "";
}

void open_patch_lib_url() {
}

uint64_t rough_tick_count_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000 +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

void relinquish_cpu() {
    sched_yield();
}

std::string default_project_platform() { return "android"; }

std::string default_renderer_name() { return "gles"; }

bool serial_workers() { return false; }

void install_crash_handler() {}

} // namespace nimbus::platform
