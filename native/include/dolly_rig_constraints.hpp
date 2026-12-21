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

enum class ConstraintKind : std::uint8_t { TiltTwist = 0, Orient, Aim, Point, Parent, Count };
inline constexpr const char* kConstraintClass[] = {"CTiltTwistConstraint", "COrientConstraint",
                                                   "CAimConstraint", "CPointConstraint",
                                                   "CParentConstraint"};
static_assert(sizeof(kConstraintClass) / sizeof(kConstraintClass[0]) ==
                  std::size_t(ConstraintKind::Count),
              "One class name per kind");

struct ConstraintBone {
    std::uint32_t hash = 0;
    std::string name;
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
    std::vector<ConstraintBone> targets;
    int target_axis = 0;
    int slave_axis = 0;
    // Aim: up mode (0 target rotation, 1 model vector, 2 target position,
    // 3 parent rotation), its vector and the aim offset rotation.
    int up_type = 3;
    float up_vector[3]{0.0f, 0.0f, 1.0f};
    Quat aim_offset{};
    bool synthesized = false;
    Quat slave_base{};
};

struct ModelAttachment {
    std::string name;
    std::uint32_t hash = 0;
    std::string influence;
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

void pick_muzzles(const std::vector<ModelAttachment>& attachments,
                  MuzzleSocket out[kMuzzleCount]);
void bind_muzzles(const MuzzleSocket sockets[kMuzzleCount], const Skeleton& skeleton,
                  BoundMuzzle out[kMuzzleCount]);

struct ConstraintList {
    std::vector<ConstraintDef> defs;
    std::vector<ModelAttachment> attachments;
    MuzzleSocket muzzles[kMuzzleCount];
    std::uint32_t unknown = 0;
    std::uint32_t malformed = 0;
    bool has_list = false;
};

inline constexpr std::size_t kMaxKeyValueText = 4u << 20;
inline constexpr std::size_t kMaxTextDepth = 48;
inline constexpr std::size_t kMaxTextNodes = 400000;
inline constexpr std::size_t kMaxConstraints = 2048;

bool parse_constraint_text(std::string_view text, ConstraintList& out,
                           std::string* error = nullptr);

struct ModelResource {
    Skeleton skeleton;
    ConstraintList constraints;
};
bool load_model_resource(const std::uint8_t* data, std::size_t size, ModelResource& out,
                         std::string* error = nullptr);
bool load_mesh_groups(const std::uint8_t* data, std::size_t size, MeshGroups& out,
                      std::string* error = nullptr);

std::size_t add_fallback_twists(const Skeleton& skeleton, ConstraintList& list);

struct BoundTarget {
    int bone = -1;
    bool attachment = false;
    BoneTransform attach_offset{};
    float weight = 1.0f;
    float offset_position[3]{};
    Quat offset_rotation{};
    bool offset_identity = true;  // the engine skips a near-identity offset
};

struct BoundConstraint {
    ConstraintKind kind = ConstraintKind::Orient;
    std::uint16_t source = 0;
    int slave = -1;
    int slave_parent = -1;
    float slave_weight = 1.0f;
    std::uint8_t target_count = 0;
    std::array<BoundTarget, 2> targets{};
    int target_parent = -1;
    Quat inverse_offset{};   // tilt/twist: conjugate of the target offset
    int target_axis = 0, slave_axis = 0;
    int up_type = 3;
    float up_vector[3]{0.0f, 0.0f, 1.0f};
    Quat aim_offset{};
    Quat slave_base{};
    std::uint32_t first = 0, count = 0;
};

struct ConstraintRig {
    std::vector<BoundConstraint> items;
    BoundMuzzle muzzles[kMuzzleCount];
    std::vector<int> descendants;
    std::vector<char> constrained;
    std::size_t bone_count = 0;
    std::uint32_t disabled = 0;
    std::uint32_t unknown = 0;
    std::uint32_t synthesized = 0;
    std::uint32_t history_slots = 0;

    bool empty() const noexcept { return items.empty(); }
    bool fits(const Skeleton& skeleton) const noexcept {
        return bone_count == skeleton.size() && constrained.size() == bone_count;
    }
};

ConstraintRig bind_constraints(const ConstraintList& list, const Skeleton& skeleton);

struct TwistHistory {
    std::vector<float> angle;
    std::vector<char> valid;
    void reset() noexcept {
        for (char& v : valid)
            v = 0;
    }
};

bool apply_constraints(const ConstraintRig& rig, std::vector<BoneTransform>& model,
                       TwistHistory* history = nullptr) noexcept;

struct ConstrainedSolve {
    std::vector<BoneTransform> model;
    std::vector<Quat> frames;
};
bool solve_constrained(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                       const std::vector<Attachment>& attach, const ConstraintRig* rig,
                       TwistHistory* history, ConstrainedSolve& out, bool want_frames = false);
bool solve_world_constrained(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                             const std::vector<Attachment>& attach, const ConstraintRig* rig,
                             TwistHistory* history, const BoneTransform& root, Matrix3x4* out,
                             std::size_t out_count, std::vector<Quat>* frames = nullptr);

float twist_angle(const Quat& rotation, int axis) noexcept;
float continue_twist(float angle, const float* previous) noexcept;
Quat constraint_slerp(const Quat& a, const Quat& b, float t) noexcept;
// Hemisphere-aligned weighted log/exp mean of two rotations; `total` is the
// sum of the weights.
Quat two_target_average(const Quat& a, const Quat& b, float wa, float wb, float& total) noexcept;
bool aim_look_rotation(const float forward[3], const float up[3], Quat& out) noexcept;

}
