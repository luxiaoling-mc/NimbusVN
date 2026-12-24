// Shared E-mote runtime core implementation (engine/common/emote).
#include "emote/emote_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <sstream>

namespace nimbus::emote
{
namespace
{
/// Script callers may still pass NUL-terminated names; runtime maps are keyed
/// by clean labels.
std::string controlKey(const std::string& name)
{
    return name.substr(0, name.find('\0'));
}
/// krkr opacity rule: raw authored value; motion files divide by 255.
double frameOpa(const EmoteFrame& frame, bool motionFile)
{
    if (!frame.hasOpa) return 1.0;
    return motionFile ? frame.opaRaw / 255.0 : frame.opaRaw;
}
/// krkr sub-motion time offset: content.motion.timeOffset (authored on the
/// reference frame, keeps a continued sub-motion on its local timeline).
double frameTimeOffset(const EmoteFrame& frame, bool krkrSpec)
{
    (void)krkrSpec;
    return frame.timeOffset;
}
uint64_t mixClockKey(uint64_t h, uint64_t v)
{
    return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
}
}

void EmoteNodeRef::resetFrame()
{
    currentNode = nullptr;
    rootMotion = nullptr;
    currentMtn = nullptr;
    currentMtnFile = nullptr;
    currentMtnRef = nullptr;
    ownerFile = nullptr;
    refTop = nullptr;
    refMtn = nullptr;
    nodeIndex = -1;
    ic = nullptr;
    icSource = nullptr;
    icTexture = nullptr;
    originX = originY = width = height = 0;
    isNeedDraw = false;
    isIcon = false;
    wasDrawn = false;
    isLayout = false;
    isShape = false;
    frame = nullptr;
    nextframe = nullptr;
    frameIndex = -1;
    currTick = 0;
    currbm = 0;
    currCoordx = currCoordy = currCoordz = 0;
    currOpa = 1.0;
    currAngle = 0.0;
    currSx = currSy = 0.0;
    currZx = currZy = 0.0;
    currOx = currOy = 0.0;
    currTimeOffset = 0.0;
    isNeedBp = false;
    renderMethod.clear();
    stencilScope.parent = nullptr;
    stencilScope.maskLayers.clear();
    _meshVertices.clear();
    _meshIndices.clear();
}

EmoteControlState EmoteEngine::captureControls() const
{
    EmoteControlState state;
    state.tick = controlTick;
    state.variables = baseVariables;
    state.tweens = variableTweens;
    state.timelines.reserve(currTimeline.size());
    for (const auto& playing : currTimeline)
    {
        EmoteTimelinePlaybackState item;
        item.label = playing.timeline->label.c_str();
        item.flags = playing.flags;
        item.startTick = playing.startTick;
        item.blend = playing.blend;
        item.stopWhenBlended = playing.stopWhenBlended;
        item.initialVariables = playing.initialVariables;
        state.timelines.push_back(std::move(item));
    }
    return state;
}

void EmoteEngine::restoreControls(const EmoteControlState& state)
{
    const double tick = state.tick;
    if (!std::isfinite(tick) || tick < 0) return;
    // Keep the physics rules supplied to initPhysics(), including script edits.
    // Restoring a pose must not replace them with the cached file's templates.
    currTimeline.clear(); variableTweens.clear(); resetNamedVariables(); baseVariables.clear();
    if (_mainfile)
    {
        const EmoteFile& model = *_mainfile;
        for (const auto& name : model.variableNames)
        {
            const auto it = model.variableDefaults.find(name);
            baseVariables[name] = it == model.variableDefaults.end()
                                      ? 0.0f
                                      : static_cast<float>(it->second);
        }
    }
    controlTick = tick;
    for (const auto& [key, value] : state.variables) baseVariables[key] = value;
    controlVariables = baseVariables;
    for (const auto& [key, tween] : state.tweens)
    {
        variableTweens[key] = tween;
        setNamedVariable(key, tween.to);
    }
    for (const auto& item : state.timelines)
    {
        const size_t before = currTimeline.size();
        startTimeline(static_cast<float>(item.startTick), item.label, item.flags);
        if (currTimeline.size() == before) continue;
        auto& playing = currTimeline.back();
        playing.blend = item.blend;
        playing.stopWhenBlended = item.stopWhenBlended;
        for (const auto& [key, value] : item.initialVariables)
            playing.initialVariables[key] = value;
    }
    updateTimelineControl(static_cast<float>(tick));
}

void EmoteNodeRef::checkDrawStatus(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim)
{
    // 不绘制进行节点传递
    if (renderList.size() > 0 && renderList.back().type == 0)
    {
        isNeedDraw = false;
        return;
    }

    // 确定时间轴
    if (currentNode->frames.empty())
    {
        isNeedDraw = false;
        return;
    }
    int nextIdx = -1;
    const int curIdx = emote_select_frame(currentNode->frames, tick, currentNode->type == 1,
                                          &nextIdx);
    frameIndex = curIdx;
    frame = curIdx >= 0
                ? const_cast<EmoteFrame*>(&currentNode->frames[static_cast<size_t>(curIdx)])
                : nullptr;
    nextframe = nextIdx >= 0
                    ? const_cast<EmoteFrame*>(&currentNode->frames[static_cast<size_t>(nextIdx)])
                    : nullptr;
    if (frame == nullptr || !frame->hasContent)
    {
        isNeedDraw = false;
        return;
    }

    // 节点基础信息获取
    isNeedDraw = true;
    isIcon = false;
    isLayout = false;
    isShape = false;
    const EmoteSource* tmpSrc = nullptr;
    const EmoteIcon* tmpic = frame->resolvedIcon;
    tmpSrc = frame->resolvedSource;
    if (!frame->resolved)
    {
        tmpic = ownerFile->find_icon_by_path(frame->path, &tmpSrc);
        frame->resolvedIcon = tmpic;
        frame->resolvedSource = tmpSrc;
        frame->resolved = true;
    }
    if (tmpic == nullptr || tmpSrc == nullptr)
    {
        if (frame->path.rfind("src/", 0) == 0 && refTop->host)
            refTop->host->log("src find failed!!!");
        tmpic = nullptr;
        tmpSrc = nullptr;
    }
    currentMtn = nullptr;
    currentMtnFile = nullptr;
    if (tmpic == nullptr && (frame->isSubMotion || frame->path.rfind("motion/", 0) == 0))
    {
        const EmoteEngine::MotionLocation loc = refTop->findmotionByName(frame->path);
        currentMtn = loc.motion;
        currentMtnFile = loc.file;
    }
    if (tmpic != nullptr)
    {
        isIcon = true;

        if (tmpic != ic) // 直接比对ic
        {
            ic = tmpic;
            icSource = tmpSrc;
            if (!refTop->samplingPhysics)
                icTexture = refTop->host ? refTop->host->icon_texture(*ownerFile, *icSource, *ic)
                                         : nullptr;
            width = static_cast<float>(ic->width);
            height = static_cast<float>(ic->height);
            originX = static_cast<float>(ic->originX);
            originY = static_cast<float>(ic->originY);
        }
        // 设置混色
        currbm = static_cast<int8_t>(frame->bm);
    }
    else if (currentMtn != nullptr || strcmp(frame->path.c_str(), "layout") == 0 ||
             strcmp(frame->path.c_str(), "clip") == 0)
    {
        // 部分导出的 PSB 会剥离 shape 帧的 src 字段
        //（content 仅剩 coord/mask/zx/zy），解析后 src 落到默认值 "layout"，
        // 此前一律当 layout 处理，shape 节点（node type==1）的判定区域
        // 收集不到。type==1 即 shape 层，按 shape 处理并记录判定区域
        if (strcmp(frame->path.c_str(), "layout") == 0 && currentNode->type == 1)
        {
            isShape = true;
            isNeedDraw = false;
            // shape 像素尺寸 = zx/zy * 16 (PSB 规范: 单元正方形为 16x16)
            width = height = 16.0f;
            originX = width / 2;
            originY = height / 2;
        }
        else
        {
            isLayout = true;

            // 直接用父类提供的区域
            if (width != lim.width || height != lim.height)
            {
                width = lim.width;
                height = lim.height;
                originX = lim.originX;
                originY = lim.originY;
            }
        }
    }
    else
    {
        std::istringstream iss(frame->path);
        std::string token;
        std::getline(iss, token, '/');
        if (token == "src")
        {
            // emote 拼接前缀 "src/<type>/<name>"，跳过第一段。
            // 此前直接拿 "src" 判类型，落入 unsupported 分支被丢弃，
            // shape 判定层因此收集不到区域
            std::getline(iss, token, '/');
        }
        if (strcmp(token.c_str(), "blank") == 0)
        {
            if (frame->hasBlankRegion)
            {
                width = static_cast<float>(frame->blankW);
                height = static_cast<float>(frame->blankH);
                originX = static_cast<float>(frame->blankOx);
                originY = static_cast<float>(frame->blankOy);
            }
            else
            {
                std::getline(iss, token, ':');
                int32_t w = std::stoi(token);
                std::getline(iss, token, ':');
                int32_t h = std::stoi(token);
                std::getline(iss, token, ':');
                int32_t ox = std::stoi(token);
                std::getline(iss, token, ':');
                int32_t oy = std::stoi(token);

                if (width != w || height != h)
                {
                    width = w;
                    height = h;
                }
                originX = ox;
                originY = oy;
            }
        }
        else if (strcmp(token.c_str(), "shape") == 0)
        {
            // shape节点: 不绘制但记录区域信息
            // shape的像素尺寸 = zx/zy * 16 (PSB规范: 单元正方形为16x16)
            // shape子类型从src的第二部分获取: rect(默认)、circle、point、quad
            isShape = true; // 标记 shape 判定层
            isNeedDraw = false;
            width = height = 16.0f;
            originX = width / 2;
            originY = height / 2;
        }
        else
        {
            if (refTop->host)
                refTop->host->log("source unsupported!!!--->" + frame->path);
            isNeedDraw = false;
            return;
        }
    }
}
void EmoteNodeRef::progress(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim)
{
    // 参数化时可能改变
    currTick = tick;
    const bool clampStaticTick = ownerFile->isMotionFile || !ownerFile->isKrkr();
    // 对于motion，增加终结机制, 即无法越过selfSyncTime
    // A held pose followed by an explicit terminal key stays selected up to
    // the motion's last content time (instead of falling into the empty key).
    if (clampStaticTick && currTick > rootMotion->selfSyncTime &&
        currentNode->frames.size() > 1 &&
        currentNode->frames[currentNode->frames.size() - 2].type ==
            static_cast<int>(EmoteFrameType::Hold) &&
        currentNode->frames[currentNode->frames.size() - 1].type ==
            static_cast<int>(EmoteFrameType::Empty))
        currTick = (float)rootMotion->selfSyncTime;
    // Single-key static node: keep its content key selected indefinitely.
    if (clampStaticTick && currentNode->frames.size() == 2 &&
        currentNode->frames[0].type == static_cast<int>(EmoteFrameType::Hold) &&
        currentNode->frames[1].type == static_cast<int>(EmoteFrameType::Empty))
        currTick = (float)currentNode->frames[0].time;
    // Linear key ending in a terminal key: never advance past that last key.
    if (clampStaticTick && currentNode->frames.size() > 1 &&
        currentNode->frames[currentNode->frames.size() - 1].type ==
            static_cast<int>(EmoteFrameType::Empty) &&
        currentNode->frames[currentNode->frames.size() - 2].type ==
            static_cast<int>(EmoteFrameType::Linear))
    {
        currTick = std::min(
            currTick,
            (float)currentNode->frames[currentNode->frames.size() - 2].time);
    }
    // 不会处理，先跳过
    if (currentNode->type == 12)
    {
        checkDrawStatus(currTick, renderList, lim);
        isNeedDraw = true;
        isLayout = true;
        originX = lim.originX;
        originY = lim.originY;
        width = lim.width;
        height = lim.height;
    }
    // 对于参数节点 进行参数反查来定位tick
    else if (currentNode->isParameterized)
    {
        if (refMtn != nullptr)
        {
            float new_tick = refMtn->getTickByIdx(currentNode->parameterIndex);
            if (new_tick >= 0.0)
            {
                checkDrawStatus(new_tick, renderList, lim);
                currTick = new_tick;
            }
            else
                isNeedDraw = false;
        }
        else
            isNeedDraw = false;
    }
    else
    {
        // 时间戳判断 绘制信息检测
        checkDrawStatus(currTick, renderList, lim);
    }

    // 注意：这里不能提前 return！官方实现中 isNeedDraw=false 的节点
    // 仍会继续构建 renderMethod 并递归所有子节点（父容器节点某些帧无内容
    // 但子孙 icon 可见是正常结构）。提前剪枝会导致整棵子树不被 progress，
    // 子孙部件消失，蒙版子树里的内容也拿不到作用域；子孙的可见性由它们自己的
    // checkDrawStatus 与 draw() 中的 isNeedDraw 判定。
    // 修复（修复部分游戏emote立绘消失以及DRACU-RIOT!菜单问题。）

    // 构建渲染方法
    renderMethod.assign(renderList.begin(), renderList.end());

    // 解析蒙版作用域：type-12 stencil 节点建立一层新作用域并继承外层，
    // 其余节点沿用父级作用域（renderList 末项即父节点自身的渲染条目）。
    // 作用域随渲染条目向下传递，子节点与子 motion 都会继承，无需在子 motion
    // 入口重置，也不改动祖先条目的状态。
    const EmoteStencilScope* inheritedStencil =
        renderList.empty()
            ? nullptr
            : static_cast<const EmoteStencilScope*>(renderList.back().stencil);
    const EmoteStencilScope* activeStencil = inheritedStencil;
    if (currentNode->type == 12 && !currentNode->stencil_mask_layers.empty() &&
        refMtn != nullptr && rootMotion != nullptr)
    {
        stencilScope.parent = inheritedStencil;
        stencilScope.maskLayers.clear();
        for (const auto& nodeName : currentNode->stencil_mask_layers)
        {
            const int maskIndex = rootMotion->find_node(nodeName);
            EmoteNodeRef* maskRef = maskIndex >= 0 ? refMtn->getNodeRef(maskIndex) : nullptr;
            if (maskRef != nullptr)
                stencilScope.maskLayers.push_back(maskRef);
        }
        if (!stencilScope.maskLayers.empty())
            activeStencil = &stencilScope;
    }

    if ((!isNeedDraw && (width == 0 || height == 0)) || currentNode->type == 7)
    {
        originX = lim.originX;
        originY = lim.originY;
        width = lim.width;
        height = lim.height;
    }
    else
    {
        // 基础参数
        if (nextframe != nullptr && emote_frame_interpolates(frame->type))
        {
            // 针对nan/inf情形动态完成刷新
            if (std::isnan(frame->coordX))
                frame->coordX = -lim.originX;
            if (std::isnan(frame->coordY))
                frame->coordY = -lim.originY;
            if (std::isnan(nextframe->coordX))
                nextframe->coordX = -lim.originX;
            if (std::isnan(nextframe->coordY))
                nextframe->coordY = -lim.originY;
            if (std::isinf(frame->coordX))
                frame->coordX = lim.width - lim.originX;
            if (std::isinf(frame->coordY))
                frame->coordY = lim.height - lim.originY;
            if (std::isinf(nextframe->coordX))
                nextframe->coordX = lim.width - lim.originX;
            if (std::isinf(nextframe->coordY))
                nextframe->coordY = lim.height - lim.originY;

            // 坐标
            currCoordx =
                (frame->coordX + (nextframe->coordX - frame->coordX) /
                                     (nextframe->time - frame->time) * (currTick - frame->time));
            currCoordy =
                (frame->coordY + (nextframe->coordY - frame->coordY) /
                                     (nextframe->time - frame->time) * (currTick - frame->time));
            currCoordz =
                (frame->coordZ + (nextframe->coordZ - frame->coordZ) /
                                     (nextframe->time - frame->time) * (currTick - frame->time));
            // 透明度
            {
                const double opa0 = frameOpa(*frame, ownerFile->isMotionFile);
                const double opa1 = frameOpa(*nextframe, ownerFile->isMotionFile);
                currOpa = static_cast<float>(opa0 + (opa1 - opa0) /
                                                       (nextframe->time - frame->time) *
                                                       (currTick - frame->time));
            }
            // 变换参数(太sb了，感觉180才是分界点)
            if (nextframe->angle < 180 && frame->angle > 180) // 从 小360 到大0
            {
                currAngle = (frame->angle - 360 +
                             (nextframe->angle + 360 - frame->angle) /
                                 (nextframe->time - frame->time) * (currTick - frame->time));
            }
            else if (nextframe->angle > 180 && frame->angle < 180) // 从 大0 到 小360
            {
                currAngle =
                    (frame->angle + (nextframe->angle - 360 - frame->angle) /
                                        (nextframe->time - frame->time) * (currTick - frame->time));
            }
            else
            {
                currAngle =
                    (frame->angle + (nextframe->angle - frame->angle) /
                                        (nextframe->time - frame->time) * (currTick - frame->time));
            }
            currSx = (frame->sx + (nextframe->sx - frame->sx) / (nextframe->time - frame->time) *
                                      (currTick - frame->time));
            currSy = (frame->sy + (nextframe->sy - frame->sy) / (nextframe->time - frame->time) *
                                      (currTick - frame->time));
            currZx = (frame->zx + (nextframe->zx - frame->zx) / (nextframe->time - frame->time) *
                                      (currTick - frame->time));
            currZy = (frame->zy + (nextframe->zy - frame->zy) / (nextframe->time - frame->time) *
                                      (currTick - frame->time));
            currOx = (frame->ox + (nextframe->ox - frame->ox) / (nextframe->time - frame->time) *
                                      (currTick - frame->time));
            currOy = (frame->oy + (nextframe->oy - frame->oy) / (nextframe->time - frame->time) *
                                      (currTick - frame->time));
            // 偏移
            {
                const double to0 = frameTimeOffset(*frame, ownerFile->isKrkr());
                const double to1 = frameTimeOffset(*nextframe, ownerFile->isKrkr());
                currTimeOffset = static_cast<float>(to0 + (to1 - to0) /
                                                           (nextframe->time - frame->time) *
                                                           (currTick - frame->time));
            }
            // 网格参数
            if (frame->hasBp || nextframe->hasBp)
            {
                isNeedBp = true;
                for (size_t i = 0; i < 32; i++)
                    currbp[i] = (frame->bp[i] + (nextframe->bp[i] - frame->bp[i]) /
                                                    (nextframe->time - frame->time) *
                                                    (currTick - frame->time));
            }
            else
                isNeedBp = false;
        }
        else
        {
            // 针对nan/inf情形动态完成刷新
            if (std::isnan(frame->coordX))
                frame->coordX = -lim.originX;
            if (std::isnan(frame->coordY))
                frame->coordY = -lim.originY;
            if (std::isinf(frame->coordX))
                frame->coordX = lim.width - lim.originX;
            if (std::isinf(frame->coordY))
                frame->coordY = lim.height - lim.originY;

            // 计算坐标
            currCoordx = frame->coordX;
            currCoordy = frame->coordY;
            currCoordz = frame->coordZ;
            // 透明度
            currOpa = static_cast<float>(frameOpa(*frame, ownerFile->isMotionFile));
            // 变换参数
            currAngle = frame->angle;
            currSx = frame->sx, currSy = frame->sy;
            currZx = frame->zx, currZy = frame->zy;
            currOx = frame->ox, currOy = frame->oy;
            // 偏移
            currTimeOffset = static_cast<float>(frameTimeOffset(*frame, ownerFile->isKrkr()));
            // 网格参数
            if (frame->hasBp)
            {
                isNeedBp = true;
                for (size_t i = 0; i < 32; i++)
                    currbp[i] = frame->bp[i];
            }
            else
                isNeedBp = false;
        }

        // 有深度信息时，穿透到最顶层
        if (renderMethod.size() > 0 && currCoordz != 0.0)
        {
            renderMethod.at(0).attachMat =
                emote_translate(renderMethod.at(0).attachMat, 0.0f, 0.0f, currCoordz);
        }

        // Shape zoom stays in the shared transform, including frame interpolation.
        if (isShape && frame->path.find("shape/point") != std::string::npos)
            width = height = 2.0f; // one local unit around the node's center
        if (isShape)
        {
            originX = width * 0.5f;
            originY = height * 0.5f;
        }

        // 渲染信息记录
        EmoteRenderMethod emt;
        if (isLayout)
            emt.type = 3;
        else
            emt.type = 2;
        if (isNeedBp)
        {
            for (size_t i = 0; i < 32; i++)
                emt.controlPts[i] = currbp[i];
            emt.type = 1;
            if (!ownerFile->isKrkr())
                emt.warpMode = currentNode->meshSyncChildMask == 0x1u ? 2 : 1;
        }
        emt.opa = currOpa;
        // 矩阵计算信息
        emt.currCoordx = currCoordx;
        emt.currCoordy = currCoordy;
        emt.currAngle = currAngle;
        emt.currSx = currSx;
        emt.currSy = currSy;
        emt.currZx = currZx;
        emt.currZy = currZy;
        emt.currOx = currOx;
        emt.currOy = currOy;
        emt.currInheritMask = currentNode->inheritMask;
        std::copy(std::begin(currentNode->transformOrder), std::end(currentNode->transformOrder),
                  std::begin(emt.transformOrder));
        // fbo信息
        emt.originX = originX;
        emt.originY = originY;
        emt.width = width;
        emt.height = height;
        emt.stencil = activeStencil;
        renderMethod.push_back(emt);
    }

    if (refTop->samplingPhysics && frame && !currentNode->removed)
        refTop->recordPhysicsAnchor(currentNode->label, renderMethod);

    if (!refTop->samplingPhysics && isShape && frame && !currentNode->removed && refMtn && !renderMethod.empty())
    {
        EmoteRect area;
        area.label = currentNode->label;
        if (frame->path.find("shape/circle") != std::string::npos) area.shapeType = 1;
        else if (frame->path.find("shape/point") != std::string::npos) area.shapeType = 0;
        else if (frame->path.find("shape/quad") != std::string::npos) area.shapeType = 3;
        emote_build_shape_mesh(renderMethod, area.shapeType, area.vertices, area.indices);
        const float vw = lim.viewW > 0 ? lim.viewW : renderMethod.front().width;
        const float vh = lim.viewH > 0 ? lim.viewH : renderMethod.front().height;
        float minX = 1, minY = 1, maxX = -1, maxY = -1;
        if (!area.vertices.empty())
        {
            minX = maxX = area.vertices.front().x;
            minY = maxY = area.vertices.front().y;
        }
        for (const auto& v : area.vertices)
        {
            minX = std::min(minX, v.x); maxX = std::max(maxX, v.x);
            minY = std::min(minY, v.y); maxY = std::max(maxY, v.y);
        }
        area.left = (minX + 1) * 0.5f * vw;
        area.top = (minY + 1) * 0.5f * vh;
        area.width = (maxX - minX) * 0.5f * vw;
        area.height = (maxY - minY) * 0.5f * vh;
        refMtn->shapeNodeAreas.push_back(std::move(area));
    }

    // 对于icon节点，在CPU上计算细分网格
    if (!refTop->samplingPhysics && isIcon && isNeedDraw && renderMethod.size() > 0)
    {
        // 确定细分等级
        int div = currentNode ? (int)currentNode->meshDivision : 0;
        if (div < 2)
        {
            if (refTop != nullptr && refTop->adaptiveMeshFallback)
                div = emote_adaptive_mesh_division(ic ? ic->width : width,
                                                   ic ? ic->height : height);
            else
                div = 8; // 默认8x8，匹配原曲面细分着色器的细分等级
        }
        div = std::min(div, 254); // (div + 1)^2 must fit uint16_t indices
        // 剔除对几何无贡献的恒等层级，避免逐顶点遍历整条节点链
        static thread_local std::vector<EmoteRenderMethod> geomChain;
        geomChain.clear();
        geomChain.reserve(renderMethod.size());
        const size_t lastMethod = renderMethod.size() - 1;
        for (size_t mi = 0; mi < renderMethod.size(); ++mi)
        {
            const EmoteRenderMethod& m = renderMethod[mi];
            const bool affine = m.currCoordx != 0 || m.currCoordy != 0 ||
                                m.currAngle != 0 || m.currZx != 1 || m.currZy != 1 ||
                                m.currSx != 0 || m.currSy != 0;
            const bool filtersMask =
                (m.currInheritMask & kEmoteLinearInheritMask) != kEmoteLinearInheritMask;
            if (mi == 0 || mi == lastMethod || m.type == 1 || affine || filtersMask)
                geomChain.push_back(m);
        }
        // 检查是否包含mesh变形
        bool containsMesh = false;
        for (const auto& itm : geomChain)
        {
            if (itm.type == 1)
            {
                containsMesh = true;
                break;
            }
        }
        // 变换
        if (containsMesh)
        {
            // 细分并变形
            _meshDivX = div;
            _meshDivY = div;
            emote_build_subdiv_mesh(geomChain, _meshDivX, _meshDivY, _meshVertices, _meshIndices);
        }
        else
        {
            // 进行简单三角剖分
            emote_build_rect_mesh(geomChain, _meshVertices, _meshIndices);
        }
    }
    else
    {
        _meshVertices.clear();
        _meshIndices.clear();
    }

    // 传递给子类: 通过_parentMotion查找对应ref，避免创建重复状态
    if (refMtn != nullptr)
    {
        for (auto ch : currentNode->children)
        {
            EmoteNodeRef* childRef = refMtn->getNodeRef(ch);
            if (childRef)
            {
                // Preserve the target viewport through nested motions. Window/
                // common: the derived/clamped tick drives the whole subtree
                // (axis nodes select keyframed children); krkr passes the
                // incoming motion tick through.
                const float childTick = ownerFile->isKrkr() ? tick : currTick;
                childRef->progress(childTick, renderMethod,
                                   {originX, originY, width, height, lim.zMax, lim.viewW,
                                    lim.viewH});
            }
        }

        // 处理子motion: 复用缓存的子motion ref递归处理
        if (currentMtn != nullptr)
        {
            EmoteMotionRef*& slot = refMtn->_subMotionPool[size_t(nodeIndex)];
            if (slot == nullptr || slot->currentMotion != currentMtn ||
                slot->ownerFile != currentMtnFile)
            {
                delete slot;
                slot = new EmoteMotionRef(currentMtn, currentMtnFile, refTop, this);
            }
            currentMtnRef = slot;
            double subTick = (ownerFile->isKrkr() ? tick : currTick) + currTimeOffset;
            if (refTop != nullptr && refTop->_motionFileTiming && refMtn != nullptr &&
                frame != nullptr)
            {
                // 子motion 使用独立时钟：激活时取当前帧的 timeOffset，之后按播放
                // 帧增量推进。父 motion 时钟停止后仍可演出（如菜单 hover 淡入），
                // 切换参数帧/子motion 时因 key 变化重新从 timeOffset 起算。
                const uint64_t key = mixClockKey(
                    mixClockKey(mixClockKey(refMtn->instanceKey,
                                            static_cast<uint64_t>(nodeIndex)),
                                static_cast<uint64_t>(frameIndex)),
                    reinterpret_cast<uintptr_t>(currentMtn));
                auto next = refTop->_subClocksNext.find(key);
                double localTick;
                if (next != refTop->_subClocksNext.end())
                    localTick = next->second;
                else
                {
                    const auto prev = refTop->_subClocks.find(key);
                    localTick = prev != refTop->_subClocks.end()
                                    ? prev->second + refTop->_subMotionDelta
                                    : frame->timeOffset;
                    refTop->_subClocksNext[key] = localTick;
                }
                currentMtnRef->instanceKey = key;
                subTick = localTick;
            }
            refMtn->_subMotionRefs.push_back(currentMtnRef);
            currentMtnRef->progress(static_cast<float>(subTick), renderMethod,
                            {originX, originY, width, height, lim.zMax, lim.viewW, lim.viewH});
        }
    }
}
// 解析一个蒙版作用域对应的蒙版目标（带缓存）：本层 mask 形状取并集；有外层
// 作用域时以外层蒙版作为 SetMask 门控再绘制本层，等价于两层蒙版取交。结果缓存
// 在 pool 的槽位里供同作用域的其他节点复用；整个 draw 调用结束即失效。
namespace { void* emoteResolveMask(EmoteMaskPool& pool, EmoteRenderHost* host,
                                   const EmoteStencilScope* scope, EmoteLimit lim,
                                   int depth = 0); }

bool EmoteNodeRef::draw(EmoteRenderHost* host, void* target, EmoteLimit lim,
                       EmoteMaskPool* maskPool, bool asMask)
{
    if (!isNeedDraw || !isIcon || renderMethod.size() < 1 || currentNode->removed)
        return false; // 跳过无需绘制的 和 非icon的 和 无method 的节点
    if (!host || !target || !ic || !icTexture)
        return false;

    // 跳过空网格
    if (_meshVertices.empty() || _meshIndices.empty())
        return false;

    if (asMask)
    {
        // 蒙版形状遍：不改写 SetMask，沿用调用方设置的父级门控蒙版
        host->set_target(target);
    }
    else
    {
        // 常规绘制：按本节点渲染条目上的作用域解析并绑定蒙版
        const EmoteStencilScope* scope =
            static_cast<const EmoteStencilScope*>(renderMethod.back().stencil);
        void* mask = (scope != nullptr && maskPool != nullptr)
                         ? emoteResolveMask(*maskPool, host, scope, lim)
                         : nullptr;
        host->set_target(target);
        host->set_mask(mask);
    }

    // 透明度与混色：蒙版形状遍按满覆盖绘制（只取纹理 alpha），不乘显示透明度；
    // PSB 常把裁切形状（如「トリミング枠」）的显示透明度设为 0，不能因此丢蒙版。
    float totalOpa = 1.0f;
    if (!asMask)
    {
        for (size_t i = 0; i < renderMethod.size(); i++)
            totalOpa *= renderMethod.at(i).opa;
    }
    int blendMode = currbm;
    float uniformColor[4] = {0, 0, 0, 0};
    float colorModulation[4] = {1, 1, 1, 1};
    if (frame)
    {
        float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
        if (frame->hasColor)
        {
            const uint32_t c = static_cast<uint32_t>(frame->color);
            if (ownerFile->isKrkr())
            { // krkr-spec: 0xAARRGGBB
                a = ((c >> 24) & 0xFF) / 255.0f;
                r = ((c >> 16) & 0xFF) / 255.0f;
                g = ((c >> 8) & 0xFF) / 255.0f;
                b = (c & 0xFF) / 255.0f;
            }
            else
            { // win/common: 0xRRGGBBAA
                r = ((c >> 24) & 0xFF) / 255.0f;
                g = ((c >> 16) & 0xFF) / 255.0f;
                b = ((c >> 8) & 0xFF) / 255.0f;
                a = (c & 0xFF) / 255.0f;
            }
        }
        if (blendMode == 21)
        {
            // bm 21 fills the icon silhouette with a uniform color; a frame
            // without a color member flashes solid white.
            uniformColor[0] = r;
            uniformColor[1] = g;
            uniformColor[2] = b;
            uniformColor[3] = a;
        }
        else if (frame->hasColor)
        {
            // E-mote tint: RGB is a gain centered on 0x80 (0x80 = 1.0,
            // 0xff = 2.0); alpha is a plain 0..255 multiplier.
            colorModulation[0] = std::min(r * (255.0f / 128.0f), 2.0f);
            colorModulation[1] = std::min(g * (255.0f / 128.0f), 2.0f);
            colorModulation[2] = std::min(b * (255.0f / 128.0f), 2.0f);
            colorModulation[3] = a;
        }
    }
    host->set_blend(blendMode, totalOpa, blendMode == 21 ? uniformColor : nullptr,
                    colorModulation);
    if (blendMode == 6 || totalOpa <= 0)
        return false; // 该模式不绘制（GL 后端原行为）

    // 绘制网格（MeshVertex 布局与接口的交错 xyuv 格式一致，直接传递）
    host->draw_mesh((const float*)_meshVertices.data(), (int)_meshVertices.size(),
                    _meshIndices.data(), (int)_meshIndices.size(), icTexture, totalOpa,
                    colorModulation);
    return true;
}
namespace
{
void* emoteResolveMask(EmoteMaskPool& pool, EmoteRenderHost* host,
                       const EmoteStencilScope* scope, EmoteLimit lim, int depth)
{
    if (scope == nullptr || host == nullptr || depth > 8)
        return nullptr;
    for (auto& slot : pool.slots)
        if (slot.target != nullptr && slot.key == scope)
            return slot.target;
    for (const EmoteStencilScope* known : pool.empty)
        if (known == scope)
            return emoteResolveMask(pool, host, scope->parent, lim, depth + 1);

    // 只在真正需要蒙版时才申请离屏蒙版目标（最多 3 个槽位：主蒙版 + 2 个嵌套）
    pool.ensureSlots(3);
    void* parentMask = emoteResolveMask(pool, host, scope->parent, lim, depth + 1);

    // 选择槽位：不能覆盖当前祖先链（递归构建中仍需被门控引用）的作用域缓存
    auto isAncestorScope = [&](const EmoteStencilScope* key)
    {
        for (const EmoteStencilScope* s = scope->parent; s != nullptr; s = s->parent)
            if (s == key)
                return true;
        return false;
    };
    EmoteMaskPool::Slot* chosen = nullptr;
    const int slotCount = (int)pool.slots.size();
    for (int pass = 0; pass < slotCount; ++pass)
    {
        auto& slot = pool.slots[(pool.cursor + pass) % slotCount];
        if (slot.target == nullptr)
            continue;
        if (slot.key == nullptr || slot.key == scope || !isAncestorScope(slot.key))
        {
            chosen = &slot;
            pool.cursor = (pool.cursor + pass + 1) % slotCount;
            break;
        }
    }
    if (chosen == nullptr)
        return parentMask; // 槽位全被祖先占用：降级为只保留外层裁剪

    host->clear_target(chosen->target);
    host->set_mask(parentMask); // 外层裁剪门控；无外层时为 nullptr
    bool drawn = false;
    for (EmoteNodeRef* layer : scope->maskLayers)
        if (layer != nullptr && layer->draw(host, chosen->target, lim, nullptr, true))
            drawn = true;
    host->set_mask(nullptr);
    if (!drawn)
    {
        // 异常蒙版（没有任何可用形状）：不裁剪，降级为外层蒙版，并记住本次绘制里不再重试
        chosen->key = nullptr;
        pool.empty.push_back(scope);
        return parentMask;
    }
    chosen->key = scope;
    return chosen->target;
}
}

float EmoteNodeRef::getCurrentRenderZ()
{
    if (renderMethod.size() > 0)
    {
        return renderMethod.at(0).attachMat[3][2];
    }
    return 0;
}

EmoteMotionRef::~EmoteMotionRef()
{
    for (auto sub : _subMotionPool) delete sub;
    _subMotionPool.clear();
    _subMotionRefs.clear();
}
float EmoteMotionRef::getTickByIdx(int32_t idx)
{
    if (idx < 0 || idx >= static_cast<int32_t>(currentMotion->parameter.size()))
        return -1.0f;
    const EmoteVar& param = currentMotion->parameter[static_cast<size_t>(idx)];
    float currVal = 0;
    // file系控制
    if (!refTop->getControlVariable(param.id, currVal) &&
        !ownerFile->getVariableValue(param.id, currVal))
    {
        if (ownerFile->isMotionFile)
        {
            // mtn系控制（参数值属于当前玩家实例，避免同 PSB 多玩家串扰）
            const auto* cache = refTop->findMotionParameters(currentMotion);
            const auto itmMap = cache != nullptr ? cache->find(param.id)
                                                 : std::map<std::string, float>::const_iterator{};
            if (cache != nullptr && itmMap != cache->end())
            {
                if (currentMotion->lastTime < 0)
                    return itmMap->second;
                else
                    return static_cast<float>(
                        itmMap->second * currentMotion->lastTime /
                        (param.rangeEnd + 1 - param.rangeBegin));
            }
            // Direct value pushed by setVariable through the engine's forward
            // key table; map the parameter-domain value to the authored tick
            // axis the same way as the explicit parameter cache above.
            if (parent && refTop)
            {
                if (_paramBindings.size() < currentMotion->parameter.size())
                    _paramBindings.resize(currentMotion->parameter.size());
                std::shared_ptr<EmoteParamBinding>& binding = _paramBindings[static_cast<size_t>(idx)];
                if (!binding) binding = buildParamBinding(param.id);
                if (binding && binding->present)
                {
                    if (currentMotion->lastTime < 0)
                        return static_cast<float>(binding->value);
                    return static_cast<float>(
                        binding->value * currentMotion->lastTime /
                        (param.rangeEnd + 1 - param.rangeBegin));
                }
            }
        }
    }
    return static_cast<float>(param.trans_to_tick(currVal));
}
std::shared_ptr<EmoteParamBinding> EmoteMotionRef::buildParamBinding(const std::string& paramId)
{
    auto binding = std::make_shared<EmoteParamBinding>();
    if (refTop == nullptr || parent == nullptr) return binding;
    std::vector<std::string> innerToOuter;
    for (EmoteNodeRef* node = parent; node != nullptr;
         node = node->refMtn ? node->refMtn->parent : nullptr)
    {
        if (node->currentNode != nullptr && !node->currentNode->label.empty())
            innerToOuter.push_back(controlKey(node->currentNode->label));
    }
    if (innerToOuter.empty()) return binding;
    const std::vector<std::string> outerToInner(innerToOuter.rbegin(), innerToOuter.rend());
    std::vector<std::string> keys;
    auto add = [&](std::string key)
    {
        if (std::find(keys.begin(), keys.end(), key) == keys.end())
            keys.push_back(std::move(key));
    };
    // Forward bindings for this parameter's external names: longest
    // ancestor-label path first, then single-label forms.
    for (size_t start = 0; start < outerToInner.size(); ++start)
    {
        std::string fullvals;
        for (size_t k = start; k < outerToInner.size(); ++k)
        {
            if (!fullvals.empty()) fullvals += '/';
            fullvals += outerToInner[k];
        }
        fullvals += '/';
        fullvals += paramId;
        add(std::move(fullvals));
    }
    for (const auto& label : outerToInner)
    {
        std::string fullvals = label;
        fullvals += '/';
        fullvals += paramId;
        add(std::move(fullvals));
    }
    binding->candidates.reserve(keys.size());
    for (const auto& key : keys)
        binding->candidates.push_back(refTop->namedVariableSlot(key));
    // Pick up values set before this motion instance was instantiated.
    binding->refresh();
    refTop->registerParamBinding(keys, binding);
    return binding;
}
EmoteNodeRef* EmoteMotionRef::getNodeRef(int nodeIndex)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(_nodeByIndex.size()))
        return nullptr;
    return _nodeByIndex[static_cast<size_t>(nodeIndex)];
}
void EmoteMotionRef::progress(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim)
{
    // 按priority顺序构建_nodeCache（复用节点对象与网格缓冲）
    shapeNodeAreas.clear();
    renderMethod.clear();
    renderMethod = renderList;
    if (currentMotion == nullptr) return;
    _nodeByIndex.assign(currentMotion->nodes.size(), nullptr);
    const auto& order = currentMotion->ordered_nodes();
    const size_t totalSlots = std::max(order.size(), currentMotion->nodes.size());
    if (_nodeCache.size() != totalSlots) _nodeCache.resize(totalSlots);
    for (size_t slot = 0; slot < order.size(); ++slot)
    {
        const int idx = order[slot];
        if (idx < 0 || idx >= static_cast<int>(currentMotion->nodes.size()))
            continue;
        EmoteNodeRef& ref = _nodeCache[slot];
        ref.resetFrame();
        ref.currentNode = &currentMotion->nodes[static_cast<size_t>(idx)];
        ref.nodeIndex = idx;
        ref.rootMotion = currentMotion;
        ref.ownerFile = ownerFile;
        ref.refTop = refTop;
        ref.refMtn = this;
        _nodeByIndex[static_cast<size_t>(idx)] = &ref;
    }
    for (size_t slot = order.size(); slot < totalSlots; ++slot)
        _nodeCache[slot].resetFrame();
    _subMotionPool.resize(currentMotion->nodes.size(), nullptr);

    // 清理旧的子motion ref
    _subMotionRefs.clear();

    //  对每个layer节点调用对应的ref->progress
    //  注意: ref的progress内部会通过_parentMotion递归处理children和sub-motion
    for (int ch : currentMotion->layer)
    {
        float actualTick = tick;
        if (currentMotion->loopTime >= 0)
        {
            if (currentMotion->loopTime == 0)
            {
                if (currentMotion->lastTime > 0)
                    actualTick = std::fmod(tick, currentMotion->lastTime);
            }
            else
                actualTick = std::fmod(tick, currentMotion->loopTime);
        }

        // 子 motion 直接继承 renderList 末端渲染条目上的蒙版作用域：
        // 外层 type-12 stencil 的裁剪对子 motion 内的内容继续生效
        // （如「トリミング枠」裁剪整只头像，包括眼睛等子 motion 内的部件）。
        std::vector<EmoteRenderMethod> localRender = renderList;

        EmoteNodeRef* ref = getNodeRef(ch);
        if (ref)
        {
            ref->progress(actualTick, localRender, lim);
        }
    }
}
void EmoteMotionRef::draw(EmoteRenderHost* host, void* target, EmoteLimit lim,
                          EmoteMaskPool* maskPool)
{
    if (_nodeCache.empty()) return;

    // 递归收集所有可绘制ref(展开嵌套子motion)
    std::vector<EmoteNodeRef*> drawList;
    // 先展开所有的motion情形
    std::vector<EmoteNodeRef*> stack;
    for (auto it = _nodeCache.begin();
        it != _nodeCache.end(); ++it)
    {
        stack.push_back(&(*it));
    }
    // 再递归获取全部
    while (!stack.empty())
    {
        EmoteNodeRef* current = stack.back();
        stack.pop_back();

        if (current->currentMtn == nullptr)
        {
            drawList.push_back(current);
        }
        else if (current->currentMtnRef)
        {
            for (auto it = current->currentMtnRef->_nodeCache.begin();
                 it != current->currentMtnRef->_nodeCache.end();
                 ++it)
            {
                stack.push_back(&(*it));
            }
        }
    }

    // 按z排序(同dev分支)
    std::stable_sort(drawList.begin(), drawList.end(),
                     [](EmoteNodeRef* a, EmoteNodeRef* b)
                     { return a->getCurrentRenderZ() < b->getCurrentRenderZ(); });

    // 绘制
    for (auto r : drawList)
    {
        if (r != nullptr)
        {
            r->wasDrawn = r->draw(host, target, lim, maskPool);
        }
    }
}
bool EmoteMotionRef::contains(float x, float y, const char* label) const
{
    for (const auto& area : shapeNodeAreas)
        if ((!label || std::strcmp(area.label.c_str(), label) == 0) && area.contains(x, y))
            return true;
    for (const auto* sub : _subMotionRefs)
        if (sub->contains(x, y, label))
            return true;
    if (!label)
        for (const auto& node : _nodeCache)
            if (node.wasDrawn && emote_contains_mesh(node._meshVertices, node._meshIndices, x, y))
                return true;
    return false;
}

