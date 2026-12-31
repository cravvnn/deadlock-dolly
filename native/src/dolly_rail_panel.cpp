#include "dolly_overlay_panel.hpp"
#include "dolly_rail_icons.h"
#include "dolly_rail_design.hpp"
#include "dolly_replay_events.hpp"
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
    case OverlayPanel::kRailTabMap:        return rail_icons::Rail::Map;
    default:                               return rail_icons::Rail::Camera;
    }
}
constexpr float kDrawer400Omega = 18.48f;
constexpr float kDrawer810Omega = 15.71f;
constexpr float kDrawerCloseOmega = 24.17f;
constexpr float kDrawerClose810Omega = 20.94f;
constexpr float kHoverInOmega = 28.56f;
constexpr float kHoverOutOmega = 20.94f;
constexpr float kPressOmega = 41.89f;
constexpr float kRailSlideOmega = 24.17f;
constexpr float kRailSlotOmega = 28.56f;
constexpr float kRailSlackOmega = 90.0f;
constexpr float kRailClosedSize = 65.0f;
constexpr float kRailHoverPeek = 25.0f;
constexpr float kRailGap = 5.0f;
constexpr float kRailContactGap = 2.0f;
constexpr float kRailPushGive = 10.0f;
constexpr float kRailWallD = 16.0f;
constexpr float kRailPitch = kRailClosedSize + kRailGap;
constexpr float kStageBandTop = 12.0f;
constexpr float kStageMinDrawerHeight = 160.0f;
constexpr float kThrowMaxSpeed = 2500.0f;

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

