// SDL3 CPU detection + processor count (see platform/HardwareInfo.h).
#include "platform/HardwareInfo.h"

#include <SDL3/SDL_cpuinfo.h>

#include <cstdio>
#include <cstring>
#include <string>

#if defined(_MSC_VER) || defined(_MSC_EXTENSIONS)
#include <intrin.h>
#endif
#if defined(__GNUC__) || defined(__clang__)
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace nimbus::platform {

namespace {

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define NIMBUS_CPU_ARCH_X86
#endif

#ifdef NIMBUS_CPU_ARCH_X86
void get_cpuid(unsigned int leaf, unsigned int subleaf, unsigned int regs[4]) {
#if defined(_MSC_VER) || defined(_MSC_EXTENSIONS)
    __cpuidex(reinterpret_cast<int*>(regs), static_cast<int>(leaf), static_cast<int>(subleaf));
#elif defined(__GNUC__) || defined(__clang__)
    unsigned int eax, ebx, ecx, edx;
    __cpuid_count(leaf, subleaf, eax, ebx, ecx, edx);
    regs[0] = eax;
    regs[1] = ebx;
    regs[2] = ecx;
    regs[3] = edx;
#else
    (void)leaf;
    (void)subleaf;
    regs[0] = regs[1] = regs[2] = regs[3] = 0;
#endif
}
#endif

void detect_vendor_and_brand(uint32_t& type, char vendor[16], char name[64]) {
#ifdef NIMBUS_CPU_ARCH_X86
    unsigned int regs[4] = {};
    get_cpuid(0, 0, regs);
    std::memcpy(vendor + 0, &regs[1], 4);
    std::memcpy(vendor + 4, &regs[3], 4);
    std::memcpy(vendor + 8, &regs[2], 4);
    vendor[12] = '\0';

    for (unsigned int leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
        get_cpuid(leaf, 0, regs);
        std::memcpy(name + (leaf - 0x80000002u) * 16, regs, 16);
    }
    name[63] = '\0';
    for (int i = 63; i >= 0; --i) {
        if (name[i] == ' ')
            name[i] = '\0';
        else if (name[i])
            break;
    }

    if (std::strcmp(vendor, "GenuineIntel") == 0)
        type |= CPU_IS_INTEL;
    else if (std::strcmp(vendor, "AuthenticAMD") == 0)
        type |= CPU_IS_AMD;
    else
        type |= CPU_IS_UNKNOWN;

    get_cpuid(1, 0, regs);
    unsigned int family = (regs[0] >> 8) & 0x0f;
    if (family == 0x0f) family = ((regs[0] >> 20) & 0xff) + 0x0f;
    type |= (family << 8);
#if defined(_M_X64) || defined(__x86_64__)
    type |= CPU_FAMILY_X64;
#else
    type |= CPU_FAMILY_X86;
#endif
#else
    type |= CPU_FAMILY_ARM;
#if defined(__aarch64__) || defined(_M_ARM64)
    std::strcpy(vendor, "ARM64");
#else
    std::strcpy(vendor, "ARM");
#endif
    std::strcpy(name, vendor);
#if defined(_WIN32)
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ,
                      &hKey) == ERROR_SUCCESS) {
        WCHAR wbuf[64] = {};
        DWORD rtype = 0, size = sizeof(wbuf);
        if (RegQueryValueExW(hKey, L"ProcessorNameString", nullptr, &rtype,
                             reinterpret_cast<LPBYTE>(wbuf), &size) == ERROR_SUCCESS &&
            rtype == REG_SZ) {
            const int len = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, nullptr, 0, nullptr,
                                                nullptr);
            if (len > 0 && len <= 64) {
                WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, name, 64, nullptr, nullptr);
                name[63] = '\0';
            }
        }
        RegCloseKey(hKey);
    }
#elif !defined(__EMSCRIPTEN__)
    FILE* fp = std::fopen("/proc/cpuinfo", "r");
    if (fp) {
        char line[256];
        const char* keys[] = {"Hardware", "model name", "Processor"};
        while (std::fgets(line, sizeof(line), fp)) {
            for (int k = 0; k < 3; ++k) {
                const size_t klen = std::strlen(keys[k]);
                if (std::strncmp(line, keys[k], klen) == 0 && line[klen] == ':') {
                    const char* val = line + klen + 1;
                    while (*val == ' ' || *val == '\t') ++val;
                    char* end = name + std::strlen(name);
                    if (end < name + 60) *end++ = ' ';
                    std::strncpy(end, val, static_cast<size_t>(name + 63 - end));
                    name[63] = '\0';
                    size_t nlen = std::strlen(name);
                    while (nlen > 0 &&
                           (name[nlen - 1] == '\n' || name[nlen - 1] == '\r'))
                        name[--nlen] = '\0';
                    break;
                }
            }
        }
        std::fclose(fp);
    }
#endif
#endif
}

CpuInfo build_cpu_info() {
    CpuInfo info;
    char vendor[16] = {};
    char name[64] = {};
    uint32_t type = 0;
    detect_vendor_and_brand(type, vendor, name);
    info.vendor = vendor;
    info.name = name;

    uint32_t features = 0;
    if (SDL_HasMMX()) features |= CPU_HAS_MMX;
    if (SDL_HasSSE()) features |= CPU_HAS_SSE;
    if (SDL_HasSSE2()) features |= CPU_HAS_SSE2;
    if (SDL_HasSSE3()) features |= CPU_HAS_SSE3;
    if (SDL_HasSSE41()) features |= CPU_HAS_SSE41;
    if (SDL_HasSSE42()) features |= CPU_HAS_SSE42;
    if (SDL_HasAVX()) features |= CPU_HAS_AVX;
    if (SDL_HasAVX2()) features |= CPU_HAS_AVX2;
    if (SDL_HasNEON()) features |= CPU_HAS_NEON;
    features |= CPU_HAS_FPU;
    features |= CPU_HAS_CMOV;
    features |= CPU_HAS_TSC;

    info.features = features;
    info.type = (type & ~CPU_FEATURE_MASK) | (features & CPU_FEATURE_MASK);
    info.logical_cores = SDL_GetNumLogicalCPUCores();
    if (info.logical_cores < 1) info.logical_cores = 1;
    const int ram_mb = SDL_GetSystemRAM();
    info.total_ram_mb = ram_mb > 0 ? static_cast<uint64_t>(ram_mb) : 0;
    return info;
}

} // namespace

CpuInfo cpu_info() {
    static const CpuInfo info = build_cpu_info();
    return info;
}

int processor_count() {
    static const int count = [] {
        int n = SDL_GetNumLogicalCPUCores();
        return n > 0 ? n : 1;
    }();
    return count;
}

} // namespace nimbus::platform