bool EmoteHitFrame::contains(const char* label, float x, float y, bool local) const
{
    if (!motion || width <= 0 || height <= 0)
        return false;
    if (local)
    {
        const auto clip = inputToClip * Vector4(x, y, 0, 1);
        x = clip.x;
        y = -clip.y; // same final Y flip as evaluateSurfaceChain
    }
    else
    {
        x = x * 2 / width - 1;
        y = y * 2 / height - 1;
    }
    // Geometry outside the rendered target is clipped by all rendering backends.
    return std::isfinite(x) && std::isfinite(y) && x >= -1 && x < 1 && y >= -1 && y < 1 &&
           motion->contains(x, y, label);
}

EmoteEngine::~EmoteEngine() = default;

void emote_init_pose_frame(EmotePoseFrame& frame, const EmoteFile& file, EmoteEngine& engine,
                           int canvasW, int canvasH, double scale, double dx, double dy)
{
    frame.file = &file;
    frame.engine = &engine;
    engine._mainfile = const_cast<EmoteFile*>(&file);
    const int midx = file.find_motion(file.baseChara, file.baseMotion);
    engine._mainmotion = midx >= 0 && size_t(midx) < file.motions.size()
                             ? &file.motions[size_t(midx)]
                             : nullptr;
    engine.adaptiveMeshFallback = true;
    frame.root = EmoteRenderMethod();
    frame.root.type = 3;
    frame.root.opa = 1.0f;
    frame.root.currCoordx = 0;
    frame.root.currCoordy = 0;
    frame.root.width = static_cast<float>(canvasW);
    frame.root.height = static_cast<float>(canvasH);
    frame.root.attachMat = Matrix4();
    frame.root.attachMat.m[0] = static_cast<float>(2.0 * scale / canvasW);
    frame.root.attachMat.m[5] = static_cast<float>(-2.0 * scale / canvasH);
    frame.root.attachMat.m[10] = 1.0f;
    frame.root.attachMat.m[12] = static_cast<float>(2.0 * dx / canvasW - 1.0);
    frame.root.attachMat.m[13] = static_cast<float>(1.0 - 2.0 * dy / canvasH);
    frame.root.attachMat.m[15] = 1.0f;
    frame.limit = EmoteLimit();
    frame.limit.originX = 0;
    frame.limit.originY = 0;
    frame.limit.width = static_cast<float>(canvasW);
    frame.limit.height = static_cast<float>(canvasH);
    frame.limit.viewW = static_cast<float>(canvasW);
    frame.limit.viewH = static_cast<float>(canvasH);
    frame.limit.zMax = engine.getZMax() * 2.0f;
    if (frame.limit.zMax < 30.0f) frame.limit.zMax = 30.0f;
}
bool emote_execute_pose_frame(EmotePoseFrame& frame, EmoteRenderHost& host, void* target,
                              EmoteMaskPool& pool)
{
    if (!frame.engine || !frame.file) return false;
    EmoteEngine& engine = *frame.engine;
    engine.host = &host;
    std::vector<EmoteRenderMethod> methods{frame.root};
    engine.progress(0.0f, methods, frame.limit);
    engine.draw(&host, target, frame.limit, pool);
    engine.host = nullptr;
    return engine._mainMotionRef != nullptr;
}

