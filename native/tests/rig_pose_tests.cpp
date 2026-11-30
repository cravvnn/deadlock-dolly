// Riggable characters: FK math, parent order and cycle guards, the Deadlock
// hero bone classifier on real bone lists, quick-pose directions, pose
// clamping and the DLYRIG01 wire decode. Pure functions, no engine.
#include "dolly_rig_pose.hpp"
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
            if (name == "head_end" || name == "jaw_0" || name == "eye_0_L" || name == "brow_mid" ||
                name == "lip_lower_mid" || name == "hair_a_0_R" || name == "jawline_L")
                require(k.region == Region::Head, "a head/face bone is not in Head");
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
    p = posed_with(Control::SpineBend, 45);
    require(p[head_end].position[0] > bind[head_end].position[0] + 10, "spine bend is not forward");
    p = posed_with(Control::SpineTwist, 45);
    require(p[hand_l].position[0] < bind[hand_l].position[0] - 3,
            "spine twist left does not swing the left hand back");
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
    bad.header.abi = 2;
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
    } catch (const std::exception& error) {
        std::cerr << "rig_pose_tests failed: " << error.what() << "\n";
        return 1;
    }
    std::cout << "rig_pose_tests passed\n";
    return 0;
}
