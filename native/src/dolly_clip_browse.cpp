#include "dolly_clip_browse.hpp"

#include <algorithm>
#include <cmath>

namespace dolly::clip_browse {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegrees = kPi / 180.0f;

bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}
float dot3(const float a[3], const float b[3]) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
void cross3(const float a[3], const float b[3], float out[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
bool normalize3(float v[3]) noexcept {
    const float length = std::sqrt(dot3(v, v));
    if (!(length > 1e-6f) || !std::isfinite(length))
        return false;
    for (int axis = 0; axis < 3; ++axis)
        v[axis] /= length;
    return true;
}
bool body_role(rig::Role role) noexcept {
    switch (role) {
    case rig::Role::Pelvis:
    case rig::Role::Spine:
    case rig::Role::Neck:
    case rig::Role::Head:
    case rig::Role::Clavicle:
    case rig::Role::ArmUpper:
    case rig::Role::ArmLower:
    case rig::Role::Hand:
    case rig::Role::LegUpper:
    case rig::Role::LegLower:
    case rig::Role::Ankle:
    case rig::Role::Ball:
        return true;
    default:
        return false;
    }
}

}  // namespace

// ----- Badges ----------------------------------------------------------------------

Badge classify(const scene_sandbox_runtime::ClipRow& row) noexcept {
    if (row.frames <= 1)
        return Badge::Static;
    if (row.additive_only)
        return Badge::Additive;
    if (!row.own)
        return Badge::Retarget;
    return Badge::Ok;
}

const char* badge_label(Badge badge) noexcept {
    const std::size_t index = std::size_t(badge);
    return index < kBadgeCount ? kBadgeLabels[index] : "";
}

// ----- Filter -------------------------------------------------------------------------

std::vector<std::string> search_words(std::string_view text) {
    std::vector<std::string> words;
    std::string word;
    for (std::size_t at = 0; at <= text.size(); ++at) {
        const char c = at < text.size() ? text[at] : ' ';
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!word.empty())
                words.push_back(word);
            word.clear();
            continue;
        }
        word.push_back(c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c);
    }
    return words;
}

bool matches(const scene_sandbox_runtime::ClipRow& row, const std::vector<std::string>& words) {
    for (const auto& word : words)
        if (row.haystack.find(word) == std::string::npos)
            return false;
    return true;
}

void filter(const std::vector<scene_sandbox_runtime::ClipRow>& rows,
            const std::set<std::uint32_t>& favorites, const Query& query, Filtered& out) {
    out.visible.clear();
    std::fill(std::begin(out.category_counts), std::end(out.category_counts), 0);
    std::fill(std::begin(out.badge_counts), std::end(out.badge_counts), 0);
    out.favorites = 0;
    out.total = int(rows.size());
    const auto words = search_words(query.search);
    const int category = std::clamp(query.category, 0, kCategoryFacets - 1);
    const int badge = std::clamp(query.badge, 0, kBadgeFacets - 1);
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        if (!matches(row, words))
            continue;
        const bool favorite = favorites.count(row.id) != 0;
        const int row_category =
            1 + std::min<int>(row.category, int(scene_sandbox_runtime::kClipCategoryCount) - 1);
        const int row_badge = 1 + int(classify(row));
        const bool in_category = category == 0 || category == row_category;
        const bool in_badge = badge == 0 || badge == row_badge;
        if (in_category && in_badge)
            out.favorites += favorite;
        if (query.favorites && !favorite)
            continue;
        if (in_badge) {
            ++out.category_counts[0];
            ++out.category_counts[row_category];
        }
        if (in_category) {
            ++out.badge_counts[0];
            ++out.badge_counts[row_badge];
        }
        if (in_category && in_badge)
            out.visible.push_back(std::uint32_t(index));
    }
}

// ----- Stick rig ------------------------------------------------------------------------

