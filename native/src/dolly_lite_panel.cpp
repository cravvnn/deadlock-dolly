#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_lite.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dolly {
namespace {
void add_rotated_image(ImDrawList* dl, ImTextureID tex, ImVec2 center, ImVec2 half_size,
                       float degrees_cw, ImVec2 uv0, ImVec2 uv1, ImU32 tint) {
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float rad = degrees_cw * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    auto rot = [&](float x, float y) {
        return ImVec2(center.x + x * c - y * s, center.y + x * s + y * c);
    };
    const ImVec2 p0 = rot(-half_size.x, -half_size.y);
    const ImVec2 p1 = rot(half_size.x, -half_size.y);
    const ImVec2 p2 = rot(half_size.x, half_size.y);
    const ImVec2 p3 = rot(-half_size.x, half_size.y);
    dl->AddImageQuad(tex, p0, p1, p2, p3, uv0, ImVec2(uv1.x, uv0.y), uv1, ImVec2(uv0.x, uv1.y),
                     tint);
}
}

bool lite_mode_requested() noexcept {
    // Historical internal name: there is now one standard Dolly interface.
    // Keep the camera transport ABI and authored data compatible.
    return true;
}

bool OverlayPanel::shader_notice_visible(const EditorSnapshot&) const noexcept {
    EditorLiteReplayInfo info{};
    return editor_lite_replay_info(info) && (info.flags & kLiteFlagShaderLoading);
}

bool OverlayPanel::capture_replace_prompt_visible(const EditorSnapshot& state) const noexcept {
    if (state.stage || state.playing || state.busy || !state.enabled)
        return false;
    CaptureReplacePrompt prompt{};
    if (!editor_capture_replace_prompt(prompt) || !prompt.active)
        return false;
    EditorLiteReplayInfo info{};
    if (editor_lite_replay_info(info) && prompt.revision && info.revision &&
        info.revision != prompt.revision) {
        editor_clear_capture_replace_prompt();
        return false;
    }
    return true;
}

void OverlayPanel::draw_capture_replace_prompt(const EditorSnapshot& state) {
    capture_prompt_rect_ = ImVec4();
    if (!rail_font_)
        return;
    CaptureReplacePrompt prompt{};
    if (!editor_capture_replace_prompt(prompt) || !prompt.active)
        return;
    if (state.stage || state.playing || state.busy || !state.enabled) {
        editor_clear_capture_replace_prompt();
        return;
    }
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

    constexpr float kCardW = 420.0f;
    constexpr float kCardH = 122.0f;
    const float y_pos = (state.owner == EditorOwner::Panel)
                            ? std::max(24.0f * scale, display.y - (324.0f + kCardH) * scale)
                            : std::floor(display.y * 0.72f);
    const ImVec2 a(std::floor((display.x - kCardW * scale) * 0.5f), std::floor(y_pos));
    const ImVec2 b(a.x + std::floor(kCardW * scale + 0.5f),
                   a.y + std::floor(kCardH * scale + 0.5f));
    capture_prompt_rect_ = ImVec4(a.x, a.y, b.x, b.y);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(b.x - a.x, b.y - a.y));
    ImGui::Begin("##capture-replace-prompt", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
    auto* dl = ImGui::GetWindowDrawList();
    k::DropShadow(dl, ImRect(a, b), 8, ImVec4(0, 0, 0, .52f), 28, 10);
    dl->AddRectFilled(a, b, t::U32(t::bg_surface), 8.0f * scale);
    dl->AddRect(a, b, t::U32(t::border_default), 8.0f * scale, 0, std::max(1.0f, scale));

    char title[96];
    std::snprintf(title, sizeof(title), "Camera %02d already sits at tick %lld",
                  prompt.camera_index + 1, static_cast<long long>(prompt.tick));
    char subtitle[128];
    std::snprintf(subtitle, sizeof(subtitle),
                  "Replace Camera %02d with this view? (Enter / K confirms, Esc cancels)",
                  prompt.camera_index + 1);
    char btn_ok[48];
    std::snprintf(btn_ok, sizeof(btn_ok), "Replace Camera %02d", prompt.camera_index + 1);

    k::BeginRegion(a, kCardW);
    k::At(18, 16);
    k::Text(title, t::text_primary, k::Role::BodyMedium, 15);
    k::At(18, 39);
    k::Text(subtitle, t::text_muted, k::Role::Small, 12);

    const float btn_w = (kCardW - 36.0f - 10.0f) * 0.5f;
    k::At(18, 72);
    const bool ok_clicked = k::Button(btn_ok, btn_w, k::Btn::Primary, false, k::Align::Center);
    k::At(18.0f + btn_w + 10.0f, 72);
    const bool cancel_clicked = k::Button("Cancel", btn_w, k::Btn::Secondary, false, k::Align::Center);

    ImGui::End();
    ImGui::PopStyleVar();

    if (ok_clicked || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
        editor_confirm_capture_replace_prompt();
    } else if (cancel_clicked || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        editor_clear_capture_replace_prompt();
    }
}

