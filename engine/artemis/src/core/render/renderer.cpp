#include "core/render/renderer.h"
#include "core/render/render_internal.h"
#include "core/runtime/runtime_game.h" // compatibility adapter ctor
#include "core/render/backend_gles.h"
#include "core/render/backend_render.h"
#include "emote/emote_file.h"
#include "emote/emote_player.h"
#include "core/media/video.h" // rgba_luma / layer_video_key_alpha (keyed upload)
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>

#include "platform/PlatformHost.h"

// 本文件不直接触碰平台渲染 API；所有绘制
// 原语经 RenderBackend 接口（backend_render.cpp = host 2D 渲染器；
// backend_gles.cpp = 原生 GLES 线）。除类型层替换与
// create_renderer 的后端名参数外，逻辑/顺序/参数与引擎原本逐行等价。

namespace oa::render {

RenderEngine::RenderEngine()
    : transition_owned_(std::make_unique<oa::render::Transition>()),
      transition_(transition_owned_.get()) {}

RenderEngine::RenderEngine(const oa::fs::IFileSystem* fs, oa::render::RenderHost* host,
                           bool bind_hooks)
    : RenderEngine()
{
    configure(fs, host, &text_, &scene_, bind_hooks);
}

RenderEngine::RenderEngine(const oa::fs::IFileSystem* fs, oa::runtime::GameRuntime* rt,
                           bool bind_hooks)
    : RenderEngine()
{
    configure(fs, rt, &rt->text(), &rt->scene(), bind_hooks);
    transition_ = &rt->transition_state();
}

void RenderEngine::configure(const oa::fs::IFileSystem* fs, oa::render::RenderHost* host,
                             oa::render::TextEngine* text,
                             oa::render::Compositor* scene, bool bind_hooks)
{
    fs_ = fs;
    host_ = host;
    text_ptr_ = text;
    scene_ptr_ = scene;
    fontSystem = std::make_unique<oa::render::FontSystem>(fs, host, text_ptr_);
    // 文本内容存在节点上：TextEngine 直接读写场景里的 Layer::text。
    // 节点删 = 文本没了，不需要任何跨子系统通知。
    if (text_ptr_ && scene_ptr_) text_ptr_->attach(scene_ptr_);
    if (bind_hooks) bind_runtime_hooks();
}

void RenderEngine::bind_runtime_hooks()
{
    if (!host_) return;
    host_->bind_text_metrics([this] { return text_metrics(); });
}

std::tuple<double, double, double> RenderEngine::text_metrics()
{
    const auto& t = text();
    const std::string aid = t.active_layer_id();
    const oa::render::MessageLayer* ml = t.layer(aid);
    if (!ml || !fontSystem) return {0.0, 0.0, 0.0};
    const auto ext = fontSystem->measure_text_extents(*ml);
    return {ext.width, ext.height, ext.line_width};
}

std::optional<std::pair<double, double>> RenderEngine::message_wait_anchor_local(
    const std::string& message_id)
{
    if (!fontSystem || !text_ptr_) return std::nullopt;
    const oa::render::MessageLayer* ml = text().layer(message_id);
    if (!ml) return std::nullopt;
    return fontSystem->wait_icon_anchor_local(*ml);
}

RenderEngine::~RenderEngine()
{
    // 成员析构序 = 声明逆序：fontSystem 先于 backend_ 销毁（字形纹理销毁时
    // 后端对象仍存活，见 renderer.h 成员注释）。
}

bool RenderEngine::create_renderer(void* native_window,
                                   const std::string& backend_kind)
{
    void* ctx = native_window;
    window_ = ctx;
    // Logical presentation（注释沿 create_renderer 的后端呈现约定）：引擎
    if (host_) {
        const int w = host_->stage_width();
        const int h = host_->stage_height();
        if (w > 0 && h > 0) {
            stage_w_ = w;
            stage_h_ = h;
        }
    }
    // 折行的最后兜底：消息层无字体表宽度时按舞台宽收口。
    if (text_ptr_) text_ptr_->set_stage_width(double(stage_w_));
    // 后端接入点（唯一）：--renderer / OA_RENDERER 选线；缺省 = 2d 宿主后端。gles 不可用（无 GLES 上下文等）→ create false +
    // last_error，宿主报错退出——不静默降级。
    const std::string kind = backend_kind.empty() ? "2d" : backend_kind;
    BackendInfo info;
    if (kind == "gles") {
        backend_ = std::make_unique<GlesRenderBackend>();
    } else if (kind == "2d") {
        backend_ = std::make_unique<Render2DBackend>();
    } else {
        std::fprintf(stderr,
                     "artemis: unknown render backend '%s'\n",
                     kind.c_str());
        return false;
    }
    if (!backend_->create(ctx, stage_w_, stage_h_, &info)) {
        // 失败时渲染器保持 null（renderer_ok()=false）；等价复位。
        backend_.reset();
        return false;
    }
    fontSystem->set_backend(backend_.get());
    // The fixed stage offscreen target. All scene drawing
    stage_rt = backend_->create_texture(stage_w_, stage_h_,
                                        TextureAccess::Target);
    if (stage_rt) {
        backend_->set_texture_blend(stage_rt, BlendMode::Blend);
        stage_frame_valid_ = false;
        std::printf("[app] stage target %dx%d (offscreen)\n", stage_w_, stage_h_);
    } else {
        std::fprintf(stderr, "[app] no stage render target (%s); legacy "
            "direct-to-window present\n", backend_->last_error());
    }
    {
        int ww = 0, wh = 0, wpw = 0, wph = 0;
        (void)ctx;
        nimbus::platform::host_get_window_size(&ww, &wh);
        nimbus::platform::host_get_window_size_pixels(&wpw, &wph);
        std::printf("[app] window=%dx%d pixels=%dx%d render_out=%dx%d "
            "logical=%dx%d mode=%d\n",
            ww, wh, wpw, wph, info.output_w, info.output_h, info.logical_w,
            info.logical_h, info.logical_mode);
    }
    vsync_active_ = backend_->set_vsync(true);
    return true;
}

void RenderEngine::release_emote_host_targets()
{
    if (!backend_) return;
    if (emote_host_scratch_) backend_->destroy_texture(emote_host_scratch_);
    emote_host_scratch_ = nullptr;
    for (auto& t : emote_host_masks_)
        if (t) backend_->destroy_texture(t);
    emote_host_masks_.clear();
    emote_host_w_ = emote_host_h_ = 0;
}

void RenderEngine::release_all()
{
    if (!backend_) return;
    // 源创建的宿主纹理可能仍被层持有：先把后端句柄统一释放，避免后端
    // 销毁后 HostTexture 析构访问悬空 backend。
    for (auto& w : host_textures_)
        if (auto t = w.lock()) t->release();
    host_textures_.clear();
    release_emote_host_targets();
    if (stage_rt) {
        backend_->destroy_texture(stage_rt);
        stage_rt = nullptr;
    }
    if (trans_snapshot_tex) {
        backend_->destroy_texture(trans_snapshot_tex);
        trans_snapshot_tex = nullptr;
    }
    trans_snapshot_w = trans_snapshot_h = 0;
    for (auto& [k, t] : textures)
        if (t) backend_->destroy_texture(t);
    // canvas textures are also listed in `textures` (destroyed above);
    // the atlas textures are owned by emote_atlases_ alone.
    for (auto& [k, t] : emote_atlases_)
        if (t) backend_->destroy_texture(t);
    for (TextureRef t : group_target_pool_)
        if (t) backend_->destroy_texture(t);
    group_target_pool_.clear();
    for (TextureRef t : frame_group_targets_)
        if (t) backend_->destroy_texture(t);
    frame_group_targets_.clear();
    for (TextureRef t : frame_ephemeral_)
        if (t) backend_->destroy_texture(t);
    frame_ephemeral_.clear();
    if (white_tex_) {
        backend_->destroy_texture(white_tex_);
        white_tex_ = nullptr;
    }
    render_list_.clear();
    fontSystem->release_backend_resources();
    emote_atlases_.clear();
    textures.clear();
    trans_rule_tex = nullptr; // rule texture lived in `textures` (destroyed above)
    trans_rule_checked_ = false;
    trans_plan_cache_ = PlanCache{};
    backend_->shutdown();
    window_ = nullptr;
    dirty_ = true;
    rendered_any_ = false;
    frame_presented_ = false;
    vsync_active_ = false;
    prev_present_ms_ = 0;
    present_ema_ms_ = -1.0;
    present_samples_ = 0;
}

bool RenderEngine::snapshot_renderer(oa::media::Image& out)
{
    if (!backend_) return false;
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    if (!backend_->read_target(&w, &h, &px)) return false;
    out.w = w;
    out.h = h;
    out.rgba = std::move(px);
    return true;
}

TextureRef RenderEngine::make_texture(const oa::media::Image& img)
{
    TextureRef tex = backend_->create_texture(img.w, img.h,
                                              TextureAccess::Static);
    if (!tex) return nullptr;
    backend_->update_texture(tex, img.rgba.data(), img.w * 4);
    backend_->set_texture_blend(tex, BlendMode::Blend);
    return tex;
}

bool RenderEngine::get_renderer_coordinates(float winx, float winy, float* rx, float* ry)
{
    return backend_ && backend_->window_to_render(winx, winy, rx, ry);
}

bool RenderEngine::stage_to_window_coordinates(float sx, float sy, float* wx, float* wy)
{
    return backend_ && backend_->render_to_window(sx, sy, wx, wy);
}

bool RenderEngine::warp_mouse_to_stage(float sx, float sy)
{
    if (!window_) return false;
    if (!nimbus::platform::host_window_visible()) return true;
    float wx = 0.0f, wy = 0.0f;
    if (!stage_to_window_coordinates(sx, sy, &wx, &wy)) return false;
    nimbus::platform::host_warp_mouse(wx, wy);
    return true;
}

std::optional<std::vector<uint8_t>> RenderEngine::overlay_read(const std::string& rel)
{
    return host_ ? host_->read_save_file(rel) : std::nullopt;
}

// ---------------------------------------------------------------------------
// 渲染流水线：层树 ── build_render_plan（本文件末段）──► 帧计划
//           帧计划 ── record_plan（本文件）──► RenderList 录制 ── execute_render_list ──► backend
// 本文件不再遍历层树、不读层 props、不决定绘制顺序：它只按序录制并提交。
// ---------------------------------------------------------------------------

void RenderEngine::ensure_plan(const oa::render::Compositor& sc,
                               double global_fade, bool front,
                               oa::render::RenderPlan* out, PlanCache* cache) {
    const uint64_t scene_rev = sc.revision();
    const uint64_t front_rev = sc.front_revision();
    const uint64_t text_rev = text_ptr_ ? text_ptr_->revision() : 0;
    if (cache->valid && cache->scene == &sc && cache->front == front &&
        cache->scene_rev == scene_rev && cache->front_rev == front_rev &&
        cache->text_rev == text_rev && cache->fade == global_fade &&
        cache->stage_w == stage_w_ && cache->stage_h == stage_h_)
        return;
    oa::render::PlanInput in;
    in.scene = &sc;
    in.text = text_ptr_;
    in.sizes = this; // 解码保证 + 内容自然尺寸
    in.stage_w = stage_w_;
    in.stage_h = stage_h_;
    in.global_fade = global_fade;
    in.front = front;
    oa::render::build_render_plan(in, out);
    cache->valid = true;
    cache->scene = &sc;
    cache->scene_rev = scene_rev;
    cache->front_rev = front_rev;
    cache->text_rev = text_rev;
    cache->fade = global_fade;
    cache->front = front;
    cache->stage_w = stage_w_;
    cache->stage_h = stage_h_;
}

void RenderEngine::build_plan(const oa::render::Compositor& sc,
                              double global_fade) {
    // 本帧脏报告的唯一消费者：取走（有界保护不参与语义），计划是否重算由
    // 层容器版本号决定。公开面保持"可编辑 back 树"（headless 断言/测试）。
    ensure_plan(sc, global_fade, /*front=*/false, &plan_, &plan_cache_);
}

oa::render::HostTextureRef RenderEngine::create_host_texture(int w, int h) {
    if (!backend_ || w <= 0 || h <= 0) return nullptr;
    // 登记（弱引用）：后端销毁前统一 release；顺带清掉已死的条目。
    for (auto it = host_textures_.begin(); it != host_textures_.end();) {
        if (it->expired()) it = host_textures_.erase(it);
        else ++it;
    }
    auto tex = std::make_shared<oa::render::HostTexture>(backend_.get(), w, h);
    host_textures_.push_back(tex);
    return tex;
}


namespace {

struct EmoteGpuIcon {
    TextureRef atlas = nullptr;
    float us = 0, vs = 0, uo = 0, vo = 0;
};

/// Direct-mesh artemis render host: consumes the shared EmoteEngine draw
/// calls (NDC vertices + icon uv), records them into a flat RenderList and
/// submits one batched pass per pose frame.
class EmoteGpuHost final : public nimbus::emote::EmoteRenderHost {
public:
    using EnsureAtlasFn = std::function<TextureRef(const nimbus::emote::EmoteSource&)>;
    EmoteGpuHost(RenderBackend* backend, EnsureAtlasFn ensure, TextureRef canvas,
                 TextureRef scratch, int w, int h)
      : backend_(backend), ensure_(std::move(ensure)), canvas_(canvas), scratch_(scratch),
        w_(w), h_(h) {}

