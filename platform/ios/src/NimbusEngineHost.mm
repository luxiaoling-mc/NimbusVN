// Single iOS engine entry: builds a table of engine hosts and dispatches by id
// through nimbus::platform::PlatformHost. Each engine exposes one neutral
// EngineAdapter; the platform backend owns window, events, touch, loop and exit.
#import <Foundation/Foundation.h>

#include "NimbusEngineHost.h"
#include "platform/PlatformHost.h"

#include <string>
#include <vector>

namespace {

#if defined(NIMBUS_HAS_KRKR)
extern "C" const nimbus::platform::EngineAdapter* nimbus_krkr_adapter();
int RunKrkr(const nimbus::platform::EngineLaunch& launch) {
    using namespace nimbus::platform;
    return run_engine(nimbus_krkr_adapter(), launch);
}
#endif

#if defined(NIMBUS_HAS_ARTEMIS)
extern "C" const nimbus::platform::EngineAdapter* nimbus_artemis_adapter();
int RunArtemis(const nimbus::platform::EngineLaunch& launch) {
    using namespace nimbus::platform;
    return run_engine(nimbus_artemis_adapter(), launch);
}
#endif

#if defined(NIMBUS_HAS_ONSCRIPTER)
extern "C" const nimbus::platform::EngineAdapter* nimbus_onscripter_adapter();
bool file_exists(const std::string& path) {
    return !path.empty() &&
           [[NSFileManager defaultManager] fileExistsAtPath:@(path.c_str())];
}

std::string bundle_fallback_font() {
    NSString* p = [[NSBundle mainBundle] pathForResource:@"DroidSansFallback" ofType:@"ttf"
                                           inDirectory:@"Res"];
    if (!p) p = [[NSBundle mainBundle] pathForResource:@"DroidSansFallback" ofType:@"ttf"];
    return p ? std::string([p UTF8String]) : std::string();
}

int RunOnscripter(const nimbus::platform::EngineLaunch& launch) {
    using namespace nimbus::platform;
    std::vector<std::string> extra;
    if (!launch.args.has_option("--font")) {
        const std::string& dir = launch.path;
        const bool has_game_font =
            file_exists(dir + "/default.ttf") || file_exists(dir + "/default.ttc") ||
            file_exists(dir + "/default.otf") || file_exists(dir + "/default.otc");
        if (!has_game_font) {
            const std::string font = bundle_fallback_font();
            if (!font.empty()) {
                extra.emplace_back("--font");
                extra.push_back(font);
            }
        }
    }
    return run_engine(nimbus_onscripter_adapter(), launch, extra);
}
#endif

const nimbus::platform::EngineHostEntry kEngineEntries[] = {
#if defined(NIMBUS_HAS_KRKR)
    {"krkr", &RunKrkr, &nimbus::platform::host_request_stop},
#endif
#if defined(NIMBUS_HAS_ARTEMIS)
    {"artemis", &RunArtemis, &nimbus::platform::host_request_stop},
#endif
#if defined(NIMBUS_HAS_ONSCRIPTER)
    {"onscripter", &RunOnscripter, &nimbus::platform::host_request_stop},
#endif
};

const nimbus::platform::EngineHostEntry* g_current = nullptr;

} // namespace

extern "C" int nimbus_ios_run_engine(const char* engine, const char* path, const char* save_dir,
                                     const char* args) {
    using namespace nimbus::platform;
    const size_t count = sizeof(kEngineEntries) / sizeof(kEngineEntries[0]);
    const EngineHostEntry* entry = find_engine_host(kEngineEntries, count, engine);
    if (!entry || !entry->run) return 1;
    EngineLaunch launch;
    launch.path = path ? path : "";
    launch.save_dir = save_dir ? save_dir : "";
    launch.args = parse_engine_args(args ? args : "");
    g_current = entry;
    const int rc = entry->run(launch);
    g_current = nullptr;
    return rc;
}

extern "C" void nimbus_ios_stop_engine(void) {
    if (g_current && g_current->request_stop) g_current->request_stop();
}
