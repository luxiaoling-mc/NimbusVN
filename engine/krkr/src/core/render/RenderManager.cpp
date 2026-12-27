#include "tjsCommHead.h"
#include "RenderManager.h"

#include "TVPMsg.h"
#include "LayerBitmap.h"
#include "TVPSystem.h"
#include "PlatformThread.h"
#include "TVPApplication.h"
#include "TVPEvent.h"
#include "TVPStorage.h"
#include "Platform.h"
#include "platform/Dialog.h"
#include <cmath>
#include <cstring>

// 速度慢到不能接受
namespace TVPImageUtils {

// Nearest-neighbor sampling at floating-point source coordinates.
inline uint32_t SampleNearest(const uint8_t* src, int srcW, int srcH, int srcPitch,
                              float sx, float sy)
{
    int ix = (int)(sx + 0.5f);
    int iy = (int)(sy + 0.5f);
    if (ix < 0) ix = 0;
    if (ix >= srcW) ix = srcW - 1;
    if (iy < 0) iy = 0;
    if (iy >= srcH) iy = srcH - 1;
    return *(const uint32_t*)(src + iy * srcPitch + ix * 4);
}

// Bilinear sampling at floating-point source coordinates.
inline uint32_t SampleBilinear(const uint8_t* src, int srcW, int srcH, int srcPitch,
                               float sx, float sy)
{
    int ix = (int)sx;
    int iy = (int)sy;
    if (ix < 0) ix = 0;
    if (ix >= srcW - 1) ix = srcW - 2;
    if (iy < 0) iy = 0;
    if (iy >= srcH - 1) iy = srcH - 2;
    float fx = sx - ix;
    float fy = sy - iy;
    float ifx = 1.0f - fx;
    float ify = 1.0f - fy;
    const uint8_t* p00 = src + iy * srcPitch + ix * 4;
    const uint8_t* p10 = p00 + 4;
    const uint8_t* p01 = p00 + srcPitch;
    const uint8_t* p11 = p01 + 4;
    uint8_t r = (uint8_t)(ifx * ify * p00[0] + fx * ify * p10[0] + ifx * fy * p01[0] + fx * fy * p11[0] + 0.5f);
    uint8_t g = (uint8_t)(ifx * ify * p00[1] + fx * ify * p10[1] + ifx * fy * p01[1] + fx * fy * p11[1] + 0.5f);
    uint8_t b = (uint8_t)(ifx * ify * p00[2] + fx * ify * p10[2] + ifx * fy * p01[2] + fx * fy * p11[2] + 0.5f);
    uint8_t a = (uint8_t)(ifx * ify * p00[3] + fx * ify * p10[3] + ifx * fy * p01[3] + fx * fy * p11[3] + 0.5f);
    return (uint32_t)a << 24 | (uint32_t)b << 16 | (uint32_t)g << 8 | r;
}

// Floating-point RGBA resize. Only used as the fallback for render methods
// that have no 16.16 fixed-point stretch kernel; the main stretch/affine
// paths sample through fixed-point stepping in InternalAffineQuadBlt.
inline void ResizeRGBA(const uint8_t* src, int srcW, int srcH, int srcPitch,
                       uint8_t* dst, int dstW, int dstH, int dstPitch,
                       int mode)
{
    for (int y = 0; y < dstH; ++y)
    {
        float srcYf = (float)y * srcH / dstH;
        uint8_t* dline = dst + y * dstPitch;
        for (int x = 0; x < dstW; ++x)
        {
            float srcXf = (float)x * srcW / dstW;
            uint32_t pixel = mode == 0 ? SampleNearest(src, srcW, srcH, srcPitch, srcXf, srcYf)
                                       : SampleBilinear(src, srcW, srcH, srcPitch, srcXf, srcYf);
            *(uint32_t*)dline = pixel;
            dline += 4;
        }
    }
}

// Box (area average) filter for RGBA images, via 2D prefix sums.
inline void BoxFilterRGBA(const uint8_t* src, int srcW, int srcH, int srcPitch,
                          uint8_t* dst, int dstW, int dstH, int dstPitch,
                          int kernelW, int kernelH)
{
    const int iw = srcW + 1;
    const int ih = srcH + 1;
    std::vector<uint32_t> integral(ih * iw * 4, 0);

    for (int y = 0; y < srcH; y++)
    {
        const uint8_t* row = src + y * srcPitch;
        uint32_t* int_row = integral.data() + (y + 1) * iw * 4;
        uint32_t* int_prev = integral.data() + y * iw * 4;
        uint32_t sum[4] = {0, 0, 0, 0};
        for (int x = 0; x < srcW; x++)
        {
            sum[0] += row[x * 4 + 0];
            sum[1] += row[x * 4 + 1];
            sum[2] += row[x * 4 + 2];
            sum[3] += row[x * 4 + 3];
            int_row[(x + 1) * 4 + 0] = int_prev[(x + 1) * 4 + 0] + sum[0];
            int_row[(x + 1) * 4 + 1] = int_prev[(x + 1) * 4 + 1] + sum[1];
            int_row[(x + 1) * 4 + 2] = int_prev[(x + 1) * 4 + 2] + sum[2];
            int_row[(x + 1) * 4 + 3] = int_prev[(x + 1) * 4 + 3] + sum[3];
        }
    }

    const int hk = kernelW / 2, vk = kernelH / 2;
    for (int y = 0; y < dstH; y++)
    {
        uint8_t* dst_row = dst + y * dstPitch;
        const int y1 = std::max(0, y - vk);
        const int y2 = std::min(srcH, y + vk + 1);
        for (int x = 0; x < dstW; x++)
        {
            const int x1 = std::max(0, x - hk);
            const int x2 = std::min(srcW, x + hk + 1);
            const int area = (x2 - x1) * (y2 - y1);
            const uint32_t* tl = integral.data() + y1 * iw * 4 + x1 * 4;
            const uint32_t* tr = integral.data() + y1 * iw * 4 + x2 * 4;
            const uint32_t* bl = integral.data() + y2 * iw * 4 + x1 * 4;
            const uint32_t* br = integral.data() + y2 * iw * 4 + x2 * 4;
            dst_row[x * 4 + 0] = (uint8_t)((br[0] - tr[0] - bl[0] + tl[0]) / area);
            dst_row[x * 4 + 1] = (uint8_t)((br[1] - tr[1] - bl[1] + tl[1]) / area);
            dst_row[x * 4 + 2] = (uint8_t)((br[2] - tr[2] - bl[2] + tl[2]) / area);
            dst_row[x * 4 + 3] = (uint8_t)((br[3] - tr[3] - bl[3] + tl[3]) / area);
        }
    }
}

// Perspective transform (3x3 homography, bottom-right = 1) from 4 point pairs.
//   dst_x = (a*src_x + b*src_y + c) / (g*src_x + h*src_y + 1)
//   dst_y = (d*src_x + e*src_y + f) / (g*src_x + h*src_y + 1)
inline bool GetPerspectiveTransform(const double* srcX, const double* srcY,
                                    const double* dstX, const double* dstY,
                                    double* mat8)
{
    double M[8][9];
    for (int i = 0; i < 4; ++i)
    {
        int r = i * 2;
        M[r][0] = srcX[i]; M[r][1] = srcY[i]; M[r][2] = 1.0;
        M[r][3] = 0.0;     M[r][4] = 0.0;     M[r][5] = 0.0;
        M[r][6] = -srcX[i] * dstX[i]; M[r][7] = -srcY[i] * dstX[i];
        M[r][8] = dstX[i];
        M[r + 1][0] = 0.0;     M[r + 1][1] = 0.0;     M[r + 1][2] = 0.0;
        M[r + 1][3] = srcX[i]; M[r + 1][4] = srcY[i]; M[r + 1][5] = 1.0;
        M[r + 1][6] = -srcX[i] * dstY[i]; M[r + 1][7] = -srcY[i] * dstY[i];
        M[r + 1][8] = dstY[i];
    }
    for (int col = 0; col < 8; ++col)
    {
        int maxRow = col;
        double maxVal = fabs(M[col][col]);
        for (int row = col + 1; row < 8; ++row)
        {
            double v = fabs(M[row][col]);
            if (v > maxVal)
            {
                maxVal = v;
                maxRow = row;
            }
        }
        if (maxVal < 1e-15)
            return false;
        if (maxRow != col)
        {
            for (int j = 0; j <= 8; ++j)
                std::swap(M[col][j], M[maxRow][j]);
        }
        for (int row = col + 1; row < 8; ++row)
        {
            double factor = M[row][col] / M[col][col];
            for (int j = col; j <= 8; ++j)
                M[row][j] -= factor * M[col][j];
        }
    }
    for (int row = 7; row >= 0; --row)
    {
        double sum = M[row][8];
        for (int j = row + 1; j < 8; ++j)
            sum -= M[row][j] * mat8[j];
        mat8[row] = sum / M[row][row];
    }
    return true;
}

// Inverse-mapped perspective warp for the general (non-parallelogram) quad
// fallback path. `mat8` maps source -> destination coordinates.
inline void WarpPerspectiveRGBA(const uint8_t* src, int srcW, int srcH, int srcPitch,
                                uint8_t* dst, int dstW, int dstH, int dstPitch,
                                const double* mat8, int mode)
{
    double a = mat8[0], b = mat8[1], c = mat8[2];
    double d = mat8[3], e = mat8[4], f = mat8[5];
    double g = mat8[6], h = mat8[7];
    double det = a * (e - f * h) - b * (d - f * g) + c * (d * h - e * g);
    if (fabs(det) < 1e-15)
    {
        memset(dst, 0, (size_t)dstPitch * dstH);
        return;
    }
    double invDet = 1.0 / det;
    double invA = (e - f * h) * invDet;
    double invB = (c * h - b) * invDet;
    double invC = (b * f - c * e) * invDet;
    double invD = (f * g - d) * invDet;
    double invE = (a - c * g) * invDet;
    double invF = (c * d - a * f) * invDet;
    double invG = (d * h - e * g) * invDet;
    double invH = (b * g - a * h) * invDet;
    double invI = (a * e - b * d) * invDet;

    for (int y = 0; y < dstH; ++y)
    {
        uint8_t* dline = dst + y * dstPitch;
        for (int x = 0; x < dstW; ++x)
        {
            double cx = x + 0.5;
            double cy = y + 0.5;
            double denom = invG * cx + invH * cy + invI;
            if (fabs(denom) < 1e-12)
            {
                *(uint32_t*)dline = 0;
                dline += 4;
                continue;
            }
            float sx = (float)((invA * cx + invB * cy + invC) / denom);
            float sy = (float)((invD * cx + invE * cy + invF) / denom);
            if (sx < 0.5f || sx >= srcW - 0.5f || sy < 0.5f || sy >= srcH - 0.5f)
            {
                *(uint32_t*)dline = 0;
                dline += 4;
                continue;
            }
            uint32_t pixel = mode == 0 ? SampleNearest(src, srcW, srcH, srcPitch, sx, sy)
                                       : SampleBilinear(src, srcW, srcH, srcPitch, sx, sy);
            *(uint32_t*)dline = pixel;
            dline += 4;
        }
    }
}

} // namespace TVPImageUtils

//---------------------------------------------------------------------------
// heap allocation functions for bitmap bits
//---------------------------------------------------------------------------
typedef uint32_t tTJSPointerSizedInteger;
// this must be a integer type that has the same size with the normal
// pointer ( void *)
//---------------------------------------------------------------------------
struct tTVPLayerBitmapMemoryRecord
{
    void* alloc_ptr;             // allocated pointer
    tjs_uint size;               // original bmp bits size, in bytes
    tjs_uint32 sentinel_backup1; // sentinel value 1
    tjs_uint32 sentinel_backup2; // sentinel value 2
};

static uint64_t _totalVMemSize = 0;

//---------------------------------------------------------------------------
static void* TVPAllocBitmapBits(tjs_uint size, tjs_uint width, tjs_uint height)
{
    if (size == 0)
        return nullptr;

#if defined(WIN32) && defined(CHECK_MEM_OVERRUN)
    {
        tjs_uint8* ptr;
        size += sizeof(tTVPLayerBitmapMemoryRecord);
        uint32_t pagesize = (size + 4095) & ~4095;
        ptr = (tjs_uint8*)malloc(pagesize + 8192);
        uint8_t* p = (uint8_t*)(((intptr_t)ptr + 4095) & ~4095);
        tTVPLayerBitmapMemoryRecord* hdr = (tTVPLayerBitmapMemoryRecord*)(p + pagesize - size);
        DWORD old;
        VirtualProtect(p + pagesize, 4096, PAGE_NOACCESS, &old);
        hdr->alloc_ptr = ptr;
        hdr->size = size;
        return hdr + 1;
    }
#endif

    tjs_uint8 *ptrorg, *ptr;
    tjs_uint allocbytes = 16 + size + sizeof(tTVPLayerBitmapMemoryRecord) + sizeof(tjs_uint32) * 2;
    TVPCheckMemory();
    ptr = ptrorg = (tjs_uint8*)malloc(allocbytes);
    if (!ptr)
        TVPThrowExceptionMessage(TVPCannotAllocateBitmapBits, TJS_N("at TVPAllocBitmapBits"),
                                 ttstr((tjs_int)allocbytes) + TJS_N("(") + ttstr((int)width) +
                                     TJS_N("x") + ttstr((int)height) + TJS_N(")"));
    // align to a paragraph ( 16-bytes )
    ptr += 16 + sizeof(tTVPLayerBitmapMemoryRecord);
    *reinterpret_cast<tTJSPointerSizedInteger*>(&ptr) >>= 4;
    *reinterpret_cast<tTJSPointerSizedInteger*>(&ptr) <<= 4;

    tTVPLayerBitmapMemoryRecord* record =
        (tTVPLayerBitmapMemoryRecord*)(ptr - sizeof(tTVPLayerBitmapMemoryRecord) -
                                       sizeof(tjs_uint32));

    // fill memory allocation record
    record->alloc_ptr = (void*)ptrorg;
    record->size = size;
    record->sentinel_backup1 = rand() + (rand() << 16);
    record->sentinel_backup2 = rand() + (rand() << 16);

    // set sentinel
    *(tjs_uint32*)(ptr - sizeof(tjs_uint32)) = ~record->sentinel_backup1;
    *(tjs_uint32*)(ptr + size) = ~record->sentinel_backup2;
    // Stored sentinels are nagated, to avoid that the sentinel
    // backups in tTVPLayerBitmapMemoryRecord becomes the same value
    // as the sentinels. This trick will make the detection of the
    // memory corruption easier. Because on some occasions, running
    // memory writing will write the same values at first sentinel and
    // the tTVPLayerBitmapMemoryRecord.

    // return buffer pointer
    return ptr;
}
//---------------------------------------------------------------------------
static void TVPFreeBitmapBits(void* ptr)
{
    if (ptr)
    {
        // get memory allocation record pointer
        tjs_uint8* bptr = (tjs_uint8*)ptr;
        tTVPLayerBitmapMemoryRecord* record =
            (tTVPLayerBitmapMemoryRecord*)(bptr - sizeof(tTVPLayerBitmapMemoryRecord) -
                                           sizeof(tjs_uint32));

        // check sentinel
        if (~(*(tjs_uint32*)(bptr - sizeof(tjs_uint32))) != record->sentinel_backup1)
            TVPThrowExceptionMessage(TJS_N("Layer bitmap: Buffer underrun detected. Check your "
                                           "drawing code!"));
        if (~(*(tjs_uint32*)(bptr + record->size)) != record->sentinel_backup2)
            TVPThrowExceptionMessage(TJS_N("Layer bitmap: Buffer overrun detected. Check your "
                                           "drawing code!"));

        free(record->alloc_ptr);
    }
}
//---------------------------------------------------------------------------

static std::vector<iTVPTexture2D*> _toDeleteTextures;

void iTVPTexture2D::RecycleProcess()
{
    for (iTVPTexture2D* tex : _toDeleteTextures)
    {
        delete tex;
    }
    _toDeleteTextures.clear();
}
static tTVPAtExit TVPReleaseTexture2D(TVP_ATEXIT_PRI_RELEASE + 500, iTVPTexture2D::RecycleProcess);

void iTVPTexture2D::Release()
{
    if (RefCount == 1)
        _toDeleteTextures.push_back(this);
    else
        --RefCount;
}

class iTVPSoftwareTexture2D : public iTVPTexture2D
{
public:
    iTVPSoftwareTexture2D(tjs_int w, tjs_int h) : iTVPTexture2D(w, h) {}
    virtual size_t GetBitmapSize() = 0;
};

class tTVPSoftwareTexture2D_static : public iTVPSoftwareTexture2D
{
public:
    tjs_int Pitch;
    TVPTextureFormat::e Format;
    tjs_uint8* BmpData; // pointer to bitmap bits
    tTVPSoftwareTexture2D_static(
        const void* pixel, int pitch, unsigned int w, unsigned int h, TVPTextureFormat::e format)
      : iTVPSoftwareTexture2D(w, h),
        Format(format),
        BmpData((tjs_uint8*)pixel),
        Pitch(pitch)
    {
    }
    virtual ~tTVPSoftwareTexture2D_static() {}
    virtual void Update(const void* pixel,
                        TVPTextureFormat::e format,
                        int pitch,
                        const tTVPRect& rc) override
    {
        assert(rc.left == 0 && rc.top == 0 && Format == format);
        Pitch = pitch;
        BmpData = (tjs_uint8*)pixel;
        Width = rc.get_width();
        Height = rc.get_height();
    }
    virtual bool IsStatic() override { return true; }
    virtual bool IsOpaque() override { return false; }
    virtual TVPTextureFormat::e GetFormat() const override { return Format; }
    virtual void SetPoint(int x, int y, tjs_uint32 clr) override
    {
        assert(false);
        // nothing to do
    }
    virtual uint32_t GetPoint(int x, int y) override
    {
        if (Format == TVPTextureFormat::RGBA)
            return *((const uint32_t*)(BmpData + Pitch * y) + x); // 32bpp
        else if (Format == TVPTextureFormat::Gray)
            return *((const tjs_uint8*)(BmpData + Pitch * y) + x); // 8bpp
        return 0;
    }
    virtual const void* GetScanLineForRead(tjs_uint l) override { return BmpData + Pitch * l; }
    virtual tjs_int GetPitch() const override { return Pitch; }

