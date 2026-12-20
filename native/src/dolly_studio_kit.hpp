#pragma once
// Unified Studio's Kara widget kit, shared by the Studio overlay
// (dolly_studio_panel.cpp) and the Stage Collab surfaces (dolly_collab_ui.cpp):
// the dock's glass, hairlines, the stroke icon set, keycaps, badges, tool
// pills, quiet icon buttons and Kara's search field. Internal linkage: every
// including translation unit keeps its own copy, exactly like the file-local
// helpers these were.
#include "dolly_collab_wire.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_fonts.hpp"
#include "dolly_rail_icons.h"
#include "dolly_rail_kit.hpp"
#include "dolly_rail_theme.hpp"
#include "dolly_scene_sandbox.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace t = rail_theme;
namespace ss = scene_sandbox;


// Kara's drawer column, the card padding around it and the card rounding
// (design px, like every size in this file unless it says screen px).
constexpr float kBody = 378.0f;
constexpr float kPad = 14.0f;
constexpr float kRadius = 8.0f;
constexpr float kHeader = 40.0f;

bool icontains(const char* haystack, const char* needle) noexcept {
    if (!needle || !needle[0])
        return true;
    if (!haystack || !haystack[0])
        return false;
    const std::size_t nlen = std::strlen(needle);
    for (const char* p = haystack; *p; ++p) {
        std::size_t i = 0;
        while (i < nlen && p[i] &&
               std::tolower(static_cast<unsigned char>(p[i])) ==
                   std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nlen)
            return true;
    }
    return false;
}

// The SceneSandboxSetFlags word with only visibility flipped. The derived
// Rig bit (a character row) is never a wire flag: the editor refuses a word
// carrying it, so a Hero's eye toggle would silently fail (as
// dolly_rail_drawers.cpp's scene_flag_word, which never sets it).
double flag_word_for_visibility(const ss::Item& item, bool visible) noexcept {
    std::uint32_t f = item.flags & ss::kRowFlagMask;
    f &= ~ss::kRowRig;
    if (visible)
        f |= ss::kRowVisible;
    else
        f &= ~ss::kRowVisible;
    return double(f);
}

const char* item_kind_label(const ss::Item& item) noexcept {
    if (item.is_light)
        return "Light";
    if (item.plume())
        return "Plume";
    if (item.fog_volume())
        return "Fog";
    if (item.rig())
        return "Hero";
    return "Prop";
}

const char* item_display_name(const ss::Item& item) noexcept {
    return item.name[0] ? item.name : item_kind_label(item);
}

// `text` cut to `width` design px in `role`, whole UTF-8 code points, with an
// ellipsis when it had to be cut.
std::string fit_text(const char* text, float width, k::Role role) {
    std::string fitted(text ? text : "");
    if (fitted.size() > 256)
        fitted.resize(256);
    if (k::TextWidth(fitted.c_str(), role) <= width)
        return fitted;
    while (!fitted.empty()) {
        fitted.pop_back();
        while (!fitted.empty() && (static_cast<unsigned char>(fitted.back()) & 0xC0) == 0x80)
            fitted.pop_back();
        while (!fitted.empty() && fitted.back() == ' ')
            fitted.pop_back();
        if (k::TextWidth((fitted + "...").c_str(), role) <= width)
            break;
    }
    return fitted.empty() ? fitted : fitted + "...";
}

void scene_key_text(SceneKey key, char* out, std::size_t size) {
    if (size)
        out[0] = '\0';
    scene_key_label(key, out, size);
}

std::string with_key(const char* text, SceneKey key) {
    char chord[32]{};
    scene_key_text(key, chord, sizeof(chord));
    if (!chord[0])
        return std::string(text) + ".";
    return std::string(text) + " (" + chord + ").";
}

