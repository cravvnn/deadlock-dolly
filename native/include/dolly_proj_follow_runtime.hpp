#pragma once
// Pure header-only state machine for Projectile-Follow v2 & Attach ADS
// Sub-Framing (DLYPRJ02, Wave D1-4).
//
// Zero Windows or engine dependencies and zero heap allocations so bridge_win.cpp
// can run it directly on the render callback and unit tests can drive every
// transition deterministically.

#include "dolly_proj_follow_wire.hpp"
#include "dolly_source_axes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::proj_follow_runtime {

enum class FollowPhase : std::uint8_t {
    Idle = 0,
    BlendIn = 1,
    Following = 2,
    HoldImpact = 3,
    BlendOut = 4,
};

enum class TrackSource : std::uint8_t {
    None = 0,
    EntityProjectile = 1,
    ParticleCpFallback = 2,
};

struct CameraFrame {
    float pos[3]{};
    float angles[3]{};
    float fov = 0.0f;
};

struct ProjectileCandidate {
    std::uint32_t entity_index = 0;
    std::uint32_t handle = 0;
    int ability_slot = 0; // 0 = infer from cooldown cast window, 1..4 = explicit slot
    float origin[3]{};
    float angles[3]{};
    float velocity[3]{};
    bool has_velocity = false;
    bool owned_by_hero = false;
    bool owner_known = false;
    char name[64]{};
};

struct ParticleCpSample {
    bool valid = false;
    std::uint64_t effect_id = 0;
    int ability_slot = 0; // 0 = infer from cooldown cast window, 1..4 = explicit slot
    float origin[3]{};
    float velocity[3]{};
    bool has_velocity = false;
    bool owned_by_hero = false;
    char name[64]{};
};

struct FollowOutput {
    bool override_camera = false;
    FollowPhase phase = FollowPhase::Idle;
    TrackSource source = TrackSource::None;
    int tracked_slot = 0;
    std::uint32_t tracked_entity_index = 0;
    std::uint32_t tracked_handle = 0;
    std::uint64_t tracked_effect_id = 0;
    float blend_weight = 0.0f;
    float distance_hu = 0.0f;
    bool blocked_by_slot = false;
    bool blocked_by_owner = false;
    char tracked_name[64]{};
    CameraFrame camera{};
};

struct RecentProjectileInfo {
    std::uint32_t entity_index = 0;
    int ability_slot = 0;
    int last_seen_tick = 0;
    float distance_hu = 0.0f;
    bool owned_by_hero = false;
    bool active_now = false;
    char name[64]{};
};

struct LiveTelemetry {
    static constexpr std::size_t kMaxRecent = 8;
    bool active = false;
    FollowPhase phase = FollowPhase::Idle;
    TrackSource source = TrackSource::None;
    int tracked_slot = 0;
    std::uint32_t tracked_entity_index = 0;
    float distance_hu = 0.0f;
    bool blocked_by_slot = false;
    bool blocked_by_owner = false;
    char tracked_name[64]{};
    std::uint32_t recent_count = 0;
    RecentProjectileInfo recent[kMaxRecent]{};
};

inline float smoothstep01(float u) noexcept {
    const float c = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f);
    return c * c * (3.0f - 2.0f * c);
}

inline bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline CameraFrame blend_camera(const CameraFrame& from, const CameraFrame& to,
                                float weight) noexcept {
    const float w = std::clamp(std::isfinite(weight) ? weight : 0.0f, 0.0f, 1.0f);
    CameraFrame out{};
    for (int i = 0; i < 3; ++i) {
        out.pos[i] = from.pos[i] + (to.pos[i] - from.pos[i]) * w;
        const float delta =
            float(std::remainder(double(to.angles[i]) - double(from.angles[i]), 360.0));
        out.angles[i] = from.angles[i] + delta * w;
    }
    if (from.fov > 1.0f && to.fov > 1.0f)
        out.fov = from.fov + (to.fov - from.fov) * w;
    else
        out.fov = (to.fov > 1.0f) ? to.fov : from.fov;
    return out;
}