    virtual bool GetTextureData(void* picData, tjs_int& pic_pitch) override
    {
        void** p = (void**)picData;
        *p = BmpData;
        pic_pitch = Pitch;
        return false;
    }

    virtual size_t GetBitmapSize() override
    {
        return Pitch * Height * (Format == TVPTextureFormat::RGBA ? 4 : 1);
    }
};

#define EMPTY_LINE_BYTES 8192
static const tjs_uint8 __empty_line[EMPTY_LINE_BYTES + 32] = {}; // at most 2048 pixels per line
static const tjs_uint8* _empty_line = (const tjs_uint8*)(((intptr_t)(&__empty_line) + 15) & ~15);

class tTVPSoftwareTexture2D_compress : public tTVPSoftwareTexture2D_static,
                                       public tTVPContinuousEventCallbackIntf
{
protected:
    tjs_int PixelFrameLife = 0;

    tTVPSoftwareTexture2D_compress(int pitch,
                                   unsigned int w,
                                   unsigned int h,
                                   TVPTextureFormat::e format)
      : tTVPSoftwareTexture2D_static(nullptr, pitch, w, h, format)
    {
    }

    ~tTVPSoftwareTexture2D_compress()
    {
        if (BmpData)
        {
            TVPFreeBitmapBits(BmpData);
            BmpData = nullptr;
            TVPRemoveContinuousEventHook(this);
        }
    }

    static bool all_of_zero(const tjs_uint8* p, int n)
    {
        while (--n > 0 && !p[n])
            ;
        return n < 0;
    }

    // return filled lines
    virtual tjs_uint DecompressLineData(tjs_uint line, tjs_uint8* buf) = 0;

public:
    virtual const void* GetPixelData() override
    {
        if (!BmpData)
        {
            BmpData = (tjs_uint8*)TVPAllocBitmapBits(Pitch * Height, Width, Height);
            tjs_uint8* dst = BmpData;
            tjs_int w = Width * (GetFormat() == TVPTextureFormat::RGBA ? sizeof(tjs_uint32)
                                                                       : sizeof(tjs_uint8));
            tjs_uint8* dstend = dst + Pitch * Height;
            tjs_uint line = 0;
            while (dst < dstend)
            {
                tjs_uint decodedLines = DecompressLineData(line, dst);
                dst += decodedLines * Pitch;
                line += decodedLines;
            }
        }
        if (PixelFrameLife == 0)
            TVPAddContinuousEventHook(this);
        PixelFrameLife = 3; // free pixel if not used in next 3 frames
        return BmpData;
    }

    virtual void OnContinuousCallback(tjs_uint64 tick) override
    {
        if (--PixelFrameLife)
            return;
        if (BmpData)
        {
            TVPFreeBitmapBits(BmpData);
            BmpData = nullptr;
        }
        PixelFrameLife = 0;
        TVPRemoveContinuousEventHook(this);
    }

    virtual uint32_t GetPoint(int x, int y) override
    {
        GetPixelData();
        if (Format == TVPTextureFormat::RGBA)
            return *((const tjs_uint32*)(BmpData + y * Pitch) + x); // 32bpp
        else if (Format == TVPTextureFormat::Gray)
            return *((const tjs_uint8*)(BmpData + y * Pitch) + x); // 8bpp
        return 0;
    }

    virtual const void* GetScanLineForRead(tjs_uint l) override
    {
        GetPixelData();
        return BmpData + l * Pitch;
    }

    virtual void* GetScanLineForWrite(tjs_uint l) override
    {
        assert(0);
        return nullptr;
    }

    virtual void Update(const void* pixel,
                        TVPTextureFormat::e format,
                        int pitch,
                        const tTVPRect& rc) override
    {
        assert(0);
    }

    virtual bool GetTextureData(void* picData, tjs_int& pic_pitch) override
    {
        GetPixelData();
        void** p = (void**)picData;
        *p = BmpData;
        pic_pitch = Pitch;
        return false;
    }
};

class tTVPSoftwareTexture2D : public tTVPSoftwareTexture2D_static
{
    tTVPSoftwareTexture2D(tTVPBitmap* bmp)
      : tTVPSoftwareTexture2D_static(bmp->GetBits(),
                                     bmp->GetPitch(),
                                     bmp->GetWidth(),
                                     bmp->GetHeight(),
                                     bmp->GetBPP() == 8 ? TVPTextureFormat::Gray
                                                        : TVPTextureFormat::RGBA)
    {
        Bitmap = bmp;
        /*if (Bitmap)*/ Bitmap->AddRef();
        _totalVMemSize += Pitch * Height;
    }

public:
    tTVPBitmap* Bitmap;
    tTVPSoftwareTexture2D(
        const void* pixel, int pitch, unsigned int w, unsigned int h, TVPTextureFormat::e format)
      : tTVPSoftwareTexture2D_static(pixel, pitch, w, h, format)
    {
        int BPP;
        switch ((Format = format))
        {
            case TVPTextureFormat::Gray:
                BPP = 8;
                break;
            case TVPTextureFormat::RGB:
            case TVPTextureFormat::RGBA:
                BPP = 32;
                break;
            default:
                TVPThrowExceptionMessage(TJS_N("unsupported texture format %1"),
                                         TJSIntegerToString((int)format));
                break;
        }
        Bitmap = new tTVPBitmap(w, h, BPP);
        Pitch = Bitmap->GetPitch();
        BmpData = (tjs_uint8*)Bitmap->GetBits();

        _totalVMemSize += Pitch * Height;
    }

    static iTVPTexture2D* CreateFromBitmap(tTVPBitmap* bmp)
    {
        return new tTVPSoftwareTexture2D(bmp);
    }

    static iTVPTexture2D* Create(tTVPBitmap* bmp,
                                 const void* pixel,
                                 int pitch,
                                 unsigned int w,
                                 unsigned int h,
                                 TVPTextureFormat::e format)
    {
        if (bmp)
            return new tTVPSoftwareTexture2D(bmp);
        return new tTVPSoftwareTexture2D_static(pixel, pitch, w, h, format);
    }

    tTVPSoftwareTexture2D(iTVPTexture2D* tex, unsigned int w, unsigned int h)
      : tTVPSoftwareTexture2D_static(nullptr, 0, w, h, tex->GetFormat())
    {
        int BPP;
        switch (Format)
        {
            case TVPTextureFormat::Gray:
                BPP = 8;
                break;
            case TVPTextureFormat::RGB:
            case TVPTextureFormat::RGBA:
                BPP = 32;
                break;
            default:
                TVPThrowExceptionMessage(TJS_N("unsupported texture format %1"),
                                         TJSIntegerToString((int)tex->GetFormat()));
                break;
        }
        Bitmap = new tTVPBitmap(w, h, BPP);
        if (tex)
        {
            int pitch =
#ifdef _DEBUG
                0;
#else
                tex->GetPitch();
#endif
            if (pitch)
            {
                Update(tex->GetScanLineForRead(0), tex->GetFormat(), pitch,
                       tTVPRect(0, 0, tex->GetWidth(), tex->GetHeight()));
            }
            else
            {
                h = std::min(h, tex->GetHeight());
                w = std::min(w, tex->GetWidth());
                tjs_uint8* dst = (tjs_uint8*)Bitmap->GetScanLine(0);
                int dpitch = Bitmap->GetPitch();
                pitch = w * (BPP / 8);
                for (unsigned int i = 0; i < h; ++i, dst += dpitch)
                {
                    tjs_uint8* src = (tjs_uint8*)tex->GetScanLineForRead(i);
                    memcpy(dst, src, pitch);
                }
            }
        }
        Pitch = Bitmap->GetPitch();
        BmpData = (tjs_uint8*)Bitmap->GetBits();
        _totalVMemSize += Pitch * Height;
    }
    ~tTVPSoftwareTexture2D()
    {
        _totalVMemSize -= Pitch * Height;
        if (Bitmap)
            Bitmap->Release();
    }
    virtual void Update(const void* pixel,
                        TVPTextureFormat::e format,
                        int pitch,
                        const tTVPRect& rc)
    {
        assert(rc.left == 0);
        unsigned char* src = (unsigned char*)pixel;
        tjs_uint8* dst = (tjs_uint8*)Bitmap->GetScanLine(rc.top);
        int dstPitch = Bitmap->GetPitch();
        int h = std::min(rc.get_height(), (int)Bitmap->GetHeight()) - rc.top;
        int w = rc.get_width();
        if (w == Bitmap->GetWidth() && pitch == dstPitch)
            memcpy(dst, src, pitch * h);
        else if (format == TVPTextureFormat::RGB)
        {
            for (int y = 0; y < h; ++y)
            {
                TVPConvert24BitTo32Bit((tjs_uint32*)dst, src, w);
                dst += dstPitch;
                src += pitch;
            }
        }
        else
        {
            int linesize = std::min(pitch, dstPitch);
            for (int y = 0; y < h; ++y)
            {
                memcpy(dst, src, linesize);
                dst += dstPitch;
                src += pitch;
            }
        }
        Bitmap->IsOpaque = false;
    }

    virtual uint32_t GetPoint(int x, int y)
    {
        if (Bitmap->Is32bit())
            return *((const tjs_uint32*)Bitmap->GetScanLine(y) + x); // 32bpp
        else
            return *((const tjs_uint8*)Bitmap->GetScanLine(y) + x); // 8bpp
    }

    virtual void SetPoint(int x, int y, uint32_t clr)
    {
        if (Bitmap->Is32bit())
            *((tjs_uint32*)Bitmap->GetScanLine(y) + x) = clr; // 32bpp
        else
            *((tjs_uint8*)Bitmap->GetScanLine(y) + x) = (tjs_uint8)clr; // 8bpp
        Bitmap->IsOpaque = false;
    }
    virtual bool IsStatic() { return false; }
    virtual bool IsOpaque() { return Bitmap->IsOpaque; }
    virtual void* GetScanLineForWrite(tjs_uint l)
    {
        Bitmap->IsOpaque = false;
        return (void*)GetScanLineForRead(l);
    }
};

class tTVPRenderMethod_Software : public iTVPRenderMethod
{
public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule) = 0;
};

template<typename TSrc,
         typename TDst,
         void (*&FuncWithOpa)(TDst*, const TSrc*, tjs_int, tjs_uint32, tjs_int),
         void (*&FuncWithoutOpa)(TDst*, const TSrc*, tjs_int, tjs_uint32)>
class tTVPRenderMethod_ColorOpacity : public tTVPRenderMethod_Software
{
public:
    int opa;
    tjs_uint32 color;

    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return 0;
        else if (!strcmp(name, "color"))
            return 1;
        else
            return -1;
    }

    virtual void SetParameterOpa(int id, int v) { opa = v; }
    virtual void SetParameterColor4B(int id, unsigned int v) { color = v; }
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        assert(_tar == _dst && rctar == rcdst);
        int h = rcsrc.get_height(), w = rcsrc.get_width();
        assert(h == rcdst.get_height() && w == rcdst.get_width());
        if (opa == 255)
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                FuncWithoutOpa((TDst*)_dst->GetScanLineForWrite(rcdst.top + y) + rcdst.left,
                               (const TSrc*)_src->GetScanLineForRead(rcsrc.top + y) + rcsrc.left, w,
                               color);
            }
        }
        else
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                FuncWithOpa((TDst*)_dst->GetScanLineForWrite(rcdst.top + y) + rcdst.left,
                            (const TSrc*)_src->GetScanLineForRead(rcsrc.top + y) + rcsrc.left, w,
                            color, opa);
            }
        }
    }
};

class tTVPRenderMethod_RemoveOpacity : public tTVPRenderMethod_Software
{
public:
    int opa;
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return 0;
        else
            return -1;
    }

    virtual void SetParameterOpa(int id, int v) { opa = v; }
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        assert(_tar == _dst && rctar == rcdst);
        int h = rcsrc.get_height(), w = rcsrc.get_width();
        assert(h == rcdst.get_height() && w == rcdst.get_width());
        if (opa == 255)
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                tjs_uint8* src = (tjs_uint8*)_src->GetScanLineForRead(rcsrc.top + y) + rcsrc.left;
                tjs_uint32* dst =
                    (tjs_uint32*)_dst->GetScanLineForWrite(rcdst.top + y) + rcdst.left;
                TVPRemoveOpacity(dst, src, w);
            }
        }
        else
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                tjs_uint8* src = (tjs_uint8*)_src->GetScanLineForRead(rcsrc.top + y) + rcsrc.left;
                tjs_uint32* dst =
                    (tjs_uint32*)_dst->GetScanLineForWrite(rcdst.top + y) + rcdst.left;
                TVPRemoveOpacity_o(dst, src, w, opa);
            }
        }
    }
};

static tjs_int GetAdaptiveThreadNum(tjs_int pixelNum, float factor)
{
    if (pixelNum >= factor * 500)
        return TVPGetThreadNum();
    else
        return 1;
}

class tTVPRenderMethod_FillARGB : public tTVPRenderMethod_Software
{

    struct PartialFillParam
    {
        tjs_uint8* dest;
        tjs_int w;
        tjs_int h;
        tjs_int pitch;
        bool is32bpp;
    };

public:
    tjs_uint32 clr;
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "color"))
            return 0;
        return -1;
    }
    virtual void SetParameterColor4B(int id, tjs_uint32 v) { clr = v; }

    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rect,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tjs_int pitch = _tar->GetPitch();
        bool is32bpp = _tar->GetFormat() == TVPTextureFormat::RGBA;
        tjs_uint8* dest =
            (tjs_uint8*)_tar->GetScanLineForWrite(rect.top) + rect.left * (is32bpp ? 4 : 1);
        tjs_int h = rect.bottom - rect.top;
        tjs_int w = rect.right - rect.left;

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, 150);
        TVPExecThreadTask(taskNum,
                          [&](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              PartialFillParam _param;
                              PartialFillParam* param = &_param;
                              param->dest = dest + y0 * pitch;
                              param->pitch = pitch;
                              param->w = w;
                              param->h = y1 - y0;
                              param->is32bpp = is32bpp;
                              PartialFill(param);
                          });
    }

    void PartialFill(const PartialFillParam* param)
    {
        if (param->is32bpp)
        {
            // 32bpp
            tjs_int pitch = param->pitch;
            tjs_uint8* sc = param->dest;
            tjs_int height = param->h;
            tjs_int width = param->w;

            // don't use no cache version. (for test reason)
            {
                while (height--)
                {
                    TVPFillARGB((tjs_uint32*)sc, width, clr);
                    sc += pitch;
                }
            }
        }
        else
        {
            // 8bpp
            tjs_int pitch = param->pitch;
            tjs_uint8* sc = param->dest;
            tjs_int height = param->h;
            tjs_int width = param->w;

            while (height--)
            {
                memset((tjs_uint8*)sc, clr, width);
                sc += pitch;
            }
        }
    }
};

template<typename TDst, typename TParam, int THREAD_FACTOR, void (*&Func)(TDst*, tjs_int, TParam)>
class tTVPRenderMethod_Fill : public tTVPRenderMethod_Software
{
    struct PartialFillParam
    {
        tjs_uint8* dest;
        tjs_int w, h;
        tjs_int pitch;
    };

protected:
    TParam param;

    void SetParamValue(const TParam& val) { param = val; }

public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rect,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule) override
    {
        tjs_int pitch = _tar->GetPitch();
        tjs_uint8* dest =
            (tjs_uint8*)_tar->GetScanLineForWrite(rect.top) + rect.left * sizeof(TDst);
        tjs_int h = rect.bottom - rect.top;
        tjs_int w = rect.right - rect.left;

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, THREAD_FACTOR);
        TVPExecThreadTask(taskNum,
                          [=](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              PartialFillParam _param;
                              PartialFillParam* p = &_param;
                              p->dest = dest + pitch * y0;
                              p->pitch = pitch;
                              p->h = y1 - y0;
                              p->w = w;
                              this->PartialFill(p);
                          });
    }

    void PartialFill(const PartialFillParam* p)
    {
        // 32bpp
        tjs_int pitch = p->pitch;
        tjs_uint8* sc = p->dest;
        tjs_int width = p->w;
        tjs_int height = p->h;

        while (height--)
        {
            Func((TDst*)sc, width, param);
            sc += pitch;
        }
    }
};

template<typename TDst, int THREAD_FACTOR, void (*&Func)(TDst*, tjs_int, tjs_uint32)>
class tTVPRenderMethod_FillWithColor
  : public tTVPRenderMethod_Fill<TDst, tjs_uint32, THREAD_FACTOR, Func>
{
    typedef tTVPRenderMethod_Fill<TDst, tjs_uint32, THREAD_FACTOR, Func> inherit;
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "color"))
            return 0;
        return -1;
    }
    virtual void SetParameterColor4B(int id, unsigned int v) { inherit::SetParamValue(v); }
};

template<typename TDst, int THREAD_FACTOR, typename TPix, void (*&Func)(TDst*, tjs_int, TPix)>
class tTVPRenderMethod_FillWithOpacity
  : public tTVPRenderMethod_Fill<TDst, TPix, THREAD_FACTOR, Func>
{
    typedef tTVPRenderMethod_Fill<TDst, TPix, THREAD_FACTOR, Func> inherit;
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return 0;
        return -1;
    }
    virtual void SetParameterOpa(int id, int v) { inherit::SetParamValue(v); }
};

