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

bool valid_skeleton(const Skeleton& skeleton) noexcept;

enum class Region : std::uint8_t {
    Head = 0,
    Torso,
    LeftArm,
    RightArm,
    LeftLeg,
    RightLeg,
    Extras,
    Other,
    Count
};
inline constexpr const char* kRegionLabels[] = {"Head",     "Torso",     "Left arm", "Right arm",
                                                "Left leg", "Right leg", "Extras",   "Other"};
static_assert(sizeof(kRegionLabels) / sizeof(kRegionLabels[0]) == std::size_t(Region::Count),
              "One label per region");

enum class Side : std::uint8_t { Center = 0, Left, Right };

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
    int chain = 0;
    bool helper = false;
    std::uint8_t rank = 0;
};

BoneClass classify_name(std::string_view name) noexcept;
std::vector<BoneClass> classify(const Skeleton& skeleton);
inline constexpr int kBoneMoveNone = -1;
inline constexpr int kBoneMovePelvis = 4;
int bone_move_target(const BoneClass& cls, std::string_view name) noexcept;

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
    const char* label;
    float min_deg;
    float max_deg;
};
const ControlInfo& control_info(Control control) noexcept;
float clamp_control(Control control, float degrees) noexcept;

struct RigMap {
    std::vector<int> spine;
    std::vector<int> neck;
    int pelvis = -1;
    int head = -1;
    int clavicle[2]{-1, -1};
    int arm_upper[2]{-1, -1};
    int arm_lower[2]{-1, -1};
    int hand[2]{-1, -1};
    int leg_upper[2]{-1, -1};
    int leg_lower[2]{-1, -1};
    int ankle[2]{-1, -1};
    int ball[2]{-1, -1};

    bool riggable() const noexcept;
};
RigMap build_rig_map(const Skeleton& skeleton, const std::vector<BoneClass>& classes);
std::uint32_t control_mask(const RigMap& map) noexcept;

struct BoneAngles {
    float pitch = 0, yaw = 0, roll = 0;
    bool zero() const noexcept { return pitch == 0 && yaw == 0 && roll == 0; }
};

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
inline constexpr float kRootPositionLimit = 2048.0f;
inline constexpr float kRootAngleLimit = 180.0f;

inline constexpr float kClipSpeedMin = 0.25f;
inline constexpr float kClipSpeedMax = 2.0f;
inline constexpr float kClipMaxTime = 3600.0f;
struct ClipRef {
    std::uint32_t id = 0;
    float time = 0.0f;
    float speed = 1.0f;  // [kClipSpeedMin, kClipSpeedMax], 0.01 steps on the wire
    bool loop = true;
    bool in_place = true;
    bool paused = false;

    bool active() const noexcept { return id != 0; }
    bool same(const ClipRef& other) const noexcept {
        return id == other.id && time == other.time && speed == other.speed &&
               loop == other.loop && in_place == other.in_place && paused == other.paused;
    }
};

inline constexpr float kClothStiffness = 0.45f;
inline constexpr float kClothDamping = 0.65f;
inline constexpr float kClothGravity = 0.55f;
inline constexpr float kClothWind = 0.50f;
inline constexpr float kClothStrengthMax = 2.0f;
struct ClothSettings {
    bool enabled = true;
    bool freeze = false;
    bool tails = false;
    float stiffness = kClothStiffness;
    float damping = kClothDamping;
    float gravity = kClothGravity;
    float wind = kClothWind;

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
inline constexpr std::size_t kDrawerDetailCount = std::size_t(Detail::BlinkDelta);
static_assert(kDrawerDetailCount == 32, "detail_mask holds one bit per drawer detail");
enum class DetailGroup : std::uint8_t { Hands = 0, Face, Extras, FaceExpr, FaceLR };

enum class HandPreset : std::uint8_t { None = 0, Relax, Fist, Grip, Point, Open, Count };
inline constexpr const char* kHandPresetLabels[] = {"", "Relax", "Fist", "Grip", "Point", "Open"};
struct HandShape {
    std::int8_t curl, spread, thumb;
};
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
    const char* label;
    int min;
    int max;
    bool degrees;
};
const DetailInfo& detail_info(Detail detail) noexcept;
int clamp_detail(Detail detail, float value) noexcept;
constexpr Detail hand_detail(int side, int which) noexcept {
    return Detail(std::uint8_t(side * 4 + which));
}

