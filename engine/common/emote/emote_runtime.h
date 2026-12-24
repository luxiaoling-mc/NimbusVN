#pragma once
// Shared E-mote runtime core (engine/common/emote).
//
// Node references, pose solving (progress), render-method chains, timeline /
// variable / blink / physics control and hit frames. Platform adapters only
// bind script APIs and provide an EmoteRenderHost (icon textures + draw
// calls). Both krkr's emoteplayer plugin and artemis use this one
// runtime.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "emote/emote_file.h"
#include "emote/emote_geometry.h"
#include "emote/emote_math.h"
#include "emote/emote_physics.h"

namespace nimbus::emote {

class EmoteEngine;
class EmoteNodeRef;
class EmoteMotionRef;
struct EmoteNamedVariable;

struct EmoteLimit // 区域限制
{
    float originX = 0.0f;
    float originY = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float zMax = 0.0f;
    // 实际目标尺寸；用于脚本边界属性与画布坐标入口。0 回退到 width/height。
    float viewW = 0.0f;
    float viewH = 0.0f;
};

// type-12 stencil 节点定义的一层蒙版作用域：
// 本层 mask 形状取并集；嵌套时与 parent 作用域取交（外层裁剪 + 内层裁剪同时生效）。
struct EmoteStencilScope
{
    const EmoteStencilScope* parent = nullptr; // 外层作用域（可为空）
    std::vector<EmoteNodeRef*> maskLayers;     // 本层蒙版形状节点（progress 阶段解析）
};

// Renderer/host adapter interface. The runtime owns geometry and control;
// the host owns textures and translates draw calls into a render backend.
class EmoteRenderHost
{
public:
    virtual ~EmoteRenderHost() = default;
    /// Texture handle for `icon` (lazily decoded/uploaded by the host).
    virtual void* icon_texture(EmoteFile& file, const EmoteSource& source,
                               const EmoteIcon& icon) = 0;
    virtual void set_target(void* target) = 0;
    virtual void set_mask(void* mask) = 0;
    virtual void set_blend(int blendMode, float opacity, const float* uniformColor,
                           const float* colorModulation) = 0;
    virtual void draw_mesh(const float* vertices, int vertexCount, const uint16_t* indices,
                           int indexCount, void* texture, float opacity,
                           const float* colorModulation) = 0;
    /// Bind `target` and clear it to transparent (stencil mask pass).
    virtual void clear_target(void* target) = 0;
    virtual void log(const std::string&) {}
};

// 一次绘制调用内的蒙版目标缓存：每个作用域占一个槽位，命中即复用，
// 避免带蒙版的子树逐节点重建蒙版。槽位 0 通常是调用方传入的主蒙版目标，
// 其余为宿主按需创建的临时目标。
struct EmoteMaskPool
{
    struct Slot
    {
        void* target = nullptr;
        const EmoteStencilScope* key = nullptr; // 该目标当前缓存的蒙版作用域
    };
    std::vector<Slot> slots;
    int cursor = 0;
    // 本次绘制里已确认“没有任何可用形状”的作用域：避免子树逐节点重复构建
    std::vector<const EmoteStencilScope*> empty;
    // 可选：按需分配槽位目标（slot 从 slots.size() 开始）。只有实际遇到
    // type-12 蒙版作用域时才会调用，无蒙版的 emote 不分配任何离屏蒙版目标。
    std::function<void*(int slot)> acquireSlot;
    void ensureSlots(int minimum) {
        while (static_cast<int>(slots.size()) < minimum && acquireSlot) {
            void* target = acquireSlot(static_cast<int>(slots.size()));
            if (!target) break;
            slots.push_back({target, nullptr});
        }
    }
};

// Shape bounds are exposed to scripts; containment always uses the NDC mesh.
struct EmoteRect
{
    std::string label;
    float left = 0, top = 0, width = 0, height = 0;
    int shapeType = 2;
    std::vector<EmoteVertex> vertices;
    std::vector<uint16_t> indices;
    bool contains(float x, float y) const { return emote_contains_mesh(vertices, indices, x, y); }
};

/// One prepared pose evaluation handed to a render host. The runtime covers
/// model px -> canvas px through `root`/`limit`; hosts render the resulting
/// NDC meshes directly.
struct EmotePoseFrame
{
    const EmoteFile* file = nullptr;
    EmoteEngine* engine = nullptr;
    EmoteRenderMethod root;
    EmoteLimit limit;
};
/// Configure `engine` + `frame` for the file's base motion and view mapping
/// (x' = scale*x + dx, y' = scale*y + dy in canvas pixels).
void emote_init_pose_frame(EmotePoseFrame& frame, const EmoteFile& file, EmoteEngine& engine,
                           int canvasW, int canvasH, double scale, double dx, double dy);
/// Run the shared pose evaluation once and draw it through `host` into
/// `target` (host-owned). Host must be ready to resolve icon textures.
bool emote_execute_pose_frame(EmotePoseFrame& frame, EmoteRenderHost& host, void* target,
                              EmoteMaskPool& pool);

// 引用自绘制 - 每次绘制创建独立ref，持有node引用+独立状态，避免多次绘制状态重复
class EmoteNodeRef
{
public:
    EmoteNodeRef() = default;
    // Reset per-frame state in place so the motion's node cache and mesh
    // buffers are reused across progress() calls.
    void resetFrame();

