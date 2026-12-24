// Artemis-facing E-mote pose evaluation and CPU raster, built on the
// shared EmoteEngine runtime (node refs / progress pose solving).
#include "emote/emote_file.h"
#include "emote/emote_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nimbus::emote {

namespace {

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// mesh subdivision policy (API in emote_file.h)
// ---------------------------------------------------------------------------
struct MeshDivEnv {
    bool debug = false;
};
const MeshDivEnv& meshdiv_env() {
    static const MeshDivEnv env;
    return env;
}
int clamp_mesh_div(int d) { return std::clamp(d, kEmoteMeshDivMin, kEmoteMeshDivMax); }
int adaptive_mesh_div(double iconW, double iconH) {
    const double diag = std::sqrt(iconW * iconW + iconH * iconH);
    return std::clamp(int(std::lround(diag / 90.0)), 6, 18);
}

// ---------------------------------------------------------------------------
// cubic Bezier patch helpers (bezier_patch_ext)
// ---------------------------------------------------------------------------
inline double bez_b0(double t) { return (1 - t) * (1 - t) * (1 - t); }
inline double bez_b1(double t) { return 3 * t * (1 - t) * (1 - t); }
inline double bez_b2(double t) { return 3 * t * t * (1 - t); }
inline double bez_b3(double t) { return t * t * t; }

void bezier_patch(const float bp[32], double u, double v, double* bx, double* by) {
    const double bu[4] = {bez_b0(u), bez_b1(u), bez_b2(u), bez_b3(u)};
    const double bv[4] = {bez_b0(v), bez_b1(v), bez_b2(v), bez_b3(v)};
    double rx = 0, ry = 0;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double wgt = bu[c] * bv[r];
            rx += double(bp[(r * 4 + c) * 2 + 0]) * wgt;
            ry += double(bp[(r * 4 + c) * 2 + 1]) * wgt;
        }
    }
    *bx = rx;
    *by = ry;
}

// ---------------------------------------------------------------------------
// variable resolution: caller values win over file defaults, then selector
// option labels are derived from the selector value (legacy evaluate_entries).
// ---------------------------------------------------------------------------
std::map<std::string, double> resolve_pose_vars(const EmoteFile& file,
                                                const std::map<std::string, double>& vars) {
    std::map<std::string, double> resolved = vars;
    for (const auto& [k, v] : file.variableDefaults) resolved.emplace(k, v);
    for (const auto& sel : file.selectors) {
        if (sel.options.empty()) continue;
        const auto it = resolved.find(sel.label);
        const double selv = std::clamp(it == resolved.end() ? 0.0 : it->second, 0.0,
                                       double(sel.options.size() - 1));
        for (size_t i = 0; i < sel.options.size(); ++i) {
            const auto& opt = sel.options[i];
            const double d = std::min(1.0, std::fabs(selv - double(i)));
            resolved[opt.label] = opt.onValue + (opt.offValue - opt.onValue) * d;
        }
    }
    if (file.body_ud_to_move_ud) {
        const auto m = resolved.find("move_UD");
        const auto b = resolved.find("body_UD");
        resolved["move_UD"] = (m == resolved.end() ? 0.0 : m->second) +
                              (b == resolved.end() ? 0.0 : b->second);
    }
    return resolved;
}

void collect_leaf_refs(EmoteMotionRef* motion, std::vector<EmoteNodeRef*>* leaves) {
    if (!motion) return;
    std::vector<EmoteNodeRef*> stack;
    stack.reserve(motion->_nodeCache.size());
    for (auto& n : motion->_nodeCache) stack.push_back(&n);
    while (!stack.empty()) {
        EmoteNodeRef* cur = stack.back();
        stack.pop_back();
        if (cur->currentMtn == nullptr) {
            leaves->push_back(cur);
        } else if (cur->currentMtnRef) {
            for (auto& n : cur->currentMtnRef->_nodeCache) stack.push_back(&n);
        }
    }
}

bool mask_layer_drawable(const EmoteNodeRef* layer) {
    if (!layer || !layer->isNeedDraw || !layer->isIcon || !layer->currentNode ||
        layer->currentNode->removed)
        return false;
    if (layer->renderMethod.empty() || layer->_meshVertices.empty() ||
        layer->_meshIndices.empty())
        return false;
    return layer->ic != nullptr && layer->icSource != nullptr;
}

