// Riggable characters: FK math, parent order and cycle guards, the Deadlock
// hero bone classifier on real bone lists, quick-pose directions, pose
// clamping, the DLYRIG01 wire decode, the bundled idle presets against the
// real Haze and Lash skeletons and clips, held accessories on Abrams' real
// skeleton, posed-limb culling bounds, the viewport bone-dot hit tests and the
// rotate rings (axes checked against the solver). Pure functions, no engine.
#include "dolly_rig_pose.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace dolly::rig;

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
bool near(float a, float b, float eps = 1e-3f) { return std::abs(a - b) <= eps; }

struct NamedBone {
    const char* name;
    int parent;
};

// Bone-name subsets of four Deadlock heroes, in their exact skeleton order
// (each list keeps every ancestor so parents stay valid; indices re-based).
// haze: 40 of 120 bones.
const NamedBone kHaze[] = {
    {"root_motion", -1}, {"leg_L_OFFSET", 0}, {"leg_R_OFFSET", 0}, {"arm_L_IKTARGET", 0},
    {"arm_R_IKTARGET", 0}, {"attachWorld", 0}, {"pelvis", -1}, {"spine_0", 6}, {"spine_1", 7},
    {"spine_2", 8}, {"spine_3", 9}, {"neck_0", 10}, {"head", 11}, {"clavicle_L", 10},
    {"arm_upper_L", 13}, {"arm_lower_L", 14}, {"hand_L", 15}, {"weapon_hand_L", 16},
    {"clavicle_R", 10}, {"arm_upper_R", 18}, {"arm_lower_R", 19}, {"hand_R", 20},
    {"weapon_hand_R", 21}, {"leg_upper_L", 6}, {"leg_lower_L", 23}, {"ankle_L", 24},
    {"ball_L", 25}, {"leg_upper_R", 6}, {"leg_lower_R", 27}, {"ankle_R", 28}, {"ball_R", 29},
    {"finger_index_meta_L", 16}, {"finger_index_0_L", 31}, {"forearm_tie_0_L", 15},
    {"finger_index_meta_R", 21}, {"finger_index_0_R", 34}, {"forearm_tie_0_R", 20},
    {"head_end", 12}, {"chestHier_OFFSET", 9}, {"weaponHier_JNT", 38},
};
// bebop: 42 of 259 bones (two roots, a cloth bone, gun parts on the forearm).
const NamedBone kBebop[] = {
    {"pelvis", -1}, {"spine_0", 0}, {"spine_1", 1}, {"spine_2", 2}, {"spine_3", 3}, {"neck_0", 4},
    {"head", 5}, {"clavicle_R", 4}, {"arm_upper_R", 7}, {"arm_lower_R", 8}, {"hand_R", 9},
    {"gunMain_0", 9}, {"clavicle_L", 4}, {"arm_upper_L", 12}, {"arm_lower_L", 13}, {"hand_L", 14},
    {"leg_upper_R", 0}, {"leg_lower_R", 16}, {"ankle_R", 17}, {"ball_R", 18}, {"leg_upper_L", 0},
    {"leg_lower_L", 20}, {"ankle_L", 21}, {"ball_L", 22}, {"root_motion", -1},
    {"leg_L_OFFSET", 24}, {"leg_R_OFFSET", 24}, {"arm_L_IKTARGET", 24}, {"arm_R_IKTARGET", 24},
    {"attachWorld", 24}, {"finger_index_meta_R", 10}, {"finger_index_0_R", 30},
    {"arm_upper_R_TWIST", 8}, {"kneePlate_0_R", 17}, {"leg_upper_R_TWIST", 16},
    {"kneePlate_0_L", 21}, {"leg_upper_L_TWIST", 20}, {"$cloth_m1p0", -1}, {"head_end", 6},
    {"weapon_hand_R", 10}, {"chestHier_OFFSET", 3}, {"weaponHier_JNT", 40},
};
// lash: 53 of 171 bones (hair, eyes, jaw, neck twist helper).
const NamedBone kLash[] = {
    {"root_motion", -1}, {"arm_R_IKTARGET", 0}, {"leg_L_OFFSET", 0}, {"leg_R_OFFSET", 0},
    {"attachWorld", 0}, {"pelvis", -1}, {"spine_0", 5}, {"spine_1", 6}, {"spine_2", 7},
    {"spine_3", 8}, {"neck_0", 9}, {"head", 10}, {"clavicle_L", 9}, {"arm_upper_L", 12},
    {"arm_lower_L", 13}, {"hand_L", 14}, {"clavicle_R", 9}, {"arm_upper_R", 16},
    {"arm_lower_R", 17}, {"hand_R", 18}, {"leg_upper_L", 5}, {"leg_lower_L", 20}, {"ankle_L", 21},
    {"ball_L", 22}, {"leg_upper_R", 5}, {"leg_lower_R", 24}, {"ankle_R", 25}, {"ball_R", 26},
    {"hair_a_0_R", 11}, {"hair_a_0_L", 11}, {"neck_0_TWIST", 10}, {"finger_index_meta_L", 15},
    {"finger_index_0_L", 31}, {"arm_upper_L_TWIST", 13}, {"elbow_helper_L", 13},
    {"scapula_0_L", 12}, {"finger_index_meta_R", 19}, {"finger_index_0_R", 36},
    {"arm_upper_R_TWIST", 17}, {"elbow_helper_R", 17}, {"scapula_0_R", 16},
    {"leg_upper_L_TWIST", 20}, {"leg_upper_R_TWIST", 24}, {"arm_L_IKTARGET", 0}, {"head_end", 11},
    {"eye_0_L", 11}, {"eye_0_R", 11}, {"jaw_0", 11}, {"jaw_end", 47}, {"weapon_hand_L", 15},
    {"weapon_hand_R", 19}, {"chestHier_OFFSET", 8}, {"weaponHier_JNT", 51},
};
// abrams: 48 of 499 bones (face rig bones under the head).
const NamedBone kAbrams[] = {
    {"root_motion", -1}, {"pelvis", 0}, {"spine_0", 1}, {"spine_1", 2}, {"spine_2", 3},
    {"spine_3", 4}, {"neck_0", 5}, {"head", 6}, {"clavicle_L", 5}, {"arm_upper_L", 8},
    {"arm_lower_L", 9}, {"hand_L", 10}, {"clavicle_R", 5}, {"arm_upper_R", 12},
    {"arm_lower_R", 13}, {"hand_R", 14}, {"weapon_hand_R", 15}, {"leg_upper_L", 1},
    {"leg_lower_L", 17}, {"ankle_L", 18}, {"ball_L", 19}, {"leg_upper_R", 1}, {"leg_lower_R", 21},
    {"ankle_R", 22}, {"ball_R", 23}, {"attachWorld", 0}, {"eye_0_L", 7}, {"eye_0_R", 7},
    {"jaw", 7}, {"jawline_R", 28}, {"jawline_L", 28}, {"jawbone_L", 28}, {"jawbone_R", 28},
    {"lip_lower_mid", 28}, {"brow_mid", 7}, {"neck_0_TWIST", 6}, {"finger_index_meta_L", 11},
    {"finger_index_0_L", 36}, {"arm_upper_L_TWIST", 9}, {"elbow_helper_L", 9}, {"scapula_0_L", 8},
    {"finger_index_meta_R", 15}, {"finger_index_0_R", 41}, {"arm_upper_R_TWIST", 13},
    {"elbow_helper_R", 13}, {"scapula_0_R", 12}, {"leg_upper_L_TWIST", 17},
    {"leg_upper_R_TWIST", 21},
};

template <std::size_t N>
Skeleton from_names(const NamedBone (&bones)[N]) {
    Skeleton skeleton;
    for (const auto& bone : bones) {
        skeleton.names.emplace_back(bone.name);
        skeleton.parents.push_back(std::int16_t(bone.parent));
        BoneTransform local{};
        local.position[2] = 1.0f;
        skeleton.bind_local.push_back(local);
    }
    return skeleton;
}

int index_of(const Skeleton& skeleton, const char* name) {
    for (std::size_t i = 0; i < skeleton.names.size(); ++i)
        if (skeleton.names[i] == name)
            return int(i);
    return -1;
}

// A small A-pose humanoid in Source model space (+X forward, +Y left, +Z up)
// with identity local rotations and joint positions close to a hero bind pose.
Skeleton humanoid() {
    struct Joint {
        const char* name;
        int parent;
        float x, y, z;  // model-space position
    };
    static const Joint kJoints[] = {
        {"root_motion", -1, 0, 0, 0},
        {"pelvis", -1, -0.5f, 0, 54},
        {"spine_0", 1, -0.5f, 0, 60},
        {"spine_1", 2, -0.5f, 0, 66},
        {"spine_2", 3, -0.5f, 0, 71},
        {"neck_0", 4, -0.5f, 0, 77},
        {"head", 5, -0.4f, 0, 82},
        {"head_end", 6, -0.4f, 0, 92},
        {"clavicle_L", 4, -0.5f, 3, 72},
        {"arm_upper_L", 8, -1.4f, 9.1f, 71.8f},
        {"arm_lower_L", 9, -1.9f, 12.5f, 61.5f},
        {"hand_L", 10, 0.4f, 16.1f, 50.7f},
        {"clavicle_R", 4, -0.5f, -3, 72},
        {"arm_upper_R", 12, -1.4f, -9.1f, 71.8f},
        {"arm_lower_R", 13, -1.9f, -12.5f, 61.5f},
        {"hand_R", 14, 0.4f, -16.1f, 50.7f},
        {"leg_upper_L", 1, -0.9f, 5.5f, 53.2f},
        {"leg_lower_L", 16, -0.5f, 7, 30},
        {"ankle_L", 17, -2.2f, 8, 5.3f},
        {"ball_L", 18, 5.2f, 8.5f, 0},
        {"leg_upper_R", 1, -0.9f, -5.5f, 53.2f},
        {"leg_lower_R", 20, -0.5f, -7, 30},
        {"ankle_R", 21, -2.2f, -8, 5.3f},
        {"ball_R", 22, 5.2f, -8.5f, 0},
    };
    Skeleton skeleton;
    for (const auto& joint : kJoints) {
        skeleton.names.emplace_back(joint.name);
        skeleton.parents.push_back(std::int16_t(joint.parent));
        BoneTransform local{};
        float px = 0, py = 0, pz = 0;
        if (joint.parent >= 0) {
            const auto& p = kJoints[joint.parent];
            px = p.x;
            py = p.y;
            pz = p.z;
        }
        local.position[0] = joint.x - px;
        local.position[1] = joint.y - py;
        local.position[2] = joint.z - pz;
        skeleton.bind_local.push_back(local);
    }
    return skeleton;
}

