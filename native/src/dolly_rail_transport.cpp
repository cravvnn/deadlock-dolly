#include "dolly_attach.hpp"
#include "dolly_cinema.hpp"
#include "dolly_optical_dof_wire.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_post_fx_runtime.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_icons.h"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
#include "dolly_visualization_runtime.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
namespace dolly {
namespace {
void kara_ruler_step(double pps, bool replay_mode, double& major_sec, double& minor_sec) {
    static constexpr double kSteps[][2]{{0.25, 0.05}, {0.5, 0.1},  {1.0, 0.25},  {2.0, 0.5},
                                        {5.0, 1.0},   {10.0, 2.0}, {15.0, 5.0},  {30.0, 10.0},
                                        {60.0, 15.0}, {120.0, 30.0}, {300.0, 60.0}, {600.0, 120.0}};
    const double min_px = replay_mode ? 130.0 : 90.0;
    for (const auto& st : kSteps) {
        if (st[0] * pps >= min_px) {
            major_sec = st[0];
            minor_sec = st[1];
            return;
        }
    }
    major_sec = 600.0;
    minor_sec = 120.0;
}

void fit_text_ellipsis(const char* src, float max_w, rail_fonts::Role role, char* out,
                       std::size_t cap) {
    if (!cap)
        return;
    out[0] = '\0';
    if (!src || !*src || max_w <= 4.f)
        return;
    const std::string fitted = rail_kit::FitText(src, max_w, role, "...");
    std::snprintf(out, cap, "%s", fitted.c_str());
}

const char* format_key_tip(char* buf, std::size_t n, const char* base, const char* key) {
    if (key && key[0])
        std::snprintf(buf, n, "%s \xC2\xB7 %s", base, key);
    else
        std::snprintf(buf, n, "%s", base);
    return buf;
}

template <class OnStep, class OnTip>
void draw_bar_stepper_arrows(ImDrawList* dl, ImVec2 origin, float x0, float y0, float s,
                             const char* prev_id, const char* next_id, bool disabled,
                             OnStep&& on_step, OnTip&& on_tip) {
    namespace t = rail_theme;
    for (int dir = -1; dir <= 1; dir += 2) {
        const float ax = x0 + (dir < 0 ? 0.f : 28.f);
        const ImVec2 a0(origin.x + ax * s, origin.y + y0 * s);
        const ImVec2 a1(origin.x + (ax + 28.f) * s, origin.y + (y0 + 28.f) * s);
        ImGui::SetCursorScreenPos(a0);
        const bool clk = ImGui::InvisibleButton(dir < 0 ? prev_id : next_id, ImVec2(28.f * s, 28.f * s));
        const bool hov = ImGui::IsItemHovered();
        if (hov && !disabled)
            dl->AddRectFilled(a0, a1, t::U32(28, 28, 31, 255), 4.f * s);
        rail_icons::DrawTransportGlyph(dl, ImVec2((a0.x + a1.x) * 0.5f, (a0.y + a1.y) * 0.5f), s,
                                       dir < 0 ? 1 : 4,
                                       t::U32(disabled ? t::text_dim : hov ? t::text_primary : t::text_muted));
        if (hov)
            on_tip(dir);
        if (clk && !disabled)
            on_step(dir);
    }
}

void draw_bar_context_menu(const char* popup_id, RailDesignState& d, ImVec2& bar_offset,
                           bool is_tab) {
    if (!rail_kit::BeginPopupMenu(popup_id))
        return;
    if (ImGui::MenuItem("Customise bar...")) {
        if (is_tab)
            d.bar_collapsed = false;
        d.customise_open = true;
        d.shortcuts_open = false;
    }
    if (ImGui::MenuItem("Shortcuts and anatomy")) {
        if (is_tab)
            d.bar_collapsed = false;
        d.shortcuts_open = true;
        d.customise_open = false;
    }
    ImGui::Separator();
    if (ImGui::MenuItem(is_tab && d.bar_collapsed ? "Show timeline" : "Hide timeline")) {
        d.bar_collapsed = is_tab ? !d.bar_collapsed : true;
        if (d.bar_collapsed)
            d.customise_open = d.shortcuts_open = false;
    }
    if (ImGui::MenuItem("Reset bar position", nullptr, false,
                        bar_offset.x != 0.f || bar_offset.y != 0.f)) {
        bar_offset = ImVec2();
        d.bar_drag_raw_offset = ImVec2();
    }
    rail_kit::EndPopupMenu();
}

void finish_floating_panel_drag(ImVec2& offset, ImVec2& raw_offset, bool& drag_active, float s) {
    const auto& io = ImGui::GetIO();
    const bool bg = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
    if (bg && ImGui::IsMouseDragging(0)) {
        if (!drag_active) {
            drag_active = true;
            raw_offset = offset;
        }
        raw_offset.x += io.MouseDelta.x;
        raw_offset.y += io.MouseDelta.y;
        offset = ImVec2(std::abs(raw_offset.x) < 18.f * s ? 0.f : raw_offset.x, raw_offset.y);
    } else {
        drag_active = false;
    }
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseDoubleClicked(0))
        offset = raw_offset = ImVec2();
}

void format_replay_mmss(double seconds, char* out, std::size_t cap) {
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    const long long total = static_cast<long long>(std::floor(seconds + 0.5));
    const long long hours = total / 3600;
    const long long mins = (total % 3600) / 60;
    const long long secs = total % 60;
    if (hours > 0)
        std::snprintf(out, cap, "%lld:%02lld:%02lld", hours, mins, secs);
    else
        std::snprintf(out, cap, "%02lld:%02lld", mins, secs);
}

// Kara Replay Bar v5 customisable parts live in dolly_rail_design.hpp (RailBarPart).
constexpr std::uint64_t kMinimalBarMask =
    (std::uint64_t(1) << kPartSearch) | (std::uint64_t(1) << kPartCollab) |
    (std::uint64_t(1) << kPartOutliner) | (std::uint64_t(1) << kPartAnimAdd) |
    (std::uint64_t(1) << kPartLift) | (std::uint64_t(1) << kPartSpeed) |
    (std::uint64_t(1) << kPartCurveNorm) | (std::uint64_t(1) << kPartCurveFit) |
    (std::uint64_t(1) << kPartAnimBlend) | (std::uint64_t(1) << kPartAnimOverlays) |
    (std::uint64_t(1) << kPartResume) | (std::uint64_t(1) << kPartMarks) |
    (std::uint64_t(1) << kPartKills) | (std::uint64_t(1) << kPartFights) |
    (std::uint64_t(1) << kPartSide) | (std::uint64_t(1) << kPartFov) |
    (std::uint64_t(1) << kPartPlayer) | (std::uint64_t(1) << kPartSeek) |
    (std::uint64_t(1) << kPartCurveEase) | (std::uint64_t(1) << kPartCurveUndo) |
    (std::uint64_t(1) << kPartPauseAfter) | (std::uint64_t(1) << kPartVNav) |
    (std::uint64_t(1) << kPartVBall);

inline bool part_visible(std::uint64_t mask, int part) {
    return part >= 0 && rail_part_visible(mask, unsigned(part));
}

float replay_bar_card_height(const RailDesignState* d) {
    const std::uint64_t mask = d ? d->bar_hidden_mask : 0u;
    const float lane_h = d ? std::clamp(d->bar_lane_h, 24.f, 64.f) : 32.f;
    float h = 10.f + 34.f + 10.f;
    if (part_visible(mask, kPartMarks))
        h += 18.f;
    h += 20.f;
    if (part_visible(mask, kPartCams))
        h += lane_h;
    {
        ::optical_dof::KeyframeTrack odof_k{};
        if (post_fx_runtime::panel_optical_dof_keyframes(odof_k) && odof_k.count > 0)
            h += 24.f;
    }
    if (part_visible(mask, kPartKills))
        h += lane_h;
    if (part_visible(mask, kPartPreview))
        h += 12.f + 20.f;
    h += 12.f + 34.f + 14.f;
    return h;
}

float curves_bar_card_height(const RailDesignState* d) {
    const std::uint64_t mask = d ? d->bar_hidden_mask : 0u;
    const float lane_h = d ? std::clamp(d->bar_lane_h, 24.f, 64.f) : 32.f;
    float h = 59.f + 20.f;
    if (part_visible(mask, kPartCams))
        h += lane_h;
    h += std::max(144.f, lane_h * 4.5f);
    if (part_visible(mask, kPartPreview))
        h += 20.f + 20.f;
    h += 16.f + 34.f + 14.f;
    return h;
}

void draw_mini_cam_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    rail_icons::DrawMiniCam(dl, c, s, col, 13.f);
}

void draw_transport_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    rail_icons::DrawTransportGlyph(dl, c, s, kind, col);
}

void draw_kara_eye(ImDrawList* dl, ImVec2 c, float s, bool open, ImU32 col) {
    rail_icons::DrawGlyphOps(
        dl, c, s, col,
        open ? "A 0 0 6.2 3.4 -3.14159 0 A 0 0 6.2 3.4 0 3.14159 C 0 0 1.9"
             : "A 0 -0.6 6.2 2.6 0 3.14159 L -3.6 1.4 -4.8 3.2 L 0 2 0 4.1 L 3.6 1.4 4.8 3.2",
        1.25f);
}

void draw_kara_kbd(ImDrawList* dl, ImVec2 pos, float s, const char* key, float& out_w) {
    const float tw = rail_kit::TextWidth(key, rail_kit::Role::Small);
    const float w = std::max(20.f, std::ceil(tw) + 12.f);
    const ImVec2 b(pos.x + w * s, pos.y + 20.f * s);
    dl->AddRectFilled(pos, b, rail_theme::U32(rail_theme::bg_field_soft), 4.f * s);
    dl->AddRect(pos, b, rail_theme::U32(52, 52, 58, 255), 4.f * s, 0, s);
    rail_kit::PaintText(dl, rail_kit::Role::Small, key,
                        ImVec2(pos.x + (w - tw) * 0.5f * s, pos.y + 3.f * s), 14.f,
                        rail_theme::U32(rail_theme::text_hover));
    out_w = w;
}

void draw_kara_close_x(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    rail_icons::DrawGlyphOps(dl, c, s, col, "L -4.2 -4.2 4.2 4.2 L 4.2 -4.2 -4.2 4.2", 1.35f);
}

void draw_kara_reset_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    rail_icons::DrawGlyphOps(
        dl, c, s, col,
        "A 0 0 4.6 4.6 -2.85 -0.30 A 0 0 4.6 4.6 0.28 2.83 "
        "L -4.4 -3.9 -4.4 -1.3 L -1.8 -1.3 -4.4 -1.3 L 4.4 3.9 4.4 1.3 L 1.8 1.3 4.4 1.3",
        1.2f);
}

void draw_kara_bookmark_flag(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    rail_icons::DrawGlyphOps(dl, c, s, col, "f -4.5 -5.5 4.5 -5.5 4.5 1.5 0 5.5 -4.5 1.5 ;");
}

void draw_kara_range_band(ImDrawList* dl, ImVec2 c, float s, bool on) {
    const ImU32 fill = on ? rail_theme::U32(47, 92, 183, 155) : rail_theme::U32(95, 95, 102, 70);
    const ImU32 rim = on ? rail_theme::U32(rail_theme::pin_kill) : rail_theme::U32(92, 92, 98, 200);
    rail_icons::DrawGlyphOps(dl, c, s, fill, "r -12 -6 12 6 1");
    rail_icons::DrawGlyphOps(dl, c, s, rim, "r -12 -6 -10 6 0 r 10 -6 12 6 0");
}

void draw_kara_slider_pic(ImDrawList* dl, ImVec2 c, float s, bool on) {
    rail_icons::DrawGlyphOps(
        dl, c, s, on ? rail_theme::U32(74, 74, 80, 255) : rail_theme::U32(62, 62, 68, 170),
        "R -14 -5 14 5 5", 1.f);
    rail_icons::DrawGlyphOps(
        dl, c, s, on ? rail_theme::U32(23, 23, 26, 255) : rail_theme::U32(23, 23, 26, 110),
        "r -8 -5 5 5 5", 1.f);
    rail_icons::DrawGlyphOps(
        dl, c, s, on ? rail_theme::U32(rail_theme::pin_kill) : rail_theme::U32(92, 92, 98, 200),
        "R -8 -5 5 5 5", 1.f);
}

void draw_kara_vbar_pic(ImDrawList* dl, ImVec2 c, float s, bool on) {
    const ImU32 bar = on ? rail_theme::U32(52, 52, 58, 255) : rail_theme::U32(52, 52, 58, 140);
    const ImU32 rim = on ? rail_theme::U32(rail_theme::pin_kill) : rail_theme::U32(92, 92, 98, 200);
    const ImU32 fill = on ? rail_theme::U32(23, 23, 26, 255) : rail_theme::U32(23, 23, 26, 110);
    rail_icons::DrawGlyphOps(dl, c, s, bar, "r -2.5 -8 2.5 8 2.5");
    rail_icons::DrawGlyphOps(dl, c, s, fill, "c 0 -5.5 3.3 c 0 5.5 3.3");
    rail_icons::DrawGlyphOps(dl, c, s, rim, "C 0 -5.5 3.3 C 0 5.5 3.3", 1.f);
}

void draw_kara_cam_tag_pic(ImDrawList* dl, ImVec2 c, float s, const char* num, bool on) {
    rail_icons::DrawGlyphOps(
        dl, c, s, on ? rail_theme::U32(23, 23, 26, 255) : rail_theme::U32(23, 23, 26, 100),
        "r -8 -8 8 8 3");
    rail_icons::DrawGlyphOps(
        dl, c, s, on ? rail_theme::U32(93, 93, 93, 255) : rail_theme::U32(72, 72, 78, 170),
        "R -8 -8 8 8 3", 1.f);
    const float tw = rail_kit::TextWidth(num, rail_kit::Role::Small);
    rail_kit::PaintText(dl, rail_kit::Role::Small, num,
                        ImVec2(c.x - tw * 0.5f * s, c.y - 6.5f * s), 13.f,
                        on ? rail_theme::U32(rail_theme::text_muted)
                           : rail_theme::U32(92, 92, 98, 200));
}

constexpr rail_icons::Rail kara_customise_drawer_icon(unsigned tab, bool stage_layout) noexcept {
    constexpr rail_icons::Rail kMap[16]{
        rail_icons::Rail::Camera,   rail_icons::Rail::Follow,   rail_icons::Rail::Bone,
        rail_icons::Rail::Look,     rail_icons::Rail::Export,   rail_icons::Rail::Campaths,
        rail_icons::Rail::Scene,    rail_icons::Rail::Rig,      rail_icons::Rail::Fx,
        rail_icons::Rail::Settings, rail_icons::Rail::Library,  rail_icons::Rail::Weather,
        rail_icons::Rail::Stage,    rail_icons::Rail::Camera,   rail_icons::Rail::Viewport,
        rail_icons::Rail::Map,
    };
    if (tab == OverlayPanel::kRailTabScene && stage_layout)
        return rail_icons::Rail::SceneCube;
    return tab < 16 ? kMap[tab] : rail_icons::Rail::Camera;
}

void draw_kara_customise_pic(ImDrawList* dl, ImVec2 c, float s, int part, bool on,
                             const char* speed_lbl, const char* time_lbl,
                             bool stage_layout = false, ImTextureID hero_tex = (ImTextureID)0) {
    const ImU32 ic = on ? rail_theme::U32(rail_theme::text_hover) : rail_theme::U32(92, 92, 98, 210);
    auto text_pic = [&](const char* txt) {
        const float tw = rail_kit::TextWidth(txt, rail_kit::Role::Small);
        rail_kit::PaintText(dl, rail_kit::Role::Small, txt,
                            ImVec2(c.x - tw * 0.5f * s, c.y - 6.5f * s), 13.f, ic);
    };
    switch (part) {
    case kPartSearch:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "C -1.2 -1.2 4 w 1.35 L 1.8 1.8 5.2 5.2");
        break;
    case kPartCollab:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "C -1.8 -2.6 2.1 A -1.8 5.2 4.2 3.4 -3.14159 0 "
                                 "C 3 -2.1 1.8 A 2.8 5.2 3.6 3.1 -1.55 0");
        break;
    case kPartOutliner:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "L -6 -4.4 6 -4.4 P -4.6 -3 -4.6 4.4 -2.8 4.4 ; "
                                 "L -4.6 0 -2.8 0 L -1.9 0 5.55 0 L -1.9 4.4 6 4.4");
        break;
    case kPartVTools:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "R -1.5 -1.5 1.5 1.5 0 P -2 -3.6 0 -5.6 2 -3.6 ; "
                                 "P -2 3.6 0 5.6 2 3.6 ; P -3.6 -2 -5.6 0 -3.6 2 ; "
                                 "P 3.6 -2 5.6 0 3.6 2 ;");
        break;
    case kPartVNav:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "C -0.8 -0.8 4.7 w 1.35 L 2.6 2.6 5.5 5.5 "
                                 "w 1.25 L -0.8 -3 -0.8 1.4 L -3 -0.8 1.4 -0.8");
        break;
    case kPartVBall:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "A 0 1.4 7.2 2.8 0 6.283185 L 0 1.4 0 -6");
        break;
    case kPartMarks:
        draw_kara_bookmark_flag(dl, c, s, on ? rail_theme::U32(245, 166, 76, 255) : ic);
        break;
    case kPartCams: draw_kara_cam_tag_pic(dl, c, s, "1", on); break;
    case kPartKills: {
        const ImU32 kcol = on ? rail_theme::U32(rail_theme::pin_kill) : ic;
        const ImU32 dcol = on ? rail_theme::U32(rail_theme::pin_death) : ic;
        rail_icons::DrawGlyphOps(dl, c, s, kcol, "w 1.5 L -4.5 -6.5 -4.5 7.5 c -4.5 -5.5 2.3");
        rail_icons::DrawGlyphOps(dl, c, s, dcol, "w 1.5 L 4.5 -7.5 4.5 6.5 c 4.5 5.5 2.3");
        break;
    }
    case kPartPreview: draw_kara_slider_pic(dl, c, s, on); break;
    case kPartFights: {
        const ImU32 bg = on ? rail_theme::U32(245, 166, 76, 92) : rail_theme::U32(100, 100, 108, 55);
        const ImU32 kcol = on ? rail_theme::U32(rail_theme::pin_kill) : ic;
        const ImU32 dcol = on ? rail_theme::U32(rail_theme::pin_death) : ic;
        rail_icons::DrawGlyphOps(dl, c, s, bg, "r -11 -7 11 7 2");
        rail_icons::DrawGlyphOps(dl, c, s, kcol, "w 1 L -5.5 -4 -5.5 4 L -0.5 -4 -0.5 4");
        rail_icons::DrawGlyphOps(dl, c, s, dcol, "w 1 L 4.5 -4 4.5 4");
        break;
    }
    case kPartSide: draw_kara_vbar_pic(dl, c, s, on); break;
    case kPartEdit: draw_kara_range_band(dl, c, s, on); break;
    case kPartLift:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "L 0 2.5 0 -4.5 P -3 -1.5 0 -4.5 3 -1.5 ; P -5 2.5 -5 4.5 5 4.5 5 2.5 ;");
        break;
    case kPartSpeed: text_pic((speed_lbl && *speed_lbl) ? speed_lbl : "1x"); break;
    case kPartReadout: text_pic((time_lbl && *time_lbl) ? time_lbl : "11:20"); break;
    case kPartResume:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.4 p -3 -4.4 4.2 0 -3 4.4 ;");
        break;
    case kPartCine:
        rail_icons::DrawGlyphOps(
            dl, c, s,
            on ? rail_theme::U32(rail_theme::accent_default) : rail_theme::U32(72, 72, 80, 120),
            "r -13 -8 13 8 3");
        rail_icons::DrawGlyphOps(dl, c, s, on ? rail_theme::U32(255, 255, 255, 255) : ic,
                                 "w 1.35 p -2.3 -3.5 3.4 0 -2.3 3.5 ;");
        break;
    case kPartFov:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "P -5.5 -4.5 0 4.5 5.5 -4.5 ; A 0 -0.3 3 1.4 -3.14159 0");
        break;
    case kPartPlayer:
        if (hero_tex) {
            const ImVec2 a0(c.x - 10.f * s, c.y - 10.f * s), a1(c.x + 10.f * s, c.y + 10.f * s);
            dl->AddImageRounded(hero_tex, a0, a1, ImVec2(0, 0), ImVec2(1, 1),
                                on ? rail_theme::U32(255, 255, 255, 255)
                                   : rail_theme::U32(160, 160, 168, 120),
                                3.f * s);
            dl->AddRect(a0, a1, rail_theme::U32(255, 255, 255, on ? 28 : 16), 3.f * s, 0, s);
            break;
        }
        rail_icons::DrawGlyphOps(
            dl, c, s, on ? rail_theme::U32(26, 28, 34, 255) : rail_theme::U32(24, 24, 28, 120),
            "r -10 -10 10 10 3");
        rail_icons::DrawGlyphOps(
            dl, c, s, on ? rail_theme::U32(54, 58, 68, 255) : rail_theme::U32(62, 62, 68, 140),
            "R -10 -10 10 10 3", 1.f);
        rail_icons::DrawGlyphOps(dl, c, s, ic, "C 0 -2.6 2.3 A 0 5.6 4.2 3.4 -3.14159 0");
        break;
    case kPartCamera:
    case kPartCurveSource:
        draw_mini_cam_icon(dl, c, s, ic);
        break;
    case kPartSeek:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "L -5 0 1.5 0 P -1 -2.5 1.5 0 -1 2.5 ; L 4.5 -4.5 4.5 4.5");
        break;
    case kPartPauseAfter:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.5 L -2.5 -4.3 -2.5 4.3 L 2.5 -4.3 2.5 4.3");
        break;
    case kPartAnimAdd:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "L -4.5 0 4.5 0 L 0 -4.5 0 4.5");
        break;
    case kPartAnimRec:
        rail_icons::DrawGlyphOps(dl, c, s, on ? rail_theme::U32(255, 72, 77, 255) : ic, "c -5.5 0 3.3");
        rail_icons::DrawGlyphOps(dl, c, s, on ? rail_theme::U32(232, 200, 121, 255) : ic,
                                 "f 5.5 -3.8 9.3 0 5.5 3.8 1.7 0 ;");
        break;
    case kPartAnimTools:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "p -3.8 -5 -3.8 4.2 -0.5 1.4 3.8 1.4 ;");
        break;
    case kPartAnimBlend: text_pic("0.15"); break;
    case kPartAnimOverlays:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "A 0 3 6 6.5 -3.14159 0 c -6 3 1.7 c 6 3 1.7");
        break;
    case kPartCurveNorm:
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(120, 120, 128, 170),
                                 "w 1 L -6.5 -4.5 6.5 -4.5 L -6.5 4.5 6.5 4.5");
        rail_icons::DrawGlyphOps(dl, c, s, ic, "P -6 3 -2 -3.5 2 3.5 6 -2.5 ;");
        break;
    case kPartCurveFit:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "P -5.5 -1.5 -5.5 -4.8 -2 -4.8 ; P 5.5 1.5 5.5 4.8 2 4.8 ; "
                                 "L -5.2 -4.5 -1.2 -0.8 L 5.2 4.5 1.2 0.8");
        break;
    case kPartCurveEase:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "P -6 4.5 -4.5 3.9 -3 2.8 -1.5 1.1 0 0 1.5 -1.1 3 -2.8 4.5 -3.9 6 -4.5 ;");
        rail_icons::DrawGlyphOps(dl, c, s, on ? rail_theme::U32(232, 200, 121, 255) : ic,
                                 "c -6 4.5 1.7 c 6 -4.5 1.7");
        break;
    case kPartCurveUndo:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "P -2 -4.8 -5.5 -2 -2 0.8 ; P -5 -2 2.5 -2 5.2 1 2.2 4.5 ;");
        break;
    default:
        if (part >= int(kPartDrawerBase) && part < int(kPartCount))
            rail_icons::DrawRail(dl, kara_customise_drawer_icon(unsigned(part - int(kPartDrawerBase)), stage_layout),
                                 c, s * 0.72f, ic);
        else
            dl->AddCircleFilled(c, 3.f * s, ic, 12);
        break;
    }
}

void draw_kara_shortcut_pic(ImDrawList* dl, ImVec2 c, float s, int icon_id) {
    const ImU32 ic = rail_theme::U32(rail_theme::text_hover);
    switch (icon_id) {
    case 0: draw_transport_glyph(dl, c, s * 0.9f, 2, ic); break;
    case 1:
        draw_transport_glyph(dl, ImVec2(c.x - 4.5f * s, c.y), s * 0.85f, 1, ic);
        draw_transport_glyph(dl, ImVec2(c.x + 4.5f * s, c.y), s * 0.85f, 4, ic);
        break;
    case 2:
        draw_transport_glyph(dl, ImVec2(c.x - 6.0f * s, c.y), s * 0.78f, 0, ic);
        draw_transport_glyph(dl, ImVec2(c.x + 6.0f * s, c.y), s * 0.78f, 5, ic);
        break;
    case 3: draw_transport_glyph(dl, c, s * 0.85f, 5, ic); break;
    case 4:
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(93, 93, 98, 255), "w 1 L -11 3 11 3");
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(130, 130, 138, 255),
                                 "w 1 L -9 3 -9 0.5 L -4.5 3 -4.5 0.5 L 0 3 0 -1.5 L 4.5 3 4.5 0.5 L 9 3 9 0.5");
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(255, 255, 255, 255), "w 1.3 L 1.5 -5.5 1.5 5");
        break;
    case 5: draw_kara_cam_tag_pic(dl, c, s * 0.92f, "2", true); break;
    case 6:
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(110, 110, 118, 255), "w 1 L -11 3 11 3");
        rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1 L -9 3 -9 -2.5 L -4.5 3 -4.5 0 L 0 3 0 -2.5 L 4.5 3 4.5 0 L 9 3 9 -2.5");
        break;
    case 7: draw_kara_vbar_pic(dl, c, s * 0.9f, true); break;
    case 8:
        rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1 R -10 -5 10 5 2");
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(120, 120, 128, 255), "w 1 L -6 2 6 2");
        break;
    case 9: draw_kara_eye(dl, c, s * 0.9f, true, ic); break;
    case 10: draw_kara_range_band(dl, c, s * 0.9f, true); break;
    case 11: draw_kara_bookmark_flag(dl, c, s * 0.9f, rail_theme::U32(245, 166, 76, 255)); break;
    case 12: draw_transport_glyph(dl, c, s * 0.9f, 6, ic); break;
    case 13: draw_kara_range_band(dl, c, s * 0.9f, false); break;
    case 14: draw_kara_customise_pic(dl, c, s * 0.9f, kPartSearch, true, "", ""); break;
    case 15: rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.35 P -4 -2 0 2.5 4 -2 ;"); break;
    case 16: rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(232, 180, 74, 255), "f 0 -4.5 4.5 0 0 4.5 -4.5 0 ;"); break;
    case 17:
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(242, 193, 78, 220), "w 1.2 L -8 3 5 -3 c 5 -3 3");
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(255, 255, 255, 255), "w 1 C 5 -3 3");
        break;
    case 18:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "w 1.35 P -7 4.5 -5.25 3.9 -3.5 2.8 -1.75 1.1 0 0 1.75 -1.1 3.5 -2.8 5.25 -3.9 7 -4.5 ;");
        break;
    case 19:
        rail_icons::DrawGlyphOps(dl, c, s, ic,
                                 "w 1.2 L 1 -4.5 4.5 -4.5 L 4.5 -4.5 4.5 -1 L 4.5 -4.5 1 -1 "
                                 "L -1 4.5 -4.5 4.5 L -4.5 4.5 -4.5 1 L -4.5 4.5 -1 1");
        break;
    case 20: rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.2 L -6 -5 6 -5 L -6 5 6 5 L 0 -3 0 3"); break;
    case 21: rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.2 L -4.5 -3.5 4.5 -3.5 R -3.5 -3.5 3.5 4.5 0"); break;
    case 22: draw_kara_reset_icon(dl, c, s * 0.9f, ic); break;
    case 23:
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(41, 41, 45, 255), "r -10 -4.5 10 4.5 2");
        rail_icons::DrawGlyphOps(dl, c, s, rail_theme::U32(93, 93, 93, 255), "w 1 R -10 -4.5 10 4.5 2");
        break;
    case 24: draw_kara_customise_pic(dl, c, s * 0.9f, kPartVTools, true, "", ""); break;
    case 25: draw_mini_cam_icon(dl, c, s * 0.9f, ic); break;
    case 26: rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.2 R -3.8 -0.5 3.8 5 1.2 A 0 -0.5 2.2 3.4 -3.14159 0"); break;
    case 27: rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.35 L 0 -4 0 4 L -4 0 4 0"); break;
    case 28: draw_kara_customise_pic(dl, c, s * 0.9f, kPartVBall, true, "", ""); break;
    case 29: rail_icons::DrawGlyphOps(dl, c, s, ic, "w 1.2 p 0 -3.8 6.5 0 0 3.8 -6.5 0 ;"); break;
    default: dl->AddCircleFilled(c, 2.5f * s, ic, 10); break;
    }
}
}

