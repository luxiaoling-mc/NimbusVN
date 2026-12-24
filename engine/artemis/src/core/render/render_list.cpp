#include "core/render/render_list.h"

#include <cstddef>

namespace oa::render {

void RenderList::clear()
{
    commands_.clear();
    vertices_.clear();
    indices_.clear();
    open_draw_ = kNoDraw;
}

void RenderList::set_target(TextureRef target)
{
    break_batch();
    RenderCommand c;
    c.kind = RenderCommand::Kind::SetTarget;
    c.texture = target;
    commands_.push_back(c);
}

void RenderList::clear_target(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    break_batch();
    RenderCommand c;
    c.kind = RenderCommand::Kind::Clear;
    c.rgba[0] = r;
    c.rgba[1] = g;
    c.rgba[2] = b;
    c.rgba[3] = a;
    commands_.push_back(c);
}

void RenderList::set_clip(const IRect& clip)
{
    break_batch();
    RenderCommand c;
    c.kind = RenderCommand::Kind::SetClip;
    c.clip = clip;
    commands_.push_back(c);
}

void RenderList::clear_clip()
{
    break_batch();
    RenderCommand c;
    c.kind = RenderCommand::Kind::ClearClip;
    commands_.push_back(c);
}

RenderCommand& RenderList::open_batch(TextureRef tex, BlendMode blend,
                                      int nverts, int nindices)
{
    if (open_draw_ != kNoDraw && open_draw_ + 1 == commands_.size()) {
        RenderCommand& last = commands_[open_draw_];
        if (last.kind == RenderCommand::Kind::Draw && last.texture == tex &&
            last.blend == blend) {
            last.vertex_count += uint32_t(nverts);
            last.index_count += uint32_t(nindices);
            return last;
        }
    }
    RenderCommand c;
    c.kind = RenderCommand::Kind::Draw;
    c.texture = tex;
    c.blend = blend;
    c.first_vertex = uint32_t(vertices_.size());
    c.vertex_count = uint32_t(nverts);
    c.first_index = uint32_t(indices_.size());
    c.index_count = uint32_t(nindices);
    commands_.push_back(c);
    open_draw_ = commands_.size() - 1;
    return commands_.back();
}

void RenderList::draw_quad(TextureRef tex, const Vertex& v0, const Vertex& v1,
                           const Vertex& v2, const Vertex& v3, BlendMode blend)
{
    RenderCommand& cmd = open_batch(tex, blend, 4, 6);
    const int base = int(cmd.vertex_count) - 4;
    vertices_.push_back(v0);
    vertices_.push_back(v1);
    vertices_.push_back(v2);
    vertices_.push_back(v3);
    indices_.push_back(base);
    indices_.push_back(base + 1);
    indices_.push_back(base + 2);
    indices_.push_back(base);
    indices_.push_back(base + 2);
    indices_.push_back(base + 3);
}

void RenderList::draw_mesh(TextureRef tex, const Vertex* verts, int nverts,
                           const int* indices, int nindices, BlendMode blend)
{
    if (!verts || nverts <= 0) return;
    const bool indexed = indices != nullptr && nindices > 0;
    const int count = indexed ? nindices : nverts;
    if (count <= 0) return;
    RenderCommand& cmd = open_batch(tex, blend, nverts, count);
    const int base = int(cmd.vertex_count) - nverts;
    vertices_.insert(vertices_.end(), verts, verts + nverts);
    if (indexed) {
        for (int i = 0; i < count; ++i) indices_.push_back(base + indices[i]);
    } else {
        for (int i = 0; i < count; ++i) indices_.push_back(base + i);
    }
}

void execute_render_list(RenderBackend* backend, const RenderList& list)
{
    if (!backend) return;
    const std::vector<Vertex>& verts = list.vertices();
    const std::vector<int>& idx = list.indices();
    for (const RenderCommand& c : list.commands()) {
        switch (c.kind) {
            case RenderCommand::Kind::SetTarget:
                backend->set_target(c.texture);
                break;
            case RenderCommand::Kind::Clear:
                backend->set_draw_blend(BlendMode::None);
                backend->set_draw_color(c.rgba[0], c.rgba[1], c.rgba[2], c.rgba[3]);
                backend->clear();
                backend->set_draw_blend(BlendMode::Blend);
                break;
            case RenderCommand::Kind::SetClip:
                backend->set_clip(c.clip);
                break;
            case RenderCommand::Kind::ClearClip:
                backend->clear_clip();
                break;
            case RenderCommand::Kind::Draw: {
                if (c.vertex_count == 0 || c.index_count == 0) break;
                const bool custom_blend = c.blend != BlendMode::Blend &&
                                          c.texture != nullptr;
                if (custom_blend) backend->set_texture_blend(c.texture, c.blend);
                backend->draw_geometry(
                    c.texture, verts.data() + c.first_vertex, int(c.vertex_count),
                    idx.data() + c.first_index, int(c.index_count));
                if (custom_blend)
                    backend->set_texture_blend(c.texture, BlendMode::Blend);
                break;
            }
        }
    }
}

} // namespace oa::render