float distance(const BoneTransform& a, const BoneTransform& b) {
    const float dx = a.position[0] - b.position[0], dy = a.position[1] - b.position[1],
                dz = a.position[2] - b.position[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void math() {
    const float up[3] = {0, 0, 1};
    float out[3]{};
    // Positive pitch leans forward (+Z toward +X), positive yaw turns left
    // (+X toward +Y), positive roll tips +Y toward +Z.
    quat_rotate(angles_quat({90, 0, 0}), up, out);
    require(near(out[0], 1) && near(out[2], 0), "pitch +90 does not lean the up axis forward");
    const float forward[3] = {1, 0, 0};
    quat_rotate(angles_quat({0, 90, 0}), forward, out);
    require(near(out[1], 1) && near(out[0], 0), "yaw +90 does not turn forward to the left");
    const float left[3] = {0, 1, 0};
    quat_rotate(angles_quat({0, 0, 90}), left, out);
    require(near(out[2], 1), "roll +90 does not tip left up");
    // Composition: rotate(a*b, v) == rotate(a, rotate(b, v)).
    const Quat a = angles_quat({30, 40, 10}), b = angles_quat({-20, 15, 70});
    const float v[3] = {0.3f, -2.0f, 5.0f};
    float ab[3]{}, inner[3]{}, chained[3]{};
    quat_rotate(quat_multiply(a, b), v, ab);
    quat_rotate(b, v, inner);
    quat_rotate(a, inner, chained);
    for (int i = 0; i < 3; ++i)
        require(near(ab[i], chained[i]), "quaternion product order is wrong");
    float back[3]{};
    quat_rotate(quat_multiply(quat_conjugate(a), a), v, back);
    for (int i = 0; i < 3; ++i)
        require(near(back[i], v[i]), "conjugate does not invert");
    require(near(quat_normalize({0, 0, 0, 0}).w, 1), "degenerate quaternion does not fall back");
    // Matrix columns are the scaled rotated axes; column 3 the translation.
    BoneTransform t{};
    t.position[0] = 10;
    t.position[1] = 20;
    t.position[2] = 30;
    t.scale = 2;
    t.rotation = angles_quat({0, 90, 0});
    const Matrix3x4 m = to_matrix(t);
    require(near(m.m[1][0], 2) && near(m.m[0][0], 0), "matrix forward column is wrong");
    require(near(m.m[0][1], -2), "matrix left column is wrong");
    require(near(m.m[2][2], 2), "matrix up column is wrong");
    require(near(m.m[0][3], 10) && near(m.m[1][3], 20) && near(m.m[2][3], 30),
            "matrix translation is wrong");
    // Concatenation rotates and scales the child offset by the parent.
    BoneTransform child{};
    child.position[0] = 1;
    const BoneTransform world = concat(t, child);
    require(near(world.position[0], 10) && near(world.position[1], 22) && near(world.scale, 2),
            "concat does not rotate and scale the child offset");
}

void validity() {
    const Skeleton good = humanoid();
    require(valid_skeleton(good), "humanoid skeleton rejected");
    Skeleton forward = good;
    forward.parents[3] = 5;  // parent after child: a cycle risk for a single pass
    require(!valid_skeleton(forward), "forward parent accepted");
    Skeleton self = good;
    self.parents[4] = 4;
    require(!valid_skeleton(self), "self parent accepted");
    Skeleton range = good;
    range.parents[2] = -7;
    require(!valid_skeleton(range), "negative parent accepted");
    Skeleton mismatch = good;
    mismatch.parents.pop_back();
    require(!valid_skeleton(mismatch), "size mismatch accepted");
    Skeleton nan = good;
    nan.bind_local[3].position[1] = std::numeric_limits<float>::quiet_NaN();
    require(!valid_skeleton(nan), "NaN bind accepted");
    Skeleton zero = good;
    zero.bind_local[3].rotation = {0, 0, 0, 0};
    require(!valid_skeleton(zero), "zero quaternion accepted");
    Skeleton scale = good;
    scale.bind_local[3].scale = 0;
    require(!valid_skeleton(scale), "zero scale accepted");
    Skeleton empty_name = good;
    empty_name.names[2].clear();
    require(!valid_skeleton(empty_name), "empty bone name accepted");
    Skeleton long_name = good;
    long_name.names[2] = std::string(64, 'a');
    require(!valid_skeleton(long_name), "overlong bone name accepted");
    require(!valid_skeleton(Skeleton{}), "empty skeleton accepted");
    Skeleton huge;
    for (std::size_t i = 0; i <= kMaxBones; ++i) {
        huge.names.push_back("b" + std::to_string(i));
        huge.parents.push_back(std::int16_t(i == 0 ? -1 : 0));
        huge.bind_local.push_back({});
    }
    require(!valid_skeleton(huge), "too many bones accepted");
    std::vector<BoneTransform> out;
    require(!solve_model(forward, {}, out) && out.empty(), "invalid skeleton was solved");
    require(!solve_model(good, std::vector<Quat>(3), out), "delta count mismatch was solved");
    Matrix3x4 small[2];
    require(!solve_world(good, {}, BoneTransform{}, small, 2), "short output buffer was filled");
    require(!solve_world(good, {}, BoneTransform{}, nullptr, 100), "null output accepted");
    // A forward/cyclic skeleton must not hang or index out of range in the
    // classifier either.
    require(classify(self).size() == self.size(), "classifier refused a cyclic skeleton");
}

void fk() {
    const Skeleton skeleton = humanoid();
    std::vector<BoneTransform> model;
    require(solve_model(skeleton, {}, model), "bind pose did not solve");
    const int hand = index_of(skeleton, "hand_L");
    require(near(model[hand].position[1], 16.1f) && near(model[hand].position[2], 50.7f),
            "bind FK does not reproduce model positions");
    std::vector<BoneTransform> same;
    solve_model(skeleton, std::vector<Quat>(skeleton.size()), same);
    for (std::size_t i = 0; i < model.size(); ++i)
        for (int a = 0; a < 3; ++a)
            require(near(same[i].position[a], model[i].position[a]), "identity delta moved a bone");
    // Parent-carried axes: yaw the pelvis 90 degrees left, then pitch spine_0
    // forward 90. The head must lean toward the rotated forward (+Y).
    std::vector<Quat> deltas(skeleton.size());
    deltas[index_of(skeleton, "pelvis")] = angles_quat({0, 90, 0});
    deltas[index_of(skeleton, "spine_0")] = angles_quat({90, 0, 0});
    std::vector<BoneTransform> posed;
    solve_model(skeleton, deltas, posed);
    const int head = index_of(skeleton, "head");
    const int spine0 = index_of(skeleton, "spine_0");
    require(posed[head].position[1] - posed[spine0].position[1] > 15.0f,
            "child delta does not follow the parent's pose");
    require(std::abs(posed[head].position[2] - posed[spine0].position[2]) < 1.0f,
            "a 90 degree forward bend left the head above the spine");
    for (std::size_t i = 1; i < skeleton.size(); ++i) {
        const int p = skeleton.parents[i];
        if (p >= 0)
            require(near(distance(posed[i], posed[p]), distance(model[i], model[p]), 2e-3f),
                    "a pose stretched a bone");
    }
    // Non-identity bind rotations: a rotated parent frame must not change the
    // meaning of a model-axis delta (FK in the bind frame, delta in model axes).
    Skeleton twisted = skeleton;
    const int arm = index_of(twisted, "arm_upper_L");
    const Quat spin = angles_quat({20, -35, 50});
    twisted.bind_local[arm].rotation = spin;
    // Counter-rotate the children's offsets so bind positions stay identical.
    for (std::size_t i = 0; i < twisted.size(); ++i)
        if (twisted.parents[i] == arm) {
            float in[3] = {twisted.bind_local[i].position[0], twisted.bind_local[i].position[1],
                           twisted.bind_local[i].position[2]};
            quat_rotate(quat_conjugate(spin), in, twisted.bind_local[i].position);
            twisted.bind_local[i].rotation = quat_conjugate(spin);
        }
    std::vector<BoneTransform> twisted_bind;
    solve_model(twisted, {}, twisted_bind);
    for (std::size_t i = 0; i < model.size(); ++i)
        for (int a = 0; a < 3; ++a)
            require(near(twisted_bind[i].position[a], model[i].position[a], 2e-3f),
                    "counter-rotated bind changed positions");
    std::vector<Quat> raise(skeleton.size());
    raise[arm] = angles_quat({0, 0, 80});
    std::vector<BoneTransform> plain_posed, twisted_posed;
    solve_model(skeleton, raise, plain_posed);
    solve_model(twisted, raise, twisted_posed);
    for (int a = 0; a < 3; ++a)
        require(near(plain_posed[hand].position[a], twisted_posed[hand].position[a], 2e-3f),
                "a model-axis delta depends on the bone's own bind frame");
    // World: root translation, yaw and scale apply to every bone.
    BoneTransform root{};
    root.position[0] = 100;
    root.position[1] = -50;
    root.position[2] = 8;
    root.scale = 2;
    root.rotation = angles_quat({0, 90, 0});
    std::vector<Matrix3x4> world(skeleton.size());
    require(solve_world(skeleton, {}, root, world.data(), world.size()), "world solve failed");
    // hand_L at model (0.4, 16.1, 50.7) -> yaw 90: (-16.1, 0.4, 50.7) * 2 + root.
    require(near(world[hand].m[0][3], 100 - 32.2f, 2e-2f) &&
                near(world[hand].m[1][3], -50 + 0.8f, 2e-2f) &&
                near(world[hand].m[2][3], 8 + 101.4f, 2e-2f),
            "world matrix does not apply the root transform");
    require(near(world[hand].m[2][2], 2), "world matrix does not carry the root scale");
}

void classification() {
    struct Case {
        const char* label;
        Skeleton skeleton;
    };
    Case cases[] = {{"haze", from_names(kHaze)},
                    {"bebop", from_names(kBebop)},
                    {"lash", from_names(kLash)},
                    {"abrams", from_names(kAbrams)}};
    for (auto& c : cases) {
        require(valid_skeleton(c.skeleton), "real bone order is not parent-first");
        const auto classes = classify(c.skeleton);
        const RigMap map = build_rig_map(c.skeleton, classes);
        require(map.riggable(), "real hero is not riggable");
        require(control_mask(map) == (1u << kControlCount) - 1u,
                "a real hero does not offer every quick control");
        require(map.pelvis >= 0 && map.head >= 0, "pelvis/head missing");
        require(map.spine.size() == 4, "spine_0..spine_3 not found");
        for (std::size_t i = 0; i < map.spine.size(); ++i)
            require(c.skeleton.names[map.spine[i]] == "spine_" + std::to_string(i),
                    "spine chain out of order");
        require(map.neck.size() == 1 && c.skeleton.names[map.neck[0]] == "neck_0",
                "neck_0 not found (twist helpers must not count)");
        const char* sides[2] = {"L", "R"};
        for (int s = 0; s < 2; ++s) {
            const auto expect = [&](int index, const char* base) {
                require(index >= 0, "a core limb bone is missing");
                require(c.skeleton.names[index] == std::string(base) + "_" + sides[s],
                        "a core limb bone resolved to the wrong side or name");
            };
            expect(map.clavicle[s], "clavicle");
            expect(map.arm_upper[s], "arm_upper");
            expect(map.arm_lower[s], "arm_lower");
            expect(map.hand[s], "hand");
            expect(map.leg_upper[s], "leg_upper");
            expect(map.leg_lower[s], "leg_lower");
            expect(map.ankle[s], "ankle");
            expect(map.ball[s], "ball");
        }
        for (std::size_t i = 0; i < classes.size(); ++i) {
            const std::string& name = c.skeleton.names[i];
            const BoneClass& k = classes[i];
            require(k.region != Region::Count, "a bone kept no region");
            if (name == "root_motion" || name == "attachWorld" ||
                name.find("IKTARGET") != std::string::npos ||
                name.find("OFFSET") != std::string::npos || name[0] == '$')
                require(k.helper && k.role == Role::None, "an engine helper is not flagged");
            if (name == "root_motion" || name == "$cloth_m1p0" || name == "arm_L_IKTARGET")
                require(k.region == Region::Other, "a root helper is not in Other");
            if (name == "head_end")
                require(k.helper && k.region == Region::Other,
                        "a tip helper does not list under Other");
            if (name == "jaw_0" || name == "eye_0_L" || name == "brow_mid" ||
                name == "lip_lower_mid" || name == "jawline_L")
                require(k.region == Region::Head, "a head/face bone is not in Head");
            if (name == "hair_a_0_R")
                require(k.region == Region::Extras && !k.helper, "hair is not an Extras appendage");
            if (name == "weapon_hand_R" || name == "finger_index_0_R" || name == "gunMain_0" ||
                name == "elbow_helper_R" || name == "arm_upper_R_TWIST")
                require(k.region == Region::RightArm, "a right-arm child is not in Right arm");
            if (name == "finger_index_0_L" || name == "forearm_tie_0_L" || name == "scapula_0_L")
                require(k.region == Region::LeftArm, "a left-arm child is not in Left arm");
            if (name == "kneePlate_0_L" || name == "leg_upper_L_TWIST")
                require(k.region == Region::LeftLeg, "a left-leg child is not in Left leg");
            if (name == "kneePlate_0_R")
                require(k.region == Region::RightLeg, "a right-leg child is not in Right leg");
            if (name == "neck_0_TWIST")
                require(k.role == Role::None && k.region == Region::Head,
                        "neck twist helper took the neck role");
            if (name == "forearm_tie_0_L")
                require(k.role == Role::None, "forearm tie took the forearm role");
            if (name == "chestHier_OFFSET")
                require(k.helper, "hierarchy offset is not a helper");
        }
    }
    require(classify_name("Spine_2").role == Role::Spine && classify_name("Spine_2").chain == 2,
            "case-insensitive spine chain");
    require(classify_name("thigh_l").role == Role::LegUpper &&
                classify_name("thigh_l").side == Side::Left,
            "thigh synonym");
    require(classify_name("hand").role == Role::None, "an unsided hand must not take a role");
    // Modal G on a picked bone: limbs drive their IK target, the pelvis its
    // height, everything else only rotates.
    const auto move_of = [](const char* name) {
        return bone_move_target(classify_name(name), name);
    };
    require(move_of("hand_L") == int(Limb::ArmL) && move_of("arm_lower_R") == int(Limb::ArmR) &&
                move_of("arm_upper_L") == int(Limb::ArmL),
            "arm bones move their arm's IK target");
    require(move_of("thigh_l") == int(Limb::LegL) && move_of("ankle_R") == int(Limb::LegR),
            "leg bones move their leg's IK target");
    require(move_of("pelvis") == kBoneMovePelvis && move_of("root_motion") == kBoneMovePelvis,
            "pelvis and root_motion move the pelvis height");
    require(move_of("head") == kBoneMoveNone && move_of("spine_1") == kBoneMoveNone &&
                move_of("neck_0") == kBoneMoveNone,
            "head, spine and neck only rotate");
    require(classify_name("").region == Region::Other, "empty name classified");
    // A prop skeleton (one bone, no limbs) is not a character.
    Skeleton prop;
    prop.names = {"root"};
    prop.parents = {-1};
    prop.bind_local = {BoneTransform{}};
    const RigMap prop_map = build_rig_map(prop, classify(prop));
    require(!prop_map.riggable() && control_mask(prop_map) == 0, "a prop skeleton is riggable");
}

void quick_controls() {
    const Skeleton skeleton = humanoid();
    const RigMap map = build_rig_map(skeleton, classify(skeleton));
    require(map.riggable(), "humanoid not riggable");
    std::vector<BoneTransform> bind;
    solve_model(skeleton, {}, bind);
    const auto posed_with = [&](Control control, float degrees) {
        Pose pose;
        pose.set_control(control, degrees);
        std::vector<BoneTransform> out;
        solve_model(skeleton, pose_deltas(skeleton, map, pose), out);
        return out;
    };
    const int hand_l = index_of(skeleton, "hand_L"), hand_r = index_of(skeleton, "hand_R");
    const int head_end = index_of(skeleton, "head_end");
    const int ankle_l = index_of(skeleton, "ankle_L"), ankle_r = index_of(skeleton, "ankle_R");
    auto p = posed_with(Control::ArmRaiseL, 90);
    require(p[hand_l].position[2] > bind[hand_l].position[2] + 15 &&
                p[hand_l].position[1] > bind[hand_l].position[1],
            "L arm raise does not lift the left hand out and up");
    require(near(p[hand_r].position[2], bind[hand_r].position[2]), "L arm raise moved the R hand");
    p = posed_with(Control::ArmRaiseR, 90);
    require(p[hand_r].position[2] > bind[hand_r].position[2] + 15 &&
                p[hand_r].position[1] < bind[hand_r].position[1],
            "R arm raise does not lift the right hand out and up");
    p = posed_with(Control::ArmSwingL, 60);
    require(p[hand_l].position[0] > bind[hand_l].position[0] + 10, "arm swing is not forward");
    p = posed_with(Control::ElbowL, 90);
    require(p[hand_l].position[0] > bind[hand_l].position[0] + 8, "elbow bend is not forward");
    p = posed_with(Control::HeadPitch, 40);
    require(p[head_end].position[0] > bind[head_end].position[0] + 3, "head pitch is not forward");
    p = posed_with(Control::HeadYaw, 60);
    require(near(p[head_end].position[2], bind[head_end].position[2], 0.5f),
            "head yaw tipped the head");
    p = posed_with(Control::HeadRoll, 30);
    require(std::abs(p[head_end].position[1] - bind[head_end].position[1]) > 1.5f,
            "head roll did not tilt the head sideways");
    p = posed_with(Control::SpineBend, 45);
    require(p[head_end].position[0] > bind[head_end].position[0] + 10, "spine bend is not forward");
    p = posed_with(Control::SpineTwist, 45);
    require(p[hand_l].position[0] < bind[hand_l].position[0] - 3,
            "spine twist left does not swing the left hand back");
    p = posed_with(Control::SpineLean, 25);
    require(std::abs(p[head_end].position[1] - bind[head_end].position[1]) > 5.0f,
            "spine lean did not lean the torso sideways");
    p = posed_with(Control::LegStrideL, 45);
    require(p[ankle_l].position[0] > bind[ankle_l].position[0] + 15, "leg stride is not forward");
    p = posed_with(Control::KneeR, 90);
    require(p[ankle_r].position[0] < bind[ankle_r].position[0] - 15, "knee bend is not backward");
    // Controls compose: a bent elbow on a raised arm still bends forward.
    Pose both;
    both.set_control(Control::ArmRaiseL, 90);
    both.set_control(Control::ElbowL, 90);
    std::vector<BoneTransform> combined;
    solve_model(skeleton, pose_deltas(skeleton, map, both), combined);
    const auto raised = posed_with(Control::ArmRaiseL, 90);
    require(combined[hand_l].position[0] - raised[hand_l].position[0] > 5,
            "elbow bend does not follow a raised arm");
    // Deep override composes after the quick controls.
    Pose deep;
    deep.set_bone(bone_key("spine_0"), {45, 0, 0});
    solve_model(skeleton, pose_deltas(skeleton, map, deep), combined);
    require(combined[head_end].position[0] > bind[head_end].position[0] + 10,
            "deep spine override did not bend forward");
    Pose deep_and_quick = deep;
    deep_and_quick.set_control(Control::SpineBend, -45);
    std::vector<BoneTransform> cancel;
    solve_model(skeleton, pose_deltas(skeleton, map, deep_and_quick), cancel);
    require(cancel[head_end].position[0] < combined[head_end].position[0] - 5,
            "quick and deep pose do not compose");
    // Empty pose is the bind pose.
    std::vector<BoneTransform> rest;
    solve_model(skeleton, pose_deltas(skeleton, map, Pose{}), rest);
    for (std::size_t i = 0; i < rest.size(); ++i)
        for (int a = 0; a < 3; ++a)
            require(near(rest[i].position[a], bind[i].position[a]), "reset pose is not bind");
    // Every control has a sane, ordered range and a stable id.
    for (std::size_t i = 0; i < kControlCount; ++i) {
        const ControlInfo& info = control_info(Control(i));
        require(info.id && info.label && info.min_deg < info.max_deg, "control range invalid");
        require(info.min_deg <= 0 && info.max_deg >= 0, "control range excludes the rest pose");
    }
}

void pose_model() {
    require(bone_key("Head") == bone_key("head") && is_bone_key(bone_key("head")),
            "bone keys are not case-insensitive with bit 31");
    require(bone_key("arm_upper_L") != bone_key("arm_upper_R"), "L/R keys collide");
    // Pinned: dolly/rig_pose.py bone_key and saved projects use the same value.
    require(bone_key("head") == 0xb2694bc3u, "Bone key differs from dolly/rig_pose.py");
    Pose pose;
    require(pose.empty(), "new pose is not empty");
    require(pose.set_control(Control::ElbowL, 400) &&
                near(pose.controls[std::size_t(Control::ElbowL)], 150),
            "control not clamped high");
    require(pose.set_control(Control::ElbowL, -5) &&
                near(pose.controls[std::size_t(Control::ElbowL)], 0),
            "control not clamped low");
    require(!pose.set_control(Control::ElbowL, std::numeric_limits<float>::infinity()),
            "non-finite control accepted");
    require(!pose.set_control(Control::Count, 1), "out-of-range control accepted");
    const auto key = bone_key("spine_1");
    require(pose.set_bone(key, {500, -500, 10}), "bone override refused");
    const BoneAngles* a = pose.find(key);
    require(a && near(a->pitch, 180) && near(a->yaw, -180) && near(a->roll, 10),
            "bone override not clamped");
    require(pose.set_bone(key, {1, 2, 3}) && pose.bones.size() == 1, "replace duplicated a bone");
    require(pose.set_bone(key, {0, 0, 0}) && pose.bones.empty(), "zero override not erased");
    require(!pose.set_bone(5, {1, 0, 0}), "control id accepted as a bone key");
    require(!pose.set_bone(key, {std::numeric_limits<float>::quiet_NaN(), 0, 0}),
            "NaN bone override accepted");
}

RigWireBlock block_with(std::uint32_t count) {
    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, 8);
    block.header.sequence = 4;
    block.header.abi = kWireAbi;
    block.header.count = count;
    return block;
}

// Look at targets (DLYRIG01 rows kLookTargetKey / kLookPointKey).
void look_targets() {
    require(kLookTargetKey == 0x107u && kLookPointKey == 0x108u && kDetailLookTarget == 4,
            "look keys follow the attach key");
    std::uint32_t keys[2]{};
    float values[2][3]{};
    LookAim camera{};
    require(!camera.active() && encode_look_rows(camera, 7, keys, values) == 0,
            "the camera target writes no rows");
    LookAim object{};
    object.mode = LookMode::Object;
    object.uid = 0x12345u;
    require(object.active() && encode_look_rows(object, 7, keys, values) == 1 &&
                keys[0] == kLookTargetKey,
            "an object target is one row");
    require(values[0][0] == 1.0f && values[0][1] == float(0x2345u) && values[0][2] == 1.0f,
            "the uid rides as two 16-bit halves");
    require(encode_look_rows(LookAim{LookMode::Object, 7, {}}, 7, keys, values) == 0,
            "a character never looks at itself");
    LookAim point{};
    point.mode = LookMode::Point;
    point.point[0] = 120.5f;
    point.point[1] = -64.0f;
    point.point[2] = 2000.0f;
    require(encode_look_rows(point, 7, keys, values) == 2 && keys[0] == kLookTargetKey &&
                keys[1] == kLookPointKey && values[0][0] == 2.0f && values[1][2] == 2000.0f,
            "a point target is a target row plus its point");
    LookAim decoded{};
    bool pending = false;
    require(decode_look_target_row(values[0], 7, decoded, pending) && pending,
            "a point target waits for its point");
    require(decode_look_point_row(values[1], decoded) && decoded.mode == LookMode::Point &&
                decoded.same(point),
            "the point row completes it");
    const float self[3] = {1.0f, 7.0f, 0.0f};
    require(!decode_look_target_row(self, 7, decoded, pending), "a self target is refused");
    const float stray[3] = {3.0f, 0.0f, 0.0f};
    require(!decode_look_target_row(stray, 7, decoded, pending), "an unknown mode is refused");
    const float far[3] = {kLookPointLimit * 2.0f, 0.0f, 0.0f};
    require(!decode_look_point_row(far, decoded), "a point beyond the limit is refused");

    // Whole block: object and point targets decode; a point row alone is rejected.
    RigWireBlock block = block_with(4);
    std::uint32_t object_keys[2]{};
    float object_values[2][3]{};
    require(encode_look_rows(object, 3, object_keys, object_values) == 1, "object rows");
    block.rows[0] = {
        3, object_keys[0], {object_values[0][0], object_values[0][1], object_values[0][2]}};
    block.rows[1] = {5, keys[0], {values[0][0], values[0][1], values[0][2]}};
    block.rows[2] = {5, keys[1], {values[1][0], values[1][1], values[1][2]}};
    block.rows[3] = {6, keys[1], {values[1][0], values[1][1], values[1][2]}}; // orphan point
    PoseConfig config;
    require(decode(block, config), "look block decodes");
    const Pose* three = config.find(3);
    const Pose* five = config.find(5);
    require(three && three->look_aim.mode == LookMode::Object && three->look_aim.uid == 0x12345u,
            "object target decoded");
    require(five && five->look_aim.same(point), "point target decoded");
    require(config.rejected == 1 && !config.find(6), "an orphan point row is rejected");

    // The drawer's request (SceneSandboxRigDetail group 4).
    const double camera_request[7] = {4, 0, 0, 0, 0, 0, 0};
    const double object_request[7] = {4, 1, 42, 0, 0, 0, 0};
    const double point_request[7] = {4, 2, 10.5, -20, 30, 1, 0};
    require(valid_look_target_request(camera_request) &&
                valid_look_target_request(object_request) &&
                valid_look_target_request(point_request),
            "camera, object and point requests pass");
    const double bad_requests[][7] = {{4, 0, 1, 0, 0, 0, 0},   {4, 1, 0, 0, 0, 0, 0},
                                      {4, 1, 4.5, 0, 0, 0, 0}, {4, 3, 0, 0, 0, 0, 0},
                                      {4, 2, 1e7, 0, 0, 0, 0}, {4, 2, 0, 0, 0, 2, 0},
                                      {4, 2, 0, 0, 0, 0, 1},   {3, 0, 0, 0, 0, 0, 0}};
    for (const auto& request : bad_requests)
        require(!valid_look_target_request(request), "a bad look request is refused");
}

void wire() {
    RigWireBlock block = block_with(5);
    block.rows[0] = {7, std::uint32_t(Control::HeadYaw), {30, 0, 0}};
    block.rows[1] = {7, bone_key("spine_1"), {10, -20, 5}};
    block.rows[2] = {9, std::uint32_t(Control::KneeL), {45, 0, 0}};
    block.rows[3] = {9, std::uint32_t(Control::KneeL) + 100, {1, 0, 0}};  // unknown control
    block.rows[4] = {0, bone_key("head"), {1, 0, 0}};                     // zero uid
    PoseConfig config;
    require(decode(block, config), "valid rig block rejected");
    require(config.sequence == 4 && config.rejected == 2 && config.entries.size() == 2,
            "rig rows not decoded/rejected as expected");
    const Pose* seven = config.find(7);
    require(seven && near(seven->controls[std::size_t(Control::HeadYaw)], 30) &&
                seven->find(bone_key("spine_1")) &&
                near(seven->find(bone_key("spine_1"))->yaw, -20),
            "uid 7 pose wrong");
    require(config.find(9) && near(config.find(9)->controls[std::size_t(Control::KneeL)], 45),
            "uid 9 pose wrong");
    require(!config.find(3), "unknown uid found");

    RigWireBlock bad = block;
    bad.header.magic[0] = 'X';
    require(!decode(bad, config), "bad magic accepted");
    bad = block;
    bad.header.abi = 1;
    require(!decode(bad, config), "the ABI 1 (152-row) block accepted");
    bad.header.abi = 3;
    require(!decode(bad, config), "bad abi accepted");
    bad = block;
    bad.header.sequence = 5;
    require(!decode(bad, config), "odd (torn) sequence accepted");
    bad = block;
    bad.header.count = std::uint32_t(kWireMaxRows + 1);
    require(!decode(bad, config), "oversized count accepted");
    bad = block;
    bad.header.reserved = 1;
    require(!decode(bad, config), "non-zero reserved accepted");

    RigWireBlock rows = block_with(5);
    rows.rows[0] = {1, std::uint32_t(Control::ElbowR), {151, 0, 0}};  // above range
    rows.rows[1] = {1, std::uint32_t(Control::ElbowR), {10, 1, 0}};   // stray values
    rows.rows[2] = {1, bone_key("head"), {181, 0, 0}};                // bone out of range
    rows.rows[3] = {1, bone_key("neck_0"), {std::numeric_limits<float>::infinity(), 0, 0}};
    rows.rows[4] = {1, bone_key("neck_0"), {5, 0, 0}};
    require(decode(rows, config) && config.rejected == 4 && config.entries.size() == 1 &&
                config.entries[0].pose.bones.size() == 1,
            "invalid rig rows not rejected individually");
    RigWireBlock dup = block_with(2);
    dup.rows[0] = {1, bone_key("head"), {5, 0, 0}};
    dup.rows[1] = {1, bone_key("head"), {6, 0, 0}};
    require(decode(dup, config) && config.rejected == 1 &&
                near(config.find(1)->find(bone_key("head"))->pitch, 5),
            "duplicate bone row not rejected");
    RigWireBlock zeros = block_with(1);
    zeros.rows[0] = {1, std::uint32_t(Control::HeadPitch), {0, 0, 0}};
    require(decode(zeros, config) && config.entries.empty(), "all-zero pose kept an entry");
}
struct RefBone {
    const char* name;
    int parent;
    float position[3];
    float rotation[4];
    float scale;
};
struct RefLocal {
    const char* name;
    float rotation[4];
    float position[3];
};
#include "rig_preset_reference.inc"

template <std::size_t N>
Skeleton from_reference(const RefBone (&bones)[N]) {
    Skeleton skeleton;
    for (const auto& bone : bones) {
        skeleton.names.emplace_back(bone.name);
        skeleton.parents.push_back(std::int16_t(bone.parent));
        BoneTransform local{};
        for (int a = 0; a < 3; ++a)
            local.position[a] = bone.position[a];
        local.rotation = {bone.rotation[0], bone.rotation[1], bone.rotation[2], bone.rotation[3]};
        local.scale = bone.scale;
        skeleton.bind_local.push_back(local);
    }
    return skeleton;
}

// The bundled idle preset (extracted from the hero's own stand-idle clip in
// pak01_dir.vpk), applied to the hero's real VPK bind skeleton, must reproduce
// that clip's frame 0 bone by bone (rotation and position, Source units).
template <std::size_t B, std::size_t C>
void real_idle(const char* label, const char* model, const RefBone (&bind)[B],
               const RefLocal (&clip)[C]) {
    const Skeleton skeleton = from_reference(bind);
    require(valid_skeleton(skeleton), "reference skeleton is invalid");
    const PresetEntry* entry = find_idle_preset(model);
    require(entry != nullptr, "hero has no bundled idle preset");
    require(entry->count == C, "preset and clip reference list different bones");
    Skeleton idle;
    const std::size_t matched = apply_preset(skeleton, preset_bones(*entry), entry->count, idle);
    require(matched == entry->count, "a preset bone is missing from the real skeleton");
    float worst_q = 0, worst_t = 0;
    for (const auto& expect : clip) {
        const int bone = index_of(idle, expect.name);
        require(bone >= 0, "clip bone missing from the skeleton");
        const Quat& q = idle.bind_local[std::size_t(bone)].rotation;
        const float same = std::max({std::abs(q.x - expect.rotation[0]),
                                     std::abs(q.y - expect.rotation[1]),
                                     std::abs(q.z - expect.rotation[2]),
                                     std::abs(q.w - expect.rotation[3])});
        const float flip = std::max({std::abs(q.x + expect.rotation[0]),
                                     std::abs(q.y + expect.rotation[1]),
                                     std::abs(q.z + expect.rotation[2]),
                                     std::abs(q.w + expect.rotation[3])});
        worst_q = std::max(worst_q, std::min(same, flip));
        for (int a = 0; a < 3; ++a)
            worst_t = std::max(worst_t, std::abs(idle.bind_local[std::size_t(bone)].position[a] -
                                                 expect.position[a]));
    }
    require(worst_q < 2e-4f, "idle preset rotation differs from the game clip");
    require(worst_t < 5e-3f, "idle preset position differs from the game clip");
    // Bones the preset leaves alone (the face under the head) keep the bind.
    for (std::size_t i = 0; i < skeleton.size(); ++i) {
        bool listed = false;
        for (const auto& expect : clip)
            listed |= skeleton.names[i] == expect.name;
        if (listed)
            continue;
        for (int a = 0; a < 3; ++a)
            require(idle.bind_local[i].position[a] == skeleton.bind_local[i].position[a],
                    "a bone outside the preset moved");
    }
    // The idle pose really differs from the bind pose and stays a clean FK
    // input: the pelvis drops and both hands move.
    std::vector<BoneTransform> bind_model, idle_model;
    require(solve_model(skeleton, {}, bind_model) && solve_model(idle, {}, idle_model),
            "idle skeleton does not solve");
    const int hand_l = index_of(skeleton, "hand_L"), hand_r = index_of(skeleton, "hand_R");
    require(distance(bind_model[std::size_t(hand_l)], idle_model[std::size_t(hand_l)]) > 3.0f &&
                distance(bind_model[std::size_t(hand_r)], idle_model[std::size_t(hand_r)]) > 3.0f,
            "idle preset did not move the hands");
    // Quick controls layer on the idle base exactly as on the bind pose.
    const RigMap map = build_rig_map(idle, classify(idle));
    require(map.riggable(), "idle skeleton is not riggable");
    Pose pose;
    pose.preset = Preset::Idle;
    pose.set_control(Control::ArmRaiseL, 90);
    std::vector<BoneTransform> layered;
    require(solve_model(idle, pose_deltas(idle, map, pose), layered), "layered idle failed");
    // (Idle arms already reach forward, so the raise is checked as motion.)
    require(distance(layered[std::size_t(hand_l)], idle_model[std::size_t(hand_l)]) > 5.0f,
            "arm raise does not move the hand from the idle base");
    for (int a = 0; a < 3; ++a)
        require(near(layered[std::size_t(hand_r)].position[a],
                     idle_model[std::size_t(hand_r)].position[a], 1e-2f),
                "a left-arm control moved the right hand on the idle base");
    std::printf("  %s: %zu idle bones match the clip (max quaternion %.1e, position %.1e u)\n",
                label, matched, double(worst_q), double(worst_t));
}

void presets() {
    std::size_t count = 0;
    const PresetEntry* table = idle_presets(count);
    require(table && count >= 50, "bundled idle preset table is missing");
    std::size_t bones = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const PresetEntry& entry = table[i];
        require(entry.count > 0 && entry.count <= kMaxBones, "preset bone count out of range");
        require(i == 0 || std::strcmp(table[i - 1].model, entry.model) < 0,
                "preset table is not sorted by model");
        require(find_idle_preset(entry.model) == &entry, "preset lookup misses its own model");
        const PresetBone* list = preset_bones(entry);
        require(list != nullptr, "preset bones out of range");
        for (std::size_t b = 0; b < entry.count; ++b) {
            const PresetBone& bone = list[b];
            const float length = std::sqrt(bone.rotation[0] * bone.rotation[0] +
                                           bone.rotation[1] * bone.rotation[1] +
                                           bone.rotation[2] * bone.rotation[2] +
                                           bone.rotation[3] * bone.rotation[3]);
            require(is_bone_key(bone.key) && std::abs(length - 1.0f) < 1e-3f,
                    "preset bone is not a keyed unit rotation");
            for (float v : bone.position)
                require(std::isfinite(v) && std::abs(v) < 2048.0f, "preset bone position");
        }
        bones += entry.count;
    }
    // Path matching: compiled suffix, either slash, any case.
    const PresetEntry* haze = find_idle_preset("models/heroes_staging/haze/haze.vmdl_c");
    require(haze && std::strcmp(haze->slug, "haze") == 0, "haze preset not found by vmdl_c");
    require(find_idle_preset("MODELS\\heroes_staging\\Haze\\haze.vmdl") == haze,
            "preset lookup is case or slash sensitive");
    const PresetEntry* lash = find_idle_preset("models/heroes_wip/lash/lash.vmdl_c");
    require(lash && std::strcmp(lash->slug, "lash") == 0, "lash preset not found");
    require(!find_idle_preset("models/props_street/citi_crate_01.vmdl_c") &&
                !find_idle_preset("") && !find_idle_preset("models/heroes_staging/haze"),
            "a non-hero model found a preset");
    // A different skeleton (too few matching bones) never takes a preset.
    const Skeleton humanoid_rig = humanoid();
    Skeleton untouched = humanoid_rig;
    require(apply_preset(humanoid_rig, preset_bones(*haze), haze->count, untouched) == 0 &&
                untouched.names == humanoid_rig.names,
            "a foreign skeleton accepted a preset");
    require(apply_preset(humanoid_rig, nullptr, 0, untouched) == 0, "empty preset applied");
    std::printf("  %zu bundled idle presets, %zu bones\n", count, bones);
    real_idle("haze", kHazeModel, kHazeBind, kHazeClip);
    real_idle("lash", kLashModel, kLashBind, kLashClip);
}

