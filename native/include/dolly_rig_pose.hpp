#pragma once
// Riggable characters: the pure skeleton, pose and wire half.
//
// Nothing here touches Windows or the engine. The runtime
// (dolly_scene_sandbox_runtime_win.cpp) copies a live model skeleton into a
// `Skeleton`, and the left drawer and the editor wire build a `Pose`; both are
// combined here into the world-space bone matrices the engine skins with.
//
//   * Source 2 skeleton FK: bind-local CTransforms (position, quaternion,
//     uniform scale) concatenated parent-first, exactly like meshsystem
//     0x3A330 (build 6889), plus sparse per-bone rotation overrides.
//   * Hero bone classifier: Deadlock bone names -> body region and the
//     anatomical roles the quick-pose controls drive.
//   * Quick-pose controls (head, spine, arms, elbows, legs, knees) and their
//     clamped ranges.
//   * The DLYRIG01 wire block (editor -> native sparse overrides).
//   * Bundled hero / NPC idle poses (a base layer under the quick controls),
//     the posed-limb culling bounds and the viewport bone-dot hit tests.
//   * The viewport rotate rings: per-bone override frames, ring projection,
//     hit test and the screen-space Pitch / Yaw / Roll drag.
//
// Rotation convention. Model space is Source: +X forward, +Y left, +Z up (the
// hero bind poses face +X). A bone override (pitch, yaw, roll) in degrees is a
// rotation about the model +Y, +Z and +X axes (applied roll, then pitch, then
// yaw) around the bone's own pivot. The axes are the bind-pose model axes as
// carried by the bone's posed parent, so an elbow bend follows a raised arm.
// Positive pitch leans forward, positive yaw turns left.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dolly::rig {

inline constexpr std::size_t kMaxBones = 1024;
inline constexpr std::size_t kMaxBoneName = 63;
inline constexpr float kBoneAngleLimit = 180.0f;

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

// Engine CTransform layout: position[3], uniform scale, quaternion (x, y, z, w).
struct BoneTransform {
    float position[3]{};
    float scale = 1;
    Quat rotation{};
};
static_assert(sizeof(BoneTransform) == 32, "CTransform is 32 bytes");

// Source matrix3x4_t: columns 0..2 are the scaled forward/left/up axes and
// column 3 the translation (the layout meshsystem writes per bone at obj+0xF8).
struct Matrix3x4 {
    float m[3][4]{};
};
static_assert(sizeof(Matrix3x4) == 48, "matrix3x4_t is 48 bytes");

struct Skeleton {
    std::vector<std::string> names;
    std::vector<std::int16_t> parents;
    std::vector<BoneTransform> bind_local;

    std::size_t size() const noexcept { return names.size(); }
};

// Parents strictly precede children (the engine's single pass assumes it),
// every parent is -1 or in range, the arrays agree, names are bounded and
// unique-enough to key, and every bind value is finite with a non-degenerate
// quaternion and a positive scale.
bool valid_skeleton(const Skeleton& skeleton) noexcept;

// ----- Bone classification -------------------------------------------------

enum class Region : std::uint8_t {
    Head = 0,
    Torso,
    LeftArm,
    RightArm,
    LeftLeg,
    RightLeg,
    // Character-specific optional appendages: wings and their membrane ribs,
    // tails, hair, capes and coat flaps, weapons, bags and props, and
    // companion bodies (Krill's rider, Calico's cat, Pocket's frog, Baba's
    // pigeon). Every real bone that hangs off the torso or the root and is not
    // the torso itself lands here.
    Extras,
    // Engine helpers only: IK targets, offsets, tips, attachments, cloth.
    Other,
    Count
};
inline constexpr const char* kRegionLabels[] = {"Head",     "Torso",     "Left arm", "Right arm",
                                                "Left leg", "Right leg", "Extras",   "Other"};
static_assert(sizeof(kRegionLabels) / sizeof(kRegionLabels[0]) == std::size_t(Region::Count),
              "One label per region");

enum class Side : std::uint8_t { Center = 0, Left, Right };

// Anatomical roles the quick controls drive. Only the core chain bones get a
// role; twist, helper, IK, cloth and accessory bones stay `None`.
enum class Role : std::uint8_t {
    None = 0,
    Pelvis,
    Spine,
    Neck,
    Head,
    Clavicle,
    ArmUpper,
    ArmLower,
    Hand,
    LegUpper,
    LegLower,
    Ankle,
    Ball,
    Count
};

struct BoneClass {
    Region region = Region::Other;
    Side side = Side::Center;
    Role role = Role::None;
    // Chain order inside a role (spine_0 = 0, spine_3 = 3, neck_0 = 0).
    int chain = 0;
    // Engine helper bones (IK targets, offsets, attachments, fx, cloth): kept
    // out of the deep-tier list by default.
    bool helper = false;
    // Which body a role bone belongs to. 0: the character's own chain
    // ("arm_upper_L"); 1: a rider body prefix that is the character's only or
    // main chain ("baba_arm_upper_L", the Midboss' "up_arm_upper_L"); 2: an
    // extra limb set ("lo_arm_upper_L", "mid_hand_R"). The rig map prefers the
    // lowest rank, and the "All" bone view shows ranks 0 and 1 only.
    std::uint8_t rank = 0;
};

// Classify one bone from its own name only.
BoneClass classify_name(std::string_view name) noexcept;
// Classify a whole skeleton: names first, then every unclassified bone takes
// its parent's region and side (hair under the head is Head, a knee plate under
// the left leg is Left leg). Returns one entry per bone.
std::vector<BoneClass> classify(const Skeleton& skeleton);
// What a viewport modal Move (G) on a picked bone drives: 0..3 the rig::Limb
// whose chain the bone belongs to (upper arm, forearm, hand / thigh, calf,
// ankle, ball, sided), kBoneMovePelvis for the pelvis or the root_motion bone,
// or kBoneMoveNone (head, spine, neck, fingers, helpers: Rotate only).
inline constexpr int kBoneMoveNone = -1;
inline constexpr int kBoneMovePelvis = 4;
int bone_move_target(const BoneClass& cls, std::string_view name) noexcept;

// ----- Quick controls --------------------------------------------------------

enum class Control : std::uint8_t {
    HeadPitch = 0,
    HeadYaw,
    SpineBend,
    SpineTwist,
    ArmRaiseL,
    ArmSwingL,
    ArmRaiseR,
    ArmSwingR,
    ElbowL,
    ElbowR,
    LegStrideL,
    LegStrideR,
    KneeL,
    KneeR,
    HeadRoll,
    SpineLean,
    Count
};
inline constexpr std::size_t kControlCount = std::size_t(Control::Count);

struct ControlInfo {
    const char* id;     // JSON / wire name, stable
    const char* label;  // drawer label
    float min_deg;
    float max_deg;
};
const ControlInfo& control_info(Control control) noexcept;
float clamp_control(Control control, float degrees) noexcept;