inline CameraFrame compute_chase_camera(const float origin[3], const float vel[3],
                                        const float fallback_angles[3], float behind_dist,
                                        float height_offset, float fov,
                                        float side_offset = 0.0f,
                                        std::uint32_t camera_angle = proj_follow_wire::kAngleChase) noexcept {
    constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float horiz = std::hypot(vel[0], vel[1]);
    const float speed = std::hypot(horiz, vel[2]);
    float fwd[3]{1.0f, 0.0f, 0.0f};
    CameraFrame out{};
    out.fov = fov;
    float base_pitch = 0.0f;
    float base_yaw = 0.0f;
    if (speed > 20.0f) {
        fwd[0] = vel[0] / speed;
        fwd[1] = vel[1] / speed;
        fwd[2] = vel[2] / speed;
        base_pitch = std::clamp(std::atan2(-vel[2], horiz) * kRadToDeg, -70.0f, 70.0f);
        base_yaw = std::atan2(vel[1], vel[0]) * kRadToDeg;
    } else {
        const float yaw_r = fallback_angles[1] * kDegToRad;
        fwd[0] = std::cos(yaw_r);
        fwd[1] = std::sin(yaw_r);
        fwd[2] = 0.0f;
        base_pitch = std::clamp(fallback_angles[0], -70.0f, 70.0f);
        base_yaw = fallback_angles[1];
    }
    // Horizontal right vector in Source Z-up coordinates: cross(fwd, +Z) = (fwd.y, -fwd.x, 0).
    float rx = fwd[1], ry = -fwd[0];
    const float rlen = std::hypot(rx, ry);
    if (rlen > 1e-4f) {
        rx /= rlen;
        ry /= rlen;
    } else {
        rx = 0.0f;
        ry = -1.0f;
    }
    const float behind = std::clamp(std::isfinite(behind_dist) ? behind_dist : 120.0f, 24.0f, 900.0f);
    const float height =
        std::clamp(std::isfinite(height_offset) ? height_offset : 32.0f, -200.0f, 300.0f);
    const float side = std::clamp(std::isfinite(side_offset) ? side_offset : 0.0f, -400.0f, 400.0f);

    if (camera_angle == proj_follow_wire::kAngleSide) {
        const float lateral = (side < 0.0f) ? (-behind + side) : (behind + side);
        out.pos[0] = origin[0] + rx * lateral - fwd[0] * (behind * 0.15f);
        out.pos[1] = origin[1] + ry * lateral - fwd[1] * (behind * 0.15f);
        out.pos[2] = origin[2] + height;
    } else if (camera_angle == proj_follow_wire::kAngleFront) {
        out.pos[0] = origin[0] + fwd[0] * behind + rx * side;
        out.pos[1] = origin[1] + fwd[1] * behind + ry * side;
        out.pos[2] = origin[2] + fwd[2] * behind + height;
    } else {
        out.pos[0] = origin[0] - fwd[0] * behind + rx * side;
        out.pos[1] = origin[1] - fwd[1] * behind + ry * side;
        out.pos[2] = origin[2] - fwd[2] * behind + height;
    }

    if (camera_angle == proj_follow_wire::kAngleSide ||
        camera_angle == proj_follow_wire::kAngleFront || std::abs(side) > 1.0f) {
        const float dx = origin[0] - out.pos[0];
        const float dy = origin[1] - out.pos[1];
        const float dz = origin[2] - out.pos[2];
        const float dxy = std::hypot(dx, dy);
        if (dxy > 1e-3f || std::abs(dz) > 1e-3f) {
            out.angles[0] = std::clamp(std::atan2(-dz, dxy) * kRadToDeg, -70.0f, 70.0f);
            out.angles[1] = std::atan2(dy, dx) * kRadToDeg;
            out.angles[2] = 0.0f;
            return out;
        }
    }
    out.angles[0] = base_pitch;
    out.angles[1] = base_yaw;
    out.angles[2] = 0.0f;
    return out;
}

// Tracks per-slot (1..4) hero ability casts via cooldown start deltas.
struct AbilityCastTracker {
    static constexpr double kDefaultCastWindowS = 0.75;
    static constexpr float kCooldownJumpThresholdS = 0.15f;

    float last_cooldown[4]{};
    bool primed[4]{};
    double cast_age_s[4]{1.0e9, 1.0e9, 1.0e9, 1.0e9};
    int last_cast_slot = 0;

    void reset() noexcept { *this = AbilityCastTracker{}; }

    void advance(double dt) noexcept {
        if (!(dt > 0.0) || !std::isfinite(dt))
            return;
        for (int i = 0; i < 4; ++i)
            cast_age_s[i] = (std::min)(1.0e9, cast_age_s[i] + dt);
    }

