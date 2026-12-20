// Scene sandbox viewport overlay: placed objects, the live drop reticle, the
// clickable 3D gizmo and the editor-only light helpers. It is created before the
// rail into its own full-stage window, so the rail, its drawers and the
// transport stay on top for input and pixels. All edits go through the existing
// bounded editor action queue; the project is never mutated mid-drag.
#include "dolly_overlay_panel.hpp"
#include "dolly_anim_keys.hpp"
#include "dolly_object_picker.hpp"
#include "dolly_overlay.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rig_appearance.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_scrub_math.hpp"
#include "dolly_flight.hpp"
#include "dolly_source_axes.hpp"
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

// Screen length of each clickable Move axis (design px): the world length
// follows the camera distance so the arrows keep this span at any distance,
// clamped to kAxisWorldMin .. kAxisWorldMax world units.
constexpr float kAxisScreenLength = 64.0f;
constexpr double kAxisWorldMin = 8.0, kAxisWorldMax = 4096.0;
// The selected object's centre handle radius and the axis hit band (design
// px). Axes own everything past the centre: no dead ring between them.
constexpr float kGizmoCentreRadius = 13.0f, kGizmoAxisBand = 11.0f;
// The drag-start surface snapshot must reproject within this many screen
// pixels of the cursor, otherwise a snapshot from another angle would place
// the object somewhere the user is not pointing at.
constexpr double kProbeScreenRadius = 64.0;

} // namespace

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
} // namespace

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
    const auto on = [&](rig::Limb limb) { return ik.limbs[std::size_t(limb)].enabled; };
    return (on(rig::Limb::LegL) || on(rig::Limb::LegR)) &&
           !(on(rig::Limb::ArmL) || on(rig::Limb::ArmR));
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

// One R / Q / E press turns a held tile this many degrees.
constexpr float kDragYawStep = 15.0f;

// End the tile drag's live 3D preview: a drop holds it until the placed row
// spawns in its place (no flicker); anything else removes it at once.
void end_drag_preview(SandboxUiState& sandbox, bool handoff) noexcept {
    if (!sandbox.drag_preview_live)
        return;
    if (handoff)
        scene_sandbox_runtime::hold_drag_preview_for_handoff();
    else
        scene_sandbox_runtime::clear_drag_preview();
    sandbox.drag_preview_live = false;
}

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

// Ground hits farther than this from the camera fall back to the session
// distance (a near-horizon ray would otherwise land the object off in the
// distance).
constexpr double kGroundReachMax = 8192.0;
// The world point under `screen` from the Ready depth snapshot (of this very
// view) or the map ground under it. `source` is 0 for the depth surface, 1 for
// the ground, 2 for the session distance (the ground hit was out of reach).
// False with no usable hit.
bool surface_point_at(const VisualizationView& view, ImVec2 screen, Vec3& point, int& source,
                      bool snap_grid, double place_distance = kPlaceDistanceDefault);

bool sandbox_place_at(SandboxUiState& sandbox, const VisualizationView& view, ImVec2 screen,
                      Vec3& point) {
    if (!sandbox.ground || sandbox.drag_distance_override) {
        // Distance: the session depth the wheel pushes and pulls.
        sandbox.drop_source = 2;
        return object_place_view(view, screen.x, screen.y, PlaceMode::Distance,
                                 sandbox.place_distance, 0.0, point);
    }
    // Prefer the scene-depth surface: roofs, stairs, props and streets, from
    // the one full-screen depth snapshot taken at drag start, before the drag's
    // own 3D preview existed. A CPU lookup: no lag, and the preview can never
    // occlude itself (the live depth under the cursor would hit the preview,
    // then the floor, then the preview again, every other frame).
    int source = 1;
    const bool hit =
        surface_point_at(view, screen, point, source, sandbox.snap_grid, sandbox.place_distance);
    sandbox.drop_source = source;
    return hit;
}

bool surface_point_at(const VisualizationView& view, ImVec2 screen, Vec3& point, int& source,
                      bool snap_grid, double place_distance) {
    float sampled[3]{};
    // Only a snapshot of this very view: a Ready snapshot the camera has since
    // left (an orbit, a fly step) would answer stale world points.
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
                    // Snap the horizontal grid only: rounding Z would lift the
                    // drop off the roof or stair the depth snapshot found.
                    point[0] = std::round(point[0] / 16.0) * 16.0;
                    point[1] = std::round(point[1] / 16.0) * 16.0;
                }
                return true;
            }
        }
    }
    // Map ground: the baked collision grid, then the aim ray, then refinement.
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
    // A ray aimed above the horizon / at the sky misses the ground plane and
    // falls back to PlaceMode::Distance; report source = 2 (Distance) instead
    // of misclassifying mid-air sky points as Ground.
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
        // A ray that misses the refined floor (it lies above the camera or
        // behind it) comes back at the 600 u Distance fallback instead, a
        // point floating mid-air: keep the last real plane hit.
        if (std::abs(refined[2] - double(hit_z)) > 1e-3)
            break;
        point = refined;
    }
    // A ray grazing the horizon meets the plane absurdly far away: past the
    // reach a placement still makes sense, hold the object at the session
    // distance instead (source 2) so it never lands out of sight.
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
// Drop to ground probes the map floor from this far above the object, so an
// object sunk slightly into the floor comes back up onto it.
constexpr float kDropProbeLift = 64.0f;

// ImGui key for a Windows virtual key a Scene Builder chord may use (letters,
// digits, function keys, navigation and the OEM punctuation Controls offers).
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

}  // namespace

// A fresh press of the configured Scene Builder chord. `loose` ignores held
// scrub keys for a chord without modifiers, so Ctrl / Shift / Alt shaping a
// modal transform never block X / Y / Z.
bool scene_chord_pressed(SceneKey key, bool loose) {
    const EditorBinding binding = editor_scene_key(key);
    const ImGuiKey imgui_key = imgui_key_for_vk(binding.vk);
    if (imgui_key == ImGuiKey_None || !ImGui::IsKeyPressed(imgui_key, false))
        return false;
    const auto& io = ImGui::GetIO();
    const unsigned held = (io.KeyCtrl ? 1u : 0u) | (io.KeyAlt ? 2u : 0u) | (io.KeyShift ? 4u : 0u);
    return held == binding.modifiers || (loose && binding.modifiers == 0);
}

// A fresh press of the replay loop chord (B-12; exact modifiers).
bool replay_chord_pressed(ReplayKey key) {
    const EditorBinding binding = editor_replay_key(key);
    const ImGuiKey imgui_key = imgui_key_for_vk(binding.vk);
    if (imgui_key == ImGuiKey_None || !ImGui::IsKeyPressed(imgui_key, false))
        return false;
    const auto& io = ImGui::GetIO();
    const unsigned held = (io.KeyCtrl ? 1u : 0u) | (io.KeyAlt ? 2u : 0u) | (io.KeyShift ? 4u : 0u);
    return held == binding.modifiers;
}

// Human-readable label of a Scene Builder chord for the modal HUD / Studio
// chrome ("X", "Shift+D", "Mouse4", "K"); "" when unbound.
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
} // namespace

// World length of the Move axes at `origin` so they span about
// kAxisScreenLength design px at UI `scale`: the camera distance times the
// world size of one screen px there.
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
    if (!constant_screen)
        return 32.0 * mult;
    const double dx = origin[0] - view.pose[0], dy = origin[1] - view.pose[1],
                 dz = origin[2] - view.pose[2];
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double half_fov = std::clamp(view.horizontal_fov, 1.0, 170.0) * 0.5 * 3.14159265358979 /
                            180.0;
    const double width = view.width > 1.0 ? view.width : 1920.0;
    double length = double(kAxisScreenLength) * mult * double(std::max(scale, 0.01f)) * distance *
                    std::tan(half_fov) / (width * 0.5);
    if (!std::isfinite(length))
        length = 64.0 * mult;
    return std::clamp(length, kAxisWorldMin * mult, kAxisWorldMax * mult);
}

// Screen radius (px) for the 3D bone rotation rings at `centre`: steady screen
// pixels when constant screen-space is ON, or a true 10u-radius world sphere
// projected through the camera FOV when OFF.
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

// Pixel scale for skeleton bone dots and Limb IK diamonds at `world_pos`:
// steady screen pixels when constant screen-space is ON, or perspective-scaled
// with a readable floor (0.45x) when OFF.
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
// A localized SDF fog volume's staging guide in its own tint: an oriented 3D
// wireframe box (for Box shape) or 3 orthogonal rings (for Sphere shape).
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
        auto ellip = [&](const Vec3& u, double ru, const Vec3& v, double rv, ImU32 ink) {
            std::array<Vec3, 32> ring{};
            for (int i = 0; i < 32; ++i) {
                const double a = 6.283185307179586 * i / 32.0;
                const double ca = std::cos(a) * ru, sa = std::sin(a) * rv;
                ring[std::size_t(i)] = {c[0] + u[0] * ca + v[0] * sa,
                                        c[1] + u[1] * ca + v[1] * sa,
                                        c[2] + u[2] * ca + v[2] * sa};
            }
            polyline(dl, view, ring.data(), 32, true, ink, weight);
        };
        ellip(ax, hx, ay, hy, colour);
        ellip(ax, hx, az, hz, quiet);
        ellip(ay, hy, az, hz, quiet);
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
// A volumetric plume's staging guide in its own tint: an origin ring, the jet
// arrow along its aim (longer for a faster jet), dashed cone rays and the
// ellipse they end on (a sphere-like ring set for Omni).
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
    auto ring = [&](const Vec3& centre, const Vec3& a, const Vec3& b, double size, ImU32 ink) {
        std::array<Vec3, 32> points{};
        for (int index = 0; index < 32; ++index) {
            const double angle = 6.283185307179586 * index / 32.0;
            const double c = std::cos(angle) * size, s = std::sin(angle) * size;
            points[std::size_t(index)] = {centre[0] + a[0] * c + b[0] * s,
                                          centre[1] + a[1] * c + b[1] * s,
                                          centre[2] + a[2] * c + b[2] * s};
        }
        polyline(dl, view, points.data(), 32, true, ink, weight);
    };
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
    // Origin ring: the emitter's core.
    ring(origin, right, up, std::min(radius * 0.18, 48.0), colour);
    const bool omni = item.outer_cone >= ss::kPlumeConeMax;
    if (omni) {
        // Omni spreads every way: three great circles of its reach.
        const Vec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
        ring(origin, x, y, reach, quiet);
        ring(origin, x, z, reach, quiet);
        ring(origin, y, z, reach, quiet);
        return;
    }
    const Vec3 tip{origin[0] + forward[0] * reach, origin[1] + forward[1] * reach,
                   origin[2] + forward[2] * reach};
    ImVec2 a{}, b{};
    if (project_world(view, origin, a) && project_world(view, tip, b)) {
        dl->AddLine(a, b, colour, weight * 1.3f);
        const ImVec2 direction(b.x - a.x, b.y - a.y);
        const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y);
        if (length > 8 * scale) {
            const ImVec2 unit(direction.x / length, direction.y / length);
            const float head = 8 * scale;
            dl->AddTriangleFilled(b,
                                  ImVec2(b.x - unit.x * head - unit.y * head * .55f,
                                         b.y - unit.y * head + unit.x * head * .55f),
                                  ImVec2(b.x - unit.x * head + unit.y * head * .55f,
                                         b.y - unit.y * head - unit.x * head * .55f),
                                  colour);
        }
    }
    const double cone = std::clamp(double(item.outer_cone), double(ss::kPlumeConeMin), 80.0) *
                        3.14159265358979323846 / 180.0;
    const double spread = std::tan(cone) * reach;
    ring(tip, right, up, spread, quiet);
    for (int index = 0; index < 4; ++index) {
        const double angle = 1.5707963267948966 * index;
        const double c = std::cos(angle) * spread, s = std::sin(angle) * spread;
        const Vec3 edge{tip[0] + right[0] * c + up[0] * s, tip[1] + right[1] * c + up[1] * s,
                        tip[2] + right[2] * c + up[2] * s};
        dashed(origin, edge, quiet);
    }
}

// Limb IK targets live in the character's model space; the viewport works in
// world space through the root the last solve published.
constexpr double kIkAxisLength = 14.0;  // model units of a diamond's axis arms
constexpr double kIkSnapStep = 1.0;     // Alt-drag grid in model units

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

// A model axis (0/1/2) as a world direction.
Vec3 ik_world_axis(const scene_sandbox_runtime::RigInfo& info, int axis) {
    float unit[3]{};
    unit[axis] = 1.0f;
    float turned[3]{};
    rig::quat_rotate(info.root_rotation, unit, turned);
    return Vec3{turned[0], turned[1], turned[2]};
}

// Ring names in Pitch, Yaw, Roll order (the override angle each one turns).
constexpr const char* kRingNames[3]{"Pitch", "Yaw", "Roll"};

// Re-anchor a ring drag at the pointer without a jump: the angle so far is
// already folded into the caller's base.
void reanchor_ring(rig::RingDrag& drag, ImVec2 mouse) {
    drag.anchor[0] = mouse.x;
    drag.anchor[1] = mouse.y;
    drag.turned = 0.0;
    drag.last_angle = std::atan2(mouse.y - drag.centre[1], mouse.x - drag.centre[0]);
}

// The orbit pivot: the selected character's torso (between its pelvis and
// head), a selected prop or light, or a point ahead of the camera.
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
    // A character stands on its origin: lift to its chest until the skeleton is live.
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
} // namespace

