#pragma once
// Shared E-mote geometry core (engine/common/emote).
//
// Render-method chain evaluation, Bezier patch sampling, mesh generation and
// mesh hit testing used by the E-mote runtime. The krkr legacy runner
// builds one EmoteRenderMethod per node along the surface chain and turns them
// into vertices through these helpers.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "emote/emote_math.h"

namespace nimbus::emote {

struct EmoteVertex
{
    float x, y; // DrawMesh NDC: (-1, -1) is the target's top-left.
    float u, v;
};

// One level of the render-method chain (a node's render state as seen by its
// surfaces and children).
struct EmoteRenderMethod
{
    int type = 0; // 0:不绘制 1:icon参与网格变形和矩阵变换 2:icon只参与矩阵变换 3:layout/motion变形(无法使用网格和透明度)
    // Window/common spec warp sampling: 0 = krkr reference raw bezier,
    // 1 = per-vertex patch (leaf icon clamped, subtree extrapolated from the
    // region border), 2 = rigid subtree offset sampled at the region centre.
    uint8_t warpMode = 0;
    float controlPts[32] = {0.0};
    float opa = 1.0;

    // Opaque host-side stencil scope tag (the krkr runtime stores its
    // emoteStencilScope here); nullptr = no mask clipping. The geometry code
    // never dereferences it — it only inherits it down the chain.
    const void* stencil = nullptr;

