// CTest for Drop 2 C3-4 DLYKFD01 Clean Kill-Feed & Projectile Follow wire contract.

#include "dolly_killfeed_wire.hpp"
#include "dolly_proj_follow_runtime.hpp"
#include "dolly_proj_follow_wire.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

}  // namespace

int main() {
    killfeed_wire::Wire w{};
    std::memcpy(w.magic, killfeed_wire::kMagic, 8);
    w.sequence = 4;
    w.abi = killfeed_wire::kAbi;
    w.flags = killfeed_wire::kFlagEnabled | killfeed_wire::kFlagShowPortraits |
              killfeed_wire::kFlagTeamColors | killfeed_wire::kFlagProjectileFollow |
              killfeed_wire::kFlagTruePovActive;
    w.target_player = 7;
    w.filter_mode = killfeed_wire::kFilterFollowedHero;
    w.target_team = killfeed_wire::kTeamAmber;
    w.corner = killfeed_wire::kCornerBottomLeft;
    w.max_rows = 6;
    w.duration_s = 7.0f;
    w.fade_s = 0.75f;
    w.scale = 1.2f;
    w.proj_behind = 160.0f;
    w.proj_height = 45.0f;
    w.proj_return_s = 0.8f;
    w.proj_target = 1024;
    w.player_teams[0] = killfeed_wire::kTeamAmber;
    w.player_teams[1] = killfeed_wire::kTeamSapphire;
    w.followed_userid = 7;
    w.followed_team = killfeed_wire::kTeamAmber;

    const auto dec = killfeed_wire::decode(w);
    require(dec.has_value(), "Valid DLYKFD01 failed decode");
    require(dec->enabled() && dec->show_portraits() && dec->team_colors(), "Flags mismatch");
    require(dec->projectile_follow() && dec->true_pov_active(), "Projectile/POV flags mismatch");
    require(dec->filter_mode == killfeed_wire::kFilterFollowedHero, "Filter mode mismatch");
    require(dec->corner == killfeed_wire::kCornerBottomLeft, "Corner mismatch");
    require(dec->max_rows == 6, "Max rows mismatch");
    require(dec->player_teams[0] == 2 && dec->player_teams[1] == 3, "player_teams mismatch");
    require(dec->followed_userid == 7 && dec->followed_team == 2, "followed hero mismatch");

    // Odd seqlock rejected.
    w.sequence = 5;
    require(!killfeed_wire::decode(w).has_value(), "Odd seqlock must be rejected");
    w.sequence = 4;

    // Invalid filter rejected.
    w.filter_mode = 99;
    require(!killfeed_wire::decode(w).has_value(), "Out-of-range filter_mode must be rejected");
    w.filter_mode = killfeed_wire::kFilterAll;

    // Unknown flag bits rejected.
    w.flags = 0x1000u;
    require(!killfeed_wire::decode(w).has_value(), "Unknown flag bits must be rejected");
    w.flags = killfeed_wire::kFlagEnabled;

    // NaN float rejected.
    w.duration_s = std::nanf("");
    require(!killfeed_wire::decode(w).has_value(), "NaN float must be rejected");

    // Track A: DLYPRJ02 v3 wire round-trip + owner filtering + framing angles + sub-frame dt.
    {
        namespace pfw = dolly::proj_follow_wire;
        namespace pfr = dolly::proj_follow_runtime;
        pfw::Wire pw{};
        std::memcpy(pw.magic, pfw::kMagic, 8);
        pw.sequence = 6;
        pw.abi = pfw::kAbi;
        pw.flags = pfw::kFlagParticleFallback | pfw::kFlagAllowOtherOwners;
        pw.slot_mask = pfw::kSlot1 | pfw::kSlot4;
        pw.blend_in_s = 0.25f;
        pw.blend_out_s = 0.35f;
        pw.hold_s = 0.6f;
        pw.aiming_fov = 65.0f;
        pw.aiming_blend_s = 0.15f;
        pw.aiming_hold_s = 0.10f;
        pw.side_offset = 90.0f;
        pw.camera_angle = pfw::kAngleSide;
        pw.owner_entity_offset = 0x528u;
        pw.pawn_controller_offset = 0x10B0u;

        pfw::Config pdec{};
        require(pfw::decode(pw, pdec), "Valid DLYPRJ02 v3 wire failed decode");
        require(pdec.allow_other_owners, "allow_other_owners flag mismatch");
        require(pdec.camera_angle == pfw::kAngleSide, "camera_angle mismatch");
        require(std::fabs(pdec.side_offset - 90.0f) < 1e-4f, "side_offset mismatch");
        require(pdec.owner_entity_offset == 0x528u && pdec.pawn_controller_offset == 0x10B0u,
                "owner/controller offsets mismatch");

        // Owner filtering: default (allow_other_owners == false) rejects other hero's projectile.
        pfw::Config cfg_strict = pdec;
        cfg_strict.allow_other_owners = false;
        pfr::ProjectileFollowV2State st{};
        pfr::CameraFrame hero_cam{};
        hero_cam.pos[0] = 0.0f;
        hero_cam.pos[1] = 0.0f;
        hero_cam.pos[2] = 64.0f;
        hero_cam.fov = 90.0f;
        const float hero_origin[3]{0.0f, 0.0f, 64.0f};

        pfr::ProjectileCandidate enemy_cand{};
        enemy_cand.entity_index = 412;
        enemy_cand.handle = 0x1001u;
        enemy_cand.ability_slot = 1;
        enemy_cand.owner_known = true;
        enemy_cand.owned_by_hero = false;
        enemy_cand.origin[0] = 200.0f;
        enemy_cand.origin[1] = 0.0f;
        enemy_cand.origin[2] = 100.0f;
        enemy_cand.velocity[0] = 1000.0f;
        enemy_cand.has_velocity = true;

        const auto r1 = st.step(cfg_strict, hero_cam, hero_origin, 140.0f, 40.0f, true, 0u,
                                1.0f / 960.0f, false, false, nullptr, nullptr, &enemy_cand, 1);
        require(r1.phase == pfr::FollowPhase::Idle,
                "Other hero projectile must be rejected when Followed hero only is active");
        require(r1.blocked_by_owner, "blocked_by_owner telemetry flag must be set");

        // Followed hero's own projectile locks on cleanly and advances smoothly at 960 Hz sub-frame dt.
        pfr::ProjectileCandidate hero_cand = enemy_cand;
        hero_cand.entity_index = 413;
        hero_cand.handle = 0x2002u;
        hero_cand.owned_by_hero = true;
        const auto r2 = st.step(cfg_strict, hero_cam, hero_origin, 140.0f, 40.0f, true, 0u,
                                1.0f / 960.0f, false, false, nullptr, nullptr, &hero_cand, 1);
        require(r2.phase == pfr::FollowPhase::BlendIn && r2.override_camera,
                "Hero-owned projectile must enter BlendIn");
        const float next_pos[3]{201.0f, 0.0f, 100.0f};
        const float next_ang[3]{0.0f, 0.0f, 0.0f};
        const auto r3 = st.step(cfg_strict, hero_cam, hero_origin, 140.0f, 40.0f, true, 0u,
                                1.0f / 960.0f, false, true, next_pos, next_ang, &hero_cand, 1);
        require(r3.blend_weight > r2.blend_weight,
                "Sub-frame 960 Hz dt must advance blend weight monotonically");

        // Framing angles: Behind vs Side vs Front place camera in distinct expected quadrants.
        const float ppos[3]{0.0f, 0.0f, 100.0f};
        const float pvel[3]{800.0f, 0.0f, 0.0f};
        const float pang[3]{0.0f, 0.0f, 0.0f};
        const auto cam_chase =
            pfr::compute_chase_camera(ppos, pvel, pang, 140.0f, 40.0f, 90.0f, 0.0f, pfw::kAngleChase);
        const auto cam_front =
            pfr::compute_chase_camera(ppos, pvel, pang, 140.0f, 40.0f, 90.0f, 0.0f, pfw::kAngleFront);
        const auto cam_side =
            pfr::compute_chase_camera(ppos, pvel, pang, 140.0f, 40.0f, 90.0f, 110.0f, pfw::kAngleSide);
        require(cam_chase.pos[0] < -50.0f, "Chase camera must sit behind projectile velocity");
        require(cam_front.pos[0] > 50.0f, "Front camera must sit ahead of projectile velocity");
        require(std::fabs(cam_side.pos[1]) > 80.0f, "Side camera must offset laterally");
    }

    std::puts("killfeed_wire_tests: PASSED");
    return 0;
}