void EmoteEngine::advanceMotionTime(double frames)
{
    if (std::isfinite(frames) && frames > 0.0)
        pendingMotionFrames += frames;
}
void EmoteEngine::resetMotionClocks()
{
    _subClocks.clear();
    _subClocksNext.clear();
    pendingMotionFrames = 0.0;
    _subMotionDelta = 0.0;
    _clockMainMotion = 0;
    _lastMotionTick = 0.0f;
    _hasLastMotionTick = false;
}
void EmoteEngine::setPoseVariables(const std::map<std::string, double>& vars)
{
    baseVariables.clear();
    controlVariables.clear();
    for (const auto& [name, value] : vars)
    {
        if (!std::isfinite(value)) continue;
        const std::string key = controlKey(name);
        baseVariables[key] = static_cast<float>(value);
        controlVariables[key] = static_cast<float>(value);
    }
}
void EmoteEngine::progress(float tick, std::vector<EmoteRenderMethod>& renderList, EmoteLimit lim)
{
    _subClocks.swap(_subClocksNext);
    _subClocksNext.clear();
    _motionFileTiming = _mainfile != nullptr && _mainfile->isMotionFile;
    const uintptr_t mainKey = reinterpret_cast<uintptr_t>(_mainmotion);
    if (mainKey != _clockMainMotion)
    {
        _clockMainMotion = mainKey;
        _subClocks.clear();
        _subClocksNext.clear();
        _hasLastMotionTick = false;
    }
    double delta = pendingMotionFrames;
    pendingMotionFrames = 0.0;
    if (_motionFileTiming)
    {
        // 直接驱动 EmoteEngine 的调用方（如测试/导出）没有播放器累积的帧增量，
        // 用主时钟差值兜底。
        if (_hasLastMotionTick)
        {
            const double tickDelta = static_cast<double>(tick) - _lastMotionTick;
            if (tickDelta > delta) delta = tickDelta;
        }
        _lastMotionTick = tick;
        _hasLastMotionTick = true;
    }
    _subMotionDelta = delta > 0.0 ? delta : 0.0;
    if (!_mainmotion)
        return;
    if (!_mainMotionRef || _mainMotionRef->currentMotion != _mainmotion ||
        _mainMotionRef->ownerFile != _mainfile)
        _mainMotionRef = std::make_shared<EmoteMotionRef>(_mainmotion, _mainfile, this);
    _mainMotionRef->instanceKey = mixClockKey(0, static_cast<uint64_t>(mainKey));
    _mainMotionRef->progress(tick, renderList, lim);
}
void EmoteEngine::draw(EmoteRenderHost* renderHost, void* target, EmoteLimit lim,
                       EmoteMaskPool& maskPool)
{
    if (_mainMotionRef)
        _mainMotionRef->draw(renderHost, target, lim, &maskPool);
}
bool EmoteEngine::getTickByName(const std::string& name, double& retVal)
{
    auto it = _varCache.find(controlKey(name));
    if (it != _varCache.end() && it->second.present)
    {
        retVal = it->second.value;
        return true;
    }
    return false;
}
EmoteNamedVariable* EmoteEngine::namedVariableSlot(const std::string& key)
{
    auto it = _varCache.find(key);
    if (it != _varCache.end()) return &it->second;
    return &_varCache.emplace(key, EmoteNamedVariable{}).first->second;
}
void EmoteEngine::resetNamedVariables()
{
    // Keep map nodes alive: parameter bindings hold their addresses.
    for (auto& entry : _varCache)
    {
        entry.second.value = 0.0;
        entry.second.present = false;
    }
    for (size_t i = 0; i < _allBindings.size();)
    {
        if (const auto binding = _allBindings[i].lock())
        {
            binding->value = 0.0;
            binding->present = false;
            ++i;
        }
        else
        {
            _allBindings[i] = std::move(_allBindings.back());
            _allBindings.pop_back();
        }
    }
}
void EmoteEngine::setNamedVariable(const std::string& key, double value)
{
    EmoteNamedVariable* slot = namedVariableSlot(key);
    slot->value = value;
    slot->present = true;
    refreshParamBindings(key);
}
void EmoteEngine::registerParamBinding(const std::vector<std::string>& keys,
                                       const std::shared_ptr<EmoteParamBinding>& binding)
{
    if (!binding) return;
    for (const auto& key : keys)
    {
        auto& list = _keyBindings[key];
        list.erase(std::remove_if(list.begin(), list.end(),
                                  [](const std::weak_ptr<EmoteParamBinding>& item)
                                  { return item.expired(); }),
                   list.end());
        list.push_back(binding);
    }
    if (_allBindings.size() > 256)
        _allBindings.erase(
            std::remove_if(_allBindings.begin(), _allBindings.end(),
                           [](const std::weak_ptr<EmoteParamBinding>& item)
                           { return item.expired(); }),
            _allBindings.end());
    _allBindings.push_back(binding);
}
void EmoteEngine::refreshParamBindings(const std::string& key)
{
    const auto it = _keyBindings.find(key);
    if (it == _keyBindings.end()) return;
    auto& list = it->second;
    for (size_t i = 0; i < list.size();)
    {
        if (const auto binding = list[i].lock())
        {
            binding->refresh();
            ++i;
        }
        else
        {
            list[i] = std::move(list.back());
            list.pop_back();
        }
    }
    if (list.empty()) _keyBindings.erase(it);
}
void EmoteEngine::clearEmoteFiles()
{
    if (_mainfile)
        (*_mainfile).clear_attachments();
    _attach.clear();
}
void EmoteEngine::addEmoteFile(EmoteFile* itm)
{
    if (itm == nullptr)
        return;
    _attach.push_back(itm);
    if (_mainfile && itm != _mainfile)
        _mainfile->add_attachment(itm);
}
std::vector<EmoteFile*> EmoteEngine::files() const
{
    std::vector<EmoteFile*> result;
    if (_mainfile != nullptr)
        result.push_back(_mainfile);
    for (auto* file : _attach)
        if (file != nullptr && std::find(result.begin(), result.end(), file) == result.end())
            result.push_back(file);
    return result;
}
const EmoteTimeline* EmoteEngine::findTimelineByName(const std::string& name) const
{
    if (_mainfile == nullptr)
        return nullptr;
    return (*_mainfile).find_group_timeline(controlKey(name));
}
float EmoteEngine::getZMax()
{
    if (_mainfile == nullptr)
        return 0.0f;
    return (*_mainfile).group_z_max();
}
EmoteEngine::MotionLocation EmoteEngine::findmotionByName(const std::string& name)
{
    MotionLocation location;
    if (_mainfile == nullptr)
        return location;
    const EmoteFile::MotionLookup found =
        (*_mainfile).find_group_motion_by_path(controlKey(name));
    if (found.motion != nullptr)
    {
        location.motion = found.motion;
        location.index = found.index;
        for (auto* file : files())
            if (file != nullptr && file == found.file)
            {
                location.file = file;
                break;
            }
        return location;
    }
    if (name.rfind("motion/", 0) == 0)
        if (host) host->log("motion find failed!!!");
    return location;
}
namespace
{
bool eyeCanBlink(double current, double closedValue)
{
    return current <= closedValue;
}

double eyeBlinkValue(double current, double closedValue, double ratio)
{
    if (!eyeCanBlink(current, closedValue)) return current;
    return current + (closedValue - current) * ratio;
}
}

