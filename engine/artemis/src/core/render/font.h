#pragma once

#include <vector>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>

#include "core/render/backend.h"
#include "core/render/layer.h" // Affine2
#include "core/render/text.h"
#include "core/fs/fs.h"

namespace oa::render {
class RenderHost;
}

extern "C" {
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_STROKER_H
#include FT_GLYPH_H
}

// Continuous stroke layer (FT_Stroker); details: docs/RENDERING.md.
namespace oa::render {
/// 描边栅格编码（工具 fontedge 对比用；引擎绘制固定走 Stroke）。
enum class EdgeEncoding { Stroke, Dilate };
/// Rasterise one stroke layer (alpha bitmap + bearing).
struct EdgeBitmap {
    std::vector<uint8_t> alpha; // w*h, 行优先
    int width = 0, height = 0;
    int left = 0; // = FT_BitmapGlyph.left（相对笔端）
    int top = 0;  // = FT_BitmapGlyph.top
};
bool raster_edge_alpha(FT_Library lib, FT_Stroker stroker, FT_Face face,
    int ppem, uint32_t cp, double width_px, EdgeEncoding enc, bool cover_fill,
    EdgeBitmap* out);
} // namespace oa::render

// Message-layer text rendering into the recorded RenderList.
namespace oa::render {

class RenderList;

struct FaceEntry {
    std::vector<uint8_t> bytes;
    FT_Face face = nullptr;
};
class FontSystem {
public:
    FontSystem(const oa::fs::IFileSystem* fs, oa::render::RenderHost* host,
               const oa::render::TextEngine* text);
    ~FontSystem();

    /// 后端注入：图集纹理的创建/销毁跟随后端生命周期。
    void set_backend(oa::render::RenderBackend* backend) { backend_ = backend; }
    /// 销毁图集纹理并清空字形缓存（后端关闭前调用）。
    void release_backend_resources();

    // 把一页字形录成图集四边形（世界变换/透明度在此烘焙进顶点），供
    // RenderList 一次性合批绘制。返回绘制的字形数。
    size_t record_text_layer(oa::render::RenderList* list,
        const oa::render::MessageLayer& ml,
        const oa::render::Affine2& world, double opacity);
    // Layout the current page: {max line width, height, last line width}.
    struct TextExtents { double width = 0; double height = 0; double line_width = 0; };
    TextExtents measure_text_extents(const oa::render::MessageLayer& ml) const;
    /// homing 等待图标锚点（消息层节点局部坐标，已含 ml.left/top/spacetop、
    /// 行高与对齐后的排版 x）：最后一行文本末尾；行尾放不下图标或页末是
    /// 换行时落到下一行行首。空页/无排版 → nullopt。
    std::optional<std::pair<double, double>> wait_icon_anchor_local(
        const oa::render::MessageLayer& ml) const;
    /// Diagnostics: whether the default text face resolved.
    bool default_face_loaded() const { return default_face != nullptr; }

    /// One glyph: advance, ink box, ascent, bearing.
    struct GlyphMeasure {
        double ppem = 0;     // FT 栅格像素尺寸
        double advance = 0;  // 笔端步进 px（h_advance 比例语义）
        double ink_w = 0;    // 墨迹宽 px（换行判定宽；空格等无墨迹字形为 0）
        double ink_h = 0;    // 墨迹高 px
        double ascent = 0;   // 基线以上 px（= sz·asc_fu/H；FT size ascender/64）
        double offset_x = 0; // 字形左 bearing（bitmap_left；offset_x=b.min.x）
        double offset_y = 0; // ascent − bitmap_top
    };
    GlyphMeasure measure_glyph(const FontDesc& f, uint32_t cp);
    /// layout_page metric callback.
    oa::render::CharMetrics metrics_for(const FontDesc& f, uint32_t cp);

private:
    /// Layout cache: unchanged inputs cost one hash (key covers all inputs).
    struct PageCacheEntry {
        uint64_t key = 0;
        oa::render::LaidPage page;
    };
    mutable std::unordered_map<std::string, PageCacheEntry> page_cache_;
    /// FNV-1a over every layout input.
    uint64_t layout_key(const oa::render::MessageLayer& ml) const;
    /// Cached laid-out page; re-lays only when an input changed.
    const oa::render::LaidPage& cached_page(const oa::render::MessageLayer& ml) const;
    FT_Face load_font_face(const std::string& logical);
    FT_Face face_for(const oa::render::FontDesc& f);
    // Metrics: advance / ink box / line height (fallback to font size).
    uint32_t utf8_next(const std::string& s, size_t& i);
    // Colour parse (RRGGBB / #RRGGBB / leading-zero Artemis form).
    std::optional<oa::render::Rgba> parse_rgb(const std::string& raw);
    oa::render::Rgba text_color(const oa::render::FontDesc& f);
    // Style colours; stroke uses raster_edge_alpha.
    void style_colors(const oa::render::FontDesc& f, oa::render::Rgba* shadow,
        oa::render::Rgba* outline);
    // Glyph metrics / ppem mapping; details: docs/RENDERING.md.
    static int raster_ppem(FT_Face face, double size);
    /// 图集里的一个字形槽：着色器按 UV 采样，位图尺寸即四边形像素尺寸。
    struct CachedGlyph {
        oa::render::TextureRef atlas = nullptr;
        float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
        int w = 0, h = 0;
        int bitmap_left = 0;
        int bitmap_top = 0;
    };
    CachedGlyph glyph_slot(FT_Face face, double size, uint32_t cp);
    /// Stroke slot; same origin grid as the fill slot.
    CachedGlyph edge_slot(FT_Face face, double size, uint32_t cp, double width_px);
    /// 把 alpha 位图（带 1px 边缘延伸）打包进图集页并上传子矩形。
    CachedGlyph atlas_add(const uint8_t* alpha, int pitch, int w, int h,
                          int bitmap_left, int bitmap_top);
    struct AtlasPage {
        oa::render::TextureRef tex = nullptr;
        int pen_x = 0;
        int pen_y = 0;
        int row_h = 0;
    };
    std::vector<AtlasPage> atlas_pages_;
    void atlas_reset();

private:
    FT_Library ft_lib = nullptr;
    FT_Stroker stroker_ = nullptr; // 连续描边（FT_Stroker_New(ft_lib)）
    std::map<std::string, FaceEntry> font_faces; // 逻辑 face → 已加载字体
    std::map<std::string, CachedGlyph> glyph_cache; // key face\tppem\tcp
    std::map<std::string, CachedGlyph> edge_cache;  // key face\tppem\tcp\tw\tenc

    // Default face.
    const std::string kDefaultFace = std::string(oa::render::kDefaultFontFile);
    FT_Face default_face = nullptr;

    oa::render::RenderBackend* backend_ = nullptr; // non-owning
    const oa::fs::IFileSystem* fs_;
    oa::render::RenderHost* host_ = nullptr;
    const oa::render::TextEngine* text_ = nullptr;
};
}