// The bones a skeleton offers each role (sorted by chain order).
struct RigMap {
    std::vector<int> spine;   // pelvis excluded
    std::vector<int> neck;
    int pelvis = -1;
    int head = -1;
    int clavicle[2]{-1, -1};  // [0] left, [1] right
    int arm_upper[2]{-1, -1};
    int arm_lower[2]{-1, -1};
    int hand[2]{-1, -1};
    int leg_upper[2]{-1, -1};
    int leg_lower[2]{-1, -1};
    int ankle[2]{-1, -1};
    int ball[2]{-1, -1};

    // A character needs at least a head or spine and one limb to pose.
    bool riggable() const noexcept;
};
RigMap build_rig_map(const Skeleton& skeleton, const std::vector<BoneClass>& classes);
// Bit per Control the map can drive (head controls need a head or neck, arm
// controls an upper arm, elbows a lower arm, and so on).
std::uint32_t control_mask(const RigMap& map) noexcept;

// ----- Pose ------------------------------------------------------------------

struct BoneAngles {
    float pitch = 0, yaw = 0, roll = 0;
    bool zero() const noexcept { return pitch == 0 && yaw == 0 && roll == 0; }
};

// FNV-1a over the ASCII-lowercased bone name, with bit 31 set. Quick controls
// use the plain ids 0..kControlCount-1, so the two key spaces never overlap.
std::uint32_t bone_key(std::string_view name) noexcept;
inline constexpr std::uint32_t kBoneKeyBit = 0x80000000u;
constexpr bool is_bone_key(std::uint32_t key) noexcept { return (key & kBoneKeyBit) != 0; }

struct BoneOverride {
    std::uint32_t key = 0;
    BoneAngles angles{};
};

// The Rig drawer's Posed | Bind mode. Posed (wire id 1, saved "idle") shows
// the character's active pose: the bundled stand idle base (the bind skeleton
// on a model without one), any clip, the quick controls, bone overrides,
// Root, limb IK, hands / face / extras and cloth. Bind (wire id 0, saved
// "bind" or nothing) previews the raw rest rig with none of those applied,
// without touching them: switching back to Posed shows everything again.
enum class Preset : std::uint8_t { Bind = 0, Idle = 1, Count };
using PoseMode = Preset;
inline constexpr Preset kPosed = Preset::Idle;

// The animator-owned Root: a rig-local offset of the whole skeleton on top of
// the object's world transform (translation in model units at scale 1, then
// Pitch / Yaw / Roll degrees about the character origin). Game clips never
// drive it; it is keyed on the Anim timeline with the other pose layers.
inline constexpr float kRootPositionLimit = 2048.0f;  // |x|, |y|, |z|
inline constexpr float kRootAngleLimit = 180.0f;      // |pitch|, |yaw|, |roll|

// The animation clip a character plays (dolly_vnmclip.hpp) under its quick
// controls and bone overrides. `id` is vnmclip::clip_id of the lowercase clip
// path (0: no clip). A playing clip advances from `time` with the session
// clock at `speed`; a paused one holds exactly `time`.
inline constexpr float kClipSpeedMin = 0.25f;
inline constexpr float kClipSpeedMax = 2.0f;
inline constexpr float kClipMaxTime = 3600.0f;
struct ClipRef {
    std::uint32_t id = 0;
    float time = 0.0f;   // seconds, [0, kClipMaxTime]
    float speed = 1.0f;  // [kClipSpeedMin, kClipSpeedMax], 0.01 steps on the wire
    bool loop = true;
    bool in_place = true;  // drop the root motion's horizontal travel
    bool paused = false;   // hold `time` (scrubbing) instead of advancing

    bool active() const noexcept { return id != 0; }
    bool same(const ClipRef& other) const noexcept {
        return id == other.id && time == other.time && speed == other.speed &&
               loop == other.loop && in_place == other.in_place && paused == other.paused;
    }
};

// Secondary motion (dolly_rig_cloth.hpp): coat, hair and chain drape run
// after FK and the bone constraints. On by default for every character that
// has secondary chains; `freeze` holds the drape the character shows. The
// four amounts are 0..1 (gravity and wind 0..2), carried in 0.01 steps.
inline constexpr float kClothStiffness = 0.45f;
inline constexpr float kClothDamping = 0.65f;
inline constexpr float kClothGravity = 0.55f;
inline constexpr float kClothWind = 0.50f;
inline constexpr float kClothStrengthMax = 2.0f;  // gravity and wind
struct ClothSettings {
    bool enabled = true;
    bool freeze = false;
    // Anatomical tails (rig::ClothKind::Tail) join the simulation, muscle-
    // stiff and damped; off keeps them exactly on the pose (Extras -> Tail,
    // the clip).
    bool tails = false;
    float stiffness = kClothStiffness;  // [0, 1]
    float damping = kClothDamping;      // [0, 1]
    float gravity = kClothGravity;      // [0, kClothStrengthMax]
    float wind = kClothWind;            // [0, kClothStrengthMax]

    bool is_default() const noexcept {
        return enabled && !freeze && !tails && stiffness == kClothStiffness &&
               damping == kClothDamping && gravity == kClothGravity && wind == kClothWind;
    }
    bool same(const ClothSettings& other) const noexcept {
        return enabled == other.enabled && freeze == other.freeze && tails == other.tails &&
               stiffness == other.stiffness && damping == other.damping &&
               gravity == other.gravity && wind == other.wind;
    }
};
// Clamp every amount to its range and its 0.01 step; false for a non-finite one.
bool normalize_cloth(ClothSettings& settings) noexcept;

