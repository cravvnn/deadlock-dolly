#include "dolly_light_mount.hpp"

#include <algorithm>
#include <cmath>

namespace dolly::light_mount {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

const TargetPose* find_target(const TargetPose* targets, std::size_t count,
                              std::uint32_t uid) noexcept {
    if (!targets || uid == 0)
        return nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        if (targets[i].uid == uid)
            return &targets[i];
    }
    return nullptr;
}

ChaseState* find_or_alloc_chase(ChaseState* states, std::size_t cap, std::uint32_t uid) noexcept {
    if (!states || cap == 0 || uid == 0)
        return nullptr;
    ChaseState* free_slot = nullptr;
    for (std::size_t i = 0; i < cap; ++i) {
        if (states[i].valid && states[i].uid == uid)
            return &states[i];
        if (!states[i].valid && !free_slot)
            free_slot = &states[i];
    }
    if (free_slot) {
        free_slot->uid = uid;
        free_slot->valid = false;
    }
    return free_slot;
}

}  // namespace

bool apply_wire_block(const light_mount_wire::Block& block,
                      scene_sandbox::Config& config) noexcept {
    if (!light_mount_wire::valid_header(block.header))
        return false;
    const std::uint32_t row_count =
        std::min<std::uint32_t>(block.header.count, light_mount_wire::kMaxRows);
    const std::uint32_t item_count =
        std::min<std::uint32_t>(config.count, scene_sandbox::kMaxItems);
    for (std::uint32_t r = 0; r < row_count; ++r) {
        const auto& row = block.rows[r];
        if (!light_mount_wire::valid_row(row))
            continue;
        for (std::uint32_t i = 0; i < item_count; ++i) {
            auto& item = config.items[i];
            if (item.uid != row.uid || !item.is_light)
                continue;
            item.mount_mode = row.mount_mode;
            item.lock_on_mode = row.lock_on_mode;
            item.mount_anchor = row.mount_anchor;
            item.lock_anchor = row.lock_anchor;
            item.isolation_mode = row.isolation_mode;
            item.haze_flags = row.haze_flags;
            item.mount_target_uid = (row.mount_target_uid == item.uid) ? 0u : row.mount_target_uid;
            item.lock_target_uid = (row.lock_target_uid == item.uid) ? 0u : row.lock_target_uid;
            item.isolation_target_uid = row.isolation_target_uid;
            for (int a = 0; a < 3; ++a)
                item.mount_offset[a] = row.offset[a];
            item.orbit_speed_deg = row.orbit_speed_deg;
            item.mount_lag = row.lag_seconds;
            item.haze_intensity = light_mount_wire::clamp_f(
                row.haze_intensity, light_mount_wire::kMinHazeIntensity,
                light_mount_wire::kMaxHazeIntensity);
            item.haze_scatter_g = light_mount_wire::clamp_f(
                row.haze_scatter_g, light_mount_wire::kMinHazeG, light_mount_wire::kMaxHazeG);
            item.haze_falloff = light_mount_wire::clamp_f(
                row.haze_falloff, light_mount_wire::kMinHazeFalloff,
                light_mount_wire::kMaxHazeFalloff);
            if (item.isolation_mode != light_mount_wire::kIsoOff)
                item.flags |= scene_sandbox::kRowHeroIsolationLight;
            else
                item.flags &= ~scene_sandbox::kRowHeroIsolationLight;
            if (item.mount_mode == light_mount_wire::kMountCamera)
                item.flags |= scene_sandbox::kRowAttachCamera;
            else
                item.flags &= ~scene_sandbox::kRowAttachCamera;
            break;
        }
    }
    return true;
}

bool aim_angles(const float from[3], const float to[3], float out_angles[3]) noexcept {
    if (!from || !to || !out_angles || !finite3(from) || !finite3(to))
        return false;
    const float dx = to[0] - from[0];
    const float dy = to[1] - from[1];
    const float dz = to[2] - from[2];
    const float horiz = std::sqrt(dx * dx + dy * dy);
    if (horiz < 1e-4f && std::fabs(dz) < 1e-4f)
        return false;
    const float pitch = std::clamp(std::atan2(-dz, std::max(horiz, 1e-4f)) * kRadToDeg, -89.5f, 89.5f);
    const float yaw = std::atan2(dy, dx) * kRadToDeg;
    if (!std::isfinite(pitch) || !std::isfinite(yaw))
        return false;
    out_angles[0] = pitch;
    out_angles[1] = yaw;
    out_angles[2] = 0.0f;
    return true;
}