    void notify_cast(int slot_1_to_4) noexcept {
        if (slot_1_to_4 < 1 || slot_1_to_4 > 4)
            return;
        cast_age_s[slot_1_to_4 - 1] = 0.0;
        last_cast_slot = slot_1_to_4;
    }

    // Detects fresh cooldown starts (cooldown jump > 0.15s) on slots 1..4.
    int observe_cooldowns(const float cooldowns[4], double dt) noexcept {
        advance(dt);
        if (!cooldowns)
            return 0;
        int detected = 0;
        for (int i = 0; i < 4; ++i) {
            const float cd = std::isfinite(cooldowns[i]) ? (std::max)(0.0f, cooldowns[i]) : 0.0f;
            if (primed[i] && cd > last_cooldown[i] + kCooldownJumpThresholdS) {
                cast_age_s[i] = 0.0;
                last_cast_slot = i + 1;
                detected = i + 1;
            }
            last_cooldown[i] = cd;
            primed[i] = true;
        }
        return detected;
    }

    // Returns the most recently cast allowed slot (1..4) within window_s,
    // 0 if all slots are allowed and no recent cast telemetry exists,
    // or -1 if filtered slots exclude the cast / no allowed slot was cast.
    int match_slot(const proj_follow_wire::Config& cfg, int explicit_slot,
                   bool require_recent_cast_when_unfiltered = false,
                   double window_s = kDefaultCastWindowS) const noexcept {
        if (explicit_slot >= 1 && explicit_slot <= 4)
            return cfg.slot_allowed(explicit_slot) ? explicit_slot : -1;

        int best_slot = 0;
        double best_age = window_s + 1.0e-6;
        for (int i = 0; i < 4; ++i) {
            const int slot = i + 1;
            if (cast_age_s[i] <= best_age && cfg.slot_allowed(slot)) {
                best_age = cast_age_s[i];
                best_slot = slot;
            }
        }
        if (best_slot > 0)
            return best_slot;

        // If a disallowed slot just fired within window_s, block unknown-slot candidates.
        for (int i = 0; i < 4; ++i) {
            const int slot = i + 1;
            if (cast_age_s[i] <= window_s && !cfg.slot_allowed(slot))
                return -1;
        }

        const bool all_slots = (cfg.slot_mask & proj_follow_wire::kSlotAll) ==
                               proj_follow_wire::kSlotAll;
        if (all_slots && !require_recent_cast_when_unfiltered)
            return 0;
        return -1;
    }
};

struct ProjectileFollowV2State {
    static constexpr float kDefaultMaxSpawnDistHU = 650.0f;

    FollowPhase phase = FollowPhase::Idle;
    TrackSource source = TrackSource::None;
    int tracked_slot = 0;
    std::uint32_t tracked_entity_index = 0;
    std::uint32_t tracked_handle = 0;
    std::uint64_t tracked_effect_id = 0;
    char tracked_name[64]{};
    float last_origin[3]{};
    float velocity[3]{};
    CameraFrame hold_cam{};
    CameraFrame last_output_cam{};
    float phase_elapsed = 0.0f;
    float last_blend_weight = 0.0f;
    AbilityCastTracker casts{};

    void reset() noexcept {
        phase = FollowPhase::Idle;
        source = TrackSource::None;
        tracked_slot = 0;
        tracked_entity_index = 0;
        tracked_handle = 0;
        tracked_effect_id = 0;
        tracked_name[0] = '\0';
        for (int i = 0; i < 3; ++i) {
            last_origin[i] = 0.0f;
            velocity[i] = 0.0f;
        }
        hold_cam = CameraFrame{};
        last_output_cam = CameraFrame{};
        phase_elapsed = 0.0f;
        last_blend_weight = 0.0f;
        casts.reset();
    }

    int observe_ability_cooldowns(const float cooldowns[4], double dt) noexcept {
        return casts.observe_cooldowns(cooldowns, dt);
    }

    void notify_ability_cast(int slot_1_to_4) noexcept { casts.notify_cast(slot_1_to_4); }

