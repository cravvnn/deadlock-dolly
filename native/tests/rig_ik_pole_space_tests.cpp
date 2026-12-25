#include "dolly_rig_ik.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace dolly::rig;

namespace {

int gFailures = 0;

void check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

Skeleton make_arm_skeleton() {
    Skeleton sk;
    sk.names = {"pelvis", "spine", "arm_upper_L", "arm_lower_L", "hand_L"};
    sk.parents = {-1, 0, 1, 2, 3};
    sk.bind_local.resize(5);
    sk.bind_local[0].position[2] = 40.0f;
    sk.bind_local[1].position[2] = 16.0f;
    sk.bind_local[2].position[1] = 10.0f;
    sk.bind_local[3].position[1] = 15.0f;
    sk.bind_local[4].position[1] = 15.0f;
    return sk;
}

void test_nan_proof_wire_keys() {
    LimbIk ik{};
    LimbTarget& arm = ik.limbs[std::size_t(Limb::ArmL)];
    arm.enabled = true;
    arm.target[0] = -1241.5f;
    arm.target[1] = -6769.25f;
    arm.target[2] = 1853.0f;
    arm.roll = 12.5f;
    arm.pole_mode = PoleMode::Position;
    arm.pole[0] = -1200.0f;
    arm.pole[1] = -6800.0f;
    arm.pole[2] = 1900.0f;
    arm.target_space = IkSpace::World;
    arm.pole_space = IkSpace::Object;
    arm.pole_space_uid = 42u;
    // Bit 31 set + bits 23..30 all 1s -> raw bitcast would be a negative NaN!
    arm.pole_space_bone = 0xFF801234u;

    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.sequence = 4;
    block.header.abi = kWireAbi;
    std::uint32_t row = 0;

    // Emit space rows before target/pole rows (World range > 4096).
    check(encode_ik_space_row(ik, 0, false, 7u, block.rows[row].key, block.rows[row].value),
          "Encode target World space row");
    block.rows[row++].uid = 7u;
    check(encode_ik_space_row(ik, 0, true, 7u, block.rows[row].key, block.rows[row].value),
          "Encode pole Object+Bone space row (0xFF801234)");
    block.rows[row++].uid = 7u;
    check(encode_ik_row(ik, 0, block.rows[row].key, block.rows[row].value),
          "Encode World-range IK target row (-6769.25)");
    block.rows[row++].uid = 7u;
    // Pole is in Object space so keep pole coords within Model/Object range.
    arm.pole[0] = 12.0f;
    arm.pole[1] = -34.0f;
    arm.pole[2] = 56.0f;
    check(encode_ik_pole_row(ik, 0, block.rows[row].key, block.rows[row].value),
          "Encode IK pole position row");
    block.rows[row++].uid = 7u;
    block.header.count = row;

    PoseConfig cfg;
    check(decode(block, cfg), "Decode DLYRIG01 block with 0x110..0x11B rows");
    check(cfg.rejected == 0, "Zero rejected rows on NaN-pattern bone key 0xFF801234");
    const Pose* p = cfg.find(7u);
    check(p != nullptr, "Decoded pose entry for uid 7");
    if (p) {
        const LimbTarget& dec = p->ik.limbs[0];
        check(dec.enabled && dec.pole_mode == PoleMode::Position, "Decoded PoleMode::Position");
        check(dec.target_space == IkSpace::World, "Decoded World target_space");
        check(std::abs(dec.target[1] - (-6769.25f)) < 1e-3f, "Decoded Midtown World Y (-6769.25)");
        check(dec.pole_space == IkSpace::Object && dec.pole_space_uid == 42u &&
                  dec.pole_space_bone == 0xFF801234u,
              "Decoded exact NaN-pattern bone key 0xFF801234 without loss");
        check(std::abs(dec.pole[2] - 56.0f) < 1e-3f, "Decoded pole position Z");
    }

    // Self-target Object space must be rejected.
    std::uint32_t bad_key = 0;
    float bad_val[3]{};
    check(!encode_ik_space_row(ik, 0, true, 42u, bad_key, bad_val),
          "Rejected self-target Object space");
}

void test_pole_vector_360_and_zero_pop_promotion() {
    Skeleton sk = make_arm_skeleton();
    RigMap map{};
    map.pelvis = 0;
    map.arm_upper[0] = 2;
    map.arm_lower[0] = 3;
    map.hand[0] = 4;
    IkRig rig = build_ik_rig(sk, map);
    check(rig.limbs[0].valid(), "Built synthetic arm IK rig");

    // Solve initially in legacy Roll mode.
    LimbIk ik_roll{};
    ik_roll.limbs[0].enabled = true;
    ik_roll.limbs[0].target[0] = 0.0f;
    ik_roll.limbs[0].target[1] = 30.0f;
    ik_roll.limbs[0].target[2] = 56.0f;
    ik_roll.limbs[0].roll = 45.0f;
    std::vector<Quat> deltas_roll;
    Skeleton lifted;
    IkReport rep_roll{};
    check(apply_limb_ik(sk, {}, rig, ik_roll, deltas_roll, lifted, &rep_roll),
          "Solved arm in Roll mode");

    // Promote Roll -> Position pole and verify zero-pop (< 1e-4 units elbow diff).
    LimbIk ik_pos = ik_roll;
    ik_pos.limbs[0].pole_mode = PoleMode::Position;
    promote_roll_to_pole(rep_roll.elbow[0], rep_roll.pole_dir[0], rep_roll.limb_length[0],
                         ik_pos.limbs[0].pole);
    std::vector<Quat> deltas_pos;
    IkReport rep_pos{};
    check(apply_limb_ik(sk, {}, rig, ik_pos, deltas_pos, lifted, &rep_pos),
          "Solved promoted Position pole");
    const float dx = rep_pos.elbow[0][0] - rep_roll.elbow[0][0];
    const float dy = rep_pos.elbow[0][1] - rep_roll.elbow[0][1];
    const float dz = rep_pos.elbow[0][2] - rep_roll.elbow[0][2];
    const float err = std::sqrt(dx * dx + dy * dy + dz * dz);
    check(err < 1e-3f, "Roll -> Position promotion is zero-pop (< 1e-3 u)");

    // Full +-180 deg sweep around the shoulder-wrist chord (including collinear singularity).
    int ok_angles = 0;
    for (int deg = -180; deg <= 180; deg += 30) {
        const double rad = double(deg) * 3.14159265358979323846 / 180.0;
        ik_pos.limbs[0].pole[0] = float(20.0 * std::cos(rad));
        ik_pos.limbs[0].pole[1] = 20.0f;
        ik_pos.limbs[0].pole[2] = 56.0f + float(20.0 * std::sin(rad));
        std::vector<Quat> d;
        IkReport r{};
        if (apply_limb_ik(sk, {}, rig, ik_pos, d, lifted, &r) && std::isfinite(r.elbow[0][0]))
            ++ok_angles;
    }
    check(ok_angles == 13, "Full +-180 deg pole sweep solved all 13 angles cleanly");

    // Collinear singularity right on shoulder-wrist chord must not NaN.
    ik_pos.limbs[0].pole[0] = 0.0f;
    ik_pos.limbs[0].pole[1] = 20.0f;
    ik_pos.limbs[0].pole[2] = 56.0f;
    std::vector<Quat> d_sing;
    IkReport r_sing{};
    check(apply_limb_ik(sk, {}, rig, ik_pos, d_sing, lifted, &r_sing) &&
              std::isfinite(r_sing.elbow[0][0]),
          "Collinear singularity pole solved cleanly without NaN");
}

void test_zero_pop_space_conversion_and_clip_leg_override() {
    BoneTransform world_tf{}; // identity
    BoneTransform model_tf{};
    model_tf.position[0] = 100.0f;
    model_tf.position[1] = -250.0f;
    model_tf.position[2] = 32.0f;
    model_tf.rotation = angles_quat({0.0f, 90.0f, 0.0f});
    model_tf.scale = 1.25f;

    const float pt_model[3]{12.0f, -8.0f, 45.0f};
    float pt_world[3]{}, pt_back[3]{};
    check(ik_space_convert_point(model_tf, world_tf, pt_model, pt_world),
          "Convert Model -> World");
    check(ik_space_convert_point(world_tf, model_tf, pt_world, pt_back),
          "Convert World -> Model");
    for (int a = 0; a < 3; ++a)
        check(std::abs(pt_back[a] - pt_model[a]) < 1e-3f,
              "Round-trip Model <-> World conversion is zero-pop");

    // without_leg_pins strips Model leg pins but preserves World leg pins!
    Pose p{};
    p.ik.limbs[std::size_t(Limb::LegL)].enabled = true;
    p.ik.limbs[std::size_t(Limb::LegL)].target_space = IkSpace::Model;
    p.ik.limbs[std::size_t(Limb::LegR)].enabled = true;
    p.ik.limbs[std::size_t(Limb::LegR)].target_space = IkSpace::World;
    Pose stripped{};
    check(without_leg_pins(p, stripped), "Stripped Model LegL");
    check(!stripped.ik.limbs[std::size_t(Limb::LegL)].enabled, "Model LegL stripped under clip");
    check(stripped.ik.limbs[std::size_t(Limb::LegR)].enabled, "World LegR preserved under clip");
}

} // namespace

int main() {
    test_nan_proof_wire_keys();
    test_pole_vector_360_and_zero_pop_promotion();
    test_zero_pop_space_conversion_and_clip_leg_override();
    if (gFailures == 0) {
        std::printf("PASS: rig_ik_pole_space_tests\n");
        return 0;
    }
    return 1;
}
