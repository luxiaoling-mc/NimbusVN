#pragma once

//---------------------------------------------------------------------------
// TVPGL 共享 SIMD 混色内核模板（AVX2 / NEON 共用）
//
// 后端（tvpgl_avx2.cpp / tvpgl_neon.cpp）只需提供 Impl 的 32 位 lane 向量
// 原语（加减乘、位运算、移位、gather、查表、iota）。所有混合公式与 16.16
// 采样行驱动都在这里以 32 位 lane + 标量尾部实现，与标量 C 实现逐位一致，
// 同时保证 x86 与 ARM 走完全相同的数学路径。
//
// Impl 约定（V 为 32 位 lane 向量，每 lane 一个 ARGB 像素）：
//   using V; static constexpr int kLanes;
//   set1, load, store, add, sub, mul, and_, or_, xor_,
//   template<int N> srli/srai/slli,
//   iota(), gatherBytes(const uint8_t* base, V byteOffsets),
//   lookup16(const uint16_t* table, V index)
//---------------------------------------------------------------------------

#include <cstdint>

#include "tjsTypes.h"
#include "gl/tvpgl.h"
#include "SWBlendCommon.h"

#if defined(__GNUC__) || defined(__clang__)
#define TVPGL_SIMD_INLINE inline __attribute__((always_inline))
#else
#define TVPGL_SIMD_INLINE inline
#endif

