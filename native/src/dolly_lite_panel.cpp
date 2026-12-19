#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_lite.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>

namespace dolly {
bool lite_mode_requested() noexcept {
    // Historical internal name: there is now one standard Dolly interface.
    // Keep the camera transport ABI and authored data compatible.
    return true;
}

bool OverlayPanel::shader_notice_visible(const EditorSnapshot& state) const noexcept {
    EditorLiteReplayInfo info{};
    return state.focused && editor_lite_replay_info(info) && (info.flags & 4);
}

void OverlayPanel::draw_shader_notice() {
    if (!rail_font_)
        return;
    namespace k = rail_kit;
    namespace t = rail_theme;
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    k::Scope scope(rail_design_->kit);
    k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_, rail_font_dpi_,
                rail_label_, rail_font_px_);
    const auto display = ImGui::GetIO().DisplaySize;
    const float scale = std::min(display.x / 1920.f, display.y / 1080.f);
    k::SetScale(scale);
    const ImVec2 a((display.x - 420 * scale) * .5f, display.y * .75f - 110 * scale);
    const ImVec2 b(a.x + 420 * scale, a.y + 110 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(420 * scale, 110 * scale));
    ImGui::Begin("##shader-loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    auto* dl = ImGui::GetWindowDrawList();
    k::DropShadow(dl, ImRect(a, b), 6, ImVec4(0, 0, 0, .45f), 24, 8);
    dl->AddRectFilled(a, b, t::U32(t::bg_surface), 6 * scale);
    dl->AddRect(a, b, t::U32(t::border_default), 6 * scale, 0, scale);
    dl->AddRectFilled(ImVec2(a.x + 188 * scale, a.y + 6 * scale),
                      ImVec2(a.x + 232 * scale, a.y + 8 * scale), t::U32(t::accent_default), scale);
    k::BeginRegion(a, 420);
    k::At(21, 21);
    k::Text("Deadlock Dolly", t::text_muted, k::Role::BodyMedium, 16);
    auto* title = rail_loading_title_ ? rail_loading_title_ : rail_heading_;
    const float size = title->FontSize / rail_font_dpi_ * scale;
    const float base =
        a.y + (43 + 26 * .5f) * scale + (title->Ascent + title->Descent) * size / title->FontSize * .5f;
    dl->AddText(title, size, ImVec2(a.x + 21 * scale, base - title->Ascent * size / title->FontSize),
                t::U32(t::text_primary), "Loading shaders");
    k::At(21, 75);
    k::Text("Your replay will open automatically.", t::text_muted, k::Role::Body, 16);
    k::EndRegion();
    ImGui::End();
    ImGui::PopStyleVar();
}

void OverlayPanel::cancel_position_graph() noexcept {
    clear_curve_preview();
    position_graph_dragging_ = position_value_editing_ = false;
    tangent_dragging_ = tangent_value_editing_ = false;
    position_graph_escape_ = true;
    curve_panning_ = false;
    curve_camera_ease_drag_ = {};
    if (curve_scrubbing_) {
        lite_shot_time_ = curve_scrub_origin_;
        curve_scrubbing_ = false;
        scene_sandbox_runtime::clear_anim_scrub();
    }
}
} // namespace dolly