ImU32 tint(const ImVec4& c, float alpha) {
    return t::U32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

// ---- surfaces --------------------------------------------------------------------------------
// The dock's glass: bg/surface, the flat field of Kara's replay-bar texture
// (its watermark stays on the dock) and the dock's 1 px edge.
void glass(ImDrawList* dl, ImTextureID texture, ImVec2 a, ImVec2 b, float s, float radius,
           ImDrawFlags corners = ImDrawFlags_RoundCornersAll) {
    // Share the exact half-pixel inset and corner radius across fill, texture
    // and stroke so the dark background never peeks outside rounded corners.
    const float inset = .5f * s;
    const ImVec2 inner_a(a.x + inset, a.y + inset);
    const ImVec2 inner_b(b.x - inset, b.y - inset);
    const float r = std::max(0.0f, (radius - .5f) * s);
    dl->AddRectFilled(inner_a, inner_b, t::U32(t::bg_surface), r, corners);
    if (texture)
        dl->AddImageRounded(texture, inner_a, inner_b, ImVec2(.03f, .16f), ImVec2(.24f, .84f),
                            ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), r, corners);
    dl->AddRect(inner_a, inner_b, t::U32(t::timeline_stroke), r, corners, s);
}

void hairline(ImDrawList* dl, float x0, float x1, float y, float s) {
    dl->AddRectFilled(ImVec2(x0, std::round(y)), ImVec2(x1, std::round(y) + std::max(1.0f, s)),
                      t::U32(t::border_soft));
}

void dashed_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float s) {
    const float dash = 5.0f * s, gap = 4.0f * s, th = std::max(1.0f, s);
    for (float x = a.x; x < b.x; x += dash + gap) {
        const float e = std::min(b.x, x + dash);
        dl->AddRectFilled(ImVec2(x, a.y), ImVec2(e, a.y + th), col);
        dl->AddRectFilled(ImVec2(x, b.y - th), ImVec2(e, b.y), col);
    }
    for (float y = a.y; y < b.y; y += dash + gap) {
        const float e = std::min(b.y, y + dash);
        dl->AddRectFilled(ImVec2(a.x, y), ImVec2(a.x + th, e), col);
        dl->AddRectFilled(ImVec2(b.x - th, y), ImVec2(b.x, e), col);
    }
}

// ---- icons -----------------------------------------------------------------------------------
// Stroke icons in Kara's rail-icon style (round caps and joins) on a 16 px
// box; the six rail glyphs themselves come from dolly_rail_icons.
enum class Ico {
    Camera, Follow, Bone, Look, Export, Campaths, Weather, Rig,
    Close, Plus, ChevronUp, ChevronDown, Search, Eye, EyeOff,
    Prop, Light, Hero, Plume, Outliner, Play, Pause, Drop, Classic,
    Dock, Focus, Save, Library, Deselect, Settings, People, Copy, Jump, Leave,
    Monitor, Refresh, Grid, Swap,
};

