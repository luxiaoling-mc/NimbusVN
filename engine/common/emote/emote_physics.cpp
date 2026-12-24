#include "emote/emote_physics.h"

#include <algorithm>
#include <cmath>

namespace nimbus::emote {

bustControl emote_to_bust_control(const EmoteBustRule& r) {
    bustControl c;
    c.label = r.label;
    c.baseLayer = r.baseLayer;
    c.var_lr = r.varLR;
    c.var_ud = r.varUD;
    c.enabled = r.enabled;
    c.friction = r.friction;
    c.gravity = r.gravity;
    c.spring = r.spring;
    c.scale_x = r.scaleX;
    c.scale_y = r.scaleY;
    c.param.ofs = r.ofs;
    c.param.op = Vector3(r.op[0], r.op[1], r.op[2]);
    c.param.p = Vector3(r.p[0], r.p[1], r.p[2]);
    c.param.pv = Vector3(r.pv[0], r.pv[1], r.pv[2]);
    return c;
}

uniControl emote_to_uni_control(const EmoteChainRule& r) {
    uniControl c;
    c.label = r.label;
    c.baseLayer = r.baseLayer;
    c.var_lr = r.varLR;
    c.var_lrm = r.varLRM;
    c.var_ud = r.varUD;
    c.enabled = r.enabled;
    c.b_rate = r.bRate;
    c.gravity = r.gravity;
    c.friction_x = r.frictionX;
    c.friction_y = r.frictionY;
    c.bend_spd = r.bendSpd;
    c.bend_vol = r.bendVol;
    c.bendR = r.bendR;
    c.bendS = r.bendS;
    c.ofs = r.ofs;
    c.ud_eft = r.udEft;
    c.v_bound = r.vBound;
    c.op = Vector3(r.op[0], r.op[1], r.op[2]);
    c.segments.reserve(r.segments.size());
    for (const auto& s : r.segments) {
        uniSegment seg;
        seg.bp = Vector3(s.bp[0], s.bp[1], s.bp[2]);
        seg.p = Vector3(s.p[0], s.p[1], s.p[2]);
        seg.pv = Vector3(s.pv[0], s.pv[1], s.pv[2]);
        seg.scale_x = s.scaleX;
        seg.scale_y = s.scaleY;
        seg.length = s.length;
        c.segments.push_back(seg);
    }
    return c;
}

void emote_reset_physics_from_file(PhysicsSimulation& sim, const EmoteFile& file) {
    std::vector<bustControl> bust_storage;
    std::vector<uniControl> hair_storage, parts_storage;
    bust_storage.reserve(file.bustControls.size());
    hair_storage.reserve(file.hairControls.size());
    parts_storage.reserve(file.partsControls.size());
    for (const auto& r : file.bustControls) bust_storage.push_back(emote_to_bust_control(r));
    for (const auto& r : file.hairControls) hair_storage.push_back(emote_to_uni_control(r));
    for (const auto& r : file.partsControls) parts_storage.push_back(emote_to_uni_control(r));
    std::vector<bustControl*> bust_refs;
    std::vector<uniControl*> hair_refs, part_refs;
    bust_refs.reserve(bust_storage.size());
    for (auto& r : bust_storage) bust_refs.push_back(&r);
    hair_refs.reserve(hair_storage.size());
    for (auto& r : hair_storage) hair_refs.push_back(&r);
    part_refs.reserve(parts_storage.size());
    for (auto& r : parts_storage) part_refs.push_back(&r);
    sim.reset(bust_refs, hair_refs, part_refs);
}

std::vector<PhysicsSimulation::SnapshotState> PhysicsSimulation::snapshot() const {
    std::vector<SnapshotState> out;
    for (const auto& b : busts) {
        SnapshotState s;
        s.label = b.rule.baseLayer;
        s.px = b.p.x;
        s.py = b.p.y;
        s.ax = b.anchor.current.x;
        s.ay = b.anchor.current.y;
        s.anchored = b.anchor.available;
        out.push_back(std::move(s));
    }
    for (const auto& c : chains) {
        SnapshotState s;
        s.label = c.rule.baseLayer;
        if (!c.p.empty()) {
            s.px = c.p.back().x;
            s.py = c.p.back().y;
        }
        s.ax = c.anchor.current.x;
        s.ay = c.anchor.current.y;
        s.anchored = c.anchor.available;
        out.push_back(std::move(s));
    }
    return out;
}

EmotePhysics::EmotePhysics() {
    // Preserve artemis' original early-return behaviour for sub-step frames.
    sim_.defer_until_step = true;
}

void EmotePhysics::reset(const EmoteFile& file) {
    emote_reset_physics_from_file(sim_, file);
    labels_ = sim_.anchorLabels();
}

std::vector<EmotePhysics::State> EmotePhysics::snapshot() const {
    std::vector<State> out;
    for (const auto& s : sim_.snapshot()) {
        State st;
        st.label = s.label;
        st.px = s.px;
        st.py = s.py;
        st.ax = s.ax;
        st.ay = s.ay;
        st.anchored = s.anchored;
        out.push_back(std::move(st));
    }
    return out;
}

} // namespace nimbus::emote