void append_leaf_parts(const EmoteFile& file, const std::vector<EmoteNodeRef*>& leaves,
                       int canvasW, int canvasH, std::vector<EmoteDrawPart>* parts) {
    // Drawable stencil scopes in encounter order -> group ids.
    std::map<const EmoteStencilScope*, int> scope_group;
    auto scope_drawable = [](const EmoteStencilScope* sc) {
        if (!sc) return false;
        for (const auto* l : sc->maskLayers)
            if (mask_layer_drawable(l)) return true;
        return false;
    };
    auto group_of = [&](const EmoteStencilScope* sc) -> int {
        for (const EmoteStencilScope* s = sc; s; s = s->parent) {
            if (!scope_drawable(s)) continue;
            const auto it = scope_group.find(s);
            if (it != scope_group.end()) return it->second;
            const int id = int(scope_group.size());
            scope_group[s] = id;
            return id;
        }
        return -1;
    };
    // Mask-layer leaf -> group id (deepest scope wins).
    std::map<const EmoteNodeRef*, int> mask_role;
    std::map<const EmoteNodeRef*, int> mask_depth;
    auto register_role = [&](const EmoteStencilScope* sc) {
        if (!sc) return;
        const auto g = scope_group.find(sc);
        if (g == scope_group.end()) return;
        int depth = 0;
        for (const EmoteStencilScope* s = sc; s; s = s->parent) ++depth;
        for (const auto* l : sc->maskLayers) {
            if (!mask_layer_drawable(l)) continue;
            const auto it = mask_depth.find(l);
            if (it == mask_depth.end() || depth > it->second) {
                mask_role[l] = g->second;
                mask_depth[l] = depth;
            }
        }
    };
    for (auto* r : leaves) {
        if (!r->isNeedDraw || !r->isIcon || r->renderMethod.empty()) continue;
        if (r->ic == nullptr || r->icSource == nullptr) continue;
        const auto* sc = static_cast<const EmoteStencilScope*>(r->renderMethod.back().stencil);
        if (!scope_drawable(sc)) continue;
        group_of(sc);
    }
    for (const auto& kv : scope_group) register_role(kv.first);

    const double halfW = 0.5 * canvasW;
    const double halfH = 0.5 * canvasH;
    for (auto* r : leaves) {
        if (!r->isNeedDraw || !r->isIcon || r->renderMethod.empty() || !r->currentNode ||
            r->currentNode->removed)
            continue;
        if (r->ic == nullptr || r->icSource == nullptr || r->_meshVertices.empty() ||
            r->_meshIndices.empty())
            continue;
        int si = -1, ii = -1;
        for (size_t i = 0; i < file.sources.size(); ++i)
            if (file.sources[i].get() == r->icSource) {
                si = int(i);
                break;
            }
        if (si >= 0) {
            const auto& src = *file.sources[size_t(si)];
            for (size_t i = 0; i < src.icons.size(); ++i)
                if (&src.icons[i] == r->ic) {
                    ii = int(i);
                    break;
                }
        }
        if (si < 0 || ii < 0) continue;

        EmoteDrawPart part;
        part.source = si;
        part.icon = ii;
        float alpha = 1.0f;
        for (const auto& rm : r->renderMethod) alpha *= rm.opa;
        part.alpha = alpha;
        part.authoredMeshDivision = r->currentNode->meshDivision;
        bool warped = false;
        for (const auto& rm : r->renderMethod)
            if (rm.type == 1) {
                warped = true;
                break;
            }
        part.meshDivision =
            warped ? emote_effective_mesh_division(r->currentNode->meshDivision,
                                                   r->ic->width, r->ic->height)
                   : 1;
        const auto* scope = static_cast<const EmoteStencilScope*>(r->renderMethod.back().stencil);
        int depth = 0;
        for (const EmoteStencilScope* s = scope; s; s = s->parent) ++depth;
        part.type12Depth = depth;
        part.stencil_group = group_of(scope);
        const auto mit = mask_role.find(r);
        if (mit != mask_role.end()) {
            part.mask_role = 1;
            part.mask_group = mit->second;
        }
        part.verts.reserve(r->_meshIndices.size());
        for (uint16_t idx : r->_meshIndices) {
            if (idx >= r->_meshVertices.size()) continue;
            const auto& v = r->_meshVertices[idx];
            part.verts.push_back({(v.x + 1.0) * halfW, (v.y + 1.0) * halfH, v.u, v.v});
        }
        parts->push_back(std::move(part));
    }
}