void EmoteEngine::resetControls()
{
    controlTick = 0;
    currTimeline.clear(); baseVariables.clear(); controlVariables.clear(); variableTweens.clear();
    resetNamedVariables();
    eyes.clear();
    if (!_mainfile) return;
    const EmoteFile& model = (*_mainfile);
    for (const auto& name : model.variableNames)
    {
        const auto it = model.variableDefaults.find(name);
        baseVariables[name] = it == model.variableDefaults.end()
                                  ? 0.0f
                                  : static_cast<float>(it->second);
    }
    controlVariables = baseVariables;
    for (const auto& ec : model.eyeControls)
    {
        if (!ec.enabled || !ec.blinkEnabled) continue;
        emoteEyeState eye;
        eye.label = ec.label;
        eye.beginFrame = static_cast<float>(ec.beginFrame);
        eye.endFrame = static_cast<float>(ec.hasEndFrame ? ec.endFrame : ec.beginFrame);
        eye.blinkFrameCount = static_cast<int32_t>(ec.blinkFrameCount);
        eye.enabled = ec.enabled;
        eye.blinkEnabled = ec.blinkEnabled;
        const int32_t blinkMin = static_cast<int32_t>(ec.blinkIntervalMin);
        const int32_t blinkMax = static_cast<int32_t>(ec.blinkIntervalMax);
        eye.uid = std::uniform_int_distribution<int32_t>(blinkMin, blinkMax);
        eye.hasStart = eye.isBlinking = false;
        eye.currWaitInterval = -1;
        eyes.push_back(std::move(eye));
    }
    emote_reset_physics_from_file(physics, model);
}

