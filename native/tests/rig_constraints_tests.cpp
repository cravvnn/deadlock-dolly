// Authored bone constraints: the Source 2 bone token, the KV3 text reader
// (and its resilience to malformed input), binding by token with missing
// bones disabled, the five constraint classes on small synthetic rigs,
// descendant carry, continuous twist across +/-180 degrees, the user-edit
// layering on constrained bones, the fallback twist chain, and the prefixed
// skeletons of Baba and the Midboss. With the game installed it reads every
// bundled character model, binds its list, solves it on the bind and idle
// poses and checks Abrams against reference values computed independently.
#include "dolly_rig_constraints.hpp"
#include "dolly_vnmclip.hpp"

#include "rig_constraints_reference.inc"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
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

bool near(float a, float b, float eps = 1e-4f) { return std::abs(a - b) <= eps; }

constexpr float kDeg = 3.14159265358979323846f / 180.0f;

Quat axis_angle(int axis, float degrees) {
    float v[3]{};
    v[axis] = 1.0f;
    return quat_axis_angle(v, degrees * kDeg);
}

float quat_angle_deg(const Quat& a, const Quat& b) {
    const float d = std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
    return 2.0f * std::acos(std::min(1.0f, d)) / kDeg;
}

bool same_rotation(const Quat& a, const Quat& b, float deg = 0.01f) {
    return quat_angle_deg(a, b) <= deg;
}

BoneTransform at(float x, float y, float z, Quat q = {}) {
    BoneTransform t{};
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    t.rotation = q;
    return t;
}

Skeleton make_skeleton(const std::vector<std::pair<std::string, int>>& bones,
                       const std::vector<BoneTransform>& locals) {
    Skeleton s;
    for (std::size_t i = 0; i < bones.size(); ++i) {
        s.names.push_back(bones[i].first);
        s.parents.push_back(std::int16_t(bones[i].second));
        s.bind_local.push_back(locals[i]);
    }
    return s;
}

// A forearm: shoulder -> upper -> lower -> hand, the forearm twist bones and
// a child under the first twist bone.
Skeleton arm() {
    return make_skeleton({{"root", -1},
                          {"arm_upper_L", 0},
                          {"arm_lower_L", 1},
                          {"hand_L", 2},
                          {"arm_lower_L_TWIST", 2},
                          {"arm_lower_L_TWIST1", 2},
                          {"twist_plate", 4},
                          {"elbow_helper_L", 1},
                          {"target_a", 0},
                          {"target_b", 0}},
                         {at(0, 0, 100), at(10, 0, 0), at(20, 0, 0), at(20, 0, 0), at(7, 0, 0),
                          at(14, 0, 0), at(0, 3, 0), at(20, 0, 0), at(0, 30, 0),
                          at(0, -30, 0)});
}

std::string def_text(const char* cls, const char* slave, float slave_weight,
                     const std::vector<std::pair<std::string, float>>& targets,
                     const char* extra = "") {
    std::string text = "{ _class = \"" + std::string(cls) + "\" m_name = \"\" m_slaves = [ { "
                       "m_nBoneHash = " + std::to_string(bone_hash(slave)) +
                       " m_flWeight = " + std::to_string(slave_weight) + " m_sName = \"\" }, ] "
                       "m_targets = [ ";
    for (const auto& [name, weight] : targets)
        text += "{ m_qOffset = [ 0.0, 0.0, 0.0, 1.0 ] m_vOffset = [ 0.0, 0.0, 0.0 ] "
                "m_nBoneHash = " + std::to_string(bone_hash(name)) +
                " m_sName = \"\" m_flWeight = " + std::to_string(weight) +
                " m_bIsAttachment = false }, ";
    text += "] " + std::string(extra) + " }";
    return text;
}

ConstraintList parse_list(const std::vector<std::string>& defs) {
    std::string text =
        "<!-- kv3 encoding:text:version{e21c7f3c-8a33-41c5-9977-a76d3a32aa0d} -->\n{\n"
        "\tBoneConstraintList = \n\t[\n";
    for (const auto& d : defs)
        text += d + ",\n";
    text += "\t]\n}\n";
    ConstraintList list;
    std::string error;
    require(parse_constraint_text(text, list, &error), "synthetic list parses: " + error);
    return list;
}

std::vector<BoneTransform> model_of(const Skeleton& s) {
    std::vector<BoneTransform> model;
    require(solve_model(s, {}, model), "synthetic skeleton solves");
    return model;
}

// ----- token ------------------------------------------------------------------------

void test_bone_hash() {
    // Values authored in Abrams' BoneConstraintList (build 6891).
    require(bone_hash("head") == 1237665725u, "head token");
    require(bone_hash("neck_0_TWIST") == 2209750389u, "neck_0_TWIST token");
    require(bone_hash("arm_upper_L_TWIST") == 4111946261u, "arm_upper_L_TWIST token");
    require(bone_hash("arm_upper_L") == 1291619918u, "arm_upper_L token");
    require(bone_hash("HEAD") == bone_hash("head"), "token is case-insensitive");
    require(bone_hash("") != bone_hash("a"), "empty token differs");
    for (const char* tail : {"a", "ab", "abc", "abcd", "abcde"})
        require(bone_hash(tail) != 0u, "tail lengths hash");
}

// ----- text --------------------------------------------------------------------------