// Evaluate the base motion once with the shared runtime and hand the built
// EmoteEngine to `consume`.
template <typename F>
bool evaluate_pose(const EmoteFile& file, int midx,
                   const std::map<std::string, double>& resolved, int canvasW,
                   int canvasH, double k, double dx, double dy, F&& consume,
                   std::string* err, bool samplingPhysics = false,
                   EmoteRenderHost* host = nullptr) {
    if (midx < 0 || size_t(midx) >= file.motions.size()) {
        if (err) *err = "emote: base motion not found";
        return false;
    }
    EmoteEngine engine;
    EmotePoseFrame frame;
    emote_init_pose_frame(frame, file, engine, canvasW, canvasH, k, dx, dy);
    engine._mainmotion = &file.motions[size_t(midx)];
    engine.adaptiveMeshFallback = true;
    engine.setPoseVariables(resolved);
    engine.samplingPhysics = samplingPhysics;
    engine.host = host;
    std::vector<EmoteRenderMethod> methods{frame.root};
    engine.progress(0.0f, methods, frame.limit);
    consume(engine, frame);
    return true;
}

struct PoseOptions {
    double k = 1.0;
    double dx = 0.0;
    double dy = 0.0;
};

// StaticRenderOptions -> engine mapping. fitToCanvas needs a bounds pass in
// model px, which identity mapping (k=1, dx=dy=0) produces directly.
bool compute_pose_options(const EmoteFile& file, int midx,
                          const std::map<std::string, double>& resolved, int canvasW,
                          int canvasH, const StaticRenderOptions& opt, PoseOptions* out,
                          std::string* err) {
    double fitK = 1.0, offX = 0.0, offY = 0.0;
    if (opt.fitToCanvas) {
        double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
        bool any = false;
        if (!evaluate_pose(file, midx, resolved, canvasW, canvasH, 1.0, 0.0, 0.0,
                           [&](EmoteEngine& engine, EmotePoseFrame&) {
                               std::vector<EmoteNodeRef*> leaves;
                               collect_leaf_refs(engine._mainMotionRef.get(), &leaves);
                               for (auto* r : leaves) {
                                   if (!r->isNeedDraw || !r->isIcon || r->renderMethod.empty() ||
                                       !r->currentNode || r->currentNode->removed)
                                       continue;
                                   if (r->ic == nullptr || r->icSource == nullptr ||
                                       r->_meshVertices.empty())
                                       continue;
                                   for (const auto& v : r->_meshVertices) {
                                       const double x = (v.x + 1.0) * 0.5 * canvasW;
                                       const double y = (v.y + 1.0) * 0.5 * canvasH;
                                       any = true;
                                       minX = std::min(minX, x);
                                       maxX = std::max(maxX, x);
                                       minY = std::min(minY, y);
                                       maxY = std::max(maxY, y);
                                   }
                               }
                           },
                           err))
            return false;
        if (any && minX <= maxX && minY <= maxY) {
            const double cw = maxX - minX;
            const double ch = maxY - minY;
            if (cw > 0 && ch > 0) {
                const double kx = canvasW / cw;
                const double ky = canvasH / ch;
                fitK = std::min(kx, ky);
                if (fitK > 0) {
                    const double margin = opt.headMargin;
                    const double contentH = ch * fitK;
                    const double top = margin + (canvasH - margin - contentH) * 0.5;
                    offY = top - minY * fitK;
                    offX = (canvasW - cw * fitK) * 0.5 - minX * fitK;
                }
            }
        }
    }
    out->k = fitK * opt.scale;
    out->dx = offX + opt.dx;
    out->dy = offY + opt.dy;
    return true;
}

