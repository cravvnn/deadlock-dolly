// Hands, face and hero extras: the name rules, the auto-mapping of a
// synthetic character (two hands, an eyeball beside a lid container, lids,
// brows, lip corners, a jaw, wings, a tail and a rider), palm-side finger
// curl on BOTH hands for Fist / Point / Open / Spread / Thumb, Look at camera
// aiming the eyes at targets in front, left, right and above (with the head
// turned and with Head follow) and easing back to rest behind the head,
// Blink / Jaw / Smile / Brows, the wings and tail, the DLYRIG01 detail rows
// and bad input. With the game installed it maps all 56 bundled characters,
// checks Abrams, Haze, Ivy, Mo & Krill, Vyper and Lady Geist bone by bone,
// verifies that Fist curls every hero's fingers to the palm side its own
// stand idle grips toward, and solves every control at its extremes on Bind
// and Idle with finite matrices.
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_expressions.hpp"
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
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <stdlib.h>
#endif

using namespace dolly::rig;

namespace {

int gChecks = 0;

void require(bool value, const std::string& message) {
    ++gChecks;
    if (!value)
        throw std::runtime_error(message);
}

constexpr float kRad = 57.29578f;

struct Vec {
    float x = 0, y = 0, z = 0;
};
Vec sub(const float a[3], const float b[3]) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float len(Vec a) { return std::sqrt(dot(a, a)); }
Vec unit(Vec a) {
    const float l = len(a);
    return l > 0 ? Vec{a.x / l, a.y / l, a.z / l} : Vec{};
}
float angle_between(Vec a, Vec b) {
    return std::acos(std::clamp(dot(unit(a), unit(b)), -1.0f, 1.0f)) * kRad;
}
Vec rotated(const Quat& q, Vec v) {
    const float in[3] = {v.x, v.y, v.z};
    float out[3];
    quat_rotate(q, in, out);
    return {out[0], out[1], out[2]};
}

BoneTransform at(float x, float y, float z) {
    BoneTransform t{};
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    return t;
}

bool finite_pose(const std::vector<BoneTransform>& model) {
    for (const auto& t : model)
        for (float v : {t.position[0], t.position[1], t.position[2], t.scale, t.rotation.x,
                        t.rotation.y, t.rotation.z, t.rotation.w})
            if (!std::isfinite(v))
                return false;
    return true;
}

int find(const Skeleton& s, const char* name) {
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s.names[i] == name)
            return int(i);
    return -1;
}

// A T-posed character facing +X: arms straight out along +/-Y with the palms
// down (thumbs forward), five three-joint fingers and a tip on each hand; a
// head with lid-carrying eye containers ("eye_0_L") beside the eyeballs
// ("eye_L"), lid pivots, brows, lip corners (the lower ones on the jaw),
// cheeks; two wings, a five-bone tail behind the pelvis and a small rider.
Skeleton character() {
    Skeleton s;
    auto add = [&](const std::string& name, int parent, BoneTransform local) {
        s.names.push_back(name);
        s.parents.push_back(std::int16_t(parent));
        s.bind_local.push_back(local);
        return int(s.names.size() - 1);
    };
    const int pelvis = add("pelvis", -1, at(0, 0, 40));
    const int spine0 = add("spine_0", pelvis, at(0, 0, 6));
    const int spine1 = add("spine_1", spine0, at(0, 0, 8));
    const int neck = add("neck_0", spine1, at(0, 0, 8));
    const int head = add("head", neck, at(0, 0, 4));
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        const int upper = add("leg_upper" + sfx, pelvis, at(0, 5 * y, -2));
        const int lower = add("leg_lower" + sfx, upper, at(0, 0, -18));
        add("ankle" + sfx, lower, at(0, 0, -18));
        const int clav = add("clavicle" + sfx, spine1, at(0, 3 * y, 6));
        const int arm = add("arm_upper" + sfx, clav, at(0, 4 * y, 0));
        const int fore = add("arm_lower" + sfx, arm, at(0, 10 * y, 0));
        const int hand = add("hand" + sfx, fore, at(0, 10 * y, 0));
        // Knuckles across the hand: thumb and index forward (+X), pinky back.
        const char* fingers[5] = {"thumb", "index", "middle", "ring", "pinky"};
        const float across[5] = {1.6f, 1.2f, 0.4f, -0.4f, -1.2f};
        for (int f = 0; f < 5; ++f) {
            const std::string base = std::string("finger_") + fingers[f] + "_";
            const BoneTransform knuckle =
                f == 0 ? at(across[f], 1.2f * y, -0.6f) : at(across[f], 3.0f * y, 0);
            int joint = add(base + "0" + sfx, hand, knuckle);
            const float step = f == 0 ? 1.2f : 1.3f;
            const BoneTransform next = f == 0 ? at(0.6f, step * y, 0) : at(0, step * y, 0);
            joint = add(base + "1" + sfx, joint, next);
            joint = add(base + "2" + sfx, joint, next);
            add(base + "end" + sfx, joint, next);
        }
    }
    // Face.
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        const int socket = add("eye_0" + sfx, head, at(2.5f, 1.5f * y, 1.5f));
        const int up = add("lid_upper_mid_pivot" + sfx, socket, at(0, 0, 0));
        add("lid_upper_mid" + sfx, up, at(1.1f, 0, 0.6f));
        const int low = add("lid_lower_mid_pivot" + sfx, socket, at(0, 0, 0));
        add("lid_lower_mid" + sfx, low, at(1.1f, 0, -0.5f));
        add("eye" + sfx, head, at(2.5f, 1.5f * y, 1.5f));
        add("brow_inner" + sfx, head, at(3.2f, 0.7f * y, 2.6f));
        add("brow_outer" + sfx, head, at(3.0f, 2.3f * y, 2.6f));
        add("lip_corner" + sfx, head, at(3.0f, 1.2f * y, -1.6f));
        add("cheek_mid" + sfx, head, at(2.8f, 2.0f * y, -0.2f));
        add("lip_upper_outer" + sfx, head, at(3.2f, 0.8f * y, -1.3f));
        add("nostril" + sfx, head, at(3.6f, 0.5f * y, 0.0f));
    }
    add("lip_upper_mid", head, at(3.4f, 0, -1.2f));
    add("brow_mid", head, at(3.3f, 0, 2.7f));
    const int jaw = add("jaw", head, at(0.8f, 0, -0.8f));
    add("chin", jaw, at(2.2f, 0, -1.4f));
    add("lip_lower_mid", jaw, at(2.5f, 0, -0.6f));
    {
        int tongue = add("tongue_0", jaw, at(0.6f, 0, 0.1f));
        tongue = add("tongue_1", tongue, at(0.6f, 0, 0));
        tongue = add("tongue_2", tongue, at(0.5f, 0, 0));
        add("tongue_end", tongue, at(0.4f, 0, 0));
    }
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        add("mouth_corner_lower" + sfx, jaw, at(2.2f, (side ? -1.1f : 1.1f), -0.9f));
    }
    add("head_end", head, at(0, 0, 6));
    // Wings off the upper spine: out to the side and a little back.
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        int w = add("wing_0" + sfx, spine1, at(-3, 2 * y, 4));
        w = add("wing_1" + sfx, w, at(-2, 8 * y, 0));
        w = add("wing_2" + sfx, w, at(-2, 8 * y, 0));
        add("wing_end" + sfx, w, at(-1, 6 * y, 0));
    }
    // Tail straight back behind the pelvis.
    int tail = pelvis;
    for (int i = 0; i < 5; ++i)
        tail = add("tail_" + std::to_string(i), tail, at(i ? -4.0f : -3.0f, 0, i ? 0.0f : -2.0f));
    add("tail_end", tail, at(-4, 0, 0));
    // A rider on the back (Mo & Krill's "rider_*").
    const int rp = add("rider_pelvis", spine0, at(-6, 0, 4));
    const int rs = add("rider_spine_0", rp, at(0, 0, 3));
    const int rn = add("rider_neck_0", rs, at(0, 0, 3));
    const int rh = add("rider_head", rn, at(0, 0, 2));
    add("rider_head_end", rh, at(0, 0, 3));
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        const int c = add("rider_clavicle" + sfx, rs, at(0, y, 2));
        add("rider_arm_upper" + sfx, c, at(0, 2 * y, 0));
    }
    // Things that must not map: a jar lid, a pet's eye, a cloak tail.
    add("jar_lid", pelvis, at(4, 0, 0));
    const int pet = add("pidge_head", spine1, at(0, 5, 10));
    add("pidge_eye_0_L", pet, at(1, 0, 0));
    add("cloak_tail_0", spine1, at(-4, 0, 0));
    return s;
}

struct Fixture {
    Skeleton skeleton = character();
    std::vector<BoneClass> classes = classify(skeleton);
    RigMap map = build_rig_map(skeleton, classes);
    ExpressionRig rig = build_expression_rig(skeleton, classes, map);
};

// The model-space pose of `pose` on the fixture, shaped like the runtime.
std::vector<BoneTransform> solve(const Fixture& f, const Pose& pose,
                                 const LookTarget* look = nullptr) {
    Skeleton shaped;
    const Skeleton& base =
        shape_skeleton(f.skeleton, f.skeleton, f.rig, pose, shaped) ? shaped : f.skeleton;
    const auto deltas = character_deltas(base, f.map, &f.rig, pose, look);
    std::vector<BoneTransform> model;
    require(solve_model(base, deltas, model), "fixture solve");
    require(finite_pose(model), "fixture pose is finite");
    return model;
}

Vec pos(const std::vector<BoneTransform>& model, int bone) {
    const auto& p = model[std::size_t(bone)].position;
    return {p[0], p[1], p[2]};
}
Vec minus(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

// ----- name rules and mapping ---------------------------------------------------------

void test_names() {
    Finger finger{};
    int joint = 0;
    Side side{};
    require(finger_name("finger_index_1_L", finger, joint, side) && finger == Finger::Index &&
                joint == 1 && side == Side::Left,
            "finger_index_1_L");
    require(finger_name("Finger_Thumb_0_R", finger, joint, side) && finger == Finger::Thumb &&
                side == Side::Right,
            "case-insensitive thumb");
    require(finger_name("pinky_2_L", finger, joint, side) && finger == Finger::Pinky && joint == 2,
            "bare finger variant");
    bool extra = true;
    require(finger_name("baba_finger_ring_2_R", finger, joint, side, &extra) &&
                finger == Finger::Ring && joint == 2 && side == Side::Right && !extra,
            "a body-prefixed finger (Baba)");
    require(finger_name("finger_extra_1_L", finger, joint, side, &extra) &&
                finger == Finger::Pinky && joint == 1 && extra,
            "Ivy's and Vyper's third finger reads as the outer one");
    require(finger_name("finger_index_meta_L", finger, joint, side) && finger == Finger::Index &&
                joint == -1,
            "a finger's meta bone is joint -1");
    for (const char* bad : {"finger_index_end_L", "finger_index_0", "finger_index_0_L_twist",
                            "a_b_finger_index_0_L", "finger_toe_0_L", "finger_extra_end_R"})
        require(!finger_name(bad, finger, joint, side), std::string("not a finger: ") + bad);
    require(eye_name("eye_L", side) && side == Side::Left, "eye_L");
    require(eye_name("eye_0_R", side) && side == Side::Right, "eye_0_R");
    require(eye_name("eyeball_L", side), "eyeball_L");
    for (const char* bad : {"eye_end_L", "pidge_eye_0_L", "frog_eye_0_R", "eye", "aboveeye_mid_L"})
        require(!eye_name(bad, side), std::string("not an eyeball: ") + bad);
}

void test_mapping() {
    const Fixture f;
    const auto& s = f.skeleton;
    const ExpressionRig& rig = f.rig;
    require(rig.fits(s), "rig fits");
    require((rig.features & kFeatureHands) == kFeatureHands, "both hands");
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const HandRig& h = rig.hands[side];
        require(h.hand == find(s, ("hand" + sfx).c_str()), "hand bone");
        const char* names[5] = {"thumb", "index", "middle", "ring", "pinky"};
        for (int fi = 0; fi < 5; ++fi) {
            require(h.fingers[fi].count == 3, "three joints per finger");
            for (int j = 0; j < 3; ++j)
                require(h.fingers[fi].bones[j] ==
                            find(s, ("finger_" + std::string(names[fi]) + "_" + std::to_string(j) +
                                     sfx).c_str()),
                        "finger joint order");
        }
    }
    require(rig.face.eyes[0] == find(s, "eye_L") && rig.face.eyes[1] == find(s, "eye_R"),
            "the eyeball wins over the lid container");
    require(rig.face.jaw == find(s, "jaw"), "jaw");
    int parts[kFacePartCount]{};
    for (const FaceBone& fb : rig.face.bones) {
        const std::string& name = s.names[std::size_t(fb.bone)];
        if (fb.part == FacePart::LidUpper || fb.part == FacePart::LidLower) {
            require(name.find("pivot") != std::string::npos, "lids use their pivots");
            require(fb.tip >= 0, "a lid pivot knows its lid edge");
        }
        ++parts[std::size_t(fb.part)];
        require(name != "jar_lid", "a jar lid is not an eyelid");
    }
    const auto count = [&](FacePart p) { return parts[std::size_t(p)]; };
    require(count(FacePart::LidUpper) == 2 && count(FacePart::LidLower) == 2,
            "face parts: 4 lids");
    require(count(FacePart::BrowInner) + count(FacePart::BrowMid) + count(FacePart::BrowOuter) == 5,
            "face parts: 5 brows");
    require(count(FacePart::CornerUpper) + count(FacePart::CornerLower) == 4 &&
                count(FacePart::Cheek) == 2,
            "face parts: 4 corners, 2 cheeks");
    require(count(FacePart::LipUpper) == 3 && count(FacePart::LipLower) == 1 &&
                count(FacePart::Nose) == 2 && count(FacePart::Chin) == 1,
            "face parts: 3 upper lip, 1 lower lip, 2 nostrils, a chin");
    require(rig.face.tongue.size() == 3 && rig.face.tongue[0] == find(s, "tongue_0") &&
                rig.face.tongue[2] == find(s, "tongue_2"),
            "tongue_0..2 in order, tongue_end excluded");
    require((rig.features & kFeatureFace) == kFeatureFace, "every face feature");
    require((rig.features & kFeatureExtras) == kFeatureExtras, "krill, wings and tail");
    require(rig.wings.count[0] == 3 && rig.wings.count[1] == 3, "three wing joints a side");
    require(rig.tail.size() == 5 && rig.tail.front() == find(s, "tail_0"), "tail_0..4, not the cloak");
    require(rig.krill.head == find(s, "rider_head") && rig.krill.neck.size() == 1 &&
                rig.krill.spine.size() == 1 && rig.krill.arm_upper[0] >= 0 &&
                rig.krill.arm_upper[1] >= 0,
            "rider body");
    const std::uint32_t mask = detail_mask(rig.features);
    require(mask == ~std::uint32_t(0), "every detail offered");
    require(detail_mask(kFeatureHandR) == 0xF0u, "right hand: four details");
    require(detail_mask(kFeatureJaw) == (1u << std::uint32_t(Detail::Jaw)),
            "jaw open only: Jaw without Jaw side");
    require(detail_mask(kFeatureJaw | kFeatureJawSide) ==
                (1u << std::uint32_t(Detail::Jaw) | 1u << std::uint32_t(Detail::JawSide)),
            "jaw bone: Jaw and Jaw side");
    require(detail_mask(kFeatureEyes | kFeatureJaw) &
                    (1u << std::uint32_t(Detail::FacePreset)) ? false : true,
            "eyes and a jaw offer no expression presets");

    // A bare skeleton offers nothing; a size mismatch maps nothing.
    Skeleton bare;
    bare.names = {"pelvis", "spine_0", "head"};
    bare.parents = {-1, 0, 1};
    bare.bind_local = {at(0, 0, 40), at(0, 0, 6), at(0, 0, 10)};
    const auto bc = classify(bare);
    require(build_expression_rig(bare, bc, build_rig_map(bare, bc)).features == 0,
            "bare skeleton: no details");
    require(build_expression_rig(bare, {}, RigMap{}).bone_count == 0, "class mismatch: empty");
}