enum class Limb : std::uint8_t { ArmL = 0, ArmR, LegL, LegR, Count };
inline constexpr std::size_t kLimbCount = std::size_t(Limb::Count);
inline constexpr const char* kLimbLabels[kLimbCount] = {"L Arm", "R Arm", "L Leg", "R Leg"};
inline constexpr float kIkRollMax = 120.0f;       // degrees, 0.1 steps on the wire
inline constexpr float kPelvisMax = 40.0f;
inline constexpr float kIkTargetLimit = 4096.0f;
inline constexpr float kIkWorldTargetLimit = 65536.0f;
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
inline float quantize_ik_target(float units, float limit = kIkTargetLimit) noexcept {
    if (!std::isfinite(units))
        return 0.0f;
    const float clamped = std::clamp(units, -limit, limit);
    const float rounded = float(double(std::llround(double(clamped) * 10000.0)) / 10000.0);
    return rounded + 0.0f;
}
enum class PoleMode : std::uint8_t { Roll = 0, Position = 1 };
enum class IkSpace : std::uint8_t { Model = 0, World = 1, Pelvis = 2, Object = 3 };
inline constexpr std::size_t kIkSpaceCount = 4;
inline constexpr const char* kIkSpaceIds[kIkSpaceCount] = {"model", "world", "pelvis", "object"};
inline constexpr const char* kIkSpaceLabels[kIkSpaceCount] = {"Model", "World", "Pelvis", "Object"};
struct LimbTarget {
    bool enabled = false;
    float target[3]{};
    float roll = 0.0f;
    PoleMode pole_mode = PoleMode::Roll;
    float pole[3]{};
    IkSpace target_space = IkSpace::Model;
    std::uint32_t target_space_uid = 0;
    std::uint32_t target_space_bone = 0;
    IkSpace pole_space = IkSpace::Model;
    std::uint32_t pole_space_uid = 0;
    std::uint32_t pole_space_bone = 0;
    bool same(const LimbTarget& other) const noexcept {
        if (enabled != other.enabled)
            return false;
        if (!enabled)
            return true;
        if (pole_mode != other.pole_mode || target_space != other.target_space ||
            target_space_uid != other.target_space_uid ||
            target_space_bone != other.target_space_bone || pole_space != other.pole_space ||
            pole_space_uid != other.pole_space_uid || pole_space_bone != other.pole_space_bone)
            return false;
        if (pole_mode == PoleMode::Position &&
            (std::abs(pole[0] - other.pole[0]) > kIkSameTolerance ||
             std::abs(pole[1] - other.pole[1]) > kIkSameTolerance ||
             std::abs(pole[2] - other.pole[2]) > kIkSameTolerance))
            return false;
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

struct MeshGroupMask {
    bool active = false;
    std::uint64_t mask = 0;
    bool same(const MeshGroupMask& other) const noexcept {
        return active == other.active && (!active || mask == other.mask);
    }
};
enum class AttachPoint : std::uint8_t { HandR = 0, HandL, Head, Pelvis, Chest, Count };
inline constexpr std::size_t kAttachPointCount = std::size_t(AttachPoint::Count);
inline constexpr const char* kAttachPointIds[kAttachPointCount] = {"hand_R", "hand_L", "head",
                                                                   "pelvis", "chest"};
struct PropAttach {
    std::uint32_t parent = 0;
    AttachPoint point = AttachPoint::HandR;
    std::uint32_t bone = 0;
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
    std::uint32_t uid = 0;
    float point[3]{};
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
    std::array<std::int8_t, kDetailCount> details{};
    // Limb IK and the pelvis offset (solved after the bone overrides).
    LimbIk ik{};
    MeshGroupMask mesh{};
    PropAttach attach{};
    LookAim look_aim{};
    // The animator's Root (rig_pose.hpp kRootPositionLimit / kRootAngleLimit).
    std::array<float, 3> root_pos{};
    std::array<float, 3> root_rot{};

    // A non-zero Root offset or turn.
    bool root_active() const noexcept;
    bool bind_preview() const noexcept { return preset == Preset::Bind; }

    bool empty() const noexcept;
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

std::vector<Quat> pose_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose,
                              const Skeleton* reference = nullptr);
std::vector<Quat> quick_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose,
                               const Skeleton* reference = nullptr);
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

bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 std::vector<BoneTransform>& out);
// The same FK with each attached accessory carried by its carrier:
// posed[bone] = posed[carrier] * offset, with the accessory's own delta about
// the carrier's rest axes (exactly how a child takes its delta). Its children
// follow it. Invalid attachments fail like an invalid skeleton.
bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, std::vector<BoneTransform>& out);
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