// ---------------------------------------------------------------------------
// CPU rasterizer (artemis CPU fallback path) over the shared draw parts.
// ---------------------------------------------------------------------------
struct AtlasSampler {
    const uint8_t* rgba;
    int texW, texH;
    float aw, ah, bx, by;
};
struct BilerpTexels {
    const uint8_t* t00;
    const uint8_t* t10;
    const uint8_t* t01;
    const uint8_t* t11;
    float fx, fy;
};
bool bilerp_setup(const AtlasSampler& s, float u, float v, BilerpTexels* b) {
    const float au = u * s.aw + s.bx;
    const float av = v * s.ah + s.by;
    const float x = au * float(s.texW) - 0.5f;
    const float y = av * float(s.texH) - 0.5f;
    int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    float fx = x - float(x0), fy = y - float(y0);
    if (x0 < 0) {
        x0 = 0;
        fx = 0;
    }
    if (x0 > s.texW - 2) {
        x0 = s.texW - 2;
        fx = 1;
    }
    if (y0 < 0) {
        y0 = 0;
        fy = 0;
    }
    if (y0 > s.texH - 2) {
        y0 = s.texH - 2;
        fy = 1;
    }
    b->fx = fx;
    b->fy = fy;
    const size_t row = size_t(s.texW);
    const uint8_t* p = s.rgba + (size_t(y0) * row + size_t(x0)) * 4;
    b->t00 = p;
    b->t10 = p + 4;
    b->t01 = p + row * 4;
    b->t11 = p + row * 4 + 4;
    return true;
}
float bilerp_c(const BilerpTexels& b, int c) {
    const float p00 = float(b.t00[c]);
    const float p10 = float(b.t10[c]);
    const float p01 = float(b.t01[c]);
    const float p11 = float(b.t11[c]);
    const float top = p00 + (p10 - p00) * b.fx;
    const float bot = p01 + (p11 - p01) * b.fx;
    return top + (bot - top) * b.fy;
}

struct SwIconHandle {
    const EmoteSource* source = nullptr;
    const EmoteIcon* icon = nullptr;
};

