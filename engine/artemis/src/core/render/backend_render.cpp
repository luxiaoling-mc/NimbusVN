#include "core/render/backend_render.h"

#include "platform/PlatformHost.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace oa::render {

namespace {

nimbus::platform::HostBlendMode to_host_blend(BlendMode m) {
    using nimbus::platform::HostBlendMode;
    switch (m) {
        case BlendMode::None: return HostBlendMode::None;
        case BlendMode::Add: return HostBlendMode::Add;
        case BlendMode::Mod: return HostBlendMode::Mod;
        case BlendMode::AlphaMultiply: return HostBlendMode::AlphaMultiply;
        case BlendMode::BlendPremult: return HostBlendMode::BlendPremult;
        case BlendMode::Blend: break;
    }
    return HostBlendMode::Blend;
}

nimbus::platform::HostTextureAccess to_host_access(TextureAccess a) {
    using nimbus::platform::HostTextureAccess;
    switch (a) {
        case TextureAccess::Streaming: return HostTextureAccess::Streaming;
        case TextureAccess::Target: return HostTextureAccess::Target;
        case TextureAccess::Static: break;
    }
    return HostTextureAccess::Static;
}

nimbus::platform::HostRect to_host_rect(const FRect& r) {
    nimbus::platform::HostRect o;
    o.x = r.x;
    o.y = r.y;
    o.w = r.w;
    o.h = r.h;
    return o;
}

uint8_t to_u8(float v) {
    const float c = std::max(0.0f, std::min(1.0f, v));
    return static_cast<uint8_t>(std::lround(c * 255.0f));
}

} // namespace

Render2DBackend::~Render2DBackend()
{
    shutdown();
}

void* Render2DBackend::raw_tex(TextureRef t) const
{
    return t ? static_cast<Render2DTexture*>(t)->tex : nullptr;
}

Render2DTexture* Render2DBackend::wrap(void* raw) const
{
    if (!raw) return nullptr;
    const auto it = registry_.find(raw);
    return it == registry_.end() ? nullptr : it->second;
}

bool Render2DBackend::create(void* window, int stage_w, int stage_h,
                             BackendInfo* info)
{
    using namespace nimbus::platform;
    // 平台宿主自己建窗口时 g.window 已经就位；测试宿主自己建窗口并把指针
    // 传进来，这里接管它，后续绘制才能拿到 SDL_Renderer。
    if (!host_renderer_ready() && !host_renderer_attach_window(window)) return false;
    if (!host_renderer_set_logical_presentation(stage_w, stage_h, true)) {
        std::fprintf(stderr, "[render] set logical presentation failed: %s\n",
                     host_last_error());
    }
    if (info) {
        host_renderer_get_output_size(&info->output_w, &info->output_h);
        int mode = 0;
        host_renderer_get_logical_presentation(&info->logical_w, &info->logical_h, &mode);
        info->logical_mode = mode;
    }
    return true;
}

void Render2DBackend::shutdown()
{
    registry_.clear();
}

const char* Render2DBackend::last_error()
{
    return nimbus::platform::host_last_error();
}

TextureRef Render2DBackend::current_target()
{
    return wrap(nimbus::platform::host_renderer_get_target());
}

void Render2DBackend::set_target(TextureRef t)
{
    nimbus::platform::host_renderer_set_target(raw_tex(t));
}

bool Render2DBackend::clip_enabled()
{
    return nimbus::platform::host_renderer_clip_enabled();
}

IRect Render2DBackend::clip_rect()
{
    IRect r{};
    nimbus::platform::host_renderer_get_clip_rect(&r.x, &r.y, &r.w, &r.h);
    return r;
}

void Render2DBackend::set_clip(const IRect& r)
{
    nimbus::platform::host_renderer_set_clip_rect(r.x, r.y, r.w, r.h);
}

void Render2DBackend::clear_clip()
{
    nimbus::platform::host_renderer_clear_clip();
}

void Render2DBackend::set_draw_blend(BlendMode m)
{
    nimbus::platform::host_renderer_set_draw_blend(to_host_blend(m));
}

void Render2DBackend::set_draw_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    nimbus::platform::host_renderer_set_draw_color(r, g, b, a);
}

void Render2DBackend::clear()
{
    nimbus::platform::host_renderer_clear();
}

void Render2DBackend::draw_texture(TextureRef t, const FRect* src,
                                   const FRect* dst)
{
    nimbus::platform::HostRect s{}, d{};
    if (src) s = to_host_rect(*src);
    if (dst) d = to_host_rect(*dst);
    nimbus::platform::host_renderer_draw_texture(raw_tex(t), src ? &s : nullptr,
                                                 dst ? &d : nullptr);
}