void test_text_parser() {
    const std::string text = R"(<!-- kv3 encoding:text:version{e21c7f3c-8a33-41c5-9977-a76d3a32aa0d} format:vmdlkeys4:version{9f5c1002-f19f-470c-bd42-c3c26c063d33} -->
{
	// a comment
	CitadelHeroModelGameData_t =
	{
		m_UIAnimGraph = resource:""
		m_eUniqueAims = "Crouch | CrouchRun"
		m_flTurnThreshold = 90.0 /* inline */
		m_vec = [ -10.0, 1e-3, +2 ]
		m_notes = """multi
line"""
		m_blob = #[ 00 01 02 ]
		m_enum = SOME_BARE_WORD
		m_null = null
	}
	BoneConstraintList =
	[
		)" + def_text("CTiltTwistConstraint", "arm_lower_L_TWIST", 0.5f, {{"hand_L", 1.0f}},
                       "m_nTargetAxis = 0 m_nSlaveAxis = 0") +
                             R"(,
		{ _class = "CBoneConstraintPoseSpaceBone" m_slaves = [ ] m_targets = [ ] },
		{ _class = "COrientConstraint" m_slaves = [ ] m_targets = [ ] },
		{ _class = "COrientConstraint" m_slaves = [ { m_nBoneHash = -5 m_flWeight = 1.0 } ] m_targets = [ { m_nBoneHash = 1 m_flWeight = 1.0 } ] },
		)" + def_text("COrientConstraint", "elbow_helper_L", 1.0f, {{"arm_lower_L", 0.5f}}) +
                             R"(,
	]
}
)";
    ConstraintList list;
    std::string error;
    require(parse_constraint_text(text, list, &error), "full text parses: " + error);
    require(list.has_list, "list found");
    require(list.defs.size() == 2, "two good entries");
    require(list.unknown == 1, "pose space bone counted as unknown");
    require(list.malformed == 2, "two malformed entries skipped");
    require(list.defs[0].kind == ConstraintKind::TiltTwist &&
                list.defs[0].slave.hash == bone_hash("arm_lower_L_TWIST") &&
                near(list.defs[0].slave.weight, 0.5f),
            "tilt twist fields");
    require(list.defs[1].kind == ConstraintKind::Orient && near(list.defs[1].targets[0].weight, 0.5f),
            "orient fields");

    ConstraintList none;
    require(parse_constraint_text("{ other = 1 }", none) && !none.has_list && none.defs.empty(),
            "no list is fine");
    require(parse_constraint_text("", none) && none.defs.empty(), "empty text is fine");
    for (const char* bad : {"{", "{ a = }", "{ a = [ 1, 2 }", "{ a = \"x }", "{ a = 1.2.3 }",
                            "/* open", "<!-- open", "{ a = 1 } junk", "{ = 1 }",
                            "{ a = 1e999 }"}) {
        ConstraintList keep;
        keep.unknown = 77;
        require(!parse_constraint_text(bad, keep), std::string("rejects: ") + bad);
        require(keep.unknown == 77, "a rejected text leaves the output untouched");
    }
    // Depth bomb.
    std::string deep = "{ a = ";
    for (int i = 0; i < 200; ++i)
        deep += "[";
    require(!parse_constraint_text(deep, none), "depth limit");

    // Deterministic fuzz: truncations and byte flips never crash and never
    // yield a constraint that does not validate.
    std::uint32_t seed = 0x1234567u;
    const auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    std::size_t accepted = 0;
    for (int round = 0; round < 3000; ++round) {
        std::string mutated = text;
        const int edits = 1 + int(next() % 6);
        for (int e = 0; e < edits; ++e) {
            const std::size_t at = next() % mutated.size();
            switch (next() % 4) {
            case 0:
                mutated.resize(at);
                break;
            case 1:
                mutated[at] = char(next() & 0xFF);
                break;
            case 2:
                mutated.insert(at, 1, "{}[]=,\"#:/*"[next() % 11]);
                break;
            default:
                mutated.erase(at, std::min<std::size_t>(mutated.size() - at, next() % 8));
                break;
            }
            if (mutated.empty())
                break;
        }
        ConstraintList out;
        if (parse_constraint_text(mutated, out)) {
            ++accepted;
            for (const auto& def : out.defs) {
                require(!def.targets.empty() && def.targets.size() <= 2, "fuzz: target count");
                require(std::isfinite(def.slave.weight), "fuzz: finite weight");
            }
            // Binding and evaluating a fuzzed list stays safe.
            const Skeleton s = arm();
            const ConstraintRig rig = bind_constraints(out, s);
            auto model = model_of(s);
            apply_constraints(rig, model);
        }
    }
    require(accepted > 0, "some fuzzed texts still parse");
}

// ----- binding ---------------------------------------------------------------------------

void test_binding() {
    const Skeleton s = arm();
    ConstraintList list = parse_list({
        def_text("CTiltTwistConstraint", "arm_lower_L_TWIST", 0.5f, {{"hand_L", 1.0f}},
                 "m_nTargetAxis = 0 m_nSlaveAxis = 0"),
        def_text("CTiltTwistConstraint", "missing_bone", 0.5f, {{"hand_L", 1.0f}},
                 "m_nTargetAxis = 0 m_nSlaveAxis = 0"),
        def_text("COrientConstraint", "elbow_helper_L", 1.0f, {{"missing_target", 1.0f}}),
        def_text("CAimConstraint", "root", 1.0f, {{"hand_L", 1.0f}}, "m_nUpType = 3"),
        def_text("CAimConstraint", "elbow_helper_L", 1.0f, {{"hand_L", 1.0f}}, "m_nUpType = 2"),
    });
    const ConstraintRig rig = bind_constraints(list, s);
    require(rig.items.size() == 1, "only the complete rule binds");
    require(rig.disabled == 4, "missing slave, missing target, root aim and up-less aim disabled");
    require(rig.constrained[4] == 1 && rig.constrained[7] == 0, "constrained flags");
    require(rig.items[0].count == 1 && rig.descendants[rig.items[0].first] == 6,
            "twist bone carries its child");
    require(rig.fits(s), "rig fits its skeleton");
    Skeleton other = s;
    other.names.pop_back();
    other.parents.pop_back();
    other.bind_local.pop_back();
    require(!rig.fits(other), "rig does not fit another skeleton");
    auto model = model_of(other);
    require(!apply_constraints(rig, model), "size mismatch refused");
}

// ----- muzzle sockets ---------------------------------------------------------------------