/// Software render host for the artemis CPU fallback path: consumes the
/// shared EmoteEngine meshes directly (no EmoteDrawPart conversion).
class SwEmoteHost final : public EmoteRenderHost {
public:
    SwEmoteHost(int w, int h) : W(w), H(h) {}
    static constexpr int kMaskSlots = 4;
    void fillMaskPool(EmoteMaskPool& pool) {
        for (int i = 0; i < kMaskSlots; ++i)
            pool.slots.push_back({(void*)&maskTokens_[i], nullptr});
    }
    const std::string& error() const { return error_; }
    void* icon_texture(EmoteFile& f, const EmoteSource& source, const EmoteIcon& icon) override {
        const auto it = icons.find(&icon);
        if (it != icons.end()) return &it->second;
        if (!source.rgbaDecoded) {
            std::string e;
            if (!const_cast<EmoteFile&>(f).ensure_atlas(const_cast<EmoteSource*>(&source), &e))
                error_ = e.empty() ? "emote: atlas decode failed" : e;
        }
        SwIconHandle h{&source, &icon};
        return &icons.emplace(&icon, h).first->second;
    }
    void set_target(void* target) override {
        if (target) {
            const int s = maskSlotOf(target);
            if (s >= 0) {
                targetMaskSlot_ = s;
                target_ = resolveMask(s);
                return;
            }
        }
        targetMaskSlot_ = -1;
        target_ = static_cast<uint8_t*>(target);
    }
    void set_mask(void* mask) override {
        if (!mask) {
            mask_ = nullptr;
            return;
        }
        const int s = maskSlotOf(mask);
        mask_ = s >= 0 ? static_cast<const uint8_t*>(resolveMask(s))
                       : static_cast<const uint8_t*>(mask);
    }
    void set_blend(int blendMode, float, const float* uniformColor, const float*) override {
        blendMode_ = blendMode;
        uniformActive_ = uniformColor != nullptr;
        if (uniformColor)
            for (int i = 0; i < 4; ++i) uniformColor_[i] = uniformColor[i];
    }
    void clear_target(void* target) override {
        if (!target) return;
        const int s = maskSlotOf(target);
        if (s >= 0) {
            resolveMask(s);
            std::memset(maskBuffers_[s].data(), 0, size_t(W) * size_t(H));
            return;
        }
        std::memset(target, 0, size_t(W) * size_t(H) * 4);
    }
    void draw_mesh(const float* vertices, int vertexCount, const uint16_t* indices,
                   int indexCount, void* texture, float opacity,
                   const float* colorModulation) override {
        if (!target_ || !vertices || !indices || vertexCount <= 0 || indexCount <= 0) return;
        if (blendMode_ == 6) return;
        const auto* handle = static_cast<const SwIconHandle*>(texture);
        if (!handle || !handle->source || !handle->icon || handle->source->rgba.empty()) return;
        const EmoteSource& src = *handle->source;
        const EmoteIcon& icon = *handle->icon;
        const int texW = src.textureWidth, texH = src.textureHeight;
        if (texW < 2 || texH < 2) return;
        const AtlasSampler samp{src.rgba.data(), texW, texH,
                                float(icon.width / double(texW)),
                                float(icon.height / double(texH)),
                                float(icon.left / double(texW)),
                                float(icon.top / double(texH))};
        float mod[4] = {1, 1, 1, 1};
        if (colorModulation)
            for (int i = 0; i < 4; ++i) mod[i] = colorModulation[i];
        static thread_local std::vector<float> vx, vy, vu, vv;
        vx.resize(size_t(vertexCount));
        vy.resize(size_t(vertexCount));
        vu.resize(size_t(vertexCount));
        vv.resize(size_t(vertexCount));
        double minYAll = 1e30, maxYAll = -1e30;
        for (int i = 0; i < vertexCount; ++i) {
            const float* v = vertices + size_t(i) * 4;
            vx[size_t(i)] = (v[0] + 1.0f) * 0.5f * W;
            vy[size_t(i)] = (v[1] + 1.0f) * 0.5f * H;
            vu[size_t(i)] = v[2];
            vv[size_t(i)] = v[3];
            if (vy[size_t(i)] < minYAll) minYAll = vy[size_t(i)];
            if (vy[size_t(i)] > maxYAll) maxYAll = vy[size_t(i)];
        }
        const int yRangeMin = std::max(0, int(std::floor(minYAll)));
        const int yRangeMax = std::min(H - 1, int(std::ceil(maxYAll)));
        if (yRangeMin > yRangeMax) return;
        const float edgeBias = vertexCount > 4 ? -0.5f : 0.0f;
        const float uniformR = uniformActive_ ? uniformColor_[0] * 255.0f : 0.0f;
        const float uniformG = uniformActive_ ? uniformColor_[1] * 255.0f : 0.0f;
        const float uniformB = uniformActive_ ? uniformColor_[2] * 255.0f : 0.0f;
        const float uniformA = uniformActive_ ? uniformColor_[3] : 1.0f;
        const bool maskTarget = targetMaskSlot_ >= 0;
        uint8_t* const target = target_;
        const uint8_t* const mask = mask_;
        auto rasterRows = [&](int r0, int r1) {
            for (int ii = 0; ii + 2 < indexCount; ii += 3) {
                const uint16_t i0 = indices[ii], i1 = indices[ii + 1], i2 = indices[ii + 2];
                if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue;
                const double ax = vx[i0], ay = vy[i0];
                const double bx = vx[i1], by = vy[i1];
                const double cx = vx[i2], cy = vy[i2];
                const double minX = std::min({ax, bx, cx});
                const double maxX = std::max({ax, bx, cx});
                const double minY = std::min({ay, by, cy});
                const double maxY = std::max({ay, by, cy});
                int x0 = std::max(0, int(std::floor(minX)));
                int x1 = std::min(W - 1, int(std::ceil(maxX)));
                int y0 = std::max(r0, std::max(0, int(std::floor(minY))));
                int y1 = std::min(r1, std::min(H - 1, int(std::ceil(maxY))));
                if (x0 > x1 || y0 > y1) continue;
                const double denom = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
                if (std::fabs(denom) < 1e-12) continue;
                const double inv = 1.0 / denom;
                const double sgn = denom > 0.0 ? 1.0 : -1.0;
                const float au = vu[i0], av = vv[i0];
                const float bu = vu[i1], bv = vv[i1];
                const float cu = vu[i2], cv = vv[i2];
                for (int py = y0; py <= y1; ++py) {
                    for (int px = x0; px <= x1; ++px) {
                        const double wx = px + 0.5;
                        const double wy = py + 0.5;
                        const double r1_ = (by - cy) * (wx - cx) + (cx - bx) * (wy - cy);
                        const double r2_ = (cy - ay) * (wx - cx) + (ax - cx) * (wy - cy);
                        const double r3_ = denom - r1_ - r2_;
                        if (r1_ * sgn < edgeBias || r2_ * sgn < edgeBias ||
                            r3_ * sgn < edgeBias)
                            continue;
                        const float u = float((r1_ * au + r2_ * bu + r3_ * cu) * inv);
                        const float v = float((r1_ * av + r2_ * bv + r3_ * cv) * inv);
                        BilerpTexels bt;
                        bilerp_setup(samp, u, v, &bt);
                        float alpha = bilerp_c(bt, 3) / 255.0f;
                        if (alpha <= 0.001f) continue;
                        alpha *= mod[3] * uniformA * opacity;
                        if (maskTarget) {
                            if (alpha <= 0.001f) continue;
                            if (mask)
                                alpha *= float(mask[size_t(py) * size_t(W) + size_t(px)]) /
                                         255.0f;
                            if (alpha <= 0.001f) continue;
                            uint8_t* dst = target + size_t(py) * size_t(W) + size_t(px);
                            const float opa = alpha;
                            const float da = float(*dst) / 255.0f;
                            const float outa = opa + da * (1.0f - opa);
                            if (outa <= 0.0001f) continue;
                            *dst = uint8_t(std::clamp(outa * 255.0f, 0.0f, 255.0f));
                            continue;
                        }
                        if (mask)
                            alpha *= float(mask[size_t(py) * size_t(W) + size_t(px)]) / 255.0f;
                        if (alpha <= 0.001f) continue;
                        const float r = (uniformActive_ ? uniformR : bilerp_c(bt, 0)) * mod[0];
                        const float g = (uniformActive_ ? uniformG : bilerp_c(bt, 1)) * mod[1];
                        const float bcol = (uniformActive_ ? uniformB : bilerp_c(bt, 2)) * mod[2];
                        uint8_t* dst = target + (size_t(py) * size_t(W) + size_t(px)) * 4;
                        const float opa = alpha;
                        const float da = float(dst[3]) / 255.0f;
                        const float outa = opa + da * (1.0f - opa);
                        if (outa <= 0.0001f) continue;
                        dst[0] = uint8_t(std::clamp(
                            (r * opa + float(dst[0]) * da * (1.0f - opa)) / outa, 0.0f, 255.0f));
                        dst[1] = uint8_t(std::clamp(
                            (g * opa + float(dst[1]) * da * (1.0f - opa)) / outa, 0.0f, 255.0f));
                        dst[2] = uint8_t(std::clamp(
                            (bcol * opa + float(dst[2]) * da * (1.0f - opa)) / outa, 0.0f, 255.0f));
                        dst[3] = uint8_t(std::clamp(outa * 255.0f, 0.0f, 255.0f));
                    }
                }
            }
        };
        rasterRows(yRangeMin, yRangeMax);
    }

private:
    int maskSlotOf(const void* p) const {
        for (int i = 0; i < kMaskSlots; ++i)
            if (p == &maskTokens_[i]) return i;
        return -1;
    }
    uint8_t* resolveMask(int slot) {
        if (maskBuffers_[slot].empty())
            maskBuffers_[slot].assign(size_t(W) * size_t(H), 0);
        return maskBuffers_[slot].data();
    }