    void begin() {
        list_.clear();
        list_.set_target(canvas_);
        list_.clear_target(0, 0, 0, 0);
        list_.clear_clip();
        listed_target_ = canvas_;
        target_ = canvas_;
        mask_ = nullptr;
        masked_pending_ = false;
        masked_target_ = nullptr;
        masked_mask_ = nullptr;
    }
    void finish() {
        flush_masked();
        execute_render_list(backend_, list_);
        list_.clear();
        listed_target_ = nullptr;
        target_ = nullptr;
        mask_ = nullptr;
    }

    void* icon_texture(nimbus::emote::EmoteFile&, const nimbus::emote::EmoteSource& source,
                       const nimbus::emote::EmoteIcon& icon) override {
        const auto it = icons_.find(&icon);
        if (it != icons_.end()) return &it->second;
        EmoteGpuIcon h;
        h.atlas = ensure_(source);
        if (!h.atlas || source.textureWidth <= 0 || source.textureHeight <= 0) return nullptr;
        h.us = float(icon.width / double(source.textureWidth));
        h.vs = float(icon.height / double(source.textureHeight));
        h.uo = float(icon.left / double(source.textureWidth));
        h.vo = float(icon.top / double(source.textureHeight));
        return &icons_.emplace(&icon, h).first->second;
    }
    void set_target(void* target) override { target_ = static_cast<TextureRef>(target); }
    void set_mask(void* mask) override { mask_ = static_cast<TextureRef>(mask); }
    void set_blend(int /*blendMode*/, float /*opacity*/, const float* uniformColor,
                   const float* /*colorModulation*/) override {
        uniform_active_ = uniformColor != nullptr;
        if (uniformColor)
            for (int i = 0; i < 4; ++i) uniform_color_[i] = uniformColor[i];
    }
    void clear_target(void* target) override {
        flush_masked();
        const TextureRef t = static_cast<TextureRef>(target);
        emit_target(t);
        list_.clear_target(0, 0, 0, 0);
        list_.clear_clip();
        target_ = t;
    }
    void draw_mesh(const float* vertices, int vertexCount, const uint16_t* indices,
                   int indexCount, void* texture, float opacity,
                   const float* colorModulation) override {
        if (!target_ || !vertices || !indices || vertexCount <= 0 || indexCount <= 0) return;
        const auto* h = static_cast<const EmoteGpuIcon*>(texture);
        if (!h || !h->atlas) return;
        float mod[4] = {1, 1, 1, 1};
        if (colorModulation)
            for (int i = 0; i < 4; ++i) mod[i] = colorModulation[i];
        float cr = mod[0], cg = mod[1], cb = mod[2], ca = mod[3] * opacity;
        if (uniform_active_) {
            cr *= uniform_color_[0];
            cg *= uniform_color_[1];
            cb *= uniform_color_[2];
            ca *= uniform_color_[3];
        }
        verts_.resize(size_t(vertexCount));
        for (int i = 0; i < vertexCount; ++i) {
            const float* v = vertices + size_t(i) * 4;
            Vertex& out = verts_[size_t(i)];
            out.pos = {(v[0] + 1.0f) * 0.5f * w_, (v[1] + 1.0f) * 0.5f * h_};
            out.color = {cr, cg, cb, ca};
            out.uv = {v[2] * h->us + h->uo, v[3] * h->vs + h->vo};
        }
        indices_.resize(size_t(indexCount));
        for (int i = 0; i < indexCount; ++i) indices_[size_t(i)] = int(indices[i]);
        if (mask_ != nullptr) {
            if (masked_pending_ && (masked_target_ != target_ || masked_mask_ != mask_))
                flush_masked();
            if (!masked_pending_) {
                emit_target(scratch_);
                list_.clear_target(0, 0, 0, 0);
                list_.clear_clip();
                masked_target_ = target_;
                masked_mask_ = mask_;
                masked_pending_ = true;
            } else {
                emit_target(scratch_);
            }
            list_.draw_mesh(h->atlas, verts_.data(), vertexCount, indices_.data(),
                            indexCount);
        } else {
            flush_masked();
            emit_target(target_);
            list_.draw_mesh(h->atlas, verts_.data(), vertexCount, indices_.data(),
                            indexCount);
        }
    }

private:
    void emit_target(TextureRef t) {
        if (listed_target_ == t) return;
        list_.set_target(t);
        listed_target_ = t;
    }
    void emit_full_quad(TextureRef tex, BlendMode blend, TextureRef target) {
        emit_target(target);
        const float w = float(w_), h = float(h_);
        Vertex v0, v1, v2, v3;
        v0.pos = {0, 0};
        v1.pos = {w, 0};
        v2.pos = {w, h};
        v3.pos = {0, h};
        v0.uv = {0, 0};
        v1.uv = {1, 0};
        v2.uv = {1, 1};
        v3.uv = {0, 1};
        const RgbaF white{1, 1, 1, 1};
        v0.color = v1.color = v2.color = v3.color = white;
        list_.draw_quad(tex, v0, v1, v2, v3, blend);
    }
    void flush_masked() {
        if (!masked_pending_) return;
        masked_pending_ = false;
        // scratch（预乘 RGBA）先乘 mask 的 alpha，再以 premult "over" 合到目标
        emit_full_quad(masked_mask_, BlendMode::AlphaMultiply, scratch_);
        emit_full_quad(scratch_, BlendMode::BlendPremult, masked_target_);
        masked_target_ = nullptr;
        masked_mask_ = nullptr;
    }