// ----- hands ---------------------------------------------------------------------------

Pose hand_pose(int side, HandPreset preset) {
    Pose p;
    const HandShape shape = hand_preset_shape(preset);
    p.set_detail(hand_detail(side, 0), float(int(preset)));
    p.set_detail(hand_detail(side, 1), shape.curl);
    p.set_detail(hand_detail(side, 2), shape.spread);
    p.set_detail(hand_detail(side, 3), shape.thumb);
    return p;
}

void test_hands() {
    const Fixture f;
    const auto& s = f.skeleton;
    const auto rest = solve(f, Pose{});
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const int hand = find(s, ("hand" + sfx).c_str());
        float palm_raw[3];
        require(palm_normal(rest, f.rig.hands[side], side, palm_raw), "palm normal");
        const Vec palm{palm_raw[0], palm_raw[1], palm_raw[2]};
        require(palm.z < -0.99f, "T-pose palms face down on " + sfx);
        const auto tip = [&](const std::vector<BoneTransform>& m, const char* finger) {
            return pos(m, find(s, ("finger_" + std::string(finger) + "_end" + sfx).c_str()));
        };
        const Vec h = pos(rest, hand);
        // Fist: every fingertip ends on the palm side, close to the hand.
        const auto fist = solve(f, hand_pose(side, HandPreset::Fist));
        for (const char* finger : {"index", "middle", "ring", "pinky"}) {
            const Vec straight = minus(tip(rest, finger), h);
            const Vec curled = minus(tip(fist, finger), h);
            require(dot(curled, palm) > 0.3f, std::string("Fist curls ") + finger + sfx +
                                                  " toward the palm");
            require(len(curled) < 0.7f * len(straight), std::string("Fist closes ") + finger + sfx);
            // The fingertip never ends up on the back of the hand.
            require(dot(minus(tip(fist, finger), tip(rest, finger)), palm) > 0.0f,
                    "Fist never curls backward");
        }
        // The other hand is untouched.
        const std::string other = side ? "_L" : "_R";
        const int other_tip = find(s, ("finger_index_end" + other).c_str());
        require(len(minus(pos(fist, other_tip), pos(rest, other_tip))) < 1e-4f,
                "a hand preset only moves its own hand");
        // Thumb folds toward the palm too.
        const Vec thumb_rest = tip(rest, "thumb"), thumb_fist = tip(fist, "thumb");
        require(dot(minus(thumb_fist, thumb_rest), palm) > 0.2f, "Fist folds the thumb in" + sfx);
        // Point: the index stays straight, the rest close.
        const auto point = solve(f, hand_pose(side, HandPreset::Point));
        require(len(minus(tip(point, "index"), tip(rest, "index"))) < 1e-3f,
                "Point keeps the index straight" + sfx);
        require(dot(minus(tip(point, "middle"), h), palm) > 0.3f, "Point curls the middle" + sfx);
        // Open: straight-to-slightly-back fingers, fanned wider.
        const auto open = solve(f, hand_pose(side, HandPreset::Open));
        const float spread_rest = len(minus(tip(rest, "index"), tip(rest, "pinky")));
        const float spread_open = len(minus(tip(open, "index"), tip(open, "pinky")));
        require(spread_open > spread_rest * 1.15f, "Open fans the fingers" + sfx);
        require(dot(minus(tip(open, "middle"), tip(rest, "middle")), palm) <= 0.0f,
                "Open lifts the fingers off the palm" + sfx);
        // Relax and Grip curl partway (less than a fist).
        const auto relax = solve(f, hand_pose(side, HandPreset::Relax));
        const auto grip = solve(f, hand_pose(side, HandPreset::Grip));
        const float d_relax = len(minus(tip(relax, "middle"), h));
        const float d_grip = len(minus(tip(grip, "middle"), h));
        const float d_fist = len(minus(tip(fist, "middle"), h));
        const float d_rest = len(minus(tip(rest, "middle"), h));
        require(d_rest > d_relax && d_relax > d_grip && d_grip > d_fist,
                "Relax < Grip < Fist in closure" + sfx);
        // Negative curl and negative spread stay finite and move the other way.
        Pose back;
        back.set_detail(hand_detail(side, 1), -30);
        back.set_detail(hand_detail(side, 2), -30);
        const auto bent_back = solve(f, back);
        require(dot(minus(tip(bent_back, "middle"), tip(rest, "middle")), palm) < 0.0f,
                "negative Curl lifts the fingers back" + sfx);
        require(len(minus(tip(bent_back, "index"), tip(bent_back, "pinky"))) < spread_rest,
                "negative Spread closes the fingers together" + sfx);
    }
}

// ----- face ----------------------------------------------------------------------------

// The gaze of one eye: the posed eye rotation over its rest one, applied to
// the face forward (+X here).
Vec gaze(const std::vector<BoneTransform>& posed, const std::vector<BoneTransform>& rest, int eye) {
    const Quat d = quat_multiply(posed[std::size_t(eye)].rotation,
                                 quat_conjugate(rest[std::size_t(eye)].rotation));
    return rotated(d, Vec{1, 0, 0});
}

void test_look_at() {
    const Fixture f;
    const auto& s = f.skeleton;
    const auto rest = solve(f, Pose{});
    const int eyes[2] = {find(s, "eye_L"), find(s, "eye_R")};
    const Vec mid{(rest[std::size_t(eyes[0])].position[0] + rest[std::size_t(eyes[1])].position[0]) / 2,
                  0, rest[std::size_t(eyes[0])].position[2]};
    Pose looking;
    looking.set_detail(Detail::LookAt, 1);
    struct Case {
        const char* name;
        Vec target;
        bool exact;
    };
    const Case cases[] = {
        {"front", {mid.x + 200, 0, mid.z}, true},
        {"left", {mid.x + 200, 73, mid.z}, true},    // ~20 deg
        {"right", {mid.x + 200, -73, mid.z}, true},
        {"above", {mid.x + 200, 0, mid.z + 50}, true},  // ~14 deg
        {"below", {mid.x + 200, 0, mid.z - 54}, true},
    };
    for (const Case& c : cases) {
        LookTarget look;
        look.valid = true;
        look.position[0] = c.target.x;
        look.position[1] = c.target.y;
        look.position[2] = c.target.z;
        const auto posed = solve(f, looking, &look);
        for (int e = 0; e < 2; ++e) {
            const Vec to = minus(c.target, pos(posed, eyes[e]));
            const float error = angle_between(gaze(posed, rest, eyes[e]), to);
            require(error < 0.5f, std::string("eyes look ") + c.name);
        }
    }
    // Far to the side: clamped at this face's limit, never further (the
    // fixture has no model path, so the default calibration).
    const FaceCalibration& cal = f.rig.face.calibration;
    {
        LookTarget look{true, {mid.x, 300, mid.z}};
        const auto posed = solve(f, looking, &look);
        const Vec g = gaze(posed, rest, eyes[0]);
        const float yaw = std::atan2(g.y, g.x) * kRad;
        require(std::abs(yaw - cal.max_yaw_out) < 0.5f,
                "a 90 degree target clamps the left eye at its outward limit");
        const Vec gr = gaze(posed, rest, eyes[1]);
        require(std::abs(std::atan2(gr.y, gr.x) * kRad - cal.max_yaw_in) < 0.5f,
                "and the right eye at its inward limit");
        LookTarget high{true, {mid.x + 50, 0, mid.z + 400}};
        const auto up = solve(f, looking, &high);
        const Vec gu = gaze(up, rest, eyes[0]);
        require(std::abs(std::atan2(gu.z, std::sqrt(gu.x * gu.x + gu.y * gu.y)) * kRad -
                         cal.max_pitch_up) < 0.5f,
                "a steep target clamps at the upward limit");
        LookTarget low{true, {mid.x + 50, 0, mid.z - 400}};
        const auto down = solve(f, looking, &low);
        const Vec gd = gaze(down, rest, eyes[0]);
        require(std::abs(std::atan2(gd.z, std::sqrt(gd.x * gd.x + gd.y * gd.y)) * kRad +
                         cal.max_pitch_down) < 0.5f,
                "a target far below clamps at the downward limit");
    }
    // Behind the head: back to rest, never rolled into the skull.
    {
        LookTarget behind{true, {mid.x - 300, 20, mid.z}};
        const auto posed = solve(f, looking, &behind);
        for (int e = 0; e < 2; ++e)
            require(angle_between(gaze(posed, rest, eyes[e]), Vec{1, 0, 0}) < 0.5f,
                    "a camera behind the head leaves the eyes at rest");
        // Half way round the fade: partly turned, inside the limit.
        LookTarget side_back{true, {mid.x - 100, 100, mid.z}};  // 135 deg: faded out
        const auto faded = solve(f, looking, &side_back);
        require(angle_between(gaze(faded, rest, eyes[0]), Vec{1, 0, 0}) < 0.5f,
                "fully faded at 135 degrees");
        LookTarget quarter{true, {mid.x - 40, 100, mid.z}};  // ~112 deg: partial
        const auto partial = solve(f, looking, &quarter);
        const float turned = angle_between(gaze(partial, rest, eyes[0]), Vec{1, 0, 0});
        require(turned > 2.0f && turned < cal.max_yaw_out - 2.0f, "the fade is gradual");
    }
    // The head turned by Quick pose: the eyes still find the target.
    {
        Pose turned = looking;
        turned.set_control(Control::HeadYaw, 25.0f);
        LookTarget look{true, {mid.x + 200, 40, mid.z}};
        const auto posed = solve(f, turned, &look);
        for (int e = 0; e < 2; ++e)
            require(angle_between(gaze(posed, rest, eyes[e]),
                                  minus(Vec{look.position[0], look.position[1], look.position[2]},
                                        pos(posed, eyes[e]))) < 0.5f,
                    "eyes compensate a turned head");
    }
    // Head follow: the head turns part of the way, the eyes the rest.
    {
        Pose follow = looking;
        follow.set_detail(Detail::HeadFollow, 50);
        LookTarget look{true, {mid.x + 100, 100, mid.z}};  // 45 deg left
        const auto posed = solve(f, follow, &look);
        const int head = find(s, "head");
        const Vec head_gaze = gaze(posed, rest, head);
        const float head_yaw = std::atan2(head_gaze.y, head_gaze.x) * kRad;
        require(head_yaw > 15.0f && head_yaw < 30.0f, "Head follow turns the head about half way");
        for (int e = 0; e < 2; ++e)
            require(angle_between(gaze(posed, rest, eyes[e]),
                                  minus(Vec{look.position[0], look.position[1], look.position[2]},
                                        pos(posed, eyes[e]))) < 0.5f,
                    "the eyes finish the look");
        // Without Look at camera, Head follow does nothing.
        Pose idle_follow;
        idle_follow.set_detail(Detail::HeadFollow, 50);
        const auto still = solve(f, idle_follow, &look);
        require(angle_between(gaze(still, rest, head), Vec{1, 0, 0}) < 1e-3f,
                "Head follow needs Look at camera");
    }
    // Manual eye angles alone and on top of the look.
    {
        Pose manual;
        manual.set_detail(Detail::EyeYaw, 20);
        manual.set_detail(Detail::EyePitch, -10);
        const auto posed = solve(f, manual);
        const Vec g = gaze(posed, rest, eyes[1]);
        require(std::abs(std::atan2(g.y, g.x) * kRad - 20.0f) < 0.5f, "Eye yaw 20");
        require(std::abs(std::atan2(g.z, std::sqrt(g.x * g.x + g.y * g.y)) * kRad + 10.0f) < 0.5f,
                "Eye pitch -10 looks down");
        Pose both = looking;
        both.set_detail(Detail::EyeYaw, 40);
        LookTarget left{true, {mid.x + 200, 110, mid.z}};
        const auto clamped = solve(f, both, &left);
        const Vec gc = gaze(clamped, rest, eyes[0]);
        require(std::abs(std::atan2(gc.y, gc.x) * kRad - kEyeTotalYaw) < 0.5f,
                "the look plus Eye yaw stays inside 40 degrees");
    }
    // No target: Look at camera holds the rest gaze.
    {
        const auto posed = solve(f, looking, nullptr);
        require(angle_between(gaze(posed, rest, eyes[0]), Vec{1, 0, 0}) < 1e-3f,
                "no camera: eyes at rest");
    }
    // look_target: world -> model through the character's root.
    {
        BoneTransform root = at(100, 50, 10);
        root.scale = 2.0f;
        const float z[3] = {0, 0, 1};
        root.rotation = quat_axis_angle(z, 90.0f / kRad);
        const double world[3] = {100, 70, 10};  // 20 u along world +Y = model +X
        LookTarget out;
        require(look_target(root, world, out) && std::abs(out.position[0] - 10.0f) < 1e-3f &&
                    std::abs(out.position[1]) < 1e-3f,
                "look_target undoes the root");
        const double bad[3] = {std::numeric_limits<double>::quiet_NaN(), 0, 0};
        require(!look_target(root, bad, out), "a NaN camera is rejected");
        root.scale = 0.0f;
        require(!look_target(root, world, out), "a zero-scale root is rejected");
    }
    // aim_angles directly.
    {
        const float fwd[3] = {1, 0, 0}, up[3] = {0, 0, 1};
        const float left[3] = {1, 1, 0};
        EyeAim a = aim_angles(left, fwd, up, 90, 90);
        require(std::abs(a.yaw - 45.0f) < 1e-3f && a.weight == 1.0f, "45 degrees left");
        const float back[3] = {-1, 0, 0};
        a = aim_angles(back, fwd, up, 35, 25);
        require(a.weight == 0.0f, "straight behind: no weight");
        const float zero[3] = {0, 0, 0};
        a = aim_angles(zero, fwd, up, 35, 25);
        require(a.weight == 0.0f, "a zero direction has no weight");
    }
}

