// Animation timeline (DLYANM01) decode, action validation and evaluator
// checks, plus a live Abrams clip crossfade from the installed game.
#include "dolly_anim_timeline.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace dolly;
using anim::Easing;

int gChecks = 0;
void require(bool condition, const std::string& message) {
    ++gChecks;
    if (!condition)
        throw std::runtime_error(message);
}
bool near(double a, double b, double tolerance = 1e-4) {
    return std::abs(a - b) <= tolerance;
}

std::unique_ptr<anim::WireBlock> empty_block(float duration = 10.0f) {
    auto block = std::make_unique<anim::WireBlock>();
    std::memset(block.get(), 0, sizeof(anim::WireBlock));
    std::memcpy(block->header.magic, anim::kWireMagic, sizeof(anim::kWireMagic));
    block->header.sequence = 2;
    block->header.abi = anim::kWireAbi;
    block->header.flags = anim::kFlagLoop;
    block->header.duration = duration;
    return block;
}

void add_strip(anim::WireBlock& block, std::uint32_t uid, std::uint32_t clip, float start,
               float length, float trim = 0.0f, float speed = 1.0f,
               std::uint32_t flags = anim::kStripLoop | anim::kStripInPlace) {
    auto& row = block.strips[block.header.strip_count++];
    row = {uid, clip, flags, start, length, trim, speed};
}

void add_pose(anim::WireBlock& block, std::uint32_t uid, float time, Easing easing,
              std::vector<anim::WirePoseRow> rows) {
    auto& key = block.poses[block.header.pose_count++];
    key = {uid, std::uint32_t(easing), block.header.row_count, std::uint32_t(rows.size()), time};
    for (const auto& row : rows)
        block.rows[block.header.row_count++] = row;
}

void add_move(anim::WireBlock& block, std::uint32_t uid, float time, Easing easing,
              const float position[3], const float angles[3], float scale = 1.0f,
              bool light = false, float intensity = 1.0f, const float* color = nullptr) {
    auto& key = block.moves[block.header.move_count++];
    std::memset(&key, 0, sizeof(key));
    key.uid = uid;
    key.easing = std::uint32_t(easing);
    key.flags = light ? anim::kMoveLight : 0u;
    key.time = time;
    for (int axis = 0; axis < 3; ++axis) {
        key.position[axis] = position[axis];
        key.angles[axis] = angles[axis];
        key.color[axis] = color ? color[axis] : 1.0f;
    }
    key.scale = scale;
    key.intensity = intensity;
}

anim::WirePoseRow control_row(rig::Control control, float degrees) {
    return {std::uint32_t(control), {degrees, 0.0f, 0.0f}};
}
constexpr std::uint32_t kBone42 = 42u | rig::kBoneKeyBit, kBone11 = 11u | rig::kBoneKeyBit,
                        kBone20 = 20u | rig::kBoneKeyBit;
anim::WirePoseRow bone_row(std::uint32_t bone_key, float pitch, float yaw, float roll) {
    return {bone_key, {pitch, yaw, roll}};
}

// ----- wire --------------------------------------------------------------------------

void test_layout() {
    require(sizeof(anim::WireBlock) == 52528, "DLYANM01 is 52,528 bytes");
    require(offsetof(anim::WireBlock, strips) == 48, "strips after the 48-byte header");
    require(offsetof(anim::WireBlock, poses) == 48 + 64 * 28, "pose keys after 64 strips");
    require(offsetof(anim::WireBlock, moves) == 48 + 64 * 28 + 128 * 20,
            "move keys after 128 pose keys");
    require(offsetof(anim::WireBlock, rows) == 48 + 64 * 28 + 128 * 20 + 256 * 60,
            "pose rows after 256 move keys");
}