void icon(ImDrawList* dl, Ico id, ImVec2 c, float s, ImU32 col, float box = 16.0f) {
    const float u = s * box / 16.0f;
    const float th = 1.25f * u;
    const ImVec2 o(c.x - 8.0f * u, c.y - 8.0f * u);
    auto svg = [&](const char* path) { rail_icons::StrokeSvg(dl, path, o, u, th, col, true); };
    auto at = [&](float x, float y) { return ImVec2(o.x + x * u, o.y + y * u); };
    auto rail = [&](rail_icons::Rail glyph) {
        rail_icons::DrawRail(dl, glyph, c, s * box / 20.5f, col);
    };
    switch (id) {
    case Ico::Camera: rail(rail_icons::Rail::Camera); break;
    case Ico::Follow: rail(rail_icons::Rail::Follow); break;
    case Ico::Bone: rail(rail_icons::Rail::Bone); break;
    case Ico::Look: rail(rail_icons::Rail::Look); break;
    case Ico::Export: rail(rail_icons::Rail::Export); break;
    case Ico::Campaths: rail(rail_icons::Rail::Campaths); break;
    case Ico::Rig: rail(rail_icons::Rail::Rig); break;
    case Ico::Weather: {
        // Kara's Weather cloud (the rail's Scene glyph before it was stacked).
        const float w = s * box / 20.5f;
        rail_icons::StrokeSvg(
            dl,
            "M 6.4 12.2 C 4.2 12.2 2.6 10.8 2.6 8.9 C 2.6 7.1 4 5.7 5.8 5.7 "
            "C 6.4 3.4 8.4 1.9 10.9 1.9 C 13.7 1.9 15.9 3.9 16.2 6.5 "
            "C 18.3 6.6 20 8.1 20 10 C 20 11.2 19.1 12.2 17.8 12.2 Z "
            "M 7.6 15.2 L 6.2 19.4 M 12 15.2 L 10.6 19.4 M 16.4 15.2 L 15 19.4",
            ImVec2(c.x - 11.3f * w, c.y - 10.6f * w), w, 1.4f * w, col, true);
        break;
    }
    case Ico::Close: svg("M 4.25 4.25 L 11.75 11.75 M 11.75 4.25 L 4.25 11.75"); break;
    case Ico::Plus: svg("M 8 3.5 L 8 12.5 M 3.5 8 L 12.5 8"); break;
    case Ico::ChevronUp: svg("M 4.25 9.9 L 8 6.15 L 11.75 9.9"); break;
    case Ico::ChevronDown: svg("M 4.25 6.15 L 8 9.9 L 11.75 6.15"); break;
    case Ico::Search:
        dl->AddCircle(at(7.1f, 7.1f), 4.2f * u, col, 28, th);
        svg("M 10.3 10.3 L 13.4 13.4");
        break;
    case Ico::Eye:
    case Ico::EyeOff:
        svg("M 1.6 8 C 3.4 4.9 5.6 3.6 8 3.6 C 10.4 3.6 12.6 4.9 14.4 8 "
            "C 12.6 11.1 10.4 12.4 8 12.4 C 5.6 12.4 3.4 11.1 1.6 8 Z");
        dl->AddCircle(at(8, 8), 2.0f * u, col, 20, th);
        if (id == Ico::EyeOff)
            svg("M 3.2 12.8 L 12.8 3.2");
        break;
    case Ico::Prop:
        svg("M 8 2.1 L 13.2 5 L 13.2 11 L 8 13.9 L 2.8 11 L 2.8 5 Z "
            "M 8 8 L 13.2 5 M 8 8 L 8 13.9 M 8 8 L 2.8 5");
        break;
    case Ico::Light:
        dl->AddCircle(at(8, 8), 2.5f * u, col, 20, th);
        svg("M 8 1.7 L 8 3.5 M 8 12.5 L 8 14.3 M 1.7 8 L 3.5 8 M 12.5 8 L 14.3 8 "
            "M 3.55 3.55 L 4.8 4.8 M 11.2 11.2 L 12.45 12.45 M 3.55 12.45 L 4.8 11.2 "
            "M 11.2 4.8 L 12.45 3.55");
        break;
    case Ico::Hero:
        dl->AddCircle(at(8, 4.9f), 2.35f * u, col, 20, th);
        svg("M 3.3 13.6 C 3.3 10.7 5.4 9.2 8 9.2 C 10.6 9.2 12.7 10.7 12.7 13.6");
        break;
    case Ico::Plume:
        svg("M 8 14 C 5.2 14 3.7 12.1 3.7 10 C 3.7 7.7 5.6 6.6 6.2 4.3 "
            "C 6.45 3.3 6.4 2.5 6.2 1.9 C 8.8 2.9 11.8 5.8 12.3 9.4 C 12.65 12 10.8 14 8 14 Z");
        break;
    case Ico::Outliner:
        svg("M 2.6 3.6 L 13.4 3.6 M 6.4 8 L 13.4 8 M 6.4 12.4 L 13.4 12.4 "
            "M 3.4 5.6 L 3.4 12.4 L 4.6 12.4 M 3.4 8 L 4.6 8");
        break;
    case Ico::Play:
        dl->AddTriangleFilled(at(5.6f, 3.7f), at(12.5f, 8.0f), at(5.6f, 12.3f), col);
        break;
    case Ico::Pause:
        dl->AddRectFilled(at(4.7f, 3.9f), at(6.9f, 12.1f), col, .7f * u);
        dl->AddRectFilled(at(9.1f, 3.9f), at(11.3f, 12.1f), col, .7f * u);
        break;
    case Ico::Drop:
        svg("M 8 2.2 L 8 10 M 4.7 6.8 L 8 10.1 L 11.3 6.8 M 2.8 13.4 L 13.2 13.4");
        break;
    case Ico::Classic:
        svg("M 2.6 3.4 L 13.4 3.4 L 13.4 12.6 L 2.6 12.6 Z M 2.6 6.6 L 13.4 6.6 "
            "M 6.2 3.4 L 6.2 6.6 M 9.8 3.4 L 9.8 6.6");
        break;
    case Ico::Dock:
        svg("M 2.6 3.2 L 13.4 3.2 L 13.4 12.8 L 2.6 12.8 Z M 2.6 9.4 L 13.4 9.4");
        break;
    case Ico::Focus:
        dl->AddCircle(at(8, 8), 3.6f * u, col, 24, th);
        svg("M 8 1.8 L 8 4 M 8 12 L 8 14.2 M 1.8 8 L 4 8 M 12 8 L 14.2 8");
        break;
    case Ico::Save:
        svg("M 3 3 L 10.8 3 L 13 5.2 L 13 13 L 3 13 Z M 5.4 3 L 5.4 6.2 L 10 6.2 L 10 3 "
            "M 5.4 13 L 5.4 9.6 L 10.6 9.6 L 10.6 13");
        break;
    case Ico::Library:
        svg("M 2.8 2.8 L 6.8 2.8 L 6.8 6.8 L 2.8 6.8 Z M 9.2 2.8 L 13.2 2.8 L 13.2 6.8 L 9.2 6.8 Z "
            "M 2.8 9.2 L 6.8 9.2 L 6.8 13.2 L 2.8 13.2 Z M 9.2 9.2 L 13.2 9.2 L 13.2 13.2 "
            "L 9.2 13.2 Z");
        break;
    case Ico::Deselect:
        dl->AddCircle(at(8, 8), 5.4f * u, col, 28, th);
        svg("M 5.9 5.9 L 10.1 10.1 M 10.1 5.9 L 5.9 10.1");
        break;
    case Ico::People:
        // Two heads and shoulders, the rear one offset (Stage Collab).
        dl->AddCircle(at(6.2f, 5.4f), 2.2f * u, col, 20, th);
        svg("M 2.2 13.2 C 2.2 10.6 4 9.2 6.2 9.2 C 8.4 9.2 10.2 10.6 10.2 13.2");
        svg("M 10.4 3.5 C 11.8 3.5 12.6 4.4 12.6 5.5 C 12.6 6.6 11.8 7.5 10.4 7.5 "
            "M 11.6 9.4 C 13 9.8 13.9 11 13.9 13.2");
        break;
    case Ico::Copy:
        svg("M 5.6 5.6 L 13.2 5.6 L 13.2 13.2 L 5.6 13.2 Z "
            "M 10.4 5.6 L 10.4 2.8 L 2.8 2.8 L 2.8 10.4 L 5.6 10.4");
        break;
    case Ico::Jump:
        // A crosshair with an arrow into it: fly to a peer's view.
        dl->AddCircle(at(9.4f, 6.6f), 3.6f * u, col, 24, th);
        svg("M 2.6 13.4 L 7 9 M 3.6 9 L 7 9 L 7 12.4");
        break;
    case Ico::Leave:
        svg("M 9.8 2.8 L 3.2 2.8 L 3.2 13.2 L 9.8 13.2 M 7 8 L 14 8 M 11.4 5.4 L 14 8 L 11.4 10.6");
        break;
    case Ico::Monitor:
        // Kara prototype Camera viewport glyph: stroked outer frame + stroked PiP inset rect.
        dl->AddRect(at(2.0f, 3.2f), at(14.0f, 12.8f), col, 1.5f * u, 0, th);
        dl->AddRect(at(7.9f, 7.4f), at(12.0f, 10.9f), col, 0.7f * u, 0, th);
        break;
    case Ico::Refresh:
        svg("M 12.9 6.2 C 12.2 4 10.3 2.7 8 2.7 C 5.1 2.7 2.7 5.1 2.7 8 C 2.7 10.9 5.1 13.3 8 13.3 "
            "C 10.3 13.3 12.2 11.9 12.9 9.8 M 13.3 2.9 L 13.1 6.4 L 9.7 6.1");
        break;
    case Ico::Grid:
        svg("M 2.4 2.4 L 13.6 2.4 L 13.6 13.6 L 2.4 13.6 Z M 6.13 2.4 L 6.13 13.6 "
            "M 9.87 2.4 L 9.87 13.6 M 2.4 6.13 L 13.6 6.13 M 2.4 9.87 L 13.6 9.87");
        break;
    case Ico::Swap:
        svg("M 2.6 5.4 L 13 5.4 M 10.4 2.8 L 13 5.4 L 10.4 8 M 13.4 10.6 L 3 10.6 "
            "M 5.6 8 L 3 10.6 L 5.6 13.2");
        break;
    case Ico::Settings: {
        dl->AddCircle(at(8, 8), 2.1f * u, col, 20, th);
        dl->AddCircle(at(8, 8), 4.35f * u, col, 24, th);
        constexpr float kPi4 = 0.78539816339f;
        for (int i = 0; i < 8; ++i) {
            const float a = float(i) * kPi4;
            const float ca = std::cos(a), sa = std::sin(a);
            dl->AddLine(at(8.0f + ca * 4.45f, 8.0f + sa * 4.45f),
                        at(8.0f + ca * 6.05f, 8.0f + sa * 6.05f), col, 1.75f * u);
        }
        break;
    }
    }
}