void test_expressions() {
    const Fixture f;
    const auto& s = f.skeleton;
    const auto rest = solve(f, Pose{});
    // Blink: the upper lid edge drops, the lower one rises a little.
    {
        Pose p;
        p.set_detail(Detail::Blink, 100);
        const auto posed = solve(f, p);
        for (const char* sfx : {"_L", "_R"}) {
            const int up = find(s, (std::string("lid_upper_mid") + sfx).c_str());
            const int low = find(s, (std::string("lid_lower_mid") + sfx).c_str());
            const float drop = rest[std::size_t(up)].position[2] - posed[std::size_t(up)].position[2];
            const float rise = posed[std::size_t(low)].position[2] - rest[std::size_t(low)].position[2];
            require(drop > 0.5f && rise > 0.05f, "Blink closes the lids");
            require(posed[std::size_t(up)].position[0] > rest[std::size_t(up)].position[0] - 0.8f,
                    "the lid closes over the eye, not into it");
            require(std::abs(posed[std::size_t(up)].position[2] - posed[std::size_t(low)].position[2]) <
                        0.25f,
                    "the lids meet");
        }
    }
    // Jaw opens downward.
    {
        Pose p;
        p.set_detail(Detail::Jaw, 100);
        const auto posed = solve(f, p);
        const int chin = find(s, "chin");
        require(posed[std::size_t(chin)].position[2] < rest[std::size_t(chin)].position[2] - 0.5f,
                "Jaw drops the chin");
    }
    // Smile lifts the corners, a frown drops them; Brows raise / furrow.
    {
        Pose smile;
        smile.set_detail(Detail::Smile, 100);
        Pose frown;
        frown.set_detail(Detail::Smile, -100);
        const auto up = solve(f, smile), down = solve(f, frown);
        for (const char* name : {"lip_corner_L", "lip_corner_R", "mouth_corner_lower_L"}) {
            const int b = find(s, name);
            require(up[std::size_t(b)].position[2] > rest[std::size_t(b)].position[2] + 0.3f,
                    std::string("Smile lifts ") + name);
            require(down[std::size_t(b)].position[2] < rest[std::size_t(b)].position[2] - 0.3f,
                    std::string("a frown drops ") + name);
        }
        const int l = find(s, "lip_corner_L"), r = find(s, "lip_corner_R");
        require(up[std::size_t(l)].position[1] > rest[std::size_t(l)].position[1] &&
                    up[std::size_t(r)].position[1] < rest[std::size_t(r)].position[1],
                "Smile widens both corners symmetrically");
        Pose raise;
        raise.set_detail(Detail::Brows, 100);
        Pose furrow;
        furrow.set_detail(Detail::Brows, -100);
        const auto br = solve(f, raise), bf = solve(f, furrow);
        const int inner = find(s, "brow_inner_L");
        require(br[std::size_t(inner)].position[2] > rest[std::size_t(inner)].position[2] + 0.3f,
                "Brows raise");
        require(bf[std::size_t(inner)].position[2] < rest[std::size_t(inner)].position[2] - 0.3f &&
                    bf[std::size_t(inner)].position[1] < rest[std::size_t(inner)].position[1],
                "Brows furrow down and in");
    }
    // Wings: flap lifts, fold sweeps back; symmetric.
    {
        Pose flap;
        flap.set_detail(Detail::WingFlap, 100);
        Pose fold;
        fold.set_detail(Detail::WingFold, 100);
        const auto fl = solve(f, flap), fo = solve(f, fold);
        for (const char* name : {"wing_end_L", "wing_end_R"}) {
            const int b = find(s, name);
            require(fl[std::size_t(b)].position[2] > rest[std::size_t(b)].position[2] + 5.0f,
                    std::string("Wing flap lifts ") + name);
            require(fo[std::size_t(b)].position[0] < rest[std::size_t(b)].position[0] - 5.0f,
                    std::string("Wing fold sweeps back ") + name);
        }
        const int l = find(s, "wing_end_L"), r = find(s, "wing_end_R");
        require(std::abs(fl[std::size_t(l)].position[2] - fl[std::size_t(r)].position[2]) < 1e-3f &&
                    std::abs(fl[std::size_t(l)].position[1] + fl[std::size_t(r)].position[1]) < 1e-3f,
                "wings mirror each other");
    }
    // Tail: curl lifts the tip, sway swings it sideways.
    {
        Pose curl;
        curl.set_detail(Detail::TailCurl, 100);
        Pose sway;
        sway.set_detail(Detail::TailSway, 100);
        const int tip = find(s, "tail_end");
        const auto c = solve(f, curl), w = solve(f, sway);
        require(c[std::size_t(tip)].position[2] > rest[std::size_t(tip)].position[2] + 5.0f,
                "Tail curl lifts the tail");
        require(std::abs(w[std::size_t(tip)].position[1]) > 5.0f, "Tail sway swings the tail");
    }
    // Krill: head yaw turns the rider's head only.
    {
        Pose k;
        k.set_detail(Detail::KrillYaw, 40);
        k.set_detail(Detail::KrillArms, 100);
        const auto posed = solve(f, k);
        const int rh = find(s, "rider_head");
        const Vec g = gaze(posed, rest, rh);
        require(std::atan2(g.y, g.x) * kRad > 35.0f, "Krill head yaw turns Krill's head");
        const int head = find(s, "head");
        require(angle_between(gaze(posed, rest, head), Vec{1, 0, 0}) < 1e-3f,
                "Krill controls leave Mo's head alone");
        const int arm = find(s, "rider_arm_upper_L");
        const Quat turn = quat_multiply(posed[std::size_t(arm)].rotation,
                                        quat_conjugate(rest[std::size_t(arm)].rotation));
        require(std::abs(2.0f * std::acos(std::min(1.0f, std::abs(turn.w))) * kRad - 70.0f) < 0.5f,
                "Krill arms raises Krill's arm 70 degrees");
        require(finite_pose(posed), "Krill finite");
    }
    // Details on a skeleton without the feature do nothing; every control at
    // both extremes stays finite.
    {
        Pose all;
        for (std::size_t d = 0; d < kDetailCount; ++d)
            all.set_detail(Detail(d), float(detail_info(Detail(d)).max));
        LookTarget look{true, {50, 40, 70}};
        const auto hi = solve(f, all, &look);
        for (std::size_t d = 0; d < kDetailCount; ++d)
            all.set_detail(Detail(d), float(detail_info(Detail(d)).min));
        const auto lo = solve(f, all, &look);
        require(finite_pose(hi) && finite_pose(lo), "extremes are finite");
    }
}

// ----- face rigs of the build 6895 archetypes -------------------------------------------

// A small upright body (pelvis, spine, neck, head) whose head sits `neck_dir`
// (unit-ish, model space) from the neck, plus face bones added by `face`.
struct HeadSkeleton {
    Skeleton s;
    int head = -1;
    int add(const std::string& name, int parent, BoneTransform local) {
        s.names.push_back(name);
        s.parents.push_back(std::int16_t(parent));
        s.bind_local.push_back(local);
        return int(s.names.size() - 1);
    }
    explicit HeadSkeleton(Vec neck_dir = {0, 0, 1}) {
        const int pelvis = add("pelvis", -1, at(0, 0, 40));
        const int spine = add("spine_0", pelvis, at(0, 0, 8));
        const int neck = add("neck_0", spine, at(0, 0, 8));
        head = add("head", neck, at(4 * neck_dir.x, 4 * neck_dir.y, 4 * neck_dir.z));
    }
    ExpressionRig rig(std::string_view model = {}) const {
        RigMap map;
        map.head = head;
        return build_expression_rig(s, classify(s), map, model);
    }
};

void add_eyes(HeadSkeleton& h, bool lids, const char* prefix = "eye_0") {
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        const int eye = h.add(prefix + sfx, h.head, at(2.5f, 1.5f * y, 1.5f));
        h.add("eye_end" + sfx, eye, at(1, 0, 0));
        if (lids) {
            const int lid = h.add("eyelid_0" + sfx, h.head, at(2.5f, 1.5f * y, 1.5f));
            h.add("eyelid_end" + sfx, lid, at(1.1f, 0, 0.6f));
        }
    }
}

void test_face_names() {
    struct Case {
        const char* name;
        bool mapped;
        FacePart part;
    };
    // Names straight from Abrams' / McGinnis' 137-bone heads, Mid-boss and
    // the rest of build 6895.
    const Case cases[] = {
        {"lid_upper_mid_pivot_L", true, FacePart::LidUpper},
        {"lid_lower_inner_pivot_R", true, FacePart::LidLower},
        {"eyelid_0_L", true, FacePart::LidUpper},
        {"eyelid_0_R", true, FacePart::LidUpper},
        {"lid_corner_outer_pivot_L", false, FacePart::LidUpper},
        {"lid_main_L", false, FacePart::LidUpper},
        {"jar_lid", false, FacePart::LidUpper},
        {"brow_outer_lower_L", true, FacePart::BrowOuter},
        {"brow_mid", true, FacePart::BrowMid},
        {"mouth_corner_upper_L", true, FacePart::CornerUpper},
        {"lip_lower_corner_R", true, FacePart::CornerLower},
        {"lip_upper_mid", true, FacePart::LipUpper},
        {"lip_upper_inner_L", true, FacePart::LipUpper},
        {"lip_upper_outer_R", true, FacePart::LipUpper},
        {"philtrum", true, FacePart::LipUpper},
        {"philtrum_corner_L", true, FacePart::LipUpper},
        {"lip_lower_mid", true, FacePart::LipLower},
        {"lip_lower_outer_L", true, FacePart::LipLower},
        {"squint_inner_L", true, FacePart::Squint},
        {"squint_outer_R", true, FacePart::Squint},
        {"aboveeye_mid_L", true, FacePart::AboveEye},
        {"forehead_inner_R", true, FacePart::Forehead},
        {"nose_corner_L", true, FacePart::Nose},
        {"nostril_R", true, FacePart::Nose},
        {"nosebridge_upper", true, FacePart::Nose},
        {"nose_lower", true, FacePart::Nose},
        {"nasolabial_mid_L", true, FacePart::Nose},
        {"cheekbone_L", true, FacePart::Cheekbone},
        {"cheekbone_outer_R", true, FacePart::Cheekbone},
        {"cheek_lower_L", true, FacePart::Cheekbone},
        {"cheek_mid_R", true, FacePart::Cheek},
        {"cheek_upper_L", true, FacePart::Cheek},
        {"chin_upper", true, FacePart::Chin},
        {"chin_corner_L", true, FacePart::Chin},
        {"nose_0", false, FacePart::Nose},       // Rat King's snout
        {"nose_end", false, FacePart::Nose},
        {"tongue_0", false, FacePart::Nose},     // the tongue is its own chain
        {"jawline_L", false, FacePart::Nose},
        {"temple_R", false, FacePart::Nose},
        {"upper_teeth", false, FacePart::Nose},
        {"ear_0_L", false, FacePart::Nose},
    };
    for (const Case& c : cases) {
        FacePart part{};
        const bool mapped = face_part_name(c.name, part);
        require(mapped == c.mapped && (!mapped || part == c.part),
                std::string("face part of ") + c.name);
    }
}

