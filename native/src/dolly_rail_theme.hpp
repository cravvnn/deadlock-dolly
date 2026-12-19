#pragma once
// Colour tokens: Figma variable collection "Bone" (VariableCollectionId:1:2), resolved in mode
// "Dolly Blue" ([design reference]) of file design source. Names mirror the Figma variable names.
#include "imgui.h"
#include "dolly_rail_tokens_generated.hpp"

namespace dolly::rail_theme {

constexpr ImVec4 Rgb(unsigned hex, float a = 1.0f) {
    return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f,
                  (hex & 0xFF) / 255.0f, a);
}

// bg/*
constexpr ImVec4 bg_window = Rgb(ui::rail::BG);
constexpr ImVec4 bg_surface = Rgb(ui::rail::PANEL);
constexpr ImVec4 bg_rail = Rgb(ui::rail::RAIL);
constexpr ImVec4 bg_rail_selected = Rgb(0x29292D);
constexpr ImVec4 bg_rail_hover = Rgb(ui::rail::RAIL_HOVER);
// Kara prototype kit tokens: fields/wells/segmented containers use #0E0E0E;
// soft fields/disabled fills/tooltips/list-hover use #17171A.
constexpr ImVec4 bg_field = Rgb(0x0E0E0E);
constexpr ImVec4 bg_field_soft = Rgb(0x17171A);
constexpr ImVec4 list_selected = Rgb(0x1F2027);
constexpr ImVec4 list_hover = Rgb(0x17171A);
constexpr ImVec4 thumb_placeholder = Rgb(0x26272D);
// text/*
constexpr ImVec4 text_primary = Rgb(ui::rail::TEXT);
constexpr ImVec4 text_muted = Rgb(ui::rail::MUTED);
constexpr ImVec4 text_dim = Rgb(0x8B8B93);
constexpr ImVec4 text_hover = Rgb(0xD4D4D8);
constexpr ImVec4 text_on_accent = Rgb(ui::rail::ACCENT_INK);
constexpr ImVec4 icon_disabled = Rgb(0x5D5D5D);
constexpr ImVec4 primary_shortcut = Rgb(0x9398A8);
// border/*
constexpr ImVec4 border_default = Rgb(ui::rail::EDGE);
constexpr ImVec4 border_soft = Rgb(ui::rail::CARD_EDGE);
constexpr ImVec4 border_chip = Rgb(0x1B1B1B);
constexpr ImVec4 check_rim = Rgb(0x666972);
constexpr ImVec4 check_on_rim = Rgb(0x5D5D5D);
// accent/*
constexpr ImVec4 accent_default = Rgb(ui::rail::ACCENT);
constexpr ImVec4 accent_hover = Rgb(ui::rail::ACCENT_HOVER);
constexpr ImVec4 accent_pressed = Rgb(ui::rail::ACCENT_ACTIVE);
// button/*
constexpr ImVec4 button_default = Rgb(ui::rail::BUTTON);
constexpr ImVec4 button_hover = Rgb(ui::rail::BUTTON_HOVER);
constexpr ImVec4 button_pressed = Rgb(ui::rail::BUTTON_ACTIVE);
// status/*
constexpr ImVec4 status_ready = Rgb(ui::rail::STATUS_READY);
constexpr ImVec4 status_busy = Rgb(ui::rail::STATUS_BUSY);
constexpr ImVec4 status_error = Rgb(ui::rail::STATUS_ERROR);
constexpr ImVec4 danger = Rgb(0xE0705F);
constexpr ImVec4 key_gold = Rgb(0xE8B44A);
constexpr ImVec4 pin_kill = Rgb(0xD4D4D8);
constexpr ImVec4 pin_death = Rgb(0xFF727A);
constexpr ImVec4 playhead = Rgb(0xFFFFFF);

// Raw (unbound) colours that appear in the Figma frames & Kara prototype.
constexpr ImVec4 timeline_stroke = Rgb(ui::rail::CARD_EDGE_PINNED); // replay bar outline
constexpr ImVec4 camera_marker_selected =
    Rgb(ui::rail::CAMERA_MARKER_SELECTED); // selected camera tick on the replay bar
// Scene sandbox gizmo & curve axes (Kara prototype: X red, Y green, Z blue, 4th gold).
constexpr ImVec4 curve_x = Rgb(0xF0525A);
constexpr ImVec4 curve_y = Rgb(0x7DC242);
constexpr ImVec4 curve_z = Rgb(0x4C8DF6);
constexpr ImVec4 curve_w = Rgb(0xE9A23B);

inline ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                  a.w + (b.w - a.w) * t);
}

// Packs a token for ImDrawList, applying the current ImGui style alpha (used for content fades).
inline ImU32 U32(const ImVec4& c) {
    return ImGui::GetColorU32(c);
}

// Packs an 8-bit RGBA colour for ImDrawList, applying the current ImGui style alpha.
inline ImU32 U32(int r, int g, int b, int a = 255) {
    return ImGui::GetColorU32(IM_COL32(r, g, b, a));
}

// Applies the current ImGui style alpha to an already-packed ImU32 colour.
inline ImU32 Fade(ImU32 col) {
    return ImGui::GetColorU32(col);
}

} // namespace theme