    // method
    void checkDrawStatus(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim);
    void progress(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim);
    // 通过宿主的渲染抽象绘制（运行时无渲染后端区分）
    // 常规绘制按本节点渲染条目上的 stencil 作用域从 maskPool 解析蒙版；
    // asMask=true：作为蒙版形状绘制（忽略显示透明度，按纹理 alpha 取覆盖），
    // 沿用调用方已绑定的父级门控蒙版，不再改动 SetMask。
    bool draw(EmoteRenderHost* host, void* target, EmoteLimit lim,
              EmoteMaskPool* maskPool, bool asMask = false);
    float getCurrentRenderZ();

    // shared-model references
    const EmoteNode* currentNode = nullptr;
    const EmoteMotion* rootMotion = nullptr; // motion owning currentNode
    const EmoteMotion* currentMtn = nullptr; // sub-motion referenced by this node
    EmoteFile* currentMtnFile = nullptr;     // file owning currentMtn
    EmoteFile* ownerFile = nullptr;          // file owning rootMotion
    EmoteMotionRef* currentMtnRef = nullptr;
    EmoteEngine* refTop = nullptr;
    EmoteMotionRef* refMtn = nullptr;
    int nodeIndex = -1;

    // render method
    std::vector<EmoteRenderMethod> renderMethod;
    // 本节点为 type-12 stencil 节点时拥有的蒙版作用域（progress 重建）
    EmoteStencilScope stencilScope;

    // check
    const EmoteIcon* ic = nullptr;
    const EmoteSource* icSource = nullptr;
    void* icTexture = nullptr;
    float originX = 0;
    float originY = 0;
    float width = 0;
    float height = 0;
    bool isNeedDraw = false;
    bool isIcon = false;
    bool wasDrawn = false; // only meshes submitted to the visible target can be hit
    bool isLayout = false;
    // shape 判定层（触摸判定用）：path 以 "shape/" 开头，
    // 或 src 缺省（部分导出的 PSB 剥离了 shape 帧的 src 字段，
    // 解析后落到 layout）且 node type==1
    bool isShape = false;
    EmoteFrame* frame = nullptr;
    EmoteFrame* nextframe = nullptr;
    int frameIndex = -1;

    // runtime (独立状态量，避免多次绘制串扰)
    float currTick = 0;
    int8_t currbm = 0;
    float currCoordx = 0;
    float currCoordy = 0;
    float currCoordz = 0;
    float currOpa = 1.0;
    float currAngle = 0.0;
    float currSx = 0.0, currSy = 0.0;
    float currZx = 0.0, currZy = 0.0;
    float currOx = 0.0, currOy = 0.0;
    float currTimeOffset = 0.0;
    bool isNeedBp = false;
    float currbp[32] = {0.0};

    // CPU subdivision mesh data
    using MeshVertex = EmoteVertex;
    int _meshDivX = 8;
    int _meshDivY = 8;
    std::vector<MeshVertex> _meshVertices;
    std::vector<uint16_t> _meshIndices;
};

/// External variable value slot. Map nodes are kept alive across control
/// resets (only presence/value are cleared) so parameter bindings can hold
/// stable pointers.
struct EmoteNamedVariable
{
    double value = 0.0;
    bool present = false;
};

/// Target slot for one motion parameter driven by an external variable key.
/// The engine's forward key table pushes values into `value` on setVariable;
/// pose evaluation reads the slot directly without searching external keys.
struct EmoteParamBinding
{
    // Candidate external keys (longest ancestor-label path first), used only
    // when a push refreshes the resolved value.
    std::vector<const EmoteNamedVariable*> candidates;
    double value = 0.0;
    bool present = false;
    void refresh()
    {
        present = false;
        for (const EmoteNamedVariable* slot : candidates)
            if (slot != nullptr && slot->present)
            {
                value = slot->value;
                present = true;
                return;
            }
    }
};

// motion辅助类 - 管理按priority排序的nodeList并处理子motion展开
class EmoteMotionRef
{
public:
    EmoteMotionRef(const EmoteMotion* mt, EmoteFile* owner, EmoteEngine* ee,
                   EmoteNodeRef* en = nullptr)
      : currentMotion(mt),
        ownerFile(owner),
        refTop(ee),
        parent(en),
        label(en && en->currentNode ? en->currentNode->label : "") {};
    ~EmoteMotionRef();

