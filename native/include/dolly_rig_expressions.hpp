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
//     eyelids under it), the jaw, eyelid pivots (`lid_*`, `eyelid_*`), brows,
//     lip and mouth corners, cheeks, and on a full facial rig (Abrams,
//     McGinnis) the lips, squint, above-eye, forehead, nose, cheekbone and
//     chin bones plus the tongue chain (also Ivy's and Vyper's). Look at
//     camera aims both eyes from the posed head at a model-space target,
//     clamped to each hero's own eye limits (FaceCalibration) and faded back
//     to rest while the target is behind the head; the eyelids follow the
//     eyes' pitch; Head follow turns the head part of the way too. The
//     expression presets (Happy, Angry, ...) are recipes of facial action
//     channels that the manual face sliders add to.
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
inline constexpr std::uint32_t kFeatureJaw = 1u << 6;      // jaw open (deforming bone or jawOpen morph)
inline constexpr std::uint32_t kFeatureJawOpen = kFeatureJaw;
inline constexpr std::uint32_t kFeatureKrill = 1u << 7;
inline constexpr std::uint32_t kFeatureWings = 1u << 8;
inline constexpr std::uint32_t kFeatureTail = 1u << 9;
inline constexpr std::uint32_t kFeatureLips = 1u << 10;     // upper / lower lip bones
inline constexpr std::uint32_t kFeatureNose = 1u << 11;     // nose, nostrils, nasolabial
inline constexpr std::uint32_t kFeatureTongue = 1u << 12;   // a tongue chain
inline constexpr std::uint32_t kFeatureSquint = 1u << 13;   // squint bones or eyelids
inline constexpr std::uint32_t kFeatureJawSide = 1u << 14;  // jaw side-swing (deforming bone only)
inline constexpr std::uint32_t kFeatureHands = kFeatureHandL | kFeatureHandR;
inline constexpr std::uint32_t kFeatureFace = kFeatureEyes | kFeatureBlink | kFeatureSmile |
                                              kFeatureBrows | kFeatureJaw | kFeatureJawSide |
                                              kFeatureLips | kFeatureNose | kFeatureTongue |
                                              kFeatureSquint;
inline constexpr std::uint32_t kFeatureExtras = kFeatureKrill | kFeatureWings | kFeatureTail;

enum class Finger : std::uint8_t { Thumb = 0, Index, Middle, Ring, Pinky, Count };
inline constexpr std::size_t kFingerCount = std::size_t(Finger::Count);
inline constexpr std::size_t kMaxFingerJoints = 4;
inline constexpr std::size_t kMaxWingJoints = 4;
inline constexpr std::size_t kMaxWingRibs = 4;
inline constexpr std::size_t kMaxTailJoints = 24;
inline constexpr std::size_t kMaxTongueJoints = 6;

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
    LipUpper,   // lip_upper_mid / inner / outer, philtrum (+ its corners)
    LipLower,   // lip_lower_mid / inner / outer
    Squint,     // squint_inner / mid / outer
    AboveEye,   // aboveeye_inner / mid / outer
    Forehead,   // forehead_inner / mid / outer
    Nose,       // nose_corner, nostril, nosebridge, nose_upper / lower, nasolabial
    Cheekbone,  // cheekbone, cheekbone_outer, cheek_lower
    Chin,       // chin_upper / mid / lower, chin_corner
    Count
};
inline constexpr std::size_t kFacePartCount = std::size_t(FacePart::Count);
struct FaceBone {
    int bone = -1;
    FacePart part = FacePart::LidUpper;
    int tip = -1;  // eyelids: a child marking the lid edge (its elevation), else -1
    std::uint8_t zone = 0;  // across its feature: 0 mid / centre, 1 inner, 2 outer
};
// Per-hero eye, eyelid and jaw limits (degrees; the lid tracking is the
// share of the eye's pitch the eyelids follow looking up / down). Yaw "in"
// turns an eye toward the nose, "out" toward its own side.
struct FaceCalibration {
    float max_yaw_in = 24.0f;
    float max_yaw_out = 24.0f;
    float max_pitch_up = 16.0f;
    float max_pitch_down = 18.0f;
    float lid_track_up = 0.15f;
    float lid_track_down = 0.30f;
    float jaw_max_deg = 25.0f;
    // Whether this hero's skeleton actually weights vertices to its jaw / eye /
    // tongue bones (audited against pak01_dir.vpk m_remappingTable & MDAT
    // bone spheres). False prevents exposing dead sliders on anim-only bones.
    bool bone_jaw = true;
    bool bone_eyes = true;
    bool bone_tongue = true;
};
struct MouthProp {
    int bone = -1;
    // Share of the jaw opening this mouth prop follows (0 = upper lip, 1 = lower lip).
    float share = 0.5f;
};
struct FaceRig {
    int head = -1;
    int eyes[2]{-1, -1};  // [0] left, [1] right
    int jaw = -1;
    std::vector<FaceBone> bones;
    // tongue_0 .. tongue_N in parent order (tongue_end excluded; recorded separately).
    std::vector<int> tongue;
    int tongue_end = -1;
    // Head-parented mouth props (cig, cig_0, toothpick_0) that ride partway with the jaw.
    std::vector<MouthProp> mouth_props;
    FaceCalibration calibration;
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
    // The jaw opens through the model's jawOpen morph (dolly_rig_morphs.hpp:
    // Billy, Victor, Rem): the jaw bone keeps only Jaw side, so the mouth
    // never opens twice.
    bool morph_jaw = false;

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

// The part a face bone name maps to (exposed for tests): false for a name
// that is no expression bone (an eyeball, the jaw, a tongue joint, an ear).
// Eyelids need a side; a lid's "corner" and "main" bones are no part.
bool face_part_name(std::string_view name, FacePart& part) noexcept;

// The eye, eyelid and jaw limits of a hero model ("models/heroes_wip/lash/
// lash.vmdl", any case, slashes either way, with or without "_c"); the
// defaults for an unknown or empty path.
FaceCalibration face_calibration(std::string_view model_path) noexcept;

// Map `bind` (the model's bind skeleton) once at spawn. Only bones under the
// rig map's own hand / head count, so a rider's hands, a pet's eyes or a
// "jar_lid" never do. An invalid skeleton or a size mismatch maps nothing.
// `model_path` picks the hero's FaceCalibration; when `bone_deforms` is given
// (size == bind.size()), non-deforming jaw/eye/tongue bones are skipped.
ExpressionRig build_expression_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                                   const RigMap& map, std::string_view model_path = {},
                                   const std::vector<std::uint8_t>* bone_deforms = nullptr);