namespace tvpgl_simd
{
//===========================================================================
// 标量参考公式（同时用于非向量长度尾部；与标量 C 实现逐位一致）
//===========================================================================
namespace sc
{
inline uint32_t satAdd(uint32_t a, uint32_t b)
{
    uint32_t tmp = ((a & b) + (((a ^ b) >> 1) & 0x7f7f7f7fu)) & 0x80808080u;
    tmp = (tmp << 1) - (tmp >> 7);
    return (a + b - tmp) | tmp;
}

inline uint32_t lerpRGB(uint32_t d, uint32_t s, uint32_t w)
{
    return tvpsw::LerpPixelRGB(d, s, w);
}

inline uint32_t scaleRGB(uint32_t x, uint32_t w)
{
    return ((((x & 0xff00ffu) * w) >> 8) & 0xff00ffu) +
           ((((x & 0xff00u) * w) >> 8) & 0xff00u);
}

inline uint32_t scaleAll(uint32_t x, uint32_t w)
{
    return ((((x & 0xff00ffu) * w) >> 8) & 0xff00ffu) +
           ((((x >> 8) & 0xff00ffu) * w) & 0xff00ff00u);
}

inline uint32_t mulColor(uint32_t color, uint32_t fac)
{
    return (((((color & 0x00ff00u) * fac) & 0x00ff0000u) +
             (((color & 0xff00ffu) * fac) & 0xff00ff00u)) >>
            8);
}

inline uint32_t alphaToPremul(uint32_t s)
{
    return mulColor(s, s >> 24) + (s & 0xff000000u);
}

// premulalpha_blend_n_a_func
inline uint32_t premulNA(uint32_t d, uint32_t s)
{
    const uint32_t sopa = (~s) >> 24;
    return satAdd(scaleRGB(d, sopa), s);
}

// premulalpha_blend_a_a_func
inline uint32_t premulAA(uint32_t d, uint32_t s)
{
    uint32_t da = d >> 24;
    const uint32_t sa0 = s >> 24;
    da = da + sa0 - ((da * sa0) >> 8);
    da -= da >> 8;
    const uint32_t sa = sa0 ^ 0xffu;
    s &= 0x00ffffffu;
    return (da << 24) + satAdd(scaleRGB(d, sa), s);
}

inline uint32_t tableAlpha(uint32_t d, uint32_t s, uint32_t addr)
{
    const uint32_t v = tvpsw::BlendTable[addr];
    return lerpRGB(d, s, v & 0xffu) | ((v & 0xff00u) << 16);
}

// sub_blend_functor
inline uint32_t subRaw(uint32_t d, uint32_t s)
{
    uint32_t tmp = ((s & d) + (((s ^ d) >> 1) & 0x7f7f7f7fu)) & 0x80808080u;
    tmp = (tmp << 1) - (tmp >> 7);
    return (s + d - tmp) & tmp;
}

// mul_blend_functor
inline uint32_t mulRaw(uint32_t d, uint32_t s)
{
    uint32_t tmp = (d & 0xffu) * (s & 0xffu) & 0xff00u;
    tmp |= ((d & 0xff00u) >> 8) * (s & 0xff00u) & 0xff0000u;
    tmp |= ((d & 0xff0000u) >> 16) * (s & 0xff0000u) & 0xff000000u;
    return (tmp >> 8) | (d & 0xff000000u);
}
} // namespace sc

//===========================================================================
// 像素向量原语（模板化在 Impl 上，逐条对应 sc:: 的公式）
//===========================================================================
template <class I>
struct Px
{
    using V = typename I::V;
    static TVPGL_SIMD_INLINE V chR(V p) { return I::and_(p, I::set1(0xffu)); }
    static TVPGL_SIMD_INLINE V chG(V p)
    {
        return I::and_(I::template srli<8>(p), I::set1(0xffu));
    }
    static TVPGL_SIMD_INLINE V chB(V p)
    {
        return I::and_(I::template srli<16>(p), I::set1(0xffu));
    }
    static TVPGL_SIMD_INLINE V chA(V p) { return I::template srli<24>(p); }
    static TVPGL_SIMD_INLINE V alphaMask(V p) { return I::and_(p, I::set1(0xff000000u)); }
    static TVPGL_SIMD_INLINE V allFF() { return I::set1(0xffffffffu); }
    static TVPGL_SIMD_INLINE V not_(V p) { return I::xor_(p, allFF()); }
    static TVPGL_SIMD_INLINE V packRGB(V r, V g, V b)
    {
        return I::or_(I::or_(r, I::template slli<8>(g)), I::template slli<16>(b));
    }
    static TVPGL_SIMD_INLINE V lerp(V d, V s, V w)
    {
        return I::add(d, I::template srai<8>(I::mul(I::sub(s, d), w)));
    }
    static TVPGL_SIMD_INLINE V lerpRGB(V d, V s, V w)
    {
        return packRGB(lerp(chR(d), chR(s), w), lerp(chG(d), chG(s), w),
                       lerp(chB(d), chB(s), w));
    }
    static TVPGL_SIMD_INLINE V satAdd(V a, V b)
    {
        V tmp = I::and_(I::add(I::and_(a, b),
                               I::and_(I::template srli<1>(I::xor_(a, b)),
                                       I::set1(0x7f7f7f7fu))),
                        I::set1(0x80808080u));
        tmp = I::sub(I::template slli<1>(tmp), I::template srli<7>(tmp));
        return I::or_(I::sub(I::add(a, b), tmp), tmp);
    }
    static TVPGL_SIMD_INLINE V scaleRGB(V x, V w)
    {
        V rb = I::and_(I::template srli<8>(I::mul(I::and_(x, I::set1(0xff00ffu)), w)),
                       I::set1(0xff00ffu));
        V gg = I::and_(I::template srli<8>(I::mul(I::and_(x, I::set1(0xff00u)), w)),
                       I::set1(0xff00u));
        return I::add(rb, gg);
    }
    static TVPGL_SIMD_INLINE V scaleAll(V x, V w)
    {
        V t1 = I::and_(I::template srli<8>(I::mul(I::and_(x, I::set1(0xff00ffu)), w)),
                       I::set1(0xff00ffu));
        V t2 = I::and_(I::mul(I::and_(I::template srli<8>(x), I::set1(0xff00ffu)), w),
                       I::set1(0xff00ff00u));
        return I::add(t1, t2);
    }
    static TVPGL_SIMD_INLINE V mulColor(V color, V fac)
    {
        V m1 = I::and_(I::mul(I::and_(color, I::set1(0x00ff00u)), fac), I::set1(0x00ff0000u));
        V m2 = I::and_(I::mul(I::and_(color, I::set1(0xff00ffu)), fac), I::set1(0xff00ff00u));
        return I::template srli<8>(I::add(m1, m2));
    }
    static TVPGL_SIMD_INLINE V alphaToPremul(V s)
    {
        return I::or_(mulColor(s, chA(s)), alphaMask(s));
    }
    static TVPGL_SIMD_INLINE V premulNA(V d, V s)
    {
        V sopa = I::sub(I::set1(255u), chA(s));
        return satAdd(scaleRGB(d, sopa), s);
    }
    static TVPGL_SIMD_INLINE V premulAA(V d, V s)
    {
        V d_a = chA(d), s_a = chA(s);
        V da = I::sub(I::add(d_a, s_a), I::template srli<8>(I::mul(d_a, s_a)));
        da = I::sub(da, I::template srli<8>(da));
        V saInv = I::xor_(s_a, I::set1(0xffu));
        V body = satAdd(scaleRGB(d, saInv), I::and_(s, I::set1(0x00ffffffu)));
        return I::or_(I::template slli<24>(da), body);
    }
    static TVPGL_SIMD_INLINE V tableAlpha(V d, V s, V addr)
    {
        V v = I::lookup16(tvpsw::BlendTable, addr);
        V sopa = I::and_(v, I::set1(0xffu));
        return I::or_(lerpRGB(d, s, sopa),
                      I::template slli<16>(I::and_(v, I::set1(0xff00u))));
    }
    static TVPGL_SIMD_INLINE V subRaw(V d, V s)
    {
        V tmp = I::and_(I::add(I::and_(s, d),
                               I::and_(I::template srli<1>(I::xor_(s, d)),
                                       I::set1(0x7f7f7f7fu))),
                        I::set1(0x80808080u));
        tmp = I::sub(I::template slli<1>(tmp), I::template srli<7>(tmp));
        return I::and_(I::sub(I::add(s, d), tmp), tmp);
    }
    static TVPGL_SIMD_INLINE V mulRaw(V d, V s)
    {
        V t1 = I::and_(I::mul(I::and_(d, I::set1(0xffu)), I::and_(s, I::set1(0xffu))),
                       I::set1(0xff00u));
        V t2 = I::and_(I::mul(I::template srli<8>(I::and_(d, I::set1(0xff00u))),
                              I::and_(s, I::set1(0xff00u))),
                       I::set1(0xff0000u));
        V t3 = I::and_(I::mul(I::template srli<16>(I::and_(d, I::set1(0xff0000u))),
                              I::and_(s, I::set1(0xff0000u))),
                       I::set1(0xff000000u));
        V tmp = I::or_(I::or_(t1, t2), t3);
        return I::or_(I::template srli<8>(tmp), alphaMask(d));
    }
};

//===========================================================================
// 像素混合 Op：vec（向量 32 位 lane）与 scalar（尾部）公式一一对应
//===========================================================================
template <bool kHda, bool kUseOpa>
struct OpAlphaBlend
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        auto sa = P::chA(s);
        if constexpr (kUseOpa)
            sa = I::template srli<8>(I::mul(sa, opaV));
        auto rgb = P::lerpRGB(d, s, sa);
        if constexpr (kHda)
            return I::or_(rgb, P::alphaMask(d));
        else
            return rgb;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        uint32_t a = s >> 24;
        if constexpr (kUseOpa)
            a = (a * (uint32_t)opa) >> 8;
        const uint32_t rgb = sc::lerpRGB(d, s, a);
        return kHda ? (rgb | (d & 0xff000000u)) : rgb;
    }
};