// ----- Hands, face and hero extras -------------------------------------------------
// Thirty-two small integer controls in four groups of eight (dolly_rig_
// expressions.hpp maps them onto each skeleton). Every default is 0, so a
// character that never touched them carries nothing on the wire or in JSON.
// The first three groups keep their order and ranges; the fourth only adds.
//   Hands    (group 0): per side a preset id (HandPreset), Curl, Spread, Thumb (%).
//   Face     (group 1): Look at camera (0/1), Head follow (%), Eye yaw / pitch
//                       (degrees), Blink, Smile, Brows, Jaw (%).
//   Extras   (group 2): Krill head yaw / pitch (degrees), Krill arms, Krill bend,
//                       Wing flap, Wing fold, Tail curl, Tail sway (%).
//   FaceExpr (group 3): an expression preset id (FacePreset) and its Strength,
//                       Squint, Sneer, Pucker, Brow tilt, Jaw side, Tongue (%).
//   FaceLR   (group 4): left-minus-right Blink / Smile / Brows / Squint deltas,
//                       Cheek L / R, Upper lip (below 0: press) and Lower lip
//                       (below 0: chin raise) (%). Driven by Face Capture.
enum class Detail : std::uint8_t {
    HandPresetL = 0,
    HandCurlL,
    HandSpreadL,
    HandThumbL,
    HandPresetR,
    HandCurlR,
    HandSpreadR,
    HandThumbR,
    LookAt,
    HeadFollow,
    EyeYaw,
    EyePitch,
    Blink,
    Smile,
    Brows,
    Jaw,
    KrillYaw,
    KrillPitch,
    KrillArms,
    KrillBend,
    WingFlap,
    WingFold,
    TailCurl,
    TailSway,
    FacePreset,
    ExprStrength,
    Squint,
    Sneer,
    MouthPucker,
    BrowTilt,
    JawSide,
    Tongue,
    BlinkDelta,
    SmileDelta,
    BrowsDelta,
    SquintDelta,
    CheekL,
    CheekR,
    UpperLip,
    LowerLip,
    Count
};
inline constexpr std::size_t kDetailCount = std::size_t(Detail::Count);
inline constexpr std::size_t kDetailGroupSize = 8;
inline constexpr std::size_t kDetailGroups = kDetailCount / kDetailGroupSize;
static_assert(kDetailGroups * kDetailGroupSize == kDetailCount, "Five groups of eight");
// detail_mask holds one bit per drawer detail (groups 0..3); the FaceLR group
// is capture-driven and has no drawer sliders.
inline constexpr std::size_t kDrawerDetailCount = std::size_t(Detail::BlinkDelta);
static_assert(kDrawerDetailCount == 32, "detail_mask holds one bit per drawer detail");
enum class DetailGroup : std::uint8_t { Hands = 0, Face, Extras, FaceExpr, FaceLR };

// One-click hand shapes. A preset starts the fingers from the bind (open)
// hand, so it reads the same on Idle, Bind or a clip; with None the sliders
// nudge whatever the base pose holds. Point keeps the index finger straight.
enum class HandPreset : std::uint8_t { None = 0, Relax, Fist, Grip, Point, Open, Count };
inline constexpr const char* kHandPresetLabels[] = {"", "Relax", "Fist", "Grip", "Point", "Open"};
struct HandShape {
    std::int8_t curl, spread, thumb;
};
// The slider values a preset click sets (None: all zero).
HandShape hand_preset_shape(HandPreset preset) noexcept;

// One-click facial expressions (FaceExpr group). A preset is a recipe of
// facial action channels scaled by Strength (%); the manual face sliders add
// on top of it. Wire ids are stable: never reorder.
enum class FacePreset : std::uint8_t {
    None = 0,
    Happy,
    Angry,
    Sad,
    Surprised,
    Smirk,
    Focused,
    Shout,
    Wink,
    Count
};
inline constexpr const char* kFacePresetLabels[] = {"",      "Happy",   "Angry", "Sad", "Surprised",
                                                    "Smirk", "Focused", "Shout", "Wink"};
inline constexpr const char* kFacePresetIds[] = {"none",  "happy",   "angry", "sad", "surprised",
                                                 "smirk", "focused", "shout", "wink"};
static_assert(sizeof(kFacePresetLabels) / sizeof(kFacePresetLabels[0]) ==
                  std::size_t(FacePreset::Count),
              "One label per face preset");
static_assert(sizeof(kFacePresetIds) / sizeof(kFacePresetIds[0]) ==
                  std::size_t(FacePreset::Count),
              "One id per face preset");

struct DetailInfo {
    const char* id;     // JSON / wire name, stable
    const char* label;  // drawer label
    int min;
    int max;
    bool degrees;  // else percent (LookAt and the presets are ids)
};
const DetailInfo& detail_info(Detail detail) noexcept;
int clamp_detail(Detail detail, float value) noexcept;
// The detail of one side's hand control (0 preset, 1 curl, 2 spread, 3 thumb).
constexpr Detail hand_detail(int side, int which) noexcept {
    return Detail(std::uint8_t(side * 4 + which));
}

// ----- Limb IK -----------------------------------------------------------------
// Up to four analytic two-bone chains per character (dolly_rig_ik.hpp): each
// enabled limb pulls its hand or ankle to a target in the character's model
// space (+X forward, +Y left, +Z up, Source units at scale 1), bending its
// elbow or knee toward the limb's natural side turned by `roll` degrees.
// `pelvis_z` lifts or lowers the pelvis (and everything under it) before the
// limbs solve, so pinned feet stay planted while the knees bend.
enum class Limb : std::uint8_t { ArmL = 0, ArmR, LegL, LegR, Count };
inline constexpr std::size_t kLimbCount = std::size_t(Limb::Count);
inline constexpr const char* kLimbLabels[kLimbCount] = {"L Arm", "R Arm", "L Leg", "R Leg"};
inline constexpr float kIkRollMax = 120.0f;       // degrees, 0.1 steps on the wire
inline constexpr float kPelvisMax = 40.0f;        // units, 0.1 steps
inline constexpr float kIkTargetLimit = 4096.0f;  // |model coordinate|
// Leg reach: Limit holds a leg at a soft kIkSoftReach of its natural length
// (upper + lower); Stretch (LimbIk::stretch) lengthens the thigh and shin
// together, up to kIkStretchMax, to stay locked on a distant target.
inline constexpr float kIkSoftReach = 0.996f;
inline constexpr float kIkStretchMax = 1.35f;
// How closely two IK values must agree to count as the same edit: the wire
// carries targets at 1e-4 and roll / pelvis at 0.1, so a float round trip
// through Python never drifts past this.
inline constexpr float kIkSameTolerance = 1e-3f;
// A target coordinate as the wire carries it: clamped to kIkTargetLimit and
// rounded to 4 decimals, exactly as rig_pose._ik_target (round(v, 4)) does,
// so the drawer's pending edit matches what Python publishes back.
inline float quantize_ik_target(float units) noexcept {
    if (!std::isfinite(units))
        return 0.0f;
    const float clamped = std::clamp(units, -kIkTargetLimit, kIkTargetLimit);
    const float rounded = float(double(std::llround(double(clamped) * 10000.0)) / 10000.0);
    return rounded + 0.0f;  // -0.0 -> +0.0
}
struct LimbTarget {
    bool enabled = false;
    float target[3]{};
    float roll = 0.0f;
    // Two disabled limbs are the same whatever stale values they keep.
    bool same(const LimbTarget& other) const noexcept {
        if (enabled != other.enabled)
            return false;
        if (!enabled)
            return true;
        return std::abs(roll - other.roll) <= kIkSameTolerance &&
               std::abs(target[0] - other.target[0]) <= kIkSameTolerance &&
               std::abs(target[1] - other.target[1]) <= kIkSameTolerance &&
               std::abs(target[2] - other.target[2]) <= kIkSameTolerance;
    }
};
struct LimbIk {
    std::array<LimbTarget, kLimbCount> limbs{};
    float pelvis_z = 0.0f;
    bool stretch = false;  // legs: Allow stretch (true) or Lock to limit
    // Any enabled limb or a pelvis offset.
    bool active() const noexcept;
    bool any_limb() const noexcept;
    bool same(const LimbIk& other) const noexcept;
};
// The roll and pelvis values the wire carries: clamped and rounded to 0.1.
float quantize_ik_roll(float degrees) noexcept;
float quantize_pelvis(float units) noexcept;

