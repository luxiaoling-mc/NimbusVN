#pragma once

// 录制式显示列表：层树先扁平化成绘制项流（RenderPlan），再一次性录制成
// 顶点/索引缓冲 + 命令流，最后统一提交给后端。相邻同纹理且中间没有状态
// 切换的绘制合并成一条 Draw，把逐项状态调用压缩成少量批量绘制。
//
// 命令流是自描述的（目标/裁剪/清屏都是显式命令），执行端不依赖录制时的
// 后端状态；静态帧可复用录制结果，动态帧按需重录。

#include <cstdint>
#include <vector>

#include "core/render/backend.h"

namespace oa::render {

struct RenderCommand {
    enum class Kind : uint8_t {
        SetTarget, // texture = render target (nullptr = window)
        Clear,     // rgba = clear color（不带混合）
        SetClip,   // clip = 裁剪矩形
        ClearClip, // 关裁剪
        Draw,      // texture + [first_vertex, +vertex_count) + [first_index, +index_count)
    };
    Kind kind = Kind::Draw;
    TextureRef texture = nullptr; // SetTarget 目标 / Draw 纹理
    uint8_t rgba[4] = {0, 0, 0, 0}; // Clear
    IRect clip{};                   // SetClip
    BlendMode blend = BlendMode::Blend; // Draw 的混合覆写（默认 Blend）
    uint32_t first_vertex = 0;
    uint32_t vertex_count = 0;
    uint32_t first_index = 0;
    uint32_t index_count = 0;
};

class RenderList {
public:
    void clear();

    // ---- 录制：状态 ----
    void set_target(TextureRef target);
    void clear_target(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void set_clip(const IRect& clip);
    void clear_clip();

    // ---- 录制：几何 ----
    /// 一个四边形：v0=左上, v1=右上, v2=右下, v3=左下。
    void draw_quad(TextureRef tex, const Vertex& v0, const Vertex& v1,
                   const Vertex& v2, const Vertex& v3,
                   BlendMode blend = BlendMode::Blend);
    /// 三角网格（index 为 0 基、相对 verts；index 为空时按顺序绘制）。
    void draw_mesh(TextureRef tex, const Vertex* verts, int nverts,
                   const int* indices, int nindices,
                   BlendMode blend = BlendMode::Blend);

    const std::vector<RenderCommand>& commands() const { return commands_; }
    const std::vector<Vertex>& vertices() const { return vertices_; }
    const std::vector<int>& indices() const { return indices_; }
    bool empty() const { return commands_.empty(); }

private:
    void break_batch() { open_draw_ = kNoDraw; }
    /// 取得可追加的 Draw 命令（同纹理同混合则并入上一批，否则新开）。
    RenderCommand& open_batch(TextureRef tex, BlendMode blend, int nverts,
                              int nindices);

    static constexpr size_t kNoDraw = static_cast<size_t>(-1);
    std::vector<RenderCommand> commands_;
    std::vector<Vertex> vertices_;
    std::vector<int> indices_;
    size_t open_draw_ = kNoDraw;
};

/// 把录制好的命令流一次性提交给后端。
void execute_render_list(RenderBackend* backend, const RenderList& list);

} // namespace oa::render
