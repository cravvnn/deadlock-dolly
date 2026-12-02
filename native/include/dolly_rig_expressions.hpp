#pragma once
// Hands, face and hero extras for riggable characters: the per-character
// auto-mapping and the layer they add to a pose.
//
// Every control here is a small integer in the pose (rig::Detail); this
// module finds the bones a skeleton actually offers for each one and turns
// the values into bone rotations (and, for Smile and Brows, small shifts of
// the face bones), so the Rig drawer only shows what a hero can do:
//
//   * Hands, per side: the finger chains `finger_<thumb|index|middle|ring|
//     pinky>_<n>_<L|R>` under the hand (also with a body prefix, Baba's
//     `baba_finger_*`; the third finger of a three-finger hand, Ivy's and
//     Vyper's `finger_extra_*`, takes the free outer slot; a finger with only
//     its `_meta` bone, Vindicta's index, is that one bone; troopers' three
//     fingers and the Guardian's one-joint fingers count). Curl turns each finger about the axis
//     that carries it toward the palm (the palm normal from the hand and its
//     index and pinky knuckles), Spread fans the fingers about the palm
//     normal, Thumb folds the thumb across the palm. The presets (Relax,
//     Fist, Grip, Point, Open) start the fingers from the bind hand.
//   * Face: the eyeballs (`eye_L`, `eye_0_L`, `eyeball_L`; the one without
//     eyelids under it), the jaw, eyelid pivots, brows, lip and mouth
//     corners and cheeks under the head. Look at camera aims both eyes from
//     the posed head at a model-space target, clamped to anatomical limits
//     and faded back to rest while the target is behind the head; Head
//     follow turns the head part of the way too.
//   * Extras: Krill's rider body on Mo & Krill (`rider_*`), Ivy's wings
//     (`wing_<n>_<L|R>` with their membrane ribs, `segment_*` children of a
//     wing joint) and a tail (`tail_<n>`, Calico's `cat_tail_<n>`). Wings
//     flap and fold in the posed chest frame: Flap strokes each wing up or
//     down about its hinge (the span's horizontal x the chest up), mostly at
//     the joints whose segment the stroke lifts; Fold sweeps the span back
//     along the back about the chest up; the ribs fan with the joint beside
//     them.
//
// Rotations use the pose convention of dolly_rig_pose.hpp: a delta turns a
// bone about the base skeleton's model axes carried by its posed parent. The
// anatomical axes (Krill, wings, tail) ride from an upright reference pose
// onto a clip's posed frame exactly like the quick controls (posed_carry).
// Nothing here touches Windows or the engine.
#include "dolly_rig_pose.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace dolly::rig {

// What a skeleton offers (one bit each; RigInfo::detail_features).
inline constexpr std::uint32_t kFeatureHandL = 1u << 0;
inline constexpr std::uint32_t kFeatureHandR = 1u << 1;
inline constexpr std::uint32_t kFeatureEyes = 1u << 2;   // Look at camera, eye angles
inline constexpr std::uint32_t kFeatureBlink = 1u << 3;
inline constexpr std::uint32_t kFeatureSmile = 1u << 4;
inline constexpr std::uint32_t kFeatureBrows = 1u << 5;
inline constexpr std::uint32_t kFeatureJaw = 1u << 6;
inline constexpr std::uint32_t kFeatureKrill = 1u << 7;
inline constexpr std::uint32_t kFeatureWings = 1u << 8;
inline constexpr std::uint32_t kFeatureTail = 1u << 9;
inline constexpr std::uint32_t kFeatureHands = kFeatureHandL | kFeatureHandR;
inline constexpr std::uint32_t kFeatureFace =
    kFeatureEyes | kFeatureBlink | kFeatureSmile | kFeatureBrows | kFeatureJaw;
inline constexpr std::uint32_t kFeatureExtras = kFeatureKrill | kFeatureWings | kFeatureTail;

