// Regression for node keyframe type semantics (EmoteFrameType):
//   2 = Hold  : keep the authored values until the next key
//   3 = Linear: interpolate toward the next key (including opacity)
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "emote/emote_file.h"
#include "emote/emote_runtime.h"

using namespace nimbus::emote;

namespace {

EmoteFrame layout_key(double time, EmoteFrameType type, double opa) {
    EmoteFrame f;
    f.time = time;
    f.type = static_cast<int>(type);
    f.hasContent = true;
    f.src = "layout";
    f.path = "layout";
    f.hasOpa = true;
    f.opaRaw = opa;
    f.opa = opa;
    return f;
}

EmoteFrame terminal_key(double time) {
    EmoteFrame f;
    f.time = time;
    f.type = static_cast<int>(EmoteFrameType::Empty);
    return f;
}

double sample_opacity(std::vector<EmoteFrame> frames, float tick) {
    EmoteFile file;
    file.spec = SpecKind::Win;
    EmoteMotion motion;
    motion.name = "m";
    motion.lastTime = 20;
    motion.selfSyncTime = 10;
    EmoteNode node;
    node.label = "n";
    node.type = 0;
    node.frames = std::move(frames);
    motion.nodes.push_back(std::move(node));
    file.motions.push_back(std::move(motion));

    EmoteEngine engine;
    engine._mainfile = &file;
    engine._mainmotion = &file.motions[0];
    EmoteMotionRef mref(&file.motions[0], &file, &engine);
    EmoteNodeRef ref;
    ref.currentNode = &file.motions[0].nodes[0];
    ref.rootMotion = &file.motions[0];
    ref.ownerFile = &file;
    ref.refTop = &engine;
    ref.refMtn = &mref;
    ref.nodeIndex = 0;
    std::vector<EmoteRenderMethod> chain;
    EmoteLimit lim;
    ref.progress(tick, chain, lim);
    return ref.currOpa;
}

} // namespace

int main() {
    // Hold -> Hold: the first key keeps its opacity until the next key
    // (TG3 瞳L keeps the pupil opaque while the eye is open).
    assert(std::fabs(sample_opacity({layout_key(0, EmoteFrameType::Hold, 1.0),
                                     layout_key(10, EmoteFrameType::Hold, 0.0),
                                     terminal_key(20)},
                                    5.0f) -
                     1.0) < 1e-6);

    // Linear -> next key: opacity interpolates like the transform fields
    // (NekoMiko nose fade).
    assert(std::fabs(sample_opacity({layout_key(0, EmoteFrameType::Linear, 1.0),
                                     layout_key(10, EmoteFrameType::Hold, 0.0),
                                     terminal_key(20)},
                                    5.0f) -
                     0.5) < 1e-6);

    assert(std::fabs(sample_opacity({layout_key(0, EmoteFrameType::Linear, 1.0),
                                     layout_key(10, EmoteFrameType::Linear, 0.0),
                                     terminal_key(20)},
                                    5.0f) -
                     0.5) < 1e-6);

    // At the hold key the authored value itself applies (eye closed).
    assert(std::fabs(sample_opacity({layout_key(0, EmoteFrameType::Hold, 1.0),
                                     layout_key(10, EmoteFrameType::Hold, 0.0),
                                     terminal_key(20)},
                                    10.0f)) < 1e-6);

    std::printf("emote_frame_type_test: all ok\n");
    return 0;
}