void forward_from_angles(const float angles[3], float out_dir[3]) noexcept {
    const float pitch = (angles ? angles[0] : 0.0f) * kDegToRad;
    const float yaw = (angles ? angles[1] : 0.0f) * kDegToRad;
    const float cp = std::cos(pitch);
    const float sp = std::sin(pitch);
    const float cy = std::cos(yaw);
    const float sy = std::sin(yaw);
    out_dir[0] = cp * cy;
    out_dir[1] = cp * sy;
    out_dir[2] = -sp;
}

bool resolve_target_anchor(const TargetPose& target, std::uint8_t anchor,
                           float out_pos[3]) noexcept {
    if (!out_pos || !finite3(target.origin))
        return false;
    if (anchor < light_mount_wire::kAnchorCount && target.anchor_valid[anchor] &&
        finite3(target.anchors[anchor])) {
        for (int i = 0; i < 3; ++i)
            out_pos[i] = target.anchors[anchor][i];
        return true;
    }
    out_pos[0] = target.origin[0];
    out_pos[1] = target.origin[1];
    float z_off = 0.0f;
    switch (anchor) {
    case light_mount_wire::kAnchorPelvis: z_off = 38.0f; break;
    case light_mount_wire::kAnchorChest: z_off = 56.0f; break;
    case light_mount_wire::kAnchorHead: z_off = 72.0f; break;
    case light_mount_wire::kAnchorHandL:
    case light_mount_wire::kAnchorHandR: z_off = 48.0f; break;
    default: z_off = 0.0f; break;
    }
    out_pos[2] = target.origin[2] + z_off;
    return true;
}

bool has_dynamic_mounts(const scene_sandbox::Config& config) noexcept {
    const std::uint32_t n = std::min<std::uint32_t>(config.count, scene_sandbox::kMaxItems);
    for (std::uint32_t i = 0; i < n; ++i) {
        const auto& item = config.items[i];
        if (!item.is_light)
            continue;
        if (item.attach_camera() || item.mount_mode != light_mount_wire::kMountWorld ||
            item.lock_on_mode != light_mount_wire::kLockOff)
            return true;
    }
    return false;
}