ModelAttachment socket(const char* name, const char* bone, float x) {
    ModelAttachment a;
    a.name = name;
    a.hash = bone_hash(name);
    a.influence = bone;
    a.position[0] = x;
    a.rotation = {0.0f, 0.0f, 0.70710678f, 0.70710678f};
    return a;
}

void test_muzzles() {
    const Skeleton s = arm();
    // Authored sockets: muzzle_flash wins over muzzle_fx; dual wielders add L / R.
    MuzzleSocket picked[kMuzzleCount];
    pick_muzzles({socket("WeaponIK_L", "hand_L", 1), socket("muzzle_fx", "hand_L", 2),
                  socket("Muzzle_Flash", "hand_L", 19.7f), socket("muzzle_flash_l", "hand_L", 4)},
                 picked);
    require(picked[0].valid && picked[0].name == "Muzzle_Flash" && picked[0].position[0] == 19.7f,
            "muzzle_flash (any case) is the main socket");
    require(picked[1].valid && picked[1].name == "muzzle_flash_l", "the left muzzle");
    require(!picked[2].valid, "no right muzzle authored");
    BoundMuzzle bound[kMuzzleCount];
    bind_muzzles(picked, s, bound);
    require(bound[0].bone == 3 && bound[0].authored && bound[0].position[0] == 19.7f &&
                std::abs(bound[0].rotation.z - 0.70710678f) < 1e-6f,
            "the main socket rides its influence bone with its frame");
    require(bound[2].bone == bound[0].bone && !bound[2].authored,
            "Right falls back to Main without marking an authored Right socket");
    // An empty influence is skipped (archer_v2's muzzle_flash); any muzzle* is a last resort.
    pick_muzzles({socket("muzzle_flash", "", 1), socket("muzzle_static_fx", "hand_L", 3)}, picked);
    require(picked[0].valid && picked[0].name == "muzzle_static_fx", "any muzzle socket");
    // No socket and no weapon bone: every slot stays to the runtime (the hands).
    pick_muzzles({}, picked);
    bind_muzzles(picked, s, bound);
    require(bound[0].bone < 0 && bound[1].bone < 0 && bound[2].bone < 0, "no muzzle anywhere");
    // A weapon bone found by name is an unauthored fallback.
    Skeleton gun = s;
    gun.names.push_back("weapon_hand_R");
    gun.parents.push_back(3);
    gun.bind_local.push_back(BoneTransform{});
    bind_muzzles(picked, gun, bound);
    require(bound[0].bone == int(gun.size()) - 1 && !bound[0].authored &&
                bound[2].bone == bound[0].bone,
            "weapon_hand_R stands in for a missing muzzle");
    // bind_constraints binds the sockets even with no constraint.
    ConstraintList list;
    pick_muzzles({socket("muzzle_fx", "hand_L", 2)}, list.muzzles);
    const ConstraintRig rig = bind_constraints(list, s);
    require(rig.items.empty() && rig.muzzles[0].bone == 3 && rig.muzzles[0].authored,
            "sockets bind without constraints");
}

// ----- kernels ---------------------------------------------------------------------------

void test_twist_angle() {
    for (float deg : {-170.0f, -90.0f, -30.0f, 0.0f, 25.0f, 90.0f, 179.0f})
        for (int axis = 0; axis < 3; ++axis)
            require(near(twist_angle(axis_angle(axis, deg), axis), deg * kDeg, 1e-4f),
                    "pure twist angle about each axis");
    // A swing does not count as twist.
    require(near(twist_angle(axis_angle(1, 40.0f), 0), 0.0f, 1e-4f), "swing about Y is no X twist");
    // Twist after a swing is recovered.
    const Quat swing_twist = quat_multiply(axis_angle(2, 30.0f), axis_angle(0, 50.0f));
    require(std::abs(twist_angle(swing_twist, 0) - 50.0f * kDeg) < 3.0f * kDeg,
            "twist survives a moderate swing");
}

void test_continue_twist() {
    require(near(continue_twist(1.0f, nullptr), 1.0f), "first angle is raw");
    float prev = 170.0f * kDeg;
    float next = continue_twist(-170.0f * kDeg, &prev);
    require(near(next, 190.0f * kDeg, 1e-4f), "crosses +180 continuously");
    prev = -175.0f * kDeg;
    next = continue_twist(178.0f * kDeg, &prev);
    require(near(next, -182.0f * kDeg, 1e-4f), "crosses -180 continuously");
    prev = 4.0f * 3.14159265f;
    next = continue_twist(0.1f, &prev);
    require(std::abs(next) <= 1.5f * 2.0f * 3.14159265f + 1e-3f, "running angle stays bounded");
}

