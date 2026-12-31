#include "dolly_replay_lift.hpp"

#include <cmath>
#include <cstdio>
#include <string>

namespace {

using namespace dolly::replay_lift;
namespace rig = dolly::rig;

bool check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

rig::Skeleton make_test_skeleton() {
    rig::Skeleton s;
    s.names = {"root_motion", "pelvis", "spine_01", "arm_upper_L", "arm_lower_L"};
    s.parents = {-1, 0, 1, 2, 3};
    s.bind_local.resize(5);
    s.bind_local[0].position[2] = 0.0f;
    s.bind_local[1].position[2] = 36.0f;
    s.bind_local[2].position[2] = 10.0f;
    s.bind_local[3].position[1] = 12.0f;
    s.bind_local[4].position[1] = 14.0f;
    for (auto& b : s.bind_local) {
        b.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
        b.scale = 1.0f;
    }
    return s;
}

bool test_request_parsing() {
    ReplayLiftRequest req;
    const std::string text =
        "# comment\n"
        "id=42\n"
        "start_tick=1200\n"
        "end_tick=1400\n"
        "sample_hz=20\n"
        "max_heroes=6\n"
        "max_samples=90\n"
        "filter_mode=1\n"
        "selected_handle=777\n"
        "output_path=C:\\temp\\capture_42.dlylift\n";
    if (!check(parse_request_text(text, req), "parse valid request"))
        return false;
    if (!check(req.id == 42 && req.start_tick == 1200 && req.end_tick == 1400, "ticks/id"))
        return false;
    if (!check(req.sample_hz == 20 && req.max_heroes == 6 && req.max_samples == 90, "limits"))
        return false;
    if (!check(req.filter == HeroFilter::Selected && req.selected_handle == 777, "filter"))
        return false;
    if (!check(req.output_path == "C:\\temp\\capture_42.dlylift", "output path"))
        return false;

    ReplayLiftRequest bad;
    if (!check(!parse_request_text("start_tick=10\n", bad), "missing id/output rejected"))
        return false;
    return true;
}

bool test_raw_validation_and_pose_solving() {
    const auto skel = make_test_skeleton();
    HeroTrack track;
    track.handle = 101;
    track.entity_index = 4;
    track.model_path = "models/heroes_wip/abrams/abrams.vmdl";
    track.bone_names = skel.names;
    track.bone_source_indices = {0, 1, 2, 3, 4};

    // 31-sample animated span (matching L4-08 oracle threshold).
    constexpr int kSamples = 31;
    track.frames.resize(kSamples);
    track.frame_count = kSamples;
    for (int i = 0; i < kSamples; ++i) {
        auto& f = track.frames[i];
        f.tick = 1000 + i * 4;
        f.time_s = i / 15.0;
        f.origin[0] = 100.0f + float(i) * 4.0f;
        f.origin[1] = 20.0f;
        f.origin[2] = 0.0f;
        f.angles[1] = 45.0f + float(i) * 0.5f;
        f.bone_count = 5;
        f.transforms.resize(5);

        // Rotate arm_lower_L by 10..70 degrees pitch over the span.
        const float deg = 10.0f + float(i) * 2.0f;
        const float rad = deg * 3.14159265358979323846f / 180.0f;
        const float half = rad * 0.5f;
        const rig::Quat q_arm = {0.0f, std::sin(half), 0.0f, std::cos(half)};

        for (int b = 0; b < 5; ++b) {
            f.transforms[b].pos[0] = f.origin[0];
            f.transforms[b].pos[1] = f.origin[1] + (b == 4 ? float(i) * 0.5f : 0.0f);
            f.transforms[b].pos[2] = float(b) * 12.0f;
            f.transforms[b].scale = 1.0f;
            if (b == 4) {
                f.transforms[b].quat[0] = q_arm.x;
                f.transforms[b].quat[1] = q_arm.y;
                f.transforms[b].quat[2] = q_arm.z;
                f.transforms[b].quat[3] = q_arm.w;
            } else {
                f.transforms[b].quat[0] = 0.0f;
                f.transforms[b].quat[1] = 0.0f;
                f.transforms[b].quat[2] = 0.0f;
                f.transforms[b].quat[3] = 1.0f;
            }
        }
    }

    const auto stats = validate_hero_raw_bones(track);
    if (!check(stats.total_samples == 31, "31 total samples"))
        return false;
    if (!check(stats.finite_samples == 31, "all 31 finite"))
        return false;
    if (!check(stats.unit_quat_samples == 31, "all 31 unit quats"))
        return false;
    if (!check(stats.non_zero_motion_samples == 30, "30 non-zero motion steps"))
        return false;
    if (!check(stats.max_root_motion_u > 3.5, "root motion > 3.5u"))
        return false;
    if (!check(stats.max_bone_motion_u > 3.5, "bone motion > 3.5u"))
        return false;

    solve_track_poses(skel, track, 64, 1.0f);
    const std::uint32_t arm_key = rig::bone_key("arm_lower_L");
    const std::uint32_t root_key = rig::bone_key("root_motion");
    if (!check(!track.frames[15].pose_bones.empty(), "solved pose overrides non-empty"))
        return false;
    bool found_arm = false;
    bool found_root = false;
    for (const auto& ov : track.frames[15].pose_bones) {
        if (ov.key == arm_key) {
            found_arm = true;
            // Frame 15 -> 10 + 30 = 40 deg pitch.
            if (!check(std::fabs(ov.angles.pitch - 40.0f) < 0.5f, "arm pitch matches 40 deg"))
                return false;
        }
        if (ov.key == root_key)
            found_root = true;
    }
    if (!check(found_arm, "arm_lower_L override present"))
        return false;
    if (!check(!found_root, "root_motion skipped (owned by Move track)"))
        return false;

    ReplayLiftCapture cap;
    cap.request.id = 99;
    cap.request.start_tick = 1000;
    cap.request.end_tick = 1120;
    cap.request.sample_hz = 15;
    cap.demo_name = "replays/129326179.dem";
    cap.tick_rate = 64.0;
    cap.camera.valid = true;
    cap.camera.position[0] = 50.0;
    cap.camera.fov = 90.0;
    cap.heroes.push_back(std::move(track));

    const std::string json = serialize_lift_json(cap);
    if (!check(json.find("\"version\":2") != std::string::npos, "json version"))
        return false;
    if (!check(json.find("\"request_id\":99") != std::string::npos, "json request_id"))
        return false;
    if (!check(json.find("\"non_zero_motion_samples\":30") != std::string::npos, "json motion"))
        return false;
    if (!check(json.find("\"pose_bones\":{") != std::string::npos, "json pose_bones"))
        return false;
    if (!check(json.find("\"scene_entities\":[") != std::string::npos, "json scene_entities"))
        return false;
    return true;
}

bool test_scene_entity_classification_and_serialization() {
    std::string kind;
    int prio = 0;

    if (!check(classify_scene_entity("npc_boss_tier1",
                                     "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl",
                                     kind, prio) &&
                   kind == "guardian" && prio == 1,
               "guardian classified priority 1"))
        return false;
    if (!check(classify_scene_entity("npc_boss_tier2",
                                     "models/npc/boss_tier_02_sun_walker_v2/boss_tier_02_sun_walker.vmdl",
                                     kind, prio) &&
                   kind == "walker" && prio == 1,
               "walker classified priority 1"))
        return false;
    if (!check(classify_scene_entity("npc_boss_tier3",
                                     "models/npc/patron_amber/patron_amber.vmdl", kind, prio) &&
                   kind == "patron" && prio == 1,
               "patron classified priority 1"))
        return false;
    if (!check(classify_scene_entity("npc_trooper",
                                     "models/npc_units/troopers/amber_trooper_01/amber_trooper_01.vmdl",
                                     kind, prio) &&
                   kind == "trooper" && prio == 2,
               "trooper classified priority 2"))
        return false;
    if (!check(classify_scene_entity("citadel_breakable_prop",
                                     "models/props_gameplay/gold_crate.vmdl", kind, prio) &&
                   kind == "breakable" && prio == 3,
               "breakable crate classified priority 3"))
        return false;
    if (!check(!classify_scene_entity("player", "models/heroes_wip/abrams/abrams.vmdl", kind, prio),
               "player pawn rejected from scene_entities"))
        return false;
    if (!check(!classify_scene_entity("prop_dynamic", "models/dev/skybox.vmdl", kind, prio),
               "skybox helper rejected"))
        return false;

    ReplayLiftRequest req;
    const std::string txt =
        "id=555\nstart_tick=10\nend_tick=90\ninclude_scene_entities=1\n"
        "max_scene_entities=18\nscene_radius=3200\noutput_path=C:/tmp/out.dlylift\n";
    if (!check(parse_request_text(txt, req) && req.include_scene_entities &&
                   req.max_scene_entities == 18 && std::fabs(req.scene_radius - 3200.0f) < 1.0f,
               "scene entity request fields parsed"))
        return false;

    ReplayLiftCapture cap;
    cap.request = req;
    SceneEntityTrack guard;
    guard.handle = 301;
    guard.entity_index = 301;
    guard.kind = "guardian";
    guard.designer_name = "npc_boss_tier1";
    guard.model_path = "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl";
    guard.priority = 1;
    guard.has_skeleton = true;
    HeroBoneFrame f;
    f.tick = 10;
    f.time_s = 1.0;
    f.origin[0] = 400.0f;
    f.origin[1] = 200.0f;
    f.origin[2] = 384.0f;
    f.angles[1] = 180.0f;
    guard.frames.push_back(f);
    guard.frame_count = 1;
    cap.scene_entities.push_back(std::move(guard));

    const std::string json = serialize_lift_json(cap);
    if (!check(json.find("\"kind\":\"guardian\"") != std::string::npos, "guardian serialized"))
        return false;
    if (!check(json.find("\"designer_name\":\"npc_boss_tier1\"") != std::string::npos,
               "designer_name serialized"))
        return false;
    return true;
}

bool test_root_rotation_and_pelvis_crouch_offset() {
    const auto skel = make_test_skeleton();
    HeroTrack track;
    track.handle = 202;
    track.entity_index = 5;
    track.model_path = "models/heroes_wip/abrams/abrams.vmdl";
    track.bone_names = skel.names;
    track.bone_source_indices = {0, 1, 2, 3, 4};
    track.frames.resize(1);
    track.frame_count = 1;
    auto& f = track.frames[0];
    f.tick = 100;
    f.time_s = 0.5;
    f.bone_count = 5;
    f.transforms.resize(5);

    // Rotate root_motion by 20 deg pitch and drop pelvis 18 HU (crouch/slide).
    const float rad = 20.0f * 3.14159265358979323846f / 180.0f;
    const float sy = std::sin(rad * 0.5f);
    const float cy = std::cos(rad * 0.5f);
    for (int b = 0; b < 5; ++b) {
        f.transforms[b].scale = 1.0f;
        f.transforms[b].quat[0] = 0.0f;
        f.transforms[b].quat[1] = sy;
        f.transforms[b].quat[2] = 0.0f;
        f.transforms[b].quat[3] = cy;
    }
    // Bind pelvis is at (0, 0, 36); rotated by +20 deg pitch around Y -> (36*sin20, 0, 36*cos20).
    // Apply an additional -18 HU vertical crouch drop from the rotated reference position.
    f.transforms[1].pos[0] = 36.0f * std::sin(rad);
    f.transforms[1].pos[1] = 0.0f;
    f.transforms[1].pos[2] = 36.0f * std::cos(rad) - 18.0f;

    solve_track_poses(skel, track, 256, 0.25f);
    const std::uint32_t root_key = rig::bone_key("root_motion");
    bool found_root = false;
    for (const auto& ov : f.pose_bones) {
        if (ov.key == root_key) {
            found_root = true;
            if (!check(std::fabs(ov.angles.pitch - 20.0f) < 0.5f, "root pitch 20 deg solved"))
                return false;
        }
    }
    if (!check(found_root, "non-zero root bone rotation preserved"))
        return false;
    if (!check(f.has_root && std::fabs(f.root_pos[2] + 18.0f) < 0.25f,
               "pelvis crouch root_pos -18 HU solved"))
        return false;
    return true;
}

bool test_parse_target_pid() {
    if (!check(parse_target_pid("") == 0u, "empty payload returns target_pid 0"))
        return false;
    if (!check(parse_target_pid("id=1\noutput_path=C:\\a.dlylift\n") == 0u,
               "absent target_pid returns 0"))
        return false;
    if (!check(parse_target_pid("id=1\ntarget_pid=12345\noutput_path=C:\\a.dlylift\n") == 12345u,
               "valid target_pid parsed"))
        return false;
    if (!check(parse_target_pid("  TARGET_PID = 4294967295 \r\n") == 0xFFFFFFFFu,
               "case-insensitive target_pid with whitespace and max uint32"))
        return false;
    if (!check(parse_target_pid("# target_pid=999\nid=2\n") == 0u,
               "commented target_pid ignored"))
        return false;
    if (!check(parse_target_pid("# target_pid=111\ntarget_pid=222\n") == 222u,
               "commented target_pid skipped in favor of real line"))
        return false;
    if (!check(parse_target_pid("target_pid=\n") == 0u, "empty target_pid rejected"))
        return false;
    if (!check(parse_target_pid("target_pid=-42\n") == 0u, "negative target_pid rejected"))
        return false;
    if (!check(parse_target_pid("target_pid=12abc\n") == 0u, "alphanumeric target_pid rejected"))
        return false;
    if (!check(parse_target_pid("target_pid=4294967296\n") == 0u,
               "overflowing uint32 target_pid rejected"))
        return false;
    return true;
}

}  // namespace

int main() {
    if (!test_request_parsing())
        return 1;
    if (!test_raw_validation_and_pose_solving())
        return 1;
    if (!test_scene_entity_classification_and_serialization())
        return 1;
    if (!test_root_rotation_and_pelvis_crouch_offset())
        return 1;
    if (!test_parse_target_pid())
        return 1;
    std::printf("replay_lift_tests: OK\n");
    return 0;
}
