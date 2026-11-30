// Scene sandbox viewport overlay: placed objects, the live drop reticle, the
// clickable 3D gizmo and the editor-only light helpers. It is created before the
// rail into its own full-stage window, so the rail, its drawers and the
// transport stay on top for input and pixels. All edits go through the existing
// bounded editor action queue; the project is never mutated mid-drag.
#include "dolly_overlay_panel.hpp"
#include "dolly_object_picker.hpp"
#include "dolly_overlay.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_scrub_math.hpp"
#include "dolly_weather_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace t = rail_theme;
namespace ss = scene_sandbox;

using Vec3 = std::array<double, 3>;

// World length of each clickable Move axis. Short enough to hug the object,
// long enough that a 10 px hit band is a comfortable grab.
constexpr float kAxisWorldLength = 64.0f;
// A depth probe younger than this many request frames is still the surface
// under the cursor; anything older falls back to the map ground.
constexpr double kProbeFreshFrames = 3.0;
// The probe must reproject within this many screen pixels of the cursor,
// otherwise a stale sample from a previous angle would place the object
// somewhere the user is not pointing at.
constexpr double kProbeScreenRadius = 64.0;

// A held Move gesture owns the mouse wheel for push / pull.
bool gizmo_wheel_mode(const SandboxUiState& sandbox) {
    return sandbox.gizmo.active && sandbox.gizmo.mode == 0;
}

const char* sandbox_drop_kind(const SandboxUiState& sandbox) {
    switch (sandbox.drop_source) {
    case 0:
        return "Surface";
    case 2:
        return "Distance";
    default:
        return "Ground";
    }
}

bool sandbox_place_at(SandboxUiState& sandbox, const VisualizationView& view, ImVec2 screen,
                      Vec3& point) {
    if (!sandbox.ground || sandbox.drag_distance_override) {
        // Distance: the session depth the wheel pushes and pulls.
        sandbox.drop_source = 2;
        return object_place_view(view, screen.x, screen.y, PlaceMode::Distance,
                                 sandbox.place_distance, 0.0, point);
    }
    // Prefer the fresh live scene-depth surface: roofs, stairs, props and
    // streets. The probe is a single staged texel requested while dragging, so
    // it costs nothing when nothing is being placed.
    const auto probe = weather_runtime::surface_probe_result();
    if (probe.valid &&
        double(probe.frame) + kProbeFreshFrames >=
            double(weather_runtime::surface_probe_serial())) {
        const Vec3 world{probe.world_pos[0], probe.world_pos[1], probe.world_pos[2]};
        VisualizationPoint projected{};
        bool finite = true;
        for (double value : world)
            finite &= std::isfinite(value);
        if (finite && project_visualization_point(view, world, projected)) {
            const double dx = double(projected.x) - double(screen.x);
            const double dy = double(projected.y) - double(screen.y);
            if (dx * dx + dy * dy <= kProbeScreenRadius * kProbeScreenRadius) {
                point = world;
                sandbox.drop_source = 0;
                if (sandbox.snap_grid) {
                    // Snap the horizontal grid only: rounding Z would lift the
                    // drop off the roof or stair the depth probe found.
                    point[0] = std::round(point[0] / 16.0) * 16.0;
                    point[1] = std::round(point[1] / 16.0) * 16.0;
                }
                return true;
            }
        }
    }
    // Map ground: the baked collision grid, then the aim ray, then refinement.
    sandbox.drop_source = 1;
    double plane_z = 0.0;
    float map_z = 0.0f;
    if (weather_runtime::ground_height_at(float(view.pose[0]), float(view.pose[1]),
                                          float(view.pose[2]), map_z)) {
        plane_z = double(map_z);
    } else if (view.pose[2] <= 0.0 || view.pose[2] > 512.0) {
        plane_z = view.pose[2] - 128.0;
    }
    if (!object_place_view(view, screen.x, screen.y, PlaceMode::Ground, sandbox.place_distance,
                           plane_z, point))
        return false;
    for (int step = 0; step < 3; ++step) {
        float hit_z = 0.0f;
        if (!weather_runtime::ground_height_at(float(point[0]), float(point[1]),
                                               float(view.pose[2]), hit_z))
            break;
        if (std::abs(double(hit_z) - point[2]) < 1.0)
            break;
        Vec3 refined{};
        if (!object_place_view(view, screen.x, screen.y, PlaceMode::Ground, 600.0, double(hit_z),
                               refined))
            break;
        point = refined;
    }
    if (sandbox.snap_grid)
        object_snap_point(point, 16.0);
    return true;
}

// Small camera-facing quad, used for the object marker and axis tips.
void diamond(ImDrawList* dl, ImVec2 centre, float radius, ImU32 colour) {
    dl->AddQuadFilled(ImVec2(centre.x, centre.y - radius), ImVec2(centre.x + radius, centre.y),
                      ImVec2(centre.x, centre.y + radius), ImVec2(centre.x - radius, centre.y),
                      colour);
}

// A thin label pill; kept inside the display so the drop target never reads
// through the screen edge.
void pill(ImDrawList* dl, ImVec2 at, const char* text, ImVec2 display, float scale) {
    const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 22) * scale;
    const float height = 24 * scale;
    ImVec2 min(at.x + 14 * scale, at.y + 18 * scale);
    min.x = std::clamp(min.x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
    min.y = std::clamp(min.y, 4 * scale, std::max(4 * scale, display.y - height - 4 * scale));
    const ImVec2 max(min.x + width, min.y + height);
    dl->AddRectFilled(min, max, t::U32(t::bg_surface), 4 * scale);
    dl->AddRect(min, max, t::U32(t::border_default), 4 * scale, 0, scale);
    k::PaintText(dl, k::Role::Small, text, ImVec2(min.x + 11 * scale, min.y + 4 * scale), 16,
                 t::U32(t::text_primary));
}

// The live numeric readout above the pointer. Same dark Kara pill, anchored to
// the cursor instead of the drop point.
void readout_pill(ImDrawList* dl, ImVec2 at, const char* text, ImVec2 display, float scale) {
    const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 20) * scale;
    const float height = 22 * scale;
    ImVec2 min(at.x + 16 * scale, at.y - 30 * scale);
    min.x = std::clamp(min.x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
    min.y = std::clamp(min.y, 4 * scale, std::max(4 * scale, display.y - height - 4 * scale));
    const ImVec2 max(min.x + width, min.y + height);
    dl->AddRectFilled(min, max, t::U32(t::bg_surface), 4 * scale);
    dl->AddRect(min, max, t::U32(t::border_default), 4 * scale, 0, scale);
    k::PaintText(dl, k::Role::Small, text, ImVec2(min.x + 10 * scale, min.y + 3 * scale), 15,
                 t::U32(t::text_primary));
}

// Kara's hover name pill: centred above an object marker, clamped inside the
// stage so it never reads through a screen edge.
void name_pill(ImDrawList* dl, ImVec2 centre, const char* text, ImVec2 display, float scale) {
    const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 22) * scale;
    const float height = 22 * scale;
    ImVec2 min(centre.x - width * .5f, centre.y - 36 * scale);
    min.x = std::clamp(min.x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
    min.y = std::clamp(min.y, 4 * scale, std::max(4 * scale, display.y - height - 4 * scale));
    const ImVec2 max(min.x + width, min.y + height);
    dl->AddRectFilled(min, max, t::U32(t::bg_surface), 4 * scale);
    dl->AddRect(min, max, t::U32(t::border_default), 4 * scale, 0, scale);
    k::PaintText(dl, k::Role::Small, text, ImVec2(min.x + 11 * scale, min.y + 3 * scale), 16,
                 t::U32(t::text_primary));
}

