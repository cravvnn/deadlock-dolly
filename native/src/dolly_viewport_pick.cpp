#include "dolly_viewport_pick.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dolly {
namespace {

double dot3(const double a[3], const double b[3]) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

}  // namespace

std::uint32_t pick_height_to_anchor(double height_frac) noexcept {
    if (!std::isfinite(height_frac))
        return kPickAnchorChest;
    if (height_frac < 0.25)
        return kPickAnchorOrigin;
    if (height_frac < 0.50)
        return kPickAnchorPelvis;
    if (height_frac < 0.78)
        return kPickAnchorChest;
    return kPickAnchorHead;
}

bool ray_capsule_hit(const double ray_origin[3], const double ray_dir[3],
                     const double cap_bottom[3], const double cap_top[3], double radius,
                     double& out_t, double out_point[3], double& out_height_frac) noexcept {
    if (!std::isfinite(radius) || radius <= 0.0)
        return false;
    const double dir_len_sq = dot3(ray_dir, ray_dir);
    if (!std::isfinite(dir_len_sq) || dir_len_sq < 1e-12)
        return false;
    const double inv_dir = 1.0 / std::sqrt(dir_len_sq);
    const double d[3]{ray_dir[0] * inv_dir, ray_dir[1] * inv_dir, ray_dir[2] * inv_dir};

    // Closest points between ray P(t) = ray_origin + t * d (t >= 0) and
    // segment Q(s) = cap_bottom + s * u (s in [0, 1]).
    const double u[3]{cap_top[0] - cap_bottom[0], cap_top[1] - cap_bottom[1],
                      cap_top[2] - cap_bottom[2]};
    const double w0[3]{ray_origin[0] - cap_bottom[0], ray_origin[1] - cap_bottom[1],
                       ray_origin[2] - cap_bottom[2]};
    const double a = 1.0;  // dot(d, d)
    const double b = dot3(d, u);
    const double c = dot3(u, u);
    const double d0 = dot3(d, w0);
    const double e0 = dot3(u, w0);
    const double denom = a * c - b * b;

    double t = 0.0;
    double s = 0.0;
    if (c < 1e-9) {
        // Degenerate sphere at cap_bottom.
        s = 0.0;
        t = std::max(0.0, -d0);
    } else if (denom < 1e-9) {
        // Ray nearly parallel to capsule axis: check closest of endpoints.
        s = std::clamp(e0 / c, 0.0, 1.0);
        t = std::max(0.0, -(d0 - b * s));
    } else {
        s = std::clamp((a * e0 - b * d0) / denom, 0.0, 1.0);
        t = (b * s - d0);
        if (t < 0.0) {
            t = 0.0;
            s = std::clamp(e0 / c, 0.0, 1.0);
        }
    }

    double p[3]{ray_origin[0] + t * d[0], ray_origin[1] + t * d[1], ray_origin[2] + t * d[2]};
    double q[3]{cap_bottom[0] + s * u[0], cap_bottom[1] + s * u[1], cap_bottom[2] + s * u[2]};
    const double diff[3]{p[0] - q[0], p[1] - q[1], p[2] - q[2]};
    const double dist_sq = dot3(diff, diff);
    if (!std::isfinite(dist_sq) || dist_sq > radius * radius || t <= 1e-4)
        return false;

    // Back off slightly toward camera surface of the capsule for accurate hit_world.
    const double chord = std::sqrt(std::max(0.0, radius * radius - dist_sq));
    const double t_hit = std::max(1e-4, t - chord);
    out_t = t_hit;
    out_point[0] = ray_origin[0] + t_hit * d[0];
    out_point[1] = ray_origin[1] + t_hit * d[1];
    out_point[2] = ray_origin[2] + t_hit * d[2];
    out_height_frac = s;
    return true;
}

