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
inline constexpr float kClothMaxSwingDeg = 65.0f;    // per segment, from its carried rest
inline constexpr float kClothTeleport = 64.0f;       // root jump (units) that snaps to rest
inline constexpr float kClothMaxStep = 1.0f / 30.0f;  // longest accepted tick (seconds)
inline constexpr float kClothSubstep = 1.0f / 60.0f;  // longest integration step
inline constexpr float kClothMaxSpeed = 3000.0f;     // units per second, any node
inline constexpr float kClothBreeze = 70.0f;         // units per second without weather
inline constexpr float kClothBreezeYaw = 30.0f;      // degrees, game yaw convention
inline constexpr int kClothSettleSteps = 24;         // steps a snap settles for
inline constexpr std::size_t kMaxClothColliders = 48;  // body shapes per rig
inline constexpr std::size_t kMaxClothLinks = 16384;   // sheet links per rig
inline constexpr std::size_t kMaxClothDrives = 8192;   // goal terms per rig
inline constexpr std::size_t kMaxNodeDrives = 16;      // goal terms per node
inline constexpr int kClothDrapePasses = 4;          // push-out + link rounds per solve
inline constexpr int kClothLinkPasses = 6;           // link sweeps per round
inline constexpr float kClothMaxPush = 32.0f;        // units a drape may move a node
inline constexpr float kClothTailMaxSwingDeg = 30.0f;  // an anatomical tail: muscle, not cloth
inline constexpr float kClothFloorClearance = 0.75f;   // units a node keeps over the floor
// A driven sheet segment the body has tilted away from its bind direction
// keeps this share of its goal spring, so gravity drapes it (a coat falls
// off the thighs of a character lying down instead of standing up rigidly).
inline constexpr float kClothDrapeSpring = 0.12f;

// What a piece of secondary motion is, for the drawer's summary. A Tail is an
// anatomical one (`tail_N`, Calico's `cat_tail_N`, a pet's `owl_tail_N`):
// muscle, not cloth, simulated only with ClothSettings::tails on. A coat's
// tail (`coattail_N`, `jacket_tail_N`, `cloak_tail_N`) stays a Coat.
enum class ClothKind : std::uint8_t { Coat = 0, Hair, Chain, Tail, Count };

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
    ClothKind kind = ClothKind::Chain;  // its tree's kind (a sheet node: Coat)
    // Bind direction parent -> this node, model space at scale 1 (zero at a
    // root): how far the body has tilted a driven sheet segment.
    float rest_dir[3]{};
    std::uint32_t key = 0;  // bone_key of the bone (user overrides)
    std::uint16_t mask = 0xFFFF;  // FE tree collision mask
    float radius = 0.5f;          // collision radius, model units at scale 1
    bool described = false;       // a control of the model's FE description
    std::uint16_t drive_first = 0, drive_count = 0;  // goal terms (sheet nodes)
};

// A body shape: a tapered capsule (two spheres and the hull between them) or
// a sphere (both ends the same). Each end sits in a bone's frame: an authored
// FE shape has both on its control bone; a fitted limb spans two joints.
struct ClothCollider {
    int bone[2] = {-1, -1};
    float center[2][3]{};  // in each bone's frame, model units at scale 1
    float radius[2]{};
    std::uint16_t mask = 0xFFFF;  // FE nCollisionMask
    bool authored = false;        // from the model's FE description
};

// A distance range between two sheet nodes (FE m_Rods, or fitted bind
// neighbours) that the drape pass keeps after a push-out. The authored range
// is a fraction of a length: of the shorter of the two nodes' goal distance
// and their bind length for its low end, of the longer for its high end. Both
// the sheet's goal shape and its bind shape satisfy it, so a link only ever
// carries the neighbours of a pushed node along (no spike, no tear).
struct ClothLink {
    std::uint16_t a = 0, b = 0;  // node indices
    float rest_length = 0.0f;    // bind distance, model units at scale 1
    float min_scale = 1.0f;      // shortest, as a fraction of the shorter length
    float max_scale = 1.0f;      // longest, as a fraction of the longer length
    float weight = 0.5f;         // share of a correction that moves `a`
};