    float getTickByIdx(int32_t parameterIdx);
    // Register the parameter's external keys in the engine forward table and
    // return its push-updated value slot (built once per motion instance).
    std::shared_ptr<EmoteParamBinding> buildParamBinding(const std::string& paramId);
    void progress(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim);
    void draw(EmoteRenderHost* host, void* target, EmoteLimit lim,
              EmoteMaskPool* maskPool);
    bool contains(float x, float y, const char* label = nullptr) const;
    // 根据节点序号查找对应的EmoteNodeRef
    EmoteNodeRef* getNodeRef(int nodeIndex);

    const EmoteMotion* currentMotion = nullptr;
    EmoteFile* ownerFile = nullptr;
    EmoteEngine* refTop = nullptr;
    // Identity of this motion instance inside the current player tree, used to
    // keep per-sub-motion clocks stable across progress() rebuilds.
    uint64_t instanceKey = 0;
    std::vector<EmoteRenderMethod> renderMethod;
    EmoteNodeRef* parent = nullptr;
    std::string label; // retain the instance label in the drawn snapshot

    // 核心: 按priority排序的ref列表，平行于currentMotion->ordered_nodes()
    std::vector<EmoteNodeRef> _nodeCache;
    // node index -> ref pointer (parallel to currentMotion->nodes)
    std::vector<EmoteNodeRef*> _nodeByIndex;
    // 子motion引用缓存(progress阶段创建，draw阶段使用)
    std::vector<EmoteMotionRef*> _subMotionRefs;
    // 按节点序号缓存的子motion实例，避免每帧重建
    std::vector<EmoteMotionRef*> _subMotionPool;

    // shape节点区域(用于 getLayerGetter/getLayerMotion 的shape返回和contains检测)
    std::vector<EmoteRect> shapeNodeAreas;

    // External-key push targets for this motion instance's parameters.
    std::vector<std::shared_ptr<EmoteParamBinding>> _paramBindings;
};

/// One playing timeline entry of the control state.
struct EmoteTimelinePlaybackState
{
    std::string label;
    int flags = 0;
    double startTick = 0;
    EmoteTween blend{1, 1};
    bool stopWhenBlended = false;
    std::map<std::string, float> initialVariables;
};

/// Plain-C++ snapshot of the engine control state. The krkr binding converts
/// this to/from its TJS array format for script serialize()/unserialize().
struct EmoteControlState
{
    double tick = 0;
    std::map<std::string, float> variables;
    std::map<std::string, EmoteTween> tweens;
    std::vector<EmoteTimelinePlaybackState> timelines;
};

// 核心模拟引擎
class EmoteEngine
{
public:
    // 主file/motion
    EmoteFile* _mainfile = nullptr;
    const EmoteMotion* _mainmotion = nullptr;
    // 附属file
    std::vector<EmoteFile*> _attach;
    // Render host (icon textures / logging), set by the adapter before
    // progress/draw.
    EmoteRenderHost* host = nullptr;

    ~EmoteEngine();

    // progress/draw接口(替代_mainMotionRef)
    void progress(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim);
    void draw(EmoteRenderHost* renderHost, void* target, EmoteLimit lim,
              EmoteMaskPool& maskPool);
    // 查找数值
    bool getTickByName(const std::string& name, double& retVal);
    /// Stable slot for an external variable key (clean label), created on
    /// demand. Used by compiled parameter bindings; resets clear presence
    /// without erasing nodes.
    EmoteNamedVariable* namedVariableSlot(const std::string& key);
    void resetNamedVariables();
    void setNamedVariable(const std::string& key, double value);
    /// Forward table: external key -> parameter slots that accept its value.
    void registerParamBinding(const std::vector<std::string>& keys,
                              const std::shared_ptr<EmoteParamBinding>& binding);
    void refreshParamBindings(const std::string& key);

    void clearEmoteFiles();
    void addEmoteFile(EmoteFile* itm);
    float getZMax();
    // 当前 emote 组的所有文件（主文件在前，附属文件按加载顺序在后）。
    // 时间线、变量、蒙版等资源可能分散在组内的不同 PSB 中，查找必须覆盖整组。
    std::vector<EmoteFile*> files() const;
    const EmoteTimeline* findTimelineByName(const std::string& name) const;

