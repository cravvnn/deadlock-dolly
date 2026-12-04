#pragma once
// Authored bone constraints for riggable characters.
//
// A Deadlock character model (`.vmdl_c`) carries, in the key-value text of its
// DATA block (m_modelInfo.m_keyValueText), a `BoneConstraintList`: the helper
// bones the engine drives after animation every frame. Forearm and upper-arm
// twist bones follow the hand and shoulder (CTiltTwistConstraint), elbow and
// knee helpers take half the joint's turn (COrientConstraint), scapulae aim at
// the arm (CAimConstraint), collar and pocket bones blend between two parents
// (CParentConstraint) and a few chain ends follow points (CPointConstraint).
// Pure FK leaves every one of those bones at its bind pose, so a twisted hand
// pinches its wrist skin like a candy wrapper. This module reads the list,
// binds it to a skeleton and evaluates it on a model-space pose.
//
//   * Reading: the compiled model's DATA block (binary KV3) and the KV3 text
//     inside it, with a bounded parser that rejects or skips malformed input
//     instead of failing the character. Single-bone attachments (MDAT
//     m_attachments) resolve constraint targets that name an attachment.
//   * Binding: bone hashes are Source 2's lowercase MurmurHash2 string token
//     (seed 0x31415926). A constraint whose slave or target is missing from the
//     skeleton is disabled on its own, as the engine does, and an unknown class
//     (Bebop's CBoneConstraintPoseSpaceBone) is skipped. Authored order is kept,
//     repeated entries included: each evaluates again on the updated pose.
//   * Fallback twists: a character that ships `_TWIST` bones but no authored
//     tilt/twist rules gets the standard Source 2 twist chain synthesized.
//   * Evaluation: the five runtime classes on model-space CTransforms, each
//     carrying its slave's descendants. Tilt/twist keeps a continuous angle so a
//     playing clip never snaps across +/-180 degrees.
//
// Nothing here touches Windows or the engine, and nothing allocates while
// evaluating except on the first solve of a new skeleton.
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_pose.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dolly::rig {

// Source 2 string token of a bone or attachment name: MurmurHash2 over the
// ASCII-lowercased bytes, seed 0x31415926 (the m_nBoneHash values).
std::uint32_t bone_hash(std::string_view name) noexcept;

// ----- Authored definitions ---------------------------------------------------

enum class ConstraintKind : std::uint8_t { TiltTwist = 0, Orient, Aim, Point, Parent, Count };
inline constexpr const char* kConstraintClass[] = {"CTiltTwistConstraint", "COrientConstraint",
                                                   "CAimConstraint", "CPointConstraint",
                                                   "CParentConstraint"};
static_assert(sizeof(kConstraintClass) / sizeof(kConstraintClass[0]) ==
                  std::size_t(ConstraintKind::Count),
              "One class name per kind");

// A bone (or attachment) a constraint reads or writes, keyed by token.
struct ConstraintBone {
    std::uint32_t hash = 0;  // bone_hash(name) when the record names it
    std::string name;        // m_sName, often empty
    bool attachment = false;
    float weight = 1.0f;
    // Targets only: the offset composed onto the target (m_vOffset,
    // m_qOffset). A tilt/twist target's offset is its bind-local rotation.
    float offset_position[3]{};
    Quat offset_rotation{};
};

struct ConstraintDef {
    ConstraintKind kind = ConstraintKind::Orient;
    ConstraintBone slave;
    std::vector<ConstraintBone> targets;  // 1 or 2
    // Tilt/twist: the twist axis of the target and of the slave (0 X, 1 Y, 2 Z).
    int target_axis = 0;
    int slave_axis = 0;
    // Aim: up mode (0 target rotation, 1 model vector, 2 target position,
    // 3 parent rotation), its vector and the aim offset rotation.
    int up_type = 3;
    float up_vector[3]{0.0f, 0.0f, 1.0f};
    Quat aim_offset{};
    // Synthesized fallback twist (never authored): the slave's own bind-local
    // rotation, so a twist bone that does not sit at identity under its parent
    // keeps its rest frame. Identity for every authored rule.
    bool synthesized = false;
    Quat slave_base{};
};

// A single-influence model attachment (MDAT m_attachments).
struct ModelAttachment {
    std::string name;
    std::uint32_t hash = 0;
    std::string influence;  // the one bone it rides
    float position[3]{};
    Quat rotation{};
};

// ----- Muzzle sockets ---------------------------------------------------------------
// Where the gun a character holds fires from. Deadlock heroes carry a
// `muzzle_flash` or `muzzle_fx` attachment (a few dual wielders add
// `muzzle_flash_l` / `_r`, `_left` / `_right`), each riding one bone with an
// authored offset and rotation whose +X runs along the barrel. Stage FX cues
// anchored to Muzzle ride that frame.
enum class Muzzle : std::uint8_t { Main = 0, Left, Right, Count };
inline constexpr std::size_t kMuzzleCount = std::size_t(Muzzle::Count);

// One picked attachment (`valid` false when the model has none for that slot).
struct MuzzleSocket {
    bool valid = false;
    std::string name;
    std::string influence;
    float position[3]{};
    Quat rotation{};
};

// A socket bound to a skeleton: the bone it rides and its frame on that bone.
// `authored` false is a fallback (a weapon or muzzle bone found by name, no
// offset); `bone` -1 leaves the slot to the runtime (a hand).
struct BoundMuzzle {
    int bone = -1;
    bool authored = false;
    float position[3]{};
    Quat rotation{};
};

// The muzzle attachments of one model, by name priority (Main: muzzle_flash,
// muzzle_fx, then the right / first / top muzzle, then any muzzle*; Left:
// muzzle_flash_l / _left / muzzle_fx_l; Right: muzzle_flash_r / _right).
void pick_muzzles(const std::vector<ModelAttachment>& attachments,
                  MuzzleSocket out[kMuzzleCount]);
// Binds the picked sockets to `skeleton` by their influence bone. A slot with
// no socket falls back to a weapon bone found by name (Main: muzzle / weapon
// tip / gun bones, Left: weapon_hand_L), Right to Main. Case-insensitive.
void bind_muzzles(const MuzzleSocket sockets[kMuzzleCount], const Skeleton& skeleton,
                  BoundMuzzle out[kMuzzleCount]);

struct ConstraintList {
    std::vector<ConstraintDef> defs;  // authored order, repeats kept
    std::vector<ModelAttachment> attachments;
    MuzzleSocket muzzles[kMuzzleCount];  // always read (Stage FX muzzle anchors)
    std::uint32_t unknown = 0;    // entries of a class this module does not run
    std::uint32_t malformed = 0;  // entries missing a slave, target or value
    bool has_list = false;        // the model carries a BoneConstraintList key
};

// Text limits: the parser stops at any of them and reports failure.
inline constexpr std::size_t kMaxKeyValueText = 4u << 20;
inline constexpr std::size_t kMaxTextDepth = 48;
inline constexpr std::size_t kMaxTextNodes = 400000;
inline constexpr std::size_t kMaxConstraints = 2048;

// The BoneConstraintList of a model's key-value text (KV3 text, with or
// without its header comment). True with an empty list when the text parses
// but has no list. False (and `out` untouched) for malformed or oversized
// text; individual bad entries are skipped and counted instead.
bool parse_constraint_text(std::string_view text, ConstraintList& out,
                           std::string* error = nullptr);

// Everything this module reads from a compiled model.
struct ModelResource {
    Skeleton skeleton;  // m_modelSkeleton (names, parents, bind locals)
    ConstraintList constraints;
};
// A whole `.vmdl_c`: its skeleton, constraint list and (when a constraint
// names one) its attachments. False for an unreadable resource; a model with
// no key-value text or no list returns true with an empty list.
bool load_model_resource(const std::uint8_t* data, std::size_t size, ModelResource& out,
                         std::string* error = nullptr);
// A whole `.vmdl_c`'s bodygroups: the DATA block's m_meshGroups names and its
// m_nDefaultMeshGroupMask. Every other member is skipped unbuilt. False for an
// unreadable resource; a model without mesh groups returns true with none.
bool load_mesh_groups(const std::uint8_t* data, std::size_t size, MeshGroups& out,
                      std::string* error = nullptr);

// The standard Source 2 tilt/twist rules for every `_TWIST` / `_TWIST1` /
// `_NOTWIST` bone of `skeleton` that `list` does not already drive, when the
// list has no tilt/twist rule at all (an authored rig is never second-guessed):
//   forearm  arm_lower_<s>_TWIST  0.5 / _TWIST1 1.0 from hand_<s>
//   upper arm arm_upper_<s>_TWIST -1.0 / _TWIST1 -0.5 from arm_upper_<s>
//   thigh    leg_upper_<s>_TWIST  -1.0 / _TWIST1 -0.5 from leg_upper_<s>
//   clavicle clavicle_<s>_TWIST   -1.0 from clavicle_<s>
//   neck     neck_0_TWIST 0.5 from head, neck_0_NOTWIST -1.0 from neck_0
// A lone twist bone in a segment (no _TWIST1 partner) takes the half-way
// weight (forearm 0.5, upper arm and thigh -0.5). Bones that are not plain
// twist leaves of their segment are left alone. Returns how many were added.
std::size_t add_fallback_twists(const Skeleton& skeleton, ConstraintList& list);

// ----- Binding -------------------------------------------------------------------

struct BoundTarget {
    int bone = -1;            // the target bone, or the attachment's influence
    bool attachment = false;  // `attach_offset` applies first
    BoneTransform attach_offset{};
    float weight = 1.0f;
    float offset_position[3]{};
    Quat offset_rotation{};
    bool offset_identity = true;  // the engine skips a near-identity offset
};

struct BoundConstraint {
    ConstraintKind kind = ConstraintKind::Orient;
    std::uint16_t source = 0;  // index in ConstraintList::defs (history slot)
    int slave = -1;
    int slave_parent = -1;
    float slave_weight = 1.0f;
    std::uint8_t target_count = 0;
    std::array<BoundTarget, 2> targets{};
    int target_parent = -1;  // tilt/twist: the target's parent
    Quat inverse_offset{};   // tilt/twist: conjugate of the target offset
    int target_axis = 0, slave_axis = 0;
    int up_type = 3;
    float up_vector[3]{0.0f, 0.0f, 1.0f};
    Quat aim_offset{};
    Quat slave_base{};
    // The slave's descendants: descendants[first, first + count).
    std::uint32_t first = 0, count = 0;
};

struct ConstraintRig {
    std::vector<BoundConstraint> items;
    BoundMuzzle muzzles[kMuzzleCount];  // bound even when `items` is empty
    std::vector<int> descendants;
    std::vector<char> constrained;  // per bone: 1 when a slave of any item
    std::size_t bone_count = 0;
    std::uint32_t disabled = 0;     // a slave or target missing from the skeleton
    std::uint32_t unknown = 0;      // classes this module does not run
    std::uint32_t synthesized = 0;  // fallback twists in `items`
    std::uint32_t history_slots = 0;

    bool empty() const noexcept { return items.empty(); }
    bool fits(const Skeleton& skeleton) const noexcept {
        return bone_count == skeleton.size() && constrained.size() == bone_count;
    }
};

// Resolve `list` against `skeleton` (by bone token or, when given, name).
// Never fails: missing bones disable their constraint, unsupported shapes
// (an attachment slave, an aim on a root bone, the wrong target count) are
// counted as disabled.
ConstraintRig bind_constraints(const ConstraintList& list, const Skeleton& skeleton);

// ----- Evaluation ------------------------------------------------------------------

// Per-character tilt/twist angle history: the last unwrapped twist of every
// rule, so the next frame continues from it instead of jumping by a turn.
struct TwistHistory {
    std::vector<float> angle;  // continuous target twist (radians, unweighted)
    std::vector<char> valid;
    void reset() noexcept {
        for (char& v : valid)
            v = 0;
    }
};

// Evaluate every bound constraint, in order, on `model` (one model-space
// transform per bone, root excluded). With `history` null each twist starts
// fresh (a still pose is deterministic); with it, twists continue from the
// previous call. Returns false (and leaves `model` untouched) when the rig
// does not fit the pose or a result is not finite.
bool apply_constraints(const ConstraintRig& rig, std::vector<BoneTransform>& model,
                       TwistHistory* history = nullptr) noexcept;

// The FK solve, the constraint pass and the user's own edits on constrained
// bones, in that order: deltas on constrained slaves are held back from FK and
// applied on top of the constraint's result (so a twist bone the user turns
// keeps following its hand, plus the turn), carrying the slave's subtree.
// `frames` (optional) receives every bone's override frame as bone_frames
// does, taken from the constrained pose. `rig` may be null or empty.
struct ConstrainedSolve {
    std::vector<BoneTransform> model;
    std::vector<Quat> frames;  // model-space; multiply by the root rotation
};
bool solve_constrained(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                       const std::vector<Attachment>& attach, const ConstraintRig* rig,
                       TwistHistory* history, ConstrainedSolve& out, bool want_frames = false);
// solve_constrained, then root * model into the engine's bone matrices.
bool solve_world_constrained(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                             const std::vector<Attachment>& attach, const ConstraintRig* rig,
                             TwistHistory* history, const BoneTransform& root, Matrix3x4* out,
                             std::size_t out_count, std::vector<Quat>* frames = nullptr);

// ----- Kernels (exposed for tests) ---------------------------------------------------

// The engine's twist extraction about `axis` (0..2), in radians.
float twist_angle(const Quat& rotation, int axis) noexcept;
// Unwrap `angle` against the previous continuous angle (nullptr: none).
float continue_twist(float angle, const float* previous) noexcept;
// Weighted rotation between two unit quaternions (the engine's fast slerp).
Quat constraint_slerp(const Quat& a, const Quat& b, float t) noexcept;
// Hemisphere-aligned weighted log/exp mean of two rotations; `total` is the
// sum of the weights.
Quat two_target_average(const Quat& a, const Quat& b, float wa, float wb, float& total) noexcept;
// The rotation whose +Y is `forward` and whose +Z follows `up` (false when
// either is degenerate).
bool aim_look_rotation(const float forward[3], const float up[3], Quat& out) noexcept;

}  // namespace dolly::rig