// `bone` in `frame`'s space: inv(frame) * bone (uniform scale).
BoneTransform relative(const BoneTransform& frame, const BoneTransform& bone) {
    BoneTransform inv{};
    inv.rotation = quat_conjugate(frame.rotation);
    inv.scale = 1.0f / frame.scale;
    const float minus[3] = {-frame.position[0] * inv.scale, -frame.position[1] * inv.scale,
                            -frame.position[2] * inv.scale};
    quat_rotate(inv.rotation, minus, inv.position);
    return concat(inv, bone);
}

// Rotation angle between two orientations, degrees.
float angle_between(const Quat& a, const Quat& b) {
    // atan2 of the vector part keeps small angles exact (acos near 1 does not).
    const Quat d = quat_multiply(quat_conjugate(quat_normalize(a)), quat_normalize(b));
    const float v = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    return 2.0f * std::atan2(v, std::abs(d.w)) * 180.0f / 3.14159265f;
}

bool same_frame(const BoneTransform& a, const BoneTransform& b, float position, float degrees) {
    return distance(a, b) <= position && angle_between(a.rotation, b.rotation) <= degrees;
}

// Held accessories on Abrams' real VPK skeleton: his revolver hangs off
// root_motion (weaponPivot -> weapon) and sits at the model origin in the bind
// pose; the idle keys it into his right hand. His book hangs off hand_L
// (object_hand_L -> book_0) and its idle key puts it in that hand.
void attachments() {
    // The compiled table: every pair keyed, in range, at most 8 per preset.
    std::size_t count = 0, pairs = 0;
    const PresetEntry* table = idle_presets(count);
    for (std::size_t i = 0; i < count; ++i) {
        const PresetEntry& entry = table[i];
        require(entry.attach_count <= 8, "too many held accessories on one preset");
        const PresetAttach* list = preset_attachments(entry);
        require((list != nullptr) == (entry.attach_count > 0), "attachment range mismatch");
        for (std::size_t a = 0; a < entry.attach_count; ++a)
            require(is_bone_key(list[a].bone) && is_bone_key(list[a].carrier) &&
                        list[a].bone != list[a].carrier,
                    "held accessory pair is not keyed");
        pairs += entry.attach_count;
    }
    require(pairs >= 24, "the held accessory table lost heroes");

    const Skeleton bind = from_reference(kAbramsBind);
    require(valid_skeleton(bind), "Abrams reference skeleton is invalid");
    const PresetEntry* entry = find_idle_preset(kAbramsModel);
    require(entry && entry->attach_count == 1, "Abrams has no held revolver");
    const PresetAttach* pair = preset_attachments(*entry);
    require(pair[0].bone == bone_key("weapon") && pair[0].carrier == bone_key("hand_R"),
            "Abrams' revolver is not carried by hand_R");
    Skeleton idle;
    require(apply_preset(bind, preset_bones(*entry), entry->count, idle) == entry->count,
            "Abrams idle preset does not fit his skeleton");
    const std::vector<Attachment> attach =
        resolve_attachments(idle, preset_attachments(*entry), entry->attach_count);
    require(attach.size() == 1 && valid_attachments(idle, attach), "revolver did not resolve");

    const int weapon = index_of(idle, "weapon"), muzzle = index_of(idle, "muzzle_fx");
    const int hand_r = index_of(idle, "hand_R"), hand_l = index_of(idle, "hand_L");
    const int book = index_of(idle, "book_0");
    require(weapon >= 0 && muzzle >= 0 && hand_r >= 0 && hand_l >= 0 && book >= 0,
            "Abrams bones missing");
    require(attach[0].bone == weapon && attach[0].carrier == hand_r, "revolver resolved wrong");
    const auto at = [](const std::vector<BoneTransform>& m, int bone) {
        return m[std::size_t(bone)];
    };

    // Raw bind pose: Valve's own rest, revolver and book on the floor at the
    // model origin. Nothing attaches there.
    std::vector<BoneTransform> rest;
    require(solve_model(bind, {}, rest), "bind solve failed");
    require(std::abs(at(rest, weapon).position[2]) < 1.0f && std::abs(at(rest, book).position[2]) < 1.0f,
            "Abrams' bind pose no longer leaves the revolver and book at the origin");

    // Idle, no edits: carrying reproduces the idle pose exactly, revolver in
    // the right hand, book in the left.
    std::vector<BoneTransform> plain, carried;
    require(solve_model(idle, {}, plain) && solve_model(idle, {}, attach, carried),
            "idle solve failed");
    float worst_p = 0, worst_a = 0;
    for (std::size_t i = 0; i < idle.size(); ++i) {
        worst_p = std::max(worst_p, distance(plain[i], carried[i]));
        worst_a = std::max(worst_a, angle_between(plain[i].rotation, carried[i].rotation));
    }
    std::printf("  carry vs idle: %.2e u, %.2e deg\n", double(worst_p), double(worst_a));
    require(worst_p < 2e-3f && worst_a < 0.05f, "carrying changed the unedited idle pose");
    require(distance(at(carried, weapon), at(carried, hand_r)) < 9.0f,
            "the idle revolver is not in the right hand");
    require(distance(at(carried, book), at(carried, hand_l)) < 9.0f,
            "the idle book is not in the left hand");
    const BoneTransform grip = relative(at(carried, hand_r), at(carried, weapon));
    const BoneTransform hold = relative(at(carried, hand_l), at(carried, book));

    // Andrew's pose: R arm raised 52 degrees, L elbow bent 33 degrees. The
    // revolver rises with the right hand and the book with the left.
    const RigMap map = build_rig_map(idle, classify(idle));
    require(map.riggable(), "Abrams idle skeleton is not riggable");
    Pose pose;
    pose.preset = Preset::Idle;
    pose.set_control(Control::ArmRaiseR, 52);
    pose.set_control(Control::ElbowL, 33);
    const auto deltas = pose_deltas(idle, map, pose);
    std::vector<BoneTransform> posed, loose;
    require(solve_model(idle, deltas, attach, posed) && solve_model(idle, deltas, loose),
            "posed solve failed");
    require(distance(at(posed, hand_r), at(carried, hand_r)) > 10.0f &&
                at(posed, hand_r).position[2] > at(carried, hand_r).position[2] + 5.0f,
            "R arm raise did not lift the right hand");
    require(distance(at(posed, hand_l), at(carried, hand_l)) > 5.0f,
            "L elbow bend did not move the left hand");
    require(same_frame(relative(at(posed, hand_r), at(posed, weapon)), grip, 2e-3f, 0.05f),
            "the revolver did not follow the raised right hand");
    require(at(posed, weapon).position[2] > at(carried, weapon).position[2] + 5.0f,
            "the revolver stayed down while the hand rose");
    require(same_frame(relative(at(posed, hand_l), at(posed, book)), hold, 2e-3f, 0.05f),
            "the book did not follow the bent left elbow");
    // The revolver's own children (muzzle) ride along with it.
    require(same_frame(relative(at(posed, weapon), at(posed, muzzle)),
                       relative(at(carried, weapon), at(carried, muzzle)), 2e-3f, 0.05f),
            "the revolver's parts did not follow it");
    // Uncarried (the old behaviour) the revolver floats where the idle left it.
    require(distance(at(loose, weapon), at(carried, weapon)) < 1e-3f &&
                distance(at(loose, weapon), at(posed, weapon)) > 5.0f,
            "the uncarried check no longer shows the floating revolver");
    // The right elbow alone also carries it.
    Pose elbow;
    elbow.preset = Preset::Idle;
    elbow.set_control(Control::ElbowR, 70);
    std::vector<BoneTransform> bent;
    require(solve_model(idle, pose_deltas(idle, map, elbow), attach, bent), "elbow solve failed");
    require(distance(at(bent, hand_r), at(carried, hand_r)) > 5.0f &&
                same_frame(relative(at(bent, hand_r), at(bent, weapon)), grip, 2e-3f, 0.05f),
            "the revolver did not follow the right elbow");

    // An explicit override on the revolver itself layers on the carry: it turns
    // about its own pivot (which stays in the hand) by the override's angle.
    Pose aim = pose;
    aim.set_bone(bone_key("weapon"), {30, 0, 0});
    std::vector<BoneTransform> aimed;
    require(solve_model(idle, pose_deltas(idle, map, aim), attach, aimed), "aimed solve failed");
    require(distance(at(aimed, weapon), at(posed, weapon)) < 2e-3f,
            "a revolver override moved its pivot out of the hand");
    require(std::abs(angle_between(at(aimed, weapon).rotation, at(posed, weapon).rotation) - 30.0f) < 0.2f,
            "a revolver override did not turn it by its angle");
    require(distance(at(aimed, muzzle), at(posed, muzzle)) > 3.0f,
            "a revolver override left its muzzle behind");
    for (int bone : {hand_r, hand_l, book})
        require(same_frame(at(aimed, bone), at(posed, bone), 2e-3f, 0.05f),
                "a revolver override moved the body or the book");

    // Bad pairs never reach the solve: a carrier inside the accessory's own
    // subtree, a repeated accessory, unknown keys.
    const PresetAttach loop[] = {{bone_key("weapon"), bone_key("muzzle_fx")}};
    require(resolve_attachments(idle, loop, 1).empty(), "a looping attachment resolved");
    const PresetAttach twice[] = {{bone_key("weapon"), bone_key("hand_R")},
                                  {bone_key("weapon"), bone_key("hand_L")}};
    require(resolve_attachments(idle, twice, 2).size() == 1, "a repeated accessory resolved");
    const PresetAttach unknown[] = {{bone_key("no_such_bone"), bone_key("hand_R")}};
    require(resolve_attachments(idle, unknown, 1).empty(), "an unknown bone resolved");
    std::vector<Attachment> bad = attach;
    bad[0].carrier = muzzle;
    std::vector<BoneTransform> untouched;
    require(!valid_attachments(idle, bad) && !solve_model(idle, {}, bad, untouched) &&
                untouched.empty(),
            "a looping attachment was solved");
    bad = attach;
    bad[0].offset.position[0] = std::nanf("");
    require(!valid_attachments(idle, bad), "a non-finite offset was accepted");

    // World matrices carry it too (the runtime path).
    std::vector<Matrix3x4> world(idle.size());
    BoneTransform root{};
    root.position[0] = 100;
    require(solve_world(idle, deltas, attach, root, world.data(), world.size()),
            "world solve with attachments failed");
    require(near(world[std::size_t(weapon)].m[0][3], at(posed, weapon).position[0] + 100, 1e-2f),
            "world matrices lost the carried revolver");
    std::printf("  %zu held accessories; Abrams' revolver rides hand_R (raise 52 / elbow 33)\n",
                pairs);
}