bool EmoteEngine::getControlVariable(const std::string& name, float& value) const
{
    const auto entry = controlVariables.find(controlKey(name));
    if (entry == controlVariables.end()) return false;
    value = entry->second;
    return true;
}

void EmoteEngine::updateEyeControl(float tick, bool isMain)
{
    (void)isMain;
    for (auto& eye : eyes)
    {
        const auto key = controlKey(eye.label);
        if (!eye.hasStart)
        {
            eye.hasStart = true;
            eye.lastTick = tick;
        }
        if (eye.currWaitInterval < 0) eye.currWaitInterval = eye.uid(random);
        const auto active = controlVariables.find(key);
        const double current = active == controlVariables.end() ? eye.beginFrame : active->second;
        if (!eye.isBlinking)
        {
            if (tick - eye.lastTick < eye.currWaitInterval) continue;
            if (!eyeCanBlink(current, eye.endFrame)) continue;
            eye.isBlinking = true;
            eye.lastTick = tick;
        }
        const double elapsed = tick - eye.lastTick;
        if (eye.blinkFrameCount <= 0 || elapsed >= eye.blinkFrameCount)
        {
            eye.isBlinking = false; eye.currWaitInterval = -1; eye.lastTick = tick;
            continue;
        }
        const double phase = std::clamp(elapsed / eye.blinkFrameCount, 0.0, 1.0);
        // Close, hold the shut pose across the middle of the blink, then reopen.
        // A pure triangle only touches the end pose at one instant, which low
        // frame rates skip (e.g. 12fps advances ~5 control frames per update).
        double ratio = phase <= 0.33 ? phase / 0.33
                     : phase <= 0.67 ? 1.0
                                     : (1.0 - phase) / 0.33;
        ratio = ratio * ratio * (3.0 - 2.0 * ratio);
        auto& value = controlVariables[key];
        value = eyeBlinkValue(value, eye.endFrame, ratio);
    }
}