template<typename TDst, int THREAD_FACTOR, void (*&Func)(TDst*, tjs_int, tjs_uint32, tjs_int)>
class tTVPRenderMethod_FillWithColorOpa : public tTVPRenderMethod_Software
{
    struct PartialFillParam
    {
        tjs_uint8* dest;
        tjs_int w, h;
        tjs_int pitch;
    };
    tjs_uint32 clr;
    tjs_int opa;

public:
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "color"))
            return 0;
        if (!strcmp(name, "opacity"))
            return 1;
        return -1;
    }
    virtual void SetParameterColor4B(int id, unsigned int v) { clr = v; }
    virtual void SetParameterOpa(int id, int v) { opa = v; }

    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rect,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tjs_int pitch = _tar->GetPitch();
        tjs_uint8* dest =
            (tjs_uint8*)_tar->GetScanLineForWrite(rect.top) + rect.left * sizeof(TDst);
        tjs_int h = rect.bottom - rect.top;
        tjs_int w = rect.right - rect.left;

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, THREAD_FACTOR);
        TVPExecThreadTask(taskNum,
                          [&](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              PartialFillParam _param;
                              PartialFillParam* param = &_param;
                              param->dest = dest + pitch * y0;
                              param->pitch = pitch;
                              param->h = y1 - y0;
                              param->w = w;
                              this->PartialFill(param);
                          });
    }

    void PartialFill(const PartialFillParam* param)
    {
        tjs_int pitch = param->pitch;
        tjs_uint8* sc = param->dest;
        tjs_int width = param->w;
        tjs_int height = param->h;

        while (height--)
        {
            Func((TDst*)sc, width, clr, opa);
            sc += pitch;
        }
    }
};

template<typename TDst, typename TSrc, int THREAD_FACTOR, void (*&Func)(TDst*, TSrc*, tjs_int)>
class tTVPRenderMethod_Copy : public tTVPRenderMethod_Software
{
public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tjs_int h = rcsrc.bottom - rcsrc.top;
        tjs_int w = rcsrc.right - rcsrc.left;
        assert(w == rctar.get_width() && h == rctar.get_height());
        bool backwardCopy = (_tar == _src && rctar.top > rcsrc.top);

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, THREAD_FACTOR);
        TVPExecThreadTask(taskNum,
                          [=](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              this->PartialCopy(_tar, rctar.left, rctar.top + y0, _src, rcsrc.left,
                                                rcsrc.top + y0, w, y1 - y0, backwardCopy);
                          });
    }

    virtual void PartialCopy(iTVPTexture2D* dst,
                             tjs_int dx,
                             tjs_int dy,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             tjs_int w,
                             tjs_int h,
                             bool backwardCopy)
    {
        // 32bpp
        if (backwardCopy)
        {
            for (tjs_int y = h - 1; y >= 0; --y)
            {
                Func(((TDst*)dst->GetScanLineForWrite(dy + y)) + dx,
                     ((const TSrc*)src->GetScanLineForRead(sy + y)) + sx, w);
            }
        }
        else
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                Func(((TDst*)dst->GetScanLineForWrite(dy + y)) + dx,
                     ((const TSrc*)src->GetScanLineForRead(sy + y)) + sx, w);
            }
        }
    }
};

class tTVPRenderMethod_DirectCopy : public tTVPRenderMethod_Software
{
public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        if (!_tar || !_dst || !_src)
            return;
        if (!_tar->GetPixelData() || !_src->GetPixelData())
            return;
        int pixelsize =
            _tar->GetFormat() == TVPTextureFormat::Gray ? sizeof(tjs_uint8) : sizeof(tjs_uint32);
        if (rcsrc.top > rcsrc.bottom)
        {
            // for UDFlip
            tjs_int w = rctar.get_width(), h = rctar.get_height();
            assert(rcsrc.get_width() == w && rcsrc.get_height() == -h);
            tjs_int wbytes = w * pixelsize;
            if (w <= 0 || h <= 0 || wbytes <= 0)
                return;
            if (pixelsize == 1)
            { // 8bit
                for (int y = 0; y < h; ++y)
                {
                    memcpy((tjs_uint8*)_dst->GetScanLineForWrite(rctar.top + y) + rctar.left,
                           (const tjs_uint8*)_src->GetScanLineForRead(rcsrc.top - y - 1) +
                               rcsrc.left,
                           wbytes);
                }
            }
            else
            { // 32bit
                for (int y = 0; y < h; ++y)
                {
                    memcpy((tjs_uint32*)_dst->GetScanLineForWrite(rctar.top + y) + rctar.left,
                           (const tjs_uint32*)_src->GetScanLineForRead(rcsrc.top - y - 1) +
                               rcsrc.left,
                           wbytes);
                }
            }
        }
        else if (rcsrc.left > rcsrc.right)
        {
            // for LRFlip
            tjs_int w = rctar.get_width(), h = rctar.get_height();
            assert(rcsrc.get_width() == -w && rcsrc.get_height() == h);
            tjs_int wbytes = w * pixelsize;
            if (w <= 0 || h <= 0 || wbytes <= 0)
                return;
            tjs_int srcright = rcsrc.right - 1;
            if (pixelsize == 4)
            { // 32bpp
                for (int y = 0; y < h; ++y)
                {
                    tjs_uint32* dst =
                        (tjs_uint32*)_dst->GetScanLineForWrite(rctar.top + y) + rctar.left;
                    const tjs_uint32* src =
                        (const tjs_uint32*)_src->GetScanLineForRead(rcsrc.top + y) + srcright;
                    memcpy(dst, src, wbytes);
                    TVPReverse32(dst, w);
                }
            }
            else
            { // 8bpp
                for (int y = 0; y < h; ++y)
                {
                    tjs_uint8* dst =
                        (tjs_uint8*)_dst->GetScanLineForWrite(rctar.top + y) + rctar.left;
                    const tjs_uint8* src =
                        (const tjs_uint8*)_src->GetScanLineForRead(rcsrc.top + y) + srcright;
                    memcpy(dst, src, wbytes);
                    TVPReverse8(dst, w);
                }
            }
        }
        else
        {
            tjs_int h = rcsrc.bottom - rcsrc.top;
            tjs_int w = rcsrc.right - rcsrc.left;
            assert(w == rctar.get_width() && h == rctar.get_height());
            if (w <= 0 || h <= 0)
                return;
            bool backwardCopy = (_tar == _src && rctar.top > rcsrc.top);

            tjs_int taskNum = _src == _tar ? 1 : GetAdaptiveThreadNum(w * h, 66);
            TVPExecThreadTask(taskNum,
                              [=](int i)
                              {
                                  tjs_int y0 = h * i / taskNum;
                                  tjs_int y1 = h * (i + 1) / taskNum;
                                  this->PartialCopy(_tar, rctar.left, rctar.top + y0, _src,
                                                    rcsrc.left, rcsrc.top + y0, w, y1 - y0,
                                                    backwardCopy, pixelsize);
                              });
        }
    }

    void PartialCopy(iTVPTexture2D* dst,
                     tjs_int dx,
                     tjs_int dy,
                     iTVPTexture2D* src,
                     tjs_int sx,
                     tjs_int sy,
                     tjs_int w,
                     tjs_int h,
                     bool backwardCopy,
                     int pixelsize)
    {
        if (pixelsize == sizeof(tjs_uint8))
        {
            // 8bpp
            if (backwardCopy)
            {
                for (tjs_int y = h - 1; y >= 0; --y)
                {
                    memmove((tjs_uint8*)dst->GetScanLineForWrite(dy + y) + dx,
                            (const tjs_uint8*)src->GetScanLineForRead(sy + y) + sx, w);
                }
            }
            else
            {
                for (tjs_int y = 0; y < h; ++y)
                {
                    memmove((tjs_uint8*)dst->GetScanLineForWrite(dy + y) + dx,
                            (const tjs_uint8*)src->GetScanLineForRead(sy + y) + sx, w);
                }
            }
            return;
        }
        // 32bpp
        w *= sizeof(tjs_uint32);
        if (backwardCopy)
        {
            for (tjs_int y = h - 1; y >= 0; --y)
            {
                memmove(((tjs_uint32*)dst->GetScanLineForWrite(dy + y)) + dx,
                        ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w);
            }
        }
        else
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                memmove(((tjs_uint32*)dst->GetScanLineForWrite(dy + y)) + dx,
                        ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w);
            }
        }
    }
};

class tTVPRenderMethod_DoGrayScale : public tTVPRenderMethod_DirectCopy
{
public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tTVPRenderMethod_DirectCopy::DoRender(_tar, rctar, _dst, rcdst, _src, rcsrc, rule, rcrule);
        tjs_int pitch = _tar->GetPitch();
        tjs_uint8* line =
            (tjs_uint8*)_tar->GetScanLineForWrite(rctar.top) + rctar.left * sizeof(tjs_uint32);
        tjs_int h = rctar.bottom - rctar.top;
        tjs_int w = rctar.right - rctar.left;
        while (h--)
        {
            TVPDoGrayScale((tjs_uint32*)line, w);
            line += pitch;
        }
    }
};

template<typename TPix, int THREAD_FACTOR>
class tTVPRenderMethod_BaseBlt : public tTVPRenderMethod_Software
{
public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tjs_int h = rcsrc.bottom - rcsrc.top;
        tjs_int w = rcsrc.right - rcsrc.left;
        assert(_tar == _dst && rctar == rcdst);
        assert(w == rctar.get_width() && h == rctar.get_height());

        tjs_int sx = rcsrc.left, dx = rctar.left, sy = rcsrc.top, dy = rctar.top;

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, THREAD_FACTOR);
        TVPExecThreadTask(taskNum,
                          [this, _src, _tar, sx, sy, dx, dy, w, h, taskNum](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              this->PartialFill(_tar, _src, sx, sy + y0, dx, dy + y0, w, y1 - y0);
                          });
    }

    virtual void PartialFill(iTVPTexture2D* dst,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             tjs_int dx,
                             tjs_int dy,
                             tjs_int w,
                             tjs_int h) = 0;
};

template<int THREAD_FACTOR, void (*&Func)(tjs_uint32*, const tjs_uint32*, tjs_int)>
class tTVPRenderMethod_Blt : public tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR>
{
    typedef tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR> inherit;
    virtual void PartialFill(iTVPTexture2D* dst,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             tjs_int dx,
                             tjs_int dy,
                             tjs_int w,
                             tjs_int h) override
    {
        for (tjs_int y = 0; y < h; ++y)
        {
            Func(((tjs_uint32*)dst->GetScanLineForWrite(dy + y)) + dx,
                 ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w);
        }
    }
};

template<int THREAD_FACTOR,
         void (*&Func)(tjs_uint32*, const tjs_uint32*, const tjs_uint32*, tjs_int, tjs_int)>
class tTVPRenderMethod_TransBlt : public tTVPRenderMethod_Software
{
protected:
    tjs_int tpitch, spitch, dpitch;
    tjs_int opa;

    const int ParameterIDBegin = 0;
    const int ParameterIDEnd = ParameterIDBegin + 1;

public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tjs_int h = rcsrc.bottom - rcsrc.top;
        tjs_int w = rcsrc.right - rcsrc.left;
        assert(w == rcdst.get_width() && h == rcdst.get_height());
        assert(w == rctar.get_width() && h == rctar.get_height());

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, THREAD_FACTOR);
        TVPExecThreadTask(taskNum,
                          [&](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              this->PartialProc(_tar, rctar.left, rctar.top + y0, _src, rcsrc.left,
                                                rcsrc.top + y0, _dst, rcdst.left, rcdst.top + y0, w,
                                                y1 - y0);
                          });
    }
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return ParameterIDBegin;
        return -1;
    }
    virtual void SetParameterOpa(int id, int v) { opa = v; }

    virtual void PartialProc(iTVPTexture2D* tar,
                             tjs_int tx,
                             tjs_int ty,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             iTVPTexture2D* dst,
                             tjs_int dx,
                             tjs_int dy,
                             tjs_int w,
                             tjs_int h)
    {
        for (tjs_int y = 0; y < h; ++y)
        {
            Func(((tjs_uint32*)tar->GetScanLineForWrite(ty + y)) + tx,
                 ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx,
                 ((const tjs_uint32*)dst->GetScanLineForRead(dy + y)) + dx, w, opa);
        }
    }
};

template<int THREAD_FACTOR,
         void (*&FuncInitTable)(tjs_uint32*, tjs_int, tjs_int),
         void (*&Func)(tjs_uint32*,
                       const tjs_uint32*,
                       const tjs_uint32*,
                       const tjs_uint8*,
                       const tjs_uint32*,
                       tjs_int),
         void (*&FuncSwitch)(tjs_uint32*,
                             const tjs_uint32*,
                             const tjs_uint32*,
                             const tjs_uint8*,
                             const tjs_uint32*,
                             tjs_int,
                             tjs_int,
                             tjs_int)>
class tTVPRenderMethod_UnivTransBlt : public tTVPRenderMethod_Software
{
protected:
    tjs_int tpitch, spitch, dpitch, rpitch;
    tjs_int phase, vague;
    tjs_uint32 BlendTable[256];

public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* _rule,
                          const tTVPRect& rcrule)
    {
        tjs_int h = rcsrc.bottom - rcsrc.top;
        tjs_int w = rcsrc.right - rcsrc.left;
        assert(w == rcdst.get_width() && h == rcdst.get_height());
        assert(w == rctar.get_width() && h == rctar.get_height());

        tjs_int taskNum = GetAdaptiveThreadNum(w * h, THREAD_FACTOR);
        TVPExecThreadTask(taskNum,
                          [&](int i)
                          {
                              tjs_int y0, y1;
                              y0 = h * i / taskNum;
                              y1 = h * (i + 1) / taskNum;
                              this->PartialProc(_tar, rctar.left, rctar.top + y0, _src, rcsrc.left,
                                                rcsrc.top + y0, _dst, rcdst.left, rcdst.top + y0,
                                                _rule, rcrule.left, rcrule.top + y0, w, y1 - y0);
                          });
    }
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "phase"))
            return 0;
        if (!strcmp(name, "vague"))
            return 1;
        return -1;
    }
    virtual void SetParameterInt(int id, int v)
    {
        switch (id)
        {
            case 0:
                phase = v;
                FuncInitTable(BlendTable, phase, vague);
                break;
            case 1:
                vague = v;
                break;
            default:
                break;
        }
    }

    virtual void PartialProc(iTVPTexture2D* tar,
                             tjs_int tx,
                             tjs_int ty,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             iTVPTexture2D* dst,
                             tjs_int dx,
                             tjs_int dy,
                             iTVPTexture2D* rule,
                             tjs_int rx,
                             tjs_int ry,
                             tjs_int w,
                             tjs_int h)
    {
        if (vague >= 512)
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                Func(((tjs_uint32*)tar->GetScanLineForWrite(ty + y)) + tx,
                     ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx,
                     ((const tjs_uint32*)dst->GetScanLineForRead(dy + y)) + dx,
                     ((const tjs_uint8*)rule->GetScanLineForRead(ry + y)) + rx, BlendTable, w);
            }
        }
        else
        {
            tjs_int src1lv = phase;
            tjs_int src2lv = phase - vague;
            for (tjs_int y = 0; y < h; ++y)
            {
                FuncSwitch(((tjs_uint32*)tar->GetScanLineForWrite(ty + y)) + tx,
                           ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx,
                           ((const tjs_uint32*)dst->GetScanLineForRead(dy + y)) + dx,
                           ((const tjs_uint8*)rule->GetScanLineForRead(ry + y)) + rx, BlendTable, w,
                           src1lv, src2lv);
            }
        }
    }
};

template<int THREAD_FACTOR,
         void (*&Func)(tjs_uint32*, const tjs_uint32*, tjs_int),
         void (*&FuncWithOpa)(tjs_uint32*, const tjs_uint32*, tjs_int, tjs_int)>
class tTVPRenderMethod_BltAndOpa : public tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR>
{
    typedef tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR> inherit;

public:
    tjs_int opa;

    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return 0;
        return -1;
    }
    virtual void SetParameterOpa(int id, int v) { opa = v; }
    virtual void PartialFill(iTVPTexture2D* _dst,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             tjs_int dx,
                             tjs_int dy,
                             tjs_int w,
                             tjs_int h)
    {
        if (opa == 255)
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                tjs_uint32* dst = ((tjs_uint32*)_dst->GetScanLineForWrite(dy + y)) + dx;
                Func(dst, ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w);
            }
        }
        else
        {
            for (tjs_int y = 0; y < h; ++y)
            {
                tjs_uint32* dst = ((tjs_uint32*)_dst->GetScanLineForWrite(dy + y)) + dx;
                FuncWithOpa(dst, ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w, opa);
            }
        }
    }
};

template<int THREAD_FACTOR, void (*&FuncWithOpa)(tjs_uint32*, const tjs_uint32*, tjs_int, tjs_int)>
class tTVPRenderMethod_BltWithOpa : public tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR>
{
    typedef tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR> inherit;

public:
    tjs_int opa;

    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return 0;
        return -1;
    }
    virtual void SetParameterOpa(int id, int v) { opa = v; }
    virtual void PartialFill(iTVPTexture2D* _dst,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             tjs_int dx,
                             tjs_int dy,
                             tjs_int w,
                             tjs_int h)
    {
        for (tjs_int y = 0; y < h; ++y)
        {
            tjs_uint32* dst = ((tjs_uint32*)_dst->GetScanLineForWrite(dy + y)) + dx;
            FuncWithOpa(dst, ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w, opa);
        }
    }
};

template<int THREAD_FACTOR,
         void (*&FuncWithOpa)(tjs_uint32*, const tjs_uint32*, const tjs_uint32*, tjs_int, tjs_int)>
