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
    int upper = -1;
    int lower = -1;
    int end = -1;
    int frame_bone = -1;
    Quat frame_bind{};
    float pole[3]{};
    float fallback[3]{};
    bool valid() const noexcept { return upper >= 0 && lower >= 0 && end >= 0; }
};

struct IkRig {
    std::array<LimbChain, kLimbCount> limbs{};
    int pelvis = -1;
    std::size_t bones = 0;
    std::uint32_t mask() const noexcept;
    bool fits(const Skeleton& skeleton) const noexcept {
        return bones != 0 && bones == skeleton.size();
    }
};
IkRig build_ik_rig(const Skeleton& bind, const RigMap& map);

struct IkReport {
    // Each limb's hand or ankle in model space as the FK pose places it,
    // after the pelvis offset and before the limb IK: where a limb that is
    // turned on starts its target.
    float fk_end[kLimbCount][3]{};
    float natural_roll[kLimbCount]{};
    float end[kLimbCount][3]{};
    // Solved (or FK) elbow/knee joint and unit pole bend direction in model space
    // for drawing the C5-6 viewport pole diamond + leader line and zero-pop
    // Roll -> Position promotion.
    float elbow[kLimbCount][3]{};
    float pole_dir[kLimbCount][3]{};
    float limb_length[kLimbCount]{};
    std::uint32_t mapped = 0;
    std::uint32_t solved = 0;
};

// Zero-pop promotion from legacy Roll mode to explicit Position pole vector:
// places the pole diamond at E + 0.45 * (l1 + l2) * pole_dir along the exact
// current bend plane (< 1e-5 rad drift).
void promote_roll_to_pole(const float elbow[3], const float pole_dir[3], float limb_length,
                          float out_pole[3]) noexcept;

// Zero-pop space conversion: converts a point authored in `from_frame` into
// `to_frame` while preserving the exact world-space coordinate:
//   p_world = from_frame * p_in; p_out = inv(to_frame) * p_world.
bool ik_space_convert_point(const BoneTransform& from_frame, const BoneTransform& to_frame,
                            const float in_pt[3], float out_pt[3]) noexcept;

float soft_reach(float distance, float upper, float lower, float hold = 0.0f) noexcept;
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

bool limb_report(const Skeleton& shown, const std::vector<Attachment>& attach,
                 const IkRig& rig, const std::vector<Quat>& deltas, float pelvis_z,
                 IkReport& report);

std::vector<BoneOverride> bake_limb(const Skeleton& skeleton, const IkRig& rig, Limb limb,
                                    const std::vector<Quat>& before,
                                    const std::vector<Quat>& after, const Pose& pose);

}
