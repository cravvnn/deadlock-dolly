#pragma once
// Secondary motion for riggable characters: coat, hair and chain drape.
//
// Deadlock characters ship two kinds of secondary bones the engine moves at
// run time and a pure FK pose leaves stiff:
//
//   * Named chains: ordered parent -> child bones such as Abrams' book chain
//     (`chain_0..7`), his tail (`tail_0..13`, a ClothKind::Tail), hair, ponytails, braids,
//     scarves, capes, skirts, ribbons, tassels, belts, straps, ties, earrings
//     and sleeves. They hang off an ordinary body bone.
//   * Source 2 cloth nodes (`$cloth_*`): the particles of a model's cloth
//     sheet (a coat skirt, a cloak). Every one is a root bone that a clip
//     animates directly (Idle and Bind hold it in bind). A node needs a body
//     bone nearby (its anchor) and is linked to the nearest node above it,
//     which turns the sheet into hanging virtual chains. Sheet nodes rest on
//     their FK result and only move (no per-node swing), so the shared coat
//     triangles never fold.
//
// The solver runs after FK and the bone constraints, on the model-space pose
// the palette is built from, so an idle, a hand pose, a playing clip and any
// later pass all get the drape. It is a bounded damped spring: gravity,
// inertia from the character's own motion, wind, an angular spring back to
// each node's animated position (so a sag never compounds down a long chain
// and the authored hang holds at rest) and velocity damping, followed by a
// hard swing clamp and a rigid
// length projection (a chain never stretches, flips or emits NaN), the body
// keep-out, a teleport snap and a freeze that holds the drape relative to the
// body.
//
// Body collision and the coat's goal pose come from the model's own Source 2
// cloth description (PHYS -> m_pFeModel, read once per model path off the
// game thread): its tapered capsules and spheres on body bones, the rods
// between neighbouring sheet nodes and the control offsets that make each
// `$cloth` node follow the thighs, pelvis and spine it is skinned near. A
// model without authored shapes gets capsules fitted to its pelvis and legs,
// and sheet links between bind neighbours. Every node keeps the clearance it
// has in the bind pose, so nothing is pushed at rest; a penetrating sheet node
// leaves on the side of the shape it rests on (a front panel slides over the
// front of the thigh), then a few link passes carry its neighbours along.
//
// Nothing here touches Windows or the engine. A solve allocates only when a
// state first meets a rig.
#include "dolly_rig_pose.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dolly::rig {

inline constexpr std::size_t kMaxClothChains = 256;
inline constexpr std::size_t kMaxClothNodes = 768;
inline constexpr float kClothMaxSwingDeg = 65.0f;
inline constexpr float kClothTeleport = 64.0f;
inline constexpr float kClothMaxStep = 1.0f / 30.0f;
inline constexpr float kClothSubstep = 1.0f / 60.0f;
inline constexpr float kClothMaxSpeed = 3000.0f;
inline constexpr float kClothBreeze = 70.0f;
inline constexpr float kClothBreezeYaw = 30.0f;
inline constexpr int kClothSettleSteps = 24;
inline constexpr std::size_t kMaxClothColliders = 48;
inline constexpr std::size_t kMaxClothLinks = 16384;
inline constexpr std::size_t kMaxClothDrives = 8192;
inline constexpr std::size_t kMaxNodeDrives = 16;
inline constexpr int kClothDrapePasses = 4;
inline constexpr int kClothLinkPasses = 6;
inline constexpr float kClothMaxPush = 32.0f;
inline constexpr float kClothTailMaxSwingDeg = 30.0f;
inline constexpr float kClothFloorClearance = 0.75f;
inline constexpr float kClothDrapeSpring = 0.12f;

enum class ClothKind : std::uint8_t { Coat = 0, Hair, Chain, Tail, Count };

enum class ClothMode : std::uint8_t {
    Pinned = 0,
    Free,
};

struct ClothNode {
    int bone = -1;
    int parent = -1;
    ClothMode mode = ClothMode::Pinned;
    bool primary = false;
    bool sheet = false;
    int anchor = -1;
    float weight = 0.0f;
    ClothKind kind = ClothKind::Chain;
    float rest_dir[3]{};
    std::uint32_t key = 0;
    std::uint16_t mask = 0xFFFF;
    float radius = 0.5f;
    bool described = false;
    std::uint16_t drive_first = 0, drive_count = 0;
};

struct ClothCollider {
    int bone[2] = {-1, -1};
    float center[2][3]{};
    float radius[2]{};
    std::uint16_t mask = 0xFFFF;
    bool authored = false;
};

struct ClothStrayRadius {
    std::uint16_t node = 0;
    int ref_node = -1;
    int ref_bone = -1;
    float max_dist = 0.0f;
    float relaxation = 1.0f;
};

