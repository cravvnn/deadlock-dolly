// Kara's Replay / Stage dual-layout overlay, bound to Dolly's existing editor
// actions and published state (docs/collab/KARA_OVERLAY_SPEC.md and
// docs/collab/KARA_MOTION_GUIDE.md).
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_icons.h"
#include "dolly_rail_design.hpp"
#include "dolly_ui_tokens_generated.hpp"
#include "dolly_rail_tokens_generated.hpp"
#include "dolly_video.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <vector>

namespace dolly {
namespace {
constexpr bool rail_is_action(unsigned tab) noexcept {
    return tab == OverlayPanel::kRailTabModeStage || tab == OverlayPanel::kRailTabModeCamera ||
           tab == OverlayPanel::kRailTabViewport;
}
constexpr rail_icons::Rail rail_icon_for(unsigned tab, bool stage_layout) noexcept {
    switch (tab) {
    case OverlayPanel::kRailTabCamera:     return rail_icons::Rail::Camera;
    case OverlayPanel::kRailTabFollow:     return rail_icons::Rail::Follow;
    case OverlayPanel::kRailTabBone:       return rail_icons::Rail::Bone;
    case OverlayPanel::kRailTabLook:       return rail_icons::Rail::Look;
    case OverlayPanel::kRailTabExport:     return rail_icons::Rail::Export;
    case OverlayPanel::kRailTabCampaths:   return rail_icons::Rail::Campaths;
    case OverlayPanel::kRailTabScene:      return stage_layout ? rail_icons::Rail::SceneCube
                                                               : rail_icons::Rail::Scene;
    case OverlayPanel::kRailTabRig:        return rail_icons::Rail::Rig;
    case OverlayPanel::kRailTabFx:         return rail_icons::Rail::Fx;
    case OverlayPanel::kRailTabSettings:   return rail_icons::Rail::Settings;
    case OverlayPanel::kRailTabLibrary:    return rail_icons::Rail::Library;
    case OverlayPanel::kRailTabWeather:    return rail_icons::Rail::Weather;
    case OverlayPanel::kRailTabModeStage:  return rail_icons::Rail::Stage;
    case OverlayPanel::kRailTabModeCamera: return rail_icons::Rail::Camera;
    case OverlayPanel::kRailTabViewport:   return rail_icons::Rail::Viewport;
    default:                               return rail_icons::Rail::Camera;
    }
}
// Motion tokens (docs/collab/prototype/overlay/js/motion.js).
constexpr float kDrawer400Omega = 18.48f;     // T = 0.34 s, z = 1.0, kick 0.25
constexpr float kDrawer810Omega = 15.71f;     // T = 0.40 s, z = 1.0, kick 0.25
constexpr float kDrawerCloseOmega = 24.17f;   // T = 0.26 s, z = 1.0, kick 0.25
constexpr float kDrawerClose810Omega = 20.94f;// T = 0.30 s, z = 1.0, kick 0.25
constexpr float kHoverInOmega = 28.56f;       // T = 0.22 s, z = 0.9, kick 0.50
constexpr float kHoverOutOmega = 20.94f;      // T = 0.30 s, z = 1.0
constexpr float kPressOmega = 41.89f;         // T = 0.15 s, z = 1.0, scale 0.96
constexpr float kRailSlideOmega = 24.17f;     // Replay <-> Stage mode slide
constexpr float kRailSlotOmega = 28.56f;      // makeRoom: T = 0.22 s, z = 1.0
constexpr float kRailSlackOmega = 90.0f;      // drag-start threshold slack decay
constexpr float kRailClosedSize = 65.0f;
constexpr float kRailHoverPeek = 25.0f;       // Kara hover drop: 65 -> 90 px
constexpr float kRailGap = 5.0f;
constexpr float kRailContactGap = 2.0f;       // contact begins when 5 px gap closes to 2 px
constexpr float kRailPushGive = 10.0f;        // resistance G = 10 px*s (e*G/(G+e))
constexpr float kRailWallD = 16.0f;           // rubber-band D = 16 px*s, c = 0.55
constexpr float kRailPitch = kRailClosedSize + kRailGap; // 70 px
constexpr float kStageBandTop = 12.0f;
constexpr float kStageMinDrawerHeight = 200.0f; // rail.js capCard: max(200, room)
constexpr float kThrowMaxSpeed = 2500.0f;

// A5: rubber-band clamping past rail/band ends (c = 0.55, D = 16 px*s).
float rubber_band_clamp(float v, float lo, float hi, float s) noexcept {
    const float d = kRailWallD * s;
    if (v < lo) {
        const float o = lo - v;
        return lo - (o * d * 0.55f) / (d + 0.55f * o);
    }
    if (v > hi) {
        const float o = v - hi;
        return hi + (o * d * 0.55f) / (d + 0.55f * o);
    }
    return v;
}

// A5: 1:1 coupled contact push on siblings along a 1D button strip.
// `slots[i]` starts at the resting coordinate for item `i`; the held button at
// `held_idx` sits at `held_pos`. When the gap closes below 2 px, neighbours give
// with `e * G / (G + e)` and cascade behind so no gap shrinks below 2 px.
void apply_contact_push(std::vector<float>& drawn, std::size_t held_idx, float held_pos,
                        float s) noexcept {
    const std::size_t n = drawn.size();
    if (held_idx >= n)
        return;
    const float size = kRailClosedSize * s;
    const float min_gap = kRailContactGap * s;
    const float give_g = kRailPushGive * s;
    // Push forward (indices > held_idx).
    if (held_idx + 1 < n) {
        const float overlap = (held_pos + size + min_gap) - drawn[held_idx + 1];
        if (overlap > 0.f) {
            const float shift = (overlap * give_g) / (give_g + overlap);
            drawn[held_idx + 1] += shift;
            for (std::size_t k = held_idx + 2; k < n; ++k) {
                const float min_pos = drawn[k - 1] + size + min_gap;
                if (drawn[k] < min_pos)
                    drawn[k] = min_pos;
            }
        }
    }
    // Push backward (indices < held_idx).
    if (held_idx > 0) {
        const float overlap = (drawn[held_idx - 1] + size + min_gap) - held_pos;
        if (overlap > 0.f) {
            const float shift = (overlap * give_g) / (give_g + overlap);
            drawn[held_idx - 1] -= shift;
            for (std::size_t k = held_idx - 1; k > 0; --k) {
                const float max_pos = drawn[k] - size - min_gap;
                if (drawn[k - 1] > max_pos)
                    drawn[k - 1] = max_pos;
            }
        }
    }
}
} // namespace

float rail_layout_scale(ImVec2 display, float dpi) noexcept {
    const float base = std::max(.25f, std::min(display.x / 1920.f, display.y / 1080.f));
    if (dpi <= 1.0f)
        return base;
    // Follow Windows display scale (Kara #1: match the browser prototype at the
    // same Windows scale, e.g. 1.5x on 2560x1600 16:10 @ 150% DPI instead of
    // shrinking to 1.333x), clamped only so the 1120 px bar (+ 32 px margin)
    // and 820 px vertical budget fit cleanly inside the viewport.
    const float dpi_fit = std::min(
        {dpi, std::max(.25f, (display.x - 32.0f * dpi) / 1120.0f), display.y / 820.0f});
    return std::max(base, dpi_fit);
}
void OverlayPanel::open_rail_tab(unsigned tab, bool animate) noexcept {
    if (tab >= kRailTabs || rail_is_action(tab))
        return;
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto& d = *rail_design_;
    bool in_replay = false, in_stage = false;
    for (unsigned t : rail_replay_left_)
        in_replay |= (t == tab);
    for (unsigned t : rail_replay_right_)
        in_replay |= (t == tab);
    for (unsigned t : rail_stage_left_)
        in_stage |= (t == tab);
    for (unsigned t : rail_stage_right_)
        in_stage |= (t == tab);
    int want_mode = rail_mode_;
    if (in_stage && !in_replay)
        want_mode = 1;
    else if (in_replay && !in_stage)
        want_mode = 0;
    if (want_mode != rail_mode_ || (d.mode_switch.phase != 0 && d.mode_switch.target_mode != want_mode)) {
        d.pending_open_tab = int(tab);
        set_rail_mode(want_mode, animate);
        if (!animate || reduced_motion_) {
            d.pending_open_tab = -1;
            rail_paths_open_ = (tab == kRailTabCampaths);
            rail_selected_ = (tab == kRailTabCampaths) ? -1 : int(tab);
        }
        return;
    }
    d.pending_open_tab = -1;
    rail_paths_open_ = (tab == kRailTabCampaths);
    rail_selected_ = (tab == kRailTabCampaths) ? -1 : int(tab);
}
void OverlayPanel::set_rail_mode(int mode, bool animate) noexcept {
    const int next = mode == 1 ? 1 : 0;
    rail_mode_initialized_ = true;
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto& d = *rail_design_;
    cancel_rail_drag();
    if (!animate || reduced_motion_) {
        rail_selected_ = -1;
        rail_paths_open_ = false;
        rail_mode_ = next;
        d.mode_switch.phase = 0;
        d.mode_switch.target_mode = next;
        d.mode_switch.slide.snap(0.f);
        for (unsigned i = 0; i < kRailTabs; ++i) {
            d.open_spring[i].snap(0.f);
            d.hover_spring[i].snap(0.f);
            d.off_edge_spring[i].snap(0.f);
            d.slot_spring[i].initialized = false;
            d.stage_recede_delay[i] = 0.f;
            d.stage_recede_want[i] = false;
            d.icon_hover[i] = 0.f;
            d.alpha[i] = 0.f;
            d.top_phase[i] = 0;
            d.top_room[i] = d.top_handover[i] = d.top_was_selected[i] = false;
            d.pill_out[i] = 0.f;
        }
        d.stage_fit_spring[0].initialized = false;
        d.stage_fit_spring[1].initialized = false;
        return;
    }
    if (next == rail_mode_ && d.mode_switch.phase == 0)
        return;
    if (d.mode_switch.phase != 0 && d.mode_switch.target_mode == next)
        return;
    d.mode_switch.target_mode = next;
    rail_selected_ = -1;
    rail_paths_open_ = false;
    bool any_open = false;
    for (unsigned i = 0; i < kRailTabs; ++i) {
        const float close_omega = (i == kRailTabLook || i == kRailTabExport || i == kRailTabFx)
                                      ? kDrawerClose810Omega
                                      : kDrawerCloseOmega;
        if (d.open_spring[i].value > 0.01f) {
            d.open_spring[i].set(0.f);
            d.open_spring[i].kick(0.25f, close_omega);
        }
        if (d.open_spring[i].value > 0.10f)
            any_open = true;
    }
    if (any_open) {
        d.mode_switch.phase = 1; // ClosingDrawers first (wait until 90% home = <= 0.10)
    } else {
        d.mode_switch.phase = 2; // SlidingOut (aim OUT + past = 1 + 32/90 per mode.js)
        d.mode_switch.slide.set(1.f + 32.f / 90.f);
        d.mode_switch.slide.kick(0.25f, kDrawerCloseOmega);
    }
}
bool OverlayPanel::rail_drag_active() const noexcept {
    return rail_design_ && rail_design_->drag.active;
}
bool OverlayPanel::cancel_rail_drag() noexcept {
    if (!rail_design_ || (!rail_design_->drag.active && !rail_design_->drag.pending))
        return false;
    auto& drag = rail_design_->drag;
    const bool was_active = drag.active;
    if (was_active) {
        if (drag.mode == 0) {
            rail_replay_left_ = drag.saved_left;
            rail_replay_right_ = drag.saved_right;
        } else {
            rail_stage_left_ = drag.saved_left;
            rail_stage_right_ = drag.saved_right;
        }
        if (drag.tab < kRailTabs) {
            auto& sp = rail_design_->slot_spring[drag.tab];
            sp.value = drag.current_pos;
            sp.velocity = 0.f;
            sp.initialized = true;
        }
    }
    drag.pending = false;
    drag.active = false;
    drag.suppress_click = false;
    drag.tab = ~0u;
    drag.clear_samples();
    return was_active;
}
void OverlayPanel::remap_panel_colors(ImGuiStyle& style) const {
    for (auto& color : style.Colors) {
        const unsigned rgb = (unsigned(std::round(color.x * 255)) << 16) |
                             (unsigned(std::round(color.y * 255)) << 8) |
                             unsigned(std::round(color.z * 255));
        color = panel_color(rgb, color.w);
    }
}
// A picker in rail mode: its own right-side controls in rail styling, plus the
// top rail shifted right by `bar_offset` design pixels.
template <class Controls>
void OverlayPanel::draw_rail_picker(const EditorSnapshot& state, float bar_offset,
                                    Controls&& controls) {
    if (!rail_font_) {
        controls();
        return;
    }
    const ImGuiStyle previous = ImGui::GetStyle();
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_kit::Scope scope(rail_design_->kit);
    rail_kit::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_,
                       rail_font_dpi_, rail_label_, rail_font_px_);
    const float old_scale = panel_scale;
    panel_scale = rail_layout_scale(ImGui::GetIO().DisplaySize, rail_display_dpi_);
    rail_kit::SetScale(panel_scale);
    const auto old_heading = heading_font, old_title = title_font;
    rail_drawing_ = true;
    auto& style = ImGui::GetStyle();
    style.FrameBorderSize = 0;
    style.FrameRounding = 4 * panel_scale;
    remap_panel_colors(style);
    if (rail_heading_)
        heading_font = title_font = rail_heading_;
    ImGui::PushFont(rail_font_);
    controls();
    rail_bar_offset_.x += bar_offset * panel_scale;
    rail_picker_mode_ = true;
    draw_rail(state, rail_background_);
    rail_picker_mode_ = false;
    rail_bar_offset_.x -= bar_offset * panel_scale;
    ImGui::PopFont();
    heading_font = old_heading;
    title_font = old_title;
    rail_drawing_ = false;
    panel_scale = old_scale;
    style = previous;
}
void OverlayPanel::draw_bone_picker(const EditorSnapshot& state, const PickerPortrait& portrait) {
    draw_rail_picker(state, 160, [&] { draw_bone_picker_controls(state, portrait); });
}
void OverlayPanel::draw_object_picker(const EditorSnapshot& state) {
    draw_rail_picker(state, 40, [&] { draw_object_picker_controls(state); });
}
void OverlayPanel::draw_rail(const EditorSnapshot& state, ImTextureID background) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    sync_stage(state);
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto& d = *rail_design_;
    // Stage Collab: the room hears this editor's Anim playback, or the Anim
    // clock mirrors the followed peer's, before any dock reads the clock.
    update_collab_timeline(state);
    k::Scope scope(d.kit);
    k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_, rail_font_dpi_,
                rail_label_, rail_font_px_);
    auto& io = ImGui::GetIO();
    const float old_scale = panel_scale;
    const auto old_font = panel_font, old_heading = heading_font;
    const float s = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    const float origin = (io.DisplaySize.x - 1920 * s) * .5f;
    const float rail_left = std::max(28.f * s, origin + 59.f * s);
    const float rail_right = std::min(io.DisplaySize.x - 28.f * s, origin + 1861.f * s);
    panel_scale = s;
    rail_drawing_ = true;
    rail_background_ = background;
    ambient_particles_rect_ = ImVec4();
    library_rect_ = ImVec4();
    if (rail_font_)
        panel_font = rail_font_;
    if (rail_heading_)
        heading_font = rail_heading_;
    k::SetScale(s);
    // Kara kit.js tooltip pacing: 300 ms before the first one, and the next one is
    // there at once while tooltips are warm (--t-tip-warm 300 ms).
    k::Tooltips().hoverDelay = 0.30f;
    k::Tooltips().warmGrace = 0.30f;
    ImGui::PushFont(panel_font);
    const float font_scale = s / rail_font_dpi_;
    const auto previous = ImGui::GetStyle();
    auto& style = ImGui::GetStyle();
    remap_panel_colors(style);
    style.WindowPadding = ImVec2();
    style.WindowBorderSize = 0;
    style.FrameBorderSize = 0;
    style.FrameRounding = 4 * s;
    style.WindowRounding = 0;
    style.PopupRounding = 6 * s;
    style.PopupBorderSize = std::max(1.f, s);
    style.ScrollbarSize = 8 * s;
    style.Colors[ImGuiCol_Text] = t::text_primary;
    style.Colors[ImGuiCol_PopupBg] = t::bg_field_soft;
    style.Colors[ImGuiCol_Border] = t::border_default;
    style.Colors[ImGuiCol_CheckMark] = t::text_primary;
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ScrollbarGrab] = t::border_default;
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = t::button_hover;
    style.Colors[ImGuiCol_ScrollbarGrabActive] = t::text_dim;
    style.Colors[ImGuiCol_NavCursor] = ImVec4(1.f, 1.f, 1.f, 0.35f);
    style.Colors[ImGuiCol_Header] = t::button_default;
    style.Colors[ImGuiCol_HeaderHovered] = t::button_hover;
    style.Colors[ImGuiCol_HeaderActive] = t::button_pressed;
    style.Colors[ImGuiCol_TextSelectedBg] = ImVec4(1.f, 1.f, 1.f, 0.16f);
    style.Colors[ImGuiCol_ModalWindowDimBg] =
        ImVec4(t::bg_window.x, t::bg_window.y, t::bg_window.z, .6f);

    // Drawer card widths (design px) and tooltip names for all kRailTabs (15).
    // 1-col = 400 (360 content + 20/20 pad), 2-col = 810 (360 + 50 + 360 + 20/20),
    // actions = 65.
    constexpr float widths[kRailTabs]{
        400, 400, 400, 810, 810, 400, // 0..5 Camera, Follow, Bone, Look, Export, Campaths
        400, 400, 810,                // 6..8 Scene, Rig, FX (Stage FX + Live FX filter)
        400, 400, 400,                // 9..11 Settings, Library, Weather
        65,  65,  65                  // 12..14 Stage, Camera, Camera viewport
    };
    constexpr const char* names[kRailTabs]{
        "Camera", "Follow", "Bone", "Look", "Export", "Campaths",
        "Scene",  "Rig",    "FX",
        "Settings", "Library", "Weather",
        "Stage", "Camera", "Camera viewport"
    };
    static_assert(std::size(widths) == kRailTabs && std::size(names) == kRailTabs,
                  "every rail tab needs a width and a name");
    const auto legacy_page = [](unsigned tab) {
        if (tab == kRailTabFx)
            return 3;
        return std::min(int(tab), 4);
    };
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;

    // Debounce transient single-frame state.busy so UI clicks never blink 45% alpha.
    if (state.busy) {
        if (d.busy_since <= 0.0)
            d.busy_since = ImGui::GetTime();
    } else {
        d.busy_since = 0.0;
    }

    // RMB-hold see-through (70 ms over viewport / 200 ms over overlay -> 0.30 alpha,
    // suppresses context menu) + 3D drag see-through (>= 3 px -> 0.30 alpha, keeping PiP solid)
    // + placement tile drag fade (0.14 alpha).
    {
        const double now_t = ImGui::GetTime();
        const float dt = std::min(std::max(io.DeltaTime, 0.f), 0.05f);
        const bool rmb_down = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        const bool rmb_busy = io.WantTextInput || pip_.aim_active || d.sandbox.fly.active ||
                              timeline_panning_ || curve_panning_ || anim_.pan_active;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !rmb_busy) {
            d.rmb_hold_down = true;
            d.rmb_hold_started = now_t;
            d.rmb_hold_active = false;
            d.rmb_hold_suppress_menu = false;
            d.rmb_hold_over_viewport = !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
        }
        if (!rmb_down || rmb_busy) {
            d.rmb_hold_down = false;
            d.rmb_hold_active = false;
        } else if (d.rmb_hold_down && !d.rmb_hold_active) {
            const double delay = d.rmb_hold_over_viewport ? 0.070 : 0.200;
            if (now_t - d.rmb_hold_started >= delay) {
                d.rmb_hold_active = true;
                d.rmb_hold_suppress_menu = true;
            }
        }
        d.drag_3d_see_active =
            (d.sandbox.gizmo.active && d.sandbox.gizmo.moved_3px) ||
            (d.sandbox.ring.active && d.sandbox.ring.moved_3px) ||
            (d.sandbox.ik_drag.active && d.sandbox.ik_drag.moved_3px) ||
            d.sandbox.orbit.active || d.sandbox.fly.active ||
            state.owner == EditorOwner::Flight;
        const float see_target = d.rmb_hold_active ? 0.30f : 1.0f;
        const float fade_target = d.sandbox.drag_active ? 0.14f
                                  : (d.rmb_hold_active || d.drag_3d_see_active) ? 0.30f
                                                                                : 1.0f;
        const float bar_target = d.bar_under_drawer ? 0.40f : 1.0f;
        if (reduced_motion_) {
            d.see_through_alpha = see_target;
            d.ui_fade_alpha = fade_target;
            d.bar_over_alpha = bar_target;
        } else {
            auto smooth = [&](float& val, float target, float tau) {
                val += (target - val) * (1.f - std::exp(-dt / tau));
                if (std::abs(val - target) < 0.002f)
                    val = target;
            };
            smooth(d.see_through_alpha, see_target, 0.06f);
            smooth(d.ui_fade_alpha, fade_target, 0.06f);
            smooth(d.bar_over_alpha, bar_target, bar_target < d.bar_over_alpha ? 0.095f : 0.035f);
        }
        rail_chrome_alpha_ = d.ui_fade_alpha;
    }
    handle_studio_hotkeys(state);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, previous.Alpha * d.ui_fade_alpha);
    bool hovered_ui = false;
    const bool studio_mode = studio_layout_active(state) && !rail_picker_mode_;

    // Z-order layer 0 (lowest chrome): bottom-left status pill sits UNDER drawers & transport.
    {
        const char* status = !state.ready    ? (state.stage ? "Waiting for stage" : "Waiting for replay")
                             : state.busy    ? "Working"
                             : state.playing ? "Playing shot"
                             : state.stage   ? "Live stage"
                             : state.paused  ? "Paused"
                                             : "Playing";
        char tick[48]{};
        if (!state.stage)
            std::snprintf(tick, sizeof(tick), "Replay tick %d", state.tick);
        const float pill_width = 29 + std::ceil(k::TextWidth(status, k::Role::BodyMedium));
        const float status_width =
            36 + pill_width + (tick[0] ? 12 + std::ceil(k::TextWidth(tick)) : 0.f);
        ImGui::SetNextWindowPos(ImVec2(rail_left, io.DisplaySize.y - 42 * s));
        ImGui::SetNextWindowSize(ImVec2(status_width * s, 42 * s));
        ImGui::Begin("##rail-status", nullptr, flags | ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::SetWindowFontScale(font_scale);
        auto* status_draw = ImGui::GetWindowDrawList();
        const auto a = ImGui::GetWindowPos(), b = ImVec2(a.x + status_width * s, io.DisplaySize.y);
        status_draw->AddRectFilled(a, b, t::U32(t::border_soft), 10 * s, ImDrawFlags_RoundCornersTop);
        status_draw->AddRectFilled(ImVec2(a.x + s, a.y + s), ImVec2(b.x - s, b.y),
                                   t::U32(t::bg_surface), 9 * s, ImDrawFlags_RoundCornersTop);
        auto pill = t::button_default, dot = t::text_muted;
        if (state.ready && (state.busy || state.playing || !state.paused)) {
            pill = t::accent_default;
            pill.w = .22f;
            dot = t::accent_hover;
        }
        const ImVec2 pa(a.x + 18 * s, a.y + 11 * s), pb(pa.x + pill_width * s, pa.y + 21 * s);
        status_draw->AddRectFilled(pa, pb, t::U32(pill), 10.5f * s);
        status_draw->AddCircleFilled(ImVec2(pa.x + 11 * s, pa.y + 10.5f * s), 3 * s, t::U32(dot), 24);
        k::PaintText(status_draw, k::Role::BodyMedium, status, ImVec2(pa.x + 20 * s, pa.y + 3 * s), 15,
                     t::U32(t::text_primary));
        if (tick[0])
            k::PaintText(status_draw, k::Role::Body, tick,
                         ImVec2(pa.x + (pill_width + 12) * s, a.y + 13.5f * s), 16,
                         t::U32(t::text_muted));
        if (ImGui::IsWindowHovered()) {
            hovered_ui = true;
            char tip[256];
            std::snprintf(tip, sizeof(tip),
                          "%s\n%s\nF7 Console | F8 Editor | Escape closes drawers, flies, then opens Deadlock's menu",
                          state.shot_name[0] ? state.shot_name : "Untitled shot", state.message);
            k::ShowTooltip(tip);
        }
        ImGui::End();
    }

    // Z-order layer 1: bottom transport bar draws BEFORE open drawers so tall drawers
    // can sit cleanly on top of the bar while the bar fades to 40 % underneath.
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * d.bar_over_alpha);
    draw_kara_transport(state);
    ImGui::PopStyleVar();
    if (state.stage && !state.playing && !studio_collab_open_)
        draw_collab_followers_banner(state);

    if (studio_mode) {
        draw_studio_overlay(state);
    } else {
        studio_strip_reserve_ = 0;
        for (auto& rect : studio_rects_)
            rect = ImVec4();
    }

    // Initialize rail mode on first frame (Stage session starts in Stage layout
    // when using the Kara rail; Replay starts in Replay layout).
    if (!rail_mode_initialized_) {
        rail_mode_ = state.stage ? 1 : 0;
        rail_mode_initialized_ = true;
        d.mode_switch.phase = 0;
        d.mode_switch.target_mode = rail_mode_;
        d.mode_switch.slide.snap(0.f);
    }
    if (!d.mode_switch.slide.initialized)
        d.mode_switch.slide.snap(0.f);

    // Clear all tab/drawer rects before populating active mode's geometry.
    if (!studio_mode) {
        for (unsigned i = 0; i < kRailTabs; ++i) {
            rail_tab_rects_[i] = ImVec4();
            rail_drawer_rects_[i] = ImVec4();
        }
        rail_rig_header_rect_ = ImVec4();
        rail_rig_hairline_ = false;
    }

    // Advance Replay <-> Stage mode switch state machine (exact mode.js:
    // drawers close to <= 0.10 -> pills slide OUT=90 px aimed at OUT+32 ->
    // instant swap + immediate step of arriving slide-in on the same frame).
    if (!studio_mode && d.mode_switch.phase != 0) {
        if (d.mode_switch.phase == 1) {
            bool any_open = false;
            for (unsigned i = 0; i < kRailTabs; ++i) {
                d.open_spring[i].set(0.f);
                if (d.open_spring[i].value > 0.10f)
                    any_open = true;
            }
            if (!any_open || reduced_motion_) {
                d.mode_switch.phase = 2;
                d.mode_switch.slide.set(1.f + 32.f / 90.f);
                d.mode_switch.slide.kick(0.25f, kDrawerCloseOmega);
            }
        }
        if (d.mode_switch.phase == 2) {
            d.mode_switch.slide.set(1.f + 32.f / 90.f);
            d.mode_switch.slide.step(io.DeltaTime, kDrawerCloseOmega, reduced_motion_, true,
                                     0.0005f, 0.005f, 1.0f, 0.f, 1.f + 32.f / 90.f);
            if (d.mode_switch.slide.value >= 1.0f || reduced_motion_) {
                rail_mode_ = d.mode_switch.target_mode;
                d.mode_switch.slide.snap(reduced_motion_ ? 0.f : 1.f);
                d.mode_switch.slide.set(0.f);
                d.mode_switch.slide.kick(0.25f, kDrawer400Omega);
                for (unsigned i = 0; i < kRailTabs; ++i) {
                    d.hover_spring[i].snap(0.f);
                    d.icon_hover[i] = 0.f;
                    d.off_edge_spring[i].snap(0.f);
                    d.slot_spring[i].initialized = false;
                    d.stage_recede_delay[i] = 0.f;
                    d.stage_recede_want[i] = false;
                    d.top_phase[i] = 0;
                    d.top_room[i] = d.top_handover[i] = d.top_was_selected[i] = false;
                    d.pill_out[i] = 0.f;
                }
                d.stage_fit_spring[0].initialized = false;
                d.stage_fit_spring[1].initialized = false;
                d.mode_switch.phase = reduced_motion_ ? 0 : 3;
                if (d.mode_switch.phase == 3)
                    d.mode_switch.slide.step(io.DeltaTime, kDrawer400Omega, false, true,
                                             0.0005f, 0.005f, 1.0f, 0.f, 1.f);
                if (reduced_motion_ && d.pending_open_tab >= 0) {
                    const unsigned pt = unsigned(d.pending_open_tab);
                    d.pending_open_tab = -1;
                    rail_paths_open_ = (pt == kRailTabCampaths);
                    rail_selected_ = (pt == kRailTabCampaths) ? -1 : int(pt);
                }
            }
        } else if (d.mode_switch.phase == 3) {
            d.mode_switch.slide.set(0.f);
            d.mode_switch.slide.step(io.DeltaTime, kDrawer400Omega, reduced_motion_, true,
                                     0.0005f, 0.005f, 1.0f, 0.f, 1.f);
            if (d.mode_switch.slide.settled()) {
                d.mode_switch.slide.snap(0.f);
                d.mode_switch.phase = 0;
                if (d.pending_open_tab >= 0) {
                    const unsigned pt = unsigned(d.pending_open_tab);
                    d.pending_open_tab = -1;
                    rail_paths_open_ = (pt == kRailTabCampaths);
                    rail_selected_ = (pt == kRailTabCampaths) ? -1 : int(pt);
                }
            }
        }
    }
    const float mode_slide = std::clamp(d.mode_switch.slide.value, 0.f, 1.f);
    const bool mode_switching = d.mode_switch.phase != 0;

    // Cancel drag on Escape immediately inside frame (also hooked in escape_rail_drawers).
    if (!studio_mode && d.drag.active && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        cancel_rail_drag();
        escape_handled_frame_ = ImGui::GetFrameCount();
    }

    const float dock_top = rail_bottom_dock_top(state, io.DisplaySize, s);
    const double now_sec = ImGui::GetTime();

    // Helper: measure a drawer off-screen before its first open so its exact
    // body height is known on frame 0 (eliminates first-frame size jumps).
    auto measure_drawer = [&](unsigned tab, float content_width, bool side_drawer) {
        if (rail_is_action(tab) || d.measured[tab])
            return;
        char measure_id[40];
        std::snprintf(measure_id, sizeof(measure_id), "##rail-measure%u", tab);
        const float win_w = side_drawer ? (content_width + 20.f) * s : widths[tab] * s;
        ImGui::SetNextWindowPos(ImVec2(-40000, -40000));
        ImGui::SetNextWindowSize(ImVec2(win_w, 4000 * s));
        ImGui::Begin(measure_id, nullptr,
                     flags | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::SetWindowFontScale(font_scale);
        const int previous_page = lite_page_;
        lite_page_ = legacy_page(tab);
        ImGui::BeginDisabled();
        float header_block = 0;
        if (tab == kRailTabRig) {
            k::BeginRegion(ImGui::GetWindowPos(), content_width);
            draw_rig_drawer(state, true, true);
            rail_rig_header_height_ = k::EndRegion();
            header_block = rail_rig_header_height_ + 12.f;
        }
        k::BeginRegion(ImVec2(ImGui::GetWindowPos().x,
                              ImGui::GetWindowPos().y + header_block * s),
                       content_width);
        draw_kara_drawer(state, tab, true);
        rail_body_height_[tab] = tab != kRailTabRig  ? d.used_height
                                 : d.used_height > 0 ? header_block + d.used_height
                                                     : rail_rig_header_height_;
        ImGui::EndDisabled();
        lite_page_ = previous_page;
        ImGui::End();
        d.measured[tab] = true;
    };

    // Helper: update button drag state for a closed button hit rect.
    auto check_drag_start = [&](unsigned tab, int mode, int group, float origin_axis,
                                const ImRect& hit, bool can_drag) {
        if (!can_drag || mode_switching || d.drag.active || d.drag.pending)
            return;
        if (ImGui::IsMouseClicked(0) && hit.Contains(io.MousePos)) {
            d.drag.pending = true;
            d.drag.active = false;
            d.drag.suppress_click = false;
            d.drag.tab = tab;
            d.drag.mode = mode;
            d.drag.origin_group = group;
            d.drag.current_group = group;
            d.drag.press_mouse = io.MousePos;
            d.drag.origin_axis = origin_axis;
            const float mouse_axis = mode == 0 ? io.MousePos.x : io.MousePos.y;
            d.drag.grab_offset = mouse_axis - origin_axis;
            d.drag.current_pos = origin_axis;
            d.drag.raw_pos = origin_axis;
            d.drag.slack.snap(0.f);
            d.drag.clear_samples();
            if (mode == 0) {
                d.drag.saved_left = rail_replay_left_;
                d.drag.saved_right = rail_replay_right_;
            } else {
                d.drag.saved_left = rail_stage_left_;
                d.drag.saved_right = rail_stage_right_;
            }
        }
    };

    // =========================================================================
    // REPLAY LAYOUT (Top-left: Camera, Follow, Bone, Look, Campaths;
    //                Top-right: Stage, Settings, Export)
    // =========================================================================
    if (!studio_mode && rail_mode_ == 0) {
        bool drag_just_released = false;
        if (d.drag.pending && d.drag.mode == 0) {
            const float min_x = rail_left;
            const float max_x = rail_right - kRailClosedSize * s;
            if (!ImGui::IsMouseDown(0)) {
                if (d.drag.active) {
                    // A7: 100 ms ring-buffer throw velocity + projection (0.1 s * v),
                    // capped at 1 extra slot past release slot.
                    const float throw_v = d.drag.compute_velocity(now_sec, kThrowMaxSpeed * s);
                    auto& vec = d.drag.current_group == 0 ? rail_replay_left_ : rail_replay_right_;
                    auto it = std::find(vec.begin(), vec.end(), d.drag.tab);
                    if (it != vec.end() && std::abs(throw_v) > 350.f * s) {
                        const std::size_t idx = std::size_t(it - vec.begin());
                        const float group_x0 =
                            d.drag.current_group == 0
                                ? min_x
                                : rail_right -
                                      (float(vec.size()) * kRailClosedSize +
                                       float(vec.size() > 0 ? vec.size() - 1 : 0) * kRailGap) *
                                          s;
                        const float projected_center =
                            d.drag.current_pos + kRailClosedSize * 0.5f * s + 0.1f * throw_v;
                        const int target_slot = int(std::floor(
                            (projected_center - group_x0) / (kRailPitch * s)));
                        if (throw_v < 0.f && target_slot < int(idx) && idx > 0)
                            std::swap(vec[idx], vec[idx - 1]);
                        else if (throw_v > 0.f && target_slot > int(idx) && idx + 1 < vec.size())
                            std::swap(vec[idx], vec[idx + 1]);
                    }
                    if (d.drag.tab < kRailTabs) {
                        auto& sp = d.slot_spring[d.drag.tab];
                        sp.value = d.drag.current_pos;
                        sp.velocity = throw_v;
                        sp.initialized = true;
                    }
                    save_layout();
                    drag_just_released = true;
                }
                d.drag.pending = false;
                d.drag.active = false;
                d.drag.tab = ~0u;
                d.drag.clear_samples();
            } else {
                const float mouse_x = io.MousePos.x;
                const float axis_dist = std::abs(io.MousePos.x - d.drag.press_mouse.x);
                if (!d.drag.active && axis_dist > 4.f * s) {
                    d.drag.active = true;
                    d.drag.suppress_click = true;
                    rail_selected_ = -1;
                    rail_paths_open_ = false;
                    // A18: slack offset decays the 5 px threshold jump smoothly to 0.
                    const float target_now = mouse_x - d.drag.grab_offset;
                    d.drag.slack.snap(d.drag.origin_axis - target_now);
                    d.drag.slack.set(0.f);
                    d.drag.clear_samples();
                    d.drag.push_sample(now_sec, target_now);
                }
                if (d.drag.active) {
                    d.drag.slack.step(io.DeltaTime, kRailSlackOmega, reduced_motion_, true, 0.25f,
                                      1.f);
                    const float raw_x = mouse_x - d.drag.grab_offset + d.drag.slack.value;
                    d.drag.raw_pos = raw_x;
                    d.drag.current_pos = rubber_band_clamp(raw_x, min_x, max_x, s);
                    d.drag.push_sample(now_sec, d.drag.current_pos);
                    const float cx = d.drag.current_pos + kRailClosedSize * 0.5f * s;
                    // Allow moving a button between top-left and top-right sides.
                    const float left_end =
                        min_x + float(rail_replay_left_.size()) * kRailPitch * s;
                    const float right_start =
                        rail_right - float(rail_replay_right_.size()) * kRailPitch * s;
                    const float mid = (left_end + right_start) * 0.5f;
                    if (d.drag.current_group == 0 && cx > mid && rail_replay_left_.size() > 1) {
                        auto it = std::find(rail_replay_left_.begin(), rail_replay_left_.end(),
                                            d.drag.tab);
                        if (it != rail_replay_left_.end()) {
                            rail_replay_left_.erase(it);
                            rail_replay_right_.insert(rail_replay_right_.begin(), d.drag.tab);
                            d.drag.current_group = 1;
                        }
                    } else if (d.drag.current_group == 1 && cx < mid &&
                               rail_replay_right_.size() > 1) {
                        auto it = std::find(rail_replay_right_.begin(), rail_replay_right_.end(),
                                            d.drag.tab);
                        if (it != rail_replay_right_.end()) {
                            rail_replay_right_.erase(it);
                            rail_replay_left_.push_back(d.drag.tab);
                            d.drag.current_group = 0;
                        }
                    }
                    // A5: hop at half a pitch (35 px*s) instead of waiting for full overlap.
                    auto& vec = d.drag.current_group == 0 ? rail_replay_left_ : rail_replay_right_;
                    auto it = std::find(vec.begin(), vec.end(), d.drag.tab);
                    if (it != vec.end()) {
                        std::size_t idx = std::size_t(it - vec.begin());
                        const float group_x0 =
                            d.drag.current_group == 0
                                ? min_x
                                : rail_right -
                                      (float(vec.size()) * kRailClosedSize +
                                       float(vec.size() > 0 ? vec.size() - 1 : 0) * kRailGap) *
                                          s;
                        const float half_pitch = kRailPitch * 0.5f * s;
                        while (idx > 0) {
                            const float own_slot = group_x0 + float(idx) * kRailPitch * s;
                            if (d.drag.current_pos < own_slot - half_pitch) {
                                std::swap(vec[idx], vec[idx - 1]);
                                --idx;
                            } else {
                                break;
                            }
                        }
                        while (idx + 1 < vec.size()) {
                            const float own_slot = group_x0 + float(idx) * kRailPitch * s;
                            if (d.drag.current_pos > own_slot + half_pitch) {
                                std::swap(vec[idx], vec[idx + 1]);
                                ++idx;
                            } else {
                                break;
                            }
                        }
                    }
                }
            }
        } else if (!ImGui::IsMouseDown(0)) {
            d.drag.suppress_click = false;
        }

        // Kara rail.js topOpen() (12-18 "make replay like stage"): room first, then the
        // drawer. The slot takes its drawer's width at once and the pills beside it glide
        // aside (drawerClose); OUT_SEEN 110 ms later, if anything moved, the drawer comes
        // down from the top edge with its card held still and uncovered by the moving
        // handle. A drawer it replaces goes up first (inWait 120 / 185 ms) and hands its
        // room over in the same glide. Closing plays it back: up first, then the room.
        constexpr float kOutSeen = 0.110f;
        // A drawer that hands its room over keeps it until the drawer that replaces it
        // takes it (that one waits inWait, then makes its room). Should it never come
        // (it left that side of the rail meanwhile), the room goes back on its own at
        // most kHandoverGrace after it was due, so a slot is never held open for good.
        constexpr float kHandoverGrace = 0.25f;
        auto in_wait = [&](unsigned tab) { return widths[tab] > 400.f ? 0.185f : 0.120f; };
        auto top_selected = [&](unsigned tab) {
            return !rail_is_action(tab) && !mode_switching &&
                   (tab == kRailTabCampaths ? rail_paths_open_ : rail_selected_ == int(tab));
        };
        auto in_right = [&](unsigned tab) {
            return std::find(rail_replay_right_.begin(), rail_replay_right_.end(), tab) !=
                   rail_replay_right_.end();
        };
        auto slot_width = [&](unsigned tab) {
            return d.top_room[tab] && !rail_is_action(tab) ? widths[tab] : kRailClosedSize;
        };
        // A right-rail slot hangs from its right edge: a change of its own width does not
        // move it (rail.js flipSlots measures the right edge there).
        auto set_room = [&](unsigned tab, bool on) {
            if (d.top_room[tab] == on)
                return;
            const float before = slot_width(tab);
            d.top_room[tab] = on;
            auto& sp = d.slot_spring[tab];
            if (sp.initialized && in_right(tab)) {
                const float shift = (slot_width(tab) - before) * s;
                sp.value -= shift;
                sp.target -= shift;
            }
        };
        auto slide_open = [&](unsigned tab) {
            auto& sp = d.open_spring[tab];
            if (!sp.initialized || reduced_motion_) {
                sp.snap(1.f);
                return;
            }
            if (sp.value <= 0.f) { // out of sight: back from the edge
                sp.value = 0.f;
                sp.velocity = std::max(sp.velocity, 0.f);
            }
            sp.set(1.f);
            sp.kick(0.25f, widths[tab] > 400.f ? kDrawer810Omega : kDrawer400Omega);
        };
        auto slide_close = [&](unsigned tab, float past) {
            auto& sp = d.open_spring[tab];
            if (!sp.initialized || reduced_motion_) {
                sp.snap(0.f);
                return;
            }
            sp.set(-past);
            sp.kick(0.25f, widths[tab] > 400.f ? kDrawerClose810Omega : kDrawerCloseOmega);
        };
        // The slot edge every tab hangs from, for "did anything move" (rail.js: moved).
        auto anchors = [&](float* out) {
            float x = 0.f;
            for (unsigned tab : rail_replay_left_) {
                out[tab] = x;
                x += slot_width(tab) + kRailGap;
            }
            x = 0.f;
            for (auto it = rail_replay_right_.rbegin(); it != rail_replay_right_.rend(); ++it) {
                out[*it] = x;
                x -= slot_width(*it) + kRailGap;
            }
        };
        auto make_room = [&](unsigned tab, bool right) {
            float before[kRailTabs]{}, after[kRailTabs]{};
            anchors(before);
            for (unsigned o = 0; o < kRailTabs; ++o)
                if (o != tab && d.top_handover[o] && in_right(o) == right) {
                    d.top_handover[o] = false;
                    d.top_phase[o] = 0;
                    set_room(o, false);
                }
            set_room(tab, true);
            anchors(after);
            bool moved = false;
            for (unsigned o = 0; o < kRailTabs; ++o)
                moved |= std::abs(after[o] - before[o]) >= 0.5f;
            if (moved && !reduced_motion_) {
                d.top_phase[tab] = 2;
                d.open_delay[tab] = kOutSeen;
            } else {
                d.top_phase[tab] = 3;
                slide_open(tab);
            }
        };
        {
            const unsigned order_n = unsigned(rail_replay_left_.size() + rail_replay_right_.size());
            std::vector<unsigned> order;
            order.reserve(order_n);
            order.insert(order.end(), rail_replay_left_.begin(), rail_replay_left_.end());
            order.insert(order.end(), rail_replay_right_.begin(), rail_replay_right_.end());
            bool closed_now[kRailTabs]{};
            for (unsigned tab : order) { // drawers that close this frame go up first
                if (top_selected(tab) || !d.top_was_selected[tab])
                    continue;
                d.top_was_selected[tab] = false;
                closed_now[tab] = true;
                const unsigned char ph = d.top_phase[tab];
                if (ph == 1) {
                    d.top_phase[tab] = 0;
                    for (unsigned o = 0; o < kRailTabs; ++o)
                        if (d.top_handover[o]) { // nobody takes that room now: give it back
                            d.top_handover[o] = false;
                            d.top_phase[o] = 0;
                            set_room(o, false);
                        }
                } else if (ph == 2 || reduced_motion_) {
                    d.top_phase[tab] = 0;
                    set_room(tab, false);
                    slide_close(tab, 0.f);
                } else if (ph == 3) {
                    const float h = std::max(1.f, d.height_spring[tab].value);
                    d.top_phase[tab] = 4;
                    d.close_delay[tab] = in_wait(tab);
                    slide_close(tab, 32.f / h);
                }
            }
            for (unsigned tab : order) { // drawers that open this frame
                if (!top_selected(tab) || d.top_was_selected[tab])
                    continue;
                d.top_was_selected[tab] = true;
                const bool right = in_right(tab);
                float wait = 0.f;
                for (unsigned o : order)
                    if (o != tab && closed_now[o] && in_right(o) == right && d.top_phase[o] == 4) {
                        d.top_handover[o] = true;
                        wait = std::max(wait, in_wait(o));
                    }
                for (unsigned o : order) // bounded: answered after `wait`, else given back
                    if (o != tab && closed_now[o] && in_right(o) == right && d.top_handover[o])
                        d.close_delay[o] = wait + kHandoverGrace;
                if (d.top_phase[tab] == 4) // reopened while its room was still to be given back
                    d.top_phase[tab] = 0;
                d.top_handover[tab] = false;
                if (wait > 0.f && !reduced_motion_) {
                    d.top_phase[tab] = 1;
                    d.open_delay[tab] = wait;
                } else {
                    make_room(tab, right);
                }
            }
            const float dt = std::max(0.f, io.DeltaTime);
            for (unsigned tab : order) {
                switch (d.top_phase[tab]) {
                case 1:
                    if ((d.open_delay[tab] -= dt) <= 0.f)
                        make_room(tab, in_right(tab));
                    break;
                case 2:
                    if ((d.open_delay[tab] -= dt) <= 0.f) {
                        d.top_phase[tab] = 3;
                        slide_open(tab);
                    }
                    break;
                case 4:
                    if ((d.close_delay[tab] -= dt) <= 0.f) {
                        d.top_phase[tab] = 0;
                        d.top_handover[tab] = false;
                        set_room(tab, false);
                    }
                    break;
                default:
                    break;
                }
            }
        }

        // Step springs and lay out both top-rail groups (left flows right from
        // rail_left; right hangs from rail_right).
        struct TopItem {
            unsigned tab;
            int group;
            bool selected;
            bool shown;       // the drawer is out (or on its way out / in)
            float progress;   // the slide: 0 out of sight, 1 open
            float hover;
            float slot_w;     // screen px
            float drawer_h;   // screen px, card + handle
            float target_height;
            float max_height;
            float pad;
            float content_width;
            float target_x;
            float draw_x;
            bool scroll;
        };
        std::vector<TopItem> items;
        items.reserve(rail_replay_left_.size() + rail_replay_right_.size());

        auto build_top_item = [&](unsigned tab, int group) -> TopItem {
            TopItem it{};
            it.tab = tab;
            it.group = group;
            const bool action = rail_is_action(tab);
            it.selected = top_selected(tab);
            if (tab == kRailTabCampaths && !it.selected)
                d.clear = false;
            const bool wide = widths[tab] > 400.f;
            auto& open_sp = d.open_spring[tab];
            if (!open_sp.initialized)
                open_sp.snap(0.f);
            const bool opening = open_sp.target > 0.5f;
            const float open_omega = opening ? (wide ? kDrawer810Omega : kDrawer400Omega)
                                             : (wide ? kDrawerClose810Omega : kDrawerCloseOmega);
            // walls: never drawn below the top edge (no gap above the card), never further
            // up than `past` beyond it
            open_sp.step(io.DeltaTime, open_omega, reduced_motion_, true, 0.0005f, 0.005f, 1.f,
                         std::min(0.f, open_sp.target), 1.f);
            if (!opening && open_sp.settled())
                open_sp.snap(0.f);
            auto& hov_sp = d.hover_spring[tab];
            if (!hov_sp.initialized)
                hov_sp.snap(0.f);
            const bool hov_in = hov_sp.target > 0.5f;
            hov_sp.step(io.DeltaTime, hov_in ? kHoverInOmega : kHoverOutOmega, reduced_motion_,
                        true, 0.001f, 0.06f, hov_in ? 0.9f : 1.0f);
            auto& prs_sp = d.press_spring[tab];
            if (!prs_sp.initialized)
                prs_sp.snap(1.f);
            prs_sp.step(io.DeltaTime, kPressOmega, reduced_motion_, true, 0.001f, 0.004f);
            it.progress = std::clamp(open_sp.value, 0.f, 1.f);
            it.shown = !action && (it.progress > 0.f || d.top_phase[tab] == 3);
            it.hover = std::clamp(hov_sp.value, 0.f, 1.f);
            // the pill: out in --t-pop-out (90 ms) under its open drawer, back in
            // --t-reveal-in (120 ms) under the closing one
            const bool pill_gone = d.top_phase[tab] == 3;
            d.pill_out[tab] = reduced_motion_ ? (pill_gone ? 1.f : 0.f)
                              : pill_gone     ? std::min(1.f, d.pill_out[tab] + io.DeltaTime / 0.09f)
                                              : std::max(0.f, d.pill_out[tab] - io.DeltaTime / 0.12f);
            it.pad = 20.f;
            it.content_width = action ? 0.f : (widths[tab] - 2.f * it.pad);
            measure_drawer(tab, it.content_width, false);
            const float wanted_height =
                action ? kRailClosedSize
                       : (rail_body_height_[tab] + it.pad + (it.pad - 1.f) + 64.f);
            auto& h_sp = d.height_spring[tab];
            if (!h_sp.initialized || !it.shown)
                h_sp.snap(wanted_height);
            else {
                h_sp.set(wanted_height);
                h_sp.step(io.DeltaTime, wide ? kDrawer810Omega : kDrawer400Omega, reduced_motion_,
                          true, 0.5f, 2.0f);
            }
            it.target_height = h_sp.value * s;
            // Kara 12-18: open drawers reach 12 px above window bottom (over transport bar).
            it.max_height = std::max(160 * s, io.DisplaySize.y - 12 * s);
            it.scroll = !action && (wanted_height * s > it.max_height + 0.5f);
            it.drawer_h = std::min(it.target_height, it.max_height);
            it.slot_w = slot_width(tab) * s;
            return it;
        };

        // Left group: flows left -> right starting at rail_left.
        float lx = rail_left;
        for (unsigned tab : rail_replay_left_) {
            if (rail_picker_mode_ && tab != kRailTabCampaths)
                continue;
            TopItem it = build_top_item(tab, 0);
            it.target_x = lx;
            lx += it.slot_w + kRailGap * s;
            items.push_back(it);
        }
        // Right group: hangs flush right at origin + 1861 * s.
        if (!rail_picker_mode_) {
            std::vector<TopItem> right_items;
            right_items.reserve(rail_replay_right_.size());
            float total_w = 0.f;
            for (std::size_t i = 0; i < rail_replay_right_.size(); ++i) {
                TopItem it = build_top_item(rail_replay_right_[i], 1);
                total_w += it.slot_w + (i ? kRailGap * s : 0.f);
                right_items.push_back(it);
            }
            float rx = rail_right - total_w;
            for (auto& it : right_items) {
                it.target_x = rx;
                rx += it.slot_w + kRailGap * s;
                items.push_back(it);
            }
        }

        // Resolve visual X: every slot whose place changes glides there from where it
        // was drawn (rail.js flipSlots: drawerClose, kick 0.25); exact contact push
        // while a pill is dragged (makeRoom).
        const bool top_drag = d.drag.active && d.drag.mode == 0;
        for (auto& it : items) {
            auto& sp = d.slot_spring[it.tab];
            if (top_drag && d.drag.tab == it.tab) {
                it.draw_x = d.drag.current_pos;
                sp.snap(it.draw_x);
                continue;
            }
            if (!sp.initialized)
                sp.snap(it.target_x);
            const float omega = top_drag ? kRailSlotOmega : kDrawerCloseOmega;
            if (std::abs(sp.target - it.target_x) > 0.01f) {
                sp.set(it.target_x, true);
                if (!top_drag && std::abs(sp.value - it.target_x) >= 0.5f)
                    sp.kick(0.25f, omega);
            }
            sp.step(io.DeltaTime, omega, reduced_motion_, true, 0.5f, 2.0f);
            it.draw_x = sp.value;
        }
        // A5: coupled 1:1 contact push on the active top-rail group while dragging.
        if (top_drag) {
            std::vector<std::size_t> group_indices;
            std::vector<float> group_pos;
            std::size_t held_local = ~std::size_t(0);
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (items[i].group != d.drag.current_group)
                    continue;
                if (items[i].tab == d.drag.tab)
                    held_local = group_indices.size();
                group_indices.push_back(i);
                group_pos.push_back(items[i].draw_x);
            }
            if (held_local < group_pos.size()) {
                apply_contact_push(group_pos, held_local, d.drag.current_pos, s);
                for (std::size_t k = 0; k < group_indices.size(); ++k) {
                    if (k == held_local)
                        continue;
                    items[group_indices[k]].draw_x = group_pos[k];
                    d.slot_spring[items[group_indices[k]].tab].value = group_pos[k];
                }
            }
        }

        // Draw top-rail pills and drawers (held dragged pill drawn last so it sits on top).
        auto draw_top_item = [&](const TopItem& it) {
            const unsigned tab = it.tab;
            const bool action = rail_is_action(tab);
            const bool held = top_drag && d.drag.tab == tab;
            const float slide_y = std::round(90.f * s * mode_slide);
            const float slot_x = std::round(it.draw_x);
            const float slot_r = std::round(it.draw_x + it.slot_w);
            // The pill sits at the slot's own edge (left rail: left, right rail: right).
            const float pill_x = it.group == 1 ? slot_r - std::round(kRailClosedSize * s) : slot_x;
            const float pill_r = pill_x + std::round(kRailClosedSize * s);
            const float pill_h = std::round((kRailClosedSize + kRailHoverPeek * it.hover) * s);
            const float pill_alpha = 1.f - d.pill_out[tab];
            // The drawer: card + 64 px handle, pushed up out of sight by (1 - p) of its height.
            const float drawer_bottom = std::round(it.drawer_h * it.progress);
            const bool drawer_vis = it.shown && drawer_bottom > 0.5f;
            const bool pill_vis = pill_alpha > 0.001f || !drawer_vis;
            float wx0 = pill_x, wx1 = pill_r, wh = pill_vis ? pill_h : 0.f;
            if (drawer_vis) {
                wx0 = pill_vis ? std::min(wx0, slot_x) : slot_x;
                wx1 = pill_vis ? std::max(wx1, slot_r) : slot_r;
                wh = std::max(wh, drawer_bottom);
            }
            wh = std::max(wh, 1.f);
            char id[40];
            std::snprintf(id, sizeof(id), "##rail-tab%u", tab);
            ImGui::SetNextWindowPos(ImVec2(wx0, -slide_y));
            ImGui::SetNextWindowSize(ImVec2(wx1 - wx0, wh));
            const bool hidden = mode_slide > 0.99f;
            ImGui::Begin(id, nullptr,
                         flags | (hidden ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
            if (held)
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImGui::SetWindowFontScale(font_scale);
            auto* dl = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetWindowPos();
            const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
            const float top = a.y;
            const bool vp_active = (tab == kRailTabViewport && pip_open());
            hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);

            // ---- the pill (under its drawer): 65 x 90 body hanging 25 px above the edge,
            // card fill, 1 px #161616 sides and bottom, icon 23 px 21 px from the bottom.
            // No grey hover fill (Kara 12-10): hover is the drop and the icon going white.
            // The press scales the body about the screen edge.
            if (pill_vis) {
                const int v0 = dl->VtxBuffer.Size;
                auto faded = [&](ImVec4 c) {
                    c.w *= pill_alpha;
                    return t::U32(c);
                };
                const ImU32 rim = faded(t::border_soft);
                const ImU32 fill = faded(vp_active ? t::button_default : t::bg_surface);
                const ImVec2 p0(pill_x, top), p1(pill_r, top + pill_h);
                dl->AddRectFilled(p0, p1, rim, 31 * s, ImDrawFlags_RoundCornersBottom);
                dl->AddRectFilled(ImVec2(p0.x + s, p0.y), ImVec2(p1.x - s, p1.y - s), fill, 30 * s,
                                  ImDrawFlags_RoundCornersBottom);
                const float icon_lit = vp_active ? 1.f : d.icon_hover[tab];
                rail_icons::DrawRail(dl, rail_icon_for(tab, false),
                                     ImVec2((p0.x + p1.x) * .5f, p1.y - 32.5f * s), s,
                                     faded(t::Mix(t::text_muted, t::text_primary, icon_lit)));
                const float press = d.press_spring[tab].value;
                if (std::abs(press - 1.f) > 0.0005f) {
                    const ImVec2 o((p0.x + p1.x) * .5f, top);
                    for (int v = v0; v < dl->VtxBuffer.Size; ++v) {
                        ImVec2& p = dl->VtxBuffer[v].pos;
                        p = ImVec2(o.x + (p.x - o.x) * press, o.y + (p.y - o.y) * press);
                    }
                }
            }

            // ---- the drawer: the card held still (drifting the last 24 px with the edge)
            // and cut at the handle's top; its content settles in from transparent and
            // 10 px up on the slide's own progress (rail.js REVEAL), top to bottom.
            if (drawer_vis) {
                const ImVec2 d0(slot_x, top), d1(slot_r, top + drawer_bottom);
                dl->AddRectFilled(d0, d1, t::U32(t::border_soft), 31 * s,
                                  ImDrawFlags_RoundCornersBottom);
                dl->AddRectFilled(ImVec2(d0.x + s, d0.y), ImVec2(d1.x - s, d1.y - s),
                                  t::U32(t::bg_surface), 30 * s, ImDrawFlags_RoundCornersBottom);
                const float handle_top = d1.y - 64.f * s;
                const float p = it.progress;
                if (!action && handle_top > top + 0.5f) {
                    lite_page_ = legacy_page(tab);
                    const float drift = reduced_motion_ ? 0.f : (1.f - p) * 24.f * s;
                    const float content_top = top + it.pad * s - drift;
                    ImGui::PushClipRect(ImVec2(d0.x, top), ImVec2(d1.x, handle_top), true);
                    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                    ImGui::BeginDisabled(!it.selected || p < .75f);
                    const int v0 = dl->VtxBuffer.Size;
                    ImGui::SetCursorScreenPos(ImVec2(slot_x + it.pad * s, content_top));
                    const float body_height = std::max(1.f, it.drawer_h - (it.pad + 64.f) * s);
                    if (it.scroll) {
                        const float scroll_width =
                            it.content_width * s + style.ScrollbarSize + 8 * s;
                        ImGui::BeginChild("##drawer-scroll", ImVec2(scroll_width, body_height),
                                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                    }
                    k::BeginRegion(ImGui::GetCursorScreenPos(), it.content_width);
                    draw_kara_drawer(state, tab);
                    if (std::abs(rail_body_height_[tab] - d.used_height) > .01f)
                        rail_body_height_[tab] = d.used_height;
                    if (it.scroll) {
                        ImGui::SetCursorPosY(d.used_height * s);
                        ImGui::Dummy(ImVec2(1, 1));
                        ImGui::EndChild();
                    }
                    ImGui::EndDisabled();
                    ImGui::PopStyleVar();
                    ImGui::PopClipRect();
                    if (p < 0.999f) {
                        // REVEAL: unit at = its place top to bottom (~60 px a unit, max 7),
                        // q = (p - 0.1 - 0.045 at) / 0.42, e = 1 - (1 - q)^3, 10 px shift.
                        const float unit = 60.f * s;
                        for (int v = v0; v < dl->VtxBuffer.Size; ++v) {
                            ImDrawVert& vx = dl->VtxBuffer[v];
                            const float at =
                                std::clamp((vx.pos.y - content_top) / unit, 0.f, 7.f);
                            const float q =
                                reduced_motion_ ? p
                                                : std::clamp((p - 0.1f - 0.045f * at) / 0.42f, 0.f, 1.f);
                            const float e = 1.f - (1.f - q) * (1.f - q) * (1.f - q);
                            if (!reduced_motion_)
                                vx.pos.y -= (1.f - e) * 10.f * s;
                            const unsigned al = (vx.col >> IM_COL32_A_SHIFT) & 0xFFu;
                            vx.col = (vx.col & ~IM_COL32_A_MASK) |
                                     (unsigned(float(al) * e + 0.5f) << IM_COL32_A_SHIFT);
                        }
                    }
                }
                // the handle: icon white, 21 px under the handle's top
                if (!action)
                    rail_icons::DrawRail(dl, rail_icon_for(tab, false),
                                         ImVec2((d0.x + d1.x) * .5f, handle_top + 32.5f * s), s,
                                         t::U32(t::text_primary));
            }

            // Hit: the closed pill (with its hover drop) or, while the drawer is out, its handle.
            const bool on_handle = it.selected && drawer_vis;
            const ImRect hit = on_handle
                                   ? ImRect(ImVec2(slot_x, top + drawer_bottom - 64 * s),
                                            ImVec2(slot_r, top + drawer_bottom))
                                   : ImRect(ImVec2(pill_x, top), ImVec2(pill_r, top + pill_h));
            check_drag_start(tab, 0, it.group, it.draw_x, hit,
                             !it.selected && !it.shown && !d.top_room[tab] && !rail_picker_mode_);
            ImGui::SetCursorScreenPos(hit.Min);
            const bool clicked =
                !hidden &&
                ImGui::InvisibleButton("##rail-button", hit.GetSize(), ImGuiButtonFlags_None);
            const bool pressed_now = !hidden && ImGui::IsItemActive() && !on_handle;
            if (pressed_now && d.press_spring[tab].target > 0.99f) {
                d.press_spring[tab].set(0.96f);
                d.press_spring[tab].kick(0.5f, kPressOmega);
            } else if (!pressed_now && d.press_spring[tab].target < 0.99f) {
                d.press_spring[tab].set(1.0f);
            }
            if (clicked && !d.drag.suppress_click && !drag_just_released && !mode_switching) {
                if (tab == kRailTabModeStage) {
                    set_rail_mode(1, true);
                    set_dock_mode(3);
                } else if (tab == kRailTabViewport) {
                    set_pip_open(!pip_open());
                } else if (tab == kRailTabCampaths) {
                    rail_paths_open_ = !rail_paths_open_;
                    d.clear = d.remove = false;
                    if (rail_paths_open_)
                        rail_selected_ = -1;
                } else {
                    rail_selected_ = it.selected ? -1 : int(tab);
                    if (rail_selected_ >= 0)
                        rail_paths_open_ = false;
                    if (tab < 5)
                        lite_page_ = legacy_page(tab);
                }
            }
            const bool hit_hovered = !hidden && ImGui::IsItemHovered();
            if (!hidden) {
                rail_tab_rects_[tab] = ImVec4(hit.Min.x, hit.Min.y, hit.Max.x, hit.Max.y);
                rail_drawer_rects_[tab] = ImVec4(a.x, std::max(0.f, a.y), b.x, b.y);
            }
            if (hit_hovered && !d.drag.active)
                k::ShowTooltip(names[tab]);
            // the pill lets go while its drawer is out (rail.js: it.over = false)
            const bool is_hov = !hidden && !d.drag.active && !it.selected &&
                                ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                                ImGui::IsMouseHoveringRect(ImVec2(pill_x, top),
                                                           ImVec2(pill_r, top + pill_h));
            const float hov_t = is_hov || (held && d.drag.active) ? 1.f : 0.f;
            if (d.hover_spring[tab].target != hov_t) {
                d.hover_spring[tab].set(hov_t);
                if (hov_t > 0.5f)
                    d.hover_spring[tab].kick(0.5f, kHoverInOmega);
            }
            d.icon_hover[tab] = k::Fade(d.icon_hover[tab], hov_t, io.DeltaTime);
            ImGui::End();
        };

        for (const auto& it : items) {
            if (!(top_drag && d.drag.tab == it.tab))
                draw_top_item(it);
        }
        for (const auto& it : items) {
            if (top_drag && d.drag.tab == it.tab)
                draw_top_item(it);
        }
    }

    // =========================================================================
    // STAGE LAYOUT (Left edge: Scene, Library, Weather, FX, Rig;
    //               Right edge: Camera, Camera viewport, Export;
    //               buttons draggable along AND between edges)
    // =========================================================================
    if (!studio_mode && rail_mode_ == 1) {
        constexpr float pad = 20.f, handle_width = 64.f;
        constexpr float narrow_content_width = 360.f;
        constexpr float scroll_gap = 8.f, handle_gap = 12.f;
        const float scroll_lane = scroll_gap + style.ScrollbarSize / s + handle_gap;
        constexpr float header_gap = 12.f;
        // Kara rail.js side edges: the band ends 22 px above the bar's docked top
        // (bandBottom) and starts at max(12, min(84, bandBottom - 700)). The buttons
        // of both edges sit in the middle of the window's height (the taller edge
        // decides); only a bar with less than 75 px free beside it lifts them clear
        // of it (pillBottom). An open drawer is centred too and may reach over the
        // bar, down to 12 px above the window's bottom (dropBottom; the bar fades).
        const float band_end = dock_top - 22.f * s;
        const float band_top = std::max(kStageBandTop * s, std::min(84.f * s, band_end - 700.f * s));
        const float bar_side = (io.DisplaySize.x - 1120.f * s) * .5f;
        const float band_bottom =
            std::max(band_top + kRailClosedSize * s,
                     bar_side >= 75.f * s ? io.DisplaySize.y - 8.f * s : band_end);
        const float drop_bottom =
            std::max(band_top + kStageMinDrawerHeight * s, io.DisplaySize.y - 12.f * s);
        const std::size_t max_edge_n =
            std::max<std::size_t>(1, std::max(rail_stage_left_.size(), rail_stage_right_.size()));
        const float max_edge_h =
            float(max_edge_n) * kRailClosedSize * s + float(max_edge_n - 1) * kRailGap * s;
        const float centered_top =
            std::max(band_top, std::min(std::round((io.DisplaySize.y - max_edge_h) * 0.5f),
                                        band_bottom - max_edge_h));

        // Handle Stage vertical + cross-edge drag-to-reorder before computing slot coordinates.
        bool stage_drag_released = false;
        if (d.drag.pending && d.drag.mode == 1) {
            auto edge_rest_top = [&](const std::vector<unsigned>& v) {
                const float rh = float(v.size()) * kRailClosedSize * s +
                                 float(v.size() > 0 ? v.size() - 1 : 0) * kRailGap * s;
                return std::clamp(centered_top, band_top,
                                  std::max(band_top, band_bottom - rh));
            };
            if (!ImGui::IsMouseDown(0)) {
                if (d.drag.active) {
                    const float throw_v = d.drag.compute_velocity(now_sec, kThrowMaxSpeed * s);
                    auto& vec = d.drag.current_group == 0 ? rail_stage_left_ : rail_stage_right_;
                    auto it = std::find(vec.begin(), vec.end(), d.drag.tab);
                    if (it != vec.end() && std::abs(throw_v) > 350.f * s) {
                        const std::size_t idx = std::size_t(it - vec.begin());
                        const float rtop = edge_rest_top(vec);
                        const float projected_center =
                            d.drag.current_pos + kRailClosedSize * 0.5f * s + 0.1f * throw_v;
                        const int target_slot = int(std::floor(
                            (projected_center - rtop) / (kRailPitch * s)));
                        if (throw_v < 0.f && target_slot < int(idx) && idx > 0)
                            std::swap(vec[idx], vec[idx - 1]);
                        else if (throw_v > 0.f && target_slot > int(idx) && idx + 1 < vec.size())
                            std::swap(vec[idx], vec[idx + 1]);
                    }
                    if (d.drag.tab < kRailTabs) {
                        auto& sp = d.slot_spring[d.drag.tab];
                        sp.value = d.drag.current_pos;
                        sp.velocity = throw_v;
                        sp.initialized = true;
                    }
                    save_layout();
                    stage_drag_released = true;
                }
                d.drag.pending = false;
                d.drag.active = false;
                d.drag.tab = ~0u;
                d.drag.clear_samples();
            } else {
                const float mouse_y = io.MousePos.y;
                const float axis_dist = std::abs(io.MousePos.y - d.drag.press_mouse.y);
                if (!d.drag.active && axis_dist > 4.f * s) {
                    d.drag.active = true;
                    d.drag.suppress_click = true;
                    rail_selected_ = -1;
                    const float target_now = mouse_y - d.drag.grab_offset;
                    d.drag.slack.snap(d.drag.origin_axis - target_now);
                    d.drag.slack.set(0.f);
                    d.drag.clear_samples();
                    d.drag.push_sample(now_sec, target_now);
                }
                if (d.drag.active) {
                    d.drag.slack.step(io.DeltaTime, kRailSlackOmega, reduced_motion_, true, 0.25f,
                                      1.f);
                    const float raw_y = mouse_y - d.drag.grab_offset + d.drag.slack.value;
                    d.drag.raw_pos = raw_y;
                    d.drag.current_pos = rubber_band_clamp(
                        raw_y, band_top, std::max(band_top, band_bottom - kRailClosedSize * s), s);
                    d.drag.push_sample(now_sec, d.drag.current_pos);

                    // Section 7 (12-12): allow dragging Stage side buttons between left & right edges.
                    const float mid_x = io.DisplaySize.x * 0.5f;
                    const float cross_margin = 40.f * s;
                    auto transfer_edge = [&](std::vector<unsigned>& from, std::vector<unsigned>& to,
                                             int new_group) {
                        if (from.size() <= 1)
                            return;
                        auto it = std::find(from.begin(), from.end(), d.drag.tab);
                        if (it == from.end())
                            return;
                        from.erase(it);
                        const float dest_top = edge_rest_top(to);
                        const float cy = d.drag.current_pos + kRailClosedSize * 0.5f * s;
                        std::size_t insert_at = to.size();
                        for (std::size_t i = 0; i < to.size(); ++i) {
                            const float sc =
                                dest_top + float(i) * kRailPitch * s + kRailClosedSize * 0.5f * s;
                            if (cy < sc) {
                                insert_at = i;
                                break;
                            }
                        }
                        to.insert(to.begin() + std::ptrdiff_t(insert_at), d.drag.tab);
                        d.drag.current_group = new_group;
                    };
                    if (d.drag.current_group == 0 && io.MousePos.x > mid_x + cross_margin)
                        transfer_edge(rail_stage_left_, rail_stage_right_, 1);
                    else if (d.drag.current_group == 1 && io.MousePos.x < mid_x - cross_margin)
                        transfer_edge(rail_stage_right_, rail_stage_left_, 0);

                    // A5: hop at half a pitch (35 px*s) along the active edge.
                    auto& vec = d.drag.current_group == 0 ? rail_stage_left_ : rail_stage_right_;
                    auto it = std::find(vec.begin(), vec.end(), d.drag.tab);
                    if (it != vec.end()) {
                        std::size_t idx = std::size_t(it - vec.begin());
                        const float rtop = edge_rest_top(vec);
                        const float half_pitch = kRailPitch * 0.5f * s;
                        while (idx > 0) {
                            const float own_slot = rtop + float(idx) * kRailPitch * s;
                            if (d.drag.current_pos < own_slot - half_pitch) {
                                std::swap(vec[idx], vec[idx - 1]);
                                --idx;
                            } else {
                                break;
                            }
                        }
                        while (idx + 1 < vec.size()) {
                            const float own_slot = rtop + float(idx) * kRailPitch * s;
                            if (d.drag.current_pos > own_slot + half_pitch) {
                                std::swap(vec[idx], vec[idx + 1]);
                                ++idx;
                            } else {
                                break;
                            }
                        }
                    }
                }
            }
        } else if (!ImGui::IsMouseDown(0)) {
            d.drag.suppress_click = false;
        }

        // Draw one vertical edge (edge 0 = left flush x=0, edge 1 = right flush x=DisplaySize.x).
        auto draw_stage_edge = [&](int edge, const std::vector<unsigned>& list) {
            if (list.empty())
                return;
            const std::size_t n = list.size();
            const float rest_stack_h =
                float(n) * kRailClosedSize * s + float(n - 1) * kRailGap * s;
            const float rest_top = std::clamp(centered_top, band_top,
                                              std::max(band_top, band_bottom - rest_stack_h));
            const float open_band_h = std::max(kStageMinDrawerHeight * s, drop_bottom - band_top);
            const float max_drawer_h = open_band_h;
            const bool short_window = false;

            struct SideItem {
                unsigned tab;
                bool action;
                bool selected;
                bool shown;        // the drawer is out (or on its way out / in)
                float progress;    // the slide: 0 out past the edge, 1 open
                float hover;
                float content_width;
                float body_width;
                float open_width;  // design px, card + handle
                float open_height; // screen px
                float height;      // screen px, the slot: the drawer while shown, else the pill
                float target_y;
                float draw_y;
                bool scroll;
            };
            // Kara rail.js waveOpen() (Stage, solo edges): the other buttons of the edge
            // leave first, ring by ring from the chosen one (40 ms, each ring x 0.84),
            // while the chosen one glides to its place in the middle; the drawer comes
            // out straight OUT_SEEN 110 ms after the last ring started. A drawer it
            // replaces goes in first (inWait). Closing plays it back: the drawer goes in,
            // inWait later the buttons return, the nearest first.
            auto in_wait = [&](unsigned tab) { return widths[tab] > 400.f ? 0.185f : 0.120f; };
            auto ring_delay = [](int ring) {
                float t = 0.f, g = 0.040f;
                for (int i = 1; i < ring; ++i) {
                    t += g;
                    g *= 0.84f;
                }
                return t;
            };
            auto slide_out = [&](unsigned tab) {
                auto& sp = d.open_spring[tab];
                if (!sp.initialized || reduced_motion_) {
                    sp.snap(1.f);
                    return;
                }
                sp.value = std::max(sp.value, 0.f); // out of sight: back from the edge
                sp.velocity = std::max(sp.velocity, 0.f);
                sp.set(1.f);
                sp.kick(0.25f, widths[tab] > 400.f ? kDrawer810Omega : kDrawer400Omega);
            };
            {
                float old_wait = 0.f;
                for (std::size_t i = 0; i < n; ++i) { // drawers that close this frame go in first
                    const unsigned tab = list[i];
                    const bool sel =
                        !rail_is_action(tab) && !mode_switching && rail_selected_ == int(tab);
                    if (sel || !d.top_was_selected[tab])
                        continue;
                    d.top_was_selected[tab] = false;
                    auto& sp = d.open_spring[tab];
                    if (d.top_phase[tab] == 3 && !reduced_motion_ && sp.initialized) {
                        d.top_phase[tab] = 4;
                        d.close_delay[tab] = in_wait(tab);
                        old_wait = std::max(old_wait, in_wait(tab));
                        // aims 32 px past the edge, so it still moves as it leaves the screen
                        sp.set(-32.f / std::max(1.f, widths[tab]));
                        sp.kick(0.25f, widths[tab] > 400.f ? kDrawerClose810Omega
                                                           : kDrawerCloseOmega);
                    } else {
                        d.top_phase[tab] = 0;
                        if (sp.value <= 0.f || reduced_motion_)
                            sp.snap(0.f);
                        else
                            sp.set(0.f);
                    }
                }
                for (std::size_t i = 0; i < n; ++i) { // drawers that open this frame
                    const unsigned tab = list[i];
                    const bool sel =
                        !rail_is_action(tab) && !mode_switching && rail_selected_ == int(tab);
                    if (!sel || d.top_was_selected[tab])
                        continue;
                    d.top_was_selected[tab] = true;
                    d.stage_anchor_tab[edge] = -1; // centre it afresh
                    int last_ring = 0;
                    for (std::size_t j = 0; j < n; ++j)
                        if (j != i)
                            last_ring = std::max(last_ring, std::abs(int(j) - int(i)));
                    const bool reopened = d.top_phase[tab] == 4;
                    const float wait =
                        reopened ? 0.f
                        : n > 1  ? old_wait + ring_delay(last_ring) + 0.110f
                                 : old_wait;
                    if (reduced_motion_ || wait <= 0.f) {
                        d.top_phase[tab] = 3;
                        slide_out(tab);
                    } else {
                        d.top_phase[tab] = 1;
                        d.open_delay[tab] = wait;
                    }
                }
                const float dt = std::max(0.f, io.DeltaTime);
                for (std::size_t i = 0; i < n; ++i) {
                    const unsigned tab = list[i];
                    if (d.top_phase[tab] == 1 && (d.open_delay[tab] -= dt) <= 0.f) {
                        d.top_phase[tab] = 3;
                        slide_out(tab);
                    } else if (d.top_phase[tab] == 4 && (d.close_delay[tab] -= dt) <= 0.f) {
                        d.top_phase[tab] = 0;
                    }
                }
            }
            std::vector<SideItem> items(n);
            int open_idx = -1, closing_idx = -1;
            for (std::size_t i = 0; i < n; ++i) {
                auto& it = items[i];
                it.tab = list[i];
                it.action = rail_is_action(it.tab);
                it.selected = !it.action && !mode_switching && rail_selected_ == int(it.tab);
                if (it.selected)
                    open_idx = int(i);
                else if (d.top_phase[it.tab] == 4)
                    closing_idx = int(i);

                // Export (4) = 810 card (770 content), FX (8) = 720 card (680 content),
                // Scene, Library, Weather, Rig, Settings = 400 card (360 content).
                const float target_content =
                    it.action ? 0.f
                    : (it.tab == kRailTabExport) ? 770.f
                    : (it.tab == kRailTabFx)     ? 680.f
                                                 : narrow_content_width;
                it.content_width =
                    it.action ? 0.f
                              : std::min(target_content, std::max(360.f, io.DisplaySize.x / s - 120.f));
                measure_drawer(it.tab, it.content_width, true);

                const bool wide = widths[it.tab] > 400.f;
                auto& open_sp = d.open_spring[it.tab];
                if (!open_sp.initialized)
                    open_sp.snap(0.f);
                const bool opening = open_sp.target > 0.5f;
                const float open_omega = opening ? (wide ? kDrawer810Omega : kDrawer400Omega)
                                                 : (wide ? kDrawerClose810Omega : kDrawerCloseOmega);
                // walls: never drawn off its edge, never further out than `past` beyond it
                open_sp.step(io.DeltaTime, open_omega, reduced_motion_, true, 0.0005f, 0.005f, 1.f,
                             std::min(0.f, open_sp.target), 1.f);
                if (!opening && open_sp.settled())
                    open_sp.snap(0.f);

                auto& hov_sp = d.hover_spring[it.tab];
                if (!hov_sp.initialized)
                    hov_sp.snap(0.f);
                const bool hov_in = hov_sp.target > 0.5f;
                hov_sp.step(io.DeltaTime, hov_in ? kHoverInOmega : kHoverOutOmega, reduced_motion_,
                            true, 0.001f, 0.06f, hov_in ? 0.9f : 1.0f);
                auto& prs_sp = d.press_spring[it.tab];
                if (!prs_sp.initialized)
                    prs_sp.snap(1.f);
                prs_sp.step(io.DeltaTime, kPressOmega, reduced_motion_, true, 0.001f, 0.004f);

                it.progress = std::clamp(open_sp.value, 0.f, 1.f);
                it.shown = !it.action && (it.progress > 0.f || d.top_phase[it.tab] == 3);
                it.hover = std::clamp(hov_sp.value, 0.f, 1.f);
                // the pill: out in --t-pop-out (90 ms) under its open drawer, back in
                // --t-reveal-in (120 ms) under the closing one
                const bool pill_gone = d.top_phase[it.tab] == 3;
                d.pill_out[it.tab] =
                    reduced_motion_ ? (pill_gone ? 1.f : 0.f)
                    : pill_gone     ? std::min(1.f, d.pill_out[it.tab] + io.DeltaTime / 0.09f)
                                    : std::max(0.f, d.pill_out[it.tab] - io.DeltaTime / 0.12f);

                const float wanted_h =
                    it.action ? kRailClosedSize : (rail_body_height_[it.tab] + pad * 2.f);
                auto& h_sp = d.height_spring[it.tab];
                if (!h_sp.initialized || !it.shown)
                    h_sp.snap(wanted_h);
                else {
                    h_sp.set(wanted_h);
                    h_sp.step(io.DeltaTime, wide ? kDrawer810Omega : kDrawer400Omega, reduced_motion_,
                              true, 0.5f, 2.0f);
                }
                it.open_height =
                    it.action ? kRailClosedSize * s
                              : std::clamp(h_sp.value * s, kRailClosedSize * s, max_drawer_h);
                it.scroll = !it.action && (wanted_h * s > max_drawer_h + 0.5f);

                auto& gut_sp = d.gutter_spring[it.tab];
                if (!gut_sp.initialized)
                    gut_sp.snap(it.scroll ? 1.f : 0.f);
                gut_sp.set(it.scroll ? 1.f : 0.f);
                gut_sp.step(io.DeltaTime, kHoverOutOmega, reduced_motion_);

                const float base_body_w = pad * 2.f + it.content_width;
                it.body_width = base_body_w + scroll_lane * std::clamp(gut_sp.value, 0.f, 1.f);
                it.open_width =
                    std::min(it.body_width + handle_width, io.DisplaySize.x / s - 16.f);
                it.height = it.shown ? it.open_height : kRailClosedSize * s;
            }

            // The edge's drawer (open, or closing with its buttons still away) sits in the
            // middle of the window (rail.js: round((H - Hd) / 2) + the handle's drag),
            // never above the band nor below dropBottom; the edge's buttons stack from
            // it. Its button glides there before the drawer comes out.
            const int active_idx = open_idx >= 0 ? open_idx : closing_idx;
            if (active_idx >= 0) {
                const unsigned atab = items[std::size_t(active_idx)].tab;
                const float target_open_h =
                    std::clamp((rail_body_height_[atab] + pad * 2.f) * s,
                               kRailClosedSize * s, max_drawer_h);
                // Until the drawer is fully out it follows its measured height (the
                // body is measured only once it draws), so it lands centred.
                const bool still_opening =
                    open_idx >= 0 && items[std::size_t(open_idx)].progress < .999f;
                if (d.stage_anchor_tab[edge] != int(atab) || still_opening) {
                    d.stage_anchor_y[edge] =
                        std::round((io.DisplaySize.y - target_open_h) * 0.5f);
                    d.stage_anchor_tab[edge] = int(atab);
                }
                const float fit_top = std::max(band_top, drop_bottom - target_open_h);
                if (d.stage_anchor_y[edge] + d.stage_drawer_y_offset * s > fit_top)
                    d.stage_anchor_y[edge] = fit_top - d.stage_drawer_y_offset * s;
            }
            // The other buttons leave and return where they stand (rail.js stay()); only
            // the chosen one rides to the drawer's place and back. They come back once
            // the drawer is in and inWait has passed.
            const bool edge_drawer_busy = open_idx >= 0 || closing_idx >= 0;
            const float rest_group_y = (rest_top + rest_stack_h > band_bottom)
                                           ? std::max(band_top, band_bottom - rest_stack_h)
                                           : rest_top;
            for (std::size_t i = 0; i < n; ++i)
                items[i].target_y = rest_group_y + float(i) * kRailPitch * s;
            if (active_idx >= 0)
                items[std::size_t(active_idx)].target_y = std::clamp(
                    d.stage_anchor_y[edge] + d.stage_drawer_y_offset * s, band_top,
                    std::max(band_top, drop_bottom - items[std::size_t(active_idx)].open_height));

            // Smooth vertical slot glide (never hard-snap on open/close; exact drag 1:1).
            for (auto& it : items) {
                auto& sp = d.slot_spring[it.tab];
                if (d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                    d.drag.tab == it.tab) {
                    it.draw_y = d.drag.current_pos;
                    sp.snap(it.draw_y);
                } else if ((d.stage_drawer_y_dragging && it.selected) ||
                           (it.selected && it.progress > 0.99f && sp.initialized &&
                            sp.settled(2.f * s, 12.f * s))) {
                    sp.snap(it.target_y);
                    it.draw_y = it.target_y;
                } else {
                    if (!sp.initialized)
                        sp.snap(it.target_y);
                    sp.set(it.target_y, true);
                    sp.step(io.DeltaTime, kRailSlotOmega, reduced_motion_, true, 0.5f, 2.0f);
                    it.draw_y = sp.value;
                }
            }
            // A5: coupled 1:1 contact push on this Stage edge while dragging.
            if (d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge) {
                std::vector<float> edge_pos(n);
                std::size_t held_local = ~std::size_t(0);
                for (std::size_t i = 0; i < n; ++i) {
                    edge_pos[i] = items[i].draw_y;
                    if (items[i].tab == d.drag.tab)
                        held_local = i;
                }
                if (held_local < n) {
                    apply_contact_push(edge_pos, held_local, d.drag.current_pos, s);
                    for (std::size_t i = 0; i < n; ++i) {
                        if (i == held_local)
                            continue;
                        items[i].draw_y = edge_pos[i];
                        d.slot_spring[items[i].tab].value = edge_pos[i];
                    }
                }
            }
            // The ring the waves count from: the edge's drawer, or the one that last was.
            int ring_from = active_idx;
            if (ring_from < 0)
                for (std::size_t i = 0; i < n; ++i)
                    if (int(items[i].tab) == d.stage_anchor_tab[edge])
                        ring_from = int(i);

            auto draw_side_item = [&](const SideItem& it, std::size_t idx) {
                const unsigned tab = it.tab;
                const bool held = d.drag.active && d.drag.mode == 1 &&
                                  d.drag.current_group == edge && d.drag.tab == tab;
                // Kara 12-18: wave-recede sibling pills on this edge (40 ms * 0.84^ring)
                // and keep them away until the edge's drawer is in and inWait has passed.
                const bool edge_solo_recede =
                    edge_drawer_busy && int(idx) != active_idx && !it.selected &&
                    it.progress < 0.05f;
                const bool overflows =
                    edge_solo_recede ||
                    (short_window && !it.selected && it.progress < 0.05f &&
                     (it.target_y + kRailClosedSize * s > band_bottom + 1.f));
                if (overflows != d.stage_recede_want[tab]) {
                    d.stage_recede_want[tab] = overflows;
                    const int ring = ring_from >= 0 ? std::abs(int(idx) - ring_from) : 1;
                    d.stage_recede_delay[tab] = reduced_motion_ ? 0.f : ring_delay(ring);
                }
                if (d.stage_recede_delay[tab] > 0.f)
                    d.stage_recede_delay[tab] =
                        std::max(0.f, d.stage_recede_delay[tab] - io.DeltaTime);
                auto& off_sp = d.off_edge_spring[tab];
                if (!off_sp.initialized)
                    off_sp.snap(overflows ? 1.f : 0.f);
                if (d.stage_recede_delay[tab] <= 0.f) {
                    const float target_off = overflows ? 1.f : 0.f;
                    const float off_omega = overflows ? kDrawerCloseOmega : kDrawer400Omega;
                    if (off_sp.target != target_off) {
                        off_sp.set(target_off);
                        off_sp.kick(0.25f, off_omega);
                    }
                }
                off_sp.step(io.DeltaTime, off_sp.target > 0.5f ? kDrawerCloseOmega : kDrawer400Omega,
                            reduced_motion_);
                const float slide_frac = std::max(mode_slide, std::clamp(off_sp.value, 0.f, 1.f));
                const bool hidden = slide_frac > 0.99f && !it.selected;
                const float slide_px = std::round(90.f * s * slide_frac);

                // The pill: body 90 x 65 reaching 25 px past the edge; rest shows 65,
                // hover slides it 25 px out, the press scales it about the edge. The
                // drawer: card + 64 px handle on its outer side, pushed back past the
                // edge by (1 - p) of its width. The window holds whichever shows.
                const float y0 = std::round(it.draw_y);
                const float pill_w = std::round((kRailClosedSize + kRailHoverPeek * it.hover) * s);
                const float pill_h = std::round(kRailClosedSize * s);
                const float pill_alpha = 1.f - d.pill_out[tab];
                const float drawer_w = std::round(it.open_width * s * it.progress);
                const float drawer_h = std::round(y0 + it.open_height) - y0;
                const bool drawer_vis = it.shown && drawer_w > 0.5f;
                const bool pill_vis = pill_alpha > 0.001f || !drawer_vis;
                const float reach =
                    std::max(pill_vis ? pill_w : 0.f, drawer_vis ? drawer_w : 0.f);
                const float win_h =
                    std::max(pill_vis ? pill_h : 0.f, drawer_vis ? drawer_h : 0.f);
                // screen x of the edge, and the direction into the screen
                const float edge_x = edge == 0 ? -slide_px : io.DisplaySize.x + slide_px;
                const float dir = edge == 0 ? 1.f : -1.f;
                auto span = [&](float from, float to) { // offsets in from the edge -> screen x
                    const float x0 = edge_x + dir * from, x1 = edge_x + dir * to;
                    return ImVec2(std::min(x0, x1), std::max(x0, x1));
                };
                const ImVec2 wx = span(0.f, reach);

                char window_id[32];
                std::snprintf(window_id, sizeof(window_id), "##rail-tab%u", tab);
                ImGui::SetNextWindowPos(ImVec2(wx.x, y0));
                ImGui::SetNextWindowSize(ImVec2(std::max(1.f, wx.y - wx.x), std::max(1.f, win_h)));
                ImGui::Begin(window_id, nullptr,
                             flags | (hidden ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
                if (held)
                    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                ImGui::SetWindowFontScale(font_scale);
                auto* dl = ImGui::GetWindowDrawList();
                const ImVec2 a = ImGui::GetWindowPos();
                const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
                const ImDrawFlags corners =
                    edge == 0 ? ImDrawFlags_RoundCornersRight : ImDrawFlags_RoundCornersLeft;
                const bool vp_active = (tab == kRailTabViewport && pip_open());
                hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
                // card fill with #161616 top, bottom and outer side; radius 31 on the outer corners
                auto rounded_card = [&](ImVec2 xs, float ya, float yb, ImVec4 fill, float alpha) {
                    ImVec4 rim = t::border_soft;
                    rim.w *= alpha;
                    fill.w *= alpha;
                    dl->AddRectFilled(ImVec2(xs.x, ya), ImVec2(xs.y, yb), t::U32(rim), 31 * s,
                                      corners);
                    if (edge == 0)
                        dl->AddRectFilled(ImVec2(xs.x, ya + s), ImVec2(xs.y - s, yb - s),
                                          t::U32(fill), 30 * s, corners);
                    else
                        dl->AddRectFilled(ImVec2(xs.x + s, ya + s), ImVec2(xs.y, yb - s),
                                          t::U32(fill), 30 * s, corners);
                };

                // No grey hover fill / no blue hover indicator (Kara's rule); the open
                // Camera viewport's pill is #29292D.
                if (pill_vis) {
                    const int v0 = dl->VtxBuffer.Size;
                    rounded_card(span(0.f, pill_w), y0, y0 + pill_h,
                                 vp_active ? t::button_default : t::bg_surface, pill_alpha);
                    // icon 21 px from the body's far side: 32.5 px in at rest, out with the hover
                    const float icon_lit = vp_active ? 1.f : d.icon_hover[tab];
                    ImVec4 ic = t::Mix(t::text_muted, t::text_primary, icon_lit);
                    ic.w *= pill_alpha;
                    rail_icons::DrawRail(dl, rail_icon_for(tab, true),
                                         ImVec2(edge_x + dir * (pill_w - 32.5f * s),
                                                y0 + pill_h * .5f),
                                         s, t::U32(ic));
                    const float press = d.press_spring[tab].value;
                    if (std::abs(press - 1.f) > 0.0005f) {
                        const ImVec2 o(edge_x, y0 + pill_h * .5f);
                        for (int v = v0; v < dl->VtxBuffer.Size; ++v) {
                            ImVec2& p = dl->VtxBuffer[v].pos;
                            p = ImVec2(o.x + (p.x - o.x) * press, o.y + (p.y - o.y) * press);
                        }
                    }
                }

                ImVec2 handle_x(0.f, 0.f);
                if (drawer_vis) {
                    rounded_card(span(0.f, drawer_w), y0, y0 + drawer_h, t::bg_surface, 1.f);
                    handle_x = span(drawer_w - handle_width * s, drawer_w);
                    const float p = it.progress;
                    // the card held still (drifting its last 24 px with the edge) and cut at
                    // the handle's inner side; content settles in (rail.js REVEAL)
                    const float drift = reduced_motion_ ? 0.f : (1.f - p) * 24.f * s;
                    if (!it.action && drawer_w > handle_width * s + 0.5f) {
                        lite_page_ = legacy_page(tab);
                        const ImVec2 cx = span(0.f, drawer_w - handle_width * s);
                        ImGui::PushClipRect(ImVec2(cx.x, y0), ImVec2(cx.y, y0 + drawer_h - pad * s),
                                            true);
                        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                        ImGui::BeginDisabled(!it.selected || p < .75f);
                        const int v0 = dl->VtxBuffer.Size;
                        const float gut_px = std::clamp(d.gutter_spring[tab].value, 0.f, 1.f) *
                                             (scroll_gap * s + style.ScrollbarSize);
                        const float content_x =
                            edge == 0 ? (edge_x + pad * s - drift)
                                      : (edge_x - (pad + it.content_width) * s - gut_px + drift);
                        const float content_y = y0 + pad * s;
                        ImGui::SetCursorScreenPos(ImVec2(content_x, content_y));
                        float header_block = 0.f;
                        if (tab == kRailTabRig) {
                            const ImVec2 at(content_x, content_y);
                            k::BeginRegion(at, it.content_width);
                            draw_rig_drawer(state, false, true);
                            rail_rig_header_height_ = k::EndRegion();
                            header_block = rail_rig_header_height_ + header_gap;
                            rail_rig_header_rect_ =
                                ImVec4(at.x, at.y, at.x + it.content_width * s,
                                       at.y + rail_rig_header_height_ * s);
                            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + header_block * s));
                        }
                        const float body_height =
                            std::max(1.f, it.open_height - (2.f * pad + header_block) * s);
                        float scroll_y = 0.f;
                        if (it.scroll) {
                            const float scroll_width =
                                (it.content_width + scroll_gap) * s + style.ScrollbarSize;
                            ImGui::BeginChild("##drawer-scroll", ImVec2(scroll_width, body_height),
                                              ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                        }
                        k::BeginRegion(ImGui::GetCursorScreenPos(), it.content_width);
                        draw_kara_drawer(state, tab);
                        const float used = tab != kRailTabRig  ? d.used_height
                                           : d.used_height > 0 ? header_block + d.used_height
                                                               : rail_rig_header_height_;
                        if (std::abs(rail_body_height_[tab] - used) > .01f)
                            rail_body_height_[tab] = used;
                        if (it.scroll) {
                            ImGui::SetCursorPosY(d.used_height * s);
                            ImGui::Dummy(ImVec2(1, 1));
                            scroll_y = ImGui::GetScrollY();
                            ImGui::EndChild();
                        }
                        if (tab == kRailTabRig) {
                            rail_rig_scroll_y_ = scroll_y;
                            rail_rig_hairline_ = it.scroll && scroll_y > 0.f;
                            if (rail_rig_hairline_) {
                                const float hy = std::round(rail_rig_header_rect_.w +
                                                            header_gap * .5f * s);
                                dl->AddRectFilled(ImVec2(cx.x + s, hy), ImVec2(cx.y, hy + s),
                                                  t::U32(t::border_soft));
                            }
                        }
                        ImGui::EndDisabled();
                        ImGui::PopStyleVar();
                        ImGui::PopClipRect();
                        if (p < 0.999f) {
                            // REVEAL: units top to bottom (~60 px a unit, max 7), each
                            // e = 1 - (1 - q)^3 with q = (p - 0.1 - 0.045 at) / 0.42,
                            // from transparent and 10 px from the edge's side.
                            const float unit = 60.f * s;
                            for (int v = v0; v < dl->VtxBuffer.Size; ++v) {
                                ImDrawVert& vx = dl->VtxBuffer[v];
                                const float at =
                                    std::clamp((vx.pos.y - content_y) / unit, 0.f, 7.f);
                                const float q =
                                    reduced_motion_
                                        ? p
                                        : std::clamp((p - 0.1f - 0.045f * at) / 0.42f, 0.f, 1.f);
                                const float e = 1.f - (1.f - q) * (1.f - q) * (1.f - q);
                                if (!reduced_motion_)
                                    vx.pos.x -= dir * (1.f - e) * 10.f * s;
                                const unsigned al = (vx.col >> IM_COL32_A_SHIFT) & 0xFFu;
                                vx.col = (vx.col & ~IM_COL32_A_MASK) |
                                         (unsigned(float(al) * e + 0.5f) << IM_COL32_A_SHIFT);
                            }
                        }
                    }
                    // the handle's mark: white, 21 px from its outer side, centred
                    rail_icons::DrawRail(dl, rail_icon_for(tab, true),
                                         ImVec2(edge_x + dir * (drawer_w - 32.5f * s),
                                                y0 + drawer_h * .5f),
                                         s, t::U32(t::text_primary));
                }

                // Hit: the pill (with its hover reach) or, while the drawer is out, its handle.
                const bool on_handle = it.selected && drawer_vis;
                const ImVec2 px = span(0.f, pill_w);
                const ImRect hit = on_handle
                                       ? ImRect(ImVec2(handle_x.x, y0), ImVec2(handle_x.y, y0 + drawer_h))
                                       : ImRect(ImVec2(px.x, y0), ImVec2(px.y, y0 + pill_h));
                check_drag_start(tab, 1, edge, it.draw_y, hit,
                                 !hidden && !it.selected && !it.shown);
                ImGui::SetCursorScreenPos(hit.Min);
                const bool clicked =
                    !hidden &&
                    ImGui::InvisibleButton("##rail-button", hit.GetSize(), ImGuiButtonFlags_None);
                const bool pressed_now = !hidden && ImGui::IsItemActive() && !on_handle;
                if (pressed_now && d.press_spring[tab].target > 0.99f) {
                    d.press_spring[tab].set(0.96f);
                    d.press_spring[tab].kick(0.5f, kPressOmega);
                } else if (!pressed_now && d.press_spring[tab].target < 0.99f) {
                    d.press_spring[tab].set(1.0f);
                }
                // Open Stage drawer vertical drag by its 64 px handle (24 px center snap; double-click resets).
                bool handle_dragged = false;
                if (!hidden && it.selected && it.progress > 0.9f) {
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                        d.stage_drawer_y_offset = 0.f;
                        d.stage_anchor_y[edge] =
                            std::round((io.DisplaySize.y - it.open_height) * 0.5f);
                        handle_dragged = true;
                    } else if (ImGui::IsItemActivated()) {
                        d.stage_drawer_y_dragging = true;
                        d.stage_drawer_y_grab_mouse = io.MousePos.y;
                        d.stage_drawer_y_grab_origin = d.stage_drawer_y_offset;
                    }
                    if (d.stage_drawer_y_dragging) {
                        if (ImGui::IsItemActive()) {
                            const float dy_px = io.MousePos.y - d.stage_drawer_y_grab_mouse;
                            if (std::abs(dy_px) > 4.f * s) {
                                float next_off = d.stage_drawer_y_grab_origin + dy_px / s;
                                if (std::abs(next_off) < 24.f)
                                    next_off = 0.f;
                                d.stage_drawer_y_offset = next_off;
                                handle_dragged = true;
                            }
                        } else {
                            handle_dragged = std::abs(io.MousePos.y - d.stage_drawer_y_grab_mouse) > 4.f * s;
                            d.stage_drawer_y_dragging = false;
                        }
                    }
                }
                if (clicked && !handle_dragged && !d.drag.suppress_click && !stage_drag_released &&
                    !mode_switching) {
                    if (tab == kRailTabModeCamera) {
                        set_rail_mode(0, true);
                        if (!stage_ui_)
                            set_dock_mode(0);
                    } else if (tab == kRailTabViewport) {
                        set_pip_open(!pip_open());
                    } else {
                        rail_selected_ = it.selected ? -1 : int(tab);
                        if (rail_selected_ >= 0) {
                            rail_paths_open_ = false;
                            d.stage_drawer_y_offset = 0.f;
                        }
                    }
                }
                const bool hit_hovered = !hidden && ImGui::IsItemHovered();
                if (!hidden) {
                    rail_tab_rects_[tab] = ImVec4(hit.Min.x, hit.Min.y, hit.Max.x, hit.Max.y);
                    rail_drawer_rects_[tab] = ImVec4(std::max(0.f, a.x), a.y,
                                                     std::min(io.DisplaySize.x, b.x), b.y);
                }
                if (hit_hovered && !d.drag.active)
                    k::ShowTooltip(names[tab]);
                // The pill keeps its hover shape until it is gone under its drawer.
                const bool is_hov = !hidden && !d.drag.active &&
                                    (!drawer_vis || pill_alpha > 0.001f) &&
                                    ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                                    ImGui::IsMouseHoveringRect(ImVec2(px.x, y0),
                                                               ImVec2(px.y, y0 + pill_h));
                const float hov_t = is_hov || (held && d.drag.active) ? 1.f : 0.f;
                if (d.hover_spring[tab].target != hov_t) {
                    d.hover_spring[tab].set(hov_t);
                    if (hov_t > 0.5f)
                        d.hover_spring[tab].kick(0.5f, kHoverInOmega);
                }
                d.icon_hover[tab] = k::Fade(d.icon_hover[tab], hov_t, io.DeltaTime);
                ImGui::End();
            };

            for (std::size_t i = 0; i < n; ++i) {
                if (!(d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                      d.drag.tab == items[i].tab))
                    draw_side_item(items[i], i);
            }
            for (std::size_t i = 0; i < n; ++i) {
                if (d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                    d.drag.tab == items[i].tab)
                    draw_side_item(items[i], i);
            }
        };

        draw_stage_edge(0, rail_stage_left_);
        draw_stage_edge(1, rail_stage_right_);
    }

    // Stage floating view tools (#vtools, #vnav, #ball) run right AFTER Stage
    // drawers populate rail_drawer_rects_ (same-frame zero-lag edge sticking +
    // Kara remapped popup style).
    if (!studio_mode)
        draw_stage_view_tools(state);

    // Check if any open drawer overlaps the bottom transport bar so the bar
    // smoothly dims to 40 % underneath (Kara 12-18).
    {
        const ImVec4 bar = scene_transport_guard(state, io.DisplaySize, s);
        bool under = false;
        if (!studio_mode && bar.z > bar.x && bar.w > bar.y) {
            for (unsigned tab = 0; tab < kRailTabs; ++tab) {
                if (rail_is_action(tab) || d.open_spring[tab].value < 0.05f)
                    continue;
                const ImVec4 r = rail_drawer_rects_[tab];
                if (r.z > r.x && r.w > r.y &&
                    r.x < bar.z - 0.5f && r.z > bar.x + 0.5f &&
                    r.y < bar.w - 0.5f && r.w > bar.y + 0.5f) {
                    under = true;
                    break;
                }
            }
        }
        d.bar_under_drawer = under;
    }

    if (!studio_mode && studio_palette_open_)
        draw_studio_palette(state);
    if (!studio_mode && studio_collab_open_)
        draw_studio_collab(state);
    if (!studio_mode && studio_settings_open_)
        draw_studio_settings(state);
    // The floating Browse clips popup (Rig drawer) sits above every drawer.
    if (!rail_picker_mode_)
        draw_clip_popup(state);
    else
        clip_popup_rect_ = ImVec4();
    // Browse FX (the Anim dock's + FX and the Effects drawer) floats above too.
    draw_fx_browser(state);
    EditorCameraList history{};
    if (state.ready && state.paused && !state.busy && !state.playing && !state.attach_preview &&
        !state.bone_picker && !editor_recording_locks_cameras(editor_recording_status().state) &&
        !io.WantTextInput && !ImGui::IsAnyItemActive() && !sandbox_interaction_active() &&
        editor_camera_list(history) && history.total == state.camera_count) {
        CameraPose p{};
        p[0] = history.revision;
        if ((history.flags & 1u) &&
            ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteAlways)) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::UndoShot, 0, &p);
        }
        if ((history.flags & 2u) &&
            (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, ImGuiInputFlags_RouteAlways) ||
             ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z,
                             ImGuiInputFlags_RouteAlways))) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::RedoShot, 0, &p);
        }
    }
    if (state.ready && state.owner == EditorOwner::Panel && !state.busy && !state.playing &&
        !io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
        !sandbox_interaction_active() &&
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteAlways))
        d.send(EditorAction::SaveShot, 0);
    if (state.replay_lift_state != kEditorLiftIdle)
        draw_replay_lift_modal(state);
    draw_stage_bone_picker_popover(state);
    // Empty click: Replay closes ALL drawers; Stage closes ONLY right-edge drawers
    // (keeping left-edge Scene/Library/Weather/FX/Rig open while staging/posing).
    if (!hovered_ui && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && ImGui::IsMouseClicked(0) &&
        !sandbox_interaction_active() && !sandbox_pointer_consumed_ &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !d.drag.active) {
        if (rail_mode_ == 1) {
            if (rail_right_drawer_open())
                rail_selected_ = -1;
            studio_palette_open_ = false;
            studio_collab_open_ = false;
            studio_fx_filter_open_ = false;
        } else {
            close_rail_drawers();
        }
    }
    ImGui::PopStyleVar();
    style = previous;
    ImGui::PopFont();
    panel_scale = old_scale;
    panel_font = old_font;
    heading_font = old_heading;
    rail_drawing_ = false;
}
} // namespace dolly
