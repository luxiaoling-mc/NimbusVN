#pragma once

#include <cstdint>

//---------------------------------------------------------------------------
// 软件渲染公用标量混合原语与 16.16 内核（render/gl 函数库的一部分）
//
// RenderManager.cpp（16.16 定点行内核 / 层混合）与
// backend/SWRenderBackend.cpp（合成与网格软光栅）共用的整数混合原语与查表。
// 标量实现逐位保持各调用点原有公式；16.16 行内核由 TVPGL_ApplySimdDispatch()
// 按 CPU 能力指向标量或 AVX2/NEON 实现。
//---------------------------------------------------------------------------
namespace tvpsw
{
// 已知值域的无分支饱和（写成位运算，避免后端把 select 降级成条件分支）：
// ClampAdd8: 0 <= v <= 510 -> min(v, 255)；ClampSub8: -255 <= v <= 255 -> clamp(v, 0, 255)。
inline uint32_t ClampAdd8(int v)
{
    const int t = 255 - v;
    return (uint32_t)(255 - (t & ~(t >> 8)));
}

inline uint32_t ClampSub8(int v)
{
    return (uint32_t)(v & ~(v >> 8));
}

// R/B（0x00ff00ff）与 G（0x0000ff00）打包做同率 Lerp8；逐位等价于三通道分别
// 计算 Lerp8（低字节借位产生的进位落在随后被掩码掉的字节里）。
inline uint32_t LerpPixelRGB(uint32_t d, uint32_t s, uint32_t sopa)
{
    uint32_t d1 = d & 0xff00ff;
    d1 = (d1 + (((s & 0xff00ff) - d1) * sopa >> 8)) & 0xff00ff;
    uint32_t dg = d & 0xff00;
    uint32_t sg = s & 0xff00;
    return d1 + ((dg + ((sg - dg) * sopa >> 8)) & 0xff00);
}

// 四通道同一混合率：R/B 与 G/A 各做一次打包 SWAR Lerp8。
inline uint32_t LerpPixel4(uint32_t d, uint32_t s, uint32_t sopa)
{
    uint32_t rb = LerpPixelRGB(d, s, sopa);
    uint32_t dga = (d >> 8) & 0xff00ff;
    uint32_t sga = (s >> 8) & 0xff00ff;
    uint32_t ga = (dga + (((sga - dga) * sopa >> 8)) & 0xff00ff);
    return rb | (ga << 8);
}

// tvpgl 的 TVPOpacityOnOpacityTable 与 TVPNegativeMulTable 合并成一张 16 位表：
// 低字节 = opacity-on-opacity 混合率，高字节 = alpha-on-alpha 结果 alpha。
// 末尾多出的填充项允许 SIMD 以 32 位 gather 读取表项而不越过数组末尾。
extern uint16_t BlendTable[256 * 256 + 2];
void EnsureBlendTable();

// alpha-on-alpha 像素混合（与 tvpgl TVPAlphaBlend_d 的逐像素公式一致）。
inline uint32_t AlphaOnAlphaPixel(uint32_t s, uint32_t d)
{
    uint32_t v = BlendTable[((s >> 16) & 0xff00) + (d >> 24)];
    return LerpPixelRGB(d, s, v & 0xff) | ((v << 16) & 0xff000000u);
}

// 16.16 定点 nearest 采样 + alpha-on-alpha 混合的行内核。
// Stretch：水平 16.16 步进；Affine：二维 16.16 步进（sy 每像素加 stepy）。
// 函数指针在 TVPInitTVPGL 末尾按 CPU 能力选择标量或 SIMD 实现。
using AlphaOnAlphaStretchFn =
    void (*)(uint32_t* dest, int len, const uint32_t* src, int srcstart, int srcstep);
using AlphaOnAlphaAffineFn = void (*)(uint32_t* dest,
                                      int len,
                                      const uint32_t* src,
                                      int sx,
                                      int sy,
                                      int stepx,
                                      int stepy,
                                      int srcpitch);
void StretchAlphaOnAlpha_d_c(uint32_t* dest, int len, const uint32_t* src, int srcstart,
                             int srcstep);
void AffineAlphaOnAlpha_d_c(uint32_t* dest, int len, const uint32_t* src, int sx, int sy,
                            int stepx, int stepy, int srcpitch);
extern AlphaOnAlphaStretchFn StretchAlphaOnAlpha_d;
extern AlphaOnAlphaAffineFn AffineAlphaOnAlpha_d;
} // namespace tvpsw