void test_round_trip() {
    auto block = empty_block(12.5f);
    block->header.playhead = 3.25f;
    add_strip(*block, 7, 0xABCDEF01u, 0.5f, 2.0f, 0.25f, 1.5f, anim::kStripLoop);
    add_pose(*block, 7, 1.0f, Easing::Linear,
             {control_row(rig::Control::HeadYaw, 30.0f), bone_row(kBone42, 10.0f, 0.0f, 0.0f)});
    const float position[3]{10, 20, 30}, angles[3]{0, 90, 0};
    const float color[3]{1.0f, 0.5f, 0.25f};
    add_move(*block, 9, 2.0f, Easing::Step, position, angles, 1.5f, true, 4.0f, color);
    anim::Timeline timeline;
    require(anim::decode(*block, timeline), "a valid block decodes");
    require(timeline.rejected == 0, "no rejected rows");
    require(timeline.duration == 12.5f && timeline.playhead == 3.25f && timeline.loop,
            "header fields");
    require(timeline.strips.size() == 1 && timeline.strips[0].clip_id == 0xABCDEF01u &&
                timeline.strips[0].loop && !timeline.strips[0].in_place &&
                timeline.strips[0].speed == 1.5f && timeline.strips[0].trim_in == 0.25f,
            "strip round trip");
    require(timeline.poses.size() == 1 && timeline.poses[0].easing == Easing::Linear &&
                timeline.poses[0].pose.controls[std::size_t(rig::Control::HeadYaw)] == 30.0f &&
                timeline.poses[0].pose.find(kBone42) != nullptr,
            "pose key round trip");
    require(timeline.moves.size() == 1 && timeline.moves[0].light &&
                timeline.moves[0].intensity == 4.0f && timeline.moves[0].color[1] == 0.5f &&
                timeline.moves[0].easing == Easing::Step,
            "move key round trip");
    require(timeline.active() && timeline.has_strips(7) && timeline.has_poses(7) &&
                timeline.has_moves(9) && !timeline.has_moves(7),
            "track queries");
}

void test_rejection() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    anim::Timeline out;
    {
        auto block = empty_block();
        block->header.magic[7] = '2';
        require(!anim::decode(*block, out), "bad magic rejects");
    }
    {
        auto block = empty_block();
        block->header.sequence = 3;
        require(!anim::decode(*block, out), "odd sequence rejects");
    }
    {
        auto block = empty_block();
        block->header.abi = 2;
        require(!anim::decode(*block, out), "unknown ABI rejects");
    }
    for (float duration : {0.5f, 300.5f, nan, inf}) {
        auto block = empty_block(duration);
        require(!anim::decode(*block, out), "duration out of range rejects");
    }
    {
        auto block = empty_block();
        block->header.playhead = 11.0f;
        require(!anim::decode(*block, out), "a playhead past the duration rejects");
    }
    {
        auto block = empty_block();
        block->header.strip_count = anim::kMaxStrips + 1;
        require(!anim::decode(*block, out), "strip overflow rejects");
        block->header.strip_count = 0;
        block->header.row_count = anim::kMaxPoseRows + 1;
        require(!anim::decode(*block, out), "row overflow rejects");
        block->header.row_count = 0;
        block->header.flags = 2;
        require(!anim::decode(*block, out), "stray header flags reject");
    }
    {
        auto block = empty_block();
        add_strip(*block, 0, 5, 0, 1);         // zero uid
        add_strip(*block, 1, 0, 0, 1);         // zero clip
        add_strip(*block, 1, 5, nan, 1);       // NaN start
        add_strip(*block, 1, 5, 0, 0.01f);     // too short
        add_strip(*block, 1, 5, 0, 1, -1.0f);  // negative trim
        add_strip(*block, 1, 5, 0, 1, 0, 9.0f);  // speed out of range
        add_strip(*block, 1, 5, 0, 1, 0, 1, 8);  // stray flags
        add_strip(*block, 1, 5, 0, 1);         // good
        add_pose(*block, 1, 1.0f, Easing::Count, {control_row(rig::Control::HeadYaw, 1)});
        add_pose(*block, 1, inf, Easing::Smooth, {control_row(rig::Control::HeadYaw, 1)});
        // A preset row is not a pose key's business.
        add_pose(*block, 1, 1.0f, Easing::Smooth, {{rig::kPresetKey, {1, 0, 0}}});
        add_pose(*block, 1, 1.0f, Easing::Smooth, {control_row(rig::Control::HeadYaw, nan)});
        add_pose(*block, 1, 2.0f, Easing::Smooth, {control_row(rig::Control::HeadYaw, 5)});
        // A payload past the rows.
        block->poses[block->header.pose_count++] = {1, 1, 4000, 2, 3.0f};
        const float zero[3]{};
        const float far[3]{2.0e6f, 0, 0};
        add_move(*block, 2, 1.0f, Easing::Smooth, far, zero);
        add_move(*block, 2, 1.0f, Easing::Smooth, zero, zero, 0.0f);
        add_move(*block, 2, 1.0f, Easing::Smooth, zero, zero, 1.0f, true, -1.0f);
        const float hot[3]{2, 0, 0};
        add_move(*block, 2, 1.0f, Easing::Smooth, zero, zero, 1.0f, true, 1.0f, hot);
        add_move(*block, 2, 1.0f, Easing::Smooth, zero, zero);
        require(anim::decode(*block, out), "bad rows are skipped, not fatal");
        require(out.strips.size() == 1 && out.poses.size() == 1 && out.moves.size() == 1,
                "only the good rows survive");
        require(out.rejected == 7 + 5 + 4, "every bad row is counted");
    }
}