// One bit per rig::Detail the features drive.
std::uint32_t detail_mask(std::uint32_t features) noexcept;
// Whether the skeleton can show any expression preset: a facial feature
// beyond the eyes and the jaw (eyelids, lip corners, brows, lips or nose).
bool has_face_presets(std::uint32_t features) noexcept;
// Whether one preset has the bones it needs (None always does).
bool face_preset_supported(FacePreset preset, std::uint32_t features) noexcept;

// The facial action channels a pose asks for: the preset recipe times
// Strength plus the manual sliders, clamped. Per side [0] left, [1] right.
struct FaceChannels {
    float blink[2]{};   // 0..1 closes, below 0 opens wide
    float squint[2]{};  // lower lids and cheeks up (below 0: eyes wide)
    float smile[2]{};   // mouth corners up (below 0: down)
    float cheek[2]{};   // cheek raise on top of the smile's
    float brows[2]{};   // whole brow up (below 0: down and in)
    float tilt = 0;       // inner brows up, outer down (below 0: the reverse)
    float sneer = 0;      // nose, nostrils, nasolabial and outer upper lip up
    float pucker = 0;     // lips forward and in (below 0: corners stretched wide)
    float upper_lip = 0;  // upper lip up
    float lower_lip = 0;  // lower lip down (below 0: pushed up)
    float press = 0;      // lips pressed together
    float chin = 0;       // chin raised (the pout of a sad shrug)
    float forehead = 0;   // forehead up
    float jaw = 0;        // 0..1 open
    float jaw_side = 0;   // toward the character's left (below 0: right)
    float tongue = 0;     // 0..1 out and down
    // Any channel that shifts face bones (shape_skeleton) / turns them (apply_face).
    bool any_translation() const noexcept;
    bool any_rotation() const noexcept;
};
FaceChannels face_channels(const Pose& pose) noexcept;
// The face bones `pose` moves on `rig` (Freeze to pose keeps them live): one
// flag per FacePart, the jaw, the tongue and the eyes.
struct FaceLive {
    bool parts[kFacePartCount]{};
    bool jaw = false;
    bool tongue = false;
    bool eyes = false;
};
FaceLive face_live(const Pose& pose, const ExpressionRig& rig) noexcept;

// ----- Solving ---------------------------------------------------------------------

// The widest eye limits for Look at camera (each hero's FaceCalibration
// sits inside them), the limits of the eye angles with the manual Eye yaw /
// pitch on top, and Head follow's own limits (before its 0..60 % share). A
// target more than kLookFadeStart degrees off the face fades the aim back
// to rest, fully by kLookFadeEnd.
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
// `face_reference` (defaulting to `reference`) carries the head's posed frame
// for face controls even on an Idle pose whose head turns away from bind.
std::vector<Quat> character_deltas(const Skeleton& base, const RigMap& map,
                                   const ExpressionRig* rig, const Pose& pose,
                                   const LookTarget* look,
                                   const Skeleton* reference = nullptr,
                                   const Skeleton* face_reference = nullptr);

// ----- Kernels (exposed for tests) ---------------------------------------------------

// Unit direction the palm of `hand` faces in `model` (one transform per bone):
// the normal of the hand and its index and pinky (or ring) knuckles, signed by
// side. False when the knuckles are degenerate.
bool palm_normal(const std::vector<BoneTransform>& model, const HandRig& hand, int side,
                 float out[3]) noexcept;
// The face's forward and up in `model`, both unit and orthogonal. Up runs
// from the head's parent to the head when that agrees with the carried up
// (model +Z carried by `carry`, the head's posed frame, when given) within
// about 45 degrees; a forward-leaning or quadruped neck (Silver's wolf, Rat
// King, Vyper) keeps the carried up instead. With both eyes the frame is
// built square to the line between them, forward toward the eyes (or the
// carried model +X when the eyes do not sit in front of the head); without
// them forward is the carried model +X.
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