void test_tilt_twist() {
    Skeleton s = arm();
    const ConstraintList list = parse_list({
        def_text("CTiltTwistConstraint", "arm_lower_L_TWIST", 0.5f, {{"hand_L", 1.0f}},
                 "m_nTargetAxis = 0 m_nSlaveAxis = 0"),
        def_text("CTiltTwistConstraint", "arm_lower_L_TWIST1", 1.0f, {{"hand_L", 1.0f}},
                 "m_nTargetAxis = 0 m_nSlaveAxis = 0"),
    });
    const ConstraintRig rig = bind_constraints(list, s);
    require(rig.items.size() == 2, "both twists bind");
    // Bind pose: nothing moves.
    auto model = model_of(s);
    const auto before = model;
    require(apply_constraints(rig, model), "bind solve");
    for (std::size_t i = 0; i < model.size(); ++i)
        require(same_rotation(model[i].rotation, before[i].rotation) &&
                    near(model[i].position[1], before[i].position[1]),
                "bind pose is a fixed point");
    // Twist the hand 60 degrees about its own X (and swing it 30 about Z).
    s.bind_local[3].rotation = quat_multiply(axis_angle(2, 30.0f), axis_angle(0, 60.0f));
    model = model_of(s);
    require(apply_constraints(rig, model), "twisted solve");
    const Quat lower = model[2].rotation;
    const float t0 = twist_angle(quat_multiply(quat_conjugate(lower), model[4].rotation), 0);
    const float t1 = twist_angle(quat_multiply(quat_conjugate(lower), model[5].rotation), 0);
    require(std::abs(t0 / kDeg - 30.0f) < 2.0f, "TWIST takes half the wrist twist");
    require(std::abs(t1 / kDeg - 60.0f) < 3.0f, "TWIST1 takes the whole wrist twist");
    // The plate under the first twist bone rides it: its offset (0, 3, 0)
    // turns 30 degrees about X.
    const float py = model[6].position[1] - model[4].position[1];
    const float pz = model[6].position[2] - model[4].position[2];
    require(std::abs(std::atan2(pz, py) / kDeg - t0 / kDeg) < 0.05f && near(std::hypot(py, pz), 3.0f, 1e-3f),
            "descendant carried about the slave");

    // Across +/-180: the half-weight twist continues with history and snaps
    // without it.
    TwistHistory history;
    float last = 0.0f;
    for (float deg : {150.0f, 170.0f, 179.0f, -179.0f, -170.0f, -150.0f}) {
        s.bind_local[3].rotation = axis_angle(0, deg);
        model = model_of(s);
        require(apply_constraints(rig, model, &history), "history solve");
        const float twist =
            twist_angle(quat_multiply(quat_conjugate(model[2].rotation), model[4].rotation), 0) / kDeg;
        const float unwrapped = deg < 0.0f ? deg + 360.0f : deg;
        const float expected = unwrapped * 0.5f;  // continuous: 75 .. 105
        require(std::abs(twist - expected) < 0.05f, "half twist continues across 180");
        if (last != 0.0f)
            require(std::abs(twist - last) < 11.0f, "no snap between frames");
        last = twist;
    }
    s.bind_local[3].rotation = axis_angle(0, -170.0f);
    model = model_of(s);
    require(apply_constraints(rig, model), "fresh solve");
    const float fresh =
        twist_angle(quat_multiply(quat_conjugate(model[2].rotation), model[4].rotation), 0) / kDeg;
    require(std::abs(fresh + 85.0f) < 0.05f, "a still pose is the engine's fresh angle");
    history.reset();
    model = model_of(s);
    require(apply_constraints(rig, model, &history), "reset history solve");
    const float reset =
        twist_angle(quat_multiply(quat_conjugate(model[2].rotation), model[4].rotation), 0) / kDeg;
    require(std::abs(reset + 85.0f) < 0.05f, "a reset history starts fresh");
}

void test_orient() {
    Skeleton s = arm();
    s.bind_local[2].rotation = axis_angle(2, 80.0f);  // bend the elbow
    const auto model0 = model_of(s);
    // Single target, weight 0.5: half-way between the bone and the forearm.
    ConstraintRig rig =
        bind_constraints(parse_list({def_text("COrientConstraint", "elbow_helper_L", 1.0f,
                                              {{"arm_lower_L", 0.5f}})}),
                         s);
    auto model = model0;
    require(apply_constraints(rig, model), "orient solve");
    require(std::abs(quat_angle_deg(model[7].rotation, model0[7].rotation) - 40.0f) < 0.2f,
            "orient at 0.5 turns half way");
    // Applying the same entry twice (authored repeats) keeps turning.
    rig = bind_constraints(parse_list({def_text("COrientConstraint", "elbow_helper_L", 1.0f,
                                                {{"arm_lower_L", 0.5f}}),
                                       def_text("COrientConstraint", "elbow_helper_L", 1.0f,
                                                {{"arm_lower_L", 0.5f}})}),
                           s);
    model = model0;
    require(apply_constraints(rig, model), "repeat solve");
    require(std::abs(quat_angle_deg(model[7].rotation, model0[7].rotation) - 60.0f) < 0.3f,
            "a repeated entry evaluates again on the updated pose");
    // Two targets with equal weight: the mean of both rotations.
    s.bind_local[8].rotation = axis_angle(2, 60.0f);
    s.bind_local[9].rotation = axis_angle(2, -20.0f);
    rig = bind_constraints(parse_list({def_text("COrientConstraint", "elbow_helper_L", 1.0f,
                                                {{"target_a", 0.5f}, {"target_b", 0.5f}})}),
                           s);
    model = model_of(s);
    require(apply_constraints(rig, model), "two target orient");
    require(same_rotation(model[7].rotation, axis_angle(2, 20.0f), 0.05f),
            "two targets average to 20 degrees");
    float total = 0.0f;
    const Quat mean = two_target_average(axis_angle(0, 90.0f), axis_angle(0, 90.0f), 1.0f, 3.0f, total);
    require(near(total, 4.0f) && same_rotation(mean, axis_angle(0, 90.0f), 0.01f),
            "equal rotations average to themselves");
    // Fast slerp stays close to slerp.
    const Quat half = constraint_slerp(Quat{}, axis_angle(1, 100.0f), 0.5f);
    require(same_rotation(half, axis_angle(1, 50.0f), 0.05f), "fast slerp mid point");
}

void test_aim() {
    Skeleton s = arm();
    for (int up = 0; up <= 3; ++up) {
        const std::string extra =
            "m_nUpType = " + std::to_string(up) +
            " m_vUpVector = [ 0.0, 0.0, 1.0 ] m_qAimOffset = [ 0.0, 0.0, 0.0, 1.0 ]";
        const ConstraintRig rig = bind_constraints(
            parse_list({def_text("CAimConstraint", "elbow_helper_L", 1.0f,
                                 {{"target_a", 1.0f}, {"target_b", 0.0f}}, extra.c_str())}),
            s);
        require(rig.items.size() == 1, "aim binds for up type " + std::to_string(up));
        auto model = model_of(s);
        require(apply_constraints(rig, model), "aim solve");
        // The slave's +Y now points at target_a.
        const float y[3] = {0, 1, 0};
        float dir[3]{};
        quat_rotate(model[7].rotation, y, dir);
        float to[3] = {model[8].position[0] - model[7].position[0],
                       model[8].position[1] - model[7].position[1],
                       model[8].position[2] - model[7].position[2]};
        const float len = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        for (float& v : to)
            v /= len;
        require(near(dir[0], to[0], 1e-3f) && near(dir[1], to[1], 1e-3f) && near(dir[2], to[2], 1e-3f),
                "aim points +Y at the target (up type " + std::to_string(up) + ")");
    }
    Quat look{};
    const float zero[3] = {0, 0, 0}, up[3] = {0, 0, 1}, fwd[3] = {0, 0, 2};
    require(!aim_look_rotation(zero, up, look), "zero forward is degenerate");
    require(!aim_look_rotation(fwd, up, look), "parallel up is degenerate");
}

