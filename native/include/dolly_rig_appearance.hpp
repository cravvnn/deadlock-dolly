#pragma once
// Character appearance: bodygroups (the model's mesh group mask) and hero
// extra props riding on a character's bones.
//
// Pure: no Windows, no engine, no I/O. The runtime reads a model's mesh group
// names and default mask once per model path on the clip worker
// (rig::load_mesh_groups in dolly_rig_constraints.hpp) and applies the mask to
// the live scene object; this half owns the labels, the curated prop table,
// the attach-point resolution and the transform composition the runtime and
// the viewport gizmo share.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "dolly_rig_pose.hpp"

namespace dolly::rig {

// ----- Bodygroups -----------------------------------------------------------------
// A model's m_meshGroups and m_nDefaultMeshGroupMask (bit i shows group i).
// Only the first kMaxMeshGroups groups are addressable by the 64-bit mask.
inline constexpr std::size_t kMaxMeshGroups = 64;
struct MeshGroups {
    std::vector<std::string> names;
    std::uint64_t default_mask = 0;
    bool valid = false;  // the model was read (names may still be empty)

    std::size_t count() const noexcept {
        return names.size() < kMaxMeshGroups ? names.size() : kMaxMeshGroups;
    }
    // Every bit a group exists for.
    std::uint64_t all_bits() const noexcept;
};
// "weapon_front" -> "Weapon front", "default" -> "Default": plain ASCII,
// at most 40 characters.
std::string mesh_group_label(std::string_view name);
// One mesh group split into its bodygroup and choice. Source 2 compiles a
// bodygroup choice as "<bodygroup>_@<choice>_#&<choice name>"
// ("hand_@1_#&hook"); any other name is a lone group (choice -1).
struct MeshGroupChoice {
    std::string bodygroup;  // raw ("hand"), the whole name for a lone group
    int choice = -1;        // index within the bodygroup, -1 for a lone group
    std::string label;      // plain ASCII choice label ("Hook"), "" for a lone group
};
MeshGroupChoice parse_mesh_group(std::string_view name);
// The compiler's catch-all group ("autodefault"): never offered as a toggle.
bool hidden_mesh_group(std::string_view name) noexcept;
// A bodygroup as the drawer shows it: its label and the mesh group indices of
// its choices in choice order (a lone group has one). Hidden groups are left
// out.
struct Bodygroup {
    std::string label;
    std::vector<std::size_t> groups;
    std::vector<std::string> choices;  // labels parallel to `groups`
};
std::vector<Bodygroup> bodygroups(const MeshGroups& groups);
// The mask with choice `pick` of `body` shown and its other choices hidden.
std::uint64_t with_bodygroup_choice(std::uint64_t mask, const Bodygroup& body,
                                    std::size_t pick) noexcept;
// The mask with group `index` shown or hidden; unchanged for an index past
// the groups.
std::uint64_t with_mesh_group(std::uint64_t mask, std::size_t index, bool shown) noexcept;
// The choice of `body` the mask shows: the first lit choice, -1 when none is.
// A pill row lights only this one, so a mask with several choices of one
// bodygroup set still shows a single active pill.
int bodygroup_current(std::uint64_t mask, const Bodygroup& body) noexcept;
// The default mask a spawned character shows. The engine leaves the scene
// object's mask at ~0 when the model's default mask already covers every
// mesh (a bodygroup whose other choice has no mesh, such as "Gun: Empty"),
// so a spawn read of ~0 means "the model default", not "every group lit".
// A real spawn read is trimmed to the groups the model has.
std::uint64_t spawn_mesh_default(bool spawn_valid, std::uint64_t spawn,
                                 const MeshGroups* groups) noexcept;
// The mask a character shows: the picked one, else the model default.
constexpr std::uint64_t effective_mesh_mask(const MeshGroupMask& picked,
                                            std::uint64_t default_mask) noexcept {
    return picked.active ? picked.mask : default_mask;
}

// ----- Hero extra props -------------------------------------------------------------
// One curated stock prop for a hero: its model (verified in the build-6891
// pak01_dir.vpk), the bone it rides on and its offset in that bone's frame.
// Ids are the table index and travel on the wire (action 179): append only.
struct HeroProp {
    const char* hero;   // the hero's model folder ("models/heroes_staging/bebop/"), "" universal
    const char* label;  // drawer button, plain ASCII
    const char* model;  // stock "models/.../x.vmdl_c"
    AttachPoint point;
    float position[3];  // offset in the bone frame (units at scale 1)
    float angles[3];    // pitch, yaw, roll in the bone frame
    float scale;
};
const HeroProp* hero_props(std::size_t& count) noexcept;
// The ids of the signature props offered for `model` (a character's model
// path, either slash, any case, with or without "_c"), in table order.
// Universal entries (hero "") are never anyone's signature prop.
std::vector<std::size_t> hero_props_for(std::string_view model);
// Whether a character `model` may be given entry `id`: any valid entry except
// a copy of the model itself (cross-hero props are allowed).
bool hero_prop_holdable(std::size_t id, std::string_view model) noexcept;
// Whether `model` names the stock prop of table entry `id`.
bool hero_prop_model(std::size_t id, std::string_view model) noexcept;

// ----- Attach points ----------------------------------------------------------------
// The bone a point resolves to on a skeleton's rig map (-1 when it has none):
// HandR / HandL the right / left hand, Head, Pelvis, Chest the top spine bone.
int attach_bone(const RigMap& map, AttachPoint point) noexcept;

// ----- Composition ------------------------------------------------------------------
// A placed prop's local transform (Source pitch, yaw, roll degrees, position,
// uniform scale) as a CTransform.
bool local_transform(const float position[3], const float angles[3], float scale,
                     BoneTransform& out) noexcept;
// Source (pitch, yaw, roll) degrees of a rotation (the inverse of the angles
// local_transform reads), roll in (-180, 180].
void source_angles(const Quat& rotation, float out[3]) noexcept;
// The world transform of a prop riding on `frame` (the bone's world
// CTransform) with its local offset: frame * local. False for a non-finite
// input or a degenerate frame.
bool attached_world(const BoneTransform& frame, const float position[3], const float angles[3],
                    float scale, BoneTransform& out) noexcept;
// The local position that puts the prop's origin at `world` on `frame`.
bool attached_local_position(const BoneTransform& frame, const double world[3],
                             float out[3]) noexcept;
// The local angles that give the prop the world rotation `world_angles` on
// `frame` (Source degrees in and out).
bool attached_local_angles(const BoneTransform& frame, const float world_angles[3],
                           float out[3]) noexcept;

// ----- Any-bone attachment ----------------------------------------------------------
// The skeleton index of the bone whose bone_key() is `key` (-1 when absent).
int find_bone_key(const std::vector<std::string>& names, std::uint32_t key) noexcept;
// The world frame a prop attached by `attach` rides on: its any-bone key in
// `bone_frames` (one world frame per `names` entry), else its socket in
// `sockets` while bit `point` of `socket_valid` is set. False (and `out`
// untouched) when the target is not on this skeleton or its frame is not
// finite, so a caller falls back to the parent's root instead of NaN.
bool resolve_attach_frame(const PropAttach& attach, const std::vector<std::string>& names,
                          const std::vector<BoneTransform>& bone_frames,
                          const BoneTransform* sockets, std::uint32_t socket_valid,
                          BoneTransform& out) noexcept;
// A prop's seven row values (position, pitch / yaw / roll, scale) between
// world space and the bone-local offset on `frame`:
//   pose_to_world: frame * local (what the runtime renders, Detach bakes)
//   pose_to_local: the offset that keeps the world pose (Keep world pose on
//                  attach, and a viewport gizmo drag on an attached prop);
//                  scale divides by the frame's scale and clamps to
//                  [scale_min, scale_max].
bool attached_pose_to_world(const BoneTransform& frame, const double local[7],
                            double world[7]) noexcept;
bool attached_pose_to_local(const BoneTransform& frame, const double world[7], double local[7],
                            double scale_min, double scale_max) noexcept;

}  // namespace dolly::rig
