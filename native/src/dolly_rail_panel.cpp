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
    return tab == OverlayPanel::kRailTabModeStage || tab == OverlayPanel::kRailTabModeCamera;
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
    default:                               return rail_icons::Rail::Camera;
    }
}
// Motion tokens (docs/collab/KARA_MOTION_GUIDE.md section 3).
constexpr float kRailOpenOmega = 19.5f;   // drawer open/close & height, zeta 1, no overshoot
constexpr float kRailHoverOmega = 21.0f;  // rail button 18 px peek spring
constexpr float kRailSlideOmega = 17.5f;  // Replay <-> Stage mode slide
constexpr float kRailSlotOmega = 22.0f;   // make room / hop / drop / Esc restore
constexpr float kRailSlackOmega = 90.0f;  // A18: drag-start threshold slack decay
constexpr float kRailClosedSize = 65.0f;
constexpr float kRailHoverPeek = 18.0f;
constexpr float kRailGap = 5.0f;
constexpr float kRailContactGap = 2.0f;   // A5: contact begins when 5 px gap closes to 2 px
constexpr float kRailPushGive = 10.0f;    // A5: resistance G = 10 px*s (e*G/(G+e))
constexpr float kRailWallD = 16.0f;       // A5: rubber-band D = 16 px*s, c = 0.55
constexpr float kRailPitch = kRailClosedSize + kRailGap; // 70 px
constexpr float kStageBandTop = 84.0f;
constexpr float kStageRestTop = 390.0f;
constexpr float kStageMinDrawerHeight = 160.0f;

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