class tTVPRenderMethod_BltWithOpa_SD : public tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR>
{
    typedef tTVPRenderMethod_BaseBlt<tjs_uint32, THREAD_FACTOR> inherit;
    tjs_int opa;

public:
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "opacity"))
            return 0;
        return -1;
    }
    virtual void SetParameterOpa(int id, int v) { opa = v; }
    virtual void PartialFill(iTVPTexture2D* _dst,
                             iTVPTexture2D* src,
                             tjs_int sx,
                             tjs_int sy,
                             tjs_int dx,
                             tjs_int dy,
                             tjs_int w,
                             tjs_int h)
    {
        for (tjs_int y = 0; y < h; ++y)
        {
            tjs_uint32* dst = ((tjs_uint32*)_dst->GetScanLineForWrite(dy + y)) + dx;
            FuncWithOpa(dst, dst, ((const tjs_uint32*)src->GetScanLineForRead(sy + y)) + sx, w,
                        opa);
        }
    }
};

template<void (*&Func)(tjs_uint32*, tjs_int, tTVPGLGammaAdjustTempData*)>
class tTVPRenderMethod_AdjustGamma : public tTVPRenderMethod_Software
{
    tTVPGLGammaAdjustTempData temp;

public:
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "gammaAdjustData"))
            return 0;
        return -1;
    }
    virtual void SetParameterPtr(int id, const void* data)
    {
        TVPInitGammaAdjustTempData(&temp, (tTVPGLGammaAdjustData*)data);
    }

    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tjs_uint8* line = (tjs_uint8*)_tar->GetScanLineForWrite(rctar.top) + rctar.left * 4;
        tjs_int h = rcsrc.bottom - rcsrc.top;
        tjs_int w = rcsrc.right - rcsrc.left;
        assert(rctar.get_width() == w && rctar.get_height() == h);
        tjs_int pitch = _tar->GetPitch();

        while (h--)
        {
            Func((tjs_uint32*)line, w, &temp);
            line += pitch;
        }
    }
};

template<void (*&Func)(tjs_uint32*, tjs_int)>
class tTVPRenderMethod_ApplySelf : public tTVPRenderMethod_DirectCopy
{
public:
    virtual void DoRender(iTVPTexture2D* _tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* _dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* _src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        tTVPRenderMethod_DirectCopy::DoRender(_tar, rctar, _dst, rcdst, _src, rcsrc, rule, rcrule);

        tjs_uint8* line = (tjs_uint8*)_tar->GetScanLineForWrite(rctar.top) + rctar.left * 4;
        tjs_int h = rcsrc.bottom - rcsrc.top;
        tjs_int w = rcsrc.right - rcsrc.left;
        assert(rctar.get_width() == w && rctar.get_height() == h);
        tjs_int pitch = _tar->GetPitch();

        while (h--)
        {
            Func((tjs_uint32*)line, w);
            line += pitch;
        }
    }
};

// Box blur via integral image (area average).
class tTVPRenderMethod_DoBoxBlur : public tTVPRenderMethod_DirectCopy
{
    tTVPRect area;

public:
    virtual int EnumParameterID(const char* name)
    {
        if (!strcmp(name, "area_left"))
            return 0;
        if (!strcmp(name, "area_top"))
            return 1;
        if (!strcmp(name, "area_right"))
            return 2;
        if (!strcmp(name, "area_bottom"))
            return 3;
        return -1;
    }
    virtual void SetParameterInt(int id, int v)
    {
        switch (id)
        {
            case 0: area.left = v; break;
            case 1: area.top = v; break;
            case 2: area.right = v; break;
            case 3: area.bottom = v; break;
            default: break;
        }
    }
    virtual void DoRender(iTVPTexture2D* tar,
                          const tTVPRect& rctar,
                          iTVPTexture2D* dst,
                          const tTVPRect& rcdst,
                          iTVPTexture2D* src,
                          const tTVPRect& rcsrc,
                          iTVPTexture2D* rule,
                          const tTVPRect& rcrule)
    {
        int sw = rcsrc.get_width(), sh = rcsrc.get_height(), dw = rctar.get_width(),
            dh = rctar.get_height();
        int spitch = src->GetPitch();
        const uint8_t* sdata =
            (const uint8_t*)src->GetPixelData() + (rcsrc.top * spitch + rcsrc.left * 4);
        uint8_t* ddata = (uint8_t*)tar->GetScanLineForWrite(rcdst.top) + rcdst.left * 4;
        int dpitch = tar->GetPitch();
        TVPImageUtils::BoxFilterRGBA(sdata, sw, sh, spitch, ddata, dw, dh, dpitch,
                                     area.get_width() + 1, area.get_height() + 1);
    }
};

iTVPRenderMethod* iTVPRenderManager::GetRenderMethod(const char* name, tjs_uint32* hint)
{
    tjs_uint32 hash;
    if (hint && *hint)
    {
        hash = *hint;
    }
    else
    {
        hash = tTJSHashFunc<tjs_char*>::Make(name);
        if (hint)
            *hint = hash;
    }
    auto it = AllMethods.find(hash);
    if (it != AllMethods.end())
        return it->second;
    nimbus::platform::show_message_box(
        (ttstr(TJS_N("Operation \"")) + name + TJS_N("\" is not supported under ") +
         GetName() + TJS_N(" mode.")).AsStdString(),
        "Please use software renderer");
    return nullptr;
}

struct tRenderMethodCache
{
    struct MethodInfo
    {
        iTVPRenderMethod* Normal = nullptr;
        iTVPRenderMethod* HDA = nullptr;
        iTVPRenderMethod* WithOpa = nullptr;
        iTVPRenderMethod* WithOpaHDA = nullptr;
        int NormalOpaID, HDAOpaID;

        void Init(iTVPRenderManager* mgr,
                  const char* nameNormal,
                  const char* nameHDA,
                  const char* nameOpa,
                  const char* nameHDAOpa)
        {
            if (nameNormal)
                Normal = mgr->GetRenderMethod(nameNormal);
            if (nameHDA)
                HDA = mgr->GetRenderMethod(nameHDA);
            if (nameOpa)
            {
                WithOpa = mgr->GetRenderMethod(nameOpa);
                NormalOpaID = WithOpa->EnumParameterID("opacity");
            }
            if (nameHDAOpa)
            {
                WithOpaHDA = mgr->GetRenderMethod(nameHDAOpa);
                HDAOpaID = WithOpaHDA->EnumParameterID("opacity");
            }
        }

        iTVPRenderMethod* GetMethodWithOpa(tjs_int opa, bool hda)
        {
            iTVPRenderMethod* ret = hda ? WithOpaHDA : WithOpa;
            ret->SetParameterOpa(hda ? HDAOpaID : NormalOpaID, opa);
            return ret;
        }
    };

    MethodInfo Info[bmPsExclusion + 1];

    tRenderMethodCache(iTVPRenderManager* mgr)
    {
        Info[bmCopy].Init(mgr, "Copy", "CopyColor", "ConstAlphaBlend", "ConstAlphaBlend");
        Info[bmCopyOnAlpha].Init(mgr, "CopyOpaqueImage", "CopyColor", "ConstAlphaBlend_d",
                                 "ConstAlphaBlend_d");
        Info[bmAlpha].Init(mgr, nullptr, nullptr, "AlphaBlend", "AlphaBlend");
        Info[bmAlphaOnAlpha].Init(mgr, nullptr, nullptr, "AlphaBlend_d", "AlphaBlend_d");
        Info[bmAdd].Init(mgr, nullptr, nullptr, "AddBlend", "AddBlend");
        Info[bmSub].Init(mgr, nullptr, nullptr, "SubBlend", "SubBlend");
        Info[bmMul].Init(mgr, nullptr, nullptr, "MulBlend", "MulBlend_HDA");
        Info[bmDodge].Init(mgr, nullptr, nullptr, "ColorDodgeBlend", "ColorDodgeBlend");
        Info[bmDarken].Init(mgr, nullptr, nullptr, "DarkenBlend", "DarkenBlend");
        Info[bmLighten].Init(mgr, nullptr, nullptr, "LightenBlend", "LightenBlend");
        Info[bmScreen].Init(mgr, nullptr, nullptr, "ScreenBlend", "ScreenBlend");
        Info[bmAddAlpha].Init(mgr, nullptr, nullptr, "AdditiveAlphaBlend", "AdditiveAlphaBlend");
        Info[bmAddAlphaOnAddAlpha].Init(mgr, nullptr, nullptr, "AdditiveAlphaBlend_a",
                                        "AdditiveAlphaBlend_a");
        Info[bmAlphaOnAddAlpha].Init(mgr, nullptr, nullptr, "AlphaBlend_a", "AlphaBlend_a");
        Info[bmCopyOnAddAlpha].Init(mgr, "CopyOpaqueImage", nullptr, "ConstAlphaBlend_a",
                                    "ConstAlphaBlend_a");
        Info[bmPsNormal].Init(mgr, nullptr, nullptr, "PsAlphaBlend", "PsAlphaBlend");
        Info[bmPsAdditive].Init(mgr, nullptr, nullptr, "PsAddBlend", "PsAddBlend");
        Info[bmPsSubtractive].Init(mgr, nullptr, nullptr, "PsSubBlend", "PsSubBlend");
        Info[bmPsMultiplicative].Init(mgr, nullptr, nullptr, "PsMulBlend", "PsMulBlend");
        Info[bmPsScreen].Init(mgr, nullptr, nullptr, "PsScreenBlend", "PsScreenBlend");
        Info[bmPsOverlay].Init(mgr, nullptr, nullptr, "PsOverlayBlend", "PsOverlayBlend");
        Info[bmPsHardLight].Init(mgr, nullptr, nullptr, "PsHardLightBlend", "PsHardLightBlend");
        Info[bmPsSoftLight].Init(mgr, nullptr, nullptr, "PsSoftLightBlend", "PsSoftLightBlend");
        Info[bmPsColorDodge].Init(mgr, nullptr, nullptr, "PsColorDodgeBlend", "PsColorDodgeBlend");
        Info[bmPsColorDodge5].Init(mgr, nullptr, nullptr, "PsColorDodge5Blend",
                                   "PsColorDodge5Blend");
        Info[bmPsColorBurn].Init(mgr, nullptr, nullptr, "PsColorBurnBlend", "PsColorBurnBlend");
        Info[bmPsLighten].Init(mgr, nullptr, nullptr, "PsLightenBlend", "PsLightenBlend");
        Info[bmPsDarken].Init(mgr, nullptr, nullptr, "PsDarkenBlend", "PsDarkenBlend");
        Info[bmPsDifference].Init(mgr, nullptr, nullptr, "PsDiffBlend", "PsDiffBlend");
        Info[bmPsDifference5].Init(mgr, nullptr, nullptr, "PsDiff5Blend", "PsDiff5Blend");
        Info[bmPsExclusion].Init(mgr, nullptr, nullptr, "PsExclusionBlend", "PsExclusionBlend");
    }
};

iTVPRenderMethod* iTVPRenderManager::GetRenderMethod(tjs_int opa,
                                                     bool hda,
                                                     int /*tTVPBBBltMethod*/ method)
{
    switch (method)
    {
        case bmCopy:
            // constant ratio alpha blendng
        case bmCopyOnAlpha:
            // constant ratio alpha blending (assuming source is
            // opaque) with consideration of destination alpha
        case bmCopyOnAddAlpha:
            // constant ratio alpha blending (assuming source is
            // opaque) with consideration of destination additive
            // alpha
            if (opa == 255)
            {
                return hda ? RenderMethodCache->Info[method].HDA
                           : RenderMethodCache->Info[method].Normal;
            }
            else
            {
                return RenderMethodCache->Info[method].GetMethodWithOpa(opa, hda);
            }
            break;
        case bmAlpha:
            // alpha blending, ignoring destination alpha
        case bmAlphaOnAlpha:
            // alpha blending, with consideration of destination alpha
        case bmAdd:
            // additive blending ( this does not consider distination
            // alpha )
        case bmSub:
            // subtractive blending ( this does not consider
            // distination alpha )
        case bmDodge:
            // color dodge mode ( this does not consider distination
            // alpha )
        case bmDarken:
            // darken mode ( this does not consider distination alpha
            // )
        case bmLighten:
            // lighten mode ( this does not consider distination alpha
            // )
        case bmScreen:
            // screen multiplicative mode ( this does not consider
            // distination alpha
            // )
        case bmAddAlpha:
            // Additive Alpha
        case bmAddAlphaOnAddAlpha:
            // Additive Alpha on Additive Alpha
        case bmAlphaOnAddAlpha:
            // simple alpha on additive alpha
        case bmPsNormal:
            // Photoshop compatible normal blend
            // (may take the same effect as bmAlpha)
        case bmPsAdditive:
            // Photoshop compatible additive blend
        case bmPsSubtractive:
            // Photoshop compatible subtractive blend
        case bmPsMultiplicative:
            // Photoshop compatible multiplicative blend
        case bmPsScreen:
            // Photoshop compatible screen blend
        case bmPsOverlay:
            // Photoshop compatible overlay blend
        case bmPsHardLight:
            // Photoshop compatible hard light blend
        case bmPsSoftLight:
            // Photoshop compatible soft light blend
        case bmPsColorDodge:
            // Photoshop compatible color dodge blend
        case bmPsColorDodge5:
            // Photoshop 5.x compatible color dodge blend
        case bmPsColorBurn:
            // Photoshop compatible color burn blend
        case bmPsLighten:
            // Photoshop compatible compare (lighten) blend
        case bmPsDarken:
            // Photoshop compatible compare (darken) blend
        case bmPsDifference:
            // Photoshop compatible difference blend
        case bmPsDifference5:
            // Photoshop 5.x compatible difference blend
        case bmPsExclusion:
            // Photoshop compatible exclusion blend
        case bmMul:
            // multiplicative blending ( this does not consider
            // distination alpha )
            return RenderMethodCache->Info[method].GetMethodWithOpa(opa, hda);
            break;
        case bmAddAlphaOnAlpha:
            // additive alpha on simple alpha
            // Not yet implemented
            return nullptr;
        default:
            return nullptr;
    }
    return nullptr;
}

void iTVPRenderManager::Initialize()
{
    RenderMethodCache = new tRenderMethodCache(this);
}

void iTVPRenderManager::RegisterRenderMethod(const char* name, iTVPRenderMethod* method)
{
    tjs_uint32 hash = tTJSHashFunc<tjs_char*>::Make(name);
    assert(method && AllMethods.find(hash) == AllMethods.end());
    AllMethods[hash] = method;
    method->SetName(name);
}

iTVPRenderMethod* iTVPRenderManager::CompileRenderMethod(const char* name,
                                                         const char* script,
                                                         int nTex,
                                                         unsigned int flags)
{
    auto it = AllMethods.find(tTJSHashFunc<tjs_char*>::Make(name));
    assert(it == AllMethods.end());
    iTVPRenderMethod* method = GetRenderMethodFromScript(script, nTex, flags);
    RegisterRenderMethod(name, method);
    return method;
}

iTVPRenderMethod* iTVPRenderManager::GetOrCompileRenderMethod(
    const char* name, uint32_t* hint, const char* glsl_script, int nTex, unsigned int flags /*= 0*/)
{
    tjs_uint32 hash;
    if (hint && *hint)
    {
        hash = *hint;
    }
    else
    {
        hash = tTJSHashFunc<tjs_char*>::Make(name);
        if (hint)
            *hint = hash;
    }

    auto it = AllMethods.find(hash);
    if (it != AllMethods.end())
        return it->second;
    return CompileRenderMethod(name, glsl_script, nTex, flags);
}

static int stretchMode[4] = {
    0, // stNearest -> nearest
    1, // stFastLinear -> bilinear
    1, // stLinear -> bilinear
    2, // stCubic -> bicubic (approximated as bilinear)
};

extern "C"
{
    extern unsigned char TVPOpacityOnOpacityTable[256 * 256];
    extern unsigned char TVPNegativeMulTable[256 * 256];
}

// Combined alpha-on-alpha blend table: low byte = opacity-on-opacity ratio,
// high byte = negative-multiply result alpha. One 16-bit lookup replaces the
// two byte table lookups of the generic tvpgl row kernels.
static tjs_uint16 TVPSoftwareBlendTable[256 * 256];
static bool TVPSoftwareBlendTableReady = false;

static void TVPInitSoftwareBlendTable()
{
    for (int i = 0; i < 256 * 256; i++)
        TVPSoftwareBlendTable[i] =
            (tjs_uint16)(TVPOpacityOnOpacityTable[i] | (TVPNegativeMulTable[i] << 8));
    TVPSoftwareBlendTableReady = true;
}

// Scalar 16.16 stretch kernel for alpha-on-alpha blending (bit-identical to
// TVPStretchAlphaBlend_d_c, but with a single blend table lookup per pixel).
static void TVPSoftwareStretchAlphaBlend_d(tjs_uint32* dest,
                                           tjs_int len,
                                           const tjs_uint32* src,
                                           tjs_int srcstart,
                                           tjs_int srcstep)
{
    for (tjs_int i = 0; i < len; i++)
    {
        tjs_uint32 s = src[srcstart >> 16];
        srcstart += srcstep;
        tjs_uint32 d = *dest;
        tjs_uint32 v = TVPSoftwareBlendTable[((s >> 16) & 0xff00) + (d >> 24)];
        tjs_uint32 sopa = v & 0xff;
        tjs_uint32 d1 = d & 0xff00ff;
        d1 = (d1 + (((s & 0xff00ff) - d1) * sopa >> 8)) & 0xff00ff;
        tjs_uint32 dg = d & 0xff00;
        tjs_uint32 sg = s & 0xff00;
        *dest++ = d1 + ((dg + ((sg - dg) * sopa >> 8)) & 0xff00) +
                  (((tjs_uint32)v << 16) & 0xff000000u);
    }
}