    RenderBackend* backend_;
    EnsureAtlasFn ensure_;
    TextureRef canvas_;
    TextureRef scratch_;
    int w_, h_;
    RenderList list_;
    TextureRef listed_target_ = nullptr;
    TextureRef target_ = nullptr;
    TextureRef mask_ = nullptr;
    bool masked_pending_ = false;
    TextureRef masked_target_ = nullptr;
    TextureRef masked_mask_ = nullptr;
    bool uniform_active_ = false;
    float uniform_color_[4] = {0, 0, 0, 0};
    std::map<const nimbus::emote::EmoteIcon*, EmoteGpuIcon> icons_;
    std::vector<Vertex> verts_;
    std::vector<int> indices_;
};

} // namespace

bool RenderEngine::compose_emote_engine(const std::string& layer_id,
                                        const oa::render::HostTextureRef& target,
                                        const nimbus::emote::EmotePoseFrame& frame,
                                        int w, int h) {
    if (!backend_ || !target || !frame.file || !frame.engine || w <= 0 || h <= 0)
        return false;
    const nimbus::emote::EmoteFile& file = *frame.file;
    const uint64_t file_uid = file.uid();
    (void)layer_id;
    TextureRef canvas = target->ensure_target(w, h);
    if (!canvas) return false;
    if (emote_host_scratch_ == nullptr || emote_host_w_ != w || emote_host_h_ != h ||
        emote_host_masks_.empty()) {
        release_emote_host_targets();
        for (int i = 0; i < 4; ++i) {
            TextureRef t = backend_->create_texture(w, h, TextureAccess::Target);
            if (!t) {
                release_emote_host_targets();
                return false;
            }
            backend_->set_texture_blend(t, BlendMode::Blend);
            emote_host_masks_.push_back(t);
        }
        emote_host_scratch_ = backend_->create_texture(w, h, TextureAccess::Target);
        if (!emote_host_scratch_) {
            release_emote_host_targets();
            return false;
        }
        backend_->set_texture_blend(emote_host_scratch_, BlendMode::Blend);
        emote_host_w_ = w;
        emote_host_h_ = h;
    }
    TextureRef prev_target = backend_->current_target();
    auto ensure_atlas = [this, &file, file_uid](
                            const nimbus::emote::EmoteSource& source_ref) -> TextureRef {
        int srcIdx = -1;
        for (size_t i = 0; i < file.sources.size(); ++i)
            if (file.sources[i].get() == &source_ref) {
                srcIdx = int(i);
                break;
            }
        if (srcIdx < 0) return nullptr;
        const EmoteAtlasKey akey{file_uid, srcIdx};
        const auto ai = emote_atlases_.find(akey);
        if (ai != emote_atlases_.end()) return ai->second;
        auto& src = *file.sources[size_t(srcIdx)];
        if (!src.rgbaDecoded) {
            std::string err;
            if (!file.ensure_atlas(&src, &err)) return nullptr;
        }
        if (src.rgba.empty() || src.textureWidth <= 0 || src.textureHeight <= 0) return nullptr;
        TextureRef atlas = backend_->create_texture(src.textureWidth, src.textureHeight,
                                                    TextureAccess::Static);
        if (!atlas) return nullptr;
        backend_->update_texture(atlas, src.rgba.data(), src.textureWidth * 4);
        backend_->set_texture_blend(atlas, BlendMode::Blend);
        emote_atlases_[akey] = atlas;
        return atlas;
    };
    EmoteGpuHost host(backend_.get(), ensure_atlas, canvas, emote_host_scratch_,
                      w, h);
    host.begin();
    nimbus::emote::EmotePoseFrame local = frame;
    nimbus::emote::EmoteMaskPool pool;
    for (TextureRef t : emote_host_masks_) pool.slots.push_back({t, nullptr});
    nimbus::emote::emote_execute_pose_frame(local, host, canvas, pool);
    host.finish();
    backend_->set_target(prev_target);
    dirty_ = true;
    return true;
}

void RenderEngine::release_emote_atlases(uint64_t file_uid) {
    for (auto it = emote_atlases_.begin(); it != emote_atlases_.end();) {
        if (it->first.file != file_uid) {
            ++it;
            continue;
        }
        if (backend_ && it->second) backend_->destroy_texture(it->second);
        it = emote_atlases_.erase(it);
    }
}



size_t RenderEngine::draw_scene(const oa::render::Compositor& sc,
                                double global_fade) {
    if (!backend_) return 0;
    ensure_plan(sc, global_fade, /*front=*/false, &plan_, &plan_cache_);
    record_plan(&render_list_, plan_, sc, /*front=*/false);
    execute_current_list();
    return plan_.items().size();
}

namespace {

// 组离屏目标按帧借还：同帧内多条 Draw 仍引用目标，执行前不能复用。
struct GroupScope {
    const oa::render::PlanItem* begin = nullptr;
    TextureRef saved_target = nullptr;
    TextureRef group_tex = nullptr;
    bool fallback = false;
    bool gpu = false;
    bool scissor = false;
    bool parent_clip_set = false;
    IRect parent_clip{};
    double alpha_scale_before = 1.0;
};

inline bool same_rect(const IRect& a, const IRect& b) {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

} // namespace

TextureRef RenderEngine::ensure_white_texture()
{
    if (white_tex_) return white_tex_;
    if (!backend_) return nullptr;
    uint8_t px[4] = {255, 255, 255, 255};
    white_tex_ = backend_->create_texture(1, 1, TextureAccess::Static);
    if (!white_tex_) return nullptr;
    backend_->update_texture(white_tex_, px, 4);
    backend_->set_texture_blend(white_tex_, BlendMode::Blend);
    return white_tex_;
}

TextureRef RenderEngine::acquire_group_target()
{
    if (!backend_) return nullptr;
    if (!group_target_pool_.empty()) {
        TextureRef t = group_target_pool_.back();
        group_target_pool_.pop_back();
        frame_group_targets_.push_back(t);
        return t;
    }
    TextureRef t = backend_->create_texture(stage_w_, stage_h_,
                                            TextureAccess::Target);
    if (!t) return nullptr;
    backend_->set_texture_blend(t, BlendMode::Blend);
    frame_group_targets_.push_back(t);
    return t;
}

void RenderEngine::execute_current_list()
{
    if (!backend_) return;
    execute_render_list(backend_.get(), render_list_);
    render_list_.clear();
    for (TextureRef t : frame_group_targets_)
        if (t) group_target_pool_.push_back(t);
    frame_group_targets_.clear();
    for (TextureRef t : frame_ephemeral_)
        if (t) backend_->destroy_texture(t);
    frame_ephemeral_.clear();
}

void RenderEngine::record_plan(RenderList* list, const RenderPlan& plan,
                               const Compositor& sc, bool front)
{
    if (!backend_ || !list) return;
    bool cur_clip_set = backend_->clip_enabled();
    IRect cur_clip{};
    if (cur_clip_set) cur_clip = backend_->clip_rect();
    TextureRef cur_target = backend_->current_target();
    double alpha_scale = 1.0;
    std::vector<GroupScope> stack;
    int skip_depth = 0;

    auto restore_clip = [&](bool set, const IRect& r) {
        if (cur_clip_set == set && (!set || same_rect(cur_clip, r))) return;
        if (set) list->set_clip(r);
        else list->clear_clip();
        cur_clip_set = set;
        cur_clip = r;
    };
    auto draw_full_quad = [&](TextureRef tex, const RgbaF& vc, BlendMode blend) {
        const float w = float(stage_w_), h = float(stage_h_);
        Vertex v0, v1, v2, v3;
        v0.pos = {0, 0};
        v1.pos = {w, 0};
        v2.pos = {w, h};
        v3.pos = {0, h};
        v0.uv = {0, 0};
        v1.uv = {1, 0};
        v2.uv = {1, 1};
        v3.uv = {0, 1};
        v0.color = v1.color = v2.color = v3.color = vc;
        list->draw_quad(tex, v0, v1, v2, v3, blend);
    };

    for (const oa::render::PlanItem& it : plan.items()) {
        if (skip_depth > 0) {
            if (it.op == oa::render::PlanOp::GroupBegin) ++skip_depth;
            else if (it.op == oa::render::PlanOp::GroupEnd) --skip_depth;
            continue;
        }
        switch (it.op) {
            case oa::render::PlanOp::GroupBegin: {
                const PlanComposite& p = it.composite;
                if (p.clip.has && (p.clip.rect.w <= 0 || p.clip.rect.h <= 0)) {
                    skip_depth = 1;
                    break;
                }
                GroupScope s;
                s.begin = &it;
                s.saved_target = cur_target;
                s.parent_clip_set = cur_clip_set;
                s.parent_clip = cur_clip;
                s.alpha_scale_before = alpha_scale;
                const bool identity_effects =
                    !p.has_mask && !p.grayscale && !p.negative &&
                    p.blend == BlendMode::Blend && p.alpha >= 1.0 - 1e-9 &&
                    std::abs(p.color_multiply[0] - 1.0) < 1e-9 &&
                    std::abs(p.color_multiply[1] - 1.0) < 1e-9 &&
                    std::abs(p.color_multiply[2] - 1.0) < 1e-9;
                if (identity_effects) {
                    // 只剩裁剪效果的组：直接 scissor 内联，不进离屏。
                    if (p.clip.has) {
                        list->set_clip(p.clip.rect);
                        cur_clip_set = true;
                        cur_clip = p.clip.rect;
                    }
                    s.scissor = true;
                    stack.push_back(s);
                    break;
                }
                const bool gpu_ok = !p.has_mask && !p.grayscale &&
                                    !p.negative && p.blend == BlendMode::Blend;
                TextureRef gt = acquire_group_target();
                if (!gt) {
                    // 无离屏能力：子树内联，组 alpha 乘进子项（旧回退同像素）。
                    s.fallback = true;
                    alpha_scale = s.alpha_scale_before * p.alpha;
                    stack.push_back(s);
                    break;
                }
                s.group_tex = gt;
                s.gpu = gpu_ok;
                list->set_target(gt);
                cur_target = gt;
                list->clear_target(0, 0, 0, 0);
                if (p.clip.has) {
                    list->set_clip(p.clip.rect);
                    cur_clip_set = true;
                    cur_clip = p.clip.rect;
                } else if (cur_clip_set) {
                    list->clear_clip();
                    cur_clip_set = false;
                }
                stack.push_back(s);
                break;
            }
            case oa::render::PlanOp::GroupEnd: {
                if (stack.empty()) break;
                GroupScope s = stack.back();
                stack.pop_back();
                if (s.scissor) {
                    restore_clip(s.parent_clip_set, s.parent_clip);
                    break;
                }
                if (s.fallback) {
                    alpha_scale = s.alpha_scale_before;
                    break;
                }
                const PlanComposite& p = s.begin->composite;
                if (s.gpu) {
                    if (cur_target != s.saved_target) {
                        list->set_target(s.saved_target);
                        cur_target = s.saved_target;
                    }
                    // 离屏目标是预乘 RGBA：用 premult "over" + 顶点色
                    // (cm×alpha, alpha) 一次合成，无 CPU 回读/上传。
                    const double a = p.alpha;
                    const RgbaF vc{float(p.color_multiply[0] * a),
                                   float(p.color_multiply[1] * a),
                                   float(p.color_multiply[2] * a), float(a)};
                    draw_full_quad(s.group_tex, vc, BlendMode::BlendPremult);
                    restore_clip(s.parent_clip_set, s.parent_clip);
                    break;
                }
                // CPU 合成分支（mask/灰度/反色/非 Blend 混合）：先执行已
                // 录制片段，离屏目标当前绑定在后端上供读回。
                execute_render_list(backend_.get(), *list);
                list->clear();
                cur_clip_set = backend_->clip_enabled();
                if (cur_clip_set) cur_clip = backend_->clip_rect();
                cur_target = backend_->current_target();
                if (p.has_mask && resolve_image(p.mask) == nullptr) {
                    // 掩码解不出来 ⇒ 这一组这一帧不画（少一层 mask 会把整组
                    // 按生图糊在画面上）。下一帧还会重来，资源修好就正常。
                    if (cur_target != s.saved_target) {
                        list->set_target(s.saved_target);
                        cur_target = s.saved_target;
                    }
                    restore_clip(s.parent_clip_set, s.parent_clip);
                    if (++mask_miss_run_ < 240) request_repaint();
                    break;
                }
                mask_miss_run_ = 0;
                TextureRef baked = bake_group_cpu(*s.begin);
                if (cur_target != s.saved_target) {
                    list->set_target(s.saved_target);
                    cur_target = s.saved_target;
                }
                if (baked) {
                    frame_ephemeral_.push_back(baked);
                    const RgbaF vc{1.0f, 1.0f, 1.0f,
                                   float(alpha_byte(p.alpha)) / 255.0f};
                    draw_full_quad(baked, vc, p.blend);
                }
                restore_clip(s.parent_clip_set, s.parent_clip);
                break;
            }
            case oa::render::PlanOp::Content:
                record_content(list, it, alpha_scale, sc, front);
                break;
            case oa::render::PlanOp::Glyphs:
                record_glyphs(list, it, alpha_scale, sc, front);
                break;
        }
    }
}

void RenderEngine::record_content(RenderList* list, const PlanItem& it,
                                  double scale, const Compositor& sc,
                                  bool front)
{
    const double op = it.opacity * scale;
    if (op <= 0.0) return; // 全透明层不产生绘制项
    const oa::render::Affine2& t = it.world;
    const bool plain = t.is_plain_translation();
    auto emit_quad = [&](TextureRef tex, float u0, float t0, float u1,
                         float t1, double lw, double lh, const RgbaF& col) {
        auto map = [&](double lx, double ly, double* ox, double* oy) {
            if (plain) {
                *ox = lx + t.e;
                *oy = ly + t.f;
            } else {
                t.transform_point(lx, ly, ox, oy);
            }
        };
        double x0, y0, x1, y1, x2, y2, x3, y3;
        map(0, 0, &x0, &y0);
        map(lw, 0, &x1, &y1);
        map(lw, lh, &x2, &y2);
        map(0, lh, &x3, &y3);
        Vertex q0, q1, q2, q3;
        q0.pos = {float(x0), float(y0)};
        q1.pos = {float(x1), float(y1)};
        q2.pos = {float(x2), float(y2)};
        q3.pos = {float(x3), float(y3)};
        q0.uv = {u0, t0};
        q1.uv = {u1, t0};
        q2.uv = {u1, t1};
        q3.uv = {u0, t1};
        q0.color = q1.color = q2.color = q3.color = col;
        list->draw_quad(tex, q0, q1, q2, q3);
    };
    if (it.solid) {
        TextureRef wt = ensure_white_texture();
        if (!wt) return;
        const RgbaF col{it.solid_rgba[0] / 255.0f, it.solid_rgba[1] / 255.0f,
                        it.solid_rgba[2] / 255.0f,
                        float(alpha_byte(it.solid_rgba[3] / 255.0 * op)) / 255.0f};
        emit_quad(wt, 0, 0, 1, 1, it.w, it.h, col);
        return;
    }
    TextureRef tex = nullptr;
    if (it.host) {
        const oa::render::Layer* l = sc.find_in(front, it.id);
        if (!l || !l->texture) return;
        l->texture->flush(); // 渲染线程：把源 update 的帧上传
        tex = l->texture->native();
    } else {
        tex = it.mask.empty() ? texture_for_key(it.texture)
                              : texture_for_masked_key(it.texture, it.mask);
    }
    if (!tex) return;
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    if (it.has_src) {
        float tw = 0, th = 0;
        if (backend_->texture_size(tex, &tw, &th) && tw > 0 && th > 0) {
            u0 = it.src.x / tw;
            v0 = it.src.y / th;
            u1 = (it.src.x + it.src.w) / tw;
            v1 = (it.src.y + it.src.h) / th;
        }
    }
    RgbaF col{1.0f, 1.0f, 1.0f, float(alpha_byte(op)) / 255.0f};
    if (it.has_color_multiply) {
        col.r = it.color_multiply[0] / 255.0f;
        col.g = it.color_multiply[1] / 255.0f;
        col.b = it.color_multiply[2] / 255.0f;
    }
    emit_quad(tex, u0, v0, u1, v1, it.w, it.h, col);
}

void RenderEngine::record_glyphs(RenderList* list, const PlanItem& it,
                                 double scale, const Compositor& sc,
                                 bool front)
{
    if (!fontSystem || it.messages.empty()) return;
    const double op = it.opacity * scale;
    if (op <= 0.0) return;
    for (const std::string& id : it.messages) {
        // Text lives on the rendered tree's node (back nodes deleted after a
        // lydel are still drawn on the front tree until publish); fall back to
        // the text engine lookup for text-only overlays.
        const oa::render::Layer* l = sc.find_in(front, id);
        const oa::render::MessageLayer* ml =
            (l && l->text) ? l->text.get() : text().layer(id);
        if (!ml) continue;
        fontSystem->record_text_layer(list, *ml, it.world, op);
    }
}

TextureRef RenderEngine::bake_group_cpu(const oa::render::PlanItem& begin) {
    int gw = 0, gh = 0;
    std::vector<uint8_t> px;
    if (!backend_->read_target(&gw, &gh, &px) || gw != stage_w_ ||
        gh != stage_h_) {
        // failure / size mismatch → all-zero stage buffer（后端抽象前同语义）
        px.assign(size_t(stage_w_) * stage_h_ * 4, 0);
    }
    // CPU composite → straight RGBA (bake content only; alpha at draw time)
    std::vector<uint8_t> out_px(size_t(stage_w_) * stage_h_ * 4, 0);
    double gox = 0, goy = 0;
    begin.world.transform_point(0, 0, &gox, &goy);
    group_composite_cpu(px, stage_w_, stage_h_, begin.composite, &out_px,
                        int(std::floor(gox)), int(std::floor(goy)));
    return upload_baked_texture(out_px, stage_w_, stage_h_);
}

void RenderEngine::group_composite_cpu(const std::vector<uint8_t>& px,
                                       int stage_w, int stage_h,
                                       const oa::render::PlanComposite& p,
                                       std::vector<uint8_t>* out_px, int origin_x,
                                       int origin_y) {
    // CPU composite: un-premultiply, filters/mask, straight RGBA.
    // Empty bake pixels stay alpha 0 (never opaque black).
    const oa::media::Image* mask = p.has_mask ? resolve_image(p.mask) : nullptr;
    // 掩码的取值面按图内容判定（官方 mask 有三种常见形态）：
    //   1) 带 alpha 的图          → 用 alpha 当覆盖率；
    //   2) 有内容的灰度/彩色图    → 用亮度（黑底白带，边缘柔化）；
    //   3) 全黑占位图（无 alpha） → 只把 mask 的矩形当裁剪窗（1 = 保留）。
    bool mask_alpha = false;   // 有真 alpha
    bool mask_luma = false;    // 有亮度内容
    if (mask) {
        mask_alpha = false;
        mask_luma = false;
        for (size_t i = 0; i < mask->rgba.size(); i += 4) {
            if (mask->rgba[i + 3] != 255) { mask_alpha = true; break; }
            if (mask->rgba[i] || mask->rgba[i + 1] || mask->rgba[i + 2]) {
                mask_luma = true;
                break;
            }
        }
        if (mask_alpha) mask_luma = false;
    }
    // 落位：mask 画在组的中间渲染缓冲上（组画布原点），保持自然尺寸。
    // 矩形之外一律裁掉 —— mask 即裁剪窗。
    const int mask_x0 = origin_x;
    const int mask_y0 = origin_y;
    const int mask_w = mask ? mask->w : 0;
    const int mask_h = mask ? mask->h : 0;
    for (int y = 0; y < stage_h; ++y) {
        for (int x = 0; x < stage_w; ++x) {
            const size_t i = (size_t(y) * stage_w + size_t(x)) * 4;
            const double A = px[i + 3] / 255.0;
            double r = 0, g = 0, b = 0;
            if (A > 0.0) {
                r = px[i] / (A * 255.0);
                g = px[i + 1] / (A * 255.0);
                b = px[i + 2] / (A * 255.0);
            }
            r *= p.color_multiply[0];
            g *= p.color_multiply[1];
            b *= p.color_multiply[2];
            if (p.grayscale) {
                const double luma = 0.299 * r + 0.587 * g + 0.114 * b;
                r = g = b = luma;
            }
            if (p.negative) {
                r = 1.0 - r;
                g = 1.0 - g;
                b = 1.0 - b;
            }
            double maskA = 1.0;
            if (mask) {
                const int sx = x - mask_x0;
                const int sy = y - mask_y0;
                if (sx < 0 || sy < 0 || sx >= mask_w || sy >= mask_h) {
                    maskA = 0.0; // mask 矩形之外 = 裁掉
                } else if (!mask_alpha && !mask_luma) {
                    maskA = 1.0; // 全黑占位：只用矩形
                } else {
                    const int mx = sx * mask->w / mask_w;
                    const int my = sy * mask->h / mask_h;
                    const size_t mi = (size_t(my) * size_t(mask->w) +
                                       size_t(mx)) * 4;
                    maskA = mask_alpha
                                ? mask->rgba[mi + 3] / 255.0
                                : (0.299 * mask->rgba[mi + 0] +
                                   0.587 * mask->rgba[mi + 1] +
                                   0.114 * mask->rgba[mi + 2]) / 255.0;
                }
            }
            const double out_a = A * maskA;
            (*out_px)[i] = uint8_t(std::clamp(r * 255.0, 0.0, 255.0) + 0.5);
            (*out_px)[i + 1] = uint8_t(std::clamp(g * 255.0, 0.0, 255.0) + 0.5);
            (*out_px)[i + 2] = uint8_t(std::clamp(b * 255.0, 0.0, 255.0) + 0.5);
            (*out_px)[i + 3] =
                uint8_t(std::clamp(out_a * 255.0, 0.0, 255.0) + 0.5);
        }
    }
}

TextureRef RenderEngine::upload_baked_texture(const std::vector<uint8_t>& px,
                                              int w, int h) {
    TextureRef baked = backend_->create_texture(w, h, TextureAccess::Static);
    if (baked) {
        backend_->update_texture(baked, px.data(), w * 4);
        backend_->set_texture_blend(baked, BlendMode::Blend);
    }
    return baked;
}

const oa::media::Image* RenderEngine::resolve_image(const std::string& name)
{
    if (name.empty()) return nullptr;
    const auto it = decoded.find(name);
    if (it != decoded.end()) {
        decoded_use_[name] = ++cache_stamp_; // LRU refresh
        return &it->second;
    }
    std::string resolved = host_ ? host_->resolve_magic_path(name) : name;
    std::optional<std::vector<uint8_t>> bytes;
    // Try raw / .png / .jpg, then the same names under the _data/ root.
    std::vector<std::string> candidates{resolved, resolved + ".png", resolved + ".jpg"};
    if (!resolved.empty() && resolved[0] != ':' && resolved.rfind("_data/", 0) != 0) {
        candidates.push_back("_data/" + resolved);
        candidates.push_back("_data/" + resolved + ".png");
        candidates.push_back("_data/" + resolved + ".jpg");
    }
    for (const std::string& cand : candidates) {
        if (auto b = overlay_read(cand)) {
            bytes = b;
            break;
        }
        if (auto b = fs_->read(cand)) {
            bytes = b;
            break;
        }
    }
    // .lnq indirection: one-line text pointing at the real image.
    if (!bytes) {
        std::optional<std::vector<uint8_t>> lnq;
        std::vector<std::string> lnq_candidates{resolved + ".lnq"};
        if (!resolved.empty() && resolved[0] != ':' && resolved.rfind("_data/", 0) != 0)
            lnq_candidates.push_back("_data/" + resolved + ".lnq");
        for (const std::string& cand : lnq_candidates) {
            if (auto b = overlay_read(cand)) {
                lnq = b;
                break;
            }
            if (auto b = fs_->read(cand)) {
                lnq = b;
                break;
            }
        }
        if (lnq) {
            std::string target(reinterpret_cast<const char*>(lnq->data()), lnq->size());
            if (const size_t nl = target.find_first_of("\r\n"); nl != std::string::npos)
                target.resize(nl);
            while (!target.empty() && (target.back() == ' ' || target.back() == '\t'))
                target.pop_back();
            // The pointer is written in the game's own path vocabulary: the
            // leading `os_name_path/` is the project's data root (the archive
            // root itself for this family, published by first.iet).
            const std::string os_prefix = "os_name_path/";
            if (target.rfind(os_prefix, 0) == 0) {
                std::string data_root = "_data/";
                if (auto v = host_ ? host_->host_variable("os_name_path")
                                   : std::nullopt) {
                    const std::string& s = *v;
                    if (!s.empty()) data_root = s.back() == '/' ? s : s + "/";
                }
                target = data_root + target.substr(os_prefix.size());
            }
            if (!target.empty()) {
                if (auto b = overlay_read(target)) bytes = b;
                else if (auto c = fs_->read(target)) bytes = c;
            }
        }
    }
    if (!bytes) return nullptr;
    oa::media::Image img;
    if (!oa::media::decode_image(*bytes, img)) return nullptr;
    decoded_note(name, std::move(img));
    std::printf("[app] texture: %s (%dx%d)\n", resolved.c_str(), decoded[name].w,
        decoded[name].h);
    return &decoded[name];
}

/// Insert decoded pixels with cache accounting, then trim the cache to its
/// byte cap. Eviction destroys the GPU textures mirroring the evicted
/// pixels (the plain asset texture and every masked composite built from
/// it) — they re-create on demand if the scene shows them again.
void RenderEngine::decoded_note(const std::string& name, oa::media::Image&& img) {
    decoded_bytes_ += img.rgba.size();
    decoded[name] = std::move(img);
    decoded_use_[name] = ++cache_stamp_;
    decoded_evict_if_needed();
}

void RenderEngine::decoded_evict_if_needed() {
    static const size_t cap_mb = size_t(1024);
    if (cap_mb == 0 || decoded_bytes_ <= cap_mb * 1024ull * 1024ull) return;
    // least-recently used first (oldest stamp)
    std::vector<std::pair<uint64_t, std::string>> order;
    order.reserve(decoded_use_.size());
    for (const auto& [name, stamp] : decoded_use_)
        order.emplace_back(stamp, name);
    std::sort(order.begin(), order.end());
    for (const auto& [stamp, name] : order) {
        if (decoded_bytes_ <= cap_mb * 1024ull * 1024ull) break;
        const auto di = decoded.find(name);
        if (di == decoded.end()) continue; // composite key already gone
        decoded_bytes_ -= di->second.rgba.size();
        decoded.erase(di);
        // destroy the GPU mirrors: the plain asset texture + masked composites
        const oa::render::TextureKey base = oa::render::asset_key(name);
        const std::string masked_prefix = name + '';
        for (auto it = textures.lower_bound(base); it != textures.end();) {
            if (it->first.domain != oa::render::TextureKey::Domain::Asset ||
                (it->first.name != name &&
                 it->first.name.compare(0, masked_prefix.size(), masked_prefix) != 0))
                break;
            if (it->second) backend_->destroy_texture(it->second);
            it = textures.erase(it);
        }
        decoded_use_.erase(name);
    }
}

// Host-frame pump: emote first, then video layer/overlay frames.



TextureRef RenderEngine::texture_for_asset(const std::string& name)
{
    return texture_for_key(oa::render::asset_key(name));
}

void RenderEngine::forget_asset(const std::string& name)
{
    if (name.empty()) return;
    // 解码像素和贴图都按层 content key（path + file，不带扩展名）缓存：
    // 丢掉这一份，按新文件重新解码/上传，再把画面标脏 —— 下一帧就是新图。
    if (const auto it = decoded.find(name); it != decoded.end()) {
        decoded_bytes_ -= std::min(decoded_bytes_, it->second.rgba.size());
        decoded.erase(it);
        decoded_use_.erase(name);
    }
    const oa::render::TextureKey key = oa::render::asset_key(name);
    if (const auto it = textures.find(key); it != textures.end()) {
        if (it->second) backend_->destroy_texture(it->second);
        textures.erase(it);
    }
    if (backend_) (void)texture_for_asset(name);
    request_repaint();
}

TextureRef RenderEngine::texture_for_key(const oa::render::TextureKey& key)
{
    if (key.empty()) return nullptr;
    const auto it = textures.find(key);
    if (it != textures.end()) return it->second;
    // 只有资源域会解码；宿主内容的纹理由层直接持有。
    if (!key.is_asset()) return nullptr;
    const oa::media::Image* img = resolve_image(key.name);
    if (!img) return nullptr;
    TextureRef tex = make_texture(*img);
    if (!tex) return nullptr;
    textures[key] = tex;
    return tex;
}

RenderEngine::CacheStats RenderEngine::cache_stats() const
{
    CacheStats out;
    out.host_textures = textures.size();
    out.decoded_images = decoded.size();
    out.emote_canvases = 0;
    out.emote_atlases = emote_atlases_.size();
    return out;
}

std::optional<std::pair<double, double>> RenderEngine::decoded_size(const oa::render::TextureKey& key) const
{
    // ContentSizeSource: decoded lookup, Asset domain only.
    if (key.empty() || !key.is_asset()) return std::nullopt;
    const auto di = decoded.find(key.name);
    if (di == decoded.end()) return std::nullopt;
    return std::make_pair(double(di->second.w), double(di->second.h));
}


TextureRef RenderEngine::texture_for_masked_key(
    const oa::render::TextureKey& base, const std::string& mask)
{
    if (base.empty()) return nullptr;
    // Mask composition is Asset-only.
    if (!base.is_asset() || mask.empty()) return texture_for_key(base);
    const std::string key = base.name + std::string("\x1f") + mask;
    const oa::render::TextureKey masked = oa::render::asset_key(key);
    const auto it = textures.find(masked);
    if (it != textures.end()) return it->second;
    const oa::media::Image* fimg = resolve_image(base.name);
    const oa::media::Image* mimg = resolve_image(mask);
    if (!fimg || !mimg || fimg->w != mimg->w || fimg->h != mimg->h) {
        return texture_for_key(base); // mask ignored on failure/mismatch
    }
    oa::media::Image out;
    out.w = fimg->w;
    out.h = fimg->h;
    out.rgba = fimg->rgba;
    for (size_t i = 0; i + 3 < out.rgba.size(); i += 4) {
        out.rgba[i + 3] =
            (uint8_t)(((uint16_t)out.rgba[i + 3] * (uint16_t)mimg->rgba[i]) / 255u);
    }
    TextureRef tex = make_texture(out);
    if (!tex) return nullptr;
    decoded_note(key, std::move(out)); // cache pixels (hit sampling etc.)
    textures[masked] = tex;
    return tex;
}

bool RenderEngine::ensure_decoded(const oa::render::TextureKey& key) {
    // 计划构建期的"生产者前置"：只解像素，不建 GPU 纹理（上传归栅格化）。
    if (key.empty() || !key.is_asset()) return false;
    if (decoded.find(key.name) != decoded.end()) return true;
    return resolve_image(key.name) != nullptr;
}

uint8_t RenderEngine::alpha_byte(double a) {
    if (a < 0) a = 0;
    if (a > 1) a = 1;
    return uint8_t(a * 255.0 + 0.5);
}

std::optional<std::pair<double, double>> RenderEngine::hit_size(void* userdata, const oa::render::Layer& l) {
    RenderEngine* ptr = static_cast<RenderEngine*>(userdata);
    // Hit size: content key → decoded size.
    if (!oa::render::textured_content(l)) return std::nullopt;
    if (l.host_bound) {
        if (l.tex_w > 0 && l.tex_h > 0)
            return std::make_pair(double(l.tex_w), double(l.tex_h));
        return std::nullopt;
    }
    const oa::render::TextureKey key = oa::render::content_texture_key(l);
    if (auto size = ptr->decoded_size(key)) return size;
    // Headless has no decoded pixels; probe the file header instead so
    // natural size for their hit quad.
    if (!ptr->backend_ && !key.empty() && key.is_asset()) {
        return ptr->probe_asset_size(key.name);
    }
    return std::nullopt;
}

namespace {

/// PNG/JPEG natural size from the first bytes (no pixel decode).
bool image_header_size(const std::vector<uint8_t>& b, int* w, int* h) {
    static const unsigned char kPng[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (b.size() >= 24 && std::memcmp(b.data(), kPng, 8) == 0) {
        *w = (int)((uint32_t(b[16]) << 24) | (uint32_t(b[17]) << 16) |
                   (uint32_t(b[18]) << 8) | uint32_t(b[19]));
        *h = (int)((uint32_t(b[20]) << 24) | (uint32_t(b[21]) << 16) |
                   (uint32_t(b[22]) << 8) | uint32_t(b[23]));
        return *w > 0 && *h > 0;
    }
    if (b.size() >= 4 && b[0] == 0xFF && b[1] == 0xD8) {
        size_t i = 2;
        while (i + 9 < b.size()) {
            if (b[i] != 0xFF) {
                ++i;
                continue;
            }
            const uint8_t marker = b[i + 1];
            if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
                i += 2;
                continue;
            }
            const size_t len = (size_t(b[i + 2]) << 8) | b[i + 3];
            const bool sof = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 &&
                             marker != 0xC8 && marker != 0xCC;
            if (sof && i + 9 < b.size()) {
                *h = (int)((uint32_t(b[i + 5]) << 8) | b[i + 6]);
                *w = (int)((uint32_t(b[i + 7]) << 8) | b[i + 8]);
                return *w > 0 && *h > 0;
            }
            if (len < 2) break;
            i += 2 + len;
        }
    }
    return false;
}

} // namespace

std::optional<std::pair<double, double>> RenderEngine::probe_asset_size(const std::string& name) {
    const auto cached = probed_sizes_.find(name);
    if (cached != probed_sizes_.end()) {
        return cached->second.first > 0 ? std::optional<std::pair<double, double>>(cached->second)
                                        : std::nullopt;
    }
    std::string resolved = host_ ? host_->resolve_magic_path(name) : name;
    std::optional<std::vector<uint8_t>> bytes;
    for (const std::string& cand : {resolved, resolved + ".png", resolved + ".jpg"}) {
        if (auto b = overlay_read(cand)) {
            bytes = b;
            break;
        }
        if (auto b = fs_->read(cand)) {
            bytes = b;
            break;
        }
    }
    if (!bytes && resolved.size() >= 4 &&
        resolved.compare(resolved.size() - 4, 4, ".lnq") == 0) {
        // .lnq is a text pointer at the real image; the caller passes the
        // extension-less name, so probe that variant too.
        if (auto b = fs_->read(resolved)) bytes = b;
    }
    int w = 0, h = 0;
    if (!bytes || !image_header_size(*bytes, &w, &h)) {
        probed_sizes_.emplace(name, std::make_pair(0.0, 0.0));
        return std::nullopt;
    }
    const std::pair<double, double> size{double(w), double(h)};
    probed_sizes_.emplace(name, size);
    return size;
}

std::optional<uint8_t> RenderEngine::alpha_sampler(void* userdata, const oa::render::Layer& l, int tx, int ty)
{
    RenderEngine* ptr = static_cast<RenderEngine*>(userdata);
    // 采样只走解码缓存,宿主供帧回退层 alpha。
    if (!oa::render::textured_content(l)) return std::nullopt;
    if (l.host_bound) {
        // 宿主纹理在 GPU 侧：回退层 alpha（调用方按不透明处理）。
        (void)tx;
        (void)ty;
        return std::nullopt;
    }
    const oa::render::TextureKey key = oa::render::content_texture_key(l);
    if (key.empty() || !key.is_asset()) return std::nullopt; // 上传纹理无解码像素
    const auto di = ptr->decoded.find(key.name);
    if (di == ptr->decoded.end()) return std::nullopt;
    const oa::media::Image& img = di->second;
    if (tx < 0 || ty < 0 || tx >= img.w || ty >= img.h) return std::nullopt;
    return img.rgba[(size_t(ty) * img.w + size_t(tx)) * 4 + 3];
}

void RenderEngine::process_event(const oa::runtime::Event& e)
{
    using K = oa::runtime::Event::Kind;
    // Scene/text events are consumed by the runtime; only trans/flip arrive.
    if (e.kind == K::LayerEventCmd) {
        // LayerEventCmd is a recognized no-op here.
    }
    else if (e.kind == K::Trans) {
        // [trans]: start the transition (type 0 clears).
        ++trans_events;
        if (trans_events <= 8) {
            std::string dbg;
            for (const auto& [k, v] : e.params) dbg += k + "=" + v + " ";
            std::printf("[app] trans event #%d f=%llu params: %s\n",
                        (int)trans_events, (unsigned long long)host_->now_ms(),
                        dbg.c_str());
        }
        // A new transition re-resolves its rule texture once.
        trans_rule_tex = nullptr;
        trans_rule_checked_ = false;
        host_->transition_begin(e.params);
    }
    else if (e.kind == K::Flip) {
        // [flip] requests a repaint; it must not cancel a live transition.
    }
}

void RenderEngine::render_begin()
{
    if (!backend_) return;
    if (stage_rt) {
        backend_->set_target(stage_rt);
        backend_->clear_clip();
    }
    backend_->set_draw_color(0, 0, 0, 255);
    backend_->clear();
}

void RenderEngine::render_transition_snapshot(bool front, bool opaque_black,
                                              double global_fade)
{
    if (!backend_) return;
    if (!trans_snapshot_tex || trans_snapshot_w != stage_w_ ||
        trans_snapshot_h != stage_h_) {
        if (trans_snapshot_tex) backend_->destroy_texture(trans_snapshot_tex);
        trans_snapshot_tex = backend_->create_texture(stage_w_, stage_h_,
                                                      TextureAccess::Target);
        trans_snapshot_w = stage_w_;
        trans_snapshot_h = stage_h_;
        if (!trans_snapshot_tex) return;
        backend_->set_texture_blend(trans_snapshot_tex, BlendMode::Blend);
    }
    ensure_plan(scene(), global_fade, front, &trans_plan_, &trans_plan_cache_);
    backend_->set_target(trans_snapshot_tex);
    backend_->clear_clip();
    if (opaque_black) {
        backend_->set_draw_color(0, 0, 0, 255);
        backend_->clear();
    } else {
        // Transparent background: only the snapshot content is overlaid.
        backend_->set_draw_color(0, 0, 0, 0);
        backend_->clear();
    }
    backend_->set_draw_color(0, 0, 0, 255);
    record_plan(&render_list_, trans_plan_, scene(), front);
    execute_current_list();
    backend_->set_target(stage_rt ? stage_rt : nullptr);
    backend_->clear_clip();
}

void RenderEngine::progress_transition_overlay(uint64_t now_ms, bool rule)
{
    // Old displayed scene over new scene as a rule dissolve, or the new scene
    // snapshot faded in (alpha 0→1) over the live displayed scene.
    if (!backend_ || !trans_snapshot_tex || !transition_) return;
    if (!transition_->is_in_progress(now_ms)) return;
    const double p = transition_->progress(now_ms);
    const FRect full{0, 0, float(trans_snapshot_w), float(trans_snapshot_h)};
    backend_->clear_clip();
    if (rule) {
        bool drew = false;
        if (!trans_rule_checked_) {
            trans_rule_checked_ = true;
            const std::string& r = transition_->rule();
            trans_rule_tex = r.empty() ? nullptr : texture_for_asset(r);
        }
        if (trans_rule_tex) {
            backend_->set_texture_alpha_mod(trans_snapshot_tex, 255);
            backend_->set_texture_color_mod(trans_snapshot_tex, 255, 255, 255);
            const int vague = std::clamp(transition_->vague(), 0, 255);
            float band = float(vague) / 255.0f;
            if (band < 1.0f / 255.0f) band = 1.0f / 255.0f;
            drew = backend_->draw_rule_transition(trans_snapshot_tex,
                                                  trans_rule_tex, float(p), band);
        }
        if (!drew) {
            // Rule unavailable: crossfade fallback (old snapshot fades out
            // over the new base — the previous capture behavior).
            const double op = 1.0 - p;
            if (op > 0.0) {
                backend_->set_texture_alpha_mod(trans_snapshot_tex, alpha_byte(op));
                backend_->draw_texture(trans_snapshot_tex, nullptr, &full);
            }
        }
        return;
    }
    if (p > 0.0) {
        backend_->set_texture_alpha_mod(trans_snapshot_tex, alpha_byte(p));
        backend_->set_texture_color_mod(trans_snapshot_tex, 255, 255, 255);
        backend_->draw_texture(trans_snapshot_tex, nullptr, &full);
    }
}

void RenderEngine::render_end()
{
    if (!backend_) return;
    if (stage_rt) {
        backend_->set_target(nullptr);
        backend_->clear_clip();
        backend_->set_draw_color(0, 0, 0, 255);
        backend_->clear();
        const FRect full{ 0.0f, 0.0f, float(stage_w_), float(stage_h_) };
        backend_->draw_texture(stage_rt, nullptr, &full);
        stage_frame_valid_ = true;
    }
    backend_->present();
    if (stage_rt) backend_->set_target(stage_rt);
}

void RenderEngine::begin_all_delete(uint64_t time_ms, uint64_t now_ms)
{
    all_delete_start_ms_ = now_ms;
    all_delete_duration_ms_ = time_ms;
    all_delete_active_ = true;
    dirty_ = true;
}

double RenderEngine::all_delete_fade(uint64_t now_ms) const
{
    if (!all_delete_active_ || all_delete_duration_ms_ == 0) return 1.0;
    const uint64_t elapsed =
        now_ms >= all_delete_start_ms_ ? now_ms - all_delete_start_ms_ : 0;
    const double p = elapsed >= all_delete_duration_ms_
                         ? 1.0
                         : double(elapsed) / double(all_delete_duration_ms_);
    return 1.0 - p;
}

bool RenderEngine::all_delete_expired(uint64_t now_ms) const
{
    return all_delete_active_ && all_delete_duration_ms_ != 0 &&
           now_ms >= all_delete_start_ms_ + all_delete_duration_ms_;
}

void RenderEngine::stop_all_delete()
{
    all_delete_active_ = false;
    all_delete_start_ms_ = 0;
    all_delete_duration_ms_ = 0;
    dirty_ = true;
}

void RenderEngine::note(Note what)
{
    // 统计 + **强制重绘**。
    //
    // 曾经想只留 revision 一个失效信号（把这里降级成纯统计），但那要求
    // "所有写路径都 touch()"。实际并不是：恢复事件行、宿主纹理刷新、
    // 读档后的部分簿记都不经过 touch —— 少一次重绘，屏幕上就留着上一帧的
    // 字（"读档后文字残留"正是这个形状）。两个信号宁可多画一帧。
    dirty_ = true;
    switch (what) {
        case Note::Layer: ++stats_.layers; break;
        case Note::Tween: ++stats_.tweens; break;
        case Note::TweenComplete: ++stats_.tween_done; break;
        case Note::Text: ++stats_.text; break;
        case Note::MessageSwitch: ++stats_.message_switch; break;
    }
}

bool RenderEngine::render_frame(uint64_t now_ms, double global_fade)
{
    if (!backend_) {
        frame_presented_ = false;
        return false;
    }

    const bool trans_active = transition_ && transition_->active();
    const bool trans_draw = transition_ && transition_->is_in_progress(now_ms);
    // Text is live content: share [chgmsg]/print text onto the displayed tree
    // unless a transition is showing both trees (publish hands it over then).
    if (!trans_active) scene().sync_text_to_front();

    const bool text_changed = text().revision() != last_text_rev_;
    last_text_rev_ = text().revision();
    const bool animated = scene().has_tweens() || scene().has_anime();
    const bool fade_active = global_fade < 1.0;
    // 任何层写（含源更新纹理后的 set_host_texture）都递增 back/front 版本 ⇒ 重绘。
    const bool scene_changed = dirty_ ||
                               scene().revision() != last_scene_rev_ ||
                               scene().front_revision() != last_front_rev_;

    const bool need = scene_changed || !rendered_any_ ||
                      animated || trans_active || trans_draw ||
                      text_changed || fade_active;
    dirty_ = false;
    frame_presented_ = false;
    if (!need) return false;

    render_begin();
    if (trans_draw) {
        if (transition_->type() == 2) {
            // Rule dissolve: live new (back) scene as base on the stage; the
            // old displayed (front) scene is re-rendered every frame into the
            // snapshot and rule-masked over it — no frozen capture.
            ensure_plan(scene(), global_fade, /*front=*/false, &plan_,
                        &plan_cache_);
            record_plan(&render_list_, plan_, scene(), /*front=*/false);
            execute_current_list();
            render_transition_snapshot(/*front=*/true, /*opaque_black=*/true,
                                       global_fade);
            progress_transition_overlay(now_ms, /*rule=*/true);
        } else {
            // Crossfade: live old displayed (front) scene as base; the pending
            // new (back) scene is re-rendered every frame into the snapshot
            // and faded in (alpha 0→1) over it — no ghosting from a frozen
            // capture while layers move.
            ensure_plan(scene(), global_fade, /*front=*/true, &plan_,
                        &plan_cache_);
            record_plan(&render_list_, plan_, scene(), /*front=*/true);
            execute_current_list();
            render_transition_snapshot(/*front=*/false, /*opaque_black=*/false,
                                       global_fade);
            progress_transition_overlay(now_ms, /*rule=*/false);
        }
    } else {
        if (!trans_active) {
            trans_rule_tex = nullptr;
            trans_rule_checked_ = false;
        }
        ensure_plan(scene(), global_fade, /*front=*/true, &plan_, &plan_cache_);
        record_plan(&render_list_, plan_, scene(), /*front=*/true);
        execute_current_list();
    }
    render_end();

    last_scene_rev_ = scene().revision();
    last_front_rev_ = scene().front_revision();

    if (vsync_active_) {
        const uint64_t real_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (prev_present_ms_ && real_ms > prev_present_ms_) {
            const double d = double(real_ms - prev_present_ms_);
            present_ema_ms_ =
                present_ema_ms_ < 0 ? d : present_ema_ms_ * 0.9 + d * 0.1;
            if (++present_samples_ > 60 && present_ema_ms_ < 3.5) {
                vsync_active_ = false;
                std::printf("[render] vsync is not pacing presentation (%.1f ms "
                            "between frames); using the timer delay instead\n",
                            present_ema_ms_);
            }
        }
        prev_present_ms_ = real_ms ? real_ms : 1;
    }

    rendered_any_ = true;
    frame_presented_ = true;
    return true;
}

std::optional<std::vector<uint8_t>> RenderEngine::capture_frame(uint32_t* w,
                                                               uint32_t* h)
{
    oa::media::Image img;
    if (!snapshot_renderer(img) || img.w <= 0 || img.h <= 0) return std::nullopt;
    if (w) *w = uint32_t(img.w);
    if (h) *h = uint32_t(img.h);
    return std::move(img.rgba);
}

namespace {

const std::string* prop_of(const Layer& l, const char* k) {
    const auto it = l.props.find(k);
    return it == l.props.end() ? nullptr : &it->second;
}

bool prop_truthy(const std::string* v) {
    return v && (*v == "1" || *v == "true" || *v == "on" || *v == "yes");
}

int intermediate_mode_of(const Layer& l) {
    return intermediate_render_mode(l);
}

// 组语义门（旧 renderer 私有实现的逐条搬移；本 TU 内纯函数）。

bool plan_group_needs_offscreen(const Layer& l) {
    if (intermediate_mode_of(l) == 0) return false;
    if (intermediate_mode_of(l) == 2) return true;
    if (l.alpha < 1.0 - 1e-9) return true;
    if (prop_of(l, "colormultiply")) return true;
    if (prop_truthy(prop_of(l, "grayscale"))) return true;
    if (prop_truthy(prop_of(l, "negative"))) return true;
    if (prop_of(l, "intermediate_render_mask")) return true;
    // File-less container clip crops the subtree (texture clip stays source).
    if (l.file.empty() && l.has_clip) return true;
    const std::string* lm = prop_of(l, "layermode");
    if (lm && *lm != "alpha" && !lm->empty()) return true;
    return false;
}

bool plan_group_path_required(const Layer& l) {
    return intermediate_mode_of(l) != 0 && plan_group_needs_offscreen(l);
}

std::optional<std::array<double, 3>> parse_color_multiply(const std::string& v) {
    auto hexd = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string s = v;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s = s.substr(2);
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    // Artemis 语义: "0" / "0x0" / 空 = 关闭染色(白乘,不乘)。
    if (s.empty() || s == "0") return std::nullopt;
    if ((s.size() == 6 || s.size() == 8) &&
        std::all_of(s.begin(), s.end(),
                    [&](char c) { return hexd(c) >= 0; })) {
        const size_t off = s.size() == 8 ? 2 : 0; // AARRGGBB -> skip AA
        std::array<double, 3> out{};
        for (int i = 0; i < 3; ++i) {
            out[(size_t)i] = double(hexd(s[off + size_t(i) * 2]) * 16 +
                                    hexd(s[off + size_t(i) * 2 + 1])) /
                             255.0;
        }
        return out;
    }
    std::array<double, 3> out{};
    size_t pos = 0;
    for (int i = 0; i < 3; ++i) {
        const size_t comma = s.find(',', pos);
        const std::string part =
            s.substr(pos, comma == std::string::npos ? std::string::npos
                                                    : comma - pos);
        try {
            const double vv = std::stod(part);
            out[(size_t)i] = std::clamp(vv, 0.0, 255.0) / 255.0;
        } catch (...) {
            return std::nullopt;
        }
        if (comma == std::string::npos) return out;
        pos = comma + 1;
    }
    return std::optional(out);
}

} // namespace

// ---------------------------------------------------------------------------
// RenderPlan
// ---------------------------------------------------------------------------

void RenderPlan::clear() {
    items_.clear(); // 容量保留：每帧重建无堆抖动
    content_count = 0;
    glyph_count = 0;
    group_count = 0;
}

PlanItem& RenderPlan::push(PlanOp op, std::string id) {
    PlanItem& it = items_.emplace_back();
    it.op = op;
    it.id = std::move(id);
    it.z = uint32_t(items_.size() - 1);
    switch (op) {
        case PlanOp::Content:
            ++content_count;
            break;
        case PlanOp::Glyphs:
            ++glyph_count;
            break;
        case PlanOp::GroupBegin:
        case PlanOp::GroupEnd:
            ++group_count;
            break;
    }
    return it;
}

// ---------------------------------------------------------------------------
// 计划构建：层树 → 绘制项流
// ---------------------------------------------------------------------------
namespace {

struct Builder {
    const PlanInput& in;
    RenderPlan* out;
    /// 组背板锚框缓存（与旧 anchor_frame_cache_ 同语义，仅本次构建有效）。
    std::map<std::string, std::optional<IRect>> anchor_cache;