void test_point_and_parent() {
    Skeleton s = arm();
    ConstraintRig rig = bind_constraints(
        parse_list({def_text("CPointConstraint", "arm_lower_L_TWIST", 1.0f,
                             {{"target_a", 0.5f}, {"target_b", 0.5f}})}),
        s);
    auto model = model_of(s);
    const auto model0 = model;
    require(apply_constraints(rig, model), "point solve");
    require(near(model[4].position[1], 0.0f, 1e-3f) && near(model[4].position[2], 100.0f, 1e-3f) &&
                near(model[4].position[0], 0.0f, 1e-3f),
            "two point targets average");
    require(near(model[6].position[0] - model[4].position[0],
                 model0[6].position[0] - model0[4].position[0], 1e-3f),
            "point carries descendants");
    rig = bind_constraints(parse_list({def_text("CPointConstraint", "arm_lower_L_TWIST", 0.25f,
                                                {{"target_a", 1.0f}})}),
                           s);
    model = model0;
    require(apply_constraints(rig, model), "weighted point");
    require(near(model[4].position[1], 7.5f, 1e-3f), "weighted point moves a quarter");

    s.bind_local[8].rotation = axis_angle(2, 90.0f);
    rig = bind_constraints(parse_list({def_text("CParentConstraint", "arm_lower_L_TWIST", 1.0f,
                                                {{"target_a", 1.0f}})}),
                           s);
    model = model_of(s);
    require(apply_constraints(rig, model), "parent solve");
    require(near(model[4].position[1], 30.0f, 1e-3f) && same_rotation(model[4].rotation, model[8].rotation),
            "parent snaps to its target");
    // The child at (0, 3, 0) under the slave now sits 3 units along the
    // target's turned Y (-X).
    require(near(model[6].position[0] - model[4].position[0], -3.0f, 1e-3f),
            "parent carries the subtree as a rigid body");
    rig = bind_constraints(parse_list({def_text("CParentConstraint", "arm_lower_L_TWIST", 1.0f,
                                                {{"target_a", 0.5f}, {"target_b", 0.5f}})}),
                           s);
    model = model_of(s);
    require(apply_constraints(rig, model), "two parent solve");
    require(near(model[4].position[1], 0.0f, 1e-3f) && same_rotation(model[4].rotation, axis_angle(2, 45.0f), 0.05f),
            "two parents blend position and rotation");
}

void test_layering_and_fallback() {
    Skeleton s = arm();
    const ConstraintRig rig = bind_constraints(
        parse_list({def_text("CTiltTwistConstraint", "arm_lower_L_TWIST", 0.5f, {{"hand_L", 1.0f}},
                             "m_nTargetAxis = 0 m_nSlaveAxis = 0")}),
        s);
    s.bind_local[3].rotation = axis_angle(0, 40.0f);
    std::vector<Quat> deltas(s.size());
    // A user turn of 30 degrees about X on the constrained twist bone lands on
    // top of the 20 degrees it takes from the hand.
    deltas[4] = axis_angle(0, 30.0f);
    ConstrainedSolve solve;
    require(solve_constrained(s, deltas, {}, &rig, nullptr, solve, true), "layered solve");
    const float twist =
        twist_angle(quat_multiply(quat_conjugate(solve.model[2].rotation), solve.model[4].rotation), 0) / kDeg;
    require(std::abs(twist - 50.0f) < 0.05f, "user edit adds to the constraint");
    require(solve.frames.size() == s.size(), "frames for every bone");
    // Without the rig the same deltas are plain FK.
    ConstrainedSolve plain;
    require(solve_constrained(s, deltas, {}, nullptr, nullptr, plain), "plain solve");
    std::vector<BoneTransform> fk;
    require(solve_model(s, deltas, fk), "fk");
    for (std::size_t i = 0; i < fk.size(); ++i)
        require(same_rotation(fk[i].rotation, plain.model[i].rotation, 1e-3f), "no rig is FK");
    Matrix3x4 matrices[16]{};
    BoneTransform root{};
    root.position[0] = 5.0f;
    require(solve_world_constrained(s, deltas, {}, &rig, nullptr, root, matrices, 16), "world");
    require(near(matrices[0].m[0][3], 5.0f), "root offset applied");
    require(!solve_world_constrained(s, deltas, {}, &rig, nullptr, root, matrices, 2), "short out");

    // Fallback chain on a Sinclair-like skeleton (no authored twist rules).
    const Skeleton f = make_skeleton(
        {{"pelvis", -1}, {"spine_3", 0}, {"neck_0", 1}, {"head", 2}, {"neck_0_TWIST", 2},
         {"clavicle_L", 1}, {"arm_upper_L", 5}, {"arm_lower_L", 6}, {"hand_L", 7},
         {"arm_upper_L_TWIST1", 6}, {"arm_upper_L_TWIST", 6}, {"arm_lower_L_TWIST", 7},
         {"arm_lower_L_TWIST1", 7}, {"leg_upper_R", 0}, {"leg_upper_R_TWIST", 13},
         {"neck_0_FWD_TWIST", 2}, {"wrong_TWIST", 0}},
        {at(0, 0, 40), at(20, 0, 0), at(7, 0, 0), at(8, 0, 0), at(4, 0, 0), at(3, 2, 0),
         at(9, 0, 0), at(15, 0, 0), at(14, 0, 0), at(10, 0, 0), at(5, 0, 0), at(5, 0, 0),
         at(10, 0, 0), at(-4, 0, -5), at(-9, 0, 0, axis_angle(0, 3.0f)), at(4, 0, 0),
         at(1, 0, 0)});
    ConstraintList list;
    require(add_fallback_twists(f, list) == 6, "six fallback twists");
    std::map<std::string, float> weights;
    for (const auto& def : list.defs)
        weights[def.slave.name] = def.slave.weight;
    require(near(weights["arm_upper_L_TWIST"], -1.0f) && near(weights["arm_upper_L_TWIST1"], -0.5f),
            "upper arm weights by name, not order");
    require(near(weights["arm_lower_L_TWIST"], 0.5f) && near(weights["arm_lower_L_TWIST1"], 1.0f),
            "forearm weights");
    require(near(weights["leg_upper_R_TWIST"], -0.5f), "a lone thigh twist takes half");
    require(near(weights["neck_0_TWIST"], 0.5f), "neck twist");
    require(!weights.count("neck_0_FWD_TWIST") && !weights.count("wrong_TWIST"),
            "unknown twist bones left alone");
    const ConstraintRig fallback = bind_constraints(list, f);
    require(fallback.items.size() == 6 && fallback.synthesized == 6 && !fallback.disabled,
            "fallback binds");
    auto model = model_of(f);
    const auto bind_model = model;
    require(apply_constraints(fallback, model), "fallback solve");
    for (std::size_t i = 0; i < model.size(); ++i)
        require(same_rotation(model[i].rotation, bind_model[i].rotation, 0.01f),
                "fallback is a fixed point at bind (incl. a non-identity twist rest)");
    ConstraintList authored = parse_list({def_text("CTiltTwistConstraint", "arm_lower_L_TWIST", 0.5f,
                                                   {{"hand_L", 1.0f}},
                                                   "m_nTargetAxis = 0 m_nSlaveAxis = 0")});
    require(add_fallback_twists(f, authored) == 0, "an authored rig is never second-guessed");
}