// kAddrMode: 0 = 源 alpha；1 = 源 alpha * opa；2 = 常量 opa
template <int kAddrMode>
struct OpTableAlphaBlend
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int opa)
    {
        using P = Px<I>;
        typename I::V addr;
        if constexpr (kAddrMode == 0)
            addr = I::or_(I::template slli<8>(P::chA(s)), P::chA(d));
        else if constexpr (kAddrMode == 1)
            addr = I::or_(I::and_(I::mul(P::chA(s), opaV), I::set1(0xff00u)), P::chA(d));
        else
            addr = I::or_(I::set1(((uint32_t)opa) << 8), P::chA(d));
        return P::tableAlpha(d, s, addr);
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        uint32_t addr;
        if constexpr (kAddrMode == 0)
            addr = ((s >> 16) & 0xff00u) + (d >> 24);
        else if constexpr (kAddrMode == 1)
            addr = (((s >> 24) * (uint32_t)opa) & 0xff00u) + (d >> 24);
        else
            addr = (((uint32_t)opa) << 8) + (d >> 24);
        return sc::tableAlpha(d, s, addr);
    }
};

template <bool kHda>
struct OpConstAlphaBlend
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        auto rgb = P::lerpRGB(d, s, opaV);
        if constexpr (kHda)
            return I::or_(rgb, P::alphaMask(d));
        else
            return rgb;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t rgb = sc::lerpRGB(d, s, (uint32_t)opa);
        return kHda ? (rgb | (d & 0xff000000u)) : rgb;
    }
};

struct OpConstAlphaBlendA
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int opa)
    {
        using P = Px<I>;
        typename I::V s2 = I::or_(I::and_(s, I::set1(0x00ffffffu)),
                                  I::set1(((uint32_t)opa) << 24));
        return P::premulAA(d, s2);
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t s2 = (s & 0x00ffffffu) | (((uint32_t)opa) << 24);
        return sc::premulAA(d, s2);
    }
};

struct OpAlphaBlendPremul
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        return Px<I>::premulAA(d, Px<I>::alphaToPremul(s));
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        return sc::premulAA(d, sc::alphaToPremul(s));
    }
};

struct OpAlphaBlendPremulO
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        typename I::V s2 = I::or_(
            I::and_(s, I::set1(0x00ffffffu)),
            I::template slli<24>(I::template srli<8>(I::mul(P::chA(s), opaV))));
        return P::premulAA(d, P::alphaToPremul(s2));
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t s2 = (s & 0x00ffffffu) | ((((s >> 24) * (uint32_t)opa) >> 8) << 24);
        return sc::premulAA(d, sc::alphaToPremul(s2));
    }
};

template <bool kHda>
struct OpAdditiveAlphaBlend
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        using P = Px<I>;
        auto r = P::premulNA(d, s);
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        const uint32_t r = sc::premulNA(d, s);
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

template <bool kHda>
struct OpAdditiveAlphaBlendO
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        auto r = P::premulNA(d, P::scaleAll(s, opaV));
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t r = sc::premulNA(d, sc::scaleAll(s, (uint32_t)opa));
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

struct OpAdditiveAlphaBlendA
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        return Px<I>::premulAA(d, s);
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        return sc::premulAA(d, s);
    }
};

struct OpAdditiveAlphaBlendAO
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        return Px<I>::premulAA(d, Px<I>::scaleAll(s, opaV));
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        return sc::premulAA(d, sc::scaleAll(s, (uint32_t)opa));
    }
};

template <bool kHda>
struct OpAddBlendBase
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        using P = Px<I>;
        auto r = P::satAdd(d, s);
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        const uint32_t r = sc::satAdd(d, s);
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

template <bool kHda>
struct OpAddBlendO
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        auto r = P::satAdd(d, P::scaleRGB(s, opaV));
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t r = sc::satAdd(d, sc::scaleRGB(s, (uint32_t)opa));
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

template <class I>
static TVPGL_SIMD_INLINE typename I::V ScaledInvSource(typename I::V s, typename I::V opaV)
{
    using P = Px<I>;
    return P::not_(P::scaleRGB(P::not_(s), opaV));
}

inline uint32_t ScScaledInvSource(uint32_t s, int opa)
{
    uint32_t x = ~s;
    x = ~sc::scaleRGB(x, (uint32_t)opa);
    return x;
}