void test_actions() {
    double p[7]{};
    auto set = [&](std::initializer_list<double> values) {
        std::fill(p, p + 7, 0.0);
        int i = 0;
        for (double v : values)
            p[i++] = v;
    };
    set({0, 12});
    require(anim::valid_action(0, 0, p), "duration 12 s");
    set({0, 0.5});
    require(!anim::valid_action(0, 0, p), "duration below 1 s");
    set({0, 301});
    require(!anim::valid_action(0, 0, p), "duration above 300 s");
    set({1, 4.5});
    require(anim::valid_action(0, 0, p), "playhead");
    require(!anim::valid_action(0, 1, p), "timeline target must be 0");
    set({2, 1});
    require(anim::valid_action(0, 0, p), "loop on");
    set({2, 0.5});
    require(!anim::valid_action(0, 0, p), "loop must be 0 / 1");
    set({9});
    require(!anim::valid_action(0, 0, p), "unknown op");
    set({0, 123456, 1.0, 2.0, 1.0, 3});
    require(anim::valid_action(1, 3, p), "add clip");
    set({0, 0, 1.0, 2.0, 1.0, 3});
    require(!anim::valid_action(1, 3, p), "zero clip id");
    set({0, 1.5, 1.0, 2.0, 1.0, 3});
    require(!anim::valid_action(1, 3, p), "fractional clip id");
    set({0, 7, 1.0, 2.0, 1.0, 4});
    require(!anim::valid_action(1, 3, p), "stray strip flags");
    set({1, 1.0, 2.0, 0.5, 1.0, 1, 1});
    require(anim::valid_action(1, 3, p), "edit strip with merge");
    set({1, 1.0, 2.0, 0.5, 1.0, 1, 2});
    require(!anim::valid_action(1, 3, p), "merge must be 0 / 1");
    set({1, 1.0, 0.01, 0.5, 1.0, 1, 0});
    require(!anim::valid_action(1, 3, p), "strip too short");
    set({2});
    require(anim::valid_action(1, 63, p), "delete strip");
    require(!anim::valid_action(1, 256, p), "target out of range");
    require(!anim::valid_action(1, 2.5, p), "fractional target");
    require(!anim::valid_action(1, -1, p), "negative target");
    set({2, 1});
    require(!anim::valid_action(1, 0, p), "delete carries no values");
    for (unsigned kind : {2u, 3u}) {
        set({0, 2.0});
        require(anim::valid_action(kind, 5, p), "capture a key");
        set({0, 300.5});
        require(!anim::valid_action(kind, 5, p), "capture past 300 s");
        set({1, 2.0, 0, 0, 0, 0, 1});
        require(anim::valid_action(kind, 5, p), "retime with merge");
        set({2, 2});
        require(anim::valid_action(kind, 5, p), "Step easing");
        set({2, 3});
        require(!anim::valid_action(kind, 5, p), "unknown easing");
        set({3});
        require(anim::valid_action(kind, 5, p), "delete key");
    }
    set({0, 2.0});
    p[3] = std::numeric_limits<double>::quiet_NaN();
    require(!anim::valid_action(2, 0, p), "NaN anywhere rejects");
    require(!anim::valid_action(4, 0, p), "unknown action kind");
    require(!anim::valid_action(2, 0, nullptr), "no payload");
}