void test_face_archetypes() {
    const auto features_of = [](const ExpressionRig& rig) { return rig.features; };
    // Full FACS (Abrams, McGinnis): every face feature, presets on.
    {
        HeadSkeleton h;
        for (int side = 0; side < 2; ++side) {
            const std::string sfx = side ? "_R" : "_L";
            const float y = side ? -1.0f : 1.0f;
            const int socket = h.add("eye_0" + sfx, h.head, at(2.5f, 1.5f * y, 1.5f));
            h.add("squint_mid" + sfx, socket, at(0.8f, 0, -0.9f));
            h.add("aboveeye_mid" + sfx, socket, at(0.8f, 0, 0.9f));
            const int main = h.add("lid_main" + sfx, socket, at(0, 0, 0));
            const int up = h.add("lid_upper_mid_pivot" + sfx, main, at(0, 0, 0));
            h.add("lid_upper_mid" + sfx, up, at(1.1f, 0, 0.6f));
            const int low = h.add("lid_lower_mid_pivot" + sfx, main, at(0, 0, 0));
            h.add("lid_lower_mid" + sfx, low, at(1.1f, 0, -0.5f));
            h.add("eye" + sfx, h.head, at(2.5f, 1.5f * y, 1.5f));
            h.add("brow_inner" + sfx, h.head, at(3.2f, 0.7f * y, 2.6f));
            h.add("forehead_mid" + sfx, h.head, at(3.0f, 1.0f * y, 3.6f));
            h.add("nostril" + sfx, h.head, at(3.6f, 0.5f * y, 0.0f));
            h.add("cheekbone" + sfx, h.head, at(2.6f, 2.2f * y, 0.6f));
            h.add("mouth_corner" + sfx, h.head, at(3.0f, 1.2f * y, -1.6f));
            h.add("lip_upper_outer" + sfx, h.head, at(3.2f, 0.8f * y, -1.3f));
            h.add("cheek_mid" + sfx, h.head, at(2.8f, 2.0f * y, -0.2f));
        }
        const int jaw = h.add("jaw", h.head, at(0.8f, 0, -0.8f));
        h.add("chin_mid", jaw, at(2.2f, 0, -1.4f));
        h.add("lip_lower_mid", jaw, at(2.5f, 0, -0.6f));
        int t = h.add("tongue_0", jaw, at(0.6f, 0, 0.1f));
        t = h.add("tongue_1", t, at(0.6f, 0, 0));
        t = h.add("tongue_2", t, at(0.5f, 0, 0));
        h.add("tongue_end", t, at(0.4f, 0, 0));
        const ExpressionRig rig = h.rig("models/heroes_wip/abrams/abrams.vmdl_c");
        require((features_of(rig) & kFeatureFace) == kFeatureFace, "full FACS: every face feature");
        require(rig.face.tongue.size() == 3, "full FACS: tongue_0..2");
        require(has_face_presets(rig.features), "full FACS: expression presets");
        for (int p = 1; p < int(FacePreset::Count); ++p)
            require(face_preset_supported(FacePreset(p), rig.features),
                    std::string("full FACS supports ") + kFacePresetLabels[p]);
        require(rig.face.calibration.max_yaw_in == FaceCalibration{}.max_yaw_in &&
                    rig.face.calibration.jaw_max_deg == 22.0f,
                "full FACS: Abrams' calibration rides along");
        const std::uint32_t mask = detail_mask(rig.features);
        for (Detail d : {Detail::FacePreset, Detail::ExprStrength, Detail::Squint, Detail::Sneer,
                         Detail::MouthPucker, Detail::BrowTilt, Detail::JawSide, Detail::Tongue})
            require(mask & (1u << std::uint32_t(d)), "full FACS: every expression control");
    }
    // Quadruped forward neck (Silver's wolf: neck -> head (+0.95, 0, +0.31)).
    {
        HeadSkeleton h({0.95f, 0.0f, 0.31f});
        add_eyes(h, false);
        h.add("jaw_0", h.head, at(1.0f, 0, -1.0f));
        const ExpressionRig rig = h.rig("models/heroes_wip/werewolf/transform/werewolf_transform.vmdl_c");
        require((rig.features & (kFeatureEyes | kFeatureJaw)) == (kFeatureEyes | kFeatureJaw),
                "wolf: eyes and a jaw");
        std::vector<BoneTransform> model;
        require(solve_model(h.s, {}, model), "wolf solve");
        float fwd[3], up[3];
        require(head_frame(model, h.s, rig.face, fwd, up), "wolf head frame");
        require(fwd[0] > 0.999f && up[2] > 0.999f,
                "wolf: a forward neck keeps the face forward +X and up +Z (not twisted 90 degrees)");
        // Carried by a posed frame: the same frame turned.
        static const float kAxis[3] = {0.2f, 0.9f, 0.1f};
        const Quat tilt = quat_axis_angle(kAxis, 0.7f);
        std::vector<BoneTransform> turned = model;
        for (auto& t : turned) {
            const float p[3] = {t.position[0], t.position[1], t.position[2]};
            quat_rotate(tilt, p, t.position);
        }
        float tf[3], tu[3];
        require(head_frame(turned, h.s, rig.face, tf, tu, &tilt), "wolf turned frame");
        const Vec ef = rotated(tilt, {1, 0, 0}), eu = rotated(tilt, {0, 0, 1});
        require(dot(Vec{tf[0], tf[1], tf[2]}, ef) > 0.999f && dot(Vec{tu[0], tu[1], tu[2]}, eu) > 0.999f,
                "wolf: the frame rides the posed carry");
        require(rig.face.calibration.jaw_max_deg == 28.0f, "wolf: a 28 degree jaw");
        require(!has_face_presets(rig.features), "wolf: no dead expression presets");
        // The jaw opens downward about the face's own left.
        Pose open;
        open.set_detail(Detail::Jaw, 100);
        const auto deltas = character_deltas(h.s, RigMap{}, &rig, open, nullptr);
        std::vector<BoneTransform> posed;
        require(solve_model(h.s, deltas, posed), "wolf jaw solve");
        const int end = find(h.s, "jaw_0");
        require(finite_pose(posed) && end >= 0, "wolf jaw finite");
    }
    // Jaw + tongue (Ivy, Vyper): a snake-like forward neck, no eyes.
    {
        HeadSkeleton h({1.0f, 0.0f, 0.03f});
        const int jaw = h.add("jaw_0", h.head, at(1.0f, 0, -0.6f));
        h.add("jaw_end", jaw, at(3.0f, 0, 0));
        int t = h.add("tongue_0", jaw, at(0.8f, 0, 0.1f));
        t = h.add("tongue_1", t, at(0.8f, 0, 0));
        t = h.add("tongue_2", t, at(0.8f, 0, 0));
        h.add("tongue_end", t, at(0.6f, 0, 0));
        h.add("head_end", h.head, at(0, 0, 4));
        const ExpressionRig rig = h.rig("models/heroes_staging/viper/viper.vmdl_c");
        require(rig.features == (kFeatureJaw | kFeatureJawSide | kFeatureTongue),
                "Vyper: jaw, jaw side and tongue only");
        require(!has_face_presets(rig.features), "Vyper: no expression presets");
        const std::uint32_t mask = detail_mask(rig.features);
        require((mask & (1u << std::uint32_t(Detail::Tongue))) &&
                    (mask & (1u << std::uint32_t(Detail::JawSide))) &&
                    !(mask & (1u << std::uint32_t(Detail::FacePreset))),
                "Vyper: Tongue and Jaw side, no preset");
        require(rig.face.calibration.jaw_max_deg == 24.0f, "Vyper: a 24 degree jaw");
        // Tongue: out of the mouth, forward and down.
        Pose out;
        out.set_detail(Detail::Tongue, 100);
        Skeleton shaped;
        require(shape_skeleton(h.s, h.s, rig, out, shaped), "Tongue shifts the tongue root");
        std::vector<BoneTransform> rest, posed;
        require(solve_model(h.s, {}, rest) &&
                    solve_model(shaped, character_deltas(shaped, RigMap{}, &rig, out, nullptr), posed),
                "tongue solve");
        const int tip = find(h.s, "tongue_end");
        require(posed[std::size_t(tip)].position[0] > rest[std::size_t(tip)].position[0] + 0.15f &&
                    posed[std::size_t(tip)].position[2] < rest[std::size_t(tip)].position[2] - 0.3f,
                "Tongue reaches forward and droops");
        // Jaw side turns the jaw toward the character's left.
        Pose side;
        side.set_detail(Detail::JawSide, 100);
        std::vector<BoneTransform> sided;
        require(solve_model(h.s, character_deltas(h.s, RigMap{}, &rig, side, nullptr), sided),
                "jaw side solve");
        const int jaw_end = find(h.s, "jaw_end");
        require(sided[std::size_t(jaw_end)].position[1] > rest[std::size_t(jaw_end)].position[1] + 0.3f,
                "Jaw side +100 swings the jaw to the left");
        // Idle-turned head (Ivy / Vyper turn ~63 deg in Idle): passing the bind
        // skeleton as face_reference keeps Jaw and Tongue aligned to the turned
        // head and scales Tongue off the jaw span rather than the short head-jaw gap.
        Skeleton turned = h.s;
        const float z_axis[3] = {0, 0, 1};
        turned.bind_local[std::size_t(h.head)].rotation = quat_axis_angle(z_axis, -60.0f / kRad);
        std::vector<BoneTransform> turned_rest, turned_jaw, turned_tongue;
        require(solve_model(turned, {}, turned_rest), "turned rest solve");
        Pose jaw_open;
        jaw_open.set_detail(Detail::Jaw, 100);
        require(solve_model(turned,
                            character_deltas(turned, RigMap{}, &rig, jaw_open, nullptr, nullptr,
                                             &h.s),
                            turned_jaw),
                "turned jaw solve");
        const float jaw_drop =
            turned_rest[std::size_t(jaw_end)].position[2] - turned_jaw[std::size_t(jaw_end)].position[2];
        require(jaw_drop > 1.0f, "Idle-turned jaw opens cleanly downward along the turned head");
        Skeleton turned_shaped;
        require(shape_skeleton(turned, h.s, rig, out, turned_shaped, &h.s),
                "Idle-turned tongue shapes against the bind head reference");
        require(solve_model(turned_shaped,
                            character_deltas(turned_shaped, RigMap{}, &rig, out, nullptr, nullptr,
                                             &h.s),
                            turned_tongue),
                "turned tongue solve");
        const int tongue_root = find(h.s, "tongue_0");
        const float dx = turned_tongue[std::size_t(tongue_root)].position[0] -
                         turned_rest[std::size_t(tongue_root)].position[0];
        const float dy = turned_tongue[std::size_t(tongue_root)].position[1] -
                         turned_rest[std::size_t(tongue_root)].position[1];
        const float fwd_x = std::cos(-60.0f / kRad), fwd_y = std::sin(-60.0f / kRad);
        const float along_turned = dx * fwd_x + dy * fwd_y;
        const float across_turned = std::abs(-dx * fwd_y + dy * fwd_x);
        require(along_turned > 0.85f && across_turned < 0.05f,
                "Idle-turned tongue slides forward along the turned head with full jaw-span scale");
    }
    // Eyes + jaw calibration & skinning gates (Billy, Lash, Mina, Rem).
    {
        HeadSkeleton h;
        add_eyes(h, false);
        h.add("jaw_0", h.head, at(1.0f, 0, -1.0f));
        const ExpressionRig billy = h.rig("models/heroes_wip/punkgoat/punkgoat.vmdl_c");
        require(billy.features == (kFeatureEyes | kFeatureJaw | kFeatureJawSide),
                "Billy: skinned eyes and jaw bone");
        require(!has_face_presets(billy.features), "Billy: no dead preset pills");
        // Lash's stock jaw_0 and eyes have zero mesh skin weights -> hidden.
        const ExpressionRig lash = h.rig("models/heroes_wip/lash/lash.vmdl_c");
        require(lash.features == 0, "Lash: unweighted jaw and eyes stay hidden");
        require(!lash.face.calibration.bone_jaw && !lash.face.calibration.bone_eyes &&
                    lash.face.calibration.jaw_max_deg == 20.0f,
                "Lash: unweighted jaw/eyes, jaw 20");
        // Mina's eyes skin, jaw_0 does not.
        const ExpressionRig mina = h.rig("MODELS\\HEROES_WIP\\VAMPIREBAT\\vampirebat.vmdl");
        require(mina.features == kFeatureEyes, "Mina: eyes only (unweighted jaw_0 hidden)");
        require(!mina.face.calibration.bone_jaw && mina.face.calibration.bone_eyes &&
                    mina.face.calibration.jaw_max_deg == 22.0f,
                "Mina: unweighted jaw, skinned eyes (any case, backslashes, no _c)");
        // Rem's jaw_0 is unweighted: without morphs (e.g. Chrome Hearts) no dead
        // Jaw or Jaw side sliders are offered.
        const ExpressionRig rem = h.rig("models/heroes_wip/familiar/familiar_wip.vmdl_c");
        require(rem.features == 0, "Rem: unweighted jaw_0 hidden (morph supplies Jaw only)");
    }
    // Abrams bind geometry: tongue clears lower lip (never pokes through chin)
    // and head-parented cig_0 carries partway with the jaw.
    {
        HeadSkeleton h({1.0f, 0.0f, 0.0f});
        // Head sits at (0, 0, 56) in HeadSkeleton; place Abrams's facial bones
        // with exact relative offsets from his pak01_dir.vpk skeleton.
        const int jaw = h.add("jaw", h.head, at(-2.81f, 0.0f, 0.01f));
        const int t0 = h.add("tongue_0", jaw, at(1.92f, 0.0f, -2.57f));
        const int t1 = h.add("tongue_1", t0, at(0.84f, 0.0f, 0.29f));
        const int t2 = h.add("tongue_2", t1, at(0.84f, 0.0f, 0.29f));
        const int tend = h.add("tongue_end", t2, at(0.84f, 0.0f, 0.28f));
        const int lip_lo = h.add("lip_lower_mid", jaw, at(5.72f, 0.0f, -1.57f));
        h.add("lip_upper_mid", h.head, at(2.74f, 0.0f, -1.10f));
        const int cig = h.add("cig_0", h.head, at(2.31f, 0.0f, -1.34f));
        const ExpressionRig abrams = h.rig("models/heroes_wip/abrams/abrams.vmdl_c");
        require(abrams.face.mouth_props.size() == 1 && abrams.face.mouth_props[0].bone == cig,
                "Abrams: cig_0 detected as mouth prop");
        require(abrams.face.mouth_props[0].share > 0.45f && abrams.face.mouth_props[0].share < 0.60f,
                "Abrams: cig_0 lip share near 0.52");
        std::vector<BoneTransform> rest;
        require(solve_model(h.s, {}, rest), "Abrams rest solve");
        // Jaw shut + Tongue 100%: tongue stays behind the closed lower lip.
        for (float jaw_val : {0.0f, 50.0f, 100.0f}) {
            Pose p;
            p.set_detail(Detail::Jaw, jaw_val);
            p.set_detail(Detail::Tongue, 100.0f);
            Skeleton shaped = h.s;
            const bool did_shape = shape_skeleton(h.s, h.s, abrams, p, shaped);
            const Skeleton& active = did_shape ? shaped : h.s;
            std::vector<BoneTransform> posed;
            require(solve_model(active, character_deltas(active, RigMap{}, &abrams, p, nullptr),
                                posed),
                    "Abrams tongue solve");
            const float tip_x = posed[std::size_t(tend)].position[0];
            const float tip_z = posed[std::size_t(tend)].position[2];
            const float lip_x = posed[std::size_t(lip_lo)].position[0];
            const float lip_z = posed[std::size_t(lip_lo)].position[2];
            if (jaw_val == 0.0f)
                require(tip_x < lip_x - 0.5f, "Abrams jaw shut: tongue stays behind closed lips");
            else
                require(tip_z >= lip_z - 0.05f,
                        "Abrams jaw open: tongue clears lower lip instead of poking through chin");
        }
        // Jaw 100% alone: cig_0 moves downward along the jaw arc (not stuck to upper lip).
        Pose open;
        open.set_detail(Detail::Jaw, 100.0f);
        Skeleton shaped;
        require(shape_skeleton(h.s, h.s, abrams, open, shaped), "Abrams jaw shifts cig_0");
        std::vector<BoneTransform> posed;
        require(solve_model(shaped, character_deltas(shaped, RigMap{}, &abrams, open, nullptr),
                            posed),
                "Abrams jaw open solve");
        require(posed[std::size_t(cig)].position[2] < rest[std::size_t(cig)].position[2] - 0.5f,
                "Abrams cig_0 drops with the opening jaw");
    }
    // Eyes only (Lady Geist, Silver, Nurse Harrow).
    {
        HeadSkeleton h;
        add_eyes(h, false);
        const ExpressionRig geist = h.rig("models/heroes_wip/geist/geist.vmdl_c");
        require(geist.features == kFeatureEyes, "Geist: eyes only");
        require(!has_face_presets(geist.features), "Geist: no presets");
        require(geist.face.calibration.max_pitch_up == FaceCalibration{}.max_pitch_up &&
                    geist.face.calibration.jaw_max_deg == FaceCalibration{}.jaw_max_deg,
                "Geist: uniform eye limits and default jaw");
    }
    // Mid-boss: "eyelid_0_L" / "eyelid_0_R" read as upper lids.
    {
        HeadSkeleton h;
        add_eyes(h, true);
        const ExpressionRig rig = h.rig();
        require((rig.features & (kFeatureEyes | kFeatureBlink | kFeatureSquint)) ==
                    (kFeatureEyes | kFeatureBlink | kFeatureSquint),
                "Mid-boss: eyelid_0 blinks");
        require(has_face_presets(rig.features) &&
                    face_preset_supported(FacePreset::Wink, rig.features) &&
                    !face_preset_supported(FacePreset::Smirk, rig.features),
                "Mid-boss: Wink, no Smirk");
        int lids = 0;
        for (const FaceBone& fb : rig.face.bones)
            lids += fb.part == FacePart::LidUpper && fb.tip >= 0;
        require(lids == 2, "Mid-boss: two upper lids with their edges");
    }
    // Boneless face (Haze): nothing.
    {
        HeadSkeleton h;
        h.add("head_end", h.head, at(0, 0, 6));
        const ExpressionRig rig = h.rig("models/heroes_staging/haze/haze.vmdl_c");
        require(rig.features == 0 && !has_face_presets(rig.features), "Haze: no face");
        require(detail_mask(rig.features) == 0, "Haze: no face controls");
    }
    // Calibration table.
    {
        const FaceCalibration def;
        const FaceCalibration none = face_calibration("");
        const FaceCalibration unknown = face_calibration("models/props/crate.vmdl_c");
        require(none.max_yaw_in == def.max_yaw_in && unknown.max_pitch_down == def.max_pitch_down &&
                    def.max_yaw_in == 24.0f && def.max_pitch_up == 16.0f &&
                    def.max_pitch_down == 18.0f && def.jaw_max_deg == 25.0f,
                "unknown models keep the defaults");
        const FaceCalibration abrams = face_calibration("models/heroes_wip/abrams/abrams.vmdl_c");
        const FaceCalibration lash = face_calibration("models/heroes_wip/lash/lash.vmdl");
        require(abrams.max_yaw_out == def.max_yaw_out && abrams.lid_track_up == 0.15f &&
                    abrams.lid_track_down == 0.30f && abrams.jaw_max_deg == 22.0f &&
                    !lash.bone_jaw && !lash.bone_eyes && lash.jaw_max_deg == 20.0f &&
                    face_calibration("models/heroes_wip/ivy/ivy.vmdl_c").jaw_max_deg == 28.0f &&
                    face_calibration("models/heroes_staging/tengu/tengu_v2/tengu.vmdl_c").jaw_max_deg == 28.0f &&
                    face_calibration("models/heroes_wip/ratking/ratking.vmdl_c").jaw_max_deg == 20.0f,
                "per-hero limits");
    }
}

