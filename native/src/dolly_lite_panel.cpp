#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_lite.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>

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