// ----- evaluator ------------------------------------------------------------------------

void test_easing_and_angles() {
    require(anim::ease(Easing::Linear, 0.25f) == 0.25f, "linear");
    require(near(anim::ease(Easing::Smooth, 0.25f), 0.15625), "smoothstep");
    require(anim::ease(Easing::Smooth, 0.5f) == 0.5f, "smoothstep middle");
    require(anim::ease(Easing::Step, 0.99f) == 0.0f && anim::ease(Easing::Step, 1.0f) == 1.0f,
            "step holds until the next key");
    require(anim::ease(Easing::Linear, std::numeric_limits<float>::quiet_NaN()) == 0.0f,
            "NaN eases to 0");
    require(near(anim::lerp_angle(170.0f, -170.0f, 0.5f), 180.0f), "170 -> -170 via 180");
    require(near(anim::lerp_angle(-170.0f, 170.0f, 0.5f), -180.0f), "-170 -> 170 via -180");
    require(near(anim::lerp_angle(10.0f, 350.0f, 0.5f), 0.0f), "10 -> 350 via 0");
    require(near(anim::lerp_angle(0.0f, 90.0f, 0.5f), 45.0f), "plain angle");
    require(near(anim::wrap_time(12.5, 10.0, true), 2.5), "loop wraps");
    require(near(anim::wrap_time(-0.5, 10.0, true), 9.5), "negative wraps");
    require(near(anim::wrap_time(12.5, 10.0, false), 10.0), "no loop clamps");
    require(anim::wrap_time(std::numeric_limits<double>::infinity(), 10.0, true) == 0.0,
            "non-finite time is 0");
}

void test_crossfade() {
    auto block = empty_block();
    add_strip(*block, 3, 100, 0.0f, 1.0f, 0.0f, 1.0f);   // 0 .. 1
    add_strip(*block, 3, 200, 0.6f, 2.0f, 0.5f, 2.0f);   // 0.6 .. 2.6 (overlap 0.6 .. 1)
    add_strip(*block, 4, 300, 0.0f, 5.0f);
    anim::Timeline timeline;
    require(anim::decode(*block, timeline), "crossfade block");
    anim::ClipLayer layers[2];
    require(anim::clip_layers(timeline, 3, 0.3, layers) == 1 && layers[0].strip->clip_id == 100 &&
                near(layers[0].clip_time, 0.3),
            "one strip before the overlap");
    require(anim::clip_layers(timeline, 3, 0.8, layers) == 2, "two strips across the overlap");
    require(layers[0].strip->clip_id == 100 && layers[1].strip->clip_id == 200,
            "earlier fades out, later fades in");
    require(near(layers[1].weight, 0.5) && near(layers[0].weight, 0.5), "half way at the middle");
    require(near(layers[1].clip_time, 0.5 + 0.2 * 2.0), "trim and speed in clip time");
    require(anim::clip_layers(timeline, 3, 0.65, layers) == 2 && layers[1].weight < 0.1f,
            "the fade starts near 0");
    require(anim::clip_layers(timeline, 3, 1.5, layers) == 1 && layers[0].strip->clip_id == 200,
            "the later strip after the overlap");
    require(anim::clip_layers(timeline, 3, 3.0, layers) == 0, "nothing after the last strip");
    const auto pairs = anim::overlaps(timeline);
    require(pairs.size() == 1 && pairs[0].a == 0 && pairs[0].b == 1 &&
                near(pairs[0].start, 0.6) && near(pairs[0].end, 1.0),
            "one overlap wedge");

    // Frames: positions lerp, rotations slerp.
    rig::BoneTransform a{}, b{}, out{};
    b.position[0] = 10.0f;
    b.rotation = rig::angles_quat({0.0f, 90.0f, 0.0f});
    require(anim::blend_frames(&a, &b, 1, 0.5f, &out), "blend frames");
    require(near(out.position[0], 5.0), "position lerps");
    const auto angles = rig::quat_angles(out.rotation);
    require(near(angles.yaw, 45.0, 1e-2), "rotation slerps to 45 degrees");
    // Opposite hemispheres take the short way.
    rig::Quat flipped = b.rotation;
    flipped = {-flipped.x, -flipped.y, -flipped.z, -flipped.w};
    const rig::Quat half = anim::slerp(a.rotation, flipped, 0.5f);
    require(near(std::abs(rig::quat_angles(half).yaw), 45.0, 1e-2), "slerp takes the short way");
}