// Calibrated eye limits steer Look at camera: narrower limits stop sooner
// than the default.
void test_calibrated_look() {
    Fixture f;
    f.rig.face.calibration.max_yaw_in = 15.0f;
    f.rig.face.calibration.max_yaw_out = 15.0f;
    f.rig.face.calibration.max_pitch_up = 10.0f;
    f.rig.face.calibration.max_pitch_down = 10.0f;
    const auto& s = f.skeleton;
    const auto rest = solve(f, Pose{});
    const int eye = find(s, "eye_L");
    Pose looking;
    looking.set_detail(Detail::LookAt, 1);
    LookTarget far_left{true, {rest[std::size_t(eye)].position[0], 300,
                               rest[std::size_t(eye)].position[2]}};
    const auto posed = solve(f, looking, &far_left);
    const auto gaze_yaw = [&](const std::vector<BoneTransform>& m, int bone) {
        const Quat q = quat_multiply(m[std::size_t(bone)].rotation,
                                     quat_conjugate(rest[std::size_t(bone)].rotation));
        const Vec g = rotated(q, {1, 0, 0});
        return std::atan2(g.y, g.x) * kRad;
    };
    require(std::abs(gaze_yaw(posed, eye) - 15.0f) < 0.5f, "narrow calibration: the eyes stop at 15 degrees");

    // Asymmetric in/out yaw limits: left eye turns out (+yaw) by max_yaw_out
    // and in (-yaw) by max_yaw_in; right eye mirrors both signs.
    f.rig.face.calibration.max_yaw_in = 12.0f;
    f.rig.face.calibration.max_yaw_out = 22.0f;
    const int eye_r = find(s, "eye_R");
    const auto posed_l = solve(f, looking, &far_left);
    LookTarget far_right{true, {rest[std::size_t(eye_r)].position[0], -300,
                                rest[std::size_t(eye_r)].position[2]}};
    const auto posed_r = solve(f, looking, &far_right);
    require(std::abs(gaze_yaw(posed_l, eye) - 22.0f) < 0.5f,
            "left eye looking left stops at max_yaw_out");
    require(std::abs(gaze_yaw(posed_l, eye_r) - 12.0f) < 0.5f,
            "right eye looking left stops at max_yaw_in");
    require(std::abs(gaze_yaw(posed_r, eye) - (-12.0f)) < 0.5f,
            "left eye looking right stops at -max_yaw_in");
    require(std::abs(gaze_yaw(posed_r, eye_r) - (-22.0f)) < 0.5f,
            "right eye looking right stops at -max_yaw_out");

    // Clip rotating the head bone itself >90 degrees relative to its neck:
    // the head's own carry keeps the eyes aiming forward instead of flipping.
    Skeleton turned = s;
    const int head = find(s, "head");
    const float z_axis[3]{0, 0, 1};
    turned.bind_local[std::size_t(head)].rotation =
        quat_multiply(quat_axis_angle(z_axis, 120.0f / kRad),
                      turned.bind_local[std::size_t(head)].rotation);
    std::vector<BoneTransform> turned_rest;
    require(solve_model(turned, {}, turned_rest), "turned head solves");
    const Quat head_rot = quat_multiply(
        quat_normalize(turned_rest[std::size_t(head)].rotation),
        quat_conjugate(quat_normalize(rest[std::size_t(head)].rotation)));
    float tf[3], tu[3];
    require(head_frame(turned_rest, turned, f.rig.face, tf, tu, &head_rot),
            "turned head frame succeeds");
    const Vec expected_fwd = rotated(head_rot, {1, 0, 0});
    require(tf[0] * expected_fwd.x + tf[1] * expected_fwd.y + tf[2] * expected_fwd.z > 0.99f &&
                tu[2] > 0.99f,
            "head rotated 120 deg relative to neck keeps forward unflipped");

    // Invariant across single-feature & pair masks: has_face_presets iff at
    // least one non-None preset is supported.
    const std::uint32_t single_bits[] = {kFeatureEyes,  kFeatureBlink,  kFeatureSmile,
                                         kFeatureBrows, kFeatureJaw,    kFeatureLips,
                                         kFeatureNose,  kFeatureTongue, kFeatureSquint};
    for (std::uint32_t a : single_bits) {
        for (std::uint32_t b : single_bits) {
            const std::uint32_t mask = a | b;
            bool any_preset = false;
            for (int id = 1; id < int(FacePreset::Count); ++id)
                any_preset |= face_preset_supported(FacePreset(id), mask);
            require(has_face_presets(mask) == any_preset,
                    "has_face_presets agrees with face_preset_supported");
        }
    }
}

void test_lid_tracking() {
    const Fixture f;
    const auto& s = f.skeleton;
    const auto rest = solve(f, Pose{});
    const auto z = [](const std::vector<BoneTransform>& m, int b) {
        return m[std::size_t(b)].position[2];
    };
    for (const char* sfx : {"_L", "_R"}) {
        const int up = find(s, (std::string("lid_upper_mid") + sfx).c_str());
        const int low = find(s, (std::string("lid_lower_mid") + sfx).c_str());
        Pose down;
        down.set_detail(Detail::EyePitch, -30);
        const auto d = solve(f, down);
        require(z(d, up) < z(rest, up) - 0.1f && z(d, low) < z(rest, low) - 0.05f,
                "looking down lowers both lids");
        Pose upward;
        upward.set_detail(Detail::EyePitch, 30);
        const auto u = solve(f, upward);
        require(z(u, up) > z(rest, up) + 0.05f, "looking up lifts the upper lid");
        require(z(rest, up) - z(d, up) > z(u, up) - z(rest, up),
                "the lids follow a downward look more than an upward one");
        // Blink with the eyes down: the lids still meet, never cross.
        Pose closed = down;
        closed.set_detail(Detail::Blink, 100);
        const auto c = solve(f, closed);
        require(std::abs(z(c, up) - z(c, low)) < 0.25f, "closed lids still meet looking down");
        // Without Blink bones nothing tracks: no lids on an eyes-only face.
    }
}

void test_face_presets() {
    const Fixture f;
    const auto& s = f.skeleton;
    const auto rest = solve(f, Pose{});
    const auto z = [](const std::vector<BoneTransform>& m, int b) {
        return m[std::size_t(b)].position[2];
    };
    const auto y = [](const std::vector<BoneTransform>& m, int b) {
        return m[std::size_t(b)].position[1];
    };
    const auto preset = [](FacePreset p, int strength = 100) {
        Pose pose;
        pose.set_detail(Detail::FacePreset, float(int(p)));
        pose.set_detail(Detail::ExprStrength, float(strength));
        return pose;
    };
    const int corner_l = find(s, "lip_corner_L"), corner_r = find(s, "lip_corner_R");
    const int cheek_l = find(s, "cheek_mid_L");
    const int lid_up_l = find(s, "lid_upper_mid_L"), lid_up_r = find(s, "lid_upper_mid_R");
    const int lid_low_l = find(s, "lid_lower_mid_L");
    const int inner_l = find(s, "brow_inner_L"), outer_l = find(s, "brow_outer_L");
    const int chin = find(s, "chin"), nostril = find(s, "nostril_L"),
              upper_lip = find(s, "lip_upper_mid"), lower_lip = find(s, "lip_lower_mid");
    // Happy: both corners and the cheeks up.
    const auto happy = solve(f, preset(FacePreset::Happy));
    require(z(happy, corner_l) > z(rest, corner_l) + 0.3f &&
                z(happy, corner_r) > z(rest, corner_r) + 0.3f &&
                z(happy, cheek_l) > z(rest, cheek_l) + 0.1f,
            "Happy: corners and cheeks up");
    // Angry: inner brows down and in, nostrils flare up, lower lids up.
    const auto angry = solve(f, preset(FacePreset::Angry));
    require(z(angry, inner_l) < z(rest, inner_l) - 0.3f && y(angry, inner_l) < y(rest, inner_l) &&
                z(angry, nostril) > z(rest, nostril) + 0.1f &&
                z(angry, lid_low_l) > z(rest, lid_low_l) + 0.05f,
            "Angry: furrow, sneer, squint");
    // Sad: inner brow UP, outer brow down, corners down.
    const auto sad = solve(f, preset(FacePreset::Sad));
    require(z(sad, inner_l) > z(rest, inner_l) + 0.2f && z(sad, outer_l) < z(rest, outer_l) - 0.1f &&
                z(sad, corner_l) < z(rest, corner_l) - 0.2f,
            "Sad: inner brows up, outer down, a frown");
    // Surprised: eyes wide (upper lids up), brows high, the jaw open.
    const auto surprised = solve(f, preset(FacePreset::Surprised));
    require(z(surprised, lid_up_l) > z(rest, lid_up_l) + 0.05f &&
                z(surprised, inner_l) > z(rest, inner_l) + 0.3f &&
                z(surprised, chin) < z(rest, chin) - 0.3f,
            "Surprised: wide eyes, high brows, an open jaw");
    // Smirk: only the left corner rises.
    const auto smirk = solve(f, preset(FacePreset::Smirk));
    require(z(smirk, corner_l) > z(rest, corner_l) + 0.3f &&
                z(smirk, corner_r) < z(rest, corner_r) + 0.02f,
            "Smirk: the left corner up, the right one pressed");
    // Focused: narrowed lids, a light furrow.
    const auto focused = solve(f, preset(FacePreset::Focused));
    require(z(focused, lid_up_l) < z(rest, lid_up_l) - 0.05f &&
                z(focused, lid_low_l) > z(rest, lid_low_l) + 0.02f &&
                z(focused, inner_l) < z(rest, inner_l) - 0.1f,
            "Focused: narrowed lids, brows down");
    // Shout: the jaw wide open (wider than Surprised), the upper lip up,
    // the lower lip down, the corners stretched wide.
    const auto shout = solve(f, preset(FacePreset::Shout));
    require(z(shout, chin) < z(surprised, chin) - 0.1f &&
                z(shout, upper_lip) > z(rest, upper_lip) + 0.15f &&
                z(shout, lower_lip) < z(rest, lower_lip) - 0.5f &&
                y(shout, corner_l) > y(rest, corner_l) + 0.1f,
            "Shout: jaw wide, lips apart, corners stretched");
    // Wink: the left eye closes, the right one stays open.
    const auto wink = solve(f, preset(FacePreset::Wink));
    require(z(rest, lid_up_l) - z(wink, lid_up_l) > 0.5f &&
                std::abs(z(wink, lid_up_r) - z(rest, lid_up_r)) < 0.05f,
            "Wink: only the left eye closes");
    // Strength scales the recipe; 0 (or no preset) is rest.
    const auto half = solve(f, preset(FacePreset::Happy, 50));
    const float full_rise = z(happy, corner_l) - z(rest, corner_l);
    const float half_rise = z(half, corner_l) - z(rest, corner_l);
    require(std::abs(half_rise - 0.5f * full_rise) < 0.05f * full_rise + 1e-3f,
            "Strength 50 % is half the expression");
    const auto none = solve(f, preset(FacePreset::Happy, 0));
    for (std::size_t b = 0; b < rest.size(); ++b)
        for (int a = 0; a < 3; ++a)
            require(std::abs(none[b].position[a] - rest[b].position[a]) < 1e-4f,
                    "Strength 0 leaves the face at rest");
    // The manual sliders add on top: Happy with Smile -100 smiles less.
    Pose mixed = preset(FacePreset::Happy);
    mixed.set_detail(Detail::Smile, -100);
    const auto m = solve(f, mixed);
    require(z(m, corner_l) < z(happy, corner_l) - 0.3f, "Smile composes with the preset");
    Pose blink_wide = preset(FacePreset::Surprised);
    blink_wide.set_detail(Detail::Blink, 100);
    const auto bw = solve(f, blink_wide);
    require(z(bw, lid_up_l) < z(surprised, lid_up_l) - 0.3f, "Blink composes with Surprised");
    // Look at camera stays independent of the expression.
    Pose look = preset(FacePreset::Angry);
    look.set_detail(Detail::LookAt, 1);
    const int eye = find(s, "eye_L");
    const Vec mid{rest[std::size_t(eye)].position[0], 0, rest[std::size_t(eye)].position[2]};
    LookTarget target{true, {mid.x + 200, 50, mid.z + 20}};
    const auto looked = solve(f, look, &target);
    const Quat q = quat_multiply(looked[std::size_t(eye)].rotation,
                                 quat_conjugate(rest[std::size_t(eye)].rotation));
    const Vec to = minus(Vec{target.position[0], target.position[1], target.position[2]},
                         pos(looked, eye));
    require(angle_between(rotated(q, {1, 0, 0}), to) < 0.5f, "an expression keeps Look at camera");
    // face_live marks what moves.
    const FaceLive live = face_live(preset(FacePreset::Happy), f.rig);
    require(live.parts[std::size_t(FacePart::CornerUpper)] && live.parts[std::size_t(FacePart::Cheek)] &&
                live.jaw && !live.tongue && !live.eyes,
            "face_live: Happy moves corners, cheeks and the jaw");
    Pose tongue;
    tongue.set_detail(Detail::Tongue, 40);
    require(face_live(tongue, f.rig).tongue && !face_live(tongue, f.rig).jaw,
            "face_live: Tongue alone");
    require(!face_live(preset(FacePreset::Happy, 0), f.rig).jaw, "face_live: Strength 0 is idle");
    // Every preset at every strength stays finite.
    for (int p = 1; p < int(FacePreset::Count); ++p)
        for (int strength : {1, 37, 100})
            require(finite_pose(solve(f, preset(FacePreset(p), strength))), "presets finite");
}

void test_face_wire() {
    // The first three groups keep their exact wire bytes.
    Pose hands;
    hands.set_detail(Detail::HandPresetR, 2);
    hands.set_detail(Detail::HandCurlR, 100);
    float row[3];
    require(encode_detail_row(hands, DetailGroup::Hands, row) &&
                row[0] == float(0 | 128 << 8 | 128 << 16) &&
                row[1] == float(128 | 128 << 8 | (128 + 2) << 16) &&
                row[2] == float((128 + 100) | 128 << 8 | 128 << 16),
            "the Hands row is byte-for-byte unchanged");
    require(std::size_t(Detail::Jaw) == 15 && std::size_t(Detail::TailSway) == 23 &&
                std::size_t(Detail::FacePreset) == 24 && std::size_t(Detail::Tongue) == 31 &&
                std::size_t(Detail::BlinkDelta) == 32 && std::size_t(Detail::LowerLip) == 39 &&
                kDetailGroups == 5 && kDetailCount == 40 && kDrawerDetailCount == 32,
            "five groups of eight (FaceLR last), the old indices unchanged");
    Pose p;
    p.set_detail(Detail::FacePreset, float(int(FacePreset::Wink)));
    p.set_detail(Detail::ExprStrength, 80);
    p.set_detail(Detail::Squint, -40);
    p.set_detail(Detail::Sneer, 30);
    p.set_detail(Detail::MouthPucker, -100);
    p.set_detail(Detail::BrowTilt, 55);
    p.set_detail(Detail::JawSide, -12);
    p.set_detail(Detail::Tongue, 100);
    require(p.group_default(DetailGroup::Face) && !p.group_default(DetailGroup::FaceExpr),
            "FaceExpr is its own group");
    require(encode_detail_row(p, DetailGroup::FaceExpr, row) && (std::uint32_t(row[0]) & 0xFF) == 3,
            "FaceExpr encodes as group 3");
    Pose back;
    DetailGroup g{};
    require(decode_detail_row(row, back, &g) && g == DetailGroup::FaceExpr && back.details == p.details,
            "FaceExpr round trip");
    const float over[3] = {float(3 | (128 + 9) << 8 | 128 << 16), float(128 | 128 << 8 | 128 << 16),
                           float(128 | 128 << 8 | 128 << 16)};
    require(!decode_detail_row(over, back), "face preset 9 rejected");
    require(clamp_detail(Detail::Sneer, -20.0f) == 0 && clamp_detail(Detail::FacePreset, 12.0f) == 8,
            "FaceExpr ranges clamp");
    // A DLYRIG01 block carrying all four groups for one character.
    p.set_detail(Detail::HandCurlL, 30);
    p.set_detail(Detail::Blink, 20);
    p.set_detail(Detail::TailCurl, -10);
    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.abi = kWireAbi;
    block.header.sequence = 4;
    std::uint32_t n = 0;
    for (DetailGroup group : {DetailGroup::Hands, DetailGroup::Face, DetailGroup::Extras,
                              DetailGroup::FaceExpr}) {
        float v[3];
        require(encode_detail_row(p, group, v), "encode each group");
        block.rows[n++] = RigWireRow{5, kDetailKey, {v[0], v[1], v[2]}};
    }
    float again[3];
    encode_detail_row(p, DetailGroup::FaceExpr, again);
    block.rows[n++] = RigWireRow{5, kDetailKey, {again[0], again[1], again[2]}};  // repeat
    block.header.count = n;
    PoseConfig config;
    require(decode(block, config), "four-group block decodes");
    const Pose* five = config.find(5);
    require(five && five->details == p.details && config.rejected == 1,
            "all four groups land, the repeated FaceExpr row is rejected");
    // Presets and their supports.
    require(!has_face_presets(kFeatureEyes | kFeatureJaw) && !has_face_presets(kFeatureJaw) &&
                !has_face_presets(kFeatureEyes) && has_face_presets(kFeatureBlink) &&
                has_face_presets(kFeatureLips),
            "presets need a facial feature beyond eyes and jaw");
    require(face_preset_supported(FacePreset::Wink, kFeatureBlink) &&
                !face_preset_supported(FacePreset::Wink, kFeatureSmile | kFeatureBrows) &&
                face_preset_supported(FacePreset::Smirk, kFeatureSmile) &&
                !face_preset_supported(FacePreset::Smirk, kFeatureLips) &&
                !face_preset_supported(FacePreset::Smirk, kFeatureBlink) &&
                face_preset_supported(FacePreset::Shout, kFeatureBrows) &&
                face_preset_supported(FacePreset::Shout, kFeatureLips) &&
                face_preset_supported(FacePreset::Angry, kFeatureNose) &&
                !face_preset_supported(FacePreset::Happy, kFeatureJaw) &&
                face_preset_supported(FacePreset::None, 0),
            "per-preset supports");
}

