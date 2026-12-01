#pragma once
// Secondary motion for riggable characters: coat, hair and chain drape.
//
// Deadlock characters ship two kinds of secondary bones the engine moves at
// run time and a pure FK pose leaves stiff:
//
//   * Named chains: ordered parent -> child bones such as Abrams' book chain
//     (`chain_0..7`), his coat tail (`tail_0..13`), hair, ponytails, braids,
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
// length projection (a chain never stretches, flips or emits NaN), a light
// pelvis / torso / leg keep-out, a teleport snap and a freeze that holds the
// drape relative to the body.
//
// Nothing here touches Windows or the engine. A solve allocates only when a
// state first meets a rig.
#include "dolly_rig_pose.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace dolly::rig {

inline constexpr std::size_t kMaxClothChains = 256;
inline constexpr std::size_t kMaxClothNodes = 768;
inline constexpr float kClothMaxSwingDeg = 65.0f;    // per segment, from its carried rest
inline constexpr float kClothTeleport = 64.0f;       // root jump (units) that snaps to rest
inline constexpr float kClothMaxStep = 1.0f / 30.0f;  // longest accepted tick (seconds)
inline constexpr float kClothSubstep = 1.0f / 60.0f;  // longest integration step
inline constexpr float kClothMaxSpeed = 3000.0f;     // units per second, any node
inline constexpr float kClothBreeze = 70.0f;         // units per second without weather
inline constexpr float kClothBreezeYaw = 30.0f;      // degrees, game yaw convention
inline constexpr int kClothSettleSteps = 24;         // steps a snap settles for

// What a piece of secondary motion is, for the drawer's summary.
enum class ClothKind : std::uint8_t { Coat = 0, Hair, Chain, Count };

enum class ClothMode : std::uint8_t {
    Pinned = 0,  // rigid: its carried rest position (a chain root, a branch)
    Free,        // a simulated particle on a segment from its parent node
};

struct ClothNode {
    int bone = -1;
    int parent = -1;  // node index, -1 for a tree root
    ClothMode mode = ClothMode::Pinned;
    // The segment parent -> this node turns the parent (its first child in
    // chain order); other children ride the parent's turn.
    bool primary = false;
    // A `$cloth` node; `anchor` is the nearest body bone (the bone's parent
    // for a chain node).
    bool sheet = false;
    int anchor = -1;
    float weight = 0.0f;  // 0 at a tree root .. 1 at its deepest node
    std::uint32_t key = 0;  // bone_key of the bone (user overrides)
};

struct ClothCapsule {
    int a = -1, b = -1;  // bones whose world origins bound the segment
    float radius = 0.0f; // model units at root scale 1
};

struct ClothRig {
    std::vector<ClothNode> nodes;           // parents first, chain order
    std::vector<std::uint16_t> chain_first;  // first node of each chain
    std::vector<int> node_of;               // per bone: node index or -1
    // Per bone: the node whose turn carries a non-simulated descendant of a
    // simulated bone (an excluded helper under a chain), else -1.
    std::vector<int> carry;
    std::vector<ClothCapsule> capsules;
    std::size_t bone_count = 0;
    std::uint32_t trees[std::size_t(ClothKind::Count)]{};  // pieces per kind
    std::uint32_t sheet_nodes = 0;
    std::uint32_t dropped = 0;  // trees left out by kMaxClothNodes / kMaxClothChains

    bool empty() const noexcept { return nodes.empty(); }
    bool fits(const Skeleton& skeleton) const noexcept {
        return bone_count == skeleton.size() && node_of.size() == bone_count &&
               carry.size() == bone_count;
    }
    std::uint32_t pieces() const noexcept;
};

// The name rules alone (exposed for tests): a secondary-chain keyword in one
// of the name's tokens, with a chain index or `_end`.
bool cloth_chain_name(std::string_view name) noexcept;
bool cloth_sheet_name(std::string_view name) noexcept;
// Never simulated whatever its parent: a core role bone, a finger, a face,
// twist, IK, offset, attachment, helper, weapon or effect bone.
bool cloth_excluded_name(std::string_view name) noexcept;

// Detect the secondary chains of `bind` (the model's bind skeleton) with its
// classifier output. `constrained` (optional, one flag per bone) marks bone
// constraint slaves, which are never simulated. Deterministic; bounded by
// kMaxClothNodes and kMaxClothChains (whole trees are dropped, in skeleton
// order). An invalid skeleton or a size mismatch returns an empty rig.
ClothRig build_cloth_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                         const std::vector<char>* constrained = nullptr);

// Per-character simulation state. World-space node positions and velocities,
// each node's turn relative to its carried rest frame (what Freeze holds),
// the root position of the last solve and the wind clock.
struct ClothState {
    std::vector<float> position;  // 3 per node
    std::vector<float> velocity;  // 3 per node
    std::vector<Quat> hold;       // per node: local swing toward its primary child
    // Per node: a free branch node's own segment turn (sheet nodes that are
    // not their parent's first child), relative to the parent's frame.
    std::vector<Quat> segment;
    float root[3]{};
    double clock = 0.0;
    bool valid = false;
    bool settled = false;  // every node at rest and no wind: no need to tick
    std::uint32_t snaps = 0;
    // Scratch (no allocation per solve).
    std::vector<float> target;      // 3 per node: animated world position
    std::vector<Quat> rest_rot;     // per node: animated world rotation
    std::vector<float> rest_scale;  // per node
    std::vector<Quat> turn;         // per node: world turn applied to its frame
    std::vector<char> kinematic;
    std::vector<BoneTransform> world;

    void reset() noexcept {
        valid = false;
        settled = false;
    }
};

struct ClothEnvironment {
    // Steady wind in world units per second (blowing toward), before the
    // character's `wind` amount. Weather off: a light breeze.
    float wind[3]{};
    float gust = 1.0f;  // weather gust amount (0..2.5); 1 for the breeze
};
// The wind a scene shows: the weather's direction and speed when weather is
// on, else kClothBreeze toward kClothBreezeYaw.
ClothEnvironment cloth_environment(bool weather_on, float direction_deg, float speed,
                                   float gusts) noexcept;

struct ClothStep {
    float dt = 0.0f;           // seconds since the last solve (clamped to kClothMaxStep)
    bool cut = false;          // a clip cut or base change: snap and settle
    const Pose* pose = nullptr;  // its bone overrides keep their bones kinematic
};

// Run the secondary pass on `model` (one model-space transform per bone, the
// FK + constraint result) for a character at `root`. With settings.enabled
// false (or an empty rig) nothing changes and the state resets. With freeze
// on the held drape is replayed on the current pose. Returns false, leaving
// `model` untouched and the state reset, for a rig that does not fit, a
// non-finite input or a non-finite result.
bool apply_cloth(const ClothRig& rig, const ClothSettings& settings,
                 const ClothEnvironment& environment, const ClothStep& step,
                 const BoneTransform& root, std::vector<BoneTransform>& model,
                 ClothState& state) noexcept;

// ----- Kernels (exposed for tests) -------------------------------------------

// The shortest rotation taking direction `from` onto `to` (identity for a
// degenerate input).
Quat rotation_between(const float from[3], const float to[3]) noexcept;
// `to` turned back toward `rest` so the angle between them is at most
// `max_rad`; returns whether it was clamped. Both need not be unit length.
bool clamp_swing(const float rest[3], float to[3], float max_rad) noexcept;
// The inverse of a uniform-scale CTransform.
BoneTransform inverse_transform(const BoneTransform& t) noexcept;

}  // namespace dolly::rig
