#include "dolly_overlay_panel.hpp"
#include "dolly_anim_keys.hpp"
#include "dolly_object_picker.hpp"
#include "dolly_overlay.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_icons.h"
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_scrub_math.hpp"
#include "dolly_flight.hpp"
#include "dolly_map_edit_runtime.hpp"
#include "dolly_source_axes.hpp"
#include "dolly_viewport_pick.hpp"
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

constexpr float kAxisScreenLength = 64.0f;
constexpr double kAxisWorldMin = 8.0, kAxisWorldMax = 4096.0;
constexpr float kGizmoCentreRadius = 13.0f, kGizmoAxisBand = 11.0f;
constexpr double kProbeScreenRadius = 64.0;

}

// ----- held props --------------------------------------------------------------
// A prop riding on a character's socket or any bone publishes its offset in
// the bone's frame. The viewport draws and drags it in world space: these map
// the row's seven values (position, pitch / yaw / roll, scale) to the world
// pose and back, through the frame the runtime last solved (the parent's
// root while that is not published yet), so G / R / S and the gizmo move it
// naturally in the character's hand.

namespace {
bool sandbox_held_frame_impl(const SceneSandboxConfig& scene, unsigned scene_count,
                             const rig::PoseConfig* poses, std::uint32_t uid,
                             rig::BoneTransform& frame, unsigned depth);

bool sandbox_object_world_frame_impl(const SceneSandboxConfig& scene, unsigned scene_count,
                                     const rig::PoseConfig* poses, std::uint32_t uid,
                                     rig::BoneTransform& frame, unsigned depth) {
    if (!uid || depth > 8u)
        return false;
    const ss::Item* found = nullptr;
    for (unsigned index = 0; index < scene_count; ++index) {
        if (scene.items[index].uid == uid) {
            found = &scene.items[index];
            break;
        }
    }
    if (!found)
        return false;
    rig::BoneTransform parent_frame{};
    if (sandbox_held_frame_impl(scene, scene_count, poses, uid, parent_frame, depth + 1u))
        return rig::attached_world(parent_frame, found->position, found->angles, found->scale,
                                   frame);
    ss::Transform transform{};
    if (!ss::build_transform(*found, transform))
        return false;
    for (int axis = 0; axis < 3; ++axis)
        frame.position[axis] = transform.position[axis];
    frame.scale = transform.scale;
    frame.rotation = {transform.quat[0], transform.quat[1], transform.quat[2], transform.quat[3]};
    return true;
}

bool sandbox_held_frame_impl(const SceneSandboxConfig& scene, unsigned scene_count,
                             const rig::PoseConfig* poses, std::uint32_t uid,
                             rig::BoneTransform& frame, unsigned depth) {
    if (!uid || depth > 8u)
        return false;
    const rig::Pose* pose = poses ? poses->find(uid) : nullptr;
    if (!pose || !pose->attach.active() || pose->attach.parent == uid)
        return false;
    // A socket or any bone of the parent's live skeleton (already world space);
    // otherwise resolve the parent object's true world transform recursively so
    // triple/multi-level parenting never uses a child's local offset as world.
    if (const auto info = scene_sandbox_runtime::rig_info(pose->attach.parent))
        if (rig::resolve_attach_frame(pose->attach, info->names, info->bone_frames,
                                      info->attach_frames, info->attach_valid, frame))
            return true;
    return sandbox_object_world_frame_impl(scene, scene_count, poses, pose->attach.parent, frame,
                                           depth + 1u);
}
}

bool sandbox_held_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, std::uint32_t uid,
                        rig::BoneTransform& frame) {
    return sandbox_held_frame_impl(scene, scene_count, poses, uid, frame, 0u);
}

bool sandbox_object_world_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                                const rig::PoseConfig* poses, std::uint32_t uid,
                                rig::BoneTransform& frame) {
    return sandbox_object_world_frame_impl(scene, scene_count, poses, uid, frame, 0u);
}

namespace {
// Whether a clip that owns the legs also drops the pelvis offset: the
// runtime lifts the leg pins (rig::without_leg_pins), and with no arm IK
// holding it the pelvis goes back to 0, so a pelvis edit would be dead.
bool ik_pelvis_by_clip(const rig::LimbIk& ik) {
    const auto model_leg = [&](rig::Limb limb) {
        const auto& lt = ik.limbs[std::size_t(limb)];
        return lt.enabled && lt.target_space == rig::IkSpace::Model;
    };
    const auto non_model_leg = [&](rig::Limb limb) {
        const auto& lt = ik.limbs[std::size_t(limb)];
        return lt.enabled && lt.target_space != rig::IkSpace::Model;
    };
    const auto on = [&](rig::Limb limb) { return ik.limbs[std::size_t(limb)].enabled; };
    return (model_leg(rig::Limb::LegL) || model_leg(rig::Limb::LegR)) &&
           !(on(rig::Limb::ArmL) || on(rig::Limb::ArmR) || non_model_leg(rig::Limb::LegL) ||
             non_model_leg(rig::Limb::LegR));
}
bool held_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                const rig::PoseConfig* poses, std::uint32_t uid, rig::BoneTransform& frame) {
    return sandbox_held_frame(scene, scene_count, poses, uid, frame);
}

bool held_to_world(const rig::BoneTransform& frame, const double local[7], double world[7]) {
    return rig::attached_pose_to_world(frame, local, world);
}

bool held_to_local(const rig::BoneTransform& frame, const double world[7], double local[7]) {
    return rig::attached_pose_to_local(frame, world, local, double(ss::kScaleMin),
                                       double(ss::kScaleMax));
}

constexpr float kDragYawStep = 15.0f;

void end_drag_preview(SandboxUiState& sandbox, bool handoff) noexcept {
    if (!sandbox.drag_preview_live)
        return;
    if (handoff)
        scene_sandbox_runtime::hold_drag_preview_for_handoff();
    else
        scene_sandbox_runtime::clear_drag_preview();
    sandbox.drag_preview_live = false;
}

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

constexpr double kGroundReachMax = 8192.0;
bool surface_point_at(const VisualizationView& view, ImVec2 screen, Vec3& point, int& source,
                      bool snap_grid, double place_distance = kPlaceDistanceDefault);

bool sandbox_place_at(SandboxUiState& sandbox, const VisualizationView& view, ImVec2 screen,
                      Vec3& point) {
    if (!sandbox.ground || sandbox.drag_distance_override) {
        sandbox.drop_source = 2;
        return object_place_view(view, screen.x, screen.y, PlaceMode::Distance,
                                 sandbox.place_distance, 0.0, point);
    }
    int source = 1;
    const bool hit =
        surface_point_at(view, screen, point, source, sandbox.snap_grid, sandbox.place_distance);
    sandbox.drop_source = source;
    return hit;
}

bool surface_point_at(const VisualizationView& view, ImVec2 screen, Vec3& point, int& source,
                      bool snap_grid, double place_distance) {
    float sampled[3]{};
    if (weather_runtime::surface_snapshot_matches(view.pose.data()) &&
        weather_runtime::sample_surface_snapshot(screen.x, screen.y, float(view.width),
                                                 float(view.height), sampled)) {
        const Vec3 world{sampled[0], sampled[1], sampled[2]};
        VisualizationPoint projected{};
        bool finite = true;
        for (double value : world)
            finite &= std::isfinite(value);
        if (finite && project_visualization_point(view, world, projected)) {
            const double dx = double(projected.x) - double(screen.x);
            const double dy = double(projected.y) - double(screen.y);
            if (dx * dx + dy * dy <= kProbeScreenRadius * kProbeScreenRadius) {
                point = world;
                source = 0;
                if (snap_grid) {
                    point[0] = std::round(point[0] / 16.0) * 16.0;
                    point[1] = std::round(point[1] / 16.0) * 16.0;
                }
                return true;
            }
        }
    }
    source = 1;
    double plane_z = 0.0;
    float map_z = 0.0f;
    if (weather_runtime::ground_height_at(float(view.pose[0]), float(view.pose[1]),
                                          float(view.pose[2]), map_z)) {
        plane_z = double(map_z);
    } else if (view.pose[2] <= 0.0 || view.pose[2] > 512.0) {
        plane_z = view.pose[2] - 128.0;
    }
    if (!object_place_view(view, screen.x, screen.y, PlaceMode::Ground, place_distance,
                           plane_z, point))
        return false;
    if (std::abs(point[2] - plane_z) > 1e-3) {
        source = 2;
        if (snap_grid)
            object_snap_point(point, 16.0);
        return true;
    }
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
        if (std::abs(refined[2] - double(hit_z)) > 1e-3)
            break;
        point = refined;
    }
    {
        const double dx = point[0] - view.pose[0], dy = point[1] - view.pose[1],
                     dz = point[2] - view.pose[2];
        if (!(dx * dx + dy * dy + dz * dz <= kGroundReachMax * kGroundReachMax)) {
            if (!object_place_view(view, screen.x, screen.y, PlaceMode::Distance, place_distance,
                                   0.0, point))
                return false;
            source = 2;
        }
    }
    if (snap_grid)
        object_snap_point(point, 16.0);
    return true;
}

constexpr double kModalPi = 3.14159265358979323846;
constexpr float kDropProbeLift = 64.0f;

ImGuiKey imgui_key_for_vk(unsigned vk) noexcept {
    if (vk >= 'A' && vk <= 'Z')
        return ImGuiKey(int(ImGuiKey_A) + int(vk - 'A'));
    if (vk >= '0' && vk <= '9')
        return ImGuiKey(int(ImGuiKey_0) + int(vk - '0'));
    if (vk >= 0x70 && vk <= 0x87)
        return ImGuiKey(int(ImGuiKey_F1) + int(vk - 0x70));
    switch (vk) {
    case 0x05: return ImGuiKey_MouseX1;
    case 0x06: return ImGuiKey_MouseX2;
    case 0x20: return ImGuiKey_Space;
    case 0x09: return ImGuiKey_Tab;
    case 0x08: return ImGuiKey_Backspace;
    case 0x2D: return ImGuiKey_Insert;
    case 0x2E: return ImGuiKey_Delete;
    case 0x24: return ImGuiKey_Home;
    case 0x23: return ImGuiKey_End;
    case 0x21: return ImGuiKey_PageUp;
    case 0x22: return ImGuiKey_PageDown;
    case 0x25: return ImGuiKey_LeftArrow;
    case 0x26: return ImGuiKey_UpArrow;
    case 0x27: return ImGuiKey_RightArrow;
    case 0x28: return ImGuiKey_DownArrow;
    case 0xBC: return ImGuiKey_Comma;
    case 0xBE: return ImGuiKey_Period;
    case 0xBD: return ImGuiKey_Minus;
    case 0xBB: return ImGuiKey_Equal;
    case 0xDB: return ImGuiKey_LeftBracket;
    case 0xDD: return ImGuiKey_RightBracket;
    default: return ImGuiKey_None;
    }
}

}

bool scene_chord_pressed(SceneKey key, bool loose) {
    const EditorBinding binding = editor_scene_key(key);
    const ImGuiKey imgui_key = imgui_key_for_vk(binding.vk);
    if (imgui_key == ImGuiKey_None || !ImGui::IsKeyPressed(imgui_key, false))
        return false;
    const auto& io = ImGui::GetIO();
    const unsigned held = (io.KeyCtrl ? 1u : 0u) | (io.KeyAlt ? 2u : 0u) | (io.KeyShift ? 4u : 0u);
    return held == binding.modifiers || (loose && binding.modifiers == 0);
}

bool replay_chord_pressed(ReplayKey key) {
    const EditorBinding binding = editor_replay_key(key);
    const ImGuiKey imgui_key = imgui_key_for_vk(binding.vk);
    if (imgui_key == ImGuiKey_None || !ImGui::IsKeyPressed(imgui_key, false))
        return false;
    const auto& io = ImGui::GetIO();
    const unsigned held = (io.KeyCtrl ? 1u : 0u) | (io.KeyAlt ? 2u : 0u) | (io.KeyShift ? 4u : 0u);
    return held == binding.modifiers;
}

void scene_key_label(SceneKey key, char* out, std::size_t size) {
    binding_key_label(editor_scene_key(key), out, size);
}
void replay_key_label(ReplayKey key, char* out, std::size_t size) {
    binding_key_label(editor_replay_key(key), out, size);
}
void action_key_label(EditorAction action, char* out, std::size_t size) {
    binding_key_label(editor_binding_snapshot(action), out, size);
}
void binding_key_label(EditorBinding binding, char* out, std::size_t size) {
    if (!size)
        return;
    out[0] = 0;
    if (!binding.vk)
        return;
    char base[16]{};
    const unsigned vk = binding.vk;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        std::snprintf(base, sizeof(base), "%c", char(vk));
    else if (vk >= 0x70 && vk <= 0x87)
        std::snprintf(base, sizeof(base), "F%u", vk - 0x6F);
    else {
        const char* name = nullptr;
        switch (vk) {
        case 0x04: name = "MidClick"; break;
        case 0x05: name = "Mouse4"; break;
        case 0x06: name = "Mouse5"; break;
        case 0x20: name = "Space"; break;
        case 0x09: name = "Tab"; break;
        case 0x0D: name = "Enter"; break;
        case 0x1B: name = "Esc"; break;
        case 0x08: name = "Bksp"; break;
        case 0x2D: name = "Ins"; break;
        case 0x2E: name = "Del"; break;
        case 0x24: name = "Home"; break;
        case 0x23: name = "End"; break;
        case 0x21: name = "PgUp"; break;
        case 0x22: name = "PgDn"; break;
        case 0x25: name = "Left"; break;
        case 0x26: name = "Up"; break;
        case 0x27: name = "Right"; break;
        case 0x28: name = "Down"; break;
        case 0xBC: name = ","; break;
        case 0xBE: name = "."; break;
        case 0xBD: name = "-"; break;
        case 0xBB: name = "="; break;
        case 0xDB: name = "["; break;
        case 0xDD: name = "]"; break;
        default: break;
        }
        if (!name)
            return;
        std::snprintf(base, sizeof(base), "%s", name);
    }
    std::snprintf(out, size, "%s%s%s%s", (binding.modifiers & 1u) ? "Ctrl+" : "",
                  (binding.modifiers & 2u) ? "Alt+" : "",
                  (binding.modifiers & 4u) ? "Shift+" : "", base);
}

namespace {

void diamond(ImDrawList* dl, ImVec2 centre, float radius, ImU32 colour) {
    dl->AddQuadFilled(ImVec2(centre.x, centre.y - radius), ImVec2(centre.x + radius, centre.y),
                      ImVec2(centre.x, centre.y + radius), ImVec2(centre.x - radius, centre.y),
                      colour);
}

void draw_clamped_pill(ImDrawList* dl, ImVec2 min, float width, float height, float pad_x,
                       float pad_y, float text_h, const char* text, ImVec2 display, float scale) {
    min.x = std::clamp(min.x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
    min.y = std::clamp(min.y, 4 * scale, std::max(4 * scale, display.y - height - 4 * scale));
    const ImVec2 max(min.x + width, min.y + height);
    dl->AddRectFilled(min, max, t::U32(t::bg_surface), 4 * scale);
    dl->AddRect(min, max, t::U32(t::border_default), 4 * scale, 0, scale);
    k::PaintText(dl, k::Role::Small, text, ImVec2(min.x + pad_x * scale, min.y + pad_y * scale),
                 text_h, t::U32(t::text_primary));
}

void pill(ImDrawList* dl, ImVec2 at, const char* text, ImVec2 display, float scale) {
    const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 22) * scale;
    draw_clamped_pill(dl, ImVec2(at.x + 14 * scale, at.y + 18 * scale), width, 24 * scale, 11, 4,
                      16, text, display, scale);
}

void readout_pill(ImDrawList* dl, ImVec2 at, const char* text, ImVec2 display, float scale) {
    const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 20) * scale;
    draw_clamped_pill(dl, ImVec2(at.x + 16 * scale, at.y - 30 * scale), width, 22 * scale, 10, 3,
                      15, text, display, scale);
}

void name_pill(ImDrawList* dl, ImVec2 centre, const char* text, ImVec2 display, float scale) {
    const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 22) * scale;
    draw_clamped_pill(dl, ImVec2(centre.x - width * .5f, centre.y - 36 * scale), width, 22 * scale,
                      11, 3, 16, text, display, scale);
}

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
}

double gizmo_axis_world_length(const VisualizationView& view, const double origin[3],
                               float scale) {
    const double dx = origin[0] - view.pose[0], dy = origin[1] - view.pose[1],
                 dz = origin[2] - view.pose[2];
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double half_fov = std::clamp(view.horizontal_fov, 1.0, 170.0) * 0.5 * 3.14159265358979 /
                            180.0;
    const double width = view.width > 1.0 ? view.width : 1920.0;
    double length = double(kAxisScreenLength) * double(std::max(scale, 0.01f)) * distance *
                    std::tan(half_fov) / (width * 0.5);
    if (!std::isfinite(length))
        length = 64.0;
    return std::clamp(length, kAxisWorldMin, kAxisWorldMax);
}
namespace {

double gizmo_axis_world_length_scaled(const VisualizationView& view, const double origin[3],
                                      float scale, float gizmo_scale, bool constant_screen) {
    const double mult = double(std::clamp(gizmo_scale, 0.5f, 2.0f));
    return (constant_screen ? gizmo_axis_world_length(view, origin, scale) : 32.0) * mult;
}

bool make_aim_basis(const Vec3& forward, Vec3& right, Vec3& up) {
    const Vec3 helper = std::abs(forward[2]) > 0.95 ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
    right = {forward[1] * helper[2] - forward[2] * helper[1],
             forward[2] * helper[0] - forward[0] * helper[2],
             forward[0] * helper[1] - forward[1] * helper[0]};
    const double right_length =
        std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
    if (!(right_length > 1e-6))
        return false;
    for (double& value : right)
        value /= right_length;
    up = {right[1] * forward[2] - right[2] * forward[1],
          right[2] * forward[0] - right[0] * forward[2],
          right[0] * forward[1] - right[1] * forward[0]};
    return true;
}

float bone_ring_radius_px(const VisualizationView& view, const double centre[3], float scale,
                          const SandboxUiState& sandbox) {
    const float mult = std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f);
    if (sandbox.gizmo_constant_screen)
        return rig::kRingRadiusPx * scale * mult;
    const double dx = centre[0] - view.pose[0], dy = centre[1] - view.pose[1],
                 dz = centre[2] - view.pose[2];
    const double dist = std::max(8.0, std::sqrt(dx * dx + dy * dy + dz * dz));
    const double half_fov =
        std::clamp(view.horizontal_fov, 1.0, 170.0) * 0.5 * kModalPi / 180.0;
    const double width = view.width > 1.0 ? view.width : 1920.0;
    const double px_per_unit = (width * 0.5) / (dist * std::tan(half_fov));
    const float px = float(10.0 * double(mult) * px_per_unit);
    return std::clamp(std::isfinite(px) ? px : rig::kRingRadiusPx * scale * mult,
                      8.0f * scale, 220.0f * scale);
}

float bone_dot_scale_at(const VisualizationView& view, const double world_pos[3], float scale,
                        const SandboxUiState& sandbox) {
    const float mult = std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f);
    if (sandbox.gizmo_constant_screen)
        return scale * mult;
    const double dx = world_pos[0] - view.pose[0], dy = world_pos[1] - view.pose[1],
                 dz = world_pos[2] - view.pose[2];
    const double dist = std::max(16.0, std::sqrt(dx * dx + dy * dy + dz * dz));
    const float factor = std::clamp(float(180.0 / dist), 0.45f, 1.75f);
    return scale * mult * factor;
}

ImU32 tint(const ImVec4& colour, float alpha) {
    return ImGui::GetColorU32(ImVec4(colour.x, colour.y, colour.z, alpha));
}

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
    return k::FitText(text, width_design, k::Role::Small);
}

void draw_world_ellipse(ImDrawList* dl, const VisualizationView& view, const Vec3& centre,
                        const Vec3& u, double ru, const Vec3& v, double rv, int count, ImU32 ink,
                        float weight) {
    if (!(ru > 1e-4) && !(rv > 1e-4))
        return;
    std::array<Vec3, 32> points{};
    count = std::clamp(count, 3, int(points.size()));
    for (int index = 0; index < count; ++index) {
        const double angle = 6.283185307179586 * index / count;
        const double c = std::cos(angle) * ru, s = std::sin(angle) * rv;
        points[std::size_t(index)] = {centre[0] + u[0] * c + v[0] * s,
                                      centre[1] + u[1] * c + v[1] * s,
                                      centre[2] + u[2] * c + v[2] * s};
    }
    polyline(dl, view, points.data(), count, true, ink, weight);
}

void draw_world_arrow(ImDrawList* dl, const VisualizationView& view, const Vec3& from,
                      const Vec3& to, float scale, ImU32 col, float weight, bool filled_head,
                      float head_px) {
    ImVec2 a{}, b{};
    if (!project_world(view, from, a) || !project_world(view, to, b))
        return;
    dl->AddLine(a, b, col, weight);
    const ImVec2 dir(b.x - a.x, b.y - a.y);
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (len <= 8.0f * scale)
        return;
    const ImVec2 unit(dir.x / len, dir.y / len);
    const float head = head_px * scale;
    const float spread = filled_head ? 0.55f : 0.6f;
    const ImVec2 p1(b.x - unit.x * head - unit.y * head * spread,
                    b.y - unit.y * head + unit.x * head * spread);
    const ImVec2 p2(b.x - unit.x * head + unit.y * head * spread,
                    b.y - unit.y * head - unit.x * head * spread);
    if (filled_head) {
        dl->AddTriangleFilled(b, p1, p2, col);
    } else {
        dl->AddLine(b, p1, col, weight);
        dl->AddLine(b, p2, col, weight);
    }
}

void draw_light_helper(ImDrawList* dl, const VisualizationView& view, const ss::Item& item,
                       bool selected, float scale, const ss::Item* scene_items = nullptr,
                       unsigned scene_count = 0) {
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

    Vec3 right{}, up{};
    if (!make_aim_basis(forward, right, up))
        return;

    auto find_target_pos = [&](std::uint32_t target_uid, std::uint8_t anchor,
                               Vec3& out_pos) -> bool {
        if (!target_uid || !scene_items)
            return false;
        for (unsigned i = 0; i < scene_count; ++i) {
            if (scene_items[i].uid == target_uid) {
                out_pos[0] = double(scene_items[i].position[0]);
                out_pos[1] = double(scene_items[i].position[1]);
                out_pos[2] = double(scene_items[i].position[2]);
                if (anchor == light_mount_wire::kAnchorPelvis)
                    out_pos[2] += 38.0;
                else if (anchor == light_mount_wire::kAnchorChest)
                    out_pos[2] += 56.0;
                else if (anchor == light_mount_wire::kAnchorHead)
                    out_pos[2] += 72.0;
                return true;
            }
        }
        return false;
    };

    // C3-1: 3D Orbit ring & azimuth handle + Lock-On sightline.
    if (selected && item.mount_mode == light_mount_wire::kMountOrbit && item.mount_target_uid) {
        Vec3 center{};
        if (find_target_pos(item.mount_target_uid, item.mount_anchor, center)) {
            center[2] += double(item.mount_offset[2]);
            const double orad = std::max(16.0, double(item.mount_offset[0]));
            draw_world_ellipse(dl, view, center, {1, 0, 0}, orad, {0, 1, 0}, orad, 36,
                               tint(source, 0.45f), 1.3f * scale);
            ImVec2 c_pt{}, l_pt{};
            if (project_world(view, center, c_pt) && project_world(view, origin, l_pt)) {
                dl->AddLine(c_pt, l_pt, tint(source, 0.35f), 1.0f * scale);
                dl->AddCircleFilled(l_pt, 4.0f * scale, tint(source, 0.90f), 12);
                dl->AddCircle(l_pt, 5.5f * scale, IM_COL32(255, 255, 255, 190), 12, 1.1f * scale);
            }
        }
    }
    if (selected && item.lock_on_mode == light_mount_wire::kLockTarget && item.lock_target_uid) {
        Vec3 aim_tgt{};
        if (find_target_pos(item.lock_target_uid, item.lock_anchor, aim_tgt)) {
            ImVec2 a{}, b{};
            if (project_world(view, origin, a) && project_world(view, aim_tgt, b)) {
                dl->AddLine(a, b, IM_COL32(240, 200, 96, 170), 1.15f * scale);
                dl->AddCircle(b, 4.5f * scale, IM_COL32(240, 200, 96, 220), 12, 1.2f * scale);
            }
        }
    }
    if (item.hero_isolation()) {
        ImVec2 o_pt{};
        if (project_world(view, origin, o_pt)) {
            dl->AddCircle(o_pt, (selected ? 9.0f : 6.5f) * scale,
                          IM_COL32(126, 210, 255, selected ? 230 : 140), 16, 1.3f * scale);
        }
    }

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
            draw_world_ellipse(dl, view, tip, right, outer, up, outer, 20, colour, weight);
            if (inner > 0)
                draw_world_ellipse(dl, view, tip, right, inner, up, inner, 16,
                                   tint(source, alpha * 0.7f), weight);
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
            draw_world_ellipse(dl, view, origin, {1, 0, 0}, reach, {0, 1, 0}, reach, 32, colour,
                               weight);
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
            draw_world_arrow(dl, view, origin, tip, scale, colour, weight, false, 7.0f);
            const Vec3 companion{origin[0] + right[0] * 10.0, origin[1] + right[1] * 10.0,
                                 origin[2] + right[2] * 10.0};
            const Vec3 companion_tip{companion[0] + (tip[0] - origin[0]) * 0.6,
                                     companion[1] + (tip[1] - origin[1]) * 0.6,
                                     companion[2] + (tip[2] - origin[2]) * 0.6};
            ImVec2 c{}, d{};
            if (project_world(view, companion, c) && project_world(view, companion_tip, d))
                dl->AddLine(c, d, tint(source, alpha * 0.7f), weight);
        }
        break;
    }
    }
}
void draw_fog_volume_helper(ImDrawList* dl, const VisualizationView& view, const ss::Item& item,
                            bool selected, float scale) {
    fog::FogVolume vol{};
    if (!ss::build_fog_volume(item, vol))
        return;
    const Vec3 c{vol.center[0], vol.center[1], vol.center[2]};
    const Vec3 ax{vol.axis_x[0], vol.axis_x[1], vol.axis_x[2]};
    const Vec3 ay{vol.axis_y[0], vol.axis_y[1], vol.axis_y[2]};
    const Vec3 az{vol.axis_z[0], vol.axis_z[1], vol.axis_z[2]};
    const double hx = vol.half_extents[0];
    const double hy = vol.half_extents[1];
    const double hz = vol.half_extents[2];
    const ImVec4 source{std::clamp(vol.color[0], 0.0f, 1.0f),
                        std::clamp(vol.color[1], 0.0f, 1.0f),
                        std::clamp(vol.color[2], 0.0f, 1.0f), 1.0f};
    const float alpha = selected ? 0.78f : 0.34f;
    const ImU32 colour = tint(source, alpha);
    const ImU32 quiet = tint(source, alpha * 0.55f);
    const float weight = 1.2f * scale;
    auto pt = [&](double x, double y, double z) -> Vec3 {
        return {c[0] + ax[0] * x + ay[0] * y + az[0] * z,
                c[1] + ax[1] * x + ay[1] * y + az[1] * z,
                c[2] + ax[2] * x + ay[2] * y + az[2] * z};
    };
    if (vol.shape == fog::Shape::Sphere) {
        draw_world_ellipse(dl, view, c, ax, hx, ay, hy, 32, colour, weight);
        draw_world_ellipse(dl, view, c, ax, hx, az, hz, 32, quiet, weight);
        draw_world_ellipse(dl, view, c, ay, hy, az, hz, 32, quiet, weight);
    } else {
        const Vec3 corners[8] = {
            pt(-hx, -hy, -hz), pt(+hx, -hy, -hz), pt(+hx, +hy, -hz), pt(-hx, +hy, -hz),
            pt(-hx, -hy, +hz), pt(+hx, -hy, +hz), pt(+hx, +hy, +hz), pt(-hx, +hy, +hz),
        };
        constexpr int edges[12][2] = {
            {0, 1}, {1, 2}, {2, 3}, {3, 0},
            {4, 5}, {5, 6}, {6, 7}, {7, 4},
            {0, 4}, {1, 5}, {2, 6}, {3, 7},
        };
        for (int e = 0; e < 12; ++e) {
            ImVec2 sa{}, sb{};
            if (project_world(view, corners[edges[e][0]], sa) &&
                project_world(view, corners[edges[e][1]], sb))
                dl->AddLine(sa, sb, e < 8 ? colour : quiet, weight);
        }
    }
}
void draw_plume_helper(ImDrawList* dl, const VisualizationView& view, const ss::Item& item,
                       bool selected, float scale) {
    ss::Transform transform{};
    if (!ss::build_transform(item, transform))
        return;
    const Vec3 origin{transform.position[0], transform.position[1], transform.position[2]};
    const Vec3 forward{transform.forward[0], transform.forward[1], transform.forward[2]};
    const double radius =
        std::clamp(double(item.radius), double(ss::kPlumeRadiusMin), double(ss::kPlumeRadiusMax));
    const double jet = std::clamp(double(item.softness), 0.0, 1.0);
    const double reach = std::clamp(radius * (0.6 + 0.8 * jet), 24.0, 480.0);
    const ImVec4 source{std::clamp(item.color[0], 0.0f, 1.0f),
                        std::clamp(item.color[1], 0.0f, 1.0f),
                        std::clamp(item.color[2], 0.0f, 1.0f), 1.0f};
    const float alpha = selected ? 0.75f : 0.32f;
    const ImU32 colour = tint(source, alpha);
    const ImU32 quiet = tint(source, alpha * 0.55f);
    const float weight = 1.2f * scale;
    Vec3 right{}, up{};
    if (!make_aim_basis(forward, right, up))
        return;
    auto dashed = [&](const Vec3& from, const Vec3& to, ImU32 ink) {
        constexpr int kDashes = 8;
        for (int dash = 0; dash < kDashes; ++dash) {
            const double t0 = double(dash) / kDashes, t1 = (dash + 0.55) / kDashes;
            const Vec3 a{from[0] + (to[0] - from[0]) * t0, from[1] + (to[1] - from[1]) * t0,
                         from[2] + (to[2] - from[2]) * t0};
            const Vec3 b{from[0] + (to[0] - from[0]) * t1, from[1] + (to[1] - from[1]) * t1,
                         from[2] + (to[2] - from[2]) * t1};
            ImVec2 sa{}, sb{};
            if (project_world(view, a, sa) && project_world(view, b, sb))
                dl->AddLine(sa, sb, ink, weight);
        }
    };
    const double collar = std::min(radius * 0.18, 48.0);
    draw_world_ellipse(dl, view, origin, right, collar, up, collar, 32, colour, weight);
    const bool omni = item.outer_cone >= ss::kPlumeConeMax;
    if (omni) {
        const Vec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
        draw_world_ellipse(dl, view, origin, x, reach, y, reach, 32, quiet, weight);
        draw_world_ellipse(dl, view, origin, x, reach, z, reach, 32, quiet, weight);
        draw_world_ellipse(dl, view, origin, y, reach, z, reach, 32, quiet, weight);
        return;
    }
    const Vec3 tip{origin[0] + forward[0] * reach, origin[1] + forward[1] * reach,
                   origin[2] + forward[2] * reach};
    draw_world_arrow(dl, view, origin, tip, scale, colour, weight * 1.3f, true, 8.0f);
    const double cone = std::clamp(double(item.outer_cone), double(ss::kPlumeConeMin), 80.0) *
                        3.14159265358979323846 / 180.0;
    const double spread = std::tan(cone) * reach;
    draw_world_ellipse(dl, view, tip, right, spread, up, spread, 32, quiet, weight);
    for (int index = 0; index < 4; ++index) {
        const double angle = 1.5707963267948966 * index;
        const double c = std::cos(angle) * spread, s = std::sin(angle) * spread;
        const Vec3 edge{tip[0] + right[0] * c + up[0] * s, tip[1] + right[1] * c + up[1] * s,
                        tip[2] + right[2] * c + up[2] * s};
        dashed(origin, edge, quiet);
    }
}

constexpr double kIkAxisLength = 14.0;
constexpr double kIkSnapStep = 1.0;

Vec3 ik_to_world(const scene_sandbox_runtime::RigInfo& info, const float model[3]) {
    const float scaled[3]{model[0] * info.root_scale, model[1] * info.root_scale,
                          model[2] * info.root_scale};
    float turned[3]{};
    rig::quat_rotate(info.root_rotation, scaled, turned);
    return Vec3{double(info.root_position[0]) + turned[0],
                double(info.root_position[1]) + turned[1],
                double(info.root_position[2]) + turned[2]};
}

bool ik_to_model(const scene_sandbox_runtime::RigInfo& info, const Vec3& world, float out[3]) {
    if (!(info.root_scale > 1e-4f))
        return false;
    const float offset[3]{float(world[0] - double(info.root_position[0])),
                          float(world[1] - double(info.root_position[1])),
                          float(world[2] - double(info.root_position[2]))};
    float local[3]{};
    rig::quat_rotate(rig::quat_conjugate(info.root_rotation), offset, local);
    for (int axis = 0; axis < 3; ++axis) {
        out[axis] = local[axis] / info.root_scale;
        if (!std::isfinite(out[axis]))
            return false;
    }
    return true;
}

Vec3 ik_world_axis(const scene_sandbox_runtime::RigInfo& info, int axis) {
    float unit[3]{};
    unit[axis] = 1.0f;
    float turned[3]{};
    rig::quat_rotate(info.root_rotation, unit, turned);
    return Vec3{turned[0], turned[1], turned[2]};
}

constexpr const char* kRingNames[3]{"Pitch", "Yaw", "Roll"};

void reanchor_ring(rig::RingDrag& drag, ImVec2 mouse) {
    drag.anchor[0] = mouse.x;
    drag.anchor[1] = mouse.y;
    drag.turned = 0.0;
    drag.last_angle = std::atan2(mouse.y - drag.centre[1], mouse.x - drag.centre[0]);
}

void orbit_pivot(const EditorSnapshot& state, const SandboxUiState& sandbox,
                 const SceneSandboxConfig& scene, unsigned scene_count, double out[3]) {
    const auto& pose = state.pose;
    const SourceAxes axes = source_axes(pose[3], pose[4], pose[5]);
    for (int axis = 0; axis < 3; ++axis)
        out[axis] = pose[std::size_t(axis)] + axes.forward[std::size_t(axis)] * kOrbitFallbackDistance;
    if (sandbox.selected >= scene_count)
        return;
    const ss::Item& item = scene.items[sandbox.selected];
    const auto held_poses = editor_scene_rig_snapshot();
    rig::BoneTransform frame{};
    if (held_frame(scene, scene_count, held_poses.get(), item.uid, frame)) {
        const double local[7] = {double(item.position[0]), double(item.position[1]),
                                 double(item.position[2]), double(item.angles[0]),
                                 double(item.angles[1]),   double(item.angles[2]),
                                 double(item.scale)};
        double world[7]{};
        if (held_to_world(frame, local, world)) {
            for (int axis = 0; axis < 3; ++axis)
                out[axis] = world[axis];
            return;
        }
    }
    for (int axis = 0; axis < 3; ++axis)
        out[axis] = double(item.position[axis]);
    if (!item.rig())
        return;
    out[2] += 40.0 * std::clamp(double(item.scale), 0.05, 20.0);
    const auto info = scene_sandbox_runtime::rig_info(item.uid);
    if (!info)
        return;
    const std::size_t bones = std::min(info->classes.size(), info->world_origins.size() / 3);
    int pelvis = -1, head = -1;
    for (std::size_t bone = 0; bone < bones; ++bone) {
        if (info->classes[bone].role == rig::Role::Pelvis && pelvis < 0)
            pelvis = int(bone);
        if (info->classes[bone].role == rig::Role::Head && head < 0)
            head = int(bone);
    }
    if (pelvis < 0 || head < 0)
        return;
    double torso[3]{};
    for (int axis = 0; axis < 3; ++axis)
        torso[axis] = .5 * (double(info->world_origins[std::size_t(pelvis) * 3 + axis]) +
                            double(info->world_origins[std::size_t(head) * 3 + axis]));
    if (std::isfinite(torso[0]) && std::isfinite(torso[1]) && std::isfinite(torso[2]))
        for (int axis = 0; axis < 3; ++axis)
            out[axis] = torso[axis];
}
}

#define SB_GET(ret, name, expr, def) \
    ret OverlayPanel::name() const noexcept { return rail_design_ ? (expr) : (def); }
#define SB_BOOL(name, expr) \
    bool OverlayPanel::name() const noexcept { return rail_design_ && (expr); }

bool OverlayPanel::sandbox_interaction_active() const noexcept {
    return (rail_design_ && rail_design_->sandbox.busy()) || anim_.drag != 0 ||
           anim_.pan_button >= 0 || anim_.bar_drag != 0 || anim_.vbar_drag ||
           curve_anim_drag_.active || curve_bezier_drag_.active;
}
SB_BOOL(sandbox_drag_active, rail_design_->sandbox.drag_active)
SB_GET(int, sandbox_drop_pill_frame, rail_design_->sandbox.drop_pill_frame, -1)
SB_BOOL(sandbox_drop_pill_foreground, rail_design_->sandbox.drop_pill_foreground)
SB_BOOL(sandbox_override_active, rail_design_->sandbox.gizmo.override_active)
SB_GET(unsigned, sandbox_selection, rail_design_->sandbox.selected, ~0u)
void OverlayPanel::clear_sandbox_override() noexcept {
    if (!rail_design_)
        return;
    auto& gizmo = rail_design_->sandbox.gizmo;
    if (gizmo.override_active)
        scene_sandbox_runtime::clear_drag_override();
    gizmo.override_active = false;
    gizmo.override_until = -1;
    gizmo.override_seq = 0;
    // A held rotate-ring commit would fight the restored publication too.
    auto& ring = rail_design_->sandbox.ring;
    if (!ring.active && ring.override_active) {
        scene_sandbox_runtime::clear_bone_drag_override();
        ring.override_active = false;
        ring.override_until = -1;
        ring.override_seq = 0;
    }
    auto& ik = rail_design_->sandbox.ik_drag;
    if (!ik.active && ik.override_active) {
        scene_sandbox_runtime::clear_ik_drag_override();
        ik.override_active = false;
        ik.override_until = -1;
        ik.override_seq = 0;
    }
    auto& fp = rail_design_->sandbox.face_pin_drag;
    if (!fp.active && fp.override_active) {
        scene_sandbox_runtime::clear_face_drag_override();
        fp.override_active = false;
        fp.override_until = -1;
        fp.override_seq = 0;
    }
    auto& bone_modal = rail_design_->sandbox.bone_modal;
    if (!bone_modal.active && bone_modal.pelvis_hold) {
        scene_sandbox_runtime::clear_ik_drag_override();
        bone_modal.pelvis_hold = false;
        bone_modal.pelvis_until = -1;
        bone_modal.pelvis_seq = 0;
    }
}
static void reset_sandbox_gizmo_and_rig_drags(SandboxUiState& sandbox, bool clear_pelvis_meta,
                                              bool clear_modal_flags) noexcept {
    if (sandbox.gizmo.active || sandbox.gizmo.override_active)
        scene_sandbox_runtime::clear_drag_override();
    sandbox.gizmo.active = false;
    sandbox.gizmo.modal = false;
    if (clear_modal_flags) {
        sandbox.gizmo.trackball = false;
        sandbox.gizmo.surface_snap = sandbox.gizmo.surface_hit = false;
    }
    sandbox.gizmo.override_active = false;
    sandbox.gizmo.override_until = -1;
    sandbox.gizmo.override_seq = 0;
    sandbox.hover_axis = -1;
    if (clear_modal_flags)
        sandbox.axis_tips_shown = 0;
    if (sandbox.ring.active || sandbox.ring.override_active)
        scene_sandbox_runtime::clear_bone_drag_override();
    sandbox.ring.active = false;
    sandbox.ring.override_active = false;
    sandbox.ring.override_until = -1;
    sandbox.ring.override_seq = 0;
    sandbox.ring_hover = -1;
    if (sandbox.ik_drag.active || sandbox.ik_drag.override_active)
        scene_sandbox_runtime::clear_ik_drag_override();
    sandbox.ik_drag.active = false;
    sandbox.ik_drag.pole_mode = false;
    sandbox.ik_drag.override_active = false;
    sandbox.ik_drag.override_until = -1;
    sandbox.ik_drag.override_seq = 0;
    sandbox.ik_hover = sandbox.ik_hover_axis = sandbox.ik_pole_hover = -1;
    if (sandbox.face_pin_drag.active || sandbox.face_pin_drag.override_active)
        scene_sandbox_runtime::clear_face_drag_override();
    sandbox.face_pin_drag.active = false;
    sandbox.face_pin_drag.override_active = false;
    sandbox.face_pin_drag.override_until = -1;
    sandbox.face_pin_drag.override_seq = 0;
    sandbox.face_pin_hover = -1;
    auto& bone_modal = sandbox.bone_modal;
    if (bone_modal.active)
        bone_modal.kind == 0 ? scene_sandbox_runtime::clear_bone_drag_override()
                             : scene_sandbox_runtime::clear_ik_drag_override();
    if (bone_modal.pelvis_hold && !bone_modal.active)
        scene_sandbox_runtime::clear_ik_drag_override();
    bone_modal.active = false;
    bone_modal.pelvis_hold = false;
    if (clear_pelvis_meta) {
        bone_modal.pelvis_until = -1;
        bone_modal.pelvis_seq = 0;
    }
}

void OverlayPanel::cancel_sandbox_interaction() noexcept {
    cancel_anim_interaction();
    stop_anim_audio_sync();
    curve_anim_drag_ = {};
    curve_bezier_drag_ = {};
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    end_drag_preview(sandbox, false);
    sandbox.drag_active = false;
    sandbox.drag_distance_override = false;
    reset_sandbox_gizmo_and_rig_drags(sandbox, true, false);
    clear_drawer_drags(sandbox);
    // No gesture survives: the room's soft lock goes with it this frame
    // (playback, focus loss, the pickers and device loss skip the viewport,
    // whose per-frame update would otherwise be the only release).
    release_collab_drag_lock();
    sandbox.orbit.active = false;
    sandbox.orbit.pending = false;
    sandbox.orbit.handoff_sent = false;
    sandbox.fly.active = false;
    sandbox.fly.pending = false;
    sandbox.fly.handoff_sent = false;
    sandbox.fly.dz_locked = sandbox.fly.dz_probe = sandbox.fly.dz_refine = false;
    sandbox.fly.dz_probe_since = 0;
    sandbox.gizmo.trackball = false;
    sandbox.gizmo.surface_snap = sandbox.gizmo.surface_hit = false;
    sandbox.map_gizmo.active = false;
    sandbox.map_gizmo.modal = false;
    sandbox.map_gizmo.moved_3px = false;
    sandbox.fx_browser.open = false;
    sandbox.fx_browser.rect = ImVec4();
    anim_.fx_add_override = false;
    anim_.fx_add_time = -1.0;
    timeline_bar_drag_ = 0;
    timeline_ruler_scrubbing_ = false;
    timeline_panning_ = false;
    curve_anim_panning_ = false;
    if (curve_anim_scrubbing_) {
        curve_anim_scrubbing_ = false;
        scene_sandbox_runtime::clear_anim_scrub();
    }
    cancel_position_graph();
    sandbox.viewport_pick.cancel();
    weather_runtime::set_hero_pick_active(false);
    clip_browser_frame(*rail_design_, true);
    weather_runtime::clear_surface_probe();
    weather_runtime::clear_surface_snapshot();
}
SB_GET(unsigned, sandbox_page, unsigned(rail_design_->sandbox.page), 0u)
SB_GET(unsigned, sandbox_filter, unsigned(rail_design_->sandbox.filter), 0u)
SB_GET(std::size_t, sandbox_visible_count, rail_design_->sandbox.visible.size(), 0u)
bool OverlayPanel::sandbox_disclosure(unsigned index) const noexcept {
    if (!rail_design_) return false;
    const auto& sb = rail_design_->sandbox;
    return index == 0 ? sb.placement_open : index == 1 ? sb.beam_open : sb.transform_open;
}
SB_GET(unsigned, sandbox_drop_source, unsigned(rail_design_->sandbox.drop_source), 0u)
SB_GET(float, sandbox_drag_yaw, rail_design_->sandbox.drag_yaw, 0.0f)
SB_GET(int, sandbox_drag_light_frame, rail_design_->sandbox.drag_light_helper_frame, -1)
SB_GET(ImVec4, sandbox_favorite_rect, rail_design_->sandbox.favorite_rect, ImVec4())
SB_GET(std::uint32_t, sandbox_rig_bone_key, rail_design_->sandbox.rig_bone_key, 0u)
SB_GET(int, sandbox_rig_hover_bone, rail_design_->sandbox.rig_hover_bone, -1)
SB_GET(int, sandbox_rig_region, rail_design_->sandbox.rig_region, -1)
void OverlayPanel::set_sandbox_rig_show_bone(bool show) noexcept {
    if (rail_design_) rail_design_->sandbox.rig_show_bone = show;
}
SB_BOOL(sandbox_gizmo_active, rail_design_->sandbox.gizmo.active)
ImVec4 OverlayPanel::sandbox_header_rect(unsigned which) const noexcept {
    return rail_design_ && which < 2 ? rail_design_->sandbox.header_rects[which] : ImVec4();
}
SB_BOOL(sandbox_gizmo_modal, rail_design_->sandbox.gizmo.active && rail_design_->sandbox.gizmo.modal)
SB_GET(int, sandbox_hover_axis, rail_design_->sandbox.hover_axis, -1)
SB_GET(int, sandbox_tool, rail_design_->sandbox.tool, 0)
void OverlayPanel::set_sandbox_tool(int tool) noexcept {
    if (rail_design_) rail_design_->sandbox.tool = std::clamp(tool, 0, 3);
}
SB_GET(int, sandbox_gizmo_mode, rail_design_->sandbox.gizmo.mode, -1)
SB_GET(int, sandbox_gizmo_axis, rail_design_->sandbox.gizmo.axis, -1)
double OverlayPanel::sandbox_gizmo_live(unsigned index) const noexcept {
    return rail_design_ && index < 7 ? rail_design_->sandbox.gizmo.live[index] : 0.0;
}
SB_BOOL(sandbox_fly_active, rail_design_->sandbox.fly.active)
SB_BOOL(viewport_fly_hides_cursor, rail_design_->sandbox.fly.active || rail_design_->sandbox.fly.pending)
SB_GET(int, sandbox_fly_steps, rail_design_->sandbox.fly.steps, 0)
SB_GET(double, sandbox_fly_speed, rail_design_->sandbox.fly.speed, 1.0)
SB_GET(double, sandbox_fly_dolly_distance,
       rail_design_->sandbox.fly.dz_locked ? rail_design_->sandbox.fly.dz_distance : 0.0, 0.0)
SB_GET(int, sandbox_fly_dolly_steps, rail_design_->sandbox.fly.dz_steps, 0)
SB_BOOL(sandbox_gizmo_trackball, rail_design_->sandbox.gizmo.active && rail_design_->sandbox.gizmo.trackball)
SB_BOOL(sandbox_gizmo_surface,
        rail_design_->sandbox.gizmo.active && rail_design_->sandbox.gizmo.surface_snap &&
            rail_design_->sandbox.gizmo.surface_hit)
int OverlayPanel::sandbox_gizmo_surface_source() const noexcept {
    return sandbox_gizmo_surface() ? rail_design_->sandbox.gizmo.surface_source : -1;
}
SB_GET(unsigned, sandbox_gizmo_mods,
       rail_design_->sandbox.gizmo.active ? rail_design_->sandbox.gizmo.mods : 0u, 0u)
SB_GET(ImVec4, sandbox_modal_hud_rect, rail_design_->sandbox.gizmo.hud_rect, ImVec4())
SB_GET(int, sandbox_modal_hud_frame, rail_design_->sandbox.gizmo.hud_frame, -1)
SB_GET(int, sandbox_modal_guide_frame, rail_design_->sandbox.gizmo.guide_frame, -1)
SB_BOOL(sandbox_rig_show_bone, rail_design_->sandbox.rig_show_bone)
ImVec4 OverlayPanel::sandbox_axis_tip(unsigned axis) const noexcept {
    if (!rail_design_ || axis >= 3) return {};
    const auto& sb = rail_design_->sandbox;
    return ImVec4(sb.axis_tips[axis].x, sb.axis_tips[axis].y, 0.0f,
                  (sb.axis_tips_shown >> axis) & 1u ? 1.0f : 0.0f);
}
SB_GET(int, sandbox_ring_hover, rail_design_->sandbox.ring_hover, -1)
SB_BOOL(sandbox_ring_active, rail_design_->sandbox.ring.active)
ImVec4 OverlayPanel::sandbox_ring_angles() const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& r = rail_design_->sandbox.ring;
    return ImVec4(r.live[0], r.live[1], r.live[2], float(r.ring));
}
bool OverlayPanel::sandbox_quick_group(unsigned group) const noexcept {
    return rail_design_ && group < 4 && rail_design_->sandbox.quick_open[group];
}
ImVec4 OverlayPanel::sandbox_clip_rect(unsigned which) const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& c = rail_design_->sandbox.clips;
    return which == 0 ? c.first_row_rect : which == 1 ? c.first_star_rect : c.list_rect;
}
SB_GET(unsigned, sandbox_clip_visible, unsigned(rail_design_->sandbox.clips.visible.size()), 0u)
bool OverlayPanel::sandbox_clip_favorite(std::uint32_t id) const noexcept {
    return rail_design_ && rail_design_->sandbox.clips.favorites.count(id) != 0;
}
SB_GET(int, sandbox_clip_cursor, rail_design_->sandbox.clips.cursor, -1)
ImVec4 OverlayPanel::sandbox_shadow_rect(unsigned which) const noexcept {
    return rail_design_ && which < std::size(rail_design_->sandbox.shadow_rects)
               ? rail_design_->sandbox.shadow_rects[which] : ImVec4();
}
ImVec4 OverlayPanel::sandbox_rig_rect(unsigned which) const noexcept {
    return rail_design_ && which < std::size(rail_design_->sandbox.rig_rects)
               ? rail_design_->sandbox.rig_rects[which] : ImVec4();
}
ImVec4 OverlayPanel::sandbox_key_rect(unsigned which) const noexcept {
    return rail_design_ && which < std::size(rail_design_->sandbox.key_rects)
               ? rail_design_->sandbox.key_rects[which] : ImVec4();
}
SB_GET(int, sandbox_rig_page, rail_design_->sandbox.rig_page, 0)
SB_GET(rig::ClothSettings, sandbox_cloth_shown, rail_design_->sandbox.cloth_edit.value, rig::ClothSettings{})
SB_GET(int, sandbox_pose_section, rail_design_->sandbox.pose_section, -1)
void OverlayPanel::set_sandbox_pose_section(int section) noexcept {
    if (!rail_design_)
        return;
    rail_design_->sandbox.pose_section = section;
    auto& sec = rail_design_->stage_sections;
    sec.ensure_init();
    for (int k = 0; k < 7; ++k) {
        const int ks = RailDesignState::rig_kara_section_for_pose(k);
        if (ks >= 0 && !sec.floated[ks].active)
            sec.collapsed[ks] = (k != section);
    }
    sec.dirty_measure = true;
}
SB_GET(int, sandbox_hand_side, rail_design_->sandbox.hand_side, 0)
SB_GET(float, anim_chain_blend, rail_design_->sandbox.chain_blend, 0.0f)
SB_GET(int, sandbox_ik_limb, rail_design_->sandbox.ik_limb, -1)
ImVec2 OverlayPanel::sandbox_ik_hover() const noexcept {
    return rail_design_ ? ImVec2(float(rail_design_->sandbox.ik_hover),
                                 float(rail_design_->sandbox.ik_hover_axis))
                        : ImVec2(-1, -1);
}
SB_BOOL(sandbox_ik_drag_active, rail_design_->sandbox.ik_drag.active)
ImVec4 OverlayPanel::sandbox_ik_live() const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& d = rail_design_->sandbox.ik_drag;
    return ImVec4(d.live[0], d.live[1], d.live[2], float(d.limb));
}
SB_GET(rig::LimbIk, sandbox_ik_shown, rail_design_->sandbox.ik_edit.value, rig::LimbIk{})
int OverlayPanel::sandbox_detail_shown(unsigned detail) const noexcept {
    return rail_design_ && detail < rig::kDetailCount ? rail_design_->sandbox.detail_edit.value[detail] : 0;
}
SB_BOOL(sandbox_clip_freezing,
        rail_design_->sandbox.clips.freeze.waiting || rail_design_->sandbox.clips.freeze.streaming)
ImVec4 OverlayPanel::clip_popup_widget_rect(unsigned which) const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& p = rail_design_->sandbox.clip_popup;
    const ImVec4 fixed[12]{p.rect, p.title_rect, p.close_rect, p.list_rect, p.first_row_rect,
                           p.first_star_rect, p.canvas_rect, p.search_rect, p.resize_rect,
                           p.scope_rect[0], p.scope_rect[1], p.favorites_rect};
    if (which < 12) return fixed[which];
    if (which < 12 + unsigned(clip_browse::kCategoryFacets)) return p.category_rect[which - 12];
    if (which >= 20 && which < 20 + unsigned(clip_browse::kBadgeFacets)) return p.badge_rect[which - 20];
    if (which == 40) return p.chain_rect;
    if (which == 41) return p.preview_rect;
    if (which == 42) return p.deck_rect;
    return ImVec4();
}
SB_BOOL(clip_popup_preview_open, rail_design_->sandbox.clip_popup.preview_open)
SB_GET(unsigned, clip_popup_visible, unsigned(rail_design_->sandbox.clip_popup.filtered.visible.size()), 0u)
int OverlayPanel::clip_popup_badge_count(unsigned facet) const noexcept {
    return rail_design_ && facet < unsigned(clip_browse::kBadgeFacets)
               ? rail_design_->sandbox.clip_popup.filtered.badge_counts[facet] : 0;
}
int OverlayPanel::clip_popup_category_count(unsigned facet) const noexcept {
    return rail_design_ && facet < unsigned(clip_browse::kCategoryFacets)
               ? rail_design_->sandbox.clip_popup.filtered.category_counts[facet] : 0;
}
SB_GET(std::uint32_t, clip_popup_focus, rail_design_->sandbox.clip_popup.focus, 0u)
SB_GET(std::uint32_t, clip_popup_selected, rail_design_->sandbox.clip_popup.selected, 0u)
ImVec4 OverlayPanel::clip_popup_orbit() const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& p = rail_design_->sandbox.clip_popup;
    return ImVec4(p.orbit.yaw, p.orbit.pitch, p.orbit.zoom, float(p.gesture));
}
ImVec4 OverlayPanel::clip_popup_joint(unsigned kept) const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& p = rail_design_->sandbox.clip_popup.projected;
    return kept >= p.x.size() ? ImVec4(0, 0, 0, float(p.count))
                              : ImVec4(p.x[kept], p.y[kept], p.visible[kept] ? 1.f : 0.f, float(p.count));
}
SB_GET(unsigned, clip_popup_stick_bones, unsigned(rail_design_->sandbox.clip_popup.stick.bones.size()), 0u)
SB_GET(double, clip_popup_clock, rail_design_->sandbox.clip_popup.clock, 0.0)
void OverlayPanel::set_clip_popup_search(const char* text) noexcept {
    if (rail_design_)
        std::snprintf(rail_design_->sandbox.clip_popup.search,
                      sizeof(rail_design_->sandbox.clip_popup.search), "%s", text ? text : "");
}
void OverlayPanel::set_sandbox_clip_category(int category) noexcept {
    if (rail_design_) rail_design_->sandbox.clips.category = category;
}
SB_BOOL(sandbox_orbit_active, rail_design_->sandbox.orbit.active)
ImVec4 OverlayPanel::sandbox_orbit_pivot() const noexcept {
    if (!rail_design_) return ImVec4();
    const auto& o = rail_design_->sandbox.orbit;
    return ImVec4(float(o.pivot[0]), float(o.pivot[1]), float(o.pivot[2]), o.pan ? 1.f : 0.f);
}
#undef SB_GET
#undef SB_BOOL

void OverlayPanel::update_viewport_orbit(const EditorSnapshot& state, bool over_chrome) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    auto& orbit = sandbox.orbit;
    auto& io = ImGui::GetIO();
    const bool panel_view = state.enabled && state.ready && state.paused && !state.playing &&
                            state.focused && !state.attach_preview && !state.bone_picker &&
                            !state.object_picker && state.owner == EditorOwner::Panel &&
                            state.horizontal_fov > 1 && !rail_picker_mode_;
    if (!panel_view) {
        orbit.active = false;
        orbit.pending = false;
        orbit.handoff_sent = false;
        return;
    }
    const bool camera_live = state.manual_active && !state.busy;
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    static const SceneSandboxConfig kEmptyScene{};
    const SceneSandboxConfig& scene = scene_ptr ? *scene_ptr : kEmptyScene;
    const unsigned scene_count =
        std::min<unsigned>(scene_ptr ? scene.count : 0u, unsigned(ss::kMaxItems));
    const float scale = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    const bool gesture = sandbox.busy() || pip_interaction_active();
    if (!ImGui::IsMouseDown(2) || gesture) {
        orbit.active = false;
        orbit.pending = false;
        orbit.handoff_sent = false;
    }
    if (!orbit.active && !orbit.pending && ImGui::IsMouseClicked(2) && !over_chrome && !gesture &&
        !ImGui::IsMouseDown(0)) {
        if (ImGui::IsAnyItemActive())
            ImGui::ClearActiveID();
        orbit.pending = true;
        if (!state.manual_active && !state.busy && !orbit.handoff_sent &&
            editor_enqueue(EditorAction::Panel, 2))
            orbit.handoff_sent = true;
    }
    if (orbit.pending && camera_live) {
        orbit.pending = false;
        orbit.handoff_sent = false;
        orbit.active = true;
        orbit.last = io.MousePos;
        // Grabbing the viewport hands the camera back from the Anim lock.
        editor_set_anim_camera_lock(false);
        orbit_pivot(state, sandbox, scene, scene_count, orbit.pivot);
    }
    if (orbit.active) {
        if (!state.manual_active) {
            orbit.active = false;
        } else if (state.busy) {
            orbit.last = io.MousePos;
        } else {
            orbit.pan = io.KeyShift;
            const double dx = double(io.MousePos.x) - double(orbit.last.x);
            const double dy = double(io.MousePos.y) - double(orbit.last.y);
            orbit.last = io.MousePos;
            if ((dx != 0.0 || dy != 0.0) && std::isfinite(dx) && std::isfinite(dy)) {
                OrbitStep step{};
                for (int axis = 0; axis < 3; ++axis)
                    step.pivot[axis] = orbit.pivot[axis];
                step.has_pivot = true;
                CameraPose pose = state.pose;
                if (orbit.pan) {
                    const SourceAxes axes = source_axes(pose[3], pose[4], pose[5]);
                    double depth = 0;
                    for (int axis = 0; axis < 3; ++axis)
                        depth += (orbit.pivot[axis] - pose[std::size_t(axis)]) *
                                 axes.forward[std::size_t(axis)];
                    const double units =
                        orbit_pan_units(depth, state.horizontal_fov, double(io.DisplaySize.x));
                    orbit_pan_vector(pose, dx, dy, units, step.pan);
                } else {
                    const double rate = kOrbitDegreesPerPixel / double(std::max(scale, .25f)) *
                                        (io.KeyCtrl ? .25 : 1.);
                    step.yaw = -dx * rate;
                    step.pitch = dy * rate;
                    step.aim = 1. - std::exp(-double(std::clamp(io.DeltaTime, 0.f, .1f)) / .2);
                }
                if (editor_request_orbit(step))
                    for (int axis = 0; axis < 3; ++axis)
                        orbit.pivot[axis] += step.pan[axis];
            }
        }
    }
    if (camera_live && io.MouseWheel != 0.0f && !over_chrome && !gesture &&
        (sandbox.selected < scene_count || rail_rig_drawer_open() || orbit.active)) {
        OrbitStep step{};
        if (orbit.active) {
            for (int axis = 0; axis < 3; ++axis)
                step.pivot[axis] = orbit.pivot[axis];
        } else {
            orbit_pivot(state, sandbox, scene, scene_count, step.pivot);
            for (int axis = 0; axis < 3; ++axis)
                orbit.pivot[axis] = step.pivot[axis];
        }
        step.has_pivot = true;
        const double rate = io.KeyCtrl ? .25 : io.KeyShift ? 2.5 : 1.;
        step.zoom = orbit_zoom_factor(double(io.MouseWheel), rate);
        if (editor_request_orbit(step))
            io.MouseWheel = 0.0f;
    }
}

void OverlayPanel::update_viewport_fly(const EditorSnapshot& state, bool over_chrome,
                                       bool cancel) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    auto& fly = sandbox.fly;
    auto& io = ImGui::GetIO();
    const bool panel_view = state.enabled && state.ready && state.paused && !state.playing &&
                            state.focused && !state.attach_preview && !state.bone_picker &&
                            !state.object_picker && state.owner == EditorOwner::Panel &&
                            state.horizontal_fov > 1 && !rail_picker_mode_ &&
                            !editor_recording_locks_cameras(editor_recording_status().state);
    const auto release_probe = [&] {
        if (fly.dz_probe)
            weather_runtime::clear_surface_probe();
        fly.dz_probe = false;
        fly.dz_probe_since = 0;
        fly.dz_refine = false;
    };
    const auto stop = [&] {
        fly.active = false;
        fly.pending = false;
        fly.handoff_sent = false;
        fly.dz_locked = false;
        release_probe();
    };
    const bool other_gesture = sandbox.drag_active || sandbox.gizmo.active ||
                               sandbox.ring.active || sandbox.ik_drag.active ||
                               sandbox.orbit.active || sandbox.orbit.pending ||
                               pip_interaction_active();
    if (!panel_view || cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || other_gesture ||
        !ImGui::IsMouseDown(1) || ImGui::IsMouseDown(0) || ImGui::IsMouseDown(2) ||
        io.WantTextInput) {
        stop();
        return;
    }
    if (!fly.active && !fly.pending) {
        const bool dock_busy = anim_.drag != 0 || anim_.pan_button >= 0 || anim_.bar_drag != 0 ||
                               anim_.vbar_drag;
        if (!ImGui::IsMouseClicked(1) || over_chrome || dock_busy || ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            return;
        fly.pending = true;
        if (!state.manual_active && !state.busy && !fly.handoff_sent &&
            editor_enqueue(EditorAction::Panel, 2))
            fly.handoff_sent = true;
    }
    const bool camera_live = state.manual_active && !state.busy;
    if (fly.pending && camera_live) {
        fly.pending = false;
        fly.handoff_sent = false;
        fly.active = true;
        fly.last = io.MousePos;
        double stale_x = 0, stale_y = 0;
        editor_consume_boundless_look_delta(stale_x, stale_y);
        // Flying away takes the camera back from the Anim lock.
        editor_set_anim_camera_lock(false);
    }
    if (!fly.active)
        return;
    if (!state.manual_active) {
        stop();
        return;
    }
    // No subject locked yet (or one locked before its center sample came):
    // keep the center-screen depth probe warm for the whole flight, so the
    // very first Shift + Scroll notch finds the depth under the crosshair
    // ready. No other gesture runs during a flight (any of them stops it), so
    // the probe is this flight's alone; `dz_probe_since` still marks its first
    // center request so a sample another feature left is never taken.
    if ((!fly.dz_locked || fly.dz_refine) && !state.busy && io.DisplaySize.x > 0 &&
        io.DisplaySize.y > 0) {
        weather_runtime::request_surface_probe(io.DisplaySize.x * .5f, io.DisplaySize.y * .5f,
                                               io.DisplaySize.x, io.DisplaySize.y);
        if (!fly.dz_probe) {
            fly.dz_probe = true;
            fly.dz_probe_since = weather_runtime::surface_probe_serial();
        }
    }
    // A subject locked on the selection or the fallback before the center
    // sample arrived re-projects once when it lands, so a fast first notch
    // never stays on 300 u or a pixel another feature probed.
    if (fly.dz_locked && fly.dz_refine) {
        const auto probe = weather_runtime::surface_probe_result();
        const std::uint64_t serial = weather_runtime::surface_probe_serial();
        double hit[3]{};
        for (int axis = 0; axis < 3; ++axis)
            hit[axis] = double(probe.world_pos[axis]);
        if (dolly_zoom_probe_fresh(probe.valid, probe.frame,
                                   std::max(fly.dz_probe_since, fly.dz_refine_after + 1),
                                   serial)) {
            dolly_zoom_refine(state.pose, hit, fly.dz_distance);
            release_probe();
        } else if (++fly.dz_refine_frames > kDollyZoomRefineFrames) {
            release_probe();
        }
    }
    if (io.MouseWheel != 0.0f) {
        if (io.KeyShift) {
            // Shift + Scroll: live Dolly Zoom about the locked subject; the
            // pace stays as it was. Scroll up narrows the lens and pulls back.
            if (!fly.dz_locked) {
                const auto probe = weather_runtime::surface_probe_result();
                const std::uint64_t serial = weather_runtime::surface_probe_serial();
                double hit[3]{};
                const bool fresh = fly.dz_probe && dolly_zoom_probe_fresh(probe.valid, probe.frame,
                                                                          fly.dz_probe_since, serial);
                for (int axis = 0; axis < 3; ++axis)
                    hit[axis] = double(probe.world_pos[axis]);
                const auto scene_ptr = editor_scene_sandbox_snapshot();
                const unsigned scene_count = std::min<unsigned>(
                    scene_ptr ? scene_ptr->count : 0u, unsigned(ss::kMaxItems));
                const bool has_selection = scene_ptr && sandbox.selected < scene_count;
                double picked[3]{};
                if (has_selection)
                    orbit_pivot(state, sandbox, *scene_ptr, scene_count, picked);
                fly.dz_distance = dolly_zoom_focus_distance(
                    state.pose, fresh ? hit : nullptr, has_selection ? picked : nullptr,
                    editor_dolly_zoom_distance());
                fly.dz_zoom = std::isfinite(state.pose[6]) && state.pose[6] > 0
                                  ? std::clamp(state.pose[6], 0.5, 4.0)
                                  : 1.0;
                fly.dz_locked = true;
                if (fresh) {
                    release_probe();
                } else {
                    // Keep probing: the center sample re-projects the subject
                    // once it answers a request made after this lock.
                    fly.dz_refine = fly.dz_probe;
                    fly.dz_refine_after = serial;
                    fly.dz_refine_frames = 0;
                }
            }
            const double factor = std::pow(.9, double(io.MouseWheel));
            double next_zoom = 0.0, next_distance = 0.0;
            if (dolly_zoom_plan(fly.dz_zoom, factor, fly.dz_distance, next_zoom,
                                next_distance) &&
                editor_request_dolly_zoom_step(factor, fly.dz_distance)) {
                fly.dz_zoom = next_zoom;
                fly.dz_distance = next_distance;
                ++fly.dz_steps;
            }
        } else {
            fly.speed =
                std::clamp(fly.speed * std::pow(1.25, double(io.MouseWheel)), 0.1, 10.0);
        }
        io.MouseWheel = 0.0f;
    }
    if (state.busy) {
        fly.last = io.MousePos;
        double stale_x = 0, stale_y = 0;
        editor_consume_boundless_look_delta(stale_x, stale_y);
        return;
    }
    const float scale = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    double dx = 0.0, dy = 0.0;
    if (!editor_consume_boundless_look_delta(dx, dy)) {
        dx = double(io.MousePos.x) - double(fly.last.x);
        dy = double(io.MousePos.y) - double(fly.last.y);
    }
    fly.last = io.MousePos;
    OrbitStep step{};
    CameraPose pose = state.pose;
    if ((dx != 0.0 || dy != 0.0) && std::isfinite(dx) && std::isfinite(dy)) {
        const double rate = kOrbitDegreesPerPixel * .75 / double(std::max(scale, .25f));
        step.has_pivot = true;
        for (int axis = 0; axis < 3; ++axis)
            step.pivot[axis] = pose[std::size_t(axis)];
        step.yaw = -dx * rate;
        step.pitch = dy * rate;
    }
    const double forward = (ImGui::IsKeyDown(ImGuiKey_W) ? 1.0 : 0.0) -
                           (ImGui::IsKeyDown(ImGuiKey_S) ? 1.0 : 0.0);
    const double right = (ImGui::IsKeyDown(ImGuiKey_D) ? 1.0 : 0.0) -
                         (ImGui::IsKeyDown(ImGuiKey_A) ? 1.0 : 0.0);
    const double up =
        ((ImGui::IsKeyDown(ImGuiKey_E) || ImGui::IsKeyDown(ImGuiKey_Space)) ? 1.0 : 0.0) -
        ((ImGui::IsKeyDown(ImGuiKey_Q) || io.KeyCtrl) ? 1.0 : 0.0);
    const double dt = std::clamp(double(io.DeltaTime), 0.0, .1);
    // Flying somewhere else picks a new subject: the next Shift + Scroll
    // notch locks again from the new spot.
    if (forward != 0.0 || right != 0.0 || up != 0.0) {
        fly.dz_locked = false;
        fly.dz_refine = false;
    }
    if ((forward != 0.0 || right != 0.0 || up != 0.0) && dt > 0.0) {
        const double base = std::isfinite(state.speed) && state.speed > 0 ? state.speed : 400.0;
        const double travel = base * fly.speed * (io.KeyShift ? 3.0 : 1.0) * dt;
        const SourceAxes axes = source_axes(pose[3], pose[4], pose[5]);
        double move[3]{};
        for (int axis = 0; axis < 3; ++axis)
            move[axis] = forward * axes.forward[std::size_t(axis)] +
                         right * axes.right[std::size_t(axis)];
        move[2] += up;
        const double length = std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]);
        if (length > 1e-9 && std::isfinite(length))
            for (int axis = 0; axis < 3; ++axis)
                step.pan[axis] = move[axis] / length * travel;
    }
    if (!step.empty() && editor_request_orbit(step))
        ++fly.steps;
}

void OverlayPanel::abandon_sandbox_gestures(bool camera) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    sandbox.drop_to_surface_req = false;
    sandbox.drop_wait_frames = 0;
    if (sandbox.drop_hide_active) {
        sandbox.drop_hide_active = false;
        if (!sandbox.gizmo.active && !sandbox.gizmo.override_active)
            scene_sandbox_runtime::clear_drag_override();
        weather_runtime::clear_surface_snapshot();
    }
    end_drag_preview(sandbox, false);
    sandbox.drag_active = false;
    sandbox.drag_distance_override = false;
    reset_sandbox_gizmo_and_rig_drags(sandbox, false, true);
    if (camera || !sandbox.fly.dz_probe)
        weather_runtime::clear_surface_probe();
    weather_runtime::clear_surface_snapshot();
    if (!camera)
        return;
    // The flight and the orbit lose the probe just cleared (and their button
    // state with the focus): a later frame starts them afresh instead of
    // resuming a half-locked Dolly Zoom on a probe nobody requests.
    sandbox.fly.active = sandbox.fly.pending = sandbox.fly.handoff_sent = false;
    sandbox.fly.dz_locked = sandbox.fly.dz_probe = sandbox.fly.dz_refine = false;
    sandbox.fly.dz_probe_since = 0;
    sandbox.orbit.active = sandbox.orbit.pending = sandbox.orbit.handoff_sent = false;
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
    sandbox_keys_mask_ = 0;
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    static const SceneSandboxConfig kEmptyScene{};
    const SceneSandboxConfig& scene = scene_ptr ? *scene_ptr : kEmptyScene;
    const bool published = scene_ptr != nullptr;
    const unsigned scene_count =
        std::min<unsigned>(published ? scene.count : 0u, scene_sandbox::kMaxItems);
    const double now = ImGui::GetTime();
    sync_sandbox_selection(scene, scene_count, published, now);
    const bool scene_drawer_open = rail_scene_drawer_open();
    const bool rig_mode = rail_rig_drawer_open();
    if (rig_mode && !sandbox.rig_drawer_seen)
        sandbox.rig_show_bone = true;
    sandbox.rig_drawer_seen = rig_mode;
    clip_browser_frame(d);
    const bool scene_page = sandbox.page == 1 || sandbox.page == 2;
    auto& io = ImGui::GetIO();
    const float scale = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    const float top = rail_stage_layout() ? 0.0f : 74 * scale;
    const float display_w = io.DisplaySize.x, display_h = io.DisplaySize.y;
    bool over_drawer = false;
    for (unsigned tab = 0; tab < kRailTabs; ++tab) {
        const ImVec4 rect = rail_drawer_rect(tab);
        if (rect.z - rect.x <= .5f || rect.w - rect.y <= .5f)
            continue;
        if (io.MousePos.x >= rect.x - 8 * scale && io.MousePos.x <= rect.z + 8 * scale &&
            io.MousePos.y >= rect.y - 8 * scale && io.MousePos.y <= rect.w + 8 * scale)
            over_drawer = true;
    }
    {
        const auto& active_sec = d.sections_for(rail_mode_ == 1 ? 1 : 0);
        if (active_sec.drag.active)
            over_drawer = true;
        for (std::size_t i = 0; i < RailDesignState::kKaraSectionCount; ++i) {
            const ImVec4 fr = active_sec.float_rects[i];
            if (fr.z - fr.x <= .5f || fr.w - fr.y <= .5f)
                continue;
            if (io.MousePos.x >= fr.x - 4 * scale && io.MousePos.x <= fr.z + 4 * scale &&
                io.MousePos.y >= fr.y - 4 * scale && io.MousePos.y <= fr.w + 4 * scale)
                over_drawer = true;
        }
    }
    if (io.MousePos.y < top)
        over_drawer = true;
    {
        const ImVec4 pip_rect = pip_window_rect();
        if (pip_rect.z > pip_rect.x && io.MousePos.x >= pip_rect.x - 4 * scale &&
            io.MousePos.x <= pip_rect.z + 4 * scale && io.MousePos.y >= pip_rect.y - 4 * scale &&
            io.MousePos.y <= pip_rect.w + 4 * scale)
            over_drawer = true;
        if (pip_interaction_active())
            over_drawer = true;
    }
    {
        const ImVec4 popup = clip_popup_rect();
        if (popup.z > popup.x && io.MousePos.x >= popup.x - 4 * scale &&
            io.MousePos.x <= popup.z + 4 * scale && io.MousePos.y >= popup.y - 4 * scale &&
            io.MousePos.y <= popup.w + 4 * scale)
            over_drawer = true;
    }
    if (fx_browser_open()) {
        const ImVec4 popup = fx_browser_rect(0);
        if (popup.z > popup.x && io.MousePos.x >= popup.x - 4 * scale &&
            io.MousePos.x <= popup.z + 4 * scale && io.MousePos.y >= popup.y - 4 * scale &&
            io.MousePos.y <= popup.w + 4 * scale)
            over_drawer = true;
    }
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        over_drawer = true;
    const ImVec4 transport = scene_transport_guard(state, io.DisplaySize, scale);
    const bool over_transport = io.MousePos.x >= transport.x && io.MousePos.x <= transport.z &&
                                io.MousePos.y >= transport.y && io.MousePos.y <= transport.w;
    if (over_transport || io.MousePos.y > display_h - 48 * scale)
        over_drawer = true;
    const bool in_scene = io.MousePos.x >= 0 && io.MousePos.x <= display_w &&
                          io.MousePos.y >= top && io.MousePos.y <= display_h && !over_drawer;
    const ImVec4 library = library_rect_;
    const bool over_library = library.z > library.x && library.w > library.y &&
                              io.MousePos.x >= library.x - 8 * scale &&
                              io.MousePos.x <= library.z + 8 * scale &&
                              io.MousePos.y >= library.y - 8 * scale &&
                              io.MousePos.y <= library.w + 8 * scale;
    const bool drag_scene = io.MousePos.x >= 0 && io.MousePos.x <= display_w &&
                            io.MousePos.y >= 0 && io.MousePos.y <= display_h && !over_library;

    update_viewport_fly(state, !in_scene, cancel_requested);
    update_viewport_orbit(state, !in_scene);

    // Universal Click-Hero-in-Viewport Picking (W1-10): mutually exclusive with
    // gizmo/rig drags, zero per-frame allocations, auto-cancels on Esc / RMB /
    // playback / focus loss, emits at most one ViewportPickCommit per session.
    weather_runtime::set_hero_pick_active(sandbox.viewport_pick.active());
    if (sandbox.viewport_pick.active()) {
        reset_sandbox_gizmo_and_rig_drags(sandbox, false, true);
        const bool abort_pick = cancel_requested || state.playing ||
                                state.owner != EditorOwner::Panel ||
                                (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ||
                                ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        if (abort_pick) {
            sandbox.viewport_pick.cancel();
            weather_runtime::set_hero_pick_active(false);
            weather_runtime::clear_surface_probe();
        } else {
            sandbox_pointer_consumed_ = true;
            EditorRoster roster{};
            const bool have_roster = editor_roster_snapshot(roster);
            if (have_roster && sandbox.viewport_pick.roster_sequence == 0)
                sandbox.viewport_pick.roster_sequence = roster.sequence;
            VisualizationView pview{};
            pview.width = double(display_w);
            pview.height = double(display_h);
            pview.horizontal_fov = state.horizontal_fov;
            pview.near_plane = 1.0;
            for (int ax = 0; ax < 7; ++ax)
                pview.pose[ax] = state.pose[ax];
            PickHit hit{};
            if (in_scene && display_w > 1.0f && display_h > 1.0f) {
                std::array<double, 3> ray_dir{};
                if (object_screen_ray(pview, double(io.MousePos.x), double(io.MousePos.y), ray_dir)) {
                    PickCandidate cands[kPickMaxCandidates]{};
                    std::size_t cand_n = 0;
                    if ((sandbox.viewport_pick.filter & kPickReplayHeroes) && have_roster) {
                        float h_origins[kEditorRosterPlayers][3]{};
                        std::uint32_t h_slots[kEditorRosterPlayers]{};
                        const std::uint32_t hn = weather_runtime::live_hero_poses(
                            h_origins, h_slots, kEditorRosterPlayers);
                        for (std::uint32_t hi = 0; hi < hn && cand_n < kPickMaxCandidates; ++hi) {
                            for (std::uint32_t ri = 0; ri < roster.count; ++ri) {
                                const auto& rp = roster.players[ri];
                                if (rp.entity_index != h_slots[hi])
                                    continue;
                                auto& c = cands[cand_n++];
                                c.kind = PickTargetKind::ReplayHero;
                                c.uid = kPickReplayUidBit | rp.entity_index;
                                c.roster_index = ri;
                                c.handle = rp.handle;
                                c.entity_index = rp.entity_index;
                                c.model = rp.model;
                                c.capsule_bottom[0] = double(h_origins[hi][0]);
                                c.capsule_bottom[1] = double(h_origins[hi][1]);
                                c.capsule_bottom[2] = double(h_origins[hi][2]);
                                c.capsule_top[0] = c.capsule_bottom[0];
                                c.capsule_top[1] = c.capsule_bottom[1];
                                c.capsule_top[2] = c.capsule_bottom[2] + 78.0;
                                c.radius = 24.0;
                                const char* hname = attach_hero_name(rp.model_path);
                                std::snprintf(c.label, sizeof(c.label), "%s",
                                              hname ? hname : "Hero");
                                std::snprintf(c.model_path, sizeof(c.model_path), "%s",
                                              rp.model_path);
                                break;
                            }
                        }
                    }
                    for (unsigned si = 0; si < scene_count && cand_n < kPickMaxCandidates; ++si) {
                        const auto& item = scene.items[si];
                        if (!item.visible())
                            continue;
                        PickTargetKind tk = PickTargetKind::None;
                        if (item.is_light && (sandbox.viewport_pick.filter & kPickStageLights))
                            tk = PickTargetKind::StageLight;
                        else if (item.rig() && (sandbox.viewport_pick.filter & kPickStageCharacters))
                            tk = PickTargetKind::StageCharacter;
                        else if (!item.is_light && !item.rig() &&
                                 (sandbox.viewport_pick.filter & kPickStageProps))
                            tk = PickTargetKind::StageProp;
                        if (tk == PickTargetKind::None)
                            continue;
                        auto& c = cands[cand_n++];
                        c.kind = tk;
                        c.uid = item.uid;
                        c.capsule_bottom[0] = double(item.position[0]);
                        c.capsule_bottom[1] = double(item.position[1]);
                        c.capsule_bottom[2] = double(item.position[2]);
                        c.capsule_top[0] = c.capsule_bottom[0];
                        c.capsule_top[1] = c.capsule_bottom[1];
                        const double sc = std::clamp(double(item.scale), 0.1, 20.0);
                        c.capsule_top[2] =
                            c.capsule_bottom[2] + (tk == PickTargetKind::StageCharacter ? 76.0 * sc : 0.0);
                        c.radius = std::max(18.0, 24.0 * sc);
                        std::snprintf(c.label, sizeof(c.label), "%s",
                                      item.name[0] ? item.name : "Object");
                    }
                    const double ray_o[3]{state.pose[0], state.pose[1], state.pose[2]};
                    if (!pick_nearest_candidate(ray_o, ray_dir.data(), cands, cand_n, hit) &&
                        (sandbox.viewport_pick.filter & kPickWorldSurfaceDepth)) {
                        weather_runtime::request_surface_probe(io.MousePos.x, io.MousePos.y,
                                                               display_w, display_h);
                        const auto sp = weather_runtime::surface_probe_result();
                        if (sp.valid)
                            pick_world_surface_hit(ray_o, sp.world_pos, hit);
                    }
                }
            }
            sandbox.viewport_pick.hovered = hit;
            {
                rail_kit::Scope kscope(d.kit);
                rail_kit::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_,
                                   rail_font_dpi_, rail_label_, rail_font_px_);
                rail_kit::SetScale(scale);
                const float toast_font_scale = rail_font_dpi_ > 0.f ? (scale / rail_font_dpi_) : 1.f;
                if (hit.valid) {
                    VisualizationPoint sp_pt{};
                    const std::array<double, 3> world_pt{hit.hit_world[0], hit.hit_world[1],
                                                         hit.hit_world[2]};
                    if (project_visualization_point(pview, world_pt, sp_pt)) {
                        auto* fg = ImGui::GetForegroundDrawList();
                        const float cx = float(sp_pt.x), cy = float(sp_pt.y), r = 18.0f * scale;
                        fg->AddCircle(ImVec2(cx, cy), r,
                                      rail_theme::U32(rail_theme::accent_default), 28,
                                      1.75f * scale);
                        fg->AddCircle(ImVec2(cx, cy), r - 2.0f * scale,
                                      IM_COL32(255, 255, 255, 190), 28, 1.0f * scale);
                        char tip[128];
                        if (hit.kind == PickTargetKind::WorldSurface)
                            std::snprintf(tip, sizeof(tip), "Surface \xC2\xB7 %.0f u", hit.distance);
                        else
                            std::snprintf(tip, sizeof(tip), "%s \xC2\xB7 %s \xC2\xB7 %.0f u",
                                          hit.label, pick_anchor_label(hit.anchor), hit.distance);
                        rail_kit::ViewportBadge(
                            fg, ImVec2(cx + r + 8.0f * scale, cy - 11.0f * scale), tip);
                    }
                }
                char banner[160];
                std::snprintf(banner, sizeof(banner),
                              "Click a target to %s \xC2\xB7 Esc or Right-click to cancel",
                              pick_intent_label(sandbox.viewport_pick.intent));
                const bool cancel_btn = rail_kit::ToastBanner(
                    "##viewport-pick-hud", banner, "Cancel",
                    ImVec2(display_w * 0.5f, top + 14.0f * scale), toast_font_scale);
                if (cancel_btn) {
                    sandbox.viewport_pick.cancel();
                    weather_runtime::set_hero_pick_active(false);
                    weather_runtime::clear_surface_probe();
                    return;
                }
            }
            if (in_scene && !io.WantCaptureMouse &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hit.valid) {
                const bool roster_stale =
                    hit.kind == PickTargetKind::ReplayHero && have_roster &&
                    sandbox.viewport_pick.roster_sequence != 0 &&
                    roster.sequence != sandbox.viewport_pick.roster_sequence;
                if (!roster_stale) {
                    double packed = 0.0;
                    CameraPose commit_pose{};
                    if (pack_pick_commit(sandbox.viewport_pick.intent, hit,
                                         sandbox.viewport_pick.context_uid,
                                         sandbox.viewport_pick.roster_sequence, packed,
                                         commit_pose)) {
                        d.send(EditorAction::ViewportPickCommit, packed, &commit_pose);
                    }
                }
                sandbox.viewport_pick.cancel();
                weather_runtime::set_hero_pick_active(false);
                weather_runtime::clear_surface_probe();
            }
            return;
        }
    }
    // Pilot a Light (B-05): while active, stream the live camera pose into the
    // piloted light's drag override at frame rate and commit in one Undo step on exit.
    if (sandbox.pilot_light_uid != 0) {
        unsigned pilot_idx = ~0u;
        for (unsigned i = 0; i < scene_count; ++i) {
            if (scene.items[i].uid == sandbox.pilot_light_uid && scene.items[i].is_light &&
                !scene.items[i].attach_camera()) {
                pilot_idx = i;
                break;
            }
        }
        const auto pilot_collab = editor_collab_snapshot();
        const bool pilot_blocked =
            pilot_collab && (pilot_collab->view_only() ||
                             (!pilot_collab->host() &&
                              pilot_collab->editing(sandbox.pilot_light_uid) != nullptr));
        if (pilot_idx == ~0u || state.playing || !state.ready || pilot_blocked) {
            sandbox.pilot_light_uid = 0;
            sandbox.pilot_light_index = ~0u;
            scene_sandbox_runtime::clear_drag_override();
        } else {
            sandbox.pilot_light_index = pilot_idx;
            const auto& light_item = scene.items[pilot_idx];
            float ppos[3] = {float(state.pose[0]), float(state.pose[1]), float(state.pose[2])};
            float pang[3] = {float(state.pose[3]), float(state.pose[4]), float(state.pose[5])};
            scene_sandbox_runtime::set_drag_override(light_item.uid, ppos, pang, light_item.scale);
            const bool exit_key =
                !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            bool exit_clicked = false;
            const char* light_name = light_item.name[0] ? light_item.name : "Light";
            char banner[160];
            std::snprintf(banner, sizeof(banner),
                          "Piloting %s \xC2\xB7 RMB fly / MMB orbit to aim \xC2\xB7 Esc to commit",
                          light_name);
            {
                rail_kit::Scope kscope(d.kit);
                rail_kit::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_,
                                   rail_font_dpi_, rail_label_, rail_font_px_);
                rail_kit::SetScale(scale);
                const float toast_font_scale = rail_font_dpi_ > 0.f ? (scale / rail_font_dpi_) : 1.f;
                exit_clicked = rail_kit::ToastBanner(
                    "##pilot-light-hud", banner, "Exit Pilot",
                    ImVec2(display_w * 0.5f, top + 14.0f * scale), toast_font_scale);
            }
            if (exit_key || exit_clicked) {
                CameraPose commit = state.pose;
                commit[6] = double(light_item.scale);
                editor_enqueue(EditorAction::SceneSandboxTransform, double(pilot_idx), &commit);
                sandbox.pilot_light_uid = 0;
                sandbox.pilot_light_index = ~0u;
                scene_sandbox_runtime::clear_drag_override();
            }
        }
    }
    const bool studio_modal_open =
        studio_palette_open_ || studio_settings_open_ || studio_collab_open_;

    // Interactive Map Pieces & Click-to-Mute Map Lamps (DLYMAP01):
    // Works in BOTH Replay and Stage modes even when the sandbox scene is empty.
    bool map_gizmo_owns_keys = false;
    {
        const auto map_edit = editor_map_edit_snapshot();
        const bool map_piece_pick = map_edit && map_edit->piece_pick_mode;
        const bool map_lamp_pick = map_edit && map_edit->lamp_pick_mode;
        const map_edit_wire::Row* map_sel =
            (map_edit && map_edit->selected_row() &&
             map_edit->selected_row()->kind == map_edit_wire::kKindPiece)
                ? map_edit->selected_row()
                : nullptr;
        auto& mg = sandbox.map_gizmo;
        const bool map_viewport_on =
            state.ready && !state.playing && state.horizontal_fov > 1.0 && !rail_picker_mode_ &&
            !studio_modal_open && !camera_preview_clean() && !sandbox.viewport_pick.active() &&
            !sandbox.fly.active && !sandbox.orbit.active &&
            (map_piece_pick || map_lamp_pick || mg.active ||
             (map_sel != nullptr && rail_selected_ == int(kRailTabMap)));
        if (!map_viewport_on || cancel_requested) {
            mg.active = false;
            mg.modal = false;
            mg.moved_3px = false;
            mg.hover_valid = false;
            mg.hover_axis = -1;
        } else {
            VisualizationView mview{};
            mview.pose = state.pose;
            mview.horizontal_fov = state.horizontal_fov;
            mview.width = double(display_w);
            mview.height = double(display_h);
            mview.near_plane = 1.0;

            ImDrawList* mdl = ImGui::GetBackgroundDrawList();
            k::Scope mk_scope(d.kit);
            k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_,
                        rail_font_dpi_, rail_label_, rail_font_px_);
            k::SetScale(scale);

            auto draw_wire_aabb = [&](const float mn[3], const float mx[3], ImU32 col,
                                      float thickness, ImU32 fill_col = 0) {
                const Vec3 c[8]{
                    {mn[0], mn[1], mn[2]}, {mx[0], mn[1], mn[2]}, {mx[0], mx[1], mn[2]},
                    {mn[0], mx[1], mn[2]}, {mn[0], mn[1], mx[2]}, {mx[0], mn[1], mx[2]},
                    {mx[0], mx[1], mx[2]}, {mn[0], mx[1], mx[2]},
                };
                ImVec2 spts[8]{};
                bool ok[8]{};
                for (int i = 0; i < 8; ++i)
                    ok[i] = project_world(mview, c[i], spts[i]);
                if (fill_col) {
                    static constexpr int kFaces[6][4]{
                        {0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4},
                        {2, 3, 7, 6}, {1, 2, 6, 5}, {0, 3, 7, 4},
                    };
                    for (const auto& f : kFaces)
                        if (ok[f[0]] && ok[f[1]] && ok[f[2]] && ok[f[3]])
                            mdl->AddQuadFilled(spts[f[0]], spts[f[1]], spts[f[2]], spts[f[3]],
                                               fill_col);
                }
                static constexpr int kEdges[12][2]{
                    {0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
                    {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7},
                };
                for (const auto& e : kEdges)
                    if (ok[e[0]] && ok[e[1]])
                        mdl->AddLine(spts[e[0]], spts[e[1]], col, thickness);
            };

            auto pack_size3 = [](const float sz[3]) -> double {
                const double sx = std::clamp(std::round(double(std::abs(sz[0]))), 0.0, 65535.0);
                const double sy = std::clamp(std::round(double(std::abs(sz[1]))), 0.0, 65535.0);
                const double szz = std::clamp(std::round(double(std::abs(sz[2]))), 0.0, 65535.0);
                return sx + sy * 65536.0 + szz * 4294967296.0;
            };

            // 1) Active Map Piece 3D Gizmo / Modal G-R-S drag.
            if (mg.active && (!map_sel || map_sel->uid != mg.uid)) {
                mg.active = false;
                mg.modal = false;
                mg.moved_3px = false;
            }
            bool map_gizmo_consumed = false;
            if (mg.active && map_sel) {
                sandbox_pointer_consumed_ = true;
                map_gizmo_consumed = true;
                const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
                if (mods.bits() != mg.mods) {
                    mg.mods = mods.bits();
                    mg.base_mouse = io.MousePos;
                    for (int a = 0; a < 7; ++a)
                        mg.base[a] = mg.live[a];
                }
                const auto cancel_map_drag = [&] {
                    mg.active = false;
                    mg.modal = false;
                    mg.moved_3px = false;
                };
                const auto commit_map_drag = [&] {
                    d.send_pose(EditorAction::MapEditAction, double(map_edit_wire::kOpTransform),
                                {mg.live[0], mg.live[1], mg.live[2], mg.live[3], mg.live[4],
                                 mg.live[5], std::clamp(mg.live[6], 0.05, 20.0)});
                    mg.active = false;
                    mg.modal = false;
                    mg.moved_3px = false;
                };
                const float move_px =
                    std::hypot(io.MousePos.x - mg.base_mouse.x, io.MousePos.y - mg.base_mouse.y);
                if (move_px >= 3.0f * scale)
                    mg.moved_3px = true;

                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                    (mg.modal && ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
                    escape_handled_frame_ = ImGui::GetFrameCount();
                    cancel_map_drag();
                } else if (mg.modal &&
                           (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                            ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                            ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
                    commit_map_drag();
                } else if (!mg.modal && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    commit_map_drag();
                } else {
                    if (mg.modal && !io.WantTextInput) {
                        if (mg.mode != 2) {
                            sandbox_keys_mask_ |= (1u << unsigned(SceneKey::AxisX)) |
                                                  (1u << unsigned(SceneKey::AxisY)) |
                                                  (1u << unsigned(SceneKey::AxisZ));
                        }
                        auto toggle_axis = [&](int ax) {
                            mg.axis = (mg.axis == ax) ? -1 : ax;
                            mg.base_mouse = io.MousePos;
                            for (int a = 0; a < 7; ++a)
                                mg.live[a] = mg.base[a] = mg.start[a];
                            mg.turn = 0.0;
                        };
                        if (scene_chord_pressed(SceneKey::AxisX, true))
                            toggle_axis(0);
                        else if (scene_chord_pressed(SceneKey::AxisY, true))
                            toggle_axis(1);
                        else if (scene_chord_pressed(SceneKey::AxisZ, true))
                            toggle_axis(2);
                    }
                    const double rate = scrub::GizmoRate(mods);
                    const double dx = (double(io.MousePos.x) - double(mg.base_mouse.x)) * rate;
                    const double dy = (double(io.MousePos.y) - double(mg.base_mouse.y)) * rate;
                    const Vec3 origin{mg.base[0], mg.base[1], mg.base[2]};
                    if (mg.mode == 0) {
                        if (mg.axis >= 0 && mg.axis < 3) {
                            Vec3 ax{};
                            ax[std::size_t(mg.axis)] = 1.0;
                            Vec3 delta{};
                            if (object_move_along_axis(mview, origin, ax, dx, dy, delta)) {
                                for (int c = 0; c < 3; ++c)
                                    mg.live[c] = mg.base[c] + delta[c];
                                if (mods.snap)
                                    mg.live[mg.axis] =
                                        scrub::Snap(mg.live[mg.axis], scrub::kGizmoSnapMove);
                            }
                        } else {
                            Vec3 delta{};
                            if (object_move_in_view_plane(mview, origin, dx, dy, delta)) {
                                for (int c = 0; c < 3; ++c)
                                    mg.live[c] = mg.base[c] + delta[c];
                            }
                        }
                    } else if (mg.mode == 1) {
                        ImVec2 ctr{};
                        if (project_world(mview, origin, ctr)) {
                            const double ang = std::atan2(-(double(io.MousePos.y) - double(ctr.y)),
                                                          double(io.MousePos.x) - double(ctr.x));
                            const double step = std::remainder(ang - mg.prev_angle, 6.283185307179586);
                            mg.prev_angle = ang;
                            mg.turn += step * (180.0 / 3.14159265358979323846) * rate;
                            double deg = mg.turn;
                            if (mods.snap)
                                deg = scrub::Snap(deg, 15.0);
                            const int rot_comp =
                                mg.axis == 0 ? 5 : mg.axis == 1 ? 3 : 4; // X=Roll, Y=Pitch, Z/free=Yaw
                            for (int a = 3; a < 6; ++a)
                                mg.live[a] = mg.base[a];
                            mg.live[rot_comp] = mg.base[rot_comp] + deg;
                        }
                    } else if (mg.mode == 2) {
                        ImVec2 ctr{};
                        if (project_world(mview, origin, ctr)) {
                            const double cur_d = std::hypot(double(io.MousePos.x) - double(ctr.x),
                                                            double(io.MousePos.y) - double(ctr.y));
                            const double base_d = std::max(24.0 * double(scale), mg.start_distance);
                            double ratio = std::clamp(cur_d / base_d, 0.05, 20.0);
                            double sc = std::clamp(mg.base[6] * ratio, 0.05, 20.0);
                            if (mods.snap)
                                sc = std::clamp(scrub::Snap(sc, 0.25), 0.05, 20.0);
                            mg.live[6] = sc;
                        }
                    }
                    // Show calm Kara modal HUD badge during modal transform.
                    if (mg.modal) {
                        static constexpr const char* kModes[3]{"Move", "Rotate", "Scale"};
                        static constexpr const char* kAx[3]{"X", "Y", "Z"};
                        char hud[128];
                        if (mg.axis >= 0 && mg.axis < 3)
                            std::snprintf(hud, sizeof(hud),
                                          "Map %s (%s) \xC2\xB7 Click or Enter to confirm \xC2\xB7 Esc to cancel",
                                          kModes[std::clamp(mg.mode, 0, 2)], kAx[mg.axis]);
                        else
                            std::snprintf(hud, sizeof(hud),
                                          "Map %s \xC2\xB7 X/Y/Z axis \xC2\xB7 Click to confirm \xC2\xB7 Esc to cancel",
                                          kModes[std::clamp(mg.mode, 0, 2)]);
                        const float tf = rail_font_dpi_ > 0.f ? (scale / rail_font_dpi_) : 1.f;
                        if (k::ToastBanner("##map-gizmo-hud", hud, "Cancel",
                                           ImVec2(display_w * 0.5f, top + 14.0f * scale), tf))
                            cancel_map_drag();
                    }
                }
            }

            // 2) Draw selected map piece 3D wireframe bounding box & 3D Move/Rotate/Scale/All gizmo
            //    matching Stage model tool controls (sandbox.tool + G/R/S/T + X/Y/Z).
            mg.hover_axis = -1;
            int hover_map_ring = -1;
            bool hover_map_center = false;
            if (map_sel) {
                map_gizmo_owns_keys = true;
#ifdef _WIN32
                const bool map_sel_movable =
                    map_edit_runtime::is_piece_movable(map_sel->piece_key);
#else
                const bool map_sel_movable = true;
#endif
                const bool dragging_this = mg.active && mg.uid == map_sel->uid;
                const double cur_pos[3]{
                    dragging_this ? mg.live[0] : double(map_sel->pos[0]),
                    dragging_this ? mg.live[1] : double(map_sel->pos[1]),
                    dragging_this ? mg.live[2] : double(map_sel->pos[2]),
                };
                const double cur_scale =
                    std::clamp(dragging_this ? mg.live[6] : double(map_sel->scale), 0.05, 20.0);
                const float hx = std::max(12.0f, map_sel->orig_size[0] * 0.5f) * float(cur_scale);
                const float hy = std::max(12.0f, map_sel->orig_size[1] * 0.5f) * float(cur_scale);
                const float hz = std::max(12.0f, map_sel->orig_size[2] * 0.5f) * float(cur_scale);
                const float mn[3]{float(cur_pos[0]) - hx, float(cur_pos[1]) - hy,
                                  float(cur_pos[2]) - hz};
                const float mx[3]{float(cur_pos[0]) + hx, float(cur_pos[1]) + hy,
                                  float(cur_pos[2]) + hz};
                ImVec4 box_col = map_sel_movable ? t::accent_default : t::key_gold;
                box_col.w = map_sel->hidden ? 0.45f : 0.92f;
                draw_wire_aabb(mn, mx, t::U32(box_col), 1.85f * scale);

                const bool map_keys_ready =
                    !mg.active && in_scene && !ImGui::IsMouseDown(0) &&
                    !ImGui::IsMouseDown(1) && !ImGui::IsMouseDown(2) && !io.WantTextInput &&
                    !ImGui::IsAnyItemActive() &&
                    !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
                    state.owner == EditorOwner::Panel && !state.busy && !sandbox.busy() &&
                    !sandbox.fly.pending && !sandbox.orbit.active && anim_.drag == 0 &&
                    anim_.pan_button < 0 && anim_.bar_drag == 0 && !anim_.vbar_drag;
                if (!map_sel_movable && map_keys_ready && !io.KeyCtrl && !io.KeyAlt &&
                    !io.KeyShift &&
                    (ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
                     ImGui::IsKeyPressed(ImGuiKey_H, false))) {
                    d.send_pose(EditorAction::MapEditAction,
                                double(map_edit_wire::kOpSetHidden),
                                {double(map_sel->uid), map_sel->hidden ? 0.0 : 1.0});
                }

                const Vec3 origin{cur_pos[0], cur_pos[1], cur_pos[2]};
                ImVec2 screen_origin{};
                if (map_sel_movable && project_world(mview, origin, screen_origin)) {
                    const float gizmo_mult = std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f);
                    const float gscale = scale * gizmo_mult;
                    const double length = gizmo_axis_world_length_scaled(
                        mview, cur_pos, scale, gizmo_mult, sandbox.gizmo_constant_screen);
                    const std::array<Vec3, 3> axes{Vec3{length, 0, 0}, Vec3{0, length, 0},
                                                   Vec3{0, 0, length}};
                    const std::array<ImVec4, 3> colours{t::curve_x, t::curve_y, t::curve_z};
                    const int tool_mode = dragging_this ? mg.mode : std::clamp(sandbox.tool, 0, 3);
                    const bool show_rings = (tool_mode == 1 || tool_mode == 3);

                    const float cdx = io.MousePos.x - screen_origin.x;
                    const float cdy = io.MousePos.y - screen_origin.y;
                    const float cdist = std::hypot(cdx, cdy);

                    constexpr int kRingSegs = 40;
                    ImVec2 ring_pts[3][kRingSegs + 1]{};
                    bool ring_ok[3][kRingSegs + 1]{};
                    if (show_rings) {
                        const double ring_r = length * 0.82;
                        float best_ring_sq = (8.5f * gscale) * (8.5f * gscale);
                        for (int r_axis = 0; r_axis < 3; ++r_axis) {
                            const int u_ax = (r_axis + 1) % 3;
                            const int v_ax = (r_axis + 2) % 3;
                            for (int k_i = 0; k_i <= kRingSegs; ++k_i) {
                                const double a =
                                    (double(k_i) / double(kRingSegs)) * 6.283185307179586;
                                Vec3 pt = origin;
                                pt[std::size_t(u_ax)] += std::cos(a) * ring_r;
                                pt[std::size_t(v_ax)] += std::sin(a) * ring_r;
                                ring_ok[r_axis][k_i] =
                                    project_world(mview, pt, ring_pts[r_axis][k_i]);
                                if (k_i > 0 && ring_ok[r_axis][k_i - 1] && ring_ok[r_axis][k_i] &&
                                    !mg.active && in_scene && cdist > kGizmoCentreRadius * gscale) {
                                    const float dsq = segment_distance_sq(
                                        io.MousePos, ring_pts[r_axis][k_i - 1],
                                        ring_pts[r_axis][k_i]);
                                    if (dsq <= best_ring_sq) {
                                        best_ring_sq = dsq;
                                        hover_map_ring = r_axis;
                                    }
                                }
                            }
                        }
                    }

                    float best_sq = (kGizmoAxisBand * gscale) * (kGizmoAxisBand * gscale);
                    ImVec2 tips[3]{};
                    bool tip_ok[3]{};
                    for (int ax = 0; ax < 3; ++ax) {
                        const Vec3 tip{origin[0] + axes[ax][0], origin[1] + axes[ax][1],
                                       origin[2] + axes[ax][2]};
                        if (!project_world(mview, tip, tips[ax]))
                            continue;
                        tip_ok[ax] = true;
                        if (!mg.active && in_scene && cdist > kGizmoCentreRadius * gscale) {
                            const float dsq =
                                segment_distance_sq(io.MousePos, screen_origin, tips[ax]);
                            if (dsq <= best_sq) {
                                best_sq = dsq;
                                mg.hover_axis = ax;
                            }
                        }
                    }
                    if (tool_mode == 1 && hover_map_ring >= 0)
                        mg.hover_axis = -1;
                    else if (tool_mode == 3 && mg.hover_axis >= 0)
                        hover_map_ring = -1;

                    if (!mg.active && in_scene && cdist <= kGizmoCentreRadius * gscale &&
                        mg.hover_axis < 0 && hover_map_ring < 0)
                        hover_map_center = true;

                    if (show_rings) {
                        for (int r_axis = 0; r_axis < 3; ++r_axis) {
                            const bool r_lit =
                                (dragging_this && mg.mode == 1 && mg.axis == r_axis) ||
                                hover_map_ring == r_axis;
                            ImVec4 rc = r_lit ? t::text_primary : colours[std::size_t(r_axis)];
                            rc.w = r_lit ? 1.0f : 0.72f;
                            const ImU32 rcol = t::U32(rc);
                            const float rth = (r_lit ? 2.4f : 1.4f) * scale;
                            for (int k_i = 1; k_i <= kRingSegs; ++k_i) {
                                if (ring_ok[r_axis][k_i - 1] && ring_ok[r_axis][k_i])
                                    mdl->AddLine(ring_pts[r_axis][k_i - 1], ring_pts[r_axis][k_i],
                                                 rcol, rth);
                            }
                        }
                    }

                    for (int ax = 0; ax < 3; ++ax) {
                        if (!tip_ok[ax])
                            continue;
                        const bool lit = (dragging_this && mg.axis == ax && mg.mode != 1) ||
                                         mg.hover_axis == ax;
                        const ImU32 col = lit ? t::U32(t::text_primary) : t::U32(colours[std::size_t(ax)]);
                        const float th = (lit ? 2.4f : 1.5f) * std::max(scale, gscale * 0.85f);
                        mdl->AddLine(screen_origin, tips[ax], col, th);
                        if (tool_mode == 2) {
                            const float r = (lit ? 4.2f : 3.2f) * gscale;
                            mdl->AddRectFilled(ImVec2(tips[ax].x - r, tips[ax].y - r),
                                               ImVec2(tips[ax].x + r, tips[ax].y + r), col,
                                               1.0f * scale);
                        } else {
                            diamond(mdl, tips[ax], (lit ? 4.0f : 3.0f) * gscale, col);
                        }
                        if (lit) {
                            const char* ax_lbl = ax == 0 ? "X" : ax == 1 ? "Y" : "Z";
                            k::PaintText(mdl, k::Role::Small, ax_lbl,
                                         ImVec2(tips[ax].x + 7.0f * scale,
                                                tips[ax].y - 17.0f * scale),
                                         14, t::U32(t::text_primary));
                        }
                    }
                    const ImU32 ctr_ink = (hover_map_center || (dragging_this && mg.axis < 0))
                                              ? t::U32(t::text_primary)
                                              : t::U32(t::accent_default);
                    mdl->AddCircleFilled(screen_origin, (hover_map_center ? 5.0f : 3.5f) * gscale,
                                         ctr_ink, 16);
                    mdl->AddCircle(screen_origin, 11.0f * gscale, ctr_ink, 24, 1.4f * scale);

                    auto start_map_drag = [&](int mode, int axis, bool modal) {
                        mg.active = true;
                        mg.modal = modal;
                        mg.moved_3px = false;
                        mg.mode = mode;
                        mg.axis = axis;
                        mg.uid = map_sel->uid;
                        mg.piece_key = map_sel->piece_key;
                        mg.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
                        mg.base_mouse = mg.start_mouse = io.MousePos;
                        mg.turn = 0.0;
                        const double fx = double(io.MousePos.x) - double(screen_origin.x);
                        const double fy = double(io.MousePos.y) - double(screen_origin.y);
                        mg.prev_angle = std::atan2(-fy, fx);
                        mg.start_distance = std::hypot(fx, fy);
                        for (int c = 0; c < 3; ++c) {
                            mg.start[c] = mg.base[c] = mg.live[c] = double(map_sel->pos[c]);
                            mg.start[c + 3] = mg.base[c + 3] = mg.live[c + 3] =
                                double(map_sel->angles[c]);
                        }
                        mg.start[6] = mg.base[6] = mg.live[6] = double(map_sel->scale);
                    };

                    if (!mg.active && in_scene && !io.WantCaptureMouse &&
                        ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                        (hover_map_ring >= 0 || mg.hover_axis >= 0 || hover_map_center)) {
                        if (hover_map_ring >= 0) {
                            start_map_drag(1, hover_map_ring, false);
                        } else if (mg.hover_axis >= 0) {
                            const int drag_mode = (tool_mode == 3) ? 0 : tool_mode;
                            const int drag_axis = (drag_mode == 2) ? -1 : mg.hover_axis;
                            start_map_drag(drag_mode, drag_axis, false);
                        } else {
                            const int drag_mode = (tool_mode == 3) ? 0 : tool_mode;
                            start_map_drag(drag_mode, -1, false);
                        }
                        sandbox_pointer_consumed_ = true;
                        map_gizmo_consumed = true;
                    }

                    // Stage-parity G / R / S modal drag, T (All gizmo), and Del / H quick-hide.
                    // Strictly guarded against Right-Click WASD fly camera, mouse buttons, and popups.
                    if (map_keys_ready) {
                        sandbox_keys_mask_ |= (1u << unsigned(SceneKey::Move)) |
                                              (1u << unsigned(SceneKey::Rotate)) |
                                              (1u << unsigned(SceneKey::Scale));
                        if (scene_chord_pressed(SceneKey::Move, false)) {
                            sandbox.tool = 0;
                            d.map_piece_tool = 0;
                            start_map_drag(0, -1, true);
                        } else if (scene_chord_pressed(SceneKey::Rotate, false)) {
                            sandbox.tool = 1;
                            d.map_piece_tool = 1;
                            start_map_drag(1, -1, true);
                        } else if (scene_chord_pressed(SceneKey::Scale, false)) {
                            sandbox.tool = 2;
                            d.map_piece_tool = 2;
                            start_map_drag(2, -1, true);
                        } else if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                                   ImGui::IsKeyPressed(ImGuiKey_T, false)) {
                            sandbox.tool = 3;
                        } else if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                                   (ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
                                    ImGui::IsKeyPressed(ImGuiKey_H, false))) {
                            d.send_pose(EditorAction::MapEditAction,
                                        double(map_edit_wire::kOpSetHidden),
                                        {double(map_sel->uid), map_sel->hidden ? 0.0 : 1.0});
                        }
                    }
                }
            }

            // 3) Piece Pick Mode: visible 3D bounds for nearby selectable map objects +
            //    center-dot / raycast hover highlight + 1-click select.
            mg.hover_valid = false;
            if (map_piece_pick && !mg.active && display_w > 1.0f && display_h > 1.0f) {
                map_edit_runtime::VisiblePiece vis_pieces[64]{};
                std::size_t vis_n = 0;
#ifdef _WIN32
                const float cam_p[3]{float(state.pose[0]), float(state.pose[1]),
                                     float(state.pose[2])};
                const float cam_a[3]{float(state.pose[3]), float(state.pose[4]),
                                     float(state.pose[5])};
                vis_n = map_edit_runtime::snapshot_visible_pieces(
                    cam_p, cam_a, float(state.horizontal_fov), display_w, display_h, 2400.0f,
                    vis_pieces, std::size(vis_pieces));
#endif
                map_edit_runtime::PickedCandidate cand{};
                bool picked_hit = false;
                if (!map_gizmo_consumed && in_scene) {
                    int dot_hit = -1;
                    float best_dot_px = 14.0f * scale;
                    for (std::size_t vi = 0; vi < vis_n; ++vi) {
                        const auto& vp = vis_pieces[vi];
                        const float d_px = std::hypot(io.MousePos.x - vp.screen_x,
                                                      io.MousePos.y - vp.screen_y);
                        if (d_px <= best_dot_px) {
                            best_dot_px = d_px;
                            dot_hit = int(vi);
                        }
                    }
                    if (dot_hit >= 0) {
                        const auto& vp = vis_pieces[std::size_t(dot_hit)];
                        cand.piece_key = vp.piece_key;
                        cand.kind = map_edit_wire::kKindPiece;
                        cand.piece_class = vp.piece_class;
                        cand.part_count = 1;
                        cand.movable = vp.movable;
                        cand.is_light = false;
                        cand.scene_object = vp.scene_object;
                        for (int c = 0; c < 3; ++c) {
                            cand.orig_pos[c] = vp.orig_pos[c];
                            cand.orig_size[c] = vp.orig_size[c];
                            cand.mins[c] = vp.mins[c];
                            cand.maxs[c] = vp.maxs[c];
                        }
                        cand.hit_distance = vp.distance;
                        picked_hit = (cand.piece_key != 0u);
                    }
                    if (!picked_hit) {
                        std::array<double, 3> ray_dir{};
                        if (object_screen_ray(mview, double(io.MousePos.x), double(io.MousePos.y),
                                              ray_dir)) {
                            weather_runtime::request_surface_probe(io.MousePos.x, io.MousePos.y,
                                                                   display_w, display_h);
                            const auto sp = weather_runtime::surface_probe_result();
                            const float ray_o[3]{float(state.pose[0]), float(state.pose[1]),
                                                 float(state.pose[2])};
                            const float ray_d[3]{float(ray_dir[0]), float(ray_dir[1]),
                                                 float(ray_dir[2])};
                            const float depth_w[3]{sp.world_pos[0], sp.world_pos[1],
                                                   sp.world_pos[2]};
#ifdef _WIN32
                            picked_hit = map_edit_runtime::pick_piece_ray(
                                ray_o, ray_d, sp.valid, depth_w, cand);
#else
                            (void)ray_o;
                            (void)ray_d;
                            (void)depth_w;
#endif
                        }
                    }
                }

                // Draw crisp Kara 3D bounds + center markers for nearby selectable objects.
                const std::uint64_t sel_key = map_sel ? map_sel->piece_key : 0u;
                const std::uint64_t hov_key = picked_hit ? cand.piece_key : 0u;
                for (std::size_t vi = 0; vi < vis_n; ++vi) {
                    const auto& vp = vis_pieces[vi];
                    if (vp.piece_key == sel_key || vp.piece_key == hov_key)
                        continue;
                    const float fade =
                        std::clamp(1.0f - (vp.distance / 2400.0f) * 0.52f, 0.44f, 1.0f);
                    ImVec4 bc = vp.movable ? t::accent_default : t::key_gold;
                    bc.w = (vp.movable ? 0.62f : 0.40f) * fade;
                    draw_wire_aabb(vp.mins, vp.maxs, t::U32(bc),
                                   (vp.movable ? 1.35f : 1.15f) * scale);
                    const ImVec2 dpt(vp.screen_x, vp.screen_y);
                    const float drad = (vp.movable ? 3.4f : 2.7f) * scale;
                    mdl->AddCircleFilled(dpt, drad + 1.3f * scale,
                                         IM_COL32(12, 14, 18, int(170.0f * fade)), 12);
                    ImVec4 dc = bc;
                    dc.w = (vp.movable ? 0.94f : 0.78f) * fade;
                    mdl->AddCircleFilled(dpt, drad, t::U32(dc), 12);
                }

                if (picked_hit && cand.piece_key != 0u) {
                    mg.hover_valid = true;
                    mg.hover_key = cand.piece_key;
                    for (int c = 0; c < 3; ++c) {
                        mg.hover_mins[c] = cand.mins[c];
                        mg.hover_maxs[c] = cand.maxs[c];
                        mg.hover_orig_pos[c] = cand.orig_pos[c];
                        mg.hover_orig_size[c] = cand.orig_size[c];
                    }
                    ImVec4 hov_base = cand.movable ? t::accent_default : t::key_gold;
                    ImVec4 hov_fill = hov_base;
                    hov_fill.w = 0.09f;
                    draw_wire_aabb(cand.mins, cand.maxs, t::U32(hov_base), 2.1f * scale,
                                   t::U32(hov_fill));
                    const Vec3 ctr{0.5 * (double(cand.mins[0]) + double(cand.maxs[0])),
                                   0.5 * (double(cand.mins[1]) + double(cand.maxs[1])),
                                   0.5 * (double(cand.mins[2]) + double(cand.maxs[2]))};
                    ImVec2 ctr_s{};
                    if (project_world(mview, ctr, ctr_s)) {
                        mdl->AddCircleFilled(ctr_s, 3.6f * scale, t::U32(hov_base), 12);
                        mdl->AddCircle(ctr_s, 5.8f * scale, t::U32(t::text_primary), 12,
                                       1.2f * scale);
                    }
                    const char* cls_name =
                        cand.piece_class == map_edit_runtime::kPieceDynamicProp
                            ? "Dynamic prop"
                        : cand.piece_class == map_edit_runtime::kPieceInstancedProp
                            ? "Instanced prop"
                        : cand.piece_class == map_edit_runtime::kPieceClutter
                            ? "Map clutter"
                        : cand.piece_class == map_edit_runtime::kPieceArchitecture
                            ? "Baked map chunk"
                            : "Map prop";
                    constexpr float kHuToMeters = 0.0254f;
                    char badge_txt[112];
                    if (!cand.movable) {
                        std::snprintf(
                            badge_txt, sizeof(badge_txt),
                            "%s \xC2\xB7 %.1f\xC3\x97%.1f\xC3\x97%.1fm \xC2\xB7 Hide only",
                            cls_name, double(cand.orig_size[0] * kHuToMeters),
                            double(cand.orig_size[1] * kHuToMeters),
                            double(cand.orig_size[2] * kHuToMeters));
                    } else {
                        std::snprintf(
                            badge_txt, sizeof(badge_txt),
                            "%s \xC2\xB7 %.1f\xC3\x97%.1f\xC3\x97%.1fm \xC2\xB7 Click to edit",
                            cls_name, double(cand.orig_size[0] * kHuToMeters),
                            double(cand.orig_size[1] * kHuToMeters),
                            double(cand.orig_size[2] * kHuToMeters));
                    }
                    k::ViewportBadge(
                        ImGui::GetForegroundDrawList(),
                        ImVec2(io.MousePos.x + 16.0f * scale, io.MousePos.y - 12.0f * scale),
                        badge_txt);
                    if (!io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        // Default to Move on select just like Stage models; hotkeys (G/R/S/T)
                        // and the toolstrip can switch modes immediately afterward.
                        sandbox.tool = 0;
                        d.map_piece_tool = 0;
                        const double key_lo =
                            double(std::uint32_t(cand.piece_key & 0xFFFFFFFFu));
                        const double key_hi = double(std::uint32_t(cand.piece_key >> 32));
                        d.send_pose(EditorAction::MapEditAction,
                                    double(map_edit_wire::kOpSelectOrTouch),
                                    {key_lo, key_hi, double(map_edit_wire::kKindPiece),
                                     double(cand.orig_pos[0]), double(cand.orig_pos[1]),
                                     double(cand.orig_pos[2]), pack_size3(cand.orig_size)});
                        sandbox_pointer_consumed_ = true;
                    }
                }
            }

            // 4) Lamp Pick Mode markers (amber = lit, dim crossed = muted) + 1-click mute toggle.
            if (map_lamp_pick && !mg.active) {
                map_edit_runtime::VisibleLamp lamps[256]{};
                std::size_t lamp_n = 0;
#ifdef _WIN32
                const float cam_p[3]{float(state.pose[0]), float(state.pose[1]),
                                     float(state.pose[2])};
                const float cam_a[3]{float(state.pose[3]), float(state.pose[4]),
                                     float(state.pose[5])};
                lamp_n = map_edit_runtime::snapshot_visible_lamps(
                    cam_p, cam_a, float(state.horizontal_fov), display_w, display_h, 8192.0f,
                    lamps, std::size(lamps));
#endif
                int hovered_lamp = -1;
                float best_lamp_d = 16.0f * scale;
                for (std::size_t li = 0; li < lamp_n; ++li) {
                    const auto& lm = lamps[li];
                    bool muted = lm.muted;
                    if (map_edit) {
                        for (std::uint32_t ri = 0;
                             ri < map_edit->count && ri < map_edit_wire::kMaxEdits; ++ri) {
                            const auto& row = map_edit->rows[ri];
                            if (row.kind == map_edit_wire::kKindLamp &&
                                row.piece_key == lm.piece_key) {
                                muted = row.hidden;
                                break;
                            }
                        }
                    }
                    const ImVec2 pt(lm.screen_x, lm.screen_y);
                    const float d_px = std::hypot(io.MousePos.x - pt.x, io.MousePos.y - pt.y);
                    const bool hov = in_scene && d_px <= best_lamp_d;
                    if (hov) {
                        best_lamp_d = d_px;
                        hovered_lamp = int(li);
                    }
                    const float rad = (hov ? 9.5f : 7.5f) * scale;
                    ImVec4 fill = muted ? t::bg_surface : t::key_gold;
                    fill.w = muted ? 0.72f : 0.28f;
                    const ImU32 ring = t::U32(hov ? t::text_primary
                                                  : (muted ? t::text_dim : t::key_gold));
                    mdl->AddCircleFilled(pt, rad, t::U32(fill), 20);
                    mdl->AddCircle(pt, rad, ring, 20, (hov ? 2.0f : 1.5f) * scale);
                    if (muted) {
                        const float cr = rad * 0.65f;
                        mdl->AddLine(ImVec2(pt.x - cr, pt.y + cr), ImVec2(pt.x + cr, pt.y - cr),
                                     ring, 1.5f * scale);
                    } else {
                        mdl->AddCircleFilled(pt, 2.5f * scale, ring, 12);
                    }
                }
                if (lamp_n == 0) {
                    k::ViewportBadge(
                        ImGui::GetForegroundDrawList(),
                        ImVec2(display_w * 0.5f - 140.0f * scale, 92.0f * scale),
                        "No dynamic map lamps in view \xC2\xB7 baked lightmaps cannot be muted");
                }
                if (hovered_lamp >= 0) {
                    const auto& lm = lamps[std::size_t(hovered_lamp)];
                    bool muted = lm.muted;
                    if (map_edit) {
                        for (std::uint32_t ri = 0;
                             ri < map_edit->count && ri < map_edit_wire::kMaxEdits; ++ri) {
                            const auto& row = map_edit->rows[ri];
                            if (row.kind == map_edit_wire::kKindLamp &&
                                row.piece_key == lm.piece_key) {
                                muted = row.hidden;
                                break;
                            }
                        }
                    }
                    k::ViewportBadge(
                        ImGui::GetForegroundDrawList(),
                        ImVec2(lm.screen_x + 14.0f * scale, lm.screen_y - 11.0f * scale),
                        muted ? "Muted lamp \xC2\xB7 Click to unmute"
                              : "Map lamp \xC2\xB7 Click to mute");
                    if (!io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        const double key_lo = double(std::uint32_t(lm.piece_key & 0xFFFFFFFFu));
                        const double key_hi = double(std::uint32_t(lm.piece_key >> 32));
                        d.send_pose(EditorAction::MapEditAction,
                                    double(map_edit_wire::kOpToggleLampMute),
                                    {key_lo, key_hi, double(lm.pos[0]), double(lm.pos[1]),
                                     double(lm.pos[2]), double(lm.radius)});
                        sandbox_pointer_consumed_ = true;
                    }
                }
            }
            if (map_piece_pick || map_lamp_pick || mg.active)
                return;
        }
    }
    const bool allowed =
        state.ready && !state.playing && state.horizontal_fov > 1 && !rail_picker_mode_ &&
        !studio_modal_open &&
        ((scene_drawer_open && scene_page) ||
         (scene_count > 0 && !rail_other_drawer_open() &&
          (!scene_drawer_open || scene_page)));
    auto cancel_drop = [&] {
        sandbox.drop_to_surface_req = false;
        sandbox.drop_wait_frames = 0;
        if (sandbox.drop_hide_active) {
            sandbox.drop_hide_active = false;
            if (!sandbox.gizmo.active && !sandbox.gizmo.override_active)
                scene_sandbox_runtime::clear_drag_override();
            weather_runtime::clear_surface_snapshot();
        }
    };
    auto abandon = [&] { abandon_sandbox_gestures(); };
    {
        const auto collab = editor_collab_snapshot();
        if (collab && collab->view_only()) {
            if (sandbox.gizmo.active || sandbox.gizmo.modal || sandbox.ring.active ||
                sandbox.ik_drag.active || sandbox.bone_modal.active || sandbox.drag_active ||
                sandbox.drop_to_surface_req || sandbox.drop_hide_active)
                abandon_sandbox_gestures(false);
        }
    }
    if (cancel_requested) {
        abandon();
        cancel_anim_interaction();
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
        clear_drawer_drags(sandbox);
    }
    // Camera Preview (the Anim Camera lane's Cam lock) without Guides is a
    // clean shot: no markers, gizmos, light helpers, bones or IK diamonds, and
    // any held gesture ends. The orbit above still runs (and unlocks it).
    if (!allowed || camera_preview_clean()) {
        abandon_sandbox_gestures(false);
        update_collab_drag_lock(state);
        return;
    }
    update_collab_drag_lock(state);

    const float old_scale = panel_scale;
    panel_scale = scale;
    k::Scope scope(d.kit);
    k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_,
                rail_font_dpi_, rail_label_, rail_font_px_);
    k::SetScale(scale);
    // Peers' camera frustums, name tags and soft-lock rings sit on the stage,
    // under every card and gizmo.
    draw_collab_presence(state, 0);
    ImGui::PushFont(rail_font_);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##sandbox-scene", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
    ImGui::SetWindowFontScale(scale / rail_font_dpi_);
    ImGui::SetCursorPos(ImVec2(0, 0));
    ImGui::InvisibleButton("##sandbox-scene-hit", ImGui::GetWindowSize(),
                           ImGuiButtonFlags_MouseButtonLeft);
    const bool scene_hit_hovered = ImGui::IsItemHovered();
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
    const auto held_poses = editor_scene_rig_snapshot();
    const auto anim_timeline = editor_scene_anim_snapshot();
    const auto anim_now = scene_sandbox_runtime::anim_clock();
    const auto world_of = [&](const ss::Item& item, double out[7]) {
        double row[7] = {item.position[0], item.position[1], item.position[2], item.angles[0],
                         item.angles[1],   item.angles[2],   item.scale};
        if (anim_now.active && anim_timeline && anim_timeline->active())
            anim::move_row(anim_timeline.get(), item.uid, anim_now.time, row);
        rig::BoneTransform frame{};
        if (!held_frame(scene, scene_count, held_poses.get(), item.uid, frame) ||
            !held_to_world(frame, row, out))
            std::copy(row, row + 7, out);
    };
    const auto row_of = [&](std::uint32_t uid, const double world[7], double out[7]) {
        rig::BoneTransform frame{};
        if (!held_frame(scene, scene_count, held_poses.get(), uid, frame) ||
            !held_to_local(frame, world, out))
            std::copy(world, world + 7, out);
    };
    const auto begin_gizmo_drag = [&](const ss::Item& item, int mode, int axis, bool modal) {
        auto& g = sandbox.gizmo;
        const bool same_override = g.override_active && g.uid == item.uid;
        if (g.override_active && !same_override)
            clear_sandbox_override();
        g.active = true;
        g.modal = modal;
        g.mode = mode;
        g.axis = axis;
        if (modal) {
            g.trackball = false;
            g.surface_snap = g.surface_hit = false;
            g.start_mouse = io.MousePos;
        } else {
            g.moved_3px = false;
        }
        g.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
        g.uid = item.uid;
        g.base_mouse = io.MousePos;
        if (same_override) {
            for (int a = 0; a < 7; ++a)
                g.base[a] = g.override_pose[a];
        } else {
            world_of(item, g.base);
        }
        for (int a = 0; a < 7; ++a)
            g.live[a] = g.start[a] = g.base[a];
    };
    auto live_item = [&](const ss::Item& item) {
        ss::Item preview = item;
        const double* pose = nullptr;
        if (gizmo.uid == item.uid) {
            if (gizmo.active)
                pose = gizmo.live;
            else if (gizmo.override_active)
                pose = gizmo.override_pose;
        }
        double world[7];
        if (!pose) {
            world_of(item, world);
            pose = world;
        }
        for (int axis = 0; axis < 3; ++axis) {
            preview.position[axis] = float(pose[axis]);
            preview.angles[axis] = float(pose[axis + 3]);
        }
        preview.scale = float(pose[6]);
        return preview;
    };

    const auto find_item_index = [&](std::uint32_t uid) -> unsigned {
        for (unsigned i = 0; i < scene_count; ++i)
            if (scene.items[i].uid == uid)
                return i;
        return unsigned(scene_sandbox::kMaxItems);
    };
    struct ModalConfirm {
        bool rmb = false, lmb = false, enter = false;
    };
    const auto poll_modal_confirm = [&](ImGuiID id) -> ModalConfirm {
        ModalConfirm c{};
        c.rmb = ImGui::IsMouseClicked(ImGuiMouseButton_Right, ImGuiInputFlags_None, id);
        c.lmb = ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None, id);
        c.enter = ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, id) ||
                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, id);
        ImGui::SetKeyOwner(ImGuiKey_MouseLeft, id,
                           c.lmb ? ImGuiInputFlags_LockUntilRelease : ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_MouseRight, id,
                           c.rmb ? ImGuiInputFlags_LockUntilRelease : ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_Enter, id, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, id, ImGuiInputFlags_LockThisFrame);
        return c;
    };

    bool modal_click = false;
    if (gizmo.active) {
        if (!gizmo.moved_3px &&
            std::hypot(io.MousePos.x - gizmo.base_mouse.x, io.MousePos.y - gizmo.base_mouse.y) >=
                3.0f)
            gizmo.moved_3px = true;
        const unsigned index = find_item_index(gizmo.uid);
        Vec3 gizmo_walked{};
        if (index < scene_count && scene.items[index].rig()) {
            if (const auto info = scene_sandbox_runtime::rig_info(gizmo.uid);
                info && info->has_root_motion_offset) {
                for (int axis = 0; axis < 3; ++axis)
                    gizmo_walked[std::size_t(axis)] = double(info->root_motion_world[axis]);
            }
        }
        const auto cancel = [&] {
            if (gizmo.override_active)
                scene_sandbox_runtime::clear_drag_override();
            gizmo.active = false;
            gizmo.moved_3px = false;
            gizmo.modal = false;
            gizmo.trackball = false;
            gizmo.override_active = false;
            gizmo.override_until = -1;
            gizmo.override_seq = 0;
            if (gizmo.surface_snap)
                weather_runtime::clear_surface_snapshot();
            gizmo.surface_snap = gizmo.surface_hit = false;
        };
        // Every frame of a gesture: push the live pose to the runtime (a held
        // prop's offset on its bone).
        const auto push_live = [&] {
            double row[7];
            row_of(gizmo.uid, gizmo.live, row);
            if (gizmo.surface_snap && weather_runtime::surface_snapshot_pending())
                row[2] -= 16384.0;
            const float position[3] = {float(row[0]), float(row[1]), float(row[2])};
            const float angles[3] = {float(row[3]), float(row[4]), float(row[5])};
            scene_sandbox_runtime::set_drag_override(gizmo.uid, position, angles,
                                                     float(row[6]));
            gizmo.override_active = true;
        };
        const auto commit = [&] {
            double row[7];
            row_of(gizmo.uid, gizmo.live, row);
            CameraPose pose{};
            for (int axis = 0; axis < 7; ++axis)
                pose[axis] = row[axis];
            if (d.send(EditorAction::SceneSandboxTransform, double(index), &pose)) {
                sandbox.mirror_uid = gizmo.uid;
                for (int axis = 0; axis < 3; ++axis) {
                    sandbox.pose[axis] = row[axis];
                    sandbox.pose[axis + 3] = row[axis + 3];
                }
                sandbox.pose[6] = row[6];
                sandbox.pose_pending_until = now + 1;
                // Hold the override until the publication reflects the commit
                // (bounded to .35 s) so there is never a one-frame snap back.
                // The sequence pins the hold to the block the commit was based
                // on: any newer publication ends it immediately.
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.override_pose[axis] = gizmo.live[axis];
                gizmo.override_until = now + .35;
                gizmo.override_seq = scene.sequence;
                const float position[3] = {float(row[0]), float(row[1]), float(row[2])};
                const float angles[3] = {float(row[3]), float(row[4]), float(row[5])};
                scene_sandbox_runtime::set_drag_override(gizmo.uid, position, angles,
                                                         float(row[6]));
                gizmo.override_active = true;
            }
            gizmo.active = false;
            gizmo.moved_3px = false;
            gizmo.modal = false;
            gizmo.trackball = false;
            if (gizmo.surface_snap)
                weather_runtime::clear_surface_snapshot();
            gizmo.surface_snap = gizmo.surface_hit = false;
        };
        const auto apply_move = [&](const scrub::Mods& mods) {
            const bool snap_move = sandbox.snap_grid || mods.snap;
            if (io.MouseWheel != 0.0f) {
                const Vec3 camera{view.pose[0], view.pose[1], view.pose[2]};
                Vec3 held{gizmo.live[0] + gizmo_walked[0], gizmo.live[1] + gizmo_walked[1],
                          gizmo.live[2] + gizmo_walked[2]};
                if (object_push_pull_scaled(camera, held, double(io.MouseWheel),
                                            scrub::GizmoRate(mods), snap_move,
                                            double(ss::kPositionLimit))) {
                    for (int axis = 0; axis < 3; ++axis)
                        gizmo.live[axis] = std::clamp(held[axis] - gizmo_walked[axis],
                                                      -double(ss::kPositionLimit),
                                                      double(ss::kPositionLimit));
                    gizmo.base_mouse = io.MousePos;
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.live[axis];
                }
                consume_wheel();
            }
            const double factor = scrub::GizmoRate(mods);
            const double dx = (double(io.MousePos.x) - double(gizmo.base_mouse.x)) * factor;
            const double dy = (double(io.MousePos.y) - double(gizmo.base_mouse.y)) * factor;
            const Vec3 origin{gizmo.base[0] + gizmo_walked[0], gizmo.base[1] + gizmo_walked[1],
                              gizmo.base[2] + gizmo_walked[2]};
            double* live = gizmo.live;
            if (gizmo.axis >= 0 && gizmo.axis < 3) {
                Vec3 axis{};
                axis[std::size_t(gizmo.axis)] = 1.0;
                Vec3 delta{};
                if (object_move_along_axis(view, origin, axis, dx, dy, delta)) {
                    for (int component = 0; component < 3; ++component)
                        live[component] = gizmo.base[component] + delta[component];
                    if (snap_move)
                        live[gizmo.axis] = scrub::Snap(live[gizmo.axis], scrub::kGizmoSnapMove);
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
        };
        const auto surface_key = [&] {
            return gizmo.mode == 0 && ImGui::IsKeyDown(ImGuiKey_LeftAlt);
        };
        const auto gesture_mods = [&] {
            const bool alt = ImGui::GetKeyData(ImGuiMod_Alt)->Down;
            return scrub::FromKeys(io.KeyCtrl, io.KeyShift, alt && !surface_key());
        };
        // Move with Left Alt held: the origin lands on the depth surface (or
        // map ground) under the pointer, through the same drag-start snapshot
        // the Asset Browser's tile drops use; an X / Y / Z lock only takes that
        // component. With no surface under the pointer the plain move carries
        // on (Ctrl still fine). The anchors follow every snapped frame, so
        // pressing or releasing Left Alt never jumps.
        const auto move_frame = [&](const scrub::Mods& mods) {
            const bool want = surface_key();
            if (want != gizmo.surface_snap) {
                gizmo.surface_snap = want;
                gizmo.surface_hit = false;
                gizmo.surface_source = -1;
                gizmo.base_mouse = io.MousePos;
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.base[axis] = gizmo.live[axis];
                if (!want)
                    weather_runtime::clear_surface_snapshot();
            }
            if (!want) {
                apply_move(mods);
                return;
            }
            weather_runtime::begin_surface_snapshot(view.pose.data());
            Vec3 hit{};
            int source = 1;
            double snapped[3]{};
            const bool have_surface =
                in_scene && !weather_runtime::surface_snapshot_pending() &&
                surface_point_at(view, io.MousePos, hit, source, false) && source != 2;
            const double adjusted_hit[3]{hit[0] - gizmo_walked[0], hit[1] - gizmo_walked[1],
                                         hit[2] - gizmo_walked[2]};
            gizmo.surface_hit =
                have_surface &&
                ss::surface_snap_position(gizmo.live, adjusted_hit, gizmo.axis, snapped);
            gizmo.surface_source = gizmo.surface_hit ? source : -1;
            if (gizmo.surface_hit)
                for (int axis = 0; axis < 3; ++axis)
                    gizmo.surface_point[axis] = hit[axis];
            if (!gizmo.surface_hit) {
                apply_move(mods);
                return;
            }
            for (int axis = 0; axis < 3; ++axis)
                gizmo.live[axis] = snapped[axis];
            if (io.MouseWheel != 0.0f)
                consume_wheel();
            gizmo.base_mouse = io.MousePos;
            for (int axis = 0; axis < 7; ++axis)
                gizmo.base[axis] = gizmo.live[axis];
        };
        double scale_min = double(ss::kScaleMin);
        double scale_max = double(ss::kScaleMax);
        {
            rig::BoneTransform frame{};
            if (held_frame(scene, scene_count, held_poses.get(), gizmo.uid, frame) &&
                std::isfinite(frame.scale) && frame.scale > 1e-4f) {
                scale_min *= double(frame.scale);
                scale_max *= double(frame.scale);
            }
        }
        const ImGuiID hit_id = ImGui::GetID("##sandbox-scene-hit");
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::SetKeyOwner(ImGuiKey_Escape, hit_id, ImGuiInputFlags_LockThisFrame);
            cancel();
        } else if (index >= scene_count) {
            cancel();
        } else if (gizmo.modal) {
            // Blender-style modal transform: no button is held. The pointer
            // drives the live pose; X / Y / Z lock an axis (Move / Rotate), a
            // left click or Enter commits once, a right click or Escape
            // restores the start pose and sends nothing. Ctrl is fine; moving,
            // Left Alt snaps to the surface.
            const scrub::Mods mods = gesture_mods();
            if (mods.snap || surface_key())
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-gizmo-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            // Lock confirm/cancel buttons and Enter for this frame (and until
            // release on click) so downstream drawers, Kara fields, Anim dock
            // or keyboard-nav buttons under the pointer never also consume them.
            const ModalConfirm mc = poll_modal_confirm(hit_id);
            const bool rmb_clicked = mc.rmb, lmb_clicked = mc.lmb, enter_pressed = mc.enter;
            if (rmb_clicked) {
                cancel();
                modal_click = true;
            } else {
                int pressed_axis = -1;
                if (gizmo.mode != 2)
                    for (int axis = 0; axis < 3; ++axis)
                        if (scene_chord_pressed(
                                SceneKey(unsigned(SceneKey::AxisX) + unsigned(axis)), true))
                            pressed_axis = axis;
                const Vec3 pivot{gizmo.start[0] + gizmo_walked[0],
                                 gizmo.start[1] + gizmo_walked[1],
                                 gizmo.start[2] + gizmo_walked[2]};
                ImVec2 centre = gizmo.start_mouse;
                project_world(view, pivot, centre);
                const double from_x = double(io.MousePos.x) - double(centre.x);
                const double from_y = double(io.MousePos.y) - double(centre.y);
                const double distance = std::sqrt(from_x * from_x + from_y * from_y);
                // Rotate, R again: toggle the gimbal-free trackball (from the
                // start pose, any axis lock cleared).
                if (gizmo.mode == 1 && pressed_axis < 0 &&
                    scene_chord_pressed(SceneKey::Rotate, true)) {
                    const ImGuiKey rotate_key =
                        imgui_key_for_vk(editor_scene_key(SceneKey::Rotate).vk);
                    if (rotate_key != ImGuiKey_None)
                        ImGui::SetKeyOwner(rotate_key, hit_id, ImGuiInputFlags_LockThisFrame);
                    gizmo.trackball = !gizmo.trackball;
                    gizmo.axis = -1;
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.live[axis] = gizmo.start[axis];
                    const double start_angles[3]{gizmo.start[3], gizmo.start[4],
                                                 gizmo.start[5]};
                    const ss::Quat q = ss::quat_from_angles(start_angles);
                    gizmo.trackball_q[0] = q.w;
                    gizmo.trackball_q[1] = q.x;
                    gizmo.trackball_q[2] = q.y;
                    gizmo.trackball_q[3] = q.z;
                    gizmo.trackball_mouse = io.MousePos;
                    gizmo.prev_angle = std::atan2(-from_y, from_x);
                    gizmo.turn = 0;
                    gizmo.mods = mods.bits();
                }
                if (pressed_axis >= 0) {
                    // An axis lock leaves the trackball for that world axis.
                    if (gizmo.trackball) {
                        gizmo.trackball = false;
                        gizmo.prev_angle = std::atan2(-from_y, from_x);
                        gizmo.turn = 0;
                    }
                    const ImGuiKey axis_key = imgui_key_for_vk(
                        editor_scene_key(SceneKey(unsigned(SceneKey::AxisX) +
                                                  unsigned(pressed_axis)))
                            .vk);
                    if (axis_key != ImGuiKey_None)
                        ImGui::SetKeyOwner(axis_key, hit_id, ImGuiInputFlags_LockThisFrame);
                    // Lock (or, pressed again, free) the axis and re-anchor
                    // from the start: earlier off-axis travel snaps back onto
                    // the chosen axis.
                    gizmo.axis = gizmo.axis == pressed_axis ? -1 : pressed_axis;
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.live[axis] = gizmo.start[axis];
                    gizmo.base_mouse = gizmo.start_mouse;
                    gizmo.mods = mods.bits();
                }
                if (mods.bits() != gizmo.mods) {
                    gizmo.mods = mods.bits();
                    gizmo.base_mouse = io.MousePos;
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.live[axis];
                    gizmo.start_distance = distance;
                }
                if (gizmo.mode == 0) {
                    move_frame(mods);
                } else if (gizmo.mode == 1 && gizmo.trackball) {
                    const double dx =
                        double(io.MousePos.x) - double(gizmo.trackball_mouse.x);
                    const double dy =
                        double(io.MousePos.y) - double(gizmo.trackball_mouse.y);
                    gizmo.trackball_mouse = io.MousePos;
                    const SourceAxes camera = source_axes(view.pose[3], view.pose[4], view.pose[5]);
                    ss::Quat q{gizmo.trackball_q[0], gizmo.trackball_q[1], gizmo.trackball_q[2],
                               gizmo.trackball_q[3]};
                    double turned[3]{};
                    if (ss::trackball_rotate(q, camera.up, camera.right, dx, dy,
                                             ss::kTrackballDegreesPerPixel *
                                                 scrub::GizmoRate(mods)) &&
                        ss::angles_from_quat(q, turned)) {
                        gizmo.trackball_q[0] = q.w;
                        gizmo.trackball_q[1] = q.x;
                        gizmo.trackball_q[2] = q.y;
                        gizmo.trackball_q[3] = q.z;
                        for (int component = 0; component < 3; ++component)
                            gizmo.live[component + 3] = turned[component];
                    }
                    for (int component = 0; component < 3; ++component)
                        gizmo.live[component] = gizmo.start[component];
                    gizmo.live[6] = gizmo.start[6];
                } else if (gizmo.mode == 1) {
                    const double angle = std::atan2(-from_y, from_x);
                    const double step = std::remainder(angle - gizmo.prev_angle, 2 * kModalPi);
                    gizmo.prev_angle = angle;
                    if (distance >= 4.0 * double(scale) && std::isfinite(step))
                        gizmo.turn += step * 180.0 / kModalPi * scrub::GizmoRate(mods);
                    double shown = gizmo.turn;
                    if (sandbox.snap_angle || mods.snap)
                        shown = scrub::Snap(shown, scrub::kGizmoSnapAngle);
                    Vec3 axis{0, 0, 1};
                    if (gizmo.axis >= 0 && gizmo.axis < 3) {
                        axis = Vec3{0, 0, 0};
                        axis[std::size_t(gizmo.axis)] = 1.0;
                    }
                    const double toward = (view.pose[0] - pivot[0]) * axis[0] +
                                          (view.pose[1] - pivot[1]) * axis[1] +
                                          (view.pose[2] - pivot[2]) * axis[2];
                    const double start_angles[3]{gizmo.start[3], gizmo.start[4],
                                                 gizmo.start[5]};
                    double turned[3]{};
                    if (object_rotate_about_world_axis(start_angles, axis,
                                                       toward >= 0 ? shown : -shown, turned))
                        for (int component = 0; component < 3; ++component)
                            gizmo.live[component + 3] = turned[component];
                    for (int component = 0; component < 3; ++component)
                        gizmo.live[component] = gizmo.start[component];
                    gizmo.live[6] = gizmo.start[6];
                } else {
                    gizmo.live[6] = object_scale_from_distance(
                        gizmo.base[6], gizmo.start_distance, distance, 48.0 * double(scale),
                        scrub::GizmoRate(mods), scale_min, scale_max);
                    if (mods.snap)
                        gizmo.live[6] = scrub::GizmoSnapScale(gizmo.live[6], scale_min, scale_max);
                }
                push_live();
                if (lmb_clicked || enter_pressed) {
                    bool changed = false;
                    for (int axis = 0; axis < 7; ++axis)
                        changed |= std::abs(gizmo.live[axis] - gizmo.start[axis]) > 1e-6;
                    if (changed)
                        commit();
                    else
                        cancel();
                    modal_click = lmb_clicked;
                }
            }
            if (modal_click)
                sandbox_pointer_consumed_ = true;
        } else if (ImGui::IsMouseDown(0)) {
            const scrub::Mods mods = gesture_mods();
            if (mods.snap || surface_key())
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-gizmo-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != gizmo.mods) {
                gizmo.mods = mods.bits();
                gizmo.base_mouse = io.MousePos;
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.base[axis] = gizmo.live[axis];
            }
            const bool snap_turn = sandbox.snap_angle || mods.snap;
            const double factor = scrub::GizmoRate(mods);
            const double dx = (double(io.MousePos.x) - double(gizmo.base_mouse.x)) * factor;
            const double dy = (double(io.MousePos.y) - double(gizmo.base_mouse.y)) * factor;
            double* live = gizmo.live;
            if (gizmo.mode == 0) {
                move_frame(mods);
            } else if (gizmo.mode == 1) {
                live[4] = object_rotate_from_drag(gizmo.base[4], dx);
                if (snap_turn)
                    live[4] = object_snap_angle(live[4], scrub::kGizmoSnapAngle);
            } else {
                live[6] = object_scale_from_drag(gizmo.base[6], dy, scale_min, scale_max);
                if (mods.snap)
                    live[6] = scrub::GizmoSnapScale(live[6], scale_min, scale_max);
            }
            push_live();
        } else {
            commit();
        }
    }
    if (!gizmo.active && gizmo.override_active) {
        const unsigned idx = find_item_index(gizmo.uid);
        const ss::Item* target = idx < scene_count ? &scene.items[idx] : nullptr;
        bool reflected = target != nullptr;
        if (target) {
            // Compared as rows: a held prop publishes its offset on the bone.
            double row[7];
            row_of(gizmo.uid, gizmo.override_pose, row);
            for (int axis = 0; axis < 3; ++axis) {
                reflected &= std::abs(double(target->position[axis]) - row[axis]) < .05;
                reflected &= std::abs(double(target->angles[axis]) - row[axis + 3]) < .05;
            }
            reflected &= std::abs(double(target->scale) - row[6]) < .001;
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

    auto& ring = sandbox.ring;
    const auto rig_poses = editor_scene_rig_snapshot();
    if (ring.active) {
        if (!ring.moved_3px &&
            std::hypot(io.MousePos.x - ring.base_mouse.x, io.MousePos.y - ring.base_mouse.y) >=
                3.0f)
            ring.moved_3px = true;
        const unsigned index = find_item_index(ring.uid);
        const auto cancel = [&] {
            scene_sandbox_runtime::clear_bone_drag_override();
            ring.active = false;
            ring.moved_3px = false;
            ring.override_active = false;
            ring.override_until = -1;
            ring.override_seq = 0;
            for (int axis = 0; axis < 3; ++axis)
                ring.live[axis] = ring.start[axis];
        };
        const auto ring_info = scene_sandbox_runtime::rig_info(ring.uid);
        const bool ring_bind = ring_info && ring_info->preset == rig::Preset::Bind;
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) || index >= scene_count ||
            ring_bind) {
            cancel();
        } else if (ImGui::IsMouseDown(0)) {
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-ring-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != ring.mods) {
                ring.mods = mods.bits();
                for (int axis = 0; axis < 3; ++axis)
                    ring.base[axis] = ring.live[axis];
                reanchor_ring(ring.math, io.MousePos);
            }
            const double turned = rig::ring_drag_update(ring.math, io.MousePos.x, io.MousePos.y);
            const int axis = std::clamp(ring.ring, 0, 2);
            const float value =
                rig::ring_value(ring.base[axis], turned, scrub::GizmoRate(mods), mods.snap);
            if (value != ring.live[axis] || !ring.override_active) {
                ring.live[axis] = value;
                scene_sandbox_runtime::set_bone_drag_override(ring.uid, ring.key, ring.live);
                ring.override_active = true;
            }
        } else {
            bool changed = false;
            for (int axis = 0; axis < 3; ++axis)
                changed |= std::abs(ring.live[axis] - ring.start[axis]) > 1e-3f;
            if (changed &&
                d.send_pose(EditorAction::SceneSandboxRigBone, double(index),
                            {double(ring.key), double(ring.live[0]), double(ring.live[1]),
                             double(ring.live[2])})) {
                // Hold the live angles until DLYRIG01 reflects the commit
                // (bounded to .35 s) so the release never snaps back.
                for (int axis = 0; axis < 3; ++axis)
                    ring.sent_angles[axis] = ring.live[axis];
                ring.sent = true;
                ring.override_until = now + .35;
                ring.override_seq = rig_poses ? rig_poses->sequence : 0;
                scene_sandbox_runtime::set_bone_drag_override(ring.uid, ring.key, ring.live);
                ring.override_active = true;
                ring.active = false;
            } else {
                cancel();
            }
        }
    }
    if (!ring.active && ring.override_active) {
        rig::Pose keyed_pose;
        const rig::Pose* pose = rig_shown_pose(sandbox, ring.uid, rig_poses.get(), now, keyed_pose);
        const rig::BoneAngles* angles = pose ? pose->find(ring.key) : nullptr;
        const rig::BoneAngles shown = angles ? *angles : rig::BoneAngles{};
        const bool reflected = std::abs(shown.pitch - ring.sent_angles[0]) < .05f &&
                               std::abs(shown.yaw - ring.sent_angles[1]) < .05f &&
                               std::abs(shown.roll - ring.sent_angles[2]) < .05f;
        const bool superseded = rig_poses && rig_poses->sequence != ring.override_seq;
        if (reflected || superseded || now > ring.override_until) {
            scene_sandbox_runtime::clear_bone_drag_override();
            ring.override_active = false;
            ring.override_until = -1;
            ring.override_seq = 0;
        }
    }

    auto& ik_drag = sandbox.ik_drag;
    const auto clear_ik_drag = [&] {
        scene_sandbox_runtime::clear_ik_drag_override();
        ik_drag.active = false;
        ik_drag.pole_mode = false;
        ik_drag.moved_3px = false;
        ik_drag.override_active = false;
        ik_drag.override_until = -1;
        ik_drag.override_seq = 0;
    };
    if (ik_drag.active) {
        if (!ik_drag.moved_3px &&
            std::hypot(io.MousePos.x - ik_drag.base_mouse.x, io.MousePos.y - ik_drag.base_mouse.y) >=
                3.0f)
            ik_drag.moved_3px = true;
        const unsigned index = find_item_index(ik_drag.uid);
        const auto info = scene_sandbox_runtime::rig_info(ik_drag.uid);
        const auto limb = std::size_t(std::clamp(ik_drag.limb, 0, int(rig::kLimbCount) - 1));
        rig::Pose leg_check_pose;
        const rig::Pose* leg_pose =
            rig_shown_pose(sandbox, ik_drag.uid, rig_poses.get(), now, leg_check_pose);
        const bool leg_drag =
            (ik_drag.limb == int(rig::Limb::LegL) || ik_drag.limb == int(rig::Limb::LegR)) &&
            (!leg_pose || leg_pose->ik.limbs[limb].target_space == rig::IkSpace::Model);
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) || index >= scene_count ||
            !info || info->preset == rig::Preset::Bind || (leg_drag && info->clip_driving_legs)) {
            clear_ik_drag();
            for (int axis = 0; axis < 3; ++axis)
                ik_drag.live[axis] = ik_drag.start[axis];
        } else if (ImGui::IsMouseDown(0)) {
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-ik-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != ik_drag.mods) {
                ik_drag.mods = mods.bits();
                ik_drag.base_mouse = io.MousePos;
                for (int axis = 0; axis < 3; ++axis)
                    ik_drag.base[axis] = ik_drag.live[axis];
            }
            const double factor = scrub::GizmoRate(mods);
            const double dx = (double(io.MousePos.x) - double(ik_drag.base_mouse.x)) * factor;
            const double dy = (double(io.MousePos.y) - double(ik_drag.base_mouse.y)) * factor;
            const Vec3 origin = ik_to_world(*info, ik_drag.base);
            Vec3 delta{};
            const bool moved =
                ik_drag.axis >= 0 && ik_drag.axis < 3
                    ? object_move_along_axis(view, origin, ik_world_axis(*info, ik_drag.axis), dx,
                                             dy, delta)
                    : object_move_in_view_plane(view, origin, dx, dy, delta);
            float model[3]{};
            if (moved && ik_to_model(*info, Vec3{origin[0] + delta[0], origin[1] + delta[1],
                                                 origin[2] + delta[2]},
                                     model)) {
                for (int axis = 0; axis < 3; ++axis) {
                    if (ik_drag.axis >= 0 && ik_drag.axis < 3 && axis != ik_drag.axis)
                        model[axis] = ik_drag.base[axis];
                    else if (mods.snap)
                        model[axis] = float(scrub::Snap(double(model[axis]), kIkSnapStep));
                    model[axis] = std::clamp(model[axis], -rig::kIkTargetLimit,
                                             rig::kIkTargetLimit);
                }
                bool changed = !ik_drag.override_active;
                for (int axis = 0; axis < 3; ++axis)
                    changed |= model[axis] != ik_drag.live[axis];
                if (changed) {
                    for (int axis = 0; axis < 3; ++axis)
                        ik_drag.live[axis] = model[axis];
                    if (ik_drag.pole_mode) {
                        scene_sandbox_runtime::set_ik_pole_drag_override(
                            ik_drag.uid, rig::Limb(limb), ik_drag.live);
                    } else {
                        scene_sandbox_runtime::set_ik_drag_override(
                            ik_drag.uid, rig::Limb(limb), ik_drag.live, ik_drag.roll);
                    }
                    ik_drag.override_active = true;
                }
            }
        } else {
            for (int axis = 0; axis < 3; ++axis)
                ik_drag.live[axis] = rig::quantize_ik_target(ik_drag.live[axis]);
            bool changed = false;
            for (int axis = 0; axis < 3; ++axis)
                changed |= std::abs(ik_drag.live[axis] - ik_drag.start[axis]) > 1e-3f;
            auto resolve_space_frame_ui = [&](rig::IkSpace sp, std::uint32_t ref_uid,
                                              std::uint32_t ref_bone) -> rig::BoneTransform {
                rig::BoneTransform model_tf{};
                for (int a = 0; a < 3; ++a)
                    model_tf.position[a] = info->root_position[a];
                model_tf.rotation = info->root_rotation;
                model_tf.scale = info->root_scale;
                if (sp == rig::IkSpace::World)
                    return rig::BoneTransform{};
                if (sp == rig::IkSpace::Pelvis) {
                    const std::size_t n = std::min(info->classes.size(), info->bone_frames.size());
                    for (std::size_t b = 0; b < n; ++b)
                        if (info->classes[b].role == rig::Role::Pelvis)
                            return info->bone_frames[b];
                    return model_tf;
                }
                if (sp == rig::IkSpace::Object && ref_uid != 0) {
                    if (ref_bone != 0) {
                        if (const auto tinfo = scene_sandbox_runtime::rig_info(ref_uid)) {
                            const std::size_t n =
                                std::min(tinfo->names.size(), tinfo->bone_frames.size());
                            for (std::size_t b = 0; b < n; ++b)
                                if (rig::bone_key(tinfo->names[b]) == ref_bone)
                                    return tinfo->bone_frames[b];
                        }
                    }
                    for (unsigned oi = 0; oi < scene_count; ++oi) {
                        if (scene.items[oi].uid == ref_uid) {
                            ss::Transform stf{};
                            if (ss::build_transform(scene.items[oi], stf)) {
                                rig::BoneTransform bt{};
                                for (int a = 0; a < 3; ++a)
                                    bt.position[a] = stf.position[a];
                                bt.rotation = {stf.quat[0], stf.quat[1], stf.quat[2], stf.quat[3]};
                                bt.scale = stf.scale;
                                return bt;
                            }
                        }
                    }
                }
                return model_tf;
            };
            rig::Pose release_keyed;
            const rig::Pose* release_pose =
                rig_shown_pose(sandbox, ik_drag.uid, rig_poses.get(), now, release_keyed);
            const rig::LimbTarget release_lt =
                ik_shown(sandbox, ik_drag.uid, release_pose, now).limbs[limb];
            rig::BoneTransform model_tf{};
            for (int a = 0; a < 3; ++a)
                model_tf.position[a] = info->root_position[a];
            model_tf.rotation = info->root_rotation;
            model_tf.scale = info->root_scale;

            if (ik_drag.pole_mode) {
                float send_pole[3]{ik_drag.live[0], ik_drag.live[1], ik_drag.live[2]};
                const float pole_lim = release_lt.pole_space == rig::IkSpace::World
                                           ? rig::kIkWorldTargetLimit
                                           : rig::kIkTargetLimit;
                if (release_lt.pole_space != rig::IkSpace::Model) {
                    const auto dst_tf = resolve_space_frame_ui(
                        release_lt.pole_space, release_lt.pole_space_uid,
                        release_lt.pole_space_bone);
                    float conv[3]{};
                    if (rig::ik_space_convert_point(model_tf, dst_tf, ik_drag.live, conv)) {
                        for (int axis = 0; axis < 3; ++axis)
                            send_pole[axis] = rig::quantize_ik_target(conv[axis], pole_lim);
                    }
                }
                const std::uint32_t hdr = 0u | (std::uint32_t(limb) << 4);
                CameraPose p{};
                p[0] = double(hdr);
                p[1] = double(send_pole[0]);
                p[2] = double(send_pole[1]);
                p[3] = double(send_pole[2]);
                if (changed && d.send(EditorAction::SceneSandboxRigIkSpace, double(index), &p)) {
                    auto& edit = sandbox.ik_edit;
                    if (edit.uid == ik_drag.uid) {
                        auto& shown = edit.value.limbs[limb];
                        shown.enabled = true;
                        shown.pole_mode = rig::PoleMode::Position;
                        for (int axis = 0; axis < 3; ++axis)
                            shown.pole[axis] = send_pole[axis];
                        edit.until = now + 1.0;
                    }
                    ik_drag.override_until = now + .35;
                    ik_drag.override_seq = rig_poses ? rig_poses->sequence : 0;
                    scene_sandbox_runtime::set_ik_pole_drag_override(ik_drag.uid, rig::Limb(limb),
                                                                     ik_drag.live);
                    ik_drag.override_active = true;
                    ik_drag.active = false;
                } else {
                    clear_ik_drag();
                }
            } else {
                float send_pt[3]{ik_drag.live[0], ik_drag.live[1], ik_drag.live[2]};
                const float pt_lim = release_lt.target_space == rig::IkSpace::World
                                         ? rig::kIkWorldTargetLimit
                                         : rig::kIkTargetLimit;
                if (release_lt.target_space != rig::IkSpace::Model) {
                    const auto dst_tf = resolve_space_frame_ui(
                        release_lt.target_space, release_lt.target_space_uid,
                        release_lt.target_space_bone);
                    float conv[3]{};
                    if (rig::ik_space_convert_point(model_tf, dst_tf, ik_drag.live, conv)) {
                        for (int axis = 0; axis < 3; ++axis)
                            send_pt[axis] = rig::quantize_ik_target(conv[axis], pt_lim);
                    }
                }
                if (changed &&
                    d.send_pose(EditorAction::SceneSandboxRigIk, double(index),
                                {double(limb), double(send_pt[0]), double(send_pt[1]),
                                 double(send_pt[2]),
                                 double(rig::quantize_ik_roll(ik_drag.roll)), 1.0, 0.0})) {
                    auto& edit = sandbox.ik_edit;
                    if (edit.uid == ik_drag.uid) {
                        auto& shown = edit.value.limbs[limb];
                        shown.enabled = true;
                        for (int axis = 0; axis < 3; ++axis)
                            shown.target[axis] = send_pt[axis];
                        shown.roll = rig::quantize_ik_roll(ik_drag.roll);
                        edit.until = now + 1.0;
                    }
                    ik_drag.override_until = now + .35;
                    ik_drag.override_seq = rig_poses ? rig_poses->sequence : 0;
                    scene_sandbox_runtime::set_ik_drag_override(ik_drag.uid, rig::Limb(limb),
                                                                ik_drag.live, ik_drag.roll);
                    ik_drag.override_active = true;
                    ik_drag.active = false;
                } else {
                    clear_ik_drag();
                }
            }
        }
    }
    if (!ik_drag.active && ik_drag.override_active) {
        rig::Pose keyed_pose;
        const rig::Pose* pose =
            rig_shown_pose(sandbox, ik_drag.uid, rig_poses.get(), now, keyed_pose);
        const std::size_t limb = std::size_t(std::clamp(ik_drag.limb, 0, int(rig::kLimbCount) - 1));
        bool reflected = pose && pose->ik.limbs[limb].enabled;
        if (ik_drag.pole_mode) {
            reflected = reflected && pose->ik.limbs[limb].pole_mode == rig::PoleMode::Position;
            for (int axis = 0; axis < 3 && reflected; ++axis)
                reflected = std::abs(pose->ik.limbs[limb].pole[axis] - ik_drag.live[axis]) < .01f;
        } else {
            for (int axis = 0; axis < 3 && reflected; ++axis)
                reflected = std::abs(pose->ik.limbs[limb].target[axis] - ik_drag.live[axis]) < .01f;
        }
        const bool superseded = rig_poses && rig_poses->sequence != ik_drag.override_seq;
        if (reflected || superseded || now > ik_drag.override_until)
            clear_ik_drag();
    }

    // C5-5: 14-Pin 3D Viewport Face Controls live drag & atomic Action 270 commit.
    auto& fp_drag = sandbox.face_pin_drag;
    const auto clear_face_pin_drag = [&] {
        scene_sandbox_runtime::clear_face_drag_override();
        fp_drag.active = false;
        fp_drag.moved_3px = false;
        fp_drag.override_active = false;
        fp_drag.override_until = -1;
        fp_drag.override_seq = 0;
        fp_drag.readout[0] = '\0';
    };
    if (fp_drag.active) {
        if (!fp_drag.moved_3px &&
            std::hypot(io.MousePos.x - fp_drag.base_mouse.x, io.MousePos.y - fp_drag.base_mouse.y) >=
                3.0f)
            fp_drag.moved_3px = true;
        const unsigned index = find_item_index(fp_drag.uid);
        const auto info = scene_sandbox_runtime::rig_info(fp_drag.uid);
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) || index >= scene_count ||
            !info || info->preset == rig::Preset::Bind || !info->face_pins.valid ||
            fp_drag.pin < 0 || fp_drag.pin >= int(rig::kFacePinCount)) {
            clear_face_pin_drag();
        } else if (ImGui::IsMouseDown(0)) {
            if (fp_drag.moved_3px) {
                const float dx_px = io.MousePos.x - fp_drag.base_mouse.x;
                const float dy_px = io.MousePos.y - fp_drag.base_mouse.y;
                const float span = std::max(fp_drag.eye_span_px, 24.0f);
                const float dx_left =
                    (dx_px * fp_drag.head_left_px[0] + dy_px * fp_drag.head_left_px[1]) / span;
                const float dy_up =
                    (dx_px * fp_drag.head_up_px[0] + dy_px * fp_drag.head_up_px[1]) / span;
                const bool mirror_now = fp_drag.x_mirror || io.KeyShift;
                std::array<std::int8_t, rig::kDetailCount> next = fp_drag.start_details;
                if (rig::apply_face_pin_drag(rig::FacePinId(fp_drag.pin), fp_drag.start_details,
                                             dx_left, dy_up, mirror_now, next, fp_drag.readout,
                                             sizeof(fp_drag.readout))) {
                    if (!fp_drag.override_active || next != fp_drag.live_details) {
                        fp_drag.live_details = next;
                        scene_sandbox_runtime::set_face_drag_override(fp_drag.uid,
                                                                      fp_drag.live_details);
                        fp_drag.override_active = true;
                    }
                }
            }
        } else {
            double packed[7]{};
            const std::size_t changed_n =
                fp_drag.moved_3px
                    ? rig::pack_face_pin_action(fp_drag.start_details, fp_drag.live_details, 0,
                                                packed)
                    : 0u;
            CameraPose cp{};
            for (int i = 0; i < 7; ++i)
                cp[i] = packed[i];
            if (changed_n > 0 &&
                d.send(EditorAction::SceneSandboxRigFacePins, double(index), &cp)) {
                if (sandbox.detail_edit.uid == fp_drag.uid) {
                    sandbox.detail_edit.value = fp_drag.live_details;
                    sandbox.detail_edit.until = now + 1.0;
                }
                fp_drag.override_until = now + .35;
                fp_drag.override_seq = rig_poses ? rig_poses->sequence : 0;
                scene_sandbox_runtime::set_face_drag_override(fp_drag.uid, fp_drag.live_details);
                fp_drag.override_active = true;
                fp_drag.active = false;
            } else {
                clear_face_pin_drag();
            }
        }
    }
    if (!fp_drag.active && fp_drag.override_active) {
        const bool superseded = rig_poses && rig_poses->sequence != fp_drag.override_seq;
        if (superseded || now > fp_drag.override_until)
            clear_face_pin_drag();
    }

    // Where a walking character's mesh stands: its clip's root motion carries
    // it away from the object's own position. The marker, its hit target and
    // the gizmo draw there; a gizmo drag still edits the object's position, so
    // the offset only moves where the handles are shown.
    std::array<Vec3, scene_sandbox::kMaxItems> walked{};
    for (unsigned index = 0; index < scene_count; ++index) {
        const auto& item = scene.items[index];
        if (!item.uid || !item.rig())
            continue;
        const auto info = scene_sandbox_runtime::rig_info(item.uid);
        if (info && info->uid == item.uid && info->has_root_motion_offset)
            for (int axis = 0; axis < 3; ++axis)
                walked[index][std::size_t(axis)] = double(info->root_motion_world[axis]);
    }
    std::array<Marker, scene_sandbox::kMaxItems> markers{};
    for (unsigned index = 0; index < scene_count; ++index) {
        const ss::Item preview = live_item(scene.items[index]);
        Marker& marker = markers[index];
        const Vec3 origin{preview.position[0] + walked[index][0],
                          preview.position[1] + walked[index][1],
                          preview.position[2] + walked[index][2]};
        VisualizationPoint projected{};
        marker.on_screen = project_visualization_point(view, origin, projected);
        marker.screen = ImVec2(projected.x, projected.y);
    }

    if (!sandbox.drag_active) {
        end_drag_preview(sandbox, false);
        if (!(sandbox.gizmo.active && sandbox.gizmo.surface_snap))
            weather_runtime::clear_surface_snapshot();
    }
    bool drop_ready = false;
    bool drop_handoff = false;
    Vec3 drop_point{};
    if (sandbox.drag_active) {
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
            ImGui::IsMouseClicked(1) || ImGui::IsMouseDown(1) ||
            (!ImGui::IsMouseDown(0) && !ImGui::IsMouseReleased(0))) {
            end_drag_preview(sandbox, false);
            sandbox.drag_active = false;
            sandbox.drag_distance_override = false;
            weather_runtime::clear_surface_probe();
            weather_runtime::clear_surface_snapshot();
        } else {
            if (sandbox.ground && !sandbox.drag_distance_override)
                weather_runtime::begin_surface_snapshot(view.pose.data());
            if (drag_scene && !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt) {
                float turn = 0.0f;
                if (ImGui::IsKeyPressed(ImGuiKey_R))
                    turn = io.KeyShift ? -kDragYawStep : kDragYawStep;
                if (ImGui::IsKeyPressed(ImGuiKey_E))
                    turn += kDragYawStep;
                if (ImGui::IsKeyPressed(ImGuiKey_Q))
                    turn -= kDragYawStep;
                if (turn != 0.0f)
                    sandbox.drag_yaw =
                        float(std::remainder(double(sandbox.drag_yaw) + double(turn), 360.0));
            }
            drop_ready = drag_scene && sandbox_place_at(sandbox, view, io.MousePos, drop_point);
            if (drag_scene && io.MouseWheel != 0.0f) {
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
                    weather_runtime::clear_surface_snapshot();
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
            weather_runtime::clear_surface_probe();
            const bool snapshot_wait = sandbox.ground && !sandbox.drag_distance_override &&
                                       weather_runtime::surface_snapshot_pending();
            if (sandbox.drag_kind == 0 && sandbox.drag_model[0] && drop_ready && !snapshot_wait) {
                const float position[3]{float(drop_point[0]), float(drop_point[1]),
                                        float(drop_point[2])};
                const float angles[3]{0.0f, sandbox.drag_yaw, 0.0f};
                scene_sandbox_runtime::set_drag_preview(sandbox.drag_model,
                                                        sandbox.drag_is_character, position,
                                                        angles, 1.0f);
                sandbox.drag_preview_live = true;
            } else if (!drop_ready || snapshot_wait) {
                end_drag_preview(sandbox, false);
            }
            if (drag_scene && ImGui::IsMouseReleased(0)) {
                const EditorAction place_action =
                    sandbox.drag_kind == 2   ? EditorAction::SceneSandboxPlaceMesh
                    : sandbox.drag_kind == 1 ? EditorAction::SceneSandboxPlaceLight
                                             : EditorAction::SceneSandboxPlaceProp;
                if (drop_ready &&
                    d.send_pose(place_action, double(sandbox.drag_id),
                                {drop_point[0], drop_point[1], drop_point[2], 0.0,
                                 double(sandbox.drag_yaw)}))
                    drop_handoff = sandbox.drag_kind == 0;
                end_drag_preview(sandbox, drop_handoff);
                sandbox.drag_active = false;
                sandbox.drag_distance_override = false;
                weather_runtime::clear_surface_probe();
                weather_runtime::clear_surface_snapshot();
            } else if (!drag_scene && ImGui::IsMouseReleased(0)) {
                end_drag_preview(sandbox, false);
                sandbox.drag_active = false;
                sandbox.drag_distance_override = false;
                weather_runtime::clear_surface_probe();
                weather_runtime::clear_surface_snapshot();
            }
        }
        if (!sandbox.drag_active)
            end_drag_preview(sandbox, false);
    }

    for (unsigned index = 0; index < scene_count; ++index) {
        const auto& item = scene.items[index];
        if (item.is_light)
            draw_light_helper(dl, view, live_item(item), index == sandbox.selected, scale,
                              scene.items.data(), scene_count);
        else if (item.plume())
            draw_plume_helper(dl, view, live_item(item), index == sandbox.selected, scale);
        else if (item.fog_volume())
            draw_fog_volume_helper(dl, view, live_item(item), index == sandbox.selected, scale);
    }
    if (sandbox.drag_active && sandbox.drag_kind == 1 && drop_ready &&
        sandbox.drag_id == ss::kPlaceFogVolume) {
        ss::Item staged{};
        staged.flags = ss::kRowVisible | ss::kRowFogVolume;
        staged.light_type = ss::kWireOmni;
        for (int axis = 0; axis < 3; ++axis)
            staged.position[axis] = float(drop_point[axis]);
        staged.angles[1] = sandbox.drag_yaw;
        staged.scale = 1.0f;
        staged.color[0] = 0.72f;
        staged.color[1] = 0.78f;
        staged.color[2] = 0.86f;
        staged.intensity = 0.85f;
        staged.radius = 256.0f;
        staged.inner_cone = 1.0f;
        staged.outer_cone = 0.5f;
        staged.softness = 0.35f;
        staged.fog_height_falloff = 0.25f;
        draw_fog_volume_helper(dl, view, staged, true, scale);
        sandbox.drag_light_helper_frame = ImGui::GetFrameCount();
    }
    if (sandbox.drag_active && sandbox.drag_kind == 1 && drop_ready &&
        sandbox.drag_id == ss::kPlacePlume) {
        ss::Item staged{};
        staged.flags = ss::kRowVisible | ss::kRowPlume;
        for (int axis = 0; axis < 3; ++axis)
            staged.position[axis] = float(drop_point[axis]);
        staged.angles[0] = -90.0f;
        staged.angles[1] = sandbox.drag_yaw;
        staged.scale = 1.0f;
        staged.color[0] = 0.76f;
        staged.color[1] = 0.80f;
        staged.color[2] = 0.86f;
        staged.intensity = 1.0f;
        staged.radius = 320.0f;
        staged.outer_cone = 63.3f;
        staged.softness = 0.325f;
        draw_plume_helper(dl, view, staged, true, scale);
        sandbox.drag_light_helper_frame = ImGui::GetFrameCount();
    }
    if (sandbox.drag_active && sandbox.drag_kind == 1 && drop_ready &&
        sandbox.drag_id < ss::kWireLightTypeCount) {
        ss::Item staged{};
        staged.is_light = true;
        staged.flags = ss::kRowVisible;
        staged.light_type = sandbox.drag_id;
        for (int axis = 0; axis < 3; ++axis)
            staged.position[axis] = float(drop_point[axis]);
        staged.angles[1] = sandbox.drag_yaw;
        staged.scale = 1.0f;
        staged.color[0] = 1.0f;
        staged.color[1] = 0.85f;
        staged.color[2] = 0.65f;
        staged.intensity = 3.0f;
        staged.radius = 640.0f;
        staged.inner_cone = 22.0f;
        staged.outer_cone = 42.0f;
        draw_light_helper(dl, view, staged, true, scale);
        sandbox.drag_light_helper_frame = ImGui::GetFrameCount();
    }

    std::shared_ptr<const scene_sandbox_runtime::RigInfo> rig_live;
    std::vector<rig::ScreenDot> bone_dots;
    struct RigShapeSegment {
        ImVec2 a{}, b{};
    };
    struct RigShapeControl {
        int bone = -1;
        int priority = 0;
        bool compact = false;
        std::vector<RigShapeSegment> segs;
        std::vector<ImVec2> poly;
        float poly_area = 0.0f;
    };
    std::vector<RigShapeControl> rig_shapes;
    int rig_picked = -1;
    const bool picker_rig_active = sandbox.bone_picker.open();
    if (picker_rig_active)
        rig_live = scene_sandbox_runtime::rig_info(sandbox.bone_picker.target_uid);
    else if (sandbox.rig_show_bone && sandbox.selected < scene_count &&
             scene.items[sandbox.selected].rig())
        rig_live = scene_sandbox_runtime::rig_info(scene.items[sandbox.selected].uid);
    if (rig_live && rig_live->preset == rig::Preset::Bind)
        rig_live = nullptr;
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
        std::vector<std::int16_t> parents;
        if (rig_live->parents.size() >= rig_bones)
            parents.assign(rig_live->parents.begin(),
                           rig_live->parents.begin() + std::ptrdiff_t(rig_bones));
        std::vector<int> handles = rig::handle_bones(classes, parents, region);
        int picked = -1;
        for (std::size_t bone = 0; bone < rig_bones && sandbox.rig_bone_key; ++bone)
            if (rig::bone_key(rig_live->names[bone]) == sandbox.rig_bone_key)
                picked = int(bone);
        if (picked >= 0 && std::find(handles.begin(), handles.end(), picked) == handles.end())
            handles.push_back(picked);
        rig_picked = picked;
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
        std::vector<std::uint8_t> has_shape(rig_bones, 0);
        if (sandbox.rig_shape_controls) {
            auto qrot = [](const rig::Quat& q, const Vec3& v) -> Vec3 {
                const double tx = 2.0 * (q.y * v[2] - q.z * v[1]);
                const double ty = 2.0 * (q.z * v[0] - q.x * v[2]);
                const double tz = 2.0 * (q.x * v[1] - q.y * v[0]);
                return {v[0] + q.w * tx + (q.y * tz - q.z * ty),
                        v[1] + q.w * ty + (q.z * tx - q.x * tz),
                        v[2] + q.w * tz + (q.x * ty - q.y * tx)};
            };
            auto vnorm = [](const Vec3& v) -> Vec3 {
                const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (len < 1e-6)
                    return {0.0, 0.0, 1.0};
                return {v[0] / len, v[1] / len, v[2] / len};
            };
            auto vcross = [](const Vec3& a, const Vec3& b) -> Vec3 {
                return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                        a[0] * b[1] - a[1] * b[0]};
            };
            auto vdot = [](const Vec3& a, const Vec3& b) -> double {
                return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            };
            auto vadd = [](const Vec3& a, const Vec3& b, double s_b = 1.0) -> Vec3 {
                return {a[0] + b[0] * s_b, a[1] + b[1] * s_b, a[2] + b[2] * s_b};
            };
            auto vdist = [](const Vec3& a, const Vec3& b) -> double {
                const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                return std::sqrt(dx * dx + dy * dy + dz * dz);
            };
            const bool have_body_frames = rig_live->body_frames.size() >= rig_bones;
            auto bone_basis = [&](int bone, Vec3& fwd, Vec3& left, Vec3& up) {
                const rig::Quat q =
                    have_body_frames && bone >= 0 && std::size_t(bone) < rig_live->body_frames.size()
                        ? rig_live->body_frames[std::size_t(bone)]
                        : rig_live->root_rotation;
                fwd = vnorm(qrot(q, {1.0, 0.0, 0.0}));
                left = vnorm(qrot(q, {0.0, 1.0, 0.0}));
                up = vnorm(qrot(q, {0.0, 0.0, 1.0}));
            };
            int idx_pelvis = -1, idx_head = -1;
            int idx_hip_l = -1, idx_hip_r = -1;
            int idx_sh_l = -1, idx_sh_r = -1;
            double min_z = 1e30, max_z = -1e30;
            for (std::size_t b = 0; b < rig_bones; ++b) {
                const Vec3 p = rig_origin(b);
                min_z = std::min(min_z, p[2]);
                max_z = std::max(max_z, p[2]);
                const auto& c = classes[b];
                if (c.role == rig::Role::Pelvis && idx_pelvis < 0)
                    idx_pelvis = int(b);
                else if (c.role == rig::Role::Head && idx_head < 0)
                    idx_head = int(b);
                else if (c.role == rig::Role::LegUpper && c.side == rig::Side::Left && idx_hip_l < 0)
                    idx_hip_l = int(b);
                else if (c.role == rig::Role::LegUpper && c.side == rig::Side::Right && idx_hip_r < 0)
                    idx_hip_r = int(b);
                else if (c.role == rig::Role::ArmUpper && c.side == rig::Side::Left && idx_sh_l < 0)
                    idx_sh_l = int(b);
                else if (c.role == rig::Role::ArmUpper && c.side == rig::Side::Right && idx_sh_r < 0)
                    idx_sh_r = int(b);
            }
            const double rs = std::max(0.1, double(rig_live->root_scale));
            double H = (idx_pelvis >= 0 && idx_head >= 0)
                           ? vdist(rig_origin(std::size_t(idx_head)),
                                   rig_origin(std::size_t(idx_pelvis)))
                           : 0.0;
            if (H < 5.0 * rs)
                H = max_z > min_z ? std::clamp(0.55 * (max_z - min_z), 12.0 * rs, 140.0 * rs)
                                  : 45.0 * rs;
            double hipW = (idx_hip_l >= 0 && idx_hip_r >= 0)
                              ? vdist(rig_origin(std::size_t(idx_hip_l)),
                                      rig_origin(std::size_t(idx_hip_r)))
                              : 0.0;
            if (hipW < 1.0 * rs)
                hipW = 0.26 * H;
            double shW = (idx_sh_l >= 0 && idx_sh_r >= 0)
                             ? vdist(rig_origin(std::size_t(idx_sh_l)),
                                     rig_origin(std::size_t(idx_sh_r)))
                             : 0.0;
            if (shW < 1.0 * rs)
                shW = 0.42 * H;
            double user_scale = double(std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f));
            if (sandbox.gizmo_constant_screen) {
                const Vec3 ref =
                    idx_pelvis >= 0
                        ? rig_origin(std::size_t(idx_pelvis))
                        : Vec3{rig_live->root_position[0], rig_live->root_position[1],
                               rig_live->root_position[2]};
                const double cam_d = vdist(ref, Vec3{view.pose[0], view.pose[1], view.pose[2]});
                user_scale *= std::clamp(cam_d / 160.0, 0.65, 2.8);
            }
            const double min_sz = 0.02 * H, max_sz = 0.35 * H;
            auto sz = [&](double raw) -> double {
                return std::clamp(raw, min_sz, max_sz) * user_scale;
            };
            auto role_child = [&](int bone) -> int {
                for (std::size_t child = 0; child < rig_bones; ++child)
                    if (child < parents.size() && parents[child] == bone &&
                        classes[child].role != rig::Role::None)
                        return int(child);
                return -1;
            };
            auto bone_len = [&](int bone) -> double {
                const Vec3 o = rig_origin(std::size_t(bone));
                const int child = role_child(bone);
                if (child >= 0) {
                    const double d = vdist(rig_origin(std::size_t(child)), o);
                    if (d > 0.25 * rs)
                        return d;
                }
                if (std::size_t(bone) < parents.size() && parents[std::size_t(bone)] >= 0) {
                    const double d =
                        vdist(o, rig_origin(std::size_t(parents[std::size_t(bone)])));
                    if (d > 0.25 * rs)
                        return d;
                }
                return 0.22 * H;
            };
            auto limb_axis = [&](int bone, const Vec3& fallback_up) -> Vec3 {
                const Vec3 o = rig_origin(std::size_t(bone));
                const int child = role_child(bone);
                if (child >= 0) {
                    const Vec3 d = vadd(rig_origin(std::size_t(child)), o, -1.0);
                    if (vdot(d, d) > 0.25)
                        return vnorm(d);
                }
                if (std::size_t(bone) < parents.size() && parents[std::size_t(bone)] >= 0) {
                    const Vec3 d =
                        vadd(o, rig_origin(std::size_t(parents[std::size_t(bone)])), -1.0);
                    if (vdot(d, d) > 0.25)
                        return vnorm(d);
                }
                return fallback_up;
            };
            auto perp_basis = [&](const Vec3& axis, const Vec3& fwd, const Vec3& left, Vec3& u,
                                  Vec3& v) {
                const Vec3 ref = std::abs(vdot(axis, fwd)) < 0.85 ? fwd : left;
                u = vnorm(vcross(axis, ref));
                v = vnorm(vcross(axis, u));
            };
            auto project_loop = [&](const std::vector<Vec3>& world_pts, int bone, int prio,
                                    bool closed, bool compact, ImU32 col) {
                if (world_pts.size() < 2)
                    return;
                RigShapeControl ctrl;
                ctrl.bone = bone;
                ctrl.priority = prio;
                ctrl.compact = closed && compact;
                const std::size_t n = world_pts.size();
                const std::size_t seg_count = closed ? n : n - 1;
                ctrl.segs.reserve(seg_count);
                for (std::size_t i = 0; i < seg_count; ++i) {
                    VisualizationPoint sa{}, sb{};
                    if (project_visualization_line(view, world_pts[i], world_pts[(i + 1) % n], sa,
                                                   sb))
                        ctrl.segs.push_back({ImVec2(sa.x, sa.y), ImVec2(sb.x, sb.y)});
                }
                if (ctrl.segs.empty())
                    return;
                if (ctrl.compact && n >= 3) {
                    bool all_ok = true;
                    ctrl.poly.reserve(n);
                    for (const Vec3& wp : world_pts) {
                        ImVec2 sp{};
                        if (!project_world(view, wp, sp)) {
                            all_ok = false;
                            break;
                        }
                        ctrl.poly.push_back(sp);
                    }
                    if (all_ok) {
                        double area2 = 0.0;
                        for (std::size_t i = 0; i < n; ++i) {
                            const ImVec2& p0 = ctrl.poly[i];
                            const ImVec2& p1 = ctrl.poly[(i + 1) % n];
                            area2 += double(p0.x) * double(p1.y) - double(p1.x) * double(p0.y);
                        }
                        ctrl.poly_area = float(std::abs(area2) * 0.5);
                    } else {
                        ctrl.poly.clear();
                        ctrl.poly_area = 0.0f;
                    }
                }
                const bool sel = bone == picked;
                const bool hov = bone == sandbox.rig_hover_bone;
                const float lw = (sel ? 1.15f : hov ? 2.1f : 1.45f) * scale;
                const ImU32 draw_col =
                    sel ? IM_COL32((col >> IM_COL32_R_SHIFT) & 0xFF,
                                   (col >> IM_COL32_G_SHIFT) & 0xFF,
                                   (col >> IM_COL32_B_SHIFT) & 0xFF, 90)
                        : col;
                const ImU32 shadow_col = sel ? IM_COL32(6, 8, 12, 60) : IM_COL32(6, 8, 12, 165);
                for (const auto& seg : ctrl.segs) {
                    dl->AddLine(seg.a, seg.b, shadow_col, lw + 1.6f * scale);
                    dl->AddLine(seg.a, seg.b, draw_col, lw);
                }
                rig_shapes.push_back(std::move(ctrl));
                has_shape[std::size_t(bone)] = 1;
            };
            auto shape_color = [&](const rig::BoneClass& bc, bool sel, bool hov) -> ImU32 {
                if (sel)
                    return tint(t::accent_default, 1.0f);
                if (bc.side == rig::Side::Left)
                    return hov ? IM_COL32(155, 226, 255, 250) : IM_COL32(79, 195, 247, 215);
                if (bc.side == rig::Side::Right)
                    return hov ? IM_COL32(255, 158, 148, 250) : IM_COL32(242, 100, 87, 215);
                return hov ? IM_COL32(255, 228, 130, 250) : IM_COL32(242, 201, 76, 215);
            };
            for (const auto& dot : bone_dots) {
                if (!dot.visible || dot.bone < 0 || std::size_t(dot.bone) >= rig_bones)
                    continue;
                const rig::BoneClass& bc = classes[std::size_t(dot.bone)];
                if (bc.role == rig::Role::None)
                    continue;
                const bool sel = dot.bone == picked;
                const bool hov = dot.bone == sandbox.rig_hover_bone;
                const ImU32 col = shape_color(bc, sel, hov);
                const Vec3 o = rig_origin(std::size_t(dot.bone));
                Vec3 bfwd{}, bleft{}, bup{};
                bone_basis(dot.bone, bfwd, bleft, bup);
                auto add_ring = [&](const Vec3& center, const Vec3& u, const Vec3& v, double rx,
                                    double ry, int segs, int prio, bool compact) {
                    std::vector<Vec3> pts;
                    pts.reserve(std::size_t(segs));
                    constexpr double kTwoPi = 6.283185307179586;
                    for (int i = 0; i < segs; ++i) {
                        const double a = kTwoPi * double(i) / double(segs);
                        pts.push_back(vadd(vadd(center, u, std::cos(a) * rx), v, std::sin(a) * ry));
                    }
                    project_loop(pts, dot.bone, prio, true, compact, col);
                };
                switch (bc.role) {
                case rig::Role::Pelvis: {
                    const double hw = sz(0.75 * hipW);
                    const double hd = sz(0.45 * hipW);
                    const double notch = sz(0.18 * hipW);
                    std::vector<Vec3> box{
                        vadd(vadd(o, bfwd, hd), bleft, hw),
                        vadd(vadd(o, bfwd, hd + notch), bleft, 0.0),
                        vadd(vadd(o, bfwd, hd), bleft, -hw),
                        vadd(vadd(o, bfwd, -hd), bleft, -hw),
                        vadd(vadd(o, bfwd, -hd), bleft, hw),
                    };
                    project_loop(box, dot.bone, 1, true, false, col);
                    break;
                }
                case rig::Role::Spine: {
                    const double rx = sz(0.50 * shW);
                    const double ry = sz(0.35 * shW);
                    add_ring(o, bleft, bfwd, rx, ry, 16, 1, false);
                    break;
                }
                case rig::Role::Neck: {
                    const double r = sz(0.08 * H);
                    add_ring(o, bleft, bfwd, r, r, 12, 2, true);
                    break;
                }
                case rig::Role::Head: {
                    const double head_len = bone_len(dot.bone);
                    const Vec3 crown = vadd(o, bup, 0.50 * head_len);
                    const double r = sz(0.55 * head_len);
                    const double boost_gaze = r * 0.28;
                    std::vector<Vec3> pts;
                    pts.reserve(16);
                    constexpr double kTwoPi = 6.283185307179586;
                    for (int i = 0; i < 16; ++i) {
                        const double a = kTwoPi * double(i) / 16.0;
                        const double boost = (i == 0) ? boost_gaze : 0.0;
                        pts.push_back(vadd(vadd(crown, bfwd, std::cos(a) * (r + boost)), bleft,
                                           std::sin(a) * r));
                    }
                    project_loop(pts, dot.bone, 3, true, true, col);
                    break;
                }
                case rig::Role::Clavicle: {
                    const double clen = bone_len(dot.bone);
                    const Vec3 axis = limb_axis(dot.bone, bleft);
                    const Vec3 mid = vadd(o, axis, 0.5 * clen);
                    const double lift = sz(0.06 * H);
                    const double spread = sz(0.07 * H);
                    std::vector<Vec3> arc{
                        vadd(vadd(o, bup, lift), bfwd, spread),
                        vadd(vadd(mid, bup, lift * 1.35), bfwd, 0.0),
                        vadd(vadd(o, bup, lift), bfwd, -spread),
                    };
                    project_loop(arc, dot.bone, 2, false, false, col);
                    break;
                }
                case rig::Role::ArmUpper:
                case rig::Role::ArmLower:
                case rig::Role::LegUpper:
                case rig::Role::LegLower: {
                    const double len = bone_len(dot.bone);
                    const Vec3 axis = limb_axis(dot.bone, bup);
                    Vec3 u{}, v{};
                    perp_basis(axis, bfwd, bleft, u, v);
                    const int child = role_child(dot.bone);
                    Vec3 center = o;
                    if (child >= 0) {
                        const Vec3 co = rig_origin(std::size_t(child));
                        const double d = vdist(co, o);
                        if (d > 0.5 * rs && d < 1.2 * H)
                            center = vadd(o, vadd(co, o, -1.0), 0.5);
                    }
                    const double r = sz(std::clamp(0.20 * len, 0.035 * H, 0.10 * H));
                    add_ring(center, u, v, r, r, 14, 2, false);
                    break;
                }
                case rig::Role::Hand: {
                    const double forearm = bone_len(dot.bone);
                    const Vec3 axis = limb_axis(dot.bone, bfwd);
                    Vec3 u{}, v{};
                    perp_basis(axis, bfwd, bleft, u, v);
                    const Vec3 c = vadd(o, axis, 0.14 * forearm);
                    const double r = sz(0.45 * forearm);
                    add_ring(c, u, v, r, r * 0.82, 8, 4, true);
                    std::vector<Vec3> tip{
                        vadd(c, u, r * 0.7),
                        vadd(c, axis, r * 0.85),
                        vadd(c, u, -r * 0.7),
                    };
                    project_loop(tip, dot.bone, 4, false, false, col);
                    break;
                }
                case rig::Role::Ankle: {
                    // One directional foot arrow per foot on the Ankle, aligned to
                    // ankle -> ball projected onto the plane perpendicular to up.
                    int ball = -1;
                    for (std::size_t child = 0; child < rig_bones; ++child)
                        if (child < parents.size() && parents[child] == dot.bone &&
                            classes[child].role == rig::Role::Ball) {
                            ball = int(child);
                            break;
                        }
                    Vec3 foot_fwd = bfwd;
                    double foot_len = 0.14 * H;
                    if (ball >= 0) {
                        const Vec3 raw = vadd(rig_origin(std::size_t(ball)), o, -1.0);
                        const double raw_len = std::sqrt(vdot(raw, raw));
                        if (raw_len > 0.5 * rs) {
                            foot_len = raw_len;
                            const Vec3 flat = vadd(raw, bup, -vdot(raw, bup));
                            if (vdot(flat, flat) > 0.25)
                                foot_fwd = vnorm(flat);
                        }
                    }
                    const Vec3 foot_left = vnorm(vcross(bup, foot_fwd));
                    const double L = sz(1.4 * foot_len);
                    const double w = L * 0.22, hw = L * 0.38;
                    const double back = -L * 0.25, neck = L * 0.52, tip = L * 0.92;
                    std::vector<Vec3> arrow{
                        vadd(vadd(o, foot_fwd, back), foot_left, w),
                        vadd(vadd(o, foot_fwd, neck), foot_left, w),
                        vadd(vadd(o, foot_fwd, neck), foot_left, hw),
                        vadd(o, foot_fwd, tip),
                        vadd(vadd(o, foot_fwd, neck), foot_left, -hw),
                        vadd(vadd(o, foot_fwd, neck), foot_left, -w),
                        vadd(vadd(o, foot_fwd, back), foot_left, -w),
                    };
                    project_loop(arrow, dot.bone, 4, true, true, col);
                    break;
                }
                default:
                    break;
                }
            }
        }
        for (const auto& dot : bone_dots) {
            if (!dot.visible)
                continue;
            int parent = std::size_t(dot.bone) < rig_live->parents.size()
                             ? rig_live->parents[std::size_t(dot.bone)]
                             : -1;
            const bool shaped_child = dot.bone >= 0 && std::size_t(dot.bone) < has_shape.size() &&
                                      has_shape[std::size_t(dot.bone)] != 0;
            for (int guard = 0; parent >= 0 && guard < 1024; ++guard) {
                const auto shown = std::find_if(bone_dots.begin(), bone_dots.end(),
                                                [&](const rig::ScreenDot& other) {
                                                    return other.bone == parent;
                                                });
                if (shown != bone_dots.end()) {
                    if (shown->visible) {
                        const bool shaped_parent =
                            shown->bone >= 0 && std::size_t(shown->bone) < has_shape.size() &&
                            has_shape[std::size_t(shown->bone)] != 0;
                        dl->AddLine(ImVec2(shown->x, shown->y), ImVec2(dot.x, dot.y),
                                    tint(t::text_muted,
                                         (shaped_child && shaped_parent) ? 0.14f : 0.28f),
                                    1.0f * scale);
                    }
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
            const bool shaped =
                sandbox.rig_shape_controls && dot.bone >= 0 &&
                std::size_t(dot.bone) < has_shape.size() && has_shape[std::size_t(dot.bone)];
            if (shaped)
                continue;
            const bool hovered = dot.bone == sandbox.rig_hover_bone;
            const ImVec2 at(dot.x, dot.y);
            const Vec3 pos = rig_origin(std::size_t(dot.bone));
            const float dscale = bone_dot_scale_at(view, pos.data(), scale, sandbox);
            dl->AddCircleFilled(at, (hovered ? 4.0f : 3.0f) * dscale, IM_COL32(8, 10, 12, 150), 12);
            dl->AddCircleFilled(at, (hovered ? 3.0f : 2.2f) * dscale,
                                hovered ? t::U32(t::text_primary) : tint(t::text_muted, 0.85f),
                                12);
            if (hovered)
                dl->AddCircle(at, 7 * dscale, t::U32(t::text_primary), 20, 1.4f * scale);
        }
        if (picked >= 0) {
            const ImU32 accent = tint(t::accent_default, 1.0f);
            const Vec3 pos = rig_origin(std::size_t(picked));
            const float dscale = bone_dot_scale_at(view, pos.data(), scale, sandbox);
            ImVec2 at{};
            if (project_world(view, pos, at)) {
                const int parent = std::size_t(picked) < rig_live->parents.size()
                                       ? rig_live->parents[std::size_t(picked)]
                                       : -1;
                ImVec2 from{};
                if (parent >= 0 && std::size_t(parent) < rig_bones &&
                    project_world(view, rig_origin(std::size_t(parent)), from))
                    dl->AddLine(from, at, tint(t::accent_default, 0.7f), 2 * scale);
                dl->AddCircle(at, 7 * dscale, accent, 20, 2 * scale);
                dl->AddCircleFilled(at, 2.5f * dscale, accent);
            }
        }
        if (picker_rig_active && rig_live) {
            const std::uint32_t hi_key =
                sandbox.bone_picker.hovered_key ? sandbox.bone_picker.hovered_key
                                                : sandbox.rig_bone_key;
            for (std::size_t b = 0; b < rig_bones && hi_key != 0; ++b) {
                if (rig::bone_key(rig_live->names[b]) != hi_key)
                    continue;
                ImVec2 at{};
                if (project_world(view, rig_origin(b), at)) {
                    const ImU32 glow = IM_COL32(56, 189, 248, 245);
                    const ImU32 halo = IM_COL32(56, 189, 248, 72);
                    dl->AddCircleFilled(at, 13.0f * scale, halo, 24);
                    dl->AddCircle(at, 9.5f * scale, glow, 24, 2.0f * scale);
                    dl->AddCircleFilled(at, 3.2f * scale, glow, 16);
                    const char* bname = rig_live->names[b].c_str();
                    const float tw = std::ceil(k::TextWidth(bname, k::Role::Small)) * scale;
                    const ImVec2 p0(at.x + 12.0f * scale, at.y - 11.0f * scale);
                    const ImVec2 p1(p0.x + tw + 14.0f * scale, p0.y + 22.0f * scale);
                    dl->AddRectFilled(p0, p1, IM_COL32(16, 18, 24, 235), 5.0f * scale);
                    dl->AddRect(p0, p1, glow, 5.0f * scale, 0, 1.0f * scale);
                    k::PaintText(dl, k::Role::Small, bname,
                                 ImVec2(p0.x + 7.0f * scale, p0.y + 3.0f * scale), 16,
                                 IM_COL32(236, 242, 248, 255));
                }
                break;
            }
        }
    }

    auto bone_info = rig_live;
    int bone_index = rig_picked;
    if (!bone_info && rig_mode && sandbox.rig_bone_key && sandbox.selected < scene_count &&
        scene.items[sandbox.selected].rig()) {
        bone_info = scene_sandbox_runtime::rig_info(scene.items[sandbox.selected].uid);
        if (bone_info && bone_info->preset == rig::Preset::Bind)
            bone_info = nullptr;
        if (bone_info) {
            const std::size_t count =
                std::min(bone_info->names.size(), bone_info->world_origins.size() / 3);
            for (std::size_t bone = 0; bone < count; ++bone)
                if (rig::bone_key(bone_info->names[bone]) == sandbox.rig_bone_key)
                    bone_index = int(bone);
        }
    }
    const bool bone_target =
        bone_info && bone_index >= 0 && sandbox.rig_bone_key != 0 &&
        sandbox.selected < scene_count && bone_info->uid == scene.items[sandbox.selected].uid &&
        std::size_t(bone_index) < bone_info->world_origins.size() / 3 &&
        (rig_mode || (sandbox.rig_show_bone &&
                      sandbox.rig_bone_viewport_uid == scene.items[sandbox.selected].uid));
    const auto bone_rings = [&](const scene_sandbox_runtime::RigInfo& info, int bone,
                                const rig::BoneAngles& angles, rig::RingShape& out) {
        if (bone < 0 || std::size_t(bone) >= info.world_origins.size() / 3)
            return false;
        rig::RingCamera camera{};
        for (int axis = 0; axis < 6; ++axis)
            camera.pose[axis] = view.pose[std::size_t(axis)];
        camera.horizontal_fov = view.horizontal_fov;
        camera.width = view.width;
        camera.height = view.height;
        rig::Quat frame = info.root_rotation;
        if (info.frames.size() >= (std::size_t(bone) + 1) * 4) {
            const float* q = &info.frames[std::size_t(bone) * 4];
            frame = rig::Quat{q[0], q[1], q[2], q[3]};
        }
        const double centre[3]{info.world_origins[std::size_t(bone) * 3],
                               info.world_origins[std::size_t(bone) * 3 + 1],
                               info.world_origins[std::size_t(bone) * 3 + 2]};
        const float ring_px = bone_ring_radius_px(view, centre, scale, sandbox);
        return rig::build_rings(camera, centre, frame, angles, ring_px, out);
    };
    auto& bm = sandbox.bone_modal;
    // A pelvis commit holds its live height until DLYRIG01 shows it.
    if (!bm.active && bm.pelvis_hold) {
        rig::Pose keyed_pose;
        const rig::Pose* pose =
            rig_shown_pose(sandbox, bm.pelvis_uid, rig_poses.get(), now, keyed_pose);
        const bool reflected = pose && std::abs(pose->ik.pelvis_z - bm.pelvis_z) < .05f;
        const bool superseded = rig_poses && rig_poses->sequence != bm.pelvis_seq;
        if (reflected || superseded || now > bm.pelvis_until) {
            if (!ik_drag.active && !ik_drag.override_active)
                scene_sandbox_runtime::clear_ik_drag_override();
            bm.pelvis_hold = false;
        }
    }
    if (bm.active) {
        const unsigned index = find_item_index(bm.uid);
        const auto info = scene_sandbox_runtime::rig_info(bm.uid);
        const std::size_t bones =
            info ? std::min(info->names.size(), info->world_origins.size() / 3) : 0;
        const ImGuiID hit_id = ImGui::GetID("##sandbox-scene-hit");
        const auto cancel = [&] {
            bm.kind == 0 ? scene_sandbox_runtime::clear_bone_drag_override()
                         : scene_sandbox_runtime::clear_ik_drag_override();
            for (int axis = 0; axis < 3; ++axis)
                bm.live[axis] = bm.start[axis];
            bm.active = false;
        };
        bool clip_owned = false;
        if (info && info->clip_driving_legs) {
            if (bm.kind == 1) {
                clip_owned = bm.limb == int(rig::Limb::LegL) || bm.limb == int(rig::Limb::LegR);
            } else if (bm.kind == 2) {
                rig::Pose keyed_pose;
                const rig::Pose* shown =
                    rig_shown_pose(sandbox, bm.uid, rig_poses.get(), now, keyed_pose);
                clip_owned = ik_pelvis_by_clip(ik_shown(sandbox, bm.uid, shown, now));
            }
        }
        const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape);
        if (escape || index >= scene_count || !info || info->preset == rig::Preset::Bind ||
            bm.bone < 0 || std::size_t(bm.bone) >= bones || clip_owned) {
            if (escape)
                ImGui::SetKeyOwner(ImGuiKey_Escape, hit_id, ImGuiInputFlags_LockThisFrame);
            if (clip_owned) {
                std::snprintf(bm.hint, sizeof(bm.hint), "%s",
                              "Playing clip owns the legs. Pause or stop it to move them.");
                bm.hint_until = now + 2.5;
            }
            cancel();
        } else {
            const bool alt = ImGui::GetKeyData(ImGuiMod_Alt)->Down;
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, alt);
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-bone-modal-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            const ModalConfirm mc = poll_modal_confirm(hit_id);
            const bool rmb_clicked = mc.rmb, lmb_clicked = mc.lmb, enter_pressed = mc.enter;
            if (rmb_clicked) {
                cancel();
                modal_click = true;
            } else {
                const std::size_t bone = std::size_t(bm.bone);
                const Vec3 origin{info->world_origins[bone * 3], info->world_origins[bone * 3 + 1],
                                  info->world_origins[bone * 3 + 2]};
                ImVec2 centre = bm.start_mouse;
                project_world(view, origin, centre);
                const double from_x = double(io.MousePos.x) - double(centre.x);
                const double from_y = double(io.MousePos.y) - double(centre.y);
                const double distance = std::sqrt(from_x * from_x + from_y * from_y);
                int pressed_axis = -1;
                if (bm.kind != 2)
                    for (int axis = 0; axis < 3; ++axis)
                        if (scene_chord_pressed(
                                SceneKey(unsigned(SceneKey::AxisX) + unsigned(axis)), true))
                            pressed_axis = axis;
                if (pressed_axis >= 0) {
                    const ImGuiKey axis_key = imgui_key_for_vk(
                        editor_scene_key(SceneKey(unsigned(SceneKey::AxisX) +
                                                  unsigned(pressed_axis)))
                            .vk);
                    if (axis_key != ImGuiKey_None)
                        ImGui::SetKeyOwner(axis_key, hit_id, ImGuiInputFlags_LockThisFrame);
                    // Lock (or, pressed again, free) the axis and restart from
                    // the start pose, so earlier travel snaps onto the axis.
                    bm.axis = bm.axis == pressed_axis ? -1 : pressed_axis;
                    for (int axis = 0; axis < 3; ++axis)
                        bm.base[axis] = bm.live[axis] = bm.start[axis];
                    bm.base_mouse = bm.start_mouse;
                    bm.turn = 0;
                    bm.prev_angle = std::atan2(-from_y, from_x);
                    bm.mods = mods.bits();
                }
                if (mods.bits() != bm.mods) {
                    bm.mods = mods.bits();
                    for (int axis = 0; axis < 3; ++axis)
                        bm.base[axis] = bm.live[axis];
                    bm.base_mouse = io.MousePos;
                    bm.turn = 0;
                }
                const bool axis_reset = pressed_axis >= 0;
                const double rate = scrub::GizmoRate(mods);
                if (bm.kind == 0) {
                    // Turn with the pointer around the bone's projected origin
                    // (unwrapped, so it can pass a full turn), about the
                    // locked ring or the one facing the camera most.
                    const double angle = std::atan2(-from_y, from_x);
                    const double step = std::remainder(angle - bm.prev_angle, 2 * kModalPi);
                    bm.prev_angle = angle;
                    if (distance >= 4.0 * double(scale) && std::isfinite(step))
                        bm.turn += step * 180.0 / kModalPi;
                    const int which = bm.axis >= 0 ? bm.axis : std::clamp(bm.auto_axis, 0, 2);
                    const float* a = bm.axes[which];
                    const double toward = (view.pose[0] - origin[0]) * a[0] +
                                          (view.pose[1] - origin[1]) * a[1] +
                                          (view.pose[2] - origin[2]) * a[2];
                    float next[3]{bm.base[0], bm.base[1], bm.base[2]};
                    next[which] = rig::ring_value(bm.base[which], toward >= 0 ? bm.turn : -bm.turn,
                                                  rate, mods.snap);
                    if (axis_reset || next[0] != bm.live[0] || next[1] != bm.live[1] ||
                        next[2] != bm.live[2]) {
                        for (int axis = 0; axis < 3; ++axis)
                            bm.live[axis] = next[axis];
                        scene_sandbox_runtime::set_bone_drag_override(bm.uid, bm.key, bm.live);
                    }
                } else {
                    const double dx = (double(io.MousePos.x) - double(bm.base_mouse.x)) * rate;
                    const double dy = (double(io.MousePos.y) - double(bm.base_mouse.y)) * rate;
                    if (bm.kind == 1) {
                        // The limb's IK target: free in the view plane or along
                        // a locked model axis, exactly like its diamond drag.
                        const Vec3 from = ik_to_world(*info, bm.base);
                        Vec3 delta{};
                        const bool moved =
                            bm.axis >= 0 && bm.axis < 3
                                ? object_move_along_axis(view, from, ik_world_axis(*info, bm.axis),
                                                         dx, dy, delta)
                                : object_move_in_view_plane(view, from, dx, dy, delta);
                        float model[3]{};
                        if (moved && ik_to_model(*info, Vec3{from[0] + delta[0], from[1] + delta[1],
                                                             from[2] + delta[2]},
                                                 model)) {
                            for (int axis = 0; axis < 3; ++axis) {
                                if (bm.axis >= 0 && bm.axis < 3 && axis != bm.axis)
                                    model[axis] = bm.base[axis];
                                else if (mods.snap)
                                    model[axis] = float(scrub::Snap(double(model[axis]), kIkSnapStep));
                                model[axis] = std::clamp(model[axis], -rig::kIkTargetLimit,
                                                         rig::kIkTargetLimit);
                            }
                            if (axis_reset || model[0] != bm.live[0] || model[1] != bm.live[1] ||
                                model[2] != bm.live[2]) {
                                for (int axis = 0; axis < 3; ++axis)
                                    bm.live[axis] = model[axis];
                                scene_sandbox_runtime::set_ik_drag_override(
                                    bm.uid, rig::Limb(std::clamp(bm.limb, 0, int(rig::kLimbCount) - 1)),
                                    bm.live, bm.roll);
                            }
                        } else if (axis_reset) {
                            scene_sandbox_runtime::set_ik_drag_override(
                                bm.uid, rig::Limb(std::clamp(bm.limb, 0, int(rig::kLimbCount) - 1)),
                                bm.live, bm.roll);
                        }
                    } else {
                        const Vec3 up = ik_world_axis(*info, 2);
                        Vec3 delta{};
                        if (info->root_scale > 1e-4f &&
                            object_move_along_axis(view, origin, up, dx, dy, delta)) {
                            const double along =
                                (delta[0] * up[0] + delta[1] * up[1] + delta[2] * up[2]) /
                                double(info->root_scale);
                            double z = double(bm.base[2]) + along;
                            if (mods.snap)
                                z = scrub::Snap(z, kIkSnapStep);
                            const float next = rig::quantize_pelvis(
                                float(std::clamp(z, -double(rig::kPelvisMax), double(rig::kPelvisMax))));
                            if (std::isfinite(next) && next != bm.live[2]) {
                                bm.live[2] = next;
                                scene_sandbox_runtime::set_ik_pelvis_drag_override(bm.uid, next);
                            }
                        }
                    }
                }
                if (lmb_clicked || enter_pressed) {
                    bool changed = false;
                    for (int axis = 0; axis < 3; ++axis)
                        changed |= std::abs(bm.live[axis] - bm.start[axis]) > 1e-3f;
                    CameraPose pose{};
                    if (!changed) {
                        cancel();
                    } else if (bm.kind == 0) {
                        pose[0] = double(bm.key);
                        for (int axis = 0; axis < 3; ++axis)
                            pose[std::size_t(axis) + 1] = double(bm.live[axis]);
                        if (d.send(EditorAction::SceneSandboxRigBone, double(index), &pose)) {
                            // The ring hold keeps the live angles until DLYRIG01
                            // reflects the commit (bounded to .35 s).
                            ring.uid = bm.uid;
                            ring.key = bm.key;
                            for (int axis = 0; axis < 3; ++axis)
                                ring.sent_angles[axis] = bm.live[axis];
                            ring.sent = true;
                            ring.override_until = now + .35;
                            ring.override_seq = rig_poses ? rig_poses->sequence : 0;
                            scene_sandbox_runtime::set_bone_drag_override(bm.uid, bm.key, bm.live);
                            ring.override_active = true;
                            bm.active = false;
                        } else {
                            cancel();
                        }
                    } else if (bm.kind == 1) {
                        const std::size_t limb =
                            std::size_t(std::clamp(bm.limb, 0, int(rig::kLimbCount) - 1));
                        // Quantized as the wire carries it, so the drawer, the
                        // held override and the published value all match.
                        for (int axis = 0; axis < 3; ++axis)
                            bm.live[axis] = rig::quantize_ik_target(bm.live[axis]);
                        pose[0] = double(limb);
                        for (int axis = 0; axis < 3; ++axis)
                            pose[std::size_t(axis) + 1] = double(bm.live[axis]);
                        pose[4] = double(rig::quantize_ik_roll(bm.roll));
                        pose[5] = 1.0;
                        pose[6] = 0.0;
                        if (d.send(EditorAction::SceneSandboxRigIk, double(index), &pose)) {
                            auto& edit = sandbox.ik_edit;
                            if (edit.uid == bm.uid) {
                                auto& shown = edit.value.limbs[limb];
                                shown.enabled = true;
                                for (int axis = 0; axis < 3; ++axis)
                                    shown.target[axis] = bm.live[axis];
                                shown.roll = rig::quantize_ik_roll(bm.roll);
                                edit.until = now + 1.0;
                            }
                            // The diamond drag's hold carries it to DLYRIG01.
                            ik_drag.uid = bm.uid;
                            ik_drag.limb = int(limb);
                            ik_drag.roll = bm.roll;
                            for (int axis = 0; axis < 3; ++axis)
                                ik_drag.live[axis] = bm.live[axis];
                            ik_drag.override_until = now + .35;
                            ik_drag.override_seq = rig_poses ? rig_poses->sequence : 0;
                            scene_sandbox_runtime::set_ik_drag_override(bm.uid, rig::Limb(limb),
                                                                        bm.live, bm.roll);
                            ik_drag.override_active = true;
                            bm.active = false;
                        } else {
                            cancel();
                        }
                    } else {
                        pose[0] = double(rig::kIkPelvisPart);
                        pose[1] = double(bm.live[2]);
                        pose[6] = 0.0;
                        if (d.send(EditorAction::SceneSandboxRigIk, double(index), &pose)) {
                            auto& edit = sandbox.ik_edit;
                            if (edit.uid == bm.uid) {
                                edit.value.pelvis_z = bm.live[2];
                                edit.until = now + 1.0;
                            }
                            bm.pelvis_hold = true;
                            bm.pelvis_uid = bm.uid;
                            bm.pelvis_z = bm.live[2];
                            bm.pelvis_until = now + .35;
                            bm.pelvis_seq = rig_poses ? rig_poses->sequence : 0;
                            scene_sandbox_runtime::set_ik_pelvis_drag_override(bm.uid, bm.live[2]);
                            bm.active = false;
                        } else {
                            cancel();
                        }
                    }
                    modal_click = lmb_clicked;
                }
            }
            if (modal_click)
                sandbox_pointer_consumed_ = true;
        }
    }

    // The rotate rings around the picked bone: Pitch, Yaw and Roll gimbal
    // rings at a steady 38 px on screen, turning about the bone's own override
    // frame (live angles while dragging, the commit until it publishes).
    rig::RingShape ring_shape{};
    bool rings_ok = false;
    if (rig_live && rig_picked >= 0 && std::size_t(rig_picked) < rig_bones) {
        const ss::Item& owner = scene.items[sandbox.selected];
        rig::RingCamera camera{};
        for (int axis = 0; axis < 6; ++axis)
            camera.pose[axis] = view.pose[std::size_t(axis)];
        camera.horizontal_fov = view.horizontal_fov;
        camera.width = view.width;
        camera.height = view.height;
        rig::Quat frame{};
        if (rig_live->frames.size() >= (std::size_t(rig_picked) + 1) * 4) {
            const float* q = &rig_live->frames[std::size_t(rig_picked) * 4];
            frame = rig::Quat{q[0], q[1], q[2], q[3]};
        } else {
            ss::Transform transform{};
            if (ss::build_transform(owner, transform))
                frame = rig::Quat{transform.quat[0], transform.quat[1], transform.quat[2],
                                  transform.quat[3]};
        }
        rig::BoneAngles angles{};
        const bool same = ring.uid == owner.uid && ring.key == sandbox.rig_bone_key;
        if (bm.active && bm.kind == 0 && bm.uid == owner.uid && bm.key == sandbox.rig_bone_key)
            angles = {bm.live[0], bm.live[1], bm.live[2]};
        else if (same && ring.active)
            angles = {ring.live[0], ring.live[1], ring.live[2]};
        else if (same && ring.override_active)
            angles = {ring.sent_angles[0], ring.sent_angles[1], ring.sent_angles[2]};
        else {
            rig::Pose keyed_pose;
            if (const rig::Pose* pose =
                    rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose))
                if (const rig::BoneAngles* found = pose->find(sandbox.rig_bone_key))
                    angles = *found;
        }
        const Vec3 centre = rig_origin(std::size_t(rig_picked));
        const float ring_px = bone_ring_radius_px(view, centre.data(), scale, sandbox);
        rings_ok = rig::build_rings(camera, centre.data(), frame, angles, ring_px, ring_shape);
    }

    const bool object_gizmo = !rig_mode;
    // Stage Collab: a Viewer starts no gesture that would move the stage, and
    // a guest never grabs an object another peer holds the soft lock on (the
    // Host may take it over). Every start below checks this at its own
    // condition, so not even one frame of a drag begins; picking, hovering
    // and Focus stay open for inspection.
    const auto collab_gate = editor_collab_snapshot();
    const bool collab_can_edit = !(collab_gate && collab_gate->view_only());
    const auto may_move = [&](unsigned index) {
        if (!collab_can_edit || index >= scene_count)
            return false;
        return !(collab_gate && !collab_gate->host() &&
                 collab_gate->editing(scene.items[index].uid) != nullptr);
    };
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
        if (selected && object_gizmo) {
            dl->AddCircle(marker.screen, 10 * scale, ink, 24, 1.4f * scale);
            dl->AddCircle(marker.screen, 2.5f * scale, ink, 12);
            const ss::Item preview = live_item(scene.items[index]);
            const double origin_pos[3]{preview.position[0] + walked[index][0],
                                       preview.position[1] + walked[index][1],
                                       preview.position[2] + walked[index][2]};
            const Vec3 origin{origin_pos[0], origin_pos[1], origin_pos[2]};
            const float gizmo_mult = std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f);
            const float gscale = scale * gizmo_mult;
            const double length = gizmo_axis_world_length_scaled(
                view, origin_pos, scale, gizmo_mult, sandbox.gizmo_constant_screen);
            const std::array<Vec3, 3> axes{Vec3{length, 0, 0}, Vec3{0, length, 0},
                                           Vec3{0, 0, length}};
            const std::array<ImVec4, 3> colours{t::curve_x, t::curve_y, t::curve_z};
            if (sandbox.tool == 3) {
                const double ring_r = length * 0.82;
                constexpr int kRingSegs = 40;
                for (int r_axis = 0; r_axis < 3; ++r_axis) {
                    const int u_ax = (r_axis + 1) % 3;
                    const int v_ax = (r_axis + 2) % 3;
                    const ImU32 rcol = t::U32(ImVec4(colours[std::size_t(r_axis)].x,
                                                     colours[std::size_t(r_axis)].y,
                                                     colours[std::size_t(r_axis)].z, 0.72f));
                    ImVec2 prev{};
                    bool has_prev = false;
                    for (int k = 0; k <= kRingSegs; ++k) {
                        const double a = (double(k) / double(kRingSegs)) * 6.283185307179586;
                        Vec3 pt = origin;
                        pt[std::size_t(u_ax)] += std::cos(a) * ring_r;
                        pt[std::size_t(v_ax)] += std::sin(a) * ring_r;
                        ImVec2 scr{};
                        if (project_world(view, pt, scr)) {
                            if (has_prev)
                                dl->AddLine(prev, scr, rcol, 1.4f * scale);
                            prev = scr;
                            has_prev = true;
                        } else {
                            has_prev = false;
                        }
                    }
                }
            }
            const int active_axis = sandbox.gizmo.active && sandbox.gizmo.mode == 0
                                        ? sandbox.gizmo.axis
                                        : (in_scene ? -2 : -1);
            origin_visible = true;
            const float centre_dx = io.MousePos.x - marker.screen.x;
            const float centre_dy = io.MousePos.y - marker.screen.y;
            const float centre_distance = std::sqrt(centre_dx * centre_dx + centre_dy * centre_dy);
            float best_axis_sq = (kGizmoAxisBand * gscale) * (kGizmoAxisBand * gscale);
            for (int axis = 0; axis < 3; ++axis) {
                const Vec3 tip{origin[0] + axes[axis][0], origin[1] + axes[axis][1],
                               origin[2] + axes[axis][2]};
                ImVec2 projected{};
                if (!project_world(view, tip, projected))
                    continue;
                axis_tips[std::size_t(axis)] = projected;
                axis_visible[std::size_t(axis)] = true;
                if (!sandbox.gizmo.active && in_scene && !sandbox.drag_active &&
                    centre_distance > kGizmoCentreRadius * gscale &&
                    (active_axis == -2 || active_axis == axis)) {
                    const float dist_sq = segment_distance_sq(io.MousePos, marker.screen, projected);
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
                    axis == sandbox.gizmo.axis && sandbox.gizmo.active && sandbox.gizmo.mode == 0
                        ? true
                        : axis == hover_axis;
                const ImU32 colour =
                    highlighted ? IM_COL32_WHITE : t::U32(colours[std::size_t(axis)]);
                const float thickness = (highlighted ? 2.4f : 1.4f) * std::max(scale, gscale * 0.85f);
                dl->AddLine(marker.screen, projected, colour, thickness);
                diamond(dl, projected, (highlighted ? 4.0f : 3.0f) * gscale, colour);
            }
            if (!sandbox.gizmo.active && in_scene && !sandbox.drag_active &&
                centre_distance <= kGizmoCentreRadius * gscale && hover_axis < 0)
                hover_center = true;
            const ImU32 centre_ink =
                (hover_center || (sandbox.gizmo.active && sandbox.gizmo.axis < 0))
                    ? t::U32(t::text_primary)
                    : t::U32(t::text_muted);
            dl->AddCircleFilled(marker.screen, (hover_center ? 5.0f : 3.5f) * gscale, centre_ink,
                                16);
            dl->AddCircle(marker.screen, 11 * gscale, centre_ink, 24,
                          (hover_center ? 1.4f : 1.0f) * scale);
        } else {
            dl->AddCircle(marker.screen, (hovered ? 6.5f : 5.0f) * scale, ink, 16, 1.0f * scale);
            diamond(dl, marker.screen, (hovered ? 3.2f : 2.5f) * scale, ink);
        }
    }
    sandbox.hover_axis = hover_axis;
    sandbox.axis_tips_shown = 0;
    for (int axis = 0; axis < 3; ++axis) {
        sandbox.axis_tips[axis] = axis_tips[std::size_t(axis)];
        if (axis_visible[std::size_t(axis)])
            sandbox.axis_tips_shown |= 1u << axis;
    }
    bool marker_handle = false;
    if (object_gizmo && sandbox.selected < scene_count && markers[sandbox.selected].on_screen) {
        const float mdx = io.MousePos.x - markers[sandbox.selected].screen.x;
        const float mdy = io.MousePos.y - markers[sandbox.selected].screen.y;
        marker_handle = mdx * mdx + mdy * mdy <=
                        (kGizmoCentreRadius * scale) * (kGizmoCentreRadius * scale);
    }
    // Limb IK diamonds: one at each enabled limb's target (the live drag
    // target, then the commit until it publishes), a faint tether to where the
    // hand or ankle actually reached, and the model X / Y / Z arms on the
    // selected limb. Under the pointer they beat the rotate rings and dots.
    struct IkHandle {
        bool visible = false;
        ImVec2 at{};
        bool end_ok = false;
        ImVec2 end{};
        bool tip_ok[3]{};
        ImVec2 tips[3]{};
        bool pole_visible = false;
        ImVec2 pole_at{};
        bool elbow_ok = false;
        ImVec2 elbow_at{};
        float pole_model[3]{};
    };
    std::array<IkHandle, rig::kLimbCount> ik_handles{};
    std::shared_ptr<const scene_sandbox_runtime::RigInfo> ik_info;
    int ik_hover = -1, ik_hover_axis = -1, ik_pole_hover = -1;
    // C5-5: Projected 14-Pin 3D Viewport Face Controls (strictly highest pick priority).
    struct FacePinScreen {
        bool visible = false;
        ImVec2 at{};
    };
    std::array<FacePinScreen, rig::kFacePinCount> face_pin_screens{};
    float face_pin_alpha = 0.0f;
    float face_pin_eye_px = 64.0f;
    float face_pin_left_px[2]{1.0f, 0.0f};
    float face_pin_up_px[2]{0.0f, -1.0f};
    int face_pin_hover = -1;
    unsigned face_pin_owner_idx = ~0u;
    if (sandbox.selected < scene_count && scene.items[sandbox.selected].rig()) {
        face_pin_owner_idx = sandbox.selected;
    } else if (rig_mode) {
        unsigned first_char = ~0u;
        for (unsigned ci = 0; ci < scene_count; ++ci) {
            if (!scene.items[ci].rig())
                continue;
            if (first_char == ~0u)
                first_char = ci;
            if (d.rig_last_char_uid != 0 && scene.items[ci].uid == d.rig_last_char_uid) {
                face_pin_owner_idx = ci;
                break;
            }
        }
        if (face_pin_owner_idx == ~0u)
            face_pin_owner_idx = first_char;
    }
    const bool want_face_pins =
        sandbox.rig_show_face_pins ||
        (rig_mode && sandbox.rig_page == 0 && sandbox.pose_section == 2 &&
         !sandbox.rig_face_pins_auto_suppressed);
    std::shared_ptr<const scene_sandbox_runtime::RigInfo> face_pin_info;
    if (want_face_pins && face_pin_owner_idx < scene_count) {
        const ss::Item& owner = scene.items[face_pin_owner_idx];
        face_pin_info =
            (rig_live && rig_live->uid == owner.uid) ? rig_live : scene_sandbox_runtime::rig_info(owner.uid);
        if (face_pin_info && face_pin_info->preset != rig::Preset::Bind &&
            face_pin_info->face_pins.valid) {
            const auto& ff = face_pin_info->face_pins;
            const Vec3 mid{double(ff.eye_mid_world[0]), double(ff.eye_mid_world[1]),
                           double(ff.eye_mid_world[2])};
            const double half_span = 0.5 * double(ff.eye_span_world);
            const Vec3 p_l{mid[0] + double(ff.left_world[0]) * half_span,
                           mid[1] + double(ff.left_world[1]) * half_span,
                           mid[2] + double(ff.left_world[2]) * half_span};
            const Vec3 p_r{mid[0] - double(ff.left_world[0]) * half_span,
                           mid[1] - double(ff.left_world[1]) * half_span,
                           mid[2] - double(ff.left_world[2]) * half_span};
            const Vec3 p_u{mid[0] + double(ff.up_world[0]) * half_span,
                           mid[1] + double(ff.up_world[1]) * half_span,
                           mid[2] + double(ff.up_world[2]) * half_span};
            ImVec2 s_mid{}, s_l{}, s_r{}, s_u{};
            if (project_world(view, mid, s_mid) && project_world(view, p_l, s_l) &&
                project_world(view, p_r, s_r) && project_world(view, p_u, s_u)) {
                const float lx = s_l.x - s_r.x, ly = s_l.y - s_r.y;
                const float span_px = std::hypot(lx, ly);
                face_pin_eye_px = span_px;
                if (span_px > 1.0f) {
                    face_pin_left_px[0] = lx / span_px;
                    face_pin_left_px[1] = ly / span_px;
                }
                const float ux = s_u.x - s_mid.x, uy = s_u.y - s_mid.y;
                const float ulen = std::hypot(ux, uy);
                if (ulen > 1.0f) {
                    face_pin_up_px[0] = ux / ulen;
                    face_pin_up_px[1] = uy / ulen;
                }
                const double cam_w[3]{view.pose[0], view.pose[1], view.pose[2]};
                face_pin_alpha = rig::face_pin_span_alpha(span_px, scale) *
                                 rig::face_pin_facing_alpha(ff.forward_world, ff.head_world, cam_w);
                if (face_pin_alpha >= 0.15f) {
                    for (std::size_t pi = 0; pi < rig::kFacePinCount; ++pi) {
                        const auto& anchor = ff.pins[pi];
                        if (!anchor.valid)
                            continue;
                        const Vec3 wp{double(anchor.world_pos[0]), double(anchor.world_pos[1]),
                                      double(anchor.world_pos[2])};
                        face_pin_screens[pi].visible = project_world(view, wp, face_pin_screens[pi].at);
                    }
                    if (in_scene && !sandbox.busy()) {
                        const float pscale =
                            rig::face_pin_scale(face_pin_eye_px, scale, sandbox.bone_dot_scale);
                        float best_sq = (8.5f * pscale) * (8.5f * pscale);
                        for (std::size_t pi = 0; pi < rig::kFacePinCount; ++pi) {
                            if (!face_pin_screens[pi].visible)
                                continue;
                            const float dx = io.MousePos.x - face_pin_screens[pi].at.x;
                            const float dy = io.MousePos.y - face_pin_screens[pi].at.y;
                            const float d2 = dx * dx + dy * dy;
                            if (d2 <= best_sq) {
                                best_sq = d2;
                                face_pin_hover = int(pi);
                            }
                        }
                    }
                }
            }
        }
    }
    sandbox.face_pin_hover = face_pin_hover;
    if ((rig_mode || sandbox.rig_show_bone) && sandbox.selected < scene_count &&
        scene.items[sandbox.selected].rig()) {
        const ss::Item& owner = scene.items[sandbox.selected];
        ik_info = rig_live ? rig_live : scene_sandbox_runtime::rig_info(owner.uid);
        if (ik_info && ik_info->preset == rig::Preset::Bind)
            ik_info = nullptr;
        if (ik_info && ik_info->uid == owner.uid && ik_info->ik_mask) {
            rig::Pose keyed_pose;
            const rig::Pose* pose =
                rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose);
            const rig::LimbIk& ik = ik_shown(sandbox, owner.uid, pose, now);
            const bool dragging_owner =
                (ik_drag.active || ik_drag.override_active) && ik_drag.uid == owner.uid;
            for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb) {
                const bool modal_held =
                    bm.active && bm.kind == 1 && bm.uid == owner.uid && bm.limb == int(limb);
                const bool held = !modal_held && dragging_owner && ik_drag.limb == int(limb) &&
                                  !ik_drag.pole_mode;
                const bool pole_held = !modal_held && dragging_owner &&
                                       ik_drag.limb == int(limb) && ik_drag.pole_mode;
                const bool leg = limb == std::size_t(rig::Limb::LegL) ||
                                 limb == std::size_t(rig::Limb::LegR);
                if (leg && ik_info->clip_driving_legs &&
                    ik.limbs[limb].target_space == rig::IkSpace::Model)
                    continue;
                if (!(ik_info->ik_mask & (1u << limb)) ||
                    (!ik.limbs[limb].enabled && !held && !pole_held && !modal_held))
                    continue;
                const float* target = modal_held ? bm.live
                                      : held     ? ik_drag.live
                                                 : (ik.limbs[limb].target_space == rig::IkSpace::Model
                                                        ? ik.limbs[limb].target
                                                        : ik_info->ik_end[limb]);
                IkHandle& handle = ik_handles[limb];
                const Vec3 world = ik_to_world(*ik_info, target);
                handle.visible = project_world(view, world, handle.at);
                // C5-6: Project elbow & hollow pole diamond in model space.
                if (pole_held) {
                    for (int a = 0; a < 3; ++a)
                        handle.pole_model[a] = ik_drag.live[a];
                } else if (ik.limbs[limb].pole_mode == rig::PoleMode::Position &&
                           ik.limbs[limb].pole_space == rig::IkSpace::Model) {
                    for (int a = 0; a < 3; ++a)
                        handle.pole_model[a] = ik.limbs[limb].pole[a];
                } else {
                    rig::promote_roll_to_pole(ik_info->ik_elbow[limb], ik_info->ik_pole_dir[limb],
                                              ik_info->ik_limb_length[limb], handle.pole_model);
                }
                handle.elbow_ok =
                    project_world(view, ik_to_world(*ik_info, ik_info->ik_elbow[limb]),
                                  handle.elbow_at);
                handle.pole_visible =
                    project_world(view, ik_to_world(*ik_info, handle.pole_model), handle.pole_at);
                if (!handle.visible)
                    continue;
                if (ik_info->ik_solved & (1u << limb))
                    handle.end_ok =
                        project_world(view, ik_to_world(*ik_info, ik_info->ik_end[limb]), handle.end);
                if (sandbox.ik_limb != int(limb))
                    continue;
                for (int axis = 0; axis < 3; ++axis) {
                    const Vec3 direction = ik_world_axis(*ik_info, axis);
                    const double length = kIkAxisLength * double(ik_info->root_scale);
                    handle.tip_ok[axis] = project_world(
                        view,
                        Vec3{world[0] + direction[0] * length, world[1] + direction[1] * length,
                             world[2] + direction[2] * length},
                        handle.tips[axis]);
                }
            }
            if (in_scene && !sandbox.busy() && face_pin_hover < 0 && hover_axis < 0 &&
                !hover_center && !marker_handle) {
                const float dscale = scale * std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f);
                const float core = 9 * dscale;
                float best_sq = (8 * dscale) * (8 * dscale);
                if (sandbox.ik_limb >= 0 && sandbox.ik_limb < int(rig::kLimbCount)) {
                    const IkHandle& handle = ik_handles[std::size_t(sandbox.ik_limb)];
                    const float cx = io.MousePos.x - handle.at.x, cy = io.MousePos.y - handle.at.y;
                    if (handle.visible && cx * cx + cy * cy > core * core)
                        for (int axis = 0; axis < 3; ++axis) {
                            if (!handle.tip_ok[axis])
                                continue;
                            const float dist_sq =
                                segment_distance_sq(io.MousePos, handle.at, handle.tips[axis]);
                            if (dist_sq <= best_sq) {
                                best_sq = dist_sq;
                                ik_hover = sandbox.ik_limb;
                                ik_hover_axis = axis;
                            }
                        }
                }
                if (ik_hover < 0) {
                    best_sq = (10 * dscale) * (10 * dscale);
                    for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb) {
                        const IkHandle& handle = ik_handles[limb];
                        if (!handle.visible)
                            continue;
                        const float hx = io.MousePos.x - handle.at.x;
                        const float hy = io.MousePos.y - handle.at.y;
                        if (hx * hx + hy * hy <= best_sq) {
                            best_sq = hx * hx + hy * hy;
                            ik_hover = int(limb);
                        }
                    }
                }
                if (ik_hover < 0) {
                    best_sq = (10 * dscale) * (10 * dscale);
                    for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb) {
                        const IkHandle& handle = ik_handles[limb];
                        if (!handle.pole_visible)
                            continue;
                        const float px = io.MousePos.x - handle.pole_at.x;
                        const float py = io.MousePos.y - handle.pole_at.y;
                        if (px * px + py * py <= best_sq) {
                            best_sq = px * px + py * py;
                            ik_pole_hover = int(limb);
                        }
                    }
                }
            }
        }
    }
    sandbox.ik_hover = ik_hover;
    sandbox.ik_hover_axis = ik_hover_axis;
    sandbox.ik_pole_hover = ik_pole_hover;
    int hover_ring = -1;
    if (rings_ok) {
        if (in_scene && !sandbox.busy() && face_pin_hover < 0 && hover_axis < 0 && !hover_center &&
            !marker_handle && ik_hover < 0 && ik_pole_hover < 0)
            hover_ring = rig::pick_ring(ring_shape, io.MousePos.x, io.MousePos.y,
                                        rig::kRingHitPx * scale);
        const ImVec4 colours[3]{t::Rgb(ui::rail::DANGER), t::curve_y, t::curve_x};
        const int dragged = ring.active ? ring.ring : -1;
        for (int at = 0; at < 6; ++at) {
            const int which = at % 3;
            const bool hot = dragged == which || (dragged < 0 && hover_ring == which);
            if (hot != (at >= 3))
                continue;
            const bool quiet = dragged >= 0 && dragged != which;
            const float alpha = hot ? 1.0f : quiet ? 0.22f : 0.72f;
            const float weight = (hot ? 2.6f : 1.6f) * scale;
            const ImU32 colour = tint(colours[which], alpha);
            for (int k = 0; k < rig::kRingSegments; ++k) {
                const int next = (k + 1) % rig::kRingSegments;
                if (!ring_shape.visible[which][k] || !ring_shape.visible[which][next])
                    continue;
                dl->AddLine(ImVec2(ring_shape.points[which][k][0], ring_shape.points[which][k][1]),
                            ImVec2(ring_shape.points[which][next][0],
                                   ring_shape.points[which][next][1]),
                            colour, weight);
            }
        }
        if (ring.active) {
            dl->AddLine(ImVec2(ring_shape.centre[0], ring_shape.centre[1]), io.MousePos,
                        tint(colours[std::clamp(ring.ring, 0, 2)], 0.55f), 1.0f * scale);
        }
    }
    sandbox.ring_hover = hover_ring;
    const float bone_radius = 9 * scale * std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f);
    auto pick_rig_control = [&](float mx, float my) -> int {
        if (!rig_live)
            return -1;
        const float edge_band = 8.0f * scale;
        auto seg_dist = [](float px, float py, ImVec2 a, ImVec2 b) -> float {
            const float vx = b.x - a.x, vy = b.y - a.y;
            const float len2 = vx * vx + vy * vy;
            const float t = len2 > 1e-5f
                                ? std::clamp(((px - a.x) * vx + (py - a.y) * vy) / len2, 0.0f, 1.0f)
                                : 0.0f;
            const float cx = a.x + vx * t, cy = a.y + vy * t;
            return std::hypot(px - cx, py - cy);
        };
        auto point_in_poly = [](float px, float py, const std::vector<ImVec2>& poly) -> bool {
            bool inside = false;
            const std::size_t n = poly.size();
            for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
                const bool cross = (poly[i].y > py) != (poly[j].y > py);
                if (cross && px < (poly[j].x - poly[i].x) * (py - poly[i].y) /
                                          ((poly[j].y - poly[i].y) + 1e-6f) +
                                      poly[i].x)
                    inside = !inside;
            }
            return inside;
        };
        int best_bone = -1;
        float best_dist = 1e9f;
        int best_prio = -1;
        auto consider = [&](int bone, float dist, int prio) {
            if (best_bone < 0 || dist < best_dist - 1.0f ||
                (std::abs(dist - best_dist) <= 1.0f &&
                 (prio > best_prio || (prio == best_prio && dist < best_dist)))) {
                best_bone = bone;
                best_dist = dist;
                best_prio = prio;
            }
        };
        for (const auto& dot : bone_dots) {
            if (!dot.visible)
                continue;
            const float d = std::hypot(mx - dot.x, my - dot.y);
            if (d <= bone_radius)
                consider(dot.bone, d, 0);
        }
        int interior_bone = -1;
        int interior_prio = -1;
        if (sandbox.rig_shape_controls && !rig_shapes.empty()) {
            const float min_area = 16.0f * scale * scale;
            for (const auto& shape : rig_shapes) {
                if (rings_ok && shape.bone == rig_picked)
                    continue;
                float min_d = 1e9f;
                for (const auto& seg : shape.segs)
                    min_d = std::min(min_d, seg_dist(mx, my, seg.a, seg.b));
                if (min_d <= edge_band)
                    consider(shape.bone, min_d, shape.priority);
                else if (shape.compact && shape.poly.size() >= 3 && shape.poly_area >= min_area &&
                         point_in_poly(mx, my, shape.poly) && shape.priority > interior_prio) {
                    interior_bone = shape.bone;
                    interior_prio = shape.priority;
                }
            }
        }
        if (best_bone < 0 && interior_bone >= 0)
            return interior_bone;
        return best_bone;
    };
    int hover_bone = -1;
    if (rig_live && in_scene && !sandbox.busy() && face_pin_hover < 0 && hover_axis < 0 &&
        !hover_center && !marker_handle && hover_ring < 0 && ik_hover < 0 && ik_pole_hover < 0)
        hover_bone = pick_rig_control(io.MousePos.x, io.MousePos.y);
    sandbox.rig_hover_bone = hover_bone;
    for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb) {
        const IkHandle& handle = ik_handles[limb];
        if (!handle.visible)
            continue;
        const bool selected = sandbox.ik_limb == int(limb);
        const bool dragged = ik_drag.active && ik_drag.limb == int(limb);
        const bool hovered = ik_hover == int(limb) && ik_hover_axis < 0;
        if (handle.end_ok) {
            const float gx = handle.end.x - handle.at.x, gy = handle.end.y - handle.at.y;
            if (gx * gx + gy * gy > (4 * scale) * (4 * scale))
                dl->AddLine(handle.end, handle.at, tint(t::accent_default, 0.45f), 1.0f * scale);
        }
        if (selected) {
            const std::array<ImVec4, 3> colours{t::curve_x, t::curve_y, t::camera_marker_selected};
            for (int axis = 0; axis < 3; ++axis) {
                if (!handle.tip_ok[axis])
                    continue;
                const bool hot = (ik_drag.active && ik_drag.axis == axis && dragged) ||
                                 (ik_hover == int(limb) && ik_hover_axis == axis);
                const ImU32 colour = hot ? IM_COL32_WHITE : tint(colours[std::size_t(axis)], 0.85f);
                dl->AddLine(handle.at, handle.tips[axis], colour, (hot ? 2.2f : 1.3f) * scale);
                diamond(dl, handle.tips[axis], (hot ? 3.6f : 2.8f) * scale, colour);
            }
        }
        const float dscale = scale * std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f);
        const float radius = (hovered || dragged ? 7.0f : 6.0f) * dscale;
        diamond(dl, handle.at, radius + 1.6f * dscale, IM_COL32(8, 10, 12, 170));
        const ImU32 fill = selected || dragged ? t::U32(t::accent_default)
                           : hovered          ? t::U32(t::text_primary)
                                              : tint(t::text_muted, 0.9f);
        diamond(dl, handle.at, radius, fill);
        if (selected || dragged)
            diamond(dl, handle.at, 2.0f * dscale, IM_COL32(8, 10, 12, 220));
        // C5-6: Hollow rotated IK pole diamond + dashed leader line to elbow/knee.
        if (handle.pole_visible) {
            const bool pole_dragged = ik_drag.active && ik_drag.pole_mode &&
                                      ik_drag.limb == int(limb);
            const bool pole_hov = ik_pole_hover == int(limb);
            if (handle.elbow_ok) {
                const float lx = handle.pole_at.x - handle.elbow_at.x;
                const float ly = handle.pole_at.y - handle.elbow_at.y;
                const float ldist = std::hypot(lx, ly);
                if (ldist > 4.0f * scale) {
                    const ImU32 lcol =
                        (pole_hov || pole_dragged) ? tint(t::key_gold, 0.85f)
                                                   : tint(t::text_muted, 0.55f);
                    const float step = 5.0f * scale;
                    const int segs = std::clamp(int(ldist / (step * 1.8f)), 2, 24);
                    for (int si = 0; si < segs; ++si) {
                        const float t0 = float(si) / float(segs);
                        const float t1 = std::min(1.0f, t0 + 0.55f / float(segs));
                        dl->AddLine(ImVec2(handle.elbow_at.x + lx * t0,
                                           handle.elbow_at.y + ly * t0),
                                    ImVec2(handle.elbow_at.x + lx * t1,
                                           handle.elbow_at.y + ly * t1),
                                    lcol, 1.0f * scale);
                    }
                }
            }
            const float pr = (pole_hov || pole_dragged ? 6.5f : 5.5f) * dscale;
            const ImVec2 pts[4] = {
                ImVec2(handle.pole_at.x, handle.pole_at.y - pr),
                ImVec2(handle.pole_at.x + pr, handle.pole_at.y),
                ImVec2(handle.pole_at.x, handle.pole_at.y + pr),
                ImVec2(handle.pole_at.x - pr, handle.pole_at.y),
            };
            dl->AddPolyline(pts, 4, IM_COL32(8, 10, 12, 185), ImDrawFlags_Closed, 3.0f * dscale);
            const ImU32 pcol = pole_dragged || pole_hov ? t::U32(t::key_gold)
                               : selected               ? tint(t::accent_default, 0.92f)
                                                        : tint(t::text_primary, 0.78f);
            dl->AddPolyline(pts, 4, pcol, ImDrawFlags_Closed, 1.5f * dscale);
        }
    }
    // C5-5: Draw tiny Kara-styled 14-Pin 3D Viewport Face Controls.
    if (face_pin_alpha >= 0.15f && face_pin_info) {
        const float pscale = rig::face_pin_scale(face_pin_eye_px, scale, sandbox.bone_dot_scale);
        for (std::size_t pi = 0; pi < rig::kFacePinCount; ++pi) {
            if (!face_pin_screens[pi].visible)
                continue;
            const bool is_active = fp_drag.active && fp_drag.pin == int(pi);
            const bool is_hov = !fp_drag.active && face_pin_hover == int(pi);
            const float pin_a =
                face_pin_alpha * (fp_drag.active ? (is_active ? 1.0f : 0.22f) : 1.0f);
            const ImVec2 pt = face_pin_screens[pi].at;
            if (pi == std::size_t(rig::FacePinId::EyeAim)) {
                const float r = (is_hov || is_active ? 5.6f : 5.0f) * pscale;
                dl->AddCircle(pt, r + 1.0f * pscale,
                              IM_COL32(8, 10, 12, int(175.0f * pin_a)), 20, 2.2f * pscale);
                dl->AddCircle(pt, r,
                              tint(is_hov || is_active ? t::key_gold : t::accent_default, pin_a),
                              20, 1.25f * pscale);
                dl->AddCircleFilled(pt, 1.6f * pscale, tint(t::text_primary, pin_a), 10);
            } else {
                const float r = (is_hov || is_active ? 4.5f : 3.5f) * pscale;
                dl->AddCircleFilled(pt, r + 1.2f * pscale,
                                    IM_COL32(8, 10, 12, int(175.0f * pin_a)), 16);
                const ImVec4 col = (is_hov || is_active) ? t::key_gold
                                   : (face_pin_info->face_pins.pins[pi].side == 0u
                                          ? t::accent_default
                                          : t::text_primary);
                dl->AddCircleFilled(pt, r * 0.65f, tint(col, 0.85f * pin_a), 14);
                dl->AddCircle(pt, r, tint(col, pin_a), 16, 1.15f * pscale);
            }
        }
        if (fp_drag.active && fp_drag.readout[0]) {
            readout_pill(dl, io.MousePos, fp_drag.readout, io.DisplaySize, scale);
        }
    }
    if (origin_visible) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!axis_visible[std::size_t(axis)])
                continue;
            const bool active =
                (sandbox.gizmo.active && sandbox.gizmo.mode == 0 && sandbox.gizmo.axis == axis) ||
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
    if (face_pin_hover >= 0 && !fp_drag.active) {
        const ImVec2 pt = face_pin_screens[std::size_t(face_pin_hover)].at;
        name_pill(dl, ImVec2(pt.x, pt.y + 11 * scale),
                  rig::face_pin_label(rig::FacePinId(face_pin_hover)), io.DisplaySize, scale);
    } else if (ik_hover >= 0) {
        const IkHandle& handle = ik_handles[std::size_t(ik_hover)];
        char label[48];
        if (ik_hover_axis >= 0)
            std::snprintf(label, sizeof(label), "%s \xC2\xB7 %s", rig::kLimbLabels[ik_hover],
                          ik_hover_axis == 0 ? "X" : ik_hover_axis == 1 ? "Y" : "Z");
        else
            std::snprintf(label, sizeof(label), "%s", rig::kLimbLabels[ik_hover]);
        name_pill(dl, ImVec2(handle.at.x, handle.at.y + 12 * scale), label, io.DisplaySize, scale);
    } else if (ik_pole_hover >= 0) {
        const IkHandle& handle = ik_handles[std::size_t(ik_pole_hover)];
        char label[48];
        std::snprintf(label, sizeof(label), "%s Pole", rig::kLimbLabels[ik_pole_hover]);
        name_pill(dl, ImVec2(handle.pole_at.x, handle.pole_at.y + 12 * scale), label,
                  io.DisplaySize, scale);
    } else if (hover_ring >= 0 && rings_ok) {
        const ss::Item& owner = scene.items[sandbox.selected];
        rig::BoneAngles angles{};
        rig::Pose keyed_pose;
        if (const rig::Pose* pose =
                rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose))
            if (const rig::BoneAngles* found = pose->find(sandbox.rig_bone_key))
                angles = *found;
        if (ring.override_active && ring.uid == owner.uid && ring.key == sandbox.rig_bone_key)
            angles = {ring.sent_angles[0], ring.sent_angles[1], ring.sent_angles[2]};
        const float values[3]{angles.pitch, angles.yaw, angles.roll};
        char label[48];
        std::snprintf(label, sizeof(label), "%s \xC2\xB7 %+.0f\xC2\xB0", kRingNames[hover_ring],
                      values[hover_ring]);
        readout_pill(dl, io.MousePos, label, io.DisplaySize, scale);
    } else if (hover_bone >= 0 && std::size_t(hover_bone) < rig_bones) {
        const auto dot = std::find_if(bone_dots.begin(), bone_dots.end(),
                                      [&](const rig::ScreenDot& d) { return d.bone == hover_bone; });
        if (dot != bone_dots.end()) {
            const std::string name = fit_label(rig_live->names[std::size_t(hover_bone)].c_str(), 240);
            name_pill(dl, ImVec2(dot->x, dot->y + 12 * scale), name.c_str(), io.DisplaySize, scale);
        }
    } else if (hover_object >= 0 && hover_axis < 0 && !hover_center) {
        const auto& item = scene.items[unsigned(hover_object)];
        const std::string name = fit_label(item.name[0] ? item.name
                                                        : (item.is_light     ? "Light"
                                                           : item.plume()    ? "Plume"
                                                           : item.fog_volume() ? "Fog volume"
                                                                             : "Prop"),
                                           240);
        name_pill(dl, markers[unsigned(hover_object)].screen, name.c_str(), io.DisplaySize, scale);
    }

    if (sandbox.drag_active || sandbox.gizmo.active || ring.active || ik_drag.active ||
        fp_drag.active)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    else if (in_scene && !sandbox.busy() &&
             (face_pin_hover >= 0 || hover_ring >= 0 || ik_hover >= 0 || ik_pole_hover >= 0 ||
              hover_axis >= 0 || hover_center || hover_bone >= 0 || hover_object >= 0))
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    // Click priority: FacePin > IkEndEffector > IkPoleDiamond > Ring > Bone > Gizmo > Object
    if (in_scene && ImGui::IsMouseClicked(0) && !modal_click && face_pin_hover >= 0 &&
        face_pin_info && face_pin_owner_idx < scene_count && !sandbox.busy() &&
        may_move(face_pin_owner_idx)) {
        sandbox_pointer_consumed_ = true;
        const ss::Item& owner = scene.items[face_pin_owner_idx];
        rig::Pose keyed_pose;
        const rig::Pose* pose =
            rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose);
        std::array<std::int8_t, rig::kDetailCount> base_details{};
        if (pose)
            base_details = pose->details;
        if (fp_drag.override_active && fp_drag.uid == owner.uid)
            base_details = fp_drag.live_details;
        else if (fp_drag.override_active) {
            scene_sandbox_runtime::clear_face_drag_override();
            fp_drag.override_active = false;
        }
        if (ImGui::IsMouseDoubleClicked(0)) {
            auto reset_details = base_details;
            const bool mirror = sandbox.rig_face_pins_mirror || io.KeyShift;
            if (rig::reset_face_pin_channels(rig::FacePinId(face_pin_hover), mirror,
                                             reset_details)) {
                double packed[7]{};
                if (rig::pack_face_pin_action(base_details, reset_details, 0, packed) > 0) {
                    CameraPose cp{};
                    for (int i = 0; i < 7; ++i)
                        cp[i] = packed[i];
                    if (d.send(EditorAction::SceneSandboxRigFacePins, double(face_pin_owner_idx),
                               &cp)) {
                        if (sandbox.detail_edit.uid == owner.uid) {
                            sandbox.detail_edit.value = reset_details;
                            sandbox.detail_edit.until = now + 1.0;
                        }
                        fp_drag.uid = owner.uid;
                        fp_drag.live_details = reset_details;
                        fp_drag.override_until = now + .35;
                        fp_drag.override_seq = rig_poses ? rig_poses->sequence : 0;
                        scene_sandbox_runtime::set_face_drag_override(fp_drag.uid, reset_details);
                        fp_drag.override_active = true;
                    } else {
                        clear_face_pin_drag();
                    }
                }
            } else if (fp_drag.override_active) {
                clear_face_pin_drag();
            }
        } else {
            set_sandbox_pose_section(2);
            fp_drag.active = true;
            fp_drag.moved_3px = false;
            fp_drag.pin = face_pin_hover;
            fp_drag.uid = owner.uid;
            fp_drag.x_mirror = sandbox.rig_face_pins_mirror;
            fp_drag.start_details = base_details;
            fp_drag.live_details = base_details;
            fp_drag.base_mouse = io.MousePos;
            fp_drag.head_left_px[0] = face_pin_left_px[0];
            fp_drag.head_left_px[1] = face_pin_left_px[1];
            fp_drag.head_up_px[0] = face_pin_up_px[0];
            fp_drag.head_up_px[1] = face_pin_up_px[1];
            fp_drag.eye_span_px = std::max(face_pin_eye_px, 24.0f);
            fp_drag.readout[0] = '\0';
            fp_drag.override_until = -1;
            fp_drag.override_seq = 0;
            scene_sandbox_runtime::set_face_drag_override(fp_drag.uid, fp_drag.live_details);
            fp_drag.override_active = true;
        }
    } else if (in_scene && ImGui::IsMouseClicked(0) && !modal_click && ik_hover >= 0 && ik_info &&
               !sandbox.busy() && may_move(sandbox.selected)) {
        sandbox_pointer_consumed_ = true;
        const ss::Item& owner = scene.items[sandbox.selected];
        const std::size_t limb = std::size_t(ik_hover);
        rig::Pose keyed_pose;
        const rig::Pose* pose =
            rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose);
        const rig::LimbTarget shown = ik_shown(sandbox, owner.uid, pose, now).limbs[limb];
        // Dragging operates in Model space (matching ik_to_world / ik_to_model /
        // set_ik_drag_override); start from the live solved Model end-effector
        // whenever the limb is authored in World/Pelvis/Object space, then convert
        // back to the authored space on release.
        float base[3]{
            shown.target_space == rig::IkSpace::Model ? shown.target[0] : ik_info->ik_end[limb][0],
            shown.target_space == rig::IkSpace::Model ? shown.target[1] : ik_info->ik_end[limb][1],
            shown.target_space == rig::IkSpace::Model ? shown.target[2] : ik_info->ik_end[limb][2]};
        float roll = shown.roll;
        if (ik_drag.override_active && ik_drag.uid == owner.uid && ik_drag.limb == int(limb) &&
            !ik_drag.pole_mode) {
            for (int axis = 0; axis < 3; ++axis)
                base[axis] = ik_drag.live[axis];
            roll = ik_drag.roll;
        } else if (ik_drag.override_active) {
            scene_sandbox_runtime::clear_ik_drag_override();
        }
        sandbox.ik_limb = int(limb);
        set_sandbox_pose_section(5);
        ik_drag.active = true;
        ik_drag.pole_mode = false;
        ik_drag.moved_3px = false;
        ik_drag.limb = int(limb);
        ik_drag.axis = ik_hover_axis;
        ik_drag.uid = owner.uid;
        ik_drag.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
        ik_drag.roll = roll;
        ik_drag.base_mouse = io.MousePos;
        for (int axis = 0; axis < 3; ++axis)
            ik_drag.start[axis] = ik_drag.base[axis] = ik_drag.live[axis] = base[axis];
        ik_drag.override_until = -1;
        ik_drag.override_seq = 0;
        scene_sandbox_runtime::set_ik_drag_override(ik_drag.uid, rig::Limb(limb), ik_drag.live,
                                                    ik_drag.roll);
        ik_drag.override_active = true;
    } else if (in_scene && ImGui::IsMouseClicked(0) && !modal_click && ik_pole_hover >= 0 &&
               ik_info && !sandbox.busy() && may_move(sandbox.selected)) {
        sandbox_pointer_consumed_ = true;
        const ss::Item& owner = scene.items[sandbox.selected];
        const std::size_t limb = std::size_t(ik_pole_hover);
        const IkHandle& handle = ik_handles[limb];
        if (ik_drag.override_active)
            scene_sandbox_runtime::clear_ik_drag_override();
        sandbox.ik_limb = int(limb);
        set_sandbox_pose_section(5);
        ik_drag.active = true;
        ik_drag.pole_mode = true;
        ik_drag.moved_3px = false;
        ik_drag.limb = int(limb);
        ik_drag.axis = -1;
        ik_drag.uid = owner.uid;
        ik_drag.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
        ik_drag.base_mouse = io.MousePos;
        for (int axis = 0; axis < 3; ++axis)
            ik_drag.start[axis] = ik_drag.base[axis] = ik_drag.live[axis] = handle.pole_model[axis];
        ik_drag.override_until = -1;
        ik_drag.override_seq = 0;
        scene_sandbox_runtime::set_ik_pole_drag_override(ik_drag.uid, rig::Limb(limb),
                                                         ik_drag.live);
        ik_drag.override_active = true;
    } else if (in_scene && ImGui::IsMouseClicked(0) && !modal_click && !sandbox.drag_active &&
               !sandbox.gizmo.active && !ring.active && !ik_drag.active && !fp_drag.active) {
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
        if (object_gizmo && sandbox.selected < scene_count && markers[sandbox.selected].on_screen) {
            const ImVec2 origin = markers[sandbox.selected].screen;
            const float origin_dx = io.MousePos.x - origin.x;
            const float origin_dy = io.MousePos.y - origin.y;
            const float origin_distance_sq = origin_dx * origin_dx + origin_dy * origin_dy;
            const float centre_sq = (kGizmoCentreRadius * scale) * (kGizmoCentreRadius * scale);
            if (origin_distance_sq > centre_sq) {
                float best_axis_sq = (kGizmoAxisBand * scale) * (kGizmoAxisBand * scale);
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
            centre_hit = axis_hit < 0 && origin_distance_sq <= centre_sq;
        }
        const int bone_hit = pick_rig_control(io.MousePos.x, io.MousePos.y);
        const int ring_hit =
            rings_ok ? rig::pick_ring(ring_shape, io.MousePos.x, io.MousePos.y,
                                      rig::kRingHitPx * scale)
                     : -1;
        // A locked selection keeps its handles out of the click: it picks.
        const bool selected_movable = may_move(sandbox.selected);
        const rig::ViewportClick click = rig::resolve_click(
            false, false,
            object_gizmo && selected_movable && (axis_hit >= 0 || centre_hit || marker_handle),
            selected_movable ? ring_hit : -1, bone_hit, hit);
        if (click == rig::ViewportClick::Ring) {
            // Grab a ring: start from the published angles (or a commit that
            // has not published yet) and preview every frame from here.
            sandbox_pointer_consumed_ = true;
            const ss::Item& owner = scene.items[sandbox.selected];
            const std::uint32_t key = sandbox.rig_bone_key;
            rig::BoneAngles base{};
            rig::Pose keyed_pose;
            if (const rig::Pose* pose =
                    rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose))
                if (const rig::BoneAngles* found = pose->find(key))
                    base = *found;
            if (ring.override_active && ring.uid == owner.uid && ring.key == key)
                base = {ring.sent_angles[0], ring.sent_angles[1], ring.sent_angles[2]};
            else if (ring.override_active)
                scene_sandbox_runtime::clear_bone_drag_override();
            if (rig::ring_drag_begin(ring_shape, ring_hit, io.MousePos.x, io.MousePos.y,
                                     ring.math)) {
                ring.active = true;
                ring.moved_3px = false;
                ring.base_mouse = io.MousePos;
                ring.ring = ring_hit;
                ring.uid = owner.uid;
                ring.key = key;
                ring.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
                const float start[3]{base.pitch, base.yaw, base.roll};
                for (int axis = 0; axis < 3; ++axis)
                    ring.start[axis] = ring.base[axis] = ring.live[axis] = start[axis];
                ring.sent = false;
                ring.override_until = -1;
                ring.override_seq = 0;
                scene_sandbox_runtime::set_bone_drag_override(ring.uid, ring.key, ring.live);
                ring.override_active = true;
            } else {
                ring.override_active = false;
            }
        } else if (click == rig::ViewportClick::Bone && std::size_t(bone_hit) < rig_bones) {
            sandbox_pointer_consumed_ = true;
            const std::uint32_t hit_key = rig::bone_key(rig_live->names[std::size_t(bone_hit)]);
            if (sandbox.bone_picker.open()) {
                sandbox.bone_picker.viewport_picked_key = hit_key;
                std::snprintf(sandbox.bone_picker.viewport_picked_name,
                              sizeof(sandbox.bone_picker.viewport_picked_name), "%s",
                              rig_live->names[std::size_t(bone_hit)].c_str());
            } else {
                sandbox.rig_bone_key = hit_key;
                sandbox.rig_bone_viewport_uid = scene.items[sandbox.selected].uid;
                set_sandbox_pose_section(4);
                const auto& cls = rig_live->classes[std::size_t(bone_hit)];
                const bool in_all = sandbox.rig_region == int(rig::Region::Count) &&
                                    rig::all_bone(rig_live->classes, rig_live->parents,
                                                  std::size_t(bone_hit));
                if (!in_all && sandbox.rig_region != int(cls.region))
                    sandbox.rig_region = int(cls.region);
            }
        } else if (object_gizmo && selected_movable && (axis_hit >= 0 || centre_hit)) {
            sandbox_pointer_consumed_ = true;
            sandbox.rig_bone_viewport_uid = 0;
            const auto& item = scene.items[sandbox.selected];
            begin_gizmo_drag(item, axis_hit >= 0 ? 0 : (sandbox.tool == 3 ? 0 : sandbox.tool),
                             axis_hit, false);
        } else if (hit >= 0) {
            sandbox_pointer_consumed_ = true;
            sandbox.rig_bone_viewport_uid = 0;
            const unsigned index = unsigned(hit);
            const std::uint64_t bit = index < 64u ? (1ull << index) : 0ull;
            if (io.KeyShift && bit) {
                if (sandbox.selected < scene_count && sandbox.selected < 64u)
                    sandbox.multi_select_mask |= (1ull << sandbox.selected);
                if ((sandbox.multi_select_mask & bit) && sandbox.multi_select_mask != bit)
                    sandbox.multi_select_mask &= ~bit;
                else
                    sandbox.multi_select_mask |= bit;
            } else {
                sandbox.multi_select_mask = bit;
            }
            if (index != sandbox.selected) {
                sandbox.selected = index;
                sandbox.select_pending = true;
                sandbox.select_pending_seq = 0;
                sandbox.select_pending_until = now + 1;
                sandbox.mirror_uid = scene.items[index].uid;
                d.send(EditorAction::SceneSandboxSelect, index);
            } else if (ImGui::IsMouseDoubleClicked(0)) {
                open_rail_tab(kRailTabScene, true);
            } else if (object_gizmo && may_move(index)) {
                begin_gizmo_drag(scene.items[index], sandbox.tool == 3 ? 0 : sandbox.tool, -1,
                                 false);
            }
        } else if (!io.KeyShift && !sandbox.bone_picker.open() && !studio_palette_open_ &&
                   !studio_settings_open_ && !studio_collab_open_ && !d.customise_open &&
                   !d.shortcuts_open && scene_hit_hovered &&
                   (sandbox.selected < scene_count || sandbox.multi_select_mask != 0)) {
            bool over_ui_part = false;
            auto hit_rect = [&](const ImVec4& rect) {
                return rect.z > rect.x + .5f && rect.w > rect.y + .5f &&
                       io.MousePos.x >= rect.x - 4 * scale &&
                       io.MousePos.x <= rect.z + 4 * scale &&
                       io.MousePos.y >= rect.y - 4 * scale &&
                       io.MousePos.y <= rect.w + 4 * scale;
            };
            for (const ImVec4& rect : d.bar_part_rects) {
                if (hit_rect(rect)) {
                    over_ui_part = true;
                    break;
                }
            }
            if (!over_ui_part) {
                for (const ImVec4& rect : rail_tab_rects_) {
                    if (hit_rect(rect)) {
                        over_ui_part = true;
                        break;
                    }
                }
            }
            if (!over_ui_part) {
                const bool rig_drawer_rig = rail_rig_drawer_open() &&
                                            sandbox.selected < scene_count &&
                                            scene.items[sandbox.selected].rig();
                if (rig_drawer_rig) {
                    if (sandbox.rig_bone_viewport_uid != 0) {
                        sandbox.rig_bone_viewport_uid = 0;
                        sandbox_pointer_consumed_ = true;
                    }
                } else {
                    sandbox_pointer_consumed_ = true;
                    clear_sandbox_selection(&scene, now);
                }
            }
        }
    }

    {
        const bool input_ready =
            !map_gizmo_owns_keys && sandbox.selected < scene_count && in_scene && !modal_click &&
            !ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1) && !ImGui::IsMouseDown(2) &&
            !io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            !sandbox.busy() && !sandbox.orbit.active && !ImGui::IsAnyItemActive() &&
            state.owner == EditorOwner::Panel && !state.busy && anim_.drag == 0 &&
            anim_.pan_button < 0 && anim_.bar_drag == 0 && !anim_.vbar_drag;
        const bool bone_ready = input_ready && bone_target;
        const bool keys_ready =
            input_ready && !bone_ready && markers[sandbox.selected].on_screen;
        // The chords stay claimed for a locked selection (R never turns into
        // Level view under a Viewer's hand), but start nothing.
        const bool selected_movable = input_ready && may_move(sandbox.selected);
        constexpr std::uint32_t kMoveRotateMask =
            (1u << unsigned(SceneKey::Move)) | (1u << unsigned(SceneKey::Rotate));
        constexpr std::uint32_t kScaleBit = 1u << unsigned(SceneKey::Scale);
        constexpr std::uint32_t kAxisMask = (1u << unsigned(SceneKey::AxisX)) |
                                            (1u << unsigned(SceneKey::AxisY)) |
                                            (1u << unsigned(SceneKey::AxisZ));
        std::uint32_t active_mask = 0;
        if (keys_ready) {
            active_mask |= kMoveRotateMask;
            if (!scene.items[sandbox.selected].is_light && !scene.items[sandbox.selected].plume())
                active_mask |= kScaleBit;
        }
        if (bone_ready)
            active_mask |= kMoveRotateMask;
        if (sandbox.bone_modal.active)
            active_mask |= kAxisMask | kMoveRotateMask;
        if (sandbox.gizmo.active && sandbox.gizmo.modal && sandbox.gizmo.mode != 2)
            active_mask |= kAxisMask;
        if (sandbox.gizmo.active && sandbox.gizmo.modal && sandbox.gizmo.mode == 1)
            active_mask |= 1u << unsigned(SceneKey::Rotate);
        sandbox_keys_mask_ = active_mask;
        if (bone_ready && selected_movable) {
            const ss::Item& owner = scene.items[sandbox.selected];
            const auto& info = *bone_info;
            const int bone = bone_index;
            const std::uint32_t key = sandbox.rig_bone_key;
            const bool rotate = scene_chord_pressed(SceneKey::Rotate, false);
            const bool move = !rotate && scene_chord_pressed(SceneKey::Move, false);
            const std::string bone_name = fit_label(info.names[std::size_t(bone)].c_str(), 160);
            rig::Pose keyed_pose;
            const rig::Pose* shown_pose =
                (rotate || move) ? rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose)
                                 : nullptr;
            const auto begin = [&](int kind) {
                // A pelvis commit still holding stays held through a Rotate;
                // a Move replaces that IK override with its own.
                const SandboxUiState::BoneModal held = bm;
                bm = SandboxUiState::BoneModal{};
                if (kind == 0 && held.pelvis_hold) {
                    bm.pelvis_hold = true;
                    bm.pelvis_uid = held.pelvis_uid;
                    bm.pelvis_z = held.pelvis_z;
                    bm.pelvis_until = held.pelvis_until;
                    bm.pelvis_seq = held.pelvis_seq;
                }
                bm.active = true;
                bm.kind = kind;
                bm.uid = owner.uid;
                bm.key = key;
                bm.bone = bone;
                bm.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
                bm.start_mouse = bm.base_mouse = io.MousePos;
                std::snprintf(bm.name, sizeof(bm.name), "%s", bone_name.c_str());
                ImVec2 centre = io.MousePos;
                project_world(view,
                              Vec3{info.world_origins[std::size_t(bone) * 3],
                                   info.world_origins[std::size_t(bone) * 3 + 1],
                                   info.world_origins[std::size_t(bone) * 3 + 2]},
                              centre);
                bm.prev_angle = std::atan2(-(double(io.MousePos.y) - double(centre.y)),
                                           double(io.MousePos.x) - double(centre.x));
                sandbox_keys_mask_ |= kAxisMask | kMoveRotateMask;
            };
            if (rotate) {
                rig::BoneAngles base{};
                if (shown_pose)
                    if (const rig::BoneAngles* found = shown_pose->find(key))
                        base = *found;
                if (ring.override_active && ring.uid == owner.uid && ring.key == key)
                    base = {ring.sent_angles[0], ring.sent_angles[1], ring.sent_angles[2]};
                ring.override_active = false;
                ring.override_until = -1;
                ring.override_seq = 0;
                begin(0);
                const float start[3]{base.pitch, base.yaw, base.roll};
                for (int axis = 0; axis < 3; ++axis)
                    bm.start[axis] = bm.base[axis] = bm.live[axis] = start[axis];
                rig::RingShape shape{};
                if (bone_rings(info, bone, base, shape)) {
                    std::memcpy(bm.axes, shape.axes, sizeof(bm.axes));
                    bm.auto_axis = 0;
                    for (int axis = 1; axis < 3; ++axis)
                        if (shape.facing[axis] > shape.facing[bm.auto_axis])
                            bm.auto_axis = axis;
                } else {
                    for (int axis = 0; axis < 3; ++axis) {
                        float unit[3]{};
                        unit[axis == 0 ? 1 : axis == 1 ? 2 : 0] = 1.0f;
                        rig::quat_rotate(info.root_rotation, unit, bm.axes[axis]);
                    }
                    bm.auto_axis = 1;
                }
                scene_sandbox_runtime::set_bone_drag_override(bm.uid, bm.key, bm.live);
            } else if (move) {
                const rig::BoneClass cls = std::size_t(bone) < info.classes.size()
                                               ? info.classes[std::size_t(bone)]
                                               : rig::BoneClass{};
                int target = rig::bone_move_target(cls, info.names[std::size_t(bone)]);
                if (target >= 0 && target < int(rig::kLimbCount) && !(info.ik_mask & (1u << target)))
                    target = rig::kBoneMoveNone;
                const bool leg_target = target == int(rig::Limb::LegL) ||
                                        target == int(rig::Limb::LegR);
                if (leg_target && info.clip_driving_legs) {
                    std::snprintf(bm.hint, sizeof(bm.hint), "%s",
                                  "Playing clip owns the legs. Pause or stop it to move leg IK.");
                    bm.hint_until = now + 2.5;
                } else if (target >= 0 && target < int(rig::kLimbCount)) {
                    const std::size_t limb = std::size_t(target);
                    const rig::LimbTarget shown =
                        ik_shown(sandbox, owner.uid, shown_pose, now).limbs[limb];
                    float base[3]{};
                    float roll = 0.0f;
                    if (shown.enabled) {
                        for (int axis = 0; axis < 3; ++axis)
                            base[axis] = shown.target[axis];
                        roll = shown.roll;
                    } else {
                        for (int axis = 0; axis < 3; ++axis)
                            base[axis] = info.ik_fk_end[limb][axis];
                        roll = rig::quantize_ik_roll(info.ik_natural_roll[limb]);
                    }
                    if (ik_drag.override_active && ik_drag.uid == owner.uid &&
                        ik_drag.limb == int(limb)) {
                        for (int axis = 0; axis < 3; ++axis)
                            base[axis] = ik_drag.live[axis];
                        roll = ik_drag.roll;
                    }
                    ik_drag.override_active = false;
                    ik_drag.override_until = -1;
                    ik_drag.override_seq = 0;
                    begin(1);
                    bm.limb = int(limb);
                    bm.roll = roll;
                    for (int axis = 0; axis < 3; ++axis)
                        bm.start[axis] = bm.base[axis] = bm.live[axis] =
                            std::clamp(base[axis], -rig::kIkTargetLimit, rig::kIkTargetLimit);
                    sandbox.ik_limb = int(limb);
                    scene_sandbox_runtime::set_ik_drag_override(bm.uid, rig::Limb(limb), bm.live,
                                                                bm.roll);
                } else if (target == rig::kBoneMovePelvis && info.clip_driving_legs &&
                           ik_pelvis_by_clip(ik_shown(sandbox, owner.uid, shown_pose, now))) {
                    // The playing clip lifts the leg pins and, with no arm IK
                    // holding it, the pelvis offset too: a drag would be dead.
                    std::snprintf(bm.hint, sizeof(bm.hint), "%s",
                                  "Playing clip owns the legs. Pause or stop it to move pelvis "
                                  "height.");
                    bm.hint_until = now + 2.5;
                } else if (target == rig::kBoneMovePelvis) {
                    float z = ik_shown(sandbox, owner.uid, shown_pose, now).pelvis_z;
                    if (bm.pelvis_hold && bm.pelvis_uid == owner.uid)
                        z = bm.pelvis_z;
                    ik_drag.override_active = false;
                    ik_drag.override_until = -1;
                    ik_drag.override_seq = 0;
                    begin(2);
                    bm.start[2] = bm.base[2] = bm.live[2] = z;
                    scene_sandbox_runtime::set_ik_pelvis_drag_override(bm.uid, z);
                } else {
                    char rotate_key[24];
                    scene_key_label(SceneKey::Rotate, rotate_key, sizeof(rotate_key));
                    std::snprintf(bm.hint, sizeof(bm.hint),
                                  "%s: press %s to rotate (only limbs & pelvis support G move)",
                                  bone_name.c_str(), rotate_key[0] ? rotate_key : "R");
                    bm.hint_until = now + 2.5;
                }
            }
        }
        if (keys_ready && selected_movable) {
            const ss::Item& item = scene.items[sandbox.selected];
            int mode = -1;
            if (scene_chord_pressed(SceneKey::Move, false))
                mode = 0;
            else if (scene_chord_pressed(SceneKey::Rotate, false))
                mode = 1;
            else if (scene_chord_pressed(SceneKey::Scale, false) && !item.is_light && !item.plume())
                mode = 2;
            if (mode >= 0) {
                auto& gizmo = sandbox.gizmo;
                begin_gizmo_drag(item, mode, -1, true);
                const ImVec2 centre = markers[sandbox.selected].screen;
                const double from_x = double(io.MousePos.x) - double(centre.x);
                const double from_y = double(io.MousePos.y) - double(centre.y);
                gizmo.turn = 0;
                gizmo.prev_angle = std::atan2(-from_y, from_x);
                gizmo.start_distance = std::sqrt(from_x * from_x + from_y * from_y);
                sandbox_keys_mask_ = mode == 2   ? 0u
                                     : mode == 1 ? kAxisMask | (1u << unsigned(SceneKey::Rotate))
                                                 : kAxisMask;
            }
        }
    }

    if (state.paused && !state.busy && !sandbox.busy() && !sandbox.fly.pending &&
        state.owner != EditorOwner::Flight && !ImGui::IsMouseDown(1) && !io.WantTextInput &&
        !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        const bool has_selected = sandbox.selected < scene_count;
        const unsigned selected = sandbox.selected;
        const bool anim_owns_keys =
            timeline_mode() == 3 &&
            (over_transport || (anim_.sel_kind != 0 && anim_.sel_index >= 0));
        const bool curves_owns_keys = timeline_mode() == 2;
        const ImGuiID vp_keys_owner = ImHashStr("##scene-vp-keys");
        const auto plain_ctrl = [&](ImGuiKey key) {
            if (!io.KeyCtrl || io.KeyAlt || io.KeyShift || anim_owns_keys)
                return false;
            if (!ImGui::IsKeyPressed(key, ImGuiInputFlags_None, vp_keys_owner))
                return false;
            ImGui::SetKeyOwner(key, vp_keys_owner, ImGuiInputFlags_LockUntilRelease);
            return true;
        };
        const auto plain_key = [&](ImGuiKey key) {
            if (io.KeyCtrl || io.KeyAlt || io.KeyShift || anim_owns_keys)
                return false;
            if (!ImGui::IsKeyPressed(key, ImGuiInputFlags_None, vp_keys_owner))
                return false;
            ImGui::SetKeyOwner(key, vp_keys_owner, ImGuiInputFlags_LockUntilRelease);
            return true;
        };
        if (has_selected && collab_can_edit && plain_ctrl(ImGuiKey_D))
            d.send(EditorAction::SceneSandboxDuplicate, selected);
        else if (has_selected && plain_ctrl(ImGuiKey_C))
            scene_clipboard_uid_ = scene.items[selected].uid;
        else if (scene_clipboard_uid_ && collab_can_edit && plain_ctrl(ImGuiKey_V)) {
            if (const unsigned clip_idx = find_item_index(scene_clipboard_uid_);
                clip_idx < scene_count)
                d.send(EditorAction::SceneSandboxDuplicate, clip_idx);
        } else if (has_selected && may_move(selected) && !curves_owns_keys && !anim_owns_keys &&
                   !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                   ImGui::IsKeyPressed(ImGuiKey_Delete, ImGuiInputFlags_None, vp_keys_owner)) {
            ImGui::SetKeyOwner(ImGuiKey_Delete, vp_keys_owner, ImGuiInputFlags_LockUntilRelease);
            if (d.send(EditorAction::SceneSandboxDelete, selected)) {
                clear_sandbox_override();
                sandbox.selected = ~0u;
                sandbox.select_pending = true;
                sandbox.select_pending_seq = scene.sequence;
                sandbox.select_pending_until = now + 1;
            }
        } else if (state.stage && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                   ImGui::IsKeyPressed(ImGuiKey_T, false)) {
            sandbox.tool = 3;
        } else if (has_selected && ImGui::IsKeyPressed(ImGuiKey_F) && !io.KeyCtrl && !io.KeyAlt &&
                   !io.KeyShift) {
            const Vec3& w = walked[selected];
            if (w[0] != 0.0 || w[1] != 0.0 || w[2] != 0.0) {
                d.send_pose(EditorAction::SceneSandboxFocusCamera, selected, {w[0], w[1], w[2]});
            } else {
                d.send(EditorAction::SceneSandboxFocusCamera, selected);
            }
        } else if (has_selected && collab_can_edit &&
                   (sandbox.drop_to_surface_req || scene_chord_pressed(SceneKey::Drop, false) ||
                    (timeline_mode() != 3 && plain_key(ImGuiKey_End)))) {
            std::uint64_t mask = sandbox.multi_select_mask;
            if (selected < 64u)
                mask |= (1ull << selected);
            bool need_snapshot = false;
            for (unsigned idx = 0; idx < scene_count && idx < 64u; ++idx) {
                if (!(mask & (1ull << idx)))
                    continue;
                const auto& item = scene.items[idx];
                rig::BoneTransform held_frame{};
                if (sandbox_held_frame(scene, scene_count, rig_poses.get(), item.uid, held_frame))
                    continue;
                double pose[7]{};
                world_of(item, pose);
                float hit_z = float(pose[2]);
                if (!weather_runtime::ground_height_at(float(pose[0]), float(pose[1]),
                                                       float(pose[2]) + kDropProbeLift, hit_z)) {
                    need_snapshot = true;
                    break;
                }
            }
            const bool lone = (mask & (mask - 1)) == 0;
            if (need_snapshot) {
                if (lone && !sandbox.gizmo.active && !sandbox.gizmo.override_active) {
                    double pose[7]{};
                    world_of(scene.items[selected], pose);
                    pose[2] -= 16384.0;
                    double row[7]{};
                    row_of(scene.items[selected].uid, pose, row);
                    const float position[3] = {float(row[0]), float(row[1]), float(row[2])};
                    const float angles[3] = {float(row[3]), float(row[4]), float(row[5])};
                    scene_sandbox_runtime::set_drag_override(scene.items[selected].uid, position,
                                                             angles, float(row[6]));
                    sandbox.drop_hide_active = true;
                }
                if (sandbox.drop_wait_frames >= 2 || !sandbox.drop_hide_active)
                    weather_runtime::begin_surface_snapshot(view.pose.data());
                if ((sandbox.drop_wait_frames < 2 && sandbox.drop_hide_active) ||
                    (weather_runtime::surface_snapshot_pending() &&
                     sandbox.drop_wait_frames < 14)) {
                    sandbox.drop_to_surface_req = true;
                    ++sandbox.drop_wait_frames;
                } else {
                    need_snapshot = false;
                }
            }
            if (!need_snapshot) {
                sandbox.drop_to_surface_req = false;
                sandbox.drop_wait_frames = 0;
                if (sandbox.drop_hide_active) {
                    sandbox.drop_hide_active = false;
                    if (!sandbox.gizmo.active && !sandbox.gizmo.override_active)
                        scene_sandbox_runtime::clear_drag_override();
                }
                bool dropped_any = false;
                for (unsigned idx = 0; idx < scene_count && idx < 64u; ++idx) {
                    if (!(mask & (1ull << idx)))
                        continue;
                    const auto& item = scene.items[idx];
                    rig::BoneTransform held_frame{};
                    if (sandbox_held_frame(scene, scene_count, rig_poses.get(), item.uid,
                                           held_frame))
                        continue;
                    double pose[7]{};
                    world_of(item, pose);
                    float hit_z = float(pose[2]);
                    bool found = weather_runtime::ground_height_at(
                        float(pose[0]), float(pose[1]), float(pose[2]) + kDropProbeLift, hit_z);
                    if (!found && weather_runtime::surface_snapshot_matches(view.pose.data())) {
                        const int first_step = lone ? 0 : 1;
                        double best_dist = 1e9;
                        for (int step = first_step; step <= 64; ++step) {
                            const double probe_z = pose[2] - double(step) * 16.0;
                            ImVec2 sp{};
                            if (!project_world(view, Vec3{pose[0], pose[1], probe_z}, sp))
                                continue;
                            if (sp.x < 0.0f || sp.y < 0.0f || sp.x >= float(view.width) ||
                                sp.y >= float(view.height))
                                continue;
                            float sampled[3]{};
                            if (!weather_runtime::sample_surface_snapshot(
                                    sp.x, sp.y, float(view.width), float(view.height), sampled))
                                continue;
                            if (double(sampled[2]) > pose[2] + (lone ? 32.0 : -4.0))
                                continue;
                            const double horiz = std::hypot(double(sampled[0]) - pose[0],
                                                            double(sampled[1]) - pose[1]);
                            if (horiz < 96.0 && horiz < best_dist) {
                                best_dist = horiz;
                                hit_z = sampled[2];
                                found = true;
                            }
                        }
                    }
                    if (found) {
                        if (d.send_pose(EditorAction::SceneSandboxTransform, idx, {pose[0], pose[1], double(hit_z), pose[3], pose[4], pose[5], pose[6]}))
                            dropped_any = true;
                    }
                }
                if (dropped_any)
                    clear_sandbox_override();
                weather_runtime::clear_surface_snapshot();
            }
        }
    } else if (sandbox.drop_to_surface_req || sandbox.drop_hide_active) {
        cancel_drop();
    }
    if (sandbox.selected >= scene_count &&
        (sandbox.drop_to_surface_req || sandbox.drop_hide_active)) {
        cancel_drop();
    }

    if (scene_count > 0) {
        const std::uint64_t valid_mask =
            scene_count >= 64u ? ~0ull : ((1ull << scene_count) - 1ull);
        sandbox.multi_select_mask &= valid_mask;
        unsigned multi_count = 0;
        Vec3 centroid{0.0, 0.0, 0.0};
        for (unsigned idx = 0; idx < scene_count && idx < 64u; ++idx) {
            if (!(sandbox.multi_select_mask & (1ull << idx)))
                continue;
            ++multi_count;
            double wp[7]{};
            world_of(scene.items[idx], wp);
            centroid[0] += wp[0];
            centroid[1] += wp[1];
            centroid[2] += wp[2];
        }
        if (multi_count > 1u) {
            for (unsigned idx = 0; idx < scene_count && idx < 64u; ++idx) {
                if (!(sandbox.multi_select_mask & (1ull << idx)))
                    continue;
                double wp[7]{};
                world_of(scene.items[idx], wp);
                VisualizationPoint pt{};
                if (project_visualization_point(view, {wp[0], wp[1], wp[2]}, pt)) {
                    dl->AddCircle(ImVec2(pt.x, pt.y), 14.0f * scale,
                                  IM_COL32(0x50, 0xAA, 0xFF, 0xCC), 20, 1.5f * scale);
                }
            }
            Vec3 pivot = {centroid[0] / multi_count, centroid[1] / multi_count,
                          centroid[2] / multi_count};
            if (sandbox.group_pivot_mode == 1 && sandbox.selected < scene_count) {
                double ap[7]{};
                world_of(scene.items[sandbox.selected], ap);
                pivot = {ap[0], ap[1], ap[2]};
            }
            VisualizationPoint cp{};
            if (project_visualization_point(view, pivot, cp)) {
                const ImU32 col = IM_COL32(0x50, 0xAA, 0xFF, 0xEE);
                dl->AddCircle(ImVec2(cp.x, cp.y), 8.0f * scale, col, 20, 1.6f * scale);
                dl->AddLine(ImVec2(cp.x - 13 * scale, cp.y), ImVec2(cp.x + 13 * scale, cp.y), col,
                            1.4f * scale);
                dl->AddLine(ImVec2(cp.x, cp.y - 13 * scale), ImVec2(cp.x, cp.y + 13 * scale), col,
                            1.4f * scale);
            }
        }
    }

    if (sandbox.drag_active && drag_scene) {
        ImDrawList* const fg = ImGui::GetForegroundDrawList();
        const int fg_vertices = fg->VtxBuffer.Size;
        VisualizationPoint projected{};
        if (drop_ready && project_visualization_point(view, drop_point, projected)) {
            const ImVec2 point(projected.x, projected.y);
            const ImU32 ink = t::U32(t::camera_marker_selected);
            fg->AddCircle(point, 9 * scale, ink, 20, 1.3f * scale);
            fg->AddLine(ImVec2(point.x - 13 * scale, point.y),
                        ImVec2(point.x + 13 * scale, point.y), ink, scale);
            fg->AddLine(ImVec2(point.x, point.y - 13 * scale),
                        ImVec2(point.x, point.y + 13 * scale), ink, scale);
            fg->AddLine(io.MousePos, point, t::U32(t::text_dim), scale);
        }
        fg->AddLine(ImVec2(io.MousePos.x - 9 * scale, io.MousePos.y - 5 * scale),
                    ImVec2(io.MousePos.x - 4 * scale, io.MousePos.y - 5 * scale),
                    t::U32(t::text_primary), scale);
        fg->AddLine(ImVec2(io.MousePos.x + 4 * scale, io.MousePos.y - 5 * scale),
                    ImVec2(io.MousePos.x + 9 * scale, io.MousePos.y - 5 * scale),
                    t::U32(t::text_primary), scale);
        char label[160];
        char turn[32] = "";
        if (std::abs(sandbox.drag_yaw) >= 0.5f)
            std::snprintf(turn, sizeof(turn), " \xC2\xB7 Yaw %+.0f\xC2\xB0",
                          double(sandbox.drag_yaw));
        if (sandbox.drop_source == 2)
            std::snprintf(label, sizeof(label), "Drop: %s (Distance \xC2\xB7 %.0f u%s)",
                          sandbox.drag_name[0] ? sandbox.drag_name : "Object",
                          sandbox.place_distance, turn);
        else
            std::snprintf(label, sizeof(label), "Drop: %s (%s%s)",
                          sandbox.drag_name[0] ? sandbox.drag_name : "Object",
                          sandbox_drop_kind(sandbox), turn);
        pill(fg, io.MousePos, label, io.DisplaySize, scale);
        sandbox.drop_pill_frame = ImGui::GetFrameCount();
        sandbox.drop_pill_foreground = fg->VtxBuffer.Size > fg_vertices;
    }

    if (sandbox.gizmo.active && sandbox.gizmo.mode == 0 && sandbox.gizmo.surface_snap &&
        sandbox.gizmo.surface_hit && sandbox.gizmo.surface_source >= 0) {
        const auto& gizmo = sandbox.gizmo;
        const Vec3 at{gizmo.surface_point[0], gizmo.surface_point[1], gizmo.surface_point[2]};
        ImVec2 point{};
        if (project_world(view, at, point)) {
            const bool depth = gizmo.surface_source == 0;
            const ImU32 ink = t::U32(depth ? t::accent_default : t::text_muted);
            dl->AddCircleFilled(point, 7 * scale, tint(depth ? t::accent_default : t::text_muted,
                                                       0.18f), 20);
            dl->AddCircle(point, 7 * scale, ink, 20, 1.4f * scale);
            dl->AddLine(ImVec2(point.x - 11 * scale, point.y), ImVec2(point.x - 4 * scale, point.y),
                        ink, scale);
            dl->AddLine(ImVec2(point.x + 4 * scale, point.y), ImVec2(point.x + 11 * scale, point.y),
                        ink, scale);
            dl->AddLine(ImVec2(point.x, point.y - 11 * scale), ImVec2(point.x, point.y - 4 * scale),
                        ink, scale);
            dl->AddLine(ImVec2(point.x, point.y + 4 * scale), ImVec2(point.x, point.y + 11 * scale),
                        ink, scale);
            const char* text = depth ? "Surface" : "Ground";
            const float width = (std::ceil(k::TextWidth(text, k::Role::Small)) + 16) * scale;
            const float height = 20 * scale;
            const ImVec2 display = io.DisplaySize;
            ImVec2 min(point.x + 14 * scale, point.y - height * .5f);
            min.x = std::clamp(min.x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
            min.y = std::clamp(min.y, 4 * scale, std::max(4 * scale, display.y - height - 4 * scale));
            const ImVec2 max(min.x + width, min.y + height);
            dl->AddRectFilled(min, max, t::U32(t::bg_surface), 4 * scale);
            dl->AddRect(min, max, depth ? ink : t::U32(t::border_default), 4 * scale, 0, scale);
            k::PaintText(dl, k::Role::Small, text, ImVec2(min.x + 8 * scale, min.y + 2 * scale), 16,
                         t::U32(depth ? t::text_primary : t::text_muted));
            gizmo_surface_badge_frame_ = ImGui::GetFrameCount();
        }
    }

    const auto draw_crosshair = [&](ImDrawList* list, ImVec2 pt, float r, float arm, float gap,
                                    ImU32 col, float lw, float circle_lw) {
        list->AddCircle(pt, r * scale, col, 20, circle_lw * scale);
        if (gap > 0.f) {
            list->AddLine(ImVec2(pt.x - arm * scale, pt.y), ImVec2(pt.x - gap * scale, pt.y), col, lw * scale);
            list->AddLine(ImVec2(pt.x + gap * scale, pt.y), ImVec2(pt.x + arm * scale, pt.y), col, lw * scale);
            list->AddLine(ImVec2(pt.x, pt.y - arm * scale), ImVec2(pt.x, pt.y - gap * scale), col, lw * scale);
            list->AddLine(ImVec2(pt.x, pt.y + gap * scale), ImVec2(pt.x, pt.y + arm * scale), col, lw * scale);
        } else {
            list->AddLine(ImVec2(pt.x - arm * scale, pt.y), ImVec2(pt.x + arm * scale, pt.y), col, lw * scale);
            list->AddLine(ImVec2(pt.x, pt.y - arm * scale), ImVec2(pt.x, pt.y + arm * scale), col, lw * scale);
        }
    };
    const auto draw_modal_hud = [&](const char* title, const char* value, const char* hint,
                                    const ImVec4& dot_colour, ImVec4& out_rect, int& out_frame) {
        const float pad = 14, dot_gap = 16, gap = 10, divider_gap = 14;
        const float title_w = std::ceil(k::TextWidth(title, k::Role::BodyMedium));
        const float value_w = value[0] ? std::ceil(k::TextWidth(value, k::Role::Body)) : 0.0f;
        const float hint_w = hint[0] ? std::ceil(k::TextWidth(hint, k::Role::Small)) : 0.0f;
        const float width_design = pad + dot_gap + title_w + (value[0] ? gap + value_w : 0.0f) +
                                   (hint[0] ? divider_gap * 2 + hint_w : 0.0f) + pad;
        const float width = width_design * scale, height = 32 * scale;
        const ImVec2 min(std::round(display_w * .5f - width * .5f), std::round(top + 14 * scale));
        const ImVec2 max(min.x + width, min.y + height);
        dl->AddRectFilled(min, max, tint(t::bg_surface, 0.94f), 16 * scale);
        dl->AddRect(min, max, t::U32(t::border_default), 16 * scale, 0, scale);
        dl->AddCircleFilled(ImVec2(min.x + (pad + 4) * scale, min.y + height * .5f), 4 * scale,
                            t::U32(dot_colour), 16);
        float x = min.x + (pad + dot_gap) * scale;
        k::PaintText(dl, k::Role::BodyMedium, title, ImVec2(x, min.y + 7 * scale), 18,
                     t::U32(t::text_primary));
        x += title_w * scale;
        if (value[0]) {
            x += gap * scale;
            k::PaintText(dl, k::Role::Body, value, ImVec2(x, min.y + 7 * scale), 18,
                         t::U32(t::text_primary));
            x += value_w * scale;
        }
        if (hint[0]) {
            x += divider_gap * scale;
            dl->AddLine(ImVec2(x, min.y + 9 * scale), ImVec2(x, max.y - 9 * scale),
                        t::U32(t::border_default), scale);
            x += divider_gap * scale;
            k::PaintText(dl, k::Role::Small, hint, ImVec2(x, min.y + 8 * scale), 16,
                         t::U32(t::text_muted));
        }
        out_rect = ImVec4(min.x, min.y, max.x, max.y);
        out_frame = ImGui::GetFrameCount();
    };
    const auto draw_axis_guide = [&](const Vec3& origin, const Vec3& dir, const ImVec4& colour,
                                     int& out_frame) {
        const double reach = 2.0 * double(ss::kPositionLimit);
        const Vec3 a{origin[0] - dir[0] * reach, origin[1] - dir[1] * reach, origin[2] - dir[2] * reach};
        const Vec3 b{origin[0] + dir[0] * reach, origin[1] + dir[1] * reach, origin[2] + dir[2] * reach};
        VisualizationPoint pa{}, pb{};
        if (project_visualization_line(view, a, b, pa, pb)) {
            dl->AddLine(ImVec2(pa.x, pa.y), ImVec2(pb.x, pb.y), tint(colour, 0.28f), 4.0f * scale);
            dl->AddLine(ImVec2(pa.x, pa.y), ImVec2(pb.x, pb.y), tint(colour, 0.95f), 1.4f * scale);
            out_frame = ImGui::GetFrameCount();
        }
    };
    const auto fill_axis_keys = [](char keys[3][24]) {
        for (int axis = 0; axis < 3; ++axis)
            scene_key_label(SceneKey(unsigned(SceneKey::AxisX) + unsigned(axis)), keys[axis], 24);
    };
    const std::array<ImVec4, 3> kAxisColours{t::curve_x, t::curve_y, t::camera_marker_selected};
    static constexpr const char* kAxisNames[3]{"X", "Y", "Z"};

    if (sandbox.gizmo.active && sandbox.gizmo.modal) {
        auto& gizmo = sandbox.gizmo;
        if (gizmo.axis >= 0 && gizmo.axis < 3 && gizmo.mode != 2) {
            Vec3 dir{0, 0, 0};
            dir[std::size_t(gizmo.axis)] = 1.0;
            draw_axis_guide({gizmo.start[0], gizmo.start[1], gizmo.start[2]}, dir,
                            kAxisColours[std::size_t(gizmo.axis)], gizmo.guide_frame);
        }
        static constexpr const char* kModeNames[3]{"Move", "Rotate", "Scale"};
        const int mode = std::clamp(gizmo.mode, 0, 2);
        const bool locked = gizmo.axis >= 0 && gizmo.axis < 3;
        char title[48], value[64], hint[160], keys[3][24], rotate_key[24];
        const bool surface = mode == 0 && gizmo.surface_snap && gizmo.surface_hit;
        const bool trackball = mode == 1 && gizmo.trackball;
        if (mode == 2) std::snprintf(title, sizeof(title), "Scale");
        else if (trackball) std::snprintf(title, sizeof(title), "Rotate \xC2\xB7 Trackball");
        else if (surface) std::snprintf(title, sizeof(title), "Move \xC2\xB7 Surface%s%s", locked ? " " : "", locked ? kAxisNames[gizmo.axis] : "");
        else std::snprintf(title, sizeof(title), "%s \xC2\xB7 %s", kModeNames[mode], locked ? kAxisNames[gizmo.axis] : mode == 0 ? "Free" : "Yaw");
        const unsigned held = gizmo.mods;
        const char* const pace = (held & 1u) ? " Fine" : (held & 2u) ? " Fast" : "";
        const char* const snap = (held & 4u) ? " Snap" : "";
        if (mode == 0 && locked) {
            std::snprintf(value, sizeof(value), "%+.1f u%s%s", gizmo.live[gizmo.axis] - gizmo.start[gizmo.axis], pace, snap);
        } else if (mode == 0) {
            const double dx = gizmo.live[0] - gizmo.start[0], dy = gizmo.live[1] - gizmo.start[1], dz = gizmo.live[2] - gizmo.start[2];
            std::snprintf(value, sizeof(value), "%.1f u%s%s", std::sqrt(dx * dx + dy * dy + dz * dz), pace, snap);
        } else if (trackball) {
            const double sa[3]{gizmo.start[3], gizmo.start[4], gizmo.start[5]};
            const ss::Quat a = ss::quat_from_angles(sa);
            const ss::Quat b{gizmo.trackball_q[0], gizmo.trackball_q[1], gizmo.trackball_q[2], gizmo.trackball_q[3]};
            const double dot = std::clamp(std::abs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z), 0.0, 1.0);
            std::snprintf(value, sizeof(value), "%.1f\xC2\xB0%s", 2.0 * std::acos(dot) * 180.0 / kModalPi, pace);
        } else if (mode == 1) {
            double shown = gizmo.turn;
            if (sandbox.snap_angle || (held & 4u)) shown = scrub::Snap(shown, scrub::kGizmoSnapAngle);
            std::snprintf(value, sizeof(value), "%+.1f\xC2\xB0%s%s", shown, pace, snap);
        } else {
            std::snprintf(value, sizeof(value), "%.2fx%s%s", gizmo.live[6], pace, snap);
        }
        fill_axis_keys(keys);
        scene_key_label(SceneKey::Rotate, rotate_key, sizeof(rotate_key));
        const char* k0 = keys[0][0] ? keys[0] : "-";
        const char* k1 = keys[1][0] ? keys[1] : "-";
        const char* k2 = keys[2][0] ? keys[2] : "-";
        if (mode == 2) std::snprintf(hint, sizeof(hint), "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel");
        else if (mode == 1 && rotate_key[0]) std::snprintf(hint, sizeof(hint), "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel \xC2\xB7 %s %s %s Axis \xC2\xB7 %s %s", k0, k1, k2, rotate_key, trackball ? "Screen" : "Trackball");
        else if (mode == 0) std::snprintf(hint, sizeof(hint), "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel \xC2\xB7 %s %s %s Axis \xC2\xB7 Ctrl Fine \xC2\xB7 L-Alt Surface", k0, k1, k2);
        else std::snprintf(hint, sizeof(hint), "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel \xC2\xB7 %s %s %s Axis", k0, k1, k2);
        draw_modal_hud(title, value, hint, locked && mode != 2 ? kAxisColours[std::size_t(gizmo.axis)] : t::accent_default,
                       gizmo.hud_rect, gizmo.hud_frame);
    }

    if (bm.active || bm.hint_until > now) {
        const auto info = bm.active ? scene_sandbox_runtime::rig_info(bm.uid) : nullptr;
        if (bm.active && info && bm.bone >= 0 && std::size_t(bm.bone) < info->world_origins.size() / 3) {
            const std::size_t bone = std::size_t(bm.bone);
            const Vec3 origin{info->world_origins[bone * 3], info->world_origins[bone * 3 + 1], info->world_origins[bone * 3 + 2]};
            const ImVec4 ring_colours[3]{t::Rgb(ui::rail::DANGER), t::curve_y, t::curve_x};
            const bool locked = bm.axis >= 0 && bm.axis < 3;
            if (bm.kind == 0 && locked)
                draw_axis_guide(origin, {double(bm.axes[bm.axis][0]), double(bm.axes[bm.axis][1]), double(bm.axes[bm.axis][2])},
                                ring_colours[bm.axis], bm.guide_frame);
            else if (bm.kind == 1 && locked)
                draw_axis_guide(origin, ik_world_axis(*info, bm.axis), kAxisColours[std::size_t(bm.axis)], bm.guide_frame);
            else if (bm.kind == 2)
                draw_axis_guide(origin, ik_world_axis(*info, 2), t::camera_marker_selected, bm.guide_frame);
            char title[112], value[48], keys[3][24], hint[160];
            const unsigned held = bm.mods;
            const char* const pace = (held & 1u) ? " Fine" : (held & 2u) ? " Fast" : "";
            const char* const snap = (held & 4u) ? " Snap" : "";
            ImVec4 dot = t::accent_default;
            if (bm.kind == 0) {
                const int which = locked ? bm.axis : std::clamp(bm.auto_axis, 0, 2);
                std::snprintf(title, sizeof(title), locked ? "Rotate %s Â· %s" : "Rotate %s Â· %s (view)", bm.name, kRingNames[which]);
                std::snprintf(value, sizeof(value), "%+.1fÂ°%s%s", double(bm.live[which]), pace, snap);
                if (locked) dot = ring_colours[which];
            } else if (bm.kind == 1) {
                std::snprintf(title, sizeof(title), "Move %s Â· %s IK Â· %s", bm.name,
                              rig::kLimbLabels[std::clamp(bm.limb, 0, int(rig::kLimbCount) - 1)],
                              locked ? kAxisNames[bm.axis] : "Free");
                if (locked) {
                    std::snprintf(value, sizeof(value), "%+.1f u%s%s", double(bm.live[bm.axis] - bm.start[bm.axis]), pace, snap);
                    dot = kAxisColours[std::size_t(bm.axis)];
                } else {
                    const double dx = bm.live[0] - bm.start[0], dy = bm.live[1] - bm.start[1], dz = bm.live[2] - bm.start[2];
                    std::snprintf(value, sizeof(value), "%.1f u%s%s", std::sqrt(dx * dx + dy * dy + dz * dz), pace, snap);
                }
            } else {
                std::snprintf(title, sizeof(title), "Move %s Â· Height", bm.name);
                std::snprintf(value, sizeof(value), "%+.1f u%s%s", double(bm.live[2]), pace, snap);
            }
            fill_axis_keys(keys);
            if (bm.kind == 2)
                std::snprintf(hint, sizeof(hint), "LMB / Enter Confirm Â· RMB / Esc Cancel Â· Ctrl Fine");
            else
                std::snprintf(hint, sizeof(hint), "LMB / Enter Confirm Â· RMB / Esc Cancel Â· %s %s %s %s",
                              keys[0][0] ? keys[0] : "-", keys[1][0] ? keys[1] : "-", keys[2][0] ? keys[2] : "-",
                              bm.kind == 0 ? "Pitch / Yaw / Roll" : "Axis");
            draw_modal_hud(title, value, hint, dot, bm.hud_rect, bm.hud_frame);
            if (bm.kind == 0) {
                ImVec2 at{};
                if (project_world(view, origin, at))
                    dl->AddLine(at, io.MousePos, tint(dot, 0.55f), 1.0f * scale);
            }
        } else if (!bm.active && bm.hint_until > now) {
            draw_modal_hud(bm.hint, "", "", t::text_muted, bm.hud_rect, bm.hud_frame);
        }
    }
    (void)draw_crosshair;

    if (sandbox.gizmo.active && !sandbox.gizmo.modal) {
        const auto& gizmo = sandbox.gizmo;
        char label[112];
        const unsigned held = gizmo.mods;
        const char* const pace = (held & 1u) ? " (Fine)" : (held & 2u) ? " (Fast)" : "";
        char suffix[40];
        std::snprintf(suffix, sizeof(suffix), "%s%s%s", pace, (held & 4u) ? " (Snap)" : "",
                      gizmo.mode == 0 && gizmo.surface_snap && gizmo.surface_hit ? " (Surface)"
                                                                                 : "");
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
    if (ring.active) {
        const unsigned held = ring.mods;
        const char* const pace = (held & 1u) ? " (Fine)" : (held & 2u) ? " (Fast)" : "";
        const int axis = std::clamp(ring.ring, 0, 2);
        char label[96];
        std::snprintf(label, sizeof(label), "%s \xC2\xB7 %+.0f\xC2\xB0%s%s", kRingNames[axis],
                      ring.live[axis], pace, (held & 4u) ? " (Snap)" : "");
        readout_pill(dl, io.MousePos, label, io.DisplaySize, scale);
    }
    draw_collab_presence(state, 1);

    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopFont();
    panel_scale = old_scale;
}

void OverlayPanel::draw_stage_view_tools(const EditorSnapshot& state) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& io = ImGui::GetIO();
    const float s = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    const bool want_stage_tools =
        rail_mode_ == 1 && !state.playing && !rail_picker_mode_ && !anim_whisper_;
    const float slide_vis =
        rail_mode_ == 1 ? std::clamp(1.f - d.mode_switch.slide.value, 0.f, 1.f) : 0.f;
    const float target_a = want_stage_tools ? slide_vis : 0.f;
    if (reduced_motion_) {
        d.stage_tools_alpha = target_a;
    } else {
        const float dt = std::min(std::max(io.DeltaTime, 0.f), 0.05f);
        d.stage_tools_alpha += (target_a - d.stage_tools_alpha) * (1.f - std::exp(-dt / 0.07f));
        if (std::abs(d.stage_tools_alpha - target_a) < 0.004f)
            d.stage_tools_alpha = target_a;
    }
    if (d.stage_tools_alpha <= 0.01f || !want_stage_tools)
        return;

    d.stage_look_cam = editor_anim_camera_lock();
    if (!anim_view_ && !editor_scene_key_matches('C', 0) && !io.WantTextInput &&
        !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
        !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
        ImGui::IsKeyPressed(ImGuiKey_C, false)) {
        d.stage_look_cam = !d.stage_look_cam;
        editor_set_anim_camera_lock(d.stage_look_cam);
        if (d.stage_look_cam && state.camera_count > 0)
            d.send(EditorAction::SeekShot, lite_shot_time_);
    }

    const auto scene_ptr = editor_scene_sandbox_snapshot();
    const unsigned scene_count =
        scene_ptr ? std::min<unsigned>(scene_ptr->count, unsigned(scene_sandbox::kMaxItems)) : 0u;

    const auto tool_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                            ImGuiWindowFlags_NoScrollWithMouse |
                            ImGuiWindowFlags_NoBringToFrontOnFocus |
                            ImGuiWindowFlags_NoFocusOnAppearing;
    const bool show_vtools = rail_part_visible(d.bar_hidden_mask, kPartVTools);
    const bool show_vnav = rail_part_visible(d.bar_hidden_mask, kPartVNav);
    const bool show_vball = rail_part_visible(d.bar_hidden_mask, kPartVBall);

    const float strip_w = std::round(40.f * s);
    const float strip_h = std::round((16.f + 4.f * 34.f + 3.f * 2.f + 4.f) * s);
    const float ball_sz = std::round(76.f * s);
    const float dock_top = rail_bottom_dock_top(state, io.DisplaySize, s);
    const std::size_t max_edge_n =
        std::max<std::size_t>(1, std::max(rail_stage_left_.size(), rail_stage_right_.size()));
    const float max_edge_h =
        float(max_edge_n) * 65.f * s + float(max_edge_n - 1) * 5.f * s;
    const float edge_top = std::round((io.DisplaySize.y - max_edge_h) * 0.5f);
    const float default_y = std::round(
        std::clamp(edge_top, 100.f * s, std::max(100.f * s, dock_top - strip_h - 22.f * s)));

    auto compute_edge_reach = [&](int side, float box_top, float box_bottom,
                                  float& out_open_edge, float& out_gap) -> float {
        const auto& vec = (side == 0) ? rail_stage_left_ : rail_stage_right_;
        float reach = vec.empty() ? 0.f : 65.f * s;
        out_open_edge = 0.f;
        for (unsigned tab : vec) {
            if (tab >= kRailTabs || tab == 5u)
                continue;
            if (d.open_spring[tab].value <= 0.001f)
                continue;
            const ImVec4 r = rail_drawer_rects_[tab];
            if (r.z <= r.x + 1.f || r.w <= r.y + 1.f)
                continue;
            if (r.y - 8.f * s >= box_bottom || r.w + 8.f * s <= box_top)
                continue;
            const float edge_px = (side == 0) ? r.z : (io.DisplaySize.x - r.x);
            if (edge_px > reach)
                reach = edge_px;
            if (edge_px > out_open_edge)
                out_open_edge = edge_px;
        }
        const float open_t = std::clamp((reach / s - 65.f) / 160.f, 0.f, 1.f);
        out_gap = (12.f + 14.f * open_t) * s;
        return reach;
    };

    auto draw_grip6 = [&](ImDrawList* wdl, ImVec2 mn, bool hovered, bool held_drag) {
        const ImU32 gcol = held_drag ? t::U32(t::text_primary)
                           : hovered ? t::U32(t::text_muted)
                                     : rail_theme::U32(93, 93, 99, 255);
        const float cx = mn.x + strip_w * 0.5f;
        const float cy = mn.y + 8.f * s;
        for (int r = 0; r < 2; ++r)
            for (int c = -1; c <= 1; ++c)
                wdl->AddCircleFilled(ImVec2(cx + c * 4.f * s, cy + (r ? 2.f : -2.f) * s),
                                     1.0f * s, gcol, 8);
    };

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                        ImGui::GetStyle().Alpha * d.stage_tools_alpha);

    auto step_toolstrip_pos = [&](int side, float min_y, float box_top_off, bool custom_pos,
                                  ImVec2 custom_pt, bool dragging, RailDesignState::Spring& sx,
                                  RailDesignState::Spring& sy, float& out_x, float& out_y) {
        float target_y = std::clamp(custom_pos ? custom_pt.y : default_y, min_y,
                                    std::max(min_y, io.DisplaySize.y - strip_h - 12.f * s));
        float open_edge = 0.f, gap = 12.f * s;
        const float reach = compute_edge_reach(side, target_y - box_top_off, target_y + strip_h,
                                               open_edge, gap);
        float target_x = custom_pos
                             ? custom_pt.x
                             : (side == 0 ? (reach + gap) : (io.DisplaySize.x - reach - strip_w - gap));
        if (open_edge > 0.f && !dragging)
            target_x = side == 0 ? std::max(target_x, open_edge + gap)
                                 : std::min(target_x, io.DisplaySize.x - open_edge - strip_w - gap);
        target_x = std::clamp(target_x, 12.f * s, std::max(12.f * s, io.DisplaySize.x - strip_w - 12.f * s));
        if (dragging || !sx.initialized) {
            sx.snap(target_x);
            sy.snap(target_y);
        } else {
            sx.set(target_x, true);
            sy.set(target_y, true);
            sx.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.2f, 1.0f);
            sy.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.2f, 1.0f);
        }
        out_x = sx.value;
        out_y = sy.value;
        if (!dragging && open_edge > 0.f) {
            if (side == 0 && out_x < open_edge + 12.f * s) {
                out_x = std::min(open_edge + 12.f * s, io.DisplaySize.x - strip_w - 12.f * s);
                sx.value = out_x;
                sx.velocity = 0.f;
            } else if (side == 1) {
                const float lim = io.DisplaySize.x - open_edge - strip_w - 12.f * s;
                if (out_x > lim) {
                    out_x = std::max(12.f * s, lim);
                    sx.value = out_x;
                    sx.velocity = 0.f;
                }
            }
        }
    };
    auto draw_toolstrip_win = [&](const char* win_id, const char* grip_id, const char* ctx_id,
                                  const char* btn_fmt, const char* hide_label, unsigned hide_bit,
                                  int part_idx, int icon_base, const char* const tips[4],
                                  ImVec2 vp, bool& custom_pos, ImVec2& custom_pt, bool& dragging,
                                  auto&& on_button) {
        ImGui::SetNextWindowPos(vp);
        ImGui::SetNextWindowSize(ImVec2(strip_w, strip_h));
        if (ImGui::Begin(win_id, nullptr, tool_flags)) {
            ImGui::SetWindowFontScale(s / rail_font_dpi_);
            auto* wdl = ImGui::GetWindowDrawList();
            const ImVec2 ve(vp.x + strip_w, vp.y + strip_h);
            d.bar_part_rects[part_idx] = ImVec4(vp.x, vp.y, ve.x, ve.y);
            wdl->AddRectFilled(vp, ve, t::U32(t::bg_window), 6.f * s);
            wdl->AddRect(vp, ve,
                         dragging ? rail_theme::U32(69, 69, 75, 255) : t::U32(t::border_default),
                         6.f * s, 0, s);
            ImGui::SetCursorScreenPos(vp);
            ImGui::InvisibleButton(grip_id, ImVec2(strip_w, 16.f * s));
            const bool ghov = ImGui::IsItemHovered();
            if (ghov && ImGui::IsMouseDoubleClicked(0)) {
                custom_pos = false;
                dragging = false;
            } else if (ghov && ImGui::IsMouseClicked(0)) {
                dragging = true;
                d.stage_strip_grab = ImVec2(io.MousePos.x - vp.x, io.MousePos.y - vp.y);
            }
            if (dragging) {
                if (ImGui::IsMouseDown(0)) {
                    custom_pos = true;
                    custom_pt = ImVec2(io.MousePos.x - d.stage_strip_grab.x,
                                       io.MousePos.y - d.stage_strip_grab.y);
                } else {
                    dragging = false;
                }
            }
            if (ghov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                ImGui::OpenPopup(ctx_id);
            draw_grip6(wdl, vp, ghov, dragging);
            for (int i = 0; i < 4; ++i) {
                const ImVec2 b0(vp.x + 3.f * s, vp.y + (16.f + i * 36.f) * s);
                const ImVec2 b1(b0.x + 34.f * s, b0.y + 34.f * s);
                ImGui::SetCursorScreenPos(b0);
                char bid[32];
                std::snprintf(bid, sizeof(bid), btn_fmt, i);
                const bool clicked = ImGui::InvisibleButton(bid, ImVec2(34.f * s, 34.f * s));
                const bool hov = ImGui::IsItemHovered();
                if (hov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                    ImGui::OpenPopup(ctx_id);
                const bool on = on_button(i, clicked);
                if (on || hov)
                    wdl->AddRectFilled(b0, b1, t::U32(on ? t::button_default : t::bg_field_soft),
                                       4.f * s);
                rail_icons::DrawStageToolIcon(wdl, ImVec2((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f),
                                              s, icon_base + i,
                                              t::U32(on || hov ? t::text_primary : t::text_muted));
                if (hov)
                    k::ShowTooltip(tips[i]);
            }
            if (rail_kit::BeginPopupMenu(ctx_id)) {
                if (ImGui::MenuItem(hide_label)) {
                    d.bar_hidden_mask |= (1u << hide_bit);
                    d.bar_mine_mask = d.bar_hidden_mask;
                    d.customise_preset = 2;
                }
                if (ImGui::MenuItem("Reset position", nullptr, false, custom_pos))
                    custom_pos = false;
                rail_kit::EndPopupMenu();
            }
        }
        ImGui::End();
    };

    if (show_vtools) {
        float vx = 0.f, vy = default_y;
        step_toolstrip_pos(0, 12.f * s, 0.f, d.stage_vtools_custom_pos, d.stage_vtools_pos,
                           d.stage_vtools_dragging, d.stage_vtools_x, d.stage_vtools_y, vx, vy);
        static const char* const kToolTips[4]{
            "Move (G)", "Rotate (R)", "Scale (S)", "Move, rotate and scale (T)"};
        draw_toolstrip_win("##kara-vtools-win", "##kara-vtools-grip", "##kara-vtools-ctx",
                           "##kara-vtool-%d", "Hide object tools", 20, kPartVTools, 0, kToolTips,
                           ImVec2(std::round(vx), std::round(vy)), d.stage_vtools_custom_pos,
                           d.stage_vtools_pos, d.stage_vtools_dragging,
                           [&](int i, bool clicked) {
                               if (clicked)
                                   sandbox.tool = i;
                               return sandbox.tool == i;
                           });
    }

    float vnav_x = 0.f, vnav_y = default_y;
    step_toolstrip_pos(1, show_vball ? (94.f * s) : (12.f * s), show_vball ? (86.f * s) : 0.f,
                       d.stage_vnav_custom_pos, d.stage_vnav_pos, d.stage_vnav_dragging,
                       d.stage_vnav_x, d.stage_vnav_y, vnav_x, vnav_y);

    if (show_vnav) {
        static const char* const kNavTips[4]{
            "Zoom: click or drag up/down", "Pan: drag view", "Look through camera (C)", "Floor grid"};
        draw_toolstrip_win("##kara-vnav-win", "##kara-vnav-grip", "##kara-vnav-ctx",
                           "##kara-vnav-%d", "Hide view buttons", 21, kPartVNav, 4, kNavTips,
                           ImVec2(std::round(vnav_x), std::round(vnav_y)), d.stage_vnav_custom_pos,
                           d.stage_vnav_pos, d.stage_vnav_dragging,
                           [&](int i, bool clicked) {
                               if (clicked) {
                                   if (i == 0 && sandbox.selected < scene_count)
                                       d.send(EditorAction::SceneSandboxFocusCamera, sandbox.selected);
                                   else if (i == 2) {
                                       d.stage_look_cam = !d.stage_look_cam;
                                       editor_set_anim_camera_lock(d.stage_look_cam);
                                       if (d.stage_look_cam && state.camera_count > 0)
                                           d.send(EditorAction::SeekShot, lite_shot_time_);
                                   } else if (i == 3) {
                                       d.stage_floor_grid = !d.stage_floor_grid;
                                   }
                               }
                               if ((i == 0 || i == 1) && ImGui::IsItemActivated()) {
                                   d.stage_vnav_zoom_dragging = (i == 0);
                                   d.stage_vnav_pan_dragging = (i == 1);
                                   d.stage_vnav_drag_last = io.MousePos;
                               }
                               if (i == 0 && d.stage_vnav_zoom_dragging) {
                                   if (ImGui::IsMouseDown(0)) {
                                       const float dy = io.MousePos.y - d.stage_vnav_drag_last.y;
                                       d.stage_vnav_drag_last = io.MousePos;
                                       if (std::abs(dy) > 0.5f) {
                                           const double yaw = state.pose[4] * (3.141592653589793 / 180.0);
                                           const double pitch = state.pose[3] * (3.141592653589793 / 180.0);
                                           const double step = -double(dy) * 3.5;
                                           CameraPose next = state.pose;
                                           next[0] += std::cos(pitch) * std::cos(yaw) * step;
                                           next[1] += std::cos(pitch) * std::sin(yaw) * step;
                                           next[2] += -std::sin(pitch) * step;
                                           editor_request_pip_jump(next, 0.0);
                                       }
                                       ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                                   } else {
                                       d.stage_vnav_zoom_dragging = false;
                                   }
                               }
                               if (i == 1 && d.stage_vnav_pan_dragging) {
                                   if (ImGui::IsMouseDown(0)) {
                                       const float dx = io.MousePos.x - d.stage_vnav_drag_last.x;
                                       const float dy = io.MousePos.y - d.stage_vnav_drag_last.y;
                                       d.stage_vnav_drag_last = io.MousePos;
                                       if (std::abs(dx) > 0.5f || std::abs(dy) > 0.5f) {
                                           const double yaw = state.pose[4] * (3.141592653589793 / 180.0);
                                           CameraPose next = state.pose;
                                           next[0] += -std::sin(yaw) * double(dx) * 1.8;
                                           next[1] += std::cos(yaw) * double(dx) * 1.8;
                                           next[2] += double(dy) * 1.8;
                                           editor_request_pip_jump(next, 0.0);
                                       }
                                       ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                                   } else {
                                       d.stage_vnav_pan_dragging = false;
                                   }
                               }
                               return (i == 3 && d.stage_floor_grid) ||
                                      (i == 2 && (d.stage_look_cam || state.playing)) ||
                                      (i == 0 && d.stage_vnav_zoom_dragging) ||
                                      (i == 1 && d.stage_vnav_pan_dragging);
                           });
    }

    if (show_vball) {
        const float ball_h = std::round(84.f * s);
        const float bx = std::clamp(vnav_x + strip_w * 0.5f - ball_sz * 0.5f, 8.f * s,
                                    std::max(8.f * s, io.DisplaySize.x - ball_sz - 8.f * s));
        const float by = std::clamp(vnav_y - 86.f * s, 8.f * s,
                                    std::max(8.f * s, io.DisplaySize.y - ball_h - 8.f * s));
        const ImVec2 b0(std::round(bx), std::round(by));
        const ImVec2 bc(b0.x + 38.5f * s, b0.y + 32.5f * s);
        ImGui::SetNextWindowPos(b0);
        ImGui::SetNextWindowSize(ImVec2(ball_sz, ball_h));
        if (ImGui::Begin("##kara-vball-win", nullptr, tool_flags)) {
            ImGui::SetWindowFontScale(s / rail_font_dpi_);
            auto* wdl = ImGui::GetWindowDrawList();
            d.bar_part_rects[kPartVBall] = ImVec4(b0.x, b0.y, b0.x + ball_sz, b0.y + ball_h);
            ImGui::SetCursorScreenPos(b0);
            ImGui::InvisibleButton("##kara-view-ring", ImVec2(ball_sz, ball_h));
            const bool bhov = ImGui::IsItemHovered();
            if (bhov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                ImGui::OpenPopup("##kara-vball-ctx");

            const double yaw = state.pose[4] * (3.141592653589793 / 180.0);
            const double pitch = state.pose[3] * (3.141592653589793 / 180.0);
            const double cp = std::cos(pitch), sp = std::sin(pitch);
            const double cy = std::cos(yaw), sy = std::sin(yaw);
            const double e_v[3]{-cp * cy, -cp * sy, sp};
            const double r_v[3]{sy, -cy, 0.0};
            const double u_v[3]{sp * cy, sp * sy, cp};
            auto dot3 = [](const double a[3], const double b[3]) {
                return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            };
            auto proj_ball = [&](const double a[3], float radius) {
                return ImVec2(bc.x + float(dot3(a, r_v)) * radius * s,
                              bc.y - float(dot3(a, u_v)) * radius * s);
            };
            static constexpr double kE3[3][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
            static constexpr const char* kSides[3][2]{{"Right", "Left"}, {"Back", "Front"},
                                                      {"Top", "Bottom"}};

            int hot_axis = -1, hot_sign = 0;
            double hot_depth = -1e9;
            if (bhov && !d.stage_ball_dragging) {
                for (int ai = 0; ai < 3; ++ai) {
                    for (int sg : {1, -1}) {
                        const double vec[3]{kE3[ai][0] * sg, kE3[ai][1] * sg, kE3[ai][2] * sg};
                        const ImVec2 tip = proj_ball(vec, ai == 2 ? 20.f : 23.f);
                        const double depth = dot3(vec, e_v);
                        if (std::hypot(io.MousePos.x - tip.x, io.MousePos.y - tip.y) <= 10.f * s &&
                            depth > hot_depth) {
                            hot_depth = depth;
                            hot_axis = ai;
                            hot_sign = sg;
                        }
                    }
                }
            }

            if (ImGui::IsItemActivated()) {
                d.stage_ball_dragging = true;
                d.stage_ball_moved = false;
                d.stage_ball_start = io.MousePos;
            }
            if (d.stage_ball_dragging) {
                if (ImGui::IsMouseDown(0)) {
                    const float dx = io.MousePos.x - d.stage_ball_start.x;
                    const float dy = io.MousePos.y - d.stage_ball_start.y;
                    if (std::hypot(dx, dy) > 2.5f) {
                        d.stage_ball_moved = true;
                        d.stage_ball_start = io.MousePos;
                        CameraPose next = state.pose;
                        next[4] = std::fmod(next[4] - double(dx) * 0.55 + 540.0, 360.0) - 180.0;
                        next[3] = std::clamp(next[3] + double(dy) * 0.45, -85.0, 85.0);
                        editor_request_pip_jump(next, 0.0);
                    }
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                } else {
                    if (!d.stage_ball_moved && bhov) {
                        CameraPose next = state.pose;
                        if (hot_axis >= 0) {
                            int sg = hot_sign;
                            if (sg * e_v[hot_axis] > 0.999)
                                sg = -sg;
                            if (hot_axis == 2) {
                                next[3] = sg > 0 ? 85.0 : -85.0;
                            } else {
                                next[3] = 0.0;
                                next[4] = hot_axis == 0 ? (sg > 0 ? 180.0 : 0.0)
                                                        : (sg > 0 ? -90.0 : 90.0);
                            }
                        } else {
                            static constexpr double kSnapAngles[6][2]{
                                {0.0, 90.0}, {0.0, -90.0}, {0.0, 0.0},
                                {0.0, 180.0}, {85.0, 0.0}, {-85.0, 0.0}};
                            d.stage_ball_hover_face = (d.stage_ball_hover_face + 1) % 6;
                            next[3] = kSnapAngles[d.stage_ball_hover_face][0];
                            next[4] = kSnapAngles[d.stage_ball_hover_face][1];
                        }
                        editor_request_pip_jump(next, 0.0);
                    }
                    d.stage_ball_dragging = false;
                }
            }

            const float bg_alpha = bhov || d.stage_ball_dragging ? 0.85f : 0.50f;
            wdl->AddCircleFilled(bc, 29.f * s, rail_theme::U32(7, 8, 9, int(bg_alpha * 255.f)), 36);

            const double flat = std::hypot(e_v[0], e_v[1]);
            const bool lvl = std::abs(e_v[2]) * 23.0 < 0.6;
            struct RingSeg {
                ImVec2 a, b;
                ImU32 col;
                float w;
                bool near_side;
            };
            constexpr int kBallSegs = 48;
            RingSeg segs[kBallSegs];
            int seg_count = 0;
            for (int i = 0; i < kBallSegs; ++i) {
                const double a0 = double(i) / double(kBallSegs) * 6.283185307179586;
                const double a1 = double(i + 1) / double(kBallSegs) * 6.283185307179586;
                const double am = 0.5 * (a0 + a1);
                const double p0[3]{std::sin(a0), -std::cos(a0), 0.0};
                const double p1[3]{std::sin(a1), -std::cos(a1), 0.0};
                const double pm[3]{std::sin(am), -std::cos(am), 0.0};
                const double z = dot3(pm, e_v);
                const bool front = -pm[1] > 0.7;
                const bool near_side = flat < 0.02 || z > 0.0;
                if (!near_side && lvl)
                    continue;
                const float alpha = front ? (near_side ? 0.96f : 0.60f)
                                          : (near_side ? 0.42f : 0.22f);
                segs[seg_count++] = {proj_ball(p0, 23.f), proj_ball(p1, 23.f),
                                     rail_theme::U32(255, 255, 255, int(alpha * 255.f)),
                                     (front ? 1.85f : 1.0f) * s, near_side};
            }
            auto draw_ring_pass = [&](bool near_pass) {
                for (int i = 0; i < seg_count; ++i)
                    if (segs[i].near_side == near_pass)
                        wdl->AddLine(segs[i].a, segs[i].b, segs[i].col, segs[i].w);
            };
            auto draw_axes_pass = [&]() {
                const float foot =
                    e_v[2] < 0.0 && flat > 0.001
                        ? float(std::min(18.0, 23.0 * (-e_v[2]) / flat * 0.9))
                        : 0.f;
                int order[3]{0, 1, 2};
                double depths[3]{dot3(kE3[0], e_v), dot3(kE3[1], e_v), dot3(kE3[2], e_v)};
                std::sort(order, order + 3, [&](int a, int b) { return depths[a] < depths[b]; });
                const ImVec4 kAxCols[3]{t::curve_x, t::curve_y, t::curve_z};
                for (int oi = 0; oi < 3; ++oi) {
                    const int i = order[oi];
                    const float k0 = i == 2 ? foot : 0.f;
                    const float k1 = i == 2 ? 20.f : 22.f;
                    const ImVec2 p = proj_ball(kE3[i], k0);
                    const ImVec2 q = proj_ball(kE3[i], k1);
                    if (std::hypot(q.x - p.x, q.y - p.y) < 2.f * s)
                        continue;
                    ImVec4 col = kAxCols[i];
                    col.w = depths[i] < -0.3 ? 0.55f : 0.95f;
                    wdl->AddLine(p, q, t::U32(col), 1.35f * s);
                }
            };

            if (e_v[2] < 0.0) {
                draw_axes_pass();
                draw_ring_pass(false);
            } else {
                draw_ring_pass(false);
                draw_axes_pass();
            }
            draw_ring_pass(true);
            if (hot_axis >= 0) {
                const double vec[3]{kE3[hot_axis][0] * hot_sign, kE3[hot_axis][1] * hot_sign,
                                    kE3[hot_axis][2] * hot_sign};
                wdl->AddLine(bc, proj_ball(vec, hot_axis == 2 ? 20.f : 23.f),
                             rail_theme::U32(255, 255, 255, 255), 1.6f * s);
            }

            double best_dot = -2.0;
            const char* face_lbl = "Front";
            if (hot_axis >= 0) {
                face_lbl = kSides[hot_axis][hot_sign > 0 ? 0 : 1];
            } else {
                for (int i = 0; i < 3; ++i) {
                    for (int sg : {1, -1}) {
                        const double ddot = sg * e_v[i];
                        if (ddot > best_dot + 0.001) {
                            best_dot = ddot;
                            face_lbl = kSides[i][sg > 0 ? 0 : 1];
                        }
                    }
                }
            }
            const bool full_ink = hot_axis >= 0 || best_dot > 0.9995 || bhov;
            const float fw = k::TextWidth(face_lbl, k::Role::Small);
            k::PaintText(wdl, k::Role::Small, face_lbl,
                         ImVec2(bc.x - fw * 0.5f * s, b0.y + 65.f * s), 13.f,
                         t::U32(full_ink ? t::text_primary : t::text_muted));
            if (bhov)
                k::ShowTooltip("Drag to orbit \xC2\xB7 Click an axis tip to snap view \xC2\xB7 Right-click to hide.");
            if (rail_kit::BeginPopupMenu("##kara-vball-ctx")) {
                if (ImGui::MenuItem("Hide view ring")) {
                    d.bar_hidden_mask |= (1u << 22);
                    d.bar_mine_mask = d.bar_hidden_mask;
                    d.customise_preset = 2;
                }
                rail_kit::EndPopupMenu();
            }
        }
        ImGui::End();
    }
    ImGui::PopStyleVar(2);
}
bool OverlayPanel::stage_floor_grid() const noexcept {
    return !rail_design_ || rail_design_->stage_floor_grid;
}
}