enum class Finger : std::uint8_t { Thumb = 0, Index, Middle, Ring, Pinky, Count };
inline constexpr std::size_t kFingerCount = std::size_t(Finger::Count);
inline constexpr std::size_t kMaxFingerJoints = 4;
inline constexpr std::size_t kMaxWingJoints = 4;
inline constexpr std::size_t kMaxWingRibs = 4;
inline constexpr std::size_t kMaxTailJoints = 24;

struct FingerChain {
    int bones[kMaxFingerJoints]{-1, -1, -1, -1};
    int count = 0;
};
struct HandRig {
    int hand = -1;
    FingerChain fingers[kFingerCount];
    // A hand bone with two fingers besides the thumb that hold at least
    // three joints between them (so a palm and a curl to read).
    bool usable() const noexcept;
    // The innermost (index, else middle, else ring) and outermost (pinky,
    // else ring, else middle) finger bases, -1 when the hand has no two.
    int inner_knuckle() const noexcept;
    int outer_knuckle() const noexcept;
};

enum class FacePart : std::uint8_t {
    LidUpper = 0,
    LidLower,
    BrowInner,
    BrowMid,
    BrowOuter,
    CornerUpper,
    CornerLower,
    Cheek,
    Count
};
struct FaceBone {
    int bone = -1;
    FacePart part = FacePart::LidUpper;
    int tip = -1;  // eyelids: a child marking the lid edge (its elevation), else -1
};
struct FaceRig {
    int head = -1;
    int eyes[2]{-1, -1};  // [0] left, [1] right
    int jaw = -1;
    std::vector<FaceBone> bones;
};

struct KrillRig {
    int head = -1;
    std::vector<int> neck;
    std::vector<int> spine;
    int arm_upper[2]{-1, -1};
};