// ----- Appearance -------------------------------------------------------------------
// Bodygroups: the model's mesh group mask (bit i shows m_meshGroups[i]). Only a
// mask the user picked travels; `active` false keeps the model's own default
// (m_nDefaultMeshGroupMask), so a mask of 0 (everything hidden) stays distinct
// from "default".
struct MeshGroupMask {
    bool active = false;
    std::uint64_t mask = 0;
    bool same(const MeshGroupMask& other) const noexcept {
        return active == other.active && (!active || mask == other.mask);
    }
};
// Bone-parented props: where a placed prop rides on a live character. The
// points resolve through each skeleton's rig map (hand_R / hand_L / head /
// pelvis / the top spine bone), so one table serves every hero.
enum class AttachPoint : std::uint8_t { HandR = 0, HandL, Head, Pelvis, Chest, Count };
inline constexpr std::size_t kAttachPointCount = std::size_t(AttachPoint::Count);
inline constexpr const char* kAttachPointIds[kAttachPointCount] = {"hand_R", "hand_L", "head",
                                                                   "pelvis", "chest"};
// Besides the five quick sockets a prop can ride on any bone of the parent's
// skeleton: `bone` is that bone's key (bone_key(name), bit 31 set) and
// `point` is then unused (HandR). 0 keeps the socket.
struct PropAttach {
    std::uint32_t parent = 0;  // the character's uid; 0 is a free prop
    AttachPoint point = AttachPoint::HandR;
    std::uint32_t bone = 0;    // any-bone key; 0 rides on `point`
    bool active() const noexcept { return parent != 0; }
    bool on_bone() const noexcept { return parent != 0 && bone != 0; }
    bool same(const PropAttach& other) const noexcept {
        return parent == other.parent &&
               (!parent || (bone == other.bone && (bone || point == other.point)));
    }
};

// Where Look at aims the eyes and head (DLYRIG01 rows kLookTargetKey /
// kLookPointKey): the viewport camera (the default, every older block), a
// placed object by uid, or a world point.
enum class LookMode : std::uint8_t { Camera = 0, Object = 1, Point = 2 };
inline constexpr std::uint32_t kLookModes = 3;
struct LookAim {
    LookMode mode = LookMode::Camera;
    std::uint32_t uid = 0; // LookMode::Object
    float point[3]{};      // LookMode::Point, world units
    bool active() const noexcept { return mode != LookMode::Camera; }
    bool same(const LookAim& other) const noexcept {
        return mode == other.mode && (mode != LookMode::Object || uid == other.uid) &&
               (mode != LookMode::Point ||
                (point[0] == other.point[0] && point[1] == other.point[1] &&
                 point[2] == other.point[2]));
    }
};

struct Pose {
    std::array<float, kControlCount> controls{};
    std::vector<BoneOverride> bones;
    Preset preset = Preset::Bind;
    ClipRef clip{};
    ClothSettings cloth{};
    // Hands, face and extras: integers in their detail_info ranges.
    std::array<std::int8_t, kDetailCount> details{};
    // Limb IK and the pelvis offset (solved after the bone overrides).
    LimbIk ik{};
    // Bodygroups (a character) and the bone a placed prop rides on (a prop).
    MeshGroupMask mesh{};
    PropAttach attach{};
    // Look at target (the camera unless the character picked another).
    LookAim look_aim{};
    // The animator's Root (rig_pose.hpp kRootPositionLimit / kRootAngleLimit).
    std::array<float, 3> root_pos{};  // x, y, z model units
    std::array<float, 3> root_rot{};  // pitch, yaw, roll degrees

    // A non-zero Root offset or turn.
    bool root_active() const noexcept;
    // Bind mode: the raw rest rig is previewed (nothing below is applied).
    bool bind_preview() const noexcept { return preset == Preset::Bind; }

    // No controls, no overrides, no details, no IK, no clip, default cloth, the
    // default bodygroups, no attachment, the camera look target and the bind
    // base.
    bool empty() const noexcept;
    // Any quick control, detail, bone override or Root (the mode is not an edit).
    bool edited() const noexcept;
    bool details_default() const noexcept;
    bool group_default(DetailGroup group) const noexcept;
    int detail(Detail d) const noexcept { return details[std::size_t(d)]; }
    bool set_detail(Detail d, float value) noexcept;
    bool looking() const noexcept { return details[std::size_t(Detail::LookAt)] != 0; }
    const BoneAngles* find(std::uint32_t key) const noexcept;
    // Insert, replace or (all-zero) erase one override; angles are clamped to
    // +/-kBoneAngleLimit and non-finite values are rejected.
    bool set_bone(std::uint32_t key, BoneAngles angles);
    bool set_control(Control control, float degrees) noexcept;
};

// Every bone's model-space rotation delta for `pose`: the quick controls
// distributed over the rig map, then the deep per-bone overrides.
//
// The quick controls turn about anatomical axes (forward, left, up) that are
// the model axes on an upright `reference` pose. `reference` is that upright
// pose of the same skeleton (the bind or idle base a clip replaced): each
// control's axes ride from it onto `skeleton`'s posed frame of the bone's
// parent, so Arm raise still lifts toward the head and Head yaw still turns
// about the neck while a clip pitches, dives or rolls the body. Null (or
// `skeleton` itself) keeps the model axes exactly: the upright Bind / Idle.
std::vector<Quat> pose_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose,
                              const Skeleton* reference = nullptr);
// The two layers of pose_deltas on their own, so other layers (hands, face,
// extras) can sit between them: the quick controls, then the overrides.
std::vector<Quat> quick_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose,
                               const Skeleton* reference = nullptr);
// Per bone, the rotation that carries `reference`'s model frame of the bone's
// parent onto `skeleton`'s (identity at a root, or for every bone when
// `reference` is null, `skeleton` itself or does not fit). Rotating a fixed
// anatomical axis by it gives that axis in the posed frame.
std::vector<Quat> posed_carry(const Skeleton& skeleton, const Skeleton* reference);
void apply_overrides(const Skeleton& skeleton, const Pose& pose, std::vector<Quat>& deltas);

// An accessory re-parented onto its carrier for FK: `offset` is its rest
// transform in the carrier's frame, taken from the idle pose itself
// (inv(idleModel[carrier]) * idleModel[bone]), so with no edits the idle pose is
// reproduced exactly and a posed hand carries its weapon.
struct Attachment {
    int bone = -1;
    int carrier = -1;
    BoneTransform offset{};
};