Ico item_icon(const ss::Item& item) noexcept {
    if (item.is_light)
        return Ico::Light;
    if (item.plume() || item.fog_volume())
        return Ico::Plume;
    if (item.rig())
        return Ico::Hero;
    return Ico::Prop;
}

// ---- small paints ----------------------------------------------------------------------------
// Kara's Overlay / Shortcut chip (inside stroke, radius 4, Chip text).
float keycap_width(const char* keys) {
    return std::ceil(k::TextWidth(keys, k::Role::Chip) + 14.0f);
}
void keycap(ImDrawList* dl, const char* keys, ImVec2 a, float s, float height = 20.0f,
            bool on_selected = false) {
    const float w = keycap_width(keys) * s;
    const ImVec2 b(a.x + w, a.y + height * s);
    dl->AddRect(ImVec2(a.x + .5f * s, a.y + .5f * s), ImVec2(b.x - .5f * s, b.y - .5f * s),
                on_selected ? tint(t::text_muted, .45f) : t::U32(t::border_default), 3.5f * s, 0,
                s);
    const float tw = k::TextWidth(keys, k::Role::Chip) * s;
    k::PaintText(dl, k::Role::Chip, keys,
                 ImVec2(a.x + (w - tw) * .5f, a.y + (height - 14.0f) * .5f * s), 14,
                 t::U32(t::text_muted));
}