// Screen-space squared distance from a point to a segment.
float segment_distance_sq(ImVec2 p, ImVec2 a, ImVec2 b) {
    const float abx = b.x - a.x, aby = b.y - a.y;
    const float length_sq = abx * abx + aby * aby;
    float t = 0;
    if (length_sq > 1e-6f)
        t = std::clamp(((p.x - a.x) * abx + (p.y - a.y) * aby) / length_sq, 0.f, 1.f);
    const float dx = p.x - (a.x + abx * t), dy = p.y - (a.y + aby * t);
    return dx * dx + dy * dy;
}

bool project_world(const VisualizationView& view, const Vec3& world, ImVec2& out) {
    VisualizationPoint point{};
    if (!project_visualization_point(view, world, point))
        return false;
    out = ImVec2(point.x, point.y);
    return true;
}

ImU32 tint(const ImVec4& colour, float alpha) {
    return ImGui::GetColorU32(ImVec4(colour.x, colour.y, colour.z, alpha));
}

// A projected polyline where each segment is drawn only when both ends are in
// front of the camera and inside the viewport.
void polyline(ImDrawList* dl, const VisualizationView& view, const Vec3* points, int count,
              bool closed, ImU32 colour, float thickness) {
    if (count < 2)
        return;
    ImVec2 previous{};
    bool previous_ok = false;
    const int segments = closed ? count : count - 1;
    for (int index = 0; index <= segments; ++index) {
        const Vec3& world = points[index % count];
        ImVec2 screen{};
        const bool ok = project_world(view, world, screen);
        if (index > 0 && ok && previous_ok)
            dl->AddLine(previous, screen, colour, thickness);
        previous = screen;
        previous_ok = ok;
    }
}

// Truncate a published label to the width a pill can hold. Cuts whole UTF-8
// code points so a display name never renders a broken glyph.
std::string fit_label(std::string_view text, float width_design) {
    std::string fitted(text);
    if (fitted.size() > 512)
        fitted.resize(512);
    while (!fitted.empty() && k::TextWidth(fitted.c_str(), k::Role::Small) > width_design) {
        fitted.pop_back();
        while (!fitted.empty() && (static_cast<unsigned char>(fitted.back()) & 0xC0) == 0x80)
            fitted.pop_back();
    }
    return fitted;
}

// Editor-only staging helper: spot/barn cones, omni radius rings and parallel
// directional arrows. Drawn only while the drawer is open and the replay is
// paused; playback and export never see them.
void draw_light_helper(ImDrawList* dl, const VisualizationView& view, const ss::Item& item,
                       bool selected, float scale) {
    ss::Transform transform{};
    if (!ss::build_transform(item, transform))
        return;
    const Vec3 origin{transform.position[0], transform.position[1], transform.position[2]};
    const Vec3 forward{transform.forward[0], transform.forward[1], transform.forward[2]};
    const double reach = std::clamp(double(item.radius), 16.0, 320.0);
    const ImVec4 source{std::clamp(item.color[0], 0.0f, 1.0f), std::clamp(item.color[1], 0.0f, 1.0f),
                        std::clamp(item.color[2], 0.0f, 1.0f), 1.0f};
    const float alpha = selected ? 0.55f : 0.22f;
    const ImU32 colour = tint(source, alpha);
    const float weight = 1.2f * scale;
    const Vec3 tip{origin[0] + forward[0] * reach, origin[1] + forward[1] * reach,
                   origin[2] + forward[2] * reach};

    // Stable frame around the aim direction.
    Vec3 helper = std::abs(forward[2]) > 0.95 ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
    Vec3 right{forward[1] * helper[2] - forward[2] * helper[1],
               forward[2] * helper[0] - forward[0] * helper[2],
               forward[0] * helper[1] - forward[1] * helper[0]};
    const double right_length =
        std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
    if (!(right_length > 1e-6))
        return;
    for (double& value : right)
        value /= right_length;
    const Vec3 up{right[1] * forward[2] - right[2] * forward[1],
                  right[2] * forward[0] - right[0] * forward[2],
                  right[0] * forward[1] - right[1] * forward[0]};

    const auto ring = [&](const Vec3& centre, double radius, int count, ImU32 ink) {
        if (!(radius > 1e-4))
            return;
        std::array<Vec3, 32> points{};
        count = std::clamp(count, 3, int(points.size()));
        for (int index = 0; index < count; ++index) {
            const double angle = 6.283185307179586 * index / count;
            const double c = std::cos(angle) * radius, s = std::sin(angle) * radius;
            points[std::size_t(index)] = {centre[0] + right[0] * c + up[0] * s,
                                          centre[1] + right[1] * c + up[1] * s,
                                          centre[2] + right[2] * c + up[2] * s};
        }
        polyline(dl, view, points.data(), count, true, ink, weight);
    };

    switch (item.light_type) {
    case ss::kWireSpot:
    case ss::kWireBarn: {
        ImVec2 a{}, b{};
        if (project_world(view, origin, a) && project_world(view, tip, b))
            dl->AddLine(a, b, colour, weight);
        const double outer = std::tan(std::clamp(double(item.outer_cone), 1.0, 89.5) *
                                      3.14159265358979323846 / 180.0) *
                             reach;
        const double inner = std::tan(std::clamp(double(item.inner_cone), 0.0, 89.0) *
                                      3.14159265358979323846 / 180.0) *
                             reach;
        if (item.light_type == ss::kWireBarn) {
            // Oriented beam frame: four corner rays and the rectangle they end on.
            std::array<Vec3, 4> corners{};
            for (int index = 0; index < 4; ++index) {
                const double angle = 1.5707963267948966 * index + 0.7853981633974483;
                const double c = std::cos(angle) * outer, s = std::sin(angle) * outer;
                corners[std::size_t(index)] = {
                    tip[0] + right[0] * c + up[0] * s, tip[1] + right[1] * c + up[1] * s,
                    tip[2] + right[2] * c + up[2] * s};
            }
            polyline(dl, view, corners.data(), 4, true, colour, weight);
            for (const Vec3& corner : corners) {
                ImVec2 a2{}, b2{};
                if (project_world(view, origin, a2) && project_world(view, corner, b2))
                    dl->AddLine(a2, b2, colour, weight);
            }
        } else {
            ring(tip, outer, 20, colour);
            if (inner > 0)
                ring(tip, inner, 16, tint(source, alpha * 0.7f));
            for (int index = 0; index < 8; ++index) {
                const double angle = 6.283185307179586 * index / 8.0;
                const double c = std::cos(angle) * outer, s = std::sin(angle) * outer;
                const Vec3 edge{tip[0] + right[0] * c + up[0] * s,
                                tip[1] + right[1] * c + up[1] * s,
                                tip[2] + right[2] * c + up[2] * s};
                ImVec2 a2{}, b2{};
                if (project_world(view, origin, a2) && project_world(view, edge, b2))
                    dl->AddLine(a2, b2, colour, weight);
            }
        }
        break;
    }
    case ss::kWireOmni:
    case ss::kWireDirectional:
    case ss::kWireOrtho:
    default: {
        if (item.light_type == ss::kWireOmni) {
            // Horizontal radius ring plus a short three-axis cross at the origin.
            std::array<Vec3, 32> ring_points{};
            for (int index = 0; index < 32; ++index) {
                const double angle = 6.283185307179586 * index / 32.0;
                ring_points[std::size_t(index)] = {origin[0] + std::cos(angle) * reach,
                                                   origin[1] + std::sin(angle) * reach, origin[2]};
            }
            polyline(dl, view, ring_points.data(), 32, true, colour, weight);
            ImVec2 a{}, b{};
            if (project_world(view, origin, a)) {
                for (int axis = 0; axis < 3; ++axis) {
                    Vec3 end = origin;
                    end[axis] += 12.0;
                    if (project_world(view, end, b))
                        dl->AddLine(a, b, colour, weight);
                }
            }
        } else {
            // Parallel aim indicator: the main arrow plus one quiet companion.
            ImVec2 a{}, b{};
            if (project_world(view, origin, a) && project_world(view, tip, b)) {
                dl->AddLine(a, b, colour, weight);
                const ImVec2 direction(b.x - a.x, b.y - a.y);
                const float length = std::sqrt(direction.x * direction.x +
                                               direction.y * direction.y);
                if (length > 8 * scale) {
                    const ImVec2 unit(direction.x / length, direction.y / length);
                    const float head = 7 * scale;
                    dl->AddLine(b, ImVec2(b.x - unit.x * head - unit.y * head * .6f,
                                          b.y - unit.y * head + unit.x * head * .6f),
                                colour, weight);
                    dl->AddLine(b, ImVec2(b.x - unit.x * head + unit.y * head * .6f,
                                          b.y - unit.y * head - unit.x * head * .6f),
                                colour, weight);
                }
            }
            const Vec3 companion{origin[0] + right[0] * 10.0, origin[1] + right[1] * 10.0,
                                 origin[2] + right[2] * 10.0};
            Vec3 companion_tip{tip[0] + right[0] * 10.0, tip[1] + right[1] * 10.0,
                               tip[2] + right[2] * 10.0};
            companion_tip = {companion[0] + (companion_tip[0] - companion[0]) * 0.6,
                             companion[1] + (companion_tip[1] - companion[1]) * 0.6,
                             companion[2] + (companion_tip[2] - companion[2]) * 0.6};
            ImVec2 c{}, d{};
            if (project_world(view, companion, c) && project_world(view, companion_tip, d))
                dl->AddLine(c, d, tint(source, alpha * 0.7f), weight);
        }
        break;
    }
    }
}
} // namespace