// Scalar 16.16 affine (2D stepping) kernel for alpha-on-alpha blending.
static void TVPSoftwareLinTransAlphaBlend_d(tjs_uint32* dest,
                                            tjs_int len,
                                            const tjs_uint32* src,
                                            tjs_int sx,
                                            tjs_int sy,
                                            tjs_int stepx,
                                            tjs_int stepy,
                                            tjs_int srcpitch)
{
    for (tjs_int i = 0; i < len; i++)
    {
        tjs_uint32 s =
            *((const tjs_uint32*)((const tjs_uint8*)src + (sy >> 16) * srcpitch) + (sx >> 16));
        sx += stepx;
        sy += stepy;
        tjs_uint32 d = *dest;
        tjs_uint32 v = TVPSoftwareBlendTable[((s >> 16) & 0xff00) + (d >> 24)];
        tjs_uint32 sopa = v & 0xff;
        tjs_uint32 d1 = d & 0xff00ff;
        d1 = (d1 + (((s & 0xff00ff) - d1) * sopa >> 8)) & 0xff00ff;
        tjs_uint32 dg = d & 0xff00;
        tjs_uint32 sg = s & 0xff00;
        *dest++ = d1 + ((dg + ((sg - dg) * sopa >> 8)) & 0xff00) +
                  (((tjs_uint32)v << 16) & 0xff000000u);
    }
}

static bool isDoubleEqual(double a, double b)
{
    a -= b;
    if (a < 0)
        a = -a;
    return a < 0.001;
}

static iTVPTexture2D* (*_createStaticTexture2D)(tTVPBitmap* bmp,
                                                const void* pixel,
                                                int pitch,
                                                unsigned int w,
                                                unsigned int h,
                                                TVPTextureFormat::e format);
class tTVPSoftwareRenderManager : public iTVPRenderManager
{

    struct eParameters
    {
        enum eEnums
        {
            StretchType,
        };
    };

    tTVPBBStretchType StretchType;

    iTVPTexture2D* tempTexture;

    iTVPTexture2D* getTempTexture(unsigned int w, unsigned int h)
    {
        if (!tempTexture || tempTexture->GetWidth() < w || tempTexture->GetHeight() < h)
        {
            if (tempTexture)
                tempTexture->Release();
            tempTexture = CreateTexture2D(nullptr, 0, w, h, TVPTextureFormat::RGBA);
        }
        return tempTexture;
    }

    tjs_int32 _drawCount;

public:
    void Register_1()
    {
        // ---------- ApplyColorMap ----------
        {
            static tTVPRenderMethod_ColorOpacity<tjs_uint8, tjs_uint32, TVPApplyColorMap_HDA_o,
                                                 TVPApplyColorMap_HDA>
                method;
            RegisterRenderMethod("ApplyColorMap", &method);
        }
        {
            static tTVPRenderMethod_ColorOpacity<tjs_uint8, tjs_uint32, TVPApplyColorMap_do,
                                                 TVPApplyColorMap_d>
                method;
            RegisterRenderMethod("ApplyColorMap_d", &method);
        }
        {
            static tTVPRenderMethod_ColorOpacity<tjs_uint8, tjs_uint32, TVPApplyColorMap_ao,
                                                 TVPApplyColorMap_a>
                method;
            RegisterRenderMethod("ApplyColorMap_a", &method);
        }
        {
            static tTVPRenderMethod_RemoveOpacity method;
            RegisterRenderMethod("RemoveOpacity", &method);
        }
        // ---------- Fill ----------
        {
            static tTVPRenderMethod_FillARGB method;
            RegisterRenderMethod("FillARGB", &method);
        }
        {
            static tTVPRenderMethod_FillWithColor<tjs_uint32, 115, TVPFillColor> method;
            RegisterRenderMethod("FillColor", &method);
        }
        {
            static tTVPRenderMethod_FillWithOpacity<tjs_uint32, 84, tjs_uint32, TVPFillMask> method;
            RegisterRenderMethod("FillMask", &method);
        }
        // ---------- ConstColorAlphaBlend ----------
        {
            static tTVPRenderMethod_FillWithColorOpa<tjs_uint32, 55, TVPConstColorAlphaBlend>
                method;
            RegisterRenderMethod("ConstColorAlphaBlend", &method);
        }
        {
            static tTVPRenderMethod_FillWithColorOpa<tjs_uint32, 25, TVPConstColorAlphaBlend_d>
                method;
            RegisterRenderMethod("ConstColorAlphaBlend_d", &method);
        }
        {
            static tTVPRenderMethod_FillWithColorOpa<tjs_uint32, 147, TVPConstColorAlphaBlend_a>
                method;
            RegisterRenderMethod("ConstColorAlphaBlend_a", &method);
        }
        {
            static tTVPRenderMethod_FillWithOpacity<tjs_uint32, 50, tjs_int, TVPRemoveConstOpacity>
                method;
            RegisterRenderMethod("RemoveConstOpacity", &method);
        }
        // ---------- Copy ----------
        {
            static tTVPRenderMethod_DirectCopy method;
            RegisterRenderMethod("Copy", &method);
        }
        {
            static tTVPRenderMethod_Copy<tjs_uint32, const tjs_uint32, 66, TVPCopyColor> method;
            RegisterRenderMethod("CopyColor", &method);
        }
        {
            static tTVPRenderMethod_Copy<tjs_uint32, const tjs_uint32, 66, TVPCopyMask> method;
            RegisterRenderMethod("CopyMask", &method);
        }
        {
            static tTVPRenderMethod_Blt<59, TVPCopyOpaqueImage> method;
            RegisterRenderMethod("CopyOpaqueImage", &method);
        }
        // ---------- ConstAlphaBlend ----------
        {
            static tTVPRenderMethod_BltWithOpa<59, TVPConstAlphaBlend> method;
            RegisterRenderMethod("ConstAlphaBlend", &method);
        }
        {
            static tTVPRenderMethod_BltWithOpa<59, TVPConstAlphaBlend_a> method;
            RegisterRenderMethod("ConstAlphaBlend_a", &method);
        }
        {
            static tTVPRenderMethod_BltWithOpa<59, TVPConstAlphaBlend_d> method;
            RegisterRenderMethod("ConstAlphaBlend_d", &method);
        }
        // ---------- AdjustGamma ----------
        {
            static tTVPRenderMethod_AdjustGamma<TVPAdjustGamma> method;
            RegisterRenderMethod("AdjustGamma", &method);
        }
        {
            static tTVPRenderMethod_AdjustGamma<TVPAdjustGamma_a> method;
            RegisterRenderMethod("AdjustGamma_a", &method);
        }
        // --------- ConstAlphaBlend_SD ----------
        {
            static tTVPRenderMethod_TransBlt<59, TVPConstAlphaBlend_SD> method;
            RegisterRenderMethod("ConstAlphaBlend_SD", &method);
        }
        {
            static tTVPRenderMethod_TransBlt<59, TVPConstAlphaBlend_SD_a> method;
            RegisterRenderMethod("ConstAlphaBlend_SD_a", &method);
        }
        {
            static tTVPRenderMethod_TransBlt<59, TVPConstAlphaBlend_SD_d> method;
            RegisterRenderMethod("ConstAlphaBlend_SD_d", &method);
        }
        {
            static tTVPRenderMethod_BltWithOpa_SD<59, TVPConstAlphaBlend_SD> method;
            RegisterRenderMethod("AlphaBlend_SD", &method);
        }
        // --------- UnivTransBlend ----------
        {
            static tTVPRenderMethod_UnivTransBlt<46, TVPInitUnivTransBlendTable_d,
                                                 TVPUnivTransBlend_d, TVPUnivTransBlend_switch_d>
                method;
            RegisterRenderMethod("UnivTransBlend_d", &method);
        }
        {
            static tTVPRenderMethod_UnivTransBlt<46, TVPInitUnivTransBlendTable_a,
                                                 TVPUnivTransBlend_a, TVPUnivTransBlend_switch_a>
                method;
            RegisterRenderMethod("UnivTransBlend_a", &method);
        }
        {
            static tTVPRenderMethod_UnivTransBlt<46, TVPInitUnivTransBlendTable, TVPUnivTransBlend,
                                                 TVPUnivTransBlend_switch>
                method;
            RegisterRenderMethod("UnivTransBlend", &method);
        }
    }

