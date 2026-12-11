// Limb IK: the soft reach band, two-bone reach accuracy on reachable targets,
// the clamp beyond full reach, pole roll, the hand / ankle keeping its
// orientation, a foot-pinned crouch (pelvis -16 u with both ankles held to
// the floor), the zero-pop FK -> IK start, bake back to FK, the DLYRIG01 IK
// rows and a 512-row block. With the game installed it maps and solves all
// 56 bundled characters on Bind and Idle.
//
// `rig_ik_tests --dump <slug>` prints one installed character's Idle hand and
// ankle positions in model space as JSON (what the drawer's zero-pop start
// reads from the runtime), for scripted live checks.
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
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

constexpr double kRad = 57.29577951308232;

struct Vec {
    double x = 0, y = 0, z = 0;
};
Vec of(const float p[3]) { return {p[0], p[1], p[2]}; }
Vec at_bone(const std::vector<BoneTransform>& model, int bone) {
    return of(model[std::size_t(bone)].position);
}
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator*(Vec a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double len(Vec a) { return std::sqrt(dot(a, a)); }
Vec unit(Vec a) {
    const double l = len(a);
    return l > 0 ? a * (1.0 / l) : Vec{};
}
double dist(Vec a, Vec b) { return len(a - b); }
void put(Vec v, float out[3]) {
    out[0] = float(v.x);
    out[1] = float(v.y);
    out[2] = float(v.z);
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

double quat_degrees(const Quat& a, const Quat& b) {
    const double d = std::abs(double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z +
                              double(a.w) * b.w);
    return 2.0 * std::acos(std::min(1.0, d)) * kRad;
}

// A character facing +X: pelvis at 40 u, legs with a slight forward knee,
// arms hanging with a slight backward elbow, a hand with a held "weapon"
// and fingers, feet with a ball.
Skeleton character() {
    Skeleton s;
    auto add = [&](const std::string& name, int parent, BoneTransform local) {
        s.names.push_back(name);
        s.parents.push_back(std::int16_t(parent));
        s.bind_local.push_back(local);
        return int(s.names.size() - 1);
    };
    const int root = add("root_motion", -1, at(0, 0, 0));
    const int pelvis = add("pelvis", root, at(0, 0, 40));
    const int spine0 = add("spine_0", pelvis, at(0, 0, 6));
    const int spine1 = add("spine_1", spine0, at(0, 0, 8));
    const int neck = add("neck_0", spine1, at(0, 0, 8));
    add("head", neck, at(0, 0, 4));
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        const int upper = add("leg_upper" + sfx, pelvis, at(0, 5 * y, -2));
        const int lower = add("leg_lower" + sfx, upper, at(0.8f, 0, -18));
        const int ankle = add("ankle" + sfx, lower, at(-0.8f, 0, -18));
        add("ball" + sfx, ankle, at(4, 0, -2));
        add("leg_upper" + sfx + "_TWIST", upper, at(0, 0, -9));
        const int clav = add("clavicle" + sfx, spine1, at(0, 3 * y, 6));
        const int arm = add("arm_upper" + sfx, clav, at(0, 4 * y, 0));
        const int fore = add("arm_lower" + sfx, arm, at(-0.8f, 0.5f * y, -11));
        const int hand = add("hand" + sfx, fore, at(0.8f, 0, -10));
        const int finger = add("finger_index_0" + sfx, hand, at(1, 0, -3));
        add("finger_index_1" + sfx, finger, at(0, 0, -1.5f));
        if (side)
            add("weapon_R", hand, at(2, 0, -2));
    }
    return s;
}

struct Fixture {
    Skeleton skeleton = character();
    std::vector<BoneClass> classes = classify(skeleton);
    RigMap map = build_rig_map(skeleton, classes);
    IkRig rig = build_ik_rig(skeleton, map);
};

std::vector<BoneTransform> fk(const Skeleton& s, const std::vector<Quat>& deltas) {
    std::vector<BoneTransform> out;
    require(solve_model(s, deltas, out), "fk");
    return out;
}

// Solve `ik` on `pose` and return the final FK (on the lifted skeleton).
struct Solved {
    std::vector<BoneTransform> model;
    std::vector<Quat> before, after;
    Skeleton lifted;
    IkReport report;
    bool ok = false;
};
Solved solve(const Fixture& f, const Skeleton& shown, const Pose& pose) {
    Solved out;
    out.before = pose.edited() ? pose_deltas(shown, f.map, pose) : std::vector<Quat>{};
    out.after = out.before;
    out.ok = apply_limb_ik(shown, {}, f.rig, pose.ik, out.after, out.lifted, &out.report);
    out.model = fk(out.ok ? out.lifted : shown, out.after);
    return out;
}

LimbTarget target(Vec where, float roll = 0) {
    LimbTarget t;
    t.enabled = true;
    put(where, t.target);
    t.roll = roll;
    return t;
}

// ----- tests ------------------------------------------------------------------

void test_mapping() {
    const Fixture f;
    require(f.rig.fits(f.skeleton) && f.rig.mask() == 0xF, "four chains mapped");
    require(f.rig.pelvis == f.map.pelvis && f.rig.pelvis >= 0, "pelvis mapped");
    const LimbChain& arm = f.rig.limbs[std::size_t(Limb::ArmR)];
    require(f.skeleton.names[std::size_t(arm.upper)] == "arm_upper_R" &&
                f.skeleton.names[std::size_t(arm.lower)] == "arm_lower_R" &&
                f.skeleton.names[std::size_t(arm.end)] == "hand_R",
            "R arm chain");
    const LimbChain& leg = f.rig.limbs[std::size_t(Limb::LegL)];
    require(f.skeleton.names[std::size_t(leg.end)] == "ankle_L" &&
                f.skeleton.names[std::size_t(leg.frame_bone)] == "pelvis",
            "L leg chain and pelvis frame");
    // Knees bend forward, elbows back (from the bind's own bend).
    require(leg.pole[0] > 0.9f, "knee bends forward");
    require(arm.pole[0] < -0.5f, "elbow bends back");
    // A skeleton without arms maps only its legs; nothing fits another skeleton.
    Skeleton other = f.skeleton;
    other.names.push_back("extra");
    other.parents.push_back(0);
    other.bind_local.push_back(at(0, 0, 1));
    require(!f.rig.fits(other), "rig refuses another skeleton");
    Pose pose;
    pose.ik.limbs[0] = target({0, 10, 40});
    std::vector<Quat> deltas;
    Skeleton lifted;
    require(!apply_limb_ik(other, {}, f.rig, pose.ik, deltas, lifted), "mismatch solves nothing");
    require(!apply_limb_ik(f.skeleton, {}, f.rig, LimbIk{}, deltas, lifted),
            "inactive IK solves nothing");
}

void test_soft_reach() {
    {
        // A bent limb eases into the 99.6% ceiling.
        const float total = 100.0f;
        require(soft_reach(1e6f, 50.0f, 50.0f) <= kIkSoftReach * total + 1e-4f &&
                    soft_reach(1e6f, 50.0f, 50.0f) > 0.995f * total,
                "Limit eases to 99.6% of the natural length");
    }
    const float l1 = 20, l2 = 18, total = l1 + l2;
    for (float d = 6.0f; d < 0.99f * total; d += 0.37f)
        require(std::abs(soft_reach(d, l1, l2) - d) < 1e-5f, "exact inside the band");
    float last = 0;
    for (float d = 0; d < 3 * total; d += 0.05f) {
        const float r = soft_reach(d, l1, l2);
        require(std::isfinite(r) && r >= last - 1e-6f && r <= 0.999f * total + 1e-5f,
                "monotonic and below 99.9%");
        last = r;
    }
    require(soft_reach(1e9f, l1, l2) <= 0.999f * total + 1e-4f, "far target clamps");
    require(soft_reach(0, l1, l2) >= std::abs(l1 - l2) + 0.01f * total - 1e-5f,
            "folded limb keeps a minimum");
    require(std::abs(soft_reach(2.5f, l1, l2, 2.5f) - 2.5f) < 1e-5f, "a deeper FK fold is kept");
    require(std::abs(soft_reach(37.99f, l1, l2, 37.99f) - 37.99f) < 1e-5f,
            "a straighter FK reach is kept");
    // C1 at the knee of the band: the slope just above 99% is ~1.
    const float k = 0.99f * total;
    const float slope = (soft_reach(k + 0.001f, l1, l2) - soft_reach(k, l1, l2)) / 0.001f;
    require(std::abs(slope - 1.0f) < 0.05f, "smooth into the ceiling");
    require(soft_reach(std::numeric_limits<float>::quiet_NaN(), l1, l2) == 0.0f, "NaN is 0");
}

void test_reach() {
    const Fixture f;
    const auto bind = fk(f.skeleton, {});
    double worst = 0;
    for (std::size_t limb = 0; limb < kLimbCount; ++limb) {
        const LimbChain& c = f.rig.limbs[limb];
        const Vec a = at_bone(bind, c.upper);
        const double total = dist(at_bone(bind, c.lower), a) + dist(at_bone(bind, c.end), at_bone(bind, c.lower));
        // A spread of reachable targets around the shoulder / hip.
        for (int i = 0; i < 40; ++i) {
            const double u = (i * 0.618034) - std::floor(i * 0.618034);
            const double v = (i * 0.414214) - std::floor(i * 0.414214);
            const double theta = u * 6.2831853, phi = (v - 0.5) * 2.6;
            const Vec dir{std::cos(theta) * std::cos(phi), std::sin(theta) * std::cos(phi),
                          std::sin(phi)};
            const double r = total * (0.25 + 0.7 * ((i * 0.7548777) - std::floor(i * 0.7548777)));
            Pose pose;
            pose.ik.limbs[limb] = target(a + dir * r, float((i % 7) * 30 - 90));
            const Solved s = solve(f, f.skeleton, pose);
            require(s.ok && finite_pose(s.model), "reach solves");
            const double error = dist(at_bone(s.model, c.end), of(pose.ik.limbs[limb].target));
            worst = std::max(worst, error);
            require(error < 1e-3, "reachable target within 1e-3 u (" + std::to_string(error) + ")");
            // Bone lengths are kept.
            require(std::abs(dist(at_bone(s.model, c.lower), at_bone(s.model, c.upper)) -
                             dist(at_bone(bind, c.lower), at_bone(bind, c.upper))) < 1e-3,
                    "upper length kept");
            // The other limbs never move.
            for (std::size_t other = 0; other < kLimbCount; ++other)
                if (other != limb)
                    require(dist(at_bone(s.model, f.rig.limbs[other].end),
                                 at_bone(bind, f.rig.limbs[other].end)) < 1e-4,
                            "other limbs untouched");
        }
    }
    std::printf("  reach: worst error %.2e u over 160 targets\n", worst);
}

void test_clamp() {
    const Fixture f;
    const auto bind = fk(f.skeleton, {});
    const LimbChain& c = f.rig.limbs[std::size_t(Limb::ArmR)];
    const Vec a = at_bone(bind, c.upper);
    const double l1 = dist(at_bone(bind, c.lower), a);
    const double l2 = dist(at_bone(bind, c.end), at_bone(bind, c.lower));
    for (double scale : {1.0, 1.2, 3.0, 100.0}) {
        Pose pose;
        const Vec want = a + unit(Vec{0.4, -0.3, 0.8}) * ((l1 + l2) * scale);
        pose.ik.limbs[std::size_t(Limb::ArmR)] = target(want);
        const Solved s = solve(f, f.skeleton, pose);
        require(s.ok && finite_pose(s.model), "beyond reach stays finite");
        const Vec end = at_bone(s.model, c.end);
        const double reach = dist(end, a);
        // 99.6% of the natural length, or the FK reach when the bind pose
        // already holds the limb straighter (zero pop: +0.09% at most).
        require(reach <= 0.999 * (l1 + l2) + 1e-3 && reach >= 0.99 * (l1 + l2) - 1e-3,
                "clamped inside 99..99.9%");
        // Still on the shoulder -> target line.
        require(len(cross(unit(end - a), unit(want - a))) < 1e-4, "aims at the target");
        // The elbow never inverts: it stays on the natural (back) side.
        const Vec axis = unit(want - a);
        const Vec elbow = at_bone(s.model, c.lower) - a;
        const Vec bend = elbow - axis * dot(elbow, axis);
        require(len(bend) > 1e-4 && bend.x < 0, "elbow keeps its side");
    }
    // A target on the shoulder itself folds to the minimum without NaN.
    Pose pose;
    pose.ik.limbs[std::size_t(Limb::ArmR)] = target(a);
    const Solved s = solve(f, f.skeleton, pose);
    require(s.ok && finite_pose(s.model), "target at the shoulder stays finite");
}

// Legs: Lock to limit holds the soft ceiling (99.6% of the natural length);
// Allow stretch lengthens thigh and shin together, up to 1.35x, and lands
// the ankle on the target. Arms never stretch.
void test_stretch() {
    const Fixture f;
    const auto bind = fk(f.skeleton, {});
    require(stretch_factor(10.0f, 100.0f) == 1.0f && stretch_factor(99.0f, 100.0f) == 1.0f,
            "no stretch inside the band");
    require(std::abs(stretch_factor(118.8f, 100.0f) - 1.2f) < 1e-5f, "stretch reaches 120%");
    require(stretch_factor(1e9f, 100.0f) == kIkStretchMax, "stretch caps at 1.35x");
    require(stretch_factor(std::numeric_limits<float>::quiet_NaN(), 100.0f) == 1.0f &&
                stretch_factor(50.0f, 0.0f) == 1.0f,
            "a bad stretch input is 1");
    const LimbChain& c = f.rig.limbs[std::size_t(Limb::LegL)];
    const Vec a = at_bone(bind, c.upper);
    const double l1 = dist(at_bone(bind, c.lower), a);
    const double l2 = dist(at_bone(bind, c.end), at_bone(bind, c.lower));
    const double total = l1 + l2;
    const Vec down = unit(Vec{0.1, 0.05, -1.0});
    for (double scale : {1.15, 1.3, 2.0}) {
        const Vec want = a + down * (total * scale);
        Pose limit;
        limit.ik.limbs[std::size_t(Limb::LegL)] = target(want);
        const Solved held = solve(f, f.skeleton, limit);
        require(held.ok && finite_pose(held.model), "a limited leg solves");
        const double reach = dist(at_bone(held.model, c.end), a);
        // The fixture's straight bind leg keeps its own FK reach (zero pop).
        require(reach <= total + 1e-3 && reach >= 0.99 * total - 1e-3,
                "Limit never lengthens the leg");
        Pose stretch = limit;
        stretch.ik.stretch = true;
        const Solved long_leg = solve(f, f.skeleton, stretch);
        require(long_leg.ok && finite_pose(long_leg.model), "a stretched leg solves");
        const double thigh = dist(at_bone(long_leg.model, c.lower), a);
        const double shin = dist(at_bone(long_leg.model, c.end), at_bone(long_leg.model, c.lower));
        const double stretched = (thigh + shin) / total;
        require(stretched > 1.0 && stretched <= double(kIkStretchMax) + 1e-4,
                "Stretch lengthens the leg up to 1.35x");
        require(std::abs(thigh / l1 - shin / l2) < 1e-4, "thigh and shin stretch together");
        const double error = dist(at_bone(long_leg.model, c.end), want);
        if (scale * 0.99 <= double(kIkStretchMax) * 0.99 && scale <= 1.33)
            require(error < 1e-2, "a stretched leg lands on its target (" +
                                      std::to_string(error) + ")");
        else
            require(dist(at_bone(long_leg.model, c.end), a) > reach + 1.0 &&
                        len(cross(unit(at_bone(long_leg.model, c.end) - a), unit(want - a))) < 1e-3,
                    "past the cap a stretched leg still aims at the target");
    }
    // Stretch never lengthens an arm.
    const LimbChain& arm = f.rig.limbs[std::size_t(Limb::ArmR)];
    const Vec shoulder = at_bone(bind, arm.upper);
    const double arm_total = dist(at_bone(bind, arm.lower), shoulder) +
                             dist(at_bone(bind, arm.end), at_bone(bind, arm.lower));
    Pose reach_out;
    reach_out.ik.stretch = true;
    reach_out.ik.limbs[std::size_t(Limb::ArmR)] =
        target(shoulder + unit(Vec{0.4, -0.3, 0.8}) * (arm_total * 1.2));
    const Solved arm_solved = solve(f, f.skeleton, reach_out);
    require(arm_solved.ok &&
                dist(at_bone(arm_solved.model, arm.end), shoulder) <= 0.999 * arm_total + 1e-3,
            "Stretch leaves the arms at their limit");
    // The meta row: the stretch flag rides value[2], alone or with a pelvis.
    LimbIk ik;
    ik.stretch = true;
    std::uint32_t key = 0;
    float v[3]{};
    require(encode_ik_row(ik, kIkPelvisPart, key, v) && v[0] == 0.0f && v[1] == 0.0f &&
                v[2] == float(kIkFlagStretch),
            "stretch alone sends the meta row");
    LimbIk back;
    require(decode_ik_row(key, v, back) && back.stretch && back.pelvis_z == 0.0f,
            "the stretch flag decodes");
    require(!decode_ik_row(key, v, back), "a repeated meta row is rejected");
    ik.pelvis_z = -12.0f;
    LimbIk both;
    require(encode_ik_row(ik, kIkPelvisPart, key, v) && decode_ik_row(key, v, both) &&
                both.stretch && both.pelvis_z == -12.0f && both.same(ik),
            "pelvis and stretch share the meta row");
    const float bad_flag[3] = {0, 0, 2};
    LimbIk fresh;
    require(!decode_ik_row(kIkKey | (kIkPelvisPart << 16), bad_flag, fresh),
            "an unknown meta flag is rejected");
    LimbIk off;
    require(!encode_ik_row(off, kIkPelvisPart, key, v), "Limit with no pelvis sends nothing");
    require(!off.same(ik) && !LimbIk{}.same(back), "stretch is part of the IK state");
}

void test_roll_and_orientation() {
    const Fixture f;
    const auto bind = fk(f.skeleton, {});
    const LimbChain& c = f.rig.limbs[std::size_t(Limb::LegL)];
    const Vec a = at_bone(bind, c.upper);
    const Vec want = a + Vec{8, 2, -28};
    const auto elbow_side = [&](float roll) {
        Pose pose;
        pose.ik.limbs[std::size_t(Limb::LegL)] = target(want, roll);
        const Solved s = solve(f, f.skeleton, pose);
        require(s.ok, "roll solves");
        require(dist(at_bone(s.model, c.end), want) < 1e-3, "roll keeps the reach");
        // The ankle keeps its model orientation (feet stay flat).
        require(quat_degrees(s.model[std::size_t(c.end)].rotation,
                             bind[std::size_t(c.end)].rotation) < 0.05,
                "ankle keeps its orientation");
        const Vec axis = unit(want - a);
        const Vec knee = at_bone(s.model, c.lower) - a;
        return unit(knee - axis * dot(knee, axis));
    };
    const Vec zero = elbow_side(0);
    require(zero.x > 0.8, "knee forward at roll 0");
    for (float roll : {-120.0f, -45.0f, 30.0f, 90.0f, 120.0f}) {
        const Vec turned = elbow_side(roll);
        const Vec axis = unit(want - a);
        const double measured = std::atan2(dot(cross(zero, turned), axis), dot(zero, turned)) * kRad;
        require(std::abs(measured - roll) < 0.2, "pole roll turns the knee plane by roll (" +
                                                     std::to_string(measured) + ")");
    }
}

void test_pinned_crouch() {
    const Fixture f;
    const auto bind = fk(f.skeleton, {});
    IkReport report;
    require(limb_report(f.skeleton, {}, f.rig, {}, 0.0f, report) && report.mapped == 0xF,
            "report maps all limbs");
    Pose pose;
    for (Limb leg : {Limb::LegL, Limb::LegR}) {
        const std::size_t i = std::size_t(leg);
        LimbTarget t;
        t.enabled = true;
        std::memcpy(t.target, report.fk_end[i], sizeof(t.target));
        t.roll = quantize_ik_roll(report.natural_roll[i]);
        pose.ik.limbs[i] = t;
    }
    pose.ik.pelvis_z = -16.0f;
    const Solved s = solve(f, f.skeleton, pose);
    require(s.ok && finite_pose(s.model), "crouch solves");
    const int pelvis = f.map.pelvis;
    require(std::abs(at_bone(s.model, pelvis).z - (at_bone(bind, pelvis).z - 16.0)) < 1e-4,
            "pelvis lowered 16 u");
    for (Limb leg : {Limb::LegL, Limb::LegR}) {
        const LimbChain& c = f.rig.limbs[std::size_t(leg)];
        const double error = dist(at_bone(s.model, c.end), at_bone(bind, c.end));
        require(error < 1e-3, "pinned ankle within 1e-3 u (" + std::to_string(error) + ")");
        require(at_bone(s.model, c.lower).x > at_bone(bind, c.lower).x + 2.0, "knee bends forward");
        require(quat_degrees(s.model[std::size_t(c.end)].rotation,
                             bind[std::size_t(c.end)].rotation) < 0.05,
                "foot stays flat");
    }
    // The upper body rides down with the pelvis; the arms are not IK'd.
    const int hand = f.rig.limbs[std::size_t(Limb::ArmR)].end;
    require(std::abs(at_bone(s.model, hand).z - (at_bone(bind, hand).z - 16.0)) < 1e-4,
            "the upper body follows the pelvis");
    // The lifted skeleton alone (no IK on the legs) moves the feet too.
    Pose lift;
    lift.ik.pelvis_z = 12.0f;
    const Solved up = solve(f, f.skeleton, lift);
    require(up.ok, "pelvis only");
    const int ankle = f.rig.limbs[std::size_t(Limb::LegL)].end;
    require(std::abs(at_bone(up.model, ankle).z - (at_bone(bind, ankle).z + 12.0)) < 1e-4,
            "unpinned feet follow the pelvis");
    require(up.report.fk_end[std::size_t(Limb::LegL)][2] ==
                float(at_bone(up.model, ankle).z),
            "report sees the lifted ankle");
}

void test_zero_pop() {
    const Fixture f;
    // A posed FK base: quick controls bend the knee and elbow, so the plane is real.
    Pose base;
    base.set_control(Control::ElbowR, 70);
    base.set_control(Control::ArmSwingR, 35);
    base.set_control(Control::KneeL, 40);
    base.set_control(Control::LegStrideL, 25);
    base.set_bone(bone_key("spine_1"), {10, 15, 0});
    const auto before = pose_deltas(f.skeleton, f.map, base);
    const auto fk_model = fk(f.skeleton, before);
    IkReport report;
    require(limb_report(f.skeleton, {}, f.rig, before, 0.0f, report), "report");
    for (std::size_t limb = 0; limb < kLimbCount; ++limb) {
        Pose pose = base;
        LimbTarget t;
        t.enabled = true;
        std::memcpy(t.target, report.fk_end[limb], sizeof(t.target));
        t.roll = quantize_ik_roll(report.natural_roll[limb]);
        pose.ik.limbs[limb] = t;
        const Solved s = solve(f, f.skeleton, pose);
        require(s.ok, "zero pop solves");
        double worst = 0, turn = 0;
        for (std::size_t bone = 0; bone < f.skeleton.size(); ++bone) {
            worst = std::max(worst, dist(at_bone(s.model, int(bone)), at_bone(fk_model, int(bone))));
            turn = std::max(turn, quat_degrees(s.model[bone].rotation, fk_model[bone].rotation));
        }
        require(worst < 1e-2 && turn < 0.2, "turning IK on does not move the limb (" +
                                                 std::to_string(worst) + " u, " +
                                                 std::to_string(turn) + " deg)");
        const LimbChain& c = f.rig.limbs[limb];
        require(dist(at_bone(s.model, c.end), at_bone(fk_model, c.end)) < 1e-3,
                "the end effector does not move");
    }
}

void test_bake() {
    const Fixture f;
    Pose pose;
    pose.set_control(Control::ElbowR, 30);
    pose.set_bone(bone_key("arm_lower_R"), {5, -10, 3});
    pose.ik.limbs[std::size_t(Limb::ArmR)] = target({14, -16, 60}, 25);
    const Solved s = solve(f, f.skeleton, pose);
    require(s.ok, "bake source solves");
    const auto bake = bake_limb(f.skeleton, f.rig, Limb::ArmR, s.before, s.after, pose);
    require(bake.size() == 3, "three baked bones");
    Pose plain = pose;
    plain.ik = LimbIk{};
    for (const BoneOverride& o : bake)
        plain.set_bone(o.key, o.angles);
    const auto model = fk(f.skeleton, pose_deltas(f.skeleton, f.map, plain));
    double worst = 0;
    for (std::size_t bone = 0; bone < f.skeleton.size(); ++bone)
        worst = std::max(worst, dist(at_bone(model, int(bone)), at_bone(s.model, int(bone))));
    require(worst < 2e-3, "baked FK reproduces the IK pose (" + std::to_string(worst) + " u)");
    require(bake_limb(f.skeleton, f.rig, Limb::Count, s.before, s.after, pose).empty(),
            "bad limb bakes nothing");
}

// The drawer's pending IK edit against what Python publishes back: targets
// travel at 4 decimals (rig_pose._ik_target), so quantize_ik_target and the
// tolerant same() keep a fresh Pin feet from reading as stale.
void test_ik_same() {
    require(quantize_ik_target(-4.1234567f) == -4.1235f, "targets round to 4 decimals");
    require(quantize_ik_target(12.34564f) == 12.3456f, "targets round down below the half");
    require(quantize_ik_target(0.0f) == 0.0f, "zero stays zero");
    const float negative_zero = quantize_ik_target(-0.00004f);
    require(negative_zero == 0.0f && !std::signbit(negative_zero), "-0 normalizes to +0");
    require(!std::signbit(quantize_ik_target(-0.0f)), "a literal -0 normalizes to +0");
    require(quantize_ik_target(kIkTargetLimit + 50.0f) == kIkTargetLimit &&
                quantize_ik_target(-kIkTargetLimit - 50.0f) == -kIkTargetLimit,
            "targets clamp to the limit");
    require(quantize_ik_target(kIkTargetLimit) == kIkTargetLimit &&
                quantize_ik_target(-kIkTargetLimit) == -kIkTargetLimit,
            "the limit itself survives");
    require(quantize_ik_target(std::numeric_limits<float>::quiet_NaN()) == 0.0f,
            "a non-finite target falls back to zero");
    require(quantize_ik_target(quantize_ik_target(-37.98765f)) == quantize_ik_target(-37.98765f),
            "quantizing is idempotent");

    // A raw FK end against its 4-decimal wire round trip.
    LimbTarget raw = target({-4.1234567f, 18.00004f, 2.99996f}, -37.4f);
    LimbTarget wire = raw;
    for (float& axis : wire.target)
        axis = float(std::round(double(axis) * 10000.0) / 10000.0);
    require(raw.same(wire) && wire.same(raw), "a 4-decimal wire round trip is the same target");
    LimbTarget moved = wire;
    moved.target[2] += 0.01f;
    require(!moved.same(wire), "a real move is not the same target");
    LimbTarget turned = wire;
    turned.roll += 0.1f;
    require(!turned.same(wire), "a roll step is not the same target");
    LimbTarget off_a{}, off_b{};
    off_b.target[0] = 99.0f;
    off_b.roll = 45.0f;
    require(off_a.same(off_b), "disabled limbs are the same whatever stale values they keep");
    require(!off_a.same(wire) && !wire.same(off_a), "enabled differs from disabled");

    LimbIk a, b;
    a.limbs[2] = raw;
    b.limbs[2] = wire;
    a.pelvis_z = -12.0f;
    b.pelvis_z = -12.0f + 1e-5f;
    require(a.same(b), "the IK state compares with a tolerance");
    b.pelvis_z = -12.1f;
    require(!a.same(b), "a pelvis step differs");
    b.pelvis_z = a.pelvis_z;
    b.limbs[1].target[0] = 7.0f;  // stale value on a disabled limb
    require(a.same(b), "stale disabled limbs do not break the IK state");
    b.stretch = true;
    require(!a.same(b), "stretch still differs");
    b.stretch = a.stretch;
    // A NaN pelvis never reads as the same (either side, or both).
    LimbIk nan_pelvis = a;
    nan_pelvis.pelvis_z = std::nanf("");
    require(!nan_pelvis.same(a) && !a.same(nan_pelvis) && !nan_pelvis.same(nan_pelvis),
            "a NaN pelvis is never the same IK state");
}

void test_wire() {
    LimbIk ik;
    ik.limbs[1] = target({12.5f, -20.25f, 61.0f}, -37.4f);
    ik.limbs[3] = target({3.0f, -5.0f, 1.5f}, 119.96f);
    ik.pelvis_z = -16.04f;
    std::uint32_t key = 0;
    float v[3];
    require(!encode_ik_row(ik, 0, key, v), "a disabled limb sends nothing");
    require(encode_ik_row(ik, 1, key, v) && is_ik_key(key) && (key & 0xFFFFu) == kIkKey &&
                ((key >> 16) & 7u) == 1u && (key >> 19) == 826u && v[0] == 12.5f,
            "limb row layout");
    LimbIk back;
    require(decode_ik_row(key, v, back) && back.limbs[1].enabled &&
                std::abs(back.limbs[1].roll - -37.4f) < 1e-4f && back.limbs[1].target[1] == -20.25f,
            "limb row round trip");
    require(!decode_ik_row(key, v, back), "a repeated limb is rejected");
    require(encode_ik_row(ik, 3, key, v) && decode_ik_row(key, v, back) &&
                back.limbs[3].roll == 120.0f,
            "roll clamps to 120");
    require(encode_ik_row(ik, kIkPelvisPart, key, v) && v[0] == -16.0f &&
                decode_ik_row(key, v, back) && back.pelvis_z == -16.0f,
            "pelvis row rounds to 0.1 u");
    require(!decode_ik_row(key, v, back), "a repeated pelvis is rejected");
    LimbIk fresh;
    const float frac[3] = {-16.05f, 0, 0};
    require(!decode_ik_row(kIkKey | (kIkPelvisPart << 16), frac, fresh), "pelvis off the grid");
    const float zero[3] = {0, 0, 0};
    require(!decode_ik_row(kIkKey | (kIkPelvisPart << 16), zero, fresh), "zero pelvis");
    const float far[3] = {41, 0, 0};
    require(!decode_ik_row(kIkKey | (kIkPelvisPart << 16), far, fresh), "pelvis out of range");
    const float stray[3] = {-8, 1, 0};
    require(!decode_ik_row(kIkKey | (kIkPelvisPart << 16), stray, fresh), "stray pelvis value");
    require(!decode_ik_row(kIkKey | (5u << 16), v, fresh), "part 5 rejected");
    require(!decode_ik_row(kIkKey | (2401u << 19), v, fresh), "roll above 120 rejected");
    const float huge[3] = {5000, 0, 0};
    require(!decode_ik_row(kIkKey, huge, fresh), "target out of range");
    const float nan[3] = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    require(!decode_ik_row(kIkKey, nan, fresh), "NaN target");
    require(!is_ik_key(kIkKey | kBoneKeyBit) && !is_ik_key(kDetailKey), "key space");

    // A whole 512-row block: 300+ rows across six characters, IK and bones.
    static RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.abi = kWireAbi;
    block.header.sequence = 6;
    std::uint32_t n = 0;
    for (std::uint32_t uid = 1; uid <= 6; ++uid) {
        for (std::uint32_t part : {0u, 1u, 2u, 3u, kIkPelvisPart}) {
            LimbIk all;
            for (auto& limb : all.limbs)
                limb = target({float(uid), float(part), 30.0f}, float(part) * 10);
            all.pelvis_z = -8.0f;
            require(encode_ik_row(all, part, key, v), "encode every part");
            block.rows[n++] = RigWireRow{uid, key, {v[0], v[1], v[2]}};
        }
        for (int bone = 0; bone < 50; ++bone)
            block.rows[n++] = RigWireRow{uid, bone_key("b" + std::to_string(bone)),
                                         {float(bone % 90), 0, 0}};
    }
    require(n > 200 && n <= kWireMaxRows, "a block above 200 rows");
    block.header.count = n;
    PoseConfig config;
    require(decode(block, config) && config.rejected == 0 && config.entries.size() == 6,
            "every row decodes");
    for (std::uint32_t uid = 1; uid <= 6; ++uid) {
        const Pose* pose = config.find(uid);
        require(pose && pose->ik.pelvis_z == -8.0f && pose->ik.limbs[3].enabled &&
                    pose->ik.limbs[3].target[0] == float(uid) &&
                    std::abs(pose->ik.limbs[2].roll - 20.0f) < 1e-4f && pose->bones.size() == 49,
                "IK and bones on every character");
    }
    block.header.count = std::uint32_t(kWireMaxRows);
    require(decode(block, config), "a full 512-row block decodes");
    block.header.count = std::uint32_t(kWireMaxRows + 1);
    require(!decode(block, config), "513 rows rejected");
    // An IK-only pose is not empty (it survives decode).
    Pose only;
    only.ik.pelvis_z = 4.0f;
    require(!only.empty() && !only.edited() && only.ik.active(), "IK-only pose");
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

struct Installed {
    std::string slug;
    Skeleton bind, idle;
    bool has_idle = false;
    std::vector<BoneClass> classes;
    RigMap map;
    IkRig rig;
};

bool load(const dolly::vnmclip::ClipLibrary& library, const PresetEntry& entry, Installed& out) {
    std::vector<std::uint8_t> bytes;
    if (!library.read(std::string(entry.model) + "_c", bytes))
        return false;
    ModelResource model;
    std::string error;
    if (!load_model_resource(bytes.data(), bytes.size(), model, &error))
        return false;
    out.slug = entry.slug;
    out.bind = model.skeleton;
    out.classes = classify(out.bind);
    out.map = build_rig_map(out.bind, out.classes);
    out.rig = build_ik_rig(out.bind, out.map);
    out.has_idle = apply_preset(out.bind, preset_bones(entry), entry.count, out.idle) > 0;
    return true;
}

void audit_character(const Installed& c, const Skeleton& shown, const char* base, double& worst_reach,
                     double& worst_pin, double& worst_pop, std::size_t& solves) {
    const std::string tag = c.slug + " " + base;
    IkReport report;
    require(limb_report(shown, {}, c.rig, {}, 0.0f, report), tag + ": report");
    const auto fk_model = fk(shown, {});
    // Reach: every limb toward a point 6 u forward and 4 u up of its end.
    for (std::size_t limb = 0; limb < kLimbCount; ++limb) {
        if (!(report.mapped & (1u << limb)))
            continue;
        const LimbChain& chain = c.rig.limbs[limb];
        const Vec a = at_bone(fk_model, chain.upper);
        const double total = dist(at_bone(fk_model, chain.lower), a) +
                             dist(at_bone(fk_model, chain.end), at_bone(fk_model, chain.lower));
        const Vec end = of(report.fk_end[limb]);
        Vec want = end + Vec{6, 0, 4};
        if (dist(want, a) > 0.95 * total)
            want = a + unit(want - a) * (0.9 * total);
        LimbIk ik;
        ik.limbs[limb] = target(want);
        std::vector<Quat> deltas;
        Skeleton lifted;
        require(apply_limb_ik(shown, {}, c.rig, ik, deltas, lifted), tag + ": reach solves");
        const auto model = fk(lifted, deltas);
        require(finite_pose(model), tag + ": reach finite");
        const double error = dist(at_bone(model, chain.end), want);
        worst_reach = std::max(worst_reach, error);
        require(error < 1e-3, tag + ": limb " + std::to_string(limb) + " reach " +
                                  std::to_string(error));
        // Zero pop: on at its own end with its natural roll.
        LimbIk on;
        on.limbs[limb].enabled = true;
        std::memcpy(on.limbs[limb].target, report.fk_end[limb], sizeof(float) * 3);
        on.limbs[limb].roll = quantize_ik_roll(report.natural_roll[limb]);
        deltas.clear();
        require(apply_limb_ik(shown, {}, c.rig, on, deltas, lifted), tag + ": on solves");
        const auto still = fk(lifted, deltas);
        const double pop = dist(at_bone(still, chain.end), end);
        worst_pop = std::max(worst_pop, pop);
        require(pop < 1e-3, tag + ": zero pop " + std::to_string(pop));
        solves += 2;
    }
    // Pinned crouch: both ankles held while the pelvis drops 16 u.
    if ((report.mapped & 0xC) == 0xC && c.rig.pelvis >= 0) {
        LimbIk ik;
        for (std::size_t leg : {std::size_t(Limb::LegL), std::size_t(Limb::LegR)}) {
            ik.limbs[leg].enabled = true;
            std::memcpy(ik.limbs[leg].target, report.fk_end[leg], sizeof(float) * 3);
            ik.limbs[leg].roll = quantize_ik_roll(report.natural_roll[leg]);
        }
        ik.pelvis_z = -16.0f;
        std::vector<Quat> deltas;
        Skeleton lifted;
        require(apply_limb_ik(shown, {}, c.rig, ik, deltas, lifted), tag + ": crouch solves");
        const auto model = fk(lifted, deltas);
        require(finite_pose(model), tag + ": crouch finite");
        for (std::size_t leg : {std::size_t(Limb::LegL), std::size_t(Limb::LegR)}) {
            const double error = dist(at_bone(model, c.rig.limbs[leg].end), of(report.fk_end[leg]));
            worst_pin = std::max(worst_pin, error);
            require(error < 1e-3, tag + ": pinned ankle " + std::to_string(error));
        }
        ++solves;
    }
}

void test_installed() {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed IK checks.\n");
        return;
    }
    std::string error;
    const auto library = dolly::vnmclip::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    std::size_t count = 0;
    const PresetEntry* presets = idle_presets(count);
    require(count == 56, "56 bundled characters");
    std::size_t four = 0, legs = 0, solves = 0;
    double worst_reach = 0, worst_pin = 0, worst_pop = 0;
    std::string partial;
    for (std::size_t p = 0; p < count; ++p) {
        Installed c;
        require(load(*library, presets[p], c), std::string("load ") + presets[p].slug);
        const std::uint32_t mask = c.rig.mask();
        if (mask == 0xF)
            ++four;
        else
            partial += " " + c.slug + "(" + std::to_string(mask) + ")";
        if ((mask & 0xC) == 0xC)
            ++legs;
        audit_character(c, c.bind, "bind", worst_reach, worst_pin, worst_pop, solves);
        if (c.has_idle)
            audit_character(c, c.idle, "idle", worst_reach, worst_pin, worst_pop, solves);
        if (c.slug == "abrams" || c.slug == "haze" || c.slug == "baba")
            require(mask == 0xF, c.slug + ": all four limbs");
        // The Midboss has two arm sets and no legs: its upper arms map.
        if (c.slug == "midboss")
            require(mask == 0x3, "midboss: both upper arms");
    }
    std::printf("  installed: %zu characters, %zu with four limbs, %zu with both legs, %zu solves\n"
                "  worst reach %.2e u, pinned ankle %.2e u, zero pop %.2e u\n"
                "  partial:%s\n",
                count, four, legs, solves, worst_reach, worst_pin, worst_pop,
                partial.empty() ? " none" : partial.c_str());
    require(four >= 40, "most characters map four limbs");
}

int dump(const char* slug) {
    const auto pak = pak_path();
    std::string error;
    const auto library = dolly::vnmclip::ClipLibrary::open(pak, &error);
    if (!library) {
        std::fprintf(stderr, "open pak01: %s\n", error.c_str());
        return 2;
    }
    std::size_t count = 0;
    const PresetEntry* presets = idle_presets(count);
    for (std::size_t p = 0; p < count; ++p) {
        if (std::strcmp(presets[p].slug, slug) != 0)
            continue;
        Installed c;
        if (!load(*library, presets[p], c))
            return 2;
        const Skeleton& shown = c.has_idle ? c.idle : c.bind;
        IkReport report;
        if (!limb_report(shown, {}, c.rig, {}, 0.0f, report))
            return 2;
        std::printf("{\"slug\": \"%s\", \"base\": \"%s\", \"limbs\": [", slug,
                    c.has_idle ? "idle" : "bind");
        for (std::size_t limb = 0; limb < kLimbCount; ++limb)
            std::printf("%s{\"mapped\": %s, \"end\": [%.5f, %.5f, %.5f], \"roll\": %.2f}",
                        limb ? ", " : "", (report.mapped >> limb) & 1u ? "true" : "false",
                        report.fk_end[limb][0], report.fk_end[limb][1], report.fk_end[limb][2],
                        report.natural_roll[limb]);
        std::printf("]}\n");
        return 0;
    }
    std::fprintf(stderr, "unknown slug %s\n", slug);
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--dump") == 0)
        return dump(argv[2]);
    try {
        test_mapping();
        test_soft_reach();
        test_reach();
        test_clamp();
        test_stretch();
        test_roll_and_orientation();
        test_pinned_crouch();
        test_zero_pop();
        test_bake();
        test_wire();
        test_ik_same();
        test_installed();
    } catch (const std::exception& e) {
        std::cerr << "rig_ik_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("rig_ik_tests passed (%d checks)\n", gChecks);
    return 0;
}