struct WingRig {
    int bones[2][kMaxWingJoints]{{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    int count[2]{};
    // The wing tip (the last joint's first child, Ivy's wing_end), -1 for none.
    int tip[2]{-1, -1};
    // Membrane ribs: a non-helper child of a wing joint beside the next joint
    // (Ivy's segment_a_0 / segment_b_0 under wing_1). Each follows that next
    // joint's own turn by its share (how closely it runs along the span).
    int ribs[2][kMaxWingRibs]{{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    int rib_joint[2][kMaxWingRibs]{};
    float rib_share[2][kMaxWingRibs]{};
    int rib_count[2]{};
};

struct ExpressionRig {
    HandRig hands[2];  // [0] left, [1] right
    FaceRig face;
    KrillRig krill;
    WingRig wings;
    std::vector<int> tail;  // tail_0 .. tail_N, the end bone excluded
    std::uint32_t features = 0;
    std::size_t bone_count = 0;

    bool fits(const Skeleton& skeleton) const noexcept { return bone_count == skeleton.size(); }
};

// The name rules (exposed for tests). A finger bone: "finger_index_1_L",
// "finger_thumb_0_R", the bare "index_1_L" or with one body prefix
// ("baba_finger_index_1_L"); `joint` is its number. "extra" (Ivy's and
// Vyper's third finger) reads as the outer finger (Pinky) with `extra` set,
// and "<name>_meta" as joint -1 (a hand keeps it only for a finger without
// numbered joints).
bool finger_name(std::string_view name, Finger& finger, int& joint, Side& side,
                 bool* extra = nullptr) noexcept;
// An eyeball: "eye_L", "eye_0_R", "eyeball_L" (no prefix, a side).
bool eye_name(std::string_view name, Side& side) noexcept;

// Map `bind` (the model's bind skeleton) once at spawn. Only bones under the
// rig map's own hand / head count, so a rider's hands, a pet's eyes or a
// "jar_lid" never do. An invalid skeleton or a size mismatch maps nothing.
ExpressionRig build_expression_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                                   const RigMap& map);
// One bit per rig::Detail the features drive.
std::uint32_t detail_mask(std::uint32_t features) noexcept;

// ----- Solving ---------------------------------------------------------------------

// Anatomical eye limits for Look at camera, the limits of the eye angles with
// the manual Eye yaw / pitch on top, and Head follow's own limits (before its
// 0..60 % share). A target more than kLookFadeStart degrees off the face
// fades the aim back to rest, fully by kLookFadeEnd.
inline constexpr float kEyeMaxYaw = 35.0f;
inline constexpr float kEyeMaxPitch = 25.0f;
inline constexpr float kEyeTotalYaw = 40.0f;
inline constexpr float kEyeTotalPitch = 30.0f;
inline constexpr float kHeadFollowMaxYaw = 70.0f;
inline constexpr float kHeadFollowMaxPitch = 40.0f;
inline constexpr float kLookFadeStart = 90.0f;
inline constexpr float kLookFadeEnd = 135.0f;

// A Look at camera target in the character's model space.
struct LookTarget {
    bool valid = false;
    float position[3]{};
};
// inv(root) * world; false for a degenerate root or a non-finite input.
bool look_target(const BoneTransform& root, const double world[3], LookTarget& out) noexcept;

// The skeleton the details pose: `base` with each preset hand's fingers back
// on the bind hand's locals and the face bones shifted by Smile and Brows.
// False (and `out` untouched) when nothing changes, so the caller keeps
// `base`. `bind` must share the skeleton (it may be `base` itself).
// `reference` is the upright pose a clip replaced, so Smile/Brows keep the
// head's posed forward axis even without eye bones.
bool shape_skeleton(const Skeleton& base, const Skeleton& bind, const ExpressionRig& rig,
                    const Pose& pose, Skeleton& out, const Skeleton* reference = nullptr);

// Every bone's delta for `pose` on `base`: the quick controls, then hands,
// face and extras, then the bone overrides, then the eyes (Look at camera
// and Head follow look from the posed head toward `look`; the manual eye
// angles compose on top). Without a fitting rig this is pose_deltas.
// `reference` is the upright pose a clip replaced (pose_deltas): the quick
// controls and the Krill, wing and tail axes ride from it onto `base`.
std::vector<Quat> character_deltas(const Skeleton& base, const RigMap& map,
                                   const ExpressionRig* rig, const Pose& pose,
                                   const LookTarget* look,
                                   const Skeleton* reference = nullptr);

// ----- Kernels (exposed for tests) ---------------------------------------------------

// Unit direction the palm of `hand` faces in `model` (one transform per bone):
// the normal of the hand and its index and pinky (or ring) knuckles, signed by
// side. False when the knuckles are degenerate.
bool palm_normal(const std::vector<BoneTransform>& model, const HandRig& hand, int side,
                 float out[3]) noexcept;
// The face's forward and up in `model`: up from the head's parent to the
// head, forward toward the eyes (without them model +X, carried by `carry`,
// the head's posed frame, when given), both unit.
bool head_frame(const std::vector<BoneTransform>& model, const Skeleton& skeleton,
                const FaceRig& face, float forward[3], float up[3],
                const Quat* carry = nullptr) noexcept;

struct EyeAim {
    float yaw = 0.0f;    // degrees, positive toward the character's left
    float pitch = 0.0f;  // degrees, positive up
    float weight = 1.0f; // 1 in front, fading to 0 behind the head
};
// The yaw and pitch of `direction` against `forward` / `up`, clamped to
// +/-max_yaw and +/-max_pitch, with the behind-the-head fade.
EyeAim aim_angles(const float direction[3], const float forward[3], const float up[3],
                  float max_yaw, float max_pitch) noexcept;
// The delta that turns `forward` by `yaw` about `up`, after `pitch` about
// the lateral axis (positive pitch looks up).
Quat aim_quat(const float forward[3], const float up[3], float yaw, float pitch) noexcept;

}  // namespace dolly::rig