struct ClothStrayBox {
    std::uint16_t node = 0;
    int ref_node = -1;
    int ref_bone = -1;
    float min_v[3]{};
    float max_v[3]{};
    std::uint32_t flags = 0;
};

struct ClothSdfCollider {
    int bone = -1;
    std::uint16_t mask = 0xFFFF;
    float local_min[3]{};
    float local_max[3]{};
    float bounciness = 0.0f;
    std::uint32_t width = 0, height = 0, depth = 0;
    std::vector<float> distances;
    std::vector<std::uint16_t> allowed_nodes;
};

struct ClothSelfCollisionLayer {
    std::vector<std::uint16_t> nodes;
    float parent_reaction = 0.0f;
    std::uint32_t flags = 0;
};

struct ClothWindBasis {
    int x0 = -1, x1 = -1, y0 = -1, y1 = -1;
    bool valid = false;
};

struct ClothPhysicsParams {
    bool has_gravity_scale = false;
    float gravity_scale = 1.0f;
    bool has_windage = false;
    float windage = 0.0f;
    bool has_wind_drag = false;
    float wind_drag = 0.0f;
    bool has_vel_air_drag = false;
    float vel_air_drag = 0.0f;
    bool has_exp_air_drag = false;
    float exp_air_drag = 0.0f;
};

// Jiggle bone physical flags and parameters.
// Ported from ValveResourceFormat (MIT License, Copyright (c) 2015
// ValveResourceFormat Contributors): RubikonPhysics/Softbody/FeModel.cs and
// Renderer/Animation/JiggleBoneSolver.cs.
enum FeJiggleBoneFlags : std::uint32_t {
    kJiggleFlexible = 0x1u,
    kJiggleRigid = 0x2u,
    kJiggleYawConstraint = 0x4u,
    kJigglePitchConstraint = 0x8u,
    kJiggleAngleConstraint = 0x10u,
    kJiggleLengthConstraint = 0x20u,
    kJiggleBaseSpring = 0x40u,
    kJiggleInvertAxes = 0x80u,
    kJiggleCollision = 0x100u,
    kJiggleCollisionMask = 0x200u,
    kJiggleGoalFromSimulatedPose = 0x400u,
};

struct FeJiggleBone {
    std::uint32_t flags = 0;
    float length = 0.0f;
    float tip_mass = 0.0f;
    float yaw_stiffness = 0.0f;
    float yaw_damping = 0.0f;
    float pitch_stiffness = 0.0f;
    float pitch_damping = 0.0f;
    float along_stiffness = 0.0f;
    float along_damping = 0.0f;
    float angle_limit = 0.0f;
    float min_yaw = 0.0f;
    float max_yaw = 0.0f;
    float yaw_friction = 0.0f;
    float yaw_bounce = 0.0f;
    float min_pitch = 0.0f;
    float max_pitch = 0.0f;
    float pitch_friction = 0.0f;
    float pitch_bounce = 0.0f;
    float base_mass = 0.0f;
    float base_stiffness = 0.0f;
    float base_damping = 0.0f;
    float base_min_left = 0.0f;
    float base_max_left = 0.0f;
    float base_left_friction = 0.0f;
    float base_min_up = 0.0f;
    float base_max_up = 0.0f;
    float base_up_friction = 0.0f;
    float base_min_forward = 0.0f;
    float base_max_forward = 0.0f;
    float base_forward_friction = 0.0f;
    float radius0 = 0.0f;
    float radius1 = 0.0f;
    float point0[3]{};
    float point1[3]{};
    std::int32_t collision_mask = 0;
};

struct FeIndexedJiggleBone {
    int node = -1;
    int jiggle_parent = -1;
    FeJiggleBone jiggle{};
};

struct ClothJiggleEntry {
    int bone = -1;
    int parent = -1;
    FeJiggleBone jiggle{};
    std::vector<int> descendants;
};

struct ClothJiggleCollider {
    int bone = -1;
    float start[4]{};
    float end[4]{};
    std::int32_t collision_mask = 0;
};

struct ClothJiggleState {
    bool initialized = false;
    float base_pos[3]{};
    float base_last_pos[3]{};
    float base_vel[3]{};
    float base_acc[3]{};
    float tip_pos[3]{};
    float tip_vel[3]{};
    float tip_acc[3]{};
};

struct ClothLink {
    std::uint16_t a = 0, b = 0;
    float rest_length = 0.0f;
    float min_scale = 1.0f;
    float max_scale = 1.0f;
    float weight = 0.5f;
};

struct ClothDrive {
    int bone = -1;
    float offset[3]{};
    float alpha = -1.0f;
};

struct ClothContact {
    float slack = 0.0f;
    float side[3]{};
    bool active = false;
};