    void Register_2()
    {
        // TVPxxxBlend, TVPxxxBlend_HDA, TVPxxxBlend_o,
        // TVPxxxBlend_HDA_o
#define REGISER_BLEND_4(THREAD_FACTOR, NAME) \
    { \
        static tTVPRenderMethod_BltAndOpa<THREAD_FACTOR, TVP##NAME##Blend_HDA, \
                                          TVP##NAME##Blend_HDA_o> \
            method; \
        RegisterRenderMethod(#NAME "Blend", &method); \
    }
#define REGISER_BLEND_NON_HDA_4(THREAD_FACTOR, NAME) \
    { \
        static tTVPRenderMethod_BltAndOpa<THREAD_FACTOR, TVP##NAME##Blend, TVP##NAME##Blend_o> \
            method; \
        RegisterRenderMethod(#NAME "Blend", &method); \
    }
#define REGISER_BLEND_WITH_HDA_4(THREAD_FACTOR, NAME) \
    { \
        static tTVPRenderMethod_BltAndOpa<THREAD_FACTOR, TVP##NAME##Blend_HDA, \
                                          TVP##NAME##Blend_HDA_o> \
            method; \
        RegisterRenderMethod(#NAME "Blend_HDA", &method); \
    }

        REGISER_BLEND_4(52, Alpha);
        {
            static tTVPRenderMethod_BltAndOpa<52, TVPAlphaBlend_d, TVPAlphaBlend_do> method;
            RegisterRenderMethod("AlphaBlend_d", &method);
        }
        {
            static tTVPRenderMethod_BltAndOpa<52, TVPAlphaBlend_a, TVPAlphaBlend_ao> method;
            RegisterRenderMethod("AlphaBlend_a", &method);
            RegisterRenderMethod("PerspectiveAlphaBlend_a", &method);
        }
        REGISER_BLEND_4(61, Add);
        REGISER_BLEND_4(59, Sub);
        REGISER_BLEND_NON_HDA_4(45, Mul);
        REGISER_BLEND_WITH_HDA_4(45, Mul);
        REGISER_BLEND_4(10, ColorDodge);
        REGISER_BLEND_4(58, Darken);
    }

    void Register_3()
    {
        REGISER_BLEND_4(56, Lighten);
        REGISER_BLEND_4(42, Screen);
        REGISER_BLEND_4(52, AdditiveAlpha);
        {
            static tTVPRenderMethod_BltAndOpa<52, TVPAdditiveAlphaBlend_a, TVPAdditiveAlphaBlend_ao>
                method;
            RegisterRenderMethod("AdditiveAlphaBlend_a", &method);
        }
        REGISER_BLEND_4(32, PsAlpha);
        REGISER_BLEND_4(30, PsAdd);
        REGISER_BLEND_4(29, PsSub);
        REGISER_BLEND_4(27, PsMul);
    }

    void Register_4()
    {
        REGISER_BLEND_4(27, PsScreen);
        REGISER_BLEND_4(15, PsOverlay);
        REGISER_BLEND_4(15, PsHardLight);
        REGISER_BLEND_4(10, PsSoftLight);
        REGISER_BLEND_4(10, PsColorDodge);
        REGISER_BLEND_4(10, PsColorDodge5);
        REGISER_BLEND_4(10, PsColorBurn);
    }

    tTVPSoftwareRenderManager() : StretchType(stNearest), tempTexture(nullptr), _drawCount(0)
    {
        _createStaticTexture2D = tTVPSoftwareTexture2D::Create;

        Register_1();
        Register_2();
        Register_3();
        Register_4();

        REGISER_BLEND_4(29, PsLighten);
        REGISER_BLEND_4(29, PsDarken);
        REGISER_BLEND_4(29, PsDiff);
        REGISER_BLEND_4(26, PsDiff5);
        REGISER_BLEND_4(66, PsExclusion);
        {
            static tTVPRenderMethod_ApplySelf<TVPConvertAlphaToAdditiveAlpha> method;
            RegisterRenderMethod("AlphaToAdditiveAlpha", &method);
        }
        {
            static tTVPRenderMethod_ApplySelf<TVPConvertAdditiveAlphaToAlpha> method;
            RegisterRenderMethod("AdditiveAlphaToAlpha", &method);
        }
        {
            static tTVPRenderMethod_DoGrayScale method;
            RegisterRenderMethod("DoGrayScale", &method);
        }
        {
            static tTVPRenderMethod_DoBoxBlur method;
            RegisterRenderMethod("BoxBlur", &method);
        }
        {
            static tTVPRenderMethod_DoBoxBlur method;
            RegisterRenderMethod("BoxBlurAlpha", &method);
        }
#undef REGISER_BLEND_4
    }

    virtual iTVPTexture2D* CreateTexture2D(const void* pixel,
                                           int pitch,
                                           unsigned int w,
                                           unsigned int h,
                                           TVPTextureFormat::e format = TVPTextureFormat::RGBA,
                                           int flags = 0) override
    {
        if (pixel)
        { // create static pixel reference texture
            return /*_createStaticTexture2D*/ tTVPSoftwareTexture2D::Create(nullptr, pixel, pitch,
                                                                            w, h, format);
        }
        else
        {
            return new tTVPSoftwareTexture2D(pixel, pitch, w, h, format);
        }
    }

    virtual iTVPTexture2D* CreateTexture2D(tTVPBitmap* bmp) override
    {
        if (bmp->GetHeight() <= 16)
        {
            return tTVPSoftwareTexture2D::CreateFromBitmap(bmp);
        }
        else
        {
            return _createStaticTexture2D(
                bmp, bmp->GetBits(), bmp->GetPitch(), bmp->GetWidth(), bmp->GetHeight(),
                bmp->GetBPP() == 8 ? TVPTextureFormat::Gray : TVPTextureFormat::RGBA);
        }
    }

    virtual iTVPTexture2D* CreateTexture2D(unsigned int neww,
                                           unsigned int newh,
                                           iTVPTexture2D* tex) override
    {
        return new tTVPSoftwareTexture2D(tex, neww, newh);
    }

    virtual iTVPTexture2D* CreateTexture2D(tTJSBinaryStream* s) override { return nullptr; }

    virtual const char* GetName() override { return "Software"; }

    virtual bool IsSoftware() override { return true; }

    virtual bool GetRenderStat(unsigned int& drawCount, uint64_t& vmemsize) override
    {
        drawCount = _drawCount;
        _drawCount = 0;
        vmemsize = _totalVMemSize;
        return true;
    }

    virtual bool GetTextureStat(iTVPTexture2D* texture, uint64_t& vmemsize) override
    {
        if (!texture)
        {
            vmemsize = 0;
            return false;
        }
        vmemsize = static_cast<iTVPSoftwareTexture2D*>(texture)->GetBitmapSize();
        return true;
    }

    virtual int EnumParameterID(const char* name) override
    {
        if (!strcmp(name, "StretchType"))
        {
            return eParameters::StretchType;
        }
        return -1;
    }

    virtual void SetParameterInt(int id, int Value) override
    {
        switch (id)
        {
            case eParameters::StretchType:
                StretchType = (tTVPBBStretchType)Value;
                if (StretchType > sizeof(stretchMode) / sizeof(stretchMode[0]))
                {
                    StretchType = (tTVPBBStretchType)(sizeof(stretchMode) / sizeof(stretchMode[0]) - 1);
                }
                break;
            default:
                break;
        }
    };

    void OperateRect(iTVPRenderMethod* method,
                     iTVPTexture2D* tar,
                     tTVPRect rctar,
                     iTVPTexture2D* src,
                     tTVPRect rcsrc)
    {
        if (!method || !tar || !src)
            return;
        if (!tar->GetPixelData() || !src->GetPixelData())
            return;
        // Reject rects that would read outside the source/target texture.
        // The save-snapshot path can pass a rect one row taller than the
        // province image, which otherwise reads past its allocation.
        const int sl = std::min(rcsrc.left, rcsrc.right);
        const int sr = std::max(rcsrc.left, rcsrc.right);
        const int st = std::min(rcsrc.top, rcsrc.bottom);
        const int sb = std::max(rcsrc.top, rcsrc.bottom);
        const int tl = std::min(rctar.left, rctar.right);
        const int tr = std::max(rctar.left, rctar.right);
        const int tt = std::min(rctar.top, rctar.bottom);
        const int tb = std::max(rctar.top, rctar.bottom);
        if (sl < 0 || st < 0 || sr > (int)src->GetWidth() || sb > (int)src->GetHeight() ||
            tl < 0 || tt < 0 || tr > (int)tar->GetWidth() || tb > (int)tar->GetHeight())
        {
            return;
        }
        int sw = rcsrc.get_width(), sh = rcsrc.get_height(), dw = rctar.get_width(),
            dh = rctar.get_height();
        if (dw == 0 || dh == 0 || sw == 0 || sh == 0)
            return;
        if (sw > 0 && sh > 0 && (sw != dw || sh != dh))
        {
            // Scaling: resample and blend through the 16.16 fixed-point row path
            // in one pass whenever the method has a matching kernel.
            TAffuncFunc affineloop;
            if (tar->GetFormat() == TVPTextureFormat::RGBA &&
                src->GetFormat() == TVPTextureFormat::RGBA &&
                GetStretchFunction(static_cast<tTVPRenderMethod_Software*>(method), affineloop))
            {
                tTVPPointD pts[3] = {
                    {(double)rctar.left - 0.5, (double)rctar.top - 0.5},
                    {(double)rctar.right - 0.5, (double)rctar.top - 0.5},
                    {(double)rctar.left - 0.5, (double)rctar.bottom - 0.5},
                };
                InternalAffineQuadBlt(rctar, rcsrc, rcsrc, src, tar, pts, affineloop);
                return;
            }

            // Fallback for methods without a 16.16 kernel (or non-RGBA
            // formats): resample into a temporary texture, then blend 1:1.
            tTVPRect cr(0, 0, tar->GetWidth(), tar->GetHeight());
            if (cr.left > rctar.left)
            {
                rcsrc.left += (float)sw / dw * (cr.left - rctar.left);
                rctar.left = cr.left;
            }
            if (cr.right < rctar.right)
            {
                rcsrc.right -=
                    (float)rcsrc.get_width() / rctar.get_width() * (rctar.right - cr.right);
                rctar.right = cr.right;
            }
            if (cr.top > rctar.top)
            {
                rcsrc.top += (float)sh / dh * (cr.top - rctar.top);
                rctar.top = cr.top;
            }
            if (cr.bottom < rctar.bottom)
            {
                rcsrc.bottom -=
                    (float)rcsrc.get_height() / rctar.get_height() * (rctar.bottom - cr.bottom);
                rctar.bottom = cr.bottom;
            }
            sw = rcsrc.get_width();
            sh = rcsrc.get_height();
            dw = rctar.get_width();
            dh = rctar.get_height();
            if (sh <= 0 || sw <= 0 || dh <= 0 || dw <= 0)
                return;

            int spitch = src->GetPitch();
            const uint8_t* sdata =
                (const uint8_t*)src->GetPixelData() + (rcsrc.top * spitch + rcsrc.left * 4);
            iTVPTexture2D* tmp = getTempTexture(dw, dh + 1);
            uint8_t* ddata = (uint8_t*)tmp->GetScanLineForWrite(0);
            int dpitch = tmp->GetPitch();
            TVPImageUtils::ResizeRGBA(sdata, sw, sh, spitch, ddata, dw, dh, dpitch,
                                      stretchMode[StretchType]);
            tTVPRect rc(0, 0, dw, dh);
            ((tTVPRenderMethod_Software*)method)
                ->DoRender(tar, rctar, tar, rctar, tmp, rc, nullptr, rc);
        }
        else
        {
            ((tTVPRenderMethod_Software*)method)
                ->DoRender(tar, rctar, tar, rctar, src, rcsrc, nullptr, rcsrc);
        }
    }

    virtual void OperateRect(iTVPRenderMethod* method,
                             iTVPTexture2D* tar,
                             iTVPTexture2D* reftar,
                             const tTVPRect& rctar,
                             const tRenderTexRectArray& textures) override
    {
        if (!method || !tar)
            return;
        if (rctar.left < 0 || rctar.top < 0 || rctar.right > (int)tar->GetWidth() ||
            rctar.bottom > (int)tar->GetHeight())
            return;
        for (int i = 0; i < textures.size(); ++i)
        {
            iTVPTexture2D* tex = textures[i].first;
            if (!tex)
                return;
            const tTVPRect& rc = textures[i].second;
            const int l = std::min(rc.left, rc.right);
            const int r = std::max(rc.left, rc.right);
            const int t = std::min(rc.top, rc.bottom);
            const int b = std::max(rc.top, rc.bottom);
            if (l < 0 || t < 0 || r > (int)tex->GetWidth() || b > (int)tex->GetHeight())
            {
                return;
            }
            tex->GetScanLineForRead(0); // prepare pixel data for compressed texture
        }

        ++_drawCount;
        switch (textures.size())
        {
            case 0: // fill tar
                ((tTVPRenderMethod_Software*)method)
                    ->DoRender(tar, rctar, nullptr, rctar, reftar, rctar, nullptr, rctar);
                break;
            case 1: // src -> tar
                OperateRect(method, tar, rctar, textures[0].first, textures[0].second);
                break;
            case 2: // src x dst -> tar
                ((tTVPRenderMethod_Software*)method)
                    ->DoRender(tar, rctar, textures[1].first, textures[1].second, textures[0].first,
                               textures[0].second, nullptr, rctar);
                break;
            case 3: // src x dst x rule->tar
                ((tTVPRenderMethod_Software*)method)
                    ->DoRender(tar, rctar, textures[1].first, textures[1].second, textures[0].first,
                               textures[0].second, textures[2].first, textures[2].second);
                break;
        }
    }

#define TVP_DoAffineLoop_ARGS sxs, sys, dest, l, len, src, srcpitch, sxl, syl, srcrect
#define TVP_DoBilinearAffineLoop_ARGS \
    sxs, sys, dest, l, len, src, srcpitch, sxl, syl, srccliprect, srcrect
#define TVP_AFFINE_LOOP_PARAMS \
    tjs_int sxs, tjs_int sys, tjs_uint8* dest, tjs_int l, tjs_int len, const tjs_uint8* src, \
        tjs_int srcpitch, tjs_int sxl, tjs_int syl, const tTVPRect& srccliprect, \
        const tTVPRect& srcrect
    typedef std::function<void(tjs_int,
                               tjs_int,
                               tjs_uint8*,
                               tjs_int,
                               tjs_int,
                               const tjs_uint8*,
                               tjs_int,
                               tjs_int,
                               tjs_int,
                               const tTVPRect&,
                               const tTVPRect&)>
        TAffuncFunc;

    std::unordered_map<iTVPRenderMethod*, std::function<TAffuncFunc(tTVPRenderMethod_Software*)>>
        _stretchMethodFactory;

    void BuildStretchMethodFactory()
    {
        if (!TVPSoftwareBlendTableReady)
            TVPInitSoftwareBlendTable();

        _stretchMethodFactory[GetRenderMethod("Copy")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            if (StretchType >= stFastLinear)
            {
                return [](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoBilinearAffineLoop(tTVPInterpStretchCopyFunctionObject(),
                                            tTVPInterpLinTransCopyFunctionObject(),
                                            TVP_DoBilinearAffineLoop_ARGS);
                };
            }
            return [](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(tTVPStretchFunctionObject(TVPStretchCopy),
                                tTVPAffineFunctionObject(TVPLinTransCopy),
                                TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("ConstAlphaBlend")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa =
                static_cast<tTVPRenderMethod_BltWithOpa<59, TVPConstAlphaBlend>*>(method)->opa;
            if (StretchType >= stFastLinear)
            {
                return [opa](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoBilinearAffineLoop(
                        tTVPInterpStretchConstAlphaBlendFunctionObject(opa),
                        tTVPInterpLinTransConstAlphaBlendFunctionObject(opa),
                        TVP_DoBilinearAffineLoop_ARGS);
                };
            }
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchConstAlphaBlend_HDA, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransConstAlphaBlend_HDA, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("CopyOpaqueImage")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            return [](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(tTVPStretchFunctionObject(TVPStretchCopyOpaqueImage),
                                tTVPAffineFunctionObject(TVPLinTransCopyOpaqueImage),
                                TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("ConstAlphaBlend_d")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa =
                static_cast<tTVPRenderMethod_BltWithOpa<59, TVPConstAlphaBlend_d>*>(method)->opa;
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchConstAlphaBlend_d, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransConstAlphaBlend_d, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("AlphaBlend")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa = static_cast<
                tTVPRenderMethod_BltAndOpa<52, TVPAlphaBlend_HDA, TVPAlphaBlend_HDA_o>*>(method)
                              ->opa;
            if (opa == 255)
            {
                return [](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoAffineLoop(tTVPStretchFunctionObject(TVPStretchAlphaBlend_HDA),
                                    tTVPAffineFunctionObject(TVPLinTransAlphaBlend_HDA),
                                    TVP_DoAffineLoop_ARGS);
                };
            }
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchAlphaBlend_HDA_o, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransAlphaBlend_HDA_o, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("AlphaBlend_d")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa =
                static_cast<tTVPRenderMethod_BltAndOpa<52, TVPAlphaBlend_d, TVPAlphaBlend_do>*>(
                    method)
                    ->opa;
            if (opa == 255)
            {
                return [](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoAffineLoop(tTVPStretchFunctionObject(TVPSoftwareStretchAlphaBlend_d),
                                    tTVPAffineFunctionObject(TVPSoftwareLinTransAlphaBlend_d),
                                    TVP_DoAffineLoop_ARGS);
                };
            }
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchAlphaBlend_do, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransAlphaBlend_do, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("AdditiveAlphaBlend")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa = static_cast<tTVPRenderMethod_BltAndOpa<52, TVPAdditiveAlphaBlend_HDA,
                                                                 TVPAdditiveAlphaBlend_HDA_o>*>(
                              method)
                              ->opa;
            if (opa == 255)
            {
                if (StretchType >= stFastLinear)
                {
                    return [](TVP_AFFINE_LOOP_PARAMS)
                    {
                        TVPDoBilinearAffineLoop(
                            tTVPInterpStretchAdditiveAlphaBlendFunctionObject(),
                            tTVPInterpLinTransAdditiveAlphaBlendFunctionObject(),
                            TVP_DoBilinearAffineLoop_ARGS);
                    };
                }
                return [](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoAffineLoop(
                        tTVPStretchFunctionObject(TVPStretchAdditiveAlphaBlend_HDA),
                        tTVPAffineFunctionObject(TVPLinTransAdditiveAlphaBlend_HDA),
                        TVP_DoAffineLoop_ARGS);
                };
            }
            if (StretchType >= stFastLinear)
            {
                return [opa](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoBilinearAffineLoop(
                        tTVPInterpStretchAdditiveAlphaBlend_oFunctionObject(opa),
                        tTVPInterpLinTransAdditiveAlphaBlend_oFunctionObject(opa),
                        TVP_DoBilinearAffineLoop_ARGS);
                };
            }
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchAdditiveAlphaBlend_HDA_o, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransAdditiveAlphaBlend_HDA_o, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("AdditiveAlphaBlend_a")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa = static_cast<tTVPRenderMethod_BltAndOpa<52, TVPAdditiveAlphaBlend_a,
                                                                 TVPAdditiveAlphaBlend_ao>*>(method)
                              ->opa;
            if (opa == 255)
            {
                return [](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoAffineLoop(tTVPStretchFunctionObject(TVPStretchAlphaBlend_a),
                                    tTVPAffineFunctionObject(TVPLinTransAdditiveAlphaBlend_a),
                                    TVP_DoAffineLoop_ARGS);
                };
            }
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchAlphaBlend_ao, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransAdditiveAlphaBlend_ao, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("AlphaBlend_a")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa =
                static_cast<tTVPRenderMethod_BltAndOpa<52, TVPAlphaBlend_a, TVPAlphaBlend_ao>*>(
                    method)
                    ->opa;
            if (opa == 255)
            {
                return [](TVP_AFFINE_LOOP_PARAMS)
                {
                    TVPDoAffineLoop(tTVPStretchFunctionObject(TVPStretchAlphaBlend_a),
                                    tTVPAffineFunctionObject(TVPLinTransAlphaBlend_a),
                                    TVP_DoAffineLoop_ARGS);
                };
            }
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchAlphaBlend_ao, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransAlphaBlend_ao, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
        _stretchMethodFactory[GetRenderMethod("ConstAlphaBlend_a")] =
            [this](tTVPRenderMethod_Software* method) -> TAffuncFunc
        {
            tjs_int opa =
                static_cast<tTVPRenderMethod_BltWithOpa<59, TVPConstAlphaBlend_a>*>(method)->opa;
            return [opa](TVP_AFFINE_LOOP_PARAMS)
            {
                TVPDoAffineLoop(
                    tTVPStretchWithOpacityFunctionObject(TVPStretchConstAlphaBlend_a, opa),
                    tTVPAffineWithOpacityFunctionObject(TVPLinTransConstAlphaBlend_a, opa),
                    TVP_DoAffineLoop_ARGS);
            };
        };
    }

    // Looks up the 16.16 row loop for a render method. Returns false when the
    // method has no fixed-point stretch kernel.
    bool GetStretchFunction(tTVPRenderMethod_Software* method, TAffuncFunc& result)
    {
        if (_stretchMethodFactory.empty())
            BuildStretchMethodFactory();
        auto it = _stretchMethodFactory.find(method);
        if (it == _stretchMethodFactory.end())
            return false;
        result = it->second(method);
        return true;
    }

    // src x dst -> tar
    virtual void OperateTriangles(iTVPRenderMethod* method,
                                  int nTriangles,
                                  iTVPTexture2D* target,
                                  iTVPTexture2D* reftar,
                                  const tTVPRect& rcclip,
                                  const tTVPPointD* pttar,
                                  const tRenderTexQuadArray& textures) override
    {
        ++_drawCount;
        if (!method || !target || textures.size() != 1 || nTriangles != 2)
            return;
        iTVPTexture2D* dst = target;
        const tTVPPointD* dstpt = pttar;
        iTVPTexture2D* src = textures[0].first;
        const tTVPPointD* srcpt = textures[0].second;
        if (!src)
            return;
        src->GetScanLineForRead(0); // prepare pixel data for compressed texture

        bool isSrcRect =
            isDoubleEqual(srcpt[0].y, srcpt[1].y) && isDoubleEqual(srcpt[1].x, srcpt[5].x) &&
            isDoubleEqual(srcpt[0].x, srcpt[2].x) && isDoubleEqual(srcpt[2].y, srcpt[5].y);
        bool isDstRect =
            isDoubleEqual(dstpt[0].y, dstpt[1].y) && isDoubleEqual(dstpt[1].x, dstpt[5].x) &&
            isDoubleEqual(dstpt[0].x, dstpt[2].x) && isDoubleEqual(dstpt[2].y, dstpt[5].y);
        bool isDstParallelogram =
            isDoubleEqual(dstpt[1].x, dstpt[3].x) && isDoubleEqual(dstpt[1].y, dstpt[3].y) &&
            isDoubleEqual(dstpt[2].x, dstpt[4].x) && isDoubleEqual(dstpt[2].y, dstpt[4].y) &&
            isDoubleEqual(dstpt[5].x, dstpt[1].x - dstpt[0].x + dstpt[2].x) &&
            isDoubleEqual(dstpt[5].y, dstpt[1].y - dstpt[0].y + dstpt[2].y);

        if (isSrcRect && isDstParallelogram)
        {
            tTVPRect rc;
            rc.top = srcpt[1].y;
            rc.right = srcpt[1].x;
            rc.left = srcpt[2].x;
            rc.bottom = srcpt[2].y;

            TAffuncFunc affineloop;
            if (dst->GetFormat() == TVPTextureFormat::RGBA &&
                src->GetFormat() == TVPTextureFormat::RGBA &&
                GetStretchFunction(static_cast<tTVPRenderMethod_Software*>(method), affineloop))
            {
                // All affine/stretch cases (axis-aligned, mirrored, rotated,
                // sheared) go through the 16.16 fixed-point quad rasterizer.
                InternalAffineQuadBlt(rcclip, rc, rc, src, dst, dstpt, affineloop);
                return;
            }

            // No 16.16 kernel for this method: axis-aligned rects still use
            // the regular rect path.
            if (isDstRect)
            {
                tTVPRect dstrect(dstpt[0].x, dstpt[0].y, dstpt[5].x, dstpt[5].y);
                tTVPRect refrect(srcpt[0].x, srcpt[0].y, srcpt[5].x, srcpt[5].y);
                if (dstrect.left <= dstrect.right && dstrect.top <= dstrect.bottom &&
                    refrect.left <= refrect.right && refrect.top <= refrect.bottom)
                {
                    tTVPRect rcdest;
                    if (TVPIntersectRect(&rcdest, rcclip, dstrect))
                    {
                        tjs_int dw = dstrect.get_width(), dh = dstrect.get_height();
                        tjs_int rw = refrect.get_width(), rh = refrect.get_height();
                        if (rcdest.left > dstrect.left)
                            refrect.left += (float)rw / dw * (rcdest.left - dstrect.left);
                        if (rcdest.right < dstrect.right)
                            refrect.right -= (float)rw / dw * (dstrect.right - rcdest.right);
                        if (rcdest.top > dstrect.top)
                            refrect.top += (float)rh / dh * (rcdest.top - dstrect.top);
                        if (rcdest.bottom < dstrect.bottom)
                            refrect.bottom -= (float)rh / dh * (dstrect.bottom - rcdest.bottom);
                        OperateRect(method, dst, rcdest, src, refrect);
                    }
                    return;
                }
            }
        }

        // General quad fallback: warp with inverse perspective into a temporary
        // texture covering rcclip, then composite it 1:1.
        int spitch = src->GetPitch();
        const uint8_t* sdata = (const uint8_t*)src->GetPixelData();
        double pts_src_x[4] = {srcpt[0].x, srcpt[1].x + 1, srcpt[5].x + 1, srcpt[2].x};
        double pts_src_y[4] = {srcpt[0].y, srcpt[1].y, srcpt[5].y + 1, srcpt[2].y + 1};
        double pts_dst_x[4] = {dstpt[0].x - rcclip.left, dstpt[1].x - rcclip.left,
                               dstpt[5].x - rcclip.left, dstpt[2].x - rcclip.left};
        double pts_dst_y[4] = {dstpt[0].y - rcclip.top, dstpt[1].y - rcclip.top,
                               dstpt[5].y - rcclip.top, dstpt[2].y - rcclip.top};
        int src_img_w = src->GetWidth(), src_img_h = src->GetHeight();
        if (isSrcRect)
        {
            tTVPRect rcsrc(0x7FFFFFFF, 0x7FFFFFFF, -1, -1);
            for (int i = 0; i < 4; ++i)
            {
                tjs_int x = (tjs_int)pts_src_x[i];
                if (x < rcsrc.left)
                    rcsrc.left = x;
                if (++x > rcsrc.right)
                    rcsrc.right = x;
                tjs_int y = (tjs_int)pts_src_y[i];
                if (y < rcsrc.top)
                    rcsrc.top = y;
                if (++y > rcsrc.bottom)
                    rcsrc.bottom = y;
            }
            sdata += rcsrc.top * spitch + rcsrc.left * 4;
            for (int i = 0; i < 4; ++i)
            {
                pts_src_x[i] -= rcsrc.left;
                pts_src_y[i] -= rcsrc.top;
            }
            if (rcsrc.right > src_img_w)
                rcsrc.set_width(src_img_w - rcsrc.left);
            if (rcsrc.bottom > src_img_h)
                rcsrc.set_height(src_img_h - rcsrc.top);
            src_img_w = rcsrc.get_width();
            src_img_h = rcsrc.get_height();
        }
        int dst_img_w = rcclip.get_width();
        int dst_img_h = rcclip.get_height();
        size_t dstPitch = (dst_img_w * 4 + 7) & ~7;
        uint8_t* dstData = new uint8_t[dstPitch * dst_img_h];
        double perspMat[8];
        TVPImageUtils::GetPerspectiveTransform(pts_src_x, pts_src_y, pts_dst_x, pts_dst_y,
                                               perspMat);
        TVPImageUtils::WarpPerspectiveRGBA(sdata, src_img_w, src_img_h, spitch, dstData, dst_img_w,
                                           dst_img_h, (int)dstPitch, perspMat,
                                           stretchMode[StretchType]);
        iTVPTexture2D* tmp = new tTVPSoftwareTexture2D_static(dstData, (int)dstPitch, dst_img_w,
                                                              dst_img_h, TVPTextureFormat::RGBA);
        tTVPRect rc(0, 0, dst_img_w, dst_img_h);
        ((tTVPRenderMethod_Software*)method)
            ->DoRender(target, rcclip, target, rcclip, tmp, rc, nullptr, rc);
        tmp->Release();
        delete[] dstData;
    }

    typedef TVP_GL_FUNC_PTR_DECL(
        void,
        tTVPStretchFunction,
        (tjs_uint32 * dest, tjs_int len, const tjs_uint32* src, tjs_int srcstart, tjs_int srcstep));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPStretchWithOpacityFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int len,
                                  const tjs_uint32* src,
                                  tjs_int srcstart,
                                  tjs_int srcstep,
                                  tjs_int opa));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPBilinearStretchFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int destlen,
                                  const tjs_uint32* src1,
                                  const tjs_uint32* src2,
                                  tjs_int blend_y,
                                  tjs_int srcstart,
                                  tjs_int srcstep));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPBilinearStretchWithOpacityFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int destlen,
                                  const tjs_uint32* src1,
                                  const tjs_uint32* src2,
                                  tjs_int blend_y,
                                  tjs_int srcstart,
                                  tjs_int srcstep,
                                  tjs_int opa));

    class tTVPBilinearStretchFunctionObject
    {
    protected:
        tTVPBilinearStretchFunction Func;

    public:
        tTVPBilinearStretchFunctionObject(tTVPBilinearStretchFunction func) : Func(func) { ; }
        void operator()(tjs_uint32* dest,
                        tjs_int destlen,
                        const tjs_uint32* src1,
                        const tjs_uint32* src2,
                        tjs_int blend_y,
                        tjs_int srcstart,
                        tjs_int srcstep)
        {
            Func(dest, destlen, src1, src2, blend_y, srcstart, srcstep);
        }
    };
    class tTVPBilinearStretchWithOpacityFunctionObject
    {
    protected:
        tTVPBilinearStretchWithOpacityFunction Func;
        tjs_int Opacity;

    public:
        tTVPBilinearStretchWithOpacityFunctionObject(tTVPBilinearStretchWithOpacityFunction func,
                                                     tjs_int opa)
          : Func(func),
            Opacity(opa)
        {
            ;
        }
        void operator()(tjs_uint32* dest,
                        tjs_int destlen,
                        const tjs_uint32* src1,
                        const tjs_uint32* src2,
                        tjs_int blend_y,
                        tjs_int srcstart,
                        tjs_int srcstep)
        {
            Func(dest, destlen, src1, src2, blend_y, srcstart, srcstep, Opacity);
        }
    };

#define TVP_DEFINE_BILINEAR_STRETCH_FUNCTION(func, one) \
    class t##func##FunctionObject : public tTVPBilinearStretchFunctionObject \
    { \
    public: \
        t##func##FunctionObject() : tTVPBilinearStretchFunctionObject(func) \
        { \
            ; \
        } \
        void DoOnePixel(tjs_uint32* dest, tjs_uint32 color) \
        { \
            one; \
        } \
    };

#define TVP_DEFINE_BILINEAR_STRETCH_WITH_OPACITY_FUNCTION(func, one) \
    class t##func##FunctionObject : public tTVPBilinearStretchWithOpacityFunctionObject \
    { \
    public: \
        t##func##FunctionObject(tjs_int opa) \
          : tTVPBilinearStretchWithOpacityFunctionObject(func, opa) \
        { \
            ; \
        } \
        void DoOnePixel(tjs_uint32* dest, tjs_uint32 color) \
        { \
            one; \
        } \
    };

    // declare streting function object for bilinear interpolation
    TVP_DEFINE_BILINEAR_STRETCH_FUNCTION(TVPInterpStretchCopy, *dest = color);

    TVP_DEFINE_BILINEAR_STRETCH_WITH_OPACITY_FUNCTION(TVPInterpStretchConstAlphaBlend,
                                                      *dest = TVPBlendARGB(*dest, color, Opacity));

    TVP_DEFINE_BILINEAR_STRETCH_FUNCTION(TVPInterpStretchAdditiveAlphaBlend,
                                         *dest = TVPAddAlphaBlend_n_a(*dest, color));

    TVP_DEFINE_BILINEAR_STRETCH_WITH_OPACITY_FUNCTION(TVPInterpStretchAdditiveAlphaBlend_o,
                                                      *dest = TVPAddAlphaBlend_n_a_o(*dest,
                                                                                     color,
                                                                                     Opacity));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPAffineFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int len,
                                  const tjs_uint32* src,
                                  tjs_int sx,
                                  tjs_int sy,
                                  tjs_int stepx,
                                  tjs_int stepy,
                                  tjs_int srcpitch));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPAffineWithOpacityFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int len,
                                  const tjs_uint32* src,
                                  tjs_int sx,
                                  tjs_int sy,
                                  tjs_int stepx,
                                  tjs_int stepy,
                                  tjs_int srcpitch,
                                  tjs_int opa));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPBilinearAffineFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int len,
                                  const tjs_uint32* src,
                                  tjs_int sx,
                                  tjs_int sy,
                                  tjs_int stepx,
                                  tjs_int stepy,
                                  tjs_int srcpitch));
    typedef TVP_GL_FUNC_PTR_DECL(void,
                                 tTVPBilinearAffineWithOpacityFunction,
                                 (tjs_uint32 * dest,
                                  tjs_int len,
                                  const tjs_uint32* src,
                                  tjs_int sx,
                                  tjs_int sy,
                                  tjs_int stepx,
                                  tjs_int stepy,
                                  tjs_int srcpitch,
                                  tjs_int opa));

    // declare affine function object class
    class tTVPAffineFunctionObject
    {
        tTVPAffineFunction Func;

    public:
        tTVPAffineFunctionObject(tTVPAffineFunction func) : Func(func) { ; }
        void operator()(tjs_uint32* dest,
                        tjs_int len,
                        const tjs_uint32* src,
                        tjs_int sx,
                        tjs_int sy,
                        tjs_int stepx,
                        tjs_int stepy,
                        tjs_int srcpitch)
        {
            Func(dest, len, src, sx, sy, stepx, stepy, srcpitch);
        }
    };

    class tTVPAffineWithOpacityFunctionObject
    {
        tTVPAffineWithOpacityFunction Func;
        tjs_int Opacity;

    public:
        tTVPAffineWithOpacityFunctionObject(tTVPAffineWithOpacityFunction func, tjs_int opa)
          : Func(func),
            Opacity(opa)
        {
            ;
        }
        void operator()(tjs_uint32* dest,
                        tjs_int len,
                        const tjs_uint32* src,
                        tjs_int sx,
                        tjs_int sy,
                        tjs_int stepx,
                        tjs_int stepy,
                        tjs_int srcpitch)
        {
            Func(dest, len, src, sx, sy, stepx, stepy, srcpitch, Opacity);
        }
    };
    class tTVPBilinearAffineFunctionObject
    {
    protected:
        tTVPBilinearAffineFunction Func;

    public:
        tTVPBilinearAffineFunctionObject(tTVPBilinearAffineFunction func) : Func(func) { ; }
        void operator()(tjs_uint32* dest,
                        tjs_int len,
                        const tjs_uint32* src,
                        tjs_int sx,
                        tjs_int sy,
                        tjs_int stepx,
                        tjs_int stepy,
                        tjs_int srcpitch)
        {
            Func(dest, len, src, sx, sy, stepx, stepy, srcpitch);
        }
    };