// ----- classification of prefixed skeletons ----------------------------------------------

Skeleton names_only(const std::vector<std::pair<std::string, int>>& bones) {
    std::vector<BoneTransform> locals(bones.size(), at(1, 0, 0));
    return make_skeleton(bones, locals);
}

void test_prefixed_classification() {
    const Skeleton baba = names_only({
        {"root_motion", -1}, {"pelvis", 0}, {"leg_upper_L", 1}, {"leg_lower_L", 2},
        {"ankle_L", 3}, {"leg_upper_R", 1}, {"leg_lower_R", 5}, {"ankle_R", 6},
        {"bench_yaw", 1}, {"bench_pitch", 8}, {"baba_pelvis", 9}, {"baba_leg_upper_L", 10},
        {"baba_leg_lower_L", 11}, {"baba_spine_0", 10}, {"baba_spine_1", 13},
        {"baba_spine_2", 14}, {"baba_spine_3", 15}, {"baba_clavicle_L", 16},
        {"baba_arm_upper_L", 17}, {"baba_arm_lower_L", 18}, {"baba_hand_L", 19},
        {"baba_clavicle_R", 16}, {"baba_arm_upper_R", 21}, {"baba_arm_lower_R", 22},
        {"baba_hand_R", 23}, {"baba_neck_0", 16}, {"baba_head", 25}, {"accessories_hlp", 9},
        {"pidge_pelvis", 27}, {"pidge_leg_upper_L", 28}, {"pidgeWing_0_L", 28},
        {"hand_L", 20}, {"hand_R", 24}, {"weapon", 0}});
    const auto classes = classify(baba);
    const RigMap map = build_rig_map(baba, classes);
    require(map.riggable(), "baba is riggable");
    require(map.head == 26 && map.neck.size() == 1 && map.neck[0] == 25,
            "baba head and neck");
    require(map.spine.size() == 4 && map.spine[0] == 13 && map.spine[3] == 16, "baba spine");
    require(map.clavicle[0] == 17 && map.arm_upper[0] == 18 && map.arm_lower[0] == 19 &&
                map.hand[0] == 20,
            "baba left arm chain");
    require(map.arm_upper[1] == 22 && map.arm_lower[1] == 23 && map.hand[1] == 24,
            "baba right arm chain");
    require(map.pelvis == 1 && map.leg_upper[0] == 2 && map.leg_lower[0] == 3,
            "the walking legs drive the strides");
    require(classes[11].region == Region::LeftLeg, "baba's own leg is a left leg");
    require(classes[29].region == Region::Extras && classes[30].region == Region::Extras &&
                classes[29].role == Role::None,
            "the pigeon is an accessory (Extras, no role)");
    require(control_mask(map) == (1u << kControlCount) - 1u, "every quick control works on baba");

    const Skeleton midboss = names_only({
        {"root_motion", -1}, {"pelvis", 0}, {"spine_0", 1}, {"spine_1", 2}, {"spine_2", 3},
        {"spine_3", 4}, {"neck_0", 5}, {"head", 6}, {"up_clavicle_L", 7},
        {"up_arm_upper_L", 8}, {"up_arm_lower_L", 9}, {"up_clavicle_R", 7},
        {"up_arm_upper_R", 11}, {"up_arm_lower_R", 12}, {"mid_clavicle_R", 5},
        {"mid_arm_upper_R", 14}, {"mid_arm_lower_R", 15}, {"up_hand_L", 10}, {"up_hand_R", 13},
        {"mid_hand_R", 16}, {"lo_clavicle_L", 3}, {"lo_arm_upper_L", 20}, {"lo_arm_lower_L", 21},
        {"lo_hand_L", 22}, {"tentacle_a_0_L", 1}});
    const auto mid_classes = classify(midboss);
    const RigMap mid = build_rig_map(midboss, mid_classes);
    require(mid.riggable(), "midboss is riggable");
    require(mid.arm_upper[0] == 9 && mid.arm_lower[0] == 10 && mid.hand[0] == 17 &&
                mid.clavicle[0] == 8,
            "midboss up arms are the primary left arm");
    require(mid.arm_upper[1] == 12 && mid.arm_lower[1] == 13 && mid.hand[1] == 18,
            "midboss up arms are the primary right arm");
    require(mid_classes[15].region == Region::RightArm && mid_classes[21].region == Region::LeftArm,
            "mid and lo arms sit in their arm regions");
    require(mid_classes[24].region == Region::Extras, "tentacles are an Extras appendage");
}