inline constexpr std::size_t kFreezeCap = 64;
inline constexpr float kFreezeMinDeg = 0.5f;
std::vector<BoneOverride> freeze_overrides(const Skeleton& base,
                                           const std::vector<BoneClass>& classes,
                                           const std::vector<Quat>& target_local,
                                           const std::vector<char>& skip,
                                           std::size_t cap = kFreezeCap,
                                           float min_deg = kFreezeMinDeg);
BoneAngles quat_angles(const Quat& q) noexcept;
void local_rotations(const std::vector<std::int16_t>& parents,
                     const std::vector<BoneTransform>& model, std::vector<Quat>& out);

struct PresetBone {
    std::uint32_t key;
    float rotation[4];
    float position[3];
};
struct PresetAttach {
    std::uint32_t bone;
    std::uint32_t carrier;
};
struct PresetEntry {
    const char* model;
    const char* slug;
    std::uint32_t first;
    std::uint32_t count;
    std::uint32_t attach_first;
    std::uint32_t attach_count;
};
const PresetEntry* idle_presets(std::size_t& count) noexcept;
const PresetBone* preset_bones(const PresetEntry& entry) noexcept;
const PresetAttach* preset_attachments(const PresetEntry& entry) noexcept;
const PresetEntry* find_idle_preset(std::string_view model) noexcept;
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
bool valid_attachments(const Skeleton& skeleton, const std::vector<Attachment>& attach) noexcept;

inline constexpr float kPoseBoundsPadding = 16.0f;
inline constexpr float kPoseBoundsMaxExtent = 8192.0f;

struct Bounds {
    float mins[3]{};
    float maxs[3]{};
    bool valid() const noexcept;
};
bool posed_bounds(const Matrix3x4* matrices, std::size_t count, float padding, float scale,
                  const Bounds* base, Bounds& out) noexcept;
bool contains(const Bounds& outer, const Bounds& inner) noexcept;

inline constexpr std::size_t kMaxBoneHandles = 48;
std::vector<int> handle_bones(const std::vector<BoneClass>& classes, Region region,
                              std::size_t cap = kMaxBoneHandles);
std::vector<int> handle_bones(const std::vector<BoneClass>& classes,
                              const std::vector<std::int16_t>& parents, Region region,
                              std::size_t cap = kMaxBoneHandles);
bool all_bone(const std::vector<BoneClass>& classes, const std::vector<std::int16_t>& parents,
              std::size_t bone) noexcept;

struct ScreenDot {
    int bone = -1;
    float x = 0, y = 0;
    bool visible = false;
};
int pick_dot(const ScreenDot* dots, std::size_t count, float x, float y, float radius) noexcept;

enum class ViewportClick : std::uint8_t { None = 0, Chrome, Drag, Gizmo, Bone, Object, Ring };
ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int bone_dot,
                            int object_marker) noexcept;

inline constexpr float kRingRadiusPx = 38.0f;
inline constexpr float kRingHitPx = 7.0f;
inline constexpr int kRingSegments = 48;
inline constexpr float kRingSnapDeg = 15.0f;
inline constexpr double kRingFine = 0.2;
inline constexpr double kRingFast = 2.5;
inline constexpr float kRingEdgeOn = 0.25f;

struct RingCamera {
    double pose[6]{};
    double horizontal_fov = 90.0;
    double width = 1920.0, height = 1080.0;
};
bool ring_project(const RingCamera& camera, const double world[3], float& x, float& y) noexcept;
double ring_world_radius(const RingCamera& camera, const double centre[3],
                         float radius_px) noexcept;