// Model-space FK. `deltas` may be empty (bind pose) or one per bone. Returns
// false for an invalid skeleton or a size mismatch; `out` is then untouched.
bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 std::vector<BoneTransform>& out);
// The same FK with each attached accessory carried by its carrier:
// posed[bone] = posed[carrier] * offset, with the accessory's own delta about
// the carrier's rest axes (exactly how a child takes its delta). Its children
// follow it. Invalid attachments fail like an invalid skeleton.
bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, std::vector<BoneTransform>& out);
// The same solve with everything it computes: `posed` as above, `base` the
// skeleton's own pose with no deltas (the frame each delta turns about) and
// `parents` every bone's FK parent (its carrier when attached).
struct ModelSolve {
    std::vector<BoneTransform> posed;
    std::vector<BoneTransform> base;
    std::vector<int> parents;
};
bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, ModelSolve& out);
// World-space bone matrices: root * model[i], with the engine's uniform-scale
// CTransform concatenation and matrix layout. `out` must hold size() entries.
bool solve_world(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const BoneTransform& root, Matrix3x4* out, std::size_t out_count);
bool solve_world(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, const BoneTransform& root,
                 Matrix3x4* out, std::size_t out_count);

// ----- Freeze to pose -------------------------------------------------------------
// The bone overrides that reproduce `target` (one bone-local rotation per bone,
// e.g. a sampled clip frame with the pose layered on top) on `base` through
// pose_deltas and the FK solve: delta = bindParent * target * inv(baseLocal) *
// inv(bindParent), as pitch, yaw and roll. Rotations only (an override cannot
// move a bone). At most `cap` bones whose delta exceeds `min_deg`, ranked by
// tier (anatomical role bones, then other non-helpers, then helpers) and by
// angle, so the silhouette survives the cap; bones flagged in `skip` (carried
// accessories) never take a row. Sorted by key; empty for a size mismatch.
inline constexpr std::size_t kFreezeCap = 64;
inline constexpr float kFreezeMinDeg = 0.5f;
std::vector<BoneOverride> freeze_overrides(const Skeleton& base,
                                           const std::vector<BoneClass>& classes,
                                           const std::vector<Quat>& target_local,
                                           const std::vector<char>& skip,
                                           std::size_t cap = kFreezeCap,
                                           float min_deg = kFreezeMinDeg);
// Pitch, yaw and roll (degrees) whose angles_quat is `q` (up to sign).
BoneAngles quat_angles(const Quat& q) noexcept;
// Bone-local rotations of model-space transforms under `parents`.
void local_rotations(const std::vector<std::int16_t>& parents,
                     const std::vector<BoneTransform>& model, std::vector<Quat>& out);

// ----- Idle pose presets ---------------------------------------------------------
// One bone of a bundled preset: its absolute bone-local transform (the first
// frame of the hero's stand idle clip), keyed like a bone override.
struct PresetBone {
    std::uint32_t key;
    float rotation[4];  // x, y, z, w
    float position[3];  // Source units, parent space
};
// One held accessory of a bundled preset: a bone the skeleton hangs off the
// root (a weapon under root_motion / weaponPivot, an umbrella, a bag) that the
// idle puts in a hand, and the bone that carries it (hand_R, hand_L, pelvis).
// Derived offline from each model's skeleton and idle pose
// (tools/rig_presets.py attach).
struct PresetAttach {
    std::uint32_t bone;     // accessory, keyed like a bone override
    std::uint32_t carrier;  // carrying bone
};
struct PresetEntry {
    const char* model;  // lowercase "models/.../x.vmdl"
    const char* slug;
    std::uint32_t first;
    std::uint32_t count;
    std::uint32_t attach_first;
    std::uint32_t attach_count;
};
// Every bundled idle preset, sorted by model path.
const PresetEntry* idle_presets(std::size_t& count) noexcept;
const PresetBone* preset_bones(const PresetEntry& entry) noexcept;
// The preset's held accessories (`entry.attach_count` rows; null when none).
const PresetAttach* preset_attachments(const PresetEntry& entry) noexcept;
// The idle preset of a model path ("models/heroes_staging/haze/haze.vmdl_c",
// either slash, any case, with or without "_c"), or null. Binary search, no I/O.
const PresetEntry* find_idle_preset(std::string_view model) noexcept;
// `bind` with each matching bone's local swapped for the preset's (rotation and
// position; the bind scale stays). Returns how many bones matched; fewer than
// half of the preset (a different skeleton) or an invalid result returns 0 and
// leaves `out` untouched.
std::size_t apply_preset(const Skeleton& bind, const PresetBone* bones, std::size_t count,
                         Skeleton& out);

// ----- Held accessories ----------------------------------------------------------
// (Attachment is declared with the FK solve above.)
// Resolve preset pairs against `idle` (the skeleton with the preset applied).
// Skips a pair whose bones are missing, whose carrier is the accessory or one
// of its own descendants (or would close a loop with an earlier pair), a
// repeated accessory, or a non-finite offset.
std::vector<Attachment> resolve_attachments(const Skeleton& idle, const PresetAttach* pairs,
                                            std::size_t count);
// `attach` valid for `skeleton` (indices in range, no loops, finite offsets).
bool valid_attachments(const Skeleton& skeleton, const std::vector<Attachment>& attach) noexcept;

// ----- Posed-limb culling bounds ---------------------------------------------------
// Padding around every posed bone origin so the flesh, hands and held weapons
// past the last joint stay inside the box (Source units at scale 1).
inline constexpr float kPoseBoundsPadding = 16.0f;
// A posed box larger than this on any axis is treated as corrupt and never sent.
inline constexpr float kPoseBoundsMaxExtent = 8192.0f;

struct Bounds {
    float mins[3]{};
    float maxs[3]{};
    bool valid() const noexcept;
};
// World box of every finite bone origin in `matrices`, padded by
// `padding * scale` (scale clamped to [0.05, 20]) and unioned with `base` (the
// engine's bind-pose mesh box) when it is valid, so it never shrinks below the
// mesh. False (and `out` untouched) when no origin is finite or the box is
// implausibly large.
bool posed_bounds(const Matrix3x4* matrices, std::size_t count, float padding, float scale,
                  const Bounds* base, Bounds& out) noexcept;
// Whether `outer` contains `inner` (used to skip a redundant engine update).
bool contains(const Bounds& outer, const Bounds& inner) noexcept;

// ----- Viewport bone handles -----------------------------------------------------
// Dots shown in the viewport for one region (Region::Count = "All": the
// anatomical role bones of the main body and, given the parents, each
// appendage's root joint). Helpers only appear under Other. Capped, with
// role bones first, then non-helper bones shallowest in their chain first
// (so a long cape or tail never crowds out a wing's root), then skeleton order.
inline constexpr std::size_t kMaxBoneHandles = 48;
std::vector<int> handle_bones(const std::vector<BoneClass>& classes, Region region,
                              std::size_t cap = kMaxBoneHandles);
std::vector<int> handle_bones(const std::vector<BoneClass>& classes,
                              const std::vector<std::int16_t>& parents, Region region,
                              std::size_t cap = kMaxBoneHandles);