void preset_wire() {
    RigWireBlock block = block_with(4);
    block.rows[0] = {3, kPresetKey, {1, 0, 0}};
    block.rows[1] = {3, std::uint32_t(Control::HeadYaw), {20, 0, 0}};
    block.rows[2] = {4, kPresetKey, {1, 0, 0}};
    block.rows[3] = {5, kPresetKey, {0, 0, 0}};
    PoseConfig config;
    require(decode(block, config) && config.rejected == 0, "preset rows rejected");
    require(config.find(3) && config.find(3)->preset == Preset::Idle &&
                config.find(3)->edited(),
            "preset and control did not share one entry");
    const Pose* idle_only = config.find(4);
    require(idle_only && idle_only->preset == Preset::Idle && !idle_only->edited() &&
                !idle_only->empty(),
            "an idle-only character lost its entry");
    require(!config.find(5), "a bind preset row kept an entry");
    RigWireBlock bad = block_with(4);
    bad.rows[0] = {3, kPresetKey, {2, 0, 0}};    // unknown preset
    bad.rows[1] = {3, kPresetKey, {0.5f, 0, 0}};  // fractional
    bad.rows[2] = {3, kPresetKey, {1, 1, 0}};    // stray value
    bad.rows[3] = {6, kPresetKey, {1, 0, 0}};
    require(decode(bad, config) && config.rejected == 3 && config.entries.size() == 1,
            "invalid preset rows not rejected individually");
    RigWireBlock dup = block_with(2);
    dup.rows[0] = {3, kPresetKey, {1, 0, 0}};
    dup.rows[1] = {3, kPresetKey, {1, 0, 0}};
    require(decode(dup, config) && config.rejected == 1, "duplicate preset row accepted");
    Pose pose;
    pose.preset = Preset::Idle;
    require(!pose.empty() && !pose.edited(), "preset-only pose classified wrongly");
}