template <bool kHda>
struct OpSubBlendBase
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        using P = Px<I>;
        auto r = P::subRaw(d, s);
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        const uint32_t r = sc::subRaw(d, s);
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

template <bool kHda>
struct OpSubBlendO
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        auto r = P::subRaw(d, ScaledInvSource<I>(s, opaV));
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t r = sc::subRaw(d, ScScaledInvSource(s, opa));
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

template <bool kHda>
struct OpMulBlendBase
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        using P = Px<I>;
        auto r = P::mulRaw(d, s);
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        const uint32_t r = sc::mulRaw(d, s);
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

template <bool kHda>
struct OpMulBlendO
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V opaV,
                                               int)
    {
        using P = Px<I>;
        auto r = P::mulRaw(d, ScaledInvSource<I>(s, opaV));
        if constexpr (kHda)
            return I::or_(I::and_(r, I::set1(0x00ffffffu)), P::alphaMask(d));
        else
            return r;
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int opa)
    {
        const uint32_t r = sc::mulRaw(d, ScScaledInvSource(s, opa));
        return kHda ? ((r & 0x00ffffffu) | (d & 0xff000000u)) : r;
    }
};

struct OpCopyColor
{
    static constexpr bool kOverlap = true;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        return I::or_(Px<I>::alphaMask(d), I::and_(s, I::set1(0x00ffffffu)));
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        return (d & 0xff000000u) | (s & 0x00ffffffu);
    }
};

struct OpCopyMask
{
    static constexpr bool kOverlap = true;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V d,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        return I::or_(Px<I>::alphaMask(s), I::and_(d, I::set1(0x00ffffffu)));
    }
    static inline uint32_t scalar(uint32_t d, uint32_t s, int)
    {
        return (s & 0xff000000u) | (d & 0x00ffffffu);
    }
};

struct OpCopyOpaque
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        return I::or_(s, I::set1(0xff000000u));
    }
    static inline uint32_t scalar(uint32_t, uint32_t s, int)
    {
        return s | 0xff000000u;
    }
};

struct OpCopy
{
    static constexpr bool kOverlap = false;
    template <class I>
    static TVPGL_SIMD_INLINE typename I::V vec(typename I::V,
                                               typename I::V s,
                                               typename I::V,
                                               int)
    {
        return s;
    }
    static inline uint32_t scalar(uint32_t, uint32_t s, int) { return s; }
};

//===========================================================================
// 行驱动（结果写入 dest；长度不足一个向量的尾部走标量公式）
//===========================================================================
template <class I, class Op>
inline void RowBlend(tjs_uint32* dest, const tjs_uint32* src, tjs_int len, int opa)
{
    using V = typename I::V;
    if constexpr (Op::kOverlap)
    {
        if (len > 0 && dest > src && dest < src + len)
        {
            // 与 overlap_copy_func_c 一致：反向逐像素
            for (tjs_int i = len - 1; i >= 0; --i)
                dest[i] = Op::scalar(dest[i], src[i], opa);
            return;
        }
    }
    const V opaV = I::set1((uint32_t)opa);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const V d = I::load(dest + i);
        const V s = I::load(src + i);
        I::store(dest + i, Op::template vec<I>(d, s, opaV, opa));
    }
    for (; i < len; ++i)
        dest[i] = Op::scalar(dest[i], src[i], opa);
}

// 16.16 水平步进采样（Stretch）：src[srcstart >> 16]，srcstart 每像素 +srcstep
template <class I, class Op>
inline void StretchBlend(tjs_uint32* dest,
                         tjs_int len,
                         const tjs_uint32* src,
                         tjs_int srcstart,
                         tjs_int srcstep,
                         int opa)
{
    using V = typename I::V;
    const V opaV = I::set1((uint32_t)opa);
    const V iota = I::iota();
    const V stepV = I::set1((uint32_t)srcstep);
    const uint8_t* const srcBytes = reinterpret_cast<const uint8_t*>(src);
    tjs_int i = 0;
    tjs_int base = srcstart;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const V pos = I::add(I::set1((uint32_t)base), I::mul(iota, stepV));
        const V col = I::template srai<16>(pos);
        const V s = I::gatherBytes(srcBytes, I::template slli<2>(col));
        const V d = I::load(dest + i);
        I::store(dest + i, Op::template vec<I>(d, s, opaV, opa));
        base += (tjs_int)(I::kLanes * srcstep);
    }
    tjs_int cur = base;
    for (; i < len; ++i)
    {
        const uint32_t s = src[cur >> 16];
        cur += srcstep;
        dest[i] = Op::scalar(dest[i], s, opa);
    }
}