// Whether `bone` is in the "All" list: a main-body role bone, or the root
// joint of an Extras appendage with a real bone below it.
bool all_bone(const std::vector<BoneClass>& classes, const std::vector<std::int16_t>& parents,
              std::size_t bone) noexcept;

struct ScreenDot {
    int bone = -1;
    float x = 0, y = 0;
    bool visible = false;  // projected in front of the camera
};
// The closest visible dot within `radius` px of (x, y), else -1.
int pick_dot(const ScreenDot* dots, std::size_t count, float x, float y, float radius) noexcept;

// Strict viewport click priority. Chrome (rail, drawers, transport) and a live
// gizmo drag swallow the click; a gizmo handle beats a bone dot; a bone dot
// beats an object marker.
enum class ViewportClick : std::uint8_t { None = 0, Chrome, Drag, Gizmo, Bone, Object, Ring };
ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int bone_dot,
                            int object_marker) noexcept;

// ----- Viewport bone rotate rings --------------------------------------------------
// Three gimbal rings around the picked bone, one per override angle: Pitch
// (0), Yaw (1) and Roll (2). Dragging a ring changes only that angle, so the
// ring always agrees with its slider. Pure math: projection, hit test and the
// screen-space drag, with no ImGui or engine state.
inline constexpr float kRingRadiusPx = 38.0f;  // screen radius at layout scale 1
inline constexpr float kRingHitPx = 7.0f;      // grab band either side of a stroke
inline constexpr int kRingSegments = 48;
inline constexpr float kRingSnapDeg = 15.0f;   // Alt
inline constexpr double kRingFine = 0.2;       // Ctrl
inline constexpr double kRingFast = 2.5;       // Shift
// Below this |axis . view| a ring is nearly edge-on and drags linearly along
// its screen tangent instead of by the angle around its centre.
inline constexpr float kRingEdgeOn = 0.25f;

// The viewport camera, as the overlay sees it (Source degrees, horizontal FOV).
struct RingCamera {
    double pose[6]{};  // x, y, z, pitch, yaw, roll
    double horizontal_fov = 90.0;
    double width = 1920.0, height = 1080.0;
};
// World point -> screen pixels. False behind the 1 u near plane, for a bad
// camera or a non-finite point. No frustum clip: a ring may leave the screen.
bool ring_project(const RingCamera& camera, const double world[3], float& x, float& y) noexcept;
// World radius so a ring around `centre` spans `radius_px` on screen; 0 when
// the centre is behind the camera.
double ring_world_radius(const RingCamera& camera, const double centre[3],
                         float radius_px) noexcept;
// World axes of the three rings for a bone whose override frame is `frame`
// (world rotation of the bind model axes it turns about) at `angles`: Yaw turns
// about frame Z, Pitch about the yawed Y and Roll about the yawed, pitched X
// (angles_quat applies roll, then pitch, then yaw). Unit vectors, [ring][xyz].
void ring_axes(const Quat& frame, const BoneAngles& angles, float axes[3][3]) noexcept;

struct RingShape {
    float centre[2]{};
    bool centre_visible = false;
    float radius_px = kRingRadiusPx;
    float axes[3][3]{};
    // |axis . view direction|: 1 faces the camera as a full circle, 0 edge-on.
    float facing[3]{};
    float points[3][kRingSegments][2]{};
    bool visible[3][kRingSegments]{};
};
// Project the three rings of radius `radius_px` around `centre`.
bool build_rings(const RingCamera& camera, const double centre[3], const Quat& frame,
                 const BoneAngles& angles, float radius_px, RingShape& out) noexcept;
// The ring whose stroke passes within `tolerance` px of (x, y), nearest wins
// (-1 none). `segment` receives the grabbed point index.
int pick_ring(const RingShape& shape, float x, float y, float tolerance,
              int* segment = nullptr) noexcept;

struct RingDrag {
    int ring = -1;
    bool angular = true;  // angle around the centre, else linear along `tangent`
    float sign = 1.0f;    // +1 when the screen angle grows with a positive turn
    float centre[2]{};
    float tangent[2]{};   // unit screen direction of a positive turn at the grab
    float radius_px = kRingRadiusPx;
    float anchor[2]{};    // mouse at the (re)anchor
    float last_angle = 0.0f;
    double turned = 0.0;  // radians since the anchor, unwrapped
};
// Start or re-anchor a drag of `ring` with the mouse at (x, y). False for a
// ring that is not on screen.
bool ring_drag_begin(const RingShape& shape, int ring, float x, float y, RingDrag& drag) noexcept;
// Follow the mouse; returns the degrees turned since the anchor (positive is
// a right-hand turn about the ring axis, i.e. the angle grows).
double ring_drag_update(RingDrag& drag, float x, float y) noexcept;
// The live angle: `base` plus `delta * rate`, wrapped to [-180, 180] and
// snapped to 15 degrees with `snap`.
float ring_value(float base_deg, double delta_deg, double rate, bool snap) noexcept;
// Click priority with rings: chrome, a live drag, the object gizmo (only when
// it is shown), a rotate ring, a bone dot, then an object marker.
ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int ring,
                            int bone_dot, int object_marker) noexcept;

// World override frame of every bone (see ring_axes): the root rotation times
// the posed-over-bind rotation of the bone's FK parent (its carrier when
// attached). Same inputs as solve_model; false (and `out` untouched) when the
// skeleton, deltas or attachments are invalid.
bool bone_frames(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, const Quat& root,
                 std::vector<Quat>& out);

// ----- Math helpers (exposed for tests) ---------------------------------------

Quat quat_multiply(const Quat& a, const Quat& b) noexcept;
Quat quat_normalize(const Quat& q) noexcept;
Quat quat_conjugate(const Quat& q) noexcept;
Quat quat_axis_angle(const float axis[3], float radians) noexcept;
// Model-axis rotation for one override (roll about X, then pitch about Y, then
// yaw about Z).
Quat angles_quat(const BoneAngles& angles) noexcept;
void quat_rotate(const Quat& q, const float in[3], float out[3]) noexcept;
BoneTransform concat(const BoneTransform& parent, const BoneTransform& child) noexcept;
Matrix3x4 to_matrix(const BoneTransform& transform) noexcept;

