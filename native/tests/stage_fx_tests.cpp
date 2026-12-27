// Stage FX core: DLYFX001 layout and decode, the active-cue evaluator, the
// action payload rules and the spawn reconciler over a recording backend.
// Engine-free: no game module, particle call or shared memory is used.
#include "dolly_protocol.hpp"
#include "dolly_stage_fx.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace dolly;
using namespace dolly::stage_fx;

namespace {

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

// dolly/stage_fx.py packs "<4I10f184s>" per cue behind "<8s4I>".
static_assert(offsetof(WireBlock, sequence) == 8, "seqlock sequence at 8");
static_assert(offsetof(WireBlock, cues) == 24, "cues follow the 24-byte header");
static_assert(offsetof(WireCue, start) == 16, "start follows four u32");
static_assert(offsetof(WireCue, position) == 24, "position follows start and duration");
static_assert(offsetof(WireCue, scale) == 48, "scale follows the angles");
static_assert(offsetof(WireCue, path) == 56, "the path follows ten floats");

Cue cue(std::uint32_t id, const char* path, float start, float duration, std::uint32_t uid = 0,
        Anchor anchor = Anchor::Origin) {
    Cue c;
    c.id = id;
    c.uid = uid;
    c.anchor = anchor;
    c.start = start;
    c.duration = duration;
    std::snprintf(c.path, sizeof(c.path), "%s", path);
    return c;
}

Config config_of(std::initializer_list<Cue> cues) {
    Config config;
    for (const Cue& c : cues)
        config.cues[config.count++] = c;
    return config;
}

WireBlock wire_of(const Config& config, std::uint32_t sequence = 2) {
    WireBlock block{};
    require(encode(config, sequence, block), "a valid config encodes");
    return block;
}

void test_paths() {
    require(valid_path("particles/abilities/dynamo/dynamo_singularity.vpcf"), "stock path");
    require(!valid_path(nullptr) && !valid_path(""), "empty path");
    require(!valid_path("models/x.vpcf") && !valid_path("particles/x.vmdl"), "prefix / suffix");
    require(!valid_path("particles/../x.vpcf") && !valid_path("particles//x.vpcf"), "dot-dot, //");
    require(!valid_path("particles\\x.vpcf") && !valid_path("particles/a b.vpcf"), "characters");
    require(!valid_path("particles/.vpcf") && !valid_path("particles/x/.vpcf"), "empty stem");
    std::string longest = "particles/" + std::string(kPathBytes - 1 - 15, 'a') + ".vpcf";
    require(longest.size() == kPathBytes - 1 && valid_path(longest.c_str()), "183 bytes fit");
    std::string too_long = "particles/" + std::string(kPathBytes - 15, 'a') + ".vpcf";
    require(!valid_path(too_long.c_str()), "184 bytes do not");
}

void test_roundtrip_and_rejection() {
    Cue attached = cue(7, "particles/items/heal/heal_burst.vpcf", 1.5f, 2.0f, 4242, Anchor::HandR);
    attached.position[2] = 12.0f;
    attached.scale = 2.0f;
    attached.cp1_radius = 300.0f;
    const Config config =
        config_of({cue(3, "particles/world/fire/fire_large.vpcf", 0.0f, 3.0f), attached});
    const WireBlock block = wire_of(config, 4);
    require(std::memcmp(block.magic, "DLYFX001", 8) == 0 && block.abi == 1 && block.count == 2,
            "header");
    Config out;
    require(decode(block, out) && out.sequence == 4 && out.count == 2, "decode");
    require(out.cues[1].uid == 4242 && out.cues[1].anchor == Anchor::HandR &&
                out.cues[1].position[2] == 12.0f && out.cues[1].cp1_radius == 300.0f &&
                std::strcmp(out.cues[1].path, attached.path) == 0,
            "fields survive");
    require(out.find(7) == &out.cues[1] && !out.find(9), "find by id");

    auto rejects = [&](auto mutate, const char* what) {
        WireBlock bad = block;
        mutate(bad);
        Config untouched;
        untouched.count = 99;
        require(!decode(bad, untouched) && untouched.count == 99, what);
    };
    rejects([](WireBlock& b) { b.magic[7] = '2'; }, "magic");
    rejects([](WireBlock& b) { b.abi = 2; }, "abi");
    rejects([](WireBlock& b) { b.flags = 1; }, "header flags");
    rejects([](WireBlock& b) { b.sequence = 5; }, "odd sequence");
    rejects([](WireBlock& b) { b.count = kMaxCues + 1; }, "count");
    rejects([](WireBlock& b) { b.cues[0].id = 0; }, "id 0");
    rejects([](WireBlock& b) { b.cues[1].id = b.cues[0].id; }, "repeated id");
    rejects([](WireBlock& b) { b.cues[0].anchor = 2; }, "world cue with a body anchor");
    rejects([](WireBlock& b) { b.cues[1].anchor = kAnchorCount; }, "anchor");
    rejects([](WireBlock& b) { b.cues[0].anchor = 6; }, "world cue with a muzzle anchor");
    rejects([](WireBlock& b) { b.cues[1].flags = 1; }, "cue flags");
    rejects([](WireBlock& b) { b.cues[0].duration = 0.05f; }, "short duration");
    rejects([](WireBlock& b) { b.cues[0].start = 301.0f; }, "late start");
    rejects([](WireBlock& b) { b.cues[1].scale = 11.0f; }, "scale");
    rejects([](WireBlock& b) { b.cues[1].cp1_radius = 2001.0f; }, "CP1 radius");
    rejects([](WireBlock& b) { b.cues[1].position[0] = 1001.0f; }, "attached offset");
    rejects([](WireBlock& b) { b.cues[0].position[0] = NAN; }, "non-finite");
    rejects([](WireBlock& b) { std::memcpy(b.cues[0].path, "models/x.vmdl", 14); }, "path");
    WireBlock far = block;
    far.cues[0].position[0] = 50000.0f;  // a world cue may sit anywhere on the map
    require(decode(far, out), "world position");
    Config layered = config;
    layered.cues[1].track = 2;
    WireBlock layered_wire = wire_of(layered);
    require((layered_wire.cues[1].flags & kCueTrackMask) == (2u << kCueTrackShift) &&
                decode(layered_wire, out) && out.cues[1].track == 2 && out.cues[0].track == 0,
            "multi-track FX lane round-trips in WireCue::flags");
    Config empty;
    require(decode(wire_of(empty), out) && out.count == 0, "an empty block clears");
}

void test_evaluator() {
    const Config config = config_of({cue(1, "particles/a/one.vpcf", 1.0f, 2.0f),
                                     cue(2, "particles/a/two.vpcf", 2.5f, 0.5f)});
    require(active_mask(config, 0.99) == 0, "before");
    require(active_mask(config, 1.0) == 1u, "start inclusive");
    require(active_mask(config, 2.75) == 3u, "overlap");
    require(active_mask(config, 3.0) == 0, "end exclusive");
    require(active_mask(config, NAN) == 0, "no time");
    require(std::abs(content_end(config) - 3.0) < 1e-9 && content_end(Config{}) == 0.0, "end");
    require(display_name("particles/abilities/dynamo/dynamo_singularity.vpcf") ==
                "Dynamo Singularity",
            "display name");
    require(display_name("particles/ui/hud_aoe_fx.vpcf") == "HUD AOE FX", "upper tokens");
    anim::Timeline timeline;
    require(!timeline.active(), "an empty timeline idles");
    timeline.fx_end = 3.0f;
    require(timeline.active() && anim::content_end(timeline) >= 3.0, "FX keep the clock alive");
}

void test_actions() {
    const double add_world[7]{0, 0, 1.5, 3, 50000, -20, 64};
    const double add_hand[7]{4242, 4, 0, 3, 0, 0, 8};
    require(valid_action(0, 12, add_world) && valid_action(0, 12, add_hand), "adds");
    require(valid_action(0, double(kAddSentinel), add_world), "the sentinel passes the shape check");
    const double add_far[7]{4242, 4, 0, 3, 1500, 0, 0};
    const double add_anchor[7]{4242, 9, 0, 3, 0, 0, 0};
    const double add_muzzle[7]{4242, 6, 0, 3, 0, 0, 0};
    require(valid_action(0, 12, add_muzzle), "a muzzle anchor adds");
    const double add_short[7]{0, 0, 0, 0.05, 0, 0, 0};
    require(!valid_action(0, 12, add_far) && !valid_action(0, 12, add_anchor) &&
                !valid_action(0, 12, add_short) && !valid_action(0, 1.5, add_world) &&
                !valid_action(0, -1, add_world),
            "bad adds");
    const double move[7]{0, 2.0, 1.5, 0, 0, 0, 0};
    const double del[7]{1, 0, 0, 0, 0, 0, 0};
    const double retarget[7]{2, 4242, 3, 1.5, 120, 0, 0};
    const double retarget_track[7]{2, 4242, 3, 1.5, 120, 3, 0};
    const double retarget_bad_track[7]{2, 4242, 3, 1.5, 120, 8, 0};
    require(valid_action(1, 0, move) && valid_action(1, 31, del) && valid_action(1, 95, del) &&
                valid_action(1, 3, retarget) && valid_action(1, 3, retarget_track) &&
                !valid_action(1, 3, retarget_bad_track),
            "edits");
    const double move_junk[7]{0, 2.0, 1.5, 1, 0, 0, 0};
    const double del_junk[7]{1, 1, 0, 0, 0, 0, 0};
    const double op_bad[7]{9, 0, 0, 0, 0, 0, 0};
    const double retarget_scale[7]{2, 0, 0, 20, 0, 0, 0};
    require(!valid_action(1, 96, del) && !valid_action(1, 0, move_junk) &&
                !valid_action(1, 0, del_junk) && !valid_action(1, 0, op_bad) &&
                !valid_action(1, 0, retarget_scale) && !valid_action(2, 0, del) &&
                !valid_action(1, 0, nullptr),
            "bad edits");
    double nan_pose[7]{1, 0, 0, 0, 0, 0, 0};
    nan_pose[6] = NAN;
    require(!valid_action(1, 0, nan_pose), "non-finite pose");

    // Place (3): an offset or angles (a drag merges with pose[6] 1), or a reset.
    const double offset[7]{3, 12.5, -4, 30, 0, 0, 0};
    const double offset_merge[7]{3, 12.5, -4, 30, 0, 0, 1};
    const double angles[7]{3, 90, -45, 180, 1, 0, 0};
    const double reset[7]{3, 0, 0, 0, 2, 0, 0};
    require(valid_action(1, 4, offset) && valid_action(1, 4, offset_merge) &&
                valid_action(1, 4, angles) && valid_action(1, 4, reset),
            "place edits");
    const double reset_values[7]{3, 1, 0, 0, 2, 0, 0};
    const double place_kind[7]{3, 0, 0, 0, 3, 0, 0};
    const double place_merge[7]{3, 0, 0, 0, 0, 0, 2};
    const double place_junk[7]{3, 0, 0, 0, 0, 1, 0};
    const double angles_far[7]{3, 3601, 0, 0, 1, 0, 0};
    require(!valid_action(1, 4, reset_values) && !valid_action(1, 4, place_kind) &&
                !valid_action(1, 4, place_merge) && !valid_action(1, 4, place_junk) &&
                !valid_action(1, 4, angles_far),
            "bad place edits");
    // Add clip FX (4): value 0, a strip index.
    const double clip_fx[7]{4, 63, 0, 0, 0, 0, 0};
    const double clip_far[7]{4, 64, 0, 0, 0, 0, 0};
    const double clip_junk[7]{4, 1, 1, 0, 0, 0, 0};
    require(valid_action(1, 0, clip_fx) && !valid_action(1, 1, clip_fx) &&
                !valid_action(1, 0, clip_far) && !valid_action(1, 0, clip_junk),
            "clip FX requests");
    // + Muzzle flash (5): value 0, a character uid, a start, a muzzle anchor.
    const double muzzle[7]{5, 4242, 1.5, 6, kMuzzleBurst, 0, 0};
    const double muzzle_r[7]{5, 4242, 1.5, 8, kMuzzleBurst, 0, 0};
    const double muzzle_world[7]{5, 0, 1.5, 6, kMuzzleBurst, 0, 0};
    const double muzzle_hand[7]{5, 4242, 1.5, 4, kMuzzleBurst, 0, 0};
    const double muzzle_short[7]{5, 4242, 1.5, 6, 0.05, 0, 0};
    require(valid_action(1, 0, muzzle) && valid_action(1, 0, muzzle_r) &&
                !valid_action(1, 3, muzzle) && !valid_action(1, 0, muzzle_world) &&
                !valid_action(1, 0, muzzle_hand) && !valid_action(1, 0, muzzle_short),
            "muzzle flash requests");
}

bool near(float a, float b, float tolerance = 1e-3f) {
    return std::abs(a - b) <= tolerance;
}

void test_placement() {
    // A frame turned 90 degrees of yaw: +X (forward) points along world +Y.
    const float base[3]{100, 200, 50};
    const float facing[3]{0, 90, 0};
    float rotation[4]{};
    angles_rotation(facing, rotation);
    Cue c = cue(1, "particles/a/one.vpcf", 0, 1, 7, Anchor::Muzzle);
    c.position[0] = 10;
    float origin[3]{}, turned[3]{};
    require(place_on_frame(base, rotation, c, origin, turned), "places");
    require(near(origin[0], 100) && near(origin[1], 210) && near(origin[2], 50),
            "+X runs along the frame's forward axis");
    require(near(turned[0], 0) && near(turned[1], 90) && near(turned[2], 0),
            "zero cue angles keep the frame's facing");
    c.position[0] = 0;
    c.position[2] = 8;
    c.angles[1] = 90;
    require(place_on_frame(base, rotation, c, origin, turned), "places again");
    require(near(origin[2], 58) && near(origin[0], 100) && near(origin[1], 200),
            "+Z stays up under a yaw");
    require(near(turned[1], 180) || near(turned[1], -180), "the cue's yaw adds to the frame's");
    // A pitched frame: +X tilts down (Source pitch), so the offset dips.
    const float pitched[3]{90, 0, 0};
    angles_rotation(pitched, rotation);
    c.position[0] = 10;
    c.position[2] = 0;
    c.angles[1] = 0;
    require(place_on_frame(base, rotation, c, origin, turned), "places pitched");
    require(near(origin[0], 100) && near(origin[2], 40), "a pitched barrel points down");
    const float bad[4]{NAN, 0, 0, 1};
    require(!place_on_frame(base, bad, c, origin, turned), "a non-finite frame is refused");
    require(is_muzzle(Anchor::MuzzleL) && !is_muzzle(Anchor::HandR) &&
                kAnchorCount == 9 && std::string(kAnchorLabels[6]) == "Muzzle",
            "muzzle anchors follow Hand L");
    Config decoded;
    const WireBlock block =
        wire_of(config_of({cue(3, "particles/weapon_fx/haze/haze_muzzle_flash.vpcf", 1.0f,
                               kMuzzleBurst, 77, Anchor::MuzzleR)}));
    require(decode(block, decoded) && decoded.cues[0].anchor == Anchor::MuzzleR,
            "an attached muzzle cue round-trips");
}

void test_body_anchor_rotation() {
    // A hand bone pitched 90 degrees (its +X points down) on a root at the
    // origin facing +X. Equal roots keep the bone frame exactly.
    const float root_position[3]{0, 0, 0};
    const float root_facing[3]{0, 0, 0};
    float root_rotation[4]{};
    angles_rotation(root_facing, root_rotation);
    const float bone_position[3]{10, -5, 42};
    const float bone_angles[3]{90, 0, 0};
    float bone_rotation[4]{};
    angles_rotation(bone_angles, bone_rotation);
    float base[3]{}, rotation[4]{};
    require(rebase_frame(root_position, root_rotation, root_position, root_rotation, bone_position,
                         bone_rotation, base, rotation),
            "rebases on an equal root");
    require(near(base[0], 10) && near(base[1], -5) && near(base[2], 42),
            "an equal root keeps the bone's position");
    float dot = 0;
    for (int i = 0; i < 4; ++i)
        dot += rotation[i] * bone_rotation[i];
    require(near(std::abs(dot), 1), "an equal root keeps the bone's rotation");
    // The bone's rotation reaches the cue: +X offset follows the pitched
    // bone (down), not the character's facing (forward).
    Cue c = cue(1, "particles/a/one.vpcf", 0, 1, 7, Anchor::HandR);
    c.position[0] = 10;
    float origin[3]{}, turned[3]{};
    require(place_on_frame(base, rotation, c, origin, turned), "places on the hand");
    require(near(origin[0], 10) && near(origin[1], -5) && near(origin[2], 32),
            "a hand cue's offset runs along the bone's +X");
    require(near(turned[0], 90), "a hand cue turns with the bone");
    // The shown root moved and turned 90 degrees of yaw since the solve: the
    // bone's offset and turn ride along.
    const float shown_position[3]{100, 200, 0};
    const float shown_facing[3]{0, 90, 0};
    float shown_rotation[4]{};
    angles_rotation(shown_facing, shown_rotation);
    const float flat[3]{0, 0, 0};
    angles_rotation(flat, bone_rotation);
    require(rebase_frame(root_position, root_rotation, shown_position, shown_rotation,
                         bone_position, bone_rotation, base, rotation),
            "rebases on a turned root");
    require(near(base[0], 105) && near(base[1], 210) && near(base[2], 42),
            "the bone's offset turns with the shown root");
    c.position[0] = 0;
    require(place_on_frame(base, rotation, c, origin, turned), "places on the turned hand");
    require(near(turned[1], 90), "the bone's turn follows the shown root's yaw");
    // Refusals leave the outputs untouched.
    const float zero[4]{0, 0, 0, 0};
    const float bad[4]{NAN, 0, 0, 1};
    base[0] = 7;
    require(!rebase_frame(root_position, zero, shown_position, shown_rotation, bone_position,
                          bone_rotation, base, rotation),
            "a zero-length root rotation is refused");
    require(!rebase_frame(root_position, root_rotation, shown_position, shown_rotation,
                          bone_position, bad, base, rotation),
            "a non-finite bone rotation is refused");
    require(base[0] == 7, "a refusal leaves the outputs untouched");

    // The animator's Root (offset 30 u along +X, turned 90 degrees of yaw)
    // moves the solved hand. Rebased on the object's own frame (RigInfo
    // object_position / object_rotation) the hand keeps the Root's offset
    // and turn on the shown object; rebased on the rig's world root (object
    // * Root) both would cancel and the effect would sit on the bare object.
    {
        const float object_position[3]{0, 0, 0};
        float object_rotation[4]{};
        angles_rotation(flat, object_rotation);
        // Hand at the Root: object + (30, 0, 0), then the Root's yaw 90 turns
        // its rig-local (0, -5, 42) onto (5, 0, 42).
        const float hand_position[3]{35, 0, 42};
        const float hand_facing[3]{0, 90, 0};
        float hand_rotation[4]{};
        angles_rotation(hand_facing, hand_rotation);
        const float moved_position[3]{100, 0, 0};
        require(rebase_frame(object_position, object_rotation, moved_position, object_rotation,
                             hand_position, hand_rotation, base, rotation),
                "rebases a Root-moved hand on the object frame");
        require(near(base[0], 135) && near(base[1], 0) && near(base[2], 42),
                "the object-frame rebase lost the Root's offset");
        Cue at_hand = cue(1, "particles/a/one.vpcf", 0, 1, 7, Anchor::HandR);
        require(place_on_frame(base, rotation, at_hand, origin, turned) && near(turned[1], 90),
                "the object-frame rebase lost the Root's turn");
        // The old rebase against the rig's world root cancels the Root.
        const float world_root_position[3]{30, 0, 0};
        float world_root_rotation[4]{};
        angles_rotation(hand_facing, world_root_rotation);
        require(rebase_frame(world_root_position, world_root_rotation, moved_position,
                             object_rotation, hand_position, hand_rotation, base, rotation) &&
                    near(base[0], 100) && near(base[1], -5),
                "the world-root rebase is expected to cancel the Root (regression guard)");
    }
}

struct Recorder final : Backend {
    bool is_ready = true;
    std::uintptr_t token = 1;
    bool refuse = false;
    int next = 10;
    std::vector<std::string> log;
    std::vector<int> soft_releases;
    std::vector<int> hard_releases;
    bool ready() noexcept override { return is_ready; }
    std::uintptr_t manager_token() noexcept override { return is_ready ? token : 0; }
    int create(const char* path) noexcept override {
        log.push_back(std::string("create ") + path);
        return refuse ? -1 : next++;
    }
    void transform(int handle, const float origin[3], const float[3]) noexcept override {
        char text[64];
        std::snprintf(text, sizeof(text), "move %d %.0f", handle, origin[0]);
        log.push_back(text);
    }
    void control(int handle, int point, const float value[3]) noexcept override {
        char text[64];
        std::snprintf(text, sizeof(text), "cp%d %d %.0f %.1f %.1f", point, handle, value[0],
                      value[1], value[2]);
        log.push_back(text);
    }
    void release(int handle) noexcept override {
        hard_releases.push_back(handle);
        log.push_back("release " + std::to_string(handle));
    }
    void release_soft(int handle) noexcept override {
        soft_releases.push_back(handle);
        log.push_back("release " + std::to_string(handle));
    }
    void simulate_paused(int handle, float dt) noexcept override {
        char text[64];
        std::snprintf(text, sizeof(text), "sim %d %.4f", handle, double(dt));
        log.push_back(text);
    }
    std::size_t count(const std::string& prefix) const {
        std::size_t n = 0;
        for (const auto& line : log)
            n += line.compare(0, prefix.size(), prefix) == 0 ? 1u : 0u;
        return n;
    }
};

bool place(void* context, const Cue& c, double, float origin[3], float angles[3]) noexcept {
    const bool* target_present = static_cast<const bool*>(context);
    if (c.uid && !*target_present)
        return false;
    for (int i = 0; i < 3; ++i) {
        origin[i] = c.position[i] + (c.uid ? 100.0f : 0.0f);
        angles[i] = c.angles[i];
    }
    return true;
}

void test_reconciler() {
    Cue a = cue(1, "particles/a/one.vpcf", 1.0f, 2.0f);
    a.position[0] = 5.0f;
    Cue b = cue(2, "particles/a/two.vpcf", 2.0f, 1.0f, 77, Anchor::Head);
    b.cp1_radius = 250.0f;
    b.scale = 1.5f;
    Config config = config_of({a, b});
    bool target = true;
    Recorder backend;
    Reconciler fx;

    fx.frame(backend, &config, 0.5, true, false, place, &target);
    require(backend.log.empty() && fx.live_handles() == 0, "nothing before a cue");
    fx.frame(backend, &config, 1.0, true, false, place, &target);
    require(backend.count("create particles/a/one.vpcf") == 1 && backend.count("move 10 5") == 1,
            "spawn at start, CP0 placed");
    fx.frame(backend, &config, 1.5, true, false, place, &target);
    require(backend.count("create") == 1 && backend.count("move 10") == 2, "no respawn");
    fx.frame(backend, &config, 2.0, true, false, place, &target);
    require(backend.count("create particles/a/two.vpcf") == 1 && backend.count("move 11 100") == 1 &&
                backend.count("cp") == 0,
            "attached cue rides its target; no size spec writes no control point");
    fx.frame(backend, &config, 3.0, true, false, place, &target);
    require(backend.count("release 10") == 1 && backend.count("release 11") == 1 &&
                fx.live_handles() == 0,
            "end exclusive releases both");

    // A rewind restarts what is live.
    backend.log.clear();
    fx.frame(backend, &config, 1.2, true, false, place, &target);
    fx.frame(backend, &config, 2.5, true, false, place, &target);
    fx.frame(backend, &config, 1.4, true, false, place, &target);
    require(backend.count("release") == 2 && backend.count("create") == 3 &&
                fx.diagnostics().rewinds == 1,
            "rewind releases, then the next frame respawns");
    // Small backward jitter does not.
    const auto creates = backend.count("create");
    fx.frame(backend, &config, 1.38, true, false, place, &target);
    require(backend.count("create") == creates, "jitter within tolerance");

    // Seeking or pausing releases.
    fx.frame(backend, &config, 1.5, true, true, place, &target);
    require(fx.live_handles() == 0, "seek releases");
    fx.frame(backend, &config, 1.5, true, false, place, &target);
    require(fx.live_handles() == 1, "respawn after the seek");
    fx.frame(backend, &config, 1.5, false, false, place, &target);
    require(fx.live_handles() == 0, "pause releases");

    // A missing target delays the spawn; identity changes restart.
    backend.log.clear();
    target = false;
    fx.frame(backend, &config, 2.2, true, false, place, &target);
    require(backend.count("create particles/a/two.vpcf") == 0 && fx.live_handles() == 1,
            "missing target delays the spawn");
    target = true;
    fx.frame(backend, &config, 2.3, true, false, place, &target);
    require(backend.count("create particles/a/two.vpcf") == 1, "target back spawns");
    const std::string b_handle = std::to_string(backend.next - 1);
    Config retimed = config;
    retimed.cues[1].scale = 3.0f;
    fx.frame(backend, &retimed, 2.4, true, false, place, &target);
    require(backend.count("create") == 2 && backend.count("cp") == 0,
            "a size edit keeps a fixed-size effect and writes nothing");
    Config moved = retimed;
    moved.cues[1].anchor = Anchor::HandL;
    fx.frame(backend, &moved, 2.5, true, false, place, &target);
    require(backend.count("release " + b_handle) == 1 && backend.count("create") == 3,
            "a new anchor restarts the effect");
    Config removed = config_of({a});
    fx.frame(backend, &removed, 2.6, true, false, place, &target);
    require(fx.live_handles() == 1, "a deleted cue releases its effect");

    // A refused create latches until the cue leaves.
    Recorder refusing;
    refusing.refuse = true;
    Reconciler latched;
    latched.frame(refusing, &config, 1.0, true, false, place, &target);
    latched.frame(refusing, &config, 1.1, true, false, place, &target);
    require(refusing.count("create") == 1 && latched.diagnostics().failures == 1 &&
                latched.live_handles() == 0,
            "a failed create is not retried every frame");

    // No particle manager or swapped manager token: handles are forgotten, never released.
    Recorder gone;
    Reconciler map_change;
    map_change.frame(gone, &config, 1.0, true, false, place, &target);
    gone.is_ready = false;
    map_change.frame(gone, &config, 1.1, true, false, place, &target);
    require(gone.count("release") == 0 && map_change.live_handles() == 0,
            "a map change forgets every handle");
    gone.is_ready = true;
    map_change.frame(gone, &config, 1.2, true, false, place, &target);
    require(gone.count("create") == 2, "the effect returns with the manager");
    // A map reload that swaps the particle manager directly (no null frame between).
    gone.token = 2;
    map_change.frame(gone, &config, 1.3, true, false, place, &target);
    require(gone.count("release") == 0 && gone.count("create") == 3 &&
                map_change.live_handles() == 1,
            "a swapped manager token forgets old handles without releasing them");
    // stop_all while the manager is gone also forgets rather than releasing stale handles.
    gone.is_ready = false;
    map_change.stop_all(gone);
    require(gone.count("release") == 0 && map_change.live_handles() == 0,
            "stop_all without a manager forgets handles");

    // Natural cue end soft-stops so live particles fade out cleanly, while
    // rewind / seek / pause / stop_all still cut off immediately.
    {
        Recorder soft_rec;
        Reconciler soft_fx;
        soft_fx.frame(soft_rec, &config, 1.5, true, false, place, &target);
        soft_fx.frame(soft_rec, &config, 3.05, true, false, place, &target);
        require(soft_rec.soft_releases.size() == 1 && soft_rec.hard_releases.empty(),
                "natural cue end uses release_soft for fade-out tail");
        soft_fx.frame(soft_rec, &config, 1.5, true, false, place, &target);
        soft_fx.frame(soft_rec, &config, 1.5, true, true, place, &target);
        require(soft_rec.hard_releases.size() == 1 && soft_rec.soft_releases.size() == 1,
                "seeking uses immediate release");
    }

    // Teardown.
    Recorder last;
    Reconciler session;
    session.frame(last, &config, 2.1, true, false, place, &target);
    session.stop_all(last);
    const Diagnostics counts = session.diagnostics();
    require(last.count("release") == 2 && last.hard_releases.size() == 2 &&
                last.soft_releases.empty() && counts.starts == 2 && counts.stops == 2 &&
                counts.active_count == 0,
            "stop_all releases every owned effect immediately");
}

// A path -> size spec table standing in for the clip worker's cache.
struct SpecTable {
    struct Row {
        std::string path;
        SpecState state;
        SizeSpec spec;
    };
    std::vector<Row> rows;
    int calls = 0;
    static SpecState lookup(void* context, const char* path, SizeSpec& out) noexcept {
        auto* table = static_cast<SpecTable*>(context);
        ++table->calls;
        for (const Row& row : table->rows)
            if (row.path == path) {
                out = row.spec;
                return row.state;
            }
        return SpecState::Failed;
    }
};

SizeSpec spec_of(int cp, float x, float y, float z, std::uint32_t axes) {
    SizeSpec spec;
    spec.resizable = true;
    spec.cp_index = cp;
    spec.base_value[0] = x;
    spec.base_value[1] = y;
    spec.base_value[2] = z;
    spec.scale_axes = axes;
    return spec;
}

void test_size() {
    // Dynamo Singularity: CP1 = (radius 350, duration 5, 1); only X is a size.
    const SizeSpec dynamo = spec_of(1, 350.0f, 5.0f, 1.0f, 0x1);
    Cue c = cue(1, "particles/abilities/dynamo/dynamo_singularity.vpcf", 0.0f, 3.0f);
    float v[3]{};
    require(size_control(dynamo, c, v) && v[0] == 350.0f && v[1] == 5.0f && v[2] == 1.0f,
            "100% sends the authored value");
    c.scale = 2.0f;
    require(size_control(dynamo, c, v) && v[0] == 700.0f && v[1] == 5.0f && v[2] == 1.0f,
            "size scales X only; the duration and Z stay authored");
    c.scale = 1.5f;
    c.cp1_radius = 250.0f;
    require(size_control(dynamo, c, v) && v[0] == 375.0f && v[1] == 5.0f,
            "a saved CP1 radius is the base X");
    const SizeSpec cp2 = spec_of(2, 40.0f, 0.0f, 0.0f, 0x1);
    require(size_control(cp2, c, v) && v[0] == 60.0f, "a CP1 radius never feeds another CP");
    require(size_control(spec_of(1, 10.0f, 20.0f, 30.0f, 0x7), c, v) && v[0] == 375.0f &&
                v[1] == 30.0f && v[2] == 45.0f,
            "every size axis scales");
    require(!size_control(SizeSpec{}, c, v), "a fixed-size effect sends nothing");
    SizeSpec bad = dynamo;
    bad.cp_index = 0;
    require(!size_control(bad, c, v), "CP0 (the origin) is never a size");
    bad.cp_index = 4;
    require(!size_control(bad, c, v), "past CP3 is never a size");
    bad = dynamo;
    bad.scale_axes = 0;
    require(!size_control(bad, c, v), "no size axis sends nothing");

    SpecTable table;
    table.rows.push_back({"particles/a/ring.vpcf", SpecState::Loading, dynamo});
    table.rows.push_back({"particles/a/beam.vpcf", SpecState::Ready, SizeSpec{}});
    table.rows.push_back({"particles/a/ball.vpcf", SpecState::Ready, spec_of(3, 64, 0, 0, 0x1)});
    Cue ring = cue(1, "particles/a/ring.vpcf", 0.0f, 10.0f);
    Cue beam = cue(2, "particles/a/beam.vpcf", 0.0f, 10.0f);
    beam.cp1_radius = 300.0f;  // a cue saved before: must never move a beam end
    beam.scale = 2.0f;
    Cue gone = cue(3, "particles/a/unknown.vpcf", 0.0f, 10.0f);
    Cue ball = cue(4, "particles/a/ball.vpcf", 0.0f, 10.0f);
    Config config = config_of({ring, beam, gone, ball});
    bool target = true;
    Recorder backend;
    Reconciler fx;
    fx.frame(backend, &config, 0.1, true, false, place, &target, SpecTable::lookup, &table);
    require(backend.count("create particles/a/ring.vpcf") == 0,
            "a loading spec delays the spawn");
    require(backend.count("create particles/a/beam.vpcf") == 1 &&
                backend.count("create particles/a/unknown.vpcf") == 1,
            "fixed-size and unreadable effects spawn at once");
    require(backend.count("cp1") == 0, "a fixed-size effect never gets CP1, legacy radius or not");
    require(backend.count("cp3 12 64 0.0 0.0") == 1, "a CP3 size spec writes CP3 at 100%");
    table.rows[0].state = SpecState::Ready;
    fx.frame(backend, &config, 0.2, true, false, place, &target, SpecTable::lookup, &table);
    require(backend.count("create particles/a/ring.vpcf") == 1 &&
                backend.count("cp1 13 350 5.0 1.0") == 1,
            "the authored CP1 is sent at 100%");
    fx.frame(backend, &config, 0.3, true, false, place, &target, SpecTable::lookup, &table);
    require(backend.count("cp1 13 350 5.0 1.0") == 2 && backend.count("create") == 4,
            "the size control point is held every frame");
    Config bigger = config;
    bigger.cues[0].scale = 2.0f;
    bigger.cues[1].scale = 3.0f;
    fx.frame(backend, &bigger, 0.4, true, false, place, &target, SpecTable::lookup, &table);
    require(backend.count("release 13") == 1 && backend.count("create particles/a/ring.vpcf") == 2 &&
                backend.count("cp1 14 700 5.0 1.0") == 1,
            "a size change restarts a resizable effect at its new size");
    require(backend.count("create particles/a/beam.vpcf") == 1 && backend.count("cp1") == 3,
            "a size change keeps a fixed-size effect and still writes nothing");
    require(table.calls >= 16, "every cue's spec is asked for each frame");
}

void test_preview_lifecycle() {
    Recorder backend;
    PreviewController preview;

    auto req = [](bool active, const char* path, float x, float y, float z) {
        PreviewRequest r{};
        r.active = active;
        r.origin[0] = x;
        r.origin[1] = y;
        r.origin[2] = z;
        r.angles[0] = 0.0f;
        r.angles[1] = 45.0f;
        r.angles[2] = 0.0f;
        if (path)
            std::snprintf(r.path, sizeof(r.path), "%s", path);
        return r;
    };

    // 1. Hover enter spawns one reserved preview handle.
    preview.frame(backend, req(true, "particles/abilities/dynamo/dynamo_singularity.vpcf",
                               100.0f, 200.0f, 50.0f));
    require(preview.has_live_handle(), "hover enter creates live handle");
    const int h1 = preview.live_handle();
    require(backend.count("create particles/abilities/dynamo/dynamo_singularity.vpcf") == 1,
            "single create on hover enter");
    require(backend.count("move ") == 1, "transform applied on hover enter");

    // 2. Hover stay updates transform without re-creating.
    preview.frame(backend, req(true, "particles/abilities/dynamo/dynamo_singularity.vpcf",
                               110.0f, 205.0f, 52.0f));
    require(preview.live_handle() == h1, "hover stay reuses handle");
    require(backend.count("create") == 1 && backend.count("release") == 0,
            "no churn on hover stay");
    require(backend.count("move ") == 2, "transform updates on hover stay");

    // 3. Hover switch immediately destroys old handle and spawns new handle.
    preview.frame(backend, req(true, "particles/environment/creep_campfire.vpcf",
                               120.0f, 210.0f, 54.0f));
    require(preview.has_live_handle() && preview.live_handle() != h1,
            "hover switch replaces handle");
    const int h2 = preview.live_handle();
    require(backend.count("release " + std::to_string(h1)) == 1,
            "old handle released on hover switch");
    require(backend.count("create particles/environment/creep_campfire.vpcf") == 1,
            "new handle created on hover switch");
    require(preview.diagnostics().switches == 1 && preview.diagnostics().starts == 2 &&
                preview.diagnostics().stops == 1,
            "diagnostics track switch");

    // 4. Hover exit immediately destroys handle (zero leaks).
    preview.frame(backend, req(false, nullptr, 0.0f, 0.0f, 0.0f));
    require(!preview.has_live_handle(), "hover exit leaves no live handle");
    require(backend.count("release " + std::to_string(h2)) == 1,
            "handle released on hover exit");
    require(preview.diagnostics().stops == 2 && !preview.diagnostics().active,
            "diagnostics inactive after hover exit");

    // 5. Panel close / tab switch teardown via clear().
    preview.frame(backend, req(true, "particles/environment/candle_flame.vpcf", 1.0f, 2.0f, 3.0f));
    require(preview.has_live_handle(), "re-enter creates handle");
    const int h3 = preview.live_handle();
    preview.clear(backend);
    require(!preview.has_live_handle(), "clear destroys live handle");
    require(backend.count("release " + std::to_string(h3)) == 1, "clear releases handle");

    // 6. Invalid path or non-finite origin tears down active handle and refuses spawn.
    preview.frame(backend, req(true, "particles/environment/candle_flame.vpcf", 1.0f, 2.0f, 3.0f));
    const int h4 = preview.live_handle();
    preview.frame(backend, req(true, "particles/environment/candle_flame.vpcf", NAN, 0.0f, 0.0f));
    require(!preview.has_live_handle() && backend.count("release " + std::to_string(h4)) == 1,
            "non-finite origin releases live handle");
    preview.frame(backend, req(true, "models/not_a_particle.vmdl", 0.0f, 0.0f, 0.0f));
    require(!preview.has_live_handle(), "invalid path never spawns");

    // 7. Create failure is recorded once without per-frame spam.
    backend.refuse = true;
    preview.frame(backend, req(true, "particles/environment/altar_portal.vpcf", 0.0f, 0.0f, 0.0f));
    preview.frame(backend, req(true, "particles/environment/altar_portal.vpcf", 0.0f, 0.0f, 0.0f));
    require(!preview.has_live_handle() && preview.diagnostics().failures == 1,
            "failed path is not spammed every frame");
    backend.refuse = false;

    // 8. Map reload (manager token swap) forgets stale handle without releasing on dead manager.
    preview.frame(backend, req(true, "particles/environment/candle_flame.vpcf", 5.0f, 6.0f, 7.0f));
    const int h5 = preview.live_handle();
    const std::size_t releases_before = backend.count("release");
    backend.token = 2u;
    preview.frame(backend, req(true, "particles/environment/candle_flame.vpcf", 5.0f, 6.0f, 7.0f));
    require(preview.has_live_handle() && preview.live_handle() != h5,
            "map reload respawns cleanly on new manager");
    require(backend.count("release") == releases_before,
            "stale handle from old manager is forgotten, never released");
    preview.clear(backend);
    require(!preview.has_live_handle(), "final teardown leaves zero leaked handles");
}

// DLYFX002 layout and offset parity with dolly/stage_fx.py ("<8s6I>" + 128*"<8I>" + 512*"<4f>").
static_assert(offsetof(CpWireBlock, sequence) == 8, "DLYFX002 seqlock sequence at 8");
static_assert(offsetof(CpWireBlock, track_count) == 20, "track_count at 20");
static_assert(offsetof(CpWireBlock, key_count) == 24, "key_count at 24");
static_assert(offsetof(CpWireBlock, tracks) == 32, "tracks follow 32-byte header");
static_assert(offsetof(CpWireBlock, keys) == 32 + kMaxCpTracks * 32, "keys follow 128 tracks");
static_assert(offsetof(CpWireTrack, target_uid) == 12, "target_uid at 12");
static_assert(offsetof(CpWireTrack, first_key) == 20, "first_key at 20");
static_assert(offsetof(CpWireKey, value) == 4, "value follows t");
static_assert(kEditorStageFxCpOffset == 2297856 && kEditorStageFxCpPageBytes == 16384 &&
                  kEditorStageConstraintsOffset == 2314240 && kMappingBytes == 2531328,
              "DLYFX002 appended cleanly after SCENE_FX_FILTER_MAPPING_BYTES");

void test_multicp_wire_and_eval() {
    CpConfig cfg{};
    cfg.track_count = 2;
    cfg.key_count = 5;
    // Track 0: cue 7, CP1 linear (0s -> (10,20,30), 2s -> (50,60,70))
    cfg.tracks[0].cue_id = 7;
    cfg.tracks[0].cp_index = 1;
    cfg.tracks[0].interp = CpInterp::Linear;
    cfg.tracks[0].first_key = 0;
    cfg.tracks[0].key_count = 2;
    cfg.keys[0] = {0.0f, {10.0f, 20.0f, 30.0f}};
    cfg.keys[1] = {2.0f, {50.0f, 60.0f, 70.0f}};
    // Track 1: cue 7, CP2 cubic (0s -> 0, 1s -> 10, 2s -> 0) + target_uid 42 on Chest
    cfg.tracks[1].cue_id = 7;
    cfg.tracks[1].cp_index = 2;
    cfg.tracks[1].interp = CpInterp::Cubic;
    cfg.tracks[1].target_uid = 42;
    cfg.tracks[1].target_anchor = Anchor::Chest;
    cfg.tracks[1].first_key = 2;
    cfg.tracks[1].key_count = 3;
    cfg.keys[2] = {0.0f, {0.0f, 0.0f, 0.0f}};
    cfg.keys[3] = {1.0f, {10.0f, 0.0f, 0.0f}};
    cfg.keys[4] = {2.0f, {0.0f, 0.0f, 0.0f}};

    CpWireBlock wire{};
    require(encode_cp(cfg, 6, wire), "encode_cp succeeds");
    require(std::memcmp(wire.magic, "DLYFX002", 8) == 0 && wire.abi == 1 && wire.track_count == 2 &&
                wire.key_count == 5,
            "DLYFX002 header fields");
    CpConfig decoded{};
    require(decode_cp(wire, decoded) && decoded.sequence == 6 && decoded.track_count == 2 &&
                decoded.key_count == 5,
            "decode_cp succeeds");
    const CpTrack* tr1 = decoded.find_track(7, 1);
    const CpTrack* tr2 = decoded.find_track(7, 2);
    require(tr1 && tr2 && !decoded.find_track(7, 3) && !decoded.find_track(8, 1), "find_track");
    require(tr2->target_uid == 42 && tr2->target_anchor == Anchor::Chest &&
                tr2->interp == CpInterp::Cubic,
            "track metadata survives");

    // Linear interpolation + clamping
    float v[3]{};
    require(evaluate_cp_track(*tr1, decoded, -1.0, v) && near(v[0], 10.0f) && near(v[1], 20.0f),
            "clamp before first key");
    require(evaluate_cp_track(*tr1, decoded, 1.0, v) && near(v[0], 30.0f) && near(v[1], 40.0f) &&
                near(v[2], 50.0f),
            "linear midpoint");
    require(evaluate_cp_track(*tr1, decoded, 5.0, v) && near(v[0], 50.0f) && near(v[2], 70.0f),
            "clamp after last key");
    require(!evaluate_cp_track(*tr1, decoded, NAN, v), "reject non-finite time");

    // Cubic Catmull-Rom interpolation passes through keys and stays smooth between them
    require(evaluate_cp_track(*tr2, decoded, 0.0, v) && near(v[0], 0.0f), "cubic k0");
    require(evaluate_cp_track(*tr2, decoded, 1.0, v) && near(v[0], 10.0f), "cubic k1");
    require(evaluate_cp_track(*tr2, decoded, 2.0, v) && near(v[0], 0.0f), "cubic k2");
    require(evaluate_cp_track(*tr2, decoded, 0.5, v) && v[0] > 4.0f && v[0] < 7.0f,
            "cubic midpoint smooth");

    // Rejection cases
    auto rejects = [&](auto mutate, const char* what) {
        CpWireBlock bad = wire;
        mutate(bad);
        CpConfig untouched{};
        untouched.track_count = 77;
        require(!decode_cp(bad, untouched) && untouched.track_count == 77, what);
    };
    rejects([](CpWireBlock& b) { b.magic[7] = '1'; }, "bad magic");
    rejects([](CpWireBlock& b) { b.abi = 2; }, "bad abi");
    rejects([](CpWireBlock& b) { b.flags = 1; }, "bad flags");
    rejects([](CpWireBlock& b) { b.reserved = 1; }, "bad reserved");
    rejects([](CpWireBlock& b) { b.sequence = 7; }, "odd sequence");
    rejects([](CpWireBlock& b) { b.track_count = kMaxCpTracks + 1; }, "too many tracks");
    rejects([](CpWireBlock& b) { b.key_count = kMaxCpKeys + 1; }, "too many keys");
    rejects([](CpWireBlock& b) { b.tracks[0].cue_id = 0; }, "zero cue_id");
    rejects([](CpWireBlock& b) { b.tracks[0].cp_index = kCpCount; }, "cp_index out of range");
    rejects([](CpWireBlock& b) { b.tracks[0].interp = kCpInterpCount; }, "interp out of range");
    rejects([](CpWireBlock& b) { b.tracks[0].target_anchor = 2; }, "world track with body anchor");
    rejects([](CpWireBlock& b) { b.tracks[1].cp_index = 1; }, "duplicate (cue_id, cp_index)");
    rejects([](CpWireBlock& b) { b.tracks[0].key_count = 0; }, "empty world track");
    rejects([](CpWireBlock& b) { b.keys[1].t = 0.0f; }, "non-increasing key times");
    rejects([](CpWireBlock& b) { b.keys[0].value[1] = NAN; }, "non-finite key value");

    // CP editor action validation
    const double cp_key_ok[7]{kEditCpKey, 2, 1.5, 100, -50, 25, 1};
    const double cp_key_bad_cp[7]{kEditCpKey, 4, 1.5, 0, 0, 0, 0};
    const double cp_tr_set[7]{kEditCpTrack, 1, kCpTrackSet, 1, 42, 2, 0};
    const double cp_tr_world_anchor[7]{kEditCpTrack, 1, kCpTrackSet, 0, 0, 2, 0};
    const double cp_tr_del[7]{kEditCpTrack, 1, kCpTrackDeleteKey, 1.5, 0, 0, 0};
    const double cp_tr_clear[7]{kEditCpTrack, 3, kCpTrackClear, 0, 0, 0, 0};
    require(valid_action(1, 0, cp_key_ok) && !valid_action(1, 0, cp_key_bad_cp) &&
                valid_action(1, 0, cp_tr_set) && !valid_action(1, 0, cp_tr_world_anchor) &&
                valid_action(1, 0, cp_tr_del) && valid_action(1, 0, cp_tr_clear),
            "CP editor actions validate");
}

bool resolve_test_target(void*, std::uint32_t uid, Anchor anchor, double,
                         float origin[3]) noexcept {
    if (uid != 99)
        return false;
    origin[0] = 500.0f;
    origin[1] = 200.0f;
    origin[2] = anchor == Anchor::Chest ? 58.0f : 0.0f;
    return true;
}

void test_multicp_reconciler_dispatch() {
    Cue beam = cue(11, "particles/abilities/bebop/bebop_beam.vpcf", 1.0f, 4.0f);
    beam.cp1_radius = 150.0f;
    const Config cfg = config_of({beam});

    CpConfig cp{};
    cp.track_count = 4;
    cp.key_count = 5;
    // CP0: static key (1, 2, 3)
    cp.tracks[0] = {11, 0, CpInterp::Linear, 0, Anchor::Origin, 0, 1};
    cp.keys[0] = {0.0f, {1.0f, 2.0f, 3.0f}};
    // CP1: linear curve 0s -> (100, 0, 0) to 2s -> (300, 0, 0); at t=2.0 (local_t=1.0) => (200, 0, 0)
    cp.tracks[1] = {11, 1, CpInterp::Linear, 0, Anchor::Origin, 1, 2};
    cp.keys[1] = {0.0f, {100.0f, 0.0f, 0.0f}};
    cp.keys[2] = {2.0f, {300.0f, 0.0f, 0.0f}};
    // CP2: target_uid 99 Chest (500, 200, 58) with zero keys -> direct target position
    cp.tracks[2] = {11, 2, CpInterp::Linear, 99, Anchor::Chest, 3, 0};
    // CP3: target_uid 99 Origin (500, 200, 0) + offset key (0, 10, 20) -> (500, 210, 20)
    cp.tracks[3] = {11, 3, CpInterp::Linear, 99, Anchor::Origin, 3, 2};
    cp.keys[3] = {0.0f, {0.0f, 10.0f, 20.0f}};
    cp.keys[4] = {2.0f, {0.0f, 10.0f, 20.0f}};

    auto beam_size = [](void*, const char*, SizeSpec& out) noexcept {
        out.resizable = true;
        out.cp_index = 1;
        out.base_value[0] = 100.0f;
        out.scale_axes = 1u;
        return SpecState::Ready;
    };

    Recorder backend;
    Reconciler reconciler;
    bool present = true;
    // Frame with DLYFX002 active: CP0..CP3 all dispatched, and CP1 curve wins over SizeSpec.
    reconciler.frame(backend, &cfg, 2.0, true, false, place, &present, beam_size, nullptr, &cp,
                     resolve_test_target);
    require(backend.count("cp0 10 1 2.0 3.0") == 1, "CP0 dispatched");
    require(backend.count("cp1 10 200 0.0 0.0") == 1, "CP1 curve dispatched (overrides size_control)");
    require(backend.count("cp1 10 150 0.0 0.0") == 0, "SizeSpec does not clobber explicit CP1 track");
    require(backend.count("cp2 10 500 200.0 58.0") == 1, "CP2 target-object binding dispatched");
    require(backend.count("cp3 10 500 210.0 20.0") == 1, "CP3 target + offset curve dispatched");

    // Backward compatibility: without DLYFX002, SizeSpec + cp1_radius drives CP1 as before.
    backend.log.clear();
    reconciler.frame(backend, &cfg, 2.5, true, false, place, &present, beam_size, nullptr, nullptr,
                     nullptr);
    require(backend.count("cp1 10 150 0.0 0.0") == 1, "DLYFX001 cp1_radius fallback intact");
    require(backend.count("cp0") == 0 && backend.count("cp2") == 0 && backend.count("cp3") == 0,
            "no stray CP writes without DLYFX002");
    reconciler.stop_all(backend);
}

void test_paused_replay_fx_simulation() {
    // 1. PreviewController steps live preview handles only when the game clock
    // is paused with positive finite wall_dt (paused Replay mode), and never
    // double-steps when the game clock is running (Stage or playing Replay).
    Recorder backend;
    PreviewController preview;
    PreviewRequest req{};
    req.active = true;
    req.origin[0] = 10.0f;
    std::snprintf(req.path, sizeof(req.path), "particles/world/fire/fire_large.vpcf");

    preview.frame(backend, req, false, 0.016f);
    require(preview.has_live_handle() && backend.count("sim ") == 0 &&
                preview.diagnostics().paused_steps == 0,
            "running game clock must not double-step preview handle");

    preview.frame(backend, req, true, 0.016f);
    preview.frame(backend, req, true, 0.016f);
    require(backend.count("sim 10 0.0160") == 2 && preview.diagnostics().paused_steps == 2,
            "paused replay steps live preview handle each frame");

    preview.frame(backend, req, true, 0.0f);
    preview.frame(backend, req, true, NAN);
    require(backend.count("sim ") == 2, "zero or non-finite dt does not step preview");

    PreviewRequest off{};
    preview.frame(backend, off, true, 0.016f);
    require(!preview.has_live_handle() && backend.count("sim ") == 2,
            "cleared preview does not step");

    // 2. Reconciler steps active timeline cues when Anim Play / scrub runs
    // during a paused replay, and stops stepping once the replay resumes.
    backend.log.clear();
    Cue c = cue(5, "particles/abilities/dynamo/dynamo_singularity.vpcf", 1.0f, 3.0f);
    const Config cfg = config_of({c});
    bool present = true;
    Reconciler rec;

    rec.frame(backend, &cfg, 1.5, true, false, place, &present, nullptr, nullptr, nullptr, nullptr,
              true, 0.016f);
    require(backend.count("sim 11 0.0160") == 1 && rec.diagnostics().paused_steps == 1,
            "paused replay Anim playback steps active cue handle");

    rec.frame(backend, &cfg, 1.6, true, false, place, &present, nullptr, nullptr, nullptr, nullptr,
              false, 0.016f);
    require(backend.count("sim ") == 1 && rec.diagnostics().paused_steps == 1,
            "unpaused replay hands simulation back to Source 2 clock");

    rec.stop_all(backend);
}

}  // namespace

int main() {
    try {
        test_paths();
        test_roundtrip_and_rejection();
        test_evaluator();
        test_actions();
        test_placement();
        test_body_anchor_rotation();
        test_reconciler();
        test_size();
        test_preview_lifecycle();
        test_multicp_wire_and_eval();
        test_multicp_reconciler_dispatch();
        test_paused_replay_fx_simulation();
    } catch (const std::exception& error) {
        std::cerr << "stage_fx_tests: " << error.what() << "\n";
        return 1;
    }
    std::cout << "stage_fx_tests: ok\n";
    return 0;
}