void OverlayPanel::draw_shader_notice(bool stage) {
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

    // Exact 1:1 Kara Figma / Panorama spec: 420 x 112 px centered horizontally,
    // top edge at 16% of viewport height (173 px at 1080p).
    constexpr float kCardW = 420.0f;
    constexpr float kCardH = 112.0f;
    const ImVec2 a(std::floor((display.x - kCardW * scale) * 0.5f),
                   std::floor(display.y * 0.16f + 0.5f));
    const ImVec2 b(a.x + std::floor(kCardW * scale + 0.5f),
                   a.y + std::floor(kCardH * scale + 0.5f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(b.x - a.x, b.y - a.y));
    ImGui::Begin("##shader-loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    auto* dl = ImGui::GetWindowDrawList();
    k::DropShadow(dl, ImRect(a, b), 6, ImVec4(0, 0, 0, .45f), 24, 8);
    dl->PushClipRect(ImVec2(a.x - 2.0f, a.y - 2.0f), ImVec2(b.x + 2.0f, b.y + 2.0f), false);
    dl->AddRectFilled(a, b, t::U32(t::bg_surface), 6.0f * scale);

    // Faint hideout chalk watermark clipped cleanly inside the card bounds:
    // right-hand crop of chalk_doodle07 at 0.512 scale in a 124.5 x 215 frame
    // at (298.5, -90.3), tilted -5.75 deg, 4% opacity.
    if (shader_notice_chalk_) {
        const ImVec2 clip_a(a.x + scale, a.y + scale);
        const ImVec2 clip_b(b.x - scale, b.y - scale);
        dl->PushClipRect(clip_a, clip_b, true);
        const ImVec2 chalk_center(a.x + (298.5f + 124.5f * 0.5f) * scale,
                                  a.y + (-90.3f + 215.0f * 0.5f) * scale);
        const ImVec2 chalk_half(124.5f * 0.5f * scale, 215.0f * 0.5f * scale);
        constexpr float u0 = 268.2f / 393.1f;
        constexpr float u1 = (268.2f + 124.5f) / 393.1f;
        add_rotated_image(dl, shader_notice_chalk_, chalk_center, chalk_half, -5.75f,
                          ImVec2(u0, 0.0f), ImVec2(u1, 1.0f), IM_COL32(255, 255, 255, 10));
        dl->PopClipRect();
    }

    dl->AddRect(a, b, t::U32(t::border_default), 6.0f * scale, 0, scale);
    dl->PopClipRect();

    // Padding: 21 px (20 px inside 1 px stroke):
    // 16 px brand + 6 px gap + 26 px title row + 6 px gap + 16 px description = 112 px.
    k::BeginRegion(a, kCardW);
    k::At(21, 21);
    k::Text("Deadlock Dolly", t::text_muted, k::Role::BodyMedium, 16);

    // 6-step 4.8 s DollyFamiliarBoil (800 ms held per pose, zero tweening).
    struct BoilPose {
        float dx, dy, deg;
    };
    static constexpr BoilPose kBoil[6] = {
        {0.0f, 0.0f, 0.0f},
        {-0.5f, 0.5f, -0.3f},
        {0.5f, 0.0f, -0.4f},
        {-0.5f, -0.5f, -0.5f},
        {0.0f, -0.5f, 0.5f},
        {0.5f, 0.5f, 0.35f},
    };
    const double now = ImGui::GetTime();
    if (shader_notice_start_ < 0.0 || now < shader_notice_start_)
        shader_notice_start_ = now;
    const double elapsed = std::fmod(std::max(0.0, now - shader_notice_start_), 4.8);
    const unsigned step = std::min(5u, static_cast<unsigned>(elapsed / 0.8));
    const BoilPose& pose = kBoil[step];

    const ImVec2 icon_center(a.x + (21.0f + 13.0f + pose.dx) * scale,
                             a.y + (43.0f + 13.0f + pose.dy) * scale);
    const ImVec2 icon_half(13.0f * scale, 13.0f * scale);
    if (shader_notice_icon_) {
        add_rotated_image(dl, shader_notice_icon_, icon_center, icon_half, pose.deg,
                          ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32_WHITE);
    } else {
        // Clean subtle 26 x 26 fallback glyph when running headless without Deadlock VPKs.
        const float r = 10.0f * scale;
        dl->AddCircleFilled(icon_center, r, IM_COL32(255, 255, 255, 18), 24);
        dl->AddCircle(icon_center, r, t::U32(t::border_default), 24, scale);
        dl->AddCircleFilled(icon_center, 3.0f * scale, t::U32(t::text_muted), 12);
    }

    auto* title = rail_loading_title_ ? rail_loading_title_ : rail_heading_;
    const float size = title->FontSize / rail_font_dpi_ * scale;
    const float base =
        a.y + (43.0f + 26.0f * 0.5f) * scale +
        (title->Ascent + title->Descent) * size / title->FontSize * 0.5f;
    dl->AddText(title, size,
                ImVec2(a.x + (21.0f + 26.0f + 5.0f) * scale,
                       base - title->Ascent * size / title->FontSize),
                t::U32(t::text_primary), "Loading shaders");

    EditorLiteReplayInfo info{};
    const bool is_stage =
        stage || (editor_lite_replay_info(info) && (info.flags & kLiteFlagShaderStage));
    k::At(21, 75);
    k::Text(is_stage ? "Your stage will open automatically."
                     : "Your replay will open automatically.",
            t::text_muted, k::Role::Body, 16);
    k::EndRegion();
    ImGui::End();
    ImGui::PopStyleVar();
}

bool OverlayPanel::hero_take_notice_visible(const EditorSnapshot& state) const noexcept {
    return state.stage && state.hero_take_recording && state.owner != EditorOwner::Panel;
}

void OverlayPanel::draw_hero_take_notice(const EditorSnapshot& state) {
    (void)state;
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
    const float scale = rail_layout_scale(display, rail_display_dpi_);
    k::SetScale(scale);

    const double now = ImGui::GetTime();
    if (hero_take_notice_start_ < 0.0 || now < hero_take_notice_start_)
        hero_take_notice_start_ = now;
    const double elapsed = std::max(0.0, now - hero_take_notice_start_);

    char panel_key[32]{};
    action_key_label(EditorAction::Panel, panel_key, sizeof(panel_key));
    if (!panel_key[0])
        std::snprintf(panel_key, sizeof(panel_key), "F8");

    char time_buf[24]{};
    std::snprintf(time_buf, sizeof(time_buf), "%.1f s", elapsed);
    char hint_buf[64]{};
    std::snprintf(hint_buf, sizeof(hint_buf), "Press %s to stop & bake", panel_key);

    const char* title = "Recording live take";
    const float title_w = std::ceil(k::TextWidth(title, k::Role::BodyMedium));
    const float time_w = std::ceil(k::TextWidth(time_buf, k::Role::Small));
    const float hint_w = std::ceil(k::TextWidth(hint_buf, k::Role::Small));
    const float sep_w = 14.0f;
    const float dot_space = 16.0f;
    const float pad_x = 14.0f;
    const float pill_w = pad_x * 2.0f + dot_space + title_w + sep_w + time_w + sep_w + hint_w;
    constexpr float kPillH = 34.0f;

    const ImVec2 a(std::floor((display.x - pill_w * scale) * 0.5f),
                   std::floor(20.0f * scale + 0.5f));
    const ImVec2 b(a.x + std::floor(pill_w * scale + 0.5f),
                   a.y + std::floor(kPillH * scale + 0.5f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(b.x - a.x, b.y - a.y));
    ImGui::Begin("##hero-take-recording", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    auto* dl = ImGui::GetWindowDrawList();
    k::DropShadow(dl, ImRect(a, b), 6, ImVec4(0, 0, 0, 0.42f), 18, 6);
    dl->PushClipRect(ImVec2(a.x - 2.0f, a.y - 2.0f), ImVec2(b.x + 2.0f, b.y + 2.0f), false);
    dl->AddRectFilled(a, b, t::U32(t::bg_surface), 6.0f * scale);
    dl->AddRect(ImVec2(a.x + 0.5f, a.y + 0.5f), ImVec2(b.x - 0.5f, b.y - 0.5f),
                t::U32(t::border_default), 6.0f * scale, 0, 1.0f);
    dl->PopClipRect();

    const float cy = (a.y + b.y) * 0.5f;
    const float pulse = 0.65f + 0.35f * std::sin(float(elapsed * 5.0));
    const ImVec2 dot_c(a.x + (pad_x + 4.0f) * scale, cy);
    dl->AddCircleFilled(dot_c, 6.0f * scale,
                        t::U32(t::Rgb(0xE5534B, 0.22f * pulse)), 18);
    dl->AddCircleFilled(dot_c, 3.6f * scale, t::U32(t::Rgb(0xE5534B)), 16);

    float x = pad_x + dot_space;
    k::PaintText(dl, k::Role::BodyMedium, title,
                 ImVec2(a.x + x * scale, cy - 8.0f * scale), 15.0f, t::U32(t::text_primary));
    x += title_w;
    dl->AddCircleFilled(ImVec2(a.x + (x + sep_w * 0.5f) * scale, cy), 1.5f * scale,
                        t::U32(t::text_dim), 10);
    x += sep_w;
    k::PaintText(dl, k::Role::Small, time_buf,
                 ImVec2(a.x + x * scale, cy - 7.0f * scale), 14.0f, t::U32(t::text_hover));
    x += time_w;
    dl->AddCircleFilled(ImVec2(a.x + (x + sep_w * 0.5f) * scale, cy), 1.5f * scale,
                        t::U32(t::text_dim), 10);
    x += sep_w;
    k::PaintText(dl, k::Role::Small, hint_buf,
                 ImVec2(a.x + x * scale, cy - 7.0f * scale), 14.0f, t::U32(t::text_muted));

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
}