// The animator-only Root (rig-local offset and turn): its two DLYRIG01 rows
// (0x109 position, 0x10A rotation), encode / decode parity, the limits, one
// row each, the all-zero omission, root_transform, and the Posed | Bind mode.
void root_and_mode() {
    static_assert(kRootPositionKey == 0x109 && kRootRotationKey == 0x10A,
                  "Root wire keys moved");
    static_assert(kPosed == Preset::Idle && std::uint32_t(Preset::Bind) == 0,
                  "Posed is the idle preset id 1, Bind id 0");
    float out[3]{};
    require(encode_root_row({12.5f, -40.0f, 3.0f}, kRootPositionLimit, out) && out[0] == 12.5f &&
                out[1] == -40.0f && out[2] == 3.0f,
            "Root position row did not encode");
    std::array<float, 3> back{};
    require(decode_root_row(out, kRootPositionLimit, back) && back[0] == 12.5f &&
                back[1] == -40.0f && back[2] == 3.0f,
            "Root position row did not round-trip");
    require(!encode_root_row({0, 0, 0}, kRootPositionLimit, out),
            "An unmoved Root wrote a row");
    require(!encode_root_row({kRootPositionLimit + 1, 0, 0}, kRootPositionLimit, out) &&
                !encode_root_row({0, 181.0f, 0}, kRootAngleLimit, out) &&
                !encode_root_row({std::numeric_limits<float>::quiet_NaN(), 0, 0},
                                 kRootAngleLimit, out),
            "An out-of-range or NaN Root encoded");

    RigWireBlock block = block_with(4);
    block.rows[0] = {7, kPresetKey, {1, 0, 0}};
    block.rows[1] = {7, kRootPositionKey, {10, 20, -5}};
    block.rows[2] = {7, kRootRotationKey, {0, 90, 0}};
    block.rows[3] = {8, kRootRotationKey, {0, -45, 15}};
    PoseConfig config;
    require(decode(block, config) && config.rejected == 0, "Root rows rejected");
    const Pose* seven = config.find(7);
    require(seven && seven->preset == kPosed && !seven->bind_preview() &&
                seven->root_active() && seven->edited() && near(seven->root_pos[0], 10) &&
                near(seven->root_pos[1], 20) && near(seven->root_pos[2], -5) &&
                near(seven->root_rot[1], 90),
            "Root rows did not decode onto the Posed character");
    const Pose* eight = config.find(8);
    require(eight && eight->bind_preview() && eight->root_active() && !eight->empty() &&
                near(eight->root_rot[1], -45) && near(eight->root_rot[2], 15) &&
                eight->root_pos == std::array<float, 3>{},
            "A Root-only Bind character lost its entry");

    RigWireBlock bad = block_with(5);
    bad.rows[0] = {3, kRootPositionKey, {kRootPositionLimit * 2, 0, 0}};
    bad.rows[1] = {3, kRootRotationKey, {0, 0, -181}};
    bad.rows[2] = {3, kRootRotationKey, {0, std::numeric_limits<float>::infinity(), 0}};
    bad.rows[3] = {3, kRootPositionKey, {0, 0, 0}};
    bad.rows[4] = {4, kRootPositionKey, {1, 0, 0}};
    require(decode(bad, config) && config.rejected == 4 && config.entries.size() == 1 &&
                config.find(4) && near(config.find(4)->root_pos[0], 1),
            "invalid Root rows not rejected individually");
    RigWireBlock dup = block_with(2);
    dup.rows[0] = {3, kRootPositionKey, {1, 0, 0}};
    dup.rows[1] = {3, kRootPositionKey, {2, 0, 0}};
    require(decode(dup, config) && config.rejected == 1 && near(config.find(3)->root_pos[0], 1),
            "a repeated Root row was accepted");

    // root_transform: offset, then a turn about the character origin.
    Pose pose;
    BoneTransform identity = root_transform(pose);
    require(identity.position[0] == 0 && identity.position[1] == 0 &&
                identity.position[2] == 0 && near(identity.rotation.w, 1) &&
                near(identity.scale, 1),
            "an unmoved Root is not the identity");
    pose.root_pos = {5, 3, 1};
    pose.root_rot = {0, 90, 0};
    const BoneTransform root = root_transform(pose);
    BoneTransform child{};
    child.rotation = {0, 0, 0, 1};
    child.scale = 1;
    child.position[0] = 10;
    const BoneTransform placed = concat(root, child);
    require(near(placed.position[0], 5) && near(placed.position[1], 13) &&
                near(placed.position[2], 1),
            "Root yaw 90 did not turn +X onto +Y about the origin before the offset");
    pose.root_rot = {};
    require(pose.root_active(), "a position-only Root reads as unmoved");
    pose.root_pos = {};
    require(!pose.root_active() && !pose.edited() && pose.empty(),
            "a cleared Root still reads as an edit");
    // Bind is non-destructive: the pose and its Root stay on the entry.
    Pose kept;
    kept.preset = Preset::Bind;
    kept.controls[std::size_t(Control::HeadYaw)] = 20;
    kept.root_rot = {0, 30, 0};
    require(kept.bind_preview() && kept.edited() && !kept.empty() &&
                kept.controls[std::size_t(Control::HeadYaw)] == 20,
            "Bind dropped the kept pose");
    kept.preset = kPosed;
    require(!kept.bind_preview() && kept.edited() && near(kept.root_rot[1], 30),
            "Posed did not bring the kept pose back");

    // A playing clip bypasses Pin feet; arm IK stays, and the pelvis lock
    // goes only when no arm is pinned.
    Pose pinned;
    Pose unpinned;
    require(!without_leg_pins(pinned, unpinned), "an unpinned pose reported leg pins");
    pinned.ik.limbs[std::size_t(Limb::LegL)].enabled = true;
    pinned.ik.limbs[std::size_t(Limb::LegR)].enabled = true;
    pinned.ik.pelvis_z = -6.0f;
    pinned.root_pos = {4, 0, 0};
    require(without_leg_pins(pinned, unpinned) &&
                !unpinned.ik.limbs[std::size_t(Limb::LegL)].enabled &&
                !unpinned.ik.limbs[std::size_t(Limb::LegR)].enabled &&
                unpinned.ik.pelvis_z == 0.0f && near(unpinned.root_pos[0], 4),
            "a playing clip kept Pin feet or the pelvis lock");
    require(pinned.ik.limbs[std::size_t(Limb::LegL)].enabled && pinned.ik.pelvis_z == -6.0f,
            "the leg-pin bypass changed the stored pose");
    pinned.ik.limbs[std::size_t(Limb::ArmR)].enabled = true;
    require(without_leg_pins(pinned, unpinned) &&
                unpinned.ik.limbs[std::size_t(Limb::ArmR)].enabled &&
                unpinned.ik.pelvis_z == -6.0f &&
                !unpinned.ik.limbs[std::size_t(Limb::LegR)].enabled,
            "the leg-pin bypass dropped arm IK or its pelvis lock");

    // Bind with no pose at all: an unedited character switched to Bind sends
    // no DLYRIG01 row, and still previews the rest rig (no clip, cloth,
    // hover preview or onion-skin ghost), exactly like an edited Bind pose.
    require(shows_bind(nullptr), "a character with no pose did not preview Bind");
    require(shows_bind(&kept) == false && shows_bind(&pinned) && [] {
        Pose bind;
        bind.preset = Preset::Bind;
        return shows_bind(&bind);
    }(), "shows_bind disagreed with the pose's mode");

    // posed_root: the object's transform with the Root on top in Posed; the
    // bare object in Bind, with no pose, or with no Root.
    BoneTransform object{};
    object.position[0] = 100;
    object.position[1] = -50;
    object.position[2] = 8;
    object.rotation = quat_normalize(angles_quat({0, 90, 0}));  // facing +Y
    object.scale = 1;
    Pose rooted;
    rooted.preset = kPosed;
    rooted.root_pos = {10, 0, 2};
    rooted.root_rot = {0, 45, 0};
    const BoneTransform posed = posed_root(object, &rooted);
    // +10 along the object's forward (+Y in the world), +2 up; yaw 90 + 45.
    require(near(posed.position[0], 100) && near(posed.position[1], -40) &&
                near(posed.position[2], 10),
            "posed_root did not offset the rig along the object's frame");
    float forward[3]{};
    const float unit_x[3]{1, 0, 0};
    quat_rotate(posed.rotation, unit_x, forward);
    require(near(forward[0], -std::sqrt(0.5f)) && near(forward[1], std::sqrt(0.5f)),
            "posed_root did not turn the rig by the Root's yaw");
    const Pose* const bares[]{nullptr, &pinned};
    for (const Pose* bare : bares) {
        const BoneTransform same = posed_root(object, bare);
        require(near(same.position[0], 100) && near(same.position[1], -50) &&
                    near(same.position[2], 8),
                "posed_root moved a Bind or pose-less rig");
    }
    Pose bind_rooted = rooted;
    bind_rooted.preset = Preset::Bind;
    const BoneTransform rest = posed_root(object, &bind_rooted);
    require(near(rest.position[1], -50) && near(rest.position[2], 8),
            "Bind applied the Root it keeps for Posed");
    // A consumer that re-seats a bone on the object's shown transform must
    // rebase against the object frame: (bone - object) keeps the Root's
    // offset, (bone - world root) would cancel it.
    BoneTransform tip{};
    tip.rotation = {0, 0, 0, 1};
    tip.scale = 1;
    tip.position[2] = 60;  // a head 60 u above the rig origin
    const BoneTransform head = concat(posed, tip);
    require(near(head.position[1] - object.position[1], 10) &&
                near(head.position[1] - posed.position[1], 0),
            "the head did not carry the Root offset relative to the object frame");
}