float rail_layout_scale(ImVec2 display) noexcept {
    return std::max(.25f, std::min(display.x / 1920.f, display.y / 1080.f));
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
            d.icon_hover[i] = 0.f;
            d.alpha[i] = 0.f;
        }
        return;
    }
    if (next == rail_mode_ && d.mode_switch.phase == 0)
        return;
    d.mode_switch.target_mode = next;
    rail_selected_ = -1;
    rail_paths_open_ = false;
    bool any_open = false;
    for (unsigned i = 0; i < kRailTabs; ++i) {
        d.open_spring[i].set(0.f);
        if (d.open_spring[i].value > 0.01f)
            any_open = true;
    }
    if (any_open) {
        d.mode_switch.phase = 1; // ClosingDrawers first
    } else {
        d.mode_switch.phase = 2; // SlidingOut
        d.mode_switch.slide.set(1.f);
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
                       rail_font_dpi_, rail_label_);
    const float old_scale = panel_scale;
    panel_scale = rail_layout_scale(ImGui::GetIO().DisplaySize);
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
                rail_label_);
    auto& io = ImGui::GetIO();
    const float old_scale = panel_scale;
    const auto old_font = panel_font, old_heading = heading_font;
    const float s = rail_layout_scale(io.DisplaySize);
    const float origin = (io.DisplaySize.x - 1920 * s) * .5f;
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
    style.PopupBorderSize = 0;
    style.ScrollbarSize = 8 * s;
    style.Colors[ImGuiCol_Text] = t::text_primary;
    style.Colors[ImGuiCol_PopupBg] = t::bg_surface;
    style.Colors[ImGuiCol_ModalWindowDimBg] =
        ImVec4(t::bg_window.x, t::bg_window.y, t::bg_window.z, .6f);

    // Drawer widths (design px) and tooltip names for all kRailTabs (14).
    constexpr float widths[kRailTabs]{
        444, 444, 897, 897, 897, 444, // 0..5 Camera, Follow, Bone, Look, Export, Campaths
        444, 444, 897,                // 6..8 Scene, Rig, FX
        444, 444, 444,                // 9..11 Settings, Library, Weather
        65,  65                       // 12..13 Stage (action), Camera (action)
    };
    constexpr const char* names[kRailTabs]{
        "Camera", "Follow", "Bone", "Look", "Export", "Campaths",
        "Scene",  "Rig",    "FX",
        "Settings", "Library", "Weather",
        "Stage", "Camera"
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

    // Smooth chrome fade (UX1) while a tile drag, gizmo, bone ring, IK drag,
    // orbit or RMB flight owns the viewport. The 3D overlay never fades.
    {
        const bool acting =
            d.sandbox.drag_active || d.sandbox.gizmo.active || d.sandbox.ring.active ||
            d.sandbox.ik_drag.active || d.sandbox.orbit.active || d.sandbox.fly.active ||
            state.owner == EditorOwner::Flight;
        const float fade_target = acting ? .14f : 1.f;
        if (reduced_motion_)
            d.ui_fade_alpha = fade_target;
        else {
            const float dt = std::min(std::max(io.DeltaTime, 0.f), 0.05f);
            d.ui_fade_alpha += (fade_target - d.ui_fade_alpha) * (1 - std::exp(-dt / .06f));
            if (std::abs(d.ui_fade_alpha - fade_target) < .002f)
                d.ui_fade_alpha = fade_target;
        }
        rail_chrome_alpha_ = d.ui_fade_alpha;
    }
    handle_studio_hotkeys(state);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, previous.Alpha * d.ui_fade_alpha);
    bool hovered_ui = false;
    const bool studio_mode = studio_layout_active(state) && !rail_picker_mode_;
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

    // Advance Replay <-> Stage mode switch state machine (critically-damped
    // springs, zero overshoot; open drawers close first).
    if (!studio_mode && d.mode_switch.phase != 0) {
        if (d.mode_switch.phase == 1) {
            bool any_open = false;
            for (unsigned i = 0; i < kRailTabs; ++i) {
                d.open_spring[i].set(0.f);
                if (d.open_spring[i].value > 0.01f)
                    any_open = true;
            }
            if (!any_open || reduced_motion_) {
                d.mode_switch.phase = 2;
                d.mode_switch.slide.set(1.f);
            }
        }
        if (d.mode_switch.phase == 2) {
            d.mode_switch.slide.set(1.f);
            d.mode_switch.slide.step(io.DeltaTime, kRailSlideOmega, reduced_motion_);
            if (d.mode_switch.slide.value >= 0.985f || reduced_motion_) {
                rail_mode_ = d.mode_switch.target_mode;
                d.mode_switch.slide.snap(reduced_motion_ ? 0.f : 1.f);
                d.mode_switch.slide.set(0.f);
                for (unsigned i = 0; i < kRailTabs; ++i) {
                    d.hover_spring[i].snap(0.f);
                    d.icon_hover[i] = 0.f;
                    d.off_edge_spring[i].snap(0.f);
                    d.slot_spring[i].initialized = false;
                }
                d.mode_switch.phase = reduced_motion_ ? 0 : 3;
            }
        } else if (d.mode_switch.phase == 3) {
            d.mode_switch.slide.set(0.f);
            d.mode_switch.slide.step(io.DeltaTime, kRailSlideOmega, reduced_motion_);
            if (d.mode_switch.slide.settled()) {
                d.mode_switch.slide.snap(0.f);
                d.mode_switch.phase = 0;
            }
        }
    }
    const float mode_slide = d.mode_switch.slide.value;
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
            const float min_x = origin + 59.f * s;
            const float max_x = origin + 1861.f * s - kRailClosedSize * s;
            if (!ImGui::IsMouseDown(0)) {
                if (d.drag.active) {
                    // A7: 100 ms ring-buffer throw velocity + projection (0.1 s * v),
                    // capped at 1 extra slot past release slot.
                    const float throw_v = d.drag.compute_velocity(now_sec, 1200.f * s);
                    auto& vec = d.drag.current_group == 0 ? rail_replay_left_ : rail_replay_right_;
                    auto it = std::find(vec.begin(), vec.end(), d.drag.tab);
                    if (it != vec.end() && std::abs(throw_v) > 350.f * s) {
                        const std::size_t idx = std::size_t(it - vec.begin());
                        const float group_x0 =
                            d.drag.current_group == 0
                                ? min_x
                                : origin + 1861.f * s -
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
                const float dist = std::hypot(io.MousePos.x - d.drag.press_mouse.x,
                                              io.MousePos.y - d.drag.press_mouse.y);
                if (!d.drag.active && dist > 5.f * s) {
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
                        origin + 1861.f * s - float(rail_replay_right_.size()) * kRailPitch * s;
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
                                : origin + 1861.f * s -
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

        // Step springs and lay out both top-rail groups (left flows right;
        // right anchors flush at origin + 1861 * s).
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
            auto& open_sp = d.open_spring[tab];
            if (!open_sp.initialized)
                open_sp.snap(0.f);
            open_sp.set(it.selected ? 1.f : 0.f);
            open_sp.step(io.DeltaTime, kRailOpenOmega, reduced_motion_);
            auto& hov_sp = d.hover_spring[tab];
            if (!hov_sp.initialized)
                hov_sp.snap(0.f);
            hov_sp.step(io.DeltaTime, kRailHoverOmega, reduced_motion_);
            it.progress = std::clamp(open_sp.value, 0.f, 1.f);
            it.hover = std::clamp(hov_sp.value, 0.f, 1.f) * (1.f - it.progress);
            it.pad = (tab == kRailTabSettings) ? 20.f
                     : (tab == kRailTabCamera || tab == kRailTabFollow || tab == kRailTabCampaths)
                         ? 21.f
                         : 31.f;
            it.content_width = action ? 0.f : (widths[tab] - 2.f * it.pad + 1.f);
            measure_drawer(tab, it.content_width, false);
            const float wanted_height =
                action ? kRailClosedSize
                       : (rail_body_height_[tab] + it.pad + (it.pad - 1.f) + 64.f);
            // A1: height uses a critically-damped Spring (omega 19.5), snapped only while closed.
            auto& h_sp = d.height_spring[tab];
            if (!h_sp.initialized || it.progress <= 0.f)
                h_sp.snap(wanted_height);
            else {
                h_sp.set(wanted_height);
                h_sp.step(io.DeltaTime, kRailOpenOmega, reduced_motion_, true, 0.5f, 2.0f);
            }
            it.target_height = h_sp.value * s;
            it.max_height =
                std::max(160 * s, std::min(io.DisplaySize.y - 210 * s, dock_top - 12 * s));
            it.scroll = !action && (wanted_height * s > it.max_height + 0.5f);
            const float closed_height = (kRailClosedSize + kRailHoverPeek * it.hover) * s;
            it.width = (kRailClosedSize + (widths[tab] - kRailClosedSize) * it.progress) * s;
            it.height =
                action ? closed_height
                       : closed_height +
                             (std::min(it.target_height, it.max_height) - closed_height) *
                                 it.progress;
            return it;
        };

        // Left group: flows left -> right starting at origin + 59 * s.
        float lx = origin + 59.f * s;
        for (unsigned tab : rail_replay_left_) {
            if (rail_picker_mode_ && tab != kRailTabCampaths)
                continue;
            TopItem it = build_top_item(tab, 0);
            it.target_x = lx;
            lx += it.width + kRailGap * s;
            items.push_back(it);
        }
        // Right group: anchored flush right at origin + 1861 * s.
        if (!rail_picker_mode_) {
            std::vector<TopItem> right_items;
            right_items.reserve(rail_replay_right_.size());
            float total_w = 0.f;
            for (std::size_t i = 0; i < rail_replay_right_.size(); ++i) {
                TopItem it = build_top_item(rail_replay_right_[i], 1);
                total_w += it.width + (i ? kRailGap * s : 0.f);
                right_items.push_back(it);
            }
            float rx = origin + 1861.f * s - total_w;
            for (auto& it : right_items) {
                it.target_x = rx;
                rx += it.width + kRailGap * s;
                items.push_back(it);
            }
        }

        // Resolve visual X: smooth sibling push (A5/A8) during drag & settle,
        // locked directly to target_x otherwise so opening drawers never lag.
        bool any_slot_moving = d.drag.active || drag_just_released;
        for (const auto& it : items) {
            auto& sp = d.slot_spring[it.tab];
            if (sp.initialized && !sp.settled(0.5f, 2.0f))
                any_slot_moving = true;
        }
        for (auto& it : items) {
            auto& sp = d.slot_spring[it.tab];
            if (d.drag.active && d.drag.mode == 0 && d.drag.tab == it.tab) {
                it.draw_x = d.drag.current_pos;
                sp.snap(it.draw_x);
            } else if (any_slot_moving) {
                if (!sp.initialized)
                    sp.snap(it.target_x);
                sp.set(it.target_x, true); // A8: keep velocity on make-room retarget
                sp.step(io.DeltaTime, kRailSlotOmega, reduced_motion_, true, 0.5f, 2.0f);
                it.draw_x = sp.value;
            } else {
                sp.snap(it.target_x);
                it.draw_x = it.target_x;
            }
        }
        // A5: coupled 1:1 contact push on the active top-rail group while dragging.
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

        // Draw top-rail buttons/drawers (held dragged button drawn last so it sits on top).
        auto draw_top_item = [&](const TopItem& it) {
            const unsigned tab = it.tab;
            const bool action = rail_is_action(tab);
            const bool held = d.drag.active && d.drag.mode == 0 && d.drag.tab == tab;
            const float slide_y = std::round((it.height + 2.f * s) * mode_slide);
            const float pixel_x = std::round(it.draw_x);
            const float pixel_w = std::round(it.draw_x + it.width) - pixel_x;
            const float pixel_h = std::round(it.height);
            char id[40];
            std::snprintf(id, sizeof(id), "##rail-tab%u", tab);
            ImGui::SetNextWindowPos(ImVec2(pixel_x, -slide_y));
            ImGui::SetNextWindowSize(ImVec2(pixel_w, pixel_h));
            const bool hidden = mode_slide > 0.99f;
            if (mode_slide > 0.001f)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                                    ImGui::GetStyle().Alpha * (1.f - mode_slide));
            ImGui::Begin(id, nullptr,
                         flags | (hidden ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
            if (held)
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImGui::SetWindowFontScale(font_scale);
            auto* dl = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetWindowPos();
            const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
            // No gray hover fill / no blue hover indicator (Kara's rule).
            dl->AddRectFilled(a, b, t::U32(t::border_soft), 31 * s, ImDrawFlags_RoundCornersBottom);
            dl->AddRectFilled(ImVec2(a.x + s, a.y), ImVec2(b.x - s, b.y - s),
                              t::U32(t::bg_surface), 30 * s, ImDrawFlags_RoundCornersBottom);
            hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
            if (!action) {
                const float fade_target = std::clamp((it.progress - 0.55f) / 0.45f, 0.f, 1.f);
                const float alpha = d.alpha[tab] =
                    reduced_motion_
                        ? (it.selected ? 1.f : 0.f)
                        : std::clamp(it.selected ? fade_target
                                                 : std::min(d.alpha[tab], fade_target),
                                     0.f, 1.f);
                if (alpha > .001f) {
                    lite_page_ = legacy_page(tab);
                    const float card_x =
                        it.group == 1 ? (a.x + (pixel_w - widths[tab] * s)) : a.x;
                    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
                    ImGui::PushClipRect(a, ImVec2(b.x, std::max(a.y, b.y - 64 * s)), true);
                    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                    ImGui::BeginDisabled(!it.selected || it.progress < .96f);
                    ImGui::SetCursorScreenPos(ImVec2(card_x + it.pad * s, a.y + it.pad * s));
                    const float body_height = std::max(1.f, pixel_h - (it.pad + 64.f) * s);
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
                    ImGui::PopStyleVar();
                }
            }
            // Identical 23x23 icon placement for all top-rail buttons (incl. Stage).
            // A4: icon ink rides fast-in / slow-out Fade channel (not peek spring).
            const ImVec2 icon_center((a.x + b.x) * .5f, b.y - (32.5f - .5f * it.progress) * s);
            const float icon_lit = std::max(it.progress, d.icon_hover[tab]);
            rail_icons::DrawRail(dl, rail_icon_for(tab, false), icon_center, s,
                                 t::U32(t::Mix(t::text_muted, t::text_primary, icon_lit)));
            const ImRect hit(ImVec2(a.x, it.selected ? b.y - 64 * s : a.y), b);
            check_drag_start(tab, 0, it.group, it.draw_x, hit,
                             !it.selected && it.progress < 0.05f && !rail_picker_mode_);
            ImGui::SetCursorScreenPos(hit.Min);
            const bool clicked =
                !hidden &&
                ImGui::InvisibleButton("##rail-button", hit.GetSize(),
                                       ImGuiButtonFlags_None);
            if (clicked && !d.drag.suppress_click && !drag_just_released && !mode_switching) {
                if (tab == kRailTabModeStage) {
                    set_rail_mode(1, true);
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
            }
            if (!hidden && !d.drag.active && ImGui::IsItemHovered())
                k::ShowTooltip(names[tab]);
            const bool is_hov = !hidden && !d.drag.active &&
                                ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                                ImGui::IsMouseHoveringRect(a, b);
            d.hover_spring[tab].set(is_hov ? 1.f : 0.f);
            d.icon_hover[tab] = k::Fade(d.icon_hover[tab], is_hov ? 1.f : 0.f, io.DeltaTime);
            ImGui::End();
            if (mode_slide > 0.001f)
                ImGui::PopStyleVar();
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

    // =========================================================================
    // STAGE LAYOUT (Left edge: Scene, Library, Weather, FX, Rig;
    //               Right edge: Camera, Settings, Export;
    //               buttons draggable along AND between edges)
    // =========================================================================
    if (!studio_mode && rail_mode_ == 1) {
        constexpr float pad = 20.f, handle_width = 52.f;
        constexpr float narrow_content_width = 378.f;
        constexpr float scroll_gap = 8.f, handle_gap = 12.f;
        const float scroll_lane = scroll_gap + style.ScrollbarSize / s + handle_gap;
        constexpr float header_gap = 12.f;
        // Section 2 band: y = 84 to 22 px above docked transport.
        const float band_top = kStageBandTop * s;
        const float band_bottom =
            std::max(band_top + kRailClosedSize * s,
                     io.DisplaySize.y - (docked_transport_height(state) + 8.f * s) - 22.f * s);
        const float band_height = std::max(0.f, band_bottom - band_top);

        // Handle Stage vertical + cross-edge drag-to-reorder before computing slot coordinates.
        bool stage_drag_released = false;
        if (d.drag.pending && d.drag.mode == 1) {
            auto edge_rest_top = [&](const std::vector<unsigned>& v) {
                const float rh = float(v.size()) * kRailClosedSize * s +
                                 float(v.size() > 0 ? v.size() - 1 : 0) * kRailGap * s;
                return std::clamp(kStageRestTop * s, band_top,
                                  std::max(band_top, band_bottom - rh));
            };
            if (!ImGui::IsMouseDown(0)) {
                if (d.drag.active) {
                    // A7: 100 ms ring-buffer velocity + projection (0.1 s * v), max 1 extra slot.
                    const float throw_v = d.drag.compute_velocity(now_sec, 1200.f * s);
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
                const float dist = std::hypot(io.MousePos.x - d.drag.press_mouse.x,
                                              io.MousePos.y - d.drag.press_mouse.y);
                if (!d.drag.active && dist > 5.f * s) {
                    d.drag.active = true;
                    d.drag.suppress_click = true;
                    // Close any open Stage drawer so reordering runs across uniform 65 px slots.
                    rail_selected_ = -1;
                    // A18: slack offset decays the 5 px threshold jump smoothly to 0.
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
            const float rest_top = std::clamp(kStageRestTop * s, band_top,
                                              std::max(band_top, band_bottom - rest_stack_h));
            // Section 2 cap: band height - (buttons - 1) * 70 px; short-window fallback.
            const float fit_cap = band_height - float(n - 1) * kRailPitch * s;
            const bool short_window = fit_cap < kStageMinDrawerHeight * s;
            const float max_drawer_h =
                short_window ? std::max(kStageMinDrawerHeight * s, band_height) : fit_cap;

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
            for (std::size_t i = 0; i < n; ++i) {
                auto& it = items[i];
                it.tab = list[i];
                it.action = rail_is_action(it.tab);
                it.selected = !it.action && !mode_switching && rail_selected_ == int(it.tab);

                // Export (4) and FX (8) are two-column cards (835 body) unless viewport is narrow;
                // Scene, Library, Weather, Rig, Settings all use Kara's 378 px column.
                const bool wide_card =
                    it.tab == kRailTabExport || it.tab == kRailTabFx;
                it.content_width =
                    it.action ? 0.f
                    : wide_card
                        ? std::min(835.f, std::max(378.f, io.DisplaySize.x / s - 120.f))
                        : narrow_content_width;
                measure_drawer(it.tab, it.content_width, true);

                auto& open_sp = d.open_spring[it.tab];
                if (!open_sp.initialized)
                    open_sp.snap(0.f);
                open_sp.set(it.selected ? 1.f : 0.f);
                open_sp.step(io.DeltaTime, kRailOpenOmega, reduced_motion_);

                auto& hov_sp = d.hover_spring[it.tab];
                if (!hov_sp.initialized)
                    hov_sp.snap(0.f);
                hov_sp.step(io.DeltaTime, kRailHoverOmega, reduced_motion_);

                it.progress = std::clamp(open_sp.value, 0.f, 1.f);
                it.hover = std::clamp(hov_sp.value, 0.f, 1.f) * (1.f - it.progress);

                const float wanted_h =
                    it.action ? kRailClosedSize : (rail_body_height_[it.tab] + pad * 2.f);
                // A2: height uses a critically-damped Spring (omega 19.5), snapped only while closed.
                auto& h_sp = d.height_spring[it.tab];
                if (!h_sp.initialized || it.progress <= 0.f)
                    h_sp.snap(wanted_h);
                else {
                    h_sp.set(wanted_h);
                    h_sp.step(io.DeltaTime, kRailOpenOmega, reduced_motion_, true, 0.5f, 2.0f);
                }
                it.open_height =
                    it.action ? kRailClosedSize * s
                              : std::clamp(h_sp.value * s, kRailClosedSize * s, max_drawer_h);
                // A2: decide scroll from target height so the scrollbar never pops mid-motion.
                it.scroll = !it.action && (wanted_h * s > max_drawer_h + 0.5f);

                auto& gut_sp = d.gutter_spring[it.tab];
                if (!gut_sp.initialized)
                    gut_sp.snap(it.scroll ? 1.f : 0.f);
                gut_sp.set(it.scroll ? 1.f : 0.f);
                gut_sp.step(io.DeltaTime, kRailHoverOmega, reduced_motion_);

                const float base_body_w = pad + it.content_width;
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

            // Section 2 + Section 6 unified lift: derived directly from stack_h
            // (which is a pure function of open_spring), so slide-out, sibling
            // push-down and group lift move in exact lockstep with zero fight.
            const float group_top =
                (rest_top + stack_h > band_bottom)
                    ? std::max(band_top, band_bottom - stack_h)
                    : rest_top;

            float cy = group_top;
            for (std::size_t i = 0; i < n; ++i) {
                items[i].target_y = cy;
                cy += items[i].height + kRailGap * s;
            }

            bool edge_slots_moving =
                (d.drag.active && d.drag.mode == 1) || stage_drag_released;
            for (const auto& it : items) {
                auto& sp = d.slot_spring[it.tab];
                if (sp.initialized && !sp.settled(0.5f, 2.0f))
                    edge_slots_moving = true;
            }
            for (auto& it : items) {
                auto& sp = d.slot_spring[it.tab];
                if (d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                    d.drag.tab == it.tab) {
                    it.draw_y = d.drag.current_pos;
                    sp.snap(it.draw_y);
                } else if (edge_slots_moving) {
                    if (!sp.initialized)
                        sp.snap(it.target_y);
                    sp.set(it.target_y, true); // A8: keep velocity on make-room retarget
                    sp.step(io.DeltaTime, kRailSlotOmega, reduced_motion_, true, 0.5f, 2.0f);
                    it.draw_y = sp.value;
                } else {
                    sp.snap(it.target_y);
                    it.draw_y = it.target_y;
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

            auto draw_side_item = [&](const SideItem& it) {
                const unsigned tab = it.tab;
                const bool held = d.drag.active && d.drag.mode == 1 &&
                                  d.drag.current_group == edge && d.drag.tab == tab;
                const bool overflows =
                    short_window && !it.selected && it.progress < 0.05f &&
                    (it.target_y + kRailClosedSize * s > band_bottom + 1.f);
                auto& off_sp = d.off_edge_spring[tab];
                if (!off_sp.initialized)
                    off_sp.snap(overflows ? 1.f : 0.f);
                off_sp.set(overflows ? 1.f : 0.f);
                off_sp.step(io.DeltaTime, kRailOpenOmega, reduced_motion_);
                const float slide_frac = std::max(mode_slide, std::clamp(off_sp.value, 0.f, 1.f));
                const bool hidden = slide_frac > 0.99f && !it.selected;

                const float slide_px = std::round((it.width + 2.f * s) * slide_frac);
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

                if (slide_frac > 0.001f)
                    ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                                        ImGui::GetStyle().Alpha * (1.f - slide_frac));
                char window_id[32];
                std::snprintf(window_id, sizeof(window_id), "##rail-tab%u", tab);
                ImGui::SetNextWindowPos(ImVec2(pixel_x, pixel_y));
                ImGui::SetNextWindowSize(ImVec2(pixel_w, pixel_h));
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
                // No gray hover fill / no blue hover indicator (Kara's rule).
                dl->AddRectFilled(a, b, t::U32(t::border_soft), 31 * s, corners);
                if (edge == 0)
                    dl->AddRectFilled(ImVec2(a.x, a.y + s), ImVec2(b.x - s, b.y - s),
                                      t::U32(t::bg_surface), 30 * s, corners);
                else
                    dl->AddRectFilled(ImVec2(a.x + s, a.y + s), ImVec2(b.x, b.y - s),
                                      t::U32(t::bg_surface), 30 * s, corners);

                hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);

                const float closed_w = (kRailClosedSize + kRailHoverPeek * it.hover) * s;
                const float handle_w =
                    it.action ? closed_w
                              : closed_w + (handle_width * s - closed_w) * it.progress;
                const float handle_x = edge == 0 ? (b.x - handle_w) : a.x;

                if (!it.action) {
                    const float fade_target = std::clamp((it.progress - 0.55f) / 0.45f, 0.f, 1.f);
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
                            edge == 0 ? (a.x + it.body_width * s) : b.x;
                        ImGui::PushClipRect(ImVec2(clip_x0, a.y),
                                            ImVec2(clip_x1, std::max(a.y, b.y - pad * s)), true);
                        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                        ImGui::BeginDisabled(!it.selected || it.progress < .96f);
                        const float content_x =
                            edge == 0 ? (a.x + pad * s)
                                      : (b.x - (pad + it.content_width) * s -
                                         (it.scroll ? (scroll_gap * s + style.ScrollbarSize) : 0.f));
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

                // Identical 23x23 icon placement for all side buttons (incl. Camera).
                // A4: icon ink rides fast-in / slow-out Fade channel (not peek spring).
                const float icon_lit = std::max(it.progress, d.icon_hover[tab]);
                rail_icons::DrawRail(dl, rail_icon_for(tab, true),
                                     ImVec2(handle_x + handle_w * .5f, (a.y + b.y) * .5f), s,
                                     t::U32(t::Mix(t::text_muted, t::text_primary, icon_lit)));

                const ImRect hit(ImVec2(handle_x, a.y), ImVec2(handle_x + handle_w, b.y));
                check_drag_start(tab, 1, edge, it.draw_y, hit,
                                 !hidden && !it.selected && it.progress < 0.05f);
                ImGui::SetCursorScreenPos(hit.Min);
                const bool clicked =
                    !hidden &&
                    ImGui::InvisibleButton("##rail-button", hit.GetSize(), ImGuiButtonFlags_None);
                if (clicked && !d.drag.suppress_click && !stage_drag_released && !mode_switching) {
                    if (tab == kRailTabModeCamera) {
                        set_rail_mode(0, true);
                    } else {
                        rail_selected_ = it.selected ? -1 : int(tab);
                        if (rail_selected_ >= 0)
                            rail_paths_open_ = false;
                    }
                }
                if (!hidden) {
                    rail_tab_rects_[tab] = ImVec4(hit.Min.x, hit.Min.y, hit.Max.x, hit.Max.y);
                    rail_drawer_rects_[tab] = ImVec4(std::max(0.f, a.x), a.y,
                                                     std::min(io.DisplaySize.x, b.x), b.y);
                }
                if (!hidden && !d.drag.active && ImGui::IsItemHovered())
                    k::ShowTooltip(names[tab]);
                const bool is_hov = !hidden && !d.drag.active &&
                                    ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                                    ImGui::IsMouseHoveringRect(a, b);
                d.hover_spring[tab].set(is_hov ? 1.f : 0.f);
                d.icon_hover[tab] = k::Fade(d.icon_hover[tab], is_hov ? 1.f : 0.f, io.DeltaTime);
                ImGui::End();
                if (slide_frac > 0.001f)
                    ImGui::PopStyleVar();
            };

            for (const auto& it : items) {
                if (!(d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                      d.drag.tab == it.tab))
                    draw_side_item(it);
            }
            for (const auto& it : items) {
                if (d.drag.active && d.drag.mode == 1 && d.drag.current_group == edge &&
                    d.drag.tab == it.tab)
                    draw_side_item(it);
            }
        };

        draw_stage_edge(0, rail_stage_left_);
        draw_stage_edge(1, rail_stage_right_);
    }

    draw_kara_transport(state);
    if (state.stage && !state.playing && !studio_collab_open_)
        draw_collab_followers_banner(state);
    if (!studio_mode && studio_palette_open_)
        draw_studio_palette(state);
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
        34 + pill_width + (tick[0] ? 12 + std::ceil(k::TextWidth(tick)) : 0.f);
    ImGui::SetNextWindowPos(ImVec2(origin + 59 * s, io.DisplaySize.y - 42 * s));
    ImGui::SetNextWindowSize(ImVec2(status_width * s, 42 * s));
    ImGui::Begin("##rail-status", nullptr, flags);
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
        dot = state.busy ? t::status_busy : t::accent_hover;
    }
    const ImVec2 pa(a.x + 17 * s, a.y + 11 * s), pb(pa.x + pill_width * s, pa.y + 21 * s);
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
        ImGui::SetTooltip("%s\n%s\nF7 Console | F8 Editor | Escape closes drawers, flies, then opens Deadlock's menu",
                          state.shot_name[0] ? state.shot_name : "Untitled shot", state.message);
    }
    ImGui::End();
    // Clicking empty stage keeps Stage side drawers open while staging/posing;
    // Escape or the handle closes them. Replay top drawers close on empty click.
    if (!hovered_ui && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && ImGui::IsMouseClicked(0) &&
        !sandbox_interaction_active() && !sandbox_pointer_consumed_ &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !rail_left_drawer_open() &&
        !d.drag.active)
        close_rail_drawers();
    ImGui::PopStyleVar();
    style = previous;
    ImGui::PopFont();
    panel_scale = old_scale;
    panel_font = old_font;
    heading_font = old_heading;
    rail_drawing_ = false;
}
} // namespace dolly