#define TVP_DEFINE_BILINEAR_AFFINE_FUNCTION(func, one) \
    class t##func##FunctionObject : public tTVPBilinearAffineFunctionObject \
    { \
    public: \
        t##func##FunctionObject() : tTVPBilinearAffineFunctionObject(func) \
        { \
            ; \
        } \
        void DoOnePixel(tjs_uint32* dest, tjs_uint32 color) \
        { \
            one; \
        } \
    };

    class tTVPBilinearAffineWithOpacityFunctionObject
    {
    protected:
        tTVPBilinearAffineWithOpacityFunction Func;
        tjs_int Opacity;

    public:
        tTVPBilinearAffineWithOpacityFunctionObject(tTVPBilinearAffineWithOpacityFunction func,
                                                    tjs_int opa)
          : Func(func),
            Opacity(opa)
        {
            ;
        }
        void operator()(tjs_uint32* dest,
                        tjs_int len,
                        const tjs_uint32* src,
                        tjs_int sx,
                        tjs_int sy,
                        tjs_int stepx,
                        tjs_int stepy,
                        tjs_int srcpitch)
        {
            Func(dest, len, src, sx, sy, stepx, stepy, srcpitch, Opacity);
        }
    };

#define TVP_DEFINE_BILINEAR_AFFINE_WITH_OPACITY_FUNCTION(func, one) \
    class t##func##FunctionObject : public tTVPBilinearAffineWithOpacityFunctionObject \
    { \
    public: \
        t##func##FunctionObject(tjs_int opa) \
          : tTVPBilinearAffineWithOpacityFunctionObject(func, opa) \
        { \
            ; \
        } \
        void DoOnePixel(tjs_uint32* dest, tjs_uint32 color) \
        { \
            one; \
        } \
    };
    TVP_DEFINE_BILINEAR_AFFINE_FUNCTION(TVPInterpLinTransCopy, *dest = color);

    TVP_DEFINE_BILINEAR_AFFINE_WITH_OPACITY_FUNCTION(TVPInterpLinTransConstAlphaBlend,
                                                     *dest = TVPBlendARGB(*dest, color, Opacity));

    TVP_DEFINE_BILINEAR_AFFINE_FUNCTION(TVPInterpLinTransAdditiveAlphaBlend,
                                        *dest = TVPAddAlphaBlend_n_a(*dest, color));

    TVP_DEFINE_BILINEAR_AFFINE_WITH_OPACITY_FUNCTION(TVPInterpLinTransAdditiveAlphaBlend_o,
                                                     *dest = TVPAddAlphaBlend_n_a_o(*dest,
                                                                                    color,
                                                                                    Opacity));

    template<typename tFuncStretch, typename tFuncAffine>
    static void TVPDoBilinearAffineLoop(tFuncStretch stretch,
                                        tFuncAffine affine,
                                        tjs_int sxs,
                                        tjs_int sys,
                                        tjs_uint8* dest,
                                        tjs_int l,
                                        tjs_int len,
                                        const tjs_uint8* src,
                                        tjs_int srcpitch,
                                        tjs_int sxl,
                                        tjs_int syl,
                                        const tTVPRect& srccliprect,
                                        const tTVPRect& srcrect)
    {
        // bilinear interpolation copy
        tjs_int len_remain = len;
        tjs_int spx, spy;
        tjs_int sx, sy;
        tjs_uint32* dp;

        // skip "out of source rectangle" points
        // from last point
        sxl += 32768; // do +0.5 to rounding
        syl += 32768; // do +0.5 to rounding

        dp = (tjs_uint32*)dest + l + len - 1;
        spx = (len - 1) * sxs + sxl;
        spy = (len - 1) * sys + syl;

        while (len_remain > 0)
        {
            sx = spx >> 16;
            sy = spy >> 16;
            if (sx >= srcrect.left && sx < srcrect.right && sy >= srcrect.top &&
                sy < srcrect.bottom)
                break;
            dp--;
            spx -= sxs;
            spy -= sys;
            len_remain--;
        }

        // from first point
        spx = sxl;
        spy = syl;
        dp = (tjs_uint32*)dest + l;

        while (len_remain > 0)
        {
            sx = spx >> 16;
            sy = spy >> 16;
            if (sx >= srcrect.left && sx < srcrect.right && sy >= srcrect.top &&
                sy < srcrect.bottom)
                break;
            dp++;
            l++; // step l forward
            spx += sxs;
            spy += sys;
            len_remain--;
        }

        sxl = spx;
        syl = spy;

        sxl -= 32768; // take back the original
        syl -= 32768; // take back the original

#define FIX_SX_SY \
    if (sx < srccliprect.left) \
        sx = srccliprect.left, fixed_count++; \
    if (sx >= srccliprect.right) \
        sx = srccliprect.right - 1, fixed_count++; \
    if (sy < srccliprect.top) \
        sy = srccliprect.top, fixed_count++; \
    if (sy >= srccliprect.bottom) \
        sy = srccliprect.bottom - 1, fixed_count++;

        // from last point
        spx = (len_remain - 1) * sxs + sxl /* - 32768*/;
        spy = (len_remain - 1) * sys + syl /* - 32768*/;
        dp = (tjs_uint32*)dest + l + len_remain - 1;

        while (len_remain > 0)
        {
            tjs_int fixed_count = 0;
            tjs_uint32 c00, c01, c10, c11;
            tjs_int blend_x, blend_y;

            sx = (spx >> 16);
            sy = (spy >> 16);
            FIX_SX_SY
            c00 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            sx = (spx >> 16) + 1;
            sy = (spy >> 16);
            FIX_SX_SY
            c01 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            sx = (spx >> 16);
            sy = (spy >> 16) + 1;
            FIX_SX_SY
            c10 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            sx = (spx >> 16) + 1;
            sy = (spy >> 16) + 1;
            FIX_SX_SY
            c11 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            if (!fixed_count)
                break;

            blend_x = (spx & 0xffff) >> 8;
            blend_x += blend_x >> 7; // adjust blend ratio
            blend_y = (spy & 0xffff) >> 8;
            blend_y += blend_y >> 7;

            affine.DoOnePixel(dp, TVPBlendARGB(TVPBlendARGB(c00, c01, blend_x),
                                               TVPBlendARGB(c10, c11, blend_x), blend_y));

            dp--;
            spx -= sxs;
            spy -= sys;
            len_remain--;
        }

        // from first point
        spx = sxl /* - 32768*/;
        spy = syl /* - 32768*/;
        dp = (tjs_uint32*)dest + l;

        while (len_remain > 0)
        {
            tjs_int fixed_count = 0;
            tjs_uint32 c00, c01, c10, c11;
            tjs_int blend_x, blend_y;

            sx = (spx >> 16);
            sy = (spy >> 16);
            FIX_SX_SY
            c00 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            sx = (spx >> 16) + 1;
            sy = (spy >> 16);
            FIX_SX_SY
            c01 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            sx = (spx >> 16);
            sy = (spy >> 16) + 1;
            FIX_SX_SY
            c10 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            sx = (spx >> 16) + 1;
            sy = (spy >> 16) + 1;
            FIX_SX_SY
            c11 = *((const tjs_uint32*)(src + sy * srcpitch) + sx);

            if (!fixed_count)
                break;

            blend_x = (spx & 0xffff) >> 8;
            blend_x += blend_x >> 7; // adjust blend ratio
            blend_y = (spy & 0xffff) >> 8;
            blend_y += blend_y >> 7;

            affine.DoOnePixel(dp, TVPBlendARGB(TVPBlendARGB(c00, c01, blend_x),
                                               TVPBlendARGB(c10, c11, blend_x), blend_y));

            dp++;
            spx += sxs;
            spy += sys;
            len_remain--;
        }

        if (len_remain > 0)
        {
            // do center part (this may takes most time)
            if (sys == 0)
            {
                // do stretch
                const tjs_uint8* l1 = src + (spy >> 16) * srcpitch;
                const tjs_uint8* l2 = l1 + srcpitch;
                stretch(dp, len_remain, (const tjs_uint32*)l1, (const tjs_uint32*)l2,
                        (spy & 0xffff) >> 8, spx, sxs);
            }
            else
            {
                // do affine
                affine(dp, len_remain, (tjs_uint32*)src, spx, spy, sxs, sys, srcpitch);
            }
        }
    }
    template<typename tFuncStretch, typename tFuncAffine>
    static void TVPDoAffineLoop(tFuncStretch stretch,
                                tFuncAffine affine,
                                tjs_int sxs,
                                tjs_int sys,
                                tjs_uint8* dest,
                                tjs_int l,
                                tjs_int len,
                                const tjs_uint8* src,
                                tjs_int srcpitch,
                                tjs_int sxl,
                                tjs_int syl,
                                const tTVPRect& srcrect)
    {
        tjs_int len_remain = len;

        // skip "out of source rectangle" points
        // from last point
        sxl += 32768; // do +0.5 to rounding
        syl += 32768; // do +0.5 to rounding

        tjs_int spx, spy;
        tjs_uint32* dp;
        dp = (tjs_uint32*)dest + l + len - 1;
        spx = (len - 1) * sxs + sxl;
        spy = (len - 1) * sys + syl;

        while (len_remain > 0)
        {
            tjs_int sx, sy;
            sx = spx >> 16;
            sy = spy >> 16;
            if (sx >= srcrect.left && sx < srcrect.right && sy >= srcrect.top &&
                sy < srcrect.bottom)
                break;
            dp--;
            spx -= sxs;
            spy -= sys;
            len_remain--;
        }

        // from first point
        spx = sxl;
        spy = syl;
        dp = (tjs_uint32*)dest + l;

        while (len_remain > 0)
        {
            tjs_int sx, sy;
            sx = spx >> 16;
            sy = spy >> 16;
            if (sx >= srcrect.left && sx < srcrect.right && sy >= srcrect.top &&
                sy < srcrect.bottom)
                break;
            dp++;
            spx += sxs;
            spy += sys;
            len_remain--;
        }

        if (len_remain > 0)
        {
            // transfer a line
            if (sys == 0)
                stretch(dp, len_remain, (tjs_uint32*)(src + (spy >> 16) * srcpitch), spx, sxs);
            else
                affine(dp, len_remain, (tjs_uint32*)src, spx, spy, sxs, sys, srcpitch);
        }
    }
    // declare stretching function object class
    class tTVPStretchFunctionObject
    {
        tTVPStretchFunction Func;

    public:
        tTVPStretchFunctionObject(tTVPStretchFunction func) : Func(func) { ; }
        void operator()(
            tjs_uint32* dest, tjs_int len, const tjs_uint32* src, tjs_int srcstart, tjs_int srcstep)
        {
            Func(dest, len, src, srcstart, srcstep);
        }
    };
    class tTVPStretchWithOpacityFunctionObject
    {
        tTVPStretchWithOpacityFunction Func;
        tjs_int Opacity;

    public:
        tTVPStretchWithOpacityFunctionObject(tTVPStretchWithOpacityFunction func, tjs_int opa)
          : Func(func),
            Opacity(opa)
        {
            ;
        }
        void operator()(
            tjs_uint32* dest, tjs_int len, const tjs_uint32* src, tjs_int srcstart, tjs_int srcstep)
        {
            Func(dest, len, src, srcstart, srcstep, Opacity);
        }
    };

    // Rasterizes `refrect` (source pixels) onto a destination parallelogram
    // given by q[0..2] = destination corners of the source rect TL/TR/BL
    // (BR = q[1] - q[0] + q[2]). Source sampling uses 16.16 fixed-point
    // stepping: one span per destination scanline, each row handed to the
    // method's row loop (nearest or bilinear).
    int InternalAffineQuadBlt(tTVPRect destrect,
                              tTVPRect refrect,
                              tTVPRect srcrect,
                              iTVPTexture2D* _src,
                              iTVPTexture2D* dst,
                              const tTVPPointD* q,
                              const TAffuncFunc& affineloop)
    {
        int sw = _src->GetWidth(), sh = _src->GetHeight();
        int dw = dst->GetWidth(), dh = dst->GetHeight();
        if (refrect.left >= refrect.right || refrect.top >= refrect.bottom)
            return 1;
        if (refrect.left < 0 || refrect.top < 0 || refrect.right > sw || refrect.bottom > sh)
            TVPThrowExceptionMessage(TVPOutOfRectangle);

        double p0x = q[0].x, p0y = q[0].y;
        double p1x = q[1].x, p1y = q[1].y;
        double p2x = q[2].x, p2y = q[2].y;
        double p3x = p1x - p0x + p2x;
        double p3y = p1y - p0y + p2y;

        double e1x = p1x - p0x, e1y = p1y - p0y;
        double e2x = p2x - p0x, e2y = p2y - p0y;
        double det = e1x * e2y - e2x * e1y;
        if (det > -1e-9 && det < 1e-9)
            return 0; // degenerate (zero-area) destination quad

        double W = (double)(refrect.right - refrect.left);
        double H = (double)(refrect.bottom - refrect.top);
        // Inverse affine: destination pixel center -> source corner-space coord.
        double inv_ux = e2y * W / det;  // d(src_x)/d(dest_x)
        double inv_uy = -e2x * W / det; // d(src_x)/d(dest_y)
        double inv_vx = -e1y * H / det; // d(src_y)/d(dest_x)
        double inv_vy = e1x * H / det;  // d(src_y)/d(dest_y)
        double src_x0 = (double)refrect.left - 0.5 - (inv_ux * p0x + inv_uy * p0y);
        double src_y0 = (double)refrect.top - 0.5 - (inv_vx * p0x + inv_vy * p0y);

        tjs_int sxs = (tjs_int)(inv_ux * 65536.0);
        tjs_int sys = (tjs_int)(inv_vx * 65536.0);

        if (destrect.left < 0)
            destrect.left = 0;
        if (destrect.top < 0)
            destrect.top = 0;
        if (destrect.right > dw)
            destrect.right = dw;
        if (destrect.bottom > dh)
            destrect.bottom = dh;
        if (destrect.left >= destrect.right || destrect.top >= destrect.bottom)
            return 1;

        double ymin = p0y, ymax = p0y;
        if (p1y < ymin) ymin = p1y;
        if (p1y > ymax) ymax = p1y;
        if (p2y < ymin) ymin = p2y;
        if (p2y > ymax) ymax = p2y;
        if (p3y < ymin) ymin = p3y;
        if (p3y > ymax) ymax = p3y;
        tjs_int ystart = (tjs_int)std::ceil(ymin - 1e-6);
        tjs_int yend = (tjs_int)std::ceil(ymax - 1e-6);
        if (ystart < destrect.top)
            ystart = destrect.top;
        if (yend > destrect.bottom)
            yend = destrect.bottom;
        if (ystart >= yend)
            return 0;

        tTVPRect srccliprect;
        if (StretchType & stRefNoClip)
            srccliprect.left = 0, srccliprect.top = 0, srccliprect.right = sw,
            srccliprect.bottom = sh;
        else
            srccliprect = srcrect;

        tjs_int destpitch = dst->GetPitch();
        tjs_int srcpitch = _src->GetPitch();
        tjs_uint8* dest0 = (tjs_uint8*)dst->GetScanLineForWrite(ystart);
        const tjs_uint8* src = (const tjs_uint8*)_src->GetScanLineForRead(0);
        if (!dest0 || !src)
            return 0;

        struct Edge
        {
            double x0, y0, dxdy, ymin, ymax;
            double hx0, hx1;
            bool horiz;
        };
        const double qx[4] = {p0x, p1x, p3x, p2x}; // TL, TR, BR, BL
        const double qy[4] = {p0y, p1y, p3y, p2y};
        Edge edges[4];
        for (int i = 0; i < 4; i++)
        {
            int j = (i + 1) & 3;
            double x0 = qx[i], y0 = qy[i], x1 = qx[j], y1 = qy[j];
            Edge& e = edges[i];
            e.x0 = x0;
            e.y0 = y0;
            if (y0 == y1)
            {
                e.horiz = true;
                e.dxdy = 0.0;
                e.ymin = e.ymax = y0;
                e.hx0 = x0 < x1 ? x0 : x1;
                e.hx1 = x0 < x1 ? x1 : x0;
            }
            else
            {
                e.horiz = false;
                e.dxdy = (x1 - x0) / (y1 - y0);
                e.ymin = y0 < y1 ? y0 : y1;
                e.ymax = y0 < y1 ? y1 : y0;
                e.hx0 = e.hx1 = 0.0;
            }
        }

        auto draw_rows = [&](tjs_int rowBegin, tjs_int rowEnd)
        {
            tjs_uint8* dest = dest0 + (size_t)(rowBegin - ystart) * destpitch;
            for (tjs_int y = rowBegin; y < rowEnd; y++, dest += destpitch)
            {
                double yy = (double)y;
                double xmin = 1e30, xmax = -1e30;
                for (int i = 0; i < 4; i++)
                {
                    const Edge& e = edges[i];
                    if (e.horiz)
                    {
                        if (yy == e.y0)
                        {
                            if (e.hx0 < xmin)
                                xmin = e.hx0;
                            if (e.hx1 > xmax)
                                xmax = e.hx1;
                        }
                    }
                    else if (yy >= e.ymin && yy <= e.ymax)
                    {
                        double xi = e.x0 + (yy - e.y0) * e.dxdy;
                        if (xi < xmin)
                            xmin = xi;
                        if (xi > xmax)
                            xmax = xi;
                    }
                }
                if (!(xmin < xmax))
                    continue;
                tjs_int l = (tjs_int)std::ceil(xmin - 1e-6);
                tjs_int r = (tjs_int)std::ceil(xmax - 1e-6);
                if (l < destrect.left)
                    l = destrect.left;
                if (r > destrect.right)
                    r = destrect.right;
                if (l >= r)
                    continue;
                double sx = src_x0 + inv_ux * (double)l + inv_uy * yy;
                double sy = src_y0 + inv_vx * (double)l + inv_vy * yy;
                tjs_int sxl = (tjs_int)(sx * 65536.0);
                tjs_int syl = (tjs_int)(sy * 65536.0);
                affineloop(sxs, sys, dest, l, r - l, src, srcpitch, sxl, syl, srccliprect,
                           srcrect);
            }
        };

        tjs_int rows = yend - ystart;
        tjs_int taskNum = TVPGetThreadNum();
        if (taskNum > rows)
            taskNum = rows;
        if (taskNum <= 1)
        {
            draw_rows(ystart, yend);
        }
        else
        {
            TVPExecThreadTask(taskNum,
                              [&](int n)
                              {
                                  tjs_int begin = ystart + rows * n / taskNum;
                                  tjs_int end = ystart + rows * (n + 1) / taskNum;
                                  draw_rows(begin, end);
                              });
        }
        return 0;
    }

    virtual void OperatePerspective(iTVPRenderMethod* method,
                                    int nQuads,
                                    iTVPTexture2D* target,
                                    iTVPTexture2D* reftar,
                                    const tTVPRect& rcclip,
                                    const tTVPPointD* pttar /*quad*/,
                                    const tRenderTexQuadArray& textures) override
    {
        assert(textures.size() == 1);
        for (int i = 0; i < textures.size(); ++i)
        {
            textures[i].first->GetScanLineForRead(0); // prepare pixel data for compressed texture
        }
        iTVPTexture2D* dst = target;
        const tTVPPointD* dstpt = pttar;
        iTVPTexture2D* src = textures[0].first;
        const tTVPPointD* srcpt = textures[0].second;
        for (int i = 0; i < nQuads; ++i)
        {
            bool isSrcRect = // route for square rect
                isDoubleEqual(srcpt[0].y, srcpt[1].y) && isDoubleEqual(srcpt[1].x, srcpt[3].x) &&
                isDoubleEqual(srcpt[0].x, srcpt[2].x) && isDoubleEqual(srcpt[2].y, srcpt[3].y) &&
                isDoubleEqual(dstpt[0].y, dstpt[1].y) && isDoubleEqual(dstpt[1].x, dstpt[3].x) &&
                isDoubleEqual(dstpt[0].x, dstpt[2].x) && isDoubleEqual(dstpt[2].y, dstpt[3].y);
            bool processed = false;

            if (isSrcRect)
                do
                {
                    tTVPRect dstrect(dstpt[0].x, dstpt[0].y, dstpt[2].x, dstpt[2].y);
                    tTVPRect refrect(srcpt[0].x, srcpt[0].y, srcpt[2].x, srcpt[2].y);
                    if (dstrect.left > dstrect.right || dstrect.top > dstrect.bottom ||
                        refrect.left > refrect.right || refrect.top > refrect.bottom)
                        break;
                    const tTVPRect& cr = rcclip;

                    if (refrect.right < refrect.left && dstrect.right < dstrect.left)
                    {
                        std::swap(refrect.left, refrect.right);
                        std::swap(dstrect.left, dstrect.right);
                    }
                    if (refrect.bottom < refrect.top && dstrect.bottom < dstrect.top)
                    {
                        std::swap(refrect.bottom, refrect.top);
                        std::swap(dstrect.bottom, dstrect.top);
                    }
                    tTVPRect rcdest;
                    if (TVPIntersectRect(&rcdest, cr, dstrect))
                    {
                        tjs_int dw = dstrect.get_width(), dh = dstrect.get_height();
                        tjs_int rw = refrect.get_width(), rh = refrect.get_height();

                        if (rcdest.left > dstrect.left)
                        {
                            refrect.left += (float)rw / dw * (rcdest.left - dstrect.left);
                        }
                        if (rcdest.right < dstrect.right)
                        {
                            refrect.right -= (float)rw / dw * (dstrect.right - rcdest.right);
                        }
                        if (rcdest.top > dstrect.top)
                        {
                            refrect.top += (float)rh / dh * (rcdest.top - dstrect.top);
                        }
                        if (rcdest.bottom < dstrect.bottom)
                        {
                            refrect.bottom -= (float)rh / dh * (dstrect.bottom - rcdest.bottom);
                        }
                        OperateRect(method, target, rcdest, src, refrect);
                        processed = true;
                    }
                } while (false);
            if (!processed)
            {
                const uint8_t* sdata;
                int spitch = src->GetPitch();
                sdata = (const uint8_t*)src->GetPixelData();
                int dst_img_w = rcclip.get_width(), dst_img_h = rcclip.get_height();
                size_t dstPitch = (dst_img_w * 4 + 7) & ~7;
                uint8_t* dstData = new uint8_t[dstPitch * dst_img_h];
                int src_img_w = src->GetWidth(), src_img_h = src->GetHeight();

                // upper-left, upper-right, bottom-right, bottom-left
                double pts_src_x[4] = { srcpt[0].x, srcpt[1].x + 1, srcpt[3].x + 1, srcpt[2].x };
                double pts_src_y[4] = { srcpt[0].y, srcpt[1].y, srcpt[3].y + 1, srcpt[2].y + 1 };
                double pts_dst_x[4] = { dstpt[0].x - rcclip.left, dstpt[1].x - rcclip.left, dstpt[3].x - rcclip.left, dstpt[2].x - rcclip.left };
                double pts_dst_y[4] = { dstpt[0].y - rcclip.top, dstpt[1].y - rcclip.top, dstpt[3].y - rcclip.top, dstpt[2].y - rcclip.top };

                double perspMat[8];
                TVPImageUtils::GetPerspectiveTransform(pts_src_x, pts_src_y, pts_dst_x, pts_dst_y, perspMat);
                TVPImageUtils::WarpPerspectiveRGBA(
                    sdata, src_img_w, src_img_h, spitch,
                    dstData, dst_img_w, dst_img_h, (int)dstPitch,
                    perspMat, stretchMode[StretchType]);

                iTVPTexture2D* tmp = new tTVPSoftwareTexture2D_static(
                    dstData, (int)dstPitch, dst_img_w, dst_img_h, TVPTextureFormat::RGBA);
                tTVPRect rc(0, 0, dst_img_w, dst_img_h);

                ((tTVPRenderMethod_Software*)method)
                    ->DoRender(target, rcclip, target, rcclip, tmp, rc, nullptr, rc);
                tmp->Release();
                delete[] dstData;
            }

            dstpt += 4;
            srcpt += 4;
        }
    }
};