void apply_contact_push(std::vector<float>& drawn, std::size_t held_idx, float held_pos,
                        float s) noexcept {
    const std::size_t n = drawn.size();
    if (held_idx >= n)
        return;
    const float size = kRailClosedSize * s;
    const float min_gap = kRailContactGap * s;
    const float give_g = kRailPushGive * s;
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
}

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
        d.mode_switch.phase = 1;
    } else {
        d.mode_switch.phase = 2;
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
void OverlayPanel::draw_rail(const EditorSnapshot& state, ImTextureID background) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    sync_stage(state);
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto& d = *rail_design_;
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
    k::Tooltips().hoverDelay = 0.35f;
    k::Tooltips().warmGrace = 0.25f;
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
    style.Colors[ImGuiCol_ScrollbarGrab] = t::check_rim;
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = t::text_dim;
    style.Colors[ImGuiCol_ScrollbarGrabActive] = t::text_hover;
    style.Colors[ImGuiCol_NavCursor] = ImVec4(1.f, 1.f, 1.f, 0.35f);
    style.Colors[ImGuiCol_Header] = t::button_default;
    style.Colors[ImGuiCol_HeaderHovered] = t::button_hover;
    style.Colors[ImGuiCol_HeaderActive] = t::button_pressed;
    style.Colors[ImGuiCol_TextSelectedBg] = ImVec4(1.f, 1.f, 1.f, 0.16f);
    style.Colors[ImGuiCol_ModalWindowDimBg] =
        ImVec4(t::bg_window.x, t::bg_window.y, t::bg_window.z, .6f);

    constexpr float widths[kRailTabs]{
        400, 400, 400, 810, 810, 400,
        400, 400, 810,
        400, 400, 400,
        65,  65,  65,
        400
    };
    constexpr const char* names[kRailTabs]{
        "Camera", "Follow", "Bone", "Look", "Export", "Campaths",
        "Scene",  "Rig",    "FX",
        "Settings", "Library", "Weather",
        "Stage", "Camera", "Camera viewport",
        "Map"
    };
    static_assert(std::size(widths) == kRailTabs && std::size(names) == kRailTabs,
                  "every rail tab needs a width and a name");
    const auto legacy_page = [](unsigned tab) {
        if (tab == kRailTabFx)
            return 3;
        return std::min(int(tab), 4);
    };
    auto tab_width = [&](unsigned tab) -> float {
        const int lmode = rail_mode_ == 1 ? 1 : 0;
        if (RailDesignState::is_customizable_tab(tab, lmode))
            return d.sections_for(lmode).drawer_cols(tab) > 1 ? 810.f : 400.f;
        return widths[tab];
    };
    d.sections.ensure_init();
    d.stage_sections.ensure_init();
    if (d.sections.dirty_measure || d.stage_sections.dirty_measure) {
        for (unsigned i = 0; i < kRailTabs; ++i)
            d.measured[i] = false;
        d.sections.dirty_measure = false;
        d.stage_sections.dirty_measure = false;
    }
    d.sections.frame_slots.clear();
    d.sections.frame_cols.clear();
    d.sections.drag.pill_hover_tab = -1;
    d.stage_sections.frame_slots.clear();
    d.stage_sections.frame_cols.clear();
    d.stage_sections.drag.pill_hover_tab = -1;
    if ((d.sections.drag.active || d.stage_sections.drag.active) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        d.sections.drag = {};
        d.stage_sections.drag = {};
        escape_handled_frame_ = ImGui::GetFrameCount();
    }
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

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * d.bar_over_alpha);
    draw_kara_transport(state);
    ImGui::PopStyleVar();
    if (state.stage && !state.playing && !studio_collab_open_)
        draw_collab_followers_banner(state);

    modal_rect_ = ImVec4();
    (void)collab_frame_drawn();

    if (!rail_mode_initialized_) {
        rail_mode_ = state.stage ? 1 : 0;
        rail_mode_initialized_ = true;
        d.mode_switch.phase = 0;
        d.mode_switch.target_mode = rail_mode_;
        d.mode_switch.slide.snap(0.f);
    }
    if (!d.mode_switch.slide.initialized)
        d.mode_switch.slide.snap(0.f);

    for (unsigned i = 0; i < kRailTabs; ++i) {
        rail_tab_rects_[i] = ImVec4();
        rail_drawer_rects_[i] = ImVec4();
        d.bar_part_rects[kPartDrawerBase + i] = ImVec4();
        if (!rail_part_visible(d.bar_hidden_mask, kPartDrawerBase + i)) {
            if (rail_selected_ == int(i))
                rail_selected_ = -1;
            if (i == kRailTabCampaths)
                rail_paths_open_ = false;
        }
    }
    rail_rig_header_rect_ = ImVec4();
    rail_rig_hairline_ = false;

    if (d.mode_switch.phase != 0) {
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

    if (d.drag.active && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        cancel_rail_drag();
        escape_handled_frame_ = ImGui::GetFrameCount();
    }

    const float dock_top = rail_bottom_dock_top(state, io.DisplaySize, s);
    const double now_sec = ImGui::GetTime();

    auto measure_drawer = [&](unsigned tab, float content_width, bool side_drawer) {
        if (rail_is_action(tab) ||
            (d.measured[tab] && std::abs(d.measured_width[tab] - content_width) <= 0.5f))
            return;
        char measure_id[40];
        std::snprintf(measure_id, sizeof(measure_id), "##rail-measure%u", tab);
        const float win_w = side_drawer ? (content_width + 20.f) * s : tab_width(tab) * s;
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
        d.measured_width[tab] = content_width;
    };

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

    if (rail_mode_ == 0) {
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

        struct TopItem {
            unsigned tab;
            int group;
            bool selected;
            float progress;
            float hover;
            float width;
            float height;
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
            it.selected = !action && !mode_switching &&
                          (tab == kRailTabCampaths ? rail_paths_open_
                                                   : rail_selected_ == int(tab));
            if (tab == kRailTabCampaths && !it.selected)
                d.clear = false;
            const float open_w = tab_width(tab);
            const bool wide = open_w > 400.f;
            auto& open_sp = d.open_spring[tab];
            if (!open_sp.initialized)
                open_sp.snap(0.f);
            const float open_target = it.selected ? 1.f : 0.f;
            const float open_omega =
                it.selected ? (wide ? kDrawer810Omega : kDrawer400Omega)
                            : (wide ? kDrawerClose810Omega : kDrawerCloseOmega);
            if (open_sp.target != open_target) {
                open_sp.set(open_target);
                open_sp.kick(0.25f, open_omega);
            }
            open_sp.step(io.DeltaTime, open_omega, reduced_motion_);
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
            it.hover = std::clamp(hov_sp.value, 0.f, 1.f) * (1.f - it.progress);
            it.pad = 20.f;
            it.content_width = action ? 0.f : (open_w - 2.f * it.pad);
            measure_drawer(tab, it.content_width, false);
            const float wanted_height =
                action ? kRailClosedSize
                       : (rail_body_height_[tab] + it.pad + (it.pad - 1.f) + 64.f);
            auto& h_sp = d.height_spring[tab];
            if (!h_sp.initialized || it.progress <= 0.f)
                h_sp.snap(wanted_height);
            else {
                h_sp.set(wanted_height);
                h_sp.step(io.DeltaTime, wide ? kDrawer810Omega : kDrawer400Omega, reduced_motion_,
                          true, 0.5f, 2.0f);
            }
            it.target_height = h_sp.value * s;
            const float dock_clearance = std::max(240.f * s, dock_top - 12.f * s);
            it.max_height =
                std::min(std::max(160.f * s, io.DisplaySize.y - 12.f * s), dock_clearance);
            it.scroll = !action && (wanted_height * s > it.max_height + 0.5f);
            const float closed_height = (kRailClosedSize + kRailHoverPeek * it.hover) * s;
            it.width = (kRailClosedSize + (open_w - kRailClosedSize) * it.progress) * s;
            it.height =
                action ? closed_height
                       : closed_height +
                             (std::min(it.target_height, it.max_height) - closed_height) *
                                 it.progress;
            return it;
        };

        float lx = rail_left;
        for (unsigned tab : rail_replay_left_) {
            if (!rail_part_visible(d.bar_hidden_mask, kPartDrawerBase + tab))
                continue;
            if (rail_picker_mode_ && tab != kRailTabCampaths)
                continue;
            TopItem it = build_top_item(tab, 0);
            it.target_x = lx;
            lx += it.width + kRailGap * s;
            items.push_back(it);
        }
        if (!rail_picker_mode_) {
            std::vector<TopItem> right_items;
            right_items.reserve(rail_replay_right_.size());
            float total_w = 0.f;
            for (unsigned tab : rail_replay_right_) {
                if (!rail_part_visible(d.bar_hidden_mask, kPartDrawerBase + tab))
                    continue;
                TopItem it = build_top_item(tab, 1);
                total_w += it.width + (!right_items.empty() ? kRailGap * s : 0.f);
                right_items.push_back(it);
            }
            float rx = rail_right - total_w;
            for (auto& it : right_items) {
                it.target_x = rx;
                rx += it.width + kRailGap * s;
                items.push_back(it);
            }
        }

        for (auto& it : items) {
            auto& sp = d.slot_spring[it.tab];
            if (d.drag.active && d.drag.mode == 0 && d.drag.tab == it.tab) {
                it.draw_x = d.drag.current_pos;
                sp.snap(it.draw_x);
            } else if (it.selected || it.progress > 0.001f) {
                sp.snap(it.target_x);
                it.draw_x = it.target_x;
            } else {
                if (!sp.initialized)
                    sp.snap(it.target_x);
                sp.set(it.target_x, true);
                sp.step(io.DeltaTime, kRailSlotOmega, reduced_motion_, true, 0.5f, 2.0f);
                it.draw_x = sp.value;
            }
        }
        if (d.drag.active && d.drag.mode == 0) {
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

        auto draw_top_item = [&](const TopItem& it) {
            const unsigned tab = it.tab;
            const bool action = rail_is_action(tab);
            const bool held = d.drag.active && d.drag.mode == 0 && d.drag.tab == tab;
            const float slide_y = std::round(90.f * s * mode_slide);
            const float pixel_x = std::round(it.draw_x);
            const float pixel_w = std::round(it.draw_x + it.width) - pixel_x;
            const float pixel_h = std::round(it.height);
            char id[40];
            std::snprintf(id, sizeof(id), "##rail-tab%u", tab);
            ImGui::SetNextWindowPos(ImVec2(pixel_x, -slide_y));
            ImGui::SetNextWindowSize(ImVec2(pixel_w, pixel_h));
            const bool hidden = mode_slide > 0.99f;
            ImGui::Begin(id, nullptr,
                         flags | (hidden ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
            if ((held || it.selected || it.progress > 0.001f || it.hover > 0.001f) &&
                !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImGui::SetWindowFontScale(font_scale);
            auto* dl = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetWindowPos();
            const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
            const bool vp_active = (tab == kRailTabViewport && pip_open());
            const ImVec4 pill_fill = vp_active ? t::button_default : t::bg_surface;
            dl->AddRectFilled(a, b, t::U32(t::border_soft), 31 * s, ImDrawFlags_RoundCornersBottom);
            dl->AddRectFilled(ImVec2(a.x + s, a.y), ImVec2(b.x - s, b.y - s),
                              t::U32(pill_fill), 30 * s, ImDrawFlags_RoundCornersBottom);
            hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
            if (!action) {
                const float fade_target = std::clamp((it.progress - 0.50f) / 0.38f, 0.f, 1.f);
                const float alpha = d.alpha[tab] =
                    reduced_motion_
                        ? (it.selected ? 1.f : 0.f)
                        : std::clamp(it.selected ? fade_target
                                                 : std::min(d.alpha[tab], fade_target),
                                     0.f, 1.f);
                if (alpha > .001f) {
                    lite_page_ = legacy_page(tab);
                    const float open_w = tab_width(tab);
                    const float card_x =
                        it.group == 1 ? (a.x + (pixel_w - open_w * s)) : a.x;
                    const float drift_y = (1.f - it.progress) * 18.f * s;
                    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
                    ImGui::PushClipRect(a, ImVec2(b.x, std::max(a.y, b.y - (64.f + 6.f) * s)), true);
                    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                    ImGui::BeginDisabled(!it.selected || it.progress < .75f);
                    const float body_height = std::max(1.f, pixel_h - (it.pad + 64.f + 10.f) * s);
                    if (it.scroll) {
                        // Start the scroll child 18 design px left of content_x so the 14x24
                        // Kara left-gutter drag grip (-17 px) is never clipped while scrolling.
                        const float gutter_px = 18.f * s;
                        ImGui::SetCursorScreenPos(
                            ImVec2(card_x + it.pad * s - gutter_px, a.y + it.pad * s - drift_y));
                        const float scroll_width =
                            it.content_width * s + gutter_px + style.ScrollbarSize + 8 * s;
                        ImGui::BeginChild("##drawer-scroll", ImVec2(scroll_width, body_height),
                                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                        ImGui::SetCursorScreenPos(
                            ImVec2(ImGui::GetCursorScreenPos().x + gutter_px,
                                   ImGui::GetCursorScreenPos().y));
                    } else {
                        ImGui::SetCursorScreenPos(
                            ImVec2(card_x + it.pad * s, a.y + it.pad * s - drift_y));
                    }
                    k::BeginRegion(ImGui::GetCursorScreenPos(), it.content_width);
                    draw_kara_drawer(state, tab);
                    if (std::abs(rail_body_height_[tab] - d.used_height) > .01f)
                        rail_body_height_[tab] = d.used_height;
                    if (it.scroll) {
                        ImGui::SetCursorPosY(d.used_height * s);
                        ImGui::Dummy(ImVec2(1, 1));
                        const float scroll_y = ImGui::GetScrollY();
                        const float scroll_max = ImGui::GetScrollMaxY();
                        auto* cdl = ImGui::GetWindowDrawList();
                        const ImVec2 wmin = ImGui::GetWindowPos();
                        const ImVec2 wmax(
                            wmin.x + std::max(1.f, it.content_width * s + 18.f * s),
                            wmin.y + body_height);
                        const float fade_h = std::min(18.f * s, body_height * 0.25f);
                        const float eff_a = ImGui::GetStyle().Alpha;
                        const ImU32 solid =
                            t::U32(ImVec4(t::bg_surface.x, t::bg_surface.y, t::bg_surface.z, eff_a));
                        const ImU32 clear =
                            t::U32(ImVec4(t::bg_surface.x, t::bg_surface.y, t::bg_surface.z, 0.f));
                        if (scroll_y > 1.f)
                            cdl->AddRectFilledMultiColor(wmin, ImVec2(wmax.x, wmin.y + fade_h),
                                                         solid, solid, clear, clear);
                        if (scroll_max > 1.f && scroll_y < scroll_max - 1.f)
                            cdl->AddRectFilledMultiColor(ImVec2(wmin.x, wmax.y - fade_h), wmax,
                                                         clear, clear, solid, solid);
                        ImGui::EndChild();
                    }
                    ImGui::EndDisabled();
                    ImGui::PopStyleVar();
                    ImGui::PopClipRect();
                    ImGui::PopStyleVar();
                }
            }
            const ImVec2 icon_center((a.x + b.x) * .5f, b.y - (32.5f - .5f * it.progress) * s);
            const float icon_lit =
                vp_active ? 1.f : std::max(it.progress, d.icon_hover[tab]);
            rail_icons::DrawRail(dl, rail_icon_for(tab, false), icon_center, s,
                                 t::U32(t::Mix(t::text_muted, t::text_primary, icon_lit)));
            const ImRect hit(ImVec2(a.x, it.selected ? b.y - 64 * s : a.y), b);
            // Kara layout.js SPRING_MS (500 ms): hovering a closed customizable pill while
            // dragging a section allows instant drop OR springs that drawer open after 500 ms.
            if (d.sections.drag.active && RailDesignState::is_customizable_tab(tab, 0) &&
                !it.selected && !hidden && hit.Contains(io.MousePos)) {
                d.sections.drag.pill_hover_tab = int(tab);
                dl->AddRect(ImVec2(a.x + s, a.y), ImVec2(b.x - s, b.y - s),
                            t::U32(t::accent_default), 30 * s, ImDrawFlags_RoundCornersBottom,
                            std::max(1.5f, 1.5f * s));
                if (d.sections.drag.spring_tab != int(tab)) {
                    d.sections.drag.spring_tab = int(tab);
                    d.sections.drag.spring_since = now_sec;
                } else if (now_sec - d.sections.drag.spring_since >= 0.50) {
                    rail_selected_ = int(tab);
                    rail_paths_open_ = false;
                    d.sections.drag.spring_tab = -1;
                }
            }
            check_drag_start(tab, 0, it.group, it.draw_x, hit,
                             !it.selected && it.progress < 0.05f && !rail_picker_mode_ &&
                                 !d.sections.drag.active);
            ImGui::SetCursorScreenPos(hit.Min);
            const bool clicked =
                !hidden &&
                ImGui::InvisibleButton("##rail-button", hit.GetSize(),
                                       ImGuiButtonFlags_None);
            const bool pressed_now = !hidden && ImGui::IsItemActive();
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
            if (!hidden) {
                rail_tab_rects_[tab] = ImVec4(hit.Min.x, hit.Min.y, hit.Max.x, hit.Max.y);
                rail_drawer_rects_[tab] = ImVec4(a.x, std::max(0.f, a.y), b.x, b.y);
                d.bar_part_rects[kPartDrawerBase + tab] = rail_drawer_rects_[tab];
            }
            if (!hidden && !d.drag.active && ImGui::IsItemHovered())
                k::ShowTooltip(names[tab]);
            const bool is_hov = !hidden && !d.drag.active &&
                                ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                                ImGui::IsMouseHoveringRect(a, b);
            const float hov_t = is_hov ? 1.f : 0.f;
            if (d.hover_spring[tab].target != hov_t) {
                d.hover_spring[tab].set(hov_t);
                if (is_hov)
                    d.hover_spring[tab].kick(0.5f, kHoverInOmega);
            }
            d.icon_hover[tab] = k::Fade(d.icon_hover[tab], hov_t, io.DeltaTime);
            ImGui::End();
        };

        for (const auto& it : items) {
            if (!(d.drag.active && d.drag.mode == 0 && d.drag.tab == it.tab))
                draw_top_item(it);
        }
        for (const auto& it : items) {
            if (d.drag.active && d.drag.mode == 0 && d.drag.tab == it.tab)
                draw_top_item(it);
        }
    }

    if (rail_mode_ == 1) {
        constexpr float pad = 20.f, handle_width = 64.f;
        constexpr float narrow_content_width = 360.f;
        constexpr float scroll_gap = 8.f, handle_gap = 12.f;
        const float scroll_lane = scroll_gap + style.ScrollbarSize / s + handle_gap;
        constexpr float header_gap = 12.f;
        const float band_top = kStageBandTop * s;
        const float band_bottom =
            std::max(band_top + kRailClosedSize * s, io.DisplaySize.y - 12.f * s);
        const float drop_bottom =
            std::max(band_top + 280.f * s, io.DisplaySize.y - 12.f * s);
        const std::size_t max_edge_n =
            std::max<std::size_t>(1, std::max(rail_stage_left_.size(), rail_stage_right_.size()));
        const float max_edge_h =
            float(max_edge_n) * kRailClosedSize * s + float(max_edge_n - 1) * kRailGap * s;
        const float centered_top = std::clamp(
            std::round((io.DisplaySize.y - max_edge_h) * 0.5f), band_top,
            std::max(band_top, band_bottom - max_edge_h));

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

        auto draw_stage_edge = [&](int edge, const std::vector<unsigned>& list) {
            if (list.empty())
                return;
            const std::size_t n = list.size();
            const float rest_stack_h =
                float(n) * kRailClosedSize * s + float(n - 1) * kRailGap * s;
            const float rest_top = std::clamp(centered_top, band_top,
                                              std::max(band_top, band_bottom - rest_stack_h));
            const float open_band_h = std::max(kStageMinDrawerHeight * s, drop_bottom - band_top);
            const ImVec4 dock_guard = scene_transport_guard(state, io.DisplaySize, s);
            const float dock_clear_bottom = std::max(band_top + kStageMinDrawerHeight * s,
                                                     dock_top - 12.f * s);
            auto edge_drop_bottom_for = [&](unsigned tab_id, float drawer_w_px) {
                if (tab_id != kRailTabMap && tab_id != kRailTabExport)
                    return drop_bottom;
                const float x0 = edge == 0 ? 0.f : (io.DisplaySize.x - drawer_w_px);
                const float x1 = edge == 0 ? drawer_w_px : io.DisplaySize.x;
                const bool hits_dock_x = (x1 > dock_guard.x) && (x0 < dock_guard.z);
                return hits_dock_x ? std::min(drop_bottom, dock_clear_bottom) : drop_bottom;
            };
            const float max_drawer_h = open_band_h;
            const bool short_window = false;

            struct SideItem {
                unsigned tab;
                bool action;
                bool selected;
                float progress;
                float hover;
                float content_width;
                float body_width;
                float open_width;
                float open_height;
                float width;
                float height;
                float target_y;
                float draw_y;
                bool scroll;
            };
            std::vector<SideItem> items(n);
            float stack_h = 0.f;
            int open_idx = -1;
            for (std::size_t i = 0; i < n; ++i) {
                auto& it = items[i];
                it.tab = list[i];
                it.action = rail_is_action(it.tab);
                it.selected = !it.action && !mode_switching && rail_selected_ == int(it.tab);
                if (it.selected)
                    open_idx = int(i);

                const int stage_cols =
                    !it.action && RailDesignState::is_customizable_tab(it.tab, 1)
                        ? d.stage_sections.drawer_cols(it.tab)
                        : ((it.tab == kRailTabExport || it.tab == kRailTabFx) ? 2 : 1);
                const float target_content =
                    it.action ? 0.f : (stage_cols > 1 ? 770.f : narrow_content_width);
                it.content_width =
                    it.action ? 0.f
                              : std::min(target_content, std::max(360.f, io.DisplaySize.x / s - 120.f));
                measure_drawer(it.tab, it.content_width, true);

                const bool wide = target_content > 400.f;
                auto& open_sp = d.open_spring[it.tab];
                if (!open_sp.initialized)
                    open_sp.snap(0.f);
                const float open_target = it.selected ? 1.f : 0.f;
                const float open_omega =
                    it.selected ? (wide ? kDrawer810Omega : kDrawer400Omega)
                                : (wide ? kDrawerClose810Omega : kDrawerCloseOmega);
                if (open_sp.target != open_target) {
                    open_sp.set(open_target);
                    open_sp.kick(0.25f, open_omega);
                }
                open_sp.step(io.DeltaTime, open_omega, reduced_motion_);

                auto& hov_sp = d.hover_spring[it.tab];
                if (!hov_sp.initialized)
                    hov_sp.snap(0.f);
                const bool hov_in = hov_sp.target > 0.5f;
                hov_sp.step(io.DeltaTime, hov_in ? kHoverInOmega : kHoverOutOmega, reduced_motion_,
                            true, 0.001f, 0.06f, hov_in ? 0.9f : 1.0f);

                it.progress = std::clamp(open_sp.value, 0.f, 1.f);
                it.hover = std::clamp(hov_sp.value, 0.f, 1.f) * (1.f - it.progress);

                const float wanted_h =
                    it.action ? kRailClosedSize : (rail_body_height_[it.tab] + pad * 2.f);
                auto& h_sp = d.height_spring[it.tab];
                if (!h_sp.initialized || it.progress <= 0.f)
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

                const float closed_w = (kRailClosedSize + kRailHoverPeek * it.hover) * s;
                const float closed_h = kRailClosedSize * s;
                it.width = it.action ? closed_w
                                     : closed_w + (it.open_width * s - closed_w) * it.progress;
                it.height = it.action ? closed_h
                                      : closed_h + (it.open_height - closed_h) * it.progress;
                stack_h += it.height + (i ? kRailGap * s : 0.f);
            }

            int active_idx = open_idx;
            if (active_idx < 0) {
                float best_p = 0.05f;
                for (std::size_t i = 0; i < n; ++i) {
                    if (items[i].progress > best_p) {
                        best_p = items[i].progress;
                        active_idx = int(i);
                    }
                }
            }
            if (active_idx < 0)
                d.stage_anchor_tab[edge] = -1;
            else if (open_idx >= 0) {
                const auto& oit = items[std::size_t(open_idx)];
                const unsigned otab = oit.tab;
                const float target_open_h =
                    std::clamp((rail_body_height_[otab] + pad * 2.f) * s,
                               kRailClosedSize * s, max_drawer_h);
                const float item_drop_bottom =
                    edge_drop_bottom_for(otab, oit.open_width * s);
                if (d.stage_anchor_tab[edge] != int(otab)) {
                    d.stage_drawer_y_offset = 0.f;
                    d.stage_anchor_tab[edge] = int(otab);
                }
                d.stage_anchor_y[edge] =
                    std::round((io.DisplaySize.y - target_open_h) * 0.5f);
                const float fit_top = std::max(band_top, item_drop_bottom - target_open_h);
                if (d.stage_anchor_y[edge] + d.stage_drawer_y_offset * s > fit_top)
                    d.stage_anchor_y[edge] = fit_top - d.stage_drawer_y_offset * s;
            }
            const bool edge_drawer_busy =
                open_idx >= 0 || (active_idx >= 0 && items[std::size_t(active_idx)].progress > 0.18f);
            const float active_drop_bottom =
                active_idx >= 0
                    ? edge_drop_bottom_for(items[std::size_t(active_idx)].tab,
                                           items[std::size_t(active_idx)].open_width * s)
                    : drop_bottom;
            const float center_group_y =
                active_idx >= 0
                    ? std::clamp(
                          std::round((io.DisplaySize.y - items[std::size_t(active_idx)].height) * 0.5f) +
                              d.stage_drawer_y_offset * s,
                          band_top,
                          std::max(band_top, active_drop_bottom - items[std::size_t(active_idx)].height))
                    : ((rest_top + stack_h > band_bottom)
                           ? std::max(band_top, band_bottom - stack_h)
                           : rest_top);

            if (active_idx >= 0) {
                const std::size_t oi = std::size_t(active_idx);
                items[oi].target_y = center_group_y;
                float up_y = center_group_y;
                for (int k = active_idx - 1; k >= 0; --k) {
                    up_y -= items[std::size_t(k)].height + kRailGap * s;
                    items[std::size_t(k)].target_y = up_y;
                }
                float dn_y = center_group_y + items[oi].height + kRailGap * s;
                for (std::size_t k = oi + 1; k < n; ++k) {
                    items[k].target_y = dn_y;
                    dn_y += items[k].height + kRailGap * s;
                }
            } else {
                float cy = center_group_y;
                for (std::size_t i = 0; i < n; ++i) {
                    items[i].target_y = cy;
                    cy += items[i].height + kRailGap * s;
                }
            }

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
                    if (it.selected) {
                        const float max_y = std::max(band_top, active_drop_bottom - it.height);
                        if (it.draw_y > max_y) {
                            it.draw_y = max_y;
                            sp.snap(max_y);
                        }
                    }
                }
            }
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

            auto draw_side_item = [&](const SideItem& it, std::size_t idx) {
                const unsigned tab = it.tab;
                const bool held = d.drag.active && d.drag.mode == 1 &&
                                  d.drag.current_group == edge && d.drag.tab == tab;
                const bool edge_solo_recede =
                    edge_drawer_busy && int(idx) != active_idx && !it.selected &&
                    it.progress < 0.05f;
                const bool overflows =
                    edge_solo_recede ||
                    (short_window && !it.selected && it.progress < 0.05f &&
                     (it.target_y + kRailClosedSize * s > band_bottom + 1.f));
                if (overflows != d.stage_recede_want[tab]) {
                    d.stage_recede_want[tab] = overflows;
                    const int ring = active_idx >= 0 ? std::abs(int(idx) - active_idx) : 1;
                    float delay = 0.f;
                    float step_ms = 0.040f;
                    for (int r = 1; r < ring; ++r) {
                        delay += step_ms;
                        step_ms *= 0.84f;
                    }
                    d.stage_recede_delay[tab] = reduced_motion_ ? 0.f : delay;
                }
                if (d.stage_recede_delay[tab] > 0.f)
                    d.stage_recede_delay[tab] = std::max(0.f, d.stage_recede_delay[tab] - io.DeltaTime);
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
                const float pixel_y = std::round(it.draw_y);
                const float pixel_h = std::round(it.draw_y + it.height) - pixel_y;
                float pixel_x = 0.f;
                float pixel_w = std::round(it.width);
                if (edge == 0) {
                    pixel_x = -slide_px;
                } else {
                    const float right_edge = io.DisplaySize.x + slide_px;
                    pixel_x = std::round(right_edge - it.width);
                    pixel_w = std::round(right_edge) - pixel_x;
                }

                char window_id[32];
                std::snprintf(window_id, sizeof(window_id), "##rail-tab%u", tab);
                ImGui::SetNextWindowPos(ImVec2(pixel_x, pixel_y));
                ImGui::SetNextWindowSize(ImVec2(pixel_w, pixel_h));
                ImGui::Begin(window_id, nullptr,
                             flags | (hidden ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
                if ((held || it.selected || it.progress > 0.001f || it.hover > 0.001f) &&
                    !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
                    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                ImGui::SetWindowFontScale(font_scale);
                auto* dl = ImGui::GetWindowDrawList();
                const ImVec2 a = ImGui::GetWindowPos();
                const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
                const ImDrawFlags corners =
                    edge == 0 ? ImDrawFlags_RoundCornersRight : ImDrawFlags_RoundCornersLeft;
                const bool vp_active = (tab == kRailTabViewport && pip_open());
                const ImVec4 pill_fill = vp_active ? t::button_default : t::bg_surface;
                dl->AddRectFilled(a, b, t::U32(t::border_soft), 31 * s, corners);
                if (edge == 0)
                    dl->AddRectFilled(ImVec2(a.x, a.y + s), ImVec2(b.x - s, b.y - s),
                                      t::U32(pill_fill), 30 * s, corners);
                else
                    dl->AddRectFilled(ImVec2(a.x + s, a.y + s), ImVec2(b.x, b.y - s),
                                      t::U32(pill_fill), 30 * s, corners);

                hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);

                const float closed_w = (kRailClosedSize + kRailHoverPeek * it.hover) * s;
                const float handle_w =
                    it.action ? closed_w
                              : closed_w + (handle_width * s - closed_w) * it.progress;
                const float handle_x = edge == 0 ? (b.x - handle_w) : a.x;

                if (!it.action) {
                    const float fade_target = std::clamp((it.progress - 0.50f) / 0.38f, 0.f, 1.f);
                    const float alpha = d.alpha[tab] =
                        reduced_motion_
                            ? (it.selected ? 1.f : 0.f)
                            : std::clamp(it.selected ? fade_target
                                                     : std::min(d.alpha[tab], fade_target),
                                         0.f, 1.f);
                    if (alpha > .001f) {
                        lite_page_ = legacy_page(tab);
                        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
                        const float clip_x0 = edge == 0 ? a.x : (a.x + handle_w);
                        const float clip_x1 =
                            edge == 0 ? std::min(a.x + it.body_width * s, b.x - handle_w) : b.x;
                        const float clip_y1 =
                            std::max(a.y, b.y - std::max(2.f * s, (pad - 4.f) * s));
                        ImGui::PushClipRect(ImVec2(clip_x0, a.y), ImVec2(clip_x1, clip_y1), true);
                        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                        ImGui::BeginDisabled(!it.selected || it.progress < .75f);
                        const float gut_px = std::clamp(d.gutter_spring[tab].value, 0.f, 1.f) *
                                             (scroll_gap * s + style.ScrollbarSize);
                        const float content_x =
                            edge == 0 ? (a.x + pad * s)
                                      : (b.x - (pad + it.content_width) * s - gut_px);
                        ImGui::SetCursorScreenPos(ImVec2(content_x, a.y + pad * s));
                        float header_block = 0.f;
                        if (tab == kRailTabRig) {
                            const ImVec2 at(content_x, a.y + pad * s);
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
                            std::max(1.f, pixel_h - (2.f * pad + header_block) * s);
                        float scroll_y = 0.f;
                        if (it.scroll) {
                            // Start the scroll child 18 design px left of content_x so the 14x24
                            // Kara left-gutter drag grip (-17 px) is never clipped while scrolling.
                            const float gutter_px = 18.f * s;
                            const ImVec2 cur_pos = ImGui::GetCursorScreenPos();
                            ImGui::SetCursorScreenPos(ImVec2(cur_pos.x - gutter_px, cur_pos.y));
                            const float scroll_width =
                                (it.content_width + scroll_gap) * s + gutter_px +
                                style.ScrollbarSize;
                            ImGui::BeginChild("##drawer-scroll", ImVec2(scroll_width, body_height),
                                              ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                            if (tab == kRailTabRig && d.sandbox.pose_section_scroll_reset) {
                                ImGui::SetScrollY(0.f);
                                d.sandbox.pose_section_scroll_reset = false;
                            }
                            ImGui::SetCursorScreenPos(
                                ImVec2(ImGui::GetCursorScreenPos().x + gutter_px,
                                       ImGui::GetCursorScreenPos().y));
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
                                dl->AddRectFilled(ImVec2(clip_x0 + s, hy),
                                                  ImVec2(clip_x1, hy + s),
                                                  t::U32(t::border_soft));
                            }
                        }
                        ImGui::EndDisabled();
                        ImGui::PopStyleVar();
                        ImGui::PopClipRect();
                        ImGui::PopStyleVar();
                    }
                }

                const float icon_lit =
                    vp_active ? 1.f : std::max(it.progress, d.icon_hover[tab]);
                rail_icons::DrawRail(dl, rail_icon_for(tab, true),
                                     ImVec2(handle_x + handle_w * .5f, (a.y + b.y) * .5f), s,
                                     t::U32(t::Mix(t::text_muted, t::text_primary, icon_lit)));

                const ImRect hit(ImVec2(handle_x, a.y), ImVec2(handle_x + handle_w, b.y));
                // Kara layout.js SPRING_MS (500 ms): hovering a closed Stage pill while dragging
                // a section allows instant drop OR springs that drawer open after 500 ms.
                if (d.stage_sections.drag.active && !it.action && !it.selected && !hidden &&
                    RailDesignState::is_customizable_tab(tab, 1) && hit.Contains(io.MousePos)) {
                    d.stage_sections.drag.pill_hover_tab = int(tab);
                    const ImDrawFlags pill_corners =
                        edge == 0 ? ImDrawFlags_RoundCornersRight : ImDrawFlags_RoundCornersLeft;
                    dl->AddRect(ImVec2(a.x + (edge == 0 ? 0.f : s), a.y + s),
                                ImVec2(b.x - (edge == 0 ? s : 0.f), b.y - s),
                                t::U32(t::accent_default), 30 * s, pill_corners,
                                std::max(1.5f, 1.5f * s));
                    if (d.stage_sections.drag.spring_tab != int(tab)) {
                        d.stage_sections.drag.spring_tab = int(tab);
                        d.stage_sections.drag.spring_since = now_sec;
                    } else if (now_sec - d.stage_sections.drag.spring_since >= 0.50) {
                        rail_selected_ = int(tab);
                        rail_paths_open_ = false;
                        d.stage_drawer_y_offset = 0.f;
                        d.stage_sections.drag.spring_tab = -1;
                    }
                }
                check_drag_start(tab, 1, edge, it.draw_y, hit,
                                 !hidden && !it.selected && it.progress < 0.05f &&
                                     !d.stage_sections.drag.active);
                ImGui::SetCursorScreenPos(hit.Min);
                const bool clicked =
                    !hidden &&
                    ImGui::InvisibleButton("##rail-button", hit.GetSize(), ImGuiButtonFlags_None);
                bool handle_dragged = false;
                if (!hidden && it.selected && it.progress > 0.9f && !d.stage_sections.drag.active) {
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
                if (!hidden) {
                    rail_tab_rects_[tab] = ImVec4(hit.Min.x, hit.Min.y, hit.Max.x, hit.Max.y);
                    rail_drawer_rects_[tab] = ImVec4(std::max(0.f, a.x), a.y,
                                                     std::min(io.DisplaySize.x, b.x), b.y);
                    d.bar_part_rects[kPartDrawerBase + tab] = rail_drawer_rects_[tab];
                }
                if (!hidden && !d.drag.active && ImGui::IsItemHovered())
                    k::ShowTooltip(names[tab]);
                const bool is_hov = !hidden && !d.drag.active &&
                                    ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                                    ImGui::IsMouseHoveringRect(a, b);
                const float hov_t = is_hov ? 1.f : 0.f;
                if (d.hover_spring[tab].target != hov_t) {
                    d.hover_spring[tab].set(hov_t);
                    if (is_hov)
                        d.hover_spring[tab].kick(0.5f, kHoverInOmega);
                }
                d.icon_hover[tab] = k::Fade(d.icon_hover[tab], hov_t, io.DeltaTime);
                ImGui::End();
            };

            auto is_raised = [&](const SideItem& it) {
                const bool drag_me = d.drag.active && d.drag.mode == 1 &&
                                     d.drag.current_group == edge && d.drag.tab == it.tab;
                return drag_me || it.selected || it.progress > 0.001f || it.hover > 0.001f;
            };
            for (std::size_t i = 0; i < n; ++i) {
                if (!is_raised(items[i]))
                    draw_side_item(items[i], i);
            }
            for (std::size_t i = 0; i < n; ++i) {
                const bool drag_me = d.drag.active && d.drag.mode == 1 &&
                                     d.drag.current_group == edge && d.drag.tab == items[i].tab;
                if (is_raised(items[i]) && !drag_me)
                    draw_side_item(items[i], i);
            }
            for (std::size_t i = 0; i < n; ++i) {
                if (d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                    d.drag.tab == items[i].tab)
                    draw_side_item(items[i], i);
            }
        };

        auto filter_stage_edge = [&](const std::vector<unsigned>& src) {
            std::vector<unsigned> out;
            out.reserve(src.size());
            for (unsigned tab : src) {
                if (rail_part_visible(d.bar_hidden_mask, kPartDrawerBase + tab))
                    out.push_back(tab);
            }
            return out;
        };
        draw_stage_edge(0, filter_stage_edge(rail_stage_left_));
        draw_stage_edge(1, filter_stage_edge(rail_stage_right_));
    }

    draw_stage_view_tools(state);

    {
        const ImVec4 bar = scene_transport_guard(state, io.DisplaySize, s);
        bool under = false;
        if (bar.z > bar.x && bar.w > bar.y) {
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

    if (studio_palette_open_)
        draw_studio_palette(state);
    if (studio_collab_open_)
        draw_studio_collab(state);
    if (studio_settings_open_)
        draw_studio_settings(state);
    if (!rail_picker_mode_)
        draw_clip_popup(state);
    else
        clip_popup_rect_ = ImVec4();
    draw_fx_browser(state);
    EditorCameraList history{};
    const bool has_cam_history = editor_camera_list(history) && history.total == state.camera_count;
    const auto map_hist_snap = editor_map_edit_snapshot();
    const bool unified_history =
        (map_hist_snap && map_hist_snap->sequence != 0u) ||
        editor_phys_shake_config().sequence != 0u ||
        editor_pov_smooth_config().sequence != 0u ||
        editor_proj_follow_v2_config().sequence != 0u;
    if (state.ready && state.paused && !state.busy && !state.playing && !state.attach_preview &&
        !state.bone_picker && !editor_recording_locks_cameras(editor_recording_status().state) &&
        !io.WantTextInput && !ImGui::IsAnyItemActive() && !sandbox_interaction_active() &&
        (has_cam_history || unified_history)) {
        CameraPose p{};
        p[0] = has_cam_history ? double(history.revision) : 0.0;
        const bool can_undo = unified_history || (has_cam_history && (history.flags & 1u) != 0u);
        const bool can_redo = unified_history || (has_cam_history && (history.flags & 2u) != 0u);
        if (can_undo &&
            ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteAlways)) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            if (unified_history)
                d.send(EditorAction::UnifiedTimelineHistory, 0.0, &p);
            else
                d.send(EditorAction::UndoShot, 0, &p);
        }
        if (can_redo &&
            (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, ImGuiInputFlags_RouteAlways) ||
             ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z,
                             ImGuiInputFlags_RouteAlways))) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            if (unified_history)
                d.send(EditorAction::UnifiedTimelineHistory, 1.0, &p);
            else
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
    if (!rail_picker_mode_) {
        auto& active_sec = d.sections_for(rail_mode_ == 1 ? 1 : 0);
        draw_kara_floating_sections(state, s, font_scale);
        draw_kara_section_context_menu();
        update_kara_section_drag(state, s, font_scale);
        for (std::size_t i = 0; i < RailDesignState::kKaraSectionCount; ++i) {
            const ImVec4 fr = active_sec.float_rects[i];
            if (fr.z > fr.x && fr.w > fr.y &&
                io.MousePos.x >= fr.x && io.MousePos.x <= fr.z &&
                io.MousePos.y >= fr.y && io.MousePos.y <= fr.w)
                hovered_ui = true;
        }
    }
    if (d.sections.dirty_save || d.stage_sections.dirty_save) {
        save_layout();
        d.sections.dirty_save = false;
        d.stage_sections.dirty_save = false;
    }
    if (!hovered_ui && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && ImGui::IsMouseClicked(0) &&
        !sandbox_interaction_active() && !sandbox_pointer_consumed_ &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !d.drag.active &&
        !d.sections.drag.active && !d.stage_sections.drag.active) {
        if (rail_mode_ == 1) {
            if (rail_right_drawer_open())
                rail_selected_ = -1;
            studio_palette_open_ = false;
            studio_collab_open_ = false;
        } else {
            close_rail_drawers();
        }
    }
    if (fx_hover_blink_hash_ != 0 &&
        (fx_hover_blink_frame_ != ImGui::GetFrameCount() || state.playing || state.busy)) {
        clear_fx_hover_blink(state);
    }
    ImGui::PopStyleVar();
    style = previous;
    ImGui::PopFont();
    panel_scale = old_scale;
    panel_font = old_font;
    heading_font = old_heading;
    rail_drawing_ = false;
}

void OverlayPanel::clear_fx_hover_blink(const EditorSnapshot& state) {
    if (fx_hover_blink_hash_ == 0 && !editor_fx_hover_blink_active())
        return;
    fx_hover_blink_hash_ = 0;
    fx_hover_blink_frame_ = -1;
    editor_set_fx_hover_blink(0, nullptr);
    if (!state.stage && rail_design_) {
        CameraPose pose{};
        pose[2] = 1.0;
        rail_design_->send(EditorAction::SetFxSolo, 0.0, &pose);
    }
}

bool OverlayPanel::native_killfeed_visible(const EditorSnapshot& state) const noexcept {
    if (rail_design_ && rail_design_->test_killfeed_preview)
        return true;
    if (state.stage || state.bone_picker || state.object_picker)
        return false;
    const video::Plate plate = video::current_plate();
    if (plate != video::Plate::Unspecified && plate != video::Plate::Color)
        return false;
    const auto kf = editor_killfeed_config();
    if (kf.enabled())
        return true;
    if (!state.hud_follows_camera_kind)
        return false;
    const int kind = state.follow_active                         ? 2
                     : (state.attach_preview || state.video_pov) ? 3
                     : state.playing                             ? 1
                                                                 : 0;
    return (state.hud_presets[kind] & 3u) == 1u;
}

void OverlayPanel::draw_native_killfeed(const EditorSnapshot& state, ImDrawList* target_dl) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const auto kf = editor_killfeed_config();
    const float base_scale = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    const float s = base_scale * std::clamp(kf.scale, 0.65f, 1.60f);
    const float font_scale = rail_font_dpi_ > 0.f ? (s / rail_font_dpi_) : 1.f;
    k::Scope scope(d.kit);
    k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_, rail_font_dpi_,
                rail_label_, rail_font_px_);
    k::SetScale(s);

    struct FeedRow {
        std::string killer;
        std::string victim;
        ImTextureID killer_icon = 0;
        ImTextureID victim_icon = 0;
        std::uint8_t killer_team = 0;
        std::uint8_t victim_team = 0;
        float alpha = 1.f;
    };
    std::vector<FeedRow> rows;
    auto push_preview_rows = [&]() {
        const std::size_t max_r = std::clamp<std::size_t>(kf.max_rows, 1u, 8u);
        const FeedRow samples[3]{
            {"Abrams", "Infernus",
             kf.show_portraits() ? k::HeroPortraitTexture("atlas") : 0,
             kf.show_portraits() ? k::HeroPortraitTexture("inferno") : 0, 2, 3, 1.0f},
            {"Haze", "Seven",
             kf.show_portraits() ? k::HeroPortraitTexture("haze") : 0,
             kf.show_portraits() ? k::HeroPortraitTexture("gigawatt") : 0, 3, 2, 0.92f},
            {"Vindicta", "Bebop",
             kf.show_portraits() ? k::HeroPortraitTexture("hornet") : 0,
             kf.show_portraits() ? k::HeroPortraitTexture("bebop") : 0, 2, 3, 0.65f},
        };
        for (std::size_t i = 0; i < 3 && rows.size() < max_r; ++i)
            rows.push_back(samples[i]);
    };
    const bool live_preview =
        !target_dl && d.killfeed_preview_frame >= ImGui::GetFrameCount() - 1;
    if (d.test_killfeed_preview) {
        push_preview_rows();
    } else {
        EditorReplayEvents events{};
        if (editor_replay_events(events) && events.status == 2 && events.count > 0) {
            auto icon_for = [&](const char* name) -> ImTextureID {
                if (!kf.show_portraits() || !name || !name[0])
                    return 0;
                if (ImTextureID direct = k::HeroPortraitTexture(name))
                    return direct;
                if (const char* lp = std::strrchr(name, '(')) {
                    if (const char* rp = std::strchr(lp + 1, ')'); rp && rp > lp + 1) {
                        std::string hero(lp + 1, std::size_t(rp - lp - 1));
                        if (ImTextureID inner = k::HeroPortraitTexture(hero.c_str()))
                            return inner;
                    }
                }
                return 0;
            };
            auto team_for = [&](std::uint32_t userid) -> std::uint8_t {
                for (std::uint32_t p = 0; p < events.player_count && p < 32u; ++p)
                    if (events.players[p].id == userid)
                        return kf.player_teams[p];
                return 0u;
            };
            const std::int64_t now_tick = std::int64_t(state.tick);
            const std::int64_t window_ticks =
                std::max<std::int64_t>(64, std::llround(double(kf.duration_s) * 64.0));
            const std::int64_t fade_ticks =
                std::max<std::int64_t>(1, std::llround(double(kf.fade_s) * 64.0));
            const std::size_t max_rows = std::clamp<std::size_t>(kf.max_rows, 1u, 8u);
            const std::uint32_t focus_uid =
                kf.filter_mode == killfeed_wire::kFilterSpecificPlayer ? kf.target_player
                                                                       : kf.followed_userid;
            const std::uint8_t focus_team =
                kf.target_team ? kf.target_team : kf.followed_team;

            for (int i = int(events.count) - 1; i >= 0 && rows.size() < max_rows; --i) {
                const auto& kill = events.kills[i];
                const std::int64_t age = now_tick - std::int64_t(kill.tick);
                if (age < 0)
                    continue;
                if (age > window_ticks)
                    break;
                const std::uint8_t kt = team_for(kill.killer);
                const std::uint8_t vt = team_for(kill.victim);
                bool keep = true;
                switch (kf.filter_mode) {
                case killfeed_wire::kFilterFollowedHero:
                    keep = (focus_uid == 0u) || (kill.killer == focus_uid || kill.victim == focus_uid);
                    break;
                case killfeed_wire::kFilterFollowedTeam:
                    keep = (focus_team == 0u) || (kt == focus_team || vt == focus_team);
                    break;
                case killfeed_wire::kFilterSpecificPlayer:
                    keep = (focus_uid == 0u) || (kill.killer == focus_uid || kill.victim == focus_uid);
                    break;
                case killfeed_wire::kFilterKillsOnly:
                    keep = (focus_uid != 0u)
                               ? (kill.killer == focus_uid)
                               : (focus_team == 0u || kt == focus_team);
                    break;
                case killfeed_wire::kFilterDeathsOnly:
                    keep = (focus_uid != 0u)
                               ? (kill.victim == focus_uid)
                               : (focus_team == 0u || vt == focus_team);
                    break;
                default:
                    break;
                }
                if (!keep)
                    continue;
                float a = 1.f;
                if (kf.fade_s > 0.01f && age > window_ticks - fade_ticks)
                    a = std::clamp(float(window_ticks - age) / float(fade_ticks), 0.f, 1.f);
                const char* kn = replay_player_name(events, kill.killer);
                const char* vn = replay_player_name(events, kill.victim);
                rows.push_back({kn, vn, icon_for(kn), icon_for(vn), kt, vt, a});
            }
        }
        if (rows.empty() && live_preview)
            push_preview_rows();
    }
    if (rows.empty())
        return;

    ImDrawList* dl = target_dl ? target_dl : ImGui::GetForegroundDrawList();
    const bool panel_shown = !target_dl && editor_panel_visible() && state.focused;
    const bool on_left = (kf.corner == killfeed_wire::kCornerTopLeft ||
                          kf.corner == killfeed_wire::kCornerBottomLeft);
    const bool on_bottom = (kf.corner == killfeed_wire::kCornerBottomRight ||
                            kf.corner == killfeed_wire::kCornerBottomLeft);
    const float margin_x = 28.f * base_scale;
    const float top_y = (panel_shown ? 86.f : 22.f) * base_scale;
    constexpr float kPadX = 10.f, kRowH = 28.f, kIcon = 18.f, kGap = 6.f;
    const float row_step = (kRowH + 6.f) * s;
    float y = on_bottom
                  ? std::max(top_y, io.DisplaySize.y - (panel_shown ? 112.f : 28.f) * base_scale -
                                        float(rows.size()) * row_step)
                  : top_y;
    auto team_accent = [&](std::uint8_t team, float alpha) -> ImU32 {
        if (!kf.team_colors() || (team != 2u && team != 3u))
            return 0u;
        // Deadlock Amber Hand (warm gold) vs Sapphire Flame (cool blue).
        return (team == 2u) ? IM_COL32(232, 174, 66, int(235.f * alpha))
                            : IM_COL32(82, 162, 255, int(235.f * alpha));
    };
    for (const auto& r : rows) {
        const float kw = std::ceil(k::TextWidth(r.killer.c_str(), k::Role::BodyMedium));
        const float vw = std::ceil(k::TextWidth(r.victim.c_str(), k::Role::Body));
        const float xw = std::ceil(k::TextWidth("\xC3\x97", k::Role::Body));
        const float w =
            (kPadX * 2.f + (r.killer_icon ? (kIcon + kGap) : 0.f) + kw + kGap + xw + kGap +
             (r.victim_icon ? (kIcon + kGap) : 0.f) + vw) *
            s;
        const float h = kRowH * s;
        const float x0 = on_left ? margin_x : (io.DisplaySize.x - margin_x - w);
        const ImRect card(ImVec2(std::round(x0), std::round(y)),
                          ImVec2(std::round(x0 + w), std::round(y + h)));
        k::DropShadow(dl, card, 4.f, ImVec4(0.f, 0.f, 0.f, 0.35f * r.alpha), 12.f, 3.f);
        ImVec4 bg = t::bg_field_soft;
        bg.w = 0.90f * r.alpha;
        ImVec4 border = t::border_default;
        border.w *= r.alpha;
        dl->AddRectFilled(card.Min, card.Max, t::U32(bg), 4.f * s);
        dl->AddRect(card.Min, card.Max, t::U32(border), 4.f * s, 0, std::max(1.f, s));
        if (const ImU32 kbar = team_accent(r.killer_team, r.alpha)) {
            dl->AddRectFilled(ImVec2(card.Min.x, card.Min.y + 3.f * s),
                              ImVec2(card.Min.x + 2.5f * s, card.Max.y - 3.f * s), kbar, 1.5f * s);
        }
        if (const ImU32 vbar = team_accent(r.victim_team, r.alpha)) {
            dl->AddRectFilled(ImVec2(card.Max.x - 2.5f * s, card.Min.y + 3.f * s),
                              ImVec2(card.Max.x, card.Max.y - 3.f * s), vbar, 1.5f * s);
        }

        float cx = card.Min.x + kPadX * s;
        const float ty = card.Min.y + (h - 18.f * s) * 0.5f;
        const float iy = card.Min.y + (h - kIcon * s) * 0.5f;
        if (r.killer_icon) {
            dl->AddImageRounded(r.killer_icon, ImVec2(cx, iy),
                                ImVec2(cx + kIcon * s, iy + kIcon * s), ImVec2(0, 0), ImVec2(1, 1),
                                IM_COL32(255, 255, 255, int(255.f * r.alpha)), 3.f * s);
            cx += (kIcon + kGap) * s;
        }
        ImVec4 kcol = t::text_primary;
        kcol.w *= r.alpha;
        k::PaintText(dl, k::Role::BodyMedium, r.killer.c_str(), ImVec2(cx, ty), 18.f, t::U32(kcol));
        cx += (kw + kGap) * s;
        ImVec4 sep = t::status_error;
        sep.w *= r.alpha;
        k::PaintText(dl, k::Role::Body, "\xC3\x97", ImVec2(cx, ty), 18.f, t::U32(sep));
        cx += (xw + kGap) * s;
        if (r.victim_icon) {
            dl->AddImageRounded(r.victim_icon, ImVec2(cx, iy),
                                ImVec2(cx + kIcon * s, iy + kIcon * s), ImVec2(0, 0), ImVec2(1, 1),
                                IM_COL32(255, 255, 255, int(255.f * r.alpha)), 3.f * s);
            cx += (kIcon + kGap) * s;
        }
        ImVec4 vcol = t::text_muted;
        vcol.w *= r.alpha;
        k::PaintText(dl, k::Role::Body, r.victim.c_str(), ImVec2(cx, ty), 18.f, t::U32(vcol));
        y += row_step;
    }
    (void)font_scale;
}

void OverlayPanel::set_test_killfeed_preview(bool on) noexcept {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->test_killfeed_preview = on;
}

void OverlayPanel::set_test_viewport_pick(bool on) noexcept {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    if (on)
        rail_design_->sandbox.viewport_pick.begin(PickIntent::FollowHero, kPickReplayHeroes, 0u, 1u);
    else
        rail_design_->sandbox.viewport_pick.cancel();
}

void OverlayPanel::set_test_section_hover(int section_idx) noexcept {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->test_section_hover = section_idx;
}

void OverlayPanel::kara_section_float(int section_idx, float x, float y, int mode) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    rail_design_->sections_for(m).pop_out(section_idx, x, y);
}

void OverlayPanel::kara_section_dock(int section_idx, unsigned tab, int col, int order, int mode) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    rail_design_->sections_for(m).dock_at(section_idx, tab, col, order);
}

void OverlayPanel::kara_section_set_collapsed(int section_idx, bool collapsed, int mode) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    auto& sec = rail_design_->sections_for(m);
    sec.ensure_init();
    if (RailDesignState::section_in_mode(section_idx, m)) {
        sec.collapsed[section_idx] = collapsed;
        sec.dirty_measure = true;
    }
}

void OverlayPanel::kara_section_expand_all(int mode) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    auto expand_mode = [&](int m) {
        auto& sec = rail_design_->sections_for(m);
        sec.ensure_init();
        for (std::size_t i = 0; i < RailDesignState::kKaraSectionCount; ++i) {
            if (RailDesignState::section_in_mode(int(i), m))
                sec.collapsed[i] = RailDesignState::legacy_default_collapsed_for(int(i), m);
        }
        sec.dirty_measure = true;
    };
    if (mode < 0) {
        expand_mode(0);
        expand_mode(1);
    } else {
        expand_mode(mode);
    }
}