// One term of a sheet node's goal (FE m_CtrlOffsets, then m_CtrlSoftOffsets):
// a body bone and the node's bind position in that bone's frame. A hard term
// sets the goal; a soft one keeps `alpha` of it and blends in the rest.
struct ClothDrive {
    int bone = -1;
    float offset[3]{};
    float alpha = -1.0f;  // < 0: hard
};

// A node against a body shape: whether they collide and the node's bind pose
// relation to the shape. An authored shape meets the nodes the FE
// description simulates (by mask or vertex map); a fitted shape meets every
// other node (all of them when the model authors no shapes).
struct ClothContact {
    float slack = 0.0f;  // bind / rest overlap it may keep (model units at scale 1)
    float side[3]{};     // bind direction shape -> node, in bone[0]'s frame
    bool active = false;
};

struct ClothRig {
    std::vector<ClothNode> nodes;           // parents first, chain order
    std::vector<std::uint16_t> chain_first;  // first node of each chain
    std::vector<int> node_of;               // per bone: node index or -1
    // Per bone: the node whose turn carries a non-simulated descendant of a
    // simulated bone (an excluded helper under a chain), else -1.
    std::vector<int> carry;
    std::vector<ClothCollider> colliders;
    std::vector<ClothContact> contacts;  // node-major: nodes x colliders
    std::vector<ClothLink> links;
    std::vector<ClothDrive> drives;
    std::size_t bone_count = 0;
    std::uint32_t trees[std::size_t(ClothKind::Count)]{};  // pieces per kind
    std::uint32_t sheet_nodes = 0;
    std::uint32_t dropped = 0;  // trees left out by kMaxClothNodes / kMaxClothChains
    // Taken from the model's FE description (else fitted).
    bool authored_colliders = false;
    bool authored_links = false;
    std::uint32_t driven_nodes = 0;  // sheet nodes with an FE goal

    bool empty() const noexcept { return nodes.empty(); }
    const ClothContact& contact(std::size_t node, std::size_t collider) const noexcept {
        return contacts[node * colliders.size() + collider];
    }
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
// The kind a piece rooted at `name` counts as (Hair, Coat, Tail, else Chain).
ClothKind cloth_kind(std::string_view name) noexcept;

// ----- Source 2 cloth description ----------------------------------------------------

inline constexpr std::size_t kMaxFeControls = 4096;
inline constexpr std::size_t kMaxFeRods = 25000;
inline constexpr std::size_t kMaxFeOffsets = 25000;

// The parts of a model's PhysFeModelDesc_t the drape uses, by control index
// (m_CtrlName). Lengths are model units.
struct FeShape {
    std::uint16_t control = 0;  // nNode: the control whose frame holds the centres
    float center[2][3]{};
    float radius[2]{};
    std::uint16_t mask = 0xFFFF;
    bool capsule = false;              // m_TaperedCapsuleRigids (else m_SphereRigids)
    std::vector<std::uint16_t> nodes;  // a vertex-map selection (empty: by mask)
};
struct FeRod {
    std::uint16_t a = 0, b = 0;
    float min_length = 0.0f, max_length = 0.0f;
    float weight = 0.5f;  // flWeight0
};
struct FeOffset {
    std::uint16_t parent = 0, child = 0;
    float alpha = -1.0f;  // < 0: m_CtrlOffsets (hard); else m_CtrlSoftOffsets flAlpha
};
struct ClothFeModel {
    std::vector<std::string> controls;  // m_CtrlName
    std::vector<std::uint16_t> masks;   // per control (m_TreeCollisionMasks; static: 0)
    std::vector<float> radii;           // per control (m_NodeCollisionRadii)
    std::vector<FeShape> shapes;
    std::vector<FeRod> rods;
    std::vector<FeOffset> offsets;      // hard rows first, then soft, authored order
    std::uint32_t static_nodes = 0;
    std::uint32_t skipped = 0;          // boxes, planes and malformed rows left out

