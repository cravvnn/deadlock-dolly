// ImGui layout and actions, independent of DX11 hooks and resource ownership.
#include "dolly_overlay_panel.hpp"
#include "dolly_stage.hpp"
#include "dolly_overlay_assets.hpp"
#include <cstdlib>
#include "imgui_internal.h"
#include "dolly_lite.hpp"
#include "dolly_attach.hpp"
#include "dolly_ui_tokens_generated.hpp"
#include "dolly_rail_tokens_generated.hpp"
#include "dolly_rail_theme.hpp"
#include "dolly_visualization_runtime.hpp"
#include "dolly_video.hpp"
#include "dolly_reshade.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_anim_timeline.hpp"
#include "dolly_blocking_overlay.hpp"
#include "dolly_cinema.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dolly {
static ImVec4 panel_color(unsigned rgb, float alpha = 1.0f) {
    return ImVec4(float((rgb >> 16) & 255) / 255.f, float((rgb >> 8) & 255) / 255.f,
                  float(rgb & 255) / 255.f, alpha);
}
ImVec4 OverlayPanel::panel_color(unsigned rgb, float alpha) const {
    if (rail_drawing_) rgb = ui::rail_color(rgb);
    return ImVec4(float((rgb >> 16) & 255) / 255.0f, float((rgb >> 8) & 255) / 255.0f,
                  float(rgb & 255) / 255.0f, alpha);
}
void OverlayPanel::style_panel() {
    lite_mode_ = lite_mode_requested();
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    // Dolly palette, shared with the desktop Tk UI. The values live in
    // dolly/ui_theme.py and reach here through dolly_ui_tokens_generated.hpp
    // (regenerate with tools/generate_ui_tokens.py; use --check to verify).
    namespace ui = dolly::ui;
    style.WindowPadding = ImVec2(16, 14);
    style.FramePadding = ImVec2(10, 5);
    style.ItemSpacing = ImVec2(8, 6);
    style.ItemInnerSpacing = ImVec2(8, 6);
    style.WindowRounding = 6;
    style.ChildRounding = 4;
    style.FrameRounding = 4;
    style.PopupRounding = 4;
    style.GrabRounding = 4;
    style.ScrollbarRounding = 6;
    style.WindowBorderSize = 1;
    style.ChildBorderSize = 1;
    style.FrameBorderSize = 1;
    style.ScrollbarSize = 10;
    style.GrabMinSize = 14;
    style.DisabledAlpha = .45f;
    // Native-feeling tabs: soft corners and a slim accent overline on the active
    // tab, no heavy tab-bar border.
    style.TabRounding = 4;
    style.TabBarBorderSize = 0;
    style.TabBarOverlineSize = 2;
    // Opaque matte surfaces keep the same contrast over every replay scene.
    style.Colors[ImGuiCol_WindowBg] = panel_color(ui::BG);
    style.Colors[ImGuiCol_ChildBg] = panel_color(ui::PANEL);
    style.Colors[ImGuiCol_PopupBg] = panel_color(ui::PANEL);
    style.Colors[ImGuiCol_Border] = panel_color(ui::EDGE);
    style.Colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_Text] = panel_color(ui::TEXT);
    style.Colors[ImGuiCol_TextDisabled] = panel_color(ui::MUTED);
    style.Colors[ImGuiCol_Button] = panel_color(ui::BUTTON);
    style.Colors[ImGuiCol_ButtonHovered] = panel_color(ui::BUTTON_HOVER);
    style.Colors[ImGuiCol_ButtonActive] = panel_color(ui::BUTTON_ACTIVE);
    // Recessed field surface so checkboxes, dropdowns and inputs read as
    // interactive controls against the panel background.
    style.Colors[ImGuiCol_FrameBg] = panel_color(ui::FIELD);
    style.Colors[ImGuiCol_FrameBgHovered] = panel_color(ui::PANEL_ALT);
    style.Colors[ImGuiCol_FrameBgActive] = panel_color(ui::BUTTON);
    style.Colors[ImGuiCol_SliderGrab] = panel_color(ui::ACCENT);
    style.Colors[ImGuiCol_SliderGrabActive] = panel_color(ui::ACCENT_HOVER);
    style.Colors[ImGuiCol_CheckMark] = panel_color(ui::ACCENT);
    style.Colors[ImGuiCol_Header] = panel_color(ui::SELECTED);
    style.Colors[ImGuiCol_HeaderHovered] = style.Colors[ImGuiCol_ButtonHovered];
    style.Colors[ImGuiCol_HeaderActive] = style.Colors[ImGuiCol_ButtonActive];
    style.Colors[ImGuiCol_Separator] = panel_color(ui::EDGE);
    style.Colors[ImGuiCol_ScrollbarBg] = panel_color(ui::BG, 0);
    style.Colors[ImGuiCol_ScrollbarGrab] = panel_color(ui::EDGE);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = panel_color(ui::SCROLL_HOVER);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = panel_color(ui::ACCENT);
    style.Colors[ImGuiCol_ResizeGrip] = panel_color(ui::ACCENT, .15f);
    style.Colors[ImGuiCol_ResizeGripHovered] = panel_color(ui::ACCENT, .45f);
    style.Colors[ImGuiCol_ResizeGripActive] = panel_color(ui::ACCENT, .75f);
    style.Colors[ImGuiCol_NavCursor] = panel_color(ui::ACCENT);
    style.Colors[ImGuiCol_TextSelectedBg] = panel_color(ui::SELECTED);
    style.Colors[ImGuiCol_PlotHistogram] = panel_color(ui::ACCENT);
    style.Colors[ImGuiCol_Tab] = panel_color(ui::PANEL);
    style.Colors[ImGuiCol_TabHovered] = panel_color(ui::BUTTON);
    style.Colors[ImGuiCol_TabSelected] = panel_color(ui::SELECTED);
    style.Colors[ImGuiCol_TabSelectedOverline] = panel_color(ui::ACCENT);
    style.Colors[ImGuiCol_TabDimmed] = panel_color(ui::TAB_DIM);
    style.Colors[ImGuiCol_TabDimmedSelected] = panel_color(ui::TAB_DIM_SELECTED);
    style.Colors[ImGuiCol_TabDimmedSelectedOverline] = panel_color(ui::TAB_DIM_OVERLINE);
}
static ImFont* installed_font(const char* filename, float size) {
    char windows[MAX_PATH]{}, path[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryA(windows, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return nullptr;
    const int written = std::snprintf(path, sizeof(path), "%s\\Fonts\\%s", windows, filename);
    if (written < 0 || written >= int(sizeof(path)))
        return nullptr;
    const DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return nullptr;
    ImFontConfig config;
    config.OversampleH = 2;
    config.OversampleV = 2;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path, size, &config);
}
void OverlayPanel::load_panel_fonts(float scale) {
    rail_font_dpi_=scale;
    panel_scale = scale;
    // Read the fonts already installed with Windows; no system fonts are
    // distributed with Dolly. Keep a working fallback on minimal Windows images.
    panel_font = installed_font("segoeui.ttf", 16.0f * scale);
    if (!panel_font)
        panel_font = installed_font("arial.ttf", 16.0f * scale);
    if (!panel_font) {
        ImFontConfig config;
        config.SizePixels = 16.0f * scale;
        panel_font = ImGui::GetIO().Fonts->AddFontDefault(&config);
    }
    heading_font = installed_font("seguisb.ttf", 16.0f * scale);
    if (!heading_font)
        heading_font = panel_font;
    title_font = installed_font("seguisb.ttf", 22.0f * scale);
    if (!title_font)
        title_font = heading_font;
    const float inv = scale > 0.0f ? (1.0f / scale) : 1.0f;
    float px[6]{};
    rail_font_ = load_rail_font(12.0f * scale, false, &px[0]);
    rail_medium_ = load_rail_medium(12.0f * scale, &px[1]);
    rail_small_ = load_rail_font(11.0f * scale, false, &px[2]);
    rail_chip_ = load_rail_medium(11.0f * scale, &px[3]);
    rail_heading_ = load_rail_title(18.0f * scale, &px[4]);
    rail_label_ = load_rail_title(12.0f * scale, &px[5]);
    for (int i = 0; i < 6; ++i)
        rail_font_px_[i] = px[i] * inv;
    rail_loading_title_ = load_rail_title(21.0f * scale);
    ImGui::GetIO().FontDefault = panel_font;
}

// Stock key-cap glyph: a light cap with a dark label for the bound action,
// rendered from the live editor binding. key_cap_width() lets a caller reserve
// room so the chip never spills past the panel edge; key_cap() draws it.
bool key_cap_label(std::uint16_t vk, std::uint32_t modifiers, char* out,
                   std::size_t capacity) noexcept {
    if (!vk || capacity == 0)
        return false;
    std::size_t n = 0;
    auto append = [&](const char* s) {
        while (*s && n < capacity - 1)
            out[n++] = *s++;
    };
    if (modifiers & 1)
        append("CTRL+");
    if (modifiers & 2)
        append("ALT+");
    if (modifiers & 4)
        append("SHIFT+");
    // Function keys and single characters read cleanly; named keys use short forms.
    if (vk >= 0x70 && vk <= 0x87) {
        char fn[4]{};
        std::snprintf(fn, sizeof(fn), "F%u", unsigned(vk - 0x6f));
        append(fn);
    } else if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        char ch[2] = {char(vk), 0};
        append(ch);
    } else if (vk == 0x20) {
        append("SPACE");
    } else if (vk == 0x08) {
        append("BACKSPACE");
    } else if (vk == 0x21) {
        append("PGUP");
    } else if (vk == 0x22) {
        append("PGDN");
    } else if (vk == 0xBC) {
        append(",");
    } else if (vk == 0xBE) {
        append(".");
    } else {
        return false; // Unnamed key: skip the chip rather than guess.
    }
    out[n] = 0;
    return n != 0;
}
void anim_capture_hint(CaptureHint kind, const char* camera, std::uint16_t vk,
                       std::uint32_t modifiers, char* out, std::size_t capacity) noexcept {
    if (!out || capacity == 0)
        return;
    char key[32]{};
    const bool bound = key_cap_label(vk, modifiers, key, sizeof(key));
    const char* name = camera && *camera ? camera : "this camera";
    switch (kind) {
    case CaptureHint::EmptyLane:
        if (bound)
            std::snprintf(out, capacity, "Press %s to capture %s's first angle", key, name);
        else
            std::snprintf(out, capacity, "Right-click to capture %s's first angle", name);
        break;
    case CaptureHint::LockEmpty:
        if (bound)
            std::snprintf(out, capacity, "Capture a camera (%s) first.", key);
        else
            std::snprintf(out, capacity,
                          "Capture a camera first (right-click the Camera lane).");
        break;
    case CaptureHint::CameraPill:
        std::snprintf(out, capacity,
                      "Cameras: choose the camera %s captures into and the gold diamonds "
                      "edit, add a new camera or delete one.",
                      bound ? key : "a capture");
        break;
    }
}
void OverlayPanel::roster_label(const EditorRosterEntry& entry, char* out, std::size_t capacity) {
    const char* hero = attach_hero_name(entry.model_path);
    if (hero) {
        std::snprintf(out, capacity, "%s (%u)", hero, entry.entity_index);
        return;
    }
    const char* stem = entry.model_path;
    for (const char* p = entry.model_path; *p; ++p)
        if (*p == '/' || *p == '\\')
            stem = p + 1;
    char readable[64]{};
    std::size_t length = 0;
    while (stem[length] && stem[length] != '.' && length < sizeof(readable) - 1) {
        readable[length] = stem[length] == '_' ? ' ' : stem[length];
        ++length;
    }
    readable[length] = 0;
    std::snprintf(out, capacity, "%s (%u)", readable[0] ? readable : "Unknown", entry.entity_index);
}
bool OverlayPanel::local_camera_preview_clean() const noexcept {
    return editor_anim_camera_lock() ? !anim_.camera_preview_guides : !anim_.free_guides;
}
bool OverlayPanel::camera_preview_clean() const noexcept {
    if (const auto collab = editor_collab_snapshot(); collab && collab->following()) {
        if (const CollabPeer* followed = collab->find(collab->follow_peer_id))
            if (followed->clean_view())
                return true;
    }
    return local_camera_preview_clean();
}
bool OverlayPanel::guides_visible(const EditorSnapshot& state,bool) noexcept {
    return show_path_guides && !camera_preview_clean() && state.enabled && state.ready && state.paused &&
           state.manual_active && !state.playing && !state.busy && state.view_width > 0 &&
           state.view_height > 0 && !state.attach_preview && !state.bone_picker && !state.object_picker &&
           !editor_recording_locks_cameras(editor_recording_status().state) &&
           (state.owner == EditorOwner::Flight || state.owner == EditorOwner::Panel || state.owner==EditorOwner::Unfocused);
}
bool OverlayPanel::preview_guides_visible(const EditorSnapshot& state,const VisualizationPreview& preview) noexcept {
    return preview.path && guides_visible(state,preview.source==1) && !state.attach_preview &&
        !state.bone_picker && !state.object_picker &&
        !editor_recording_locks_cameras(editor_recording_status().state) &&
        (preview.source==1 || (preview.source==2 && state.focused && state.owner==EditorOwner::Panel));
}
bool OverlayPanel::framing_grid_visible(const EditorSnapshot& state) noexcept {
    // Same paused-editing policy as the path guides, but independent of the
    // path-guides checkbox and available with the panel open or closed.
    return editor_framing_grid_enabled() && !camera_preview_clean() &&
           !editor_recording_locks_cameras(editor_recording_status().state) && state.enabled &&
           state.focused && state.ready && state.paused && state.manual_active &&
           !state.playing && !state.busy && state.view_width > 0 && state.view_height > 0 &&
           (state.owner == EditorOwner::Flight || state.owner == EditorOwner::Panel);
}
void OverlayPanel::draw_framing_grid(const EditorSnapshot& state) {
    if (!framing_grid_visible(state))
        return;
    const auto size = ImGui::GetIO().DisplaySize;
    const auto guide = cinema::decode_framing_flags(editor_framing_grid_flags());
    // After Effects-style guides: thin light lines at the panel's guide
    // opacity. Legacy flags 1 are rule of thirds plus a centre cross.
    const unsigned grid_color = 0xffffff;
    const ImU32 color = ImGui::GetColorU32(panel_color(grid_color, .35f));
    const float width = panel_scale;
    auto* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(ImVec2(0, 0), size, true);
    // Aspect matte: the centred active frame, black bars outside it at the
    // chosen opacity and a crisp 1 px border around it.
    const auto frame = cinema::matte_rect(size.x, size.y, guide.aspect);
    const ImVec2 a(std::round(frame.x0), std::round(frame.y0));
    const ImVec2 b(std::round(frame.x1), std::round(frame.y1));
    if (guide.aspect != 0) {
        const ImU32 matte =
            ImGui::GetColorU32(ImVec4(0, 0, 0, float(std::min(guide.opacity, 100u)) / 100.0f));
        if (a.y > 0)
            draw->AddRectFilled(ImVec2(0, 0), ImVec2(size.x, a.y), matte);
        if (b.y < size.y)
            draw->AddRectFilled(ImVec2(0, b.y), ImVec2(size.x, size.y), matte);
        if (a.x > 0)
            draw->AddRectFilled(ImVec2(0, a.y), ImVec2(a.x, b.y), matte);
        if (b.x < size.x)
            draw->AddRectFilled(ImVec2(b.x, a.y), ImVec2(size.x, b.y), matte);
        draw->AddRect(ImVec2(a.x + .5f, a.y + .5f), ImVec2(b.x - .5f, b.y - .5f),
                      ImGui::GetColorU32(ImVec4(1, 1, 1, .25f)), 0, 0, 1.0f);
    }
    const float w = b.x - a.x, h = b.y - a.y;
    if (guide.guides & cinema::kGuideThirds) {
        for (const float fraction : {1.0f / 3.0f, 2.0f / 3.0f}) {
            draw->AddLine(ImVec2(a.x + w * fraction, a.y), ImVec2(a.x + w * fraction, b.y), color,
                          width);
            draw->AddLine(ImVec2(a.x, a.y + h * fraction), ImVec2(b.x, a.y + h * fraction), color,
                          width);
        }
    }
    if (guide.guides & cinema::kGuideCross) {
        const float arm = 12 * panel_scale;
        const ImVec2 center(a.x + w * .5f, a.y + h * .5f);
        draw->AddLine(ImVec2(center.x - arm, center.y), ImVec2(center.x + arm, center.y), color,
                      width);
        draw->AddLine(ImVec2(center.x, center.y - arm), ImVec2(center.x, center.y + arm), color,
                      width);
    }
    if (guide.guides & cinema::kGuideSafe) {
        // Action safe (90 %) and the slightly dimmer title safe (80 %), each
        // with a tiny corner mark when the frame has room for it.
        const struct {
            float inset;
            float alpha;
            const char* mark;
        } safe[]{{.05f, .35f, "90%"}, {.10f, .22f, "80%"}};
        for (const auto& area : safe) {
            const ImVec2 p0(a.x + w * area.inset, a.y + h * area.inset);
            const ImVec2 p1(b.x - w * area.inset, b.y - h * area.inset);
            const ImU32 line = ImGui::GetColorU32(panel_color(grid_color, area.alpha));
            draw->AddRect(p0, p1, line, 0, 0, width);
            const auto text = ImGui::CalcTextSize(area.mark);
            if (p1.x - p0.x > 8 * text.x && p1.y - p0.y > 6 * text.y)
                draw->AddText(ImVec2(p1.x - text.x - 4 * panel_scale, p0.y + 2 * panel_scale),
                              line, area.mark);
        }
    }
    // B-07: Non-recorded social 9:16 UI safe-zone danger masks (TikTok / Reels / Shorts).
    if (guide.aspect == cinema::kAspectVertical && guide.social_safe >= 1 && guide.social_safe < cinema::kSocialPresetCount &&
        w > 24.0f && h > 24.0f) {
        struct SocialSpec {
            const char* name;
            float top_frac;
            float bottom_frac;
            float right_frac;
            float right_top_frac;
        };
        static constexpr SocialSpec kSocial[cinema::kSocialPresetCount]{
            {"Off", 0.0f, 0.0f, 0.0f, 0.0f},
            {"TikTok safe", 0.13f, 0.22f, 0.15f, 0.45f},
            {"Reels safe", 0.14f, 0.20f, 0.14f, 0.50f},
            {"Shorts safe", 0.12f, 0.21f, 0.15f, 0.48f},
        };
        const auto& spec = kSocial[guide.social_safe];
        const float top_y = a.y + h * spec.top_frac;
        const float bot_y = b.y - h * spec.bottom_frac;
        const float right_x = b.x - w * spec.right_frac;
        const float right_y = a.y + h * spec.right_top_frac;
        const ImU32 danger_fill = ImGui::GetColorU32(ImVec4(0.92f, 0.30f, 0.32f, 0.16f));
        const ImU32 danger_edge = ImGui::GetColorU32(ImVec4(0.96f, 0.46f, 0.46f, 0.52f));
        const ImU32 tag_col = ImGui::GetColorU32(ImVec4(1.0f, 0.86f, 0.86f, 0.82f));
        // Top header bar, bottom caption/audio bar, and right-side action icon column.
        draw->AddRectFilled(ImVec2(a.x, a.y), ImVec2(b.x, top_y), danger_fill);
        draw->AddRectFilled(ImVec2(a.x, bot_y), ImVec2(b.x, b.y), danger_fill);
        draw->AddRectFilled(ImVec2(right_x, right_y), ImVec2(b.x, bot_y), danger_fill);
        draw->AddLine(ImVec2(a.x, top_y), ImVec2(b.x, top_y), danger_edge, width);
        draw->AddLine(ImVec2(a.x, bot_y), ImVec2(b.x, bot_y), danger_edge, width);
        draw->AddLine(ImVec2(right_x, right_y), ImVec2(right_x, bot_y), danger_edge, width);
        draw->AddLine(ImVec2(right_x, right_y), ImVec2(b.x, right_y), danger_edge, width);
        const auto tag_size = ImGui::CalcTextSize(spec.name);
        if (w > tag_size.x + 12.0f * panel_scale) {
            draw->AddText(ImVec2(a.x + 6.0f * panel_scale, top_y - tag_size.y - 4.0f * panel_scale),
                          tag_col, spec.name);
        }
    }
    draw->PopClipRect();
}
void OverlayPanel::draw_path_guides(const EditorSnapshot& state,
                                    const std::shared_ptr<const VisualizationPath>& path,bool desktop_preview) {
    if (!path || !path->enabled() || !guides_visible(state,desktop_preview))
        return;
    const auto size = ImGui::GetIO().DisplaySize;
    VisualizationView view{state.pose, state.horizontal_fov, double(size.x), double(size.y), 1};
    if (!project_visualization(*path, view, guide_geometry))
        return;
    auto* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(ImVec2(0, 0), size, true);
    for (std::size_t i = 0; i < guide_geometry.line_count; ++i) {
        const auto& line = guide_geometry.lines[i];
        const bool selected = line.kind == VisualizationKind::SelectedCamera;
        const auto color = selected                               ? IM_COL32(255, 205, 115, 245)
                           : line.kind == VisualizationKind::Path ? IM_COL32(100, 214, 195, 205)
                                                                  : IM_COL32(153, 185, 226, 220);
        const ImVec2 a(line.a.x, line.a.y), b(line.b.x, line.b.y);
        const float width = (selected ? 2.0f : 1.3f) * panel_scale;
        draw->AddLine(a, b, IM_COL32(8, 12, 17, 170), width + 2 * panel_scale);
        draw->AddLine(a, b, color, width);
    }
    const auto w2cam = editor_wave2_camera();
    const bool spline_drag_allowed =
        !desktop_preview && (!w2cam || w2cam->spline_drag()) && state.enabled && state.ready &&
        !state.playing && !editor_recording_locks_cameras(editor_recording_status().state);
    const auto& io = ImGui::GetIO();
    const bool mouse_free =
        !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
    int hovered_node = -1;
    if (spline_drag_allowed) {
        const float hit_r = 12.0f * panel_scale;
        float best_d2 = hit_r * hit_r;
        for (std::size_t i = 0; i < guide_geometry.label_count; ++i) {
            const auto& label = guide_geometry.labels[i];
            const float dx = io.MousePos.x - label.point.x;
            const float dy = io.MousePos.y - label.point.y;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= best_d2) {
                best_d2 = d2;
                hovered_node = int(label.camera_index);
            }
        }
    }
    const auto& path_cams = path->cameras();
    auto find_cam_pose = [&](int cam_idx, CameraPose& out_pose) -> bool {
        if (cam_idx < 0)
            return false;
        for (const auto& c : path_cams) {
            if (int(c.index) == cam_idx) {
                out_pose = c.pose;
                return true;
            }
        }
        return false;
    };
    if (spline_drag_allowed && !path_cams.empty()) {
        CameraPose start_pose{};
        if (!spline_drag_active_ && mouse_free && hovered_node >= 0 &&
            ImGui::IsMouseClicked(0) && find_cam_pose(hovered_node, start_pose)) {
            spline_drag_node_ = hovered_node;
            spline_drag_active_ = true;
            spline_drag_rotate_ = io.KeyShift;
            spline_drag_start_mouse_ = io.MousePos;
            spline_drag_start_pose_ = start_pose;
            spline_drag_live_pose_ = start_pose;
        } else if (!spline_drag_active_ && mouse_free &&
                   (ImGui::IsKeyPressed(ImGuiKey_G, false) ||
                    ImGui::IsKeyPressed(ImGuiKey_R, false)) &&
                   !sandbox_interaction_active() && sandbox_selection() == ~0u &&
                   find_cam_pose(int(state.selected_camera), start_pose)) {
            spline_drag_node_ = int(state.selected_camera);
            spline_drag_active_ = true;
            spline_drag_rotate_ = ImGui::IsKeyPressed(ImGuiKey_R, false);
            spline_drag_start_mouse_ = io.MousePos;
            spline_drag_start_pose_ = start_pose;
            spline_drag_live_pose_ = start_pose;
        }
        if (spline_drag_active_) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(1)) {
                spline_drag_active_ = false;
                spline_drag_node_ = -1;
            } else {
                const float dx = (io.MousePos.x - spline_drag_start_mouse_.x) / std::max(0.5f, panel_scale);
                const float dy = (io.MousePos.y - spline_drag_start_mouse_.y) / std::max(0.5f, panel_scale);
                spline_drag_live_pose_ = spline_drag_start_pose_;
                if (spline_drag_rotate_) {
                    spline_drag_live_pose_[4] = spline_drag_start_pose_[4] - double(dx) * 0.25;
                    spline_drag_live_pose_[3] =
                        std::clamp(spline_drag_start_pose_[3] + double(dy) * 0.20, -89.0, 89.0);
                } else {
                    double fwd[3]{}, right[3]{}, up[3]{};
                    cinema::angle_vectors(state.pose[3], state.pose[4], state.pose[5], fwd, right, up);
                    const double scale_u = 0.65;
                    for (int axis = 0; axis < 3; ++axis) {
                        spline_drag_live_pose_[std::size_t(axis)] =
                            spline_drag_start_pose_[std::size_t(axis)] +
                            right[axis] * double(dx) * scale_u - up[axis] * double(dy) * scale_u;
                    }
                }
                if (ImGui::IsMouseReleased(0) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
                    editor_enqueue(EditorAction::MoveSplineNode, double(spline_drag_node_),
                                   &spline_drag_live_pose_);
                    spline_drag_active_ = false;
                    spline_drag_node_ = -1;
                }
            }
        }
    } else {
        spline_drag_active_ = false;
        spline_drag_node_ = -1;
    }

    for (std::size_t i = 0; i < guide_geometry.label_count; ++i) {
        const auto& label = guide_geometry.labels[i];
        const bool is_hov = int(label.camera_index) == hovered_node;
        const bool is_drag = spline_drag_active_ && int(label.camera_index) == spline_drag_node_;
        if (spline_drag_allowed) {
            const float r = (is_drag ? 7.5f : is_hov ? 6.5f : 4.5f) * panel_scale;
            const ImU32 ring = is_drag ? IM_COL32(255, 205, 115, 255)
                             : is_hov  ? IM_COL32(59, 130, 246, 255)
                                       : IM_COL32(100, 214, 195, 210);
            draw->AddCircleFilled(ImVec2(label.point.x, label.point.y), r,
                                  IM_COL32(14, 19, 26, 210), 16);
            draw->AddCircle(ImVec2(label.point.x, label.point.y), r, ring, 16, 1.8f * panel_scale);
        }
        char text[48]{};
        if (is_drag) {
            std::snprintf(text, sizeof(text), "%u %s", label.camera_index + 1,
                          spline_drag_rotate_ ? "Rotate" : "Move");
        } else {
            std::snprintf(text, sizeof(text), "%u", label.camera_index + 1);
        }
        const ImVec2 point(label.point.x + 7 * panel_scale, label.point.y + 5 * panel_scale);
        const auto measured = ImGui::CalcTextSize(text);
        draw->AddRectFilled(
            ImVec2(point.x - 3 * panel_scale, point.y - 2 * panel_scale),
            ImVec2(point.x + measured.x + 3 * panel_scale, point.y + measured.y + 2 * panel_scale),
            IM_COL32(14, 19, 26, 210), 3 * panel_scale);
        draw->AddText(point,
                      (label.selected || is_drag) ? IM_COL32(255, 205, 115, 255)
                                                  : IM_COL32(208, 223, 243, 255),
                      text);
    }
    draw->PopClipRect();
    draw_anim_camera_frustum(state, *path);
}
// Free-cam view of the Anim camera: while the Anim dock is open with Camera
// Lock off, the camera path evaluated at the Anim clock draws as a lens-true
// frustum (the live view's aspect, cropped by an aspect matte) with an up
// triangle and a CAM tag. It rides on the path guides' gating (guides toggle,
// paused editing, never while recording or in Camera Preview's clean view).
void OverlayPanel::draw_anim_camera_frustum(const EditorSnapshot& state,
                                            const VisualizationPath& path) {
    anim_frustum_.line_count = 0;
    anim_frustum_.tag_visible = false;
    std::snprintf(anim_frustum_tag_, sizeof(anim_frustum_tag_), "CAM");
    if (!rail_enabled() || timeline_mode() != 3 || editor_anim_camera_lock() ||
        !path.camera_count())
        return;
    const auto size = ImGui::GetIO().DisplaySize;
    if (size.x <= 0 || size.y <= 0)
        return;
    // The same clock Camera Lock follows: the running Anim clock, else the
    // dock's published playhead.
    const auto clock = scene_sandbox_runtime::anim_clock();
    double time = clock.time;
    if (!clock.running) {
        const auto timeline = editor_scene_anim_snapshot();
        time = timeline ? double(timeline->playhead) : 0.0;
    }
    CameraPose pose{};
    double lens = 0.0;
    // Camera cut strips: the cut-assembled camera on screen at this time.
    if (!path.evaluate_playback(time, pose, &lens, editor_anim_camera_solo()))
        return;
    // An in-PiP aim / wheel edit of this camera previews on the frustum too.
    if (pip_.open && (pip_.aim_active || pip_.wheel_active || pip_.awaiting)) {
        const auto cuts = editor_camera_cuts_snapshot();
        const std::uint32_t shown =
            cuts ? camera_cuts::playback_camera(*cuts, time, editor_anim_camera_solo())
                 : path.active_camera_id();
        if (shown == pip_.edit.cam_id)
            pip_preview_offset(pose);
    }
    double matte = 0.0;
    if (editor_framing_grid_enabled()) {
        const auto guide = cinema::decode_framing_flags(editor_framing_grid_flags());
        if (guide.aspect)
            matte = cinema::aspect_ratio(guide.aspect);
    }
    VisualizationFrustumLens frustum_lens{};
    if (!visualization_frustum_lens(lens, pose[6], state.horizontal_fov,
                                    double(size.x) / double(size.y), matte, frustum_lens))
        return;
    // A compact focal plane (52 u deep) that frames the subject without
    // crowding the free-cam view; FOV, matte and roll stay exact.
    constexpr double kFocalDepth = 52.0;
    const VisualizationView view{state.pose, state.horizontal_fov, double(size.x),
                                 double(size.y), 1};
    if (!project_visualization_frustum(pose, frustum_lens, kFocalDepth, view, anim_frustum_))
        return;
    anim_frustum_time_ = time;
    auto* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(ImVec2(0, 0), size, true);
    const ImU32 ink = IM_COL32(255, 132, 92, 240);
    const ImU32 halo = IM_COL32(8, 12, 17, 170);
    for (std::size_t i = 0; i < anim_frustum_.line_count; ++i) {
        const auto& line = anim_frustum_.lines[i];
        const ImVec2 a(line.a.x, line.a.y), b(line.b.x, line.b.y);
        // Apex edges thin (Camera), focal plane and up triangle crisp (SelectedCamera).
        const float width = (line.kind == VisualizationKind::Camera ? 1.2f : 1.8f) * panel_scale;
        draw->AddLine(a, b, halo, width + 2 * panel_scale);
        draw->AddLine(a, b, ink, width);
    }
    if (anim_frustum_.tag_visible) {
        // Multi-camera shots name the camera on screen (CAM A, CAM B ...).
        const auto cuts = editor_camera_cuts_snapshot();
        camera_cuts::frustum_tag(cuts.get(), time, editor_anim_camera_solo(), anim_frustum_tag_,
                                 sizeof(anim_frustum_tag_));
        const char* tag = anim_frustum_tag_;
        const auto measured = ImGui::CalcTextSize(tag);
        const ImVec2 point(anim_frustum_.tag.x - measured.x * .5f,
                           anim_frustum_.tag.y - measured.y - 6 * panel_scale);
        draw->AddRectFilled(
            ImVec2(point.x - 4 * panel_scale, point.y - 2 * panel_scale),
            ImVec2(point.x + measured.x + 4 * panel_scale, point.y + measured.y + 2 * panel_scale),
            IM_COL32(14, 19, 26, 215), 3 * panel_scale);
        draw->AddText(point, ink, tag);
    }
    draw->PopClipRect();
}
struct OverlayPanel::BlockingCache {
    blocking::TrailSamples samples;
    const anim::Timeline* timeline = nullptr;
    std::uint32_t sequence = 0;
    bool sampled = false;
    blocking::TrailGeometry trail;
    blocking::GhostGeometry ghost;
};
bool OverlayPanel::blocking_visible(const EditorSnapshot& state) noexcept {
    return rail_enabled() && timeline_mode() == 3 && !camera_preview_clean() && state.enabled &&
           state.ready && state.paused && state.manual_active && !state.playing && !state.busy &&
           state.view_width > 0 && state.view_height > 0 && !state.attach_preview &&
           !state.bone_picker && !state.object_picker &&
           !editor_recording_locks_cameras(editor_recording_status().state) &&
           !scene_sandbox_runtime::anim_clock().playing &&
           (state.owner == EditorOwner::Flight || state.owner == EditorOwner::Panel ||
            state.owner == EditorOwner::Unfocused);
}
// The selected object's Move track as a 3D trail (cool when slow, warm when
// fast, a tick at each key, the dock's selected key highlighted) and the
// selected character's previous (cyan) / next (amber) ghosts as stick
// figures: its Pose keys, else its Move keys, else its clip 0.25 s either
// side of the playhead. The dock's selected key names the object first, else the Scene
// selection does.
void OverlayPanel::draw_blocking_overlays(const EditorSnapshot& state) {
    blocking_ = BlockingDrawn{};
    const bool visible = blocking_visible(state);
    const bool want_trails = visible && anim_.motion_trails;
    const bool want_ghosts = visible && anim_.onion_ghosts;
    const auto timeline = (want_trails || want_ghosts) ? editor_scene_anim_snapshot() : nullptr;
    std::uint32_t uid = 0;
    int selected_move = -1;
    if (timeline && anim_.sel_index >= 0) {
        const auto index = std::size_t(anim_.sel_index);
        if (anim_.sel_kind == 3 && index < timeline->moves.size()) {
            uid = timeline->moves[index].uid;
            selected_move = anim_.sel_index;
        } else if (anim_.sel_kind == 2 && index < timeline->poses.size()) {
            uid = timeline->poses[index].uid;
        } else if (anim_.sel_kind == 1 && index < timeline->strips.size()) {
            uid = timeline->strips[index].uid;
        }
    }
    if (timeline && !uid) {
        const auto scene = editor_scene_sandbox_snapshot();
        const unsigned selected = sandbox_selection();
        if (scene && selected < std::min<unsigned>(scene->count, scene_sandbox::kMaxItems))
            uid = scene->items[selected].uid;
    }
    // Ghosts follow any character the timeline animates: Pose keys first,
    // else Move keys, else its clip strips (blocking::ghost_targets).
    scene_sandbox_runtime::set_onion_skin_target(
        want_ghosts && timeline && blocking::ghost_track(*timeline, uid) ? uid : 0u);
    if (!timeline || !uid)
        return;
    const auto size = ImGui::GetIO().DisplaySize;
    if (size.x <= 0 || size.y <= 0)
        return;
    if (!blocking_cache_)
        blocking_cache_ = std::make_shared<BlockingCache>();
    auto& cache = *blocking_cache_;
    const VisualizationView view{state.pose, state.horizontal_fov, double(size.x),
                                 double(size.y), 1};
    auto* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(ImVec2(0, 0), size, true);
    const ImU32 halo = IM_COL32(8, 12, 17, 150);
    bool trail_attached = false;
    if (want_trails) {
        if (const auto rigs = editor_scene_rig_snapshot())
            if (const rig::Pose* p = rigs->find(uid))
                trail_attached = p->attach.active();
    }
    if (want_trails && !trail_attached) {
        if (!cache.sampled || cache.timeline != timeline.get() ||
            cache.sequence != timeline->sequence || cache.samples.uid != uid) {
            blocking::sample_trail(*timeline, uid, cache.samples);
            cache.timeline = timeline.get();
            cache.sequence = timeline->sequence;
            cache.sampled = true;
        }
        if (cache.samples.count &&
            blocking::project_trail(cache.samples, view, selected_move, cache.trail)) {
            const float width = 1.6f * panel_scale;
            for (std::size_t i = 0; i < cache.trail.line_count; ++i) {
                const auto& line = cache.trail.lines[i];
                const auto rgb = blocking::heat_color(line.heat);
                const ImVec2 a(line.a.x, line.a.y), b(line.b.x, line.b.y);
                draw->AddLine(a, b, halo, width + 2 * panel_scale);
                draw->AddLine(a, b, ImGui::GetColorU32(ImVec4(rgb.r, rgb.g, rgb.b, .9f)), width);
            }
            for (std::size_t i = 0; i < cache.trail.tick_count; ++i) {
                const auto& tick = cache.trail.ticks[i];
                const ImVec2 c(tick.at.x, tick.at.y);
                const float r = (tick.selected ? 5.0f : 3.5f) * panel_scale;
                const ImU32 ink = tick.selected ? IM_COL32(255, 205, 115, 255)
                                                : IM_COL32(226, 232, 240, 235);
                draw->AddQuadFilled(ImVec2(c.x, c.y - r - panel_scale),
                                    ImVec2(c.x + r + panel_scale, c.y),
                                    ImVec2(c.x, c.y + r + panel_scale),
                                    ImVec2(c.x - r - panel_scale, c.y), halo);
                draw->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                                    ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), ink);
            }
            blocking_.trail_segments = int(cache.trail.line_count);
            blocking_.trail_ticks = int(cache.trail.tick_count);
        }
    }
    if (want_ghosts) {
        const auto ghosts = scene_sandbox_runtime::onion_skin();
        if (ghosts && ghosts->uid == uid) {
            auto paint = [&](const scene_sandbox_runtime::OnionGhost& ghost, ImU32 ink) {
                if (!ghost.valid ||
                    !blocking::project_ghost(ghost.origins, ghosts->links, view, cache.ghost))
                    return;
                const float width = 1.5f * panel_scale;
                for (std::size_t i = 0; i < cache.ghost.line_count; ++i) {
                    const auto& line = cache.ghost.lines[i];
                    const ImVec2 a(line.a.x, line.a.y), b(line.b.x, line.b.y);
                    draw->AddLine(a, b, halo, width + 2 * panel_scale);
                    draw->AddLine(a, b, ink, width);
                }
                blocking_.ghost_bones += int(cache.ghost.line_count);
            };
            paint(ghosts->previous, IM_COL32(96, 214, 236, 200));  // cyan: the previous ghost
            paint(ghosts->next, IM_COL32(255, 186, 92, 200));      // amber: the next ghost
        }
    }
    draw->PopClipRect();
}
} // namespace dolly