void OverlayPanel::kara_section_reset(int mode) {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    if (mode < 0)
        rail_design_->reset_all_sections(true);
    else
        rail_design_->sections_for(mode).reset(true);
}

void OverlayPanel::set_cam_tab(int tab) noexcept {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->cam_tab = std::clamp(tab, 0, 3);
    rail_design_->sections_for(0).dirty_measure = true;
    rail_design_->sections_for(1).dirty_measure = true;
}

void OverlayPanel::set_follow_tab(int tab) noexcept {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->follow_tab = std::clamp(tab, 0, 3);
    rail_design_->sections_for(0).dirty_measure = true;
    rail_design_->sections_for(1).dirty_measure = true;
}

void OverlayPanel::set_weather_tab(int tab) noexcept {
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    rail_design_->weather_tab = std::clamp(tab, 0, 4);
    rail_design_->sections_for(0).dirty_measure = true;
    rail_design_->sections_for(1).dirty_measure = true;
}

int OverlayPanel::kara_drawer_cols(unsigned tab, int mode) const noexcept {
    if (!rail_design_)
        return RailDesignState::tab_max_cols(tab, mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0));
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    return rail_design_->sections_for(m).drawer_cols(tab);
}

bool OverlayPanel::kara_section_is_floating(int section_idx, int mode) const noexcept {
    if (!rail_design_)
        return false;
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    if (!RailDesignState::section_in_mode(section_idx, m))
        return false;
    return rail_design_->sections_for(m).floated[section_idx].active;
}

