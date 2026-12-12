#include "dolly_stage_constraints.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

using namespace dolly;
using namespace dolly::stage_constraints;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool near(float a, float b, float eps = 1e-2f) {
    return std::fabs(a - b) <= eps;
}

float dist3(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void test_layout_and_wire_roundtrip() {
    static_assert(kEditorStageFxCpOffset == 2297856, "DLYFX002 offset unchanged");
    static_assert(kEditorStageConstraintsOffset == 2314240, "DLYCON01 offset");
    static_assert(kMappingBytes == 2330624, "Total mapping size");
    static_assert(sizeof(WireHeader) == 32, "Header size");
    static_assert(sizeof(WireConstraint) == 108, "Constraint size");
    static_assert(sizeof(WireInfluenceKey) == 12, "Key size");
    static_assert(sizeof(WireBlock) == 13088, "Block size");

    Config cfg{};
    cfg.constraint_count = 2;
    cfg.key_count = 2;

    cfg.keys[0] = {0.0f, 1.0f, Easing::Step};
    cfg.keys[1] = {2.5f, 0.0f, Easing::Smooth};

    Constraint& c0 = cfg.constraints[0];
    c0.id = 1;
    c0.slave_uid = 10;
    c0.target_uid = 20;
    c0.kind = Kind::Parent;
    c0.target_anchor = Anchor::HandR;
    c0.maintain_offset = true;
    c0.muted = false;
    c0.first_key = 0;
    c0.key_count = 2;
    c0.influence = 1.0f;
    c0.offset_pos[0] = 3.5f;
    c0.offset_pos[1] = -1.25f;
    c0.offset_pos[2] = 7.0f;
    c0.offset_rot[0] = 5.0f;
    c0.offset_rot[1] = -30.0f;
    c0.offset_rot[2] = 0.0f;

    Constraint& c1 = cfg.constraints[1];
    c1.id = 2;
    c1.slave_uid = 11;
    c1.target_uid = 21;
    c1.kind = Kind::Point;
    c1.target_anchor = Anchor::Bone;
    c1.maintain_offset = false;
    c1.muted = true;
    c1.influence = 0.5f;
    std::strncpy(c1.target_bone, "bip_hand_L", kBoneNameBytes - 1);

    WireBlock wire{};
    check(encode(cfg, 18, wire), "encode valid DLYCON01 block");
    Config decoded{};
    check(decode(wire, decoded), "decode valid DLYCON01 block");
    check(decoded.sequence == 18, "sequence preserved");
    check(decoded.constraint_count == 2 && decoded.key_count == 2, "counts preserved");
    check(decoded.constraints[0].kind == Kind::Parent, "c0 kind");
    check(decoded.constraints[0].target_anchor == Anchor::HandR, "c0 anchor");
    check(near(decoded.constraints[0].offset_pos[0], 3.5f, 1e-4f), "c0 offset_pos[0]");
    check(decoded.constraints[1].target_anchor == Anchor::Bone, "c1 bone anchor");
    check(std::strcmp(decoded.constraints[1].target_bone, "bip_hand_L") == 0, "c1 bone name");
    check(decoded.constraints[1].muted, "c1 muted");

    // Corrupt magic must be rejected.
    WireBlock bad = wire;
    bad.magic[0] = 'X';
    check(!decode(bad, decoded), "bad magic rejected");

    // Duplicate id must be rejected.
    WireBlock dup = wire;
    dup.constraints[1].id = 1;
    check(!decode(dup, decoded), "duplicate constraint id rejected");
}

void test_cycle_detection_and_topological_sort() {
    Config cfg{};
    cfg.constraint_count = 5;

    // Reverse chain: 30 -> 20 -> 10
    cfg.constraints[0].id = 10;
    cfg.constraints[0].slave_uid = 30;
    cfg.constraints[0].target_uid = 20;

    cfg.constraints[1].id = 11;
    cfg.constraints[1].slave_uid = 20;
    cfg.constraints[1].target_uid = 10;

    // Self cycle: 5 -> 5
    cfg.constraints[2].id = 12;
    cfg.constraints[2].slave_uid = 5;
    cfg.constraints[2].target_uid = 5;

    // 2-cycle: 100 <-> 200
    cfg.constraints[3].id = 13;
    cfg.constraints[3].slave_uid = 100;
    cfg.constraints[3].target_uid = 200;

    cfg.constraints[4].id = 14;
    cfg.constraints[4].slave_uid = 200;
    cfg.constraints[4].target_uid = 100;

    const EvaluationOrder order = resolve_order(cfg);
    check(order.ordered_indices.size() == 2, "two acyclic constraints kept");
    check(cfg.constraints[order.ordered_indices[0]].slave_uid == 20, "20 before 30");
    check(cfg.constraints[order.ordered_indices[1]].slave_uid == 30, "30 after 20");
    check(order.rejected_ids.size() == 3, "three cyclic constraints rejected");
    check(order.rejected_ids[0] == 12 && order.rejected_ids[1] == 13 &&
              order.rejected_ids[2] == 14,
          "rejected ids sorted");
    check(order.cycle_uids.size() == 3, "three cycle uids reported");
}

void test_zero_pop_handoff_and_kinds() {
    Transform hero_a{{100.0f, 50.0f, 0.0f}, {0.0f, 45.0f, 0.0f}};
    Transform hero_b{{220.0f, 90.0f, 15.0f}, {10.0f, -60.0f, 0.0f}};
    Transform prop_base{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};

    // Constraint 1: prop rides hero A with offset (12, -4, 40).
    Config cfg1{};
    cfg1.constraint_count = 1;
    cfg1.constraints[0].id = 1;
    cfg1.constraints[0].slave_uid = 10;
    cfg1.constraints[0].target_uid = 1;
    cfg1.constraints[0].kind = Kind::Parent;
    cfg1.constraints[0].maintain_offset = true;
    cfg1.constraints[0].influence = 1.0f;
    cfg1.constraints[0].offset_pos[0] = 12.0f;
    cfg1.constraints[0].offset_pos[1] = -4.0f;
    cfg1.constraints[0].offset_pos[2] = 40.0f;
    cfg1.constraints[0].offset_rot[1] = 20.0f;

    std::unordered_map<std::uint32_t, Transform> before = {{1, hero_a}, {2, hero_b}, {10, prop_base}};
    evaluate(cfg1, before, 2.0);
    const Transform expected = before[10];

    // Compute exact maintain_offset for Hero B at t=2.0 and hand off 1->0, 0->1.
    float off_pos[3]{}, off_rot[3]{};
    check(compute_maintain_offset(expected, hero_b, Kind::Parent, off_pos, off_rot),
          "compute_maintain_offset succeeded");

    Config cfg2 = cfg1;
    cfg2.constraint_count = 2;
    cfg2.key_count = 4;
    cfg2.keys[0] = {0.0f, 1.0f, Easing::Step};
    cfg2.keys[1] = {2.0f, 0.0f, Easing::Step};
    cfg2.keys[2] = {0.0f, 0.0f, Easing::Step};
    cfg2.keys[3] = {2.0f, 1.0f, Easing::Step};
    cfg2.constraints[0].first_key = 0;
    cfg2.constraints[0].key_count = 2;

    Constraint& c2 = cfg2.constraints[1];
    c2.id = 2;
    c2.slave_uid = 10;
    c2.target_uid = 2;
    c2.kind = Kind::Parent;
    c2.maintain_offset = true;
    c2.first_key = 2;
    c2.key_count = 2;
    c2.influence = 1.0f;
    for (int i = 0; i < 3; ++i) {
        c2.offset_pos[i] = off_pos[i];
        c2.offset_rot[i] = off_rot[i];
    }

    std::unordered_map<std::uint32_t, Transform> after = {{1, hero_a}, {2, hero_b}, {10, prop_base}};
    evaluate(cfg2, after, 2.0);
    check(dist3(expected.position, after[10].position) < 1e-2f, "zero-pop position on hand-off");
    check(near(expected.angles[0], after[10].angles[0], 0.05f) &&
              near(expected.angles[1], after[10].angles[1], 0.05f) &&
              near(expected.angles[2], after[10].angles[2], 0.05f),
          "zero-pop angles on hand-off");

    // Aim constraint test: object at (0,0,0) aiming at (0, 100, 0) -> yaw ~ 90 deg.
    Config aim_cfg{};
    aim_cfg.constraint_count = 1;
    aim_cfg.constraints[0].id = 1;
    aim_cfg.constraints[0].slave_uid = 10;
    aim_cfg.constraints[0].target_uid = 20;
    aim_cfg.constraints[0].kind = Kind::Aim;
    aim_cfg.constraints[0].maintain_offset = false;
    aim_cfg.constraints[0].influence = 1.0f;
    std::unordered_map<std::uint32_t, Transform> aim_map = {
        {10, {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}}},
        {20, {{0.0f, 100.0f, 0.0f}, {0.0f, 0.0f, 0.0f}}},
    };
    evaluate(aim_cfg, aim_map, 0.0);
    check(near(aim_map[10].angles[1], 90.0f, 0.1f), "aim constraint points +X toward +Y (yaw 90)");
}

}  // namespace

int main() {
    test_layout_and_wire_roundtrip();
    test_cycle_detection_and_topological_sort();
    test_zero_pop_handoff_and_kinds();
    if (g_failures != 0) {
        std::fprintf(stderr, "stage_constraints_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("stage_constraints_tests: all checks passed\n");
    return 0;
}