    // 树别分派：front=true 读已发布/显示的 front 树，false 读可编辑 back 树。
    const std::vector<SceneNode*>& roots_of() const {
        return in.front ? in.scene->roots_front() : in.scene->roots();
    }
    const Layer& root_props_of() const {
        return in.front ? in.scene->root_props_front() : in.scene->root_props();
    }
    const SceneNode* overlay_of() const {
        return in.front ? in.scene->overlay_node_front() : in.scene->overlay_node();
    }
    bool visible_of(const std::string& id) const {
        return in.front ? in.scene->is_effectively_visible_front(id)
                        : in.scene->is_effectively_visible(id);
    }
    bool world_transform_of(const std::string& id, Affine2* out) const {
        return in.front ? in.scene->world_transform_front(id, out)
                        : in.scene->world_transform(id, out);
    }
    bool world_rect_of(const std::string& id, double w, double h, double* x,
                       double* y, double* ow, double* oh) const {
        return in.front ? in.scene->world_rect_front(id, w, h, x, y, ow, oh)
                        : in.scene->world_rect(id, w, h, x, y, ow, oh);
    }
    bool msg_drawable_of(const std::string& id, bool positioned) const {
        return in.front
                   ? in.scene->is_message_layer_drawable_front(id, positioned)
                   : in.scene->is_message_layer_drawable(id, positioned);
    }
    std::vector<const Layer*> draw_order_of() const {
        return in.front ? in.scene->draw_order_front() : in.scene->draw_order();
    }