// ----- installed game ----------------------------------------------------------------------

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

// Abrams (twist, orient, aim) and Wraith (attachment targets, point, orient)
// against the independent reference: idle pose plus hard twists, fresh solve.
void test_reference(const dolly::vnmclip::ClipLibrary& library) {
    float worst_rotation = 0.0f, worst_position = 0.0f;
    std::size_t compared = 0;
    for (const char* hero : {"abrams", "wraith"}) {
        std::size_t preset_count = 0;
        const PresetEntry* presets = idle_presets(preset_count);
        const PresetEntry* entry = nullptr;
        for (std::size_t p = 0; p < preset_count; ++p)
            if (std::string(presets[p].slug) == hero)
                entry = &presets[p];
        require(entry != nullptr, std::string("preset ") + hero);
        std::vector<std::uint8_t> bytes;
        require(library.read(std::string(entry->model) + "_c", bytes), "read reference hero");
        ModelResource model;
        require(load_model_resource(bytes.data(), bytes.size(), model), "load reference hero");
        const ConstraintRig rig = bind_constraints(model.constraints, model.skeleton);
        require(rig.disabled == 0, std::string(hero) + ": every reference constraint binds");
        Skeleton idle;
        require(apply_preset(model.skeleton, preset_bones(*entry), entry->count, idle) != 0,
                "reference idle");
        for (int variant = 0; variant < 3; ++variant) {
            Skeleton posed = idle;
            for (const ReferenceTurn& turn : kReferenceTurns) {
                if (std::string(turn.hero) != hero || turn.variant != variant)
                    continue;
                for (std::size_t i = 0; i < posed.size(); ++i)
                    if (posed.names[i] == turn.bone)
                        posed.bind_local[i].rotation = quat_normalize(
                            quat_multiply(posed.bind_local[i].rotation, axis_angle(turn.axis, turn.degrees)));
            }
            std::vector<BoneTransform> solved;
            require(solve_model(posed, {}, solved), "reference fk");
            require(apply_constraints(rig, solved), "reference constraints");
            for (const ReferenceBone& ref : kReferenceBones) {
                if (std::string(ref.hero) != hero || ref.variant != variant)
                    continue;
                int bone = -1;
                for (std::size_t i = 0; i < posed.size(); ++i)
                    if (posed.names[i] == ref.bone)
                        bone = int(i);
                require(bone >= 0, std::string("reference bone ") + ref.bone);
                const Quat& q = solved[std::size_t(bone)].rotation;
                const float sign = q.x * ref.rotation[0] + q.y * ref.rotation[1] +
                                           q.z * ref.rotation[2] + q.w * ref.rotation[3] <
                                       0.0f
                                       ? -1.0f
                                       : 1.0f;
                const float got[4] = {q.x * sign, q.y * sign, q.z * sign, q.w * sign};
                for (int k = 0; k < 4; ++k)
                    worst_rotation = std::max(worst_rotation, std::abs(got[k] - ref.rotation[k]));
                for (int k = 0; k < 3; ++k)
                    worst_position = std::max(
                        worst_position, std::abs(solved[std::size_t(bone)].position[k] - ref.position[k]));
                ++compared;
            }
        }
    }
    std::printf("reference: %zu bones, worst quaternion %.2e, worst position %.2e u\n",
                compared, double(worst_rotation), double(worst_position));
    require(compared == sizeof(kReferenceBones) / sizeof(kReferenceBones[0]), "every reference bone compared");
    // The reference was evaluated on the previous idle base; the bundled
    // presets, re-extracted from the game's own clips, differ from it by less
    // than 5e-4 in quaternion norm and 2e-2 u in model space (clip quantization
    // and rounding), so the comparison allows that drift.
    require(worst_rotation < 5e-4f, "constraint rotations match the reference within 5e-4");
    require(worst_position < 2e-2f, "constraint positions match the reference within 2e-2 u");
}

