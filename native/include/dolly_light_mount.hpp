#pragma once
// Stage + Replay Light Mounts (World / Camera / Mounted / Chase / Drone / Orbit),
// Lock-On aim, and Chase spring/teleport-reset evaluator (Drop 2: C3-1).

#include "dolly_light_mount_wire.hpp"
#include "dolly_scene_sandbox.hpp"

#include <cstddef>
#include <cstdint>

namespace dolly::light_mount {

inline constexpr std::size_t kMaxChaseStates = scene_sandbox::kMaxItems;
inline constexpr float kChaseTeleportResetDist = 250.0f;

struct TargetPose {
    std::uint32_t uid = 0;
    float origin[3]{};
    float yaw_deg = 0.0f;
    float anchors[light_mount_wire::kAnchorCount][3]{};
    bool anchor_valid[light_mount_wire::kAnchorCount]{};
};

struct ChaseState {
    std::uint32_t uid = 0;
    float pos[3]{};
    double last_time = 0.0;
    bool valid = false;
};

// Apply a validated DLYLGT02 block onto the matching lights of `config` by uid.
// Returns true if header was valid (bad individual rows or unknown uids are skipped).
bool apply_wire_block(const light_mount_wire::Block& block,
                      scene_sandbox::Config& config) noexcept;

// Compute Source-engine (pitch, yaw, 0) degrees aiming from `from` to `to`.
bool aim_angles(const float from[3], const float to[3], float out_angles[3]) noexcept;

// Compute forward unit direction from Source (pitch, yaw, roll) degrees.
void forward_from_angles(const float angles[3], float out_dir[3]) noexcept;

// Resolve a target's requested anchor point; falls back to target origin with
// sensible vertical offsets (pelvis +38, chest +56, head +72) when explicit bone
// anchors are absent (e.g. Replay heroes without full skeleton).
bool resolve_target_anchor(const TargetPose& target, std::uint8_t anchor,
                           float out_pos[3]) noexcept;

// Resolve all mounted/chasing/orbiting/locked-on lights inside `config`.
// Returns true if any light transform was modified.
bool resolve_light_mounts(scene_sandbox::Config& config, const TargetPose* targets,
                          std::size_t target_count, const double cam_pos[3],
                          const double cam_angles[3], double time_s, float dt_s,
                          ChaseState* chase_states, std::size_t chase_cap,
                          bool reset_chase = false) noexcept;

// Return true if any light in `config` uses a non-world mount or lock-on.
bool has_dynamic_mounts(const scene_sandbox::Config& config) noexcept;

}  // namespace dolly::light_mount
