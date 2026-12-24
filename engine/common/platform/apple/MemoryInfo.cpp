// Apple (macOS/iOS) memory information (see platform/HardwareInfo.h).
#include "platform/HardwareInfo.h"

#include <TargetConditionals.h>
#include <mach/mach.h>
#include <sys/sysctl.h>

namespace nimbus::platform {

MemoryInfo memory_info() {
    MemoryInfo m;
    uint64_t total = 0;
    size_t len = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &len, nullptr, 0) == 0)
        m.mem_total_kb = total / 1024;

    vm_size_t page = 0;
    if (host_page_size(mach_host_self(), &page) == KERN_SUCCESS) {
        vm_statistics64_data_t vs;
        mach_msg_type_number_t cnt = HOST_VM_INFO64_COUNT;
        if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                              reinterpret_cast<host_info64_t>(&vs), &cnt) == KERN_SUCCESS) {
            const uint64_t free_bytes =
                static_cast<uint64_t>(vs.free_count + vs.inactive_count) * page;
            m.mem_free_kb = free_bytes / 1024;
        }
    }
    return m;
}

int system_free_memory_mb() {
    const MemoryInfo m = memory_info();
#if TARGET_OS_IPHONE
    return static_cast<int>(m.mem_free_kb / 1024 / 2);
#else
    return static_cast<int>(m.mem_free_kb / 1024);
#endif
}

int self_used_memory_mb() {
    task_vm_info_data_t info;
    mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO,
                  reinterpret_cast<task_info_t>(&info), &cnt) == KERN_SUCCESS)
        return static_cast<int>(info.phys_footprint / (1024 * 1024));
    return 0;
}

} // namespace nimbus::platform