    int W, H;
    uint8_t* target_ = nullptr;
    int targetMaskSlot_ = -1;
    const uint8_t* mask_ = nullptr;
    int blendMode_ = 0;
    bool uniformActive_ = false;
    float uniformColor_[4] = {0, 0, 0, 0};
    std::map<const EmoteIcon*, SwIconHandle> icons;
    uint8_t maskTokens_[kMaskSlots] = {};
    std::vector<uint8_t> maskBuffers_[kMaskSlots];
    std::string error_;
};

} // namespace

// ---------------------------------------------------------------------------
// mesh subdivision policy
// ---------------------------------------------------------------------------
int emote_node_mesh_division(int authored) {
    return clamp_mesh_div(authored < kEmoteMeshDivMin ? kEmoteMeshDivFallback : authored);
}
int emote_adaptive_mesh_division(double iconW, double iconH) {
    return adaptive_mesh_div(iconW, iconH);
}
int emote_effective_mesh_division(int authored, double iconW, double iconH) {
    if (authored < kEmoteMeshDivMin) return adaptive_mesh_div(iconW, iconH);
    return emote_node_mesh_division(authored);
}
bool emote_mesh_debug() { return meshdiv_env().debug; }

void bezier_patch_ext(const float bp[32], double u, double v, double* bx, double* by) {
    constexpr double kEps = 1e-3;
    const double cu = std::clamp(u, 0.0, 1.0);
    const double cv = std::clamp(v, 0.0, 1.0);
    double px = 0, py = 0;
    bezier_patch(bp, cu, cv, &px, &py);
    const double du = u - cu;
    if (du != 0.0) {
        const double at = cu < 1.0 ? cu : cu - kEps;
        double ax = 0, ay = 0, bx1 = 0, by1 = 0;
        bezier_patch(bp, at, cv, &ax, &ay);
        bezier_patch(bp, std::min(at + kEps, 1.0), cv, &bx1, &by1);
        px += du * (bx1 - ax) / kEps;
        py += du * (by1 - ay) / kEps;
    }
    const double dv = v - cv;
    if (dv != 0.0) {
        const double at = cv < 1.0 ? cv : cv - kEps;
        double ax = 0, ay = 0, bx1 = 0, by1 = 0;
        bezier_patch(bp, cu, at, &ax, &ay);
        bezier_patch(bp, cu, std::min(at + kEps, 1.0), &bx1, &by1);
        px += dv * (bx1 - ax) / kEps;
        py += dv * (by1 - ay) / kEps;
    }
    *bx = px;
    *by = py;
}