void EmoteEngine::startTimeline(float tick, const std::string& name, int flags)
{
    if (!_mainfile) return;
    const EmoteTimeline* timeline = findTimelineByName(name);
    if (timeline == nullptr) return;
    stopTimeline(name);
    PlayingTimeline playing;
    playing.timeline = timeline; playing.startTick = tick;
    playing.flags = flags | 1 | (timeline->diff ? 2 : 0);
    if (!(playing.flags & 2)) playing.initialVariables = baseVariables;
    currTimeline.push_back(playing);
}

void EmoteEngine::stopTimeline(const std::string& name, bool isMain)
{
    (void)isMain;
    const auto key = controlKey(name);
    currTimeline.erase(std::remove_if(currTimeline.begin(), currTimeline.end(),
        [&](const PlayingTimeline& playing) { return key.empty() || controlKey(playing.timeline->label) == key; }),
        currTimeline.end());
}

bool EmoteEngine::checkTimline(const std::string& name, bool& result, bool isMain)
{
    (void)isMain;
    result = false;
    const auto key = controlKey(name);
    for (const auto& playing : currTimeline)
        if (key.empty() || controlKey(playing.timeline->label) == key) { result = true; break; }
    return true;
}

void EmoteEngine::blendTimeline(const std::string& name, double ratio, double time, double easing, bool stopWhenDone)
{
    for (auto& playing : currTimeline)
        if (controlKey(playing.timeline->label) == controlKey(name))
        {
            playing.blend.set(playing.blend.value(controlTick), ratio, controlTick, time, easing);
            playing.stopWhenBlended = stopWhenDone;
        }
}

