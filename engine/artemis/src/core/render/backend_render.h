#pragma once

// Render2DBackend: host 2D renderer backend. All drawing primitives go
// through the platform-neutral host renderer API in PlatformHost.h.

#include "core/render/backend.h"

#include <unordered_map>

namespace oa::render {

/// Host texture wrapper.
struct Render2DTexture : Texture {
    explicit Render2DTexture(void* t) : tex(t) {}
    void* tex = nullptr;
};

class Render2DBackend : public RenderBackend {
public:
    ~Render2DBackend() override;

    bool create(void* window, int stage_w, int stage_h,
                BackendInfo* info) override;
    void shutdown() override;
    const char* last_error() override;

    TextureRef current_target() override;
    void set_target(TextureRef t) override;
    bool clip_enabled() override;
    IRect clip_rect() override;
    void set_clip(const IRect& r) override;
    void clear_clip() override;

    void set_draw_blend(BlendMode m) override;
    void set_draw_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) override;
    void clear() override;
    void draw_texture(TextureRef t, const FRect* src, const FRect* dst) override;
    void draw_geometry(TextureRef t, const Vertex* verts, int nverts,
                       const int* indices, int nindices) override;
    void present() override;
    bool set_vsync(bool on) override;

    TextureRef create_texture(int w, int h, TextureAccess access) override;
    void destroy_texture(TextureRef t) override;
    void update_texture(TextureRef t, const uint8_t* rgba, int pitch) override;
    void update_texture_rect(TextureRef t, int x, int y, int w, int h,
                             const uint8_t* rgba, int pitch) override;
    bool lock_texture(TextureRef t, uint8_t** pixels, int* pitch) override;
    void unlock_texture(TextureRef t) override;
    bool texture_size(TextureRef t, float* w, float* h) override;
    void set_texture_blend(TextureRef t, BlendMode m) override;
    void set_texture_alpha_mod(TextureRef t, uint8_t a) override;
    void set_texture_color_mod(TextureRef t, uint8_t r, uint8_t g,
                               uint8_t b) override;

    bool read_target(int* w, int* h, std::vector<uint8_t>* rgba) override;

    bool window_to_render(float wx, float wy, float* rx, float* ry) override;
    bool render_to_window(float rx, float ry, float* wx, float* wy) override;

private:
    std::unordered_map<void*, Render2DTexture*> registry_;
    void* raw_tex(TextureRef t) const;
    Render2DTexture* wrap(void* raw) const;
};

} // namespace oa::render