float OverlayPanel::docked_transport_height(const EditorSnapshot& state) const {
    return docked_transport_height(state, panel_scale);
}
float OverlayPanel::docked_transport_height(const EditorSnapshot& state, float s) const {
    if (anim_whisper_ && !(curve_view_ && curve_fullscreen_))
        return 48 * s;
    if (rail_design_ && rail_design_->bar_collapsed &&
        (!rail_design_->bar_fold_spring.initialized || rail_design_->bar_fold_spring.value > 0.98f) &&
        !(curve_view_ && curve_fullscreen_))
        return 45 * s;
    if (anim_view_)
        return anim_dock_height() * s;
    (void)state;
    if (!curve_view_)
        return replay_bar_card_height(rail_design_.get()) * s;
    return curves_bar_card_height(rail_design_.get()) * s;
}
ImVec4 OverlayPanel::scene_transport_guard(const EditorSnapshot& state, ImVec2 display,
                                           float scale) const {
    if (curve_view_ && curve_fullscreen_) {
        const float margin = 12 * scale;
        return ImVec4(0.0f, 0.0f, display.x, display.y - 0.0f * margin);
    }
    if (anim_whisper_) {
        // The Whisper Bar always sits centred at the bottom regardless of any
        // prior drag offset on the full dock.
        const float width = std::min(880.0f * scale, display.x - 24.0f * scale);
        const float height = 40.0f * scale;
        const float x0 = (display.x - width) * .5f;
        const float top = display.y - height - 10.0f * scale;
        return ImVec4(x0 - 8 * scale, top - 8 * scale, x0 + width + 8 * scale,
                      top + height + 8 * scale);
    }
    const bool collapsed = rail_design_ && rail_design_->bar_collapsed;
    const float height = docked_transport_height(state, scale);
    const float tab_h = collapsed ? 0.f : 44.f * scale;
    const float width = (collapsed && rail_design_->tab_w_spring.initialized)
                            ? rail_design_->tab_w_spring.value * scale
                            : 1120 * scale;
    const float base_left = (display.x - 1120 * scale) * .5f;
    const float x0 = base_left + rail_bar_offset_.x;
    const float top = display.y - height - 8 * scale + rail_bar_offset_.y - tab_h;
    return ImVec4(x0 - 8 * scale, top - 8 * scale, x0 + width + 8 * scale,
                  display.y - 8 * scale + rail_bar_offset_.y + 8 * scale);
}
float OverlayPanel::rail_bottom_dock_top(const EditorSnapshot& state, ImVec2 display,
                                         float scale) const {
    if (curve_view_ && curve_fullscreen_)
        return display.y;
    if (anim_whisper_)
        return display.y - (40.0f + 10.0f) * scale;
    const bool collapsed = rail_design_ && rail_design_->bar_collapsed;
    const float tab_h = collapsed ? 0.f : 44.f * scale;
    const float docked_top = display.y - docked_transport_height(state, scale) - 8 * scale - tab_h;
    const float clamped_offset = std::clamp(rail_bar_offset_.y, 0.f, 8 * scale);
    return docked_top + clamped_offset;
}
void OverlayPanel::draw_kara_transport(const EditorSnapshot& state) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    namespace f = rail_fields;
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    sync_stage(state);
    const bool stage = state.stage;
    EditorCameraList list{};
    const bool have_list = editor_camera_list(list) && list.total == state.camera_count;
    EditorLiteReplayInfo info{};
    const bool have_info = editor_lite_replay_info(info);
    EditorReplayEvents events{};
    const bool have_events = editor_replay_events(events),
               kills_ready = have_events && events.status == 2;
    const auto recording = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(recording.state);
    loop_items_ = 0;
    for (auto& rect : loop_rects_)
        rect = ImVec4();
    loop_ws_ = stage ? nullptr : editor_demo_workspace_snapshot();
    if (loop_ws_ && !loop_ws_->available())
        loop_ws_.reset();
    if (!loop_ws_)
        loop_drag_ = 0;
    if (const auto graph = visualization_snapshot()) {
        if (graph->session_id() != anim_session_) {
            if (anim_session_)
                stop_anim_transport();
            anim_session_ = graph->session_id();
        }
    }
    if (locked)
        stop_anim_audio_sync();
    const bool curves_full = curve_view_ && curve_fullscreen_;
    if (anim_whisper_ && !curves_full) {
        stop_anim_audio_sync();
        draw_studio_whisper(state);
        return;
    }
    const float full_margin = std::round(12 * s);
    const float width = std::round(
        curves_full ? std::max(640 * s, io.DisplaySize.x - 2 * full_margin) : 1120 * s);
    if (!d.bar_fold_spring.initialized)
        d.bar_fold_spring.snap(d.bar_collapsed ? 1.f : 0.f);
    const float fold_target = (d.bar_collapsed && !curves_full) ? 1.f : 0.f;
    if (d.bar_fold_spring.target != fold_target) {
        d.bar_fold_spring.set(fold_target);
        d.bar_fold_spring.kick(0.25f, fold_target > 0.5f ? 24.17f : 18.48f);
    }
    d.bar_fold_spring.step(io.DeltaTime, fold_target > 0.5f ? 24.17f : 18.48f, reduced_motion_);
    const float fold_t = std::clamp(d.bar_fold_spring.value, 0.f, 1.f);
    const bool fold_hidden = fold_t > 0.99f;
    const float target_design_h =
        curves_full ? std::max(341.f, (io.DisplaySize.y - 2 * full_margin) / s)
        : anim_view_ ? anim_dock_height()
        : curve_view_ ? curves_bar_card_height(&d)
                      : replay_bar_card_height(&d);
    if (!d.bar_height_spring.initialized || curves_full || d.bar_side_dragging ||
        anim_.drag != 0 || (anim_view_ && (anim_.user_resized || anim_.drawer_h > 0.01f))) {
        d.bar_height_spring.snap(target_design_h);
    } else {
        if (std::abs(d.bar_height_spring.target - target_design_h) > 0.5f) {
            d.bar_height_spring.set(target_design_h);
            d.bar_height_spring.kick(0.25f, 28.56f);
        }
        d.bar_height_spring.step(io.DeltaTime, 28.56f, reduced_motion_, true, 0.25f, 1.0f);
    }
    const float height = std::round(d.bar_height_spring.value * s);
    const float tab_h = std::round(45.f * s);
    const float stroke = std::max(1.5f, 1.5f * s);
    const float half_stroke = stroke * 0.5f;
    auto kara_stroke_rect = [](ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 col, float r,
                               ImDrawFlags corners, float thick) {
        const float h = thick * 0.5f;
        draw->PathClear();
        draw->PathRect(ImVec2(a.x + h, a.y + h), ImVec2(b.x - h, b.y - h),
                       std::max(0.f, r - h), corners);
        draw->PathStroke(col, ImDrawFlags_Closed, thick);
    };
    if ((d.customise_open || d.shortcuts_open) && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        d.customise_open = false;
        d.shortcuts_open = false;
        d.customise_hover_part = -1;
    }

    for (int pi = 0; pi < int(kPartDrawerBase); ++pi) {
        if (pi >= int(kPartVTools) && pi <= int(kPartVBall))
            continue;
        d.bar_part_rects[pi] = ImVec4();
    }
    auto record_part = [&](int part, ImVec2 mn, ImVec2 mx) {
        if (part >= 0 && part < kPartCount)
            d.bar_part_rects[part] = ImVec4(mn.x, mn.y, mx.x, mx.y);
    };

    auto tab_tool_w = [](const char* lbl) -> float {
        return std::ceil(25.f + k::TextWidth(lbl, k::Role::BodyMedium) + 10.f);
    };
    const float w_search = tab_tool_w("Search");
    const float w_collab = tab_tool_w("Collab");
    const float w_customise = tab_tool_w("Customise");
    const bool show_search = part_visible(d.bar_hidden_mask, kPartSearch);
    const bool show_collab = part_visible(d.bar_hidden_mask, kPartCollab);
    const int mode_count = 3;
    const float modes_w = mode_count * 72.f + (mode_count - 1) * 2.f + 6.f;
    const float pill_x = 20.f;
    float target_content_w = pill_x + modes_w + 18.f;
    if (show_search)
        target_content_w += w_search + 4.f;
    if (show_collab)
        target_content_w += w_collab + 4.f;
    target_content_w += w_customise + 6.f;
    target_content_w += 38.f;
    if (!d.tab_w_spring.initialized)
        d.tab_w_spring.snap(target_content_w);
    else {
        d.tab_w_spring.set(target_content_w);
        d.tab_w_spring.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.25f, 1.0f);
    }
    const float content_w = d.tab_w_spring.value;
    const float tab_total_w = std::round(content_w * s);
    const bool round_all = fold_t > 0.65f;

    const float left = (io.DisplaySize.x - width) * .5f;
    const float vis_w = d.bar_collapsed ? tab_total_w : width;
    float min_off_x = 8.f * s - left;
    float max_off_x = io.DisplaySize.x - 8.f * s - vis_w - left;
    if (max_off_x < min_off_x) {
        const float mid = (min_off_x + max_off_x) * 0.5f;
        min_off_x = max_off_x = mid;
    }
    const float min_off_y =
        d.bar_collapsed
            ? -std::max(0.f, io.DisplaySize.y - tab_h - 16.f * s)
            : -std::max(0.f, io.DisplaySize.y - height - 16.f * s - tab_h);
    const float max_off_y = 0.f;
    const float center_off_x =
        std::clamp((io.DisplaySize.x - vis_w) * 0.5f - left, min_off_x, max_off_x);
    if (!curves_full) {
        rail_bar_offset_.x = std::clamp(rail_bar_offset_.x, min_off_x, max_off_x);
        rail_bar_offset_.y = std::clamp(rail_bar_offset_.y, min_off_y, max_off_y);
    }
    const float fold_shift = fold_t * (height + 2.f * s);
    const ImVec2 card_pos =
        curves_full
            ? ImVec2(full_margin, full_margin)
            : ImVec2(std::round(left + rail_bar_offset_.x),
                     std::round(io.DisplaySize.y - height - 8 * s + rail_bar_offset_.y +
                                fold_shift));
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse |
                       ImGuiWindowFlags_NoBringToFrontOnFocus;
    bool bar_dragging_this_frame = false;
    auto update_bar_drag = [&]() {
        bar_dragging_this_frame = true;
        if (!d.bar_drag_active) {
            d.bar_drag_active = true;
            d.bar_drag_raw_offset = rail_bar_offset_;
        }
        d.bar_drag_raw_offset.x += io.MouseDelta.x;
        d.bar_drag_raw_offset.y += io.MouseDelta.y;
        float nx = std::clamp(d.bar_drag_raw_offset.x, min_off_x, max_off_x);
        const float ny = std::clamp(d.bar_drag_raw_offset.y, min_off_y, max_off_y);
        if (std::abs(nx - center_off_x) < 18.f * s)
            nx = center_off_x;
        rail_bar_offset_ = ImVec2(nx, ny);
    };

    const float card_alpha = std::clamp(1.f - fold_t * 1.45f, 0.f, 1.f);
    if (!fold_hidden) {
    ImGui::SetNextWindowPos(card_pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * card_alpha);
    ImGui::Begin("##lite-timeline", nullptr,
                 flags | (fold_t > 0.1f ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
    ImGui::SetWindowFontScale(s / rail_font_dpi_);
    const auto o = ImGui::GetWindowPos();
    auto* dl = ImGui::GetWindowDrawList();
    const ImDrawFlags card_corners =
        curves_full ? ImDrawFlags_RoundCornersAll
                    : (ImDrawFlags_RoundCornersTopRight | ImDrawFlags_RoundCornersBottom);
    dl->AddRectFilled(o, ImVec2(o.x + width, o.y + height), t::U32(t::bg_surface), 6 * s,
                      card_corners);
    if (rail_background_) {
        // Crop past the baked PNG border + rounded corners inside replay_bar_bg.png
        // (2240x376 -> 2208x352 inner emblem), keep true aspect top-anchored so
        // resizing the timeline taller never warps the Deadlock eye, and fade
        // the bottom cleanly into #card's bg_surface.
        constexpr float kBgCropU = 16.f / 2240.f;
        constexpr float kBgCropV = 12.f / 376.f;
        constexpr float kBgAspect = 2208.f / 352.f;
        const float inner_w = std::max(1.f, width - 2.f * stroke);
        const float inner_h = std::max(1.f, height - 2.f * stroke);
        const float img_w = std::min(inner_w, std::max(1.f, 1120.f * s - 2.f * stroke));
        const float nat_h = img_w / kBgAspect;
        const float draw_h = std::min(inner_h, nat_h);
        const float img_x0 = o.x + (width - img_w) * 0.5f;
        const float img_y0 = o.y + stroke;
        const float v_span = 1.f - 2.f * kBgCropV;
        const float v1 = kBgCropV + v_span * std::clamp(draw_h / std::max(1.f, nat_h), 0.f, 1.f);
        const ImDrawFlags img_corners =
            (draw_h >= inner_h - 1.f && img_w >= inner_w - 1.f)
                ? card_corners
                : (curves_full ? ImDrawFlags_RoundCornersTop : ImDrawFlags_RoundCornersTopRight);
        dl->AddImageRounded(rail_background_, ImVec2(img_x0, img_y0),
                            ImVec2(img_x0 + img_w, img_y0 + draw_h), ImVec2(kBgCropU, kBgCropV),
                            ImVec2(1.f - kBgCropU, v1), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)),
                            std::max(0.f, 6 * s - stroke), img_corners);
        if (inner_h > nat_h * 0.85f) {
            const float fade_y0 = img_y0 + draw_h * 0.42f;
            const float fade_y1 = std::min(o.y + height - stroke, img_y0 + draw_h + 1.f);
            const ImU32 bg_tr =
                t::U32(ImVec4(t::bg_surface.x, t::bg_surface.y, t::bg_surface.z, 0.f));
            const ImU32 bg_op = t::U32(t::bg_surface);
            dl->AddRectFilledMultiColor(ImVec2(img_x0, fade_y0), ImVec2(img_x0 + img_w, fade_y1),
                                        bg_tr, bg_tr, bg_op, bg_op);
        }
        if (inner_w > img_w + 2.f) {
            const float edge_w = std::min(72.f * s, img_w * 0.15f);
            const ImU32 bg_tr =
                t::U32(ImVec4(t::bg_surface.x, t::bg_surface.y, t::bg_surface.z, 0.f));
            const ImU32 bg_op = t::U32(t::bg_surface);
            dl->AddRectFilledMultiColor(ImVec2(img_x0, img_y0),
                                        ImVec2(img_x0 + edge_w, img_y0 + draw_h), bg_op, bg_tr,
                                        bg_tr, bg_op);
            dl->AddRectFilledMultiColor(ImVec2(img_x0 + img_w - edge_w, img_y0),
                                        ImVec2(img_x0 + img_w, img_y0 + draw_h), bg_tr, bg_op,
                                        bg_op, bg_tr);
        }
    }
    if (curves_full || round_all || tab_total_w <= 2.f * stroke) {
        kara_stroke_rect(dl, o, ImVec2(o.x + width, o.y + height), t::U32(t::timeline_stroke),
                         6 * s, card_corners, stroke);
    } else {
        const float lx = o.x + half_stroke;
        const float rx = o.x + width - half_stroke;
        const float ty = o.y + half_stroke;
        const float by = o.y + height - half_stroke;
        const float rad = std::max(0.f, 6.f * s - half_stroke);
        const float join_x = std::min(rx - rad, o.x + tab_total_w - stroke);
        dl->PathClear();
        dl->PathLineTo(ImVec2(join_x, ty));
        dl->PathArcTo(ImVec2(rx - rad, ty + rad), rad, 4.71238898f, 6.28318530f, 10);
        dl->PathArcTo(ImVec2(rx - rad, by - rad), rad, 0.0f, 1.57079633f, 10);
        dl->PathArcTo(ImVec2(lx + rad, by - rad), rad, 1.57079633f, 3.14159265f, 10);
        dl->PathLineTo(ImVec2(lx, o.y));
        dl->PathStroke(t::U32(t::timeline_stroke), ImDrawFlags_None, stroke);
    }
    if (curve_view_) {
        timeline_bar_drag_ = 0;
        timeline_ruler_scrubbing_ = false;
        timeline_panning_ = false;
        // Kara Curves v5 renders directly in card design space (0..win_w, 0..win_h)
        // matching Replay and Anim, while keeping all revision/session-bound edits.
        draw_curve_workspace(state, list);
    } else if (anim_view_) {
        timeline_bar_drag_ = 0;
        timeline_ruler_scrubbing_ = false;
        timeline_panning_ = false;
        cancel_position_graph();
        draw_anim_workspace(state);
    } else {
        cancel_position_graph();
        namespace dw = ::demo_workspace_wire;
        k::BeginRegion(o, 1120);
        {
            const bool sustained_busy =
                state.busy && (d.busy_since <= 0.0 || (ImGui::GetTime() - d.busy_since) >= 0.20);
            f::Greyed dim(!state.ready || state.busy, !state.ready || sustained_busy);
            auto screen = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
            const bool shot = lite_campath_timeline_;
            const bool have_rate = have_info && info.tick_rate > 1.0 && std::isfinite(info.tick_rate);
            const double rate = have_rate ? info.tick_rate : 64.0;
            const std::int64_t min_tick =
                have_info && (info.flags & 2) && info.total_ticks > 2 ? 1 : 0;
            const std::int64_t max_tick =
                have_info ? std::max<std::int64_t>(1, info.total_ticks - 1) : 1;
            const float range_min = shot ? 0.f : float(min_tick);
            const float range_max =
                shot ? float(std::max(state.duration, .001)) : float(max_tick);
            const float full_range = std::max(1e-4f, range_max - range_min);
            const float min_view_span = std::min(full_range, shot ? 0.1f : 1.f);
            const bool track_ready =
                !state.playing && !state.attach_preview &&
                (shot ? state.camera_count > 0
                      : (have_info && (info.flags & 2) && info.total_ticks > 0));
            const bool ws_editable = loop_ws_ && state.ready && !state.busy && !state.playing &&
                                     !locked && !loop_ws_->read_only();

            if (shot) {
                if (!ImGui::IsAnyItemActive() && !timeline_ruler_scrubbing_ &&
                    (lite_shot_playhead_ != state.playhead ||
                     lite_shot_duration_ != state.duration ||
                     (have_list && lite_shot_revision_ != list.revision))) {
                    lite_shot_time_ = float(std::clamp(state.playhead, 0., state.duration));
                    lite_shot_playhead_ = state.playhead;
                    lite_shot_duration_ = state.duration;
                    lite_shot_revision_ = have_list ? list.revision : 0;
                }
            } else {
                if (!lite_replay_dragging_ && !timeline_ruler_scrubbing_)
                    lite_replay_cursor_ = std::max<std::int64_t>(min_tick, state.tick);
            }
            const std::int64_t cursor_tick =
                shot && have_info && have_rate
                    ? std::int64_t(std::llround(double(info.start_tick) + double(lite_shot_time_) * rate))
                    : lite_replay_cursor_;
            const float cursor_val = shot ? lite_shot_time_ : float(lite_replay_cursor_);

            std::vector<int> players;
            int player = -1;
            if (kills_ready)
                for (unsigned i = 0; i < events.player_count; ++i)
                    if (events.players[i].id) {
                        if (int(events.players[i].id) == replay_player_filter_)
                            player = int(players.size());
                        players.push_back(int(events.players[i].id));
                    }
            if (player < 0 && !players.empty()) {
                player = 0;
                replay_player_filter_ = players[0];
            }
            struct FightCluster {
                double start_tick;
                double end_tick;
                int count;
            };
            static std::vector<FightCluster> cached_fights;
            static std::uint32_t cached_fights_seq = ~0u;
            static std::uint32_t cached_fights_count = ~0u;
            static double cached_fights_rate = -1.0;
            static bool cached_fights_ready = false;
            static const std::vector<FightCluster> kNoFights;
            if (!stage && kills_ready && events.count >= 4) {
                if (!cached_fights_ready || cached_fights_seq != events.sequence ||
                    cached_fights_count != events.count || cached_fights_rate != rate) {
                    cached_fights.clear();
                    const double gap_ticks = 12.0 * rate;
                    std::size_t run0 = 0;
                    for (std::size_t i = 1; i <= events.count; ++i) {
                        if (i == events.count ||
                            double(events.kills[i].tick) - double(events.kills[i - 1].tick) >
                                gap_ticks) {
                            const int cnt = int(i - run0);
                            if (cnt >= 4)
                                cached_fights.push_back(
                                    {double(events.kills[run0].tick) - 2.0 * rate,
                                     double(events.kills[i - 1].tick) + 2.0 * rate, cnt});
                            run0 = i;
                        }
                    }
                    cached_fights_seq = events.sequence;
                    cached_fights_count = events.count;
                    cached_fights_rate = rate;
                    cached_fights_ready = true;
                }
            }
            const std::vector<FightCluster>& fights =
                (!stage && kills_ready && events.count >= 4) ? cached_fights : kNoFights;

            const bool ws_available = loop_ws_ && loop_ws_->available();
            bool has_in = ws_available && loop_ws_->has_in();
            bool has_out = ws_available && loop_ws_->has_out();
            std::int64_t loop_in = loop_ws_ ? loop_ws_->in_tick : 0;
            std::int64_t loop_out = loop_ws_ ? loop_ws_->out_tick : 0;
            if (loop_drag_ == 1) {
                has_in = true;
                loop_in = loop_drag_tick_;
            } else if (loop_drag_ == 2) {
                has_out = true;
                loop_out = loop_drag_tick_;
            }
            const bool loop_complete = has_in && has_out && loop_out > loop_in;
            const bool loop_on = loop_ws_ && loop_ws_->loop_on();

            auto find_jump_tick = [&](int dir) -> double {
                const double lead = d.jump_early_3s ? 3.0 * rate : 0.0;
                std::vector<double> stops;
                if ((d.jump_filter_mask & 1u) && loop_ws_) {
                    const std::uint32_t mc = std::min(loop_ws_->marker_count, dw::kMaxMarkers);
                    for (std::uint32_t i = 0; i < mc; ++i)
                        stops.push_back(double(loop_ws_->markers[i].tick));
                }
                if (kills_ready) {
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto kind = replay_event_kind(events.kills[i], replay_player_filter_);
                        if (kind == ReplayEventKind::Kill && (d.jump_filter_mask & 2u))
                            stops.push_back(std::max(1.0, double(events.kills[i].tick) - lead));
                        else if (kind == ReplayEventKind::Death && (d.jump_filter_mask & 4u))
                            stops.push_back(std::max(1.0, double(events.kills[i].tick) - lead));
                    }
                }
                if (d.jump_filter_mask & 8u)
                    for (const auto& fc : fights)
                        stops.push_back(std::max(1.0, fc.start_tick - lead));
                std::sort(stops.begin(), stops.end());
                const double cur = double(cursor_tick);
                if (dir > 0) {
                    for (double tk : stops)
                        if (tk > cur + 4.0)
                            return tk;
                } else {
                    for (auto it = stops.rbegin(); it != stops.rend(); ++it)
                        if (*it < cur - 4.0)
                            return *it;
                }
                return -1.0;
            };

            // =================================================================
            // #top ROW (y = 10..44, height 34 px, x = 20..1100) — Kara v5 1:1
            // =================================================================
            const float kLeftX = 20.f;
            const float kRightX = 1100.f;
            const float kTopY = 10.f;
            float tx = kLeftX;

            if (!stage && part_visible(d.bar_hidden_mask, kPartEdit)) {
                const float seg_w = 168.f;
                const ImVec2 smn = screen(tx, kTopY);
                const ImVec2 smx = screen(tx + seg_w, kTopY + 34.f);
                record_part(kPartEdit, smn, smx);
                dl->AddRectFilled(smn, smx, t::U32(t::bg_field), 6.f * s);
                dl->AddRect(smn, smx, t::U32(t::border_chip), 6.f * s, 0, s);
                const bool can_edit = !state.playing && !state.attach_preview && !locked;
                auto seg_btn = [&](const char* id, const char* lbl, float bx, float bw,
                                   bool active_dot, const char* tip_txt) -> bool {
                    const ImVec2 b0 = screen(bx, kTopY + 3.f);
                    const ImVec2 b1 = screen(bx + bw, kTopY + 31.f);
                    ImGui::SetCursorScreenPos(b0);
                    const bool clk = ImGui::InvisibleButton(id, ImVec2(bw * s, 28.f * s));
                    const bool hov = ImGui::IsItemHovered();
                    if (hov && can_edit)
                        dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
                    const float tw = k::TextWidth(lbl, k::Role::BodyMedium);
                    k::PaintText(dl, k::Role::BodyMedium, lbl,
                                 ImVec2(b0.x + (bw - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                                 t::U32(!can_edit ? t::text_dim
                                        : hov     ? t::text_primary
                                                  : t::text_muted));
                    if (active_dot)
                        dl->AddRectFilled(ImVec2(b0.x + 8.f * s, b1.y - 2.5f * s),
                                          ImVec2(b1.x - 8.f * s, b1.y - 1.f * s),
                                          t::U32(t::pin_kill), s);
                    if (hov && tip_txt)
                        k::ShowTooltip(tip_txt);
                    return clk && can_edit;
                };
                char key_buf[32]{}, tip_buf[128]{};
                replay_key_label(ReplayKey::AddMarker, key_buf, sizeof(key_buf));
                if (seg_btn("##kara-add-mark", "Add mark", tx + 3.f, 84.f, false,
                            format_key_tip(tip_buf, sizeof(tip_buf), "Add a mark here", key_buf))) {
                    CameraPose pose{};
                    d.send(EditorAction::SetDemoMarker, double(cursor_tick), &pose);
                }
                if (ws_available) {
                    loop_rects_[kLoopMarkPill] = ImVec4(screen(tx + 3.f, kTopY + 3.f).x,
                                                        screen(tx + 3.f, kTopY + 3.f).y,
                                                        screen(tx + 87.f, kTopY + 31.f).x,
                                                        screen(tx + 87.f, kTopY + 31.f).y);
                    ++loop_items_;
                }
                replay_key_label(ReplayKey::LoopIn, key_buf, sizeof(key_buf));
                if (seg_btn("##kara-set-in", "In", tx + 89.f, 34.f, has_in,
                            format_key_tip(tip_buf, sizeof(tip_buf), "Set In", key_buf)))
                    d.send(EditorAction::SetLoopIn, double(cursor_tick));
                if (ws_available) {
                    loop_rects_[kLoopInPill] = ImVec4(screen(tx + 89.f, kTopY + 3.f).x,
                                                      screen(tx + 89.f, kTopY + 3.f).y,
                                                      screen(tx + 123.f, kTopY + 31.f).x,
                                                      screen(tx + 123.f, kTopY + 31.f).y);
                    ++loop_items_;
                }
                replay_key_label(ReplayKey::LoopOut, key_buf, sizeof(key_buf));
                if (seg_btn("##kara-set-out", "Out", tx + 125.f, 40.f, has_out,
                            format_key_tip(tip_buf, sizeof(tip_buf), "Set Out", key_buf)))
                    d.send(EditorAction::SetLoopOut, double(cursor_tick));
                if (ws_available) {
                    loop_rects_[kLoopOutPill] = ImVec4(screen(tx + 125.f, kTopY + 3.f).x,
                                                       screen(tx + 125.f, kTopY + 3.f).y,
                                                       screen(tx + 165.f, kTopY + 31.f).x,
                                                       screen(tx + 165.f, kTopY + 31.f).y);
                    ++loop_items_;
                }
                tx += seg_w + 10.f;
            }

            if (!stage && part_visible(d.bar_hidden_mask, kPartLift)) {
                const float lw = 104.f;
                const ImVec2 b0 = screen(tx, kTopY);
                const ImVec2 b1 = screen(tx + lw, kTopY + 34.f);
                record_part(kPartLift, b0, b1);
                ImGui::SetCursorScreenPos(b0);
                const bool dis = state.playing || state.attach_preview || locked;
                const bool clk = ImGui::InvisibleButton("##kara-lift-stage", ImVec2(lw * s, 34.f * s));
                const bool hov = ImGui::IsItemHovered();
                dl->AddRectFilled(b0, b1,
                                  t::U32(hov && !dis ? t::bg_field_soft : t::bg_field), 4.f * s);
                dl->AddRect(b0, b1, t::U32(t::border_default), 4.f * s, 0, s);
                const float tw = k::TextWidth("Lift to Stage", k::Role::BodyMedium);
                k::PaintText(dl, k::Role::BodyMedium, "Lift to Stage",
                             ImVec2(b0.x + (lw - tw) * 0.5f * s, b0.y + 9.5f * s), 15.f,
                             t::U32(dis ? t::text_dim : t::text_primary));
                if (hov)
                    k::ShowTooltip("Rebuild In to Out in Stage, with the cameras inside it.");
                if (clk && !dis) {
                    d.send_pose(EditorAction::ReplayLiftToStage, 0.0, {loop_complete ? double(loop_in) : 0.0, loop_complete ? double(loop_out) : 0.0});
                }
                tx += lw + 10.f;
            }

            {
                const float tw_seg = 6.f * 28.f + 5.f * 2.f + 6.f;
                const ImVec2 t0 = screen(tx, kTopY);
                const ImVec2 t1 = screen(tx + tw_seg, kTopY + 34.f);
                dl->AddRectFilled(t0, t1, t::U32(t::bg_field), 6.f * s);
                dl->AddRect(t0, t1, t::U32(t::border_chip), 6.f * s, 0, s);
                static const char* const kTrIds[6]{
                    "##tr-prev", "##tr-back", "##tr-play", "##tr-fwd", "##tr-next", "##tr-loop"};
                auto transport_tip = [&](int bi, char* buf, std::size_t n) -> const char* {
                    char key[32]{};
                    switch (bi) {
                    case 0: return "Previous mark / kill / fight (right-click for Jump menu)";
                    case 1: action_key_label(EditorAction::SeekBack, key, sizeof(key)); return format_key_tip(buf, n, "Back 5 ticks", key);
                    case 2: {
                        if (!stage && state.playing) {
                            action_key_label(EditorAction::Stop, key, sizeof(key));
                            char combo[48]{};
                            if (!key[0] || std::strcmp(key, "Space") == 0)
                                std::snprintf(combo, sizeof(combo), "Space");
                            else
                                std::snprintf(combo, sizeof(combo), "Space / %s", key);
                            return format_key_tip(buf, n, "Stop cinematic", combo);
                        }
                        action_key_label(EditorAction::PlayPause, key, sizeof(key));
                        char combo[48]{};
                        if (!key[0] || std::strcmp(key, "Space") == 0)
                            std::snprintf(combo, sizeof(combo), "Space");
                        else
                            std::snprintf(combo, sizeof(combo), "Space / %s", key);
                        return format_key_tip(buf, n, "Play or pause", combo);
                    }
                    case 3: action_key_label(EditorAction::SeekForward, key, sizeof(key)); return format_key_tip(buf, n, "Forward 5 ticks", key);
                    case 4: return "Next mark / kill / fight (right-click for Jump menu)";
                    case 5: replay_key_label(ReplayKey::LoopToggle, key, sizeof(key)); return format_key_tip(buf, n, "Loop In to Out", key);
                    default: return "";
                    }
                };
                const bool can_stop_cine_tr = !stage && state.playing && !locked;
                const bool can_toggle_replay_tr =
                    !stage && state.ready && !state.busy && !state.playing &&
                    !state.attach_preview && !locked;
                for (int bi = 0; bi < 6; ++bi) {
                    const float bx = tx + 3.f + float(bi) * 30.f;
                    const ImVec2 b0 = screen(bx, kTopY + 3.f);
                    const ImVec2 b1 = screen(bx + 28.f, kTopY + 31.f);
                    ImGui::SetCursorScreenPos(b0);
                    const bool clicked = ImGui::InvisibleButton(kTrIds[bi], ImVec2(28.f * s, 28.f * s));
                    const bool hov = ImGui::IsItemHovered();
                    const bool is_loop = bi == 5;
                    const bool loop_active = is_loop && loop_on;
                    const bool dis = (bi == 0 || bi == 4)
                                         ? (stage || state.playing || state.attach_preview)
                                         : (is_loop ? (!loop_complete || !ws_editable)
                                                    : (stage && bi != 2));
                    if (loop_active)
                        dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
                    else if (hov && !dis)
                        dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
                    const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
                    const ImU32 ic = t::U32(dis           ? t::text_dim
                                            : bi == 2     ? t::text_primary
                                            : loop_active ? t::text_primary
                                            : hov         ? t::text_primary
                                                          : t::text_muted);
                    const int glyph = (bi == 2) ? ((state.playing || !state.paused) ? 3 : 2)
                                    : (bi < 2)  ? bi
                                                : bi + 1;
                    draw_transport_glyph(dl, c, s, glyph, ic);
                    if (ws_available && !stage) {
                        if (bi == 0) {
                            loop_rects_[kLoopPrevPill] = ImVec4(b0.x, b0.y, b1.x, b1.y);
                            ++loop_items_;
                        } else if (bi == 4) {
                            loop_rects_[kLoopNextPill] = ImVec4(b0.x, b0.y, b1.x, b1.y);
                            ++loop_items_;
                        } else if (is_loop) {
                            loop_rects_[kLoopTogglePill] = ImVec4(b0.x, b0.y, b1.x, b1.y);
                            ++loop_items_;
                        }
                    }
                    if (hov) {
                        char tr_tip[128]{};
                        k::ShowTooltip(transport_tip(bi, tr_tip, sizeof(tr_tip)));
                        if ((bi == 0 || bi == 4) && ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
                            !d.rmb_hold_suppress_menu)
                            ImGui::OpenPopup("##kara-jump-menu");
                    }
                    if (clicked && !dis) {
                        if (bi == 0) {
                            const double tgt = find_jump_tick(-1);
                            if (tgt > 0.0 && valid_lite_seek_tick(tgt, have_info ? info.total_ticks : -1))
                                d.send(EditorAction::SeekReplayTick, tgt);
                        } else if (bi == 1) {
                            d.send(EditorAction::StepReplayTicks, -5.0);
                        } else if (bi == 2) {
                            if (can_stop_cine_tr) {
                                cinematic_preparing_ = false;
                                d.send(EditorAction::Stop);
                            } else {
                                d.send(EditorAction::PlayPause);
                            }
                        } else if (bi == 3) {
                            d.send(EditorAction::StepReplayTicks, 5.0);
                        } else if (bi == 4) {
                            const double tgt = find_jump_tick(1);
                            if (tgt > 0.0 && valid_lite_seek_tick(tgt, have_info ? info.total_ticks : -1))
                                d.send(EditorAction::SeekReplayTick, tgt);
                        } else if (bi == 5) {
                            d.send(EditorAction::ToggleLoopRegion, 2.0);
                        }
                    }
                }
                {
                    const bool replay_space_ok =
                        (can_stop_cine_tr || can_toggle_replay_tr) && !lite_tick_editing_ &&
                        !lite_replay_dragging_ && !timeline_ruler_scrubbing_ &&
                        !timeline_panning_ && timeline_bar_drag_ == 0 && loop_drag_ == 0 &&
                        !d.bar_drag_active && !d.bar_side_dragging && !d.drag.active &&
                        !d.customise_open && !d.shortcuts_open;
                    if (poll_overlay_space(state, ImGui::GetID("##rail-replay-space"),
                                           replay_space_ok)) {
                        if (can_stop_cine_tr) {
                            cinematic_preparing_ = false;
                            d.send(EditorAction::Stop);
                        } else {
                            d.send(EditorAction::PlayPause);
                        }
                    }
                }
                if (rail_kit::BeginPopupMenu("##kara-jump-menu")) {
                    ImGui::TextDisabled("Jump to");
                    ImGui::Separator();
                    bool jm = (d.jump_filter_mask & 1u) != 0;
                    bool jk = (d.jump_filter_mask & 2u) != 0;
                    bool jd = (d.jump_filter_mask & 4u) != 0;
                    bool jf = (d.jump_filter_mask & 8u) != 0;
                    if (ImGui::MenuItem("Marks", nullptr, &jm))
                        d.jump_filter_mask = jm ? (d.jump_filter_mask | 1u) : (d.jump_filter_mask & ~1u);
                    if (ImGui::MenuItem("Kills", nullptr, &jk))
                        d.jump_filter_mask = jk ? (d.jump_filter_mask | 2u) : (d.jump_filter_mask & ~2u);
                    if (ImGui::MenuItem("Deaths", nullptr, &jd))
                        d.jump_filter_mask = jd ? (d.jump_filter_mask | 4u) : (d.jump_filter_mask & ~4u);
                    if (ImGui::MenuItem("Fights", nullptr, &jf))
                        d.jump_filter_mask = jf ? (d.jump_filter_mask | 8u) : (d.jump_filter_mask & ~8u);
                    ImGui::Separator();
                    ImGui::MenuItem("Land 3 s early", nullptr, &d.jump_early_3s);
                    rail_kit::EndPopupMenu();
                }
                tx += tw_seg + 10.f;
            }

            if (part_visible(d.bar_hidden_mask, kPartSpeed)) {
                const double speeds[]{.05, .1, .25, .5, 1, 2, 4};
                const char* labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
                int speed = 4;
                for (int i = 0; i < 7; ++i)
                    if (std::abs(state.playback_speed - speeds[i]) < .0001)
                        speed = i;
                k::At(tx, kTopY);
                if (k::Dropdown("##rail-speed", &speed, labels, 7, 80))
                    d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
                loop_rects_[kLoopSpeed] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                                 ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                record_part(kPartSpeed, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                tx += 90.f;
            }

            if (part_visible(d.bar_hidden_mask, kPartReadout)) {
                const float rw = 148.f;
                const ImVec2 r0 = screen(tx, kTopY);
                const ImVec2 r1 = screen(tx + rw, kTopY + 34.f);
                record_part(kPartReadout, r0, r1);
                if (ws_available && !stage) {
                    loop_rects_[kLoopReadout] = ImVec4(r0.x, r0.y, r1.x, r1.y);
                    ++loop_items_;
                }
                if (lite_tick_editing_ && !stage) {
                    k::At(tx, kTopY + 2.f);
                    k::InputField("##lite-tick", lite_tick_draft_, sizeof(lite_tick_draft_), 112);
                    const bool active_now = ImGui::IsItemActive();
                    if (ImGui::IsItemDeactivatedAfterEdit() ||
                        (active_now && ImGui::IsKeyPressed(ImGuiKey_Enter))) {
                        char* end = nullptr;
                        auto tick = std::strtoll(lite_tick_draft_, &end, 10);
                        if (end != lite_tick_draft_ && !*end &&
                            valid_lite_seek_tick(double(tick), have_info ? info.total_ticks : -1))
                            d.send(EditorAction::SeekReplayTick, double(tick));
                        lite_tick_editing_ = false;
                    } else if (!active_now && ImGui::IsMouseClicked(0) && !ImGui::IsItemHovered()) {
                        lite_tick_editing_ = false;
                    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                        lite_tick_editing_ = false;
                    }
                } else {
                    ImGui::SetCursorScreenPos(r0);
                    if (ImGui::InvisibleButton("##kara-readout-btn", ImVec2(rw * s, 34.f * s)) &&
                        !stage && !state.playing && !state.attach_preview) {
                        std::snprintf(lite_tick_draft_, sizeof(lite_tick_draft_), "%lld",
                                      static_cast<long long>(cursor_tick));
                        lite_tick_editing_ = true;
                    }
                    const bool rhov = ImGui::IsItemHovered();
                    char now_s[24], tot_s[24];
                    if (shot) {
                        std::snprintf(now_s, sizeof(now_s), "%.2f s", lite_shot_time_);
                        std::snprintf(tot_s, sizeof(tot_s), " / %.2f s", state.duration);
                    } else {
                        format_replay_mmss(double(cursor_tick) / rate, now_s, sizeof(now_s));
                        char tm[20];
                        format_replay_mmss(double(have_info ? info.total_ticks : max_tick) / rate,
                                           tm, sizeof(tm));
                        std::snprintf(tot_s, sizeof(tot_s), " / %s", tm);
                    }
                    const float nw = k::TextWidth(now_s, k::Role::BodyMedium);
                    k::PaintText(dl, k::Role::BodyMedium, now_s, screen(tx + 4.f, kTopY + 1.f), 15.f,
                                 t::U32(t::text_primary));
                    k::PaintText(dl, k::Role::Body, tot_s, screen(tx + 4.f + nw, kTopY + 1.f), 15.f,
                                 t::U32(t::text_dim));
                    char l2_cur[32], l2_tot[32];
                    std::snprintf(l2_cur, sizeof(l2_cur), "Tick  %lld",
                                  static_cast<long long>(cursor_tick));
                    std::snprintf(l2_tot, sizeof(l2_tot), " / %lld",
                                  static_cast<long long>(have_info ? info.total_ticks : max_tick));
                    const float c2w = k::TextWidth(l2_cur, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, l2_cur, screen(tx + 4.f, kTopY + 18.f), 13.f,
                                 t::U32(rhov ? t::text_primary : t::text_muted));
                    k::PaintText(dl, k::Role::Small, l2_tot, screen(tx + 4.f + c2w, kTopY + 18.f),
                                 13.f, t::U32(t::text_dim));
                    if (rhov && !stage)
                        k::ShowTooltip("Click to type a tick to jump to.");
                }
                tx += rw + 10.f;
            }

            const float info_x = kRightX - 28.f;
            if (!stage && loop_ws_ && loop_ws_->resume() && !d.bar_resume_dismissed &&
                part_visible(d.bar_hidden_mask, kPartResume)) {
                char at[20], rlbl[40];
                format_replay_mmss(double(loop_ws_->resume_tick) / rate, at, sizeof(at));
                std::snprintf(rlbl, sizeof(rlbl), "Resume %s", at);
                const float text_w = std::ceil(k::TextWidth(rlbl, k::Role::BodyMedium)) + 20.f;
                const float box_w = text_w + 33.f;
                const float bx = info_x - 10.f - box_w;
                const ImVec2 b0 = screen(bx, kTopY);
                const ImVec2 b1 = screen(bx + box_w, kTopY + 34.f);
                record_part(kPartResume, b0, b1);
                dl->AddRectFilled(b0, b1, t::U32(t::bg_field), 4.f * s);
                dl->AddRect(b0, b1, t::U32(t::border_default), 4.f * s, 0, s);
                ImGui::SetCursorScreenPos(b0);
                const bool take_clk =
                    ImGui::InvisibleButton("##kara-resume-go", ImVec2(text_w * s, 34.f * s));
                const bool take_hov = ImGui::IsItemHovered();
                if (take_hov)
                    dl->AddRectFilled(ImVec2(b0.x + s, b0.y + s),
                                      ImVec2(b0.x + text_w * s, b1.y - s),
                                      t::U32(t::bg_field_soft), 3.f * s);
                k::PaintText(dl, k::Role::BodyMedium, rlbl,
                             ImVec2(b0.x + 10.f * s, b0.y + 9.5f * s), 15.f,
                             t::U32(take_hov ? t::text_primary : t::text_hover));
                if (take_hov)
                    k::ShowTooltip("Jump back to where you last left off.");
                if (take_clk && !state.playing && !state.attach_preview) {
                    d.send(EditorAction::SeekReplayTick, double(loop_ws_->resume_tick));
                    d.send(EditorAction::DismissDemoResume, 0.0);
                    d.bar_resume_dismissed = true;
                }
                dl->AddLine(screen(bx + text_w, kTopY + 6.f), screen(bx + text_w, kTopY + 28.f),
                            t::U32(t::border_default), s);
                ImGui::SetCursorScreenPos(screen(bx + text_w + 3.f, kTopY + 3.f));
                const bool xclk =
                    ImGui::InvisibleButton("##kara-resume-x", ImVec2(28.f * s, 28.f * s));
                const bool xhov = ImGui::IsItemHovered();
                const ImVec2 xc = screen(bx + text_w + 17.f, kTopY + 17.f);
                const ImU32 xcol = t::U32(xhov ? t::text_primary : t::text_muted);
                dl->AddLine(ImVec2(xc.x - 3.5f * s, xc.y - 3.5f * s),
                            ImVec2(xc.x + 3.5f * s, xc.y + 3.5f * s), xcol, 1.3f * s);
                dl->AddLine(ImVec2(xc.x + 3.5f * s, xc.y - 3.5f * s),
                            ImVec2(xc.x - 3.5f * s, xc.y + 3.5f * s), xcol, 1.3f * s);
                if (xhov)
                    k::ShowTooltip("Dismiss");
                if (ws_available) {
                    loop_rects_[kLoopResumePill] = ImVec4(b0.x, b0.y, b0.x + text_w * s, b1.y);
                    loop_rects_[kLoopResumeClose] =
                        ImVec4(screen(bx + text_w + 3.f, kTopY + 3.f).x,
                               screen(bx + text_w + 3.f, kTopY + 3.f).y,
                               screen(bx + text_w + 31.f, kTopY + 31.f).x,
                               screen(bx + text_w + 31.f, kTopY + 31.f).y);
                    loop_items_ += 2;
                }
                if (xclk) {
                    d.send(EditorAction::DismissDemoResume, 0.0);
                    d.bar_resume_dismissed = true;
                }
            }

            // (i) Shortcuts & Anatomy button (28 x 28, right-aligned at x = 1072..1100)
            {
                ImGui::SetCursorScreenPos(screen(info_x, kTopY + 3.f));
                if (ImGui::InvisibleButton("##kara-bar-keys-btn", ImVec2(28.f * s, 28.f * s))) {
                    d.shortcuts_open = !d.shortcuts_open;
                    if (d.shortcuts_open)
                        d.customise_open = false;
                }
                const bool ihov = ImGui::IsItemHovered();
                const ImVec2 imn = ImGui::GetItemRectMin(), imx = ImGui::GetItemRectMax();
                if (d.shortcuts_open)
                    dl->AddRectFilled(imn, imx, t::U32(t::button_default), 4.f * s);
                const ImVec2 ic((imn.x + imx.x) * 0.5f, (imn.y + imx.y) * 0.5f);
                const ImU32 icol = t::U32(ihov || d.shortcuts_open ? t::text_primary : t::text_muted);
                rail_icons::DrawGlyphOps(dl, ic, s, icol, "C 0 0 6.2 c 0 -2.3 0.9 w 1.3 L 0 -0.3 0 3.1");
                if (ihov)
                    k::ShowTooltip("Shortcuts and timeline anatomy");
            }

            const bool show_marks = part_visible(d.bar_hidden_mask, kPartMarks);
            const bool show_cams = part_visible(d.bar_hidden_mask, kPartCams);
            const bool show_kills = part_visible(d.bar_hidden_mask, kPartKills);
            const bool show_side = part_visible(d.bar_hidden_mask, kPartSide);
            const bool show_preview = part_visible(d.bar_hidden_mask, kPartPreview);
            const float kLaneH = std::clamp(d.bar_lane_h, 24.f, 64.f);
            const float kTrackX = kLeftX;
            const float track_end = show_side ? 1078.f : kRightX;
            const float track_w = track_end - kTrackX;

            float cur_y = 54.f;
            const float kMarksY = cur_y;
            const float kMarksH = show_marks ? 18.f : 0.f;
            cur_y += kMarksH;
            const float kRulerY = cur_y;
            constexpr float kRulerH = 20.f;
            cur_y += kRulerH;
            const float kCamsY = cur_y;
            const float kCamsH = show_cams ? kLaneH : 0.f;
            cur_y += kCamsH;
            ::optical_dof::KeyframeTrack odof_keys{};
            post_fx_runtime::panel_optical_dof_keyframes(odof_keys);
            const bool show_dof_lane = odof_keys.count > 0;
            const float kDofY = cur_y;
            const float kDofH = show_dof_lane ? 24.f : 0.f;
            cur_y += kDofH;
            const float kKillsY = cur_y;
            const float kKillsH = show_kills ? kLaneH : 0.f;
            cur_y += kKillsH;
            const float kTimeBottom = cur_y;
            const float kBarY = show_preview ? (cur_y + 12.f) : cur_y;
            constexpr float kBarH = 20.f;
            if (show_preview)
                cur_y = kBarY + kBarH;
            const float kBottomY = cur_y + 12.f;

            const auto cam_vis = visualization_snapshot();
            const char* active_view_id = shot ? "##lite-shot-position" : "##lite-replay-position";
            if (!shot) {
                const auto total = have_info && (info.flags & 2) ? info.total_ticks : -1;
                if (total != lite_replay_total_seen_) {
                    timeline_view_id_ = nullptr;
                    timeline_bar_drag_ = 0;
                    timeline_ruler_scrubbing_ = false;
                    timeline_panning_ = false;
                    lite_replay_total_seen_ = total;
                }
            }
            float span = 1.f;
            auto set_view = [&](float start, float end) {
                const float w = std::clamp(end - start, min_view_span, full_range);
                start = std::clamp(start, range_min, range_max - w);
                timeline_view_start_ = start;
                timeline_view_end_ = std::min(range_max, start + w);
                span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
            };
            if (timeline_view_id_ != active_view_id ||
                timeline_view_end_ <= timeline_view_start_ ||
                timeline_view_start_ < range_min || timeline_view_end_ > range_max) {
                timeline_view_id_ = active_view_id;
                set_view(range_min, range_max);
                transport_scroll_follow_.reset();
            }
            if (timeline_view_request_[1] > timeline_view_request_[0]) {
                set_view(timeline_view_request_[0], timeline_view_request_[1]);
                timeline_view_request_[0] = timeline_view_request_[1] = 0;
            }
            if (!timeline_panning_ && timeline_bar_drag_ == 0 && !timeline_ruler_scrubbing_) {
                const bool tl_playing = shot ? state.playing : (!state.paused || state.playing);
                double rel_t0 = double(timeline_view_start_ - range_min);
                double rel_t1 = double(timeline_view_end_ - range_min);
                if (transport_scroll_follow_.update(tl_playing, double(cursor_val - range_min),
                                                    double(full_range), rel_t0, rel_t1)) {
                    set_view(range_min + float(rel_t0), range_min + float(rel_t1));
                }
            }
            span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
            auto view_of_tick = [&](double tk) -> double {
                return shot ? (tk - (have_info ? double(info.start_tick) : 0.0)) / rate : tk;
            };
            auto x_of = [&](double v) -> float {
                return kTrackX + float((v - double(timeline_view_start_)) / double(span)) * track_w;
            };
            auto tick_of_x = [&](float x) -> double {
                const double v = double(timeline_view_start_) +
                                 double(x - kTrackX) / std::max(1.f, track_w) * double(span);
                return shot ? (have_info ? double(info.start_tick) : 0.0) + v * rate : v;
            };

            rail_track_rect_ =
                ImVec4(o.x + kTrackX * s, o.y + kRulerY * s, o.x + track_end * s, o.y + kTimeBottom * s);

            auto cam_tick_of = [&](int ci) -> double {
                if (!cam_vis || ci < 0 || ci >= int(cam_vis->cameras().size()))
                    return 0.0;
                if (have_info && ci >= int(info.first) &&
                    ci < int(info.first + info.count) &&
                    info.ticks[std::size_t(ci - int(info.first))] > 0) {
                    return double(info.ticks[std::size_t(ci - int(info.first))]);
                }
                return (have_info ? double(info.start_tick) : 0.0) +
                       cam_vis->cameras()[std::size_t(ci)].time * rate;
            };
            auto cam_view_of = [&](int ci) -> double {
                if (!cam_vis || ci < 0 || ci >= int(cam_vis->cameras().size()))
                    return 0.0;
                return shot ? cam_vis->cameras()[std::size_t(ci)].time : cam_tick_of(ci);
            };
            int bar_active_cam = -1;
            if (cam_vis && !cam_vis->cameras().empty()) {
                const double tol = shot ? 0.02 : rate * 0.02;
                for (int ci = 0; ci < int(cam_vis->cameras().size()); ++ci) {
                    if (cam_view_of(ci) <= double(cursor_val) + tol)
                        bar_active_cam = ci;
                }
            }

            if (show_marks && loop_ws_) {
                record_part(kPartMarks, screen(kTrackX, kMarksY), screen(track_end, kMarksY + kMarksH));
                dl->PushClipRect(screen(kTrackX, kMarksY), screen(track_end, kMarksY + kMarksH), true);
                const std::uint32_t mcount = std::min(loop_ws_->marker_count, dw::kMaxMarkers);
                struct VisibleMark {
                    std::uint32_t idx;
                    float x;
                };
                std::vector<VisibleMark> vmarks;
                vmarks.reserve(mcount);
                for (std::uint32_t mi = 0; mi < mcount; ++mi) {
                    const double mv = view_of_tick(double(loop_ws_->markers[mi].tick));
                    const float mx = x_of(mv);
                    if (mx >= kTrackX - 4.f && mx <= track_end - 4.f)
                        vmarks.push_back({mi, mx});
                }
                std::sort(vmarks.begin(), vmarks.end(),
                          [](const VisibleMark& a, const VisibleMark& b) { return a.x < b.x; });
                struct MarkBox {
                    float left;
                    float right;
                };
                std::vector<MarkBox> mboxes;
                mboxes.reserve(vmarks.size());
                for (std::size_t vi = 0; vi < vmarks.size(); ++vi) {
                    const std::uint32_t mi = vmarks[vi].idx;
                    const auto& mk = loop_ws_->markers[mi];
                    const float mx = vmarks[vi].x;
                    const float next_x =
                        (vi + 1 < vmarks.size()) ? vmarks[vi + 1].x : (track_end + 60.f);
                    const float rm = next_x - mx - 24.f;
                    const std::uint32_t rgb =
                        dw::kMarkerRgb[mk.color < dw::kMarkerColors ? mk.color : 0];
                    const ImU32 mcol = rail_theme::U32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);
                    const char* lbl = mk.label[0] ? mk.label : "Mark";
                    const bool show_lbl = rm >= 24.f;
                    char fitted[64]{};
                    float lw = 0.f;
                    if (show_lbl) {
                        const float max_lbl = std::min(rm, track_end - (mx + 8.f) - 4.f);
                        if (max_lbl >= 16.f) {
                            fit_text_ellipsis(lbl, max_lbl, k::Role::Small, fitted, sizeof(fitted));
                            lw = k::TextWidth(fitted, k::Role::Small);
                        }
                    }
                    const bool draw_lbl = fitted[0] != '\0';
                    const float box_left = mx - 5.f;
                    const float box_right = draw_lbl ? (mx + 7.f + lw + 14.f) : (mx + 5.f);
                    mboxes.push_back({box_left, box_right});

                    const float hit_w = std::max(12.f, box_right - box_left);
                    ImGui::SetCursorScreenPos(screen(box_left, kMarksY));
                    char mid[40];
                    std::snprintf(mid, sizeof(mid), "##kara-mark-%u", mi);
                    const bool mclk = ImGui::InvisibleButton(mid, ImVec2(hit_w * s, kMarksH * s));
                    const bool mhov = ImGui::IsItemHovered();
                    const ImVec2 shield[5]{
                        screen(mx - 4.f, kMarksY + 2.f),
                        screen(mx + 4.f, kMarksY + 2.f),
                        screen(mx + 4.f, kMarksY + 8.f),
                        screen(mx, kMarksY + 11.5f),
                        screen(mx - 4.f, kMarksY + 8.f),
                    };
                    dl->AddConvexPolyFilled(shield, 5, mcol);
                    if (draw_lbl) {
                        k::PaintText(dl, k::Role::Small, fitted, screen(mx + 7.f, kMarksY + 1.f),
                                     13.f, t::U32(mhov ? t::text_primary : t::text_muted));
                        if (mhov && ws_editable) {
                            const float px = mx + 7.f + lw + 4.f;
                            const ImU32 pc = t::U32(t::text_hover);
                            dl->AddLine(screen(px, kMarksY + 11.f), screen(px + 6.f, kMarksY + 5.f),
                                        pc, 1.2f * s);
                            dl->AddCircleFilled(screen(px + 6.5f, kMarksY + 4.5f), 1.0f * s, pc, 8);
                        }
                    }
                    if (mhov) {
                        char mtip[160];
                        std::snprintf(mtip, sizeof(mtip),
                                      "%s \xC2\xB7 Click to seek\nDouble-click or right-click to rename / recolour.",
                                      lbl);
                        k::ShowTooltip(mtip);
                        if ((ImGui::IsMouseDoubleClicked(0) ||
                             (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !d.rmb_hold_suppress_menu)) &&
                            ws_editable) {
                            loop_popup_request_ = true;
                            loop_popup_focus_ = true;
                            loop_popup_tick_ = mk.tick;
                            loop_popup_color_ = mk.color;
                            std::memcpy(loop_popup_label_, mk.label, sizeof(loop_popup_label_));
                        } else if (mclk && !state.playing && !state.attach_preview) {
                            d.send(EditorAction::SeekReplayTick, double(mk.tick));
                        }
                    }
                }
                if (loop_complete) {
                    const float xi_raw = x_of(view_of_tick(double(loop_in)));
                    const float xo_raw = x_of(view_of_tick(double(loop_out)));
                    if (xo_raw >= kTrackX && xi_raw <= track_end) {
                        const float ci = std::clamp(xi_raw, kTrackX, track_end);
                        const float co = std::clamp(xo_raw, kTrackX, track_end);
                        char dtxt[32];
                        std::snprintf(dtxt, sizeof(dtxt), "%.1f s",
                                      double(loop_out - loop_in) / rate);
                        const float w = k::TextWidth(dtxt, k::Role::Small);
                        const float center = (ci + co) * 0.5f - w * 0.5f;
                        auto is_free = [&](float x) {
                            if (x < kTrackX || x + w > track_end)
                                return false;
                            for (const auto& mb : mboxes) {
                                if (!(x + w + 6.f <= mb.left || x >= mb.right + 6.f))
                                    return false;
                            }
                            return true;
                        };
                        bool found = false;
                        float best_x = center;
                        float best_dist = 1e9f;
                        auto consider = [&](float x) {
                            const float dist = std::abs(x - center);
                            if (dist < 70.f && is_free(x) && (!found || dist < best_dist)) {
                                found = true;
                                best_x = x;
                                best_dist = dist;
                            }
                        };
                        consider(center);
                        for (const auto& mb : mboxes) {
                            consider(mb.left - 6.f - w);
                            consider(mb.right + 6.f);
                        }
                        if (found)
                            k::PaintText(dl, k::Role::Small, dtxt, screen(best_x, kMarksY + 1.f),
                                         13.f, t::U32(t::text_muted));
                    }
                }
                dl->PopClipRect();
            }

            if (loop_drag_ && !ws_editable)
                loop_drag_ = 0;
            bool grip_hovered = false;
            if (ws_available && !stage) {
                for (int which = 1; which <= 2; ++which) {
                    const bool has_pt = which == 1 ? has_in : has_out;
                    if (!has_pt)
                        continue;
                    const std::int64_t pt = which == 1 ? loop_in : loop_out;
                    const float gx = x_of(view_of_tick(double(pt)));
                    if (gx < kTrackX - 4.f || gx > track_end + 4.f)
                        continue;
                    const ImVec2 g0 = screen(gx - 6.f, kRulerY);
                    ImGui::SetCursorScreenPos(g0);
                    ImGui::InvisibleButton(which == 1 ? "##kara-gi" : "##kara-go",
                                           ImVec2(12.f * s, kRulerH * s));
                    const bool ghov = ImGui::IsItemHovered();
                    grip_hovered |= ghov;
                    loop_rects_[which == 1 ? kLoopInHandle : kLoopOutHandle] =
                        ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                               ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                    if (ghov)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (ImGui::IsItemActivated() && ws_editable) {
                        loop_drag_ = which;
                        loop_drag_tick_ = pt;
                    }
                    if (loop_drag_ == which) {
                        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                            loop_drag_ = 0;
                        } else if (ImGui::IsMouseDown(0)) {
                            const float mx_d = std::clamp((io.MousePos.x - o.x) / s, kTrackX, track_end);
                            const std::int64_t raw_tk = std::llround(tick_of_x(mx_d));
                            loop_drag_tick_ =
                                which == 1
                                    ? dw::clamp_drag_in(raw_tk, has_out, loop_out, min_tick, max_tick)
                                    : dw::clamp_drag_out(raw_tk, has_in, loop_in, min_tick, max_tick);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        } else {
                            const std::int64_t ni = which == 1 ? loop_drag_tick_ : loop_in;
                            const std::int64_t no = which == 2 ? loop_drag_tick_ : loop_out;
                            loop_drag_ = 0;
                            if (has_in && has_out) {
                                d.send_pose(EditorAction::SetLoopRange, 0.0, {double(ni), double(no)});
                            } else {
                                d.send(which == 1 ? EditorAction::SetLoopIn : EditorAction::SetLoopOut,
                                       double(which == 1 ? ni : no));
                            }
                        }
                    } else if (ghov) {
                        k::ShowTooltip(which == 1 ? "Drag to move In" : "Drag to move Out");
                    }
                }
            }

            ImGui::SetCursorScreenPos(screen(kTrackX, kRulerY));
            ImGui::InvisibleButton("##rail-ruler", ImVec2(track_w * s, kRulerH * s),
                                   ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
            const bool ruler_hovered = ImGui::IsItemHovered();
            if (ruler_hovered)
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            if (ruler_hovered && track_ready && !timeline_bar_drag_ && !grip_hovered)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ruler_hovered && !track_ready) {
                if (state.attach_preview) {
                    char stop_key[32]{}, tip[160]{};
                    action_key_label(EditorAction::Stop, stop_key, sizeof(stop_key));
                    if (stop_key[0])
                        std::snprintf(tip, sizeof(tip),
                                      "Timeline locked during Bone Attach preview \xC2\xB7 Click "
                                      "Stop / restore or press %s to scrub",
                                      stop_key);
                    else
                        std::snprintf(tip, sizeof(tip),
                                      "Timeline locked during Bone Attach preview \xC2\xB7 Click "
                                      "Stop / restore to scrub");
                    k::ShowTooltip(tip);
                } else if (state.playing) {
                    k::ShowTooltip(
                        "Timeline locked during playback \xC2\xB7 Click Stop cinematic to scrub");
                } else if (shot && state.camera_count == 0) {
                    k::ShowTooltip("Add a camera to scrub Shot time");
                }
            }
            if (ruler_hovered && ImGui::IsMouseDoubleClicked(0)) {
                timeline_ruler_scrubbing_ = false;
                set_view(range_min, range_max);
            } else if (ruler_hovered && track_ready && !timeline_bar_drag_ && !grip_hovered &&
                       ImGui::IsMouseClicked(0)) {
                timeline_ruler_scrub_origin_ = cursor_val;
                timeline_ruler_scrubbing_ = true;
            }
            if (ruler_hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                !timeline_panning_ && !d.rmb_hold_suppress_menu && !stage)
                ImGui::OpenPopup("##kara-range-menu");
            if (rail_kit::BeginPopupMenu("##kara-range-menu")) {
                ImGui::TextDisabled("In and Out");
                ImGui::Separator();
                if (ImGui::MenuItem("Zoom to In and Out", "Z", false, loop_complete))
                    set_view(float(view_of_tick(double(loop_in))),
                             float(view_of_tick(double(loop_out))));
                const bool have_cam_span =
                    cam_vis && cam_vis->cameras().size() >= 2 && have_info && have_rate;
                char match_lbl[48];
                std::snprintf(match_lbl, sizeof(match_lbl), "Match to cameras 1\xE2\x80\x93%zu",
                              cam_vis ? cam_vis->cameras().size() : 0u);
                if (ImGui::MenuItem(match_lbl, nullptr, false, have_cam_span && ws_editable)) {
                    const double t0 = cam_tick_of(0);
                    const double t1 = cam_tick_of(int(cam_vis->cameras().size()) - 1);
                    d.send_pose(EditorAction::SetLoopRange, 0.0, {std::max(double(min_tick), t0), std::min(double(max_tick), std::max(t0 + 16.0, t1))});
                }
                char loop_toggle_key[32]{}, loop_clear_key[32]{};
                replay_key_label(ReplayKey::LoopToggle, loop_toggle_key, sizeof(loop_toggle_key));
                replay_key_label(ReplayKey::LoopClear, loop_clear_key, sizeof(loop_clear_key));
                if (ImGui::MenuItem("Loop In to Out", loop_toggle_key[0] ? loop_toggle_key : nullptr,
                                    loop_on, loop_complete && ws_editable))
                    d.send(EditorAction::ToggleLoopRegion, 2.0);
                if (ImGui::MenuItem("Clear In and Out", loop_clear_key[0] ? loop_clear_key : nullptr,
                                    false, (has_in || has_out) && ws_editable))
                    d.send(EditorAction::ClearLoopRegion, 0.0);
                rail_kit::EndPopupMenu();
            }

            if (timeline_ruler_scrubbing_) {
                if (!track_ready || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    if (shot)
                        lite_shot_time_ =
                            std::clamp(timeline_ruler_scrub_origin_, 0.f, float(state.duration));
                    else
                        lite_replay_cursor_ = std::max(
                            min_tick, std::int64_t(std::nearbyint(timeline_ruler_scrub_origin_)));
                    timeline_ruler_scrubbing_ = false;
                } else {
                    const float cur_span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
                    const float frac = std::clamp(
                        (io.MousePos.x - (o.x + kTrackX * s)) / std::max(1.f, track_w * s), 0.f, 1.f);
                    const float v = std::clamp(timeline_view_start_ + frac * cur_span, range_min,
                                               range_max);
                    if (shot)
                        lite_shot_time_ = std::clamp(v, 0.f, float(state.duration));
                    else
                        lite_replay_cursor_ = std::max(min_tick, std::int64_t(std::nearbyint(v)));
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (ImGui::IsMouseReleased(0) || !ImGui::IsMouseDown(0)) {
                        timeline_ruler_scrubbing_ = false;
                        if (shot) {
                            d.send(EditorAction::SeekShot, double(lite_shot_time_));
                        } else if (!stage &&
                                   valid_lite_seek_tick(double(lite_replay_cursor_), info.total_ticks)) {
                            d.send(EditorAction::SeekReplayTick, double(lite_replay_cursor_));
                        }
                    }
                }
            }
            constexpr float kPreviewThumbMin = 28.f, kPreviewHandleHit = 12.f;
            auto preview_thumb_of = [&](float& tx0, float& tx1) {
                tx0 = kTrackX + ((timeline_view_start_ - range_min) / full_range) * track_w;
                tx1 = kTrackX + ((timeline_view_end_ - range_min) / full_range) * track_w;
                if (tx1 - tx0 < kPreviewThumbMin) {
                    const float mid = std::clamp((tx0 + tx1) * 0.5f,
                                                 kTrackX + kPreviewThumbMin * 0.5f,
                                                 track_end - kPreviewThumbMin * 0.5f);
                    tx0 = mid - kPreviewThumbMin * 0.5f;
                    tx1 = mid + kPreviewThumbMin * 0.5f;
                }
            };
            bool bar_hovered = false;
            int bar_part = 0;
            if (show_preview) {
                ImGui::SetCursorScreenPos(screen(kTrackX, kBarY));
                ImGui::InvisibleButton("##rail-zoom-bar", ImVec2(track_w * s, kBarH * s));
                bar_hovered = ImGui::IsItemHovered();
                if (bar_hovered)
                    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
                float tx0 = 0.f, tx1 = 0.f;
                preview_thumb_of(tx0, tx1);
                const float mx_d = (io.MousePos.x - o.x) / s;
                if (bar_hovered) {
                    if (mx_d >= tx0 - 4.f && mx_d <= tx0 + kPreviewHandleHit)
                        bar_part = 2;
                    else if (mx_d >= tx1 - kPreviewHandleHit && mx_d <= tx1 + 4.f)
                        bar_part = 3;
                    else if (mx_d > tx0 + kPreviewHandleHit && mx_d < tx1 - kPreviewHandleHit)
                        bar_part = 1;
                }
                if (bar_hovered && ImGui::IsMouseDoubleClicked(0)) {
                    timeline_bar_drag_ = 0;
                    set_view(range_min, range_max);
                } else if (bar_hovered && ImGui::IsMouseClicked(0)) {
                    timeline_bar_cancel_start_ = timeline_view_start_;
                    timeline_bar_cancel_end_ = timeline_view_end_;
                    if (bar_part == 0) {
                        const float cur_span = timeline_view_end_ - timeline_view_start_;
                        const float target =
                            range_min + std::clamp((mx_d - kTrackX) / track_w, 0.f, 1.f) * full_range;
                        set_view(target - cur_span * 0.5f, target + cur_span * 0.5f);
                        timeline_bar_drag_ = 1;
                    } else {
                        timeline_bar_drag_ = bar_part;
                    }
                    timeline_bar_press_x_ = mx_d;
                    timeline_bar_start_ = timeline_view_start_;
                    timeline_bar_end_ = timeline_view_end_;
                }
                if (timeline_bar_drag_ != 0) {
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        set_view(timeline_bar_cancel_start_, timeline_bar_cancel_end_);
                        timeline_bar_drag_ = 0;
                    } else if (ImGui::IsMouseDown(0)) {
                        const float delta = (mx_d - timeline_bar_press_x_) / track_w * full_range;
                        if (timeline_bar_drag_ == 1) {
                            const float w = timeline_bar_end_ - timeline_bar_start_;
                            set_view(timeline_bar_start_ + delta, timeline_bar_start_ + delta + w);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                        } else if (timeline_bar_drag_ == 2) {
                            set_view(std::clamp(timeline_bar_start_ + delta, range_min,
                                                timeline_bar_end_ - min_view_span),
                                     timeline_bar_end_);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        } else if (timeline_bar_drag_ == 3) {
                            set_view(timeline_bar_start_,
                                     std::clamp(timeline_bar_end_ + delta,
                                                timeline_bar_start_ + min_view_span, range_max));
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        }
                    } else {
                        timeline_bar_drag_ = 0;
                    }
                } else if (bar_hovered) {
                    ImGui::SetMouseCursor(bar_part >= 2 ? ImGuiMouseCursor_ResizeEW
                                                        : ImGuiMouseCursor_Hand);
                }
            }

            const bool over_time_area =
                ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                io.MousePos.x >= o.x + kTrackX * s && io.MousePos.x <= o.x + track_end * s &&
                io.MousePos.y >= o.y + kRulerY * s && io.MousePos.y <= o.y + kTimeBottom * s;
            if ((over_time_area || bar_hovered) && (io.MouseWheel != 0.f || io.MouseWheelH != 0.f) &&
                !timeline_bar_drag_) {
                const ImGuiID wheel_owner = ImGui::GetID("##rail-timeline-wheel");
                ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, wheel_owner);
                ImGui::SetKeyOwner(ImGuiKey_MouseWheelX, wheel_owner);
                if (ImGui::GetKeyData(ImGuiMod_Alt)->Down)
                    ImGui::SetKeyOwner(ImGuiMod_Alt, wheel_owner, ImGuiInputFlags_LockUntilRelease);
                if (io.MouseWheel != 0.f) {
                    const float cur_span = span;
                    if (io.KeyShift) {
                        const float shift = -io.MouseWheel * cur_span * 0.1f;
                        set_view(timeline_view_start_ + shift, timeline_view_end_ + shift);
                    } else {
                        const float frac = std::clamp(
                            (io.MousePos.x - (o.x + kTrackX * s)) / std::max(1.f, track_w * s),
                            0.f, 1.f);
                        const float pivot = timeline_view_start_ + frac * cur_span;
                        const float next_span = std::clamp(
                            cur_span * std::pow(.85f, io.MouseWheel), min_view_span, full_range);
                        set_view(pivot - frac * next_span, pivot - frac * next_span + next_span);
                    }
                }
                if (io.MouseWheelH != 0.f) {
                    const float shift = -io.MouseWheelH * span * 0.1f;
                    set_view(timeline_view_start_ + shift, timeline_view_end_ + shift);
                }
            }
            if (over_time_area &&
                (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.f) ||
                 ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) &&
                !timeline_panning_ && (timeline_view_end_ - timeline_view_start_) < full_range) {
                timeline_panning_ = true;
                timeline_pan_anchor_ = io.MousePos.x;
                timeline_pan_start_ = timeline_view_start_;
                timeline_pan_end_ = timeline_view_end_;
            }
            if (timeline_panning_) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                    ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                    const float pan_span = timeline_pan_end_ - timeline_pan_start_;
                    const float shift =
                        -(io.MousePos.x - timeline_pan_anchor_) / std::max(1.f, track_w * s) *
                        pan_span;
                    set_view(timeline_pan_start_ + shift, timeline_pan_start_ + shift + pan_span);
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                } else {
                    timeline_panning_ = false;
                }
            }

            dl->AddRectFilled(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH),
                              rail_theme::U32(23, 23, 23, 255));
            dl->AddLine(screen(kTrackX, kRulerY + kRulerH), screen(track_end, kRulerY + kRulerH),
                        t::U32(t::border_default), s);
            dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH), true);
            if (loop_complete) {
                const float xi = std::max(kTrackX, x_of(view_of_tick(double(loop_in))));
                const float xo = std::min(track_end, x_of(view_of_tick(double(loop_out))));
                if (xo > xi)
                    dl->AddRectFilled(screen(xi, kRulerY), screen(xo, kRulerY + kRulerH),
                                      rail_theme::U32(47, 92, 183, loop_on ? 128 : 96));
            }
            // Kara seconds-based STEPS ruler (00:00, 05:00, 10:00... with 5 px label offset).
            double major_sec = 60.0, minor_sec = 15.0;
            const double sec_span = shot ? double(span) : double(span) / rate;
            kara_ruler_step(double(track_w) / std::max(1e-6, sec_span), !shot, major_sec,
                            minor_sec);
            const double major_step = shot ? major_sec : major_sec * rate;
            const double minor_step = shot ? minor_sec : minor_sec * rate;
            const long long k_min_m =
                std::max(0LL, static_cast<long long>(std::ceil(double(timeline_view_start_) / minor_step)));
            const long long k_max_m =
                static_cast<long long>(std::floor((double(timeline_view_end_) + minor_step * 1e-4) / minor_step));
            for (long long k = k_min_m; k <= k_max_m; ++k) {
                const double t_sec = double(k) * minor_sec;
                const double ratio = t_sec / major_sec;
                const bool is_major = std::abs(ratio - std::round(ratio)) < 1e-4;
                const float x = x_of(double(k) * minor_step);
                if (x >= kTrackX - 1.f && x <= track_end + 1.f) {
                    dl->AddLine(screen(x, kRulerY + kRulerH - (is_major ? 6.f : 3.f)),
                                screen(x, kRulerY + kRulerH),
                                is_major ? rail_theme::U32(93, 93, 93, 255) : rail_theme::U32(55, 55, 55, 255), s);
                }
            }
            const float head_px_d = x_of(double(cursor_val));
            const float in_px_d = has_in ? x_of(view_of_tick(double(loop_in))) : -1e6f;
            const float out_px_d = has_out ? x_of(view_of_tick(double(loop_out))) : -1e6f;
            const long long k_min_M =
                std::max(0LL, static_cast<long long>(std::floor(double(timeline_view_start_) / major_step)));
            const long long k_max_M =
                static_cast<long long>(std::floor((double(timeline_view_end_) + major_step * 1e-4) / major_step));
            float last_label_right = kTrackX - 8.f;
            for (long long k = k_min_M; k <= k_max_M; ++k) {
                const double t_sec = double(k) * major_sec;
                const float x = x_of(double(k) * major_step);
                if (x < kTrackX - 2.f || x > track_end + 2.f)
                    continue;
                char label[32];
                if (shot)
                    std::snprintf(label, sizeof(label), major_sec < 1.0 ? "%.2f s" : "%.0f s",
                                  std::max(0.0, t_sec));
                else
                    format_replay_mmss(std::max(0.0, t_sec), label, sizeof(label));
                const float lw = k::TextWidth(label, k::Role::Small);
                float lx = x + 5.f;
                if (x > track_end - 36.f && x - lw - 5.f >= kTrackX + 4.f)
                    lx = x - lw - 5.f;
                if (k == 0 && head_px_d < kTrackX + 12.f)
                    lx = std::max(lx, head_px_d + 7.f);
                if (has_in && lx < in_px_d + 6.f && lx + lw > in_px_d - 4.f) {
                    if (lx >= in_px_d - 2.f)
                        lx = in_px_d + 6.f;
                    else if (in_px_d - lw - 6.f >= last_label_right + 6.f)
                        lx = in_px_d - lw - 6.f;
                }
                if (has_out && lx < out_px_d + 6.f && lx + lw > out_px_d - 4.f) {
                    if (out_px_d - lw - 6.f >= last_label_right + 6.f)
                        lx = out_px_d - lw - 6.f;
                    else
                        lx = out_px_d + 6.f;
                }
                if (lx >= last_label_right + 6.f && lx + lw <= track_end - 2.f) {
                    k::PaintText(dl, k::Role::Small, label, screen(lx, kRulerY + 3.f), 13.f,
                                 t::U32(t::text_muted));
                    last_label_right = lx + lw;
                }
            }
            if (has_in) {
                const float xi = x_of(view_of_tick(double(loop_in)));
                if (xi >= kTrackX - 2.f && xi <= track_end + 2.f)
                    dl->AddRectFilled(screen(xi - 1.5f, kRulerY),
                                      screen(xi + 1.5f, kRulerY + kRulerH),
                                      t::U32(loop_drag_ == 1 ? t::text_primary : t::pin_kill), s);
            }
            if (has_out) {
                const float xo = x_of(view_of_tick(double(loop_out)));
                if (xo >= kTrackX - 2.f && xo <= track_end + 2.f)
                    dl->AddRectFilled(screen(xo - 1.5f, kRulerY),
                                      screen(xo + 1.5f, kRulerY + kRulerH),
                                      t::U32(loop_drag_ == 2 ? t::text_primary : t::pin_kill), s);
            }
            dl->PopClipRect();

            const float up_extra = std::max(0.f, kLaneH - 32.f);
            if (show_cams) {
                record_part(kPartCams, screen(kTrackX, kCamsY), screen(track_end, kCamsY + kCamsH));
                dl->AddLine(screen(kTrackX, kCamsY + kCamsH), screen(track_end, kCamsY + kCamsH),
                            t::U32(t::border_default), s);
                if (loop_complete) {
                    const float xi = std::max(kTrackX, x_of(view_of_tick(double(loop_in))));
                    const float xo = std::min(track_end, x_of(view_of_tick(double(loop_out))));
                    if (xo > xi)
                        dl->AddRectFilled(screen(xi, kCamsY), screen(xo, kCamsY + kCamsH),
                                          rail_theme::U32(47, 92, 183, loop_on ? 24 : 14));
                }
                if (cam_vis && !cam_vis->cameras().empty() && span > 0) {
                    const auto& cams = cam_vis->cameras();
                    const int n_cams = int(cams.size());
                    const float dt_c = std::clamp(io.DeltaTime, 0.f, 0.033f);
                    for (int ci = 0; ci < std::min(n_cams, 64); ++ci) {
                        const float goal = (ci == bar_active_cam) ? 1.f : 0.f;
                        if (reduced_motion_ || dt_c <= 0.f) {
                            d.cam_chip_on[ci] = goal;
                            d.cam_chip_vel[ci] = 0.f;
                        } else {
                            const float diff = goal - d.cam_chip_on[ci];
                            if (std::abs(diff) > 0.004f || std::abs(d.cam_chip_vel[ci]) > 0.04f) {
                                constexpr float w_c = 22.f;
                                d.cam_chip_vel[ci] +=
                                    (diff * w_c * w_c - 2.f * w_c * d.cam_chip_vel[ci]) * dt_c;
                                d.cam_chip_on[ci] += d.cam_chip_vel[ci] * dt_c;
                            } else {
                                d.cam_chip_on[ci] = goal;
                                d.cam_chip_vel[ci] = 0.f;
                            }
                        }
                    }
                    struct Chip {
                        int idx;
                        float true_x;
                        float draw_x;
                        float w;
                        float on;
                        float tw;
                    };
                    std::vector<Chip> chips;
                    const std::size_t cnt = std::size_t(n_cams);
                    chips.reserve(cnt);
                    std::vector<float> raw_x(cnt), widths(cnt), weights(cnt), placed(cnt);
                    for (int ci = 0; ci < n_cams; ++ci) {
                        const float cx = x_of(cam_view_of(ci));
                        char num_txt[12];
                        std::snprintf(num_txt, sizeof(num_txt), "%d", ci + 1);
                        const float tw = k::TextWidth(num_txt, k::Role::Small);
                        const float on =
                            ci < 64 ? std::clamp(d.cam_chip_on[ci], 0.f, 1.f)
                                    : (ci == bar_active_cam ? 1.f : 0.f);
                        const float base_w =
                            18.f + up_extra * 0.2f + (18.f - up_extra * 0.06f) * on;
                        const float cw = std::max(base_w, tw + (on > 0.35f ? 22.f : 10.f));
                        chips.push_back({ci, cx, cx, cw, on, tw});
                        raw_x[std::size_t(ci)] = cx;
                        widths[std::size_t(ci)] = cw;
                        weights[std::size_t(ci)] = 1.f + 3.f * on;
                    }
                    k::SolvePavaChips(raw_x.data(), widths.data(), weights.data(), placed.data(),
                                      std::size_t(n_cams));
                    for (int ci = 0; ci < n_cams; ++ci)
                        chips[std::size_t(ci)].draw_x = placed[std::size_t(ci)];
                    dl->PushClipRect(screen(kTrackX, kCamsY), screen(track_end, kCamsY + kCamsH), true);
                    int hovered_cam = -1;
                    auto lerp_u32 = [](ImU32 a, ImU32 b, float t_v) -> ImU32 {
                        const float u = std::clamp(t_v, 0.f, 1.f);
                        const auto ch = [&](int shift) -> int {
                            const float ca = float((a >> shift) & 0xFFu);
                            const float cb = float((b >> shift) & 0xFFu);
                            return std::clamp(int(std::lround(ca + (cb - ca) * u)), 0, 255);
                        };
                        return IM_COL32(ch(0), ch(8), ch(16), ch(24));
                    };
                    for (const auto& ch : chips) {
                        if (std::abs(ch.draw_x - ch.true_x) > 3.f &&
                            ch.true_x >= kTrackX - 2.f && ch.true_x <= track_end + 2.f) {
                            dl->AddLine(screen(ch.true_x, kCamsY + kCamsH - 4.f),
                                        screen(ch.true_x, kCamsY + kCamsH),
                                        rail_theme::U32(139, 139, 147, 255), s);
                        }
                        if (ch.draw_x + ch.w * 0.5f < kTrackX - 8.f ||
                            ch.draw_x - ch.w * 0.5f > track_end + 8.f)
                            continue;
                        const float chip_h =
                            std::min(kCamsH - 4.f, (18.f + 2.f * ch.on) + up_extra * 0.36f);
                        const float chip_y0 = kCamsY + (kCamsH - chip_h) * 0.5f;
                        const ImVec2 mn = screen(ch.draw_x - ch.w * 0.5f, chip_y0);
                        const ImVec2 mx = screen(ch.draw_x + ch.w * 0.5f, chip_y0 + chip_h);
                        const bool chov =
                            ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            io.MousePos.x >= mn.x && io.MousePos.x <= mx.x &&
                            io.MousePos.y >= mn.y && io.MousePos.y <= mx.y;
                        if (chov)
                            hovered_cam = ch.idx;
                        const ImU32 idle_fill =
                            t::U32(chov ? t::button_default : t::bg_field_soft);
                        const ImU32 idle_rim =
                            t::U32(chov ? t::text_muted : t::check_on_rim);
                        const ImU32 idle_txt =
                            t::U32(chov ? t::text_primary : t::text_muted);
                        const ImU32 fill = lerp_u32(idle_fill, t::U32(t::playhead), ch.on);
                        const ImU32 rim = lerp_u32(idle_rim, t::U32(t::playhead), ch.on);
                        const ImU32 txt = lerp_u32(idle_txt, t::U32(t::bg_surface), ch.on);
                        dl->AddRectFilled(mn, mx, fill, 4.f * s);
                        dl->AddRect(mn, mx, rim, 4.f * s, 0, s);
                        char num_txt[12];
                        std::snprintf(num_txt, sizeof(num_txt), "%d", ch.idx + 1);
                        if (ch.on > 0.35f) {
                            const float icon_w = 11.f;
                            const float gap = 3.f;
                            const float total_w = icon_w + gap + ch.tw;
                            const float start_x = mn.x + (ch.w - total_w) * 0.5f * s;
                            const float icon_cx = start_x + icon_w * 0.5f * s;
                            const float icon_cy = (mn.y + mx.y) * 0.5f;
                            draw_mini_cam_icon(dl, ImVec2(icon_cx, icon_cy), s * 0.85f, txt);
                            k::PaintText(dl, k::Role::Small, num_txt,
                                         ImVec2(start_x + (icon_w + gap) * s,
                                                mn.y + (chip_h - 13.f) * 0.5f * s),
                                         13.f, txt);
                        } else {
                            k::PaintText(dl, k::Role::Small, num_txt,
                                         ImVec2(mn.x + (ch.w - ch.tw) * 0.5f * s,
                                                mn.y + (chip_h - 13.f) * 0.5f * s),
                                         13.f, txt);
                        }
                    }
                    dl->PopClipRect();
                    if (replay_cam_drag_.armed || replay_cam_drag_.dragging) {
                        const bool drag_valid =
                            !state.playing && !state.attach_preview && !state.busy &&
                            replay_cam_drag_.index >= 0 && replay_cam_drag_.index < n_cams &&
                            (!have_info || replay_cam_drag_.revision == info.revision);
                        if (!drag_valid || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                            replay_cam_drag_ = ReplayCamDrag{};
                        } else if (ImGui::IsMouseDown(0)) {
                            if (!replay_cam_drag_.dragging &&
                                std::abs(io.MousePos.x - replay_cam_drag_.origin_x) > 4.f * s) {
                                replay_cam_drag_.dragging = true;
                            }
                            if (replay_cam_drag_.dragging) {
                                const float mx_d =
                                    std::clamp((io.MousePos.x - o.x) / s, kTrackX, track_end);
                                double target_tk = std::round(tick_of_x(mx_d));
                                const double hi_tk =
                                    (have_info && (info.flags & kLiteFlagTotalTicks) &&
                                     info.total_ticks > 0)
                                        ? double(info.total_ticks - 1)
                                        : (shot ? std::max(double(timeline_view_end_), 1.0) * rate
                                                : 2147483647.0);
                                target_tk = std::clamp(target_tk, 0.0, hi_tk);
                                replay_cam_drag_.draft_tick = target_tk;
                                const float gx =
                                    std::clamp(x_of(view_of_tick(target_tk)), kTrackX, track_end);
                                dl->AddLine(screen(gx, kRulerY), screen(gx, kCamsY + kCamsH),
                                            t::U32(t::accent_default), std::max(1.5f, 1.5f * s));
                                const float gw = 26.f;
                                const float gh = std::min(kCamsH - 4.f, 20.f + up_extra * 0.36f);
                                const float gy0 = kCamsY + (kCamsH - gh) * 0.5f;
                                dl->AddRectFilled(screen(gx - gw * 0.5f, gy0),
                                                  screen(gx + gw * 0.5f, gy0 + gh),
                                                  t::U32(t::accent_default), 4.f * s);
                                char dnum[12];
                                std::snprintf(dnum, sizeof(dnum), "%d",
                                              replay_cam_drag_.index + 1);
                                const float dtw = k::TextWidth(dnum, k::Role::Small);
                                k::PaintText(dl, k::Role::Small, dnum,
                                             screen(gx - dtw * 0.5f, gy0 + (gh - 13.f) * 0.5f),
                                             13.f, t::U32(t::text_primary));
                                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                                const double draft_t =
                                    (have_info && (info.flags & kLiteFlagStartTick))
                                        ? (target_tk - double(info.start_tick)) / rate
                                        : target_tk / rate;
                                char dtip[112];
                                std::snprintf(dtip, sizeof(dtip),
                                              "Camera %d \xC2\xB7 Move to tick %.0f (%.2f s)",
                                              replay_cam_drag_.index + 1, target_tk, draft_t);
                                k::ShowTooltip(dtip);
                            }
                        } else {
                            const int idx = replay_cam_drag_.index;
                            const bool was_drag = replay_cam_drag_.dragging;
                            const double dst_tk = replay_cam_drag_.draft_tick;
                            const double orig_tk = replay_cam_drag_.origin_tick;
                            const double orig_t = replay_cam_drag_.origin_time;
                            const std::uint32_t rev = replay_cam_drag_.revision;
                            replay_cam_drag_ = ReplayCamDrag{};
                            if (was_drag && std::abs(dst_tk - orig_tk) >= 1.0 && rev != 0) {
                                const double new_t =
                                    (have_info && (info.flags & kLiteFlagStartTick))
                                        ? (dst_tk - double(info.start_tick)) / rate
                                        : std::max(0.0, dst_tk / rate);
                                d.send_pose(EditorAction::SetCameraTime, double(idx),
                                            {double(rev), new_t, (!shot ? 1.0 : 0.0), orig_t,
                                             kEditorFullShotCameraTarget, 0.0, 0.0});
                            } else if (!was_drag) {
                                const double target_tick = cam_tick_of(idx);
                                d.send(EditorAction::SelectCamera, double(idx));
                                if (!shot && valid_lite_seek_tick(target_tick, info.total_ticks))
                                    d.send(EditorAction::SeekReplayTick, target_tick);
                            }
                        }
                    } else if (hovered_cam >= 0) {
                        char ctip[128];
                        std::snprintf(
                            ctip, sizeof(ctip),
                            "Camera %d \xC2\xB7 %.2f s\nClick to jump \xC2\xB7 Drag to move \xC2\xB7 Right-click for options",
                            hovered_cam + 1, cams[std::size_t(hovered_cam)].time);
                        k::ShowTooltip(ctip);
                        if (!state.playing && !state.attach_preview && !state.busy &&
                            ImGui::IsMouseClicked(0)) {
                            replay_cam_drag_ = ReplayCamDrag{};
                            replay_cam_drag_.armed = true;
                            replay_cam_drag_.index = hovered_cam;
                            replay_cam_drag_.origin_x = io.MousePos.x;
                            replay_cam_drag_.origin_tick = cam_tick_of(hovered_cam);
                            replay_cam_drag_.draft_tick = replay_cam_drag_.origin_tick;
                            replay_cam_drag_.origin_time = cams[std::size_t(hovered_cam)].time;
                            replay_cam_drag_.revision = have_info ? info.revision : 0u;
                        }
                        if (!state.playing && !state.attach_preview && !state.busy &&
                            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                            replay_cam_menu_index_ = hovered_cam;
                            replay_cam_menu_time_ = cams[std::size_t(hovered_cam)].time;
                            replay_cam_menu_tick_ = cam_tick_of(hovered_cam);
                            replay_cam_menu_rev_ = have_info ? info.revision : 0u;
                            ImGui::OpenPopup("##replay-cam-chip-menu");
                        }
                    }
                    if (k::BeginPopupMenu("##replay-cam-chip-menu")) {
                        const int idx = replay_cam_menu_index_;
                        const bool valid_idx =
                            idx >= 0 && idx < n_cams && replay_cam_menu_rev_ != 0 &&
                            (!have_info || replay_cam_menu_rev_ == info.revision);
                        char hdr[64];
                        std::snprintf(hdr, sizeof(hdr), "Camera %02d \xC2\xB7 %.2f s", idx + 1,
                                      replay_cam_menu_time_);
                        ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
                        ImGui::TextUnformatted(hdr);
                        ImGui::PopStyleColor();
                        ImGui::Separator();
                        if (ImGui::MenuItem("View camera", nullptr, false, valid_idx)) {
                            d.send(EditorAction::SelectView, double(idx));
                            if (!shot &&
                                valid_lite_seek_tick(replay_cam_menu_tick_, info.total_ticks))
                                d.send(EditorAction::SeekReplayTick, replay_cam_menu_tick_);
                        }
                        if (ImGui::MenuItem("Replace with current view", nullptr, false,
                                            valid_idx)) {
                            d.send_pose(EditorAction::SelectCamera, double(idx),
                                        {double(replay_cam_menu_rev_), 0.0, 1.0,
                                         replay_cam_menu_time_, kEditorFullShotCameraTarget, 0.0,
                                         0.0});
                            d.send(EditorAction::Replace);
                        }
                        if (ImGui::MenuItem("Replace & move here", nullptr, false, valid_idx)) {
                            d.send_pose(EditorAction::SelectCamera, double(idx),
                                        {double(replay_cam_menu_rev_), 0.0, 1.0,
                                         replay_cam_menu_time_, kEditorFullShotCameraTarget, 0.0,
                                         0.0});
                            d.send(EditorAction::ReplaceTime);
                        }
                        ImGui::Separator();
                        ImGui::PushStyleColor(ImGuiCol_Text, t::danger);
                        if (ImGui::MenuItem("Delete camera", nullptr, false, valid_idx)) {
                            d.send_pose(EditorAction::DeleteCamera, double(idx),
                                        {double(replay_cam_menu_rev_), 0.0, 0.0,
                                         replay_cam_menu_time_, kEditorFullShotCameraTarget, 0.0,
                                         0.0});
                        }
                        ImGui::PopStyleColor();
                        k::EndPopupMenu();
                    }
                }
            }

            if (show_dof_lane && span > 0) {
                dl->AddLine(screen(kTrackX, kDofY + kDofH), screen(track_end, kDofY + kDofH),
                            t::U32(t::border_default), s);
                if (loop_complete) {
                    const float xi = std::max(kTrackX, x_of(view_of_tick(double(loop_in))));
                    const float xo = std::min(track_end, x_of(view_of_tick(double(loop_out))));
                    if (xo > xi)
                        dl->AddRectFilled(screen(xi, kDofY), screen(xo, kDofY + kDofH),
                                          rail_theme::U32(47, 92, 183, loop_on ? 24 : 14));
                }
                const float dof_cy = kDofY + kDofH * 0.5f;
                // Anchor Optical DOF shot times to the exact Replay shot start tick so
                // diamonds line up directly beneath the Replay camera chips.
                const double shot_base_tick =
                    (cam_vis && !cam_vis->cameras().empty())
                        ? (cam_tick_of(0) - cam_vis->cameras()[0].time * rate)
                        : ((have_info && (info.flags & kLiteFlagStartTick))
                               ? double(info.start_tick)
                               : 0.0);
                auto dof_view_of = [&](double t_s) -> double {
                    return shot ? t_s : (shot_base_tick + t_s * rate);
                };
                auto dof_time_of_x = [&](float x_d) -> double {
                    const double v = double(timeline_view_start_) +
                                     double(x_d - kTrackX) / std::max(1.f, track_w) * double(span);
                    if (shot)
                        return std::max(0.0, v);
                    return std::max(0.0, (v - shot_base_tick) / rate);
                };
                bool left_tag_clear = true;
                for (std::uint32_t di = 0; di < odof_keys.count; ++di) {
                    const float dx = x_of(dof_view_of(double(odof_keys.keys[di].time_s)));
                    if (dx >= kTrackX - 6.f && dx <= kTrackX + 48.f) {
                        left_tag_clear = false;
                        break;
                    }
                }
                const float tag_x = left_tag_clear ? (kTrackX + 9.f) : (track_end - 36.f);
                rail_icons::DrawGlyphOps(dl, screen(tag_x, dof_cy), s * 0.85f,
                                         t::U32(t::text_dim), "C 0 0 5.2 C 0 0 2.1", 1.1f);
                k::PaintText(dl, k::Role::Small, "DOF",
                             screen(tag_x + 9.f, kDofY + (kDofH - 13.f) * 0.5f), 13.f,
                             t::U32(t::text_dim));
                dl->PushClipRect(screen(kTrackX, kDofY), screen(track_end, kDofY + kDofH), true);
                if (odof_keys.count >= 2) {
                    const float x0 = x_of(dof_view_of(double(odof_keys.keys[0].time_s)));
                    const float x1 =
                        x_of(dof_view_of(double(odof_keys.keys[odof_keys.count - 1].time_s)));
                    if (x1 > x0) {
                        const ImVec4 lcol(t::key_gold.x, t::key_gold.y, t::key_gold.z, 0.35f);
                        dl->AddLine(screen(std::max(kTrackX, x0), dof_cy),
                                    screen(std::min(track_end, x1), dof_cy), t::U32(lcol),
                                    1.5f * s);
                    }
                }
                int hovered_dof = -1;
                float best_dof_d = 9.f * s;
                const ImU32 rim_col = rail_theme::U32(15, 16, 18, 255);
                for (std::uint32_t di = 0; di < odof_keys.count; ++di) {
                    const auto& kf = odof_keys.keys[di];
                    const bool is_drag =
                        replay_dof_drag_.dragging && replay_dof_drag_.index == int(di);
                    const double kt = is_drag ? replay_dof_drag_.draft_time : double(kf.time_s);
                    const float dx = x_of(dof_view_of(kt));
                    if (dx < kTrackX - 8.f || dx > track_end + 8.f)
                        continue;
                    const ImVec2 cc = screen(dx, dof_cy);
                    const bool hov =
                        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                        std::hypot(io.MousePos.x - cc.x, io.MousePos.y - cc.y) <= best_dof_d;
                    if (hov) {
                        best_dof_d = std::hypot(io.MousePos.x - cc.x, io.MousePos.y - cc.y);
                        hovered_dof = int(di);
                    }
                    const float r = (hov || is_drag ? 5.6f : 4.8f) * s;
                    const ImU32 fill =
                        (hov || is_drag) ? t::U32(t::text_primary) : t::U32(t::key_gold);
                    if (kf.easing == ::optical_dof::kEaseHold) {
                        dl->AddRectFilled(ImVec2(cc.x - r * 0.8f, cc.y - r * 0.8f),
                                          ImVec2(cc.x + r * 0.8f, cc.y + r * 0.8f), fill, s);
                        dl->AddRect(ImVec2(cc.x - r * 0.8f, cc.y - r * 0.8f),
                                    ImVec2(cc.x + r * 0.8f, cc.y + r * 0.8f), rim_col, s, 0,
                                    1.4f * s);
                    } else {
                        const ImVec2 pts[4]{ImVec2(cc.x, cc.y - r), ImVec2(cc.x + r, cc.y),
                                            ImVec2(cc.x, cc.y + r), ImVec2(cc.x - r, cc.y)};
                        dl->AddConvexPolyFilled(pts, 4, fill);
                        dl->AddPolyline(pts, 4, rim_col, ImDrawFlags_Closed, 1.4f * s);
                    }
                }
                dl->PopClipRect();

                if (replay_dof_drag_.armed || replay_dof_drag_.dragging) {
                    const bool drag_valid =
                        !state.playing && !state.attach_preview && !state.busy &&
                        replay_dof_drag_.index >= 0 &&
                        std::uint32_t(replay_dof_drag_.index) < odof_keys.count;
                    if (!drag_valid || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        replay_dof_drag_ = ReplayDofDrag{};
                    } else if (ImGui::IsMouseDown(0)) {
                        if (!replay_dof_drag_.dragging &&
                            std::abs(io.MousePos.x - replay_dof_drag_.origin_x) > 4.f * s)
                            replay_dof_drag_.dragging = true;
                        if (replay_dof_drag_.dragging) {
                            const float mx_d =
                                std::clamp((io.MousePos.x - o.x) / s, kTrackX, track_end);
                            const double new_t =
                                std::round(dof_time_of_x(mx_d) * 100.0) / 100.0;
                            replay_dof_drag_.draft_time = std::clamp(new_t, 0.0, 86400.0);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                            char dtip[64];
                            std::snprintf(dtip, sizeof(dtip), "Optical DOF \xC2\xB7 %.2f s",
                                          replay_dof_drag_.draft_time);
                            k::ShowTooltip(dtip);
                        }
                    } else {
                        const bool was_drag = replay_dof_drag_.dragging;
                        const double orig_t = replay_dof_drag_.origin_time;
                        const double dst_t = replay_dof_drag_.draft_time;
                        replay_dof_drag_ = ReplayDofDrag{};
                        if (was_drag && std::abs(dst_t - orig_t) > 1e-4) {
                            d.send_pose(EditorAction::SetWave2PostFx, 16.0,
                                        {16.0, orig_t, dst_t});
                        } else if (!was_drag) {
                            if (shot) {
                                d.send(EditorAction::SeekShot,
                                       std::clamp(orig_t, 0.0, std::max(0.0, state.duration)));
                            } else {
                                const double tk = shot_base_tick + orig_t * rate;
                                if (valid_lite_seek_tick(tk, info.total_ticks))
                                    d.send(EditorAction::SeekReplayTick, tk);
                            }
                        }
                    }
                } else if (hovered_dof >= 0) {
                    const auto& kf = odof_keys.keys[std::size_t(hovered_dof)];
                    static const char* const kDofEaseNames[5]{"Smooth", "Linear", "Ease in",
                                                              "Ease out", "Hold"};
                    const char* ename =
                        kDofEaseNames[kf.easing < ::optical_dof::kEaseCount ? kf.easing : 0];
                    char dtip[176];
                    std::snprintf(
                        dtip, sizeof(dtip),
                        "Optical DOF \xC2\xB7 %.2f s\nFocus %.0f in \xC2\xB7 f/%.1f \xC2\xB7 %.0f mm \xC2\xB7 %.0f px\n%s \xC2\xB7 Click to jump \xC2\xB7 Drag to move \xC2\xB7 Right-click for easing",
                        double(kf.time_s), double(kf.focus_distance), double(kf.aperture_fstop),
                        double(kf.focal_length_mm), double(kf.max_coc_px), ename);
                    k::ShowTooltip(dtip);
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (!state.playing && !state.attach_preview && !state.busy &&
                        ImGui::IsMouseClicked(0)) {
                        replay_dof_drag_ = ReplayDofDrag{};
                        replay_dof_drag_.armed = true;
                        replay_dof_drag_.index = hovered_dof;
                        replay_dof_drag_.origin_x = io.MousePos.x;
                        replay_dof_drag_.origin_time = double(kf.time_s);
                        replay_dof_drag_.draft_time = double(kf.time_s);
                    }
                    if (!state.playing && !state.attach_preview && !state.busy &&
                        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        replay_dof_menu_index_ = hovered_dof;
                        replay_dof_menu_time_ = double(kf.time_s);
                        ImGui::OpenPopup("##replay-dof-chip-menu");
                    }
                }
                if (k::BeginPopupMenu("##replay-dof-chip-menu")) {
                    const int idx = replay_dof_menu_index_;
                    const bool valid_idx =
                        idx >= 0 && std::uint32_t(idx) < odof_keys.count;
                    char hdr[64];
                    std::snprintf(hdr, sizeof(hdr), "Optical DOF \xC2\xB7 %.2f s",
                                  replay_dof_menu_time_);
                    ImGui::PushStyleColor(ImGuiCol_Text, t::text_muted);
                    ImGui::TextUnformatted(hdr);
                    ImGui::PopStyleColor();
                    ImGui::Separator();
                    static const char* const kDofEaseNames[5]{"Smooth", "Linear", "Ease in",
                                                              "Ease out", "Hold"};
                    const int cur_e =
                        valid_idx ? int(odof_keys.keys[std::size_t(idx)].easing) : 0;
                    for (int ei = 0; ei < 5; ++ei) {
                        if (ImGui::MenuItem(kDofEaseNames[ei], nullptr, cur_e == ei, valid_idx))
                            d.send_pose(EditorAction::SetWave2PostFx, 15.0,
                                        {15.0, replay_dof_menu_time_, double(ei)});
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Jump to key", nullptr, false, valid_idx)) {
                        if (shot) {
                            d.send(EditorAction::SeekShot,
                                   std::clamp(replay_dof_menu_time_, 0.0,
                                              std::max(0.0, state.duration)));
                        } else {
                            const double tk = shot_base_tick + replay_dof_menu_time_ * rate;
                            if (valid_lite_seek_tick(tk, info.total_ticks))
                                d.send(EditorAction::SeekReplayTick, tk);
                        }
                    }
                    ImGui::Separator();
                    ImGui::PushStyleColor(ImGuiCol_Text, t::danger);
                    if (ImGui::MenuItem("Delete key", nullptr, false, valid_idx))
                        d.send_pose(EditorAction::SetWave2PostFx, 13.0,
                                    {13.0, replay_dof_menu_time_});
                    if (ImGui::MenuItem("Clear all DOF keys", nullptr, false, true))
                        d.send_pose(EditorAction::SetWave2PostFx, 14.0, {14.0});
                    ImGui::PopStyleColor();
                    k::EndPopupMenu();
                }
            }

            if (show_kills) {
                record_part(kPartKills, screen(kTrackX, kKillsY), screen(track_end, kKillsY + kKillsH));
                dl->AddLine(screen(kTrackX, kKillsY + kKillsH), screen(track_end, kKillsY + kKillsH),
                            t::U32(t::border_default), s);
                if (loop_complete) {
                    const float xi = std::max(kTrackX, x_of(view_of_tick(double(loop_in))));
                    const float xo = std::min(track_end, x_of(view_of_tick(double(loop_out))));
                    if (xo > xi)
                        dl->AddRectFilled(screen(xi, kKillsY), screen(xo, kKillsY + kKillsH),
                                          rail_theme::U32(47, 92, 183, loop_on ? 24 : 14));
                }
                int hovered = -1;
                float nearest = 8.f * s;
                const float pin_h = std::min(kKillsH - 4.f, 20.f + up_extra * 0.625f);
                const float pin_r = (3.f + up_extra * 0.0625f) * s;
                const float pin_w = (2.f + up_extra * 0.03f) * s;
                const float marker_top = o.y + (kKillsY + (kKillsH - pin_h) * 0.5f) * s;
                const float marker_bot = marker_top + pin_h * s;
                const float lane_top = o.y + kKillsY * s;
                const float lane_bot = o.y + (kKillsY + kKillsH) * s;
                if (!stage && kills_ready && span > 0) {
                    dl->PushClipRect(screen(kTrackX, kKillsY), screen(track_end, kKillsY + kKillsH),
                                     true);
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto& ev = events.kills[i];
                        const auto kind = replay_event_kind(ev, replay_player_filter_);
                        if (kind == ReplayEventKind::Hidden)
                            continue;
                        const double tv = view_of_tick(double(ev.tick));
                        if (tv < timeline_view_start_ || tv > timeline_view_end_)
                            continue;
                        const float x = o.x + x_of(tv) * s;
                        const bool is_kill = kind == ReplayEventKind::Kill;
                        const ImU32 color = t::U32(is_kill ? t::pin_kill : t::pin_death);
                        dl->AddLine(ImVec2(x, marker_top), ImVec2(x, marker_bot), color, pin_w);
                        dl->AddCircleFilled(
                            ImVec2(x, is_kill ? (marker_top + pin_r) : (marker_bot - pin_r)), pin_r,
                            color, 14);
                        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            io.MousePos.y >= lane_top && io.MousePos.y <= lane_bot &&
                            std::abs(io.MousePos.x - x) <= nearest) {
                            nearest = std::abs(io.MousePos.x - x);
                            hovered = int(i);
                        }
                    }
                    if (hovered >= 0) {
                        const auto& ev = events.kills[hovered];
                        const bool is_kill =
                            replay_event_kind(ev, replay_player_filter_) == ReplayEventKind::Kill;
                        const float x = o.x + x_of(view_of_tick(double(ev.tick))) * s;
                        dl->AddLine(ImVec2(x, marker_top - s), ImVec2(x, marker_bot + s),
                                    t::U32(t::text_primary), pin_w + s);
                        dl->AddCircleFilled(
                            ImVec2(x, is_kill ? (marker_top + pin_r) : (marker_bot - pin_r)),
                            pin_r + 0.8f * s, t::U32(t::text_primary), 14);
                    }
                    dl->PopClipRect();
                }
                if (hovered >= 0) {
                    const auto& ev = events.kills[hovered];
                    const bool is_kill =
                        replay_event_kind(ev, replay_player_filter_) == ReplayEventKind::Kill;
                    char mmss[20], tip[256];
                    format_replay_mmss(double(ev.tick) / rate, mmss, sizeof(mmss));
                    std::snprintf(tip, sizeof(tip), "%s \xC2\xB7 %s (tick %d)\n%s killed %s\nClick to jump here.",
                                  is_kill ? "Kill" : "Death", mmss, ev.tick,
                                  replay_player_name(events, ev.killer),
                                  replay_player_name(events, ev.victim));
                    k::ShowTooltip(tip);
                    if (!state.playing && !state.attach_preview && ImGui::IsMouseClicked(0))
                        d.send(EditorAction::SeekReplayTick, double(ev.tick));
                }
            }

            {
                const auto ps = editor_phys_shake_config();
                if (ps.knock_count > 0u && span > 0.0f) {
                    static constexpr const char* kKnockNames[3]{"Rattle", "Push", "Jolt"};
                    dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH),
                                     true);
                    int hov_knock = -1;
                    for (std::uint32_t ki = 0;
                         ki < ps.knock_count && ki < phys_shake_wire::kMaxKnocks; ++ki) {
                        const auto& kn = ps.knocks[ki];
                        const double kv =
                            shot ? kn.time
                                 : (have_info ? double(info.start_tick) : 0.0) + kn.time * rate;
                        if (kv < double(timeline_view_start_) || kv > double(timeline_view_end_))
                            continue;
                        const ImVec2 kc = screen(x_of(kv), kRulerY + kRulerH - 4.0f);
                        const float r = 3.2f * s;
                        const ImVec2 pts[4]{ImVec2(kc.x, kc.y - r), ImVec2(kc.x + r, kc.y),
                                            ImVec2(kc.x, kc.y + r), ImVec2(kc.x - r, kc.y)};
                        dl->AddConvexPolyFilled(pts, 4, t::U32(t::key_gold));
                        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            std::hypot(io.MousePos.x - kc.x, io.MousePos.y - kc.y) <= 7.0f * s)
                            hov_knock = int(ki);
                    }
                    dl->PopClipRect();
                    if (hov_knock >= 0) {
                        const auto& kn = ps.knocks[std::size_t(hov_knock)];
                        const unsigned kind_i = std::min<unsigned>(unsigned(kn.kind), 2u);
                        char ktip[64];
                        std::snprintf(ktip, sizeof(ktip), "Knock \xC2\xB7 %s \xC2\xB7 %.2f s",
                                      kKnockNames[kind_i], kn.time);
                        k::ShowTooltip(ktip);
                    }
                }
            }

            {
                const float px_d = x_of(double(cursor_val));
                if (px_d >= kTrackX - 1.f && px_d <= track_end + 1.f) {
                    dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kTimeBottom), true);
                    const float cx = std::round(o.x + px_d * s) + 0.5f;
                    const ImU32 ph = t::U32(t::playhead);
                    dl->AddLine(ImVec2(cx, o.y + kRulerY * s), ImVec2(cx, o.y + kTimeBottom * s), ph,
                                2.f * s);
                    dl->AddRectFilled(ImVec2(cx - 5.f * s, o.y + kRulerY * s),
                                      ImVec2(cx + 5.f * s, o.y + (kRulerY + 8.f) * s), ph, 2.f * s);
                    dl->PopClipRect();
                }
            }

            if (show_side) {
                const float side_x = 1084.f;
                const ImVec2 s_min = screen(side_x, kRulerY);
                const ImVec2 s_max = screen(side_x + 16.f, kTimeBottom);
                record_part(kPartSide, s_min, s_max);
                k::DrawSideResizer(dl, s_min, s_max, s, "##kara-side-resizer", d.bar_side_dragging,
                                   d.bar_side_grab_y, d.bar_side_origin_h, d.bar_lane_h,
                                   "Drag to resize lane height (double-click to reset to 32 px).");
            }

            if (show_preview) {
                float tx0 = 0.f, tx1 = 0.f;
                preview_thumb_of(tx0, tx1);
                const float rad = kBarH * 0.5f * s;
                const ImVec2 b_min = screen(kTrackX, kBarY);
                const ImVec2 b_max = screen(track_end, kBarY + kBarH);
                record_part(kPartPreview, b_min, b_max);
                record_part(kPartFights, b_min, b_max);
                dl->AddRectFilled(b_min, b_max, t::U32(t::bg_field), rad);
                dl->AddRect(b_min, b_max, t::U32(t::border_default), rad, 0, s);
                const float play_x =
                    kTrackX + std::clamp((cursor_val - range_min) / full_range, 0.f, 1.f) * track_w;
                if (play_x > kTrackX + 2.f)
                    dl->AddRectFilled(screen(kTrackX + 1.f, kBarY + 1.f),
                                      screen(play_x, kBarY + kBarH - 1.f),
                                      rail_theme::U32(166, 166, 166, 16), rad, ImDrawFlags_RoundCornersLeft);
                if (!shot && !stage && part_visible(d.bar_hidden_mask, kPartFights)) {
                    const ImU32 fcol = d.customise_hover_part == kPartFights
                                           ? rail_theme::U32(245, 166, 76, 128)
                                           : rail_theme::U32(245, 166, 76, 52);
                    for (const auto& fc : fights) {
                        const float fa = std::clamp(
                            (float(fc.start_tick) - range_min) / full_range, 0.f, 1.f);
                        const float fb = std::clamp(
                            (float(fc.end_tick) - range_min) / full_range, 0.f, 1.f);
                        const float fx0 = kTrackX + fa * track_w;
                        const float fx1 = std::max(fx0 + 4.f, kTrackX + fb * track_w);
                        dl->AddRectFilled(screen(fx0, kBarY + 1.f),
                                          screen(fx1, kBarY + kBarH - 1.f), fcol, 2.f * s);
                    }
                }
                if (loop_complete) {
                    const float ia = std::clamp(
                        float((view_of_tick(double(loop_in)) - range_min) / full_range), 0.f, 1.f);
                    const float ib = std::clamp(
                        float((view_of_tick(double(loop_out)) - range_min) / full_range), 0.f, 1.f);
                    dl->AddRectFilled(screen(kTrackX + ia * track_w, kBarY + 1.f),
                                      screen(kTrackX + ib * track_w, kBarY + kBarH - 1.f),
                                      rail_theme::U32(166, 166, 166, 28));
                }
                if (!shot && !stage && kills_ready) {
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto kind = replay_event_kind(events.kills[i], replay_player_filter_);
                        if (kind == ReplayEventKind::Hidden)
                            continue;
                        const float ex = kTrackX +
                                         std::clamp((float(events.kills[i].tick) - range_min) / full_range,
                                                    0.f, 1.f) *
                                             track_w;
                        const ImU32 ec = kind == ReplayEventKind::Kill ? t::U32(t::pin_kill)
                                                                       : t::U32(t::pin_death);
                        dl->AddLine(screen(ex, kBarY + 4.f), screen(ex, kBarY + kBarH - 4.f), ec, s);
                    }
                }
                if (loop_ws_) {
                    const std::uint32_t mc = std::min(loop_ws_->marker_count, dw::kMaxMarkers);
                    for (std::uint32_t i = 0; i < mc; ++i) {
                        const float mx_m =
                            kTrackX +
                            std::clamp(float((view_of_tick(double(loop_ws_->markers[i].tick)) - range_min) /
                                             full_range),
                                       0.f, 1.f) *
                                track_w;
                        dl->AddLine(screen(mx_m, kBarY + 3.f), screen(mx_m, kBarY + kBarH - 3.f),
                                    rail_theme::U32(245, 166, 76, 255), 2.f * s);
                    }
                }
                k::DrawOverviewThumb(dl, screen(tx0, kBarY + 1.f), screen(tx1, kBarY + kBarH - 1.f),
                                     o.x + play_x * s, b_min.y, b_max.y, 2.f * s, s,
                                     bar_hovered || timeline_bar_drag_ != 0, timeline_bar_drag_,
                                     bar_hovered, bar_part,
                                     bar_hovered && timeline_bar_drag_ == 0);
            }

            // =================================================================
            // #bottom ROW (y = kBottomY..kBottomY+34, Kara v5 1:1)
            // Left: FOV | Player [Hero v | < >] | Camera [Cam n/N | < >] | Seek here
            // Right: Pause after capture | [Play cinematic] (Primary blue)
            // =================================================================
            float bx = kLeftX;

            if (part_visible(d.bar_hidden_mask, kPartFov)) {
                const ImVec2 fmin = screen(bx, kBottomY);
                k::At(bx, kBottomY + 9.f);
                k::Text("FOV", t::text_muted);
                bx += 32.f;
                auto& fov = d.number("##lite-fov", state.horizontal_fov);
                const bool follow_fov = !stage && state.follow_active && !state.manual_active;
                const bool fov_disabled =
                    state.attach_preview || state.horizontal_fov <= 0 ||
                    editor_recording_locks_cameras(editor_recording_status().state) ||
                    (follow_fov ? !state.ready
                                : (!state.paused || state.playing || !state.manual_active));
                f::Inert off(fov_disabled);
                k::At(bx, kBottomY);
                auto e = f::DragField("##lite-fov", &fov.value, .1,
                                      follow_fov ? state.horizontal_fov : 90.0, 68, fov_disabled,
                                      0.0, false, "\xC2\xB0");
                const bool fov_hov = ImGui::IsItemHovered();
                const bool fov_rclick =
                    follow_fov && !fov_disabled && fov_hov &&
                    ImGui::IsMouseClicked(ImGuiMouseButton_Right);
                fov.active = e.active;
                loop_rects_[kLoopFov] = ImVec4(fmin.x, fmin.y, ImGui::GetItemRectMax().x,
                                               ImGui::GetItemRectMax().y);
                record_part(kPartFov, fmin, ImGui::GetItemRectMax());
                if (follow_fov && !fov_disabled) {
                    if (fov_rclick) {
                        editor_set_follow_fov_override(0.0);
                        fov.pending_until = 0.0;
                    } else if (e.changed || e.released) {
                        fov.value = std::clamp(fov.value, 10.0, 170.0);
                        if (editor_set_follow_fov_override(fov.value))
                            fov.pending_until = ImGui::GetTime() + 0.5;
                    }
                    if (fov_hov && !e.active) {
                        k::ShowTooltip(
                            editor_follow_fov_override() > 0.0
                                ? "Drag or click to change Follow FOV \xC2\xB7 Right-click to reset."
                                : "Drag or click to change Follow FOV.");
                    }
                } else if (e.released && !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled)) {
                    const auto factor = lite_fov_factor(state.horizontal_fov, fov.value);
                    if (std::isfinite(factor))
                        editor_request_framing_factor(factor);
                }
                bx += 78.f;
            }

            // 2. Joined Player dropdown stepper [20x20 HeroIcon PlayerName v | < >]
            if (!stage && part_visible(d.bar_hidden_mask, kPartPlayer)) {
                auto paint_hero_avatar = [&](ImDrawList* draw, ImVec2 a0, ImVec2 a1,
                                             const char* model_path, const char* fallback_label) {
                    const float rr = 4.f * s;
                    const ImTextureID tex = k::HeroPortraitTexture(model_path);
                    if (tex) {
                        draw->AddImageRounded(tex, a0, a1, ImVec2(0.f, 0.f), ImVec2(1.f, 1.f),
                                              rail_theme::U32(255, 255, 255, 255), rr);
                        draw->AddRect(ImVec2(a0.x + 0.5f * s, a0.y + 0.5f * s),
                                      ImVec2(a1.x - 0.5f * s, a1.y - 0.5f * s),
                                      rail_theme::U32(255, 255, 255, 24), std::max(0.f, rr - 0.5f * s), 0,
                                      s);
                        return;
                    }
                    draw->AddRectFilled(a0, a1, rail_theme::U32(34, 34, 40, 255), rr);
                    draw->AddRect(ImVec2(a0.x + 0.5f * s, a0.y + 0.5f * s),
                                  ImVec2(a1.x - 0.5f * s, a1.y - 0.5f * s),
                                  t::U32(t::border_default), std::max(0.f, rr - 0.5f * s), 0, s);
                    char initial[2]{'?', '\0'};
                    if (fallback_label) {
                        for (const unsigned char* p =
                                 reinterpret_cast<const unsigned char*>(fallback_label);
                             *p; ++p) {
                            if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                                (*p >= '0' && *p <= '9')) {
                                initial[0] =
                                    (*p >= 'a' && *p <= 'z') ? char(*p - 'a' + 'A') : char(*p);
                                break;
                            }
                        }
                    }
                    const float iw = k::TextWidth(initial, k::Role::Small) * s;
                    k::PaintText(draw, k::Role::Small, initial,
                                 ImVec2((a0.x + a1.x - iw) * 0.5f,
                                        (a0.y + a1.y - 14.f * s) * 0.5f),
                                 14.f, t::U32(t::text_muted));
                };

                const float pw_name = 152.f;
                const float pw_tot = pw_name + 1.f + 60.f;
                const ImVec2 p0 = screen(bx, kBottomY);
                const ImVec2 p1 = screen(bx + pw_tot, kBottomY + 34.f);
                record_part(kPartPlayer, p0, p1);
                dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 4.f * s);
                dl->AddRect(p0, p1, t::U32(t::border_default), 4.f * s, 0, s);
                const char* pname =
                    player >= 0 ? replay_player_name(events, replay_player_filter_) : "Players";
                char sel_model[128]{};
                if (player >= 0)
                    editor_player_hero_model(unsigned(replay_player_filter_), sel_model,
                                             sizeof(sel_model));
                const char* sel_hero = sel_model[0] ? attach_hero_name(sel_model) : nullptr;
                ImGui::SetCursorScreenPos(p0);
                const bool pdrop_clk =
                    ImGui::InvisibleButton("##kara-player-drop", ImVec2(pw_name * s, 34.f * s));
                const bool pdrop_hov = ImGui::IsItemHovered();
                const bool pmenu_open = ImGui::IsPopupOpen("##kara-player-menu");
                if ((pdrop_hov || pmenu_open) && !players.empty())
                    dl->AddRectFilled(ImVec2(p0.x + s, p0.y + s),
                                      ImVec2(p0.x + pw_name * s, p1.y - s),
                                      t::U32(t::bg_field_soft), 3.f * s);
                // Kara picture picker rule: 8 px left inset, 20x20 rounded hero head, 8 px gap.
                paint_hero_avatar(dl, screen(bx + 8.f, kBottomY + 7.f),
                                  screen(bx + 28.f, kBottomY + 27.f), sel_model,
                                  sel_hero ? sel_hero : pname);
                char pfit[64]{};
                fit_text_ellipsis(pname, pw_name - 56.f, k::Role::BodyMedium, pfit, sizeof(pfit));
                k::PaintText(dl, k::Role::BodyMedium, pfit, screen(bx + 36.f, kBottomY + 9.5f), 15.f,
                             t::U32(players.empty() ? t::text_dim : t::text_primary));
                const ImVec2 ch[3]{screen(bx + pw_name - 15.f, kBottomY + 15.f),
                                   screen(bx + pw_name - 11.5f, kBottomY + 19.f),
                                   screen(bx + pw_name - 8.f, kBottomY + 15.f)};
                dl->AddPolyline(ch, 3, t::U32(t::text_muted), ImDrawFlags_None, 1.3f * s);
                if (pdrop_hov && !pmenu_open) {
                    if (!players.empty()) {
                        char ptip[160]{};
                        if (sel_hero && *sel_hero)
                            std::snprintf(ptip, sizeof(ptip),
                                          "%s \xC2\xB7 %s\nClick to switch player.", pname,
                                          sel_hero);
                        else
                            std::snprintf(ptip, sizeof(ptip), "%s\nClick to switch player.", pname);
                        k::ShowTooltip(ptip);
                    } else {
                        const char* wait_msg = (have_events && events.message[0])
                                                   ? events.message
                                                   : "Loading replay players...";
                        k::ShowTooltip(wait_msg);
                    }
                }
                if (pdrop_clk && !players.empty())
                    ImGui::OpenPopup("##kara-player-menu");

                // Kara .dk-menu dropdown: bg_surface, 1 px border_default, radius 6, shadow,
                // 30 px rows with 20x20 hero head icons, PlayerName · HeroName, and K/D.
                if (ImGui::IsPopupOpen("##kara-player-menu")) {
                    struct PlayerRowInfo {
                        int pid = 0;
                        const char* name = "";
                        const char* hero = nullptr;
                        char model[128]{};
                        char kd[24]{};
                        float name_w = 0.f;
                        float hero_w = 0.f;
                        float kd_w = 0.f;
                    };
                    std::vector<PlayerRowInfo> rows;
                    rows.reserve(players.size());
                    const k::ListLook& L = k::DropdownListLook();
                    const float pad_d = L.pad;
                    const float row_h_d = L.rowH;
                    float max_row_w = 248.f;
                    for (std::size_t pi = 0; pi < players.size(); ++pi) {
                        PlayerRowInfo row{};
                        row.pid = players[pi];
                        row.name = replay_player_name(events, row.pid);
                        if (editor_player_hero_model(unsigned(row.pid), row.model,
                                                     sizeof(row.model)))
                            row.hero = attach_hero_name(row.model);
                        unsigned pk = 0, pd = 0;
                        for (unsigned ei = 0; ei < events.count; ++ei) {
                            const auto ek = replay_event_kind(events.kills[ei], row.pid);
                            pk += ek == ReplayEventKind::Kill;
                            pd += ek == ReplayEventKind::Death;
                        }
                        std::snprintf(row.kd, sizeof(row.kd), "%uK / %uD", pk, pd);
                        row.name_w = std::ceil(k::TextWidth(row.name, k::Role::BodyMedium));
                        if (row.hero && *row.hero) {
                            char sep_hero[80]{};
                            std::snprintf(sep_hero, sizeof(sep_hero), " \xC2\xB7 %s", row.hero);
                            row.hero_w = std::ceil(k::TextWidth(sep_hero, k::Role::Small));
                        }
                        row.kd_w = std::ceil(k::TextWidth(row.kd, k::Role::Small));
                        const float wanted_w = 8.f + 20.f + 8.f + std::min(row.name_w, 190.f) +
                                               row.hero_w + 18.f + row.kd_w + 22.f;
                        max_row_w = std::max(max_row_w, wanted_w);
                        rows.push_back(row);
                    }
                    const float pop_w_d = std::clamp(max_row_w + pad_d * 2.f, 260.f, 416.f);
                    const float content_h_d = float(rows.size()) * row_h_d + pad_d * 2.f;
                    const float pop_w = std::round(pop_w_d * s);
                    const float max_pop_h =
                        std::max(120.f * s, std::min(420.f * s, io.DisplaySize.y - 24.f * s));
                    const bool scrollable = content_h_d * s > max_pop_h + 1.f;
                    const float pop_h = std::round(std::min(content_h_d * s, max_pop_h));
                    ImVec2 pop_pos(std::round(p0.x), std::round(p0.y - 5.f * s - pop_h));
                    if (pop_pos.y < 8.f * s)
                        pop_pos.y = std::round(p1.y + 5.f * s);
                    pop_pos.x = std::clamp(pop_pos.x, 8.f * s,
                                           std::max(8.f * s, io.DisplaySize.x - pop_w - 8.f * s));
                    pop_pos.y = std::clamp(pop_pos.y, 8.f * s,
                                           std::max(8.f * s, io.DisplaySize.y - pop_h - 8.f * s));
                    ImGui::SetNextWindowPos(pop_pos, ImGuiCond_Always);
                    ImGui::SetNextWindowSize(ImVec2(pop_w, pop_h), ImGuiCond_Always);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
                    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
                    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                    const ImGuiWindowFlags pop_flags =
                        ImGuiWindowFlags_NoBackground |
                        (scrollable ? ImGuiWindowFlags_None
                                    : (ImGuiWindowFlags_NoScrollbar |
                                       ImGuiWindowFlags_NoScrollWithMouse));
                    if (ImGui::BeginPopup("##kara-player-menu", pop_flags)) {
                        ImDrawList* pdl = ImGui::GetWindowDrawList();
                        const ImVec2 win_p = ImGui::GetWindowPos();
                        const ImVec2 win_sz = ImGui::GetWindowSize();
                        const ImRect frame_box(win_p,
                                               ImVec2(win_p.x + win_sz.x, win_p.y + win_sz.y));
                        k::DropShadow(pdl, frame_box, L.radius,
                                      L.shadow.w > 0.f ? L.shadow : ImVec4(0.f, 0.f, 0.f, 0.50f),
                                      L.shadowBlur > 0.f ? L.shadowBlur : 20.f,
                                      L.shadowY > 0.f ? L.shadowY : 6.f);
                        pdl->AddRectFilled(frame_box.Min, frame_box.Max, t::U32(L.bg),
                                           L.radius * s);
                        const float bt = std::max(1.f, std::round(s));
                        pdl->AddRect(ImVec2(frame_box.Min.x + bt * 0.5f,
                                            frame_box.Min.y + bt * 0.5f),
                                     ImVec2(frame_box.Max.x - bt * 0.5f,
                                            frame_box.Max.y - bt * 0.5f),
                                     t::U32(L.border), std::max(0.f, L.radius * s - bt * 0.5f), 0,
                                     bt);
                        const float pad_px = pad_d * s;
                        const float row_h_px = row_h_d * s;
                        const float inner_w = win_sz.x - pad_px * 2.f - (scrollable ? 10.f * s : 0.f);
                        const ImVec2 list_origin = ImGui::GetCursorScreenPos();
                        for (std::size_t ri = 0; ri < rows.size(); ++ri) {
                            const auto& row = rows[ri];
                            const ImVec2 r0(list_origin.x + pad_px,
                                            list_origin.y + pad_px + row_h_px * float(ri));
                            const ImVec2 r1(r0.x + inner_w, r0.y + row_h_px);
                            ImGui::SetCursorScreenPos(r0);
                            ImGui::PushID(int(ri));
                            const bool clicked =
                                ImGui::InvisibleButton("##pl-row", ImVec2(inner_w, row_h_px));
                            const bool hovered = ImGui::IsItemHovered();
                            ImGui::PopID();
                            const bool selected = row.pid == replay_player_filter_;
                            if (hovered || selected) {
                                pdl->AddRectFilled(
                                    r0, r1, t::U32(hovered ? L.rowHover : L.rowSelected),
                                    L.rowRadius * s);
                            }
                            const ImVec2 av0(r0.x + 8.f * s, r0.y + (row_h_px - 20.f * s) * 0.5f);
                            const ImVec2 av1(av0.x + 20.f * s, av0.y + 20.f * s);
                            paint_hero_avatar(pdl, av0, av1, row.model,
                                              row.hero ? row.hero : row.name);
                            const float right_zone_d = row.kd_w + 26.f;
                            const float left_budget_d =
                                std::max(40.f, inner_w / s - 36.f - right_zone_d - 10.f);
                            const float hero_budget_d =
                                (row.hero && *row.hero) ? std::min(row.hero_w, left_budget_d * 0.45f)
                                                        : 0.f;
                            const float name_budget_d =
                                std::max(36.f, left_budget_d - hero_budget_d);
                            char fit_name[72]{};
                            fit_text_ellipsis(row.name, name_budget_d, k::Role::BodyMedium,
                                              fit_name, sizeof(fit_name));
                            const float text_x = r0.x + 36.f * s;
                            k::PaintText(pdl, k::Role::BodyMedium, fit_name,
                                         ImVec2(text_x, r0.y + (row_h_px - 18.f * s) * 0.5f), 18.f,
                                         t::U32(hovered || selected ? t::text_primary
                                                                    : ImVec4(0.90f, 0.90f, 0.92f, 1.f)));
                            if (row.hero && *row.hero && hero_budget_d > 14.f) {
                                char sep_hero[80]{};
                                std::snprintf(sep_hero, sizeof(sep_hero), " \xC2\xB7 %s", row.hero);
                                char fit_hero[80]{};
                                fit_text_ellipsis(sep_hero, hero_budget_d, k::Role::Small, fit_hero,
                                                  sizeof(fit_hero));
                                const float actual_name_w =
                                    k::TextWidth(fit_name, k::Role::BodyMedium) * s;
                                k::PaintText(pdl, k::Role::Small, fit_hero,
                                             ImVec2(text_x + actual_name_w,
                                                    r0.y + (row_h_px - 14.f * s) * 0.5f + 0.5f * s),
                                             14.f, t::U32(t::text_muted));
                            }
                            const float kd_x = r1.x - (row.kd_w + 24.f) * s;
                            k::PaintText(pdl, k::Role::Small, row.kd,
                                         ImVec2(kd_x, r0.y + (row_h_px - 14.f * s) * 0.5f + 0.5f * s),
                                         14.f, t::U32(t::text_dim));
                            if (selected) {
                                const float cx = r1.x - 12.f * s;
                                const float cy = (r0.y + r1.y) * 0.5f;
                                const ImVec2 chk[3]{ImVec2(cx - 4.f * s, cy),
                                                    ImVec2(cx - 1.2f * s, cy + 3.f * s),
                                                    ImVec2(cx + 4.2f * s, cy - 3.2f * s)};
                                pdl->AddPolyline(chk, 3, t::U32(t::text_primary), ImDrawFlags_None,
                                                 1.5f * s);
                            }
                            if (clicked) {
                                replay_player_filter_ = row.pid;
                                if (state.ready && !state.busy && !state.playing &&
                                    !state.attach_preview)
                                    d.send(EditorAction::FocusReplayPlayer, row.pid);
                                ImGui::CloseCurrentPopup();
                            }
                        }
                        ImGui::SetCursorScreenPos(list_origin);
                        ImGui::Dummy(ImVec2(win_sz.x, content_h_d * s));
                        ImGui::EndPopup();
                    }
                    ImGui::PopStyleColor();
                    ImGui::PopStyleVar(3);
                }
                dl->AddLine(screen(bx + pw_name, kBottomY + 4.f),
                            screen(bx + pw_name, kBottomY + 30.f), t::U32(t::border_default), s);
                draw_bar_stepper_arrows(
                    dl, o, bx + pw_name + 3.f, kBottomY + 3.f, s, "##previous-player",
                    "##next-player", players.empty() || state.playing || state.attach_preview,
                    [&](int dir) {
                        player = (player + int(players.size()) + dir) % int(players.size());
                        replay_player_filter_ = players[player];
                        d.send(EditorAction::FocusReplayPlayer, replay_player_filter_);
                    },
                    [](int) {});
                bx += pw_tot + 10.f;
            }

            if (part_visible(d.bar_hidden_mask, kPartCamera)) {
                char cam_lbl[32];
                const unsigned total_cams =
                    (cam_vis && !cam_vis->cameras().empty())
                        ? static_cast<unsigned>(cam_vis->cameras().size())
                        : state.camera_count;
                if (total_cams > 0) {
                    if (cam_vis && !cam_vis->cameras().empty()) {
                        if (bar_active_cam >= 0)
                            std::snprintf(cam_lbl, sizeof(cam_lbl), "Camera %d/%u",
                                          bar_active_cam + 1, total_cams);
                        else
                            std::snprintf(cam_lbl, sizeof(cam_lbl), "Camera \xE2\x80\x93/%u",
                                          total_cams);
                    } else {
                        std::snprintf(cam_lbl, sizeof(cam_lbl), "Camera %u/%u",
                                      std::min(state.selected_camera + 1u, total_cams), total_cams);
                    }
                } else {
                    std::snprintf(cam_lbl, sizeof(cam_lbl), "Camera 0");
                }
                const float cw_lbl = 26.f + std::ceil(k::TextWidth(cam_lbl, k::Role::BodyMedium)) + 10.f;
                const float cw_tot = cw_lbl + 1.f + 60.f;
                const ImVec2 c0 = screen(bx, kBottomY);
                const ImVec2 c1 = screen(bx + cw_tot, kBottomY + 34.f);
                record_part(kPartCamera, c0, c1);
                dl->AddRectFilled(c0, c1, t::U32(t::bg_field), 4.f * s);
                dl->AddRect(c0, c1, t::U32(t::border_default), 4.f * s, 0, s);
                draw_mini_cam_icon(dl, screen(bx + 15.f, kBottomY + 17.f), s, t::U32(t::text_muted));
                k::PaintText(dl, k::Role::BodyMedium, cam_lbl, screen(bx + 26.f, kBottomY + 9.5f),
                             15.f, t::U32(state.camera_count ? t::text_primary : t::text_dim));
                dl->AddLine(screen(bx + cw_lbl, kBottomY + 4.f),
                            screen(bx + cw_lbl, kBottomY + 30.f), t::U32(t::border_default), s);
                draw_bar_stepper_arrows(
                    dl, o, bx + cw_lbl + 3.f, kBottomY + 3.f, s, "##prev-camera", "##next-camera",
                    !state.paused || state.playing || state.attach_preview || !state.camera_count,
                    [&](int dir) { d.send(dir < 0 ? EditorAction::PreviousView : EditorAction::NextView); },
                    [](int dir) {
                        char cam_key[32]{}, cam_tip[96]{};
                        action_key_label(dir < 0 ? EditorAction::PreviousView : EditorAction::NextView,
                                         cam_key, sizeof(cam_key));
                        k::ShowTooltip(format_key_tip(cam_tip, sizeof(cam_tip),
                                                      dir < 0 ? "Previous camera" : "Next camera",
                                                      cam_key));
                    });
                bx += cw_tot + 10.f;
            }

            if (part_visible(d.bar_hidden_mask, kPartSeek)) {
                const float sw =
                    std::max(90.f, std::ceil(k::TextWidth("Seek here", k::Role::BodyMedium) + 24.f));
                const ImVec2 s0 = screen(bx, kBottomY);
                const ImVec2 s1 = screen(bx + sw, kBottomY + 34.f);
                record_part(kPartSeek, s0, s1);
                ImGui::SetCursorScreenPos(s0);
                const bool sdis = state.playing || state.attach_preview || !state.camera_count;
                const bool sclk = ImGui::InvisibleButton("Seek here###kara-seek-here",
                                                         ImVec2(sw * s, 34.f * s));
                const bool shov = ImGui::IsItemHovered();
                dl->AddRectFilled(s0, s1,
                                  t::U32(shov && !sdis ? t::bg_field_soft : t::bg_field), 4.f * s);
                dl->AddRect(s0, s1, t::U32(t::border_default), 4.f * s, 0, s);
                const float tw = k::TextWidth("Seek here", k::Role::BodyMedium);
                k::PaintText(dl, k::Role::BodyMedium, "Seek here",
                             ImVec2(s0.x + (sw - tw) * 0.5f * s, s0.y + 9.5f * s), 15.f,
                             t::U32(sdis ? t::text_dim : t::text_primary));
                if (shov)
                    k::ShowTooltip("See what the path camera sees here.");
                if (sclk && !sdis) {
                    const double target_s =
                        shot ? double(lite_shot_time_)
                             : (have_info && have_rate
                                    ? std::max(0.0, double(cursor_tick - info.start_tick) / rate)
                                    : 0.0);
                    d.send(EditorAction::SeekShot, target_s);
                }
                bx += sw + 10.f;
            }

            float rx = kRightX;
            const bool can_stop_play = state.playing && !locked;
            const bool can_start_play =
                state.camera_count >= 2 && have_list && !state.playing && state.paused &&
                !state.attach_preview && !locked && !cinematic_preparing_;
            if (part_visible(d.bar_hidden_mask, kPartCine)) {
                const char* cine_lbl = can_stop_play ? "Stop cinematic" : "Play cinematic";
                const float cw =
                    std::max(126.f, std::ceil(k::TextWidth(cine_lbl, k::Role::BodyMedium) + 28.f));
                rx -= cw;
                k::At(rx, kBottomY);
                if (k::Button(can_stop_play ? "Stop cinematic###rail-play-cinematic"
                                            : "Play cinematic###rail-play-cinematic",
                              cw, k::Btn::Primary, !(can_stop_play || can_start_play))) {
                    if (can_stop_play) {
                        cinematic_preparing_ = false;
                        d.send(EditorAction::Stop);
                    } else {
                        EditorCinematicStatus previous{};
                        if (editor_cinematic_status(previous) &&
                            (!cinematic_token_ ||
                             std::int32_t(previous.token - cinematic_token_) > 0))
                            cinematic_token_ = previous.token;
                        if (!++cinematic_token_)
                            ++cinematic_token_;
                        if (d.send_pose(EditorAction::PrepareCinematic, cinematic_token_, {list.revision})) {
                            cinematic_revision_ = list.revision;
                            cinematic_preparing_ = true;
                        }
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    char cine_key[32]{}, cine_tip[96]{};
                    action_key_label(can_stop_play ? EditorAction::Stop : EditorAction::PlayPath,
                                     cine_key, sizeof(cine_key));
                    k::ShowTooltip(format_key_tip(cine_tip, sizeof(cine_tip), cine_lbl, cine_key));
                }
                record_part(kPartCine, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                rx -= 15.f;
            }
            if (cinematic_preparing_) {
                EditorCinematicStatus completed{};
                if (!have_list || list.revision != cinematic_revision_ ||
                    ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    cinematic_preparing_ = false;
                else if (editor_cinematic_status(completed) &&
                         completed.token == cinematic_token_ &&
                         completed.revision == cinematic_revision_) {
                    if (completed.state == 3)
                        cinematic_preparing_ = false;
                    else if (completed.state == 2 && state.ready && !state.busy && state.paused &&
                             !state.playing && !state.attach_preview && !locked &&
                             state.camera_count >= 2 && d.send(EditorAction::PlayPath))
                        cinematic_preparing_ = false;
                }
            }
            if (!stage && part_visible(d.bar_hidden_mask, kPartPauseAfter)) {
                const float pw = 132.f;
                rx -= pw;
                auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
                bool paused = pause.value != 0;
                k::At(rx, kBottomY + 8.f);
                if (k::Checkbox("Pause after capture", &paused) &&
                    d.send(EditorAction::SetPauseAfterCapture, paused ? 1 : 0)) {
                    pause.value = paused ? 1 : 0;
                    pause.pending_until = ImGui::GetTime() + 1;
                }
                loop_rects_[kLoopPauseAfterCapture] =
                    ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                           ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                record_part(kPartPauseAfter, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            }

            if (loop_ws_ && !shot)
                draw_replay_loop_marker_popup(state);
        }
        k::EndRegion();
    }
    if (!curves_full && !d.bar_collapsed && fold_t < 0.05f) {
        const float rz_x0 = o.x + std::max(tab_total_w + 10.f * s, 16.f * s);
        const float rz_x1 = o.x + width - 16.f * s;
        if (rz_x1 - rz_x0 >= 32.f * s) {
            ImGui::SetCursorScreenPos(ImVec2(rz_x0, o.y));
            ImGui::InvisibleButton("##kara-bar-top-resize", ImVec2(rz_x1 - rz_x0, 8.f * s));
            const bool rz_hov = ImGui::IsItemHovered();
            const bool rz_act = ImGui::IsItemActive();
            if (rz_hov || rz_act)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            if (rz_act && ImGui::IsMouseDragging(0, 0.f) && std::abs(io.MouseDelta.y) > 0.f) {
                const float delta_d = -io.MouseDelta.y / std::max(0.25f, s);
                if (anim_view_) {
                    if (!anim_.user_resized) {
                        anim_.height = anim_dock_height();
                        anim_.user_resized = true;
                    }
                    anim_.height = std::clamp(anim_.height + delta_d, 190.f, 560.f);
                    d.bar_height_spring.snap(anim_dock_height());
                } else if (curve_view_) {
                    const float lane_scale =
                        part_visible(d.bar_hidden_mask, kPartCams) ? 5.5f : 4.5f;
                    d.bar_lane_h = std::clamp(d.bar_lane_h + delta_d / lane_scale, 24.f, 64.f);
                    d.bar_height_spring.snap(curves_bar_card_height(&d));
                } else {
                    const float lane_scale = std::max(
                        1.f, float(part_visible(d.bar_hidden_mask, kPartCams)) +
                                 float(part_visible(d.bar_hidden_mask, kPartKills)));
                    d.bar_lane_h = std::clamp(d.bar_lane_h + delta_d / lane_scale, 24.f, 64.f);
                    d.bar_height_spring.snap(replay_bar_card_height(&d));
                }
            }
            if (rz_hov && ImGui::IsMouseDoubleClicked(0)) {
                if (anim_view_) {
                    anim_.user_resized = false;
                } else {
                    d.bar_lane_h = 32.f;
                }
            }
            if (rz_hov && !rz_act)
                k::ShowTooltip("Drag to resize timeline \xC2\xB7 Double-click to reset");
            const float pill_w = 40.f * s;
            const float pill_h = 2.5f * s;
            const float pill_cx = (rz_x0 + rz_x1) * 0.5f;
            const ImU32 pill_col =
                rz_act   ? t::U32(t::text_primary)
                : rz_hov ? t::U32(t::text_muted)
                         : t::U32(ImVec4(t::timeline_stroke.x, t::timeline_stroke.y,
                                         t::timeline_stroke.z, 0.55f));
            dl->AddRectFilled(ImVec2(pill_cx - pill_w * 0.5f, o.y + 3.f * s),
                              ImVec2(pill_cx + pill_w * 0.5f, o.y + 3.f * s + pill_h), pill_col,
                              pill_h * 0.5f);
        }
    }
    const bool background = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
    if (background && ImGui::IsMouseDragging(0))
        update_bar_drag();
    const bool bare_hover = ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
                            (background || !ImGui::IsAnyItemActive()) &&
                            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (bare_hover) {
        if (ImGui::IsMouseDoubleClicked(0)) {
            rail_bar_offset_ = ImVec2();
            d.bar_drag_raw_offset = ImVec2();
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !d.rmb_hold_suppress_menu &&
            !timeline_panning_)
            ImGui::OpenPopup("##kara-bar-ctx");
    }
    draw_bar_context_menu("##kara-bar-ctx", d, rail_bar_offset_, false);
    ImGui::End();
    ImGui::PopStyleVar(2);
    }

    // ----- Attached top-left #tab strip (Kara Replay Bar v5, z-index 2) ------
    // Drawn AFTER #card so #tab's open-bottom U-border and interior fill merge
    // seamlessly with #card's 1.5 px #373737 perimeter with zero notch.
    ImVec2 tab_origin{};
    if (!curves_full) {
        const unsigned mode = timeline_mode();
        const float tab_y_expanded = card_pos.y - tab_h;
        const float tab_y_collapsed = io.DisplaySize.y - tab_h - 8.f * s + rail_bar_offset_.y;
        const ImVec2 tab_pos(
            card_pos.x, std::round(tab_y_expanded * (1.f - fold_t) + tab_y_collapsed * fold_t));
        tab_origin = tab_pos;

        ImGui::SetNextWindowPos(tab_pos);
        ImGui::SetNextWindowSize(ImVec2(tab_total_w, tab_h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::Begin("##kara-bar-tab", nullptr, flags);
        ImGui::SetWindowFontScale(s / rail_font_dpi_);
        auto* tdl = ImGui::GetWindowDrawList();
        const ImVec2 to = ImGui::GetWindowPos();
        const ImVec2 te(to.x + tab_total_w, to.y + tab_h);
        if (round_all) {
            tdl->AddRectFilled(to, te, t::U32(t::bg_surface), 6.f * s, ImDrawFlags_RoundCornersAll);
            kara_stroke_rect(tdl, to, te, t::U32(t::timeline_stroke), 6.f * s,
                             ImDrawFlags_RoundCornersAll, stroke);
        } else {
            tdl->AddRectFilled(to, te, t::U32(t::bg_surface), 6.f * s, ImDrawFlags_RoundCornersTop);
            const float lx = to.x + half_stroke;
            const float rx = te.x - half_stroke;
            const float ty = to.y + half_stroke;
            const float rad = std::max(0.f, 6.f * s - half_stroke);
            tdl->PathClear();
            tdl->PathLineTo(ImVec2(lx, te.y));
            tdl->PathArcTo(ImVec2(lx + rad, ty + rad), rad, 3.14159265f, 4.71238898f, 10);
            tdl->PathArcTo(ImVec2(rx - rad, ty + rad), rad, 4.71238898f, 6.28318530f, 10);
            tdl->PathLineTo(ImVec2(rx, te.y));
            tdl->PathStroke(t::U32(t::timeline_stroke), ImDrawFlags_None, stroke);
        }

        k::BeginRegion(to, content_w);
        const float pill_y = 5.5f;
        const float pill_h = 34.f;
        {
            const float gx = pill_x * 0.5f;
            const ImVec2 g0(to.x + 3.f * s, to.y + pill_y * s);
            ImGui::SetCursorScreenPos(g0);
            ImGui::InvisibleButton("##kara-bar-grip", ImVec2((pill_x - 5.f) * s, pill_h * s));
            const bool ghov = ImGui::IsItemHovered();
            const bool gact = ImGui::IsItemActive();
            if (gact && ImGui::IsMouseDragging(0))
                update_bar_drag();
            if (ghov && ImGui::IsMouseDoubleClicked(0)) {
                rail_bar_offset_ = ImVec2();
                d.bar_drag_raw_offset = ImVec2();
            }
            if (ghov || gact)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            if (ghov && !gact)
                k::ShowTooltip("Drag to move bar · Double-click to dock");
            const ImU32 gcol = gact   ? t::U32(t::text_primary)
                               : ghov ? t::U32(t::text_muted)
                                      : t::U32(t::Rgb(0x5D5D63, 0.85f));
            const float gcy = to.y + (pill_y + pill_h * 0.5f) * s;
            for (int r = -1; r <= 1; ++r) {
                for (int c = 0; c < 2; ++c) {
                    const float dx = to.x + (gx + (c == 0 ? -2.2f : 2.2f)) * s;
                    const float dy = gcy + float(r) * 4.2f * s;
                    tdl->AddCircleFilled(ImVec2(dx, dy), 1.15f * s, gcol, 8);
                }
            }
        }
        tdl->AddRectFilled(ImVec2(to.x + pill_x * s, to.y + pill_y * s),
                           ImVec2(to.x + (pill_x + modes_w) * s, to.y + (pill_y + pill_h) * s),
                           t::U32(t::bg_field), 6.f * s);
        kara_stroke_rect(tdl, ImVec2(to.x + pill_x * s, to.y + pill_y * s),
                         ImVec2(to.x + (pill_x + modes_w) * s, to.y + (pill_y + pill_h) * s),
                         t::U32(t::border_chip), 6.f * s, ImDrawFlags_RoundCornersAll, s);

        const int active_slot = mode == 2u ? 1 : mode == 3u ? 2 : 0;
        if (!d.tab_glide_spring.initialized)
            d.tab_glide_spring.snap(float(active_slot));
        else {
            d.tab_glide_spring.set(float(active_slot));
            d.tab_glide_spring.step(io.DeltaTime, 22.f, reduced_motion_, true, 0.002f, 0.02f);
        }
        const float thumb_w = 72.f;
        const float thumb_x = pill_x + 3.f + d.tab_glide_spring.value * 74.f;
        tdl->AddRectFilled(ImVec2(to.x + thumb_x * s, to.y + (pill_y + 3.f) * s),
                           ImVec2(to.x + (thumb_x + thumb_w) * s, to.y + (pill_y + 31.f) * s),
                           t::U32(t::button_default), 4.f * s);

        dock_mode_rects_[0] = ImVec4();
        dock_mode_rects_[1] = ImVec4();
        dock_mode_rects_[2] = ImVec4();
        dock_mode_rects_[3] = ImVec4();
        auto draw_mode_btn = [&](unsigned id, const char* label, float bx, float bw, bool active,
                                 bool disabled = false, const char* disabled_tip = nullptr) {
            ImGui::SetCursorScreenPos(ImVec2(to.x + bx * s, to.y + (pill_y + 3.f) * s));
            char wid[48];
            std::snprintf(wid, sizeof(wid), "##kara-mode-%u", id);
            if (ImGui::InvisibleButton(wid, ImVec2(bw * s, 28.f * s)) && !disabled) {
                if (d.bar_collapsed)
                    d.bar_collapsed = false;
                if (!active) {
                    set_dock_mode(id);
                    ImGui::ClearActiveID();
                }
            }
            const bool hov = ImGui::IsItemHovered();
            const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
            dock_mode_rects_[id] = ImVec4(mn.x, mn.y, mx.x, mx.y);
            if (!active && hov && !disabled)
                tdl->AddRectFilled(mn, mx, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const float tw = k::TextWidth(label, k::Role::BodyMedium);
            const ImVec4 ink = disabled        ? t::text_dim
                               : active || hov ? t::text_primary
                                               : t::text_muted;
            k::PaintText(tdl, k::Role::BodyMedium, label,
                         ImVec2(mn.x + (bw - tw) * 0.5f * s, mn.y + 6.5f * s), 15.f, t::U32(ink));
            if (disabled && hov && disabled_tip)
                k::ShowTooltip(disabled_tip, ImRect(mn, mx));
        };

        draw_mode_btn(0u, "Replay", pill_x + 3.f, 72.f, !stage_ui_ && (mode == 0u || mode == 1u),
                      stage_ui_, "Open a replay to use Replay mode.");
        draw_mode_btn(2u, "Curves", pill_x + 77.f, 72.f, mode == 2u);
        draw_mode_btn(3u, "Anim", pill_x + 151.f, 72.f, mode == 3u);

        float tx = pill_x + modes_w + 10.f;
        tdl->AddLine(ImVec2(to.x + tx * s, to.y + (pill_y + 2.f) * s),
                     ImVec2(to.x + tx * s, to.y + (pill_y + pill_h - 2.f) * s),
                     t::U32(t::border_default), s);
        tx += 8.f;
        auto draw_tab_tool = [&](const char* id, const char* lbl, float w, bool active,
                                 int part_id, int icon_kind, const char* tip_txt,
                                 const char* badge_txt = nullptr,
                                 float badge_w = 0.f) -> bool {
                ImGui::SetCursorScreenPos(ImVec2(to.x + tx * s, to.y + 8.5f * s));
                const bool clicked = ImGui::InvisibleButton(id, ImVec2(w * s, 28.f * s));
                const bool hov = ImGui::IsItemHovered();
                const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
                if (part_id >= 0)
                    record_part(part_id, mn, mx);
                if (active)
                    tdl->AddRectFilled(mn, mx, t::U32(t::button_default), 4.f * s);
                else if (hov)
                    tdl->AddRectFilled(mn, mx, rail_theme::U32(28, 28, 31, 255), 4.f * s);
                const ImU32 ic = t::U32(active || hov ? t::text_primary : t::text_muted);
                const ImVec2 c(mn.x + 14.f * s, mn.y + 14.f * s);
                static constexpr const char* kTabIcons[4]{
                    "C -1 -1 4.2 w 1.4 L 2.2 2.2 5.2 5.2",
                    "C -1.8 -2.6 2.1 A -1.8 5.2 4.2 3.4 -3.14159 0 C 3 -2.1 1.8 A 2.8 5.2 3.6 3.1 -1.55 0",
                    "L -6 -4.4 6 -4.4 P -4.6 -3 -4.6 4.4 -2.8 4.4 ; L -4.6 0 -2.8 0 L -1.9 0 5.55 0 L -1.9 4.4 6 4.4",
                    "w 1.2 L -5 -4 5 -4 c -2 -4 1.7 L -5 0 5 0 c 2 0 1.7 L -5 4 5 4 c -2 4 1.7"};
                rail_icons::DrawGlyphOps(tdl, c, s, ic, kTabIcons[std::clamp(icon_kind, 0, 3)]);
                k::PaintText(tdl, k::Role::BodyMedium, lbl, ImVec2(mn.x + 25.f * s, mn.y + 6.5f * s),
                             15.f, ic);
                if (badge_txt && badge_w > 0.f) {
                    const float bx = mn.x + (25.f + k::TextWidth(lbl, k::Role::BodyMedium) + 5.f) * s;
                    const ImVec2 b0(bx, mn.y + 6.f * s);
                    const ImVec2 b1(bx + badge_w * s, mn.y + 22.f * s);
                    tdl->AddRectFilled(b0, b1, rail_theme::U32(23, 23, 26, 255), 3.f * s);
                    const float btw = k::TextWidth(badge_txt, k::Role::Small);
                    k::PaintText(tdl, k::Role::Small, badge_txt,
                                 ImVec2(b0.x + (badge_w - btw) * 0.5f * s, b0.y + 2.f * s), 12.f, ic);
                }
                if (hov && tip_txt)
                    k::ShowTooltip(tip_txt);
                tx += w + 4.f;
                return clicked;
            };
        char search_key[32]{}, search_tip[96]{};
        scene_key_label(SceneKey::Search, search_key, sizeof(search_key));
        if (search_key[0])
            std::snprintf(search_tip, sizeof(search_tip), "Quick search across Dolly (%s).", search_key);
        else
            std::snprintf(search_tip, sizeof(search_tip), "Quick search across Dolly.");
        if (show_search && draw_tab_tool("##tab-search", "Search", w_search, studio_palette_open_,
                                         kPartSearch, 0, search_tip)) {
            studio_palette_open_ = !studio_palette_open_;
            if (studio_palette_open_) {
                studio_palette_focus_ = true;
                studio_palette_cursor_ = 0;
                studio_palette_query_[0] = '\0';
            }
        }
        if (show_collab && draw_tab_tool("##tab-collab", "Collab", w_collab, studio_collab_open_,
                                         kPartCollab, 1, "Open Live Collab session controls."))
            set_studio_collab_open(!studio_collab_open_);
        if (draw_tab_tool("##tab-customise", "Customise", w_customise, d.customise_open, -1, 3,
                          "Hide or show parts of the timeline bar.")) {
            if (d.bar_collapsed)
                d.bar_collapsed = false;
            d.customise_open = !d.customise_open;
            if (d.customise_open)
                d.shortcuts_open = false;
        }

        const float fold_x = content_w - 34.f;
        ImGui::SetCursorScreenPos(ImVec2(to.x + fold_x * s, to.y + 8.5f * s));
        if (ImGui::InvisibleButton("##kara-bar-fold", ImVec2(28.f * s, 28.f * s))) {
            d.bar_collapsed = !d.bar_collapsed;
            if (d.bar_collapsed) {
                d.customise_open = false;
                d.shortcuts_open = false;
            }
        }
        {
            const bool fhov = ImGui::IsItemHovered();
            const ImVec2 fmn = ImGui::GetItemRectMin(), fmx = ImGui::GetItemRectMax();
            if (fhov)
                tdl->AddRectFilled(fmn, fmx, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const ImVec2 fc((fmn.x + fmx.x) * 0.5f, (fmn.y + fmx.y) * 0.5f);
            const ImU32 fcol = t::U32(fhov ? t::text_primary : t::text_muted);
            const float dir = 1.f - 2.f * fold_t;
            const ImVec2 pts[3]{ImVec2(fc.x - 4.f * s, fc.y - 2.f * dir * s),
                                ImVec2(fc.x, fc.y + 2.5f * dir * s),
                                ImVec2(fc.x + 4.f * s, fc.y - 2.f * dir * s)};
            tdl->AddPolyline(pts, 3, fcol, ImDrawFlags_None, 1.4f * s);
            if (fhov)
                k::ShowTooltip(d.bar_collapsed ? "Show the timeline" : "Hide the timeline");
        }
        k::EndRegion();

        const bool tab_bg = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
        if (tab_bg && ImGui::IsMouseDragging(0))
            update_bar_drag();
        const bool tab_bare_hover = ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
                                    (tab_bg || !ImGui::IsAnyItemActive()) &&
                                    !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (tab_bare_hover) {
            if (ImGui::IsMouseDoubleClicked(0)) {
                rail_bar_offset_ = ImVec2();
                d.bar_drag_raw_offset = ImVec2();
            }
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !d.rmb_hold_suppress_menu &&
                !timeline_panning_)
                ImGui::OpenPopup("##kara-tab-ctx");
        }
        draw_bar_context_menu("##kara-tab-ctx", d, rail_bar_offset_, true);
        ImGui::End();
        ImGui::PopStyleVar();
        if (!bar_dragging_this_frame)
            d.bar_drag_active = false;
        if (fold_hidden)
            return;
    } else if (!bar_dragging_this_frame) {
        d.bar_drag_active = false;
    }

    if ((d.customise_open || d.shortcuts_open) && d.customise_hover_part >= 0 &&
        d.customise_hover_part < kPartCount) {
        const ImVec4 hr = d.bar_part_rects[d.customise_hover_part];
        if (hr.z > hr.x + 1.f && hr.w > hr.y + 1.f) {
            auto* fg = ImGui::GetForegroundDrawList();
            const float pad = 3.f * s;
            fg->AddRectFilled(ImVec2(hr.x - pad, hr.y - pad), ImVec2(hr.z + pad, hr.w + pad),
                              t::U32(ImVec4(1.f, 1.f, 1.f, 0.06f)), 4.f * s);
            kara_stroke_rect(fg, ImVec2(hr.x - pad, hr.y - pad), ImVec2(hr.z + pad, hr.w + pad),
                             t::U32(t::text_muted), 4.f * s, ImDrawFlags_RoundCornersAll, s);
        }
    }

    auto begin_kara_panel = [&](const char* win_id, float panel_h_design, ImVec2 panel_offset,
                                const char* title, const char* subtitle, float sub_x,
                                const char* close_id, bool& open_flag, ImVec2& out_po,
                                ImDrawList*& out_dl) {
        const float pw = 1120.f * s, ph = panel_h_design * s;
        const float bx = (io.DisplaySize.x - pw) * 0.5f + rail_bar_offset_.x;
        const float by = std::max(8.f * s, tab_origin.y - ph - 6.f * s);
        ImGui::SetNextWindowPos(ImVec2(bx + panel_offset.x, std::max(8.f * s, by + panel_offset.y)));
        ImGui::SetNextWindowSize(ImVec2(pw, ph));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::Begin(win_id, nullptr, flags);
        ImGui::SetWindowFontScale(s / rail_font_dpi_);
        out_po = ImGui::GetWindowPos();
        out_dl = ImGui::GetWindowDrawList();
        out_dl->AddRectFilled(out_po, ImVec2(out_po.x + pw, out_po.y + ph), t::U32(t::bg_surface), 6.f * s);
        out_dl->AddRect(ImVec2(out_po.x + 0.5f * s, out_po.y + 0.5f * s),
                        ImVec2(out_po.x + pw - 0.5f * s, out_po.y + ph - 0.5f * s),
                        t::U32(t::border_default), 6.f * s, 0, s);
        k::BeginRegion(out_po, 1120.f);
        k::At(20, 16);
        k::Text(title, t::text_primary, k::Role::Title, 24);
        k::At(sub_x, 22);
        k::Text(subtitle, t::text_dim, k::Role::Body, 16);
        ImGui::SetCursorScreenPos(ImVec2(out_po.x + 1068.f * s, out_po.y + 15.f * s));
        if (ImGui::InvisibleButton(close_id, ImVec2(28.f * s, 28.f * s)))
            open_flag = false;
        const bool chov = ImGui::IsItemHovered();
        const ImVec2 cmn = ImGui::GetItemRectMin(), cmx = ImGui::GetItemRectMax();
        if (chov)
            out_dl->AddRectFilled(cmn, cmx, t::U32(28, 28, 31, 255), 4.f * s);
        draw_kara_close_x(out_dl, ImVec2((cmn.x + cmx.x) * 0.5f, (cmn.y + cmx.y) * 0.5f), s,
                          t::U32(chov ? t::text_primary : t::text_muted));
    };

    if (d.customise_open && !curves_full) {
        d.customise_hover_part = -1;
        constexpr unsigned kTabR = 1u, kTabC = 2u, kTabA = 4u;
        const unsigned cur_tab = anim_view_ ? kTabA : (curve_view_ ? kTabC : kTabR);
        const bool show_stage_view = rail_mode_ == 1 || stage_ui_;
        struct CustomItem {
            int part;
            const char* name;
            unsigned tabs;
            bool stage_only;
        };
        static const CustomItem kAllTab[]{
            {kPartSearch, "Search", kTabR | kTabC | kTabA, false},
            {kPartCollab, "Collab", kTabR | kTabC | kTabA, false},
        };
        static const CustomItem kAllStageView[]{
            {kPartVTools, "Object tools", kTabR | kTabC | kTabA, true},
            {kPartVNav, "View buttons", kTabR | kTabC | kTabA, true},
            {kPartVBall, "View direction", kTabR | kTabC | kTabA, true},
        };
        static const CustomItem kAllTop[]{
            {kPartAnimAdd, "Add", kTabA, false},
            {kPartEdit, "Mark, In and Out", kTabR, false},
            {kPartLift, "Lift to Stage", kTabR, false},
            {kPartCurveSource, "Camera, Move, Face", kTabC, false},
            {kPartAnimRec, "Record and key", kTabA, false},
            {kPartSpeed, "Speed", kTabR | kTabC, false},
            {kPartReadout, "Time and tick", kTabR | kTabC | kTabA, false},
            {kPartCurveNorm, "Normalize", kTabC, false},
            {kPartCurveFit, "Fit and expand", kTabC, false},
            {kPartAnimTools, "Clip tools", kTabA, false},
            {kPartAnimBlend, "Blend", kTabA, false},
            {kPartAnimOverlays, "View overlays", kTabA, false},
            {kPartResume, "Resume", kTabR, false},
        };
        static const CustomItem kAllTime[]{
            {kPartMarks, "Marks and length", kTabR, false},
            {kPartCams, "Cameras", kTabR | kTabC | kTabA, false},
            {kPartKills, "Kills and deaths", kTabR, false},
            {kPartPreview, "Preview and slider", kTabR | kTabC | kTabA, false},
            {kPartFights, "Fights", kTabR, false},
            {kPartSide, "Lane height", kTabR | kTabC | kTabA, false},
        };
        static const CustomItem kAllBot[]{
            {kPartFov, "FOV", kTabR, false},
            {kPartPlayer, "Player", kTabR, false},
            {kPartCamera, "Camera", kTabR | kTabC, false},
            {kPartSeek, "Seek here", kTabR | kTabC, false},
            {kPartCurveEase, "Ease", kTabC, false},
            {kPartCurveUndo, "Undo and redo", kTabC, false},
            {kPartPauseAfter, "Pause after capture", kTabR | kTabC, false},
            {kPartCine, "Play cinematic", kTabR | kTabC, false},
        };
        static constexpr const char* kDrawerNames[kRailTabs]{
            "Camera", "Follow", "Bone", "Look", "Export", "Campaths",
            "Scene",  "Rig",    "FX",
            "Settings", "Library", "Weather",
            "Stage", "Camera", "Camera viewport",
            "Map"
        };
        struct BuiltGroup {
            const char* head;
            std::vector<CustomItem> items;
        };
        struct BuiltCol {
            std::vector<BuiltGroup> groups;
        };
        std::vector<BuiltCol> cols;
        auto make_group = [&](const char* head, const CustomItem* src, std::size_t n) -> BuiltGroup {
            BuiltGroup bg{head, {}};
            for (std::size_t i = 0; i < n; ++i) {
                if ((src[i].tabs & cur_tab) == 0u)
                    continue;
                if (src[i].stage_only && !show_stage_view)
                    continue;
                bg.items.push_back(src[i]);
            }
            return bg;
        };
        {
            BuiltCol col0;
            auto tab_g = make_group("Tab", kAllTab, std::size(kAllTab));
            if (!tab_g.items.empty())
                col0.groups.push_back(std::move(tab_g));
            if (show_stage_view) {
                auto sv_g = make_group("Stage view", kAllStageView, std::size(kAllStageView));
                if (!sv_g.items.empty())
                    col0.groups.push_back(std::move(sv_g));
            }
            if (!col0.groups.empty())
                cols.push_back(std::move(col0));
        }
        auto push_single = [&](const char* head, const CustomItem* src, std::size_t n) {
            auto bg = make_group(head, src, n);
            if (!bg.items.empty()) {
                BuiltCol bc;
                bc.groups.push_back(std::move(bg));
                cols.push_back(std::move(bc));
            }
        };
        push_single("Top row", kAllTop, std::size(kAllTop));
        push_single("Timeline", kAllTime, std::size(kAllTime));
        push_single("Bottom row", kAllBot, std::size(kAllBot));
        {
            BuiltGroup dg{"Drawers", {}};
            const auto& left_list = rail_mode_ == 1 ? rail_stage_left_ : rail_replay_left_;
            const auto& right_list = rail_mode_ == 1 ? rail_stage_right_ : rail_replay_right_;
            auto add_drawer_list = [&](const std::vector<unsigned>& list) {
                for (unsigned tab : list) {
                    if (tab < kRailTabs)
                        dg.items.push_back({int(kPartDrawerBase + tab), kDrawerNames[tab], cur_tab,
                                            false});
                }
            };
            add_drawer_list(left_list);
            add_drawer_list(right_list);
            if (!dg.items.empty()) {
                BuiltCol bc;
                bc.groups.push_back(std::move(dg));
                cols.push_back(std::move(bc));
            }
        }
        constexpr float kRowH = 38.f;
        constexpr float kHeadH = 26.f;
        constexpr float kGroupGap = 16.f;
        float max_col_h = kHeadH + kRowH;
        for (const auto& bc : cols) {
            float h = 0.f;
            for (std::size_t gi = 0; gi < bc.groups.size(); ++gi) {
                if (gi > 0)
                    h += kGroupGap;
                h += kHeadH + float(bc.groups[gi].items.size()) * kRowH;
            }
            max_col_h = std::max(max_col_h, h);
        }
        ImVec2 po{};
        ImDrawList* pdl = nullptr;
        begin_kara_panel("##kara-customise-panel", 62.f + max_col_h + 22.f, d.custom_panel_offset,
                         "Customise", "Click a part to hide it or bring it back", 156.f,
                         "##kara-custom-close", d.customise_open, po, pdl);
        static const char* const kPresetLabels[3]{"Full", "Minimal", "Mine"};
        int pre = d.customise_preset == 2                  ? 2
                  : d.bar_hidden_mask == 0u                ? 0
                  : d.bar_hidden_mask == kMinimalBarMask   ? 1
                                                           : 2;
        k::At(738, 12);
        if (k::Segmented("##kara-custom-presets", &pre, kPresetLabels, 3, 210)) {
            d.customise_preset = pre;
            d.bar_hidden_mask = pre == 0 ? 0u : pre == 1 ? kMinimalBarMask : d.bar_mine_mask;
        }
        const bool reset_disabled = d.bar_hidden_mask == 0u && rail_bar_offset_.x == 0.f &&
                                    rail_bar_offset_.y == 0.f && d.bar_lane_h == 32.f &&
                                    !d.any_sections_customized();
        ImGui::SetCursorScreenPos(ImVec2(po.x + 958.f * s, po.y + 15.f * s));
        if (ImGui::InvisibleButton("##kara-custom-reset", ImVec2(76.f * s, 28.f * s)) && !reset_disabled) {
            d.bar_hidden_mask = 0u;
            d.customise_preset = 0;
            d.bar_lane_h = 32.f;
            rail_bar_offset_ = ImVec2();
            d.custom_panel_offset = ImVec2();
            d.reset_all_sections(true);
            save_layout();
        }
        {
            const bool rhov = !reset_disabled && ImGui::IsItemHovered();
            const ImVec2 rmn = ImGui::GetItemRectMin(), rmx = ImGui::GetItemRectMax();
            if (rhov)
                pdl->AddRectFilled(rmn, rmx, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const ImU32 rcol = reset_disabled ? rail_theme::U32(90, 90, 96, 160)
                                              : t::U32(rhov ? t::text_primary : t::text_muted);
            draw_kara_reset_icon(pdl, ImVec2(rmn.x + 16.f * s, (rmn.y + rmx.y) * 0.5f), s, rcol);
            k::PaintText(pdl, k::Role::BodyMedium, "Reset",
                         ImVec2(rmn.x + 28.f * s, rmn.y + 6.5f * s), 15.f, rcol);
        }
        char pic_speed_buf[16]{};
        const float live_spd = state.playback_speed > 0.f ? float(state.playback_speed) : 1.f;
        if (std::abs(live_spd - std::round(live_spd)) < 0.01f)
            std::snprintf(pic_speed_buf, sizeof(pic_speed_buf), "%.0fx", live_spd);
        else
            std::snprintf(pic_speed_buf, sizeof(pic_speed_buf), "%.2gx", live_spd);
        char pic_time_buf[24]{};
        if (anim_view_ || curve_view_) {
            std::snprintf(pic_time_buf, sizeof(pic_time_buf), "%.1f",
                          anim_view_ ? anim_panel_time() : double(lite_shot_time_));
        } else {
            const double pic_rate = (have_info && info.tick_rate > 0.0) ? info.tick_rate : 64.0;
            const std::int64_t pic_tick =
                state.tick > 0 ? state.tick : (have_info ? info.start_tick : 0);
            const double pic_sec = double(pic_tick) / pic_rate;
            format_replay_mmss(pic_sec, pic_time_buf, sizeof(pic_time_buf));
        }

        ImTextureID pic_hero_tex = (ImTextureID)0;
        if (replay_player_filter_ >= 0) {
            char hm[128]{};
            if (editor_player_hero_model(unsigned(replay_player_filter_), hm, sizeof(hm)) && hm[0])
                pic_hero_tex = k::HeroPortraitTexture(hm);
        }

        const int num_cols = std::max(1, int(cols.size()));
        const float col_gap = num_cols >= 5 ? 10.f : 16.f;
        const float cw_col = (1080.f - col_gap * float(num_cols - 1)) / float(num_cols);
        const bool tight_5 = num_cols >= 5;
        const float pic_l = tight_5 ? 6.f : 8.f;
        const float pic_w = tight_5 ? 40.f : 46.f;
        const float lbl_l = tight_5 ? 52.f : 62.f;
        const float eye_r = tight_5 ? 13.f : 16.f;
        for (int c = 0; c < num_cols; ++c) {
            const float cx = 20.f + float(c) * (cw_col + col_gap);
            const auto& col = cols[std::size_t(c)];
            float gy = 62.f;
            for (std::size_t gi = 0; gi < col.groups.size(); ++gi) {
                if (gi > 0)
                    gy += kGroupGap;
                const auto& grp = col.groups[gi];
                const int n_rows = int(grp.items.size());
                k::At(cx, gy);
                k::Text(grp.head, t::text_primary, k::Role::Label, 18);
                const float card_y = gy + kHeadH;
                const float card_h = float(n_rows) * kRowH;
                pdl->AddRectFilled(ImVec2(po.x + cx * s, po.y + card_y * s),
                                   ImVec2(po.x + (cx + cw_col) * s, po.y + (card_y + card_h) * s),
                                   t::U32(t::bg_field_soft), 8.f * s);
                for (int r = 0; r < n_rows; ++r) {
                    const auto& item = grp.items[std::size_t(r)];
                    const bool on = part_visible(d.bar_hidden_mask, item.part);
                    const float ry = card_y + float(r) * kRowH;
                    ImGui::SetCursorScreenPos(ImVec2(po.x + cx * s, po.y + ry * s));
                    char rid[48];
                    std::snprintf(rid, sizeof(rid), "##custom-part-%d", item.part);
                    if (ImGui::InvisibleButton(rid, ImVec2(cw_col * s, kRowH * s))) {
                        const std::uint64_t bit = std::uint64_t(1) << unsigned(item.part);
                        if (on)
                            d.bar_hidden_mask |= bit;
                        else
                            d.bar_hidden_mask &= ~bit;
                        if (d.bar_hidden_mask == 0u) {
                            d.customise_preset = 0;
                        } else if (d.bar_hidden_mask == kMinimalBarMask) {
                            d.customise_preset = 1;
                        } else {
                            d.bar_mine_mask = d.bar_hidden_mask;
                            d.customise_preset = 2;
                        }
                    }
                    const bool rhov = ImGui::IsItemHovered();
                    if (rhov)
                        d.customise_hover_part = item.part;
                    const ImVec2 rmn = ImGui::GetItemRectMin(), rmx = ImGui::GetItemRectMax();
                    if (rhov)
                        pdl->AddRectFilled(rmn, rmx, rail_theme::U32(31, 31, 35, 255),
                                           (r == 0 || r == n_rows - 1) ? 8.f * s : 0.f);
                    if (r + 1 < n_rows)
                        pdl->AddLine(ImVec2(rmn.x, rmx.y), ImVec2(rmx.x, rmx.y),
                                     rail_theme::U32(36, 36, 40, 255), s);
                    const ImVec2 tmn(rmn.x + pic_l * s, rmn.y + 6.f * s);
                    const ImVec2 tmx(rmn.x + (pic_l + pic_w) * s, rmn.y + 32.f * s);
                    if (on) {
                        pdl->AddRectFilled(tmn, tmx, rail_theme::U32(10, 10, 11, 255), 5.f * s);
                    } else {
                        pdl->AddRect(tmn, tmx, rail_theme::U32(52, 52, 58, 255), 5.f * s, 0, s);
                    }
                    draw_kara_customise_pic(
                        pdl, ImVec2((tmn.x + tmx.x) * 0.5f, (tmn.y + tmx.y) * 0.5f), s, item.part,
                        on, pic_speed_buf, pic_time_buf, rail_mode_ == 1, pic_hero_tex);
                    const float lbl_w_d = std::max(24.f, cw_col - lbl_l - eye_r - 10.f);
                    char fit_lbl[64]{};
                    fit_text_ellipsis(item.name, lbl_w_d, k::Role::Body, fit_lbl, sizeof(fit_lbl));
                    k::PaintText(
                        pdl, k::Role::Body, fit_lbl, ImVec2(rmn.x + lbl_l * s, rmn.y + 11.f * s),
                        16.f, t::U32(on ? (rhov ? t::text_primary : t::text_hover) : t::text_dim));
                    draw_kara_eye(pdl, ImVec2(rmx.x - eye_r * s, (rmn.y + rmx.y) * 0.5f), s, on,
                                  on ? t::U32(rhov ? t::text_primary : t::text_muted)
                                     : rail_theme::U32(106, 106, 112, 255));
                }
                gy = card_y + card_h;
            }
        }
        k::EndRegion();
        finish_floating_panel_drag(d.custom_panel_offset, d.custom_panel_raw_offset,
                                   d.custom_panel_drag_active, s);
        ImGui::End();
        ImGui::PopStyleVar();
    }

    if (d.shortcuts_open && !curves_full) {
        d.customise_hover_part = -1;
        const char* mode_title = curve_view_ ? "Curves" : anim_view_ ? "Anim" : "Replay";
        const float cap_x = 20.f + std::ceil(k::TextWidth(mode_title, k::Role::Title)) + 16.f;
        ImVec2 po{};
        ImDrawList* pdl = nullptr;
        begin_kara_panel("##kara-keys-panel", 472.f, d.keys_panel_offset, mode_title,
                         "Point at a row to see it on the bar", cap_x, "##kara-keys-close",
                         d.shortcuts_open, po, pdl);

        const ImVec2 a0(po.x + 20.f * s, po.y + 58.f * s);
        const ImVec2 a1(po.x + 1100.f * s, po.y + 186.f * s);
        pdl->AddRectFilled(a0, a1, t::U32(t::bg_field_soft), 8.f * s);
        const float aw = 1040.f;
        pdl->AddRectFilled(ImVec2(a0.x + 20.f * s, a0.y + 22.f * s),
                           ImVec2(a0.x + (20.f + aw) * s, a0.y + 38.f * s),
                           t::U32(t::Rgb(0x26262A)));
        pdl->AddLine(ImVec2(a0.x + 20.f * s, a0.y + 66.f * s),
                     ImVec2(a0.x + (20.f + aw) * s, a0.y + 66.f * s),
                     t::U32(t::Rgb(0x2C2C30)), s);
        pdl->AddRectFilled(ImVec2(a0.x + 20.f * s, a0.y + 72.f * s),
                           ImVec2(a0.x + (20.f + aw) * s, a0.y + 84.f * s),
                           t::U32(t::Rgb(0x1F1F23)), 6.f * s);
        struct AnaCallout {
            const char* name;
            const char* note;
            int sym;
            int part;
        };
        static const AnaCallout kAnaRep[8]{
            {"In to Out", "Loop range", 0, kPartEdit},
            {"Camera", "Click to seek", 1, kPartCams},
            {"Current cam", "Where you are", 2, kPartCams},
            {"Kill", "Silver top pin", 3, kPartKills},
            {"Death", "Coral bottom pin", 4, kPartKills},
            {"Fight", "4+ kills in 12 s", 5, kPartFights},
            {"Zoom bar", "Visible window", 6, kPartPreview},
            {"Side bar", "Lane height", 7, kPartSide},
        };
        static const AnaCallout kAnaCur[8]{
            {"In to Out", "Visible span", 0, kPartPreview},
            {"Camera", "Click to seek", 1, kPartCams},
            {"Current cam", "Selected key", 2, kPartCams},
            {"Key", "Drag up or down", 8, -1},
            {"Selected key", "White with ring", 9, -1},
            {"Tangent handle", "Shapes the ease", 10, kPartCurveEase},
            {"Zoom bar", "Visible window", 6, kPartPreview},
            {"Side bar", "Lane height", 7, kPartSide},
        };
        static const AnaCallout kAnaAni[8]{
            {"In to Out", "Timeline span", 0, kPartPreview},
            {"Camera", "Click to seek", 1, kPartCams},
            {"Current cam", "Where you are", 2, kPartCams},
            {"Clip", "Drag edge to trim", 11, kPartAnimTools},
            {"Key", "Drag in time", 12, kPartAnimRec},
            {"Effect", "Stage FX strip", 13, kPartAnimAdd},
            {"Zoom bar", "Visible window", 6, kPartPreview},
            {"Side bar", "Lane height", 7, kPartSide},
        };
        const AnaCallout* ana_items =
            curve_view_ ? kAnaCur : anim_view_ ? kAnaAni : kAnaRep;
        for (int i = 0; i < 8; ++i) {
            const float cell_w = aw / 8.f;
            const float cell_x0 = 20.f + float(i) * cell_w;
            const float cx = cell_x0 + cell_w * 0.5f;
            const float sx = a0.x + cx * s;
            const ImVec2 h0(a0.x + cell_x0 * s, a0.y + 4.f * s);
            const ImVec2 h1(a0.x + (cell_x0 + cell_w) * s, a1.y - 4.f * s);
            if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(h0, h1, false)) {
                pdl->AddRectFilled(h0, h1, t::U32(ImVec4(1.f, 1.f, 1.f, 0.05f)), 6.f * s);
                if (ana_items[i].part >= 0)
                    d.customise_hover_part = ana_items[i].part;
            }
            float sy = a0.y + 52.f * s;
            const int sym = ana_items[i].sym;
            if (sym == 0) {
                sy = a0.y + 30.f * s;
                pdl->AddRectFilled(ImVec2(sx - 34.f * s, sy - 8.f * s),
                                   ImVec2(sx + 34.f * s, sy + 8.f * s),
                                   t::U32(ImVec4(47.f / 255.f, 92.f / 255.f, 183.f / 255.f, 0.59f)));
                pdl->AddLine(ImVec2(sx - 34.f * s, sy - 8.f * s),
                             ImVec2(sx - 34.f * s, sy + 8.f * s), t::U32(t::pin_kill), 2.5f * s);
                pdl->AddLine(ImVec2(sx + 34.f * s, sy - 8.f * s),
                             ImVec2(sx + 34.f * s, sy + 8.f * s), t::U32(t::pin_kill), 2.5f * s);
            } else if (sym == 1 || sym == 2) {
                const bool active = sym == 2;
                pdl->AddRectFilled(ImVec2(sx - 10.f * s, sy - 9.f * s),
                                   ImVec2(sx + 10.f * s, sy + 9.f * s),
                                   active ? t::U32(t::playhead) : t::U32(t::bg_field_soft), 4.f * s);
                pdl->AddRect(ImVec2(sx - 10.f * s, sy - 9.f * s),
                             ImVec2(sx + 10.f * s, sy + 9.f * s),
                             active ? t::U32(t::playhead) : t::U32(t::check_on_rim), 4.f * s, 0, s);
                k::PaintText(pdl, k::Role::Small, active ? "4" : "2",
                             ImVec2(sx - 3.5f * s, sy - 6.5f * s), 13.f,
                             active ? t::U32(t::bg_surface) : t::U32(t::text_muted));
            } else if (sym == 3 || sym == 4) {
                const bool is_k = sym == 3;
                const ImU32 col = t::U32(is_k ? t::pin_kill : t::pin_death);
                pdl->AddLine(ImVec2(sx, sy - 9.f * s), ImVec2(sx, sy + 9.f * s), col, 2.f * s);
                pdl->AddCircleFilled(ImVec2(sx, is_k ? sy - 7.f * s : sy + 7.f * s), 3.f * s, col, 12);
            } else if (sym == 5) {
                sy = a0.y + 78.f * s;
                pdl->AddRectFilled(ImVec2(sx - 20.f * s, sy - 6.f * s),
                                   ImVec2(sx + 20.f * s, sy + 6.f * s),
                                   t::U32(ImVec4(245.f / 255.f, 166.f / 255.f, 76.f / 255.f, 0.43f)),
                                   2.f * s);
            } else if (sym == 6) {
                sy = a0.y + 78.f * s;
                pdl->AddRectFilled(ImVec2(sx - 30.f * s, sy - 6.f * s),
                                   ImVec2(sx + 30.f * s, sy + 6.f * s),
                                   t::U32(t::Rgb(0x2C2C30)), 6.f * s);
                pdl->AddRect(ImVec2(sx - 30.f * s, sy - 6.f * s),
                             ImVec2(sx + 30.f * s, sy + 6.f * s), t::U32(t::pin_kill), 6.f * s, 0, s);
            } else if (sym == 7) {
                pdl->AddRectFilled(ImVec2(sx - 4.f * s, a0.y + 26.f * s),
                                   ImVec2(sx + 4.f * s, a0.y + 78.f * s),
                                   t::U32(t::Rgb(0x34343A)), 3.f * s);
            } else if (sym == 8) {
                const ImVec2 dm[4]{ImVec2(sx, sy - 5.5f * s), ImVec2(sx + 5.5f * s, sy),
                                   ImVec2(sx, sy + 5.5f * s), ImVec2(sx - 5.5f * s, sy)};
                pdl->AddConvexPolyFilled(dm, 4, t::U32(t::Rgb(0xF0525A)));
            } else if (sym == 9) {
                pdl->AddCircle(ImVec2(sx, sy), 8.f * s, t::U32(t::text_primary), 18, 1.3f * s);
                const ImVec2 dm[4]{ImVec2(sx, sy - 5.f * s), ImVec2(sx + 5.f * s, sy),
                                   ImVec2(sx, sy + 5.f * s), ImVec2(sx - 5.f * s, sy)};
                pdl->AddConvexPolyFilled(dm, 4, t::U32(t::text_primary));
            } else if (sym == 10) {
                pdl->AddLine(ImVec2(sx - 18.f * s, sy), ImVec2(sx + 18.f * s, sy),
                             t::U32(t::text_muted), 1.3f * s);
                pdl->AddCircleFilled(ImVec2(sx - 18.f * s, sy), 3.5f * s, t::U32(t::bg_surface), 14);
                pdl->AddCircle(ImVec2(sx - 18.f * s, sy), 3.5f * s, t::U32(t::pin_kill), 14, 1.3f * s);
                pdl->AddCircleFilled(ImVec2(sx + 18.f * s, sy), 3.5f * s, t::U32(t::bg_surface), 14);
                pdl->AddCircle(ImVec2(sx + 18.f * s, sy), 3.5f * s, t::U32(t::pin_kill), 14, 1.3f * s);
            } else if (sym == 11) {
                pdl->AddRectFilled(ImVec2(sx - 34.f * s, sy - 9.f * s),
                                   ImVec2(sx + 34.f * s, sy + 9.f * s),
                                   t::U32(t::Rgb(0x25262B)), 4.f * s);
                pdl->AddRect(ImVec2(sx - 34.f * s, sy - 9.f * s),
                             ImVec2(sx + 34.f * s, sy + 9.f * s),
                             t::U32(t::border_chip), 4.f * s, 0, s);
            } else if (sym == 12) {
                const ImVec2 dm[4]{ImVec2(sx, sy - 5.5f * s), ImVec2(sx + 5.5f * s, sy),
                                   ImVec2(sx, sy + 5.5f * s), ImVec2(sx - 5.5f * s, sy)};
                pdl->AddConvexPolyFilled(dm, 4, t::U32(t::key_gold));
            } else if (sym == 13) {
                pdl->AddRectFilled(ImVec2(sx - 34.f * s, sy - 9.f * s),
                                   ImVec2(sx + 34.f * s, sy + 9.f * s),
                                   t::U32(t::Rgb(0x3B2B5C)), 4.f * s);
                pdl->AddRect(ImVec2(sx - 34.f * s, sy - 9.f * s),
                             ImVec2(sx + 34.f * s, sy + 9.f * s),
                             t::U32(t::Rgb(0x7A5BB5)), 4.f * s, 0, s);
            }
            pdl->AddLine(ImVec2(sx, sy + 11.f * s), ImVec2(sx, a0.y + 92.f * s),
                         t::U32(t::Rgb(0x5D5D5D)), s);
            const float nw = k::TextWidth(ana_items[i].name, k::Role::BodyMedium);
            const float dw = k::TextWidth(ana_items[i].note, k::Role::Small);
            k::PaintText(pdl, k::Role::BodyMedium, ana_items[i].name,
                         ImVec2(sx - nw * 0.5f * s, a0.y + 94.f * s), 15.f, t::U32(t::text_primary));
            k::PaintText(pdl, k::Role::Small, ana_items[i].note,
                         ImVec2(sx - dw * 0.5f * s, a0.y + 110.f * s), 13.f, t::U32(t::text_dim));
        }

        struct KeyRow {
            const char* what;
            const char* how;
            bool is_kbd;
            int pic;
            int part;
        };
        auto fmt_single = [](char* dst, std::size_t n, const char* k) -> const char* {
            std::snprintf(dst, n, "%s", (k && k[0]) ? k : "Unbound");
            return dst;
        };
        auto fmt_pair = [](char* dst, std::size_t n, const char* a, const char* b) -> const char* {
            std::snprintf(dst, n, "%s / %s", (a && a[0]) ? a : "Unbound",
                          (b && b[0]) ? b : "Unbound");
            return dst;
        };
        char kb_play[32]{}, kb_sb[32]{}, kb_sf[32]{}, kb_pv[32]{}, kb_nv[32]{};
        char kb_in[32]{}, kb_out[32]{}, kb_mark[32]{}, kb_loop[32]{}, kb_lclr[32]{};
        char kb_search[32]{}, kb_mv[32]{}, kb_rot[32]{}, kb_scl[32]{}, kb_whisp[32]{};
        action_key_label(EditorAction::PlayPause, kb_play, sizeof(kb_play));
        action_key_label(EditorAction::SeekBack, kb_sb, sizeof(kb_sb));
        action_key_label(EditorAction::SeekForward, kb_sf, sizeof(kb_sf));
        action_key_label(EditorAction::PreviousView, kb_pv, sizeof(kb_pv));
        action_key_label(EditorAction::NextView, kb_nv, sizeof(kb_nv));
        replay_key_label(ReplayKey::LoopIn, kb_in, sizeof(kb_in));
        replay_key_label(ReplayKey::LoopOut, kb_out, sizeof(kb_out));
        replay_key_label(ReplayKey::AddMarker, kb_mark, sizeof(kb_mark));
        replay_key_label(ReplayKey::LoopToggle, kb_loop, sizeof(kb_loop));
        replay_key_label(ReplayKey::LoopClear, kb_lclr, sizeof(kb_lclr));
        scene_key_label(SceneKey::Search, kb_search, sizeof(kb_search));
        scene_key_label(SceneKey::Move, kb_mv, sizeof(kb_mv));
        scene_key_label(SceneKey::Rotate, kb_rot, sizeof(kb_rot));
        scene_key_label(SceneKey::Scale, kb_scl, sizeof(kb_scl));
        scene_key_label(SceneKey::Whisper, kb_whisp, sizeof(kb_whisp));
        char row_play[48]{}, row_step[64]{}, row_cams[64]{}, row_io[64]{}, row_mark[32]{};
        char row_loop[32]{}, row_lclr[32]{}, row_search[32]{}, row_xform[96]{};
        if (!kb_play[0] || std::strcmp(kb_play, "Space") == 0)
            std::snprintf(row_play, sizeof(row_play), "Space");
        else
            std::snprintf(row_play, sizeof(row_play), "Space / %s", kb_play);
        fmt_pair(row_step, sizeof(row_step), kb_sb, kb_sf);
        fmt_pair(row_cams, sizeof(row_cams), kb_pv, kb_nv);
        fmt_pair(row_io, sizeof(row_io), kb_in, kb_out);
        fmt_single(row_mark, sizeof(row_mark), kb_mark);
        fmt_single(row_loop, sizeof(row_loop), kb_loop);
        fmt_single(row_lclr, sizeof(row_lclr), kb_lclr);
        fmt_single(row_search, sizeof(row_search), kb_search);
        std::snprintf(row_xform, sizeof(row_xform), "%s / %s / %s / %s",
                      kb_mv[0] ? kb_mv : "-", kb_rot[0] ? kb_rot : "-",
                      kb_scl[0] ? kb_scl : "-", kb_whisp[0] ? kb_whisp : "-");
        const KeyRow kRep0[]{{"Play / pause", row_play, true, 0, kPartSpeed},
                             {"Step ticks", row_step, true, 1, kPartReadout},
                             {"Previous / next camera", row_cams, true, 2, kPartCams},
                             {"Jump stops menu", "Right-click |< >|", false, 3, kPartReadout},
                             {"Scrub playhead", "Drag ruler", false, 4, kPartReadout},
                             {"Go to a camera", "Click chip", false, 5, kPartCams}};
        static const KeyRow kRep1[]{{"Zoom timeline", "Mouse wheel", false, 6, kPartPreview},
                                    {"Pan timeline", "Right-drag ruler", false, 6, kPartPreview},
                                    {"Fit entire range", "Double-click ruler", false, 6, kPartPreview},
                                    {"Resize lane height", "Drag side bar", false, 7, kPartSide},
                                    {"Move / dock bar", "Drag / dbl-click bg", false, 8, -1},
                                    {"See through overlay", "Hold RMB", false, 9, -1}};
        const KeyRow kRep2[]{{"Set In / Out", row_io, true, 10, kPartEdit},
                             {"Add bookmark", row_mark, true, 11, kPartMarks},
                             {"Loop In to Out", row_loop, true, 12, kPartEdit},
                             {"Clear In and Out", row_lclr, true, 13, kPartEdit},
                             {"Quick search", row_search, true, 14, kPartSearch},
                             {"Hide / show timeline", "Click chevron", false, 15, -1}};
        const KeyRow kCur0[]{{"Play / pause", "Space", true, 0, kPartReadout},
                             {"Previous / next key", row_cams, true, 2, kPartCams},
                             {"Move key value", "Drag diamond", false, 16, -1},
                             {"Shape curve handle", "Drag circle", false, 17, kPartCurveEase},
                             {"Solo channel", "Click gutter row", false, 18, -1},
                             {"Expand to window", "Shift+`", true, 19, kPartCurveFit}};
        static const KeyRow kCur1[]{{"Zoom timeline", "Mouse wheel", false, 6, kPartPreview},
                                    {"Pan graph", "Right-drag plot", false, 6, kPartPreview},
                                    {"Fit curves to view", "Click Fit", false, 19, kPartCurveFit},
                                    {"Normalize channels", "Click Normalize", false, 20, kPartCurveNorm},
                                    {"Delete speed key", "Del", true, 21, -1},
                                    {"Undo / redo edit", "Ctrl+Z / Y", true, 22, kPartCurveUndo}};
        const KeyRow kCur2[]{{"Linear / Easy / Step", "Bottom Ease seg", false, 18, kPartCurveEase},
                             {"Add speed key", "Click Add key", false, 27, -1},
                             {"Switch curve source", "Camera / Move / Face", false, 25, kPartCurveSource},
                             {"Toggle loop", row_loop, true, 12, -1},
                             {"Move / dock bar", "Drag / dbl-click bg", false, 8, -1},
                             {"See through overlay", "Hold RMB", false, 9, -1}};
        static const KeyRow kAni0[]{{"Play / pause", "Space", true, 0, kPartReadout},
                                    {"Add or toggle key", "I", true, 16, kPartAnimRec},
                                    {"Clip tools", "V / B / Y / X / H", true, 23, kPartAnimTools},
                                    {"Delete selected", "Del", true, 21, -1},
                                    {"Split clip at blade", "Click with B", false, 23, kPartAnimTools},
                                    {"Cut / blend camera", "Right-click Cam lane", false, 25, kPartCams}};
        const KeyRow kAni1[]{{"Move / Rotate / Scale", row_xform, true, 24, kPartVTools},
                             {"Look through camera", "C", true, 25, kPartVNav},
                             {"Focus selected", "F", true, 19, kPartVNav},
                             {"Orbit / Pan viewport", "Drag / Shift+Drag", false, 28, kPartVBall},
                             {"Toggle Stage grid", "Grid button", false, 29, kPartVNav},
                             {"Lock track row", "Click row padlock", false, 26, -1}};
        const KeyRow kAni2[]{{"Zoom timeline", "Mouse wheel", false, 6, kPartPreview},
                             {"Pan timeline", "Right-drag or H", false, 6, kPartPreview},
                             {"Resize bar height", "Drag side bar", false, 7, kPartSide},
                             {"Loop range", row_loop, true, 12, -1},
                             {"Quick search", row_search, true, 14, kPartSearch},
                             {"See through overlay", "Hold RMB", false, 9, -1}};
        const char* const kSecTitlesRep[3]{"Playback and cameras", "Navigate", "Marks and range"};
        const char* const kSecTitlesCur[3]{"Keys and handles", "View and zoom", "Curves and timing"};
        const char* const kSecTitlesAni[3]{"Playback and clips", "Stage viewport", "Timeline and tools"};
        const char* const* kSecTitles =
            curve_view_ ? kSecTitlesCur : anim_view_ ? kSecTitlesAni : kSecTitlesRep;
        const KeyRow* const kSecRowsRep[3]{kRep0, kRep1, kRep2};
        const KeyRow* const kSecRowsCur[3]{kCur0, kCur1, kCur2};
        const KeyRow* const kSecRowsAni[3]{kAni0, kAni1, kAni2};
        const KeyRow* const* kSecRows =
            curve_view_ ? kSecRowsCur : anim_view_ ? kSecRowsAni : kSecRowsRep;
        for (int c = 0; c < 3; ++c) {
            const float cx = 20.f + c * 366.f;
            const float cw_col = 348.f;
            k::At(cx, 204);
            k::Text(kSecTitles[c], t::text_primary, k::Role::Label, 18);
            const float cy = 230.f;
            const float rh = 36.f;
            pdl->AddRectFilled(ImVec2(po.x + cx * s, po.y + cy * s),
                               ImVec2(po.x + (cx + cw_col) * s, po.y + (cy + 6 * rh) * s),
                               t::U32(t::bg_field_soft), 8.f * s);
            for (int r = 0; r < 6; ++r) {
                const float ry = cy + r * rh;
                const ImVec2 rm0(po.x + cx * s, po.y + ry * s);
                const ImVec2 rm1(po.x + (cx + cw_col) * s, po.y + (ry + rh) * s);
                const bool rhov = ImGui::IsWindowHovered() &&
                                  ImGui::IsMouseHoveringRect(rm0, rm1, false);
                if (rhov) {
                    pdl->AddRectFilled(rm0, rm1, t::U32(ImVec4(1.f, 1.f, 1.f, 0.05f)), 4.f * s);
                    if (kSecRows[c][r].part >= 0)
                        d.customise_hover_part = kSecRows[c][r].part;
                }
                if (r > 0)
                    pdl->AddLine(ImVec2(po.x + cx * s, po.y + ry * s),
                                 ImVec2(po.x + (cx + cw_col) * s, po.y + ry * s),
                                 t::U32(t::Rgb(0x242428)), s);
                const ImVec2 kmn(po.x + (cx + 8.f) * s, po.y + (ry + 6.f) * s);
                const ImVec2 kmx(po.x + (cx + 46.f) * s, po.y + (ry + 30.f) * s);
                pdl->AddRectFilled(kmn, kmx, t::U32(t::Rgb(0x0A0A0B)), 5.f * s);
                draw_kara_shortcut_pic(pdl, ImVec2((kmn.x + kmx.x) * 0.5f, (kmn.y + kmx.y) * 0.5f),
                                       s, kSecRows[c][r].pic);
                k::PaintText(pdl, k::Role::Body, kSecRows[c][r].what,
                             ImVec2(po.x + (cx + 54.f) * s, po.y + (ry + 10.f) * s), 16.f,
                             t::U32(rhov ? t::text_primary : t::text_hover));
                if (kSecRows[c][r].is_kbd) {
                    const float kw_est =
                        std::max(20.f, std::ceil(k::TextWidth(kSecRows[c][r].how, k::Role::Small)) + 12.f);
                    float out_w = 0.f;
                    draw_kara_kbd(pdl, ImVec2(po.x + (cx + cw_col - kw_est - 10.f) * s,
                                              po.y + (ry + 8.f) * s),
                                  s, kSecRows[c][r].how, out_w);
                } else {
                    const float hw = k::TextWidth(kSecRows[c][r].how, k::Role::Small);
                    k::PaintText(pdl, k::Role::Small, kSecRows[c][r].how,
                                 ImVec2(po.x + (cx + cw_col - hw - 10.f) * s,
                                        po.y + (ry + 11.f) * s),
                                 14.f, t::U32(rhov ? t::text_hover : t::text_muted));
                }
            }
        }
        k::EndRegion();
        finish_floating_panel_drag(d.keys_panel_offset, d.keys_panel_raw_offset,
                                   d.keys_panel_drag_active, s);
        ImGui::End();
        ImGui::PopStyleVar();
    }
}
}