    // 基础参数
    float originX = 0;
    float originY = 0;
    float width = 0;
    float height = 0;
    // 计算参数  lastMat = attachMat * calcMat
    Matrix4 attachMat;
    float currCoordx = 0, currCoordy = 0, currCoordz = 0;
    float currAngle = 0, currZx = 1.0, currZy = 1.0;
    float currSx = 0, currSy = 0;
    float currOx = 0, currOy = 0;
    uint32_t currInheritMask = 0x20007FC;
    int32_t transformOrder[4] = {0, 1, 2, 3};
    // 辅助信息
    std::string label;
};

// Evaluate a single bicubic Bezier patch at (u, v).
// controlPts[32] = 16 control points × 2 floats (x, y) stored row-major.
inline void emote_eval_bezier_surface(const float controlPts[32], float u, float v,
                                      float& outX, float& outY)
{
    const auto b0 = [](float t) { return (1.0f - t) * (1.0f - t) * (1.0f - t); };
    const auto b1 = [](float t) { return 3.0f * t * (1.0f - t) * (1.0f - t); };
    const auto b2 = [](float t) { return 3.0f * t * t * (1.0f - t); };
    const auto b3 = [](float t) { return t * t * t; };
    const float bu[4] = {b0(u), b1(u), b2(u), b3(u)};
    const float bv[4] = {b0(v), b1(v), b2(v), b3(v)};
    float rx = 0.0f, ry = 0.0f;
    for (int row = 0; row < 4; row++)
    {
        for (int col = 0; col < 4; col++)
        {
            const int idx = (row * 4 + col) * 2;
            const float basis = bu[row] * bv[col];
            rx += controlPts[idx] * basis;
            ry += controlPts[idx + 1] * basis;
        }
    }
    outX = rx;
    outY = ry;
}

inline void emote_eval_bezier_surface_d(const float controlPts[32], double u, double v,
                                        double& outX, double& outY)
{
    const auto b0 = [](double t) { return (1.0 - t) * (1.0 - t) * (1.0 - t); };
    const auto b1 = [](double t) { return 3.0 * t * (1.0 - t) * (1.0 - t); };
    const auto b2 = [](double t) { return 3.0 * t * t * (1.0 - t); };
    const auto b3 = [](double t) { return t * t * t; };
    const double bu[4] = {b0(u), b1(u), b2(u), b3(u)};
    const double bv[4] = {b0(v), b1(v), b2(v), b3(v)};
    double rx = 0.0, ry = 0.0;
    for (int row = 0; row < 4; row++)
    {
        for (int col = 0; col < 4; col++)
        {
            const int idx = (row * 4 + col) * 2;
            const double basis = bu[row] * bv[col];
            rx += controlPts[idx] * basis;
            ry += controlPts[idx + 1] * basis;
        }
    }
    outX = rx;
    outY = ry;
}

// Window-spec subtree warp: samples outside the authored region continue
// linearly from the border instead of following the cubic polynomial.
inline void emote_eval_bezier_surface_ext(const float controlPts[32], double u, double v,
                                          double& outX, double& outY)
{
    constexpr double kEps = 1e-3;
    const double cu = std::clamp(u, 0.0, 1.0);
    const double cv = std::clamp(v, 0.0, 1.0);
    double px = 0.0, py = 0.0;
    emote_eval_bezier_surface_d(controlPts, cu, cv, px, py);
    const double du = u - cu;
    if (du != 0.0)
    {
        const double at = cu < 1.0 ? cu : cu - kEps;
        double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
        emote_eval_bezier_surface_d(controlPts, at, cv, ax, ay);
        emote_eval_bezier_surface_d(controlPts, std::min(at + kEps, 1.0), cv, bx, by);
        px += du * (bx - ax) / kEps;
        py += du * (by - ay) / kEps;
    }
    const double dv = v - cv;
    if (dv != 0.0)
    {
        const double at = cv < 1.0 ? cv : cv - kEps;
        double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
        emote_eval_bezier_surface_d(controlPts, cu, at, ax, ay);
        emote_eval_bezier_surface_d(controlPts, cu, std::min(at + kEps, 1.0), bx, by);
        px += dv * (bx - ax) / kEps;
        py += dv * (by - ay) / kEps;
    }
    outX = px;
    outY = py;
}

// inheritMask filters the linear transform, never the node's placement.
inline Matrix4 emote_build_motion_linear(const EmoteRenderMethod& method, uint32_t inheritMask)
{
    const float angle = (inheritMask & 0x10) ? method.currAngle : 0.0f;
    const float zoomX = (inheritMask & 0x20) ? method.currZx : 1.0f;
    const float zoomY = (inheritMask & 0x40) ? method.currZy : 1.0f;
    const float slantX = (inheritMask & 0x80) ? method.currSx : 0.0f;
    const float slantY = (inheritMask & 0x100) ? method.currSy : 0.0f;

    Matrix4 linear;
    for (const auto operation : method.transformOrder)
    {
        if (operation == 1 && angle != 0.0f)
            linear = emote_rotate_z(angle) * linear;
        if (operation == 2 && (zoomX != 1.0f || zoomY != 1.0f))
            linear = emote_scale(linear, zoomX, zoomY, 1.0f);
        if (operation == 3 && (slantX != 0.0f || slantY != 0.0f))
        {
            Matrix4 shear;
            shear[1][0] = slantX;
            shear[0][1] = slantY;
            linear = shear * linear;
        }
    }
    return linear;
}

// A point consists of its local geometry and the placements of its ancestors.
// Each placement starts inheriting at its parent, one level later than geometry.
// Keeping these contributions separate lets the reverse surface walk preserve
// spacing even when the leaf opts out of its parents' rotation/scale/shear.
struct EmoteSurfaceContribution
{
    Vector4 offset;
    uint32_t inheritMask;
};

inline constexpr uint32_t kEmoteLinearInheritMask = 0x1F0;

// Walk every chain from the innermost surface to the player root. Bezier patches
// consume parent-local pixel coordinates, normalized to UV with the axis swap.
class EmoteSurfaceEvaluator
{
    struct SurfaceTransform
    {
        Vector4 position;
        std::array<int, 32> linear;
        SurfaceTransform() { linear.fill(-1); }
    };
    const std::vector<EmoteRenderMethod>& renderMethod;
    std::vector<EmoteSurfaceContribution> points;
    std::vector<SurfaceTransform> transforms;
    std::vector<Matrix4> models;
    bool uniformMasks = true;

    // Prepared per-mesh chain for the uniform-inherit case: consecutive
    // affine levels are folded into one 2D affine, with warps kept as
    // separate stages (mirrors the legacy artemis EntryMap approach).
    struct Affine2D
    {
        float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    };
    struct Stage
    {
        bool warp = false;
        int index = -1;
        Affine2D affine;
    };
    std::vector<Stage> stages;
    bool leafIdentityPatch = false;