StickRig build_stick_rig(const std::vector<std::int16_t>& parents,
                         const std::vector<rig::BoneClass>& classes) {
    StickRig rig;
    const std::size_t count = std::min(parents.size(), classes.size());
    rig.skeleton_size = count;
    if (!count)
        return rig;
    std::vector<char> keep(count, 0);
    std::size_t kept = 0;
    for (std::size_t bone = 0; bone < count; ++bone) {
        const auto& c = classes[bone];
        keep[bone] = body_role(c.role) && c.rank <= 1 && !c.helper;
        kept += keep[bone];
    }
    // A creature without a humanoid chain: every non-helper bone.
    if (kept < 3) {
        kept = 0;
        for (std::size_t bone = 0; bone < count; ++bone) {
            keep[bone] = !classes[bone].helper && kept < kMaxStickBones;
            kept += keep[bone];
        }
    }
    std::vector<int> slot(count, -1);
    for (std::size_t bone = 0; bone < count; ++bone) {
        if (!keep[bone])
            continue;
        // Nearest kept ancestor (parents strictly precede children; bounded
        // walk so a malformed list can never loop).
        int up = parents[bone];
        int link = -1;
        for (std::size_t steps = 0; up >= 0 && std::size_t(up) < count && steps < count; ++steps) {
            if (std::size_t(up) < bone && slot[std::size_t(up)] >= 0) {
                link = slot[std::size_t(up)];
                break;
            }
            if (std::size_t(up) >= bone)
                break;
            up = parents[std::size_t(up)];
        }
        slot[bone] = int(rig.bones.size());
        rig.bones.push_back(int(bone));
        rig.parent.push_back(link);
        rig.side.push_back(classes[bone].side);
        if (classes[bone].role == rig::Role::Pelvis && rig.root < 0)
            rig.root = slot[bone];
        if (classes[bone].role == rig::Role::Head && rig.head < 0)
            rig.head = slot[bone];
    }
    if (rig.root < 0 && !rig.bones.empty())
        rig.root = 0;
    return rig;
}

float Bounds::radius() const noexcept {
    if (!valid)
        return 0.0f;
    float sum = 0.0f;
    for (int axis = 0; axis < 3; ++axis)
        sum += (max[axis] - min[axis]) * (max[axis] - min[axis]);
    return 0.5f * std::sqrt(sum);
}

Bounds stick_bounds(const StickRig& rig, const std::vector<float>& positions) {
    Bounds bounds;
    for (int bone : rig.bones) {
        const std::size_t at = std::size_t(bone) * 3;
        if (bone < 0 || at + 3 > positions.size())
            continue;
        const float* p = &positions[at];
        if (!finite3(p))
            continue;
        for (int axis = 0; axis < 3; ++axis) {
            if (!bounds.valid || p[axis] < bounds.min[axis])
                bounds.min[axis] = p[axis];
            if (!bounds.valid || p[axis] > bounds.max[axis])
                bounds.max[axis] = p[axis];
        }
        bounds.valid = true;
    }
    return bounds;
}

// ----- Orbit and projection -------------------------------------------------------------

void orbit_drag(Orbit& orbit, float dx, float dy, float scale) noexcept {
    if (!std::isfinite(dx) || !std::isfinite(dy))
        return;
    const float rate = kOrbitDegreesPerPixel / std::max(scale, 0.25f);
    orbit.yaw = std::fmod(orbit.yaw - dx * rate, 360.0f);
    if (orbit.yaw < -180.0f)
        orbit.yaw += 360.0f;
    else if (orbit.yaw > 180.0f)
        orbit.yaw -= 360.0f;
    orbit.pitch = std::clamp(orbit.pitch + dy * rate, kMinPitch, kMaxPitch);
}

void orbit_wheel(Orbit& orbit, float wheel) noexcept {
    if (!std::isfinite(wheel) || wheel == 0.0f)
        return;
    orbit.zoom = std::clamp(orbit.zoom * std::pow(1.15f, wheel), kMinZoom, kMaxZoom);
}

void orbit_reset(Orbit& orbit) noexcept { orbit = Orbit{}; }

