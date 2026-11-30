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
//
// Rotation convention. Model space is Source: +X forward, +Y left, +Z up (the
// hero bind poses face +X). A bone override (pitch, yaw, roll) in degrees is a
// rotation about the model +Y, +Z and +X axes (applied roll, then pitch, then
// yaw) around the bone's own pivot. The axes are the bind-pose model axes as
// carried by the bone's posed parent, so an elbow bend follows a raised arm.
// Positive pitch leans forward, positive yaw turns left.
#include <array>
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
    Other,
    Count
};
inline constexpr const char* kRegionLabels[] = {"Head",      "Torso",    "Left arm", "Right arm",
                                                "Left leg",  "Right leg", "Other"};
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
};

// Classify one bone from its own name only.
BoneClass classify_name(std::string_view name) noexcept;
// Classify a whole skeleton: names first, then every unclassified bone takes
// its parent's region and side (hair under the head is Head, a knee plate under
// the left leg is Left leg). Returns one entry per bone.
std::vector<BoneClass> classify(const Skeleton& skeleton);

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

// Base layer under the quick controls and bone overrides.
enum class Preset : std::uint8_t { Bind = 0, Idle = 1, Count };

struct Pose {
    std::array<float, kControlCount> controls{};
    std::vector<BoneOverride> bones;
    Preset preset = Preset::Bind;

    // No controls, no overrides and the bind base.
    bool empty() const noexcept;
    // Any quick control or bone override (the base preset is not an edit).
    bool edited() const noexcept;
    const BoneAngles* find(std::uint32_t key) const noexcept;
    // Insert, replace or (all-zero) erase one override; angles are clamped to
    // +/-kBoneAngleLimit and non-finite values are rejected.
    bool set_bone(std::uint32_t key, BoneAngles angles);
    bool set_control(Control control, float degrees) noexcept;
};

// Every bone's model-space rotation delta for `pose`: the quick controls
// distributed over the rig map, then the deep per-bone overrides.
std::vector<Quat> pose_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose);

// Model-space FK. `deltas` may be empty (bind pose) or one per bone. Returns
// false for an invalid skeleton or a size mismatch; `out` is then untouched.
bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 std::vector<BoneTransform>& out);
// World-space bone matrices: root * model[i], with the engine's uniform-scale
// CTransform concatenation and matrix layout. `out` must hold size() entries.
bool solve_world(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const BoneTransform& root, Matrix3x4* out, std::size_t out_count);

// ----- Idle pose presets ---------------------------------------------------------
// One bone of a bundled preset: its absolute bone-local transform (the first
// frame of the hero's stand idle clip), keyed like a bone override.
struct PresetBone {
    std::uint32_t key;
    float rotation[4];  // x, y, z, w
    float position[3];  // Source units, parent space
};
struct PresetEntry {
    const char* model;  // lowercase "models/.../x.vmdl"
    const char* slug;
    std::uint32_t first;
    std::uint32_t count;
};
// Every bundled idle preset, sorted by model path.
const PresetEntry* idle_presets(std::size_t& count) noexcept;
const PresetBone* preset_bones(const PresetEntry& entry) noexcept;
// The idle preset of a model path ("models/heroes_staging/haze/haze.vmdl_c",
// either slash, any case, with or without "_c"), or null. Binary search, no I/O.
const PresetEntry* find_idle_preset(std::string_view model) noexcept;
// `bind` with each matching bone's local swapped for the preset's (rotation and
// position; the bind scale stays). Returns how many bones matched; fewer than
// half of the preset (a different skeleton) or an invalid result returns 0 and
// leaves `out` untouched.
std::size_t apply_preset(const Skeleton& bind, const PresetBone* bones, std::size_t count,
                         Skeleton& out);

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
// anatomical role bones only). Helpers only appear under Other. Capped, with
// role and non-helper bones first, then skeleton order.
inline constexpr std::size_t kMaxBoneHandles = 48;
std::vector<int> handle_bones(const std::vector<BoneClass>& classes, Region region,
                              std::size_t cap = kMaxBoneHandles);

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
enum class ViewportClick : std::uint8_t { None = 0, Chrome, Drag, Gizmo, Bone, Object };
ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int bone_dot,
                            int object_marker) noexcept;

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
// One seqlocked block in the Scene sandbox page (dolly_protocol.hpp
// kEditorSceneRigOffset), between the DLYSCN01 rows and the status tail:
//   header <8s4I>  magic "DLYRIG01", sequence, abi=1, count, reserved=0
//   row    <2I3f>  uid, key, value[3]
// key < kControlCount: quick control, value[0] = degrees (value[1..2] = 0).
// key with bit 31: bone override, value = pitch, yaw, roll degrees.
// key == kPresetKey: base preset, value[0] = Preset id (value[1..2] = 0); one
// row per character however many bones the preset moves.
inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'R', 'I', 'G', '0', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kWireMaxRows = 152;
inline constexpr std::uint32_t kPresetKey = 0x100;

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
static_assert(sizeof(RigWireBlock) == 3064, "DLYRIG01 block is 3064 bytes");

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
