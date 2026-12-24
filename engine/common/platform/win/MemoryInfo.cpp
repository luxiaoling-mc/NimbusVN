// Windows memory information (see platform/HardwareInfo.h).
#include "platform/HardwareInfo.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>

namespace nimbus::platform {

MemoryInfo memory_info() {
    MemoryInfo m;
    MEMORYSTATUSEX st;
    st.dwLength = sizeof(st);
    if (!GlobalMemoryStatusEx(&st)) return m;
    m.mem_total_kb = st.ullTotalPhys / 1024;
    m.mem_free_kb = st.ullAvailPhys / 1024;
    m.swap_total_kb = st.ullTotalPageFile / 1024;
    m.swap_free_kb = st.ullAvailPageFile / 1024;
    m.virtual_total_kb = st.ullTotalVirtual / 1024;
    m.virtual_used_kb = (st.ullTotalVirtual - st.ullAvailVirtual) / 1024;
    return m;
}

int system_free_memory_mb() {
    MEMORYSTATUSEX st;
    st.dwLength = sizeof(st);
    if (!GlobalMemoryStatusEx(&st)) return 0;
    return static_cast<int>(st.ullAvailPhys / (1024 * 1024));
}

int self_used_memory_mb() {
    PROCESS_MEMORY_COUNTERS info;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &info, sizeof(info))) return 0;
    return static_cast<int>(info.WorkingSetSize / (1024 * 1024));
}

} // namespace nimbus::platform