void test_installed() {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed constraint checks.\n");
        return;
    }
    std::string error;
    const auto library = dolly::vnmclip::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    std::size_t preset_count = 0;
    const PresetEntry* presets = idle_presets(preset_count);
    std::size_t kinds[std::size_t(ConstraintKind::Count)]{};
    std::size_t unknown = 0, constrained_models = 0, disabled = 0, fallback_models = 0;
    std::size_t disabled_stripped = 0, muzzle_models = 0, dual_models = 0;
    std::vector<std::string> disabled_by;
    for (std::size_t p = 0; p < preset_count; ++p) {
        const PresetEntry& entry = presets[p];
        std::vector<std::uint8_t> bytes;
        require(library->read(std::string(entry.model) + "_c", bytes), std::string("read ") + entry.model);
        ModelResource model;
        error.clear();
        const bool loaded = load_model_resource(bytes.data(), bytes.size(), model, &error);
        require(loaded, std::string(entry.slug) + ": " + error);
        require(model.constraints.malformed == 0, std::string(entry.slug) + ": malformed entries");
        for (const auto& def : model.constraints.defs)
            ++kinds[std::size_t(def.kind)];
        unknown += model.constraints.unknown;
        if (!model.constraints.defs.empty())
            ++constrained_models;
        ConstraintList list = model.constraints;
        const std::size_t added = add_fallback_twists(model.skeleton, list);
        if (added)
            ++fallback_models;
        const ConstraintRig rig = bind_constraints(list, model.skeleton);
        disabled += rig.disabled;
        if (rig.muzzles[0].bone >= 0 && rig.muzzles[0].authored)
            ++muzzle_models;
        if (rig.muzzles[1].bone >= 0 && rig.muzzles[1].authored)
            ++dual_models;
        // Every disabled rule is one whose slave the compiled model stripped
        // (twist, pec, scapula, jowl and nape helpers the source rig had): no
        // name, hash or case mismatch drops a rule whose bones exist.
        {
            std::vector<char> bound(list.defs.size(), 0);
            for (const auto& c : rig.items)
                bound[c.source] = 1;
            std::vector<std::uint32_t> present;
            for (const auto& name : model.skeleton.names)
                present.push_back(bone_hash(name));
            std::sort(present.begin(), present.end());
            const auto has = [&present](std::uint32_t hash) {
                return std::binary_search(present.begin(), present.end(), hash);
            };
            std::size_t stripped = 0;
            for (std::size_t d = 0; d < list.defs.size(); ++d) {
                if (bound[d])
                    continue;
                const ConstraintDef& def = list.defs[d];
                char hex[16];
                std::snprintf(hex, sizeof(hex), "0x%08x", def.slave.hash);
                require(!has(def.slave.hash),
                        std::string(entry.slug) + ": a constraint on present bone " +
                            def.slave.name + " (" + hex + ") was disabled");
                ++stripped;
            }
            disabled_stripped += stripped;
            if (stripped)
                disabled_by.push_back(std::string(entry.slug) + " " + std::to_string(stripped));
        }
        // Bind pose: every tilt/twist is a fixed point.
        std::vector<BoneTransform> bind_model, solved;
        require(solve_model(model.skeleton, {}, bind_model), "bind solve");
        solved = bind_model;
        require(apply_constraints(rig, solved), std::string(entry.slug) + ": bind constraints");
        float twist_drift = 0.0f;
        std::string drift_bone;
        for (const auto& c : rig.items) {
            if (c.kind != ConstraintKind::TiltTwist)
                continue;
            const float drift = quat_angle_deg(solved[std::size_t(c.slave)].rotation,
                                               bind_model[std::size_t(c.slave)].rotation);
            if (drift > twist_drift) {
                twist_drift = drift;
                drift_bone = model.skeleton.names[std::size_t(c.slave)] + " <- " +
                             model.skeleton.names[std::size_t(c.targets[0].bone)];
            }
        }
        // Synthesized twists are exact at rest. Authored ones follow their
        // own offsets, which a few heroes (Violet's upper arms, about 15
        // degrees) authored against an older rest pose; the engine runs the
        // same data, so they are only bounded here.
        require(twist_drift < (added ? 0.5f : 30.0f),
                std::string(entry.slug) + ": twist rest drift " + std::to_string(twist_drift) +
                    " on " + drift_bone);
        // Idle pose: finite and every bone within the body's reach.
        Skeleton idle;
        const bool has_idle =
            apply_preset(model.skeleton, preset_bones(entry), entry.count, idle) != 0;
        if (has_idle) {
            std::vector<BoneTransform> idle_model;
            require(solve_model(idle, {}, idle_model), "idle solve");
            TwistHistory history;
            require(apply_constraints(rig, idle_model, &history), std::string(entry.slug) + ": idle constraints");
            for (const auto& t : idle_model)
                for (float v : t.position)
                    require(std::isfinite(v) && std::abs(v) < kPoseBoundsMaxExtent,
                            std::string(entry.slug) + ": finite idle");
        }
        // Rig map: every character spawns as a posable rig.
        const auto classes = classify(model.skeleton);
        const RigMap map = build_rig_map(model.skeleton, classes);
        require(map.riggable(), std::string(entry.slug) + ": riggable");
        std::printf("  %-24s bones %4zu  constraints %3zu (+%zu fallback) disabled %2u unknown %u  "
                    "controls 0x%04x  twist drift %.3f\n",
                    entry.slug, model.skeleton.size(), model.constraints.defs.size(), added,
                    rig.disabled, rig.unknown, control_mask(map), twist_drift);
    }
    require(preset_count == 56, "56 bundled characters");
    test_reference(*library);
    require(kinds[0] == 572 && kinds[1] == 91 && kinds[2] == 81 && kinds[3] == 31 && kinds[4] == 8,
            "authored constraint counts of build 6891");
    require(unknown == 3, "Bebop's three pose-space bones are the only unknown class");
    require(constrained_models == 38, "38 characters carry a constraint list");
    require(fallback_models == 3, "sinclair, solomon and yamato get fallback twists");
    std::string breakdown;
    for (const auto& by : disabled_by)
        breakdown += (breakdown.empty() ? "" : ", ") + by;
    std::printf("installed: %zu characters, %zu disabled constraints (all %zu on bones the compiled "
                "models strip: %s)\n",
                preset_count, disabled, disabled_stripped, breakdown.c_str());
    require(disabled == disabled_stripped && disabled == 94,
            "94 disabled constraints, each on a stripped slave bone");
    std::printf("installed: %zu characters author a muzzle socket, %zu a left muzzle\n",
                muzzle_models, dual_models);
    require(muzzle_models >= preset_count * 3 / 4, "most heroes author a muzzle socket");
}

}  // namespace

int main() {
    try {
        test_bone_hash();
        test_text_parser();
        test_binding();
        test_muzzles();
        test_twist_angle();
        test_continue_twist();
        test_tilt_twist();
        test_orient();
        test_aim();
        test_point_and_parent();
        test_layering_and_fallback();
        test_prefixed_classification();
        test_installed();
    } catch (const std::exception& e) {
        std::cerr << "rig_constraints_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("rig_constraints_tests passed (%d checks)\n", gChecks);
    return 0;
}
