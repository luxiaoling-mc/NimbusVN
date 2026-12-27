#include "tvpgl_simd.h"
#include "SWBlendCommon.h"

#include <cstdlib>
#include <cstring>

#if defined(TVPGL_ARCH_X86)
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace
{
const char* g_activeBackendName = "scalar";

#if defined(TVPGL_ARCH_X86)
bool DetectAVX2()
{
#if defined(_MSC_VER) && !defined(__clang__)
    int info[4];
    __cpuid(info, 1);
    if ((info[2] & (1 << 27)) == 0 || (info[2] & (1 << 28)) == 0)
        return false;
    const unsigned long long xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6) != 0x6)
        return false;
    __cpuidex(info, 7, 0);
    return (info[1] & (1 << 5)) != 0;
#else
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx))
        return false;
    // OSXSAVE(bit27) 与 AVX(bit28)
    if ((ecx & (1u << 27)) == 0 || (ecx & (1u << 28)) == 0)
        return false;
    unsigned int xcr0Lo = 0, xcr0Hi = 0;
    __asm__ volatile("xgetbv" : "=a"(xcr0Lo), "=d"(xcr0Hi) : "c"(0));
    if ((xcr0Lo & 0x6u) != 0x6u) // OS 已启用 XMM/YMM 状态
        return false;
    if (__get_cpuid_max(0, nullptr) < 7)
        return false;
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    return (ebx & (1u << 5)) != 0; // AVX2
#endif
}
#endif

#if defined(TVPGL_ARCH_ARM_NEON)
bool DetectNEON()
{
    return true; // aarch64 强制包含 NEON；armv7 需构建时启用 -mfpu=neon
}
#endif

bool EnvDisablesSimd(const char* env)
{
    return env && (std::strcmp(env, "c") == 0 || std::strcmp(env, "scalar") == 0 ||
                   std::strcmp(env, "off") == 0 || std::strcmp(env, "0") == 0);
}
} // namespace

extern "C" void TVPGL_ApplySimdDispatch()
{
    g_activeBackendName = "scalar";

    // tvpsw 的 16.16 内核先复位到标量实现（支持重复初始化 / 切回标量后端）。
    tvpsw::StretchAlphaOnAlpha_d = tvpsw::StretchAlphaOnAlpha_d_c;
    tvpsw::AffineAlphaOnAlpha_d = tvpsw::AffineAlphaOnAlpha_d_c;
    tvpsw::EnsureBlendTable();

    const char* env = std::getenv("NIMBUS_TVPGL_BACKEND");
    if (EnvDisablesSimd(env))
        return;
    const bool autoOrUnset = !env || env[0] == '\0' || std::strcmp(env, "auto") == 0;
    const bool wantAvx2 = autoOrUnset || std::strcmp(env, "avx2") == 0;
    const bool wantNeon = autoOrUnset || std::strcmp(env, "neon") == 0;
    (void)wantAvx2;
    (void)wantNeon;

#if defined(TVPGL_ARCH_X86)
    if (wantAvx2 && DetectAVX2() && TVPGL_AVX2BindingCount > 0)
    {
        for (size_t i = 0; i < TVPGL_AVX2BindingCount; ++i)
            tvpgl_simd::ApplyBinding(TVPGL_AVX2Bindings[i]);
        g_activeBackendName = "avx2";
        return;
    }
#endif
#if defined(TVPGL_ARCH_ARM_NEON)
    if (wantNeon && DetectNEON() && TVPGL_NEONBindingCount > 0)
    {
        for (size_t i = 0; i < TVPGL_NEONBindingCount; ++i)
            tvpgl_simd::ApplyBinding(TVPGL_NEONBindings[i]);
        g_activeBackendName = "neon";
        return;
    }
#endif
}

extern "C" const char* TVPGL_GetSimdBackendName()
{
    return g_activeBackendName;
}