void test_pose_slerp() {
    for (Easing easing : {Easing::Linear, Easing::Smooth, Easing::Step}) {
        auto block = empty_block();
        add_pose(*block, 5, 1.0f, easing,
                 {control_row(rig::Control::HeadYaw, 0.0f), bone_row(kBone11, 0.0f, 0.0f, 0.0f)});
        add_pose(*block, 5, 3.0f, Easing::Smooth,
                 {control_row(rig::Control::HeadYaw, 40.0f), bone_row(kBone11, 0.0f, 80.0f, 0.0f)});
        anim::Timeline timeline;
        require(anim::decode(*block, timeline), "pose block");
        rig::Pose pose;
        require(anim::evaluate_pose(timeline, 5, 0.0, pose) &&
                    pose.controls[std::size_t(rig::Control::HeadYaw)] == 0.0f,
                "held before the first key");
        require(anim::evaluate_pose(timeline, 5, 1.5, pose), "quarter way");
        const float quarter = anim::ease(easing, 0.25f);
        require(near(pose.controls[std::size_t(rig::Control::HeadYaw)], 40.0 * quarter, 1e-3),
                std::string("control eases ") + anim::kEasingLabels[std::size_t(easing)]);
        const auto* bone = pose.find(kBone11);
        if (easing == Easing::Step)
            require(bone == nullptr || near(bone->yaw, 0.0, 1e-2), "step holds the bone");
        else
            require(bone && near(bone->yaw, 80.0 * quarter, 0.05),
                    "bone slerps with the easing");
        require(anim::evaluate_pose(timeline, 5, 9.0, pose) &&
                    pose.controls[std::size_t(rig::Control::HeadYaw)] == 40.0f,
                "held after the last key");
        require(!anim::evaluate_pose(timeline, 6, 1.0, pose), "no keys for another uid");
    }
    // A bone only one side moves turns from rest; Look at camera steps.
    rig::Pose a, b;
    b.set_bone(kBone20, {30.0f, 0.0f, 0.0f});
    b.set_detail(rig::Detail::LookAt, 1);
    rig::Pose mid = anim::blend_pose(a, b, 0.4f);
    require(mid.find(kBone20) && near(mid.find(kBone20)->pitch, 12.0, 0.05), "one-sided bone from rest");
    require(!mid.looking(), "Look at camera holds before the middle");
    mid = anim::blend_pose(a, b, 0.6f);
    require(mid.looking(), "Look at camera steps at the middle");
    // A limb on in one key only steps at the middle; on in both, it lerps.
    a.ik.limbs[0].enabled = true;
    a.ik.limbs[0].target[0] = 10.0f;
    b.ik.limbs[1].enabled = true;
    rig::Pose both = b;
    both.ik.limbs[0].enabled = true;
    both.ik.limbs[0].target[0] = 30.0f;
    mid = anim::blend_pose(a, both, 0.5f);
    require(mid.ik.limbs[0].enabled && near(mid.ik.limbs[0].target[0], 20.0),
            "an IK target lerps");
    require(anim::blend_pose(a, b, 0.4f).ik.limbs[0].enabled &&
                !anim::blend_pose(a, b, 0.6f).ik.limbs[0].enabled,
            "a one-sided limb steps at the middle");
}

