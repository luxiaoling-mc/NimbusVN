// Emscripten memory information stubs (see platform/HardwareInfo.h).
#include "platform/HardwareInfo.h"

namespace nimbus::platform {

MemoryInfo memory_info() {
    MemoryInfo m;
    m.mem_total_kb = 256u * 1024u;
    m.mem_free_kb = 128u * 1024u;
    m.virtual_total_kb = 512u * 1024u;
    return m;
}

int system_free_memory_mb() { return 128; }

int self_used_memory_mb() { return 0; }

} // namespace nimbus::platform
