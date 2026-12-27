#include "SWRenderBackend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "PlatformView.h"
#include "gl/SWBlendCommon.h"

//---------------------------------------------------------------------------
// 软件渲染后端（合并实现）
//
// 一个类同时承担两个角色（同一接口内，见 RenderBackend.h）：
//   1. 窗口贴图合成后端——窗口贴图使用宿主纹理，
//      经平台钩子 TVPCreateTextureBackend / TVPUpdateTextureBackend /
//      TVPDestroyTextureBackend / TVPRenderTextureBackend / TVPRenderClearBackend /
//      TVPRenderPresentBackend 完成（与迁移前平台入口
//      中的 SW 路径行为一致）。
//   2. 2D 网格渲染器——一般贴图使用 CPU buffer，
//      由 cpp/plugins/emoteplayer/emoterunner.cpp 的 drawSoftware 迁移而来
//      （edge function + 仿射纹理步进，混合公式保持原实现语义）。
//---------------------------------------------------------------------------
namespace krkr
{
namespace
{
struct ColorRGBA
{
    uint8_t r, g, b, a;
};

// Preserve the division's float result for all byte values; a reciprocal
// multiplication can round differently. The table is portable and read-only.
static constexpr auto NormalizedChannels = []() constexpr
{
    std::array<float, 256> values{};
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = (float)i / 255.0f;
    return values;
}();

#if defined(__GNUC__) || defined(__clang__)
#define TVP_FORCE_INLINE inline __attribute__((always_inline))
#else
#define TVP_FORCE_INLINE __forceinline
#endif

static inline uint8_t Clampf(float v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

// Opacity is invalidated by writable locks and every render operation.
// 4 个 32 位字一组检查 alpha 字节：全不透明时循环很短且可被编译器向量化，
// 遇到透明像素（稀疏 alpha 纹理）时在首个含透明像素的组立即返回。
static bool IsOpaqueBuffer(const std::vector<uint8_t>& pixels)
{
    const uint32_t* p = (const uint32_t*)pixels.data();
    const size_t words = pixels.size() / 4;
    size_t i = 0;
    for (; i + 4 <= words; i += 4)
    {
        const uint32_t bad =
            ((p[i] ^ 0xFF000000u) | (p[i + 1] ^ 0xFF000000u) | (p[i + 2] ^ 0xFF000000u) |
             (p[i + 3] ^ 0xFF000000u)) &
            0xFF000000u;
        if (bad)
            return false;
    }
    for (; i < words; i++)
        if ((p[i] >> 24) != 0xFF)
            return false;
    return true;
}

// Like InternalAffineBlt, clip once per scanline before transferring a span.
// Integer pixel vertices within this range keep the old float edge stepping
// exact, including its inclusive shared edges. Other geometry retains that
// stepping rather than changing its coverage/texture rounding.
static bool IsIntegralVertex(float value)
{
    return value >= 0.0f && value <= 2048.0f && value == std::floor(value);
}

static TVP_FORCE_INLINE void ClipIntegralEdge(
    int64_t slope, int64_t value, int origin, int64_t& first, int64_t& last)
{
    if (slope > 0)
    {
        const int64_t numerator = -value;
        const int64_t offset = numerator / slope + (numerator % slope > 0);
        first = std::max(first, origin + offset);
    }
    else if (slope < 0)
    {
        const int64_t denominator = -slope;
        const int64_t offset = value / denominator - (value % denominator < 0);
        last = std::min(last, origin + offset);
    }
    else if (value < 0)
        first = last + 1;
}

static TVP_FORCE_INLINE void ClipFloatEdge(
    float slope, float value, int origin, int length, int64_t& first, int64_t& last)
{
    if (slope == 0.0f || (slope > 0.0f && value >= 0.0f))
    {
        if (value < 0.0f)
            first = last + 1;
        return;
    }
    if (slope < 0.0f && value < 0.0f)
    {
        first = last + 1;
        return;
    }
    // Adding a constant is monotonic. A conservative rounding-error bound lets
    // us accept/reject an entire edge without walking it. Near its crossing we
    // use the original repeated float additions, so fractional coverage stays
    // byte-identical too; there is no fixed-point conversion of the geometry.
    const double n = length - 1;
    const double nu = n * std::numeric_limits<float>::epsilon();
    if (nu < 0.5)
    {
        const double end = (double)value + n * slope;
        const double error =
            nu / (1.0 - nu) * (std::abs((double)value) + n * std::abs((double)slope)) +
            n * std::numeric_limits<float>::min();
        if (slope < 0.0f && end > error)
            return;
        if (slope > 0.0f && end < -error)
        {
            first = last + 1;
            return;
        }
    }
    int offset = 0;
    if (slope > 0.0f)
    {
        while (offset < length && value < 0.0f)
        {
            value += slope;
            ++offset;
        }
        first = std::max(first, (int64_t)origin + offset);
    }
    else
    {
        while (offset < length && value >= 0.0f)
        {
            value += slope;
            ++offset;
        }
        last = std::min(last, (int64_t)origin + offset - 1);
    }
}

// 与迁移前 emoteplayer 的 blendPixels 语义一致
static ColorRGBA BlendPixels(
    ColorRGBA src, ColorRGBA dst, int mode, float opa, ColorRGBA uniformColor = {0, 0, 0, 0})
{
    float sa = NormalizedChannels[src.a] * opa;
    float da = NormalizedChannels[dst.a];

    if (sa <= 0.001f)
        return dst;
    // The default straight-alpha modes also reduce exactly to a source copy
    // for an opaque source at full opacity. Avoid their per-channel divisions.
    if ((mode == 0 && sa >= 0.999f) || (src.a == 255 && opa == 1.0f && mode != 1 && mode != 3 &&
                                        mode != 4 && mode != 6 && mode != 17 && mode != 20 &&
                                        mode != 21))
        return src;

    if (mode == 21)
    {
        src = uniformColor;
        src.a = (uint8_t)(uniformColor.a * opa);
        sa = NormalizedChannels[src.a];
    }
    float sr = NormalizedChannels[src.r], sg = NormalizedChannels[src.g],
          sb = NormalizedChannels[src.b];
    float dr = NormalizedChannels[dst.r], dg = NormalizedChannels[dst.g],
          db = NormalizedChannels[dst.b];
    float outR = 0, outG = 0, outB = 0, outA = 0;

    switch (mode)
    {
        case 1:
        case 4:
            outR = sr * dr + dr;
            outG = sg * dg + dg;
            outB = sb * db + db;
            outA = da * 1.0f;
            break;
        case 3:
            outR = sr * sa + dr * (1 - sa);
            outG = sg * sa + dg * (1 - sa);
            outB = sb * sa + db * (1 - sa);
            outA = std::max(sa, da);
            break;
        case 6:
            break;
        case 17:
        case 20:
            // E-mote additive/light blends (glows, flashes, title logo blink).
            outR = std::min(1.0f, dr + sr * sa);
            outG = std::min(1.0f, dg + sg * sa);
            outB = std::min(1.0f, db + sb * sa);
            outA = std::min(1.0f, da + sa);
            break;
        case 0:
        default:
            outA = sa + da * (1.0f - sa);
            if (outA > 0.001f)
            {
                outR = sr * sa + dr * da * (1.0f - sa);
                outG = sg * sa + dg * da * (1.0f - sa);
                outB = sb * sa + db * da * (1.0f - sa);
                // Opaque destinations commonly make the divisor exactly one.
                // Skip those divisions without using an approximate reciprocal.
                if (outA != 1.0f)
                {
                    outR /= outA;
                    outG /= outA;
                    outB /= outA;
                }
            }
            else
            {
                outR = sr;
                outG = sg;
                outB = sb;
            }
            outA = sa + da;
            break;
    }

    return {Clampf(outR * 255), Clampf(outG * 255), Clampf(outB * 255), Clampf(outA * 255)};
}

// 模板化版本：kMode（4 已归一到 1、20 已归一到 17）为编译期常量，switch 与
// 早退条件随常量折叠消除；浮点运算顺序与原 BlendPixels 完全一致（逐位相同）。
// 仅用于非普通 alpha 的 E-mote 混合模式（普通 alpha 走 BlendMode0Mid 特化）。
template <int kMode>
static TVP_FORCE_INLINE ColorRGBA BlendPixelsT(
    ColorRGBA src, ColorRGBA dst, float opa, ColorRGBA uniformColor)
{
    static_assert(kMode == 1 || kMode == 3 || kMode == 17 || kMode == 21,
                  "BlendPixelsT: normalized E-mote blend mode expected");
    float sa = NormalizedChannels[src.a] * opa;
    float da = NormalizedChannels[dst.a];

    if (sa <= 0.001f)
        return dst;

    if constexpr (kMode == 21)
    {
        src = uniformColor;
        src.a = (uint8_t)(uniformColor.a * opa);
        sa = NormalizedChannels[src.a];
    }
    float sr = NormalizedChannels[src.r], sg = NormalizedChannels[src.g],
          sb = NormalizedChannels[src.b];
    float dr = NormalizedChannels[dst.r], dg = NormalizedChannels[dst.g],
          db = NormalizedChannels[dst.b];
    float outR = 0, outG = 0, outB = 0, outA = 0;

    if constexpr (kMode == 1)
    {
        outR = sr * dr + dr;
        outG = sg * dg + dg;
        outB = sb * db + db;
        outA = da * 1.0f;
    }
    else if constexpr (kMode == 3)
    {
        outR = sr * sa + dr * (1 - sa);
        outG = sg * sa + dg * (1 - sa);
        outB = sb * sa + db * (1 - sa);
        outA = std::max(sa, da);
    }
    else if constexpr (kMode == 17)
    {
        outR = std::min(1.0f, dr + sr * sa);
        outG = std::min(1.0f, dg + sg * sa);
        outB = std::min(1.0f, db + sb * sa);
        outA = std::min(1.0f, da + sa);
    }
    else // kMode == 21（沿用原 default 分支公式）
    {
        outA = sa + da * (1.0f - sa);
        if (outA > 0.001f)
        {
            outR = sr * sa + dr * da * (1.0f - sa);
            outG = sg * sa + dg * da * (1.0f - sa);
            outB = sb * sa + db * da * (1.0f - sa);
            if (outA != 1.0f)
            {
                outR /= outA;
                outG /= outA;
                outB /= outA;
            }
        }
        else
        {
            outR = sr;
            outG = sg;
            outB = sb;
        }
        outA = sa + da;
    }

    return {Clampf(outR * 255), Clampf(outG * 255), Clampf(outB * 255), Clampf(outA * 255)};
}

// DrawMesh 单次调用的共享状态；混合模式/透明度/蒙版/染色在 DrawMeshCore 中模板化。
struct EmoteMeshState
{
    uint32_t* dst = nullptr;
    const uint32_t* maskBase = nullptr;
    const ColorRGBA* texData = nullptr;
    int texW = 0, texH = 0, texW_1 = 0, texH_1 = 0;
    int width = 0, height = 0;
    bool hasStencil = false;
    bool sourceOpaque = false;
    bool textureIsSameTarget = false;
    bool modulated = false;
    float opacity = 1.0f;
    ColorRGBA uniformColor{0, 0, 0, 0};
    int blendMode = 0;
    const uint8_t* modLut = nullptr;
    std::vector<int>* sampleColumns = nullptr;
    const float* saLut = nullptr; // mode 0: saLut[a] = Norm[a] * opacity
    int saLo = -1;                // 最大的 a 使 saLut[a] <= 0.001f（-1 表示无）
    int saHi = 256;               // 最小的 a 使 saLut[a] >= 0.999f（256 表示无）
};

// mode 0（普通 alpha）在 0.001f < sa < 0.999f 区间内的像素混合。
static TVP_FORCE_INLINE ColorRGBA BlendMode0Mid(ColorRGBA src, ColorRGBA dst, float sa)
{
    const float sr = NormalizedChannels[src.r], sg = NormalizedChannels[src.g],
                sb = NormalizedChannels[src.b];
    const float dr = NormalizedChannels[dst.r], dg = NormalizedChannels[dst.g],
                db = NormalizedChannels[dst.b];
    if (dst.a == 255)
    {
        // da == 1.0f：中间量 outA = sa + (1.0f - sa) 精确为 1.0f，不做除法；
        // 终值 outA = sa + 1.0f 落在 (1, 2) 内，Clampf((sa + 1.0f) * 255) 恒为 255。
        // outR/G/B 是两个 ≤ 对应权重项的非负数之和，必在 [0, 1] 内，
        // 因此 outX * 255 必在 [0, 255]，直接截断等价于 Clampf（省掉分支）。
        const float inv = 1.0f - sa;
        const float outR = sr * sa + dr * inv;
        const float outG = sg * sa + dg * inv;
        const float outB = sb * sa + db * inv;
        return {(uint8_t)(outR * 255), (uint8_t)(outG * 255), (uint8_t)(outB * 255), 255};
    }
    const float da = NormalizedChannels[dst.a];
    float outR, outG, outB, outA;
    outA = sa + da * (1.0f - sa);
    if (outA > 0.001f)
    {
        outR = sr * sa + dr * da * (1.0f - sa);
        outG = sg * sa + dg * da * (1.0f - sa);
        outB = sb * sa + db * da * (1.0f - sa);
        if (outA != 1.0f)
        {
            outR /= outA;
            outG /= outA;
            outB /= outA;
        }
    }
    else
    {
        outR = sr;
        outG = sg;
        outB = sb;
    }
    outA = sa + da;
    return {Clampf(outR * 255), Clampf(outG * 255), Clampf(outB * 255), Clampf(outA * 255)};
}

static TVP_FORCE_INLINE void EmitMode0Pixel(
    ColorRGBA* row, int px, ColorRGBA s, const float* saLut, int saLo, int saHi)
{
    const int a = (int)s.a;
    if (a <= saLo)
        return;
    if (a >= saHi)
    {
        row[px] = s;
        return;
    }
    row[px] = BlendMode0Mid(s, row[px], saLut[a]);
}

template <int kMode>
static TVP_FORCE_INLINE ColorRGBA BlendMeshPixel(
    ColorRGBA src, ColorRGBA dst, float opacity, ColorRGBA uniformColor, int blendMode)
{
    if constexpr (kMode >= 0)
        return BlendPixelsT<kMode>(src, dst, opacity, uniformColor);
    else
        return BlendPixels(src, dst, blendMode, opacity, uniformColor);
}

// 可分离（轴对齐）映射：列采样索引已预计算，只做取色 + 混合。
template <int kMode, bool kStencil, bool kModulated>
static inline void BlendSpanSeparable(const EmoteMeshState& st, ColorRGBA* row,
                                      const uint32_t* maskRow, const ColorRGBA* srcRow,
                                      const int* cols, int colBase, int first, int last)
{
    const uint8_t* const modLut = st.modLut;
    const float opacity = st.opacity;
    const ColorRGBA uniformColor = st.uniformColor;
    const int blendMode = st.blendMode;
    if constexpr (kMode == 0)
    {
        const float* const saLut = st.saLut;
        const int saLo = st.saLo, saHi = st.saHi;
        if constexpr (!kStencil && !kModulated)
        {
            for (int px = first; px <= last; ++px)
            {
                const ColorRGBA s = srcRow[cols[px - colBase]];
                EmitMode0Pixel(row, px, s, saLut, saLo, saHi);
            }
            return;
        }
        for (int px = first; px <= last; ++px)
        {
            if constexpr (kStencil)
            {
                if (((maskRow[px] >> 24) & 0xFF) < 128)
                    continue;
            }
            ColorRGBA s = srcRow[cols[px - colBase]];
            if constexpr (kModulated)
            {
                s.r = modLut[0 * 256 + s.r];
                s.g = modLut[1 * 256 + s.g];
                s.b = modLut[2 * 256 + s.b];
                s.a = modLut[3 * 256 + s.a];
            }
            EmitMode0Pixel(row, px, s, saLut, saLo, saHi);
        }
        return;
    }
    else
    {
        for (int px = first; px <= last; ++px)
        {
            if constexpr (kStencil)
            {
                if (((maskRow[px] >> 24) & 0xFF) < 128)
                    continue;
            }
            ColorRGBA s = srcRow[cols[px - colBase]];
            if constexpr (kModulated)
            {
                s.r = modLut[0 * 256 + s.r];
                s.g = modLut[1 * 256 + s.g];
                s.b = modLut[2 * 256 + s.b];
                s.a = modLut[3 * 256 + s.a];
            }
            if (s.a != 0)
                row[px] = BlendMeshPixel<kMode>(s, row[px], opacity, uniformColor, blendMode);
        }
    }
}

// 非可分离（旋转/错切/变形网格）映射：保留原始逐像素浮点步进顺序（不改成定点
// 累加，避免采样点偏移），模板只消除逐像素的模式/蒙版/染色分支。
// 状态字段先拷入局部变量：EmoteMeshState 内含 ColorRGBA 成员，直接经引用访问
// 会让编译器认为 ColorRGBA* 写可能改写状态，从而每像素重复加载。
template <int kMode, bool kStencil, bool kModulated>
static inline void BlendSpanAffine(const EmoteMeshState& st, ColorRGBA* row,
                                   const uint32_t* maskRow, int minX, int first, int last,
                                   float tu_row, float tv_row, float du_dx, float dv_dx)
{
    if (first > last)
        return;
    const int texW = st.texW;
    const int texW_1 = st.texW_1, texH_1 = st.texH_1;
    const float tw1f = (float)texW_1, th1f = (float)texH_1;
    const ColorRGBA* const texData = st.texData;
    const uint8_t* const modLut = st.modLut;
    const float opacity = st.opacity;
    const ColorRGBA uniformColor = st.uniformColor;
    const int blendMode = st.blendMode;
    const float* const saLut = st.saLut;
    const int saLo = st.saLo, saHi = st.saHi;

    if constexpr (!kStencil && !kModulated && kMode == 0)
    {
        for (int px = minX; px < first; ++px)
        {
            tu_row += du_dx;
            tv_row += dv_dx;
        }
        for (int px = first; px <= last; ++px)
        {
            const int tx = std::max(0, std::min(texW_1, (int)(tu_row * tw1f + 0.5f)));
            const int ty = std::max(0, std::min(texH_1, (int)(tv_row * th1f + 0.5f)));
            tu_row += du_dx;
            tv_row += dv_dx;
            const ColorRGBA s = texData[(size_t)ty * texW + tx];
            EmitMode0Pixel(row, px, s, saLut, saLo, saHi);
        }
        return;
    }
    for (int px = minX; px < first; ++px)
    {
        tu_row += du_dx;
        tv_row += dv_dx;
    }
    for (int px = first; px <= last; ++px)
    {
        bool inMask = true;
        if constexpr (kStencil)
            inMask = ((maskRow[px] >> 24) & 0xFF) >= 128;
        if (inMask)
        {
            const int tx = std::max(0, std::min(texW_1, (int)(tu_row * tw1f + 0.5f)));
            const int ty = std::max(0, std::min(texH_1, (int)(tv_row * th1f + 0.5f)));
            ColorRGBA s = texData[(size_t)ty * texW + tx];
            if constexpr (kModulated)
            {
                s.r = modLut[0 * 256 + s.r];
                s.g = modLut[1 * 256 + s.g];
                s.b = modLut[2 * 256 + s.b];
                s.a = modLut[3 * 256 + s.a];
            }
            if constexpr (kMode == 0)
                EmitMode0Pixel(row, px, s, saLut, saLo, saHi);
            else if (s.a != 0)
                row[px] = BlendMeshPixel<kMode>(s, row[px], opacity, uniformColor, blendMode);
        }
        tu_row += du_dx;
        tv_row += dv_dx;
    }
}

// copySpan 的源与目标必为不同缓冲（copySpan 已排除 render target 自采样），
// 用 restrict 让编译器能展开/重排逐像素 gather。
static TVP_FORCE_INLINE void CopyGatherRow(ColorRGBA* __restrict row,
                                           const ColorRGBA* __restrict srcRow,
                                           const int* __restrict cols, int colBase, int first,
                                           int last)
{
    for (int px = first; px <= last; ++px)
        row[px] = srcRow[cols[px - colBase]];
}

template <int kMode>
static void DrawMeshCore(EmoteMeshState& st,
                         const float* vertices,
                         int vertexCount,
                         const uint16_t* indices,
                         int indexCount)
{
    uint32_t* dst = st.dst;
    const uint32_t* maskRowBase = st.maskBase;
    const ColorRGBA* texData = st.texData;
    const int texW = st.texW;
    const int texW_1 = st.texW_1, texH_1 = st.texH_1;
    const int width = st.width;
    const int height = st.height;
    const bool sourceOpaque = st.sourceOpaque;
    const bool hasStencil = st.hasStencil;
    const bool modulated = st.modulated;
    const int blendMode = st.blendMode;
    const float opacity = st.opacity;
    std::vector<int>& sampleColumns = *st.sampleColumns;

    for (int idx = 0; idx + 2 < indexCount; idx += 3)
    {
        uint16_t i0 = indices[idx];
        uint16_t i1 = indices[idx + 1];
        uint16_t i2 = indices[idx + 2];
        if (i0 >= (uint16_t)vertexCount || i1 >= (uint16_t)vertexCount ||
            i2 >= (uint16_t)vertexCount)
            continue;
        const float* v0 = vertices + (size_t)i0 * 4;
        const float* v1 = vertices + (size_t)i1 * 4;
        const float* v2 = vertices + (size_t)i2 * 4;
        float x0 = (v0[0] + 1.0f) * 0.5f * width;
        float y0 = (v0[1] + 1.0f) * 0.5f * height;
        float x1 = (v1[0] + 1.0f) * 0.5f * width;
        float y1 = (v1[1] + 1.0f) * 0.5f * height;
        float x2 = (v2[0] + 1.0f) * 0.5f * width;
        float y2 = (v2[1] + 1.0f) * 0.5f * height;

        int minX = (int)std::max(0.0f, std::min(x0, std::min(x1, x2)));
        int maxX = (int)std::min((float)width - 1, std::max(x0, std::max(x1, x2)));
        int minY = (int)std::max(0.0f, std::min(y0, std::min(y1, y2)));
        int maxY = (int)std::min((float)height - 1, std::max(y0, std::max(y1, y2)));
        if (minX > maxX || minY > maxY)
            continue;

        // Edge function: f_ij(x,y) = a*x + b*y + c
        float a01 = y0 - y1, b01 = x1 - x0, c01 = x0 * y1 - x1 * y0;
        float a12 = y1 - y2, b12 = x2 - x1, c12 = x1 * y2 - x2 * y1;
        float a20 = y2 - y0, b20 = x0 - x2, c20 = x2 * y0 - x0 * y2;

        float area = a12 * x0 + b12 * y0 + c12; // = 2*有符号面积
        if (std::abs(area) < 1e-6f)
            continue;
        float invArea = 1.0f / area;
        bool ccw = area > 0;

        // 仿射纹理步进参数
        float A_u = v0[2] * a12 + v1[2] * a20 + v2[2] * a01;
        float B_u = v0[2] * b12 + v1[2] * b20 + v2[2] * b01;
        float A_v = v0[3] * a12 + v1[3] * a20 + v2[3] * a01;
        float B_v = v0[3] * b12 + v1[3] * b20 + v2[3] * b01;

        float tu0 = (A_u * minX + B_u * minY + (v0[2] * c12 + v1[2] * c20 + v2[2] * c01)) * invArea;
        float tv0 = (A_v * minX + B_v * minY + (v0[3] * c12 + v1[3] * c20 + v2[3] * c01)) * invArea;
        float du_dx = A_u * invArea, dv_dx = A_v * invArea;
        float du_dy = B_u * invArea, dv_dy = B_v * invArea;

        float f01 = a01 * minX + b01 * minY + c01;
        float f12 = a12 * minX + b12 * minY + c12;
        float f20 = a20 * minX + b20 * minY + c20;
        float df01_dy = b01, df12_dy = b12, df20_dy = b20;

        const bool integralEdges = IsIntegralVertex(x0) && IsIntegralVertex(y0) &&
                                   IsIntegralVertex(x1) && IsIntegralVertex(y1) &&
                                   IsIntegralVertex(x2) && IsIntegralVertex(y2);
        const bool separable = du_dy == 0.0f && dv_dx == 0.0f;
        struct CopyRun
        {
            int first, end, source;
        };
        CopyRun copyRuns[33];
        int copyRunCount = 0;
        const bool copySpan = separable && sourceOpaque && !hasStencil && !modulated &&
                              opacity == 1.0f && blendMode != 1 && blendMode != 3 &&
                              blendMode != 4 && blendMode != 6 && blendMode != 17 &&
                              blendMode != 20 && blendMode != 21 && !st.textureIsSameTarget;
        if (separable)
        {
            sampleColumns.resize(maxX - minX + 1);
            float tu = tu0;
            for (int px = minX; px <= maxX; ++px, tu += du_dx)
                sampleColumns[px - minX] =
                    std::max(0, std::min(texW_1, (int)(tu * texW_1 + 0.5f)));
            if (copySpan)
                for (int first = minX; first <= maxX;)
                {
                    int end = first + 1;
                    while (end <= maxX &&
                           sampleColumns[end - minX] == sampleColumns[end - minX - 1] + 1)
                        ++end;
                    copyRuns[copyRunCount++] = {first, end, sampleColumns[first - minX]};
                    if (copyRunCount > 32)
                        break;
                    first = end;
                }
        }

        const int* cols = sampleColumns.data();
        for (int py = minY; py <= maxY; ++py)
        {
            int64_t first = minX, last = maxX;
            const int sign = ccw ? 1 : -1;
            if (integralEdges)
            {
                ClipIntegralEdge((int64_t)a01 * sign, (int64_t)f01 * sign, minX, first, last);
                ClipIntegralEdge((int64_t)a12 * sign, (int64_t)f12 * sign, minX, first, last);
                ClipIntegralEdge((int64_t)a20 * sign, (int64_t)f20 * sign, minX, first, last);
            }
            else
            {
                const int length = maxX - minX + 1;
                ClipFloatEdge(a01 * sign, f01 * sign, minX, length, first, last);
                ClipFloatEdge(a12 * sign, f12 * sign, minX, length, first, last);
                ClipFloatEdge(a20 * sign, f20 * sign, minX, length, first, last);
            }
            ColorRGBA* row = (ColorRGBA*)(dst + (size_t)py * width);
            const uint32_t* maskRow = maskRowBase ? maskRowBase + (size_t)py * width : nullptr;
            const int rowY = std::max(0, std::min(texH_1, (int)(tv0 * texH_1 + 0.5f)));
            if (copySpan)
            {
                const ColorRGBA* sourceRow = texData + (size_t)rowY * texW;
                // Decimated/reversed mappings may contain many one-pixel runs.
                // Gather those directly instead of issuing tiny memcpy calls.
                if (copyRunCount > 32)
                {
                    CopyGatherRow(row, sourceRow, sampleColumns.data(), minX, (int)first,
                                  (int)last);
                }
                else
                    for (int r = 0; r < copyRunCount; ++r)
                    {
                        const CopyRun& run = copyRuns[r];
                        const int64_t begin = std::max(first, (int64_t)run.first);
                        const int64_t end = std::min(last + 1, (int64_t)run.end);
                        if (begin < end)
                            std::memcpy(row + begin, sourceRow + run.source + begin - run.first,
                                        (size_t)(end - begin) * sizeof(ColorRGBA));
                    }
            }
            else if (separable)
            {
                const ColorRGBA* sourceRow = texData + (size_t)rowY * texW;
                if (hasStencil)
                {
                    if (modulated)
                        BlendSpanSeparable<kMode, true, true>(
                            st, row, maskRow, sourceRow, cols, minX, (int)first, (int)last);
                    else
                        BlendSpanSeparable<kMode, true, false>(
                            st, row, maskRow, sourceRow, cols, minX, (int)first, (int)last);
                }
                else if (modulated)
                    BlendSpanSeparable<kMode, false, true>(
                        st, row, maskRow, sourceRow, cols, minX, (int)first, (int)last);
                else
                    BlendSpanSeparable<kMode, false, false>(
                        st, row, maskRow, sourceRow, cols, minX, (int)first, (int)last);
            }
            else
            {
                if (hasStencil)
                {
                    if (modulated)
                        BlendSpanAffine<kMode, true, true>(
                            st, row, maskRow, minX, (int)first, (int)last, tu0, tv0, du_dx, dv_dx);
                    else
                        BlendSpanAffine<kMode, true, false>(
                            st, row, maskRow, minX, (int)first, (int)last, tu0, tv0, du_dx, dv_dx);
                }
                else if (modulated)
                    BlendSpanAffine<kMode, false, true>(
                        st, row, maskRow, minX, (int)first, (int)last, tu0, tv0, du_dx, dv_dx);
                else
                    BlendSpanAffine<kMode, false, false>(
                        st, row, maskRow, minX, (int)first, (int)last, tu0, tv0, du_dx, dv_dx);
            }
            f01 += df01_dy;
            f12 += df12_dy;
            f20 += df20_dy;
            tu0 += du_dy;
            tv0 += dv_dy;
        }
    }
}
} // namespace

//---------------------------------------------------------------------------
// 窗口贴图（iTVPRenderBackend）：宿主纹理，经平台钩子
//---------------------------------------------------------------------------
void SWRenderBackend::BeginFrame(int winWidth, int winHeight)
{
    viewportW_ = winWidth;
    viewportH_ = winHeight;
    screenTargetValid_ = false;
    pendingWindowDraws_.clear();
    TVPRenderClearBackend();
}

void* SWRenderBackend::GetScreenTarget(int logicalW, int logicalH)
{
    if (logicalW <= 0 || logicalH <= 0)
        return nullptr;
    if (screenTarget_.width != logicalW || screenTarget_.height != logicalH)
    {
        screenTarget_.width = logicalW;
        screenTarget_.height = logicalH;
        screenTarget_.pixels.resize((size_t)logicalW * logicalH * 4);
    }
    screenTargetValid_ = true;
    return &screenTarget_;
}

bool SWRenderBackend::ReadScreenFrame(std::vector<uint8_t>& rgba, int& outW, int& outH)
{
    if (!screenTargetValid_ || screenTarget_.width <= 0 || screenTarget_.height <= 0)
        return false;
    outW = screenTarget_.width;
    outH = screenTarget_.height;
    rgba = screenTarget_.pixels;
    return true;
}

void SWRenderBackend::EndFrame()
{
    if (screenTargetValid_)
    {
        const int w = screenTarget_.width;
        const int h = screenTarget_.height;
        if (w > 0 && h > 0 && !screenTarget_.pixels.empty())
        {
            if (!screenHostTexture_ || screenHostW_ != w || screenHostH_ != h)
            {
                if (screenHostTexture_)
                    DestroyWindowTexture(screenHostTexture_);
                screenHostTexture_ = CreateWindowTexture(w, h);
                screenHostW_ = w;
                screenHostH_ = h;
            }
            if (screenHostTexture_)
            {
                UpdateWindowTexture(screenHostTexture_, screenTarget_.pixels.data(), w, h, w * 4);
                TVPRenderClearBackend();
                float winW = viewportW_ > 0 ? (float)viewportW_ : (float)w;
                float winH = viewportH_ > 0 ? (float)viewportH_ : (float)h;
                float px = 0.0f, py = 0.0f, pw = winW, ph = winH;
                if (!TVPGetStretchMode())
                {
                    const float scale = std::min(winW / (float)w, winH / (float)h);
                    pw = (float)w * scale;
                    ph = (float)h * scale;
                    px = (winW - pw) * 0.5f;
                    py = (winH - ph) * 0.5f;
                }
                TVPSprite sp;
                sp.texture = screenHostTexture_;
                TVPRenderTextureBackend(&sp, (int)px, (int)py, (int)pw, (int)ph);
                for (const auto& draw : pendingWindowDraws_)
                {
                    sp.texture = draw.texture;
                    TVPRenderTextureBackend(&sp, (int)draw.x, (int)draw.y, (int)draw.w, (int)draw.h);
                }
            }
        }
        screenTargetValid_ = false;
        pendingWindowDraws_.clear();
    }
    TVPRenderPresentBackend();
}

void* SWRenderBackend::CreateWindowTexture(int width, int height)
{
    TVPSprite sp;
    sp.width = width;
    sp.height = height;
    TVPCreateTextureBackend(sp);
    return sp.texture;
}

void SWRenderBackend::UpdateWindowTexture(void* handle, const uint8_t* buff, int width, int height, int pitch)
{
    TVPSprite sp;
    sp.texture = handle;
    TVPUpdateTextureBackend(&sp, (uint8_t*)buff, width, height, pitch);
}

void SWRenderBackend::DestroyWindowTexture(void* handle)
{
    TVPSprite sp;
    sp.texture = handle;
    TVPDestroyTextureBackend(&sp);
}

void SWRenderBackend::DrawWindowTexture(void* handle, float posX, float posY, float width, float height)
{
    if (screenTargetValid_)
    {
        pendingWindowDraws_.push_back({handle, posX, posY, width, height});
        return;
    }
    TVPSprite sp;
    sp.texture = handle;
    TVPRenderTextureBackend(&sp, (int)posX, (int)posY, (int)width, (int)height);
}

//---------------------------------------------------------------------------
// 目标（CPU buffer）
//---------------------------------------------------------------------------
SWRenderBackend::~SWRenderBackend()
{
    if (screenHostTexture_)
    {
        TVPSprite sp;
        sp.texture = screenHostTexture_;
        TVPDestroyTextureBackend(&sp);
        screenHostTexture_ = nullptr;
    }
    for (Target* t : targets_)
        delete t;
    targets_.clear();
    for (Texture* t : textures_)
        delete t;
    textures_.clear();
}

SWRenderBackend::Target* SWRenderBackend::FindTarget(void* handle) const
{
    if (handle && screenTargetValid_ && handle == &screenTarget_)
        return const_cast<Target*>(&screenTarget_);
    for (Target* t : targets_)
    {
        if (t == handle)
            return t;
    }
    return nullptr;
}

SWRenderBackend::Texture* SWRenderBackend::FindTexture(void* handle) const
{
    for (Texture* t : textures_)
    {
        if (t == handle)
            return t;
    }
    return nullptr;
}

void* SWRenderBackend::CreateTarget(int width, int height)
{
    if (width <= 0 || height <= 0)
        return nullptr;
    Target* target = new Target();
    target->width = width;
    target->height = height;
    target->pixels.resize((size_t)width * height * 4, 0);
    targets_.push_back(target);
    return target;
}

void SWRenderBackend::DestroyTarget(void* handle)
{
    Target* target = FindTarget(handle);
    if (!target)
        return;
    if (currentTarget_ == target)
        currentTarget_ = nullptr;
    if (maskTarget_ == target)
        maskTarget_ = nullptr;
    for (size_t i = 0; i < targets_.size(); i++)
    {
        if (targets_[i] == target)
        {
            targets_.erase(targets_.begin() + i);
            break;
        }
    }
    delete target;
}

void SWRenderBackend::SetTarget(void* handle)
{
    currentTarget_ = FindTarget(handle);
}

void SWRenderBackend::ClearTarget(bool clearColor)
{
    // 软件后端无深度缓冲：仅 clearColor=true 时清屏
    if (!currentTarget_ || !clearColor)
        return;
    if (currentTarget_ == &screenTarget_)
    {
        // 最终窗口目标必须不透明：透明黑在后续半透明叠加（转场快照）时
        // 会被 source-over 归一化放大成原色，导致旧页不淡出。
        uint32_t* p = (uint32_t*)currentTarget_->pixels.data();
        std::fill(p, p + currentTarget_->pixels.size() / 4, 0xFF000000u);
        currentTarget_->opaque = true;
        return;
    }
    currentTarget_->opaque = false;
    std::memset(currentTarget_->pixels.data(), 0, currentTarget_->pixels.size());
}

uint8_t* SWRenderBackend::LockTarget(void* handle, int& pitch)
{
    Target* target = FindTarget(handle);
    if (!target)
        return nullptr;
    target->opaque = false;
    pitch = target->width * 4;
    return target->pixels.data();
}

void SWRenderBackend::UnlockTarget(void* handle)
{
    (void)handle;
}

void* SWRenderBackend::GetTargetTexture(void* handle)
{
    // 软渲染目标即 CPU 缓冲；返回目标自身，DrawMesh 支持目标句柄作为纹理
    return FindTarget(handle) ? handle : nullptr;
}

void SWRenderBackend::UpdateTargetTexture(void* handle,
                                          const uint8_t* pixels,
                                          int width,
                                          int height,
                                          int pitch)
{
    Target* target = FindTarget(handle);
    if (!target || !pixels)
        return;
    if (width == target->width && height == target->height && pitch == width * 4)
    {
        std::memcpy(target->pixels.data(), pixels, (size_t)width * height * 4);
    }
    else
    {
        for (int y = 0; y < height; y++)
        {
            std::memcpy(target->pixels.data() + (size_t)y * target->width * 4,
                        pixels + (size_t)y * pitch, (size_t)width * 4);
        }
    }
    target->opaque = IsOpaqueBuffer(target->pixels);
}

//---------------------------------------------------------------------------
// 一般贴图：内部持有 CPU 像素副本
//---------------------------------------------------------------------------
void* SWRenderBackend::CreateTexture(int width, int height)
{
    if (width <= 0 || height <= 0)
        return nullptr;
    Texture* texture = new Texture();
    texture->width = width;
    texture->height = height;
    texture->pixels.resize((size_t)width * height * 4, 0);
    textures_.push_back(texture);
    return texture;
}

void SWRenderBackend::UpdateTexture(void* handle, const uint8_t* pixels, int width, int height, int pitch)
{
    Texture* texture = FindTexture(handle);
    if (!texture || !pixels)
        return;
    // 按行拷贝（源 pitch 可能含对齐填充）；整幅且紧密排列时一次 memcpy
    if (width == texture->width && height == texture->height && pitch == width * 4)
    {
        std::memcpy(texture->pixels.data(), pixels, (size_t)width * height * 4);
    }
    else
    {
        for (int y = 0; y < height; y++)
        {
            std::memcpy(texture->pixels.data() + (size_t)y * texture->width * 4,
                        pixels + (size_t)y * pitch, (size_t)width * 4);
        }
    }
    texture->opaque = IsOpaqueBuffer(texture->pixels);
}

uint8_t* SWRenderBackend::LockTexture(void* handle, int& pitch)
{
    Texture* texture = FindTexture(handle);
    if (!texture)
        return nullptr;
    texture->opaque = false;
    pitch = texture->width * 4;
    return texture->pixels.data();
}

void SWRenderBackend::DestroyTexture(void* handle)
{
    Texture* texture = FindTexture(handle);
    if (!texture)
        return;
    for (size_t i = 0; i < textures_.size(); i++)
    {
        if (textures_[i] == texture)
        {
            textures_.erase(textures_.begin() + i);
            break;
        }
    }
    delete texture;
}

//---------------------------------------------------------------------------
// 绘制状态
//---------------------------------------------------------------------------
void SWRenderBackend::SetMask(void* handle)
{
    maskTarget_ = FindTarget(handle);
}

void SWRenderBackend::SetBlend(int mode, float opacity, const float* uniformColor,
                               const float* colorModulation)
{
    // 与 GL 一致：DrawQuads 的默认实现从当前状态取 opacity/染色。
    blendOpacity_ = opacity;
    const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    std::memcpy(blendModulation_, colorModulation ? colorModulation : white,
                sizeof(blendModulation_));
    if (iTVPRenderBackend::IsRMBlend(mode))
        applyRMBlend(mode, opacity, uniformColor);
    else
        applyEmoteBlend(mode, uniformColor);
}

void SWRenderBackend::applyEmoteBlend(int mode, const float* uniformColor)
{
    blendMode_ = mode;
    skipDraw_ = (mode == 6);
    if (mode == 21 && uniformColor)
    {
        uniformColor_[0] = uniformColor[0];
        uniformColor_[1] = uniformColor[1];
        uniformColor_[2] = uniformColor[2];
        uniformColor_[3] = uniformColor[3];
    }
}

void SWRenderBackend::DrawMesh(const float* vertices,
                               int vertexCount,
                               const uint16_t* indices,
                               int indexCount,
                               void* handle,
                               float opacity,
                               const float* colorModulation)
{
    if (skipDraw_ || !currentTarget_ || !vertices || !indices || vertexCount <= 0 || indexCount <= 0)
        return;
    // 纹理句柄可以是普通纹理，也可以是离屏目标（其缓冲直接作为采样源）
    Texture* texture = FindTexture(handle);
    Target* targetAsTexture = texture ? nullptr : FindTarget(handle);
    if (!texture && !targetAsTexture)
        return;

    const int width = currentTarget_->width;
    const int height = currentTarget_->height;
    uint32_t* dst = (uint32_t*)currentTarget_->pixels.data();
    const uint32_t* maskRowBase = maskTarget_ ? (uint32_t*)maskTarget_->pixels.data() : nullptr;
    const ColorRGBA* texData = (const ColorRGBA*)(texture ? texture->pixels.data()
                                                          : targetAsTexture->pixels.data());
    const int texW = texture ? texture->width : targetAsTexture->width;
    const int texH = texture ? texture->height : targetAsTexture->height;
    if (!texData)
        return;
    const bool sourceOpaque = texture ? texture->opaque : targetAsTexture->opaque;
    currentTarget_->opaque = false;
    // BlendPixels 先算 sa = Norm[src.a] * opa：opa <= 0.001 时所有像素都有
    // sa <= 0.001，直接返回原 dest，绘制没有任何可见效果。
    if (opacity <= 0.001f)
        return;

    const ColorRGBA uniformColor = {(uint8_t)(uniformColor_[0] * 255),
                                    (uint8_t)(uniformColor_[1] * 255),
                                    (uint8_t)(uniformColor_[2] * 255),
                                    (uint8_t)(uniformColor_[3] * 255)};
    const float whiteModulation[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    const float* modulation = colorModulation ? colorModulation : whiteModulation;
    const bool modulated = modulation[0] != 1.0f || modulation[1] != 1.0f ||
                           modulation[2] != 1.0f || modulation[3] != 1.0f;
    uint8_t modLut[4 * 256];
    if (modulated)
    {
        for (int c = 0; c < 4; ++c)
            for (int v = 0; v < 256; ++v)
                modLut[c * 256 + v] =
                    (uint8_t)std::min(255.0f, (float)v * modulation[c] + 0.5f);
    }

    EmoteMeshState st;
    st.dst = dst;
    st.maskBase = maskRowBase;
    st.texData = texData;
    st.texW = texW;
    st.texH = texH;
    st.texW_1 = texW - 1;
    st.texH_1 = texH - 1;
    st.width = width;
    st.height = height;
    st.hasStencil = maskRowBase != nullptr;
    st.sourceOpaque = sourceOpaque;
    st.textureIsSameTarget = (targetAsTexture != nullptr && targetAsTexture == currentTarget_);
    st.modulated = modulated;
    st.opacity = opacity;
    st.uniformColor = uniformColor;
    st.blendMode = blendMode_;
    st.modLut = modulated ? modLut : nullptr;
    st.sampleColumns = &sampleColumns_;
    float saLutBuf[256];
    if (blendMode_ == 0)
    {
        int saLo = -1, saHi = 256;
        for (int a = 0; a < 256; ++a)
        {
            const float sa = NormalizedChannels[a] * opacity;
            saLutBuf[a] = sa;
            if (sa <= 0.001f)
                saLo = a;
            if (saHi == 256 && sa >= 0.999f)
                saHi = a;
        }
        st.saLut = saLutBuf;
        st.saLo = saLo;
        st.saHi = saHi;
    }

    switch (blendMode_)
    {
        case 0:
            DrawMeshCore<0>(st, vertices, vertexCount, indices, indexCount);
            break;
        case 1:
        case 4:
            DrawMeshCore<1>(st, vertices, vertexCount, indices, indexCount);
            break;
        case 3:
            DrawMeshCore<3>(st, vertices, vertexCount, indices, indexCount);
            break;
        case 17:
        case 20:
            DrawMeshCore<17>(st, vertices, vertexCount, indices, indexCount);
            break;
        case 21:
            DrawMeshCore<21>(st, vertices, vertexCount, indices, indexCount);
            break;
        default:
            DrawMeshCore<-1>(st, vertices, vertexCount, indices, indexCount);
            break;
    }
}

//---------------------------------------------------------------------------
// Layer 合成（图层合成路径，软件 RenderManager 语义）
//---------------------------------------------------------------------------
void SWRenderBackend::applyRMBlend(int method, float opacity, const float* uniformColor)
{
    layerMethod_ = method;
    // 软件方法 opacity 参数为 0..255：浮点 0..1 圆整回 0..255
    int opa8 = (int)(opacity * 255.0f + 0.5f);
    if (opa8 < 0)
        opa8 = 0;
    if (opa8 > 255)
        opa8 = 255;
    layerOpa8_ = opa8;
    if (uniformColor)
    {
        layerColor_[0] = uniformColor[0];
        layerColor_[1] = uniformColor[1];
        layerColor_[2] = uniformColor[2];
        layerColor_[3] = uniformColor[3];
    }
}

void SWRenderBackend::DrawRect(
    void* handle, float x, float y, float w, float h, float u0, float v0, float u1, float v1)
{
    if (!currentTarget_ || w <= 0.0f || h <= 0.0f)
        return;
    // 纹理句柄可以是普通纹理，也可以是离屏目标（其缓冲直接作为采样源）
    Texture* texture = FindTexture(handle);
    Target* targetAsTexture = texture ? nullptr : FindTarget(handle);
    if (!texture && !targetAsTexture)
        return;

    const uint32_t* texData =
        (const uint32_t*)(texture ? texture->pixels.data() : targetAsTexture->pixels.data());
    const int texW = texture ? texture->width : targetAsTexture->width;
    const int texH = texture ? texture->height : targetAsTexture->height;
    if (!texData || texW <= 0 || texH <= 0)
        return;

    const int width = currentTarget_->width;
    const int height = currentTarget_->height;
    uint32_t* dst = (uint32_t*)currentTarget_->pixels.data();

    const bool sourceOpaque = texture ? texture->opaque : targetAsTexture->opaque;
    currentTarget_->opaque = false;

    // 目标矩形（与软件 RenderManager 的 OperateRect 一样逐像素处理）
    int x0 = (int)std::floor(x);
    int y0 = (int)std::floor(y);
    int x1 = (int)std::ceil(x + w);
    int y1 = (int)std::ceil(y + h);
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > width)
        x1 = width;
    if (y1 > height)
        y1 = height;
    if (x0 >= x1 || y0 >= y1)
        return;
    const bool fillsOpaqueTarget =
        x0 == 0 && y0 == 0 && x1 == width && y1 == height &&
        ((layerMethod_ == BM_COPY && sourceOpaque) || layerMethod_ == BM_COPYOPAQUE);

    // An unscaled copy maps each destination texel to the same source texel.
    // Keep self-blits on the scalar path, which has defined traversal behavior.
    if (layerMethod_ == BM_COPY && targetAsTexture != currentTarget_ && w == texW && h == texH &&
        x == std::floor(x) && y == std::floor(y) && u0 == 0.0f && v0 == 0.0f && u1 == 1.0f &&
        v1 == 1.0f)
    {
        const int sourceX = x0 - (int)x, sourceY = y0 - (int)y;
        for (int py = y0; py < y1; ++py)
            std::memcpy(dst + (size_t)py * width + x0,
                        texData + (size_t)(sourceY + py - y0) * texW + sourceX,
                        (size_t)(x1 - x0) * sizeof(uint32_t));
        currentTarget_->opaque = fillsOpaqueTarget;
        return;
    }

    const int method = layerMethod_;
    const int opa8 = layerOpa8_;
    const uint32_t fillColor =
        ((uint32_t)(layerColor_[3] * 255.0f + 0.5f) << 24) |
        ((uint32_t)(layerColor_[2] * 255.0f + 0.5f) << 16) |
        ((uint32_t)(layerColor_[1] * 255.0f + 0.5f) << 8) |
        ((uint32_t)(layerColor_[0] * 255.0f + 0.5f));

    const int count = x1 - x0;
    // 纯色填充与源纹理无关，直接按行填充。
    if (method == BM_FILL)
    {
        for (int py = y0; py < y1; ++py)
            std::fill_n(dst + (size_t)py * width + x0, count, fillColor);
        currentTarget_->opaque = fillsOpaqueTarget;
        return;
    }

    // 采样：texel 中心映射（与 DrawMesh 的 (int)(tu * texW_1 + 0.5f) 一致）
    const int texW_1 = texW - 1, texH_1 = texH - 1;
    // Horizontal sampling is independent of the destination row.
    sampleColumns_.resize(count);
    bool colsIdentity = true;
    for (int px = x0; px < x1; ++px)
    {
        const float tx = ((float)px - x + 0.5f) / w;
        const int sx = (int)((u0 + (u1 - u0) * tx) * texW_1 + 0.5f);
        const int col = std::max(0, std::min(texW_1, sx));
        sampleColumns_[px - x0] = col;
        colsIdentity &= (col == px);
    }
    const int* cols = sampleColumns_.data();

    auto rowSy = [&](int py) -> int
    {
        float ty = ((float)py - y + 0.5f) / h;
        int sy = (int)((v0 + (v1 - v0) * ty) * texH_1 + 0.5f);
        if (sy < 0)
            sy = 0;
        else if (sy > texH_1)
            sy = texH_1;
        return sy;
    };

    // 1:1 全屏映射检测：整幅同尺寸贴图贴到同尺寸目标时，省去逐像素列索引
    // 与行坐标换算（结果与通用路径逐位相同，已逐列/逐行验证映射为恒等）。
    bool identityMap = false;
    if (colsIdentity && texData != dst && x0 == 0 && y0 == 0 && x1 == width && y1 == height &&
        texW == width && texH == height)
    {
        identityMap = true;
        for (int py = 0; py < height; ++py)
        {
            if (rowSy(py) != py)
            {
                identityMap = false;
                break;
            }
        }
    }

    switch (method)
    {
        case iTVPRenderBackend::BM_ALPHA:
        {
            if (identityMap)
            {
                if (sourceOpaque && opa8 == 255)
                {
                    // 全不透明源 + 全不透明度：sopa 恒为 (255 * 255) >> 8 = 254。
                    for (int py = 0; py < height; ++py)
                    {
                        const uint32_t* __restrict srcRow = texData + (size_t)py * texW;
                        uint32_t* __restrict dstRow = dst + (size_t)py * width;
                        for (int i = 0; i < count; ++i)
                            dstRow[i] = tvpsw::LerpPixel4(dstRow[i], srcRow[i], 254u);
                    }
                }
                else
                {
                    uint8_t sopaLut[256];
                    for (int a = 0; a < 256; ++a)
                        sopaLut[a] = (uint8_t)((a * opa8) >> 8);
                    for (int py = 0; py < height; ++py)
                    {
                        const uint32_t* __restrict srcRow = texData + (size_t)py * texW;
                        uint32_t* __restrict dstRow = dst + (size_t)py * width;
                        for (int i = 0; i < count; ++i)
                        {
                            const uint32_t s = srcRow[i];
                            dstRow[i] = tvpsw::LerpPixel4(dstRow[i], s, sopaLut[s >> 24]);
                        }
                    }
                }
                break;
            }
            uint8_t sopaLut[256];
            for (int a = 0; a < 256; ++a)
                sopaLut[a] = (uint8_t)((a * opa8) >> 8);
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                {
                    const uint32_t s = texRow[cols[i]];
                    row[i] = tvpsw::LerpPixel4(row[i], s, sopaLut[s >> 24]);
                }
            }
            break;
        }
        case iTVPRenderBackend::BM_CONSTALPHA:
        {
            const uint32_t o = (uint32_t)opa8;
            if (identityMap)
            {
                for (int py = 0; py < height; ++py)
                {
                    const uint32_t* __restrict srcRow = texData + (size_t)py * texW;
                    uint32_t* __restrict dstRow = dst + (size_t)py * width;
                    for (int i = 0; i < count; ++i)
                        dstRow[i] = tvpsw::LerpPixel4(dstRow[i], srcRow[i], o);
                }
                break;
            }
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                    row[i] = tvpsw::LerpPixel4(row[i], texRow[cols[i]], o);
            }
            break;
        }
        case iTVPRenderBackend::BM_ADD_RM:
        {
            uint8_t scaled[256];
            for (int c = 0; c < 256; ++c)
                scaled[c] = (uint8_t)((c * opa8) >> 8);
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                {
                    const uint32_t s = texRow[cols[i]];
                    const int d = (int)row[i];
                    row[i] = tvpsw::ClampAdd8((d & 0xff) + scaled[s & 0xff]) |
                             (tvpsw::ClampAdd8(((d >> 8) & 0xff) + scaled[(s >> 8) & 0xff]) << 8) |
                             (tvpsw::ClampAdd8(((d >> 16) & 0xff) + scaled[(s >> 16) & 0xff])
                              << 16) |
                             (uint32_t)(d & 0xff000000u);
                }
            }
            break;
        }
        case iTVPRenderBackend::BM_SUB:
        {
            uint8_t inv[256];
            for (int c = 0; c < 256; ++c)
                inv[c] = (uint8_t)(255 - (((255 - c) * opa8) >> 8));
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                {
                    const uint32_t s = texRow[cols[i]];
                    const uint32_t d = row[i];
                    row[i] = tvpsw::ClampSub8((int)(d & 0xff) - inv[s & 0xff]) |
                             (tvpsw::ClampSub8((int)((d >> 8) & 0xff) - inv[(s >> 8) & 0xff]) << 8) |
                             (tvpsw::ClampSub8((int)((d >> 16) & 0xff) - inv[(s >> 16) & 0xff])
                              << 16) |
                             (tvpsw::ClampSub8((int)(d >> 24) - (int)(s >> 24)) << 24);
                }
            }
            break;
        }
        case iTVPRenderBackend::BM_MUL_RM:
        case iTVPRenderBackend::BM_MUL_HDA:
        {
            const bool holdAlpha = method == iTVPRenderBackend::BM_MUL_HDA;
            uint8_t inv[256];
            for (int c = 0; c < 256; ++c)
                inv[c] = (uint8_t)(255 - (((255 - c) * opa8) >> 8));
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                {
                    const uint32_t s = texRow[cols[i]];
                    const uint32_t d = row[i];
                    uint32_t rgb =
                        (uint32_t)(((int)(d & 0xff) * inv[s & 0xff]) >> 8) |
                        ((uint32_t)(((int)((d >> 8) & 0xff) * inv[(s >> 8) & 0xff]) >> 8) << 8) |
                        ((uint32_t)(((int)((d >> 16) & 0xff) * inv[(s >> 16) & 0xff]) >> 8) << 16);
                    if (holdAlpha)
                        rgb |= (d & 0xff000000u);
                    row[i] = rgb;
                }
            }
            break;
        }
        case iTVPRenderBackend::BM_COPYCOLOR:
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                    row[i] = (row[i] & 0xff000000u) | (texRow[cols[i]] & 0x00ffffffu);
            }
            break;
        case iTVPRenderBackend::BM_COPYOPAQUE:
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                    row[i] = texRow[cols[i]] | 0xff000000u;
            }
            break;
        case iTVPRenderBackend::BM_COPYMASK:
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                    row[i] = (row[i] & 0x00ffffffu) | (texRow[cols[i]] & 0xff000000u);
            }
            break;
        case iTVPRenderBackend::BM_COPY:
        default:
            for (int py = y0; py < y1; py++)
            {
                const uint32_t* texRow = texData + (size_t)rowSy(py) * texW;
                uint32_t* row = dst + (size_t)py * width + x0;
                for (int i = 0; i < count; i++)
                    row[i] = texRow[cols[i]];
            }
            break;
    }
    currentTarget_->opaque = fillsOpaqueTarget;
}

} // namespace krkr

//---------------------------------------------------------------------------
// 静态注册：合并后端（窗口合成 + 2D 网格）一次性注册
// （无后端时由插件经 TVPGetRenderBackend 的软件兜底实例提供 2D 渲染）
//---------------------------------------------------------------------------
namespace
{
struct SWRenderBackendAutoRegister
{
    SWRenderBackendAutoRegister()
    {
        krkr::TVPRenderBackendDesc desc;
        desc.name = "software";
        desc.description = "Software renderer (SDL Renderer)";
        desc.probe = TVPSoftwareRenderBackendAvailable;
        desc.create = nullptr;
        krkr::TVPRegisterRenderBackend(desc);
    }
} gSWRenderBackendAutoRegister;
} // namespace