    FollowOutput step(const proj_follow_wire::Config& cfg, const CameraFrame& hero_cam,
                      const float hero_origin[3], float behind_dist, float height_offset,
                      bool return_to_hero, std::uint32_t explicit_target_entity, float dt_raw,
                      bool paused, bool active_entity_alive,
                      const float active_entity_origin[3],
                      const float active_entity_angles[3],
                      const ProjectileCandidate* candidates, std::size_t candidate_count,
                      const ParticleCpSample& particle_sample = ParticleCpSample{}) noexcept {
        FollowOutput out{};
        if (paused) {
            if (phase != FollowPhase::Idle) {
                out.override_camera = true;
                out.phase = phase;
                out.source = source;
                out.tracked_slot = tracked_slot;
                out.tracked_entity_index = tracked_entity_index;
                out.tracked_handle = tracked_handle;
                out.tracked_effect_id = tracked_effect_id;
                out.blend_weight = last_blend_weight;
                out.camera = last_output_cam;
            }
            return out;
        }

        const float dt = std::clamp(std::isfinite(dt_raw) ? dt_raw : (1.0f / 60.0f),
                                    1.0f / 2400.0f, 0.1f);
        const float* ref_origin = (hero_origin && finite3(hero_origin)) ? hero_origin : hero_cam.pos;
        const auto copy_tracked_name = [&](char dst[64]) noexcept {
            std::memcpy(dst, tracked_name, 64);
            dst[63] = '\0';
        };
        const auto dist_to_ref = [&](const float p[3]) noexcept -> float {
            return std::hypot(std::hypot(p[0] - ref_origin[0], p[1] - ref_origin[1]),
                              p[2] - ref_origin[2]);
        };

        // 1. Update live tracking (BlendIn / Following).
        if (phase == FollowPhase::BlendIn || phase == FollowPhase::Following) {
            bool alive = false;
            float live_origin[3]{};
            bool has_direct_vel = false;
            float direct_vel[3]{};
            if (source == TrackSource::EntityProjectile && active_entity_alive &&
                active_entity_origin && finite3(active_entity_origin)) {
                alive = true;
                for (int i = 0; i < 3; ++i)
                    live_origin[i] = active_entity_origin[i];
            } else if (source == TrackSource::ParticleCpFallback && cfg.particle_fallback &&
                       particle_sample.valid && particle_sample.effect_id == tracked_effect_id &&
                       finite3(particle_sample.origin)) {
                alive = true;
                for (int i = 0; i < 3; ++i)
                    live_origin[i] = particle_sample.origin[i];
                if (particle_sample.has_velocity && finite3(particle_sample.velocity)) {
                    has_direct_vel = true;
                    for (int i = 0; i < 3; ++i)
                        direct_vel[i] = particle_sample.velocity[i];
                }
            }

            if (alive) {
                const float raw_v[3] = {
                    has_direct_vel ? direct_vel[0] : (live_origin[0] - last_origin[0]) / dt,
                    has_direct_vel ? direct_vel[1] : (live_origin[1] - last_origin[1]) / dt,
                    has_direct_vel ? direct_vel[2] : (live_origin[2] - last_origin[2]) / dt,
                };
                const float alpha = 1.0f - std::exp(-dt / 0.05f);
                for (int i = 0; i < 3; ++i) {
                    velocity[i] += (raw_v[i] - velocity[i]) * alpha;
                    last_origin[i] = live_origin[i];
                }
                const float* fallback_ang =
                    (active_entity_angles && finite3(active_entity_angles))
                        ? active_entity_angles
                        : hero_cam.angles;
                const CameraFrame target_cam = compute_chase_camera(
                    live_origin, velocity, fallback_ang, behind_dist, height_offset, hero_cam.fov,
                    cfg.side_offset, cfg.camera_angle);

                float w = 1.0f;
                if (phase == FollowPhase::BlendIn) {
                    phase_elapsed += dt;
                    const float dur = (std::max)(1.0e-4f, cfg.blend_in_s);
                    const float u = std::clamp(phase_elapsed / dur, 0.0f, 1.0f);
                    w = smoothstep01(u);
                    if (u >= 1.0f) {
                        phase = FollowPhase::Following;
                        phase_elapsed = 0.0f;
                        w = 1.0f;
                    }
                }
                const CameraFrame blended =
                    (w >= 1.0f) ? target_cam : blend_camera(hero_cam, target_cam, w);
                hold_cam = blended;
                last_output_cam = blended;
                last_blend_weight = w;

                out.override_camera = true;
                out.phase = phase;
                out.source = source;
                out.tracked_slot = tracked_slot;
                out.tracked_entity_index = tracked_entity_index;
                out.tracked_handle = tracked_handle;
                out.tracked_effect_id = tracked_effect_id;
                out.blend_weight = w;
                out.distance_hu = dist_to_ref(live_origin);
                copy_tracked_name(out.tracked_name);
                out.camera = blended;
                return out;
            }

            // Impact / despawn transition: HoldImpact -> BlendOut -> Idle.
            phase_elapsed = 0.0f;
            if (!return_to_hero || cfg.hold_s > 1.0e-4f) {
                phase = FollowPhase::HoldImpact;
            } else if (cfg.blend_out_s > 1.0e-4f) {
                phase = FollowPhase::BlendOut;
            } else {
                clear_track();
                return out;
            }
        }

        // 2. When Idle, scan newly spawned projectiles or particle-CP fallback.
        if (phase == FollowPhase::Idle) {
            bool acquired = false;
            const ProjectileCandidate* best = nullptr;
            int best_slot = 0;
            float best_d2 = kDefaultMaxSpawnDistHU * kDefaultMaxSpawnDistHU;

            if (candidates && candidate_count > 0) {
                bool saw_slot_block = false;
                bool saw_owner_block = false;
                for (std::size_t i = 0; i < candidate_count; ++i) {
                    const auto& c = candidates[i];
                    if (!finite3(c.origin) || !finite3(c.angles))
                        continue;
                    if (explicit_target_entity != 0) {
                        if (c.entity_index == explicit_target_entity) {
                            best = &c;
                            best_slot = (c.ability_slot >= 1 && c.ability_slot <= 4)
                                            ? c.ability_slot
                                            : 0;
                            break;
                        }
                        continue;
                    }
                    const float dx = c.origin[0] - ref_origin[0];
                    const float dy = c.origin[1] - ref_origin[1];
                    const float dz = c.origin[2] - ref_origin[2];
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 >= best_d2)
                        continue;
                    if (!cfg.allow_other_owners && c.owner_known && !c.owned_by_hero) {
                        saw_owner_block = true;
                        continue;
                    }
                    const int slot = casts.match_slot(cfg, c.ability_slot, false);
                    if (slot < 0) {
                        saw_slot_block = true;
                        continue;
                    }
                    best_d2 = d2;
                    best = &c;
                    best_slot = slot;
                }
                if (!best) {
                    out.blocked_by_slot = saw_slot_block;
                    out.blocked_by_owner = saw_owner_block;
                }
            }

            if (best) {
                source = TrackSource::EntityProjectile;
                tracked_slot = best_slot;
                tracked_entity_index = best->entity_index;
                tracked_handle = best->handle;
                tracked_effect_id = 0;
                std::memcpy(tracked_name, best->name, 64);
                tracked_name[63] = '\0';
                for (int i = 0; i < 3; ++i)
                    last_origin[i] = best->origin[i];
                if (best->has_velocity && finite3(best->velocity)) {
                    for (int i = 0; i < 3; ++i)
                        velocity[i] = best->velocity[i];
                } else {
                    const auto axes = dolly::source_axes(best->angles[0], best->angles[1], 0.0);
                    velocity[0] = float(axes.forward[0] * 600.0);
                    velocity[1] = float(axes.forward[1] * 600.0);
                    velocity[2] = float(axes.forward[2] * 600.0);
                }
                acquired = true;
            } else if (cfg.particle_fallback && particle_sample.valid &&
                       particle_sample.effect_id != 0 && finite3(particle_sample.origin)) {
                // Particle-CP fallback requires either an explicit allowed slot
                // or a recent allowed ability cast so ambient map VFX never trigger.
                const bool owner_ok = cfg.allow_other_owners || particle_sample.owned_by_hero;
                const int slot = casts.match_slot(cfg, particle_sample.ability_slot, true);
                const float dx = particle_sample.origin[0] - ref_origin[0];
                const float dy = particle_sample.origin[1] - ref_origin[1];
                const float dz = particle_sample.origin[2] - ref_origin[2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                const bool in_range = d2 <= kDefaultMaxSpawnDistHU * kDefaultMaxSpawnDistHU;
                if (owner_ok && slot >= 0 && in_range) {
                    source = TrackSource::ParticleCpFallback;
                    tracked_slot = slot;
                    tracked_entity_index = 0;
                    tracked_handle = 0;
                    tracked_effect_id = particle_sample.effect_id;
                    std::memcpy(tracked_name, particle_sample.name, 64);
                    tracked_name[63] = '\0';
                    for (int i = 0; i < 3; ++i)
                        last_origin[i] = particle_sample.origin[i];
                    if (particle_sample.has_velocity && finite3(particle_sample.velocity)) {
                        for (int i = 0; i < 3; ++i)
                            velocity[i] = particle_sample.velocity[i];
                    } else {
                        const auto axes =
                            dolly::source_axes(hero_cam.angles[0], hero_cam.angles[1], 0.0);
                        velocity[0] = float(axes.forward[0] * 600.0);
                        velocity[1] = float(axes.forward[1] * 600.0);
                        velocity[2] = float(axes.forward[2] * 600.0);
                    }
                    acquired = true;
                } else if (in_range && !owner_ok) {
                    out.blocked_by_owner = true;
                } else if (in_range && slot < 0) {
                    out.blocked_by_slot = true;
                }
            }

            if (acquired) {
                const CameraFrame target_cam = compute_chase_camera(
                    last_origin, velocity, hero_cam.angles, behind_dist, height_offset,
                    hero_cam.fov, cfg.side_offset, cfg.camera_angle);
                phase_elapsed = 0.0f;
                float w = 1.0f;
                if (cfg.blend_in_s > 1.0e-4f) {
                    phase = FollowPhase::BlendIn;
                    w = 0.0f;
                } else {
                    phase = FollowPhase::Following;
                    w = 1.0f;
                }
                const CameraFrame initial =
                    (w >= 1.0f) ? target_cam : blend_camera(hero_cam, target_cam, w);
                hold_cam = initial;
                last_output_cam = initial;
                last_blend_weight = w;

                out.override_camera = true;
                out.phase = phase;
                out.source = source;
                out.tracked_slot = tracked_slot;
                out.tracked_entity_index = tracked_entity_index;
                out.tracked_handle = tracked_handle;
                out.tracked_effect_id = tracked_effect_id;
                out.blend_weight = w;
                out.distance_hu = dist_to_ref(last_origin);
                copy_tracked_name(out.tracked_name);
                out.camera = initial;
                return out;
            }
            return out;
        }

        // 3. Hold at impact / despawn frame.
        if (phase == FollowPhase::HoldImpact) {
            phase_elapsed += dt;
            if (return_to_hero && phase_elapsed >= cfg.hold_s) {
                const float overshoot = (std::max)(0.0f, phase_elapsed - cfg.hold_s);
                if (cfg.blend_out_s > 1.0e-4f) {
                    phase = FollowPhase::BlendOut;
                    phase_elapsed = overshoot;
                    const float dur = (std::max)(1.0e-4f, cfg.blend_out_s);
                    const float u = std::clamp(phase_elapsed / dur, 0.0f, 1.0f);
                    const float w = 1.0f - smoothstep01(u);
                    const CameraFrame blended = blend_camera(hero_cam, hold_cam, w);
                    last_output_cam = blended;
                    last_blend_weight = w;
                    out.override_camera = true;
                    out.phase = FollowPhase::BlendOut;
                    out.source = source;
                    out.tracked_slot = tracked_slot;
                    out.tracked_entity_index = tracked_entity_index;
                    out.tracked_handle = tracked_handle;
                    out.tracked_effect_id = tracked_effect_id;
                    out.blend_weight = w;
                    copy_tracked_name(out.tracked_name);
                    out.camera = blended;
                    if (u >= 1.0f)
                        clear_track();
                    return out;
                }
                clear_track();
                return out;
            }
            last_output_cam = hold_cam;
            last_blend_weight = 1.0f;
            out.override_camera = true;
            out.phase = FollowPhase::HoldImpact;
            out.source = source;
            out.tracked_slot = tracked_slot;
            out.tracked_entity_index = tracked_entity_index;
            out.tracked_handle = tracked_handle;
            out.tracked_effect_id = tracked_effect_id;
            out.blend_weight = 1.0f;
            copy_tracked_name(out.tracked_name);
            out.camera = hold_cam;
            return out;
        }

        // 4. Smoothstep BlendOut back to hero camera.
        if (phase == FollowPhase::BlendOut) {
            phase_elapsed += dt;
            const float dur = (std::max)(1.0e-4f, cfg.blend_out_s);
            const float u = std::clamp(phase_elapsed / dur, 0.0f, 1.0f);
            const float w = 1.0f - smoothstep01(u);
            const CameraFrame blended = blend_camera(hero_cam, hold_cam, w);
            last_output_cam = blended;
            last_blend_weight = w;
            out.override_camera = true;
            out.phase = FollowPhase::BlendOut;
            out.source = source;
            out.tracked_slot = tracked_slot;
            out.tracked_entity_index = tracked_entity_index;
            out.tracked_handle = tracked_handle;
            out.tracked_effect_id = tracked_effect_id;
            out.blend_weight = w;
            copy_tracked_name(out.tracked_name);
            out.camera = blended;
            if (u >= 1.0f)
                clear_track();
            return out;
        }

        return out;
    }

private:
    void clear_track() noexcept {
        phase = FollowPhase::Idle;
        source = TrackSource::None;
        tracked_slot = 0;
        tracked_entity_index = 0;
        tracked_handle = 0;
        tracked_effect_id = 0;
        tracked_name[0] = '\0';
        phase_elapsed = 0.0f;
        last_blend_weight = 0.0f;
    }
};