struct ClothRig {
    std::vector<ClothNode> nodes;
    std::vector<std::uint16_t> chain_first;
    std::vector<int> node_of;
    std::vector<int> carry;
    std::vector<ClothCollider> colliders;
    std::vector<ClothContact> contacts;
    std::vector<ClothLink> links;
    std::vector<ClothDrive> drives;
    std::vector<ClothStrayRadius> stray_radii;
    std::vector<ClothStrayBox> stray_boxes;
    std::vector<ClothSdfCollider> sdf_colliders;
    std::vector<ClothSelfCollisionLayer> self_collision_layers;
    std::vector<ClothWindBasis> wind_bases;
    ClothPhysicsParams physics{};
    std::vector<ClothJiggleEntry> jiggle_entries;
    std::vector<ClothJiggleCollider> jiggle_colliders;
    std::size_t bone_count = 0;
    std::uint32_t trees[std::size_t(ClothKind::Count)]{};
    std::uint32_t sheet_nodes = 0;
    std::uint32_t dropped = 0;
    bool authored_colliders = false;
    bool authored_links = false;
    std::uint32_t driven_nodes = 0;

    bool empty() const noexcept { return nodes.empty() && jiggle_entries.empty(); }
    const ClothContact& contact(std::size_t node, std::size_t collider) const noexcept {
        return contacts[node * colliders.size() + collider];
    }
    bool fits(const Skeleton& skeleton) const noexcept {
        return bone_count == skeleton.size() && node_of.size() == bone_count &&
               carry.size() == bone_count;
    }
    std::uint32_t pieces() const noexcept;
};

bool cloth_chain_name(std::string_view name) noexcept;
bool cloth_sheet_name(std::string_view name) noexcept;
// Never simulated whatever its parent: a core role bone, a finger, a face,
// twist, IK, offset, attachment, helper, weapon or effect bone.
bool cloth_excluded_name(std::string_view name) noexcept;
ClothKind cloth_kind(std::string_view name) noexcept;

inline constexpr std::size_t kMaxFeControls = 4096;
inline constexpr std::size_t kMaxFeRods = 25000;
inline constexpr std::size_t kMaxFeOffsets = 25000;

struct FeShape {
    std::uint16_t control = 0;
    float center[2][3]{};
    float radius[2]{};
    std::uint16_t mask = 0xFFFF;
    bool capsule = false;
    std::vector<std::uint16_t> nodes;
};
struct FeRod {
    std::uint16_t a = 0, b = 0;
    float min_length = 0.0f, max_length = 0.0f;
    float weight = 0.5f;
};
struct FeOffset {
    std::uint16_t parent = 0, child = 0;
    float alpha = -1.0f;
};
struct FeAnimStrayRadius {
    std::uint16_t node[2]{};
    float max_dist = 0.0f;
    float relaxation = 1.0f;
};
struct FeNodeStrayBox {
    std::uint16_t node[2]{};
    float min_v[3]{};
    float max_v[3]{};
    std::uint32_t flags = 0;
};
struct FeTaperedCapsuleStretch {
    std::uint16_t node[2]{};
    float radius[2]{};
    std::uint16_t mask = 0xFFFF;
};
struct FeSdfRigid {
    std::uint16_t control = 0;
    std::uint16_t mask = 0xFFFF;
    float local_min[3]{};
    float local_max[3]{};
    float bounciness = 0.0f;
    std::uint32_t width = 0, height = 0, depth = 0;
    std::vector<float> distances;
    std::vector<std::uint16_t> nodes;
};
struct FeSelfCollisionLayer {
    std::string name;
    std::vector<std::uint16_t> nodes;
    float parent_reaction = 0.0f;
    std::uint32_t flags = 0;
    std::vector<std::uint32_t> end_idx;
};
struct FeWindBase {
    std::uint16_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
};
struct ClothFeModel {
    std::vector<std::string> controls;
    std::vector<std::uint16_t> masks;
    std::vector<float> radii;
    std::vector<FeShape> shapes;
    std::vector<FeRod> rods;
    std::vector<FeOffset> offsets;
    std::vector<FeAnimStrayRadius> anim_stray_radii;
    std::vector<FeNodeStrayBox> node_stray_boxes;
    std::vector<FeTaperedCapsuleStretch> tapered_capsule_stretches;
    std::vector<FeSdfRigid> sdf_rigids;
    std::vector<FeSelfCollisionLayer> self_collision_layers;
    std::vector<FeWindBase> dyn_node_wind_bases;
    std::vector<FeIndexedJiggleBone> jiggle_bones;
    bool has_windage = false;
    float windage = 0.0f;
    bool has_wind_drag = false;
    float wind_drag = 0.0f;
    bool has_default_gravity_scale = false;
    float default_gravity_scale = 1.0f;
    bool has_default_vel_air_drag = false;
    float default_vel_air_drag = 0.0f;
    bool has_default_exp_air_drag = false;
    float default_exp_air_drag = 0.0f;
    std::uint32_t static_nodes = 0;
    std::uint32_t skipped = 0;