// 16.16 二维步进采样（Affine/LinTrans）：每像素 (sx,sy) += (stepx,stepy)
template <class I, class Op>
inline void AffineBlend(tjs_uint32* dest,
                        tjs_int len,
                        const tjs_uint32* src,
                        tjs_int sx,
                        tjs_int sy,
                        tjs_int stepx,
                        tjs_int stepy,
                        tjs_int srcpitch,
                        int opa)
{
    using V = typename I::V;
    const V opaV = I::set1((uint32_t)opa);
    const V iota = I::iota();
    const V stepxV = I::set1((uint32_t)stepx);
    const V stepyV = I::set1((uint32_t)stepy);
    const V pitchV = I::set1((uint32_t)srcpitch);
    const uint8_t* const srcBytes = reinterpret_cast<const uint8_t*>(src);
    tjs_int i = 0;
    tjs_int curx = sx, cury = sy;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const V xs = I::template srai<16>(I::add(I::set1((uint32_t)curx), I::mul(iota, stepxV)));
        const V ys = I::template srai<16>(I::add(I::set1((uint32_t)cury), I::mul(iota, stepyV)));
        const V offs = I::add(I::mul(ys, pitchV), I::template slli<2>(xs));
        const V s = I::gatherBytes(srcBytes, offs);
        const V d = I::load(dest + i);
        I::store(dest + i, Op::template vec<I>(d, s, opaV, opa));
        curx += (tjs_int)(I::kLanes * stepx);
        cury += (tjs_int)(I::kLanes * stepy);
    }
    for (; i < len; ++i)
    {
        const uint32_t s =
            *((const uint32_t*)(srcBytes + (cury >> 16) * srcpitch) + (curx >> 16));
        curx += stepx;
        cury += stepy;
        dest[i] = Op::scalar(dest[i], s, opa);
    }
}

//===========================================================================
// 标准签名包装（供绑定表直接取函数地址）
//===========================================================================
template <class I, class Op>
inline void RowNoOpa(tjs_uint32* dest, const tjs_uint32* src, tjs_int len)
{
    RowBlend<I, Op>(dest, src, len, 0);
}

template <class I, class Op>
inline void RowWithOpa(tjs_uint32* dest, const tjs_uint32* src, tjs_int len, tjs_int opa)
{
    RowBlend<I, Op>(dest, src, len, opa);
}

template <class I, class Op>
inline void StretchNoOpa(tjs_uint32* dest,
                         tjs_int len,
                         const tjs_uint32* src,
                         tjs_int srcstart,
                         tjs_int srcstep)
{
    StretchBlend<I, Op>(dest, len, src, srcstart, srcstep, 0);
}

template <class I, class Op>
inline void StretchWithOpa(tjs_uint32* dest,
                           tjs_int len,
                           const tjs_uint32* src,
                           tjs_int srcstart,
                           tjs_int srcstep,
                           tjs_int opa)
{
    StretchBlend<I, Op>(dest, len, src, srcstart, srcstep, opa);
}

// TVPStretchConstAlphaBlend_d_c 的标量实现有 `if (opa > 128) opa++;` 修正，
// 其表地址用 (源 alpha * opa) 的高字节（与 LinTrans 版用常量 opa 不同）。
template <class I>
inline void StretchConstAlphaD(tjs_uint32* dest,
                               tjs_int len,
                               const tjs_uint32* src,
                               tjs_int srcstart,
                               tjs_int srcstep,
                               tjs_int opa)
{
    if (opa > 128)
        opa++;
    StretchBlend<I, OpTableAlphaBlend<1>>(dest, len, src, srcstart, srcstep, opa);
}

template <class I, class Op>
inline void AffineNoOpa(tjs_uint32* dest,
                        tjs_int len,
                        const tjs_uint32* src,
                        tjs_int sx,
                        tjs_int sy,
                        tjs_int stepx,
                        tjs_int stepy,
                        tjs_int srcpitch)
{
    AffineBlend<I, Op>(dest, len, src, sx, sy, stepx, stepy, srcpitch, 0);
}

template <class I, class Op>
inline void AffineWithOpa(tjs_uint32* dest,
                          tjs_int len,
                          const tjs_uint32* src,
                          tjs_int sx,
                          tjs_int sy,
                          tjs_int stepx,
                          tjs_int stepy,
                          tjs_int srcpitch,
                          tjs_int opa)
{
    AffineBlend<I, Op>(dest, len, src, sx, sy, stepx, stepy, srcpitch, opa);
}

//===========================================================================
// 纯色填充 / 常量色混合（TVPFill* / TVPConstColorAlphaBlend*）
//===========================================================================
template <class I>
inline void FillArgB(tjs_uint32* dest, tjs_int len, tjs_uint32 value)
{
    const typename I::V v = I::set1(value);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
        I::store(dest + i, v);
    for (; i < len; ++i)
        dest[i] = value;
}

template <class I>
inline void FillColor(tjs_uint32* dest, tjs_int len, tjs_uint32 color)
{
    const uint32_t c = color & 0x00ffffffu;
    const typename I::V cv = I::set1(c);
    const typename I::V dmask = I::set1(0xff000000u);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const typename I::V d = I::load(dest + i);
        I::store(dest + i, I::or_(I::and_(d, dmask), cv));
    }
    for (; i < len; ++i)
        dest[i] = (dest[i] & 0xff000000u) | c;
}

template <class I>
inline void FillMask(tjs_uint32* dest, tjs_int len, tjs_uint32 mask)
{
    const uint32_t a = (uint32_t)(mask << 24);
    const typename I::V av = I::set1(a);
    const typename I::V cmask = I::set1(0x00ffffffu);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const typename I::V d = I::load(dest + i);
        I::store(dest + i, I::or_(I::and_(d, cmask), av));
    }
    for (; i < len; ++i)
        dest[i] = (dest[i] & 0x00ffffffu) | a;
}