bool OverlayPanel::kara_section_is_collapsed(int section_idx, int mode) const noexcept {
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    if (!RailDesignState::section_in_mode(section_idx, m))
        return false;
    if (!rail_design_)
        return RailDesignState::kSectionMeta[section_idx].default_collapsed;
    auto& sec = rail_design_->sections_for(m);
    sec.ensure_init();
    return sec.collapsed[section_idx];
}

ImVec4 OverlayPanel::kara_section_slot_rect(int section_idx, int mode) const noexcept {
    if (!rail_design_)
        return ImVec4();
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    const auto& sec = rail_design_->sections_for(m);
    for (const auto& sb : sec.frame_slots) {
        if (sb.section == section_idx)
            return ImVec4(sb.rect.Min.x, sb.rect.Min.y, sb.rect.Max.x, sb.rect.Max.y);
    }
    return ImVec4();
}

int OverlayPanel::kara_section_tab(int section_idx, int mode) const noexcept {
    if (!rail_design_)
        return -1;
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    if (!RailDesignState::section_in_mode(section_idx, m))
        return -1;
    return int(rail_design_->sections_for(m).dock[section_idx].tab);
}

int OverlayPanel::kara_section_col(int section_idx, int mode) const noexcept {
    if (!rail_design_)
        return -1;
    const int m = mode >= 0 ? mode : (rail_mode_ == 1 ? 1 : 0);
    if (!RailDesignState::section_in_mode(section_idx, m))
        return -1;
    return int(rail_design_->sections_for(m).dock[section_idx].col);
}