// Smooth Attach Aiming (ADS) sub-framing blend state machine.
struct AttachAimingState {
    float raw_weight = 0.0f;
    float hold_remaining = 0.0f;

    void reset() noexcept {
        raw_weight = 0.0f;
        hold_remaining = 0.0f;
    }

    // Returns smoothstepped aiming blend weight in [0, 1] and writes out_cam.
    float step(const proj_follow_wire::Config& cfg, bool is_aiming_now, float dt_raw, bool paused,
               const CameraFrame& base_cam, float game_fov, CameraFrame& out_cam) noexcept {
        out_cam = base_cam;
        if (!cfg.attach_aiming) {
            reset();
            return 0.0f;
        }
        const float dt = std::clamp(std::isfinite(dt_raw) ? dt_raw : (1.0f / 60.0f),
                                    1.0f / 240.0f, 0.1f);
        if (!paused) {
            const float blend_s = std::clamp(cfg.aiming_blend_s, 0.0f, 3.0f);
            if (is_aiming_now) {
                hold_remaining = std::clamp(cfg.aiming_hold_s, 0.0f, 5.0f);
                if (blend_s <= 1.0e-4f)
                    raw_weight = 1.0f;
                else
                    raw_weight = (std::min)(1.0f, raw_weight + dt / blend_s);
            } else if (hold_remaining > 0.0f) {
                hold_remaining = (std::max)(0.0f, hold_remaining - dt);
            } else {
                if (blend_s <= 1.0e-4f)
                    raw_weight = 0.0f;
                else
                    raw_weight = (std::max)(0.0f, raw_weight - dt / blend_s);
            }
        }

        const float w = smoothstep01(raw_weight);
        if (w <= 1.0e-6f)
            return 0.0f;

        const auto axes =
            dolly::source_axes(base_cam.angles[0], base_cam.angles[1], base_cam.angles[2]);
        const double ox = double(cfg.aiming_offset[0]) * double(w);
        const double oy = double(cfg.aiming_offset[1]) * double(w);
        const double oz = double(cfg.aiming_offset[2]) * double(w);
        out_cam.pos[0] = float(double(base_cam.pos[0]) + axes.forward[0] * ox +
                               axes.right[0] * oy + axes.up[0] * oz);
        out_cam.pos[1] = float(double(base_cam.pos[1]) + axes.forward[1] * ox +
                               axes.right[1] * oy + axes.up[1] * oz);
        out_cam.pos[2] = float(double(base_cam.pos[2]) + axes.forward[2] * ox +
                               axes.right[2] * oy + axes.up[2] * oz);
        for (int i = 0; i < 3; ++i)
            out_cam.angles[i] = base_cam.angles[i] + cfg.aiming_rotate[i] * w;

        if (cfg.aiming_fov > 1.0f && base_cam.fov > 1.0f) {
            out_cam.fov = base_cam.fov + (cfg.aiming_fov - base_cam.fov) * w;
        } else if (cfg.aiming_zoom_game && std::isfinite(game_fov) && game_fov > 1.0f &&
                   game_fov < 179.0f && base_cam.fov > 1.0f) {
            out_cam.fov = base_cam.fov + (game_fov - base_cam.fov) * w;
        }
        return w;
    }
};

} // namespace dolly::proj_follow_runtime