// The clip row: NaN-proof packing of any 32-bit id (including the ids whose
// raw bits would be a NaN or an infinity), the ranges, and one row per uid.
void clip_wire() {
    const std::uint32_t ids[]{1u, 0x7F800000u, 0x7FC00001u, 0xFFFFFFFFu, 0xFF800000u,
                              0x8BADF00Du, 0x00010000u};
    for (std::uint32_t id : ids) {
        ClipRef clip;
        clip.id = id;
        clip.time = 1.375f;
        clip.speed = 0.25f;
        clip.loop = false;
        clip.in_place = true;
        clip.paused = true;
        float v[3]{};
        require(encode_clip_row(clip, v), "clip row did not encode");
        for (float value : v)
            require(std::isfinite(value) && value >= 0 && value < float(1u << 24),
                    "clip row value is not a small finite number");
        ClipRef back;
        require(decode_clip_row(v, back) && back.same(clip), "clip row did not round-trip");
    }
    ClipRef clip;
    require(!encode_clip_row(clip, nullptr), "no clip encoded");
    clip.id = 77;
    float v[3]{};
    clip.speed = 2.5f;
    require(!encode_clip_row(clip, v), "out-of-range speed encoded");
    clip.speed = 1.0f;
    clip.time = std::numeric_limits<float>::quiet_NaN();
    require(!encode_clip_row(clip, v), "NaN time encoded");
    clip.time = 2.0f;
    require(encode_clip_row(clip, v), "valid clip refused");
    const float bad[][3]{{v[0] + 0.5f, v[1], v[2]},
                         {v[0], v[1], -1.0f},
                         {float(8u << 16), v[1], v[2]},              // unknown flag
                         {v[0], float((24u << 16) | 77u), v[2]},     // speed 0.24
                         {v[0], float((201u << 16) | 77u), v[2]},    // speed 2.01
                         {0.0f, float(100u << 16), v[2]},            // id 0
                         {v[0], v[1], std::numeric_limits<float>::infinity()},
                         {v[0], v[1], 3601.0f}};
    for (const auto& row : bad) {
        ClipRef out;
        require(!decode_clip_row(row, out), "invalid clip row accepted");
    }
    RigWireBlock block = block_with(4);
    block.rows[0] = {3, kPresetKey, {1, 0, 0}};
    block.rows[1] = {3, kClipKey, {v[0], v[1], v[2]}};
    block.rows[2] = {3, kClipKey, {v[0], v[1], v[2]}};  // a second clip row
    block.rows[3] = {8, kClipKey, {v[0], v[1], v[2]}};
    PoseConfig config;
    require(decode(block, config) && config.rejected == 1 && config.entries.size() == 2,
            "clip rows not decoded as expected");
    const Pose* three = config.find(3);
    require(three && three->clip.id == 77 && three->clip.time == 2.0f &&
                three->preset == Preset::Idle && !three->edited() && !three->empty(),
            "clip and preset did not share one entry");
    const Pose* eight = config.find(8);
    require(eight && eight->clip.active() && eight->preset == Preset::Bind && !eight->empty(),
            "a clip-only character lost its entry");
}