static std::map<ttstr, std::pair<iTVPRenderManager* (*)(), iTVPRenderManager*>>*
    _RenderManagerFactory;

void TVPRegisterRenderManager(const char* name, iTVPRenderManager* (*func)())
{
    if (!_RenderManagerFactory)
        _RenderManagerFactory =
            new std::map<ttstr, std::pair<iTVPRenderManager* (*)(), iTVPRenderManager*>>;
    _RenderManagerFactory->emplace(name, std::make_pair(func, nullptr));
}

iTVPRenderManager* TVPGetRenderManager(const ttstr& name)
{
    auto it = _RenderManagerFactory->find(name);
    if (it == _RenderManagerFactory->end())
    {
        TVPThrowExceptionMessage(TJS_N("unsupported renderer %1"), name);
    }
    if (it->second.second)
    {
        return it->second.second;
    }
    iTVPRenderManager* mgr = it->second.first();
    mgr->Initialize();
    it->second.second = mgr;
    return mgr;
}

static iTVPRenderManager*& GetCurrentRenderManagerRef()
{
    // 函数内静态：插件（DrawDeviceD3D 等）可经 TVPSetRenderManager 注入
    // GPU 渲染管理器；置 nullptr 恢复默认软件渲染
    static iTVPRenderManager* _RenderManager = nullptr;
    return _RenderManager;
}

iTVPRenderManager* TVPGetRenderManager()
{
    iTVPRenderManager*& mgr = GetCurrentRenderManagerRef();
    if (!mgr)
    {
        ttstr str = "software";
        mgr = TVPGetRenderManager(str);
    }
    return mgr;
}

void TVPSetRenderManager(iTVPRenderManager* mgr)
{
    GetCurrentRenderManagerRef() = mgr;
}

bool TVPIsSoftwareRenderManager()
{
    // 动态查询（不再缓存），以便插件运行时切换 GPU 渲染管理器后
    // 脚本层（tjsNativeLayer::IsGPU）立即生效
    return TVPGetRenderManager()->IsSoftware();
}

iTVPRenderManager* TVPGetSoftwareRenderManager()
{ // for province image process
    static tTVPSoftwareRenderManager* mgr = new tTVPSoftwareRenderManager;
    return mgr;
}

static class __tTVPSoftwareRenderManagerAutoReigster
{
public:
    __tTVPSoftwareRenderManagerAutoReigster()
    {
        TVPRegisterRenderManager("software", TVPGetSoftwareRenderManager);
    }
} __tTVPSoftwareRenderManagerAutoReigster_instance;