void OverlayPanel::draw_kara_floating_sections(const EditorSnapshot& state, float s,
                                               float font_scale) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    auto& d = *rail_design_;
    const int layout_mode = rail_mode_ == 1 ? 1 : 0;
    auto& sec = d.sections_for(layout_mode);
    auto& io = ImGui::GetIO();
    sec.float_rects.fill(ImVec4());

    std::vector<int> order;
    for (int i = 0; i < int(RailDesignState::kKaraSectionCount); ++i) {
        if (RailDesignState::section_in_mode(i, layout_mode) && sec.floated[i].active &&
            !sec.hidden[i])
            order.push_back(i);
    }
    if (order.empty())
        return;
    std::sort(order.begin(), order.end(),
              [&](int a, int b) { return sec.floated[a].z < sec.floated[b].z; });

    const float pad = 20.f;
    const float content_w = 360.f;
    const float card_w = (content_w + 2.f * pad) * s;
    const float min_y = layout_mode == 1 ? 16.f * s : 76.f * s;
    const ImGuiWindowFlags wflags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                    ImGuiWindowFlags_NoScrollWithMouse;
    for (int idx : order) {
        auto& f = sec.floated[idx];
        // Clamp floating window position inside viewport cleanly.
        f.x = std::clamp(f.x, 12.f * s, std::max(12.f * s, io.DisplaySize.x - card_w - 12.f * s));
        f.y = std::clamp(f.y, min_y, std::max(min_y, io.DisplaySize.y - 96.f * s));

        // Measure body height off-screen on first float / scale or collapse change;
        // subsequent frames reuse the real on-screen drawn_h from the previous frame.
        const bool is_collapsed = sec.collapsed[idx];
        float used_h = f.measured_h;
        if (used_h < 0.f || std::abs(f.measured_scale - s) > 1e-4f ||
            f.measured_collapsed != is_collapsed) {
            char mid[48];
            std::snprintf(mid, sizeof(mid), "##kara-float-measure-%d", idx);
            ImGui::SetNextWindowPos(ImVec2(-40000, -40000));
            ImGui::SetNextWindowSize(ImVec2(card_w, 3000.f * s));
            ImGui::Begin(mid, nullptr,
                         wflags | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::SetWindowFontScale(font_scale);
            ImGui::BeginDisabled();
            k::BeginRegion(ImGui::GetWindowPos(), content_w);
            draw_kara_section_card(state, idx, true, true);
            used_h = k::EndRegion();
            ImGui::EndDisabled();
            ImGui::End();
            f.measured_h = used_h;
            f.measured_scale = s;
            f.measured_collapsed = is_collapsed;
        }

        const float max_h = std::max(120.f * s, io.DisplaySize.y - f.y - 16.f * s);
        const float wanted_h = (used_h + 2.f * pad) * s;
        const float win_h = std::min(wanted_h, max_h);
        const bool scroll = wanted_h > max_h + 0.5f;

        char wid[48];
        std::snprintf(wid, sizeof(wid), "##kara-float-%d", idx);
        ImGui::SetNextWindowPos(ImVec2(std::round(f.x), std::round(f.y)), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(std::round(card_w), std::round(win_h)), ImGuiCond_Always);
        if (ImGui::Begin(wid, nullptr, wflags)) {
            ImGui::SetWindowFontScale(font_scale);
            auto* dl = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetWindowPos();
            const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                ImGui::IsMouseClicked(0)) {
                sec.bring_to_front(idx);
            }
            const float radius = 10.f; // Kara --r-float
            k::DropShadow(dl, ImRect(a, b), radius, ImVec4(0.f, 0.f, 0.f, 0.45f), 26.f, 10.f);
            dl->AddRectFilled(a, b, t::U32(t::bg_surface), radius * s);
            dl->AddRect(a, b, t::U32(t::border_default), radius * s, 0, std::max(1.f, s));

            const float body_h = std::max(1.f, win_h - 2.f * pad * s);
            if (scroll) {
                const float gutter_px = 18.f * s;
                ImGui::SetCursorScreenPos(ImVec2(a.x + pad * s - gutter_px, a.y + pad * s));
                ImGui::BeginChild("##float-scroll",
                                  ImVec2(content_w * s + gutter_px + ImGui::GetStyle().ScrollbarSize +
                                             6.f * s,
                                         body_h),
                                  ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x + gutter_px,
                                                 ImGui::GetCursorScreenPos().y));
            } else {
                ImGui::SetCursorScreenPos(ImVec2(a.x + pad * s, a.y + pad * s));
            }
            k::BeginRegion(ImGui::GetCursorScreenPos(), content_w);
            draw_kara_section_card(state, idx, true, false);
            const float drawn_h = k::EndRegion();
            f.measured_h = drawn_h;
            f.measured_scale = s;
            f.measured_collapsed = sec.collapsed[idx];
            if (scroll) {
                ImGui::SetCursorPosY(drawn_h * s);
                ImGui::Dummy(ImVec2(1, 1));
                ImGui::EndChild();
            }
            sec.float_rects[idx] = ImVec4(a.x, a.y, b.x, b.y);
        }
        ImGui::End();
    }
}