// ----- DLYRIG01 wire -----------------------------------------------------------
// One seqlocked block in its own 12 KiB rig page after the Scene sandbox page
// (dolly_editor.hpp kEditorSceneRigOffset):
//   header <8s4I>  magic "DLYRIG01", sequence, abi=2, count, reserved=0
//   row    <2I3f>  uid, key, value[3]
// key < kControlCount: quick control, value[0] = degrees (value[1..2] = 0).
// key with bit 31: bone override, value = pitch, yaw, roll degrees.
// key == kPresetKey: base preset, value[0] = Preset id (value[1..2] = 0); one
// row per character however many bones the preset moves.
// key == kClipKey: the character's clip, one row. Every value is NaN-proof:
//   value[0] = float(id >> 16 | flags << 16)       exact integer < 2^19
//   value[1] = float(id & 0xFFFF | centi << 16)    exact integer < 2^24
//   value[2] = time in seconds, finite, [0, kClipMaxTime]
// flags: bit 0 loop, bit 1 in place, bit 2 paused; centi = speed * 100 in
// [25, 200]. A raw 32-bit id is never bit-cast into a float, so no id can
// land on a NaN or infinity pattern that a finite check would drop.
// key == kClothKey: the character's secondary-motion settings, one row, only
// when they differ from the defaults. Exact integers again:
//   value[0] = flags (bit 0 enabled, bit 1 freeze, bit 2 tails)  [0, 7]
//   value[1] = stiffness_centi | damping_centi << 8          each [0, 100]
//   value[2] = gravity_centi | wind_centi << 8               each [0, 200]
inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'R', 'I', 'G', '0', '1'};
// ABI 2 moved the block into its own page and raised the budget from 152 rows.
inline constexpr std::uint32_t kWireAbi = 2;
inline constexpr std::size_t kWireMaxRows = 512;
inline constexpr std::uint32_t kPresetKey = 0x100;
inline constexpr std::uint32_t kClipKey = 0x101;
inline constexpr std::uint32_t kClipFlagLoop = 1, kClipFlagInPlace = 2, kClipFlagPaused = 4;
inline constexpr std::uint32_t kClothKey = 0x102;
inline constexpr std::uint32_t kClothFlagEnabled = 1, kClothFlagFreeze = 2, kClothFlagTails = 4;
// key == kDetailKey: one group of eight hands / face / extras controls, one
// row per non-default group. Exact integers, each control biased by 128:
//   value[0] = group | (d0 + 128) << 8 | (d1 + 128) << 16
//   value[1] = (d2 + 128) | (d3 + 128) << 8 | (d4 + 128) << 16
//   value[2] = (d5 + 128) | (d6 + 128) << 8 | (d7 + 128) << 16
inline constexpr std::uint32_t kDetailKey = 0x103;
// Row kind 0x104 (kIkKey) is limb IK, matched on the low 16 bits of the key;
// bits 16..18 name the part and bits 19..30 carry the roll:
//   key = 0x104 | part << 16 | round((roll + 120) * 10) << 19
//   part 0..3 (Limb): one row per enabled limb, value = target x, y, z in
//                     model units (finite, |v| <= kIkTargetLimit); the roll
//                     field is 0..2400 (tenths of a degree, -120..+120).
//   part 4 (meta):    value[0] = pelvis_z (0.1 steps, |v| <= 40),
//                     value[1] = 0, value[2] = flags (kIkFlagStretch), roll
//                     field 0; sent while the pelvis is offset or a flag is
//                     on (a row with neither rejects). Older rows (flags 0,
//                     a non-zero pelvis) decode unchanged.
// A repeated part, a part above 4 or a value out of range rejects the row.
inline constexpr std::uint32_t kIkKey = 0x104;
inline constexpr std::uint32_t kIkPelvisPart = 4;
inline constexpr std::uint32_t kIkFlagStretch = 1;  // the meta row's value[2] bit
constexpr bool is_ik_key(std::uint32_t key) noexcept {
    return (key & kBoneKeyBit) == 0 && (key & 0xFFFFu) == kIkKey;
}
// key == kMeshGroupKey: a character's bodygroups, one row, only while the user
// picked a mask. Exact integers below 2^24, so no mask is a NaN pattern:
//   value[0] = mask bits 0..23
//   value[1] = mask bits 24..47
//   value[2] = mask bits 48..63 | kMeshGroupValid
// A row without the valid flag, a stray bit above it or a second row rejects.
inline constexpr std::uint32_t kMeshGroupKey = 0x105;
inline constexpr std::uint32_t kMeshGroupValid = 1u << 16;
// Row kind 0x106 (kAttachKey), on the placed prop's own uid: the prop rides on
// a character's bone. key = 0x106 | point << 16 (AttachPoint, bits 16..23; the
// rest zero); value[0] = parent uid & 0xFFFF, value[1] = parent uid >> 16,
// value[2] = 0. A zero or self parent, a point past AttachPoint::Count, stray
// key bits or a second row for the same prop rejects the row.
// Any bone: point kAttachBonePoint (5), the bone key's bits 24..30 in key bits
// 24..30 and its low 24 bits as the exact integer value[2] (bit 31 is implied):
//   key = 0x106 | 5 << 16 | (bone >> 24 & 0x7F) << 24
//   value[2] = bone & 0xFFFFFF
// Socket rows keep their exact legacy encoding, so saved shots and older
// blocks decode unchanged. The bare bit (bone 0x80000000) is never accepted.
inline constexpr std::uint32_t kAttachKey = 0x106;
inline constexpr std::uint32_t kAttachBonePoint = 5;
// Row kind 0x107 (kLookTargetKey): the character's Look at target, one row
// and only while it is not the viewport camera. Exact integers:
//   value[0] = 1 (a placed object), value[1] = uid & 0xFFFF, value[2] = uid >> 16
//   value[0] = 2 (a world point),   value[1] = value[2] = 0, followed by one
// kLookPointKey (0x108) row holding the point x, y, z (|v| <= kLookPointLimit).
// A zero or self uid, a second target, a point row without its target (or a
// point target without its row) rejects the rows: the eyes keep the camera.
inline constexpr std::uint32_t kLookTargetKey = 0x107;
inline constexpr std::uint32_t kLookPointKey = 0x108;
// key == kRootPositionKey: the character's Root offset x, y, z (model units,
// |v| <= kRootPositionLimit); key == kRootRotationKey: its Root pitch, yaw,
// roll (degrees, |v| <= kRootAngleLimit). One row each, only while non-zero;
// a repeated or all-zero row rejects. Older readers skip both as unknown.
inline constexpr std::uint32_t kRootPositionKey = 0x109;
inline constexpr std::uint32_t kRootRotationKey = 0x10A;
inline constexpr float kLookPointLimit = 1.0e6f;
// SceneSandboxRigDetail pose[0] for a Look at target edit (dolly/editor_dispatch.py
// SCENE_RIG_DETAIL_LOOK_TARGET): pose[1] LookMode, pose[2] the uid or x,
// pose[3] y, pose[4] z, pose[5] 1 merges a drag, pose[6] 0. It follows the
// four detail groups, so no new editor action is needed.
inline constexpr std::uint32_t kDetailLookTarget = 4;
// SceneSandboxRigDetail pose[0] for a Root edit (dolly/editor_dispatch.py
// SCENE_RIG_DETAIL_ROOT / SCENE_RIG_DETAIL_ROOT_MERGE): pose[1..3] x, y, z,
// pose[4..6] pitch, yaw, roll. kDetailRootMerge merges a drag with the
// previous Root step of the same character (one Undo step per drag).
inline constexpr std::uint32_t kDetailRoot = 5;
inline constexpr std::uint32_t kDetailRootMerge = 6;
static_assert(kAttachBonePoint == kAttachPointCount, "the any-bone point follows the sockets");
constexpr bool is_attach_key(std::uint32_t key) noexcept {
    return (key & kBoneKeyBit) == 0 && (key & 0xFFFFu) == kAttachKey;
}
inline constexpr int kDetailBias = 128;
// The three row values of an active clip; false (and `out` untouched) for no
// clip or a value outside the ranges above.
bool encode_clip_row(const ClipRef& clip, float out[3]) noexcept;
bool decode_clip_row(const float value[3], ClipRef& out) noexcept;
// The three row values of cloth settings (normalized first); false for a
// non-finite amount. decode rejects anything encode would never write.
bool encode_cloth_row(const ClothSettings& cloth, float out[3]) noexcept;
bool decode_cloth_row(const float value[3], ClothSettings& out) noexcept;
// The three row values of one detail group of `pose`; false for a group at
// its defaults. decode writes the group's eight controls into `out` (only
// when every one is inside its range) and returns the group.
bool encode_detail_row(const Pose& pose, DetailGroup group, float out[3]) noexcept;
bool decode_detail_row(const float value[3], Pose& out, DetailGroup* group = nullptr) noexcept;
// One IK row: `part` 0..3 (an enabled limb) or kIkPelvisPart (a non-zero
// pelvis offset). False for a part with nothing to send or a value out of
// range. decode merges the row into `out`, rejecting a part already set.
bool encode_ik_row(const LimbIk& ik, std::uint32_t part, std::uint32_t& key,
                   float out[3]) noexcept;