bool OverlayPanel::sandbox_interaction_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.busy();
}
bool OverlayPanel::sandbox_drag_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.drag_active;
}
bool OverlayPanel::sandbox_override_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.gizmo.override_active;
}
unsigned OverlayPanel::sandbox_selection() const noexcept {
    return rail_design_ ? rail_design_->sandbox.selected : ~0u;
}
void OverlayPanel::clear_sandbox_override() noexcept {
    if (!rail_design_)
        return;
    auto& gizmo = rail_design_->sandbox.gizmo;
    if (gizmo.override_active)
        scene_sandbox_runtime::clear_drag_override();
    gizmo.override_active = false;
    gizmo.override_until = -1;
    gizmo.override_seq = 0;
}
void OverlayPanel::cancel_sandbox_interaction() noexcept {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    sandbox.drag_active = false;
    sandbox.drag_distance_override = false;
    sandbox.hover_axis = -1;
    if (sandbox.gizmo.active || sandbox.gizmo.override_active)
        scene_sandbox_runtime::clear_drag_override();
    sandbox.gizmo.active = false;
    sandbox.gizmo.override_active = false;
    sandbox.gizmo.override_until = -1;
    sandbox.gizmo.override_seq = 0;
    weather_runtime::clear_surface_probe();
}
unsigned OverlayPanel::sandbox_page() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.page) : 0u;
}
bool OverlayPanel::sandbox_disclosure(unsigned index) const noexcept {
    if (!rail_design_)
        return false;
    const auto& sandbox = rail_design_->sandbox;
    return index == 0 ? sandbox.placement_open
                      : index == 1 ? sandbox.beam_open : sandbox.transform_open;
}
unsigned OverlayPanel::sandbox_drop_source() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.drop_source) : 0u;
}
ImVec4 OverlayPanel::sandbox_favorite_rect() const noexcept {
    return rail_design_ ? rail_design_->sandbox.favorite_rect : ImVec4();
}
std::uint32_t OverlayPanel::sandbox_rig_bone_key() const noexcept {
    return rail_design_ ? rail_design_->sandbox.rig_bone_key : 0u;
}
int OverlayPanel::sandbox_rig_hover_bone() const noexcept {
    return rail_design_ ? rail_design_->sandbox.rig_hover_bone : -1;
}
int OverlayPanel::sandbox_rig_region() const noexcept {
    return rail_design_ ? rail_design_->sandbox.rig_region : -1;
}
void OverlayPanel::set_sandbox_rig_show_bone(bool show) noexcept {
    if (rail_design_)
        rail_design_->sandbox.rig_show_bone = show;
}
bool OverlayPanel::sandbox_gizmo_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.gizmo.active;
}

