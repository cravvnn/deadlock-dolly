#pragma once
// Limb IK for the Scene sandbox characters: analytic two-bone chains.
//
// Pure math over dolly_rig_pose.hpp: no Windows, no engine. The runtime runs
// it once per solve between the bone overrides and the model's bone
// constraints, so twist and helper bones, held weapons, fingers, cloth and
// the palette all follow the solved limbs like any other pose.
//
//   * The chains: L Arm, R Arm, L Leg, R Leg from the rig map (upper arm,
//     forearm, hand; thigh, calf, ankle), on every humanoid skeleton the
//     classifier maps, rider and extra-limb prefixes included.
//   * The pelvis offset: lifts or lowers the pelvis and everything under it
//     in model space before the limbs solve, so pinned feet stay planted and
//     the knees bend.
//   * The solve: law of cosines on the posed limb lengths, the target pulled
//     inside a soft reach band so a limb never snaps straight, flips or NaNs,
//     and the elbow or knee bent toward its natural side (from the bind
//     skeleton, turned with the posed torso or pelvis) plus a user roll. The
//     hand or ankle keeps its model-space orientation, so pinned feet stay
//     flat and a held weapon keeps its aim.
//   * Zero pop: the report carries each limb's FK end effector and the roll
//     that keeps its current bend side, so turning a limb on starts its target
//     exactly where the limb already is.
//   * Bake: the bone overrides that reproduce a solved limb in plain FK, so
//     turning IK off keeps the pose.
#include "dolly_rig_pose.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace dolly::rig {

struct LimbChain {
    int upper = -1;  // upper arm / thigh
    int lower = -1;  // forearm / calf
    int end = -1;    // hand / ankle
    // The upper bone's skeleton parent (clavicle, pelvis; -1 for the model
    // root) and its bind model rotation: the frame the natural bend side
    // turns with as the torso or pelvis is posed.
    int frame_bone = -1;
    Quat frame_bind{};
    // Natural bend side in bind model space (unit): elbows back and a little
    // out and down, knees forward, or the bind skeleton's own bend when its
    // limb is not straight. `fallback` takes over as the target lines up
    // with it (a leg kicked straight forward bends its knee up).
    float pole[3]{};
    float fallback[3]{};
    bool valid() const noexcept { return upper >= 0 && lower >= 0 && end >= 0; }
};

struct IkRig {
    std::array<LimbChain, kLimbCount> limbs{};
    int pelvis = -1;
    std::size_t bones = 0;
    // Bit per Limb that has a whole chain.
    std::uint32_t mask() const noexcept;
    bool fits(const Skeleton& skeleton) const noexcept {
        return bones != 0 && bones == skeleton.size();
    }
};
// Map the four chains of a bind skeleton once (at spawn). A chain needs its
// three bones in one parent line; a missing one leaves that limb invalid.
IkRig build_ik_rig(const Skeleton& bind, const RigMap& map);

struct IkReport {
    // Each limb's hand or ankle in model space as the FK pose places it,
    // after the pelvis offset and before the limb IK: where a limb that is
    // turned on starts its target.
    float fk_end[kLimbCount][3]{};
    // The roll that keeps each limb's current bend side (0 for a straight
    // limb), so turning it on does not swing the elbow or knee.
    float natural_roll[kLimbCount]{};
    // Each limb's end effector after the solve.
    float end[kLimbCount][3]{};
    // Bit per limb with a chain (fk_end valid), and per limb the IK moved.
    std::uint32_t mapped = 0;
    std::uint32_t solved = 0;
};

// The reach band: |shoulder -> target| pulled inside
// [max(|L1 - L2| + 1%, 3%) of L1 + L2, 0.999 (L1 + L2)], exact below 99% of
// full reach and easing smoothly (C1) into the 99.9% ceiling above it. `hold`
// is the limb's own FK reach: a limb the FK already holds straighter than 99%
// stays exact up to it (so turning IK on never bends a straight leg) and eases
// just past it instead; a limb folded tighter than the floor keeps its fold.
float soft_reach(float distance, float upper, float lower, float hold = 0.0f) noexcept;
// Allow stretch: how much a leg of natural length `total` lengthens to reach
// `distance` (1 inside the reach band, at most kIkStretchMax).
float stretch_factor(float distance, float total) noexcept;

// Pelvis offset and limb IK on top of `deltas` (one per bone of `shown`, or
// empty for none), solved through `attach` like the FK. On success `lifted`
// holds `shown` with the pelvis moved (the skeleton to run FK on from here),
// `deltas` the limbs' new rotations, and the call returns true. False, with
// both untouched, when nothing is active, the rig does not fit or the solve
// is invalid. `lifted` is a scratch reused across solves of one character.
bool apply_limb_ik(const Skeleton& shown, const std::vector<Attachment>& attach,
                   const IkRig& rig, const LimbIk& ik, std::vector<Quat>& deltas,
                   Skeleton& lifted, IkReport* report = nullptr);

// Model-space FK end effectors and natural rolls with nothing solved (the
// report apply_limb_ik would give with every limb off), for a character whose
// IK is idle. False for an invalid skeleton or rig.
bool limb_report(const Skeleton& shown, const std::vector<Attachment>& attach,
                 const IkRig& rig, const std::vector<Quat>& deltas, float pelvis_z,
                 IkReport& report);

// Bake one solved limb: the overrides of its upper, lower and end bones that
// make plain FK reproduce `after` (the deltas apply_limb_ik returned) given
// `before` (the deltas it was handed; empty = none) and the pose's own
// overrides on those bones. Empty for an invalid limb or size mismatch.
std::vector<BoneOverride> bake_limb(const Skeleton& skeleton, const IkRig& rig, Limb limb,
                                    const std::vector<Quat>& before,
                                    const std::vector<Quat>& after, const Pose& pose);

}  // namespace dolly::rig
