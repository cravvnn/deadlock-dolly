#include "dolly_overlay_panel.hpp"
#include "dolly_stage.hpp"
#include "dolly_clip_ui.hpp"
#include "dolly_object_picker.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_icons.h"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_map_edit_runtime.hpp"
#include "dolly_dxr_sun_dx11.hpp"
#include "dolly_reshade.hpp"
#include "dolly_weather_runtime.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_lens_rain_wire.hpp"
#include "dolly_cube_lut.hpp"
#include "dolly_post_fx_runtime.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_optical_dof_wire.hpp"
#include "dolly_capture_estimate.hpp"
#include "dolly_shutter.hpp"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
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
constexpr const char* kLightSoftnessTip =
    "Softness feathers the light, like Blender's light Radius and spot Blend. "
    "Spot: a softer cone edge and a larger source. Omni: a larger source for "
    "softer hotspots and highlights. Barn: feathered barn doors. Spot, Omni and "
    "Barn also fade out more gently toward their range. Directional and Ortho: "
    "a wider beam falloff. 0 % is the original hard light.";

void draw_kara_inline_icon(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    static constexpr const char* kOps[5]{
        "A 0 0 4.1 4.1 -2.55 2.25 P -3.7 -4.7 -3.4 -2.3 -1 -2.1 ;",
        "L -4.4 -3.1 4.4 -3.1 P -1.6 -3.1 -1.6 -4.7 1.6 -4.7 1.6 -3.1 ; "
        "P -3.3 -3 -2.7 4.6 2.7 4.6 3.3 -3 ; w 1.08 L -1.1 -0.9 -0.9 2.7 L 1.1 -0.9 0.9 2.7",
        "p -4.6 -3.2 -0.6 0 -4.6 3.2 ; p 0.4 -3.2 4.4 0 0.4 3.2 ;",
        "L -4.2 -2.2 4.2 -2.2 P 2 -4.3 4.2 -2.2 2 -0.1 ; L 4.2 2.2 -4.2 2.2 P -2 0.1 -4.2 2.2 -2 4.3 ;",
        "A 0 0 4.2 4.2 0 6.283 P 0 -2.6 0 0.3 2.1 1.6 ;"};
    if (kind >= 0 && kind < 5)
        rail_icons::DrawGlyphOps(dl, c, s, col, kOps[kind], 1.2f);
}

template <class DrawIcon>
bool kara_tiny_icon_btn(const char* id, float w, float h, bool disabled, bool measuring,
                        const char* tip, DrawIcon&& draw_icon) {
    const ImRect cell = k::Place(w, h);
    ImGui::SetCursorScreenPos(cell.Min);
    const ImGuiID gid = ImGui::GetID(id);
    ImGui::ItemAdd(cell, gid);
    bool hov = false, held = false;
    const bool pressed = !disabled && !measuring && ImGui::ButtonBehavior(cell, gid, &hov, &held);
    const ImVec2 cc((cell.Min.x + cell.Max.x) * 0.5f, (cell.Min.y + cell.Max.y) * 0.5f);
    draw_icon(ImGui::GetWindowDrawList(), cc, k::Scale(), hov);
    if (hov) {
        if (!disabled)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (tip)
            k::ShowTooltip(tip);
    }
    return pressed;
}

template <class OnSend>
void stream_scene_slider(RailDesignState& d, const char* label, double published, float low,
                         float high, const char* fmt, float label_w, f::SliderOpts opt,
                         double now, bool measuring, const char* tip, OnSend&& on_send,
                         double scale_mult = 1.0) {
    auto& n = d.scene_number(label, published);
    float val = float(n.value * scale_mult);
    const auto e = f::SliderLine(label, &val, low, high, fmt, label_w, 0, opt);
    n.value = double(val) / scale_mult;
    n.active = e.active;
    if ((e.changed || e.released) && !opt.disabled && !measuring &&
        (e.released || now - n.sent_at >= 0.03) && on_send(n.value)) {
        n.sent_at = now;
        n.streaming = true;
        n.pending_until = now + 0.6;
    }
    if (tip && e.hovered && !e.active)
        k::ShowTooltip(tip);
}

bool kara_icon_btn(const char* label, const char* id_str, int icon_kind, float w,
                   k::Btn style = k::Btn::Quiet, bool disabled = false, float h = 34.0f) {
    const float s = k::Scale();
    const bool group_disabled = (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    const bool eff_disabled = disabled || group_disabled;
    const ImRect r = k::Place(w, h);
    const ImGuiID gid = ImGui::GetID(id_str ? id_str : label);
    ImGui::ItemAdd(r, gid);
    bool hov = false, held = false;
    const bool clicked = !eff_disabled && ImGui::ButtonBehavior(r, gid, &hov, &held);
    if (hov && !eff_disabled)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    auto* dl = ImGui::GetWindowDrawList();
    if (style == k::Btn::Secondary) {
        const ImVec4 bg = eff_disabled ? t::bg_field_soft
                          : held       ? t::button_pressed
                          : hov        ? t::button_hover
                                       : t::button_default;
        dl->AddRectFilled(r.Min, r.Max, t::U32(bg), 4.0f * s);
    } else if (hov && !eff_disabled) {
        dl->AddRectFilled(r.Min, r.Max, rail_theme::U32(28, 28, 31, 255), 4.0f * s);
    }
    const ImVec4 ink_v = eff_disabled
                             ? t::text_dim
                             : (style == k::Btn::Danger
                                    ? (hov ? ImVec4(0.95f, 0.52f, 0.45f, 1.f) : t::danger)
                                    : (style == k::Btn::Secondary
                                           ? t::text_primary
                                           : (hov ? t::text_primary : t::text_muted)));
    const ImU32 ink = t::U32(ink_v);
    const float tw = k::TextWidth(label, k::Role::BodyMedium);
    const float content_w = 12.0f + 6.0f + tw;
    const float x0 = r.Min.x + std::max(6.0f * s, (r.GetWidth() - content_w * s) * 0.5f);
    const float cy = (r.Min.y + r.Max.y) * 0.5f;
    draw_kara_inline_icon(dl, ImVec2(x0 + 6.0f * s, cy), s, icon_kind, ink);
    k::PaintText(dl, k::Role::BodyMedium, label, ImVec2(x0 + 18.0f * s, cy - 9.0f * s), 18.0f, ink);
    return clicked;
}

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
void place_kara_popup(const ImRect& anchor, float width, float height, float scale) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    float x = anchor.Max.x - width;
    float y = anchor.Max.y + 6 * scale;
    if (y + height > display.y - 4 * scale)
        y = std::max(4 * scale, anchor.Min.y - 6 * scale - height);
    x = std::clamp(x, 4 * scale, std::max(4 * scale, display.x - width - 4 * scale));
    ImGui::SetNextWindowPos(ImVec2(x, y));
}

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

bool send_pose(RailDesignState& d, EditorAction act, double val, double p0 = 0, double p1 = 0,
               double p2 = 0, double p3 = 0, double p4 = 0, double p5 = 0, double p6 = 0) {
    return d.send_pose(act, val, {p0, p1, p2, p3, p4, p5, p6});
}

void disclosure_badge(const char* label, bool* open, const char* badge,
                      k::Role role = k::Role::Small, bool hide_when_open = false) {
    k::BeginRow(18, 8);
    k::Disclosure(label, open);
    if (badge && badge[0] && (!hide_when_open || !*open)) {
        const float w = std::ceil(k::TextWidth(badge, role));
        k::Spring(w);
        k::Text(badge, t::text_dim, role, 18, w, k::Align::Right);
    }
    k::EndRow();
}

template <class OnRelease>
void release_slider(RailDesignState& d, const char* label, double published, float low, float high,
                    const char* fmt, float label_w, float indent, f::SliderOpts opt,
                    OnRelease&& on_release, const char* tip = nullptr) {
    auto& n = d.number(label, published);
    float val = float(n.value);
    const auto e = f::SliderLine(label, &val, low, high, fmt, label_w, indent, opt);
    if (tip)
        k::ItemTooltip(tip);
    n.value = val;
    n.active = e.active;
    if (e.released && !d.measuring) {
        on_release(double(val));
        n.pending_until = ImGui::GetTime() + 1.0;
    }
}

void open_bone_picker_popover(SandboxUiState& sb, SandboxUiState::BonePickerMode mode,
                              std::uint32_t target_uid, unsigned target_idx, unsigned slave_idx,
                              ImVec2 anchor) {
    sb.bone_picker.mode = mode;
    sb.bone_picker.target_uid = target_uid;
    sb.bone_picker.target_scene_idx = target_idx;
    sb.bone_picker.slave_scene_idx = slave_idx;
    sb.bone_picker.search[0] = '\0';
    sb.bone_picker.hovered_key = 0;
    sb.bone_picker.anchor_screen = anchor;
    sb.bone_picker.opened_frame = ImGui::GetFrameCount();
}

struct ColorSwatchOpts {
    const char* swatch_id;
    const char* popup_id;
    const char* picker_id;
    const char* tip;
    float popup_w = 240.f;
    float popup_h = 264.f;
    float picker_w = 220.f;
    bool hand_cursor = false;
    bool check_disabled = false;
    bool inset_border = true;
    bool position_popup = true;
    bool appearing_only = true;
    bool frame_style = false;
    bool commit_on_close = true;
    bool* popup_open_out = nullptr;
    bool* editing_flag = nullptr;
};

template <class Send, class ExtraPopup>
void kara_color_swatch_popup(double color[3], bool& dirty, double& commit_at, double now,
                             bool measuring, const ColorSwatchOpts& o, Send&& send_color,
                             ExtraPopup&& extra_popup) {
    const float scale = k::Scale();
    const ImRect swatch = k::Place(96, 34);
    ImGui::SetCursorScreenPos(swatch.Min);
    const ImGuiID sid = ImGui::GetID(o.swatch_id);
    ImGui::ItemAdd(swatch, sid);
    bool hov = false, held = false;
    const bool pressed = !measuring && ImGui::ButtonBehavior(swatch, sid, &hov, &held);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec4 fill(float(std::clamp(color[0], 0.0, 1.0)), float(std::clamp(color[1], 0.0, 1.0)),
                      float(std::clamp(color[2], 0.0, 1.0)), 1.f);
    dl->AddRectFilled(swatch.Min, swatch.Max, t::U32(t::bg_field), 6 * scale);
    const float bi = o.inset_border ? 0.5f * scale : 0.0f;
    dl->AddRect(ImVec2(swatch.Min.x + bi, swatch.Min.y + bi),
                ImVec2(swatch.Max.x - bi, swatch.Max.y - bi),
                t::U32(hov ? t::text_muted : t::border_default), 6 * scale, 0, scale);
    const ImVec2 c0(swatch.Min.x + 8 * scale, swatch.Min.y + 9 * scale);
    const ImVec2 c1(c0.x + 16 * scale, c0.y + 16 * scale);
    dl->AddRectFilled(c0, c1, t::U32(fill), 3 * scale);
    dl->AddRect(c0, c1, rail_theme::U32(255, 255, 255, 64), 3 * scale, 0, scale);
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%02X%02X%02X", int(std::lround(fill.x * 255.0f)),
                  int(std::lround(fill.y * 255.0f)), int(std::lround(fill.z * 255.0f)));
    k::PaintText(dl, k::Role::Small, hex, ImVec2(swatch.Min.x + 30 * scale, swatch.Min.y + 9 * scale),
                 16, t::U32(t::text_primary));
    if (pressed && (!o.check_disabled || !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled)))
        ImGui::OpenPopup(o.popup_id);
    if (hov) {
        if (o.hand_cursor)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (o.tip)
            k::ShowTooltip(o.tip);
    }
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (o.position_popup) {
        const float pw = o.popup_w * scale, ph = o.popup_h * scale;
        float px = swatch.Min.x, py = swatch.Max.y + 6 * scale;
        if (py + ph > display.y - 4 * scale)
            py = std::max(4 * scale, swatch.Min.y - 6 * scale - ph);
        if (px + pw > display.x - 4 * scale)
            px = std::max(4 * scale, display.x - pw - 4 * scale);
        ImGui::SetNextWindowPos(ImVec2(px, py), o.appearing_only ? ImGuiCond_Appearing : ImGuiCond_Always);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * scale, 10 * scale));
    if (o.frame_style) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * scale, 6 * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * scale);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * scale);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_field_soft);
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    const bool open = ImGui::BeginPopup(o.popup_id);
    if (o.popup_open_out && !measuring && open)
        *o.popup_open_out = true;
    if (open) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (o.editing_flag)
            *o.editing_flag = true;
        if (o.position_popup) {
            const ImVec2 psz = ImGui::GetWindowSize(), ppos = ImGui::GetWindowPos();
            if (psz.y > 0 && ppos.y + psz.y > display.y - 4 * scale)
                ImGui::SetWindowPos(ImVec2(ppos.x, std::max(4 * scale, display.y - psz.y - 4 * scale)));
        }
        float rgb[3]{float(color[0]), float(color[1]), float(color[2])};
        ImGui::SetNextItemWidth(o.picker_w * scale);
        if (ImGui::ColorPicker3(o.picker_id, rgb,
                                ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoSmallPreview |
                                    ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoOptions |
                                    ImGuiColorEditFlags_PickerHueBar | ImGuiColorEditFlags_DisplayHex)) {
            for (int c = 0; c < 3; ++c)
                color[c] = rgb[c];
            dirty = true;
        }
        if (!measuring && dirty &&
            (now >= commit_at || ImGui::IsItemDeactivatedAfterEdit() || !ImGui::IsMouseDown(0))) {
            send_color(color);
            dirty = false;
            commit_at = now + .08;
        }
        extra_popup();
        ImGui::EndPopup();
    } else if (o.commit_on_close && !measuring && dirty) {
        send_color(color);
        dirty = false;
        commit_at = now + .08;
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(o.frame_style ? 4 : 2);
}

void sandbox_rgb_sliders(RailDesignState& d, SandboxUiState& sandbox, unsigned selected_index,
                         double now, const char* const labels[3]) {
    for (int channel = 0; channel < 3; ++channel) {
        k::VGap(4);
        auto& n = d.number(labels[channel], sandbox.color[channel]);
        float value = float(n.value);
        const auto e = f::SliderLine(labels[channel], &value, 0.f, 1.f, "%.2f", 76, 0);
        n.value = value;
        n.active = e.active;
        if (e.changed || e.active) {
            sandbox.color[channel] = value;
            sandbox.color_editing = true;
        }
        if (e.released) {
            sandbox.color[channel] = value;
            if (send_pose(d, EditorAction::SceneSandboxSetColor, selected_index,
                          std::clamp(sandbox.color[0], 0.0, 1.0),
                          std::clamp(sandbox.color[1], 0.0, 1.0),
                          std::clamp(sandbox.color[2], 0.0, 1.0))) {
                n.pending_until = ImGui::GetTime() + 1;
                sandbox.color_pending_until = now + 1;
            }
        }
    }
}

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
                if (d.send_pose(EditorAction::SceneSandboxAddThreePointRig, selected_index, {double(preset)}))
                    ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    pop_kara_popup_style();
}
double export_source_seconds(const EditorSnapshot& s) noexcept {
    if (!s.stage) {
        if (const auto ws = editor_demo_workspace_snapshot();
            ws && ws->available() && ws->complete() && ws->range_ok() &&
            (ws->range_on() || s.video_pov) && ws->range_ticks > 0) {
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
std::uint32_t export_shutter_samples(const EditorSnapshot& s) noexcept {
    if (!s.video_fixed_step || s.video_shutter_samples <= 1)
        return 1;
    const bool players_cap =
        s.video_layer_players || s.video_layer_npcs || s.video_aov_players_hdr;
    return shutter::limit_samples(s.video_fps, export_min_speed(s), s.video_shutter_samples,
                                  s.video_shutter_angle,
                                  players_cap ? shutter::kMaxPlayersEngineFps
                                              : shutter::kMaxEngineFps);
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
    return k::FitText(text, width_design, role);
}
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
    const EditorAction act = kind == 2   ? EditorAction::SceneSandboxPlaceMesh
                           : kind == 1   ? EditorAction::SceneSandboxPlaceLight
                                         : EditorAction::SceneSandboxPlaceProp;
    d.send(act, double(id), &pose);
}
double scene_flag_word(const ss::Item& item, bool visible, bool shadows, bool players,
                       bool volumetric_fog, bool attach_camera, bool natural_falloff) {
    return double((visible ? ss::kRowVisible : 0u) | (shadows ? ss::kRowShadows : 0u) |
                  (players ? ss::kRowPlayers : 0u) | (item.is_light ? ss::kRowLight : 0u) |
                  (item.plume() ? ss::kRowPlume : 0u) |
                  (item.fog_volume() ? ss::kRowFogVolume : 0u) |
                  (item.custom_mesh() ? ss::kRowCustomMesh : 0u) |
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
f::SliderOpts rig_angle_opts() {
    f::SliderOpts opt = f::Resets(0);
    opt.snapStep = 15;
    return opt;
}
constexpr const char* kRigRegionLabels[]{"All",   "Head",  "Torso",  "L Arm", "R Arm",
                                         "L Leg", "R Leg", "Extras", "Other"};
static_assert(std::size(kRigRegionLabels) == std::size_t(rig::Region::Count) + 1,
              "One label per region plus All");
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
constexpr int kQuickRootGroup = 3;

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
    char summary[32]{};
    if (!offered)
        std::snprintf(summary, sizeof(summary), "Not on this rig");
    else if (posed)
        std::snprintf(summary, sizeof(summary), "%d posed", posed);
    k::BeginRow(18, 6);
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
        auto e = f::SliderLine(label, &value, meta.min_deg, meta.max_deg, "%.0f\xC2\xB0", 76, 0,
                               rig_angle_opts());
        n.value = value;
        n.active = e.active;
        const double now = ImGui::GetTime();
        if ((e.changed || e.released) && !d.measuring &&
            (e.released || now - n.sent_at >= 0.03)) {
            if (d.send_pose(EditorAction::SceneSandboxRigControl, selected_index, {double(index), n.value})) {
                n.sent_at = now;
                n.streaming = true;
                n.pending_until = now + 0.6;
            }
        }
        k::VGap(4);
    }
}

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
        auto e = f::SliderLine(label, &value, -channel.limit, channel.limit, channel.fmt, 76, 0,
                               opt);
        n.value = value;
        n.active = e.active;
        if ((e.changed || e.released) && !d.measuring &&
            (e.released || now - n.sent_at >= 0.03))
            send_now = true;
        k::VGap(4);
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

void rig_body_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                      unsigned selected_index, const scene_sandbox_runtime::RigInfo* info,
                      const rig::Pose* pose) {
    const bool bind_mode = info && info->preset == rig::Preset::Bind;
    if (bind_mode) {
        k::Notice("Bind pose preview hides body pose edits. Switch to Idle to see changes.");
        k::VGap(10);
    }
    int active_sub = -1;
    for (int i = 0; i < 4; ++i) {
        if (sandbox.quick_open[i]) {
            active_sub = i;
            break;
        }
    }
    if (active_sub < 0) {
        active_sub = 0;
        sandbox.quick_open[0] = true;
    }

    // Full-width 360dp Kara segmented bar: Head & Spine | Arms | Legs | Root.
    static const char* const kSubLabels[4]{"Head & Spine", "Arms", "Legs", "Root"};
    static const char* const kSubIds[4]{"Head & spine##rig-quick-0", "Arms##rig-quick-1",
                                        "Legs##rig-quick-2", "Root##rig-quick-root"};
    const std::uint32_t mask = info ? info->control_mask : ~0u;
    bool sub_edited[4]{};
    for (int g = 0; g < 3; ++g) {
        for (int at = 0; at < kQuickGroups[g].count; ++at) {
            const auto ci = std::size_t(kQuickGroups[g].controls[at]);
            if ((mask & (1u << ci)) && pose && pose->controls[ci] != 0.0f) {
                sub_edited[g] = true;
                break;
            }
        }
    }
    sub_edited[3] = pose && pose->root_active();
    {
        const float sc = k::Scale();
        const float full_w = k::Avail();
        const ImRect tray = k::Place(full_w, 30.0f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
        dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                    ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default),
                    5.0f * sc, 0, 1.0f);
        const float weights[4]{1.36f, 0.88f, 0.88f, 0.88f};
        const float inner_w = full_w - 4.0f;
        float x_dp = 2.0f;
        for (int si = 0; si < 4; ++si) {
            const float cw = inner_w * (weights[si] / 4.0f);
            const ImRect cell(ImVec2(std::round(tray.Min.x + x_dp * sc), tray.Min.y + 2.0f * sc),
                              ImVec2(std::round(tray.Min.x + (x_dp + cw) * sc),
                                     tray.Max.y - 2.0f * sc));
            x_dp += cw;
            const ImGuiID cid = ImGui::GetID(kSubIds[si]);
            bool hov = false, held = false, clk = false;
            if (ImGui::ItemAdd(cell, cid) && !d.measuring)
                clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
            if (hov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const bool sel = (si == active_sub);
            if (sel)
                dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
            const float tw = k::TextWidth(kSubLabels[si], k::Role::Small) * sc;
            const float tx = cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f) -
                             (sub_edited[si] ? 3.0f * sc : 0.0f);
            k::PaintText(dl, k::Role::Small, kSubLabels[si],
                         ImVec2(tx, cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                         14.0f,
                         t::U32(sel ? t::text_primary : (hov ? t::text_hover : t::text_muted)));
            if (sub_edited[si]) {
                dl->AddCircleFilled(ImVec2(tx + tw + 5.0f * sc, (cell.Min.y + cell.Max.y) * 0.5f),
                                    2.1f * sc, t::U32(t::accent_default), 10);
            }
            if (clk && !d.measuring) {
                for (int k = 0; k < 4; ++k)
                    sandbox.quick_open[k] = (k == si);
                active_sub = si;
            }
        }
    }

    k::VGap(12);
    if (active_sub < 3) {
        const QuickGroup& meta_group = kQuickGroups[active_sub];
        int offered = 0;
        for (int at = 0; at < meta_group.count; ++at) {
            const auto index = std::size_t(meta_group.controls[at]);
            if (!(mask & (1u << index)))
                continue;
            ++offered;
            const auto& meta = rig::control_info(rig::Control(index));
            char label[96];
            std::snprintf(label, sizeof(label), "%s###rig-%u-c%zu", meta.label, item.uid, index);
            auto& n = d.scene_number(label, pose ? pose->controls[index] : 0.0);
            float value = float(n.value);
            auto e = f::SliderLine(label, &value, meta.min_deg, meta.max_deg, "%.0f\xC2\xB0", 76, 0,
                                   rig_angle_opts());
            n.value = value;
            n.active = e.active;
            const double now = ImGui::GetTime();
            if ((e.changed || e.released) && !d.measuring &&
                (e.released || now - n.sent_at >= 0.03)) {
                if (d.send_pose(EditorAction::SceneSandboxRigControl, selected_index,
                                {double(index), n.value})) {
                    n.sent_at = now;
                    n.streaming = true;
                    n.pending_until = now + 0.6;
                }
            }
            k::VGap(4);
        }
        if (offered == 0)
            k::Text("Not available on this rig.", t::text_dim, k::Role::Small, 18.0f);
    } else {
        const std::array<float, 3> zero{};
        const auto& position = pose ? pose->root_pos : zero;
        const auto& rotation = pose ? pose->root_rot : zero;
        const bool moved = position != zero, turned = rotation != zero;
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
            auto e = f::SliderLine(label, &value, -channel.limit, channel.limit, channel.fmt, 76, 0,
                                   opt);
            n.value = value;
            n.active = e.active;
            if ((e.changed || e.released) && !d.measuring &&
                (e.released || now - n.sent_at >= 0.03))
                send_now = true;
            k::VGap(4);
        }
        const bool resettable = moved || turned;
        k::VGap(4);
        k::BeginRow(20, 4);
        const float rw = std::ceil(k::TextWidth("Reset Root", k::Role::Small));
        k::Spring(rw);
        const ImRect rr = k::Place(rw, 20.0f);
        const ImGuiID rid = ImGui::GetID("Reset Root##rig-root-reset");
        bool hov = false, held = false, reset_clicked = false;
        if (ImGui::ItemAdd(rr, rid) && resettable && !d.measuring)
            reset_clicked = ImGui::ButtonBehavior(rr, rid, &hov, &held);
        if (hov && resettable)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const float sc = k::Scale();
        k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "Reset Root",
                     ImVec2(std::round(rr.Min.x), std::round(rr.Min.y + 3.0f * sc)), 14.0f,
                     t::U32(!resettable ? t::icon_disabled
                            : (hov || held) ? t::text_primary
                                            : t::text_muted));
        k::EndRow();
        if (reset_clicked && !d.measuring) {
            for (auto* n : numbers)
                n->value = 0.0;
            send_now = true;
        }
        if (send_now) {
            CameraPose p{};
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

    // Native Kara Viewport gizmos checkboxes (calm, zero glowing pill boxes).
    k::VGap(10);
    k::Divider();
    k::VGap(10);
    k::BeginRow(16, 6);
    k::Text("Viewport gizmos", t::text_dim, k::Role::Small, 16);
    k::EndRow();
    k::VGap(8);
    k::BeginRow(20, 14);
    k::Checkbox("Bones##sandbox-rig", &sandbox.rig_show_bone);
    k::ItemTooltip("Click a control shape or bone dot to select it; drag a ring to rotate.");
    if (k::Checkbox("Shapes##sandbox-rig-shapes", &sandbox.rig_shape_controls)) {
        if (sandbox.rig_shape_controls)
            sandbox.rig_show_bone = true;
        viewport_settings_save(sandbox);
    }
    k::ItemTooltip("Draw 3D control shapes around major bones for easier picking.");
    if (info && (info->detail_features & rig::kFeatureFace) != 0) {
        if (k::Checkbox("Face pins##sandbox-rig-face-pins", &sandbox.rig_show_face_pins)) {
            if (sandbox.rig_show_face_pins)
                sandbox.rig_face_pins_auto_suppressed = false;
        }
        k::ItemTooltip("Keep 3D facial pins visible across all Rig tabs.");
    }
    k::EndRow();
}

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
    auto collect_bones = [&](int reg, std::vector<int>& out_bones,
                             std::vector<const char*>& out_names) {
        out_bones.clear();
        out_names.clear();
        const std::size_t known = std::min(info->names.size(), info->classes.size());
        for (std::size_t bone = 0; bone < known; ++bone) {
            const auto& cls = info->classes[bone];
            if (reg == int(rig::Region::Count)) {
                if (!rig::all_bone(info->classes, info->parents, bone))
                    continue;
            } else if (int(cls.region) != reg ||
                       (cls.helper && cls.region != rig::Region::Other)) {
                continue;
            }
            out_bones.push_back(int(bone));
            out_names.push_back(info->names[bone].c_str());
        }
    };
    std::vector<int> bones;
    std::vector<const char*> names;
    collect_bones(sandbox.rig_region, bones, names);
    int current = 0;
    for (std::size_t index = 0; index < bones.size(); ++index)
        if (rig::bone_key(names[index]) == sandbox.rig_bone_key)
            current = int(index);
    k::BeginRow(34, 8);
    k::Label("Region", 44);
    if (k::Dropdown("##sandbox-rig-region", &region, kRigRegionLabels,
                    int(std::size(kRigRegionLabels)), 100.0f, false)) {
        sandbox.rig_bone_key = 0;
        sandbox.rig_region = region == 0 ? int(rig::Region::Count) : region - 1;
        collect_bones(sandbox.rig_region, bones, names);
        current = 0;
    } else {
        sandbox.rig_region = region == 0 ? int(rig::Region::Count) : region - 1;
    }
    k::HGap(6);
    k::Label("Bone", 34);
    if (!bones.empty()) {
        const int picked = f::Combo("##sandbox-rig-bone", current, names.data(), int(names.size()),
                                    names[current], 0.0f);
        if (picked >= 0)
            current = picked;
    } else {
        k::Field("None", 0.0f, true);
    }
    k::EndRow();
    if (bones.empty()) {
        sandbox.rig_bone_key = 0;
        k::VGap(4);
        f::Wrapped("No bones in this region.", t::text_dim, k::Role::Small);
        return;
    }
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
    k::VGap(6);
    for (int axis = 0; axis < 3; ++axis) {
        char label[64];
        std::snprintf(label, sizeof(label), "%s###rig-%u-b%08x-%d", axes[axis], item.uid, key,
                      axis);
        auto& n = d.scene_number(label, values[axis]);
        axis_nums[axis] = &n;
        float value = float(n.value);
        auto e = f::SliderLine(label, &value, -rig::kBoneAngleLimit, rig::kBoneAngleLimit,
                               "%.0f\xC2\xB0", 76, 0, rig_angle_opts());
        n.value = value;
        n.active = e.active;
        edited[axis] = n.value;
        if (e.released)
            commit = true;
        else if (e.changed && !d.measuring && now - sandbox.rig_bone_sent_at >= 0.03)
            live_send = true;
        k::VGap(4);
    }
    if ((commit || live_send) && !d.measuring) {
        if (d.send_pose(EditorAction::SceneSandboxRigBone, selected_index, {double(key), edited[0], edited[1], edited[2]})) {
            sandbox.rig_bone_sent_at = now;
            for (auto* num : axis_nums)
                if (num) {
                    num->streaming = true;
                    num->pending_until = now + 0.6;
                }
        }
    }
    k::VGap(6);
    k::BeginRow(30, 6);
    if (k::Button("Reset bone##sandbox-rig-bone-reset", k::HUG, k::Btn::Secondary, !published)) {
        d.send_pose(EditorAction::SceneSandboxRigReset, selected_index, {double(key)});
    }
    k::EndRow();
}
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
bool OverlayPanel::sandbox_has_selection() const noexcept {
    return rail_design_ && (rail_design_->sandbox.selected != ~0u ||
                            rail_design_->sandbox.multi_select_mask != 0);
}
void OverlayPanel::clear_sandbox_selection(const SceneSandboxConfig* scene, double now) noexcept {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    sandbox.selected = ~0u;
    sandbox.multi_select_mask = 0;
    sandbox.rig_bone_viewport_uid = 0;
    sandbox.mirror_uid = 0;
    sandbox.select_pending = true;
    sandbox.select_pending_seq = scene ? scene->sequence : 0;
    sandbox.select_pending_until = now + 1.0;
    d.send(EditorAction::SceneSandboxSelect, -1);
}
namespace {
namespace sr = scene_sandbox_runtime;
using Clips = SandboxUiState::Clips;
constexpr float kClipRowHeight = 28;
constexpr int kClipListRows = 9;
constexpr double kClipHoverDelay = 0.08;
constexpr const char kClipFavoritesFile[] = "clip_favorites.txt";
constexpr const char kClipFavoritesHeader[] = "DLYCLIPFAV 1";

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
const std::string& clip_name(Clips& clips, std::uint32_t id,
                             const sr::ClipCatalog* fallback = nullptr) {
    if (clips.name_id != id || clips.name.empty() || clips.name == "Clip") {
        const sr::ClipRow* row = clip_row(clips, id, fallback);
        clips.name_id = id;
        clips.name = row ? row->name : "Clip";
    }
    return clips.name;
}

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
    return d.send_pose(EditorAction::SceneSandboxRigClip, double(selected_index), {double(id), double(std::clamp(time, 0.0f, rig::kClipMaxTime)), double(std::clamp(std::round(speed * 100.0f) / 100.0f, rig::kClipSpeedMin, rig::kClipSpeedMax)), clip_flags(loop, in_place, paused), merge ? 1.0 : 0.0});
}

void clip_time_text(char* out, std::size_t size, float time, float duration) {
    std::snprintf(out, size, "%.2f / %.2f s", double(time), double(duration));
}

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
    {
        const auto scene = editor_scene_sandbox_snapshot();
        const std::string dir = scene ? std::string(scene->cache_dir.data()) : std::string();
        if (!dir.empty() && dir != clips.favorites_dir && !measuring)
            clip_favorites_load(clips, dir);
    }
    {
        const std::string& vpk = sandbox.catalog_cache.catalog().vpk_path;
        auto catalog = sr::clip_catalog(item.model, clips.shared, vpk.c_str());
        if (catalog && (catalog->ready || catalog->failed || !clips.catalog ||
                        clips.catalog->model != catalog->model))
            clips.catalog = catalog;
    }
    clip_rebuild(clips);
    const bool ready = clips.catalog && clips.catalog->ready;
    const bool building = !clips.catalog || (!clips.catalog->ready && !clips.catalog->failed) ||
                          clips.catalog->shared != clips.shared;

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
        if (sandbox.clip_popup.open)
            target = 0;
        if (!clips.freeze.waiting && !clips.freeze.streaming)
            clip_show_preview(clips, target ? uid : 0, target, target_time);
    }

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
    {
        char label[48];
        std::snprintf(label, sizeof(label), "Speed###sandbox-clip-speed-%u", uid);
        f::SliderOpts opts = f::Resets(1.0f, f::Map::Log);
        opts.disabled = !settings_live;
        stream_scene_slider(d, label, double(speed_now), rig::kClipSpeedMin, rig::kClipSpeedMax,
                            "%.2fx", 40, opts, now, measuring, nullptr, [&](double v) {
                                return strip ? clip_ui::edit_strip(d, *strip, strip_index, loop_now,
                                                                   in_place_now, float(v))
                                             : clip_send(d, selected_index, applied, live_time,
                                                         float(v), loop_now, in_place_now,
                                                         paused_now, true);
                            });
    }
    k::VGap(10);
    {
        k::BeginRow(34, 6);
        const float clear_width = std::ceil(k::TextWidth("Clear")) + 16;
        const float chain_width = std::ceil(k::TextWidth("+ Chain")) + 24;
        const float freeze_width = std::max(106.0f, k::Avail() - chain_width - clear_width - 12);
        const bool freezing = clips.freeze.waiting || clips.freeze.streaming;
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
}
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
}
// Every frame before the rail (and on Escape): a Clips list that was not drawn
// on the last frame ends its live preview, and a solved Freeze to pose streams
// one bone per editor event (rig freeze wire) until Python commits it.
void clip_browser_frame(RailDesignState& d, bool cancel) noexcept {
    try {
        Clips& clips = d.sandbox.clips;
        if (cancel) {
            clips.keyboard = false;
            clips.scrubbing = false;
            clips.scrub_until = -1;
            clips.freeze = Clips::Freeze{};
            clip_show_preview(clips, 0, 0, -1);
            clip_popup_close(d);
            return;
        }
        if (!ImGui::GetCurrentContext())
            return;
        const double now = ImGui::GetTime();
        const int frame = ImGui::GetFrameCount();
        if (d.sandbox.clip_popup.open && d.sandbox.clip_popup.frame < frame - 1)
            clip_popup_close(d);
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
    return d.send_pose(EditorAction::SceneSandboxRigCloth, selected_index, {double((c.enabled ? rig::kClothFlagEnabled : 0u) | (c.freeze ? rig::kClothFlagFreeze : 0u) | (c.tails ? rig::kClothFlagTails : 0u)), double(std::clamp(c.stiffness, 0.0f, 1.0f)), double(std::clamp(c.damping, 0.0f, 1.0f)), double(std::clamp(c.gravity, 0.0f, rig::kClothStrengthMax)), double(std::clamp(c.wind, 0.0f, rig::kClothStrengthMax)), merge ? 1.0 : 0.0});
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
    char about[320];
    {
        const std::uint32_t coat = info ? info->cloth_pieces[0] : 0u;
        const std::uint32_t hair = info ? info->cloth_pieces[1] : 0u;
        const std::uint32_t chain = info ? info->cloth_pieces[2] : 0u;
        const std::uint32_t tails = info ? info->cloth_pieces[3] : 0u;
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
    k::BeginRow(20, 8);
    {
        bool on = shown.enabled;
        if (k::Checkbox("Simulate cloth##sandbox-cloth-on", &on) && !d.measuring) {
            rig::ClothSettings next = shown;
            next.enabled = on;
            commit(next, false);
        }
        k::ItemTooltip(about);
        k::Spring(14.0f);
        key_diamond(d, "##sandbox-cloth-key", pose_key_state(item.uid, true),
                    EditorAction::SceneAnimPoseKey, selected_index, sandbox.rig_rects[27], 20,
                    true);
        sandbox.rig_rects[4] = ImVec4();
    }
    k::EndRow();
    k::VGap(8);
    k::BeginRow(20, 8);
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
        const float rw = std::ceil(k::TextWidth("Reset", k::Role::Small));
        k::Spring(rw);
        const ImRect r = k::Place(rw, 20.0f);
        const ImGuiID rid = ImGui::GetID("Reset##sandbox-cloth-reset");
        bool hov = false, held = false, clicked = false;
        if (ImGui::ItemAdd(r, rid) && !d.measuring)
            clicked = ImGui::ButtonBehavior(r, rid, &hov, &held);
        if (hov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            k::ShowTooltip("Default settings, and the drape settles from rest.", r);
        }
        const float sc = k::Scale();
        k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "Reset",
                     ImVec2(std::round(r.Min.x), std::round(r.Min.y + 3.0f * sc)), 14.0f,
                     t::U32(hov || held ? t::text_primary : t::text_muted));
        if (clicked && !d.measuring) {
            if (!shown.is_default() || !published.is_default())
                commit(rig::ClothSettings{}, false);
            else
                edit.value = published;
            scene_sandbox_runtime::reset_cloth(item.uid);
        }
    }
    k::EndRow();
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
        const auto e = f::SliderLine(label, &value, 0.0f, amount.max, "%.2f", 76, 0, opts);
        any_active |= e.active;
        sandbox.rig_rects[5] = last_item_rect();
        if ((e.changed || e.released) && !d.measuring) {
            rig::ClothSettings next = edit.value;
            next.*amount.field = value;
            rig::normalize_cloth(next);
            edit.value = next;
            edit.until = now + 1.0;
            if (e.released || now - edit.sent_at >= 0.03) {
                if (cloth_send(d, selected_index, next, true))
                    edit.sent_at = now;
            }
        }
        k::VGap(4);
    }
    mark_drag(edit, any_active);
}

enum PoseSection : int {
    kSectionQuick = 0,
    kSectionHands,
    kSectionFace,
    kSectionExtras,
    kSectionBone,
    kSectionIk,
    kSectionAppearance,
    kSectionShader,
    kSectionCount
};
constexpr const char* kSectionLabels[kSectionCount] = {
    "Quick pose##rig-section-quick", "Hands##rig-section-hands", "Face##rig-section-face",
    "Extras##rig-section-extras", "Selected bone##rig-section-bone", "Limb IK##rig-section-ik",
    "Appearance##rig-section-appearance", "Shader##rig-section-shader"};
constexpr int section_rect(int section) {
    return section == kSectionIk ? 14
           : section == kSectionAppearance ? 21
           : section == kSectionShader ? 38
           : 6 + section;
}

constexpr int section_key_rect(int section) {
    return (section == kSectionAppearance || section == kSectionShader) ? -1
           : section == kSectionIk ? 33
           : 28 + section;
}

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

bool detail_send(RailDesignState& d, unsigned selected_index,
                 const std::array<std::int8_t, rig::kDetailCount>& value, rig::DetailGroup group,
                 int merge) {
    const std::size_t first = std::size_t(group) * rig::kDetailGroupSize;
    CameraPose p{};
    p[0] = double(rig::detail_group_wire_op(group));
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
    const auto e = f::SliderLine(label, &value, float(info.min), float(info.max),
                                 info.degrees ? "%.0f\xC2\xB0" : "%.0f%%", 76, 0, opts);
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
    k::VGap(4);
    return changed;
}

bool quiet_text_link(const char* label, bool disabled, bool measuring, const char* tip = nullptr,
                     ImVec4* out_rect = nullptr, bool chevron = false,
                     ImVec4 dot_col = ImVec4(0, 0, 0, 0), bool bright_rest = false) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    const std::string text(label, end);
    const float sc = k::Scale();
    const float dot_w = dot_col.w > 0.0f ? 11.0f : 0.0f;
    const float chev_w = chevron ? 11.0f : 0.0f;
    const float tw = std::ceil(k::TextWidth(text.c_str(), k::Role::Small));
    const float w = dot_w + tw + chev_w;
    const ImRect r = k::Place(w, 20.0f);
    if (out_rect)
        *out_rect = ImVec4(r.Min.x, r.Min.y, r.Max.x, r.Max.y);
    const ImGuiID id = ImGui::GetID(label);
    if (!ImGui::ItemAdd(r, id))
        return false;
    bool hov = false, held = false, pressed = false;
    if (!disabled && !measuring)
        pressed = ImGui::ButtonBehavior(r, id, &hov, &held);
    else
        hov = ImGui::IsMouseHoveringRect(r.Min, r.Max) && !measuring;
    if (hov) {
        if (!disabled)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (tip)
            k::ShowTooltip(tip, r);
    }
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec4 fg = disabled      ? t::icon_disabled
                      : held        ? t::text_primary
                      : hov         ? t::text_primary
                      : bright_rest ? t::text_hover
                                    : t::text_muted;
    const float cy = std::round((r.Min.y + r.Max.y) * 0.5f);
    float x = std::round(r.Min.x);
    if (dot_col.w > 0.0f) {
        dl->AddCircleFilled(ImVec2(x + 4.0f * sc, cy), 3.2f * sc, t::U32(dot_col), 12);
        x += dot_w * sc;
    }
    k::PaintText(dl, k::Role::Small, text.c_str(), ImVec2(x, std::round(r.Min.y + 3.0f * sc)),
                 14.0f, t::U32(fg));
    if (chevron) {
        const float cx = std::round(x + tw * sc + 6.0f * sc);
        const float chy = std::round(r.Min.y + 10.0f * sc);
        const ImVec2 ch[3]{ImVec2(cx - 2.5f * sc, chy - 1.2f * sc), ImVec2(cx, chy + 1.5f * sc),
                           ImVec2(cx + 2.5f * sc, chy - 1.2f * sc)};
        dl->AddPolyline(ch, 3, t::U32(fg), ImDrawFlags_None, 1.2f * sc);
    }
    return pressed;
}

bool section_reset(const char* id, bool enabled, bool measuring = false, const char* tip = nullptr,
                   ImVec4* out_rect = nullptr) {
    const float width = std::ceil(k::TextWidth("Reset", k::Role::Small));
    k::Spring(width);
    return quiet_text_link(id, !enabled, measuring, tip, out_rect);
}

bool group_edited(const std::array<std::int8_t, rig::kDetailCount>& v, rig::DetailGroup group) {
    const std::size_t first = std::size_t(group) * rig::kDetailGroupSize;
    for (std::size_t i = first; i < first + rig::kDetailGroupSize; ++i)
        if (v[i] != 0)
            return true;
    return false;
}

void hands_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                   unsigned selected_index, std::uint32_t features, bool bind_mode = false) {
    if (bind_mode) {
        k::Notice("Bind pose preview hides hand edits. Switch to Idle to see changes.");
        k::VGap(10);
    }
    auto& value = sandbox.detail_edit.value;
    const bool sides[2] = {(features & rig::kFeatureHandL) != 0,
                           (features & rig::kFeatureHandR) != 0};
    if (!sides[sandbox.hand_side & 1])
        sandbox.hand_side = sides[0] ? 0 : 1;
    const int side = sandbox.hand_side & 1;
    k::BeginRow(28, 8);
    if (sides[0] && sides[1]) {
        const float sc = k::Scale();
        const float seg_w = 128.0f;
        const ImRect tray = k::Place(seg_w, 28.0f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
        dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                    ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default),
                    5.0f * sc, 0, 1.0f);
        static const char* const kSideIds[2]{"Left##rig-hand-left", "Right##rig-hand-right"};
        static const char* const kSideNames[2]{"Left", "Right"};
        const float cw = (seg_w - 4.0f) * 0.5f;
        for (int si = 0; si < 2; ++si) {
            const float x0 = tray.Min.x + (2.0f + float(si) * cw) * sc;
            const ImRect cell(ImVec2(std::round(x0), tray.Min.y + 2.0f * sc),
                              ImVec2(std::round(x0 + cw * sc), tray.Max.y - 2.0f * sc));
            const ImGuiID cid = ImGui::GetID(kSideIds[si]);
            bool hov = false, held = false, clk = false;
            if (ImGui::ItemAdd(cell, cid) && !d.measuring)
                clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
            if (hov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const bool sel = (side == si);
            if (sel)
                dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
            const float tw = k::TextWidth(kSideNames[si], k::Role::Small) * sc;
            k::PaintText(dl, k::Role::Small, kSideNames[si],
                         ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                                cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                         14.0f,
                         t::U32(sel ? t::text_primary : (hov ? t::text_hover : t::text_muted)));
            if (clk && !d.measuring)
                sandbox.hand_side = si;
        }
    } else if (sides[0]) {
        k::Text("Left hand", t::text_muted, k::Role::Small, 28.0f);
    } else if (sides[1]) {
        k::Text("Right hand", t::text_muted, k::Role::Small, 28.0f);
    }
    if (section_reset("Reset##rig-hands-reset", group_edited(value, rig::DetailGroup::Hands),
                      d.measuring, "Both hands back to the base pose.") &&
        !d.measuring) {
        for (std::size_t i = 0; i < rig::kDetailGroupSize; ++i)
            value[i] = 0;
        detail_commit(d, sandbox, selected_index, rig::DetailGroup::Hands);
    }
    k::EndRow();
    k::VGap(10);
    const int preset = value[std::size_t(rig::hand_detail(side, 0))];
    const auto current = rig::HandShape{value[std::size_t(rig::hand_detail(side, 1))],
                                        value[std::size_t(rig::hand_detail(side, 2))],
                                        value[std::size_t(rig::hand_detail(side, 3))]};
    {
        const float sc = k::Scale();
        const float full_w = k::Avail();
        const ImRect tray = k::Place(full_w, 30.0f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
        const float cw = full_w / 5.0f;
        const ImU32 grid_col = t::U32(t::border_soft);
        for (int col = 1; col < 5; ++col) {
            const float vx = std::round(tray.Min.x + float(col) * cw * sc);
            dl->AddLine(ImVec2(vx, tray.Min.y + 1.0f), ImVec2(vx, tray.Max.y - 1.0f), grid_col,
                        1.0f);
        }
        dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                    ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default),
                    5.0f * sc, 0, 1.0f);
        for (int id = 1; id < int(rig::HandPreset::Count); ++id) {
            const int col = id - 1;
            const rig::HandShape shape = rig::hand_preset_shape(rig::HandPreset(id));
            const bool exact = preset == id && shape.curl == current.curl &&
                               shape.spread == current.spread && shape.thumb == current.thumb;
            const ImRect cell(ImVec2(std::round(tray.Min.x + float(col) * cw * sc), tray.Min.y),
                              ImVec2(std::round(tray.Min.x + float(col + 1) * cw * sc), tray.Max.y));
            char label[48];
            std::snprintf(label, sizeof(label), "%s##rig-hand-preset-%d", rig::kHandPresetLabels[id],
                          id);
            const ImGuiID cid = ImGui::GetID(label);
            bool hov = false, held = false, clk = false;
            if (ImGui::ItemAdd(cell, cid) && !d.measuring)
                clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
            if (hov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (exact) {
                const ImRect hi(ImVec2(cell.Min.x + 2.0f * sc, cell.Min.y + 2.0f * sc),
                                ImVec2(cell.Max.x - 2.0f * sc, cell.Max.y - 2.0f * sc));
                dl->AddRectFilled(hi.Min, hi.Max,
                                  t::U32(t::Mix(t::button_default, t::accent_default, 0.28f)),
                                  3.5f * sc);
                dl->AddRect(ImVec2(hi.Min.x + 0.5f, hi.Min.y + 0.5f),
                            ImVec2(hi.Max.x - 0.5f, hi.Max.y - 0.5f),
                            t::U32(t::Mix(t::border_default, t::accent_default, 0.70f)),
                            3.5f * sc, 0, 1.0f);
            } else if (hov) {
                const ImRect hi(ImVec2(cell.Min.x + 2.0f * sc, cell.Min.y + 2.0f * sc),
                                ImVec2(cell.Max.x - 2.0f * sc, cell.Max.y - 2.0f * sc));
                dl->AddRectFilled(hi.Min, hi.Max, t::U32(t::bg_field_soft), 3.5f * sc);
            }
            const float tw = k::TextWidth(rig::kHandPresetLabels[id], k::Role::Small) * sc;
            k::PaintText(dl, k::Role::Small, rig::kHandPresetLabels[id],
                         ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                                cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                         14.0f,
                         t::U32(exact ? t::text_primary : (hov ? t::text_hover : t::text_muted)));
            sandbox.rig_rects[13] = ImVec4(cell.Min.x, cell.Min.y, cell.Max.x, cell.Max.y);
            if (clk && !d.measuring) {
                value[std::size_t(rig::hand_detail(side, 0))] = std::int8_t(id);
                value[std::size_t(rig::hand_detail(side, 1))] = shape.curl;
                value[std::size_t(rig::hand_detail(side, 2))] = shape.spread;
                value[std::size_t(rig::hand_detail(side, 3))] = shape.thumb;
                detail_commit(d, sandbox, selected_index, rig::DetailGroup::Hands);
            }
        }
    }
    k::VGap(12);
    bool active = false;
    for (int which = 1; which < 4; ++which)
        detail_slider(d, sandbox, item, selected_index, rig::hand_detail(side, which), nullptr,
                      false, active);
    mark_drag(sandbox.detail_edit, active);
}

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
        return d.send_pose(EditorAction::SceneSandboxRigDetail, selected_index, {double(rig::kDetailLookTarget), double(mode), a, b, c, merge ? 1.0 : 0.0});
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
                  unsigned selected_index, std::uint32_t features, bool looking_live,
                  bool bind_mode = false, bool rig_loaded = true) {
    (void)looking_live;
    const bool has_face = (features & rig::kFeatureFace) != 0;
    if (bind_mode && has_face) {
        k::Notice("Bind pose preview hides facial edits. Switch to Idle to see changes.");
        k::VGap(10);
    }
    auto& value = sandbox.detail_edit.value;
    const bool eyes = (features & rig::kFeatureEyes) != 0;
    const bool face_edited = group_edited(value, rig::DetailGroup::Face);
    const bool expr_edited = group_edited(value, rig::DetailGroup::FaceExpr);
    const bool lr_edited = group_edited(value, rig::DetailGroup::FaceLR);
    const bool any_face_edited = face_edited || expr_edited || lr_edited;
    sandbox.rig_rects[12] = ImVec4();

    // Row 1 (A1 calm inline strip): native Kara checkboxes left, quiet text actions flush right.
    k::BeginRow(20, 12);
    bool pins_on = has_face && (sandbox.rig_show_face_pins || !sandbox.rig_face_pins_auto_suppressed);
    if (k::Checkbox("Face pins##rig-face-pins", &pins_on, !has_face) && has_face && !d.measuring) {
        if (pins_on) {
            sandbox.rig_face_pins_auto_suppressed = false;
            sandbox.rig_show_face_pins = true;
        } else {
            sandbox.rig_show_face_pins = false;
            sandbox.rig_face_pins_auto_suppressed = true;
        }
    }
    k::ItemTooltip(has_face
                       ? "Show 3D facial control pins on this hero's face (auto-active while Face "
                         "is open). Drag pins to pose; double-click a pin to reset."
                       : "This model has no face bones or morphs.");
    k::Checkbox("Symmetry##rig-face-pins-mirror", &sandbox.rig_face_pins_mirror,
                !has_face || !pins_on);
    k::ItemTooltip("Mirror left/right 3D face pin drags symmetrically (or hold Shift while dragging).");

    const auto audio = editor_anim_audio_snapshot();
    const bool cap_rec = audio && audio->face_cap_recording();
    const bool cap_live = audio && audio->face_cap_active();
    const ImVec4 cap_dot = cap_rec    ? t::Rgb(0xE5534B)
                           : cap_live ? t::key_gold
                                      : ImVec4(0, 0, 0, 0);
    const float cap_w =
        std::ceil(k::TextWidth("Face Cap", k::Role::Small)) + (cap_dot.w > 0.0f ? 11.0f : 0.0f);
    const float rst_w = std::ceil(k::TextWidth("Reset", k::Role::Small));
    k::Spring(cap_w + 14.0f + rst_w);
    const char* cap_tip =
        cap_rec   ? "Face Capture is recording onto the Anim timeline. Click to bring its window forward."
        : cap_live ? "Face Capture is live. Click to bring its window forward."
                   : "Face Capture: record Live Link Face or webcam facial mocap onto this hero's Anim timeline.";
    if (quiet_text_link("Face Cap###rig-face-cap", false, d.measuring, cap_tip,
                        &sandbox.rig_rects[36], false, cap_dot, true) &&
        !d.measuring) {
        d.send(EditorAction::SceneOpenFaceCapture, 0.0);
    }
    k::HGap(2);
    if (quiet_text_link("Reset##rig-face-reset", !has_face || !any_face_edited, d.measuring,
                        "Eyes, look and expression back to rest.") &&
        has_face && !d.measuring) {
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
    k::EndRow();

    if (!has_face) {
        k::VGap(12);
        k::Notice(rig_loaded
                      ? "This model has no face bones or morphs. Heroes like Abrams, McGinnis, or "
                        "Rem include full facial controls, or you can pose head bones in Bone."
                      : "Loading character rig...");
        return;
    }

    bool active = false;
    if (eyes) {
        k::VGap(10);
        k::BeginRow(20, 8);
        bool look = value[std::size_t(rig::Detail::LookAt)] != 0;
        if (k::Checkbox("Look at camera##rig-face-look", &look) && !d.measuring) {
            value[std::size_t(rig::Detail::LookAt)] = look ? 1 : 0;
            detail_commit(d, sandbox, selected_index, rig::DetailGroup::Face);
        }
        k::ItemTooltip("Eyes follow the viewport camera or target within natural limits; eyelids "
                       "follow the eyes, and Head follow turns the head part of the way.");
        k::EndRow();
        if (look) {
            look_target_rows(d, sandbox, item, selected_index);
            k::VGap(6);
            detail_slider(d, sandbox, item, selected_index, rig::Detail::HeadFollow, nullptr, false,
                          active);
        }
    }

    if (rig::has_face_presets(features)) {
        k::VGap(14);
        const int cur_preset = value[std::size_t(rig::Detail::FacePreset)];
        const bool preset_active =
            cur_preset > 0 && cur_preset < int(rig::FacePreset::Count) &&
            rig::face_preset_supported(rig::FacePreset(cur_preset), features);
        k::BeginRow(16, 6);
        k::Text("Expression", t::text_dim, k::Role::Small, 16);
        if (preset_active) {
            char badge[48];
            std::snprintf(badge, sizeof(badge), "%s \xC2\xB7 %d%%",
                          rig::kFacePresetLabels[cur_preset],
                          int(value[std::size_t(rig::Detail::ExprStrength)]));
            const float bw = std::ceil(k::TextWidth(badge, k::Role::Small));
            k::Spring(bw);
            k::Text(badge, t::accent_default, k::Role::Small, 16, bw, k::Align::Right);
        }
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
        const float sc = k::Scale();
        const float full_w = k::Avail();
        const float cell_h = 30.0f;
        const ImRect tray = k::Place(full_w, cell_h * 2.0f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
        const float cw = full_w * 0.25f;
        const ImU32 grid_col = t::U32(t::border_soft);
        dl->AddLine(ImVec2(tray.Min.x + 1.0f, std::round(tray.Min.y + cell_h * sc)),
                    ImVec2(tray.Max.x - 1.0f, std::round(tray.Min.y + cell_h * sc)), grid_col,
                    1.0f);
        for (int col = 1; col < 4; ++col) {
            const float vx = std::round(tray.Min.x + float(col) * cw * sc);
            dl->AddLine(ImVec2(vx, tray.Min.y + 1.0f), ImVec2(vx, tray.Max.y - 1.0f), grid_col,
                        1.0f);
        }
        dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                    ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default),
                    5.0f * sc, 0, 1.0f);

        for (int row = 0; row < 2; ++row) {
            for (int col = 0; col < 4; ++col) {
                const int id = 1 + row * 4 + col;
                const bool supported = rig::face_preset_supported(rig::FacePreset(id), features);
                const bool sel = (cur_preset == id && supported);
                const ImRect cell(
                    ImVec2(std::round(tray.Min.x + float(col) * cw * sc),
                           std::round(tray.Min.y + float(row) * cell_h * sc)),
                    ImVec2(std::round(tray.Min.x + float(col + 1) * cw * sc),
                           std::round(tray.Min.y + float(row + 1) * cell_h * sc)));
                char label[48];
                std::snprintf(label, sizeof(label), "%s##rig-face-preset-%d",
                              rig::kFacePresetLabels[id], id);
                const ImGuiID cid = ImGui::GetID(label);
                bool hov = false, held = false, clk = false;
                if (ImGui::ItemAdd(cell, cid)) {
                    if (supported && !d.measuring)
                        clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
                    else
                        hov = ImGui::IsMouseHoveringRect(cell.Min, cell.Max) && !d.measuring;
                }
                if (hov) {
                    if (supported)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    k::ShowTooltip(supported ? kTips[id]
                                             : "This hero's face does not support this expression.",
                                   cell);
                }
                if (sel) {
                    const ImRect hi(ImVec2(cell.Min.x + 2.0f * sc, cell.Min.y + 2.0f * sc),
                                    ImVec2(cell.Max.x - 2.0f * sc, cell.Max.y - 2.0f * sc));
                    dl->AddRectFilled(hi.Min, hi.Max,
                                      t::U32(t::Mix(t::button_default, t::accent_default, 0.28f)),
                                      3.5f * sc);
                    dl->AddRect(ImVec2(hi.Min.x + 0.5f, hi.Min.y + 0.5f),
                                ImVec2(hi.Max.x - 0.5f, hi.Max.y - 0.5f),
                                t::U32(t::Mix(t::border_default, t::accent_default, 0.70f)),
                                3.5f * sc, 0, 1.0f);
                } else if (hov && supported) {
                    const ImRect hi(ImVec2(cell.Min.x + 2.0f * sc, cell.Min.y + 2.0f * sc),
                                    ImVec2(cell.Max.x - 2.0f * sc, cell.Max.y - 2.0f * sc));
                    dl->AddRectFilled(hi.Min, hi.Max, t::U32(t::bg_field_soft), 3.5f * sc);
                }
                const float tw = k::TextWidth(rig::kFacePresetLabels[id], k::Role::Small) * sc;
                const ImVec4 fg = !supported ? t::icon_disabled
                                  : sel      ? t::text_primary
                                  : hov      ? t::text_hover
                                             : t::text_muted;
                k::PaintText(dl, k::Role::Small, rig::kFacePresetLabels[id],
                             ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                                    cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                             14.0f, t::U32(fg));
                sandbox.rig_rects[13] = ImVec4(cell.Min.x, cell.Min.y, cell.Max.x, cell.Max.y);
                if (clk && supported && !d.measuring) {
                    const bool clear = (cur_preset == id);
                    value[std::size_t(rig::Detail::FacePreset)] = std::int8_t(clear ? 0 : id);
                    value[std::size_t(rig::Detail::ExprStrength)] = std::int8_t(clear ? 0 : 100);
                    detail_commit(d, sandbox, selected_index, rig::DetailGroup::FaceExpr);
                }
            }
        }
        // Only show Strength when an expression preset is actually active (no dead 0% slider).
        if (preset_active) {
            k::VGap(12);
            detail_slider(d, sandbox, item, selected_index, rig::Detail::ExprStrength, nullptr,
                          false, active);
        }
    }

    k::VGap(10);
    k::Divider();
    k::VGap(12);

    // Core 4 facial sliders immediately accessible.
    const struct FaceSliderSpec {
        rig::Detail detail;
        std::uint32_t feature;
    } core_sliders[] = {
        {rig::Detail::Blink, rig::kFeatureBlink},
        {rig::Detail::Smile, rig::kFeatureSmile},
        {rig::Detail::Brows, rig::kFeatureBrows},
        {rig::Detail::Jaw, rig::kFeatureJaw},
    };
    for (const auto& e : core_sliders)
        if (features & e.feature)
            detail_slider(d, sandbox, item, selected_index, e.detail, nullptr, false, active);

    // Secondary morphs & manual eye gaze tucked cleanly under one Fine-tune disclosure.
    const FaceSliderSpec fine_sliders[] = {
        {rig::Detail::Squint, rig::kFeatureSquint},
        {rig::Detail::BrowTilt, rig::kFeatureBrows},
        {rig::Detail::Sneer, rig::kFeatureNose},
        {rig::Detail::MouthPucker, rig::kFeatureLips},
        {rig::Detail::JawSide, rig::kFeatureJawSide},
        {rig::Detail::Tongue, rig::kFeatureTongue},
        {rig::Detail::EyeYaw, rig::kFeatureEyes},
        {rig::Detail::EyePitch, rig::kFeatureEyes},
    };
    int fine_supported = 0, fine_edited = 0;
    for (const auto& e : fine_sliders) {
        if (features & e.feature) {
            ++fine_supported;
            if (value[std::size_t(e.detail)] != 0)
                ++fine_edited;
        }
    }
    if (fine_supported > 0) {
        k::VGap(4);
        k::BeginRow(20, 6);
        k::Disclosure("Fine-tune##rig-face-finetune", &sandbox.rig_face_finetune_open);
        char hint[48];
        if (fine_edited > 0)
            std::snprintf(hint, sizeof(hint), "%d edited", fine_edited);
        else
            std::snprintf(hint, sizeof(hint), "%s",
                          eyes ? "Squint, Brow tilt, Gaze" : "Squint, Brow tilt, Lips");
        const float hw = std::ceil(k::TextWidth(hint, k::Role::Small));
        k::Spring(hw);
        k::Text(hint, fine_edited > 0 ? t::accent_default : t::text_dim, k::Role::Small, 18.0f, hw,
                k::Align::Right);
        k::EndRow();
        if (sandbox.rig_face_finetune_open) {
            k::VGap(8);
            for (const auto& e : fine_sliders)
                if (features & e.feature)
                    detail_slider(d, sandbox, item, selected_index, e.detail, nullptr, false,
                                  active);
        }
    }
    mark_drag(sandbox.detail_edit, active);
}

void extras_section(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                    unsigned selected_index, std::uint32_t features, bool bind_mode = false) {
    if (bind_mode) {
        k::Notice("Bind pose preview hides extra pose edits. Switch to Idle to see changes.");
        k::VGap(10);
    }
    auto& value = sandbox.detail_edit.value;
    const int kinds = int((features & rig::kFeatureKrill) != 0) +
                      int((features & rig::kFeatureWings) != 0) +
                      int((features & rig::kFeatureTail) != 0);
    bool active = false;
    bool first = true;
    const auto caption = [&](const char* text) {
        k::BeginRow(20, 6);
        if (kinds > 1)
            k::Text(text, t::text_dim, k::Role::Small, 18);
        if (first) {
            if (section_reset("Reset##rig-extras-reset",
                              group_edited(value, rig::DetailGroup::Extras), d.measuring,
                              "Every extra back to the base pose.") &&
                !d.measuring) {
                for (std::size_t i = 2 * rig::kDetailGroupSize; i < 3 * rig::kDetailGroupSize;
                     ++i)
                    value[i] = 0;
                detail_commit(d, sandbox, selected_index, rig::DetailGroup::Extras);
            }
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
        const float lim = target.target_space == rig::IkSpace::World ? rig::kIkWorldTargetLimit
                                                                     : rig::kIkTargetLimit;
        for (int axis = 0; axis < 3; ++axis)
            v[axis] = double(rig::quantize_ik_target(target.target[axis], lim));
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

bool ik_bakes(const scene_sandbox_runtime::RigInfo* info, std::size_t limb) {
    return info && (info->ik_solved & (1u << limb)) && !info->ik_bake[limb].empty();
}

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

void ik_section(RailDesignState& d, SandboxUiState& sandbox, unsigned selected_index,
                const scene_sandbox_runtime::RigInfo* info, const rig::Pose* pose,
                std::uint32_t mask) {
    auto& edit = sandbox.ik_edit;
    rig::LimbIk& value = edit.value;
    const double now = ImGui::GetTime();
    const bool live = info != nullptr && !d.measuring;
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
    k::BeginRow(20, 12);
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
        else
            k::ItemTooltip("Lock both ankles in place while adjusting Pelvis height.");
        sandbox.rig_rects[16] = last_item_rect();
    }
    sandbox.rig_rects[18] = ImVec4();
    if (section_reset("Reset##rig-ik-reset", value.active(), d.measuring,
                      "Every limb back to its pose and the pelvis to rest.",
                      &sandbox.rig_rects[20]) &&
        live) {
        const double zero[5]{};
        if (ik_send(d, selected_index, 5, zero, kIkStandalone)) {
            value = rig::LimbIk{};
            sandbox.ik_limb = -1;
            hold();
        }
    }
    k::EndRow();
    if (legs_by_clip && (mask & kLegs)) {
        k::VGap(6);
        k::Notice("Playing clip owns the legs. Pause or stop it to pin feet.");
    }
    if (bind_mode) {
        k::VGap(6);
        k::Notice("Bind pose preview hides IK edits. Switch to Idle to see IK.");
    }
    k::VGap(12);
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
        const auto e = f::SliderLine("Pelvis###rig-ik-pelvis", &z, -rig::kPelvisMax,
                                     rig::kPelvisMax, "%.1f", 72, 0, opts);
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
    // Legs: recessed Kara segmented tray (Limit | Stretch), flush right to 360dp.
    if ((mask & kLegs) == kLegs) {
        k::VGap(6);
        k::BeginRow(28, 10);
        k::Text("Legs", t::text_muted, k::Role::Body, 28.0f, 72.0f);
        static constexpr const char* kReachTip =
            "Limit clamps legs at natural length; Stretch extends up to 1.35x to stay locked on "
            "distant targets.";
        const float sc = k::Scale();
        const float tray_w = k::Avail();
        const ImRect tray = k::Place(tray_w, 28.0f);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
        dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                    ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default),
                    5.0f * sc, 0, 1.0f);
        const bool dis = (info == nullptr || legs_by_clip);
        const float cw = (tray_w - 4.0f) * 0.5f;
        static const char* const kLegIds[2]{"Limit##rig-ik-limit", "Stretch##rig-ik-stretch"};
        static const char* const kLegNames[2]{"Limit", "Stretch"};
        for (int option = 0; option < 2; ++option) {
            const float x0 = tray.Min.x + (2.0f + float(option) * cw) * sc;
            const ImRect cell(ImVec2(std::round(x0), tray.Min.y + 2.0f * sc),
                              ImVec2(std::round(x0 + cw * sc), tray.Max.y - 2.0f * sc));
            const ImGuiID cid = ImGui::GetID(kLegIds[option]);
            bool hov = false, held = false, clk = false;
            if (ImGui::ItemAdd(cell, cid)) {
                if (!dis && !d.measuring)
                    clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
                else
                    hov = ImGui::IsMouseHoveringRect(cell.Min, cell.Max) && !d.measuring;
            }
            if (hov) {
                if (!dis)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                k::ShowTooltip(legs_by_clip ? kLegsByClipTip : kReachTip, cell);
            }
            const bool on = value.stretch == (option == 1);
            if (on)
                dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
            const float tw = k::TextWidth(kLegNames[option], k::Role::Small) * sc;
            k::PaintText(dl, k::Role::Small, kLegNames[option],
                         ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                                cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                         14.0f,
                         t::U32(dis ? t::icon_disabled
                                : on ? t::text_primary
                                : hov ? t::text_hover
                                      : t::text_muted));
            sandbox.rig_rects[36 + option] = ImVec4(cell.Min.x, cell.Min.y, cell.Max.x, cell.Max.y);
            if (clk && !on && live && !legs_by_clip) {
                const bool stretch = option == 1;
                const double v[5]{stretch ? 1.0 : 0.0, 0, 0, 0, 0};
                if (ik_send(d, selected_index, 7, v, kIkStandalone)) {
                    value.stretch = stretch;
                    hold();
                }
            }
        }
        k::EndRow();
    }
    k::VGap(12);
    k::Divider();
    k::VGap(12);
    // Full-width 360dp recessed limb selector tray (L Arm | R Arm | L Leg | R Leg).
    {
        std::vector<std::size_t> offered_limbs;
        for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb)
            if (mask & (1u << limb))
                offered_limbs.push_back(limb);
        if (!offered_limbs.empty()) {
            const float sc = k::Scale();
            const float full_w = k::Avail();
            const ImRect tray = k::Place(full_w, 30.0f);
            sandbox.rig_rects[15] = ImVec4(tray.Min.x, tray.Min.y, tray.Max.x, tray.Max.y);
            auto* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
            const float cw = (full_w - 4.0f) / float(offered_limbs.size());
            const ImU32 grid_col = t::U32(t::border_soft);
            for (std::size_t idx = 1; idx < offered_limbs.size(); ++idx) {
                const float vx = std::round(tray.Min.x + (2.0f + float(idx) * cw) * sc);
                dl->AddLine(ImVec2(vx, tray.Min.y + 3.0f * sc),
                            ImVec2(vx, tray.Max.y - 3.0f * sc), grid_col, 1.0f);
            }
            dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                        ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default),
                        5.0f * sc, 0, 1.0f);
            for (std::size_t idx = 0; idx < offered_limbs.size(); ++idx) {
                const std::size_t limb = offered_limbs[idx];
                const float x0 = tray.Min.x + (2.0f + float(idx) * cw) * sc;
                const ImRect cell(ImVec2(std::round(x0), tray.Min.y + 2.0f * sc),
                                  ImVec2(std::round(x0 + cw * sc), tray.Max.y - 2.0f * sc));
                char label[48];
                std::snprintf(label, sizeof(label), "%s##rig-ik-limb-%zu", rig::kLimbLabels[limb],
                              limb);
                const bool leg = limb >= std::size_t(rig::Limb::LegL);
                const bool leg_blocked = leg && legs_by_clip && !value.limbs[limb].enabled;
                const ImGuiID cid = ImGui::GetID(label);
                bool hov = false, held = false, clk = false;
                if (ImGui::ItemAdd(cell, cid)) {
                    if (!leg_blocked && !d.measuring)
                        clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
                    else
                        hov = ImGui::IsMouseHoveringRect(cell.Min, cell.Max) && !d.measuring;
                }
                if (hov) {
                    if (!leg_blocked)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (leg && legs_by_clip)
                        k::ShowTooltip(kLegsByClipTip, cell);
                }
                const bool sel = (sandbox.ik_limb == int(limb));
                const bool on = value.limbs[limb].enabled;
                if (sel)
                    dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
                const float tw = k::TextWidth(rig::kLimbLabels[limb], k::Role::Small) * sc;
                const float tx = cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f) -
                                 (on ? 3.5f * sc : 0.0f);
                k::PaintText(dl, k::Role::Small, rig::kLimbLabels[limb],
                             ImVec2(tx, cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                             14.0f,
                             t::U32(leg_blocked ? t::icon_disabled
                                    : sel       ? t::text_primary
                                    : hov       ? t::text_hover
                                                : t::text_muted));
                if (on) {
                    dl->AddCircleFilled(ImVec2(tx + tw + 5.0f * sc, (cell.Min.y + cell.Max.y) * 0.5f),
                                        2.1f * sc, t::U32(t::accent_default), 10);
                }
                if (clk && live && !leg_blocked) {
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
            }
        }
    }
    const int selected = sandbox.ik_limb;
    if (selected < 0 || !value.limbs[std::size_t(selected)].enabled) {
        k::VGap(10);
        k::Text("Pick a limb above to drag its 3D target, Pole, or Space.", t::text_dim,
                k::Role::Small, 18);
    }
    if (selected >= 0 && value.limbs[std::size_t(selected)].enabled) {
        const std::size_t at = std::size_t(selected);
        rig::LimbTarget& limb = value.limbs[at];
        const bool leg_dead = at >= std::size_t(rig::Limb::LegL) && legs_by_clip &&
                              limb.target_space == rig::IkSpace::Model;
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
        k::BeginRow(34, 6);
        const float field = std::floor((k::Avail() - 3.0f * 12.0f - 5.0f * 6.0f) / 3.0f);
        static constexpr const char* kAxes[3] = {"X", "Y", "Z"};
        const ImVec4 ax_cols[3]{t::curve_x, t::curve_y, t::curve_z};
        const auto& drag = sandbox.ik_drag;
        const bool dragged =
            drag.active && !drag.pole_mode && drag.uid == edit.uid && drag.limb == selected;
        const float target_lim = limb.target_space == rig::IkSpace::World
                                     ? rig::kIkWorldTargetLimit
                                     : rig::kIkTargetLimit;
        for (int axis = 0; axis < 3; ++axis) {
            k::Text(kAxes[axis], ax_cols[axis], k::Role::Body, 34.0f, 12.0f, k::Align::Center);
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
                const float next = rig::quantize_ik_target(
                    float(std::clamp(v, -double(target_lim), double(target_lim))), target_lim);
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
            const auto e = f::SliderLine(label, &roll, -rig::kIkRollMax, rig::kIkRollMax,
                                         "%.0f\xC2\xB0", 72, 0, opts);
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
        // C5-6: Visible 3D Pole Vector (+-180 deg) & Zero-Pop Space Switching (Stage + Replay)
        k::VGap(8);
        {
            const auto send_ik_space_action = [&](std::uint32_t op, rig::IkSpace sp,
                                                  const float pt[3], std::uint32_t uid,
                                                  std::uint32_t bone_k) -> bool {
                const std::uint32_t hdr = op | (std::uint32_t(at) << 4) |
                                          (std::uint32_t(sp) << 8);
                const float lim =
                    sp == rig::IkSpace::World ? rig::kIkWorldTargetLimit : rig::kIkTargetLimit;
                CameraPose cp{};
                cp[0] = double(hdr);
                cp[1] = double(rig::quantize_ik_target(pt[0], lim));
                cp[2] = double(rig::quantize_ik_target(pt[1], lim));
                cp[3] = double(rig::quantize_ik_target(pt[2], lim));
                cp[4] = double(uid);
                cp[5] = double(bone_k);
                cp[6] = 0.0;
                return d.send(EditorAction::SceneSandboxRigIkSpace, double(selected_index), &cp);
            };
            const auto model_frame = [&]() -> rig::BoneTransform {
                rig::BoneTransform tf{};
                if (info) {
                    for (int a = 0; a < 3; ++a)
                        tf.position[a] = info->root_position[a];
                    tf.rotation = info->root_rotation;
                    tf.scale = info->root_scale;
                }
                return tf;
            };
            const auto pelvis_frame = [&]() -> rig::BoneTransform {
                if (info) {
                    const std::size_t n = std::min(info->classes.size(), info->bone_frames.size());
                    for (std::size_t b = 0; b < n; ++b)
                        if (info->classes[b].role == rig::Role::Pelvis)
                            return info->bone_frames[b];
                }
                return model_frame();
            };
            const auto space_frame_of = [&](rig::IkSpace sp, std::uint32_t uid,
                                            std::uint32_t bone_k) -> rig::BoneTransform {
                if (sp == rig::IkSpace::World)
                    return rig::BoneTransform{};
                if (sp == rig::IkSpace::Pelvis)
                    return pelvis_frame();
                if (sp == rig::IkSpace::Object && uid != 0) {
                    if (bone_k != 0) {
                        if (const auto tinfo = scene_sandbox_runtime::rig_info(uid)) {
                            const std::size_t n =
                                std::min(tinfo->names.size(), tinfo->bone_frames.size());
                            for (std::size_t b = 0; b < n; ++b)
                                if (rig::bone_key(tinfo->names[b]) == bone_k)
                                    return tinfo->bone_frames[b];
                        }
                    }
                    if (const auto scn = editor_scene_sandbox_snapshot()) {
                        const unsigned n = std::min<unsigned>(scn->count, unsigned(ss::kMaxItems));
                        for (unsigned i = 0; i < n; ++i) {
                            if (scn->items[i].uid == uid) {
                                ss::Transform stf{};
                                if (ss::build_transform(scn->items[i], stf)) {
                                    rig::BoneTransform bt{};
                                    for (int a = 0; a < 3; ++a)
                                        bt.position[a] = stf.position[a];
                                    bt.rotation = {stf.quat[0], stf.quat[1], stf.quat[2],
                                                   stf.quat[3]};
                                    bt.scale = stf.scale;
                                    return bt;
                                }
                            }
                        }
                    }
                }
                return model_frame();
            };

            // Pole mode row: recessed Kara segmented tray (Roll angle | 3D Pole), flush right.
            k::BeginRow(28, 10);
            k::Text("Pole", t::text_muted, k::Role::Body, 28.0f, 72.0f);
            {
                const float sc = k::Scale();
                const float tray_w = k::Avail();
                const ImRect tray = k::Place(tray_w, 28.0f);
                auto* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
                dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                            ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f),
                            t::U32(t::border_default), 5.0f * sc, 0, 1.0f);
                const bool pos_pole = limb.pole_mode == rig::PoleMode::Position;
                const bool dis = (info == nullptr || leg_dead);
                const float cw = (tray_w - 4.0f) * 0.5f;
                static const char* const kPoleIds[2]{"Roll##rig-ik-pole-roll",
                                                     "3D Pole##rig-ik-pole-pos"};
                static const char* const kPoleNames[2]{"Roll angle", "3D Pole"};
                for (int pi = 0; pi < 2; ++pi) {
                    const float x0 = tray.Min.x + (2.0f + float(pi) * cw) * sc;
                    const ImRect cell(ImVec2(std::round(x0), tray.Min.y + 2.0f * sc),
                                      ImVec2(std::round(x0 + cw * sc), tray.Max.y - 2.0f * sc));
                    const ImGuiID cid = ImGui::GetID(kPoleIds[pi]);
                    bool hov = false, held = false, clk = false;
                    if (ImGui::ItemAdd(cell, cid)) {
                        if (!dis && !d.measuring)
                            clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
                        else
                            hov = ImGui::IsMouseHoveringRect(cell.Min, cell.Max) && !d.measuring;
                    }
                    if (hov) {
                        if (!dis)
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip("Switch between Roll angle (+-120 deg) and a draggable 3D "
                                       "hollow pole diamond (+-180 deg full bend plane).",
                                       cell);
                    }
                    const bool on = (pi == 1) ? pos_pole : !pos_pole;
                    if (on)
                        dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
                    const float tw = k::TextWidth(kPoleNames[pi], k::Role::Small) * sc;
                    k::PaintText(
                        dl, k::Role::Small, kPoleNames[pi],
                        ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                               cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                        14.0f,
                        t::U32(dis ? t::icon_disabled
                               : on ? t::text_primary
                               : hov ? t::text_hover
                                     : t::text_muted));
                    if (clk && !on && live && !leg_dead) {
                        if (pi == 0) {
                            const float rpt[3]{limb.roll, 0.0f, 0.0f};
                            if (send_ik_space_action(1u, rig::IkSpace::Model, rpt, 0u, 0u)) {
                                limb.pole_mode = rig::PoleMode::Roll;
                                limb.pole_space = rig::IkSpace::Model;
                                limb.pole_space_uid = 0;
                                limb.pole_space_bone = 0;
                                hold();
                            }
                        } else {
                            float pole_pt[3]{};
                            rig::promote_roll_to_pole(info->ik_elbow[at], info->ik_pole_dir[at],
                                                      info->ik_limb_length[at], pole_pt);
                            if (send_ik_space_action(0u, rig::IkSpace::Model, pole_pt, 0u, 0u)) {
                                limb.pole_mode = rig::PoleMode::Position;
                                for (int a = 0; a < 3; ++a)
                                    limb.pole[a] = pole_pt[a];
                                hold();
                            }
                        }
                    }
                }
            }
            k::EndRow();

            // Target space row: recessed Kara segmented tray (Model | World | Pelvis | Object).
            k::VGap(8);
            k::BeginRow(28, 10);
            k::Text("Space", t::text_muted, k::Role::Body, 28.0f, 72.0f);
            {
                const float sc = k::Scale();
                const float tray_w = k::Avail();
                const ImRect tray = k::Place(tray_w, 28.0f);
                auto* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
                dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                            ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f),
                            t::U32(t::border_default), 5.0f * sc, 0, 1.0f);
                const bool dis = (info == nullptr);
                const float cw = (tray_w - 4.0f) * 0.25f;
                for (int si = 0; si < 4; ++si) {
                    const auto sp = rig::IkSpace(si);
                    const float x0 = tray.Min.x + (2.0f + float(si) * cw) * sc;
                    const ImRect cell(ImVec2(std::round(x0), tray.Min.y + 2.0f * sc),
                                      ImVec2(std::round(x0 + cw * sc), tray.Max.y - 2.0f * sc));
                    char sid[48];
                    std::snprintf(sid, sizeof(sid), "%s##rig-ik-sp-%zu-%d",
                                  rig::kIkSpaceLabels[si], at, si);
                    const ImGuiID cid = ImGui::GetID(sid);
                    bool hov = false, held = false, clk = false;
                    if (ImGui::ItemAdd(cell, cid)) {
                        if (!dis && !d.measuring)
                            clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
                        else
                            hov = ImGui::IsMouseHoveringRect(cell.Min, cell.Max) && !d.measuring;
                    }
                    if (hov) {
                        if (!dis)
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip(
                            "Zero-pop coordinate space for this limb target. World locks feet "
                            "even over a playing clip; Object locks onto another actor's bone.",
                            cell);
                    }
                    const bool on = limb.target_space == sp;
                    if (on)
                        dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
                    const float tw = k::TextWidth(rig::kIkSpaceLabels[si], k::Role::Small) * sc;
                    k::PaintText(
                        dl, k::Role::Small, rig::kIkSpaceLabels[si],
                        ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                               cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                        14.0f,
                        t::U32(dis ? t::icon_disabled
                               : on ? t::text_primary
                               : hov ? t::text_hover
                                     : t::text_muted));
                    if (clk && live) {
                        if (sp == rig::IkSpace::Object) {
                            if (const auto scn = editor_scene_sandbox_snapshot()) {
                                const unsigned n =
                                    std::min<unsigned>(scn->count, unsigned(ss::kMaxItems));
                                unsigned candidates = 0;
                                unsigned only_oi = n;
                                for (unsigned oi = 0; oi < n; ++oi) {
                                    if (scn->items[oi].uid != edit.uid && !scn->items[oi].is_light) {
                                        ++candidates;
                                        only_oi = oi;
                                    }
                                }
                                if (candidates == 1 && only_oi < n && scn->items[only_oi].rig()) {
                                    auto& bp = sandbox.bone_picker;
                                    bp.mode = SandboxUiState::BonePickerMode::IkSpaceBone;
                                    bp.target_uid = scn->items[only_oi].uid;
                                    bp.target_scene_idx = only_oi;
                                    bp.slave_scene_idx = selected_index;
                                    bp.ik_limb = int(at);
                                    bp.ik_for_pole = false;
                                    bp.opened_frame = ImGui::GetFrameCount();
                                    bp.anchor_screen = cell.Min;
                                } else if (candidates >= 1) {
                                    ImGui::OpenPopup("##rig-ik-obj-pick");
                                }
                            }
                        } else if (!on) {
                            const auto src_f = space_frame_of(
                                limb.target_space, limb.target_space_uid, limb.target_space_bone);
                            const auto dst_f = space_frame_of(sp, 0u, 0u);
                            float converted[3]{};
                            if (rig::ik_space_convert_point(src_f, dst_f, limb.target, converted) &&
                                send_ik_space_action(2u, sp, converted, 0u, 0u)) {
                                limb.target_space = sp;
                                limb.target_space_uid = 0;
                                limb.target_space_bone = 0;
                                for (int a = 0; a < 3; ++a)
                                    limb.target[a] = converted[a];
                                hold();
                            }
                        }
                    }
                }
            }
            if (ImGui::BeginPopup("##rig-ik-obj-pick")) {
                if (const auto scn = editor_scene_sandbox_snapshot()) {
                    const unsigned n = std::min<unsigned>(scn->count, unsigned(ss::kMaxItems));
                    for (unsigned oi = 0; oi < n; ++oi) {
                        const auto& cand = scn->items[oi];
                        if (cand.uid == edit.uid || cand.is_light)
                            continue;
                        char label[96];
                        const char* nm = cand.name[0] ? cand.name : "Object";
                        std::snprintf(label, sizeof(label), "%s%s##ik-obj-%u", nm,
                                      cand.rig() ? " (pick bone...)" : "", cand.uid);
                        if (ImGui::Selectable(label)) {
                            if (cand.rig()) {
                                auto& bp = sandbox.bone_picker;
                                bp.mode = SandboxUiState::BonePickerMode::IkSpaceBone;
                                bp.target_uid = cand.uid;
                                bp.target_scene_idx = oi;
                                bp.slave_scene_idx = selected_index;
                                bp.ik_limb = int(at);
                                bp.ik_for_pole = false;
                                bp.opened_frame = ImGui::GetFrameCount();
                                bp.anchor_screen = ImGui::GetWindowPos();
                            } else {
                                const auto src_f = space_frame_of(
                                    limb.target_space, limb.target_space_uid,
                                    limb.target_space_bone);
                                const auto dst_f = space_frame_of(rig::IkSpace::Object, cand.uid, 0u);
                                float converted[3]{};
                                if (rig::ik_space_convert_point(src_f, dst_f, limb.target,
                                                                converted) &&
                                    send_ik_space_action(2u, rig::IkSpace::Object, converted,
                                                         cand.uid, 0u)) {
                                    limb.target_space = rig::IkSpace::Object;
                                    limb.target_space_uid = cand.uid;
                                    limb.target_space_bone = 0u;
                                    for (int a = 0; a < 3; ++a)
                                        limb.target[a] = converted[a];
                                    hold();
                                }
                            }
                            ImGui::CloseCurrentPopup();
                        }
                    }
                }
                ImGui::EndPopup();
            }
            k::EndRow();
            k::VGap(12);
            k::BeginRow(28, 6);
            const float half = std::floor((k::Avail() - 6.0f) * 0.5f);
            if (k::Button("Snap to pose##rig-ik-snap", half, k::Btn::Secondary,
                          info == nullptr || leg_dead) &&
                live && !leg_dead) {
                rig::LimbTarget next = limb;
                next.enabled = true;
                next.roll = rig::quantize_ik_roll(info->ik_natural_roll[at]);
                float snap_pt[3]{info->ik_fk_end[at][0], info->ik_fk_end[at][1],
                                 info->ik_fk_end[at][2]};
                if (next.target_space != rig::IkSpace::Model) {
                    const auto dst_f = space_frame_of(next.target_space, next.target_space_uid,
                                                      next.target_space_bone);
                    float conv[3]{};
                    if (rig::ik_space_convert_point(model_frame(), dst_f, snap_pt, conv)) {
                        for (int a = 0; a < 3; ++a)
                            snap_pt[a] = conv[a];
                    }
                }
                const float lim = next.target_space == rig::IkSpace::World
                                      ? rig::kIkWorldTargetLimit
                                      : rig::kIkTargetLimit;
                for (int a = 0; a < 3; ++a)
                    next.target[a] = rig::quantize_ik_target(snap_pt[a], lim);
                if (ik_send_limb(d, selected_index, rig::Limb(at), next, kIkStandalone)) {
                    limb = next;
                    hold();
                }
            }
            if (leg_dead)
                dead_tip();
            else
                k::ItemTooltip("Move the target back to where the pose holds the limb.");
            // Disable limb is one undo step: its bakes and the limb off share one fresh
            // batch token, and the click is queued whole or not at all.
            if (k::Button("Disable limb##rig-ik-off", k::Avail(), k::Btn::Secondary,
                          info == nullptr) &&
                live && editor_event_ring_free() >= count_limb_off_events(info, pose, at) &&
                ik_limb_off(d, selected_index, info, pose, at, next_ik_batch_token())) {
                limb = rig::LimbTarget{};
                sandbox.ik_limb = -1;
                hold();
            }
            k::ItemTooltip("Stop driving this limb; it keeps its current pose.");
            k::EndRow();
        }
    }
    mark_drag(edit, active);
}

bool mesh_send(RailDesignState& d, unsigned selected_index, std::uint64_t mask, bool reset) {
    CameraPose p{};
    p[0] = reset ? 1.0 : 0.0;
    if (!reset) {
        p[1] = double(std::uint32_t(mask & 0xFFFFFFFFu));
        p[2] = double(std::uint32_t(mask >> 32));
    }
    return d.send(EditorAction::SceneSandboxRigMeshGroups, selected_index, &p);
}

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

bool appearance_offered(const SandboxUiState::AppearanceEdit& a) {
    std::size_t choices = 0;
    for (const auto& body : a.bodies)
        choices += body.groups.size();
    return choices > 1;
}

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
        k::BeginRow(20, 8);
        k::Text("Bodygroups", t::text_dim, k::Role::Small, 18);
        sandbox.rig_rects[25] = ImVec4();
        if (section_reset("Reset##rig-appearance-reset", picked && usable, d.measuring,
                          "Every part back to the model default.", &sandbox.rig_rects[23]) &&
            live) {
            a.mask_until = -1;
            mesh_send(d, selected_index, 0, true);
        }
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
                k::BeginRow(20, 8);
                if (k::Checkbox(id, &on, !usable))
                    commit(rig::with_mesh_group(shown, body.groups[0], on));
                mark();
                k::EndRow();
                k::VGap(8);
                continue;
            }
            k::BeginRow(28, 8);
            k::Label(sandbox_fit(body.label, 72, k::Role::Body).c_str(), 72);
            if (n <= 3) {
                const float sc = k::Scale();
                const float tray_w = k::Avail();
                const ImRect tray = k::Place(tray_w, 28.0f);
                if (first) {
                    sandbox.rig_rects[22] = ImVec4(tray.Min.x, tray.Min.y, tray.Max.x, tray.Max.y);
                    first = false;
                }
                auto* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
                dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                            ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f),
                            t::U32(t::border_default), 5.0f * sc, 0, 1.0f);
                const float cw = (tray_w - 4.0f) / float(n);
                const int current = rig::bodygroup_current(shown, body);
                for (std::size_t c = 0; c < n; ++c) {
                    const bool on = int(c) == current;
                    const float x0 = tray.Min.x + (2.0f + float(c) * cw) * sc;
                    const ImRect cell(ImVec2(std::round(x0), tray.Min.y + 2.0f * sc),
                                      ImVec2(std::round(x0 + cw * sc), tray.Max.y - 2.0f * sc));
                    const std::string text = sandbox_fit(body.choices[c], cw - 12.0f, k::Role::Small);
                    std::snprintf(id, sizeof(id), "%s##rig-body-%zu-%zu", text.c_str(), b, c);
                    const ImGuiID cid = ImGui::GetID(id);
                    bool hov = false, held = false, clk = false;
                    if (ImGui::ItemAdd(cell, cid) && usable && !d.measuring)
                        clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
                    if (hov && usable)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (on)
                        dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
                    const float tw = k::TextWidth(text.c_str(), k::Role::Small) * sc;
                    k::PaintText(
                        dl, k::Role::Small, text.c_str(),
                        ImVec2(cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f),
                               cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                        14.0f,
                        t::U32(!usable ? t::icon_disabled
                               : on    ? t::text_primary
                               : hov   ? t::text_hover
                                       : t::text_muted));
                    if (clk)
                        commit(rig::with_bodygroup_choice(shown, body, c));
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
                d.send_pose(EditorAction::ScenePoseLibraryV2, double(selected_index), {1.0, 0.0, double(d.pose_lib_mask)});
            } else {
                pose_library_send(d, selected_index, 1, 0);
            }
        }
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
                    d.send_pose(EditorAction::ScenePoseLibraryV2, double(selected_index), {0.0, double(entry.id), double(d.pose_lib_mask)});
                } else {
                    pose_library_send(d, selected_index, 0, entry.id);
                }
            }
            if (ImGui::IsItemHovered())
                k::ShowTooltip("Apply this pose to the character (one undo step).");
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

// C8-2 shared Kara Actor Shader editor used by Stage Rig -> Shader (per-hero uid)
// and Replay Look -> Hero shader (uid = 0 All Heroes).
const char* actor_look_preset_short_name(std::uint32_t preset) noexcept {
    switch (preset) {
    case actor_look_wire::kPresetCelNpr: return "Cel";
    case actor_look_wire::kPresetChrome: return "Chrome";
    case actor_look_wire::kPresetHologram: return "Holo";
    case actor_look_wire::kPresetMatteClay: return "Clay";
    case actor_look_wire::kPresetGoldStatue: return "Gold";
    case actor_look_wire::kPresetSilhouette: return "Silhouette";
    case actor_look_wire::kPresetRimLit: return "Rim";
    default: return "Custom";
    }
}

void draw_actor_look_editor(RailDesignState& d, RailDesignState::ActorLookUiState& ui,
                            std::uint32_t target_uid, const char* pfx, bool locked,
                            bool measuring, bool* color_popup_out = nullptr) {
    namespace al = actor_look_wire;
    const auto snap = editor_actor_look_snapshot();
    const al::Row* found = snap ? snap->find(target_uid) : nullptr;
    const al::Row row = found ? *found : al::default_row(target_uid);
    const bool row_enabled = (row.flags & al::kFlagEnabled) != 0;
    const double now = ImGui::GetTime();
    if (ui.last_uid != target_uid) {
        ui.last_uid = target_uid;
        ui.tint_dirty = ui.emissive_dirty = ui.rim_dirty = ui.shadow_dirty = false;
        ui.tint_hold_until = ui.emissive_hold_until = ui.rim_hold_until =
            ui.shadow_hold_until = -1.0;
    }
    auto sync_rgb = [&](const float src[3], double dst[3], bool dirty, double hold) {
        if (!dirty && now >= hold) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
        }
    };
    sync_rgb(row.tint_rgb, ui.tint, ui.tint_dirty, ui.tint_hold_until);
    sync_rgb(row.emissive_rgb, ui.emissive, ui.emissive_dirty, ui.emissive_hold_until);
    sync_rgb(row.rim_rgb, ui.rim, ui.rim_dirty, ui.rim_hold_until);
    sync_rgb(row.shadow_tint_rgb, ui.shadow, ui.shadow_dirty, ui.shadow_hold_until);

    char id[80];
    {
        bool en = row_enabled;
        std::snprintf(id, sizeof(id), "Enable override##%s-en", pfx);
        if (k::Checkbox(id, &en, locked) && !measuring) {
            d.send_pose(EditorAction::SetActorLook, double(al::kOpSetEnabled),
                        {double(target_uid), en ? 1.0 : 0.0});
        }
        k::ItemTooltip("Override hero surface shading without affecting the world.");
    }
    k::VGap(8);
    struct PresetBtn {
        std::uint32_t preset;
        const char* label;
    };
    static constexpr PresetBtn kPresetRows[2][4] = {
        {{al::kPresetDefault, "Default"},
         {al::kPresetCelNpr, "Cel"},
         {al::kPresetChrome, "Chrome"},
         {al::kPresetHologram, "Holo"}},
        {{al::kPresetGoldStatue, "Gold"},
         {al::kPresetMatteClay, "Clay"},
         {al::kPresetRimLit, "Rim"},
         {al::kPresetSilhouette, "Silhouette"}},
    };
    for (int r = 0; r < 2; ++r) {
        if (r > 0)
            k::VGap(4);
        k::BeginRow(28, 4);
        const float pw = std::floor((k::Avail() - 12.0f) * 0.25f);
        for (int c = 0; c < 4; ++c) {
            const auto& pb = kPresetRows[r][c];
            const bool sel = (pb.preset == al::kPresetDefault)
                                 ? (!row_enabled || row.preset == al::kPresetDefault)
                                 : (row_enabled && row.preset == pb.preset);
            std::snprintf(id, sizeof(id), "%s##%s-pre-%u", pb.label, pfx, pb.preset);
            if (k::Tab(id, sel, c == 3 ? 0.0f : pw, locked) && !measuring) {
                ui.tint_hold_until = ui.emissive_hold_until = ui.rim_hold_until =
                    ui.shadow_hold_until = -1.0;
                d.send_pose(EditorAction::SetActorLook, double(al::kOpSetPreset),
                            {double(target_uid), double(pb.preset)});
            }
        }
        k::EndRow();
    }
    k::VGap(10);
    k::Divider();
    k::VGap(10);

    auto draw_swatch_row = [&](const char* label, const char* tag, const char* tip,
                               double rgb[3], bool& dirty, double& hold_until,
                               double& commit_at, auto&& on_send) {
        char sw_id[64], pop_id[64], hsv_id[64];
        std::snprintf(sw_id, sizeof(sw_id), "##%s-%s-sw", pfx, tag);
        std::snprintf(pop_id, sizeof(pop_id), "##%s-%s-pop", pfx, tag);
        std::snprintf(hsv_id, sizeof(hsv_id), "##%s-%s-hsv", pfx, tag);
        k::BeginRow(34, 8);
        k::Label(label, 76);
        ColorSwatchOpts o{sw_id, pop_id, hsv_id, tip, 240.f, 264.f, 220.f};
        o.hand_cursor = true;
        o.check_disabled = true;
        o.frame_style = true;
        o.popup_open_out = color_popup_out;
        kara_color_swatch_popup(
            rgb, dirty, commit_at, now, measuring, o,
            [&](const double c[3]) {
                if (on_send(c))
                    hold_until = now + 0.8;
            },
            [] {});
        k::EndRow();
    };

    {
        f::Greyed off_g(locked);
        draw_swatch_row(
            "Tint", "tint", "Pick hero surface tint colour.", ui.tint, ui.tint_dirty,
            ui.tint_hold_until, ui.tint_commit_at, [&](const double c[3]) {
                const double str = row.tint_strength > 1e-4f ? double(row.tint_strength) : 0.5;
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetTint),
                                   {double(target_uid), std::clamp(c[0], 0.0, 1.0),
                                    std::clamp(c[1], 0.0, 1.0), std::clamp(c[2], 0.0, 1.0), str});
            });
        k::VGap(6);
        std::snprintf(id, sizeof(id), "Tint mix###%s-tint-str", pfx);
        stream_scene_slider(
            d, id, double(row.tint_strength), 0.0f, 1.0f, "%.2f", 76, f::Resets(0.0f), now,
            measuring, "Blend strength of the Tint colour.", [&](double v) {
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetTint),
                                   {double(target_uid), ui.tint[0], ui.tint[1], ui.tint[2],
                                    std::clamp(v, 0.0, 1.0)});
            });

        k::VGap(8);
        draw_swatch_row(
            "Emissive", "em", "Pick hero emissive glow colour.", ui.emissive, ui.emissive_dirty,
            ui.emissive_hold_until, ui.emissive_commit_at, [&](const double c[3]) {
                const double str =
                    row.emissive_strength > 1e-4f ? double(row.emissive_strength) : 0.5;
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetEmissive),
                                   {double(target_uid), std::clamp(c[0], 0.0, 1.0),
                                    std::clamp(c[1], 0.0, 1.0), std::clamp(c[2], 0.0, 1.0), str});
            });
        k::VGap(6);
        std::snprintf(id, sizeof(id), "Glow###%s-em-str", pfx);
        stream_scene_slider(
            d, id, double(row.emissive_strength), 0.0f, 4.0f, "%.2f", 76, f::Resets(0.0f), now,
            measuring, "Self-lit emissive glow strength.", [&](double v) {
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetEmissive),
                                   {double(target_uid), ui.emissive[0], ui.emissive[1],
                                    ui.emissive[2], std::clamp(v, 0.0, 4.0)});
            });

        k::VGap(10);
        std::snprintf(id, sizeof(id), "Roughness###%s-rough", pfx);
        stream_scene_slider(
            d, id, double(row.roughness_bias), -1.0f, 1.0f, "%+.2f", 76, f::Resets(0.0f), now,
            measuring, "Negative sharpens glossy reflections; positive makes matte clay.",
            [&](double v) {
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetSurface),
                                   {double(target_uid), std::clamp(v, -1.0, 1.0),
                                    double(row.metallic), double(row.outline_width),
                                    double(row.toon_bands)});
            });

        k::VGap(8);
        std::snprintf(id, sizeof(id), "Metallic###%s-metal", pfx);
        stream_scene_slider(
            d, id, double(row.metallic), 0.0f, 1.0f, "%.2f", 76, f::Resets(0.0f), now, measuring,
            "Metallic specular response (chrome, gold, brushed steel).", [&](double v) {
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetSurface),
                                   {double(target_uid), double(row.roughness_bias),
                                    std::clamp(v, 0.0, 1.0), double(row.outline_width),
                                    double(row.toon_bands)});
            });

        k::VGap(8);
        std::snprintf(id, sizeof(id), "Rim###%s-rim", pfx);
        stream_scene_slider(
            d, id, double(row.rim_strength), 0.0f, 3.0f, "%.2f", 76, f::Resets(0.0f), now,
            measuring, "Fresnel edge rim glow strength.", [&](double v) {
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetRim),
                                   {double(target_uid), ui.rim[0], ui.rim[1], ui.rim[2],
                                    std::clamp(v, 0.0, 3.0), double(row.rim_power)});
            });

        k::VGap(8);
        std::snprintf(id, sizeof(id), "Ink outline###%s-outline", pfx);
        stream_scene_slider(
            d, id, double(row.outline_width), 0.0f, 3.0f, "%.1f px", 76, f::Resets(0.0f), now,
            measuring, "Silhouette and depth-crease ink outline width in pixels.", [&](double v) {
                return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetSurface),
                                   {double(target_uid), double(row.roughness_bias),
                                    double(row.metallic), std::clamp(v, 0.0, 3.0),
                                    double(row.toon_bands)});
            });

        k::VGap(10);
        std::snprintf(id, sizeof(id), "Fine-tune##%s-fine", pfx);
        k::Disclosure(id, &ui.fine_open);
        if (ui.fine_open) {
            k::VGap(8);
            std::snprintf(id, sizeof(id), "Exposure###%s-exp", pfx);
            stream_scene_slider(
                d, id, double(row.exposure), -2.0f, 2.0f, "%+.2f EV", 76, f::Resets(0.0f), now,
                measuring, "Per-hero exposure adjustment in stops.", [&](double v) {
                    return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetGrade),
                                       {double(target_uid), std::clamp(v, -2.0, 2.0),
                                        double(row.saturation), double(row.contrast)});
                });
            k::VGap(8);
            std::snprintf(id, sizeof(id), "Saturation###%s-sat", pfx);
            stream_scene_slider(
                d, id, double(row.saturation), 0.0f, 2.0f, "%.2f", 76, f::Resets(1.0f), now,
                measuring, "Per-hero colour saturation.", [&](double v) {
                    return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetGrade),
                                       {double(target_uid), double(row.exposure),
                                        std::clamp(v, 0.0, 2.0), double(row.contrast)});
                });
            k::VGap(8);
            std::snprintf(id, sizeof(id), "Contrast###%s-con", pfx);
            stream_scene_slider(
                d, id, double(row.contrast), 0.5f, 2.0f, "%.2f", 76, f::Resets(1.0f), now,
                measuring, "Per-hero tonal contrast.", [&](double v) {
                    return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetGrade),
                                       {double(target_uid), double(row.exposure),
                                        double(row.saturation), std::clamp(v, 0.5, 2.0)});
                });
            k::VGap(8);
            {
                static const char* const kBandLabels[6]{"Off", "2", "3", "4", "5", "6"};
                int band_idx = (row.toon_bands >= 2 && row.toon_bands <= 6)
                                   ? int(row.toon_bands - 1)
                                   : 0;
                k::BeginRow(30, 8);
                k::Label("Cel bands", 76);
                std::snprintf(id, sizeof(id), "##%s-bands", pfx);
                if (k::Segmented(id, &band_idx, kBandLabels, 6, 0, locked) && !measuring) {
                    const std::uint32_t bands = band_idx == 0 ? 0u : std::uint32_t(band_idx + 1);
                    d.send_pose(EditorAction::SetActorLook, double(al::kOpSetSurface),
                                {double(target_uid), double(row.roughness_bias),
                                 double(row.metallic), double(row.outline_width), double(bands)});
                }
                k::EndRow();
            }
            k::VGap(8);
            draw_swatch_row(
                "Rim color", "rimc", "Pick Fresnel rim light colour.", ui.rim, ui.rim_dirty,
                ui.rim_hold_until, ui.rim_commit_at, [&](const double c[3]) {
                    const double str = row.rim_strength > 1e-4f ? double(row.rim_strength) : 1.0;
                    return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetRim),
                                       {double(target_uid), std::clamp(c[0], 0.0, 1.0),
                                        std::clamp(c[1], 0.0, 1.0), std::clamp(c[2], 0.0, 1.0),
                                        str, double(row.rim_power)});
                });
            k::VGap(8);
            draw_swatch_row(
                "Shadow tint", "shdc", "Pick shadow tint colour for stylized shading.", ui.shadow,
                ui.shadow_dirty, ui.shadow_hold_until, ui.shadow_commit_at,
                [&](const double c[3]) {
                    return d.send_pose(EditorAction::SetActorLook, double(al::kOpSetShadowTint),
                                       {double(target_uid), std::clamp(c[0], 0.0, 1.0),
                                        std::clamp(c[1], 0.0, 1.0), std::clamp(c[2], 0.0, 1.0)});
                });
            k::VGap(8);
            {
                bool unlit = (row.flags & al::kFlagUnlit) != 0;
                bool scan = (row.flags & al::kFlagHologramScan) != 0;
                k::BeginRow(20, 14);
                std::snprintf(id, sizeof(id), "Unlit##%s-unlit", pfx);
                if (k::Checkbox(id, &unlit, locked) && !measuring) {
                    std::uint32_t nf = row.flags | al::kFlagEnabled;
                    nf = unlit ? (nf | al::kFlagUnlit) : (nf & ~al::kFlagUnlit);
                    d.send_pose(EditorAction::SetActorLook, double(al::kOpSetFlags),
                                {double(target_uid), double(nf)});
                }
                std::snprintf(id, sizeof(id), "Scanlines##%s-scan", pfx);
                if (k::Checkbox(id, &scan, locked) && !measuring) {
                    std::uint32_t nf = row.flags | al::kFlagEnabled;
                    nf = scan ? (nf | al::kFlagHologramScan) : (nf & ~al::kFlagHologramScan);
                    d.send_pose(EditorAction::SetActorLook, double(al::kOpSetFlags),
                                {double(target_uid), double(nf)});
                }
                k::EndRow();
            }
        }
    }
    k::VGap(12);
    k::BeginRow(30, 8);
    std::snprintf(id, sizeof(id), "Reset shader##%s-reset", pfx);
    if (k::Button(id, 0, k::Btn::Secondary, locked || !found) && !measuring) {
        ui.tint_hold_until = ui.emissive_hold_until = ui.rim_hold_until =
            ui.shadow_hold_until = -1.0;
        d.send_pose(EditorAction::SetActorLook, double(al::kOpReset), {double(target_uid), 0.0});
    }
    k::EndRow();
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
    const bool offered[kSectionCount] = {true,
                                         (features & rig::kFeatureHands) != 0,
                                         true,
                                         (features & rig::kFeatureExtras) != 0,
                                         true,
                                         ik_mask != 0,
                                         appearance_offered(look),
                                         true};
    if (sandbox.pose_section >= 0 && sandbox.pose_section < kSectionCount &&
        !offered[sandbox.pose_section] && !d.measuring)
        sandbox.pose_section = kSectionBone;
    const int drawn_section = sandbox.pose_section;
    split();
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
                k::VGap(10);
                rig_root_group(d, sandbox, item, selected_index, pose);
                for (int group = 0; group < 3; ++group) {
                    k::VGap(10);
                    rig_quick_group(d, sandbox, item, selected_index, rig_info, pose, group);
                }
            }
        }
    }
    if (offered[kSectionIk]) {
        split();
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
            k::VGap(10);
            ik_section(d, sandbox, selected_index, rig_info, pose, ik_mask);
        }
    }
    if (offered[kSectionHands]) {
        split();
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
            k::VGap(10);
            hands_section(d, sandbox, item, selected_index, features);
        }
    }
    if (offered[kSectionFace]) {
        split();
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
            k::VGap(10);
            face_section(d, sandbox, item, selected_index, features,
                         rig_info && rig_info->looking, false, rig_info != nullptr);
        }
    }
    if (offered[kSectionExtras]) {
        split();
        const char* summary = group_edited(shown, rig::DetailGroup::Extras) ? "Posed" : "";
        if (pose_section_header(d, sandbox, item, selected_index, kSectionExtras, summary,
                                drawn_section)) {
            k::VGap(10);
            extras_section(d, sandbox, item, selected_index, features);
        }
    }
    if (offered[kSectionAppearance]) {
        split();
        const bool custom = pose && pose->mesh.active &&
                            (!rig_info || pose->mesh.mask != rig_info->mesh_default);
        const char* summary = custom ? "Custom" : "";
        if (pose_section_header(d, sandbox, item, selected_index, kSectionAppearance, summary,
                                drawn_section)) {
            k::VGap(10);
            appearance_section(d, sandbox, item, selected_index, rig_info, pose);
        }
    }
    split();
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
            k::VGap(10);
            rig_bone_card(d, sandbox, item, selected_index, rig_info, pose);
            k::VGap(12);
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
    if (stage_mode) {
        k::VGap(12);
        k::Divider();
        k::VGap(10);
        const std::uint32_t take_opts =
            (sandbox.hero_take_bake_mode == 1 ? kHeroTakeOptPoseKeys : 0u) |
            (!sandbox.hero_take_capture_vfx ? kHeroTakeOptNoVfx : 0u);
        k::BeginRow(30, 6);
        if (!hero_take_recording) {
            if (k::Button("Record live take##rig-hero-take-start", 0, k::Btn::Secondary) &&
                !d.measuring) {
                d.send_pose(EditorAction::SceneHeroTake, double(selected_index),
                            {double(kHeroTakeOpStart), double(take_opts)});
            }
            k::ItemTooltip("Take over this hero in Play-Hero at its placed spot (abilities "
                           "unlocked, fast cooldowns, infinite ammo), capture full-body motion "
                           "and FX, then press your Dolly panel bind to stop and bake.");
        } else {
            const float cancel_w = 72.0f;
            if (k::Button("Stop & bake take##rig-hero-take-stop",
                          std::max(80.0f, k::Avail() - cancel_w - 6.0f), k::Btn::Secondary) &&
                !d.measuring) {
                d.send_pose(EditorAction::SceneHeroTake, double(selected_index),
                            {double(kHeroTakeOpStopBake)});
            }
            k::ItemTooltip("Finish recording and bake captured motion onto the Anim timeline.");
            if (k::Button("Cancel##rig-hero-take-cancel", 0, k::Btn::Secondary) && !d.measuring) {
                d.send_pose(EditorAction::SceneHeroTake, double(selected_index),
                            {double(kHeroTakeOpCancel)});
            }
        }
        k::EndRow();
        if (!hero_take_recording) {
            const char* take_badge =
                sandbox.hero_take_bake_mode == 1
                    ? (sandbox.hero_take_capture_vfx ? "Pose keys \xC2\xB7 FX" : "Pose keys")
                    : (sandbox.hero_take_capture_vfx ? "Full body \xC2\xB7 FX" : "Full body");
            const float tb_w = std::ceil(k::TextWidth(take_badge, k::Role::Small));
            k::VGap(8);
            k::BeginRow(18, 6);
            k::Disclosure("Live take options", &sandbox.hero_take_opts_open);
            k::Spring(tb_w);
            k::Text(take_badge, t::text_dim, k::Role::Small, 18, tb_w, k::Align::Right);
            k::EndRow();
            if (sandbox.hero_take_opts_open) {
                k::VGap(8);
                static const char* const kBakeModes[2]{"Full body (30 Hz)", "Pose keys"};
                int bm = std::clamp(sandbox.hero_take_bake_mode, 0, 1);
                if (k::Segmented("##hero-take-bake-mode", &bm, kBakeModes, 2, 0) && !d.measuring)
                    sandbox.hero_take_bake_mode = bm;
                k::ItemTooltip("Full body streams lossless 30 Hz shooting, recoil, and ability "
                               "bones (tweak on Animation Layers). Pose keys bakes editable "
                               "pose diamonds directly onto the Anim Base track.");
                k::VGap(8);
                k::BeginRow(20, 8);
                k::Checkbox("Capture ability & shooting FX##hero-take-vfx",
                            &sandbox.hero_take_capture_vfx);
                k::ItemTooltip("Record live ability particles and muzzle flashes onto Stage FX.");
                k::EndRow();
            }
        }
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
    if (sandbox.clips.pending_uid == uid)
        sandbox.clips.pending_until = -1;
    const auto timeline = editor_scene_anim_snapshot();
    sandbox.rig_reset_uid = uid;
    sandbox.rig_reset_seq = seq;
    sandbox.rig_reset_anim_seq = timeline ? timeline->sequence : 0u;
    sandbox.rig_reset_had_poses = timeline && timeline->has_poses(uid);
    sandbox.rig_reset_until = now + 1;
}

void rig_pose_stage_footer(RailDesignState& d, SandboxUiState& sandbox, unsigned selected_index,
                           bool stage_mode, bool hero_take_recording) {
    if (!stage_mode)
        return;
    k::VGap(12);
    k::Divider();
    k::VGap(10);
    const std::uint32_t take_opts =
        (sandbox.hero_take_bake_mode == 1 ? kHeroTakeOptPoseKeys : 0u) |
        (!sandbox.hero_take_capture_vfx ? kHeroTakeOptNoVfx : 0u);
    k::BeginRow(30, 6);
    if (!hero_take_recording) {
        if (k::Button("Record live take##rig-hero-take-start", 0, k::Btn::Secondary) &&
            !d.measuring) {
            d.send_pose(EditorAction::SceneHeroTake, double(selected_index),
                        {double(kHeroTakeOpStart), double(take_opts)});
        }
        k::ItemTooltip("Take over this hero in Play-Hero at its placed spot (abilities unlocked, "
                       "fast cooldowns, infinite ammo), capture full-body motion and FX, then "
                       "press your Dolly panel bind to stop and bake.");
    } else {
        const float cancel_w = 72.0f;
        if (k::Button("Stop & bake take##rig-hero-take-stop",
                      std::max(80.0f, k::Avail() - cancel_w - 6.0f), k::Btn::Secondary) &&
            !d.measuring) {
            d.send_pose(EditorAction::SceneHeroTake, double(selected_index),
                        {double(kHeroTakeOpStopBake)});
        }
        k::ItemTooltip("Finish recording and bake captured motion onto the Anim timeline.");
        if (k::Button("Cancel##rig-hero-take-cancel", 0, k::Btn::Secondary) && !d.measuring) {
            d.send_pose(EditorAction::SceneHeroTake, double(selected_index),
                        {double(kHeroTakeOpCancel)});
        }
    }
    k::EndRow();
    if (!hero_take_recording) {
        const char* take_badge =
            sandbox.hero_take_bake_mode == 1
                ? (sandbox.hero_take_capture_vfx ? "Pose keys \xC2\xB7 FX" : "Pose keys")
                : (sandbox.hero_take_capture_vfx ? "Full body \xC2\xB7 FX" : "Full body");
        const float tb_w = std::ceil(k::TextWidth(take_badge, k::Role::Small));
        k::VGap(8);
        k::BeginRow(18, 6);
        k::Disclosure("Live take options", &sandbox.hero_take_opts_open);
        k::Spring(tb_w);
        k::Text(take_badge, t::text_dim, k::Role::Small, 18, tb_w, k::Align::Right);
        k::EndRow();
        if (sandbox.hero_take_opts_open) {
            k::VGap(8);
            static const char* const kBakeModes[2]{"Full body (30 Hz)", "Pose keys"};
            int bm = std::clamp(sandbox.hero_take_bake_mode, 0, 1);
            if (k::Segmented("##hero-take-bake-mode", &bm, kBakeModes, 2, 0) && !d.measuring)
                sandbox.hero_take_bake_mode = bm;
            k::ItemTooltip("Full body streams lossless 30 Hz shooting, recoil, and ability bones "
                           "(tweak on Animation Layers). Pose keys bakes editable pose diamonds "
                           "directly onto the Anim Base track.");
            k::VGap(8);
            k::BeginRow(20, 8);
            k::Checkbox("Capture ability & shooting FX##hero-take-vfx",
                        &sandbox.hero_take_capture_vfx);
            k::ItemTooltip("Record live ability particles and muzzle flashes onto Stage FX.");
            k::EndRow();
        }
    }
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

bool rig_pose_section_offered(SandboxUiState& sandbox, const ss::Item& item,
                              const scene_sandbox_runtime::RigInfo* rig_info, int pose_sec) {
    const std::uint32_t features = rig_info ? rig_info->detail_features : 0u;
    const std::uint32_t ik_mask = rig_info ? rig_info->ik_mask : 0u;
    switch (pose_sec) {
    case kSectionQuick: return true;
    case kSectionHands: return (features & rig::kFeatureHands) != 0;
    case kSectionFace: return true;
    case kSectionExtras: return (features & rig::kFeatureExtras) != 0;
    case kSectionBone: return true;
    case kSectionIk: return ik_mask != 0;
    case kSectionAppearance: {
        auto& look = appearance_of(sandbox, item, rig_info);
        return appearance_offered(look);
    }
    case kSectionShader:
        return true;
    default: return false;
    }
}

void rig_pose_section_summary(SandboxUiState& sandbox, const ss::Item& item,
                              const scene_sandbox_runtime::RigInfo* rig_info,
                              const rig::Pose* pose, int pose_sec, char* out,
                              std::size_t out_cap) {
    out[0] = '\0';
    const std::uint32_t features = rig_info ? rig_info->detail_features : 0u;
    const std::uint32_t ik_mask = rig_info ? rig_info->ik_mask : 0u;
    auto& shown = detail_shown(sandbox, item, pose);
    switch (pose_sec) {
    case kSectionQuick: {
        int posed = pose && pose->root_active() ? 1 : 0;
        const std::uint32_t mask = rig_info ? rig_info->control_mask : ~0u;
        for (std::size_t control = 0; control < rig::kControlCount; ++control)
            if ((mask & (1u << control)) && pose && pose->controls[control] != 0.0f)
                ++posed;
        if (posed)
            std::snprintf(out, out_cap, "%d posed", posed);
        break;
    }
    case kSectionIk: {
        const rig::LimbIk& ik = ik_shown(sandbox, item.uid, pose, ImGui::GetTime());
        int on = 0, last = -1;
        for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb)
            if (ik.limbs[limb].enabled && (ik_mask & (1u << limb))) {
                ++on;
                last = int(limb);
            }
        if (on == 1)
            std::snprintf(out, out_cap, "%s", rig::kLimbLabels[last]);
        else if (on > 1)
            std::snprintf(out, out_cap, "%d limbs", on);
        else if (ik.pelvis_z != 0.0f)
            std::snprintf(out, out_cap, "Pelvis %+.0f", double(ik.pelvis_z));
        break;
    }
    case kSectionHands: {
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
            const std::size_t used = std::strlen(out);
            std::snprintf(out + used, out_cap - used, "%s%s %s", parts ? ", " : "",
                          side == 0 ? "L" : "R", name);
            ++parts;
        }
        break;
    }
    case kSectionFace: {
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
        if (preset_name)
            std::snprintf(out, out_cap, "%s%s", looking ? "Looking \xC2\xB7 " : "", preset_name);
        else if (looking)
            std::snprintf(out, out_cap, "Looking");
        else if (group_edited(shown, rig::DetailGroup::Face) || expr_tuned)
            std::snprintf(out, out_cap, "Posed");
        break;
    }
    case kSectionExtras:
        if (group_edited(shown, rig::DetailGroup::Extras))
            std::snprintf(out, out_cap, "Posed");
        break;
    case kSectionAppearance: {
        const bool custom = pose && pose->mesh.active &&
                            (!rig_info || pose->mesh.mask != rig_info->mesh_default);
        if (custom)
            std::snprintf(out, out_cap, "Custom");
        break;
    }
    case kSectionShader: {
        if (const auto al_snap = editor_actor_look_snapshot()) {
            if (const auto* r = al_snap->find(item.uid);
                r && (r->flags & actor_look_wire::kFlagEnabled) != 0)
                std::snprintf(out, out_cap, "%s", actor_look_preset_short_name(r->preset));
        }
        break;
    }
    case kSectionBone: {
        const char* bone_name = nullptr;
        if (rig_info && sandbox.rig_bone_key)
            for (const auto& name : rig_info->names)
                if (rig::bone_key(name) == sandbox.rig_bone_key) {
                    bone_name = name.c_str();
                    break;
                }
        if (bone_name) {
            std::string detail(bone_name);
            if (detail.size() > 24)
                detail = detail.substr(0, 21) + "...";
            std::snprintf(out, out_cap, "%s", detail.c_str());
        }
        break;
    }
    default:
        break;
    }
}

void rig_pose_section_body(RailDesignState& d, SandboxUiState& sandbox, const ss::Item& item,
                           unsigned selected_index, const scene_sandbox_runtime::RigInfo* rig_info,
                           const rig::Pose* pose, int pose_sec,
                           bool* color_popup_out = nullptr) {
    const std::uint32_t features = rig_info ? rig_info->detail_features : 0u;
    const std::uint32_t ik_mask = rig_info ? rig_info->ik_mask : 0u;
    const bool bind_mode = rig_info && rig_info->preset == rig::Preset::Bind;
    detail_shown(sandbox, item, pose);
    switch (pose_sec) {
    case kSectionQuick: {
        const auto rt = scene_sandbox_runtime::status();
        const bool boneless_live = rt.world_ready && !rt.loading_models && !rig_info;
        if (boneless_live) {
            k::Notice("This model has no posable skeleton.");
        } else {
            k::VGap(12);
            rig_body_section(d, sandbox, item, selected_index, rig_info, pose);
        }
        break;
    }
    case kSectionIk:
        k::VGap(12);
        ik_section(d, sandbox, selected_index, rig_info, pose, ik_mask);
        break;
    case kSectionHands:
        k::VGap(12);
        hands_section(d, sandbox, item, selected_index, features, bind_mode);
        break;
    case kSectionFace:
        k::VGap(12);
        face_section(d, sandbox, item, selected_index, features, rig_info && rig_info->looking,
                     bind_mode, rig_info != nullptr);
        break;
    case kSectionExtras:
        k::VGap(12);
        extras_section(d, sandbox, item, selected_index, features, bind_mode);
        break;
    case kSectionAppearance:
        k::VGap(12);
        appearance_section(d, sandbox, item, selected_index, rig_info, pose);
        break;
    case kSectionShader:
        k::VGap(12);
        draw_actor_look_editor(d, d.actor_look_stage, item.uid, "rig-shd",
                               editor_recording_locks_cameras(editor_recording_status().state),
                               d.measuring, color_popup_out);
        break;
    case kSectionBone:
        k::VGap(12);
        rig_bone_card(d, sandbox, item, selected_index, rig_info, pose);
        k::VGap(12);
        k::Divider();
        k::VGap(10);
        k::BeginRow(16, 6);
        k::Text("Viewport gizmos", t::text_dim, k::Role::Small, 16);
        k::EndRow();
        k::VGap(8);
        k::BeginRow(20, 14);
        k::Checkbox("Bones##sandbox-rig", &sandbox.rig_show_bone);
        k::ItemTooltip("Click a control shape or bone dot to select it, drag a ring to turn it "
                       "(Ctrl fine, Shift fast, Alt 15\xC2\xB0 steps, Esc cancels).");
        if (k::Checkbox("Shapes##sandbox-rig-shapes", &sandbox.rig_shape_controls)) {
            if (sandbox.rig_shape_controls)
                sandbox.rig_show_bone = true;
            viewport_settings_save(sandbox);
        }
        k::ItemTooltip("Draw Blender-style 3D control shapes (hoops, hand cuffs, foot arrows) "
                       "around major bones so they are easy to click in the viewport.");
        if ((features & rig::kFeatureFace) != 0) {
            if (k::Checkbox("Face pins##sandbox-rig-face-pins", &sandbox.rig_show_face_pins)) {
                if (sandbox.rig_show_face_pins)
                    sandbox.rig_face_pins_auto_suppressed = false;
            }
            k::ItemTooltip("Keep 3D facial control pins visible across all Rig tabs.");
        }
        k::EndRow();
        break;
    default:
        break;
    }
}

// Single-click full-width 360dp Pose Category Bar (Option A1):
// Body | IK | Hands | Face | [Extras] | [Looks] | Bone
// Returns the resolved active pose_section (guaranteed offered on this hero).
int draw_rig_pose_category_bar(RailDesignState& d, RailDesignState::SectionLayout* sec,
                               SandboxUiState& sandbox, const ss::Item& item,
                               const scene_sandbox_runtime::RigInfo* rig_info,
                               const rig::Pose* pose, bool measuring) {
    static constexpr int kOrder[kSectionCount]{
        kSectionQuick, kSectionIk, kSectionHands, kSectionFace,
        kSectionShader, kSectionExtras, kSectionAppearance, kSectionBone};
    static constexpr const char* kShortNames[kSectionCount]{
        "Body", "Hands", "Face", "Extras", "Bone", "IK", "Looks", "Shader"};
    std::vector<int> tabs;
    tabs.reserve(kSectionCount);
    for (int ps : kOrder) {
        if (!rig_pose_section_offered(sandbox, item, rig_info, ps))
            continue;
        if (sec) {
            const int ks = RailDesignState::rig_kara_section_for_pose(ps);
            if (ks >= 0 && sec->hidden[ks])
                continue;
        }
        tabs.push_back(ps);
    }
    if (tabs.empty())
        tabs.push_back(kSectionBone);

    int active = sandbox.pose_section;
    if (std::find(tabs.begin(), tabs.end(), active) == tabs.end()) {
        active = std::find(tabs.begin(), tabs.end(), kSectionBone) != tabs.end()
                     ? kSectionBone
                     : tabs.front();
        if (!measuring)
            sandbox.pose_section = active;
    }

    const float sc = k::Scale();
    const float full_w = k::Avail();
    const ImRect tray = k::Place(full_w, 30.0f);
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(tray.Min, tray.Max, t::U32(t::bg_field), 5.0f * sc);
    dl->AddRect(ImVec2(tray.Min.x + 0.5f, tray.Min.y + 0.5f),
                ImVec2(tray.Max.x - 0.5f, tray.Max.y - 0.5f), t::U32(t::border_default), 5.0f * sc,
                0, 1.0f);
    const float pad = 2.0f;
    const float inner_w = std::max(1.0f, full_w - pad * 2.0f);
    // Proportional tab widths so short labels (IK) never waste space and 6-7 tabs
    // (Body | IK | Hands | Face | Extras | Looks | Bone) stay crisp without cramping.
    float base_w[kSectionCount]{};
    bool tab_edited[kSectionCount]{};
    char tab_sum[kSectionCount][48]{};
    float total_base = 0.0f;
    for (std::size_t i = 0; i < tabs.size(); ++i) {
        const int ps = tabs[i];
        rig_pose_section_summary(sandbox, item, rig_info, pose, ps, tab_sum[i], sizeof(tab_sum[i]));
        tab_edited[i] = tab_sum[i][0] != '\0';
        base_w[i] = std::ceil(k::TextWidth(kShortNames[ps], k::Role::Small)) +
                    (tab_edited[i] ? 7.0f : 0.0f);
        total_base += base_w[i];
    }
    const float extra_per_tab = (inner_w - total_base) / float(tabs.size());
    float cursor_dp = pad;
    int ctx_pop_ps = -1;
    for (std::size_t i = 0; i < tabs.size(); ++i) {
        const int ps = tabs[i];
        const bool sel = (ps == active);
        const bool edited = tab_edited[i];
        const float cell_dp =
            (i + 1 == tabs.size()) ? std::max(16.0f, full_w - pad - cursor_dp)
                                   : std::max(16.0f, base_w[i] + extra_per_tab);
        const float x0 = tray.Min.x + cursor_dp * sc;
        const float x1 = (i + 1 == tabs.size()) ? (tray.Max.x - pad * sc)
                                                : (tray.Min.x + (cursor_dp + cell_dp) * sc);
        cursor_dp += cell_dp;
        const ImRect cell(ImVec2(std::round(x0), tray.Min.y + pad * sc),
                          ImVec2(std::round(x1), tray.Max.y - pad * sc));
        sandbox.rig_rects[section_rect(ps)] =
            ImVec4(cell.Min.x, cell.Min.y, cell.Max.x, cell.Max.y);
        const ImGuiID cid = ImGui::GetID(kSectionLabels[ps]);
        bool hov = false, held = false, clk = false;
        if (ImGui::ItemAdd(cell, cid) && !measuring) {
            clk = ImGui::ButtonBehavior(cell, cid, &hov, &held);
            if (hov && sec && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                ctx_pop_ps = ps;
        }
        if (hov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (edited)
                k::ShowTooltip(tab_sum[i], cell);
        }
        if (sel)
            dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::button_default), 3.5f * sc);
        const char* lbl = kShortNames[ps];
        const float tw = k::TextWidth(lbl, k::Role::Small) * sc;
        const float tx =
            cell.Min.x + std::round((cell.GetWidth() - tw) * 0.5f) - (edited ? 3.0f * sc : 0.0f);
        k::PaintText(dl, k::Role::Small, lbl,
                     ImVec2(tx, cell.Min.y + std::round((cell.GetHeight() - 14.0f * sc) * 0.5f)),
                     14.0f, t::U32(sel ? t::text_primary : (hov ? t::text_hover : t::text_muted)));
        if (edited) {
            dl->AddCircleFilled(ImVec2(tx + tw + 5.0f * sc, (cell.Min.y + cell.Max.y) * 0.5f),
                                2.1f * sc, t::U32(t::accent_default), 10);
        }
        if (clk && !measuring) {
            sandbox.pose_section = ps;
            sandbox.pose_section_scroll_reset = true;
            active = ps;
            if (sec) {
                const int ks = RailDesignState::rig_kara_section_for_pose(ps);
                if (ks >= 0 && sec->floated[ks].active) {
                    sec->bring_to_front(ks);
                } else {
                    for (int k = 0; k < kSectionCount; ++k) {
                        const int other = RailDesignState::rig_kara_section_for_pose(k);
                        if (other >= 0 && !sec->floated[other].active && sec->dock[other].tab == 7u)
                            sec->collapsed[other] = (k != ps);
                    }
                    sec->dirty_measure = true;
                }
            }
        }
    }
    if (sec && ctx_pop_ps >= 0 && !measuring) {
        const int ks = RailDesignState::rig_kara_section_for_pose(ctx_pop_ps);
        if (ks >= 0) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            sec->pop_out(ks, mp.x + 12.0f, mp.y + 12.0f);
            sec->collapsed[ks] = false;
        }
    }
    return active;
}

bool rig_resolve_character(RailDesignState& d, const SceneSandboxConfig& scene,
                           unsigned scene_count, bool measuring, std::vector<unsigned>& characters,
                           unsigned& selected_index) {
    characters.clear();
    for (unsigned index = 0; index < scene_count; ++index)
        if (scene.items[index].rig())
            characters.push_back(index);
    if (characters.empty())
        return false;
    auto& sandbox = d.sandbox;
    selected_index = sandbox.selected;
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
    return true;
}

void sync_rig_pose_after_toggle(RailDesignState& d, int section_idx) {
    d.sync_rig_pose_toggle(section_idx);
}
}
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

    bool resettable = posed;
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
        resettable = posed || clip_id != 0 || ring_held || ik_held;

        k::BeginRow(30, 6);
        {
            const char* cname = item.name[0] ? item.name : "Character";
            if (characters.size() > 1) {
                const float tw =
                    std::min(164.0f, std::ceil(k::TextWidth(cname, k::Role::Title)) + 24.0f);
                const ImRect tr = k::Place(tw, 28.0f);
                const ImGuiID tid = ImGui::GetID("##rig-character");
                ImGui::ItemAdd(tr, tid);
                bool thov = false, theld = false;
                const bool tclk = ImGui::ButtonBehavior(tr, tid, &thov, &theld);
                auto* tdl = ImGui::GetWindowDrawList();
                const float sc = k::Scale();
                if (thov) {
                    tdl->AddRectFilled(tr.Min, tr.Max, rail_theme::U32(28, 28, 31, 255), 4.0f * sc);
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                }
                k::PaintText(tdl, k::Role::Title, cname,
                             ImVec2(tr.Min.x + 2.0f * sc, tr.Min.y + 5.0f * sc), 18.0f,
                             t::U32(t::text_primary));
                const float chx = tr.Max.x - 8.0f * sc;
                const float chy = (tr.Min.y + tr.Max.y) * 0.5f;
                const ImVec2 ch[3]{ImVec2(chx - 3.0f * sc, chy - 1.5f * sc),
                                   ImVec2(chx, chy + 1.8f * sc),
                                   ImVec2(chx + 3.0f * sc, chy - 1.5f * sc)};
                tdl->AddPolyline(ch, 3, t::U32(thov ? t::text_primary : t::text_muted),
                                 ImDrawFlags_None, 1.3f * sc);
                if (tclk && !measuring)
                    ImGui::OpenPopup("##rig-char-menu");
                if (k::BeginPopupMenu("##rig-char-menu")) {
                    for (unsigned ci : characters) {
                        const auto& row = scene.items[ci];
                        const char* rname = row.name[0] ? row.name : "Character";
                        if (ImGui::MenuItem(rname, nullptr, ci == selected_index) &&
                            ci != selected_index) {
                            d.rig_last_char_uid = row.uid;
                            if (d.send(EditorAction::SceneSandboxSelect, double(ci))) {
                                sandbox.selected = ci;
                                sandbox.select_pending = true;
                                sandbox.select_pending_seq = 0;
                                sandbox.select_pending_until = now + 1;
                                sandbox.mirror_uid = row.uid;
                                sandbox.rig_bone_key = 0;
                            }
                        }
                    }
                    k::EndPopupMenu();
                }
            } else {
                k::Text(cname, t::text_primary, k::Role::Title, 28);
            }
        }
        sandbox.rig_rects[3] = ImVec4();
        // Right-aligned header cluster flush to exact 360dp right edge:
        // [Idle | Bind] + Key Pose diamond + Reset arc (zero floating boxes!).
        const float seg_w = 100.0f;
        const float key_w = 22.0f;
        const float rst_w = 22.0f;
        k::Spring(seg_w + 6.0f + key_w + 4.0f + rst_w);
        int base_idx = (preset == int(rig::Preset::Bind)) ? 1 : 0;
        static const char* const kBaseLabels[2]{"Idle", "Bind"};
        if (k::Segmented("##rig-base-seg", &base_idx, kBaseLabels, 2, seg_w)) {
            const int target_id = base_idx == 1 ? int(rig::Preset::Bind) : int(rig::kPosed);
            if (target_id != preset) {
                if (d.send_pose(EditorAction::SceneSandboxRigPreset, selected_index,
                                {double(target_id)})) {
                    sandbox.rig_preset_pending = target_id;
                    sandbox.rig_preset_uid = item.uid;
                    sandbox.rig_preset_until = now + 1;
                }
            }
        }
        {
            const ImRect kr = k::Place(key_w, 28.0f);
            sandbox.rig_rects[28] = ImVec4(kr.Min.x, kr.Min.y, kr.Max.x, kr.Max.y);
            const ImGuiID kid = ImGui::GetID("##rig-header-key");
            ImGui::ItemAdd(kr, kid);
            bool khov = false, kheld = false;
            const bool kclk = !measuring && ImGui::ButtonBehavior(kr, kid, &khov, &kheld);
            auto* kdl = ImGui::GetWindowDrawList();
            const float sc = k::Scale();
            if (khov) {
                kdl->AddRectFilled(kr.Min, kr.Max, rail_theme::U32(28, 28, 31, 255), 4.0f * sc);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            const KeyState ks = pose_key_state(item.uid, false);
            const ImVec2 kc((kr.Min.x + kr.Max.x) * 0.5f, (kr.Min.y + kr.Max.y) * 0.5f);
            const float r = (khov ? 6.0f : 5.5f) * sc;
            const ImVec2 kpts[4]{ImVec2(kc.x, kc.y - r), ImVec2(kc.x + r, kc.y),
                                 ImVec2(kc.x, kc.y + r), ImVec2(kc.x - r, kc.y)};
            if (ks.mark == KeyMark::Keyed) {
                kdl->AddConvexPolyFilled(kpts, 4, t::U32(t::key_gold));
            } else if (ks.mark == KeyMark::Animated) {
                kdl->AddConvexPolyFilled(kpts, 4, t::U32(t::text_muted));
            } else {
                kdl->AddPolyline(kpts, 4, t::U32(khov ? t::text_primary : t::text_muted),
                                 ImDrawFlags_Closed, 1.2f * sc);
            }
            if (khov) {
                char tip[112];
                const bool is_ly = ks.layer_id != 0;
                const char* who = is_ly && ks.layer_name[0] ? ks.layer_name : "Pose";
                if (ks.mark == KeyMark::Keyed)
                    std::snprintf(tip, sizeof(tip), "%s keyed at %.2f s (click to remove)",
                                  who, ks.key_time);
                else if (ks.mark == KeyMark::Animated)
                    std::snprintf(tip, sizeof(tip), "%s animated (click to key at %.2f s)",
                                  who, ks.time);
                else if (is_ly)
                    std::snprintf(tip, sizeof(tip), "Key current pose on %s at %.2f s",
                                  who, ks.time);
                else
                    std::snprintf(tip, sizeof(tip), "Key current pose at %.2f s", ks.time);
                k::ShowTooltip(tip, kr);
            }
            if (kclk && !measuring) {
                CameraPose p{};
                if (ks.layer_id != 0 && ks.layer_uid != 0) {
                    if (ks.mark == KeyMark::Keyed && ks.layer_key_id != 0) {
                        p[0] = double(kAnimLayerOpDeletePoseKey);
                        p[1] = double(ks.layer_id);
                        p[2] = double(ks.layer_key_id);
                    } else {
                        p[0] = double(kAnimLayerOpKeyPose);
                        p[1] = double(ks.layer_id);
                        p[2] = std::clamp(ks.time, 0.0, double(anim::kDurationMax));
                    }
                    d.send(EditorAction::SceneAnimLayer, double(ks.layer_uid), &p);
                } else if (ks.mark == KeyMark::Keyed && ks.index >= 0) {
                    p[0] = 3.0;
                    d.send(EditorAction::SceneAnimPoseKey, double(ks.index), &p);
                } else {
                    p[0] = 0.0;
                    p[1] = std::clamp(ks.time, 0.0, double(anim::kDurationMax));
                    d.send(EditorAction::SceneAnimPoseKey, double(selected_index), &p);
                }
            }
        }
        k::HGap(-2);
        {
            const ImRect rr = k::Place(rst_w, 28.0f);
            const ImGuiID rid = ImGui::GetID("Reset##sandbox-rig-reset");
            ImGui::ItemAdd(rr, rid);
            bool rhov = false, rheld = false;
            const bool rclk = resettable && ImGui::ButtonBehavior(rr, rid, &rhov, &rheld);
            auto* rdl = ImGui::GetWindowDrawList();
            const float sc = k::Scale();
            if (rhov && resettable) {
                rdl->AddRectFilled(rr.Min, rr.Max, rail_theme::U32(28, 28, 31, 255), 4.0f * sc);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            const ImU32 rcol = t::U32(!resettable ? t::icon_disabled
                                      : rhov      ? t::text_primary
                                                  : t::text_muted);
            draw_kara_inline_icon(rdl, ImVec2((rr.Min.x + rr.Max.x) * 0.5f,
                                              (rr.Min.y + rr.Max.y) * 0.5f),
                                  sc, 0, rcol);
            if (rhov)
                k::ShowTooltip("Reset pose edits (Body, Root, Bones, IK, Hands, Face, Extras). "
                               "Keeps Anim clips and Idle | Bind mode.");
            if (rclk && !measuring) {
                CameraPose p{};
                if (d.send(EditorAction::SceneSandboxRigReset, selected_index, &p))
                    rig_reset_sent(d, item.uid, rig_poses ? rig_poses->sequence : 0u, now);
            }
        }
        k::EndRow();
    }
    k::VGap(12);
    {
        static const char* const kRigTabs[3]{"Pose", "Clips", "Cloth"};
        const ImVec2 tab_origin = k::CursorScreenPos();
        const float sc = k::Scale();
        const float row_w_px = k::Avail() * sc;
        const ImVec4 bar(tab_origin.x, tab_origin.y, tab_origin.x + row_w_px,
                         tab_origin.y + 26.0f * sc);
        int rp = std::clamp(sandbox.rig_page, 0, 2);
        if (k::UnderlineTabs("##sandbox-rig-pages", &rp, kRigTabs, 3, 20.0f) && !measuring)
            sandbox.rig_page = rp;
        float tx = bar.x;
        for (int ti = 0; ti < 3; ++ti) {
            const float tw = std::ceil(k::TextWidth(kRigTabs[ti], k::Role::Body) * sc);
            sandbox.rig_rects[ti] = ImVec4(tx, bar.y, tx + tw, bar.w);
            tx += tw + 20.0f * sc;
        }
        if (sandbox.rig_page == 0) {
            // Option A1: Quiet baseline inline links (Poses v + overflow ...) aligned cleanly
            // to the Pose | Clips | Cloth baseline with ZERO floating mini-boxes!
            const float dots_w = 18.0f * sc;
            const float poses_txt_w = std::ceil(k::TextWidth("Poses", k::Role::Small)) * sc;
            const float poses_w = poses_txt_w + 11.0f * sc;
            const float link_h = 20.0f * sc;
            const float link_y = std::round(bar.y + 1.0f * sc);
            const float dots_x = std::round(bar.z - dots_w);
            const float poses_x = std::round(dots_x - 10.0f * sc - poses_w);
            const ImVec2 saved_cur = ImGui::GetCursorScreenPos();
            auto* dl = ImGui::GetWindowDrawList();

            // Quiet "Poses v" trigger
            const ImRect p_box(ImVec2(poses_x, link_y),
                               ImVec2(poses_x + poses_w, link_y + link_h));
            sandbox.rig_rects[35] = ImVec4(p_box.Min.x, p_box.Min.y, p_box.Max.x, p_box.Max.y);
            bool phov = false, pheld = false, pclk = false;
            if (!measuring) {
                const ImGuiID pid = ImGui::GetID("Poses##rig-pose-library");
                ImGui::ItemAdd(p_box, pid);
                pclk = ImGui::ButtonBehavior(p_box, pid, &phov, &pheld);
            }
            if (phov) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                k::ShowTooltip("Pose Library: built-in and saved poses for any hero.", p_box);
            }
            const ImVec4 pcol = (phov || pheld) ? t::text_primary : t::text_muted;
            const float base_y = std::round(bar.y + 4.0f * sc);
            k::PaintText(dl, k::Role::Small, "Poses", ImVec2(poses_x, base_y), 14.0f, t::U32(pcol));
            const float chx = std::round(poses_x + poses_txt_w + 6.0f * sc);
            const float chy = std::round(base_y + 7.0f * sc);
            const ImVec2 pch[3]{ImVec2(chx - 2.5f * sc, chy - 1.2f * sc),
                                ImVec2(chx, chy + 1.5f * sc),
                                ImVec2(chx + 2.5f * sc, chy - 1.2f * sc)};
            dl->AddPolyline(pch, 3, t::U32(pcol), ImDrawFlags_None, 1.2f * sc);

            // Quiet "..." overflow menu trigger (Flip L/R pose, Save/Open Poses, Reset pose)
            const ImRect m_box(ImVec2(dots_x, link_y), ImVec2(dots_x + dots_w, link_y + link_h));
            sandbox.rig_rects[34] = ImVec4(m_box.Min.x, m_box.Min.y, m_box.Max.x, m_box.Max.y);
            bool mhov = false, mheld = false, mclk = false;
            if (!measuring) {
                const ImGuiID mid = ImGui::GetID("More##rig-pose-more");
                ImGui::ItemAdd(m_box, mid);
                mclk = ImGui::ButtonBehavior(m_box, mid, &mhov, &mheld);
            }
            if (mhov) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                k::ShowTooltip("Pose actions: Flip L/R pose, Reset pose.", m_box);
            }
            const ImU32 dcol = t::U32((mhov || mheld) ? t::text_primary : t::text_muted);
            const float dcx = m_box.Min.x + dots_w * 0.5f;
            const float dcy = std::round(bar.y + 11.0f * sc);
            for (int di = -1; di <= 1; ++di)
                dl->AddCircleFilled(ImVec2(dcx + float(di) * 4.2f * sc, dcy), 1.2f * sc, dcol);

            if (pclk && !measuring)
                ImGui::OpenPopup("##rig-pose-library-popup");
            if (mclk && !measuring)
                ImGui::OpenPopup("##rig-pose-more-popup");
            if (!measuring) {
                pose_library_popup(d, selected_index, posed, p_box);
                if (k::BeginPopupMenu("##rig-pose-more-popup")) {
                    if (ImGui::MenuItem("Flip L/R pose##rig-pose-mirror", nullptr, false, posed)) {
                        CameraPose p{};
                        d.send(EditorAction::SceneSandboxRigMirror, selected_index, &p);
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Reset pose edits", nullptr, false, resettable)) {
                        CameraPose p{};
                        if (d.send(EditorAction::SceneSandboxRigReset, selected_index, &p))
                            rig_reset_sent(d, item.uid, rig_poses ? rig_poses->sequence : 0u, now);
                    }
                    k::EndPopupMenu();
                }
            }
            ImGui::SetCursorScreenPos(saved_cur);
        } else {
            sandbox.rig_rects[34] = ImVec4();
            sandbox.rig_rects[35] = ImVec4();
        }
    }

    // Drop 7A (C5-3): Native Kara inline Layer selector row below Pose | Clips | Cloth tabs.
    if (const auto layers_snap = editor_anim_layers_snapshot();
        layers_snap && layers_snap->has_layers(item.uid)) {
        const anim_layers::Layer* active_ly = layers_snap->active_layer(item.uid);
        std::vector<const anim_layers::Layer*> char_layers;
        for (const auto& ly : layers_snap->layers)
            if (ly.uid == item.uid)
                char_layers.push_back(&ly);
        std::sort(char_layers.begin(), char_layers.end(),
                  [](const anim_layers::Layer* a, const anim_layers::Layer* b) {
                      return a->order != b->order ? a->order < b->order : a->layer_id < b->layer_id;
                  });
        k::VGap(10);
        k::BeginRow(26.0f, 8.0f);
        k::Text("Layer", t::text_muted, k::Role::Small, 14.0f, 38.0f);
        const float field_w = std::max(80.0f, k::Avail());
        const ImRect pr = k::Place(field_w, 26.0f);
        const ImGuiID pid = ImGui::GetID("##rig-active-layer-pill");
        ImGui::ItemAdd(pr, pid);
        bool phov = false, pheld = false;
        const bool pclk = ImGui::ButtonBehavior(pr, pid, &phov, &pheld);
        auto* pdl = ImGui::GetWindowDrawList();
        const float sc = k::Scale();
        const ImVec4 dot_col = !active_ly ? t::text_dim
                               : active_ly->mode == anim_layers::LayerMode::Additive
                                     ? t::accent_default
                                     : t::key_gold;
        const ImVec4 fill = phov ? t::bg_field_soft : t::bg_field;
        const ImVec4 rim = phov ? t::text_muted : t::border_default;
        pdl->AddRectFilled(pr.Min, pr.Max, t::U32(fill), 4.0f * sc);
        pdl->AddRect(pr.Min, pr.Max, t::U32(rim), 4.0f * sc, 0, sc);
        const float cy = (pr.Min.y + pr.Max.y) * 0.5f;
        pdl->AddCircleFilled(ImVec2(pr.Min.x + 10.0f * sc, cy), 2.6f * sc, t::U32(dot_col));
        char banner[128];
        if (active_ly) {
            const char* ly_name = active_ly->name.empty() ? "Layer" : active_ly->name.c_str();
            std::snprintf(banner, sizeof(banner), "%s", ly_name);
        } else {
            std::snprintf(banner, sizeof(banner), "Base pose");
        }
        const std::string fitted =
            k::FitText(banner, std::max(40.0f, field_w - 36.0f), k::Role::Small, "\xE2\x80\xA6");
        k::PaintText(pdl, k::Role::Small, fitted.c_str(),
                     ImVec2(pr.Min.x + 19.0f * sc, pr.Min.y + (26.0f - 13.0f) * 0.5f * sc),
                     13.0f, t::U32(active_ly || phov ? t::text_primary : t::text_hover));
        const float chx = pr.Max.x - 10.0f * sc;
        const ImVec2 ch[3]{ImVec2(chx - 2.8f * sc, cy - 1.3f * sc),
                           ImVec2(chx, cy + 1.7f * sc),
                           ImVec2(chx + 2.8f * sc, cy - 1.3f * sc)};
        pdl->AddPolyline(ch, 3, t::U32(phov ? t::text_primary : t::text_muted),
                         ImDrawFlags_None, 1.25f * sc);
        if (phov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            k::ShowTooltip(active_ly
                               ? "Rig edits apply to this Animation Layer. Click to switch layer or add a new one."
                               : "Rig edits apply to the Base pose. Click to switch to an Animation Layer.");
        }
        if (pclk && !measuring)
            ImGui::OpenPopup("##rig-layer-picker");
        if (k::BeginPopupMenu("##rig-layer-picker")) {
            if (ImGui::MenuItem("Base pose", nullptr, active_ly == nullptr) && active_ly != nullptr) {
                d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                            {double(kAnimLayerOpSelect), 0.0});
            }
            ImGui::Separator();
            for (const anim_layers::Layer* ly : char_layers) {
                const char* ly_name = ly->name.empty() ? "Layer" : ly->name.c_str();
                const char* mode_short =
                    ly->mode == anim_layers::LayerMode::Additive ? "Add" : "Override";
                const char* mask_lbl =
                    anim_layers::kMaskLabels[std::min<std::size_t>(
                        std::size_t(ly->mask), std::size_t(anim_layers::LayerMask::Count) - 1)];
                const int pct = int(std::lround(std::clamp(ly->weight, 0.0f, 1.0f) * 100.0f));
                char row_lbl[128];
                std::snprintf(row_lbl, sizeof(row_lbl),
                              "%s   %s \xC2\xB7 %s \xC2\xB7 %d%%%s%s##rig-ly-%u",
                              ly_name, mode_short, mask_lbl, pct,
                              ly->muted ? " (Muted)" : "", ly->solo ? " (Solo)" : "", ly->layer_id);
                if (ImGui::MenuItem(row_lbl, nullptr, ly->active) && !ly->active) {
                    d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                {double(kAnimLayerOpSelect), double(ly->layer_id)});
                }
            }
            ImGui::Separator();
            const bool can_add = char_layers.size() < anim_layers::kMaxLayersPerChar;
            if (ImGui::MenuItem("+ New Layer", nullptr, false, can_add)) {
                d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                            {double(kAnimLayerOpAdd), 0.0,
                             double(anim_layers::LayerMode::Additive),
                             double(anim_layers::LayerMask::Full)});
            }
            k::EndPopupMenu();
        }
        k::EndRow();

        // Full Kara layer controls right in Rig when an extra layer is active (zero micro-boxes in Anim).
        if (active_ly) {
            const bool is_add = active_ly->mode == anim_layers::LayerMode::Additive;
            const std::size_t mask_i = std::min<std::size_t>(
                std::size_t(active_ly->mask), std::size_t(anim_layers::LayerMask::Count) - 1);

            // Row 2: [Add | Override] segmented pill + [Mask dropdown]
            k::VGap(6);
            k::BeginRow(26.0f, 8.0f);
            {
                const float seg_w = 114.0f;
                const ImRect sr = k::Place(seg_w, 26.0f);
                auto* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(sr.Min, sr.Max, t::U32(t::bg_field), 4.0f * sc);
                dl->AddRect(sr.Min, sr.Max, t::U32(t::border_default), 4.0f * sc, 0, sc);
                static const char* const kModes[2]{"Add", "Override"};
                const float sw[2]{46.0f, 64.0f};
                float sx = sr.Min.x + 2.0f * sc;
                for (int mi = 0; mi < 2; ++mi) {
                    const ImRect br(ImVec2(sx, sr.Min.y + 2.0f * sc),
                                    ImVec2(sx + sw[mi] * sc, sr.Max.y - 2.0f * sc));
                    const ImGuiID bid = ImGui::GetID(mi == 0 ? "##rig-ly-add" : "##rig-ly-ovr");
                    ImGui::ItemAdd(br, bid);
                    bool bhov = false, bheld = false;
                    const bool bclk = ImGui::ButtonBehavior(br, bid, &bhov, &bheld);
                    const bool on = (mi == 0) ? is_add : !is_add;
                    if (on)
                        dl->AddRectFilled(br.Min, br.Max, t::U32(t::button_default), 3.0f * sc);
                    else if (bhov)
                        dl->AddRectFilled(br.Min, br.Max, t::U32(t::bg_field_soft), 3.0f * sc);
                    const float tw = k::TextWidth(kModes[mi], k::Role::Small);
                    k::PaintText(dl, k::Role::Small, kModes[mi],
                                 ImVec2(br.Min.x + (sw[mi] - tw) * 0.5f * sc,
                                        br.Min.y + (22.0f - 13.0f) * 0.5f * sc),
                                 13.0f, t::U32(on || bhov ? t::text_primary : t::text_muted));
                    if (bhov) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip(mi == 0 ? "Additive: offsets on top of the base animation."
                                               : "Override: replaces the base pose on masked bones.");
                    }
                    if (bclk && !measuring && !on) {
                        const auto next_mode = mi == 0 ? anim_layers::LayerMode::Additive
                                                       : anim_layers::LayerMode::Override;
                        d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                    {double(kAnimLayerOpSetMode), double(active_ly->layer_id),
                                     double(next_mode)});
                    }
                    sx += sw[mi] * sc;
                }
            }
            {
                const float mask_w = std::max(72.0f, k::Avail());
                const ImRect mr = k::Place(mask_w, 26.0f);
                const ImGuiID mid = ImGui::GetID("##rig-ly-mask");
                ImGui::ItemAdd(mr, mid);
                bool mhov = false, mheld = false;
                const bool mclk = ImGui::ButtonBehavior(mr, mid, &mhov, &mheld);
                auto* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(mr.Min, mr.Max, t::U32(mhov ? t::bg_field_soft : t::bg_field), 4.0f * sc);
                dl->AddRect(mr.Min, mr.Max, t::U32(mhov ? t::text_muted : t::border_default), 4.0f * sc, 0, sc);
                char mlbl[48];
                std::snprintf(mlbl, sizeof(mlbl), "Mask: %s", anim_layers::kMaskLabels[mask_i]);
                const std::string mfit = k::FitText(mlbl, std::max(30.0f, mask_w - 24.0f),
                                                    k::Role::Small, "\xE2\x80\xA6");
                k::PaintText(dl, k::Role::Small, mfit.c_str(),
                             ImVec2(mr.Min.x + 8.0f * sc, mr.Min.y + (26.0f - 13.0f) * 0.5f * sc),
                             13.0f, t::U32(mhov ? t::text_primary : t::text_hover));
                const float mcx = mr.Max.x - 10.0f * sc, mcy = (mr.Min.y + mr.Max.y) * 0.5f;
                const ImVec2 mch[3]{ImVec2(mcx - 2.6f * sc, mcy - 1.2f * sc),
                                    ImVec2(mcx, mcy + 1.6f * sc),
                                    ImVec2(mcx + 2.6f * sc, mcy - 1.2f * sc)};
                dl->AddPolyline(mch, 3, t::U32(mhov ? t::text_primary : t::text_muted),
                                ImDrawFlags_None, 1.2f * sc);
                if (mhov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    k::ShowTooltip("Limit this layer to a body region.");
                }
                if (mclk && !measuring)
                    ImGui::OpenPopup("##rig-ly-mask-pop");
                if (k::BeginPopupMenu("##rig-ly-mask-pop")) {
                    for (std::size_t i = 0; i < std::size_t(anim_layers::LayerMask::Count); ++i) {
                        if (ImGui::MenuItem(anim_layers::kMaskLabels[i], nullptr, i == mask_i) &&
                            i != mask_i) {
                            d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                        {double(kAnimLayerOpSetMask), double(active_ly->layer_id),
                                         double(i)});
                        }
                    }
                    k::EndPopupMenu();
                }
            }
            k::EndRow();

            // Row 3: [Weight slider] + [Mute] + [...]
            k::VGap(6);
            k::BeginRow(26.0f, 6.0f);
            {
                const float mute_w = 48.0f, more_w = 26.0f;
                const float wt_w = std::max(72.0f, k::Avail() - mute_w - more_w - 12.0f);
                const ImRect wr = k::Place(wt_w, 26.0f);
                const ImGuiID wid = ImGui::GetID("##rig-ly-weight");
                ImGui::ItemAdd(wr, wid);
                bool whov = false, wheld = false;
                ImGui::ButtonBehavior(wr, wid, &whov, &wheld);
                float wval = std::clamp(active_ly->weight, 0.0f, 1.0f);
                if (wheld && !measuring && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    wval = std::clamp((ImGui::GetIO().MousePos.x - wr.Min.x) /
                                          std::max(1.0f, wr.GetWidth()),
                                      0.0f, 1.0f);
                    if (ImGui::GetIO().KeyShift)
                        wval = std::round(wval * 20.0f) / 20.0f;
                    d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                {double(kAnimLayerOpSetWeight), double(active_ly->layer_id),
                                 double(wval)});
                }
                auto* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(wr.Min, wr.Max, t::U32(t::bg_field), 4.0f * sc);
                if (wval > 0.005f) {
                    dl->AddRectFilled(wr.Min,
                                      ImVec2(wr.Min.x + wr.GetWidth() * wval, wr.Max.y),
                                      t::U32(t::Mix(t::bg_field, t::accent_default,
                                                    wheld || whov ? 0.50f : 0.34f)),
                                      4.0f * sc);
                }
                dl->AddRect(wr.Min, wr.Max,
                            t::U32(wheld || whov ? t::text_muted : t::border_default), 4.0f * sc, 0, sc);
                char wlbl[32];
                std::snprintf(wlbl, sizeof(wlbl), "Weight  %.0f%%", double(wval * 100.0f));
                const float wtw = k::TextWidth(wlbl, k::Role::Small);
                k::PaintText(dl, k::Role::Small, wlbl,
                             ImVec2(wr.Min.x + (wt_w - wtw) * 0.5f * sc,
                                    wr.Min.y + (26.0f - 13.0f) * 0.5f * sc),
                             13.0f, t::U32(t::text_primary));
                if (whov || wheld) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (!wheld)
                        k::ShowTooltip("Drag to blend layer strength (Shift snaps to 5%).");
                }

                // Mute toggle button
                const ImRect mut_r = k::Place(mute_w, 26.0f);
                const ImGuiID mut_id = ImGui::GetID("##rig-ly-mute");
                ImGui::ItemAdd(mut_r, mut_id);
                bool mut_hov = false, mut_held = false;
                const bool mut_clk = ImGui::ButtonBehavior(mut_r, mut_id, &mut_hov, &mut_held);
                const ImVec4 mut_bg = active_ly->muted
                                          ? t::Mix(t::bg_field, t::danger, mut_hov ? 0.36f : 0.24f)
                                          : (mut_hov ? t::button_hover : t::bg_field);
                const ImVec4 mut_bd = active_ly->muted
                                          ? t::Mix(t::border_default, t::danger, 0.72f)
                                          : (mut_hov ? t::text_muted : t::border_default);
                dl->AddRectFilled(mut_r.Min, mut_r.Max, t::U32(mut_bg), 4.0f * sc);
                dl->AddRect(mut_r.Min, mut_r.Max, t::U32(mut_bd), 4.0f * sc, 0, sc);
                const float mtw = k::TextWidth("Mute", k::Role::Small);
                k::PaintText(dl, k::Role::Small, "Mute",
                             ImVec2(mut_r.Min.x + (mute_w - mtw) * 0.5f * sc,
                                    mut_r.Min.y + (26.0f - 13.0f) * 0.5f * sc),
                             13.0f, t::U32(active_ly->muted || mut_hov ? t::text_primary : t::text_muted));
                if (mut_hov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    k::ShowTooltip(active_ly->muted ? "Unmute this layer." : "Mute this layer.");
                }
                if (mut_clk && !measuring) {
                    d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                {double(kAnimLayerOpToggleMute), double(active_ly->layer_id)});
                }

                // More actions menu (...)
                const ImRect mor_r = k::Place(more_w, 26.0f);
                const ImGuiID mor_id = ImGui::GetID("##rig-ly-more");
                ImGui::ItemAdd(mor_r, mor_id);
                bool mor_hov = false, mor_held = false;
                const bool mor_clk = ImGui::ButtonBehavior(mor_r, mor_id, &mor_hov, &mor_held);
                dl->AddRectFilled(mor_r.Min, mor_r.Max,
                                  t::U32(mor_hov ? t::button_hover : t::bg_field), 4.0f * sc);
                dl->AddRect(mor_r.Min, mor_r.Max,
                            t::U32(mor_hov ? t::text_muted : t::border_default), 4.0f * sc, 0, sc);
                const float dcy = (mor_r.Min.y + mor_r.Max.y) * 0.5f;
                const float dcx = (mor_r.Min.x + mor_r.Max.x) * 0.5f;
                const ImU32 dcol = t::U32(mor_hov ? t::text_primary : t::text_muted);
                for (int di = -1; di <= 1; ++di)
                    dl->AddCircleFilled(ImVec2(dcx + di * 4.5f * sc, dcy), 1.3f * sc, dcol);
                if (mor_hov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    k::ShowTooltip("Solo, bake down, duplicate, or delete layer.");
                }
                if (mor_clk && !measuring)
                    ImGui::OpenPopup("##rig-ly-more-pop");
                if (k::BeginPopupMenu("##rig-ly-more-pop")) {
                    if (ImGui::MenuItem("Solo layer", nullptr, active_ly->solo)) {
                        d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                    {double(kAnimLayerOpToggleSolo), double(active_ly->layer_id)});
                    }
                    if (ImGui::MenuItem("Bake down into Base")) {
                        d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                    {double(kAnimLayerOpBakeDown), double(active_ly->layer_id)});
                    }
                    if (ImGui::MenuItem("Duplicate layer", nullptr, false,
                                        char_layers.size() < anim_layers::kMaxLayersPerChar)) {
                        d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                    {double(kAnimLayerOpDuplicate), double(active_ly->layer_id)});
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Delete layer")) {
                        d.send_pose(EditorAction::SceneAnimLayer, double(item.uid),
                                    {double(kAnimLayerOpDelete), double(active_ly->layer_id)});
                    }
                    k::EndPopupMenu();
                }
            }
            k::EndRow();
        }
        k::VGap(10);
        k::Divider();
    }
}
namespace {
constexpr const char* kAttachSocketLabels[rig::kAttachPointCount]{"Hand R", "Hand L", "Head",
                                                                  "Pelvis", "Chest"};
constexpr rig::AttachPoint kAttachSocketPills[]{rig::AttachPoint::HandR, rig::AttachPoint::HandL,
                                                rig::AttachPoint::Head, rig::AttachPoint::Chest,
                                                rig::AttachPoint::Pelvis};

bool attach_frame_now(const SceneSandboxConfig& scene, unsigned scene_count,
                      const rig::PropAttach& attach, rig::BoneTransform& frame) {
    rig::PoseConfig probe;
    rig::PoseEntry entry;
    entry.uid = ~0u;
    entry.pose.attach = attach;
    probe.entries.push_back(std::move(entry));
    return sandbox_held_frame(scene, scene_count, &probe, ~0u, frame);
}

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

std::string hero_prop_owner(const rig::HeroProp& prop) {
    std::string folder = prop.hero ? prop.hero : "";
    while (!folder.empty() && folder.back() == '/')
        folder.pop_back();
    const std::size_t slash = folder.rfind('/');
    if (slash != std::string::npos)
        folder.erase(0, slash + 1);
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

bool hero_prop_shown(const SandboxUiState::HeroPropEdit& e, const SceneSandboxConfig& scene,
                     unsigned scene_count, const rig::PoseConfig* poses, std::uint32_t parent,
                     std::size_t id, double now) {
    const bool held = held_hero_prop(scene, scene_count, poses, parent, id) >= 0;
    if (e.prop == int(id) && now < e.until && held != e.held)
        return e.held;
    return held;
}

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

void paint_check(ImDrawList* dl, ImVec2 centre, float size, ImU32 colour, float thickness) {
    const ImVec2 points[3]{ImVec2(centre.x - size * 0.5f, centre.y),
                           ImVec2(centre.x - size * 0.15f, centre.y + size * 0.35f),
                           ImVec2(centre.x + size * 0.5f, centre.y - size * 0.4f)};
    dl->AddPolyline(points, 3, colour, ImDrawFlags_None, thickness);
}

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

void attachment_section(RailDesignState& d, SandboxUiState& sandbox,
                        const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, const ss::Item& item,
                        unsigned selected_index, bool measuring) {
    const rig::Pose* pose = poses ? poses->find(item.uid) : nullptr;
    const rig::PropAttach held = pose ? pose->attach : rig::PropAttach{};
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

constexpr const char* kAspectLabels[cinema::kAspectPresetCount]{
    "Off", "2.39:1 Scope", "2.00:1", "1.85:1", "16:9", "9:16", "4:3", "1:1 Square"};
constexpr const char* kSocialSafeLabels[cinema::kSocialPresetCount]{
    "Off", "TikTok", "Reels", "Shorts"};
constexpr const char* kShakeLabels[cinema::kShakeCount]{"Off", "Handheld", "Breath", "Walk",
                                                        "Impact"};
constexpr cinema::Anchor kAnchorPills[]{cinema::Anchor::Head, cinema::Anchor::Chest,
                                        cinema::Anchor::Pelvis, cinema::Anchor::Origin};
constexpr const char* kAnchorPillLabels[]{"Head", "Chest", "Pelvis", "Origin"};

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

template <class Send>
void cinema_slider(RailDesignState& d, const char* label, double published, float low,
                   float high, const char* fmt, float reset, Send&& send, float indent = 0.0f,
                   float label_w = 96.0f) {
    auto& n = d.number(label, published);
    float value = float(n.value);
    const auto e = f::SliderLine(label, &value, low, high, fmt, label_w, indent, f::Resets(reset));
    n.value = value;
    n.active = e.active;
    if (e.released && send(double(value)))
        n.pending_until = ImGui::GetTime() + 1;
}

bool anchor_pills(const char* id, cinema::Anchor current, cinema::Anchor& chosen,
                  bool disabled = false, float indent = 0.0f, float label_w = 90.0f) {
    k::BeginRow(30, indent > 0.0f ? 4.0f : 6.0f);
    if (indent > 0.0f)
        k::HGap(indent);
    k::Label("Anchor", label_w);
    bool pressed = false;
    const float pill_w = indent > 0.0f ? 56.0f : 62.0f;
    for (std::size_t i = 0; i < 4; ++i) {
        char label[48];
        std::snprintf(label, sizeof(label), "%s##%s-%zu", kAnchorPillLabels[i], id, i);
        if (k::Tab(label, current == kAnchorPills[i], pill_w, disabled)) {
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
    return d.send_pose(EditorAction::SetDofFocusTarget, double(c.focus_uid), {double(c.focus_anchor), std::clamp(std::round(c.focus_offset * 10.0) / 10.0, -cinema::kFocusOffsetLimit, cinema::kFocusOffsetLimit), std::clamp(std::round(c.focus_smoothing * 100.0) / 100.0, 0.0, cinema::kSmoothingMax)});
}
bool send_shake(RailDesignState& d, const cinema::Settings& c) {
    return d.send_pose(EditorAction::SetCameraShake, double(c.shake), {std::clamp(std::round(c.shake_intensity * 100.0) / 100.0, 0.0, cinema::kIntensityMax), std::clamp(std::round(c.shake_speed * 100.0) / 100.0, cinema::kSpeedMin, cinema::kSpeedMax), double(std::clamp(c.shake_seed, cinema::kSeedMin, cinema::kSeedMax))});
}

bool send_shake_key_add(RailDesignState& d, double time, double intensity, double speed) {
    return d.send_pose(EditorAction::SetCameraShake, double(cinema::kShakeKeyOpAdd), {std::clamp(std::round(time * 100.0) / 100.0, 0.0, cinema::kShakeKeyTimeMax), std::clamp(std::round(intensity * 100.0) / 100.0, 0.0, cinema::kIntensityMax), std::clamp(std::round(speed * 100.0) / 100.0, cinema::kSpeedMin, cinema::kSpeedMax)});
}
bool send_shake_key_delete(RailDesignState& d, std::uint32_t index) {
    return d.send_pose(EditorAction::SetCameraShake, double(cinema::kShakeKeyOpDelete), {double(index)});
}
bool send_shake_key_clear(RailDesignState& d) {
    CameraPose p{};
    return d.send(EditorAction::SetCameraShake, double(cinema::kShakeKeyOpClear), &p);
}

void draw_wave2_camera_tools(RailDesignState& d, const EditorSnapshot& snap, bool locked);

void draw_camera_guides(RailDesignState& d, const EditorSnapshot& /*snap*/, bool locked) {
    auto guide = cinema::decode_framing_flags(editor_framing_grid_flags());
    if (guide.active()) {
        d.guide_opacity = guide.opacity;
    } else {
        guide = cinema::FramingGuide{0, 0, d.guide_opacity};
    }
    auto send_guide = [&](const cinema::FramingGuide& g) {
        return d.send_pose(EditorAction::SetFramingGuide, 0,
                           {double(g.aspect), double(std::min(g.opacity, 100u)),
                            double(g.guides & cinema::kGuideBits),
                            double(std::min(g.social_safe, cinema::kSocialPresetCount - 1))});
    };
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
    k::VGap(12);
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
    k::VGap(12);
    k::Divider();
    k::VGap(12);
    {
        const auto w2p_ptr = editor_wave2_post_fx();
        wave2::PostFxExt w2p = w2p_ptr ? *w2p_ptr : wave2::PostFxExt{};
        auto send_w2p = [&](int op, double v0, double v1 = 0.0, double v2 = 0.0) {
            send_pose(d, EditorAction::SetWave2PostFx, double(op), double(op), v0, v1, v2);
        };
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
            int pcol = std::clamp(int(w2p.peaking_color), 0, 3);
            if (k::Segmented("##vf-col", &pcol, kPeakCols, 4, 0, locked))
                send_w2p(4, double(pcol));
            k::VGap(6);
            release_slider(d, "Focus dist###vf-fdist", w2p.focus_distance, 10.f, 2500.f, "%.0f u",
                           72, 0, f::Resets(320.f, locked), [&](double v) {
                               send_w2p(5, v, double(w2p.focus_band), double(w2p.peaking_strength));
                           });
            k::VGap(6);
            release_slider(d, "Focus band###vf-band", w2p.focus_band * 100.0, 2.f, 50.f, "%.0f %%",
                           72, 0, f::Resets(12.f, locked), [&](double v) {
                               send_w2p(5, double(w2p.focus_distance), v * 0.01,
                                        double(w2p.peaking_strength));
                           });
        }
        if (zebra) {
            k::VGap(6);
            release_slider(d, "Zebra clip###vf-zthresh", w2p.zebra_threshold * 100.0, 70.f, 100.f,
                           "%.0f %%", 72, 0, f::Resets(92.f, locked),
                           [&](double v) { send_w2p(6, v * 0.01); });
        }
    }
}

void draw_camera_look_at(RailDesignState& d, const EditorSnapshot& /*snap*/, bool locked) {
    cinema::Settings c{};
    editor_cinema_config(c);
    auto look = cinema_targets("Off", c.look_at_uid);
    const bool look_active = look.index > 0;
    int look_index = look.index;
    const float look_pick_w = std::ceil(k::TextWidth("Pick") + 18.0f);
    k::BeginRow(30, 8);
    k::Label("Look-At target", 90);
    if (k::Dropdown("##cam-look-at", &look_index, look.items.data(), int(look.items.size()),
                    -(look_pick_w + 8.0f), locked)) {
        auto next = c;
        next.look_at_uid = look.uids[std::size_t(look_index)];
        send_look_at(d, next);
    }
    if (k::Button("Pick##pick-look-at", look_pick_w, k::Btn::Quiet, locked)) {
        d.sandbox.viewport_pick.begin(PickIntent::CinemaLookAt,
                                      kPickReplayHeroes | kPickStageCharacters | kPickStageProps,
                                      0u, 0u);
    }
    k::ItemTooltip("Click any hero or object directly in the 3D viewport.");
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
}

void draw_camera_shake(RailDesignState& d, const EditorSnapshot& snap, bool locked) {
    cinema::Settings c{};
    editor_cinema_config(c);
    const auto ps = editor_phys_shake_config();
    const bool ps_active = (ps.sequence > 0u) ? ps.enabled : (c.shake != cinema::Shake::Off);
    const bool shake_any = ps_active || c.shake != cinema::Shake::Off;
    const unsigned shake_preset_idx =
        !shake_any ? 0u : (c.shake != cinema::Shake::Off ? unsigned(c.shake) : 1u);
    k::Label("Camera shake");
    k::VGap(8);
    auto send_ps_params = [&](double amount, double weight_kg, double momentum, double steps,
                              double sway, double hands, double breathing) {
        return d.send_pose(
            EditorAction::SetPhysicalShake, double(phys_shake_wire::kOpSetParams),
            {std::clamp(amount, 0.0, 3.0), std::clamp(weight_kg, 0.2, 25.0),
             std::clamp(momentum, 0.0, 2.0), std::clamp(steps, 0.0, 3.0),
             std::clamp(sway, 0.0, 3.0), std::clamp(hands, 0.0, 3.0),
             std::clamp(breathing, 0.0, 3.0)});
    };
    auto send_ps_flags = [&](bool enabled, bool match_fov, double roll, std::uint32_t apply_mask,
                             std::uint32_t seed) {
        return d.send_pose(EditorAction::SetPhysicalShake, double(phys_shake_wire::kOpSetFlags),
                           {enabled ? 1.0 : 0.0, match_fov ? 1.0 : 0.0,
                            std::clamp(roll, 0.0, 3.0), double(apply_mask),
                            double(std::clamp(seed, 1u, 9999u))});
    };
    {
        int shake_seg = int(std::min<std::uint32_t>(shake_preset_idx, cinema::kShakeCount - 1u));
        if (k::Segmented("##cam-shake", &shake_seg, kShakeLabels, int(cinema::kShakeCount), 0,
                         locked) &&
            !d.measuring) {
            d.send_pose(EditorAction::SetPhysicalShake, double(phys_shake_wire::kOpApplyRecipe),
                        {double(shake_seg)});
        }
    }
    if (shake_any) {
        f::Greyed off(locked);
        k::VGap(10);
        cinema_slider(
            d, "Amount###cam-ps-amount", ps.amount * 100.0, 0.f, 300.f, "%.0f%%", 100.f,
            [&](double v) {
                return send_ps_params(v * 0.01, ps.weight_kg, ps.momentum, ps.steps, ps.sway,
                                      ps.hands, ps.breathing);
            },
            0.0f, 84.0f);
        k::VGap(8);
        cinema_slider(
            d, "Weight###cam-ps-weight", ps.weight_kg, 0.5f, 15.0f, "%.1f kg", 2.5f,
            [&](double v) {
                return send_ps_params(ps.amount, v, ps.momentum, ps.steps, ps.sway, ps.hands,
                                      ps.breathing);
            },
            0.0f, 84.0f);
        k::ItemTooltip("Heavier camera rigs swing slower with deeper inertia.");
        k::VGap(8);
        cinema_slider(
            d, "Momentum###cam-ps-momentum", ps.momentum * 100.0, 0.f, 100.f, "%.0f%%", 25.f,
            [&](double v) {
                return send_ps_params(ps.amount, ps.weight_kg, v * 0.01, ps.steps, ps.sway,
                                      ps.hands, ps.breathing);
            },
            0.0f, 84.0f);
        k::ItemTooltip("How strongly camera movement and turns feed back into the rig.");
        k::VGap(8);
        cinema_slider(
            d, "Step bob###cam-ps-steps", ps.steps * 100.0, 0.f, 200.f, "%.0f%%", 0.f,
            [&](double v) {
                return send_ps_params(ps.amount, ps.weight_kg, ps.momentum, v * 0.01, ps.sway,
                                      ps.hands, ps.breathing);
            },
            0.0f, 84.0f);
        k::ItemTooltip("Adds subtle operator footstep bobbing while moving.");
        k::VGap(10);
        bool match_fov = ps.match_fov;
        k::BeginRow(18, 8);
        if (k::Checkbox("Match FOV##cam-ps-fov", &match_fov, locked))
            send_ps_flags(ps.enabled || shake_any, match_fov, ps.roll, ps.apply_mask, ps.seed);
        k::InfoIcon("Reduces shake when zoomed in so telephoto lenses stay watchable.");
        k::EndRow();
        k::VGap(10);
        k::Disclosure("Fine-tune##cam-ps-comp", &d.shake_components_open);
        if (d.shake_components_open) {
            k::VGap(8);
            cinema_slider(
                d, "Sway###cam-ps-sway", ps.sway * 100.0, 0.f, 200.f, "%.0f%%", 60.f,
                [&](double v) {
                    return send_ps_params(ps.amount, ps.weight_kg, ps.momentum, ps.steps, v * 0.01,
                                          ps.hands, ps.breathing);
                },
                10.0f, 78.0f);
            k::VGap(6);
            cinema_slider(
                d, "Hands###cam-ps-hands", ps.hands * 100.0, 0.f, 200.f, "%.0f%%", 50.f,
                [&](double v) {
                    return send_ps_params(ps.amount, ps.weight_kg, ps.momentum, ps.steps, ps.sway,
                                          v * 0.01, ps.breathing);
                },
                10.0f, 78.0f);
            k::VGap(6);
            cinema_slider(
                d, "Breathing###cam-ps-breath", ps.breathing * 100.0, 0.f, 200.f, "%.0f%%", 35.f,
                [&](double v) {
                    return send_ps_params(ps.amount, ps.weight_kg, ps.momentum, ps.steps, ps.sway,
                                          ps.hands, v * 0.01);
                },
                10.0f, 78.0f);
            k::VGap(6);
            cinema_slider(
                d, "Roll###cam-ps-roll", ps.roll * 100.0, 0.f, 200.f, "%.0f%%", 35.f,
                [&](double v) {
                    return send_ps_flags(ps.enabled || shake_any, ps.match_fov, v * 0.01,
                                         ps.apply_mask, ps.seed);
                },
                10.0f, 78.0f);
            k::VGap(6);
            cinema_slider(
                d, "Seed###cam-ps-seed", double(ps.seed), 1.f, 9999.f, "%.0f", 1.f,
                [&](double v) {
                    const auto next_seed =
                        std::uint32_t(std::clamp(std::lround(v), 1L, 9999L));
                    return send_ps_flags(ps.enabled || shake_any, ps.match_fov, ps.roll,
                                         ps.apply_mask, next_seed);
                },
                10.0f, 78.0f);
        }
    }
    k::VGap(12);
    k::Divider();
    {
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
        k::VGap(12);
        k::BeginRow(20, 8);
        k::Label("Knock here", 84);
        char knock_hdr[48];
        if (ps.knock_count > 0u)
            std::snprintf(knock_hdr, sizeof(knock_hdr), "%u %s", ps.knock_count,
                          ps.knock_count == 1u ? "knock" : "knocks");
        else
            std::snprintf(knock_hdr, sizeof(knock_hdr), "None");
        const float clr_w = ps.knock_count > 0u ? (std::ceil(k::TextWidth("Clear")) + 16.0f) : 0.0f;
        const float hdr_w = std::ceil(k::TextWidth(knock_hdr, k::Role::Small));
        k::Spring(hdr_w + (clr_w > 0.0f ? clr_w + 8.0f : 0.0f));
        k::Text(knock_hdr, t::text_dim, k::Role::Small, 20, hdr_w, k::Align::Right);
        if (ps.knock_count > 0u) {
            if (k::Button("Clear##cam-ps-knock-clear", clr_w, k::Btn::Quiet, locked) &&
                !d.measuring)
                d.send_pose(EditorAction::SetPhysicalShake,
                            double(phys_shake_wire::kOpClearKnocks), {});
        }
        k::EndRow();
        k::VGap(6);
        static const char* const kKnockLabels[3]{"Rattle", "Push", "Jolt"};
        d.shake_knock_kind = std::clamp(d.shake_knock_kind, 0, 2);
        k::Segmented("##cam-ps-knock-kind", &d.shake_knock_kind, kKnockLabels, 3, 0, locked);
        k::VGap(6);
        const bool can_knock = !locked && ps.knock_count < phys_shake_wire::kMaxKnocks;
        char add_lbl[64];
        std::snprintf(add_lbl, sizeof(add_lbl), "+ Add %s at %.2f s###cam-ps-knock-add",
                      kKnockLabels[d.shake_knock_kind], shot_t);
        if (k::Button(add_lbl, 0, k::Btn::Secondary, !can_knock) && !d.measuring) {
            d.send_pose(EditorAction::SetPhysicalShake, double(phys_shake_wire::kOpAddKnock),
                        {shot_t, double(d.shake_knock_kind), 1.0, 0.45, double(ps.seed)});
        }
        k::ItemTooltip("Adds a camera impact impulse at the current playhead.");
        for (std::uint32_t i = 0; i < ps.knock_count && i < phys_shake_wire::kMaxKnocks; ++i) {
            const auto& kn = ps.knocks[i];
            const unsigned ki = std::min<unsigned>(unsigned(kn.kind), 2u);
            k::VGap(4);
            k::BeginRow(26, 6);
            char row_txt[72];
            std::snprintf(row_txt, sizeof(row_txt), "%.2f s \xC2\xB7 %s \xC2\xB7 %.0f%%", kn.time,
                          kKnockLabels[ki], kn.strength * 100.0);
            const bool near_playhead = std::abs(kn.time - shot_t) <= 0.05;
            k::Text(row_txt, near_playhead ? t::text_primary : t::text_muted, k::Role::Small, 26,
                    std::max(60.0f, k::Avail() - 32.0f));
            char del_id[40];
            std::snprintf(del_id, sizeof(del_id), "\xC3\x97##cam-ps-knock-del-%u", i);
            k::Spring(26.0f);
            if (k::Button(del_id, 26.0f, k::Btn::Secondary, locked) && !d.measuring)
                d.send_pose(EditorAction::SetPhysicalShake,
                            double(phys_shake_wire::kOpDeleteKnock), {double(i)});
            k::ItemTooltip("Delete this knock.");
            k::EndRow();
        }
        if (c.shake != cinema::Shake::Off && c.shake_key_count > 0u) {
            k::VGap(8);
            k::BeginRow(20, 6);
            k::Label("Shake keys", 84);
            const float clr_k_w = std::ceil(k::TextWidth("Clear")) + 16.0f;
            k::Spring(clr_k_w);
            if (k::Button("Clear##cam-shake-key-clear", clr_k_w, k::Btn::Quiet, locked) &&
                !d.measuring)
                send_shake_key_clear(d);
            k::EndRow();
            for (std::uint32_t i = 0; i < c.shake_key_count && i < cinema::kMaxShakeKeys; ++i) {
                const auto& sk = c.shake_keys[i];
                k::VGap(4);
                k::BeginRow(24, 6);
                char row_txt[72];
                std::snprintf(row_txt, sizeof(row_txt), "%.2f s \xC2\xB7 %.0f%% \xC2\xB7 %.2fx",
                              sk.time, sk.intensity * 100.0, sk.speed);
                k::Text(row_txt, t::text_muted, k::Role::Small, 24,
                        std::max(60.0f, k::Avail() - 32.0f));
                char del_id[36];
                std::snprintf(del_id, sizeof(del_id), "x##cam-shake-key-del-%u", i);
                k::Spring(24.0f);
                if (k::Button(del_id, 24.0f, k::Btn::Quiet, locked) && !d.measuring)
                    send_shake_key_delete(d, i);
                k::EndRow();
            }
        }
    }
}

void draw_camera_rig(RailDesignState& d, const EditorSnapshot& snap, bool locked) {
    static constexpr const char* kRigLabels[5] = {"Off", "Rail", "Crane", "Orbit", "Tripod"};
    static constexpr const char* kEaseLabels[4] = {"Linear", "Ease in-out", "Ease in", "Ease out"};
    char badge[40]{};
    if (d.camera_rig_type > 0 && d.camera_rig_type < 5)
        std::snprintf(badge, sizeof(badge), "%s \xC2\xB7 %.1f s", kRigLabels[d.camera_rig_type],
                      d.camera_rig_duration);
    else
        std::snprintf(badge, sizeof(badge), "Off");
    k::BeginRow(20, 8);
    k::Label("Auto path", 84);
    const float bw = std::ceil(k::TextWidth(badge, k::Role::Small));
    k::Spring(bw);
    k::Text(badge, t::text_dim, k::Role::Small, 20, bw, k::Align::Right);
    k::EndRow();
    k::VGap(8);
    d.camera_rig_type = std::clamp(d.camera_rig_type, 0, 4);
    k::Segmented("##cam-rig", &d.camera_rig_type, kRigLabels, 5, 0, locked);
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
    auto rig_field = [&](const char* lbl, const char* id, double& slot, double step, double def,
                         float fw, double snap, double lo, double hi) {
        auto& n = d.number(id, slot);
        k::Label(lbl, kRigLabelW);
        const auto e = f::DragField(id, &n.value, step, def, fw, locked, snap);
        n.active = e.active;
        if (e.released && !d.measuring)
            slot = std::clamp(n.value, lo, hi);
    };
    k::BeginRow(30, kRigGap);
    rig_field("Duration", "##cam-rig-dur", d.camera_rig_duration, 0.1, 4.0, left_field_w, 0.1, 0.25, 120.0);
    rig_field(span_label, "##cam-rig-rad", d.camera_rig_radius, 5.0, 220.0, 0.0f, 1.0, 10.0, 5000.0);
    k::EndRow();
    k::VGap(8);
    k::BeginRow(30, kRigGap);
    rig_field("Sweep", "##cam-rig-sweep", d.camera_rig_sweep, 5.0, 360.0, left_field_w, 1.0, -720.0, 720.0);
    rig_field("Lift Z", "##cam-rig-lift", d.camera_rig_lift, 4.0, 0.0, 0.0f, 1.0, -2000.0, 2000.0);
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
        d.send_pose(EditorAction::ApplyCameraRig, 0.0, {double(d.camera_rig_type), double(d.camera_rig_ease), d.camera_rig_duration, d.camera_rig_radius, d.camera_rig_sweep, d.camera_rig_lift, double(d.camera_rig_samples)});
    }
    k::ItemTooltip("Compile this path into standard camera keyframes around the current view or "
                   "Look-At target.");
    k::EndRow();
}

void draw_wave2_camera_tools(RailDesignState& d, const EditorSnapshot& /*snap*/, bool locked) {
    const auto w2c_ptr = editor_wave2_camera();
    const wave2::CameraExt w2c = w2c_ptr ? *w2c_ptr : wave2::CameraExt{};
    auto send_w2c = [&](int op, double v0, double v1 = 0.0, double v2 = 0.0, double v3 = 0.0) {
        send_pose(d, EditorAction::SetWave2Camera, double(op), double(op), v0, v1, v2, v3);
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
    disclosure_badge("Camera guard & clip##cam-guard-disc", &d.cam_guard_open, g_badge);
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
            release_slider(d, "Wall cushion###cam-cushion", w2c.collision_cushion, 4.f, 96.f, "%.0f u",
                           82, 0, f::Resets(18.f, locked),
                           [&](double v) { send_w2c(1, v, double(w2c.floor_clearance)); });
            k::VGap(6);
            release_slider(d, "Floor clear###cam-floor", w2c.floor_clearance, 4.f, 64.f, "%.0f u",
                           82, 0, f::Resets(12.f, locked),
                           [&](double v) { send_w2c(1, double(w2c.collision_cushion), v); });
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
            release_slider(d, "Near clip###cam-near", w2c.near_clip, 1.f, 128.f, "%.1f u", 82, 0,
                           f::Resets(4.f, locked),
                           [&](double v) { send_w2c(3, v, double(w2c.far_clip)); });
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
    disclosure_badge("Modifier stack##cam-mods-disc", &d.cam_mods_open, m_badge);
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
                release_slider(d, sid, double(wgt) * 100.0, 0.f, 100.f, "%.0f %%", 64, 0,
                               f::Resets(100.f, locked),
                               [&](double v) { send_w2c(6, double(kModKinds[mi]), 1.0, v * 0.01); });
            }
        }
    }

    const auto cut_att = editor_wave2_cut_attach();
    const bool has_att = cut_att && cut_att->attach_mask != 0;
    k::VGap(10);
    disclosure_badge("Cut attach camera##cam-cut-att-disc", &d.cam_cut_attach_open,
                     has_att ? "Bound" : "Off");
    if (d.cam_cut_attach_open) {
        static constexpr const char* kRoles[5]{"Off", "Selected hero", "Victim", "Killer",
                                               "Hero slot"};
        static constexpr const char* kPts[3]{"Eyes", "Weapon", "Bone"};
        auto send_cut_att = [&] {
            send_pose(d, EditorAction::SetCutAttach, 0.0, double(d.cut_attach_role),
                      double(d.cut_attach_point), d.cut_attach_lock ? 1.0 : 0.0);
        };
        k::VGap(8);
        k::BeginRow(30, 10);
        k::Label("Role", 64);
        if (k::Dropdown("##cut-att-role", &d.cut_attach_role, kRoles, 5, 0, locked))
            send_cut_att();
        k::EndRow();
        if (d.cut_attach_role > 0) {
            k::VGap(8);
            k::BeginRow(30, 10);
            k::Label("Point", 64);
            if (k::Dropdown("##cut-att-pt", &d.cut_attach_point, kPts, 3, 0, locked))
                send_cut_att();
            k::EndRow();
            k::VGap(6);
            k::BeginRow(18, 8);
            if (k::Checkbox("Lock vertical aim##cut-att-lock", &d.cut_attach_lock, locked))
                send_cut_att();
            k::ItemTooltip("Evaluates this role-bound attach camera in world space before blended multi-cam cuts.");
            k::EndRow();
        }
    }
}

void draw_focus_target(RailDesignState& d, const char* id_suffix = "", float indent = 0.0f,
                       float label_w = 90.0f) {
    cinema::Settings c{};
    editor_cinema_config(c);
    k::VGap(indent > 0.0f ? 8.0f : 10.0f);
    auto list = cinema_targets("Manual", c.focus_uid);
    int index = list.index;
    const float dof_pick_w = std::ceil(k::TextWidth("Pick") + 18.0f);
    char combo_id[48], pick_id[48], anchor_id[48], off_id[64], sm_id[64];
    std::snprintf(combo_id, sizeof(combo_id), "##dof-focus-target%s", id_suffix);
    std::snprintf(pick_id, sizeof(pick_id), "Pick##pick-dof-focus%s", id_suffix);
    std::snprintf(anchor_id, sizeof(anchor_id), "focus-anchor%s", id_suffix);
    std::snprintf(off_id, sizeof(off_id), "Focus offset###dof-focus-offset%s", id_suffix);
    std::snprintf(sm_id, sizeof(sm_id), "Pull smoothing###dof-focus-smoothing%s", id_suffix);
    k::BeginRow(30, 8);
    if (indent > 0.0f)
        k::HGap(indent);
    k::Label("Focus target", label_w);
    if (k::Dropdown(combo_id, &index, list.items.data(), int(list.items.size()),
                    -(dof_pick_w + 8.0f))) {
        auto next = c;
        next.focus_uid = list.uids[std::size_t(index)];
        send_focus(d, next);
    }
    if (k::Button(pick_id, dof_pick_w, k::Btn::Quiet)) {
        d.sandbox.viewport_pick.begin(PickIntent::DofFocusTarget,
                                      kPickReplayHeroes | kPickStageCharacters | kPickStageProps |
                                          kPickWorldSurfaceDepth,
                                      0u, 0u);
    }
    k::ItemTooltip("Click any hero, object, or world surface in the 3D viewport to focus on it.");
    k::EndRow();
    if (list.index <= 0)
        return;
    k::VGap(indent > 0.0f ? 8.0f : 10.0f);
    cinema::Anchor anchor = c.focus_anchor;
    if (anchor_pills(anchor_id, c.focus_anchor, anchor, false, indent, label_w)) {
        auto next = c;
        next.focus_anchor = anchor;
        send_focus(d, next);
    }
    k::VGap(indent > 0.0f ? 8.0f : 10.0f);
    cinema_slider(
        d, off_id, c.focus_offset, -float(cinema::kFocusOffsetLimit),
        float(cinema::kFocusOffsetLimit), "%+.0f in", 0.0f,
        [&](double v) {
            auto next = c;
            next.focus_offset = v;
            return send_focus(d, next);
        },
        indent, indent > 0.0f ? label_w : 96.0f);
    k::VGap(indent > 0.0f ? 8.0f : 10.0f);
    cinema_slider(
        d, sm_id, c.focus_smoothing, 0.0f, 2.0f, "%.2f s", 0.0f,
        [&](double v) {
            auto next = c;
            next.focus_smoothing = std::clamp(v, 0.0, cinema::kSmoothingMax);
            return send_focus(d, next);
        },
        indent, indent > 0.0f ? label_w : 96.0f);
}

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

constexpr float kPostFxIndent = 14.0f, kPostFxLabel = 92.0f, kPostFxGap = 8.0f;

std::string optical_dof_summary() {
    ::optical_dof::Settings odof{};
    post_fx_runtime::panel_optical_dof(odof);
    if (!odof.enabled())
        return "Off";
    ::optical_dof::KeyframeTrack keys{};
    post_fx_runtime::panel_optical_dof_keyframes(keys);
    cinema::Settings c{};
    const bool tracking = odof.rack_link() && editor_cinema_config(c) && c.focus_enabled();
    char buf[64];
    if (tracking && keys.count > 0)
        std::snprintf(buf, sizeof(buf), "f/%.1f \xC2\xB7 Track \xC2\xB7 %uk", odof.aperture_fstop,
                      unsigned(keys.count));
    else if (tracking)
        std::snprintf(buf, sizeof(buf), "f/%.1f \xC2\xB7 Track", odof.aperture_fstop);
    else if (keys.count > 0)
        std::snprintf(buf, sizeof(buf), "f/%.1f \xC2\xB7 %u %s", odof.aperture_fstop,
                      unsigned(keys.count), keys.count == 1 ? "key" : "keys");
    else
        std::snprintf(buf, sizeof(buf), "f/%.1f", odof.aperture_fstop);
    return std::string(buf);
}

std::string color_film_summary(const post_fx::Settings& p) {
    std::string out;
    auto add = [&](bool on, const char* name) {
        if (!on)
            return;
        if (!out.empty())
            out += " \xC2\xB7 ";
        out += name;
    };
    const auto w2p_ptr = editor_wave2_post_fx();
    if (w2p_ptr && w2p_ptr->pre_tonemap_post_fx()) {
        static const char* const kOdt[4]{"HDR", "AgX", "ACES", "HDR LUT"};
        add(true, kOdt[(std::min)(w2p_ptr->odt_mode(), 3u)]);
    }
    add(p.on(post_fx::kToggleLut), "LUT");
    add(p.on(post_fx::kToggleHalation), "Halation");
    add(w2p_ptr && w2p_ptr->god_rays(), "God rays");
    const auto sc = editor_wave2_shader_curves();
    add(sc && sc->count > 0, "Curves");
    return out.empty() ? std::string("Off") : out;
}

std::string lens_grain_summary(const post_fx::Settings& p, const post_fx::OpticsSettings& opt) {
    std::string out;
    auto add = [&](bool on, const char* name) {
        if (!on)
            return;
        if (!out.empty())
            out += " \xC2\xB7 ";
        out += name;
    };
    add(p.on(post_fx::kToggleFlare), "Flare");
    add(p.warp == post_fx::kWarpFisheye, "Fisheye");
    add(p.warp == post_fx::kWarpPanini, "Panini");
    add(p.warp == post_fx::kWarpEquisolid, "Equisolid");
    add(p.warp == post_fx::kWarpOff && opt.moustache(), "Moustache");
    add(opt.glass_edge(), "Edge optics");
    add(p.on(post_fx::kToggleGrain), "Grain");
    add(p.on(post_fx::kToggleVignette), "Vignette");
    return out.empty() ? std::string("Off") : out;
}

void draw_post_fx_optical_dof(RailDesignState& d, const EditorSnapshot& s, bool locked) {
    ::optical_dof::Settings odof{};
    post_fx_runtime::panel_optical_dof(odof);
    ::optical_dof::KeyframeTrack odof_keys{};
    post_fx_runtime::panel_optical_dof_keyframes(odof_keys);
    const bool off = locked || s.playing;
    double cur_t = 0.0;
    double max_seek_t = s.duration;
    bool can_seek_t = s.camera_count > 0;
    if (s.stage) {
        const auto aclock = scene_sandbox_runtime::anim_clock();
        const auto tl = editor_scene_anim_snapshot();
        if (aclock.running)
            cur_t = aclock.time;
        else if (tl)
            cur_t = double(tl->playhead);
        else
            cur_t = s.playhead;
        if (tl) {
            max_seek_t = double(tl->duration);
            can_seek_t = max_seek_t > 0.0;
        }
    } else {
        cur_t = s.playing ? s.phase : s.playhead;
    }
    if (!std::isfinite(cur_t) || cur_t < 0.0)
        cur_t = 0.0;
    const auto eval_odof = ::optical_dof::evaluate_at(odof, odof_keys, cur_t);
    const int on_key_idx = ::optical_dof::find_key_near(odof_keys, cur_t);
    const double active_key_t =
        (on_key_idx >= 0) ? double(odof_keys.keys[on_key_idx].time_s) : cur_t;
    int prev_key_idx = -1, next_key_idx = -1;
    for (std::uint32_t i = 0; i < odof_keys.count; ++i) {
        const double kt = double(odof_keys.keys[i].time_s);
        if (kt < cur_t - 0.045)
            prev_key_idx = int(i);
        if (next_key_idx < 0 && kt > cur_t + 0.045)
            next_key_idx = int(i);
    }
    auto send_odof_flags = [&](std::uint32_t flags, std::uint32_t blades, std::uint32_t quality) {
        send_pose(d, EditorAction::SetWave2PostFx, 8.0, 8.0, double(flags), double(blades),
                  double(quality));
    };
    auto send_odof_lens = [&](float fstop, float focal, float focus, float sensor) {
        send_pose(d, EditorAction::SetWave2PostFx, 9.0, 9.0, double(fstop), double(focal),
                  double(focus), double(sensor));
    };
    auto send_odof_shape = [&](float max_coc, float rot, float squeeze, float catseye) {
        send_pose(d, EditorAction::SetWave2PostFx, 10.0, 10.0, double(max_coc), double(rot),
                  double(squeeze), double(catseye));
    };
    auto send_odof_fill = [&](float boost, float thresh, float nb, float fb, float pp) {
        send_pose(d, EditorAction::SetWave2PostFx, 11.0, 11.0, double(boost), double(thresh),
                  double(nb), double(fb), double(pp));
    };
    auto send_odof_key = [&](double t_s, float focus, float fstop, float focal, float max_coc,
                             int ease = -1) {
        send_pose(d, EditorAction::SetWave2PostFx, 12.0, 12.0, t_s, double(focus), double(fstop),
                  double(focal), double(max_coc), double(ease));
    };
    auto send_odof_del_key = [&](double t_s) {
        send_pose(d, EditorAction::SetWave2PostFx, 13.0, 13.0, t_s);
    };
    auto send_odof_clear_keys = [&]() { send_pose(d, EditorAction::SetWave2PostFx, 14.0, 14.0); };
    auto send_odof_easing = [&](double t_s, int ease) {
        send_pose(d, EditorAction::SetWave2PostFx, 15.0, 15.0, t_s, double(ease));
    };
    auto jump_to_key = [&](double target_t) {
        if (!can_seek_t || !std::isfinite(target_t))
            return;
        const double clamped = std::clamp(target_t, 0.0, std::max(0.0, max_seek_t));
        if (s.stage)
            send_pose(d, EditorAction::SceneAnimTimeline, 0.0, 1.0, clamped);
        else
            d.send(EditorAction::SeekShot, clamped);
    };
    k::BeginRow(18, 8);
    bool odof_en = odof.enabled();
    if (k::Checkbox("Enable Optical DOF##odof-en", &odof_en, off)) {
        const std::uint32_t nf = odof_en ? (odof.flags | ::optical_dof::kFlagEnabled)
                                         : (odof.flags & ~::optical_dof::kFlagEnabled);
        send_odof_flags(nf, odof.blades, odof.quality);
    }
    k::ItemTooltip("Pre-tonemap 5-stage scene-linear Optical DOF with Pull-Push hole fill "
                   "and polygonal HDR bokeh. Automatically suppresses engine DOF while active.");
    k::EndRow();
    if (!odof_en)
        return;
    k::VGap(kPostFxGap);
    k::BeginRow(18, 8);
    k::HGap(kPostFxIndent);
    bool rack = odof.rack_link();
    if (k::Checkbox("Link Rack Focus##odof-rack", &rack, off)) {
        const std::uint32_t nf = rack ? (odof.flags | ::optical_dof::kFlagRackLink)
                                      : (odof.flags & ~::optical_dof::kFlagRackLink);
        send_odof_flags(nf, odof.blades, odof.quality);
    }
    k::ItemTooltip("Follow the selected Focus target (hero, Stage character, or prop) live in "
                   "Replay, Stage, and Play cinematic.");
    k::EndRow();
    cinema::Settings cine_cfg{};
    const bool tracking_target =
        rack && editor_cinema_config(cine_cfg) && cine_cfg.focus_enabled();
    if (rack) {
        f::Greyed target_dim(off);
        draw_focus_target(d, "-odof", kPostFxIndent, kPostFxLabel);
    }
    float displayed_focus = eval_odof.focus_distance;
    float live_track_dist = 0.0f;
    if (tracking_target && post_fx_runtime::live_rack_focus_distance(live_track_dist))
        displayed_focus = live_track_dist;

    // Inline 14x18 Kara keyframe diamond matching key_diamond() in Rig, Lights, Fog & Curves.
    auto draw_odof_diamond = [&](const char* id, const char* prop_label) {
        const float sc = k::Scale();
        const ImRect cell = k::Place(14.0f, 18.0f);
        ImGui::SetCursorScreenPos(cell.Min);
        const ImGuiID gid = ImGui::GetID(id);
        ImGui::ItemAdd(cell, gid);
        bool hovered = false, held = false;
        const bool disabled = off || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
        const bool pressed =
            !d.measuring && !disabled && ImGui::ButtonBehavior(cell, gid, &hovered, &held);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 c((cell.Min.x + cell.Max.x) * 0.5f, (cell.Min.y + cell.Max.y) * 0.5f);
        const float r = (hovered ? 6.5f : 6.0f) * sc;
        const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                            ImVec2(c.x - r, c.y)};
        const float alpha = disabled ? 0.45f : 1.0f;
        auto faded = [&](ImVec4 col) {
            col.w *= alpha;
            return t::U32(col);
        };
        if (on_key_idx >= 0) {
            dl->AddConvexPolyFilled(pts, 4, faded(t::key_gold));
        } else if (odof_keys.count > 0) {
            dl->AddConvexPolyFilled(pts, 4, faded(hovered ? t::text_primary : t::text_muted));
        } else {
            const ImVec2 inner[4]{ImVec2(c.x, c.y - r + sc), ImVec2(c.x + r - sc, c.y),
                                  ImVec2(c.x, c.y + r - sc), ImVec2(c.x - r + sc, c.y)};
            dl->AddPolyline(inner, 4, faded(hovered ? t::text_muted : t::text_dim),
                            ImDrawFlags_Closed, 1.2f * sc);
        }
        if (hovered) {
            if (!disabled)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            char tip[160];
            if (on_key_idx >= 0)
                std::snprintf(tip, sizeof(tip),
                              "%s keyed at %.2f s - click to remove\nRight-click for easing & keys",
                              prop_label, active_key_t);
            else if (odof_keys.count > 0)
                std::snprintf(tip, sizeof(tip),
                              "%s animated - click to key at %.2f s\nRight-click for easing & keys",
                              prop_label, cur_t);
            else
                std::snprintf(tip, sizeof(tip),
                              "Click to key %s at %.2f s (shows on timeline)", prop_label, cur_t);
            k::ShowTooltip(tip);
            if (!disabled && !d.measuring && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                ImGui::OpenPopup("##odof-key-ctx");
        }
        if (pressed) {
            if (on_key_idx >= 0)
                send_odof_del_key(active_key_t);
            else
                send_odof_key(cur_t, displayed_focus, eval_odof.aperture_fstop,
                              eval_odof.focal_length_mm, eval_odof.max_coc_px);
        }
    };

    if (k::BeginPopupMenu("##odof-key-ctx")) {
        char hdr[64];
        std::snprintf(hdr, sizeof(hdr), "Optical DOF \xC2\xB7 %.2f s", active_key_t);
        ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
        ImGui::TextUnformatted(hdr);
        ImGui::PopStyleColor();
        ImGui::Separator();
        if (odof_keys.count > 0) {
            int seg_idx = (on_key_idx >= 0) ? on_key_idx : 0;
            if (on_key_idx < 0) {
                for (std::uint32_t i = 0; i < odof_keys.count; ++i) {
                    if (double(odof_keys.keys[i].time_s) <= cur_t + 1e-4)
                        seg_idx = int(i);
                }
            }
            static const char* const kEaseItems[5]{"Smooth", "Linear", "Ease in", "Ease out",
                                                   "Hold"};
            const int cur_ease =
                int((std::min)(odof_keys.keys[seg_idx].easing, ::optical_dof::kEaseCount - 1u));
            for (int ei = 0; ei < 5; ++ei) {
                if (ImGui::MenuItem(kEaseItems[ei], nullptr, cur_ease == ei, !off))
                    send_odof_easing(double(odof_keys.keys[seg_idx].time_s), ei);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Previous key", nullptr, false,
                                !off && can_seek_t && prev_key_idx >= 0))
                jump_to_key(double(odof_keys.keys[prev_key_idx].time_s));
            if (ImGui::MenuItem("Next key", nullptr, false,
                                !off && can_seek_t && next_key_idx >= 0))
                jump_to_key(double(odof_keys.keys[next_key_idx].time_s));
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, t::danger);
            if (ImGui::MenuItem("Clear all DOF keys", nullptr, false, !off))
                send_odof_clear_keys();
            ImGui::PopStyleColor();
        } else {
            if (ImGui::MenuItem("Add keyframe here", nullptr, false, !off))
                send_odof_key(cur_t, displayed_focus, eval_odof.aperture_fstop,
                              eval_odof.focal_length_mm, eval_odof.max_coc_px);
        }
        k::EndPopupMenu();
    }

    k::VGap(kPostFxGap);
    k::BeginColumns(6, (std::max)(40.0f, k::Avail() - 20.0f));
    release_slider(d, "Aperture###odof-fstop", eval_odof.aperture_fstop, 1.2f, 22.f, "f/%.1f",
                   kPostFxLabel, kPostFxIndent, f::Resets(2.8f, off), [&](double v) {
                       if (odof_keys.count > 0)
                           send_odof_key(active_key_t, eval_odof.focus_distance, float(v),
                                         eval_odof.focal_length_mm, eval_odof.max_coc_px);
                       else
                           send_odof_lens(float(v), odof.focal_length_mm, odof.focus_distance,
                                          odof.sensor_width_mm);
                   });
    k::NextColumn();
    draw_odof_diamond("##odof-key-fstop", "Aperture");
    k::EndColumns();
    k::VGap(kPostFxGap);
    k::BeginColumns(6, (std::max)(40.0f, k::Avail() - 20.0f));
    release_slider(d, "Focal length###odof-focal", eval_odof.focal_length_mm, 14.f, 200.f,
                   "%.0f mm", kPostFxLabel, kPostFxIndent, f::Resets(50.f, off), [&](double v) {
                       if (odof_keys.count > 0)
                           send_odof_key(active_key_t, eval_odof.focus_distance,
                                         eval_odof.aperture_fstop, float(v), eval_odof.max_coc_px);
                       else
                           send_odof_lens(odof.aperture_fstop, float(v), odof.focus_distance,
                                          odof.sensor_width_mm);
                   });
    k::NextColumn();
    draw_odof_diamond("##odof-key-focal", "Focal length");
    k::EndColumns();
    k::VGap(kPostFxGap);
    k::BeginColumns(6, (std::max)(40.0f, k::Avail() - 20.0f));
    f::SliderOpts focus_opts = f::Resets(320.f, f::Map::Log1p);
    focus_opts.disabled = off || tracking_target;
    release_slider(d, "Focus dist###odof-focus", displayed_focus, 10.f, 5000.f,
                   tracking_target ? "%.0f in (track)" : "%.0f in", kPostFxLabel, kPostFxIndent,
                   focus_opts, [&](double v) {
                       if (odof_keys.count > 0)
                           send_odof_key(active_key_t, float(v), eval_odof.aperture_fstop,
                                         eval_odof.focal_length_mm, eval_odof.max_coc_px);
                       else
                           send_odof_lens(odof.aperture_fstop, odof.focal_length_mm, float(v),
                                          odof.sensor_width_mm);
                   });
    if (tracking_target)
        k::ItemTooltip("Driven live by Focus target. Set Focus target to Manual or uncheck Link "
                       "Rack Focus to drag manually.");
    k::NextColumn();
    draw_odof_diamond("##odof-key-focus", "Focus dist");
    k::EndColumns();
    k::VGap(kPostFxGap);
    k::BeginColumns(6, (std::max)(40.0f, k::Avail() - 20.0f));
    release_slider(d, "Max blur###odof-coc", eval_odof.max_coc_px, 2.f, 64.f, "%.0f px",
                   kPostFxLabel, kPostFxIndent, f::Resets(24.f, off), [&](double v) {
                       if (odof_keys.count > 0)
                           send_odof_key(active_key_t, eval_odof.focus_distance,
                                         eval_odof.aperture_fstop, eval_odof.focal_length_mm,
                                         float(v));
                       else
                           send_odof_shape(float(v), odof.blade_rotation, odof.anamorphic_squeeze,
                                           odof.catseye_strength);
                   });
    k::NextColumn();
    draw_odof_diamond("##odof-key-coc", "Max blur");
    k::EndColumns();
    k::VGap(kPostFxGap);
    const char* blade_items[]{"Circle", "5 Blades", "6 Blades", "7 Blades", "8 Blades", "9 Blades"};
    int b_idx = (odof.blades == 0) ? 0 : std::clamp(int(odof.blades) - 4, 1, 5);
    if (row_dropdown("Iris blades", "##odof-blades", &b_idx, blade_items, 6, off, kPostFxIndent,
                     kPostFxLabel)) {
        const std::uint32_t nb = (b_idx == 0) ? 0u : std::uint32_t(b_idx + 4);
        send_odof_flags(odof.flags, nb, odof.quality);
    }
    k::VGap(kPostFxGap);
    release_slider(d, "Anamorphic###odof-anam", odof.anamorphic_squeeze, 0.5f, 2.0f, "%.2fx",
                   kPostFxLabel, kPostFxIndent, f::Resets(1.0f, off), [&](double v) {
                       send_odof_shape(odof.max_coc_px, odof.blade_rotation, float(v),
                                       odof.catseye_strength);
                   });
    k::VGap(kPostFxGap);
    release_slider(d, "Cat's-eye###odof-cats", odof.catseye_strength, 0.f, 1.f, "%.2f",
                   kPostFxLabel, kPostFxIndent, f::Resets(0.35f, off), [&](double v) {
                       send_odof_shape(odof.max_coc_px, odof.blade_rotation,
                                       odof.anamorphic_squeeze, float(v));
                   });
    k::VGap(kPostFxGap);
    release_slider(d, "Bokeh boost###odof-boost", odof.bokeh_highlight_boost, 0.f, 4.f, "%.2f",
                   kPostFxLabel, kPostFxIndent, f::Resets(1.0f, off), [&](double v) {
                       send_odof_fill(float(v), odof.bokeh_threshold, odof.near_bias, odof.far_bias,
                                      odof.pull_push_strength);
                   });
    k::VGap(kPostFxGap);
    release_slider(d, "Hole fill###odof-pp", odof.pull_push_strength, 0.f, 1.f, "%.2f",
                   kPostFxLabel, kPostFxIndent, f::Resets(0.85f, off), [&](double v) {
                       send_odof_fill(odof.bokeh_highlight_boost, odof.bokeh_threshold,
                                      odof.near_bias, odof.far_bias, float(v));
                   });
    k::VGap(kPostFxGap);
    const char* qual_items[]{"Draft", "Balanced", "Cinema"};
    int q_idx = int((std::min)(odof.quality, 2u));
    if (row_dropdown("Quality", "##odof-qual", &q_idx, qual_items, 3, off, kPostFxIndent,
                     kPostFxLabel)) {
        send_odof_flags(odof.flags, odof.blades, std::uint32_t(std::clamp(q_idx, 0, 2)));
    }
}

void draw_post_fx_color_film(RailDesignState& d, const EditorSnapshot& s, bool locked) {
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
        if (changed)
            d.send_pose(EditorAction::SetPostFxToggle, double(index), {value ? 1.0 : 0.0});
        return on;
    };
    auto slider = [&](const char* label, unsigned param, const char* fmt, const char* tip) {
        k::VGap(kPostFxGap);
        auto& n = d.number(label, p.values[param]);
        float value = float(n.value);
        const post_fx::Range r = post_fx::kRanges[param];
        const auto e = f::SliderLine(label, &value, r.low, r.high, fmt, kPostFxLabel, kPostFxIndent,
                                     f::Resets(post_fx::kDefaults[param]));
        if (tip)
            k::ItemTooltip(tip);
        n.value = value;
        n.active = e.active;
        if (e.released) {
            if (d.send_pose(EditorAction::SetPostFxScalar, double(param),
                            {std::clamp(double(value), double(r.low), double(r.high))}))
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
        k::BeginRow(34, 8);
        k::HGap(kPostFxIndent);
        if (k::Dropdown("##pfx-lut-preset", &preset, items, int(post_fx::kPresetSlots),
                        (std::max)(80.0f, k::Avail() - browse_w - 8))) {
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
    {
        const auto w2p_ptr = editor_wave2_post_fx();
        const wave2::PostFxExt w2p = w2p_ptr ? *w2p_ptr : wave2::PostFxExt{};
        auto send_w2p = [&](int op, double v0, double v1 = 0.0, double v2 = 0.0, double v3 = 0.0) {
            send_pose(d, EditorAction::SetWave2PostFx, double(op), double(op), v0, v1, v2, v3);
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
            release_slider(d, "Intensity###pfx-gr-int", w2p.god_rays_intensity, 0.f, 2.f, "%.2f",
                           kPostFxLabel, kPostFxIndent, f::Resets(0.55f, locked), [&](double v) {
                               send_w2p(1, v, double(w2p.god_rays_decay), double(w2p.god_rays_tint));
                           });
            k::VGap(kPostFxGap);
            release_slider(d, "Decay###pfx-gr-dec", w2p.god_rays_decay, 0.70f, 0.99f, "%.2f",
                           kPostFxLabel, kPostFxIndent, f::Resets(0.94f, locked), [&](double v) {
                               send_w2p(1, double(w2p.god_rays_intensity), v, double(w2p.god_rays_tint));
                           });
            k::VGap(kPostFxGap);
            release_slider(d, "Warmth###pfx-gr-tint", w2p.god_rays_tint, 0.f, 1.f, "%.2f",
                           kPostFxLabel, kPostFxIndent, f::Resets(0.35f, locked), [&](double v) {
                               send_w2p(1, double(w2p.god_rays_intensity), double(w2p.god_rays_decay), v);
                           });
        }
        k::VGap(kPostFxGap);
        k::BeginRow(18, 8);
        bool pre_tm = w2p.pre_tonemap_post_fx();
        if (k::Checkbox("Pre-tonemap HDR Post-FX##pfx-pre-tm", &pre_tm, locked))
            send_w2p(7, pre_tm ? 1.0 : 0.0, double(w2p.odt_mode()), double(w2p.lut_shaper()));
        k::ItemTooltip("Run bloom, flare, halation, vignette, and display ODT directly in "
                       "scene-linear HDR before Deadlock's tonemapper.");
        k::EndRow();
        if (pre_tm) {
            k::VGap(kPostFxGap);
            const char* odt_items[]{"Deadlock", "AgX", "ACES", "Custom LUT"};
            int odt = int((std::min)(w2p.odt_mode(), 3u));
            if (row_dropdown("Display ODT", "##pfx-odt", &odt, odt_items, 4, locked, kPostFxIndent,
                             kPostFxLabel))
                send_w2p(7, 1.0, double(std::clamp(odt, 0, 3)), double(w2p.lut_shaper()));
            if (odt == 3) {
                k::VGap(kPostFxGap);
                const char* shaper_items[]{"sRGB", "AgX Log", "ACEScct"};
                int sh = int((std::min)(w2p.lut_shaper(), 2u));
                if (row_dropdown("LUT shaper", "##pfx-shaper", &sh, shaper_items, 3, locked,
                                 kPostFxIndent, kPostFxLabel))
                    send_w2p(7, 1.0, 3.0, double(std::clamp(sh, 0, 2)));
            }
        }
    }
    {
        const auto sc = editor_wave2_shader_curves();
        const unsigned sc_count =
            sc ? (std::min)(unsigned(sc->count), unsigned(wave2::kMaxShaderCurves)) : 0u;
        char sc_badge[32];
        if (sc_count > 0)
            std::snprintf(sc_badge, sizeof(sc_badge), "%u pinned", sc_count);
        else
            std::snprintf(sc_badge, sizeof(sc_badge), "Off");
        k::VGap(kPostFxGap + 2);
        disclosure_badge("Shader curves##pfx-shc-disc", &d.shader_curves_open, sc_badge);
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
                for (unsigned kidx = 0; kidx < c.key_count && kidx < wave2::kMaxShaderCurveKeys;
                     ++kidx) {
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
                k::BeginRow(18, 4);
                char kid[32], xid[32];
                std::snprintf(kid, sizeof(kid), "##shc-rail-key-%u", ci);
                std::snprintf(xid, sizeof(xid), "##shc-rail-del-%u", ci);
                if (kara_tiny_icon_btn(
                        kid, 14, 18, false, d.measuring,
                        on_key ? "Remove key at current playhead." : "Add key at current playhead.",
                        [&](ImDrawList* dl, ImVec2 cc, float sc_s, bool hov) {
                            const float r = hov ? 6.5f : 6.0f;
                            char ops[64];
                            std::snprintf(ops, sizeof(ops), "%c 0 %.1f %.1f 0 0 %.1f %.1f 0 ;",
                                          on_key ? 'f' : 'p', -r, r, r, -r);
                            rail_icons::DrawGlyphOps(
                                dl, cc, sc_s,
                                t::U32(on_key ? t::key_gold : (hov ? t::text_muted : t::text_dim)),
                                ops, 1.2f);
                        }))
                    d.send_pose(EditorAction::SetShaderCurve, double(ci),
                                {on_key ? 3.0 : 1.0, cur_t, double(val)});
                if (kara_tiny_icon_btn(
                        xid, 14, 18, false, d.measuring, "Unpin this ReShade uniform.",
                        [&](ImDrawList* dl, ImVec2 cc, float sc_s, bool hov) {
                            rail_icons::DrawGlyphOps(
                                dl, cc, sc_s, t::U32(hov ? t::text_primary : t::text_dim),
                                "L -3.5 -3.5 3.5 3.5 L 3.5 -3.5 -3.5 3.5", 1.3f);
                        }))
                    d.send_pose(EditorAction::SetShaderCurve, double(ci), {2.0});
                k::EndRow();
                k::EndColumns();
            }
        }
    }
}

void draw_post_fx_lens_grain(RailDesignState& d, const EditorSnapshot& s, bool locked) {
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
        if (changed)
            d.send_pose(EditorAction::SetPostFxToggle, double(index), {value ? 1.0 : 0.0});
        return on;
    };
    auto slider = [&](const char* label, unsigned param, const char* fmt, const char* tip) {
        k::VGap(kPostFxGap);
        auto& n = d.number(label, p.values[param]);
        float value = float(n.value);
        const post_fx::Range r = post_fx::kRanges[param];
        const auto e = f::SliderLine(label, &value, r.low, r.high, fmt, kPostFxLabel, kPostFxIndent,
                                     f::Resets(post_fx::kDefaults[param]));
        if (tip)
            k::ItemTooltip(tip);
        n.value = value;
        n.active = e.active;
        if (e.released) {
            if (d.send_pose(EditorAction::SetPostFxScalar, double(param),
                            {std::clamp(double(value), double(r.low), double(r.high))}))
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
    post_fx::OpticsSettings opt{};
    post_fx_runtime::panel_optics(opt);
    {
        static const char* const modes[5]{"Off##pfx-warp", "Fisheye##pfx-warp", "Panini##pfx-warp",
                                          "Equisolid##pfx-warp", "Moustache##pfx-warp"};
        static const char* const labels[5]{"Off", "Fisheye", "Panini", "Equisolid", "Moustache"};
        const std::uint32_t active_mode =
            (p.warp == post_fx::kWarpOff && opt.moustache()) ? post_fx::kWarpModeCount : p.warp;
        k::BeginRow(18, 8);
        k::Text("Lens warp", t::text_primary, k::Role::Body, 18, 72.0f);
        k::ItemTooltip("Fisheye bends lines equidistantly. Panini keeps verticals straight. "
                       "Equisolid preserves solid angle area. Moustache uses Brown-Conrady "
                       "k1/k2 barrel, pincushion, or wave warp.");
        if (active_mode == post_fx::kWarpOff) {
            const float ow = std::ceil(k::TextWidth("Off"));
            k::Spring(ow);
            k::Text("Off", t::text_dim, k::Role::Body, 18, ow);
        }
        k::EndRow();
        k::VGap(4);
        k::BeginRow(30, 4);
        float text_w[5]{};
        float total_tw = 0.0f;
        for (std::uint32_t m = 0; m < 5; ++m) {
            text_w[m] = k::TextWidth(labels[m], k::Role::Body);
            total_tw += text_w[m];
        }
        const float pad = (std::max)(8.0f, (k::Avail() - 4.0f * 4.0f - total_tw) / 5.0f);
        for (std::uint32_t mode = 0; mode < 5; ++mode) {
            const float w = (mode == 4) ? 0.0f : std::floor(text_w[mode] + pad);
            if (k::Tab(modes[mode], active_mode == mode, w) && active_mode != mode) {
                if (mode < post_fx::kWarpModeCount) {
                    if (opt.moustache())
                        d.send_pose(EditorAction::SetPostFxOptics, 0.0, {0.0, 0.0, 0.0, 0.0});
                    d.send(EditorAction::SetPostFxWarpMode, double(mode));
                } else {
                    if (p.warp != post_fx::kWarpOff)
                        d.send(EditorAction::SetPostFxWarpMode, double(post_fx::kWarpOff));
                    d.send_pose(EditorAction::SetPostFxOptics, 0.0, {1.0, 0.0, 0.0, 0.0});
                }
            }
        }
        k::EndRow();
    }
    if (p.warp != post_fx::kWarpOff) {
        const char* strength_tip =
            p.warp == post_fx::kWarpPanini
                ? "Panini distance: 0 is rectilinear, 1 is full Panini."
                : (p.warp == post_fx::kWarpEquisolid
                       ? "0 is rectilinear, 1 is a full equisolid-angle fisheye."
                       : "0 is rectilinear, 1 is a full equidistant fisheye.");
        slider("Strength###pfx-warp-strength", post_fx::kWarpStrength, "%.2f", strength_tip);
        k::VGap(kPostFxGap);
        k::BeginRow(18, 0);
        k::HGap(kPostFxIndent);
        bool zoom = p.on(post_fx::kToggleWarpAutoZoom);
        if (k::Checkbox("Auto-zoom to hide edges##pfx-warp-zoom", &zoom)) {
            d.send_pose(EditorAction::SetPostFxToggle, double(post_fx::kToggleWarpAutoZoom),
                        {zoom ? 1.0 : 0.0});
        }
        k::ItemTooltip("Zoom in just enough that no stretched edge pixel shows.");
        k::EndRow();
    } else if (opt.moustache()) {
        float k1 = opt.k1, k2 = opt.k2;
        k::VGap(kPostFxGap);
        auto e1 = f::SliderLine("Barrel (k1)###pfx-opt-k1", &k1, post_fx::kOpticsK1Min,
                                post_fx::kOpticsK1Max, "%.3f", kPostFxLabel, kPostFxIndent,
                                f::Resets(0.0f));
        k::ItemTooltip("Brown-Conrady k1 barrel (+) or pincushion (-) radial distortion.");
        if (e1.changed || e1.released)
            d.send_pose(EditorAction::SetPostFxOptics, 1.0, {k1, k2, 0.0, 0.0});
        k::VGap(kPostFxGap);
        auto e2 = f::SliderLine("Wave (k2)###pfx-opt-k2", &k2, post_fx::kOpticsK2Min,
                                post_fx::kOpticsK2Max, "%.3f", kPostFxLabel, kPostFxIndent,
                                f::Resets(0.0f));
        k::ItemTooltip("Brown-Conrady k2 moustache wave distortion term.");
        if (e2.changed || e2.released)
            d.send_pose(EditorAction::SetPostFxOptics, 1.0, {k1, k2, 0.0, 0.0});
        k::VGap(kPostFxGap);
        k::BeginRow(18, 0);
        k::HGap(kPostFxIndent);
        bool zoom = p.on(post_fx::kToggleWarpAutoZoom);
        if (k::Checkbox("Auto-zoom to hide edges##pfx-opt-zoom", &zoom))
            d.send_pose(EditorAction::SetPostFxToggle, double(post_fx::kToggleWarpAutoZoom),
                        {zoom ? 1.0 : 0.0});
        k::ItemTooltip("Analytically scales the frame so no boundary pixel clips outside the image.");
        k::EndRow();
    }
    if (p.warp != post_fx::kWarpOff || opt.moustache()) {
        k::VGap(kPostFxGap);
        k::BeginRow(18, 0);
        k::HGap(kPostFxIndent);
        bool sw = opt.still_warp();
        if (k::Checkbox("Apply warp to high-res stills##pfx-opt-still-warp", &sw))
            d.send_pose(EditorAction::SetPostFxOptics, 4.0, {sw ? 1.0 : 0.0, 0.0, 0.0, 0.0});
        k::ItemTooltip("Keep lens warp active on the Color plate of high-res still captures.");
        k::EndRow();
        if (s.video_layer_world || s.video_layer_players || s.video_layer_npcs ||
            s.video_layer_effects || s.video_layer_sky || s.video_depth) {
            k::VGap(kPostFxGap);
            k::Notice("Warp disabled on layered video takes so plates stay aligned.");
        }
    }
    k::VGap(kPostFxGap);
    {
        bool ge = opt.glass_edge();
        k::BeginRow(18, 0);
        if (k::Checkbox("Glass-edge optics##pfx-opt-glass", &ge))
            d.send_pose(EditorAction::SetPostFxOptics, 2.0, {ge ? 1.0 : 0.0, 0.0, 0.0, 0.0});
        k::ItemTooltip("Lateral chromatic aberration, corner MTF softness, barrel rim darkening, "
                       "and subtle glass ring reflection near frame edges.");
        k::EndRow();
        if (ge) {
            float ca = opt.edge_ca, sf = opt.edge_softness, rm = opt.glass_rim, rg = opt.barrel_ring;
            bool dirty = false;
            k::VGap(kPostFxGap);
            auto ec = f::SliderLine("Edge CA###pfx-opt-ca", &ca, 0.0f, 1.0f, "%.2f", kPostFxLabel,
                                    kPostFxIndent, f::Resets(0.0f));
            dirty |= ec.changed || ec.released;
            k::VGap(kPostFxGap);
            auto es = f::SliderLine("Corner blur###pfx-opt-soft", &sf, 0.0f, 1.0f, "%.2f",
                                    kPostFxLabel, kPostFxIndent, f::Resets(0.0f));
            k::ItemTooltip("Radial MTF corner softness toward frame edges.");
            dirty |= es.changed || es.released;
            k::VGap(kPostFxGap);
            auto er = f::SliderLine("Barrel rim###pfx-opt-rim", &rm, 0.0f, 1.0f, "%.2f",
                                    kPostFxLabel, kPostFxIndent, f::Resets(0.0f));
            dirty |= er.changed || er.released;
            k::VGap(kPostFxGap);
            auto eb = f::SliderLine("Chroma ring###pfx-opt-ring", &rg, 0.0f, 1.0f, "%.2f",
                                    kPostFxLabel, kPostFxIndent, f::Resets(0.0f));
            k::ItemTooltip("Subtle chromatic glass ring reflection near the lens barrel edge.");
            dirty |= eb.changed || eb.released;
            if (dirty)
                d.send_pose(EditorAction::SetPostFxOptics, 3.0, {ca, sf, rm, rg});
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
    if (p.any_active() || opt.any_active() || (w2p_reset && w2p_reset->god_rays())) {
        k::VGap(kPostFxGap);
        k::BeginRow(30, 0);
        const float w = std::ceil(k::TextWidth("Reset Post-FX") + 22.0f);
        k::Spring(w);
        if (k::Button("Reset Post-FX##pfx-reset", w, k::Btn::Quiet))
            d.send(EditorAction::ResetPostFx);
        k::ItemTooltip("Turn every Post-FX effect off and restore the default settings.");
        k::EndRow();
    }
}

struct KaraHeaderOpts {
    const char* activate_id = nullptr;
    ImVec4* out_header_rect = nullptr;
    float aside_w = 0.f;
    std::function<void(ImVec2 origin_px, float row_h_px, bool& aside_hit)> draw_aside;
    std::function<void(bool now_collapsed)> on_toggle;
};

// Kara customizable section header (overlay/css/overlay.css:15-99 + overlay/js/layout.js):
// Left-gutter 14x24 dotted grip (.dl-grip at left -17px), title + optional (i) info + summary,
// optional inline aside (e.g. Scene objects +/..., Rig keyframe diamond),
// and right-aligned 24x24 [Pop out][Collapse] (docked) or [Collapse][x] (floating) tools.
// Returns true when section body should render (expanded).
bool draw_kara_section_header(RailDesignState& d, RailDesignState::SectionLayout& sec,
                              int section_idx, const char* title, const char* info,
                              const char* summary, bool floating, bool measuring,
                              const KaraHeaderOpts* opts = nullptr) {
    const bool collapsed = sec.collapsed[section_idx];
    const float s = k::Scale();
    const float avail_w = k::Avail();

    k::BeginRow(24.0f, 6.0f);
    const ImRect row_anchor = k::Place(0.0f, 24.0f);
    k::EndRow();

    if (measuring)
        return !collapsed;

    auto* dl = ImGui::GetWindowDrawList();
    auto& io = ImGui::GetIO();
    const float col_x0 = row_anchor.Min.x;
    const float col_x1 = col_x0 + avail_w * s;
    const float top_y = row_anchor.Min.y;
    if (opts && opts->out_header_rect)
        *opts->out_header_rect = ImVec4(col_x0, top_y, col_x1, top_y + 24.f * s);

    // Left-gutter 14x24 dotted drag grip, aligned strictly inside the 24px row (zero overhang).
    const ImRect grip_r(ImVec2(std::round(col_x0 - 17.f * s), std::round(top_y)),
                        ImVec2(std::round(col_x0 - 3.f * s), std::round(top_y + 24.f * s)));
    const ImRect header_band(ImVec2(grip_r.Min.x, top_y - 1.f * s),
                             ImVec2(col_x1, top_y + 25.f * s));
    const bool ctx_open = (sec.context_section == section_idx);
    const bool force_hov = (d.test_section_hover == section_idx);
    const bool band_hov =
        force_hov || ctx_open ||
        (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                ImGuiHoveredFlags_AllowWhenBlockedByPopup) &&
         header_band.Contains(io.MousePos));
    const float hov_t = sec.chrome_hover[section_idx] =
        k::Fade(sec.chrome_hover[section_idx], band_hov ? 1.f : 0.f, io.DeltaTime);

    // Paint title text vertically centered inside the 24px header row.
    const float title_w = std::ceil(k::TextWidth(title, k::Role::Title));
    k::PaintText(dl, k::Role::Title, title, ImVec2(col_x0, top_y + 3.f * s), 18.f,
                 t::U32(t::text_primary));

    // Optional (i) info icon next to title.
    ImRect info_r{};
    if (info && info[0]) {
        const float ix = col_x0 + (title_w + 6.f) * s;
        const float iy = top_y + 4.f * s;
        info_r = ImRect(ImVec2(ix, iy), ImVec2(ix + 16.f * s, iy + 16.f * s));
        const bool info_hov = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                              info_r.Contains(io.MousePos);
        k::PaintInfoButton(dl, info_r.Min, info_hov);
        if (info_hov)
            k::ShowTooltip(info, info_r);
    }

    // Right-aligned 24x24 tools (4px gap) + optional stable aside before Collapse (Kara layout.js):
    // Docked:   [Pop out] [aside] [Collapse/Expand]
    // Floating: [aside] [Collapse/Expand] [Close/Return]
    const float btn_sz = 24.f * s;
    const float btn_gap = 4.f * s;
    const float aside_w_px = (opts && opts->aside_w > 0.f) ? std::round(opts->aside_w * s) : 0.f;
    const ImRect right_btn(ImVec2(std::round(col_x1 - btn_sz), std::round(top_y)),
                           ImVec2(std::round(col_x1), std::round(top_y + btn_sz)));
    ImRect aside_r{};
    ImRect left_btn{};
    if (!floating) {
        if (aside_w_px > 0.f) {
            aside_r = ImRect(ImVec2(std::round(right_btn.Min.x - btn_gap - aside_w_px), right_btn.Min.y),
                             ImVec2(std::round(right_btn.Min.x - btn_gap), right_btn.Max.y));
            left_btn = ImRect(ImVec2(std::round(aside_r.Min.x - btn_gap - btn_sz), right_btn.Min.y),
                              ImVec2(std::round(aside_r.Min.x - btn_gap), right_btn.Max.y));
        } else {
            left_btn = ImRect(ImVec2(std::round(right_btn.Min.x - btn_gap - btn_sz), right_btn.Min.y),
                              ImVec2(std::round(right_btn.Min.x - btn_gap), right_btn.Max.y));
        }
    } else {
        left_btn = ImRect(ImVec2(std::round(right_btn.Min.x - btn_gap - btn_sz), right_btn.Min.y),
                          ImVec2(std::round(right_btn.Min.x - btn_gap), right_btn.Max.y));
        if (aside_w_px > 0.f) {
            aside_r = ImRect(ImVec2(std::round(left_btn.Min.x - btn_gap - aside_w_px), right_btn.Min.y),
                             ImVec2(std::round(left_btn.Min.x - btn_gap), right_btn.Max.y));
        }
    }
    const float tools_alpha = collapsed ? std::max(0.55f, hov_t) : hov_t;

    // Optional summary text (muted, sits cleanly 6 px left of whichever tools/aside are visible).
    if (summary && summary[0]) {
        const float sw = std::ceil(k::TextWidth(summary, k::Role::Body));
        float right_bound = col_x1;
        if (!floating) {
            if (hov_t > 0.05f)
                right_bound = left_btn.Min.x;
            else if (aside_w_px > 0.f)
                right_bound = aside_r.Min.x;
            else if (collapsed)
                right_bound = right_btn.Min.x;
        } else {
            if (aside_w_px > 0.f)
                right_bound = aside_r.Min.x;
            else if (hov_t > 0.05f || collapsed)
                right_bound = left_btn.Min.x;
        }
        const float sx = right_bound - 6.f * s - sw * s;
        const float min_sx = (info_r.Max.x > 0.f ? info_r.Max.x : (col_x0 + title_w * s)) + 8.f * s;
        if (sx >= min_sx) {
            k::PaintText(dl, k::Role::Body, summary, ImVec2(sx, top_y + 3.f * s), 18.f,
                         t::U32(t::text_dim));
        }
    }

    // Paint left-gutter 6-dot grip (2x3 dots).
    if (hov_t > 0.01f) {
        const bool g_hov =
            force_hov || ctx_open ||
            (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && grip_r.Contains(io.MousePos));
        const bool g_held = g_hov && ImGui::IsMouseDown(0);
        if (g_hov || g_held) {
            ImVec4 bg = g_held ? t::button_hover : t::button_default;
            bg.w *= hov_t;
            dl->AddRectFilled(grip_r.Min, grip_r.Max, t::U32(bg), 4.f * s);
        }
        ImVec4 dot_col = g_hov ? t::text_primary : t::text_muted;
        dot_col.w *= hov_t;
        const ImU32 dc = t::U32(dot_col);
        const float gx = (grip_r.Min.x + grip_r.Max.x) * 0.5f;
        const float gy = (grip_r.Min.y + grip_r.Max.y) * 0.5f;
        for (int row = -1; row <= 1; ++row) {
            for (int col = -1; col <= 1; col += 2) {
                dl->AddCircleFilled(ImVec2(gx + col * 2.1f * s, gy + row * 4.0f * s), 1.15f * s,
                                    dc, 8);
            }
        }
    }

    // Paint and hit-test optional inline aside + right-side tool buttons.
    bool tool_hit = false;
    if (opts && opts->draw_aside && aside_w_px > 0.f) {
        bool aside_hit = false;
        opts->draw_aside(aside_r.Min, btn_sz, aside_hit);
        if (aside_hit || aside_r.Contains(io.MousePos))
            tool_hit = true;
    }

    auto paint_tool_btn = [&](const ImRect& r, const char* id_suffix, const char* tip,
                              float alpha, auto&& draw_icon) -> bool {
        if (alpha <= 0.01f)
            return false;
        const ImVec2 saved_cur = ImGui::GetCursorScreenPos();
        char bid[40];
        std::snprintf(bid, sizeof(bid), "##sec-%d-%s", section_idx, id_suffix);
        ImGui::SetCursorScreenPos(r.Min);
        const bool clicked = ImGui::InvisibleButton(bid, r.GetSize());
        const bool bhov = ImGui::IsItemHovered();
        const bool bheld = ImGui::IsItemActive();
        ImGui::SetCursorScreenPos(saved_cur);
        if (bhov) {
            tool_hit = true;
            k::ShowTooltip(tip, r);
        }
        ImVec4 bg = bheld ? t::button_pressed : (bhov ? t::button_hover : t::button_default);
        bg.w *= alpha;
        dl->AddRectFilled(r.Min, r.Max, t::U32(bg), 4.f * s);
        ImVec4 fg_col = bhov ? t::text_primary : t::text_muted;
        fg_col.w *= alpha;
        draw_icon(dl, ImVec2((r.Min.x + r.Max.x) * 0.5f, (r.Min.y + r.Max.y) * 0.5f), s,
                  t::U32(fg_col));
        return clicked;
    };

    auto draw_chevron = [&](ImDrawList* dlist, ImVec2 c, float sc, ImU32 col) {
        const float dx = 3.5f * sc, dy = 2.0f * sc;
        if (collapsed) {
            dlist->AddLine(ImVec2(c.x - dx, c.y - dy), ImVec2(c.x, c.y + dy), col, 1.4f * sc);
            dlist->AddLine(ImVec2(c.x, c.y + dy), ImVec2(c.x + dx, c.y - dy), col, 1.4f * sc);
        } else {
            dlist->AddLine(ImVec2(c.x - dx, c.y + dy), ImVec2(c.x, c.y - dy), col, 1.4f * sc);
            dlist->AddLine(ImVec2(c.x, c.y - dy), ImVec2(c.x + dx, c.y + dy), col, 1.4f * sc);
        }
    };
    auto draw_popout = [&](ImDrawList* dlist, ImVec2 c, float sc, ImU32 col) {
        // Open box + northeast arrow (Kara pop-out icon).
        const float r = 4.2f * sc;
        dlist->AddLine(ImVec2(c.x - r, c.y - r + 1.5f * sc), ImVec2(c.x - r, c.y + r), col,
                       1.25f * sc);
        dlist->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r - 1.5f * sc, c.y + r), col,
                       1.25f * sc);
        dlist->AddLine(ImVec2(c.x - 0.5f * sc, c.y + 0.5f * sc), ImVec2(c.x + r, c.y - r), col,
                       1.25f * sc);
        dlist->AddLine(ImVec2(c.x + r - 3.5f * sc, c.y - r), ImVec2(c.x + r, c.y - r), col,
                       1.25f * sc);
        dlist->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x + r, c.y - r + 3.5f * sc), col,
                       1.25f * sc);
    };
    auto draw_close_x = [&](ImDrawList* dlist, ImVec2 c, float sc, ImU32 col) {
        const float r = 3.5f * sc;
        dlist->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, 1.35f * sc);
        dlist->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), col, 1.35f * sc);
    };

    auto trigger_toggle = [&] {
        sec.toggle_collapse(section_idx);
        sync_rig_pose_after_toggle(d, section_idx);
        if (opts && opts->on_toggle)
            opts->on_toggle(sec.collapsed[section_idx]);
    };

    if (!floating) {
        if (paint_tool_btn(left_btn, "pop", "Pop out as floating panel", hov_t, draw_popout)) {
            const float min_y = sec.mode == 1 ? 16.f * s : 88.f * s;
            sec.pop_out(section_idx, std::clamp(col_x0 + 40.f * s, 24.f * s,
                                                std::max(24.f * s, io.DisplaySize.x - 420.f * s)),
                        std::clamp(top_y, min_y, std::max(min_y, io.DisplaySize.y - 240.f * s)));
        }
        if (paint_tool_btn(right_btn, "col", collapsed ? "Expand section" : "Collapse section",
                           tools_alpha, draw_chevron)) {
            trigger_toggle();
        }
    } else {
        if (paint_tool_btn(left_btn, "col", collapsed ? "Expand section" : "Collapse section",
                           tools_alpha, draw_chevron)) {
            trigger_toggle();
        }
        char ret_tip[64];
        std::snprintf(ret_tip, sizeof(ret_tip), "Return to %s",
                      RailDesignState::customizable_tab_name(
                          RailDesignState::home_tab_for(section_idx, sec.mode)));
        if (paint_tool_btn(right_btn, "ret", ret_tip, hov_t, draw_close_x)) {
            sec.return_home(section_idx);
        }
    }

    // Optional keyboard / NavNextActivateId target for the header band (preserves Rig tests)
    // without running mouse ButtonBehavior, which would steal ActiveId and block title clicks.
    if (opts && opts->activate_id && opts->activate_id[0]) {
        const float act_x1 = aside_w_px > 0.f ? (aside_r.Min.x - 2.f * s) : (left_btn.Min.x - 2.f * s);
        const ImRect act_r(ImVec2(col_x0, top_y),
                           ImVec2(std::max(col_x0 + 20.f * s, act_x1), top_y + 24.f * s));
        const ImGuiID act_id = ImGui::GetID(opts->activate_id);
        ImGui::ItemAdd(act_r, act_id);
        if (GImGui->NavActivateId == act_id) {
            GImGui->NavActivateId = 0;
            trigger_toggle();
        }
    }

    // Header/grip click, drag-start, and right-click context menu.
    const bool over_info = info_r.Max.x > 0.f && info_r.Contains(io.MousePos);
    if (!tool_hit && !over_info && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        header_band.Contains(io.MousePos)) {
        const bool on_grip = grip_r.Contains(io.MousePos);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            sec.context_section = section_idx;
            sec.context_pos = ImVec2(io.MousePos.x + 4.f * s, io.MousePos.y + 4.f * s);
            sec.open_context_popup = true;
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !sec.drag.pending &&
                   !sec.drag.active) {
            sec.drag.pending = true;
            sec.drag.active = false;
            sec.drag.section = section_idx;
            sec.drag.from_float = floating;
            sec.drag.from_grip = on_grip;
            sec.drag.press_mouse = io.MousePos;
            const ImVec2 win_pos = ImGui::GetWindowPos();
            sec.drag.grab_offset = floating ? ImVec2(io.MousePos.x - win_pos.x,
                                                     io.MousePos.y - win_pos.y)
                                            : ImVec2(io.MousePos.x - (col_x0 - 20.f * s),
                                                     io.MousePos.y - (top_y - 14.f * s));
        }
    }

    return !sec.collapsed[section_idx];
}

}
void OverlayPanel::draw_stage_rig_section(const EditorSnapshot& s, int section_idx, bool floating,
                                          bool measuring) {
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& sec = d.sections_for(rail_mode_ == 1 ? 1 : 0);
    const int pose_sec = RailDesignState::rig_pose_for_kara_section(section_idx);
    if (pose_sec < 0)
        return;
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
    std::vector<unsigned> characters;
    unsigned selected_index = 0;
    f::Greyed dim(!live, !visual_live);
    if (!rig_resolve_character(d, scene, scene_count, measuring, characters, selected_index)) {
        if (draw_kara_section_header(d, sec, section_idx,
                                     RailDesignState::kSectionMeta[section_idx].title, nullptr,
                                     nullptr, floating, measuring)) {
            k::VGap(10);
            k::Notice("Place a hero or NPC from the Library to pose it here.");
        }
        return;
    }
    const ss::Item& item = scene.items[selected_index];
    const auto rig_info = scene_sandbox_runtime::rig_info(item.uid);
    const auto rig_poses = editor_scene_rig_snapshot();
    rig::Pose keyed_pose;
    const rig::Pose* pose = rig_shown_pose(sandbox, item.uid, rig_poses.get(), now, keyed_pose);
    for (int axis = 0; axis < 3; ++axis)
        sandbox.camera_position[axis] = s.pose[std::size_t(axis)];

    const bool offered = rig_pose_section_offered(sandbox, item, rig_info.get(), pose_sec);
    if (!offered) {
        if (floating) {
            if (draw_kara_section_header(d, sec, section_idx,
                                         RailDesignState::kSectionMeta[section_idx].title, nullptr,
                                         nullptr, floating, measuring)) {
                k::VGap(10);
                k::Notice("This character does not support this pose section.");
            }
        }
        return;
    }

    char summary[64]{};
    rig_pose_section_summary(sandbox, item, rig_info.get(), pose, pose_sec, summary,
                             sizeof(summary));
    const int key_slot = section_key_rect(pose_sec);
    KaraHeaderOpts opts{};
    opts.activate_id = kSectionLabels[pose_sec];
    opts.out_header_rect = &sandbox.rig_rects[section_rect(pose_sec)];
    if (key_slot >= 0) {
        opts.aside_w = 14.0f;
        opts.draw_aside = [&](ImVec2 origin_px, float row_h_px, bool& aside_hit) {
            const float sc = k::Scale();
            const float dy = std::round((row_h_px - 18.f * sc) * 0.5f);
            const ImVec2 saved = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(origin_px.x, origin_px.y + dy));
            char id[48];
            std::snprintf(id, sizeof(id), "##rig-key-%d", pose_sec);
            // Draw key_diamond directly at origin_px without shifting rail_kit cursor.
            const ImRect box(ImVec2(origin_px.x, origin_px.y + std::round((row_h_px - 14.f * sc) * 0.5f)),
                             ImVec2(origin_px.x + 14.f * sc,
                                    origin_px.y + std::round((row_h_px - 14.f * sc) * 0.5f) + 14.f * sc));
            sandbox.rig_rects[key_slot] = ImVec4(box.Min.x, box.Min.y, box.Max.x, box.Max.y);
            const ImGuiID gid = ImGui::GetID(id);
            ImGui::ItemAdd(box, gid);
            bool hov = false, held = false;
            const bool clk = ImGui::ButtonBehavior(box, gid, &hov, &held);
            if (hov || held || clk)
                aside_hit = true;
            const KeyState ks = pose_key_state(item.uid, false);
            const ImVec2 c((box.Min.x + box.Max.x) * 0.5f, (box.Min.y + box.Max.y) * 0.5f);
            const float r = (hov ? 6.5f : 6.0f) * sc;
            const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                                ImVec2(c.x - r, c.y)};
            auto* kdl = ImGui::GetWindowDrawList();
            if (ks.mark == KeyMark::Keyed) {
                kdl->AddConvexPolyFilled(pts, 4, t::U32(t::key_gold));
            } else if (ks.mark == KeyMark::Animated) {
                kdl->AddConvexPolyFilled(pts, 4, t::U32(t::text_muted));
            } else {
                const ImVec2 inner[4]{ImVec2(c.x, c.y - r + sc), ImVec2(c.x + r - sc, c.y),
                                      ImVec2(c.x, c.y + r - sc), ImVec2(c.x - r + sc, c.y)};
                kdl->AddPolyline(inner, 4, t::U32(hov ? t::text_muted : t::text_dim),
                                 ImDrawFlags_Closed, 1.2f * sc);
            }
            if (hov) {
                char tip[112];
                const bool is_ly = ks.layer_id != 0;
                const char* who = is_ly && ks.layer_name[0] ? ks.layer_name : "Base";
                if (ks.mark == KeyMark::Keyed) {
                    if (is_ly)
                        std::snprintf(tip, sizeof(tip), "%s keyed at %.2f s - click to remove",
                                      who, ks.key_time);
                    else
                        std::snprintf(tip, sizeof(tip), "Keyed at %.2f s - click to remove",
                                      ks.key_time);
                } else if (ks.mark == KeyMark::Animated) {
                    if (is_ly)
                        std::snprintf(tip, sizeof(tip), "%s animated - click to key at %.2f s",
                                      who, ks.time);
                    else
                        std::snprintf(tip, sizeof(tip), "Animated - click to key at %.2f s",
                                      ks.time);
                } else {
                    if (is_ly)
                        std::snprintf(tip, sizeof(tip), "Click to key on %s at %.2f s",
                                      who, ks.time);
                    else
                        std::snprintf(tip, sizeof(tip), "Click to key at %.2f s", ks.time);
                }
                k::ShowTooltip(tip, box);
            }
            if (clk && !d.measuring) {
                CameraPose p{};
                if (ks.layer_id != 0 && ks.layer_uid != 0) {
                    if (ks.mark == KeyMark::Keyed && ks.layer_key_id != 0) {
                        p[0] = double(kAnimLayerOpDeletePoseKey);
                        p[1] = double(ks.layer_id);
                        p[2] = double(ks.layer_key_id);
                    } else {
                        p[0] = double(kAnimLayerOpKeyPose);
                        p[1] = double(ks.layer_id);
                        p[2] = std::clamp(ks.time, 0.0, double(anim::kDurationMax));
                    }
                    d.send(EditorAction::SceneAnimLayer, double(ks.layer_uid), &p);
                } else if (ks.mark == KeyMark::Keyed && ks.index >= 0) {
                    p[0] = 3.0;
                    d.send(EditorAction::SceneAnimPoseKey, double(ks.index), &p);
                } else {
                    p[0] = 0.0;
                    p[1] = std::clamp(ks.time, 0.0, double(anim::kDurationMax));
                    d.send(EditorAction::SceneAnimPoseKey, double(selected_index), &p);
                }
            }
            ImGui::SetCursorScreenPos(saved);
        };
    }

    if (draw_kara_section_header(d, sec, section_idx,
                                 RailDesignState::kSectionMeta[section_idx].title, nullptr,
                                 summary[0] ? summary : nullptr, floating, measuring, &opts)) {
        rig_pose_section_body(d, sandbox, item, selected_index, rig_info.get(), pose, pose_sec,
                              &sandbox_color_popup_);
    }
}
void OverlayPanel::set_post_fx_open(bool open, bool more) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto& d = *rail_design_;
    d.sections.ensure_init();
    d.post_fx = open;
    d.look_more_open = open;
    d.look_exp_open = open;
    d.post_fx_halation_more = d.post_fx_flare_more = more;
    d.sections.collapsed[int(RailDesignState::KaraSection::LookColorFilm)] = !open;
    d.sections.collapsed[int(RailDesignState::KaraSection::LookLensGrain)] = !open;
    d.sections.collapsed[int(RailDesignState::KaraSection::LookOpticalDof)] = !open;
    d.sections.dirty_measure = true;
}

void OverlayPanel::draw_kara_section_card(const EditorSnapshot& s, int section_idx, bool floating,
                                          bool measuring, int tab_for_slot, int col_for_slot,
                                          int order_for_slot) {
    using Sec = RailDesignState::KaraSection;
    if (section_idx < 0 || std::size_t(section_idx) >= RailDesignState::kKaraSectionCount)
        return;
    auto& d = *rail_design_;
    const int layout_mode = rail_mode_ == 1 ? 1 : 0;
    auto& sec = d.sections_for(layout_mode);
    sec.ensure_init();
    const bool prev_measuring = d.measuring;
    d.measuring = measuring;
    const auto rec = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(rec.state);
    const bool sustained_busy =
        s.busy && (d.busy_since <= 0.0 || (ImGui::GetTime() - d.busy_since) >= 0.20);
    const bool live = s.ready && !s.busy;
    const bool visual_live = s.ready && !sustained_busy;
    EditorCameraList list{};
    const bool list_ok = editor_camera_list(list) && list.total == s.camera_count;
    const ImVec2 card_start_px = k::CursorScreenPos();
    const float start_y_px = card_start_px.y;
    const float col_x0_px = card_start_px.x;
    const float col_w_px = k::Avail() * k::Scale();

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

    const Sec sec_enum = static_cast<Sec>(section_idx);
    switch (sec_enum) {
    case Sec::CamShot: {
        f::Greyed dim(!live, !visual_live);
        if (draw_kara_section_header(d, sec, section_idx, "Camera", nullptr, nullptr, floating,
                                     measuring)) {
            k::VGap(12);
            static const char* const kCamTabs[4]{"Shot", "Shake", "Motion", "Guides"};
            d.cam_tab = std::clamp(d.cam_tab, 0, 3);
            if (k::Segmented("##cam-page", &d.cam_tab, kCamTabs, 4, 0, false))
                sec.dirty_measure = true;
            k::VGap(14);
            if (d.cam_tab == 0) {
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
                    k::BeginRow(34, 10);
                    k::Label("Speed", 42);
                    if (k::Dropdown("##cam-speed", &speed, speed_labels, 7, 79, false))
                        d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
                    k::Spring(164);
                    const int step_res = k::JoinedStepper("##cam-step", &step, labels, 5, 164,
                                                          step_off, (ImTextureID)0, step_off, step_off);
                    if (step_res == 1)
                        lite_tick_step_ = steps[step];
                    else if (step_res == -1)
                        d.send(EditorAction::StepReplayTicks, -lite_tick_step_);
                    else if (step_res == 2)
                        d.send(EditorAction::StepReplayTicks, lite_tick_step_);
                    k::EndRow();
                }
                k::VGap(14);
                k::Divider();
                k::VGap(14);
                const auto cap = binding(EditorAction::Capture);
                if (k::Button("Capture camera here", 0, k::Btn::Primary, locked, k::Align::Center,
                              cap.empty() ? nullptr : cap.c_str()))
                    d.send(EditorAction::Capture);
                k::VGap(10);
                {
                    char view_buf[32];
                    const unsigned shown = (s.camera_count && s.selected_camera < s.camera_count)
                                               ? (s.selected_camera + 1)
                                               : 0u;
                    std::snprintf(view_buf, sizeof(view_buf), "View %u/%u", shown, s.camera_count);
                    const bool view_prev_off = !s.camera_count || s.playing || shown <= 1;
                    const bool view_next_off = !s.camera_count || s.playing || shown >= s.camera_count;
                    const float rst_w = std::ceil(k::TextWidth("Reset path") + 32.0f);
                    k::BeginRow(34, 8);
                    const int vres = k::JoinedTextStepper(
                        "##cam-view", view_buf, 168.0f, !s.camera_count || s.playing, view_prev_off,
                        view_next_off);
                    if (vres == -1)
                        d.send(EditorAction::PreviousView);
                    else if (vres == 1)
                        d.send(EditorAction::NextView);
                    k::Spring(rst_w);
                    if (kara_icon_btn("Reset path", "Reset path", 0, rst_w, k::Btn::Quiet,
                                      s.playing || !s.camera_count || locked)) {
                        d.reset = true;
                        d.confirm_revision = list_ok ? list.revision : 0;
                    }
                    k::EndRow();
                }
                k::VGap(14);
                k::Divider();
                k::VGap(14);
                {
                    static const char* const kInterpOpts[]{"Track", "Spline", "Smooth", "Linear"};
                    int interp = int(s.camera_interpolation < 4u ? s.camera_interpolation : 0u);
                    k::BeginRow(34, 10);
                    k::Text("Path curve", t::text_muted, k::Role::BodyMedium, 18, 72);
                    if (k::Dropdown("##cam-interp", &interp, kInterpOpts, 4, 0.0f,
                                    s.playing || locked))
                        d.send(EditorAction::SetCameraInterpolation, double(interp));
                    k::ItemTooltip("Track: smooth dolly rail with no loops (recommended)\n"
                                   "Spline: flowing curve (can loop on uneven timing)\n"
                                   "Smooth: editable tangent handles in Curves\n"
                                   "Linear: straight segments between cameras");
                    k::EndRow();
                }
                k::VGap(10);
                {
                    const bool grid_on = framing_grid_visible(s);
                    int gmode = (show_path_guides ? 1 : 0) | (grid_on ? 2 : 0);
                    static const char* const kGuideOpts[]{"Off", "Camera path", "Rule of thirds",
                                                          "Path and thirds"};
                    k::BeginRow(34, 10);
                    k::Text("Path guides", t::text_muted, k::Role::BodyMedium, 18, 72);
                    if (k::Dropdown("##cam-guides", &gmode, kGuideOpts, 4, 0.0f, locked)) {
                        show_path_guides = (gmode & 1) != 0;
                        const bool want_grid = (gmode & 2) != 0;
                        if (want_grid != grid_on)
                            d.send(EditorAction::FramingGrid);
                    }
                    k::EndRow();
                }
                k::VGap(14);
                k::Divider();
                k::VGap(14);
                if (s.stage) {
                    const auto f9_key = binding(EditorAction::GameUI, "F9");
                    const float f9_w = std::max(
                        34.0f, std::ceil(k::TextWidth(f9_key.c_str(), k::Role::Chip) + 14.0f));
                    int mode_idx = (s.owner == EditorOwner::GameUI) ? 1 : 0;
                    const char* mode_labels[2]{"Fly camera", "Play hero"};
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
                    k::VGap(12);
                }
                scalar("Movement speed", s.speed, 1, 2500, "%.0f", EditorAction::SetSpeed, true,
                       f::Opts(f::Map::Log).Hard(1.0f, 10000.0f));
            } else if (d.cam_tab == 1) {
                draw_camera_shake(d, s, locked);
            } else if (d.cam_tab == 2) {
                draw_camera_look_at(d, s, locked);
                k::VGap(12);
                k::Divider();
                k::VGap(12);
                draw_camera_rig(d, s, locked);
                k::VGap(12);
                k::Divider();
                k::VGap(12);
                {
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
                                            const double dist =
                                                std::sqrt(dx * dx + dy * dy + dz * dz);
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
                        const auto zoom_edit =
                            f::SliderLine("Vertigo###dz-zoom", &zoom_f, 0.5f, 4.0f, "%.2fx", 64.0f,
                                          0.0f, f::Resets(1.0f, f::Map::Log));
                        n.value = zoom_f;
                        n.active = zoom_edit.active;
                        if (zoom_edit.changed && std::isfinite(zoom_f) && zoom_f > 0.0f) {
                            editor_request_dolly_zoom_target(double(zoom_f));
                            n.pending_until = ImGui::GetTime() + 1.0;
                        }
                    }
                }
                k::VGap(8);
                {
                    bool pip = pip_.open;
                    if (k::Checkbox("Camera preview window", &pip))
                        set_pip_open(pip);
                }
                k::VGap(12);
                k::Divider();
                draw_wave2_camera_tools(d, s, locked);
            } else {
                draw_camera_guides(d, s, locked);
            }
        }
        break;
    }
    case Sec::CamFree: {
        // Folded cleanly into Sec::CamShot (Shot tab); kept only for backward layout stability.
        break;
    }
    case Sec::FollowPlayer: {
        f::Greyed dim(!live, !visual_live);
        if (draw_kara_section_header(d, sec, section_idx, "Follow a player", nullptr, nullptr,
                                     floating, measuring)) {
            k::VGap(12);
            if (s.stage) {
                k::Notice("Follow is for Replay mode and is unavailable on a live stage.");
                break;
            }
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
            const bool off = !s.follow_available || s.playing || s.attach_preview;
            const int pub_mode = s.follow_hero_chase ? 1 : 0;
            const int pub_custom = s.follow_custom_offsets ? 1 : 0;
            const int pub_steady = s.follow_steady_crouch ? 1 : 0;
            if (d.follow_pub_mode != pub_mode) {
                d.follow_mode = pub_mode;
                d.follow_pub_mode = pub_mode;
            }
            if (d.follow_pub_custom != pub_custom) {
                d.follow_custom = s.follow_custom_offsets;
                d.follow_pub_custom = pub_custom;
            }
            if (d.follow_pub_steady != pub_steady) {
                d.follow_steady = s.follow_steady_crouch;
                d.follow_pub_steady = pub_steady;
            }
            double published_f[]{s.follow_distance, s.follow_shoulder, s.follow_height};
            for (int i = 0; i < 3; ++i)
                if (d.follow_published[i] != published_f[i]) {
                    d.follow[i] = float(published_f[i]);
                    d.follow_published[i] = published_f[i];
                }
            auto send_follow_live = [&] {
                d.send_pose(EditorAction::StartGameFollow, d.follow[0],
                            {d.follow[1], d.follow[2], -1.0, d.follow_mode == 1 ? 2.0 : 3.0,
                             d.follow_custom ? 1.0 : 0.0, d.follow_steady ? 1.0 : 0.0});
            };
            auto send_apply_follow = [&] {
                if (index < 0)
                    return;
                d.send_pose(EditorAction::StartGameFollow, d.follow[0],
                            {d.follow[1], d.follow[2], index, roster.players[index].handle,
                             roster.players[index].entity_index,
                             std::uint32_t(roster.players[index].model),
                             std::uint32_t(roster.players[index].model >> 32)});
            };
            {
                const float pick_w = std::ceil(k::TextWidth("Pick") + 18.0f);
                const float rst_w = std::ceil(k::TextWidth("Reset") + 24.0f);
                k::BeginRow(34, 8);
                k::Label("Hero", 44);
                int chosen = f::Combo("##follow-hero", index, items.data(), int(items.size()),
                                      index >= 0 ? items[index] : "Select a hero",
                                      -(pick_w + rst_w + 16.0f), off, "Waiting for replay players");
                if (chosen >= 0 && chosen != index) {
                    index = chosen;
                    d.follow_handle = roster.players[chosen].handle;
                    if (!measuring && !off)
                        send_apply_follow();
                } else if (chosen >= 0) {
                    d.follow_handle = roster.players[chosen].handle;
                }
                if (k::Button("Pick##pick-follow-hero", pick_w, k::Btn::Quiet, off)) {
                    d.sandbox.viewport_pick.begin(PickIntent::FollowHero, kPickReplayHeroes, 0u,
                                                  roster.sequence);
                }
                k::ItemTooltip("Click a hero directly in the 3D viewport to follow them.");
                if (k::Button("Reset##follow-reset", rst_w, k::Btn::Quiet, !s.follow_pending))
                    d.send(EditorAction::StopGameFollow);
                k::ItemTooltip("Stop following and return to free camera.");
                k::EndRow();
            }
            {
                k::VGap(10);
                f::Greyed mode_inert(off);
                static const char* const kFollowModes[2]{"Player POV", "Hero chase"};
                k::BeginRow(34, 10);
                k::Label("Mode", 44);
                if (k::Segmented("##follow-mode", &d.follow_mode, kFollowModes, 2, 0, off))
                    send_follow_live();
                k::ItemTooltip("Player POV follows the hero's live aim and movement; Hero chase "
                               "uses Deadlock's chase orbit camera.");
                k::EndRow();
            }
            if (!s.follow_available || s.attach_preview) {
                k::VGap(10);
                k::Notice(s.attach_preview ? "Detach the bone preview to use Follow."
                                           : "Follow unavailable for this game build.");
            } else if (!s.follow_active && index >= 0 && !off) {
                k::VGap(10);
                if (k::Button("Apply follow", 0, k::Btn::Primary, false))
                    send_apply_follow();
            }
            k::VGap(12);
            k::Divider();
            k::VGap(12);
            static const char* const kFollowTabs[4]{"HUD", "Smooth", "Projectiles", "Offset"};
            d.follow_tab = std::clamp(d.follow_tab, 0, 3);
            if (k::Segmented("##follow-page", &d.follow_tab, kFollowTabs, 4, 0, false))
                sec.dirty_measure = true;
            k::VGap(14);
            const auto kf = editor_killfeed_config();
            if (d.follow_tab == 0) {
                k::BeginRow(18, 8);
                k::Label("Game HUD", 74);
                k::InfoIcon("Choose which stock Deadlock HUD is shown for each camera mode. "
                            "Press F8 to hide or show Dolly's overlay at any time. "
                            "Killfeed only renders Dolly's clean Kara killfeed without Valve's "
                            "HUD. Overhead health bars and player names are toggled separately "
                            "in Look > Scene appearance. Auxiliary export plates always stay clean.");
                k::EndRow();
                k::VGap(8);
                k::BeginRow(16, 10);
                k::Text("Camera mode", t::text_dim, k::Role::Small, 16, 84.0f);
                k::Text("HUD shown", t::text_dim, k::Role::Small, 16);
                k::EndRow();
                static const char* const kKinds[4]{"Free", "Path", "Follow", "POV"};
                static const char* const kPresetLabels[4]{"No HUD", "Killfeed only",
                                                          "Spectator HUD", "Full HUD"};
                for (int kind = 0; kind < 4; ++kind) {
                    k::VGap(6);
                    k::BeginRow(34, 10);
                    k::Label(kKinds[kind], 84);
                    const int cur = int(s.hud_presets[kind] & 3u);
                    char cid[32];
                    std::snprintf(cid, sizeof(cid), "##hud-preset-%d", kind);
                    const int next = f::Combo(cid, cur, kPresetLabels, 4, kPresetLabels[cur],
                                              0.0f, false, nullptr);
                    if (next >= 0 && next != cur)
                        d.send(EditorAction::SetHudPreset, double(kind * 16 + next));
                    k::EndRow();
                }
                k::VGap(10);
                bool ally_enemy = kf.ally_enemy_minimap();
                k::BeginRow(18, 8);
                if (k::Checkbox("Ally-green / Enemy-red HUD##follow-ally-enemy", &ally_enemy) &&
                    !measuring)
                    d.send_pose(EditorAction::SetKillFeedConfig, 13.0,
                                {ally_enemy ? 1.0 : 0.0});
                k::InfoIcon("Switches Deadlock's minimap and HUD colors from Spectator "
                            "Amber/Sapphire to POV Ally-green / Enemy-red. Restored automatically "
                            "on exit.");
                k::EndRow();
                static bool kf_open = false;
                k::VGap(10);
                k::Disclosure("Clean killfeed##follow-kf-disc", &kf_open);
                if (kf_open) {
                    if (!measuring)
                        d.killfeed_preview_frame = ImGui::GetFrameCount();
                    k::VGap(8);
                    bool kf_on = kf.enabled();
                    if (k::Checkbox("Always show clean killfeed##follow-kf-on", &kf_on) &&
                        !measuring)
                        d.send_pose(EditorAction::SetKillFeedConfig, 0.0,
                                    {kf_on ? 1.0 : 0.0});
                    k::ItemTooltip("Bakes Dolly's clean Kara killfeed directly onto Color "
                                   "frames and live views without Valve's HUD. Auxiliary "
                                   "plates stay clean.");
                    k::VGap(8);
                    static const char* const kFilters[6]{
                        "All kills", "Followed hero", "Followed team",
                        "Specific player", "Kills only", "Deaths only"};
                    int cur_filter = int(kf.filter_mode < 6 ? kf.filter_mode : 0);
                    k::BeginRow(34, 10);
                    k::Label("Filter", 74);
                    const int next_f = f::Combo("##kf-filter", cur_filter, kFilters, 6,
                                                kFilters[cur_filter], 0.0f, false, nullptr);
                    if (next_f >= 0 && next_f != cur_filter && !measuring)
                        d.send_pose(EditorAction::SetKillFeedConfig, 1.0, {double(next_f)});
                    k::EndRow();
                    if (cur_filter == int(killfeed_wire::kFilterSpecificPlayer)) {
                        EditorReplayEvents kf_ev{};
                        const bool has_ev =
                            editor_replay_events(kf_ev) && kf_ev.status == 2 && kf_ev.player_count > 0;
                        std::vector<std::string> p_names;
                        std::vector<const char*> p_ptrs;
                        std::vector<std::uint32_t> p_ids;
                        p_names.emplace_back("Any player");
                        p_ids.push_back(0u);
                        int cur_pi = 0;
                        if (has_ev) {
                            const std::uint32_t pn = std::min<std::uint32_t>(kf_ev.player_count, 32u);
                            for (std::uint32_t pi = 0; pi < pn; ++pi) {
                                const auto& pl = kf_ev.players[pi];
                                if (!pl.name[0])
                                    continue;
                                if (pl.id == kf.target_player)
                                    cur_pi = int(p_names.size());
                                p_names.emplace_back(pl.name);
                                p_ids.push_back(pl.id);
                            }
                        }
                        for (const auto& s_name : p_names)
                            p_ptrs.push_back(s_name.c_str());
                        k::VGap(6);
                        k::BeginRow(34, 10);
                        k::Label("Player", 74);
                        const int next_p = f::Combo(
                            "##kf-player", cur_pi, p_ptrs.data(), int(p_ptrs.size()),
                            p_ptrs[std::size_t(cur_pi)], 0.0f, !has_ev, nullptr);
                        if (next_p >= 0 && next_p != cur_pi && !measuring)
                            d.send_pose(EditorAction::SetKillFeedConfig, 2.0,
                                        {double(p_ids[std::size_t(next_p)])});
                        k::EndRow();
                    }
                    k::VGap(6);
                    static const char* const kCorners[4]{"Top right", "Top left",
                                                         "Bottom right", "Bottom left"};
                    int cur_corner = int(kf.corner < 4 ? kf.corner : 0);
                    k::BeginRow(34, 10);
                    k::Label("Corner", 74);
                    const int next_c = f::Combo("##kf-corner", cur_corner, kCorners, 4,
                                                kCorners[cur_corner], 0.0f, false, nullptr);
                    if (next_c >= 0 && next_c != cur_corner && !measuring)
                        d.send_pose(EditorAction::SetKillFeedConfig, 4.0, {double(next_c)});
                    k::EndRow();
                    k::VGap(8);
                    {
                        auto& nr = d.number("Max rows##kf-rows", double(kf.max_rows));
                        float rows_f = float(nr.value);
                        const auto rows_e = f::SliderLine("Max rows##kf-rows", &rows_f, 1.f,
                                                          8.f, "%.0f", 74, 0, f::Resets(5.f));
                        nr.value = rows_f;
                        nr.active = rows_e.active;
                        if ((rows_e.released || (rows_e.changed && !rows_e.active)) &&
                            !measuring)
                            d.send_pose(EditorAction::SetKillFeedConfig, 5.0,
                                        {std::round(nr.value)});
                    }
                    k::VGap(6);
                    {
                        auto& ns = d.number("Scale##kf-scale", double(kf.scale));
                        float scale_f = float(ns.value);
                        const auto scale_e = f::SliderLine("Scale##kf-scale", &scale_f, 0.65f,
                                                           1.6f, "%.2fx", 74, 0,
                                                           f::Resets(1.f));
                        ns.value = scale_f;
                        ns.active = scale_e.active;
                        if ((scale_e.released || (scale_e.changed && !scale_e.active)) &&
                            !measuring)
                            d.send_pose(EditorAction::SetKillFeedConfig, 8.0, {ns.value});
                    }
                    k::VGap(6);
                    {
                        auto& nd = d.number("Hold##kf-dur", double(kf.duration_s));
                        float dur_f = float(nd.value);
                        const auto dur_e = f::SliderLine("Hold##kf-dur", &dur_f, 1.f, 15.f,
                                                         "%.1f s", 74, 0, f::Resets(5.5f));
                        nd.value = dur_f;
                        nd.active = dur_e.active;
                        if ((dur_e.released || (dur_e.changed && !dur_e.active)) && !measuring)
                            d.send_pose(EditorAction::SetKillFeedConfig, 6.0, {nd.value});
                    }
                    k::VGap(8);
                    bool show_p = kf.show_portraits();
                    if (k::Checkbox("Hero portraits##kf-portraits", &show_p) && !measuring)
                        d.send_pose(EditorAction::SetKillFeedConfig, 9.0,
                                    {show_p ? 1.0 : 0.0});
                    k::VGap(6);
                    bool team_c = kf.team_colors();
                    if (k::Checkbox("Amber / Sapphire team bars##kf-teams", &team_c) &&
                        !measuring)
                        d.send_pose(EditorAction::SetKillFeedConfig, 10.0,
                                    {team_c ? 1.0 : 0.0});
                }
            } else if (d.follow_tab == 1) {
                const auto pov = editor_pov_smooth_config();
                auto send_pov_core = [&](bool enabled, float amount, float lookahead_ms,
                                         bool shot_lock, float shot_strength,
                                         float limit_deg) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SetPovSmoothing,
                                double(pov_smooth_wire::kOpSetCore),
                                {enabled ? 1.0 : 0.0,
                                 double(std::clamp(amount, 0.0f, 1.0f)),
                                 double(std::clamp(lookahead_ms, 0.0f, 600.0f)),
                                 shot_lock ? 1.0 : 0.0,
                                 double(std::clamp(shot_strength, 0.0f, 1.0f)),
                                 double(std::clamp(limit_deg, 0.0f, 180.0f))});
                };
                auto send_pov_fine = [&](float jitter, float flick, float steps,
                                         float landing, float lean) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SetPovSmoothing,
                                double(pov_smooth_wire::kOpSetFine),
                                {double(std::clamp(jitter, 0.0f, 1.0f)),
                                 double(std::clamp(flick, 0.0f, 1.0f)),
                                 double(std::clamp(steps, 0.0f, 1.0f)),
                                 double(std::clamp(landing, 0.0f, 1.0f)),
                                 double(std::clamp(lean, 0.0f, 1.0f))});
                };
                bool pov_on = pov.enabled;
                const bool has_hero = index >= 0;
                const bool has_lookahead =
                    has_hero && pov.lookahead_ready && pov.sample_count > 0u;
                const char* pov_status =
                    !has_hero ? "Pick a hero" : (has_lookahead ? "Ready" : "Live");
                k::BeginRow(20, 8);
                if (k::Checkbox("Smooth POV camera##pov-smooth-on", &pov_on, locked)) {
                    const float next_amt =
                        (pov_on && pov.amount < 0.01f) ? 0.50f : pov.amount;
                    send_pov_core(pov_on, next_amt, pov.lookahead_ms, pov.shot_lock,
                                  pov.shot_strength, pov.limit_deg);
                }
                const float st_w = std::ceil(k::TextWidth(pov_status, k::Role::Small));
                k::Spring(st_w);
                k::Text(pov_status, has_lookahead ? t::status_ready : t::text_dim,
                        k::Role::Small, 20, st_w, k::Align::Right);
                k::EndRow();
                {
                    f::Greyed pov_off(!pov.enabled || locked);
                    k::VGap(10);
                    {
                        auto& na =
                            d.number("Amount##pov-amount", double(pov.amount) * 100.0);
                        float v = float(na.value);
                        const auto e = f::SliderLine("Amount##pov-amount", &v, 0.f,
                                                     100.f, "%.0f%%", 78, 0,
                                                     f::Resets(50.f));
                        na.value = v;
                        na.active = e.active;
                        if (e.released || (e.changed && !e.active))
                            send_pov_core(pov.enabled, float(na.value * 0.01),
                                          pov.lookahead_ms, pov.shot_lock,
                                          pov.shot_strength, pov.limit_deg);
                    }
                    k::VGap(8);
                    {
                        auto& nl = d.number("Lookahead##pov-lookahead",
                                            double(pov.lookahead_ms));
                        float v = float(nl.value);
                        const auto e = f::SliderLine("Lookahead##pov-lookahead", &v,
                                                     0.f, 400.f, "%.0f ms", 78, 0,
                                                     f::Resets(120.f));
                        nl.value = v;
                        nl.active = e.active;
                        if (e.released || (e.changed && !e.active))
                            send_pov_core(pov.enabled, pov.amount, float(nl.value),
                                          pov.shot_lock, pov.shot_strength,
                                          pov.limit_deg);
                    }
                    k::VGap(10);
                    bool shot_lock = pov.shot_lock;
                    if (k::Checkbox("Shot lock##pov-shot-lock", &shot_lock,
                                    !pov.enabled || locked))
                        send_pov_core(pov.enabled, pov.amount, pov.lookahead_ms,
                                      shot_lock, pov.shot_strength, pov.limit_deg);
                    k::ItemTooltip("Keeps aim crisp on shots and quick flicks.");
                    k::VGap(8);
                    {
                        f::Greyed lock_off(!pov.enabled || !pov.shot_lock || locked);
                        auto& ns = d.number("Strength##pov-shot-str",
                                            double(pov.shot_strength) * 100.0);
                        float v = float(ns.value);
                        const auto e = f::SliderLine("Strength##pov-shot-str", &v, 0.f,
                                                     100.f, "%.0f%%", 78, 0,
                                                     f::Resets(80.f));
                        ns.value = v;
                        ns.active = e.active;
                        if (e.released || (e.changed && !e.active))
                            send_pov_core(pov.enabled, pov.amount, pov.lookahead_ms,
                                          pov.shot_lock, float(ns.value * 0.01),
                                          pov.limit_deg);
                    }
                    k::VGap(10);
                    k::Disclosure("Fine-tune##pov-fine-disc", &d.pov_smooth_fine_open);
                    if (d.pov_smooth_fine_open) {
                        auto pov_fine_slider = [&](const char* lbl, float cur,
                                                   float reset_pct, auto&& assign) {
                            k::VGap(6);
                            auto& nf = d.number(lbl, double(cur) * 100.0);
                            float v = float(nf.value);
                            const auto e = f::SliderLine(lbl, &v, 0.f, 100.f,
                                                         "%.0f%%", 78, 10,
                                                         f::Resets(reset_pct));
                            nf.value = v;
                            nf.active = e.active;
                            if (e.released || (e.changed && !e.active))
                                assign(float(nf.value * 0.01));
                        };
                        pov_fine_slider("Small jitter##pov-jitter", pov.small_jitter,
                                        50.f, [&](float val) {
                                            send_pov_fine(val, pov.flick_guard,
                                                          pov.steps, pov.landing,
                                                          pov.lean);
                                        });
                        pov_fine_slider("Flick guard##pov-flick", pov.flick_guard, 50.f,
                                        [&](float val) {
                                            send_pov_fine(pov.small_jitter, val,
                                                          pov.steps, pov.landing,
                                                          pov.lean);
                                        });
                        pov_fine_slider("Steps##pov-steps", pov.steps, 25.f,
                                        [&](float val) {
                                            send_pov_fine(pov.small_jitter,
                                                          pov.flick_guard, val,
                                                          pov.landing, pov.lean);
                                        });
                        pov_fine_slider("Landing##pov-landing", pov.landing, 25.f,
                                        [&](float val) {
                                            send_pov_fine(pov.small_jitter,
                                                          pov.flick_guard, pov.steps,
                                                          val, pov.lean);
                                        });
                        pov_fine_slider("Lean##pov-lean", pov.lean, 0.f, [&](float val) {
                            send_pov_fine(pov.small_jitter, pov.flick_guard, pov.steps,
                                          pov.landing, val);
                        });
                        k::VGap(6);
                        {
                            auto& nlim = d.number("Max angle##pov-limit",
                                                  double(pov.limit_deg));
                            float v = float(nlim.value);
                            const auto e = f::SliderLine("Max angle##pov-limit", &v,
                                                         0.f, 90.f, "%.0f\xC2\xB0", 78,
                                                         10, f::Resets(25.f));
                            nlim.value = v;
                            nlim.active = e.active;
                            if (e.released || (e.changed && !e.active))
                                send_pov_core(pov.enabled, pov.amount, pov.lookahead_ms,
                                              pov.shot_lock, pov.shot_strength,
                                              float(nlim.value));
                        }
                        k::VGap(8);
                        k::BeginRow(28, 6);
                        k::HGap(10);
                        if (k::Button("Reset##pov-reset", k::HUG, k::Btn::Quiet,
                                      locked) &&
                            !measuring)
                            d.send_pose(EditorAction::SetPovSmoothing,
                                        double(pov_smooth_wire::kOpReset), {});
                        k::EndRow();
                    }
                }
            } else if (d.follow_tab == 2) {
                const auto prj = editor_proj_follow_v2_config();
                auto send_proj_v2_slots = [&](std::uint32_t slot_mask, float blend_in,
                                              float blend_out, float hold_s,
                                              bool vfx_fallback) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SetProjectileFollowV2,
                                double(proj_follow_wire::kOpSetSlotsAndTiming),
                                {double(slot_mask & proj_follow_wire::kSlotAll),
                                 double(std::clamp(blend_in, 0.0f, 5.0f)),
                                 double(std::clamp(blend_out, 0.0f, 5.0f)),
                                 double(std::clamp(hold_s, 0.0f, 10.0f)),
                                 vfx_fallback ? 1.0 : 0.0});
                };
                auto send_proj_v2_aiming = [&](bool enabled, float ox, float oy, float oz,
                                               float fov, bool zoom_game, float blend_s) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SetProjectileFollowV2,
                                double(proj_follow_wire::kOpSetAiming),
                                {enabled ? 1.0 : 0.0,
                                 double(std::clamp(ox, -500.0f, 500.0f)),
                                 double(std::clamp(oy, -500.0f, 500.0f)),
                                 double(std::clamp(oz, -500.0f, 500.0f)),
                                 double(std::clamp(fov, 0.0f, 150.0f)),
                                 zoom_game ? 1.0 : 0.0,
                                 double(std::clamp(blend_s, 0.0f, 3.0f))});
                };
                auto send_proj_v3_framing = [&](bool allow_other, std::uint32_t angle_mode,
                                                float side_u) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SetProjectileFollowV2,
                                double(proj_follow_wire::kOpSetFramingV3),
                                {allow_other ? 1.0 : 0.0,
                                 double(angle_mode < proj_follow_wire::kAngleCount ? angle_mode : 0u),
                                 double(std::clamp(side_u, -400.0f, 400.0f))});
                };
                bool proj_on = kf.projectile_follow();
                auto send_proj = [&](bool on, bool ret_hero, float behind, float height,
                                     float ret_s) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SetKillFeedConfig, 11.0,
                                {on ? 1.0 : 0.0, ret_hero ? 1.0 : 0.0, double(behind),
                                 double(height), double(ret_s)});
                };
                const auto tel = editor_proj_follow_telemetry();
                k::BeginRow(18, 8);
                if (k::Checkbox("Track ability projectiles##follow-proj-mode", &proj_on,
                                locked))
                    send_proj(proj_on, kf.projectile_return_hero(), kf.proj_behind,
                              kf.proj_height, kf.proj_return_s);
                k::ItemTooltip("While following a hero, smoothly chases ability projectiles on "
                               "replay time (identical between preview and fixed-step export).");
                k::EndRow();
                k::VGap(6);
                char proj_status_buf[128]{};
                ImVec4 proj_status_col = t::text_dim;
                if (!s.follow_active || index < 0) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Pick a hero above, then press Preview or Play.");
                } else if (!proj_on) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Off: camera stays on the followed hero.");
                } else if (tel.active &&
                           (tel.phase == proj_follow_runtime::FollowPhase::BlendIn ||
                            tel.phase == proj_follow_runtime::FollowPhase::Following)) {
                    const char* tname = tel.tracked_name[0] ? tel.tracked_name : "projectile";
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Tracking: %s (%.0f u)", tname, tel.distance_hu);
                    proj_status_col = t::status_ready;
                } else if (tel.active &&
                           tel.phase == proj_follow_runtime::FollowPhase::HoldImpact) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Holding impact frame");
                    proj_status_col = t::status_ready;
                } else if (tel.active &&
                           tel.phase == proj_follow_runtime::FollowPhase::BlendOut) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Returning to hero camera");
                } else if (tel.active && tel.blocked_by_slot) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Nearby cast filtered by Slots above");
                    proj_status_col = t::status_busy;
                } else if (tel.active && tel.blocked_by_owner) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Ignored other hero cast (Followed hero only)");
                } else if (!s.playing) {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  "Armed: press Preview or Play to catch casts.");
                } else {
                    std::snprintf(proj_status_buf, sizeof(proj_status_buf),
                                  prj.allow_other_owners
                                      ? "Watching all nearby ability casts."
                                      : "Watching followed hero casts.");
                }
                k::Text(proj_status_buf, proj_status_col, k::Role::Small, 16);
                if (proj_on) {
                    k::VGap(10);
                    bool hero_only = !prj.allow_other_owners;
                    if (k::Checkbox("Followed hero only##proj-hero-only", &hero_only, locked))
                        send_proj_v3_framing(!hero_only, prj.camera_angle, prj.side_offset);
                    k::ItemTooltip("Only chase projectiles owned by the followed hero so nearby "
                                   "enemy or ally spam does not steal the camera.");
                    k::VGap(10);
                    const bool all_slots = (prj.slot_mask & proj_follow_wire::kSlotAll) ==
                                           proj_follow_wire::kSlotAll;
                    k::BeginRow(34, 10);
                    k::Label("Slots", 74);
                    const float sc = k::Scale();
                    const ImRect track_r = k::Place(0.0f, 34.0f);
                    const float track_w = (track_r.Max.x - track_r.Min.x) / sc;
                    if (!measuring) {
                        auto* tdl = ImGui::GetWindowDrawList();
                        tdl->AddRectFilled(track_r.Min, track_r.Max, t::U32(t::bg_field),
                                           6.0f * sc);
                        tdl->AddRect(track_r.Min, track_r.Max, t::U32(t::border_chip),
                                     6.0f * sc, 0, std::max(1.0f, sc));
                    }
                    k::EndRow();
                    k::VGap(-31);
                    k::BeginRow(28, 2);
                    k::HGap(87);
                    const float inner_w = std::max(136.0f, track_w - 6.0f);
                    const float all_w = 46.0f;
                    const float num_w = std::floor((inner_w - all_w - 8.0f) * 0.25f);
                    if (k::Tab("All##proj-slot-all", all_slots, all_w, locked))
                        send_proj_v2_slots(proj_follow_wire::kSlotAll, prj.blend_in_s,
                                           prj.blend_out_s, prj.hold_s,
                                           prj.particle_fallback);
                    for (int sl = 0; sl < 4; ++sl) {
                        const std::uint32_t bit = 1u << unsigned(sl);
                        const bool sel = !all_slots && (prj.slot_mask & bit) != 0u;
                        char slbl[24];
                        std::snprintf(slbl, sizeof(slbl), "%d##proj-slot-%d", sl + 1,
                                      sl + 1);
                        const float w = sl < 3 ? num_w : std::max(24.0f, inner_w - all_w - 3.0f * num_w - 8.0f);
                        if (k::Tab(slbl, sel, w, locked)) {
                            std::uint32_t next_mask =
                                all_slots ? bit : (prj.slot_mask ^ bit);
                            if ((next_mask & proj_follow_wire::kSlotAll) == 0u)
                                next_mask = proj_follow_wire::kSlotAll;
                            send_proj_v2_slots(next_mask, prj.blend_in_s, prj.blend_out_s,
                                               prj.hold_s, prj.particle_fallback);
                        }
                    }
                    k::EndRow();
                    k::VGap(10);
                    {
                        int angle_idx = int(prj.camera_angle < proj_follow_wire::kAngleCount
                                                ? prj.camera_angle
                                                : 0u);
                        static const char* const kAngleModes[3]{"Behind", "Side", "Front"};
                        k::BeginRow(34, 10);
                        k::Label("Angle", 74);
                        if (k::Segmented("##follow-proj-angle", &angle_idx, kAngleModes, 3, 0,
                                         locked))
                            send_proj_v3_framing(prj.allow_other_owners,
                                                 std::uint32_t(angle_idx), prj.side_offset);
                        k::EndRow();
                    }
                    k::VGap(10);
                    int impact_idx = kf.projectile_return_hero() ? 1 : 0;
                    static const char* const kImpactModes[2]{"Hold impact",
                                                             "Return to hero"};
                    k::BeginRow(34, 10);
                    k::Label("On impact", 74);
                    if (k::Segmented("##follow-proj-impact", &impact_idx, kImpactModes, 2,
                                     0, locked))
                        send_proj(true, impact_idx == 1, kf.proj_behind, kf.proj_height,
                                  kf.proj_return_s);
                    k::EndRow();
                    k::VGap(10);
                    {
                        std::vector<std::string> tgt_labels;
                        std::vector<std::uint32_t> tgt_ids;
                        tgt_labels.emplace_back("Auto (next cast)");
                        tgt_ids.push_back(0u);
                        int cur_ti = 0;
                        const std::uint32_t rc = std::min<std::uint32_t>(
                            tel.recent_count,
                            std::uint32_t(proj_follow_runtime::LiveTelemetry::kMaxRecent));
                        for (std::uint32_t ri = 0; ri < rc; ++ri) {
                            const auto& rp = tel.recent[ri];
                            if (!rp.entity_index)
                                continue;
                            char lbl[96];
                            std::snprintf(lbl, sizeof(lbl), "%s #%u%s",
                                          rp.name[0] ? rp.name : "projectile",
                                          rp.entity_index,
                                          rp.owned_by_hero ? " (Hero)" : "");
                            if (rp.entity_index == kf.proj_target)
                                cur_ti = int(tgt_labels.size());
                            tgt_labels.emplace_back(lbl);
                            tgt_ids.push_back(rp.entity_index);
                        }
                        if (kf.proj_target != 0u && cur_ti == 0) {
                            char lbl[64];
                            std::snprintf(lbl, sizeof(lbl), "Locked #%u", kf.proj_target);
                            cur_ti = int(tgt_labels.size());
                            tgt_labels.emplace_back(lbl);
                            tgt_ids.push_back(kf.proj_target);
                        }
                        std::vector<const char*> tgt_ptrs;
                        tgt_ptrs.reserve(tgt_labels.size());
                        for (const auto& s_l : tgt_labels)
                            tgt_ptrs.push_back(s_l.c_str());
                        k::BeginRow(34, 10);
                        k::Label("Target", 74);
                        const int next_t = f::Combo("##proj-target-lock", cur_ti, tgt_ptrs.data(),
                                                    int(tgt_ptrs.size()),
                                                    tgt_ptrs[std::size_t(cur_ti)], 0.0f, locked,
                                                    nullptr);
                        if (next_t >= 0 && next_t != cur_ti && !measuring)
                            d.send_pose(EditorAction::SetProjectileFollowV2,
                                        double(proj_follow_wire::kOpSetTargetAndBake),
                                        {double(tgt_ids[std::size_t(next_t)]), 0.0});
                        k::ItemTooltip("Lock onto a specific detected projectile from this "
                                       "replay or keep Auto to catch the next cast.");
                        k::EndRow();
                    }
                    k::VGap(10);
                    k::Disclosure("Timing & framing##proj-tuning-disc",
                                  &d.proj_tuning_open);
                    if (d.proj_tuning_open) {
                        k::VGap(8);
                        {
                            auto& nbi = d.number("Blend in##proj-blend-in",
                                                 double(prj.blend_in_s));
                            float v = float(nbi.value);
                            const auto e = f::SliderLine("Blend in##proj-blend-in", &v,
                                                         0.f, 2.0f, "%.2f s", 74, 10,
                                                         f::Resets(0.25f));
                            nbi.value = v;
                            nbi.active = e.active;
                            if (e.released || (e.changed && !e.active))
                                send_proj_v2_slots(prj.slot_mask, float(nbi.value),
                                                   prj.blend_out_s, prj.hold_s,
                                                   prj.particle_fallback);
                        }
                        k::VGap(6);
                        {
                            auto& nbo = d.number("Blend out##proj-blend-out",
                                                 double(prj.blend_out_s));
                            float v = float(nbo.value);
                            const auto e = f::SliderLine("Blend out##proj-blend-out", &v,
                                                         0.f, 2.0f, "%.2f s", 74, 10,
                                                         f::Resets(0.35f));
                            nbo.value = v;
                            nbo.active = e.active;
                            if (e.released || (e.changed && !e.active))
                                send_proj_v2_slots(prj.slot_mask, prj.blend_in_s,
                                                   float(nbo.value), prj.hold_s,
                                                   prj.particle_fallback);
                        }
                        k::VGap(6);
                        {
                            auto& nho = d.number("Hold##proj-hold", double(prj.hold_s));
                            float v = float(nho.value);
                            const auto e = f::SliderLine("Hold##proj-hold", &v, 0.f, 5.0f,
                                                         "%.2f s", 74, 10,
                                                         f::Resets(0.50f));
                            nho.value = v;
                            nho.active = e.active;
                            if (e.released || (e.changed && !e.active))
                                send_proj_v2_slots(prj.slot_mask, prj.blend_in_s,
                                                   prj.blend_out_s, float(nho.value),
                                                   prj.particle_fallback);
                        }
                        k::VGap(6);
                        {
                            auto& nb =
                                d.number("Distance##proj-behind", double(kf.proj_behind));
                            float p_behind = float(nb.value);
                            const auto b_e = f::SliderLine("Distance##proj-behind",
                                                           &p_behind, 24.f, 600.f, "%.0f u",
                                                           74, 10, f::Resets(120.f));
                            nb.value = p_behind;
                            nb.active = b_e.active;
                            if (b_e.released || (b_e.changed && !b_e.active))
                                send_proj(true, kf.projectile_return_hero(),
                                          float(nb.value), kf.proj_height,
                                          kf.proj_return_s);
                            k::ItemTooltip("Camera distance from the projectile.");
                        }
                        k::VGap(6);
                        {
                            auto& nh =
                                d.number("Height##proj-height", double(kf.proj_height));
                            float p_height = float(nh.value);
                            const auto h_e = f::SliderLine("Height##proj-height",
                                                           &p_height, -120.f, 200.f,
                                                           "%.0f u", 74, 10,
                                                           f::Resets(32.f));
                            nh.value = p_height;
                            nh.active = h_e.active;
                            if (h_e.released || (h_e.changed && !h_e.active))
                                send_proj(true, kf.projectile_return_hero(), kf.proj_behind,
                                          float(nh.value), kf.proj_return_s);
                        }
                        k::VGap(6);
                        {
                            auto& ns = d.number("Side##proj-side", double(prj.side_offset));
                            float p_side = float(ns.value);
                            const auto s_e = f::SliderLine("Side##proj-side", &p_side,
                                                           -250.f, 250.f, "%+.0f u", 74, 10,
                                                           f::Resets(0.f));
                            ns.value = p_side;
                            ns.active = s_e.active;
                            if (s_e.released || (s_e.changed && !s_e.active))
                                send_proj_v3_framing(prj.allow_other_owners, prj.camera_angle,
                                                     float(ns.value));
                            k::ItemTooltip("Horizontal offset left or right of the projectile.");
                        }
                        k::VGap(8);
                        bool vfx_fb = prj.particle_fallback;
                        k::BeginRow(18, 8);
                        k::HGap(10);
                        if (k::Checkbox("Include instant & beam casts##proj-vfx-fallback",
                                        &vfx_fb, locked))
                            send_proj_v2_slots(prj.slot_mask, prj.blend_in_s,
                                               prj.blend_out_s, prj.hold_s, vfx_fb);
                        k::ItemTooltip("Tracks abilities that spawn particle effects without "
                                       "a physical projectile.");
                        k::EndRow();
                    }
                }
                if (s.follow_active) {
                    k::VGap(10);
                    if (k::Button("Bake POV to camera path##proj-bake-path", 0,
                                  k::Btn::Secondary, locked || s.playing) &&
                        !measuring)
                        d.send_pose(EditorAction::SetProjectileFollowV2,
                                    double(proj_follow_wire::kOpSetTargetAndBake),
                                    {double(kf.proj_target), 1.0});
                    k::ItemTooltip("Converts this Player POV and projectile chase into "
                                   "editable spline keyframes you can tweak in Curves.");
                }
                k::VGap(12);
                k::Divider();
                k::VGap(12);
                bool ads_on = prj.attach_aiming;
                if (k::Checkbox("Aiming (ADS) framing##proj-ads-on", &ads_on, locked))
                    send_proj_v2_aiming(ads_on, prj.aiming_offset[0],
                                        prj.aiming_offset[1], prj.aiming_offset[2],
                                        prj.aiming_fov, prj.aiming_zoom_game,
                                        prj.aiming_blend_s);
                if (prj.attach_aiming) {
                    f::Greyed ads_off(locked);
                    k::VGap(8);
                    k::Label("Offset");
                    k::VGap(4);
                    k::BeginRow(30, 6);
                    static constexpr const char* kAdsAxes[3]{"X", "Y", "Z"};
                    const ImVec4 ads_tints[3]{t::curve_x, t::curve_y, t::curve_z};
                    const float field_w =
                        std::floor((k::Avail() - 3.0f * 12.0f - 5.0f * 6.0f) / 3.0f);
                    for (int ax = 0; ax < 3; ++ax) {
                        k::Text(kAdsAxes[ax], ads_tints[ax], k::Role::Body, 30.0f,
                                12.0f, k::Align::Center);
                        char aid[32];
                        std::snprintf(aid, sizeof(aid), "##proj-ads-off-%d", ax);
                        auto& no = d.number(aid, double(prj.aiming_offset[ax]));
                        const auto oe = f::DragField(aid, &no.value, 1.0, 0.0, field_w,
                                                     locked, 1.0);
                        no.active = oe.active;
                        if (oe.released && !measuring) {
                            float o3[3]{prj.aiming_offset[0], prj.aiming_offset[1],
                                        prj.aiming_offset[2]};
                            o3[ax] = float(std::clamp(no.value, -500.0, 500.0));
                            send_proj_v2_aiming(prj.attach_aiming, o3[0], o3[1], o3[2],
                                                prj.aiming_fov, prj.aiming_zoom_game,
                                                prj.aiming_blend_s);
                        }
                    }
                    k::EndRow();
                    k::VGap(6);
                    {
                        auto& nfov =
                            d.number("FOV##proj-ads-fov", double(prj.aiming_fov));
                        float v = float(nfov.value);
                        const auto e = f::SliderLine("FOV##proj-ads-fov", &v, 0.f,
                                                     130.f, "%.0f\xC2\xB0", 74, 0,
                                                     f::Resets(0.f));
                        nfov.value = v;
                        nfov.active = e.active;
                        if (e.released || (e.changed && !e.active))
                            send_proj_v2_aiming(
                                prj.attach_aiming, prj.aiming_offset[0],
                                prj.aiming_offset[1], prj.aiming_offset[2],
                                float(nfov.value), prj.aiming_zoom_game,
                                prj.aiming_blend_s);
                        k::ItemTooltip("0 follows the game zoom FOV.");
                    }
                    k::VGap(6);
                    {
                        auto& nbl = d.number("Blend##proj-ads-blend",
                                             double(prj.aiming_blend_s));
                        float v = float(nbl.value);
                        const auto e = f::SliderLine("Blend##proj-ads-blend", &v, 0.f,
                                                     1.5f, "%.2f s", 74, 0,
                                                     f::Resets(0.18f));
                        nbl.value = v;
                        nbl.active = e.active;
                        if (e.released || (e.changed && !e.active))
                            send_proj_v2_aiming(
                                prj.attach_aiming, prj.aiming_offset[0],
                                prj.aiming_offset[1], prj.aiming_offset[2],
                                prj.aiming_fov, prj.aiming_zoom_game,
                                float(nbl.value));
                    }
                }
            } else {
                f::Greyed inert(off);
                int rig_idx = d.follow_custom ? 1 : 0;
                static const char* const kRigKinds[2]{"Stock hero", "Custom"};
                k::BeginRow(34, 10);
                k::Label("Camera", 74);
                if (k::Segmented("##follow-rig-kind", &rig_idx, kRigKinds, 2, 0, off)) {
                    d.follow_custom = (rig_idx == 1);
                    send_follow_live();
                }
                k::ItemTooltip("Stock hero uses Deadlock's native per-hero camera and tracks "
                               "movement, slides and abilities naturally. Custom overrides "
                               "distance, shoulder and height live.");
                k::EndRow();
                k::VGap(10);
                {
                    bool steady_ui = d.follow_custom || d.follow_steady;
                    f::Inert steady_inert(off || d.follow_custom);
                    if (k::Checkbox("Steady crouch / slide##follow-steady", &steady_ui)) {
                        d.follow_steady = steady_ui;
                        send_follow_live();
                    }
                    k::ItemTooltip("Lock the vertical camera pivot during crouches and slides so "
                                   "the shot does not dip (always on for Custom offset).");
                }
                k::VGap(12);
                const char* labels[]{"Distance", "Shoulder", "Height"};
                bool offset_committed = false;
                for (int i = 0; i < 3; ++i) {
                    const auto edit = f::SliderLine(
                        labels[i], &d.follow[i], i ? -150.f : 0.f, i ? 150.f : 400.f, "%.0f", 74, 0,
                        f::Resets(i == 0 ? 135.f : i == 1 ? 34.f : 0.f));
                    if (edit.changed)
                        d.follow_custom = true;
                    if (edit.released || (edit.changed && !edit.active))
                        offset_committed = true;
                    if (i < 2)
                        k::VGap(10);
                }
                if (offset_committed && !off)
                    send_follow_live();
            }
            if (s.follow_active && !s.attach_preview) {
                k::VGap(14);
                k::Divider();
                k::VGap(12);
                const auto fws = editor_demo_workspace_snapshot();
                EditorLiteReplayInfo finfo{};
                const bool have_finfo = editor_lite_replay_info(finfo);
                const bool have_range = fws && fws->available() && fws->complete() && fws->range_ok() &&
                                        have_finfo && finfo.tick_rate > 1.0;
                char pov_range_line[80]{};
                if (have_range) {
                    const double secs = double(fws->range_ticks > 0 ? fws->range_ticks
                                                                    : (fws->out_tick - fws->in_tick)) /
                                        finfo.tick_rate;
                    std::snprintf(pov_range_line, sizeof(pov_range_line),
                                  "POV take \xC2\xB7 In/Out %.1f s", secs);
                } else {
                    std::snprintf(pov_range_line, sizeof(pov_range_line),
                                  "POV take \xC2\xB7 %.1f s from playhead", s.pov_duration);
                }
                const bool f_recording =
                    rec.state == video::State::starting || rec.state == video::State::recording;
                const bool f_finishing = rec.state == video::State::finalizing;
                k::BeginRow(18, 6);
                k::Text(pov_range_line, t::text_dim, k::Role::Small, 18);
                k::EndRow();
                k::VGap(8);
                k::BeginRow(32, 6);
                if (k::Button("In##follow-set-in", 40.0f, k::Btn::Secondary,
                              !have_finfo || locked) &&
                    have_finfo && !measuring)
                    d.send(EditorAction::SetLoopIn, double(s.tick));
                k::ItemTooltip("Set replay In point ([) at current tick.");
                if (k::Button("Out##follow-set-out", 46.0f, k::Btn::Secondary,
                              !have_finfo || locked) &&
                    have_finfo && !measuring)
                    d.send(EditorAction::SetLoopOut, double(s.tick));
                k::ItemTooltip("Set replay Out point (]) at current tick.");
                if (k::Button("Preview##follow-pov-prev", 76.0f, k::Btn::Secondary,
                              locked || s.playing || f_recording || f_finishing) &&
                    !measuring) {
                    d.send(EditorAction::PlayPath, 1.0);
                }
                k::ItemTooltip("Preview this Player POV segment with smoothing and projectile follow.");
                if (k::Button(f_recording ? "Stop##follow-pov-rec" : "Record POV##follow-pov-rec",
                              0.0f, k::Btn::Primary,
                              f_finishing || (!f_recording && (locked || s.playing))) &&
                    !measuring) {
                    d.send(f_recording ? EditorAction::StopVideo : EditorAction::StartVideo,
                           f_recording ? 0.0 : 1.0);
                }
                k::EndRow();
            }
        }
        break;
    }
    case Sec::FollowRig: {
        // Folded cleanly into Sec::FollowPlayer (Offset tab); kept only for backward layout stability.
        break;
    }
    case Sec::BoneCamera: {
        f::Greyed dim(!live, !visual_live);
        if (s.stage) {
            if (draw_kara_section_header(
                    d, sec, section_idx, "Bone camera",
                    "Choose a Stage hero and joint, then append a bone-riding camera segment.",
                    nullptr, floating, measuring)) {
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
                k::VGap(15);
                if (!has_heroes) {
                    k::Notice("Place a hero from + Library to attach a Stage bone camera.");
                } else {
                    k::BeginRow(34, 10);
                    k::Label("Target", 48);
                    const int prev_h = sb.stage_bone_cam_hero_idx;
                    const int hres = k::JoinedStepper("##stage-bone-hero", &sb.stage_bone_cam_hero_idx,
                                                      hero_names.data(), int(hero_names.size()), 0,
                                                      locked);
                    if (hres == 1 || hres == -1 || hres == 2) {
                        if (hres == -1 && hero_names.size() > 1)
                            sb.stage_bone_cam_hero_idx =
                                (sb.stage_bone_cam_hero_idx + int(hero_names.size()) - 1) %
                                int(hero_names.size());
                        else if (hres == 2 && hero_names.size() > 1)
                            sb.stage_bone_cam_hero_idx =
                                (sb.stage_bone_cam_hero_idx + 1) % int(hero_names.size());
                        if (sb.stage_bone_cam_hero_idx != prev_h &&
                            sb.stage_cam_bone_uid !=
                                hero_uids[std::size_t(sb.stage_bone_cam_hero_idx)]) {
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
                        std::snprintf(closed_pt, sizeof(closed_pt), "Bone: %s",
                                      sb.stage_cam_bone_name);
                    else if (sb.stage_bone_cam_point == 1)
                        std::snprintf(closed_pt, sizeof(closed_pt), "Weapon");
                    else
                        std::snprintf(closed_pt, sizeof(closed_pt), "Eyes");
                    k::BeginRow(34, 10);
                    k::Label("Point", 48);
                    const ImVec2 pt_anchor = ImGui::GetCursorScreenPos();
                    const int picked_pt = f::Combo("##stage-bone-point", sb.stage_bone_cam_point,
                                                   pts, 3, closed_pt, 0, locked);
                    if (picked_pt >= 0 && !measuring) {
                        if (picked_pt == 2)
                            open_bone_picker_popover(sb,
                                                     SandboxUiState::BonePickerMode::StageBoneCamera,
                                                     hero_uid, hero_scene_idx, hero_scene_idx,
                                                     pt_anchor);
                        else
                            sb.stage_bone_cam_point = picked_pt;
                    }
                    k::EndRow();
                    k::VGap(10);
                    k::BeginRow(34, 10);
                    k::Label("Duration", 56);
                    auto& dur_num = d.number("##stage-bone-dur", sb.stage_bone_cam_duration);
                    const auto de = f::DragField("##stage-bone-dur", &dur_num.value, 0.1, 3.0,
                                                 96.0f, locked, 0.1);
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
                            const std::size_t n =
                                std::min(rinfo->names.size(), rinfo->world_origins.size() / 3);
                            const float root_z = scene_ptr->items[hero_scene_idx].position[2];
                            for (std::size_t bi = 0;
                                 bi < n && sb.stage_bone_cam_point == 2 && sb.stage_cam_bone_key != 0;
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
                    k::ItemTooltip(
                        "Samples bone-following camera keyframes across the duration and appends "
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
            }
            break;
        }
        if (draw_kara_section_header(
                d, sec, section_idx, "Bone camera",
                "Choose a player, pick an attachment point, then frame the camera.", nullptr,
                floating, measuring)) {
            k::VGap(15);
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
            const ImTextureID target_icon =
                target_in_roster
                    ? k::HeroPortraitTexture(roster.players[s.attach_target_index].model_path)
                    : (ImTextureID)0;
            k::BeginRow(34, 10);
            k::Label("Target", 48);
            const int tres = k::JoinedStepper("##attach-player", &target, items.data(),
                                              int(items.size()), 0, !attach_ok, target_icon,
                                              !attach_ok, !attach_ok);
            if (tres == 1)
                d.send(target ? EditorAction::SetAttachTarget : EditorAction::AttachReset,
                       target ? target - 1 : 0);
            else if (tres == -1)
                d.send(EditorAction::AttachCycleTarget, -1);
            else if (tres == 2)
                d.send(EditorAction::AttachCycleTarget, 1);
            k::EndRow();
            if (!attach_ok) {
                k::VGap(10);
                k::Notice("Waiting for replay camera schema fields...");
            } else if (roster_ok && roster.count == 0) {
                k::VGap(10);
                k::Notice("No heroes available at this tick. Scrub forward into the match to pick a target.");
            }
            k::VGap(10);
            const char* points[]{"Eyes", "Weapon", "Bone Picker..."};
            const char* closed = s.attach_point == 2   ? (s.attach_bone[0] ? s.attach_bone : "Bone")
                                 : s.attach_point == 1 ? "Weapon"
                                                       : "Eyes";
            const bool point_disabled =
                !attach_ok || !s.attach_selected || s.playing || s.attach_preview;
            k::BeginRow(34, 10);
            k::Label("Point", 48);
            int point =
                f::Combo("##attach-point", s.attach_point, points, 3, closed, 0, point_disabled);
            if (point >= 0)
                d.send(point == 2 ? EditorAction::OpenBonePicker : EditorAction::SetAttachPoint,
                       point == 2 ? 0 : point);
            k::EndRow();
            if (attach_ok && !s.attach_selected) {
                k::ItemTooltip("Choose a player above first, then pick Eyes, Weapon, or Bone Picker.");
            } else if (s.attach_point == 2) {
                k::ItemTooltip(s.attach_bone[0] ? s.attach_bone : "Choose a bone");
            }
            k::VGap(15);
            const bool attach_ready = attach_ok && s.attach_selected &&
                                      (s.manual_active || (s.follow_active && s.paused)) &&
                                      !s.playing;
            const bool snap_ready = attach_ok && s.attach_selected && s.manual_active &&
                                    !s.attach_preview && s.paused && !s.playing;
            {
                const float snap_w = std::ceil(k::TextWidth("Snap") + 28.0f);
                const float reset_w = std::ceil(k::TextWidth("Reset") + 40.0f);
                k::BeginRow(34, 8);
                button(s.attach_preview ? "Detach" : "Attach here", EditorAction::AttachPreview,
                       -(snap_w + reset_w + 16.0f), s.attach_preview ? 0 : 1, !attach_ready,
                       s.attach_preview ? k::Btn::Secondary : k::Btn::Primary);
                k::ItemTooltip(!s.attach_selected
                                   ? "Select a player above first."
                                   : (s.attach_preview
                                          ? "Return to free camera."
                                          : "Attach camera to this player (auto-pauses replay if running)."));
                button("Snap", EditorAction::AttachSnap, snap_w, 0, !snap_ready, k::Btn::Secondary);
                k::ItemTooltip("Match offsets to your current free camera view (while paused).");
                if (kara_icon_btn("Reset", "Reset", 0, reset_w, k::Btn::Secondary, !attach_ok))
                    d.send(EditorAction::AttachReset, 0);
                k::EndRow();
            }
        }
        break;
    }
    case Sec::BoneFrame: {
        f::Greyed dim(!live, !visual_live);
        if (s.stage) {
            if (draw_kara_section_header(d, sec, section_idx, "Frame the camera",
                                         "Drag to adjust; double-click a value to type.", nullptr,
                                         floating, measuring)) {
                auto& sb = d.sandbox;
                const auto scene_ptr = editor_scene_sandbox_snapshot();
                bool has_heroes = false;
                if (scene_ptr) {
                    const unsigned sc_count =
                        std::min<unsigned>(scene_ptr->count, unsigned(scene_sandbox::kMaxItems));
                    for (unsigned idx = 0; idx < sc_count; ++idx) {
                        if (scene_ptr->items[idx].uid && scene_ptr->items[idx].rig()) {
                            has_heroes = true;
                            break;
                        }
                    }
                }
                k::VGap(15);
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
            break;
        }
        if (draw_kara_section_header(d, sec, section_idx, "Frame the camera",
                                     "Drag to adjust; double-click a value to type.", nullptr,
                                     floating, measuring)) {
            k::VGap(15);
            const bool attach_ok = s.attach_available && !s.stage;
            f::Greyed inert(!attach_ok);
            const bool aim_off = !s.attach_selected || !s.attach_point || !s.paused || s.playing ||
                                 s.attach_preview || s.bone_picker || locked || !list_ok ||
                                 s.selected_camera >= list.total;
            bool aim = s.attach_lock_vertical_aim;
            if (k::Checkbox("Lock vertical aim", &aim, aim_off)) {
                d.send_pose(EditorAction::SetAttachVerticalAimLock, aim ? 1 : 0,
                            {list.revision, s.selected_camera});
            }
            k::ItemTooltip("Follow the player without tilting with aim. Detach, change this "
                           "setting, then Attach here again to keep your view.");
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
                auto e = f::SliderLine(axes[i], &v, -range, range, i < 3 ? "%.2f" : "%.1f",
                                       74 - indent, indent, opt);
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
            k::VGap(10);
            if (d.rotation) {
                offset(4, 14);
                k::VGap(10);
                offset(5, 14);
                k::VGap(10);
                {
                    auto& bn = d.number("Blend in", s.source_blend);
                    float bv = float(bn.value);
                    auto be = f::SliderLine("Blend in", &bv, 0, 10, "%.2f s", 60, 14,
                                            f::Opts(f::Map::Log1p));
                    bn.value = bv;
                    d.finish(bn, be, EditorAction::SetSourceBlend);
                }
                k::VGap(10);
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
                auto se = f::SliderLine("Smooth", &sv, 0, 1, "%.2f s", 74, 0);
                sn.value = sv;
                d.finish(sn, se, EditorAction::SetAttachSmoothing);
            }
            k::ItemTooltip("Smooth gimbal follow for bone motion, aim turns, and replay "
                           "micro-skips. 0.00 s locks tightly to the bone.");
            k::VGap(15);
            {
                std::string da_badge;
                if (s.attach_dead_eyes_ragdoll)
                    da_badge = "Ragdoll";
                else if (s.attach_dead_eyes_hold)
                    da_badge = "Hold";
                if (s.attach_free_aim) {
                    if (!da_badge.empty())
                        da_badge += " \xC2\xB7 ";
                    da_badge += "Free aim";
                }
                if (da_badge.empty())
                    da_badge = "Off";
                disclosure_badge("Death & aim##attach-death-aim", &d.death_aim, da_badge.c_str());
                if (d.death_aim) {
                    const bool de_off = !s.attach_selected || s.playing || s.bone_picker ||
                                        locked || !list_ok || s.selected_camera >= list.total;
                    static const char* const kDeathModes[3]{"Stop shot", "Hold eyes",
                                                            "Follow ragdoll"};
                    const int de_cur = s.attach_dead_eyes_ragdoll ? 2
                                       : s.attach_dead_eyes_hold  ? 1
                                                                  : 0;
                    k::VGap(10);
                    k::BeginRow(34, 10);
                    k::HGap(14);
                    k::Label("On death", 60);
                    const int de_next = f::Combo("##attach-dead-eyes", de_cur, kDeathModes, 3,
                                                 kDeathModes[de_cur], 0.0f, de_off, nullptr);
                    if (de_next >= 0 && de_next != de_cur)
                        d.send_pose(EditorAction::SetAttachDeadEyes, 0.0, {double(de_next)});
                    k::ItemTooltip("Dead Eyes: Hold freezes at the hero's last pose on death/"
                                   "respawn; Follow ragdoll tracks the falling head without "
                                   "teleporting to spawn.");
                    k::EndRow();
                    k::VGap(10);
                    k::BeginRow(18, 0);
                    k::HGap(14);
                    bool free_aim = s.attach_free_aim;
                    if (k::Checkbox("Free aim (Dead Eyes)##attach-free-aim", &free_aim, de_off))
                        d.send_pose(EditorAction::SetAttachDeadEyes, 1.0,
                                    {free_aim ? 1.0 : 0.0});
                    k::ItemTooltip("Ride the target's eye position while Dolly's authored camera "
                                   "orientation controls where you look.");
                    k::EndRow();
                }
            }
            k::VGap(15);
            k::Disclosure("Model visibility", &d.visibility);
            if (d.visibility) {
                k::VGap(10);
                k::BeginRow(18, 0);
                k::HGap(14);
                bool hide = s.attach_hide;
                if (k::Checkbox("Hide this hero", &hide))
                    d.send(EditorAction::SetAttachHide,
                           (hide ? 1 : 0) | (s.attach_auto_clearance ? 2 : 0));
                k::EndRow();
                k::VGap(10);
                k::BeginRow(18, 8);
                k::HGap(14);
                k::Label("Visible-model spacing");
                k::InfoIcon("Automatic clearance is experimental; animated arms or clothing may "
                            "cross the view.");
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
        break;
    }
    case Sec::LookCitadel: {
        f::Greyed dim(!live, !visual_live);
        if (draw_kara_section_header(d, sec, section_idx, "Citadel DOF",
                                     "Changes save to Effects at the playhead.", nullptr, floating,
                                     measuring)) {
            k::VGap(15);
            f::Greyed off(!s.citadel_dof_available || !s.paused || s.playing || !s.camera_count);
            bool cit_on = s.citadel_dof_enabled;
            if (k::Checkbox("Enable Citadel DOF##citadel", &cit_on)) {
                d.send(EditorAction::SetCitadelDofEnabled, cit_on ? 1 : 0);
            }
            k::VGap(15);
            {
                f::Greyed cit_fields(!s.citadel_dof_enabled);
                {
                    auto& sn = d.number("Sensor size", s.citadel_dof_sensor);
                    float sv = float(sn.value);
                    auto se =
                        f::SliderLine("Sensor size", &sv, .5f, 3.f, "%.2f", 106, 0, f::Resets(1));
                    sn.value = sv;
                    d.finish(sn, se, EditorAction::SetCitadelDofSensorSize);
                }
                k::VGap(15);
                {
                    auto& fn = d.number("Focus distance###focus", s.citadel_dof_focus);
                    float fv = float(fn.value);
                    auto fe = f::SliderLine("Focus distance###focus", &fv, 0.f, 10000.f, "%.0f in",
                                            106, 0, f::Resets(200, f::Map::Log1p));
                    fn.value = fv;
                    d.finish(fn, fe, EditorAction::SetCitadelDofFocusDistance);
                }
                draw_focus_target(d);
            }
        }
        break;
    }
    case Sec::LookOpticalDof: {
        f::Greyed dim(!live, !visual_live);
        const std::string badge = optical_dof_summary();
        if (draw_kara_section_header(
                d, sec, section_idx, "Optical DOF (HDR)",
                "Pre-tonemap 5-stage scene-linear Optical DOF with Pull-Push hole fill and "
                "polygonal HDR bokeh. Suppresses engine DOF while active.",
                badge.c_str(), floating, measuring)) {
            k::VGap(15);
            draw_post_fx_optical_dof(d, s, locked);
        }
        break;
    }
    case Sec::LookLensGrain: {
        f::Greyed dim(!live, !visual_live);
        post_fx::Settings pfx{};
        post_fx_runtime::panel_settings(pfx);
        post_fx::OpticsSettings opt{};
        post_fx_runtime::panel_optics(opt);
        const std::string badge =
            sec.collapsed[section_idx] ? lens_grain_summary(pfx, opt) : "Skipped on plates";
        if (draw_kara_section_header(
                d, sec, section_idx, "Lens & grain",
                "Drawn on the Color take and the live view; skipped on clean plates, Players, "
                "Effects, Depth and the Sky layer.",
                badge.c_str(), floating, measuring)) {
            k::VGap(15);
            draw_post_fx_lens_grain(d, s, locked);
        }
        break;
    }
    case Sec::LookParticles: {
        f::Greyed dim(!live, !visual_live);
        if (draw_kara_section_header(d, sec, section_idx, "Particles",
                                     "Follows the rendered camera and game time.", nullptr,
                                     floating, measuring)) {
            static constexpr int kPresetIds[3]{0, 5, 7};
            static const char* const kPresetLabels[3]{"Confetti", "Frozen flakes", "Crystals"};
            int preset_idx = 0;
            for (int i = 0; i < 3; ++i)
                if (kPresetIds[i] == s.confetti_preset)
                    preset_idx = i;
            k::VGap(15);
            check("Enable particles", s.confetti_enabled, EditorAction::SetConfettiEnabled);
            if (!measuring)
                ambient_particles_rect_ = last_item_rect();
            k::VGap(15);
            if (k::Segmented("##particle-preset", &preset_idx, kPresetLabels, 3, 0))
                d.send(EditorAction::SetParticlePreset, kPresetIds[preset_idx]);
            k::VGap(15);
            {
                f::Greyed off(!s.confetti_enabled);
                {
                    auto& hn = d.number("Height###particle-height", s.confetti_spawn_height);
                    float hv = float(hn.value);
                    auto he = f::SliderLine("Height###particle-height", &hv, 100, 1500, "%.0f u",
                                            86, 0);
                    hn.value = hv;
                    d.finish(hn, he, EditorAction::SetConfettiSpawnHeight);
                }
                k::VGap(15);
                {
                    auto& in = d.number("Intensity###particle-intensity", s.confetti_intensity);
                    float iv = float(in.value);
                    auto ie = f::SliderLine("Intensity###particle-intensity", &iv, .25f, 3.f,
                                            "%.2fx", 86, 0, f::Resets(1, f::Map::Log));
                    in.value = iv;
                    d.finish(in, ie, EditorAction::SetParticleIntensity);
                }
                k::VGap(15);
                check("Despawn on ground", s.confetti_despawn_on_ground,
                      EditorAction::SetConfettiDespawnOnGround);
            }
        }
        break;
    }
    case Sec::LookScene: {
        f::Greyed dim(!live, !visual_live);
        if (draw_kara_section_header(d, sec, section_idx, "Scene appearance", nullptr, nullptr,
                                     floating, measuring)) {
            k::VGap(15);
            auto scene_toggle = [&](const char* label, bool value, EditorAction action, bool off) {
                if (k::Checkbox(label, &value, off))
                    d.send(action);
            };
            scene_toggle("Hide Citadel glow", (s.scene_appearance_flags & 1) != 0,
                         EditorAction::ToggleCitadelGlow, s.playing || locked);
            k::ItemTooltip("Hide hero, trooper, boss and health-bar glow together.");
            k::VGap(12);
            scene_toggle("Overhead health bars & names", (s.scene_appearance_flags & 2) == 0,
                         EditorAction::ToggleHealthbars, s.playing || locked);
            k::ItemTooltip("Solely show or hide floating overhead health bars and player names, "
                           "independent of Game HUD. Auxiliary export plates always stay clean.");
            k::VGap(12);
            scene_toggle("Near player opacity fix", (s.scene_appearance_flags & 4) != 0,
                         EditorAction::NearPlayerOpacityFix, s.playing || locked);
            k::ItemTooltip("Force full opacity on near-player camera fades; uncheck to restore original fade values.");
            k::VGap(14);
            button("Clear stuck effects", EditorAction::DestroyRagdolls, 0, 0,
                   s.playing || locked);
            stage_map_events_rect_ = ImVec4();
            if (s.stage) {
                k::VGap(12);
                const double now_s = ImGui::GetTime();
                const bool published = (s.scene_appearance_flags & 8) != 0;
                if (now_s >= stage_map_events_pending_until_ ||
                    published == stage_map_events_pending_value_)
                    stage_map_events_pending_until_ = 0;
                bool paused =
                    stage_map_events_pending_until_ ? stage_map_events_pending_value_ : published;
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
            k::VGap(12);
            k::Disclosure("Exposure & culling##look-exp", &d.look_exp_open);
            if (d.look_exp_open) {
                k::VGap(10);
                k::BeginRow(18, 0);
                k::HGap(14);
                scene_toggle("No pop-in (draw distance)", (s.scene_appearance_flags & 16) != 0,
                             EditorAction::ToggleNoPopIn, s.playing || locked);
                k::ItemTooltip("Disable prop fade/size-cull pop-in during cinematics; uncheck to restore original CVARs.");
                k::EndRow();
                k::VGap(10);
                k::BeginRow(18, 0);
                k::HGap(14);
                scene_toggle("Lock auto-exposure", (s.scene_appearance_flags & 32) != 0,
                             EditorAction::ToggleAutoExposureLock, s.playing || locked);
                k::ItemTooltip("Freeze tonemap auto-exposure adaptation (mat_tonemap_force_rate 0); uncheck to restore.");
                k::EndRow();
                k::VGap(10);
                {
                    const bool exp_off = s.playing || locked;
                    const bool pinned =
                        (s.scene_appearance_flags & 64) != 0 && s.exposure_pin >= 0.1;
                    auto& n = d.number("Exposure###look-exp-pin", pinned ? s.exposure_pin : 1.0);
                    float pin_v = float(n.value);
                    f::SliderOpts exp_opts = f::Resets(0.0f, exp_off);
                    exp_opts.Hard(0.0f, 4.0f);
                    exp_opts.typeFmt = "%.2f";
                    const auto edit = f::SliderLine("Exposure###look-exp-pin", &pin_v, 0.1f, 4.0f,
                                                    (pinned || n.active) ? "%.2fx" : "Auto", 64.0f,
                                                    14.0f, exp_opts);
                    n.value = pin_v;
                    n.active = edit.active;
                    if (edit.released) {
                        const double send_v =
                            pin_v < 0.1f ? 0.0 : std::clamp(double(pin_v), 0.1, 4.0);
                        if (d.send(EditorAction::SetExposurePin, send_v))
                            n.pending_until = ImGui::GetTime() + 1.0;
                    }
                    exposure_pin_rect_ = last_item_rect();
                    k::ItemTooltip("Pin manual exposure scale (mat_tonemap_force_scale). Right-click to return to Auto.");
                }
            } else {
                exposure_pin_rect_ = ImVec4();
            }
        }
        break;
    }
    case Sec::LookColorFilm: {
        f::Greyed dim(!live, !visual_live);
        post_fx::Settings pfx{};
        post_fx_runtime::panel_settings(pfx);
        const std::string badge =
            sec.collapsed[section_idx] ? color_film_summary(pfx) : "Color & stills";
        if (draw_kara_section_header(
                d, sec, section_idx, "Color & film",
                "Graded into the Color video and screenshots. Clean plates, Players, Effects, "
                "Depth and the Sky layer stay ungraded.",
                badge.c_str(), floating, measuring)) {
            k::VGap(15);
            draw_post_fx_color_film(d, s, locked);
        }
        break;
    }
    case Sec::LookHeroShader: {
        f::Greyed dim(!live, !visual_live);
        const auto al_snap = editor_actor_look_snapshot();
        const auto* all_row = al_snap ? al_snap->find(actor_look_wire::kUidAllHeroes) : nullptr;
        const char* badge =
            (all_row && (all_row->flags & actor_look_wire::kFlagEnabled) != 0)
                ? actor_look_preset_short_name(all_row->preset)
                : nullptr;
        if (draw_kara_section_header(
                d, sec, section_idx, "Hero shader",
                "Applies a stylized or PBR shader override across all heroes in this replay.",
                badge, floating, measuring)) {
            k::VGap(12);
            draw_actor_look_editor(d, d.actor_look_replay, actor_look_wire::kUidAllHeroes,
                                   "look-shd", locked, measuring, &sandbox_color_popup_);
        }
        break;
    }
    case Sec::LookDebug: {
        f::Greyed dim(!live, !visual_live);
        if (draw_kara_section_header(
                d, sec, section_idx, "Debug view",
                s.stage ? "Live rendering overlay for inspecting the stage; stays active during "
                          "playback and export. Visibility grid and Particle overlays make the "
                          "game and exports very slow; Dolly pauses them while seeking. Not saved "
                          "in shots or settings, and resets to Normal when the session ends."
                        : "Live rendering overlay for inspecting the replay; stays active during "
                          "playback and export. Visibility grid and Particle overlays make the "
                          "game and exports very slow; Dolly pauses them while seeking. Not saved "
                          "in shots or settings, and resets to Normal when the session ends.",
                nullptr, floating, measuring)) {
            k::VGap(15);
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
            if (k::Dropdown("##look-debug-view", &view, debug_views, int(kEditorDebugViewCount), 0,
                            debug_off))
                d.send(EditorAction::SetDebugView, view);
        }
        break;
    }
    case Sec::ExportStills:
    case Sec::ExportCapture:
    case Sec::ExportSource:
    case Sec::ExportLayers:
    case Sec::ExportFilm:
    case Sec::ExportQueue:
    case Sec::ExportAnimMod: {
        const bool recording =
            rec.state == video::State::starting || rec.state == video::State::recording;
        const bool finishing = rec.state == video::State::finalizing;
        const bool pov = s.video_pov && !s.stage;
        const auto loop_ws = s.stage ? nullptr : editor_demo_workspace_snapshot();
        const bool loop_region = loop_ws && loop_ws->available() && loop_ws->complete();
        EditorLiteReplayInfo loop_info{};
        const bool loop_rate = editor_lite_replay_info(loop_info) && loop_info.tick_rate > 1.0 &&
                               std::isfinite(loop_info.tick_rate);
        const double loop_span_secs =
            loop_region && loop_rate
                ? double(loop_ws->out_tick - loop_ws->in_tick) / loop_info.tick_rate
                : 0.0;
        const double loop_secs =
            loop_region && loop_rate && loop_ws->range_ok() && loop_ws->range_ticks > 0
                ? double(loop_ws->range_ticks) / loop_info.tick_rate
                : loop_span_secs;
        const bool loop_range_on =
            loop_region && loop_ws->range_ok() && (pov || loop_ws->range_on());

        if (sec_enum == Sec::ExportStills) {
            f::Greyed dim(!live, !visual_live);
            if (draw_kara_section_header(
                    d, sec, section_idx, "Preview and stills",
                    "Output folder and FFmpeg runtime: desktop Export tab.", nullptr, floating,
                    measuring)) {
                k::VGap(15);
                k::BeginRow(34, 6);
                const bool can_preview = pov ? (s.follow_active && !locked && !s.playing)
                                             : (!locked && s.camera_count >= 2 && !s.playing);
                button(pov ? "Preview POV" : "Play shot", EditorAction::PlayPath,
                       pov ? 98.0f : 84.0f, 0, !can_preview);
                button("Hero + plate", EditorAction::TakeScreenshot, 122.0f, 0,
                       finishing || s.playing);
                k::ItemTooltip("Capture layered hero cutout + background plate (+ optional depth) "
                               "to your Export output folder.");
                button("Screenshot", EditorAction::TakeScreenshot, 0, 1,
                       finishing || s.playing);
                k::ItemTooltip("Capture a full-frame screenshot (or active True-Lens / tiled "
                               "still below) to your Export output folder.");
                k::EndRow();
                // C2-1 & C2-2: True-Lens Optical HDR Stills (16/32/64x) & Zero-Relaunch Tiled 4K-16K
                static bool opt_still_open = false;
                static int opt_samples_idx = 0;
                static int tiled_preset_idx = 0;
                static int tiled_ssaa_idx = 0;
                k::VGap(10);
                k::Disclosure("True-Lens optical & tiled stills##exp-opt-still", &opt_still_open);
                if (opt_still_open) {
                    k::VGap(8);
                    static const char* const kOptSampLabels[4]{"1x", "16x", "32x", "64x"};
                    static constexpr double kOptSampVals[4]{1.0, 16.0, 32.0, 64.0};
                    k::BeginRow(32, 8);
                    k::Label("DOF samples", 82);
                    if (k::Segmented("##opt-still-samp", &opt_samples_idx, kOptSampLabels, 4, 0,
                                     locked || s.playing))
                        d.send_pose(EditorAction::SetOpticalStillConfig, 0.0,
                                    {kOptSampVals[opt_samples_idx]});
                    k::ItemTooltip("Multi-sample Owen-Sobol physical aperture accumulation on a "
                                   "paused frame (writes still_hdr.exr + plate.png).");
                    k::EndRow();
                    k::VGap(6);
                    static const char* const kTileLabels[4]{"Window", "4K", "8K", "16K"};
                    k::BeginRow(32, 8);
                    k::Label("Tiled size", 82);
                    if (k::Segmented("##opt-still-tile", &tiled_preset_idx, kTileLabels, 4, 0,
                                     locked || s.playing))
                        d.send_pose(EditorAction::SetOpticalStillConfig, 1.0,
                                    {double(tiled_preset_idx)});
                    k::ItemTooltip("Zero-relaunch off-axis tiled rendering at constant VRAM "
                                   "(~245 MB) with exposure pin and seamless AO overlap.");
                    k::EndRow();
                    k::VGap(6);
                    static const char* const kSsaaLabels[3]{"1x", "2x", "4x"};
                    static constexpr double kSsaaVals[3]{1.0, 2.0, 4.0};
                    k::BeginRow(32, 8);
                    k::Label("SSAA", 82);
                    if (k::Segmented("##opt-still-ssaa", &tiled_ssaa_idx, kSsaaLabels, 3, 0,
                                     locked || s.playing))
                        d.send_pose(EditorAction::SetOpticalStillConfig, 2.0,
                                    {kSsaaVals[tiled_ssaa_idx]});
                    k::ItemTooltip("2x Lanczos-3 linear downsample or 4x Halton sub-pixel SSAA.");
                    k::EndRow();
                    k::VGap(6);
                    k::Text("Applies when clicking Screenshot above (saves to Export folder).",
                            t::text_dim, k::Role::Small, 16);
                }
            }
        } else if (sec_enum == Sec::ExportCapture) {
            f::Greyed dim(!live, !visual_live);
            if (draw_kara_section_header(d, sec, section_idx, "Capture", nullptr, nullptr, floating,
                                         measuring)) {
                k::VGap(15);
                {
                    f::Inert inert(locked || s.playing);
                    // FPS & speed row
                    {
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
                    }
                    k::VGap(15);
                    // Fixed-step & shutter blur row
                    {
                        const char* blur_labels[]{"Off", "4\xC3\x97", "8\xC3\x97", "16\xC3\x97",
                                                  "32\xC3\x97"};
                        const std::uint32_t blur_values[]{1, 4, 8, 16, 32};
                        const char* angle_labels[]{"90\xC2\xB0", "180\xC2\xB0", "360\xC2\xB0"};
                        const std::uint32_t angle_values[]{90, 180, 360};
                        const bool off = !s.video_fixed_step;
                        const char* why = !s.video_fixed_step ? "Requires Fixed-step export" : nullptr;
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
                        constexpr float kBlurWidth = 60.0f, kAngleWidth = 68.0f;
                        k::BeginRow(34, 8);
                        bool fixed = s.video_fixed_step;
                        if (k::Checkbox("Fixed-step export", &fixed))
                            d.send(EditorAction::SetVideoFixedStep, fixed ? 1 : 0);
                        k::Spring(k::TextWidth("Blur") + 6.0f + kBlurWidth +
                                  (angled ? 6.0f + kAngleWidth : 0.0f));
                        {
                            f::Inert b_inert(off);
                            k::Label("Blur");
                            tooltip(off ? why : nullptr);
                            if (k::Dropdown("##blur", &shown, blur_labels, 5, kBlurWidth, off) &&
                                !off)
                                d.send(EditorAction::SetVideoShutterSamples, blur_values[shown]);
                            tooltip(off ? why
                                        : "Blend sub-frames of each video frame into real motion blur.");
                        }
                        if (angled) {
                            if (k::Dropdown("##shutter", &angle, angle_labels, 3, kAngleWidth))
                                d.send(EditorAction::SetVideoShutterAngle, angle_values[angle]);
                            tooltip("Shutter angle. 180\xC2\xB0 is the film standard; 360\xC2\xB0 "
                                    "blurs the most.");
                        }
                        k::EndRow();
                        k::VGap(10);
                        if (angled) {
                            auto send_shutter_aov = [&](unsigned field, unsigned val) {
                                d.send(EditorAction::SetVideoAov, double(field * 256u + val));
                            };
                            const char* prof_labels[]{"Box", "Trapezoid", "Bell"};
                            int prof = int((std::min)(s.video_shutter_profile, 2u));
                            const char* odt_labels[]{"Deadlock", "AgX", "ACES", "LUT"};
                            int odt = int((std::min)(s.video_odt_mode, 3u));
                            k::BeginRow(30, 8);
                            k::Label("Weight");
                            if (k::Dropdown("##shutter-weight", &prof, prof_labels, 3, 86))
                                send_shutter_aov(kEditorAovFieldShutterProfile,
                                                 unsigned(std::clamp(prof, 0, 2)));
                            tooltip("Sub-frame weighting kernel: Box (uniform), Trapezoid (rotary "
                                    "shutter ramp), or Bell (smooth Hann tails).");
                            bool centered = s.video_shutter_centered;
                            if (k::Checkbox("Centered##shutter-ctr", &centered))
                                send_shutter_aov(kEditorAovFieldShutterCentered,
                                                 centered ? 1u : 0u);
                            tooltip("Center the shutter blend window around the middle of each frame.");
                            k::EndRow();
                            k::VGap(8);
                            k::BeginRow(30, 8);
                            bool lin_shutter = s.video_shutter_linear;
                            if (k::Checkbox("Scene-linear HDR##shutter-lin", &lin_shutter))
                                send_shutter_aov(kEditorAovFieldShutterLinear,
                                                 lin_shutter ? 1u : 0u);
                            tooltip("Accumulate pre-tonemap HDR radiance in float32 before ODT so "
                                    "glowing trails keep >1.0 brightness.");
                            if (lin_shutter || s.video_aov_beauty_hdr) {
                                k::Spring(k::TextWidth("ODT") + 6.0f + 86.0f);
                                k::Label("ODT");
                                if (k::Dropdown("##shutter-odt", &odt, odt_labels, 4, 86))
                                    send_shutter_aov(kEditorAovFieldOdtMode,
                                                     unsigned(std::clamp(odt, 0, 3)));
                                tooltip("Output Display Transform applied after linear HDR shutter resolve.");
                            }
                            k::EndRow();
                            k::VGap(10);
                            const auto effective = export_shutter_samples(s);
                            if (effective != blur_values[blur]) {
                                char line[112];
                                const double speed = export_min_speed(s);
                                const bool players_cap =
                                    s.video_layer_players || s.video_layer_npcs ||
                                    s.video_aov_players_hdr;
                                if (effective > 1)
                                    std::snprintf(
                                        line, sizeof(line),
                                        players_cap
                                            ? "Limited to %u\xC3\x97 at %u FPS, %g\xC3\x97 (Players 600 Hz cap)"
                                            : "Limited to %u\xC3\x97 at %u FPS, %g\xC3\x97 speed",
                                        effective, s.video_fps, speed);
                                else
                                    std::snprintf(
                                        line, sizeof(line),
                                        players_cap
                                            ? "Exceeds Players 600 Hz cap at %u FPS, %g\xC3\x97"
                                            : "Not available at %u FPS, %g\xC3\x97 speed",
                                        s.video_fps, speed);
                                k::Text(line, t::text_muted);
                                k::VGap(10);
                            }
                            const bool layered_warn =
                                s.video_layer_world || s.video_layer_players ||
                                s.video_layer_npcs || s.video_layer_effects || s.video_layer_sky;
                            post_fx::Settings pfx_chk{};
                            const bool has_pfx_warp = post_fx_runtime::panel_settings(pfx_chk) &&
                                                      pfx_chk.warp != post_fx::kWarpOff;
                            if (layered_warn && has_pfx_warp) {
                                k::Notice("Layered export holds off lens warp so matte passes "
                                          "align cleanly with shutter blur.",
                                          t::status_busy);
                                k::VGap(8);
                            }
                        }
                    }
                    // Audio capture options (Replay game + reconstructed audio; Stage uses Reference SFX)
                    {
                        const bool stage_sfx_blocks_game = s.stage && s.video_sfx_ref;
                        bool game_audio = stage_sfx_blocks_game ? false : s.video_game_audio;
                        {
                            f::Inert ga_inert(stage_sfx_blocks_game);
                            if (k::Checkbox("Include game audio##exp-game-audio", &game_audio,
                                            stage_sfx_blocks_game) &&
                                !stage_sfx_blocks_game) {
                                d.send(EditorAction::SetVideoAov,
                                       double(kEditorAovFieldGameAudio * 256u +
                                              (game_audio ? 1u : 0u)));
                            }
                            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                                k::ShowTooltip(
                                    stage_sfx_blocks_game
                                        ? "Stage mode uses Reference SFX (.wav) instead of live game audio. "
                                          "Uncheck Export reference SFX (.wav) below to record live audio."
                                        : "Record Deadlock's live game audio (.wav) alongside the video.");
                        }
                        if (!s.stage) {
                            k::VGap(10);
                            bool recon_audio = s.video_reconstructed_audio;
                            if (k::Checkbox("Include reconstructed audio##exp-recon-audio",
                                            &recon_audio)) {
                                d.send(EditorAction::SetVideoAov,
                                       double(kEditorAovFieldReconstructedAudio * 256u +
                                              (recon_audio ? 1u : 0u)));
                            }
                            k::ItemTooltip(
                                "Export clean reconstructed replay audio stems (installs the "
                                "verified audio helper automatically on first use).");
                        }
                        k::VGap(12);
                    }
                    // Encoder and quality
                    {
                        k::Disclosure("Encoder and quality", &d.encoder);
                        if (d.encoder) {
                            k::VGap(15);
                            const char* rates[]{"10 Mbps", "20 Mbps", "40 Mbps"};
                            int rate = s.video_bitrate_mbps == 10 ? 0
                                       : s.video_bitrate_mbps == 40 ? 2
                                                                    : 1;
                            if (row_dropdown("Bitrate", "##bitrate", &rate, rates, 3, false, 0, 48))
                                d.send(EditorAction::SetVideoBitrate,
                                       rate == 0 ? 10 : rate == 1 ? 20 : 40);
                            k::VGap(15);
                            const char* codecs[]{"Auto (hardware)", "NVIDIA H.264", "NVIDIA HEVC",
                                                 "Windows H.264",   "CPU H.264",    "CPU HEVC",
                                                 "Intel H.264",     "Intel HEVC",   "AMD H.264",
                                                 "AMD HEVC",        "Lossless FFV1"};
                            int codec = s.video_codec;
                            if (row_dropdown("Encoder", "##encoder", &codec, codecs, 11, false, 0,
                                             48))
                                d.send(EditorAction::SetVideoEncoder, codec);
                        }
                    }
                }
                k::VGap(18);
                k::Divider();
                k::VGap(18);
                if (!s.stage && s.follow_active && !pov && !recording && !finishing) {
                    k::Notice("Follow is active, but Source is Camera path. Switch to Player POV "
                              "to record this hero view.");
                    k::VGap(8);
                    if (k::Button("Switch to Player POV##export-switch-pov", 0, k::Btn::Secondary))
                        d.send(EditorAction::SetVideoSource, 1);
                    k::VGap(12);
                }
                const char* record_label = recording   ? "Finish recording"
                                           : finishing ? "Finalizing video..."
                                           : pov       ? "Record POV"
                                                       : "Record video";
                button(record_label, recording ? EditorAction::StopVideo : EditorAction::StartVideo,
                       0, 0, finishing, k::Btn::Primary);
                char rec_key[32]{}, rec_tip[112]{};
                action_key_label(EditorAction::StartVideo, rec_key, sizeof(rec_key));
                if (rec_key[0])
                    std::snprintf(rec_tip, sizeof(rec_tip), "%s \xC2\xB7 %s",
                                  recording ? "Finish recording" : "Start recording", rec_key);
                else
                    std::snprintf(rec_tip, sizeof(rec_tip), "%s",
                                  recording ? "Finish recording" : "Start recording");
                k::ItemTooltip(rec_tip);
                if (recording) {
                    k::VGap(10);
                    char line[80];
                    if (const auto total = export_take_frames(s)) {
                        LARGE_INTEGER now{};
                        QueryPerformanceCounter(&now);
                        const double rate = estimate::capture_rate(
                            rec.frames_written,
                            estimate::elapsed(rec.first_qpc, std::uint64_t(now.QuadPart),
                                              rec.qpc_frequency));
                        two_line_text(
                            estimate::progress_line(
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
                } else if (const auto frames = export_take_frames(s)) {
                    k::VGap(10);
                    const bool layered = s.video_layer_world || s.video_layer_players ||
                                         s.video_layer_npcs || s.video_layer_effects ||
                                         s.video_layer_sky || s.video_aov_players_hdr ||
                                         s.video_aov_emission || s.video_aov_shadows ||
                                         s.video_aov_normal_mode != 0;
                    two_line_text(
                        estimate::estimate_line(
                            frames, export_take_seconds(s),
                            s.video_fixed_step
                                ? estimate::scaled_rate(video::learned_capture_rate(
                                                            s.video_depth, s.video_depth_exr),
                                                        export_shutter_sub_steps(s))
                                : 0,
                            layered),
                        t::text_dim);
                } else if (!pov && s.camera_count < 2) {
                    k::VGap(10);
                    k::Text("Capture at least two camera views to record a shot.", t::text_dim,
                            k::Role::Body, 16);
                }
            }
        } else if (sec_enum == Sec::ExportSource) {
            std::optional<f::Greyed> dim;
            dim.emplace(!live, !visual_live);
            if (draw_kara_section_header(d, sec, section_idx, "Camera source", nullptr, nullptr,
                                         floating, measuring)) {
                k::VGap(15);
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
                        const char* rep_src[]{"Camera path / Bone camera", "Player POV"};
                        int src_i = pov ? 1 : 0;
                        k::BeginRow(34, 10);
                        k::Label("Source");
                        if (k::Dropdown("##export-source", &src_i, rep_src, 2, 0))
                            d.send(EditorAction::SetVideoSource, src_i);
                        k::EndRow();
                    }
                    if (loop_region) {
                        auto loop_mmss = [&](double secs, char* out, std::size_t cap) {
                            const long long total =
                                static_cast<long long>(std::floor(std::max(0.0, secs) + 0.5));
                            if (total >= 3600)
                                std::snprintf(out, cap, "%lld:%02lld:%02lld", total / 3600,
                                              (total % 3600) / 60, total % 60);
                            else
                                std::snprintf(out, cap, "%lld:%02lld", total / 60, total % 60);
                        };
                        k::VGap(10);
                        char line[112];
                        const bool ok = loop_ws->range_ok() && !loop_ws->read_only();
                        if (loop_ws->range_ok() || !loop_rate) {
                            char a[24], b2[24];
                            loop_mmss(loop_rate ? loop_ws->in_tick / loop_info.tick_rate : 0, a,
                                      sizeof(a));
                            loop_mmss(loop_rate ? loop_ws->out_tick / loop_info.tick_rate : 0, b2,
                                      sizeof(b2));
                            std::snprintf(line, sizeof(line), "%s - %s \xC2\xB7 %.1f s", a, b2,
                                          loop_secs);
                        } else if (pov) {
                            char len[24];
                            loop_mmss(loop_span_secs, len, sizeof(len));
                            std::snprintf(line, sizeof(line),
                                          "In/Out is %s. Player POV exports 0.1 to 120 s.", len);
                        } else if (s.camera_count == 1 && s.attach_selected) {
                            char len[24];
                            loop_mmss(loop_span_secs, len, sizeof(len));
                            std::snprintf(
                                line, sizeof(line),
                                "In/Out is %s. Attached bone cameras export 0.1 to 120 s.", len);
                        } else {
                            std::snprintf(line, sizeof(line),
                                          "The In/Out range does not overlap this shot.");
                        }
                        if (pov) {
                            if (loop_ws->range_ok()) {
                                f::Inert range_inert(true);
                                k::BeginRow(30, 10);
                                k::Label("Timeline range", 89);
                                k::Field(line, 0, true);
                                k::EndRow();
                                k::ItemTooltip("Player POV automatically exports the Replay "
                                               "timeline In ([) to Out (]) range.");
                            } else {
                                k::Text(line, t::text_muted, k::Role::Small, 18, 0);
                            }
                        } else {
                            bool on = loop_range_on;
                            k::BeginRow(18, 12);
                            if (k::Checkbox("Use In/Out range##loop-export-range", &on, !ok) && ok)
                                d.send(EditorAction::SetExportLoopRange, on ? 1.0 : 0.0);
                            k::ItemTooltip("Record only the replay's In / Out loop region, once "
                                           "and linearly. Session only; the shot is not changed.");
                            k::Text(line, t::text_muted, k::Role::Small, 18, 0);
                            k::EndRow();
                        }
                    }
                    if (!s.stage && pov) {
                        k::VGap(8);
                        k::BeginRow(30, 6);
                        k::Label("Set range", 89);
                        if (k::Button("Set In##exp-pov-in", 64.0f, k::Btn::Secondary, !loop_rate) &&
                            loop_rate && !measuring)
                            d.send(EditorAction::SetLoopIn, double(s.tick));
                        if (k::Button("Set Out##exp-pov-out", 70.0f, k::Btn::Secondary,
                                      !loop_rate) &&
                            loop_rate && !measuring)
                            d.send(EditorAction::SetLoopOut, double(s.tick));
                        if (loop_region && k::Button("Clear##exp-pov-clr", 0.0f, k::Btn::Secondary,
                                                     !loop_region) &&
                            !measuring) {
                            d.send(EditorAction::ClearLoopRegion, 0.0);
                        }
                        k::EndRow();
                    }
                    if (!s.stage && ((pov && !loop_range_on) ||
                                     (s.camera_count == 1 && s.attach_selected))) {
                        k::VGap(10);
                        if (loop_range_on) {
                            char len[32];
                            std::snprintf(len, sizeof(len), "%.1f s (In/Out)", loop_secs);
                            f::Inert range_inert(true);
                            k::BeginRow(30, 10);
                            k::Label("Replay duration", 89);
                            k::Field(len, 0, true);
                            k::EndRow();
                        } else {
                            auto& ndur = d.number("Replay duration##pov-dur", double(s.pov_duration));
                            float dur_f = float(ndur.value);
                            const auto de = f::SliderLine("Replay duration##pov-dur", &dur_f,
                                                          0.5f, 120.f, "%.1f s", 89, 0,
                                                          f::Resets(10.f, f::Map::Log).Hard(0.1f, 120.f));
                            ndur.value = dur_f;
                            ndur.active = de.active;
                            if ((de.released || (de.changed && !de.active)) && !measuring)
                                d.send(EditorAction::SetPovDuration,
                                       std::clamp(ndur.value, 0.1, 120.0));
                        }
                    }
                    k::VGap(10);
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
                    k::VGap(18);
                    k::Divider();
                    k::VGap(18);
                    k::Text("Blender scene (.blend)", t::text_dim, k::Role::Body, 18);
                    k::ItemTooltip("Exports this Stage or Replay shot directly to an editable "
                                   "Cycles & EEVEE .blend with rigged heroes, sliced map geometry, "
                                   "and shadow/reflection shell.");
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
                    static int lift_filter = 0;
                    static int lift_cam_src = 0;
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
                        k::VGap(6);
                        k::Notice("Captures animated heroes, death ragdolls, nearby NPCs/props, "
                                  "1:1 FX, and camera motion into Stage.",
                                  t::text_muted);
                        k::VGap(8);
                        {
                            const char* lf_labels[3]{"Near camera", "Selected", "All"};
                            k::Segmented("##lift-filter", &lift_filter, lf_labels, 3, 0);
                        }
                        if (has_campath) {
                            k::VGap(8);
                            const char* lc_labels[2]{"Player POV / Follow", "Camera path"};
                            k::BeginRow(34, 8);
                            k::Label("Camera", 56);
                            k::Segmented("##lift-cam", &lift_cam_src, lc_labels, 2, 0);
                            k::EndRow();
                        }
                        k::VGap(8);
                        k::Checkbox("Include Guardians, Troopers and props##lift-scene",
                                    &lift_include_scene);
                        static bool lift_include_ragdolls = true;
                        static bool lift_include_fx = true;
                        k::VGap(6);
                        k::Checkbox("Include death ragdolls##lift-ragdolls",
                                    &lift_include_ragdolls);
                        k::VGap(6);
                        k::Checkbox("Include ability FX & bullet tracers##lift-fx",
                                    &lift_include_fx);
                        k::VGap(10);
                        const bool lift_disabled =
                            !live || locked || recording || finishing || s.busy;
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
                            pose[5] = lift_include_ragdolls ? 0.0 : 1.0;
                            pose[6] = lift_include_fx ? 0.0 : 1.0;
                            d.send(EditorAction::ReplayLiftToStage, double(lift_filter), &pose);
                        }
                        k::ItemTooltip("Samples animated heroes, death ragdolls, nearby "
                                       "Guardians/Walkers/Troopers/props, 1:1 ability FX, bullet "
                                       "tracers, and camera motion into Stage.");
                    }
                }
            }
        } else if (sec_enum == Sec::ExportLayers) {
            f::Greyed dim(!live, !visual_live);
            if (draw_kara_section_header(d, sec, section_idx, "Capture layers", nullptr, nullptr,
                                         floating, measuring)) {
                f::Inert inert(locked || s.playing);
                k::VGap(15);
                k::Text("Depth", t::text_dim);
                k::VGap(10);
                check("Depth master (.mov)", s.video_depth, EditorAction::SetVideoDepth);
                k::VGap(10);
                check("EXR sequence (float)", s.video_depth_exr, EditorAction::SetVideoDepthExr,
                      !s.video_depth);
                k::ItemTooltip("Lossless ZIP16-compressed 32-bit float Z depth OpenEXR sequence "
                               "(2x-4x smaller than uncompressed, bit-for-bit lossless).");
                if (!s.video_depth) {
                    k::VGap(4);
                    k::BeginRow(18, 0);
                    k::HGap(20);
                    k::Text("Turn on Depth master to use EXR", t::text_dim);
                    k::EndRow();
                }
                auto aov_send = [&](unsigned field, unsigned val) {
                    d.send(EditorAction::SetVideoAov, double(field * 256u + val));
                };
                auto aov_check = [&](const char* label, bool value, unsigned field,
                                     const char* tip = nullptr) {
                    bool v = value;
                    if (k::Checkbox(label, &v))
                        aov_send(field, v ? 1u : 0u);
                    if (tip)
                        k::ItemTooltip(tip);
                };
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
                    k::VGap(8);
                    k::BeginRow(18, 0);
                    k::HGap(20);
                    aov_check("Hide dynamic shadows", s.video_world_hide_shadows,
                              kEditorAovFieldWorldHideShadows,
                              "Disable dynamic shadows (r_shadows 0) during the World pass "
                              "and restore afterward.");
                    k::EndRow();
                }
                k::VGap(10);
                check("Players", s.video_layer_players, EditorAction::SetVideoLayerPlayers);
                k::VGap(10);
                aov_check("NPCs", s.video_layer_npcs, kEditorAovFieldLayerNpcs,
                          "Record an isolated NPCs, Troopers, Guardians and Walkers alpha pass "
                          "(16-bit linear HDR, snow-immune).");
                if (s.video_layer_players || s.video_layer_npcs || s.video_aov_players_hdr) {
                    k::VGap(8);
                    k::BeginRow(18, 0);
                    k::HGap(20);
                    aov_check("Smooth silhouette edges (AA)", s.video_players_edge_aa,
                              kEditorAovFieldPlayersEdgeAa,
                              "Zero-extra-pass morphological edge anti-aliasing on linear HDR "
                              "Players & NPCs silhouettes (preserves 1-px details and HDR glow).");
                    k::EndRow();
                }
                k::VGap(10);
                check("Effects", s.video_layer_effects, EditorAction::SetVideoLayerEffects);
                k::VGap(10);
                check("Sky", s.video_layer_sky, EditorAction::SetVideoLayerSky);
                k::ItemTooltip("Record an isolated Skybox pass (excludes Lens Rain and ReShade).");
                k::VGap(15);
                k::Disclosure("Cinema HDR EXR & AOVs", &d.hdr_aovs);
                k::ItemTooltip("Scene-linear 16-bit half-float OpenEXR passes captured pre-tonemap "
                               "from Deadlock DX11 for Nuke, Blender, After Effects, and Resolve.");
                const bool any_aov = s.video_aov_beauty_hdr || s.video_aov_players_hdr ||
                                     s.video_aov_emission || s.video_aov_shadows ||
                                     s.video_aov_normal_mode != 0 || s.video_aov_crypto_hero ||
                                     s.video_aov_crypto_object || s.video_aov_crypto_material;
                if (!d.hdr_aovs && any_aov) {
                    std::string active;
                    auto add_tag = [&](const char* tag) {
                        if (!active.empty())
                            active += " \xC2\xB7 ";
                        active += tag;
                    };
                    if (s.video_aov_beauty_hdr) add_tag("Beauty HDR");
                    if (s.video_aov_players_hdr) add_tag("Players HDR");
                    if (s.video_aov_emission) add_tag("Emission");
                    if (s.video_aov_shadows)
                        add_tag(s.video_aov_shadow_ao ? "Shadows+AO" : "Shadows");
                    if (s.video_aov_normal_mode == 1) add_tag("World normals");
                    else if (s.video_aov_normal_mode == 2) add_tag("Depth normals");
                    if (s.video_aov_crypto_hero || s.video_aov_crypto_object ||
                        s.video_aov_crypto_material)
                        add_tag("Cryptomatte");
                    k::VGap(6);
                    k::Text(active.c_str(), t::text_muted, k::Role::Small, 16);
                }
                if (d.hdr_aovs) {
                    k::VGap(12);
                    aov_check("Beauty HDR EXR (pre-tonemap)", s.video_aov_beauty_hdr,
                              kEditorAovFieldBeautyHdr,
                              "True 16-bit scene-linear pre-tonemap beauty EXR tapped before "
                              "Deadlock's tonemapper.");
                    k::VGap(10);
                    aov_check("Players HDR EXR (linear alpha)", s.video_aov_players_hdr,
                              kEditorAovFieldPlayersHdr,
                              "Linear RGBA16F premultiplied hero cutout preserving >1.0 HDR glow "
                              "and crisp alpha edges.");
                    k::VGap(10);
                    aov_check("Emission HDR EXR", s.video_aov_emission, kEditorAovFieldEmission,
                              "Isolated self-lit emissive and ability glow pass in linear EXR.");
                    k::VGap(10);
                    aov_check("Dynamic Shadows EXR (multiply)", s.video_aov_shadows,
                              kEditorAovFieldShadows,
                              "Multiply-blend shadow matte (lit / unshadowed) for relighting.");
                    if (s.video_aov_shadows) {
                        k::VGap(8);
                        k::BeginRow(18, 0);
                        k::HGap(20);
                        aov_check("Include SSAO / DF-AO", s.video_aov_shadow_ao,
                                  kEditorAovFieldShadowAo,
                                  "Disable screen-space and distance-field AO in the unshadowed "
                                  "pass so AO folds into the shadow matte.");
                        k::EndRow();
                    }
                    k::VGap(12);
                    const char* norm_items[]{"Off", "World Normals (mat_debug)",
                                             "Depth Normals (0-pass)"};
                    int norm = int(std::min<std::uint32_t>(s.video_aov_normal_mode, 2u));
                    if (row_dropdown("Normals", "##aov-normals", &norm, norm_items, 3, false, 0,
                                     56))
                        aov_send(kEditorAovFieldNormalMode, unsigned(std::clamp(norm, 0, 2)));
                    k::ItemTooltip("World-space normals pass (mat_debug) or zero-pass normals "
                                   "reconstructed from float depth.");
                    k::VGap(10);
                    const char* comp_items[]{"ZIP16", "ZIPS", "None"};
                    int comp = int(std::min<std::uint32_t>(s.video_aov_compression, 2u));
                    if (row_dropdown("EXR", "##aov-comp", &comp, comp_items, 3, false, 0, 56))
                        aov_send(kEditorAovFieldCompression, unsigned(std::clamp(comp, 0, 2)));
                    k::ItemTooltip("Lossless OpenEXR scanline compression (ZIP16 recommended).");
                    k::VGap(12);
                    k::Text("Cryptomatte v1.2.0 (32-bit float)", t::text_dim);
                    k::VGap(8);
                    aov_check("Crypto Hero", s.video_aov_crypto_hero, kEditorAovFieldCryptoHero,
                              "Per-hero and Stage character Cryptomatte IDs (Rank 6, float32 EXR).");
                    k::VGap(8);
                    aov_check("Crypto Object", s.video_aov_crypto_object,
                              kEditorAovFieldCryptoObject,
                              "Per-entity, Stage prop, NPC, and World Cryptomatte IDs.");
                    k::VGap(8);
                    aov_check("Crypto Material", s.video_aov_crypto_material,
                              kEditorAovFieldCryptoMaterial,
                              "Per-shader material Cryptomatte IDs (works on every DX11 build).");
                    k::VGap(12);
                    aov_check("Pack into Multi-Part EXR", s.video_aov_multipart,
                              kEditorAovFieldMultipart,
                              "Combine all enabled AOV passes into one multi-part .exr sequence "
                              "per frame for Nuke, Blender, and After Effects.");
                }
            }
        } else if (sec_enum == Sec::ExportFilm) {
            f::Greyed dim(!live, !visual_live);
            const auto flm = editor_film_strip_snapshot();
            char flm_badge[32];
            if (flm.is_switching())
                std::snprintf(flm_badge, sizeof(flm_badge), "Switching...");
            else if (flm.shot_count > 0)
                std::snprintf(flm_badge, sizeof(flm_badge), "%u shot%s", flm.shot_count,
                              flm.shot_count == 1u ? "" : "s");
            else
                std::snprintf(flm_badge, sizeof(flm_badge), "Empty");
            if (draw_kara_section_header(
                    d, sec, section_idx, "Film sequence",
                    "Multi-shot .dlyfilm sequence with 4-way Replay/Stage hot switching, "
                    "stitched xfade export, and Resolve/Premiere .otio/.edl timelines.",
                    flm_badge, floating, measuring)) {
                k::VGap(12);
                if (flm.has_missing()) {
                    k::Notice("One or more shots reference a missing .dolly.json or .dem. "
                              "Check the desktop Export tab before stitching.");
                    k::VGap(8);
                }
                const bool flm_busy = !live || locked || recording || finishing || s.playing ||
                                      s.busy || flm.is_switching();
                k::BeginRow(32, 6);
                if (k::Button("+ Add shot##flm-add", 92.0f, k::Btn::Primary, flm_busy) &&
                    !d.measuring)
                    d.send_pose(EditorAction::FilmStripAction, 0.0, {0.0});
                if (k::Button("Queue & stitch##flm-stitch", 112.0f, k::Btn::Secondary,
                              flm_busy || !flm.can_export()) &&
                    !d.measuring)
                    d.send_pose(EditorAction::FilmStripAction, 5.0, {0.0});
                if (k::Button("OTIO/EDL##flm-nle", 78.0f, k::Btn::Secondary,
                              flm_busy || flm.shot_count == 0u) &&
                    !d.measuring)
                    d.send_pose(EditorAction::FilmStripAction, 6.0, {0.0});
                k::EndRow();

                if (flm.shot_count > 0u) {
                    k::VGap(8);
                    char sum[128];
                    const double total_s = double(flm.total_duration_ms) / 1000.0;
                    if (flm.status_line[0])
                        std::snprintf(sum, sizeof(sum), "%s", flm.status_line);
                    else
                        std::snprintf(sum, sizeof(sum), "%s · %.1fs total",
                                      flm.film_name[0] ? flm.film_name : "Untitled Film", total_s);
                    const std::string fit_sum = k::FitText(sum, k::Avail(), k::Role::Small);
                    k::Text(fit_sum.c_str(), t::text_muted, k::Role::Small, 16);
                    k::VGap(8);
                    static const char* const kTrShort[5]{"Cut", "Dis", "Fade", "WipL", "WipR"};
                    for (std::uint32_t i = 0; i < flm.visible_count; ++i) {
                        if (i > 0)
                            k::VGap(6);
                        const auto& row = flm.rows[i];
                        const bool is_active = (row.flags & film_wire::kRowActive) != 0u;
                        const bool is_missing = (row.flags & film_wire::kRowMissing) != 0u;
                        const bool is_disabled = (row.flags & film_wire::kRowEnabled) == 0u;
                        const bool is_first_shot = (flm.window_start + i) == 0u;
                        const char mode_ch = row.mode == film_wire::kModeStage ? 'S' : 'R';
                        const char* tr_txt = row.transition < 5u ? kTrShort[row.transition] : "Cut";
                        char lbl[120];
                        std::snprintf(lbl, sizeof(lbl), "[%c] %s (%.1fs)", mode_ch,
                                      row.label[0] ? row.label : "Shot",
                                      double(row.duration_ds) / 10.0);
                        k::BeginRow(28, 6);
                        const float btns_w = 42.0f + 44.0f + 26.0f + 18.0f;
                        const float txt_w = std::max(72.0f, k::Avail() - btns_w);
                        const ImVec4 col = is_missing    ? t::status_error
                                           : is_disabled ? t::text_dim
                                           : is_active   ? t::key_gold
                                                         : t::text_primary;
                        const std::string fit_lbl = k::FitText(lbl, txt_w, k::Role::Small);
                        k::Text(fit_lbl.c_str(), col, k::Role::Small, 28, txt_w);
                        char tr_id[32];
                        std::snprintf(tr_id, sizeof(tr_id), "%s##flm-tr-%u", tr_txt, i);
                        if (k::Button(tr_id, 44.0f, k::Btn::Quiet, flm_busy || is_first_shot) &&
                            !d.measuring) {
                            const unsigned next_tr = (row.transition + 1u) % 5u;
                            d.send_pose(EditorAction::FilmStripAction, 3.0,
                                        {double(row.shot_hash), double(next_tr),
                                         next_tr == 0u ? 0.0 : 0.4});
                        }
                        char go_id[32];
                        std::snprintf(go_id, sizeof(go_id), "Go##flm-go-%u", i);
                        if (k::Button(go_id, 42.0f, k::Btn::Secondary, flm_busy || is_missing) &&
                            !d.measuring)
                            d.send_pose(EditorAction::FilmStripAction, 1.0,
                                        {double(row.shot_hash)});
                        char rm_id[32];
                        std::snprintf(rm_id, sizeof(rm_id), "x##flm-rm-%u", i);
                        if (k::Button(rm_id, 26.0f, k::Btn::Quiet, flm_busy) && !d.measuring)
                            d.send_pose(EditorAction::FilmStripAction, 4.0,
                                        {double(row.shot_hash)});
                        k::EndRow();
                    }
                } else {
                    k::VGap(8);
                    k::Notice("Add Replay or Stage shots to hot-switch between them and stitch "
                              "into one film or .otio/.edl timeline.");
                }
            }
        } else if (sec_enum == Sec::ExportQueue) {
            f::Greyed dim(!live, !visual_live);
            const auto rq = editor_render_queue_snapshot();
            static const char* const kStateNames[7]{
                "Idle", "Running", "Pausing", "Paused", "Crash-Paused", "Fault", "Completed"};
            const char* state_badge =
                rq.available && rq.queue_state < 7u ? kStateNames[rq.queue_state] : "Idle";
            if (draw_kara_section_header(
                    d, sec, section_idx, "Render queue",
                    "Crash-safe sequential batch queue shared with the desktop Export tab and "
                    "WAL checkpoint recovery.",
                    state_badge, floating, measuring)) {
                k::VGap(12);
                if (rq.has_wal_recovery()) {
                    k::Notice("Interrupted queue recovered cleanly. Partial files removed; "
                              "choose Resume or Retry failed.");
                    k::VGap(8);
                }
                k::BeginRow(32, 6);
                if (k::Button("+ Queue shot##rq-add", 104.0f, k::Btn::Primary,
                              !live || s.playing) &&
                    !d.measuring)
                    d.send(EditorAction::RenderQueueAddCurrent, 0.0);
                const bool is_running = rq.queue_state == render_queue_wire::kStateRunning;
                const char* pr_label = is_running          ? "Pause##rq-pr"
                                       : rq.can_resume()   ? "Resume##rq-pr"
                                                           : "Start##rq-pr";
                if (k::Button(pr_label, 72.0f, k::Btn::Secondary,
                              !live || (!rq.can_start() && !rq.can_pause() && !rq.can_resume())) &&
                    !d.measuring)
                    d.send(EditorAction::RenderQueuePauseResume,
                           is_running ? 2.0 : 1.0);
                if (k::Button("Cancel##rq-cancel", 64.0f, k::Btn::Secondary,
                              !live || !rq.can_cancel()) &&
                    !d.measuring)
                    d.send(EditorAction::RenderQueueCancelAll, 0.0);
                k::EndRow();

                if (rq.total_count > 0) {
                    k::VGap(8);
                    char summary_line[96];
                    if (rq.status_line[0])
                        std::snprintf(summary_line, sizeof(summary_line), "%s (%u/%u)",
                                      rq.status_line, rq.completed_count, rq.total_count);
                    else
                        std::snprintf(summary_line, sizeof(summary_line),
                                      "%u of %u completed · %u failed",
                                      rq.completed_count, rq.total_count, rq.failed_count);
                    k::Text(summary_line, t::text_muted, k::Role::Small, 16);
                    if (rq.active_index != ~0u) {
                        k::VGap(4);
                        ImGui::ProgressBar(rq.active_progress, ImVec2(-1.0f, 6.0f), "");
                    }
                    k::VGap(8);
                    static const char* const kRowStates[8]{
                        "Pending", "Prep", "Running", "Crashed", "Done", "Failed", "Skip", "Cancel"};
                    for (std::uint32_t i = 0; i < rq.visible_count; ++i) {
                        if (i > 0)
                            k::VGap(6);
                        const auto& row = rq.rows[i];
                        const bool can_retry = (row.flags & render_queue_wire::kRowFlagCanRetry) != 0u;
                        const bool can_skip = !can_retry &&
                                              (row.flags & render_queue_wire::kRowFlagCanSkip) != 0u;
                        const float act_w = can_retry ? 52.0f : (can_skip ? 48.0f : 0.0f);
                        k::BeginRow(28, 8);
                        const char* st_txt = row.state < 8u ? kRowStates[row.state] : "Pending";
                        const ImVec4 dot_col =
                            row.state == render_queue_wire::kItemCompleted
                                ? t::status_ready
                            : (row.state == render_queue_wire::kItemFailed ||
                               row.state == render_queue_wire::kItemPausedCrash)
                                ? t::status_error
                            : row.state == render_queue_wire::kItemRunning
                                ? t::key_gold
                                : t::text_dim;
                        char row_lbl[120];
                        std::snprintf(row_lbl, sizeof(row_lbl), "[%s] %s", st_txt,
                                      row.label[0] ? row.label : "Shot");
                        const float txt_w = std::max(80.0f, k::Avail() - (act_w > 0.0f ? act_w + 8.0f : 0.0f));
                        const std::string fit_lbl = k::FitText(row_lbl, txt_w, k::Role::Small);
                        k::Text(fit_lbl.c_str(), dot_col, k::Role::Small, 28, txt_w);
                        if (can_retry) {
                            char bid[32];
                            std::snprintf(bid, sizeof(bid), "Retry##rq-r-%u", i);
                            if (k::Button(bid, act_w, k::Btn::Secondary, !live) && !d.measuring)
                                d.send_pose(EditorAction::RenderQueueRetryJob, double(i),
                                            {double(row.item_hash)});
                        } else if (can_skip) {
                            char bid[32];
                            std::snprintf(bid, sizeof(bid), "Skip##rq-s-%u", i);
                            if (k::Button(bid, act_w, k::Btn::Secondary, !live) && !d.measuring)
                                d.send_pose(EditorAction::RenderQueueSkipJob, double(i),
                                            {double(row.item_hash)});
                        }
                        k::EndRow();
                    }
                    if (rq.can_retry()) {
                        k::VGap(6);
                        if (k::Button("Retry all failed##rq-retry-all", 0, k::Btn::Secondary,
                                      !live) &&
                            !d.measuring)
                            d.send_pose(EditorAction::RenderQueueRetryJob, -1.0, {0.0});
                    }
                } else {
                    k::VGap(8);
                    k::Text("Queue is empty. Click + Queue shot to stage shots for sequential "
                            "crash-safe rendering.",
                            t::text_dim, k::Role::Small, 32);
                }
            }
        } else if (sec_enum == Sec::ExportAnimMod) {
            f::Greyed dim(!live, !visual_live);
            if (draw_kara_section_header(
                    d, sec, section_idx, "Animation mod (.vpk)",
                    "Exports this hero's Stage animation as a Deadlock mod (.vpk) that replaces "
                    "a stock clip while leaving the hero skeleton untouched.",
                    nullptr, floating, measuring)) {
                k::VGap(12);
                const auto scene_ptr = editor_scene_sandbox_snapshot();
                std::vector<std::uint32_t> hero_uids;
                std::vector<std::string> hero_names;
                std::vector<std::string> hero_models;
                std::vector<const char*> hero_ptrs;
                int sel_hero_idx = -1;
                if (scene_ptr) {
                    const unsigned sc_n =
                        std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems));
                    for (unsigned i = 0; i < sc_n; ++i) {
                        const auto& it = scene_ptr->items[i];
                        if (!it.rig())
                            continue;
                        if (d.anim_mod_hero_uid == it.uid)
                            sel_hero_idx = int(hero_uids.size());
                        else if (d.anim_mod_hero_uid == 0u && scene_ptr->selected == i)
                            sel_hero_idx = int(hero_uids.size());
                        hero_uids.push_back(it.uid);
                        hero_names.emplace_back(it.name[0] ? it.name : "Hero");
                        hero_models.emplace_back(it.model);
                    }
                }
                if (hero_uids.empty()) {
                    k::Notice("Place a hero character on Stage to export an animation mod.");
                } else {
                    if (sel_hero_idx < 0)
                        sel_hero_idx = 0;
                    d.anim_mod_hero_uid = hero_uids[std::size_t(sel_hero_idx)];
                    for (const auto& nm : hero_names)
                        hero_ptrs.push_back(nm.c_str());

                    k::BeginRow(34, 10);
                    k::Label("Hero", 84);
                    if (k::Dropdown("##anim-mod-hero", &sel_hero_idx, hero_ptrs.data(),
                                    int(hero_ptrs.size()), 0, locked)) {
                        d.anim_mod_hero_uid = hero_uids[std::size_t(sel_hero_idx)];
                        d.anim_mod_donor[0] = '\0';
                    }
                    k::EndRow();

                    // Gather target clip suggestions from active timeline strip or rig catalog.
                    const std::uint32_t hero_uid = d.anim_mod_hero_uid;
                    const std::string& hero_model = hero_models[std::size_t(sel_hero_idx)];
                    const auto catalog = sr::clip_catalog(hero_model.c_str(), false);
                    const auto tl_ptr = editor_scene_anim_snapshot();
                    std::uint32_t active_clip_id = 0u;
                    if (tl_ptr) {
                        for (const auto& st : tl_ptr->strips) {
                            if (st.uid == hero_uid && st.clip_id != 0u) {
                                active_clip_id = st.clip_id;
                                break;
                            }
                        }
                    }
                    std::vector<std::uint32_t> clip_ids;
                    std::vector<std::string> clip_labels;
                    std::vector<std::string> clip_paths;
                    std::vector<const char*> clip_ptrs;
                    int cur_clip_idx = 0;
                    auto slugify = [](std::string_view src) {
                        std::string out;
                        out.reserve(src.size());
                        for (unsigned char ch : src) {
                            if (std::isalnum(ch))
                                out.push_back(char(std::tolower(ch)));
                            else if (out.empty() || out.back() != '_')
                                out.push_back('_');
                        }
                        while (!out.empty() && out.back() == '_')
                            out.pop_back();
                        return out.empty() ? std::string("clip") : out;
                    };
                    std::string hero_slug = slugify(hero_names[std::size_t(sel_hero_idx)]);
                    std::string clip_dir = "models/heroes_staging/" + hero_slug + "/clips/";
                    {
                        std::string norm_model = hero_model;
                        for (char& ch : norm_model)
                            ch = (ch == '\\') ? '/' : char(std::tolower(static_cast<unsigned char>(ch)));
                        const std::size_t slash = norm_model.rfind('/');
                        if (slash != std::string::npos && slash > 0u)
                            clip_dir = norm_model.substr(0u, slash) + "/clips/";
                    }
                    if (catalog) {
                        const std::size_t max_c = std::min<std::size_t>(catalog->rows.size(), 32u);
                        for (std::size_t ci = 0; ci < max_c; ++ci) {
                            const auto& cr = catalog->rows[ci];
                            if (cr.id == active_clip_id)
                                cur_clip_idx = int(clip_ids.size());
                            clip_ids.push_back(cr.id);
                            clip_labels.push_back(cr.name);
                            clip_paths.push_back(clip_dir + slugify(cr.name) + ".vnmclip_c");
                        }
                    }
                    if (d.anim_mod_donor[0] == '\0') {
                        if (!clip_paths.empty())
                            std::snprintf(d.anim_mod_donor, sizeof(d.anim_mod_donor), "%s",
                                          clip_paths[std::size_t(cur_clip_idx)].c_str());
                        else
                            std::snprintf(d.anim_mod_donor, sizeof(d.anim_mod_donor),
                                          "%sidle.vnmclip_c", clip_dir.c_str());
                    }
                    std::uint32_t chosen_clip_id =
                        !clip_ids.empty() ? clip_ids[std::size_t(cur_clip_idx)] : active_clip_id;
                    if (!clip_labels.empty()) {
                        for (const auto& cl : clip_labels)
                            clip_ptrs.push_back(cl.c_str());
                        k::VGap(8);
                        k::BeginRow(34, 10);
                        k::Label("Replace clip", 84);
                        if (k::Dropdown("##anim-mod-clip-drop", &cur_clip_idx, clip_ptrs.data(),
                                        int(clip_ptrs.size()), 0, locked)) {
                            chosen_clip_id = clip_ids[std::size_t(cur_clip_idx)];
                            std::snprintf(d.anim_mod_donor, sizeof(d.anim_mod_donor), "%s",
                                          clip_paths[std::size_t(cur_clip_idx)].c_str());
                        }
                        k::EndRow();
                    }
                    k::VGap(8);
                    k::Disclosure("Custom clip path##anim-mod-path-disc", &d.anim_mod_path_open);
                    if (d.anim_mod_path_open) {
                        k::VGap(6);
                        k::InputField("##anim-mod-donor", d.anim_mod_donor,
                                      int(sizeof(d.anim_mod_donor)), 0);
                    }
                    k::VGap(12);
                    const bool can_export =
                        live && !locked && !recording && !finishing && !s.playing &&
                        hero_uid != 0u && d.anim_mod_donor[0] != '\0';
                    if (k::Button("Export .vpk##anim-mod-export", 0, k::Btn::Primary,
                                  !can_export) &&
                        !measuring) {
                        std::uint64_t h = 14695981039346656037ull;
                        for (const char* cp = d.anim_mod_donor; *cp; ++cp) {
                            h ^= std::uint8_t(*cp);
                            h *= 1099511628211ull;
                        }
                        d.send_pose(EditorAction::ExportVnmClipMod, double(hero_uid),
                                    {double(chosen_clip_id), double(std::uint32_t(h & 0xFFFFFFFFu)),
                                     double(std::uint32_t(h >> 32))});
                    }
                    k::VGap(8);
                    k::Text("Matches clip FPS & length. Keeps skeleton untouched.",
                            t::text_dim, k::Role::Small, 30);
                }
            }
        }
        break;
    }
    case Sec::SceneObjects:
    case Sec::SceneInspector:
    case Sec::LibraryAssets:
    case Sec::WeatherMain:
    case Sec::WeatherWind:
    case Sec::WeatherPrecip:
    case Sec::WeatherFog:
    case Sec::WeatherSky:
    case Sec::WeatherGround:
    case Sec::WeatherLens:
    case Sec::WeatherParticles:
        draw_stage_sandbox_section(s, section_idx, floating, measuring);
        break;
    case Sec::FxPreview:
        if (draw_kara_section_header(
                d, sec, section_idx, "Stage FX",
                "Browse stock Deadlock particle effects. Hover a row to preview live in 3D; "
                "click to place at the playhead (Shift+click to stack).",
                nullptr, floating, measuring)) {
            k::VGap(15);
            draw_stage_fx_browser_column(s, measuring, false);
        }
        break;
    case Sec::FxFilter:
        if (draw_kara_section_header(
                d, sec, section_idx, "Live FX filter",
                "The effects that play right now. Hide the ones you do not want in the shot, or "
                "solo one.",
                nullptr, floating, measuring)) {
            k::VGap(15);
            draw_live_fx_filter(s, locked, false);
        }
        break;
    case Sec::RigQuick:
    case Sec::RigIk:
    case Sec::RigHands:
    case Sec::RigFace:
    case Sec::RigExtras:
    case Sec::RigAppearance:
    case Sec::RigBone:
    case Sec::RigShader:
        draw_stage_rig_section(s, section_idx, floating, measuring);
        break;
    case Sec::SettingsGizmos: {
        auto& sandbox = d.sandbox;
        const double now_t = ImGui::GetTime();
        if (const auto scene_ptr = editor_scene_sandbox_snapshot()) {
            sandbox.catalog_cache.update(std::string_view(scene_ptr->cache_dir.data()), now_t);
            viewport_settings_load(sandbox, sandbox.catalog_cache.cache_dir());
        }
        if (draw_kara_section_header(d, sec, section_idx, "Viewport gizmos", nullptr, nullptr,
                                     floating, measuring)) {
            k::VGap(12);
            bool settings_changed = false;
            const struct {
                const char* label;
                float* target;
            } kScaleRows[2]{{"3D gizmos & rings##rail-gizmo-size", &sandbox.gizmo_scale},
                            {"Bone dots & IK##rail-bone-size", &sandbox.bone_dot_scale}};
            for (int ri = 0; ri < 2; ++ri) {
                if (ri)
                    k::VGap(10);
                float pct = std::round(std::clamp(*kScaleRows[ri].target, 0.5f, 2.0f) * 100.0f);
                auto opts = f::Resets(100.0f);
                opts.snapStep = 10.0f;
                const auto e =
                    f::SliderLine(kScaleRows[ri].label, &pct, 50.0f, 200.0f, "%.0f %%", 122, 0, opts);
                if (!measuring && (e.changed || e.released)) {
                    *kScaleRows[ri].target = std::clamp(pct / 100.0f, 0.5f, 2.0f);
                    if (e.released)
                        settings_changed = true;
                }
            }
            k::VGap(12);
            if (k::Checkbox("Constant screen-space size##rail-gizmo-const",
                            &sandbox.gizmo_constant_screen) &&
                !measuring)
                settings_changed = true;
            k::VGap(10);
            if (k::Checkbox("Shape rig bone controls##rail-shape-rig",
                            &sandbox.rig_shape_controls) &&
                !measuring)
                settings_changed = true;
            k::VGap(14);
            const bool modified = std::abs(sandbox.gizmo_scale - 1.0f) > 0.005f ||
                                  std::abs(sandbox.bone_dot_scale - 1.0f) > 0.005f ||
                                  sandbox.gizmo_constant_screen || sandbox.rig_shape_controls;
            k::BeginRow(30, 8);
            if (k::Button("Reset defaults##rail-settings-reset", k::HUG, k::Btn::Quiet,
                          !modified) &&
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
        }
        break;
    }
    case Sec::MapPieces: {
        f::Greyed dim(!live, !visual_live);
        const auto map_ptr = editor_map_edit_snapshot();
        const map_edit_wire::Config map_cfg = map_ptr ? *map_ptr : map_edit_wire::Config{};
        std::vector<unsigned> piece_indices;
        for (unsigned i = 0; i < map_cfg.count && i < map_edit_wire::kMaxEdits; ++i)
            if (map_cfg.rows[i].kind == map_edit_wire::kKindPiece)
                piece_indices.push_back(i);
        char piece_badge[32]{};
        if (!piece_indices.empty())
            std::snprintf(piece_badge, sizeof(piece_badge), "%zu edited", piece_indices.size());
        if (draw_kara_section_header(d, sec, section_idx, "Map pieces", nullptr,
                                     piece_badge[0] ? piece_badge : nullptr, floating, measuring)) {
            k::VGap(12);
            const char* pick_lbl = map_cfg.piece_pick_mode ? "Done editing pieces###map-piece-pick"
                                                           : "Edit map pieces###map-piece-pick";
            if (k::Button(pick_lbl, 0,
                          map_cfg.piece_pick_mode ? k::Btn::Primary : k::Btn::Secondary, locked) &&
                !measuring) {
                d.send_pose(EditorAction::MapEditAction,
                            double(map_edit_wire::kOpTogglePiecePick),
                            {map_cfg.piece_pick_mode ? 0.0 : 1.0});
            }
            if (map_cfg.piece_pick_mode) {
                k::VGap(6);
                k::Text("Blue boxes move or hide. Gold boxes hide only.", t::text_dim,
                        k::Role::Small, 16);
            }
            const auto* sel_row = map_cfg.selected_row();
            if (sel_row && sel_row->kind == map_edit_wire::kKindPiece) {
                k::VGap(10);
                k::Divider();
                k::VGap(10);
                const char* sel_name = sel_row->label[0] ? sel_row->label : "Map piece";
                const char* sel_state = sel_row->hidden      ? "Hidden"
                                        : sel_row->transformed ? "Moved"
                                                               : "Selected";
                const ImVec4 sel_col = sel_row->hidden      ? t::danger
                                       : sel_row->transformed ? t::key_gold
                                                              : t::text_dim;
                const float st_w = std::ceil(k::TextWidth(sel_state, k::Role::Small));
                k::BeginRow(20, 8);
                const std::string fit_sel =
                    k::FitText(sel_name, std::max(80.0f, k::Avail() - st_w - 8.0f),
                               k::Role::BodyMedium);
                k::Text(fit_sel.c_str(), t::text_primary, k::Role::BodyMedium, 20);
                k::Spring(st_w);
                k::Text(sel_state, sel_col, k::Role::Small, 20, st_w, k::Align::Right);
                k::EndRow();
                if (map_cfg.piece_pick_mode) {
#ifdef _WIN32
                    const bool sel_movable =
                        map_edit_runtime::is_piece_movable(sel_row->piece_key);
#else
                    const bool sel_movable = true;
#endif
                    if (sel_movable) {
                        k::VGap(8);
                        static const char* const kMapTools[3]{"Move", "Rotate", "Scale"};
                        int tool_i = std::clamp(d.sandbox.tool, 0, 2);
                        if (k::Segmented("##map-piece-tool", &tool_i, kMapTools, 3, 0, locked) &&
                            !measuring) {
                            d.sandbox.tool = tool_i;
                            d.map_piece_tool = tool_i;
                        }
                    } else {
                        k::VGap(6);
                        k::Text("Baked map geometry can be hidden, not moved.", t::text_dim,
                                k::Role::Small, 16);
                    }
                }
                k::VGap(8);
                k::BeginRow(30, 8);
                const float half_w = std::floor((k::Avail() - 8.0f) * 0.5f);
                if (k::Button(sel_row->hidden ? "Show##map-sel-hide" : "Hide##map-sel-hide",
                              half_w,
                              sel_row->hidden ? k::Btn::Primary : k::Btn::Secondary, locked) &&
                    !measuring) {
                    d.send_pose(EditorAction::MapEditAction, double(map_edit_wire::kOpSetHidden),
                                {double(sel_row->uid), sel_row->hidden ? 0.0 : 1.0});
                }
                if (k::Button("Reset##map-sel-reset", 0, k::Btn::Secondary, locked) &&
                    !measuring) {
                    d.send_pose(EditorAction::MapEditAction, double(map_edit_wire::kOpResetOne),
                                {double(sel_row->uid)});
                }
                k::EndRow();
            }
            if (!piece_indices.empty()) {
                k::VGap(10);
                k::Divider();
                k::VGap(10);
                char hdr[48];
                std::snprintf(hdr, sizeof(hdr), "Edited pieces (%zu)", piece_indices.size());
                const float rst_all_w = std::ceil(k::TextWidth("Restore all")) + 14.0f;
                k::BeginRow(22, 8);
                k::Label(hdr, std::max(100.0f, k::Avail() - rst_all_w - 8.0f));
                k::Spring(rst_all_w);
                if (k::Button("Restore all##map-pieces-restore", rst_all_w, k::Btn::Quiet,
                              locked) &&
                    !measuring) {
                    d.send_pose(EditorAction::MapEditAction,
                                double(map_edit_wire::kOpRestoreAllPieces), {});
                }
                k::EndRow();
                k::VGap(6);
                auto draw_eye_btn = [&](const char* id, bool is_hidden, bool dis) {
                    const float sc = k::Scale();
                    const ImRect r = k::Place(28.0f, 26.0f);
                    const ImGuiID gid = ImGui::GetID(id);
                    ImGui::ItemAdd(r, gid);
                    bool hov = false, held = false;
                    const bool clk = !dis && ImGui::ButtonBehavior(r, gid, &hov, &held);
                    if (hov && !dis)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    auto* bdl = ImGui::GetWindowDrawList();
                    const ImVec4 bg = dis    ? t::bg_field_soft
                                      : held ? t::button_pressed
                                      : hov  ? t::button_hover
                                             : t::button_default;
                    bdl->AddRectFilled(r.Min, r.Max, t::U32(bg), 4.0f * sc);
                    const ImVec2 c((r.Min.x + r.Max.x) * 0.5f, (r.Min.y + r.Max.y) * 0.5f);
                    const ImU32 ic = t::U32(is_hidden ? t::text_dim
                                                      : (hov ? t::text_primary : t::text_hover));
                    rail_icons::DrawRail(bdl, rail_icons::Rail::Look, c, sc * 0.62f, ic);
                    if (is_hidden)
                        bdl->AddLine(ImVec2(c.x - 6.0f * sc, c.y + 5.0f * sc),
                                     ImVec2(c.x + 6.0f * sc, c.y - 5.0f * sc), ic,
                                     std::max(1.2f, 1.3f * sc));
                    if (hov)
                        k::ShowTooltip(is_hidden ? "Show piece." : "Hide piece.");
                    return clk;
                };
                const std::size_t max_shown = std::min<std::size_t>(piece_indices.size(), 8u);
                for (std::size_t pi = 0; pi < max_shown; ++pi) {
                    if (pi > 0)
                        k::VGap(4);
                    const auto& row = map_cfg.rows[piece_indices[pi]];
                    const bool is_sel = map_cfg.selected_index == int(piece_indices[pi]);
                    const char* pname = row.label[0] ? row.label : "Map piece";
                    const char* pstate = row.hidden      ? "Hidden"
                                         : row.transformed ? "Moved"
                                                           : "Edited";
                    const ImVec4 pcol = row.hidden      ? t::danger
                                        : row.transformed ? t::key_gold
                                                          : t::text_dim;
                    const float sc = k::Scale();
                    const float row_w = k::Avail();
                    const ImVec2 row_pos = k::CursorScreenPos();
                    if (!measuring && is_sel) {
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            row_pos, ImVec2(row_pos.x + row_w * sc, row_pos.y + 26.0f * sc),
                            t::U32(t::list_selected), 4.0f * sc);
                    }
                    k::BeginRow(26, 6);
                    const float pill_w = 50.0f;
                    const float acts_w = pill_w + 8.0f + 28.0f + 6.0f + 26.0f;
                    const float name_w = std::max(72.0f, k::Avail() - acts_w - 6.0f);
                    {
                        const ImRect nr = k::Place(name_w, 26.0f);
                        char sel_id[48];
                        std::snprintf(sel_id, sizeof(sel_id), "##map-piece-sel-%u", row.uid);
                        const ImGuiID ngid = ImGui::GetID(sel_id);
                        ImGui::ItemAdd(nr, ngid);
                        bool nhov = false, nheld = false;
                        const bool nclk =
                            !locked && ImGui::ButtonBehavior(nr, ngid, &nhov, &nheld);
                        if (nhov && !locked)
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        if (!measuring) {
                            auto* ndl = ImGui::GetWindowDrawList();
                            if (nhov && !is_sel)
                                ndl->AddRectFilled(
                                    row_pos, ImVec2(row_pos.x + row_w * sc, row_pos.y + 26.0f * sc),
                                    t::U32(t::list_hover), 4.0f * sc);
                            const std::string fit_p =
                                k::FitText(pname, name_w - 12.0f, k::Role::Small);
                            k::PaintText(ndl, k::Role::Small, fit_p.c_str(),
                                         ImVec2(nr.Min.x + 8.0f * sc, nr.Min.y + 5.0f * sc), 16.0f,
                                         t::U32(is_sel ? t::text_primary : t::text_hover));
                        }
                        if (nclk && !measuring) {
                            d.sandbox.tool = 0;
                            d.map_piece_tool = 0;
                            d.send_pose(EditorAction::MapEditAction,
                                        double(map_edit_wire::kOpSelectUid), {double(row.uid)});
                        }
                    }
                    k::Text(pstate, pcol, k::Role::Small, 26, pill_w, k::Align::Right);
                    k::HGap(2);
                    char eye_id[36];
                    std::snprintf(eye_id, sizeof(eye_id), "##map-piece-eye-%u", row.uid);
                    if (draw_eye_btn(eye_id, row.hidden, locked) && !measuring) {
                        d.send_pose(EditorAction::MapEditAction,
                                    double(map_edit_wire::kOpSetHidden),
                                    {double(row.uid), row.hidden ? 0.0 : 1.0});
                    }
                    char rst_id[40];
                    std::snprintf(rst_id, sizeof(rst_id), "\xC3\x97##map-piece-rst-%u", row.uid);
                    if (k::Button(rst_id, 26.0f, k::Btn::Secondary, locked) && !measuring) {
                        d.send_pose(EditorAction::MapEditAction,
                                    double(map_edit_wire::kOpResetOne), {double(row.uid)});
                    }
                    k::ItemTooltip("Restore this piece.");
                    k::EndRow();
                }
                if (piece_indices.size() > max_shown) {
                    k::VGap(4);
                    char more[48];
                    std::snprintf(more, sizeof(more), "+%zu more edited pieces",
                                  piece_indices.size() - max_shown);
                    k::Text(more, t::text_dim, k::Role::Small, 16);
                }
            }
        }
        break;
    }
    case Sec::MapLamps: {
        f::Greyed dim(!live, !visual_live);
        const auto map_ptr = editor_map_edit_snapshot();
        const map_edit_wire::Config map_cfg = map_ptr ? *map_ptr : map_edit_wire::Config{};
        std::vector<unsigned> lamp_indices;
        for (unsigned i = 0; i < map_cfg.count && i < map_edit_wire::kMaxEdits; ++i)
            if (map_cfg.rows[i].kind == map_edit_wire::kKindLamp)
                lamp_indices.push_back(i);
        char lamp_badge[32]{};
        if (map_cfg.all_lights_off)
            std::snprintf(lamp_badge, sizeof(lamp_badge), "All off");
        else if (!lamp_indices.empty())
            std::snprintf(lamp_badge, sizeof(lamp_badge), "%zu muted", lamp_indices.size());
        if (draw_kara_section_header(d, sec, section_idx, "Map lamps", nullptr,
                                     lamp_badge[0] ? lamp_badge : nullptr, floating, measuring)) {
            k::VGap(12);
            bool all_off = map_cfg.all_lights_off;
            if (k::Checkbox("All lights off##map-all-lights-off", &all_off, locked) &&
                !measuring) {
                d.send_pose(EditorAction::MapEditAction,
                            double(map_edit_wire::kOpToggleAllLightsOff),
                            {all_off ? 1.0 : 0.0});
            }
            k::ItemTooltip(
                "Turns off map lamps, baked map lights, and sunlight while keeping metallic reflections and Dolly Stage lights on.");
            k::VGap(8);
            const char* lamp_lbl = map_cfg.lamp_pick_mode ? "Done picking lamps###map-lamp-pick"
                                                          : "Pick lamps to mute###map-lamp-pick";
            if (k::Button(lamp_lbl, 0,
                          map_cfg.lamp_pick_mode ? k::Btn::Primary : k::Btn::Secondary,
                          locked || map_cfg.all_lights_off) &&
                !measuring) {
                d.send_pose(EditorAction::MapEditAction,
                            double(map_edit_wire::kOpToggleLampPick),
                            {map_cfg.lamp_pick_mode ? 0.0 : 1.0});
            }
            if (map_cfg.lamp_pick_mode) {
                k::VGap(6);
                k::Text("Click a lamp marker in the viewport to mute or unmute it.", t::text_dim,
                        k::Role::Small, 16);
            }
            if (!lamp_indices.empty()) {
                k::VGap(10);
                k::Divider();
                k::VGap(10);
                char hdr[48];
                std::snprintf(hdr, sizeof(hdr), "Muted lamps (%zu)", lamp_indices.size());
                const float unm_all_w = std::ceil(k::TextWidth("Unmute all")) + 14.0f;
                k::BeginRow(22, 8);
                k::Label(hdr, std::max(100.0f, k::Avail() - unm_all_w - 8.0f));
                k::Spring(unm_all_w);
                if (k::Button("Unmute all##map-lamps-restore", unm_all_w, k::Btn::Quiet, locked) &&
                    !measuring) {
                    d.send_pose(EditorAction::MapEditAction,
                                double(map_edit_wire::kOpRestoreAllLamps), {});
                }
                k::EndRow();
                k::VGap(6);
                const std::size_t max_lamps = std::min<std::size_t>(lamp_indices.size(), 8u);
                for (std::size_t li = 0; li < max_lamps; ++li) {
                    if (li > 0)
                        k::VGap(4);
                    const auto& row = map_cfg.rows[lamp_indices[li]];
                    const char* lname = row.label[0] ? row.label : "Map lamp";
                    k::BeginRow(26, 8);
                    const float btn_w = 64.0f;
                    const float name_w = std::max(80.0f, k::Avail() - btn_w - 8.0f);
                    const std::string fit_l = k::FitText(lname, name_w, k::Role::Small);
                    k::Text(fit_l.c_str(), t::text_primary, k::Role::Small, 26, name_w);
                    char unm_id[44];
                    std::snprintf(unm_id, sizeof(unm_id), "Unmute##map-lamp-unmute-%u", row.uid);
                    k::Spring(btn_w);
                    if (k::Button(unm_id, btn_w, k::Btn::Secondary, locked) && !measuring) {
                        d.send_pose(EditorAction::MapEditAction,
                                    double(map_edit_wire::kOpResetOne), {double(row.uid)});
                    }
                    k::EndRow();
                }
                if (lamp_indices.size() > max_lamps) {
                    k::VGap(4);
                    char more[48];
                    std::snprintf(more, sizeof(more), "+%zu more muted lamps",
                                  lamp_indices.size() - max_lamps);
                    k::Text(more, t::text_dim, k::Role::Small, 16);
                }
            }
            if (!s.stage) {
                k::VGap(10);
                k::Divider();
                k::VGap(10);
                k::Label("Minimap");
                k::VGap(6);
                const auto prj = editor_proj_follow_v2_config();
                bool invert_map = prj.invert_map || map_cfg.invert_map;
                if (k::Checkbox("Invert minimap##map-invert-minimap", &invert_map, locked) &&
                    !measuring) {
                    d.send_pose(EditorAction::SetProjectileFollowV2,
                                double(proj_follow_wire::kOpSetInvertMap),
                                {invert_map ? 1.0 : 0.0});
                }
                k::ItemTooltip("Rotates the replay minimap 180 degrees.");
            }
        }
        break;
    }
    case Sec::MapSun: {
        f::Greyed dim(!live, !visual_live);
        namespace dxr = dxr_sun_wire;
        const auto sun_ptr = editor_dxr_sun_snapshot();
        const dxr::Config sun_cfg = sun_ptr ? *sun_ptr : dxr::Config{};
        const auto sun_st = dxr_sun_dx11::backend_status();
        const double now_sun = ImGui::GetTime();
        auto& sui = d.dxr_sun_ui;
        if (!sui.sun_dirty && now_sun >= sui.sun_hold_until) {
            for (int c = 0; c < 3; ++c)
                sui.sun_color[c] = sun_cfg.sun_color_rgb[c];
        }
        if (!sui.shadow_dirty && now_sun >= sui.shadow_hold_until) {
            for (int c = 0; c < 3; ++c)
                sui.shadow_tint[c] = sun_cfg.shadow_tint_rgb[c];
        }
        auto preset_badge = [&](std::uint32_t p) -> const char* {
            switch (p) {
            case dxr::kPresetGolden: return "Golden";
            case dxr::kPresetNoon: return "Noon";
            case dxr::kPresetDusk: return "Dusk";
            case dxr::kPresetLowDrama: return "Low";
            default: return "Custom";
            }
        };
        const char* sun_badge = sun_cfg.enabled() ? preset_badge(sun_cfg.preset) : nullptr;
        if (draw_kara_section_header(
                d, sec, section_idx, "Sun & Ray Shadows",
                "Adjustable directional sun shadows with automatic DXR 1.1 hardware raytracing "
                "or depth-raymarch fallback.",
                sun_badge, floating, measuring)) {
            k::VGap(12);
            bool sun_en = sun_cfg.enabled();
            if (k::Checkbox("Custom sun shadows##map-sun-enabled", &sun_en, locked) &&
                !measuring) {
                d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetEnabled),
                            {sun_en ? 1.0 : 0.0});
            }
            k::VGap(4);
            {
                char status_line[96]{};
                const bool dxr_active = (sun_st.backend == dxr_sun_dx11::BackendKind::Dxr11);
                const bool dxr_ready = sun_st.dxr_supported && !sun_st.wine_detected;
                const char* backend_lbl = dxr_active ? "DXR 1.1 (RTX)"
                                          : dxr_ready ? "Depth raymarch (DXR ready)"
                                                      : "Depth raymarch";
                if (sun_cfg.enabled() && sun_st.last_ms > 0.005)
                    std::snprintf(status_line, sizeof(status_line), "%s \xC2\xB7 %.2f ms",
                                  backend_lbl, sun_st.last_ms);
                else
                    std::snprintf(status_line, sizeof(status_line), "%s", backend_lbl);
                k::Text(status_line, t::text_dim, k::Role::Small, 16);
            }
            k::VGap(10);
            {
                struct SunPresetBtn {
                    std::uint32_t preset;
                    const char* label;
                };
                static constexpr SunPresetBtn kSunPresets[4] = {
                    {dxr::kPresetGolden, "Golden"},
                    {dxr::kPresetNoon, "Noon"},
                    {dxr::kPresetDusk, "Dusk"},
                    {dxr::kPresetLowDrama, "Low"},
                };
                k::BeginRow(28, 4);
                const float pw = std::floor((k::Avail() - 12.0f) * 0.25f);
                for (int pi = 0; pi < 4; ++pi) {
                    char pid[40];
                    std::snprintf(pid, sizeof(pid), "%s##map-sun-pre-%u", kSunPresets[pi].label,
                                  kSunPresets[pi].preset);
                    const bool active_p =
                        sun_cfg.enabled() && sun_cfg.preset == kSunPresets[pi].preset;
                    if (k::Tab(pid, active_p, pi == 3 ? 0.0f : pw, locked) && !measuring) {
                        sui.sun_hold_until = sui.shadow_hold_until = -1.0;
                        d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetPreset),
                                    {double(kSunPresets[pi].preset), 1.0});
                    }
                }
                k::EndRow();
            }
            k::VGap(12);
            {
                f::Greyed sun_off(!sun_cfg.enabled() || locked);
                stream_scene_slider(
                    d, "Azimuth###map-sun-az", double(sun_cfg.azimuth_deg), dxr::kAzimuthMin,
                    dxr::kAzimuthMax, "%.0f\xC2\xB0", 104, f::Resets(42.0f), now_sun, measuring,
                    "Sun compass angle around the map.", [&](double v) {
                        return d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetAngles),
                                           {std::clamp(v, double(dxr::kAzimuthMin),
                                                       double(dxr::kAzimuthMax)),
                                            double(sun_cfg.elevation_deg),
                                            double(sun_cfg.softness_deg)});
                    });
                k::VGap(8);
                stream_scene_slider(
                    d, "Elevation###map-sun-el", double(sun_cfg.elevation_deg), dxr::kElevationMin,
                    dxr::kElevationMax, "%.0f\xC2\xB0", 104, f::Resets(22.0f), now_sun, measuring,
                    "Sun height above the horizon. Lower angles cast longer shadows.",
                    [&](double v) {
                        return d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetAngles),
                                           {double(sun_cfg.azimuth_deg),
                                            std::clamp(v, double(dxr::kElevationMin),
                                                       double(dxr::kElevationMax)),
                                            double(sun_cfg.softness_deg)});
                    });
                k::VGap(8);
                stream_scene_slider(
                    d, "Shadow darkness###map-sun-dark", double(sun_cfg.shadow_darkness),
                    dxr::kShadowDarknessMin, dxr::kShadowDarknessMax, "%.2f", 104,
                    f::Resets(0.65f), now_sun, measuring,
                    "How deeply occluded surfaces darken in shadow.", [&](double v) {
                        return d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetLook),
                                           {std::clamp(v, 0.0, 1.0), double(sun_cfg.sun_intensity),
                                            double(sun_cfg.bounce_lift), 0.0, 0.0, 0.0});
                    });
                k::VGap(8);
                stream_scene_slider(
                    d, "Softness###map-sun-soft", double(sun_cfg.softness_deg), dxr::kSoftnessMin,
                    dxr::kSoftnessMax, "%.2f\xC2\xB0", 104, f::Resets(1.6f), now_sun, measuring,
                    "Sun disc angular radius controlling penumbra softness.", [&](double v) {
                        return d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetAngles),
                                           {double(sun_cfg.azimuth_deg),
                                            double(sun_cfg.elevation_deg),
                                            std::clamp(v, double(dxr::kSoftnessMin),
                                                       double(dxr::kSoftnessMax))});
                    });
                k::VGap(8);
                stream_scene_slider(
                    d, "Sun lift###map-sun-lift", double(sun_cfg.sun_intensity),
                    dxr::kSunIntensityMin, dxr::kSunIntensityMax, "%.2f", 104, f::Resets(1.25f),
                    now_sun, measuring, "Direct sunlight warmth and highlight lift on lit faces.",
                    [&](double v) {
                        return d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetLook),
                                           {double(sun_cfg.shadow_darkness),
                                            std::clamp(v, double(dxr::kSunIntensityMin),
                                                       double(dxr::kSunIntensityMax)),
                                            double(sun_cfg.bounce_lift), 0.0, 0.0, 0.0});
                    });
                k::VGap(8);
                k::BeginRow(34, 8);
                k::Label("Sun", 36);
                {
                    ColorSwatchOpts o{"##map-sun-col-sw", "##map-sun-col-pop", "##map-sun-col-hsv",
                                      "Pick direct sunlight tint colour."};
                    o.hand_cursor = true;
                    o.check_disabled = true;
                    o.frame_style = true;
                    o.popup_open_out = &sandbox_color_popup_;
                    kara_color_swatch_popup(
                        sui.sun_color, sui.sun_dirty, sui.sun_commit_at, now_sun, measuring, o,
                        [&](const double c[3]) {
                            if (d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetSunColor),
                                            {std::clamp(c[0], 0.0, 1.0),
                                             std::clamp(c[1], 0.0, 1.0),
                                             std::clamp(c[2], 0.0, 1.0)}))
                                sui.sun_hold_until = now_sun + 0.8;
                        },
                        [] {});
                }
                k::Spring(54.0f + 8.0f + 96.0f);
                k::Label("Shadow", 54);
                {
                    ColorSwatchOpts o{"##map-sun-shd-sw", "##map-sun-shd-pop", "##map-sun-shd-hsv",
                                      "Pick cool ambient shadow tint colour."};
                    o.hand_cursor = true;
                    o.check_disabled = true;
                    o.frame_style = true;
                    o.popup_open_out = &sandbox_color_popup_;
                    kara_color_swatch_popup(
                        sui.shadow_tint, sui.shadow_dirty, sui.shadow_commit_at, now_sun,
                        measuring, o,
                        [&](const double c[3]) {
                            if (d.send_pose(EditorAction::SetDxrSun,
                                            double(dxr::kOpSetShadowTint),
                                            {std::clamp(c[0], 0.0, 1.0),
                                             std::clamp(c[1], 0.0, 1.0),
                                             std::clamp(c[2], 0.0, 1.0)}))
                                sui.shadow_hold_until = now_sun + 0.8;
                        },
                        [] {});
                }
                k::EndRow();
                k::VGap(8);
                stream_scene_slider(
                    d, "Bounce lift###map-sun-bounce", double(sun_cfg.bounce_lift),
                    dxr::kBounceLiftMin, dxr::kBounceLiftMax, "%.2f", 104, f::Resets(0.20f),
                    now_sun, measuring, "Soft indirect sky bounce filling deep shadows.",
                    [&](double v) {
                        return d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpSetLook),
                                           {double(sun_cfg.shadow_darkness),
                                            double(sun_cfg.sun_intensity),
                                            std::clamp(v, 0.0, 1.0), 0.0, 0.0, 0.0});
                    });
            }
            k::VGap(12);
            k::BeginRow(30, 8);
            if (k::Button("Reset sun##map-sun-reset", 0, k::Btn::Secondary, locked) &&
                !measuring) {
                sui.sun_hold_until = sui.shadow_hold_until = -1.0;
                d.send_pose(EditorAction::SetDxrSun, double(dxr::kOpReset), {});
            }
            k::EndRow();
        }
        break;
    }
    default:
        break;
    }

    if (!floating && !measuring && tab_for_slot >= 0) {
        const float end_y_px = std::max(start_y_px + 20.f * k::Scale(), k::CursorScreenPos().y);
        sec.frame_slots.push_back(
            {section_idx, tab_for_slot, col_for_slot, order_for_slot,
             ImRect(ImVec2(col_x0_px, start_y_px), ImVec2(col_x0_px + col_w_px, end_y_px))});
    }
    d.measuring = prev_measuring;
}
void OverlayPanel::draw_kara_drawer(const EditorSnapshot& s, unsigned tab, bool measuring) {
    auto& d = *rail_design_;
    d.measuring = measuring;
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
    if (!measuring && tab != 5 && tab != 6 && tab != 7 && tab != 8 && tab != 9 && tab != 10 &&
        tab != 11 && tab != 15 &&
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
    const int layout_mode = rail_mode_ == 1 ? 1 : 0;
    if (RailDesignState::is_customizable_tab(tab, layout_mode)) {
        auto& sec = d.sections_for(layout_mode);
        sec.ensure_init();
        if (!measuring) {
            if (tab == kRailTabWeather)
                d.sandbox.page = 0;
            else if (tab == kRailTabLibrary)
                d.sandbox.page = 1;
            else if (tab == kRailTabScene && rail_stage_layout())
                d.sandbox.page = 2;
        }
        // Resolve Rig character/context once when rendering the Rig drawer.
        std::vector<unsigned> rig_chars;
        unsigned rig_sel = 0;
        const SceneSandboxConfig* rig_scene_ptr = nullptr;
        std::shared_ptr<const SceneSandboxConfig> rig_scene_hold;
        std::shared_ptr<const scene_sandbox_runtime::RigInfo> rig_info_hold;
        rig::Pose rig_keyed_pose;
        const rig::Pose* rig_pose = nullptr;
        bool rig_has_char = false;
        if (tab == kRailTabRig) {
            rig_scene_hold = editor_scene_sandbox_snapshot();
            rig_scene_ptr = rig_scene_hold.get();
            const unsigned sc_count =
                rig_scene_ptr
                    ? std::min<unsigned>(rig_scene_ptr->count, unsigned(ss::kMaxItems))
                    : 0u;
            if (rig_scene_ptr &&
                rig_resolve_character(d, *rig_scene_ptr, sc_count, measuring, rig_chars, rig_sel)) {
                rig_has_char = true;
                const ss::Item& ritem = rig_scene_ptr->items[rig_sel];
                rig_info_hold = scene_sandbox_runtime::rig_info(ritem.uid);
                const auto rposes = editor_scene_rig_snapshot();
                rig_pose = rig_shown_pose(d.sandbox, ritem.uid, rposes.get(), ImGui::GetTime(),
                                          rig_keyed_pose);
                for (int axis = 0; axis < 3; ++axis)
                    d.sandbox.camera_position[axis] = s.pose[std::size_t(axis)];
                if (d.sandbox.rig_page == 0 && !measuring) {
                    for (std::size_t at = 6; at < std::size(d.sandbox.rig_rects); ++at) {
                        if (at == 28 || at == 34 || at == 35)
                            continue;
                        d.sandbox.rig_rects[at] = ImVec4();
                    }
                }
            }
        }
        int vis_cols[2]{0, 1};
        const int cols = sec.visible_columns(tab, vis_cols);
        auto draw_empty_drop_zone = [&](int col) {
            const float s_px = k::Scale();
            const ImRect box = k::Place(0.0f, 56.0f);
            if (!measuring) {
                auto* dl = ImGui::GetWindowDrawList();
                const ImU32 stroke = t::U32(t::border_default);
                // Kara .dl-drop dashed 360x56 drop zone (overlay.css:101-105).
                const float dash = 6.0f * s_px, gap = 4.0f * s_px, th = std::max(1.0f, s_px);
                for (float x = box.Min.x + 4.f * s_px; x < box.Max.x - 4.f * s_px; x += dash + gap) {
                    const float x1 = std::min(x + dash, box.Max.x - 4.f * s_px);
                    dl->AddLine(ImVec2(x, box.Min.y), ImVec2(x1, box.Min.y), stroke, th);
                    dl->AddLine(ImVec2(x, box.Max.y), ImVec2(x1, box.Max.y), stroke, th);
                }
                for (float y = box.Min.y + 4.f * s_px; y < box.Max.y - 4.f * s_px; y += dash + gap) {
                    const float y1 = std::min(y + dash, box.Max.y - 4.f * s_px);
                    dl->AddLine(ImVec2(box.Min.x, y), ImVec2(box.Min.x, y1), stroke, th);
                    dl->AddLine(ImVec2(box.Max.x, y), ImVec2(box.Max.x, y1), stroke, th);
                }
                const char* msg = "Drag a section here";
                const float mw = k::TextWidth(msg, k::Role::Small);
                k::PaintText(dl, k::Role::Small, msg,
                             ImVec2(box.Min.x + (box.GetWidth() - mw * s_px) * 0.5f,
                                    box.Min.y + (box.GetHeight() - 14.f * s_px) * 0.5f),
                             14.f, t::U32(t::text_dim));
            }
            if (col == vis_cols[0]) {
                bool any_home_away = false;
                for (std::size_t i = 0; i < RailDesignState::kKaraSectionCount; ++i) {
                    if (!RailDesignState::section_in_mode(int(i), layout_mode))
                        continue;
                    if (RailDesignState::home_tab_for(int(i), layout_mode) == tab &&
                        (sec.hidden[i] || sec.floated[i].active || sec.dock[i].tab != tab)) {
                        any_home_away = true;
                        break;
                    }
                }
                if (any_home_away) {
                    k::VGap(10);
                    if (k::Button("Restore sections##sec-restore-tab", 0, k::Btn::Quiet)) {
                        for (std::size_t i = 0; i < RailDesignState::kKaraSectionCount; ++i) {
                            if (RailDesignState::section_in_mode(int(i), layout_mode) &&
                                RailDesignState::home_tab_for(int(i), layout_mode) == tab)
                                sec.return_home(int(i));
                        }
                    }
                }
            }
        };
        auto draw_col = [&](int col) {
            const ImVec2 col_start_px = k::CursorScreenPos();
            const float x0_px = col_start_px.x;
            const float y0_px = col_start_px.y;
            const float w_px = k::Avail() * k::Scale();
            std::vector<int> raw_ids;
            sec.sections_in(tab, col, raw_ids);
            std::vector<int> list_ids;
            list_ids.reserve(raw_ids.size());
            for (int sid : raw_ids) {
                // Weather sub-sections filter by active Weather tab while docked in Weather.
                if (tab == kRailTabWeather) {
                    const int wt = RailDesignState::weather_tab_for_kara_section(sid);
                    if (wt >= 0 && wt != std::clamp(d.weather_tab, 0, 3))
                        continue;
                }
                // Rig Pose sections use the unified A1 Pose Category Bar while docked in Rig.
                if (tab == kRailTabRig) {
                    const int ps = RailDesignState::rig_pose_for_kara_section(sid);
                    if (ps >= 0)
                        continue;
                }
                list_ids.push_back(sid);
            }
            bool drew_rig_content = false;
            if (tab == kRailTabWeather && col == vis_cols[0]) {
                static const char* const kWxTabs[4]{"Conditions", "Sky & fog", "Ground",
                                                    "Particles"};
                d.weather_tab = std::clamp(d.weather_tab, 0, 3);
                if (k::Segmented("##wx-page-tabs", &d.weather_tab, kWxTabs, 4, 0))
                    sec.dirty_measure = true;
                k::VGap(12);
            }
            if (tab == kRailTabRig && col == vis_cols[0] && rig_has_char) {
                const ss::Item& ritem = rig_scene_ptr->items[rig_sel];
                if (d.sandbox.rig_page == 0) {
                    const int active_ps = draw_rig_pose_category_bar(
                        d, &sec, d.sandbox, ritem, rig_info_hold.get(), rig_pose, measuring);
                    rig_pose_section_body(d, d.sandbox, ritem, rig_sel, rig_info_hold.get(),
                                          rig_pose, active_ps, &sandbox_color_popup_);
                    drew_rig_content = true;
                } else if (d.sandbox.rig_page == 1) {
                    clip_page(d, d.sandbox, ritem, rig_sel, rig_pose);
                    drew_rig_content = true;
                } else if (d.sandbox.rig_page == 2) {
                    cloth_page(d, d.sandbox, ritem, rig_sel, rig_info_hold.get(), rig_pose);
                    drew_rig_content = true;
                }
            }
            if (list_ids.empty()) {
                const bool suppress_empty =
                    (tab == kRailTabRig && (!rig_has_char || drew_rig_content) && !sec.drag.active);
                if (!suppress_empty) {
                    if (drew_rig_content)
                        split();
                    draw_empty_drop_zone(col);
                }
            } else {
                if (drew_rig_content)
                    split();
                for (int i = 0; i < int(list_ids.size()); ++i) {
                    if (i > 0) {
                        k::VGap(20);
                        k::Divider();
                        k::VGap(20);
                    }
                    draw_kara_section_card(s, list_ids[i], false, measuring, int(tab), col, i);
                }
            }
            if (tab == kRailTabRig && col == vis_cols[0] && rig_has_char &&
                d.sandbox.rig_page == 0) {
                rig_pose_stage_footer(d, d.sandbox, rig_sel, s.stage, s.hero_take_recording);
            }
            if (tab == 0 && col == vis_cols[0] &&
                (locked || s.busy || s.attach_preview || s.playing)) {
                k::VGap(14);
                k::Divider();
                k::VGap(12);
                k::BeginRow(34, 8);
                if (k::Button("Stop / restore", k::HUG, k::Btn::Secondary))
                    d.send(EditorAction::Stop);
                if (s.attach_preview)
                    k::ItemTooltip("Exit Bone Attach preview and unlock timeline scrubbing.");
                if (locked) {
                    const bool fin = rec.state == video::State::finalizing;
                    if (k::Button(fin ? "Finalizing video..." : "Finish recording", 0,
                                  k::Btn::Primary, fin))
                        d.send(EditorAction::StopVideo);
                }
                k::EndRow();
            }
            if (!measuring) {
                const float y1_px = std::max(y0_px + 56.f * k::Scale(), k::CursorScreenPos().y);
                sec.frame_cols.push_back(
                    {int(tab), col, ImRect(ImVec2(x0_px, y0_px), ImVec2(x0_px + w_px, y1_px))});
            }
        };
        const std::size_t cols_before = sec.frame_cols.size();
        if (cols == 2) {
            k::BeginColumns(50);
            draw_col(vis_cols[0]);
            k::NextColumn();
            draw_col(vis_cols[1]);
            k::EndColumns();
        } else {
            draw_col(vis_cols[0]);
        }
        if (!measuring && sec.frame_cols.size() > cols_before) {
            float shared_max_y = 0.f;
            for (std::size_t ci = cols_before; ci < sec.frame_cols.size(); ++ci)
                shared_max_y = std::max(shared_max_y, sec.frame_cols[ci].rect.Max.y);
            if (const ImGuiWindow* win = ImGui::GetCurrentWindowRead()) {
                const float clip_min_y = win->InnerClipRect.Min.y;
                const float clip_max_y = win->InnerClipRect.Max.y;
                const float floor_y =
                    std::max(shared_max_y, clip_max_y - (layout_mode == 0 ? 64.f : 12.f) * k::Scale());
                for (std::size_t ci = cols_before; ci < sec.frame_cols.size(); ++ci) {
                    auto& r = sec.frame_cols[ci].rect;
                    r.Min.y = std::max(r.Min.y, clip_min_y);
                    r.Max.y = std::min(std::max(r.Min.y + 56.f * k::Scale(), floor_y), clip_max_y);
                }
            }
        }
    } else if (tab == 5) {
        draw_campaths_tab(s, measuring);
    }
    d.used_height = k::EndRegion();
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

void OverlayPanel::draw_stage_sandbox_section(const EditorSnapshot& s, int section_idx,
                                              bool floating, bool measuring) {
    using Sec = RailDesignState::KaraSection;
    auto& d = *rail_design_;
    const int layout_mode = rail_mode_ == 1 ? 1 : 0;
    auto& sec = d.sections_for(layout_mode);
    const Sec sec_enum = static_cast<Sec>(section_idx);
    const auto rec = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(rec.state);
    const bool sustained_busy =
        s.busy && (d.busy_since <= 0.0 || (ImGui::GetTime() - d.busy_since) >= 0.20);
    const bool live = s.ready && !s.busy;
    const bool visual_live = s.ready && !sustained_busy;
    auto check = [&](const char* label, bool value, EditorAction action, bool off = false) {
        if (k::Checkbox(label, &value, off))
            d.send(action, value ? 1 : 0);
    };
    auto draw_ambient_particles_body = [&]() {
        static constexpr int kPresetIds[3]{0, 5, 7};
        static const char* const kPresetLabels[3]{"Confetti", "Frozen flakes", "Crystals"};
        int preset_idx = 0;
        for (int i = 0; i < 3; ++i)
            if (kPresetIds[i] == s.confetti_preset)
                preset_idx = i;
        k::VGap(15);
        check("Enable particles", s.confetti_enabled, EditorAction::SetConfettiEnabled);
        if (!measuring)
            ambient_particles_rect_ = last_item_rect();
        k::VGap(15);
        if (k::Segmented("##particle-preset", &preset_idx, kPresetLabels, 3, 0))
            d.send(EditorAction::SetParticlePreset, kPresetIds[preset_idx]);
        k::VGap(15);
        {
            f::Greyed off(!s.confetti_enabled);
            {
                auto& hn = d.number("Height###particle-height", s.confetti_spawn_height);
                float hv = float(hn.value);
                auto he = f::SliderLine("Height###particle-height", &hv, 100, 1500, "%.0f u", 86, 0);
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
        if (s.stage) {
            k::VGap(14);
            const auto fx = editor_stage_fx_snapshot();
            const auto fx_ext = editor_stage_fx_ext_snapshot();
            const unsigned cues =
                (fx ? std::min<unsigned>(fx->count, unsigned(stage_fx::kMaxCues)) : 0u) +
                (fx && fx_ext
                     ? std::min<unsigned>(fx_ext->count, unsigned(stage_fx::kExtMaxCues))
                     : 0u);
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
    };
    {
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
        const bool is_library = (sec_enum == Sec::LibraryAssets);
        const bool is_scene_objs = (sec_enum == Sec::SceneObjects);
        const bool is_scene_insp = (sec_enum == Sec::SceneInspector);
        const bool is_scene_or_lib = is_library || is_scene_objs || is_scene_insp;
        if (!measuring) {
            if (scene_published) {
                const bool active = (scene.flags & ss::kHeaderActive) != 0;
                if (sandbox.mode_request_pending) {
                    if (active == (sandbox.mode_request != 0) ||
                        now > sandbox.mode_request_until)
                        sandbox.mode_request_pending = false;
                }
                if (!sandbox.mode_request_pending && active != sandbox.published_active)
                    sandbox.published_active = active;
            }
            sync_sandbox_selection(scene, scene_count, scene_published, now);
        }
        auto prewarm = [&] {
            if (measuring || sandbox.prewarm_sent || !scene_published ||
                (scene.flags & ss::kHeaderThumbs) != 0)
                return;
            if (d.send(EditorAction::SceneSandboxPrewarm, 0))
                sandbox.prewarm_sent = true;
        };
        if (!measuring && is_scene_or_lib) {
            if (scene_published && !(scene.flags & ss::kHeaderActive) &&
                !sandbox.mode_request_pending) {
                sandbox.mode_request = 1;
                sandbox.mode_request_until = now + 1.5;
                sandbox.mode_request_pending =
                    d.send(EditorAction::SceneSandboxActive, 1);
            }
            prewarm();
        }
        auto disclosure_row = [&](const char* label, bool* open, const char* summary,
                                  bool keyed = false) {
            const bool changed = k::Disclosure(label, open);
            const float width = std::ceil(k::TextWidth(summary, k::Role::Small));
            k::Spring(width + (keyed ? 6 + 14 : 0));
            k::Text(summary, t::text_dim, k::Role::Small, 18, width);
            return changed;
        };
        if (is_library) {
            f::Greyed dim(!live, !visual_live);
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
            prewarm();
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
            if (swapping)
                sandbox.source = 0;
            const bool lib_open = draw_kara_section_header(
                d, sec, section_idx, swapping ? "Swap Prop Model" : "Asset browser",
                swapping ? "Click a stock model to replace the selected prop's model."
                         : (s.stage ? "Search Deadlock stock models or lights and drag into the stage."
                                    : "Search Deadlock stock models or lights and drag into the replay."),
                swapping ? "Esc cancels" : nullptr, floating, measuring);
            if (lib_open) {
            if (swapping) {
                k::VGap(10);
                k::BeginRow(30, 8);
                if ((k::Button("Cancel##sandbox-swap-cancel", k::HUG) ||
                     ImGui::IsKeyPressed(ImGuiKey_Escape)) &&
                    !measuring)
                    end_swap();
                k::ItemTooltip("Keep the current model.");
                k::EndRow();
            }
            k::VGap(15);
            {
                static const char* const kLibTabs[5]{"Props", "Characters", "Lights", "Audio", "Custom"};
                int tab_idx = sandbox.source == 2 ? 1
                            : sandbox.source == 1 ? 2
                            : sandbox.source == 3 ? 3
                            : sandbox.source == 4 ? 4
                                                  : 0;
                if (k::UnderlineTabs("##sandbox-source-tabs", &tab_idx, kLibTabs, swapping ? 2 : 5,
                                     14.0f)) {
                    const int mapped = tab_idx == 1 ? 2
                                     : tab_idx == 2 ? 1
                                     : tab_idx == 3 ? 3
                                     : tab_idx == 4 ? 4
                                                    : 0;
                    sandbox.source = mapped;
                }
            }
            k::VGap(10);
            if (sandbox.source == 3 && !swapping) {
                auto& sb = sandbox.sound;
                const auto bus = editor_anim_bus_snapshot();
                const double playhead_s = std::clamp(anim_panel_time(), 0.0, kAnimAudioTimeLimit);
                auto send_audio_op = [&](unsigned op, double a1 = 0.0, double a2 = 0.0,
                                         double a3 = 0.0) {
                    if (measuring)
                        return;
                    d.send_pose(EditorAction::SceneAnimAudio, 0.0, {double(op), a1, a2, a3});
                };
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
                k::BeginRow(30, 6);
                {
                    constexpr float cat_w = 88;
                    constexpr float hero_w = 104;
                    k::InputField("##sound-search", sb.search, int(sizeof(sb.search)),
                                  k::Avail() - cat_w - hero_w - 12);
                    if (!sb.search[0] && !ImGui::IsItemActive()) {
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec2 min = ImGui::GetItemRectMin();
                        k::PaintText(dl, k::Role::BodyMedium, "Search quotes...",
                                     ImVec2(min.x + 11 * scale, min.y + 6 * scale), 18,
                                     t::U32(t::text_dim));
                    }
                    auto reset_convo_nav = [&] {
                        sb.selected_convo = sb.selected_partner_group = sb.selected_hero_group = -1;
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
                    };
                    constexpr const char* kCatNames[]{"Convos", "VO", "Abilities", "Weapons"};
                    const int picked_cat = f::Combo("##sound-cat", sb.tab, kCatNames, 4,
                                                    kCatNames[std::clamp(sb.tab, 0, 3)], cat_w,
                                                    false);
                    if (picked_cat >= 0 && picked_cat < 4 && picked_cat != sb.tab && !measuring) {
                        sb.tab = picked_cat;
                        reset_convo_nav();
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
                            reset_convo_nav();
                        }
                    } else {
                        const char* dummy = "All heroes";
                        f::Combo("##sound-hero", 0, &dummy, 1, dummy, hero_w, true);
                    }
                }
                k::EndRow();
                k::VGap(6);

                if (!sb.catalog.loaded) {
                    k::Notice("Indexing Deadlock stock voicelines and SFX from pak01_dir.vpk...");
                    k::VGap(8);
                    if (k::Button("Refresh index##sound-rescan", k::HUG) && !measuring) {
                        sb.scan_requested = true;
                        send_audio_op(kAnimAudioScanSounds);
                    }
                } else {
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
                    k::VGap(6);

                    const bool in_script_view =
                        sb.tab == 0 && sb.selected_convo >= 0 &&
                        sb.selected_convo < int(sb.catalog.conversations.size());
                    const float well_h = in_script_view ? 340.0f : 242.0f;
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
                        static constexpr const char* kMiniOps[3]{
                            "f -2.34 -4 3.6 0 -2.34 4 ;",
                            "w 1.4 L -3.8 0 3.8 0 L 0 -3.8 0 3.8",
                            "r -3.2 -4.2 -1.2 4.2 0.8 r 1.2 -4.2 3.2 4.2 0.8"};
                        rail_icons::DrawGlyphOps(dl, c, scale, ink,
                                                 kMiniOps[std::clamp(icon_kind, 0, 2)]);
                        if (hov && tip)
                            k::ShowTooltip(tip);
                        return clk && !measuring;
                    };
                    auto draw_play_add_pair = [&](const char* pid, const char* aid, float right_x,
                                                  float cy, bool is_playing, const char* ptip,
                                                  const char* atip, ImRect& out_p, ImRect& out_a) -> int {
                        const float bsz = 24.0f * scale;
                        out_a = ImRect(ImVec2(right_x - bsz, cy - bsz * .5f),
                                       ImVec2(right_x, cy + bsz * .5f));
                        out_p = ImRect(ImVec2(out_a.Min.x - 4 * scale - bsz, cy - bsz * .5f),
                                       ImVec2(out_a.Min.x - 4 * scale, cy + bsz * .5f));
                        int act = 0;
                        if (mini_btn(pid, out_p, is_playing, is_playing ? 2 : 0, ptip))
                            act = 1;
                        if (mini_btn(aid, out_a, true, 1, atip))
                            act = 2;
                        return act;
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
                                                rail_theme::U32(255, 255, 255, 255), size_px * 0.5f);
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
                        const auto& chain = sb.catalog.conversations[sb.selected_convo];
                        const ImVec2 base = ImGui::GetCursorScreenPos();
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const float pad = 8.0f * scale;
                        const float bh = 24.0f * scale;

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

                            ImRect p_r{}, a_r{};
                            ImGui::PushID(ti + 9000);
                            const int pact = draw_play_add_pair(
                                "##tplay", "##tadd", bmax.x - cpad, hy + 12.0f * scale, turn_playing,
                                turn_playing ? "Stop audition" : "Audition this turn",
                                "Drop turn onto Voice lane at playhead", p_r, a_r);
                            if (pact == 1)
                                send_audio_op(kAnimAudioAuditionSound, turn_playing ? -1.0 : double(turn.id), -1.0);
                            else if (pact == 2)
                                send_audio_op(kAnimAudioDropSound, double(turn.id), playhead_s, 1.0);
                            ImGui::PopID();

                            float qy = hy + header_h + 4.0f * scale;
                            for (const auto& ln : q_lines) {
                                k::PaintText(dl, k::Role::Body, ln.c_str(),
                                             ImVec2(bmin.x + cpad, qy), 14,
                                             t::U32(t::text_primary));
                                qy += line_h;
                            }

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
                        const auto& grp = sb.catalog.convo_heroes[sb.selected_hero_group];
                        const ImVec2 base = ImGui::GetCursorScreenPos();
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const float hdr_h = 34.0f * scale;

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
                                ImRect p_r{}, a_r{};
                                const int pact = draw_play_add_pair(
                                    "##ppplay", "##ppadd", rmax.x - 10 * scale, dcy, false,
                                    "Play conversation",
                                    "Add conversation to Voice lane at playhead", p_r, a_r);
                                if (pact == 1)
                                    send_audio_op(kAnimAudioAuditionSound, -1.0, double(first_ci));
                                else if (pact == 2)
                                    send_audio_op(kAnimAudioDropConvo, double(first_ci), playhead_s, 0.25);
                                else if (clk && !measuring &&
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
                        const float row_h = 48.0f * scale;
                        const float inner_w = ImGui::GetContentRegionAvail().x;
                        const float pad = 4.0f * scale;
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
                                dl->PushClipRect(cmin, cmax, true);
                                dl->AddRectFilled(
                                    cmin, cmax, t::U32(hov ? t::bg_rail_hover : t::bg_field),
                                    6.0f * scale);
                                if (hov)
                                    dl->AddRect(cmin, cmax, t::U32(t::border_default),
                                                6.0f * scale, 0, 1.0f);
                                const float text_max = (cmax.x - cmin.x - 84 * scale) / scale;
                                k::PaintText(
                                    dl, k::Role::Label,
                                    sandbox_fit(c.speakers, text_max, k::Role::Label).c_str(),
                                    ImVec2(cmin.x + 10 * scale, cmin.y + 7 * scale), 16,
                                    t::U32(t::text_primary));
                                std::string sub = c.subtitle;
                                if (!c.first_quote.empty())
                                    sub += "  \xC2\xB7  \"" + c.first_quote + "\"";
                                k::PaintText(dl, k::Role::Small,
                                             sandbox_fit(sub, text_max, k::Role::Small).c_str(),
                                             ImVec2(cmin.x + 10 * scale, cmin.y + 26 * scale), 15,
                                             t::U32(t::text_muted));
                                const float dcy = (cmin.y + cmax.y) * .5f;
                                if (hov) {
                                    ImRect p_r{}, a_r{};
                                    const int pact = draw_play_add_pair(
                                        "##cplay", "##cadd", cmax.x - 8 * scale, dcy, false,
                                        "Play full conversation",
                                        "Add all turns to Voice lane at playhead", p_r, a_r);
                                    if (pact == 1)
                                        send_audio_op(kAnimAudioAuditionSound, -1.0, double(c.index));
                                    else if (pact == 2)
                                        send_audio_op(kAnimAudioDropConvo, double(c.index), playhead_s, 0.25);
                                    else if (row_clicked && !measuring &&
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
                                dl->PopClipRect();
                                ImGui::PopID();
                            }
                        }
                    } else {
                        const bool show_quotes = (sb.tab == 1);
                        const float row_h = (show_quotes ? 48.0f : 34.0f) * scale;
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
                                dl->PushClipRect(rmin, rmax, true);
                                if (hov) {
                                    dl->AddRectFilled(
                                        ImVec2(rmin.x + 3 * scale, rmin.y + 2 * scale),
                                        ImVec2(rmax.x - 3 * scale, rmax.y - 2 * scale),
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
                                        ImVec2(rmin.x + 10 * scale, rmin.y + 7 * scale), 16,
                                        t::U32(t::text_primary));
                                    const std::string sub = r.hero_name + "  \xC2\xB7  " + r.name;
                                    k::PaintText(
                                        dl, k::Role::Small,
                                        sandbox_fit(sub, text_max, k::Role::Small).c_str(),
                                        ImVec2(rmin.x + 10 * scale, rmin.y + 26 * scale), 15,
                                        t::U32(t::text_muted));
                                } else {
                                    k::PaintText(
                                        dl, k::Role::Small,
                                        sandbox_fit(r.name, text_max, k::Role::Small).c_str(),
                                        ImVec2(rmin.x + 10 * scale,
                                               rmin.y + (row_h - 15 * scale) * .5f),
                                        15, t::U32(t::text_primary));
                                }
                                const float cy = (rmin.y + rmax.y) * .5f;
                                bool hit_btn = false;
                                if (hov) {
                                    ImRect p_r{}, a_r{};
                                    const int pact = draw_play_add_pair(
                                        "##splay", "##sadd", rmax.x - 8 * scale, cy, false,
                                        "Audition sound",
                                        sb.tab == 1 ? "Add to Voice lane at playhead"
                                                    : "Add to SFX lane at playhead",
                                        p_r, a_r);
                                    if (pact == 1) {
                                        send_audio_op(kAnimAudioAuditionSound, double(r.id), -1.0);
                                        hit_btn = true;
                                    } else if (pact == 2) {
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
                                dl->PopClipRect();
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
            if (sandbox.source != 1 && sandbox.source != 4) {
                k::BeginRow(30, 8);
                {
                    constexpr float filter_width = 136;
                    k::InputField("##sandbox-search", sandbox.search, int(sizeof(sandbox.search)),
                                  k::Avail() - filter_width - 8);
                    if (!sandbox.search[0] && !ImGui::IsItemActive()) {
                        auto* dl = ImGui::GetWindowDrawList();
                        const ImVec2 min = ImGui::GetItemRectMin();
                        const char* hint = sandbox.source == 2 ? "Search characters"
                                                               : "Search models";
                        k::PaintText(dl, k::Role::BodyMedium, hint,
                                     ImVec2(min.x + 13 * scale, min.y + 6 * scale), 18,
                                     t::U32(t::text_dim));
                    }
                    k::Spring(filter_width);
                    const bool chars = sandbox.source == 2;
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
                k::VGap(10);
            }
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
                dl->AddRectFilled(rect.Min, rect.Max, t::U32(t::bg_field_soft), 4 * scale);
                const float thumb_h = std::min(115.0f * scale, rect.GetHeight() - 28.0f * scale);
                const ImVec2 tb_min = rect.Min;
                const ImVec2 tb_max(rect.Max.x, rect.Min.y + thumb_h);
                if (texture) {
                    dl->AddImageRounded(reinterpret_cast<ImTextureID>(texture), tb_min, tb_max,
                                        ImVec2(0, 0), ImVec2(1, 1), t::U32(ImVec4(1, 1, 1, 1)),
                                        4 * scale, ImDrawFlags_RoundCornersTop);
                } else {
                    const ImU32 ink = t::U32(t::text_dim);
                    const ImVec2 c((tb_min.x + tb_max.x) * .5f, (tb_min.y + tb_max.y) * .5f);
                    const float r = 13 * scale;
                    const ImVec2 top(c.x, c.y - r), right(c.x + r, c.y - r * .5f),
                        bottom(c.x, c.y + r), left(c.x - r, c.y - r * .5f);
                    dl->AddLine(left, top, ink, 1.1f * scale);
                    dl->AddLine(top, right, ink, 1.1f * scale);
                    dl->AddLine(right, bottom, ink, 1.1f * scale);
                    dl->AddLine(bottom, left, ink, 1.1f * scale);
                    dl->AddLine(c, top, ink, 1.1f * scale);
                    dl->AddLine(c, bottom, ink, 1.1f * scale);
                    dl->AddLine(c, left, ink, 1.1f * scale);
                    dl->AddLine(c, right, ink, 1.1f * scale);
                }
                dl->AddRect(ImVec2(rect.Min.x + .5f * scale, rect.Min.y + .5f * scale),
                            ImVec2(rect.Max.x - .5f * scale, rect.Max.y - .5f * scale),
                            t::U32(selected || hovered ? t::text_dim : t::border_soft),
                            4 * scale, 0, 1.0f * scale);
                const std::string fitted =
                    sandbox_fit(label, (rect.GetWidth() - 12 * scale) / scale);
                const float text_width = k::TextWidth(fitted.c_str(), k::Role::Small);
                k::PaintText(dl, k::Role::Small, fitted.c_str(),
                             ImVec2(rect.Min.x + (rect.GetWidth() - text_width * scale) * .5f,
                                    rect.Max.y - 21 * scale),
                             14, t::U32(selected || hovered ? t::text_primary : t::text_muted));
                if (kind == 0 && (favorite || hovered || star_hover)) {
                    sandbox_star(dl, star_centre, 6.5f * scale,
                                 t::U32(favorite ? t::key_gold : (star_hover ? t::text_primary : t::text_muted)),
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
            if (sandbox.source == 4 && !swapping) {
                auto& cm = sandbox.custom_mesh;
                const double now_cm = ImGui::GetTime();
                if (!measuring && !cache_dir.empty() &&
                    (!cm.idx_loaded || now_cm - cm.last_poll > 1.0)) {
                    cm.last_poll = now_cm;
                    std::string idx_path(cache_dir);
                    if (!idx_path.empty() && idx_path.back() != '\\' && idx_path.back() != '/')
                        idx_path.push_back('\\');
                    idx_path += "custom_meshes.idx";
                    std::uint64_t mtime = 0, fsize = 0;
                    bool exists = false;
                    {
                        const int wn = MultiByteToWideChar(
                            CP_UTF8, 0, idx_path.c_str(), int(idx_path.size()), nullptr, 0);
                        if (wn > 0) {
                            std::wstring wp(std::size_t(wn), L'\0');
                            MultiByteToWideChar(CP_UTF8, 0, idx_path.c_str(),
                                                int(idx_path.size()), wp.data(), wn);
                            WIN32_FILE_ATTRIBUTE_DATA fad{};
                            if (GetFileAttributesExW(wp.c_str(), GetFileExInfoStandard, &fad)) {
                                exists = true;
                                mtime = (std::uint64_t(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                                        std::uint64_t(fad.ftLastWriteTime.dwLowDateTime);
                                fsize = (std::uint64_t(fad.nFileSizeHigh) << 32) |
                                        std::uint64_t(fad.nFileSizeLow);
                            }
                        }
                    }
                    if (!exists) {
                        cm.rows.clear();
                        cm.idx_mtime = 0;
                        cm.idx_size = 0;
                        cm.idx_loaded = true;
                    } else if (!cm.idx_loaded || mtime != cm.idx_mtime || fsize != cm.idx_size) {
                        cm.idx_mtime = mtime;
                        cm.idx_size = fsize;
                        cm.idx_loaded = true;
                        cm.rows.clear();
                        std::ifstream in(std::filesystem::u8path(idx_path));
                        std::string ln;
                        while (std::getline(in, ln)) {
                            if (ln.empty() || ln[0] == '#')
                                continue;
                            std::vector<std::string> cols;
                            std::size_t start = 0;
                            while (start <= ln.size()) {
                                const std::size_t tab = ln.find('\t', start);
                                if (tab == std::string::npos) {
                                    cols.push_back(ln.substr(start));
                                    break;
                                }
                                cols.push_back(ln.substr(start, tab - start));
                                start = tab + 1;
                            }
                            if (cols.size() >= 6) {
                                SandboxUiState::CustomMeshEntryUi e{};
                                e.idx = static_cast<std::uint32_t>(
                                    std::strtoul(cols[0].c_str(), nullptr, 10));
                                e.name = cols[1];
                                e.path = cols[2];
                                e.thumb_rel = cols[3];
                                e.verts = static_cast<std::uint32_t>(
                                    std::strtoul(cols[4].c_str(), nullptr, 10));
                                e.tris = static_cast<std::uint32_t>(
                                    std::strtoul(cols[5].c_str(), nullptr, 10));
                                cm.rows.push_back(std::move(e));
                            }
                        }
                    }
                }
                k::BeginRow(30, 8);
                if (k::Button("Import .glb / .obj...##custom-mesh-import", k::HUG) && !measuring) {
                    scene_send_place(d, sandbox, s,
                                     ImVec2(io.DisplaySize.x * .5f, io.DisplaySize.y * .5f), 2, 0);
                }
                k::ItemTooltip("Open the desktop importer for a .glb or .obj 3D mesh.");
                if (k::Button("+ 3D Text##custom-mesh-add-t3d", k::HUG) && !measuring) {
                    scene_send_place(d, sandbox, s,
                                     ImVec2(io.DisplaySize.x * .5f, io.DisplaySize.y * .5f), 2, 1);
                }
                k::ItemTooltip("Place procedural extruded 3D Text in front of the camera.");
                k::EndRow();
                k::VGap(10);
                const int total_tiles = 1 + int(cm.rows.size());
                grid(total_tiles, [&](int index, const ImRect& rect) {
                    if (index == 0) {
                        tile(rect, "3D Text", {},
                             sandbox.drag_active && sandbox.drag_kind == 2 && sandbox.drag_id == 1,
                             false, 2, 1, "3D Text", {});
                    } else {
                        const auto& entry = cm.rows[std::size_t(index - 1)];
                        const std::uint32_t cid = 2u + entry.idx;
                        tile(rect, entry.name.c_str(), entry.thumb_rel,
                             sandbox.drag_active && sandbox.drag_kind == 2 &&
                                 sandbox.drag_id == cid,
                             false, 2, cid, entry.name.c_str(), entry.path);
                    }
                });
            } else if (sandbox.source == 0 || sandbox.source == 2) {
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
            split();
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
                    k::VGap(12);
                    int pmode = sandbox.ground ? 0 : 1;
                    static const char* const kPlaceLabels[2]{"Surface", "Distance"};
                    if (k::Segmented("##sandbox-place-mode", &pmode, kPlaceLabels, 2, 0))
                        sandbox.ground = (pmode == 0);
                    if (!sandbox.ground) {
                        k::VGap(10);
                        float dist_v = float(sandbox.place_distance);
                        if (f::SliderLine("Distance###sandbox-place-dist", &dist_v, 48.0f, 4000.0f,
                                          "%.0f u", 64.0f, 0.0f,
                                          f::Resets(600.0f, f::Map::Log1p)).changed)
                            sandbox.place_distance = double(dist_v);
                    }
                    k::VGap(10);
                    k::Checkbox("Snap grid (16 units)##sandbox-snap", &sandbox.snap_grid);
                    k::VGap(10);
                    k::Checkbox("Snap angle (15\xC2\xB0)##sandbox-snap", &sandbox.snap_angle);
                }
            }
            }
            }
        } else if (is_scene_objs) {
            f::Greyed dim(!live, !visual_live);
            const float scale = k::Scale();
            const unsigned selected_index = sandbox.selected;
            {
            char compact_count[24];
            std::snprintf(compact_count, sizeof(compact_count), "%u/%u", scene_count,
                          unsigned(ss::kMaxItems));
            const float cnt_w = std::ceil(k::TextWidth(compact_count));
            const float btn_w = 24.0f;
            bool open_add_popup = false;
            bool open_more_popup = false;
            KaraHeaderOpts so_opts{};
            so_opts.aside_w = cnt_w + 6.0f + btn_w + 4.0f + btn_w;
            so_opts.draw_aside = [&](ImVec2 origin_px, float row_h_px, bool& aside_hit) {
                auto* adl = ImGui::GetWindowDrawList();
                const float sc = k::Scale();
                const ImVec2 saved = ImGui::GetCursorScreenPos();
                k::PaintText(adl, k::Role::Body, compact_count,
                             ImVec2(origin_px.x, origin_px.y + std::round((row_h_px - 18.f * sc) * 0.5f)),
                             18.f, t::U32(t::text_dim));
                const float add_x = origin_px.x + (cnt_w + 6.0f) * sc;
                const ImRect add_r(ImVec2(add_x, origin_px.y),
                                   ImVec2(add_x + btn_w * sc, origin_px.y + row_h_px));
                const bool add_dis = !scene_published || scene_count >= ss::kMaxItems || !live;
                ImGui::SetCursorScreenPos(add_r.Min);
                const bool add_clk = !add_dis && ImGui::InvisibleButton("+##sandbox-add-menu", add_r.GetSize());
                const bool add_hov = ImGui::IsItemHovered();
                const bool add_act = ImGui::IsItemActive();
                sandbox.header_rects[0] = ImVec4(add_r.Min.x, add_r.Min.y, add_r.Max.x, add_r.Max.y);
                if (add_hov || add_act || add_clk)
                    aside_hit = true;
                adl->AddRectFilled(
                    add_r.Min, add_r.Max,
                    t::U32(add_dis ? t::bg_field_soft
                                   : (add_act ? t::button_pressed
                                              : (add_hov ? t::button_hover : t::button_default))),
                    4.f * sc);
                {
                    const ImVec2 c((add_r.Min.x + add_r.Max.x) * 0.5f,
                                   (add_r.Min.y + add_r.Max.y) * 0.5f);
                    const ImU32 pc = t::U32(add_dis ? t::text_dim
                                                    : (add_hov ? t::text_primary : t::text_muted));
                    const float r = 4.2f * sc;
                    adl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), pc, 1.4f * sc);
                    adl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), pc, 1.4f * sc);
                }
                if (add_hov)
                    k::ShowTooltip("Add prop, character, light, plume or fog volume.", add_r);
                if (add_clk)
                    open_add_popup = true;

                const float more_x = add_r.Max.x + 4.0f * sc;
                const ImRect more_r(ImVec2(more_x, origin_px.y),
                                    ImVec2(more_x + btn_w * sc, origin_px.y + row_h_px));
                ImGui::SetCursorScreenPos(more_r.Min);
                const bool more_clk = ImGui::InvisibleButton("...##sandbox-more-menu", more_r.GetSize());
                const bool more_hov = ImGui::IsItemHovered();
                const bool more_act = ImGui::IsItemActive();
                sandbox.header_rects[1] = ImVec4(more_r.Min.x, more_r.Min.y, more_r.Max.x, more_r.Max.y);
                if (more_hov || more_act || more_clk)
                    aside_hit = true;
                if (more_hov || more_act)
                    adl->AddRectFilled(more_r.Min, more_r.Max,
                                       t::U32(more_act ? t::button_pressed : t::button_hover),
                                       4.f * sc);
                {
                    const ImVec2 c((more_r.Min.x + more_r.Max.x) * 0.5f,
                                   (more_r.Min.y + more_r.Max.y) * 0.5f);
                    const ImU32 mc = t::U32(more_hov ? t::text_primary : t::text_muted);
                    for (int di = -1; di <= 1; ++di)
                        adl->AddCircleFilled(ImVec2(c.x + di * 3.8f * sc, c.y), 1.25f * sc, mc, 8);
                }
                if (more_hov)
                    k::ShowTooltip("Save scene or clear all objects.", more_r);
                if (more_clk)
                    open_more_popup = true;
                ImGui::SetCursorScreenPos(saved);
            };
            const bool so_open = draw_kara_section_header(
                d, sec, section_idx, "Scene objects",
                "Saved with the shot. Lights and props stay out of Players matte by default.",
                nullptr, floating, measuring, &so_opts);
            if (open_add_popup)
                ImGui::OpenPopup("##sandbox-add-popup");
            if (open_more_popup)
                ImGui::OpenPopup("##sandbox-more-popup");
            {
                if (k::BeginPopupMenu("##sandbox-add-popup")) {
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
                    ImGui::Separator();
                    if (ImGui::MenuItem("Add Custom Mesh (Library)")) {
                        sandbox.source = 4;
                        rail_selected_ = kRailTabLibrary;
                    }
                    if (ImGui::MenuItem("Add 3D Text", nullptr, false,
                                        scene_count < ss::kMaxItems) &&
                        !measuring) {
                        scene_send_place(d, sandbox, s,
                                         ImVec2(ImGui::GetIO().DisplaySize.x * .5f,
                                                ImGui::GetIO().DisplaySize.y * .5f),
                                         2, 1);
                    }
                    k::EndPopupMenu();
                }
                if (k::BeginPopupMenu("##sandbox-more-popup")) {
                    if (ImGui::MenuItem("Deselect", "Esc", false, selected_index < scene_count) &&
                        !measuring)
                        clear_sandbox_selection(&scene, now);
                    if (ImGui::MenuItem("Save scene", "Ctrl+S", false, !s.busy && !s.playing))
                        d.send(EditorAction::SaveShot, 0);
                    ImGui::PushStyleColor(ImGuiCol_Text, t::danger);
                    if (ImGui::MenuItem("Clear all...", nullptr, false, scene_count > 0)) {
                        if (d.send(EditorAction::SceneSandboxClearAll, 0))
                            clear_sandbox_override();
                    }
                    ImGui::PopStyleColor();
                    k::EndPopupMenu();
                }
            }
            if (so_open) {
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
            k::VGap(12);
            if (!scene_published) {
                k::Notice("Waiting for the Scene sandbox...", t::text_muted);
            } else if (!scene_count) {
                k::Notice("Drag a prop or light into the scene to place it.", t::text_muted);
            } else {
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

                    float right_px = row.Max.x - 6.0f * scale;
                    bool act_clicked = false;
                    if (show_acts && !measuring) {
                        const float ab = 22.0f * scale;
                        const ImRect r_del(ImVec2(right_px - ab, row.Min.y + 6 * scale),
                                           ImVec2(right_px, row.Max.y - 6 * scale));
                        right_px -= ab + 2 * scale;
                        const ImRect r_dup(ImVec2(right_px - ab, row.Min.y + 6 * scale),
                                           ImVec2(right_px, row.Max.y - 6 * scale));
                        right_px -= ab + 2 * scale;
                        const ImRect r_foc(ImVec2(right_px - ab, row.Min.y + 6 * scale),
                                           ImVec2(right_px, row.Max.y - 6 * scale));
                        right_px -= ab + 4 * scale;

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
                            const ImU32 ic =
                                t::U32(danger ? (h ? t::danger : t::text_muted)
                                              : (h ? t::text_primary : t::text_muted));
                            paint_glyph(ImVec2((br.Min.x + br.Max.x) * .5f,
                                               (br.Min.y + br.Max.y) * .5f),
                                        ic);
                            return c;
                        };
                        if (mini_btn("##row-foc", r_foc, "Focus camera", false, [&](ImVec2 cc, ImU32 ic) {
                                const float lw = std::max(1.0f, 1.2f * scale);
                                dl->AddCircle(cc, 3.8f * scale, ic, 16, lw);
                                dl->AddLine(ImVec2(cc.x, cc.y - 5.8f * scale),
                                            ImVec2(cc.x, cc.y - 3.6f * scale), ic, lw);
                                dl->AddLine(ImVec2(cc.x, cc.y + 3.6f * scale),
                                            ImVec2(cc.x, cc.y + 5.8f * scale), ic, lw);
                                dl->AddLine(ImVec2(cc.x - 5.8f * scale, cc.y),
                                            ImVec2(cc.x - 3.6f * scale, cc.y), ic, lw);
                                dl->AddLine(ImVec2(cc.x + 3.6f * scale, cc.y),
                                            ImVec2(cc.x + 5.8f * scale, cc.y), ic, lw);
                            })) {
                            d.send(EditorAction::SceneSandboxFocusCamera, index);
                            act_clicked = true;
                        }
                        if (mini_btn("##row-dup", r_dup, "Duplicate", false, [&](ImVec2 cc, ImU32 ic) {
                                const float lw = std::max(1.0f, 1.15f * scale);
                                dl->AddRect(ImVec2(cc.x - 1.5f * scale, cc.y - 1.5f * scale),
                                            ImVec2(cc.x + 4.5f * scale, cc.y + 4.5f * scale), ic,
                                            1.2f * scale, 0, lw);
                                const ImVec2 bk[4]{ImVec2(cc.x - 1.5f * scale, cc.y + 1.8f * scale),
                                                   ImVec2(cc.x - 4.3f * scale, cc.y + 1.8f * scale),
                                                   ImVec2(cc.x - 4.3f * scale, cc.y - 4.3f * scale),
                                                   ImVec2(cc.x + 1.8f * scale, cc.y - 4.3f * scale)};
                                dl->AddPolyline(bk, 4, ic, ImDrawFlags_None, lw);
                                dl->AddLine(ImVec2(cc.x + 1.8f * scale, cc.y - 4.3f * scale),
                                            ImVec2(cc.x + 1.8f * scale, cc.y - 1.5f * scale), ic, lw);
                            })) {
                            d.send(EditorAction::SceneSandboxDuplicate, index);
                            act_clicked = true;
                        }
                        if (mini_btn("##row-del", r_del, "Delete", true, [&](ImVec2 cc, ImU32 ic) {
                                draw_kara_inline_icon(dl, cc, scale, 1, ic);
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
                    const ImVec2 eye_centre(row.Min.x + 16 * scale,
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
                            if (d.send_pose(EditorAction::SceneSandboxSetFlags, index, {word}))
                                sandbox.set_pending_flags(placed.uid, std::uint32_t(word), now);
                        } else if (selected && !ImGui::GetIO().KeyShift) {
                            clear_sandbox_selection(&scene, now);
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
                                       : placed.text3d()     ? "3D Text"
                                       : placed.custom_mesh()? "Mesh"
                                       : placed.rig()        ? "Character"
                                                             : "Prop";
                    const float type_width = std::ceil(k::TextWidth(type, k::Role::Small));
                    const float avail_name_w = (right_px - (row.Min.x + 30 * scale)) / scale -
                                               (show_acts ? 4.0f : type_width + 16.0f);
                    const std::string name =
                        sandbox_fit(placed.name[0] ? placed.name
                                                   : (placed.is_light       ? "Light"
                                                      : placed.plume()      ? "Plume"
                                                      : placed.fog_volume() ? "Fog volume"
                                                      : placed.text3d()     ? "3D Text"
                                                      : placed.custom_mesh()? "Custom mesh"
                                                                            : "Prop"),
                                    std::max(24.0f, avail_name_w), k::Role::BodyMedium);
                    k::PaintText(dl, k::Role::BodyMedium, name.c_str(),
                                 ImVec2(row.Min.x + 30 * scale, row.Min.y + 9 * scale), 16,
                                 t::U32(selected ? t::text_primary : t::text_muted));
                    if (!show_acts) {
                        if (tinted_vol)
                            dl->AddCircleFilled(
                                ImVec2(row.Max.x - (type_width + 20) * scale, row.Min.y + 17 * scale),
                                3.5f * scale,
                                t::U32(ImVec4(std::clamp(shown_placed.color[0], 0.0f, 1.0f),
                                              std::clamp(shown_placed.color[1], 0.0f, 1.0f),
                                              std::clamp(shown_placed.color[2], 0.0f, 1.0f), 1)),
                                12);
                        k::PaintText(dl, k::Role::Small, type,
                                     ImVec2(row.Max.x - (type_width + 10) * scale,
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
            }
            }
        } else if (is_scene_insp) {
            f::Greyed dim(!live, !visual_live);
            const float scale = k::Scale();
            const unsigned selected_index = sandbox.selected;
            SceneSandboxItem keyed_item;
            const SceneSandboxItem* item = anim_shown_item(
                selected_index < scene_count ? &scene.items[selected_index] : nullptr,
                keyed_item);
            for (auto& rect : sandbox.key_rects)
                rect = ImVec4();
            const float deselect_w =
                item ? (std::ceil(k::TextWidth("Deselect", k::Role::Small)) + 16.0f) : 0.0f;
            const char* raw_insp_title =
                !item                 ? "Inspector"
                : item->name[0]       ? item->name
                : item->is_light      ? "Light"
                : item->plume()       ? "Plume"
                : item->fog_volume()  ? "Fog volume"
                : item->text3d()      ? "3D Text"
                : item->custom_mesh() ? "Custom mesh"
                                      : "Prop";
            const float max_title_w =
                std::max(80.0f, k::Avail() - (item ? (deselect_w + 84.0f) : 64.0f));
            const std::string insp_title = sandbox_fit(raw_insp_title, max_title_w, k::Role::Title);
            const char* insp_info =
                !item ? nullptr
                      : (item->is_light || item->plume() || item->fog_volume() || item->custom_mesh()
                             ? "Drawn by Dolly and saved with the shot."
                             : "Places the stock model in the scene.");
            KaraHeaderOpts insp_opts;
            const bool show_deselect = item && !sec.collapsed[section_idx];
            if (show_deselect) {
                insp_opts.aside_w = deselect_w;
                insp_opts.draw_aside = [&](ImVec2 pos, float h, bool& hit) {
                    const ImVec2 saved = ImGui::GetCursorScreenPos();
                    const ImRect r(pos, ImVec2(pos.x + deselect_w * scale, pos.y + h));
                    const ImGuiID bid = ImGui::GetID("Deselect##sandbox-deselect");
                    ImGui::ItemAdd(r, bid);
                    bool hov = false, held = false;
                    const bool pressed = !measuring && ImGui::ButtonBehavior(r, bid, &hov, &held);
                    if (hov) {
                        hit = true;
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        k::ShowTooltip(
                            "Deselect this object (Esc or click empty viewport space) to hide "
                            "its gizmo and free the orbit pivot.",
                            r);
                    }
                    auto* dl = ImGui::GetWindowDrawList();
                    if (hov || held) {
                        dl->AddRectFilled(r.Min, r.Max,
                                          t::U32(held ? t::button_pressed : t::button_hover),
                                          5.f * scale);
                    }
                    const float tw = std::ceil(k::TextWidth("Deselect", k::Role::Small));
                    const float tx = r.Min.x + std::round((r.GetWidth() - tw * scale) * 0.5f);
                    const float ty = r.Min.y + std::round((h - 14.f * scale) * 0.5f);
                    k::PaintText(dl, k::Role::Small, "Deselect", ImVec2(tx, ty), 14.f,
                                 t::U32(hov ? t::text_primary : t::text_muted));
                    if (pressed)
                        clear_sandbox_selection(&scene, now);
                    ImGui::SetCursorScreenPos(saved);
                };
            }
            if (draw_kara_section_header(d, sec, section_idx, insp_title.c_str(), insp_info,
                                         nullptr, floating, measuring,
                                         show_deselect ? &insp_opts : nullptr)) {
            k::VGap(12);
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
                    auto e = f::SliderLine(label, &value, low, high, fmt, 76, 0, opt);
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
                    auto e = f::SliderLine(label, &value, low, high, fmt, 76, 0, opt);
                    n.value = value;
                    n.active = e.active;
                    if ((e.changed || e.released) && !measuring &&
                        (e.released || now - n.sent_at >= 0.03)) {
                        if (d.send_pose(action, selected_index, {n.value})) {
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
                    if (d.send_pose(EditorAction::SceneSandboxSetFlags, selected_index, {word}))
                        sandbox.set_pending_flags(item->uid, std::uint32_t(word), now);
                };
                auto send_flags_ex = [&](bool visible, bool shadows, bool players, bool fog) {
                    send_flags_all(visible, shadows, players, fog, eff_attach_cam,
                                   eff_natural_falloff);
                };
                auto send_flags = [&](bool visible, bool shadows, bool players) {
                    send_flags_ex(visible, shadows, players, eff_fog);
                };
                auto draw_angles = [&](const char* prefix, bool include_roll) {
                    char l0[48], l1[48], l2[48];
                    std::snprintf(l0, sizeof(l0), "Pitch###sandbox-%spitch", prefix);
                    std::snprintf(l1, sizeof(l1), "Yaw###sandbox-%syaw", prefix);
                    transform(l0, item->angles[0], -90.f, 90.f, "%.0f\xC2\xB0", 3);
                    k::VGap(4);
                    transform(l1, item->angles[1], -180.f, 180.f, "%.0f\xC2\xB0", 4);
                    if (include_roll) {
                        std::snprintf(l2, sizeof(l2), "Roll###sandbox-%sroll", prefix);
                        k::VGap(4);
                        transform(l2, item->angles[2], -180.f, 180.f, "%.0f\xC2\xB0", 5);
                    }
                };
                auto draw_preset_pills = [&](std::uint32_t count, const char* const* labels,
                                             const char* const* tips, const char* id_suffix,
                                             bool keep_fog_height) {
                    k::BeginRow(30, 4);
                    const float pill = std::floor((k::Avail() - 3 * 4) / 4);
                    for (std::uint32_t preset = 0; preset < count; ++preset) {
                        char label[48];
                        std::snprintf(label, sizeof(label), "%s%s", labels[preset], id_suffix);
                        if (k::Tab(label, false, pill) && !measuring) {
                            CameraPose p{};
                            p[0] = std::clamp(double(item->softness), 0.0, 1.0);
                            if (keep_fog_height)
                                p[2] = -1.0;
                            p[4] = double(preset + 1);
                            if (d.send(EditorAction::SceneSandboxSetSoftness, selected_index, &p)) {
                                sandbox.color_pending_until = -1;
                                for (auto& entry : d.numbers)
                                    if (!entry.second.active)
                                        entry.second.pending_until = 0;
                            }
                        }
                        k::ItemTooltip(tips[preset]);
                    }
                    k::EndRow();
                };
                auto draw_transform_and_layers =
                    [&](const char* detail, bool vis, bool shd, bool ply, bool show_rot,
                        bool show_shadows, bool show_players, bool check_attached, bool held,
                        const char* cb_suffix) {
                        k::VGap(10);
                        k::BeginRow(18, 6);
                        disclosure_row("Transform and layers", &sandbox.transform_open, detail,
                                       true);
                        key_diamond(d, "##sandbox-key-transform", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[0]);
                        k::EndRow();
                        if (!sandbox.transform_open)
                            return;
                        k::VGap(10);
                        static const char* const kPosLabels[3]{"Position X###sandbox-px",
                                                               "Position Y###sandbox-py",
                                                               "Position Z###sandbox-pz"};
                        static const char* const kOffLabels[3]{"Offset X###sandbox-px",
                                                               "Offset Y###sandbox-py",
                                                               "Offset Z###sandbox-pz"};
                        for (int axis = 0; axis < 3; ++axis) {
                            if (axis)
                                k::VGap(4);
                            if (held)
                                transform(kOffLabels[axis], item->position[axis], -4096.f, 4096.f,
                                          "%.1f", axis, f::Snaps(16));
                            else
                                position_slider(kPosLabels[axis], item->position[axis], axis);
                        }
                        bool attached = held;
                        if (!attached && check_attached) {
                            const auto snap = editor_scene_rig_snapshot();
                            const rig::Pose* rp = snap ? snap->find(item->uid) : nullptr;
                            attached = rp && rp->attach.active();
                        }
                        if (!attached)
                            drop_to_ground_row();
                        if (show_rot) {
                            k::VGap(10);
                            draw_angles("", true);
                        }
                        k::VGap(10);
                        char vis_id[40], shd_id[48], ply_id[48];
                        std::snprintf(vis_id, sizeof(vis_id), "Visible%s", cb_suffix);
                        k::BeginRow(30, 6);
                        if (k::Checkbox(vis_id, &vis))
                            send_flags(vis, shd, ply);
                        k::Spring(14);
                        key_diamond(d, "##sandbox-key-visible", move_key_state(item->uid),
                                    EditorAction::SceneAnimMoveKey, selected_index,
                                    sandbox.key_rects[2], 30);
                        k::EndRow();
                        if (show_shadows) {
                            std::snprintf(shd_id, sizeof(shd_id), "Cast shadows%s", cb_suffix);
                            k::VGap(10);
                            if (k::Checkbox(shd_id, &shd))
                                send_flags(vis, shd, ply);
                            k::ItemTooltip(
                                "Sun and custom lights draw this prop into their shadow maps.");
                        }
                        if (show_players) {
                            std::snprintf(ply_id, sizeof(ply_id), "Include in Players%s",
                                          cb_suffix);
                            k::VGap(10);
                            if (k::Checkbox(ply_id, &ply))
                                send_flags(vis, shd, ply);
                            k::ItemTooltip(
                                "Off by default: custom lights and props stay in Color and World, "
                                "never the Players layer.");
                        }
                    };
                {
                    static const char* const kToolLabels[3]{"Move", "Rotate", "Scale"};
                    int tool_i = std::clamp(sandbox.tool, 0, 2);
                    if (k::Segmented("##sandbox-tool", &tool_i, kToolLabels, 3, 0))
                        sandbox.tool = tool_i;
                }
                k::VGap(10);
                k::BeginRow(34, 8);
                {
                    const auto aim_poses = editor_scene_rig_snapshot();
                    const rig::Pose* aim_pose =
                        aim_poses ? aim_poses->find(item->uid) : nullptr;
                    const bool aim_held = aim_pose && aim_pose->attach.active();
                    const float drop_w = std::ceil(k::TextWidth("Drop to ground")) + 26.0f;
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
                    {
                        char drop_key[32]{}, drop_tip[128]{};
                        scene_key_label(SceneKey::Drop, drop_key, sizeof(drop_key));
                        if (drop_key[0])
                            std::snprintf(drop_tip, sizeof(drop_tip),
                                          "Land on the floor or surface right below it (End or %s).",
                                          drop_key);
                        else
                            std::snprintf(drop_tip, sizeof(drop_tip),
                                          "Land on the floor or surface right below it (End).");
                        k::ItemTooltip(drop_tip);
                    }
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
                        d.send_pose(EditorAction::SceneSandboxSetLightType, selected_index, {wire[type]});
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
                        ColorSwatchOpts o{"##sandbox-color-swatch", "##sandbox-color-popup", "##sandbox-hsv",
                                          "Pick a light colour", 262.f, 322.f, 242.f};
                        o.appearing_only = false;
                        o.frame_style = true;
                        o.popup_open_out = &sandbox_color_popup_;
                        o.editing_flag = &sandbox.color_editing;
                        kara_color_swatch_popup(
                            sandbox.color, sandbox.color_dirty, sandbox.color_commit_at, now, measuring, o,
                            send_colour, [&] {
                                ImGui::Dummy(ImVec2(1, 2 * scale));
                                ImGui::PushStyleColor(ImGuiCol_Button, t::bg_field);
                                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t::button_hover);
                                ImGui::PushStyleColor(ImGuiCol_ButtonActive, t::button_default);
                                ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
                                for (int preset = 0; preset < 4; ++preset) {
                                    if (preset)
                                        ImGui::SameLine();
                                    char id[40];
                                    std::snprintf(id, sizeof(id), "%s##sandbox-temperature%d",
                                                  temperature_labels[preset], preset);
                                    const bool pressed = ImGui::Button(id, ImVec2(56 * scale, 26 * scale));
                                    if (ImGui::IsItemHovered())
                                        k::ShowTooltip(temperature_names[preset]);
                                    if (pressed && !measuring) {
                                        const ImVec4& tc = temperatures[std::size_t(preset)];
                                        sandbox.color[0] = tc.x;
                                        sandbox.color[1] = tc.y;
                                        sandbox.color[2] = tc.z;
                                        sandbox.color_dirty = false;
                                        send_colour(sandbox.color);
                                    }
                                }
                                ImGui::PopStyleColor(4);
                            });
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
                    {
                        constexpr const char* label = "Temp###sandbox-kelvin";
                        auto& n = d.number(label, std::round(ss::rgb_to_kelvin(sandbox.color)));
                        float kelvin = float(n.value);
                        f::SliderOpts opt = f::Resets(float(ss::kKelvinDefault));
                        opt.snapStep = 200.0f;
                        const auto e = f::SliderLine(label, &kelvin, float(ss::kKelvinMin),
                                                     float(ss::kKelvinMax), "%.0f K", 76, 0, opt);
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
                    {
                        constexpr const char* label = "Softness###sandbox-softness";
                        auto& n = d.number(label, double(item->softness));
                        float percent = float(std::clamp(n.value, 0.0, 1.0) * 100.0);
                        k::BeginColumns(6, std::max(40.0f, k::Avail() - 20.0f));
                        const auto e = f::SliderLine(label, &percent, 0.f, 100.f, "%.0f %%", 76, 0);
                        n.value = std::clamp(double(percent) / 100.0, 0.0, 1.0);
                        n.active = e.active;
                        if (e.released) {
                            if (d.send_pose(EditorAction::SceneSandboxSetSoftness, selected_index, {std::round(n.value * 10000.0) / 10000.0}))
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
                        shadow_budget_line(scene, scene_count, sandbox.shadow_rects[1]);
                        k::VGap(8);
                        {
                            const bool has_soft_refl =
                                item->light_type != ss::kWireDirectional &&
                                item->light_type != ss::kWireOrtho;
                            k::BeginRow(18, 14);
                            bool shadows = eff_shadows;
                            if (k::Checkbox("Cast shadows##sandbox-flag", &shadows))
                                send_flags(eff_visible, shadows, eff_players);
                            k::ItemTooltip(ss::light_shadow_hint(item->light_type));
                            if (has_soft_refl) {
                                bool soft_refl =
                                    item->softness >= ss::kSoftReflectionSoftness - 0.05f;
                                if (k::Checkbox("Soft reflection##sandbox-soft-reflection",
                                                &soft_refl) &&
                                    !measuring) {
                                    if (soft_refl) {
                                        d.send_pose(
                                            EditorAction::SceneSandboxSetSoftness, selected_index,
                                            {double(ss::kSoftReflectionSoftness),
                                             double(ss::soft_reflection_intensity(
                                                 item->intensity))});
                                    } else {
                                        d.send_pose(EditorAction::SceneSandboxSetSoftness,
                                                    selected_index,
                                                    {0.0, double(item->intensity)});
                                    }
                                }
                                k::ItemTooltip(kSoftReflectionTip);
                            }
                            k::EndRow();
                        }
                        k::VGap(10);
                        if (ss::uses_barn_light(item->light_type)) {
                            bool fog = eff_fog;
                            if (k::Checkbox("Volumetric fog##sandbox-fog", &fog) && !measuring)
                                send_flags_ex(eff_visible, eff_shadows, eff_players, fog);
                            k::ItemTooltip("Scatters this light in the map's volumetric fog, so "
                                           "its beam shows in the haze. Off by default.");
                            k::VGap(10);
                        }
                        // C3-1: Per-light standalone Spotlight Beam Haze (works without fog/weather).
                        if (item->light_type == ss::kWireSpot || item->light_type == ss::kWireBarn) {
                            bool haze_on = item->beam_haze();
                            if (k::Checkbox("Beam haze##sandbox-beam-haze", &haze_on) && !measuring) {
                                d.send_pose(EditorAction::SceneSandboxLightMount, double(item->uid),
                                            {5.0, haze_on ? 1.0 : 0.0,
                                             double(item->haze_intensity),
                                             double(item->haze_scatter_g),
                                             double(item->haze_falloff)});
                            }
                            k::ItemTooltip("Adds a soft volumetric cone beam around this spotlight "
                                           "even when map weather and fog volumes are off.");
                            if (haze_on) {
                                k::VGap(6);
                                float hz = item->haze_intensity;
                                const auto hz_e = f::SliderLine(
                                    "Haze##sandbox-beam-haze-int", &hz, 0.05f, 2.5f, "%.2f", 76, 0,
                                    f::Resets(light_mount_wire::kDefHazeIntensity));
                                if ((hz_e.released || (hz_e.changed && !hz_e.active)) && !measuring) {
                                    d.send_pose(EditorAction::SceneSandboxLightMount,
                                                double(item->uid),
                                                {5.0, 1.0, double(hz),
                                                 double(item->haze_scatter_g),
                                                 double(item->haze_falloff)});
                                }
                            }
                            k::VGap(10);
                        }
                        // C3-3: Per-light Hero-Only Isolation Light (works in Stage AND Replay).
                        {
                            bool iso_on = item->hero_isolation();
                            if (k::Checkbox("Hero only (isolation)##sandbox-hero-iso", &iso_on) &&
                                !measuring) {
                                d.send_pose(
                                    EditorAction::SceneSandboxLightMount, double(item->uid),
                                    {4.0,
                                     iso_on ? double(light_mount_wire::kIsoAllHeroes)
                                            : double(light_mount_wire::kIsoOff),
                                     0.0});
                            }
                            k::ItemTooltip("Lights ONLY heroes using the live Hero-ID matte, "
                                           "leaving the map and background completely untouched.");
                            if (iso_on) {
                                k::VGap(6);
                                std::vector<std::string> iso_names;
                                std::vector<std::uint32_t> iso_uids;
                                iso_names.push_back("All heroes");
                                iso_uids.push_back(0u);
                                for (unsigned i = 0; i < scene_count; ++i) {
                                    if (!scene.items[i].uid || !scene.items[i].rig())
                                        continue;
                                    iso_names.push_back(scene.items[i].name[0] ? scene.items[i].name
                                                                               : "Stage hero");
                                    iso_uids.push_back(scene.items[i].uid);
                                }
                                EditorRoster iso_roster{};
                                if (!s.stage && editor_roster_snapshot(iso_roster)) {
                                    for (unsigned r = 0;
                                         r < std::min<unsigned>(iso_roster.count,
                                                                kEditorRosterPlayers);
                                         ++r) {
                                        char rname[112];
                                        roster_label(iso_roster.players[r], rname, sizeof(rname));
                                        iso_names.emplace_back(rname);
                                        iso_uids.push_back(light_mount_wire::kReplayUidBit |
                                                           (iso_roster.players[r].entity_index &
                                                            0x3FFFu));
                                    }
                                }
                                std::vector<const char*> iso_ptrs;
                                int iso_idx = 0;
                                for (std::size_t i = 0; i < iso_names.size(); ++i) {
                                    iso_ptrs.push_back(iso_names[i].c_str());
                                    if (item->isolation_mode == light_mount_wire::kIsoSpecificHero &&
                                        iso_uids[i] == item->isolation_target_uid && iso_uids[i] != 0)
                                        iso_idx = int(i);
                                }
                                const float pick_w = std::ceil(k::TextWidth("Pick") + 18.0f);
                                k::BeginRow(34, 8);
                                k::Label("Hero", 76);
                                const int next_iso = f::Combo(
                                    "##sandbox-iso-target", iso_idx, iso_ptrs.data(),
                                    int(iso_ptrs.size()), iso_ptrs[std::size_t(iso_idx)],
                                    -(pick_w + 8.0f), false, nullptr);
                                if (next_iso >= 0 && next_iso != iso_idx && !measuring) {
                                    const std::uint32_t tuid = iso_uids[std::size_t(next_iso)];
                                    d.send_pose(
                                        EditorAction::SceneSandboxLightMount, double(item->uid),
                                        {4.0,
                                         tuid ? double(light_mount_wire::kIsoSpecificHero)
                                              : double(light_mount_wire::kIsoAllHeroes),
                                         double(tuid)});
                                }
                                if (k::Button("Pick##sandbox-iso-pick", pick_w, k::Btn::Quiet) &&
                                    !measuring) {
                                    EditorRoster rsnap{};
                                    editor_roster_snapshot(rsnap);
                                    sandbox.viewport_pick.begin(
                                        PickIntent::LightIsolation,
                                        kPickStageCharacters | kPickReplayHeroes, item->uid,
                                        rsnap.sequence);
                                }
                                k::ItemTooltip("Click a hero in the 3D viewport to isolate this "
                                               "light onto only that hero.");
                                k::EndRow();
                            }
                            k::VGap(10);
                        }
                        // C3-1: Stage + Replay Light Mounts & Lock-On aim.
                        {
                            static const char* const kMountModes[6]{
                                "World", "Camera", "Mounted", "Chase", "Drone", "Orbit"};
                            static const char* const kAnchors[6]{
                                "Origin", "Pelvis", "Chest", "Head", "Hand L", "Hand R"};
                            int cur_mount = int(item->mount_mode < 6 ? item->mount_mode : 0);
                            if (cur_mount == 0 && eff_attach_cam)
                                cur_mount = light_mount_wire::kMountCamera;
                            k::BeginRow(34, 8);
                            k::Label("Mount", 76);
                            const int next_m =
                                f::Combo("##sandbox-mount-mode", cur_mount, kMountModes, 6,
                                         kMountModes[cur_mount], 0.0f, false, nullptr);
                            if (next_m >= 0 && next_m != cur_mount && !measuring) {
                                if (next_m == light_mount_wire::kMountCamera &&
                                    sandbox.pilot_light_uid == item->uid) {
                                    sandbox.pilot_light_uid = 0;
                                    clear_sandbox_override();
                                }
                                d.send_pose(EditorAction::SceneSandboxLightMount, double(item->uid),
                                            {0.0, double(next_m), double(item->mount_target_uid),
                                             double(item->mount_anchor)});
                            }
                            k::EndRow();
                            k::ItemTooltip("Attach this light to the camera, ride a hero/prop "
                                           "(Mounted), follow with spring lag (Chase), hold "
                                           "horizon (Drone), or circle smoothly (Orbit).");
                            // Build shared actor/target list for Mount & Lock-On.
                            const bool need_targets =
                                cur_mount >= light_mount_wire::kMountMounted ||
                                item->lock_on_mode == light_mount_wire::kLockTarget;
                            std::vector<std::string> tgt_names;
                            std::vector<std::uint32_t> tgt_uids;
                            std::vector<const char*> tgt_ptrs;
                            EditorRoster tgt_roster{};
                            if (need_targets) {
                                tgt_names.push_back("None");
                                tgt_uids.push_back(0u);
                                for (unsigned i = 0; i < scene_count; ++i) {
                                    if (!scene.items[i].uid || scene.items[i].uid == item->uid ||
                                        scene.items[i].is_light || scene.items[i].plume() ||
                                        scene.items[i].fog_volume())
                                        continue;
                                    tgt_names.push_back(scene.items[i].name[0] ? scene.items[i].name
                                                                               : "Object");
                                    tgt_uids.push_back(scene.items[i].uid);
                                }
                                if (!s.stage && editor_roster_snapshot(tgt_roster)) {
                                    for (unsigned r = 0;
                                         r < std::min<unsigned>(tgt_roster.count,
                                                                kEditorRosterPlayers);
                                         ++r) {
                                        char rname[112];
                                        roster_label(tgt_roster.players[r], rname, sizeof(rname));
                                        tgt_names.emplace_back(rname);
                                        tgt_uids.push_back(light_mount_wire::kReplayUidBit |
                                                           (tgt_roster.players[r].entity_index &
                                                            0x3FFFu));
                                    }
                                }
                                for (const auto& nm : tgt_names)
                                    tgt_ptrs.push_back(nm.c_str());
                            }
                            if (cur_mount >= light_mount_wire::kMountMounted) {
                                k::VGap(6);
                                int mt_idx = 0;
                                for (std::size_t i = 1; i < tgt_uids.size(); ++i)
                                    if (tgt_uids[i] == item->mount_target_uid)
                                        mt_idx = int(i);
                                const float pick_w = std::ceil(k::TextWidth("Pick") + 18.0f);
                                k::BeginRow(34, 8);
                                k::Label("Target", 76);
                                const int next_mt = f::Combo(
                                    "##sandbox-mount-tgt", mt_idx, tgt_ptrs.data(),
                                    int(tgt_ptrs.size()), tgt_ptrs[std::size_t(mt_idx)],
                                    -(pick_w + 8.0f), false, nullptr);
                                if (next_mt >= 0 && next_mt != mt_idx && !measuring) {
                                    d.send_pose(
                                        EditorAction::SceneSandboxLightMount, double(item->uid),
                                        {0.0, double(cur_mount),
                                         double(tgt_uids[std::size_t(next_mt)]),
                                         double(item->mount_anchor)});
                                }
                                if (k::Button("Pick##sandbox-mount-pick", pick_w, k::Btn::Quiet) &&
                                    !measuring) {
                                    sandbox.viewport_pick.begin(
                                        PickIntent::LightTarget,
                                        kPickStageCharacters | kPickStageProps | kPickReplayHeroes,
                                        item->uid & 0x7FFFu, tgt_roster.sequence);
                                }
                                k::EndRow();
                                k::VGap(6);
                                int cur_anc = int(item->mount_anchor < 6 ? item->mount_anchor : 0);
                                k::BeginRow(34, 8);
                                k::Label("Anchor", 76);
                                const int next_anc =
                                    f::Combo("##sandbox-mount-anc", cur_anc, kAnchors, 6,
                                             kAnchors[cur_anc], 0.0f, false, nullptr);
                                if (next_anc >= 0 && next_anc != cur_anc && !measuring) {
                                    d.send_pose(
                                        EditorAction::SceneSandboxLightMount, double(item->uid),
                                        {0.0, double(cur_mount), double(item->mount_target_uid),
                                         double(next_anc)});
                                }
                                k::EndRow();
                            }
                            if (cur_mount == light_mount_wire::kMountOrbit) {
                                k::VGap(6);
                                float rad = item->mount_offset[0] > 1.f ? item->mount_offset[0]
                                                                        : 120.f;
                                float az = item->mount_offset[1];
                                float ht = item->mount_offset[2];
                                float spd = item->orbit_speed_deg;
                                const auto r_e = f::SliderLine("Orbit rad##lm-orad", &rad, 16.f,
                                                               800.f, "%.0f u", 76, 0,
                                                               f::Resets(120.f));
                                k::VGap(4);
                                const auto a_e = f::SliderLine("Angle##lm-oaz", &az, -180.f, 180.f,
                                                               "%.0f\xC2\xB0", 76, 0,
                                                               f::Resets(0.f));
                                k::VGap(4);
                                const auto h_e = f::SliderLine("Height##lm-oht", &ht, -200.f, 400.f,
                                                               "%.0f u", 76, 0, f::Resets(60.f));
                                if ((r_e.released || a_e.released || h_e.released ||
                                     (r_e.changed && !r_e.active) || (a_e.changed && !a_e.active) ||
                                     (h_e.changed && !h_e.active)) &&
                                    !measuring) {
                                    d.send_pose(EditorAction::SceneSandboxLightMount,
                                                double(item->uid),
                                                {1.0, double(rad), double(az), double(ht)});
                                }
                                k::VGap(4);
                                const auto s_e = f::SliderLine("Speed##lm-ospd", &spd, -360.f,
                                                               360.f, "%.0f\xC2\xB0/s", 76, 0,
                                                               f::Resets(45.f));
                                if ((s_e.released || (s_e.changed && !s_e.active)) && !measuring) {
                                    d.send_pose(EditorAction::SceneSandboxLightMount,
                                                double(item->uid),
                                                {2.0, double(spd), double(item->mount_lag)});
                                }
                            } else if (cur_mount >= light_mount_wire::kMountCamera) {
                                k::VGap(6);
                                float ox = item->mount_offset[0];
                                float oy = item->mount_offset[1];
                                float oz = item->mount_offset[2];
                                const auto x_e = f::SliderLine("Offset X##lm-ox", &ox, -400.f,
                                                               400.f, "%.0f u", 76, 0,
                                                               f::Resets(0.f));
                                k::VGap(4);
                                const auto y_e = f::SliderLine("Offset Y##lm-oy", &oy, -400.f,
                                                               400.f, "%.0f u", 76, 0,
                                                               f::Resets(0.f));
                                k::VGap(4);
                                const auto z_e = f::SliderLine("Offset Z##lm-oz", &oz, -400.f,
                                                               400.f, "%.0f u", 76, 0,
                                                               f::Resets(0.f));
                                if ((x_e.released || y_e.released || z_e.released ||
                                     (x_e.changed && !x_e.active) || (y_e.changed && !y_e.active) ||
                                     (z_e.changed && !z_e.active)) &&
                                    !measuring) {
                                    d.send_pose(EditorAction::SceneSandboxLightMount,
                                                double(item->uid),
                                                {1.0, double(ox), double(oy), double(oz)});
                                }
                                if (cur_mount == light_mount_wire::kMountChase ||
                                    cur_mount == light_mount_wire::kMountDrone) {
                                    k::VGap(4);
                                    float lag = item->mount_lag;
                                    const auto l_e = f::SliderLine("Chase lag##lm-lag", &lag, 0.f,
                                                                   2.5f, "%.2f s", 76, 0,
                                                                   f::Resets(0.18f));
                                    if ((l_e.released || (l_e.changed && !l_e.active)) &&
                                        !measuring) {
                                        d.send_pose(EditorAction::SceneSandboxLightMount,
                                                    double(item->uid),
                                                    {2.0, double(item->orbit_speed_deg),
                                                     double(lag)});
                                    }
                                }
                            }
                            k::VGap(8);
                            bool lock_on = item->lock_on_mode == light_mount_wire::kLockTarget;
                            if (k::Checkbox("Lock-on aim##sandbox-lock-on", &lock_on) &&
                                !measuring) {
                                const std::uint32_t default_tgt =
                                    item->lock_target_uid ? item->lock_target_uid
                                                          : item->mount_target_uid;
                                d.send_pose(
                                    EditorAction::SceneSandboxLightMount, double(item->uid),
                                    {3.0, lock_on ? 1.0 : 0.0, double(default_tgt),
                                     double(item->lock_anchor)});
                            }
                            k::ItemTooltip("Continuously aims this light at the chosen hero or "
                                           "object anchor every frame.");
                            if (lock_on) {
                                k::VGap(6);
                                int lt_idx = 0;
                                for (std::size_t i = 1; i < tgt_uids.size(); ++i)
                                    if (tgt_uids[i] == item->lock_target_uid)
                                        lt_idx = int(i);
                                const float pick_w = std::ceil(k::TextWidth("Pick") + 18.0f);
                                k::BeginRow(34, 8);
                                k::Label("Aim at", 76);
                                const int next_lt = f::Combo(
                                    "##sandbox-lock-tgt", lt_idx, tgt_ptrs.data(),
                                    int(tgt_ptrs.size()), tgt_ptrs[std::size_t(lt_idx)],
                                    -(pick_w + 8.0f), false, nullptr);
                                if (next_lt >= 0 && next_lt != lt_idx && !measuring) {
                                    d.send_pose(EditorAction::SceneSandboxLightMount,
                                                double(item->uid),
                                                {3.0, 1.0, double(tgt_uids[std::size_t(next_lt)]),
                                                 double(item->lock_anchor)});
                                }
                                if (k::Button("Pick##sandbox-lock-pick", pick_w, k::Btn::Quiet) &&
                                    !measuring) {
                                    sandbox.viewport_pick.begin(
                                        PickIntent::LightTarget,
                                        kPickStageCharacters | kPickStageProps | kPickReplayHeroes,
                                        (item->uid & 0x7FFFu) | 0x8000u, tgt_roster.sequence);
                                }
                                k::EndRow();
                                k::VGap(6);
                                int cur_lanc = int(item->lock_anchor < 6 ? item->lock_anchor : 0);
                                k::BeginRow(34, 8);
                                k::Label("Aim part", 76);
                                const int next_lanc =
                                    f::Combo("##sandbox-lock-anc", cur_lanc, kAnchors, 6,
                                             kAnchors[cur_lanc], 0.0f, false, nullptr);
                                if (next_lanc >= 0 && next_lanc != cur_lanc && !measuring) {
                                    d.send_pose(EditorAction::SceneSandboxLightMount,
                                                double(item->uid),
                                                {3.0, 1.0, double(item->lock_target_uid),
                                                 double(next_lanc)});
                                }
                                k::EndRow();
                            }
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
                            stream_scene_slider(
                                d, "Outer cone###sandbox-ortho-outer", item->outer_cone, 1.f, 89.5f,
                                "%.1f\xC2\xB0", 76, f::Resets(42.0f), now, measuring,
                                "The ortho light's beam width (radius * sin of this angle). Right-click resets.",
                                [&](double v) {
                                    const double clamped = std::clamp(v, 1.0, 89.5);
                                    return d.send_pose(EditorAction::SceneSandboxSetCone, selected_index,
                                                       {std::min(double(item->inner_cone), clamped), clamped});
                                });
                            k::VGap(10);
                        }
                        if (cone) {
                            constexpr const char* labels[]{"Inner cone###sandbox-inner",
                                                           "Outer cone###sandbox-outer"};
                            auto& inner = d.scene_number(labels[0], item->inner_cone);
                            auto& outer = d.scene_number(labels[1], item->outer_cone);
                            float inner_value = float(inner.value);
                            float outer_value = float(outer.value);
                            auto inner_edit = f::SliderLine(labels[0], &inner_value, 0.f, 89.f,
                                                            "%.1f\xC2\xB0", 76, 0);
                            k::VGap(4);
                            auto outer_edit = f::SliderLine(labels[1], &outer_value, 1.f, 89.5f,
                                                            "%.1f\xC2\xB0", 76, 0);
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
                                        stream_scene_slider(
                                            d, labels[axis], axis ? shown_y : double(item->softness),
                                            0.f, 100.f, "%.0f %%", 76, f::SliderOpts{}, now,
                                            measuring, nullptr,
                                            [&](double v) {
                                                const double cl = std::clamp(v, 0.0, 1.0);
                                                return send_soft(axis ? double(item->softness) : cl,
                                                                 axis ? cl : shown_y, lum_now);
                                            },
                                            100.0);
                                    }
                                }
                                k::VGap(10);
                            }
                            stream_scene_slider(
                                d, "Luminaire###sandbox-luminaire", lum_now,
                                ss::kLuminaireScaleMin, ss::kLuminaireScaleMax, "%.2f x", 76,
                                f::Resets(1.0f, f::Map::Log), now, measuring,
                                "Scales the light's soft source: larger spreads highlights and softens shadows. Right-click resets to 1.00 x.",
                                [&](double v) {
                                    return send_soft(item->softness,
                                                     linked ? -1.0 : double(item->soft_y), v);
                                });
                            k::VGap(10);
                        }
                        k::Label("Aim & direction", 76);
                        k::VGap(4);
                        draw_angles("light-", true);
                    }
                    char layers_detail[64];
                    std::snprintf(layers_detail, sizeof(layers_detail), "%s \xC2\xB7 %s",
                                  item->visible() ? "Visible" : "Hidden",
                                  item->include_in_players() ? "Players + World" : "World only");
                    draw_transform_and_layers(layers_detail, item->visible(), item->cast_shadows(),
                                              item->include_in_players(), false, false, true, true,
                                              false, "##sandbox-flag");
                } else if (item->plume()) {
                    static const char* const kPlumeTips[ss::kPlumePresetCount] = {
                        "Dark, dense and slow: smoke from a fire.",
                        "Bright white and fast: a steam vent.",
                        "Pale and calm in every direction: low mist.",
                        "Warm orange and rising: smoke full of embers."};
                    draw_preset_pills(ss::kPlumePresetCount, ss::kPlumePresetLabels, kPlumeTips,
                                      "##sandbox-plume-preset", false);
                    k::VGap(10);
                    k::BeginRow(34, 6);
                    k::Label("Colour", 76);
                    {
                        ColorSwatchOpts o{"##sandbox-plume-swatch", "##sandbox-plume-color-popup", "##plume-hsv",
                                          "Pick a plume colour"};
                        o.hand_cursor = true;
                        o.position_popup = false;
                        o.commit_on_close = false;
                        o.editing_flag = &sandbox.color_editing;
                        kara_color_swatch_popup(
                            sandbox.color, sandbox.color_dirty, sandbox.color_commit_at, now, measuring, o,
                            [&](const double c[3]) {
                                if (send_pose(d, EditorAction::SceneSandboxSetColor, selected_index,
                                              std::clamp(c[0], 0.0, 1.0), std::clamp(c[1], 0.0, 1.0),
                                              std::clamp(c[2], 0.0, 1.0)))
                                    sandbox.color_pending_until = now + 1;
                            },
                            [] {});
                    }
                    k::Spring(18);
                    key_diamond(d, "##sandbox-key-plume", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[1], 30);
                    k::EndRow();
                    {
                        static const char* const rgb_labels[3] = {
                            "R###sandbox-plume-r", "G###sandbox-plume-g", "B###sandbox-plume-b"};
                        sandbox_rgb_sliders(d, sandbox, selected_index, now, rgb_labels);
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
                        constexpr const char* label = "Jet speed###sandbox-plume-jet";
                        auto& n = d.number(label, double(item->softness) * ss::kPlumeJetMax);
                        float speed = float(n.value);
                        const auto e = f::SliderLine(label, &speed, 0.f, ss::kPlumeJetMax,
                                                     "%.0f u/s", 76, 0, f::Resets(650.0f));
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
                        const bool omni = item->outer_cone >= ss::kPlumeConeMax;
                        constexpr const char* label = "Cone###sandbox-plume-cone";
                        auto& n = d.scene_number(label, item->outer_cone);
                        float cone_value = float(n.value);
                        bool omni_on = omni;
                        k::BeginColumns(8, std::max(40.0f, k::Avail() - 72.0f));
                        f::SliderOpts opt = f::Resets(63.3f, omni);
                        const auto e = f::SliderLine(label, &cone_value, ss::kPlumeConeMin,
                                                     ss::kPlumeConeMax, "%.1f\xC2\xB0", 76, 0, opt);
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
                        draw_angles("plume-", false);
                    }
                    draw_transform_and_layers(eff_visible ? "Visible" : "Hidden", eff_visible,
                                              eff_shadows, eff_players, false, false, false, true,
                                              false, "##sandbox-flag");
                } else if (item->fog_volume()) {
                    static const char* const kFogTips[ss::kFogPresetCount] = {
                        "Cool blue-grey alley haze box.",
                        "Wide, low-lying street mist with soft ground rolloff.",
                        "Dense teal-slate crypt fog sphere.",
                        "Vibrant neon smoke cloud sphere."};
                    draw_preset_pills(ss::kFogPresetCount, ss::kFogPresetLabels, kFogTips,
                                      "##sandbox-fog-preset", true);
                    k::VGap(10);
                    {
                        const bool is_sphere = item->light_type == ss::kWireSpot;
                        k::BeginRow(30, 6);
                        k::Label("Shape", 76);
                        const float sw = std::floor((k::Avail() - 4.0f) * 0.5f);
                        if (k::Tab("Box##sandbox-fog-box", !is_sphere, sw) && is_sphere &&
                            !measuring) {
                            d.send_pose(EditorAction::SceneSandboxSetLightType, selected_index, {double(ss::kWireOmni)});
                        }
                        if (k::Tab("Sphere##sandbox-fog-sphere", is_sphere, 0, false) &&
                            !is_sphere && !measuring) {
                            d.send_pose(EditorAction::SceneSandboxSetLightType, selected_index, {double(ss::kWireSpot)});
                        }
                        k::EndRow();
                    }
                    k::VGap(10);
                    k::BeginRow(34, 6);
                    k::Label("Colour", 76);
                    {
                        ColorSwatchOpts o{"##sandbox-fog-swatch", "##sandbox-fog-color-popup", "##fogvol-hsv",
                                          "Pick a fog volume colour"};
                        o.hand_cursor = true;
                        o.position_popup = false;
                        o.commit_on_close = false;
                        o.editing_flag = &sandbox.color_editing;
                        kara_color_swatch_popup(
                            sandbox.color, sandbox.color_dirty, sandbox.color_commit_at, now, measuring, o,
                            [&](const double c[3]) {
                                if (send_pose(d, EditorAction::SceneSandboxSetColor, selected_index,
                                              std::clamp(c[0], 0.0, 1.0), std::clamp(c[1], 0.0, 1.0),
                                              std::clamp(c[2], 0.0, 1.0)))
                                    sandbox.color_pending_until = now + 1;
                            },
                            [] {});
                    }
                    k::Spring(18);
                    key_diamond(d, "##sandbox-key-fog", move_key_state(item->uid),
                                EditorAction::SceneAnimMoveKey, selected_index,
                                sandbox.key_rects[1], 30);
                    k::EndRow();
                    {
                        static const char* const rgb_labels[3] = {
                            "R###sandbox-fog-r", "G###sandbox-fog-g", "B###sandbox-fog-b"};
                        sandbox_rgb_sliders(d, sandbox, selected_index, now, rgb_labels);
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
                        const auto ey = f::SliderLine("Width Y###sandbox-fog-ay", &vy,
                                                      fog::kAspectMin, fog::kAspectMax, "%.2f x",
                                                      76, 0, f::Resets(1.0f, f::Map::Log));
                        k::VGap(4);
                        const auto ez = f::SliderLine("Height Z###sandbox-fog-az", &vz,
                                                      fog::kAspectMin, fog::kAspectMax, "%.2f x",
                                                      76, 0, f::Resets(0.5f, f::Map::Log));
                        ay.value = vy;
                        ay.active = ey.active;
                        az.value = vz;
                        az.active = ez.active;
                        if ((ey.released || ez.released) && !measuring) {
                            if (d.send_pose(EditorAction::SceneSandboxSetCone, selected_index, {std::clamp(ay.value, double(fog::kAspectMin), double(fog::kAspectMax)), std::clamp(az.value, double(fog::kAspectMin), double(fog::kAspectMax))})) {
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
                        const auto ee = f::SliderLine("Edge fade###sandbox-fog-edge", &ve, 0.f,
                                                      100.f, "%.0f %%", 76, 0, f::Resets(35.0f));
                        k::VGap(4);
                        const auto eh = f::SliderLine("Height fade###sandbox-fog-height", &vh, 0.f,
                                                      100.f, "%.0f %%", 76, 0, f::Resets(25.0f));
                        edge.value = ve;
                        edge.active = ee.active;
                        hfade.value = vh;
                        hfade.active = eh.active;
                        if ((ee.released || eh.released) && !measuring) {
                            if (d.send_pose(EditorAction::SceneSandboxSetSoftness, selected_index, {std::round(std::clamp(edge.value / 100.0, 0.0, 1.0) * 10000.0) / 10000.0, 0.0, std::round(std::clamp(hfade.value / 100.0, 0.0, 1.0) * 10000.0) / 10000.0})) {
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
                        draw_angles("fog-", true);
                    }
                    draw_transform_and_layers(eff_visible ? "Visible" : "Hidden", eff_visible,
                                              eff_shadows, eff_players, false, false, false, false,
                                              false, "##sandbox-flag");
                } else if (item->custom_mesh()) {
                    const auto cm_snap = editor_custom_mesh_snapshot();
                    const custom_mesh_wire::MeshWireRow* mrow =
                        cm_snap ? cm_snap->find(item->uid) : nullptr;
                    auto& cm = sandbox.custom_mesh;
                    if (cm.edit_uid != item->uid) {
                        cm.edit_uid = item->uid;
                        std::memset(cm.text3d_buf, 0, sizeof(cm.text3d_buf));
                        if (mrow && item->text3d())
                            std::snprintf(cm.text3d_buf, sizeof(cm.text3d_buf), "%s",
                                          mrow->source_text_or_path);
                        if (mrow) {
                            cm.emissive_color[0] = mrow->emissive_rgb[0];
                            cm.emissive_color[1] = mrow->emissive_rgb[1];
                            cm.emissive_color[2] = mrow->emissive_rgb[2];
                        } else {
                            cm.emissive_color[0] = cm.emissive_color[1] = cm.emissive_color[2] = 1.0;
                        }
                    } else if (mrow && !cm.emissive_editing && now > cm.emissive_pending_until) {
                        cm.emissive_color[0] = mrow->emissive_rgb[0];
                        cm.emissive_color[1] = mrow->emissive_rgb[1];
                        cm.emissive_color[2] = mrow->emissive_rgb[2];
                    }
                    if (mrow && !sandbox.color_editing && now > sandbox.color_pending_until) {
                        sandbox.color[0] = mrow->tint_rgba[0];
                        sandbox.color[1] = mrow->tint_rgba[1];
                        sandbox.color[2] = mrow->tint_rgba[2];
                    }
                    cm.emissive_editing = false;

                    const int cur_shader = mrow ? int(mrow->shader_mode) : 0;
                    bool cur_unlit =
                        mrow ? ((mrow->flags & custom_mesh_wire::kFlagUnlitOverride) != 0) : false;
                    const float cur_em_int = mrow ? mrow->emissive_intensity : 0.0f;
                    const float cur_rough = mrow ? mrow->roughness : 0.55f;
                    const float cur_metal = mrow ? mrow->metallic : 0.0f;
                    const float cur_outline = mrow ? mrow->outline_width : 0.0f;

                    if (item->text3d()) {
                        static const char* const kFonts[8] = {
                            "Segoe UI", "Arial", "Impact", "Georgia",
                            "Consolas", "Bahnschrift", "Times New Roman", "Verdana"};
                        int font_idx = 0;
                        if (mrow) {
                            for (int fi = 0; fi < 8; ++fi)
                                if (std::strcmp(mrow->font_name, kFonts[fi]) == 0)
                                    font_idx = fi;
                        }
                        k::BeginRow(30, 6);
                        k::Label("Text", 76);
                        (void)k::InputField("##sandbox-text3d-content", cm.text3d_buf,
                                            int(sizeof(cm.text3d_buf)), k::Avail() - 56.0f);
                        const bool text_active = ImGui::IsItemActive();
                        const bool text_committed = ImGui::IsItemDeactivatedAfterEdit();
                        const bool apply_clk = k::Button("Set##sandbox-text3d-apply", 50.0f);
                        k::EndRow();
                        if (!text_active && !text_committed && !apply_clk && mrow &&
                            now > cm.text3d_pending_until &&
                            std::strcmp(cm.text3d_buf, mrow->source_text_or_path) != 0) {
                            std::snprintf(cm.text3d_buf, sizeof(cm.text3d_buf), "%s",
                                          mrow->source_text_or_path);
                        }
                        if ((text_committed || apply_clk) && !measuring) {
                            const std::size_t tlen = std::strlen(cm.text3d_buf);
                            const std::size_t chunks = std::max<std::size_t>(1, (tlen + 22u) / 23u);
                            for (std::size_t ci = 0; ci < chunks; ++ci) {
                                const std::size_t off = ci * 23u;
                                const std::size_t n = std::min<std::size_t>(23u, tlen > off ? tlen - off : 0u);
                                unsigned char bytes[24]{};
                                if (n > 0)
                                    std::memcpy(bytes, cm.text3d_buf + off, n);
                                CameraPose p{};
                                p[0] = (ci == 0) ? 4.0 : 5.0;
                                for (int wi = 0; wi < 6; ++wi) {
                                    std::uint32_t w = 0;
                                    std::memcpy(&w, bytes + wi * 4, 4);
                                    p[1 + wi] = double(w);
                                }
                                d.send(EditorAction::SceneSandboxSetMeshLook, double(selected_index), &p);
                            }
                            cm.text3d_pending_until = now + 0.8;
                        }
                        k::VGap(8);
                        const float t_size_cur = mrow ? mrow->text_size : 24.0f;
                        const float t_ext_cur = mrow ? mrow->text_extrude : 4.0f;
                        const float t_bev_cur = mrow ? mrow->text_bevel : 0.5f;
                        k::BeginRow(30, 6);
                        k::Label("Font", 76);
                        const int picked_f =
                            f::Combo("##sandbox-text3d-font", font_idx, kFonts, 8, kFonts[font_idx],
                                     k::Avail(), false);
                        k::EndRow();
                        if (picked_f >= 0 && picked_f < 8 && picked_f != font_idx && !measuring) {
                            d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                        {3.0, double(t_size_cur), double(t_ext_cur),
                                         double(t_bev_cur), double(picked_f)});
                        }
                        k::VGap(8);
                        auto& sz_n = d.number("Size###sandbox-t3d-size", double(t_size_cur));
                        auto& ex_n = d.number("Extrude###sandbox-t3d-ext", double(t_ext_cur));
                        auto& bv_n = d.number("Bevel###sandbox-t3d-bev", double(t_bev_cur));
                        float vsz = float(std::clamp(sz_n.value, 1.0, 512.0));
                        float vex = float(std::clamp(ex_n.value, 0.0, 128.0));
                        float vbv = float(std::clamp(bv_n.value, 0.0, 16.0));
                        const auto esz = f::SliderLine("Size###sandbox-t3d-size", &vsz, 1.0f, 512.0f,
                                                       "%.0f u", 76, 0, f::Resets(24.0f, f::Map::Log));
                        k::VGap(4);
                        const auto eex = f::SliderLine("Extrude###sandbox-t3d-ext", &vex, 0.0f, 128.0f,
                                                       "%.1f u", 76, 0, f::Resets(4.0f));
                        k::VGap(4);
                        const auto ebv = f::SliderLine("Bevel###sandbox-t3d-bev", &vbv, 0.0f, 16.0f,
                                                       "%.2f u", 76, 0, f::Resets(0.5f));
                        sz_n.value = vsz;
                        sz_n.active = esz.active;
                        ex_n.value = vex;
                        ex_n.active = eex.active;
                        bv_n.value = vbv;
                        bv_n.active = ebv.active;
                        if ((esz.released || eex.released || ebv.released) && !measuring) {
                            if (d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                            {3.0, double(vsz), double(vex), double(vbv),
                                             double(font_idx)})) {
                                sz_n.pending_until = now + 0.8;
                                ex_n.pending_until = now + 0.8;
                                bv_n.pending_until = now + 0.8;
                            }
                        }
                        k::VGap(10);
                    }

                    {
                        static const char* const kShaderLabels[3]{"Lit NPR", "Lit PBR", "Unlit"};
                        int sm = std::clamp(cur_shader, 0, 2);
                        if (k::Segmented("##sandbox-mesh-shader", &sm, kShaderLabels, 3, 0) &&
                            sm != cur_shader && !measuring) {
                            d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                        {0.0, double(sm), cur_unlit ? 1.0 : 0.0});
                        }
                        k::VGap(8);
                        if (k::Checkbox("Unlit / Emissive override##sandbox-mesh-unlit", &cur_unlit) &&
                            !measuring) {
                            d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                        {0.0, double(sm), cur_unlit ? 1.0 : 0.0});
                        }
                    }

                    auto send_mesh_tint = [&](const double c[3]) {
                        if (send_pose(d, EditorAction::SceneSandboxSetColor, selected_index,
                                      std::clamp(c[0], 0.0, 1.0), std::clamp(c[1], 0.0, 1.0),
                                      std::clamp(c[2], 0.0, 1.0))) {
                            sandbox.color_editing = true;
                            sandbox.color_pending_until = now + 1;
                        }
                    };
                    auto send_mesh_emissive = [&](const double c[3]) {
                        if (d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                        {1.0, std::clamp(c[0], 0.0, 1.0),
                                         std::clamp(c[1], 0.0, 1.0),
                                         std::clamp(c[2], 0.0, 1.0), double(cur_em_int)})) {
                            cm.emissive_editing = true;
                            cm.emissive_pending_until = now + 1;
                        }
                    };

                    k::VGap(10);
                    k::BeginRow(34, 6);
                    k::Label("Tint", 76);
                    {
                        ColorSwatchOpts o{"##sandbox-mesh-tint-swatch", "##sandbox-mesh-tint-popup",
                                          "##mesh-tint-hsv", "Pick a mesh tint colour",
                                          262.f, 286.f, 242.f};
                        o.hand_cursor = true;
                        o.appearing_only = false;
                        o.frame_style = true;
                        o.position_popup = true;
                        o.commit_on_close = true;
                        o.popup_open_out = &sandbox_color_popup_;
                        o.editing_flag = &sandbox.color_editing;
                        kara_color_swatch_popup(
                            sandbox.color, sandbox.color_dirty, sandbox.color_commit_at, now,
                            measuring, o, send_mesh_tint, [] {});
                    }
                    k::EndRow();
                    {
                        static const char* const rgb_labels[3] = {
                            "R###sandbox-mesh-r", "G###sandbox-mesh-g", "B###sandbox-mesh-b"};
                        sandbox_rgb_sliders(d, sandbox, selected_index, now, rgb_labels);
                    }

                    k::VGap(10);
                    k::BeginRow(34, 6);
                    k::Label("Emissive", 76);
                    {
                        ColorSwatchOpts o{"##sandbox-mesh-em-swatch", "##sandbox-mesh-em-popup",
                                          "##mesh-em-hsv", "Pick an emissive glow colour",
                                          262.f, 286.f, 242.f};
                        o.hand_cursor = true;
                        o.appearing_only = false;
                        o.frame_style = true;
                        o.position_popup = true;
                        o.commit_on_close = true;
                        o.popup_open_out = &sandbox_color_popup_;
                        o.editing_flag = &cm.emissive_editing;
                        kara_color_swatch_popup(
                            cm.emissive_color, cm.emissive_dirty, cm.emissive_commit_at, now,
                            measuring, o, send_mesh_emissive, [] {});
                    }
                    k::EndRow();
                    k::VGap(6);
                    {
                        auto& em_n = d.number("Glow###sandbox-mesh-emissive", double(cur_em_int));
                        float vem = float(std::clamp(em_n.value, 0.0, 20.0));
                        const auto eem = f::SliderLine("Glow###sandbox-mesh-emissive", &vem, 0.0f,
                                                       20.0f, "%.2f", 76, 0, f::Resets(0.0f));
                        em_n.value = vem;
                        em_n.active = eem.active;
                        if (eem.released && !measuring) {
                            if (d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                            {1.0, cm.emissive_color[0], cm.emissive_color[1],
                                             cm.emissive_color[2], double(vem)}))
                                em_n.pending_until = now + 0.8;
                        }
                    }

                    k::VGap(8);
                    {
                        auto& r_n = d.number("Roughness###sandbox-mesh-rough", double(cur_rough));
                        auto& m_n = d.number("Metallic###sandbox-mesh-metal", double(cur_metal));
                        auto& o_n = d.number("Outline###sandbox-mesh-outline", double(cur_outline));
                        float vr = float(std::clamp(r_n.value, 0.0, 1.0));
                        float vm = float(std::clamp(m_n.value, 0.0, 1.0));
                        float vo = float(std::clamp(o_n.value, 0.0, 4.0));
                        const auto er = f::SliderLine("Roughness###sandbox-mesh-rough", &vr, 0.0f,
                                                      1.0f, "%.2f", 76, 0, f::Resets(0.55f));
                        k::VGap(4);
                        const auto em = f::SliderLine("Metallic###sandbox-mesh-metal", &vm, 0.0f,
                                                      1.0f, "%.2f", 76, 0, f::Resets(0.0f));
                        k::VGap(4);
                        const auto eo = f::SliderLine("Outline###sandbox-mesh-outline", &vo, 0.0f,
                                                      4.0f, "%.2f", 76, 0, f::Resets(0.0f));
                        r_n.value = vr;
                        r_n.active = er.active;
                        m_n.value = vm;
                        m_n.active = em.active;
                        o_n.value = vo;
                        o_n.active = eo.active;
                        if ((er.released || em.released || eo.released) && !measuring) {
                            if (d.send_pose(EditorAction::SceneSandboxSetMeshLook, selected_index,
                                            {2.0, double(vr), double(vm), double(vo)})) {
                                r_n.pending_until = now + 0.8;
                                m_n.pending_until = now + 0.8;
                                o_n.pending_until = now + 0.8;
                            }
                        }
                    }

                    k::VGap(10);
                    transform("Scale###sandbox-mesh-scale", item->scale, ss::kScaleMin,
                              ss::kScaleMax, "%.2f", 6, f::Opts(f::Map::Log));
                    char cm_layers_detail[80];
                    std::snprintf(cm_layers_detail, sizeof(cm_layers_detail),
                                  "%s \xC2\xB7 %s", eff_visible ? "Visible" : "Hidden",
                                  eff_players ? "Players + World" : "World only");
                    draw_transform_and_layers(cm_layers_detail, eff_visible, eff_shadows,
                                              eff_players, false, true, true, false, false,
                                              "##sandbox-mesh");
                } else {
                    const auto held_poses = editor_scene_rig_snapshot();
                    const rig::Pose* held_pose =
                        held_poses ? held_poses->find(item->uid) : nullptr;
                    const bool held = held_pose && held_pose->attach.active();
                    k::BeginRow(34, 10);
                    k::Label("Model", 64);
                    {
                        const ImRect mf = k::Place(0.0f, 34.0f);
                        auto* mdl = ImGui::GetWindowDrawList();
                        mdl->AddRectFilled(mf.Min, mf.Max, t::U32(t::bg_field), 4.0f * scale);
                        mdl->AddRect(mf.Min, mf.Max, t::U32(t::border_default), 4.0f * scale, 0,
                                     std::max(1.0f, scale));
                        const char* full_m = item->wire_model[0] ? item->wire_model : item->model;
                        const bool swap_off = item->rig() || held || selected_index >= scene_count;
                        const float sw_w = 28.0f * scale;
                        const ImRect sw_r(ImVec2(mf.Max.x - sw_w - 3.0f * scale, mf.Min.y + 3.0f * scale),
                                          ImVec2(mf.Max.x - 3.0f * scale, mf.Max.y - 3.0f * scale));
                        const float path_w_d = std::max(40.0f, (sw_r.Min.x - mf.Min.x) / scale - 16.0f);
                        const std::string fitted_m = sandbox_fit(full_m, path_w_d, k::Role::Body);
                        k::PaintText(mdl, k::Role::Body, fitted_m.c_str(),
                                     ImVec2(mf.Min.x + 10.0f * scale, mf.Min.y + 8.0f * scale),
                                     18.0f, t::U32(t::text_primary));
                        const ImGuiID sid = ImGui::GetID("Swap...##sandbox-swap");
                        ImGui::ItemAdd(sw_r, sid);
                        bool shov = false, sheld = false;
                        const bool sclk = !swap_off && ImGui::ButtonBehavior(sw_r, sid, &shov, &sheld);
                        if (shov && !swap_off) {
                            mdl->AddRectFilled(sw_r.Min, sw_r.Max, rail_theme::U32(28, 28, 31, 255),
                                               4.0f * scale);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        }
                        draw_kara_inline_icon(
                            mdl, ImVec2((sw_r.Min.x + sw_r.Max.x) * 0.5f,
                                        (sw_r.Min.y + sw_r.Max.y) * 0.5f),
                            scale, 3,
                            t::U32(swap_off ? t::icon_disabled
                                   : shov   ? t::text_primary
                                            : t::text_muted));
                        if (shov)
                            k::ShowTooltip(
                                item->rig()
                                    ? "A character keeps its hero model."
                                    : "Pick another stock model for this prop; its place, "
                                      "angles, scale and layers stay.");
                        if (sclk && !measuring) {
                            sandbox.swap_index = selected_index;
                            sandbox.swap_uid = item->uid;
                            sandbox.source = 0;
                            sandbox.page = 1;
                        }
                    }
                    k::EndRow();
                    k::VGap(10);
                    transform("Scale###sandbox-scale", item->scale, ss::kScaleMin,
                              ss::kScaleMax, "%.2f", 6, f::Opts(f::Map::Log));
                    char layers_detail[80];
                    std::snprintf(layers_detail, sizeof(layers_detail),
                                  "%s \xC2\xB7 Shadows %s \xC2\xB7 %s",
                                  eff_visible ? "Visible" : "Hidden",
                                  eff_shadows ? "on" : "off",
                                  eff_players ? "Players + World" : "World only");
                    draw_transform_and_layers(layers_detail, eff_visible, eff_shadows, eff_players,
                                              true, true, true, false, held, "##sandbox-prop");
                    const bool riggable = item_is_riggable_character(*item);
                    if (!riggable) {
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
                        k::VGap(10);
                        k::BeginRow(18, 6);
                        disclosure_row("Attachment", &sandbox.attach_open, attach_detail);
                        k::EndRow();
                        if (!held) {
                            give_to_character_row(d, scene, scene_count, held_poses.get(),
                                                  *item, selected_index, measuring);
                        }
                        if (sandbox.attach_open) {
                            k::VGap(10);
                            attachment_section(d, sandbox, scene, scene_count, held_poses.get(),
                                               *item, selected_index, measuring);
                        }
                    }
                    if (riggable) {
                        const auto rig_poses = editor_scene_rig_snapshot();
                        const rig::Pose* rig_pose =
                            rig_poses ? rig_poses->find(item->uid) : nullptr;
                        const bool posed_mode =
                            rig_pose && rig_pose->preset == rig::kPosed;
                        const char* state = posed_mode ? "Pose \xC2\xB7 Posed"
                                                       : "Pose \xC2\xB7 Bind";
                        const float open_width = std::ceil(k::TextWidth("Open Rig")) + 26;
                        const float rig_width = std::ceil(k::TextWidth("3-point rig")) + 26;
                        k::VGap(10);
                        k::BeginRow(30, 8);
                        k::Text(state, t::text_muted, k::Role::Body, 18,
                                std::ceil(k::TextWidth(state)));
                        k::Spring(rig_width + 8 + open_width);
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
                            open_rail_rig_drawer();
                        }
                        k::ItemTooltip("Pose this character in the left Rig drawer: bones, "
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
                if (item->uid) {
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
                    k::VGap(10);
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
                                d.send_pose(EditorAction::SceneStageConstraint, double(c->id), {double(kConstraintOpToggleMute), active ? 0.0 : 1.0});
                            }
                            k::ItemTooltip(c->muted
                                               ? "Enable this constraint (right-click to remove)."
                                               : "Mute this constraint (right-click to remove).");
                            if (!measuring) {
                                char ctx_id[40];
                                std::snprintf(ctx_id, sizeof(ctx_id), "##con-ctx-%u", c->id);
                                if (k::BeginPopupContextMenu(ctx_id)) {
                                    if (ImGui::MenuItem("Remove constraint")) {
                                        CameraPose p{};
                                        p[0] = double(kConstraintOpRemove);
                                        d.send(EditorAction::SceneStageConstraint, double(c->id),
                                               &p);
                                    }
                                    k::EndPopupMenu();
                                }
                            }
                            {
                                const float rm_w = 22.0f;
                                k::Spring(rm_w);
                                char rm_id[32];
                                std::snprintf(rm_id, sizeof(rm_id), "x##con-rm-%u", c->id);
                                if (k::Button(rm_id, rm_w, k::Btn::Danger) && !measuring) {
                                    d.send_pose(EditorAction::SceneStageConstraint, double(c->id), {double(kConstraintOpRemove)});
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
                                if (d.send_pose(EditorAction::SceneStageConstraint, double(c->id), {double(kConstraintOpSetInfluence), std::round(std::clamp(n.value / 100.0, 0.0, 1.0) * 10000.0) / 10000.0, c->key_count > 0 ? 1.0 : 0.0, 0.0}))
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
                                char key_id[40], tip[96];
                                std::snprintf(key_id, sizeof(key_id), "##con-key-%u", c->id);
                                std::snprintf(tip, sizeof(tip),
                                              keyed_here ? "Keyed at %.2f s - click to update weight"
                                              : animated ? "Animated - click to key weight at %.2f s"
                                                         : "Click to key weight at %.2f s",
                                              anim_t);
                                if (kara_tiny_icon_btn(
                                        key_id, 14, 18, false, measuring, tip,
                                        [&](ImDrawList* dl, ImVec2 cc, float sc_s, bool hov) {
                                            const float r = (hov ? 6.5f : 6.0f) - (keyed_here || animated ? 0.f : 1.f);
                                            char ops[64];
                                            std::snprintf(ops, sizeof(ops), "%c 0 %.1f %.1f 0 0 %.1f %.1f 0 ;",
                                                          (keyed_here || animated) ? 'f' : 'p', -r, r, r, -r);
                                            rail_icons::DrawGlyphOps(
                                                dl, cc, sc_s,
                                                t::U32(keyed_here ? t::Rgb(0xE8B44A)
                                                       : animated ? t::text_muted
                                                       : hov      ? t::text_muted
                                                                  : t::text_dim),
                                                ops, 1.2f);
                                        })) {
                                    d.send_pose(EditorAction::SceneStageConstraint, double(c->id),
                                                {double(kConstraintOpSetInfluence),
                                                 std::round(std::clamp(n.value / 100.0, 0.0, 1.0) * 10000.0) / 10000.0,
                                                 1.0, 1.0});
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
                                        open_bone_picker_popover(
                                            sandbox, SandboxUiState::BonePickerMode::ConstraintAnchor,
                                            target_uid, target_scene_idx, selected_index, con_anchor);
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
            }
        } else {
            {
                f::Greyed dim(!live, !visual_live);
                weather::Settings w;
                const bool published = weather_runtime::panel_settings(w);
                const bool on = published && w.enabled();
                static const char* const names[]{"Off",       "Light snow", "Blizzard",
                                                 "Rain storm", "Sandstorm",  "Dust haze",
                                                 "Ground fog", "Ash"};
                const int preset = int(w.preset);
                auto line = [&](const char* label, double value, float low, float high,
                                const char* fmt, EditorAction action,
                                f::SliderOpts opt = f::SliderOpts{}) {
                    auto& n = d.number(label, value);
                    float fv = float(n.value);
                    auto e = f::SliderLine(label, &fv, low, high, fmt, 74, 0, opt);
                    n.value = fv;
                    d.finish(n, e, action);
                };
                const bool tracks_here = w.hero_tracks && w.coating > 0.0f &&
                                         weather::takes_tracks(static_cast<weather::Preset>(preset));
                const double track_cover =
                    tracks_here ? weather_runtime::hero_track_coverage() : -1.0;
                constexpr float kWeatherTitleGap = 15;
                if (sec_enum == Sec::WeatherMain) {
                    if (draw_kara_section_header(
                            d, sec, section_idx, "Weather",
                            "Saved with the shot. Playback, scrubbing and export match exactly.",
                            nullptr, floating, measuring)) {
                        k::VGap(15);
                        const bool show_cond =
                            floating || sec.dock[section_idx].tab != kRailTabWeather ||
                            d.weather_tab == 0;
                        if (show_cond) {
                            {
                                f::Greyed none(!published);
                                int p_idx = std::clamp(preset, 0, 7);
                                k::BeginRow(34, 10);
                                k::Label("Preset", 64);
                                const int pres = k::JoinedStepper("##wx-preset", &p_idx, names, 8,
                                                                  0, !published, (ImTextureID)0,
                                                                  !published, !published);
                                if (pres == 1 && p_idx != preset)
                                    d.send(EditorAction::SetWeatherPreset, p_idx);
                                else if (pres == -1)
                                    d.send(EditorAction::SetWeatherPreset, (preset + 7) % 8);
                                else if (pres == 2)
                                    d.send(EditorAction::SetWeatherPreset, (preset + 1) % 8);
                                k::EndRow();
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
                                k::ItemTooltip("Weather detail for live preview and video exports. "
                                               "High adds finer sand, reflections and puddle ripples.");
                                k::EndRow();
                                k::VGap(15);
                                line("Intensity###weather-intensity", w.intensity,
                                     weather::kIntensityMin, weather::kIntensityMax, "%.2f",
                                     EditorAction::SetWeatherIntensity, f::Resets(1, f::Map::Log));
                                k::VGap(10);
                                line("Build-up###weather-build-up", w.build_up,
                                     weather::kBuildUpMin, weather::kBuildUpMax, "%.0f s",
                                     EditorAction::SetWeatherBuildUp, f::Resets(0, f::Map::Log1p));
                                k::ItemTooltip("Seconds from the shot start for snow, sand or "
                                               "wetness to settle. 0 starts settled.");
                            }
                        }
                    }
                } else if (sec_enum == Sec::WeatherParticles) {
                    if (draw_kara_section_header(d, sec, section_idx, "Particles",
                                                 "Follows the rendered camera and game time.",
                                                 nullptr, floating, measuring)) {
                        draw_ambient_particles_body();
                    }
                } else if (sec_enum == Sec::WeatherWind) {
                    if (draw_kara_section_header(d, sec, section_idx, "Wind",
                                                 "Moves haze, flakes and drifts around the map.",
                                                 nullptr, floating, measuring)) {
                    k::VGap(kWeatherTitleGap);
                    f::Greyed off(!on);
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
                            const ImVec2 ac(rr.track.Max.x + 17.0f * sc,
                                            (rr.track.Min.y + rr.track.Max.y) * 0.5f);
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
                    k::BeginRow(18, 6);
                    check("Hero wakes", w.hero_wakes, EditorAction::SetWeatherHeroWakes);
                    k::InfoIcon("Heroes part the wind, haze and flakes around them.");
                    k::EndRow();
                    }
                } else if (sec_enum == Sec::WeatherPrecip) {
                    if (draw_kara_section_header(d, sec, section_idx, "Precipitation",
                                                 "Snow, rain, sand and ash flakes.", nullptr,
                                                 floating, measuring)) {
                    k::VGap(kWeatherTitleGap);
                    f::Greyed off(!on);
                    line("Size###flake-size", w.flake_size, weather::kFlakeSizeMin,
                         weather::kFlakeSizeMax, "%.2fx", EditorAction::SetFlakeSize,
                         f::Resets(1, f::Map::Log));
                    k::VGap(10);
                    line("Density###flake-density", w.density, weather::kDensityMin,
                         weather::kDensityMax, "%.2fx", EditorAction::SetPrecipitationDensity,
                         f::Resets(1, f::Map::Log));
                    }
                } else if (sec_enum == Sec::WeatherGround) {
                    if (draw_kara_section_header(
                            d, sec, section_idx, "Ground and haze",
                            "Coating settles where open sky is above; haze rises to the ceiling.",
                            nullptr, floating, measuring)) {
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
                        k::VGap(6);
                        k::Notice("Tracks here appear once the replay is read or played.",
                                  t::text_muted);
                    }
                    k::VGap(10);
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
                             weather::kHeightCeilingMin, weather::kHeightCeilingMax, "%.0f u",
                             EditorAction::SetWeatherHeightCeiling, f::Opts(f::Map::Log));
                        k::VGap(10);
                        check("Include in Effects layer", w.include_in_effects,
                              EditorAction::SetWeatherIncludeEffects);
                        k::ItemTooltip(
                            "Weather is always in Color and World, never in Players or Depth.");
                    }
                    }
                } else if (sec_enum == Sec::WeatherFog || sec_enum == Sec::WeatherSky) {
                    atmosphere::Settings atmo;
                    const bool atmo_published = weather_runtime::panel_atmosphere(atmo);
                    const double now_atmo = ImGui::GetTime();
                    auto atmo_color_row = [&](const char* lbl, const float src[3], double edit[3],
                                              bool& dirty, double& hold_until, double& commit_at,
                                              EditorAction color_act, const char* sw_id,
                                              const char* pop_id, const char* hsv_id,
                                              const char* sw_tip, const char* rst_lbl,
                                              const char* rst_id, bool rst_dis, int rst_arg,
                                              const char* rst_tip) {
                        if (!dirty && now_atmo >= hold_until)
                            for (int c = 0; c < 3; ++c)
                                edit[c] = src[c];
                        k::BeginRow(34, 10);
                        k::Label(lbl, 64);
                        ColorSwatchOpts o{sw_id, pop_id, hsv_id, sw_tip};
                        o.check_disabled = true;
                        o.inset_border = false;
                        kara_color_swatch_popup(
                            edit, dirty, commit_at, now_atmo, measuring, o,
                            [&](const double col[3]) {
                                if (d.send_pose(color_act, 0,
                                                {std::clamp(col[0], 0.0, 1.0),
                                                 std::clamp(col[1], 0.0, 1.0),
                                                 std::clamp(col[2], 0.0, 1.0), 1.0}))
                                    hold_until = now_atmo + 1;
                            },
                            [] {});
                        const float rst_w = std::ceil(k::TextWidth(rst_lbl) + 16.0f);
                        k::Spring(rst_w);
                        if (k::Button(rst_id, rst_w, k::Btn::Quiet, rst_dis)) {
                            hold_until = -1;
                            dirty = false;
                            d.send(EditorAction::ResetAtmosphere, rst_arg);
                        }
                        k::ItemTooltip(rst_tip);
                        k::EndRow();
                    };
                    if (sec_enum == Sec::WeatherFog) {
                        if (draw_kara_section_header(d, sec, section_idx, "Fog",
                                                     "Fog overlay; works with or without weather.",
                                                     nullptr, floating, measuring)) {
                        k::VGap(15);
                        f::Greyed none(!atmo_published);
                        const bool fog_default =
                            !atmo.fog_on() && !atmo.fog_clear_indoors &&
                            atmo.fog_start == atmosphere::kFogStartDefault &&
                            atmo.fog_end == atmosphere::kFogEndDefault &&
                            atmo.fog_color[0] == atmosphere::kFogColorDefault[0] &&
                            atmo.fog_color[1] == atmosphere::kFogColorDefault[1] &&
                            atmo.fog_color[2] == atmosphere::kFogColorDefault[2];
                        atmo_color_row("Color", atmo.fog_color, d.fog_edit, d.fog_dirty,
                                       d.fog_hold_until, d.fog_commit_at, EditorAction::SetFogColor,
                                       "##fog-color-swatch", "##fog-color-popup", "##fog-hsv",
                                       "Pick the fog colour", "Reset", "Reset##fog-reset",
                                       fog_default, 0,
                                       "Turns the fog layer off and restores its colour and reach.");
                        k::VGap(15);
                        line("Opacity###fog-opacity", atmo.fog_alpha * 100.0, 0, 100, "%.0f%%",
                             EditorAction::SetFogOpacity, f::Resets(0));
                        k::VGap(10);
                        {
                            f::Greyed fog_off(!atmo.fog_on());
                            line("Start###fog-start", atmo.fog_start, atmosphere::kFogStartMin,
                                 atmosphere::kFogStartMax, "%.0f u", EditorAction::SetFogStart,
                                 f::Resets(atmosphere::kFogStartDefault, f::Map::Log1p));
                            k::VGap(10);
                            line("End###fog-end", atmo.fog_end, atmosphere::kFogEndMin,
                                 atmosphere::kFogEndMax, "%.0f u", EditorAction::SetFogEnd,
                                 f::Resets(atmosphere::kFogEndDefault, f::Map::Log));
                        }
                        k::VGap(10);
                        check("Clear indoors", atmo.fog_clear_indoors,
                              EditorAction::SetFogClearIndoors);
                        }
                    } else { // Sec::WeatherSky
                        if (draw_kara_section_header(d, sec, section_idx, "Sky",
                                                     "Swapped far sky; works with or without weather.",
                                                     nullptr, floating, measuring)) {
                        k::VGap(15);
                        f::Greyed none(!atmo_published);
                        const unsigned sky_choice =
                            atmosphere::choice_of(atmo.sky_kind, atmo.sky_index);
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
                            atmo_color_row("Tint", atmo.sky_tint, d.sky_tint_edit, d.sky_tint_dirty,
                                           d.sky_tint_hold_until, d.sky_tint_commit_at,
                                           EditorAction::SetSkyTint, "##sky-tint-swatch",
                                           "##sky-tint-popup", "##sky-tint-hsv",
                                           "Tint the swapped sky (white is neutral).", "Reset sky",
                                           "Reset sky##sky-reset", false, 1,
                                           "Back to the map's own sky.");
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
                            const float align_w = std::ceil(k::TextWidth("Align to sun") + 20.0f);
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
                        }
                    }
                } else if (sec_enum == Sec::WeatherLens) {
                    lens_rain::Controls lens;
                    const bool lens_published = lens_rain_runtime::panel_settings(lens);
                    if (draw_kara_section_header(d, sec, section_idx, "Lens",
                                                 "Raindrops and runoff across the camera lens.",
                                                 nullptr, floating, measuring)) {
                        k::VGap(kWeatherTitleGap);
                        f::Greyed off(!lens_published);
                        check("Rain on the lens", lens.enabled, EditorAction::SetLensRain);
                        k::ItemTooltip("Drops land, run down and leave trails. Under a roof no new drops "
                                       "land. Drawn on Color and World only.");
                        k::VGap(10);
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
                        k::VGap(10);
                        k::Disclosure("Runoff and glass", &d.lens_detail);
                        if (d.lens_detail) {
                            const struct {
                                const char* lbl;
                                float val;
                                int r_idx;
                                EditorAction act;
                                float rst;
                            } kRunoff[4]{
                                {"Slide###lens-slide", lens.look.slide, 2, EditorAction::SetLensSlide, 1.f},
                                {"Trails###lens-trails", lens.look.trails, 3, EditorAction::SetLensTrails, .35f},
                                {"Refraction###lens-refraction", lens.look.refraction, 4, EditorAction::SetLensRefraction, .75f},
                                {"Softness###lens-softness", lens.look.softness, 5, EditorAction::SetLensSoftness, .5f},
                            };
                            for (const auto& sp : kRunoff) {
                                k::VGap(10);
                                line(sp.lbl, sp.val, lens_rain::kRanges[sp.r_idx].low,
                                     lens_rain::kRanges[sp.r_idx].high, "%.2f", sp.act,
                                     f::Resets(sp.rst));
                            }
                        }
                    }
                }
            }
        }
    }
}

void OverlayPanel::draw_campaths_tab(const EditorSnapshot& s, bool measuring) {
    auto& d = *rail_design_;
    const auto rec = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(rec.state);
    const bool sustained_busy =
        s.busy && (d.busy_since <= 0.0 || (ImGui::GetTime() - d.busy_since) >= 0.20);
    const bool live = s.ready && !s.busy;
    const bool visual_live = s.ready && !sustained_busy;
    EditorCameraList list{};
    const bool list_ok = editor_camera_list(list) && list.total == s.camera_count;
    auto button = [&](const char* label, EditorAction action, float width = 0, double value = 0,
                      bool off = false, k::Btn kind = k::Btn::Secondary) {
        if (k::Button(label, width, kind, off))
            d.send(action, value);
    };
    {
        const bool can = live && s.paused && !s.playing && !s.attach_preview &&
                         !s.bone_picker && !locked && list_ok;
        auto request = [&](EditorAction action, double value, double arg = 0) {
            return d.send_pose(action, value, {list.revision, arg});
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
            k::VGap(15);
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

            const unsigned first = list.first + begin;
            char range[48];
            if (list_ok && list.total)
                std::snprintf(range, sizeof(range), "%u-%u of %u", first + 1, list.first + end,
                              list.total);
            else
                std::snprintf(range, sizeof(range), "0 cameras");
            const bool prev_off = !can || !first || camera_pending_first_ != ~0u;
            const bool next_off = !can || first + rows >= list.total || camera_pending_first_ != ~0u;
            const float clear_w = std::ceil(k::TextWidth("Clear all") + 28.0f);
            const float undo_w = 22.0f;
            k::BeginRow(34, 6);
            const int pres = k::JoinedTextStepper("##cp-pager", range, 148.0f,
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
            if (kara_icon_btn("Clear all", "Clear all##cp-clear", 1, clear_w, k::Btn::Quiet,
                              !can || !list.total)) {
                d.clear = true;
                d.confirm_revision = list.revision;
            }
            {
                char clr_key[32]{}, clr_tip[112]{};
                action_key_label(EditorAction::ClearCameraPath, clr_key, sizeof(clr_key));
                if (clr_key[0])
                    std::snprintf(clr_tip, sizeof(clr_tip), "Clear all cameras \xC2\xB7 %s", clr_key);
                else
                    std::snprintf(clr_tip, sizeof(clr_tip), "Clear all cameras");
                k::ItemTooltip(clr_tip);
            }
            const float scale = k::Scale();
            auto* dl = ImGui::GetWindowDrawList();
            auto icon_act = [&](const char* cid, bool is_redo, bool disabled, const char* tip) {
                return kara_tiny_icon_btn(
                    cid, undo_w, 24.0f, disabled, measuring, tip,
                    [=](ImDrawList* idl, ImVec2 cc, float sc, bool hov) {
                        const ImU32 col = t::U32(disabled ? t::icon_disabled
                                                          : (hov ? t::text_primary : t::text_muted));
                        rail_icons::DrawGlyphOps(
                            idl, cc, sc, col,
                            is_redo ? "P 4.5 -1.5 -2.5 -1.5 -4.5 1 -2.5 3.5 2 3.5 ; P 1.5 -4.2 4.5 -1.5 1.5 1.2 ;"
                                    : "P -4.5 -1.5 2.5 -1.5 4.5 1 2.5 3.5 -2 3.5 ; P -1.5 -4.2 -4.5 -1.5 -1.5 1.2 ;",
                            1.4f);
                    });
            };
            if (icon_act("##cp-undo", false, !can || !(list.flags & 1), "Undo"))
                request(EditorAction::UndoShot, 0);
            if (icon_act("##cp-redo", true, !can || !(list.flags & 2), "Redo"))
                request(EditorAction::RedoShot, 0);
            k::EndRow();
            k::VGap(20);

            constexpr float xs[]{10, 107, 189, 268};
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
                const ImRect eb = k::Place(0, 118.0f);
                const char* t1 = "No cameras yet";
                const char* t2 = "In the Camera drawer, press Capture camera here.";
                const float w1 = k::TextWidth(t1, k::Role::BodyMedium) * scale;
                const float w2 = k::TextWidth(t2, k::Role::Body) * scale;
                const float cy = (eb.Min.y + eb.Max.y) * 0.5f;
                k::PaintText(dl, k::Role::BodyMedium, t1,
                             ImVec2((eb.Min.x + eb.Max.x - w1) * 0.5f, cy - 18.0f * scale), 18,
                             t::U32(t::text_muted));
                k::PaintText(dl, k::Role::Body, t2,
                             ImVec2((eb.Min.x + eb.Max.x - w2) * 0.5f, cy + 2.0f * scale), 18,
                             t::U32(t::text_dim));
            } else {
                auto head = k::Place(0, 29);
                const char* labels[]{"Camera", "Arrive / s", "Aspect", "Bank"};
                for (int i = 0; i < 4; ++i)
                    cell(head, i, labels[i], k::Role::Body, t::text_dim);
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
                            d.send_pose(EditorAction::SetCameraTime, index, {lite_arrive_edit_revisions_[i], value, 1});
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
                k::VGap(10);
                {
                    const float tb_y0 = k::CursorY();
                    k::At(0, tb_y0);
                    const ImRect tb_bg = k::Place(0, 78.0f);
                    dl->AddRectFilled(tb_bg.Min, tb_bg.Max, t::U32(t::bg_field), 6.0f * scale);
                    dl->AddRect(tb_bg.Min, tb_bg.Max, t::U32(t::border_default), 6.0f * scale, 0,
                                std::max(1.0f, 1.0f * scale));
                    const float div_y = tb_bg.Min.y + 38.0f * scale;
                    dl->AddLine(ImVec2(tb_bg.Min.x + 8.0f * scale, div_y),
                                ImVec2(tb_bg.Max.x - 8.0f * scale, div_y),
                                t::U32(t::border_soft), std::max(1.0f, 1.0f * scale));
                    const bool has_sel = s.selected_camera < list.total;
                    char sel_name[32];
                    if (has_sel)
                        std::snprintf(sel_name, sizeof(sel_name), "Camera %02u",
                                      s.selected_camera + 1);
                    else
                        std::snprintf(sel_name, sizeof(sel_name), "No selection");
                    k::BeginRow(38, 4);
                    k::HGap(12);
                    const float seek_w = std::ceil(k::TextWidth("Seek") + 28.0f);
                    const float del_w = std::ceil(k::TextWidth("Delete") + 28.0f);
                    k::Text(sel_name, t::text_dim, k::Role::Body, 18);
                    k::Spring(seek_w + del_w + 12.0f);
                    if (kara_icon_btn("Seek", "Seek##cp-seek", 2, seek_w, k::Btn::Quiet,
                                      !can || !has_sel, 28.0f))
                        request(EditorAction::SeekCamera, s.selected_camera);
                    if (kara_icon_btn("Delete", "Delete##cp-del", 1, del_w, k::Btn::Danger,
                                      !can || !has_sel, 28.0f))
                        request(EditorAction::DeleteCamera, s.selected_camera);
                    k::HGap(4);
                    k::EndRow();
                    const float box_w = tb_bg.GetWidth() / scale;
                    const float act_w = std::floor((box_w - 16.0f - 6.0f) * 0.5f);
                    const bool rep_off = !s.camera_count || s.playing || locked || !has_sel;
                    k::BeginRow(40, 6);
                    k::HGap(8);
                    if (kara_icon_btn("Replace", "Replace##cp-replace", 3, act_w,
                                      k::Btn::Secondary, rep_off, 28.0f))
                        d.send(EditorAction::Replace);
                    k::ItemTooltip(
                        "Replace selected camera's view while keeping its current time.");
                    if (kara_icon_btn("Move here", "Move here##cp-replace-time", 4, act_w,
                                      k::Btn::Secondary, rep_off, 28.0f))
                        d.send(EditorAction::ReplaceTime);
                    k::ItemTooltip(
                        "Replace selected camera's view AND move it to the current timeline time.");
                    k::HGap(8);
                    k::EndRow();
                }
            }
            k::VGap(20);
            button("Save path", EditorAction::SaveShot, 0, 0, !can, k::Btn::Primary);
            k::ItemTooltip("Saves your camera path together with the full scene and environment "
                           "(placed props, characters, lights, rig poses, Anim timeline, weather, "
                           "map edits, and looks) to a .dolly.json file (Ctrl+S).");
        }
    }
}
}