// ---------------------------------------------------------------------------
// artemis-facing pose API (backed by EmoteEngine evaluation)
// ---------------------------------------------------------------------------
namespace {
bool collect_engine_parts(const EmoteFile& file, int midx,
                          const std::map<std::string, double>& resolved, int canvasW,
                          int canvasH, double k, double dx, double dy,
                          std::vector<EmoteDrawPart>* parts, std::string* err) {
    return evaluate_pose(
        file, midx, resolved, canvasW, canvasH, k, dx, dy,
        [&](EmoteEngine& engine, EmotePoseFrame&) {
            std::vector<EmoteNodeRef*> leaves;
            collect_leaf_refs(engine._mainMotionRef.get(), &leaves);
            std::stable_sort(leaves.begin(), leaves.end(),
                             [](EmoteNodeRef* a, EmoteNodeRef* b) {
                                 return a->getCurrentRenderZ() < b->getCurrentRenderZ();
                             });
            parts->clear();
            append_leaf_parts(file, leaves, canvasW, canvasH, parts);
        },
        err);
}
} // namespace

bool static_content_bounds(const EmoteFile& file, const std::map<std::string, double>& vars,
                           double* minX, double* minY, double* maxX, double* maxY) {
    const int midx = file.find_motion(file.baseChara, file.baseMotion);
    if (midx < 0) return false;
    const auto resolved = resolve_pose_vars(file, vars);
    std::vector<EmoteDrawPart> parts;
    if (!collect_engine_parts(file, midx, resolved, 1, 1, 1.0, 0.0, 0.0, &parts, nullptr))
        return false;
    if (parts.empty()) return false;
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    for (const auto& p : parts)
        for (const auto& v : p.verts) {
            x0 = std::min(x0, v.x);
            y0 = std::min(y0, v.y);
            x1 = std::max(x1, v.x);
            y1 = std::max(y1, v.y);
        }
    if (minX) *minX = x0;
    if (minY) *minY = y0;
    if (maxX) *maxX = x1;
    if (maxY) *maxY = y1;
    return true;
}