    std::optional<std::array<double, 4>> layer_world_rect(const Layer& l) {
        if (!in.sizes) return std::nullopt;
        const ContentQuad q = content_quad(l, *in.sizes);
        if (!q.has) return std::nullopt;
        double x = 0, y = 0, w = 0, h = 0;
        if (!world_rect_of(l.id, q.w, q.h, &x, &y, &w, &h))
            return std::nullopt;
        return std::array<double, 4>{x, y, w, h};
    }

    /// 与组同原点的最后一张纹理背板的并集（裁剪窗对齐用）。
    std::optional<IRect> anchor_frame(const Layer& l) {
        const auto cit = anchor_cache.find(l.id);
        if (cit != anchor_cache.end()) return cit->second;
        std::optional<IRect> frame;
        do {
            Affine2 t;
            if (!world_transform_of(l.id, &t)) break;
            double ox = 0, oy = 0;
            t.transform_point(0, 0, &ox, &oy);
            const std::string sub = l.id + ".";
            for (const Layer* q : draw_order_of()) {
                if (q == &l) break; // anchor quads draw BEFORE the group
                if (!textured_content(*q)) continue;
                // 不可见的背板不能收紧裁剪窗：存档恢复会把消息窗口的
                // 平板层（world 1280x120）一起建出来，父层仍隐藏；若参与
                // 求交，标题组的全屏 clip 会被切成顶部 120px（标题下方全黑）。
                if (!visible_of(q->id)) continue;
                if (q->id.size() > l.id.size() &&
                    q->id.compare(0, sub.size(), sub) == 0)
                    continue; // safety: no subtree quad qualifies
                const auto qr = layer_world_rect(*q);
                if (!qr) continue;
                const double qx = (*qr)[0], qy = (*qr)[1];
                if (std::fabs(qx - ox) > 0.5 || std::fabs(qy - oy) > 0.5)
                    continue; // must share the group's origin
                const IRect r{int(std::floor(qx)), int(std::floor(qy)),
                              int(std::ceil(qx + (*qr)[2])) - int(std::floor(qx)),
                              int(std::ceil(qy + (*qr)[3])) - int(std::floor(qy))};
                if (!frame) {
                    frame = r;
                    continue;
                }
                const IRect a = *frame, b = r;
                const int lx = std::max(a.x, b.x);
                const int ly = std::max(a.y, b.y);
                const int rx = std::min(a.x + a.w, b.x + b.w);
                const int ry = std::min(a.y + a.h, b.y + b.h);
                frame = (rx > lx && ry > ly)
                            ? std::optional<IRect>(IRect{lx, ly, rx - lx, ry - ly})
                            : std::nullopt;
                if (!frame) break;
            }
        } while (false);
        anchor_cache[l.id] = frame;
        return frame;
    }