void EmoteEngine::updateTimelineControl(float tick, bool isMain)
{
    (void)isMain;
    for (auto it = variableTweens.begin(); it != variableTweens.end();)
    {
        baseVariables[it->first] = it->second.value(tick);
        if (it->second.done(tick)) it = variableTweens.erase(it);
        else ++it;
    }
    controlVariables = baseVariables;
    const std::vector<std::string>* instant = nullptr;
    if (_mainfile) instant = &(*_mainfile).instantVariables;
    // Main channels establish the pose; difference channels add to it. Rebuild
    // from the inputs every frame so a breathing loop never accumulates drift.
    for (int difference = 0; difference < 2; ++difference)
    {
        for (auto& playing : currTimeline)
        {
            if (bool(playing.flags & 2) != bool(difference)) continue;
            const EmoteTimeline* timeline = playing.timeline;
            double local = std::max(0.0, tick - playing.startTick);
            if (timeline->loopBegin >= 0 && timeline->loopEnd > timeline->loopBegin && local >= timeline->loopEnd)
                local = timeline->loopBegin + std::fmod(local - timeline->loopBegin,
                                                      timeline->loopEnd - timeline->loopBegin);
            else
            {
                const int lastTime = emote_timeline_last_time(*timeline);
                if (lastTime >= 0) local = std::min(local, double(lastTime));
            }
            const double ratio = playing.blend.value(tick);
            for (const auto& variable : timeline->variables)
            {
                double value;
                const std::string key = controlKey(variable.label);
                const auto initial = playing.initialVariables.find(key);
                const bool immediate = instant &&
                    std::find(instant->begin(), instant->end(), key) != instant->end();
                if (!emote_sample_timeline(variable, local,
                                           initial == playing.initialVariables.end()
                                               ? 0.0
                                               : initial->second,
                                           immediate, &value))
                    continue;
                auto& output = controlVariables[key];
                if (difference) output += value * ratio;
                else output += (value - output) * ratio;
            }
        }
    }
    currTimeline.erase(std::remove_if(currTimeline.begin(), currTimeline.end(), [&](const PlayingTimeline& playing)
    {
        const EmoteTimeline* timeline = playing.timeline;
        const bool looping = timeline->loopBegin >= 0 && timeline->loopEnd > timeline->loopBegin;
        const int lastTime = emote_timeline_last_time(*timeline);
        const bool finished = !looping && lastTime >= 0 && tick - playing.startTick >= lastTime;
        if (finished && !(playing.flags & 2))
            for (const auto& variable : timeline->variables)
            {
                const std::string key = controlKey(variable.label);
                const auto initial = playing.initialVariables.find(key);
                const bool immediate = instant &&
                    std::find(instant->begin(), instant->end(), key) != instant->end();
                double value;
                if (emote_sample_timeline(variable, lastTime,
                                          initial == playing.initialVariables.end()
                                              ? 0.0
                                              : initial->second,
                                          immediate, &value))
                    baseVariables[key] += (value - baseVariables[key]) * playing.blend.value(tick);
            }
        return finished || (playing.stopWhenBlended && playing.blend.done(tick));
    }), currTimeline.end());
}

