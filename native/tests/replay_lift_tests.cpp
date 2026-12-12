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
    if (!check(json.find("\"version\":1") != std::string::npos, "json version"))
        return false;
    if (!check(json.find("\"request_id\":99") != std::string::npos, "json request_id"))
        return false;
    if (!check(json.find("\"non_zero_motion_samples\":30") != std::string::npos, "json motion"))
        return false;
    if (!check(json.find("\"pose_bones\":{") != std::string::npos, "json pose_bones"))
        return false;
    return true;
}

}  // namespace

int main() {
    if (!test_request_parsing())
        return 1;
    if (!test_raw_validation_and_pose_solving())
        return 1;
    std::printf("replay_lift_tests: OK\n");
    return 0;
}