// Freeze to pose: overrides solved back through pose_deltas reproduce a target
// pose, ranked inside the cap, never on skipped bones.
void freeze() {
    for (float yaw : {-170.0f, -35.0f, 0.0f, 20.0f, 179.0f})
        for (float pitch : {-80.0f, 0.0f, 45.0f})
            for (float roll : {-120.0f, 10.0f}) {
                const BoneAngles a{pitch, yaw, roll};
                const Quat q = angles_quat(a);
                const Quat back = angles_quat(quat_angles(q));
                require(std::fabs(std::fabs(q.x * back.x + q.y * back.y + q.z * back.z +
                                            q.w * back.w) -
                                  1.0f) < 1e-5f,
                        "quat_angles is not the inverse of angles_quat");
            }
    const Skeleton skeleton = humanoid();
    const auto classes = classify(skeleton);
    const RigMap map = build_rig_map(skeleton, classes);
    Pose target_pose;
    target_pose.set_control(Control::ArmRaiseL, 70.0f);
    target_pose.set_control(Control::KneeR, 60.0f);
    target_pose.set_bone(bone_key("spine_1"), {15.0f, -25.0f, 5.0f});
    std::vector<BoneTransform> target_model;
    require(solve_model(skeleton, pose_deltas(skeleton, map, target_pose), target_model),
            "target pose did not solve");
    std::vector<Quat> target_local;
    local_rotations(skeleton.parents, target_model, target_local);
    const auto bones = freeze_overrides(skeleton, classes, target_local, {});
    require(!bones.empty() && bones.size() <= kFreezeCap, "freeze produced no bones");
    for (std::size_t i = 1; i < bones.size(); ++i)
        require(bones[i - 1].key < bones[i].key, "freeze rows are not sorted by key");
    Pose frozen;
    for (const auto& bone : bones)
        require(frozen.set_bone(bone.key, bone.angles), "frozen bone refused");
    std::vector<BoneTransform> again;
    require(solve_model(skeleton, pose_deltas(skeleton, map, frozen), again),
            "frozen pose did not solve");
    for (std::size_t i = 0; i < skeleton.size(); ++i) {
        float d = 0;
        for (int axis = 0; axis < 3; ++axis)
            d = std::max(d, std::fabs(again[i].position[axis] - target_model[i].position[axis]));
        require(d < 0.05f, "the frozen pose does not reproduce the target");
    }
    // The cap keeps the role bones; a skipped bone never takes a row.
    const auto capped = freeze_overrides(skeleton, classes, target_local, {}, 2);
    require(capped.size() == 2, "freeze ignored its cap");
    for (const auto& bone : capped) {
        int index = -1;
        for (std::size_t i = 0; i < skeleton.size(); ++i)
            if (bone_key(skeleton.names[i]) == bone.key)
                index = int(i);
        require(index >= 0 && classes[std::size_t(index)].role != Role::None,
                "the capped freeze dropped a role bone for a lesser one");
    }
    std::vector<char> skip(skeleton.size(), 1);
    require(freeze_overrides(skeleton, classes, target_local, skip).empty(),
            "a skipped bone took a freeze row");
    require(freeze_overrides(skeleton, classes, {}, {}).empty(), "size mismatch accepted");
}

Bounds box_of(const std::vector<Matrix3x4>& world) {
    Bounds box{};
    for (int a = 0; a < 3; ++a) {
        box.mins[a] = std::numeric_limits<float>::max();
        box.maxs[a] = -std::numeric_limits<float>::max();
    }
    for (const auto& m : world)
        for (int a = 0; a < 3; ++a) {
            box.mins[a] = std::min(box.mins[a], m.m[a][3]);
            box.maxs[a] = std::max(box.maxs[a], m.m[a][3]);
        }
    return box;
}

void bounds() {
    const Skeleton skeleton = humanoid();
    const RigMap map = build_rig_map(skeleton, classify(skeleton));
    BoneTransform root{};
    root.position[0] = 500;
    root.position[1] = -200;
    root.position[2] = 64;
    auto solve = [&](const Pose& pose, float scale) {
        BoneTransform r = root;
        r.scale = scale;
        std::vector<Matrix3x4> world(skeleton.size());
        require(solve_world(skeleton, pose_deltas(skeleton, map, pose), r, world.data(),
                            world.size()),
                "bounds fixture did not solve");
        return world;
    };
    // Rest pose: every origin inside, padded exactly.
    const auto rest = solve(Pose{}, 1.0f);
    Bounds out{};
    require(posed_bounds(rest.data(), rest.size(), kPoseBoundsPadding, 1.0f, nullptr, out),
            "rest bounds failed");
    const Bounds joints = box_of(rest);
    for (int a = 0; a < 3; ++a)
        require(near(out.mins[a], joints.mins[a] - kPoseBoundsPadding) &&
                    near(out.maxs[a], joints.maxs[a] + kPoseBoundsPadding),
                "rest bounds are not the padded joint box");
    // Raised left arm: the box grows up (+Z) and out to the left (+Y).
    Pose raise;
    raise.set_control(Control::ArmRaiseL, 160);
    const auto raised = solve(raise, 1.0f);
    Bounds up{};
    require(posed_bounds(raised.data(), raised.size(), kPoseBoundsPadding, 1.0f, nullptr, up),
            "raised bounds failed");
    const int hand = index_of(skeleton, "hand_L");
    require(up.maxs[2] > out.maxs[2] + 0.5f &&
                up.maxs[2] >= raised[std::size_t(hand)].m[2][3] + kPoseBoundsPadding - 1e-3f,
            "raised arm does not extend +Z");
    Pose out_wide;
    out_wide.set_control(Control::ArmRaiseL, 90);
    const auto wide = solve(out_wide, 1.0f);
    Bounds side{};
    require(posed_bounds(wide.data(), wide.size(), kPoseBoundsPadding, 1.0f, nullptr, side) &&
                side.maxs[1] > out.maxs[1] + 10.0f,
            "raised arm does not extend +Y");
    // Forward swing extends +X.
    Pose swing;
    swing.set_control(Control::ArmSwingR, 90);
    const auto swung = solve(swing, 1.0f);
    Bounds forward{};
    require(posed_bounds(swung.data(), swung.size(), kPoseBoundsPadding, 1.0f, nullptr, forward) &&
                forward.maxs[0] > out.maxs[0] + 5.0f,
            "forward swing does not extend +X");
    // Union with the engine's bind mesh box never shrinks it.
    Bounds mesh{};
    for (int a = 0; a < 3; ++a) {
        mesh.mins[a] = joints.mins[a] - 40.0f;
        mesh.maxs[a] = joints.maxs[a] + 2.0f;
    }
    Bounds merged{};
    require(posed_bounds(raised.data(), raised.size(), kPoseBoundsPadding, 1.0f, &mesh, merged),
            "merged bounds failed");
    require(contains(merged, mesh) && merged.maxs[2] >= up.maxs[2] && contains(merged, up),
            "posed bounds do not contain the mesh and the posed limbs");
    require(contains(merged, merged) && !contains(mesh, merged), "contains() is wrong");
    // A rest pose inside a generous mesh box is fully contained (no update).
    Bounds big = mesh;
    for (int a = 0; a < 3; ++a) {
        big.mins[a] -= 100.0f;
        big.maxs[a] += 100.0f;
    }
    Bounds rest_in_big{};
    require(posed_bounds(rest.data(), rest.size(), kPoseBoundsPadding, 1.0f, &big, rest_in_big) &&
                contains(big, rest_in_big),
            "a contained pose would push redundant bounds");
    // Scaled hero: the joint box doubles about the root and so does the pad.
    const auto scaled = solve(Pose{}, 2.0f);
    Bounds twice{};
    require(posed_bounds(scaled.data(), scaled.size(), kPoseBoundsPadding, 2.0f, nullptr, twice),
            "scaled bounds failed");
    const Bounds scaled_joints = box_of(scaled);
    require(near(twice.maxs[2], scaled_joints.maxs[2] + 2.0f * kPoseBoundsPadding) &&
                near(twice.mins[0], scaled_joints.mins[0] - 2.0f * kPoseBoundsPadding),
            "the pad does not follow the item scale");
    // Non-finite guard: a NaN bone is skipped, all-NaN or an invalid base
    // never produces a box, and an absurd pose is refused.
    auto broken = rest;
    broken[3].m[0][3] = std::numeric_limits<float>::quiet_NaN();
    broken[5].m[2][3] = std::numeric_limits<float>::infinity();
    Bounds guarded{};
    require(posed_bounds(broken.data(), broken.size(), kPoseBoundsPadding, 1.0f, nullptr, guarded) &&
                guarded.valid() && guarded.maxs[2] <= out.maxs[2] + 1e-3f,
            "a non-finite bone leaked into the bounds");
    auto all_nan = rest;
    for (auto& m : all_nan)
        m.m[0][3] = std::numeric_limits<float>::quiet_NaN();
    Bounds untouched{};
    untouched.mins[0] = 7.0f;
    untouched.maxs[0] = 7.0f;
    require(!posed_bounds(all_nan.data(), all_nan.size(), kPoseBoundsPadding, 1.0f, nullptr,
                          untouched) &&
                untouched.mins[0] == 7.0f,
            "all-NaN bones produced bounds");
    Bounds bad_base{};
    bad_base.mins[0] = std::numeric_limits<float>::quiet_NaN();
    Bounds ignored{};
    require(posed_bounds(rest.data(), rest.size(), kPoseBoundsPadding, 1.0f, &bad_base, ignored) &&
                ignored.valid() && near(ignored.mins[0], out.mins[0]),
            "an invalid mesh box poisoned the bounds");
    auto far = rest;
    far[2].m[0][3] = 1.0e6f;
    require(!posed_bounds(far.data(), far.size(), kPoseBoundsPadding, 1.0f, nullptr, ignored),
            "an implausible pose produced bounds");
    require(!posed_bounds(nullptr, 3, kPoseBoundsPadding, 1.0f, nullptr, ignored) &&
                !posed_bounds(rest.data(), 0, kPoseBoundsPadding, 1.0f, nullptr, ignored),
            "empty input produced bounds");
    Bounds nan_scale{};
    require(posed_bounds(rest.data(), rest.size(), kPoseBoundsPadding,
                         std::numeric_limits<float>::quiet_NaN(), nullptr, nan_scale) &&
                near(nan_scale.maxs[2], out.maxs[2]),
            "a NaN scale was not treated as 1");
}