    /// 一组离屏合成的求值参数（旧 resolve_group_plan 的逐条搬移）。
    PlanComposite group_plan(const Layer& layer, std::optional<IRect> inherited) {
        PlanComposite p;
        if (inherited) {
            p.clip.has = true;
            p.clip.rect = *inherited;
        }
        if (const std::string* cv = prop_of(layer, "clip")) {
            std::array<double, 4> c{0, 0, 0, 0};
            const int used = std::sscanf(cv->c_str(), "%lf,%lf,%lf,%lf", &c[0],
                                         &c[1], &c[2], &c[3]);
            if (used == 4) {
                if (const auto r = world_aabb_local(layer, c[0], c[1], c[2], c[3])) {
                    std::optional<IRect> crop = r;
                    // Anchor confinement applies only to file-less containers.
                    if (!textured_content(layer)) {
                        if (const auto f = anchor_frame(layer)) {
                            const IRect a = *crop, b = *f;
                            const int lx = std::max(a.x, b.x);
                            const int ly = std::max(a.y, b.y);
                            const int rx = std::min(a.x + a.w, b.x + b.w);
                            const int ry = std::min(a.y + a.h, b.y + b.h);
                            if (rx > lx && ry > ly)
                                crop = IRect{lx, ly, rx - lx, ry - ly};
                        }
                    }
                    if (p.clip.has) {
                        const IRect a = p.clip.rect, b = *crop;
                        const int lx = std::max(a.x, b.x);
                        const int ly = std::max(a.y, b.y);
                        const int rx = std::min(a.x + a.w, b.x + b.w);
                        const int ry = std::min(a.y + a.h, b.y + b.h);
                        if (rx <= lx || ry <= ly) {
                            p.clip.rect = IRect{0, 0, 0, 0};
                        } else {
                            p.clip.rect = IRect{lx, ly, rx - lx, ry - ly};
                        }
                    } else {
                        p.clip.has = true;
                        p.clip.rect = *crop;
                    }
                }
            }
        }
        // draw-time params: group alpha stays OUT of the bake (alpha-mod at
        // composite time — exact: straight rgb * (a*alpha)).
        p.alpha = layer.alpha;
        std::array<double, 3> cm = {1.0, 1.0, 1.0};
        if (const std::string* cmv = prop_of(layer, "colormultiply")) {
            if (const auto parsed = parse_color_multiply(*cmv)) cm = *parsed;
        }
        p.color_multiply[0] = cm[0];
        p.color_multiply[1] = cm[1];
        p.color_multiply[2] = cm[2];
        p.grayscale = prop_truthy(prop_of(layer, "grayscale"));
        p.negative = prop_truthy(prop_of(layer, "negative"));
        if (const std::string* mv = prop_of(layer, "intermediate_render_mask")) {
            p.has_mask = !mv->empty();
            p.mask = *mv;
        }
        // composite blend onto the parent (layermode uniform)
        if (const std::string* lm = prop_of(layer, "layermode")) {
            if (*lm == "add" || *lm == "additive")
                p.blend = BlendMode::Add;
            else if (*lm == "screen")
                p.blend = BlendMode::Blend; // approx.
            else if (*lm == "multiply" || *lm == "mul")
                p.blend = BlendMode::Mod;
        }
        return p;
    }