// A rounded count / kind badge in the Chip role.
float badge_width(const char* text) {
    return std::ceil(k::TextWidth(text, k::Role::Chip) + 14.0f);
}
void badge(ImDrawList* dl, const char* text, ImVec2 a, float s, ImU32 fill, ImU32 ink,
           float height = 18.0f) {
    const float w = badge_width(text) * s;
    dl->AddRectFilled(a, ImVec2(a.x + w, a.y + height * s), fill, height * .5f * s);
    const float tw = k::TextWidth(text, k::Role::Chip) * s;
    k::PaintText(dl, k::Role::Chip, text,
                 ImVec2(a.x + (w - tw) * .5f, a.y + (height - 14.0f) * .5f * s), 14, ink);
}

// ImGui refuses windows under 32 px; below 1080p the closed Library header,
// the tool strip and the Whisper Bar are shorter than that.
struct SmallWindows {
    SmallWindows() { ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f)); }
    ~SmallWindows() { ImGui::PopStyleVar(); }
    SmallWindows(const SmallWindows&) = delete;
    SmallWindows& operator=(const SmallWindows&) = delete;
};

// ---- widgets ---------------------------------------------------------------------------------
struct Press {
    bool clicked = false, hovered = false, held = false;
};
Press press(const char* id, ImVec2 at, ImVec2 size) {
    Press p;
    ImGui::SetCursorScreenPos(at);
    p.clicked = ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
    p.hovered = ImGui::IsItemHovered();
    p.held = ImGui::IsItemActive();
    if (p.hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return p;
}

// A quiet square icon button (Kara's ArrowButton look): no fill at rest,
// button/hover under the pointer, an inset accent edge while `active`.
bool icon_button(const char* id, Ico glyph, ImVec2 at, float s, const char* tip,
                 float size = 26.0f, bool active = false, float glyph_box = 16.0f) {
    const ImVec2 dim(size * s, size * s);
    const Press p = press(id, at, dim);
    const k::HoverPress hp = k::HoverT(ImGui::GetID(id), p.hovered, p.held);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(at.x + dim.x, at.y + dim.y);
    if (active) {
        dl->AddRectFilled(at, b, t::U32(t::button_default), 4.0f * s);
        dl->AddRect(ImVec2(at.x + .5f * s, at.y + .5f * s), ImVec2(b.x - .5f * s, b.y - .5f * s),
                    t::U32(t::Rgb(0x5D5D5D)), 3.5f * s, 0, s);
    } else if (hp.hover > 0.002f || hp.press > 0.002f) {
        const ImVec4 hov_col = ImVec4(t::button_hover.x, t::button_hover.y, t::button_hover.z,
                                      t::button_hover.w * hp.hover);
        const ImVec4 fill = t::Mix(hov_col, t::button_pressed, hp.press);
        dl->AddRectFilled(at, b, t::U32(fill), 4.0f * s);
    }
    const float ink_t = active ? 1.0f : std::max(hp.hover, hp.press);
    icon(dl, glyph, ImVec2((at.x + b.x) * .5f, (at.y + b.y) * .5f), s,
         t::U32(t::Mix(t::text_muted, t::text_primary, ink_t)), glyph_box);
    if (p.hovered && tip)
        k::ShowTooltip(tip);
    return p.clicked;
}

// A tool pill: icon, label, an optional count badge and the live shortcut
// chip. Quiet at rest, Kara's selected fill plus an accent edge while on.
struct Pill {
    Ico glyph = Ico::Camera;
    const char* label = nullptr;
    const char* count = nullptr;
    const char* key = nullptr;
    bool on = false;
    bool filled = false; // button/default at rest (a standalone pill)
    k::Role role = k::Role::Label; // button pills use Inter (Role::BodyMedium)
};
float pill_width(const Pill& p) {
    float w = 9.0f + 16.0f;
    if (p.label && p.label[0])
        w += 6.0f + std::ceil(k::TextWidth(p.label, p.role));
    if (p.count && p.count[0])
        w += 6.0f + badge_width(p.count);
    if (p.key && p.key[0])
        w += 7.0f + keycap_width(p.key);
    return w + 9.0f;
}
bool pill(const char* id, const Pill& p, ImVec2 at, float s, const char* tip,
          float height = 26.0f) {
    const ImVec2 dim(pill_width(p) * s, height * s);
    const Press hit = press(id, at, dim);
    const k::HoverPress hp = k::HoverT(ImGui::GetID(id), hit.hovered, hit.held);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(at.x + dim.x, at.y + dim.y);
    if (p.on) {
        dl->AddRectFilled(at, b, t::U32(t::button_default), 4.0f * s);
        dl->AddRect(ImVec2(at.x + .5f * s, at.y + .5f * s), ImVec2(b.x - .5f * s, b.y - .5f * s),
                    t::U32(t::Rgb(0x5D5D5D)), 3.5f * s, 0, s);
    } else if (p.filled) {
        const ImVec4 fill =
            t::Mix(t::Mix(t::button_default, t::button_hover, hp.hover), t::button_pressed, hp.press);
        dl->AddRectFilled(at, b, t::U32(fill), 4.0f * s);
    } else if (hp.hover > 0.002f || hp.press > 0.002f) {
        const ImVec4 hov_col = ImVec4(t::button_hover.x, t::button_hover.y, t::button_hover.z,
                                      t::button_hover.w * hp.hover);
        const ImVec4 fill = t::Mix(hov_col, t::button_pressed, hp.press);
        dl->AddRectFilled(at, b, t::U32(fill), 4.0f * s);
    }
    const float ink_t = (p.on || p.filled) ? 1.0f : std::max(hp.hover, hp.press);
    const ImU32 ink = t::U32(t::Mix(t::text_muted, t::text_primary, ink_t));
    const float cy = (at.y + b.y) * .5f;
    float x = at.x + 9.0f * s;
    icon(dl, p.glyph, ImVec2(x + 8.0f * s, cy), s, ink);
    x += 16.0f * s;
    if (p.label && p.label[0]) {
        x += 6.0f * s;
        k::PaintText(dl, p.role, p.label, ImVec2(x, cy - 9.0f * s), 18, ink);
        x += std::ceil(k::TextWidth(p.label, p.role)) * s;
    }
    if (p.count && p.count[0]) {
        x += 6.0f * s;
        badge(dl, p.count, ImVec2(x, cy - 8.0f * s), s,
              p.on ? t::U32(t::bg_field_soft) : t::U32(t::bg_field),
              t::U32(p.on ? t::text_primary : t::text_muted), 16.0f);
        x += badge_width(p.count) * s;
    }
    if (p.key && p.key[0]) {
        x += 7.0f * s;
        keycap(dl, p.key, ImVec2(x, cy - 9.0f * s), s, 18.0f, p.on || p.filled);
    }
    if (hit.hovered && tip)
        k::ShowTooltip(tip);
    return hit.clicked;
}

// Kara's Dolly / Field with a search glyph and a hint: the same baseline,
// font and colours as rail_kit::InputField. `chrome` false leaves the field
// bare (the Quick Search bar is its own surface).
bool search_field(const char* id, char* buf, int size, const ImRect& r, float s, const char* hint,
                  bool chrome = true, bool* focus = nullptr) {
    auto* dl = ImGui::GetWindowDrawList();
    if (chrome) {
        dl->AddRectFilled(r.Min, r.Max, t::U32(t::bg_field), 4.0f * s);
        const float bt = std::max(1.0f, std::round(s));
        dl->AddRect(ImVec2(r.Min.x + bt * 0.5f, r.Min.y + bt * 0.5f),
                    ImVec2(r.Max.x - bt * 0.5f, r.Max.y - bt * 0.5f),
                    t::U32(t::border_default), std::max(0.0f, 4.0f * s - bt * 0.5f), 0, bt);
    }
    const float inset = 32.0f * s;
    icon(dl, Ico::Search, ImVec2(r.Min.x + 16.0f * s, (r.Min.y + r.Max.y) * .5f), s,
         t::U32(t::text_dim), 15.0f);
    ImFont* font = rail_fonts::Get(k::Role::BodyMedium);
    const float px = rail_fonts::PixelSize(k::Role::BodyMedium) * s;
    const float box_top = r.Min.y + (r.GetHeight() - 18.0f * s) * .5f;
    const float line_top =
        std::round(box_top + rail_fonts::BaselineOffset(k::Role::BodyMedium, 18.0f) * s) -
        std::round(font->Ascent * (px / font->FontSize));
    const float previous_scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(k::ExactWindowFontScale(font, px));
    ImGui::PushFont(font);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(inset, std::max(0.0f, line_top - r.Min.y)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * s);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, t::accent_default);
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::SetNextItemWidth(r.GetWidth());
    if (focus && *focus) {
        ImGui::SetKeyboardFocusHere();
        *focus = false;
    }
    const bool changed = ImGui::InputText(id, buf, std::size_t(size));
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::SetWindowFontScale(previous_scale);
    if (!buf[0] && hint)
        k::PaintText(dl, k::Role::BodyMedium, hint, ImVec2(r.Min.x + inset, box_top), 18,
                     t::U32(t::text_dim));
    return changed;
}