Camera make_camera(const Orbit& orbit, const float target[3], float radius, float x0, float y0,
                   float x1, float y1, float fill) noexcept {
    Camera camera;
    const float width = x1 - x0, height = y1 - y0;
    if (!finite3(target) || !std::isfinite(radius) || !(radius > 1e-3f) ||
        !(width > 1.0f) || !(height > 1.0f) || !std::isfinite(width) || !std::isfinite(height))
        return camera;
    const float yaw = (std::isfinite(orbit.yaw) ? orbit.yaw : 0.0f) * kDegrees;
    const float pitch =
        std::clamp(std::isfinite(orbit.pitch) ? orbit.pitch : 0.0f, kMinPitch, kMaxPitch) *
        kDegrees;
    const float zoom =
        std::clamp(std::isfinite(orbit.zoom) ? orbit.zoom : 1.0f, kMinZoom, kMaxZoom);
    // The figure faces +X: yaw 0 puts the eye in front of it.
    const float offset[3] = {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw),
                             std::sin(pitch)};
    const float half = std::tan(kStickFov * 0.5f * kDegrees);
    const float side = std::min(width, height);
    camera.focal = (height * 0.5f) / half;
    // Distance so the sphere spans `fill` of the smaller side.
    const float wanted = std::clamp(fill, 0.1f, 1.0f) * side * 0.5f;
    const float distance = std::max(radius * camera.focal / wanted, radius * 1.25f) / zoom;
    for (int axis = 0; axis < 3; ++axis) {
        camera.eye[axis] = target[axis] + offset[axis] * distance;
        camera.forward[axis] = -offset[axis];
    }
    const float world_up[3] = {0.0f, 0.0f, 1.0f};
    cross3(camera.forward, world_up, camera.right);
    if (!normalize3(camera.right))
        return camera;
    cross3(camera.right, camera.forward, camera.up);
    if (!normalize3(camera.up))
        return camera;
    camera.centre[0] = (x0 + x1) * 0.5f;
    camera.centre[1] = (y0 + y1) * 0.5f;
    camera.near_plane = std::max(distance * 0.02f, 0.5f);
    camera.valid = finite3(camera.eye) && std::isfinite(camera.focal);
    return camera;
}

bool project(const Camera& camera, const float point[3], float& x, float& y,
             float& depth) noexcept {
    if (!camera.valid || !finite3(point))
        return false;
    const float d[3] = {point[0] - camera.eye[0], point[1] - camera.eye[1],
                        point[2] - camera.eye[2]};
    depth = dot3(d, camera.forward);
    if (!(depth > camera.near_plane))
        return false;
    x = camera.centre[0] + dot3(d, camera.right) / depth * camera.focal;
    y = camera.centre[1] - dot3(d, camera.up) / depth * camera.focal;
    return std::isfinite(x) && std::isfinite(y);
}

void project_rig(const Camera& camera, const StickRig& rig, const std::vector<float>& positions,
                 Projected& out) {
    const std::size_t count = rig.bones.size();
    out.x.assign(count, 0.0f);
    out.y.assign(count, 0.0f);
    out.depth.assign(count, 0.0f);
    out.visible.assign(count, 0);
    out.order.resize(count);
    out.count = 0;
    out.min_depth = out.max_depth = 0.0f;
    out.min_x = out.min_y = out.max_x = out.max_y = 0.0f;
    for (std::size_t kept = 0; kept < count; ++kept) {
        out.order[kept] = int(kept);
        const std::size_t at = std::size_t(rig.bones[kept]) * 3;
        if (at + 3 > positions.size())
            continue;
        float x = 0, y = 0, depth = 0;
        if (!project(camera, &positions[at], x, y, depth))
            continue;
        out.x[kept] = x;
        out.y[kept] = y;
        out.depth[kept] = depth;
        out.visible[kept] = 1;
        if (!out.count) {
            out.min_depth = out.max_depth = depth;
            out.min_x = out.max_x = x;
            out.min_y = out.max_y = y;
        } else {
            out.min_depth = std::min(out.min_depth, depth);
            out.max_depth = std::max(out.max_depth, depth);
            out.min_x = std::min(out.min_x, x);
            out.max_x = std::max(out.max_x, x);
            out.min_y = std::min(out.min_y, y);
            out.max_y = std::max(out.max_y, y);
        }
        ++out.count;
    }
    std::stable_sort(out.order.begin(), out.order.end(),
                     [&](int a, int b) { return out.depth[std::size_t(a)] > out.depth[std::size_t(b)]; });
}

}  // namespace dolly::clip_browse