    // 控制系列
    struct MotionLocation
    {
        EmoteFile* file = nullptr;
        const EmoteMotion* motion = nullptr;
        int index = -1;
    };
    MotionLocation findmotionByName(const std::string& name);
    void updateEyeControl(float tick, bool isMain = false);
    struct PlayingTimeline
    {
        const EmoteTimeline* timeline = nullptr;
        double startTick = 0;
        int flags = 0;
        std::map<std::string, float> initialVariables;
        EmoteTween blend{1, 1};
        bool stopWhenBlended = false;
    };
    std::vector<PlayingTimeline> currTimeline;
    double controlTick = 0;
    void resetControls();
    void startTimeline(float tick, const std::string& name, int flags = 0);
    void stopTimeline(const std::string& name, bool isMain = false);
    bool checkTimline(const std::string& name, bool& result, bool isMain = false);
    void updateTimelineControl(float tick, bool isMain = false);
    void blendTimeline(const std::string& name, double ratio, double time, double easing,
                       bool stopWhenDone = false);
    const EmoteVar* findVarByName(const std::string& name);
    void setVariable(const std::string& name, double value, double time = 0,
                     double easing = 0);
    double getVariable(const std::string& name);
    std::map<std::string, float>& motionParameters(const EmoteMotion* motion);
    const std::map<std::string, float>* findMotionParameters(const EmoteMotion* motion) const;
    bool getControlVariable(const std::string& name, float& value) const;
    PhysicsSimulation physics;
    bool samplingPhysics = false;
    void samplePhysics(float tick, const EmoteRenderMethod& root, EmoteLimit lim);
    void recordPhysicsAnchor(const std::string& name,
                             const std::vector<EmoteRenderMethod>& chain);
    void updatePhysics(float frames);
    bool controlsAnimating() const;
    void skipControls();
    EmoteControlState captureControls() const;
    void restoreControls(const EmoteControlState& state);

    // Each draw owns its geometry, so shared players can render to multiple layers.
    std::shared_ptr<EmoteMotionRef> _mainMotionRef;
    // 外部命名变量缓存（clean label keys，节点地址稳定）
    std::unordered_map<std::string, EmoteNamedVariable> _varCache;

    // Motion-file sub-motion clocks: a sub-motion instance starts at its
    // frame's timeOffset when it becomes active and advances with the playing
    // frame delta, independent of the parent motion's (possibly stopped) clock.
    void advanceMotionTime(double frames);
    void resetMotionClocks();
    /// 静态姿态求值（artemis 时间线模式）：直接用已合成的变量表驱动节点参数。
    void setPoseVariables(const std::map<std::string, double>& vars);
    /// artemis 兼容：未指定 meshDivision 的节点使用自适应细分而不是固定 8。
    bool adaptiveMeshFallback = false;
    double pendingMotionFrames = 0.0;
    double _subMotionDelta = 0.0;
    bool _motionFileTiming = false;
    uintptr_t _clockMainMotion = 0;
    float _lastMotionTick = 0.0f;
    bool _hasLastMotionTick = false;
    std::map<uint64_t, double> _subClocks, _subClocksNext;

private:
    struct emoteEyeState
    {
        std::string label;
        float beginFrame = 0.0f;
        float endFrame = 0.0f;
        int32_t blinkFrameCount = 0;
        bool enabled = true;
        bool blinkEnabled = true;
        std::uniform_int_distribution<int32_t> uid;
        bool hasStart = false;
        bool isBlinking = false;
        int32_t currWaitInterval = -1;
        float lastTick = 0.0f;
        float baseVal = 0.0f;
    };
    std::map<std::string, float> baseVariables, controlVariables;
    std::map<const EmoteMotion*, std::map<std::string, float>> motionParameterCache;
    std::map<std::string, EmoteTween> variableTweens;
    std::vector<emoteEyeState> eyes;
    std::default_random_engine random;
    std::unordered_map<std::string, std::vector<std::weak_ptr<EmoteParamBinding>>> _keyBindings;
    std::vector<std::weak_ptr<EmoteParamBinding>> _allBindings;
};

// A snapshot of one draw: queries never rebuild geometry or advance animation.
struct EmoteHitFrame
{
    std::shared_ptr<EmoteMotionRef> motion;
    Matrix4 inputToClip;
    float width = 0, height = 0;
    bool contains(const char* label, float x, float y, bool local = false) const;
};

} // namespace nimbus::emote
