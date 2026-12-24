// Asset-free regression for pushed motion parameter bindings.
//
// Motion-file parameters addressed by an ancestor node label (button label /
// state) used to rebuild label-path strings and reverse-lookup the variable
// cache on every frame. External keys are now registered in a forward table
// when a motion instance is bound: setVariable pushes directly into the
// parameter's value slot and evaluation just reads that slot.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <utility>

#include "emote/emote_runtime.h"

using namespace nimbus::emote;

int main() {
    EmoteFile file;
    file.isMotionFile = true;
    file.spec = SpecKind::Krkr;

    EmoteMotion toggle;
    toggle.name = "toggle";
    toggle.lastTime = 4;
    EmoteVar state;
    state.id = "state4";
    state.rangeBegin = 0;
    state.rangeEnd = 3;
    state.division = 1;
    toggle.parameter.push_back(state);
    file.motions.push_back(std::move(toggle));

    EmoteMotion page;
    page.name = "page";
    EmoteNode button;
    button.label = "btn";
    button.type = 3;
    page.nodes.push_back(std::move(button));
    file.motions.push_back(std::move(page));

    EmoteEngine engine;
    engine._mainfile = &file;
    engine._mainmotion = &file.motions[1];

    EmoteMotionRef pageRef(&file.motions[1], &file, &engine);
    EmoteNodeRef parent;
    parent.currentNode = &file.motions[1].nodes[0];
    parent.rootMotion = &file.motions[1];
    parent.ownerFile = &file;
    parent.refTop = &engine;
    parent.refMtn = &pageRef;
    parent.nodeIndex = 0;

    EmoteMotionRef subRef(&file.motions[0], &file, &engine, &parent);
    // No external value yet: falls back to the parameter's default mapping.
    assert(subRef.getTickByIdx(0) == 0.0f);

    // External key binds through the ancestor node label.
    engine.setVariable("btn/state4", 2.0);
    assert(std::fabs(subRef.getTickByIdx(0) - 2.0f) < 1e-6f);
    assert(std::fabs(engine.getVariable("btn/state4") - 2.0) < 1e-9);

    // Reset clears presence without invalidating compiled slot addresses.
    engine.resetControls();
    assert(subRef.getTickByIdx(0) == 0.0f);
    engine.setVariable("btn/state4", 3.0);
    assert(std::fabs(subRef.getTickByIdx(0) - 3.0f) < 1e-6f);

    // A motion instance compiled after reset resolves through the same slots.
    EmoteMotionRef subRef2(&file.motions[0], &file, &engine, &parent);
    assert(std::fabs(subRef2.getTickByIdx(0) - 3.0f) < 1e-6f);
    engine.resetControls();
    assert(subRef.getTickByIdx(0) == 0.0f);
    assert(subRef2.getTickByIdx(0) == 0.0f);

    // Value set before the motion instance exists is picked up when its
    // forward binding registers.
    EmoteEngine preEngine;
    preEngine._mainfile = &file;
    preEngine._mainmotion = &file.motions[1];
    preEngine.setVariable("btn/state4", 2.0);
    EmoteMotionRef prePageRef(&file.motions[1], &file, &preEngine);
    EmoteNodeRef preParent;
    preParent.currentNode = &file.motions[1].nodes[0];
    preParent.rootMotion = &file.motions[1];
    preParent.ownerFile = &file;
    preParent.refTop = &preEngine;
    preParent.refMtn = &prePageRef;
    EmoteMotionRef preSubRef(&file.motions[0], &file, &preEngine, &preParent);
    assert(std::fabs(preSubRef.getTickByIdx(0) - 2.0f) < 1e-6f);
    preEngine.setVariable("btn/state4", 1.0);
    assert(std::fabs(preSubRef.getTickByIdx(0) - 1.0f) < 1e-6f);

    // Motion parameter values are per player instance: two players sharing
    // the same cached EmoteFile must not overwrite each other's parameters
    // (e.g. choice buttons reusing select.psb).
    EmoteEngine playerA;
    playerA._mainfile = &file;
    playerA._mainmotion = &file.motions[1];
    EmoteEngine playerB;
    playerB._mainfile = &file;
    playerB._mainmotion = &file.motions[1];
    EmoteMotionRef pageA(&file.motions[1], &file, &playerA);
    EmoteMotionRef pageB(&file.motions[1], &file, &playerB);
    EmoteNodeRef parentA;
    parentA.currentNode = &file.motions[1].nodes[0];
    parentA.rootMotion = &file.motions[1];
    parentA.ownerFile = &file;
    parentA.refTop = &playerA;
    parentA.refMtn = &pageA;
    EmoteNodeRef parentB;
    parentB.currentNode = &file.motions[1].nodes[0];
    parentB.rootMotion = &file.motions[1];
    parentB.ownerFile = &file;
    parentB.refTop = &playerB;
    parentB.refMtn = &pageB;
    EmoteMotionRef subA(&file.motions[0], &file, &playerA, &parentA);
    EmoteMotionRef subB(&file.motions[0], &file, &playerB, &parentB);
    playerA.motionParameters(&file.motions[0])["state4"] = 2.0f;
    assert(std::fabs(subA.getTickByIdx(0) - 2.0f) < 1e-6f);
    assert(subB.getTickByIdx(0) == 0.0f);

    // Bound values map the parameter domain onto the authored tick axis
    // (krkr button motions often author 2x-spaced frames with lastTime=10).
    EmoteFile dialogFile;
    dialogFile.isMotionFile = true;
    dialogFile.spec = SpecKind::Krkr;
    EmoteMotion dialogBtn;
    dialogBtn.name = "bt";
    dialogBtn.lastTime = 10;
    EmoteVar selectVar;
    selectVar.id = "select";
    selectVar.rangeBegin = 0;
    selectVar.rangeEnd = 4;
    selectVar.division = 1;
    dialogBtn.parameter.push_back(selectVar);
    dialogFile.motions.push_back(std::move(dialogBtn));
    EmoteMotion dialogRoot;
    dialogRoot.name = "normal";
    EmoteNode yesNode;
    yesNode.label = "yes";
    yesNode.type = 3;
    dialogRoot.nodes.push_back(std::move(yesNode));
    dialogFile.motions.push_back(std::move(dialogRoot));
    EmoteEngine dialogEngine;
    dialogEngine._mainfile = &dialogFile;
    dialogEngine._mainmotion = &dialogFile.motions[1];
    EmoteMotionRef dialogPageRef(&dialogFile.motions[1], &dialogFile, &dialogEngine);
    EmoteNodeRef dialogParent;
    dialogParent.currentNode = &dialogFile.motions[1].nodes[0];
    dialogParent.rootMotion = &dialogFile.motions[1];
    dialogParent.ownerFile = &dialogFile;
    dialogParent.refTop = &dialogEngine;
    dialogParent.refMtn = &dialogPageRef;
    EmoteMotionRef dialogSubRef(&dialogFile.motions[0], &dialogFile, &dialogEngine,
                                &dialogParent);
    dialogEngine.setVariable("yes/select", 2.0);
    assert(std::fabs(dialogSubRef.getTickByIdx(0) - 4.0f) < 1e-6f);
    dialogEngine.setVariable("yes/select", 3.0);
    assert(std::fabs(dialogSubRef.getTickByIdx(0) - 6.0f) < 1e-6f);

    std::printf("emote_binding_test: ok\n");
    return 0;
}