bool emote_collect_anchors(const EmoteFile& file,
                           const std::map<std::string, double>& vars,
                           const std::set<std::string>& labels,
                           std::map<std::string, std::pair<double, double>>* out,
                           std::string* err) {
    if (!out) return false;
    out->clear();
    if (labels.empty()) return true;
    const int midx = file.find_motion(file.baseChara, file.baseMotion);
    if (midx < 0) {
        if (err) *err = "emote: base motion not found";
        return false;
    }
    const auto resolved = resolve_pose_vars(file, vars);
    std::map<std::string, std::pair<double, double>> anchors;
    const bool ok = evaluate_pose(
        file, midx, resolved, 1, 1, 1.0, 0.0, 0.0,
        [&](EmoteEngine& engine, EmotePoseFrame&) {
            std::function<void(EmoteMotionRef*)> walk = [&](EmoteMotionRef* mr) {
                if (!mr) return;
                for (auto& r : mr->_nodeCache) {
                    if (r.currentNode && !r.currentNode->removed && !r.renderMethod.empty() &&
                        labels.count(r.currentNode->label) != 0 &&
                        anchors.count(r.currentNode->label) == 0) {
                        double x = 0, y = 0;
                        for (size_t i = 1; i < r.renderMethod.size(); ++i) {
                            const auto& rm = r.renderMethod[i];
                            if (rm.currSx != 0 || rm.currSy != 0) {
                                const double tx = x + rm.currSx * y;
                                y = rm.currSy * x + y;
                                x = tx;
                            }
                            x *= rm.currZx;
                            y *= rm.currZy;
                            if (rm.currAngle != 0) {
                                const double rr = rm.currAngle * kPi / 180.0;
                                const double cs = std::cos(rr), sn = std::sin(rr);
                                const double tx = x * cs - y * sn;
                                y = x * sn + y * cs;
                                x = tx;
                            }
                            x += rm.currCoordx;
                            y += rm.currCoordy;
                        }
                        anchors[r.currentNode->label] = {x, y};
                    }
                    if (r.currentMtnRef) walk(r.currentMtnRef);
                }
            };
            walk(engine._mainMotionRef.get());
        },
        err, true);
    if (!ok) return false;
    *out = std::move(anchors);
    return true;
}

bool emote_collect_parts(const EmoteFile& file, const std::map<std::string, double>& vars,
                         int canvasW, int canvasH, const StaticRenderOptions& opt,
                         std::vector<EmoteDrawPart>* parts, std::string* err) {
    if (!parts || canvasW <= 0 || canvasH <= 0) return false;
    parts->clear();
    const int midx = file.find_motion(file.baseChara, file.baseMotion);
    if (midx < 0) {
        if (err) *err = "emote: base motion not found";
        return false;
    }
    const auto resolved = resolve_pose_vars(file, vars);
    PoseOptions po;
    if (!compute_pose_options(file, midx, resolved, canvasW, canvasH, opt, &po, err))
        return false;
    return collect_engine_parts(file, midx, resolved, canvasW, canvasH, po.k, po.dx, po.dy,
                                parts, err);
}

bool render_static_frame(const EmoteFile& file, const std::map<std::string, double>& vars,
                         int canvasW, int canvasH, const StaticRenderOptions& opt,
                         std::vector<uint8_t>* rgba, std::string* err) {
    if (!rgba || canvasW <= 0 || canvasH <= 0) return false;
    rgba->assign(size_t(canvasW) * size_t(canvasH) * 4, 0);
    const int midx = file.find_motion(file.baseChara, file.baseMotion);
    if (midx < 0) {
        if (err) *err = "emote: base motion not found";
        return false;
    }
    const auto resolved = resolve_pose_vars(file, vars);
    PoseOptions po;
    if (!compute_pose_options(file, midx, resolved, canvasW, canvasH, opt, &po, err))
        return false;
    EmoteEngine engine;
    EmotePoseFrame frame;
    emote_init_pose_frame(frame, file, engine, canvasW, canvasH, po.k, po.dx, po.dy);
    engine._mainmotion = &file.motions[size_t(midx)];
    engine.adaptiveMeshFallback = true;
    engine.setPoseVariables(resolved);
    SwEmoteHost host(canvasW, canvasH);
    EmoteMaskPool pool;
    host.fillMaskPool(pool);
    const bool ok = emote_execute_pose_frame(frame, host, rgba->data(), pool);
    if (!host.error().empty()) {
        if (err) *err = host.error();
        return false;
    }
    return ok;
}

} // namespace nimbus::emote