    /// 世界矩形（clip 局部矩形 → 层世界 AABB）。
    std::optional<IRect> world_aabb_local(const Layer& l, double x, double y,
                                          double w, double h) {
        Affine2 t;
        if (!world_transform_of(l.id, &t)) return std::nullopt;
        const double cx[4] = {x, x + w, x, x + w};
        const double cy[4] = {y, y, y + h, y + h};
        double minx = 1e300, miny = 1e300, maxx = -1e300, maxy = -1e300;
        for (int i = 0; i < 4; ++i) {
            double px = 0, py = 0;
            t.transform_point(cx[i], cy[i], &px, &py);
            minx = std::min(minx, px);
            maxx = std::max(maxx, px);
            miny = std::min(miny, py);
            maxy = std::max(maxy, py);
        }
        const double x0 = std::floor(minx), y0 = std::floor(miny);
        const double x1 = std::ceil(maxx), y1 = std::ceil(maxy);
        if (x1 <= x0 || y1 <= y0) return std::nullopt;
        return IRect{int(x0), int(y0), int(x1 - x0), int(y1 - y0)};
    }

    /// 一层自身的内容项（纯色或纹理 quad）。无内容则不产生项。
    void emit_content(const Layer& l, const Affine2& world, double op) {
        if (l.file.empty() && l.has_color && l.width > 0 && l.height > 0) {
            PlanItem& it = out->push(PlanOp::Content, l.id);
            it.solid = true;
            std::memcpy(it.solid_rgba, l.solid_rgba, sizeof(it.solid_rgba));
            it.w = l.width;
            it.h = l.height;
            it.world = world;
            it.opacity = op;
            return;
        }
        if (l.host_bound) {
            // 宿主内容（视频帧/emote 画布）：尺寸取层上登记的帧尺寸，
            // 纹理挂在层上，栅格化时 flush 一次。
            const ContentQuad q = content_quad(l, *in.sizes);
            if (!q.has) return;
            PlanItem& it = out->push(PlanOp::Content, l.id);
            it.host = true;
            it.w = q.w;
            it.h = q.h;
            it.world = world;
            it.opacity = op;
            return;
        }
        if (!textured_content(l)) return;
        const TextureKey key = content_texture_key(l);
        if (key.empty() || !in.sizes) return;
        // 与旧绘制路径同序：先保证像素（解码）可用，再问 quad 尺寸 ——
        // 否则首帧资产尚无 decoded 尺寸，quad 会判成“无内容”。
        if (key.is_asset()) in.sizes->ensure_decoded(key);
        const ContentQuad q = content_quad(l, *in.sizes);
        if (!q.has) return;
        PlanItem& it = out->push(PlanOp::Content, l.id);
        it.solid = q.solid;
        it.texture = key;
        it.w = q.w;
        it.h = q.h;
        if (q.has_src) {
            it.has_src = true;
            it.src = FRect{float(q.src_x), float(q.src_y), float(q.src_w),
                           float(q.src_h)};
        }
        it.world = world;
        it.opacity = op;
        if (!l.mask.empty() && key.is_asset())
            it.mask = l.mask;
        if (const std::string* cmv = prop_of(l, "colormultiply")) {
            if (const auto cm = parse_color_multiply(*cmv)) {
                it.has_color_multiply = true;
                for (int i = 0; i < 3; ++i) {
                    it.color_multiply[i] = uint8_t(std::clamp(
                        (*cm)[(size_t)i] * 255.0 + 0.5, 0.0, 255.0));
                }
            }
        }
    }

