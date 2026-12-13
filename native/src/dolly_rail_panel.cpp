// Kara's top rail, bound to Dolly's existing editor actions and published state.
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

namespace dolly {
float rail_layout_scale(ImVec2 display) noexcept {
    return std::max(.25f, std::min(display.x / 1920.f, display.y / 1080.f));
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
    // Kara's top rail: six left pills (FX, tab 8, sits between Look and
    // Export) and the Campaths drawer on the right. Scene (6) and Rig (7) are
    // the dedicated left-edge slide-outs below. FX is a two-column card: the
    // Live FX filter on the left, Ambient particles and Stage FX on the right.
    constexpr float widths[]{444, 444, 897, 897, 897, 444, 897, 444, 897};
    constexpr const char* names[]{"Camera", "Follow", "Bone Picker", "Look", "Export",
                                  "Campaths", "Scene", "Rig", "FX"};
    constexpr unsigned order[]{0, 1, 2, 3, 8, 4, 5};
    static_assert(std::size(widths) == kRailTabs && std::size(names) == kRailTabs,
                  "every rail tab needs a width and a name");
    // FX shares Look's legacy page (its footer offers the ReShade menu).
    const auto legacy_page = [](unsigned tab) { return tab == 8 ? 3 : std::min(int(tab), 4); };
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
            // Exponential approach: 63 % in 60 ms, 95 % of the way by 180 ms.
            d.ui_fade_alpha +=
                (fade_target - d.ui_fade_alpha) * (1 - std::exp(-io.DeltaTime / .06f));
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
    // Top drawers stop 12 px above the bottom dock (computed after hotkeys and
    // studio_strip_reserve_ update so Whisper toggles and drags clamp on frame 0).
    const float dock_top = rail_bottom_dock_top(state, io.DisplaySize, s);
    float next_x = origin + 59 * s;
    for (unsigned tab : order) {
        if (studio_mode)
            break;
        if (rail_picker_mode_ && tab != 5) {
            rail_drawer_rects_[tab] = ImVec4();
            rail_tab_rects_[tab] = ImVec4();
            continue;
        }
        bool selected = tab == 5 ? rail_paths_open_ : rail_selected_ == int(tab);
        if (tab == 5 && !selected)
            d.clear = false;
        auto& open = d.open[tab];
        open.set(selected);
        open.step(io.DeltaTime, .32f, reduced_motion_);
        d.hover[tab].step(io.DeltaTime, .22f, reduced_motion_);
        const float progress = open.value();
        const float hover = d.hover[tab].value();
        const float width = (65 + (widths[tab] - 65) * progress) * s;
        const float x = tab == 5 ? origin + 1861 * s - width : next_x;
        next_x = x + width + 5 * s;
        const float closed_height = (65 + 25 * hover) * s;
        const float pad = tab == 0 || tab == 1 || tab == 5 ? 21.f : 31.f;
        // Measure once before opening, so the card does not reveal a stale height
        // and start a second resize as soon as its contents become visible.
        const float content_width = widths[tab] - 2 * pad + 1;
        if (!d.measured[tab]) {
            char measure_id[40];
            std::snprintf(measure_id, sizeof(measure_id), "##rail-measure%u", tab);
            ImGui::SetNextWindowPos(ImVec2(-40000, -40000));
            ImGui::SetNextWindowSize(ImVec2(widths[tab] * s, 4000 * s));
            ImGui::Begin(measure_id, nullptr,
                         flags | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::SetWindowFontScale(font_scale);
            const int previous_page = lite_page_;
            lite_page_ = legacy_page(tab);
            ImGui::BeginDisabled();
            k::BeginRegion(ImGui::GetWindowPos(), content_width);
            draw_kara_drawer(state, tab, true);
            rail_body_height_[tab] = d.used_height;
            ImGui::EndDisabled();
            lite_page_ = previous_page;
            ImGui::End();
            d.measured[tab] = true;
        }
        const float wanted_height = rail_body_height_[tab] + pad + (pad - 1) + 64;
        auto& tween = d.heights[tab];
        const auto height_at = [&] {
            const float time = float(std::clamp((ImGui::GetTime() - tween.started) / .32, 0., 1.));
            return tween.from +
                   (tween.to - tween.from) * (1 - (1 - time) * (1 - time) * (1 - time));
        };
        if (!tween.to)
            tween.from = tween.to = wanted_height;
        if (std::abs(wanted_height - tween.to) > .01f) {
            tween.from = progress > 0 ? height_at() : wanted_height;
            tween.to = wanted_height;
            tween.started = ImGui::GetTime();
        }
        const float target_height = (reduced_motion_ ? wanted_height : height_at()) * s;
        const float max_height =
            std::max(160 * s, std::min(io.DisplaySize.y - 210 * s, dock_top - 12 * s));
        const float height =
            closed_height + (std::min(target_height, max_height) - closed_height) * progress;
        char id[40];
        std::snprintf(id, sizeof(id), "##rail-tab%u", tab);
        // Round both edges, as in Kara's preview. Rounding position and width
        // separately lets Campaths' fixed right edge wobble by a pixel.
        const float pixel_x = std::round(x);
        ImGui::SetNextWindowPos(ImVec2(pixel_x, 0));
        ImGui::SetNextWindowSize(ImVec2(std::round(x + width) - pixel_x, std::round(height)));
        ImGui::Begin(id, nullptr, flags);
        ImGui::SetWindowFontScale(font_scale);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        const auto fill =
            t::Mix(t::Mix(t::bg_surface, t::button_hover, hover), t::bg_surface, progress);
        // The rail hangs from the top edge: only the bottom corners are rounded.
        dl->AddRectFilled(a, b, t::U32(t::border_soft), 31 * s, ImDrawFlags_RoundCornersBottom);
        dl->AddRectFilled(ImVec2(a.x + s, a.y), ImVec2(b.x - s, b.y - s), t::U32(fill), 30 * s,
                          ImDrawFlags_RoundCornersBottom);
        hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        // Kara's fade starts after 60% of opening TIME, not eased geometry.
        // Closing decays at the same rate; reversing keeps the current opacity.
        const float opening_time = 1 - std::cbrt(std::max(0.f, 1 - progress));
        const float fade_target = std::clamp((opening_time - .6f) / .4f, 0.f, 1.f);
        const float alpha = d.alpha[tab] =
            reduced_motion_ ? (selected ? 1.f : 0.f)
                            : std::max(fade_target, d.alpha[tab] - io.DeltaTime / (.32f * .4f));
        if (alpha > .001f) {
            lite_page_ = legacy_page(tab);
            const float card_x = tab == 5 ? origin + 1861 * s - widths[tab] * s : a.x;
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
            ImGui::PushClipRect(a, ImVec2(b.x, std::max(0.f, b.y - 64 * s)), true);
            // Keep transitioning controls inert without adding a second dim/fade.
            ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
            ImGui::BeginDisabled(!selected || progress < .98f);
            // A bounded scroller only appears when the viewport cannot hold an expanded drawer.
            ImGui::SetCursorScreenPos(ImVec2(card_x + pad * s, pad * s));
            const float body_height = std::max(1.f, height - (pad + 64) * s);
            const bool scroll = target_height > max_height;
            if (scroll) {
                // Put the scrollbar in the drawer's existing right inset. Shrinking
                // the design region cuts fixed-width rows, and placing text flush
                // against the child scissor can shave off the last glyph at a
                // fractional UI scale. Keep the full row width plus an 8px gutter.
                const float scroll_width = content_width * s + style.ScrollbarSize + 8 * s;
                ImGui::BeginChild("##drawer-scroll", ImVec2(scroll_width, body_height),
                                  ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
            }
            k::BeginRegion(ImGui::GetCursorScreenPos(), content_width);
            draw_kara_drawer(state, tab);
            if (std::abs(rail_body_height_[tab] - d.used_height) > .01f)
                rail_body_height_[tab] = d.used_height;
            if (scroll) {
                ImGui::SetCursorPosY(d.used_height * s);
                ImGui::Dummy(ImVec2(1, 1));
                ImGui::EndChild();
            }
            ImGui::EndDisabled();
            ImGui::PopStyleVar();
            ImGui::PopClipRect();
            ImGui::PopStyleVar();
        }
        const ImVec2 icon((a.x + b.x) * .5f, b.y - (32.5f - .5f * progress) * s);
        rail_icons::DrawRail(dl, rail_icons::Rail(tab), icon, s,
                             t::U32(t::Mix(t::text_muted, t::text_primary, progress)));
        const ImRect hit(ImVec2(a.x, selected ? b.y - 64 * s : a.y), b);
        ImGui::SetCursorScreenPos(hit.Min);
        if (ImGui::InvisibleButton("##rail-button", hit.GetSize(),
                                   selected ? ImGuiButtonFlags_None
                                            : ImGuiButtonFlags_PressedOnClick)) {
            if (tab == 5) {
                rail_paths_open_ = !rail_paths_open_;
                d.clear = d.remove = false;
                // Any top drawer and the left drawers are mutually exclusive.
                if (rail_paths_open_ && rail_left_drawer_open())
                    rail_selected_ = -1;
            } else {
                rail_selected_ = selected ? -1 : int(tab);
                if (tab < 5 || tab == 8) // the legacy pages stop at Export; Scene has none
                    lite_page_ = legacy_page(tab);
            }
        }
        rail_tab_rects_[tab] = ImVec4(hit.Min.x, hit.Min.y, hit.Max.x, hit.Max.y);
        rail_drawer_rects_[tab] = ImVec4(a.x, 0, b.x, b.y);
        if (ImGui::IsItemHovered())
            k::ShowTooltip(names[tab]);
        d.hover[tab].set(ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                         ImGui::IsMouseHoveringRect(a, b));
        ImGui::End();
    }
    // Left-edge pills / slide-outs, anchored flush at x = 0 so they never
    // compete with the top rail and the transport stays untouched: Weather /
    // Scene (tab 6) and, while the scene holds a character, Rig (tab 7) right
    // below it. The two closed pills are centred together as one pair.
    if (!studio_mode) {
        // Kara's 22 px drawer pad on the left, top and bottom; on the right the
        // 44 px handle strip is the only gutter, so the 20 px stacked icon sits
        // centred with 12 px either side and no doubled right padding.
        constexpr float pad = 22, content_width = 378, handle_width = 44;
        constexpr float base_body_width = pad + content_width;
        static_assert(base_body_width + handle_width == 444, "left drawer open width");
        // A scrolling page keeps its full 378 px rows and gains a scrollbar lane
        // instead: 8 px after the content, the scrollbar, then 12 px of air
        // before the handle strip, so the bar never touches the handle icon.
        constexpr float scroll_gap = 8, handle_gap = 12;
        const float scroll_lane = scroll_gap + style.ScrollbarSize / s + handle_gap;
        // Closed pills: Weather / Scene 104 px (its stacked icon), Rig 80 px,
        // 9 px apart. Alone, the Scene pill is centred at 45 % of the stage.
        constexpr float scene_pill = 104, rig_pill = 80, pill_gap = 9;
        // The Rig drawer's sticky header sits 12 px above its scrolling body;
        // the hairline between them shows once the body scrolls.
        constexpr float header_gap = 12;
        // An open drawer stops 22 px above the docked transport. Dragging the
        // transport up off its dock never shrinks the drawer, and the drawer
        // never drops under 360 px.
        const float max_height =
            std::max(360 * s, io.DisplaySize.y - 84 * s - (docked_transport_height(state) + 8 * s) -
                                  22 * s);
        rail_rig_header_rect_ = ImVec4();
        rail_rig_hairline_ = false;
        bool has_rig = false;
        const auto scene_ptr = editor_scene_sandbox_snapshot();
        if (scene_ptr) {
            const unsigned count =
                std::min<unsigned>(scene_ptr->count, unsigned(scene_sandbox::kMaxItems));
            for (unsigned index = 0; index < count && !has_rig; ++index)
                has_rig = scene_ptr->items[index].rig();
            // The last character went away: the Rig drawer has nothing to pose.
            if (!has_rig && rail_selected_ == 7)
                rail_selected_ = -1;
        }
        d.pair.set(has_rig);
        d.pair.step(io.DeltaTime, .32f, reduced_motion_);
        const float pair = d.pair.value();
        const float centre_y = std::clamp(io.DisplaySize.y * .45f, 84 * s + 52 * s,
                                          io.DisplaySize.y - 210 * s - 52 * s);
        const float shift = (rig_pill + pill_gap) * .5f * s * pair;
        const float centres[2] = {centre_y - shift,
                                  centre_y - shift +
                                      (scene_pill * .5f + pill_gap + rig_pill * .5f) * s};
        const float pills[2] = {scene_pill, rig_pill};
        for (unsigned side = 0; side < 2; ++side) {
            const unsigned tab = 6 + side;
            const bool selected = rail_selected_ == int(tab);
            auto& open = d.open[tab];
            open.set(selected);
            open.step(io.DeltaTime, .32f, reduced_motion_);
            d.hover[tab].step(io.DeltaTime, .22f, reduced_motion_);
            // While a top rail drawer, Campaths or the other left drawer owns
            // the stage the pill slides off the left edge and fades; it comes
            // back once they close. Rig also waits for a character.
            const bool other_left = rail_selected_ == int(side ? 6 : 7);
            d.recede[side].set(!selected &&
                               (rail_other_drawer_open() || other_left || (side && !has_rig)));
            d.recede[side].step(io.DeltaTime, .32f, reduced_motion_);
            const float recede = d.recede[side].value();
            const float progress = open.value();
            const float hover = d.hover[tab].value() * (1 - progress) * (1 - recede);
            if (!d.measured[tab]) {
                char measure_id[40];
                std::snprintf(measure_id, sizeof(measure_id), "##rail-measure%u", tab);
                ImGui::SetNextWindowPos(ImVec2(-40000, -40000));
                ImGui::SetNextWindowSize(ImVec2(base_body_width * s, 4000 * s));
                ImGui::Begin(measure_id, nullptr,
                             flags | ImGuiWindowFlags_NoInputs |
                                 ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoBringToFrontOnFocus);
                ImGui::SetWindowFontScale(font_scale);
                const int previous_page = lite_page_;
                lite_page_ = 4;
                ImGui::BeginDisabled();
                float header_block = 0;
                if (tab == 7) {
                    k::BeginRegion(ImGui::GetWindowPos(), content_width);
                    draw_rig_drawer(state, true, true);
                    rail_rig_header_height_ = k::EndRegion();
                    header_block = rail_rig_header_height_ + header_gap;
                }
                k::BeginRegion(ImVec2(ImGui::GetWindowPos().x,
                                      ImGui::GetWindowPos().y + header_block * s),
                               content_width);
                draw_kara_drawer(state, tab, true);
                rail_body_height_[tab] = tab != 7            ? d.used_height
                                         : d.used_height > 0 ? header_block + d.used_height
                                                             : rail_rig_header_height_;
                ImGui::EndDisabled();
                lite_page_ = previous_page;
                ImGui::End();
                d.measured[tab] = true;
            }
            // The handle lives on the right edge, not the bottom, so the open
            // height is the measured body plus the 22 px top and bottom pad.
            const float wanted_height = rail_body_height_[tab] + pad * 2;
            auto& tween = d.heights[tab];
            const auto height_at = [&] {
                const float time =
                    float(std::clamp((ImGui::GetTime() - tween.started) / .32, 0., 1.));
                return tween.from +
                       (tween.to - tween.from) * (1 - (1 - time) * (1 - time) * (1 - time));
            };
            if (!tween.to)
                tween.from = tween.to = wanted_height;
            if (std::abs(wanted_height - tween.to) > .01f) {
                tween.from = progress > 0 ? height_at() : wanted_height;
                tween.to = wanted_height;
                tween.started = ImGui::GetTime();
            }
            const float target_height = reduced_motion_ ? wanted_height : height_at();
            const float open_height = std::min(target_height * s, max_height);
            const bool scroll = target_height * s > max_height;
            d.gutter[side].set(scroll);
            d.gutter[side].step(io.DeltaTime, .22f, reduced_motion_);
            const float body_width = base_body_width + scroll_lane * d.gutter[side].value();
            const float open_width = body_width + handle_width;
            const float closed_height = pills[side] * s;
            const float pill_centre = centres[side];
            const float closed_top = pill_centre - closed_height * .5f;
            const float closed_width = (65 + 25 * hover) * s;
            const float top = closed_top + (84 * s - closed_top) * progress;
            const float height = closed_height + (open_height - closed_height) * progress;
            const float width = closed_width + (open_width * s - closed_width) * progress;
            // Receded: slid fully past x = 0 (plus its 1 px rim), faded and inert.
            const float slide = std::round((width + 2 * s) * recede);
            const bool hidden = recede > .999f && !selected;
            if (recede > .001f)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (1 - recede));
            char window_id[32];
            std::snprintf(window_id, sizeof(window_id), "##rail-tab%u", tab);
            ImGui::SetNextWindowPos(ImVec2(-slide, std::round(top)));
            ImGui::SetNextWindowSize(ImVec2(std::round(width), std::round(height)));
            ImGui::Begin(window_id, nullptr,
                         flags | (hidden ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
            ImGui::SetWindowFontScale(font_scale);
            auto* dl = ImGui::GetWindowDrawList();
            const ImVec2 a = ImGui::GetWindowPos();
            const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
            const auto fill =
                t::Mix(t::Mix(t::bg_surface, t::button_hover, hover), t::bg_surface, progress);
            // Flush on x = 0; only the right edge is rounded.
            dl->AddRectFilled(a, b, t::U32(t::border_soft), 31 * s, ImDrawFlags_RoundCornersRight);
            dl->AddRectFilled(ImVec2(a.x, a.y + s), ImVec2(b.x - s, b.y - s), t::U32(fill),
                              30 * s, ImDrawFlags_RoundCornersRight);
            // A receded pill has no on-screen rect (nothing to hit or overlap).
            rail_drawer_rects_[tab] =
                hidden ? ImVec4() : ImVec4(std::max(0.f, a.x), a.y, b.x, b.y);
            hovered_ui |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
            // Kara's fade starts after 60 % of opening TIME, not eased geometry.
            const float opening_time = 1 - std::cbrt(std::max(0.f, 1 - progress));
            const float fade_target = std::clamp((opening_time - .6f) / .4f, 0.f, 1.f);
            const float alpha = d.alpha[tab] =
                reduced_motion_ ? (selected ? 1.f : 0.f)
                                : std::max(fade_target, d.alpha[tab] - io.DeltaTime / (.32f * .4f));
            if (alpha > .001f) {
                lite_page_ = 4;
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
                // The body (and, on a scrolling page, its scrollbar lane) clips
                // before the handle strip.
                const float clip_width = body_width * s;
                ImGui::PushClipRect(a, ImVec2(a.x + clip_width, std::max(a.y, b.y - pad * s)),
                                    true);
                ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
                ImGui::BeginDisabled(!selected || progress < .98f);
                ImGui::SetCursorScreenPos(ImVec2(a.x + pad * s, a.y + pad * s));
                // Rig: the sticky header has its own region outside the scroll
                // child (rail_kit regions never nest), so it never scrolls.
                float header_block = 0;
                if (tab == 7) {
                    const ImVec2 at(a.x + pad * s, a.y + pad * s);
                    k::BeginRegion(at, content_width);
                    draw_rig_drawer(state, false, true);
                    rail_rig_header_height_ = k::EndRegion();
                    header_block = rail_rig_header_height_ + header_gap;
                    rail_rig_header_rect_ = ImVec4(at.x, at.y, at.x + content_width * s,
                                                   at.y + rail_rig_header_height_ * s);
                    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + header_block * s));
                }
                const float body_height = std::max(1.f, height - (2 * pad + header_block) * s);
                float scroll_y = 0;
                if (scroll) {
                    const float scroll_width =
                        (content_width + scroll_gap) * s + style.ScrollbarSize;
                    ImGui::BeginChild("##drawer-scroll", ImVec2(scroll_width, body_height),
                                      ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
                }
                k::BeginRegion(ImGui::GetCursorScreenPos(), content_width);
                draw_kara_drawer(state, tab);
                const float used = tab != 7       ? d.used_height
                                   : d.used_height > 0 ? header_block + d.used_height
                                                       : rail_rig_header_height_;
                if (std::abs(rail_body_height_[tab] - used) > .01f)
                    rail_body_height_[tab] = used;
                if (scroll) {
                    ImGui::SetCursorPosY(d.used_height * s);
                    ImGui::Dummy(ImVec2(1, 1));
                    scroll_y = ImGui::GetScrollY();
                    ImGui::EndChild();
                }
                if (tab == 7) {
                    rail_rig_scroll_y_ = scroll_y;
                    rail_rig_hairline_ = scroll && scroll_y > 0;
                    if (rail_rig_hairline_) {
                        const float y = std::round(rail_rig_header_rect_.w +
                                                   header_gap * .5f * s);
                        dl->AddRectFilled(ImVec2(a.x + s, y), ImVec2(a.x + clip_width, y + s),
                                          t::U32(t::border_soft));
                    }
                }
                ImGui::EndDisabled();
                ImGui::PopStyleVar();
                ImGui::PopClipRect();
                ImGui::PopStyleVar();
            }
            // The right handle strip hosts the toggle; closed, the whole pill does.
            const float handle_w = closed_width + (handle_width * s - closed_width) * progress;
            const float handle_x = b.x - handle_w;
            rail_icons::DrawRail(dl, side ? rail_icons::Rail::Rig : rail_icons::Rail::Scene,
                                 ImVec2(handle_x + handle_w * .5f,
                                        pill_centre + (top + height * .5f - pill_centre) * progress),
                                 s, t::U32(t::Mix(t::text_muted, t::text_primary, progress)));
            ImGui::SetCursorScreenPos(ImVec2(handle_x, a.y));
            if (!hidden &&
                ImGui::InvisibleButton("##rail-button", ImVec2(handle_w, b.y - a.y))) {
                rail_selected_ = selected ? -1 : int(tab);
                // Opening a left drawer closes every top drawer, Campaths
                // included, and the other left drawer.
                if (rail_selected_ == int(tab))
                    rail_paths_open_ = false;
            }
            rail_tab_rects_[tab] =
                hidden ? ImVec4() : ImVec4(handle_x, a.y, handle_x + handle_w, b.y);
            if (!hidden && ImGui::IsItemHovered())
                k::ShowTooltip(names[tab]);
            d.hover[tab].set(!hidden && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                             ImGui::IsMouseHoveringRect(a, b));
            ImGui::End();
            if (recede > .001f)
                ImGui::PopStyleVar();
        }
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
    // History == state.camera_count also holds for a fresh shot with no cameras
    // (0 == 0), so Undo/Redo stays live for sandbox object edits while Objects
    // and lights is the active page.
    if (state.ready && state.paused && !state.busy && !state.playing && !state.attach_preview &&
        !state.bone_picker && !editor_recording_locks_cameras(editor_recording_status().state) &&
        !io.WantTextInput && !ImGui::IsAnyItemActive() && !sandbox_interaction_active() &&
        editor_camera_list(history) && history.total == state.camera_count) {
        CameraPose p{};
        p[0] = history.revision;
        if ((history.flags & 1u) &&
            ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteAlways)) {
            // A held post-release pose would fight the restored publication.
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
    // Ctrl+S saves the shot and its scene (one .json), like File > Save on the
    // desktop and the Scene drawer's Save. One press, one save: a held key
    // never repeats, and it never fires while typing or over a popup.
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
    // A Stage session has no replay tick; its pill stands alone.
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
    if (state.replay_lift_state != kEditorLiftIdle)
        draw_replay_lift_modal(state);
    draw_stage_bone_picker_popover(state);
    // Clicking empty stage keeps a left drawer (Scene or Rig) open so its pages
    // stay put while staging, tuning and posing; Escape or its handle closes it.
    if (!hovered_ui && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && ImGui::IsMouseClicked(0) &&
        !sandbox_interaction_active() && !sandbox_pointer_consumed_ &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !rail_left_drawer_open())
        close_rail_drawers();
    ImGui::PopStyleVar();
    style = previous;
    ImGui::PopFont();
    panel_scale = old_scale;
    panel_font = old_font;
    heading_font = old_heading;
    rail_drawing_ = false;
}
}