    static Affine2D composeAffine(const Affine2D& outer, const Affine2D& inner)
    {
        Affine2D r;
        r.a = outer.a * inner.a + outer.c * inner.b;
        r.b = outer.b * inner.a + outer.d * inner.b;
        r.c = outer.a * inner.c + outer.c * inner.d;
        r.d = outer.b * inner.c + outer.d * inner.d;
        r.e = outer.a * inner.e + outer.c * inner.f + outer.e;
        r.f = outer.b * inner.e + outer.d * inner.f + outer.f;
        return r;
    }
    static bool isIdentityAffine(const Affine2D& m)
    {
        return m.a == 1.0f && m.b == 0.0f && m.c == 0.0f && m.d == 1.0f &&
               m.e == 0.0f && m.f == 0.0f;
    }
    static bool isIdentityPatch(const float cp[32])
    {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
            {
                const int i = (r * 4 + c) * 2;
                if (std::fabs(cp[i] - float(c) / 3.0f) > 1e-6f ||
                    std::fabs(cp[i + 1] - float(r) / 3.0f) > 1e-6f)
                    return false;
            }
        return true;
    }
    Affine2D surfaceAffine(int index)
    {
        const Matrix4& m = getModel(index, kEmoteLinearInheritMask);
        Affine2D r;
        r.a = m.m[0];
        r.b = m.m[1];
        r.c = m.m[4];
        r.d = m.m[5];
        r.e = transforms[index].position.x;
        r.f = transforms[index].position.y;
        return r;
    }
    bool warpIsIdentity(int index) const
    {
        const auto& s = renderMethod[index];
        if (s.type != 1 || !isIdentityPatch(s.controlPts)) return false;
        if (s.warpMode != 0) return true;
        if (s.currOx != 0.0f || s.currOy != 0.0f) return false;
        return s.width != 0.0f && s.height != 0.0f;
    }
    void buildStages()
    {
        stages.clear();
        const int leaf = (int)renderMethod.size() - 1;
        if (leaf < 0) return;
        const auto& leafSurface = renderMethod[leaf];
        leafIdentityPatch = leafSurface.type == 1 && isIdentityPatch(leafSurface.controlPts);
        Affine2D acc = surfaceAffine(leaf);
        auto pushAffine = [&](const Affine2D& m)
        {
            if (!isIdentityAffine(m)) stages.push_back({false, -1, m});
        };
        for (int i = leaf - 1; i >= 0; --i)
        {
            const auto& s = renderMethod[i];
            if (s.type == 1 && !warpIsIdentity(i))
            {
                pushAffine(acc);
                Stage warpStage;
                warpStage.warp = true;
                warpStage.index = i;
                stages.push_back(warpStage);
                acc = surfaceAffine(i);
            }
            else
            {
                acc = composeAffine(surfaceAffine(i), acc);
            }
        }
        pushAffine(acc);
    }

    const Matrix4& getModel(int index, uint32_t mask)
    {
        // Contributions contain only the five linear inheritance flags (4..8).
        int& cached = transforms[index].linear[mask >> 4];
        if (cached < 0)
        {
            cached = (int)models.size();
            const auto& surface = renderMethod[index];
            models.push_back(surface.attachMat * emote_build_motion_linear(surface, mask));
        }
        return models[cached];
    }

public:
    // The chain is immutable while building one mesh. Cache its matrices and
    // placements, and reuse contribution storage across all of its vertices.
    explicit EmoteSurfaceEvaluator(const std::vector<EmoteRenderMethod>& methods)
      : renderMethod(methods),
        transforms(methods.size())
    {
        points.reserve(methods.size() + 1);
        models.reserve(methods.size() * 2);
        for (size_t i = 0; i < methods.size(); ++i)
        {
            const auto& surface = methods[i];
            transforms[i].position =
                surface.attachMat * Vector4(surface.currCoordx, surface.currCoordy, 0.0f, 1.0f);
            transforms[i].position.w = 0.0f;
            if ((surface.currInheritMask & kEmoteLinearInheritMask) != kEmoteLinearInheritMask)
                uniformMasks = false;
        }
        if (uniformMasks && !methods.empty()) buildStages();
    }

