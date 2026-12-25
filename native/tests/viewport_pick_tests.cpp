#include "dolly_viewport_pick.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>

namespace {

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

}  // namespace

int main() {
    // 1. Height-to-anchor mapping covers Origin / Pelvis / Chest / Head.
    if (dolly::pick_height_to_anchor(0.10) != dolly::kPickAnchorOrigin ||
        dolly::pick_height_to_anchor(0.40) != dolly::kPickAnchorPelvis ||
        dolly::pick_height_to_anchor(0.65) != dolly::kPickAnchorChest ||
        dolly::pick_height_to_anchor(0.90) != dolly::kPickAnchorHead)
        return fail("Height-to-anchor mapping mismatch");

    // 2. Ray-capsule nearest hit selects closer hero & derives head anchor.
    dolly::PickCandidate cands[2]{};
    cands[0].kind = dolly::PickTargetKind::ReplayHero;
    cands[0].uid = dolly::kPickReplayUidBit | 3u;
    cands[0].handle = 100u;
    cands[0].entity_index = 3u;
    cands[0].model = 0xABCDull;
    cands[0].capsule_bottom[0] = 200.0;
    cands[0].capsule_bottom[2] = 0.0;
    cands[0].capsule_top[0] = 200.0;
    cands[0].capsule_top[2] = 78.0;
    cands[0].radius = 22.0;
    std::snprintf(cands[0].label, sizeof(cands[0].label), "Infernus");

    cands[1] = cands[0];
    cands[1].uid = dolly::kPickReplayUidBit | 7u;
    cands[1].handle = 200u;
    cands[1].entity_index = 7u;
    cands[1].capsule_bottom[0] = 400.0;
    cands[1].capsule_top[0] = 400.0;
    std::snprintf(cands[1].label, sizeof(cands[1].label), "Abrams");

    const double origin[3]{0.0, 0.0, 70.0};
    const double dir[3]{1.0, 0.0, 0.0};
    dolly::PickHit hit{};
    if (!dolly::pick_nearest_candidate(origin, dir, cands, 2, hit))
        return fail("Ray failed to intersect hero capsule");
    if (hit.entity_index != 3u || hit.anchor != dolly::kPickAnchorHead)
        return fail("Expected nearer hero (slot 3) at Head anchor");

    // 3. World surface fallback builds valid WorldSurface hit.
    const float surf[3]{500.0f, 0.0f, 70.0f};
    dolly::PickHit surf_hit{};
    if (!dolly::pick_world_surface_hit(origin, surf, surf_hit) ||
        surf_hit.kind != dolly::PickTargetKind::WorldSurface ||
        std::fabs(surf_hit.distance - 500.0) > 1e-4)
        return fail("World surface fallback hit failed");

    // 4. Commit packing round-trips intent/kind/anchor/context/model/roster_seq.
    double val = 0.0;
    dolly::CameraPose pose{};
    if (!dolly::pack_pick_commit(dolly::PickIntent::DofFocusTarget, hit, 42u, 19u, val, pose))
        return fail("pack_pick_commit failed");
    const auto code = static_cast<std::uint32_t>(val);
    if ((code & 0xFFu) != static_cast<std::uint32_t>(dolly::PickIntent::DofFocusTarget) ||
        ((code >> 8) & 0xFu) != static_cast<std::uint32_t>(dolly::PickTargetKind::ReplayHero) ||
        ((code >> 12) & 0xFu) != dolly::kPickAnchorHead || ((code >> 16) & 0xFFFFu) != 42u)
        return fail("pack_pick_commit bitfield mismatch");
    if (pose[6] != 19.0)
        return fail("pack_pick_commit roster sequence mismatch");

    // 5. Session begin/cancel resets cleanly.
    dolly::ViewportPickSession sess{};
    sess.begin(dolly::PickIntent::FollowHero, dolly::kPickReplayHeroes, 0u, 7u);
    if (!sess.active() || sess.roster_sequence != 7u)
        return fail("ViewportPickSession::begin failed");
    sess.cancel();
    if (sess.active() || sess.roster_sequence != 0u)
        return fail("ViewportPickSession::cancel failed");

    std::cout << "viewport_pick_tests OK\n";
    return 0;
}
