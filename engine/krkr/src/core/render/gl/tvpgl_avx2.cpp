// AVX2 混色/采样内核后端（x86/x64）
//
// 由构建系统为本文件单独加 -mavx2（MSVC: /arch:AVX2）；运行时由
// TVPGL_ApplySimdDispatch() 在确认 CPU 支持 AVX2（CPUID + XGETBV）后
// 把绑定表写入 tvpgl 的全局函数指针槽。

#include "tvpgl_simd.h"

#if defined(TVPGL_ARCH_X86)

#if defined(__AVX2__) || defined(_M_AVX2)

#include <immintrin.h>

#include <cstring>

#include "tjsTypes.h"
#include "gl/tvpgl.h"
#include "gl/tvpgl_simd_kernels.h"

namespace
{
struct Avx2
{
    using V = __m256i;
    static constexpr int kLanes = 8;

    static TVPGL_SIMD_INLINE V set1(uint32_t v) { return _mm256_set1_epi32((int)v); }
    static TVPGL_SIMD_INLINE V load(const uint32_t* p)
    {
        return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    }
    static TVPGL_SIMD_INLINE void store(uint32_t* p, V v)
    {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(p), v);
    }
    static TVPGL_SIMD_INLINE V add(V a, V b) { return _mm256_add_epi32(a, b); }
    static TVPGL_SIMD_INLINE V sub(V a, V b) { return _mm256_sub_epi32(a, b); }
    static TVPGL_SIMD_INLINE V mul(V a, V b) { return _mm256_mullo_epi32(a, b); }
    static TVPGL_SIMD_INLINE V and_(V a, V b) { return _mm256_and_si256(a, b); }
    static TVPGL_SIMD_INLINE V or_(V a, V b) { return _mm256_or_si256(a, b); }
    static TVPGL_SIMD_INLINE V xor_(V a, V b) { return _mm256_xor_si256(a, b); }
    template <int N>
    static TVPGL_SIMD_INLINE V srli(V a)
    {
        return _mm256_srli_epi32(a, N);
    }
    template <int N>
    static TVPGL_SIMD_INLINE V srai(V a)
    {
        return _mm256_srai_epi32(a, N);
    }
    template <int N>
    static TVPGL_SIMD_INLINE V slli(V a)
    {
        return _mm256_slli_epi32(a, N);
    }
    static TVPGL_SIMD_INLINE V iota() { return _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7); }
    static TVPGL_SIMD_INLINE int32_t Load32(const uint8_t* p)
    {
        int32_t v;
        std::memcpy(&v, p, sizeof v);
        return v;
    }
    // 实测 Zen4 上 8 路标量取数 + setr 比 vpgatherdd 更快（每 8 像素一次，
    // 源像素/查表均收益 10%~15%）。
    static TVPGL_SIMD_INLINE V gatherBytes(const uint8_t* base, V byteOffsets)
    {
        alignas(32) int32_t off[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(off), byteOffsets);
        return _mm256_setr_epi32(Load32(base + off[0]), Load32(base + off[1]),
                                 Load32(base + off[2]), Load32(base + off[3]),
                                 Load32(base + off[4]), Load32(base + off[5]),
                                 Load32(base + off[6]), Load32(base + off[7]));
    }
    static TVPGL_SIMD_INLINE V lookup16(const uint16_t* table, V idx)
    {
        alignas(32) uint32_t ix[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(ix), idx);
        return _mm256_setr_epi32(table[ix[0]], table[ix[1]], table[ix[2]], table[ix[3]],
                                 table[ix[4]], table[ix[5]], table[ix[6]], table[ix[7]]);
    }
};
} // namespace

using namespace tvpgl_simd;
using I = Avx2;

extern "C"
{
    const tvpgl_simd::Binding TVPGL_AVX2Bindings[] = {TVPGL_SIMD_FOR_EACH_BINDING(I)};
    const size_t TVPGL_AVX2BindingCount =
        sizeof(TVPGL_AVX2Bindings) / sizeof(TVPGL_AVX2Bindings[0]);
}

#else // !__AVX2__（x86 但本文件未以 AVX2 编译）

extern "C"
{
    const tvpgl_simd::Binding TVPGL_AVX2Bindings[1] = {{nullptr, nullptr}};
    const size_t TVPGL_AVX2BindingCount = 0;
}

#endif // __AVX2__

#endif // TVPGL_ARCH_X86
