// Animation timeline (DLYANM01) decode, action validation and evaluator
// checks, plus a live Abrams clip crossfade from the installed game.
#include "dolly_anim_timeline.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <array>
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
    // A light key's shape: the stock radius and cones.
    key.radius = light ? 640.0f : 0.0f;
    key.inner_cone = light ? 22.0f : 0.0f;
    key.outer_cone = light ? 42.0f : 0.0f;
}

anim::WirePoseRow cloth_row(const rig::ClothSettings& cloth) {
    anim::WirePoseRow row{rig::kClothKey, {}};
    rig::encode_cloth_row(cloth, row.value);
    return row;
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
    require(sizeof(anim::WireBlock) == 56624, "DLYANM01 is 56,624 bytes");
    require(sizeof(anim::WireMoveKey) == 76, "a move key is 76 bytes");
    require(anim::kWireAbi == 4 && anim::kWireAbiPresets == 3,
            "DLYANM01 ABI 4 adds Bezier easing words over ABI 3's light softness");
    require(offsetof(anim::WireMoveKey, radius) == 60 &&
                offsetof(anim::WireMoveKey, outer_cone) == 68 &&
                offsetof(anim::WireMoveKey, softness) == 72,
            "radius, cones and softness close the move key");
    require(offsetof(anim::WireBlock, strips) == 48, "strips after the 48-byte header");
    require(offsetof(anim::WireBlock, poses) == 48 + 64 * 28, "pose keys after 64 strips");
    require(offsetof(anim::WireBlock, moves) == 48 + 64 * 28 + 128 * 20,
            "move keys after 128 pose keys");
    require(offsetof(anim::WireBlock, rows) == 48 + 64 * 28 + 128 * 20 + 256 * 76,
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
        block->header.abi = 1;
        require(!anim::decode(*block, out), "the 60-byte ABI 1 block rejects");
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
        block->header.flags = 4;
        require(!anim::decode(*block, out), "stray header flags reject");
        block->header.flags = anim::kFlagLoop | anim::kFlagAutoKey;
        require(anim::decode(*block, out) && out.autokey && out.loop,
                "the Auto-Key flag decodes");
    }
    {
        auto block = empty_block();
        add_strip(*block, 0, 5, 0, 1);         // zero uid
        add_strip(*block, 1, 0, 0, 1);         // zero clip
        add_strip(*block, 1, 5, nan, 1);       // NaN start
        add_strip(*block, 1, 5, 0, 0.01f);     // too short
        add_strip(*block, 1, 5, 0, 1, -1.0f);  // negative trim
        add_strip(*block, 1, 5, 0, 1, 0, 9.0f);  // speed out of range
        add_strip(*block, 1, 5, 0, 1, 0, 1, 64);  // stray flags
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
        // A light key with no radius, an inner cone past 89 deg, stray flags.
        add_move(*block, 2, 1.5f, Easing::Smooth, zero, zero, 1.0f, true);
        block->moves[block->header.move_count - 1].radius = 0.0f;
        add_move(*block, 2, 1.5f, Easing::Smooth, zero, zero, 1.0f, true);
        block->moves[block->header.move_count - 1].inner_cone = 89.5f;
        add_move(*block, 2, 1.5f, Easing::Smooth, zero, zero);
        block->moves[block->header.move_count - 1].flags = 4;
        // A pose key with two cloth rows is malformed (DLYRIG01 rejects it).
        add_pose(*block, 1, 4.0f, Easing::Smooth,
                 {cloth_row(rig::ClothSettings{}), cloth_row(rig::ClothSettings{})});
        require(anim::decode(*block, out), "bad rows are skipped, not fatal");
        require(out.strips.size() == 1 && out.poses.size() == 1 && out.moves.size() == 1,
                "only the good rows survive");
        require(out.rejected == 7 + 6 + 7, "every bad row is counted");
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
    set({3, 1});
    require(anim::valid_action(0, 0, p), "Auto-Key on");
    set({3, 0});
    require(anim::valid_action(0, 0, p), "Auto-Key off");
    set({3, 2});
    require(!anim::valid_action(0, 0, p), "Auto-Key must be 0 / 1");
    set({3, 1, 1});
    require(!anim::valid_action(0, 0, p), "Auto-Key carries one value");
    set({0, 2.0, 1});
    require(anim::valid_action(2, 5, p), "capture a pose key with its cloth");
    require(!anim::valid_action(3, 5, p), "a move key has no cloth");
    set({0, 2.0, 2});
    require(!anim::valid_action(2, 5, p), "the cloth flag is 0 / 1");
    set({9});
    require(!anim::valid_action(0, 0, p), "unknown op");
    set({4});
    require(anim::valid_action(0, 7, p), "delete dense live take stream");
    require(anim::valid_action(0, 1000, p), "delete dense live take stream with uid > 255");
    require(!anim::valid_action(0, 0, p), "delete dense stream requires actor uid >= 1");
    set({4, 1.0});
    require(!anim::valid_action(0, 7, p), "delete dense stream carries no extra args");
    set({5, 2.5});
    require(anim::valid_action(0, 1000, p), "retime dense live take stream");
    require(!anim::valid_action(0, 0, p), "retime dense stream requires actor uid >= 1");
    set({5, 999.0});
    require(!anim::valid_action(0, 7, p), "retime dense stream bounds time");
    set({0, 123456, 1.0, 2.0, 1.0, 3});
    require(anim::valid_action(1, 3, p), "add clip");
    set({0, 0, 1.0, 2.0, 1.0, 3});
    require(!anim::valid_action(1, 3, p), "zero clip id");
    set({0, 1.5, 1.0, 2.0, 1.0, 3});
    require(!anim::valid_action(1, 3, p), "fractional clip id");
    set({0, 7, 1.0, 2.0, 1.0, 64});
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
    set({3, 77, 1.2, 0.15, 1.0, 2, 0});
    require(anim::valid_action(1, 4, p), "chain a clip");
    set({3, 77, 1.2, 0.15, 1.0, 2, 0.8});
    require(anim::valid_action(1, 4, p), "chain promoting the active clip");
    set({3, 77, 1.2, 1.5, 1.0, 2, 0});
    require(!anim::valid_action(1, 4, p), "chain blend above 1 s");
    set({3, 77, 1.2, 0.15, 1.0, 2, 0.01});
    require(!anim::valid_action(1, 4, p), "promoted clip too short");
    set({3, 0, 1.2, 0.15, 1.0, 2, 0});
    require(!anim::valid_action(1, 4, p), "chain needs a clip id");
    set({4, 0.15});
    require(anim::valid_action(1, 4, p), "duplicate after");
    set({4, 0.15, 1});
    require(!anim::valid_action(1, 4, p), "duplicate after carries only the blend");
    set({5});
    require(anim::valid_action(1, 4, p), "bake root motion");
    set({5, 1});
    require(!anim::valid_action(1, 4, p), "bake root motion carries no payload");
    set({6});
    require(!anim::valid_action(1, 4, p), "unknown strip op");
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
    // End (a jump or scrub to the duration) holds the end with Loop on;
    // only times past it wrap. Home stays at the front.
    require(anim::seek_time(10.0, 10.0, true) == 10.0, "End holds the end with Loop on");
    require(anim::seek_time(0.0, 10.0, true) == 0.0, "Home holds the front");
    require(anim::seek_time(7.25, 10.0, true) == 7.25, "a scrub inside the duration is kept");
    require(near(anim::seek_time(12.5, 10.0, true), 2.5), "past the end still wraps");
    require(near(anim::seek_time(-0.5, 10.0, false), 0.0), "no loop clamps");
    require(anim::seek_time(std::numeric_limits<double>::quiet_NaN(), 10.0, true) == 0.0,
            "non-finite seek is 0");
    // Playback running onto its end still loops to the front.
    bool ended = false;
    require(anim::advance_playback(9.9, 0.1, 10.0, 10.0, true, ended) < 1e-9 && !ended,
            "looping playback wraps at the end");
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
    require(anim::clip_layers(timeline, 3, 3.0, layers) == 1 && layers[0].hold &&
                layers[0].strip->clip_id == 200 && layers[0].index == 1 &&
                near(layers[0].clip_time, 0.5 + 2.0 * 2.0, 1e-3),
            "after the last strip its final frame holds");
    require(anim::clip_layers(timeline, 9, 3.0, layers) == 0, "no strip, no layer");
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

// ----- clip chaining ---------------------------------------------------------------

anim::Timeline timeline_of(const anim::WireBlock& block) {
    anim::Timeline timeline;
    require(anim::decode(block, timeline), "chain block decodes");
    return timeline;
}

void test_plan_chain() {
    auto block = empty_block(4.0f);
    // The first strip on a character starts at 0 s.
    auto plan = anim::plan_chain(timeline_of(*block), 3, 1.2f, 0.15f);
    require(plan.ok && !plan.chained && plan.start == 0.0f && near(plan.length, 1.2) &&
                plan.blend == 0.0f && plan.duration == 4.0f,
            "first chained strip at 0 s");
    // The next overlaps the last strip by the default blend.
    add_strip(*block, 3, 100, 0.0f, 1.2f);
    plan = anim::plan_chain(timeline_of(*block), 3, 0.9f, 0.15f);
    require(plan.ok && plan.chained && plan.after == 0 && near(plan.start, 1.05) &&
                near(plan.blend, 0.15),
            "second strip overlaps by 0.15 s");
    // A short clip clamps the blend to 40 % of its length.
    plan = anim::plan_chain(timeline_of(*block), 3, 0.2f, 0.15f);
    require(near(plan.blend, 0.08) && near(plan.start, 1.12), "short clip clamps the blend");
    // A short previous strip clamps it too.
    auto shorter = empty_block();
    add_strip(*shorter, 3, 100, 0.0f, 0.1f);
    plan = anim::plan_chain(timeline_of(*shorter), 3, 2.0f, 0.5f);
    require(near(plan.blend, 0.04) && near(plan.start, 0.06), "short previous strip clamps");
    require(near(anim::chain_blend(5.0f, 10.0f, 10.0f), 1.0), "blend at most 1 s");
    require(anim::chain_blend(-1.0f, 10.0f, 10.0f) == 0.0f, "blend at least 0 s");
    require(anim::chain_blend(std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f) == 0.0f,
            "NaN blend is 0");
    // It follows the strip that ends last, whatever the order, and another
    // character's strips stay apart.
    add_strip(*block, 3, 200, 1.05f, 2.5f);  // ends 3.55
    add_strip(*block, 3, 300, 0.5f, 0.5f);
    add_strip(*block, 4, 400, 0.0f, 9.0f);
    plan = anim::plan_chain(timeline_of(*block), 3, 1.0f, 0.15f);
    require(plan.after == 1 && near(plan.start, 3.4), "after the strip that ends last");
    // The duration grows to the next whole second past the end.
    require(near(plan.duration, 5.0), "4 s timeline grows to 5 s for a 4.4 s chain");
    plan = anim::plan_chain(timeline_of(*block), 4, 1.0f, 0.15f);
    require(near(plan.start, 8.85) && near(plan.duration, 10.0), "other character, own chain");
    // No room past 300 s.
    auto full = empty_block(300.0f);
    add_strip(*full, 3, 100, 0.0f, 300.0f);
    plan = anim::plan_chain(timeline_of(*full), 3, 1.0f, 0.0f);
    require(!plan.ok, "no room after 300 s");
    auto edge = empty_block(300.0f);
    add_strip(*edge, 3, 100, 0.0f, 299.0f);
    plan = anim::plan_chain(timeline_of(*edge), 3, 5.0f, 0.15f);
    require(plan.ok && near(plan.start + plan.length, 300.0, 1e-3) && plan.duration == 300.0f,
            "the last strip is cut at 300 s");
    // At the playhead: in a gap it starts right there; on a strip it follows
    // that chain run (strips touching it included) with the blend.
    auto gaps = empty_block(10.0f);
    add_strip(*gaps, 3, 100, 0.0f, 1.0f);
    add_strip(*gaps, 3, 200, 0.85f, 1.0f);
    add_strip(*gaps, 3, 300, 5.0f, 1.0f);
    plan = anim::plan_chain(timeline_of(*gaps), 3, 1.0f, 0.15f, 3.0f);
    require(plan.ok && !plan.chained && near(plan.start, 3.0) && plan.blend == 0.0f,
            "playhead gap: starts at the playhead");
    plan = anim::plan_chain(timeline_of(*gaps), 3, 1.0f, 0.15f, 8.25f);
    require(plan.ok && !plan.chained && near(plan.start, 8.25) && near(plan.duration, 10.0),
            "playhead past the last strip");
    plan = anim::plan_chain(timeline_of(*gaps), 3, 1.0f, 0.15f, 0.2f);
    require(plan.chained && plan.after == 1 && near(plan.start, 1.70) && near(plan.blend, 0.15),
            "playhead on a strip: after its chain run");
    plan = anim::plan_chain(timeline_of(*gaps), 3, 1.0f, 0.15f, 5.5f);
    require(plan.chained && plan.after == 2 && near(plan.start, 5.85), "playhead on a later strip");
    plan = anim::plan_chain(timeline_of(*gaps), 3, 3.0f, 0.15f, 9.0f);
    require(near(plan.start, 9.0) && near(plan.duration, 12.0), "playhead chain grows the duration");
    plan = anim::plan_chain(timeline_of(*gaps), 3, 1.0f, 0.15f);
    require(plan.after == 2 && near(plan.start, 5.85), "no playhead: after the last strip");
    auto order_block = empty_block();
    add_strip(*order_block, 3, 100, 2.0f, 1.0f);
    add_strip(*order_block, 4, 100, 0.0f, 1.0f);
    add_strip(*order_block, 3, 200, 0.0f, 1.0f);
    const auto order = anim::chain_order(timeline_of(*order_block), 3);
    require(order.size() == 2 && order[0] == 2 && order[1] == 0, "chain order by start");
}

// A fake clip library for chain_offset: clip 100 runs +100 units per second
// along X, clip 200 turns 90 degrees per second on the spot while drifting
// +10 Y per second, clip 300 stands still.
bool fake_motion(void*, const anim::Strip& strip, double clip_time, anim::Planar& out) {
    out = anim::Planar{};
    if (strip.in_place && strip.clip_id != 200)
        return true;
    if (strip.clip_id == 100)
        out.x = float(100.0 * clip_time);
    else if (strip.clip_id == 200) {
        out.yaw = float(1.5707963 * clip_time);
        if (!strip.in_place)
            out.y = float(10.0 * clip_time);
    }
    return true;
}

// The root a layer shows: its offset, then its own motion.
anim::Planar shown(const anim::Timeline& timeline, const anim::ClipLayer& layer) {
    anim::Planar offset, motion;
    require(anim::chain_offset(timeline, layer.index, &fake_motion, nullptr, offset),
            "chain offset known");
    fake_motion(nullptr, *layer.strip, layer.clip_time, motion);
    return anim::compose(offset, motion);
}

anim::Planar blended(const anim::Timeline& timeline, std::uint32_t uid, double t) {
    anim::ClipLayer layers[2];
    const std::size_t count = anim::clip_layers(timeline, uid, t, layers);
    require(count > 0, "a layer at t");
    anim::Planar a = shown(timeline, layers[0]);
    if (count == 1)
        return a;
    const anim::Planar b = shown(timeline, layers[1]);
    const float u = layers[1].weight;
    a.x += (b.x - a.x) * u;
    a.y += (b.y - a.y) * u;
    a.yaw += (b.yaw - a.yaw) * u;
    return a;
}

void test_root_chain() {
    // Planar algebra.
    const anim::Planar p{3.0f, -2.0f, 0.7f};
    const anim::Planar identity = anim::compose(p, anim::inverse(p));
    require(near(identity.x, 0) && near(identity.y, 0) && near(identity.yaw, 0),
            "p * inverse(p) = identity");
    const anim::Planar turned = anim::compose({0, 0, 1.5707963f}, {10, 0, 0});
    require(near(turned.x, 0, 1e-3) && near(turned.y, 10, 1e-3), "compose turns the child");
    const auto back = anim::planar_of(anim::planar_transform(p));
    require(near(back.x, 3) && near(back.y, -2) && near(back.yaw, 0.7, 1e-5),
            "planar round trip");

    // Run 0 .. 1 s (100 u/s), melee 0.85 .. 1.85 s, run again 1.7 .. 2.7 s,
    // all travelling.
    auto block = empty_block();
    add_strip(*block, 3, 100, 0.0f, 1.0f, 0.0f, 1.0f, anim::kStripLoop);
    add_strip(*block, 3, 200, 0.85f, 1.0f, 0.0f, 1.0f, 0u);
    add_strip(*block, 3, 100, 1.7f, 1.0f, 0.0f, 1.0f, anim::kStripLoop);
    const anim::Timeline timeline = timeline_of(*block);
    anim::Planar offset;
    require(anim::chain_offset(timeline, 0, &fake_motion, nullptr, offset) && offset.x == 0 &&
                offset.y == 0 && offset.yaw == 0,
            "the first strip plays as before");
    require(anim::chain_offset(timeline, 1, &fake_motion, nullptr, offset) &&
                near(offset.x, 85.0, 1e-3) && near(offset.y, 0.0),
            "the melee starts where the run is at 0.85 s");
    // No teleport: the blended root moves smoothly through every hand-off.
    double worst = 0.0;
    anim::Planar last = blended(timeline, 3, 0.0);
    for (double t = 0.005; t < 3.5; t += 0.005) {
        const anim::Planar now = blended(timeline, 3, t);
        worst = std::max(worst, double(std::hypot(now.x - last.x, now.y - last.y)));
        last = now;
    }
    // 100 u/s at 5 ms is 0.5 u per step; a snap back to the origin is ~100 u.
    require(worst < 1.5, "continuous root motion across the chain");
    // The second run carries the melee's turn: it heads along +Y from 1.7 s.
    const anim::Planar at_2_2 = blended(timeline, 3, 2.2);
    const anim::Planar at_2_6 = blended(timeline, 3, 2.6);
    const double heading = std::atan2(at_2_6.y - at_2_2.y, at_2_6.x - at_2_2.x);
    require(near(heading, 1.5707963 * 0.85, 0.02) &&
                near(std::hypot(at_2_6.x - at_2_2.x, at_2_6.y - at_2_2.y), 40.0, 0.5),
            "the next run follows the turn the melee had made");
    // Hold forward: past the last strip the final frame holds.
    const anim::Planar at_3 = blended(timeline, 3, 3.0);
    const anim::Planar at_9 = blended(timeline, 3, 9.0);
    require(near(at_3.x, at_9.x) && near(at_3.y, at_9.y) && near(std::hypot(at_3.x - at_2_6.x, at_3.y - at_2_6.y), 10.0, 0.1),
            "the final frame holds after the last strip");

    // All In place: nothing carries (exactly as before).
    auto still = empty_block();
    add_strip(*still, 5, 100, 0.0f, 1.0f);
    add_strip(*still, 5, 200, 0.85f, 1.0f);
    add_strip(*still, 5, 100, 1.7f, 1.0f);
    const anim::Timeline locked = timeline_of(*still);
    for (std::size_t i = 0; i < 3; ++i) {
        require(anim::chain_offset(locked, i, &fake_motion, nullptr, offset) && offset.x == 0 &&
                    offset.y == 0 && offset.yaw == 0,
                "In place strips carry no offset");
    }
    for (double t = 0.0; t < 3.0; t += 0.05) {
        const anim::Planar now = blended(locked, 5, t);
        require(near(now.x, 0.0) && near(now.y, 0.0), "In place stays on the spot");
    }
    // A gap: the next strip starts where the earlier one held.
    auto gap = empty_block();
    add_strip(*gap, 6, 100, 0.0f, 1.0f, 0.0f, 1.0f, 0u);
    add_strip(*gap, 6, 100, 2.0f, 1.0f, 0.0f, 1.0f, 0u);
    const anim::Timeline gapped = timeline_of(*gap);
    require(near(blended(gapped, 6, 1.5).x, 100.0, 0.05) &&
                near(blended(gapped, 6, 2.0).x, 100.0, 0.05) &&
                near(blended(gapped, 6, 2.5).x, 150.0, 0.05),
            "a gap holds, then the next strip carries on");
    // Mixed chain: [travel -> in_place_A -> in_place_B] must still hand off
    // between in_place_A and in_place_B so in_place_A's inverse start never
    // leaks onto in_place_B.
    {
        auto mixed_motion = [](void*, const anim::Strip& strip, double t, anim::Planar& out) {
            if (strip.clip_id == 100) {
                out = {float(100.0 * t), 0.0f, 0.0f};
            } else if (strip.clip_id == 201) {
                out = {10.0f, 0.0f, 0.0f};  // non-zero start position
            } else {
                out = {0.0f, 0.0f, 0.0f};
            }
            return true;
        };
        auto mix = empty_block();
        add_strip(*mix, 7, 100, 0.0f, 1.0f, 0.0f, 1.0f, 0u);                  // travel -> x=85 at 0.85s
        add_strip(*mix, 7, 201, 0.85f, 1.0f, 0.0f, 1.0f, anim::kStripInPlace); // in_place_A (starts at x=10)
        add_strip(*mix, 7, 202, 1.70f, 1.0f, 0.0f, 1.0f, anim::kStripInPlace); // in_place_B (starts at x=0)
        const anim::Timeline mixed = timeline_of(*mix);
        require(anim::chain_offset(mixed, 1, mixed_motion, nullptr, offset) &&
                    near(offset.x, 75.0, 1e-3),
                "in_place_A after travel cancels its own start");
        require(anim::chain_offset(mixed, 2, mixed_motion, nullptr, offset) &&
                    near(offset.x, 85.0, 1e-3),
                "in_place_B after in_place_A stays at travel end (no leaked inverse start)");
    }
    // Unknown motion (a clip still decoding) answers identity.
    auto unknown = [](void*, const anim::Strip&, double, anim::Planar&) { return false; };
    require(!anim::chain_offset(timeline, 2, unknown, nullptr, offset) && offset.x == 0,
            "unknown motion is identity");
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
    // Face expression: the preset steps at the middle, Strength and the
    // expression sliders ease.
    {
        rig::Pose happy, angry;
        happy.set_detail(rig::Detail::FacePreset, float(int(rig::FacePreset::Happy)));
        happy.set_detail(rig::Detail::ExprStrength, 100);
        happy.set_detail(rig::Detail::Squint, -40);
        angry.set_detail(rig::Detail::FacePreset, float(int(rig::FacePreset::Angry)));
        angry.set_detail(rig::Detail::ExprStrength, 20);
        angry.set_detail(rig::Detail::Squint, 60);
        angry.set_detail(rig::Detail::Tongue, 50);
        angry.set_detail(rig::Detail::JawSide, -30);
        rig::Pose e = anim::blend_pose(happy, angry, 0.25f);
        require(e.detail(rig::Detail::FacePreset) == int(rig::FacePreset::Happy) &&
                    e.detail(rig::Detail::ExprStrength) == 80 &&
                    e.detail(rig::Detail::Squint) == -15 && e.detail(rig::Detail::Tongue) == 13 &&
                    e.detail(rig::Detail::JawSide) == -7,
                "face expression: the preset holds, the amounts ease");
        e = anim::blend_pose(happy, angry, 0.75f);
        require(e.detail(rig::Detail::FacePreset) == int(rig::FacePreset::Angry) &&
                    e.detail(rig::Detail::ExprStrength) == 40,
                "face expression: the preset steps at the middle");
        rig::Pose neutral;
        e = anim::blend_pose(happy, neutral, 0.5f);
        require(e.detail(rig::Detail::FacePreset) == 0 && e.detail(rig::Detail::ExprStrength) == 50,
                "face expression: fading to a neutral key");
        // DLYANM01 pose keys carry the FaceExpr row like any detail group.
        const auto row = [](const rig::Pose& pose) {
            anim::WirePoseRow r{rig::kDetailKey, {}};
            require(rig::encode_detail_row(pose, rig::DetailGroup::FaceExpr, r.value),
                    "FaceExpr row");
            return r;
        };
        auto block = empty_block();
        add_pose(*block, 9, 0.0f, Easing::Linear, {row(happy)});
        add_pose(*block, 9, 2.0f, Easing::Linear, {row(angry)});
        anim::Timeline timeline;
        require(anim::decode(*block, timeline), "FaceExpr pose keys decode");
        rig::Pose at;
        require(anim::evaluate_pose(timeline, 9, 0.5, at) &&
                    at.detail(rig::Detail::FacePreset) == int(rig::FacePreset::Happy) &&
                    at.detail(rig::Detail::ExprStrength) == 80,
                "FaceExpr keys evaluate on the timeline");
        require(anim::evaluate_pose(timeline, 9, 1.5, at) &&
                    at.detail(rig::Detail::FacePreset) == int(rig::FacePreset::Angry) &&
                    at.detail(rig::Detail::Tongue) == 38,
                "FaceExpr keys step the preset and ease the sliders");
    }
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
    // The viewport's markers and gizmos read the same row the runtime moves.
    double row[7]{-1, -1, -1, -1, -1, -1, -1};
    require(anim::move_row(&timeline, 8, 1.0, row) && near(row[0], 50.0) &&
                near(row[1], -25.0) && near(row[5], 5.0) && near(row[6], 2.0),
            "move_row is the evaluated position, angles and scale");
    double untouched[7]{1, 2, 3, 4, 5, 6, 7};
    require(!anim::move_row(&timeline, 9, 1.0, untouched) && untouched[0] == 1 &&
                untouched[6] == 7,
            "an unkeyed object keeps its row");
    require(!anim::move_row(nullptr, 8, 1.0, untouched) && untouched[0] == 1,
            "no timeline keeps the row");
}

// The Curves dock's graph channels: sampling matches the evaluator 1:1 for
// Linear, Smooth and Step keys, setters clamp, Normalize round-trips and the
// op 4 payload is checked.
void test_curve_channels() {
    auto block = empty_block();
    const float p0[3]{0, 0, 0}, p1[3]{100, 0, 0}, p2[3]{100, 0, 0};
    const float a0[3]{0, 0, 0}, a1[3]{0, 90, 0};
    const float c0[3]{1, 1, 1};
    add_move(*block, 5, 0.0f, Easing::Linear, p0, a0, 1.0f, true, 2.0f, c0);
    add_move(*block, 5, 1.0f, Easing::Smooth, p1, a1, 2.0f, true, 6.0f, c0);
    add_move(*block, 5, 2.0f, Easing::Step, p2, a0, 2.0f, true, 6.0f, c0);
    add_move(*block, 5, 3.0f, Easing::Linear, p0, a0, 1.0f, true, 6.0f, c0);
    anim::Timeline timeline;
    require(anim::decode(*block, timeline), "curve move block");
    for (double t = 0.0; t <= 3.5; t += 0.05) {
        anim::MoveSample sample;
        require(anim::evaluate_move(timeline, 5, t, sample), "curve evaluator sample");
        for (unsigned channel = 0; channel < anim::kMoveCurveChannels; ++channel) {
            float plotted = -1;
            require(anim::sample_curve(timeline, false, 5, channel, t, plotted) &&
                        plotted == anim::move_channel(sample, channel),
                    "the plotted move curve is the evaluator's value");
        }
    }
    float value = 0;
    // Linear: straight; Smooth: the Hermite S-curve; Step: holds until the key.
    require(anim::sample_curve(timeline, false, 5, 0, 0.25, value) && near(value, 25.0),
            "a Linear segment plots straight");
    require(anim::sample_curve(timeline, false, 5, 4, 1.25, value) &&
                near(value, 90.0 - 90.0 * (0.25 * 0.25 * (3 - 2 * 0.25))),
            "a Smooth segment plots the S-curve");
    require(anim::sample_curve(timeline, false, 5, 0, 2.99, value) && near(value, 100.0) &&
                anim::sample_curve(timeline, false, 5, 0, 3.0, value) && near(value, 0.0),
            "a Step segment holds, then jumps at the next key");
    // Setters clamp; a light channel needs a light key.
    anim::MoveKey key = timeline.moves[0];
    require(anim::set_move_channel(key, 6, 50.0f) && key.scale == 20.0f, "scale clamps");
    require(anim::set_move_channel(key, 7, -3.0f) && key.intensity == 0.0f,
            "intensity clamps");
    require(anim::set_move_channel(key, 8, 0.4f) && near(key.softness, 0.4), "softness sets");
    key.light = false;
    require(!anim::set_move_channel(key, 7, 1.0f) && !anim::set_move_channel(key, 9, 1.0f) &&
                !anim::set_move_channel(key, 0, std::nanf("")),
            "a light channel on a prop key or a bad channel is refused");
    // Face slots map to the face details and clamp like the drawer.
    rig::Pose pose;
    require(anim::set_face_channel(pose, 2, 140.0f) && anim::face_channel(pose, 2) == 100.0f &&
                pose.detail(rig::Detail::Smile) == 100,
            "the Smile slot clamps into its range");
    require(anim::set_face_channel(pose, 1, 33.4f) && anim::face_channel(pose, 1) == 33.0f,
            "a face slot rounds like the slider");
    require(anim::face_curve_channel(double(unsigned(rig::Detail::Jaw))) == 8 &&
                anim::face_curve_channel(double(unsigned(rig::Detail::LookAt))) == -1,
            "only the face sliders are graph channels");
    // Face curve sampling interpolates smoothly in float (no integer stair steps).
    anim::Timeline face_tl;
    face_tl.duration = 4.0f;
    anim::PoseKey pk0, pk1;
    pk0.uid = 5;
    pk0.time = 1.0f;
    pk0.easing = Easing::Smooth;
    anim::set_face_channel(pk0.pose, 2, 0.0f);
    pk1.uid = 5;
    pk1.time = 2.0f;
    pk1.easing = Easing::Smooth;
    anim::set_face_channel(pk1.pose, 2, 40.0f);
    face_tl.poses = {pk0, pk1};
    float face_mid = 0.0f;
    require(anim::sample_curve(face_tl, true, 5, 2, 1.25, face_mid) &&
                near(face_mid, 40.0 * (0.25 * 0.25 * (3.0 - 2.0 * 0.25)), 1e-4),
            "face curve sampling produces smooth fractional values instead of integer steps");
    // Normalize: flat channels sit mid-height; the inverse is exact.
    const anim::CurveRange range = anim::curve_range(-50.0, 150.0, 1.0);
    require(near(anim::curve_normalize(range, -50.0), 0.0) &&
                near(anim::curve_normalize(range, 150.0), 1.0) &&
                near(anim::curve_denormalize(range, anim::curve_normalize(range, 42.5)), 42.5),
            "Normalize maps min / max onto 0 / 1 and back");
    const anim::CurveRange flat = anim::curve_range(3.0, 3.0, 0.5);
    require(near(anim::curve_normalize(flat, 3.0), 0.5), "a flat channel sits mid-height");
    // Op 4 payloads.
    double move_edit[7]{4, 0, 120.5, 0, 0, 0, 0};
    require(anim::valid_action(3, 2, move_edit), "a move value edit is valid");
    move_edit[3] = 1;
    move_edit[4] = 1.5;
    require(anim::valid_action(3, 2, move_edit), "a move value + time edit is valid");
    move_edit[4] = 400;
    require(!anim::valid_action(3, 2, move_edit), "a value edit past the duration limit");
    move_edit[3] = 0;
    move_edit[4] = 1.5;
    require(!anim::valid_action(3, 2, move_edit), "a stray time without the retime flag");
    move_edit[4] = 0;
    move_edit[1] = 14;
    require(anim::valid_action(3, 2, move_edit), "light outer cone channel 14 is valid");
    move_edit[1] = 15;
    require(!anim::valid_action(3, 2, move_edit), "an unknown move channel");
    double face_edit[7]{4, double(unsigned(rig::Detail::Smile)), 40, 0, 0, 0, 1};
    require(anim::valid_action(2, 0, face_edit), "a merged face value edit is valid");
    face_edit[1] = double(unsigned(rig::Detail::LookAt));
    require(!anim::valid_action(2, 0, face_edit), "a non-slider face detail is refused");
}

// Move keys carry visibility (steps at the middle) and a light's radius and
// cones (lerp); old-style light keys keep working.
void test_visibility_and_light_shape() {
    auto block = empty_block();
    const float zero[3]{};
    const float c[3]{1, 1, 1};
    add_move(*block, 4, 0.0f, Easing::Linear, zero, zero, 1.0f, true, 2.0f, c);
    add_move(*block, 4, 2.0f, Easing::Linear, zero, zero, 1.0f, true, 2.0f, c);
    auto& later = block->moves[1];
    later.flags |= anim::kMoveHidden;
    later.radius = 1640.0f;
    later.inner_cone = 10.0f;
    later.outer_cone = 80.0f;
    const float p1[3]{5, 0, 0};
    add_move(*block, 6, 1.0f, Easing::Smooth, p1, zero);
    block->moves[2].flags = anim::kMoveHidden;
    anim::Timeline timeline;
    require(anim::decode(*block, timeline) && timeline.rejected == 0, "shape block decodes");
    require(timeline.moves[0].visible && !timeline.moves[1].visible &&
                timeline.moves[1].radius == 1640.0f && timeline.moves[1].outer_cone == 80.0f,
            "visibility and shape decode");
    anim::MoveSample sample;
    require(anim::evaluate_move(timeline, 4, 0.5, sample) && sample.visible &&
                near(sample.radius, 890.0) && near(sample.inner_cone, 19.0) &&
                near(sample.outer_cone, 51.5),
            "radius and cones lerp; still visible before the middle");
    require(anim::evaluate_move(timeline, 4, 0.999, sample) && sample.visible,
            "visible up to the middle");
    require(anim::evaluate_move(timeline, 4, 1.0, sample) && !sample.visible,
            "hidden from the middle on");
    require(anim::evaluate_move(timeline, 4, 9.0, sample) && !sample.visible &&
                near(sample.radius, 1640.0),
            "held after the last key");
    anim::MoveSample other = sample;
    other.visible = true;
    require(!sample.same(other), "a visibility change is a change");
    other = sample;
    other.outer_cone += 1.0f;
    require(!sample.same(other), "a cone change is a change");
    require(anim::evaluate_move(timeline, 6, 0.0, sample) && !sample.visible && !sample.light &&
                sample.radius == 0.0f,
            "a hidden prop key; props carry no shape");
}

// Light softness keys: validated 0..1 on lights, zero on props, lerped and
// part of the sample identity.
void test_light_softness_keys() {
    auto block = empty_block();
    const float zero[3]{};
    const float c[3]{1, 1, 1};
    add_move(*block, 4, 0.0f, Easing::Linear, zero, zero, 1.0f, true, 2.0f, c);
    add_move(*block, 4, 2.0f, Easing::Linear, zero, zero, 1.0f, true, 2.0f, c);
    block->moves[1].softness = 0.8f;
    const float p1[3]{5, 0, 0};
    add_move(*block, 6, 1.0f, Easing::Linear, p1, zero);
    block->moves[2].softness = 0.5f;  // a prop's softness is ignored
    anim::Timeline timeline;
    require(anim::decode(*block, timeline) && timeline.rejected == 0, "softness block decodes");
    require(timeline.moves[0].softness == 0.0f && timeline.moves[1].softness == 0.8f &&
                timeline.moves[2].softness == 0.0f,
            "softness decodes on lights only");
    anim::MoveSample sample;
    require(anim::evaluate_move(timeline, 4, 0.5, sample) && near(sample.softness, 0.2),
            "softness lerps between keys");
    require(anim::evaluate_move(timeline, 4, 9.0, sample) && near(sample.softness, 0.8),
            "softness holds after the last key");
    anim::MoveSample other = sample;
    other.softness = 0.1f;
    require(!sample.same(other), "a softness change is a change");
    for (const float bad : {-0.1f, 1.5f, std::numeric_limits<float>::quiet_NaN()}) {
        auto copy = *block;
        copy.moves[1].softness = bad;
        anim::Timeline rejected;
        require(!anim::decode(copy, rejected) || rejected.rejected > 0,
                "an out-of-range softness key is rejected");
    }
}

// Pose keys may carry the cloth settings; the keys that do form the cloth
// track, sliders lerp and the switches step at the middle.
void test_cloth_keys() {
    auto block = empty_block();
    rig::ClothSettings calm;
    calm.wind = 0.0f;
    calm.gravity = 1.0f;
    rig::ClothSettings stormy;
    stormy.wind = 2.0f;
    stormy.gravity = 0.5f;
    stormy.stiffness = 0.25f;
    stormy.tails = true;
    stormy.freeze = true;
    add_pose(*block, 3, 0.0f, Easing::Linear,
             {control_row(rig::Control::HeadYaw, 0), cloth_row(calm)});
    // A pose key in between without cloth: the cloth track skips it.
    add_pose(*block, 3, 1.0f, Easing::Linear, {control_row(rig::Control::HeadYaw, 20)});
    add_pose(*block, 3, 4.0f, Easing::Linear,
             {control_row(rig::Control::HeadYaw, 40), cloth_row(stormy)});
    add_pose(*block, 5, 2.0f, Easing::Linear, {control_row(rig::Control::HeadYaw, 40)});
    anim::Timeline timeline;
    require(anim::decode(*block, timeline) && timeline.rejected == 0, "cloth pose keys decode");
    require(timeline.poses[0].cloth && !timeline.poses[1].cloth && timeline.poses[2].cloth,
            "which keys carry cloth");
    require(timeline.poses[2].pose.cloth.same(stormy), "the keyed cloth round trips");
    rig::ClothSettings cloth;
    require(anim::evaluate_cloth(timeline, 3, 1.0, cloth), "a cloth track");
    require(near(cloth.wind, 0.5) && near(cloth.gravity, 0.875) &&
                near(cloth.stiffness, rig::kClothStiffness + (0.25 - rig::kClothStiffness) * 0.25),
            "sliders lerp across the cloth keys only");
    require(!cloth.tails && !cloth.freeze, "switches hold before the middle");
    require(anim::evaluate_cloth(timeline, 3, 2.0, cloth) && cloth.tails && cloth.freeze,
            "switches step at the middle");
    require(anim::evaluate_cloth(timeline, 3, 9.0, cloth) && cloth.same(stormy),
            "held after the last cloth key");
    require(!anim::evaluate_cloth(timeline, 5, 2.0, cloth), "no cloth track without cloth keys");
    require(!anim::evaluate_cloth(timeline, 9, 2.0, cloth), "no keys at all");
    // blend_cloth at the ends is exact.
    require(anim::blend_cloth(calm, stormy, 0.0f).same(calm) &&
                anim::blend_cloth(calm, stormy, 1.0f).same(stormy),
            "blend_cloth ends");
    // The pose layers still interpolate across every key.
    rig::Pose pose;
    require(anim::evaluate_pose(timeline, 3, 2.5, pose) &&
                near(pose.controls[std::size_t(rig::Control::HeadYaw)], 30.0, 1e-3),
            "pose layers use every key");
}

// A publication sets the clock when it is first, its playhead moved, or its
// playhead_epoch bumped (an explicit seek back to 0.0 / prior time, or a
// project switch). An unrelated edit keeps both and leaves the moving clock.
void test_playhead_adoption() {
    require(anim::adopts_playhead(false, 0.0, 0, 1.0, 0), "the first publication adopts");
    require(!anim::adopts_playhead(true, 1.0, 0, 1.0, 0), "a selection edit keeps the clock");
    require(anim::adopts_playhead(true, 1.0, 0, 2.5, 0), "a moved playhead adopts");
    require(anim::adopts_playhead(true, 0.0, 0, 0.0, 1),
            "an explicit seek back to 0.0 or project switch adopts");
    require(anim::adopts_playhead(true, 1.0, 3, 1.0, 4),
            "an explicit seek back to the previously adopted playhead adopts");
    auto block = empty_block();
    block->header.playhead_epoch = 7;
    block->header.playhead = 1.25f;
    anim::Timeline decoded;
    require(anim::decode(*block, decoded) && decoded.playhead_epoch == 7 &&
                near(decoded.playhead, 1.25),
            "playhead_epoch survives wire decode");
}

// Loop repeats at the end of the longest animation, not the 10 s duration,
// and Shift + drag playhead snaps to clip edges and keys.
void test_playback_end_and_snap() {
    anim::Timeline timeline;
    require(anim::content_end(timeline) == 0.0, "an empty timeline has no content");
    require(near(anim::playback_end(timeline), anim::kDurationDefault),
            "an empty timeline plays its duration");
    anim::Strip strip;
    strip.uid = 3;
    strip.clip_id = 9;
    strip.start = 0.3f;
    strip.length = 1.5f;
    timeline.strips.push_back(strip);
    require(near(anim::content_end(timeline), 1.8) && near(anim::playback_end(timeline), 1.8),
            "a 1.8 s clip ends playback at 1.8 s");
    anim::PoseKey pose;
    pose.uid = 3;
    pose.time = 2.25f;
    timeline.poses.push_back(pose);
    anim::MoveKey move;
    move.uid = 5;
    move.time = 1.0f;
    timeline.moves.push_back(move);
    require(near(anim::playback_end(timeline), 2.25), "a later pose key extends playback");
    timeline.moves[0].time = 4.5f;
    require(near(anim::playback_end(timeline), 4.5), "a later move key extends playback");
    timeline.duration = 3.0f;
    require(near(anim::content_end(timeline), 3.0), "content end clamps to the duration");
    // A lone key at 0.00 s falls back to the whole duration.
    anim::Timeline lone;
    lone.duration = 6.0f;
    lone.moves.push_back(anim::MoveKey{});
    lone.moves[0].uid = 5;
    require(anim::content_end(lone) == 0.0 && near(anim::playback_end(lone), 6.0),
            "a single key at 0.00 s plays the duration");

    // The clock: Loop on wraps at the playback end, Loop off stops there.
    bool ended = true;
    require(near(anim::advance_playback(1.7, 0.2, 1.8, 10.0, true, ended), 0.1) && !ended,
            "Loop wraps at the longest clip, not the duration");
    require(near(anim::advance_playback(5.0, 0.0, 1.8, 10.0, true, ended), std::fmod(5.0, 1.8)),
            "a clock past the end wraps into the loop range");
    require(near(anim::advance_playback(1.0, 0.5, 1.8, 10.0, true, ended), 1.5),
            "inside the loop range the clock advances");
    require(near(anim::advance_playback(1.7, 0.2, 1.8, 10.0, false, ended), 1.8) && ended,
            "Loop off stops at the longest clip");
    require(near(anim::advance_playback(1.8, 0.1, 1.8, 10.0, false, ended), 1.8) && ended,
            "Loop off holds at the end");
    require(near(anim::advance_playback(5.0, 0.1, 1.8, 10.0, false, ended), 5.1) && !ended,
            "a clock scrubbed past the end runs on");
    require(near(anim::advance_playback(9.95, 0.1, 1.8, 10.0, false, ended), 10.0) && ended,
            "past the end Loop off stops at the duration");
    require(near(anim::wrap_time(7.5, 10.0, true), 7.5),
            "scrubbing past the playback end stays where it was put");

    // Shift snap: 100 px per second, 10 px radius (0.1 s).
    timeline.duration = 10.0f;
    const auto marks = anim::snap_landmarks(timeline);
    double out = -1.0;
    require(anim::snap_time(marks, 0.36, 100.0, anim::kSnapRadiusPx, 10.0, out) && near(out, 0.3),
            "snaps to a clip start");
    require(anim::snap_time(marks, 1.75, 100.0, anim::kSnapRadiusPx, 10.0, out) && near(out, 1.8),
            "snaps to a clip end");
    require(anim::snap_time(marks, 2.3, 100.0, anim::kSnapRadiusPx, 10.0, out) && near(out, 2.25),
            "snaps to a pose key");
    require(anim::snap_time(marks, 4.42, 100.0, anim::kSnapRadiusPx, 10.0, out) && near(out, 4.5),
            "snaps to a move key");
    require(anim::snap_time(marks, 9.95, 100.0, anim::kSnapRadiusPx, 10.0, out) && near(out, 10.0),
            "snaps to the duration");
    out = -1.0;
    require(!anim::snap_time(marks, 3.2, 100.0, anim::kSnapRadiusPx, 10.0, out) && out == -1.0,
            "nothing near: no snap");
    auto with_camera = marks;
    with_camera.push_back(3.25);
    require(anim::snap_time(with_camera, 3.2, 100.0, anim::kSnapRadiusPx, 10.0, out) &&
                near(out, 3.25),
            "snaps to a camera key");
    require(anim::snap_time(marks, 0.5, 10.0, anim::kSnapRadiusPx, 10.0, out) && near(out, 0.3),
            "zoomed out, the radius covers more time and the nearest mark wins");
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
// ----- Bezier easing -------------------------------------------------------------
// The reference values come from dolly/anim_timeline.py (bezier_ease /
// key_ease on the same wire-grid handles): both sides evaluate one curve.
void test_bezier_easing() {
    struct Case {
        double handles[4];
        std::uint32_t word;
        double at[5];
    };
    const Case cases[]{
        {{0.42, 0.0, 0.58, 1.0}, 0xafe52035u,
         {0.01992963, 0.129978785, 0.5, 0.870021215, 0.98007037}},
        {{0.1, 0.9, 0.2, 1.0}, 0xafccd90du,
         {0.582632112, 0.848939452, 0.966083494, 0.994887977, 0.999373469}},
        {{0.3, -0.4, 0.7, 1.4}, 0xbcac86a6u,
         {-0.058536315, 0.055668827, 0.5, 0.944331173, 1.058536315}},
        {{0.0, 0.0, 1.0, 1.0}, 0xafffa000u, {0.1, 0.25, 0.5, 0.75, 0.9}},
        {{1.0, 0.0, 0.0, 1.0}, 0xafc0207fu,
         {0.003761675, 0.029724606, 0.5, 0.970275394, 0.996238325}},
    };
    const double us[5]{0.1, 0.25, 0.5, 0.75, 0.9};
    for (const Case& c : cases) {
        const anim::BezierEase q =
            anim::quantize_bezier(c.handles[0], c.handles[1], c.handles[2], c.handles[3]);
        require(q.on && anim::pack_bezier(q) == c.word,
                "Bezier handles pack to the Python easing word");
        anim::BezierEase back;
        require(anim::unpack_bezier(c.word, back) && back.same(q),
                "a Bezier easing word round-trips its grid handles");
        for (int i = 0; i < 5; ++i)
            require(near(anim::ease(Easing::Linear, q, float(us[i])), c.at[i], 2e-6),
                    "the C++ Bezier ease matches the Python evaluator");
    }
    // Ends, monotone progress for an in-range curve, clamped and non-finite u.
    const anim::BezierEase snappy = anim::quantize_bezier(0.7, 0.0, 0.2, 1.0);
    double last = -1.0;
    for (int i = 0; i <= 200; ++i) {
        const double y = anim::ease(Easing::Step, snappy, float(i / 200.0));
        require(y >= last - 1e-6, "a Bezier with y in [0, 1] eases monotonically");
        last = y;
    }
    require(near(anim::ease(Easing::Step, snappy, 0.0f), 0.0, 1e-6) &&
                near(anim::ease(Easing::Step, snappy, 1.0f), 1.0, 1e-6) &&
                near(anim::ease(Easing::Step, snappy, 7.0f), 1.0, 1e-6) &&
                anim::ease(Easing::Step, snappy, std::numeric_limits<float>::quiet_NaN()) == 0.0f,
            "a Bezier ease is clamped to its ends");
    // The Easy Ease preset's exact handles are the Hermite smoothstep.
    for (int i = 0; i <= 20; ++i) {
        const double u = i / 20.0;
        require(near(anim::bezier_ease(1.0 / 3.0, 0.0, 2.0 / 3.0, 1.0, u),
                     anim::ease(Easing::Smooth, float(u)), 1e-6),
                "Easy Ease's handles are the smoothstep");
    }
    // Clamping onto the grid: x into [0, 1], y into [-0.5, 1.5].
    const anim::BezierEase wild = anim::quantize_bezier(-3.0, -9.0, 4.0, 9.0);
    require(wild.x1 == 0.0f && wild.x2 == 1.0f && near(wild.y1, -63.0 / 127.0, 1e-6) &&
                near(wild.y2, 190.0 / 127.0, 1e-6) && anim::quantize_bezier(wild.x1, wild.y1, wild.x2, wild.y2).same(wild),
            "Bezier handles are clamped to x 0..1 and y -0.5..1.5 on a stable grid");
    require(anim::quantize_bezier(0.5, 0.0, 0.5, 1.0).x1 == float(64.0 / 127.0),
            "a half grid step rounds up");
    const anim::BezierEase nan = anim::quantize_bezier(
        std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0, 1.0);
    require(nan.on && nan.x1 == 0.0f && nan.y1 == 0.0f && nan.x2 == 1.0f && nan.y2 == 1.0f,
            "non-finite handles fall back to Linear's");
    const anim::BezierEase linear = anim::bezier_preset(Easing::Linear);
    require(anim::bezier_linear(linear) && !anim::bezier_linear(anim::bezier_preset(Easing::Smooth)) &&
                anim::bezier_preset(Easing::Step).same(anim::bezier_preset(Easing::Smooth)),
            "the preset handles are Linear's (diagonal) and Easy Ease's");
    for (int i = 0; i <= 20; ++i)
        require(near(anim::ease(Easing::Smooth, linear, float(i / 20.0)), i / 20.0, 1e-6),
                "Linear's grid handles ease exactly linearly");
    anim::BezierEase none;
    require(!anim::unpack_bezier(2u, none) && !anim::unpack_bezier(0xC0000000u, none) &&
                !anim::unpack_bezier(0x40000000u, none),
            "only bit 31 (with bit 30 clear) marks a Bezier easing word");

    // Decode: an ABI 4 key carries its handles; a preset key has none.
    const float at0[3]{0, 0, 0}, at1[3]{100, 0, 0}, flat[3]{0, 0, 0};
    auto block = empty_block();
    add_move(*block, 5, 0.0f, Easing::Linear, at0, flat);
    add_move(*block, 5, 2.0f, Easing::Linear, at1, flat);
    const anim::BezierEase ease_in = anim::quantize_bezier(0.42, 0.0, 1.0, 1.0);
    block->moves[0].easing = anim::pack_bezier(ease_in);
    add_pose(*block, 7, 0.0f, Easing::Linear, {control_row(rig::Control::HeadYaw, 0)});
    add_pose(*block, 7, 2.0f, Easing::Linear, {control_row(rig::Control::HeadYaw, 40)});
    block->poses[0].easing = anim::pack_bezier(ease_in);
    anim::Timeline timeline;
    require(anim::decode(*block, timeline) && timeline.rejected == 0 &&
                timeline.moves[0].bezier.same(ease_in) && !timeline.moves[1].bezier.on &&
                timeline.moves[0].easing == Easing::Smooth &&
                timeline.poses[0].bezier.same(ease_in) && !timeline.poses[1].bezier.on,
            "an ABI 4 block decodes Bezier handles on pose and move keys");
    anim::MoveSample sample;
    const double expected = anim::bezier_ease(ease_in.x1, ease_in.y1, ease_in.x2, ease_in.y2, 0.5);
    require(anim::evaluate_move(timeline, 5, 1.0, sample) &&
                near(sample.position[0], 100.0 * expected, 1e-3) && expected < 0.4,
            "a move segment follows its key's Bezier handles");
    rig::Pose shown;
    require(anim::evaluate_pose(timeline, 7, 1.0, shown) &&
                near(shown.controls[std::size_t(rig::Control::HeadYaw)], 40.0 * expected, 0.05),
            "a pose segment follows its key's Bezier handles");
    float curve = 0.0f;
    require(anim::sample_curve(timeline, false, 5, 0, 1.0, curve) &&
                near(curve, 100.0 * expected, 1e-3),
            "the Curves dock samples the Bezier segment as playback shows it");
    // ABI 3: the layout decodes, presets only (a Bezier word is an unknown easing).
    block->header.abi = anim::kWireAbiPresets;
    require(anim::decode(*block, timeline) && timeline.rejected == 2 &&
                timeline.moves.size() == 1 && timeline.poses.size() == 1,
            "an ABI 3 block decodes, rejecting Bezier easing words");
    block->moves[0].easing = 1;
    block->poses[0].easing = 1;
    require(anim::decode(*block, timeline) && timeline.rejected == 0 &&
                !timeline.moves[0].bezier.on && timeline.moves[0].easing == Easing::Smooth,
            "an ABI 3 block with presets decodes unchanged");
    block->header.abi = 5;
    require(!anim::decode(*block, timeline), "an unknown DLYANM01 ABI is rejected");
    // Easing::Count (3) is still no easing; bit 30 is never set.
    block->header.abi = anim::kWireAbi;
    block->moves[0].easing = 3;
    block->poses[0].easing = 0xC0000000u;
    require(anim::decode(*block, timeline) && timeline.rejected == 2,
            "stray easing words are rejected");

    // Op 5: the Curves dock's handles on release.
    const double ok[7]{5, 0.42, 0.0, 0.58, 1.0, 0, 0};
    require(anim::valid_action(3, 1, ok) && anim::valid_action(2, 1, ok),
            "op 5 Bezier handles are a valid key edit");
    const double extremes[7]{5, 0.0, -0.5, 1.0, 1.5, 0, 0};
    require(anim::valid_action(3, 0, extremes), "the handle range ends are valid");
    for (const auto& bad : {std::array<double, 7>{5, -0.1, 0, 1, 1, 0, 0},
                            std::array<double, 7>{5, 0, -0.6, 1, 1, 0, 0},
                            std::array<double, 7>{5, 0, 0, 1.1, 1, 0, 0},
                            std::array<double, 7>{5, 0, 0, 1, 1.6, 0, 0},
                            std::array<double, 7>{5, 0, 0, 1, 1, 1, 0},
                            std::array<double, 7>{5, 0, 0, 1, 1, 0, 1}})
        require(!anim::valid_action(3, 0, bad.data()), "a bad op 5 payload is rejected");
    const double nan_pose[7]{5, std::numeric_limits<double>::quiet_NaN(), 0, 1, 1, 0, 0};
    require(!anim::valid_action(3, 0, nan_pose), "a non-finite handle is rejected");
}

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

    // Continuous root motion: Run -> Melee -> Run with In place off travels on
    // from each hand-off (the shown roots, offset and sampled, never jump).
    struct Clips {
        const vnmclip::DecodedClip* run;
        const vnmclip::DecodedClip* melee;
        std::uint32_t run_id;
    } clips{run_clip.get(), melee_clip.get(), vnmclip::clip_id(run)};
    auto motion = [](void* context, const anim::Strip& strip, double clip_time,
                     anim::Planar& out) {
        const auto& c = *static_cast<const Clips*>(context);
        const auto* clip = strip.clip_id == c.run_id ? c.run : c.melee;
        out = anim::planar_of(vnmclip::root_motion(*clip, clip_time, strip.loop, strip.in_place));
        return true;
    };
    auto chain = empty_block();
    add_strip(*chain, uid, vnmclip::clip_id(run), 0.0f, 1.2f, 0.0f, 1.0f, anim::kStripLoop);
    add_strip(*chain, uid, vnmclip::clip_id(melee), 1.05f, 0.67f, 0.0f, 1.0f, 0u);
    add_strip(*chain, uid, vnmclip::clip_id(run), 1.6f, 1.2f, 0.0f, 1.0f, anim::kStripLoop);
    const anim::Timeline chained = timeline_of(*chain);
    std::vector<rig::BoneTransform> fa(bones), fb(bones);
    // The shown root bone (the first root) of the blended frame at t.
    auto root_at = [&](double t) {
        const std::size_t count = anim::clip_layers(chained, uid, t, layers);
        require(count > 0, "a chain layer");
        auto shown = [&](const anim::ClipLayer& layer, std::vector<rig::BoneTransform>& out) {
            require(sample(layer, out), "sample a chain layer");
            anim::Planar offset;
            require(anim::chain_offset(chained, layer.index, motion, &clips, offset),
                    "chain offset");
            const rig::BoneTransform shift = anim::planar_transform(offset);
            for (std::size_t bone = 0; bone < bones; ++bone)
                if (skeleton->parents[bone] < 0)
                    out[bone] = rig::concat(shift, out[bone]);
        };
        shown(layers[0], fa);
        if (count == 2) {
            shown(layers[1], fb);
            anim::blend_frames(fa.data(), fb.data(), bones, layers[1].weight, mixed.data());
        } else {
            mixed = fa;
        }
        for (std::size_t bone = 0; bone < bones; ++bone)
            if (skeleton->parents[bone] < 0)
                return mixed[bone];
        return mixed[0];
    };
    const rig::BoneTransform start = root_at(0.0);
    rig::BoneTransform last = start;
    double step = 0.0, travel = 0.0;
    for (double t = 0.01; t <= 3.5; t += 0.01) {
        const rig::BoneTransform now = root_at(t);
        const double d = std::hypot(now.position[0] - last.position[0],
                                    now.position[1] - last.position[1]);
        step = std::max(step, d);
        last = now;
    }
    travel = std::hypot(last.position[0] - start.position[0],
                        last.position[1] - start.position[1]);
    const rig::BoneTransform held = root_at(6.0);
    require(near(held.position[0], last.position[0], 1e-3) &&
                near(held.position[1], last.position[1], 1e-3),
            "the final frame holds after the chain");
    // A run covers ~3-4 u per 10 ms; snapping back to the origin would be tens.
    require(step < 8.0, "no teleport across the Abrams chain");
    require(travel > 100.0, "the chain travels on (no snap back to the origin)");
    std::printf("  abrams chain: travel %.1f u, widest 10 ms step %.2f u\n", travel, step);
}

// Track 1B & 1C: bone-masked / additive / weighted clip strips and light curve channels.
void test_strip_mask_and_light_channels() {
    auto block = empty_block();
    add_strip(*block, 7, 1, 0.0f, 2.0f, 0.0f, 1.0f,
              anim::pack_strip_flags(true, true, anim::StripMask::UpperBody, true, 0.75f));
    const float zero[3]{};
    const float c0[3]{0.2f, 0.4f, 0.6f};
    const float c1[3]{0.8f, 0.6f, 0.2f};
    add_move(*block, 8, 0.0f, Easing::Linear, zero, zero, 1.0f, true, 2.0f, c0);
    add_move(*block, 8, 2.0f, Easing::Linear, zero, zero, 1.0f, true, 4.0f, c1);
    block->moves[0].radius = 200.0f;
    block->moves[1].radius = 600.0f;
    block->moves[0].inner_cone = 10.0f;
    block->moves[1].inner_cone = 30.0f;
    block->moves[0].outer_cone = 40.0f;
    block->moves[1].outer_cone = 80.0f;

    anim::Timeline tl;
    require(anim::decode(*block, tl) && tl.rejected == 0 && tl.strips.size() == 1,
            "masked additive strip and light moves decode");
    const auto& s = tl.strips[0];
    require(s.loop && s.mask == anim::StripMask::UpperBody && s.additive &&
                near(s.weight, 0.75, 0.015),
            "strip mask, additive flag, and weight round-trip through wire flags");
    // Only a strip whose region reaches the legs owns the feet: Full and
    // Lower Body bypass Pin feet while they play; Upper Body, Arms and Head
    // (a wave or a face clip) leave Pin feet in force.
    require(anim::strip_drives_legs(anim::StripMask::Full) &&
                anim::strip_drives_legs(anim::StripMask::LowerBody),
            "a full-body or lower-body strip does not own the legs");
    require(!anim::strip_drives_legs(anim::StripMask::UpperBody) &&
                !anim::strip_drives_legs(anim::StripMask::Arms) &&
                !anim::strip_drives_legs(anim::StripMask::Head) &&
                !anim::strip_drives_legs(s.mask),
            "an upper-body, arms or head strip bypassed Pin feet");

    // Masked override should only touch UpperBody bones (Torso, Head, Arms).
    rig::BoneClass classes[4]{};
    classes[0].role = rig::Role::Pelvis;
    classes[0].region = rig::Region::RightLeg;
    classes[1].region = rig::Region::LeftLeg;
    classes[2].region = rig::Region::Torso;
    classes[3].region = rig::Region::RightArm;
    rig::BoneTransform base[4]{}, over[4]{}, rest[4]{}, out[4]{};
    for (int i = 0; i < 4; ++i) {
        base[i].position[0] = 10.0f;
        over[i].position[0] = 30.0f;
        rest[i].position[0] = 20.0f;
    }
    require(anim::blend_frames_masked(base, over, rest, classes, 4, anim::StripMask::UpperBody,
                                      false, 1.0f, out),
            "blend_frames_masked override succeeds");
    require(near(out[0].position[0], 10.0) && near(out[1].position[0], 10.0) &&
                near(out[2].position[0], 30.0) && near(out[3].position[0], 30.0),
            "UpperBody mask leaves root/leg untouched and overrides spine/arm");

    // Additive blend relative to rest (+10 delta at weight 0.5 -> +5 on UpperBody).
    require(anim::blend_frames_masked(base, over, rest, classes, 4, anim::StripMask::UpperBody,
                                      true, 0.5f, out),
            "blend_frames_masked additive succeeds");
    require(near(out[0].position[0], 10.0) && near(out[1].position[0], 10.0) &&
                near(out[2].position[0], 15.0) && near(out[3].position[0], 15.0),
            "UpperBody additive delta applies only to upper-body bones");

    // B07 & B08: 6-clip stacking + AdditiveRef wire bits + identity-rest additive blend.
    {
        auto b6 = empty_block();
        for (int i = 0; i < 4; ++i) {
            auto& s = b6->strips[b6->header.strip_count++];
            s.uid = 5;
            s.clip_id = std::uint32_t(1000 + i);
            s.start = float(i) * 0.1f;
            s.length = 2.0f;
            s.trim_in = 0.0f;
            s.speed = 1.0f;
            s.flags = anim::pack_strip_flags(
                true, true, i == 0 ? anim::StripMask::Full : anim::StripMask::UpperBody,
                i >= 2, 0.8f,
                i == 2 ? anim::AdditiveRef::ClipFirstFrame
                       : (i == 3 ? anim::AdditiveRef::Identity : anim::AdditiveRef::Bind));
        }
        anim::Timeline tl6;
        require(anim::decode(*b6, tl6) && tl6.strips.size() == 4, "4 overlapping strips decode");
        require(tl6.strips[2].additive_ref == anim::AdditiveRef::ClipFirstFrame &&
                    tl6.strips[3].additive_ref == anim::AdditiveRef::Identity,
                "AdditiveRef wire bits round-trip");
        anim::ClipLayer stack[anim::kMaxActiveClips];
        const std::size_t n = anim::clip_layers(tl6, 5, 1.0, stack, anim::kMaxActiveClips);
        require(n == 4 && stack[0].strip->clip_id == 1000 && stack[3].strip->clip_id == 1003,
                "clip_layers returns all 4 overlapping strips up to kMaxActiveClips");
        // Identity-rest additive blend (rest == nullptr) adds overlay delta directly.
        rig::BoneTransform b_id[4]{}, o_id[4]{}, res_id[4]{};
        for (int i = 0; i < 4; ++i) {
            b_id[i].position[0] = 5.0f;
            o_id[i].position[0] = 4.0f;
        }
        require(anim::blend_frames_masked(b_id, o_id, nullptr, classes, 4,
                                          anim::StripMask::UpperBody, true, 0.5f, res_id),
                "identity-rest additive blend succeeds");
        require(near(res_id[0].position[0], 5.0) && near(res_id[2].position[0], 7.0),
                "identity-rest additive applies +4*0.5 to UpperBody only");
    }

    // Light curve channels 9..14 sample accurately.
    float v = 0.0f;
    require(anim::sample_curve(tl, false, 8, 9, 1.0, v) && near(v, 0.5, 1e-4), "Color R curve");
    require(anim::sample_curve(tl, false, 8, 12, 1.0, v) && near(v, 400.0, 1e-3), "Radius curve");
    require(anim::sample_curve(tl, false, 8, 13, 1.0, v) && near(v, 20.0, 1e-3),
            "Inner cone curve");
    require(anim::sample_curve(tl, false, 8, 14, 1.0, v) && near(v, 60.0, 1e-3),
            "Outer cone curve");
}

void test_cuts_end_and_loop_range() {
    anim::Timeline tl{};
    tl.duration = 10.0f;
    tl.cuts_end = 6.5f;
    require(tl.active(), "camera cuts keep timeline active");
    require(near(anim::content_end(tl), 6.5, 1e-4) && near(anim::playback_end(tl), 6.5, 1e-4),
            "camera cuts extend content_end and playback_end");
    tl.cuts_end = 15.0f;
    require(near(anim::content_end(tl), 10.0, 1e-4), "cuts_end clamps to duration");

    bool ended = false;
    // Loop inside [1.5, 4.0]: advancing past 4.0 wraps back to 1.5 + remainder.
    require(near(anim::advance_playback_range(3.8, 0.5, 1.5, 4.0, 10.0, true, ended), 1.8, 1e-6) &&
                !ended,
            "advance_playback_range wraps into [loop_start, loop_end)");
    // Starting before loop_start wraps cleanly into the range.
    require(near(anim::advance_playback_range(0.5, 0.2, 1.5, 4.0, 10.0, true, ended), 3.2, 1e-6) &&
                !ended,
            "advance_playback_range wraps pre-range clock into [loop_start, loop_end)");
    // Loop off ignores loop_start and stops at loop_end.
    require(near(anim::advance_playback_range(3.8, 0.5, 1.5, 4.0, 10.0, false, ended), 4.0, 1e-6) &&
                ended,
            "advance_playback_range with loop off stops at loop_end");
}

}  // namespace

// The animator-only Root keys like any pose row: position and turn ease
// channel by channel and a one-sided Root eases from rest (the Posed | Bind
// mode is a preset row, which a pose key never carries).
void test_root_keys() {
    rig::Pose a, b;
    b.root_pos = {100.0f, -40.0f, 8.0f};
    b.root_rot = {0.0f, 90.0f, -20.0f};
    rig::Pose mid = anim::blend_pose(a, b, 0.25f);
    require(near(mid.root_pos[0], 25.0) && near(mid.root_pos[1], -10.0) &&
                near(mid.root_pos[2], 2.0) && near(mid.root_rot[1], 22.5) &&
                near(mid.root_rot[2], -5.0),
            "a one-sided Root eases from rest");
    a.root_pos = {20.0f, 0.0f, 0.0f};
    mid = anim::blend_pose(a, b, 0.5f);
    require(near(mid.root_pos[0], 60.0) && near(mid.root_rot[1], 45.0), "a Root lerps");
    require(anim::blend_pose(a, b, 1.0f).root_pos == b.root_pos &&
                anim::blend_pose(a, b, 0.0f).root_pos == a.root_pos,
            "the Root holds its keys at the ends");
    auto block = empty_block();
    add_pose(*block, 4, 0.0f, Easing::Linear, {control_row(rig::Control::HeadYaw, 10.0f)});
    add_pose(*block, 4, 2.0f, Easing::Linear,
             {control_row(rig::Control::HeadYaw, 10.0f),
              {rig::kRootPositionKey, {40.0f, 0.0f, 0.0f}},
              {rig::kRootRotationKey, {0.0f, 60.0f, 0.0f}}});
    anim::Timeline timeline;
    require(anim::decode(*block, timeline), "Root pose keys decode");
    rig::Pose at;
    require(anim::evaluate_pose(timeline, 4, 1.0, at) && near(at.root_pos[0], 20.0) &&
                near(at.root_rot[1], 30.0),
            "Root keys evaluate on the timeline");
    require(anim::evaluate_pose(timeline, 4, 5.0, at) && near(at.root_pos[0], 40.0) &&
                near(at.root_rot[1], 60.0),
            "the last Root key holds");
}

int main() {
    try {
        test_layout();
        test_round_trip();
        test_rejection();
        test_actions();
        test_easing_and_angles();
        test_crossfade();
        test_plan_chain();
        test_root_chain();
        test_pose_slerp();
        test_root_keys();
        test_moves();
        test_curve_channels();
        test_visibility_and_light_shape();
        test_light_softness_keys();
        test_cloth_keys();
        test_playhead_adoption();
        test_playback_end_and_snap();
        test_bezier_easing();
        test_installed_crossfade();
        test_strip_mask_and_light_channels();
        test_cuts_end_and_loop_range();
    } catch (const std::exception& e) {
        std::cerr << "anim_timeline_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("anim_timeline_tests passed (%d checks)\n", gChecks);
    return 0;
}