// ----- wire and pose -----------------------------------------------------------------

void test_wire() {
    for (std::size_t d = 0; d < kDetailCount; ++d) {
        const DetailInfo& info = detail_info(Detail(d));
        require(info.min <= 0 && info.max >= 0 && info.max - info.min <= 254 && info.id && info.label,
                "detail ranges fit one biased byte and include 0");
        for (const char* c = info.label; *c; ++c)
            require(static_cast<unsigned char>(*c) < 0x80, "plain ASCII labels");
    }
    require(clamp_detail(Detail::HandCurlL, 500.0f) == 100, "clamp high");
    require(clamp_detail(Detail::HandThumbL, -90.0f) == -50, "clamp low");
    require(clamp_detail(Detail::Smile, std::numeric_limits<float>::quiet_NaN()) == 0, "NaN -> 0");
    Pose p;
    require(p.details_default() && p.empty() && !p.edited(), "default pose");
    p.set_detail(Detail::HandPresetR, 4);
    p.set_detail(Detail::HandCurlR, 100);
    p.set_detail(Detail::HandThumbR, -50);
    p.set_detail(Detail::LookAt, 1);
    p.set_detail(Detail::Smile, -100);
    p.set_detail(Detail::EyeYaw, -40);
    require(!p.details_default() && p.edited() && !p.empty() && p.looking(), "details edit");
    require(p.group_default(DetailGroup::Extras) && !p.group_default(DetailGroup::Hands),
            "group defaults");
    float row[3];
    require(!encode_detail_row(p, DetailGroup::Extras, row), "a default group is not sent");
    for (DetailGroup g : {DetailGroup::Hands, DetailGroup::Face}) {
        require(encode_detail_row(p, g, row), "encode a group");
        for (float v : row)
            require(v >= 0 && v == std::floor(v) && v < float(1 << 24), "exact integers");
        Pose back;
        DetailGroup decoded{};
        require(decode_detail_row(row, back, &decoded) && decoded == g, "decode a group");
        const std::size_t first = std::size_t(g) * kDetailGroupSize;
        for (std::size_t d = first; d < first + kDetailGroupSize; ++d)
            require(back.details[d] == p.details[d], "round trip");
    }
    // Bad rows: a group out of range, a byte out of its control's range, NaN.
    {
        float bad[3] = {4, 0, 0};
        Pose out;
        require(!decode_detail_row(bad, out), "group 4 rejected");
        const float over[3] = {float(0 | (128 + 9) << 8 | 128 << 16), float(128 | 128 << 8 | 128 << 16),
                               float(128 | 128 << 8 | 128 << 16)};
        require(!decode_detail_row(over, out), "hand preset 9 rejected");
        const float nan[3] = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
        require(!decode_detail_row(nan, out), "NaN rejected");
        const float frac[3] = {0.5f, 0, 0};
        require(!decode_detail_row(frac, out), "fraction rejected");
    }
    // The whole block: rows decode onto their character; repeats and default
    // groups are rejected and counted.
    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.abi = kWireAbi;
    block.header.sequence = 2;
    std::uint32_t n = 0;
    const auto push = [&](std::uint32_t uid, std::uint32_t key, const float v[3]) {
        block.rows[n] = RigWireRow{uid, key, {v[0], v[1], v[2]}};
        ++n;
    };
    float hands[3], face[3];
    encode_detail_row(p, DetailGroup::Hands, hands);
    encode_detail_row(p, DetailGroup::Face, face);
    push(7, kDetailKey, hands);
    push(7, kDetailKey, face);
    push(8, kDetailKey, hands);
    push(8, kDetailKey, hands);  // repeat
    Pose zero;
    zero.set_detail(Detail::Jaw, 0);
    const float default_row[3] = {float(2 | 128 << 8 | 128 << 16), float(128 | 128 << 8 | 128 << 16),
                                  float(128 | 128 << 8 | 128 << 16)};
    push(9, kDetailKey, default_row);  // an all-default group
    const float reserved[3] = {0, 0, 0};
    push(9, kMeshGroupKey, reserved);
    block.header.count = n;
    PoseConfig config;
    require(decode(block, config), "block decodes");
    const Pose* seven = config.find(7);
    require(seven && seven->details == p.details && seven->looking(), "both groups on 7");
    const Pose* eight = config.find(8);
    require(eight && eight->detail(Detail::HandCurlR) == 100 && eight->group_default(DetailGroup::Face),
            "hands only on 8");
    require(config.find(9) == nullptr && config.rejected == 3,
            "repeat, default and reserved rows rejected");
    // Hand presets: the slider values a click sets.
    require(hand_preset_shape(HandPreset::Fist).curl == 100 &&
                hand_preset_shape(HandPreset::Open).spread > 0 &&
                hand_preset_shape(HandPreset::None).curl == 0,
            "hand preset shapes");
    for (int i = 1; i < int(HandPreset::Count); ++i) {
        const HandShape shape = hand_preset_shape(HandPreset(i));
        require(shape.curl == clamp_detail(Detail::HandCurlL, shape.curl) &&
                    shape.spread == clamp_detail(Detail::HandSpreadL, shape.spread) &&
                    shape.thumb == clamp_detail(Detail::HandThumbL, shape.thumb),
                "preset shapes sit inside the slider ranges");
    }
}

void test_bad_input() {
    const Fixture f;
    // A rig built for another skeleton is ignored (plain pose_deltas).
    Pose p;
    p.set_detail(Detail::HandCurlL, 100);
    ExpressionRig other = f.rig;
    other.bone_count = 3;
    const auto deltas = character_deltas(f.skeleton, f.map, &other, p, nullptr);
    for (const Quat& q : deltas)
        require(q.x == 0 && q.y == 0 && q.z == 0 && q.w == 1, "a mismatched rig moves nothing");
    Skeleton shaped;
    require(!shape_skeleton(f.skeleton, f.skeleton, other, p, shaped), "no shape for a mismatch");
    require(!shape_skeleton(f.skeleton, f.skeleton, f.rig, Pose{}, shaped),
            "no shape without details");
    // Look at camera with a NaN target is never valid input to the solve.
    LookTarget nan{true, {std::numeric_limits<float>::quiet_NaN(), 0, 0}};
    Pose look;
    look.set_detail(Detail::LookAt, 1);
    const auto posed = solve(f, look, &nan);
    require(finite_pose(posed), "a NaN target leaves the pose finite");
}

// ----- installed game ------------------------------------------------------------------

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

std::string name_of(const Skeleton& s, int bone) { return bone >= 0 ? s.names[std::size_t(bone)] : "-"; }

// `s` with every root turned by `q` about the model origin: the same pose
// pitched / rolled as a whole, as a diving or rolling clip carries it.
Skeleton turned(const Skeleton& s, const Quat& q) {
    Skeleton out = s;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s.parents[i] >= 0)
            continue;
        BoneTransform& t = out.bind_local[i];
        float p[3] = {t.position[0], t.position[1], t.position[2]}, r[3];
        quat_rotate(q, p, r);
        for (int axis = 0; axis < 3; ++axis)
            t.position[axis] = r[axis];
        t.rotation = quat_normalize(quat_multiply(q, t.rotation));
    }
    return out;
}

// The model pose of `pose` on `base` the way solve_rig shapes it.
std::vector<BoneTransform> posed_on(const Skeleton& base, const Skeleton& bind, const RigMap& map,
                                    const ExpressionRig& rig, const Pose& pose,
                                    const Skeleton* reference) {
    // The reference rides into the shaping too, as in the runtime.
    Skeleton shaped;
    const Skeleton& shown =
        shape_skeleton(base, bind, rig, pose, shaped, reference) ? shaped : base;
    std::vector<BoneTransform> model;
    require(solve_model(shown, character_deltas(shown, map, &rig, pose, nullptr, reference), model),
            "posed solve");
    return model;
}

// Every quick control and every hand / face / extras detail (no Look at) at
// a mid value, so one pose exercises every axis a hero offers.
Pose every_control(int sign) {
    Pose pose;
    for (std::size_t c = 0; c < kControlCount; ++c) {
        const ControlInfo& info = control_info(Control(c));
        pose.set_control(Control(c), sign > 0 ? info.max_deg * 0.4f : info.min_deg * 0.4f);
    }
    for (std::size_t d = 0; d < kDetailCount; ++d) {
        const Detail detail = Detail(d);
        if (detail == Detail::LookAt || detail == Detail::HeadFollow)
            continue;
        const DetailInfo& info = detail_info(detail);
        pose.set_detail(detail, float(sign > 0 ? info.max : info.min) * 0.6f);
    }
    pose.set_detail(Detail::HandPresetL, float(int(HandPreset::Grip)));
    pose.set_detail(Detail::HandPresetR, float(int(HandPreset::Fist)));
    return pose;
}

// Ivy on Bind, Idle and her flying ultimate: Arm raise lifts toward her posed
// head, Wing flap strokes the tips up with the membrane ribs, Wing fold sweeps
// them back along her back, and Fist curls finger_extra toward the palm.
void test_ivy_installed(const dolly::vnmclip::ClipLibrary& library, const Skeleton& bind,
                        const ExpressionRig& rig) {
    const auto classes = classify(bind);
    const RigMap map = build_rig_map(bind, classes);
    for (const char* name : {"wing_0_L", "wing_2_R", "segment_a_0_L", "segment_b_0_R", "tail_0"})
        require(classes[std::size_t(find(bind, name))].region == Region::Extras,
                std::string("Ivy: ") + name + " lists under Extras");
    for (const char* name : {"wing_0_L", "wing_0_R", "tail_0"})
        require(all_bone(classes, bind.parents, std::size_t(find(bind, name))),
                std::string("Ivy: All shows the appendage root ") + name);
    require(!all_bone(classes, bind.parents, std::size_t(find(bind, "wing_1_L"))),
            "Ivy: All shows only an appendage's root");
    for (int s = 0; s < 2; ++s) {
        const WingRig& w = rig.wings;
        require(w.rib_count[s] == 2 && w.tip[s] == find(bind, s ? "wing_end_R" : "wing_end_L"),
                "Ivy: two membrane ribs and the tip per wing");
        for (int r = 0; r < w.rib_count[s]; ++r)
            require(name_of(bind, w.ribs[s][r]).rfind("segment_", 0) == 0 && w.rib_joint[s][r] == 2 &&
                        w.rib_share[s][r] > 0.2f && w.rib_share[s][r] <= 1.0f,
                    "Ivy: the ribs fan with wing_2");
    }
    const PresetEntry* preset = find_idle_preset("models/heroes_wip/ivy/ivy.vmdl");
    require(preset != nullptr, "Ivy idle preset");
    Skeleton idle;
    require(apply_preset(bind, preset_bones(*preset), preset->count, idle) > 0, "Ivy idle");
    std::vector<BoneTransform> bind_model;
    require(solve_model(bind, {}, bind_model), "Ivy bind solve");
    struct Base {
        std::string label;
        Skeleton skeleton;
        const Skeleton* reference;
    };
    std::vector<Base> bases{{"bind", bind, nullptr}, {"idle", idle, nullptr}};
    std::string error;
    int clips = 0;
    for (const char* stem : {"falling_grace_flying_loop", "falling_grace_flying_dive"}) {
        const std::string path = std::string("models/heroes_staging/tengu/tengu_v2/clips/") + stem +
                                 ".vnmclip_c";
        const auto clip = dolly::vnmclip::load_clip(library, path, &error);
        if (!clip) {
            std::printf("  ivy: %s not in this build\n", stem);
            continue;
        }
        for (double t : {0.1, 0.5, 0.9}) {
            Base base{std::string(stem) + "@" + std::to_string(t).substr(0, 3), idle, &bind};
            std::vector<BoneTransform> frame;
            require(dolly::vnmclip::sample_clip(*clip, idle, t * clip->duration, true, true, frame),
                    "Ivy: sample " + path);
            base.skeleton.bind_local = frame;
            bases.push_back(std::move(base));
        }
        ++clips;
    }
    require(clips == 2, "Ivy: both flying ultimate clips decode");
    // The wings ride the chest bone they hang from.
    const int chest = bind.parents[std::size_t(find(bind, "wing_0_L"))];
    const auto bone = [&](const char* name) { return std::size_t(find(bind, name)); };
    for (const Base& base : bases) {
        std::vector<BoneTransform> rest;
        require(solve_model(base.skeleton, {}, rest), "Ivy base solve");
        // The posed chest frame (upright bases: the model axes).
        const Quat carry = base.reference
                               ? quat_normalize(quat_multiply(rest[std::size_t(chest)].rotation,
                                                              quat_conjugate(bind_model[std::size_t(chest)].rotation)))
                               : Quat{};
        const Vec up = rotated(carry, {0, 0, 1}), forward = rotated(carry, {1, 0, 0}),
                  left = rotated(carry, {0, 1, 0});
        const auto moved = [&](const Pose& pose, const char* name) {
            const auto model = posed_on(base.skeleton, bind, map, rig, pose, base.reference);
            require(finite_pose(model), "Ivy: finite on " + base.label);
            return sub(model[bone(name)].position, rest[bone(name)].position);
        };
        const std::string at = "Ivy on " + base.label + ": ";
        Pose raise;
        raise.set_control(Control::ArmRaiseL, 45);
        if (base.reference)
            require(dot(moved(raise, "arm_lower_L"), up) > 4.0f,
                    at + "Arm raise lifts the elbow toward the posed head");
        Pose flap;
        flap.set_detail(Detail::WingFlap, 100);
        Pose down;
        down.set_detail(Detail::WingFlap, -100);
        Pose fold;
        fold.set_detail(Detail::WingFold, 100);
        for (int s = 0; s < 2; ++s) {
            const char* tip = s ? "wing_end_R" : "wing_end_L";
            const char* elbow = s ? "wing_2_R" : "wing_2_L";
            const char* rib = s ? "segment_b_end_R" : "segment_b_end_L";
            const Vec side = s ? Vec{-left.x, -left.y, -left.z} : left;
            const Vec lifted = moved(flap, tip);
            require(dot(lifted, up) > 25.0f, at + "Wing flap lifts the tip");
            // Down as far as the wing can still fall (a hanging idle wing
            // stops short of straight down).
            require(dot(moved(down, tip), up) < -5.0f,
                    at + "Wing flap -100 strokes it down (" +
                        std::to_string(dot(moved(down, tip), up)) + ")");
            // On Bind the wing's arm stands upright, so the stroke lives in
            // the spread hand and the elbow stays (no inward pull).
            if (base.label == "bind")
                require(len(moved(flap, elbow)) < 4.0f, at + "Wing flap keeps the wing's elbow in place");
            require(dot(moved(flap, rib), up) > 15.0f, at + "the membrane rib follows the stroke");
            const Vec folded = moved(fold, tip);
            require(std::abs(dot(folded, up)) < 4.0f, at + "Wing fold never tilts the wing up or down");
            // (A wing already swept back only tucks in across the spine.)
            require(dot(folded, side) < 0.5f && dot(folded, forward) < 5.0f,
                    at + "Wing fold sweeps the tip back and in (side " + std::to_string(dot(folded, side)) + " fwd " + std::to_string(dot(folded, forward)) + " up " + std::to_string(dot(folded, up)) + ")");
            if (base.label == "bind")
                require(dot(folded, forward) < -20.0f && dot(folded, side) < -30.0f &&
                            dot(moved(fold, rib), side) < -15.0f,
                        at + "Wing fold folds the spread wing and its membrane");
        }
        // Fist: Ivy's three fingers, the extra one included, flex toward
        // the palm on the posed hand.
        for (int s = 0; s < 2; ++s) {
            Pose fist;
            fist.set_detail(hand_detail(s, 0), float(int(HandPreset::Fist)));
            fist.set_detail(hand_detail(s, 1), 100);
            const auto model = posed_on(base.skeleton, bind, map, rig, fist, base.reference);
            float palm_raw[3];
            require(palm_normal(model, rig.hands[s], s, palm_raw), at + "posed palm");
            const Vec palm{palm_raw[0], palm_raw[1], palm_raw[2]};
            const FingerChain& extra = rig.hands[s].fingers[std::size_t(Finger::Pinky)];
            const Vec knuckle = unit(sub(model[std::size_t(extra.bones[1])].position,
                                         model[std::size_t(extra.bones[0])].position));
            require(std::asin(std::clamp(dot(knuckle, palm), -1.0f, 1.0f)) * kRad > 40.0f,
                    at + "Fist curls finger_extra toward the palm");
        }
    }
    std::printf("  ivy: %zu bases (bind, idle, flying clips) pass raise / flap / fold / fist\n",
                bases.size());
}

