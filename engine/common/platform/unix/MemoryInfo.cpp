// POSIX/Linux/Android/OHOS memory information (see platform/HardwareInfo.h).
#include "platform/HardwareInfo.h"

#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>

namespace nimbus::platform {

MemoryInfo memory_info() {
    MemoryInfo m;
    FILE* f = std::fopen("/proc/meminfo", "r");
    if (!f) return m;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        unsigned long long kb = 0;
        if (std::sscanf(line, "MemTotal: %llu kB", &kb) == 1)
            m.mem_total_kb = kb;
        else if (std::sscanf(line, "MemFree: %llu kB", &kb) == 1)
            m.mem_free_kb = kb;
        else if (std::sscanf(line, "SwapTotal: %llu kB", &kb) == 1)
            m.swap_total_kb = kb;
        else if (std::sscanf(line, "SwapFree: %llu kB", &kb) == 1)
            m.swap_free_kb = kb;
        else if (std::sscanf(line, "VmallocTotal: %llu kB", &kb) == 1)
            m.virtual_total_kb = kb;
        else if (std::sscanf(line, "VmallocUsed: %llu kB", &kb) == 1)
            m.virtual_used_kb = kb;
    }
    std::fclose(f);
    return m;
}

int system_free_memory_mb() {
    return static_cast<int>(memory_info().mem_free_kb / 1024);
}

int self_used_memory_mb() {
    std::ifstream statm("/proc/self/statm");
    long long size = 0, resident = 0;
    if (!(statm >> size >> resident)) return 0;
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) return 0;
    return static_cast<int>((resident * page) / (1024 * 1024));
}

} // namespace nimbus::platform
