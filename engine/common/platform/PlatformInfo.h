#pragma once
// Shared OS / package identity and host utility interface.
#include <cstdint>
#include <string>

namespace nimbus::platform {

/// OS version / distribution name (e.g. "Windows 11", "Ubuntu 24.04").
std::string os_name();

/// Short platform tag used in window titles and logs
/// ("win32", "linux", "android", "wasm", "ohos", "macos", "ios").
std::string package_version();

/// SDL-style platform name ("Windows", "Linux", ...); "OpenHarmony" on OHOS.
std::string platform_name();

/// Preferred UI locale as "<language>_<COUNTRY>" (empty when unknown).
std::string current_language();

/// Open the Kirikiroid2 patch library page in the system browser.
void open_patch_lib_url();

/// Monotonic millisecond tick count.
uint64_t rough_tick_count_ms();

/// Cooperatively yield the CPU timeslice.
void relinquish_cpu();

/// Local calendar time for a Unix timestamp (platform-safe localtime wrapper).
struct LocalTime {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};
LocalTime local_time(int64_t unix_secs);
/// Local timestamp formatted as "YYYY-MM-DD HH:MM:SS".
std::string local_timestamp();

/// Default project platform tag passed to engines that support one
/// ("windows" / "android" / "wasm").
std::string default_project_platform();
/// Default 2D renderer name for engines with selectable backends
/// ("2d" on SDL hosts, "gles" on OHOS).
std::string default_renderer_name();
/// True on platforms with a small worker-thread pool / tight memory budget
/// where engines should serialize decode workers (browser WASM).
bool serial_workers();

/// Install a platform-native crash handler on the calling thread/process.
void install_crash_handler();

} // namespace nimbus::platform
