// CTest for Drop 2 C3-1 Light Mounts, Orbit, Chase seek/teleport reset, Lock-On,
// and DLYLGT02 wire decoding.

#include "dolly_fog_volume.hpp"
#include "dolly_light_mount.hpp"
#include "dolly_light_mount_wire.hpp"
#include "dolly_scene_sandbox.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

dolly::scene_sandbox::Item make_light(std::uint32_t uid) {
    dolly::scene_sandbox::Item item{};
    item.uid = uid;
    item.is_light = true;
    item.flags = dolly::scene_sandbox::kRowVisible | dolly::scene_sandbox::kRowLight;
    item.light_type = dolly::scene_sandbox::kWireSpot;
    item.position[0] = 10.0f;
    item.position[1] = 20.0f;
    item.position[2] = 30.0f;
    item.intensity = 2.0f;
    item.radius = 500.0f;
    item.outer_cone = 40.0f;
    item.inner_cone = 20.0f;
    return item;
}

void test_wire_apply_and_reject() {
    dolly::scene_sandbox::Config cfg{};
    cfg.items[cfg.count++] = make_light(42);
    cfg.items[cfg.count++] = make_light(99);

    light_mount_wire::Block blk{};
    std::memcpy(blk.header.magic, light_mount_wire::kMagic, 8);
    blk.header.sequence = 2;
    blk.header.abi = light_mount_wire::kAbi;
    blk.header.count = 2;

    auto& r0 = blk.rows[0];
    r0.uid = 42;
    r0.mount_mode = light_mount_wire::kMountOrbit;
    r0.lock_on_mode = light_mount_wire::kLockTarget;
    r0.mount_anchor = light_mount_wire::kAnchorHead;
    r0.lock_anchor = light_mount_wire::kAnchorChest;
    r0.isolation_mode = light_mount_wire::kIsoSpecificHero;
    r0.haze_flags = light_mount_wire::kHazeFlagEnabled;
    r0.mount_target_uid = 7;
    r0.lock_target_uid = 7;
    r0.isolation_target_uid = light_mount_wire::kReplayUidBit | 12u;
    r0.offset[0] = 120.0f;
    r0.offset[1] = 45.0f;
    r0.offset[2] = 60.0f;
    r0.orbit_speed_deg = 90.0f;
    r0.lag_seconds = 0.25f;
    r0.haze_intensity = 1.2f;
    r0.haze_scatter_g = 0.6f;
    r0.haze_falloff = 1.4f;

    // Row 1 has invalid mount_mode — must be skipped without breaking row 0.
    auto& r1 = blk.rows[1];
    r1.uid = 99;
    r1.mount_mode = 99;

    require(dolly::light_mount::apply_wire_block(blk, cfg), "Valid DLYLGT02 block rejected");
    const auto& it0 = cfg.items[0];
    require(it0.mount_mode == light_mount_wire::kMountOrbit, "Orbit mount not applied");
    require(it0.lock_on_mode == light_mount_wire::kLockTarget, "Lock-on mode not applied");
    require(it0.hero_isolation(), "Hero isolation flag not set");
    require(it0.beam_haze(), "Beam haze flag not set");
    require(it0.isolation_target_uid == (light_mount_wire::kReplayUidBit | 12u),
            "Replay isolation uid lost");
    require(!dolly::scene_sandbox::spawnable(it0),
            "Hero-isolation light must NOT spawn an engine CSceneLightObject");
    require(cfg.items[1].mount_mode == light_mount_wire::kMountWorld,
            "Invalid row should have been ignored");

    // Odd seqlock rejected.
    blk.header.sequence = 3;
    require(!dolly::light_mount::apply_wire_block(blk, cfg), "Odd sequence must be rejected");
}