bool decode_ik_row(std::uint32_t key, const float value[3], LimbIk& out) noexcept;
// The Root rows: false for an all-zero (or out-of-range) vector.
bool encode_root_row(const std::array<float, 3>& value, float limit, float out[3]) noexcept;
bool decode_root_row(const float value[3], float limit, std::array<float, 3>& out) noexcept;
// The Root's rig-local transform (identity for a zero Root): the skeleton is
// turned about the character origin, then offset. `world_root * root` places it.
BoneTransform root_transform(const Pose& pose) noexcept;
// Bind (Posed | Bind) previews the raw rest rig: true for a Bind pose and for
// a character with no pose at all (an unedited character in Bind sends no
// DLYRIG01 row). Clips, hover previews, cloth, ghosts and every pose layer
// stay off while it holds.
bool shows_bind(const Pose* pose) noexcept;
// The rig's world root: `object` (the placed object's transform) with the
// animator's Root on top, unless `pose` previews Bind or has no Root.
BoneTransform posed_root(const BoneTransform& object, const Pose* pose) noexcept;
// A playing clip owns the legs: `pose` without Pin feet (both leg IK limbs, and
// the pelvis lock that comes with them when no arm is pinned). False, `out`
// untouched, when no leg is pinned. Arm IK and everything else are kept.
bool without_leg_pins(const Pose& pose, Pose& out);
// The bodygroups row; false for a mask that is not active.
bool encode_mesh_row(const MeshGroupMask& mesh, float out[3]) noexcept;
bool decode_mesh_row(const float value[3], MeshGroupMask& out) noexcept;
// The attachment row of a prop (`uid` is the prop's own, for the self check).
bool encode_attach_row(const PropAttach& attach, std::uint32_t uid, std::uint32_t& key,
                       float out[3]) noexcept;
bool decode_attach_row(std::uint32_t key, const float value[3], std::uint32_t uid,
                       PropAttach& out) noexcept;
// The Look at rows of `aim`: 0 for the camera, 1 (a target row) for an
// object, 2 (target + point) for a world point; `uid` is the character's own
// (an object target equal to it is refused, returning 0).
std::uint32_t encode_look_rows(const LookAim& aim, std::uint32_t uid, std::uint32_t keys[2],
                               float values[2][3]) noexcept;
// One kLookTargetKey row into `out` (a point target waits for its point row:
// `point_pending` is set); false for anything encode_look_rows never writes.
bool decode_look_target_row(const float value[3], std::uint32_t uid, LookAim& out,
                            bool& point_pending) noexcept;
bool decode_look_point_row(const float value[3], LookAim& out) noexcept;
// The scene drawer's Look at target request (SceneSandboxRigDetail with
// pose[0] == kDetailLookTarget): false for a payload the editor refuses.
bool valid_look_target_request(const double pose[7]) noexcept;

// Scene drawer Attachment request (EditorAction::SceneSandboxAttach): the
// event `value` packs the prop's placed index, the op, the parent character's
// placed index and the target as one exact integer below 2^53:
//   value = index + 64 * op + 4096 * parent + 262144 * target
// index / parent 0..63 (parent 0 for a detach), op 0 detach / 1 attach, target
// 0..4 a socket (AttachPoint) or a bone key (bit 31 set), 0 for a detach. The
// pose carries the prop's new position, angles and scale: bone-local for an
// attach, world for a detach, so neither ever makes the prop jump.
inline constexpr std::uint32_t kAttachOpDetach = 0, kAttachOpAttach = 1;
struct AttachRequest {
    std::uint32_t index = 0;
    std::uint32_t op = kAttachOpDetach;
    std::uint32_t parent = 0;
    std::uint32_t target = 0;
};
double encode_attach_request(const AttachRequest& request) noexcept;
// False (and `out` untouched) for a non-integer value, a field out of range,
// a detach with a parent or target, or a target that is neither a socket nor
// a bone key.
bool decode_attach_request(double value, AttachRequest& out) noexcept;

#pragma pack(push, 1)
struct RigWireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t count;
    std::uint32_t reserved;
};
struct RigWireRow {
    std::uint32_t uid;
    std::uint32_t key;
    float value[3];
};
struct RigWireBlock {
    RigWireHeader header;
    RigWireRow rows[kWireMaxRows];
};
#pragma pack(pop)
static_assert(sizeof(RigWireHeader) == 24, "DLYRIG01 header is 24 bytes");
static_assert(sizeof(RigWireRow) == 20, "DLYRIG01 row is 20 bytes");
static_assert(sizeof(RigWireBlock) == 10264, "DLYRIG01 block is 10,264 bytes");

struct PoseEntry {
    std::uint32_t uid = 0;
    Pose pose;
};
struct PoseConfig {
    std::uint32_t sequence = 0;
    std::uint32_t rejected = 0;
    std::vector<PoseEntry> entries;

    const Pose* find(std::uint32_t uid) const noexcept;
};

// Whole-block decode. A bad header rejects the block; a bad row (zero uid,
// unknown control, non-finite or out-of-range value) is skipped and counted.
bool decode(const RigWireBlock& block, PoseConfig& out);

}  // namespace dolly::rig