bool OverlayPanel::sandbox_interaction_active() const noexcept {
    return (rail_design_ && rail_design_->sandbox.busy()) || anim_.drag != 0 ||
           anim_.pan_button >= 0 || anim_.bar_drag != 0 || anim_.vbar_drag ||
           curve_anim_drag_.active || curve_bezier_drag_.active;
}
bool OverlayPanel::sandbox_drag_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.drag_active;
}
int OverlayPanel::sandbox_drop_pill_frame() const noexcept {
    return rail_design_ ? rail_design_->sandbox.drop_pill_frame : -1;
}
bool OverlayPanel::sandbox_drop_pill_foreground() const noexcept {
    return rail_design_ && rail_design_->sandbox.drop_pill_foreground;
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
    auto& bone_modal = rail_design_->sandbox.bone_modal;
    if (!bone_modal.active && bone_modal.pelvis_hold) {
        scene_sandbox_runtime::clear_ik_drag_override();
        bone_modal.pelvis_hold = false;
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
    sandbox.hover_axis = -1;
    if (sandbox.gizmo.active || sandbox.gizmo.override_active)
        scene_sandbox_runtime::clear_drag_override();
    sandbox.gizmo.active = false;
    sandbox.gizmo.modal = false;
    sandbox.gizmo.override_active = false;
    sandbox.gizmo.override_until = -1;
    sandbox.gizmo.override_seq = 0;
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
    sandbox.ik_drag.override_active = false;
    sandbox.ik_drag.override_until = -1;
    sandbox.ik_drag.override_seq = 0;
    sandbox.ik_hover = sandbox.ik_hover_axis = -1;
    auto& bone_modal = sandbox.bone_modal;
    if (bone_modal.active)
        bone_modal.kind == 0 ? scene_sandbox_runtime::clear_bone_drag_override()
                             : scene_sandbox_runtime::clear_ik_drag_override();
    if (bone_modal.pelvis_hold && !bone_modal.active)
        scene_sandbox_runtime::clear_ik_drag_override();
    bone_modal.active = false;
    bone_modal.pelvis_hold = false;
    bone_modal.pelvis_until = -1;
    bone_modal.pelvis_seq = 0;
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
    clip_browser_frame(*rail_design_, true);
    weather_runtime::clear_surface_probe();
    weather_runtime::clear_surface_snapshot();
}
unsigned OverlayPanel::sandbox_page() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.page) : 0u;
}
unsigned OverlayPanel::sandbox_filter() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.filter) : 0u;
}
std::size_t OverlayPanel::sandbox_visible_count() const noexcept {
    return rail_design_ ? rail_design_->sandbox.visible.size() : 0u;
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
float OverlayPanel::sandbox_drag_yaw() const noexcept {
    return rail_design_ ? rail_design_->sandbox.drag_yaw : 0.0f;
}
int OverlayPanel::sandbox_drag_light_frame() const noexcept {
    return rail_design_ ? rail_design_->sandbox.drag_light_helper_frame : -1;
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
ImVec4 OverlayPanel::sandbox_header_rect(unsigned which) const noexcept {
    return rail_design_ && which < 2 ? rail_design_->sandbox.header_rects[which] : ImVec4();
}
bool OverlayPanel::sandbox_gizmo_modal() const noexcept {
    return rail_design_ && rail_design_->sandbox.gizmo.active && rail_design_->sandbox.gizmo.modal;
}
int OverlayPanel::sandbox_hover_axis() const noexcept {
    return rail_design_ ? rail_design_->sandbox.hover_axis : -1;
}
int OverlayPanel::sandbox_tool() const noexcept {
    return rail_design_ ? rail_design_->sandbox.tool : 0;
}
void OverlayPanel::set_sandbox_tool(int tool) noexcept {
    if (rail_design_)
        rail_design_->sandbox.tool = std::clamp(tool, 0, 2);
}
int OverlayPanel::sandbox_gizmo_mode() const noexcept {
    return rail_design_ ? rail_design_->sandbox.gizmo.mode : -1;
}
int OverlayPanel::sandbox_gizmo_axis() const noexcept {
    return rail_design_ ? rail_design_->sandbox.gizmo.axis : -1;
}
double OverlayPanel::sandbox_gizmo_live(unsigned index) const noexcept {
    return rail_design_ && index < 7 ? rail_design_->sandbox.gizmo.live[index] : 0.0;
}
bool OverlayPanel::sandbox_fly_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.fly.active;
}
bool OverlayPanel::viewport_fly_hides_cursor() const noexcept {
    return rail_design_ && (rail_design_->sandbox.fly.active || rail_design_->sandbox.fly.pending);
}
int OverlayPanel::sandbox_fly_steps() const noexcept {
    return rail_design_ ? rail_design_->sandbox.fly.steps : 0;
}
double OverlayPanel::sandbox_fly_speed() const noexcept {
    return rail_design_ ? rail_design_->sandbox.fly.speed : 1.0;
}
double OverlayPanel::sandbox_fly_dolly_distance() const noexcept {
    return rail_design_ && rail_design_->sandbox.fly.dz_locked
               ? rail_design_->sandbox.fly.dz_distance
               : 0.0;
}
int OverlayPanel::sandbox_fly_dolly_steps() const noexcept {
    return rail_design_ ? rail_design_->sandbox.fly.dz_steps : 0;
}
bool OverlayPanel::sandbox_gizmo_trackball() const noexcept {
    return rail_design_ && rail_design_->sandbox.gizmo.active &&
           rail_design_->sandbox.gizmo.trackball;
}
bool OverlayPanel::sandbox_gizmo_surface() const noexcept {
    return rail_design_ && rail_design_->sandbox.gizmo.active &&
           rail_design_->sandbox.gizmo.surface_snap && rail_design_->sandbox.gizmo.surface_hit;
}
int OverlayPanel::sandbox_gizmo_surface_source() const noexcept {
    return sandbox_gizmo_surface() ? rail_design_->sandbox.gizmo.surface_source : -1;
}
unsigned OverlayPanel::sandbox_gizmo_mods() const noexcept {
    return rail_design_ && rail_design_->sandbox.gizmo.active ? rail_design_->sandbox.gizmo.mods
                                                              : 0u;
}
ImVec4 OverlayPanel::sandbox_modal_hud_rect() const noexcept {
    return rail_design_ ? rail_design_->sandbox.gizmo.hud_rect : ImVec4();
}
int OverlayPanel::sandbox_modal_hud_frame() const noexcept {
    return rail_design_ ? rail_design_->sandbox.gizmo.hud_frame : -1;
}
int OverlayPanel::sandbox_modal_guide_frame() const noexcept {
    return rail_design_ ? rail_design_->sandbox.gizmo.guide_frame : -1;
}
bool OverlayPanel::sandbox_rig_show_bone() const noexcept {
    return rail_design_ && rail_design_->sandbox.rig_show_bone;
}
ImVec4 OverlayPanel::sandbox_axis_tip(unsigned axis) const noexcept {
    if (!rail_design_ || axis >= 3)
        return {};
    const auto& sandbox = rail_design_->sandbox;
    return ImVec4(sandbox.axis_tips[axis].x, sandbox.axis_tips[axis].y, 0.0f,
                  (sandbox.axis_tips_shown >> axis) & 1u ? 1.0f : 0.0f);
}
int OverlayPanel::sandbox_ring_hover() const noexcept {
    return rail_design_ ? rail_design_->sandbox.ring_hover : -1;
}
bool OverlayPanel::sandbox_ring_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.ring.active;
}
ImVec4 OverlayPanel::sandbox_ring_angles() const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& ring = rail_design_->sandbox.ring;
    return ImVec4(ring.live[0], ring.live[1], ring.live[2], float(ring.ring));
}
bool OverlayPanel::sandbox_quick_group(unsigned group) const noexcept {
    return rail_design_ && group < 4 && rail_design_->sandbox.quick_open[group];
}
ImVec4 OverlayPanel::sandbox_clip_rect(unsigned which) const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& clips = rail_design_->sandbox.clips;
    return which == 0 ? clips.first_row_rect : which == 1 ? clips.first_star_rect : clips.list_rect;
}
unsigned OverlayPanel::sandbox_clip_visible() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.clips.visible.size()) : 0u;
}
bool OverlayPanel::sandbox_clip_favorite(std::uint32_t id) const noexcept {
    return rail_design_ && rail_design_->sandbox.clips.favorites.count(id) != 0;
}
int OverlayPanel::sandbox_clip_cursor() const noexcept {
    return rail_design_ ? rail_design_->sandbox.clips.cursor : -1;
}
ImVec4 OverlayPanel::sandbox_shadow_rect(unsigned which) const noexcept {
    if (!rail_design_ || which >= std::size(rail_design_->sandbox.shadow_rects))
        return {};
    return rail_design_->sandbox.shadow_rects[which];
}
ImVec4 OverlayPanel::sandbox_rig_rect(unsigned which) const noexcept {
    if (!rail_design_ || which >= std::size(rail_design_->sandbox.rig_rects))
        return {};
    return rail_design_->sandbox.rig_rects[which];
}
ImVec4 OverlayPanel::sandbox_key_rect(unsigned which) const noexcept {
    if (!rail_design_ || which >= std::size(rail_design_->sandbox.key_rects))
        return {};
    return rail_design_->sandbox.key_rects[which];
}
int OverlayPanel::sandbox_rig_page() const noexcept {
    return rail_design_ ? rail_design_->sandbox.rig_page : 0;
}
rig::ClothSettings OverlayPanel::sandbox_cloth_shown() const noexcept {
    return rail_design_ ? rail_design_->sandbox.cloth_edit.value : rig::ClothSettings{};
}
int OverlayPanel::sandbox_pose_section() const noexcept {
    return rail_design_ ? rail_design_->sandbox.pose_section : -1;
}
void OverlayPanel::set_sandbox_pose_section(int section) noexcept {
    if (rail_design_)
        rail_design_->sandbox.pose_section = section;
}
int OverlayPanel::sandbox_hand_side() const noexcept {
    return rail_design_ ? rail_design_->sandbox.hand_side : 0;
}
float OverlayPanel::anim_chain_blend() const noexcept {
    return rail_design_ ? rail_design_->sandbox.chain_blend : 0.0f;
}
int OverlayPanel::sandbox_ik_limb() const noexcept {
    return rail_design_ ? rail_design_->sandbox.ik_limb : -1;
}
ImVec2 OverlayPanel::sandbox_ik_hover() const noexcept {
    if (!rail_design_)
        return ImVec2(-1, -1);
    return ImVec2(float(rail_design_->sandbox.ik_hover), float(rail_design_->sandbox.ik_hover_axis));
}
bool OverlayPanel::sandbox_ik_drag_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.ik_drag.active;
}
ImVec4 OverlayPanel::sandbox_ik_live() const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& drag = rail_design_->sandbox.ik_drag;
    return ImVec4(drag.live[0], drag.live[1], drag.live[2], float(drag.limb));
}
rig::LimbIk OverlayPanel::sandbox_ik_shown() const noexcept {
    return rail_design_ ? rail_design_->sandbox.ik_edit.value : rig::LimbIk{};
}
int OverlayPanel::sandbox_detail_shown(unsigned detail) const noexcept {
    if (!rail_design_ || detail >= rig::kDetailCount)
        return 0;
    return rail_design_->sandbox.detail_edit.value[detail];
}
bool OverlayPanel::sandbox_clip_freezing() const noexcept {
    if (!rail_design_)
        return false;
    const auto& freeze = rail_design_->sandbox.clips.freeze;
    return freeze.waiting || freeze.streaming;
}
ImVec4 OverlayPanel::clip_popup_widget_rect(unsigned which) const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& p = rail_design_->sandbox.clip_popup;
    switch (which) {
    case 0: return p.rect;
    case 1: return p.title_rect;
    case 2: return p.close_rect;
    case 3: return p.list_rect;
    case 4: return p.first_row_rect;
    case 5: return p.first_star_rect;
    case 6: return p.canvas_rect;
    case 7: return p.search_rect;
    case 8: return p.resize_rect;
    case 9: return p.scope_rect[0];
    case 10: return p.scope_rect[1];
    case 11: return p.favorites_rect;
    default: break;
    }
    if (which >= 12 && which < 12 + unsigned(clip_browse::kCategoryFacets))
        return p.category_rect[which - 12];
    if (which >= 20 && which < 20 + unsigned(clip_browse::kBadgeFacets))
        return p.badge_rect[which - 20];
    if (which == 40)
        return p.chain_rect;  // + Chain
    if (which == 41)
        return p.preview_rect;  // the title bar's 3D Preview toggle
    if (which == 42)
        return p.deck_rect;  // the bottom playback and action deck
    return ImVec4();
}
bool OverlayPanel::clip_popup_preview_open() const noexcept {
    return rail_design_ && rail_design_->sandbox.clip_popup.preview_open;
}
unsigned OverlayPanel::clip_popup_visible() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.clip_popup.filtered.visible.size()) : 0u;
}
int OverlayPanel::clip_popup_badge_count(unsigned facet) const noexcept {
    return rail_design_ && facet < unsigned(clip_browse::kBadgeFacets)
               ? rail_design_->sandbox.clip_popup.filtered.badge_counts[facet]
               : 0;
}
int OverlayPanel::clip_popup_category_count(unsigned facet) const noexcept {
    return rail_design_ && facet < unsigned(clip_browse::kCategoryFacets)
               ? rail_design_->sandbox.clip_popup.filtered.category_counts[facet]
               : 0;
}
std::uint32_t OverlayPanel::clip_popup_focus() const noexcept {
    return rail_design_ ? rail_design_->sandbox.clip_popup.focus : 0u;
}
std::uint32_t OverlayPanel::clip_popup_selected() const noexcept {
    return rail_design_ ? rail_design_->sandbox.clip_popup.selected : 0u;
}
ImVec4 OverlayPanel::clip_popup_orbit() const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& p = rail_design_->sandbox.clip_popup;
    return ImVec4(p.orbit.yaw, p.orbit.pitch, p.orbit.zoom, float(p.gesture));
}
ImVec4 OverlayPanel::clip_popup_joint(unsigned kept) const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& p = rail_design_->sandbox.clip_popup.projected;
    if (kept >= p.x.size())
        return ImVec4(0, 0, 0, float(p.count));
    return ImVec4(p.x[kept], p.y[kept], p.visible[kept] ? 1.f : 0.f, float(p.count));
}
unsigned OverlayPanel::clip_popup_stick_bones() const noexcept {
    return rail_design_ ? unsigned(rail_design_->sandbox.clip_popup.stick.bones.size()) : 0u;
}
double OverlayPanel::clip_popup_clock() const noexcept {
    return rail_design_ ? rail_design_->sandbox.clip_popup.clock : 0.0;
}
void OverlayPanel::set_clip_popup_search(const char* text) noexcept {
    if (!rail_design_)
        return;
    auto& search = rail_design_->sandbox.clip_popup.search;
    std::snprintf(search, sizeof(search), "%s", text ? text : "");
}
void OverlayPanel::set_sandbox_clip_category(int category) noexcept {
    if (rail_design_)
        rail_design_->sandbox.clips.category = category;
}
bool OverlayPanel::sandbox_orbit_active() const noexcept {
    return rail_design_ && rail_design_->sandbox.orbit.active;
}
ImVec4 OverlayPanel::sandbox_orbit_pivot() const noexcept {
    if (!rail_design_)
        return ImVec4();
    const auto& orbit = rail_design_->sandbox.orbit;
    return ImVec4(float(orbit.pivot[0]), float(orbit.pivot[1]), float(orbit.pivot[2]),
                  orbit.pan ? 1.f : 0.f);
}

