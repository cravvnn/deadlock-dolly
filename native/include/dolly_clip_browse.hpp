#pragma once
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace dolly::clip_browse {

enum class Badge : std::uint8_t { Ok = 0, Retarget, Additive, Static, Count };
inline constexpr std::size_t kBadgeCount = std::size_t(Badge::Count);
inline constexpr const char* kBadgeLabels[kBadgeCount] = {"OK", "RETARGET", "ADDITIVE",
                                                          "STATIC"};

Badge classify(const scene_sandbox_runtime::ClipRow& row) noexcept;
const char* badge_label(Badge badge) noexcept;

inline constexpr int kCategoryFacets = 1 + int(scene_sandbox_runtime::kClipCategoryCount);
inline constexpr int kBadgeFacets = 1 + int(kBadgeCount);

struct Query {
    std::string search;      // whitespace-separated words, all must match
    int category = 0;
    int badge = 0;
    bool favorites = false;
};

struct Filtered {
    std::vector<std::uint32_t> visible;
    int category_counts[kCategoryFacets]{};
    int badge_counts[kBadgeFacets]{};
    int favorites = 0;
    int total = 0;
};

std::vector<std::string> search_words(std::string_view text);
bool matches(const scene_sandbox_runtime::ClipRow& row, const std::vector<std::string>& words);
void filter(const std::vector<scene_sandbox_runtime::ClipRow>& rows,
            const std::set<std::uint32_t>& favorites, const Query& query, Filtered& out);

struct StickRig {
    std::vector<int> bones;
    std::vector<int> parent;
    std::vector<rig::Side> side;
    int root = -1;
    int head = -1;
    std::size_t skeleton_size = 0;
    bool empty() const noexcept { return bones.empty(); }
};

inline constexpr std::size_t kMaxStickBones = 160;
StickRig build_stick_rig(const std::vector<std::int16_t>& parents,
                         const std::vector<rig::BoneClass>& classes);

struct Bounds {
    float min[3]{}, max[3]{};
    bool valid = false;
    float radius() const noexcept;
};
Bounds stick_bounds(const StickRig& rig, const std::vector<float>& positions);

struct Orbit {
    float yaw = 35.0f;
    float pitch = 12.0f;
    float zoom = 1.0f;
};
inline constexpr float kMinPitch = -10.0f, kMaxPitch = 80.0f;
inline constexpr float kMinZoom = 0.5f, kMaxZoom = 3.0f;
inline constexpr float kOrbitDegreesPerPixel = 0.45f;
void orbit_drag(Orbit& orbit, float dx, float dy, float scale) noexcept;
void orbit_wheel(Orbit& orbit, float wheel) noexcept;
void orbit_reset(Orbit& orbit) noexcept;

struct Camera {
    float eye[3]{}, forward[3]{}, right[3]{}, up[3]{};
    float focal = 0.0f;
    float centre[2]{};
    float near_plane = 0.0f;
    bool valid = false;
};
inline constexpr float kStickFov = 30.0f;
Camera make_camera(const Orbit& orbit, const float target[3], float radius, float x0, float y0,
                   float x1, float y1, float fill = 0.82f) noexcept;
bool project(const Camera& camera, const float point[3], float& x, float& y,
             float& depth) noexcept;

struct Projected {
    std::vector<float> x, y, depth;
    std::vector<char> visible;
    std::vector<int> order;
    float min_depth = 0.0f, max_depth = 0.0f;
    float min_x = 0, min_y = 0, max_x = 0, max_y = 0;
    std::size_t count = 0;
};
void project_rig(const Camera& camera, const StickRig& rig, const std::vector<float>& positions,
                 Projected& out);

}
