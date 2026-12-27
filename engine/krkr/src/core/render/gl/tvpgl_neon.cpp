// ARM NEON 混色/采样内核后端（AArch64 / ARMv7-A with NEON）
//
// 构建系统在支持 NEON 的 ARM 目标上编译本文件（aarch64 默认启用；
// armeabi-v7a 追加 -mfpu=neon）；运行时由 TVPGL_ApplySimdDispatch() 启用。

#include "tvpgl_simd.h"

#if defined(TVPGL_ARCH_ARM_NEON)

#include <arm_neon.h>

#include <cstring>

#include "tjsTypes.h"
#include "gl/tvpgl.h"
#include "gl/tvpgl_simd_kernels.h"

namespace
{
struct Neon
{
    using V = uint32x4_t;
    static constexpr int kLanes = 4;

    static TVPGL_SIMD_INLINE V set1(uint32_t v) { return vdupq_n_u32(v); }
    static TVPGL_SIMD_INLINE V load(const uint32_t* p) { return vld1q_u32(p); }
    static TVPGL_SIMD_INLINE void store(uint32_t* p, V v) { vst1q_u32(p, v); }
    static TVPGL_SIMD_INLINE V add(V a, V b) { return vaddq_u32(a, b); }
    static TVPGL_SIMD_INLINE V sub(V a, V b) { return vsubq_u32(a, b); }
    static TVPGL_SIMD_INLINE V mul(V a, V b) { return vmulq_u32(a, b); }
    static TVPGL_SIMD_INLINE V and_(V a, V b) { return vandq_u32(a, b); }
    static TVPGL_SIMD_INLINE V or_(V a, V b) { return vorrq_u32(a, b); }
    static TVPGL_SIMD_INLINE V xor_(V a, V b) { return veorq_u32(a, b); }
    template <int N>
    static TVPGL_SIMD_INLINE V srli(V a)
    {
        return vshrq_n_u32(a, N);
    }
    template <int N>
    static TVPGL_SIMD_INLINE V srai(V a)
    {
        return vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(a), N));
    }
    template <int N>
    static TVPGL_SIMD_INLINE V slli(V a)
    {
        return vshlq_n_u32(a, N);
    }
    static TVPGL_SIMD_INLINE V iota()
    {
        alignas(16) static const uint32_t k[4] = {0, 1, 2, 3};
        return vld1q_u32(k);
    }
    static TVPGL_SIMD_INLINE V gatherBytes(const uint8_t* base, V byteOffsets)
    {
        alignas(16) uint32_t off[4];
        vst1q_u32(off, byteOffsets);
        alignas(16) uint32_t out[4];
        for (int i = 0; i < 4; ++i)
        {
            uint32_t v;
            std::memcpy(&v, base + (int32_t)off[i], sizeof v);
            out[i] = v;
        }
        return vld1q_u32(out);
    }
    static TVPGL_SIMD_INLINE V lookup16(const uint16_t* table, V idx)
    {
        alignas(16) uint32_t ix[4];
        vst1q_u32(ix, idx);
        alignas(16) uint32_t out[4];
        for (int i = 0; i < 4; ++i)
            out[i] = table[ix[i]];
        return vld1q_u32(out);
    }
};
} // namespace

using namespace tvpgl_simd;
using I = Neon;

extern "C"
{
    const tvpgl_simd::Binding TVPGL_NEONBindings[] = {TVPGL_SIMD_FOR_EACH_BINDING(I)};
    const size_t TVPGL_NEONBindingCount =
        sizeof(TVPGL_NEONBindings) / sizeof(TVPGL_NEONBindings[0]);
}

#endif // TVPGL_ARCH_ARM_NEON