void Render2DBackend::draw_geometry(TextureRef t, const Vertex* verts,
                                    int nverts, const int* indices,
                                    int nindices)
{
    if (nverts <= 0 || !verts) return;
    std::vector<nimbus::platform::HostVertex> hv;
    hv.reserve(static_cast<size_t>(nverts));
    for (int i = 0; i < nverts; ++i) {
        nimbus::platform::HostVertex v;
        v.x = verts[i].pos.x;
        v.y = verts[i].pos.y;
        v.r = to_u8(verts[i].color.r);
        v.g = to_u8(verts[i].color.g);
        v.b = to_u8(verts[i].color.b);
        v.a = to_u8(verts[i].color.a);
        v.u = verts[i].uv.x;
        v.v = verts[i].uv.y;
        hv.push_back(v);
    }
    nimbus::platform::host_renderer_draw_geometry(raw_tex(t), hv.data(), nverts,
                                                  indices, nindices);
}

void Render2DBackend::present()
{
    nimbus::platform::host_renderer_present();
}

bool Render2DBackend::set_vsync(bool on)
{
    return nimbus::platform::host_renderer_set_vsync(on);
}

TextureRef Render2DBackend::create_texture(int w, int h, TextureAccess access)
{
    void* tex = nimbus::platform::host_renderer_create_texture(
        w, h, to_host_access(access), nimbus::platform::HostTextureFormat::Rgba8);
    if (!tex) return nullptr;
    Render2DTexture* wrap_tex = new Render2DTexture(tex);
    registry_[tex] = wrap_tex;
    return wrap_tex;
}

void Render2DBackend::destroy_texture(TextureRef t)
{
    if (!t) return;
    Render2DTexture* wt = static_cast<Render2DTexture*>(t);
    if (wt->tex) {
        registry_.erase(wt->tex);
        nimbus::platform::host_renderer_destroy_texture(wt->tex);
    }
    delete wt;
}

void Render2DBackend::update_texture(TextureRef t, const uint8_t* rgba,
                                     int pitch)
{
    nimbus::platform::host_renderer_update_texture(raw_tex(t), rgba, pitch, nullptr);
}

void Render2DBackend::update_texture_rect(TextureRef t, int x, int y, int w,
                                          int h, const uint8_t* rgba, int pitch)
{
    nimbus::platform::HostRect rect{float(x), float(y), float(w), float(h)};
    nimbus::platform::host_renderer_update_texture(raw_tex(t), rgba, pitch, &rect);
}

bool Render2DBackend::lock_texture(TextureRef t, uint8_t** pixels, int* pitch)
{
    void* px = nullptr;
    if (!nimbus::platform::host_renderer_lock_texture(raw_tex(t), &px, pitch))
        return false;
    *pixels = static_cast<uint8_t*>(px);
    return true;
}

void Render2DBackend::unlock_texture(TextureRef t)
{
    nimbus::platform::host_renderer_unlock_texture(raw_tex(t));
}

bool Render2DBackend::texture_size(TextureRef t, float* w, float* h)
{
    return nimbus::platform::host_renderer_texture_size(raw_tex(t), w, h);
}

void Render2DBackend::set_texture_blend(TextureRef t, BlendMode m)
{
    nimbus::platform::host_renderer_set_texture_blend(raw_tex(t), to_host_blend(m));
}

void Render2DBackend::set_texture_alpha_mod(TextureRef t, uint8_t a)
{
    nimbus::platform::host_renderer_set_texture_alpha_mod(raw_tex(t), a);
}

void Render2DBackend::set_texture_color_mod(TextureRef t, uint8_t r, uint8_t g,
                                            uint8_t b)
{
    nimbus::platform::host_renderer_set_texture_color_mod(raw_tex(t), r, g, b);
}

bool Render2DBackend::read_target(int* w, int* h, std::vector<uint8_t>* rgba)
{
    return nimbus::platform::host_renderer_read_pixels(w, h, rgba);
}

bool Render2DBackend::window_to_render(float wx, float wy, float* rx,
                                       float* ry)
{
    return nimbus::platform::host_renderer_window_to_render(wx, wy, rx, ry);
}

bool Render2DBackend::render_to_window(float rx, float ry, float* wx,
                                       float* wy)
{
    return nimbus::platform::host_renderer_render_to_window(rx, ry, wx, wy);
}

} // namespace oa::render