void test_moves() {
    auto block = empty_block();
    const float p0[3]{0, 0, 0}, p1[3]{100, -50, 20};
    const float a0[3]{0, 170, 0}, a1[3]{0, -170, 10};
    const float c0[3]{1, 1, 1}, c1[3]{1, 0, 0};
    add_move(*block, 8, 0.0f, Easing::Linear, p0, a0, 1.0f, true, 0.0f, c0);
    add_move(*block, 8, 2.0f, Easing::Linear, p1, a1, 3.0f, true, 10.0f, c1);
    anim::Timeline timeline;
    require(anim::decode(*block, timeline), "move block");
    anim::MoveSample sample;
    require(anim::evaluate_move(timeline, 8, 1.0, sample), "a sample between keys");
    require(near(sample.position[0], 50.0) && near(sample.position[1], -25.0), "position lerps");
    require(near(std::abs(sample.angles[1]), 180.0), "yaw takes the short way through 180");
    require(near(sample.angles[2], 5.0), "roll lerps");
    require(near(sample.scale, 2.0), "scale lerps");
    require(sample.light && near(sample.intensity, 5.0), "light intensity fades");
    require(near(sample.color[1], 0.5) && near(sample.color[0], 1.0), "light color fades");
    require(anim::evaluate_move(timeline, 8, 5.0, sample) && near(sample.intensity, 10.0),
            "held after the last key");
    anim::MoveSample other = sample;
    require(sample.same(other), "same sample");
    other.color[2] = 0.5f;
    require(!sample.same(other), "a color change is a change");
    require(!anim::evaluate_move(timeline, 9, 1.0, sample), "no keys for another uid");
}

// ----- installed game -----------------------------------------------------------------

std::filesystem::path pak_path() {
#ifdef _WIN32
    wchar_t* env = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&env, &length, L"DOLLY_DEADLOCK_PAK") == 0 && env) {
        std::filesystem::path path(env);
        free(env);
        return path;
    }
#else
    if (const char* env = std::getenv("DOLLY_DEADLOCK_PAK"))
        return env;
#endif
    return R"(B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk)";
}

std::string find_clip(const vnmclip::ClipLibrary& library, const std::string& dir,
                      const std::string& stem) {
    if (const auto* files = library.clips_in(dir))
        for (const auto& file : *files)
            if (vnmclip::clip_stem(file.name) == stem)
                return dir + "/" + file.name;
    return {};
}