void EmoteEngine::samplePhysics(float tick, const EmoteRenderMethod& root, EmoteLimit lim)
{
    if (physics.empty() || !_mainmotion) return;
    physics.beginAnchors();
    samplingPhysics = true;
    struct Restore { bool& flag; ~Restore() { flag = false; } } restore{samplingPhysics};
    std::vector<EmoteRenderMethod> chain{root};
    EmoteMotionRef sample(_mainmotion, _mainfile, this);
    sample.progress(tick, chain, lim);
}

void EmoteEngine::recordPhysicsAnchor(const std::string& name, const std::vector<EmoteRenderMethod>& chain)
{
    if (chain.empty() || !physics.needsAnchor(name)) return;
    float x, y;
    // Shape/point is centered at UV (.5, .5); use the same inherited placement
    // and Bezier evaluation as visible geometry, before camera/projection/affine.
    emote_evaluate_surface_chain(chain, 0.5f, 0.5f, x, y);
    physics.setAnchor(name, Vector3(x, -y));
}

void EmoteEngine::updatePhysics(float frames)
{
    physics.update(frames, [&](const std::string& name, double value)
    {
        if (!name.empty() && std::isfinite(value)) controlVariables[controlKey(name)] = value;
    });
}

bool EmoteEngine::controlsAnimating() const
{
    if (!variableTweens.empty()) return true;
    for (const auto& playing : currTimeline)
        if (!playing.blend.done(controlTick)) return true;
    return false;
}

void EmoteEngine::skipControls()
{
    for (auto& tween : variableTweens) tween.second.duration = 0;
    for (auto& playing : currTimeline) playing.blend.duration = 0;
    updateTimelineControl(controlTick);
}

const EmoteVar* EmoteEngine::findVarByName(const std::string& name)
{
    if (!_mainfile) return nullptr;
    return (*_mainfile).find_group_var(controlKey(name));
}
void EmoteEngine::setVariable(const std::string& name, double value, double time, double easing)
{
    if (!std::isfinite(value)) return;
    const auto key = controlKey(name);
    if (_mainfile && !_mainfile->isMotionFile)
    {
        const EmoteFile& model = (*_mainfile);
        for (const auto& selector : model.selectors)
        {
            if (controlKey(selector.label) != key) continue;
            const int index = (int)value;
            if (index >= 0 && index < (int)selector.options.size())
                for (size_t i = 0; i < selector.options.size(); ++i)
                {
                    const auto& item = selector.options[i];
                    setVariable(item.label, i == size_t(index) ? item.onValue : item.offValue,
                                time, easing);
                }
            return;
        }
        const float current = baseVariables.count(key) ? baseVariables[key] : 0;
        if (time > 0) variableTweens[key].set(current, value, controlTick, time, easing);
        else { variableTweens.erase(key); baseVariables[key] = value; controlVariables[key] = value; }
        setNamedVariable(key, value);
        return;
    }
    // 所有file
    std::vector<EmoteFile*> allFiles = _attach;
    allFiles.push_back(_mainfile);
    const size_t pos = key.find('/');
    for (auto tmpFile : allFiles)
    {
        if (tmpFile == nullptr) continue;
        // 设置(metadata variableList / selectorControl)
        tmpFile->setVariableValue(key, value);

        // 简单名(如"helptext"): 所有拥有该参数的 motion 写入 parameterCache
        if (pos == std::string::npos)
        {
            if (const std::vector<int>* targets = tmpFile->findParameterMotions(key))
                for (int midx : *targets)
                {
                    if (midx < 0 || size_t(midx) >= tmpFile->motions.size()) continue;
                    motionParameters(&tmpFile->motions[size_t(midx)])[key] =
                        static_cast<float>(value);
                }
        }
    }
    // motion_inter (name = "objectName/varName") 只作用于主文件
    if (pos != std::string::npos && _mainfile != nullptr)
    {
        const std::string varName = key.substr(pos + 1);
        if (const std::vector<int>* targets = _mainfile->findObjectParameterMotions(key))
            for (int midx : *targets)
            {
                if (midx < 0 || size_t(midx) >= _mainfile->motions.size()) continue;
                motionParameters(&_mainfile->motions[size_t(midx)])[varName] =
                    static_cast<float>(value);
            }
    }
    // 变量历史缓存
    setNamedVariable(key, value);
}
double EmoteEngine::getVariable(const std::string& name)
{
    const auto key = controlKey(name);
    const auto base = baseVariables.find(key);
    if (base != baseVariables.end()) return base->second;
    float controlled;
    if (getControlVariable(name, controlled)) return controlled;
    if (_mainfile && _mainfile->isMotionFile) // motion类
    {
        const size_t pos = key.find('/');
        const EmoteFile& model = (*_mainfile);
        if (pos != std::string::npos)
        {
            const std::string varName = key.substr(pos + 1);
            if (const std::vector<int>* targets = model.findObjectParameterMotions(key))
                if (!targets->empty())
                {
                    const int midx = targets->front();
                    if (midx >= 0 && size_t(midx) < model.motions.size())
                    {
                        const EmoteMotion& motion = model.motions[size_t(midx)];
                        if (const auto* cache = findMotionParameters(&motion))
                        {
                            const auto it = cache->find(varName);
                            if (it != cache->end()) return it->second;
                        }
                    }
                    return 0.0;
                }
        }
        else
        {
            if (const std::vector<int>* targets = model.findParameterMotions(key))
                if (!targets->empty())
                {
                    const int midx = targets->front();
                    if (midx >= 0 && size_t(midx) < model.motions.size())
                    {
                        const EmoteMotion& motion = model.motions[size_t(midx)];
                        if (const auto* cache = findMotionParameters(&motion))
                        {
                            const auto it = cache->find(key);
                            if (it != cache->end()) return it->second;
                        }
                    }
                    return 0.0;
                }
        }
    }
    else if (_mainfile) // emote类
    {
        float value = 0.0f;
        if (_mainfile->getVariableValue(key, value))
            return value;
    }
    // 看看缓存
    double ret = 0.0;
    if (getTickByName(name, ret))
    {
        return ret;
    }
    return 0.0;
}
std::map<std::string, float>& EmoteEngine::motionParameters(const EmoteMotion* motion)
{
    return motionParameterCache[motion];
}
const std::map<std::string, float>* EmoteEngine::findMotionParameters(
    const EmoteMotion* motion) const
{
    const auto it = motionParameterCache.find(motion);
    return it == motionParameterCache.end() ? nullptr : &it->second;
}

} // namespace nimbus::emote