    void evaluate(float u, float v, float& outClipX, float& outClipY)
    {
        const int surfaceCount = (int)renderMethod.size();
        if (uniformMasks && surfaceCount > 0)
        {
            evaluateUniform(u, v, outClipX, outClipY);
            return;
        }
        points.clear();
        uint32_t geometryMask = kEmoteLinearInheritMask;
        Vector4 trans;

        for (int i = surfaceCount - 1; i >= 0; --i)
        {
            const EmoteRenderMethod& surface = renderMethod[i];
            const bool innermost = i == surfaceCount - 1;
            if (innermost || surface.type == 1)
            {
                if (!innermost && surface.type == 1 && surface.warpMode == 2)
                {
                    // Rigid carrier: read the patch at the region centre and
                    // translate the whole subtree by that constant offset.
                    double bx = 0.5, by = 0.5;
                    emote_eval_bezier_surface_d(surface.controlPts, 0.5, 0.5, bx, by);
                    const float ddx = static_cast<float>((bx - 0.5) * surface.width);
                    const float ddy = static_cast<float>((by - 0.5) * surface.height);
                    points.push_back({Vector4(ddx, ddy, 0.0f, 0.0f), geometryMask});
                }
                else
                {
                    float bx = u, by = v;
                    if (surface.type != 3)
                    {
                        const float lastU =
                            innermost ? u : (trans.y + surface.originY) / surface.height;
                        const float lastV =
                            innermost ? v : (trans.x + surface.originX) / surface.width;
                        if (surface.type == 1)
                        {
                            if (surface.warpMode != 0)
                            {
                                double ox = 0.0, oy = 0.0;
                                if (innermost)
                                {
                                    const double cu = std::clamp(static_cast<double>(lastU), 0.0, 1.0);
                                    const double cv = std::clamp(static_cast<double>(lastV), 0.0, 1.0);
                                    emote_eval_bezier_surface_d(surface.controlPts, cu, cv, ox, oy);
                                }
                                else
                                {
                                    emote_eval_bezier_surface_ext(surface.controlPts, lastU, lastV, ox, oy);
                                }
                                bx = static_cast<float>(ox);
                                by = static_cast<float>(oy);
                            }
                            else
                            {
                                emote_eval_bezier_surface(surface.controlPts, lastU, lastV, bx, by);
                            }
                        }
                        else
                        {
                            bx = lastV;
                            by = lastU;
                        }
                        // Window-spec warp regions ignore the frame's ox/oy;
                        // only the leaf icon's own patch applies the icon offset.
                        const bool ignoreIconOffset = surface.warpMode != 0 && !innermost;
                        bx = bx * surface.width - surface.originX -
                             (ignoreIconOffset ? 0.0f : surface.currOx);
                        by = by * surface.height - surface.originY -
                             (ignoreIconOffset ? 0.0f : surface.currOy);
                    }
                    // A deformation adds a displacement to the existing local point;
                    // it must not turn the ancestor placements into leaf geometry.
                    points.push_back({Vector4(bx, by, 0.0f, 0.0f) - trans, geometryMask});
                }
            }
            // Affine ancestors transform their child coordinates directly. Their
            // sprite origin/offset belongs to their own geometry, not their children.
            trans = Vector4();
            uint32_t previousMask = 0;
            Matrix4 model;
            for (auto& point : points)
            {
                const uint32_t mask =
                    i == 0 || innermost ? kEmoteLinearInheritMask : point.inheritMask;
                if (&point == &points.front() || mask != previousMask)
                {
                    model = getModel(i, mask);
                    previousMask = mask;
                }
                point.offset = model * point.offset;
                point.inheritMask &= surface.currInheritMask;
                trans += point.offset;
            }

            const Vector4& position = transforms[i].position;
            // Coalesce fully inherited placements; the usual affine chain keeps
            // only the geometry and one placement contribution.
            if (!points.empty() && points.back().inheritMask == kEmoteLinearInheritMask)
                points.back().offset += position;
            else
                points.push_back({position, kEmoteLinearInheritMask});
            trans += position;
            geometryMask &= surface.currInheritMask;
        }

        outClipX = trans.x;
        outClipY = -trans.y;
    }