// Abrams runs (item_run_n) into a quick melee (melee_quick_1) across a 0.6 s
// overlap: the blended frame sits between the two sampled clips, rotations
// slerped and positions lerped bone by bone.
void test_installed_crossfade() {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping the Abrams crossfade.\n");
        return;
    }
    std::string error;
    const auto library = vnmclip::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    const std::string model = "models/heroes_wip/abrams/abrams.vmdl";
    const auto skeleton = library->skeleton(library->model_skeleton(model));
    require(skeleton != nullptr && skeleton->size() > 20, "Abrams skeleton");
    std::string run, melee;
    for (const std::string& dir : library->clip_dirs()) {
        if (dir.find("abrams") == std::string::npos)
            continue;
        if (run.empty())
            run = find_clip(*library, dir, "item_run_n");
        if (melee.empty())
            melee = find_clip(*library, dir, "melee_quick_1");
    }
    require(!run.empty() && !melee.empty(), "Abrams item_run_n and melee_quick_1 clips");
    const auto run_clip = vnmclip::load_clip(*library, run, &error);
    require(run_clip != nullptr, "decode " + run + ": " + error);
    const auto melee_clip = vnmclip::load_clip(*library, melee, &error);
    require(melee_clip != nullptr, "decode " + melee + ": " + error);
    std::printf("  abrams: %s (%.2f s) -> %s (%.2f s)\n", run.c_str(), run_clip->duration,
                melee.c_str(), melee_clip->duration);

    auto block = empty_block();
    const std::uint32_t uid = 6891;
    add_strip(*block, uid, vnmclip::clip_id(run), 0.0f, 1.0f);
    add_strip(*block, uid, vnmclip::clip_id(melee), 0.6f, 1.6f, 0.0f, 1.0f, anim::kStripInPlace);
    anim::Timeline timeline;
    require(anim::decode(*block, timeline) && timeline.strips.size() == 2, "Abrams timeline");

    vnmclip::ClipBinding run_binding, melee_binding;
    require(vnmclip::make_binding(*run_clip, *skeleton, run_binding) && run_binding.matched > 20,
            "bind the run");
    require(vnmclip::make_binding(*melee_clip, *skeleton, melee_binding) &&
                melee_binding.matched > 20,
            "bind the melee");
    const std::size_t bones = skeleton->size();
    std::vector<rig::BoneTransform> a(bones), b(bones), mixed(bones);
    auto sample = [&](const anim::ClipLayer& layer, std::vector<rig::BoneTransform>& out) {
        const bool is_run = layer.strip->clip_id == vnmclip::clip_id(run);
        return vnmclip::sample_clip(is_run ? *run_clip : *melee_clip,
                                    is_run ? run_binding : melee_binding, *skeleton,
                                    layer.clip_time, layer.strip->loop, layer.strip->in_place,
                                    out.data(), out.size());
    };
    anim::ClipLayer layers[2];
    // Before the overlap: the run alone.
    require(anim::clip_layers(timeline, uid, 0.25, layers) == 1, "0.25 s: one layer");
    // Mid crossfade (t = 0.8): both layers at half weight.
    require(anim::clip_layers(timeline, uid, 0.8, layers) == 2, "0.8 s: two layers");
    require(near(layers[1].weight, 0.5), "0.8 s: half way");
    require(sample(layers[0], a) && sample(layers[1], b), "sample both clips");
    require(anim::blend_frames(a.data(), b.data(), bones, layers[1].weight, mixed.data()),
            "blend the frames");
    double moved = 0.0, worst = 0.0;
    std::size_t finite_bones = 0;
    for (std::size_t bone = 0; bone < bones; ++bone) {
        const auto& m = mixed[bone];
        bool ok = std::isfinite(m.rotation.w) && std::isfinite(m.position[0]);
        const float length = std::sqrt(m.rotation.x * m.rotation.x + m.rotation.y * m.rotation.y +
                                       m.rotation.z * m.rotation.z + m.rotation.w * m.rotation.w);
        ok = ok && near(length, 1.0, 1e-3);
        finite_bones += ok ? 1 : 0;
        // The blended rotation sits on the arc: its angle to each side is at
        // most the angle between the two sides.
        auto angle = [](const rig::Quat& p, const rig::Quat& q) {
            const double d = std::min(1.0, std::abs(double(p.x * q.x + p.y * q.y + p.z * q.z +
                                                           p.w * q.w)));
            return 2.0 * std::acos(d);
        };
        const double total = angle(a[bone].rotation, b[bone].rotation);
        const double to_a = angle(a[bone].rotation, m.rotation);
        const double to_b = angle(b[bone].rotation, m.rotation);
        worst = std::max(worst, std::abs(to_a - total * 0.5) + std::abs(to_b - total * 0.5));
        moved = std::max(moved, total);
    }
    require(finite_bones == bones, "every blended bone is a unit rotation");
    require(moved > 0.05, "the run and the melee differ");
    require(worst < 1e-2, "the half blend sits half way along every arc");
    // After the overlap: the melee alone.
    require(anim::clip_layers(timeline, uid, 1.4, layers) == 1 &&
                layers[0].strip->clip_id == vnmclip::clip_id(melee),
            "1.4 s: the melee");
    require(anim::clip_layers(timeline, uid, 2.2, layers) == 1, "2.2 s: the melee");
    std::printf("  abrams crossfade: %zu bones, widest arc %.1f deg, arc error %.2e\n", bones,
                moved * 57.29578, worst);
}

}  // namespace

int main() {
    try {
        test_layout();
        test_round_trip();
        test_rejection();
        test_actions();
        test_easing_and_angles();
        test_crossfade();
        test_pose_slerp();
        test_moves();
        test_installed_crossfade();
    } catch (const std::exception& e) {
        std::cerr << "anim_timeline_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("anim_timeline_tests passed (%d checks)\n", gChecks);
    return 0;
}
