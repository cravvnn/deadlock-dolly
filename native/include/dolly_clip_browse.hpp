#pragma once
// Browse clips popup: the engine-free, ImGui-free half.
//
//   * One-word clip status badges (OK / RETARGET / ADDITIVE / STATIC) and the
//     faceted filter of a character's clip catalog: multi-word search, scope
//     (Favorites), category and status, each with live counts that follow the
//     other filters.
//   * The stick-figure preview: which bones draw (the anatomical chain only,
//     never face, cloth, twist or helper clutter), the orbit camera and the
//     perspective projection onto a 2D canvas.
//
// Coordinates are Source model space: +X forward, +Y left, +Z up (the hero
// bind poses face +X). Screen space is pixels, +y down.
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace dolly::clip_browse {

// ----- Status badges ----------------------------------------------------------

enum class Badge : std::uint8_t { Ok = 0, Retarget, Additive, Static, Count };
inline constexpr std::size_t kBadgeCount = std::size_t(Badge::Count);
// The one label source for clip status: Browse clips' badges and the Studio
// clip Status dropdown both read these words (the prototype's).
inline constexpr const char* kBadgeLabels[kBadgeCount] = {"OK", "Retarget", "Additive",
                                                          "Static"};

// One word per clip, first match wins:
//   Static    a one-frame pose clip (frames <= 1);
//   Additive  an additive-only clip (no +non_additive sibling to play);
//   Retarget  another hero's or a shared clip, retargeted by bone name;
//   OK        the character's own skeleton, non-additive, frames > 1.
Badge classify(const scene_sandbox_runtime::ClipRow& row) noexcept;
const char* badge_label(Badge badge) noexcept;

// ----- Filter -------------------------------------------------------------------

// Category facet: 0 All, 1 + scene_sandbox_runtime::kClipCategoryLabels index.
inline constexpr int kCategoryFacets = 1 + int(scene_sandbox_runtime::kClipCategoryCount);
// Status facet: 0 All, 1 + Badge.
inline constexpr int kBadgeFacets = 1 + int(kBadgeCount);

struct Query {
    std::string search;      // whitespace-separated words, all must match
    int category = 0;        // category facet
    int badge = 0;           // status facet
    bool favorites = false;  // only favorite clips
};

struct Filtered {
    std::vector<std::uint32_t> visible;  // row indices, catalog order
    // Counts of each facet under every other active filter (search, favorites
    // and the other facet), so a choice says what it would show.
    int category_counts[kCategoryFacets]{};
    int badge_counts[kBadgeFacets]{};
    int favorites = 0;  // favorites under search, category and status
    int total = 0;      // rows in the catalog
};

// Lowercase words of a search string.
std::vector<std::string> search_words(std::string_view text);
bool matches(const scene_sandbox_runtime::ClipRow& row, const std::vector<std::string>& words);
void filter(const std::vector<scene_sandbox_runtime::ClipRow>& rows,
            const std::set<std::uint32_t>& favorites, const Query& query, Filtered& out);

// ----- Stick figure -------------------------------------------------------------------

// The bones a stick figure draws and how they connect.
struct StickRig {
    std::vector<int> bones;    // skeleton indices, parents first
    std::vector<int> parent;   // per kept bone: index into `bones` of the nearest kept
                               // ancestor, -1 for none
    std::vector<rig::Side> side;
    int root = -1;  // kept index of the pelvis (else the first kept bone)
    int head = -1;  // kept index of the head, -1 when the skeleton has none
    std::size_t skeleton_size = 0;
    bool empty() const noexcept { return bones.empty(); }
};

// The anatomical chain (pelvis, spine, neck, head, clavicles, arms, hands,
// legs, ankles, balls) of the character's own body (rank 0 or 1). A skeleton
// without one (a creature) keeps every non-helper bone instead, at most
// kMaxStickBones of them. `parents` and `classes` have one entry per bone.
inline constexpr std::size_t kMaxStickBones = 160;
StickRig build_stick_rig(const std::vector<std::int16_t>& parents,
                         const std::vector<rig::BoneClass>& classes);

// Model-space bounds of the kept bones of a pose (x, y, z per skeleton bone).
struct Bounds {
    float min[3]{}, max[3]{};
    bool valid = false;
    float radius() const noexcept;  // half the diagonal
};
Bounds stick_bounds(const StickRig& rig, const std::vector<float>& positions);

// Turntable orbit around the character. Yaw turns about +Z (0 looks at the
// character's face from the front), pitch raises the eye; zoom > 1 closer.
struct Orbit {
    float yaw = 35.0f;    // degrees
    float pitch = 12.0f;  // degrees, clamped to [kMinPitch, kMaxPitch]
    float zoom = 1.0f;    // clamped to [kMinZoom, kMaxZoom]
};
inline constexpr float kMinPitch = -10.0f, kMaxPitch = 80.0f;
inline constexpr float kMinZoom = 0.5f, kMaxZoom = 3.0f;
inline constexpr float kOrbitDegreesPerPixel = 0.45f;
// A left-drag of (dx, dy) screen pixels at UI scale `scale`.
void orbit_drag(Orbit& orbit, float dx, float dy, float scale) noexcept;
// One wheel step (+1 zooms in).
void orbit_wheel(Orbit& orbit, float wheel) noexcept;
void orbit_reset(Orbit& orbit) noexcept;

struct Camera {
    float eye[3]{}, forward[3]{}, right[3]{}, up[3]{};
    float focal = 0.0f;   // pixels
    float centre[2]{};    // canvas centre, pixels
    float near_plane = 0.0f;
    bool valid = false;
};
// A perspective camera on `orbit` around `target`, framing a sphere of
// `radius` model units in the canvas [x0, x1] x [y0, y1] (screen pixels) with
// `fill` of its smaller side at zoom 1.
inline constexpr float kStickFov = 30.0f;  // vertical, degrees
Camera make_camera(const Orbit& orbit, const float target[3], float radius, float x0, float y0,
                   float x1, float y1, float fill = 0.82f) noexcept;
// Model point -> canvas pixels and view depth. False behind the near plane,
// for an invalid camera or a non-finite point.
bool project(const Camera& camera, const float point[3], float& x, float& y,
             float& depth) noexcept;

// One projected stick figure, drawn far to near.
struct Projected {
    std::vector<float> x, y, depth;  // per kept bone
    std::vector<char> visible;       // per kept bone
    std::vector<int> order;          // kept indices sorted far to near
    float min_depth = 0.0f, max_depth = 0.0f;
    float min_x = 0, min_y = 0, max_x = 0, max_y = 0;  // screen bounds of visible joints
    std::size_t count = 0;                             // visible joints
};
void project_rig(const Camera& camera, const StickRig& rig, const std::vector<float>& positions,
                 Projected& out);

}  // namespace dolly::clip_browse