    bool empty() const noexcept { return controls.empty(); }
};

using ClothResourceReader = std::function<bool(const std::string&, std::vector<std::uint8_t>&)>;

bool load_cloth_fe(const std::uint8_t* data, std::size_t size, ClothFeModel& out,
                   std::string* error = nullptr, const ClothResourceReader* reader = nullptr);

ClothRig build_cloth_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                         const std::vector<char>* constrained = nullptr,
                         const ClothFeModel* fe = nullptr,
                         const std::vector<BoneTransform>* rest = nullptr);

bool cloth_goals(const ClothRig& rig, const std::vector<BoneTransform>& model,
                 std::vector<float>& out);
float cloth_depth(const ClothRig& rig, const std::vector<BoneTransform>& model,
                  std::size_t node, std::size_t collider) noexcept;

struct ClothState {
    std::vector<float> position;
    std::vector<float> velocity;
    std::vector<Quat> hold;
    std::vector<Quat> segment;
    float root[3]{};
    double clock = 0.0;
    bool valid = false;
    bool settled = false;
    std::uint32_t snaps = 0;
    std::vector<float> target;
    std::vector<Quat> rest_rot;
    std::vector<float> rest_scale;
    std::vector<Quat> turn;
    std::vector<char> kinematic;
    std::vector<BoneTransform> world;
    std::vector<float> goal;
    std::vector<float> shapes;
    std::vector<float> drape;
    std::vector<float> exits;
    std::vector<float> rot_fit;
    float floor = 0.0f;
    std::vector<float> last_target;
    std::vector<ClothJiggleState> jiggle_states;
    std::vector<BoneTransform> jiggle_animated;
    std::vector<BoneTransform> jiggle_inv_animated;
    std::vector<char> jiggle_has_inv;
    std::vector<ClothJiggleCollider> jiggle_world_colliders;

    void reset() noexcept {
        valid = false;
        settled = false;
        for (ClothJiggleState& js : jiggle_states)
            js.initialized = false;
    }
};

// Runtime CNmClothEvent modulation override applied on top of ClothSettings.
struct ClothEventOverride {
    bool has_enabled = false;
    bool enabled = true;
    float stiffness_scale = 1.0f;
    float damping_scale = 1.0f;
};

struct ClothEnvironment {
    float wind[3]{};
    float gust = 1.0f;
};
ClothEnvironment cloth_environment(bool weather_on, float direction_deg, float speed,
                                   float gusts) noexcept;

struct ClothStep {
    float dt = 0.0f;
    bool cut = false;
    const Pose* pose = nullptr;
    const ClothEventOverride* event_override = nullptr;
};

inline bool cloth_shot_cut(bool shot_live, double shot, bool last_from_shot,
                           double last_shot) noexcept {
    return shot_live && (!last_from_shot || shot < last_shot);
}

inline float cloth_step_seconds(bool shot_live, double shot, bool replay_moving,
                                double replay_step, double now, bool last_from_shot,
                                double last_shot, double last_wall, bool same_tick,
                                double timescale = 1.0) noexcept {
    auto clamp = [](double v) { return float(v < 0.0 ? 0.0 : (v > 0.25 ? 0.25 : v)); };
    if (shot_live)
        return cloth_shot_cut(shot_live, shot, last_from_shot, last_shot)
                   ? 0.0f
                   : clamp(shot - last_shot);
    if (replay_moving)
        return same_tick ? 0.0f : clamp(replay_step);
    if (!(timescale > 0.0) || !(timescale < 1e9))
        timescale = 1.0;
    return last_wall < 0.0 ? 0.0f : clamp((now - last_wall) * timescale);
}

bool apply_cloth(const ClothRig& rig, const ClothSettings& settings,
                 const ClothEnvironment& environment, const ClothStep& step,
                 const BoneTransform& root, std::vector<BoneTransform>& model,
                 ClothState& state) noexcept;

bool evaluate_jiggle_bones(const ClothRig& rig, const BoneTransform& root, float time_step,
                           std::vector<BoneTransform>& model, ClothState& state,
                           float stiffness_scale = 1.0f,
                           float damping_scale = 1.0f) noexcept;

Quat rotation_between(const float from[3], const float to[3]) noexcept;
bool clamp_swing(const float rest[3], float to[3], float max_rad) noexcept;
BoneTransform inverse_transform(const BoneTransform& t) noexcept;
void tapered_nearest(const float p[3], const float a[3], float ra, const float b[3], float rb,
                     float center[3], float& radius) noexcept;

}