    /// 该节点的字形（文本就是这个节点的内容）。
    ///
    /// 不再有"槽位 → 消息层"的映射表：`[chgmsg]` 选中的 id 就是节点 id，
    /// 文本存在 `Layer::text` 上。走到哪个节点就画它自己的字。
    void emit_glyphs(const Layer& l, const Affine2& world, double op) {
        if (!l.text || l.text->char_count == 0 || l.text->text_hidden) return;
        if (!msg_drawable_of(l.id, l.text->positioned)) return;
        PlanItem& g = out->push(PlanOp::Glyphs, l.id);
        g.messages = {l.id};
        g.world = world;
        g.opacity = op;
    }

    void walk(const SceneNode& node, const Affine2& parent_world, double parent_op,
              std::optional<IRect> scissor);
    void walk_plain(const SceneNode& node, const Affine2& world, int intermediate,
                    double parent_op, std::optional<IRect> scissor);
    void walk_group(const SceneNode& node, const Affine2& world, double parent_op,
                    std::optional<IRect> scissor);
};

void Builder::walk_plain(const SceneNode& node, const Affine2& world,
                         int intermediate, double parent_op,
                         std::optional<IRect> scissor) {
    const Layer& layer = node.layer;
    // intermediate 组的 alpha 不进子树（组 alpha 由合成一步应用）；
    // 非组节点 = 自身 alpha 下传。
    const double own_op = parent_op * (intermediate != 0 ? 1.0 : layer.alpha);
    emit_content(layer, world, own_op);
    emit_glyphs(layer, world, own_op);
    for (const SceneNode* c : node.children)
        walk(*c, world, own_op, scissor);
}

void Builder::walk_group(const SceneNode& node, const Affine2& world,
                         double parent_op, std::optional<IRect> scissor) {
    const Layer& layer = node.layer;
    const PlanComposite p = group_plan(layer, scissor);
    // Identity composite → inline draw (pixel-identical, skips full-stage bake).
    const bool identity_composite =
        !p.has_mask && !p.grayscale && !p.negative &&
        p.alpha >= 1.0 - 1e-9 && p.blend == BlendMode::Blend &&
        std::abs(p.color_multiply[0] - 1.0) < 1e-9 &&
        std::abs(p.color_multiply[1] - 1.0) < 1e-9 &&
        std::abs(p.color_multiply[2] - 1.0) < 1e-9 &&
        (!p.clip.has || (p.clip.rect.x <= 0 && p.clip.rect.y <= 0 &&
                         p.clip.rect.w >= in.stage_w && p.clip.rect.h >= in.stage_h));
    if (identity_composite) {
        walk_plain(node, world, 1, parent_op, scissor);
        return;
    }
    PlanItem& begin = out->push(PlanOp::GroupBegin, layer.id);
    begin.composite = p;
    begin.world = world;
    begin.opacity = parent_op;
    // group's own content and subtree, group alpha excluded
    emit_content(layer, world, parent_op);
    emit_glyphs(layer, world, parent_op);
    const std::optional<IRect> child_scissor =
        p.clip.has ? std::optional<IRect>(p.clip.rect) : std::nullopt;
    for (const SceneNode* c : node.children)
        walk(*c, world, parent_op, child_scissor);
    out->push(PlanOp::GroupEnd, layer.id);
}

void Builder::walk(const SceneNode& node, const Affine2& parent_world,
                   double parent_op, std::optional<IRect> scissor) {
    const Layer& layer = node.layer;
    if (!visible_of(layer.id)) return;
    const Affine2 world = parent_world * layer.local_transform();
    if (plan_group_path_required(layer)) {
        walk_group(node, world, parent_op, scissor);
        return;
    }
    walk_plain(node, world, intermediate_mode_of(layer), parent_op, scissor);
}

} // namespace

void build_render_plan(const PlanInput& in, RenderPlan* out) {
    if (!out) return;
    out->clear();
    ++out->generation;
    if (!in.scene) return;

    Builder b{in, out, {}};
    // 文本不再是独立的"槽位映射"：它是节点的内容，walk 到节点自己画。
    const Affine2 root_w = b.root_props_of().local_transform();
    const double root_op = b.root_props_of().alpha * in.global_fade;
    for (const SceneNode* r : b.roots_of())
        b.walk(*r, root_w, root_op, std::nullopt);
    // Overlay-video slot: structurally topmost; stage space (root props ignored).
    if (const SceneNode* ov = b.overlay_of())
        b.walk(*ov, Affine2{}, 1.0, std::nullopt);
}

}