// ---- Stage Collab paints ---------------------------------------------------------------------
// Kara's status tokens are neutral grey / accent blue; presence needs a live
// green and a warm amber for Viewer, workshop and warning states.
constexpr ImVec4 kCollabLive = t::Rgb(0x5BC88A);
constexpr ImVec4 kCollabAmber = t::Rgb(0xE8A33D);
// A peer's 0xRRGGBBAA colour at `alpha` (0..1 of its own alpha).
inline ImU32 peer_ink(std::uint32_t rgba, float alpha = 1.0f) {
    const CollabRgba c = collab_color(rgba);
    return IM_COL32(c.r, c.g, c.b, int(std::clamp(float(c.a) * alpha, 0.0f, 255.0f)));
}
// A compact "<dot> text" pill in the Chip role, tinted with the peer's colour
// (the Outliner's "Editing: Alex" and the inspector's soft-lock line).
inline float peer_chip_width(const char* text) {
    return std::ceil(k::TextWidth(text, k::Role::Chip) + 26.0f);
}
inline void peer_chip(ImDrawList* dl, const char* text, std::uint32_t rgba, ImVec2 a, float s,
                      float height = 18.0f) {
    const float w = peer_chip_width(text) * s;
    const ImVec2 b(a.x + w, a.y + height * s);
    dl->AddRectFilled(a, b, peer_ink(rgba, .2f), height * .5f * s);
    dl->AddRect(ImVec2(a.x + .5f * s, a.y + .5f * s), ImVec2(b.x - .5f * s, b.y - .5f * s),
                peer_ink(rgba, .7f), height * .5f * s, 0, s);
    dl->AddCircleFilled(ImVec2(a.x + 10.0f * s, (a.y + b.y) * .5f), 3.5f * s, peer_ink(rgba), 16);
    k::PaintText(dl, k::Role::Chip, text, ImVec2(a.x + 18.0f * s, a.y + (height - 14.0f) * .5f * s),
                 14, t::U32(t::text_primary));
}

} // namespace
} // namespace dolly
