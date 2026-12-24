#pragma once
// Shared hardware information interface (CPU / memory / processor count).
#include <cstdint>
#include <string>

namespace nimbus::platform {

// CPU feature / family flags (kept bit-compatible with the legacy
// TVP_CPU_* mask used by krkr plugins).
constexpr uint32_t CPU_HAS_FPU = 0x00010000;
constexpr uint32_t CPU_HAS_MMX = 0x00020000;
constexpr uint32_t CPU_HAS_3DN = 0x00040000;
constexpr uint32_t CPU_HAS_SSE = 0x00080000;
constexpr uint32_t CPU_HAS_CMOV = 0x00100000;
constexpr uint32_t CPU_HAS_E3DN = 0x00200000;
constexpr uint32_t CPU_HAS_EMMX = 0x00400000;
constexpr uint32_t CPU_HAS_SSE2 = 0x00800000;
constexpr uint32_t CPU_HAS_TSC = 0x01000000;
constexpr uint32_t CPU_HAS_NEON = 0x02000000;
constexpr uint32_t CPU_HAS_SSE3 = 0x04000000;
constexpr uint32_t CPU_HAS_SSE41 = 0x10000000;
constexpr uint32_t CPU_HAS_SSE42 = 0x20000000;
constexpr uint32_t CPU_HAS_AVX = 0x40000000;
constexpr uint32_t CPU_HAS_AVX2 = 0x80000000;

constexpr uint32_t CPU_FEATURE_MASK = 0xffff0000;

constexpr uint32_t CPU_IS_INTEL = 0x00000010;
constexpr uint32_t CPU_IS_AMD = 0x00000020;
constexpr uint32_t CPU_IS_IDT = 0x00000030;
constexpr uint32_t CPU_IS_CYRIX = 0x00000040;
constexpr uint32_t CPU_IS_NEXGEN = 0x00000050;
constexpr uint32_t CPU_IS_RISE = 0x00000060;
constexpr uint32_t CPU_IS_UMC = 0x00000070;
constexpr uint32_t CPU_IS_TRANSMETA = 0x00000080;
constexpr uint32_t CPU_IS_UNKNOWN = 0x00000000;

constexpr uint32_t CPU_VENDOR_MASK = 0x00000ff0;

constexpr uint32_t CPU_FAMILY_X86 = 0x00000001;
constexpr uint32_t CPU_FAMILY_X64 = 0x00000002;
constexpr uint32_t CPU_FAMILY_ARM = 0x00000003;
constexpr uint32_t CPU_FAMILY_MIPS = 0x00000003;
constexpr uint32_t CPU_FAMILY_MASK = 0x0000000f;

struct MemoryInfo {
    uint64_t mem_total_kb = 0;
    uint64_t mem_free_kb = 0;
    uint64_t swap_total_kb = 0;
    uint64_t swap_free_kb = 0;
    uint64_t virtual_total_kb = 0;
    uint64_t virtual_used_kb = 0;
};

struct CpuInfo {
    /// Vendor/family bits + feature bits (see CPU_* constants above).
    uint32_t type = 0;
    uint32_t features = 0;
    std::string vendor;
    std::string name;
    int logical_cores = 0;
    uint64_t total_ram_mb = 0;
};

/// Cached CPU detection result for this process.
CpuInfo cpu_info();
/// Logical processor/core count (cached).
int processor_count();

/// Physical/virtual memory snapshot (all sizes in kB).
MemoryInfo memory_info();
/// Free physical memory in MB.
int system_free_memory_mb();
/// Memory used by this process in MB.
int self_used_memory_mb();

} // namespace nimbus::platform