void ring_axes(const Quat& frame, const BoneAngles& angles, float axes[3][3]) noexcept;

struct RingShape {
    float centre[2]{};
    bool centre_visible = false;
    float radius_px = kRingRadiusPx;
    float axes[3][3]{};
    float facing[3]{};
    float points[3][kRingSegments][2]{};
    bool visible[3][kRingSegments]{};
};
bool build_rings(const RingCamera& camera, const double centre[3], const Quat& frame,
                 const BoneAngles& angles, float radius_px, RingShape& out) noexcept;
int pick_ring(const RingShape& shape, float x, float y, float tolerance,
              int* segment = nullptr) noexcept;

struct RingDrag {
    int ring = -1;
    bool angular = true;
    float sign = 1.0f;
    float centre[2]{};
    float tangent[2]{};
    float radius_px = kRingRadiusPx;
    float anchor[2]{};
    float last_angle = 0.0f;
    double turned = 0.0;
};
bool ring_drag_begin(const RingShape& shape, int ring, float x, float y, RingDrag& drag) noexcept;
double ring_drag_update(RingDrag& drag, float x, float y) noexcept;
float ring_value(float base_deg, double delta_deg, double rate, bool snap) noexcept;
ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int ring,
                            int bone_dot, int object_marker) noexcept;

bool bone_frames(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, const Quat& root,
                 std::vector<Quat>& out);

Quat quat_multiply(const Quat& a, const Quat& b) noexcept;
Quat quat_normalize(const Quat& q) noexcept;
Quat quat_conjugate(const Quat& q) noexcept;
Quat quat_axis_angle(const float axis[3], float radians) noexcept;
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
inline constexpr std::uint32_t kIkFlagStretch = 1;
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
// Row kinds 0x110..0x11B (C5-6 IK pole vectors & space switching, NaN-proof):
//   0x110 + limb (kIkPoleKeyBase): value[0..2] = pole position in pole_space;
//     presence enables PoleMode::Position (+-180 deg bend plane).
//   0x114 + limb (kIkTargetSpaceKeyBase):
//     key = (0x114 + limb) | (space << 16) | (((bone >> 24) & 0x7F) << 24)
//     value[0] = uid & 0xFFFF, value[1] = uid >> 16, value[2] = bone & 0xFFFFFF
//     (exact integers < 2^24 so bit-31 bone keys never form NaN float patterns).
//   0x118 + limb (kIkPoleSpaceKeyBase): same encoding for pole space.
// Emitted only when pole_mode == Position or space != Model, so older readers
// skip unknown rows cleanly and existing shots incur zero extra wire rows.
inline constexpr std::uint32_t kIkPoleKeyBase = 0x110;
inline constexpr std::uint32_t kIkTargetSpaceKeyBase = 0x114;
inline constexpr std::uint32_t kIkPoleSpaceKeyBase = 0x118;
constexpr bool is_ik_pole_key(std::uint32_t key) noexcept {
    return (key & kBoneKeyBit) == 0 && (key >> 16) == 0 && key >= kIkPoleKeyBase &&
           key < kIkPoleKeyBase + kLimbCount;
}
constexpr bool is_ik_target_space_key(std::uint32_t key) noexcept {
    const std::uint32_t lo = key & 0xFFFFu;
    return (key & kBoneKeyBit) == 0 && lo >= kIkTargetSpaceKeyBase &&
           lo < kIkTargetSpaceKeyBase + kLimbCount;
}
constexpr bool is_ik_pole_space_key(std::uint32_t key) noexcept {
    const std::uint32_t lo = key & 0xFFFFu;
    return (key & kBoneKeyBit) == 0 && lo >= kIkPoleSpaceKeyBase &&
           lo < kIkPoleSpaceKeyBase + kLimbCount;
}
inline constexpr float kLookPointLimit = 1.0e6f;
inline constexpr std::uint32_t kDetailLookTarget = 4;
inline constexpr std::uint32_t kDetailRoot = 5;
inline constexpr std::uint32_t kDetailRootMerge = 6;
inline constexpr std::uint32_t kDetailFaceLR = 7;