void test_installed() {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed control checks.\n");
        return;
    }
    std::string error;
    const auto library = dolly::vnmclip::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    std::size_t preset_count = 0;
    const PresetEntry* presets = idle_presets(preset_count);
    require(preset_count == 56, "56 bundled characters");
    std::size_t hands = 0, faces = 0, eyes = 0, tails = 0, curl_agree = 0, curl_checked = 0;
    std::size_t fists = 0, extras_bones = 0;
    float worst_carry = 0.0f;
    std::map<std::string, ExpressionRig> rigs;
    std::map<std::string, Skeleton> skeletons;
    for (std::size_t p = 0; p < preset_count; ++p) {
        const PresetEntry& entry = presets[p];
        const std::string slug = entry.slug;
        std::vector<std::uint8_t> bytes;
        require(library->read(std::string(entry.model) + "_c", bytes), "read " + slug);
        ModelResource model;
        require(load_model_resource(bytes.data(), bytes.size(), model, &error), slug + ": " + error);
        const Skeleton& bind = model.skeleton;
        const auto classes = classify(bind);
        const RigMap map = build_rig_map(bind, classes);
        const ExpressionRig rig = build_expression_rig(bind, classes, map, entry.model);
        require(rig.fits(bind), slug + ": fits");
        Skeleton idle;
        const bool has_idle = apply_preset(bind, preset_bones(entry), entry.count, idle) > 0;
        // Palm side against the hero's own stand idle: where its idle bends a
        // finger, Fist must bend it the same way (toward the palm).
        std::vector<BoneTransform> bind_model, idle_model;
        require(solve_model(bind, {}, bind_model), slug + ": bind solve");
        if (has_idle)
            require(solve_model(idle, {}, idle_model), slug + ": idle solve");
        for (int side = 0; side < 2; ++side) {
            if (!(rig.features & (side == 0 ? kFeatureHandL : kFeatureHandR)))
                continue;
            const HandRig& hand = rig.hands[side];
            float palm_raw[3];
            require(palm_normal(bind_model, hand, side, palm_raw), slug + ": palm");
            const Vec palm{palm_raw[0], palm_raw[1], palm_raw[2]};
            // Fist on the bind pose: every joint ends flexed toward the palm
            // by its full amount (65 and 90 degrees at the first two), on
            // both hands, whatever the bind hand already bends.
            Pose fist;
            fist.set_detail(hand_detail(side, 0), float(int(HandPreset::Fist)));
            fist.set_detail(hand_detail(side, 1), 100);
            fist.set_detail(hand_detail(side, 3), 90);
            Skeleton shaped;
            const Skeleton& base = shape_skeleton(bind, bind, rig, fist, shaped) ? shaped : bind;
            const auto deltas = character_deltas(base, map, &rig, fist, nullptr);
            std::vector<BoneTransform> posed;
            require(solve_model(base, deltas, posed) && finite_pose(posed), slug + ": fist finite");
            float posed_palm_raw[3];
            require(palm_normal(posed, hand, side, posed_palm_raw), slug + ": posed palm");
            const Vec posed_palm{posed_palm_raw[0], posed_palm_raw[1], posed_palm_raw[2]};
            for (Finger finger : {Finger::Index, Finger::Middle, Finger::Ring, Finger::Pinky}) {
                const FingerChain& chain = hand.fingers[std::size_t(finger)];
                if (chain.count < 3)
                    continue;
                const int last = chain.bones[chain.count - 1];
                const auto at_bone = [&](int b) { return posed[std::size_t(b)].position; };
                const Vec r = unit(sub(at_bone(chain.bones[0]),
                                       at_bone(bind.parents[std::size_t(chain.bones[0])])));
                const Vec s0 = unit(sub(at_bone(chain.bones[1]), at_bone(chain.bones[0])));
                const Vec s1 = unit(sub(at_bone(chain.bones[2]), at_bone(chain.bones[1])));
                const Vec hinge = unit(Vec{s0.y * posed_palm.z - s0.z * posed_palm.y,
                                           s0.z * posed_palm.x - s0.x * posed_palm.z,
                                           s0.x * posed_palm.y - s0.y * posed_palm.x});
                const auto flex = [&](Vec a, Vec b) {
                    const Vec c{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
                    return std::atan2(dot(c, hinge), dot(a, b)) * kRad;
                };
                (void)r;
                const float knuckle = std::asin(std::clamp(dot(s0, posed_palm), -1.0f, 1.0f)) * kRad;
                const float middle = flex(s0, s1);
                if (std::abs(knuckle - 65.0f) > 8.0f || std::abs(middle - 90.0f) > 8.0f)
                    std::printf("    %s %s: knuckle %.1f middle %.1f\n", slug.c_str(),
                                name_of(bind, last).c_str(), double(knuckle), double(middle));
                require(knuckle > 50.0f && knuckle < 80.0f && middle > 75.0f && middle < 105.0f,
                        slug + ": Fist flexes " + name_of(bind, chain.bones[0]) +
                            " inward by its full amount");
                ++fists;
                // Ground truth: the idle's own bend of this finger.
                if (has_idle) {
                    const Vec bend = sub(idle_model[std::size_t(last)].position,
                                         idle_model[std::size_t(chain.bones[0])].position);
                    const Vec bind_bend = sub(bind_model[std::size_t(last)].position,
                                              bind_model[std::size_t(chain.bones[0])].position);
                    // Compare in the hand's frame: undo the hand's idle turn.
                    const Quat back = quat_multiply(bind_model[std::size_t(hand.hand)].rotation,
                                                    quat_conjugate(idle_model[std::size_t(hand.hand)].rotation));
                    const Vec in_bind = rotated(back, bend);
                    const Vec delta{in_bind.x - bind_bend.x, in_bind.y - bind_bend.y,
                                    in_bind.z - bind_bend.z};
                    if (len(delta) > 0.25f * len(bind_bend)) {
                        ++curl_checked;
                        if (dot(delta, palm) > 0.0f)
                            ++curl_agree;
                    }
                }
            }
        }
        if (rig.features & kFeatureHands)
            ++hands;
        if (rig.features & kFeatureFace)
            ++faces;
        if (rig.features & kFeatureEyes)
            ++eyes;
        if (rig.features & kFeatureTail)
            ++tails;
        // Every control at both extremes, Look at camera from several
        // directions, on Bind and Idle: finite.
        for (int extreme = 0; extreme < 2; ++extreme) {
            Pose all;
            for (std::size_t d = 0; d < kDetailCount; ++d) {
                const DetailInfo& info = detail_info(Detail(d));
                all.set_detail(Detail(d), float(extreme ? info.max : info.min));
            }
            all.set_detail(Detail::LookAt, 1);
            for (const Skeleton* base : {&bind, has_idle ? &idle : &bind}) {
                for (const float target : {-300.0f, 300.0f}) {
                    LookTarget look{true, {target, 120, 70}};
                    Skeleton shaped;
                    const Skeleton& b = shape_skeleton(*base, bind, rig, all, shaped) ? shaped : *base;
                    const auto deltas = character_deltas(b, map, &rig, all, &look);
                    std::vector<Matrix3x4> world(b.size());
                    BoneTransform root = at(10, 20, 30);
                    require(solve_world(b, deltas, root, world.data(), world.size()),
                            slug + ": world solve");
                    for (const auto& m : world)
                        for (const auto& row : m.m)
                            for (float v : row)
                                require(std::isfinite(v), slug + ": finite matrices");
                }
            }
        }
        // Posed frame: the same pose pitched and rolled as a whole (a dive,
        // a barrel roll) with the upright pose as reference moves every bone
        // exactly as the upright result turned by that rotation, for every
        // quick control and every hand, face and extras detail. Upright
        // (no reference, or the base itself) stays bitwise the model axes.
        {
            static const float kTilt[3] = {0.31f, -0.83f, 0.46f};
            const Quat tilt = quat_axis_angle(kTilt, 1.9f);
            for (const Skeleton* upright : {&bind, has_idle ? &idle : &bind}) {
                const Skeleton pitched = turned(*upright, tilt);
                float worst = 0.0f;
                std::string worst_bone;
                for (int sign : {1, -1}) {
                    const Pose pose = every_control(sign);
                    const auto flat = posed_on(*upright, bind, map, rig, pose, nullptr);
                    const auto same = posed_on(*upright, bind, map, rig, pose, upright);
                    for (std::size_t b = 0; b < flat.size(); ++b)
                        for (int axis = 0; axis < 3; ++axis)
                            require(flat[b].position[axis] == same[b].position[axis],
                                    slug + ": an upright reference is not exact");
                    const auto tilted = posed_on(pitched, bind, map, rig, pose, upright);
                    require(finite_pose(tilted), slug + ": pitched pose finite");
                    for (std::size_t b = 0; b < flat.size(); ++b) {
                        const Vec expect = rotated(tilt, {flat[b].position[0], flat[b].position[1],
                                                          flat[b].position[2]});
                        const Vec got{tilted[b].position[0], tilted[b].position[1],
                                      tilted[b].position[2]};
                        const float off = len(Vec{got.x - expect.x, got.y - expect.y,
                                                  got.z - expect.z});
                        if (off > worst) {
                            worst = off;
                            worst_bone = bind.names[b];
                        }
                    }
                }
                worst_carry = std::max(worst_carry, worst);
                require(worst < 0.05f, slug + ": quick pose and extras turn with the posed frame (" +
                                           std::to_string(worst) + " u off at " + worst_bone + ")");
            }
        }
        // Regions: helpers list under Other, every real bone somewhere else,
        // and the region's dots keep each appendage's first joints.
        {
            std::size_t extras = 0;
            for (std::size_t b = 0; b < classes.size(); ++b) {
                const BoneClass& c = classes[b];
                require(c.region != Region::Count, slug + ": a bone without a region");
                require(c.helper == (c.region == Region::Other),
                        slug + ": " + bind.names[b] + " helper / Other mismatch");
                if (c.region == Region::Extras)
                    ++extras;
            }
            extras_bones += extras;
            const auto dots = handle_bones(classes, bind.parents, Region::Extras);
            std::size_t roots = 0, shown_roots = 0;
            for (std::size_t b = 0; b < classes.size(); ++b) {
                if (classes[b].region != Region::Extras)
                    continue;
                const int parent = bind.parents[b];
                if (parent >= 0 && classes[std::size_t(parent)].region == Region::Extras)
                    continue;
                ++roots;
                if (std::find(dots.begin(), dots.end(), int(b)) != dots.end())
                    ++shown_roots;
            }
            require(shown_roots == std::min(roots, kMaxBoneHandles),
                    slug + ": Extras dots cut an appendage root");
            // "All" prioritizes core body role joints over Extras roots so
            // high-appendage heroes never drop main limbs under the handle cap.
            const auto all_dots = handle_bones(classes, bind.parents, Region::Count);
            for (std::size_t b = 0; b < classes.size(); ++b) {
                const BoneClass& c = classes[b];
                if (c.role != Role::None && !c.helper && c.rank <= 1 && c.region != Region::Extras)
                    require(std::find(all_dots.begin(), all_dots.end(), int(b)) != all_dots.end(),
                            slug + ": All dots dropped core role bone " + bind.names[b]);
            }
        }
        std::printf("  %-24s hands %c%c eyes %-14s jaw %-8s lids %zu face %2zu krill %c wings %d/%d "
                    "tail %2zu\n",
                    entry.slug, (rig.features & kFeatureHandL) ? 'L' : '-',
                    (rig.features & kFeatureHandR) ? 'R' : '-',
                    (rig.features & kFeatureEyes) ? name_of(bind, rig.face.eyes[0]).c_str() : "-",
                    name_of(bind, rig.face.jaw).c_str(),
                    std::size_t(std::count_if(rig.face.bones.begin(), rig.face.bones.end(),
                                              [](const FaceBone& b) {
                                                  return b.part == FacePart::LidUpper ||
                                                         b.part == FacePart::LidLower;
                                              })),
                    rig.face.bones.size(), (rig.features & kFeatureKrill) ? 'Y' : '-',
                    rig.wings.count[0], rig.wings.count[1], rig.tail.size());
        rigs.emplace(slug, rig);
        skeletons.emplace(slug, bind);
    }
    const auto check = [&](const char* slug) -> std::pair<const ExpressionRig&, const Skeleton&> {
        require(rigs.count(slug) == 1, std::string(slug) + " installed");
        return {rigs.at(slug), skeletons.at(slug)};
    };
    {
        const auto [rig, s] = check("abrams");
        require((rig.features & kFeatureHands) == kFeatureHands, "Abrams: both hands");
        require(name_of(s, rig.face.eyes[0]) == "eye_L" && name_of(s, rig.face.eyes[1]) == "eye_R",
                "Abrams: the eyeballs, not the lid containers");
        require(name_of(s, rig.face.jaw) == "jaw", "Abrams: jaw");
        require((rig.features & kFeatureFace) == kFeatureFace, "Abrams: every face control");
        require(name_of(s, rig.tail.front()) == "tail_0" && name_of(s, rig.tail.back()) == "tail_13",
                "Abrams: tail_0..13");
        require(name_of(s, rig.hands[0].fingers[1].bones[0]) == "finger_index_0_L" &&
                    name_of(s, rig.hands[1].fingers[4].bones[2]) == "finger_pinky_2_R",
                "Abrams: finger chains");
        int pivots = 0;
        for (const FaceBone& fb : rig.face.bones)
            if (fb.part == FacePart::LidUpper || fb.part == FacePart::LidLower) {
                require(name_of(s, fb.bone).find("_pivot_") != std::string::npos,
                        "Abrams: lids by their pivots");
                ++pivots;
            }
        require(pivots == 12, "Abrams: six lid pivots an eye");
    }
    {
        const auto [rig, s] = check("haze");
        require((rig.features & kFeatureHands) == kFeatureHands, "Haze: both hands");
        require((rig.features & (kFeatureFace | kFeatureExtras)) == 0, "Haze: no face or extras");
    }
    {
        const auto [rig, s] = check("ivy");
        require((rig.features & kFeatureWings) && rig.wings.count[0] == 3 && rig.wings.count[1] == 3 &&
                    name_of(s, rig.wings.bones[0][0]) == "wing_0_L" &&
                    name_of(s, rig.wings.bones[1][2]) == "wing_2_R",
                "Ivy: wing_0..2 each side");
        require((rig.features & kFeatureTail) && (rig.features & kFeatureJaw), "Ivy: tail and jaw");
        require(!(rig.features & kFeatureKrill), "Ivy: no Krill");
    }
    // Build 6895 faces: the full facial rigs, the tongues, the jaw-only and
    // eyes-only heroes, and the forward necks that once twisted the face.
    for (const char* slug : {"abrams", "mcginnis"}) {
        const auto [rig, s] = check(slug);
        const std::string who = slug;
        require((rig.features & (kFeatureLips | kFeatureNose | kFeatureTongue | kFeatureSquint)) ==
                    (kFeatureLips | kFeatureNose | kFeatureTongue | kFeatureSquint),
                who + ": lips, nose, tongue and squint");
        require(rig.face.tongue.size() == 3 && name_of(s, rig.face.tongue[0]) == "tongue_0" &&
                    name_of(s, rig.face.tongue[2]) == "tongue_2",
                who + ": tongue_0..2");
        int parts[kFacePartCount]{};
        for (const FaceBone& fb : rig.face.bones)
            ++parts[std::size_t(fb.part)];
        for (FacePart p : {FacePart::LipUpper, FacePart::LipLower, FacePart::Squint,
                           FacePart::AboveEye, FacePart::Forehead, FacePart::Nose,
                           FacePart::Cheekbone, FacePart::Chin})
            require(parts[std::size_t(p)] >= 2, who + ": every FACS region maps");
        require(rig.face.calibration.jaw_max_deg == 22.0f, who + ": calibrated");
        for (int p = 1; p < int(FacePreset::Count); ++p)
            require(face_preset_supported(FacePreset(p), rig.features),
                    who + ": every preset offered");
        // Wink closes the left eye only, on the real lids.
        std::vector<BoneTransform> rest, posed;
        Pose wink;
        wink.set_detail(Detail::FacePreset, float(int(FacePreset::Wink)));
        wink.set_detail(Detail::ExprStrength, 100);
        const RigMap map = build_rig_map(s, classify(s));
        Skeleton shaped;
        const Skeleton& b = shape_skeleton(s, s, rig, wink, shaped) ? shaped : s;
        require(solve_model(s, {}, rest) &&
                    solve_model(b, character_deltas(b, map, &rig, wink, nullptr), posed) &&
                    finite_pose(posed),
                who + ": Wink solves");
        const auto lid_drop = [&](const char* name) {
            const int bone = find(s, name);
            require(bone >= 0, who + ": " + name);
            return rest[std::size_t(bone)].position[2] - posed[std::size_t(bone)].position[2];
        };
        require(lid_drop("lid_upper_mid_L") > 0.2f && std::abs(lid_drop("lid_upper_mid_R")) < 0.02f,
                who + ": Wink closes only the left eye");
    }
    for (const char* slug : {"silver_wolf", "vyper", "rat_king", "ivy"}) {
        const auto [rig, s] = check(slug);
        std::vector<BoneTransform> rest;
        require(solve_model(s, {}, rest), std::string(slug) + ": bind solve");
        float fwd[3], up[3];
        require(head_frame(rest, s, rig.face, fwd, up), std::string(slug) + ": head frame");
        require(fwd[0] > 0.8f && up[2] > 0.8f,
                std::string(slug) + ": a forward neck keeps the face upright and forward");
        require(!has_face_presets(rig.features), std::string(slug) + ": no expression presets");
    }
    for (const char* slug : {"ivy", "vyper"}) {
        const auto [rig, s] = check(slug);
        require((rig.features & kFeatureTongue) && rig.face.tongue.size() == 3,
                std::string(slug) + ": a three-joint tongue");
    }
    for (const char* slug : {"lash", "mina", "paige", "billy", "victor", "lady_geist", "silver",
                             "nurse_harrow", "rem", "haze"}) {
        const auto [rig, s] = check(slug);
        require(!has_face_presets(rig.features),
                std::string(slug) + ": eyes / jaw only, no dead preset pills");
    }
    require(!check("lash").first.face.calibration.bone_eyes &&
                check("lash").first.face.calibration.jaw_max_deg == 20.0f &&
                check("silver_wolf").first.face.calibration.jaw_max_deg == 28.0f,
            "installed heroes pick their calibration from the model path");
    test_ivy_installed(*library, check("ivy").second, check("ivy").first);
    std::printf("posed frame: worst %.2e u over every control on 56 pitched heroes; %zu Extras "
                "bones\n",
                double(worst_carry), extras_bones);
    {
        const auto [rig, s] = check("mo_krill");
        require((rig.features & kFeatureKrill) && name_of(s, rig.krill.head) == "rider_head" &&
                    rig.krill.arm_upper[0] >= 0 && rig.krill.arm_upper[1] >= 0 &&
                    !rig.krill.spine.empty(),
                "Mo & Krill: Krill's rider body");
        require(name_of(s, rig.hands[0].hand) == "hand_L" && (rig.features & kFeatureHands),
                "Mo & Krill: Mo's own hands");
        for (const auto& finger : rig.hands[0].fingers)
            for (int j = 0; j < finger.count; ++j)
                require(name_of(s, finger.bones[j]).rfind("rider_", 0) != 0,
                        "Mo & Krill: no rider finger on Mo's hand");
    }
    {
        const auto [rig, s] = check("vyper");
        require((rig.features & kFeatureTail) && rig.tail.size() == 8 && (rig.features & kFeatureJaw),
                "Vyper: tail_0..7 and jaw");
    }
    {
        const auto [rig, s] = check("lady_geist");
        require((rig.features & kFeatureEyes) && name_of(s, rig.face.eyes[0]) == "eye_0_L" &&
                    name_of(s, rig.face.eyes[1]) == "eye_0_R",
                "Lady Geist: eye_0_L / eye_0_R");
        require((rig.features & kFeatureHands) == kFeatureHands, "Lady Geist: hands");
    }
    for (const char* slug : {"calico", "apollo", "silver", "rem", "rat_king", "infernus"}) {
        const auto [rig, s] = check(slug);
        require(rig.features & kFeatureTail, std::string(slug) + ": tail");
    }
    for (const char* slug : {"amber_trooper", "sapphire_trooper", "amber_medic", "sapphire_medic",
                             "vindicta", "baba"}) {
        const auto [rig, s] = check(slug);
        require((rig.features & kFeatureHands) == kFeatureHands,
                std::string(slug) + ": both hands from their finger chains");
    }
    {
        // Three-finger hands: the extra finger takes the outer slot and Fist
        // curls it (checked above with every other three-joint finger).
        for (const char* slug : {"ivy", "vyper"}) {
            const auto [rig, s] = check(slug);
            for (int side = 0; side < 2; ++side) {
                const FingerChain& outer = rig.hands[side].fingers[std::size_t(Finger::Pinky)];
                require(outer.count == 2 &&
                            name_of(s, outer.bones[0]).rfind("finger_extra_0_", 0) == 0,
                        std::string(slug) + ": finger_extra is the outer finger");
            }
        }
        const auto [baba, bs] = check("baba");
        require(name_of(bs, baba.hands[0].hand) == "baba_hand_L" &&
                    name_of(bs, baba.hands[0].fingers[std::size_t(Finger::Index)].bones[0]) ==
                        "baba_finger_index_0_L" &&
                    baba.hands[1].fingers[std::size_t(Finger::Pinky)].count == 3,
                "Baba: baba_finger_* chains under baba_hand_*");
        const auto [vindicta, vs] = check("vindicta");
        require(name_of(vs, vindicta.hands[0].fingers[std::size_t(Finger::Index)].bones[0]) ==
                        "finger_index_meta_L" &&
                    vindicta.hands[0].fingers[std::size_t(Finger::Middle)].count == 3,
                "Vindicta: the index meta stands in for a numberless index");
        const auto [midboss, ms] = check("midboss");
        require(name_of(ms, midboss.hands[0].hand) == "up_hand_L" &&
                    (midboss.features & kFeatureHands) == kFeatureHands,
                "Midboss: the up_finger_* chains on its main hands");
        const auto [guardian, gs] = check("guardian");
        require((guardian.features & kFeatureHandL) && !(guardian.features & kFeatureHandR),
                "Guardian: one-joint fingers on its left hand only");
        const auto [bebop, bbs] = check("bebop");
        require(!(bebop.features & kFeatureHandL) && (bebop.features & kFeatureHandR),
                "Bebop: no finger bones on his left hand");
        const auto [mirage, mis] = check("mirage");
        for (const auto& finger : mirage.hands[1].fingers)
            for (int j = 0; j < finger.count; ++j)
                require(name_of(mis, finger.bones[j]).rfind("darm_", 0) != 0,
                        "Mirage: the detached arm's fingers stay off her own hand");
        // Point keeps the innermost finger straight even when Index is absent
        // (Troopers), and Fist turns 1-joint / 2-joint leaf fingers too
        // (Guardian, Vindicta index, Ivy / Vyper finger_extra).
        for (const char* slug : {"amber_trooper", "sapphire_trooper", "vindicta", "ivy", "vyper"}) {
            const auto [rig, s] = check(slug);
            const auto cls = classify(s);
            const RigMap rmap = build_rig_map(s, cls);
            Pose point;
            const HandShape shape = hand_preset_shape(HandPreset::Point);
            point.set_detail(Detail::HandPresetL, float(int(HandPreset::Point)));
            point.set_detail(Detail::HandCurlL, float(shape.curl));
            point.set_detail(Detail::HandThumbL, float(shape.thumb));
            Skeleton shaped;
            const Skeleton& base = shape_skeleton(s, s, rig, point, shaped) ? shaped : s;
            const auto deltas = character_deltas(base, rmap, &rig, point, nullptr);
            const int inner = rig.hands[0].inner_knuckle();
            const int outer = rig.hands[0].outer_knuckle();
            require(inner >= 0 && outer >= 0 && inner != outer,
                    std::string(slug) + ": Point has distinct inner and outer knuckles");
            const auto turn_deg = [&](int bone) {
                const Quat q = deltas[std::size_t(bone)];
                return 2.0f * std::acos(std::clamp(std::abs(q.w), 0.0f, 1.0f)) * kRad;
            };
            // On Point, the inner finger stays much straighter than the outer curled finger.
            require(turn_deg(outer) > 25.0f && turn_deg(outer) > turn_deg(inner) + 15.0f,
                    std::string(slug) + ": Point keeps inner finger straight and curls outer");
        }
        for (const char* slug : {"guardian", "vindicta", "ivy", "vyper"}) {
            const auto [rig, s] = check(slug);
            const auto cls = classify(s);
            const RigMap rmap = build_rig_map(s, cls);
            Pose fist, open;
            const HandShape fs = hand_preset_shape(HandPreset::Fist);
            const HandShape os = hand_preset_shape(HandPreset::Open);
            fist.set_detail(Detail::HandPresetL, float(int(HandPreset::Fist)));
            fist.set_detail(Detail::HandCurlL, float(fs.curl));
            open.set_detail(Detail::HandPresetL, float(int(HandPreset::Open)));
            open.set_detail(Detail::HandCurlL, float(os.curl));
            Skeleton sf, so;
            const Skeleton& bf = shape_skeleton(s, s, rig, fist, sf) ? sf : s;
            const Skeleton& bo = shape_skeleton(s, s, rig, open, so) ? so : s;
            const auto df = character_deltas(bf, rmap, &rig, fist, nullptr);
            const auto do_ = character_deltas(bo, rmap, &rig, open, nullptr);
            for (Finger f : {Finger::Index, Finger::Middle, Finger::Ring, Finger::Pinky}) {
                const FingerChain& chain = rig.hands[0].fingers[std::size_t(f)];
                if (chain.count < 1 || chain.count >= 3)
                    continue;
                const Quat rel = quat_multiply(df[std::size_t(chain.bones[0])],
                                               quat_conjugate(do_[std::size_t(chain.bones[0])]));
                const float deg = 2.0f * std::acos(std::clamp(std::abs(rel.w), 0.0f, 1.0f)) * kRad;
                require(deg > 30.0f, std::string(slug) + ": Fist vs Open moves short finger " +
                                         name_of(s, chain.bones[0]));
            }
            if (std::string(slug) == "vindicta") {
                // Verify Vindicta's 1-bone leaf index finger folds along its
                // rest +X axis into the palm rather than folding sideways.
                const auto rest = posed_on(s, s, rmap, rig, Pose{}, nullptr);
                const auto mf = posed_on(s, s, rmap, rig, fist, nullptr);
                const auto mo = posed_on(s, s, rmap, rig, open, nullptr);
                float palm[3];
                require(palm_normal(rest, rig.hands[0], 0, palm), "vindicta palm normal");
                const int idx_bone = rig.hands[0].fingers[std::size_t(Finger::Index)].bones[0];
                const int hand_bone = rig.hands[0].hand;
                auto rot = [](const Quat& q, float x, float y, float z) {
                    const float tx = 2.0f * (q.y * z - q.z * y);
                    const float ty = 2.0f * (q.z * x - q.x * z);
                    const float tz = 2.0f * (q.x * y - q.y * x);
                    return std::array<float, 3>{x + q.w * tx + (q.y * tz - q.z * ty),
                                                y + q.w * ty + (q.z * tx - q.x * tz),
                                                z + q.w * tz + (q.x * ty - q.y * tx)};
                };
                const auto x_rest = rot(rest[std::size_t(idx_bone)].rotation, 1.0f, 0.0f, 0.0f);
                const float kx = rest[std::size_t(idx_bone)].position[0] -
                                 rest[std::size_t(hand_bone)].position[0];
                const float ky = rest[std::size_t(idx_bone)].position[1] -
                                 rest[std::size_t(hand_bone)].position[1];
                const float kz = rest[std::size_t(idx_bone)].position[2] -
                                 rest[std::size_t(hand_bone)].position[2];
                const float sign =
                    (x_rest[0] * kx + x_rest[1] * ky + x_rest[2] * kz < 0.0f) ? -1.0f : 1.0f;
                const auto x_fist = rot(mf[std::size_t(idx_bone)].rotation, 1.0f, 0.0f, 0.0f);
                const auto x_open = rot(mo[std::size_t(idx_bone)].rotation, 1.0f, 0.0f, 0.0f);
                const float dpx = (x_fist[0] - x_open[0]) * sign;
                const float dpy = (x_fist[1] - x_open[1]) * sign;
                const float dpz = (x_fist[2] - x_open[2]) * sign;
                const float toward_palm = dpx * palm[0] + dpy * palm[1] + dpz * palm[2];
                const float dlen = std::sqrt(dpx * dpx + dpy * dpy + dpz * dpz);
                require(dlen > 0.7f && toward_palm / dlen > 0.85f,
                        "vindicta: 1-bone leaf index folds toward palm along rest +X axis");
            }
        }
    }
    std::printf("idle bends agreeing with the palm side: %zu of %zu fingers\n", curl_agree,
                curl_checked);
    // Idles hold weapons with straight trigger fingers and splayed claws, so
    // this is a vote, not a rule; the flexion checks above are the rule.
    require(curl_checked >= 100 && curl_agree * 100 >= curl_checked * 75,
            "Fist curls toward the side most idles grip toward");
    std::printf("Fist flexed %zu fingers inward on both hands\n", fists);
    require(fists >= 300, "Fist checked on every hero's fingers");
    std::printf("installed: %zu characters, %zu with hands, %zu with a face (%zu with eyes), %zu "
                "with a tail\n",
                preset_count, hands, faces, eyes, tails);
    // Lash and Wraith's unweighted eyes are gated off, leaving 18 skinned eye rigs.
    require(hands >= 45 && eyes >= 18 && tails >= 8, "most heroes map hands, eyes and tails");
}

}  // namespace

int main() {
    try {
        test_names();
        test_mapping();
        test_hands();
        test_look_at();
        test_expressions();
        test_face_names();
        test_face_archetypes();
        test_calibrated_look();
        test_lid_tracking();
        test_face_presets();
        test_wire();
        test_face_wire();
        test_bad_input();
        test_installed();
    } catch (const std::exception& e) {
        std::cerr << "rig_controls_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("rig_controls_tests passed (%d checks)\n", gChecks);
    return 0;
}
