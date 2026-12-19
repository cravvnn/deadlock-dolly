// Kara's production component/layout port. All values come from editor publications;
// all changes use the existing bounded editor action queue, never preview simulation.
#include "dolly_overlay_panel.hpp"
#include "dolly_stage.hpp"
#include "dolly_clip_ui.hpp"
#include "dolly_object_picker.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_icons.h"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_reshade.hpp"
#include "dolly_weather_runtime.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_lens_rain_wire.hpp"
#include "dolly_cube_lut.hpp"
#include "dolly_post_fx_runtime.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_capture_estimate.hpp"
#include "dolly_shutter.hpp"
#include "dolly_lite.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>
namespace dolly {
namespace k = rail_kit;
namespace f = rail_fields;
namespace t = rail_theme;
namespace sc = sandbox_catalog;
namespace ss = scene_sandbox;
namespace {
// Re-enables one read-only control inside a greyed group: a Stage Collab
// Viewer's inspector is disabled as a whole (rail_fields::Greyed), but Focus
// only moves the local camera and stays live.
struct KeepEnabled {
    bool on = false;
    float alpha = 1.0f;
    KeepEnabled() {
        ImGuiContext& g = *GImGui;
        on = (g.CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
        if (!on)
            return;
        alpha = g.Style.Alpha;
        g.Style.Alpha = g.DisabledAlphaBackup;
        ImGui::PushItemFlag(ImGuiItemFlags_Disabled, false);
    }
    ~KeepEnabled() {
        if (!on)
            return;
        ImGui::PopItemFlag();
        GImGui->Style.Alpha = alpha;
    }
    KeepEnabled(const KeepEnabled&) = delete;
    KeepEnabled& operator=(const KeepEnabled&) = delete;
};
// Spot / omni / barn Soft reflection preset (the rail font is Latin-1: ASCII
// punctuation only).
constexpr const char* kSoftReflectionTip =
    "Sets a broad, soft highlight look with gentle intensity -- great for "
    "subtle rim and specular reflections. One Undo step.";
// The Light inspector's Softness tooltip (Blender's light radius / spot blend).
constexpr const char* kLightSoftnessTip =
    "Softness feathers the light, like Blender's light Radius and spot Blend. "
    "Spot: a softer cone edge and a larger source. Omni: a larger source for "
    "softer hotspots and highlights. Barn: feathered barn doors. Spot, Omni and "
    "Barn also fade out more gently toward their range. Directional and Ortho: "
    "a wider beam falloff. 0 % is the original hard light.";

// Kara's compact popup surface (the HSV popup's look): an elevated fill, a
// crisp 1 px border, 10 px padding. Pair with pop_kara_popup_style().
void push_kara_popup_style(float scale) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * scale, 10 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * scale, 6 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_Button, t::bg_field);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t::button_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t::button_default);
    ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, t::text_muted);
    ImGui::PushStyleColor(ImGuiCol_Header, t::button_default);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, t::button_hover);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, t::button_pressed);
    ImGui::PushStyleColor(ImGuiCol_Separator, t::border_soft);
}
void pop_kara_popup_style() {
    ImGui::PopStyleColor(11);
    ImGui::PopStyleVar(5);
}
// Opens the next popup under `anchor` (its right edge flush with the
// anchor's), or above it near the bottom of the stage, never off-screen.
void place_kara_popup(const ImRect& anchor, float width, float height, float scale) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    float x = anchor.Max.x - width;
    float y = anchor.Max.y + 6 * scale;
    if (y + height > display.y - 4 * scale)
        y = std::max(4 * scale, anchor.Min.y - 6 * scale - height);
    x = std::clamp(x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
    ImGui::SetNextWindowPos(ImVec2(x, y));
}

// Keep a measured popup inside the stage even when its estimate was short.
void clamp_kara_popup(float scale) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const ImVec2 size = ImGui::GetWindowSize();
    const ImVec2 pos = ImGui::GetWindowPos();
    if (size.x <= 0 || size.y <= 0 || display.x <= 0 || display.y <= 0)
        return;
    const float margin = 4 * scale;
    const float x = std::clamp(pos.x, margin, std::max(margin, display.x - size.x - margin));
    const float y = std::clamp(pos.y, margin, std::max(margin, display.y - size.y - margin));
    if (x != pos.x || y != pos.y)
        ImGui::SetWindowPos(ImVec2(x, y));
}

// One-click 3-point light rig moods (SceneSandboxAddThreePointRig pose[0]).
constexpr const char* kThreePointLabels[kThreePointRigPresets] = {
    "Studio neutral##sandbox-3pt-0", "Warm noir##sandbox-3pt-1", "Cool rim##sandbox-3pt-2"};
constexpr const char* kThreePointTips[kThreePointRigPresets] = {
    "Daylight key, soft fill and a crisp cool rim.",
    "Warm tungsten key, dim fill and a hot amber rim.",
    "Neutral key, cool fill and a bright blue rim."};

void three_point_popup(RailDesignState& d, const char* name, unsigned selected_index,
                       const ImRect& anchor, bool measuring) {
    const float scale = k::Scale();
    constexpr float kWidth = 236;
    place_kara_popup(anchor, kWidth * scale, 208 * scale, scale);
    ImGui::SetNextWindowSize(ImVec2(kWidth * scale, 0));
    push_kara_popup_style(scale);
    if (ImGui::BeginPopup("##sandbox-three-point-popup")) {
        ImGui::SetWindowFontScale(
            k::ExactWindowFontScale(k::fonts::Get(k::Role::Body), 12.0f * scale));
        clamp_kara_popup(scale);
        ImGui::PushFont(k::fonts::Get(k::Role::BodyMedium));
        ImGui::TextUnformatted("3-point light rig");
        ImGui::PopFont();
        char caption[96];
        std::snprintf(caption, sizeof(caption), "Key, fill and rim aimed at %s.", name);
        ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + (kWidth - 20) * scale);
        ImGui::TextUnformatted(caption);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(1, 2 * scale));
        for (std::uint32_t preset = 0; preset < kThreePointRigPresets; ++preset) {
            const bool pressed =
                ImGui::Button(kThreePointLabels[preset], ImVec2((kWidth - 20) * scale, 28 * scale));
            if (ImGui::IsItemHovered())
                k::ShowTooltip(kThreePointTips[preset]);
            if (pressed && !measuring) {
                CameraPose p{};
                p[0] = double(preset);
                if (d.send(EditorAction::SceneSandboxAddThreePointRig, selected_index, &p))
                    ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    pop_kara_popup_style();
}
// Source length of the take the current Export settings would record; 0 when its
// length is unknown (a free-camera take). Mirrors desktop take_estimate_text().
double export_source_seconds(const EditorSnapshot& s) noexcept {
    if (!s.stage) {
        if (const auto ws = editor_demo_workspace_snapshot();
            ws && ws->available() && ws->complete() && ws->range_on() && ws->range_ok() &&
            ws->range_ticks > 0) {
            EditorLiteReplayInfo info{};
            if (editor_lite_replay_info(info) && info.tick_rate > 1.0 &&
                std::isfinite(info.tick_rate)) {
                return double(ws->range_ticks) / info.tick_rate;
            }
        }
        if (s.video_pov || (s.camera_count == 1 && s.attach_selected))
            return s.pov_duration;
    }
    return s.camera_count >= 2 ? s.duration : 0.0;
}
// Output video seconds of the take the current Export settings would record; 0
// when unknown (free camera). Mirrors desktop take_estimate_text(), including
// B-10 speed curves and B-12 camera-path ranges.
double export_curved_output_seconds(const EditorSnapshot& s) noexcept {
    if (!s.stage && (s.video_pov || (s.camera_count == 1 && s.attach_selected)))
        return -1.0;
    if (s.camera_count < 2)
        return -1.0;
    try {
        const auto timing = editor_shot_timing_snapshot();
        if (!timing || timing->keys.empty())
            return -1.0;
        const double shot = std::max(timing->shot_duration, double(s.duration));
        if (!(shot > 0.0))
            return -1.0;
        const double gain = (s.video_fixed_step || s.stage) && s.video_speed > 0 &&
                                    std::isfinite(s.video_speed)
                                ? s.video_speed
                                : 1.0;
        speed_curve::Map map;
        if (!map.compile(timing->keys.data(), timing->keys.size(), shot, gain))
            return -1.0;
        if (!s.stage) {
            if (const auto ws = editor_demo_workspace_snapshot();
                ws && ws->available() && ws->complete() && ws->range_on() && ws->range_ok()) {
                EditorLiteReplayInfo info{};
                if (editor_lite_replay_info(info) && info.tick_rate > 1.0 &&
                    std::isfinite(info.tick_rate)) {
                    const double base = double(info.start_tick) / info.tick_rate;
                    const double t0 = std::clamp(double(ws->in_tick) / info.tick_rate - base, 0.0, shot);
                    const double t1 = std::clamp(double(ws->out_tick) / info.tick_rate - base, t0, shot);
                    return std::max(0.0, map.out_time(t1) - map.out_time(t0));
                }
            }
        }
        return map.out_duration();
    } catch (...) {
        return -1.0;
    }
}
// Frames of the take the current Export settings would record; 0 when its
// length is unknown (a free-camera take). Same rule as the desktop estimate.
// A live stage records its camera path only, and plays a real-time take at
// Export speed too (dolly/gui.py stage_take_speed).
std::uint64_t export_take_frames(const EditorSnapshot& s) noexcept {
    if (const double curved = export_curved_output_seconds(s); curved >= 0.0)
        return estimate::take_frames(curved, s.video_fps, 1.0, false);
    return estimate::take_frames(export_source_seconds(s), s.video_fps, s.video_speed,
                                 s.video_fixed_step || s.stage);
}
// Estimate and progress lines keep two lines of height, so the divider and the
// controls below do not jump when the text wraps or its numbers grow.
void two_line_text(const std::string& text, const ImVec4& color) {
    const float top = k::CursorY();
    f::Wrapped(text.c_str(), color);
    const float used = k::CursorY() - top;
    if (used < 32)
        k::VGap(32 - used);
}
double export_take_seconds(const EditorSnapshot& s) noexcept {
    if (const double curved = export_curved_output_seconds(s); curved >= 0.0)
        return curved;
    return estimate::video_seconds(export_source_seconds(s), s.video_speed,
                                   s.video_fixed_step || s.stage);
}
// The slowest speed the take runs at: a speed curve's minimum at Export speed
// (B-10), else Export speed. The motion-blur engine-rate cap is checked here.
double export_min_speed(const EditorSnapshot& s) noexcept {
    const double speed = s.video_speed > 0 && std::isfinite(s.video_speed) ? s.video_speed : 1.0;
    try {
        if (const auto timing = editor_shot_timing_snapshot();
            timing && !timing->keys.empty() && !s.video_pov) {
            speed_curve::Map map;
            if (map.compile(timing->keys.data(), timing->keys.size(),
                            timing->shot_duration > 0 ? timing->shot_duration
                                                      : speed_curve::kSpeedKeyGap,
                            speed))
                return map.min_speed();
        }
    } catch (...) {
    }
    return speed;
}
// Motion blur the take would record (B-18): the requested samples stepped down
// to the engine-rate cap; 1 when fixed-step is off or the Players layer is on.
// Mirrors dolly/gui.py effective_shutter_samples.
std::uint32_t export_shutter_samples(const EditorSnapshot& s) noexcept {
    if (!s.video_fixed_step || s.video_layer_players || s.video_shutter_samples <= 1)
        return 1;
    return shutter::limit_samples(s.video_fps, export_min_speed(s), s.video_shutter_samples,
                                  s.video_shutter_angle);
}
std::uint32_t export_shutter_sub_steps(const EditorSnapshot& s) noexcept {
    return shutter::plan(export_shutter_samples(s), s.video_shutter_angle).sub_steps;
}
constexpr double speeds[]{.05, .1, .25, .5, 1, 2, 4};
const char* speed_labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
int nearest(double v, const double* items, int count) {
    int n = 0;
    for (int i = 1; i < count; ++i)
        if (std::abs(v - items[i]) < std::abs(v - items[n]))
            n = i;
    return n;
}
// Studio deck: open a colour popup beside the drawer (avoiding left/right Studio
// columns in 2D), falling back cleanly above the drawer if both sides are busy.
void studio_popup_beside(const ImVec4& drawer, const ImVec4& left_col, const ImVec4& right_col,
                         const ImRect& swatch, float pw, float ph, float scale, float& px,
                         float& py) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float margin = 4 * scale;
    const float gap = 8 * scale;
    auto hits = [&](float x, float y, const ImVec4& r) {
        return r.z > r.x + 1.0f && r.w > r.y + 1.0f && x < r.z + 2.0f * scale &&
               x + pw > r.x - 2.0f * scale && y < r.w + 2.0f * scale &&
               y + ph > r.y - 2.0f * scale;
    };
    const float py0 =
        std::clamp(swatch.Min.y - 12 * scale, drawer.y, std::max(drawer.y, drawer.w - ph));
    const float rx = drawer.z + gap;
    if (rx + pw <= display.x - margin) {
        if (!hits(rx, py0, right_col)) {
            px = rx;
            py = py0;
            return;
        }
        const float below_right = std::max(py0, right_col.w + gap);
        if (below_right + ph <= display.y - margin && !hits(rx, below_right, right_col)) {
            px = rx;
            py = below_right;
            return;
        }
    }
    const float lx = drawer.x - gap - pw;
    if (lx >= margin) {
        if (!hits(lx, py0, left_col)) {
            px = lx;
            py = py0;
            return;
        }
        const float below_left = std::max(py0, left_col.w + gap);
        if (below_left + ph <= display.y - margin && !hits(lx, below_left, left_col)) {
            px = lx;
            py = below_left;
            return;
        }
    }
    const float ay = drawer.y - gap - ph;
    if (ay >= margin) {
        const float ax = std::clamp(swatch.Min.x, drawer.x, std::max(drawer.x, drawer.z - pw));
        px = std::clamp(ax, margin, std::max(margin, display.x - pw - margin));
        py = ay;
    }
}
void split() {
    k::VGap(15);
    k::Divider();
    k::VGap(15);
}
std::string binding(EditorAction action, const char* fallback = "") {
    auto b = editor_binding_snapshot(action);
    if (!b.vk)
        return fallback;
    std::string text;
    if (b.modifiers & 1)
        text += "Ctrl+";
    if (b.modifiers & 2)
        text += "Alt+";
    if (b.modifiers & 4)
        text += "Shift+";
    char name[48]{};
    LONG scan = MapVirtualKeyW(b.vk, MAPVK_VK_TO_VSC) << 16;
    if (b.vk >= VK_PRIOR && b.vk <= VK_DOWN)
        scan |= 1 << 24;
    GetKeyNameTextA(scan, name, sizeof(name));
    text += name;
    return text;
}
bool row_dropdown(const char* label, const char* id, int* value, const char* const* items,
                  int count, bool off = false, float indent = 0, float label_width = 84) {
    k::BeginRow(34, 10);
    k::HGap(indent);
    k::Label(label, label_width);
    bool changed = k::Dropdown(id, value, items, count, 0, off);
    k::EndRow();
    return changed;
}
// Truncate a catalog label to the width a tile actually has. Cuts whole UTF-8
// code points so a display name with "Â·" never renders a broken glyph.
std::string sandbox_fit(std::string_view text, float width_design,
                        k::Role role = k::Role::Small) {
    std::string fitted(text);
    if (fitted.size() > 512)
        fitted.resize(512);
    while (!fitted.empty() && k::TextWidth(fitted.c_str(), role) > width_design) {
        fitted.pop_back();
        while (!fitted.empty() && (static_cast<unsigned char>(fitted.back()) & 0xC0) == 0x80)
            fitted.pop_back();
    }
    return fitted;
}
// A five-point star, drawn as a bounded triangle fan. Kara uses a single flat
// glyph: gold when favorited, a muted outline while hovered.
void sandbox_star(ImDrawList* dl, ImVec2 centre, float radius, ImU32 colour, bool filled,
                  float thickness) {
    std::array<ImVec2, 10> points{};
    for (int index = 0; index < 10; ++index) {
        const float angle = -1.5707963267948966f + float(index) * 0.6283185307179586f;
        const float r = index % 2 ? radius * 0.45f : radius;
        points[std::size_t(index)] =
            ImVec2(centre.x + std::cos(angle) * r, centre.y + std::sin(angle) * r);
    }
    if (filled) {
        for (int index = 0; index < 10; ++index)
            dl->AddTriangleFilled(centre, points[std::size_t(index)],
                                  points[std::size_t((index + 1) % 10)], colour);
    } else {
        dl->AddPolyline(points.data(), 10, colour, ImDrawFlags_Closed, thickness);
    }
}
// Same view the guides and the Object Picker use: ImGui coordinates are in
// DisplaySize space. A drawer tile drop and a viewport gizmo must agree on it.
VisualizationView scene_view(const EditorSnapshot& state) {
    VisualizationView view{};
    view.pose = state.pose;
    view.horizontal_fov = state.horizontal_fov;
    view.width = double(ImGui::GetIO().DisplaySize.x);
    view.height = double(ImGui::GetIO().DisplaySize.y);
    view.near_plane = 1;
    return view;
}
bool scene_place(const EditorSnapshot& state, const SandboxUiState& sandbox, ImVec2 screen,
                 std::array<double, 3>& point) {
    if (!state.ready || state.horizontal_fov <= 1)
        return false;
    const auto view = scene_view(state);
    const PlaceMode mode = sandbox.ground ? PlaceMode::Ground : PlaceMode::Distance;
    double plane_z = 0.0;
    if (sandbox.ground) {
        float map_z = 0.0f;
        if (weather_runtime::ground_height_at(float(view.pose[0]), float(view.pose[1]),
                                              float(view.pose[2]), map_z)) {
            plane_z = double(map_z);
        } else if (view.pose[2] <= 0.0 || view.pose[2] > 512.0) {
            plane_z = view.pose[2] - 128.0;
        }
    }
    if (!object_place_view(view, screen.x, screen.y, mode, sandbox.place_distance, plane_z,
                           point))
        return false;
    if (sandbox.ground) {
        for (int step = 0; step < 3; ++step) {
            float hit_z = 0.0f;
            if (!weather_runtime::ground_height_at(float(point[0]), float(point[1]),
                                                   float(view.pose[2]), hit_z))
                break;
            if (std::abs(double(hit_z) - point[2]) < 1.0)
                break;
            std::array<double, 3> refined{};
            if (!object_place_view(view, screen.x, screen.y, PlaceMode::Ground, 600.0,
                                   double(hit_z), refined))
                break;
            point = refined;
        }
    }
    if (sandbox.snap_grid)
        object_snap_point(point, 16.0);
    return true;
}
void scene_send_place(RailDesignState& d, const SandboxUiState& sandbox, const EditorSnapshot& state,
                      ImVec2 screen, int kind, std::uint32_t id) {
    std::array<double, 3> point{};
    if (!scene_place(state, sandbox, screen, point))
        return;
    CameraPose pose{};
    pose[0] = point[0];
    pose[1] = point[1];
    pose[2] = point[2];
    d.send(kind ? EditorAction::SceneSandboxPlaceLight : EditorAction::SceneSandboxPlaceProp,
           double(id), &pose);
}
// The SceneSandboxSetFlags word for `item` with its visibility, shadows and
// Players matte replaced: the derived light / plume bits and a light's
// Volumetric fog ride along unchanged.
double scene_flag_word(const ss::Item& item, bool visible, bool shadows, bool players,
                       bool volumetric_fog, bool attach_camera, bool natural_falloff) {
    return double((visible ? ss::kRowVisible : 0u) | (shadows ? ss::kRowShadows : 0u) |
                  (players ? ss::kRowPlayers : 0u) | (item.is_light ? ss::kRowLight : 0u) |
                  (item.plume() ? ss::kRowPlume : 0u) |
                  (item.fog_volume() ? ss::kRowFogVolume : 0u) |
                  (item.is_light && volumetric_fog ? ss::kRowVolumetricFog : 0u) |
                  (item.is_light && attach_camera ? ss::kRowAttachCamera : 0u) |
                  (item.is_light && natural_falloff ? ss::kRowNaturalFalloff : 0u));
}
double scene_flag_word(const ss::Item& item, bool visible, bool shadows, bool players,
                       bool volumetric_fog) {
    return scene_flag_word(item, visible, shadows, players, volumetric_fog, item.attach_camera(),
                           item.natural_falloff());
}
double scene_flag_word(const ss::Item& item, bool visible, bool shadows, bool players) {
    return scene_flag_word(item, visible, shadows, players, item.volumetric_fog(),
                           item.attach_camera(), item.natural_falloff());
}
// How many volumetric plumes `scene` holds (the Scene drawer's N / 16).
unsigned scene_plume_count(const SceneSandboxConfig& scene, unsigned count) {
    unsigned plumes = 0;
    for (unsigned index = 0; index < count; ++index)
        plumes += scene.items[index].plume() ? 1u : 0u;
    return plumes;
}
unsigned scene_fog_volume_count(const SceneSandboxConfig& scene, unsigned count) {
    unsigned vols = 0;
    for (unsigned index = 0; index < count; ++index)
        vols += scene.items[index].fog_volume() ? 1u : 0u;
    return vols;
}
}  // namespace

// ---- Stage drawers (Scene, Library, Weather, FX, Rig): the prototype's drawer-level looks ---------------------------
// Kara's prototype styles a few things per drawer (overlay/drawers/*.js) that the kit draws one way for all: these are
// those looks, for the Stage drawers only. They draw with kit widgets and tokens; the ids are the kit's, so tests and
// keyboard activation find the same items.

// weather.js .wx-tabs / fx.js .fx-tabs: the kit's segmented box, but every item is its name plus `pad` each side and the
// spare width is shared evenly (flex 1 1 auto); the selected item is not wider. The fill glides on the kit's thumb
// spring (T .20, z .9). Ids as k::Segmented: PushID(id), then the item index.
bool stage_hug_segmented(const char* id, int* current, const char* const* labels, int count,
                         float w, float pad, bool disabled) {
    if (!labels || count <= 0)
        return false;
    const float s = k::Scale();
    const float row_h = k::RowHeight();
    const float bh = row_h > 0.0f ? std::min(34.0f, row_h) : 34.0f;
    const ImRect r = k::Place(w, bh);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (disabled)
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
    dl->AddRectFilled(r.Min, r.Max, t::U32(t::bg_field), 6.0f * s);
    dl->AddRect(ImVec2(r.Min.x + 0.5f * s - 0.5f, r.Min.y + 0.5f * s - 0.5f),
                ImVec2(r.Max.x - 0.5f * s + 0.5f, r.Max.y - 0.5f * s + 0.5f),
                t::U32(t::border_chip), 6.0f * s - 0.5f * s, 0, s);
    const int n = std::min(count, 16);
    const float inset = 3.0f * s, gap = 2.0f * s;
    const float inner = std::max(1.0f, r.GetWidth() - 2.0f * inset - gap * float(n - 1));
    float natural[16]{}, total = 0.0f;
    for (int i = 0; i < n; ++i) {
        natural[i] = (k::TextWidth(labels[i], k::Role::Body) + 2.0f * pad) * s;
        total += natural[i];
    }
    float cx[16]{}, cw[16]{};
    if (total <= inner) {
        const float spare = (inner - total) / float(n);
        for (int i = 0; i < n; ++i)
            cw[i] = natural[i] + spare;
    } else {
        // Too narrow for every name with its padding (the FX browser's seven categories in the
        // 265 px Preview column): the padding gives way first, down to 2 px a side; then only the
        // longest names give way, equally, and are cut with an ellipsis (short names stay whole).
        float tight[16]{}, tight_total = 0.0f, text_total = 0.0f;
        for (int i = 0; i < n; ++i) {
            const float tw = k::TextWidth(labels[i], k::Role::Body) * s;
            text_total += tw;
            tight[i] = tw + 4.0f * s;
            tight_total += tight[i];
        }
        if (tight_total <= inner) {
            const float each = (inner - text_total) / float(n);
            for (int i = 0; i < n; ++i)
                cw[i] = tight[i] - 4.0f * s + each;
        } else {
            float sorted[16]{};
            std::copy(tight, tight + n, sorted);
            std::sort(sorted, sorted + n);
            float left = inner, cap = sorted[n - 1];
            for (int i = 0; i < n; ++i) {
                if (sorted[i] * float(n - i) > left) {
                    cap = left / float(n - i);
                    break;
                }
                left -= sorted[i];
            }
            for (int i = 0; i < n; ++i)
                cw[i] = std::min(tight[i], cap);
        }
    }
    {
        float x = r.Min.x + inset;
        for (int i = 0; i < n; ++i) {
            cx[i] = x;
            x += cw[i] + gap;
        }
    }
    const int active = (current && *current >= 0 && *current < n) ? *current : 0;
    ImGui::PushID(id);
    // The fill rides from the old item to the new one (x and width) on the thumb spring.
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID last_key = ImGui::GetID("##hseg_last");
    const ImGuiID x_key = ImGui::GetID("##hseg_x"), xv_key = ImGui::GetID("##hseg_xv");
    const ImGuiID w_key = ImGui::GetID("##hseg_w"), wv_key = ImGui::GetID("##hseg_wv");
    const int last = st->GetInt(last_key, active);
    float off_x = st->GetFloat(x_key, 0.0f), vel_x = st->GetFloat(xv_key, 0.0f);
    float off_w = st->GetFloat(w_key, 0.0f), vel_w = st->GetFloat(wv_key, 0.0f);
    if (last != active && last >= 0 && last < n) {
        off_x = (cx[last] + off_x) - cx[active];
        off_w = (cw[last] + off_w) - cw[active];
    }
    st->SetInt(last_key, active);
    auto spring = [](float& x, float& v, float dt) {
        dt = std::clamp(dt, 0.0f, 0.05f);
        const float omega = 6.2831853f / 0.20f;
        while (dt > 0.0f) {
            const float h = std::min(dt, 1.0f / 480.0f);
            v += (-omega * omega * x - 2.0f * 0.9f * omega * v) * h;
            x += v * h;
            dt -= h;
        }
        if (std::abs(x) < 0.25f && std::abs(v) < 2.0f)
            x = v = 0.0f;
    };
    const float dt = ImGui::GetIO().DeltaTime;
    spring(off_x, vel_x, dt);
    spring(off_w, vel_w, dt);
    st->SetFloat(x_key, off_x);
    st->SetFloat(xv_key, vel_x);
    st->SetFloat(w_key, off_w);
    st->SetFloat(wv_key, vel_w);
    const float tw_now = std::max(4.0f * s, cw[active] + off_w);
    const float tx = std::clamp(cx[active] + off_x, cx[0], cx[n - 1] + cw[n - 1] - tw_now);
    dl->AddRectFilled(ImVec2(tx, r.Min.y + inset), ImVec2(tx + tw_now, r.Max.y - inset),
                      t::U32(t::button_default), 4.0f * s);
    bool changed = false;
    for (int i = 0; i < n; ++i) {
        const ImRect cell(ImVec2(cx[i], r.Min.y + inset), ImVec2(cx[i] + cw[i], r.Max.y - inset));
        const ImGuiID cid = ImGui::GetID(i);
        bool hov = false, held = false;
        if (ImGui::ItemAdd(cell, cid)) {
            const bool inert = disabled || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
            if (!inert && ImGui::ButtonBehavior(cell, cid, &hov, &held) && current &&
                *current != i) {
                *current = i;
                changed = true;
            }
            if (hov && !inert)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const k::HoverPress hp = k::HoverT(cid, !disabled && hov, false);
        const bool sel = i == active;
        const ImVec4 ink = sel ? t::text_primary
                           : disabled ? t::text_muted
                                      : t::Mix(t::text_muted, t::text_hover, hp.hover);
        const float room = cell.GetWidth() - 4.0f * s;
        const float text_w = std::min(k::TextWidth(labels[i], k::Role::Body) * s, room);
        k::PaintFit(dl, k::Role::Body, labels[i],
                    ImVec2(std::floor(cell.Min.x + (cell.GetWidth() - text_w) * 0.5f),
                           cell.Min.y + (cell.GetHeight() - 18.0f * s) * 0.5f),
                    18.0f, t::U32(ink), room);
    }
    ImGui::PopID();
    if (disabled)
        ImGui::PopStyleVar();
    return changed;
}

// The prototype's divider between two Stage sections (scene.js / weather.js: the field stroke #29292D; the kit's
// Divider is the quieter #161616), and the section pitch around it (.dl-col gap 20, divider, 20).
void stage_divider() {
    const ImRect r = k::Place(0.0f, 1.0f);
    ImGui::GetWindowDrawList()->AddRectFilled(r.Min, r.Max, t::U32(t::border_default));
}
void stage_split() {
    k::VGap(20);
    stage_divider();
    k::VGap(20);
}
// rig.js Pose sections: 20 between a title and the divider, 20 after it; the kit's section row is 24 tall with
// its 18 px title 3 down, so 17 on each side of the (#161616) divider.
void rig_split() {
    k::VGap(17);
    k::Divider();
    k::VGap(17);
}

// kit.js slider with a labelWidth / trackWidth (weather.js 74 / 212, scene.js 86 / 220, rig.js 86 / 230): the label
// box (its 8 px right padding included), the 12 px track, the value right-aligned in what is left. Same ids and
// readout as f::SliderLine (PushID(label), "##slider", "##value").
f::Edit stage_slider(const char* label, float* v, float lo, float hi, const char* fmt,
                     float label_w, float track_w, const f::SliderOpts& o = f::SliderOpts{}) {
    k::BeginRow(18.0f, 0.0f);
    k::Text(label, o.disabled ? t::text_dim : t::text_muted, k::Role::Body, 18.0f, label_w);
    const float value_w = std::max(30.0f, k::Avail() - track_w);
    const f::Edit e = f::SliderValue(label, v, lo, hi, std::min(track_w, k::Avail() - 30.0f), fmt,
                                     value_w, t::text_primary, o);
    k::EndRow();
    return e;
}

// The kit's 16 px reset glyph (kit.js icons 'reset': two arcs of r 5.4 around the middle, each with its corner arrow).
void stage_reset_glyph(ImDrawList* dl, ImVec2 top_left, float s, ImU32 col) {
    const ImVec2 c(top_left.x + 8.0f * s, top_left.y + 8.0f * s);
    const float r = 5.37f * s, w = 1.0f * s;
    dl->PathArcTo(c, r, -0.125f, -2.76f, 14);
    dl->PathStroke(col, ImDrawFlags_None, w);
    dl->PathArcTo(c, r, 3.017f, 0.38f, 14);
    dl->PathStroke(col, ImDrawFlags_None, w);
    auto pt = [&](float x, float y) { return ImVec2(top_left.x + x * s, top_left.y + y * s); };
    dl->AddLine(pt(2.67f, 3.33f), pt(2.67f, 6.0f), col, w);
    dl->AddLine(pt(2.67f, 6.0f), pt(5.33f, 6.0f), col, w);
    dl->AddLine(pt(13.33f, 12.67f), pt(13.33f, 10.0f), col, w);
    dl->AddLine(pt(13.33f, 10.0f), pt(10.67f, 10.0f), col, w);
}

// kit.toolbarButton({ icon: 'reset', tone: 'quiet' }) (.dk-tbtn--quiet): the 16 px glyph, 8 px, the label in Inter 500
// 12 / 15, #A6A6A6 (white on hover), no fill, 28 tall, hugging. Same id as k::Button(label). Returns true when clicked.
bool stage_reset_button(const char* label, bool disabled) {
    const float s = k::Scale();
    const char* end = ImGui::FindRenderedTextEnd(label);
    const std::string text(label, end);
    const float w = std::ceil(16.0f + 8.0f + k::TextWidth(text.c_str(), k::Role::BodyMedium));
    const ImRect r = k::Place(w, 28.0f);
    const ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    const bool inert = disabled || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
    if (!inert)
        pressed = ImGui::ButtonBehavior(r, id, &hov, &held);
    if (hov && !inert)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const k::HoverPress hp = k::HoverT(id, !inert && hov, !inert && held);
    const ImVec4 ink = disabled ? t::icon_disabled
                                : t::Mix(t::text_muted, t::text_primary, std::max(hp.hover, hp.press));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = (r.Min.y + r.Max.y) * 0.5f;
    stage_reset_glyph(dl, ImVec2(r.Min.x, std::round(cy - 8.0f * s)), s, t::U32(ink));
    k::PaintText(dl, k::Role::BodyMedium, text.c_str(), ImVec2(r.Min.x + 24.0f * s, cy - 7.5f * s),
                 15.0f, t::U32(ink));
    return pressed;
}

// kit.iconButton({ icon: 'reset' }) (.dk-ibtn): 28 x 28, no fill, the 16 px glyph in #A6A6A6, white under the mouse;
// `tip` on hover. Same id as k::Button(label).
bool stage_icon_reset(const char* label, const char* tip, bool disabled = false) {
    const float s = k::Scale();
    const ImRect r = k::Place(28.0f, 28.0f);
    const ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    const bool inert = disabled || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
    if (!inert)
        pressed = ImGui::ButtonBehavior(r, id, &hov, &held);
    else
        hov = ImGui::IsItemHovered();
    if (hov && !inert)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hov && tip)
        k::ShowTooltip(tip);
    const k::HoverPress hp = k::HoverT(id, !inert && hov, !inert && held);
    const ImVec4 ink = disabled ? t::icon_disabled
                                : t::Mix(t::text_muted, t::text_primary, std::max(hp.hover, hp.press));
    stage_reset_glyph(ImGui::GetWindowDrawList(),
                      ImVec2(std::round(r.Min.x + 6.0f * s), std::round(r.Min.y + 6.0f * s)), s,
                      t::U32(ink));
    return pressed;
}

// kit-color.js colour field (.dk-swatch): 34 tall, #0E0E0E + 1 px #29292D, radius 6, padding 0 12 0 10, a 16 px chip
// (radius 3, 25 % white inner rim), 8 px, the hex without # in Inter 400 12 white; it hugs. Paints at `r` (screen px).
float stage_colour_field_width(const char* hex) {
    return std::ceil(1.0f + 10.0f + 16.0f + 8.0f + k::TextWidth(hex, k::Role::Body) + 12.0f + 1.0f);
}
void stage_colour_field(ImDrawList* dl, const ImRect& r, const ImVec4& colour, const char* hex) {
    const float s = k::Scale();
    dl->AddRectFilled(r.Min, r.Max, t::U32(t::bg_field), 6.0f * s);
    dl->AddRect(ImVec2(r.Min.x + 0.5f * s - 0.5f, r.Min.y + 0.5f * s - 0.5f),
                ImVec2(r.Max.x - 0.5f * s + 0.5f, r.Max.y - 0.5f * s + 0.5f),
                t::U32(t::border_default), 5.5f * s, 0, s);
    const ImVec2 c0(std::round(r.Min.x + 11.0f * s), std::round((r.Min.y + r.Max.y) * 0.5f - 8.0f * s));
    const ImVec2 c1(c0.x + 16.0f * s, c0.y + 16.0f * s);
    dl->AddRectFilled(c0, c1, t::U32(ImVec4(colour.x, colour.y, colour.z, 1.0f)), 3.0f * s);
    dl->AddRect(c0, c1, IM_COL32(255, 255, 255, 64), 3.0f * s, 0, s);
    k::PaintText(dl, k::Role::Body, hex, ImVec2(c1.x + 8.0f * s, (r.Min.y + r.Max.y) * 0.5f - 9.0f * s),
                 18.0f, t::U32(t::text_primary));
}

// kit.js checkbox with `info`: the box and its name, 6 px, the 13 px (i) that carries the tooltip.
bool stage_check_info(const char* label, bool* v, const char* info, bool disabled) {
    k::BeginRow(18.0f, 4.5f);
    const bool changed = k::Checkbox(label, v, disabled);
    // A "###" label keeps its id when its wording changes; the (i) takes the part after the
    // "###" so it never shares the checkbox's id.
    const char* stable = std::strstr(label, "###");
    char id[96];
    std::snprintf(id, sizeof(id), "##info-%s", stable ? stable + 3 : label);
    k::InfoButton(id, info);
    k::EndRow();
    return changed;
}

namespace {
// Rig drawer pieces. Angles snap to 15 degrees with Alt, Ctrl is fine and
// Shift fast (the kit's unified scrub keys); right-click resets a slider to
// the rest pose and a double-click on its value types one.
f::SliderOpts rig_angle_opts() {
    f::SliderOpts opt = f::Resets(0);
    opt.snapStep = 15;
    return opt;
}
// Region filter labels in the Rig drawer's order: All first. Index 0 maps to
// rig::Region::Count ("All": the main control bones and each appendage's
// root), 1..8 to the regions.
constexpr const char* kRigRegionLabels[]{"All",   "Head",  "Torso",  "L Arm", "R Arm",
                                         "L Leg", "R Leg", "Extras", "Other"};
static_assert(std::size(kRigRegionLabels) == std::size_t(rig::Region::Count) + 1,
              "One label per region plus All");
// Quick pose groups: Head & spine, Arms, Legs (6 + 6 + 4 of the 16 controls).
struct QuickGroup {
    const char* label;
    rig::Control controls[6];
    int count;
};
constexpr QuickGroup kQuickGroups[]{
    {"Head & spine##rig-quick-0",
     {rig::Control::HeadPitch, rig::Control::HeadYaw, rig::Control::HeadRoll,
      rig::Control::SpineBend, rig::Control::SpineTwist, rig::Control::SpineLean},
     6},
    {"Arms##rig-quick-1",
     {rig::Control::ArmRaiseL, rig::Control::ArmSwingL, rig::Control::ArmRaiseR,
      rig::Control::ArmSwingR, rig::Control::ElbowL, rig::Control::ElbowR},
     6},
    {"Legs##rig-quick-2",
     {rig::Control::LegStrideL, rig::Control::LegStrideR, rig::Control::KneeL,
      rig::Control::KneeR},
     4},
};
static_assert(6 + 6 + 4 == rig::kControlCount, "Every quick control sits in one group");
// The animator's Root group's slot in SandboxUiState::quick_open.
constexpr int kQuickRootGroup = 3;

// One collapsed-by-default Quick pose group with its dim "2 posed" summary.
void rig_quick_group(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                     unsigned selected_index, const scene_sandbox_runtime::RigInfo* info,
                     const rig::Pose* pose, int group) {
    const QuickGroup& meta_group = kQuickGroups[group];
    const std::uint32_t mask = info ? info->control_mask : ~0u;
    int posed = 0, offered = 0;
    for (int at = 0; at < meta_group.count; ++at) {
        const auto index = std::size_t(meta_group.controls[at]);
        if (!(mask & (1u << index)))
            continue;
        ++offered;
        if (pose && pose->controls[index] != 0.0f)
            ++posed;
    }
    // Only a count worth reading: nothing for a group at rest.
    char summary[32]{};
    if (!offered)
        std::snprintf(summary, sizeof(summary), "Not on this rig");
    else if (posed)
        std::snprintf(summary, sizeof(summary), "%d posed", posed);
    k::BeginRow(18, 6);
    // An accordion: opening one group closes the other two.
    if (k::Disclosure(meta_group.label, &sandbox.quick_open[group]) &&
        sandbox.quick_open[group])
        for (int other = 0; other < 4; ++other)
            if (other != group)
                sandbox.quick_open[other] = false;
    if (summary[0]) {
        const float width = std::ceil(k::TextWidth(summary, k::Role::Small));
        k::Spring(width);
        k::Text(summary, t::text_dim, k::Role::Small, 18, width);
    }
    k::EndRow();
    if (!sandbox.quick_open[group])
        return;
    k::VGap(8);
    for (int at = 0; at < meta_group.count; ++at) {
        const auto index = std::size_t(meta_group.controls[at]);
        if (!(mask & (1u << index)))
            continue;
        const auto& meta = rig::control_info(rig::Control(index));
        char label[96];
        std::snprintf(label, sizeof(label), "%s###rig-%u-c%zu", meta.label, item.uid, index);
        auto& n = d.scene_number(label, pose ? pose->controls[index] : 0.0);
        float value = float(n.value);
        auto e = stage_slider(label, &value, meta.min_deg, meta.max_deg, "%.0f\xC2\xB0", 86, 230,
                               rig_angle_opts());
        n.value = value;
        n.active = e.active;
        const double now = ImGui::GetTime();
        if ((e.changed || e.released) && !d.measuring &&
            (e.released || now - n.sent_at >= 0.03)) {
            CameraPose p{};
            p[0] = double(index);
            p[1] = n.value;
            if (d.send(EditorAction::SceneSandboxRigControl, selected_index, &p)) {
                n.sent_at = now;
                n.streaming = true;
                n.pending_until = now + 0.6;
            }
        }
        k::VGap(10);
    }
}

// The animator's Root group at the top of Quick pose: X / Y / Z translation
// and Pitch / Yaw / Roll of the whole rig on top of the object's transform,
// collapsed by default with a dim summary while it is moved. Every edit
// carries all six values; a slider drag merges into one Undo step per
// character (like every Rig slider) and Reset Root is its own step. Pose keys
// capture it like any pose layer, and game clips never drive it.
void rig_root_group(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                    unsigned selected_index, const rig::Pose* pose) {
    const std::array<float, 3> zero{};
    const auto& position = pose ? pose->root_pos : zero;
    const auto& rotation = pose ? pose->root_rot : zero;
    const bool moved = position != zero, turned = rotation != zero;
    const char* summary = moved && turned ? "Moved \xC2\xB7 turned"
                          : moved         ? "Moved"
                          : turned        ? "Turned"
                                          : "";
    k::BeginRow(18, 6);
    if (k::Disclosure("Root##rig-quick-root", &sandbox.quick_open[kQuickRootGroup]) &&
        sandbox.quick_open[kQuickRootGroup])
        for (int other = 0; other < 4; ++other)
            if (other != kQuickRootGroup)
                sandbox.quick_open[other] = false;
    if (summary[0]) {
        const float width = std::ceil(k::TextWidth(summary, k::Role::Small));
        k::Spring(width);
        k::Text(summary, t::text_dim, k::Role::Small, 18, width);
    }
    k::EndRow();
    if (!sandbox.quick_open[kQuickRootGroup])
        return;
    k::VGap(8);
    struct Channel {
        const char* label;
        float published;
        float limit;
        const char* fmt;
    };
    const Channel channels[6]{
        {"X", position[0], rig::kRootPositionLimit, "%.1f"},
        {"Y", position[1], rig::kRootPositionLimit, "%.1f"},
        {"Z", position[2], rig::kRootPositionLimit, "%.1f"},
        {"Pitch", rotation[0], rig::kRootAngleLimit, "%.0f\xC2\xB0"},
        {"Yaw", rotation[1], rig::kRootAngleLimit, "%.0f\xC2\xB0"},
        {"Roll", rotation[2], rig::kRootAngleLimit, "%.0f\xC2\xB0"},
    };
    RailDesignState::Number* numbers[6]{};
    bool send_now = false;
    const double now = ImGui::GetTime();
    for (int at = 0; at < 6; ++at) {
        const Channel& channel = channels[at];
        char label[96];
        std::snprintf(label, sizeof(label), "%s###rig-%u-root%d", channel.label, item.uid, at);
        auto& n = d.scene_number(label, double(channel.published));
        numbers[at] = &n;
        float value = float(n.value);
        f::SliderOpts opt = f::Resets(0);
        if (at >= 3)
            opt.snapStep = 15;
        auto e = stage_slider(label, &value, -channel.limit, channel.limit, channel.fmt, 86, 230,
                               opt);
        n.value = value;
        n.active = e.active;
        if ((e.changed || e.released) && !d.measuring &&
            (e.released || now - n.sent_at >= 0.03))
            send_now = true;
        k::VGap(10);
    }
    const bool resettable = moved || turned;
    k::BeginRow(30, 4);
    k::Spring(std::ceil(k::TextWidth("Reset Root")) + 26);
    const bool reset_clicked = k::Button("Reset Root##rig-root-reset",
                                         std::ceil(k::TextWidth("Reset Root")) + 26,
                                         k::Btn::Secondary, !resettable);
    k::EndRow();
    if (reset_clicked && !d.measuring) {
        for (auto* n : numbers)
            n->value = 0.0;
        send_now = true;
    }
    if (send_now) {
        CameraPose p{};
        // Slider frames merge into one Undo step; Reset Root stands alone.
        p[0] = double(reset_clicked ? rig::kDetailRoot : rig::kDetailRootMerge);
        for (int at = 0; at < 6; ++at)
            p[std::size_t(at) + 1] = numbers[at]->value;
        if (d.send(EditorAction::SceneSandboxRigDetail, selected_index, &p)) {
            for (auto* n : numbers) {
                n->sent_at = now;
                n->streaming = true;
                n->pending_until = now + 0.6;
            }
        }
    }
}

// Selected bone card: Region, Bone and its Pitch / Yaw / Roll, plus Reset
// bone. While a rotate ring turns this bone the sliders show its live angles
// (and the committed ones until the publication catches up).
void rig_bone_card(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                   unsigned selected_index, const scene_sandbox_runtime::RigInfo* info,
                   const rig::Pose* pose) {
    if (!info) {
        k::Notice(editor_snapshot().stage ? "Bones list once the character is live on the stage."
                                          : "Bones list once the character is live in the replay.");
        return;
    }
    int region = sandbox.rig_region >= int(rig::Region::Count) || sandbox.rig_region < 0
                     ? 0
                     : sandbox.rig_region + 1;
    // rig.js Selected bone: one row, [Region (10) dropdown] ... [Bone (10) dropdown], each
    // dropdown hugging its value (13, value, 10, the 8 px chevron, 13).
    auto hug_dropdown = [](const char* value) {
        return std::ceil(k::TextWidth(value, k::Role::BodyMedium) + 44.0f);
    };
    k::BeginRow(34, 10);
    k::Label("Region");
    if (k::Dropdown("##sandbox-rig-region", &region, kRigRegionLabels,
                    int(std::size(kRigRegionLabels)),
                    hug_dropdown(kRigRegionLabels[std::clamp(
                        region, 0, int(std::size(kRigRegionLabels)) - 1)])))
        sandbox.rig_bone_key = 0;
    sandbox.rig_region = region == 0 ? int(rig::Region::Count) : region - 1;
    // Helpers (IK targets, attachments, cloth) only show under Other; All
    // lists one body's main chain plus each appendage's root (a rider's or a
    // lower body's limbs stay in their regions); Extras lists wings, tails,
    // hair, capes, props and companions.
    std::vector<int> bones;
    std::vector<const char*> names;
    const std::size_t known = std::min(info->names.size(), info->classes.size());
    for (std::size_t bone = 0; bone < known; ++bone) {
        const auto& cls = info->classes[bone];
        if (sandbox.rig_region == int(rig::Region::Count)) {
            if (!rig::all_bone(info->classes, info->parents, bone))
                continue;
        } else if (int(cls.region) != sandbox.rig_region ||
                   (cls.helper && cls.region != rig::Region::Other)) {
            continue;
        }
        bones.push_back(int(bone));
        names.push_back(info->names[bone].c_str());
    }
    if (bones.empty()) {
        k::EndRow();
        k::VGap(10);
        sandbox.rig_bone_key = 0;
        f::Wrapped("No bones in this region.", t::text_dim, k::Role::Small);
        return;
    }
    int current = 0;
    for (std::size_t index = 0; index < bones.size(); ++index)
        if (rig::bone_key(names[index]) == sandbox.rig_bone_key)
            current = int(index);
    {
        const float bone_w = std::min(hug_dropdown(names[current]),
                                      std::max(80.0f, k::Avail() - k::TextWidth("Bone") - 20.0f));
        k::Spring(k::TextWidth("Bone") + 10.0f + bone_w);
        k::Label("Bone");
        const int picked = f::Combo("##sandbox-rig-bone", current, names.data(),
                                    int(names.size()), names[current], bone_w);
        if (picked >= 0)
            current = picked;
    }
    k::EndRow();
    const std::uint32_t key = rig::bone_key(names[current]);
    sandbox.rig_bone_key = key;
    const std::size_t picked_bone = std::size_t(bones[std::size_t(current)]);
    if (picked_bone < info->constrained.size() && info->constrained[picked_bone]) {
        k::VGap(4);
        f::Wrapped("Follows its driver bone (model constraint); your turn adds on top.",
                   t::text_dim, k::Role::Small);
    }
    const rig::BoneAngles* published = pose ? pose->find(key) : nullptr;
    rig::BoneAngles shown = published ? *published : rig::BoneAngles{};
    const auto& ring = sandbox.ring;
    if (ring.uid == item.uid && ring.key == key) {
        if (ring.active)
            shown = {ring.live[0], ring.live[1], ring.live[2]};
        else if (ring.override_active)
            shown = {ring.sent_angles[0], ring.sent_angles[1], ring.sent_angles[2]};
    }
    const char* axes[3]{"Pitch", "Yaw", "Roll"};
    const float values[3]{shown.pitch, shown.yaw, shown.roll};
    double edited[3]{};
    bool commit = false;
    bool live_send = false;
    const double now = ImGui::GetTime();
    RailDesignState::Number* axis_nums[3]{};
    k::VGap(15);
    for (int axis = 0; axis < 3; ++axis) {
        char label[64];
        std::snprintf(label, sizeof(label), "%s###rig-%u-b%08x-%d", axes[axis], item.uid, key,
                      axis);
        auto& n = d.scene_number(label, values[axis]);
        axis_nums[axis] = &n;
        float value = float(n.value);
        auto e = stage_slider(label, &value, -rig::kBoneAngleLimit, rig::kBoneAngleLimit,
                               "%.0f\xC2\xB0", 86, 230, rig_angle_opts());
        n.value = value;
        n.active = e.active;
        edited[axis] = n.value;
        if (e.released)
            commit = true;
        else if (e.changed && !d.measuring && now - sandbox.rig_bone_sent_at >= 0.03)
            live_send = true;
        if (axis < 2)
            k::VGap(10);
    }
    if ((commit || live_send) && !d.measuring) {
        CameraPose p{};
        p[0] = double(key);
        p[1] = edited[0];
        p[2] = edited[1];
        p[3] = edited[2];
        if (d.send(EditorAction::SceneSandboxRigBone, selected_index, &p)) {
            sandbox.rig_bone_sent_at = now;
            for (auto* num : axis_nums)
                if (num) {
                    num->streaming = true;
                    num->pending_until = now + 0.6;
                }
        }
    }
    // 0.9.1's Reset bone (not in the prototype): kept, the kit's secondary button, 15 under.
    k::VGap(15);
    k::BeginRow(34, 6);
    if (k::Button("Reset bone##sandbox-rig-bone-reset", k::HUG, k::Btn::Secondary, !published)) {
        CameraPose p{};
        p[0] = double(key);
        d.send(EditorAction::SceneSandboxRigReset, selected_index, &p);
    }
    k::EndRow();
}
}
void OverlayPanel::draw_kara_footer(const EditorSnapshot& s, bool record_action) {
    auto& d = *rail_design_;
    k::BeginRow(30, 8);
    if (k::Button("Stop / restore", k::HUG))
        d.send(EditorAction::Stop);
    const auto stop = binding(EditorAction::Stop, "Backspace");
    k::ShortcutChip(stop.c_str(), 74);
    const auto rec = editor_recording_status();
    if (record_action && editor_recording_locks_cameras(rec.state)) {
        if (k::Button(rec.state == video::State::finalizing ? "Finalizing video..."
                                                            : "Finish recording",
                      140, k::Btn::Primary, rec.state == video::State::finalizing))
            d.send(EditorAction::StopVideo);
    } else if (lite_page_ == 3) {
        if (reshade_available()) {
            if (k::Button("ReShade menu", 118))
                d.send(EditorAction::ReShade);
        } else
            k::Text("ReShade not set", t::text_dim, k::Role::Body, 18, 94);
    } else if (k::Avail() > 240)
        f::Truncated(s.message, k::Avail() - 100, t::text_dim);
    k::Spring(92);
    k::ShortcutChip("F7", 29);
    if (k::Button("Console", k::HUG, k::Btn::Quiet))
        d.send(EditorAction::Console);
    k::EndRow();
}
void OverlayPanel::sync_sandbox_selection(const SceneSandboxConfig& scene, unsigned scene_count,
                                          bool published, double now) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    const unsigned published_selected =
        published && scene.selected != ss::kAllSelected && scene.selected < scene_count
            ? scene.selected
            : ~0u;
    // A click or delete updates the inspector immediately; a lagging
    // publication must not snap it back, and a newer sequence ends the guard.
    if (sandbox.select_pending) {
        if (published_selected == sandbox.selected ||
            (published && sandbox.select_pending_seq &&
             scene.sequence != sandbox.select_pending_seq) ||
            now > sandbox.select_pending_until) {
            sandbox.select_pending = false;
            sandbox.select_pending_seq = 0;
            sandbox.selected = published_selected;
        }
    } else if (sandbox.selected != published_selected) {
        sandbox.selected = published_selected;
    }
    if (sandbox.selected != ~0u && sandbox.selected >= scene_count)
        sandbox.selected = ~0u;
}
namespace {
// ----- Rig drawer Clips page ---------------------------------------------------
namespace sr = scene_sandbox_runtime;
using Clips = SandboxUiState::Clips;
constexpr float kClipRowHeight = 28;
constexpr int kClipListRows = 9;
constexpr double kClipHoverDelay = 0.08;
constexpr const char kClipFavoritesFile[] = "clip_favorites.txt";
constexpr const char kClipFavoritesHeader[] = "DLYCLIPFAV 1";

// clip_favorites.txt: a header line, then one "<8 hex id> <clip path>" per
// favorite. The path is only for people reading the file.
void clip_favorites_load(Clips& clips, const std::string& dir) {
    clips.favorites_dir = dir;
    clips.favorites.clear();
    ++clips.favorites_revision;
    if (dir.empty())
        return;
    std::error_code ec;
    std::ifstream file(std::filesystem::u8path(dir) / kClipFavoritesFile, std::ios::binary);
    std::string line;
    if (!file || !std::getline(file, line))
        return;
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    if (line != kClipFavoritesHeader)
        return;
    while (std::getline(file, line) && clips.favorites.size() < 4096) {
        if (line.size() < 8)
            continue;
        std::uint32_t id = 0;
        bool ok = true;
        for (int at = 0; at < 8 && ok; ++at) {
            const char c = line[std::size_t(at)];
            const int digit = c >= '0' && c <= '9'   ? c - '0'
                              : c >= 'a' && c <= 'f' ? c - 'a' + 10
                              : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                     : -1;
            ok = digit >= 0;
            id = (id << 4) | std::uint32_t(digit < 0 ? 0 : digit);
        }
        if (ok && id && (line.size() == 8 || line[8] == ' ' || line[8] == '\r'))
            clips.favorites.insert(id);
    }
}
void clip_favorites_save(const Clips& clips) {
    if (clips.favorites_dir.empty())
        return;
    try {
        const auto dir = std::filesystem::u8path(clips.favorites_dir);
        std::error_code dir_ec;
        std::filesystem::create_directories(dir, dir_ec);
        const auto target = dir / kClipFavoritesFile;
        auto temp = target;
        temp += ".tmp";
        {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file)
                return;
            file << kClipFavoritesHeader << "\n";
            for (std::uint32_t id : clips.favorites) {
                std::string path;
                if (clips.catalog)
                    for (const auto& row : clips.catalog->rows)
                        if (row.id == id) {
                            path = row.path;
                            break;
                        }
                char hex[12];
                std::snprintf(hex, sizeof(hex), "%08x", id);
                file << hex;
                if (!path.empty())
                    file << ' ' << path;
                file << "\n";
            }
            file.flush();
            if (!file)
                return;
        }
        std::error_code ec;
        std::filesystem::rename(temp, target, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(target, rm_ec);
            ec.clear();
            std::filesystem::rename(temp, target, ec);
            if (ec)
                std::filesystem::remove(temp, rm_ec);
        }
    } catch (...) {
    }
}
void clip_toggle_favorite(Clips& clips, std::uint32_t id) {
    if (!clips.favorites.erase(id))
        clips.favorites.insert(id);
    ++clips.favorites_revision;
    clip_favorites_save(clips);
}

const sr::ClipRow* clip_row(const Clips& clips, std::uint32_t id,
                            const sr::ClipCatalog* fallback = nullptr) {
    if (!id)
        return nullptr;
    if (clips.catalog)
        for (const auto& row : clips.catalog->rows)
            if (row.id == id)
                return &row;
    if (fallback && fallback != clips.catalog.get())
        for (const auto& row : fallback->rows)
            if (row.id == id)
                return &row;
    return nullptr;
}
// The applied clip's display name ("Melee Light A"), cached by id; "Clip"
// until the catalog that knows it has loaded.
const std::string& clip_name(Clips& clips, std::uint32_t id,
                             const sr::ClipCatalog* fallback = nullptr) {
    if (clips.name_id != id || clips.name.empty() || clips.name == "Clip") {
        const sr::ClipRow* row = clip_row(clips, id, fallback);
        clips.name_id = id;
        clips.name = row ? row->name : "Clip";
    }
    return clips.name;
}

// Multi-token search over the row haystacks, then the category; the live
// counts follow the search so the Category list says what each choice holds.
void clip_rebuild(Clips& clips) {
    char key[160];
    std::snprintf(key, sizeof(key), "%d|%s", clips.category, clips.search);
    if (clips.visible_key == key && clips.visible_catalog == clips.catalog.get() &&
        clips.visible_favorites == clips.favorites_revision)
        return;
    clips.visible_key = key;
    clips.visible_catalog = clips.catalog.get();
    clips.visible_favorites = clips.favorites_revision;
    clips.visible.clear();
    std::fill(std::begin(clips.counts), std::end(clips.counts), 0);
    std::vector<std::string> tokens;
    {
        std::string token;
        for (const char* c = clips.search;; ++c) {
            if (!*c || *c == ' ' || *c == '\t') {
                if (!token.empty())
                    tokens.push_back(token);
                token.clear();
                if (!*c)
                    break;
                continue;
            }
            token.push_back(char(std::tolower(static_cast<unsigned char>(*c))));
        }
    }
    if (clips.catalog) {
        const auto& rows = clips.catalog->rows;
        for (std::size_t index = 0; index < rows.size(); ++index) {
            const auto& row = rows[index];
            bool match = true;
            for (const auto& token : tokens)
                if (row.haystack.find(token) == std::string::npos) {
                    match = false;
                    break;
                }
            if (!match)
                continue;
            const bool favorite = clips.favorites.count(row.id) != 0;
            const int category = 2 + std::min<int>(row.category, sr::kClipCategoryCount - 1);
            ++clips.counts[0];
            clips.counts[1] += favorite;
            ++clips.counts[category];
            if (clips.category == 0 || (clips.category == 1 && favorite) ||
                clips.category == category)
                clips.visible.push_back(std::uint32_t(index));
        }
    }
    clips.category_labels.clear();
    for (int index = 0; index < 2 + int(sr::kClipCategoryCount); ++index) {
        const char* label = index == 0   ? "All"
                            : index == 1 ? "Favorites"
                                         : sr::kClipCategoryLabels[index - 2];
        char text[48];
        std::snprintf(text, sizeof(text), "%s (%d)", label, clips.counts[index]);
        clips.category_labels.emplace_back(text);
    }
    if (clips.cursor >= int(clips.visible.size()))
        clips.cursor = clips.visible.empty() ? -1 : int(clips.visible.size()) - 1;
}

// The one place the overlay hands the runtime a clip preview, so it never
// sends the same preview twice and always knows what to clear.
void clip_show_preview(Clips& clips, std::uint32_t uid, std::uint32_t id, float time) {
    if (!uid || !id) {
        if (clips.preview_id)
            sr::clear_clip_preview();
        clips.preview_uid = clips.preview_id = 0;
        clips.preview_time = -1;
        return;
    }
    if (clips.preview_uid == uid && clips.preview_id == id && clips.preview_time == time)
        return;
    sr::set_clip_preview(uid, id, time);
    clips.preview_uid = uid;
    clips.preview_id = id;
    clips.preview_time = time;
}

double clip_flags(bool loop, bool in_place, bool paused) {
    return double((loop ? rig::kClipFlagLoop : 0u) | (in_place ? rig::kClipFlagInPlace : 0u) |
                  (paused ? rig::kClipFlagPaused : 0u));
}
bool clip_send(RailDesignState& d, unsigned selected_index, std::uint32_t id, float time,
               float speed, bool loop, bool in_place, bool paused, bool merge) {
    CameraPose p{};
    p[0] = double(id);
    p[1] = double(std::clamp(time, 0.0f, rig::kClipMaxTime));
    p[2] = double(std::clamp(std::round(speed * 100.0f) / 100.0f, rig::kClipSpeedMin,
                             rig::kClipSpeedMax));
    p[3] = clip_flags(loop, in_place, paused);
    p[4] = merge ? 1.0 : 0.0;
    return d.send(EditorAction::SceneSandboxRigClip, double(selected_index), &p);
}

// "0.42 / 1.40 s"
void clip_time_text(char* out, std::size_t size, float time, float duration) {
    std::snprintf(out, size, "%.2f / %.2f s", double(time), double(duration));
}

// One ~28 px list row: favorite star, name (and owner for another
// character's clip), ADD / LOOP badges and the duration in a fixed column.
// Returns 1 for a click on the row, 2 for a click on its star.
int clip_list_row(const ImRect& rect, const sr::ClipRow& row, bool applied, bool cursor,
                  bool favorite, bool& hovered, bool measuring, ImVec4* star_out) {
    const float scale = k::Scale();
    ImGui::PushID(int(row.id));
    ImGui::SetCursorScreenPos(rect.Min);
    ImGui::InvisibleButton("##clip-row", rect.GetSize());
    hovered = ImGui::IsItemHovered();
    const ImVec2 star_centre(rect.Min.x + 13 * scale, (rect.Min.y + rect.Max.y) * .5f);
    const ImRect star_rect(ImVec2(star_centre.x - 9 * scale, star_centre.y - 9 * scale),
                           ImVec2(star_centre.x + 9 * scale, star_centre.y + 9 * scale));
    if (star_out && !measuring)
        *star_out = ImVec4(star_rect.Min.x, star_rect.Min.y, star_rect.Max.x, star_rect.Max.y);
    const bool star_hover =
        hovered && ImGui::IsMouseHoveringRect(star_rect.Min, star_rect.Max);
    int clicked = 0;
    if (ImGui::IsItemClicked(0))
        clicked = star_hover ? 2 : 1;
    ImGui::PopID();
    auto* dl = ImGui::GetWindowDrawList();
    if (applied) {
        dl->AddRectFilled(rect.Min, rect.Max, t::U32(t::list_selected), 4 * scale);
        dl->AddRect(ImVec2(rect.Min.x + .5f * scale, rect.Min.y + .5f * scale),
                    ImVec2(rect.Max.x - .5f * scale, rect.Max.y - .5f * scale),
                    t::U32(t::border_chip), 3.5f * scale, 0, 1.0f * scale);
    } else if (hovered || cursor) {
        dl->AddRectFilled(rect.Min, rect.Max, t::U32(t::list_hover), 4 * scale);
    }
    if (favorite || star_hover || hovered)
        sandbox_star(dl, star_centre, 5.5f * scale,
                     t::U32(favorite ? t::camera_marker_selected
                                     : star_hover ? t::text_muted : t::text_dim),
                     favorite, 1.0f * scale);
    // Right column: duration, then the badges leftwards.
    const float width = rect.GetWidth() / scale;
    float right = width - 8;
    char duration[24];
    std::snprintf(duration, sizeof(duration), "%.2f s", double(row.duration));
    constexpr float duration_width = 46;
    {
        const float w = k::TextWidth(duration, k::Role::Small);
        k::PaintText(dl, k::Role::Small, duration,
                     ImVec2(rect.Min.x + (right - w) * scale, rect.Min.y + 5 * scale), 18,
                     t::U32(t::text_dim));
    }
    right -= duration_width + 6;
    auto badge = [&](const char* text) {
        const float w = std::ceil(k::TextWidth(text, k::Role::Chip)) + 10;
        const ImVec2 a(rect.Min.x + (right - w) * scale, rect.Min.y + 7 * scale);
        const ImVec2 b(a.x + w * scale, a.y + 14 * scale);
        dl->AddRect(a, b, t::U32(applied ? t::border_chip : t::border_default), 3 * scale, 0,
                    1.0f * scale);
        k::PaintText(dl, k::Role::Chip, text, ImVec2(a.x + 5 * scale, a.y), 14,
                     t::U32(applied ? t::text_primary : t::text_muted));
        right -= w + 4;
    };
    if (row.looping)
        badge("LOOP");
    if (row.additive)
        badge("ADD");
    // Name and owner fill what is left.
    const float left = 26;
    const float room = std::max(0.0f, right - 4 - left);
    std::string owner;
    if (!row.owner.empty())
        owner = "\xC2\xB7 " + row.owner;
    const float owner_width = owner.empty() ? 0 : k::TextWidth(owner.c_str(), k::Role::Small);
    const float name_room = owner.empty() ? room : std::max(room * .55f, room - owner_width - 6);
    const std::string name = sandbox_fit(row.name, name_room, k::Role::Body);
    const float name_width = k::TextWidth(name.c_str(), k::Role::Body);
    k::PaintText(dl, k::Role::Body, name.c_str(), ImVec2(rect.Min.x + left * scale,
                                                         rect.Min.y + 5 * scale),
                 18, t::U32(applied || hovered || cursor ? t::text_primary : t::text_muted));
    if (!owner.empty()) {
        const std::string fitted =
            sandbox_fit(owner, std::max(0.0f, room - name_width - 6), k::Role::Small);
        k::PaintText(dl, k::Role::Small, fitted.c_str(),
                     ImVec2(rect.Min.x + (left + name_width + 6) * scale, rect.Min.y + 6 * scale),
                     18, t::U32(t::text_dim));
    }
    return clicked;
}

// The Clips page: search and category, the scope toggle, the virtualized clip
// list with its live hover preview, and the pinned mini controls (scrub, play,
// Loop, In place, Speed, Freeze to pose, Clear).
void clip_page(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
               unsigned selected_index, const rig::Pose* pose) {
    Clips& clips = sandbox.clips;
    const bool measuring = d.measuring;
    const double now = ImGui::GetTime();
    const float scale = k::Scale();
    const auto& io = ImGui::GetIO();
    const std::uint32_t uid = item.uid;
    if (!measuring)
        clips.list_frame = ImGui::GetFrameCount();
    // Favorites live in the scene cache folder with the prop favorites.
    {
        const auto scene = editor_scene_sandbox_snapshot();
        const std::string dir = scene ? std::string(scene->cache_dir.data()) : std::string();
        if (!dir.empty() && dir != clips.favorites_dir && !measuring)
            clip_favorites_load(clips, dir);
    }
    {
        const std::string& vpk = sandbox.catalog_cache.catalog().vpk_path;
        auto catalog = sr::clip_catalog(item.model, clips.shared, vpk.c_str());
        // Keep the last ready list on screen while a new scope builds.
        if (catalog && (catalog->ready || catalog->failed || !clips.catalog ||
                        clips.catalog->model != catalog->model))
            clips.catalog = catalog;
    }
    clip_rebuild(clips);
    const bool ready = clips.catalog && clips.catalog->ready;
    const bool building = !clips.catalog || (!clips.catalog->ready && !clips.catalog->failed) ||
                          clips.catalog->shared != clips.shared;

    // The committed clip, with the optimistic apply shown until it lands.
    std::uint32_t applied = pose ? pose->clip.id : 0u;
    if (clips.pending_uid == uid && clips.pending_id != ~0u) {
        if (now < clips.pending_until && applied != clips.pending_id)
            applied = clips.pending_id;
        else
            clips.pending_uid = 0;
    }
    const rig::ClipRef committed = pose ? pose->clip : rig::ClipRef{};
    sr::ClipStatus status{};
    const bool has_status = sr::clip_status(uid, status);

    // 1. Search + Category.
    // Only a state worth reading beside the title (the search hint already
    // counts the clips).
    k::SectionTitle("Clips", nullptr,
                    clips.catalog && clips.catalog->ready ? nullptr
                    : clips.catalog && clips.catalog->failed ? "Unavailable"
                                                             : "Indexing...");
    k::VGap(10);
    bool search_active = false;
    k::BeginRow(30, 8);
    {
        constexpr float category_width = 136;
        k::InputField("##sandbox-clip-search", clips.search, int(sizeof(clips.search)),
                      k::Avail() - category_width - 8);
        search_active = ImGui::IsItemActive();
        if (!clips.search[0] && !search_active) {
            char hint[48];
            if (clips.catalog && clips.catalog->ready)
                std::snprintf(hint, sizeof(hint), "Search %zu clips", clips.catalog->rows.size());
            else
                std::snprintf(hint, sizeof(hint), "Search clips");
            auto* dl = ImGui::GetWindowDrawList();
            const ImVec2 min = ImGui::GetItemRectMin();
            k::PaintText(dl, k::Role::BodyMedium, hint,
                         ImVec2(min.x + 13 * scale, min.y + 6 * scale), 18, t::U32(t::text_dim));
        }
        k::Spring(category_width);
        std::vector<const char*> labels;
        for (const auto& label : clips.category_labels)
            labels.push_back(label.c_str());
        const int current = std::clamp(clips.category, 0, int(labels.size()) - 1);
        const int picked = f::Combo("##sandbox-clip-category", current, labels.data(),
                                    int(labels.size()), labels[std::size_t(current)],
                                    category_width);
        if (picked >= 0 && !measuring)
            clips.category = picked;
    }
    k::EndRow();
    k::VGap(8);
    k::BeginRow(30, 8);
    {
        bool shared = clips.shared;
        if (k::Checkbox("All heroes and shared##sandbox-clip-scope", &shared) && !measuring)
            clips.shared = shared;
        k::ItemTooltip("Also list every other hero's clips and the shared animations. They "
                       "retarget onto this character by bone name; its weapons stay in hand.");
        // The full three-pane browser floats beside the drawer; this compact
        // page stays for quick picks.
        const char* browse = "Browse clips##sandbox-clip-browse";
        const float browse_width = std::ceil(k::TextWidth(browse)) + 26;
        const char* text = "Indexing...";
        const float text_width =
            building && ready ? std::ceil(k::TextWidth(text, k::Role::Small)) + 8 : 0.0f;
        k::Spring(text_width + browse_width);
        if (text_width > 0)
            k::Text(text, t::text_dim, k::Role::Small, 18, text_width - 8);
        auto& popup = sandbox.clip_popup;
        if (k::Button(browse, browse_width, k::Btn::Secondary) && !measuring) {
            if (popup.open && popup.uid == uid) {
                clip_popup_close(d);
            } else {
                clip_popup_close(d);
                popup.open = true;
                popup.uid = uid;
                popup.shared = clips.shared;
                popup.frame = ImGui::GetFrameCount();
            }
        }
        k::ItemTooltip("Opens the full clip browser: scope and categories, status badges and "
                       "a live 3D stick-figure preview beside the character.");
    }
    k::EndRow();
    k::VGap(8);

    // 2. The virtualized list.
    std::uint32_t hovered_id = 0;
    bool list_hovered = false;
    int clicked_index = -1;
    bool star_clicked = false;
    {
        const int count = int(clips.visible.size());
        const float view_height = kClipRowHeight * kClipListRows;
        auto box = k::Place(0, view_height);
        if (!measuring)
            clips.list_rect = ImVec4(box.Min.x, box.Min.y, box.Max.x, box.Max.y);
        auto* outer = ImGui::GetWindowDrawList();
        outer->AddRectFilled(box.Min, box.Max, t::U32(t::bg_field), 6 * scale);
        list_hovered = ImGui::IsMouseHoveringRect(box.Min, box.Max) && !measuring &&
                       !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (!count) {
            const char* text = !clips.catalog || (!clips.catalog->ready && !clips.catalog->failed)
                                   ? "Reading this character's clips..."
                               : clips.catalog->failed ? "Clips are unavailable for this model."
                               : clips.category == 1 ? "No favorite clips yet. Click a star."
                                                     : "No clips match this search.";
            const float w = k::TextWidth(text, k::Role::Small);
            k::PaintText(outer, k::Role::Small, text,
                         ImVec2(box.Min.x + (box.GetWidth() / scale - w) * .5f * scale,
                                box.Min.y + 16 * scale),
                         18, t::U32(t::text_dim));
            if (!measuring)
                clips.first_row_rect = clips.first_star_rect = ImVec4();
        } else {
            ImGui::SetCursorScreenPos(box.Min);
            const float content_height = count * kClipRowHeight;
            const bool scrolls = content_height > view_height + .5f;
            ImGui::BeginChild("##sandbox-clip-list", box.GetSize(), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground |
                                  (scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
            const float row_height = kClipRowHeight * scale;
            if (clips.scroll_to_cursor && clips.cursor >= 0 && !measuring) {
                const float top = clips.cursor * row_height;
                const float scroll = ImGui::GetScrollY();
                if (top < scroll)
                    ImGui::SetScrollY(top);
                else if (top + row_height > scroll + box.GetHeight())
                    ImGui::SetScrollY(top + row_height - box.GetHeight());
                clips.scroll_to_cursor = false;
            }
            const ImVec2 base = ImGui::GetCursorScreenPos();
            const float scroll = ImGui::GetScrollY();
            const int first = std::max(0, int(scroll / row_height));
            const int last = std::min(count, int((scroll + box.GetHeight()) / row_height) + 1);
            const float usable = box.GetWidth() - (scrolls ? 14 * scale : 0.f);
            if (!measuring)
                clips.first_row_rect = clips.first_star_rect = ImVec4();
            for (int index = first; index < last; ++index) {
                const auto& row = clips.catalog->rows[clips.visible[std::size_t(index)]];
                const ImVec2 min(base.x + 2 * scale, base.y + index * row_height);
                const ImRect rect(min, ImVec2(base.x + usable - 2 * scale, min.y + row_height));
                bool hovered = false;
                ImVec4 star{};
                const int click = clip_list_row(
                    rect, row, row.id == applied, clips.keyboard && index == clips.cursor,
                    clips.favorites.count(row.id) != 0, hovered, measuring, &star);
                if (index == first && !measuring) {
                    clips.first_row_rect = ImVec4(rect.Min.x, rect.Min.y, rect.Max.x, rect.Max.y);
                    clips.first_star_rect = star;
                }
                if (hovered)
                    hovered_id = row.id;
                if (click == 2) {
                    star_clicked = true;
                    if (!measuring)
                        clip_toggle_favorite(clips, row.id);
                } else if (click == 1) {
                    clicked_index = index;
                }
            }
            if (scrolls) {
                ImGui::SetCursorPos(ImVec2(0, content_height * scale));
                ImGui::Dummy(ImVec2(1, 0));
            }
            ImGui::EndChild();
        }
    }
    (void)star_clicked;

    // Keyboard: Up / Down walk the list (previewing like a hover), Enter applies.
    const bool keys = !measuring && (list_hovered || search_active || clips.keyboard);
    if (keys && !clips.visible.empty()) {
        const int count = int(clips.visible.size());
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
            step = 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            step = -1;
        if (step) {
            if (!clips.keyboard || clips.cursor < 0) {
                int start = step > 0 ? 0 : count - 1;
                if (hovered_id)
                    for (int index = 0; index < count; ++index)
                        if (clips.catalog->rows[clips.visible[std::size_t(index)]].id == hovered_id)
                            start = index;
                clips.cursor = clips.keyboard ? std::clamp(clips.cursor + step, 0, count - 1)
                                              : start;
            } else {
                clips.cursor = std::clamp(clips.cursor + step, 0, count - 1);
            }
            clips.keyboard = true;
            clips.scroll_to_cursor = true;
        }
        if (clips.keyboard && clips.cursor >= 0 && clips.cursor < count &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)))
            clicked_index = clips.cursor;
    }
    if (!measuring && clips.keyboard &&
        (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) && !search_active)
        clips.keyboard = list_hovered && hovered_id == 0 ? clips.keyboard : false;

    // Apply: one undo step. Speed, Loop and In place carry over from the clip
    // that is playing so browsing keeps the settings just chosen.
    if (clicked_index >= 0 && clicked_index < int(clips.visible.size()) && !measuring) {
        const auto& row = clips.catalog->rows[clips.visible[std::size_t(clicked_index)]];
        clips.cursor = clicked_index;
        const bool carry = committed.active();
        if (clip_send(d, selected_index, row.id, 0.0f, carry ? committed.speed : 1.0f,
                      carry ? committed.loop : true, carry ? committed.in_place : true, false,
                      false)) {
            clips.pending_uid = uid;
            clips.pending_id = row.id;
            clips.pending_until = now + 1.5;
            applied = row.id;
            clips.name_id = 0;
        }
    }

    // The live preview target: a held scrub frame first, then the keyboard
    // row, then a row hovered for kClipHoverDelay. The applied clip is never
    // previewed over itself (it already plays).
    std::uint32_t target = 0;
    float target_time = -1;
    if (!measuring) {
        if (hovered_id != clips.hover_id) {
            clips.hover_id = hovered_id;
            clips.hover_since = now;
        }
        if (clips.scrubbing || (clips.scrub_uid == uid && now < clips.scrub_until)) {
            target = clips.scrub_id;
            target_time = clips.scrub_time;
            // The scrub commit has landed: the committed clip shows that frame.
            if (!clips.scrubbing && committed.id == clips.scrub_id && committed.paused &&
                std::fabs(committed.time - clips.scrub_time) < 0.006f)
                clips.scrub_until = -1, target = 0;
        } else if (clips.keyboard && clips.cursor >= 0 &&
                   clips.cursor < int(clips.visible.size())) {
            target = clips.catalog->rows[clips.visible[std::size_t(clips.cursor)]].id;
        } else if (hovered_id && now - clips.hover_since >= kClipHoverDelay) {
            target = hovered_id;
        }
        if (target && target == applied && target_time < 0)
            target = 0;
        // The Browse clips popup owns the live preview while it is open.
        if (sandbox.clip_popup.open)
            target = 0;
        if (!clips.freeze.waiting && !clips.freeze.streaming)
            clip_show_preview(clips, target ? uid : 0, target, target_time);
    }

    // 3. Mini controls, pinned under the list.
    k::VGap(12);
    const bool active = applied != 0;
    const sr::ClipCatalog* popup_catalog = sandbox.clip_popup.catalog.get();
    const sr::ClipRow* row = clip_row(clips, applied, popup_catalog);
    float duration = row ? row->duration : 0.0f;
    std::uint32_t frames = row ? row->frames : 0u;
    const bool live_status = has_status && status.clip_id == applied && !status.preview;
    if (live_status && status.duration > 0) {
        duration = status.duration;
        frames = status.frames;
    }
    const bool settings_known = committed.id == applied && committed.active();
    // While Anim strips drive the character its committed clip waits: Loop,
    // In place and Speed show and edit the strip under the playhead instead.
    const auto anim_timeline = editor_scene_anim_snapshot();
    const int strip_index = anim_timeline ? clip_ui::active_strip(*anim_timeline, uid) : -1;
    const anim::Strip* strip =
        strip_index >= 0 && std::size_t(strip_index) < anim_timeline->strips.size()
            ? &anim_timeline->strips[std::size_t(strip_index)]
            : nullptr;
    const float speed_now = strip ? strip->speed : settings_known ? committed.speed : 1.0f;
    const bool loop_now = strip ? strip->loop : settings_known ? committed.loop : true;
    const bool in_place_now = strip ? strip->in_place : settings_known ? committed.in_place : true;
    const bool settings_live = active || strip != nullptr;
    const std::uint32_t motion_clip = strip ? strip->clip_id : applied;
    const bool paused_now = settings_known && committed.paused;
    float live_time = live_status ? status.time : settings_known ? committed.time : 0.0f;
    if (duration > 0)
        live_time = std::min(live_time, duration);
    // Stylized playback deck matching the embedded Browse clips card (same bg_field + border_default).
    const ImRect deck_top = k::Place(0, 0);
    ImDrawList* deck_dl = !measuring ? ImGui::GetWindowDrawList() : nullptr;
    if (deck_dl) {
        deck_dl->ChannelsSplit(2);
        deck_dl->ChannelsSetCurrent(1);
    }
    constexpr float kInlineDeckPad = 12.0f;
    k::BeginInset(kInlineDeckPad);
    {
        k::BeginRow(18, 8);
        const std::uint32_t shown_id = active ? applied : (strip ? strip->clip_id : 0u);
        const std::string& name =
            shown_id ? clip_name(clips, shown_id, popup_catalog) : std::string("No clip");
        const char* detail = !shown_id ? "Click a clip to play it"
                             : has_status && status.clip_id == shown_id && status.loading
                                 ? "Loading..."
                             : has_status && status.clip_id == shown_id && status.failed
                                 ? "Cannot play"
                             : !active && strip ? "Anim strip"
                             : row && !row->owner.empty() ? row->owner.c_str()
                                                          : "";
        const float detail_width = std::ceil(k::TextWidth(detail, k::Role::Small));
        const std::string fitted = sandbox_fit(name, k::Avail() - detail_width - 12, k::Role::BodyMedium);
        k::Text(fitted.c_str(), shown_id ? t::text_primary : t::text_dim, k::Role::BodyMedium, 18,
                k::HUG);
        k::Spring(detail_width);
        k::Text(detail, t::text_dim, k::Role::Small, 18, detail_width);
        k::EndRow();
    }
    k::VGap(8);
    // Scrub: the frame follows the thumb live (a held preview); the release
    // commits it paused as one merged undo step.
    {
        k::BeginRow(18, 8);
        k::Label("Time", 40);
        constexpr float readout_width = 76;
        float shown = clips.scrubbing && clips.scrub_uid == uid ? clips.scrub_time : live_time;
        f::SliderOpts opts;
        opts.snapStep = frames > 1 && duration > 0 ? duration / float(frames - 1) : 0.0f;
        opts.disabled = !active || duration <= 0;
        const float slider_width = k::Avail() - readout_width - 8;
        auto e = f::Slider("##sandbox-clip-scrub", &shown, 0.0f, std::max(duration, 0.01f),
                           slider_width, opts);
        char readout[40];
        clip_time_text(readout, sizeof(readout), shown, duration);
        k::Text(readout, t::text_muted, k::Role::Small, 18, readout_width, k::Align::Right);
        k::EndRow();
        if (!measuring && active && duration > 0) {
            if (e.active) {
                clips.scrubbing = true;
                clips.scrub_uid = uid;
                clips.scrub_id = applied;
                clips.scrub_time = std::clamp(shown, 0.0f, duration);
                clip_show_preview(clips, uid, applied, clips.scrub_time);
            }
            if (e.released || (clips.scrubbing && !e.active)) {
                clips.scrubbing = false;
                clips.scrub_time = std::clamp(shown, 0.0f, duration);
                clips.scrub_until = now + 1.0;
                clip_show_preview(clips, uid, applied, clips.scrub_time);
                clip_send(d, selected_index, applied, clips.scrub_time, speed_now, loop_now,
                          in_place_now, true, true);
            }
        }
    }
    k::VGap(8);
    // Play / Pause, Loop, Tie motion.
    {
        k::BeginRow(30, 8);
        const bool play = !active || paused_now;
        if (k::Button(play ? "Play##sandbox-clip-play" : "Pause##sandbox-clip-play", 60,
                      k::Btn::Secondary, !active) &&
            !measuring) {
            clip_send(d, selected_index, applied, play ? committed.time : live_time, speed_now,
                      loop_now, in_place_now, !play, false);
        }
        bool loop = loop_now;
        if (k::Checkbox("Loop##sandbox-clip-loop", &loop, !settings_live) && !measuring) {
            if (strip)
                clip_ui::edit_strip(d, *strip, strip_index, loop, in_place_now, speed_now);
            else
                clip_send(d, selected_index, applied, live_time, speed_now, loop, in_place_now,
                          paused_now, false);
        }
        if (strip)
            k::ItemTooltip("Loops the Anim strip under the playhead.");
        k::HGap(2);
        bool tie_motion = !in_place_now;
        if (k::Checkbox("Tie motion###sandbox-clip-in-place", &tie_motion, !settings_live) &&
            !measuring) {
            const bool in_place = !tie_motion;
            if (strip)
                clip_ui::edit_strip(d, *strip, strip_index, loop_now, in_place, speed_now);
            else
                clip_send(d, selected_index, applied, live_time, speed_now, loop_now, in_place,
                          paused_now, false);
        }
        const sr::ClipMotionInfo mi = settings_live ? sr::clip_motion_info(motion_clip)
                                                    : sr::ClipMotionInfo{};
        if (mi.state >= 1) {
            char tip[192];
            const char* src = mi.state == 1 ? "native root motion"
                              : mi.state == 2 ? "foot-plant stride"
                                              : "velocity profile";
            std::snprintf(tip, sizeof(tip),
                          "Moves the character across the ground with this clip (%s, %.0f u/s). "
                          "Uncheck to keep the character in place.",
                          src, double(mi.speed));
            k::ItemTooltip(tip);
        } else {
            k::ItemTooltip(strip ? "Moves the character across the ground with the Anim strip "
                                   "under the playhead; unchecked, it plays in place."
                                 : "Moves the character across the ground with the clip's locomotion; "
                                   "unchecked, it plays in place.");
        }
        if (settings_live && !in_place_now && mi.state >= 1) {
            char tag[64];
            const char* src = mi.state == 1 ? "Native"
                              : mi.state == 2 ? "Foot-plant"
                                              : "Velocity";
            std::snprintf(tag, sizeof(tag), "%s \xC2\xB7 %.0f u/s", src, double(mi.speed));
            float tw = k::TextWidth(tag, k::Role::Small);
            if (k::Avail() < tw + 6.0f) {
                std::snprintf(tag, sizeof(tag), "%.0f u/s", double(mi.speed));
                tw = k::TextWidth(tag, k::Role::Small);
            }
            if (k::Avail() >= tw + 4.0f) {
                k::Spring(tw);
                k::Text(tag, t::text_muted, k::Role::Small, 30, tw);
            }
        }
        k::EndRow();
        if (settings_live && !in_place_now && mi.state == 0) {
            k::VGap(4);
            f::Wrapped(clip_ui::kNoRootMotionNote, t::text_dim, k::Role::Small);
        }
    }
    k::VGap(6);
    // Speed: logarithmic 0.25x..2x, right-click resets to 1x; one merged step.
    {
        char label[48];
        std::snprintf(label, sizeof(label), "Speed###sandbox-clip-speed-%u", uid);
        auto& n = d.scene_number(label, double(speed_now));
        float value = float(n.value);
        f::SliderOpts opts = f::Resets(1.0f, f::Map::Log);
        opts.disabled = !settings_live;
        auto e = f::SliderLine(label, &value, rig::kClipSpeedMin, rig::kClipSpeedMax, "%.2fx", 40,
                               0, opts);
        n.value = value;
        n.active = e.active;
        if ((e.changed || e.released) && settings_live && !measuring &&
            (e.released || now - n.sent_at >= 0.03)) {
            const bool sent =
                strip ? clip_ui::edit_strip(d, *strip, strip_index, loop_now, in_place_now, value)
                      : clip_send(d, selected_index, applied, live_time, value, loop_now,
                                  in_place_now, paused_now, true);
            if (sent) {
                n.sent_at = now;
                n.streaming = true;
                n.pending_until = now + 0.6;
            }
        }
    }
    k::VGap(10);
    // + Chain (primary) / Freeze to pose / Clear.
    {
        k::BeginRow(34, 6);
        const float clear_width = std::ceil(k::TextWidth("Clear")) + 16;
        const float chain_width = std::ceil(k::TextWidth("+ Chain")) + 24;
        const float freeze_width = std::max(106.0f, k::Avail() - chain_width - clear_width - 12);
        const bool freezing = clips.freeze.waiting || clips.freeze.streaming;
        // Bind previews the rest rig: there is no posed frame to bake, and a
        // freeze would replace every saved edit and the clip with nothing.
        bool bind = rig::shows_bind(pose);
        if (sandbox.rig_preset_uid == uid && sandbox.rig_preset_pending >= 0 &&
            now < sandbox.rig_preset_until)
            bind = sandbox.rig_preset_pending == int(rig::Preset::Bind);
        if (k::Button(freezing ? "Freezing...##sandbox-clip-freeze"
                               : "Freeze to pose##sandbox-clip-freeze",
                      freeze_width, k::Btn::Primary, !active || freezing || bind) &&
            !measuring && !bind) {
            clip_show_preview(clips, 0, 0, -1);
            clips.freeze = Clips::Freeze{};
            clips.freeze.uid = uid;
            clips.freeze.index = selected_index;
            clips.freeze.waiting = true;
            clips.freeze.deadline = now + 3.0;
            sr::request_clip_freeze(uid);
        }
        k::ItemTooltip(bind ? "Bind previews the rest rig, so there is no pose to freeze. "
                              "Switch the Rig drawer back to Posed to bake this clip's frame."
                            : "Bakes the frame on screen into bone overrides (at most 64) on "
                              "the Posed base and stops the clip, as one undo step.");
        if (k::Button("+ Chain##sandbox-clip-chain", chain_width, k::Btn::Secondary, !active) &&
            !measuring)
            clip_ui::chain(d, selected_index, uid, applied, speed_now, loop_now, in_place_now);
        if (!measuring)
            clips.chain_rect = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                      ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::ItemTooltip(clip_ui::chain_tooltip(d, uid).c_str());
        if (k::Button("Clear##sandbox-clip-clear", clear_width, k::Btn::Quiet, !active) &&
            !measuring) {
            if (clip_send(d, selected_index, 0, 0.0f, 1.0f, true, true, false, false)) {
                clips.pending_uid = uid;
                clips.pending_id = 0;
                clips.pending_until = now + 1.5;
                clips.scrub_until = -1;
                clip_show_preview(clips, 0, 0, -1);
            }
        }
        k::EndRow();
    }
    k::EndInset(kInlineDeckPad);
    if (deck_dl) {
        const ImRect deck_bot = k::Place(0, 0);
        deck_dl->ChannelsSetCurrent(0);
        const ImVec2 a(std::round(deck_top.Min.x), std::round(deck_top.Min.y));
        const ImVec2 b(std::round(deck_bot.Max.x), std::round(deck_bot.Max.y));
        deck_dl->AddRectFilled(a, b, t::U32(t::bg_field), 6.0f * scale);
        deck_dl->AddRect(ImVec2(a.x + 0.5f, a.y + 0.5f), ImVec2(b.x - 0.5f, b.y - 0.5f),
                         t::U32(t::border_default), 6.0f * scale, 0, 1.0f);
        deck_dl->ChannelsMerge();
    }
}
}  // namespace
namespace clip_ui {
void favorites_sync(Clips& clips, const std::string& dir) {
    if (!dir.empty() && dir != clips.favorites_dir)
        clip_favorites_load(clips, dir);
}
void toggle_favorite(Clips& clips, std::uint32_t id) { clip_toggle_favorite(clips, id); }
bool send(RailDesignState& d, unsigned selected_index, std::uint32_t id, float time, float speed,
          bool loop, bool in_place, bool paused, bool merge) {
    return clip_send(d, selected_index, id, time, speed, loop, in_place, paused, merge);
}
void star(ImDrawList* dl, ImVec2 centre, float radius, ImU32 colour, bool filled,
          float thickness) {
    sandbox_star(dl, centre, radius, colour, filled, thickness);
}
std::string fit(std::string_view text, float width_design, k::Role role) {
    return sandbox_fit(text, width_design, role);
}
void note_applied(Clips& clips, std::uint32_t uid, std::uint32_t id, double now) {
    clips.pending_uid = uid;
    clips.pending_id = id;
    clips.pending_until = now + 1.5;
    clips.name_id = 0;
    clips.scrub_until = -1;
}
}  // namespace clip_ui
// Every frame before the rail (and on Escape): a Clips list that was not drawn
// on the last frame ends its live preview, and a solved Freeze to pose streams
// one bone per editor event (rig freeze wire) until Python commits it.
void clip_browser_frame(RailDesignState& d, bool cancel) noexcept {
    try {
        Clips& clips = d.sandbox.clips;
        // Escape and session changes cancel from outside any ImGui frame (the
        // panel may not even have a context yet): no ImGui call on that path.
        if (cancel) {
            clips.keyboard = false;
            clips.scrubbing = false;
            clips.scrub_until = -1;
            clips.freeze = Clips::Freeze{};
            clip_show_preview(clips, 0, 0, -1);
            // Embedded Studio Clip Browser survives transient flight, playback,
            // F8 hide and Alt-Tab cancels (pausing live preview only); Classic's
            // floating popup closes on cancel.
            if (d.sandbox.clip_popup.embedded)
                clip_popup_pause_preview(d);
            else
                clip_popup_close(d);
            return;
        }
        if (!ImGui::GetCurrentContext())
            return;
        const double now = ImGui::GetTime();
        const int frame = ImGui::GetFrameCount();
        // A Browse clips popup that was not drawn on the last frame (its drawer
        // closed, the rail hidden) ends its preview; Classic's floating popup
        // also closes, while Studio's embedded card stays open until dismissed.
        if (d.sandbox.clip_popup.open && d.sandbox.clip_popup.frame < frame - 1) {
            if (d.sandbox.clip_popup.embedded)
                clip_popup_pause_preview(d);
            else
                clip_popup_close(d);
        }
        if (clips.list_frame < frame - 1 &&
            (clips.preview_id || clips.scrubbing || clips.keyboard)) {
            clips.keyboard = false;
            clips.scrubbing = false;
            clips.scrub_until = -1;
            clip_show_preview(clips, 0, 0, -1);
        }
        auto& freeze = clips.freeze;
        if (freeze.waiting) {
            std::vector<rig::BoneOverride> bones;
            if (sr::take_clip_freeze(freeze.uid, bones)) {
                static std::uint32_t tokens = 0;
                tokens = tokens >= 0xFFFFFFu ? 1u : tokens + 1u;
                freeze.waiting = false;
                freeze.streaming = true;
                freeze.bones = std::move(bones);
                if (freeze.bones.size() > std::size_t(rig::kFreezeCap))
                    freeze.bones.resize(std::size_t(rig::kFreezeCap));
                freeze.next = 0;
                freeze.token = tokens;
            } else if (now > freeze.deadline) {
                freeze = Clips::Freeze{};
            }
        }
        // The editor queue holds 16 events: a few per frame, in order, and a
        // full queue simply resumes on the next frame.
        for (int sent = 0; sent < 8 && freeze.streaming; ++sent) {
            const std::size_t total = freeze.bones.size();
            CameraPose p{};
            p[0] = double(freeze.token);
            p[1] = double(freeze.next);
            p[2] = double(total);
            if (total) {
                const auto& bone = freeze.bones[freeze.next];
                p[3] = double(bone.key);
                p[4] = double(bone.angles.pitch);
                p[5] = double(bone.angles.yaw);
                p[6] = double(bone.angles.roll);
            }
            if (freeze.next == 0)
                anim_sync_playhead(EditorAction::SceneSandboxRigFreeze);
            if (!editor_enqueue(EditorAction::SceneSandboxRigFreeze, double(freeze.index), &p))
                break;
            if (++freeze.next >= std::max<std::size_t>(total, 1)) {
                const std::uint32_t uid = freeze.uid;
                freeze = Clips::Freeze{};
                // The frozen pose replaces the clip: show the base meanwhile.
                clips.pending_uid = uid;
                clips.pending_id = 0;
                clips.pending_until = now + 1.5;
            }
        }
    } catch (...) {
    }
}
namespace {
ImVec4 last_item_rect() {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    return ImVec4(a.x, a.y, b.x, b.y);
}
// ----- Cloth page ---------------------------------------------------------------
// Secondary motion of the selected character: Simulate cloth, Freeze drape,
// Reset and the four amounts. A toggle or Reset is one undo step; slider
// drags stream live (about 20 Hz) and merge into one step per character.
bool cloth_send(RailDesignState& d, unsigned selected_index, const rig::ClothSettings& c,
                bool merge) {
    CameraPose p{};
    p[0] = double((c.enabled ? rig::kClothFlagEnabled : 0u) |
                  (c.freeze ? rig::kClothFlagFreeze : 0u) | (c.tails ? rig::kClothFlagTails : 0u));
    p[1] = double(std::clamp(c.stiffness, 0.0f, 1.0f));
    p[2] = double(std::clamp(c.damping, 0.0f, 1.0f));
    p[3] = double(std::clamp(c.gravity, 0.0f, rig::kClothStrengthMax));
    p[4] = double(std::clamp(c.wind, 0.0f, rig::kClothStrengthMax));
    p[5] = merge ? 1.0 : 0.0;
    return d.send(EditorAction::SceneSandboxRigCloth, selected_index, &p);
}

void cloth_page(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                unsigned selected_index, const scene_sandbox_runtime::RigInfo* info,
                const rig::Pose* pose) {
    const double now = ImGui::GetTime();
    auto& edit = sandbox.cloth_edit;
    settle_stale_drag(edit);
    const rig::ClothSettings published = pose ? pose->cloth : rig::ClothSettings{};
    if (edit.uid != item.uid) {
        edit = {};
        edit.uid = item.uid;
        edit.value = published;
    } else if (!edit.dragging && (now >= edit.until || edit.value.same(published))) {
        edit.value = published;
        edit.until = -1;
    }
    rig::ClothSettings shown = edit.value;
    for (int slot : {4, 5, 26, 27, 28, 29, 30, 31, 32, 33})
        sandbox.rig_rects[slot] = ImVec4();
    if (info && info->cloth_nodes == 0) {
        k::SectionTitle("Cloth");
        k::VGap(10);
        k::Text("No coat, hair or chains to simulate on this character.", t::text_dim,
                k::Role::Small, 18);
        return;
    }
    auto commit = [&](const rig::ClothSettings& next, bool merge) {
        edit.value = next;
        edit.until = now + 1.0;
        if (cloth_send(d, selected_index, next, merge))
            edit.sent_at = now;
    };
    // What moves: "2 coat, 2 chains" in the (i) beside the toggle.
    char about[320];
    {
        const std::uint32_t coat = info ? info->cloth_pieces[0] : 0u;
        const std::uint32_t hair = info ? info->cloth_pieces[1] : 0u;
        const std::uint32_t chain = info ? info->cloth_pieces[2] : 0u;
        const std::uint32_t tails = info ? info->cloth_pieces[3] : 0u;
        // Only the kinds this character has: "1 coat and 2 chains".
        char pieces[96] = "its coat, hair and chains";
        if (info) {
            char part[4][32]{};
            int parts = 0;
            if (coat)
                std::snprintf(part[parts++], sizeof(part[0]), "%u coat%s", coat, coat == 1 ? "" : "s");
            if (hair)
                std::snprintf(part[parts++], sizeof(part[0]), "%u hair piece%s", hair,
                              hair == 1 ? "" : "s");
            if (chain)
                std::snprintf(part[parts++], sizeof(part[0]), "%u chain%s", chain,
                              chain == 1 ? "" : "s");
            if (tails && shown.tails)
                std::snprintf(part[parts++], sizeof(part[0]), "its tail");
            if (parts == 1)
                std::snprintf(pieces, sizeof(pieces), "%s", part[0]);
            else if (parts == 2)
                std::snprintf(pieces, sizeof(pieces), "%s and %s", part[0], part[1]);
            else if (parts == 3)
                std::snprintf(pieces, sizeof(pieces), "%s, %s and %s", part[0], part[1], part[2]);
            else if (parts == 4)
                std::snprintf(pieces, sizeof(pieces), "%s, %s, %s and %s", part[0], part[1],
                              part[2], part[3]);
            else if (parts == 0 && tails)
                std::snprintf(pieces, sizeof(pieces), "its tail (Tail physics off)");
        }
        std::snprintf(about, sizeof(about),
                      "Simulates %s (%u bones) after the pose and clip: gravity, the shot's "
                      "weather wind and the character's own motion move them. Bones you pose "
                      "by hand keep their pose. Freeze drape holds the current billow for a "
                      "still.",
                      pieces, info ? info->cloth_nodes : 0u);
    }
    k::BeginRow(30, 8);
    {
        bool on = shown.enabled;
        if (k::Checkbox("Simulate cloth##sandbox-cloth-on", &on) && !d.measuring) {
            rig::ClothSettings next = shown;
            next.enabled = on;
            commit(next, false);
        }
        // The cloth key diamond: keys these settings into a pose key at the
        // Anim clock (sliders lerp between keys, the switches step).
        k::Spring(14 + 8 + k::kInfoButtonSize);
        key_diamond(d, "##sandbox-cloth-key", pose_key_state(item.uid, true),
                    EditorAction::SceneAnimPoseKey, selected_index, sandbox.rig_rects[27], 30,
                    true);
        k::InfoButton("##sandbox-cloth-info", about);
        sandbox.rig_rects[4] = last_item_rect();
    }
    k::EndRow();
    k::VGap(6);
    k::BeginRow(30, 8);
    {
        bool frozen = shown.freeze;
        if (k::Checkbox("Freeze drape##sandbox-cloth-freeze", &frozen, !shown.enabled) &&
            !d.measuring) {
            rig::ClothSettings next = shown;
            next.freeze = frozen;
            commit(next, false);
        }
        k::ItemTooltip("Holds the drape exactly as it is now, for a still shot or a render.");
    }
    {
        const float reset_width = std::ceil(k::TextWidth("Reset")) + 26;
        k::Spring(reset_width);
        if (k::Button("Reset##sandbox-cloth-reset", reset_width, k::Btn::Secondary) &&
            !d.measuring) {
            if (!shown.is_default() || !published.is_default())
                commit(rig::ClothSettings{}, false);
            else
                edit.value = published;
            scene_sandbox_runtime::reset_cloth(item.uid);
        }
        k::ItemTooltip("Default settings, and the drape settles from rest.");
    }
    k::EndRow();
    // Anatomical tails (Abrams, Ivy, Calico's cat form...): off by default so
    // a posed (Extras -> Tail) or animated tail stays crisp.
    if (info && info->cloth_pieces[3] > 0) {
        k::VGap(6);
        k::BeginRow(30, 8);
        bool tail_on = shown.tails;
        if (k::Checkbox("Tail physics##sandbox-cloth-tails", &tail_on, !shown.enabled) &&
            !d.measuring) {
            rig::ClothSettings next = shown;
            next.tails = tail_on;
            commit(next, false);
        }
        k::ItemTooltip("Lets the character's own tail sway with its motion: muscle-stiff and "
                       "well damped. Off keeps the tail exactly as posed (Extras -> Tail) or "
                       "animated.");
        sandbox.rig_rects[26] = last_item_rect();
        k::EndRow();
    }
    split();
    k::SectionTitle("Motion");
    k::VGap(10);
    struct Amount {
        const char* label;
        float rig::ClothSettings::*field;
        float max;
        float reset;
    };
    const Amount amounts[] = {
        {"Stiffness", &rig::ClothSettings::stiffness, 1.0f, rig::kClothStiffness},
        {"Damping", &rig::ClothSettings::damping, 1.0f, rig::kClothDamping},
        {"Gravity", &rig::ClothSettings::gravity, rig::kClothStrengthMax, rig::kClothGravity},
        {"Wind", &rig::ClothSettings::wind, rig::kClothStrengthMax, rig::kClothWind},
    };
    bool any_active = false;
    for (const Amount& amount : amounts) {
        char label[64];
        std::snprintf(label, sizeof(label), "%s###cloth-%u-%s", amount.label, item.uid,
                      amount.label);
        float value = shown.*amount.field;
        f::SliderOpts opts = f::Resets(amount.reset, !shown.enabled);
        opts.snapStep = 0.05f;
        const auto e = stage_slider(label, &value, 0.0f, amount.max, "%.2f", 86, 230, opts);
        any_active |= e.active;
        sandbox.rig_rects[5] = last_item_rect();
        if ((e.changed || e.released) && !d.measuring) {
            rig::ClothSettings next = edit.value;
            next.*amount.field = value;
            rig::normalize_cloth(next);
            edit.value = next;
            edit.until = now + 1.0;
            // Live while dragging (throttled), always on release.
            if (e.released || now - edit.sent_at >= 0.03) {
                if (cloth_send(d, selected_index, next, true))
                    edit.sent_at = now;
            }
        }
        k::VGap(10);
    }
    mark_drag(edit, any_active);
}

// ----- Pose page: hands, face and extras ------------------------------------------
// Exclusive sections of the Pose page (SandboxUiState::pose_section).
enum PoseSection : int {
    kSectionQuick = 0,
    kSectionHands,
    kSectionFace,
    kSectionExtras,
    kSectionBone,
    kSectionIk,          // drawn right under Quick pose
    kSectionAppearance,  // drawn right above Selected bone
    kSectionCount
};
constexpr const char* kSectionLabels[kSectionCount] = {
    "Quick pose##rig-section-quick", "Hands##rig-section-hands", "Face##rig-section-face",
    "Extras##rig-section-extras", "Selected bone##rig-section-bone", "Limb IK##rig-section-ik",
    "Appearance##rig-section-appearance"};
// SandboxUiState::rig_rects slot of each section header.
constexpr int section_rect(int section) {
    return section == kSectionIk ? 14 : section == kSectionAppearance ? 21 : 6 + section;
}

// SandboxUiState::rig_rects slot of each section's key diamond (-1 none).
constexpr int section_key_rect(int section) {
    return section == kSectionAppearance ? -1 : section == kSectionIk ? 33 : 28 + section;
}

// One collapsible section header with its dim summary and, but for
// Appearance, the pose key diamond on the right; opening it closes whichever
// section was open. `drawn_section` is snapshotted at the start of `pose_page`
// so switching sections never draws two expanded sections in the same frame.
bool pose_section_header(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                         unsigned selected_index, int section, const char* summary,
                         int drawn_section) {
    bool open = drawn_section == section;
    const int key_slot = section_key_rect(section);
    const float s = k::Scale();
    k::BeginRow(24, 6);
    const float avail = k::Avail();
    const float key_reserve = key_slot >= 0 ? (14.0f + 6.0f) : 0.0f;
    const float band_w = std::max(40.0f, avail - key_reserve);
    const float pad_top = 10.0f;
    const float pad_bottom = open ? 6.0f : 10.0f;
    if (k::SectionDisclosure(kSectionLabels[section], &open, band_w, pad_top, pad_bottom) &&
        !d.measuring) {
        const int next = open ? section : -1;
        if (next != sandbox.pose_section) {
            sandbox.pose_section = next;
            if (next >= 0)
                sandbox.pose_section_scroll_reset = true;
        }
    }
    const ImVec4 hit = last_item_rect();
    sandbox.rig_rects[section_rect(section)] = hit;
    const bool has_summary = summary && summary[0];
    if (has_summary) {
        const float width = std::ceil(k::TextWidth(summary, k::Role::Small));
        k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, summary,
                     ImVec2(hit.z - (width + 30.0f) * s, hit.y + pad_top * s), 18.0f,
                     t::U32(t::text_dim));
    }
    if (key_slot >= 0) {
        char id[48];
        std::snprintf(id, sizeof(id), "##rig-key-%d", section);
        key_diamond(d, id, pose_key_state(item.uid, false), EditorAction::SceneAnimPoseKey,
                    selected_index, sandbox.rig_rects[key_slot]);
    }
    k::EndRow();
    return drawn_section == section;
}

// One whole detail group (eight controls) as action 176: biased bytes, four
// per value, low byte first.
bool detail_send(RailDesignState& d, unsigned selected_index,
                 const std::array<std::int8_t, rig::kDetailCount>& value, rig::DetailGroup group,
                 int merge) {
    const std::size_t first = std::size_t(group) * rig::kDetailGroupSize;
    CameraPose p{};
    p[0] = double(int(group));
    for (unsigned half = 0; half < 2; ++half) {
        std::uint32_t bits = 0;
        for (unsigned at = 0; at < 4; ++at) {
            const auto detail = rig::Detail(first + half * 4 + at);
            const int v = rig::clamp_detail(detail, float(value[std::size_t(detail)]));
            bits |= std::uint32_t(v + rig::kDetailBias) << (8 * at);
        }
        p[1 + half] = double(bits);
    }
    p[3] = double(merge);
    return d.send(EditorAction::SceneSandboxRigDetail, selected_index, &p);
}

// The hands / face / extras values the page shows: the published pose, or
// an edit still travelling to the editor.
std::array<std::int8_t, rig::kDetailCount>& detail_shown(SandboxUiState& sandbox,
                                                        const ss::Item& item,
                                                        const rig::Pose* pose) {
    const double now = ImGui::GetTime();
    auto& edit = sandbox.detail_edit;
    settle_stale_drag(edit);
    const std::array<std::int8_t, rig::kDetailCount> published =
        pose ? pose->details : std::array<std::int8_t, rig::kDetailCount>{};
    if (edit.uid != item.uid) {
        edit = {};
        edit.uid = item.uid;
        edit.value = published;
    } else if (!edit.dragging && (now >= edit.until || edit.value == published)) {
        edit.value = published;
        edit.until = -1;
    }
    return edit.value;
}

// A whole-group step (a preset, a toggle, Reset): shown at once, one undo step.
// `merge` 2 pairs a Face + FaceExpr reset into a single undo step.
void detail_commit(RailDesignState& d, SandboxUiState& sandbox, unsigned selected_index,
                   rig::DetailGroup group, int merge = 0) {
    auto& edit = sandbox.detail_edit;
    const double now = ImGui::GetTime();
    edit.until = now + 1.0;
    if (detail_send(d, selected_index, edit.value, group, merge))
        edit.sent_at = now;
}

// One hands / face / extras slider: live while dragging (about 20 Hz), merged
// into one undo step per character; right-click resets, a click on the
// value types one, Ctrl / Shift / Alt scrub like every Rig slider.
bool detail_slider(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                   unsigned selected_index, rig::Detail detail, const char* label_override,
                   bool disabled, bool& any_active) {
    const rig::DetailInfo& info = rig::detail_info(detail);
    auto& edit = sandbox.detail_edit;
    char label[96];
    std::snprintf(label, sizeof(label), "%s###rig-%u-d%zu", label_override ? label_override : info.label,
                  item.uid, std::size_t(detail));
    float value = float(edit.value[std::size_t(detail)]);
    f::SliderOpts opts = f::Resets(0.0f, disabled);
    opts.snapStep = info.degrees ? 15.0f : 10.0f;
    opts.typeFmt = "%.0f";
    const auto e = stage_slider(label, &value, float(info.min), float(info.max),
                                 info.degrees ? "%.0f\xC2\xB0" : "%.0f%%", 86, 230, opts);
    any_active |= e.active;
    sandbox.rig_rects[11] = last_item_rect();
    const bool changed = (e.changed || e.released) && !d.measuring && !disabled;
    if (changed) {
        const auto next = std::int8_t(rig::clamp_detail(detail, value));
        const double now = ImGui::GetTime();
        const bool moved = next != edit.value[std::size_t(detail)];
        edit.value[std::size_t(detail)] = next;
        edit.until = now + 1.0;
        const auto group = rig::DetailGroup(std::size_t(detail) / rig::kDetailGroupSize);
        if ((moved || e.released) && (e.released || now - edit.sent_at >= 0.03)) {
            if (detail_send(d, selected_index, edit.value, group, 1))
                edit.sent_at = now;
        }
    }
    k::VGap(10);
    return changed;
}

// Reset (just this section) at the right of the current row.
bool section_reset(const char* id, bool enabled) {
    const float width = std::ceil(k::TextWidth("Reset")) + 26;
    k::Spring(width);
    return k::Button(id, width, k::Btn::Secondary, !enabled);
}

bool group_edited(const std::array<std::int8_t, rig::kDetailCount>& v, rig::DetailGroup group) {
    const std::size_t first = std::size_t(group) * rig::kDetailGroupSize;
    for (std::size_t i = first; i < first + rig::kDetailGroupSize; ++i)
        if (v[i] != 0)
            return true;
    return false;
}

void hands_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                   unsigned selected_index, std::uint32_t features) {
    auto& value = sandbox.detail_edit.value;
    const bool sides[2] = {(features & rig::kFeatureHandL) != 0,
                           (features & rig::kFeatureHandR) != 0};
    if (!sides[sandbox.hand_side & 1])
        sandbox.hand_side = sides[0] ? 0 : 1;
    const int side = sandbox.hand_side & 1;
    // Left | Right, then this section's Reset.
    k::BeginRow(30, 6);
    if (sides[0] && k::Tab("Left##rig-hand-left", side == 0, 72) && !d.measuring)
        sandbox.hand_side = 0;
    if (sides[1] && k::Tab("Right##rig-hand-right", side == 1, 72) && !d.measuring)
        sandbox.hand_side = 1;
    if (section_reset("Reset##rig-hands-reset", group_edited(value, rig::DetailGroup::Hands)) &&
        !d.measuring) {
        for (std::size_t i = 0; i < rig::kDetailGroupSize; ++i)
            value[i] = 0;
        detail_commit(d, sandbox, selected_index, rig::DetailGroup::Hands);
    }
    k::ItemTooltip("Both hands back to the base pose.");
    k::EndRow();
    k::VGap(8);
    // Relax | Fist | Grip | Point | Open: one click sets the shape and its
    // sliders; the sliders then fine-tune it.
    const int preset = value[std::size_t(rig::hand_detail(side, 0))];
    const auto current = rig::HandShape{value[std::size_t(rig::hand_detail(side, 1))],
                                        value[std::size_t(rig::hand_detail(side, 2))],
                                        value[std::size_t(rig::hand_detail(side, 3))]};
    k::BeginRow(30, 4);
    const float button = std::floor((k::Avail() - 4.0f * 4.0f) / 5.0f);
    for (int id = 1; id < int(rig::HandPreset::Count); ++id) {
        const rig::HandShape shape = rig::hand_preset_shape(rig::HandPreset(id));
        const bool exact = preset == id && shape.curl == current.curl &&
                           shape.spread == current.spread && shape.thumb == current.thumb;
        char label[48];
        std::snprintf(label, sizeof(label), "%s##rig-hand-preset-%d", rig::kHandPresetLabels[id], id);
        if (k::Tab(label, exact, button) && !d.measuring) {
            value[std::size_t(rig::hand_detail(side, 0))] = std::int8_t(id);
            value[std::size_t(rig::hand_detail(side, 1))] = shape.curl;
            value[std::size_t(rig::hand_detail(side, 2))] = shape.spread;
            value[std::size_t(rig::hand_detail(side, 3))] = shape.thumb;
            detail_commit(d, sandbox, selected_index, rig::DetailGroup::Hands);
        }
        sandbox.rig_rects[13] = last_item_rect();
    }
    k::EndRow();
    k::VGap(10);
    bool active = false;
    for (int which = 1; which < 4; ++which)
        detail_slider(d, sandbox, item, selected_index, rig::hand_detail(side, which), nullptr, false,
                      active);
    mark_drag(sandbox.detail_edit, active);
}

// Look at's target under the toggle: the viewport camera, another placed
// object (a character's head), or a world point with X / Y / Z fields and
// From camera. Each edit is one SceneSandboxRigDetail group kDetailLookTarget.
void look_target_rows(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                      unsigned selected_index) {
    const auto poses = editor_scene_rig_snapshot();
    const rig::Pose* pose = poses ? poses->find(item.uid) : nullptr;
    const rig::LookAim aim = pose ? pose->look_aim : rig::LookAim{};
    const auto scene = editor_scene_sandbox_snapshot();
    std::vector<std::string> names{"Viewport camera"};
    std::vector<std::uint32_t> uids{0};
    if (scene) {
        const unsigned count = std::min<unsigned>(scene->count, unsigned(ss::kMaxItems));
        for (unsigned index = 0; index < count; ++index) {
            const ss::Item& other = scene->items[index];
            if (!other.uid || other.uid == item.uid)
                continue;
            names.emplace_back(other.name[0]       ? other.name
                               : other.is_light    ? "Light"
                               : other.plume()     ? "Plume"
                               : other.fog_volume() ? "Fog volume"
                               : other.rig()       ? "Character"
                                                   : "Prop");
            uids.push_back(other.uid);
        }
    }
    names.emplace_back("World point");
    uids.push_back(0);
    const int point_choice = int(names.size()) - 1;
    int current = 0;
    if (aim.mode == rig::LookMode::Point)
        current = point_choice;
    else if (aim.mode == rig::LookMode::Object)
        for (int at = 1; at < point_choice; ++at)
            if (uids[std::size_t(at)] == aim.uid)
                current = at;
    std::vector<const char*> labels;
    labels.reserve(names.size());
    for (const auto& name : names)
        labels.push_back(name.c_str());
    auto send = [&](int mode, double a, double b, double c, bool merge) {
        CameraPose p{};
        p[0] = double(rig::kDetailLookTarget);
        p[1] = double(mode);
        p[2] = a;
        p[3] = b;
        p[4] = c;
        p[5] = merge ? 1.0 : 0.0;
        return d.send(EditorAction::SceneSandboxRigDetail, selected_index, &p);
    };
    auto clamp_point = [](double v) {
        return std::round(
                   std::clamp(v, -double(rig::kLookPointLimit), double(rig::kLookPointLimit)) *
                   10.0) /
               10.0;
    };
    k::VGap(10);
    int choice = current;
    if (row_dropdown("Target", "##rig-look-target", &choice, labels.data(), int(labels.size()),
                     d.measuring, 0, 76) &&
        choice != current && !d.measuring) {
        if (choice == 0)
            send(0, 0, 0, 0, false);
        else if (choice == point_choice)
            send(2, clamp_point(sandbox.camera_position[0]),
                 clamp_point(sandbox.camera_position[1]), clamp_point(sandbox.camera_position[2]),
                 false);
        else
            send(1, double(uids[std::size_t(choice)]), 0, 0, false);
    }
    k::ItemTooltip("What the eyes and head follow: the viewport camera, another placed object "
                   "(a character's head) or a fixed world point.");
    if (aim.mode != rig::LookMode::Point)
        return;
    k::VGap(8);
    k::BeginRow(30, 6);
    static constexpr const char* kAxes[3] = {"X", "Y", "Z"};
    const ImVec4 tints[3] = {t::curve_x, t::curve_y, t::curve_z};
    constexpr float from_width = 96;
    const float field = std::floor((k::Avail() - 3.0f * 12.0f - 6.0f * 6.0f - from_width) / 3.0f);
    for (int axis = 0; axis < 3; ++axis) {
        k::Text(kAxes[axis], tints[axis], k::Role::Body, 30.0f, 12.0f, k::Align::Center);
        char id[32];
        std::snprintf(id, sizeof(id), "##rig-look-point-%d", axis);
        auto& n = d.scene_number(id, double(aim.point[axis]));
        const auto e = f::DragField(id, &n.value, 1.0, double(aim.point[axis]), field, false, 1.0);
        n.active = e.active;
        const double now = ImGui::GetTime();
        if ((e.changed || e.released) && !d.measuring &&
            (e.released || now - n.sent_at >= 0.03)) {
            double point[3] = {double(aim.point[0]), double(aim.point[1]), double(aim.point[2])};
            point[axis] = clamp_point(n.value);
            if (send(2, point[0], point[1], point[2], !e.released)) {
                n.sent_at = now;
                n.streaming = true;
                n.pending_until = now + 0.6;
            }
        }
    }
    if (k::Button("From camera##rig-look-from", from_width) && !d.measuring) {
        if (send(2, clamp_point(sandbox.camera_position[0]),
                 clamp_point(sandbox.camera_position[1]), clamp_point(sandbox.camera_position[2]),
                 false)) {
            for (auto& entry : d.numbers)
                if (!entry.second.active)
                    entry.second.pending_until = 0;
        }
    }
    k::ItemTooltip("Aim at where the viewport camera is now.");
    k::EndRow();
}

void face_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                  unsigned selected_index, std::uint32_t features, bool looking_live) {
    auto& value = sandbox.detail_edit.value;
    const bool eyes = (features & rig::kFeatureEyes) != 0;
    k::BeginRow(30, 8);
    if (eyes) {
        bool look = value[std::size_t(rig::Detail::LookAt)] != 0;
        if (k::Checkbox("Look at camera##rig-face-look", &look) && !d.measuring) {
            value[std::size_t(rig::Detail::LookAt)] = look ? 1 : 0;
            detail_commit(d, sandbox, selected_index, rig::DetailGroup::Face);
        }
        k::InfoButton("##rig-face-info",
                      "The eyes follow the viewport camera as it moves, within this hero's "
                      "natural limits, and ease back to rest when the camera goes behind the "
                      "head; the eyelids follow the eyes. Head follow turns the head part of "
                      "the way too.");
        sandbox.rig_rects[12] = last_item_rect();
        (void)looking_live;
    } else {
        const char* note =
            (features & rig::kFeatureTongue)
                ? "This hero's stock model exposes jaw and tongue bones only (no eyes, "
                  "eyelids, brows or lips)."
                : "This hero's stock model exposes jaw bones only (no eyes, eyelids, "
                  "brows or lips).";
        k::InfoButton("##rig-face-info", note);
        sandbox.rig_rects[12] = last_item_rect();
    }
    // Face Cap: the desktop Face Capture window (Live Link / webcam takes onto
    // the Anim timeline), right before Reset. A quiet dot shows its state:
    // red while recording, cobalt while a source is live.
    const bool face_edited = group_edited(value, rig::DetailGroup::Face);
    const bool expr_edited = group_edited(value, rig::DetailGroup::FaceExpr);
    const bool lr_edited = group_edited(value, rig::DetailGroup::FaceLR);
    {
        const auto audio = editor_anim_audio_snapshot();
        const bool recording = audio && audio->face_cap_recording();
        const bool active = audio && audio->face_cap_active();
        const bool dot = recording || active;
        const float reset_w = std::ceil(k::TextWidth("Reset")) + 26;
        const float cap_w = std::ceil(k::TextWidth("Face Cap")) + 26 + (dot ? 12.0f : 0.0f);
        k::Spring(cap_w + 8 + reset_w);
        if (k::Button(dot ? "   Face Cap###rig-face-cap" : "Face Cap###rig-face-cap", cap_w,
                      k::Btn::Secondary) &&
            !d.measuring)
            d.send(EditorAction::SceneOpenFaceCapture, 0.0);
        const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        sandbox.rig_rects[36] = ImVec4(lo.x, lo.y, hi.x, hi.y);
        if (dot) {
            const float s = k::Scale();
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(lo.x + 14 * s, (lo.y + hi.y) * .5f), 3.5f * s,
                recording ? t::U32(t::Rgb(0xE5534B)) : t::U32(t::key_gold), 12);
        }
        k::ItemTooltip(recording ? "Face Capture is recording onto the Anim timeline. Click "
                                   "to bring its desktop window forward."
                       : active  ? "Face Capture is live. Click to bring its desktop window "
                                   "forward."
                                 : "Face Capture: record Live Link Face or webcam facial "
                                   "mocap onto this hero's Anim timeline (opens on the "
                                   "desktop).");
    }
    // Reset clears eyes, expression and L/R deltas together as one undo step.
    if (k::Button("Reset##rig-face-reset",
                  std::ceil(k::TextWidth("Reset")) + 26, k::Btn::Secondary,
                  !(face_edited || expr_edited || lr_edited)) && !d.measuring) {
        const int merge = (int(face_edited) + int(expr_edited) + int(lr_edited)) > 1 ? 2 : 0;
        if (face_edited) {
            for (std::size_t i = rig::kDetailGroupSize; i < 2 * rig::kDetailGroupSize; ++i)
                value[i] = 0;
            detail_commit(d, sandbox, selected_index, rig::DetailGroup::Face, merge);
        }
        if (expr_edited) {
            for (std::size_t i = 3 * rig::kDetailGroupSize; i < 4 * rig::kDetailGroupSize; ++i)
                value[i] = 0;
            detail_commit(d, sandbox, selected_index, rig::DetailGroup::FaceExpr, merge);
        }
        if (lr_edited) {
            for (std::size_t i = 4 * rig::kDetailGroupSize; i < 5 * rig::kDetailGroupSize; ++i)
                value[i] = 0;
            detail_commit(d, sandbox, selected_index, rig::DetailGroup::FaceLR, merge);
        }
    }
    k::ItemTooltip("Eyes, look and expression back to rest.");
    k::EndRow();
    if (eyes && value[std::size_t(rig::Detail::LookAt)] != 0)
        look_target_rows(d, sandbox, item, selected_index);
    k::VGap(8);
    bool active = false;
    const bool look_on = value[std::size_t(rig::Detail::LookAt)] != 0;
    if (eyes) {
        detail_slider(d, sandbox, item, selected_index, rig::Detail::HeadFollow, nullptr, !look_on,
                      active);
        detail_slider(d, sandbox, item, selected_index, rig::Detail::EyeYaw, nullptr, false, active);
        detail_slider(d, sandbox, item, selected_index, rig::Detail::EyePitch, nullptr, false, active);
    }
    // Expression presets: two calm rows of four pills. A click sets the
    // expression at full Strength; clicking the lit pill clears it.
    if (rig::has_face_presets(features)) {
        if (eyes)
            k::VGap(4);
        k::BeginRow(18, 6);
        k::Text("Expression", t::text_dim, k::Role::Small, 18);
        k::EndRow();
        k::VGap(6);
        static constexpr const char* kTips[] = {
            "",
            "A smile that reaches the eyes: corners and cheeks up, a soft squint.",
            "Brows down and in, a hard squint, nose and lips tight.",
            "Inner brows up, the mouth turned down, the chin pushed up.",
            "Brows and forehead high, eyes wide, the jaw dropped.",
            "A one-sided smile on the left, the right corner pressed.",
            "A light frown with narrowed eyes.",
            "Brows down, the mouth stretched wide open.",
            "The left eye closed with its cheek and corner raised.",
        };
        const int preset = value[std::size_t(rig::Detail::FacePreset)];
        for (int row = 0; row < 2; ++row) {
            k::BeginRow(30, 4);
            const float pill = std::floor((k::Avail() - 3.0f * 4.0f) / 4.0f);
            for (int at = 0; at < 4; ++at) {
                const int id = 1 + row * 4 + at;
                const bool supported = rig::face_preset_supported(rig::FacePreset(id), features);
                char label[48];
                std::snprintf(label, sizeof(label), "%s##rig-face-preset-%d",
                              rig::kFacePresetLabels[id], id);
                if (k::Tab(label, preset == id && supported, pill, !supported) && !d.measuring) {
                    const bool clear = preset == id;
                    value[std::size_t(rig::Detail::FacePreset)] = std::int8_t(clear ? 0 : id);
                    value[std::size_t(rig::Detail::ExprStrength)] = std::int8_t(clear ? 0 : 100);
                    detail_commit(d, sandbox, selected_index, rig::DetailGroup::FaceExpr);
                }
                k::ItemTooltip(supported ? kTips[id] : "This hero's face has no bones for it.");
                sandbox.rig_rects[13] = last_item_rect();
            }
            k::EndRow();
            k::VGap(4);
        }
        k::VGap(6);
        const int cur_preset = value[std::size_t(rig::Detail::FacePreset)];
        const bool preset_active =
            cur_preset > 0 && cur_preset < int(rig::FacePreset::Count) &&
            rig::face_preset_supported(rig::FacePreset(cur_preset), features);
        detail_slider(d, sandbox, item, selected_index, rig::Detail::ExprStrength, nullptr,
                      !preset_active, active);
    }
    // Fine-tune: only what this face has bones for, on top of the preset.
    const struct {
        rig::Detail detail;
        std::uint32_t feature;
    } expressions[] = {{rig::Detail::Blink, rig::kFeatureBlink},
                       {rig::Detail::Squint, rig::kFeatureSquint},
                       {rig::Detail::Smile, rig::kFeatureSmile},
                       {rig::Detail::Brows, rig::kFeatureBrows},
                       {rig::Detail::BrowTilt, rig::kFeatureBrows},
                       {rig::Detail::Sneer, rig::kFeatureNose},
                       {rig::Detail::MouthPucker, rig::kFeatureLips},
                       {rig::Detail::Jaw, rig::kFeatureJaw},
                       {rig::Detail::JawSide, rig::kFeatureJawSide},
                       {rig::Detail::Tongue, rig::kFeatureTongue}};
    for (const auto& e : expressions)
        if (features & e.feature)
            detail_slider(d, sandbox, item, selected_index, e.detail, nullptr, false, active);
    mark_drag(sandbox.detail_edit, active);
}

void extras_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                    unsigned selected_index, std::uint32_t features) {
    auto& value = sandbox.detail_edit.value;
    const int kinds = int((features & rig::kFeatureKrill) != 0) +
                      int((features & rig::kFeatureWings) != 0) +
                      int((features & rig::kFeatureTail) != 0);
    bool active = false;
    bool first = true;
    const auto caption = [&](const char* text) {
        // A dim caption names each kind only when the hero has several.
        k::BeginRow(18, 6);
        if (kinds > 1)
            k::Text(text, t::text_dim, k::Role::Small, 18);
        if (first) {
            if (section_reset("Reset##rig-extras-reset",
                              group_edited(value, rig::DetailGroup::Extras)) &&
                !d.measuring) {
                // Extras only: the expression group after it stays.
                for (std::size_t i = 2 * rig::kDetailGroupSize; i < 3 * rig::kDetailGroupSize;
                     ++i)
                    value[i] = 0;
                detail_commit(d, sandbox, selected_index, rig::DetailGroup::Extras);
            }
            k::ItemTooltip("Every extra back to the base pose.");
        }
        k::EndRow();
        k::VGap(first ? 10 : 6);
        first = false;
    };
    if (features & rig::kFeatureKrill) {
        caption("Krill");
        for (rig::Detail detail : {rig::Detail::KrillYaw, rig::Detail::KrillPitch,
                                   rig::Detail::KrillArms, rig::Detail::KrillBend})
            detail_slider(d, sandbox, item, selected_index, detail, nullptr, false, active);
    }
    if (features & rig::kFeatureWings) {
        caption("Wings");
        for (rig::Detail detail : {rig::Detail::WingFlap, rig::Detail::WingFold})
            detail_slider(d, sandbox, item, selected_index, detail, nullptr, false, active);
    }
    if (features & rig::kFeatureTail) {
        caption("Tail");
        for (rig::Detail detail : {rig::Detail::TailCurl, rig::Detail::TailSway})
            detail_slider(d, sandbox, item, selected_index, detail, nullptr, false, active);
    }
    mark_drag(sandbox.detail_edit, active);
}

// ----- Pose page: Limb IK ----------------------------------------------------------
// One SceneSandboxRigIk (action 177): op 0..3 one limb ([1..3] model-space
// target, [4] roll, [5] on / off), 4 the pelvis offset ([1]), 5 every limb off
// and the pelvis back to 0, 6 one baked bone override ([1] key, [2..4] pitch,
// yaw, roll), 7 legs Limit (0) / Stretch (1) in [1]. [6] the undo mode:
// kIkStandalone its own step, kIkDragMerge folds a drag / slider into the
// previous drag step of the character, and a batch token (2..0x7FFFFFFF) that
// every event of one Pin feet or Off click shares makes the click exactly one
// step that never merges with an earlier or later edit.
constexpr std::uint32_t kIkStandalone = 0, kIkDragMerge = 1, kIkFirstBatch = 2,
                        kIkLastBatch = 0x7FFFFFFFu;

// A fresh batch token per multi-event click; it wraps past 0x7FFFFFFF back
// to the first one, far beyond any undo history.
std::uint32_t next_ik_batch_token() {
    static std::uint32_t next = kIkFirstBatch;
    const std::uint32_t token = next;
    next = next >= kIkLastBatch ? kIkFirstBatch : next + 1u;
    return token;
}

bool ik_send(RailDesignState& d, unsigned selected_index, int op, const double (&v)[5],
             std::uint32_t merge_mode) {
    CameraPose p{};
    p[0] = double(op);
    for (int i = 0; i < 5; ++i)
        p[std::size_t(i) + 1] = v[i];
    p[6] = double(std::min(merge_mode, kIkLastBatch));
    return d.send(EditorAction::SceneSandboxRigIk, selected_index, &p);
}

bool ik_send_limb(RailDesignState& d, unsigned selected_index, rig::Limb limb,
                  const rig::LimbTarget& target, std::uint32_t merge_mode) {
    double v[5]{};
    if (target.enabled) {
        for (int axis = 0; axis < 3; ++axis)
            v[axis] = double(rig::quantize_ik_target(target.target[axis]));
        v[3] = double(rig::quantize_ik_roll(target.roll));
        v[4] = 1.0;
    }
    return ik_send(d, selected_index, int(limb), v, merge_mode);
}

// Where a limb starts when it is turned on (or snapped back): exactly where
// the FK pose holds its hand or ankle, bending to its current side. The
// target is quantized as the wire carries it, so the pending edit matches
// the value Python publishes back.
rig::LimbTarget ik_at_pose(const scene_sandbox_runtime::RigInfo& info, std::size_t limb) {
    rig::LimbTarget target{};
    target.enabled = true;
    for (int axis = 0; axis < 3; ++axis)
        target.target[axis] = rig::quantize_ik_target(info.ik_fk_end[limb][axis]);
    target.roll = rig::quantize_ik_roll(info.ik_natural_roll[limb]);
    return target;
}

// Whether `pose` already holds `bone` at the baked angles (an absent
// override is the zero rotation).
bool ik_bake_matches(const rig::Pose* pose, const rig::BoneOverride& bone) {
    rig::BoneAngles held{};
    if (pose)
        if (const rig::BoneAngles* found = pose->find(bone.key))
            held = *found;
    constexpr float kTolerance = 1e-3f;
    return std::abs(held.pitch - bone.angles.pitch) <= kTolerance &&
           std::abs(held.yaw - bone.angles.yaw) <= kTolerance &&
           std::abs(held.roll - bone.angles.roll) <= kTolerance;
}

// Whether Off bakes `limb`: the runtime solved it and handed its rotations.
bool ik_bakes(const scene_sandbox_runtime::RigInfo* info, std::size_t limb) {
    return info && (info->ik_solved & (1u << limb)) && !info->ik_bake[limb].empty();
}

// The exact number of events ik_limb_off() queues for `limb`: one per baked
// bone that actually changes, then the limb off.
std::size_t count_limb_off_events(const scene_sandbox_runtime::RigInfo* info,
                                  const rig::Pose* pose, std::size_t limb) {
    std::size_t count = 1;
    if (ik_bakes(info, limb))
        for (const auto& bone : info->ik_bake[limb])
            count += ik_bake_matches(pose, bone) ? 0 : 1;
    return count;
}

// Turn one limb off and keep its pose: its solved rotations become plain
// bone overrides (one event per bone that actually changes), then the limb
// goes off. Every event carries `merge_mode` (the click's batch token), so
// the whole click is one undo step. A limb the runtime has not solved just
// goes off. The caller checks editor_event_ring_free() against
// count_limb_off_events() first; false when an event still could not be
// queued: the caller keeps its local state so the next click retries.
bool ik_limb_off(RailDesignState& d, unsigned selected_index,
                 const scene_sandbox_runtime::RigInfo* info, const rig::Pose* pose,
                 std::size_t limb, std::uint32_t merge_mode) {
    if (ik_bakes(info, limb))
        for (const auto& bone : info->ik_bake[limb]) {
            if (ik_bake_matches(pose, bone))
                continue;
            const double v[5]{double(bone.key), double(bone.angles.pitch),
                              double(bone.angles.yaw), double(bone.angles.roll), 0.0};
            if (!ik_send(d, selected_index, 6, v, merge_mode))
                return false;
        }
    return ik_send_limb(d, selected_index, rig::Limb(limb), rig::LimbTarget{}, merge_mode);
}

// Limb IK: Pin feet, the (i) and Reset; Pelvis height; the centred limb
// pills; then the selected limb's target, its Elbow / Knee roll, Snap to pose
// and Off. Every step is one undo step; drags merge into one per character.
void ik_section(RailDesignState& d, SandboxUiState& sandbox, unsigned selected_index,
                const scene_sandbox_runtime::RigInfo* info, const rig::Pose* pose,
                std::uint32_t mask) {
    auto& edit = sandbox.ik_edit;
    rig::LimbIk& value = edit.value;
    const double now = ImGui::GetTime();
    const bool live = info != nullptr && !d.measuring;
    // A playing clip that moves the legs owns them (the runtime bypasses leg
    // IK while it runs); Bind previews the rest rig without any IK.
    const bool legs_by_clip = info && info->clip_driving_legs;
    const bool bind_mode = info && info->preset == rig::Preset::Bind;
    static constexpr const char* kLegsByClipTip = "Playing clip owns the legs. Pause or stop it "
                                                  "to use leg IK.";
    if (sandbox.ik_limb >= 0 &&
        (sandbox.ik_limb >= int(rig::kLimbCount) || !(mask & (1u << sandbox.ik_limb))))
        sandbox.ik_limb = -1;
    constexpr std::uint32_t kLegs =
        (1u << std::size_t(rig::Limb::LegL)) | (1u << std::size_t(rig::Limb::LegR));
    const auto hold = [&] { edit.until = now + 1.0; };
    // Pin feet, the (i), then this section's Reset.
    k::BeginRow(30, 8);
    if ((mask & kLegs) == kLegs) {
        bool pinned = value.limbs[std::size_t(rig::Limb::LegL)].enabled &&
                      value.limbs[std::size_t(rig::Limb::LegR)].enabled;
        if (k::Checkbox("Pin feet##rig-ik-pin", &pinned, legs_by_clip) && live && !legs_by_clip) {
            // Pin feet is exactly one undo step: every event of the click (both
            // legs, their bakes) shares one fresh batch token. The click is
            // queued whole or not at all; a leg only changes locally once its
            // events were queued.
            std::size_t needed = 0;
            for (rig::Limb leg : {rig::Limb::LegL, rig::Limb::LegR}) {
                const std::size_t at = std::size_t(leg);
                if (pinned && !value.limbs[at].enabled)
                    needed += 1;
                else if (!pinned && value.limbs[at].enabled)
                    needed += count_limb_off_events(info, pose, at);
            }
            if (needed > 0 && editor_event_ring_free() >= needed) {
                const std::uint32_t token = next_ik_batch_token();
                bool changed = false;
                for (rig::Limb leg : {rig::Limb::LegL, rig::Limb::LegR}) {
                    const std::size_t at = std::size_t(leg);
                    if (pinned && !value.limbs[at].enabled) {
                        const rig::LimbTarget next = ik_at_pose(*info, at);
                        if (!ik_send_limb(d, selected_index, leg, next, token))
                            break;
                        value.limbs[at] = next;
                        changed = true;
                    } else if (!pinned && value.limbs[at].enabled) {
                        if (!ik_limb_off(d, selected_index, info, pose, at, token))
                            break;
                        value.limbs[at] = rig::LimbTarget{};
                        changed = true;
                    }
                }
                if (changed)
                    hold();
            }
        }
        if (legs_by_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            k::ShowTooltip("Pause or stop the playing clip to pin feet.");
        sandbox.rig_rects[16] = last_item_rect();
    }
    k::InfoButton("##rig-ik-info",
                  "Enable a limb to drag its diamond handle in 3D. Pin feet locks both ankles "
                  "while lowering Pelvis height (switch Legs to Stretch to lift past natural "
                  "reach).");
    sandbox.rig_rects[18] = last_item_rect();
    if (section_reset("Reset##rig-ik-reset", value.active()) && live) {
        const double zero[5]{};
        if (ik_send(d, selected_index, 5, zero, kIkStandalone)) {
            value = rig::LimbIk{};
            sandbox.ik_limb = -1;
            hold();
        }
    }
    sandbox.rig_rects[20] = last_item_rect();
    k::ItemTooltip("Every limb back to its pose and the pelvis to rest.");
    k::EndRow();
    if (legs_by_clip && (mask & kLegs)) {
        k::VGap(6);
        k::Notice("Playing clip owns the legs. Pause or stop it to pin feet.");
    }
    if (bind_mode) {
        k::VGap(6);
        k::Notice("Bind pose preview is active. Switch to Posed to see IK.");
    }
    k::VGap(8);
    // Pelvis height: lowers or lifts the hips; pinned feet stay planted. While
    // a playing clip owns the legs the runtime drops the pelvis with the leg
    // pins unless an arm IK still holds it (rig::LimbIk::without_leg_pins), so
    // the slider would be dead: it is disabled then.
    const bool any_leg = value.limbs[std::size_t(rig::Limb::LegL)].enabled ||
                         value.limbs[std::size_t(rig::Limb::LegR)].enabled;
    const bool any_arm = value.limbs[std::size_t(rig::Limb::ArmL)].enabled ||
                         value.limbs[std::size_t(rig::Limb::ArmR)].enabled;
    const bool pelvis_by_clip = legs_by_clip && any_leg && !any_arm;
    bool active = false;
    {
        float z = value.pelvis_z;
        f::SliderOpts opts = f::Resets(0.0f, info == nullptr || pelvis_by_clip);
        opts.snapStep = 2.0f;
        opts.typeFmt = "%.1f";
        const auto e = stage_slider("Pelvis height###rig-ik-pelvis", &z, -rig::kPelvisMax,
                                     rig::kPelvisMax, "%.1f", 86, 230, opts);
        sandbox.rig_rects[17] = last_item_rect();
        if (pelvis_by_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            k::ShowTooltip("Playing clip owns the legs and pelvis. Pause or stop it, or turn on "
                           "an arm IK, to set Pelvis height.");
        active |= e.active && !pelvis_by_clip;
        if ((e.changed || e.released) && live && !pelvis_by_clip) {
            const float next = rig::quantize_pelvis(z);
            const bool moved = next != value.pelvis_z;
            value.pelvis_z = next;
            hold();
            if ((moved || e.released) && (e.released || now - edit.sent_at >= 0.03)) {
                const double v[5]{double(next), 0, 0, 0, 0};
                if (ik_send(d, selected_index, int(rig::kIkPelvisPart), v, kIkDragMerge))
                    edit.sent_at = now;
            }
        }
    }
    // Legs: Limit | Stretch (one undo step each).
    if ((mask & kLegs) == kLegs) {
        k::VGap(8);
        k::BeginRow(30, 4);
        k::Text("Legs", t::text_muted, k::Role::Body, 30.0f, 76.0f);
        static constexpr const char* kReachTip =
            "Limit clamps legs at natural length; Stretch extends up to 1.35x to stay locked on "
            "distant targets.";
        for (int option = 0; option < 2; ++option) {
            const bool on = value.stretch == (option == 1);
            if (k::Tab(option ? "Stretch##rig-ik-stretch" : "Limit##rig-ik-limit", on, 72.0f,
                       info == nullptr || legs_by_clip) &&
                !on && live && !legs_by_clip) {
                const bool stretch = option == 1;
                const double v[5]{stretch ? 1.0 : 0.0, 0, 0, 0, 0};
                if (ik_send(d, selected_index, 7, v, kIkStandalone)) {
                    value.stretch = stretch;
                    hold();
                }
            }
            sandbox.rig_rects[36 + option] = last_item_rect();
            if (legs_by_clip) {
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    k::ShowTooltip(kLegsByClipTip);
            } else {
                k::ItemTooltip(kReachTip);
            }
        }
        k::EndRow();
    }
    k::VGap(10);
    // L Arm | R Arm | L Leg | R Leg, centred: a click turns the limb on where it
    // already is and selects it; an enabled limb carries a small accent dot.
    {
        int count = 0;
        for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb)
            count += (mask & (1u << limb)) ? 1 : 0;
        constexpr float kPill = 72.0f, kGap = 4.0f;
        k::BeginRow(30, kGap);
        const float row = float(count) * kPill + float(std::max(count - 1, 0)) * kGap;
        const float lead = std::floor((k::Avail() - row) * 0.5f);
        if (lead > 0.0f)
            k::HGap(lead);
        for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb) {
            if (!(mask & (1u << limb)))
                continue;
            char label[48];
            std::snprintf(label, sizeof(label), "%s##rig-ik-limb-%zu", rig::kLimbLabels[limb],
                          limb);
            // While a playing clip owns the legs a leg pill cannot turn its
            // (dead) IK on; an already enabled leg stays selectable for Off.
            const bool leg = limb >= std::size_t(rig::Limb::LegL);
            const bool leg_blocked = leg && legs_by_clip && !value.limbs[limb].enabled;
            if (k::Tab(label, sandbox.ik_limb == int(limb), kPill, leg_blocked) && live &&
                !leg_blocked) {
                if (!value.limbs[limb].enabled) {
                    const rig::LimbTarget next = ik_at_pose(*info, limb);
                    if (ik_send_limb(d, selected_index, rig::Limb(limb), next, kIkStandalone)) {
                        value.limbs[limb] = next;
                        sandbox.ik_limb = int(limb);
                        hold();
                    }
                } else {
                    sandbox.ik_limb = int(limb);
                }
            }
            if (leg && legs_by_clip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kLegsByClipTip);
            const ImVec4 pill = last_item_rect();
            ImVec4& row_rect = sandbox.rig_rects[15];
            row_rect = row_rect.z > row_rect.x
                           ? ImVec4(std::min(row_rect.x, pill.x), std::min(row_rect.y, pill.y),
                                    std::max(row_rect.z, pill.z), std::max(row_rect.w, pill.w))
                           : pill;
            if (value.limbs[limb].enabled) {
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float s = k::Scale();
                ImGui::GetWindowDrawList()->AddCircleFilled(
                    ImVec2(max.x - 8.0f * s, min.y + 8.0f * s), 2.5f * s,
                    ImGui::GetColorU32(t::text_primary), 10);
            }
        }
        k::EndRow();
    }
    // The selected limb: its target, its bend roll, Snap to pose and Off.
    const int selected = sandbox.ik_limb;
    if (selected >= 0 && value.limbs[std::size_t(selected)].enabled) {
        const std::size_t at = std::size_t(selected);
        rig::LimbTarget& limb = value.limbs[at];
        // A leg a playing clip owns is dead IK: its target, Knee roll and Snap
        // to pose are disabled; Off stays so a pre-existing pin can go.
        const bool leg_dead = at >= std::size_t(rig::Limb::LegL) && legs_by_clip;
        const auto dead_tip = [&] {
            if (leg_dead && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(kLegsByClipTip);
        };
        const auto push = [&](bool released) {
            hold();
            if (released || now - edit.sent_at >= 0.03)
                if (ik_send_limb(d, selected_index, rig::Limb(at), limb, kIkDragMerge))
                    edit.sent_at = now;
        };
        k::VGap(10);
        k::BeginRow(30, 6);
        const float field = std::floor((k::Avail() - 3.0f * 12.0f - 5.0f * 6.0f) / 3.0f);
        static constexpr const char* kAxes[3] = {"X", "Y", "Z"};
        // A diamond drag on this limb shows its live target here.
        const auto& drag = sandbox.ik_drag;
        const bool dragged = drag.active && drag.uid == edit.uid && drag.limb == selected;
        for (int axis = 0; axis < 3; ++axis) {
            k::Text(kAxes[axis], t::text_muted, k::Role::Body, 18.0f, 12.0f, k::Align::Center);
            char id[32];
            std::snprintf(id, sizeof(id), "##rig-ik-%zu-%d", at, axis);
            double v = double(dragged ? drag.live[axis] : limb.target[axis]);
            const double reset = info ? double(info->ik_fk_end[at][axis]) : v;
            const auto e =
                f::DragField(id, &v, 0.1, reset, field, info == nullptr || leg_dead, 1.0);
            dead_tip();
            active |= e.active && !leg_dead;
            if ((e.changed || e.released) && live && !dragged && !leg_dead) {
                // Quantized as the wire carries it, so the pending edit
                // matches the value Python publishes back.
                const float next = rig::quantize_ik_target(float(std::clamp(
                    v, -double(rig::kIkTargetLimit), double(rig::kIkTargetLimit))));
                const bool moved = next != limb.target[axis];
                limb.target[axis] = next;
                if (moved || e.released)
                    push(e.released);
            }
        }
        k::EndRow();
        k::VGap(8);
        {
            const bool leg = at >= std::size_t(rig::Limb::LegL);
            char label[48];
            std::snprintf(label, sizeof(label), "%s###rig-ik-roll-%zu",
                          leg ? "Knee roll" : "Elbow roll", at);
            float roll = limb.roll;
            f::SliderOpts opts = f::Resets(0.0f, info == nullptr || leg_dead);
            opts.snapStep = 15.0f;
            opts.typeFmt = "%.0f";
            const auto e = stage_slider(label, &roll, -rig::kIkRollMax, rig::kIkRollMax,
                                         "%.0f\xC2\xB0", 86, 230, opts);
            sandbox.rig_rects[19] = last_item_rect();
            dead_tip();
            active |= e.active && !leg_dead;
            if ((e.changed || e.released) && live && !leg_dead) {
                const float next = rig::quantize_ik_roll(roll);
                const bool moved = next != limb.roll;
                limb.roll = next;
                if (moved || e.released)
                    push(e.released);
            }
        }
        k::VGap(8);
        k::BeginRow(30, 6);
        const float half = std::floor((k::Avail() - 6.0f) * 0.5f);
        if (k::Button("Snap to pose##rig-ik-snap", half, k::Btn::Secondary,
                      info == nullptr || leg_dead) &&
            live && !leg_dead) {
            const rig::LimbTarget next = ik_at_pose(*info, at);
            if (ik_send_limb(d, selected_index, rig::Limb(at), next, kIkStandalone)) {
                limb = next;
                hold();
            }
        }
        if (leg_dead)
            dead_tip();
        else
            k::ItemTooltip("Move the target back to where the pose holds the limb.");
        // Off is one undo step: its bakes and the limb off share one fresh
        // batch token, and the click is queued whole or not at all.
        if (k::Button("Off##rig-ik-off", half, k::Btn::Secondary, info == nullptr) && live &&
            editor_event_ring_free() >= count_limb_off_events(info, pose, at) &&
            ik_limb_off(d, selected_index, info, pose, at, next_ik_batch_token())) {
            limb = rig::LimbTarget{};
            sandbox.ik_limb = -1;
            hold();
        }
        k::ItemTooltip("Stop driving this limb; it keeps its current pose.");
        k::EndRow();
    }
    mark_drag(edit, active);
}

// The Rig drawer body under the sticky header: the Pose page (3D workflow
// bar, then the exclusive Quick pose, Limb IK, Hands, Face, Extras and
// Selected bone sections) or the Clips / Cloth pages.
// ----- Pose page: Appearance ------------------------------------------------------
// One SceneSandboxRigMeshGroups (action 178): op 0 sets the mask (two exact
// 32-bit words), op 1 goes back to the model default.
bool mesh_send(RailDesignState& d, unsigned selected_index, std::uint64_t mask, bool reset) {
    CameraPose p{};
    p[0] = reset ? 1.0 : 0.0;
    if (!reset) {
        p[1] = double(std::uint32_t(mask & 0xFFFFFFFFu));
        p[2] = double(std::uint32_t(mask >> 32));
    }
    return d.send(EditorAction::SceneSandboxRigMeshGroups, selected_index, &p);
}

// The character's bodygroups and hero props, rebuilt only when the row or
// its published mesh group names change (never per frame).
SandboxUiState::AppearanceEdit& appearance_of(SandboxUiState& sandbox, const ss::Item& item,
                                               const scene_sandbox_runtime::RigInfo* info) {
    auto& a = sandbox.appearance;
    if (a.uid != item.uid || a.model != item.wire_model) {
        a = {};
        a.uid = item.uid;
        a.model = item.wire_model;
        a.props = rig::hero_props_for(item.wire_model);
    }
    static const std::vector<std::string> kNone;
    const auto& names = info && info->mesh_loaded ? info->mesh_groups : kNone;
    if (a.names != names) {
        a.names = names;
        rig::MeshGroups groups;
        groups.names = names;
        groups.valid = true;
        a.bodies = rig::bodygroups(groups);
    }
    return a;
}

// Whether the Appearance section has anything to offer: more than one
// bodygroup choice.
bool appearance_offered(const SandboxUiState::AppearanceEdit& a) {
    std::size_t choices = 0;
    for (const auto& body : a.bodies)
        choices += body.groups.size();
    return choices > 1;
}

// The mask the toggles show: a click still travelling, else the published
// pick, else the model default.
std::uint64_t appearance_mask(SandboxUiState::AppearanceEdit& a,
                              const scene_sandbox_runtime::RigInfo* info, const rig::Pose* pose,
                              double now) {
    const std::uint64_t published =
        pose && pose->mesh.active ? pose->mesh.mask : info ? info->mesh_default : ~0ull;
    if (a.mask_until >= 0 && now < a.mask_until && a.mask != published)
        return a.mask;
    a.mask_until = -1;
    return published;
}

// Bodygroups: a pill row per bodygroup with two or three choices, a dropdown
// for more, a checkbox for a lone part. Every click is one undo step.
void appearance_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                        unsigned selected_index, const scene_sandbox_runtime::RigInfo* info,
                        const rig::Pose* pose) {
    auto& a = appearance_of(sandbox, item, info);
    const double now = ImGui::GetTime();
    const bool live = info != nullptr && !d.measuring;
    std::size_t choices = 0;
    for (const auto& body : a.bodies)
        choices += body.groups.size();
    if (choices > 1) {
        const bool usable = info && info->mesh_supported;
        // Only the groups the model has: an unread spawn mask of ~0 must not
        // carry stray high bits into a pick.
        const std::size_t group_count = std::min(a.names.size(), rig::kMaxMeshGroups);
        const std::uint64_t all_bits =
            group_count >= 64 ? ~0ull : ((std::uint64_t(1) << group_count) - 1);
        const std::uint64_t shown = appearance_mask(a, info, pose, now) & all_bits;
        const bool picked = pose && pose->mesh.active;
        const auto commit = [&](std::uint64_t next) {
            if (next == shown || !live || !usable)
                return;
            a.mask = next;
            a.mask_until = now + 1.0;
            mesh_send(d, selected_index, next, false);
        };
        // Caption, the (i), then this part's Reset.
        k::BeginRow(18, 8);
        k::Text("Bodygroups", t::text_dim, k::Role::Small, 18);
        k::InfoButton("##rig-appearance-info",
                      usable ? "Show or hide parts of the hero's model: a held weapon, an "
                               "alternate hand, a head. Reset returns to the model default. "
                               "Some heroes' weapons are baked into the body mesh and have "
                               "no separate toggle."
                             : "Bodygroups are not available on this game build.");
        sandbox.rig_rects[25] = last_item_rect();
        if (section_reset("Reset##rig-appearance-reset", picked && usable) && live) {
            a.mask_until = -1;
            mesh_send(d, selected_index, 0, true);
        }
        sandbox.rig_rects[23] = last_item_rect();
        k::ItemTooltip("Every part back to the model default.");
        k::EndRow();
        k::VGap(8);
        f::Greyed grey(!usable);
        bool first = true;
        const auto mark = [&] {
            if (first)
                sandbox.rig_rects[22] = last_item_rect();
            first = false;
        };
        for (std::size_t b = 0; b < a.bodies.size(); ++b) {
            const rig::Bodygroup& body = a.bodies[b];
            const std::size_t n = body.groups.size();
            char id[64];
            if (n == 1) {
                bool on = (shown >> body.groups[0]) & 1u;
                std::snprintf(id, sizeof(id), "%s##rig-body-%zu", body.choices[0].c_str(), b);
                k::BeginRow(18, 8);
                if (k::Checkbox(id, &on, !usable))
                    commit(rig::with_mesh_group(shown, body.groups[0], on));
                mark();
                k::EndRow();
                k::VGap(8);
                continue;
            }
            k::BeginRow(30, 6);
            k::Label(sandbox_fit(body.label, 76, k::Role::Body).c_str(), 76);
            if (n <= 3) {
                const float width = std::floor((k::Avail() - 6.0f * float(n - 1)) / float(n));
                // One pill lights even when the mask shows several choices;
                // a click on any pill commits when it changes the mask.
                const int current = rig::bodygroup_current(shown, body);
                for (std::size_t c = 0; c < n; ++c) {
                    const bool on = int(c) == current;
                    const std::string text = sandbox_fit(body.choices[c], width - 16, k::Role::Body);
                    std::snprintf(id, sizeof(id), "%s##rig-body-%zu-%zu", text.c_str(), b, c);
                    if (k::Tab(id, on, width))
                        commit(rig::with_bodygroup_choice(shown, body, c));
                    mark();
                }
            } else {
                std::vector<const char*> items;
                const int current = rig::bodygroup_current(shown, body);
                for (std::size_t c = 0; c < n; ++c)
                    items.push_back(body.choices[c].c_str());
                int pick = current;
                std::snprintf(id, sizeof(id), "##rig-body-%zu", b);
                if (k::Dropdown(id, &pick, items.data(), int(n), k::Avail(), !usable) &&
                    pick != current && pick >= 0)
                    commit(rig::with_bodygroup_choice(shown, body, std::size_t(pick)));
                mark();
            }
            k::EndRow();
            k::VGap(8);
        }
    }
}

// A calm 18 px secondary button for a row that must not grow (the Pose
// page's Show bones row): Kara's button fill and Small text.
bool compact_button(const char* label, float width, bool disabled, bool measuring) {
    const ImRect r = k::Place(width, 18);
    const ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hovered = false, held = false, pressed = false;
    if (!disabled && !measuring)
        pressed = ImGui::ButtonBehavior(r, id, &hovered, &held);
    else
        hovered = ImGui::IsMouseHoveringRect(r.Min, r.Max) && !measuring;
    const float scale = k::Scale();
    const ImVec4 fill = disabled ? t::bg_field_soft
                        : held   ? t::button_pressed
                        : hovered ? t::button_hover
                                  : t::button_default;
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(r.Min, r.Max, t::U32(fill), 4 * scale);
    const char* end = ImGui::FindRenderedTextEnd(label);
    const std::string text(label, end);
    const float text_width = k::TextWidth(text.c_str(), k::Role::Small) * scale;
    k::PaintText(dl, k::Role::Small, text.c_str(),
                 ImVec2(std::floor(r.Min.x + (r.GetWidth() - text_width) * .5f), r.Min.y), 18,
                 t::U32(disabled ? t::text_dim : t::text_primary));
    return pressed;
}

// Pose Library (Rig drawer Pose page): the six built-ins and the saved poses
// listed from poses.idx (dolly/pose_library.py), reloaded on an mtime change.
sc::poses::PoseCache& pose_library_cache() {
    static sc::poses::PoseCache cache;
    return cache;
}

const std::vector<sc::poses::Entry>& pose_library_entries() {
    auto& cache = pose_library_cache();
    cache.update(sc::poses::default_dir(), ImGui::GetTime());
    return cache.entries();
}

bool pose_library_send(RailDesignState& d, unsigned selected_index, int op, std::uint32_t id) {
    CameraPose p{};
    p[0] = double(op);
    p[1] = double(id);
    const bool sent = d.send(EditorAction::SceneSandboxRigPoseLib, selected_index, &p);
    if (sent && (op == 1 || op == 2))
        pose_library_cache().refresh_soon(ImGui::GetTime());
    return sent;
}

void pose_library_popup(RailDesignState& d, unsigned selected_index, bool posed,
                        const ImRect& anchor) {
    const float scale = k::Scale();
    constexpr float kWidth = 264;
    const float inner = (kWidth - 20) * scale;
    const float display_h = ImGui::GetIO().DisplaySize.y;
    const float max_height = display_h > 0
                                 ? std::min(420.0f * scale,
                                            std::max(120.0f * scale, display_h - 8.0f * scale))
                                 : 420.0f * scale;
    place_kara_popup(anchor, kWidth * scale, max_height, scale);
    ImGui::SetNextWindowSizeConstraints(ImVec2(kWidth * scale, 0),
                                        ImVec2(kWidth * scale, max_height));
    push_kara_popup_style(scale);
    // Row names centre on the 24 px rows, level with the Built-in tags.
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
    if (ImGui::BeginPopup("##rig-pose-library-popup")) {
        ImGui::SetWindowFontScale(
            k::ExactWindowFontScale(k::fonts::Get(k::Role::Body), 12.0f * scale));
        clamp_kara_popup(scale);
        if (ImGui::IsWindowAppearing())
            pose_library_cache().force_check();
        ImGui::PushFont(k::fonts::Get(k::Role::BodyMedium));
        ImGui::TextUnformatted("Pose Library");
        ImGui::PopFont();
        ImGui::BeginDisabled(!posed);
        const bool save = ImGui::Button("+ Save current pose##rig-pose-save",
                                        ImVec2(inner, 28 * scale));
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            k::ShowTooltip(posed ? "Saves this character's pose layers for any hero."
                                 : "Pose the character first.");
        if (save && !d.measuring) {
            if (d.pose_lib_mask > 0) {
                CameraPose p{};
                p[0] = 1.0; // Save with mask + 96x96 thumbnail
                p[1] = 0.0;
                p[2] = double(d.pose_lib_mask);
                d.send(EditorAction::ScenePoseLibraryV2, double(selected_index), &p);
            } else {
                pose_library_send(d, selected_index, 1, 0);
            }
        }
        // L2-09: Partial-mask layer filter pills (Full | Upper | Face | Hands).
        {
            ImGui::Dummy(ImVec2(1, 3 * scale));
            static constexpr const char* kMaskLabels[4]{"Full", "Upper", "Face", "Hands"};
            const float gap = 4.0f * scale;
            const float pw = std::floor((inner - 3.0f * gap) * 0.25f);
            for (int m = 0; m < 4; ++m) {
                if (m > 0)
                    ImGui::SameLine(0, gap);
                const bool on = d.pose_lib_mask == m;
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      on ? t::button_default : t::bg_field_soft);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      on ? t::button_hover : t::button_default);
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      on ? t::text_primary : t::text_muted);
                char mid[32];
                std::snprintf(mid, sizeof(mid), "%s##rig-pose-mask-%d", kMaskLabels[m], m);
                if (ImGui::Button(mid, ImVec2(pw, 22.0f * scale)))
                    d.pose_lib_mask = m;
                if (ImGui::IsItemHovered())
                    k::ShowTooltip("Apply or save only the selected pose layer (Full, Upper, Face, or Hands).");
                ImGui::PopStyleColor(3);
            }
        }
        const auto& entries = pose_library_entries();
        bool saved_header = false;
        ImGui::Dummy(ImVec2(1, 2 * scale));
        ImGui::PushFont(k::fonts::Get(k::Role::Chip));
        ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
        ImGui::TextUnformatted("Built-in");
        ImGui::PopStyleColor();
        ImGui::PopFont();
        const float row_height = 24 * scale;
        const float delete_width = 24 * scale;
        auto* dl = ImGui::GetWindowDrawList();
        const float tag = k::TextWidth("Built-in", k::Role::Small) * scale;
        for (const auto& entry : entries) {
            if (!entry.builtin && !saved_header) {
                saved_header = true;
                ImGui::Dummy(ImVec2(1, 2 * scale));
                ImGui::PushFont(k::fonts::Get(k::Role::Chip));
                ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
                ImGui::TextUnformatted("Saved");
                ImGui::PopStyleColor();
                ImGui::PopFont();
            }
            char id[32];
            std::snprintf(id, sizeof(id), "##rig-pose-%u", entry.id);
            const float row_width =
                entry.builtin ? inner : inner - delete_width - 6 * scale;
            const ImVec2 row_min = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable(id, false, ImGuiSelectableFlags_None,
                                  ImVec2(row_width, row_height)) &&
                !d.measuring) {
                if (d.pose_lib_mask > 0) {
                    CameraPose p{};
                    p[0] = 0.0; // Apply with partial layer mask
                    p[1] = double(entry.id);
                    p[2] = double(d.pose_lib_mask);
                    d.send(EditorAction::ScenePoseLibraryV2, double(selected_index), &p);
                } else {
                    pose_library_send(d, selected_index, 0, entry.id);
                }
            }
            if (ImGui::IsItemHovered())
                k::ShowTooltip("Apply this pose to the character (one undo step).");
            // Draw the pose name verbatim so `##` in a user name never truncates
            // or collides with ImGui IDs, and clip cleanly before the tag.
            const float text_right =
                row_min.x + row_width - (entry.builtin ? tag + 14 * scale : 6 * scale);
            dl->PushClipRect(row_min, ImVec2(std::max(row_min.x, text_right),
                                             row_min.y + row_height), true);
            dl->AddText(ImVec2(row_min.x + 4 * scale,
                               row_min.y + (row_height - ImGui::GetFontSize()) * .5f),
                        t::U32(t::text_primary), entry.name.c_str(),
                        entry.name.c_str() + entry.name.size());
            dl->PopClipRect();
            if (entry.builtin) {
                // A dim tag, flush right on the row.
                k::PaintText(dl, k::Role::Small, "Built-in",
                             ImVec2(row_min.x + row_width - tag - 8 * scale,
                                    row_min.y + (row_height - 18 * scale) * .5f),
                             18, t::U32(t::text_dim));
            } else {
                ImGui::SameLine(0, 6 * scale);
                char remove[48];
                std::snprintf(remove, sizeof(remove), "\xC3\x97##rig-pose-delete-%u", entry.id);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Text, t::text_dim);
                const bool removed = ImGui::Button(remove, ImVec2(delete_width, row_height));
                ImGui::PopStyleColor(2);
                if (ImGui::IsItemHovered())
                    k::ShowTooltip("Remove this saved pose from the library.");
                if (removed && !d.measuring)
                    pose_library_send(d, selected_index, 2, entry.id);
            }
        }
        if (!saved_header) {
            ImGui::Dummy(ImVec2(1, 2 * scale));
            ImGui::PushStyleColor(ImGuiCol_Text, t::text_dim);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
            ImGui::TextUnformatted("Saved poses appear here and work on any hero.");
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    pop_kara_popup_style();
}

void rig_page(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
              unsigned selected_index, const scene_sandbox_runtime::RigInfo* rig_info,
              const rig::Pose* pose, bool stage_mode, bool hero_take_recording) {
    if (sandbox.rig_page == 1) {
        clip_page(d, sandbox, item, selected_index, pose);
        return;
    }
    if (sandbox.rig_page == 2) {
        cloth_page(d, sandbox, item, selected_index, rig_info, pose);
        return;
    }
    for (std::size_t at = 6; at < std::size(sandbox.rig_rects); ++at)
        sandbox.rig_rects[at] = ImVec4();
    // 3D workflow bar (Mirror / Poses quick row); Show bones & Shapes sit at the
    // bottom of Selected bone (Kara 12-18 rig.js:6).
    {
        const bool posed = pose && (pose->edited() || pose->ik.active());
        const float mirror_width = std::ceil(k::TextWidth("Mirror", k::Role::Small)) + 20;
        const float poses_width = std::ceil(k::TextWidth("Poses", k::Role::Small)) + 20;
        k::BeginRow(18, 6);
        k::Spring(mirror_width + 6 + poses_width);
        if (compact_button("Mirror##rig-pose-mirror", mirror_width, !posed, d.measuring)) {
            CameraPose p{};
            d.send(EditorAction::SceneSandboxRigMirror, selected_index, &p);
        }
        sandbox.rig_rects[34] = last_item_rect();
        k::ItemTooltip("Mirror pose left to right.");
        const bool library = compact_button("Poses##rig-pose-library", poses_width, false,
                                            d.measuring);
        sandbox.rig_rects[35] = last_item_rect();
        const ImRect library_button(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        k::ItemTooltip("Pose Library: built-in and saved poses for any hero.");
        if (library && !d.measuring)
            ImGui::OpenPopup("##rig-pose-library-popup");
        pose_library_popup(d, selected_index, posed, library_button);
        k::EndRow();
    }
    const std::uint32_t features = rig_info ? rig_info->detail_features : 0u;
    auto& shown = detail_shown(sandbox, item, pose);
    const rig::LimbIk& ik = ik_shown(sandbox, item.uid, pose, ImGui::GetTime());
    const std::uint32_t ik_mask = rig_info ? rig_info->ik_mask : 0u;
    auto& look = appearance_of(sandbox, item, rig_info);
    // A section the hero cannot use never stays open.
    const bool offered[kSectionCount] = {true,
                                         (features & rig::kFeatureHands) != 0,
                                         (features & rig::kFeatureFace) != 0,
                                         (features & rig::kFeatureExtras) != 0,
                                         true,
                                         ik_mask != 0,
                                         appearance_offered(look)};
    if (sandbox.pose_section >= 0 && sandbox.pose_section < kSectionCount &&
        !offered[sandbox.pose_section] && !d.measuring)
        sandbox.pose_section = kSectionBone;
    const int drawn_section = sandbox.pose_section;
    // 1. Quick pose: three calm groups, at most one open. If the model is
    // already loaded in the world with no riggable skeleton (e.g. a static UI
    // mesh), show a clear note instead of non-functional sliders.
    rig_split();
    {
        const auto rt = scene_sandbox_runtime::status();
        const bool boneless_live = rt.world_ready && !rt.loading_models && !rig_info;
        if (boneless_live) {
            k::Notice("This model has no posable skeleton.");
        } else {
            int posed = pose && pose->root_active() ? 1 : 0;
            const std::uint32_t mask = rig_info ? rig_info->control_mask : ~0u;
            for (std::size_t control = 0; control < rig::kControlCount; ++control)
                if ((mask & (1u << control)) && pose && pose->controls[control] != 0.0f)
                    ++posed;
            char summary[32]{};
            if (posed)
                std::snprintf(summary, sizeof(summary), "%d posed", posed);
            if (pose_section_header(d, sandbox, item, selected_index, kSectionQuick, summary,
                                    drawn_section)) {
                // The animator's Root leads, above Head & spine.
                k::VGap(10);
                rig_root_group(d, sandbox, item, selected_index, pose);
                for (int group = 0; group < 3; ++group) {
                    k::VGap(10);
                    rig_quick_group(d, sandbox, item, selected_index, rig_info, pose, group);
                }
            }
        }
    }
    // 1b. Limb IK (only with at least one arm or leg chain).
    if (offered[kSectionIk]) {
        rig_split();
        char summary[32]{};
        int on = 0, last = -1;
        for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb)
            if (ik.limbs[limb].enabled && (ik_mask & (1u << limb))) {
                ++on;
                last = int(limb);
            }
        if (on == 1)
            std::snprintf(summary, sizeof(summary), "%s", rig::kLimbLabels[last]);
        else if (on > 1)
            std::snprintf(summary, sizeof(summary), "%d limbs", on);
        else if (ik.pelvis_z != 0.0f)
            std::snprintf(summary, sizeof(summary), "Pelvis %+.0f", double(ik.pelvis_z));
        if (pose_section_header(d, sandbox, item, selected_index, kSectionIk, summary,
                                drawn_section)) {
            k::VGap(17);
            ik_section(d, sandbox, selected_index, rig_info, pose, ik_mask);
        }
    }
    // 2. Hands (only with finger chains).
    if (offered[kSectionHands]) {
        rig_split();
        char summary[48]{};
        int parts = 0;
        for (int side = 0; side < 2; ++side) {
            const int preset = shown[std::size_t(rig::hand_detail(side, 0))];
            bool edited = false;
            for (int which = 0; which < 4; ++which)
                edited |= shown[std::size_t(rig::hand_detail(side, which))] != 0;
            if (!edited)
                continue;
            const char* name = preset > 0 && preset < int(rig::HandPreset::Count)
                                   ? rig::kHandPresetLabels[preset]
                                   : "Posed";
            const std::size_t used = std::strlen(summary);
            std::snprintf(summary + used, sizeof(summary) - used, "%s%s %s", parts ? ", " : "",
                          side == 0 ? "L" : "R", name);
            ++parts;
        }
        if (pose_section_header(d, sandbox, item, selected_index, kSectionHands, summary,
                                drawn_section)) {
            k::VGap(17);
            hands_section(d, sandbox, item, selected_index, features);
        }
    }
    // 3. Face (only with eyes, eyelids, lips, brows or a jaw).
    if (offered[kSectionFace]) {
        rig_split();
        // "Happy", "Looking · Happy", "Looking", "Posed" or nothing.
        const bool looking = shown[std::size_t(rig::Detail::LookAt)] != 0;
        const int expression = shown[std::size_t(rig::Detail::FacePreset)];
        const char* preset_name =
            expression > 0 && expression < int(rig::FacePreset::Count) &&
                    shown[std::size_t(rig::Detail::ExprStrength)] != 0 &&
                    rig::face_preset_supported(rig::FacePreset(expression), features)
                ? rig::kFacePresetLabels[expression]
                : nullptr;
        bool expr_tuned = false;
        for (std::size_t i = std::size_t(rig::Detail::Squint);
             i < 5 * rig::kDetailGroupSize; ++i)
            expr_tuned |= shown[i] != 0;
        char summary[48]{};
        if (preset_name)
            std::snprintf(summary, sizeof(summary), "%s%s", looking ? "Looking \xC2\xB7 " : "",
                          preset_name);
        else if (looking)
            std::snprintf(summary, sizeof(summary), "Looking");
        else if (group_edited(shown, rig::DetailGroup::Face) || expr_tuned)
            std::snprintf(summary, sizeof(summary), "Posed");
        if (pose_section_header(d, sandbox, item, selected_index, kSectionFace, summary,
                                drawn_section)) {
            k::VGap(17);
            face_section(d, sandbox, item, selected_index, features,
                         rig_info && rig_info->looking);
        }
    }
    // 4. Extras (Krill, wings, a tail).
    if (offered[kSectionExtras]) {
        rig_split();
        const char* summary = group_edited(shown, rig::DetailGroup::Extras) ? "Posed" : "";
        if (pose_section_header(d, sandbox, item, selected_index, kSectionExtras, summary,
                                drawn_section)) {
            k::VGap(17);
            extras_section(d, sandbox, item, selected_index, features);
        }
    }
    // 5. Appearance: bodygroups.
    if (offered[kSectionAppearance]) {
        rig_split();
        const bool custom = pose && pose->mesh.active &&
                            (!rig_info || pose->mesh.mask != rig_info->mesh_default);
        const char* summary = custom ? "Custom" : "";
        if (pose_section_header(d, sandbox, item, selected_index, kSectionAppearance, summary,
                                drawn_section)) {
            k::VGap(17);
            appearance_section(d, sandbox, item, selected_index, rig_info, pose);
        }
    }
    // 6. Selected bone: opens by itself when a bone is picked in the viewport.
    rig_split();
    {
        const char* bone_name = nullptr;
        if (rig_info && sandbox.rig_bone_key)
            for (const auto& name : rig_info->names)
                if (rig::bone_key(name) == sandbox.rig_bone_key) {
                    bone_name = name.c_str();
                    break;
                }
        std::string detail = bone_name ? std::string(bone_name) : std::string();
        if (detail.size() > 24)
            detail = detail.substr(0, 21) + "...";
        if (pose_section_header(d, sandbox, item, selected_index, kSectionBone, detail.c_str(),
                                drawn_section)) {
            k::VGap(17);
            rig_bone_card(d, sandbox, item, selected_index, rig_info, pose);
            // Kara 12-18: Show bones sits at the bottom of Selected bone (rig.js: 15 under).
            k::VGap(15);
            k::BeginRow(18, 12);
            k::Checkbox("Show bones##sandbox-rig", &sandbox.rig_show_bone);
            k::ItemTooltip("Click a control shape or bone dot to select it, drag a ring to turn it "
                           "(Ctrl fine, Shift fast, Alt 15\xC2\xB0 steps, Esc cancels).");
            if (k::Checkbox("Shapes##sandbox-rig-shapes", &sandbox.rig_shape_controls)) {
                if (sandbox.rig_shape_controls)
                    sandbox.rig_show_bone = true;
                viewport_settings_save(sandbox);
            }
            k::ItemTooltip("Draw Blender-style 3D control shapes (hoops, hand cuffs, foot arrows) "
                           "around major bones so they are easy to click in the viewport.");
            k::EndRow();
        }
    }
    // Stage-only Live Hero Take Recorder (L2-13) and Ragdoll Pose Settle (L2-14):
    // calm Kara controls tucked below the Pose accordions so they never crowd
    // ordinary posing while remaining one click away inside the Stage Rig drawer.
    if (stage_mode) {
        k::VGap(12);
        k::Divider();
        k::VGap(10);
        // Live Play-Hero Take Recorder
        k::BeginRow(30, 6);
        if (!hero_take_recording) {
            if (k::Button("Record live take##rig-hero-take-start", 0, k::Btn::Secondary) &&
                !d.measuring) {
                CameraPose p{};
                p[0] = double(kHeroTakeOpStart);
                d.send(EditorAction::SceneHeroTake, double(selected_index), &p);
            }
            k::ItemTooltip("Record your live Play-Hero movement in Stage and bake Move + "
                           "locomotion Clip strips onto the Anim timeline.");
        } else {
            const float cancel_w = 72.0f;
            if (k::Button("Stop & bake take##rig-hero-take-stop",
                          std::max(80.0f, k::Avail() - cancel_w - 6.0f), k::Btn::Secondary) &&
                !d.measuring) {
                CameraPose p{};
                p[0] = double(kHeroTakeOpStopBake);
                d.send(EditorAction::SceneHeroTake, double(selected_index), &p);
            }
            k::ItemTooltip("Finish recording and bake captured motion onto the Anim timeline.");
            if (k::Button("Cancel##rig-hero-take-cancel", 0, k::Btn::Secondary) && !d.measuring) {
                CameraPose p{};
                p[0] = double(kHeroTakeOpCancel);
                d.send(EditorAction::SceneHeroTake, double(selected_index), &p);
            }
        }
        k::EndRow();
        // Deterministic Ragdoll Pose Settle (collapsed by default)
        static constexpr const char* kRagdollLabels[kRagdollPresetCount] = {
            "Drop", "Fwd", "Back", "Left", "Right"};
        const char* ragdoll_badge =
            kRagdollLabels[std::clamp(sandbox.ragdoll_preset, 0, int(kRagdollPresetCount) - 1)];
        const float ragdoll_badge_w = std::ceil(k::TextWidth(ragdoll_badge, k::Role::Small));
        k::VGap(10);
        k::BeginRow(18, 6);
        k::Disclosure("Ragdoll settle", &sandbox.ragdoll_open);
        k::Spring(ragdoll_badge_w);
        k::Text(ragdoll_badge, t::text_dim, k::Role::Small, 18, ragdoll_badge_w, k::Align::Right);
        k::EndRow();
        if (sandbox.ragdoll_open) {
            k::VGap(8);
            k::BeginRow(28, 4);
            const float rw = std::floor((k::Avail() - 16.0f) / 5.0f);
            for (int ri = 0; ri < int(kRagdollPresetCount); ++ri) {
                char rid[32];
                std::snprintf(rid, sizeof(rid), "%s##ragdoll-pre-%d", kRagdollLabels[ri], ri);
                if (k::Tab(rid, sandbox.ragdoll_preset == ri, rw) && !d.measuring)
                    sandbox.ragdoll_preset = ri;
            }
            k::EndRow();
            if (sandbox.ragdoll_preset > 0) {
                k::VGap(8);
                auto& str = d.number("Impulse###ragdoll-strength", sandbox.ragdoll_strength);
                float val = float(std::clamp(str.value, 0.0, 1200.0));
                const auto e = f::SliderLine("Impulse###ragdoll-strength", &val, 0.f, 1200.f,
                                             "%.0f u/s", 68, 0, f::Resets(260.0f));
                str.value = val;
                str.active = e.active;
                if (e.released && !d.measuring)
                    sandbox.ragdoll_strength = std::clamp(str.value, 0.0, 1200.0);
            }
            k::VGap(8);
            k::BeginRow(30, 6);
            if (k::Button("Settle pose at playhead##ragdoll-go", 0, k::Btn::Secondary) &&
                !d.measuring) {
                CameraPose p{};
                p[0] = double(std::clamp(sandbox.ragdoll_preset, 0, int(kRagdollPresetCount) - 1));
                p[1] = sandbox.ragdoll_preset > 0
                           ? std::clamp(sandbox.ragdoll_strength, 0.0, 1200.0)
                           : 0.0;
                d.send(EditorAction::SceneRagdollSettle, double(selected_index), &p);
            }
            k::ItemTooltip("Runs deterministic capsule-chain ragdoll physics and commits the "
                           "settled Pose + Move key at the Anim playhead (one Undo step).");
            k::EndRow();
        }
    }
}
// After a whole-pose Reset is queued: drop every edit still travelling to the
// editor (hands / face / extras, limb IK, the Quick pose and Selected bone
// sliders), end a viewport ring or diamond drag held on the character, and
// show the reset at once until the publication catches up.
void rig_reset_sent(RailDesignState& d, std::uint32_t uid, std::uint32_t seq, double now) {
    auto& sandbox = d.sandbox;
    sandbox.ik_edit.until = -1;
    sandbox.ik_edit.dragging = false;
    sandbox.ik_edit.value = {};
    sandbox.ik_limb = -1;
    sandbox.detail_edit.until = -1;
    sandbox.detail_edit.dragging = false;
    sandbox.detail_edit.value = {};
    for (auto& entry : d.numbers)
        if (!entry.second.active)
            entry.second.pending_until = 0;
    auto& ring = sandbox.ring;
    if (ring.uid == uid && (ring.active || ring.override_active)) {
        scene_sandbox_runtime::clear_bone_drag_override();
        ring.active = false;
        ring.override_active = false;
        ring.override_until = -1;
        ring.override_seq = 0;
    }
    auto& ik = sandbox.ik_drag;
    if (ik.uid == uid && (ik.active || ik.override_active)) {
        scene_sandbox_runtime::clear_ik_drag_override();
        ik.active = false;
        ik.override_active = false;
        ik.override_until = -1;
        ik.override_seq = 0;
    }
    // The drawer clip goes with the pose: drop an optimistic apply too.
    if (sandbox.clips.pending_uid == uid)
        sandbox.clips.pending_until = -1;
    const auto timeline = editor_scene_anim_snapshot();
    sandbox.rig_reset_uid = uid;
    sandbox.rig_reset_seq = seq;
    sandbox.rig_reset_anim_seq = timeline ? timeline->sequence : 0u;
    sandbox.rig_reset_had_poses = timeline && timeline->has_poses(uid);
    sandbox.rig_reset_until = now + 1;
}
}  // namespace
// The drawer's gestures, behind the header (i).
constexpr const char* kRigHeaderInfo =
    "Drag bone ring to rotate. MMB orbits, Shift+MMB pans. Right-click any slider to reset.";
// The left Rig drawer: one calm column for posing a placed character. The
// sticky header (a selector when the scene holds several, the base pose and
// the Pose | Clips pages) stays put while the body scrolls under it: the 3D
// workflow bar, the Selected bone card the viewport rings and dots drive,
// then Quick pose split into three collapsed groups.
void OverlayPanel::draw_rig_drawer(const EditorSnapshot& s, bool measuring, bool header) {
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    if (header)
        d.measuring = measuring;
    const double now = ImGui::GetTime();
    const bool sustained_busy =
        s.busy && (d.busy_since <= 0.0 || (now - d.busy_since) >= 0.20);
    const bool live = s.ready && !s.busy;
    const bool visual_live = s.ready && !sustained_busy;
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    static const SceneSandboxConfig kEmptyScene{};
    const SceneSandboxConfig& scene = scene_ptr ? *scene_ptr : kEmptyScene;
    const bool published = scene_ptr != nullptr;
    const unsigned scene_count =
        std::min<unsigned>(published ? scene.count : 0u, unsigned(ss::kMaxItems));
    if (!measuring && header)
        sync_sandbox_selection(scene, scene_count, published, now);
    std::vector<unsigned> characters;
    for (unsigned index = 0; index < scene_count; ++index)
        if (scene.items[index].rig())
            characters.push_back(index);
    f::Greyed dim(!live, !visual_live);
    if (characters.empty()) {
        if (!header)
            return;
        k::SectionTitle("Rig");
        k::VGap(10);
        k::Notice("Place a hero or NPC from the Library to pose it here.");
        return;
    }
    // Sticky character selection (Kara rig.js fix): stay on the last posed hero
    // across empty viewport clicks or prop picks instead of snapping back to Haze.
    unsigned selected_index = sandbox.selected;
    if (selected_index < scene_count && scene.items[selected_index].rig()) {
        if (!measuring)
            d.rig_last_char_uid = scene.items[selected_index].uid;
    } else {
        unsigned sticky = characters.front();
        if (d.rig_last_char_uid != 0) {
            for (unsigned ci : characters) {
                if (scene.items[ci].uid == d.rig_last_char_uid) {
                    sticky = ci;
                    break;
                }
            }
        }
        selected_index = sticky;
        if (!measuring)
            d.rig_last_char_uid = scene.items[selected_index].uid;
    }
    const ss::Item& item = scene.items[selected_index];
    const auto rig_info = scene_sandbox_runtime::rig_info(item.uid);
    const auto rig_poses = editor_scene_rig_snapshot();
    // With pose keys the drawer shows (and edits from) the pose the timeline
    // puts the character in at the Anim clock, masked by an in-flight Reset.
    rig::Pose keyed_pose;
    const rig::Pose* pose = rig_shown_pose(sandbox, item.uid, rig_poses.get(), now, keyed_pose);
    const bool posed = pose && (pose->edited() || pose->ik.active());
    for (int axis = 0; axis < 3; ++axis)
        sandbox.camera_position[axis] = s.pose[std::size_t(axis)];
    if (!header) {
        rig_page(d, sandbox, item, selected_index, rig_info.get(), pose, s.stage,
                 s.hero_take_recording);
        return;
    }

    // 1. Kara single title row: Character name (or selector) + Idle | Bind segmented + Reset.
    {
        int preset = pose ? int(pose->preset) : 0;
        if (sandbox.rig_preset_uid == item.uid && sandbox.rig_preset_pending >= 0) {
            if (now < sandbox.rig_preset_until && preset != sandbox.rig_preset_pending)
                preset = sandbox.rig_preset_pending;
            else
                sandbox.rig_preset_pending = -1;
        }
        std::uint32_t clip_id = pose ? pose->clip.id : 0u;
        auto& clips = sandbox.clips;
        if (clips.pending_uid == item.uid && now < clips.pending_until)
            clip_id = clips.pending_id;
        const bool ring_held = sandbox.ring.override_active && sandbox.ring.uid == item.uid;
        const bool ik_held = sandbox.ik_drag.override_active && sandbox.ik_drag.uid == item.uid;
        const bool resettable = posed || clip_id != 0 || ring_held || ik_held;

        k::BeginRow(34, 8);
        if (studio_hide_titles_) {
            k::Text("Rig pose", t::text_muted, k::Role::Body, 18);
        } else if (characters.size() > 1) {
            std::vector<const char*> labels;
            int current = 0;
            for (std::size_t at = 0; at < characters.size(); ++at) {
                const auto& row = scene.items[characters[at]];
                labels.push_back(row.name[0] ? row.name : "Character");
                if (characters[at] == selected_index)
                    current = int(at);
            }
            const int picked = f::Combo("##rig-character", current, labels.data(), int(labels.size()),
                                        labels[std::size_t(current)], 130.0f);
            if (picked >= 0 && characters[std::size_t(picked)] != selected_index && !measuring) {
                const unsigned index = characters[std::size_t(picked)];
                d.rig_last_char_uid = scene.items[index].uid;
                if (d.send(EditorAction::SceneSandboxSelect, double(index))) {
                    sandbox.selected = index;
                    sandbox.select_pending = true;
                    sandbox.select_pending_seq = 0;
                    sandbox.select_pending_until = now + 1;
                    sandbox.mirror_uid = scene.items[index].uid;
                    sandbox.rig_bone_key = 0;
                }
            }
        } else {
            k::Text(item.name[0] ? item.name : "Character", t::text_primary, k::Role::Title, 18);
        }
        // rig.js: the (i) 6 px after the name (the 16 px button holds the 13 px glyph); then
        // [Idle | Bind, 120, equal items] 8 [reset icon, 28, only while there is something to
        // reset: its place is kept] and the 28 px of the section's tools slot.
        k::HGap(-3.5f);
        k::InfoButton("##rig-header-info", kRigHeaderInfo);
        sandbox.rig_rects[3] = last_item_rect();
        const float seg_w = 120.0f;
        const float trail_w = seg_w + 8.0f + 28.0f + 28.0f;
        k::Spring(trail_w);
        int base_idx = (preset == int(rig::Preset::Bind)) ? 1 : 0;
        static const char* const kBaseLabels[2]{"Idle", "Bind"};
        if (k::Segmented("##rig-base-seg", &base_idx, kBaseLabels, 2, seg_w, false, true)) {
            const int target_id = base_idx == 1 ? int(rig::Preset::Bind) : int(rig::kPosed);
            if (target_id != preset) {
                CameraPose p{};
                p[0] = double(target_id);
                if (d.send(EditorAction::SceneSandboxRigPreset, selected_index, &p)) {
                    sandbox.rig_preset_pending = target_id;
                    sandbox.rig_preset_uid = item.uid;
                    sandbox.rig_preset_until = now + 1;
                }
            }
        }
        if (resettable) {
            if (stage_icon_reset("Reset##sandbox-rig-reset",
                                 "Reset pose edits (Quick pose, Root, Bones, Limb IK, Hands, Face, "
                                 "Extras). Keeps Anim timeline clips and the Idle | Bind mode.")) {
                CameraPose p{};
                if (d.send(EditorAction::SceneSandboxRigReset, selected_index, &p))
                    rig_reset_sent(d, item.uid, rig_poses ? rig_poses->sequence : 0u, now);
            }
        } else {
            k::Place(28.0f, 28.0f);
        }
        k::EndRow();
    }
    k::VGap(12);
    // 2. Kara underlined tabs: Pose | Clips | Cloth.
    {
        static const char* const kRigTabs[3]{"Pose", "Clips", "Cloth"};
        int rp = std::clamp(sandbox.rig_page, 0, 2);
        if (k::UnderlineTabs("##sandbox-rig-pages", &rp, kRigTabs, 3, 20.0f) && !measuring)
            sandbox.rig_page = rp;
        const ImVec4 bar = last_item_rect();
        const float sc = k::Scale();
        float tx = bar.x;
        for (int ti = 0; ti < 3; ++ti) {
            const float tw = std::ceil(k::TextWidth(kRigTabs[ti], k::Role::BodyMedium) * sc);
            sandbox.rig_rects[ti] = ImVec4(tx, bar.y, tx + tw, bar.w);
            tx += tw + 20.0f * sc;
        }
    }
}
namespace {
// ---- Prop attachment (Scene drawer prop inspector) ---------------------------
constexpr const char* kAttachSocketLabels[rig::kAttachPointCount]{"Hand R", "Hand L", "Head",
                                                                  "Pelvis", "Chest"};
// Pill order: hands, then head, chest, pelvis (top to bottom).
constexpr rig::AttachPoint kAttachSocketPills[]{rig::AttachPoint::HandR, rig::AttachPoint::HandL,
                                                rig::AttachPoint::Head, rig::AttachPoint::Chest,
                                                rig::AttachPoint::Pelvis};

// The world frame `attach` would ride on right now (the live socket or bone,
// else the parent row's root), through the same resolve the viewport uses.
bool attach_frame_now(const SceneSandboxConfig& scene, unsigned scene_count,
                      const rig::PropAttach& attach, rig::BoneTransform& frame) {
    rig::PoseConfig probe;
    rig::PoseEntry entry;
    entry.uid = ~0u;
    entry.pose.attach = attach;
    probe.entries.push_back(std::move(entry));
    return sandbox_held_frame(scene, scene_count, &probe, ~0u, frame);
}

// The prop's current world pose (position, angles, scale): evaluated at the
// active Anim playhead when Move keys drive it, through its bone while held,
// else its own row.
bool prop_world_pose(const SceneSandboxConfig& scene, unsigned scene_count,
                     const rig::PoseConfig* poses, const ss::Item& item, double world[7]) {
    double row[7] = {item.position[0], item.position[1], item.position[2], item.angles[0],
                     item.angles[1],   item.angles[2],   item.scale};
    if (const auto timeline = editor_scene_anim_snapshot()) {
        const auto clock = scene_sandbox_runtime::anim_clock();
        const double playhead = clock.running ? clock.time : double(timeline->playhead);
        anim::MoveSample moved{};
        if (anim::evaluate_move(*timeline, item.uid, playhead, moved)) {
            row[0] = moved.position[0];
            row[1] = moved.position[1];
            row[2] = moved.position[2];
            row[3] = moved.angles[0];
            row[4] = moved.angles[1];
            row[5] = moved.angles[2];
            row[6] = moved.scale;
        }
    }
    const rig::Pose* pose = poses ? poses->find(item.uid) : nullptr;
    if (pose && pose->attach.active()) {
        rig::BoneTransform frame{};
        return sandbox_held_frame(scene, scene_count, poses, item.uid, frame) &&
               rig::attached_pose_to_world(frame, row, world);
    }
    std::copy(std::begin(row), std::end(row), world);
    return true;
}

// Attach (or retarget) the selected prop onto `target` of the character at
// `parent_index`: Keep world pose converts its current world pose into the
// new bone's frame, Snap to bone zeroes the offset (keeping its world scale).
bool send_attach(RailDesignState& d, const SceneSandboxConfig& scene, unsigned scene_count,
                 const rig::PoseConfig* poses, const ss::Item& item, unsigned selected_index,
                 unsigned parent_index, std::uint32_t target, bool keep_world) {
    if (parent_index >= scene_count || selected_index >= scene_count)
        return false;
    rig::PropAttach attach;
    attach.parent = scene.items[parent_index].uid;
    if (rig::is_bone_key(target))
        attach.bone = target;
    else
        attach.point = rig::AttachPoint(target);
    double world[7]{}, local[7]{};
    rig::BoneTransform frame{};
    if (!prop_world_pose(scene, scene_count, poses, item, world) ||
        !attach_frame_now(scene, scene_count, attach, frame))
        return false;
    if (keep_world) {
        if (!rig::attached_pose_to_local(frame, world, local, double(ss::kScaleMin),
                                         double(ss::kScaleMax)))
            return false;
    } else {
        local[6] = std::clamp(world[6] / double(frame.scale), double(ss::kScaleMin),
                              double(ss::kScaleMax));
    }
    rig::AttachRequest request;
    request.index = selected_index;
    request.op = rig::kAttachOpAttach;
    request.parent = parent_index;
    request.target = target;
    CameraPose p{};
    for (int i = 0; i < 7; ++i)
        p[std::size_t(i)] = local[i];
    return d.send(EditorAction::SceneSandboxAttach, rig::encode_attach_request(request), &p);
}

// Detach: bake the prop's current world pose onto its row (no jump).
bool send_detach(RailDesignState& d, const SceneSandboxConfig& scene, unsigned scene_count,
                 const rig::PoseConfig* poses, const ss::Item& item, unsigned selected_index) {
    double world[7]{};
    if (!prop_world_pose(scene, scene_count, poses, item, world))
        return false;
    rig::AttachRequest request;
    request.index = selected_index;
    request.op = rig::kAttachOpDetach;
    CameraPose p{};
    for (int i = 0; i < 7; ++i)
        p[std::size_t(i)] = world[i];
    p[6] = std::clamp(p[6], double(ss::kScaleMin), double(ss::kScaleMax));
    return d.send(EditorAction::SceneSandboxAttach, rig::encode_attach_request(request), &p);
}

std::string lowered(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    return out;
}

// Whether a placed scene row is a real posable character rather than a static
// prop living under models/heroes* (such as a detached curated hero prop or an
// unrigged weapon mesh).
bool item_is_riggable_character(const ss::Item& item) noexcept {
    if (!item.rig())
        return false;
    const char* model = item.wire_model[0] ? item.wire_model : item.model;
    std::size_t count = 0;
    rig::hero_props(count);
    for (std::size_t id = 0; id < count; ++id)
        if (rig::hero_prop_model(id, model))
            return false;
    const auto status = scene_sandbox_runtime::status();
    if (status.world_ready && !status.loading_models && !scene_sandbox_runtime::rig_info(item.uid))
        return false;
    return true;
}

// ---- Props & weapons (Scene drawer character inspector) ----------------------
// The scene row of hero prop `id` riding on `parent`, or -1.
int held_hero_prop(const SceneSandboxConfig& scene, unsigned scene_count,
                   const rig::PoseConfig* poses, std::uint32_t parent, std::size_t id) {
    if (!poses || !parent)
        return -1;
    const unsigned count = std::min<unsigned>(scene_count, unsigned(ss::kMaxItems));
    for (unsigned at = 0; at < count; ++at) {
        const rig::Pose* pose = poses->find(scene.items[at].uid);
        const char* model = scene.items[at].wire_model[0] ? scene.items[at].wire_model
                                                          : scene.items[at].model;
        if (pose && pose->attach.active() && pose->attach.parent == parent &&
            rig::hero_prop_model(id, model))
            return int(at);
    }
    return -1;
}

// The hero a table entry belongs to ("Paige" for models/heroes_wip/bookworm/),
// "" for a universal weapon.
std::string hero_prop_owner(const rig::HeroProp& prop) {
    std::string folder = prop.hero ? prop.hero : "";
    while (!folder.empty() && folder.back() == '/')
        folder.pop_back();
    const std::size_t slash = folder.rfind('/');
    if (slash != std::string::npos)
        folder.erase(0, slash + 1);
    // "doorman_v2" -> "doorman".
    const std::size_t version = folder.rfind("_v");
    if (version != std::string::npos && version + 2 < folder.size() &&
        folder.find_first_not_of("0123456789", version + 2) == std::string::npos)
        folder.resize(version);
    if (folder.empty())
        return {};
    if (const char* name = attach_hero_name(folder.c_str()))
        return name;
    if (const char* name = attach_hero_name((folder + "_wip").c_str()))
        return name;
    folder[0] = char(std::toupper(static_cast<unsigned char>(folder[0])));
    return folder;
}

// The character's signature props, rebuilt only when the row or its model
// changes (never per frame).
SandboxUiState::HeroPropEdit& hero_prop_edit(SandboxUiState& sandbox, const ss::Item& item) {
    auto& e = sandbox.hero_prop;
    const char* model = item.wire_model[0] ? item.wire_model : item.model;
    if (e.uid != item.uid || e.model != model) {
        char search[sizeof(e.search)];
        std::memcpy(search, e.search, sizeof(search));
        e = {};
        std::memcpy(e.search, search, sizeof(search));
        e.uid = item.uid;
        e.model = model;
        e.signature = rig::hero_props_for(model);
    }
    return e;
}

// Whether the character holds prop `id`: a click still travelling, else the
// published scene.
bool hero_prop_shown(const SandboxUiState::HeroPropEdit& e, const SceneSandboxConfig& scene,
                     unsigned scene_count, const rig::PoseConfig* poses, std::uint32_t parent,
                     std::size_t id, double now) {
    const bool held = held_hero_prop(scene, scene_count, poses, parent, id) >= 0;
    if (e.prop == int(id) && now < e.until && held != e.held)
        return e.held;
    return held;
}

// Equip or put away prop `id` on the character: one action 179, one undo step.
bool send_hero_prop(RailDesignState& d, SandboxUiState::HeroPropEdit& e, unsigned selected_index,
                    std::size_t id, bool held, double now) {
    CameraPose p{};
    p[0] = double(id);
    if (!d.send(EditorAction::SceneSandboxRigProp, selected_index, &p))
        return false;
    e.prop = int(id);
    e.held = !held;
    e.until = now + 1.0;
    return true;
}

// A small vector check mark (no font glyph) centred on `centre`.
void paint_check(ImDrawList* dl, ImVec2 centre, float size, ImU32 colour, float thickness) {
    const ImVec2 points[3]{ImVec2(centre.x - size * 0.5f, centre.y),
                           ImVec2(centre.x - size * 0.15f, centre.y + size * 0.35f),
                           ImVec2(centre.x + size * 0.5f, centre.y - size * 0.4f)};
    dl->AddPolyline(points, 3, colour, ImDrawFlags_None, thickness);
}

// Give Prop / Weapon: every curated prop and stock weapon, searchable, the
// held ones checked. One click equips or puts away (one undo step); the popup
// stays open so a loadout takes a few clicks.
void give_prop_popup(RailDesignState& d, SandboxUiState::HeroPropEdit& e,
                     const SceneSandboxConfig& scene, unsigned scene_count,
                     const rig::PoseConfig* poses, const ss::Item& item, unsigned selected_index,
                     const ImRect& anchor) {
    const float scale = k::Scale();
    constexpr float kWidth = 280;
    const float inner = (kWidth - 20) * scale;
    const float display_h = ImGui::GetIO().DisplaySize.y;
    const float max_height = display_h > 0
                                 ? std::min(440.0f * scale,
                                            std::max(120.0f * scale, display_h - 8.0f * scale))
                                 : 440.0f * scale;
    place_kara_popup(anchor, kWidth * scale, max_height, scale);
    ImGui::SetNextWindowSizeConstraints(ImVec2(kWidth * scale, 0),
                                        ImVec2(kWidth * scale, max_height));
    push_kara_popup_style(scale);
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
    if (ImGui::BeginPopup("##sandbox-give-prop-popup")) {
        ImGui::SetWindowFontScale(
            k::ExactWindowFontScale(k::fonts::Get(k::Role::Body), 12.0f * scale));
        clamp_kara_popup(scale);
        ImGui::PushFont(k::fonts::Get(k::Role::BodyMedium));
        ImGui::TextUnformatted("Give prop / weapon");
        ImGui::PopFont();
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(inner);
        ImGui::InputTextWithHint("##sandbox-give-prop-search", "Search props and weapons...",
                                 e.search, sizeof(e.search));
        const std::string search = lowered(e.search);
        const char* item_model = item.wire_model[0] ? item.wire_model : item.model;
        const bool room = scene_count < unsigned(ss::kMaxItems);
        std::size_t count = 0;
        const rig::HeroProp* table = rig::hero_props(count);
        const double now = ImGui::GetTime();
        const float row_height = 24 * scale;
        const float list_max = std::max(80.0f * scale, max_height - 76.0f * scale);
        std::size_t shown = 0;
        ImGui::Dummy(ImVec2(1, 2 * scale));
        if (ImGui::BeginChild("##sandbox-give-prop-list", ImVec2(inner, list_max),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
            const float row_w = std::max(80.0f * scale, ImGui::GetContentRegionAvail().x);
            auto* dl = ImGui::GetWindowDrawList();
            // Weapons (universal) first, then every hero's props in table order.
            for (int group = 0; group < 2; ++group) {
                bool header = false;
                for (std::size_t id = 0; id < count; ++id) {
                    const bool universal = !table[id].hero || !table[id].hero[0];
                    if (universal != (group == 0) || !rig::hero_prop_holdable(id, item_model))
                        continue;
                    const std::string owner = hero_prop_owner(table[id]);
                    if (!search.empty() &&
                        lowered(table[id].label).find(search) == std::string::npos &&
                        lowered(owner).find(search) == std::string::npos)
                        continue;
                    if (!header) {
                        header = true;
                        ImGui::Dummy(ImVec2(1, 2 * scale));
                        ImGui::PushFont(k::fonts::Get(k::Role::Chip));
                        ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
                        ImGui::TextUnformatted(group == 0 ? "Weapons" : "Hero props");
                        ImGui::PopStyleColor();
                        ImGui::PopFont();
                    }
                    ++shown;
                    const bool held =
                        hero_prop_shown(e, scene, scene_count, poses, item.uid, id, now);
                    const bool disabled = !held && !room;
                    char row_id[40];
                    std::snprintf(row_id, sizeof(row_id), "##sandbox-give-prop-%zu", id);
                    const ImVec2 row_min = ImGui::GetCursorScreenPos();
                    ImGuiSelectableFlags flags = ImGuiSelectableFlags_NoAutoClosePopups;
                    if (disabled)
                        flags |= ImGuiSelectableFlags_Disabled;
                    if (ImGui::Selectable(row_id, held, flags, ImVec2(row_w, row_height)) &&
                        !d.measuring && !disabled)
                        send_hero_prop(d, e, selected_index, id, held, now);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        k::ShowTooltip(disabled ? "Scene is at its object limit; remove an object first."
                                       : held   ? "Put it away (one undo step)."
                                                : "Equip it on this character's bone (one undo step).");
                    const float mid = row_min.y + row_height * .5f;
                    if (held)
                        paint_check(dl, ImVec2(row_min.x + 10 * scale, mid), 9 * scale,
                                    t::U32(t::text_primary), 1.6f * scale);
                    const float tag =
                        owner.empty() ? 0 : k::TextWidth(owner.c_str(), k::Role::Small) * scale;
                    const float text_right =
                        row_min.x + row_w - (tag > 0 ? tag + 14 * scale : 6 * scale);
                    dl->PushClipRect(row_min, ImVec2(std::max(row_min.x, text_right),
                                                     row_min.y + row_height), true);
                    dl->AddText(ImVec2(row_min.x + 22 * scale, mid - ImGui::GetFontSize() * .5f),
                                t::U32(disabled ? t::text_dim
                                       : held   ? t::text_primary
                                                : t::text_muted),
                                table[id].label);
                    dl->PopClipRect();
                    if (tag > 0)
                        k::PaintText(dl, k::Role::Small, owner.c_str(),
                                     ImVec2(row_min.x + row_w - tag - 8 * scale, mid - 9 * scale),
                                     18, t::U32(t::text_dim));
                }
            }
            if (!shown) {
                ImGui::Dummy(ImVec2(1, 2 * scale));
                ImGui::PushStyleColor(ImGuiCol_Text, t::text_dim);
                ImGui::TextUnformatted("No props match that search.");
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    pop_kara_popup_style();
}

// The character inspector's Props & weapons row: its own signature props as
// instant toggle pills, then Give prop / weapon... for anything else.
void hero_props_row(RailDesignState& d, SandboxUiState& sandbox, const SceneSandboxConfig& scene,
                    unsigned scene_count, const rig::PoseConfig* poses, const ss::Item& item,
                    unsigned selected_index, bool measuring) {
    auto& e = hero_prop_edit(sandbox, item);
    std::size_t count = 0;
    const rig::HeroProp* table = rig::hero_props(count);
    const double now = ImGui::GetTime();
    int held_total = 0;
    for (std::size_t id = 0; id < count; ++id)
        held_total += hero_prop_shown(e, scene, scene_count, poses, item.uid, id, now) ? 1 : 0;
    const float give_width = std::ceil(k::TextWidth("Give prop / weapon...")) + 26;
    const bool room = scene_count < unsigned(ss::kMaxItems);
    k::BeginRow(30, 6);
    const std::size_t pills = std::min<std::size_t>(e.signature.size(), 3);
    if (pills) {
        const float width = std::floor((k::Avail() - give_width - 6.0f * float(pills)) /
                                       float(pills));
        for (std::size_t i = 0; i < pills; ++i) {
            const std::size_t id = e.signature[i];
            if (id >= count)
                continue;
            const bool held = hero_prop_shown(e, scene, scene_count, poses, item.uid, id, now);
            char label[64];
            std::snprintf(label, sizeof(label), "%s##sandbox-hero-prop-%zu",
                          sandbox_fit(table[id].label, width - 16, k::Role::Body).c_str(), id);
            if (k::Tab(label, held, width, !held && !room) && !measuring)
                send_hero_prop(d, e, selected_index, id, held, now);
            k::ItemTooltip(held ? "Put it away (one undo step)."
                                : "Put this signature prop on the hero's bone; it follows every "
                                  "pose, IK and clip (one undo step).");
        }
    } else {
        char caption[32];
        if (held_total)
            std::snprintf(caption, sizeof(caption), "Props \xC2\xB7 %d held", held_total);
        else
            std::snprintf(caption, sizeof(caption), "Props \xC2\xB7 None");
        k::Text(caption, t::text_muted, k::Role::Body, 18, std::ceil(k::TextWidth(caption)));
        k::Spring(give_width);
    }
    const bool give = k::Button("Give prop / weapon...##sandbox-give-prop", give_width,
                                k::Btn::Secondary);
    k::ItemTooltip("Give this character any hero's prop or a stock weapon: one click equips "
                   "it on the right bone, a second click puts it away.");
    const ImRect anchor(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (give && !measuring)
        ImGui::OpenPopup("##sandbox-give-prop-popup");
    give_prop_popup(d, e, scene, scene_count, poses, item, selected_index, anchor);
    k::EndRow();
}

// The free prop's quick "Give to <nearest character>" row: Hand R, Hand L or
// Head attaches it and snaps it onto that socket (zero offset) in one editor
// action, so one Undo step. Draws nothing without a placed character.
void give_to_character_row(RailDesignState& d, const SceneSandboxConfig& scene,
                           unsigned scene_count, const rig::PoseConfig* poses,
                           const ss::Item& item, unsigned selected_index, bool measuring) {
    unsigned nearest = ~0u;
    double best = 0;
    const unsigned count = std::min<unsigned>(scene_count, unsigned(ss::kMaxItems));
    for (unsigned index = 0; index < count; ++index) {
        const ss::Item& row = scene.items[index];
        if (row.uid == item.uid || !item_is_riggable_character(row))
            continue;
        double distance = 0;
        for (int a = 0; a < 3; ++a) {
            const double delta = double(row.position[a]) - double(item.position[a]);
            distance += delta * delta;
        }
        if (nearest == ~0u || distance < best) {
            nearest = index;
            best = distance;
        }
    }
    if (nearest == ~0u)
        return;
    k::VGap(8);
    const ss::Item& hero = scene.items[nearest];
    constexpr rig::AttachPoint kQuick[]{rig::AttachPoint::HandR, rig::AttachPoint::HandL,
                                        rig::AttachPoint::Head};
    constexpr float kPill = 58;
    const float pills = 3 * kPill + 2 * 4;
    k::BeginRow(30, 4);
    {
        const float room = std::max(40.0f, k::Avail() - pills - 8);
        const std::string name = sandbox_fit(hero.name[0] ? hero.name : "Character",
                                             std::max(0.0f, room - k::TextWidth("Give to ")),
                                             k::Role::Body);
        const std::string caption = "Give to " + name;
        k::Text(caption.c_str(), t::text_muted, k::Role::Body, 18, room);
        k::Spring(pills);
        for (const rig::AttachPoint point : kQuick) {
            char id[48];
            std::snprintf(id, sizeof(id), "%s##sandbox-give-to-%u",
                          kAttachSocketLabels[std::size_t(point)], unsigned(point));
            if (k::Button(id, kPill, k::Btn::Secondary) && !measuring)
                send_attach(d, scene, scene_count, poses, item, selected_index, nearest,
                            std::uint32_t(point), false);
            k::ItemTooltip("Attach and snap onto the nearest character's socket in one step. "
                           "Attachment below picks another character or any bone.");
        }
    }
    k::EndRow();
}

// The Attachment body under its disclosure: Character dropdown, then (while
// held) the quick socket pills, the Any bone picker, Keep world pose and the
// Snap to bone / Detach actions. Every change is one editor action, so one
// Undo step.
void attachment_section(RailDesignState& d, SandboxUiState& sandbox,
                        const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, const ss::Item& item,
                        unsigned selected_index, bool measuring) {
    const rig::Pose* pose = poses ? poses->find(item.uid) : nullptr;
    const rig::PropAttach held = pose ? pose->attach : rig::PropAttach{};
    // Characters: placed rigged rows other than this prop.
    std::vector<std::string> names{"None"};
    std::vector<unsigned> rows{~0u};
    int current = 0;
    for (unsigned index = 0; index < scene_count; ++index) {
        const ss::Item& row = scene.items[index];
        if (!item_is_riggable_character(row) || row.uid == item.uid)
            continue;
        if (held.active() && row.uid == held.parent)
            current = int(names.size());
        names.emplace_back(row.name[0] ? row.name : "Character");
        rows.push_back(index);
    }
    std::vector<const char*> labels;
    for (const auto& name : names)
        labels.push_back(name.c_str());
    const bool no_characters = labels.size() < 2;
    k::BeginRow(30, 8);
    k::Label("Character", 76);
    const int picked =
        f::Combo("##sandbox-attach-parent", current, labels.data(), int(labels.size()),
                 labels[std::size_t(current)], k::Avail(), no_characters && !held.active());
    k::EndRow();
    if (no_characters)
        k::ItemTooltip("Place a character first; props ride on its hands, head or any bone.");
    if (picked >= 0 && picked != current && !measuring) {
        if (picked == 0) {
            send_detach(d, scene, scene_count, poses, item, selected_index);
        } else {
            // A new character keeps the current socket or bone when it has one.
            const std::uint32_t target =
                held.on_bone() ? held.bone
                               : std::uint32_t(held.active() ? held.point : rig::AttachPoint::HandR);
            send_attach(d, scene, scene_count, poses, item, selected_index,
                        rows[std::size_t(picked)], target, sandbox.attach_keep_world);
        }
    }
    if (!held.active() || current == 0)
        return;
    const unsigned parent_index = rows[std::size_t(current)];
    // Quick sockets.
    k::VGap(8);
    k::BeginRow(30, 4);
    {
        const float pill = (k::Avail() - 4 * 4) / 5;
        for (const rig::AttachPoint point : kAttachSocketPills) {
            const bool on = !held.on_bone() && held.point == point;
            char id[48];
            std::snprintf(id, sizeof(id), "%s##sandbox-attach-socket%u",
                          kAttachSocketLabels[std::size_t(point)], unsigned(point));
            if (k::Tab(id, on, pill) && !on && !measuring) {
                sandbox.attach_bone_search[0] = 0;
                sandbox.attach_bone_browse = false;
                send_attach(d, scene, scene_count, poses, item, selected_index, parent_index,
                            std::uint32_t(point), sandbox.attach_keep_world);
            }
        }
    }
    k::EndRow();
    // Any bone: live searchable bone list right underneath so typing filters
    // immediately and one click (or Enter) attaches.
    const auto info = scene_sandbox_runtime::rig_info(held.parent);
    std::vector<const char*> bones;
    std::vector<std::uint32_t> keys;
    const std::string search = lowered(sandbox.attach_bone_search);
    if (info) {
        for (const auto& name : info->names) {
            if (name.empty())
                continue;
            const std::uint32_t key = rig::bone_key(name);
            if (!search.empty() && lowered(name).find(search) == std::string::npos)
                continue;
            bones.push_back(name.c_str());
            keys.push_back(key);
        }
    }
    if (held.on_bone()) {
        const char* bone_text = "Bone not on this skeleton";
        if (info) {
            const int at = rig::find_bone_key(info->names, held.bone);
            if (at >= 0)
                bone_text = info->names[std::size_t(at)].c_str();
        }
        k::VGap(6);
        k::BeginRow(18, 8);
        k::Text("Bone", t::text_dim, k::Role::Small, 18, 42);
        k::Text(bone_text, t::text_primary, k::Role::BodyMedium, 18);
        k::EndRow();
    }
    k::VGap(8);
    bool search_active = false;
    k::BeginRow(30, 6);
    {
        const bool has_search = sandbox.attach_bone_search[0] != 0;
        const float btn_w = has_search ? 54.0f : (sandbox.attach_bone_browse ? 50.0f : 64.0f);
        k::InputField("##sandbox-attach-bone-search", sandbox.attach_bone_search,
                      int(sizeof(sandbox.attach_bone_search)),
                      std::max(60.0f, k::Avail() - btn_w - 6.0f));
        search_active = ImGui::IsItemActive();
        if (!has_search && !search_active) {
            const ImVec2 min = ImGui::GetItemRectMin();
            k::PaintText(ImGui::GetWindowDrawList(), k::Role::BodyMedium,
                         info ? "Search bones..." : "Skeleton loading...",
                         ImVec2(min.x + 13 * k::Scale(), min.y + 6 * k::Scale()), 18,
                         t::U32(t::text_dim));
        }
        if (has_search) {
            if (k::Button("Clear##sandbox-attach-bone-clear", btn_w, k::Btn::Secondary) &&
                !measuring) {
                sandbox.attach_bone_search[0] = 0;
            }
        } else {
            if (k::Button(sandbox.attach_bone_browse ? "Hide##sandbox-attach-bone-browse"
                                                     : "Browse##sandbox-attach-bone-browse",
                          btn_w, k::Btn::Secondary, !info) &&
                !measuring) {
                sandbox.attach_bone_browse = !sandbox.attach_bone_browse;
            }
        }
    }
    k::EndRow();
    if (!measuring && search_active && !search.empty() && !bones.empty() &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))) {
        send_attach(d, scene, scene_count, poses, item, selected_index, parent_index, keys[0],
                    sandbox.attach_keep_world);
        sandbox.attach_bone_search[0] = 0;
        sandbox.attach_bone_browse = false;
    }
    if (!search.empty() || sandbox.attach_bone_browse) {
        k::VGap(6);
        if (!info) {
            f::Wrapped("Bones list once the character is live in the scene.", t::text_dim,
                       k::Role::Small);
        } else if (bones.empty()) {
            f::Wrapped("No bones match that search.", t::text_dim, k::Role::Small);
        } else {
            const float s = k::Scale();
            constexpr float kRowH = 24.0f;
            const int visible_rows = std::min(int(bones.size()), 6);
            const float box_h = visible_rows * kRowH + 8.0f;
            const ImRect box = k::Place(0, box_h);
            auto* outer = ImGui::GetWindowDrawList();
            outer->AddRectFilled(box.Min, box.Max, t::U32(t::bg_field), 4.0f * s);
            outer->AddRect(box.Min, box.Max, t::U32(t::border_default), 4.0f * s, 0, s);
            if (!measuring) {
                ImGui::SetCursorScreenPos(ImVec2(box.Min.x + 2.0f * s, box.Min.y + 4.0f * s));
                const bool scrolls = int(bones.size()) > visible_rows;
                ImGui::BeginChild("##sandbox-attach-bone-list",
                                  ImVec2(box.GetWidth() - 4.0f * s, box.GetHeight() - 8.0f * s),
                                  ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoBackground |
                                      (scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
                auto* dl = ImGui::GetWindowDrawList();
                const float row_h = kRowH * s;
                const float row_w =
                    ImGui::GetContentRegionAvail().x - (scrolls ? 4.0f * s : 0.0f);
                for (std::size_t idx = 0; idx < bones.size(); ++idx) {
                    ImGui::PushID(int(idx));
                    const ImVec2 pos = ImGui::GetCursorScreenPos();
                    const ImRect rr(pos, ImVec2(pos.x + row_w, pos.y + row_h));
                    const bool active_bone = held.on_bone() && keys[idx] == held.bone;
                    const ImGuiID bid = ImGui::GetID("##b");
                    ImGui::ItemSize(rr.GetSize());
                    bool hov = false, held_btn = false;
                    bool clicked = false;
                    if (ImGui::ItemAdd(rr, bid))
                        clicked = ImGui::ButtonBehavior(rr, bid, &hov, &held_btn);
                    if (active_bone || hov) {
                        dl->AddRectFilled(
                            rr.Min, rr.Max,
                            t::U32(active_bone ? t::list_selected : t::list_hover),
                            3.0f * s);
                    }
                    dl->PushClipRect(rr.Min, rr.Max, true);
                    k::PaintText(dl, active_bone ? k::Role::BodyMedium : k::Role::Body, bones[idx],
                                 ImVec2(rr.Min.x + 8.0f * s, rr.Min.y + 3.0f * s), 18.0f,
                                 t::U32(active_bone || hov ? t::text_primary : t::text_muted));
                    dl->PopClipRect();
                    if (clicked) {
                        send_attach(d, scene, scene_count, poses, item, selected_index,
                                    parent_index, keys[idx], sandbox.attach_keep_world);
                        sandbox.attach_bone_search[0] = 0;
                        sandbox.attach_bone_browse = false;
                    }
                    ImGui::PopID();
                }
                ImGui::EndChild();
            }
        }
    }
    k::VGap(8);
    k::Checkbox("Keep world pose##sandbox-attach-keep", &sandbox.attach_keep_world);
    k::ItemTooltip("On: switching character, socket or bone keeps the prop exactly where it "
                   "is. Off: it snaps onto the new bone.");
    k::VGap(8);
    k::BeginRow(30, 8);
    {
        const float width = (k::Avail() - 8) / 2;
        const std::uint32_t target = held.on_bone() ? held.bone : std::uint32_t(held.point);
        if (k::Button("Snap to bone##sandbox-attach-snap", width) && !measuring)
            send_attach(d, scene, scene_count, poses, item, selected_index, parent_index,
                        target, false);
        k::ItemTooltip("Zero the offset: the prop sits exactly on the bone.");
        if (k::Button("Detach##sandbox-attach-detach", width) && !measuring)
            send_detach(d, scene, scene_count, poses, item, selected_index);
        k::ItemTooltip("Stand the prop on its own where it is now.");
    }
    k::EndRow();
}

// ---- Cinematography pack (Camera drawer and Citadel DOF) ---------------------
constexpr const char* kAspectLabels[cinema::kAspectPresetCount]{
    "Off", "2.39:1 Scope", "2.00:1", "1.85:1", "16:9", "9:16", "4:3", "1:1 Square"};
constexpr const char* kSocialSafeLabels[cinema::kSocialPresetCount]{
    "Off", "TikTok", "Reels", "Shorts"};
constexpr const char* kShakeLabels[cinema::kShakeCount]{"Off", "Handheld", "Breath", "Walk",
                                                        "Impact"};
// Anchor pills in reading order (Head first); ids are cinema::Anchor.
constexpr cinema::Anchor kAnchorPills[]{cinema::Anchor::Head, cinema::Anchor::Chest,
                                        cinema::Anchor::Pelvis, cinema::Anchor::Origin};
constexpr const char* kAnchorPillLabels[]{"Head", "Chest", "Pelvis", "Origin"};

// Placed objects as a dropdown: `first` ("Off" / "Manual") then every placed
// row by name; `index` lands on `uid` (0 when it is gone).
struct TargetList {
    std::vector<std::string> names;
    std::vector<const char*> items;
    std::vector<std::uint32_t> uids;
    int index = 0;
};
TargetList cinema_targets(const char* first, std::uint32_t uid) {
    TargetList list;
    list.names.emplace_back(first);
    list.uids.push_back(0);
    // In Replay sessions, live match heroes from the roster are valid Look-At
    // and Focus targets even when zero Scene Builder objects are placed.
    if (!editor_snapshot().stage) {
        EditorRoster roster{};
        if (editor_roster_snapshot(roster)) {
            const unsigned rcount =
                std::min<unsigned>(roster.count, unsigned(kEditorRosterPlayers));
            for (unsigned i = 0; i < rcount; ++i) {
                const auto& player = roster.players[i];
                if (!player.entity_index)
                    continue;
                char label[112]{};
                OverlayPanel::roster_label(player, label, sizeof(label));
                const std::uint32_t ruid = cinema::replay_hero_uid(player.entity_index);
                list.names.emplace_back(label);
                list.uids.push_back(ruid);
                if (ruid == uid)
                    list.index = int(list.uids.size() - 1);
            }
        }
    }
    std::map<std::string, unsigned> seen;
    if (const auto scene = editor_scene_sandbox_snapshot()) {
        for (std::uint32_t i = 0; i < scene->count && i < scene->items.size(); ++i) {
            const auto& item = scene->items[i];
            if (!item.uid)
                continue;
            std::string name(item.name, strnlen(item.name, sizeof(item.name)));
            if (name.empty())
                name = item.is_light ? "Light" : "Object";
            const unsigned count = ++seen[name];
            if (count > 1)
                name += " #" + std::to_string(count);
            list.names.push_back(std::move(name));
            list.uids.push_back(item.uid);
            if (item.uid == uid)
                list.index = int(list.uids.size() - 1);
        }
    }
    for (const auto& name : list.names)
        list.items.push_back(name.c_str());
    return list;
}

// One labelled slider that calls `send(value)` on release.
template <class Send>
void cinema_slider(RailDesignState& d, const char* label, double published, float low,
                   float high, const char* fmt, float reset, Send&& send) {
    auto& n = d.number(label, published);
    float value = float(n.value);
    const auto e = f::SliderLine(label, &value, low, high, fmt, 96, 0, f::Resets(reset));
    n.value = value;
    n.active = e.active;
    if (e.released && send(double(value)))
        n.pending_until = ImGui::GetTime() + 1;
}

bool anchor_pills(const char* id, cinema::Anchor current, cinema::Anchor& chosen,
                  bool disabled = false) {
    k::BeginRow(30, 6);
    k::Label("Anchor", 90);
    bool pressed = false;
    for (std::size_t i = 0; i < 4; ++i) {
        char label[48];
        std::snprintf(label, sizeof(label), "%s##%s-%zu", kAnchorPillLabels[i], id, i);
        if (k::Tab(label, current == kAnchorPills[i], 62, disabled)) {
            chosen = kAnchorPills[i];
            pressed = true;
        }
    }
    k::EndRow();
    return pressed;
}

bool send_look_at(RailDesignState& d, const cinema::Settings& c) {
    CameraPose p{};
    p[0] = double(c.look_at_anchor);
    p[1] = std::clamp(std::round(c.look_at_weight * 10000.0) / 10000.0, 0.0, 1.0);
    for (std::size_t i = 0; i < 3; ++i)
        p[2 + i] = c.look_at_offset[i];
    return d.send(EditorAction::SetCameraLookAt, double(c.look_at_uid), &p);
}
bool send_focus(RailDesignState& d, const cinema::Settings& c) {
    CameraPose p{};
    p[0] = double(c.focus_anchor);
    p[1] = std::clamp(std::round(c.focus_offset * 10.0) / 10.0, -cinema::kFocusOffsetLimit,
                      cinema::kFocusOffsetLimit);
    p[2] = std::clamp(std::round(c.focus_smoothing * 100.0) / 100.0, 0.0, cinema::kSmoothingMax);
    return d.send(EditorAction::SetDofFocusTarget, double(c.focus_uid), &p);
}
bool send_shake(RailDesignState& d, const cinema::Settings& c) {
    CameraPose p{};
    p[0] = std::clamp(std::round(c.shake_intensity * 100.0) / 100.0, 0.0, cinema::kIntensityMax);
    p[1] = std::clamp(std::round(c.shake_speed * 100.0) / 100.0, cinema::kSpeedMin,
                      cinema::kSpeedMax);
    p[2] = double(std::clamp(c.shake_seed, cinema::kSeedMin, cinema::kSeedMax));
    return d.send(EditorAction::SetCameraShake, double(c.shake), &p);
}

bool send_shake_key_add(RailDesignState& d, double time, double intensity, double speed) {
    CameraPose p{};
    p[0] = std::clamp(std::round(time * 100.0) / 100.0, 0.0, cinema::kShakeKeyTimeMax);
    p[1] = std::clamp(std::round(intensity * 100.0) / 100.0, 0.0, cinema::kIntensityMax);
    p[2] = std::clamp(std::round(speed * 100.0) / 100.0, cinema::kSpeedMin, cinema::kSpeedMax);
    return d.send(EditorAction::SetCameraShake, double(cinema::kShakeKeyOpAdd), &p);
}
bool send_shake_key_delete(RailDesignState& d, std::uint32_t index) {
    CameraPose p{};
    p[0] = double(index);
    return d.send(EditorAction::SetCameraShake, double(cinema::kShakeKeyOpDelete), &p);
}
bool send_shake_key_clear(RailDesignState& d) {
    CameraPose p{};
    return d.send(EditorAction::SetCameraShake, double(cinema::kShakeKeyOpClear), &p);
}

// Camera drawer: "Viewport guides" and "Cinematography" disclosures right
// under the Rule of thirds switch. Both start collapsed, so the drawer keeps
// its height until one is opened.
void draw_wave2_camera_tools(RailDesignState& d, const EditorSnapshot& snap, bool locked);

void draw_camera_cinema(RailDesignState& d, const EditorSnapshot& snap, bool locked,
                        bool unfold_guides = false) {
    auto guide = cinema::decode_framing_flags(editor_framing_grid_flags());
    if (guide.active()) {
        d.guide_opacity = guide.opacity;
    } else {
        // Hidden: every guide reads off; the last matte opacity is kept.
        guide = cinema::FramingGuide{0, 0, d.guide_opacity};
    }
    auto send_guide = [&](const cinema::FramingGuide& g) {
        CameraPose p{};
        p[0] = double(g.aspect);
        p[1] = double(std::min(g.opacity, 100u));
        p[2] = double(g.guides & cinema::kGuideBits);
        p[3] = double(std::min(g.social_safe, cinema::kSocialPresetCount - 1));
        return d.send(EditorAction::SetFramingGuide, 0, &p);
    };
    if (!unfold_guides) {
        k::VGap(10);
        k::Disclosure("Viewport guides", &d.viewport_guides);
    }
    if (d.viewport_guides || unfold_guides) {
        k::VGap(10);
        int aspect = int(std::min(guide.aspect, cinema::kAspectPresetCount - 1));
        k::BeginRow(30, 10);
        k::Label("Aspect matte", 90);
        if (k::Dropdown("##cam-matte", &aspect, kAspectLabels, int(cinema::kAspectPresetCount), 0,
                        locked)) {
            auto g = guide;
            g.aspect = std::uint32_t(aspect);
            send_guide(g);
        }
        k::EndRow();
        k::VGap(10);
        {
            f::Greyed off(locked || guide.aspect == 0);
            cinema_slider(d, "Matte opacity###cam-matte-opacity", double(guide.opacity), 0, 100,
                          "%.0f %%", 75, [&](double v) {
                              auto g = guide;
                              g.opacity = std::uint32_t(std::clamp(std::lround(v), 0L, 100L));
                              return send_guide(g);
                          });
        }
        k::VGap(10);
        {
            const bool social_off = locked || guide.aspect != cinema::kAspectVertical;
            f::Greyed off(social_off);
            int social = int(std::min(guide.social_safe, cinema::kSocialPresetCount - 1));
            k::BeginRow(30, 10);
            k::Label("Social safe", 90);
            if (k::Dropdown("##cam-social-safe", &social, kSocialSafeLabels,
                            int(cinema::kSocialPresetCount), 0, social_off)) {
                auto g = guide;
                g.social_safe = std::uint32_t(social);
                send_guide(g);
            }
            k::EndRow();
            k::ItemTooltip(social_off
                               ? "Select 9:16 aspect matte to preview TikTok, Reels or Shorts safe zones."
                               : "Non-recorded platform UI exclusion overlay inside the 9:16 matte.");
        }
        k::VGap(10);
        const struct {
            const char* label;
            std::uint32_t bit;
        } toggles[]{{"Rule of thirds##guide-thirds", cinema::kGuideThirds},
                    {"Center cross##guide-cross", cinema::kGuideCross},
                    {"Safe frames##guide-safe", cinema::kGuideSafe}};
        k::BeginRow(18, 16);
        for (const auto& toggle : toggles) {
            bool on = (guide.guides & toggle.bit) != 0;
            if (k::Checkbox(toggle.label, &on, locked)) {
                auto g = guide;
                g.guides = on ? (g.guides | toggle.bit) : (g.guides & ~toggle.bit);
                send_guide(g);
            }
        }
        k::EndRow();
        // L3-04: Non-recorded Live Focus Peaking & Zebra Viewfinder overlay.
        {
            const auto w2p_ptr = editor_wave2_post_fx();
            wave2::PostFxExt w2p = w2p_ptr ? *w2p_ptr : wave2::PostFxExt{};
            auto send_w2p = [&](int op, double v0, double v1 = 0.0, double v2 = 0.0) {
                CameraPose p{};
                p[0] = double(op);
                p[1] = v0;
                p[2] = v1;
                p[3] = v2;
                d.send(EditorAction::SetWave2PostFx, double(op), &p);
            };
            k::VGap(8);
            k::BeginRow(18, 16);
            bool peak = w2p.peaking();
            if (k::Checkbox("Focus peaking##vf-peak", &peak, locked))
                send_w2p(2, peak ? 1.0 : 0.0);
            k::ItemTooltip("Non-recorded viewfinder highlight on sharp in-focus edges (never baked into video).");
            bool zebra = w2p.zebras();
            if (k::Checkbox("Zebras##vf-zebra", &zebra, locked))
                send_w2p(3, zebra ? 1.0 : 0.0);
            k::ItemTooltip("Non-recorded diagonal clip warning on overexposed highlights (never baked into video).");
            if (peak || zebra) {
                const float bw = std::ceil(k::TextWidth("Viewfinder", k::Role::Small));
                k::Spring(bw);
                k::Text("Viewfinder", t::text_dim, k::Role::Small, 18, bw, k::Align::Right);
            }
            k::EndRow();
            if (peak) {
                k::VGap(8);
                static constexpr const char* kPeakCols[4]{"Cyan", "Red", "Green", "Amber"};
                k::BeginRow(26, 4);
                const float cw = std::floor((k::Avail() - 12.0f) * 0.25f);
                for (int ci = 0; ci < 4; ++ci) {
                    char cid[32];
                    std::snprintf(cid, sizeof(cid), "%s##vf-col-%d", kPeakCols[ci], ci);
                    if (k::Tab(cid, int(w2p.peaking_color) == ci, ci < 3 ? cw : 0.0f, locked))
                        send_w2p(4, double(ci));
                }
                k::EndRow();
                k::VGap(6);
                auto& n_fdist = d.number("Focus dist###vf-fdist", w2p.focus_distance);
                float fdist = float(n_fdist.value);
                const auto ed = f::SliderLine("Focus dist###vf-fdist", &fdist, 10.f, 2500.f,
                                              "%.0f u", 72, 0, f::Resets(320.f, locked));
                n_fdist.value = fdist;
                n_fdist.active = ed.active;
                if (ed.released && !d.measuring) {
                    send_w2p(5, double(fdist), double(w2p.focus_band), double(w2p.peaking_strength));
                    n_fdist.pending_until = ImGui::GetTime() + 1.0;
                }
                k::VGap(6);
                auto& n_band = d.number("Focus band###vf-band", w2p.focus_band * 100.0);
                float band_pct = float(n_band.value);
                const auto eb = f::SliderLine("Focus band###vf-band", &band_pct, 2.f, 50.f,
                                              "%.0f %%", 72, 0, f::Resets(12.f, locked));
                n_band.value = band_pct;
                n_band.active = eb.active;
                if (eb.released && !d.measuring) {
                    send_w2p(5, double(w2p.focus_distance), double(band_pct * 0.01f),
                             double(w2p.peaking_strength));
                    n_band.pending_until = ImGui::GetTime() + 1.0;
                }
            }
            if (zebra) {
                k::VGap(6);
                auto& n_zebra = d.number("Zebra clip###vf-zthresh", w2p.zebra_threshold * 100.0);
                float z_pct = float(n_zebra.value);
                const auto ez = f::SliderLine("Zebra clip###vf-zthresh", &z_pct, 70.f, 100.f,
                                              "%.0f %%", 72, 0, f::Resets(92.f, locked));
                n_zebra.value = z_pct;
                n_zebra.active = ez.active;
                if (ez.released && !d.measuring) {
                    send_w2p(6, double(z_pct * 0.01f));
                    n_zebra.pending_until = ImGui::GetTime() + 1.0;
                }
            }
        }
    }
    cinema::Settings c{};
    editor_cinema_config(c);
    auto look = cinema_targets("Off", c.look_at_uid);
    const bool look_active = look.index > 0;
    char badge[48];
    if (look_active && c.shake != cinema::Shake::Off)
        std::snprintf(badge, sizeof(badge), "Look-At \xC2\xB7 %s", kShakeLabels[unsigned(c.shake)]);
    else if (look_active)
        std::snprintf(badge, sizeof(badge), "Look-At");
    else if (c.shake != cinema::Shake::Off && c.shake_key_count > 0)
        std::snprintf(badge, sizeof(badge), "%s \xC2\xB7 %u %s",
                      kShakeLabels[unsigned(c.shake)], c.shake_key_count,
                      c.shake_key_count == 1u ? "key" : "keys");
    else if (c.shake != cinema::Shake::Off)
        std::snprintf(badge, sizeof(badge), "%s", kShakeLabels[unsigned(c.shake)]);
    else
        std::snprintf(badge, sizeof(badge), "Off");
    k::VGap(10);
    k::BeginRow(18, 8);
    k::Disclosure("Cinematography", &d.cinematography);
    const float badge_w = std::ceil(k::TextWidth(badge, k::Role::Small));
    k::Spring(badge_w);
    k::Text(badge, t::text_dim, k::Role::Small, 18, badge_w, k::Align::Right);
    k::EndRow();
    if (!d.cinematography)
        return;
    k::VGap(10);
    int look_index = look.index;
    k::BeginRow(30, 10);
    k::Label("Look-At target", 90);
    if (k::Dropdown("##cam-look-at", &look_index, look.items.data(), int(look.items.size()), 0,
                    locked)) {
        auto next = c;
        next.look_at_uid = look.uids[std::size_t(look_index)];
        send_look_at(d, next);
    }
    k::EndRow();
    if (look_active) {
        f::Greyed off(locked);
        k::VGap(10);
        cinema::Anchor anchor = c.look_at_anchor;
        if (anchor_pills("look-anchor", c.look_at_anchor, anchor, locked)) {
            auto next = c;
            next.look_at_anchor = anchor;
            send_look_at(d, next);
        }
        k::VGap(10);
        cinema_slider(d, "Blend###cam-look-blend", c.look_at_weight * 100.0, 0, 100, "%.0f %%",
                      100, [&](double v) {
                          auto next = c;
                          next.look_at_weight = std::clamp(v / 100.0, 0.0, 1.0);
                          return send_look_at(d, next);
                      });
        // Offset: world units added to the target point (X / Y / Z), each
        // axis tinted like the Curves graph; Reset clears all three.
        k::VGap(10);
        k::Label("Offset");
        k::VGap(4);
        k::BeginRow(30, 6);
        {
            static constexpr const char* kAxes[3] = {"X", "Y", "Z"};
            const ImVec4 tints[3] = {t::curve_x, t::curve_y, t::curve_z};
            const bool offset_set =
                c.look_at_offset[0] != 0 || c.look_at_offset[1] != 0 || c.look_at_offset[2] != 0;
            constexpr float reset_width = 58;
            const float field = std::floor(
                (k::Avail() - 3.0f * 12.0f - 6.0f * 6.0f - (offset_set ? reset_width : 0.0f)) /
                3.0f);
            for (int axis = 0; axis < 3; ++axis) {
                k::Text(kAxes[axis], tints[axis], k::Role::Body, 30.0f, 12.0f, k::Align::Center);
                char id[32];
                std::snprintf(id, sizeof(id), "##cam-look-offset-%d", axis);
                auto& n = d.number(id, c.look_at_offset[std::size_t(axis)]);
                const auto e = f::DragField(id, &n.value, 1.0, 0.0, field, locked, 1.0);
                n.active = e.active;
                if (e.released && !d.measuring) {
                    auto next = c;
                    next.look_at_offset[std::size_t(axis)] =
                        std::round(
                            std::clamp(n.value, -cinema::kOffsetLimit, cinema::kOffsetLimit) *
                            10.0) /
                        10.0;
                    if (send_look_at(d, next))
                        n.pending_until = ImGui::GetTime() + 1;
                }
            }
            if (offset_set) {
                if (k::Button("Reset##cam-look-offset-reset", reset_width, k::Btn::Secondary,
                              locked) &&
                    !d.measuring) {
                    auto next = c;
                    next.look_at_offset = {0.0, 0.0, 0.0};
                    if (send_look_at(d, next)) {
                        for (auto& entry : d.numbers)
                            if (!entry.second.active)
                                entry.second.pending_until = 0;
                    }
                }
                k::ItemTooltip("Aim at the target point itself again.");
            }
        }
        k::EndRow();
    }
    k::VGap(10);
    k::Label("Camera shake");
    k::VGap(8);
    k::BeginRow(30, 6);
    for (std::uint32_t preset = 0; preset < cinema::kShakeCount; ++preset) {
        char label[40];
        std::snprintf(label, sizeof(label), "%s##cam-shake-%u", kShakeLabels[preset], preset);
        if (k::Tab(label, unsigned(c.shake) == preset, 70, locked) &&
            unsigned(c.shake) != preset) {
            auto next = c;
            next.shake = cinema::Shake(preset);
            send_shake(d, next);
        }
    }
    k::EndRow();
    if (c.shake != cinema::Shake::Off) {
        f::Greyed off(locked);
        k::VGap(10);
        cinema_slider(d, "Intensity###cam-shake-intensity", c.shake_intensity * 100.0, 0, 300,
                      "%.0f %%", 100, [&](double v) {
                          auto next = c;
                          next.shake_intensity = std::clamp(v / 100.0, 0.0, cinema::kIntensityMax);
                          return send_shake(d, next);
                      });
        k::VGap(10);
        cinema_slider(d, "Speed###cam-shake-speed", c.shake_speed, float(cinema::kSpeedMin),
                      float(cinema::kSpeedMax), "%.2f x", 1, [&](double v) {
                          auto next = c;
                          next.shake_speed = std::clamp(v, cinema::kSpeedMin, cinema::kSpeedMax);
                          return send_shake(d, next);
                      });
        k::VGap(10);
        cinema_slider(d, "Seed###cam-shake-seed", double(c.shake_seed), 1, 9999, "%.0f", 1,
                      [&](double v) {
                          auto next = c;
                          next.shake_seed = std::uint32_t(std::clamp(
                              std::lround(v), long(cinema::kSeedMin), long(cinema::kSeedMax)));
                          return send_shake(d, next);
                      });
        // Keyframeable shake intensity & speed over shot time (works in both
        // Replay and Scene sessions).
        k::VGap(10);
        double shot_t = snap.playing ? snap.phase : snap.playhead;
        if (snap.stage) {
            const auto clk = scene_sandbox_runtime::anim_clock();
            if (clk.running) {
                shot_t = clk.time;
            } else if (const auto tl = editor_scene_anim_snapshot()) {
                shot_t = double(tl->playhead);
            }
        }
        shot_t = std::clamp(std::isfinite(shot_t) ? shot_t : 0.0, 0.0, cinema::kShakeKeyTimeMax);
        int match_idx = -1;
        for (std::uint32_t i = 0; i < c.shake_key_count && i < cinema::kMaxShakeKeys; ++i) {
            if (std::abs(c.shake_keys[i].time - shot_t) <= 0.05) {
                match_idx = int(i);
                break;
            }
        }
        char key_hdr[64];
        if (c.shake_key_count > 0) {
            double cur_i = 0.0, cur_s = 1.0;
            cinema::sample_shake_params(c, shot_t, cur_i, cur_s);
            std::snprintf(key_hdr, sizeof(key_hdr), "%.2f s \xC2\xB7 %.0f%%", shot_t,
                          cur_i * 100.0);
        } else {
            std::snprintf(key_hdr, sizeof(key_hdr), "Constant (at %.2f s)", shot_t);
        }
        k::BeginRow(18, 6);
        k::Label("Shake keys", 90);
        const float hdr_w = std::ceil(k::TextWidth(key_hdr, k::Role::Small));
        k::Spring(hdr_w);
        k::Text(key_hdr, t::text_dim, k::Role::Small, 18, hdr_w, k::Align::Right);
        k::EndRow();
        k::VGap(6);
        k::BeginRow(28, 6);
        const bool can_add =
            !locked && (match_idx >= 0 || c.shake_key_count < cinema::kMaxShakeKeys);
        const char* key_btn = match_idx >= 0 ? "Update key##cam-shake-key-add"
                                             : "+ Key at playhead##cam-shake-key-add";
        const float key_btn_w = std::ceil(k::TextWidth(key_btn)) + 20.0f;
        if (k::Button(key_btn, key_btn_w, k::Btn::Secondary, !can_add) && !d.measuring)
            send_shake_key_add(d, shot_t, c.shake_intensity, c.shake_speed);
        k::ItemTooltip("Keyframes the current shake intensity and speed at the active shot "
                       "time (works in both Replay and Scene).");
        if (c.shake_key_count > 0) {
            const float clr_w = std::ceil(k::TextWidth("Clear")) + 20.0f;
            k::Spring(clr_w);
            if (k::Button("Clear##cam-shake-key-clear", clr_w, k::Btn::Secondary, locked) &&
                !d.measuring)
                send_shake_key_clear(d);
            k::ItemTooltip("Remove all shake keyframes and return to constant intensity.");
        }
        k::EndRow();
        for (std::uint32_t i = 0; i < c.shake_key_count && i < cinema::kMaxShakeKeys; ++i) {
            const auto& sk = c.shake_keys[i];
            k::VGap(4);
            k::BeginRow(24, 6);
            char row_txt[72];
            std::snprintf(row_txt, sizeof(row_txt), "%.2f s \xC2\xB7 %.0f%% \xC2\xB7 %.2fx",
                          sk.time, sk.intensity * 100.0, sk.speed);
            const ImVec4 ink = (int(i) == match_idx) ? t::text_primary : t::text_muted;
            k::Text(row_txt, ink, k::Role::Small, 24, std::max(60.0f, k::Avail() - 34.0f));
            char del_id[36];
            std::snprintf(del_id, sizeof(del_id), "x##cam-shake-key-del-%u", i);
            k::Spring(24.0f);
            if (k::Button(del_id, 24.0f, k::Btn::Secondary, locked) && !d.measuring)
                send_shake_key_delete(d, i);
            k::ItemTooltip("Delete this shake keyframe.");
            k::EndRow();
        }
    }
    if (!unfold_guides)
        draw_wave2_camera_tools(d, snap, locked);
}

// Camera drawer: collapsible Physical Camera Rig builder right under
// Cinematography (collapsed by default so the drawer keeps its compact height).
void draw_camera_rig(RailDesignState& d, const EditorSnapshot& snap, bool locked) {
    static constexpr const char* kRigLabels[5] = {"Off", "Rail", "Crane", "Orbit", "Tripod"};
    static constexpr const char* kEaseLabels[4] = {"Linear", "Ease in-out", "Ease in", "Ease out"};
    char badge[40]{};
    if (d.camera_rig_type > 0 && d.camera_rig_type < 5)
        std::snprintf(badge, sizeof(badge), "%s \xC2\xB7 %.1f s", kRigLabels[d.camera_rig_type],
                      d.camera_rig_duration);
    else
        std::snprintf(badge, sizeof(badge), "Off");
    k::VGap(10);
    k::BeginRow(18, 8);
    k::Disclosure("Camera rig", &d.camera_rig);
    const float badge_w = std::ceil(k::TextWidth(badge, k::Role::Small));
    k::Spring(badge_w);
    k::Text(badge, t::text_dim, k::Role::Small, 18, badge_w, k::Align::Right);
    k::EndRow();
    if (!d.camera_rig)
        return;
    k::VGap(10);
    {
        const float tab_gap = 6.0f;
        const float tab_w = std::floor((k::Avail() - 4.0f * tab_gap) / 5.0f);
        k::BeginRow(30, tab_gap);
        for (int kind = 0; kind < 5; ++kind) {
            char id[36];
            std::snprintf(id, sizeof(id), "%s##cam-rig-%d", kRigLabels[kind], kind);
            if (k::Tab(id, d.camera_rig_type == kind, kind == 4 ? 0.0f : tab_w, locked))
                d.camera_rig_type = kind;
        }
        k::EndRow();
    }
    if (d.camera_rig_type == 0)
        return;
    f::Greyed off(locked);
    constexpr float kRigGap = 10.0f;
    constexpr float kRigLabelW = 60.0f;
    k::VGap(10);
    k::BeginRow(30, kRigGap);
    k::Label("Ease", kRigLabelW);
    k::Dropdown("##cam-rig-ease", &d.camera_rig_ease, kEaseLabels, 4, 0, locked);
    k::EndRow();
    k::VGap(10);
    const char* span_label = (d.camera_rig_type == 1) ? "Length"
                           : (d.camera_rig_type == 2) ? "Boom"
                                                      : "Radius";
    const float col_w = std::floor((k::Avail() - kRigGap) * 0.5f);
    const float left_field_w = std::max(56.0f, col_w - kRigLabelW - kRigGap);
    k::BeginRow(30, kRigGap);
    {
        auto& dur = d.number("##cam-rig-dur", d.camera_rig_duration);
        k::Label("Duration", kRigLabelW);
        const auto e = f::DragField("##cam-rig-dur", &dur.value, 0.1, 4.0, left_field_w, locked,
                                    0.1);
        dur.active = e.active;
        if (e.released && !d.measuring)
            d.camera_rig_duration = std::clamp(dur.value, 0.25, 120.0);
    }
    {
        auto& rad = d.number("##cam-rig-rad", d.camera_rig_radius);
        k::Label(span_label, kRigLabelW);
        const auto e = f::DragField("##cam-rig-rad", &rad.value, 5.0, 220.0, 0.0f, locked, 1.0);
        rad.active = e.active;
        if (e.released && !d.measuring)
            d.camera_rig_radius = std::clamp(rad.value, 10.0, 5000.0);
    }
    k::EndRow();
    k::VGap(8);
    k::BeginRow(30, kRigGap);
    {
        auto& swp = d.number("##cam-rig-sweep", d.camera_rig_sweep);
        k::Label("Sweep", kRigLabelW);
        const auto e = f::DragField("##cam-rig-sweep", &swp.value, 5.0, 360.0, left_field_w, locked,
                                    1.0);
        swp.active = e.active;
        if (e.released && !d.measuring)
            d.camera_rig_sweep = std::clamp(swp.value, -720.0, 720.0);
    }
    {
        auto& lift = d.number("##cam-rig-lift", d.camera_rig_lift);
        k::Label("Lift Z", kRigLabelW);
        const auto e = f::DragField("##cam-rig-lift", &lift.value, 4.0, 0.0, 0.0f, locked, 1.0);
        lift.active = e.active;
        if (e.released && !d.measuring)
            d.camera_rig_lift = std::clamp(lift.value, -2000.0, 2000.0);
    }
    k::EndRow();
    k::VGap(10);
    k::BeginRow(30, 8);
    const float reset_w = 78.0f;
    if (k::Button("Reset##cam-rig-reset", reset_w, k::Btn::Secondary, locked) && !d.measuring) {
        d.camera_rig_duration = 4.0;
        d.camera_rig_radius = 220.0;
        d.camera_rig_sweep = 360.0;
        d.camera_rig_lift = 0.0;
    }
    if (k::Button("Build camera path##cam-rig-build", 0, k::Btn::Secondary, locked || snap.playing) &&
        !d.measuring) {
        CameraPose p{};
        p[0] = double(d.camera_rig_type);
        p[1] = double(d.camera_rig_ease);
        p[2] = d.camera_rig_duration;
        p[3] = d.camera_rig_radius;
        p[4] = d.camera_rig_sweep;
        p[5] = d.camera_rig_lift;
        p[6] = double(d.camera_rig_samples);
        d.send(EditorAction::ApplyCameraRig, 0.0, &p);
    }
    k::ItemTooltip("Compile this rig into standard camera keyframes around the current view or "
                   "Cinematography Look-At target.");
    k::EndRow();
}

// Wave 2 Camera Guard, Clip Planes, Time Domain, Spline Drag, Modifier Stack &
// Multi-Cam Cut Attach (XG-L3-04, XG-L1-02, XG-L3-01, L1-08).
void draw_wave2_camera_tools(RailDesignState& d, const EditorSnapshot& /*snap*/, bool locked) {
    const auto w2c_ptr = editor_wave2_camera();
    const wave2::CameraExt w2c = w2c_ptr ? *w2c_ptr : wave2::CameraExt{};
    auto send_w2c = [&](int op, double v0, double v1 = 0.0, double v2 = 0.0, double v3 = 0.0) {
        CameraPose p{};
        p[0] = double(op);
        p[1] = v0;
        p[2] = v1;
        p[3] = v2;
        p[4] = v3;
        d.send(EditorAction::SetWave2Camera, double(op), &p);
    };

    char g_badge[48];
    if (w2c.collision_guard() && w2c.clip_override())
        std::snprintf(g_badge, sizeof(g_badge), "Guard \xC2\xB7 Clip");
    else if (w2c.collision_guard())
        std::snprintf(g_badge, sizeof(g_badge), "Guard %.0f u", double(w2c.collision_cushion));
    else if (w2c.clip_override())
        std::snprintf(g_badge, sizeof(g_badge), "Near %.0f u", double(w2c.near_clip));
    else
        std::snprintf(g_badge, sizeof(g_badge), "Off");
    k::VGap(10);
    k::BeginRow(18, 8);
    k::Disclosure("Camera guard & clip##cam-guard-disc", &d.cam_guard_open);
    const float gbw = std::ceil(k::TextWidth(g_badge, k::Role::Small));
    k::Spring(gbw);
    k::Text(g_badge, t::text_dim, k::Role::Small, 18, gbw, k::Align::Right);
    k::EndRow();
    if (d.cam_guard_open) {
        k::VGap(8);
        k::BeginRow(18, 12);
        bool guard = w2c.collision_guard();
        if (k::Checkbox("Collision guard##cam-col-guard", &guard, locked))
            send_w2c(0, guard ? 1.0 : 0.0);
        k::ItemTooltip("Keep free, orbit, and follow cameras cushioned outside map walls and floors.");
        bool sdrag = w2c.spline_drag();
        if (k::Checkbox("3D spline drag (G/R)##cam-spline-drag", &sdrag, locked))
            send_w2c(5, sdrag ? 1.0 : 0.0);
        k::ItemTooltip("Click or press G/R on rendered 3D camera path nodes to drag them in the viewport.");
        k::EndRow();
        if (guard) {
            k::VGap(6);
            auto& n_cush = d.number("Wall cushion###cam-cushion", w2c.collision_cushion);
            float cush = float(n_cush.value);
            const auto ec = f::SliderLine("Wall cushion###cam-cushion", &cush, 4.f, 96.f, "%.0f u",
                                          82, 0, f::Resets(18.f, locked));
            n_cush.value = cush;
            n_cush.active = ec.active;
            if (ec.released && !d.measuring) {
                send_w2c(1, double(cush), double(w2c.floor_clearance));
                n_cush.pending_until = ImGui::GetTime() + 1.0;
            }
            k::VGap(6);
            auto& n_flr = d.number("Floor clear###cam-floor", w2c.floor_clearance);
            float flr = float(n_flr.value);
            const auto ef = f::SliderLine("Floor clear###cam-floor", &flr, 4.f, 64.f, "%.0f u", 82,
                                          0, f::Resets(12.f, locked));
            n_flr.value = flr;
            n_flr.active = ef.active;
            if (ef.released && !d.measuring) {
                send_w2c(1, double(w2c.collision_cushion), double(flr));
                n_flr.pending_until = ImGui::GetTime() + 1.0;
            }
        }
        k::VGap(8);
        k::BeginRow(18, 8);
        bool clip = w2c.clip_override();
        if (k::Checkbox("Near clip override##cam-clip-on", &clip, locked))
            send_w2c(2, clip ? 1.0 : 0.0);
        k::ItemTooltip("Override near clip distance for close-up collision clearance and focus peaking (min 1 u).");
        k::EndRow();
        if (clip) {
            k::VGap(6);
            auto& n_nclip = d.number("Near clip###cam-near", w2c.near_clip);
            float nclip = float(n_nclip.value);
            const auto en = f::SliderLine("Near clip###cam-near", &nclip, 1.f, 128.f, "%.1f u", 82,
                                          0, f::Resets(4.f, locked));
            n_nclip.value = nclip;
            n_nclip.active = en.active;
            if (en.released && !d.measuring) {
                send_w2c(3, double(nclip), double(w2c.far_clip));
                n_nclip.pending_until = ImGui::GetTime() + 1.0;
            }
        }
    }

    int active_mods = 0;
    for (std::uint32_t i = 0; i < w2c.mod_count && i < wave2::kMaxCameraMods; ++i) {
        const auto mk = w2c.mods[i].kind;
        if ((mk == wave2::kModHandheld || mk == wave2::kModHorizonLock) && w2c.mods[i].enabled &&
            w2c.mods[i].weight > 0.0f)
            ++active_mods;
    }
    char m_badge[32];
    if (active_mods > 0)
        std::snprintf(m_badge, sizeof(m_badge), "%d active", active_mods);
    else
        std::snprintf(m_badge, sizeof(m_badge), "Off");
    k::VGap(10);
    k::BeginRow(18, 8);
    k::Disclosure("Modifier stack##cam-mods-disc", &d.cam_mods_open);
    const float mbw = std::ceil(k::TextWidth(m_badge, k::Role::Small));
    k::Spring(mbw);
    k::Text(m_badge, t::text_dim, k::Role::Small, 18, mbw, k::Align::Right);
    k::EndRow();
    if (d.cam_mods_open) {
        static constexpr const char* kModLabels[2]{"Handheld", "Horizon lock"};
        static constexpr wave2::ModifierKind kModKinds[2]{wave2::kModHandheld,
                                                          wave2::kModHorizonLock};
        for (int mi = 0; mi < 2; ++mi) {
            bool on = false;
            float wgt = 1.0f;
            for (std::uint32_t k_i = 0; k_i < w2c.mod_count && k_i < wave2::kMaxCameraMods; ++k_i) {
                if (w2c.mods[k_i].kind == kModKinds[mi]) {
                    on = w2c.mods[k_i].enabled;
                    wgt = w2c.mods[k_i].weight;
                    break;
                }
            }
            k::VGap(6);
            k::BeginRow(18, 8);
            char cid[48];
            std::snprintf(cid, sizeof(cid), "%s##cam-mod-%d", kModLabels[mi], mi);
            if (k::Checkbox(cid, &on, locked))
                send_w2c(6, double(kModKinds[mi]), on ? 1.0 : 0.0, double(wgt));
            k::EndRow();
            if (on) {
                k::VGap(4);
                char sid[48];
                std::snprintf(sid, sizeof(sid), "Mix###cam-mod-w-%d", mi);
                auto& n_pct = d.number(sid, double(wgt) * 100.0);
                float pct = float(n_pct.value);
                const auto ew = f::SliderLine(sid, &pct, 0.f, 100.f, "%.0f %%", 64, 0,
                                              f::Resets(100.f, locked));
                n_pct.value = pct;
                n_pct.active = ew.active;
                if (ew.released && !d.measuring) {
                    send_w2c(6, double(kModKinds[mi]), 1.0, double(pct * 0.01f));
                    n_pct.pending_until = ImGui::GetTime() + 1.0;
                }
            }
        }
    }

    const auto cut_att = editor_wave2_cut_attach();
    const bool has_att = cut_att && cut_att->attach_mask != 0;
    k::VGap(10);
    k::BeginRow(18, 8);
    k::Disclosure("Cut attach camera##cam-cut-att-disc", &d.cam_cut_attach_open);
    const char* ca_badge = has_att ? "Bound" : "Off";
    const float cabw = std::ceil(k::TextWidth(ca_badge, k::Role::Small));
    k::Spring(cabw);
    k::Text(ca_badge, t::text_dim, k::Role::Small, 18, cabw, k::Align::Right);
    k::EndRow();
    if (d.cam_cut_attach_open) {
        static constexpr const char* kRoles[5]{"Off", "Selected hero", "Victim", "Killer",
                                               "Hero slot"};
        static constexpr const char* kPts[3]{"Eyes", "Weapon", "Bone"};
        k::VGap(8);
        k::BeginRow(30, 10);
        k::Label("Role", 64);
        if (k::Dropdown("##cut-att-role", &d.cut_attach_role, kRoles, 5, 0, locked)) {
            CameraPose p{};
            p[0] = double(d.cut_attach_role);
            p[1] = double(d.cut_attach_point);
            p[2] = d.cut_attach_lock ? 1.0 : 0.0;
            d.send(EditorAction::SetCutAttach, 0.0, &p);
        }
        k::EndRow();
        if (d.cut_attach_role > 0) {
            k::VGap(8);
            k::BeginRow(30, 10);
            k::Label("Point", 64);
            if (k::Dropdown("##cut-att-pt", &d.cut_attach_point, kPts, 3, 0, locked)) {
                CameraPose p{};
                p[0] = double(d.cut_attach_role);
                p[1] = double(d.cut_attach_point);
                p[2] = d.cut_attach_lock ? 1.0 : 0.0;
                d.send(EditorAction::SetCutAttach, 0.0, &p);
            }
            k::EndRow();
            k::VGap(6);
            k::BeginRow(18, 8);
            if (k::Checkbox("Lock vertical aim##cut-att-lock", &d.cut_attach_lock, locked)) {
                CameraPose p{};
                p[0] = double(d.cut_attach_role);
                p[1] = double(d.cut_attach_point);
                p[2] = d.cut_attach_lock ? 1.0 : 0.0;
                d.send(EditorAction::SetCutAttach, 0.0, &p);
            }
            k::ItemTooltip("Evaluates this role-bound attach camera in world space before blended multi-cam cuts.");
            k::EndRow();
        }
    }
}

// Effects drawer, Citadel DOF: the rack-focus target right under Focus distance.
void draw_focus_target(RailDesignState& d) {
    cinema::Settings c{};
    editor_cinema_config(c);
    k::VGap(10);
    auto list = cinema_targets("Manual", c.focus_uid);
    int index = list.index;
    k::BeginRow(30, 10);
    k::Label("Focus target", 90);
    if (k::Dropdown("##dof-focus-target", &index, list.items.data(), int(list.items.size()))) {
        auto next = c;
        next.focus_uid = list.uids[std::size_t(index)];
        send_focus(d, next);
    }
    k::EndRow();
    if (list.index <= 0)
        return;
    k::VGap(10);
    cinema::Anchor anchor = c.focus_anchor;
    if (anchor_pills("focus-anchor", c.focus_anchor, anchor)) {
        auto next = c;
        next.focus_anchor = anchor;
        send_focus(d, next);
    }
    k::VGap(10);
    cinema_slider(d, "Focus offset###dof-focus-offset", c.focus_offset,
                  -float(cinema::kFocusOffsetLimit), float(cinema::kFocusOffsetLimit), "%+.0f in",
                  0, [&](double v) {
                      auto next = c;
                      next.focus_offset = v;
                      return send_focus(d, next);
                  });
    k::VGap(10);
    cinema_slider(d, "Pull smoothing###dof-focus-smoothing", c.focus_smoothing, 0, 2, "%.2f s", 0,
                  [&](double v) {
                      auto next = c;
                      next.focus_smoothing = std::clamp(v, 0.0, cinema::kSmoothingMax);
                      return send_focus(d, next);
                  });
}

// The shadow-map budget readout: "Shadows: N / 32 maps", amber from 24 maps,
// coral past 32, with the per-type breakdown in its tooltip. Nothing (and an
// empty rect) without a placed light.
void shadow_budget_line(const SceneSandboxConfig& scene, unsigned scene_count, ImVec4& rect) {
    rect = ImVec4();
    const ss::ShadowBudget budget = ss::scene_shadow_budget(scene.items.data(), scene_count);
    if (!budget.lights)
        return;
    constexpr ImVec4 kAmber(0.949f, 0.639f, 0.227f, 1.0f), kCoral(0.941f, 0.439f, 0.353f, 1.0f);
    const ImVec4 color = budget.total > ss::kShadowBudgetMaps   ? kCoral
                         : budget.total >= ss::kShadowBudgetWarm ? kAmber
                                                                 : t::text_muted;
    char line[48];
    std::snprintf(line, sizeof(line), "Shadows: %u / %u maps", budget.total,
                  unsigned(ss::kShadowBudgetMaps));
    k::Text(line, color, k::Role::Body, 18.0f);
    rect = last_item_rect();
    char tip[320];
    std::snprintf(tip, sizeof(tip),
                  "Shadow maps the engine renders each frame (budget %u).\n"
                  "Spot: %u  \xC2\xB7  Barn: %u  \xC2\xB7  Omni: %u  \xC2\xB7  Directional: %u\n"
                  "%u of %u lights cast shadows.%s",
                  unsigned(ss::kShadowBudgetMaps), budget.spot, budget.barn, budget.omni,
                  budget.directional, budget.shadowed, budget.lights,
                  budget.total > ss::kShadowBudgetMaps
                      ? "\nOver budget: turn off Cast shadows on lights that do not need them."
                  : budget.total >= ss::kShadowBudgetWarm ? "\nNearing the budget."
                                                         : "");
    k::ItemTooltip(tip);
}

// Look > Post-FX (Stage, two columns) and Replay's Post-processing section (one
// column): one definition, the same EditorActions and the same published block.
// An effect that is off is a single 18 px row (checkbox and a dim "Off");
// turning it on reveals at most two sliders indented under it, with anything
// secondary behind one closed disclosure. Lens warp is a three-way tab.
constexpr float kPostFxIndent = 17.0f, kPostFxLabel = 84.0f, kPostFxGap = 8.0f;

// "LUT · Halation" for the closed Replay section, "Off" when nothing is on.
std::string post_fx_summary(const post_fx::Settings& p) {
    std::string out;
    auto add = [&](bool on, const char* name) {
        if (!on)
            return;
        if (!out.empty())
            out += " \xC2\xB7 ";
        out += name;
    };
    add(p.on(post_fx::kToggleLut), "LUT");
    add(p.on(post_fx::kToggleHalation), "Halation");
    const auto w2p_ptr = editor_wave2_post_fx();
    add(w2p_ptr && w2p_ptr->god_rays(), "God rays");
    add(p.on(post_fx::kToggleFlare), "Flare");
    add(p.warp == post_fx::kWarpFisheye, "Fisheye");
    add(p.warp == post_fx::kWarpPanini, "Panini");
    add(p.on(post_fx::kToggleGrain), "Grain");
    add(p.on(post_fx::kToggleVignette), "Vignette");
    return out.empty() ? std::string("Off") : out;
}

void draw_post_fx(RailDesignState& d, const EditorSnapshot& s, bool two_columns, bool locked) {
    post_fx::Settings p;
    const bool published = post_fx_runtime::panel_settings(p);
    f::Greyed off(!published || locked || s.playing);
    auto toggle = [&](const char* label, unsigned index, const char* tip) {
        const bool on = p.on(post_fx::Toggle(index));
        bool value = on;
        k::BeginRow(18, 8);
        const bool changed = k::Checkbox(label, &value);
        if (tip)
            k::ItemTooltip(tip);
        if (!on) {
            const float w = std::ceil(k::TextWidth("Off"));
            k::Spring(w);
            k::Text("Off", t::text_dim, k::Role::Body, 18, w);
        }
        k::EndRow();
        if (changed) {
            CameraPose pose{};
            pose[0] = value ? 1.0 : 0.0;
            d.send(EditorAction::SetPostFxToggle, double(index), &pose);
        }
        return on;
    };
    auto slider = [&](const char* label, unsigned param, const char* fmt, const char* tip) {
        k::VGap(kPostFxGap);
        auto& n = d.number(label, p.values[param]);
        float value = float(n.value);
        const post_fx::Range r = post_fx::kRanges[param];
        const auto e = f::SliderLine(label, &value, r.low, r.high, fmt, kPostFxLabel,
                                     kPostFxIndent, f::Resets(post_fx::kDefaults[param]));
        if (tip)
            k::ItemTooltip(tip);
        n.value = value;
        n.active = e.active;
        if (e.released) {
            CameraPose pose{};
            pose[0] = std::clamp(double(value), double(r.low), double(r.high));
            if (d.send(EditorAction::SetPostFxScalar, double(param), &pose))
                n.pending_until = ImGui::GetTime() + 1.0;
        }
    };
    auto more = [&](const char* label, bool* open) {
        k::VGap(kPostFxGap);
        k::BeginRow(18, 0);
        k::HGap(kPostFxIndent);
        k::Disclosure(label, open);
        k::EndRow();
        return *open;
    };

    // ---- Color & film ----
    if (two_columns)
        k::BeginColumns(30);
    k::SectionTitle("Color & film",
                    "Graded into the Color video and screenshots. Clean plates, Players, "
                    "Effects, Depth and the Sky layer stay ungraded.",
                    "Color & stills");
    k::VGap(15);
    if (toggle("Color LUT##pfx-lut", post_fx::kToggleLut,
               "A 3D colour look-up table: a built-in print look or your own .cube file.")) {
        k::VGap(kPostFxGap);
        char custom[72];
        std::snprintf(custom, sizeof(custom), "%s",
                      p.lut_file[0] ? p.lut_file : post_fx::preset_label(post_fx::kPresetCustom));
        const char* items[post_fx::kPresetSlots]{
            post_fx::preset_label(0), post_fx::preset_label(1), post_fx::preset_label(2),
            post_fx::preset_label(3), post_fx::preset_label(4), custom};
        int preset = int((std::min)(p.preset, post_fx::kPresetSlots - 1));
        const float browse_w = std::ceil(k::TextWidth("Load .cube...") + 26.0f);
        k::BeginRow(30, 8);
        k::HGap(kPostFxIndent);
        if (k::Dropdown("##pfx-lut-preset", &preset, items, int(post_fx::kPresetSlots),
                        (std::max)(80.0f, k::Avail() - browse_w - 8))) {
            // Always send SetPostFxLutPreset so Python can restore an already-imported
            // custom LUT (whose filename is stripped from wire when another preset is active)
            // or open the picker if none has been imported yet.
            d.send(EditorAction::SetPostFxLutPreset, double(preset));
        }
        if (k::Button("Load .cube...##pfx-lut-browse", browse_w))
            d.send(EditorAction::BrowsePostFxLut);
        k::ItemTooltip("Copy a 3D .cube LUT (17, 33 or 65 points) into Dolly's LUT folder and use it.");
        k::EndRow();
        char error[96];
        if (post_fx_runtime::lut_error(error, sizeof(error))) {
            k::VGap(6);
            k::BeginRow(18, 0);
            k::HGap(kPostFxIndent);
            k::Text(error, t::text_dim, k::Role::Small, 18, k::Avail());
            k::EndRow();
        }
        slider("Intensity###pfx-lut-intensity", post_fx::kLutIntensity, "%.2f",
               "Blend between the original picture (0) and the full LUT (1).");
    }
    k::VGap(kPostFxGap);
    if (toggle("Film halation##pfx-halation", post_fx::kToggleHalation,
               "A warm red glow scattered back around bright highlights, as on motion-picture film.")) {
        slider("Amount###pfx-hal-amount", post_fx::kHalationAmount, "%.2f", nullptr);
        slider("Spread###pfx-hal-spread", post_fx::kHalationSpread, "%.2fx", nullptr);
        if (more("Threshold & tint##pfx-hal-more", &d.post_fx_halation_more)) {
            slider("Threshold###pfx-hal-threshold", post_fx::kHalationThreshold, "%.2f",
                   "How bright a highlight must be to glow.");
            slider("Tint###pfx-hal-tint", post_fx::kHalationTint, "%.2f", "Red (0) to amber (1).");
        }
    }
    // L3-16: Depth-Occluded Crepuscular God Rays (placed in Color & film column to balance two-column layout).
    {
        const auto w2p_ptr = editor_wave2_post_fx();
        const wave2::PostFxExt w2p = w2p_ptr ? *w2p_ptr : wave2::PostFxExt{};
        auto send_w2p = [&](int op, double v0, double v1 = 0.0, double v2 = 0.0, double v3 = 0.0) {
            CameraPose p{};
            p[0] = double(op);
            p[1] = v0;
            p[2] = v1;
            p[3] = v2;
            p[4] = v3;
            d.send(EditorAction::SetWave2PostFx, double(op), &p);
        };
        k::VGap(kPostFxGap);
        k::BeginRow(18, 8);
        bool rays = w2p.god_rays();
        if (k::Checkbox("God rays##pfx-god-rays", &rays, locked))
            send_w2p(0, rays ? 1.0 : 0.0);
        k::ItemTooltip("Depth-occluded radial crepuscular light shafts (works in live preview and fixed-step export).");
        if (!rays) {
            const float w = std::ceil(k::TextWidth("Off"));
            k::Spring(w);
            k::Text("Off", t::text_dim, k::Role::Body, 18, w);
        }
        k::EndRow();
        if (rays) {
            k::VGap(kPostFxGap);
            auto& n_int = d.number("Intensity###pfx-gr-int", w2p.god_rays_intensity);
            float inten = float(n_int.value);
            const auto ei = f::SliderLine("Intensity###pfx-gr-int", &inten, 0.f, 2.f, "%.2f",
                                          kPostFxLabel, kPostFxIndent, f::Resets(0.55f, locked));
            n_int.value = inten;
            n_int.active = ei.active;
            if (ei.released && !d.measuring) {
                send_w2p(1, double(inten), double(w2p.god_rays_decay), double(w2p.god_rays_tint));
                n_int.pending_until = ImGui::GetTime() + 1.0;
            }
            k::VGap(kPostFxGap);
            auto& n_dec = d.number("Decay###pfx-gr-dec", w2p.god_rays_decay);
            float dec = float(n_dec.value);
            const auto ed = f::SliderLine("Decay###pfx-gr-dec", &dec, 0.70f, 0.99f, "%.2f",
                                          kPostFxLabel, kPostFxIndent, f::Resets(0.94f, locked));
            n_dec.value = dec;
            n_dec.active = ed.active;
            if (ed.released && !d.measuring) {
                send_w2p(1, double(w2p.god_rays_intensity), double(dec), double(w2p.god_rays_tint));
                n_dec.pending_until = ImGui::GetTime() + 1.0;
            }
            k::VGap(kPostFxGap);
            auto& n_tint = d.number("Warmth###pfx-gr-tint", w2p.god_rays_tint);
            float tint = float(n_tint.value);
            const auto et = f::SliderLine("Warmth###pfx-gr-tint", &tint, 0.f, 1.f, "%.2f",
                                          kPostFxLabel, kPostFxIndent, f::Resets(0.35f, locked));
            n_tint.value = tint;
            n_tint.active = et.active;
            if (et.released && !d.measuring) {
                send_w2p(1, double(w2p.god_rays_intensity), double(w2p.god_rays_decay), double(tint));
                n_tint.pending_until = ImGui::GetTime() + 1.0;
            }
        }
    }
    // Classic Rail compact inline Shader Curves summary (no floating popup).
    // Unified Studio gives Shader Curves its own dedicated 2-column Look > Shaders sub-tab.
    if (!two_columns) {
        const auto sc = editor_wave2_shader_curves();
        const unsigned sc_count =
            sc ? (std::min)(unsigned(sc->count), unsigned(wave2::kMaxShaderCurves)) : 0u;
        char sc_badge[32];
        if (sc_count > 0)
            std::snprintf(sc_badge, sizeof(sc_badge), "%u pinned", sc_count);
        else
            std::snprintf(sc_badge, sizeof(sc_badge), "Off");
        k::VGap(kPostFxGap + 2);
        k::BeginRow(18, 8);
        k::Disclosure("Shader curves##pfx-shc-disc", &d.shader_curves_open);
        const float scw = std::ceil(k::TextWidth(sc_badge, k::Role::Small));
        k::Spring(scw);
        k::Text(sc_badge, t::text_dim, k::Role::Small, 18, scw, k::Align::Right);
        k::EndRow();
        if (d.shader_curves_open) {
            const double cur_t = double(s.playhead);
            if (sc_count == 0) {
                k::VGap(6);
                k::Notice("Load ReShade to browse and pin shader uniform curves.");
            }
            for (unsigned ci = 0; ci < sc_count; ++ci) {
                const auto& c = sc->curves[ci];
                float val = wave2::evaluate_shader_curve(c, cur_t);
                bool on_key = false;
                for (unsigned kidx = 0; kidx < c.key_count && kidx < wave2::kMaxShaderCurveKeys; ++kidx) {
                    if (std::fabs(double(c.key_times[kidx]) - cur_t) <= 0.05) {
                        on_key = true;
                        break;
                    }
                }
                const float lo = (val < -2.f) ? std::floor(val * 1.5f) : -2.f;
                const float hi = (val > 4.f) ? std::ceil(val * 2.0f) : 4.f;
                k::VGap(6);
                k::BeginColumns(6, (std::max)(40.0f, k::Avail() - 36.0f));
                char sid[64];
                std::snprintf(sid, sizeof(sid), "%.16s###shc-rail-val-%u",
                              c.uniform_name[0] ? c.uniform_name : "Uniform", ci);
                auto& n_sh = d.number(sid, double(val));
                float sval = float(n_sh.value);
                f::SliderOpts sopt;
                sopt.disabled = locked;
                const auto ev = f::SliderLine(sid, &sval, lo, hi, "%.2f", 84, 0, sopt);
                n_sh.value = sval;
                n_sh.active = ev.active;
                if (ev.released && !d.measuring) {
                    CameraPose kp{};
                    if (c.key_count > 0) {
                        kp[0] = 1.0;
                        kp[1] = cur_t;
                        kp[2] = double(sval);
                    } else {
                        kp[0] = 5.0;
                        kp[1] = double(sval);
                    }
                    d.send(EditorAction::SetShaderCurve, double(ci), &kp);
                    n_sh.pending_until = ImGui::GetTime() + 1.0;
                }
                k::NextColumn();
                const float sc_s = k::Scale();
                k::BeginRow(18, 4);
                {
                    const ImRect cell = k::Place(14, 18);
                    ImGui::SetCursorScreenPos(cell.Min);
                    char kid[32];
                    std::snprintf(kid, sizeof(kid), "##shc-rail-key-%u", ci);
                    const ImGuiID gid = ImGui::GetID(kid);
                    ImGui::ItemAdd(cell, gid);
                    bool hov = false, held = false;
                    const bool pressed = !d.measuring && ImGui::ButtonBehavior(cell, gid, &hov, &held);
                    auto* dl = ImGui::GetWindowDrawList();
                    const ImVec2 cc((cell.Min.x + cell.Max.x) * 0.5f, (cell.Min.y + cell.Max.y) * 0.5f);
                    const float r = (hov ? 6.5f : 6.0f) * sc_s;
                    const ImVec2 pts[4]{ImVec2(cc.x, cc.y - r), ImVec2(cc.x + r, cc.y),
                                        ImVec2(cc.x, cc.y + r), ImVec2(cc.x - r, cc.y)};
                    if (on_key)
                        dl->AddConvexPolyFilled(pts, 4, t::U32(t::key_gold));
                    else
                        dl->AddPolyline(pts, 4, t::U32(hov ? t::text_muted : t::text_dim),
                                        ImDrawFlags_Closed, 1.2f * sc_s);
                    if (hov) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip(on_key ? "Remove key at current playhead."
                                              : "Add key at current playhead.");
                    }
                    if (pressed) {
                        CameraPose kp{};
                        kp[0] = on_key ? 3.0 : 1.0;
                        kp[1] = cur_t;
                        kp[2] = double(val);
                        d.send(EditorAction::SetShaderCurve, double(ci), &kp);
                    }
                }
                {
                    const ImRect xcell = k::Place(14, 18);
                    ImGui::SetCursorScreenPos(xcell.Min);
                    char xid[32];
                    std::snprintf(xid, sizeof(xid), "##shc-rail-del-%u", ci);
                    const ImGuiID xgid = ImGui::GetID(xid);
                    ImGui::ItemAdd(xcell, xgid);
                    bool xhov = false, xheld = false;
                    const bool xpressed = !d.measuring && ImGui::ButtonBehavior(xcell, xgid, &xhov, &xheld);
                    auto* dl = ImGui::GetWindowDrawList();
                    const ImVec2 xc((xcell.Min.x + xcell.Max.x) * 0.5f, (xcell.Min.y + xcell.Max.y) * 0.5f);
                    const float xr = 3.5f * sc_s;
                    const ImU32 xcol = t::U32(xhov ? t::text_primary : t::text_dim);
                    dl->AddLine(ImVec2(xc.x - xr, xc.y - xr), ImVec2(xc.x + xr, xc.y + xr), xcol, 1.3f * sc_s);
                    dl->AddLine(ImVec2(xc.x + xr, xc.y - xr), ImVec2(xc.x - xr, xc.y + xr), xcol, 1.3f * sc_s);
                    if (xhov) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip("Unpin this ReShade uniform.");
                    }
                    if (xpressed) {
                        CameraPose kp{};
                        kp[0] = 2.0;
                        d.send(EditorAction::SetShaderCurve, double(ci), &kp);
                    }
                }
                k::EndRow();
                k::EndColumns();
            }
        }
    }

    // ---- Lens & grain ----
    if (two_columns)
        k::NextColumn();
    else {
        k::VGap(15);
        k::Divider();
        k::VGap(15);
    }
    k::SectionTitle("Lens & grain",
                    "Drawn on the Color take and the live view; skipped on clean plates, "
                    "Players, Effects, Depth and the Sky layer.",
                    "Skipped on plates");
    k::VGap(15);
    if (toggle("Anamorphic flare##pfx-flare", post_fx::kToggleFlare,
               "Horizontal streaks from the brightest lights, with optional lens dirt.")) {
        slider("Intensity###pfx-flare-intensity", post_fx::kFlareIntensity, "%.2f", nullptr);
        slider("Streak length###pfx-flare-length", post_fx::kFlareLength, "%.2fx", nullptr);
        if (more("Threshold, tint & dirt##pfx-flare-more", &d.post_fx_flare_more)) {
            slider("Threshold###pfx-flare-threshold", post_fx::kFlareThreshold, "%.2f",
                   "Only light brighter than this streaks.");
            slider("Tint###pfx-flare-tint", post_fx::kFlareTint, "%.2f", "Cyan (0) to gold (1).");
            slider("Lens dirt###pfx-dirt", post_fx::kDirtAmount, "%.2f",
                   "Dust on the glass, lit only near bright light. 0 is off.");
        }
    }
    k::VGap(kPostFxGap);
    {
        static const char* const modes[post_fx::kWarpModeCount]{"Off##pfx-warp", "Fisheye##pfx-warp",
                                                                "Panini##pfx-warp"};
        k::BeginRow(30, 4);
        k::Text("Lens warp", t::text_primary, k::Role::Body, 18, kPostFxLabel);
        k::ItemTooltip("Fisheye bends lines around the centre (the skate / frag-edit look). Panini "
                       "keeps verticals straight for ultra-wide shots. Kara's guides stay "
                       "rectilinear.");
        const float w = (k::Avail() - 2 * 4) / 3;
        for (std::uint32_t mode = 0; mode < post_fx::kWarpModeCount; ++mode)
            if (k::Tab(modes[mode], p.warp == mode, w) && p.warp != mode)
                d.send(EditorAction::SetPostFxWarpMode, double(mode));
        k::EndRow();
    }
    if (p.warp != post_fx::kWarpOff) {
        slider("Strength###pfx-warp-strength", post_fx::kWarpStrength, "%.2f",
               p.warp == post_fx::kWarpPanini ? "Panini distance: 0 is rectilinear, 1 is full Panini."
                                              : "0 is rectilinear, 1 is a full equidistant fisheye.");
        k::VGap(kPostFxGap);
        k::BeginRow(18, 0);
        k::HGap(kPostFxIndent);
        bool zoom = p.on(post_fx::kToggleWarpAutoZoom);
        if (k::Checkbox("Auto-zoom to hide edges##pfx-warp-zoom", &zoom)) {
            CameraPose pose{};
            pose[0] = zoom ? 1.0 : 0.0;
            d.send(EditorAction::SetPostFxToggle, double(post_fx::kToggleWarpAutoZoom), &pose);
        }
        k::ItemTooltip("Zoom in just enough that no stretched edge pixel shows.");
        k::EndRow();
        if (s.video_layer_world || s.video_layer_players || s.video_layer_effects ||
            s.video_layer_sky || s.video_depth) {
            k::VGap(kPostFxGap);
            k::Notice("Warp disabled while extra capture layers are on.");
        }
    }
    k::VGap(kPostFxGap);
    if (toggle("Film grain##pfx-grain", post_fx::kToggleGrain,
               "Organic two-octave grain, strongest in the midtones. The same on every render "
               "of a shot.")) {
        slider("Amount###pfx-grain-amount", post_fx::kGrainAmount, "%.2f", nullptr);
        slider("Grain size###pfx-grain-size", post_fx::kGrainSize, "%.2fx", nullptr);
    }
    k::VGap(kPostFxGap);
    if (toggle("Vignette##pfx-vignette", post_fx::kToggleVignette,
               "Darkens the corners, corrected for the frame's aspect.")) {
        slider("Amount###pfx-vig-amount", post_fx::kVignetteAmount, "%.2f", nullptr);
        slider("Softness###pfx-vig-softness", post_fx::kVignetteSoftness, "%.2f", nullptr);
    }
    const auto w2p_reset = editor_wave2_post_fx();
    if (p.any_active() || (w2p_reset && w2p_reset->god_rays())) {
        k::VGap(kPostFxGap);
        k::BeginRow(30, 0);
        const float w = std::ceil(k::TextWidth("Reset Post-FX") + 22.0f);
        k::Spring(w);
        if (k::Button("Reset Post-FX##pfx-reset", w, k::Btn::Quiet))
            d.send(EditorAction::ResetPostFx);
        k::ItemTooltip("Turn every Post-FX effect off and restore the default settings.");
        k::EndRow();
    }
    if (two_columns)
        k::EndColumns();
}

// Pack up to 30 ASCII bytes of a ReShade uniform name across pose[1..6] (5 bytes per double,
// exact inside IEEE-754's 53-bit integer mantissa) for SetShaderCurve op 4 (pin named uniform).
void pack_shader_uniform_name(const char* name, CameraPose& kp) noexcept {
    kp[0] = 4.0;
    for (int slot = 0; slot < 6; ++slot) {
        std::uint64_t chunk = 0;
        for (int b = 0; b < 5; ++b) {
            const int idx = slot * 5 + b;
            unsigned char ch = 0;
            if (name) {
                // Stop scanning once NUL is reached so tail bytes stay zero.
                bool ended = false;
                for (int k = 0; k <= idx; ++k) {
                    if (name[k] == '\0') {
                        ended = true;
                        break;
                    }
                }
                if (!ended)
                    ch = static_cast<unsigned char>(name[idx]);
            }
            chunk |= (std::uint64_t(ch) << (b * 8));
        }
        kp[1 + slot] = double(chunk);
    }
}

// Unified Studio Look > Shaders (sub-tab 3): Kara-native 2-column ReShade catalog and flat
// SliderLine keyframable curves directly on the glass drawer (zero pop-out windows or sub-cards).
void draw_shader_curves_page(RailDesignState& d, const EditorSnapshot& s, bool locked) {
    const auto sc = editor_wave2_shader_curves();
    const unsigned sc_count =
        sc ? (std::min)(unsigned(sc->count), unsigned(wave2::kMaxShaderCurves)) : 0u;
    const auto catalog = reshade_uniform_catalog();
    const float scale = k::Scale();

    std::vector<ReShadeUniformInfo> rows = catalog;
    const bool using_fallback = rows.empty();
    if (using_fallback) {
        static constexpr struct {
            const char* u;
            const char* e;
            float v;
        } kFallback[3]{{"Exposure", "ColorGrading.fx", 0.50f},
                       {"BloomIntensity", "qUINT_bloom.fx", 0.35f},
                       {"DOF_Blur", "CinematicDOF.fx", 0.25f}};
        for (const auto& fb : kFallback) {
            ReShadeUniformInfo ri{};
            std::snprintf(ri.uniform_name, sizeof(ri.uniform_name), "%s", fb.u);
            std::snprintf(ri.effect_name, sizeof(ri.effect_name), "%s", fb.e);
            ri.current_value = fb.v;
            ri.components = 1;
            rows.push_back(ri);
        }
    }

    auto find_pinned_index = [&](const char* uname) -> int {
        if (!sc || !uname || !uname[0])
            return -1;
        for (unsigned i = 0; i < sc_count; ++i) {
            if (std::strcmp(sc->curves[i].uniform_name, uname) == 0)
                return int(i);
        }
        return -1;
    };

    k::BeginColumns(30);

    // ---- Left column: Kara-native searchable ReShade uniform list (flat, borderless rows) ----
    char cat_badge[32];
    if (using_fallback)
        std::snprintf(cat_badge, sizeof(cat_badge), "Presets");
    else
        std::snprintf(cat_badge, sizeof(cat_badge), "%u active", unsigned(rows.size()));
    k::SectionTitle("ReShade uniforms",
                    "Float uniforms from your active ReShade effects. Check a row to pin it on the right.",
                    cat_badge);
    k::VGap(12);
    {
        const float avail = k::Avail();
        const ImRect sbox = k::Place(avail, 28);
        ImGui::SetCursorScreenPos(sbox.Min);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, t::bg_field);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, t::bg_field);
        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f * scale, 6.0f * scale));
        ImGui::SetNextItemWidth(avail * scale);
        ImGui::InputTextWithHint("##shc-inline-search", "Search uniforms or .fx shaders...",
                                 d.shader_curve_search, sizeof(d.shader_curve_search));
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(4);
    }
    k::VGap(8);
    {
        static constexpr const char* kCatLabels[4]{"All##shc-cat-0", "Color##shc-cat-1",
                                                   "Bloom##shc-cat-2", "DOF##shc-cat-3"};
        k::BeginRow(26, 4);
        const float w = (k::Avail() - 12.0f) * 0.25f;
        for (int ci = 0; ci < 4; ++ci) {
            if (k::Tab(kCatLabels[ci], d.shader_curve_cat == ci, w))
                d.shader_curve_cat = ci;
        }
        k::EndRow();
    }
    k::VGap(8);
    {
        auto icontains = [](const char* hay, const char* needle) {
            if (!needle || !needle[0])
                return true;
            for (const char* p = hay; *p; ++p) {
                const char *a = p, *b = needle;
                while (*a && *b &&
                       std::tolower(unsigned char(*a)) == std::tolower(unsigned char(*b))) {
                    ++a;
                    ++b;
                }
                if (!*b)
                    return true;
            }
            return false;
        };
        auto matches_filter = [&](const char* uname, const char* ename) {
            if (d.shader_curve_cat == 1 && !icontains(ename, "color") && !icontains(ename, "tint") &&
                !icontains(ename, "hdr") && !icontains(uname, "exp"))
                return false;
            if (d.shader_curve_cat == 2 && !icontains(ename, "bloom") && !icontains(uname, "bloom"))
                return false;
            if (d.shader_curve_cat == 3 && !icontains(ename, "dof") && !icontains(uname, "focal") &&
                !icontains(uname, "aperture") && !icontains(uname, "blur"))
                return false;
            if (d.shader_curve_search[0] &&
                !icontains(uname, d.shader_curve_search) && !icontains(ename, d.shader_curve_search))
                return false;
            return true;
        };

        const float list_w = k::Avail();
        const ImRect box = k::Place(list_w, 156);
        ImGui::SetCursorScreenPos(box.Min);
        if (ImGui::BeginChild("##shc-inline-catalog",
                              ImVec2(list_w * scale, 156.0f * scale),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
            const float row_w = (std::max)(80.0f * scale, ImGui::GetContentRegionAvail().x - 4.0f * scale);
            const float row_h = 26.0f * scale;
            int shown = 0;
            for (std::size_t ri = 0; ri < rows.size(); ++ri) {
                const auto& u = rows[ri];
                if (!matches_filter(u.uniform_name, u.effect_name))
                    continue;
                ++shown;
                const int pinned_idx = find_pinned_index(u.uniform_name);
                const bool is_pinned = pinned_idx >= 0;
                const bool is_full = !is_pinned && sc_count >= wave2::kMaxShaderCurves;
                const ImVec2 rpos = ImGui::GetCursorScreenPos();
                const ImRect rr(rpos, ImVec2(rpos.x + row_w, rpos.y + row_h));
                char row_id[48];
                std::snprintf(row_id, sizeof(row_id), "##shc-cat-row-%zu", ri);
                const ImGuiID rid = ImGui::GetID(row_id);
                ImGui::ItemSize(rr.GetSize());
                bool hov = false, held = false;
                bool clicked = false;
                if (ImGui::ItemAdd(rr, rid))
                    clicked = !d.measuring && !locked && !is_full &&
                              ImGui::ButtonBehavior(rr, rid, &hov, &held);
                auto* dl = ImGui::GetWindowDrawList();
                if (hov && !is_full) {
                    dl->AddRectFilled(rr.Min, rr.Max, t::U32(t::list_hover), 4.0f * scale);
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                }

                // Kara-native 14 px checkbox on the left of every uniform row.
                const float cb_sz = 14.0f * scale;
                const float cb_x = rr.Min.x + 2.0f * scale;
                const float cb_y = (rr.Min.y + rr.Max.y - cb_sz) * 0.5f;
                const ImVec2 cba(cb_x, cb_y), cbb(cb_x + cb_sz, cb_y + cb_sz);
                if (is_pinned) {
                    dl->AddRectFilled(cba, cbb, t::U32(t::button_default), 4.0f * scale);
                    dl->AddRect(cba, cbb, t::U32(t::check_on_rim), 4.0f * scale);
                    dl->AddLine(ImVec2(cba.x + 3.2f * scale, cba.y + 7.2f * scale),
                                ImVec2(cba.x + 5.8f * scale, cba.y + 10.0f * scale),
                                t::U32(t::text_primary), 1.6f * scale);
                    dl->AddLine(ImVec2(cba.x + 5.8f * scale, cba.y + 10.0f * scale),
                                ImVec2(cba.x + 10.8f * scale, cba.y + 4.0f * scale),
                                t::U32(t::text_primary), 1.6f * scale);
                } else {
                    dl->AddRectFilled(cba, cbb, t::U32(t::bg_field_soft), 4.0f * scale);
                    dl->AddRect(cba, cbb, t::U32(hov ? t::text_muted : t::check_rim),
                                4.0f * scale);
                }

                const float text_y = rr.Min.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
                k::PaintText(dl, is_pinned ? k::Role::BodyMedium : k::Role::Body,
                             u.uniform_name, ImVec2(cbb.x + 9.0f * scale, text_y), 18.0f,
                             t::U32(is_pinned || hov ? t::text_primary
                                                     : (is_full ? t::text_dim : t::text_muted)));

                char meta_txt[64];
                std::snprintf(meta_txt, sizeof(meta_txt), "%s \xC2\xB7 %.2f",
                              u.effect_name[0] ? u.effect_name : "ReShade", double(u.current_value));
                const float meta_w = k::TextWidth(meta_txt, k::Role::Small) * scale;
                const float meta_x = rr.Max.x - meta_w - 6.0f * scale;
                if (meta_x > cbb.x + 115.0f * scale) {
                    k::PaintText(dl, k::Role::Small, meta_txt, ImVec2(meta_x, text_y + 1.0f * scale),
                                 16.0f, t::U32(t::text_dim));
                }

                if (hov) {
                    if (is_full)
                        k::ShowTooltip("Up to 8 uniforms can be pinned at once. Uncheck one first.");
                    else if (is_pinned)
                        k::ShowTooltip("Pinned on the right. Click to unpin.");
                    else
                        k::ShowTooltip("Pin this ReShade uniform to adjust and keyframe it.");
                }
                if (clicked) {
                    if (is_pinned) {
                        CameraPose kp{};
                        kp[0] = 2.0;
                        d.send(EditorAction::SetShaderCurve, double(pinned_idx), &kp);
                    } else {
                        CameraPose kp{};
                        pack_shader_uniform_name(u.uniform_name, kp);
                        d.send(EditorAction::SetShaderCurve, double(u.current_value), &kp);
                    }
                }
            }
            if (shown == 0) {
                ImGui::Dummy(ImVec2(1, 8 * scale));
                ImGui::TextColored(t::text_dim, "No ReShade uniforms match this filter.");
            }
        }
        ImGui::EndChild();
    }

    // ---- Right column: flat Kara SliderLine rows directly on the glass drawer ----
    k::NextColumn();
    const double cur_t = double(s.playhead);
    char pin_badge[48];
    std::snprintf(pin_badge, sizeof(pin_badge), "At %.2f s \xC2\xB7 %u / %u",
                  cur_t, sc_count, unsigned(wave2::kMaxShaderCurves));
    k::SectionTitle("Pinned curves",
                    "Drag a slider to adjust. Click the diamond to add or remove a key at the current playhead.",
                    pin_badge);
    k::VGap(14);

    bool any_prev = false, any_next = false;
    double global_prev_t = 0.0, global_next_t = 0.0;
    unsigned total_keys = 0;

    if (sc_count == 0) {
        k::Notice("Check any ReShade uniform on the left to pin and keyframe it across your shot.");
    } else {
        for (unsigned ci = 0; ci < sc_count; ++ci) {
            const auto& c = sc->curves[ci];
            const float eval_val = wave2::evaluate_shader_curve(c, cur_t);
            const unsigned kc = (std::min)(unsigned(c.key_count), unsigned(wave2::kMaxShaderCurveKeys));
            total_keys += kc;

            bool on_key = false;
            for (unsigned kidx = 0; kidx < kc; ++kidx) {
                const double kt = double(c.key_times[kidx]);
                if (std::fabs(kt - cur_t) <= 0.05) {
                    on_key = true;
                } else if (kt < cur_t - 0.05) {
                    if (!any_prev || kt > global_prev_t) {
                        any_prev = true;
                        global_prev_t = kt;
                    }
                } else if (kt > cur_t + 0.05) {
                    if (!any_next || kt < global_next_t) {
                        any_next = true;
                        global_next_t = kt;
                    }
                }
            }

            // Adaptive slider bounds so large uniforms (e.g. FocalLength = 50.0) never clip.
            float lo = -2.0f, hi = 4.0f;
            float max_abs = std::fabs(eval_val);
            for (unsigned kidx = 0; kidx < kc; ++kidx)
                max_abs = (std::max)(max_abs, std::fabs(c.key_values[kidx]));
            if (max_abs > 4.0f) {
                lo = (eval_val < 0.0f) ? -std::ceil(max_abs * 1.5f) : 0.0f;
                hi = std::ceil(max_abs * 2.0f);
            } else if (eval_val < -2.0f) {
                lo = std::floor(eval_val * 1.5f);
            }

            if (ci > 0)
                k::VGap(12);

            char nid[32];
            std::snprintf(nid, sizeof(nid), "##shc-num-%u", ci);
            auto& num = d.number(nid, double(eval_val));
            float fval = float(num.value);

            k::BeginColumns(6, (std::max)(80.0f, k::Avail() - 38.0f));
            char sid[64];
            std::snprintf(sid, sizeof(sid), "%.16s###shc-sl-%u",
                          c.uniform_name[0] ? c.uniform_name : "Uniform", ci);
            const auto ev = f::SliderLine(sid, &fval, lo, hi, "%.2f", 104, 0);
            num.value = double(fval);
            num.active = ev.active;
            if (ev.released && !d.measuring && !locked) {
                CameraPose kp{};
                if (kc > 0) {
                    kp[0] = 1.0;
                    kp[1] = cur_t;
                    kp[2] = double(fval);
                } else {
                    kp[0] = 5.0;
                    kp[1] = double(fval);
                }
                if (d.send(EditorAction::SetShaderCurve, double(ci), &kp))
                    num.pending_until = ImGui::GetTime() + 1.0;
            }
            k::NextColumn();
            k::BeginRow(18, 6);
            // Playhead-aware 12 px Kara keyframe diamond (exact Constraints / Transform pattern).
            {
                const ImRect cell = k::Place(14, 18);
                ImGui::SetCursorScreenPos(cell.Min);
                char kid[32];
                std::snprintf(kid, sizeof(kid), "##shc-key-%u", ci);
                const ImGuiID gid = ImGui::GetID(kid);
                ImGui::ItemAdd(cell, gid);
                bool hov = false, held = false;
                const bool pressed = !d.measuring && !locked && ImGui::ButtonBehavior(cell, gid, &hov, &held);
                auto* dl = ImGui::GetWindowDrawList();
                const ImVec2 cc((cell.Min.x + cell.Max.x) * 0.5f, (cell.Min.y + cell.Max.y) * 0.5f);
                const float r = (hov ? 6.5f : 5.8f) * scale;
                const ImVec2 pts[4]{ImVec2(cc.x, cc.y - r), ImVec2(cc.x + r, cc.y),
                                    ImVec2(cc.x, cc.y + r), ImVec2(cc.x - r, cc.y)};
                if (on_key)
                    dl->AddConvexPolyFilled(pts, 4, t::U32(t::key_gold));
                else
                    dl->AddPolyline(pts, 4, t::U32(hov ? t::text_primary : t::text_dim),
                                    ImDrawFlags_Closed, 1.25f * scale);
                if (hov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    char ktip[160];
                    if (on_key)
                        std::snprintf(ktip, sizeof(ktip), "Keyed at %.2f s (%u total) — click to remove this key.",
                                      cur_t, kc);
                    else if (kc >= wave2::kMaxShaderCurveKeys)
                        std::snprintf(ktip, sizeof(ktip), "Max %u keys reached — jump to a key to edit or remove.",
                                      unsigned(wave2::kMaxShaderCurveKeys));
                    else if (kc > 0)
                        std::snprintf(ktip, sizeof(ktip), "%u key%s on curve — click to add a key at %.2f s.",
                                      kc, kc == 1 ? "" : "s", cur_t);
                    else
                        std::snprintf(ktip, sizeof(ktip), "Constant — click to add first key at %.2f s.", cur_t);
                    k::ShowTooltip(ktip);
                }
                if (pressed) {
                    if (on_key) {
                        CameraPose kp{};
                        kp[0] = 3.0;
                        kp[1] = cur_t;
                        d.send(EditorAction::SetShaderCurve, double(ci), &kp);
                    } else if (kc < wave2::kMaxShaderCurveKeys) {
                        CameraPose kp{};
                        kp[0] = 1.0;
                        kp[1] = cur_t;
                        kp[2] = double(fval);
                        d.send(EditorAction::SetShaderCurve, double(ci), &kp);
                    }
                }
            }
            // Quiet borderless vector x cross (exact Constraints unpin/remove pattern).
            {
                const ImRect xcell = k::Place(14, 18);
                ImGui::SetCursorScreenPos(xcell.Min);
                char xid[32];
                std::snprintf(xid, sizeof(xid), "##shc-del-%u", ci);
                const ImGuiID xgid = ImGui::GetID(xid);
                ImGui::ItemAdd(xcell, xgid);
                bool xhov = false, xheld = false;
                const bool xpressed = !d.measuring && !locked && ImGui::ButtonBehavior(xcell, xgid, &xhov, &xheld);
                auto* dl = ImGui::GetWindowDrawList();
                const ImVec2 xc((xcell.Min.x + xcell.Max.x) * 0.5f, (xcell.Min.y + xcell.Max.y) * 0.5f);
                const float xr = 3.5f * scale;
                const ImU32 xcol = t::U32(xhov ? t::text_primary : t::text_dim);
                dl->AddLine(ImVec2(xc.x - xr, xc.y - xr), ImVec2(xc.x + xr, xc.y + xr), xcol, 1.3f * scale);
                dl->AddLine(ImVec2(xc.x + xr, xc.y - xr), ImVec2(xc.x - xr, xc.y + xr), xcol, 1.3f * scale);
                if (xhov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    k::ShowTooltip("Unpin uniform.");
                }
                if (xpressed) {
                    CameraPose kp{};
                    kp[0] = 2.0;
                    d.send(EditorAction::SetShaderCurve, double(ci), &kp);
                }
            }
            k::EndRow();
            k::EndColumns();
        }

        // Calm Kara key navigation footer (only shown once at least one key exists).
        if (total_keys > 0) {
            k::VGap(16);
            k::Divider();
            k::VGap(12);
            k::BeginRow(28, 6);
            char ksum[48];
            std::snprintf(ksum, sizeof(ksum), "%u key%s on shot", total_keys, total_keys == 1 ? "" : "s");
            const float kw = std::ceil(k::TextWidth(ksum, k::Role::Small));
            k::Text(ksum, t::text_dim, k::Role::Small, 28, kw);
            const float bw_prev = std::ceil(k::TextWidth("Prev key") + 20.0f);
            const float bw_next = std::ceil(k::TextWidth("Next key") + 20.0f);
            k::Spring(bw_prev + bw_next + 6.0f);
            if (k::Button("Prev key##shc-prev-key", bw_prev, k::Btn::Quiet, locked || !any_prev) &&
                any_prev)
                d.send(EditorAction::SeekShot, global_prev_t);
            if (k::Button("Next key##shc-next-key", bw_next, k::Btn::Quiet, locked || !any_next) &&
                any_next)
                d.send(EditorAction::SeekShot, global_next_t);
            k::EndRow();
        }
    }
    k::EndColumns();
}
} // namespace
bool OverlayPanel::export_files_open() const noexcept {
    return rail_design_ && rail_design_->export_files;
}
void OverlayPanel::set_export_files_open(bool open) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->export_files = open;
}
void OverlayPanel::set_post_fx_open(bool open, bool more) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->post_fx = open;
    rail_design_->look_more_open = open;
    rail_design_->post_fx_halation_more = rail_design_->post_fx_flare_more = more;
}
namespace {
// ---- Replay drawers (Camera, Follow, Bone, Look, Campaths, Export, Settings) ------------------
// The replay-bar prototype's kit.js pieces the shared kit does not draw yet, built from the kit's
// own parts (fonts, theme, hover / press clocks) so they read as the same system.
namespace replay_ui {
// kit.css .dk-dd hugging its value: 1 px rim + 12 px padding, the 500 12 value, 10 px, the 8 px
// chevron, 12 px + 1 px rim (the kit's Dropdown takes a fixed width only).
float dropdown_hug(const char* value) {
    return std::ceil(k::TextWidth(value, k::Role::BodyMedium) + 44.0f);
}
// kit.js joined({control: dropdown}): the picker hugs its value (13 in, 10 before the chevron, the
// chevron 12 before the divider) and the two arrows take the last 62 px.
float joined_hug(const char* value) {
    return std::ceil(k::TextWidth(value, k::Role::BodyMedium) + 105.0f);
}

// kit.js icon glyphs (16 x 16 viewBox, stroke 1, round caps and joins), H / V written as L.
enum class Glyph { None, Reset, Trash, Seek, Replace, Undo, Redo };
void draw_glyph(ImDrawList* dl, Glyph glyph, ImVec2 top_left, float s, ImU32 col) {
    static const char* const reset[]{
        "M13.3332 7.33333C13.1701 6.16014 12.6259 5.0731 11.7843 4.23966C10.9426 3.40621 9.85034 "
        "2.8726 8.67562 2.72103C7.50089 2.56945 6.30892 2.80831 5.2833 3.40082C4.25769 3.99333 "
        "3.45534 4.90662 2.99984 5.99999M2.6665 3.33333L2.6665 5.99999L5.33317 5.99999",
        "M2.6665 8.66667C2.82954 9.83986 3.37379 10.9269 4.21541 11.7603C5.05703 12.5938 6.14933 "
        "13.1274 7.32406 13.279C8.49878 13.4305 9.69076 13.1917 10.7164 12.5992C11.742 12.0067 "
        "12.5443 11.0934 12.9998 10M13.3332 12.6667L13.3332 10L10.6665 10"};
    static const char* const trash[]{
        "M2.6665 4.66667L13.3332 4.66667", "M6.6665 7.33333L6.6665 11.3333",
        "M9.3335 7.33333L9.3335 11.3333",
        "M3.3335 4.66667L4.00016 12.6667C4.00016 13.0203 4.14064 13.3594 4.39069 13.6095C4.64074 "
        "13.8595 4.97987 14 5.3335 14L10.6668 14C11.0205 14 11.3596 13.8595 11.6096 "
        "13.6095C11.8597 13.3594 12.0002 13.0203 12.0002 12.6667L12.6668 4.66667",
        "M6 4.66667L6 2.66667C6 2.48986 6.07024 2.32029 6.19526 2.19526C6.32029 2.07024 6.48986 2 "
        "6.66667 2L9.33333 2C9.51014 2 9.67971 2.07024 9.80474 2.19526C9.92976 2.32029 10 2.48986 "
        "10 2.66667L10 4.66667"};
    static const char* const seek[]{"M2 3.33333L2 12.6667L7.33333 8L2 3.33333Z",
                                    "M9.3335 3.33333L9.3335 12.6667L14.6668 8L9.3335 3.33333Z"};
    static const char* const replace[]{
        "M2 2.66667C2 2.48986 2.07024 2.32029 2.19526 2.19526C2.32029 2.07024 2.48986 2 2.66667 "
        "2L5.33333 2C5.51014 2 5.67971 2.07024 5.80474 2.19526C5.92976 2.32029 6 2.48986 6 "
        "2.66667L6 5.33333C6 5.51014 5.92976 5.67971 5.80474 5.80474C5.67971 5.92976 5.51014 6 "
        "5.33333 6L2.66667 6C2.48986 6 2.32029 5.92976 2.19526 5.80474C2.07024 5.67971 2 5.51014 2 "
        "5.33333L2 2.66667Z",
        "M10 10.6667C10 10.4899 10.0702 10.3203 10.1953 10.1953C10.3203 10.0702 10.4899 10 10.6667 "
        "10L13.3333 10C13.5101 10 13.6797 10.0702 13.8047 10.1953C13.9298 10.3203 14 10.4899 14 "
        "10.6667L14 13.3333C14 13.5101 13.9298 13.6797 13.8047 13.8047C13.6797 13.9298 13.5101 14 "
        "13.3333 14L10.6667 14C10.4899 14 10.3203 13.9298 10.1953 13.8047C10.0702 13.6797 10 "
        "13.5101 10 13.3333L10 10.6667Z",
        "M13.9998 7.33333L13.9998 5.33333C13.9998 4.97971 13.8594 4.64057 13.6093 "
        "4.39052C13.3593 4.14048 13.0201 4 12.6665 4L8.6665 4M10.6665 2L8.6665 4L10.6665 6",
        "M2 8.66667L2 10.6667C2 11.0203 2.14048 11.3594 2.39052 11.6095C2.64057 11.8595 2.97971 12 "
        "3.33333 12L7.33333 12M5.33333 14L7.33333 12L5.33333 10"};
    static const char* const undo[]{
        "M6.00016 9.33333L3.3335 6.66667L6.00016 4",
        "M3.3335 6.66667L10.6668 6.66667C11.3741 6.66667 12.0524 6.94762 12.5524 7.44772C13.0525 "
        "7.94782 13.3335 8.62609 13.3335 9.33334C13.3335 10.0406 13.0525 10.7189 12.5524 "
        "11.219C12.0524 11.7191 11.3741 12 10.6668 12L10.0002 12"};
    static const char* const redo[]{
        "M10 9.33333L12.6667 6.66667L10 4",
        "M12.6665 6.66667L5.33317 6.66667C4.62593 6.66667 3.94765 6.94762 3.44755 7.44772C2.94746 "
        "7.94782 2.6665 8.62609 2.6665 9.33334C2.6665 10.0406 2.94746 10.7189 3.44755 "
        "11.219C3.94765 11.7191 4.62593 12 5.33317 12L5.99984 12"};
    const char* const* paths = nullptr;
    int count = 0;
    switch (glyph) {
    case Glyph::Reset: paths = reset; count = 2; break;
    case Glyph::Trash: paths = trash; count = 5; break;
    case Glyph::Seek: paths = seek; count = 2; break;
    case Glyph::Replace: paths = replace; count = 4; break;
    case Glyph::Undo: paths = undo; count = 2; break;
    case Glyph::Redo: paths = redo; count = 2; break;
    case Glyph::None: break;
    }
    for (int i = 0; i < count; ++i)
        rail_icons::StrokeSvg(dl, paths[i], top_left, s, 1.0f * s, col, true);
}

// The kit's press give (kit.css --t-press-in / --t-press-out): 95 % at ~80 ms in, ~160 ms out.
float press_give(ImGuiID id, bool held) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID key = id ^ 0x5eedb7a1u;
    float v = st->GetFloat(key, 0.0f);
    const float dt = std::min(std::max(ImGui::GetIO().DeltaTime, 0.0f), 0.05f);
    const float target = held ? 1.0f : 0.0f;
    v += (target - v) * (1.0f - std::exp(-dt / (held ? 0.027f : 0.053f)));
    if (std::abs(target - v) < 0.002f)
        v = target;
    st->SetFloat(key, v);
    return v;
}
// Scales what is drawn inside the scope about `c` (the press give); hit boxes never move.
struct Give {
    ImDrawList* dl;
    int v0;
    ImVec2 c;
    float k;
    Give(ImDrawList* d, ImVec2 centre, float scale)
        : dl(d), v0(d->VtxBuffer.Size), c(centre), k(scale) {}
    ~Give() {
        if (std::abs(k - 1.0f) < 0.0005f)
            return;
        for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
            ImVec2& p = dl->VtxBuffer[i].pos;
            p.x = c.x + (p.x - c.x) * k;
            p.y = c.y + (p.y - c.y) * k;
        }
    }
    Give(const Give&) = delete;
    Give& operator=(const Give&) = delete;
};
bool behave(const ImRect& r, ImGuiID id, bool disabled, bool* hov, bool* held) {
    *hov = *held = false;
    if (disabled || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled)) {
        if (GImGui->ActiveId == id)
            ImGui::ClearActiveID();
        return false;
    }
    const bool pressed = ImGui::ButtonBehavior(r, id, hov, held);
    if (*hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

// kit.js toolbarButton (.dk-tbtn): 28 tall, padding 0 10 (Quiet 0), a 16 px glyph 8 px before the
// 500 12 label. Quiet #A6A6A6 -> white; Default white, Label #A6A6A6 (Campaths' toolbar), Muted
// #8B8B93 and Danger #E0705F get the #29292D fill under the pointer; Filled is 34 tall, padding 0 16,
// #29292D / #34343A / #222226 with a 400 label. Disabled: #5D5D5D, no fill (Filled: #17171A).
// QuietText is kit.js button({type: 'quiet'}) painted #8B8B93 -> white (Settings' Reset defaults):
// 34 tall, no padding, a 400 label.
enum class Tone { Default, Label, Quiet, Muted, Danger, Filled, QuietText };
float tool_button_width(const char* label, Glyph glyph, Tone tone) {
    const float pad = tone == Tone::Quiet || tone == Tone::QuietText ? 0.0f
                      : tone == Tone::Filled                         ? 16.0f
                                                                     : 10.0f;
    const float glyph_w = glyph == Glyph::None ? 0.0f : 24.0f;
    const bool regular = tone == Tone::Filled || tone == Tone::QuietText;
    return std::ceil(pad * 2.0f + glyph_w +
                     k::TextWidth(label, regular ? k::Role::Body : k::Role::BodyMedium));
}
bool tool_button(const char* label, Glyph glyph, Tone tone, bool disabled, float w = k::HUG) {
    const bool filled = tone == Tone::Filled;
    const bool regular = filled || tone == Tone::QuietText;
    if (w == k::HUG)
        w = tool_button_width(label, glyph, tone);
    const ImRect r = k::Place(w, regular ? 34.0f : 28.0f);
    const ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false;
    const bool pressed = behave(r, id, disabled, &hov, &held);
    const k::HoverPress hp = k::HoverT(id, hov, held);
    const float s = k::Scale();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float give = disabled ? 0.0f : press_give(id, held);
    Give press(dl, r.GetCenter(), 1.0f - (1.0f - (w > 200.0f ? 0.985f : 0.97f)) * give);
    ImVec4 fill(0, 0, 0, 0);
    ImVec4 ink = t::text_primary;
    switch (tone) {
    case Tone::Quiet: ink = t::Mix(t::text_muted, t::text_primary, std::max(hp.hover, hp.press)); break;
    case Tone::QuietText: ink = t::Mix(t::text_dim, t::text_primary, std::max(hp.hover, hp.press)); break;
    case Tone::Label: ink = t::text_muted; break;
    case Tone::Muted: ink = t::text_dim; break;
    case Tone::Danger: ink = t::danger; break;
    case Tone::Default: case Tone::Filled: break;
    }
    if (filled) {
        fill = disabled ? t::bg_field_soft
                        : t::Mix(t::Mix(t::button_default, t::button_hover, hp.hover),
                                 t::button_pressed, hp.press);
    } else if (tone != Tone::Quiet && tone != Tone::QuietText && !disabled &&
               std::max(hp.hover, hp.press) > 0.01f) {
        fill = t::button_default;
        fill.w *= std::max(hp.hover, hp.press);
    }
    if (disabled) // .dk-tbtn:disabled #5D5D5D; a disabled .dk-btn--quiet is #8B8B93
        ink = tone == Tone::QuietText ? t::text_dim : t::icon_disabled;
    if (fill.w > 0.0f)
        dl->AddRectFilled(r.Min, r.Max, t::U32(fill), 4.0f * s);
    float x = r.Min.x +
              (tone == Tone::Quiet || tone == Tone::QuietText ? 0.0f : filled ? 16.0f : 10.0f) * s;
    if (glyph != Glyph::None) {
        draw_glyph(dl, glyph, ImVec2(x, std::round(r.Min.y + (r.GetHeight() - 16.0f * s) * 0.5f)), s,
                   t::U32(ink));
        x += 24.0f * s;
    }
    k::PaintFit(dl, regular ? k::Role::Body : k::Role::BodyMedium, label,
                ImVec2(x, r.Min.y + (r.GetHeight() - 18.0f * s) * 0.5f), 18.0f, t::U32(ink),
                r.Max.x - x);
    return pressed;
}
// kit.js iconButton at Campaths' 16 x 16 (.cp-ibtn): the glyph #A6A6A6 -> white, #5D5D5D disabled.
// The glyph takes the prototype's 16 px place; the hit box is 24 x 24 around it, as in 0.9.1.
// Two of them 6 apart share 2 px of hit box; ImGui gives that strip to the first one.
bool icon_button(const char* id_str, Glyph glyph, bool disabled, const char* tip) {
    const ImRect r = k::Place(16.0f, 16.0f);
    ImRect hit = r;
    hit.Expand(4.0f * k::Scale());
    const ImGuiID id = ImGui::GetID(id_str);
    if (!ImGui::ItemAdd(hit, id))
        return false;
    bool hov = false, held = false;
    const bool pressed = behave(hit, id, disabled, &hov, &held);
    const k::HoverPress hp = k::HoverT(id, hov, held);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float give = disabled ? 0.0f : press_give(id, held);
    Give press(dl, r.GetCenter(), 1.0f - 0.05f * give);
    draw_glyph(dl, glyph, r.Min, k::Scale(),
               t::U32(disabled ? t::icon_disabled
                               : t::Mix(t::text_muted, t::text_primary, hp.hover)));
    if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        k::ShowTooltip(tip);
    return pressed;
}
// kit.js slider (.dk-slider, inline): the label box `label_w` wide (its text `indent` further in),
// the track `track_w` wide right after it, the value right-aligned in the rest. Same ids and readout
// as rail_fields::SliderLine(label, ...).
f::Edit slider_line(const char* label, float* v, float lo, float hi, const char* fmt, float label_w,
                    float track_w, const f::SliderOpts& o = f::SliderOpts{}, float indent = 0.0f) {
    k::BeginRow(18.0f, 0.0f);
    if (indent > 0.0f)
        k::HGap(indent);
    k::Text(label, o.disabled ? t::text_dim : t::text_muted, k::Role::Body, 18.0f, label_w - indent);
    const f::Edit e = f::SliderValue(label, v, lo, hi, track_w, fmt, 0.0f, t::text_primary, o);
    k::EndRow();
    return e;
}
} // namespace replay_ui
} // namespace
void OverlayPanel::draw_kara_drawer(const EditorSnapshot& s, unsigned tab, bool measuring) {
    auto& d = *rail_design_;
    d.measuring = measuring;
    // A popup cannot outlive the page or object that opened it, and a stale
    // flag would make the viewport think a popup still owns the pointer.
    if (!measuring)
        sandbox_color_popup_ = false;
    const auto rec = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(rec.state);
    // Debounce transient single-frame state.busy (< 200 ms) so clicking controls
    // never flashes the drawer to 45% alpha.
    const bool sustained_busy =
        s.busy && (d.busy_since <= 0.0 || (ImGui::GetTime() - d.busy_since) >= 0.20);
    const bool live = s.ready && !s.busy;
    const bool visual_live = s.ready && !sustained_busy;
    EditorCameraList list{};
    const bool list_ok = editor_camera_list(list) && list.total == s.camera_count;
    // Never carry a camera-drawer scalar gesture onto a different camera or a
    // replacement shot. Campaths (tab 5), Scene (tab 6), Rig (tab 7), FX (tab 8),
    // Settings (tab 9), Library (tab 10) and Weather (tab 11) own their own controls.
    if (!measuring && tab != 5 && tab != 6 && tab != 7 && tab != 8 && tab != 9 && tab != 10 &&
        tab != 11 &&
        (d.selected != s.selected_camera || (list_ok && d.revision != list.revision))) {
        bool camera_active = false;
        for (auto it = d.numbers.begin(); it != d.numbers.end();) {
            if (it->second.scene_owned) {
                ++it;
                continue;
            }
            camera_active |= it->second.active;
            it = d.numbers.erase(it);
        }
        if (camera_active)
            ImGui::ClearActiveID();
        d.selected = s.selected_camera;
        d.revision = list_ok ? list.revision : 0;
    }
    auto button = [&](const char* label, EditorAction action, float width = 0, double value = 0,
                      bool off = false, k::Btn kind = k::Btn::Secondary) {
        if (k::Button(label, width, kind, off))
            d.send(action, value);
    };
    auto check = [&](const char* label, bool value, EditorAction action, bool off = false) {
        if (k::Checkbox(label, &value, off))
            d.send(action, value ? 1 : 0);
    };
    auto scalar = [&](const char* label, double published, float low, float high, const char* fmt,
                      EditorAction action, bool row = true, f::SliderOpts opt = f::SliderOpts{}) {
        auto& n = d.number(label, published);
        float value = float(n.value);
        auto e = row ? f::SliderRow(label, &value, low, high, fmt, opt)
                     : f::SliderLine(label, &value, low, high, fmt, 64, 0, opt);
        n.value = value;
        d.finish(n, e, action);
    };
    // Ambient particles (Confetti / Frozen flakes / Crystals) and the Stage FX
    // cue row. Replay's FX drawer (tab 8) leaves Clear stuck effects in Look
    // under Scene appearance; Stage Look > Scene & FX keeps it here.
    auto draw_ambient_particles = [&](const char* title, bool include_clear = true) {
        static constexpr int kPresetIds[3]{0, 5, 7};
        static const char* const kPresetLabels[3]{"Confetti", "Frozen flakes", "Crystals"};
        int preset_idx = 0;
        for (int i = 0; i < 3; ++i)
            if (kPresetIds[i] == s.confetti_preset)
                preset_idx = i;
        k::SectionTitle(title, "Follows the rendered camera and game time.");
        k::VGap(15);
        if (k::Segmented("##particle-preset", &preset_idx, kPresetLabels, 3, 0))
            d.send(EditorAction::SetParticlePreset, kPresetIds[preset_idx]);
        k::VGap(15);
        check("Enable particles", s.confetti_enabled, EditorAction::SetConfettiEnabled);
        if (!measuring)
            ambient_particles_rect_ = last_item_rect();
        k::VGap(15);
        {
            f::Greyed off(!s.confetti_enabled);
            {
                auto& hn = d.number("Height###particle-height", s.confetti_spawn_height);
                float hv = float(hn.value);
                auto he = f::SliderLine("Height###particle-height", &hv, 100, 1500, "%.0f u", 86,
                                        0);
                hn.value = hv;
                d.finish(hn, he, EditorAction::SetConfettiSpawnHeight);
            }
            k::VGap(15);
            {
                auto& in = d.number("Intensity###particle-intensity", s.confetti_intensity);
                float iv = float(in.value);
                auto ie = f::SliderLine("Intensity###particle-intensity", &iv, .25f, 3.f, "%.2fx",
                                        86, 0, f::Resets(1, f::Map::Log));
                in.value = iv;
                d.finish(in, ie, EditorAction::SetParticleIntensity);
            }
            k::VGap(15);
            check("Despawn on ground", s.confetti_despawn_on_ground,
                  EditorAction::SetConfettiDespawnOnGround);
        }
        if (s.stage || studio_deck_sub_ == 1) {
            k::VGap(14);
            const auto fx = editor_stage_fx_snapshot();
            const unsigned cues = fx ? fx->count : 0u;
            char count[32];
            if (cues)
                std::snprintf(count, sizeof(count), "%u cue%s", cues, cues == 1 ? "" : "s");
            else
                std::snprintf(count, sizeof(count), "%s", "None");
            k::BeginRow(34, 8);
            k::Text("Stage FX", t::text_primary, k::Role::Body, 18);
            k::Text(count, t::text_muted, k::Role::Small, 18);
            k::Spring(112);
            const bool fx_off = !s.ready || s.busy || !s.paused || s.playing ||
                                s.attach_preview || s.blender_exporting || locked;
            if (k::Button("Browse FX...##effects-browse-fx", 112, k::Btn::Secondary, fx_off) &&
                !d.measuring) {
                anim_.fx_add_override = false;
                anim_.fx_add_time = -1.0;
                open_fx_browser();
            }
            k::ItemTooltip("Add a stock particle effect to the Anim timeline at the "
                           "playhead, on the selected object or in front of the camera.");
            k::EndRow();
        }
        if (include_clear) {
            k::VGap(10);
            button("Clear stuck effects", EditorAction::DestroyRagdolls, 0, 0, s.playing || locked);
        }
    };
    if (tab == 0) {
        const int sub = studio_deck_sub_;
        {
            f::Greyed dim(!live, !visual_live);
            if (sub <= 0) {
                k::SectionTitle(s.stage ? "Stage and shot" : "Replay and shot");
                k::VGap(20);
                int speed = nearest(s.playback_speed, speeds, 7);
                if (s.stage) {
                    k::BeginRow(34, 10);
                    k::Label("Timescale", 64);
                    const bool changed = k::Dropdown("##cam-speed", &speed, speed_labels, 7, 0, locked);
                    k::ItemTooltip("Scales Stage shot playback, Anim timeline Play, clips, cloth and "
                                   "weather. Fixed-step export uses Export speed.");
                    k::EndRow();
                    if (changed)
                        d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
                } else {
                    constexpr int steps[]{1, 2, 5, 10, 25};
                    const char* labels[]{"1 tick", "2 ticks", "5 ticks", "10 ticks", "25 ticks"};
                    int step = 0;
                    for (int i = 0; i < 5; ++i)
                        if (steps[i] == lite_tick_step_)
                            step = i;
                    const bool step_off = s.playing || s.attach_preview;
                    // camera.js Row / Speed and step: Speed + the dropdown hugging its value, and
                    // the joined [ 1 tick v | < > ] hugging its value, flush right.
                    const float step_w = replay_ui::joined_hug(labels[step]);
                    k::BeginRow(34, 10);
                    k::Label("Speed");
                    if (k::Dropdown("##cam-speed", &speed, speed_labels, 7,
                                    replay_ui::dropdown_hug(speed_labels[speed]), false))
                        d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
                    k::Spring(step_w);
                    const int step_res = k::JoinedStepper("##cam-step", &step, labels, 5, step_w,
                                                          step_off, (ImTextureID)0, step_off, step_off);
                    if (step_res == 1)
                        lite_tick_step_ = steps[step];
                    else if (step_res == -1)
                        d.send(EditorAction::StepReplayTicks, -lite_tick_step_);
                    else if (step_res == 2)
                        d.send(EditorAction::StepReplayTicks, lite_tick_step_);
                    k::EndRow();
                }
                k::VGap(20);
                k::Divider();
                k::VGap(20);
                const auto cap = binding(EditorAction::Capture);
                if (k::Button("Capture camera here", 0, k::Btn::Primary, locked, k::Align::Center,
                              cap.empty() ? nullptr : cap.c_str()))
                    d.send(EditorAction::Capture);
                k::VGap(10);
                {
                    // camera.js Row / View and reset: one box [ View 4/5 | < > ] hugging its text,
                    // and the quiet toolbar button (reset glyph + Reset path) flush right.
                    char view_buf[32];
                    const unsigned shown = (s.camera_count && s.selected_camera < s.camera_count)
                                               ? (s.selected_camera + 1)
                                               : 0u;
                    std::snprintf(view_buf, sizeof(view_buf), "%u/%u", shown, s.camera_count);
                    const bool view_prev_off = !s.camera_count || s.playing || shown <= 1;
                    const bool view_next_off = !s.camera_count || s.playing || shown >= s.camera_count;
                    const float rst_w = replay_ui::tool_button_width(
                        "Reset path", replay_ui::Glyph::Reset, replay_ui::Tone::Quiet);
                    k::BeginRow(34, 8);
                    const int vres = k::JoinedTextStepper(
                        "##cam-view", "View", view_buf, k::HUG, !s.camera_count || s.playing,
                        view_prev_off, view_next_off);
                    if (vres == -1)
                        d.send(EditorAction::PreviousView);
                    else if (vres == 1)
                        d.send(EditorAction::NextView);
                    k::Spring(rst_w);
                    if (replay_ui::tool_button("Reset path", replay_ui::Glyph::Reset,
                                               replay_ui::Tone::Quiet,
                                               s.playing || !s.camera_count || locked, rst_w)) {
                        d.reset = true;
                        d.confirm_revision = list_ok ? list.revision : 0;
                    }
                    k::EndRow();
                }
                k::VGap(20);
                k::Divider();
                k::VGap(20);
            } // Shot
            if (sub < 0 || sub == 1) {
                if (sub == 1) {
                    k::SectionTitle("Guides and cinematography");
                    k::VGap(15);
                }
                // Kara row: Path guides dropdown (Off | Camera path | Rule of thirds | Path and thirds)
                // + Game HUD checkbox flush right.
                {
                    const bool grid_on = framing_grid_visible(s);
                    int gmode = (show_path_guides ? 1 : 0) | (grid_on ? 2 : 0);
                    static const char* const kGuideOpts[]{"Off", "Camera path", "Rule of thirds",
                                                          "Path and thirds"};
                    // camera.js Row / Path guides and HUD: Path guides (500) + the dropdown hugging
                    // its value, Game HUD flush right.
                    k::BeginRow(34, 10);
                    k::Text("Path guides", t::text_muted, k::Role::BodyMedium, 18);
                    const float hud_w = s.stage ? 0.0f : std::ceil(20.0f + k::TextWidth("Game HUD"));
                    const float dd_w = s.stage ? 0.0f : replay_ui::dropdown_hug(kGuideOpts[gmode]);
                    if (k::Dropdown("##cam-guides", &gmode, kGuideOpts, 4, dd_w, locked)) {
                        show_path_guides = (gmode & 1) != 0;
                        const bool want_grid = (gmode & 2) != 0;
                        if (want_grid != grid_on)
                            d.send(EditorAction::FramingGrid);
                    }
                    if (!s.stage) {
                        k::Spring(hud_w);
                        check("Game HUD", s.replay_show_hud, EditorAction::SetReplayHud);
                    }
                    k::EndRow();
                }
                if (sub == 1) {
                    k::VGap(10);
                    draw_camera_cinema(d, s, locked, true);
                    draw_camera_rig(d, s, locked);
                    draw_wave2_camera_tools(d, s, locked);
                } else {
                    k::VGap(10);
                    k::Disclosure("Camera rigs and guides##cam-more", &d.cam_more_open);
                    if (d.cam_more_open) {
                        k::VGap(10);
                        bool pip = pip_.open;
                        if (k::Checkbox("Camera preview window", &pip))
                            set_pip_open(pip);
                        k::VGap(8);
                        draw_camera_cinema(d, s, locked, false);
                        draw_camera_rig(d, s, locked);
                        k::VGap(8);
                        bool dz_on = editor_dolly_zoom_enabled();
                        double dz_dist = editor_dolly_zoom_distance();
                        if (k::Checkbox("Dolly Zoom (Vertigo)##fly-dolly-zoom", &dz_on,
                                        s.playing || locked)) {
                            if (dz_on) {
                                cinema::Settings cin{};
                                editor_cinema_config(cin);
                                if (cin.look_at_uid) {
                                    SceneSandboxConfig sb{};
                                    if (editor_scene_sandbox(sb)) {
                                        for (std::uint32_t i = 0;
                                             i < sb.count && i < scene_sandbox::kMaxItems; ++i) {
                                            if (sb.items[i].uid == cin.look_at_uid) {
                                                const double dx = sb.items[i].position[0] - s.pose[0];
                                                const double dy = sb.items[i].position[1] - s.pose[1];
                                                const double dz = sb.items[i].position[2] - s.pose[2];
                                                const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                                                if (std::isfinite(dist) && dist >= 20.0)
                                                    dz_dist = std::clamp(dist, 20.0, 20000.0);
                                                break;
                                            }
                                        }
                                    }
                                }
                            }
                            editor_set_dolly_zoom(dz_on, dz_dist);
                        }
                        if (dz_on) {
                            k::VGap(6);
                            float dist_f = float(dz_dist);
                            if (f::SliderLine("Distance###dz-dist", &dist_f, 20.0f, 3000.0f, "%.0f u",
                                              64.0f, 0.0f,
                                              f::Resets(300.0f, f::Map::Log).Hard(20.0f, 20000.0f))
                                    .changed) {
                                editor_set_dolly_zoom(true, double(dist_f));
                            }
                            k::VGap(6);
                            auto& n = d.number("Vertigo###dz-zoom",
                                               std::clamp(s.pose[6] > 0.0 ? s.pose[6] : 1.0, 0.5, 4.0));
                            float zoom_f = float(n.value);
                            const auto zoom_edit = f::SliderLine(
                                "Vertigo###dz-zoom", &zoom_f, 0.5f, 4.0f, "%.2fx", 64.0f, 0.0f,
                                f::Resets(1.0f, f::Map::Log));
                            n.value = zoom_f;
                            n.active = zoom_edit.active;
                            if (zoom_edit.changed && std::isfinite(zoom_f) && zoom_f > 0.0f) {
                                editor_request_dolly_zoom_target(double(zoom_f));
                                n.pending_until = ImGui::GetTime() + 1.0;
                            }
                        }
                    }
                }
            } // Guides
        }
        if (sub < 0) {
            k::VGap(20);
            k::Divider();
            k::VGap(20);
        }
        if (sub < 0 || sub == 2) {
            f::Greyed dim(!live, !visual_live);
            k::SectionTitle("Free camera",
                            "Set movement speed. Mouse wheel adjusts framing while flying.");
            k::VGap(20);
            {
                const auto f9_key = binding(EditorAction::GameUI, "F9");
                const float f9_w = std::max(34.0f, std::ceil(k::TextWidth(f9_key.c_str(), k::Role::Chip) + 14.0f));
                int mode_idx = (s.owner == EditorOwner::GameUI) ? 1 : 0;
                const char* mode_labels[2]{"Fly camera", s.stage ? "Play hero" : "Heroes UI"};
                k::BeginRow(34, 8);
                if (k::Segmented("##cam-mode", &mode_idx, mode_labels, 2, -(f9_w + 8.0f),
                                 s.busy || locked)) {
                    if (mode_idx == 0)
                        d.send(EditorAction::Flight);
                    else
                        d.send(EditorAction::GameUI, 1);
                }
                k::ShortcutChip(f9_key.c_str(), f9_w);
                k::EndRow();
            }
            k::VGap(15);
            scalar("Movement speed", s.speed, 1, 2500, "%.0f", EditorAction::SetSpeed, true,
                   f::Opts(f::Map::Log).Hard(1.0f, 10000.0f));
        }
        if (sub < 0 && (locked || s.busy)) {
            k::VGap(14);
            k::Divider();
            k::VGap(12);
            k::BeginRow(34, 8);
            if (k::Button("Stop / restore", k::HUG, k::Btn::Secondary))
                d.send(EditorAction::Stop);
            if (locked) {
                const bool fin = rec.state == video::State::finalizing;
                if (k::Button(fin ? "Finalizing video..." : "Finish recording", 0,
                              k::Btn::Primary, fin))
                    d.send(EditorAction::StopVideo);
            }
            k::EndRow();
        }
        if (sub == 2) {
            k::VGap(8);
            k::Divider();
            k::VGap(8);
            draw_kara_footer(s, false);
        }
    } else if (tab == 1) {
        {
            f::Greyed dim(!live, !visual_live);
            k::SectionTitle("Follow a player");
            k::VGap(20);
            EditorRoster roster{};
            const bool roster_ok = editor_roster_snapshot(roster);
            std::vector<std::string> names;
            std::vector<const char*> items;
            int index = -1;
            if (roster_ok)
                for (unsigned i = 0; i < std::min<unsigned>(roster.count, kEditorRosterPlayers);
                     ++i) {
                    char name[112];
                    roster_label(roster.players[i], name, sizeof(name));
                    names.emplace_back(name);
                    if (roster.players[i].handle == d.follow_handle)
                        index = i;
                }
            for (auto& name : names)
                items.push_back(name.c_str());
            const bool off = s.stage || !s.follow_available || s.playing || !s.paused ||
                             s.attach_preview;
            if (s.stage) {
                k::Notice("Follow is for Replay mode and is unavailable on a live stage.");
                k::VGap(10);
            }
            {
                // follow.js Row / Hero + reset: Replay hero + the dropdown hugging the hero's
                // name, the quiet toolbar button (reset glyph + Reset rig) flush right.
                const float rst_w = replay_ui::tool_button_width(
                    "Reset rig", replay_ui::Glyph::Reset, replay_ui::Tone::Quiet);
                const char* shown = index >= 0 ? items[index] : "Select a hero...";
                k::BeginRow(34, 10);
                k::Label("Replay hero");
                const float hero_w =
                    std::min(replay_ui::dropdown_hug(shown), k::Avail() - rst_w - 10.0f);
                int chosen = f::Combo("##follow-hero", index, items.data(), int(items.size()),
                                      shown, hero_w, off, "Waiting for replay players...");
                if (chosen >= 0)
                    d.follow_handle = roster.players[chosen].handle;
                k::Spring(rst_w);
                if (replay_ui::tool_button("Reset rig", replay_ui::Glyph::Reset,
                                           replay_ui::Tone::Quiet, s.stage || !s.follow_pending,
                                           rst_w))
                    d.send(EditorAction::StopGameFollow);
                k::EndRow();
            }
            if (!s.stage && (!s.follow_available || s.attach_preview)) {
                k::VGap(10);
                k::Notice(s.attach_preview ? "Detach the bone preview to use Follow."
                                           : "Follow unavailable for this game build.");
            }
            if (!s.stage) {
                k::VGap(15);
                k::BeginRow(18, 8);
                check("Show game HUD during replay", s.replay_show_hud,
                      EditorAction::SetReplayHud);
                k::InfoIcon("Applies to Follow and ordinary replay playback. Pause restores the "
                            "previous HUD.");
                k::EndRow();
            }
            k::VGap(20);
            k::Divider();
            k::VGap(20);
            k::SectionTitle("Camera position");
            k::VGap(20);
            double published[]{s.follow_distance, s.follow_shoulder, s.follow_height};
            for (int i = 0; i < 3; ++i)
                if (d.follow_published[i] != published[i]) {
                    d.follow[i] = float(published[i]);
                    d.follow_published[i] = published[i];
                }
            {
                f::Greyed inert(off);
                const char* labels[]{"Distance", "Shoulder", "Height"};
                for (int i = 0; i < 3; ++i) {
                    // follow.js slider lines: label 74, track 238, the value right-aligned.
                    replay_ui::slider_line(labels[i], &d.follow[i], i ? -150.f : 0.f,
                                           i ? 150.f : 400.f, "%.0f", 74, 238,
                                           f::Resets(i == 0   ? 135.f
                                                     : i == 1 ? 34.f
                                                              : 0.f));
                    if (i < 2)
                        k::VGap(10);
                }
                k::VGap(15);
                if (k::Button("Apply follow", 0, k::Btn::Secondary, index < 0) && index >= 0) {
                    CameraPose p{};
                    p[0] = d.follow[1];
                    p[1] = d.follow[2];
                    p[2] = index;
                    p[3] = roster.players[index].handle;
                    p[4] = roster.players[index].entity_index;
                    p[5] = std::uint32_t(roster.players[index].model);
                    p[6] = std::uint32_t(roster.players[index].model >> 32);
                    d.send(EditorAction::StartGameFollow, d.follow[0], &p);
                }
            }
        }
    } else if (tab == 2 && s.stage) {
        // Stage Bone Camera: Kara 1-column 400 px layout (bone.js parity).
        f::Greyed dim(!live, !visual_live);
        auto& sb = d.sandbox;
        const auto scene_ptr = editor_scene_sandbox_snapshot();
        std::vector<const char*> hero_names;
        std::vector<std::uint32_t> hero_uids;
        std::vector<unsigned> hero_indices;
        if (scene_ptr) {
            const unsigned sc_count =
                std::min<unsigned>(scene_ptr->count, unsigned(scene_sandbox::kMaxItems));
            for (unsigned idx = 0; idx < sc_count; ++idx) {
                const auto& it = scene_ptr->items[idx];
                if (!it.uid || !it.rig())
                    continue;
                hero_names.push_back(it.name[0] ? it.name : "Hero");
                hero_uids.push_back(it.uid);
                hero_indices.push_back(idx);
            }
        }
        const bool has_heroes = !hero_uids.empty();
        if (has_heroes && sb.stage_bone_cam_hero_idx >= int(hero_uids.size()))
            sb.stage_bone_cam_hero_idx = 0;
        const std::uint32_t hero_uid =
            has_heroes ? hero_uids[std::size_t(sb.stage_bone_cam_hero_idx)] : 0u;
        const unsigned hero_scene_idx =
            has_heroes ? hero_indices[std::size_t(sb.stage_bone_cam_hero_idx)] : 0u;
        double start_s = double(s.playhead);
        if (const auto tl = editor_scene_anim_snapshot())
            start_s = std::max(0.0, double(tl->playhead));
        const double dur_s = std::clamp(sb.stage_bone_cam_duration, 0.25, 60.0);

        k::SectionTitle("Bone camera",
                        "Choose a Stage hero and joint, then append a bone-riding camera segment.");
        k::VGap(15);
        if (!has_heroes) {
            k::Notice("Place a hero from + Library to attach a Stage bone camera.");
        } else {
            k::BeginRow(34, 10);
            k::Label("Target", 48);
            const int prev_h = sb.stage_bone_cam_hero_idx;
            const int hres = k::JoinedStepper("##stage-bone-hero", &sb.stage_bone_cam_hero_idx,
                                              hero_names.data(), int(hero_names.size()), 0, locked);
            if ((hres == 1 || hres == -1 || hres == 2)) {
                if (hres == -1 && hero_names.size() > 1)
                    sb.stage_bone_cam_hero_idx =
                        (sb.stage_bone_cam_hero_idx + int(hero_names.size()) - 1) % int(hero_names.size());
                else if (hres == 2 && hero_names.size() > 1)
                    sb.stage_bone_cam_hero_idx = (sb.stage_bone_cam_hero_idx + 1) % int(hero_names.size());
                if (sb.stage_bone_cam_hero_idx != prev_h &&
                    sb.stage_cam_bone_uid != hero_uids[std::size_t(sb.stage_bone_cam_hero_idx)]) {
                    sb.stage_cam_bone_uid = 0;
                    sb.stage_cam_bone_key = 0;
                    sb.stage_cam_bone_name[0] = '\0';
                    if (sb.stage_bone_cam_point == 2)
                        sb.stage_bone_cam_point = 0;
                }
            }
            k::EndRow();
            k::VGap(10);
            const char* pts[3]{"Eyes", "Weapon", "Pick bone..."};
            char closed_pt[96];
            if (sb.stage_bone_cam_point == 2 && sb.stage_cam_bone_uid == hero_uid &&
                sb.stage_cam_bone_name[0])
                std::snprintf(closed_pt, sizeof(closed_pt), "Bone: %s", sb.stage_cam_bone_name);
            else if (sb.stage_bone_cam_point == 1)
                std::snprintf(closed_pt, sizeof(closed_pt), "Weapon");
            else
                std::snprintf(closed_pt, sizeof(closed_pt), "Eyes");
            k::BeginRow(34, 10);
            k::Label("Point", 48);
            const ImVec2 pt_anchor = ImGui::GetCursorScreenPos();
            const int picked_pt =
                f::Combo("##stage-bone-point", sb.stage_bone_cam_point, pts, 3, closed_pt, 0, locked);
            if (picked_pt >= 0 && !measuring) {
                if (picked_pt == 2) {
                    sb.bone_picker.mode = SandboxUiState::BonePickerMode::StageBoneCamera;
                    sb.bone_picker.target_uid = hero_uid;
                    sb.bone_picker.target_scene_idx = hero_scene_idx;
                    sb.bone_picker.slave_scene_idx = hero_scene_idx;
                    sb.bone_picker.search[0] = '\0';
                    sb.bone_picker.hovered_key = 0;
                    sb.bone_picker.anchor_screen = pt_anchor;
                    sb.bone_picker.opened_frame = ImGui::GetFrameCount();
                } else {
                    sb.stage_bone_cam_point = picked_pt;
                }
            }
            k::EndRow();
            k::VGap(10);
            k::BeginRow(34, 10);
            k::Label("Duration", 56);
            auto& dur_num = d.number("##stage-bone-dur", sb.stage_bone_cam_duration);
            const auto de = f::DragField("##stage-bone-dur", &dur_num.value, 0.1, 3.0, 96.0f,
                                         locked, 0.1);
            dur_num.active = de.active;
            if (de.released && !measuring)
                sb.stage_bone_cam_duration = std::clamp(dur_num.value, 0.25, 60.0);
            char span_txt[48];
            std::snprintf(span_txt, sizeof(span_txt), "%.2f s -> %.2f s", start_s,
                          start_s + dur_s);
            const float span_w = std::ceil(k::TextWidth(span_txt, k::Role::Small));
            k::Spring(span_w);
            k::Text(span_txt, t::text_dim, k::Role::Small, 34, span_w, k::Align::Right);
            k::EndRow();
            k::VGap(15);
            k::BeginRow(34, 8);
            const float rst_w = 78.0f;
            if (k::Button("Append bone camera##stage-bone-cam-append", -(rst_w + 8.0f),
                          k::Btn::Primary, locked || s.playing) &&
                !measuring) {
                CameraPose p_off{};
                p_off[0] = 10.0;
                for (int i = 0; i < 6; ++i)
                    p_off[std::size_t(i + 1)] = double(sb.stage_bone_cam_offsets[i]);
                d.send(EditorAction::ApplyCameraRig, double(hero_uid), &p_off);
                double bone_z_hint = sb.stage_bone_cam_point == 1 ? 46.0 : 64.0;
                if (const auto rinfo = scene_sandbox_runtime::rig_info(hero_uid)) {
                    const std::size_t n = std::min(rinfo->names.size(), rinfo->world_origins.size() / 3);
                    const float root_z = scene_ptr->items[hero_scene_idx].position[2];
                    for (std::size_t bi = 0; bi < n && sb.stage_bone_cam_point == 2 &&
                                             sb.stage_cam_bone_key != 0;
                         ++bi) {
                        if (rig::bone_key(rinfo->names[bi]) == sb.stage_cam_bone_key) {
                            bone_z_hint = double(rinfo->world_origins[bi * 3 + 2] - root_z);
                            break;
                        }
                    }
                }
                CameraPose p_app{};
                p_app[0] = 11.0;
                p_app[1] = start_s;
                p_app[2] = dur_s;
                p_app[3] = (sb.stage_bone_cam_point == 2 && sb.stage_cam_bone_key != 0)
                               ? double(sb.stage_cam_bone_key)
                               : double(sb.stage_bone_cam_point);
                p_app[4] = sb.stage_bone_cam_lock_aim ? 1.0 : 0.0;
                p_app[5] = 12.0;
                p_app[6] = bone_z_hint;
                d.send(EditorAction::ApplyCameraRig, double(hero_uid), &p_app);
            }
            k::ItemTooltip("Samples bone-following camera keyframes across the duration and appends "
                           "them to the Stage camera track (works with Curves and AE/USD export).");
            if (k::Button("Reset##stage-bone-cam-reset", rst_w, k::Btn::Secondary, locked) &&
                !measuring) {
                sb.stage_bone_cam_point = 0;
                sb.stage_bone_cam_duration = 3.0;
                sb.stage_bone_cam_lock_aim = false;
                sb.stage_bone_cam_offsets[0] = -95.0f;
                sb.stage_bone_cam_offsets[1] = 0.0f;
                sb.stage_bone_cam_offsets[2] = 12.0f;
                sb.stage_bone_cam_offsets[3] = 0.0f;
                sb.stage_bone_cam_offsets[4] = 0.0f;
                sb.stage_bone_cam_offsets[5] = 0.0f;
                sb.stage_cam_bone_uid = 0;
                sb.stage_cam_bone_key = 0;
                sb.stage_cam_bone_name[0] = '\0';
            }
            k::EndRow();
        }
        k::VGap(20);
        k::Divider();
        k::VGap(20);
        k::SectionTitle("Frame the camera", "Drag to adjust; double-click a value to type.");
        k::VGap(15);
        {
            f::Greyed inert(!has_heroes || locked);
            k::Checkbox("Lock vertical aim##stage-bone-lock", &sb.stage_bone_cam_lock_aim,
                        !has_heroes || locked);
            k::ItemTooltip("Follow the hero without pitching up and down with aim.");
            k::VGap(15);
            const char* axes[6]{"Forward", "L/R", "Up", "Pitch", "Yaw", "Roll"};
            const float defaults[6]{-95.0f, 0.0f, 12.0f, 0.0f, 0.0f, 0.0f};
            for (int i = 0; i < 6; ++i) {
                char sid[48];
                std::snprintf(sid, sizeof(sid), "%s###stage-bone-off-%d", axes[i], i);
                float v = sb.stage_bone_cam_offsets[i];
                const float range = i < 3 ? 250.0f : 180.0f;
                auto opt = f::Resets(defaults[i]);
                opt.unclamped_entry = i < 3;
                auto e = f::SliderLine(sid, &v, -range, range, i < 3 ? "%.1f" : "%.1f\xC2\xB0",
                                       74, 0, opt);
                if (e.changed && !measuring)
                    sb.stage_bone_cam_offsets[i] = v;
                if (i < 5)
                    k::VGap(10);
            }
        }
    } else if (tab == 2) {
        // Replay Bone Camera: Kara 1-column 400 px layout (bone.js parity).
        {
            f::Greyed dim(!live, !visual_live);
            k::SectionTitle("Bone camera",
                            "Choose a player, pick an attachment point, then frame the camera.");
            k::VGap(20);
            const bool attach_ok = s.attach_available && !s.stage;
            EditorRoster roster{};
            bool roster_ok = editor_roster_snapshot(roster);
            std::vector<std::string> names{"Free path"};
            std::vector<const char*> items;
            if (roster_ok)
                for (unsigned i = 0; i < std::min<unsigned>(roster.count, kEditorRosterPlayers);
                     ++i) {
                    char name[112];
                    roster_label(roster.players[i], name, sizeof(name));
                    names.emplace_back(name);
                }
            for (auto& name : names)
                items.push_back(name.c_str());
            const bool target_in_roster =
                s.attach_selected && s.attach_target_index != 0xFFFFFFFFu &&
                std::size_t(s.attach_target_index) + 1 < items.size();
            int target = target_in_roster ? int(s.attach_target_index + 1) : 0;
            // bone.js Row / Target: the chosen hero's 20 px portrait leads the value.
            const ImTextureID target_portrait =
                target > 0 && roster_ok && unsigned(target - 1) < roster.count
                    ? k::HeroPortraitTexture(roster.players[target - 1].model_path)
                    : (ImTextureID)0;
            k::BeginRow(34, 10);
            k::Label("Target", 48);
            const int tres = k::JoinedStepper("##attach-player", &target, items.data(),
                                              int(items.size()), 0, !attach_ok, target_portrait,
                                              !attach_ok, !attach_ok);
            if (tres == 1)
                d.send(target ? EditorAction::SetAttachTarget : EditorAction::AttachReset,
                       target ? target - 1 : 0);
            else if (tres == -1)
                d.send(EditorAction::AttachCycleTarget, -1);
            else if (tres == 2)
                d.send(EditorAction::AttachCycleTarget, 1);
            k::EndRow();
            k::VGap(10);
            const char* points[]{"Eyes", "Weapon", "Bone Picker..."};
            const char* closed = s.attach_point == 2   ? (s.attach_bone[0] ? s.attach_bone : "Bone")
                                 : s.attach_point == 1 ? "Weapon"
                                                       : "Eyes";
            const bool point_disabled =
                !attach_ok || !s.attach_selected || s.playing || s.attach_preview;
            k::BeginRow(34, 10);
            k::Label("Point", 48);
            int point = f::Combo("##attach-point", s.attach_point, points, 3, closed, 0,
                                 point_disabled);
            if (point >= 0)
                d.send(point == 2 ? EditorAction::OpenBonePicker : EditorAction::SetAttachPoint,
                       point == 2 ? 0 : point);
            k::EndRow();
            if (attach_ok && !s.attach_selected) {
                k::ItemTooltip("Choose a player above first, then pick Eyes, Weapon, or Bone Picker.");
            } else if (s.attach_point == 2) {
                char bone_tip[128];
                const char* bone = s.attach_bone[0] ? s.attach_bone : "Choose a bone";
                if (attach_ok && s.attach_selected && !s.paused)
                    std::snprintf(bone_tip, sizeof(bone_tip),
                                  "%s\nPause the replay to reopen Bone Picker.", bone);
                else
                    std::snprintf(bone_tip, sizeof(bone_tip), "%s", bone);
                k::ItemTooltip(bone_tip);
            } else if (attach_ok && s.attach_selected && !s.paused) {
                k::ItemTooltip("Pause the replay to open Bone Picker.");
            }
            k::VGap(15);
            const bool attach_ready = attach_ok && s.attach_selected &&
                                      (s.manual_active || s.follow_active) && s.paused &&
                                      !s.playing;
            const bool snap_ready = attach_ok && s.attach_selected && s.manual_active &&
                                    !s.attach_preview && s.paused && !s.playing;
            {
                // bone.js Row / Attach, snap and reset: Attach here (primary, fill) | Snap
                // (secondary, hug) | the filled toolbar button (reset glyph + Reset).
                const float snap_w = std::ceil(k::TextWidth("Snap") + 32.0f);
                const float reset_w = replay_ui::tool_button_width("Reset", replay_ui::Glyph::Reset,
                                                                   replay_ui::Tone::Filled);
                k::BeginRow(34, 8);
                button(s.attach_preview ? "Detach" : "Attach here", EditorAction::AttachPreview,
                       -(snap_w + reset_w + 16.0f), s.attach_preview ? 0 : 1, !attach_ready,
                       s.attach_preview ? k::Btn::Secondary : k::Btn::Primary);
                button("Snap", EditorAction::AttachSnap, snap_w, 0, !snap_ready, k::Btn::Secondary);
                if (replay_ui::tool_button("Reset", replay_ui::Glyph::Reset,
                                           replay_ui::Tone::Filled, !attach_ok, reset_w))
                    d.send(EditorAction::AttachReset, 0);
                k::EndRow();
            }
            k::VGap(20);
            k::Divider();
            k::VGap(20);
            k::SectionTitle("Frame the camera", "Drag to adjust; double-click a value to type.");
            k::VGap(20);
            {
                f::Greyed inert(!attach_ok);
                const bool aim_off = !s.attach_selected || !s.attach_point || !s.paused ||
                                     s.playing || s.attach_preview || s.bone_picker || locked ||
                                     !list_ok || s.selected_camera >= list.total;
                bool aim = s.attach_lock_vertical_aim;
                if (k::Checkbox("Lock vertical aim", &aim, aim_off)) {
                    CameraPose p{};
                    p[0] = list.revision;
                    p[1] = s.selected_camera;
                    d.send(EditorAction::SetAttachVerticalAimLock, aim ? 1 : 0, &p);
                }
                k::ItemTooltip(
                    "Follow the player without tilting with aim. Detach, change this setting, then Attach here again to keep your view.");
                k::VGap(15);
                CameraPose offsets{};
                bool commit = false, active = false;
                const char* axes[]{"Forward", "L/R", "Up", "Pitch", "Yaw", "Roll"};
                for (int i = 0; i < 6; ++i)
                    offsets[i] = s.attach_offsets[i];
                auto offset = [&](int i, float indent = 0) {
                    auto& n = d.number(axes[i], s.attach_offsets[i]);
                    float v = float(n.value);
                    const float range =
                        i < 3 ? std::min(float(kAttachOffsetLimit),
                                         std::max(10.f, float(std::abs(s.attach_offsets[i])) + 10))
                              : 180.f;
                    auto opt = f::Opts();
                    opt.unclamped_entry = i < 3;
                    // bone.js slider lines: the label column ends at 74 (indented rows 14 in,
                    // label 60), track 238, the value right-aligned.
                    auto e = replay_ui::slider_line(axes[i], &v, -range, range,
                                                    i < 3 ? "%.2f" : "%.1f", 74, 238, opt, indent);
                    if (i < 3)
                        v = attach_offset_entry(v, s.attach_offsets[i]);
                    n.value = v;
                    n.active = e.active;
                    offsets[i] = v;
                    commit |= e.released;
                    active |= e.active;
                };
                for (int i = 0; i < 4; ++i) {
                    offset(i);
                    k::VGap(10);
                }
                k::VGap(5);
                k::Disclosure("Rotation and transition", &d.rotation);
                k::VGap(15);
                if (d.rotation) {
                    offset(4, 14);
                    k::VGap(10);
                    offset(5, 14);
                    k::VGap(10);
                    {
                        auto& bn = d.number("Blend in", s.source_blend);
                        float bv = float(bn.value);
                        auto be = replay_ui::slider_line("Blend in", &bv, 0, 10, "%.2f s", 74, 238,
                                                         f::Opts(f::Map::Log1p), 14);
                        bn.value = bv;
                        d.finish(bn, be, EditorAction::SetSourceBlend);
                    }
                    k::VGap(15);
                }
                if (commit && d.send(EditorAction::SetAttachOffsets, 0, &offsets)) {
                    for (int i = 0; i < 6; ++i) {
                        auto found = d.numbers.find(ImGui::GetID(axes[i]));
                        if (found != d.numbers.end())
                            found->second.pending_until = ImGui::GetTime() + 1;
                    }
                }
                {
                    auto& sn = d.number("Smooth", s.attach_smoothing);
                    float sv = float(sn.value);
                    auto se = replay_ui::slider_line("Smooth", &sv, 0, 1, "%.2f s", 74, 238);
                    sn.value = sv;
                    d.finish(sn, se, EditorAction::SetAttachSmoothing);
                }
                k::ItemTooltip(
                    "Smooth gimbal follow for bone motion, aim turns, and replay micro-skips. 0.00 s locks tightly to the bone.");
                k::VGap(15);
                k::Disclosure("Model visibility", &d.visibility);
                if (d.visibility) {
                    k::VGap(15);
                    k::BeginRow(18, 0);
                    k::HGap(14);
                    bool hide = s.attach_hide;
                    if (k::Checkbox("Hide this hero", &hide))
                        d.send(EditorAction::SetAttachHide,
                               (hide ? 1 : 0) | (s.attach_auto_clearance ? 2 : 0));
                    k::EndRow();
                    k::VGap(10);
                    k::BeginRow(18, 6);
                    k::HGap(14);
                    k::Label("Visible-model spacing");
                    k::InfoIcon(
                        "Automatic clearance is experimental; animated arms or clothing may cross the view.");
                    k::EndRow();
                    k::VGap(10);
                    const char* spacing[]{"Automatic clearance (experimental)", "Exact offset"};
                    int mode = s.attach_auto_clearance ? 0 : 1;
                    k::BeginRow(34, 0);
                    k::HGap(14);
                    if (k::Dropdown("##clearance", &mode, spacing, 2))
                        d.send(EditorAction::SetAttachHide,
                               (s.attach_hide ? 1 : 0) | (mode == 0 ? 2 : 0));
                    k::EndRow();
                }
            }
        }
    } else if (tab == 3 && studio_deck_sub_ == 2) {
        // Stage Look > Post-FX: Color & film | Lens & grain.
        f::Greyed dim(!live, !visual_live);
        draw_post_fx(d, s, true, locked);
    } else if (tab == 3 && studio_deck_sub_ == 3) {
        // Unified Studio Look > Shaders: inline ReShade uniform catalog | pinned keyframable curves.
        f::Greyed dim(!live, !visual_live);
        draw_shader_curves_page(d, s, locked);
    } else if (tab == 3) {
        // Look: Kara 810 px 2-column layout (360 + 50 + 360, look.js parity).
        {
            f::Greyed dim(!live, !visual_live);
            k::BeginColumns(50);
            auto focus_inline = [&](int index, const char* label, float label_w, float field_w) {
                char id[24];
                std::snprintf(id, sizeof(id), "##dof%d", index);
                auto& n = d.number(id, s.dof[index]);
                k::Label(label, label_w);
                auto e = f::DragField(id, &n.value, index == 10 ? .01 : 1,
                                      index == 2 || index == 6   ? -100
                                      : index == 4 || index == 8 ? 180
                                      : index == 5 || index == 9 ? 2000
                                      : index == 10              ? .5
                                                                 : 0,
                                      field_w);
                d.finish(n, e, EditorAction(unsigned(EditorAction::SetDofEnabled) + index));
            };
            auto pair_inline = [&](int a, const char* la, int b, const char* lb) {
                k::BeginRow(34, 10);
                focus_inline(a, la, 64, 98);
                k::HGap(6);
                focus_inline(b, lb, 58, 104);
                k::EndRow();
            };
            auto citadel = [&]() {
                k::SectionTitle("Citadel DOF", "Changes save to Effects at the playhead.");
                k::VGap(20);
                f::Greyed off(!s.citadel_dof_available || !s.paused || s.playing ||
                              !s.camera_count);
                bool cit_on = s.citadel_dof_enabled;
                if (k::Checkbox("Enable Citadel DOF##citadel", &cit_on)) {
                    d.send(EditorAction::SetCitadelDofEnabled, cit_on ? 1 : 0);
                    if (cit_on && s.dof[0] != 0)
                        d.send(EditorAction::SetDofEnabled, 0);
                }
                k::VGap(15);
                {
                    f::Greyed cit_fields(!s.citadel_dof_enabled);
                    {
                        auto& sn = d.number("Sensor size", s.citadel_dof_sensor);
                        float sv = float(sn.value);
                        // look.js Citadel lines: label 106, track 198, the value right-aligned.
                        auto se = replay_ui::slider_line("Sensor size", &sv, .5f, 3.f, "%.2f", 106,
                                                         198, f::Resets(1).DisabledAlpha(.4f));
                        sn.value = sv;
                        d.finish(sn, se, EditorAction::SetCitadelDofSensorSize);
                    }
                    k::VGap(15);
                    {
                        auto& fn = d.number("Focus distance###focus", s.citadel_dof_focus);
                        float fv = float(fn.value);
                        auto fe = replay_ui::slider_line("Focus distance###focus", &fv, 0.f, 10000.f,
                                                         "%.0f in", 106, 198,
                                                         f::Resets(200, f::Map::Log1p)
                                                             .DisabledAlpha(.4f));
                        fn.value = fv;
                        d.finish(fn, fe, EditorAction::SetCitadelDofFocusDistance);
                    }
                    draw_focus_target(d);
                }
            };
            const int sub = studio_deck_sub_;
            if (sub <= 0) {
                k::SectionTitle(
                    "Depth of field",
                    "Ctrl: fine | Shift: fast | Alt: snap | Double-click: type. Changes save to Effects at "
                    "the playhead.");
                k::VGap(20);
                {
                    f::Greyed off(!s.dof_available || !s.paused || s.playing || !s.camera_count);
                    bool enabled = s.dof[0] != 0 && s.dof[1] != 0 &&
                                   std::any_of(s.dof.begin() + 2, s.dof.begin() + 6,
                                               [](double v) { return v != 0; });
                    if (k::Checkbox("Enable lens DOF##lens", &enabled)) {
                        d.send(EditorAction::SetDofEnabled, enabled ? 1 : 0);
                        if (enabled && s.citadel_dof_enabled)
                            d.send(EditorAction::SetCitadelDofEnabled, 0);
                    }
                    k::VGap(15);
                    f::Greyed fields(!enabled);
                    k::Text("Focus ranges", t::text_dim);
                    k::VGap(10);
                    pair_inline(2, "Near blurry", 4, "Far crisp");
                    k::VGap(15);
                    pair_inline(3, "Near crisp", 5, "Far blurry");
                    k::VGap(15);
                    k::BeginRow(34, 10);
                    focus_inline(10, "Ground tilt", 64, 98);
                    k::EndRow();
                    k::VGap(15);
                    k::Disclosure("Focus overrides", &d.overrides);
                    if (d.overrides) {
                        k::VGap(15);
                        pair_inline(6, "Near blurry", 8, "Far crisp");
                        k::VGap(15);
                        pair_inline(7, "Near crisp", 9, "Far blurry");
                    }
                }
            } // Depth of field
            auto draw_debug_view = [&] {
                k::SectionTitle(
                    "Debug view",
                    s.stage ? "Live rendering overlay for inspecting the stage; stays active during playback and export. Visibility grid and Particle overlays make the game and exports very slow. Not saved in shots or settings, and resets to Normal when the session ends."
                            : "Live rendering overlay for inspecting the replay; stays active during playback and export. Visibility grid and Particle overlays make the game and exports very slow; Dolly pauses them while seeking. Not saved in shots or settings, and resets to Normal when the session ends.");
                k::VGap(20);
                static const char* const debug_views[kEditorDebugViewCount]{
                    "Normal",
                    "Albedo",
                    "Normals",
                    "Roughness",
                    "Lighting complexity",
                    "Fullbright",
                    "Wireframe",
                    "Objects",
                    "Materials",
                    "Detail levels (LOD)",
                    "Visibility grid",
                    "Particle overlays",
                };
                int view = int(std::min<std::uint32_t>(s.debug_view, kEditorDebugViewCount - 1));
                const bool debug_off =
                    !live || !s.debug_view_available || s.playing || locked || s.blender_exporting;
                if (k::Dropdown("##look-debug-view", &view, debug_views,
                                int(kEditorDebugViewCount), 0, debug_off))
                    d.send(EditorAction::SetDebugView, view);
            };
            if (sub < 0) {
                k::VGap(20);
                k::Divider();
                k::VGap(20);
                citadel();
            }
            if (sub != 1)
                k::NextColumn();
            if (sub == 0)
                citadel();
            if (sub != 0) {
                if (sub == 1) {
                    draw_ambient_particles("Ambient particles", false);
                    k::NextColumn();
                } else if (s.stage) {
                    draw_ambient_particles("Ambient particles", false);
                    k::VGap(20);
                    k::Divider();
                    k::VGap(20);
                } else {
                    // look.js Section / Particles: Enable particles, 20, the presets, 20, then
                    // Height / Intensity (label 86, track 228) and Despawn on ground 15 apart.
                    // Same ids and actions as draw_ambient_particles.
                    static constexpr int kPresetIds[3]{0, 5, 7};
                    static const char* const kPresetLabels[3]{"Confetti", "Frozen flakes",
                                                              "Crystals"};
                    int preset_idx = 0;
                    for (int i = 0; i < 3; ++i)
                        if (kPresetIds[i] == s.confetti_preset)
                            preset_idx = i;
                    k::SectionTitle("Particles", "Follows the rendered camera and game time.");
                    k::VGap(20);
                    check("Enable particles", s.confetti_enabled, EditorAction::SetConfettiEnabled);
                    if (!measuring)
                        ambient_particles_rect_ = last_item_rect();
                    k::VGap(20);
                    if (k::Segmented("##particle-preset", &preset_idx, kPresetLabels, 3, 0))
                        d.send(EditorAction::SetParticlePreset, kPresetIds[preset_idx]);
                    k::VGap(20);
                    {
                        f::Greyed off(!s.confetti_enabled);
                        {
                            auto& hn = d.number("Height###particle-height", s.confetti_spawn_height);
                            float hv = float(hn.value);
                            auto he = replay_ui::slider_line("Height###particle-height", &hv, 100,
                                                             1500, "%.0f u", 86, 228,
                                                             f::Opts().DisabledAlpha(.4f));
                            hn.value = hv;
                            d.finish(hn, he, EditorAction::SetConfettiSpawnHeight);
                        }
                        k::VGap(15);
                        {
                            auto& in = d.number("Intensity###particle-intensity",
                                                s.confetti_intensity);
                            float iv = float(in.value);
                            auto ie = replay_ui::slider_line("Intensity###particle-intensity", &iv,
                                                             .25f, 3.f, "%.2fx", 86, 228,
                                                             f::Resets(1, f::Map::Log)
                                                                 .DisabledAlpha(.4f));
                            in.value = iv;
                            d.finish(in, ie, EditorAction::SetParticleIntensity);
                        }
                        k::VGap(15);
                        check("Despawn on ground", s.confetti_despawn_on_ground,
                              EditorAction::SetConfettiDespawnOnGround);
                    }
                    k::VGap(20);
                    k::Divider();
                    k::VGap(20);
                }
                k::SectionTitle("Scene appearance");
                k::VGap(s.stage ? 15 : 20);
                auto scene_toggle = [&](const char* label, bool value, EditorAction action, bool off) {
                    if (k::Checkbox(label, &value, off))
                        d.send(action);
                };
                scene_toggle("Hide Citadel glow", (s.scene_appearance_flags & 1) != 0,
                             EditorAction::ToggleCitadelGlow, s.playing || locked);
                k::ItemTooltip("Hide hero, trooper, boss and health-bar glow together.");
                k::VGap(15);
                scene_toggle("Hide floating health bars", (s.scene_appearance_flags & 2) != 0,
                             EditorAction::ToggleHealthbars, s.playing || locked);
                k::ItemTooltip(s.stage ? "Hide floating unit bars with Dolly; uncheck to restore the saved values."
                                       : "Hide floating unit bars with Dolly; uncheck to restore the saved values. Replay HUD controls the hero health panel.");
                k::VGap(15);
                scene_toggle("Near player opacity fix", (s.scene_appearance_flags & 4) != 0,
                             EditorAction::NearPlayerOpacityFix, s.playing || locked);
                k::ItemTooltip("Force full opacity on near-player camera fades; uncheck to restore original fade values.");
                k::VGap(15);
                button("Clear stuck effects", EditorAction::DestroyRagdolls, 0, 0,
                       s.playing || locked);
                k::VGap(12);
                k::Disclosure("More look and Post-FX##look-more", &d.look_more_open);
                if (d.look_more_open) {
                    k::VGap(12);
                    scene_toggle("No pop-in (draw distance)", (s.scene_appearance_flags & 16) != 0,
                                 EditorAction::ToggleNoPopIn, s.playing || locked);
                    k::ItemTooltip("Disable prop fade/size-cull pop-in during cinematics; uncheck to restore original CVARs.");
                    k::VGap(10);
                    scene_toggle("Lock auto-exposure", (s.scene_appearance_flags & 32) != 0,
                                 EditorAction::ToggleAutoExposureLock, s.playing || locked);
                    k::ItemTooltip("Freeze tonemap auto-exposure adaptation (mat_tonemap_force_rate 0); uncheck to restore.");
                    k::VGap(10);
                    {
                        const bool exp_off = s.playing || locked;
                        const bool pinned = (s.scene_appearance_flags & 64) != 0 && s.exposure_pin >= 0.1;
                        auto& n = d.number("Exposure###look-exp-pin", pinned ? s.exposure_pin : 1.0);
                        float pin_v = float(n.value);
                        f::SliderOpts exp_opts = f::Resets(0.0f, exp_off);
                        exp_opts.Hard(0.0f, 4.0f);
                        exp_opts.typeFmt = "%.2f";
                        const auto edit = f::SliderLine("Exposure###look-exp-pin", &pin_v, 0.1f, 4.0f,
                                                        (pinned || n.active) ? "%.2fx" : "Auto", 74.0f,
                                                        0.0f, exp_opts);
                        n.value = pin_v;
                        n.active = edit.active;
                        if (edit.released) {
                            const double send_v = pin_v < 0.1f ? 0.0 : std::clamp(double(pin_v), 0.1, 4.0);
                            if (d.send(EditorAction::SetExposurePin, send_v))
                                n.pending_until = ImGui::GetTime() + 1.0;
                        }
                        exposure_pin_rect_ = last_item_rect();
                        k::ItemTooltip("Pin manual exposure scale (mat_tonemap_force_scale). Right-click to return to Auto.");
                    }
                    stage_map_events_rect_ = ImVec4();
                    if (s.stage) {
                        k::VGap(10);
                        const double now_s = ImGui::GetTime();
                        const bool published = (s.scene_appearance_flags & 8) != 0;
                        if (now_s >= stage_map_events_pending_until_ ||
                            published == stage_map_events_pending_value_)
                            stage_map_events_pending_until_ = 0;
                        bool paused = stage_map_events_pending_until_ ? stage_map_events_pending_value_
                                                                       : published;
                        if (k::Checkbox("Pause map events##stage-map-events", &paused,
                                        !s.ready || s.busy || locked) &&
                            !d.measuring && d.send(EditorAction::SetStageMapEvents, paused ? 1 : 0)) {
                            stage_map_events_paused_ = paused;
                            stage_map_events_pending_value_ = paused;
                            stage_map_events_pending_until_ = now_s + 1.0;
                            stage_map_events_retry_ = now_s + 1.5;
                            save_layout();
                        }
                        stage_map_events_rect_ = last_item_rect();
                    }
                    if (sub < 0) {
                        k::VGap(10);
                        post_fx::Settings pfx;
                        post_fx_runtime::panel_settings(pfx);
                        k::BeginRow(18, 8);
                        k::Disclosure("Post-processing##replay-pfx", &d.post_fx);
                        if (!d.post_fx) {
                            const std::string summary = post_fx_summary(pfx);
                            const float w = std::ceil(k::TextWidth(summary.c_str()));
                            k::Spring(w);
                            k::Text(summary.c_str(), t::text_dim, k::Role::Body, 18, w);
                        }
                        k::EndRow();
                        if (d.post_fx) {
                            k::VGap(12);
                            draw_post_fx(d, s, false, locked);
                        }
                    }
                } else {
                    exposure_pin_rect_ = ImVec4();
                    stage_map_events_rect_ = ImVec4();
                }
                k::VGap(20);
                k::Divider();
                k::VGap(20);
                draw_debug_view();
            } // Scene & FX
            k::EndColumns();
        }
    } else if (tab == 8) {
        // fx.js: two columns, 265 + 30 + 385 (the 680 px body). The prototype's Preview column holds the
        // Stage FX 3D browser here (0.9.1: hover a row to preview it live in the world).
        k::BeginColumns(30, 265);
        draw_stage_fx_browser_column(s, measuring);
        k::NextColumn();
        draw_live_fx_filter(s, locked, false);
        k::EndColumns();
    } else if (tab == 6 || tab == 10 || tab == 11) {
        auto& sandbox = d.sandbox;
        const double now = ImGui::GetTime();
        const auto scene_ptr = editor_scene_sandbox_snapshot();
        static const SceneSandboxConfig kEmptyScene{};
        const SceneSandboxConfig& scene = scene_ptr ? *scene_ptr : kEmptyScene;
        const bool scene_published = scene_ptr != nullptr;
        if (scene_published) {
            sandbox.catalog_cache.update(std::string_view(scene.cache_dir.data()), now);
            viewport_settings_load(sandbox, sandbox.catalog_cache.cache_dir());
        }
        const unsigned scene_count =
            std::min<unsigned>(scene_published ? scene.count : 0u, ss::kMaxItems);
        // Dedicated Stage side drawers (Scene=6, Library=10, Weather=11) each
        // present one page directly without the legacy 3-tab switcher row.
        const bool dedicated_side_page =
            tab == 10 || tab == 11 || (tab == 6 && !studio_hide_scene_tabs_ && rail_stage_layout());
        const bool hide_tabs = studio_hide_scene_tabs_ || dedicated_side_page;
        const int saved_page = sandbox.page;
        if (tab == 11)
            sandbox.page = 0;
        else if (tab == 10)
            sandbox.page = 1;
        else if (dedicated_side_page)
            sandbox.page = 2;
        if (!measuring) {
            if (scene_published) {
                const bool active = (scene.flags & ss::kHeaderActive) != 0;
                if (sandbox.mode_request_pending) {
                    if (active == (sandbox.mode_request != 0) ||
                        now > sandbox.mode_request_until)
                        sandbox.mode_request_pending = false;
                }
                if (!sandbox.mode_request_pending && active != sandbox.published_active) {
                    sandbox.published_active = active;
                    if (!dedicated_side_page) {
                        if (!active)
                            sandbox.page = 0;
                        else if (sandbox.page == 0)
                            sandbox.page = 1;
                    }
                }
            }
            // Shared with the viewport overlay: the same reconcile runs while
            // the drawer is shut, so its inspector opens on the live selection.
            sync_sandbox_selection(scene, scene_count, scene_published, now);
        }
        auto prewarm = [&] {
            if (measuring || sandbox.prewarm_sent || !scene_published ||
                (scene.flags & ss::kHeaderThumbs) != 0)
                return;
            if (d.send(EditorAction::SceneSandboxPrewarm, 0))
                sandbox.prewarm_sent = true;
        };
        if (!measuring && dedicated_side_page && sandbox.page != 0) {
            if (scene_published && !(scene.flags & ss::kHeaderActive) &&
                !sandbox.mode_request_pending) {
                sandbox.mode_request = 1;
                sandbox.mode_request_until = now + 1.5;
                sandbox.mode_request_pending =
                    d.send(EditorAction::SceneSandboxActive, 1);
            }
            prewarm();
        }
        // Kara's calm pro layout: one column, three equal pages. Active stays 1
        // for both Library and Scene so a drop never races the mode publication.
        {
            f::Greyed dim(!live, !visual_live);
            auto switch_page = [&](int page) {
                sandbox.page = page;
                if (page != 1) {
                    sandbox.swap_index = ~0u;
                    sandbox.swap_uid = 0;
                }
                sandbox.mode_request = page == 0 ? 0 : 1;
                sandbox.mode_request_until = now + 1.5;
                sandbox.mode_request_pending =
                    d.send(EditorAction::SceneSandboxActive, sandbox.mode_request);
                if (page != 0)
                    prewarm();
            };
            if (!hide_tabs) {
                k::BeginRow(30, 4);
                const float page_width = (k::Avail() - 2 * 4) / 3;
                if (k::Tab("Weather##scene-page", sandbox.page == 0, page_width) &&
                    sandbox.page != 0)
                    switch_page(0);
                if (k::Tab("Library##scene-page", sandbox.page == 1, page_width) &&
                    sandbox.page != 1)
                    switch_page(1);
                char scene_label[48];
                if (scene_count)
                    std::snprintf(scene_label, sizeof(scene_label), "Scene (%u)##scene-page",
                                  scene_count);
                else
                    std::snprintf(scene_label, sizeof(scene_label), "Scene##scene-page");
                if (k::Tab(scene_label, sandbox.page == 2, page_width) && sandbox.page != 2)
                    switch_page(2);
                k::EndRow();
            }
        }
        if (!hide_tabs)
            split();
        // A disclosure with Kara's dim right-hand summary, 18 px tall.
        // `keyed`: a key diamond follows the summary in the same row.
        auto disclosure_row = [&](const char* label, bool* open, const char* summary,
                                  bool keyed = false) {
            const bool changed = k::Disclosure(label, open);
            const float width = std::ceil(k::TextWidth(summary, k::Role::Small));
            k::Spring(width + (keyed ? 6 + 14 : 0));
            k::Text(summary, t::text_dim, k::Role::Small, 18, width);
            return changed;
        };
        // A Studio card overrides the page for its own draw: Swap... lives on
        // across the inspector card until the Library shelf picks a model.
        if (sandbox.page != 1 && sandbox.swap_uid && !measuring && !studio_hide_scene_tabs_) {
            sandbox.swap_index = ~0u;
            sandbox.swap_uid = 0;
        }
        if (sandbox.page == 1) {
            f::Greyed dim(!live, !visual_live);
            // The Library's whole panel (drawer or Studio card) is the one
            // cancel zone of a held tile; the scene overlay reads it.
            if (!measuring) {
                if (const ImGuiWindow* window = ImGui::GetCurrentWindow()) {
                    const ImGuiWindow* root = window->RootWindow ? window->RootWindow : window;
                    const ImVec4 rect(root->Pos.x, root->Pos.y, root->Pos.x + root->Size.x,
                                      root->Pos.y + root->Size.y);
                    if (library_rect_.z > library_rect_.x)
                        library_rect_ = ImVec4(std::min(library_rect_.x, rect.x),
                                               std::min(library_rect_.y, rect.y),
                                               std::max(library_rect_.z, rect.z),
                                               std::max(library_rect_.w, rect.w));
                    else
                        library_rect_ = rect;
                }
            }
            const sc::Catalog& catalog = sandbox.catalog_cache.catalog();
            const std::string& cache_dir = sandbox.catalog_cache.cache_dir();
            const float scale = k::Scale();
            const auto& io = ImGui::GetIO();
            char query_key[128];
            if (sandbox.source == 2)
                std::snprintf(query_key, sizeof(query_key), "C%d|%s", int(sandbox.char_filter),
                              sandbox.search);
            else
                std::snprintf(query_key, sizeof(query_key), "P%d|%s", int(sandbox.filter),
                              sandbox.search);
            if (sandbox.visible_key != query_key ||
                sandbox.visible_generation != sandbox.catalog_cache.generation()) {
                if (sandbox.source == 2) {
                    sc::search_characters(catalog, sandbox.search, sandbox.char_filter,
                                          sandbox.visible);
                } else {
                    if (sandbox.filter == sc::Filter::Characters)
                        sandbox.filter = sc::Filter::All;
                    sc::Query query;
                    query.text = sandbox.search;
                    query.filter = sandbox.filter;
                    query.exclude_characters = true;
                    sc::search(catalog, query, sandbox.visible);
                }
                sandbox.visible_key = query_key;
                sandbox.visible_generation = sandbox.catalog_cache.generation();
            }
            // If the block arrives after the click, its thumbnail flag decides
            // the one prewarm request.
            prewarm();
            // Swap mode (the prop inspector's Swap...): a click on a prop tile
            // replaces that prop's model; Cancel or Esc leaves the mode.
            const bool swapping = sandbox.swap_uid != 0 && sandbox.swap_index < scene_count &&
                                  scene.items[sandbox.swap_index].uid == sandbox.swap_uid;
            auto end_swap = [&] {
                sandbox.swap_index = ~0u;
                sandbox.swap_uid = 0;
                sandbox.page = 2;
            };
            if (sandbox.swap_uid && !swapping && scene_published && !measuring) {
                sandbox.swap_index = ~0u;
                sandbox.swap_uid = 0;
            }
            if (swapping) {
                sandbox.source = 0;
                k::SectionTitle("Swap Prop Model",
                                "Click a stock model to replace the selected prop's model.",
                                "Esc cancels");
                k::VGap(10);
                k::BeginRow(30, 8);
                if ((k::Button("Cancel##sandbox-swap-cancel", k::HUG) ||
                     ImGui::IsKeyPressed(ImGuiKey_Escape)) &&
                    !measuring)
                    end_swap();
                k::ItemTooltip("Keep the current model.");
                k::EndRow();
            } else if (!studio_hide_titles_) {
                // library.js: the prototype's (i) text.
                k::SectionTitle("Asset browser",
                                "Drag a model, character or light into the scene, or double-click "
                                "to place it. Sounds go to the timeline at the playhead.");
            }
            // library.js: the tabs start 25 under the title (the body's 20 and the list's own 5).
            if (swapping)
                k::VGap(15);
            else if (!studio_hide_titles_)
                k::VGap(25);
            // Kara underlined tabs: Props | Characters | Lights | Audio (library.js).
            {
                static const char* const kLibTabs[4]{"Props", "Characters", "Lights", "Audio"};
                int tab_idx = sandbox.source == 2 ? 1
                            : sandbox.source == 1 ? 2
                            : sandbox.source == 3 ? 3
                                                  : 0;
                if (k::UnderlineTabs("##sandbox-source-tabs", &tab_idx, kLibTabs, swapping ? 2 : 4,
                                     20.0f)) {
                    const int mapped = tab_idx == 1 ? 2 : tab_idx == 2 ? 1 : tab_idx == 3 ? 3 : 0;
                    sandbox.source = mapped;
                }
            }
            k::VGap(10);
            if (sandbox.source == 3 && !swapping) {
                // Entry C: Unified + Library Audio tab (Convos / VO / Abilities / Weapons).
                auto& sb = sandbox.sound;
                const auto bus = editor_anim_bus_snapshot();
                const double playhead_s = std::clamp(anim_panel_time(), 0.0, kAnimAudioTimeLimit);
                auto send_audio_op = [&](unsigned op, double a1 = 0.0, double a2 = 0.0,
                                         double a3 = 0.0) {
                    if (measuring)
                        return;
                    CameraPose p{};
                    p[0] = double(op);
                    p[1] = a1;
                    p[2] = a2;
                    p[3] = a3;
                    d.send(EditorAction::SceneAnimAudio, 0.0, &p);
                };
                // Lazy-load vpk_sounds.idx from the shared catalog cache dir; trigger a
                // background Python scan once if the index hasn't been written yet.
                const double now_t = ImGui::GetTime();
                if (!measuring && (!sb.catalog.loaded || now_t - sb.last_poll > 1.0)) {
                    if (!sb.catalog.loaded || now_t - sb.last_poll > 1.0) {
                        sb.last_poll = now_t;
                        const bool ok = sound_catalog::load_index(cache_dir, sb.catalog);
                        if (!ok && !sb.scan_requested) {
                            sb.scan_requested = true;
                            send_audio_op(kAnimAudioScanSounds);
                        }
                    }
                }
                // Single flat filter row: [Search quotes...] [Category v] [Hero v] (no double tab wall).
                // library.js: 34 tall, 8 apart; the dropdowns hug their value (13, value, 10, chevron, 13).
                k::BeginRow(34, 8);
                {
                    constexpr const char* kCatNames[]{"Convos", "VO", "Abilities", "Weapons"};
                    const bool heroes_listed = sb.catalog.loaded && !sb.catalog.hero_names.empty();
                    const char* hero_text =
                        heroes_listed && sb.hero_idx >= 0 &&
                                sb.hero_idx < int(sb.catalog.hero_names.size())
                            ? sb.catalog.hero_names[sb.hero_idx].c_str()
                        : heroes_listed ? sb.catalog.hero_names[0].c_str()
                                        : "All heroes";
                    const float cat_w = std::ceil(
                        k::TextWidth(kCatNames[std::clamp(sb.tab, 0, 3)], k::Role::BodyMedium) +
                        44.0f);
                    const float hero_w =
                        std::ceil(k::TextWidth(hero_text, k::Role::BodyMedium) + 44.0f);
                    k::InputField("##sound-search", sb.search, int(sizeof(sb.search)),
                                  k::Avail() - cat_w - hero_w - 16);
                    if (!sb.search[0] && !ImGui::IsItemActive()) {
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec2 min = ImGui::GetItemRectMin();
                        k::PaintText(dl, k::Role::BodyMedium, "Search quotes...",
                                     ImVec2(min.x + 13 * scale,
                                            min.y + (ImGui::GetItemRectSize().y - 18 * scale) * .5f),
                                     18, t::U32(t::text_dim));
                    }
                    const int picked_cat = f::Combo("##sound-cat", sb.tab, kCatNames, 4,
                                                    kCatNames[std::clamp(sb.tab, 0, 3)], cat_w,
                                                    false);
                    if (picked_cat >= 0 && picked_cat < 4 && picked_cat != sb.tab && !measuring) {
                        sb.tab = picked_cat;
                        sb.selected_convo = -1;
                        sb.selected_partner_group = -1;
                        sb.selected_hero_group = -1;
                        if (sb.tab == 0 && sb.hero_idx > 0 &&
                            sb.hero_idx < int(sb.catalog.hero_lowers.size())) {
                            const auto& hlo = sb.catalog.hero_lowers[sb.hero_idx];
                            for (int gi = 0; gi < int(sb.catalog.convo_heroes.size()); ++gi) {
                                if (sb.catalog.convo_heroes[gi].hero_lower == hlo) {
                                    sb.selected_hero_group = gi;
                                    break;
                                }
                            }
                        }
                    }
                    if (sb.catalog.loaded && !sb.catalog.hero_names.empty()) {
                        if (sb.hero_idx < 0 || sb.hero_idx >= int(sb.catalog.hero_names.size()))
                            sb.hero_idx = 0;
                        std::vector<const char*> ptrs;
                        ptrs.reserve(sb.catalog.hero_names.size());
                        for (const auto& h : sb.catalog.hero_names)
                            ptrs.push_back(h.c_str());
                        const int picked = f::Combo("##sound-hero", sb.hero_idx, ptrs.data(),
                                                    int(ptrs.size()), ptrs[sb.hero_idx], hero_w,
                                                    false);
                        if (picked >= 0 && picked < int(ptrs.size()) && picked != sb.hero_idx &&
                            !measuring) {
                            sb.hero_idx = picked;
                            sb.selected_convo = -1;
                            sb.selected_partner_group = -1;
                            sb.selected_hero_group = -1;
                            if (sb.tab == 0 && sb.hero_idx > 0 &&
                                sb.hero_idx < int(sb.catalog.hero_lowers.size())) {
                                const auto& hlo = sb.catalog.hero_lowers[sb.hero_idx];
                                for (int gi = 0; gi < int(sb.catalog.convo_heroes.size()); ++gi) {
                                    if (sb.catalog.convo_heroes[gi].hero_lower == hlo) {
                                        sb.selected_hero_group = gi;
                                        break;
                                    }
                                }
                            }
                        }
                    } else {
                        const char* dummy = "All heroes";
                        f::Combo("##sound-hero", 0, &dummy, 1, dummy, hero_w, true);
                    }
                }
                k::EndRow();
                k::VGap(15);

                if (!sb.catalog.loaded) {
                    k::Notice("Indexing Deadlock stock voicelines and SFX from pak01_dir.vpk...");
                    k::VGap(10);
                    if (k::Button("Refresh index##sound-rescan", k::HUG) && !measuring) {
                        sb.scan_requested = true;
                        send_audio_op(kAnimAudioScanSounds);
                    }
                } else {
                    // Rebuild filtered indices only when query/tab/hero/catalog changes.
                    char fkey[128];
                    std::snprintf(fkey, sizeof(fkey), "%d|%d|%zu|%s", sb.tab, sb.hero_idx,
                                  sb.catalog.rows.size(), sb.search);
                    if (sb.filter_key != fkey) {
                        sb.filter_key = fkey;
                        sb.filtered_convos.clear();
                        sb.filtered_rows.clear();
                        const std::string hero_lo =
                            (sb.hero_idx > 0 && sb.hero_idx < int(sb.catalog.hero_lowers.size()))
                                ? sb.catalog.hero_lowers[sb.hero_idx]
                                : std::string();
                        const auto tokens = sound_catalog::split_query(sb.search);
                        if (sb.tab == 0) {
                            for (int i = 0; i < int(sb.catalog.conversations.size()); ++i) {
                                const auto& c = sb.catalog.conversations[i];
                                if (c.row_indices.size() < 2)
                                    continue;
                                if (!hero_lo.empty() &&
                                    std::find(c.hero_lowers.begin(), c.hero_lowers.end(), hero_lo) ==
                                        c.hero_lowers.end())
                                    continue;
                                if (!tokens.empty() &&
                                    !sound_catalog::matches_tokens(c.search_lower, tokens))
                                    continue;
                                sb.filtered_convos.push_back(i);
                            }
                        } else {
                            const sound_catalog::Category want =
                                sb.tab == 1   ? sound_catalog::Category::Voicelines
                                : sb.tab == 2 ? sound_catalog::Category::Abilities
                                              : sound_catalog::Category::Weapons;
                            for (int i = 0; i < int(sb.catalog.rows.size()); ++i) {
                                const auto& r = sb.catalog.rows[i];
                                if (r.category != want)
                                    continue;
                                if (!hero_lo.empty() && r.hero_lower != hero_lo)
                                    continue;
                                if (!tokens.empty() &&
                                    !sound_catalog::matches_tokens(r.name_lower, tokens) &&
                                    !sound_catalog::matches_tokens(r.hero_lower, tokens) &&
                                    !sound_catalog::matches_tokens(r.transcript_lower, tokens))
                                    continue;
                                sb.filtered_rows.push_back(i);
                            }
                        }
                    }

                    // Kara split summary header: left = count, right = "Adds to Voice at playhead X.XX s" (or Stop chip).
                    {
                        const bool playing_now = bus && bus->audition_playing();
                        const bool has_search_hdr = (sb.search[0] != '\0');
                        const char* target_bus = (sb.tab <= 1) ? "Voice" : "SFX";
                        char left_s[64], right_s[64];
                        if (sb.tab == 0 && !has_search_hdr && sb.selected_hero_group >= 0 &&
                            sb.selected_hero_group < int(sb.catalog.convo_heroes.size()) &&
                            sb.selected_convo < 0) {
                            const auto& grp = sb.catalog.convo_heroes[sb.selected_hero_group];
                            std::snprintf(left_s, sizeof(left_s), "%zu %s \xC2\xB7 %d %s",
                                          grp.partners.size(),
                                          grp.partners.size() == 1 ? "partner" : "partners",
                                          grp.total_convos,
                                          grp.total_convos == 1 ? "convo" : "convos");
                        } else {
                            const std::size_t shown =
                                sb.tab == 0 ? sb.filtered_convos.size() : sb.filtered_rows.size();
                            const char* unit =
                                sb.tab == 0   ? (shown == 1 ? "conversation" : "conversations")
                                : sb.tab == 1 ? (shown == 1 ? "line" : "lines")
                                              : (shown == 1 ? "sound" : "sounds");
                            std::snprintf(left_s, sizeof(left_s), "%zu %s", shown, unit);
                        }
                        std::snprintf(right_s, sizeof(right_s), "Adds to %s at playhead %.2f s",
                                      target_bus, playhead_s);
                        const float rw = playing_now
                                             ? 52.0f
                                             : std::ceil(k::TextWidth(right_s, k::Role::Small));
                        k::BeginRow(18, 6);
                        k::Text(left_s, t::text_dim, k::Role::Small, 16,
                                std::max(60.0f, k::Avail() - rw - 6.0f));
                        k::Spring(rw);
                        if (playing_now) {
                            const ImRect sr = k::Place(52, 18);
                            ImGui::SetCursorScreenPos(sr.Min);
                            ImGui::InvisibleButton("##sound-top-stop", sr.GetSize());
                            const bool hov = ImGui::IsItemHovered();
                            auto* wdl = ImGui::GetWindowDrawList();
                            wdl->AddRectFilled(
                                sr.Min, sr.Max,
                                t::U32(hov ? t::button_hover : t::button_default), 4.0f * scale);
                            wdl->AddRect(sr.Min, sr.Max, t::U32(t::border_chip), 4.0f * scale, 0,
                                         1.0f);
                            const float sq = 5.0f * scale;
                            wdl->AddRectFilled(
                                ImVec2(sr.Min.x + 8 * scale, sr.Min.y + 6.5f * scale),
                                ImVec2(sr.Min.x + 8 * scale + sq, sr.Min.y + 6.5f * scale + sq),
                                t::U32(t::text_primary), 1.0f);
                            k::PaintText(wdl, k::Role::Chip, "Stop",
                                         ImVec2(sr.Min.x + 17 * scale, sr.Min.y + 2 * scale), 14,
                                         t::U32(t::text_primary));
                            if (ImGui::IsItemClicked(0) && !measuring)
                                send_audio_op(kAnimAudioAuditionSound, -1.0, -1.0);
                        } else {
                            k::Text(right_s, t::text_dim, k::Role::Small, 16, rw);
                        }
                        k::EndRow();
                    }
                    // library.js .lib-audio: the summary, 10, the well (at most 234 tall).
                    k::VGap(10);

                    // Dark recessed Kara list/script well (#0E0E0E, 1 px #29292D, r 4).
                    // 242 px (~6 x 40 px portrait rows, matching Kara library.js), taller in Level 3 script view.
                    const bool in_script_view =
                        sb.tab == 0 && sb.selected_convo >= 0 &&
                        sb.selected_convo < int(sb.catalog.conversations.size());
                    const float well_h = in_script_view ? 340.0f : 234.0f;
                    const ImRect well_box = k::Place(0, well_h);
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        well_box.Min, well_box.Max, t::U32(t::bg_field), 4.0f * scale);
                    ImGui::GetWindowDrawList()->AddRect(
                        well_box.Min, well_box.Max, t::U32(t::border_default), 4.0f * scale, 0,
                        std::max(1.0f, scale));
                    ImGui::SetCursorScreenPos(ImVec2(well_box.Min.x + scale, well_box.Min.y + scale));
                    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 4.0f * scale);
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
                    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
                    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, t::border_default);
                    ImGui::BeginChild("##sound-well",
                                      ImVec2(std::max(1.0f, well_box.GetWidth() - 2.0f * scale),
                                             std::max(1.0f, well_box.GetHeight() - 2.0f * scale)),
                                      false, ImGuiWindowFlags_None);
                    auto* dl = ImGui::GetWindowDrawList();

                    auto mini_btn = [&](const char* id, const ImRect& r, bool accent,
                                        int icon_kind, const char* tip) -> bool {
                        // icon_kind: 0 = play triangle, 1 = plus, 2 = pause bars
                        ImGui::SetCursorScreenPos(r.Min);
                        ImGui::InvisibleButton(id, r.GetSize());
                        const bool hov = ImGui::IsItemHovered();
                        const bool clk = ImGui::IsItemClicked(0);
                        const ImVec4 fill = accent ? (hov ? t::button_hover : t::button_default)
                                                   : (hov ? t::button_hover : t::bg_field_soft);
                        dl->AddRectFilled(r.Min, r.Max, t::U32(fill), 4.5f * scale);
                        if (accent)
                            dl->AddRect(r.Min, r.Max, t::U32(t::border_chip), 4.5f * scale, 0,
                                        1.0f);
                        const ImVec2 c((r.Min.x + r.Max.x) * .5f, (r.Min.y + r.Max.y) * .5f);
                        const ImU32 ink =
                            t::U32(accent || hov ? t::text_primary : t::text_muted);
                        if (icon_kind == 0) {
                            const float h = 4.0f * scale;
                            const float w = 3.6f * scale;
                            dl->AddTriangleFilled(ImVec2(c.x - w * .65f, c.y - h),
                                                  ImVec2(c.x + w, c.y),
                                                  ImVec2(c.x - w * .65f, c.y + h), ink);
                        } else if (icon_kind == 2) {
                            const float bw = 2.0f * scale;
                            const float bh = 4.2f * scale;
                            const float gx = 2.2f * scale;
                            dl->AddRectFilled(ImVec2(c.x - gx - bw * .5f, c.y - bh),
                                              ImVec2(c.x - gx + bw * .5f, c.y + bh), ink, 0.8f);
                            dl->AddRectFilled(ImVec2(c.x + gx - bw * .5f, c.y - bh),
                                              ImVec2(c.x + gx + bw * .5f, c.y + bh), ink, 0.8f);
                        } else {
                            const float a = 3.8f * scale;
                            dl->AddLine(ImVec2(c.x - a, c.y), ImVec2(c.x + a, c.y), ink,
                                        1.4f * scale);
                            dl->AddLine(ImVec2(c.x, c.y - a), ImVec2(c.x, c.y + a), ink,
                                        1.4f * scale);
                        }
                        if (hov && tip)
                            k::ShowTooltip(tip);
                        return clk && !measuring;
                    };

                    // Real Deadlock hero head portrait (22x22) matching Kara library.js .dk-lrow--portrait.
                    // Falls back to a quiet monochrome outline person glyph (never colorful letter circles).
                    auto draw_hero_avatar = [&](ImVec2 center, float size_px,
                                                const std::string& hero_key,
                                                const std::string& hero_name) {
                        ImTextureID tex = 0;
                        if (!hero_key.empty())
                            tex = k::HeroPortraitTexture(hero_key.c_str());
                        if (!tex && !hero_name.empty())
                            tex = k::HeroPortraitTexture(hero_name.c_str());
                        const float half = size_px * 0.5f;
                        const ImVec2 p0(std::round(center.x - half), std::round(center.y - half));
                        const ImVec2 p1(p0.x + std::round(size_px), p0.y + std::round(size_px));
                        if (tex) {
                            dl->AddImageRounded(tex, p0, p1, ImVec2(0, 0), ImVec2(1, 1),
                                                IM_COL32_WHITE, 4.0f * scale);
                        } else {
                            dl->AddCircleFilled(center, half, t::U32(t::bg_field_soft), 18);
                            dl->AddCircle(center, half, t::U32(t::border_default), 18, scale);
                            const ImU32 ic = t::U32(t::text_muted);
                            const float lw = std::max(1.0f, 1.2f * scale);
                            dl->AddCircle(ImVec2(center.x, center.y - 2.6f * scale), 2.7f * scale,
                                          ic, 12, lw);
                            dl->PathClear();
                            dl->PathArcTo(ImVec2(center.x, center.y + 7.2f * scale), 5.6f * scale,
                                          -2.45f, -0.69f, 10);
                            dl->PathStroke(ic, 0, lw);
                        }
                    };

                    // Compact 14 px smooth envelope waveform for conversation turn cards.
                    auto draw_turn_wave = [&](const ImRect& r, std::uint32_t seed, bool is_b,
                                              bool active_play) {
                        const float w = r.GetWidth();
                        const float h = r.GetHeight();
                        if (w < 12.0f || h < 6.0f)
                            return;
                        const float mid = (r.Min.y + r.Max.y) * .5f;
                        const float max_amp = h * .44f;
                        const ImVec4 spk_gold = t::Rgb(0xD7C27F);
                        const ImVec4 spk_silver = t::Rgb(0xB8BCC6);
                        const ImU32 env_col = t::U32(
                            active_play ? ImVec4(spk_gold.x, spk_gold.y, spk_gold.z, .46f)
                                        : (is_b ? ImVec4(spk_silver.x, spk_silver.y, spk_silver.z, .26f)
                                                : ImVec4(spk_gold.x, spk_gold.y, spk_gold.z, .24f)));
                        const ImU32 core_col = t::U32(
                            active_play ? ImVec4(spk_gold.x, spk_gold.y, spk_gold.z, .88f)
                                        : (is_b ? ImVec4(spk_silver.x, spk_silver.y, spk_silver.z, .55f)
                                                : ImVec4(spk_gold.x, spk_gold.y, spk_gold.z, .52f)));
                        const int cols = std::max(16, int(w / std::max(1.0f, 1.5f * scale)));
                        const float dx = w / float(cols);
                        for (int ci = 0; ci < cols; ++ci) {
                            const float u = float(ci) / float(std::max(1, cols - 1));
                            const float fade = std::sin(std::min(1.0f, u * 6.0f) * 1.5708f) *
                                               std::sin(std::min(1.0f, (1.0f - u) * 6.0f) * 1.5708f);
                            const float ph = u * 13.0f + float(seed % 97u) * .37f;
                            const float env =
                                (0.22f + 0.78f * std::fabs(std::sin(ph) * std::cos(ph * .41f + 1.1f))) *
                                fade;
                            const float x0 = r.Min.x + ci * dx;
                            const float x1 = std::min(r.Max.x, x0 + std::max(1.0f, dx));
                            const float a = std::max(1.0f, env * max_amp);
                            const float ac = std::max(0.6f, a * .44f);
                            dl->AddRectFilled(ImVec2(x0, mid - a), ImVec2(x1, mid + a), env_col);
                            dl->AddRectFilled(ImVec2(x0, mid - ac), ImVec2(x1, mid + ac), core_col);
                        }
                    };

                    // Word-wrap helper using Kara's Body font so turn quotes never clip buttons.
                    auto wrap_body_lines = [&](const std::string& text, float max_w_px,
                                               int max_lines) -> std::vector<std::string> {
                        std::vector<std::string> lines;
                        if (text.empty() || max_w_px <= 16.0f)
                            return lines;
                        ImFont* f = k::fonts::Get(k::Role::Body);
                        const float fpx = k::fonts::PixelSize(k::Role::Body) * scale;
                        const char* p = text.c_str();
                        const char* end = p + text.size();
                        while (p < end && int(lines.size()) < max_lines) {
                            while (p < end && *p == ' ')
                                ++p;
                            if (p >= end)
                                break;
                            const char* next = f->CalcWordWrapPositionA(fpx / f->FontSize, p, end,
                                                                        max_w_px);
                            if (next <= p)
                                next = p + 1;
                            std::string ln(p, size_t(next - p));
                            while (!ln.empty() && ln.back() == ' ')
                                ln.pop_back();
                            p = next;
                            if (int(lines.size()) == max_lines - 1 && p < end) {
                                while (p < end && *p == ' ')
                                    ++p;
                                if (p < end) {
                                    ln = sandbox_fit(ln + "...", max_w_px / scale, k::Role::Body);
                                }
                            }
                            lines.push_back(std::move(ln));
                        }
                        return lines;
                    };

                    // Vector Kara chevron helper (dir = -1 left, +1 right) — avoids raw ASCII < / >.
                    auto draw_chevron = [&](ImVec2 center, float dir, ImU32 col) {
                        const float dx = 2.4f * scale * dir;
                        const float dy = 3.6f * scale;
                        const float lw = std::max(1.1f, 1.3f * scale);
                        dl->AddLine(ImVec2(center.x - dx, center.y - dy),
                                    ImVec2(center.x + dx, center.y), col, lw);
                        dl->AddLine(ImVec2(center.x + dx, center.y),
                                    ImVec2(center.x - dx, center.y + dy), col, lw);
                    };

                    const bool has_search = (sb.search[0] != '\0');
                    const bool playing_now = bus && bus->audition_playing();

                    if (sb.tab == 0 && sb.selected_convo >= 0 &&
                        sb.selected_convo < int(sb.catalog.conversations.size())) {
                        // ===== LEVEL 3: Conversation Drill-Down (Kara headings, zero clipping) =====
                        const auto& chain = sb.catalog.conversations[sb.selected_convo];
                        const ImVec2 base = ImGui::GetCursorScreenPos();
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const float pad = 8.0f * scale;
                        const float bh = 24.0f * scale;

                        // Back button shows parent Hero name when drilled down from Character > Partner
                        std::string back_label = "Back";
                        const sound_catalog::ConvoHeroGroup* cur_hero_grp =
                            (sb.selected_hero_group >= 0 &&
                             sb.selected_hero_group < int(sb.catalog.convo_heroes.size()))
                                ? &sb.catalog.convo_heroes[sb.selected_hero_group]
                                : nullptr;
                        if (cur_hero_grp && !has_search)
                            back_label = cur_hero_grp->hero_name;
                        const float back_w = std::clamp(
                            k::TextWidth(back_label.c_str(), k::Role::Small) + 26.0f, 56.0f,
                            120.0f) *
                            scale;
                        const ImRect back_r(ImVec2(base.x + pad, base.y + pad),
                                            ImVec2(base.x + pad + back_w, base.y + pad + bh));
                        ImGui::SetCursorScreenPos(back_r.Min);
                        ImGui::InvisibleButton("##convo-back", back_r.GetSize());
                        const bool back_hov = ImGui::IsItemHovered();
                        dl->AddRectFilled(
                            back_r.Min, back_r.Max,
                            t::U32(back_hov ? t::button_hover : t::button_default),
                            4.5f * scale);
                        draw_chevron(ImVec2(back_r.Min.x + 10 * scale,
                                            (back_r.Min.y + back_r.Max.y) * .5f),
                                     -1.0f, t::U32(back_hov ? t::text_primary : t::text_muted));
                        k::PaintText(
                            dl, k::Role::Small,
                            sandbox_fit(back_label, (back_w - 22 * scale) / scale, k::Role::Small)
                                .c_str(),
                            ImVec2(back_r.Min.x + 17 * scale, back_r.Min.y + 5 * scale), 14,
                            t::U32(t::text_primary));
                        if (ImGui::IsItemClicked(0) && !measuring)
                            sb.selected_convo = -1;

                        const float add_w =
                            (k::TextWidth("Add to Voice", k::Role::Small) + 20.0f) * scale;
                        const float play_w =
                            (k::TextWidth(playing_now ? "Stop" : "Play all", k::Role::Small) +
                             (playing_now ? 28.0f : 20.0f)) *
                            scale;
                        const ImRect add_r(ImVec2(base.x + inner_w - pad - add_w, base.y + pad),
                                           ImVec2(base.x + inner_w - pad, base.y + pad + bh));
                        const ImRect play_r(ImVec2(add_r.Min.x - 5 * scale - play_w, base.y + pad),
                                            ImVec2(add_r.Min.x - 5 * scale, base.y + pad + bh));

                        ImGui::SetCursorScreenPos(play_r.Min);
                        ImGui::InvisibleButton("##convo-play-all", play_r.GetSize());
                        const bool play_hov = ImGui::IsItemHovered();
                        if (playing_now) {
                            dl->AddRectFilled(
                                play_r.Min, play_r.Max,
                                t::U32(play_hov ? t::button_hover : t::button_default),
                                4.5f * scale);
                            dl->AddRect(play_r.Min, play_r.Max, t::U32(t::border_chip),
                                        4.5f * scale, 0, 1.0f);
                            const float sq = 6.0f * scale;
                            const ImU32 stop_ink = t::U32(t::text_primary);
                            dl->AddRectFilled(
                                ImVec2(play_r.Min.x + 10 * scale, play_r.Min.y + 9 * scale),
                                ImVec2(play_r.Min.x + 10 * scale + sq,
                                       play_r.Min.y + 9 * scale + sq),
                                stop_ink, 1.0f);
                            k::PaintText(dl, k::Role::Small, "Stop",
                                         ImVec2(play_r.Min.x + 21 * scale, play_r.Min.y + 5 * scale),
                                         14, stop_ink);
                            if (ImGui::IsItemClicked(0) && !measuring)
                                send_audio_op(kAnimAudioAuditionSound, -1.0, -1.0);
                        } else {
                            dl->AddRectFilled(
                                play_r.Min, play_r.Max,
                                t::U32(play_hov ? t::button_hover : t::button_default),
                                4.5f * scale);
                            const float pw_txt = k::TextWidth("Play all", k::Role::Small) * scale;
                            k::PaintText(
                                dl, k::Role::Small, "Play all",
                                ImVec2((play_r.Min.x + play_r.Max.x - pw_txt) * .5f,
                                       play_r.Min.y + 5 * scale),
                                14, t::U32(t::text_primary));
                            if (ImGui::IsItemClicked(0) && !measuring)
                                send_audio_op(kAnimAudioAuditionSound, -1.0, double(chain.index));
                        }

                        ImGui::SetCursorScreenPos(add_r.Min);
                        ImGui::InvisibleButton("##convo-add-all", add_r.GetSize());
                        dl->AddRectFilled(
                            add_r.Min, add_r.Max,
                            t::U32(ImGui::IsItemHovered() ? t::button_hover : t::button_default),
                            4.5f * scale);
                        const float aw_txt = k::TextWidth("Add to Voice", k::Role::Small) * scale;
                        k::PaintText(
                            dl, k::Role::Small, "Add to Voice",
                            ImVec2((add_r.Min.x + add_r.Max.x - aw_txt) * .5f,
                                   add_r.Min.y + 5 * scale),
                            14, t::U32(t::text_primary));
                        if (ImGui::IsItemClicked(0) && !measuring)
                            send_audio_op(kAnimAudioDropConvo, double(chain.index), playhead_s,
                                          0.25);

                        // Kara Title + inline Convo 01 / Convo 02 switcher pills when partner has 2+ convos
                        const float title_y = base.y + pad + bh + 8 * scale;
                        const sound_catalog::ConvoPartnerGroup* cur_partner =
                            (cur_hero_grp && sb.selected_partner_group >= 0 &&
                             sb.selected_partner_group < int(cur_hero_grp->partners.size()))
                                ? &cur_hero_grp->partners[sb.selected_partner_group]
                                : nullptr;
                        float switcher_w = 0.0f;
                        if (cur_partner && cur_partner->convo_indices.size() > 1) {
                            const int n_pills = std::min(3, int(cur_partner->convo_indices.size()));
                            float rx = base.x + inner_w - pad;
                            for (int pi = n_pills - 1; pi >= 0; --pi) {
                                const int cidx = cur_partner->convo_indices[pi];
                                const auto& pc = sb.catalog.conversations[cidx];
                                const bool active_c = (cidx == sb.selected_convo);
                                const float pw =
                                    (k::TextWidth(pc.subtitle.c_str(), k::Role::Chip) + 12.0f) *
                                    scale;
                                const ImRect pr(ImVec2(rx - pw, title_y),
                                                ImVec2(rx, title_y + 19 * scale));
                                ImGui::PushID(40000 + pi);
                                ImGui::SetCursorScreenPos(pr.Min);
                                ImGui::InvisibleButton("##convo-sw", pr.GetSize());
                                const bool phov = ImGui::IsItemHovered();
                                dl->AddRectFilled(
                                    pr.Min, pr.Max,
                                    t::U32(active_c ? t::button_default
                                                    : (phov ? t::button_hover : t::bg_field)),
                                    4.0f * scale);
                                if (active_c)
                                    dl->AddRect(pr.Min, pr.Max, t::U32(t::border_chip),
                                                4.0f * scale, 0, 1.0f);
                                k::PaintText(
                                    dl, k::Role::Chip, pc.subtitle.c_str(),
                                    ImVec2(pr.Min.x + 6 * scale, pr.Min.y + 3 * scale), 13,
                                    active_c ? t::U32(t::text_primary) : t::U32(t::text_muted));
                                if (ImGui::IsItemClicked(0) && !measuring)
                                    sb.selected_convo = cidx;
                                ImGui::PopID();
                                rx -= pw + 4 * scale;
                                switcher_w += pw + 4 * scale;
                            }
                        }
                        const float title_max =
                            std::max(60.0f, (inner_w - 2 * pad - switcher_w - 6 * scale) / scale);
                        k::PaintText(
                            dl, k::Role::Title,
                            sandbox_fit(chain.speakers, title_max, k::Role::Title).c_str(),
                            ImVec2(base.x + pad, title_y), 18, t::U32(t::text_primary));
                        dl->AddLine(ImVec2(base.x + pad, title_y + 23 * scale),
                                    ImVec2(base.x + inner_w - pad, title_y + 23 * scale),
                                    t::U32(t::border_soft), 1.0f);

                        // Speaker turn cards — strict 3-band stack (header / quote / waveform)
                        float cy = title_y + 30 * scale;
                        const std::string first_hero =
                            chain.row_indices.empty()
                                ? std::string()
                                : sb.catalog.rows[chain.row_indices[0]].hero_key;
                        const float right_margin = 6.0f * scale;
                        for (int ti = 0; ti < int(chain.row_indices.size()); ++ti) {
                            const auto& turn = sb.catalog.rows[chain.row_indices[ti]];
                            const bool is_b = turn.hero_key != first_hero;
                            const float x0 = base.x + pad + (is_b ? 12.0f * scale : 0.0f);
                            const float x1 =
                                base.x + inner_w - pad - right_margin - (is_b ? 0.0f : 12.0f * scale);
                            const float card_w = std::max(80.0f, x1 - x0);
                            const float cpad = 9.0f * scale;

                            const std::string& spoken =
                                !turn.transcript.empty() ? turn.transcript : turn.name;
                            const auto q_lines =
                                wrap_body_lines(spoken, card_w - 2.0f * cpad, 3);
                            const float header_h = 24.0f * scale;
                            const float line_h = 15.5f * scale;
                            const float quote_h =
                                std::max(1, int(q_lines.size())) * line_h;
                            const float wave_h = 14.0f * scale;
                            const float card_h =
                                cpad + header_h + 4.0f * scale + quote_h + 6.0f * scale + wave_h +
                                cpad;

                            const ImVec2 bmin(x0, cy);
                            const ImVec2 bmax(x1, cy + card_h);
                            char expected_lbl[64];
                            if (turn.convo_turn > 0)
                                std::snprintf(expected_lbl, sizeof(expected_lbl), "%s %02d",
                                              turn.hero_name.c_str(), turn.convo_turn);
                            else
                                std::snprintf(expected_lbl, sizeof(expected_lbl), "%s",
                                              turn.name.c_str());
                            const bool turn_playing =
                                playing_now && bus && bus->audition_label[0] &&
                                std::strcmp(bus->audition_label, expected_lbl) == 0;
                            const ImVec4 bfill =
                                is_b ? t::bg_field_soft : t::bg_field;
                            dl->AddRectFilled(bmin, bmax, t::U32(bfill), 7.0f * scale);
                            dl->AddRect(bmin, bmax,
                                        t::U32(turn_playing ? t::text_primary : t::border_soft),
                                        7.0f * scale, 0, 1.0f);

                            // Band 1: Real hero portrait + speaker name + turn # on left, 24 px [Play][+] on right
                            const float hy = bmin.y + cpad;
                            const ImU32 spk_col =
                                t::U32(is_b ? t::Rgb(0xC8CCD6) : t::Rgb(0xD7C27F));
                            draw_hero_avatar(ImVec2(bmin.x + cpad + 9 * scale, hy + 12 * scale),
                                             18.0f * scale, turn.hero_key, turn.hero_name);
                            const float spk_x = bmin.x + cpad + 24 * scale;
                            k::PaintText(dl, k::Role::Label, turn.hero_name.c_str(),
                                         ImVec2(spk_x, hy + 3 * scale), 15, spk_col);
                            const float spk_w =
                                k::TextWidth(turn.hero_name.c_str(), k::Role::Label) * scale;
                            char tnum[16];
                            std::snprintf(tnum, sizeof(tnum), "%02d", turn.convo_turn);
                            k::PaintText(dl, k::Role::Small, tnum,
                                         ImVec2(spk_x + spk_w + 6 * scale, hy + 5 * scale),
                                         13, t::U32(t::text_muted));

                            const float bsz = 24.0f * scale;
                            const ImRect a_r(ImVec2(bmax.x - cpad - bsz, hy),
                                             ImVec2(bmax.x - cpad, hy + bsz));
                            const ImRect p_r(ImVec2(a_r.Min.x - 4 * scale - bsz, hy),
                                             ImVec2(a_r.Min.x - 4 * scale, hy + bsz));
                            ImGui::PushID(ti + 9000);
                            if (mini_btn("##tplay", p_r, turn_playing, turn_playing ? 2 : 0,
                                         turn_playing ? "Stop audition" : "Audition this turn")) {
                                if (turn_playing)
                                    send_audio_op(kAnimAudioAuditionSound, -1.0, -1.0);
                                else
                                    send_audio_op(kAnimAudioAuditionSound, double(turn.id), -1.0);
                            }
                            if (mini_btn("##tadd", a_r, true, 1,
                                         "Drop turn onto Voice lane at playhead"))
                                send_audio_op(kAnimAudioDropSound, double(turn.id), playhead_s,
                                              1.0);
                            ImGui::PopID();

                            // Band 2: Full-width spoken quote cleanly BELOW header row
                            float qy = hy + header_h + 4.0f * scale;
                            for (const auto& ln : q_lines) {
                                k::PaintText(dl, k::Role::Body, ln.c_str(),
                                             ImVec2(bmin.x + cpad, qy), 14,
                                             t::U32(t::text_primary));
                                qy += line_h;
                            }

                            // Band 3: 14 px smooth envelope waveform
                            const float wy = bmax.y - cpad - wave_h;
                            draw_turn_wave(ImRect(ImVec2(bmin.x + cpad, wy),
                                                  ImVec2(bmax.x - cpad, wy + wave_h)),
                                           std::uint32_t(turn.id * 2654435761u), is_b,
                                           turn_playing);

                            cy += card_h + 7 * scale;
                        }
                        ImGui::SetCursorScreenPos(ImVec2(base.x, cy + 4 * scale));
                        ImGui::Dummy(ImVec2(1, 1));
                    } else if (sb.tab == 0 && !has_search && sb.selected_hero_group >= 0 &&
                               sb.selected_hero_group < int(sb.catalog.convo_heroes.size())) {
                        // ===== LEVEL 2: Partner Characters for selected Hero (Kara 40 px flat portrait rows) =====
                        const auto& grp = sb.catalog.convo_heroes[sb.selected_hero_group];
                        const ImVec2 base = ImGui::GetCursorScreenPos();
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const float hdr_h = 34.0f * scale;

                        // Compact Kara breadcrumb header: [< All heroes] / Abrams
                        const float back_w =
                            (k::TextWidth("All heroes", k::Role::Small) + 24.0f) * scale;
                        const ImRect back_r(ImVec2(base.x + 8 * scale, base.y + 5 * scale),
                                            ImVec2(base.x + 8 * scale + back_w, base.y + 29 * scale));
                        ImGui::SetCursorScreenPos(back_r.Min);
                        ImGui::InvisibleButton("##hero-back", back_r.GetSize());
                        const bool back_hov = ImGui::IsItemHovered();
                        if (back_hov) {
                            dl->AddRectFilled(back_r.Min, back_r.Max, t::U32(t::button_default),
                                              4.0f * scale);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        }
                        draw_chevron(ImVec2(back_r.Min.x + 9 * scale,
                                            (back_r.Min.y + back_r.Max.y) * .5f),
                                     -1.0f, t::U32(back_hov ? t::text_primary : t::text_muted));
                        k::PaintText(dl, k::Role::Small, "All heroes",
                                     ImVec2(back_r.Min.x + 16 * scale, back_r.Min.y + 5 * scale),
                                     14, t::U32(back_hov ? t::text_primary : t::text_muted));
                        if (ImGui::IsItemClicked(0) && !measuring) {
                            sb.selected_hero_group = -1;
                            sb.selected_partner_group = -1;
                            sb.hero_idx = 0;
                        }
                        k::PaintText(dl, k::Role::Small, "/",
                                     ImVec2(back_r.Max.x + 4 * scale, back_r.Min.y + 5 * scale), 14,
                                     t::U32(t::text_dim));
                        const float htitle_x = back_r.Max.x + 14 * scale;
                        const float htitle_max =
                            std::max(40.0f, (base.x + inner_w - 10 * scale - htitle_x) / scale);
                        k::PaintText(dl, k::Role::BodyMedium,
                                     sandbox_fit(grp.hero_name, htitle_max, k::Role::BodyMedium).c_str(),
                                     ImVec2(htitle_x, base.y + 8 * scale), 18,
                                     t::U32(t::text_primary));
                        dl->AddLine(ImVec2(base.x, base.y + hdr_h - scale),
                                    ImVec2(base.x + inner_w, base.y + hdr_h - scale),
                                    t::U32(t::border_default), scale);

                        float py = base.y + hdr_h;
                        const float row_h = 40.0f * scale;
                        for (int pi = 0; pi < int(grp.partners.size()); ++pi) {
                            const auto& pg = grp.partners[pi];
                            const int first_ci = pg.convo_indices[0];
                            const ImVec2 rmin(base.x, py);
                            const ImVec2 rmax(base.x + inner_w, py + row_h);
                            ImGui::PushID(20000 + pi);
                            ImGui::SetCursorScreenPos(rmin);
                            ImGui::SetNextItemAllowOverlap();
                            ImGui::InvisibleButton("##partner-row", ImVec2(inner_w, row_h));
                            const bool hov =
                                ImGui::IsWindowHovered(
                                    ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                                ImGui::IsMouseHoveringRect(rmin, rmax, true);
                            const bool clk = ImGui::IsItemClicked(0);
                            if (hov) {
                                dl->AddRectFilled(rmin, rmax, t::U32(t::list_hover));
                                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            }
                            if (pi + 1 < int(grp.partners.size()))
                                dl->AddLine(ImVec2(rmin.x, rmax.y - scale),
                                            ImVec2(rmax.x, rmax.y - scale),
                                            t::U32(t::border_default), scale);

                            const float dcy = (rmin.y + rmax.y) * .5f;
                            draw_hero_avatar(ImVec2(rmin.x + 23 * scale, dcy), 22.0f * scale,
                                             pg.partner_key, pg.partner_name);

                            const float tx = rmin.x + 42 * scale;
                            const float tmax = (rmax.x - tx - 72 * scale) / scale;
                            k::PaintText(
                                dl, k::Role::Body,
                                sandbox_fit(pg.partner_name, tmax, k::Role::Body).c_str(),
                                ImVec2(tx, dcy - 9 * scale), 18, t::U32(t::text_primary));

                            if (hov && pg.convo_indices.size() == 1) {
                                const float bsz = 24.0f * scale;
                                const ImRect a_r(ImVec2(rmax.x - 10 * scale - bsz, dcy - bsz * .5f),
                                                 ImVec2(rmax.x - 10 * scale, dcy + bsz * .5f));
                                const ImRect p_r(ImVec2(a_r.Min.x - 4 * scale - bsz, dcy - bsz * .5f),
                                                 ImVec2(a_r.Min.x - 4 * scale, dcy + bsz * .5f));
                                bool hit_btn = false;
                                if (mini_btn("##ppplay", p_r, false, 0, "Play conversation")) {
                                    send_audio_op(kAnimAudioAuditionSound, -1.0, double(first_ci));
                                    hit_btn = true;
                                }
                                if (mini_btn("##ppadd", a_r, true, 1,
                                             "Add conversation to Voice lane at playhead")) {
                                    send_audio_op(kAnimAudioDropConvo, double(first_ci), playhead_s,
                                                  0.25);
                                    hit_btn = true;
                                }
                                if (clk && !hit_btn && !measuring &&
                                    !ImGui::IsMouseHoveringRect(p_r.Min, a_r.Max)) {
                                    sb.selected_partner_group = pi;
                                    sb.selected_convo = first_ci;
                                }
                            } else {
                                char cnt_s[16];
                                std::snprintf(cnt_s, sizeof(cnt_s), "%zu",
                                              pg.convo_indices.size());
                                const float cw = k::TextWidth(cnt_s, k::Role::Body) * scale;
                                k::PaintText(dl, k::Role::Body, cnt_s,
                                             ImVec2(rmax.x - 28 * scale - cw, dcy - 9 * scale), 18,
                                             t::U32(hov ? t::text_primary : t::text_muted));
                                draw_chevron(ImVec2(rmax.x - 14 * scale, dcy), 1.0f,
                                             t::U32(hov ? t::text_primary : t::text_muted));
                                if (clk && !measuring) {
                                    sb.selected_partner_group = pi;
                                    sb.selected_convo = first_ci;
                                }
                            }
                            ImGui::PopID();
                            py += row_h;
                        }
                        ImGui::SetCursorScreenPos(ImVec2(base.x, py));
                        ImGui::Dummy(ImVec2(1, 0));
                    } else if (sb.tab == 0 && !has_search) {
                        // ===== LEVEL 1: Characters Root (Kara library.js .dk-lrow--portrait: 40 px flat rows) =====
                        const float row_h = 40.0f * scale;
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const int total_h = int(sb.catalog.convo_heroes.size());
                        ImGuiListClipper clipper;
                        clipper.Begin(total_h, row_h);
                        while (clipper.Step()) {
                            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                                const auto& g = sb.catalog.convo_heroes[i];
                                const ImVec2 rmin = ImGui::GetCursorScreenPos();
                                const ImVec2 rmax(rmin.x + inner_w, rmin.y + row_h);
                                ImGui::PushID(10000 + i);
                                ImGui::InvisibleButton("##hero-root-row", ImVec2(inner_w, row_h));
                                const bool hov = ImGui::IsItemHovered();
                                if (hov) {
                                    dl->AddRectFilled(rmin, rmax, t::U32(t::list_hover));
                                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                                }
                                if (i + 1 < total_h)
                                    dl->AddLine(ImVec2(rmin.x, rmax.y - scale),
                                                ImVec2(rmax.x, rmax.y - scale),
                                                t::U32(t::border_default), scale);
                                const float dcy = (rmin.y + rmax.y) * .5f;
                                draw_hero_avatar(ImVec2(rmin.x + 23 * scale, dcy), 22.0f * scale,
                                                 g.hero_key, g.hero_name);
                                const float tx = rmin.x + 42 * scale;
                                char cnt_s[16];
                                std::snprintf(cnt_s, sizeof(cnt_s), "%d", g.total_convos);
                                const float cw = k::TextWidth(cnt_s, k::Role::Body) * scale;
                                const float tmax = (rmax.x - 36 * scale - cw - tx) / scale;
                                k::PaintText(dl, k::Role::Body,
                                             sandbox_fit(g.hero_name, std::max(40.0f, tmax),
                                                         k::Role::Body)
                                                 .c_str(),
                                             ImVec2(tx, dcy - 9 * scale), 18,
                                             t::U32(t::text_primary));
                                k::PaintText(dl, k::Role::Body, cnt_s,
                                             ImVec2(rmax.x - 28 * scale - cw, dcy - 9 * scale), 18,
                                             t::U32(hov ? t::text_primary : t::text_muted));
                                draw_chevron(ImVec2(rmax.x - 14 * scale, dcy), 1.0f,
                                             t::U32(hov ? t::text_primary : t::text_muted));
                                if (ImGui::IsItemClicked(0) && !measuring) {
                                    sb.selected_hero_group = i;
                                    sb.selected_partner_group = -1;
                                    sb.selected_convo = -1;
                                    for (int hi = 1; hi < int(sb.catalog.hero_lowers.size()); ++hi) {
                                        if (sb.catalog.hero_lowers[hi] == g.hero_lower) {
                                            sb.hero_idx = hi;
                                            break;
                                        }
                                    }
                                }
                                ImGui::PopID();
                            }
                        }
                    } else if (sb.tab == 0) {
                        // ===== Quote-Search Results across Conversations =====
                        const float row_h = 44.0f * scale;
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const float pad = 6.0f * scale;
                        ImGuiListClipper clipper;
                        clipper.Begin(int(sb.filtered_convos.size()), row_h + 4 * scale);
                        while (clipper.Step()) {
                            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                                const auto& c = sb.catalog.conversations[sb.filtered_convos[i]];
                                const ImVec2 rmin = ImGui::GetCursorScreenPos();
                                const ImVec2 cmin(rmin.x + pad, rmin.y + 2 * scale);
                                const ImVec2 cmax(rmin.x + inner_w - pad, rmin.y + 2 * scale + row_h);
                                ImGui::PushID(c.index);
                                ImGui::SetNextItemAllowOverlap();
                                ImGui::InvisibleButton("##convo-row",
                                                       ImVec2(inner_w, row_h + 4 * scale));
                                const bool hov =
                                    ImGui::IsWindowHovered(
                                        ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                                    ImGui::IsMouseHoveringRect(cmin, cmax, true);
                                const bool row_clicked = ImGui::IsItemClicked(0);
                                dl->AddRectFilled(
                                    cmin, cmax, t::U32(hov ? t::bg_rail_hover : t::bg_field),
                                    6.5f * scale);
                                if (hov)
                                    dl->AddRect(cmin, cmax, t::U32(t::border_default),
                                                6.5f * scale, 0, 1.0f);
                                const float text_max = (cmax.x - cmin.x - 84 * scale) / scale;
                                k::PaintText(
                                    dl, k::Role::Label,
                                    sandbox_fit(c.speakers, text_max, k::Role::Label).c_str(),
                                    ImVec2(cmin.x + 10 * scale, cmin.y + 5 * scale), 15,
                                    t::U32(t::text_primary));
                                std::string sub = c.subtitle;
                                if (!c.first_quote.empty())
                                    sub += "  \xC2\xB7  \"" + c.first_quote + "\"";
                                k::PaintText(dl, k::Role::Small,
                                             sandbox_fit(sub, text_max, k::Role::Small).c_str(),
                                             ImVec2(cmin.x + 10 * scale, cmin.y + 23 * scale), 13,
                                             t::U32(t::text_muted));
                                const float dcy = (cmin.y + cmax.y) * .5f;
                                if (hov) {
                                    const float bsz = 24.0f * scale;
                                    const ImRect a_r(
                                        ImVec2(cmax.x - 8 * scale - bsz, dcy - bsz * .5f),
                                        ImVec2(cmax.x - 8 * scale, dcy + bsz * .5f));
                                    const ImRect p_r(
                                        ImVec2(a_r.Min.x - 4 * scale - bsz, dcy - bsz * .5f),
                                        ImVec2(a_r.Min.x - 4 * scale, dcy + bsz * .5f));
                                    bool hit_btn = false;
                                    if (mini_btn("##cplay", p_r, false, 0,
                                                 "Play full conversation")) {
                                        send_audio_op(kAnimAudioAuditionSound, -1.0,
                                                      double(c.index));
                                        hit_btn = true;
                                    }
                                    if (mini_btn("##cadd", a_r, true, 1,
                                                 "Add all turns to Voice lane at playhead")) {
                                        send_audio_op(kAnimAudioDropConvo, double(c.index),
                                                      playhead_s, 0.25);
                                        hit_btn = true;
                                    }
                                    if (row_clicked && !hit_btn && !measuring &&
                                        !ImGui::IsMouseHoveringRect(p_r.Min, a_r.Max))
                                        sb.selected_convo = c.index;
                                } else {
                                    char turns_s[24];
                                    std::snprintf(turns_s, sizeof(turns_s), "%zu turns",
                                                  c.row_indices.size());
                                    const float tw =
                                        (k::TextWidth(turns_s, k::Role::Chip) + 10.0f) * scale;
                                    const ImRect pr(
                                        ImVec2(cmax.x - 8 * scale - tw, dcy - 9 * scale),
                                        ImVec2(cmax.x - 8 * scale, dcy + 9 * scale));
                                    dl->AddRectFilled(pr.Min, pr.Max, t::U32(t::button_default),
                                                      4.5f * scale);
                                    k::PaintText(dl, k::Role::Chip, turns_s,
                                                 ImVec2(pr.Min.x + 5 * scale, pr.Min.y + 3 * scale),
                                                 13, t::U32(t::text_muted));
                                    if (row_clicked && !measuring)
                                        sb.selected_convo = c.index;
                                }
                                ImGui::PopID();
                            }
                        }
                    } else {
                        // ===== Virtualized VO / Abilities / Weapons rows (with spoken quotes!) =====
                        const bool show_quotes = (sb.tab == 1);
                        const float row_h = (show_quotes ? 38.0f : 30.0f) * scale;
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const double bus_code = (sb.tab == 1) ? 1.0 : 2.0;
                        ImGuiListClipper clipper;
                        clipper.Begin(int(sb.filtered_rows.size()), row_h);
                        while (clipper.Step()) {
                            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                                const auto& r = sb.catalog.rows[sb.filtered_rows[i]];
                                const ImVec2 rmin = ImGui::GetCursorScreenPos();
                                const ImVec2 rmax(rmin.x + inner_w, rmin.y + row_h);
                                ImGui::PushID(r.id + 50000);
                                ImGui::SetNextItemAllowOverlap();
                                ImGui::InvisibleButton("##snd-row", ImVec2(inner_w, row_h));
                                const bool hov =
                                    ImGui::IsWindowHovered(
                                        ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                                    ImGui::IsMouseHoveringRect(rmin, rmax, true);
                                const bool row_dbl =
                                    ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0);
                                if (hov) {
                                    dl->AddRectFilled(
                                        ImVec2(rmin.x + 4 * scale, rmin.y + 1 * scale),
                                        ImVec2(rmax.x - 4 * scale, rmax.y - 1 * scale),
                                        t::U32(t::bg_rail_hover), 5.0f * scale);
                                } else if (i > 0) {
                                    dl->AddLine(ImVec2(rmin.x + 8 * scale, rmin.y),
                                                ImVec2(rmax.x - 8 * scale, rmin.y),
                                                t::U32(t::border_soft), 1.0f);
                                }
                                const float right_reserve =
                                    (!hov && !show_quotes && sb.hero_idx == 0)
                                        ? std::max(84.0f,
                                                   k::TextWidth(r.hero_name.c_str(),
                                                                k::Role::Small) +
                                                       22.0f)
                                        : 84.0f;
                                const float text_max =
                                    std::max(40.0f, (inner_w - right_reserve * scale) / scale);
                                if (show_quotes && !r.transcript.empty()) {
                                    const std::string q = "\"" + r.transcript + "\"";
                                    k::PaintText(
                                        dl, k::Role::BodyMedium,
                                        sandbox_fit(q, text_max, k::Role::BodyMedium).c_str(),
                                        ImVec2(rmin.x + 10 * scale, rmin.y + 4 * scale), 15,
                                        t::U32(t::text_primary));
                                    const std::string sub = r.hero_name + "  \xC2\xB7  " + r.name;
                                    k::PaintText(
                                        dl, k::Role::Small,
                                        sandbox_fit(sub, text_max, k::Role::Small).c_str(),
                                        ImVec2(rmin.x + 10 * scale, rmin.y + 20 * scale), 13,
                                        t::U32(t::text_muted));
                                } else {
                                    k::PaintText(
                                        dl, k::Role::Small,
                                        sandbox_fit(r.name, text_max, k::Role::Small).c_str(),
                                        ImVec2(rmin.x + 10 * scale,
                                               rmin.y + (row_h - 14 * scale) * .5f),
                                        14, t::U32(t::text_primary));
                                }
                                const float cy = (rmin.y + rmax.y) * .5f;
                                bool hit_btn = false;
                                if (hov) {
                                    const float bsz = 24.0f * scale;
                                    const ImRect a_r(
                                        ImVec2(rmax.x - 8 * scale - bsz, cy - bsz * .5f),
                                        ImVec2(rmax.x - 8 * scale, cy + bsz * .5f));
                                    const ImRect p_r(
                                        ImVec2(a_r.Min.x - 4 * scale - bsz, cy - bsz * .5f),
                                        ImVec2(a_r.Min.x - 4 * scale, cy + bsz * .5f));
                                    if (mini_btn("##splay", p_r, false, 0, "Audition sound")) {
                                        send_audio_op(kAnimAudioAuditionSound, double(r.id), -1.0);
                                        hit_btn = true;
                                    }
                                    if (mini_btn("##sadd", a_r, true, 1,
                                                 sb.tab == 1 ? "Add to Voice lane at playhead"
                                                             : "Add to SFX lane at playhead")) {
                                        send_audio_op(kAnimAudioDropSound, double(r.id), playhead_s,
                                                      bus_code);
                                        hit_btn = true;
                                    }
                                } else if (!show_quotes && sb.hero_idx == 0) {
                                    const float hw =
                                        k::TextWidth(r.hero_name.c_str(), k::Role::Small) * scale;
                                    k::PaintText(
                                        dl, k::Role::Small, r.hero_name.c_str(),
                                        ImVec2(rmax.x - 10 * scale - hw, cy - 7 * scale), 14,
                                        t::U32(t::text_dim));
                                }
                                if (row_dbl && !hit_btn && !measuring)
                                    send_audio_op(kAnimAudioDropSound, double(r.id), playhead_s,
                                                  bus_code);
                                ImGui::PopID();
                            }
                        }
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleColor(3);
                    ImGui::PopStyleVar(2);
                }
            } else {
            // One row: search plus Kara's flat category dropdown (hidden on Lights tab per Kara library.js).
            if (sandbox.source != 1) {
                // library.js search row: [search, fills | filter dropdown, hugs its value], 8 apart, 34 tall.
                k::BeginRow(34, 8);
                {
                    const bool chars = sandbox.source == 2;
                    const char* filter_text =
                        chars ? sc::kCharFilterLabels[std::min<std::uint32_t>(
                                    std::uint32_t(sandbox.char_filter), sc::kCharFilterCount - 1)]
                              : sc::kFilterLabels[std::min<std::uint32_t>(
                                    std::uint32_t(sandbox.filter == sc::Filter::Characters
                                                      ? sc::Filter::All
                                                      : sandbox.filter),
                                    sc::kPropFilterCount - 1)];
                    // The closed dropdown: 13, value (500 12), 10, the 8 px chevron, 13.
                    const float filter_width =
                        std::ceil(k::TextWidth(filter_text, k::Role::BodyMedium) + 44.0f);
                    k::InputField("##sandbox-search", sandbox.search, int(sizeof(sandbox.search)),
                                  k::Avail() - filter_width - 8);
                    if (!sandbox.search[0] && !ImGui::IsItemActive()) {
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec2 min = ImGui::GetItemRectMin();
                        const char* hint = sandbox.source == 2 ? "Search characters"
                                                               : "Search models";
                        k::PaintText(dl, k::Role::BodyMedium, hint,
                                     ImVec2(min.x + 13 * scale,
                                            min.y + (ImGui::GetItemRectSize().y - 18 * scale) * .5f),
                                     18, t::U32(t::text_dim));
                    }
                    k::Spring(filter_width);
                    if (chars) {
                        int cf = int(std::min<std::uint32_t>(std::uint32_t(sandbox.char_filter),
                                                             sc::kCharFilterCount - 1));
                        const int picked =
                            f::Combo("##sandbox-char-filter", cf, sc::kCharFilterLabels,
                                     int(sc::kCharFilterCount), sc::kCharFilterLabels[cf],
                                     filter_width, false);
                        if (picked >= 0 && picked < int(sc::kCharFilterCount) && !measuring)
                            sandbox.char_filter = sc::CharFilter(picked);
                    } else {
                        if (sandbox.filter == sc::Filter::Characters)
                            sandbox.filter = sc::Filter::All;
                        int filter = int(std::min<std::uint32_t>(std::uint32_t(sandbox.filter),
                                                                 sc::kPropFilterCount - 1));
                        const int picked =
                            f::Combo("##sandbox-filter", filter, sc::kFilterLabels,
                                     int(sc::kPropFilterCount), sc::kFilterLabels[filter],
                                     filter_width, false);
                        if (picked >= 0 && picked < int(sc::kPropFilterCount) && !measuring)
                            sandbox.filter = sc::Filter(picked);
                    }
                }
                k::EndRow();
                k::VGap(15);
            }
            // One flat tile: thumbnail, centered name, Kara's selected fill and
            // inset accent stroke. A press starts the drag; a double-click
            // places at the view center. A prop tile carries a favorite star in
            // its top-right corner; clicking it never starts a drag.
            auto tile = [&](const ImRect& rect, const char* label, std::string_view thumb,
                            bool selected, bool favorite, int kind, std::uint32_t id,
                            const char* place_name, std::string_view model,
                            std::string_view mod_pack = {}) {
                ImGui::PushID(int(id) + 1 + kind * 100000);
                ImGui::SetCursorScreenPos(rect.Min);
                ImGui::InvisibleButton("##sandbox-tile", rect.GetSize());
                const bool hovered = ImGui::IsItemHovered();
                if (hovered)
                    ImGui::SetMouseCursor(sandbox.drag_active ? ImGuiMouseCursor_ResizeAll
                                                              : ImGuiMouseCursor_Hand);
                const ImVec2 star_centre(rect.Max.x - 14 * scale, rect.Min.y + 14 * scale);
                const ImRect star_rect(
                    ImVec2(star_centre.x - 10 * scale, star_centre.y - 10 * scale),
                    ImVec2(star_centre.x + 10 * scale, star_centre.y + 10 * scale));
                const bool star_hover =
                    kind == 0 && hovered && ImGui::IsMouseHoveringRect(star_rect.Min, star_rect.Max);
                if (kind == 0 && !measuring && sandbox.favorite_rect.z <= sandbox.favorite_rect.x) {
                    sandbox.favorite_rect = ImVec4(star_rect.Min.x, star_rect.Min.y, star_rect.Max.x,
                                                   star_rect.Max.y);
                    sandbox.favorite_id = id;
                }
                if (star_hover && ImGui::IsMouseClicked(0)) {
                    d.send(EditorAction::SceneSandboxToggleFavorite, double(id));
                    sandbox.drag_active = false;
                } else if (swapping && kind == 0 && ImGui::IsItemClicked(0)) {
                    // Swap Prop Model: this tile's catalog id onto the prop.
                    CameraPose p{};
                    p[0] = double(id);
                    if (!measuring &&
                        d.send(EditorAction::SceneSandboxSetModel, double(sandbox.swap_index), &p))
                        end_swap();
                    sandbox.drag_active = false;
                } else if (ImGui::IsItemClicked(0)) {
                    sandbox.drag_active = true;
                    sandbox.drag_distance_override = false;
                    sandbox.drag_kind = kind;
                    sandbox.drag_id = id;
                    std::snprintf(sandbox.drag_name, sizeof(sandbox.drag_name), "%s",
                                  place_name);
                    // The live 3D preview: this model (a character in its
                    // idle pose), unturned until R / Shift+R.
                    const std::size_t length =
                        std::min(model.size(), sizeof(sandbox.drag_model) - 1);
                    if (length)
                        std::memcpy(sandbox.drag_model, model.data(), length);
                    sandbox.drag_model[length] = 0;
                    sandbox.drag_is_character = kind == 0 && sc::character_model(model);
                    sandbox.drag_yaw = 0.0f;
                }
                if (hovered && !star_hover && !swapping && ImGui::IsMouseDoubleClicked(0)) {
                    scene_send_place(d, sandbox, s,
                                     ImVec2(io.DisplaySize.x * .5f, io.DisplaySize.y * .5f), kind,
                                     id);
                    sandbox.drag_active = false;
                }
                ID3D11ShaderResourceView* texture = nullptr;
                if (!measuring && !cache_dir.empty()) {
                    texture = sc::textures::find(cache_dir, thumb);
                    if (!texture && kind == 0 &&
                        sc::textures::request_missing(cache_dir, thumb))
                        d.send(EditorAction::SceneSandboxRequestThumbnail, double(id));
                }
                ImGui::PopID();
                auto* dl = ImGui::GetWindowDrawList();
                // Kara library.js tile: 115 x 143 (#17171A footer band, flush full-bleed thumbnail,
                // radius 4, no inset container-inside-container framing).
                dl->AddRectFilled(rect.Min, rect.Max, t::U32(t::bg_field_soft), 4 * scale);
                const float thumb_h = std::min(115.0f * scale, rect.GetHeight() - 28.0f * scale);
                const ImVec2 tb_min = rect.Min;
                const ImVec2 tb_max(rect.Max.x, rect.Min.y + thumb_h);
                if (texture) {
                    dl->AddImageRounded(reinterpret_cast<ImTextureID>(texture), tb_min, tb_max,
                                        ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 4 * scale,
                                        ImDrawFlags_RoundCornersTop);
                } else {
                    // library.js .lib-tile__thumb: #26272D with the 22 px line cube (a lamp on
                    // Lights) in #8B8B93, stroke 1.2.
                    dl->AddRectFilled(tb_min, tb_max, t::U32(t::thumb_placeholder), 4 * scale,
                                      ImDrawFlags_RoundCornersTop);
                    const ImU32 ink = t::U32(t::text_dim);
                    const ImVec2 o(std::round((tb_min.x + tb_max.x) * .5f - 11 * scale),
                                   std::round((tb_min.y + tb_max.y) * .5f - 11 * scale));
                    auto at = [&](float x, float y) {
                        return ImVec2(o.x + x * scale, o.y + y * scale);
                    };
                    const float lw = 1.2f * scale;
                    if (kind == 1) {
                        dl->AddCircle(at(11, 11), 3.6f * scale, ink, 20, lw);
                        const float rays[8][4]{{11, 2.5f, 11, 4.5f},   {11, 17.5f, 11, 19.5f},
                                               {2.5f, 11, 4.5f, 11},   {17.5f, 11, 19.5f, 11},
                                               {5, 5, 6.4f, 6.4f},     {15.6f, 15.6f, 17, 17},
                                               {17, 5, 15.6f, 6.4f},   {6.4f, 15.6f, 5, 17}};
                        for (const auto& ray : rays)
                            dl->AddLine(at(ray[0], ray[1]), at(ray[2], ray[3]), ink, lw);
                    } else {
                        const ImVec2 hex[6]{at(11, 2.5f), at(19, 6.5f),  at(19, 15.5f),
                                            at(11, 19.5f), at(3, 15.5f), at(3, 6.5f)};
                        dl->AddPolyline(hex, 6, ink, ImDrawFlags_Closed, lw);
                        const ImVec2 mid[3]{at(3, 6.5f), at(11, 10.5f), at(19, 6.5f)};
                        dl->AddPolyline(mid, 3, ink, ImDrawFlags_None, lw);
                        dl->AddLine(at(11, 10.5f), at(11, 19.5f), ink, lw);
                    }
                }
                if (selected || hovered)
                    dl->AddRect(ImVec2(rect.Min.x + .5f * scale, rect.Min.y + .5f * scale),
                                ImVec2(rect.Max.x - .5f * scale, rect.Max.y - .5f * scale),
                                t::U32(t::text_dim), 4 * scale, 0, 1.0f * scale);
                const std::string fitted =
                    sandbox_fit(label, (rect.GetWidth() - 12 * scale) / scale);
                const float text_width = k::TextWidth(fitted.c_str(), k::Role::Small);
                k::PaintText(dl, k::Role::Small, fitted.c_str(),
                             ImVec2(rect.Min.x + (rect.GetWidth() - text_width * scale) * .5f,
                                    rect.Max.y - 21 * scale),
                             14, t::U32(selected || hovered ? t::text_primary : t::text_muted));
                if (kind == 0 && (favorite || hovered || star_hover)) {
                    // library.js .lib-star: a 13 px star 7 in from the corner; #A6A6A6 line (white
                    // under the mouse), filled in the mark gold #E8C879 when it is a favorite.
                    sandbox_star(dl, star_centre, 6.5f * scale,
                                 t::U32(favorite ? t::Rgb(0xE8C879)
                                                 : (star_hover ? t::text_primary : t::text_muted)),
                                 favorite, 1.0f * scale);
                }
                if (kind == 0 && !mod_pack.empty()) {
                    const float pw = std::ceil(k::TextWidth("Mod", k::Role::Chip)) + 8.0f;
                    const ImVec2 p0(std::round(tb_min.x + 4.0f * scale),
                                    std::round(tb_min.y + 4.0f * scale));
                    const ImVec2 p1(p0.x + std::round(pw * scale), p0.y + std::round(15.0f * scale));
                    dl->AddRectFilled(p0, p1, t::U32(t::Rgb(0x1B1B1E, .90f)), 3.0f * scale);
                    dl->AddRect(p0, p1, t::U32(t::border_chip), 3.0f * scale,
                                0, 1.0f);
                    k::PaintText(dl, k::Role::Chip, "Mod",
                                 ImVec2(p0.x + 4.0f * scale, p0.y + 0.5f * scale), 14,
                                 t::U32(t::text_primary));
                }
                if (hovered && !star_hover && kind == 0) {
                    // Hero bodies show their internal codename ("Holliday" ->
                    // astro) beside the clean tile label; mods show their pack.
                    const std::string alias = sc::tooltip_alias(label, model);
                    if (!alias.empty() || !mod_pack.empty()) {
                        std::string tip(label);
                        if (!alias.empty()) {
                            tip += "\nInternal name: ";
                            tip += alias;
                        }
                        if (!mod_pack.empty()) {
                            tip += "\nMod: ";
                            tip.append(mod_pack);
                        }
                        k::ShowTooltip(tip.c_str());
                    }
                }
            };
            const float tile_gap = 7;
            const float tile_height = 143;
            auto grid = [&](int count, auto&& draw_one) {
                const int rows = (count + 2) / 3;
                const float content_height =
                    rows ? rows * (tile_height + 6.0f) - 6.0f : 0;
                // Kara library.js: two full 143 px rows (292 px) before scrolling.
                const float view_height = std::min(292.f, std::max(tile_height, content_height));
                const bool scrolls = content_height > view_height + 0.5f;
                const float usable_width = k::Avail() - (scrolls ? 8.f : 0.f);
                const float tile_width = (usable_width - 2 * tile_gap) / 3;
                auto box = k::Place(0, view_height);
                ImGui::SetCursorScreenPos(box.Min);
                ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 4.0f * scale);
                ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, t::border_default);
                ImGui::BeginChild("##sandbox-grid", box.GetSize(), ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoBackground |
                                      (scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
                const ImVec2 base = ImGui::GetCursorScreenPos();
                const float row_height = (tile_height + 6.0f) * scale;
                const float scroll = ImGui::GetScrollY();
                const int first = std::max(0, int(scroll / row_height));
                const int last =
                    std::min(rows, int((scroll + box.GetHeight()) / row_height) + 1);
                for (int row = first; row < last; ++row)
                    for (int column = 0; column < 3; ++column) {
                        const int index = row * 3 + column;
                        if (index >= count)
                            break;
                        const ImVec2 min(base.x + column * (tile_width + tile_gap) * scale,
                                         base.y + row * row_height);
                        draw_one(index, ImRect(min, ImVec2(min.x + tile_width * scale,
                                                           min.y + tile_height * scale)));
                    }
                if (scrolls) {
                    ImGui::SetCursorPos(ImVec2(0, content_height * scale));
                    ImGui::Dummy(ImVec2(1, 0));
                }
                ImGui::EndChild();
                ImGui::PopStyleColor(2);
                ImGui::PopStyleVar();
            };
            if (!measuring)
                sandbox.favorite_rect = ImVec4();
            if (sandbox.source == 0 || sandbox.source == 2) {
                const int count = int(sandbox.visible.size());
                if (count) {
                    grid(count, [&](int index, const ImRect& rect) {
                        const sc::Row& row = catalog.rows[sandbox.visible[std::size_t(index)]];
                        tile(rect, row.name.c_str(), row.thumb,
                             sandbox.drag_active && sandbox.drag_kind == 0 &&
                                 sandbox.drag_id == row.id,
                             row.favorite, 0, row.id, row.name.c_str(), row.model, row.mod_pack);
                    });
                } else {
                    k::Notice(sandbox.catalog_cache.loaded()
                                  ? (sandbox.source == 2 ? "No characters match this filter."
                                                         : "No models match this search.")
                                  : "Waiting for the model catalog...",
                              t::text_dim);
                }
            } else {
                // The five light types, the volumetric plume (kPlacePlume), and
                // localized SDF fog volume (kPlaceFogVolume).
                static constexpr int kLightCount = int(sc::kLightTypeCount);
                grid(kLightCount + 2, [&](int index, const ImRect& rect) {
                    const bool plume = index == kLightCount;
                    const bool fog_vol = index == kLightCount + 1;
                    const std::uint32_t id = plume   ? ss::kPlacePlume
                                           : fog_vol ? ss::kPlaceFogVolume
                                                     : std::uint32_t(index);
                    const char* label = plume   ? "Plume"
                                      : fog_vol ? "Fog volume"
                                                : sc::kLightLabels[index];
                    tile(rect, label,
                         (plume || fog_vol) ? std::string_view{} : sc::light_thumb_relpath(id),
                         sandbox.drag_active && sandbox.drag_kind == 1 && sandbox.drag_id == id,
                         false, 1, id, label, {});
                });
            }
            // library.js .lib-place: 20 under the grid, a 1 px #29292D line, 20.
            stage_split();
            {
                char placement_detail[64];
                std::snprintf(placement_detail, sizeof(placement_detail),
                              "%s \xC2\xB7 %s", sandbox.ground ? "Surface" : "Distance",
                              sandbox.snap_grid ? "Snap 16 units" : "Snap off");
                k::BeginRow(18, 6);
                disclosure_row("Placement options", &sandbox.placement_open,
                               placement_detail);
                k::EndRow();
                if (sandbox.placement_open) {
                    // library.js: 15 under the row, then mode, Snap grid, Snap angle and Distance
                    // 10 apart.
                    k::VGap(15);
                    int pmode = sandbox.ground ? 0 : 1;
                    static const char* const kPlaceLabels[2]{"Surface", "Distance"};
                    if (k::Segmented("##sandbox-place-mode", &pmode, kPlaceLabels, 2, 0))
                        sandbox.ground = (pmode == 0);
                    k::VGap(10);
                    k::Checkbox("Snap grid (16 units)##sandbox-snap", &sandbox.snap_grid);
                    k::VGap(10);
                    k::Checkbox("Snap angle (15\xC2\xB0)##sandbox-snap", &sandbox.snap_angle);
                    if (!sandbox.ground) {
                        // 0.9.1 shows Distance only in Distance mode; kept (the prototype lists it
                        // always), last in the stack as there, label 76, track 238.
                        k::VGap(10);
                        float dist_v = float(sandbox.place_distance);
                        if (stage_slider("Distance###sandbox-place-dist", &dist_v, 48.0f, 4000.0f,
                                         "%.0f u", 76.0f, 238.0f,
                                         f::Resets(600.0f, f::Map::Log1p)).changed)
                            sandbox.place_distance = double(dist_v);
                    }
                }
            }
            }
        } else if (sandbox.page == 2) {
            f::Greyed dim(!live, !visual_live);
            const float scale = k::Scale();
            const unsigned selected_index = sandbox.selected;
            // With move keys the inspector shows (and edits from) where the
            // timeline puts the object at the Anim clock.
            SceneSandboxItem keyed_item;
            const SceneSandboxItem* item = anim_shown_item(
                selected_index < scene_count ? &scene.items[selected_index] : nullptr,
                keyed_item);
            for (auto& rect : sandbox.key_rects)
                rect = ImVec4();
            if (!studio_inspector_only_) {
            char count_detail[32];
            std::snprintf(count_detail, sizeof(count_detail), "%u / %u", scene_count,
                          unsigned(ss::kMaxItems));
            // Kara Scene objects header: Title + (i) | 4/64 + '+' menu + '...' menu (scene.js).
            {
                char compact_count[24];
                std::snprintf(compact_count, sizeof(compact_count), "%u/%u", scene_count,
                              unsigned(ss::kMaxItems));
                const float cnt_w = std::ceil(k::TextWidth(compact_count));
                const float btn_w = 28.0f;
                // scene.js .scene-actions: the count, + and ... 4 apart.
                k::BeginRow(28, 6);
                k::Text("Scene objects", t::text_primary, k::Role::Title, 18);
                k::InfoIcon("Saved with the shot. Lights and props stay out of Players matte "
                            "by default.");
                k::Spring(cnt_w + 4.0f + btn_w + 4.0f + btn_w);
                k::Text(compact_count, t::text_dim, k::Role::Body, 18, cnt_w);
                k::HGap(-2);
                if (k::Button("+##sandbox-add-menu", btn_w, k::Btn::Secondary,
                              !scene_published || scene_count >= ss::kMaxItems || !live))
                    ImGui::OpenPopup("##sandbox-add-popup");
                sandbox.header_rects[0] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                                 ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                k::ItemTooltip("Add prop, character, light, plume or fog volume.");
                k::HGap(-2);
                if (k::Button("...##sandbox-more-menu", btn_w, k::Btn::Quiet))
                    ImGui::OpenPopup("##sandbox-more-popup");
                sandbox.header_rects[1] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                                 ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                k::ItemTooltip("Save scene or clear all objects.");
                k::EndRow();

                // '+' Add popup menu.
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * scale, 6 * scale));
                ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6 * scale);
                ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_surface);
                ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
                if (ImGui::BeginPopup("##sandbox-add-popup")) {
                    const unsigned plumes = scene_plume_count(scene, scene_count);
                    const unsigned fogs = scene_fog_volume_count(scene, scene_count);
                    if (ImGui::MenuItem("Add prop (Library)")) {
                        sandbox.source = 0;
                        rail_selected_ = kRailTabLibrary;
                    }
                    if (ImGui::MenuItem("Add character (Library)")) {
                        sandbox.source = 2;
                        rail_selected_ = kRailTabLibrary;
                    }
                    if (ImGui::MenuItem("Add light (Library)")) {
                        sandbox.source = 1;
                        rail_selected_ = kRailTabLibrary;
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Add Plume", nullptr, false,
                                        plumes < ss::kMaxPlumes && scene_count < ss::kMaxItems) &&
                        !measuring) {
                        scene_send_place(d, sandbox, s,
                                         ImVec2(ImGui::GetIO().DisplaySize.x * .5f,
                                                ImGui::GetIO().DisplaySize.y * .5f),
                                         1, ss::kPlacePlume);
                    }
                    if (ImGui::MenuItem("Add Fog volume", nullptr, false,
                                        fogs < ss::kMaxFogVolumes && scene_count < ss::kMaxItems) &&
                        !measuring) {
                        scene_send_place(d, sandbox, s,
                                         ImVec2(ImGui::GetIO().DisplaySize.x * .5f,
                                                ImGui::GetIO().DisplaySize.y * .5f),
                                         1, ss::kPlaceFogVolume);
                    }
                    ImGui::EndPopup();
                }
                if (ImGui::BeginPopup("##sandbox-more-popup")) {
                    if (ImGui::MenuItem("Save scene", "Ctrl+S", false, !s.busy && !s.playing))
                        d.send(EditorAction::SaveShot, 0);
                    ImGui::PushStyleColor(ImGuiCol_Text, t::danger);
                    if (ImGui::MenuItem("Clear all...", nullptr, false, scene_count > 0)) {
                        if (d.send(EditorAction::SceneSandboxClearAll, 0))
                            clear_sandbox_override();
                    }
                    ImGui::PopStyleColor();
                    ImGui::EndPopup();
                }
                ImGui::PopStyleColor(2);
                ImGui::PopStyleVar(2);

                if (scene_published && scene_count) {
                    const ss::ShadowBudget budget =
                        ss::scene_shadow_budget(scene.items.data(), scene_count);
                    if (budget.lights) {
                        k::VGap(6);
                        shadow_budget_line(scene, scene_count, sandbox.shadow_rects[0]);
                    } else
                        sandbox.shadow_rects[0] = ImVec4();
                } else
                    sandbox.shadow_rects[0] = ImVec4();
            }
            k::VGap(20);
            if (!scene_published) {
                k::Notice("Waiting for the Scene sandbox...", t::text_muted);
            } else if (!scene_count) {
                k::Notice("Drag a prop or light into the scene to place it.", t::text_muted);
            } else {
                // Kara dk-well (#0E0E0E + 1 px #29292D, radius 4, max 187 px = 5.5 rows of 34 px).
                const float content_list_height = float(scene_count) * 34.f;
                const float list_height = std::min(187.f, content_list_height);
                const bool list_scrolls = content_list_height > list_height + 0.5f;
                const float column_width = k::Avail() - (list_scrolls ? 8.f : 2.f);
                auto well = k::Place(0, list_height + 2.0f);
                auto* wdl = ImGui::GetWindowDrawList();
                wdl->AddRectFilled(well.Min, well.Max, t::U32(t::bg_field), 4.0f * scale);
                wdl->AddRect(well.Min, well.Max, t::U32(t::border_default), 4.0f * scale, 0,
                             std::max(1.0f, scale));
                ImGui::SetCursorScreenPos(ImVec2(well.Min.x + scale, well.Min.y + scale));
                ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 4.0f * scale);
                ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, t::border_default);
                ImGui::BeginChild("##sandbox-objects",
                                  ImVec2(well.GetWidth() - 2.0f * scale, list_height * scale),
                                  ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoBackground |
                                      (list_scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
                const ImVec2 list_base = ImGui::GetCursorScreenPos();
                for (unsigned index = 0; index < scene_count; ++index) {
                    const SceneSandboxItem& placed = scene.items[index];
                    const float y_off = float(index) * 34.f * scale;
                    const ImRect row(ImVec2(list_base.x, list_base.y + y_off),
                                     ImVec2(list_base.x + column_width * scale,
                                            list_base.y + y_off + 34.f * scale));
                    ImGui::PushID(int(index));
                    const bool selected = index == selected_index;
                    const bool row_mouse = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                                           ImGui::IsMouseHoveringRect(row.Min, row.Max);
                    const bool show_acts = selected || row_mouse;

                    auto* dl = ImGui::GetWindowDrawList();
                    if (selected)
                        dl->AddRectFilled(row.Min, row.Max, t::U32(t::list_selected));
                    else if (row_mouse)
                        dl->AddRectFilled(row.Min, row.Max, t::U32(t::list_hover));
                    if (index + 1 < scene_count)
                        dl->AddLine(ImVec2(row.Min.x, row.Max.y - scale),
                                    ImVec2(row.Max.x, row.Max.y - scale),
                                    t::U32(t::border_default), scale);

                    // Hover/selected inline action buttons (Focus, Duplicate, Delete) on the right.
                    // scene.js row: padding 8 / 8; Focus, Duplicate and Delete are the kit's 28 px
                    // icon buttons (16 px glyphs, #A6A6A6, white under the mouse) flush right.
                    float right_px = row.Max.x - 8.0f * scale;
                    bool act_clicked = false;
                    if (show_acts && !measuring) {
                        const float ab = 28.0f * scale;
                        const ImRect r_del(ImVec2(right_px - ab, row.Min.y + 3 * scale),
                                           ImVec2(right_px, row.Max.y - 3 * scale));
                        right_px -= ab;
                        const ImRect r_dup(ImVec2(right_px - ab, row.Min.y + 3 * scale),
                                           ImVec2(right_px, row.Max.y - 3 * scale));
                        right_px -= ab;
                        const ImRect r_foc(ImVec2(right_px - ab, row.Min.y + 3 * scale),
                                           ImVec2(right_px, row.Max.y - 3 * scale));
                        right_px -= ab + 4 * scale;
                        // The 16 px glyph box of a button centred on `cc`: kit icon units.
                        auto g = [&](ImVec2 cc, float x, float y) {
                            return ImVec2(cc.x + (x - 8.0f) * scale, cc.y + (y - 8.0f) * scale);
                        };

                        auto mini_btn = [&](const char* bid, const ImRect& br, const char* tip,
                                            bool danger, auto&& paint_glyph) {
                            const ImGuiID gid = ImGui::GetID(bid);
                            ImGui::ItemAdd(br, gid);
                            bool h = false, hl = false;
                            const bool c = ImGui::ButtonBehavior(br, gid, &h, &hl);
                            if (h) {
                                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                                k::ShowTooltip(tip);
                            }
                            (void)danger;
                            const k::HoverPress hp = k::HoverT(gid, h, hl);
                            const ImU32 ic =
                                t::U32(t::Mix(t::text_muted, t::text_primary, hp.hover));
                            paint_glyph(ImVec2((br.Min.x + br.Max.x) * .5f,
                                               (br.Min.y + br.Max.y) * .5f),
                                        ic);
                            return c;
                        };
                        if (mini_btn("##row-foc", r_foc, "Focus camera", false, [&](ImVec2 cc, ImU32 ic) {
                                // scene.js glyph 'focus': a ring of r 4.67, its centre, four ticks.
                                dl->AddCircle(cc, 4.667f * scale, ic, 20, scale);
                                dl->AddCircleFilled(cc, 0.9f * scale, ic, 8);
                                dl->AddLine(g(cc, 8, 2), g(cc, 8, 3.333f), ic, scale);
                                dl->AddLine(g(cc, 8, 12.667f), g(cc, 8, 14), ic, scale);
                                dl->AddLine(g(cc, 12.667f, 8), g(cc, 14, 8), ic, scale);
                                dl->AddLine(g(cc, 2, 8), g(cc, 3.333f, 8), ic, scale);
                            })) {
                            d.send(EditorAction::SceneSandboxFocusCamera, index);
                            act_clicked = true;
                        }
                        if (mini_btn("##row-dup", r_dup, "Duplicate", false, [&](ImVec2 cc, ImU32 ic) {
                                // scene.js glyph 'copy': the front sheet and the corner of the back one.
                                dl->AddRect(g(cc, 4.667f, 4.667f), g(cc, 14, 14), ic, 1.778f * scale,
                                            0, scale);
                                const ImVec2 back[4]{g(cc, 2.675f, 11.158f), g(cc, 2, 10),
                                                     g(cc, 2, 3.333f), g(cc, 3.333f, 2)};
                                dl->AddPolyline(back, 4, ic, ImDrawFlags_None, scale);
                                dl->AddLine(g(cc, 3.333f, 2), g(cc, 10, 2), ic, scale);
                                dl->AddLine(g(cc, 10, 2), g(cc, 11, 2.667f), ic, scale);
                            })) {
                            d.send(EditorAction::SceneSandboxDuplicate, index);
                            act_clicked = true;
                        }
                        if (mini_btn("##row-del", r_del, "Delete", true, [&](ImVec2 cc, ImU32 ic) {
                                // kit icon 'trash': lid, can, two slots, handle.
                                dl->AddLine(g(cc, 2.667f, 4.667f), g(cc, 13.333f, 4.667f), ic, scale);
                                const ImVec2 can[4]{g(cc, 3.333f, 4.667f), g(cc, 4, 13.2f),
                                                    g(cc, 12, 13.2f), g(cc, 12.667f, 4.667f)};
                                dl->AddPolyline(can, 4, ic, ImDrawFlags_None, scale);
                                dl->AddLine(g(cc, 4.4f, 14), g(cc, 11.6f, 14), ic, scale);
                                dl->AddLine(g(cc, 6.667f, 7.333f), g(cc, 6.667f, 11.333f), ic, scale);
                                dl->AddLine(g(cc, 9.333f, 7.333f), g(cc, 9.333f, 11.333f), ic, scale);
                                const ImVec2 handle[4]{g(cc, 6, 4.667f), g(cc, 6, 2), g(cc, 10, 2),
                                                       g(cc, 10, 4.667f)};
                                dl->AddPolyline(handle, 4, ic, ImDrawFlags_None, scale);
                            })) {
                            if (d.send(EditorAction::SceneSandboxDelete, index)) {
                                clear_sandbox_override();
                                if (selected) {
                                    sandbox.selected = ~0u;
                                    sandbox.select_pending = true;
                                    sandbox.select_pending_seq = scene.sequence;
                                    sandbox.select_pending_until = now + 1;
                                }
                            }
                            act_clicked = true;
                        }
                    }

                    const ImRect body_hit(row.Min, ImVec2(right_px, row.Max.y));
                    const ImGuiID row_id = ImGui::GetID("##sandbox-object");
                    ImGui::ItemAdd(body_hit, row_id);
                    bool hovered = false, held = false;
                    const bool pressed = !measuring && !act_clicked &&
                                         ImGui::ButtonBehavior(body_hit, row_id, &hovered, &held,
                                                               ImGuiButtonFlags_PressedOnClickRelease |
                                                                   ImGuiButtonFlags_PressedOnDoubleClick);
                    const ImVec2 eye_centre(row.Min.x + 14 * scale,
                                            (row.Min.y + row.Max.y) * .5f);
                    const float eye_dx = ImGui::GetIO().MousePos.x - eye_centre.x;
                    const float eye_dy = ImGui::GetIO().MousePos.y - eye_centre.y;
                    const bool eye_hover = hovered && eye_dx * eye_dx + eye_dy * eye_dy <=
                                                        (12 * scale) * (12 * scale);
                    ss::Item shown_placed_buf{};
                    const ss::Item& shown_placed = *anim_shown_item(&placed, shown_placed_buf);
                    if (pressed) {
                        if (eye_hover) {
                            const std::uint32_t eff = sandbox.effective_flags(shown_placed, now);
                            const bool make_visible = (eff & ss::kRowVisible) == 0;
                            const double word = scene_flag_word(
                                placed, make_visible, (eff & ss::kRowShadows) != 0,
                                (eff & ss::kRowPlayers) != 0, (eff & ss::kRowVolumetricFog) != 0);
                            CameraPose p{};
                            p[0] = word;
                            if (d.send(EditorAction::SceneSandboxSetFlags, index, &p))
                                sandbox.set_pending_flags(placed.uid, std::uint32_t(word), now);
                        } else {
                            sandbox.selected = index;
                            sandbox.select_pending = true;
                            sandbox.select_pending_seq = 0;
                            sandbox.select_pending_until = now + 1;
                            if (placed.rig())
                                d.rig_last_char_uid = placed.uid;
                            d.send(EditorAction::SceneSandboxSelect, index);
                        }
                    }
                    const bool visible_now = shown_placed.visible();
                    dl->AddCircle(eye_centre, 6 * scale,
                                  t::U32(eye_hover ? t::text_primary : t::icon_disabled), 16,
                                  1.0f * scale);
                    if (visible_now)
                        dl->AddCircleFilled(eye_centre, 3 * scale,
                                            t::U32(eye_hover ? t::text_primary : t::text_muted),
                                            12);
                    else
                        dl->AddLine(ImVec2(eye_centre.x - 4 * scale, eye_centre.y + 4 * scale),
                                    ImVec2(eye_centre.x + 4 * scale, eye_centre.y - 4 * scale),
                                    t::U32(t::text_dim), scale);
                    const bool tinted_vol = placed.plume() || placed.fog_volume();
                    const char* type = placed.is_light       ? sc::light_label(placed.light_type)
                                       : placed.plume()      ? "Plume"
                                       : placed.fog_volume() ? "Fog"
                                       : placed.rig()        ? "Character"
                                                             : "Prop";
                    const float type_width = std::ceil(k::TextWidth(type, k::Role::Small));
                    const float avail_name_w = (right_px - (row.Min.x + 28 * scale)) / scale -
                                               (show_acts ? 4.0f : type_width + 16.0f);
                    const std::string name =
                        sandbox_fit(placed.name[0] ? placed.name
                                                   : (placed.is_light       ? "Light"
                                                      : placed.plume()      ? "Plume"
                                                      : placed.fog_volume() ? "Fog volume"
                                                                            : "Prop"),
                                    std::max(24.0f, avail_name_w), k::Role::BodyMedium);
                    k::PaintText(dl, k::Role::BodyMedium, name.c_str(),
                                 ImVec2(row.Min.x + 28 * scale, row.Min.y + 9 * scale), 16,
                                 t::U32(selected ? t::text_primary : t::text_muted));
                    if (!show_acts) {
                        if (tinted_vol)
                            dl->AddCircleFilled(
                                ImVec2(row.Max.x - (type_width + 18) * scale, row.Min.y + 17 * scale),
                                3.5f * scale,
                                t::U32(ImVec4(std::clamp(shown_placed.color[0], 0.0f, 1.0f),
                                              std::clamp(shown_placed.color[1], 0.0f, 1.0f),
                                              std::clamp(shown_placed.color[2], 0.0f, 1.0f), 1)),
                                12);
                        k::PaintText(dl, k::Role::Small, type,
                                     ImVec2(row.Max.x - (type_width + 8) * scale,
                                            row.Min.y + 10 * scale),
                                     14, t::U32(t::text_dim));
                    }
                    ImGui::PopID();
                }
                if (list_scrolls) {
                    ImGui::SetCursorPosY(content_list_height * scale);
                    ImGui::Dummy(ImVec2(1, 0));
                }
                ImGui::EndChild();
                ImGui::PopStyleColor(2);
                ImGui::PopStyleVar();
            }
            // scene.js: the divider between the two sections in the field stroke, 20 above and below.
            stage_split();
            } // !studio_inspector_only_
            if (!item) {
                k::Notice("Select an object to edit it.", t::text_muted);
            } else {
                if (sandbox.mirror_uid != item->uid) {
                    sandbox.mirror_uid = item->uid;
                    sandbox.pose_editing = false;
                    sandbox.color_editing = false;
                    sandbox.pose_pending_until = -1;
                    sandbox.color_pending_until = -1;
                    for (auto& entry : d.numbers)
                        if (!entry.second.active) {
                            entry.second.pending_until = 0;
                            entry.second.streaming = false;
                        }
                }
                if (!sandbox.pose_editing && now > sandbox.pose_pending_until) {
                    for (int axis = 0; axis < 3; ++axis) {
                        sandbox.pose[axis] = item->position[axis];
                        sandbox.pose[axis + 3] = item->angles[axis];
                    }
                    sandbox.pose[6] = item->scale;
                }
                if (!sandbox.color_editing && now > sandbox.color_pending_until)
                    for (int axis = 0; axis < 3; ++axis)
                        sandbox.color[axis] = item->color[axis];
                sandbox.pose_editing = false;
                sandbox.color_editing = false;
                auto transform = [&](const char* label, double published, float low, float high,
                                     const char* fmt, int slot,
                                     f::SliderOpts opt = f::SliderOpts{}) {
                    auto& n = d.scene_number(label, published);
                    float value = float(n.value);
                    // scene.js slider: labelWidth 76 + 10, trackWidth 220.
                    auto e = stage_slider(label, &value, low, high, fmt, 86, 220, opt);
                    if (opt.unclamped_entry && slot < 3)
                        value = ss::position_entry(value, n.value);
                    n.value = value;
                    n.active = e.active;
                    sandbox.pose[slot] = value;
                    sandbox.pose_editing |= e.active;
                    if ((e.changed || e.released) && !measuring &&
                        (e.released || now - sandbox.pose_sent_at >= 0.03)) {
                        CameraPose p{};
                        for (int axis = 0; axis < 7; ++axis)
                            p[axis] = sandbox.pose[axis];
                        if (d.send(EditorAction::SceneSandboxTransform, selected_index, &p)) {
                            sandbox.pose_sent_at = now;
                            sandbox.pose_pending_until = now + 0.6;
                            n.streaming = true;
                            n.pending_until = now + 0.6;
                            // The inspector's pose is authoritative again.
                            clear_sandbox_override();
                        }
                    }
                };
                // Position X / Y / Z: the fine track around the published
                // value, typed / scrubbed entry up to the wire limit.
                auto position_slider = [&](const char* label, double published, int slot) {
                    const ss::PositionSliderSpan span = ss::position_slider_span(published);
                    f::SliderOpts opt = f::Snaps(16);
                    opt.unclamped_entry = true;
                    transform(label, published, span.low, span.high, "%.1f", slot, opt);
                };
                // Drop to ground: the viewport lands the object on the map
                // floor right below it (else the live depth surface there) in
                // one SceneSandboxTransform; with neither nothing moves.
                auto drop_to_ground_row = [&] {
                    const float width = std::ceil(k::TextWidth("Drop to ground")) + 26;
                    k::VGap(6);
                    k::BeginRow(30, 6);
                    k::Spring(width);
                    if (k::Button("Drop to ground##sandbox-drop-ground", width,
                                  k::Btn::Secondary) &&
                        !measuring)
                        sandbox.drop_to_surface_req = true;
                    float floor_z = 0.0f;
                    const bool baked = weather_runtime::ground_height_at(
                        item->position[0], item->position[1], item->position[2] + 64.0f, floor_z);
                    k::ItemTooltip(baked ? "Land it on the map floor right below it, in one undo "
                                           "step (End or Shift+D in the viewport)."
                                         : "Land it on the surface right below it using the live "
                                           "scene depth, in one undo step (End or Shift+D). "
                                           "Nothing moves when no floor is found.");
                    k::EndRow();
                };
                auto param = [&](const char* label, double published, float low, float high,
                                 const char* fmt, EditorAction action,
                                 f::SliderOpts opt = f::SliderOpts{}) {
                    auto& n = d.scene_number(label, published);
                    float value = float(n.value);
                    auto e = stage_slider(label, &value, low, high, fmt, 86, 220, opt);
                    n.value = value;
                    n.active = e.active;
                    if ((e.changed || e.released) && !measuring &&
                        (e.released || now - n.sent_at >= 0.03)) {
                        CameraPose p{};
                        p[0] = n.value;
                        if (d.send(action, selected_index, &p)) {
                            n.sent_at = now;
                            n.streaming = true;
                            n.pending_until = now + 0.6;
                        }
                    }
                };
                const std::uint32_t eff_flags = sandbox.effective_flags(*item, now);
                const bool eff_visible = (eff_flags & ss::kRowVisible) != 0;
                const bool eff_shadows = (eff_flags & ss::kRowShadows) != 0;
                const bool eff_players = (eff_flags & ss::kRowPlayers) != 0;
                const bool eff_fog = (eff_flags & ss::kRowVolumetricFog) != 0;
                const bool eff_attach_cam = (eff_flags & ss::kRowAttachCamera) != 0;
                const bool eff_natural_falloff = (eff_flags & ss::kRowNaturalFalloff) != 0;
                auto send_flags_all = [&](bool visible, bool shadows, bool players, bool fog,
                                          bool attach_cam, bool natural_falloff) {
                    const double word = scene_flag_word(*item, visible, shadows, players, fog,
                                                        attach_cam, natural_falloff);
                    CameraPose p{};
                    p[0] = word;
                    if (d.send(EditorAction::SceneSandboxSetFlags, selected_index, &p))
                        sandbox.set_pending_flags(item->uid, std::uint32_t(word), now);
                };
                auto send_flags_ex = [&](bool visible, bool shadows, bool players, bool fog) {
                    send_flags_all(visible, shadows, players, fog, eff_attach_cam,
                                   eff_natural_falloff);
                };
                auto send_flags = [&](bool visible, bool shadows, bool players) {
                    send_flags_ex(visible, shadows, players, eff_fog);
                };
                char kind_detail[32];
                std::snprintf(kind_detail, sizeof(kind_detail), "%s",
                              item->is_light       ? sc::light_label(item->light_type)
                              : item->plume()      ? "Volumetric plume"
                              : item->fog_volume() ? "Localized fog volume"
                              : item->rig()        ? (scene_sandbox_runtime::rig_info(item->uid)
                                                          ? "Character \xC2\xB7 Rig"
                                                          : "Character")
                                                   : "Prop");
                const std::string inspector_title =
                    sandbox_fit(item->name[0]        ? item->name
                                : item->is_light     ? "Light"
                                : item->plume()      ? "Plume"
                                : item->fog_volume() ? "Fog volume"
                                                     : "Prop",
                                k::Avail() - 80, k::Role::Title);
                if (!studio_hide_titles_) {
                    k::SectionTitle(inspector_title.c_str(),
                                    item->is_light || item->plume() || item->fog_volume()
                                        ? "Drawn by Dolly and saved with the shot."
                                        : "Places the stock model in the scene.");
                    k::VGap(20);
                }
                {
                    static const char* const kToolLabels[3]{"Move", "Rotate", "Scale"};
                    int tool_i = std::clamp(sandbox.tool, 0, 2);
                    if (k::Segmented("##sandbox-tool", &tool_i, kToolLabels, 3, 0))
                        sandbox.tool = tool_i;
                }
                k::VGap(10);
                // Kara Dec 18 (scene.js:11-12): [Aim from camera (Primary fill)] [Drop to ground (Secondary hug)].
                k::BeginRow(34, 8);
                {
                    const auto aim_poses = editor_scene_rig_snapshot();
                    const rig::Pose* aim_pose =
                        aim_poses ? aim_poses->find(item->uid) : nullptr;
                    const bool aim_held = aim_pose && aim_pose->attach.active();
                    const float drop_w = std::ceil(k::TextWidth("Drop to ground", k::Role::BodyMedium)) + 32.0f;
                    if (k::Button("Aim from camera##sandbox-aim", -(drop_w + 8.0f), k::Btn::Primary,
                                  aim_held)) {
                        if (d.send(EditorAction::SceneSandboxAimFromCamera, selected_index,
                                   &s.pose))
                            clear_sandbox_override();
                    }
                    k::ItemTooltip(
                        aim_held         ? "Held props follow their character's bone; adjust their "
                                           "bone-local offset with the sliders or 3D gizmo."
                        : item->plume()  ? "Moves the plume to the camera and points its jet "
                                           "along the current view."
                        : item->is_light ? "Moves the light to the camera and points it along "
                                           "the current view, so a spot, barn or directional "
                                           "light shines where you are looking."
                                         : "Moves the prop to the camera and keeps the current "
                                           "view angles, so it frames exactly what you see.");
                    if (k::Button("Drop to ground##sandbox-drop-ground-top", drop_w,
                                  k::Btn::Secondary, aim_held) &&
                        !measuring)
                        sandbox.drop_to_surface_req = true;
                    k::ItemTooltip("Land on the floor or surface right below it (End or Shift+D).");
                }
                k::EndRow();
                if (item->is_light) {
                    k::VGap(8);
                    k::BeginRow(30, 8);
                    const bool piloting = sandbox.pilot_light_uid == item->uid;
                    if (k::Button(piloting ? "Exit pilot light##sandbox-pilot"
                                           : "Pilot light##sandbox-pilot",
                                  k::Avail(), k::Btn::Secondary,
                                  eff_attach_cam || s.playing) &&
                        !measuring) {
                        if (piloting) {
                            CameraPose commit = s.pose;
                            commit[6] = double(item->scale);
                            d.send(EditorAction::SceneSandboxTransform, selected_index, &commit);
                            sandbox.pilot_light_uid = 0;
                            sandbox.pilot_light_index = ~0u;
                            clear_sandbox_override();
                        } else {
                            sandbox.pilot_light_uid = item->uid;
                            sandbox.pilot_light_index = selected_index;
                            sandbox.pilot_light_scale = item->scale;
                            d.send(EditorAction::SceneSandboxFocusCamera, selected_index);
                        }
                    }
                    k::ItemTooltip(
                        eff_attach_cam
                            ? "Camera-mounted lights already follow the camera."
                            : (piloting
                                   ? "Commit the piloted light position (one Undo step) and exit Pilot mode."
                                   : "Drive this light live with free-cam fly/orbit controls (RMB fly or WASD). Press Esc or click again to commit."));
                    k::EndRow();
                }
                k::VGap(15);
                if (item->is_light) {
                    static const char* const types[]{"Spot", "Omni", "Barn", "Directional",
                                                     "Ortho"};
                    constexpr std::uint32_t wire[] = {ss::kWireSpot, ss::kWireOmni, ss::kWireBarn,
                                                      ss::kWireDirectional, ss::kWireOrtho};
                    int type = 0;
                    for (int index = 0; index < 5; ++index)
                        if (wire[index] == item->light_type)
                            type = index;
                    if (row_dropdown("Light type", "##sandbox-type", &type, types, 5, false, 0,
                                     76)) {
                        CameraPose p{};
                        p[0] = wire[type];
                        d.send(EditorAction::SceneSandboxSetLightType, selected_index, &p);
                    }
                    k::VGap(10);
                    // Colour: a clickable swatch (#HEX) opens Kara's compact HSV
                    // popup, and four cinematic temperature dots commit at once
                    // (the same Planckian locus as the Temp slider below).
                    static const auto temperatures = [] {
                        constexpr double kelvins[4] = {2800.0, 3400.0, 5600.0, 7500.0};
                        std::array<ImVec4, 4> out{};
                        for (int preset = 0; preset < 4; ++preset) {
                            double rgb[3];
                            ss::kelvin_to_rgb(kelvins[preset], rgb);
                            out[std::size_t(preset)] =
                                ImVec4(float(rgb[0]), float(rgb[1]), float(rgb[2]), 1);
                        }
                        return out;
                    }();
                    static const char* const temperature_labels[4] = {"2800K", "3400K", "5600K",
                                                                      "7500K"};
                    static const char* const temperature_names[4] = {
                        "Warm 2800K", "Tungsten 3400K", "Daylight 5600K", "Cool 7500K"};
                    auto send_colour = [&](const double colour[3]) -> bool {
                        CameraPose p{};
                        for (int channel = 0; channel < 3; ++channel)
                            p[channel] = colour[channel];
                        if (d.send(EditorAction::SceneSandboxSetColor, selected_index, &p)) {
                            sandbox.color_editing = true;
                            sandbox.color_pending_until = now + 1;
                            return true;
                        }
                        return false;
                    };
                    k::BeginRow(34, 6);
                    k::Label("Colour", 76);
                    {
                        const ImRect swatch = k::Place(96, 34);
                        ImGui::SetCursorScreenPos(swatch.Min);
                        const ImGuiID swatch_id = ImGui::GetID("##sandbox-color-swatch");
                        ImGui::ItemAdd(swatch, swatch_id);
                        bool swatch_hovered = false, swatch_held = false;
                        const bool swatch_pressed =
                            !measuring && ImGui::ButtonBehavior(swatch, swatch_id,
                                                                &swatch_hovered, &swatch_held);
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec4 fill(
                            float(std::clamp(sandbox.color[0], 0.0, 1.0)),
                            float(std::clamp(sandbox.color[1], 0.0, 1.0)),
                            float(std::clamp(sandbox.color[2], 0.0, 1.0)), 1);
                        dl->AddRectFilled(swatch.Min, swatch.Max, t::U32(t::bg_field), 6 * scale);
                        dl->AddRect(ImVec2(swatch.Min.x + .5f * scale,
                                           swatch.Min.y + .5f * scale),
                                    ImVec2(swatch.Max.x - .5f * scale,
                                           swatch.Max.y - .5f * scale),
                                    t::U32(swatch_hovered ? t::text_muted : t::border_default),
                                    6 * scale, 0, scale);
                        const ImVec2 chip0(swatch.Min.x + 8 * scale, swatch.Min.y + 9 * scale);
                        const ImVec2 chip1(chip0.x + 16 * scale, chip0.y + 16 * scale);
                        dl->AddRectFilled(chip0, chip1, t::U32(fill), 3 * scale);
                        dl->AddRect(chip0, chip1, IM_COL32(255, 255, 255, 64), 3 * scale, 0, scale);
                        char hex[16];
                        std::snprintf(hex, sizeof(hex), "%02X%02X%02X",
                                      int(std::lround(std::clamp(sandbox.color[0], 0.0, 1.0) *
                                                      255.0)),
                                      int(std::lround(std::clamp(sandbox.color[1], 0.0, 1.0) *
                                                      255.0)),
                                      int(std::lround(std::clamp(sandbox.color[2], 0.0, 1.0) *
                                                      255.0)));
                        k::PaintText(dl, k::Role::Small, hex,
                                     ImVec2(swatch.Min.x + 30 * scale,
                                            swatch.Min.y + 9 * scale),
                                     16, t::U32(t::text_primary));
                        if (swatch_pressed)
                            ImGui::OpenPopup("##sandbox-color-popup");
                        if (swatch_hovered)
                            k::ShowTooltip("Pick a light colour");
                        // Kara's popup: an elevated surface with a crisp 1 px
                        // border, so it separates cleanly from the drawer. It
                        // opens below the swatch, or above it near the bottom so
                        // it never clips off-screen.
                        constexpr float kPopupWidth = 242;  // picker + presets
                        constexpr float kPopupHeight = 322; // full picker stack
                        const float popup_w = (kPopupWidth + 20) * scale;
                        const float popup_h = kPopupHeight * scale;
                        float popup_x = swatch.Min.x;
                        float popup_y = swatch.Max.y + 6 * scale;
                        const ImVec2 display = ImGui::GetIO().DisplaySize;
                        if (popup_y + popup_h > display.y - 4 * scale)
                            popup_y = std::max(4 * scale, swatch.Min.y - 6 * scale - popup_h);
                        if (popup_x + popup_w > display.x - 4 * scale)
                            popup_x = std::max(4 * scale, display.x - popup_w - 4 * scale);
                        ImGui::SetNextWindowPos(ImVec2(popup_x, popup_y));
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                            ImVec2(10 * scale, 10 * scale));
                        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                            ImVec2(6 * scale, 6 * scale));
                        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * scale);
                        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
                        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
                        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
                        const bool popup_open =
                            ImGui::BeginPopup("##sandbox-color-popup");
                        if (!measuring)
                            sandbox_color_popup_ = popup_open;
                        if (popup_open) {
                            // Keep an open picker authoritative so holding it
                            // open never snaps back on the 1 s pending window.
                            sandbox.color_editing = true;
                            // Keep a measured popup inside the stage even when the
                            // estimate above was short.
                            const ImVec2 popup_size = ImGui::GetWindowSize();
                            const ImVec2 popup_pos = ImGui::GetWindowPos();
                            if (popup_size.y > 0 &&
                                popup_pos.y + popup_size.y > display.y - 4 * scale)
                                ImGui::SetWindowPos(ImVec2(
                                    popup_pos.x,
                                    std::max(4 * scale,
                                             display.y - popup_size.y - 4 * scale)));
                            float hsv[3] = {float(sandbox.color[0]),
                                            float(sandbox.color[1]),
                                            float(sandbox.color[2])};
                            ImGui::SetNextItemWidth(kPopupWidth * scale);
                            if (ImGui::ColorPicker3(
                                    "##sandbox-hsv", hsv,
                                    ImGuiColorEditFlags_NoSidePreview |
                                        ImGuiColorEditFlags_NoSmallPreview |
                                        ImGuiColorEditFlags_NoLabel |
                                        ImGuiColorEditFlags_NoOptions |
                                        ImGuiColorEditFlags_PickerHueBar |
                                        ImGuiColorEditFlags_DisplayHex)) {
                                for (int channel = 0; channel < 3; ++channel)
                                    sandbox.color[channel] = hsv[channel];
                                // The picker reports every frame of a drag, so the
                                // final colour is held dirty and committed at a
                                // bounded rate, on release, or when the drag ends.
                                sandbox.color_dirty = true;
                            }
                            if (!measuring && sandbox.color_dirty &&
                                (now >= sandbox.color_commit_at ||
                                 ImGui::IsItemDeactivatedAfterEdit() ||
                                 !ImGui::IsMouseDown(0))) {
                                send_colour(sandbox.color);
                                sandbox.color_dirty = false;
                                sandbox.color_commit_at = now + .08;
                            }
                            ImGui::Dummy(ImVec2(1, 2 * scale));
                            ImGui::PushStyleColor(ImGuiCol_Button, t::bg_field);
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t::button_hover);
                            ImGui::PushStyleColor(ImGuiCol_ButtonActive, t::button_default);
                            ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
                            for (int preset = 0; preset < 4; ++preset) {
                                if (preset)
                                    ImGui::SameLine();
                                char id[40];
                                // Distinct ids: every preset must press on its own.
                                std::snprintf(id, sizeof(id), "%s##sandbox-temperature%d",
                                              temperature_labels[preset], preset);
                                const bool pressed =
                                    ImGui::Button(id, ImVec2(56 * scale, 26 * scale));
                                if (ImGui::IsItemHovered())
                                    k::ShowTooltip(temperature_names[preset]);
                                if (pressed && !measuring) {
                                    for (int channel = 0; channel < 3; ++channel)
                                        sandbox.color[channel] =
                                            channel == 0   ? temperatures[std::size_t(preset)].x
                                            : channel == 1 ? temperatures[std::size_t(preset)].y
                                                           : temperatures[std::size_t(preset)].z;
                                    sandbox.color_dirty = false;
                                    send_colour(sandbox.color);
                                }
                            }
                            ImGui::PopStyleColor(4);
                            ImGui::EndPopup();
                        }
                        ImGui::PopStyleColor(2);
                        ImGui::PopStyleVar(4);
                        // A popup dismissed by a click outside still commits the
                        // final colour the throttle was holding.
                        if (!measuring && !popup_open && sandbox.color_dirty) {
                            send_colour(sandbox.color);
                            sandbox.color_dirty = false;
                            sandbox.color_commit_at = now + .08;
                        }
                    }
                    for (int preset = 0; preset < 4; ++preset) {
                        const ImRect cell = k::Place(22, 30);
                        const ImVec2 centre((cell.Min.x + cell.Max.x) * .5f,
                                            (cell.Min.y + cell.Max.y) * .5f);
                        char id[32];
                        std::snprintf(id, sizeof(id), "##sandbox-temp%d", preset);
                        ImGui::SetCursorScreenPos(ImVec2(centre.x - 8 * scale,
                                                         centre.y - 8 * scale));
                        if (ImGui::InvisibleButton(id, ImVec2(16 * scale, 16 * scale)) &&
                            !measuring) {
                            for (int channel = 0; channel < 3; ++channel)
                                sandbox.color[channel] =
                                    channel == 0   ? temperatures[std::size_t(preset)].x
                                    : channel == 1 ? temperatures[std::size_t(preset)].y
                                                   : temperatures[std::size_t(preset)].z;
                            send_colour(sandbox.color);
                        }
                        const bool hovered = ImGui::IsItemHovered();
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec4& dot = temperatures[std::size_t(preset)];
                        const bool current = std::abs(sandbox.color[0] - dot.x) < .5 / 255.0 &&
                                             std::abs(sandbox.color[1] - dot.y) < .5 / 255.0 &&
                                             std::abs(sandbox.color[2] - dot.z) < .5 / 255.0;
                        dl->AddCircleFilled(centre, (hovered ? 5.5f : 4.5f) * scale,
                                            t::U32(dot), 16);
                        dl->AddCircle(centre, 7.5f * scale,
                                      t::U32(current ? t::text_primary : t::border_default),
                                      16, (current ? 1.4f : 1.0f) * scale);
                        if (hovered)
                            k::ShowTooltip(temperature_names[preset]);
                    }
                    k::EndRow();
                    k::VGap(10);
                    // Temp: the colour's correlated temperature on the Planckian
                    // locus. A drag recolours the swatch live and commits one
                    // SceneSandboxSetColor on release, so Undo and the Anim
                    // light keys work exactly like a swatch edit.
                    {
                        constexpr const char* label = "Temp###sandbox-kelvin";
                        auto& n = d.number(label, std::round(ss::rgb_to_kelvin(sandbox.color)));
                        float kelvin = float(n.value);
                        f::SliderOpts opt = f::Resets(float(ss::kKelvinDefault));
                        opt.snapStep = 200.0f;
                        const auto e = stage_slider(label, &kelvin, float(ss::kKelvinMin),
                                                     float(ss::kKelvinMax), "%.0f K", 86, 220, opt);
                        n.value = kelvin;
                        n.active = e.active;
                        if (e.changed)
                            ss::kelvin_to_rgb(n.value, sandbox.color);
                        if (e.changed || e.active)
                            sandbox.color_editing = true;
                        if (e.released) {
                            ss::kelvin_to_rgb(n.value, sandbox.color);
                            if (send_colour(sandbox.color))
                                n.pending_until = ImGui::GetTime() + 1;
                        }
                        if (e.hovered && !e.active)
                            k::ShowTooltip("Colour temperature: warm tungsten (2000 K) to cool "
                                           "shade (10000 K). Alt snaps to 200 K; right-click "
                                           "resets to 5600 K daylight.");
                    }
                    k::VGap(10);
                    param("Intensity###sandbox-intensity", item->intensity, ss::kIntensityMin,
                          ss::kIntensityMax, "%.1f", EditorAction::SceneSandboxSetIntensity,
                          f::Opts(f::Map::Log1p));
                    k::VGap(10);
                    {
                        // A Directional light always reaches across the map.
                        const bool sun = item->light_type == ss::kWireDirectional;
                        const ImVec2 row_min = ImGui::GetCursorScreenPos();
                        const float row_w = ImGui::GetContentRegionAvail().x;
                        {
                            f::Greyed reach(sun);
                            param("Radius###sandbox-radius", item->radius, ss::kRadiusMin,
                                  ss::kRadiusMax, "%.0f u", EditorAction::SceneSandboxSetRadius,
                                  f::Opts(f::Map::Log));
                        }
                        const ImVec2 row_max(row_min.x + row_w, ImGui::GetCursorScreenPos().y);
                        if (sun && ImGui::IsWindowHovered() &&
                            ImGui::IsMouseHoveringRect(row_min, row_max))
                            k::ShowTooltip("A directional light lights the whole scene, like "
                                           "the sun, so Radius does not apply.");
                    }
                    k::VGap(10);
                    // Softness 0..100 % (Blender's light radius / spot blend),
                    // with its own Anim key diamond. `item` is the evaluated
                    // light, so the slider follows the Anim clock while scrubbed.
                    {
                        constexpr const char* label = "Softness###sandbox-softness";
                        auto& n = d.number(label, double(item->softness));
                        float percent = float(std::clamp(n.value, 0.0, 1.0) * 100.0);
                        k::BeginColumns(6, std::max(40.0f, k::Avail() - 20.0f));
                        const auto e = stage_slider(label, &percent, 0.f, 100.f, "%.0f %%", 86, 220);
                        n.value = std::clamp(double(percent) / 100.0, 0.0, 1.0);
                        n.active = e.active;
                        if (e.released) {
                            CameraPose p{};
                            p[0] = std::round(n.value * 10000.0) / 10000.0;
                            if (d.send(EditorAction::SceneSandboxSetSoftness, selected_index, &p))
                                n.pending_until = ImGui::GetTime() + 1;
                        }
                        if (e.hovered && !e.active)
                            k::ShowTooltip(kLightSoftnessTip);
                        k::NextColumn();
                        key_diamond(d, "##sandbox-key-softness", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[3], 18);
                        k::EndColumns();
                    }
                    k::VGap(10);
                    // Beam and shadows: collapsed until the user needs the cones.
                    const bool cone = item->light_type == ss::kWireSpot ||
                                      item->light_type == ss::kWireBarn;
                    char beam_detail[64];
                    if (cone)
                        std::snprintf(beam_detail, sizeof(beam_detail),
                                      "%.0f\xC2\xB0 / %.0f\xC2\xB0 \xC2\xB7 Shadows %s",
                                      item->inner_cone, item->outer_cone,
                                      item->cast_shadows() ? "on" : "off");
                    else if (item->light_type == ss::kWireOmni)
                        std::snprintf(beam_detail, sizeof(beam_detail),
                                      "360\xC2\xB0 \xC2\xB7 Shadows %s",
                                      item->cast_shadows() ? "on" : "off");
                    else if (item->light_type == ss::kWireOrtho)
                        std::snprintf(beam_detail, sizeof(beam_detail),
                                      "%.0f\xC2\xB0 \xC2\xB7 Shadows %s", item->outer_cone,
                                      item->cast_shadows() ? "on" : "off");
                    else
                        std::snprintf(beam_detail, sizeof(beam_detail),
                                      "Parallel \xC2\xB7 Shadows %s",
                                      item->cast_shadows() ? "on" : "off");
                    k::BeginRow(18, 6);
                    disclosure_row("Beam and shadows", &sandbox.beam_open, beam_detail, true);
                    key_diamond(d, "##sandbox-key-light", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[1]);
                    k::EndRow();
                    sandbox.shadow_rects[1] = ImVec4();
                    if (sandbox.beam_open) {
                        k::VGap(10);
                        // The scene's shadow-map budget tops the section.
                        shadow_budget_line(scene, scene_count, sandbox.shadow_rects[1]);
                        k::VGap(8);
                        // Shadows lead the section: every light type (omni,
                        // spot, barn, directional, ortho) honours this bit.
                        {
                            bool shadows = eff_shadows;
                            if (k::Checkbox("Cast shadows##sandbox-flag", &shadows))
                                send_flags(eff_visible, shadows, eff_players);
                            k::ItemTooltip(ss::light_shadow_hint(item->light_type));
                        }
                        k::VGap(10);
                        if (item->light_type != ss::kWireDirectional &&
                            item->light_type != ss::kWireOrtho) {
                            // Spot, omni and barn: a one-click broad, subtle
                            // look keeps highlights soft.
                            k::BeginRow(30, 6);
                            if (k::Button("Soft reflection##sandbox-soft-reflection") &&
                                !measuring) {
                                CameraPose p{};
                                p[0] = double(ss::kSoftReflectionSoftness);
                                p[1] = double(ss::soft_reflection_intensity(item->intensity));
                                d.send(EditorAction::SceneSandboxSetSoftness, selected_index, &p);
                            }
                            k::ItemTooltip(kSoftReflectionTip);
                            k::EndRow();
                            k::VGap(10);
                        }
                        if (ss::uses_barn_light(item->light_type)) {
                            // Omni, spot and barn: scatter in the map's fog
                            // (off keeps the legacy no-fog flag bit for bit).
                            bool fog = eff_fog;
                            if (k::Checkbox("Volumetric fog##sandbox-fog", &fog) && !measuring)
                                send_flags_ex(eff_visible, eff_shadows, eff_players, fog);
                            k::ItemTooltip("Scatters this light in the map's volumetric fog, so "
                                           "its beam shows in the haze. Off by default.");
                            k::VGap(10);
                        }
                        {
                            bool attach_cam = eff_attach_cam;
                            if (k::Checkbox("Attach to camera##sandbox-attach-cam", &attach_cam) &&
                                !measuring) {
                                if (attach_cam && sandbox.pilot_light_uid == item->uid) {
                                    sandbox.pilot_light_uid = 0;
                                    clear_sandbox_override();
                                }
                                send_flags_all(eff_visible, eff_shadows, eff_players, eff_fog,
                                               attach_cam, eff_natural_falloff);
                            }
                            k::ItemTooltip("Mount this light to the active camera. Position X/Y/Z "
                                           "becomes Forward/Right/Up local offset and Rotation "
                                           "becomes local pitch/yaw/roll offset.");
                            k::VGap(10);
                        }
                        if (item->light_type != ss::kWireDirectional &&
                            item->light_type != ss::kWireOrtho) {
                            bool natural = eff_natural_falloff;
                            if (k::Checkbox("Natural falloff##sandbox-natural-falloff", &natural) &&
                                !measuring)
                                send_flags_all(eff_visible, eff_shadows, eff_players, eff_fog,
                                               eff_attach_cam, natural);
                            k::ItemTooltip("Smooth inverse-square falloff across the full radius "
                                           "instead of a sharp cut at range.");
                            k::VGap(10);
                        }
                        if (item->light_type == ss::kWireOrtho) {
                            // Ortho beam aperture: light_aperture sizes the square
                            // parallel beam as radius * sin(outer_cone).
                            constexpr const char* label = "Outer cone###sandbox-ortho-outer";
                            auto& outer = d.scene_number(label, item->outer_cone);
                            float outer_value = float(outer.value);
                            const auto e = stage_slider(label, &outer_value, 1.f, 89.5f,
                                                         "%.1f\xC2\xB0", 86, 220, f::Resets(42.0f));
                            outer.value = outer_value;
                            outer.active = e.active;
                            if ((e.changed || e.released) && !measuring &&
                                (e.released || now - outer.sent_at >= 0.03)) {
                                CameraPose p{};
                                p[1] = std::clamp(outer.value, 1.0, 89.5);
                                p[0] = std::min(double(item->inner_cone), p[1]);
                                if (d.send(EditorAction::SceneSandboxSetCone, selected_index, &p)) {
                                    outer.sent_at = now;
                                    outer.streaming = true;
                                    outer.pending_until = now + 0.6;
                                }
                            }
                            if (e.hovered && !e.active)
                                k::ShowTooltip("The ortho light's beam width (radius * sin of "
                                               "this angle). Right-click resets.");
                            k::VGap(10);
                        }
                        if (cone) {
                            constexpr const char* labels[]{"Inner cone###sandbox-inner",
                                                           "Outer cone###sandbox-outer"};
                            auto& inner = d.scene_number(labels[0], item->inner_cone);
                            auto& outer = d.scene_number(labels[1], item->outer_cone);
                            float inner_value = float(inner.value);
                            float outer_value = float(outer.value);
                            auto inner_edit = stage_slider(labels[0], &inner_value, 0.f, 89.f,
                                                            "%.1f\xC2\xB0", 86, 220);
                            k::VGap(4);
                            auto outer_edit = stage_slider(labels[1], &outer_value, 1.f, 89.5f,
                                                            "%.1f\xC2\xB0", 86, 220);
                            inner.value = inner_value;
                            inner.active = inner_edit.active;
                            outer.value = outer_value;
                            outer.active = outer_edit.active;
                            const bool cone_changed = inner_edit.changed || outer_edit.changed;
                            const bool cone_released = inner_edit.released || outer_edit.released;
                            if ((cone_changed || cone_released) && !measuring &&
                                (cone_released || now - sandbox.cone_sent_at >= 0.03)) {
                                CameraPose p{};
                                p[0] = inner.value;
                                p[1] = std::max(inner.value, outer.value);
                                if (d.send(EditorAction::SceneSandboxSetCone, selected_index,
                                           &p)) {
                                    sandbox.cone_sent_at = now;
                                    inner.streaming = outer.streaming = true;
                                    inner.pending_until = now + 0.6;
                                    outer.pending_until = now + 0.6;
                                }
                            }
                            k::VGap(10);
                        }
                        if (ss::uses_barn_light(item->light_type)) {
                            // Barn softness: X / Y feathered independently,
                            // and the luminaire (the soft source) scaled.
                            // One SceneSandboxSetSoftness carries all three.
                            auto send_soft = [&](double soft_x, double soft_y, double lum) {
                                CameraPose p{};
                                p[0] = std::round(std::clamp(soft_x, 0.0, 1.0) * 10000.0) / 10000.0;
                                p[2] = soft_y < 0.0
                                           ? double(ss::kSoftYLinked)
                                           : std::round(std::clamp(soft_y, 0.0, 1.0) * 10000.0) /
                                                 10000.0;
                                p[3] = std::clamp(std::round(lum * 1000.0) / 1000.0,
                                                  double(ss::kLuminaireScaleMin),
                                                  double(ss::kLuminaireScaleMax));
                                return d.send(EditorAction::SceneSandboxSetSoftness, selected_index,
                                              &p);
                            };
                            const double lum_now =
                                double(ss::clamp_luminaire_scale(item->luminaire_scale));
                            const bool linked = item->soft_y == ss::kSoftYLinked;
                            if (item->light_type == ss::kWireBarn) {
                                bool independent = !linked;
                                if (k::Checkbox("Independent X / Y softness##sandbox-soft-xy",
                                                &independent) &&
                                    !measuring)
                                    send_soft(item->softness,
                                              independent ? double(item->softness) : -1.0, lum_now);
                                k::ItemTooltip("Feather the barn's width and height separately "
                                               "(Soft X / Soft Y). Off links both to Softness.");
                                if (independent) {
                                    constexpr const char* labels[]{"Soft X###sandbox-soft-x",
                                                                   "Soft Y###sandbox-soft-y"};
                                    const double shown_y =
                                        linked ? double(item->softness) : double(item->soft_y);
                                    for (int axis = 0; axis < 2; ++axis) {
                                        k::VGap(axis ? 4 : 10);
                                        auto& n = d.scene_number(labels[axis],
                                                           axis ? shown_y : double(item->softness));
                                        float percent =
                                            float(std::clamp(n.value, 0.0, 1.0) * 100.0);
                                        const auto e = stage_slider(labels[axis], &percent, 0.f,
                                                                     100.f, "%.0f %%", 86, 220);
                                        n.value = std::clamp(double(percent) / 100.0, 0.0, 1.0);
                                        n.active = e.active;
                                        if ((e.changed || e.released) && !measuring &&
                                            (e.released || now - n.sent_at >= 0.03) &&
                                            send_soft(axis ? double(item->softness) : n.value,
                                                      axis ? n.value : shown_y, lum_now)) {
                                            n.sent_at = now;
                                            n.streaming = true;
                                            n.pending_until = now + 0.6;
                                        }
                                    }
                                }
                                k::VGap(10);
                            }
                            {
                                constexpr const char* label = "Luminaire###sandbox-luminaire";
                                auto& n = d.scene_number(label, lum_now);
                                float scale_value = float(n.value);
                                f::SliderOpts opt = f::Resets(1.0f, f::Map::Log);
                                const auto e =
                                    stage_slider(label, &scale_value, ss::kLuminaireScaleMin,
                                                  ss::kLuminaireScaleMax, "%.2f x", 86, 220, opt);
                                n.value = scale_value;
                                n.active = e.active;
                                if ((e.changed || e.released) && !measuring &&
                                    (e.released || now - n.sent_at >= 0.03) &&
                                    send_soft(item->softness, linked ? -1.0 : double(item->soft_y),
                                              n.value)) {
                                    n.sent_at = now;
                                    n.streaming = true;
                                    n.pending_until = now + 0.6;
                                }
                                if (e.hovered && !e.active)
                                    k::ShowTooltip("Scales the light's soft source: larger "
                                                   "spreads highlights and softens shadows. "
                                                   "Right-click resets to 1.00 x.");
                            }
                            k::VGap(10);
                        }
                        k::Label("Aim & direction", 76);
                        k::VGap(4);
                        transform("Pitch###sandbox-light-pitch", item->angles[0], -90.f, 90.f,
                                  "%.0f\xC2\xB0", 3);
                        k::VGap(4);
                        transform("Yaw###sandbox-light-yaw", item->angles[1], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 4);
                        k::VGap(4);
                        transform("Roll###sandbox-light-roll", item->angles[2], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 5);
                    }
                    char layers_detail[64];
                    std::snprintf(layers_detail, sizeof(layers_detail), "%s \xC2\xB7 %s",
                                  item->visible() ? "Visible" : "Hidden",
                                  item->include_in_players() ? "Players + World" : "World only");
                    k::VGap(10);
                    k::BeginRow(18, 6);
                    disclosure_row("Transform and layers", &sandbox.transform_open,
                                   layers_detail, true);
                    key_diamond(d, "##sandbox-key-transform", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[0]);
                    k::EndRow();
                    if (sandbox.transform_open) {
                        k::VGap(10);
                        position_slider("Position X###sandbox-px", item->position[0], 0);
                        k::VGap(4);
                        position_slider("Position Y###sandbox-py", item->position[1], 1);
                        k::VGap(4);
                        position_slider("Position Z###sandbox-pz", item->position[2], 2);
                        {
                            const auto lp = editor_scene_rig_snapshot();
                            const rig::Pose* lpose = lp ? lp->find(item->uid) : nullptr;
                            if (!(lpose && lpose->attach.active()))
                                drop_to_ground_row();
                        }
                        k::VGap(10);
                        bool visible = item->visible();
                        bool shadows = item->cast_shadows();
                        bool players = item->include_in_players();
                        k::BeginRow(30, 6);
                        if (k::Checkbox("Visible##sandbox-flag", &visible))
                            send_flags(visible, shadows, players);
                        k::Spring(14);
                        key_diamond(d, "##sandbox-key-visible", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[2], 30);
                        k::EndRow();
                        k::VGap(10);
                        if (k::Checkbox("Include in players###sandbox-flag-players", &players))
                            send_flags(visible, shadows, players);
                        k::ItemTooltip(
                            "Off by default: custom lights and props stay in Color and World, "
                            "never the Players layer.");
                    }
                } else if (item->plume()) {
                    // Preset pills: one click applies the colour, density, jet
                    // speed and cone as one Undo step (the editor owns them).
                    k::BeginRow(30, 4);
                    {
                        static const char* const tips[ss::kPlumePresetCount] = {
                            "Dark, dense and slow: smoke from a fire.",
                            "Bright white and fast: a steam vent.",
                            "Pale and calm in every direction: low mist.",
                            "Warm orange and rising: smoke full of embers."};
                        const float pill = std::floor((k::Avail() - 3 * 4) / 4);
                        for (std::uint32_t preset = 0; preset < ss::kPlumePresetCount; ++preset) {
                            char label[40];
                            std::snprintf(label, sizeof(label), "%s##sandbox-plume-preset",
                                          ss::kPlumePresetLabels[preset]);
                            if (k::Tab(label, false, pill) && !measuring) {
                                CameraPose p{};
                                p[0] = std::clamp(double(item->softness), 0.0, 1.0);
                                p[4] = double(preset + 1);
                                if (d.send(EditorAction::SceneSandboxSetSoftness, selected_index,
                                           &p)) {
                                    sandbox.color_pending_until = -1;
                                    for (auto& entry : d.numbers)
                                        if (!entry.second.active)
                                            entry.second.pending_until = 0;
                                }
                            }
                            k::ItemTooltip(tips[preset]);
                        }
                    }
                    k::EndRow();
                    k::VGap(10);
                    // Colour: the swatch and its R / G / B sliders, keyed by
                    // the plume's Anim diamond with its density, radius,
                    // cone and jet speed.
                    k::BeginRow(34, 6);
                    k::Label("Colour", 76);
                    {
                        const ImRect swatch = k::Place(96, 34);
                        ImGui::SetCursorScreenPos(swatch.Min);
                        const ImGuiID sid = ImGui::GetID("##sandbox-plume-swatch");
                        ImGui::ItemAdd(swatch, sid);
                        bool shov = false, sheld = false;
                        const bool spress =
                            !measuring && ImGui::ButtonBehavior(swatch, sid, &shov, &sheld);
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec4 fill(float(std::clamp(sandbox.color[0], 0.0, 1.0)),
                                          float(std::clamp(sandbox.color[1], 0.0, 1.0)),
                                          float(std::clamp(sandbox.color[2], 0.0, 1.0)), 1);
                        dl->AddRectFilled(swatch.Min, swatch.Max, t::U32(t::bg_field), 6 * scale);
                        dl->AddRect(ImVec2(swatch.Min.x + .5f * scale, swatch.Min.y + .5f * scale),
                                    ImVec2(swatch.Max.x - .5f * scale, swatch.Max.y - .5f * scale),
                                    t::U32(shov ? t::text_muted : t::border_default), 6 * scale, 0,
                                    scale);
                        const ImVec2 chip0(swatch.Min.x + 8 * scale, swatch.Min.y + 9 * scale);
                        const ImVec2 chip1(chip0.x + 16 * scale, chip0.y + 16 * scale);
                        dl->AddRectFilled(chip0, chip1, t::U32(fill), 3 * scale);
                        dl->AddRect(chip0, chip1, IM_COL32(255, 255, 255, 64), 3 * scale, 0, scale);
                        char hex[16];
                        std::snprintf(
                            hex, sizeof(hex), "%02X%02X%02X", int(std::lround(fill.x * 255.0f)),
                            int(std::lround(fill.y * 255.0f)), int(std::lround(fill.z * 255.0f)));
                        k::PaintText(dl, k::Role::Small, hex,
                                     ImVec2(swatch.Min.x + 30 * scale, swatch.Min.y + 9 * scale),
                                     16, t::U32(t::text_primary));
                        if (spress)
                            ImGui::OpenPopup("##sandbox-plume-color-popup");
                        if (shov) {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            k::ShowTooltip("Pick a plume colour");
                        }
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                            ImVec2(10 * scale, 10 * scale));
                        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
                        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
                        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
                        if (ImGui::BeginPopup("##sandbox-plume-color-popup")) {
                            sandbox.color_editing = true;
                            float rgb[3] = {float(sandbox.color[0]), float(sandbox.color[1]),
                                            float(sandbox.color[2])};
                            ImGui::SetNextItemWidth(220 * scale);
                            if (ImGui::ColorPicker3("##plume-hsv", rgb,
                                                    ImGuiColorEditFlags_NoSidePreview |
                                                        ImGuiColorEditFlags_NoSmallPreview |
                                                        ImGuiColorEditFlags_NoLabel |
                                                        ImGuiColorEditFlags_NoOptions |
                                                        ImGuiColorEditFlags_PickerHueBar |
                                                        ImGuiColorEditFlags_DisplayHex)) {
                                for (int c = 0; c < 3; ++c)
                                    sandbox.color[c] = rgb[c];
                                sandbox.color_dirty = true;
                            }
                            if (!measuring && sandbox.color_dirty &&
                                (now >= sandbox.color_commit_at ||
                                 ImGui::IsItemDeactivatedAfterEdit() || !ImGui::IsMouseDown(0))) {
                                CameraPose p{};
                                for (int c = 0; c < 3; ++c)
                                    p[c] = std::clamp(sandbox.color[c], 0.0, 1.0);
                                if (d.send(EditorAction::SceneSandboxSetColor, selected_index, &p))
                                    sandbox.color_pending_until = now + 1;
                                sandbox.color_dirty = false;
                                sandbox.color_commit_at = now + .08;
                            }
                            ImGui::EndPopup();
                        }
                        ImGui::PopStyleColor(2);
                        ImGui::PopStyleVar(2);
                    }
                    k::Spring(18);
                    key_diamond(d, "##sandbox-key-plume", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[1], 30);
                    k::EndRow();
                    {
                        static const char* const rgb_labels[3] = {
                            "R###sandbox-plume-r", "G###sandbox-plume-g", "B###sandbox-plume-b"};
                        for (int channel = 0; channel < 3; ++channel) {
                            k::VGap(4);
                            auto& n = d.number(rgb_labels[channel], sandbox.color[channel]);
                            float value = float(n.value);
                            const auto e =
                                stage_slider(rgb_labels[channel], &value, 0.f, 1.f, "%.2f", 86, 220);
                            n.value = value;
                            n.active = e.active;
                            if (e.changed || e.active) {
                                sandbox.color[channel] = value;
                                sandbox.color_editing = true;
                            }
                            if (e.released) {
                                sandbox.color[channel] = value;
                                CameraPose p{};
                                for (int c = 0; c < 3; ++c)
                                    p[c] = std::clamp(sandbox.color[c], 0.0, 1.0);
                                if (d.send(EditorAction::SceneSandboxSetColor, selected_index,
                                           &p)) {
                                    n.pending_until = ImGui::GetTime() + 1;
                                    sandbox.color_pending_until = now + 1;
                                }
                            }
                        }
                    }
                    k::VGap(10);
                    param("Density###sandbox-plume-density", item->intensity, 0.f,
                          ss::kPlumeDensityMax, "%.2f", EditorAction::SceneSandboxSetIntensity,
                          f::Resets(1.0f));
                    k::VGap(10);
                    param("Radius###sandbox-plume-radius", item->radius, ss::kPlumeRadiusMin,
                          ss::kPlumeRadiusMax, "%.0f u", EditorAction::SceneSandboxSetRadius,
                          f::Resets(320.0f, f::Map::Log));
                    k::VGap(10);
                    {
                        // Jet speed rides in softness (speed / kPlumeJetMax).
                        constexpr const char* label = "Jet speed###sandbox-plume-jet";
                        auto& n = d.number(label, double(item->softness) * ss::kPlumeJetMax);
                        float speed = float(n.value);
                        const auto e = stage_slider(label, &speed, 0.f, ss::kPlumeJetMax,
                                                     "%.0f u/s", 86, 220, f::Resets(650.0f));
                        n.value = speed;
                        n.active = e.active;
                        if (e.released) {
                            CameraPose p{};
                            p[0] = std::round(std::clamp(n.value / ss::kPlumeJetMax, 0.0, 1.0) *
                                              10000.0) /
                                   10000.0;
                            if (d.send(EditorAction::SceneSandboxSetSoftness, selected_index, &p))
                                n.pending_until = ImGui::GetTime() + 1;
                        }
                        if (e.hovered && !e.active)
                            k::ShowTooltip("How fast the plume jets along its aim. 0 hangs in "
                                           "place; right-click resets to 650 u/s.");
                    }
                    k::VGap(10);
                    {
                        // Cone 5..89.5 degrees; Omni (89.5) spreads every way.
                        const bool omni = item->outer_cone >= ss::kPlumeConeMax;
                        constexpr const char* label = "Cone###sandbox-plume-cone";
                        auto& n = d.scene_number(label, item->outer_cone);
                        float cone_value = float(n.value);
                        bool omni_on = omni;
                        k::BeginColumns(8, std::max(40.0f, k::Avail() - 72.0f));
                        f::SliderOpts opt = f::Resets(63.3f, omni);
                        const auto e = stage_slider(label, &cone_value, ss::kPlumeConeMin,
                                                     ss::kPlumeConeMax, "%.1f\xC2\xB0", 86, 220, opt);
                        k::NextColumn();
                        const bool omni_changed =
                            k::Checkbox("Omni##sandbox-plume-omni", &omni_on) && !measuring;
                        k::ItemTooltip("Spread the plume in every direction instead of a cone.");
                        k::EndColumns();
                        n.value = cone_value;
                        n.active = e.active;
                        if ((((e.changed || e.released) && !omni &&
                              (e.released || now - n.sent_at >= 0.03)) ||
                             omni_changed) &&
                            !measuring) {
                            CameraPose p{};
                            p[1] = omni_changed ? (omni_on ? double(ss::kPlumeConeMax) : 63.3)
                                                : std::clamp(n.value, double(ss::kPlumeConeMin),
                                                             double(ss::kPlumeConeMax));
                            if (d.send(EditorAction::SceneSandboxSetCone, selected_index, &p)) {
                                n.sent_at = now;
                                n.streaming = !omni_changed;
                                n.pending_until = now + 0.6;
                            }
                        }
                    }
                    k::VGap(10);
                    char aim_detail[48];
                    std::snprintf(aim_detail, sizeof(aim_detail), "%.0f\xC2\xB0 / %.0f\xC2\xB0",
                                  item->angles[0], item->angles[1]);
                    k::BeginRow(18, 6);
                    disclosure_row("Aim & direction", &sandbox.plume_aim_open, aim_detail);
                    k::EndRow();
                    if (sandbox.plume_aim_open) {
                        k::VGap(10);
                        transform("Pitch###sandbox-plume-pitch", item->angles[0], -90.f, 90.f,
                                  "%.0f\xC2\xB0", 3);
                        k::VGap(4);
                        transform("Yaw###sandbox-plume-yaw", item->angles[1], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 4);
                    }
                    k::VGap(10);
                    k::BeginRow(18, 6);
                    disclosure_row("Transform and layers", &sandbox.transform_open,
                                   eff_visible ? "Visible" : "Hidden", true);
                    key_diamond(d, "##sandbox-key-transform", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[0]);
                    k::EndRow();
                    if (sandbox.transform_open) {
                        k::VGap(10);
                        position_slider("Position X###sandbox-px", item->position[0], 0);
                        k::VGap(4);
                        position_slider("Position Y###sandbox-py", item->position[1], 1);
                        k::VGap(4);
                        position_slider("Position Z###sandbox-pz", item->position[2], 2);
                        {
                            const auto pp = editor_scene_rig_snapshot();
                            const rig::Pose* ppose = pp ? pp->find(item->uid) : nullptr;
                            if (!(ppose && ppose->attach.active()))
                                drop_to_ground_row();
                        }
                        k::VGap(10);
                        bool visible = eff_visible;
                        k::BeginRow(30, 6);
                        if (k::Checkbox("Visible##sandbox-flag", &visible))
                            send_flags(visible, eff_shadows, eff_players);
                        k::Spring(14);
                        key_diamond(d, "##sandbox-key-visible", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[2], 30);
                        k::EndRow();
                    }
                } else if (item->fog_volume()) {
                    // Localized SDF fog volume inspector (L3-11): preset pills,
                    // Box / Sphere shape, tint, density, half-extents, and falloff.
                    k::BeginRow(30, 4);
                    {
                        static const char* const tips[ss::kFogPresetCount] = {
                            "Cool blue-grey alley haze box.",
                            "Wide, low-lying street mist with soft ground rolloff.",
                            "Dense teal-slate crypt fog sphere.",
                            "Vibrant neon smoke cloud sphere."};
                        const float pill = std::floor((k::Avail() - 3 * 4) / 4);
                        for (std::uint32_t preset = 0; preset < ss::kFogPresetCount; ++preset) {
                            char label[40];
                            std::snprintf(label, sizeof(label), "%s##sandbox-fog-preset",
                                          ss::kFogPresetLabels[preset]);
                            if (k::Tab(label, false, pill) && !measuring) {
                                CameraPose p{};
                                p[0] = std::clamp(double(item->softness), 0.0, 1.0);
                                p[2] = -1.0;
                                p[4] = double(preset + 1);
                                if (d.send(EditorAction::SceneSandboxSetSoftness, selected_index,
                                           &p)) {
                                    sandbox.color_pending_until = -1;
                                    for (auto& entry : d.numbers)
                                        if (!entry.second.active)
                                            entry.second.pending_until = 0;
                                }
                            }
                            k::ItemTooltip(tips[preset]);
                        }
                    }
                    k::EndRow();
                    k::VGap(10);
                    {
                        const bool is_sphere = item->light_type == ss::kWireSpot;
                        k::BeginRow(30, 6);
                        k::Label("Shape", 76);
                        const float sw = std::floor((k::Avail() - 4.0f) * 0.5f);
                        if (k::Tab("Box##sandbox-fog-box", !is_sphere, sw) && is_sphere &&
                            !measuring) {
                            CameraPose p{};
                            p[0] = double(ss::kWireOmni);
                            d.send(EditorAction::SceneSandboxSetLightType, selected_index, &p);
                        }
                        if (k::Tab("Sphere##sandbox-fog-sphere", is_sphere, 0, false) &&
                            !is_sphere && !measuring) {
                            CameraPose p{};
                            p[0] = double(ss::kWireSpot);
                            d.send(EditorAction::SceneSandboxSetLightType, selected_index, &p);
                        }
                        k::EndRow();
                    }
                    k::VGap(10);
                    k::BeginRow(34, 6);
                    k::Label("Colour", 76);
                    {
                        const ImRect swatch = k::Place(96, 34);
                        ImGui::SetCursorScreenPos(swatch.Min);
                        const ImGuiID sid = ImGui::GetID("##sandbox-fog-swatch");
                        ImGui::ItemAdd(swatch, sid);
                        bool shov = false, sheld = false;
                        const bool spress =
                            !measuring && ImGui::ButtonBehavior(swatch, sid, &shov, &sheld);
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec4 fill(float(std::clamp(sandbox.color[0], 0.0, 1.0)),
                                          float(std::clamp(sandbox.color[1], 0.0, 1.0)),
                                          float(std::clamp(sandbox.color[2], 0.0, 1.0)), 1);
                        dl->AddRectFilled(swatch.Min, swatch.Max, t::U32(t::bg_field), 6 * scale);
                        dl->AddRect(ImVec2(swatch.Min.x + .5f * scale, swatch.Min.y + .5f * scale),
                                    ImVec2(swatch.Max.x - .5f * scale, swatch.Max.y - .5f * scale),
                                    t::U32(shov ? t::text_muted : t::border_default), 6 * scale, 0,
                                    scale);
                        const ImVec2 chip0(swatch.Min.x + 8 * scale, swatch.Min.y + 9 * scale);
                        const ImVec2 chip1(chip0.x + 16 * scale, chip0.y + 16 * scale);
                        dl->AddRectFilled(chip0, chip1, t::U32(fill), 3 * scale);
                        dl->AddRect(chip0, chip1, IM_COL32(255, 255, 255, 64), 3 * scale, 0, scale);
                        char hex[16];
                        std::snprintf(
                            hex, sizeof(hex), "%02X%02X%02X", int(std::lround(fill.x * 255.0f)),
                            int(std::lround(fill.y * 255.0f)), int(std::lround(fill.z * 255.0f)));
                        k::PaintText(dl, k::Role::Small, hex,
                                     ImVec2(swatch.Min.x + 30 * scale, swatch.Min.y + 9 * scale),
                                     16, t::U32(t::text_primary));
                        if (spress)
                            ImGui::OpenPopup("##sandbox-fog-color-popup");
                        if (shov) {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            k::ShowTooltip("Pick a fog volume colour");
                        }
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                            ImVec2(10 * scale, 10 * scale));
                        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
                        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
                        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
                        if (ImGui::BeginPopup("##sandbox-fog-color-popup")) {
                            sandbox.color_editing = true;
                            float rgb[3] = {float(sandbox.color[0]), float(sandbox.color[1]),
                                            float(sandbox.color[2])};
                            ImGui::SetNextItemWidth(220 * scale);
                            if (ImGui::ColorPicker3("##fogvol-hsv", rgb,
                                                    ImGuiColorEditFlags_NoSidePreview |
                                                        ImGuiColorEditFlags_NoSmallPreview |
                                                        ImGuiColorEditFlags_NoLabel |
                                                        ImGuiColorEditFlags_NoOptions |
                                                        ImGuiColorEditFlags_PickerHueBar |
                                                        ImGuiColorEditFlags_DisplayHex)) {
                                for (int c = 0; c < 3; ++c)
                                    sandbox.color[c] = rgb[c];
                                sandbox.color_dirty = true;
                            }
                            if (!measuring && sandbox.color_dirty &&
                                (now >= sandbox.color_commit_at ||
                                 ImGui::IsItemDeactivatedAfterEdit() || !ImGui::IsMouseDown(0))) {
                                CameraPose p{};
                                for (int c = 0; c < 3; ++c)
                                    p[c] = std::clamp(sandbox.color[c], 0.0, 1.0);
                                if (d.send(EditorAction::SceneSandboxSetColor, selected_index, &p))
                                    sandbox.color_pending_until = now + 1;
                                sandbox.color_dirty = false;
                                sandbox.color_commit_at = now + .08;
                            }
                            ImGui::EndPopup();
                        }
                        ImGui::PopStyleColor(2);
                        ImGui::PopStyleVar(2);
                    }
                    k::Spring(18);
                    key_diamond(d, "##sandbox-key-fog", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[1], 30);
                    k::EndRow();
                    {
                        static const char* const rgb_labels[3] = {
                            "R###sandbox-fog-r", "G###sandbox-fog-g", "B###sandbox-fog-b"};
                        for (int channel = 0; channel < 3; ++channel) {
                            k::VGap(4);
                            auto& n = d.number(rgb_labels[channel], sandbox.color[channel]);
                            float value = float(n.value);
                            const auto e =
                                stage_slider(rgb_labels[channel], &value, 0.f, 1.f, "%.2f", 86, 220);
                            n.value = value;
                            n.active = e.active;
                            if (e.changed || e.active) {
                                sandbox.color[channel] = value;
                                sandbox.color_editing = true;
                            }
                            if (e.released) {
                                sandbox.color[channel] = value;
                                CameraPose p{};
                                for (int c = 0; c < 3; ++c)
                                    p[c] = std::clamp(sandbox.color[c], 0.0, 1.0);
                                if (d.send(EditorAction::SceneSandboxSetColor, selected_index,
                                           &p)) {
                                    n.pending_until = ImGui::GetTime() + 1;
                                    sandbox.color_pending_until = now + 1;
                                }
                            }
                        }
                    }
                    k::VGap(10);
                    param("Density###sandbox-fog-density", item->intensity, fog::kDensityMin,
                          fog::kDensityMax, "%.2f", EditorAction::SceneSandboxSetIntensity,
                          f::Resets(0.85f));
                    k::VGap(10);
                    param("Half-size X###sandbox-fog-hx", item->radius, fog::kExtentMin,
                          fog::kExtentMax, "%.0f u", EditorAction::SceneSandboxSetRadius,
                          f::Resets(256.0f, f::Map::Log));
                    k::VGap(8);
                    {
                        auto& ay = d.scene_number("Width Y###sandbox-fog-ay", item->inner_cone);
                        auto& az = d.scene_number("Height Z###sandbox-fog-az", item->outer_cone);
                        float vy = float(std::clamp(ay.value, double(fog::kAspectMin),
                                                    double(fog::kAspectMax)));
                        float vz = float(std::clamp(az.value, double(fog::kAspectMin),
                                                    double(fog::kAspectMax)));
                        const auto ey = stage_slider("Width Y###sandbox-fog-ay", &vy,
                                                      fog::kAspectMin, fog::kAspectMax, "%.2f x",
                                                      86, 220, f::Resets(1.0f, f::Map::Log));
                        k::VGap(4);
                        const auto ez = stage_slider("Height Z###sandbox-fog-az", &vz,
                                                      fog::kAspectMin, fog::kAspectMax, "%.2f x",
                                                      86, 220, f::Resets(0.5f, f::Map::Log));
                        ay.value = vy;
                        ay.active = ey.active;
                        az.value = vz;
                        az.active = ez.active;
                        if ((ey.released || ez.released) && !measuring) {
                            CameraPose p{};
                            p[0] = std::clamp(ay.value, double(fog::kAspectMin),
                                              double(fog::kAspectMax));
                            p[1] = std::clamp(az.value, double(fog::kAspectMin),
                                              double(fog::kAspectMax));
                            if (d.send(EditorAction::SceneSandboxSetCone, selected_index, &p)) {
                                ay.pending_until = now + 0.8;
                                az.pending_until = now + 0.8;
                            }
                        }
                    }
                    k::VGap(8);
                    {
                        auto& edge = d.number("Edge fade###sandbox-fog-edge",
                                              double(item->softness) * 100.0);
                        auto& hfade = d.number("Height fade###sandbox-fog-height",
                                               double(item->fog_height_falloff) * 100.0);
                        float ve = float(std::clamp(edge.value, 0.0, 100.0));
                        float vh = float(std::clamp(hfade.value, 0.0, 100.0));
                        const auto ee = stage_slider("Edge fade###sandbox-fog-edge", &ve, 0.f,
                                                      100.f, "%.0f %%", 86, 220, f::Resets(35.0f));
                        k::VGap(4);
                        const auto eh = stage_slider("Height fade###sandbox-fog-height", &vh, 0.f,
                                                      100.f, "%.0f %%", 86, 220, f::Resets(25.0f));
                        edge.value = ve;
                        edge.active = ee.active;
                        hfade.value = vh;
                        hfade.active = eh.active;
                        if ((ee.released || eh.released) && !measuring) {
                            CameraPose p{};
                            p[0] = std::round(std::clamp(edge.value / 100.0, 0.0, 1.0) * 10000.0) /
                                   10000.0;
                            p[2] = std::round(std::clamp(hfade.value / 100.0, 0.0, 1.0) * 10000.0) /
                                   10000.0;
                            if (d.send(EditorAction::SceneSandboxSetSoftness, selected_index, &p)) {
                                edge.pending_until = now + 1;
                                hfade.pending_until = now + 1;
                            }
                        }
                    }
                    k::VGap(10);
                    char fog_aim_detail[48];
                    std::snprintf(fog_aim_detail, sizeof(fog_aim_detail), "%.0f\xC2\xB0 / %.0f\xC2\xB0",
                                  item->angles[0], item->angles[1]);
                    k::BeginRow(18, 6);
                    disclosure_row("Rotation", &sandbox.fog_aim_open, fog_aim_detail);
                    k::EndRow();
                    if (sandbox.fog_aim_open) {
                        k::VGap(10);
                        transform("Pitch###sandbox-fog-pitch", item->angles[0], -90.f, 90.f,
                                  "%.0f\xC2\xB0", 3);
                        k::VGap(4);
                        transform("Yaw###sandbox-fog-yaw", item->angles[1], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 4);
                        k::VGap(4);
                        transform("Roll###sandbox-fog-roll", item->angles[2], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 5);
                    }
                    k::VGap(10);
                    k::BeginRow(18, 6);
                    disclosure_row("Transform and layers", &sandbox.transform_open,
                                   eff_visible ? "Visible" : "Hidden", true);
                    key_diamond(d, "##sandbox-key-transform", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[0]);
                    k::EndRow();
                    if (sandbox.transform_open) {
                        k::VGap(10);
                        position_slider("Position X###sandbox-px", item->position[0], 0);
                        k::VGap(4);
                        position_slider("Position Y###sandbox-py", item->position[1], 1);
                        k::VGap(4);
                        position_slider("Position Z###sandbox-pz", item->position[2], 2);
                        drop_to_ground_row();
                        k::VGap(10);
                        bool visible = eff_visible;
                        k::BeginRow(30, 6);
                        if (k::Checkbox("Visible##sandbox-flag", &visible))
                            send_flags(visible, eff_shadows, eff_players);
                        k::Spring(14);
                        key_diamond(d, "##sandbox-key-visible", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[2], 30);
                        k::EndRow();
                    }
                } else {
                    bool visible = eff_visible;
                    bool players = eff_players;
                    // A hero prop riding on a bone edits its offset there.
                    const auto held_poses = editor_scene_rig_snapshot();
                    const rig::Pose* held_pose =
                        held_poses ? held_poses->find(item->uid) : nullptr;
                    const bool held = held_pose && held_pose->attach.active();
                    // scene.js modelRow: "Model" (76 + 10) beside one box (#0E0E0E, 1 px #29292D, padding
                    // 0 5 0 13): the path cut in the middle (500 12 #A6A6A6, the whole path on hover)
                    // and the swap button inside it (28 px, a white 16 px glyph).
                    {
                        const char* model_path = item->wire_model[0] ? item->wire_model : item->model;
                        k::BeginRow(34, 10);
                        k::Label("Model", 76);
                        const ImRect box = k::Place(std::max(60.0f, k::Avail()), 34);
                        auto* mdl = ImGui::GetWindowDrawList();
                        mdl->AddRectFilled(box.Min, box.Max, t::U32(t::bg_field), 4 * scale);
                        mdl->AddRect(ImVec2(box.Min.x + .5f * scale, box.Min.y + .5f * scale),
                                     ImVec2(box.Max.x - .5f * scale, box.Max.y - .5f * scale),
                                     t::U32(t::border_default), 3.5f * scale, 0, scale);
                        const ImRect swap_r(
                            ImVec2(box.Max.x - 33 * scale, box.Min.y + 3 * scale),
                            ImVec2(box.Max.x - 5 * scale, box.Max.y - 3 * scale));
                        char cut[160];
                        k::CutPath(model_path, cut, sizeof(cut));
                        k::PaintFit(mdl, k::Role::BodyMedium, cut,
                                    ImVec2(box.Min.x + 13 * scale, box.Min.y + 8 * scale), 18,
                                    t::U32(t::text_muted), swap_r.Min.x - box.Min.x - 17 * scale);
                        const bool swap_off =
                            item->rig() || held || selected_index >= scene_count;
                        // Swap...: the Library's prop grid picks the new model.
                        const ImGuiID swap_id = ImGui::GetID("Swap...##sandbox-swap");
                        bool swap_hov = false, swap_held = false, swap_pressed = false;
                        if (ImGui::ItemAdd(swap_r, swap_id)) {
                            const bool inert =
                                swap_off || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
                            if (!inert)
                                swap_pressed =
                                    ImGui::ButtonBehavior(swap_r, swap_id, &swap_hov, &swap_held);
                            else
                                swap_hov = ImGui::IsItemHovered();
                            if (swap_hov && !inert)
                                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        }
                        {
                            const ImU32 sc_col = t::U32(swap_off ? t::icon_disabled : t::text_primary);
                            const ImVec2 o(std::round((swap_r.Min.x + swap_r.Max.x) * .5f - 8 * scale),
                                           std::round((swap_r.Min.y + swap_r.Max.y) * .5f - 8 * scale));
                            auto at = [&](float x, float y) {
                                return ImVec2(o.x + x * scale, o.y + y * scale);
                            };
                            const ImVec2 top[3]{at(4.667f, 6.667f), at(14, 6.667f), at(11.333f, 4)};
                            const ImVec2 bottom[3]{at(11.333f, 9.333f), at(2, 9.333f),
                                                   at(4.667f, 12)};
                            mdl->AddPolyline(top, 3, sc_col, ImDrawFlags_None, scale);
                            mdl->AddPolyline(bottom, 3, sc_col, ImDrawFlags_None, scale);
                        }
                        if (swap_hov)
                            k::ShowTooltip(item->rig()
                                               ? "A character keeps its hero model."
                                               : "Pick another stock model for this prop; its "
                                                 "place, angles, scale and layers stay.");
                        else if (ImGui::IsWindowHovered() &&
                                 ImGui::IsMouseHoveringRect(box.Min, box.Max) && model_path[0])
                            k::ShowTooltip(model_path);
                        if (swap_pressed && !measuring) {
                            sandbox.swap_index = selected_index;
                            sandbox.swap_uid = item->uid;
                            sandbox.source = 0;
                            sandbox.page = 1;
                        }
                        k::EndRow();
                    }
                    const bool riggable = item_is_riggable_character(*item);
                    if (!riggable) {
                        // Attachment: ride on a placed character's socket or
                        // any bone, retarget, snap or detach.
                        char attach_detail[96] = "Free";
                        if (held) {
                            const char* parent_name = "Character";
                            for (unsigned index = 0; index < scene_count; ++index)
                                if (scene.items[index].uid == held_pose->attach.parent &&
                                    scene.items[index].name[0])
                                    parent_name = scene.items[index].name;
                            std::snprintf(attach_detail, sizeof(attach_detail),
                                          "%.40s \xC2\xB7 %s", parent_name,
                                          held_pose->attach.on_bone()
                                              ? "Bone"
                                              : kAttachSocketLabels[std::size_t(
                                                    held_pose->attach.point)]);
                        }
                        k::VGap(15);
                        k::BeginRow(18, 6);
                        disclosure_row("Attachment", &sandbox.attach_open, attach_detail);
                        k::EndRow();
                        if (!held) {
                            // One click: attach and snap onto the nearest
                            // character's hand or head (emits its own VGap when shown).
                            give_to_character_row(d, scene, scene_count, held_poses.get(),
                                                  *item, selected_index, measuring);
                        }
                        if (sandbox.attach_open) {
                            k::VGap(10);
                            attachment_section(d, sandbox, scene, scene_count, held_poses.get(),
                                               *item, selected_index, measuring);
                        }
                    }
                    // scene.js (Kara 12-18 "change order"): the attachment before Scale; 15 between groups.
                    k::VGap(15);
                    transform("Scale###sandbox-scale", item->scale, ss::kScaleMin,
                              ss::kScaleMax, "%.2f", 6, f::Opts(f::Map::Log));
                    // Props cast real-time shadows through CSceneObject type flag
                    // 0x4000000000, so the summary reports it next to visibility.
                    char layers_detail[80];
                    std::snprintf(layers_detail, sizeof(layers_detail),
                                  "%s \xC2\xB7 Shadows %s \xC2\xB7 %s",
                                  eff_visible ? "Visible" : "Hidden",
                                  eff_shadows ? "on" : "off",
                                  eff_players ? "Players + World" : "World only");
                    k::VGap(15);
                    k::BeginRow(18, 6);
                    disclosure_row("Transform and layers", &sandbox.transform_open,
                                   layers_detail, true);
                    key_diamond(d, "##sandbox-key-transform", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[0]);
                    k::EndRow();
                    if (sandbox.transform_open) {
                        // scene.js: the rows 15 under the disclosure, 10 apart.
                        k::VGap(15);
                        if (held)
                            transform("Offset X###sandbox-px", item->position[0], -4096.f, 4096.f,
                                      "%.1f", 0, f::Snaps(16));
                        else
                            position_slider("Position X###sandbox-px", item->position[0], 0);
                        k::VGap(10);
                        if (held)
                            transform("Offset Y###sandbox-py", item->position[1], -4096.f, 4096.f,
                                      "%.1f", 1, f::Snaps(16));
                        else
                            position_slider("Position Y###sandbox-py", item->position[1], 1);
                        k::VGap(10);
                        if (held)
                            transform("Offset Z###sandbox-pz", item->position[2], -4096.f, 4096.f,
                                      "%.1f", 2, f::Snaps(16));
                        else
                            position_slider("Position Z###sandbox-pz", item->position[2], 2);
                        if (!held)
                            drop_to_ground_row();
                        k::VGap(10);
                        transform("Pitch###sandbox-pitch", item->angles[0], -90.f, 90.f,
                                  "%.0f\xC2\xB0", 3);
                        k::VGap(10);
                        transform("Yaw###sandbox-yaw", item->angles[1], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 4);
                        k::VGap(10);
                        transform("Roll###sandbox-roll", item->angles[2], -180.f, 180.f,
                                  "%.0f\xC2\xB0", 5);
                        k::VGap(10);
                        bool shadows = eff_shadows;
                        k::BeginRow(30, 6);
                        if (k::Checkbox("Visible##sandbox-prop", &visible))
                            send_flags(visible, shadows, players);
                        k::Spring(14);
                        key_diamond(d, "##sandbox-key-visible", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[2], 30);
                        k::EndRow();
                        k::VGap(10);
                        // scene.js check(..., info): the tip on the (i) 6 px after the name.
                        if (stage_check_info("Cast shadows##sandbox-prop", &shadows,
                                             "Sun and custom lights draw this object into their "
                                             "shadow maps.",
                                             false))
                            send_flags(visible, shadows, players);
                        k::VGap(10);
                        if (stage_check_info("Include in players###sandbox-prop-players", &players,
                                             "Off by default: custom lights and props stay in "
                                             "Color and World, never the Players layer.",
                                             false))
                            send_flags(visible, shadows, players);
                    }
                    if (riggable) {
                        // Pose: one calm summary row. Posing lives in the left
                        // Rig drawer; Open Rig switches to it.
                        const auto rig_poses = editor_scene_rig_snapshot();
                        const rig::Pose* rig_pose =
                            rig_poses ? rig_poses->find(item->uid) : nullptr;
                        // The Rig drawer's mode: Posed or the Bind preview.
                        const bool posed_mode =
                            rig_pose && rig_pose->preset == rig::kPosed;
                        const char* state = posed_mode ? "Pose \xC2\xB7 Posed"
                                                       : "Pose \xC2\xB7 Bind";
                        const float open_width = std::ceil(k::TextWidth("Open Rig")) + 32;
                        const float rig_width = std::ceil(k::TextWidth("3-point rig")) + 32;
                        k::VGap(15);
                        k::BeginRow(34, 8);
                        k::Text(state, t::text_muted, k::Role::Body, 18,
                                std::ceil(k::TextWidth(state)));
                        k::Spring(rig_width + 8 + open_width);
                        // One-click Key / Fill / Rim around the character: a
                        // compact popup offers three moods.
                        const bool rig_room = scene_count + 3 <= unsigned(ss::kMaxItems);
                        const bool rig_clicked =
                            k::Button("3-point rig##sandbox-three-point", rig_width,
                                      k::Btn::Secondary, !rig_room);
                        k::ItemTooltip(rig_room
                                           ? "Adds a key, fill and rim light aimed at this "
                                             "character, in one undo step."
                                           : "A 3-point rig needs three free object slots.");
                        const ImRect rig_button(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                        if (rig_clicked && !measuring)
                            ImGui::OpenPopup("##sandbox-three-point-popup");
                        three_point_popup(d, item->name[0] ? item->name : "the character",
                                          selected_index, rig_button, measuring);
                        if (k::Button("Open Rig##sandbox-open-rig", open_width,
                                      k::Btn::Secondary) &&
                            !measuring) {
                            if (studio_inspector_only_)
                                studio_right_tab_ = 1;
                            else
                                open_rail_rig_drawer();
                        }
                        k::ItemTooltip(studio_inspector_only_
                                           ? "Switch to the Rig tab to pose bones, rings and clips."
                                           : "Pose this character in the left Rig drawer: bones, "
                                             "rotate rings and quick pose.");
                        k::EndRow();
                        // Props & weapons: signature pills and Give prop /
                        // weapon... (any hero's prop or a stock weapon).
                        k::VGap(10);
                        hero_props_row(d, sandbox, scene, scene_count, held_poses.get(), *item,
                                       selected_index, measuring);
                    }
                }
                // Keyframable Constraints & 1-Click Prop Hand-Off (L2-07 / DLYCON01):
                // collapsed by default so every object inspector stays calm and compact.
                if (s.stage && item->uid) {
                    const auto cons = editor_stage_constraints_snapshot();
                    std::vector<const stage_constraints::Constraint*> mine;
                    if (cons) {
                        for (std::uint32_t ci = 0; ci < cons->constraint_count &&
                                                   ci < stage_constraints::kMaxConstraints;
                             ++ci) {
                            if (cons->constraints[ci].slave_uid == item->uid)
                                mine.push_back(&cons->constraints[ci]);
                        }
                    }
                    char con_detail[32];
                    if (!mine.empty())
                        std::snprintf(con_detail, sizeof(con_detail), "%u active",
                                      unsigned(mine.size()));
                    else
                        std::snprintf(con_detail, sizeof(con_detail), "Off");
                    k::VGap(15);
                    k::BeginRow(18, 6);
                    disclosure_row("Constraints", &sandbox.constraints_open, con_detail);
                    k::EndRow();
                    if (sandbox.constraints_open) {
                        static constexpr const char* kKindLabels[4] = {"Parent", "Point", "Orient",
                                                                       "Aim"};
                        static constexpr const char* kAnchorLabels[6] = {
                            "Origin", "Pelvis", "Chest", "Head", "Hand L", "Hand R"};
                        const double anim_t = anim_panel_time();
                        auto name_for_uid = [&](std::uint32_t uid) -> const char* {
                            for (unsigned idx = 0; idx < scene_count; ++idx) {
                                if (scene.items[idx].uid == uid)
                                    return scene.items[idx].name[0] ? scene.items[idx].name
                                                                    : "Object";
                            }
                            return "Target";
                        };
                        for (const auto* c : mine) {
                            k::VGap(8);
                            const int kind_i = std::clamp(int(c->kind), 0, 3);
                            const int anch_i = std::clamp(int(c->target_anchor), 0, 5);
                            char row_title[96];
                            std::snprintf(row_title, sizeof(row_title), "%s -> %.18s (%s)",
                                          kKindLabels[kind_i], name_for_uid(c->target_uid),
                                          kAnchorLabels[anch_i]);
                            k::BeginRow(18, 6);
                            bool active = !c->muted;
                            char mute_label[128];
                            std::snprintf(mute_label, sizeof(mute_label), "%s###con-mute-%u",
                                          row_title, c->id);
                            if (k::Checkbox(mute_label, &active) && !measuring) {
                                CameraPose p{};
                                p[0] = double(kConstraintOpToggleMute);
                                p[1] = active ? 0.0 : 1.0;
                                d.send(EditorAction::SceneStageConstraint, double(c->id), &p);
                            }
                            k::ItemTooltip(c->muted
                                               ? "Enable this constraint (right-click to remove)."
                                               : "Mute this constraint (right-click to remove).");
                            if (!measuring) {
                                char ctx_id[40];
                                std::snprintf(ctx_id, sizeof(ctx_id), "##con-ctx-%u", c->id);
                                if (ImGui::BeginPopupContextItem(ctx_id)) {
                                    if (ImGui::MenuItem("Remove constraint")) {
                                        CameraPose p{};
                                        p[0] = double(kConstraintOpRemove);
                                        d.send(EditorAction::SceneStageConstraint, double(c->id),
                                               &p);
                                    }
                                    ImGui::EndPopup();
                                }
                            }
                            // Visible remove (trash) button flush right on every constraint row (scene.js:15).
                            {
                                const float rm_w = 22.0f;
                                k::Spring(rm_w);
                                char rm_id[32];
                                std::snprintf(rm_id, sizeof(rm_id), "x##con-rm-%u", c->id);
                                if (k::Button(rm_id, rm_w, k::Btn::Danger) && !measuring) {
                                    CameraPose p{};
                                    p[0] = double(kConstraintOpRemove);
                                    d.send(EditorAction::SceneStageConstraint, double(c->id), &p);
                                }
                                k::ItemTooltip("Remove constraint");
                            }
                            k::EndRow();
                            k::VGap(6);
                            const float cur_inf =
                                cons ? stage_constraints::evaluate_influence(*cons, *c, anim_t)
                                     : c->influence;
                            char sl_id[48];
                            std::snprintf(sl_id, sizeof(sl_id), "Weight###con-inf-%u", c->id);
                            auto& n = d.number(sl_id, double(cur_inf) * 100.0);
                            float pct = float(std::clamp(n.value, 0.0, 100.0));
                            k::BeginColumns(6, std::max(40.0f, k::Avail() - 20.0f));
                            const auto e =
                                f::SliderLine(sl_id, &pct, 0.f, 100.f, "%.0f %%", 64, 0);
                            n.value = pct;
                            n.active = e.active;
                            if (e.released && !measuring) {
                                CameraPose p{};
                                p[0] = double(kConstraintOpSetInfluence);
                                p[1] = std::round(std::clamp(n.value / 100.0, 0.0, 1.0) * 10000.0) /
                                       10000.0;
                                p[2] = c->key_count > 0 ? 1.0 : 0.0;
                                p[3] = 0.0;
                                if (d.send(EditorAction::SceneStageConstraint, double(c->id), &p))
                                    n.pending_until = now + 0.8;
                            }
                            k::NextColumn();
                            {
                                bool keyed_here = false;
                                if (cons && c->key_count > 0 &&
                                    c->first_key + c->key_count <= cons->key_count) {
                                    for (std::uint32_t ki = 0; ki < c->key_count; ++ki) {
                                        if (std::abs(double(cons->keys[c->first_key + ki].time_s) -
                                                     anim_t) <= 0.02) {
                                            keyed_here = true;
                                            break;
                                        }
                                    }
                                }
                                const bool animated = c->key_count > 0;
                                const float s = k::Scale();
                                const ImRect cell = k::Place(14, 18);
                                ImGui::SetCursorScreenPos(cell.Min);
                                char key_id[40];
                                std::snprintf(key_id, sizeof(key_id), "##con-key-%u", c->id);
                                const ImGuiID gid = ImGui::GetID(key_id);
                                ImGui::ItemAdd(cell, gid);
                                bool hov = false, held = false;
                                const bool pressed =
                                    !measuring && ImGui::ButtonBehavior(cell, gid, &hov, &held);
                                auto* dl = ImGui::GetWindowDrawList();
                                const ImVec2 cc((cell.Min.x + cell.Max.x) * 0.5f,
                                                (cell.Min.y + cell.Max.y) * 0.5f);
                                const float r = (hov ? 6.5f : 6.0f) * s;
                                const ImVec2 pts[4]{ImVec2(cc.x, cc.y - r),
                                                    ImVec2(cc.x + r, cc.y),
                                                    ImVec2(cc.x, cc.y + r),
                                                    ImVec2(cc.x - r, cc.y)};
                                constexpr ImVec4 kGold = t::Rgb(0xE8B44A);
                                if (keyed_here) {
                                    dl->AddConvexPolyFilled(pts, 4, t::U32(kGold));
                                } else if (animated) {
                                    dl->AddConvexPolyFilled(pts, 4, t::U32(t::text_muted));
                                } else {
                                    const ImVec2 inner[4]{
                                        ImVec2(cc.x, cc.y - r + s), ImVec2(cc.x + r - s, cc.y),
                                        ImVec2(cc.x, cc.y + r - s), ImVec2(cc.x - r + s, cc.y)};
                                    dl->AddPolyline(inner, 4,
                                                    t::U32(hov ? t::text_muted : t::text_dim),
                                                    ImDrawFlags_Closed, 1.2f * s);
                                }
                                if (hov) {
                                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                                    char tip[96];
                                    if (keyed_here)
                                        std::snprintf(tip, sizeof(tip),
                                                      "Keyed at %.2f s - click to update weight",
                                                      anim_t);
                                    else if (animated)
                                        std::snprintf(tip, sizeof(tip),
                                                      "Animated - click to key weight at %.2f s",
                                                      anim_t);
                                    else
                                        std::snprintf(tip, sizeof(tip),
                                                      "Click to key weight at %.2f s", anim_t);
                                    k::ShowTooltip(tip);
                                }
                                if (pressed) {
                                    CameraPose p{};
                                    p[0] = double(kConstraintOpSetInfluence);
                                    p[1] = std::round(std::clamp(n.value / 100.0, 0.0, 1.0) *
                                                      10000.0) /
                                           10000.0;
                                    p[2] = 1.0;
                                    p[3] = 1.0;
                                    d.send(EditorAction::SceneStageConstraint, double(c->id), &p);
                                }
                            }
                            k::EndColumns();
                        }
                        std::vector<const char*> tgt_labels;
                        std::vector<unsigned> tgt_indices;
                        std::vector<bool> tgt_is_char;
                        for (unsigned idx = 0; idx < scene_count; ++idx) {
                            if (idx == selected_index || !scene.items[idx].uid)
                                continue;
                            tgt_labels.push_back(scene.items[idx].name[0] ? scene.items[idx].name
                                                                          : "Object");
                            tgt_indices.push_back(idx);
                            tgt_is_char.push_back(scene.items[idx].rig());
                        }
                        k::VGap(10);
                        if (tgt_labels.empty()) {
                            k::Notice("Place another object or hero to constrain to.",
                                      t::text_dim);
                        } else {
                            if (sandbox.constraint_target_idx >= int(tgt_labels.size()))
                                sandbox.constraint_target_idx = 0;
                            k::VGap(10);
                            if (!mine.empty()) {
                                if (k::Button("Bake to Move keys##con-bake", 0,
                                              k::Btn::Secondary) &&
                                    !measuring) {
                                    CameraPose p{};
                                    p[0] = double(kConstraintOpBake);
                                    p[1] = 1.0;
                                    p[2] = 30.0;
                                    d.send(EditorAction::SceneStageConstraint,
                                           double(selected_index), &p);
                                }
                                k::ItemTooltip(
                                    "Samples the constrained motion into standard Anim Move keys "
                                    "and removes the constraints in one Undo step.");
                                k::VGap(12);
                                k::Divider();
                                k::VGap(12);
                            }
                            k::BeginRow(34, 10);
                            k::Label("Type", 76);
                            k::Dropdown("##con-kind", &sandbox.constraint_kind, kKindLabels, 4, 0);
                            k::EndRow();
                            k::VGap(10);
                            k::BeginRow(34, 10);
                            k::Label("Target", 76);
                            k::Dropdown("##con-target", &sandbox.constraint_target_idx,
                                        tgt_labels.data(), int(tgt_labels.size()));
                            k::EndRow();
                            const bool target_char =
                                tgt_is_char[std::size_t(sandbox.constraint_target_idx)];
                            const unsigned target_scene_idx =
                                tgt_indices[std::size_t(sandbox.constraint_target_idx)];
                            const std::uint32_t target_uid = scene.items[target_scene_idx].uid;
                            if (target_char) {
                                k::VGap(10);
                                static constexpr const char* kConAnchorChoices[7] = {
                                    "Origin", "Pelvis", "Chest", "Head", "Hand L", "Hand R",
                                    "Pick bone...",
                                };
                                char anchor_closed[96];
                                if (sandbox.constraint_bone_key != 0 &&
                                    sandbox.constraint_bone_name[0] != '\0')
                                    std::snprintf(anchor_closed, sizeof(anchor_closed), "Bone: %s",
                                                  sandbox.constraint_bone_name);
                                else
                                    std::snprintf(anchor_closed, sizeof(anchor_closed), "%s",
                                                  kAnchorLabels[std::clamp(sandbox.constraint_anchor, 0, 5)]);
                                k::BeginRow(34, 10);
                                k::Label("Anchor", 76);
                                const ImVec2 con_anchor = ImGui::GetCursorScreenPos();
                                const int picked_a =
                                    f::Combo("##con-anchor", sandbox.constraint_anchor,
                                             kConAnchorChoices, 7, anchor_closed, 110.0f);
                                if (picked_a >= 0 && !measuring) {
                                    if (picked_a == 6) {
                                        sandbox.bone_picker.mode =
                                            SandboxUiState::BonePickerMode::ConstraintAnchor;
                                        sandbox.bone_picker.target_uid = target_uid;
                                        sandbox.bone_picker.target_scene_idx = target_scene_idx;
                                        sandbox.bone_picker.slave_scene_idx = selected_index;
                                        sandbox.bone_picker.search[0] = '\0';
                                        sandbox.bone_picker.hovered_key = 0;
                                        sandbox.bone_picker.anchor_screen = con_anchor;
                                        sandbox.bone_picker.opened_frame = ImGui::GetFrameCount();
                                    } else {
                                        sandbox.constraint_anchor = picked_a;
                                        sandbox.constraint_bone_key = 0;
                                        sandbox.constraint_bone_name[0] = '\0';
                                    }
                                }
                                k::EndRow();
                            }
                            k::VGap(10);
                            k::Checkbox("Maintain world offset##con-offset",
                                        &sandbox.constraint_maintain);
                            k::VGap(10);
                            const int eff_anchor = target_char ? sandbox.constraint_anchor : 0;
                            // Kara Dec 18: one blue per panel — both Add and Hand off here are Secondary!
                            k::BeginRow(34, 8);
                            const float bw = std::floor((k::Avail() - 8.0f) * 0.5f);
                            if (k::Button("Add##con-add", bw, k::Btn::Secondary) && !measuring) {
                                CameraPose p{};
                                p[0] = double(kConstraintOpAdd);
                                p[1] = double(target_scene_idx);
                                p[2] = double(sandbox.constraint_kind);
                                p[3] = double(eff_anchor);
                                p[4] = sandbox.constraint_maintain ? 1.0 : 0.0;
                                p[5] = 1.0;
                                p[6] = target_char ? double(sandbox.constraint_bone_key) : 0.0;
                                d.send(EditorAction::SceneStageConstraint, double(selected_index),
                                       &p);
                            }
                            k::ItemTooltip("Bind this object to Target with keyframable influence.");
                            if (k::Button("Hand off here##con-handoff", 0, k::Btn::Secondary) &&
                                !measuring) {
                                CameraPose p{};
                                p[0] = double(kConstraintOpHandoff);
                                p[1] = double(target_scene_idx);
                                p[2] = double(sandbox.constraint_kind);
                                p[3] = double(eff_anchor);
                                p[4] = std::clamp(sandbox.constraint_handoff_s, 0.0, 5.0);
                                d.send(EditorAction::SceneStageConstraint, double(selected_index),
                                       &p);
                            }
                            k::ItemTooltip(
                                "1-Click Prop Hand-Off: transfers control to Target at the "
                                "current Anim playhead with zero world-space pop.");
                            k::EndRow();
                        }
                    }
                }
            }
        } else {
            // Weather: the same controls, folded into the 444 px single column.
            {
                // Five sections share one narrow column and the page must hold
                // every row, the transient hero-tracks note, and Stop / restore
                // inside the 786 px drawer at 1080p. A 10 px divider gap keeps
                // that promise without touching the other pages' rhythm.
                auto weather_split = [&] {
                    k::VGap(10);
                    k::Divider();
                    k::VGap(10);
                };
                // Studio deck pages (two Kara columns each):
                // 0 Conditions, 1 Sky & Fog, 2 Ground & Lens.
                const int sub = studio_deck_sub_;
                const bool tabs = sub >= 0;
                f::Greyed dim(!live, !visual_live);
                weather::Settings w;
                const bool published = weather_runtime::panel_settings(w);
                const bool on = published && w.enabled();
                static const char* const presets[]{"Off##weather",       "Light snow##weather",
                                                   "Blizzard##weather",  "Rain storm##weather",
                                                   "Sandstorm##weather", "Dust haze##weather",
                                                   "Ground fog##weather", "Ash##weather"};
                static const char* const names[]{"Off",       "Light snow", "Blizzard",
                                                 "Rain storm", "Sandstorm",  "Dust haze",
                                                 "Ground fog", "Ash"};
                const int preset = int(w.preset);
                auto line = [&](const char* label, double value, float low, float high,
                                const char* fmt, EditorAction action,
                                f::SliderOpts opt = f::SliderOpts{}) {
                    auto& n = d.number(label, value);
                    float fv = float(n.value);
                    // weather.js: label 64 + 10 (LW 74), track 212, the value right-aligned in the rest.
                    auto e = stage_slider(label, &fv, low, high, fmt, 74, 212, opt);
                    n.value = fv;
                    d.finish(n, e, action);
                };
                char wind_detail[48], flakes_detail[24], ground_detail[32];
                std::snprintf(wind_detail, sizeof(wind_detail), "%.0f\xC2\xB0 \xC2\xB7 %.0f u/s",
                              w.wind_direction, w.wind_speed);
                const char* kinds[]{"None", "Snow", "Snow", "Rain", "Sand", "Sand", "None", "Ash"};
                std::snprintf(flakes_detail, sizeof(flakes_detail), "%s",
                              kinds[std::clamp(preset, 0, 7)]);
                const bool tracks_here = w.hero_tracks && w.coating > 0.0f &&
                                         weather::takes_tracks(static_cast<weather::Preset>(preset));
                const double track_cover =
                    tracks_here ? weather_runtime::hero_track_coverage() : -1.0;
                std::snprintf(ground_detail, sizeof(ground_detail), "%.0f%% coating%s",
                              w.coating * 100.0, track_cover >= 1.0 ? " \xC2\xB7 tracks" : "");
                constexpr float kWeatherTitleGap = 15;
                if (!studio_hide_titles_) {
                    // weather.js: the title has no (i); the body starts 20 under it.
                    k::SectionTitle("Weather");
                    k::VGap(20);
                }
                if (!tabs) {
                    // weather.js .wx-tabs: every tab as wide as its name (+ 9 each side), the rest shared.
                    static const char* const kWxTabs[4]{"Conditions", "Sky and fog",
                                                        "Ground and lens", "Particles"};
                    d.weather_tab = std::clamp(d.weather_tab, 0, 3);
                    stage_hug_segmented("##wx-page-tabs", &d.weather_tab, kWxTabs, 4, 0, 9.0f,
                                        false);
                    k::VGap(20);
                }
                if (!tabs && d.weather_tab == 3) {
                    // weather.js weather.particles: the same controls and actions as the shared
                    // Ambient particles block (Look), in the Weather drawer's look: 20 under the
                    // title, three equal items, 15 / 15, then Height, Intensity and Despawn 10 apart.
                    static constexpr int kPresetIds[3]{0, 5, 7};
                    static const char* const kPresetLabels[3]{"Confetti", "Frozen flakes",
                                                              "Crystals"};
                    int preset_idx = 0;
                    for (int i = 0; i < 3; ++i)
                        if (kPresetIds[i] == s.confetti_preset)
                            preset_idx = i;
                    k::SectionTitle("Ambient particles",
                                    "Follows the rendered camera and game time.");
                    k::VGap(20);
                    if (k::Segmented("##particle-preset", &preset_idx, kPresetLabels, 3, 0, false,
                                     true))
                        d.send(EditorAction::SetParticlePreset, kPresetIds[preset_idx]);
                    k::VGap(15);
                    check("Enable particles", s.confetti_enabled,
                          EditorAction::SetConfettiEnabled);
                    if (!measuring)
                        ambient_particles_rect_ = last_item_rect();
                    k::VGap(15);
                    {
                        f::Greyed particles_off(!s.confetti_enabled);
                        line("Height###particle-height", s.confetti_spawn_height, 100, 1500,
                             "%.0f units", EditorAction::SetConfettiSpawnHeight);
                        k::VGap(10);
                        line("Intensity###particle-intensity", s.confetti_intensity, .25f, 3.f,
                             "%.2fx", EditorAction::SetParticleIntensity,
                             f::Resets(1, f::Map::Log));
                        k::VGap(10);
                        check("Despawn on ground", s.confetti_despawn_on_ground,
                              EditorAction::SetConfettiDespawnOnGround);
                    }
                    if (s.stage) {
                        // 0.9.1's Stage FX cue row (not in the prototype): kept, in the drawer's
                        // row look (label, dim count, a hugging secondary button at the end).
                        k::VGap(15);
                        const auto fx = editor_stage_fx_snapshot();
                        const unsigned cues = fx ? fx->count : 0u;
                        char count[32];
                        if (cues)
                            std::snprintf(count, sizeof(count), "%u cue%s", cues,
                                          cues == 1 ? "" : "s");
                        else
                            std::snprintf(count, sizeof(count), "%s", "None");
                        const float browse_w =
                            std::ceil(k::TextWidth("Browse FX...") + 32.0f);
                        k::BeginRow(34, 8);
                        k::Text("Stage FX", t::text_muted, k::Role::Body, 18);
                        k::Text(count, t::text_dim, k::Role::Small, 18);
                        k::Spring(browse_w);
                        const bool fx_off = !s.ready || s.busy || !s.paused || s.playing ||
                                            s.attach_preview || s.blender_exporting || locked;
                        if (k::Button("Browse FX...##effects-browse-fx", browse_w,
                                      k::Btn::Secondary, fx_off) &&
                            !d.measuring) {
                            anim_.fx_add_override = false;
                            anim_.fx_add_time = -1.0;
                            open_fx_browser();
                        }
                        k::ItemTooltip("Add a stock particle effect to the Anim timeline at the "
                                       "playhead, on the selected object or in front of the "
                                       "camera.");
                        k::EndRow();
                    }
                } else {
                const bool show_cond = tabs ? (sub == 0) : (d.weather_tab == 0);
                const bool show_sky = tabs ? (sub == 1) : (d.weather_tab == 1);
                const bool show_ground = tabs ? (sub == 2) : (d.weather_tab == 2);
                if (sub == 0)
                    k::BeginColumns(30);
                if (show_cond) {
                    {
                        f::Greyed none(!published);
                        if (tabs) {
                            for (int row = 0; row < 2; ++row) {
                                if (row)
                                    k::VGap(2);
                                k::BeginRow(30, 4);
                                const float width = (k::Avail() - 3 * 4) / 4;
                                for (int i = row * 4; i < row * 4 + 4; ++i)
                                    if (k::Tab(presets[i], i == preset, width) && i != preset)
                                        d.send(EditorAction::SetWeatherPreset, i);
                                k::EndRow();
                            }
                        } else {
                            int p_idx = std::clamp(preset, 0, 7);
                            k::BeginRow(34, 10);
                            k::Label("Preset", 64);
                            const int pres = k::JoinedStepper("##wx-preset", &p_idx, names, 8, 0,
                                                              !published, (ImTextureID)0,
                                                              !published, !published);
                            if (pres == 1 && p_idx != preset)
                                d.send(EditorAction::SetWeatherPreset, p_idx);
                            else if (pres == -1)
                                d.send(EditorAction::SetWeatherPreset, (preset + 7) % 8);
                            else if (pres == 2)
                                d.send(EditorAction::SetWeatherPreset, (preset + 1) % 8);
                            k::EndRow();
                        }
                    }
                    k::VGap(10);
                    {
                        f::Greyed off(!on);
                        int quality = int(w.quality == weather::Quality::High);
                        static const char* const q_labels[2]{"Standard", "High"};
                        k::BeginRow(34, 10);
                        k::Label("Quality", 64);
                        if (k::Segmented("##wx-quality", &quality, q_labels, 2, 0, !on))
                            d.send(EditorAction::SetWeatherQuality, quality);
                        k::ItemTooltip("Weather detail for live preview and video exports. High adds "
                                       "finer sand, reflections and puddle ripples.");
                        k::EndRow();
                        k::VGap(15);
                        line("Intensity###weather-intensity", w.intensity, weather::kIntensityMin,
                             weather::kIntensityMax, "%.2f", EditorAction::SetWeatherIntensity,
                             f::Resets(1, f::Map::Log));
                        k::VGap(10);
                        line("Build-up###weather-build-up", w.build_up, weather::kBuildUpMin,
                             weather::kBuildUpMax, "%.0f s", EditorAction::SetWeatherBuildUp,
                             f::Resets(0, f::Map::Log1p));
                        k::ItemTooltip("Seconds from the shot start for snow, sand or wetness to "
                                       "settle. 0 starts settled.");
                    }
                } // Conditions
                auto weather_section = [&](int section, const char* label, const char* tip,
                                           const char* summary) {
                    static constexpr int kPage[]{0, 0, 2, 1, 2};
                    const int active_page = tabs ? sub : d.weather_tab;
                    if (kPage[section] != active_page)
                        return false;
                    // weather.js: the drawer's section titles carry no (i) (the Studio deck keeps it).
                    k::SectionTitle(label, tabs ? tip : nullptr, tabs ? summary : nullptr);
                    return true;
                };
                if (sub == 0)
                    k::NextColumn();
                else if (show_cond) {
                    stage_split();
                }
                if (weather_section(0, "Wind", "Moves haze, flakes and drifts around the map.",
                                    on ? wind_detail : "Wind sim")) {
                    k::VGap(tabs ? kWeatherTitleGap : 20);
                    f::Greyed off(!on);
                    // Direction: no blue progress fill (weather.js:83-84) + rotating heading arrow.
                    {
                        f::SliderOpts dir_opt = f::Resets(weather::kWindDirectionDefault);
                        dir_opt.hideFill = true;
                        line("Direction###wind-direction", w.wind_direction, 0, 360, "%.0f\xC2\xB0",
                             EditorAction::SetWindDirection, dir_opt);
                        f::ReadoutRects rr{};
                        if (f::FindReadout("Direction###wind-direction", &rr)) {
                            const float sc = k::Scale();
                            auto* wdl = ImGui::GetWindowDrawList();
                            const float rad = float(-w.wind_direction) * 0.01745329f;
                            const float ca = std::cos(rad), sa = std::sin(rad);
                            // weather.js .wx-heading: a 12 px arrow 4 px before the value text.
                            char dir_text[24];
                            std::snprintf(dir_text, sizeof(dir_text), "%.0f\xC2\xB0",
                                          w.wind_direction);
                            const float dir_w = std::ceil(k::TextWidth(dir_text)) * sc;
                            const ImVec2 ac(rr.value.Max.x - dir_w - 4.0f * sc - 6.0f * sc,
                                            (rr.value.Min.y + rr.value.Max.y) * 0.5f);
                            const float r = 4.5f * sc;
                            const ImU32 acol = t::U32(on ? t::text_muted : t::icon_disabled);
                            const ImVec2 p0(ac.x - ca * r, ac.y - sa * r);
                            const ImVec2 p1(ac.x + ca * r, ac.y + sa * r);
                            wdl->AddLine(p0, p1, acol, 1.2f * sc);
                            const ImVec2 h1(p1.x - (ca * 2.8f - sa * 2.5f) * sc,
                                            p1.y - (sa * 2.8f + ca * 2.5f) * sc);
                            const ImVec2 h2(p1.x - (ca * 2.8f + sa * 2.5f) * sc,
                                            p1.y - (sa * 2.8f - ca * 2.5f) * sc);
                            wdl->AddLine(p1, h1, acol, 1.2f * sc);
                            wdl->AddLine(p1, h2, acol, 1.2f * sc);
                        }
                    }
                    k::VGap(10);
                    line("Speed###wind-speed", w.wind_speed, weather::kWindSpeedMin,
                         weather::kWindSpeedMax, "%.0f units/s", EditorAction::SetWindSpeed,
                         f::Opts(f::Map::Log1p));
                    k::VGap(10);
                    line("Gusts###wind-gusts", w.gusts, weather::kGustsMin,
                         weather::kGustsMax, "%.2f", EditorAction::SetWindGusts,
                         f::Resets(0.6f));
                    k::VGap(10);
                    {
                        bool wakes = w.hero_wakes;
                        if (stage_check_info("Hero wakes", &wakes,
                                             "Heroes part the wind, haze and flakes around them.",
                                             false))
                            d.send(EditorAction::SetWeatherHeroWakes, wakes ? 1 : 0);
                    }
                }
                if (show_cond) {
                    stage_split();
                }
                if (weather_section(1, "Precipitation", "Snow, rain, sand and ash flakes.",
                                    on ? flakes_detail : "Flakes")) {
                    k::VGap(tabs ? kWeatherTitleGap : 20);
                    f::Greyed off(!on);
                    line("Size###flake-size", w.flake_size, weather::kFlakeSizeMin,
                         weather::kFlakeSizeMax, "%.2fx", EditorAction::SetFlakeSize,
                         f::Resets(1, f::Map::Log));
                    k::VGap(10);
                    line("Density###flake-density", w.density, weather::kDensityMin,
                         weather::kDensityMax, "%.2fx", EditorAction::SetPrecipitationDensity,
                         f::Resets(1, f::Map::Log));
                }
                if (sub == 0)
                    k::EndColumns();
                else if (sub == 2)
                    k::BeginColumns(30);
                if (weather_section(
                        2, "Ground and haze",
                        "Coating settles where open sky is above; haze rises to the ceiling.",
                        on ? ground_detail : "Surfaces")) {
                    k::VGap(kWeatherTitleGap);
                    lens_rain::Controls surface;
                    const bool surface_published = lens_rain_runtime::panel_settings(surface);
                    const bool wet_active = surface_published && surface.wet_ground > 0.0f;
                    {
                        f::Greyed off(!on);
                        line("Coating###weather-coating", w.coating, weather::kCoatingMin,
                             weather::kCoatingMax, "%.2f", EditorAction::SetWeatherCoating);
                    }
                    k::VGap(10);
                    {
                        f::Greyed no_cover(
                            !wet_active &&
                            (!on || !weather::takes_tracks(static_cast<weather::Preset>(preset))));
                        check("Hero tracks", w.hero_tracks, EditorAction::SetWeatherHeroTracks);
                        k::ItemTooltip(s.stage ? "Heroes leave footprints in snow, sand, dust "
                                                 "and ash, and ripple wet ground."
                                               : "Heroes leave footprints in snow, sand, dust "
                                                 "and ash, and ripple and splash on wet ground. "
                                                 "Dolly keeps where they walk while the replay "
                                                 "plays.");
                    }
                    if (!s.stage && on && tracks_here && track_cover >= 0.0 &&
                        track_cover < 1.0) {
                        k::VGap(10);
                        k::Notice("Tracks here appear once the replay is read or played.");
                    }
                    k::VGap(15);
                    {
                        f::Greyed no_surface(!surface_published);
                        line("Wetness###weather-wet-ground", surface.wet_ground,
                             lens_rain::kWetGroundRange.low, lens_rain::kWetGroundRange.high,
                             "%.2f", EditorAction::SetWetGround, f::Resets(0));
                        k::ItemTooltip("Darkens flat ground with a glossy sheen and fills "
                                       "puddles; hero footsteps ripple and splash. Works with "
                                       "or without a weather preset; wetter in rain. 0 is off.");
                    }
                    k::VGap(10);
                    {
                        f::Greyed off(!on);
                        line("Ceiling###weather-ceiling", w.height_ceiling,
                             weather::kHeightCeilingMin, weather::kHeightCeilingMax, "%.0f units",
                             EditorAction::SetWeatherHeightCeiling, f::Opts(f::Map::Log));
                        k::VGap(15);
                        check("Include in Effects layer", w.include_in_effects,
                              EditorAction::SetWeatherIncludeEffects);
                        k::ItemTooltip(
                            "Weather is always in Color and World, never in Players or Depth.");
                    }
                }
                atmosphere::Settings atmo;
                const bool atmo_published = weather_runtime::panel_atmosphere(atmo);
                lens_rain::Controls lens;
                const bool lens_published = lens_rain_runtime::panel_settings(lens);
                const bool raining = on && preset == int(weather::Preset::RainStorm);
                {
                    const unsigned sky_choice = atmosphere::choice_of(atmo.sky_kind, atmo.sky_index);
                    char fog_detail[24], sky_detail[40];
                    if (atmo_published && atmo.fog_on())
                        std::snprintf(fog_detail, sizeof(fog_detail), "%.0f%%",
                                      atmo.fog_alpha * 100.0);
                    else
                        std::snprintf(fog_detail, sizeof(fog_detail), "Off");
                    std::snprintf(sky_detail, sizeof(sky_detail), "%s",
                                  atmo_published && atmo.sky_on()
                                      ? atmosphere::choice_label(sky_choice)
                                      : "Map sky");
                    if (show_sky) {
                        if (tabs)
                            k::BeginColumns(30);
                        k::SectionTitle("Fog", tabs ? "Fog overlay; works with or without weather." : nullptr,
                                        tabs ? fog_detail : nullptr);
                        k::VGap(15);
                        f::Greyed none(!atmo_published);
                        const double now = ImGui::GetTime();
                        if (!d.fog_dirty && now >= d.fog_hold_until)
                            for (int c = 0; c < 3; ++c)
                                d.fog_edit[c] = atmo.fog_color[c];
                        auto send_fog = [&](const double colour[3]) {
                            CameraPose p{};
                            for (int c = 0; c < 3; ++c)
                                p[c] = std::clamp(colour[c], 0.0, 1.0);
                            p[3] = 1;
                            if (d.send(EditorAction::SetFogColor, 0, &p))
                                d.fog_hold_until = now + 1;
                        };
                        k::BeginRow(34, 10);
                        k::Label("Color", 64);
                        const float scale = k::Scale();
                        char hex[16];
                        std::snprintf(hex, sizeof(hex), "%02X%02X%02X",
                                      int(std::lround(d.fog_edit[0] * 255.0)),
                                      int(std::lround(d.fog_edit[1] * 255.0)),
                                      int(std::lround(d.fog_edit[2] * 255.0)));
                        // kit-color.js colour field: chip + hex, hugging.
                        const ImRect swatch = k::Place(stage_colour_field_width(hex), 34);
                        ImGui::SetCursorScreenPos(swatch.Min);
                        const ImGuiID swatch_id = ImGui::GetID("##fog-color-swatch");
                        ImGui::ItemAdd(swatch, swatch_id);
                        bool hovered = false, held = false;
                        const bool pressed = !measuring && ImGui::ButtonBehavior(
                                                               swatch, swatch_id, &hovered, &held);
                        auto* dl = ImGui::GetWindowDrawList();
                        stage_colour_field(dl, swatch,
                                           ImVec4(float(d.fog_edit[0]), float(d.fog_edit[1]),
                                                  float(d.fog_edit[2]), 1),
                                           hex);
                        if (pressed && !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled))
                            ImGui::OpenPopup("##fog-color-popup");
                        if (hovered)
                            k::ShowTooltip("Pick the fog colour");
                        {
                            constexpr float kFogPopupW = 240;
                            constexpr float kFogPopupH = 264;
                            const float pw = kFogPopupW * scale;
                            const float ph = kFogPopupH * scale;
                            const ImVec2 display = ImGui::GetIO().DisplaySize;
                            float px = swatch.Min.x;
                            float py = swatch.Max.y + 6 * scale;
                            if (py + ph > display.y - 4 * scale)
                                py = std::max(4 * scale, swatch.Min.y - 6 * scale - ph);
                            if (px + pw > display.x - 4 * scale)
                                px = std::max(4 * scale, display.x - pw - 4 * scale);
                            if (studio_upward_drawer_)
                                studio_popup_beside(rail_drawer_rects_[1], rail_drawer_rects_[6],
                                                    rail_drawer_rects_[7], swatch, pw, ph, scale,
                                                    px, py);
                            ImGui::SetNextWindowPos(ImVec2(px, py), ImGuiCond_Appearing);
                        }
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                            ImVec2(10 * scale, 10 * scale));
                        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
                        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
                        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
                        if (ImGui::BeginPopup("##fog-color-popup")) {
                            const ImVec2 display = ImGui::GetIO().DisplaySize;
                            const ImVec2 psz = ImGui::GetWindowSize();
                            const ImVec2 ppos = ImGui::GetWindowPos();
                            if (psz.y > 0 && ppos.y + psz.y > display.y - 4 * scale)
                                ImGui::SetWindowPos(
                                    ImVec2(ppos.x,
                                           std::max(4 * scale, display.y - psz.y - 4 * scale)));
                            float rgb[3] = {float(d.fog_edit[0]), float(d.fog_edit[1]),
                                            float(d.fog_edit[2])};
                            ImGui::SetNextItemWidth(220 * scale);
                            if (ImGui::ColorPicker3("##fog-hsv", rgb,
                                                    ImGuiColorEditFlags_NoSidePreview |
                                                        ImGuiColorEditFlags_NoSmallPreview |
                                                        ImGuiColorEditFlags_NoLabel |
                                                        ImGuiColorEditFlags_NoOptions |
                                                        ImGuiColorEditFlags_PickerHueBar |
                                                        ImGuiColorEditFlags_DisplayHex)) {
                                for (int c = 0; c < 3; ++c)
                                    d.fog_edit[c] = rgb[c];
                                d.fog_dirty = true;
                            }
                            if (!measuring && d.fog_dirty &&
                                (now >= d.fog_commit_at || ImGui::IsItemDeactivatedAfterEdit() ||
                                 !ImGui::IsMouseDown(0))) {
                                send_fog(d.fog_edit);
                                d.fog_dirty = false;
                                d.fog_commit_at = now + .08;
                            }
                            ImGui::EndPopup();
                        } else if (d.fog_dirty && !measuring) {
                            send_fog(d.fog_edit);
                            d.fog_dirty = false;
                        }
                        ImGui::PopStyleColor(2);
                        ImGui::PopStyleVar(2);
                        const float fog_rst_w =
                            std::ceil(24.0f + k::TextWidth("Reset", k::Role::BodyMedium));
                        k::Spring(fog_rst_w);
                        if (stage_reset_button("Reset##fog-reset",
                                      !atmo.fog_on() && !atmo.fog_clear_indoors &&
                                          atmo.fog_start == atmosphere::kFogStartDefault &&
                                          atmo.fog_end == atmosphere::kFogEndDefault &&
                                          atmo.fog_color[0] == atmosphere::kFogColorDefault[0] &&
                                          atmo.fog_color[1] == atmosphere::kFogColorDefault[1] &&
                                          atmo.fog_color[2] == atmosphere::kFogColorDefault[2])) {
                            d.fog_hold_until = -1;
                            d.fog_dirty = false;
                            d.send(EditorAction::ResetAtmosphere, 0);
                        }
                        k::ItemTooltip("Turns the fog layer off and restores its colour and reach.");
                        k::EndRow();
                        k::VGap(15);
                        line("Opacity###fog-opacity", atmo.fog_alpha * 100.0, 0, 100, "%.0f%%",
                             EditorAction::SetFogOpacity, f::Resets(0));
                        k::VGap(10);
                        {
                            f::Greyed fog_off(!atmo.fog_on());
                            line("Start###fog-start", atmo.fog_start, atmosphere::kFogStartMin,
                                 atmosphere::kFogStartMax, "%.0f units", EditorAction::SetFogStart,
                                 f::Resets(atmosphere::kFogStartDefault, f::Map::Log1p));
                            k::VGap(10);
                            line("End###fog-end", atmo.fog_end, atmosphere::kFogEndMin,
                                 atmosphere::kFogEndMax, "%.0f units", EditorAction::SetFogEnd,
                                 f::Resets(atmosphere::kFogEndDefault, f::Map::Log));
                        }
                        k::VGap(10);
                        check("Clear indoors", atmo.fog_clear_indoors,
                              EditorAction::SetFogClearIndoors);
                        if (tabs) {
                            k::NextColumn();
                        } else {
                            stage_split();
                        }
                        k::SectionTitle("Sky", tabs ? "Swapped far sky; works with or without weather." : nullptr,
                                        tabs ? sky_detail : nullptr);
                        k::VGap(15);
                        static const auto sky_labels = [] {
                            std::array<const char*, atmosphere::kSkyChoiceCount> out{};
                            for (std::uint32_t i = 0; i < atmosphere::kSkyChoiceCount; ++i)
                                out[i] = atmosphere::choice_label(i);
                            return out;
                        }();
                        int choice = int(sky_choice);
                        if (row_dropdown("Image", "##sky-choice", &choice, sky_labels.data(),
                                         int(sky_labels.size()), false, 0, 64) &&
                            unsigned(choice) != sky_choice)
                            d.send(EditorAction::SetSky, choice);
                        if (atmo.sky_kind == atmosphere::SkyKind::Custom) {
                            const std::string& path = atmo.sky_path;
                            const std::size_t slash = path.find_last_of("/\\");
                            const std::string name =
                                slash == std::string::npos ? path : path.substr(slash + 1);
                            k::VGap(8);
                            k::BeginRow(34, 6);
                            const std::string fitted = sandbox_fit(
                                name.empty() ? std::string_view("No image") : std::string_view(name),
                                k::Avail() - 96 - 12, k::Role::Small);
                            k::Text(fitted.c_str(), t::text_dim, k::Role::Small, 34, k::HUG);
                            k::Spring(96);
                            if (k::Button("Browse...##sky-browse", 96, k::Btn::Secondary))
                                d.send(EditorAction::SetSky,
                                       atmosphere::choice_of(atmosphere::SkyKind::Custom, 0));
                            k::EndRow();
                        }
                        k::VGap(15);
                        {
                            f::Greyed sky_off(!atmo.sky_on());
                            line("Yaw###sky-yaw", atmo.sky_yaw, atmosphere::kSkyYawMin,
                                 atmosphere::kSkyYawMax, "%.0f\xC2\xB0", EditorAction::SetSkyYaw,
                                 f::Resets(0));
                            k::VGap(10);
                            line("Exposure###sky-exposure", atmo.sky_exposure,
                                 atmosphere::kSkyExposureMin, atmosphere::kSkyExposureMax, "%.2fx",
                                 EditorAction::SetSkyExposure, f::Resets(1, f::Map::Log));
                            k::VGap(10);
                            if (!d.sky_tint_dirty && now >= d.sky_tint_hold_until)
                                for (int c = 0; c < 3; ++c)
                                    d.sky_tint_edit[c] = atmo.sky_tint[c];
                            auto send_sky_tint = [&](const double colour[3]) {
                                CameraPose p{};
                                for (int c = 0; c < 3; ++c)
                                    p[c] = std::clamp(colour[c], 0.0, 1.0);
                                p[3] = 1;
                                if (d.send(EditorAction::SetSkyTint, 0, &p))
                                    d.sky_tint_hold_until = now + 1;
                            };
                            k::BeginRow(34, 10);
                            k::Label("Tint", 64);
                            char tint_hex[16];
                            std::snprintf(tint_hex, sizeof(tint_hex), "%02X%02X%02X",
                                          int(std::lround(d.sky_tint_edit[0] * 255.0)),
                                          int(std::lround(d.sky_tint_edit[1] * 255.0)),
                                          int(std::lround(d.sky_tint_edit[2] * 255.0)));
                            const ImRect tint_swatch =
                                k::Place(stage_colour_field_width(tint_hex), 34);
                            ImGui::SetCursorScreenPos(tint_swatch.Min);
                            const ImGuiID tint_id = ImGui::GetID("##sky-tint-swatch");
                            ImGui::ItemAdd(tint_swatch, tint_id);
                            bool tint_hov = false, tint_held = false;
                            const bool tint_pressed =
                                !measuring && ImGui::ButtonBehavior(tint_swatch, tint_id,
                                                                    &tint_hov, &tint_held);
                            stage_colour_field(dl, tint_swatch,
                                               ImVec4(float(d.sky_tint_edit[0]),
                                                      float(d.sky_tint_edit[1]),
                                                      float(d.sky_tint_edit[2]), 1),
                                               tint_hex);
                            if (tint_pressed && !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled))
                                ImGui::OpenPopup("##sky-tint-popup");
                            if (tint_hov)
                                k::ShowTooltip("Tint the swapped sky (white is neutral).");
                            {
                                constexpr float kTintPopupW = 240;
                                constexpr float kTintPopupH = 264;
                                const float pw = kTintPopupW * scale;
                                const float ph = kTintPopupH * scale;
                                const ImVec2 display = ImGui::GetIO().DisplaySize;
                                float px = tint_swatch.Min.x;
                                float py = tint_swatch.Max.y + 6 * scale;
                                if (py + ph > display.y - 4 * scale)
                                    py = std::max(4 * scale, tint_swatch.Min.y - 6 * scale - ph);
                                if (px + pw > display.x - 4 * scale)
                                    px = std::max(4 * scale, display.x - pw - 4 * scale);
                                if (studio_upward_drawer_)
                                    studio_popup_beside(rail_drawer_rects_[1],
                                                        rail_drawer_rects_[6],
                                                        rail_drawer_rects_[7], tint_swatch, pw, ph,
                                                        scale, px, py);
                                ImGui::SetNextWindowPos(ImVec2(px, py), ImGuiCond_Appearing);
                            }
                            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                                ImVec2(10 * scale, 10 * scale));
                            ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
                            ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
                            ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
                            if (ImGui::BeginPopup("##sky-tint-popup")) {
                                const ImVec2 display = ImGui::GetIO().DisplaySize;
                                const ImVec2 psz = ImGui::GetWindowSize();
                                const ImVec2 ppos = ImGui::GetWindowPos();
                                if (psz.y > 0 && ppos.y + psz.y > display.y - 4 * scale)
                                    ImGui::SetWindowPos(
                                        ImVec2(ppos.x, std::max(4 * scale,
                                                                display.y - psz.y - 4 * scale)));
                                float rgb[3] = {float(d.sky_tint_edit[0]),
                                                float(d.sky_tint_edit[1]),
                                                float(d.sky_tint_edit[2])};
                                ImGui::SetNextItemWidth(220 * scale);
                                if (ImGui::ColorPicker3("##sky-tint-hsv", rgb,
                                                        ImGuiColorEditFlags_NoSidePreview |
                                                            ImGuiColorEditFlags_NoSmallPreview |
                                                            ImGuiColorEditFlags_NoLabel |
                                                            ImGuiColorEditFlags_NoOptions |
                                                            ImGuiColorEditFlags_PickerHueBar |
                                                            ImGuiColorEditFlags_DisplayHex)) {
                                    for (int c = 0; c < 3; ++c)
                                        d.sky_tint_edit[c] = rgb[c];
                                    d.sky_tint_dirty = true;
                                }
                                if (!measuring && d.sky_tint_dirty &&
                                    (now >= d.sky_tint_commit_at ||
                                     ImGui::IsItemDeactivatedAfterEdit() ||
                                     !ImGui::IsMouseDown(0))) {
                                    send_sky_tint(d.sky_tint_edit);
                                    d.sky_tint_dirty = false;
                                    d.sky_tint_commit_at = now + .08;
                                }
                                ImGui::EndPopup();
                            } else if (d.sky_tint_dirty && !measuring) {
                                send_sky_tint(d.sky_tint_edit);
                                d.sky_tint_dirty = false;
                            }
                            ImGui::PopStyleColor(2);
                            ImGui::PopStyleVar(2);
                            const float sky_rst_w =
                                std::ceil(24.0f + k::TextWidth("Reset sky", k::Role::BodyMedium));
                            k::Spring(sky_rst_w);
                            if (stage_reset_button("Reset sky##sky-reset", false)) {
                                d.sky_tint_hold_until = -1;
                                d.sky_tint_dirty = false;
                                d.send(EditorAction::ResetAtmosphere, 1);
                            }
                            k::ItemTooltip("Back to the map's own sky.");
                            k::EndRow();
                            int sun_idx = -1;
                            if (scene_published) {
                                if (scene.selected < scene_count &&
                                    scene.items[scene.selected].is_light &&
                                    scene.items[scene.selected].light_type ==
                                        ss::kWireDirectional) {
                                    sun_idx = int(scene.selected);
                                } else {
                                    for (unsigned i = 0; i < scene_count; ++i) {
                                        if (scene.items[i].is_light &&
                                            scene.items[i].light_type == ss::kWireDirectional) {
                                            sun_idx = int(i);
                                            break;
                                        }
                                    }
                                }
                            }
                            k::VGap(15);
                            k::BeginRow(34, 8);
                            bool lock_sun = d.sky_lock_sun && sun_idx >= 0;
                            if (k::Checkbox("Lock sun to sky##sky-lock-sun", &lock_sun,
                                            sun_idx < 0)) {
                                d.sky_lock_sun = lock_sun;
                                d.sky_lock_prev_yaw = atmo.sky_yaw;
                                if (!d.sky_lock_sun && d.sky_lock_dirty) {
                                    scene_sandbox_runtime::clear_drag_override();
                                    d.sky_lock_dirty = false;
                                }
                            }
                            const float align_w = std::ceil(k::TextWidth("Align to sun") + 32.0f);
                            k::Spring(align_w);
                            if (k::Button("Align to sun##sky-align-sun", align_w, k::Btn::Secondary,
                                          sun_idx < 0)) {
                                const auto& sun = scene.items[sun_idx];
                                double target_yaw =
                                    std::fmod(std::fmod(sun.angles[1] + 180.0, 360.0) + 360.0,
                                              360.0);
                                d.sky_lock_prev_yaw = target_yaw;
                                d.send(EditorAction::SetSkyYaw, target_yaw);
                            }
                            k::EndRow();
                            if (!measuring && d.sky_lock_sun && sun_idx >= 0) {
                                const auto& sun = scene.items[sun_idx];
                                if (d.sky_lock_prev_yaw < 0.0)
                                    d.sky_lock_prev_yaw = atmo.sky_yaw;
                                const double raw_delta = atmo.sky_yaw - d.sky_lock_prev_yaw;
                                if (std::abs(raw_delta) > 1e-3) {
                                    double delta = std::fmod(raw_delta + 540.0, 360.0) - 180.0;
                                    if (!d.sky_lock_dirty ||
                                        d.sky_lock_sun_idx != unsigned(sun_idx)) {
                                        d.sky_lock_sun_pose = {
                                            sun.position[0], sun.position[1], sun.position[2],
                                            sun.angles[0],   sun.angles[1],   sun.angles[2],
                                            sun.scale};
                                        d.sky_lock_sun_idx = unsigned(sun_idx);
                                    }
                                    double next_yaw =
                                        std::fmod(std::fmod(d.sky_lock_sun_pose[4] + delta + 180.0,
                                                            360.0) +
                                                      360.0,
                                                  360.0) -
                                        180.0;
                                    d.sky_lock_sun_pose[4] = next_yaw;
                                    const float pos[3] = {float(d.sky_lock_sun_pose[0]),
                                                          float(d.sky_lock_sun_pose[1]),
                                                          float(d.sky_lock_sun_pose[2])};
                                    const float ang[3] = {float(d.sky_lock_sun_pose[3]),
                                                          float(d.sky_lock_sun_pose[4]),
                                                          float(d.sky_lock_sun_pose[5])};
                                    scene_sandbox_runtime::set_drag_override(
                                        sun.uid, pos, ang, float(d.sky_lock_sun_pose[6]));
                                    d.sky_lock_dirty = true;
                                    d.sky_lock_prev_yaw = atmo.sky_yaw;
                                }
                                if (d.sky_lock_dirty && !ImGui::IsMouseDown(0)) {
                                    scene_sandbox_runtime::clear_drag_override();
                                    d.send(EditorAction::SceneSandboxTransform,
                                           double(d.sky_lock_sun_idx), &d.sky_lock_sun_pose);
                                    d.sky_lock_dirty = false;
                                }
                            } else if (!measuring && d.sky_lock_dirty) {
                                scene_sandbox_runtime::clear_drag_override();
                                d.sky_lock_dirty = false;
                            }
                        }
                        if (tabs)
                            k::EndColumns();
                    }
                }
                if (sub == 2)
                    k::NextColumn();
                else if (show_ground) {
                    stage_split();
                }
                {
                    const char* lens_detail = lens_published && lens.enabled
                                                  ? (raining ? "Rain on lens" : "Waiting for rain")
                                                  : "Dry lens";
                    if (weather_section(4, "Lens",
                                        "Raindrops and runoff across the camera lens.",
                                        lens_detail)) {
                        k::VGap(kWeatherTitleGap);
                        // Kara weather.js: Lens works independently even when weather preset is Off.
                        f::Greyed off(!lens_published);
                        check("Rain on the lens", lens.enabled, EditorAction::SetLensRain);
                        k::ItemTooltip("Drops land, run down and leave trails. Under a roof no new drops "
                                       "land. Drawn on Color and World only.");
                        k::VGap(15);
                        f::Greyed lens_off(!lens.enabled);
                        line("Amount###lens-amount", lens.look.amount, lens_rain::kRanges[0].low,
                             lens_rain::kRanges[0].high, "%.2f", EditorAction::SetLensAmount,
                             f::Resets(.35));
                        k::VGap(10);
                        line("Drop size###lens-size", lens.look.size, lens_rain::kRanges[1].low,
                             lens_rain::kRanges[1].high, "%.2fx", EditorAction::SetLensSize,
                             f::Resets(1, f::Map::Log));
                        k::VGap(10);
                        line("Motion###lens-motion", lens.motion_reaction,
                             lens_rain::kMotionReactionRange.low, lens_rain::kMotionReactionRange.high,
                             "%.2f", EditorAction::SetLensMotionReaction, f::Resets(0));
                        k::VGap(15);
                        k::Disclosure("Runoff and glass", &d.lens_detail);
                        if (d.lens_detail) {
                            k::VGap(15);
                            line("Slide###lens-slide", lens.look.slide, lens_rain::kRanges[2].low,
                                 lens_rain::kRanges[2].high, "%.2f", EditorAction::SetLensSlide,
                                 f::Resets(1));
                            k::VGap(10);
                            line("Trails###lens-trails", lens.look.trails, lens_rain::kRanges[3].low,
                                 lens_rain::kRanges[3].high, "%.2f", EditorAction::SetLensTrails,
                                 f::Resets(.35));
                            k::VGap(10);
                            line("Refraction###lens-refraction", lens.look.refraction,
                                 lens_rain::kRanges[4].low, lens_rain::kRanges[4].high, "%.2f",
                                 EditorAction::SetLensRefraction, f::Resets(.75));
                            k::VGap(10);
                            line("Softness###lens-softness", lens.look.softness,
                                 lens_rain::kRanges[5].low, lens_rain::kRanges[5].high, "%.2f",
                                 EditorAction::SetLensSoftness, f::Resets(.5));
                        }
                    }
                }
                if (sub == 2)
                    k::EndColumns();
                } // !Particles tab
            }
        }
        if (measuring && dedicated_side_page)
            sandbox.page = saved_page;
    } else if (tab == 9) {
        // Kara's Settings drawer (KARA_OVERLAY_SPEC.md section 5):
        // Viewport gizmos only, live-updating, quiet Reset defaults at end, no footer.
        auto& sandbox = d.sandbox;
        const double now = ImGui::GetTime();
        if (const auto scene_ptr = editor_scene_sandbox_snapshot()) {
            sandbox.catalog_cache.update(std::string_view(scene_ptr->cache_dir.data()), now);
            viewport_settings_load(sandbox, sandbox.catalog_cache.cache_dir());
        }
        // settings.js: rows 25 under the title; the two size lines (label 132, track 174) and
        // the two options 10 apart, the groups 15 apart, Reset defaults flush right in a 34 row.
        k::SectionTitle("Viewport gizmos");
        k::VGap(25);
        bool settings_changed = false;
        {
            float pct = std::round(std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f) * 100.0f);
            auto opts = f::Resets(100.0f);
            opts.snapStep = 10.0f;
            const auto e = replay_ui::slider_line("3D gizmos and rings###rail-gizmo-size", &pct, 50.0f,
                                                  200.0f, "%.0f %%", 132, 174, opts);
            if (!measuring && (e.changed || e.released)) {
                sandbox.gizmo_scale = std::clamp(pct / 100.0f, 0.5f, 2.0f);
                if (e.released)
                    settings_changed = true;
            }
        }
        k::VGap(10);
        {
            float pct = std::round(std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f) * 100.0f);
            auto opts = f::Resets(100.0f);
            opts.snapStep = 10.0f;
            const auto e = replay_ui::slider_line("Bone dots and IK###rail-bone-size", &pct, 50.0f,
                                                  200.0f, "%.0f %%", 132, 174, opts);
            if (!measuring && (e.changed || e.released)) {
                sandbox.bone_dot_scale = std::clamp(pct / 100.0f, 0.5f, 2.0f);
                if (e.released)
                    settings_changed = true;
            }
        }
        k::VGap(15);
        if (k::Checkbox("Constant screen-space size##rail-gizmo-const",
                        &sandbox.gizmo_constant_screen) &&
            !measuring)
            settings_changed = true;
        k::VGap(10);
        if (k::Checkbox("Shape rig bone controls##rail-shape-rig", &sandbox.rig_shape_controls) &&
            !measuring)
            settings_changed = true;
        k::VGap(15);
        const bool modified = std::abs(sandbox.gizmo_scale - 1.0f) > 0.005f ||
                              std::abs(sandbox.bone_dot_scale - 1.0f) > 0.005f ||
                              sandbox.gizmo_constant_screen || sandbox.rig_shape_controls;
        const float reset_w = replay_ui::tool_button_width(
            "Reset defaults##rail-settings-reset", replay_ui::Glyph::None, replay_ui::Tone::QuietText);
        k::BeginRow(34, 0);
        k::Spring(reset_w);
        if (replay_ui::tool_button("Reset defaults##rail-settings-reset", replay_ui::Glyph::None,
                                   replay_ui::Tone::QuietText, !modified, reset_w) &&
            !measuring) {
            sandbox.gizmo_scale = 1.0f;
            sandbox.bone_dot_scale = 1.0f;
            sandbox.gizmo_constant_screen = false;
            sandbox.rig_shape_controls = false;
            settings_changed = true;
        }
        k::EndRow();
        if (!measuring && settings_changed)
            viewport_settings_save(sandbox);
    } else if (tab == 7) {
        draw_rig_drawer(s, measuring);
    } else if (tab == 4) {
        {
            // Optional so the Blender export section can leave the busy dimming:
            // a running .blend export keeps Dolly busy but must stay cancellable.
            std::optional<f::Greyed> dim(std::in_place, !live, !visual_live);
            const bool recording =
                rec.state == video::State::starting || rec.state == video::State::recording;
            const bool finishing = rec.state == video::State::finalizing;
            // A live stage records its camera path only: Player POV and the
            // replay duration read a replay's players and ticks.
            const bool pov = s.video_pov && !s.stage;
            // Source as two pills: the built camera path (or bone camera), or
            // Deadlock's normal F9 / hero view recorded for Replay duration
            // (Player POV) with no camera path at all. The creator quick path.
            auto video_source_pills = [&](const char* camera_id, const char* pov_id) {
                k::BeginRow(30, 6);
                k::Label("Source", 84);
                if (k::Tab(camera_id, !pov) && pov)
                    d.send(EditorAction::SetVideoSource, 0);
                k::ItemTooltip("Records the camera path you built (or the bone camera).");
                if (k::Tab(pov_id, pov) && !pov)
                    d.send(EditorAction::SetVideoSource, 1);
                k::ItemTooltip("Player POV (F9 / normal replay): records Deadlock's live F9 / "
                               "hero view for Replay duration, with no camera path. Pick a hero "
                               "with F9, then press Record POV.");
                k::EndRow();
            };
            // B-12 "Use In/Out range": the replay's loop region as the export
            // window. Only offered with a complete region on a replay.
            const auto loop_ws = s.stage ? nullptr : editor_demo_workspace_snapshot();
            const bool loop_region = loop_ws && loop_ws->available() && loop_ws->complete();
            EditorLiteReplayInfo loop_info{};
            const bool loop_rate = editor_lite_replay_info(loop_info) &&
                                   loop_info.tick_rate > 1.0 && std::isfinite(loop_info.tick_rate);
            const double loop_span_secs =
                loop_region && loop_rate
                    ? double(loop_ws->out_tick - loop_ws->in_tick) / loop_info.tick_rate
                    : 0.0;
            const double loop_secs =
                loop_region && loop_rate && loop_ws->range_ok() && loop_ws->range_ticks > 0
                    ? double(loop_ws->range_ticks) / loop_info.tick_rate
                    : loop_span_secs;
            const bool loop_range_on = loop_region && loop_ws->range_on() && loop_ws->range_ok();
            auto loop_mmss = [&](double secs, char* out, std::size_t cap) {
                const long long total = static_cast<long long>(std::floor(std::max(0.0, secs) + 0.5));
                if (total >= 3600)
                    std::snprintf(out, cap, "%lld:%02lld:%02lld", total / 3600,
                                  (total % 3600) / 60, total % 60);
                else
                    std::snprintf(out, cap, "%lld:%02lld", total / 60, total % 60);
            };
            // export.js Camera source: the row is the first of the checkbox group (18 px rows, 10
            // apart), so it brings the 10 px gap to the next checkbox with it.
            auto loop_range_row = [&] {
                if (!loop_region)
                    return;
                char line[112];
                const bool ok = loop_ws->range_ok() && !loop_ws->read_only();
                if (loop_ws->range_ok() || !loop_rate) {
                    char a[24], b2[24];
                    loop_mmss(loop_rate ? loop_ws->in_tick / loop_info.tick_rate : 0, a, sizeof(a));
                    loop_mmss(loop_rate ? loop_ws->out_tick / loop_info.tick_rate : 0, b2,
                              sizeof(b2));
                    std::snprintf(line, sizeof(line), "%s - %s \xC2\xB7 %.1f s", a, b2, loop_secs);
                } else if (pov) {
                    char len[24];
                    loop_mmss(loop_span_secs, len, sizeof(len));
                    std::snprintf(line, sizeof(line), "In/Out is %s. Player POV exports 0.1 to 120 s.",
                                  len);
                } else if (s.camera_count == 1 && s.attach_selected) {
                    char len[24];
                    loop_mmss(loop_span_secs, len, sizeof(len));
                    std::snprintf(line, sizeof(line),
                                  "In/Out is %s. Attached bone cameras export 0.1 to 120 s.", len);
                } else {
                    std::snprintf(line, sizeof(line), "The In/Out range does not overlap this shot.");
                }
                bool on = loop_range_on;
                k::BeginRow(18, 12);
                if (k::Checkbox("Use In/Out range##loop-export-range", &on, !ok) && ok)
                    d.send(EditorAction::SetExportLoopRange, on ? 1.0 : 0.0);
                k::ItemTooltip("Record only the replay's In / Out loop region, once and "
                               "linearly. Session only; the shot is not changed.");
                k::Text(line, t::text_muted, k::Role::Small, 18, 0);
                k::EndRow();
                k::VGap(10);
            };
            auto pov_duration_row = [&](const char* id) {
                if (loop_range_on) {
                    // The range sets the length while "Use In/Out range" is on.
                    char len[32];
                    std::snprintf(len, sizeof(len), "%.1f s (In/Out)", loop_secs);
                    f::Inert range_inert(true);
                    k::BeginRow(30, 10);
                    k::Label("Replay duration", 89);
                    k::Field(len, 0, true);
                    k::EndRow();
                    return;
                }
                const char* durations[]{"1 second",   "2 seconds",  "5 seconds",
                                        "10 seconds", "15 seconds", "30 seconds",
                                        "60 seconds", "120 seconds"};
                const double values[]{1, 2, 5, 10, 15, 30, 60, 120};
                int duration = nearest(s.pov_duration, values, 8);
                if (row_dropdown("Replay duration", id, &duration, durations, 8, false, 0, 89))
                    d.send(EditorAction::SetPovDuration, values[duration]);
            };
            // Live take progress: "1,810 / 15,720 frames - about 21 min left"
            // from this take's own rate, plus any missed capture slots.
            auto recording_progress = [&] {
                char line[80];
                if (const auto total = export_take_frames(s)) {
                    LARGE_INTEGER now{};
                    QueryPerformanceCounter(&now);
                    const double rate = estimate::capture_rate(
                        rec.frames_written,
                        estimate::elapsed(rec.first_qpc, std::uint64_t(now.QuadPart),
                                          rec.qpc_frequency));
                    two_line_text(estimate::progress_line(
                                      rec.frames_written, total,
                                      estimate::seconds_left(rec.frames_written, total, rate)),
                                  t::text_primary);
                } else {
                    std::snprintf(line, sizeof(line), "%.1f s  |  %llu frames",
                                  rec.duration_100ns / 1e7,
                                  static_cast<unsigned long long>(rec.frames_written));
                    k::Text(line);
                }
                if (rec.frames_dropped) {
                    std::snprintf(line, sizeof(line), "Missed capture slots: %llu",
                                  static_cast<unsigned long long>(rec.frames_dropped));
                    k::Text(line, t::status_error);
                }
            };
            const char* record_label = recording   ? "Finish recording"
                                       : finishing ? "Finalizing video..."
                                       : pov       ? "Record POV"
                                                   : "Record video";
            auto record_button = [&] {
                button(record_label,
                       recording ? EditorAction::StopVideo : EditorAction::StartVideo, 0, 0,
                       finishing, k::Btn::Primary);
            };
            auto fps_speed_row = [&] {
                const char* fps[]{"30", "60", "120", "300", "600"};
                const int values[]{30, 60, 120, 300, 600};
                int v = 1;
                for (int i = 0; i < 5; ++i)
                    if (s.video_fps == values[i])
                        v = i;
                int speed = nearest(s.video_speed, speeds, 7);
                k::BeginRow(34, 10);
                k::Label("FPS");
                if (k::Dropdown("##fps", &v, fps, 5, 79))
                    d.send(EditorAction::SetVideoFps, values[v]);
                k::HGap(10);
                k::Label("Speed");
                if (k::Dropdown("##speed", &speed, speed_labels, 7, 79))
                    d.send(EditorAction::SetVideoSpeed, speeds[speed]);
                k::EndRow();
            };
            // Fixed-step export with Motion blur (B-18) flush right on the same row.
            auto fixed_step_row = [&] {
                const char* blur_labels[]{"Off", "4\xC3\x97", "8\xC3\x97", "16\xC3\x97",
                                          "32\xC3\x97"};
                const std::uint32_t blur_values[]{1, 4, 8, 16, 32};
                const char* angle_labels[]{"90\xC2\xB0", "180\xC2\xB0", "360\xC2\xB0"};
                const std::uint32_t angle_values[]{90, 180, 360};
                const bool off = !s.video_fixed_step || s.video_layer_players;
                const char* why = !s.video_fixed_step ? "Requires Fixed-step export"
                                  : s.video_layer_players ? "Not available with the Players layer"
                                                          : nullptr;
                int blur = 0;
                for (int i = 0; i < 5; ++i)
                    if (s.video_shutter_samples == blur_values[i])
                        blur = i;
                int angle = 1;
                for (int i = 0; i < 3; ++i)
                    if (s.video_shutter_angle == angle_values[i])
                        angle = i;
                int shown = off ? 0 : blur;
                const bool angled = !off && blur > 0;
                const auto tooltip = [](const char* text) {
                    if (text && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        k::ShowTooltip(text);
                };
                // The kit's dropdowns hug their widest choice (kit.css .dk-dd), so "Off" and
                // "180 deg" are never cut.
                float blur_w = 0.0f, angle_w = 0.0f;
                for (const char* label : blur_labels)
                    blur_w = std::max(blur_w, replay_ui::dropdown_hug(label));
                for (const char* label : angle_labels)
                    angle_w = std::max(angle_w, replay_ui::dropdown_hug(label));
                k::BeginRow(34, 8);
                bool fixed = s.video_fixed_step;
                if (k::Checkbox("Fixed-step export", &fixed))
                    d.send(EditorAction::SetVideoFixedStep, fixed ? 1 : 0);
                k::Spring(std::ceil(k::TextWidth("Blur")) + 8.0f + blur_w +
                          (angled ? 8.0f + angle_w : 0.0f));
                {
                    f::Inert inert(off);
                    k::Label("Blur");
                    tooltip(off ? why : nullptr);
                    if (k::Dropdown("##blur", &shown, blur_labels, 5, blur_w, off) && !off)
                        d.send(EditorAction::SetVideoShutterSamples, blur_values[shown]);
                    tooltip(off ? why : "Blend sub-frames of each video frame into real motion blur.");
                }
                if (angled) {
                    if (k::Dropdown("##shutter", &angle, angle_labels, 3, angle_w))
                        d.send(EditorAction::SetVideoShutterAngle, angle_values[angle]);
                    tooltip("Shutter angle. 180\xC2\xB0 is the film standard; 360\xC2\xB0 "
                            "blurs the most.");
                }
                k::EndRow();
                k::VGap(10);
                if (angled) {
                    const auto effective = export_shutter_samples(s);
                    if (effective != blur_values[blur]) {
                        char line[96];
                        const double speed = export_min_speed(s);
                        if (effective > 1)
                            std::snprintf(line, sizeof(line),
                                          "Limited to %u\xC3\x97 at %u FPS, %g\xC3\x97 speed",
                                          effective, s.video_fps, speed);
                        else
                            std::snprintf(line, sizeof(line),
                                          "Not available at %u FPS, %g\xC3\x97 speed",
                                          s.video_fps, speed);
                        k::Text(line, t::text_muted);
                        k::VGap(10);
                    }
                }
            };
            // Encoder and quality (no ampersand; 48 px labels per Kara export.js).
            auto encoder_rows = [&] {
                k::Disclosure("Encoder and quality", &d.encoder);
                if (d.encoder) {
                    k::VGap(15);
                    const char* rates[]{"10 Mbps", "20 Mbps", "40 Mbps"};
                    int rate = s.video_bitrate_mbps == 10 ? 0 : s.video_bitrate_mbps == 40 ? 2 : 1;
                    if (row_dropdown("Bitrate", "##bitrate", &rate, rates, 3, false, 0, 48))
                        d.send(EditorAction::SetVideoBitrate, rate == 0 ? 10 : rate == 1 ? 20 : 40);
                    k::VGap(15);
                    const char* codecs[]{"Auto (hardware)", "NVIDIA H.264", "NVIDIA HEVC",
                                         "Windows H.264",   "CPU H.264",    "CPU HEVC",
                                         "Intel H.264",     "Intel HEVC",   "AMD H.264",
                                         "AMD HEVC",        "Lossless FFV1"};
                    int codec = s.video_codec;
                    if (row_dropdown("Encoder", "##encoder", &codec, codecs, 11, false, 0, 48))
                        d.send(EditorAction::SetVideoEncoder, codec);
                }
            };
            auto estimate_rows = [&] {
                if (recording) {
                    k::VGap(10);
                    recording_progress();
                } else if (const auto frames = export_take_frames(s)) {
                    k::VGap(10);
                    const bool layered = s.video_layer_world || s.video_layer_players ||
                                         s.video_layer_effects || s.video_layer_sky;
                    two_line_text(estimate::estimate_line(
                                      frames, export_take_seconds(s),
                                      s.video_fixed_step
                                          ? estimate::scaled_rate(
                                                video::learned_capture_rate(s.video_depth,
                                                                            s.video_depth_exr),
                                                export_shutter_sub_steps(s))
                                          : 0,
                                      layered),
                                  t::text_dim);
                } else if (!pov && s.camera_count < 2) {
                    k::VGap(10);
                    k::Text("Capture at least two camera views to record a shot.", t::text_dim,
                            k::Role::Body, 16);
                }
            };
            // Capture layers (Kara export.js: Depth group + 15 px + Layers group, EXR always visible).
            auto layer_rows = [&] {
                k::SectionTitle("Capture layers");
                k::VGap(20);
                k::Text("Depth", t::text_dim);
                k::VGap(10);
                check("Depth master (.mov)", s.video_depth, EditorAction::SetVideoDepth);
                k::VGap(10);
                check("EXR sequence (float)", s.video_depth_exr, EditorAction::SetVideoDepthExr,
                      !s.video_depth);
                if (!s.video_depth) {
                    k::VGap(4);
                    k::BeginRow(18, 0);
                    k::HGap(20);
                    k::Text("Turn on Depth master to use EXR", t::text_dim);
                    k::EndRow();
                }
                k::VGap(15);
                k::Text("Layers", t::text_dim);
                k::VGap(10);
                check("World", s.video_layer_world, EditorAction::SetVideoLayerWorld);
                if (s.video_layer_world) {
                    k::VGap(8);
                    k::BeginRow(18, 0);
                    k::HGap(20);
                    check("Clean World plate", s.video_clean_world_plate,
                          EditorAction::SetVideoCleanWorldPlate);
                    k::ItemTooltip("Exclude Lens Rain and ReShade from the World layer pass.");
                    k::EndRow();
                }
                k::VGap(10);
                check("Players", s.video_layer_players, EditorAction::SetVideoLayerPlayers);
                k::VGap(10);
                check("Effects", s.video_layer_effects, EditorAction::SetVideoLayerEffects);
                k::VGap(10);
                check("Sky", s.video_layer_sky, EditorAction::SetVideoLayerSky);
                k::ItemTooltip("Record an isolated Skybox pass (excludes Lens Rain and ReShade).");
            };
            k::BeginColumns(50);
            const int sub = studio_deck_sub_;
            if (studio_upward_drawer_ && s.stage) {
                // Compact Stage Studio upward card (fits within kDeckCap = 400 px without scrolling).
                char bitrate[32];
                std::snprintf(bitrate, sizeof(bitrate), "%u Mbps", s.video_bitrate_mbps);
                k::SectionTitle("Capture", nullptr, bitrate);
                k::VGap(10);
                record_button();
                k::VGap(8);
                if (recording) {
                    recording_progress();
                } else {
                    k::BeginRow(30, 8);
                    button("Play shot", EditorAction::PlayPath, 120, 0,
                           locked || s.camera_count < 2 || s.playing);
                    button("Screenshot (hero + plate)", EditorAction::TakeScreenshot, 0, 0,
                           finishing || s.playing);
                    k::EndRow();
                }
                k::VGap(10);
                {
                    f::Inert inert(locked || s.playing);
                    fps_speed_row();
                    k::VGap(8);
                    fixed_step_row();
                    encoder_rows();
                    estimate_rows();
                }
                k::NextColumn();
                {
                    f::Inert inert(locked || s.playing);
                    k::SectionTitle("Capture layers");
                    k::VGap(10);
                    check("Depth master (.mov)", s.video_depth, EditorAction::SetVideoDepth);
                    if (s.video_depth) {
                        k::VGap(8);
                        k::BeginRow(18, 0);
                        k::HGap(20);
                        check("EXR sequence (float)", s.video_depth_exr,
                              EditorAction::SetVideoDepthExr);
                        k::EndRow();
                    }
                    k::VGap(10);
                    k::BeginRow(18, 12);
                    check("World", s.video_layer_world, EditorAction::SetVideoLayerWorld);
                    k::HGap(24);
                    check("Players", s.video_layer_players, EditorAction::SetVideoLayerPlayers);
                    k::EndRow();
                    if (s.video_layer_world) {
                        k::VGap(6);
                        k::BeginRow(18, 0);
                        k::HGap(20);
                        check("Clean World plate", s.video_clean_world_plate,
                              EditorAction::SetVideoCleanWorldPlate);
                        k::ItemTooltip("Exclude Lens Rain and ReShade from the World layer pass.");
                        k::EndRow();
                    }
                    k::VGap(8);
                    k::BeginRow(18, 12);
                    check("Effects", s.video_layer_effects, EditorAction::SetVideoLayerEffects);
                    k::HGap(18);
                    check("Sky", s.video_layer_sky, EditorAction::SetVideoLayerSky);
                    k::ItemTooltip("Record an isolated Skybox pass (excludes Lens Rain and ReShade).");
                    k::EndRow();
                    k::VGap(12);
                    k::Divider();
                    k::VGap(12);
                    const bool any_files = s.video_ae_camera || s.video_usd_camera || s.video_sfx_ref;
                    k::BeginRow(18, 8);
                    k::Disclosure("Camera & audio files", &d.export_files);
                    if (any_files && !d.export_files) {
                        char on[48];
                        std::snprintf(on, sizeof(on), "%s%s%s",
                                      s.video_ae_camera ? ".jsx " : "",
                                      s.video_usd_camera ? ".usda " : "",
                                      s.video_sfx_ref ? ".wav" : "");
                        k::Text(on, t::text_muted);
                    }
                    k::EndRow();
                    if (d.export_files) {
                        k::VGap(8);
                        check("Export After Effects camera (.jsx)", s.video_ae_camera,
                              EditorAction::SetVideoAeCamera);
                        k::VGap(8);
                        check("Export USD camera (.usda)", s.video_usd_camera,
                              EditorAction::SetVideoUsdCamera);
                        k::VGap(8);
                        check("Export reference SFX (.wav)", s.video_sfx_ref,
                              EditorAction::SetVideoSfxRef);
                        k::ItemTooltip("Writes <take>_sfx_ref.wav (48 kHz stereo) and a cue sheet "
                                       "of the Stage clips' and FX cues' stock sounds beside the "
                                       "video, for After Effects or Premiere.");
                    }
                }
                {
                    dim.reset();
                    f::Greyed own(!live && !s.blender_exporting,
                                  !visual_live && !s.blender_exporting);
                    k::VGap(12);
                    k::Text("Blender scene (.blend)", t::text_dim, k::Role::Body, 18);
                    k::ItemTooltip("Exports this Stage shot directly to an editable Cycles & EEVEE "
                                   ".blend with rigged heroes, sliced map geometry, and shadow/reflection shell.");
                    k::VGap(8);
                    if (s.blender_exporting)
                        button("Cancel Blender export", EditorAction::CancelBlenderScene);
                    else
                        button("Export .blend", EditorAction::ExportBlenderScene, 0, 0,
                               !live || locked || recording || finishing || s.busy || s.playing);
                }
            } else {
            // Unified Kara Export 2-column layout (810 px = 360 + 50 + 360) for both Replay & Stage.
            if (sub <= 0) {
                k::SectionTitle("Preview and stills",
                                "Output folder and FFmpeg runtime: desktop Export tab.");
                k::VGap(20);
                // export.js Row / Preview: Play shot and Screenshot share the row (176 + 8 + 176).
                k::BeginRow(34, 8);
                button("Play shot", EditorAction::PlayPath, std::floor((k::Avail() - 8.0f) * 0.5f),
                       0, locked || s.camera_count < 2 || s.playing || pov);
                button("Screenshot (hero + plate)", EditorAction::TakeScreenshot, 0, 0,
                       finishing || s.playing || pov);
                k::EndRow();
                if (sub == 0) {
                    k::NextColumn();
                } else {
                    k::VGap(20);
                    k::Divider();
                    k::VGap(20);
                }
                k::SectionTitle("Capture");
                k::VGap(20);
                {
                    f::Inert inert(locked || s.playing);
                    fps_speed_row();
                    k::VGap(15);
                    fixed_step_row();
                    encoder_rows();
                }
                k::VGap(20);
                k::Divider();
                k::VGap(20);
                record_button();
                estimate_rows();
            } // Left column (Preview and stills + Capture)
            if (sub < 0)
                k::NextColumn();
            if (sub != 0) {
                k::SectionTitle("Camera source");
                k::VGap(20);
                {
                    f::Inert inert(locked || s.playing);
                    if (s.stage) {
                        const char* stage_src[]{"Camera path"};
                        int src_i = 0;
                        k::BeginRow(34, 10);
                        k::Label("Source");
                        k::Dropdown("##export-source", &src_i, stage_src, 1, 0, true);
                        k::EndRow();
                    } else {
                        // export.js Field / Source: Source + the dropdown hugging its value.
                        const char* rep_src[]{"Camera path / Bone camera", "Player POV"};
                        int src_i = pov ? 1 : 0;
                        k::BeginRow(34, 10);
                        k::Label("Source");
                        if (k::Dropdown("##export-source", &src_i, rep_src, 2,
                                        std::min(replay_ui::dropdown_hug(rep_src[src_i]),
                                                 k::Avail())))
                            d.send(EditorAction::SetVideoSource, src_i);
                        k::EndRow();
                    }
                    // export.js: the fields 15 apart (Source; the kept Replay duration), then 15
                    // to the checkbox group, its rows 10 apart: Use In/Out range (kept), .jsx, .usda.
                    if (!s.stage && (pov || (s.camera_count == 1 && s.attach_selected))) {
                        k::VGap(15);
                        pov_duration_row("##duration");
                    }
                    k::VGap(15);
                    loop_range_row();
                    check("Export After Effects camera (.jsx)", s.video_ae_camera,
                          EditorAction::SetVideoAeCamera);
                    k::VGap(10);
                    check("Export USD camera (.usda)", s.video_usd_camera,
                          EditorAction::SetVideoUsdCamera);
                    if (s.stage) {
                        k::VGap(10);
                        check("Export reference SFX (.wav)", s.video_sfx_ref,
                              EditorAction::SetVideoSfxRef);
                        k::ItemTooltip("Writes <take>_sfx_ref.wav (48 kHz stereo) and a cue sheet "
                                       "of the Stage clips' and FX cues' stock sounds beside the "
                                       "video, for After Effects or Premiere.");
                    }
                }
                {
                    dim.reset();
                    f::Greyed own(!live && !s.blender_exporting,
                                  !visual_live && !s.blender_exporting);
                    if (studio_upward_drawer_) {
                        k::VGap(12);
                    } else {
                        k::VGap(20);
                        k::Divider();
                        k::VGap(20);
                    }
                    k::Text("Blender scene (.blend)", t::text_dim, k::Role::Body, 18);
                    k::ItemTooltip("Exports this Stage or Replay shot directly to an editable Cycles & EEVEE "
                                   ".blend with rigged heroes, sliced map geometry, and shadow/reflection shell.");
                    k::VGap(10);
                    if (s.blender_exporting)
                        button("Cancel Blender export", EditorAction::CancelBlenderScene);
                    else
                        button("Export .blend", EditorAction::ExportBlenderScene, 0, 0,
                               !live || locked || recording || finishing || s.busy || s.playing);
                }
                if (!s.stage) {
                    k::VGap(14);
                    static bool lift_open = false;
                    static int lift_filter = 0;  // 0 Near camera, 1 Selected, 2 All
                    static int lift_cam_src = 0; // 0 Live / F9 view, 1 Camera path
                    static bool lift_include_scene = true;
                    const bool has_campath = s.camera_count >= 2;
                    if (!has_campath)
                        lift_cam_src = 0;
                    char lift_badge[64];
                    if (loop_region && loop_rate) {
                        std::snprintf(lift_badge, sizeof(lift_badge), "In\xE2\x80\x93Out \xC2\xB7 %.1f s",
                                      std::max(0.5, loop_secs));
                    } else {
                        std::snprintf(lift_badge, sizeof(lift_badge), "3.0 s window");
                    }
                    k::Disclosure("Lift to Stage##replay-lift", &lift_open);
                    if (lift_open) {
                        k::VGap(6);
                        k::Text(lift_badge, t::text_primary, k::Role::Small, 16);
                        k::VGap(4);
                        k::Text("Captures animated heroes, nearby Guardians/props, and camera motion into Stage.",
                                t::text_muted, k::Role::Small, 16);
                        k::VGap(8);
                        {
                            const char* lf_labels[3]{"Near camera", "Selected", "All"};
                            k::Segmented("##lift-filter", &lift_filter, lf_labels, 3, 0);
                        }
                        if (has_campath) {
                            k::VGap(8);
                            const char* lc_labels[2]{"Live / F9 view", "Camera path"};
                            k::BeginRow(34, 8);
                            k::Label("Camera", 56);
                            k::Segmented("##lift-cam", &lift_cam_src, lc_labels, 2, 0);
                            k::EndRow();
                        }
                        k::VGap(8);
                        k::Checkbox("Include Guardians, Troopers and props##lift-scene",
                                    &lift_include_scene);
                        k::VGap(10);
                        const bool lift_disabled = !live || locked || recording || finishing || s.busy;
                        if (k::Button("Lift to Stage##replay-lift-go", 0, k::Btn::Secondary,
                                      lift_disabled) &&
                            !lift_disabled) {
                            std::array<double, 7> pose{};
                            if (loop_region) {
                                pose[0] = double(loop_ws->in_tick);
                                pose[1] = double(loop_ws->out_tick);
                            }
                            if (lift_filter == 1) {
                                EditorRoster roster{};
                                if (editor_roster_snapshot(roster) && roster.count > 0) {
                                    const unsigned idx =
                                        std::min<unsigned>(s.attach_target_index, roster.count - 1);
                                    pose[2] = double(roster.players[idx].handle);
                                }
                            }
                            pose[3] = double(has_campath ? lift_cam_src : 0);
                            pose[4] = lift_include_scene ? 0.0 : 1.0;
                            d.send(EditorAction::ReplayLiftToStage, double(lift_filter), &pose);
                        }
                        k::ItemTooltip(
                            "Samples animated heroes, nearby Guardians/Walkers/Troopers/props, and camera motion.");
                    }
                }
                dim.emplace(!live);
                {
                    f::Inert inert(locked || s.playing);
                    if (sub == 1) {
                        k::NextColumn();
                    } else {
                        k::VGap(20);
                        k::Divider();
                        k::VGap(20);
                    }
                    layer_rows();
                }
            }
            }
            k::EndColumns();
            (void)video_source_pills;
        }
    }
    if (tab == 5) {
        const bool can = live && s.paused && !s.playing && !s.attach_preview &&
                         !s.bone_picker && !locked && list_ok;
        auto request = [&](EditorAction action, double value, double arg = 0) {
            CameraPose p{};
            p[0] = list.revision;
            p[1] = arg;
            return d.send(action, value, &p);
        };
        if (d.clear) {
            k::SectionTitle("Clear cameras?");
            k::VGap(15);
            k::Text("Remove every camera from this shot?", t::text_muted, k::Role::Body, 16);
            k::VGap(10);
            const bool changed = !list_ok || list.revision != d.confirm_revision;
            if (changed) {
                k::Notice("Path changed. Cancel and review it again.");
                k::VGap(10);
            }
            k::VGap(6);
            k::BeginRow(34, 8);
            if (k::Button("Clear", 72.0f, k::Btn::Danger, !can || changed) &&
                request(EditorAction::ClearCameraPath, 0))
                d.clear = false;
            if (k::Button("Cancel##clear") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                d.clear = false;
            k::EndRow();
        } else {
            k::SectionTitle("Campaths");
            k::VGap(20);
            f::Greyed dim(!live, !visual_live);
            if (locked) {
                k::Notice(rec.state == video::State::finalizing
                              ? "Saving video. Please wait."
                              : "Finish recording before editing cameras.");
                k::VGap(10);
            }
            if (s.bone_picker) {
                k::Notice("Finish or cancel Bone Picker before editing cameras.");
                k::VGap(10);
                button("Cancel Bone Picker", EditorAction::CancelBonePicker, 0, 0,
                       !live || locked);
                k::VGap(10);
            } else if (s.attach_preview) {
                k::Notice("Detach preview before deleting or clearing cameras.");
                k::VGap(10);
                button("Detach preview", EditorAction::AttachPreview, 0, 0,
                       !live || !s.paused || s.playing || locked);
                k::VGap(10);
            }
            constexpr unsigned rows = 12;
            const bool block_changed = lite_arrive_first_ != list.first;
            if (camera_pending_first_ != ~0u && (list.revision != camera_pending_revision_ ||
                                                 ImGui::GetTime() - camera_pending_at_ > 2))
                camera_pending_first_ = ~0u;
            const bool requested = camera_pending_first_ == list.first;
            if (requested) {
                camera_row_page_ = camera_pending_page_;
                camera_pending_first_ = ~0u;
            }
            if (!requested &&
                (block_changed || !have_camera_total_ || list.total > previous_camera_total_) &&
                s.selected_camera >= list.first && s.selected_camera < list.first + list.count)
                camera_row_page_ = (s.selected_camera - list.first) / rows;
            if (have_camera_total_ && list.total > previous_camera_total_ &&
                s.selected_camera >= list.first + list.count) {
                camera_pending_first_ = std::min<unsigned>(
                    (s.selected_camera / kEditorCameraListCount) * kEditorCameraListCount,
                    list.total > kEditorCameraListCount
                        ? list.total - unsigned(kEditorCameraListCount)
                        : 0u);
                camera_pending_page_ = 0;
                camera_pending_revision_ = list.revision;
                camera_pending_at_ = ImGui::GetTime();
                request(EditorAction::CameraPage, camera_pending_first_);
            }
            previous_camera_total_ = list.total;
            have_camera_total_ = true;
            lite_arrive_first_ = list.first;
            camera_row_page_ = std::min(camera_row_page_, (std::max(1u, list.count) - 1) / rows);
            const unsigned begin = std::min(camera_row_page_ * rows,
                                            list.count > rows ? list.count - rows : 0u),
                           end = std::min(list.count, begin + rows);
            if (bank_release_pending_ &&
                (!can || bank_release_index_ < list.first ||
                 bank_release_index_ >= list.first + list.count ||
                 list.rows[bank_release_index_ - list.first].time != bank_anchor_time_))
                bank_release_pending_ = false;
            if (bank_release_pending_ && list.revision != bank_sent_revision_) {
                request(EditorAction::SetCameraRoll, bank_release_index_, bank_release_value_);
                bank_release_pending_ = false;
            }

            // Kara Stepper / Pages row (34 px): [ 1-4 of 4 | < > ] ... Clear all... | Undo | Redo
            // campaths.js: the pager box hugs "1-4" + the quieter "of 4"; Clear all... is the muted
            // toolbar button with the trash glyph, then the 16 px Undo / Redo glyphs, 6 apart.
            const unsigned first = list.first + begin;
            char range[48], of_total[24] = "";
            if (list_ok && list.total) {
                std::snprintf(range, sizeof(range), "%u-%u", first + 1, list.first + end);
                std::snprintf(of_total, sizeof(of_total), "of %u", list.total);
            } else {
                std::snprintf(range, sizeof(range), "0 cameras");
            }
            const bool prev_off = !can || !first || camera_pending_first_ != ~0u;
            const bool next_off = !can || first + rows >= list.total || camera_pending_first_ != ~0u;
            const float clear_w = replay_ui::tool_button_width(
                "Clear all...##cp-clear", replay_ui::Glyph::Trash, replay_ui::Tone::Muted);
            const float undo_w = 16.0f;
            k::BeginRow(34, 6);
            const int pres = k::JoinedTextStepper("##cp-pager", range, of_total, k::HUG,
                                                  !can || !list.total, prev_off, next_off);
            if (pres == -1) {
                if (camera_row_page_)
                    --camera_row_page_;
                else if (list.first) {
                    camera_pending_first_ =
                        ((list.first - 1) / kEditorCameraListCount) * kEditorCameraListCount;
                    camera_pending_page_ = (list.first - camera_pending_first_ - 1) / rows;
                    camera_pending_revision_ = list.revision;
                    camera_pending_at_ = ImGui::GetTime();
                    if (!request(EditorAction::CameraPage, camera_pending_first_))
                        camera_pending_first_ = ~0u;
                }
            } else if (pres == 1) {
                if ((camera_row_page_ + 1) * rows < list.count)
                    ++camera_row_page_;
                else {
                    camera_pending_first_ = std::min<unsigned>(
                        ((list.first / kEditorCameraListCount) + 1) * kEditorCameraListCount,
                        list.total > kEditorCameraListCount
                            ? list.total - unsigned(kEditorCameraListCount)
                            : 0u);
                    camera_pending_page_ = (list.first + list.count - camera_pending_first_) / rows;
                    camera_pending_revision_ = list.revision;
                    camera_pending_at_ = ImGui::GetTime();
                    if (!request(EditorAction::CameraPage, camera_pending_first_))
                        camera_pending_first_ = ~0u;
                }
            }
            k::Spring(clear_w + undo_w * 2.0f + 12.0f);
            if (replay_ui::tool_button("Clear all...##cp-clear", replay_ui::Glyph::Trash,
                                       replay_ui::Tone::Muted, !can || !list.total, clear_w)) {
                d.clear = true;
                d.confirm_revision = list.revision;
            }
            const float scale = k::Scale();
            auto* dl = ImGui::GetWindowDrawList();
            if (replay_ui::icon_button("##cp-undo", replay_ui::Glyph::Undo,
                                       !can || !(list.flags & 1), "Undo"))
                request(EditorAction::UndoShot, 0);
            if (replay_ui::icon_button("##cp-redo", replay_ui::Glyph::Redo,
                                       !can || !(list.flags & 2), "Redo"))
                request(EditorAction::RedoShot, 0);
            k::EndRow();
            k::VGap(20);

            // campaths.js columns: the titles at 10 / 107 / 189 / 268 along the top of their 29 px
            // row, the row cells at 10 / 107 / 189 / 271 centred in 38.
            constexpr float xs[]{10, 107, 189, 271};
            constexpr float head_xs[]{10, 107, 189, 268};
            auto cell = [&](const ImRect& r, int col, const char* text, k::Role role,
                            const ImVec4& color) {
                k::PaintText(dl, role, text,
                             ImVec2(r.Min.x + xs[col] * scale,
                                    r.Min.y + (r.GetHeight() / scale - 16) * .5f * scale),
                             16, t::U32(color));
            };
            auto soft = [&]() {
                auto r = k::Place(0, 1);
                dl->AddRectFilled(r.Min, r.Max, t::U32(t::border_soft));
            };

            if (!list_ok) {
                k::Notice("Waiting for the camera list...");
            } else if (!list.total) {
                // Kara 118 px empty state (same height as 1 camera + toolbar).
                const ImRect eb = k::Place(0, 118.0f);
                const char* t1 = "No cameras yet";
                const char* t2 = "In the Camera drawer, press Capture camera here.";
                const float w1 = k::TextWidth(t1, k::Role::BodyMedium) * scale;
                const float w2 = k::TextWidth(t2, k::Role::Body) * scale;
                const float cy = (eb.Min.y + eb.Max.y) * 0.5f;
                k::PaintText(dl, k::Role::BodyMedium, t1,
                             ImVec2((eb.Min.x + eb.Max.x - w1) * 0.5f, cy - 20.0f * scale), 18,
                             t::U32(t::text_muted));
                k::PaintText(dl, k::Role::Body, t2,
                             ImVec2((eb.Min.x + eb.Max.x - w2) * 0.5f, cy + 2.0f * scale), 18,
                             t::U32(t::text_dim));
            } else {
                auto head = k::Place(0, 29);
                const char* labels[]{"Camera", "Arrive / s", "Aspect", "Bank"};
                for (int i = 0; i < 4; ++i)
                    k::PaintText(dl, k::Role::Body, labels[i],
                                 ImVec2(head.Min.x + head_xs[i] * scale, head.Min.y), 16,
                                 t::U32(t::text_dim));
                for (unsigned i = begin; i < end; ++i) {
                    const unsigned index = list.first + i;
                    const auto& cam = list.rows[i];
                    soft();
                    auto row = k::Place(0, 38);
                    ImGui::PushID(int(index));
                    const auto id = ImGui::GetID("##camera");
                    ImGui::SetNextItemAllowOverlap();
                    ImGui::ItemAdd(row, id);
                    bool hov = false, held = false;
                    if (live && !s.playing && !locked &&
                        ImGui::ButtonBehavior(row, id, &hov, &held,
                                              ImGuiButtonFlags_PressedOnClickRelease |
                                                  ImGuiButtonFlags_PressedOnDoubleClick))
                        request(ImGui::IsMouseDoubleClicked(0) ? EditorAction::ViewCamera
                                                               : EditorAction::SelectCamera,
                                index);
                    // Kara Dec 18: #1F2027 selected fill, #17171A hover, zero blue left bar.
                    const bool is_sel = (index == s.selected_camera);
                    if (is_sel)
                        dl->AddRectFilled(row.Min, row.Max, t::U32(t::list_selected));
                    else if (hov && live && !s.playing && !locked)
                        dl->AddRectFilled(row.Min, row.Max, t::U32(t::list_hover));
                    const auto color = is_sel ? t::text_primary : t::text_muted;
                    char text[48];
                    std::snprintf(text, sizeof(text), "Camera %02u", index + 1);
                    cell(row, 0, text, k::Role::BodyMedium, color);
                    std::snprintf(text, sizeof(text), "%.2f", cam.aspect);
                    cell(row, 2, text, k::Role::BodyMedium, color);
                    for (int bank = 0; bank < 2; ++bank) {
                        const char* name = bank ? "##bank" : "##arrive";
                        auto& n = d.number(name, bank ? cam.roll : cam.time);
                        float value = float(n.value);
                        ImRect r(ImVec2(row.Min.x + (xs[bank ? 3 : 1] - 4) * scale,
                                        row.Min.y + 6 * scale),
                                 ImVec2(row.Min.x + (xs[bank ? 3 : 1] + 74) * scale,
                                        row.Max.y - 6 * scale));
                        auto e =
                            f::DragCell(name, r, &value, bank ? .25f : .01f, bank ? -180.f : 0.f,
                                        bank ? 180.f : 1e9f, bank ? "%.1f" : "%.2f", !can,
                                        bank ? 15.f : 0.f);
                        if (e.active && !n.active) {
                            lite_arrive_edit_revisions_[i] = list.revision;
                            if (bank) {
                                bank_sent_revision_ = 0;
                                bank_release_pending_ = false;
                                bank_anchor_time_ = cam.time;
                            }
                        }
                        n.value = value;
                        n.active = e.active;
                        if (!bank && e.released) {
                            CameraPose p{};
                            p[0] = lite_arrive_edit_revisions_[i];
                            p[1] = value;
                            p[2] = 1;
                            d.send(EditorAction::SetCameraTime, index, &p);
                        }
                        if (bank) {
                            if ((e.active || e.released) && cam.time != bank_anchor_time_) {
                                ImGui::ClearActiveID();
                                n.active = false;
                                e.active = e.released = false;
                                bank_release_pending_ = false;
                            }
                            if ((e.released || (e.active && std::abs(value - cam.roll) > .001)) &&
                                list.revision != bank_sent_revision_) {
                                if (request(EditorAction::SetCameraRoll, index, value)) {
                                    bank_sent_revision_ = list.revision;
                                    bank_sent_value_ = value;
                                }
                            } else if (e.released && value != bank_sent_value_) {
                                bank_release_pending_ = true;
                                bank_release_index_ = index;
                                bank_release_value_ = value;
                            }
                        }
                        if (!e.typing) {
                            std::snprintf(text, sizeof(text), bank ? "%.1f" : "%.2f", value);
                            cell(row, bank ? 3 : 1, text, k::Role::BodyMedium,
                                 can ? color : t::text_dim);
                        }
                        if (e.hovered && !e.active)
                            k::ShowTooltip(bank ? "Drag to rotate; click to type."
                                                : "Drag to adjust arrival; click to type.");
                    }
                    ImGui::PopID();
                }
                // Kara Selected-camera toolbar (40 px, #0E0E0E + 1 px #29292D, radius 6).
                // k::At(0, tb_y0) before Place(0, 40) draws the background without advancing
                // CursorY, so BeginRow(40, 4) places Camera/Seek/Replace/Delete inside the box.
                k::VGap(10);
                {
                    const float tb_y0 = k::CursorY();
                    k::At(0, tb_y0);
                    const ImRect tb_bg = k::Place(0, 40.0f);
                    dl->AddRectFilled(tb_bg.Min, tb_bg.Max, t::U32(t::bg_field), 6.0f * scale);
                    dl->AddRect(tb_bg.Min, tb_bg.Max, t::U32(t::border_default), 6.0f * scale, 0,
                                std::max(1.0f, 1.0f * scale));
                    const bool has_sel = s.selected_camera < list.total;
                    char sel_name[32];
                    if (has_sel)
                        std::snprintf(sel_name, sizeof(sel_name), "Camera %02u",
                                      s.selected_camera + 1);
                    else
                        std::snprintf(sel_name, sizeof(sel_name), "No selection");
                    // campaths.js Toolbar / Selected camera: padding 0 4 0 12, the name, then the
                    // Seek / Replace (Default, #A6A6A6) and Delete (Danger) toolbar buttons side
                    // by side, each with its glyph.
                    k::BeginRow(40, 0);
                    k::HGap(12);
                    using replay_ui::Glyph;
                    using replay_ui::Tone;
                    const float seek_w =
                        replay_ui::tool_button_width("Seek##cp-seek", Glyph::Seek, Tone::Label);
                    const float rep_w = replay_ui::tool_button_width("Replace##cp-replace",
                                                                     Glyph::Replace, Tone::Label);
                    const float del_w =
                        replay_ui::tool_button_width("Delete##cp-del", Glyph::Trash, Tone::Danger);
                    k::Text(sel_name, t::text_dim, k::Role::Body, 18);
                    k::Spring(seek_w + rep_w + del_w + 4.0f);
                    if (replay_ui::tool_button("Seek##cp-seek", Glyph::Seek, Tone::Label,
                                               !can || !has_sel, seek_w))
                        request(EditorAction::SeekCamera, s.selected_camera);
                    if (replay_ui::tool_button("Replace##cp-replace", Glyph::Replace, Tone::Label,
                                               !s.camera_count || s.playing || locked || !has_sel,
                                               rep_w))
                        d.send(EditorAction::Replace);
                    if (replay_ui::tool_button("Delete##cp-del", Glyph::Trash, Tone::Danger,
                                               !can || !has_sel, del_w))
                        request(EditorAction::DeleteCamera, s.selected_camera);
                    k::EndRow();
                }
            }
            k::VGap(15);
            button("Save path", EditorAction::SaveShot, 0, 0, !can || !list.total, k::Btn::Primary);
            k::ItemTooltip("Saves the camera path together with the full scene (placed props, "
                           "characters, lights, rig poses, Anim timeline, weather and DOF) to "
                           "the shot's .json file (Ctrl+S).");
        }
    }
    d.used_height = k::EndRegion();
    // layout.js mountDrawer: every drawer column ends with divider('end'), and overlay.css
    // `.dl-col > .dl-divider.is-end { margin-top: auto }` pushes it to the column's bottom, so the
    // columns of a two-column drawer end on one line (Kara 12-18). The card has no bottom padding
    // (.dl-card padding 20 20 0): the 1 px #161616 line sits 20 under the tallest column and is
    // the card's last row. Rail drawers only; the Studio hosts these bodies in its own cards.
    if (!studio_hide_footer_ && d.used_height > 0.0f) {
        if (rail_stage_layout()) {
            // Side edges: the card's last row is its 1 px #161616 rim, so the line is that rim;
            // the rail panel closes the card `pad` under the body with the rim as its last row.
            d.used_height += 1.0f;
        } else {
            // Top rail: the line right above the 64 px handle. The rail panel puts the handle
            // (pad - 1) = 19 under the body, so the body reaches 2 px past its last section and
            // the line is drawn in the row above the handle (inside the scroll extent too).
            const float body = d.used_height;
            const float full = k::Avail();
            const bool two = tab == kRailTabLook || tab == kRailTabExport;
            const float col_w = two ? std::floor((full - 50.0f) * 0.5f) : full;
            ImDrawList* end_dl = ImGui::GetWindowDrawList();
            for (int c = 0; c < (two ? 2 : 1); ++c) {
                k::At(c ? full - col_w : 0.0f, body + 20.0f);
                const ImRect line = k::Place(col_w, 1.0f);
                end_dl->AddRectFilled(line.Min, line.Max, t::U32(t::border_soft));
            }
            d.used_height = body + 2.0f;
        }
    }
    // Confirmation binds to the camera publication that was actually reviewed.
    if (tab == 0) {
        if (d.reset && !measuring) {
            ImGui::OpenPopup("##reset-camera-path");
            d.reset = false;
        }
        const float scale = k::Scale();
        const auto display = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(
            ImVec2((display.x - 380 * scale) * .5f, (display.y - 144 * scale) * .5f));
        ImGui::SetNextWindowSize(ImVec2(380 * scale, 144 * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6 * scale);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_surface);
        if (ImGui::BeginPopupModal("##reset-camera-path", nullptr,
                                   ImGuiWindowFlags_NoDecoration |
                                       ImGuiWindowFlags_NoSavedSettings)) {
            k::BeginRegion(ImGui::GetWindowPos(), 380);
            k::At(17, 17);
            k::Text("Reset camera path?", t::text_primary, k::Role::Title);
            k::At(17, 47);
            k::Text("Replace all camera views with the current view?");
            k::At(17, 67);
            k::Text("Lens and depth-of-field tracks will be kept.", t::text_muted);
            const bool off = !live || s.playing || !s.camera_count || locked || !list_ok ||
                             list.revision != d.confirm_revision;
            k::At(17, 97);
            if (k::Button("Reset here", 98, k::Btn::Primary, off) &&
                d.send(EditorAction::ResetCameraPath))
                ImGui::CloseCurrentPopup();
            k::At(123, 97);
            if (k::Button("Cancel##reset", 72) || ImGui::IsKeyPressed(ImGuiKey_Escape))
                ImGui::CloseCurrentPopup();
            k::EndRegion();
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }
    d.measuring = false;
}
}