inline constexpr std::uint32_t detail_group_wire_op(DetailGroup group) noexcept {
    return group == DetailGroup::FaceLR ? kDetailFaceLR : std::uint32_t(group);
}
inline bool wire_op_to_detail_group(double op, DetailGroup& out) noexcept {
    if (!std::isfinite(op) || op != std::floor(op))
        return false;
    const auto code = static_cast<long long>(op);
    if (code >= 0 && code < int(DetailGroup::FaceLR)) {
        out = DetailGroup(code);
        return true;
    }
    if (code == int(kDetailFaceLR)) {
        out = DetailGroup::FaceLR;
        return true;
    }
    return false;
}
static_assert(kAttachBonePoint == kAttachPointCount, "the any-bone point follows the sockets");
constexpr bool is_attach_key(std::uint32_t key) noexcept {
    return (key & kBoneKeyBit) == 0 && (key & 0xFFFFu) == kAttachKey;
}
inline constexpr int kDetailBias = 128;
bool encode_clip_row(const ClipRef& clip, float out[3]) noexcept;
bool decode_clip_row(const float value[3], ClipRef& out) noexcept;
bool encode_cloth_row(const ClothSettings& cloth, float out[3]) noexcept;
bool decode_cloth_row(const float value[3], ClothSettings& out) noexcept;
bool encode_detail_row(const Pose& pose, DetailGroup group, float out[3]) noexcept;
bool decode_detail_row(const float value[3], Pose& out, DetailGroup* group = nullptr) noexcept;
// One IK row: `part` 0..3 (an enabled limb) or kIkPelvisPart (a non-zero
// pelvis offset). False for a part with nothing to send or a value out of
// range. decode merges the row into `out`, rejecting a part already set.
bool encode_ik_row(const LimbIk& ik, std::uint32_t part, std::uint32_t& key,
                   float out[3]) noexcept;
bool decode_ik_row(std::uint32_t key, const float value[3], LimbIk& out) noexcept;
bool encode_ik_pole_row(const LimbIk& ik, std::uint32_t part, std::uint32_t& key,
                        float out[3]) noexcept;
bool decode_ik_pole_row(std::uint32_t key, const float value[3], LimbIk& out) noexcept;
bool encode_ik_space_row(const LimbIk& ik, std::uint32_t part, bool for_pole,
                         std::uint32_t self_uid, std::uint32_t& key, float out[3]) noexcept;
bool decode_ik_space_row(std::uint32_t key, const float value[3], std::uint32_t self_uid,
                         LimbIk& out) noexcept;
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
BoneTransform posed_root(const BoneTransform& object, const Pose* pose) noexcept;
// A playing clip owns the legs: `pose` without Pin feet (both leg IK limbs, and
// the pelvis lock that comes with them when no arm is pinned). False, `out`
// untouched, when no leg is pinned. Arm IK and everything else are kept.
bool without_leg_pins(const Pose& pose, Pose& out);
bool encode_mesh_row(const MeshGroupMask& mesh, float out[3]) noexcept;
bool decode_mesh_row(const float value[3], MeshGroupMask& out) noexcept;
bool encode_attach_row(const PropAttach& attach, std::uint32_t uid, std::uint32_t& key,
                       float out[3]) noexcept;
bool decode_attach_row(std::uint32_t key, const float value[3], std::uint32_t uid,
                       PropAttach& out) noexcept;
std::uint32_t encode_look_rows(const LookAim& aim, std::uint32_t uid, std::uint32_t keys[2],
                               float values[2][3]) noexcept;
bool decode_look_target_row(const float value[3], std::uint32_t uid, LookAim& out,
                            bool& point_pending) noexcept;
bool decode_look_point_row(const float value[3], LookAim& out) noexcept;
bool valid_look_target_request(const double pose[7]) noexcept;

inline constexpr std::uint32_t kAttachOpDetach = 0, kAttachOpAttach = 1;
struct AttachRequest {
    std::uint32_t index = 0;
    std::uint32_t op = kAttachOpDetach;
    std::uint32_t parent = 0;
    std::uint32_t target = 0;
};
double encode_attach_request(const AttachRequest& request) noexcept;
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

bool decode(const RigWireBlock& block, PoseConfig& out);

}