void OverlayPanel::update_viewport_orbit(const EditorSnapshot& state, bool over_chrome) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    auto& orbit = sandbox.orbit;
    auto& io = ImGui::GetIO();
    // Only the F8 editor drives the live paused manual camera this way.
    // Focus loss (Alt+Tab) ends the orbit like the right-mouse flight.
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
    // Middle-clicking inside the 3D scene always takes over from a lingering
    // text input (Dear ImGui only clears active inputs on left-click) and arms
    // a pending orbit so a 1-frame busy window or held saved camera never drops
    // the press.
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
            // Keep the held drag alive across a brief busy tick without a jump.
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
                    // Grab-pan at the pivot depth: the pivot keeps its place under
                    // the pointer and travels with the camera.
                    const SourceAxes axes = source_axes(pose[3], pose[4], pose[5]);
                    double depth = 0;
                    for (int axis = 0; axis < 3; ++axis)
                        depth += (orbit.pivot[axis] - pose[std::size_t(axis)]) *
                                 axes.forward[std::size_t(axis)];
                    const double units =
                        orbit_pan_units(depth, state.horizontal_fov, double(io.DisplaySize.x));
                    orbit_pan_vector(pose, dx, dy, units, step.pan);
                } else {
                    // Turntable: horizontal turns about world Z, vertical tilts,
                    // clamped at +/-82 degrees; Ctrl is fine. The view eases onto
                    // the pivot while it turns.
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
    // Wheel dolly along the orbit arm while something is selected (or the Rig
    // drawer is open), never over chrome or a popup, during a held Move
    // gesture (its depth push / pull) or a Library tile drag.
    if (camera_live && io.MouseWheel != 0.0f && !over_chrome && !gesture &&
        (sandbox.selected < scene_count || rail_rig_drawer_open())) {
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

// Right mouse held over the open viewport: temporary flight of the live
// paused camera, through the same orbit steps as the middle-mouse orbit (only
// the live manual pose moves: no saved camera, project state or Undo entry).
// Never over chrome (drawers, the dock, popups), during another gesture (a
// modal G / R / S cancels on the right click instead), while a text field
// or widget is active, or with another mouse button down. The press arms a
// pending flight, so a held non-manual camera hands over in place first.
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
        // Boundless look: motion from before the flight began is not a turn.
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
                // The selection's own pivot (a character's torso, a prop or
                // light) when something is selected.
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
            // The plain wheel sets the pace while flying (never dollies or
            // zooms a dock).
            fly.speed =
                std::clamp(fly.speed * std::pow(1.25, double(io.MouseWheel)), 0.1, 10.0);
        }
        io.MouseWheel = 0.0f;
    }
    if (state.busy) {
        // Keep the held flight across a brief busy tick without a jump.
        fly.last = io.MousePos;
        double stale_x = 0, stale_y = 0;
        editor_consume_boundless_look_delta(stale_x, stale_y);
        return;
    }
    const float scale = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    // Boundless RMB look: while the window thread holds the cursor parked,
    // the turn comes from raw mouse counts (no screen edge stops it); else
    // (no raw input, headless tests) from the pointer's on-screen motion.
    double dx = 0.0, dy = 0.0;
    if (!editor_consume_boundless_look_delta(dx, dy)) {
        dx = double(io.MousePos.x) - double(fly.last.x);
        dy = double(io.MousePos.y) - double(fly.last.y);
    }
    fly.last = io.MousePos;
    OrbitStep step{};
    CameraPose pose = state.pose;
    // Mouse look: turn about the camera itself.
    if ((dx != 0.0 || dy != 0.0) && std::isfinite(dx) && std::isfinite(dy)) {
        const double rate = kOrbitDegreesPerPixel * .75 / double(std::max(scale, .25f));
        step.has_pivot = true;
        for (int axis = 0; axis < 3; ++axis)
            step.pivot[axis] = pose[std::size_t(axis)];
        step.yaw = -dx * rate;
        step.pitch = dy * rate;
    }
    // W A S D in the camera's basis, E / Space up and Q / Ctrl down in world Z.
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
    if (sandbox.gizmo.active || sandbox.gizmo.override_active)
        scene_sandbox_runtime::clear_drag_override();
    sandbox.gizmo.active = false;
    sandbox.gizmo.modal = false;
    sandbox.gizmo.trackball = false;
    sandbox.gizmo.surface_snap = sandbox.gizmo.surface_hit = false;
    sandbox.gizmo.override_active = false;
    sandbox.gizmo.override_until = -1;
    sandbox.gizmo.override_seq = 0;
    sandbox.hover_axis = -1;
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
    sandbox.ik_drag.override_active = false;
    sandbox.ik_drag.override_until = -1;
    sandbox.ik_drag.override_seq = 0;
    sandbox.ik_hover = sandbox.ik_hover_axis = -1;
    auto& bone_modal = sandbox.bone_modal;
    if (bone_modal.active)
        bone_modal.kind == 0 ? scene_sandbox_runtime::clear_bone_drag_override()
                             : scene_sandbox_runtime::clear_ik_drag_override();
    if (bone_modal.pelvis_hold && !bone_modal.active)
        scene_sandbox_runtime::clear_ik_drag_override();
    bone_modal.active = false;
    bone_modal.pelvis_hold = false;
    // A surviving flight keeps its own center-screen Dolly Zoom probe.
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
    // The viewport is the second place a selection can change, and it keeps
    // running while the Scene drawer is shut: reconcile here as well so the
    // inspector opens on the engine's current object.
    sync_sandbox_selection(scene, scene_count, published, now);
    // The Scene drawer is the left-edge slide-out now, so the viewport stays
    // pickable whenever objects exist even while every drawer is closed: flying
    // in Native Camera then pressing F8 always lets you click a placed prop.
    const bool studio_mode = studio_layout_active(state) && !rail_picker_mode_;
    const bool scene_drawer_open = rail_scene_drawer_open();
    // Rig drawer: posing mode. The object gizmo steps aside for the bone
    // rings and dots, and every opening of the drawer shows the bones.
    const bool rig_mode =
        studio_mode ? studio_rig_mode() : rail_rig_drawer_open();
    if (rig_mode && !sandbox.rig_drawer_seen)
        sandbox.rig_show_bone = true;
    sandbox.rig_drawer_seen = rig_mode;
    clip_browser_frame(d);
    const bool scene_page = studio_mode || sandbox.page == 1 || sandbox.page == 2;
    auto& io = ImGui::GetIO();
    // The scene window covers the stage and is created before the rail, so the
    // rail, its drawers and the transport stay on top for input and pixels.
    // Drops and gizmos are refused geometrically over any of that chrome.
    const float scale = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    const float top = (studio_mode || rail_stage_layout()) ? 0.0f : 74 * scale;
    const float display_w = io.DisplaySize.x, display_h = io.DisplaySize.y;
    bool over_drawer = false;
    // Closed left-edge pills included: rail_drawer_rect(6) / (7) is the pill
    // until its drawer opens, then the full 0..w, y..y+h body.
    for (unsigned tab = 0; tab < kRailTabs; ++tab) {
        const ImVec4 rect = rail_drawer_rect(tab);
        if (rect.z - rect.x <= .5f || rect.w - rect.y <= .5f)
            continue;
        if (io.MousePos.x >= rect.x - 8 * scale && io.MousePos.x <= rect.z + 8 * scale &&
            io.MousePos.y >= rect.y - 8 * scale && io.MousePos.y <= rect.w + 8 * scale)
            over_drawer = true;
    }
    if (io.MousePos.y < top)
        over_drawer = true;
    // The camera-preview PiP window is chrome too: RMB over it aims the
    // preview camera, the wheel zooms it, and neither reaches the viewport.
    {
        const ImVec4 pip_rect = pip_window_rect();
        if (pip_rect.z > pip_rect.x && io.MousePos.x >= pip_rect.x - 4 * scale &&
            io.MousePos.x <= pip_rect.z + 4 * scale && io.MousePos.y >= pip_rect.y - 4 * scale &&
            io.MousePos.y <= pip_rect.w + 4 * scale)
            over_drawer = true;
        if (pip_interaction_active())
            over_drawer = true;
    }
    // The floating Browse clips popup is chrome too.
    {
        const ImVec4 popup = clip_popup_rect();
        if (popup.z > popup.x && io.MousePos.x >= popup.x - 4 * scale &&
            io.MousePos.x <= popup.z + 4 * scale && io.MousePos.y >= popup.y - 4 * scale &&
            io.MousePos.y <= popup.w + 4 * scale)
            over_drawer = true;
    }
    // The floating Browse FX popup is chrome too: scrolling its list must
    // never dolly or orbit the camera behind it.
    if (fx_browser_open()) {
        const ImVec4 popup = fx_browser_rect(0);
        if (popup.z > popup.x && io.MousePos.x >= popup.x - 4 * scale &&
            io.MousePos.x <= popup.z + 4 * scale && io.MousePos.y >= popup.y - 4 * scale &&
            io.MousePos.y <= popup.w + 4 * scale)
            over_drawer = true;
    }
    // Any open popup (the HSV colour picker, a dropdown list) overhangs its
    // drawer and is drawn on top of the stage. Without this a click or hover on
    // the popup would pick or drag the 3D object behind it.
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        over_drawer = true;
    // Bottom chrome: the centred transport keeps a tall guard, while the rest of
    // the bottom edge only loses 48 px, so corner objects stay clickable.
    // The guard is the dock's real height: 188 px, the curve view, or the
    // Anim dock (230 px by default, resizable up to 560 px).
    const ImVec4 transport = scene_transport_guard(state, io.DisplaySize, scale);
    const bool over_transport = io.MousePos.x >= transport.x && io.MousePos.x <= transport.z &&
                                io.MousePos.y >= transport.y && io.MousePos.y <= transport.w;
    if (over_transport || io.MousePos.y > display_h - 48 * scale)
        over_drawer = true;
    const bool in_scene = io.MousePos.x >= 0 && io.MousePos.x <= display_w &&
                          io.MousePos.y >= top && io.MousePos.y <= display_h && !over_drawer;
    // A held Library tile sees through every other UI panel (drawers, the
    // dock, the rail, the PiP): its surface hit, preview, reticle and drop
    // work behind them. Only the Library panel itself cancels the drag.
    const ImVec4 library = library_rect_;
    const bool over_library = library.z > library.x && library.w > library.y &&
                              io.MousePos.x >= library.x - 8 * scale &&
                              io.MousePos.x <= library.z + 8 * scale &&
                              io.MousePos.y >= library.y - 8 * scale &&
                              io.MousePos.y <= library.w + 8 * scale;
    const bool drag_scene = io.MousePos.x >= 0 && io.MousePos.x <= display_w &&
                            io.MousePos.y >= 0 && io.MousePos.y <= display_h && !over_library;

    // RMB-hold flight, then the F8 middle-mouse orbit, pan and wheel dolly:
    // any view, empty scene included.
    update_viewport_fly(state, !in_scene, cancel_requested);
    update_viewport_orbit(state, !in_scene);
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
            ImGui::SetNextWindowPos(ImVec2(display_w * 0.5f, top + 14.0f * scale),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.88f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * scale);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                ImVec2(12.0f * scale, 6.0f * scale));
            if (ImGui::Begin("##pilot-light-hud", nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings)) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(banner);
                ImGui::SameLine(0.0f, 10.0f * scale);
                if (ImGui::SmallButton("Exit Pilot"))
                    exit_clicked = true;
            }
            ImGui::End();
            ImGui::PopStyleVar(2);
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
    const bool allowed =
        state.ready && !state.playing && state.horizontal_fov > 1 && !rail_picker_mode_ &&
        !studio_modal_open &&
        (studio_mode ||
         (scene_drawer_open && scene_page) ||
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
    // Stage Collab: a Viewer never moves the stage (the room would refuse the
    // edit anyway). Every gesture start below is gated on it; this ends any
    // gesture already live when the role drops to Viewer mid-drag (a Host's
    // How-to workshop switch) without committing it (the pilot above ends
    // its light the same way).
    {
        const auto collab = editor_collab_snapshot();
        if (collab && collab->view_only()) {
            if (sandbox.gizmo.active || sandbox.gizmo.modal || sandbox.ring.active ||
                sandbox.ik_drag.active || sandbox.bone_modal.active || sandbox.drag_active ||
                sandbox.drop_to_surface_req || sandbox.drop_hide_active)
                abandon_sandbox_gestures(false);  // a Viewer may still fly
        }
    }
    if (cancel_requested) {
        abandon();
        cancel_anim_interaction();
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
        // A cancel also drops a drawer slider drag (the drawers draw after
        // this; a drawn slider still held re-marks itself this frame).
        clear_drawer_drags(sandbox);
    }
    // Camera Preview (the Anim Camera lane's Cam lock) without Guides is a
    // clean shot: no markers, gizmos, light helpers, bones or IK diamonds, and
    // any held gesture ends. The orbit above still runs (and unlocks it).
    if (!allowed || camera_preview_clean()) {
        // Camera navigation keeps its own gate (update_viewport_fly /
        // _orbit above): a clean Camera Preview is unlocked by the orbit,
        // and an empty or covered viewport still flies.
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
    // Held props: the gizmo works on their world pose and every value it
    // sends goes back into the bone's frame.
    const auto held_poses = editor_scene_rig_snapshot();
    // Move keys: an animated object's markers, light cone and gizmo sit where
    // the timeline shows it at the runtime's current time (a live gizmo drag
    // of it still wins through live_item below).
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
    // The seven values the editor stores for a gizmo pose of `uid`.
    const auto row_of = [&](std::uint32_t uid, const double world[7], double out[7]) {
        rig::BoneTransform frame{};
        if (!held_frame(scene, scene_count, held_poses.get(), uid, frame) ||
            !held_to_local(frame, world, out))
            std::copy(world, world + 7, out);
    };
    // The selected object's render pose follows the live gizmo values and, after
    // the release, the committed override pose until the publication reflects
    // it. Markers, axes and light helpers therefore share one pose and never
    // snap back during the handoff window. A held prop shows where its bone
    // carries it.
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

    // A modal transform's confirm / cancel click: picking ignores it.
    bool modal_click = false;
    // Gizmo drag: commit exactly once on release, while a live drag override
    // keeps the engine object under the cursor in real time. This runs before
    // the projection pass below so the marker, the axes and the light helper all
    // read the pose this frame actually produced.
    if (gizmo.active) {
        if (!gizmo.moved_3px &&
            std::hypot(io.MousePos.x - gizmo.base_mouse.x, io.MousePos.y - gizmo.base_mouse.y) >=
                3.0f)
            gizmo.moved_3px = true;
        const unsigned index = [&] {
            for (unsigned i = 0; i < scene_count; ++i)
                if (scene.items[i].uid == gizmo.uid)
                    return i;
            return unsigned(scene_sandbox::kMaxItems);
        }();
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
            // Left Alt surface snap: keep the object out of the one depth snapshot
            // for the frame or two it takes, so it never lands on itself.
            if (gizmo.surface_snap && weather_runtime::surface_snapshot_pending())
                row[2] -= 16384.0;
            const float position[3] = {float(row[0]), float(row[1]), float(row[2])};
            const float angles[3] = {float(row[3]), float(row[4]), float(row[5])};
            scene_sandbox_runtime::set_drag_override(gizmo.uid, position, angles,
                                                     float(row[6]));
            gizmo.override_active = true;
        };
        // Release / confirm: exactly one SceneSandboxTransform (one undo step).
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
        // Move from the gesture's own anchor pose. The published position
        // trails the drag, so using it here would re-derive the pixel -> world
        // rate whenever a modifier toggles and the object would drift in
        // perspective instead of moving 1:1. The wheel pushes / pulls the held
        // object along the camera ray, then re-anchors at the new depth so the
        // pointer keeps tracking from there with no jump or drift.
        const auto apply_move = [&](const scrub::Mods& mods) {
            // Alt snaps even while the persistent grid toggle is off.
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
        // The gesture's scrub keys: Ctrl is the fine 0.2x pace and Shift the
        // fast 2.5x pace in every mode. Moving, Left Alt (only the left key, so
        // Right Alt / AltGr keep the grid snap) lands the object on the surface;
        // Rotate and Scale keep either Alt as the snap.
        const auto surface_key = [&] {
            return gizmo.mode == 0 && ImGui::IsKeyDown(ImGuiKey_LeftAlt);
        };
        // Alt is read from the raw key state: the gesture claims Alt until its
        // release (so ImGui's menu layer never toggles), which would otherwise
        // hide it from io.KeyAlt on every later frame of the hold.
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
            // A distance fallback (source 2) is no surface: the plain move goes on.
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
            const bool rmb_clicked =
                ImGui::IsMouseClicked(ImGuiMouseButton_Right, ImGuiInputFlags_None, hit_id);
            const bool lmb_clicked =
                ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None, hit_id);
            const bool enter_pressed =
                ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, hit_id) ||
                ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, hit_id);
            ImGui::SetKeyOwner(ImGuiKey_MouseLeft, hit_id,
                               lmb_clicked ? ImGuiInputFlags_LockUntilRelease
                                           : ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_MouseRight, hit_id,
                               rmb_clicked ? ImGuiInputFlags_LockUntilRelease
                                           : ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_Enter, hit_id, ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, hit_id, ImGuiInputFlags_LockThisFrame);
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
                    // A scrub key restarts the anchor at the current pose.
                    gizmo.mods = mods.bits();
                    gizmo.base_mouse = io.MousePos;
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.live[axis];
                    gizmo.start_distance = distance;
                }
                if (gizmo.mode == 0) {
                    move_frame(mods);
                } else if (gizmo.mode == 1 && gizmo.trackball) {
                    // Trackball: horizontal travel turns about the view's up,
                    // vertical about its right, composed as quaternions.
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
                    // Turn with the pointer around the object's projected
                    // centre; the travel is unwrapped frame to frame so it can
                    // pass a full turn. Right at the centre the angle is noise.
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
                    // A world axis aimed at the camera turns counter-clockwise
                    // on screen for a positive angle: follow the pointer.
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
            // The scrub keys are live (Ctrl fine 0.2x, Shift fast 2.5x, Alt snap):
            // any change mid-drag restarts the gesture anchor at the current pose
            // so there is never a jump. Moving, Left Alt snaps to the surface.
            const scrub::Mods mods = gesture_mods();
            // Claim a snapping Alt until its release so it never toggles ImGui's menu layer.
            if (mods.snap || surface_key())
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-gizmo-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != gizmo.mods) {
                gizmo.mods = mods.bits();
                gizmo.base_mouse = io.MousePos;
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.base[axis] = gizmo.live[axis];
            }
            // Alt snaps even while the persistent angle toggle is off.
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
        const ss::Item* target = nullptr;
        for (unsigned index = 0; index < scene_count; ++index)
            if (scene.items[index].uid == gizmo.uid)
                target = &scene.items[index];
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

    // Rotate-ring drag on the picked bone: the runtime re-solves the character
    // with the live angles every frame (mesh, held weapons and shadow follow);
    // exactly one SceneSandboxRigBone commits on release, Esc restores the
    // pre-drag angles and sends nothing.
    auto& ring = sandbox.ring;
    const auto rig_poses = editor_scene_rig_snapshot();
    if (ring.active) {
        if (!ring.moved_3px &&
            std::hypot(io.MousePos.x - ring.base_mouse.x, io.MousePos.y - ring.base_mouse.y) >=
                3.0f)
            ring.moved_3px = true;
        unsigned index = unsigned(scene_sandbox::kMaxItems);
        for (unsigned i = 0; i < scene_count; ++i)
            if (scene.items[i].uid == ring.uid)
                index = i;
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
        // Bind previews the rest rig: a ring drag would edit a pose nobody
        // sees, so switching to Bind mid-drag cancels it.
        const auto ring_info = scene_sandbox_runtime::rig_info(ring.uid);
        const bool ring_bind = ring_info && ring_info->preset == rig::Preset::Bind;
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) || index >= scene_count ||
            ring_bind) {
            cancel();
        } else if (ImGui::IsMouseDown(0)) {
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
            // Claim a snapping Alt until its release so it never toggles ImGui's menu layer.
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-ring-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != ring.mods) {
                // Fold the turn so far into the base: a modifier never jumps.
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
            CameraPose pose{};
            pose[0] = double(ring.key);
            for (int axis = 0; axis < 3; ++axis)
                pose[std::size_t(axis) + 1] = double(ring.live[axis]);
            if (changed && d.send(EditorAction::SceneSandboxRigBone, double(index), &pose)) {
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
        // The angles the drawer shows: with Anim pose keys that is the keyed
        // pose at the Anim clock, masked by an in-flight Reset.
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

    // Limb IK diamond drag: the runtime re-solves the character with the live
    // target every frame; exactly one SceneSandboxRigIk commits on release
    // (one undo step), Esc puts the target back and sends nothing.
    auto& ik_drag = sandbox.ik_drag;
    const auto clear_ik_drag = [&] {
        scene_sandbox_runtime::clear_ik_drag_override();
        ik_drag.active = false;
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
        unsigned index = unsigned(scene_sandbox::kMaxItems);
        for (unsigned i = 0; i < scene_count; ++i)
            if (scene.items[i].uid == ik_drag.uid)
                index = i;
        const auto info = scene_sandbox_runtime::rig_info(ik_drag.uid);
        const auto limb = std::size_t(std::clamp(ik_drag.limb, 0, int(rig::kLimbCount) - 1));
        // A clip that starts playing and owns the legs mid-drag makes a leg
        // target dead: the drag cancels like Esc.
        const bool leg_drag =
            ik_drag.limb == int(rig::Limb::LegL) || ik_drag.limb == int(rig::Limb::LegR);
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) || index >= scene_count ||
            !info || info->preset == rig::Preset::Bind || (leg_drag && info->clip_driving_legs)) {
            clear_ik_drag();
            for (int axis = 0; axis < 3; ++axis)
                ik_drag.live[axis] = ik_drag.start[axis];
        } else if (ImGui::IsMouseDown(0)) {
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt);
            // Claim a snapping Alt until its release so it never toggles ImGui's menu layer.
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-ik-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            if (mods.bits() != ik_drag.mods) {
                // Re-anchor at the current target: a modifier never jumps.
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
                    // An axis drag moves along that axis only.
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
                    scene_sandbox_runtime::set_ik_drag_override(ik_drag.uid, rig::Limb(limb),
                                                                ik_drag.live, ik_drag.roll);
                    ik_drag.override_active = true;
                }
            }
        } else {
            // The commit is quantized as the wire carries it, so the drawer,
            // the held override and the published value all match.
            for (int axis = 0; axis < 3; ++axis)
                ik_drag.live[axis] = rig::quantize_ik_target(ik_drag.live[axis]);
            bool changed = false;
            for (int axis = 0; axis < 3; ++axis)
                changed |= std::abs(ik_drag.live[axis] - ik_drag.start[axis]) > 1e-3f;
            CameraPose pose{};
            pose[0] = double(limb);
            for (int axis = 0; axis < 3; ++axis)
                pose[std::size_t(axis) + 1] = double(ik_drag.live[axis]);
            pose[4] = double(rig::quantize_ik_roll(ik_drag.roll));
            pose[5] = 1.0;
            pose[6] = 0.0;
            if (changed && d.send(EditorAction::SceneSandboxRigIk, double(index), &pose)) {
                // The drawer shows the commit at once; the override holds the
                // live target until DLYRIG01 reflects it (bounded to .35 s).
                auto& edit = sandbox.ik_edit;
                if (edit.uid == ik_drag.uid) {
                    auto& shown = edit.value.limbs[limb];
                    shown.enabled = true;
                    for (int axis = 0; axis < 3; ++axis)
                        shown.target[axis] = ik_drag.live[axis];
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
    if (!ik_drag.active && ik_drag.override_active) {
        rig::Pose keyed_pose;
        const rig::Pose* pose =
            rig_shown_pose(sandbox, ik_drag.uid, rig_poses.get(), now, keyed_pose);
        const std::size_t limb = std::size_t(std::clamp(ik_drag.limb, 0, int(rig::kLimbCount) - 1));
        bool reflected = pose && pose->ik.limbs[limb].enabled;
        for (int axis = 0; axis < 3 && reflected; ++axis)
            reflected = std::abs(pose->ik.limbs[limb].target[axis] - ik_drag.live[axis]) < .01f;
        const bool superseded = rig_poses && rig_poses->sequence != ik_drag.override_seq;
        if (reflected || superseded || now > ik_drag.override_until)
            clear_ik_drag();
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

    // A pending tile drag: draw the reticle and resolve the drop on release.
    // A gesture that ended elsewhere (the drawer, a cancel) leaves no preview.
    if (!sandbox.drag_active) {
        end_drag_preview(sandbox, false);
        // A Left Alt surface-snapped move keeps its own snapshot.
        if (!(sandbox.gizmo.active && sandbox.gizmo.surface_snap))
            weather_runtime::clear_surface_snapshot();
    }
    bool drop_ready = false;
    bool drop_handoff = false;
    Vec3 drop_point{};
    if (sandbox.drag_active) {
        // Esc, a right click (pressed or held) or a lost button cancels the
        // held tile cleanly: nothing is placed.
        if (cancel_requested || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
            ImGui::IsMouseClicked(1) || ImGui::IsMouseDown(1) ||
            (!ImGui::IsMouseDown(0) && !ImGui::IsMouseReleased(0))) {
            end_drag_preview(sandbox, false);
            sandbox.drag_active = false;
            sandbox.drag_distance_override = false;
            weather_runtime::clear_surface_probe();
            weather_runtime::clear_surface_snapshot();
        } else {
            // Surface placement: take the one drag-start depth snapshot now,
            // while the pointer may still be over the drawer and before any 3D
            // preview exists, so the preview can never end up in it.
            if (sandbox.ground && !sandbox.drag_distance_override)
                weather_runtime::begin_surface_snapshot(view.pose.data());
            // R turns the held object 15 degrees left, Shift+R right (Q / E
            // too); the drop carries the yaw.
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
            // The wheel sets the depth wherever the held tile sees through
            // (the viewport and every non-Library panel: drawers, the dock,
            // the rail, the PiP); the panel under it never scrolls meanwhile.
            // Over the Library itself it does nothing (the wheel is still
            // consumed below).
            if (drag_scene && io.MouseWheel != 0.0f) {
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
            // The tile drag never asks for the per-frame live depth probe: the
            // snapshot answers every frame on the CPU, with no GPU copy.
            weather_runtime::clear_surface_probe();
            // Hold the preview back for the one or two frames the snapshot
            // copy takes: a preview on screen then would be in the snapshot.
            const bool snapshot_wait = sandbox.ground && !sandbox.drag_distance_override &&
                                       weather_runtime::surface_snapshot_pending();
            // The live 3D preview follows the drop point while it resolves in
            // the world; off the world (over the drawer, no hit) it goes away.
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
                if (drop_ready) {
                    CameraPose pose{};
                    pose[0] = drop_point[0];
                    pose[1] = drop_point[1];
                    pose[2] = drop_point[2];
                    // Yaw in pose[4] (the editor's angles order); 0 keeps
                    // the three-coordinate drop of earlier builds.
                    pose[4] = double(sandbox.drag_yaw);
                    if (d.send(sandbox.drag_kind ? EditorAction::SceneSandboxPlaceLight
                                                 : EditorAction::SceneSandboxPlaceProp,
                               double(sandbox.drag_id), &pose))
                        drop_handoff = sandbox.drag_kind == 0;
                }
                // The placed row takes over from the held preview with no gap.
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

    // Editor-only light helpers: staging guides for cone, beam and radius.
    // Drawn before the markers so the object handles stay legible on top.
    for (unsigned index = 0; index < scene_count; ++index) {
        const auto& item = scene.items[index];
        if (item.is_light)
            draw_light_helper(dl, view, live_item(item), index == sandbox.selected, scale);
        else if (item.plume())
            draw_plume_helper(dl, view, live_item(item), index == sandbox.selected, scale);
        else if (item.fog_volume())
            draw_fog_volume_helper(dl, view, live_item(item), index == sandbox.selected, scale);
    }
    // A held Fog Volume tile stages its oriented box guide at the drop point.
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
    // A held Plume tile stages its guide at the drop point with the plume
    // defaults (dolly/object_model.py PLUME_*), jetting straight up.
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
    // A held light tile stages its footprint live at the drop point, with the
    // defaults a drop places (dolly/object_model.py) and the held yaw.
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

    // Bone dots: the selected character's control bones for the Rig drawer's
    // region ("All": the main joints), capped so facial and cloth helpers
    // never flood the stage. Dim dots, a bright accent ring on the picked bone
    // joined to its parent, a hover ring and a name pill. They read the last
    // solved palette, so they follow every pose, a live ring drag included.
    // Shown while Show bones is on (the Rig drawer turns it on); otherwise the
    // viewport picks objects exactly as before.
    std::shared_ptr<const scene_sandbox_runtime::RigInfo> rig_live;
    std::vector<rig::ScreenDot> bone_dots;
    struct RigShapeSegment {
        ImVec2 a{}, b{};
    };
    struct RigShapeControl {
        int bone = -1;
        int priority = 0; // tie-breaker within 1 px only
        bool compact = false; // closed compact loop eligible for fallback interior pick
        std::vector<RigShapeSegment> segs;
        std::vector<ImVec2> poly; // full closed screen loop when every vertex projected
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
    // Bind previews the raw rest rig: no bone dots, shape controls, rotate
    // rings or IK diamonds to grab (Posed brings them back).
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
        // Blender Rigify-style 3D Shape Rigs: color-coded world-space wireframe
        // control shapes oriented by each bone's posed body_frame, sized from the
        // hero's own skeleton proportions, and clipped per-segment.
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
            // Measure skeleton proportions once from world bone positions (already
            // include object root_scale, so no extra root_scale multiply).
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
            // Uniform character-center scaling when constant screen-space is on,
            // so head/torso/feet keep coherent proportions at any zoom.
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
                // Record the full projected polygon when all vertices are on-screen
                // for compact closed shapes so fallback interior picks can check area.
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
                // Keep the selected bone's shape quiet while its rotate rings own the joint.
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
        // Faint sticks from each dot to its nearest shown ancestor read the
        // skeleton without competing with the scene; fade sticks only on bones
        // that actually projected a 3D control shape.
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
                continue; // clean 3D shape replaces the small dot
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
        // While the Unified Studio Stage Bone Picker popover is open, draw a
        // cyan halo ring and joint name tag on the hovered (or active) bone.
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

    // The bone a modal G / R reaches: the picked bone of the selected
    // character, in the Rig drawer (bones shown or not) or, with the drawer
    // shut, after a viewport click picked it. Otherwise the keys keep
    // transforming the whole object.
    auto bone_info = rig_live;
    int bone_index = rig_picked;
    if (!bone_info && rig_mode && sandbox.rig_bone_key && sandbox.selected < scene_count &&
        scene.items[sandbox.selected].rig()) {
        bone_info = scene_sandbox_runtime::rig_info(scene.items[sandbox.selected].uid);
        if (bone_info && bone_info->preset == rig::Preset::Bind)
            bone_info = nullptr;  // Bind: no modal bone G / R on the rest rig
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
    // The rings of `bone` at `angles` (the modal rotate's axes and facing).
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
        unsigned index = unsigned(scene_sandbox::kMaxItems);
        for (unsigned i = 0; i < scene_count; ++i)
            if (scene.items[i].uid == bm.uid)
                index = i;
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
        // A clip that starts playing and owns the legs mid-move makes a leg
        // target (or a pelvis the leg pins alone hold) dead: cancel like Esc.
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
            // Ctrl fine, Shift fast, Alt snap (as every viewport gesture); a
            // change folds the travel so far into the base, so nothing jumps.
            const bool alt = ImGui::GetKeyData(ImGuiMod_Alt)->Down;
            const scrub::Mods mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, alt);
            if (mods.snap)
                ImGui::SetKeyOwner(ImGuiMod_Alt, ImGui::GetID("##sandbox-bone-modal-snap"),
                                   ImGuiInputFlags_LockUntilRelease);
            const bool rmb_clicked =
                ImGui::IsMouseClicked(ImGuiMouseButton_Right, ImGuiInputFlags_None, hit_id);
            const bool lmb_clicked =
                ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None, hit_id);
            const bool enter_pressed =
                ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, hit_id) ||
                ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, hit_id);
            ImGui::SetKeyOwner(ImGuiKey_MouseLeft, hit_id,
                               lmb_clicked ? ImGuiInputFlags_LockUntilRelease
                                           : ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_MouseRight, hit_id,
                               rmb_clicked ? ImGuiInputFlags_LockUntilRelease
                                           : ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_Enter, hit_id, ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, hit_id, ImGuiInputFlags_LockThisFrame);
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
                        // The pelvis height: up and down along the model's +Z.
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

    // Markers, the selected object's clickable axis gizmo and its centre
    // handle. The X / Y / Z arrows always move along their axis, whatever the
    // drawer tool; the centre handle runs the tool (free Move, yaw Rotate,
    // uniform Scale). In the Rig drawer the object gizmo steps aside: the
    // character's marker stays, but the bone rings and dots own the pointer.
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
            // Combined All gizmo (sandbox.tool == 3, hotkey T): draw 3 subtle projected
            // rotation rings around the object origin alongside the 3 move/scale axes.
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
                // The centre handle owns its core; every axis starts at the
                // same screen point, so testing segments inside it would always pick X.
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
            // Crisp Kara object marker: a subtle outer circle plus the inner
            // diamond, brightened while the pointer is over it.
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
    // The selected marker's 13 px core is a gizmo handle in every tool, so a
    // bone dot never steals hover or click from it.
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
    };
    std::array<IkHandle, rig::kLimbCount> ik_handles{};
    std::shared_ptr<const scene_sandbox_runtime::RigInfo> ik_info;
    int ik_hover = -1, ik_hover_axis = -1;
    if ((rig_mode || sandbox.rig_show_bone) && sandbox.selected < scene_count &&
        scene.items[sandbox.selected].rig()) {
        const ss::Item& owner = scene.items[sandbox.selected];
        ik_info = rig_live ? rig_live : scene_sandbox_runtime::rig_info(owner.uid);
        if (ik_info && ik_info->preset == rig::Preset::Bind)
            ik_info = nullptr;  // Bind: no IK diamonds on the rest rig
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
                const bool held = !modal_held && dragging_owner && ik_drag.limb == int(limb);
                // A playing clip owns the legs: their IK is bypassed, so no
                // dead leg diamond is drawn or catches a click.
                const bool leg = limb == std::size_t(rig::Limb::LegL) ||
                                 limb == std::size_t(rig::Limb::LegR);
                if (leg && ik_info->clip_driving_legs)
                    continue;
                if (!(ik_info->ik_mask & (1u << limb)) ||
                    (!ik.limbs[limb].enabled && !held && !modal_held))
                    continue;
                const float* target = modal_held ? bm.live
                                      : held     ? ik_drag.live
                                                 : ik.limbs[limb].target;
                IkHandle& handle = ik_handles[limb];
                const Vec3 world = ik_to_world(*ik_info, target);
                handle.visible = project_world(view, world, handle.at);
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
            if (in_scene && !sandbox.busy() && hover_axis < 0 && !hover_center &&
                !marker_handle) {
                // The selected diamond's arms first (outside its core),
                // then the nearest diamond within its scaled hit radius.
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
            }
        }
    }
    sandbox.ik_hover = ik_hover;
    sandbox.ik_hover_axis = ik_hover_axis;
    // Rotate rings: the object gizmo keeps its hover, a Limb IK diamond, then a ring beats the
    // dots. Pitch coral, Yaw mint, Roll accent; dimmed at rest, bright under
    // the pointer or while dragged (the other two fade back).
    int hover_ring = -1;
    if (rings_ok) {
        if (in_scene && !sandbox.busy() && hover_axis < 0 && !hover_center && !marker_handle &&
            ik_hover < 0)
            hover_ring = rig::pick_ring(ring_shape, io.MousePos.x, io.MousePos.y,
                                        rig::kRingHitPx * scale);
        const ImVec4 colours[3]{t::Rgb(ui::rail::DANGER), t::curve_y, t::curve_x};
        const int dragged = ring.active ? ring.ring : -1;
        // Two passes: the quiet rings first, the hot one on top.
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
            // A quiet spoke from the bone to the pointer reads the turn.
            dl->AddLine(ImVec2(ring_shape.centre[0], ring_shape.centre[1]), io.MousePos,
                        tint(colours[std::clamp(ring.ring, 0, 2)], 0.55f), 1.0f * scale);
        }
    }
    sandbox.ring_hover = hover_ring;
    // Unified distance-first picker for both hover and click: dots score by
    // distance to center, shape outlines by distance to nearest segment, and
    // compact closed interiors only as a fallback when nothing else is in range.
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
                // Exclude the selected bone's shape while its rotate rings own the joint.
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
    if (rig_live && in_scene && !sandbox.busy() && hover_axis < 0 && !hover_center &&
        !marker_handle && hover_ring < 0 && ik_hover < 0)
        hover_bone = pick_rig_control(io.MousePos.x, io.MousePos.y);
    sandbox.rig_hover_bone = hover_bone;
    // Draw the Limb IK diamonds over the rings and dots.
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
    }
    // Subtle axis label only while the handle is hovered or dragged; it never
    // adds floating text to an idle viewport.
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
    // Kara hover name pill for the object under the pointer (its own handle or
    // an axis keeps the stage clean instead). A hovered ring shows its angle.
    if (ik_hover >= 0) {
        const IkHandle& handle = ik_handles[std::size_t(ik_hover)];
        char label[48];
        if (ik_hover_axis >= 0)
            std::snprintf(label, sizeof(label), "%s \xC2\xB7 %s", rig::kLimbLabels[ik_hover],
                          ik_hover_axis == 0 ? "X" : ik_hover_axis == 1 ? "Y" : "Z");
        else
            std::snprintf(label, sizeof(label), "%s", rig::kLimbLabels[ik_hover]);
        name_pill(dl, ImVec2(handle.at.x, handle.at.y + 12 * scale), label, io.DisplaySize, scale);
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

    // Clear grab/hand cursor feedback over 3D viewport interactions.
    if (sandbox.drag_active || sandbox.gizmo.active || ring.active || ik_drag.active)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    else if (in_scene && !sandbox.busy() &&
             (hover_ring >= 0 || ik_hover >= 0 || hover_axis >= 0 || hover_center ||
              hover_bone >= 0 || hover_object >= 0))
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    // Mouse picking: the selected object's axis/centre handle wins over its
    // marker; another marker click selects it. Empty space is left alone so a
    // drag never accidentally re-places an object.
    if (in_scene && ImGui::IsMouseClicked(0) && !modal_click && ik_hover >= 0 && ik_info &&
        !sandbox.busy() && may_move(sandbox.selected)) {
        // Grab a Limb IK diamond (or one of its arms): select the limb, open
        // its section and drag the target from where it is shown now.
        sandbox_pointer_consumed_ = true;
        const ss::Item& owner = scene.items[sandbox.selected];
        const std::size_t limb = std::size_t(ik_hover);
        rig::Pose keyed_pose;
        const rig::Pose* pose =
            rig_shown_pose(sandbox, owner.uid, rig_poses.get(), now, keyed_pose);
        const rig::LimbTarget shown = ik_shown(sandbox, owner.uid, pose, now).limbs[limb];
        float base[3]{shown.target[0], shown.target[1], shown.target[2]};
        float roll = shown.roll;
        if (ik_drag.override_active && ik_drag.uid == owner.uid && ik_drag.limb == int(limb)) {
            for (int axis = 0; axis < 3; ++axis)
                base[axis] = ik_drag.live[axis];
            roll = ik_drag.roll;
        } else if (ik_drag.override_active) {
            scene_sandbox_runtime::clear_ik_drag_override();
        }
        sandbox.ik_limb = int(limb);
        sandbox.pose_section = 5;  // Limb IK opens on its own
        ik_drag.active = true;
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
    } else if (in_scene && ImGui::IsMouseClicked(0) && !modal_click && !sandbox.drag_active &&
               !sandbox.gizmo.active && !ring.active && !ik_drag.active) {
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
        // The selected object's own handles come first: a neighbour's 28 px
        // marker pick never suppresses its arrows or centre.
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
            // Pick the bone: if the Stage Bone Picker popover is open, route the
            // 3D viewport click directly into the active picker workflow; otherwise
            // select it for the Rig Pose sliders.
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
                sandbox.pose_section = 4;  // Selected bone opens on its own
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
            auto& gizmo = sandbox.gizmo;
            // A second gesture on the object that still holds its post-release
            // override starts from that pose: the published row has not caught
            // up yet, so seeding from it would jump the object backwards.
            const bool same_override = gizmo.override_active && gizmo.uid == item.uid;
            if (gizmo.override_active && !same_override)
                clear_sandbox_override();
            gizmo.active = true;
            gizmo.moved_3px = false;
            gizmo.modal = false;
            gizmo.mode = axis_hit >= 0 ? 0 : (sandbox.tool == 3 ? 0 : sandbox.tool);
            gizmo.axis = axis_hit;
            gizmo.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
            gizmo.uid = item.uid;
            gizmo.base_mouse = io.MousePos;
            if (same_override) {
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.base[axis] = gizmo.override_pose[axis];
            } else {
                world_of(item, gizmo.base);
            }
            for (int axis = 0; axis < 7; ++axis)
                gizmo.live[axis] = gizmo.base[axis];
            for (int axis = 0; axis < 7; ++axis)
                gizmo.start[axis] = gizmo.base[axis];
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
                // The viewport selects optimistically; no publication sequence
                // pins this click, so a lagging block cannot undo it until the
                // guard expires.
                sandbox.select_pending_seq = 0;
                sandbox.select_pending_until = now + 1;
                sandbox.mirror_uid = scene.items[index].uid;
                d.send(EditorAction::SceneSandboxSelect, index);
            } else if (ImGui::IsMouseDoubleClicked(0)) {
                // Kara 12-18: double-clicking a 3D object opens the Scene Inspector drawer.
                if (studio_layout_active(state)) {
                    studio_outliner_open_ = true;
                } else {
                    open_rail_tab(kRailTabScene, true);
                }
            } else if (object_gizmo && may_move(index)) {
                const auto& item = scene.items[index];
                auto& gizmo = sandbox.gizmo;
                const bool same_override = gizmo.override_active && gizmo.uid == item.uid;
                if (gizmo.override_active && !same_override)
                    clear_sandbox_override();
                gizmo.active = true;
                gizmo.moved_3px = false;
                gizmo.modal = false;
                gizmo.mode = sandbox.tool == 3 ? 0 : sandbox.tool;
                gizmo.axis = -1;
                gizmo.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
                gizmo.uid = item.uid;
                gizmo.base_mouse = io.MousePos;
                if (same_override) {
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.override_pose[axis];
                } else {
                    world_of(item, gizmo.base);
                }
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.live[axis] = gizmo.base[axis];
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.start[axis] = gizmo.base[axis];
            }
        }
    }

    // Blender-style modal transforms: the Scene Move / Rotate / Scale chords
    // (G / R / S by default) start a transform of the selected object with
    // no button held. Only over the stage, with no text field, popup or other
    // gesture live, while the panel owns input. A light has no scale, so its
    // Scale chord is ignored. The flag below tells the key dispatcher these
    // chords are the viewport's (so R starts Rotate instead of Level view).
    {
        const bool input_ready =
            sandbox.selected < scene_count && in_scene && !modal_click &&
            !ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1) && !ImGui::IsMouseDown(2) &&
            !io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            !sandbox.busy() && !sandbox.orbit.active && !ImGui::IsAnyItemActive() &&
            state.owner == EditorOwner::Panel && !state.busy && anim_.drag == 0 &&
            anim_.pan_button < 0 && anim_.bar_drag == 0 && !anim_.vbar_drag;
        // A picked bone owns G / R (Blender-style bone transforms); in the
        // Rig drawer with no bone picked they move the whole character.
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
        // A live bone modal keeps X / Y / Z and G / R (never Level view).
        if (sandbox.bone_modal.active)
            active_mask |= kAxisMask | kMoveRotateMask;
        if (sandbox.gizmo.active && sandbox.gizmo.modal && sandbox.gizmo.mode != 2)
            active_mask |= kAxisMask;
        // Modal Rotate: R again toggles the trackball (never Level view).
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
                // The modal's live override replaces any ring hold.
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
                    // No frame on screen: turn about the character's own axes.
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
                    // The playing clip owns the legs: a leg IK drag would be
                    // wiped out on the next solve.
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
                    // Head, spine, neck, fingers: Move would tear the bone off
                    // the mesh. Point to Rotate instead, calmly.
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
                const bool same_override = gizmo.override_active && gizmo.uid == item.uid;
                if (gizmo.override_active && !same_override)
                    clear_sandbox_override();
                // The drawer tool stays: the arrows move along their axis and
                // the centre runs the drawer's tool after the modal ends.
                gizmo.active = true;
                gizmo.modal = true;
                gizmo.mode = mode;
                gizmo.axis = -1;
                gizmo.trackball = false;
                gizmo.surface_snap = gizmo.surface_hit = false;
                gizmo.mods = scrub::FromKeys(io.KeyCtrl, io.KeyShift, io.KeyAlt).bits();
                gizmo.uid = item.uid;
                gizmo.base_mouse = gizmo.start_mouse = io.MousePos;
                if (same_override) {
                    for (int axis = 0; axis < 7; ++axis)
                        gizmo.base[axis] = gizmo.override_pose[axis];
                } else {
                    world_of(item, gizmo.base);
                }
                for (int axis = 0; axis < 7; ++axis)
                    gizmo.live[axis] = gizmo.start[axis] = gizmo.base[axis];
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

    // Safe viewport hotkeys, only while Objects and lights is the live page, no
    // text field or popup owns the keyboard and Flight is inactive.
    if (state.paused && !state.busy && !sandbox.busy() && !sandbox.fly.pending &&
        state.owner != EditorOwner::Flight && !ImGui::IsMouseDown(1) && !io.WantTextInput &&
        !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        const bool has_selected = sandbox.selected < scene_count;
        const unsigned selected = sandbox.selected;
        // The Anim dock and Curves tab own Delete whenever active so pressing
        // Delete on a curve/speed key never deletes the selected Scene object.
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
        // An unmodified key the viewport claims (End: Drop to ground).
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
            for (unsigned i = 0; i < scene_count; ++i)
                if (scene.items[i].uid == scene_clipboard_uid_) {
                    d.send(EditorAction::SceneSandboxDuplicate, i);
                    break;
                }
        } else if (has_selected && may_move(selected) && !curves_owns_keys && !anim_owns_keys &&
                   !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                   ImGui::IsKeyPressed(ImGuiKey_Delete, ImGuiInputFlags_None, vp_keys_owner)) {
            ImGui::SetKeyOwner(ImGuiKey_Delete, vp_keys_owner, ImGuiInputFlags_LockUntilRelease);
            if (d.send(EditorAction::SceneSandboxDelete, selected)) {
                clear_sandbox_override();
                sandbox.selected = ~0u;
                sandbox.select_pending = true;
                // The row disappears only when the deletion's publication lands:
                // pin the guard to this sequence so it ends exactly then.
                sandbox.select_pending_seq = scene.sequence;
                sandbox.select_pending_until = now + 1;
            }
        } else if (state.stage && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                   ImGui::IsKeyPressed(ImGuiKey_T, false)) {
            sandbox.tool = 3; // Combined Move + Rotate + Scale ("All") gizmo
        } else if (has_selected && ImGui::IsKeyPressed(ImGuiKey_F) && !io.KeyCtrl && !io.KeyAlt &&
                   !io.KeyShift) {
            const Vec3& w = walked[selected];
            if (w[0] != 0.0 || w[1] != 0.0 || w[2] != 0.0) {
                CameraPose p{};
                p[0] = w[0];
                p[1] = w[1];
                p[2] = w[2];
                d.send(EditorAction::SceneSandboxFocusCamera, selected, &p);
            } else {
                d.send(EditorAction::SceneSandboxFocusCamera, selected);
            }
        } else if (has_selected && collab_can_edit &&
                   (sandbox.drop_to_surface_req || scene_chord_pressed(SceneKey::Drop, false) ||
                    (timeline_mode() != 3 && plain_key(ImGuiKey_End)))) {
            // Drop to ground (Shift+D, End when Anim dock is closed, or the
            // Transform inspector's button): try the baked map floor height
            // first, probed from a little above the object so one sunk into
            // the floor comes back up; on maps without a loaded weather grid
            // (e.g. dl_hideout), take a one-shot live depth snapshot and scan
            // straight down beneath each selected object to find the real
            // surface. No floor found: nothing moves (never a jump to z = 0).
            // One SceneSandboxTransform per object.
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
            // A lone object would occlude the floor right under it in its own
            // depth snapshot (the scan would land it on its own top), so keep
            // it out of view via a dedicated drop_hide_active override (without
            // poisoning gizmo.override_pose) while the snapshot settles.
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
                    // Bone-attached children use local offsets relative to their parent;
                    // never teleport them with raw world coordinates.
                    rig::BoneTransform held_frame{};
                    if (sandbox_held_frame(scene, scene_count, rig_poses.get(), item.uid,
                                           held_frame))
                        continue;
                    double pose[7]{};
                    world_of(item, pose);
                    float hit_z = float(pose[2]);
                    bool found = weather_runtime::ground_height_at(
                        float(pose[0]), float(pose[1]), float(pose[2]) + kDropProbeLift, hit_z);
                    // Only a snapshot of this very view answers the scan.
                    if (!found && weather_runtime::surface_snapshot_matches(view.pose.data())) {
                        // Project probes downward from the object into the live depth snapshot
                        // to find the closest floor/surface directly below (x, y).
                        // For multi-select (where objects aren't individually hidden), start
                        // slightly below the object's origin to avoid hitting its own mesh.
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
                        CameraPose p{};
                        p[0] = pose[0];
                        p[1] = pose[1];
                        p[2] = double(hit_z);
                        p[3] = pose[3];
                        p[4] = pose[4];
                        p[5] = pose[5];
                        p[6] = pose[6];
                        if (d.send(EditorAction::SceneSandboxTransform, idx, &p))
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

    // Track 1D: Multi-select highlight rings & Centroid/Active pivot crosshair.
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

    // Live drop reticle: the resolved surface/ground point plus a Kara label
    // pill, on the foreground list so it reads above any panel it crosses.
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

    // Left Alt surface snap during a Move: a small accent ring and crosshair
    // where the object lands, and a Surface (live depth: roofs, stairs, props)
    // or Ground (the map floor) badge beside it, so the target reads at once.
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
            // The badge: a compact Kara chip right of the ring, kept on screen.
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

    // Modal transform: a Blender-style full-viewport axis line through the
    // start pose while an axis is locked, and a calm HUD pill under the top
    // rail with the mode, axis, live value and the confirm / cancel keys.
    if (sandbox.gizmo.active && sandbox.gizmo.modal) {
        auto& gizmo = sandbox.gizmo;
        // The same X / Y / Z inks as the Move gizmo's arrows, so the guide
        // reads as the arrow it extends.
        const std::array<ImVec4, 3> axis_colours{t::curve_x, t::curve_y,
                                                 t::camera_marker_selected};
        if (gizmo.axis >= 0 && gizmo.axis < 3 && gizmo.mode != 2) {
            Vec3 a{gizmo.start[0], gizmo.start[1], gizmo.start[2]};
            Vec3 b = a;
            const double reach = 2.0 * double(ss::kPositionLimit);
            a[std::size_t(gizmo.axis)] -= reach;
            b[std::size_t(gizmo.axis)] += reach;
            VisualizationPoint pa{}, pb{};
            if (project_visualization_line(view, a, b, pa, pb)) {
                const ImVec4 colour = axis_colours[std::size_t(gizmo.axis)];
                dl->AddLine(ImVec2(pa.x, pa.y), ImVec2(pb.x, pb.y), tint(colour, 0.28f),
                            4.0f * scale);
                dl->AddLine(ImVec2(pa.x, pa.y), ImVec2(pb.x, pb.y), tint(colour, 0.95f),
                            1.4f * scale);
                gizmo.guide_frame = ImGui::GetFrameCount();
            }
        }
        static constexpr const char* kModeNames[3]{"Move", "Rotate", "Scale"};
        static constexpr const char* kAxisNames[3]{"X", "Y", "Z"};
        const int mode = std::clamp(gizmo.mode, 0, 2);
        const bool locked = gizmo.axis >= 0 && gizmo.axis < 3;
        char title[48];
        const bool surface = mode == 0 && gizmo.surface_snap && gizmo.surface_hit;
        const bool trackball = mode == 1 && gizmo.trackball;
        if (mode == 2)
            std::snprintf(title, sizeof(title), "Scale");
        else if (trackball)
            std::snprintf(title, sizeof(title), "Rotate \xC2\xB7 Trackball");
        else if (surface)
            std::snprintf(title, sizeof(title), "Move \xC2\xB7 Surface%s%s",
                          locked ? " " : "", locked ? kAxisNames[gizmo.axis] : "");
        else
            std::snprintf(title, sizeof(title), "%s \xC2\xB7 %s", kModeNames[mode],
                          locked ? kAxisNames[gizmo.axis] : mode == 0 ? "Free" : "Yaw");
        const unsigned held = gizmo.mods;
        const char* const pace = (held & 1u) ? " Fine" : (held & 2u) ? " Fast" : "";
        char value[64];
        if (mode == 0 && locked) {
            std::snprintf(value, sizeof(value), "%+.1f u%s%s",
                          gizmo.live[gizmo.axis] - gizmo.start[gizmo.axis], pace,
                          (held & 4u) ? " Snap" : "");
        } else if (mode == 0) {
            const double dx = gizmo.live[0] - gizmo.start[0];
            const double dy = gizmo.live[1] - gizmo.start[1];
            const double dz = gizmo.live[2] - gizmo.start[2];
            std::snprintf(value, sizeof(value), "%.1f u%s%s", std::sqrt(dx * dx + dy * dy + dz * dz),
                          pace, (held & 4u) ? " Snap" : "");
        } else if (trackball) {
            // The total turn from the start orientation.
            const double start_angles[3]{gizmo.start[3], gizmo.start[4], gizmo.start[5]};
            const ss::Quat a = ss::quat_from_angles(start_angles);
            const ss::Quat b{gizmo.trackball_q[0], gizmo.trackball_q[1], gizmo.trackball_q[2],
                             gizmo.trackball_q[3]};
            const double dot = std::clamp(
                std::abs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z), 0.0, 1.0);
            std::snprintf(value, sizeof(value), "%.1f\xC2\xB0%s", 2.0 * std::acos(dot) * 180.0 / kModalPi,
                          pace);
        } else if (mode == 1) {
            double shown = gizmo.turn;
            if (sandbox.snap_angle || (held & 4u))
                shown = scrub::Snap(shown, scrub::kGizmoSnapAngle);
            std::snprintf(value, sizeof(value), "%+.1f\xC2\xB0%s%s", shown, pace,
                          (held & 4u) ? " Snap" : "");
        } else {
            std::snprintf(value, sizeof(value), "%.2fx%s%s", gizmo.live[6], pace,
                          (held & 4u) ? " Snap" : "");
        }
        char keys[3][24];
        for (int axis = 0; axis < 3; ++axis)
            scene_key_label(SceneKey(unsigned(SceneKey::AxisX) + unsigned(axis)), keys[axis],
                            sizeof(keys[axis]));
        char hint[160];
        char rotate_key[24];
        scene_key_label(SceneKey::Rotate, rotate_key, sizeof(rotate_key));
        if (mode == 2)
            std::snprintf(hint, sizeof(hint),
                          "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel");
        else if (mode == 1 && rotate_key[0])
            std::snprintf(hint, sizeof(hint),
                          "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel \xC2\xB7 %s %s %s Axis "
                          "\xC2\xB7 %s %s",
                          keys[0][0] ? keys[0] : "-", keys[1][0] ? keys[1] : "-",
                          keys[2][0] ? keys[2] : "-", rotate_key,
                          trackball ? "Screen" : "Trackball");
        else if (mode == 0)
            std::snprintf(hint, sizeof(hint),
                          "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel \xC2\xB7 %s %s %s Axis "
                          "\xC2\xB7 Ctrl Fine \xC2\xB7 L-Alt Surface",
                          keys[0][0] ? keys[0] : "-", keys[1][0] ? keys[1] : "-",
                          keys[2][0] ? keys[2] : "-");
        else
            std::snprintf(hint, sizeof(hint),
                          "LMB / Enter Confirm \xC2\xB7 RMB / Esc Cancel \xC2\xB7 %s %s %s Axis",
                          keys[0][0] ? keys[0] : "-", keys[1][0] ? keys[1] : "-",
                          keys[2][0] ? keys[2] : "-");
        // Design px: dot, title, value, a divider, then the dim hint.
        const float pad = 14, dot_gap = 16, gap = 10, divider_gap = 14;
        const float title_w = std::ceil(k::TextWidth(title, k::Role::BodyMedium));
        const float value_w = std::ceil(k::TextWidth(value, k::Role::Body));
        const float hint_w = std::ceil(k::TextWidth(hint, k::Role::Small));
        const float width_design =
            pad + dot_gap + title_w + gap + value_w + divider_gap * 2 + hint_w + pad;
        const float width = width_design * scale, height = 32 * scale;
        const ImVec2 min(std::round(display_w * .5f - width * .5f), std::round(top + 14 * scale));
        const ImVec2 max(min.x + width, min.y + height);
        dl->AddRectFilled(min, max, tint(t::bg_surface, 0.94f), 16 * scale);
        dl->AddRect(min, max, t::U32(t::border_default), 16 * scale, 0, scale);
        const ImVec4 dot_colour =
            locked && mode != 2 ? axis_colours[std::size_t(gizmo.axis)] : t::accent_default;
        dl->AddCircleFilled(ImVec2(min.x + (pad + 4) * scale, min.y + height * .5f), 4 * scale,
                            t::U32(dot_colour), 16);
        float x = min.x + (pad + dot_gap) * scale;
        k::PaintText(dl, k::Role::BodyMedium, title, ImVec2(x, min.y + 7 * scale), 18,
                     t::U32(t::text_primary));
        x += (title_w + gap) * scale;
        k::PaintText(dl, k::Role::Body, value, ImVec2(x, min.y + 7 * scale), 18,
                     t::U32(t::text_primary));
        x += (value_w + divider_gap) * scale;
        dl->AddLine(ImVec2(x, min.y + 9 * scale), ImVec2(x, max.y - 9 * scale),
                    t::U32(t::border_default), scale);
        x += divider_gap * scale;
        k::PaintText(dl, k::Role::Small, hint, ImVec2(x, min.y + 8 * scale), 16,
                     t::U32(t::text_muted));
        gizmo.hud_rect = ImVec4(min.x, min.y, max.x, max.y);
        gizmo.hud_frame = ImGui::GetFrameCount();
    }

    // Modal bone transform: the same calm HUD pill under the top rail, with
    // an axis guide through the bone while an axis is locked. A G on a bone
    // that cannot move shows a short hint in the same place.
    if (bm.active || bm.hint_until > now) {
        const auto hud = [&](const char* title, const char* value, const char* hint,
                             const ImVec4& dot_colour) {
            const float pad = 14, dot_gap = 16, gap = 10, divider_gap = 14;
            const float title_w = std::ceil(k::TextWidth(title, k::Role::BodyMedium));
            const float value_w = value[0] ? std::ceil(k::TextWidth(value, k::Role::Body)) : 0.0f;
            const float hint_w = hint[0] ? std::ceil(k::TextWidth(hint, k::Role::Small)) : 0.0f;
            const float width_design = pad + dot_gap + title_w + (value[0] ? gap + value_w : 0.0f) +
                                       (hint[0] ? divider_gap * 2 + hint_w : 0.0f) + pad;
            const float width = width_design * scale, height = 32 * scale;
            const ImVec2 min(std::round(display_w * .5f - width * .5f),
                             std::round(top + 14 * scale));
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
            bm.hud_rect = ImVec4(min.x, min.y, max.x, max.y);
            bm.hud_frame = ImGui::GetFrameCount();
        };
        const auto info = bm.active ? scene_sandbox_runtime::rig_info(bm.uid) : nullptr;
        if (bm.active && info && bm.bone >= 0 &&
            std::size_t(bm.bone) < info->world_origins.size() / 3) {
            const std::size_t bone = std::size_t(bm.bone);
            const Vec3 origin{info->world_origins[bone * 3], info->world_origins[bone * 3 + 1],
                              info->world_origins[bone * 3 + 2]};
            const ImVec4 ring_colours[3]{t::Rgb(ui::rail::DANGER), t::curve_y, t::curve_x};
            const std::array<ImVec4, 3> axis_colours{t::curve_x, t::curve_y,
                                                     t::camera_marker_selected};
            static constexpr const char* kAxisNames[3]{"X", "Y", "Z"};
            const bool locked = bm.axis >= 0 && bm.axis < 3;
            // The guide: the locked ring's axis, the locked model axis, or the
            // pelvis's up axis, through the bone.
            Vec3 direction{};
            ImVec4 guide_colour = t::accent_default;
            bool guide = false;
            if (bm.kind == 0 && locked) {
                for (int axis = 0; axis < 3; ++axis)
                    direction[std::size_t(axis)] = double(bm.axes[bm.axis][axis]);
                guide_colour = ring_colours[bm.axis];
                guide = true;
            } else if (bm.kind == 1 && locked) {
                direction = ik_world_axis(*info, bm.axis);
                guide_colour = axis_colours[std::size_t(bm.axis)];
                guide = true;
            } else if (bm.kind == 2) {
                direction = ik_world_axis(*info, 2);
                guide_colour = t::camera_marker_selected;
                guide = true;
            }
            if (guide) {
                const double reach = 2.0 * double(ss::kPositionLimit);
                const Vec3 a{origin[0] - direction[0] * reach, origin[1] - direction[1] * reach,
                             origin[2] - direction[2] * reach};
                const Vec3 b{origin[0] + direction[0] * reach, origin[1] + direction[1] * reach,
                             origin[2] + direction[2] * reach};
                VisualizationPoint pa{}, pb{};
                if (project_visualization_line(view, a, b, pa, pb)) {
                    dl->AddLine(ImVec2(pa.x, pa.y), ImVec2(pb.x, pb.y), tint(guide_colour, 0.28f),
                                4.0f * scale);
                    dl->AddLine(ImVec2(pa.x, pa.y), ImVec2(pb.x, pb.y), tint(guide_colour, 0.95f),
                                1.4f * scale);
                    bm.guide_frame = ImGui::GetFrameCount();
                }
            }
            char title[112];
            char value[48];
            const unsigned held = bm.mods;
            const char* const pace = (held & 1u) ? " Fine" : (held & 2u) ? " Fast" : "";
            const char* const snap = (held & 4u) ? " Snap" : "";
            ImVec4 dot = t::accent_default;
            if (bm.kind == 0) {
                const int which = locked ? bm.axis : std::clamp(bm.auto_axis, 0, 2);
                if (locked)
                    std::snprintf(title, sizeof(title), "Rotate %s Â· %s", bm.name,
                                  kRingNames[which]);
                else
                    std::snprintf(title, sizeof(title), "Rotate %s Â· %s (view)", bm.name,
                                  kRingNames[which]);
                std::snprintf(value, sizeof(value), "%+.1fÂ°%s%s", double(bm.live[which]),
                              pace, snap);
                if (locked)
                    dot = ring_colours[which];
            } else if (bm.kind == 1) {
                std::snprintf(title, sizeof(title), "Move %s Â· %s IK Â· %s", bm.name,
                              rig::kLimbLabels[std::clamp(bm.limb, 0, int(rig::kLimbCount) - 1)],
                              locked ? kAxisNames[bm.axis] : "Free");
                if (locked) {
                    std::snprintf(value, sizeof(value), "%+.1f u%s%s",
                                  double(bm.live[bm.axis] - bm.start[bm.axis]), pace, snap);
                    dot = axis_colours[std::size_t(bm.axis)];
                } else {
                    const double dx = bm.live[0] - bm.start[0], dy = bm.live[1] - bm.start[1],
                                 dz = bm.live[2] - bm.start[2];
                    std::snprintf(value, sizeof(value), "%.1f u%s%s",
                                  std::sqrt(dx * dx + dy * dy + dz * dz), pace, snap);
                }
            } else {
                std::snprintf(title, sizeof(title), "Move %s Â· Height", bm.name);
                std::snprintf(value, sizeof(value), "%+.1f u%s%s", double(bm.live[2]), pace, snap);
            }
            char keys[3][24];
            for (int axis = 0; axis < 3; ++axis)
                scene_key_label(SceneKey(unsigned(SceneKey::AxisX) + unsigned(axis)), keys[axis],
                                sizeof(keys[axis]));
            char hint[160];
            if (bm.kind == 2)
                std::snprintf(hint, sizeof(hint),
                              "LMB / Enter Confirm Â· RMB / Esc Cancel Â· Ctrl Fine");
            else
                std::snprintf(hint, sizeof(hint),
                              "LMB / Enter Confirm Â· RMB / Esc Cancel Â· %s %s %s %s",
                              keys[0][0] ? keys[0] : "-", keys[1][0] ? keys[1] : "-",
                              keys[2][0] ? keys[2] : "-",
                              bm.kind == 0 ? "Pitch / Yaw / Roll" : "Axis");
            hud(title, value, hint, dot);
            if (bm.kind == 0) {
                // A quiet spoke from the bone to the pointer reads the turn.
                ImVec2 at{};
                if (project_world(view, origin, at))
                    dl->AddLine(at, io.MousePos, tint(dot, 0.55f), 1.0f * scale);
            }
        } else if (!bm.active && bm.hint_until > now) {
            hud(bm.hint, "", "", t::text_muted);
        }
    }

    // Live numeric readout while a held gizmo gesture is in flight.
    if (sandbox.gizmo.active && !sandbox.gizmo.modal) {
        const auto& gizmo = sandbox.gizmo;
        char label[112];
        // Which scrub keys shape this gesture.
        const unsigned held = gizmo.mods;
        const char* const pace = (held & 1u) ? " (Fine)" : (held & 2u) ? " (Fast)" : "";
        char suffix[40];
        std::snprintf(suffix, sizeof(suffix), "%s%s%s", pace, (held & 4u) ? " (Snap)" : "",
                      gizmo.mode == 0 && gizmo.surface_snap && gizmo.surface_hit ? " (Surface)"
                                                                                 : "");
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

// Kara Stage floating view tools (#vtools on left, #vnav + coupled #ball on right).
// Called from OverlayPanel::draw_rail() right AFTER Stage drawers populate
// rail_drawer_rects_ so strips ride opening/closing drawer edges with zero 1-frame
// lag and inherit Kara's remapped popup style.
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
        rail_mode_ == 1 && !studio_layout_active(state) && !state.playing &&
        !rail_picker_mode_ && !anim_whisper_;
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

    // Keep Stage Look-through-camera state synced with editor_anim_camera_lock();
    // handle plain C here only when Anim dock is closed and no user chord claims C.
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
                            ImGuiWindowFlags_NoScrollWithMouse;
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

    // Compute exact same-frame live reach of left/right Stage drawers (only open/closing
    // drawers expand past the base 65 px pill edge; hovering a closed pill never bumps strips).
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
        // Kara index.html:1265 — 12 px beside closed pills, smoothly widens to 26 px beside open drawers.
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

    // Left #vtools strip: Move (G), Rotate (R), Scale (S), All (T)
    if (show_vtools) {
        float target_y = d.stage_vtools_custom_pos ? d.stage_vtools_pos.y : default_y;
        target_y = std::clamp(target_y, 12.f * s, std::max(12.f * s, io.DisplaySize.y - strip_h - 12.f * s));
        float open_l = 0.f, gap_l = 12.f * s;
        const float left_reach = compute_edge_reach(0, target_y, target_y + strip_h, open_l, gap_l);
        float target_x = d.stage_vtools_custom_pos ? d.stage_vtools_pos.x : (left_reach + gap_l);
        if (open_l > 0.f && !d.stage_vtools_dragging)
            target_x = std::max(target_x, open_l + gap_l);
        target_x = std::clamp(target_x, 12.f * s, std::max(12.f * s, io.DisplaySize.x - strip_w - 12.f * s));

        if (d.stage_vtools_dragging || !d.stage_vtools_x.initialized) {
            d.stage_vtools_x.snap(target_x);
            d.stage_vtools_y.snap(target_y);
        } else {
            d.stage_vtools_x.set(target_x, true);
            d.stage_vtools_y.set(target_y, true);
            d.stage_vtools_x.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.2f, 1.0f);
            d.stage_vtools_y.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.2f, 1.0f);
        }
        // Hard same-frame collision push so opening left drawers push #vtools directly (never behind!).
        float vx = d.stage_vtools_x.value;
        const float vy = d.stage_vtools_y.value;
        if (!d.stage_vtools_dragging && open_l > 0.f && vx < open_l + 12.f * s) {
            vx = std::min(open_l + 12.f * s, io.DisplaySize.x - strip_w - 12.f * s);
            d.stage_vtools_x.value = vx;
            d.stage_vtools_x.velocity = 0.f;
        }
        const ImVec2 vp(std::round(vx), std::round(vy));
        ImGui::SetNextWindowPos(vp);
        ImGui::SetNextWindowSize(ImVec2(strip_w, strip_h));
        if (ImGui::Begin("##kara-vtools-win", nullptr, tool_flags)) {
            ImGui::SetWindowFontScale(s / rail_font_dpi_);
            auto* wdl = ImGui::GetWindowDrawList();
            const ImVec2 ve(vp.x + strip_w, vp.y + strip_h);
            wdl->AddRectFilled(vp, ve, t::U32(t::bg_window), 6.f * s);
            wdl->AddRect(vp, ve,
                         d.stage_vtools_dragging ? rail_theme::U32(69, 69, 75, 255)
                                                 : t::U32(t::border_default),
                         6.f * s, 0, s);

            ImGui::SetCursorScreenPos(vp);
            ImGui::InvisibleButton("##kara-vtools-grip", ImVec2(strip_w, 16.f * s));
            const bool ghov = ImGui::IsItemHovered();
            if (ghov && ImGui::IsMouseDoubleClicked(0)) {
                d.stage_vtools_custom_pos = false;
                d.stage_vtools_dragging = false;
            } else if (ghov && ImGui::IsMouseClicked(0)) {
                d.stage_vtools_dragging = true;
                d.stage_strip_grab = ImVec2(io.MousePos.x - vp.x, io.MousePos.y - vp.y);
            }
            if (d.stage_vtools_dragging) {
                if (ImGui::IsMouseDown(0)) {
                    d.stage_vtools_custom_pos = true;
                    d.stage_vtools_pos =
                        ImVec2(io.MousePos.x - d.stage_strip_grab.x,
                               io.MousePos.y - d.stage_strip_grab.y);
                } else {
                    d.stage_vtools_dragging = false;
                }
            }
            if (ghov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                ImGui::OpenPopup("##kara-vtools-ctx");
            draw_grip6(wdl, vp, ghov, d.stage_vtools_dragging);

            // Exact Kara SVG icons (16x16 viewBox rendered at 22x22 design px, stroke 1.375 px).
            auto draw_stage_svg = [&](ImDrawList* dl, ImVec2 c, int icon_id, ImU32 col) {
                const float u = (22.f / 16.f) * s;
                const float sw = 1.375f * s;
                const float ox = c.x - 8.f * u;
                const float oy = c.y - 8.f * u;
                auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
                auto poly = [&](std::initializer_list<ImVec2> pts, bool closed = false) {
                    dl->PathClear();
                    for (const auto& pt : pts)
                        dl->PathLineTo(pt);
                    dl->PathStroke(col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, sw);
                };
                switch (icon_id) {
                case 0: // move3: center square + 4 outward chevron arrows
                    dl->AddRect(P(6.5f, 6.5f), P(9.5f, 9.5f), col, 0.f, 0, sw);
                    poly({P(6.f, 4.5f), P(8.f, 2.5f), P(10.f, 4.5f)});
                    poly({P(6.f, 11.5f), P(8.f, 13.5f), P(10.f, 11.5f)});
                    poly({P(4.5f, 6.f), P(2.5f, 8.f), P(4.5f, 10.f)});
                    poly({P(11.5f, 6.f), P(13.5f, 8.f), P(11.5f, 10.f)});
                    break;
                case 1: // turn3: 315-deg arc + top-right arrowhead corner
                    dl->PathClear();
                    dl->PathArcTo(P(8.f, 8.f), 5.f * u, 0.0f, 5.497787f, 28);
                    dl->PathStroke(col, ImDrawFlags_None, sw);
                    poly({P(11.75f, 2.f), P(11.75f, 4.75f), P(9.f, 4.75f)});
                    break;
                case 2: // size3: inner corner box + outer open box + diagonal expand arrow
                    dl->AddRect(P(2.5f, 9.5f), P(6.5f, 13.5f), col, 0.f, 0, sw);
                    poly({P(2.5f, 6.5f), P(2.5f, 2.5f), P(13.5f, 2.5f), P(13.5f, 13.5f),
                          P(9.5f, 13.5f)});
                    dl->AddLine(P(7.f, 9.f), P(11.f, 5.f), col, sw);
                    poly({P(8.f, 5.f), P(11.f, 5.f), P(11.f, 8.f)});
                    break;
                case 3: // all3: center square + up/right arrows + bottom-left rotation arc
                    dl->AddRect(P(6.5f, 6.5f), P(9.5f, 9.5f), col, 0.f, 0, sw);
                    dl->AddLine(P(8.f, 6.5f), P(8.f, 2.5f), col, sw);
                    poly({P(6.5f, 4.f), P(8.f, 2.5f), P(9.5f, 4.f)});
                    dl->AddLine(P(9.5f, 8.f), P(13.5f, 8.f), col, sw);
                    poly({P(12.f, 6.5f), P(13.5f, 8.f), P(12.f, 9.5f)});
                    dl->PathClear();
                    dl->PathArcTo(P(8.f, 8.f), 5.f * u, 1.772f, 2.944f, 14);
                    dl->PathStroke(col, ImDrawFlags_None, sw);
                    break;
                case 4: // zoom3: magnifier circle + handle + centered plus
                    dl->AddCircle(P(7.5f, 7.5f), 5.f * u, col, 24, sw);
                    dl->AddLine(P(11.04f, 11.04f), P(13.5f, 13.5f), col, sw);
                    dl->AddLine(P(7.5f, 5.5f), P(7.5f, 9.5f), col, sw);
                    dl->AddLine(P(5.5f, 7.5f), P(9.5f, 7.5f), col, sw);
                    break;
                case 5: // hand3: exact Kara rounded open hand + 4 fingers + thumb
                    dl->PathClear();
                    dl->PathLineTo(P(5.5f, 8.5f));
                    dl->PathLineTo(P(5.5f, 4.5f));
                    dl->PathArcTo(P(6.5f, 4.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(7.5f, 6.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);

                    dl->PathClear();
                    dl->PathLineTo(P(7.5f, 4.5f));
                    dl->PathLineTo(P(7.5f, 3.5f));
                    dl->PathArcTo(P(8.5f, 3.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(9.5f, 6.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);

                    dl->PathClear();
                    dl->PathArcTo(P(10.5f, 4.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(11.5f, 6.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);

                    dl->PathClear();
                    dl->PathArcTo(P(12.5f, 6.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(13.5f, 9.5f));
                    dl->PathBezierCubicCurveTo(P(13.5f, 12.0f), P(12.0f, 13.5f), P(9.5f, 13.5f), 10);
                    dl->PathBezierCubicCurveTo(P(7.3f, 13.5f), P(6.2f, 12.8f), P(5.0f, 11.2f), 8);
                    dl->PathLineTo(P(2.8f, 8.4f));
                    dl->PathArcTo(P(3.6f, 7.8f), 1.f * u, 2.50f, 5.45f, 8);
                    dl->PathLineTo(P(5.5f, 8.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);
                    break;
                case 6: // cam3: 4 viewfinder corners + almond eye + center pupil
                    poly({P(4.5f, 3.5f), P(2.5f, 3.5f), P(2.5f, 5.5f)});
                    poly({P(11.5f, 3.5f), P(13.5f, 3.5f), P(13.5f, 5.5f)});
                    poly({P(4.5f, 12.5f), P(2.5f, 12.5f), P(2.5f, 10.5f)});
                    poly({P(11.5f, 12.5f), P(13.5f, 12.5f), P(13.5f, 10.5f)});
                    dl->PathClear();
                    dl->PathLineTo(P(4.25f, 8.f));
                    dl->PathBezierCubicCurveTo(P(5.3f, 6.3f), P(6.5f, 5.5f), P(8.f, 5.5f), 10);
                    dl->PathBezierCubicCurveTo(P(9.5f, 5.5f), P(10.7f, 6.3f), P(11.75f, 8.f), 10);
                    dl->PathBezierCubicCurveTo(P(10.7f, 9.7f), P(9.5f, 10.5f), P(8.f, 10.5f), 10);
                    dl->PathBezierCubicCurveTo(P(6.5f, 10.5f), P(5.3f, 9.7f), P(4.25f, 8.f), 10);
                    dl->PathStroke(col, ImDrawFlags_Closed, sw);
                    dl->AddCircleFilled(P(8.f, 8.f), 0.9f * u, col, 12);
                    break;
                case 7: // grid3: isometric floor diamond + 2x2 internal cross grid
                    poly({P(8.f, 4.5f), P(14.f, 8.f), P(8.f, 11.5f), P(2.f, 8.f)}, true);
                    dl->AddLine(P(5.f, 6.25f), P(11.f, 9.75f), col, sw);
                    dl->AddLine(P(11.f, 6.25f), P(5.f, 9.75f), col, sw);
                    break;
                default:
                    break;
                }
            };

            d.bar_part_rects[kPartVTools] = ImVec4(vp.x, vp.y, ve.x, ve.y);
            static const char* const kToolTips[4]{
                "Move (G)", "Rotate (R)", "Scale (S)", "Move, rotate and scale (T)"};
            for (int i = 0; i < 4; ++i) {
                const ImVec2 b0(vp.x + 3.f * s, vp.y + (16.f + i * 36.f) * s);
                const ImVec2 b1(b0.x + 34.f * s, b0.y + 34.f * s);
                ImGui::SetCursorScreenPos(b0);
                char bid[32];
                std::snprintf(bid, sizeof(bid), "##kara-vtool-%d", i);
                if (ImGui::InvisibleButton(bid, ImVec2(34.f * s, 34.f * s)))
                    sandbox.tool = i;
                const bool hov = ImGui::IsItemHovered();
                if (hov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                    ImGui::OpenPopup("##kara-vtools-ctx");
                const bool on = sandbox.tool == i;
                if (on)
                    wdl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
                else if (hov)
                    wdl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.f * s);
                const ImU32 ic = t::U32(on || hov ? t::text_primary : t::text_muted);
                const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
                draw_stage_svg(wdl, c, i, ic);
                if (hov)
                    k::ShowTooltip(kToolTips[i]);
            }
            if (rail_kit::BeginPopupMenu("##kara-vtools-ctx")) {
                if (ImGui::MenuItem("Hide object tools")) {
                    d.bar_hidden_mask |= (1u << 20);
                    d.bar_mine_mask = d.bar_hidden_mask;
                    d.customise_preset = 2;
                }
                if (ImGui::MenuItem("Reset position", nullptr, false, d.stage_vtools_custom_pos))
                    d.stage_vtools_custom_pos = false;
                rail_kit::EndPopupMenu();
            }
        }
        ImGui::End();
    }

    // Right #vnav strip + coupled #ball (Kara index.html:1364, 1376-1377)
    float vnav_x = 0.f, vnav_y = default_y;
    {
        const float min_y = show_vball ? (94.f * s) : (12.f * s);
        float target_y = d.stage_vnav_custom_pos ? d.stage_vnav_pos.y : default_y;
        target_y = std::clamp(target_y, min_y, std::max(min_y, io.DisplaySize.y - strip_h - 12.f * s));
        const float box_top = show_vball ? (target_y - 86.f * s) : target_y;
        float open_r = 0.f, gap_r = 12.f * s;
        const float right_reach = compute_edge_reach(1, box_top, target_y + strip_h, open_r, gap_r);
        float target_x = d.stage_vnav_custom_pos
                             ? d.stage_vnav_pos.x
                             : (io.DisplaySize.x - right_reach - strip_w - gap_r);
        if (open_r > 0.f && !d.stage_vnav_dragging)
            target_x = std::min(target_x, io.DisplaySize.x - open_r - strip_w - gap_r);
        target_x = std::clamp(target_x, 12.f * s, std::max(12.f * s, io.DisplaySize.x - strip_w - 12.f * s));

        if (d.stage_vnav_dragging || !d.stage_vnav_x.initialized) {
            d.stage_vnav_x.snap(target_x);
            d.stage_vnav_y.snap(target_y);
        } else {
            d.stage_vnav_x.set(target_x, true);
            d.stage_vnav_y.set(target_y, true);
            d.stage_vnav_x.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.2f, 1.0f);
            d.stage_vnav_y.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.2f, 1.0f);
        }
        vnav_x = d.stage_vnav_x.value;
        vnav_y = d.stage_vnav_y.value;
        if (!d.stage_vnav_dragging && open_r > 0.f) {
            const float limit_x = io.DisplaySize.x - open_r - strip_w - 12.f * s;
            if (vnav_x > limit_x) {
                vnav_x = std::max(12.f * s, limit_x);
                d.stage_vnav_x.value = vnav_x;
                d.stage_vnav_x.velocity = 0.f;
            }
        }
    }

    if (show_vnav) {
        const ImVec2 vp(std::round(vnav_x), std::round(vnav_y));
        ImGui::SetNextWindowPos(vp);
        ImGui::SetNextWindowSize(ImVec2(strip_w, strip_h));
        if (ImGui::Begin("##kara-vnav-win", nullptr, tool_flags)) {
            ImGui::SetWindowFontScale(s / rail_font_dpi_);
            auto* wdl = ImGui::GetWindowDrawList();
            const ImVec2 ve(vp.x + strip_w, vp.y + strip_h);
            d.bar_part_rects[kPartVNav] = ImVec4(vp.x, vp.y, ve.x, ve.y);
            wdl->AddRectFilled(vp, ve, t::U32(t::bg_window), 6.f * s);
            wdl->AddRect(vp, ve,
                         d.stage_vnav_dragging ? rail_theme::U32(69, 69, 75, 255)
                                               : t::U32(t::border_default),
                         6.f * s, 0, s);

            ImGui::SetCursorScreenPos(vp);
            ImGui::InvisibleButton("##kara-vnav-grip", ImVec2(strip_w, 16.f * s));
            const bool ghov = ImGui::IsItemHovered();
            if (ghov && ImGui::IsMouseDoubleClicked(0)) {
                d.stage_vnav_custom_pos = false;
                d.stage_vnav_dragging = false;
            } else if (ghov && ImGui::IsMouseClicked(0)) {
                d.stage_vnav_dragging = true;
                d.stage_strip_grab = ImVec2(io.MousePos.x - vp.x, io.MousePos.y - vp.y);
            }
            if (d.stage_vnav_dragging) {
                if (ImGui::IsMouseDown(0)) {
                    d.stage_vnav_custom_pos = true;
                    d.stage_vnav_pos =
                        ImVec2(io.MousePos.x - d.stage_strip_grab.x,
                               io.MousePos.y - d.stage_strip_grab.y);
                } else {
                    d.stage_vnav_dragging = false;
                }
            }
            if (ghov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                ImGui::OpenPopup("##kara-vnav-ctx");
            draw_grip6(wdl, vp, ghov, d.stage_vnav_dragging);

            auto draw_nav_svg = [&](ImDrawList* dl, ImVec2 c, int nav_id, ImU32 col) {
                const float u = (22.f / 16.f) * s;
                const float sw = 1.375f * s;
                const float ox = c.x - 8.f * u;
                const float oy = c.y - 8.f * u;
                auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
                auto poly = [&](std::initializer_list<ImVec2> pts, bool closed = false) {
                    dl->PathClear();
                    for (const auto& pt : pts)
                        dl->PathLineTo(pt);
                    dl->PathStroke(col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, sw);
                };
                if (nav_id == 0) { // zoom3
                    dl->AddCircle(P(7.5f, 7.5f), 5.f * u, col, 24, sw);
                    dl->AddLine(P(11.04f, 11.04f), P(13.5f, 13.5f), col, sw);
                    dl->AddLine(P(7.5f, 5.5f), P(7.5f, 9.5f), col, sw);
                    dl->AddLine(P(5.5f, 7.5f), P(9.5f, 7.5f), col, sw);
                } else if (nav_id == 1) { // hand3
                    dl->PathClear();
                    dl->PathLineTo(P(5.5f, 8.5f));
                    dl->PathLineTo(P(5.5f, 4.5f));
                    dl->PathArcTo(P(6.5f, 4.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(7.5f, 6.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);

                    dl->PathClear();
                    dl->PathLineTo(P(7.5f, 4.5f));
                    dl->PathLineTo(P(7.5f, 3.5f));
                    dl->PathArcTo(P(8.5f, 3.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(9.5f, 6.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);

                    dl->PathClear();
                    dl->PathArcTo(P(10.5f, 4.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(11.5f, 6.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);

                    dl->PathClear();
                    dl->PathArcTo(P(12.5f, 6.5f), 1.f * u, 3.14159265f, 6.28318530f, 8);
                    dl->PathLineTo(P(13.5f, 9.5f));
                    dl->PathBezierCubicCurveTo(P(13.5f, 12.0f), P(12.0f, 13.5f), P(9.5f, 13.5f), 10);
                    dl->PathBezierCubicCurveTo(P(7.3f, 13.5f), P(6.2f, 12.8f), P(5.0f, 11.2f), 8);
                    dl->PathLineTo(P(2.8f, 8.4f));
                    dl->PathArcTo(P(3.6f, 7.8f), 1.f * u, 2.50f, 5.45f, 8);
                    dl->PathLineTo(P(5.5f, 8.5f));
                    dl->PathStroke(col, ImDrawFlags_None, sw);
                } else if (nav_id == 2) { // cam3
                    poly({P(4.5f, 3.5f), P(2.5f, 3.5f), P(2.5f, 5.5f)});
                    poly({P(11.5f, 3.5f), P(13.5f, 3.5f), P(13.5f, 5.5f)});
                    poly({P(4.5f, 12.5f), P(2.5f, 12.5f), P(2.5f, 10.5f)});
                    poly({P(11.5f, 12.5f), P(13.5f, 12.5f), P(13.5f, 10.5f)});
                    dl->PathClear();
                    dl->PathLineTo(P(4.25f, 8.f));
                    dl->PathBezierCubicCurveTo(P(5.3f, 6.3f), P(6.5f, 5.5f), P(8.f, 5.5f), 10);
                    dl->PathBezierCubicCurveTo(P(9.5f, 5.5f), P(10.7f, 6.3f), P(11.75f, 8.f), 10);
                    dl->PathBezierCubicCurveTo(P(10.7f, 9.7f), P(9.5f, 10.5f), P(8.f, 10.5f), 10);
                    dl->PathBezierCubicCurveTo(P(6.5f, 10.5f), P(5.3f, 9.7f), P(4.25f, 8.f), 10);
                    dl->PathStroke(col, ImDrawFlags_Closed, sw);
                    dl->AddCircleFilled(P(8.f, 8.f), 0.9f * u, col, 12);
                } else { // grid3
                    poly({P(8.f, 4.5f), P(14.f, 8.f), P(8.f, 11.5f), P(2.f, 8.f)}, true);
                    dl->AddLine(P(5.f, 6.25f), P(11.f, 9.75f), col, sw);
                    dl->AddLine(P(11.f, 6.25f), P(5.f, 9.75f), col, sw);
                }
            };

            static const char* const kNavTips[4]{
                "Zoom: click or drag up/down", "Pan: drag view", "Look through camera (C)",
                "Floor grid"};
            for (int i = 0; i < 4; ++i) {
                const ImVec2 b0(vp.x + 3.f * s, vp.y + (16.f + i * 36.f) * s);
                const ImVec2 b1(b0.x + 34.f * s, b0.y + 34.f * s);
                ImGui::SetCursorScreenPos(b0);
                char bid[32];
                std::snprintf(bid, sizeof(bid), "##kara-vnav-%d", i);
                const bool clicked = ImGui::InvisibleButton(bid, ImVec2(34.f * s, 34.f * s));
                const bool hov = ImGui::IsItemHovered();
                if (hov && ImGui::IsMouseClicked(1) && !d.rmb_hold_suppress_menu)
                    ImGui::OpenPopup("##kara-vnav-ctx");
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
                            const double cy = std::cos(yaw), sy = std::sin(yaw);
                            CameraPose next = state.pose;
                            next[0] += -sy * double(dx) * 1.8;
                            next[1] += cy * double(dx) * 1.8;
                            next[2] += double(dy) * 1.8;
                            editor_request_pip_jump(next, 0.0);
                        }
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                    } else {
                        d.stage_vnav_pan_dragging = false;
                    }
                }
                const bool on = (i == 3 && d.stage_floor_grid) ||
                                (i == 2 && (d.stage_look_cam || state.playing)) ||
                                (i == 0 && d.stage_vnav_zoom_dragging) ||
                                (i == 1 && d.stage_vnav_pan_dragging);
                if (on)
                    wdl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
                else if (hov)
                    wdl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.f * s);
                const ImU32 ic = t::U32(on || hov ? t::text_primary : t::text_muted);
                const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
                draw_nav_svg(wdl, c, i, ic);
                if (hov)
                    k::ShowTooltip(kNavTips[i]);
            }
            if (rail_kit::BeginPopupMenu("##kara-vnav-ctx")) {
                if (ImGui::MenuItem("Hide view buttons")) {
                    d.bar_hidden_mask |= (1u << 21);
                    d.bar_mine_mask = d.bar_hidden_mask;
                    d.customise_preset = 2;
                }
                if (ImGui::MenuItem("Reset position", nullptr, false, d.stage_vnav_custom_pos))
                    d.stage_vnav_custom_pos = false;
                rail_kit::EndPopupMenu();
            }
        }
        ImGui::End();
    }

    // 76 x 84 Floor View Ring (#ball) coupled directly above #vnav (Kara index.html:886-892)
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

            // Camera basis (Kara e = toward viewer, r = right, u = up)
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

            // Detect hovered axis tip (r = 10 px, frontmost wins, matching Kara index.html:890).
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

            // Dark circular backdrop (r = 29 px)
            const float bg_alpha = bhov || d.stage_ball_dragging ? 0.85f : 0.50f;
            wdl->AddCircleFilled(bc, 29.f * s, rail_theme::U32(7, 8, 9, int(bg_alpha * 255.f)), 36);

            // Split ring into far (behind center) and near (front of center) + depth-sorted RGB axes.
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

            // Direction label cleanly below the r=29 disc (y = 65..78 in 84 px window).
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
} // namespace dolly
