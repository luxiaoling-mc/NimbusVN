#include "SWBlendCommon.h"

extern "C"
{
    extern unsigned char TVPOpacityOnOpacityTable[256 * 256];
    extern unsigned char TVPNegativeMulTable[256 * 256];
}

namespace tvpsw
{
uint16_t BlendTable[256 * 256 + 2];
static bool BlendTableReady = false;

void EnsureBlendTable()
{
    if (BlendTableReady)
        return;
    for (int i = 0; i < 256 * 256; i++)
    {
        BlendTable[i] =
            (uint16_t)(TVPOpacityOnOpacityTable[i] | (TVPNegativeMulTable[i] << 8));
    }
    BlendTable[256 * 256] = 0;
    BlendTable[256 * 256 + 1] = 0;
    BlendTableReady = true;
}

void StretchAlphaOnAlpha_d_c(uint32_t* dest, int len, const uint32_t* src, int srcstart,
                             int srcstep)
{
    for (int i = 0; i < len; i++)
    {
        uint32_t s = src[srcstart >> 16];
        srcstart += srcstep;
        *dest++ = AlphaOnAlphaPixel(s, *dest);
    }
}

void AffineAlphaOnAlpha_d_c(uint32_t* dest, int len, const uint32_t* src, int sx, int sy,
                            int stepx, int stepy, int srcpitch)
{
    for (int i = 0; i < len; i++)
    {
        uint32_t s =
            *((const uint32_t*)((const uint8_t*)src + (sy >> 16) * srcpitch) + (sx >> 16));
        sx += stepx;
        sy += stepy;
        *dest++ = AlphaOnAlphaPixel(s, *dest);
    }
}

AlphaOnAlphaStretchFn StretchAlphaOnAlpha_d = StretchAlphaOnAlpha_d_c;
AlphaOnAlphaAffineFn AffineAlphaOnAlpha_d = AffineAlphaOnAlpha_d_c;
} // namespace tvpsw