void OverlayPanel::draw_kara_section_context_menu() {
    namespace k = rail_kit;
    auto& d = *rail_design_;
    const int layout_mode = rail_mode_ == 1 ? 1 : 0;
    auto& sec = d.sections_for(layout_mode);
    if (sec.open_context_popup) {
        ImGui::OpenPopup("##kara-section-ctx");
        sec.open_context_popup = false;
    }
    if (!RailDesignState::section_in_mode(sec.context_section, layout_mode))
        return;
    const int idx = sec.context_section;
    const auto home_tab = RailDesignState::home_tab_for(idx, layout_mode);
    const bool is_float = sec.floated[idx].active;
    const bool is_collapsed = sec.collapsed[idx];
    ImGui::SetNextWindowPos(sec.context_pos, ImGuiCond_Appearing);
    if (k::BeginPopupMenu("##kara-section-ctx")) {
        if (ImGui::MenuItem(is_collapsed ? "Expand section" : "Collapse section")) {
            sec.toggle_collapse(idx);
            d.sync_rig_pose_toggle(idx);
        }
        if (is_float) {
            char ret_lbl[64];
            std::snprintf(ret_lbl, sizeof(ret_lbl), "Return to %s",
                          RailDesignState::customizable_tab_name(home_tab));
            if (ImGui::MenuItem(ret_lbl)) {
                sec.return_home(idx);
                if (home_tab == kRailTabWeather) {
                    const int wt = RailDesignState::weather_tab_for_kara_section(idx);
                    if (wt >= 0) d.weather_tab = wt;
                } else if (home_tab == kRailTabRig) {
                    if (RailDesignState::rig_pose_for_kara_section(idx) >= 0)
                        d.sandbox.rig_page = 0;
                }
            }
        } else {
            if (ImGui::MenuItem("Pop out as floating panel")) {
                const auto& io = ImGui::GetIO();
                const float s = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
                const float min_y = layout_mode == 1 ? 16.f * s : 88.f * s;
                sec.pop_out(idx, std::clamp(sec.context_pos.x + 24.f * s, 24.f * s,
                                            std::max(24.f * s, io.DisplaySize.x - 420.f * s)),
                            std::clamp(sec.context_pos.y, min_y,
                                       std::max(min_y, io.DisplaySize.y - 240.f * s)));
            }
            std::vector<int> col_list;
            sec.sections_in(sec.dock[idx].tab, sec.dock[idx].col, col_list);
            const auto pos_it = std::find(col_list.begin(), col_list.end(), idx);
            const int cur_i = pos_it == col_list.end() ? -1 : int(pos_it - col_list.begin());
            if (ImGui::MenuItem("Move up", nullptr, false, cur_i > 0))
                sec.move_in_column(idx, -1);
            if (ImGui::MenuItem("Move down", nullptr, false,
                                cur_i >= 0 && cur_i + 1 < int(col_list.size())))
                sec.move_in_column(idx, 1);
            if (RailDesignState::tab_max_cols(sec.dock[idx].tab, layout_mode) > 1) {
                const int other_col = sec.dock[idx].col == 0 ? 1 : 0;
                if (ImGui::MenuItem(other_col == 1 ? "Move to right column"
                                                   : "Move to left column"))
                    sec.dock_at(idx, sec.dock[idx].tab, other_col, 99);
            }
        }
        if (ImGui::BeginMenu("Move to")) {
            static constexpr unsigned kReplayTargets[7]{0u, 1u, 2u, 3u, 11u, 15u, 4u};
            static constexpr unsigned kStageTargets[7]{6u, 10u, 11u, 8u, 7u, 15u, 4u};
            const unsigned* targets = layout_mode == 1 ? kStageTargets : kReplayTargets;
            const std::size_t n_targets = layout_mode == 1 ? std::size(kStageTargets)
                                                           : std::size(kReplayTargets);
            for (std::size_t ti = 0; ti < n_targets; ++ti) {
                const unsigned t = targets[ti];
                const bool here = !is_float && sec.dock[idx].tab == t;
                if (ImGui::MenuItem(RailDesignState::customizable_tab_name(t), nullptr, here)) {
                    const int col = (RailDesignState::tab_max_cols(t, layout_mode) > 1 &&
                                     sec.dock[idx].col == 1)
                                        ? 1
                                        : 0;
                    sec.dock_at(idx, t, col, 99);
                    if (t == kRailTabWeather) {
                        const int wt = RailDesignState::weather_tab_for_kara_section(idx);
                        if (wt >= 0) d.weather_tab = wt;
                    } else if (t == kRailTabRig &&
                               RailDesignState::rig_pose_for_kara_section(idx) >= 0) {
                        d.sandbox.rig_page = 0;
                    }
                    rail_selected_ = int(t);
                    rail_paths_open_ = false;
                }
            }
            ImGui::EndMenu();
        }
        if (!is_float && sec.dock[idx].tab != home_tab) {
            char ret_lbl[64];
            std::snprintf(ret_lbl, sizeof(ret_lbl), "Return to %s",
                          RailDesignState::customizable_tab_name(home_tab));
            if (ImGui::MenuItem(ret_lbl)) {
                sec.return_home(idx);
                if (home_tab == kRailTabWeather) {
                    const int wt = RailDesignState::weather_tab_for_kara_section(idx);
                    if (wt >= 0) d.weather_tab = wt;
                } else if (home_tab == kRailTabRig &&
                           RailDesignState::rig_pose_for_kara_section(idx) >= 0) {
                    d.sandbox.rig_page = 0;
                }
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Hide section"))
            sec.set_hidden(idx, true);
        if (ImGui::MenuItem("Reset section layout", nullptr, false, sec.any_customized()))
            sec.reset(true);
        k::EndPopupMenu();
    } else if (!ImGui::IsPopupOpen("##kara-section-ctx")) {
        sec.context_section = -1;
    }
}

void OverlayPanel::update_kara_section_drag(const EditorSnapshot& state, float s,
                                            float font_scale) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    auto& d = *rail_design_;
    const int layout_mode = rail_mode_ == 1 ? 1 : 0;
    auto& sec = d.sections_for(layout_mode);
    auto& drag = sec.drag;
    auto& io = ImGui::GetIO();
    if (!drag.pending && !drag.active)
        return;
    if (!RailDesignState::section_in_mode(drag.section, layout_mode)) {
        drag = {};
        return;
    }
    const float move_dist = std::hypot(io.MousePos.x - drag.press_mouse.x,
                                       io.MousePos.y - drag.press_mouse.y);
    if (drag.pending && !drag.active && ImGui::IsMouseDown(0) && move_dist > 4.f * s) {
        drag.active = true;
        sec.bring_to_front(drag.section);
    }
    if (!ImGui::IsMouseDown(0)) {
        if (drag.active) {
            if (drag.has_target && drag.target_tab >= 0 &&
                RailDesignState::is_customizable_tab(unsigned(drag.target_tab), layout_mode)) {
                sec.dock_at(drag.section, unsigned(drag.target_tab), drag.target_col,
                            drag.target_index);
                if (drag.target_tab == int(kRailTabWeather)) {
                    const int wt = RailDesignState::weather_tab_for_kara_section(drag.section);
                    if (wt >= 0) d.weather_tab = wt;
                } else if (drag.target_tab == int(kRailTabRig) &&
                           RailDesignState::rig_pose_for_kara_section(drag.section) >= 0) {
                    d.sandbox.rig_page = 0;
                }
                if (drag.pill_drop) {
                    rail_selected_ = drag.target_tab;
                    rail_paths_open_ = false;
                    if (layout_mode == 1)
                        d.stage_drawer_y_offset = 0.f;
                }
            } else {
                const float fx = io.MousePos.x - drag.grab_offset.x;
                const float fy = io.MousePos.y - drag.grab_offset.y;
                sec.pop_out(drag.section, fx, fy);
            }
        } else if (drag.pending) {
            if (drag.from_grip) {
                sec.context_section = drag.section;
                sec.context_pos = ImVec2(io.MousePos.x + 6.f * s, io.MousePos.y + 6.f * s);
                sec.open_context_popup = true;
            } else {
                sec.toggle_collapse(drag.section);
                d.sync_rig_pose_toggle(drag.section);
            }
        }
        drag = {};
        return;
    }
    if (!drag.active)
        return;

    // Live floating reposition when dragging an existing floating panel outside drawers.
    drag.has_target = false;
    drag.pill_drop = false;
    float best_col_dist = 1e30f;
    for (const auto& cb : sec.frame_cols) {
        ImRect expanded = cb.rect;
        expanded.Min.x -= 25.f * s;
        expanded.Max.x += 25.f * s;
        expanded.Min.y -= 24.f * s;
        expanded.Max.y += 48.f * s;
        if (!expanded.Contains(io.MousePos))
            continue;
        const float cx = (cb.rect.Min.x + cb.rect.Max.x) * 0.5f;
        const float dist = std::abs(io.MousePos.x - cx);
        if (drag.has_target && dist >= best_col_dist)
            continue;
        best_col_dist = dist;
        drag.has_target = true;
        drag.target_tab = cb.tab;
        drag.target_col = cb.col;
        drag.line_x0 = cb.rect.Min.x;
        drag.line_x1 = cb.rect.Max.x;
        int best_idx = 0;
        float best_y = cb.rect.Min.y;
        int seen = 0;
        for (const auto& sb : sec.frame_slots) {
            if (sb.tab != cb.tab || sb.col != cb.col || sb.section == drag.section)
                continue;
            const float mid_y = (sb.rect.Min.y + sb.rect.Max.y) * 0.5f;
            if (io.MousePos.y >= mid_y) {
                best_idx = seen + 1;
                best_y = sb.rect.Max.y + 10.f * s;
            } else if (seen == 0) {
                best_y = sb.rect.Min.y - 6.f * s;
            }
            ++seen;
        }
        drag.target_index = best_idx;
        drag.line_y = best_y;
    }
    if (!drag.has_target && drag.pill_hover_tab >= 0 &&
        RailDesignState::is_customizable_tab(unsigned(drag.pill_hover_tab), layout_mode)) {
        drag.has_target = true;
        drag.pill_drop = true;
        drag.target_tab = drag.pill_hover_tab;
        drag.target_col = 0;
        drag.target_index = 99;
    }

    if (drag.from_float && !drag.has_target) {
        auto& f = sec.floated[drag.section];
        f.x = io.MousePos.x - drag.grab_offset.x;
        f.y = io.MousePos.y - drag.grab_offset.y;
        sec.dirty_save = true;
    }

    auto* fg = ImGui::GetForegroundDrawList();
    if (drag.has_target && !drag.pill_drop) {
        const float ly = std::round(drag.line_y);
        const ImU32 acc = t::U32(t::accent_default);
        fg->AddRectFilled(ImVec2(drag.line_x0, ly - 1.f * s), ImVec2(drag.line_x1, ly + 1.f * s),
                          acc, 1.f * s);
        fg->AddCircleFilled(ImVec2(drag.line_x0, ly), 3.f * s, acc, 12);
        fg->AddCircleFilled(ImVec2(drag.line_x1, ly), 3.f * s, acc, 12);
    }
    if (!drag.from_float || drag.has_target) {
        const float cw = 400.f * s;
        const float ch = 60.f * s;
        const ImVec2 p0(std::round(io.MousePos.x - drag.grab_offset.x),
                        std::round(io.MousePos.y - drag.grab_offset.y));
        const ImVec2 p1(p0.x + cw, p0.y + ch);
        const ImRect card(p0, p1);
        k::DropShadow(fg, card, 10.f, ImVec4(0.f, 0.f, 0.f, 0.45f), 24.f, 10.f);
        ImVec4 bg = t::bg_surface;
        bg.w = 0.94f;
        fg->AddRectFilled(p0, p1, t::U32(bg), 10.f * s);
        fg->AddRect(p0, p1, t::U32(drag.has_target ? t::accent_default : t::border_default),
                    10.f * s, 0, std::max(1.f, s));
        const auto& meta = RailDesignState::kSectionMeta[drag.section];
        k::PaintText(fg, k::Role::Title, meta.title, ImVec2(p0.x + 20.f * s, p0.y + 12.f * s),
                     18.f, t::U32(t::text_primary));
        char hint_buf[96];
        const char* hint = "Drop on a drawer, hover a pill to open, or release to pop out";
        if (drag.pill_drop) {
            std::snprintf(hint_buf, sizeof(hint_buf), "Release to move to %s (or hold to open)",
                          RailDesignState::customizable_tab_name(unsigned(drag.target_tab)));
            hint = hint_buf;
        } else if (drag.has_target) {
            hint = "Release to dock here";
        }
        k::PaintText(fg, k::Role::Small, hint, ImVec2(p0.x + 20.f * s, p0.y + 34.f * s), 14.f,
                     t::U32(t::text_muted));
    }
    (void)state;
    (void)font_scale;
}
}