    // Fast path when no surface filters inherited linear components: the
    // prebuilt stage list folds consecutive affine levels into one 2D affine
    // and keeps only real warps, so each vertex walks just a few 2D ops.
    void evaluateUniform(float u, float v, float& outClipX, float& outClipY)
    {
        const int leafIndex = (int)renderMethod.size() - 1;
        const EmoteRenderMethod& leaf = renderMethod[leafIndex];
        float px, py;
        if (leaf.type == 3)
        {
            px = u;
            py = v;
        }
        else
        {
            float bx, by;
            if (leaf.type == 1 && !leafIdentityPatch)
            {
                if (leaf.warpMode != 0)
                {
                    const double cu = std::clamp(static_cast<double>(u), 0.0, 1.0);
                    const double cv = std::clamp(static_cast<double>(v), 0.0, 1.0);
                    double ox = 0.0, oy = 0.0;
                    emote_eval_bezier_surface_d(leaf.controlPts, cu, cv, ox, oy);
                    bx = static_cast<float>(ox);
                    by = static_cast<float>(oy);
                }
                else
                {
                    emote_eval_bezier_surface(leaf.controlPts, u, v, bx, by);
                }
            }
            else
            {
                bx = v;
                by = u;
            }
            px = bx * leaf.width - leaf.originX - leaf.currOx;
            py = by * leaf.height - leaf.originY - leaf.currOy;
        }
        for (const Stage& stage : stages)
        {
            if (!stage.warp)
            {
                const Affine2D& m = stage.affine;
                const float nx = m.a * px + m.c * py + m.e;
                const float ny = m.b * px + m.d * py + m.f;
                px = nx;
                py = ny;
                continue;
            }
            const EmoteRenderMethod& surface = renderMethod[stage.index];
            if (surface.warpMode == 2)
            {
                double wx = 0.5, wy = 0.5;
                emote_eval_bezier_surface_d(surface.controlPts, 0.5, 0.5, wx, wy);
                px += static_cast<float>((wx - 0.5) * surface.width);
                py += static_cast<float>((wy - 0.5) * surface.height);
                continue;
            }
            const float lastU = (py + surface.originY) / surface.height;
            const float lastV = (px + surface.originX) / surface.width;
            float tx = lastU, ty = lastV;
            if (surface.warpMode != 0)
            {
                double ox = 0.0, oy = 0.0;
                emote_eval_bezier_surface_ext(surface.controlPts, lastU, lastV, ox, oy);
                tx = static_cast<float>(ox);
                ty = static_cast<float>(oy);
            }
            else
            {
                emote_eval_bezier_surface(surface.controlPts, lastU, lastV, tx, ty);
            }
            const bool ignoreIconOffset = surface.warpMode != 0;
            px = tx * surface.width - surface.originX -
                 (ignoreIconOffset ? 0.0f : surface.currOx);
            py = ty * surface.height - surface.originY -
                 (ignoreIconOffset ? 0.0f : surface.currOy);
        }
        outClipX = px;
        outClipY = -py;
    }
};

inline void emote_evaluate_surface_chain(const std::vector<EmoteRenderMethod>& renderMethod,
                                         float u, float v, float& outClipX, float& outClipY)
{
    EmoteSurfaceEvaluator evaluator(renderMethod);
    evaluator.evaluate(u, v, outClipX, outClipY);
}

// Build subdivided mesh for a given icon node.
inline void emote_build_subdiv_mesh(const std::vector<EmoteRenderMethod>& renderMethod,
                                    int divX, int divY,
                                    std::vector<EmoteVertex>& outVerts,
                                    std::vector<uint16_t>& outIndices)
{
    outVerts.clear();
    outIndices.clear();

    // Generate vertices
    outVerts.reserve((divX + 1) * (divY + 1));
    EmoteSurfaceEvaluator evaluator(renderMethod);
    for (int gy = 0; gy <= divY; gy++) {
        float v = (float)gy / (float)divY;
        for (int gx = 0; gx <= divX; gx++) {
            float u = (float)gx / (float)divX;
            float clipX, clipY;
            evaluator.evaluate(u, v, clipX, clipY);
            // tessCoord in old shader was (gl_TessCoord.y, gl_TessCoord.x) = (v, u)
            outVerts.push_back({ clipX, clipY, v, u });
        }
    }

    // Generate triangle indices (2 triangles per quad)
    outIndices.reserve(divX * divY * 6);
    for (int gy = 0; gy < divY; gy++) {
        for (int gx = 0; gx < divX; gx++) {
            uint16_t i0 = (uint16_t)(gy * (divX + 1) + gx);
            uint16_t i1 = (uint16_t)(gy * (divX + 1) + gx + 1);
            uint16_t i2 = (uint16_t)((gy + 1) * (divX + 1) + gx);
            uint16_t i3 = (uint16_t)((gy + 1) * (divX + 1) + gx + 1);
            // Triangle 1: p0-p1-p2
            outIndices.push_back(i0);
            outIndices.push_back(i1);
            outIndices.push_back(i2);
            // Triangle 2: p1-p3-p2
            outIndices.push_back(i1);
            outIndices.push_back(i3);
            outIndices.push_back(i2);
        }
    }
}

// Build simple rectangle mesh (two triangles).
inline void emote_build_rect_mesh(const std::vector<EmoteRenderMethod>& renderMethod,
                                  std::vector<EmoteVertex>& outVerts,
                                  std::vector<uint16_t>& outIndices)
{
    outVerts.clear();
    outIndices.clear();
    float cornerUV[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};

    outVerts.reserve(4);
    EmoteSurfaceEvaluator evaluator(renderMethod);
    for (int i = 0; i < 4; i++)
    {
        float clipX, clipY;
        evaluator.evaluate(cornerUV[i][0], cornerUV[i][1], clipX, clipY);
        outVerts.push_back({clipX, clipY, cornerUV[i][1], cornerUV[i][0]});
    }

    outIndices.reserve(6);
    outIndices.push_back(0);
    outIndices.push_back(1);
    outIndices.push_back(2);
    outIndices.push_back(1);
    outIndices.push_back(3);
    outIndices.push_back(2);
}

// Shapes use the same UV -> Bezier -> node/parent -> projection path as icons.
inline void emote_build_shape_mesh(const std::vector<EmoteRenderMethod>& methods, int shapeType,
                                   std::vector<EmoteVertex>& vertices,
                                   std::vector<uint16_t>& indices)
{
    if (shapeType != 0 && shapeType != 1)
    {
        const bool deformed = std::any_of(methods.begin(), methods.end(),
            [](const EmoteRenderMethod& m) { return m.type == 1; });
        if (deformed)
            emote_build_subdiv_mesh(methods, 8, 8, vertices, indices);
        else
            emote_build_rect_mesh(methods, vertices, indices);
        return;
    }
    // A circle (or a one-unit point marker) becomes an ellipse under affine transforms.
    // 64 segments keep the radial approximation error below 0.13%.
    constexpr int segments = 64;
    vertices.clear();
    indices.clear();
    float x, y;
    emote_evaluate_surface_chain(methods, 0.5f, 0.5f, x, y);
    vertices.push_back({x, y, 0.5f, 0.5f});
    for (int i = 0; i < segments; ++i)
    {
        const float angle = i * 6.28318530718f / segments;
        const float u = 0.5f + 0.5f * std::sin(angle);
        const float v = 0.5f + 0.5f * std::cos(angle);
        emote_evaluate_surface_chain(methods, u, v, x, y);
        vertices.push_back({x, y, v, u});
        indices.insert(indices.end(), {0, uint16_t(i + 1), uint16_t((i + 1) % segments + 1)});
    }
}

// Query the actual triangles, including rotation, reflection and mesh deformation.
// Degenerate/non-finite triangles cannot be hit; edges are included.
inline bool emote_contains_mesh(const std::vector<EmoteVertex>& vertices,
                                const std::vector<uint16_t>& indices, float x, float y)
{
    if (!std::isfinite(x) || !std::isfinite(y))
        return false;
    const auto edge = [](const EmoteVertex& a, const EmoteVertex& b, double px, double py)
    { return (double(b.x) - a.x) * (py - a.y) - (double(b.y) - a.y) * (px - a.x); };
    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        if (indices[i] >= vertices.size() || indices[i + 1] >= vertices.size() ||
            indices[i + 2] >= vertices.size())
            continue;
        const auto& a = vertices[indices[i]];
        const auto& b = vertices[indices[i + 1]];
        const auto& c = vertices[indices[i + 2]];
        const double area = edge(a, b, c.x, c.y);
        if (!std::isfinite(area) || area == 0 ||
            x < std::min({a.x, b.x, c.x}) || x > std::max({a.x, b.x, c.x}) ||
            y < std::min({a.y, b.y, c.y}) || y > std::max({a.y, b.y, c.y}))
            continue;
        const double ab = edge(a, b, x, y), bc = edge(b, c, x, y), ca = edge(c, a, x, y);
        if ((ab >= 0 && bc >= 0 && ca >= 0) || (ab <= 0 && bc <= 0 && ca <= 0))
            return true;
    }
    return false;
}

} // namespace nimbus::emote
