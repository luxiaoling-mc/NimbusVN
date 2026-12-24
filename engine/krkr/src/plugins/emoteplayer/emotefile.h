#pragma once

// krkr E-mote file handle: shared core model + krkr loader/texture glue.
//
// The parsed data model, PSB reader, runtime (control + pose solving),
// physics and geometry live in the shared E-mote core (engine/common/emote,
// namespace nimbus::emote). This wrapper only owns the TJS-side loading
// (stream/MDF/seed/decrypt callback), the TJS root() conversion and the krkr
// runtime GPU icon textures.

#include <map>
#include <string>
#include <vector>
#include <cstdint>

#include "tjsCommHead.h"

#include "emote/emote_file.h"
#include "emote/emote_geometry.h"
#include "emote/emote_math.h"
#include "emote/emote_physics.h"
#include "emote/emote_runtime.h"

namespace emoteplayer
{
// 共享核心的数学/物理类型导入插件命名空间，保持既有代码中的原名可用。
using nimbus::emote::Vector3;
using nimbus::emote::Vector4;
using nimbus::emote::Matrix4;
using nimbus::emote::emote_radians;
using nimbus::emote::emote_degrees;
using nimbus::emote::emote_translate;
using nimbus::emote::emote_scale;
using nimbus::emote::emote_ortho;
using nimbus::emote::emote_make_mat4;
using nimbus::emote::EmoteTween;
using nimbus::emote::emoteEase;
using nimbus::emote::emoteParameterTick;
using nimbus::emote::bustControl;
using nimbus::emote::uniControl;
using nimbus::emote::uniSegment;
using EmotePhysics = nimbus::emote::PhysicsSimulation;

// 共享几何核心（变换链 / Bezier / 网格 / 命中测试）导入插件命名空间。
using nimbus::emote::EmoteVertex;
using nimbus::emote::EmoteRenderMethod;
using emoteRender = nimbus::emote::EmoteRenderMethod;
using nimbus::emote::emote_eval_bezier_surface;
using nimbus::emote::emote_build_motion_linear;
using nimbus::emote::emote_evaluate_surface_chain;
using nimbus::emote::emote_build_subdiv_mesh;
using nimbus::emote::emote_build_rect_mesh;
using nimbus::emote::emote_build_shape_mesh;
using nimbus::emote::emote_contains_mesh;

// 共享运行时核心（节点引用 / progress 姿态求解 / 控制引擎 / 命中帧）。
using nimbus::emote::EmoteEngine;
using nimbus::emote::EmoteMotionRef;
using nimbus::emote::EmoteNodeRef;
using nimbus::emote::EmoteLimit;
using nimbus::emote::EmoteStencilScope;
using nimbus::emote::EmoteMaskPool;
using nimbus::emote::EmoteRect;
using nimbus::emote::EmoteHitFrame;
using nimbus::emote::EmoteRenderHost;
using nimbus::emote::EmoteControlState;
using nimbus::emote::EmoteTimelinePlaybackState;

// Shared model types used directly by the krkr runtime.
using nimbus::emote::EmoteFile;
using nimbus::emote::EmoteFrame;
using nimbus::emote::EmoteIcon;
using nimbus::emote::EmoteMotion;
using nimbus::emote::EmoteNode;
using nimbus::emote::EmoteObject;
using nimbus::emote::EmoteSource;
using nimbus::emote::EmoteTimeline;
using nimbus::emote::EmoteVar;
using nimbus::emote::TimeVar;
using nimbus::emote::TimeVarFrame;
using nimbus::emote::EmoteBustRule;
using nimbus::emote::EmoteChainRule;

class emotefile
{
public:
    emotefile();
    ~emotefile();

    void setSeed(tjs_int seed);
    void setFun(tTJSVariantClosure decryptClo);
    bool load(const ttstr& filePath);
    tTJSVariant root();

    const EmoteFile& model() const { return _model; }
    EmoteFile& model() { return _model; }

    bool isKrkr() const { return _model.isKrkr(); }
    bool isMotion() const { return _model.isMotionFile; }
    bool isMirror() const { return _model.isMirror; }
    uint8_t colorType() const { return _model.colorType(); }
    float getZMax() const { return _model.zMax; }
    float getSyncTime() const { return _model.syncTime; }

    /// Lazily decoded + uploaded GPU texture for `icon` (krkr render backend).
    void* ensureIconTexture(const EmoteSource& source, const EmoteIcon& icon);

private:
    struct IconCacheEntry
    {
        const EmoteSource* source = nullptr;
        void* texture = nullptr;
        bool attempted = false;
    };
    void clearIconCache();

    EmoteFile _model;
    bool _modelLoaded = false;
    tjs_int _seed = 0;
    tTJSVariantClosure _decryptClo = NULL;
    // Per-icon GPU textures keyed by the shared model's icon address.
    std::map<const EmoteIcon*, IconCacheEntry> _iconCache;
};

/// krkr file handle wrapping a shared model (nullptr when the model is not
/// owned by a krkr plugin handle).
emotefile* findEmoteFileHandle(const EmoteFile* model);
}; // namespace emoteplayer