bool pick_nearest_candidate(const double ray_origin[3], const double ray_dir[3],
                            const PickCandidate* candidates, std::size_t count,
                            PickHit& out_hit) noexcept {
    out_hit = {};
    if (!candidates || count == 0)
        return false;
    const std::size_t n = std::min(count, kPickMaxCandidates);
    double best_t = 1e30;
    bool found = false;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& c = candidates[i];
        if (c.kind == PickTargetKind::None)
            continue;
        double t = 0.0, h = 0.5;
        double pt[3]{};
        if (!ray_capsule_hit(ray_origin, ray_dir, c.capsule_bottom, c.capsule_top, c.radius, t, pt,
                             h))
            continue;
        if (t < best_t) {
            best_t = t;
            found = true;
            out_hit.valid = true;
            out_hit.kind = c.kind;
            out_hit.uid = c.uid;
            out_hit.roster_index = c.roster_index;
            out_hit.handle = c.handle;
            out_hit.entity_index = c.entity_index;
            out_hit.model = c.model;
            out_hit.distance = t;
            for (int k = 0; k < 3; ++k)
                out_hit.hit_world[k] = pt[k];
            out_hit.anchor = (c.kind == PickTargetKind::ReplayHero ||
                              c.kind == PickTargetKind::StageCharacter)
                                 ? pick_height_to_anchor(h)
                                 : kPickAnchorOrigin;
            std::memcpy(out_hit.label, c.label, sizeof(out_hit.label));
            out_hit.label[sizeof(out_hit.label) - 1] = '\0';
            std::memcpy(out_hit.model_path, c.model_path, sizeof(out_hit.model_path));
            out_hit.model_path[sizeof(out_hit.model_path) - 1] = '\0';
        }
    }
    return found;
}

bool pick_world_surface_hit(const double ray_origin[3], const float world_pos[3],
                            PickHit& out_hit) noexcept {
    out_hit = {};
    if (!ray_origin || !world_pos)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(ray_origin[i]) || !std::isfinite(world_pos[i]))
            return false;
    const double dx = double(world_pos[0]) - ray_origin[0];
    const double dy = double(world_pos[1]) - ray_origin[1];
    const double dz = double(world_pos[2]) - ray_origin[2];
    const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(dist) || dist < 1.0 || dist > 1e6)
        return false;
    out_hit.valid = true;
    out_hit.kind = PickTargetKind::WorldSurface;
    out_hit.distance = dist;
    out_hit.hit_world[0] = double(world_pos[0]);
    out_hit.hit_world[1] = double(world_pos[1]);
    out_hit.hit_world[2] = double(world_pos[2]);
    out_hit.anchor = kPickAnchorOrigin;
    std::snprintf(out_hit.label, sizeof(out_hit.label), "Surface");
    return true;
}

bool pack_pick_commit(PickIntent intent, const PickHit& hit, std::uint32_t context_uid,
                      std::uint32_t roster_sequence, double& out_value,
                      CameraPose& out_pose) noexcept {
    if (intent == PickIntent::None || !hit.valid || hit.kind == PickTargetKind::None)
        return false;
    const std::uint32_t packed = (static_cast<std::uint32_t>(intent) & 0xFFu) |
                                 ((static_cast<std::uint32_t>(hit.kind) & 0xFu) << 8) |
                                 ((hit.anchor & 0xFu) << 12) | ((context_uid & 0xFFFFu) << 16);
    out_value = static_cast<double>(packed);
    out_pose.fill(0.0);
    if (hit.kind == PickTargetKind::WorldSurface) {
        out_pose[0] = hit.hit_world[0];
        out_pose[1] = hit.hit_world[1];
        out_pose[2] = hit.hit_world[2];
        out_pose[3] = hit.distance;
    } else {
        out_pose[0] = static_cast<double>(hit.uid);
        out_pose[1] = static_cast<double>(hit.handle);
        out_pose[2] = static_cast<double>(hit.entity_index);
        out_pose[3] = static_cast<double>(static_cast<std::uint32_t>(hit.model & 0xFFFFFFFFull));
        out_pose[4] = static_cast<double>(static_cast<std::uint32_t>(hit.model >> 32));
        out_pose[5] = static_cast<double>(hit.roster_index);
        out_pose[6] = static_cast<double>(roster_sequence);
    }
    return true;
}

const char* pick_intent_label(PickIntent intent) noexcept {
    switch (intent) {
    case PickIntent::FollowHero:
        return "Follow hero";
    case PickIntent::AttachBoneHero:
        return "Attach camera";
    case PickIntent::DofFocusTarget:
        return "Focus target";
    case PickIntent::CinemaLookAt:
        return "Look-At target";
    case PickIntent::LightTarget:
        return "Light target";
    case PickIntent::LightIsolation:
        return "Isolate hero";
    case PickIntent::ConstraintTarget:
        return "Constraint target";
    case PickIntent::WorldFocusPoint:
        return "Focus surface";
    default:
        return "Pick target";
    }
}

const char* pick_anchor_label(std::uint32_t anchor) noexcept {
    switch (anchor) {
    case kPickAnchorOrigin:
        return "Origin";
    case kPickAnchorPelvis:
        return "Pelvis";
    case kPickAnchorChest:
        return "Chest";
    case kPickAnchorHead:
        return "Head";
    default:
        return "Body";
    }
}

}  // namespace dolly