bool resolve_light_mounts(scene_sandbox::Config& config, const TargetPose* targets,
                          std::size_t target_count, const double cam_pos[3],
                          const double cam_angles[3], double time_s, float dt_s,
                          ChaseState* chase_states, std::size_t chase_cap,
                          bool reset_chase) noexcept {
    bool modified = false;
    const std::uint32_t n = std::min<std::uint32_t>(config.count, scene_sandbox::kMaxItems);
    // Prune ChaseState slots belonging to deleted lights so the 64-slot table never saturates.
    if (chase_states && chase_cap > 0) {
        for (std::size_t c = 0; c < chase_cap; ++c) {
            if (!chase_states[c].valid)
                continue;
            bool alive = false;
            for (std::uint32_t i = 0; i < n; ++i) {
                if (config.items[i].is_light && config.items[i].uid == chase_states[c].uid) {
                    alive = true;
                    break;
                }
            }
            if (!alive)
                chase_states[c] = ChaseState{};
        }
    }
    for (std::uint32_t i = 0; i < n; ++i) {
        auto& item = config.items[i];
        if (!item.is_light)
            continue;

        std::uint8_t mode = item.mount_mode;
        if (mode == light_mount_wire::kMountWorld && item.attach_camera())
            mode = light_mount_wire::kMountCamera;

        if (mode == light_mount_wire::kMountCamera) {
            if (cam_pos && cam_angles) {
                item.flags |= scene_sandbox::kRowAttachCamera;
                if (item.mount_offset[0] != 0.0f || item.mount_offset[1] != 0.0f ||
                    item.mount_offset[2] != 0.0f) {
                    for (int a = 0; a < 3; ++a)
                        item.position[a] = item.mount_offset[a];
                }
                if (scene_sandbox::resolve_camera_attached_light(item, cam_pos, cam_angles))
                    modified = true;
            }
        } else if (mode == light_mount_wire::kMountMounted ||
                   mode == light_mount_wire::kMountChase ||
                   mode == light_mount_wire::kMountDrone ||
                   mode == light_mount_wire::kMountOrbit) {
            const TargetPose* tgt = find_target(targets, target_count, item.mount_target_uid);
            float anchor_pos[3]{};
            if (tgt && resolve_target_anchor(*tgt, item.mount_anchor, anchor_pos)) {
                float desired[3]{};
                if (mode == light_mount_wire::kMountMounted ||
                    mode == light_mount_wire::kMountChase) {
                    const float yaw = tgt->yaw_deg * kDegToRad;
                    const float cy = std::cos(yaw);
                    const float sy = std::sin(yaw);
                    // Local offset: [forward, right, up] in target's horizontal heading frame.
                    const float fwd = item.mount_offset[0];
                    const float right = item.mount_offset[1];
                    const float up = item.mount_offset[2];
                    desired[0] = anchor_pos[0] + cy * fwd + sy * right;
                    desired[1] = anchor_pos[1] + sy * fwd - cy * right;
                    desired[2] = anchor_pos[2] + up;
                } else if (mode == light_mount_wire::kMountDrone) {
                    // Drone: horizon-locked world-axis Cartesian offset [x, y, z] around anchor.
                    desired[0] = anchor_pos[0] + std::clamp(item.mount_offset[0],
                                                            -light_mount_wire::kMaxOffset,
                                                            light_mount_wire::kMaxOffset);
                    desired[1] = anchor_pos[1] + std::clamp(item.mount_offset[1],
                                                            -light_mount_wire::kMaxOffset,
                                                            light_mount_wire::kMaxOffset);
                    desired[2] = anchor_pos[2] + std::clamp(item.mount_offset[2],
                                                            -light_mount_wire::kMaxOffset,
                                                            light_mount_wire::kMaxOffset);
                } else {
                    // Orbit: cylindrical offset = [radius_u, base_azimuth_deg, height_u].
                    const float dist = std::clamp(
                        std::fabs(item.mount_offset[0]) > 1.0f ? std::fabs(item.mount_offset[0]) : 160.0f,
                        16.0f, light_mount_wire::kMaxOffset);
                    const float az_deg =
                        item.mount_offset[1] + item.orbit_speed_deg * static_cast<float>(time_s);
                    const float height_u = std::clamp(item.mount_offset[2],
                                                      -light_mount_wire::kMaxOffset,
                                                      light_mount_wire::kMaxOffset);
                    const float az = az_deg * kDegToRad;
                    desired[0] = anchor_pos[0] + dist * std::cos(az);
                    desired[1] = anchor_pos[1] + dist * std::sin(az);
                    desired[2] = anchor_pos[2] + height_u;
                }

                // Critically damped lag smoothing for Chase / Drone when mount_lag > 0.
                const bool use_lag = (mode == light_mount_wire::kMountChase ||
                                      mode == light_mount_wire::kMountDrone) &&
                                     item.mount_lag > 0.005f;
                if (use_lag) {
                    ChaseState* cs = find_or_alloc_chase(chase_states, chase_cap, item.uid);
                    const bool jumped =
                        reset_chase || !cs || !cs->valid || dt_s <= 0.0f ||
                        time_s < cs->last_time - 1e-3;
                    float dist_jump = 0.0f;
                    if (!jumped) {
                        const float dx = desired[0] - cs->pos[0];
                        const float dy = desired[1] - cs->pos[1];
                        const float dz = desired[2] - cs->pos[2];
                        dist_jump = std::sqrt(dx * dx + dy * dy + dz * dz);
                    }
                    if (jumped || dist_jump > kChaseTeleportResetDist) {
                        if (cs) {
                            for (int a = 0; a < 3; ++a)
                                cs->pos[a] = desired[a];
                            cs->last_time = time_s;
                            cs->valid = true;
                        }
                    } else if (cs) {
                        const float alpha = 1.0f - std::exp(-dt_s / std::max(item.mount_lag, 0.01f));
                        for (int a = 0; a < 3; ++a) {
                            cs->pos[a] += (desired[a] - cs->pos[a]) * alpha;
                            desired[a] = cs->pos[a];
                        }
                        cs->last_time = time_s;
                    }
                }

                for (int a = 0; a < 3; ++a) {
                    item.position[a] = std::clamp(desired[a], -scene_sandbox::kPositionLimit,
                                                  scene_sandbox::kPositionLimit);
                }
                modified = true;

                // Orbit & Drone default to pointing back at the mounted target unless
                // an explicit lock-on target overrides it below.
                if ((mode == light_mount_wire::kMountOrbit ||
                     mode == light_mount_wire::kMountDrone) &&
                    item.lock_on_mode == light_mount_wire::kLockOff) {
                    float aimed[3]{};
                    if (aim_angles(item.position, anchor_pos, aimed)) {
                        for (int a = 0; a < 3; ++a)
                            item.angles[a] = aimed[a];
                    }
                }
            }
        }

        if (item.lock_on_mode == light_mount_wire::kLockTarget && item.lock_target_uid != 0) {
            const TargetPose* lt = find_target(targets, target_count, item.lock_target_uid);
            float aim_pos[3]{};
            if (lt && resolve_target_anchor(*lt, item.lock_anchor, aim_pos)) {
                float aimed[3]{};
                if (aim_angles(item.position, aim_pos, aimed)) {
                    for (int a = 0; a < 3; ++a)
                        item.angles[a] = aimed[a];
                    modified = true;
                }
            }
        }
    }
    return modified;
}

}  // namespace dolly::light_mount
