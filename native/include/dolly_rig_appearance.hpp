#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "dolly_rig_pose.hpp"

namespace dolly::rig {

inline constexpr std::size_t kMaxMeshGroups = 64;
struct MeshGroups {
    std::vector<std::string> names;
    std::uint64_t default_mask = 0;
    bool valid = false;

    std::size_t count() const noexcept {
        return names.size() < kMaxMeshGroups ? names.size() : kMaxMeshGroups;
    }
    std::uint64_t all_bits() const noexcept;
};
std::string mesh_group_label(std::string_view name);
// One mesh group split into its bodygroup and choice. Source 2 compiles a
// bodygroup choice as "<bodygroup>_@<choice>_#&<choice name>"
// ("hand_@1_#&hook"); any other name is a lone group (choice -1).
struct MeshGroupChoice {
    std::string bodygroup;
    int choice = -1;
    std::string label;      // plain ASCII choice label ("Hook"), "" for a lone group
};
MeshGroupChoice parse_mesh_group(std::string_view name);
bool hidden_mesh_group(std::string_view name) noexcept;
struct Bodygroup {
    std::string label;
    std::vector<std::size_t> groups;
    std::vector<std::string> choices;
};
std::vector<Bodygroup> bodygroups(const MeshGroups& groups);
std::uint64_t with_bodygroup_choice(std::uint64_t mask, const Bodygroup& body,
                                    std::size_t pick) noexcept;
std::uint64_t with_mesh_group(std::uint64_t mask, std::size_t index, bool shown) noexcept;
int bodygroup_current(std::uint64_t mask, const Bodygroup& body) noexcept;
std::uint64_t spawn_mesh_default(bool spawn_valid, std::uint64_t spawn,
                                 const MeshGroups* groups) noexcept;
constexpr std::uint64_t effective_mesh_mask(const MeshGroupMask& picked,
                                            std::uint64_t default_mask) noexcept {
    return picked.active ? picked.mask : default_mask;
}

// ----- Hero extra props -------------------------------------------------------------
// One curated stock prop for a hero: its model (verified in the build-6891
// pak01_dir.vpk), the bone it rides on and its offset in that bone's frame.
// Ids are the table index and travel on the wire (action 179): append only.
struct HeroProp {
    const char* hero;
    const char* label;
    const char* model;
    AttachPoint point;
    float position[3];  // offset in the bone frame (units at scale 1)
    float angles[3];
    float scale;
};
const HeroProp* hero_props(std::size_t& count) noexcept;
// The ids of the signature props offered for `model` (a character's model
// path, either slash, any case, with or without "_c"), in table order.
// Universal entries (hero "") are never anyone's signature prop.
std::vector<std::size_t> hero_props_for(std::string_view model);
bool hero_prop_holdable(std::size_t id, std::string_view model) noexcept;
bool hero_prop_model(std::size_t id, std::string_view model) noexcept;

int attach_bone(const RigMap& map, AttachPoint point) noexcept;

bool local_transform(const float position[3], const float angles[3], float scale,
                     BoneTransform& out) noexcept;
void source_angles(const Quat& rotation, float out[3]) noexcept;
// The world transform of a prop riding on `frame` (the bone's world
// CTransform) with its local offset: frame * local. False for a non-finite
// input or a degenerate frame.
bool attached_world(const BoneTransform& frame, const float position[3], const float angles[3],
                    float scale, BoneTransform& out) noexcept;
bool attached_local_position(const BoneTransform& frame, const double world[3],
                             float out[3]) noexcept;
bool attached_local_angles(const BoneTransform& frame, const float world_angles[3],
                           float out[3]) noexcept;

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

}