void test_camera_mounted_orbit_chase_and_lockon() {
    dolly::scene_sandbox::Config cfg{};
    // Light 1: Camera mount
    auto cam_l = make_light(1);
    cam_l.mount_mode = light_mount_wire::kMountCamera;
    cam_l.mount_offset[0] = 50.0f;  // forward
    cam_l.mount_offset[1] = 20.0f;  // right
    cam_l.mount_offset[2] = 10.0f;  // up
    cfg.items[cfg.count++] = cam_l;

    // Light 2: Orbit around hero uid=10 + Lock-On to hero uid=10
    auto orb_l = make_light(2);
    orb_l.mount_mode = light_mount_wire::kMountOrbit;
    orb_l.mount_target_uid = 10;
    orb_l.mount_anchor = light_mount_wire::kAnchorOrigin;
    orb_l.mount_offset[0] = 100.0f;  // radius
    orb_l.mount_offset[1] = 0.0f;    // start azimuth 0 deg
    orb_l.mount_offset[2] = 50.0f;   // height
    orb_l.orbit_speed_deg = 90.0f;   // 90 deg/sec -> at t=1s, az=90 deg (+Y)
    orb_l.lock_on_mode = light_mount_wire::kLockTarget;
    orb_l.lock_target_uid = 10;
    orb_l.lock_anchor = light_mount_wire::kAnchorOrigin;
    cfg.items[cfg.count++] = orb_l;

    // Light 3: Chase hero uid=10 with lag=0.5s, testing teleport snap (>250u)
    auto chase_l = make_light(3);
    chase_l.mount_mode = light_mount_wire::kMountChase;
    chase_l.mount_target_uid = 10;
    chase_l.mount_anchor = light_mount_wire::kAnchorOrigin;
    chase_l.mount_offset[0] = -100.0f;
    chase_l.mount_lag = 0.5f;
    cfg.items[cfg.count++] = chase_l;

    dolly::light_mount::TargetPose target{};
    target.uid = 10;
    target.origin[0] = 500.0f;
    target.origin[1] = 200.0f;
    target.origin[2] = 0.0f;
    target.yaw_deg = 0.0f;

    double cam_pos[3]{100.0, 0.0, 50.0};
    double cam_ang[3]{0.0, 0.0, 0.0};  // facing +X, right = -Y, up = +Z
    dolly::light_mount::ChaseState states[8]{};

    require(dolly::light_mount::resolve_light_mounts(cfg, &target, 1, cam_pos, cam_ang, 1.0,
                                                     0.016f, states, 8, false),
            "Dynamic mounts did not update");

    // Camera mount: (100+50, 0-20, 50+10) = (150, -20, 60)
    require(near(cfg.items[0].position[0], 150.0f) && near(cfg.items[0].position[1], -20.0f) &&
                near(cfg.items[0].position[2], 60.0f),
            "Camera mount offset mismatch");

    // Orbit at t=1s, speed=90 deg/s -> angle=90 deg -> (500, 200+100, 50) = (500, 300, 50)
    require(near(cfg.items[1].position[0], 500.0f, 0.05f) &&
                near(cfg.items[1].position[1], 300.0f, 0.05f) &&
                near(cfg.items[1].position[2], 50.0f, 0.05f),
            "Orbit position at t=1s mismatch");
    // Aiming from (500, 300, 50) to (500, 200, 0) -> yaw = -90, pitch > 0 (downward)
    require(near(cfg.items[1].angles[1], -90.0f, 0.1f) && cfg.items[1].angles[0] > 20.0f,
            "Lock-on aim angles incorrect");

    // Chase first frame snaps cleanly to desired (400, 200, 0).
    require(near(cfg.items[2].position[0], 400.0f), "Initial chase snap mismatch");

    // Small hero movement -> chase lags behind smoothly.
    target.origin[0] = 550.0f;
    dolly::light_mount::resolve_light_mounts(cfg, &target, 1, cam_pos, cam_ang, 1.016, 0.016f,
                                             states, 8, false);
    require(cfg.items[2].position[0] > 400.0f && cfg.items[2].position[0] < 450.0f,
            "Chase spring did not lag smoothly");

    // Large teleport (>250u) -> snaps cleanly without rubber-banding.
    target.origin[0] = 2000.0f;
    dolly::light_mount::resolve_light_mounts(cfg, &target, 1, cam_pos, cam_ang, 1.032, 0.016f,
                                             states, 8, false);
    require(near(cfg.items[2].position[0], 1900.0f),
            "Chase did not snap on >250u target teleport");

    // Beam haze scatter collector still emits spotlights with haze even with fog disabled.
    cfg.items[0].haze_flags = light_mount_wire::kHazeFlagEnabled;
    cfg.items[0].haze_intensity = 0.8f;
    dolly::fog::StageLightScatter scatter[4]{};
    const auto sc_count = dolly::scene_sandbox::collect_fog_scatter_lights(cfg, scatter, 4);
    require(sc_count >= 1 && scatter[0].beam_haze && near(scatter[0].beam_haze_intensity, 0.8f),
            "Spotlight beam haze scatter metadata missing");
}

}  // namespace

int main() {
    test_wire_apply_and_reject();
    test_camera_mounted_orbit_chase_and_lockon();
    std::puts("light_mount_tests: PASSED");
    return 0;
}