// TVPConstColorAlphaBlend：dstRGB = lerp(dstRGB, colorRGB, opa)，保留 dst alpha
template <class I>
inline void ConstColorAlphaBlend(tjs_uint32* dest,
                                 tjs_int len,
                                 tjs_uint32 color,
                                 tjs_int opa)
{
    using V = typename I::V;
    const uint32_t iopa = (uint32_t)(255 - opa);
    const uint32_t cRB = (color & 0xff00ffu) * (uint32_t)opa;
    const uint32_t cG = (color & 0xff00u) * (uint32_t)opa;
    const V iopaV = I::set1(iopa), cRBV = I::set1(cRB), cGV = I::set1(cG);
    const V mRB = I::set1(0xff00ffu), mG = I::set1(0xff00u), mA = I::set1(0xff000000u);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const V d = I::load(dest + i);
        const V rb = I::and_(I::template srli<8>(I::add(I::mul(I::and_(d, mRB), iopaV), cRBV)), mRB);
        const V g = I::and_(I::template srli<8>(I::add(I::mul(I::and_(d, mG), iopaV), cGV)), mG);
        I::store(dest + i, I::add(I::and_(d, mA), I::add(rb, g)));
    }
    for (; i < len; ++i)
    {
        const uint32_t d = dest[i];
        dest[i] = (d & 0xff000000u) +
                  (((((d & 0xff00ffu) * iopa + cRB) >> 8) & 0xff00ffu) +
                   ((((d & 0xff00u) * iopa + cG) >> 8) & 0xff00u));
    }
}

// TVPConstColorAlphaBlend_d：dst alpha 参与查表决定混合率与结果 alpha
template <class I>
inline void ConstColorAlphaBlendD(tjs_uint32* dest,
                                  tjs_int len,
                                  tjs_uint32 color,
                                  tjs_int opa)
{
    using V = typename I::V;
    using P = Px<I>;
    const uint32_t iopa = (uint32_t)(255 - opa);
    const V opaOffV = I::set1(((uint32_t)opa) << 8);
    const V iopaV = I::set1(iopa);
    const V colorV = I::set1(color);
    const V mFF = I::set1(0xffu), mRGB = I::set1(0x00ffffffu), m255 = I::set1(255u);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const V d = I::load(dest + i);
        const V dopa = P::chA(d);
        const V v = I::lookup16(tvpsw::BlendTable, I::add(opaOffV, dopa));
        const V alpha = I::and_(v, mFF);
        const V rgb = P::lerpRGB(d, colorV, alpha);
        const V neg = I::template srli<8>(I::mul(I::sub(m255, dopa), iopaV));
        const V outA = I::sub(m255, neg);
        I::store(dest + i, I::or_(I::and_(rgb, mRGB), I::template slli<24>(outA)));
    }
    for (; i < len; ++i)
    {
        const uint32_t d = dest[i];
        const uint32_t dopa = d >> 24;
        const uint32_t v = tvpsw::BlendTable[(((uint32_t)opa) << 8) + dopa];
        const uint32_t alpha = v & 0xffu;
        const uint32_t rgb = sc::lerpRGB(d, color, alpha);
        const uint32_t outA = 255u - (((255u - dopa) * iopa) >> 8);
        dest[i] = (rgb & 0x00ffffffu) | (outA << 24);
    }
}

// TVPConstColorAlphaBlend_a：预乘 alpha 常量色混合
template <class I>
inline void ConstColorAlphaBlendA(tjs_uint32* dest,
                                  tjs_int len,
                                  tjs_uint32 color,
                                  tjs_int opa)
{
    using V = typename I::V;
    using P = Px<I>;
    const uint32_t sopa = (uint32_t)opa;
    const uint32_t sopaInv = sopa ^ 0xffu;
    const uint32_t colorPremul = sc::mulColor(color, sopa);
    const V sopaV = I::set1(sopa), sopaInvV = I::set1(sopaInv),
            colorPremulV = I::set1(colorPremul);
    tjs_int i = 0;
    for (; len - i >= I::kLanes; i += I::kLanes)
    {
        const V d = I::load(dest + i);
        const V dopa = P::chA(d);
        V da = I::sub(I::add(dopa, sopaV), I::template srli<8>(I::mul(dopa, sopaV)));
        da = I::sub(da, I::template srli<8>(da));
        const V body = P::satAdd(P::scaleRGB(d, sopaInvV), colorPremulV);
        I::store(dest + i, I::or_(I::template slli<24>(da), body));
    }
    for (; i < len; ++i)
    {
        const uint32_t d = dest[i];
        uint32_t da = (d >> 24);
        da = da + sopa - ((da * sopa) >> 8);
        da -= da >> 8;
        dest[i] = (da << 24) + sc::satAdd(sc::scaleRGB(d, sopaInv), colorPremul);
    }
}
} // namespace tvpgl_simd