void OverlayPanel::draw_sandbox_scene(const EditorSnapshot& state) {
    // Consume the Escape handoff even when this frame cannot draw: the panel
    // already lowered its gesture state, and a stale request must not cancel a
    // later gesture.
    const bool cancel_requested = overlay_take_sandbox_cancel();
    if (!rail_design_ || !rail_font_)
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    sandbox_pointer_consumed_ = false;
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    static const SceneSandboxConfig kEmptyScene{};
    const SceneSandboxConfig& scene = scene_ptr ? *scene_ptr : kEmptyScene;
    const bool published = scene_ptr != nullptr;
    const unsigned scene_count =
        std::min<unsigned>(published ? scene.count : 0u, scene_sandbox::kMaxItems);
    const double now = ImGui::GetTime();
    // The viewport is the second place a selection can change, and it keeps
    // running while the Scene drawer is shut: reconcile here as well so the
    // inspector opens on the engine's current object.
    sync_sandbox_selection(scene, scene_count, published, now);
    // The Scene drawer is the left-edge slide-out now, so the viewport stays
    // pickable whenever objects exist even while every drawer is closed: flying
    // in Native Camera then pressing F8 always lets you click a placed prop.
    const bool scene_drawer_open = rail_scene_drawer_open();
    const bool scene_page = sandbox.page == 1 || sandbox.page == 2;
    auto& io = ImGui::GetIO();
    const bool allowed =
        state.ready && !state.playing && state.horizontal_fov > 1 && !rail_picker_mode_ &&
        ((scene_drawer_open && scene_page) ||
         (scene_count > 0 && !rail_other_drawer_open() &&
          (!scene_drawer_open || scene_page)));
    auto abandon = [&] {
        sandbox.drag_active = false;
        sandbox.drag_distance_override = false;
        if (sandbox.gizmo.active || sandbox.gizmo.override_active)
            scene_sandbox_runtime::clear_drag_override();
        sandbox.gizmo.active = false;
        sandbox.gizmo.override_active = false;
        sandbox.gizmo.override_until = -1;
        sandbox.gizmo.override_seq = 0;
        sandbox.hover_axis = -1;
        weather_runtime::clear_surface_probe();
    };
    if (cancel_requested)
        abandon();
    if (!allowed) {
        abandon();
        return;
    }

    // The scene window covers the stage and is created before the rail, so the
    // rail, its drawers and the transport stay on top for input and pixels.
    // Drops and gizmos are refused geometrically over any of that chrome.
    const float scale = rail_layout_scale(io.DisplaySize);
    const float top = 74 * scale;
    const float display_w = io.DisplaySize.x, display_h = io.DisplaySize.y;
    bool over_drawer = false;
    // Closed left-edge Scene pill included: rail_drawer_rect(6) is the pill
    // until the drawer opens, then its full 0..w, y..y+h body.
    for (unsigned tab = 0; tab < 7; ++tab) {
        const ImVec4 rect = rail_drawer_rect(tab);
        if (rect.z - rect.x <= .5f || rect.w - rect.y <= .5f)
            continue;
        if (io.MousePos.x >= rect.x - 8 * scale && io.MousePos.x <= rect.z + 8 * scale &&
            io.MousePos.y >= rect.y - 8 * scale && io.MousePos.y <= rect.w + 8 * scale)
            over_drawer = true;
    }
    if (io.MousePos.y < top)
        over_drawer = true;
    // Any open popup (the HSV colour picker, a dropdown list) overhangs its
    // drawer and is drawn on top of the stage. Without this a click or hover on
    // the popup would pick or drag the 3D object behind it.
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        over_drawer = true;
    // Bottom chrome: the centred transport keeps a tall guard, while the rest of
    // the bottom edge only loses 48 px, so corner objects stay clickable.
    const float transport_width = 1120 * scale;
    const float transport_height = (curve_view_ ? (341 + 40) : 188) * scale;
    const float transport_x0 = (display_w - transport_width) * .5f + rail_bar_offset_.x;
    const float transport_x1 = transport_x0 + transport_width;
    const float transport_top =
        display_h - transport_height - 8 * scale + rail_bar_offset_.y;
    const bool over_transport =
        io.MousePos.x >= transport_x0 - 8 * scale && io.MousePos.x <= transport_x1 + 8 * scale &&
        io.MousePos.y >= transport_top - 8 * scale &&
        io.MousePos.y <= transport_top + transport_height + 8 * scale;
    if (over_transport || io.MousePos.y > display_h - 48 * scale)
        over_drawer = true;
    const bool in_scene = io.MousePos.x >= 0 && io.MousePos.x <= display_w &&
                          io.MousePos.y >= top && io.MousePos.y <= display_h && !over_drawer;

    const float old_scale = panel_scale;
    panel_scale = scale;
    k::Scope scope(d.kit);
    k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_,
                rail_font_dpi_);
    k::SetScale(scale);
    ImGui::PushFont(rail_font_);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##sandbox-scene", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetWindowFontScale(scale / rail_font_dpi_);
    ImGui::SetCursorPos(ImVec2(0, 0));
    ImGui::InvisibleButton("##sandbox-scene-hit", ImGui::GetWindowSize(),
                           ImGuiButtonFlags_MouseButtonLeft);
    // A held object or tile owns the wheel: it pushes / pulls depth and must
    // never scroll a drawer or zoom the Replay timeline underneath. Claiming the
    // key keeps ImGui's own wheel routing off it, and zeroing the consumed delta
    // hides it from the widgets drawn after this overlay.
    if (sandbox.drag_active || gizmo_wheel_mode(sandbox))
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetItemID());
    const auto consume_wheel = [&] { io.MouseWheel = 0.0f; };
    auto* dl = ImGui::GetWindowDrawList();

    VisualizationView view{};
    view.pose = state.pose;
    view.horizontal_fov = state.horizontal_fov;
    view.width = double(io.DisplaySize.x);
    view.height = double(io.DisplaySize.y);
    view.near_plane = 1;

    struct Marker {
        ImVec2 screen{};
        bool on_screen = false;
    };
    auto& gizmo = sandbox.gizmo;
    // The selected object's render pose follows the live gizmo values and, after
    // the release, the committed override pose until the publication reflects
    // it. Markers, axes and light helpers therefore share one pose and never
    // snap back during the handoff window.
    auto live_item = [&](const ss::Item& item) {
        ss::Item preview = item;
        const double* pose = nullptr;
        if (gizmo.uid == item.uid) {
            if (gizmo.active)
                pose = gizmo.live;
            else if (gizmo.override_active)
                pose = gizmo.override_pose;
        }
        if (pose) {
            for (int axis = 0; axis < 3; ++axis) {
                preview.position[axis] = float(pose[axis]);
                preview.angles[axis] = float(pose[axis + 3]);
            }
            preview.scale = float(pose[6]);
        }
        return preview;
    };

    // Gizmo drag: commit exactly once on release, while a live drag override
    // keeps the engine object under the cursor in real time. This runs before
    // the projection pass below so the marker, the axes and the light helper all
    // read the pose this frame actually produced.
    if (gizmo.active) {
        const unsigned index = [&] {
            for (unsigned i = 0; i < scene_count; ++i)
                if (scene.items[i].uid == gizmo.uid)
                    return i;
            return unsigned(scene_sandbox::kMaxItems);
        }();
        const auto cancel = [&] {
            if (gizmo.override_active)
                scene_sandbox_runtime::clear_drag_override();
            gizmo.active = false;
            gizmo.override_active = false;
            gizmo.override_until = -1;
            gizmo.override_seq = 0;
        };
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            cancel();
        } else if (index >= scene_count) {
            cancel();
        } else if (ImGui::IsMouseDown(0)) {
            // The scrub keys are live (Ctrl fine 0.2x, Shift fast 2.5x, Alt snap):
            // any change mid-drag restarts the gesture anchor at the current pose
            // so there is never a jump.
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
            // Claim a snapping Alt until its release so it never toggles ImGui's menu layer.
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-gizmo-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != gizmo.mods) {
                gizmo.mods = mods.bits();
                gizmo.base_mouse = io.MousePos;
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.base[axis] = gizmo.live[axis];
            }
            // Alt snaps even while the persistent grid / angle toggles are off.
            const bool snap_move = sandbox.snap_grid || mods.snap;
            const bool snap_turn = sandbox.snap_angle || mods.snap;
            // Wheel push / pull (Move only): slide the held object along the
            // camera ray, then re-anchor the gesture at the new depth so the
            // cursor keeps tracking from here with no jump or drift.
            if (gizmo.mode == 0 && io.MouseWheel != 0.0f) {
                const Vec3 camera{view.pose[0], view.pose[1], view.pose[2]};
                Vec3 held{gizmo.live[0], gizmo.live[1], gizmo.live[2]};
                if (object_push_pull_scaled(camera, held, double(io.MouseWheel),
                                            scrub::GizmoRate(mods), snap_move,
                                            double(ss::kPositionLimit))) {
                    for (int axis = 0; axis < 3; ++axis)
                        gizmo.live[axis] = held[axis];
                    gizmo.base_mouse = io.MousePos;
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.live[axis];
                }
                consume_wheel();
            }
            const double factor = scrub::GizmoRate(mods);
            const double dx = (double(io.MousePos.x) - double(gizmo.base_mouse.x)) * factor;
            const double dy = (double(io.MousePos.y) - double(gizmo.base_mouse.y)) * factor;
            // Resolve Move from the gesture's own anchor pose. The published
            // position trails the drag, so using it here would re-derive the
            // pixel -> world rate whenever a modifier toggles and the object would
            // drift in perspective instead of moving 1:1.
            const Vec3 origin{gizmo.base[0], gizmo.base[1], gizmo.base[2]};
            double* live = gizmo.live;
            if (gizmo.mode == 0) {
                if (gizmo.axis >= 0 && gizmo.axis < 3) {
                    Vec3 axis{};
                    axis[std::size_t(gizmo.axis)] = 1.0;
                    Vec3 delta{};
                    if (object_move_along_axis(view, origin, axis, dx, dy, delta)) {
                        for (int component = 0; component < 3; ++component)
                            live[component] = gizmo.base[component] + delta[component];
                        if (snap_move)
                            live[gizmo.axis] =
                                scrub::Snap(live[gizmo.axis], scrub::kGizmoSnapMove);
                    }
                } else {
                    Vec3 delta{};
                    if (object_move_in_view_plane(view, origin, dx, dy, delta)) {
                        for (int component = 0; component < 3; ++component)
                            live[component] = gizmo.base[component] + delta[component];
                        if (snap_move) {
                            Vec3 snapped{live[0], live[1], live[2]};
                            if (object_snap_point(snapped, scrub::kGizmoSnapMove))
                                for (int component = 0; component < 3; ++component)
                                    live[component] = snapped[component];
                        }
                    }
                }
            } else if (gizmo.mode == 1) {
                live[4] = object_rotate_from_drag(gizmo.base[4], dx);
                if (snap_turn)
                    live[4] = object_snap_angle(live[4], scrub::kGizmoSnapAngle);
            } else {
                live[6] = object_scale_from_drag(gizmo.base[6], dy, double(ss::kScaleMin),
                                                 double(ss::kScaleMax));
                if (mods.snap)
                    live[6] = scrub::GizmoSnapScale(live[6], double(ss::kScaleMin),
                                                    double(ss::kScaleMax));
            }
            // Every frame of the gesture: push the live pose to the runtime.
            const float position[3] = {float(live[0]), float(live[1]), float(live[2])};
            const float angles[3] = {float(live[3]), float(live[4]), float(live[5])};
            scene_sandbox_runtime::set_drag_override(gizmo.uid, position, angles,
                                                     float(live[6]));
            gizmo.override_active = true;
        } else {
            CameraPose pose{};
            for (int axis = 0; axis < 7; ++axis)
                pose[axis] = gizmo.live[axis];
            if (d.send(EditorAction::SceneSandboxTransform, double(index), &pose)) {
                sandbox.mirror_uid = gizmo.uid;
                for (int axis = 0; axis < 3; ++axis) {
                    sandbox.pose[axis] = gizmo.live[axis];
                    sandbox.pose[axis + 3] = gizmo.live[axis + 3];
                }
                sandbox.pose[6] = gizmo.live[6];
                sandbox.pose_pending_until = now + 1;
                // Hold the override until the publication reflects the commit
                // (bounded to .35 s) so there is never a one-frame snap back.
                // The sequence pins the hold to the block the commit was based
                // on: any newer publication ends it immediately.
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.override_pose[axis] = gizmo.live[axis];
                gizmo.override_until = now + .35;
                gizmo.override_seq = scene.sequence;
                const float position[3] = {float(gizmo.live[0]), float(gizmo.live[1]),
                                           float(gizmo.live[2])};
                const float angles[3] = {float(gizmo.live[3]), float(gizmo.live[4]),
                                         float(gizmo.live[5])};
                scene_sandbox_runtime::set_drag_override(gizmo.uid, position, angles,
                                                         float(gizmo.live[6]));
                gizmo.override_active = true;
            }
            gizmo.active = false;
        }
    }
    if (!gizmo.active && gizmo.override_active) {
        const ss::Item* target = nullptr;
        for (unsigned index = 0; index < scene_count; ++index)
            if (scene.items[index].uid == gizmo.uid)
                target = &scene.items[index];
        bool reflected = target != nullptr;
        if (target) {
            for (int axis = 0; axis < 3; ++axis) {
                reflected &= std::abs(double(target->position[axis]) -
                                      gizmo.override_pose[axis]) < .05;
                reflected &= std::abs(double(target->angles[axis]) -
                                      gizmo.override_pose[axis + 3]) < .05;
            }
            reflected &= std::abs(double(target->scale) - gizmo.override_pose[6]) < .001;
        }
        // The object vanished, a newer block arrived, the commit is reflected or
        // the .35 s window closed: the published pose is authoritative again.
        const bool superseded = !target || !published || scene.sequence != gizmo.override_seq;
        if (superseded || reflected || now > gizmo.override_until) {
            scene_sandbox_runtime::clear_drag_override();
            gizmo.override_active = false;
            gizmo.override_until = -1;
            gizmo.override_seq = 0;
        }
    }

    std::array<Marker, scene_sandbox::kMaxItems> markers{};
    for (unsigned index = 0; index < scene_count; ++index) {
        const ss::Item preview = live_item(scene.items[index]);
        Marker& marker = markers[index];
        const Vec3 origin{preview.position[0], preview.position[1], preview.position[2]};
        VisualizationPoint projected{};
        marker.on_screen = project_visualization_point(view, origin, projected);
        marker.screen = ImVec2(projected.x, projected.y);
    }

    // A pending tile drag: draw the reticle and resolve the drop on release.
    bool drop_ready = false;
    Vec3 drop_point{};
    if (sandbox.drag_active) {
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
            (!ImGui::IsMouseDown(0) && !ImGui::IsMouseReleased(0))) {
            sandbox.drag_active = false;
            sandbox.drag_distance_override = false;
            weather_runtime::clear_surface_probe();
        } else {
            drop_ready = in_scene && sandbox_place_at(sandbox, view, io.MousePos, drop_point);
            if (in_scene && io.MouseWheel != 0.0f) {
                // The first notch over a surface lifts this drag into Distance
                // at the surface's own depth, so it leaves the roof smoothly.
                if (sandbox.ground && !sandbox.drag_distance_override) {
                    double start = kPlaceDistanceDefault;
                    if (drop_ready) {
                        const double dx = drop_point[0] - view.pose[0];
                        const double dy = drop_point[1] - view.pose[1];
                        const double dz = drop_point[2] - view.pose[2];
                        const double depth = std::sqrt(dx * dx + dy * dy + dz * dz);
                        if (std::isfinite(depth))
                            start = depth;
                    }
                    sandbox.place_distance = start;
                    sandbox.drag_distance_override = true;
                }
                const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
                if (mods.snap)
                    ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-drag-snap"),
                                       ImGuiInputFlags_LockUntilRelease);
                sandbox.place_distance = object_place_distance_step_scaled(
                    sandbox.place_distance, double(io.MouseWheel), scrub::GizmoRate(mods),
                    mods.snap);
                drop_ready = sandbox_place_at(sandbox, view, io.MousePos, drop_point);
            }
            if (io.MouseWheel != 0.0f)
                consume_wheel();
            if (in_scene && sandbox.ground)
                weather_runtime::request_surface_probe(io.MousePos.x, io.MousePos.y,
                                                       io.DisplaySize.x, io.DisplaySize.y);
            else
                weather_runtime::clear_surface_probe();
            if (in_scene && ImGui::IsMouseReleased(0)) {
                if (drop_ready) {
                    CameraPose pose{};
                    pose[0] = drop_point[0];
                    pose[1] = drop_point[1];
                    pose[2] = drop_point[2];
                    d.send(sandbox.drag_kind ? EditorAction::SceneSandboxPlaceLight
                                             : EditorAction::SceneSandboxPlaceProp,
                           double(sandbox.drag_id), &pose);
                }
                sandbox.drag_active = false;
                sandbox.drag_distance_override = false;
                weather_runtime::clear_surface_probe();
            } else if (!in_scene && ImGui::IsMouseReleased(0)) {
                sandbox.drag_active = false;
                sandbox.drag_distance_override = false;
                weather_runtime::clear_surface_probe();
            }
        }
    }

    // Editor-only light helpers: staging guides for cone, beam and radius.
    // Drawn before the markers so the object handles stay legible on top.
    for (unsigned index = 0; index < scene_count; ++index) {
        const auto& item = scene.items[index];
        if (item.is_light)
            draw_light_helper(dl, view, live_item(item), index == sandbox.selected, scale);
    }

    // Pose / Rig bone dots: the selected character's control bones for the
    // drawer's region ("All": the main joints), capped so facial and cloth
    // helpers never flood the stage. Dim dots, a bright accent ring on the
    // picked bone joined to its parent, a hover ring and a name pill. They read
    // the last solved palette, so they follow each committed pose. Only shown
    // while Pose / Rig is open with Show bone in viewport on; otherwise the
    // viewport picks objects exactly as before.
    std::shared_ptr<const scene_sandbox_runtime::RigInfo> rig_live;
    std::vector<rig::ScreenDot> bone_dots;
    if (sandbox.rig_open && sandbox.rig_show_bone && sandbox.selected < scene_count &&
        scene.items[sandbox.selected].rig())
        rig_live = scene_sandbox_runtime::rig_info(scene.items[sandbox.selected].uid);
    if (!rig_live)
        sandbox.rig_hover_bone = -1;
    std::size_t rig_bones = 0;
    auto rig_origin = [&](std::size_t at) {
        return Vec3{rig_live->world_origins[at * 3], rig_live->world_origins[at * 3 + 1],
                    rig_live->world_origins[at * 3 + 2]};
    };
    if (rig_live) {
        rig_bones = std::min({rig_live->names.size(), rig_live->world_origins.size() / 3,
                              rig_live->classes.size()});
        const auto region = rig::Region(std::clamp(sandbox.rig_region, 0, int(rig::Region::Count)));
        std::vector<rig::BoneClass> classes(rig_live->classes.begin(),
                                            rig_live->classes.begin() + std::ptrdiff_t(rig_bones));
        std::vector<int> handles = rig::handle_bones(classes, region);
        int picked = -1;
        for (std::size_t bone = 0; bone < rig_bones && sandbox.rig_bone_key; ++bone)
            if (rig::bone_key(rig_live->names[bone]) == sandbox.rig_bone_key)
                picked = int(bone);
        if (picked >= 0 && std::find(handles.begin(), handles.end(), picked) == handles.end())
            handles.push_back(picked);
        bone_dots.reserve(handles.size());
        for (int bone : handles) {
            rig::ScreenDot dot{};
            dot.bone = bone;
            ImVec2 at{};
            dot.visible = project_world(view, rig_origin(std::size_t(bone)), at);
            dot.x = at.x;
            dot.y = at.y;
            bone_dots.push_back(dot);
        }
        // Faint sticks from each dot to its nearest shown ancestor read the
        // skeleton without competing with the scene.
        for (const auto& dot : bone_dots) {
            if (!dot.visible)
                continue;
            int parent = std::size_t(dot.bone) < rig_live->parents.size()
                             ? rig_live->parents[std::size_t(dot.bone)]
                             : -1;
            for (int guard = 0; parent >= 0 && guard < 1024; ++guard) {
                const auto shown = std::find_if(bone_dots.begin(), bone_dots.end(),
                                                [&](const rig::ScreenDot& other) {
                                                    return other.bone == parent;
                                                });
                if (shown != bone_dots.end()) {
                    if (shown->visible)
                        dl->AddLine(ImVec2(shown->x, shown->y), ImVec2(dot.x, dot.y),
                                    tint(t::text_muted, 0.28f), 1.0f * scale);
                    break;
                }
                parent = std::size_t(parent) < rig_live->parents.size()
                             ? rig_live->parents[std::size_t(parent)]
                             : -1;
            }
        }
        for (const auto& dot : bone_dots) {
            if (!dot.visible || dot.bone == picked)
                continue;
            const bool hovered = dot.bone == sandbox.rig_hover_bone;
            const ImVec2 at(dot.x, dot.y);
            dl->AddCircleFilled(at, (hovered ? 4.0f : 3.0f) * scale, IM_COL32(8, 10, 12, 150), 12);
            dl->AddCircleFilled(at, (hovered ? 3.0f : 2.2f) * scale,
                                hovered ? t::U32(t::text_primary) : tint(t::text_muted, 0.85f),
                                12);
            if (hovered)
                dl->AddCircle(at, 7 * scale, t::U32(t::text_primary), 20, 1.4f * scale);
        }
        if (picked >= 0) {
            const ImU32 accent = tint(t::accent_default, 1.0f);
            ImVec2 at{};
            if (project_world(view, rig_origin(std::size_t(picked)), at)) {
                const int parent = std::size_t(picked) < rig_live->parents.size()
                                       ? rig_live->parents[std::size_t(picked)]
                                       : -1;
                ImVec2 from{};
                if (parent >= 0 && std::size_t(parent) < rig_bones &&
                    project_world(view, rig_origin(std::size_t(parent)), from))
                    dl->AddLine(from, at, tint(t::accent_default, 0.7f), 2 * scale);
                dl->AddCircle(at, 7 * scale, accent, 20, 2 * scale);
                dl->AddCircleFilled(at, 2.5f * scale, accent);
            }
        }
    }

    // Markers, the selected object's clickable axis gizmo and its free handle.
    const bool move_tool = sandbox.tool == 0;
    // Generous world hover pick: 28 px around an object marker, nearest wins.
    int hover_object = -1;
    if (in_scene && !sandbox.drag_active && !sandbox.gizmo.active) {
        float best = 28 * scale;
        for (unsigned index = 0; index < scene_count; ++index) {
            if (!markers[index].on_screen)
                continue;
            const float dx = io.MousePos.x - markers[index].screen.x;
            const float dy = io.MousePos.y - markers[index].screen.y;
            const float distance = std::sqrt(dx * dx + dy * dy);
            if (distance <= best) {
                best = distance;
                hover_object = int(index);
            }
        }
    }
    int hover_axis = -1;
    bool hover_center = false;
    std::array<ImVec2, 3> axis_tips{};
    std::array<bool, 3> axis_visible{false, false, false};
    bool origin_visible = false;
    for (unsigned index = 0; index < scene_count; ++index) {
        const Marker& marker = markers[index];
        if (!marker.on_screen)
            continue;
        const bool selected = index == sandbox.selected;
        const bool hovered = index == unsigned(hover_object);
        const ImU32 ink = t::U32(selected ? t::camera_marker_selected
                                          : hovered ? t::text_primary : t::text_muted);
        dl->AddLine(ImVec2(marker.screen.x, marker.screen.y),
                    ImVec2(marker.screen.x, marker.screen.y + 18 * scale), ink, scale);
        if (selected) {
            dl->AddCircle(marker.screen, 10 * scale, ink, 24, 1.4f * scale);
            dl->AddCircle(marker.screen, 2.5f * scale, ink, 12);
            const ss::Item preview = live_item(scene.items[index]);
            const Vec3 origin{preview.position[0], preview.position[1], preview.position[2]};
            const std::array<Vec3, 3> axes{Vec3{kAxisWorldLength, 0, 0},
                                           Vec3{0, kAxisWorldLength, 0},
                                           Vec3{0, 0, kAxisWorldLength}};
            const std::array<ImVec4, 3> colours{t::curve_x, t::curve_y,
                                                t::camera_marker_selected};
            const int active_axis = sandbox.gizmo.active && sandbox.gizmo.mode == 0
                                        ? sandbox.gizmo.axis
                                        : (in_scene && move_tool ? -2 : -1);
            if (move_tool) {
                origin_visible = true;
                const float centre_dx = io.MousePos.x - marker.screen.x;
                const float centre_dy = io.MousePos.y - marker.screen.y;
                const float centre_distance =
                    std::sqrt(centre_dx * centre_dx + centre_dy * centre_dy);
                float best_axis_sq = (10 * scale) * (10 * scale);
                for (int axis = 0; axis < 3; ++axis) {
                    const Vec3 tip{origin[0] + axes[axis][0], origin[1] + axes[axis][1],
                                   origin[2] + axes[axis][2]};
                    ImVec2 projected{};
                    if (!project_world(view, tip, projected))
                        continue;
                    axis_tips[std::size_t(axis)] = projected;
                    axis_visible[std::size_t(axis)] = true;
                    // The centre handle owns its 14 px dead zone; every axis
                    // starts at the same screen point, so testing the segments
                    // inside it would always pick X.
                    if (!sandbox.gizmo.active && in_scene && !sandbox.drag_active &&
                        centre_distance > 14 * scale && (active_axis == -2 || active_axis == axis)) {
                        const float dist_sq =
                            segment_distance_sq(io.MousePos, marker.screen, projected);
                        if (dist_sq <= best_axis_sq) {
                            best_axis_sq = dist_sq;
                            hover_axis = axis;
                        }
                    }
                }
                for (int axis = 0; axis < 3; ++axis) {
                    if (!axis_visible[std::size_t(axis)])
                        continue;
                    const ImVec2 projected = axis_tips[std::size_t(axis)];
                    const bool highlighted =
                        axis == sandbox.gizmo.axis && sandbox.gizmo.active
                            ? true
                            : axis == hover_axis;
                    const ImU32 colour =
                        highlighted ? IM_COL32_WHITE : t::U32(colours[std::size_t(axis)]);
                    const float thickness = (highlighted ? 2.4f : 1.4f) * scale;
                    dl->AddLine(marker.screen, projected, colour, thickness);
                    diamond(dl, projected, (highlighted ? 4.0f : 3.0f) * scale, colour);
                }
                if (!sandbox.gizmo.active && in_scene && !sandbox.drag_active &&
                    centre_distance <= 13 * scale && hover_axis < 0)
                    hover_center = true;
                const ImU32 centre_ink = (hover_center || (sandbox.gizmo.active &&
                                                           sandbox.gizmo.axis < 0))
                                             ? t::U32(t::text_primary)
                                             : t::U32(t::text_muted);
                dl->AddCircleFilled(marker.screen, (hover_center ? 5.0f : 3.5f) * scale,
                                    centre_ink, 16);
                dl->AddCircle(marker.screen, 11 * scale, centre_ink, 24,
                              (hover_center ? 1.4f : 1.0f) * scale);
            } else {
                for (int axis = 0; axis < 3; ++axis) {
                    const Vec3 tip{origin[0] + axes[axis][0], origin[1] + axes[axis][1],
                                   origin[2] + axes[axis][2]};
                    ImVec2 projected{};
                    if (!project_world(view, tip, projected))
                        continue;
                    const ImU32 colour = t::U32(colours[std::size_t(axis)]);
                    dl->AddLine(marker.screen, projected, colour, 1.4f * scale);
                    diamond(dl, projected, 3 * scale, colour);
                }
            }
        } else {
            // Crisp Kara object marker: a subtle outer circle plus the inner
            // diamond, brightened while the pointer is over it.
            dl->AddCircle(marker.screen, (hovered ? 6.5f : 5.0f) * scale, ink, 16, 1.0f * scale);
            diamond(dl, marker.screen, (hovered ? 3.2f : 2.5f) * scale, ink);
        }
    }
    sandbox.hover_axis = hover_axis;
    // Bone dot under the pointer: gizmo handles keep their hover, and a live
    // gesture or drop never highlights a bone.
    const float bone_radius = 9 * scale;
    int hover_bone = -1;
    if (rig_live && in_scene && !sandbox.drag_active && !sandbox.gizmo.active && hover_axis < 0 &&
        !hover_center)
        hover_bone = rig::pick_dot(bone_dots.data(), bone_dots.size(), io.MousePos.x,
                                   io.MousePos.y, bone_radius);
    sandbox.rig_hover_bone = hover_bone;
    // Subtle axis label only while the handle is hovered or dragged; it never
    // adds floating text to an idle viewport.
    if (move_tool && origin_visible) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!axis_visible[std::size_t(axis)])
                continue;
            const bool active = (sandbox.gizmo.active && sandbox.gizmo.axis == axis) ||
                                hover_axis == axis;
            if (!active)
                continue;
            const char* label = axis == 0 ? "X" : axis == 1 ? "Y" : "Z";
            const ImVec2 tip = axis_tips[std::size_t(axis)];
            k::PaintText(dl, k::Role::Small, label,
                         ImVec2(tip.x + 7 * scale, tip.y - 17 * scale), 14,
                         t::U32(t::text_primary));
        }
    }
    // Kara hover name pill for the object under the pointer (its own handle or
    // an axis keeps the stage clean instead).
    if (hover_bone >= 0 && std::size_t(hover_bone) < rig_bones) {
        const auto dot = std::find_if(bone_dots.begin(), bone_dots.end(),
                                      [&](const rig::ScreenDot& d) { return d.bone == hover_bone; });
        if (dot != bone_dots.end()) {
            const std::string name = fit_label(rig_live->names[std::size_t(hover_bone)].c_str(), 240);
            name_pill(dl, ImVec2(dot->x, dot->y + 12 * scale), name.c_str(), io.DisplaySize, scale);
        }
    } else if (hover_object >= 0 && hover_axis < 0 && !hover_center) {
        const auto& item = scene.items[unsigned(hover_object)];
        const std::string name =
            fit_label(item.name[0] ? item.name : (item.is_light ? "Light" : "Prop"), 240);
        name_pill(dl, markers[unsigned(hover_object)].screen, name.c_str(), io.DisplaySize, scale);
    }

    // Mouse picking: the selected object's axis/centre handle wins over its
    // marker; another marker click selects it. Empty space is left alone so a
    // drag never accidentally re-places an object.
    if (in_scene && ImGui::IsMouseClicked(0) && !sandbox.drag_active &&
        !sandbox.gizmo.active) {
        int hit = -1;
        float best = 28 * scale;
        for (unsigned index = 0; index < scene_count; ++index) {
            if (!markers[index].on_screen)
                continue;
            const float dx = io.MousePos.x - markers[index].screen.x;
            const float dy = io.MousePos.y - markers[index].screen.y;
            const float distance = std::sqrt(dx * dx + dy * dy);
            if (distance <= best) {
                best = distance;
                hit = int(index);
            }
        }
        int axis_hit = -1;
        bool centre_hit = false;
        if (move_tool && sandbox.selected < scene_count &&
            markers[sandbox.selected].on_screen && (hit < 0 || hit == int(sandbox.selected))) {
            const ImVec2 origin = markers[sandbox.selected].screen;
            const float origin_dx = io.MousePos.x - origin.x;
            const float origin_dy = io.MousePos.y - origin.y;
            const float origin_distance_sq = origin_dx * origin_dx + origin_dy * origin_dy;
            if (origin_distance_sq > (14 * scale) * (14 * scale)) {
                float best_axis_sq = (10 * scale) * (10 * scale);
                for (int axis = 0; axis < 3; ++axis) {
                    if (!axis_visible[std::size_t(axis)])
                        continue;
                    const float dist_sq =
                        segment_distance_sq(io.MousePos, origin, axis_tips[std::size_t(axis)]);
                    if (dist_sq <= best_axis_sq) {
                        best_axis_sq = dist_sq;
                        axis_hit = axis;
                    }
                }
            }
            centre_hit = axis_hit < 0 && origin_distance_sq <= (13 * scale) * (13 * scale);
        }
        // Rotate / Scale start their gesture on the selected marker itself:
        // its 13 px core is a gizmo handle too, so a bone dot never steals it.
        bool marker_handle = false;
        if (!move_tool && sandbox.selected < scene_count && markers[sandbox.selected].on_screen) {
            const float mdx = io.MousePos.x - markers[sandbox.selected].screen.x;
            const float mdy = io.MousePos.y - markers[sandbox.selected].screen.y;
            marker_handle = mdx * mdx + mdy * mdy <= (13 * scale) * (13 * scale);
        }
        const int bone_hit =
            rig_live ? rig::pick_dot(bone_dots.data(), bone_dots.size(), io.MousePos.x,
                                     io.MousePos.y, bone_radius)
                     : -1;
        const rig::ViewportClick click = rig::resolve_click(
            false, false, axis_hit >= 0 || centre_hit || marker_handle, bone_hit, hit);
        if (click == rig::ViewportClick::Bone && std::size_t(bone_hit) < rig_bones) {
            // Pick the bone for the Bone control sliders. Its region stays when
            // the dot came from it ("All" lists every main joint).
            sandbox_pointer_consumed_ = true;
            sandbox.rig_bone_key = rig::bone_key(rig_live->names[std::size_t(bone_hit)]);
            const auto& cls = rig_live->classes[std::size_t(bone_hit)];
            const bool in_all = sandbox.rig_region == int(rig::Region::Count) &&
                                cls.role != rig::Role::None && !cls.helper;
            if (!in_all && sandbox.rig_region != int(cls.region))
                sandbox.rig_region = int(cls.region);
        } else if (axis_hit >= 0 || centre_hit) {
            sandbox_pointer_consumed_ = true;
            const auto& item = scene.items[sandbox.selected];
            auto& gizmo = sandbox.gizmo;
            // A second gesture on the object that still holds its post-release
            // override starts from that pose: the published row has not caught
            // up yet, so seeding from it would jump the object backwards.
            const bool same_override = gizmo.override_active && gizmo.uid == item.uid;
            if (gizmo.override_active && !same_override)
                clear_sandbox_override();
            gizmo.active = true;
            gizmo.mode = 0;
            gizmo.axis = axis_hit;
            gizmo.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
            gizmo.uid = item.uid;
            gizmo.base_mouse = io.MousePos;
            if (same_override) {
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.base[axis] = gizmo.override_pose[axis];
            } else {
                gizmo.base[0] = item.position[0];
                gizmo.base[1] = item.position[1];
                gizmo.base[2] = item.position[2];
                gizmo.base[3] = item.angles[0];
                gizmo.base[4] = item.angles[1];
                gizmo.base[5] = item.angles[2];
                gizmo.base[6] = item.scale;
            }
            for (int axis = 0; axis < 7; ++axis)
                gizmo.live[axis] = gizmo.base[axis];
            for (int axis = 0; axis < 7; ++axis)
                gizmo.start[axis] = gizmo.base[axis];
        } else if (hit >= 0) {
            sandbox_pointer_consumed_ = true;
            const unsigned index = unsigned(hit);
            if (index != sandbox.selected) {
                sandbox.selected = index;
                sandbox.select_pending = true;
                // The viewport selects optimistically; no publication sequence
                // pins this click, so a lagging block cannot undo it until the
                // guard expires.
                sandbox.select_pending_seq = 0;
                sandbox.select_pending_until = now + 1;
                sandbox.mirror_uid = scene.items[index].uid;
                d.send(EditorAction::SceneSandboxSelect, index);
            } else {
                const auto& item = scene.items[index];
                auto& gizmo = sandbox.gizmo;
                const bool same_override = gizmo.override_active && gizmo.uid == item.uid;
                if (gizmo.override_active && !same_override)
                    clear_sandbox_override();
                gizmo.active = true;
                gizmo.mode = sandbox.tool;
                gizmo.axis = -1;
                gizmo.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
                gizmo.uid = item.uid;
                gizmo.base_mouse = io.MousePos;
                if (same_override) {
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.override_pose[axis];
                } else {
                    gizmo.base[0] = item.position[0];
                    gizmo.base[1] = item.position[1];
                    gizmo.base[2] = item.position[2];
                    gizmo.base[3] = item.angles[0];
                    gizmo.base[4] = item.angles[1];
                    gizmo.base[5] = item.angles[2];
                    gizmo.base[6] = item.scale;
                }
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.live[axis] = gizmo.base[axis];
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.start[axis] = gizmo.base[axis];
            }
        }
    }

    // Safe viewport hotkeys, only while Objects and lights is the live page, no
    // text field owns the keyboard and a placed object is selected.
    if (state.paused && !state.busy && !sandbox.drag_active && !sandbox.gizmo.active &&
        !io.WantTextInput && !ImGui::IsAnyItemActive() && sandbox.selected < scene_count) {
        const unsigned selected = sandbox.selected;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_D, ImGuiInputFlags_RouteAlways))
            d.send(EditorAction::SceneSandboxDuplicate, selected);
        else if (ImGui::IsKeyPressed(ImGuiKey_Delete) && !io.KeyCtrl && !io.KeyAlt &&
                 !io.KeyShift) {
            if (d.send(EditorAction::SceneSandboxDelete, selected)) {
                clear_sandbox_override();
                sandbox.selected = ~0u;
                sandbox.select_pending = true;
                // The row disappears only when the deletion's publication lands:
                // pin the guard to this sequence so it ends exactly then.
                sandbox.select_pending_seq = scene.sequence;
                sandbox.select_pending_until = now + 1;
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_F) && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                 state.owner != EditorOwner::Flight && !ImGui::IsMouseDown(1))
            d.send(EditorAction::SceneSandboxFocusCamera, selected);
    }

    // Live drop reticle: the resolved surface/ground point plus a Kara label pill.
    if (sandbox.drag_active && in_scene) {
        VisualizationPoint projected{};
        if (drop_ready && project_visualization_point(view, drop_point, projected)) {
            const ImVec2 point(projected.x, projected.y);
            const ImU32 ink = t::U32(t::camera_marker_selected);
            dl->AddCircle(point, 9 * scale, ink, 20, 1.3f * scale);
            dl->AddLine(ImVec2(point.x - 13 * scale, point.y),
                        ImVec2(point.x + 13 * scale, point.y), ink, scale);
            dl->AddLine(ImVec2(point.x, point.y - 13 * scale),
                        ImVec2(point.x, point.y + 13 * scale), ink, scale);
            dl->AddLine(io.MousePos, point, t::U32(t::text_dim), scale);
        }
        dl->AddLine(ImVec2(io.MousePos.x - 9 * scale, io.MousePos.y - 5 * scale),
                    ImVec2(io.MousePos.x - 4 * scale, io.MousePos.y - 5 * scale),
                    t::U32(t::text_primary), scale);
        dl->AddLine(ImVec2(io.MousePos.x + 4 * scale, io.MousePos.y - 5 * scale),
                    ImVec2(io.MousePos.x + 9 * scale, io.MousePos.y - 5 * scale),
                    t::U32(t::text_primary), scale);
        char label[128];
        if (sandbox.drop_source == 2)
            std::snprintf(label, sizeof(label), "Drop: %s (Distance \xC2\xB7 %.0f u)",
                          sandbox.drag_name[0] ? sandbox.drag_name : "Object",
                          sandbox.place_distance);
        else
            std::snprintf(label, sizeof(label), "Drop: %s (%s)",
                          sandbox.drag_name[0] ? sandbox.drag_name : "Object",
                          sandbox_drop_kind(sandbox));
        pill(dl, io.MousePos, label, io.DisplaySize, scale);
    }

    // Live numeric readout while a gizmo gesture is in flight.
    if (sandbox.gizmo.active) {
        const auto& gizmo = sandbox.gizmo;
        char label[112];
        // Which scrub keys shape this gesture.
        const unsigned held = gizmo.mods;
        const char* const pace = (held & 1u) ? " (Fine)" : (held & 2u) ? " (Fast)" : "";
        char suffix[24];
        std::snprintf(suffix, sizeof(suffix), "%s%s", pace, (held & 4u) ? " (Snap)" : "");
        // Move readouts measure from the gesture start and carry the live
        // camera depth, which is what the wheel pushes and pulls.
        const double depth_x = gizmo.live[0] - view.pose[0];
        const double depth_y = gizmo.live[1] - view.pose[1];
        const double depth_z = gizmo.live[2] - view.pose[2];
        const double depth = std::sqrt(depth_x * depth_x + depth_y * depth_y + depth_z * depth_z);
        if (gizmo.mode == 0 && gizmo.axis >= 0 && gizmo.axis < 3) {
            const char axis_name = gizmo.axis == 0 ? 'X' : gizmo.axis == 1 ? 'Y' : 'Z';
            std::snprintf(label, sizeof(label), "d%c %+.1f u \xC2\xB7 Dist %.0f u%s", axis_name,
                          gizmo.live[gizmo.axis] - gizmo.start[gizmo.axis], depth,
                          suffix);
        } else if (gizmo.mode == 0) {
            const double dx = gizmo.live[0] - gizmo.start[0];
            const double dy = gizmo.live[1] - gizmo.start[1];
            const double dz = gizmo.live[2] - gizmo.start[2];
            std::snprintf(label, sizeof(label), "Move %.1f u \xC2\xB7 Dist %.0f u%s",
                          std::sqrt(dx * dx + dy * dy + dz * dz), depth,
                          suffix);
        } else if (gizmo.mode == 1) {
            std::snprintf(label, sizeof(label), "Yaw %.1f\xC2\xB0%s",
                          std::remainder(gizmo.live[4] - gizmo.start[4], 360.0),
                          suffix);
        } else {
            std::snprintf(label, sizeof(label), "Scale %.2fx%s", gizmo.live[6],
                          suffix);
        }
        readout_pill(dl, io.MousePos, label, io.DisplaySize, scale);
    }

    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopFont();
    panel_scale = old_scale;
}
} // namespace dolly