void picking() {
    // Closest visible dot within the radius wins; beyond it nothing.
    const ScreenDot dots[] = {
        {4, 100, 100, true}, {7, 108, 100, true}, {9, 104, 96, false}, {11, 300, 300, true}};
    require(pick_dot(dots, 4, 106, 100, 9) == 7, "closest bone dot not picked");
    require(pick_dot(dots, 4, 101, 101, 9) == 4, "closest bone dot not picked");
    require(pick_dot(dots, 4, 104, 96, 3) == -1, "a culled (behind camera) dot was picked");
    require(pick_dot(dots, 4, 200, 200, 9) == -1, "a far click picked a dot");
    require(pick_dot(dots, 4, std::numeric_limits<float>::quiet_NaN(), 100, 9) == -1,
            "a NaN pointer picked a dot");
    require(pick_dot(nullptr, 0, 0, 0, 9) == -1 && pick_dot(dots, 4, 100, 100, 0) == -1,
            "degenerate pick returned a dot");
    // Strict priority: chrome, a live drag, then the gizmo, then bones, then objects.
    require(resolve_click(true, false, true, 4, 1) == ViewportClick::Chrome,
            "a click on the rail fell through to the viewport");
    require(resolve_click(false, true, true, 4, 1) == ViewportClick::Drag,
            "a live gizmo drag was interrupted");
    require(resolve_click(false, false, true, 4, 1) == ViewportClick::Gizmo,
            "a bone dot beat a gizmo handle");
    require(resolve_click(false, false, false, 4, 1) == ViewportClick::Bone,
            "an object marker beat a bone dot");
    require(resolve_click(false, false, false, -1, 1) == ViewportClick::Object,
            "object picking broke without bone dots");
    require(resolve_click(false, false, false, -1, -1) == ViewportClick::None,
            "empty space did something");
    // Handles: "All" is the main joints only; a region lists its own bones,
    // helpers only under Other; 200 cloth helpers stay capped.
    const Skeleton skeleton = humanoid();
    const auto classes = classify(skeleton);
    const auto all = handle_bones(classes, Region::Count);
    require(!all.empty() && all.size() <= kMaxBoneHandles, "All handles empty or uncapped");
    for (int bone : all)
        require(classes[std::size_t(bone)].role != Role::None, "All lists a non-control bone");
    require(std::find(all.begin(), all.end(), index_of(skeleton, "head_end")) == all.end(),
            "All lists an end bone");
    const auto arm = handle_bones(classes, Region::LeftArm);
    require(std::find(arm.begin(), arm.end(), index_of(skeleton, "hand_L")) != arm.end() &&
                std::find(arm.begin(), arm.end(), index_of(skeleton, "hand_R")) == arm.end(),
            "Left arm handles are wrong");
    std::vector<BoneClass> cloth(200);
    for (auto& cls : cloth) {
        cls.region = Region::Other;
        cls.helper = true;
    }
    cloth[150].helper = false;
    const auto other = handle_bones(cloth, Region::Other);
    require(other.size() == kMaxBoneHandles &&
                std::find(other.begin(), other.end(), 150) != other.end(),
            "Other handles are not capped with plain bones first");
    require(handle_bones(cloth, Region::Head).empty(), "helpers leaked into another region");
}

// The rotate rings: projection, gimbal axes that match the FK solver, the hit
// test, the screen drag in both modes and the modifier value rules.
void rings() {
    // Projection matches the overlay (centre of screen straight ahead, right is -Y).
    RingCamera camera{};
    camera.pose[0] = -200;
    float x = 0, y = 0;
    const double ahead[3] = {0, 0, 0};
    require(ring_project(camera, ahead, x, y) && near(x, 960) && near(y, 540),
            "ring projection is not centred");
    const double right[3] = {0, -200, 0};
    require(ring_project(camera, right, x, y) && near(x, 1920, .01f),
            "ring projection does not put -Y on the right edge at 90 degrees");
    const double behind[3] = {-400, 0, 0};
    require(!ring_project(camera, behind, x, y), "a point behind the camera projected");
    RingCamera bad = camera;
    bad.horizontal_fov = 0;
    require(!ring_project(bad, ahead, x, y), "a bad camera projected");
    require(near(float(ring_world_radius(camera, ahead, 38)), float(38.0 * 2 * 200 / 1920)),
            "ring world radius does not hold 38 px");
    require(ring_world_radius(camera, behind, 38) == 0.0, "a ring behind the camera has a radius");

    // Gimbal axes agree with the solver: a turn of one angle is a world turn
    // about that ring's axis, here under a posed parent and a turned root.
    Skeleton chain;
    chain.names = {"root", "upper", "lower"};
    chain.parents = {-1, 0, 1};
    chain.bind_local.resize(3);
    chain.bind_local[1].position[2] = 10;
    chain.bind_local[1].rotation = angles_quat({20, -35, 10});
    chain.bind_local[2].position[0] = 12;
    chain.bind_local[2].rotation = angles_quat({-15, 60, 25});
    std::vector<Quat> deltas(3);
    deltas[1] = angles_quat({30, 50, -20});
    const Quat root = angles_quat({0, 70, 0});
    std::vector<Quat> frames;
    require(bone_frames(chain, deltas, {}, root, frames) && frames.size() == 3,
            "bone frames did not solve");
    require(near(frames[0].w, root.w) && near(frames[0].z, root.z),
            "a root bone's frame is not the root rotation");
    std::vector<Quat> rest_frames;
    require(bone_frames(chain, {}, {}, root, rest_frames), "rest frames did not solve");
    for (const Quat& frame : rest_frames)
        require(std::abs(std::abs(frame.w * root.w + frame.x * root.x + frame.y * root.y +
                                  frame.z * root.z) -
                         1.0f) < 1e-4f,
                "an unposed parent changed the override frame");
    const BoneAngles angles{25, -40, 15};
    float axes[3][3]{};
    ring_axes(frames[2], angles, axes);
    const auto world_rotation = [&](const BoneAngles& a) {
        std::vector<Quat> d = deltas;
        d[2] = angles_quat(a);
        std::vector<BoneTransform> model;
        require(solve_model(chain, d, model), "chain did not solve");
        return quat_normalize(quat_multiply(root, model[2].rotation));
    };
    const Quat start = world_rotation(angles);
    for (int ring = 0; ring < 3; ++ring) {
        BoneAngles turned = angles;
        (ring == 0 ? turned.pitch : ring == 1 ? turned.yaw : turned.roll) += 12.0f;
        const Quat change = quat_multiply(world_rotation(turned), quat_conjugate(start));
        const Quat expected = quat_axis_angle(axes[ring], 12.0f * 3.14159265f / 180.0f);
        const float probe[3] = {0.3f, -0.8f, 0.5f};
        float got[3]{}, want[3]{};
        quat_rotate(change, probe, got);
        quat_rotate(expected, probe, want);
        for (int i = 0; i < 3; ++i)
            require(near(got[i], want[i], 2e-3f), "a ring axis does not match its angle's turn");
    }
    // Accessories follow their carrier's frame.
    std::vector<Attachment> carried{{2, 1, chain.bind_local[2]}};
    require(bone_frames(chain, deltas, carried, root, frames), "carried frames did not solve");
    require(!bone_frames(chain, std::vector<Quat>(2), {}, root, frames),
            "mismatched deltas produced frames");

    // Facing rings: from behind the bone (looking +X) Roll is a full circle,
    // Pitch and Yaw are edge-on.
    RingShape shape{};
    require(build_rings(camera, ahead, Quat{}, BoneAngles{}, 38, shape), "rings did not build");
    require(near(shape.facing[2], 1.0f) && shape.facing[0] < .01f && shape.facing[1] < .01f,
            "ring facing is wrong");
    for (int k = 0; k < kRingSegments; ++k) {
        const float dx = shape.points[2][k][0] - 960, dy = shape.points[2][k][1] - 540;
        require(std::abs(std::sqrt(dx * dx + dy * dy) - 38.0f) < .5f,
                "a facing ring is not 38 px round");
    }
    // Hit test: the 45 degree point is only on the Roll ring; the centre is on none.
    const float diag = 38.0f * 0.70710678f;
    int segment = -1;
    require(pick_ring(shape, 960 + diag + 3, 540 - diag, kRingHitPx, &segment) == 2 &&
                segment >= 0,
            "the Roll ring was not picked");
    require(pick_ring(shape, 960 + 20, 540 - 20, 5) == -1, "a click inside the ring picked one");
    require(pick_ring(shape, 1500, 200, kRingHitPx) == -1, "a far click picked a ring");
    require(pick_ring(shape, std::numeric_limits<float>::quiet_NaN(), 0, 7) == -1,
            "a NaN click picked a ring");
    // Angular drag: +X points away from this camera, so a positive roll runs
    // clockwise on screen (y down). A quarter turn clockwise is +90.
    RingDrag drag{};
    require(ring_drag_begin(shape, 2, 960 + diag, 540 - diag, drag) && drag.angular,
            "the facing ring did not start an angular drag");
    require(near(float(ring_drag_update(drag, 960 + diag, 540 + diag)), 90.0f, .05f),
            "a clockwise quarter turn is not +90 on a ring facing away");
    require(near(float(ring_drag_update(drag, 960 - diag, 540 + diag)), 180.0f, .05f) &&
                near(float(ring_drag_update(drag, 960 - diag, 540 - diag)), 270.0f, .05f),
            "the angular drag does not unwrap past 180");
    // The camera on the far side reverses the screen direction.
    RingCamera opposite{};
    opposite.pose[0] = 200;
    opposite.pose[4] = 180;
    RingShape mirrored{};
    require(build_rings(opposite, ahead, Quat{}, BoneAngles{}, 38, mirrored),
            "mirrored rings did not build");
    require(ring_drag_begin(mirrored, 2, 960 + diag, 540 - diag, drag) &&
                near(float(ring_drag_update(drag, 960 + diag, 540 + diag)), -90.0f, .05f),
            "a ring facing the camera does not turn the other way");
    // Edge-on: the Yaw ring drags linearly along its tangent, one radius per radian.
    require(ring_drag_begin(shape, 1, 960 + 37, 540, drag) && !drag.angular,
            "an edge-on ring did not start a linear drag");
    const double along =
        ring_drag_update(drag, 960 + 37 + drag.tangent[0] * 38, 540 + drag.tangent[1] * 38);
    require(near(float(along), 57.29578f, .05f), "the linear drag is not one radian per radius");
    // A positive screen move along the ring always turns positively, from any view.
    const double views[][6] = {{-150, 80, 120, 30, -25, 0},
                               {90, -160, 40, 10, 120, 5},
                               {0, 0, 300, 89, 0, 0},
                               {60, 140, -50, -20, -110, 0}};
    for (const auto& view : views) {
        RingCamera moving{};
        for (int i = 0; i < 6; ++i)
            moving.pose[i] = view[i];
        RingShape rings{};
        require(build_rings(moving, ahead, angles_quat({10, 20, 30}), BoneAngles{5, 15, -10},
                            38, rings),
                "rings did not build from a moving camera");
        for (int ring = 0; ring < 3; ++ring) {
            int grab = -1;
            for (int k = 0; k < kRingSegments && grab < 0; ++k)
                if (rings.visible[ring][k] && rings.visible[ring][(k + 2) % kRingSegments])
                    grab = k;
            if (grab < 0)
                continue;
            const float* at = rings.points[ring][grab];
            const float* to = rings.points[ring][(grab + 2) % kRingSegments];
            require(ring_drag_begin(rings, ring, at[0], at[1], drag), "a ring drag did not start");
            require(ring_drag_update(drag, to[0], to[1]) > 0.0,
                    "following a ring forward did not turn it positively");
        }
    }
    require(!ring_drag_begin(shape, 3, 0, 0, drag), "an invalid ring started a drag");

    // Values: modifiers scale the delta, Alt snaps the angle, wrap keeps +/-180.
    require(near(ring_value(10, 10, 1, false), 20) && near(ring_value(10, 10, kRingFine, false), 12) &&
                near(ring_value(10, 10, kRingFast, false), 35),
            "ring rates are wrong");
    require(near(ring_value(170, 20, 1, false), -170), "ring value does not wrap");
    require(near(ring_value(0, 23, 1, true), 30) && near(ring_value(0, 22, 1, true), 15) &&
                near(ring_value(0, -8, 1, true), -15),
            "ring snap is not 15 degrees");
    require(near(ring_value(0, std::numeric_limits<double>::quiet_NaN(), 1, false), 0),
            "a NaN drag moved the bone");
    // Click priority: the gizmo (when shown) beats a ring, a ring beats a dot.
    require(resolve_click(false, false, true, 1, 4, 1) == ViewportClick::Gizmo &&
                resolve_click(false, false, false, 1, 4, 1) == ViewportClick::Ring &&
                resolve_click(false, false, false, -1, 4, 1) == ViewportClick::Bone &&
                resolve_click(true, false, false, 1, 4, 1) == ViewportClick::Chrome &&
                resolve_click(false, true, false, 1, 4, 1) == ViewportClick::Drag &&
                resolve_click(false, false, false, -1, -1, 2) == ViewportClick::Object,
            "ring click priority is wrong");
}
}  // namespace

int main() {
    try {
        math();
        validity();
        fk();
        classification();
        quick_controls();
        pose_model();
        wire();
        look_targets();
        preset_wire();
        root_and_mode();
        clip_wire();
        freeze();
        presets();
        attachments();
        bounds();
        picking();
        rings();
    } catch (const std::exception& error) {
        std::cerr << "rig_pose_tests failed: " << error.what() << "\n";
        return 1;
    }
    std::cout << "rig_pose_tests passed\n";
    return 0;
}