//---------------------------------------------------------------------------
// 所有 ISA 后端共享的绑定清单：AVX2 / NEON 用同一份列表实例化各自的包装
// 模板（展开前需 using namespace tvpgl_simd; 并定义 I 为本后端的 Impl）。
//---------------------------------------------------------------------------
#define TVPGL_SIMD_FOR_EACH_BINDING(I) \
    /* ---- tvpsw 16.16 alpha-on-alpha 行内核（RenderManager 主路径）---- */ \
    TVPGL_BIND(tvpsw::StretchAlphaOnAlpha_d, StretchNoOpa<I, OpTableAlphaBlend<0>>), \
    TVPGL_BIND(tvpsw::AffineAlphaOnAlpha_d, AffineNoOpa<I, OpTableAlphaBlend<0>>), \
    /* ---- 行混合（当前混合状态函数指针）---- */ \
    TVPGL_BIND(TVPAlphaBlend, RowNoOpa<I, OpAlphaBlend<false, false>>), \
    TVPGL_BIND(TVPAlphaBlend_HDA, RowNoOpa<I, OpAlphaBlend<true, false>>), \
    TVPGL_BIND(TVPAlphaBlend_o, RowWithOpa<I, OpAlphaBlend<false, true>>), \
    TVPGL_BIND(TVPAlphaBlend_HDA_o, RowWithOpa<I, OpAlphaBlend<true, true>>), \
    TVPGL_BIND(TVPAlphaBlend_d, RowNoOpa<I, OpTableAlphaBlend<0>>), \
    TVPGL_BIND(TVPAlphaBlend_do, RowWithOpa<I, OpTableAlphaBlend<1>>), \
    TVPGL_BIND(TVPAlphaBlend_a, RowNoOpa<I, OpAlphaBlendPremul>), \
    TVPGL_BIND(TVPAlphaBlend_ao, RowWithOpa<I, OpAlphaBlendPremulO>), \
    TVPGL_BIND(TVPAdditiveAlphaBlend, RowNoOpa<I, OpAdditiveAlphaBlend<false>>), \
    TVPGL_BIND(TVPAdditiveAlphaBlend_HDA, RowNoOpa<I, OpAdditiveAlphaBlend<true>>), \
    TVPGL_BIND(TVPAdditiveAlphaBlend_o, RowWithOpa<I, OpAdditiveAlphaBlendO<false>>), \
    TVPGL_BIND(TVPAdditiveAlphaBlend_HDA_o, RowWithOpa<I, OpAdditiveAlphaBlendO<true>>), \
    TVPGL_BIND(TVPAdditiveAlphaBlend_a, RowNoOpa<I, OpAdditiveAlphaBlendA>), \
    TVPGL_BIND(TVPAdditiveAlphaBlend_ao, RowWithOpa<I, OpAdditiveAlphaBlendAO>), \
    TVPGL_BIND(TVPConstAlphaBlend, RowWithOpa<I, OpConstAlphaBlend<false>>), \
    TVPGL_BIND(TVPConstAlphaBlend_HDA, RowWithOpa<I, OpConstAlphaBlend<true>>), \
    TVPGL_BIND(TVPConstAlphaBlend_d, RowWithOpa<I, OpTableAlphaBlend<2>>), \
    TVPGL_BIND(TVPConstAlphaBlend_a, RowWithOpa<I, OpConstAlphaBlendA>), \
    TVPGL_BIND(TVPAddBlend, RowNoOpa<I, OpAddBlendBase<false>>), \
    TVPGL_BIND(TVPAddBlend_HDA, RowNoOpa<I, OpAddBlendBase<true>>), \
    TVPGL_BIND(TVPAddBlend_o, RowWithOpa<I, OpAddBlendO<false>>), \
    TVPGL_BIND(TVPAddBlend_HDA_o, RowWithOpa<I, OpAddBlendO<true>>), \
    TVPGL_BIND(TVPSubBlend, RowNoOpa<I, OpSubBlendBase<false>>), \
    TVPGL_BIND(TVPSubBlend_HDA, RowNoOpa<I, OpSubBlendBase<true>>), \
    TVPGL_BIND(TVPSubBlend_o, RowWithOpa<I, OpSubBlendO<false>>), \
    TVPGL_BIND(TVPSubBlend_HDA_o, RowWithOpa<I, OpSubBlendO<true>>), \
    TVPGL_BIND(TVPMulBlend, RowNoOpa<I, OpMulBlendBase<false>>), \
    TVPGL_BIND(TVPMulBlend_HDA, RowNoOpa<I, OpMulBlendBase<true>>), \
    TVPGL_BIND(TVPMulBlend_o, RowWithOpa<I, OpMulBlendO<false>>), \
    TVPGL_BIND(TVPMulBlend_HDA_o, RowWithOpa<I, OpMulBlendO<true>>), \
    TVPGL_BIND(TVPCopyColor, RowNoOpa<I, OpCopyColor>), \
    TVPGL_BIND(TVPCopyMask, RowNoOpa<I, OpCopyMask>), \
    TVPGL_BIND(TVPCopyOpaqueImage, RowNoOpa<I, OpCopyOpaque>), \
    TVPGL_BIND(TVPFillARGB, FillArgB<I>), \
    TVPGL_BIND(TVPFillARGB_NC, FillArgB<I>), \
    TVPGL_BIND(TVPFillColor, FillColor<I>), \
    TVPGL_BIND(TVPFillMask, FillMask<I>), \
    TVPGL_BIND(TVPConstColorAlphaBlend, ConstColorAlphaBlend<I>), \
    TVPGL_BIND(TVPConstColorAlphaBlend_d, ConstColorAlphaBlendD<I>), \
    TVPGL_BIND(TVPConstColorAlphaBlend_a, ConstColorAlphaBlendA<I>), \
    /* ---- 16.16 采样（Stretch：水平步进）---- */ \
    TVPGL_BIND(TVPStretchCopy, StretchNoOpa<I, OpCopy>), \
    TVPGL_BIND(TVPStretchCopyOpaqueImage, StretchNoOpa<I, OpCopyOpaque>), \
    TVPGL_BIND(TVPStretchAlphaBlend, StretchNoOpa<I, OpAlphaBlend<false, false>>), \
    TVPGL_BIND(TVPStretchAlphaBlend_HDA, StretchNoOpa<I, OpAlphaBlend<true, false>>), \
    TVPGL_BIND(TVPStretchAlphaBlend_o, StretchWithOpa<I, OpAlphaBlend<false, true>>), \
    TVPGL_BIND(TVPStretchAlphaBlend_HDA_o, StretchWithOpa<I, OpAlphaBlend<true, true>>), \
    TVPGL_BIND(TVPStretchAlphaBlend_d, StretchNoOpa<I, OpTableAlphaBlend<0>>), \
    TVPGL_BIND(TVPStretchAlphaBlend_do, StretchWithOpa<I, OpTableAlphaBlend<1>>), \
    TVPGL_BIND(TVPStretchAlphaBlend_a, StretchNoOpa<I, OpAlphaBlendPremul>), \
    TVPGL_BIND(TVPStretchAlphaBlend_ao, StretchWithOpa<I, OpAlphaBlendPremulO>), \
    TVPGL_BIND(TVPStretchAdditiveAlphaBlend, StretchNoOpa<I, OpAdditiveAlphaBlend<false>>), \
    TVPGL_BIND(TVPStretchAdditiveAlphaBlend_HDA, StretchNoOpa<I, OpAdditiveAlphaBlend<true>>), \
    TVPGL_BIND(TVPStretchAdditiveAlphaBlend_o, StretchWithOpa<I, OpAdditiveAlphaBlendO<false>>), \
    TVPGL_BIND(TVPStretchAdditiveAlphaBlend_HDA_o, StretchWithOpa<I, OpAdditiveAlphaBlendO<true>>), \
    TVPGL_BIND(TVPStretchAdditiveAlphaBlend_a, StretchNoOpa<I, OpAdditiveAlphaBlendA>), \
    TVPGL_BIND(TVPStretchAdditiveAlphaBlend_ao, StretchWithOpa<I, OpAdditiveAlphaBlendAO>), \
    TVPGL_BIND(TVPStretchConstAlphaBlend, StretchWithOpa<I, OpConstAlphaBlend<false>>), \
    TVPGL_BIND(TVPStretchConstAlphaBlend_HDA, StretchWithOpa<I, OpConstAlphaBlend<true>>), \
    TVPGL_BIND(TVPStretchConstAlphaBlend_d, StretchConstAlphaD<I>), \
    TVPGL_BIND(TVPStretchConstAlphaBlend_a, StretchWithOpa<I, OpConstAlphaBlendA>), \
    /* ---- 16.16 采样（LinTrans：二维步进）---- */ \
    TVPGL_BIND(TVPLinTransCopy, AffineNoOpa<I, OpCopy>), \
    TVPGL_BIND(TVPLinTransCopyOpaqueImage, AffineNoOpa<I, OpCopyOpaque>), \
    TVPGL_BIND(TVPLinTransAlphaBlend, AffineNoOpa<I, OpAlphaBlend<false, false>>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_HDA, AffineNoOpa<I, OpAlphaBlend<true, false>>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_o, AffineWithOpa<I, OpAlphaBlend<false, true>>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_HDA_o, AffineWithOpa<I, OpAlphaBlend<true, true>>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_d, AffineNoOpa<I, OpTableAlphaBlend<0>>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_do, AffineWithOpa<I, OpTableAlphaBlend<1>>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_a, AffineNoOpa<I, OpAlphaBlendPremul>), \
    TVPGL_BIND(TVPLinTransAlphaBlend_ao, AffineWithOpa<I, OpAlphaBlendPremulO>), \
    TVPGL_BIND(TVPLinTransAdditiveAlphaBlend, AffineNoOpa<I, OpAdditiveAlphaBlend<false>>), \
    TVPGL_BIND(TVPLinTransAdditiveAlphaBlend_HDA, AffineNoOpa<I, OpAdditiveAlphaBlend<true>>), \
    TVPGL_BIND(TVPLinTransAdditiveAlphaBlend_o, AffineWithOpa<I, OpAdditiveAlphaBlendO<false>>), \
    TVPGL_BIND(TVPLinTransAdditiveAlphaBlend_HDA_o, AffineWithOpa<I, OpAdditiveAlphaBlendO<true>>), \
    TVPGL_BIND(TVPLinTransAdditiveAlphaBlend_a, AffineNoOpa<I, OpAdditiveAlphaBlendA>), \
    TVPGL_BIND(TVPLinTransAdditiveAlphaBlend_ao, AffineWithOpa<I, OpAdditiveAlphaBlendAO>), \
    TVPGL_BIND(TVPLinTransConstAlphaBlend, AffineWithOpa<I, OpConstAlphaBlend<false>>), \
    TVPGL_BIND(TVPLinTransConstAlphaBlend_HDA, AffineWithOpa<I, OpConstAlphaBlend<true>>), \
    TVPGL_BIND(TVPLinTransConstAlphaBlend_d, AffineWithOpa<I, OpTableAlphaBlend<2>>), \
    TVPGL_BIND(TVPLinTransConstAlphaBlend_a, AffineWithOpa<I, OpConstAlphaBlendA>)