    bool empty() const noexcept { return controls.empty(); }
};

// Reads a compiled resource by VPK path ("models/x.vphys_c").
using ClothResourceReader = std::function<bool(const std::string&, std::vector<std::uint8_t>&)>;

// The cloth description of a whole `.vmdl_c`: its embedded PHYS block or,
// through `reader`, the `.vphys_c` its DATA block references. True with an
// empty description for a model without cloth; false (with `error`) for an
// unreadable resource or a malformed description. Bounded by kMaxFeControls,
// kMaxFeRods, kMaxFeOffsets and kMaxClothColliders; never throws.
bool load_cloth_fe(const std::uint8_t* data, std::size_t size, ClothFeModel& out,
                   std::string* error = nullptr, const ClothResourceReader* reader = nullptr);

// Detect the secondary chains of `bind` (the model's bind skeleton) with its
// classifier output. `constrained` (optional, one flag per bone) marks bone
// constraint slaves, which are never simulated. `fe` (optional) binds the
// model's cloth description by control name: its body shapes, rods, node
// masks and radii and the sheet goals; without it (or without authored
// shapes) capsules are fitted to the pelvis and legs. `rest` (optional, one
// model-space transform per bone) is the pose the character stands in (its
// idle, FK + constraints): a node keeps any overlap with a shape it has there
// as well as in the bind pose, so the rest pose is never pushed. Deterministic;
// bounded by kMaxClothNodes, kMaxClothChains (whole trees are dropped, in
// skeleton order), kMaxClothColliders, kMaxClothLinks and kMaxClothDrives. An
// invalid skeleton or a size mismatch returns an empty rig.
ClothRig build_cloth_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                         const std::vector<char>* constrained = nullptr,
                         const ClothFeModel* fe = nullptr,
                         const std::vector<BoneTransform>* rest = nullptr);

// The goal of every node (3 floats per node, model space): a driven sheet
// node's FE goal on `model`, every other node's own `model` position. False
// for a rig that does not fit `model`.
bool cloth_goals(const ClothRig& rig, const std::vector<BoneTransform>& model,
                 std::vector<float>& out);
// How far node `node`'s bone in `model` sits inside collider `collider`'s
// allowed shell (its radius plus the node's, less the bind clearance), in
// model units: <= 0 when clear or when the pair never collides.
float cloth_depth(const ClothRig& rig, const std::vector<BoneTransform>& model,
                  std::size_t node, std::size_t collider) noexcept;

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
    std::vector<float> goal;    // 3 per node: what it shows at rest (a driven node's FE goal)
    std::vector<float> shapes;  // 12 per collider: end a, radius a, end b, radius b, frame
    std::vector<float> drape;   // 3 per node: the output after push-out and links
    std::vector<float> exits;   // 3 per collider: the side a buried panel leaves by
    std::vector<float> rot_fit;  // 9 per node: sheet neighbourhood covariance (rotation fit)
    float floor = 0.0f;          // world height nothing simulated sinks below
    std::vector<float> last_target;  // 3 per node: the targets of the last solve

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

// A camera shot that starts (the previous step had no shot) or jumps back
// cuts the drape: it snaps to rest and its wind clock restarts, so every pass
// of a fixed-step export starts from the same state.
inline bool cloth_shot_cut(bool shot_live, double shot, bool last_from_shot,
                           double last_shot) noexcept {
    return shot_live && (!last_from_shot || shot < last_shot);
}

// The seconds one cloth step advances. A live shot steps by shot seconds
// (zero on its first frame or a jump back), a moving replay by the replay's
// own step (once per tick), and only paused interactive editing by the wall
// clock, scaled by `timescale` (the Stage timescale; 1 on a replay). Always
// within [0, 0.25].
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

// Run the secondary pass on `model` (one model-space transform per bone, the
// FK + constraint result) for a character at `root`. With settings.enabled
// false (or an empty rig) nothing changes and the state resets. With freeze
// on the held drape is replayed on the current pose. A driven sheet
// simulates around its FE goal (the body-relative coat), so gravity, the
// body shapes and the floor (the root's height, or the lowest body bone when
// that sits lower) drape it; each sheet node turns with its neighbourhood.
// Anatomical tails (ClothKind::Tail) keep their FK pose exactly unless
// settings.tails is on. Returns false, leaving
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
// The sphere of the tapered capsule a (radius ra) .. b (radius rb) nearest to
// `p` along the hull: its centre and radius (a sphere when a == b).
void tapered_nearest(const float p[3], const float a[3], float ra, const float b[3], float rb,
                     float center[3], float& radius) noexcept;

}  // namespace dolly::rig
