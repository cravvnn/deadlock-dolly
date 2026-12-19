#include "dolly_attach.hpp"
#include "dolly_cinema.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
#include "dolly_visualization_runtime.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
namespace dolly {
namespace {
void kara_ruler_step(double pps, bool replay_mode, double& major_sec, double& minor_sec) {
    static constexpr double kSteps[][2]{{0.25, 0.05}, {0.5, 0.1},  {1.0, 0.25},  {2.0, 0.5},
                                        {5.0, 1.0},   {10.0, 2.0}, {15.0, 5.0},  {30.0, 10.0},
                                        {60.0, 15.0}, {120.0, 30.0}, {300.0, 60.0}, {600.0, 120.0}};
    const double min_px = replay_mode ? 130.0 : 90.0;
    for (const auto& st : kSteps) {
        if (st[0] * pps >= min_px) {
            major_sec = st[0];
            minor_sec = st[1];
            return;
        }
    }
    major_sec = 600.0;
    minor_sec = 120.0;
}

// Kara text-overflow: ellipsis with "..." (the rail fonts carry Latin-1 only, so no U+2026) and no
// space before the dots ("Paradox...", Kara's review #12).
void fit_text_ellipsis(const char* src, float max_w, rail_fonts::Role role, char* out,
                       std::size_t cap) {
    if (!cap)
        return;
    out[0] = '\0';
    if (!src || !*src || max_w <= 4.f)
        return;
    if (rail_kit::TextWidth(src, role) <= max_w) {
        std::snprintf(out, cap, "%s", src);
        return;
    }
    const char* ell = "...";
    const float ell_w = rail_kit::TextWidth(ell, role);
    if (ell_w >= max_w) {
        std::snprintf(out, cap, "%s", ell);
        return;
    }
    const std::size_t len = std::strlen(src);
    std::size_t lo = 0, hi = std::min(len, cap > 4 ? cap - 4 : 0);
    while (lo < hi) {
        const std::size_t mid = (lo + hi + 1) / 2;
        std::size_t cut = mid;
        // Avoid splitting a UTF-8 continuation byte.
        while (cut > 0 && (static_cast<unsigned char>(src[cut]) & 0xC0u) == 0x80u)
            --cut;
        if (cut == 0) {
            hi = mid - 1;
            continue;
        }
        std::memcpy(out, src, cut);
        std::memcpy(out + cut, ell, 4);
        if (rail_kit::TextWidth(out, role) <= max_w)
            lo = mid;
        else
            hi = mid - 1;
    }
    std::size_t cut = lo;
    while (cut > 0 && (static_cast<unsigned char>(src[cut]) & 0xC0u) == 0x80u)
        --cut;
    while (cut > 0 && src[cut - 1] == ' ')
        --cut;
    std::memcpy(out, src, cut);
    std::memcpy(out + cut, ell, 4);
}

void format_replay_mmss(double seconds, char* out, std::size_t cap) {
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    const long long total = static_cast<long long>(std::floor(seconds + 0.5));
    const long long hours = total / 3600;
    const long long mins = (total % 3600) / 60;
    const long long secs = total % 60;
    if (hours > 0)
        std::snprintf(out, cap, "%lld:%02lld:%02lld", hours, mins, secs);
    else
        std::snprintf(out, cap, "%02lld:%02lld", mins, secs);
}

// Kara Replay Bar v5 customisable parts live in dolly_rail_design.hpp (RailBarPart).
constexpr std::uint64_t kMinimalBarMask =
    (std::uint64_t(1) << kPartSearch) | (std::uint64_t(1) << kPartCollab) |
    (std::uint64_t(1) << kPartOutliner) | (std::uint64_t(1) << kPartAnimAdd) |
    (std::uint64_t(1) << kPartLift) | (std::uint64_t(1) << kPartSpeed) |
    (std::uint64_t(1) << kPartCurveNorm) | (std::uint64_t(1) << kPartCurveFit) |
    (std::uint64_t(1) << kPartAnimBlend) | (std::uint64_t(1) << kPartAnimOverlays) |
    (std::uint64_t(1) << kPartResume) | (std::uint64_t(1) << kPartMarks) |
    (std::uint64_t(1) << kPartKills) | (std::uint64_t(1) << kPartFights) |
    (std::uint64_t(1) << kPartSide) | (std::uint64_t(1) << kPartFov) |
    (std::uint64_t(1) << kPartPlayer) | (std::uint64_t(1) << kPartSeek) |
    (std::uint64_t(1) << kPartCurveEase) | (std::uint64_t(1) << kPartCurveUndo) |
    (std::uint64_t(1) << kPartPauseAfter) | (std::uint64_t(1) << kPartVNav) |
    (std::uint64_t(1) << kPartVBall);

inline bool part_visible(std::uint64_t mask, int part) {
    return part >= 0 && rail_part_visible(mask, unsigned(part));
}

// The gaps above #preview and #bottom (Kara .strip and #bottom margin-top 20).
constexpr float kBarPreviewGap = 20.f;
constexpr float kBarBottomGap = 20.f;
// Kara #fit{bottom:28px}: the docked card's bottom edge sits 28 px above the screen's. A drag can
// still take the bar down to 8 px above it (her limits(): innerHeight - 8, and 0.9.1's lowest place).
constexpr float kBarDockGap = 28.f;
constexpr float kBarEdgeGap = 8.f;
// The legacy Unified Studio layout (test harness only) lays its cards out round a dock 8 px off
// the bottom, as 0.9.1 did; it keeps that.
constexpr float bar_dock_gap(bool studio_layout) {
    return studio_layout ? kBarEdgeGap : kBarDockGap;
}

float replay_bar_card_height(const RailDesignState* d) {
    const std::uint64_t mask = d ? d->bar_hidden_mask : 0u;
    const float lane_h = d ? std::clamp(d->bar_lane_h, 24.f, 64.f) : 32.f;
    // Kara #card: 1.5 border + 8.5 padding, #top 34 + 15, #marks 20, #ruler 20, the lanes,
    // #preview 20 after the gap, #bottom 34 after the gap, 13.5 padding + 1.5 border.
    float h = 10.f + 34.f + 15.f;
    if (part_visible(mask, kPartMarks))
        h += 20.f;
    h += 20.f; // #ruler
    if (part_visible(mask, kPartCams))
        h += lane_h;
    if (part_visible(mask, kPartKills))
        h += lane_h;
    if (part_visible(mask, kPartPreview))
        h += kBarPreviewGap + 20.f; // gap + #preview
    h += kBarBottomGap + 34.f + 15.f; // gap + #bottom + 13.5 padding + 1.5 border
    return h;
}

void draw_mini_cam_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    dl->AddRect(ImVec2(c.x - 5.5f * s, c.y - 3.2f * s), ImVec2(c.x + 1.5f * s, c.y + 3.2f * s),
                col, 1.5f * s, 0, 1.15f * s);
    const ImVec2 lens[4]{ImVec2(c.x + 1.5f * s, c.y - 1.3f * s),
                         ImVec2(c.x + 5.2f * s, c.y - 2.8f * s),
                         ImVec2(c.x + 5.2f * s, c.y + 2.8f * s),
                         ImVec2(c.x + 1.5f * s, c.y + 1.3f * s)};
    dl->AddPolyline(lens, 4, col, ImDrawFlags_Closed, 1.1f * s);
}

// Kara's transport icons (index.html I.prev / back / play / stop / fwd / next / loop): 16 px boxes,
// stroke 1.5 (svg 16 16 1.5), drawn about the box centre `c`.
void draw_transport_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    const float w = 1.5f * s;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 8.f) * s, c.y + (y - 8.f) * s); };
    if (kind == 0) { // prev: M3.5 3.5V12.5M12.5 3.75L6 8L12.5 12.25V3.75Z
        dl->AddLine(P(3.5f, 3.5f), P(3.5f, 12.5f), col, w);
        const ImVec2 tri[3]{P(12.5f, 3.75f), P(6.f, 8.f), P(12.5f, 12.25f)};
        dl->AddPolyline(tri, 3, col, ImDrawFlags_Closed, w);
    } else if (kind == 1) { // back: M9.5 4.5L6 8L9.5 11.5
        const ImVec2 chev[3]{P(9.5f, 4.5f), P(6.f, 8.f), P(9.5f, 11.5f)};
        dl->AddPolyline(chev, 3, col, ImDrawFlags_None, w);
    } else if (kind == 2) { // play: M5 3.25L12.75 8L5 12.75V3.25Z (outline)
        const ImVec2 tri[3]{P(5.f, 3.25f), P(12.75f, 8.f), P(5.f, 12.75f)};
        dl->AddPolyline(tri, 3, col, ImDrawFlags_Closed, w);
    } else if (kind == 3) { // stop (pause): M5.5 3.75V12.25M10.5 3.75V12.25
        dl->AddLine(P(5.5f, 3.75f), P(5.5f, 12.25f), col, w);
        dl->AddLine(P(10.5f, 3.75f), P(10.5f, 12.25f), col, w);
    } else if (kind == 4) { // fwd: M6.5 4.5L10 8L6.5 11.5
        const ImVec2 chev[3]{P(6.5f, 4.5f), P(10.f, 8.f), P(6.5f, 11.5f)};
        dl->AddPolyline(chev, 3, col, ImDrawFlags_None, w);
    } else if (kind == 5) { // next: M12.5 3.5V12.5M3.5 3.75L10 8L3.5 12.25V3.75Z
        dl->AddLine(P(12.5f, 3.5f), P(12.5f, 12.5f), col, w);
        const ImVec2 tri[3]{P(3.5f, 3.75f), P(10.f, 8.f), P(3.5f, 12.25f)};
        dl->AddPolyline(tri, 3, col, ImDrawFlags_Closed, w);
    } else if (kind == 6) {
        // loop: M3.5 7.5V6.5A2 2 0 0 1 5.5 4.5H12.5 M10.5 6.5L12.5 4.5L10.5 2.5
        //       M12.5 8.5V9.5A2 2 0 0 1 10.5 11.5H3.5 M5.5 9.5L3.5 11.5L5.5 13.5
        constexpr float kPi = 3.14159265f;
        dl->PathClear();
        dl->PathLineTo(P(3.5f, 7.5f));
        dl->PathArcTo(P(5.5f, 6.5f), 2.f * s, kPi, 1.5f * kPi, 8);
        dl->PathLineTo(P(12.5f, 4.5f));
        dl->PathStroke(col, ImDrawFlags_None, w);
        const ImVec2 top_head[3]{P(10.5f, 6.5f), P(12.5f, 4.5f), P(10.5f, 2.5f)};
        dl->AddPolyline(top_head, 3, col, ImDrawFlags_None, w);
        dl->PathClear();
        dl->PathLineTo(P(12.5f, 8.5f));
        dl->PathArcTo(P(10.5f, 9.5f), 2.f * s, 0.f, 0.5f * kPi, 8);
        dl->PathLineTo(P(3.5f, 11.5f));
        dl->PathStroke(col, ImDrawFlags_None, w);
        const ImVec2 bot_head[3]{P(5.5f, 9.5f), P(3.5f, 11.5f), P(5.5f, 13.5f)};
        dl->AddPolyline(bot_head, 3, col, ImDrawFlags_None, w);
    }
}

// Kara's 1 px stroke icons on a 16 px grid (svg(n, 16, 16, 1)): x (dismiss / close) and down.
void draw_kara_x16(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 8.f) * s, c.y + (y - 8.f) * s); };
    dl->AddLine(P(12.f, 4.f), P(4.f, 12.f), col, s);
    dl->AddLine(P(4.f, 4.f), P(12.f, 12.f), col, s);
}
void draw_kara_down16(ImDrawList* dl, ImVec2 c, float s, ImU32 col, float flip = 1.f) {
    const ImVec2 pts[3]{ImVec2(c.x - 4.f * s, c.y - 2.f * flip * s), ImVec2(c.x, c.y + 2.f * flip * s),
                        ImVec2(c.x + 4.f * s, c.y - 2.f * flip * s)};
    dl->AddPolyline(pts, 3, col, ImDrawFlags_None, s);
}
// Kara's video icon (svg('video', 16, 12, .8)): `size` px box about `c`.
void draw_kara_video(ImDrawList* dl, ImVec2 c, float size, ImU32 col, float stroke) {
    const float u = size / 12.f;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 6.f) * u, c.y + (y - 6.f) * u); };
    dl->AddRect(P(1.5f, 3.f), P(7.5f, 9.f), col, 1.f * u, 0, stroke);
    const ImVec2 lens[4]{P(7.5f, 5.f), P(10.5f, 3.6f), P(10.5f, 8.4f), P(7.5f, 7.f)};
    dl->AddPolyline(lens, 4, col, ImDrawFlags_Closed, stroke);
}
// `col` with its alpha scaled by `a` (Kara button:disabled opacity .35).
ImU32 fade_u32(ImU32 col, float a) {
    const unsigned al = unsigned(float((col >> IM_COL32_A_SHIFT) & 0xFFu) * a + .5f);
    return (col & ~IM_COL32_A_MASK) | (ImU32(al) << IM_COL32_A_SHIFT);
}

// VALVE Oracle (the Title font) at `px` design px, centred in a `lh` line whose box starts at `top_left`
// (Kara's panel h2 24 px, h3 16 px). Returns the drawn width in screen px.
float paint_oracle(ImDrawList* dl, const char* text, ImVec2 top_left, float px, float lh, ImU32 col,
                   float s) {
    ImFont* f = rail_fonts::Get(rail_fonts::Role::Title);
    // `px` is Kara's CSS font size (the em). ImGui sizes a font by its ascent-to-descent height, so
    // take the kit's exact Title size for 18 px (which has Oracle's em ratio in it) and scale that.
    const float title_px = rail_fonts::PixelSize(rail_fonts::Role::Title);
    const float size = px * s * (title_px > 0.f ? title_px / 18.f : 1.f);
    const float line = size * (f->Ascent - f->Descent) / f->FontSize;
    const ImVec2 pos(std::floor(top_left.x + .5f), std::round(top_left.y + (lh * s - line) * .5f));
    dl->AddText(f, size, pos, col, text);
    return f->CalcTextSizeA(size, FLT_MAX, 0.f, text).x;
}

// Kara .pop menus (index.html menu()): #070809 + 1 px #29292D, r4, 4 px padding; 28 px rows padded 8,
// 400 #A6A6A6, hover / selected #29292D + white; h3 500 12/15 #8B8B93 padded 5 8; hr 1 px #29292D with
// 4 px above and below; shortcut keys as 11/13 kbd chips (#17171A + #29292D, r4) 3 apart at the right.
bool kara_pop_begin(const char* id, float w, float s) {
    ImGui::SetNextWindowSize(ImVec2(std::round(w * s), 0.f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.f * s, 5.f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 4.f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.f, s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(7 / 255.f, 8 / 255.f, 9 / 255.f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_Border, rail_theme::border_default);
    const bool open = ImGui::BeginPopup(id, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleColor(2);
    if (!open)
        ImGui::PopStyleVar(4);
    return open;
}
void kara_pop_end() {
    ImGui::EndPopup();
    ImGui::PopStyleVar(4);
}
void kara_pop_header(const char* text, float s) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, 25.f * s));
    rail_kit::PaintText(ImGui::GetWindowDrawList(), rail_kit::Role::BodyMedium, text,
                        ImVec2(p.x + 8.f * s, p.y + 5.f * s), 15.f,
                        rail_theme::U32(rail_theme::text_dim));
}
void kara_pop_sep(float s) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(w, 9.f * s));
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + 4.f * s), ImVec2(p.x + w, p.y + 5.f * s),
                                              rail_theme::U32(rail_theme::border_default));
}
void kara_pop_kbd(ImDrawList* dl, ImVec2 at, float s, const char* key, float& w) {
    const float tw = rail_kit::TextWidth(key, rail_kit::Role::Small);
    w = std::max(18.f, std::ceil(tw) + 12.f);
    const ImVec2 a(std::round(at.x), std::round(at.y));
    const ImVec2 b(a.x + std::round(w * s), a.y + std::round(17.f * s));
    dl->AddRectFilled(a, b, rail_theme::U32(rail_theme::bg_field_soft), 4.f * s);
    dl->AddRect(a, b, rail_theme::U32(rail_theme::border_default), 4.f * s, 0, std::max(1.f, std::round(s)));
    rail_kit::PaintText(dl, rail_kit::Role::Small, key, ImVec2(a.x + (w - tw) * .5f * s, a.y + 2.f * s),
                        13.f, rail_theme::U32(rail_theme::text_primary));
}
// One row: returns true when clicked (and closes the menu). `keys` ends with nullptr.
bool kara_pop_row(const char* id, const char* label, float s, bool enabled = true,
                  bool selected = false, const char* const* keys = nullptr) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const bool clk = ImGui::InvisibleButton(id, ImVec2(w, 28.f * s)) && enabled;
    const bool hov = enabled && ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov || selected)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + 28.f * s), rail_theme::U32(rail_theme::button_default),
                          4.f * s);
    const ImU32 ink = rail_theme::U32(hov || selected ? rail_theme::text_primary : rail_theme::text_muted);
    rail_kit::PaintText(dl, rail_kit::Role::Body, label, ImVec2(p.x + 8.f * s, p.y + 6.5f * s), 15.f,
                        enabled ? ink : fade_u32(ink, .35f));
    if (keys) {
        int n = 0;
        float total = 0.f;
        for (; keys[n]; ++n)
            total += std::max(18.f, std::ceil(rail_kit::TextWidth(keys[n], rail_kit::Role::Small)) + 12.f) +
                     (n ? 3.f : 0.f);
        float x = p.x + w - (8.f + total) * s;
        for (int i = 0; i < n; ++i) {
            float kw = 0.f;
            kara_pop_kbd(dl, ImVec2(x, p.y + 5.5f * s), s, keys[i], kw);
            x += (kw + 3.f) * s;
        }
    }
    if (clk)
        ImGui::CloseCurrentPopup();
    return clk;
}
// A tick row (Kara .pop .tick): 12 px box r4 (#17171A, #666972 rim; ticked #29292D, #5D5D5D rim and a
// white 7x6 tick), 8 px gap, white label. Returns true when toggled; like 0.9.1's menu items the
// click also closes the menu.
bool kara_pop_tick(const char* id, const char* label, bool* v, float s) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const bool clk = ImGui::InvisibleButton(id, ImVec2(w, 28.f * s));
    const bool hov = ImGui::IsItemHovered();
    if (clk)
        *v = !*v;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + 28.f * s), rail_theme::U32(rail_theme::button_default),
                          4.f * s);
    const ImVec2 b0(std::round(p.x + 8.f * s), std::round(p.y + 8.f * s));
    const ImVec2 b1(b0.x + std::round(12.f * s), b0.y + std::round(12.f * s));
    dl->AddRectFilled(b0, b1, rail_theme::U32(*v ? rail_theme::button_default : rail_theme::bg_field_soft),
                      4.f * s);
    // AddRect puts the 1 px line half a pixel in by itself: crisp on whole-pixel corners.
    dl->AddRect(b0, b1, rail_theme::U32(*v ? rail_theme::check_on_rim : rail_theme::check_rim), 4.f * s, 0,
                std::max(1.f, std::round(s)));
    if (*v) {
        const ImVec2 o(b0.x + 2.5f * s, b0.y + 3.f * s);
        const ImVec2 tick[3]{ImVec2(o.x + .35f * s, o.y + 2.35f * s), ImVec2(o.x + 2.35f * s, o.y + 4.35f * s),
                             ImVec2(o.x + 6.35f * s, o.y + .35f * s)};
        dl->AddPolyline(tick, 3, rail_theme::U32(rail_theme::text_primary), ImDrawFlags_None, s);
    }
    rail_kit::PaintText(dl, rail_kit::Role::Body, label, ImVec2(b1.x + 8.f * s, p.y + 6.5f * s), 15.f,
                        rail_theme::U32(rail_theme::text_primary));
    if (clk)
        ImGui::CloseCurrentPopup();
    return clk;
}


void draw_kara_eye(ImDrawList* dl, ImVec2 c, float s, bool open, ImU32 col) {
    const float w = 6.2f * s, h = 3.4f * s;
    if (open) {
        ImVec2 top[7], bot[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            const float x = c.x - w + u * 2.f * w;
            const float y = std::sin(u * 3.14159265f) * h;
            top[i] = ImVec2(x, c.y - y);
            bot[i] = ImVec2(x, c.y + y);
        }
        dl->AddPolyline(top, 7, col, ImDrawFlags_None, 1.25f * s);
        dl->AddPolyline(bot, 7, col, ImDrawFlags_None, 1.25f * s);
        dl->AddCircle(c, 1.9f * s, col, 14, 1.25f * s);
    } else {
        ImVec2 arc[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            const float x = c.x - w + u * 2.f * w;
            const float y = std::sin(u * 3.14159265f) * (2.6f * s);
            arc[i] = ImVec2(x, c.y - 0.6f * s + y);
        }
        dl->AddPolyline(arc, 7, col, ImDrawFlags_None, 1.25f * s);
        dl->AddLine(ImVec2(c.x - 3.6f * s, c.y + 1.4f * s), ImVec2(c.x - 4.8f * s, c.y + 3.2f * s), col, 1.2f * s);
        dl->AddLine(ImVec2(c.x, c.y + 2.0f * s), ImVec2(c.x, c.y + 4.1f * s), col, 1.2f * s);
        dl->AddLine(ImVec2(c.x + 3.6f * s, c.y + 1.4f * s), ImVec2(c.x + 4.8f * s, c.y + 3.2f * s), col, 1.2f * s);
    }
}

void draw_kara_kbd(ImDrawList* dl, ImVec2 pos, float s, const char* key, float& out_w) {
    const float tw = rail_kit::TextWidth(key, rail_kit::Role::Small);
    const float w = std::max(20.f, std::ceil(tw) + 12.f);
    const float h = 20.f;
    const ImVec2 a = pos;
    const ImVec2 b(pos.x + w * s, pos.y + h * s);
    dl->AddRectFilled(a, b, rail_theme::U32(rail_theme::bg_field_soft), 4.f * s);
    dl->AddRect(a, b, IM_COL32(52, 52, 58, 255), 4.f * s, 0, s);
    rail_kit::PaintText(dl, rail_kit::Role::Small, key,
                        ImVec2(a.x + (w - tw) * 0.5f * s, a.y + 3.f * s), 14.f,
                        rail_theme::U32(rail_theme::text_hover));
    out_w = w;
}

void draw_kara_close_x(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const float r = 4.2f * s;
    dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, 1.35f * s);
    dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), col, 1.35f * s);
}

void draw_kara_reset_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    // Kara svg('reset'): two opposing circular arcs with small corner arrowheads.
    const float r = 4.6f * s;
    ImVec2 top_arc[9], bot_arc[9];
    for (int i = 0; i < 9; ++i) {
        const float u = float(i) / 8.f;
        const float a0 = -2.85f + u * 2.55f; // upper-left to right
        const float a1 = 0.28f + u * 2.55f;  // lower-right to left
        top_arc[i] = ImVec2(c.x + std::cos(a0) * r, c.y + std::sin(a0) * r);
        bot_arc[i] = ImVec2(c.x + std::cos(a1) * r, c.y + std::sin(a1) * r);
    }
    dl->AddPolyline(top_arc, 9, col, ImDrawFlags_None, 1.2f * s);
    dl->AddPolyline(bot_arc, 9, col, ImDrawFlags_None, 1.2f * s);
    // Top-left arrowhead
    const ImVec2 tl = top_arc[0];
    dl->AddLine(ImVec2(tl.x, tl.y - 2.6f * s), tl, col, 1.2f * s);
    dl->AddLine(ImVec2(tl.x + 2.6f * s, tl.y), tl, col, 1.2f * s);
    // Bottom-right arrowhead
    const ImVec2 br = bot_arc[0];
    dl->AddLine(ImVec2(br.x, br.y + 2.6f * s), br, col, 1.2f * s);
    dl->AddLine(ImVec2(br.x - 2.6f * s, br.y), br, col, 1.2f * s);
}

void draw_kara_bookmark_flag(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const ImVec2 pts[5]{ImVec2(c.x - 4.5f * s, c.y - 5.5f * s),
                        ImVec2(c.x + 4.5f * s, c.y - 5.5f * s),
                        ImVec2(c.x + 4.5f * s, c.y + 1.5f * s),
                        ImVec2(c.x, c.y + 5.5f * s),
                        ImVec2(c.x - 4.5f * s, c.y + 1.5f * s)};
    dl->AddConvexPolyFilled(pts, 5, col);
}

void draw_kara_range_band(ImDrawList* dl, ImVec2 c, float s, bool on) {
    const ImU32 fill = on ? IM_COL32(47, 92, 183, 155) : IM_COL32(95, 95, 102, 70);
    const ImU32 rim = on ? rail_theme::U32(rail_theme::pin_kill) : IM_COL32(92, 92, 98, 200);
    dl->AddRectFilled(ImVec2(c.x - 12.f * s, c.y - 6.f * s),
                      ImVec2(c.x + 12.f * s, c.y + 6.f * s), fill, 1.f * s);
    dl->AddRectFilled(ImVec2(c.x - 12.f * s, c.y - 6.f * s),
                      ImVec2(c.x - 10.f * s, c.y + 6.f * s), rim);
    dl->AddRectFilled(ImVec2(c.x + 10.f * s, c.y - 6.f * s),
                      ImVec2(c.x + 12.f * s, c.y + 6.f * s), rim);
}

void draw_kara_slider_pic(ImDrawList* dl, ImVec2 c, float s, bool on) {
    const ImU32 track_rim = on ? IM_COL32(74, 74, 80, 255) : IM_COL32(62, 62, 68, 170);
    const ImU32 thumb_fill = on ? IM_COL32(23, 23, 26, 255) : IM_COL32(23, 23, 26, 110);
    const ImU32 thumb_rim = on ? rail_theme::U32(rail_theme::pin_kill) : IM_COL32(92, 92, 98, 200);
    dl->AddRect(ImVec2(c.x - 14.f * s, c.y - 5.f * s), ImVec2(c.x + 14.f * s, c.y + 5.f * s),
                track_rim, 5.f * s, 0, s);
    dl->AddRectFilled(ImVec2(c.x - 8.f * s, c.y - 5.f * s), ImVec2(c.x + 5.f * s, c.y + 5.f * s),
                      thumb_fill, 5.f * s);
    dl->AddRect(ImVec2(c.x - 8.f * s, c.y - 5.f * s), ImVec2(c.x + 5.f * s, c.y + 5.f * s),
                thumb_rim, 5.f * s, 0, s);
}

void draw_kara_vbar_pic(ImDrawList* dl, ImVec2 c, float s, bool on) {
    const ImU32 bar = on ? IM_COL32(52, 52, 58, 255) : IM_COL32(52, 52, 58, 140);
    const ImU32 rim = on ? rail_theme::U32(rail_theme::pin_kill) : IM_COL32(92, 92, 98, 200);
    const ImU32 fill = on ? IM_COL32(23, 23, 26, 255) : IM_COL32(23, 23, 26, 110);
    dl->AddRectFilled(ImVec2(c.x - 2.5f * s, c.y - 8.f * s), ImVec2(c.x + 2.5f * s, c.y + 8.f * s),
                      bar, 2.5f * s);
    dl->AddCircleFilled(ImVec2(c.x, c.y - 5.5f * s), 3.3f * s, fill, 12);
    dl->AddCircle(ImVec2(c.x, c.y - 5.5f * s), 3.3f * s, rim, 12, s);
    dl->AddCircleFilled(ImVec2(c.x, c.y + 5.5f * s), 3.3f * s, fill, 12);
    dl->AddCircle(ImVec2(c.x, c.y + 5.5f * s), 3.3f * s, rim, 12, s);
}

void draw_kara_cam_tag_pic(ImDrawList* dl, ImVec2 c, float s, const char* num, bool on) {
    const ImU32 fill = on ? IM_COL32(23, 23, 26, 255) : IM_COL32(23, 23, 26, 100);
    const ImU32 rim = on ? IM_COL32(93, 93, 93, 255) : IM_COL32(72, 72, 78, 170);
    const ImU32 txt = on ? rail_theme::U32(rail_theme::text_muted) : IM_COL32(92, 92, 98, 200);
    dl->AddRectFilled(ImVec2(c.x - 8.f * s, c.y - 8.f * s), ImVec2(c.x + 8.f * s, c.y + 8.f * s),
                      fill, 3.f * s);
    dl->AddRect(ImVec2(c.x - 8.f * s, c.y - 8.f * s), ImVec2(c.x + 8.f * s, c.y + 8.f * s),
                rim, 3.f * s, 0, s);
    const float tw = rail_kit::TextWidth(num, rail_kit::Role::Small);
    rail_kit::PaintText(dl, rail_kit::Role::Small, num,
                        ImVec2(c.x - tw * 0.5f * s, c.y - 6.5f * s), 13.f, txt);
}

void draw_kara_customise_pic(ImDrawList* dl, ImVec2 c, float s, int part, bool on,
                             const char* speed_lbl, const char* time_lbl) {
    const ImU32 ic = on ? rail_theme::U32(rail_theme::text_hover) : IM_COL32(92, 92, 98, 210);
    const float sw = 1.25f * s;
    switch (part) {
    case kPartSearch: {
        dl->AddCircle(ImVec2(c.x - 1.2f * s, c.y - 1.2f * s), 4.0f * s, ic, 16, sw);
        dl->AddLine(ImVec2(c.x + 1.8f * s, c.y + 1.8f * s),
                    ImVec2(c.x + 5.2f * s, c.y + 5.2f * s), ic, 1.35f * s);
        break;
    }
    case kPartCollab: {
        dl->AddCircle(ImVec2(c.x - 1.8f * s, c.y - 2.6f * s), 2.1f * s, ic, 14, sw);
        ImVec2 sh1[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            const float a = 3.14159265f * (1.f - u);
            sh1[i] = ImVec2(c.x - 1.8f * s + std::cos(a) * 4.2f * s,
                            c.y + 5.2f * s - std::sin(a) * 3.4f * s);
        }
        dl->AddPolyline(sh1, 7, ic, ImDrawFlags_None, sw);
        dl->AddCircle(ImVec2(c.x + 3.0f * s, c.y - 2.1f * s), 1.8f * s, ic, 12, sw);
        ImVec2 sh2[5];
        for (int i = 0; i < 5; ++i) {
            const float u = float(i) / 4.f;
            const float a = 1.55f * (1.f - u);
            sh2[i] = ImVec2(c.x + 2.8f * s + std::cos(a) * 3.6f * s,
                            c.y + 5.2f * s - std::sin(a) * 3.1f * s);
        }
        dl->AddPolyline(sh2, 5, ic, ImDrawFlags_None, sw);
        break;
    }
    case kPartOutliner: { // Kara outliner 18x18 tree hierarchy
        dl->AddLine(ImVec2(c.x - 6.0f * s, c.y - 4.4f * s),
                    ImVec2(c.x + 6.0f * s, c.y - 4.4f * s), ic, sw);
        const ImVec2 tr[3]{ImVec2(c.x - 4.6f * s, c.y - 3.0f * s),
                           ImVec2(c.x - 4.6f * s, c.y + 4.4f * s),
                           ImVec2(c.x - 2.8f * s, c.y + 4.4f * s)};
        dl->AddPolyline(tr, 3, ic, ImDrawFlags_None, sw);
        dl->AddLine(ImVec2(c.x - 4.6f * s, c.y), ImVec2(c.x - 2.8f * s, c.y), ic, sw);
        dl->AddLine(ImVec2(c.x - 1.9f * s, c.y), ImVec2(c.x + 5.55f * s, c.y), ic, sw);
        dl->AddLine(ImVec2(c.x - 1.9f * s, c.y + 4.4f * s),
                    ImVec2(c.x + 6.0f * s, c.y + 4.4f * s), ic, sw);
        break;
    }
    case kPartVTools: { // Kara move3
        dl->AddRect(ImVec2(c.x - 1.5f * s, c.y - 1.5f * s),
                    ImVec2(c.x + 1.5f * s, c.y + 1.5f * s), ic, 0.f, 0, sw);
        const ImVec2 up[3]{ImVec2(c.x - 2.0f * s, c.y - 3.6f * s),
                           ImVec2(c.x, c.y - 5.6f * s),
                           ImVec2(c.x + 2.0f * s, c.y - 3.6f * s)};
        const ImVec2 dn[3]{ImVec2(c.x - 2.0f * s, c.y + 3.6f * s),
                           ImVec2(c.x, c.y + 5.6f * s),
                           ImVec2(c.x + 2.0f * s, c.y + 3.6f * s)};
        const ImVec2 lf[3]{ImVec2(c.x - 3.6f * s, c.y - 2.0f * s),
                           ImVec2(c.x - 5.6f * s, c.y),
                           ImVec2(c.x - 3.6f * s, c.y + 2.0f * s)};
        const ImVec2 rt[3]{ImVec2(c.x + 3.6f * s, c.y - 2.0f * s),
                           ImVec2(c.x + 5.6f * s, c.y),
                           ImVec2(c.x + 3.6f * s, c.y + 2.0f * s)};
        dl->AddPolyline(up, 3, ic, ImDrawFlags_None, sw);
        dl->AddPolyline(dn, 3, ic, ImDrawFlags_None, sw);
        dl->AddPolyline(lf, 3, ic, ImDrawFlags_None, sw);
        dl->AddPolyline(rt, 3, ic, ImDrawFlags_None, sw);
        break;
    }
    case kPartVNav: { // Kara zoom3
        const ImVec2 lc(c.x - 0.8f * s, c.y - 0.8f * s);
        dl->AddCircle(lc, 4.7f * s, ic, 16, sw);
        dl->AddLine(ImVec2(c.x + 2.6f * s, c.y + 2.6f * s),
                    ImVec2(c.x + 5.5f * s, c.y + 5.5f * s), ic, 1.35f * s);
        dl->AddLine(ImVec2(lc.x, lc.y - 2.2f * s), ImVec2(lc.x, lc.y + 2.2f * s), ic, sw);
        dl->AddLine(ImVec2(lc.x - 2.2f * s, lc.y), ImVec2(lc.x + 2.2f * s, lc.y), ic, sw);
        break;
    }
    case kPartVBall: { // Kara v:ball orbit ring + vertical axis
        ImVec2 ell[18];
        for (int i = 0; i < 18; ++i) {
            const float a = float(i) * (6.2831853f / 18.f);
            ell[i] = ImVec2(c.x + std::cos(a) * 7.2f * s, c.y + 1.4f * s + std::sin(a) * 2.8f * s);
        }
        dl->AddPolyline(ell, 18, ic, ImDrawFlags_Closed, sw);
        dl->AddLine(ImVec2(c.x, c.y + 1.4f * s), ImVec2(c.x, c.y - 6.0f * s), ic, sw);
        break;
    }
    case kPartMarks: { // Kara FLAG
        draw_kara_bookmark_flag(dl, c, s, on ? IM_COL32(245, 166, 76, 255) : ic);
        break;
    }
    case kPartCams: { // Kara tag(1)
        draw_kara_cam_tag_pic(dl, c, s, "1", on);
        break;
    }
    case kPartKills: { // Kara pin() + pin(1)
        const ImU32 kcol = on ? rail_theme::U32(rail_theme::pin_kill) : ic;
        const ImU32 dcol = on ? rail_theme::U32(rail_theme::pin_death) : ic;
        const float lx = c.x - 4.5f * s, rx = c.x + 4.5f * s;
        dl->AddLine(ImVec2(lx, c.y - 6.5f * s), ImVec2(lx, c.y + 7.5f * s), kcol, 1.5f * s);
        dl->AddCircleFilled(ImVec2(lx, c.y - 5.5f * s), 2.3f * s, kcol, 12);
        dl->AddLine(ImVec2(rx, c.y - 7.5f * s), ImVec2(rx, c.y + 6.5f * s), dcol, 1.5f * s);
        dl->AddCircleFilled(ImVec2(rx, c.y + 5.5f * s), 2.3f * s, dcol, 12);
        break;
    }
    case kPartPreview: { // Kara .sl zoom bar
        draw_kara_slider_pic(dl, c, s, on);
        break;
    }
    case kPartFights: { // Kara .ft fight cluster chip
        const ImU32 bg = on ? IM_COL32(245, 166, 76, 92) : IM_COL32(100, 100, 108, 55);
        const ImU32 kcol = on ? rail_theme::U32(rail_theme::pin_kill) : ic;
        const ImU32 dcol = on ? rail_theme::U32(rail_theme::pin_death) : ic;
        dl->AddRectFilled(ImVec2(c.x - 11.f * s, c.y - 7.f * s),
                          ImVec2(c.x + 11.f * s, c.y + 7.f * s), bg, 2.f * s);
        dl->AddLine(ImVec2(c.x - 5.5f * s, c.y - 4.f * s), ImVec2(c.x - 5.5f * s, c.y + 4.f * s), kcol, s);
        dl->AddLine(ImVec2(c.x - 0.5f * s, c.y - 4.f * s), ImVec2(c.x - 0.5f * s, c.y + 4.f * s), kcol, s);
        dl->AddLine(ImVec2(c.x + 4.5f * s, c.y - 4.f * s), ImVec2(c.x + 4.5f * s, c.y + 4.f * s), dcol, s);
        break;
    }
    case kPartSide: { // Kara .vb vertical lane height bar
        draw_kara_vbar_pic(dl, c, s, on);
        break;
    }
    case kPartEdit: { // Kara band() In-to-Out loop range
        draw_kara_range_band(dl, c, s, on);
        break;
    }
    case kPartLift: { // Kara svg('lift')
        dl->AddLine(ImVec2(c.x, c.y + 2.5f * s), ImVec2(c.x, c.y - 4.5f * s), ic, sw);
        const ImVec2 arr[3]{ImVec2(c.x - 3.0f * s, c.y - 1.5f * s),
                            ImVec2(c.x, c.y - 4.5f * s),
                            ImVec2(c.x + 3.0f * s, c.y - 1.5f * s)};
        dl->AddPolyline(arr, 3, ic, ImDrawFlags_None, sw);
        const ImVec2 tray[4]{ImVec2(c.x - 5.0f * s, c.y + 2.5f * s),
                             ImVec2(c.x - 5.0f * s, c.y + 4.5f * s),
                             ImVec2(c.x + 5.0f * s, c.y + 4.5f * s),
                             ImVec2(c.x + 5.0f * s, c.y + 2.5f * s)};
        dl->AddPolyline(tray, 4, ic, ImDrawFlags_None, sw);
        break;
    }
    case kPartSpeed: { // Kara S.speed + 'x'
        const char* txt = (speed_lbl && *speed_lbl) ? speed_lbl : "1x";
        const float tw = rail_kit::TextWidth(txt, rail_kit::Role::Small);
        rail_kit::PaintText(dl, rail_kit::Role::Small, txt,
                            ImVec2(c.x - tw * 0.5f * s, c.y - 6.5f * s), 13.f, ic);
        break;
    }
    case kPartReadout: { // Kara '11:20'
        const char* txt = (time_lbl && *time_lbl) ? time_lbl : "11:20";
        const float tw = rail_kit::TextWidth(txt, rail_kit::Role::Small);
        rail_kit::PaintText(dl, rail_kit::Role::Small, txt,
                            ImVec2(c.x - tw * 0.5f * s, c.y - 6.5f * s), 13.f, ic);
        break;
    }
    case kPartResume: { // Kara svg('play', 14, 16, 1.5)
        const ImVec2 tri[3]{ImVec2(c.x - 3.0f * s, c.y - 4.4f * s),
                            ImVec2(c.x + 4.2f * s, c.y),
                            ImVec2(c.x - 3.0f * s, c.y + 4.4f * s)};
        dl->AddPolyline(tri, 3, ic, ImDrawFlags_Closed, 1.4f * s);
        break;
    }
    case kPartCine: { // Kara .go blue pill + play triangle
        const ImU32 bg = on ? rail_theme::U32(rail_theme::accent_default) : IM_COL32(72, 72, 80, 120);
        const ImU32 tri_col = on ? IM_COL32(255, 255, 255, 255) : ic;
        dl->AddRectFilled(ImVec2(c.x - 13.f * s, c.y - 8.f * s),
                          ImVec2(c.x + 13.f * s, c.y + 8.f * s), bg, 3.f * s);
        const ImVec2 tri[3]{ImVec2(c.x - 2.3f * s, c.y - 3.5f * s),
                            ImVec2(c.x + 3.4f * s, c.y),
                            ImVec2(c.x - 2.3f * s, c.y + 3.5f * s)};
        dl->AddPolyline(tri, 3, tri_col, ImDrawFlags_Closed, 1.35f * s);
        break;
    }
    case kPartFov: { // Kara svg('fov') frustum cone + lens arc
        const ImVec2 cone[3]{ImVec2(c.x - 5.5f * s, c.y - 4.5f * s),
                             ImVec2(c.x, c.y + 4.5f * s),
                             ImVec2(c.x + 5.5f * s, c.y - 4.5f * s)};
        dl->AddPolyline(cone, 3, ic, ImDrawFlags_None, sw);
        ImVec2 arc[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            const float x = c.x - 3.0f * s + u * 6.0f * s;
            const float y = c.y - 0.3f * s - std::sin(u * 3.14159265f) * 1.4f * s;
            arc[i] = ImVec2(x, y);
        }
        dl->AddPolyline(arc, 7, ic, ImDrawFlags_None, sw);
        break;
    }
    case kPartPlayer: { // Kara 20x20 rounded avatar badge + person silhouette
        const ImU32 tile = on ? IM_COL32(26, 28, 34, 255) : IM_COL32(24, 24, 28, 120);
        const ImU32 trim = on ? IM_COL32(54, 58, 68, 255) : IM_COL32(62, 62, 68, 140);
        dl->AddRectFilled(ImVec2(c.x - 10.f * s, c.y - 10.f * s),
                          ImVec2(c.x + 10.f * s, c.y + 10.f * s), tile, 3.f * s);
        dl->AddRect(ImVec2(c.x - 10.f * s, c.y - 10.f * s),
                    ImVec2(c.x + 10.f * s, c.y + 10.f * s), trim, 3.f * s, 0, s);
        dl->AddCircle(ImVec2(c.x, c.y - 2.6f * s), 2.3f * s, ic, 14, sw);
        ImVec2 sh[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            const float a = 3.14159265f * (1.f - u);
            sh[i] = ImVec2(c.x + std::cos(a) * 4.2f * s, c.y + 5.6f * s - std::sin(a) * 3.4f * s);
        }
        dl->AddPolyline(sh, 7, ic, ImDrawFlags_None, sw);
        break;
    }
    case kPartCamera: { // Kara svg('video')
        draw_mini_cam_icon(dl, c, s, ic);
        break;
    }
    case kPartSeek: { // Kara svg('seek') arrow to vertical playhead bar
        dl->AddLine(ImVec2(c.x - 5.0f * s, c.y), ImVec2(c.x + 1.5f * s, c.y), ic, sw);
        const ImVec2 head[3]{ImVec2(c.x - 1.0f * s, c.y - 2.5f * s),
                             ImVec2(c.x + 1.5f * s, c.y),
                             ImVec2(c.x - 1.0f * s, c.y + 2.5f * s)};
        dl->AddPolyline(head, 3, ic, ImDrawFlags_None, sw);
        dl->AddLine(ImVec2(c.x + 4.5f * s, c.y - 4.5f * s),
                    ImVec2(c.x + 4.5f * s, c.y + 4.5f * s), ic, sw);
        break;
    }
    case kPartPauseAfter: { // Kara svg('stop', 14, 16, 1.5)
        dl->AddLine(ImVec2(c.x - 2.5f * s, c.y - 4.3f * s),
                    ImVec2(c.x - 2.5f * s, c.y + 4.3f * s), ic, 1.5f * s);
        dl->AddLine(ImVec2(c.x + 2.5f * s, c.y - 4.3f * s),
                    ImVec2(c.x + 2.5f * s, c.y + 4.3f * s), ic, 1.5f * s);
        break;
    }
    case kPartAnimAdd: { // Kara svg('plus')
        dl->AddLine(ImVec2(c.x - 4.5f * s, c.y), ImVec2(c.x + 4.5f * s, c.y), ic, sw);
        dl->AddLine(ImVec2(c.x, c.y - 4.5f * s), ImVec2(c.x, c.y + 4.5f * s), ic, sw);
        break;
    }
    case kPartAnimRec: { // Kara .dot + .dia (Record + key)
        const ImU32 red = on ? IM_COL32(255, 72, 77, 255) : ic;
        dl->AddCircleFilled(ImVec2(c.x - 5.5f * s, c.y), 3.3f * s, red, 14);
        const ImVec2 dpts[4]{ImVec2(c.x + 5.5f * s, c.y - 3.8f * s),
                             ImVec2(c.x + 9.3f * s, c.y),
                             ImVec2(c.x + 5.5f * s, c.y + 3.8f * s),
                             ImVec2(c.x + 1.7f * s, c.y)};
        dl->AddConvexPolyFilled(dpts, 4, on ? IM_COL32(232, 200, 121, 255) : ic);
        break;
    }
    case kPartAnimTools: { // Kara svg('tsel') pointer cursor
        const ImVec2 ptr[4]{ImVec2(c.x - 3.8f * s, c.y - 5.0f * s),
                            ImVec2(c.x - 3.8f * s, c.y + 4.2f * s),
                            ImVec2(c.x - 0.5f * s, c.y + 1.4f * s),
                            ImVec2(c.x + 3.8f * s, c.y + 1.4f * s)};
        dl->AddPolyline(ptr, 4, ic, ImDrawFlags_Closed, sw);
        break;
    }
    case kPartAnimBlend: { // Kara '0.15'
        const char* txt = "0.15";
        const float tw = rail_kit::TextWidth(txt, rail_kit::Role::Small);
        rail_kit::PaintText(dl, rail_kit::Role::Small, txt,
                            ImVec2(c.x - tw * 0.5f * s, c.y - 6.5f * s), 13.f, ic);
        break;
    }
    case kPartAnimOverlays: { // Kara svg('trails') motion arc + dots
        ImVec2 arc[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            arc[i] = ImVec2(c.x - 6.0f * s + u * 12.0f * s,
                            c.y + 3.0f * s - std::sin(u * 3.14159265f) * 6.5f * s);
        }
        dl->AddPolyline(arc, 7, ic, ImDrawFlags_None, sw);
        dl->AddCircleFilled(arc[0], 1.7f * s, ic, 10);
        dl->AddCircleFilled(arc[6], 1.7f * s, ic, 10);
        break;
    }
    case kPartCurveSource: { // Kara svg('video')
        draw_mini_cam_icon(dl, c, s, ic);
        break;
    }
    case kPartCurveNorm: { // Kara svg('norm') normalized wave + top/bottom bounds
        dl->AddLine(ImVec2(c.x - 6.5f * s, c.y - 4.5f * s),
                    ImVec2(c.x + 6.5f * s, c.y - 4.5f * s), IM_COL32(120, 120, 128, 170), s);
        dl->AddLine(ImVec2(c.x - 6.5f * s, c.y + 4.5f * s),
                    ImVec2(c.x + 6.5f * s, c.y + 4.5f * s), IM_COL32(120, 120, 128, 170), s);
        const ImVec2 wv[4]{ImVec2(c.x - 6.0f * s, c.y + 3.0f * s),
                           ImVec2(c.x - 2.0f * s, c.y - 3.5f * s),
                           ImVec2(c.x + 2.0f * s, c.y + 3.5f * s),
                           ImVec2(c.x + 6.0f * s, c.y - 2.5f * s)};
        dl->AddPolyline(wv, 4, ic, ImDrawFlags_None, sw);
        break;
    }
    case kPartCurveFit: { // Kara svg('expand') corner arrows
        const ImVec2 tl[3]{ImVec2(c.x - 5.5f * s, c.y - 1.5f * s),
                           ImVec2(c.x - 5.5f * s, c.y - 4.8f * s),
                           ImVec2(c.x - 2.0f * s, c.y - 4.8f * s)};
        const ImVec2 br[3]{ImVec2(c.x + 5.5f * s, c.y + 1.5f * s),
                           ImVec2(c.x + 5.5f * s, c.y + 4.8f * s),
                           ImVec2(c.x + 2.0f * s, c.y + 4.8f * s)};
        dl->AddPolyline(tl, 3, ic, ImDrawFlags_None, sw);
        dl->AddPolyline(br, 3, ic, ImDrawFlags_None, sw);
        dl->AddLine(ImVec2(c.x - 5.2f * s, c.y - 4.5f * s),
                    ImVec2(c.x - 1.2f * s, c.y - 0.8f * s), ic, sw);
        dl->AddLine(ImVec2(c.x + 5.2f * s, c.y + 4.5f * s),
                    ImVec2(c.x + 1.2f * s, c.y + 0.8f * s), ic, sw);
        break;
    }
    case kPartCurveEase: { // Kara svg('ease') S-curve + gold endpoints
        ImVec2 scv[9];
        for (int i = 0; i < 9; ++i) {
            const float u = float(i) / 8.f;
            const float smooth = u * u * (3.f - 2.f * u);
            scv[i] = ImVec2(c.x - 6.0f * s + u * 12.0f * s, c.y + 4.5f * s - smooth * 9.0f * s);
        }
        dl->AddPolyline(scv, 9, ic, ImDrawFlags_None, sw);
        dl->AddCircleFilled(scv[0], 1.7f * s, on ? IM_COL32(232, 200, 121, 255) : ic, 10);
        dl->AddCircleFilled(scv[8], 1.7f * s, on ? IM_COL32(232, 200, 121, 255) : ic, 10);
        break;
    }
    case kPartCurveUndo: { // Kara svg('undo') curved back arrow
        const ImVec2 head[3]{ImVec2(c.x - 2.0f * s, c.y - 4.8f * s),
                             ImVec2(c.x - 5.5f * s, c.y - 2.0f * s),
                             ImVec2(c.x - 2.0f * s, c.y + 0.8f * s)};
        dl->AddPolyline(head, 3, ic, ImDrawFlags_None, sw);
        const ImVec2 arc[4]{ImVec2(c.x - 5.0f * s, c.y - 2.0f * s),
                            ImVec2(c.x + 2.5f * s, c.y - 2.0f * s),
                            ImVec2(c.x + 5.2f * s, c.y + 1.0f * s),
                            ImVec2(c.x + 2.2f * s, c.y + 4.5f * s)};
        dl->AddPolyline(arc, 4, ic, ImDrawFlags_None, sw);
        break;
    }
    default: {
        dl->AddCircleFilled(c, 3.f * s, ic, 12);
        break;
    }
    }
}

void draw_kara_shortcut_pic(ImDrawList* dl, ImVec2 c, float s, int icon_id) {
    const ImU32 ic = rail_theme::U32(rail_theme::text_hover);
    const float sw = 1.2f * s;
    switch (icon_id) {
    case 0: // play
        draw_transport_glyph(dl, c, s * 0.9f, 2, ic);
        break;
    case 1: // step < >
        draw_transport_glyph(dl, ImVec2(c.x - 4.5f * s, c.y), s * 0.85f, 1, ic);
        draw_transport_glyph(dl, ImVec2(c.x + 4.5f * s, c.y), s * 0.85f, 4, ic);
        break;
    case 2: // prev / next |< >|
        draw_transport_glyph(dl, ImVec2(c.x - 6.0f * s, c.y), s * 0.78f, 0, ic);
        draw_transport_glyph(dl, ImVec2(c.x + 6.0f * s, c.y), s * 0.78f, 5, ic);
        break;
    case 3: // next >|
        draw_transport_glyph(dl, c, s * 0.85f, 5, ic);
        break;
    case 4: { // ruler + playhead
        dl->AddLine(ImVec2(c.x - 11.f * s, c.y + 3.f * s), ImVec2(c.x + 11.f * s, c.y + 3.f * s),
                    IM_COL32(93, 93, 98, 255), s);
        for (int i = -2; i <= 2; ++i)
            dl->AddLine(ImVec2(c.x + i * 4.5f * s, c.y + 3.f * s),
                        ImVec2(c.x + i * 4.5f * s, c.y + (i == 0 ? -1.5f : 0.5f) * s),
                        IM_COL32(130, 130, 138, 255), s);
        dl->AddLine(ImVec2(c.x + 1.5f * s, c.y - 5.5f * s), ImVec2(c.x + 1.5f * s, c.y + 5.f * s),
                    IM_COL32(255, 255, 255, 255), 1.3f * s);
        break;
    }
    case 5: // camera chip [2]
        draw_kara_cam_tag_pic(dl, c, s * 0.92f, "2", true);
        break;
    case 6: { // ruler ticks
        dl->AddLine(ImVec2(c.x - 11.f * s, c.y + 3.f * s), ImVec2(c.x + 11.f * s, c.y + 3.f * s),
                    IM_COL32(110, 110, 118, 255), s);
        for (int i = -2; i <= 2; ++i)
            dl->AddLine(ImVec2(c.x + i * 4.5f * s, c.y + 3.f * s),
                        ImVec2(c.x + i * 4.5f * s, c.y - (i % 2 == 0 ? 2.5f : 0.f) * s),
                        ic, s);
        break;
    }
    case 7: // side bar .vb
        draw_kara_vbar_pic(dl, c, s * 0.9f, true);
        break;
    case 8: // bar box (move/dock)
        dl->AddRect(ImVec2(c.x - 10.f * s, c.y - 5.f * s), ImVec2(c.x + 10.f * s, c.y + 5.f * s),
                    ic, 2.f * s, 0, s);
        dl->AddLine(ImVec2(c.x - 6.f * s, c.y + 2.f * s), ImVec2(c.x + 6.f * s, c.y + 2.f * s),
                    IM_COL32(120, 120, 128, 255), s);
        break;
    case 9: // eye (see through)
        draw_kara_eye(dl, c, s * 0.9f, true, ic);
        break;
    case 10: // In / Out band
        draw_kara_range_band(dl, c, s * 0.9f, true);
        break;
    case 11: // bookmark flag
        draw_kara_bookmark_flag(dl, c, s * 0.9f, IM_COL32(245, 166, 76, 255));
        break;
    case 12: // loop
        draw_transport_glyph(dl, c, s * 0.9f, 6, ic);
        break;
    case 13: // cleared band (dim)
        draw_kara_range_band(dl, c, s * 0.9f, false);
        break;
    case 14: // search magnifier
        draw_kara_customise_pic(dl, c, s * 0.9f, kPartSearch, true, "", "");
        break;
    case 15: { // fold chevron v
        const ImVec2 ch[3]{ImVec2(c.x - 4.f * s, c.y - 2.f * s),
                           ImVec2(c.x, c.y + 2.5f * s),
                           ImVec2(c.x + 4.f * s, c.y - 2.f * s)};
        dl->AddPolyline(ch, 3, ic, ImDrawFlags_None, 1.35f * s);
        break;
    }
    case 16: { // key diamond (amber/coral)
        const ImVec2 d[4]{ImVec2(c.x, c.y - 4.5f * s), ImVec2(c.x + 4.5f * s, c.y),
                          ImVec2(c.x, c.y + 4.5f * s), ImVec2(c.x - 4.5f * s, c.y)};
        dl->AddConvexPolyFilled(d, 4, IM_COL32(232, 180, 74, 255));
        break;
    }
    case 17: // bezier handle circle
        dl->AddLine(ImVec2(c.x - 8.f * s, c.y + 3.f * s), ImVec2(c.x + 5.f * s, c.y - 3.f * s),
                    IM_COL32(242, 193, 78, 220), sw);
        dl->AddCircleFilled(ImVec2(c.x + 5.f * s, c.y - 3.f * s), 3.0f * s,
                            IM_COL32(242, 193, 78, 255), 12);
        dl->AddCircle(ImVec2(c.x + 5.f * s, c.y - 3.f * s), 3.0f * s,
                      IM_COL32(255, 255, 255, 255), 12, s);
        break;
    case 18: { // curve ease S
        ImVec2 pts[9];
        for (int i = 0; i < 9; ++i) {
            const float u = float(i) / 8.f;
            const float e = u * u * (3.f - 2.f * u);
            pts[i] = ImVec2(c.x - 7.f * s + u * 14.f * s, c.y + 4.5f * s - e * 9.f * s);
        }
        dl->AddPolyline(pts, 9, ic, ImDrawFlags_None, 1.35f * s);
        break;
    }
    case 19: { // expand corners
        const float r = 4.5f * s;
        dl->AddLine(ImVec2(c.x + 1.f * s, c.y - r), ImVec2(c.x + r, c.y - r), ic, sw);
        dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x + r, c.y - 1.f * s), ic, sw);
        dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x + 1.f * s, c.y - 1.f * s), ic, sw);
        dl->AddLine(ImVec2(c.x - 1.f * s, c.y + r), ImVec2(c.x - r, c.y + r), ic, sw);
        dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x - r, c.y + 1.f * s), ic, sw);
        dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x - 1.f * s, c.y + 1.f * s), ic, sw);
        break;
    }
    case 20: // normalize lines + vertical double arrow
        dl->AddLine(ImVec2(c.x - 6.f * s, c.y - 5.f * s), ImVec2(c.x + 6.f * s, c.y - 5.f * s), ic, sw);
        dl->AddLine(ImVec2(c.x - 6.f * s, c.y + 5.f * s), ImVec2(c.x + 6.f * s, c.y + 5.f * s), ic, sw);
        dl->AddLine(ImVec2(c.x, c.y - 3.f * s), ImVec2(c.x, c.y + 3.f * s), ic, sw);
        break;
    case 21: // bin / delete
        dl->AddLine(ImVec2(c.x - 4.5f * s, c.y - 3.5f * s), ImVec2(c.x + 4.5f * s, c.y - 3.5f * s), ic, sw);
        dl->AddRect(ImVec2(c.x - 3.5f * s, c.y - 3.5f * s), ImVec2(c.x + 3.5f * s, c.y + 4.5f * s),
                    ic, 0.f, 0, sw);
        break;
    case 22: // undo
        draw_kara_reset_icon(dl, c, s * 0.9f, ic);
        break;
    case 23: // clip pill
        dl->AddRectFilled(ImVec2(c.x - 10.f * s, c.y - 4.5f * s), ImVec2(c.x + 10.f * s, c.y + 4.5f * s),
                          IM_COL32(41, 41, 45, 255), 2.f * s);
        dl->AddRect(ImVec2(c.x - 10.f * s, c.y - 4.5f * s), ImVec2(c.x + 10.f * s, c.y + 4.5f * s),
                    IM_COL32(93, 93, 93, 255), 2.f * s, 0, s);
        break;
    case 24: // move3 gizmo
        draw_kara_customise_pic(dl, c, s * 0.9f, kPartVTools, true, "", "");
        break;
    case 25: // camera
        draw_mini_cam_icon(dl, c, s * 0.9f, ic);
        break;
    case 26: { // padlock
        dl->AddRect(ImVec2(c.x - 3.8f * s, c.y - 0.5f * s), ImVec2(c.x + 3.8f * s, c.y + 5.f * s),
                    ic, 1.2f * s, 0, sw);
        ImVec2 sh[7];
        for (int i = 0; i < 7; ++i) {
            const float u = float(i) / 6.f;
            const float a = 3.14159265f * (1.f - u);
            sh[i] = ImVec2(c.x + std::cos(a) * 2.2f * s, c.y - 0.5f * s - std::sin(a) * 3.4f * s);
        }
        dl->AddPolyline(sh, 7, ic, ImDrawFlags_None, sw);
        break;
    }
    case 27: // plus
        dl->AddLine(ImVec2(c.x, c.y - 4.f * s), ImVec2(c.x, c.y + 4.f * s), ic, 1.35f * s);
        dl->AddLine(ImVec2(c.x - 4.f * s, c.y), ImVec2(c.x + 4.f * s, c.y), ic, 1.35f * s);
        break;
    case 28: // orbit ring
        draw_kara_customise_pic(dl, c, s * 0.9f, kPartVBall, true, "", "");
        break;
    case 29: // grid diamond
        dl->AddQuad(ImVec2(c.x, c.y - 3.8f * s), ImVec2(c.x + 6.5f * s, c.y),
                    ImVec2(c.x, c.y + 3.8f * s), ImVec2(c.x - 6.5f * s, c.y), ic, sw);
        break;
    // Kara's Shortcuts .pic pictures, 1:1 (her 16-unit icons drawn 14 px, stroke 1.2; 5 px apart).
    case 30:   // ic('back','fwd'): two chevrons
    case 31: { // ic('next'): skip to next
        auto chevron_or_next = [&](float left, const ImVec2* pts, int n, bool closed) {
            ImVec2 q[4];
            for (int i = 0; i < n; ++i)
                q[i] = ImVec2(left + pts[i].x * 14.f / 16.f * s, c.y + (pts[i].y - 8.f) * 14.f / 16.f * s);
            dl->AddPolyline(q, n, ic, closed ? ImDrawFlags_Closed : ImDrawFlags_None, 1.2f * 14.f / 16.f * s);
        };
        if (icon_id == 30) {
            static const ImVec2 kBack[3]{{9.5f, 4.5f}, {6.f, 8.f}, {9.5f, 11.5f}};
            static const ImVec2 kFwd[3]{{6.5f, 4.5f}, {10.f, 8.f}, {6.5f, 11.5f}};
            chevron_or_next(c.x - 16.5f * s, kBack, 3, false);
            chevron_or_next(c.x + 2.5f * s, kFwd, 3, false);
        } else {
            static const ImVec2 kBar[2]{{12.5f, 3.5f}, {12.5f, 12.5f}};
            static const ImVec2 kTri[3]{{3.5f, 3.75f}, {10.f, 8.f}, {3.5f, 12.25f}};
            chevron_or_next(c.x - 7.f * s, kBar, 2, false);
            chevron_or_next(c.x - 7.f * s, kTri, 3, true);
        }
        break;
    }
    case 32:   // em('rlr'): a 34 x 12 ruler swatch, #242428, #8B8B93 ticks every 6 px
    case 33: { // em('rlr at'): the same with the white playhead (6 x 4 cap, 2 px stem)
        const float l = std::round(c.x - 17.f * s), tp = std::round(c.y - 6.f * s);
        const float u = std::max(1.f, std::round(s));
        dl->AddRectFilled(ImVec2(l, tp), ImVec2(l + std::round(34.f * s), tp + std::round(12.f * s)),
                          IM_COL32(36, 36, 40, 255), s);
        for (float x = 2.f; x < 34.f; x += 6.f)
            dl->AddRectFilled(ImVec2(l + std::round(x * s), tp + std::round(7.f * s)),
                              ImVec2(l + std::round(x * s) + u, tp + std::round(12.f * s)),
                              IM_COL32(139, 139, 147, 255));
        if (icon_id == 33) {
            const ImU32 w = IM_COL32(255, 255, 255, 255);
            dl->AddRectFilled(ImVec2(l + std::round(13.f * s), tp - std::round(3.f * s)),
                              ImVec2(l + std::round(19.f * s), tp + std::round(1.f * s)), w);
            dl->AddRectFilled(ImVec2(l + std::round(15.f * s), tp - std::round(3.f * s)),
                              ImVec2(l + std::round(17.f * s), tp + std::round(15.f * s)), w);
        }
        break;
    }
    case 34: { // svg('plus',12,16,1.4) + FLAG: a 12 px plus, 5 px, then the 10 x 12 mark flag
        const float u = 12.f / 16.f * s, l = c.x - 13.5f * s;
        dl->AddLine(ImVec2(l + 8.f * u, c.y + (3.5f - 8.f) * u), ImVec2(l + 8.f * u, c.y + (12.5f - 8.f) * u), ic,
                    1.4f * u);
        dl->AddLine(ImVec2(l + 3.5f * u, c.y), ImVec2(l + 12.5f * u, c.y), ic, 1.4f * u);
        const std::uint32_t rgb = ::demo_workspace_wire::kMarkerRgb[0];
        const ImU32 mcol = IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);
        const float fl = c.x + 3.5f * s, ft = c.y - 6.f * s;
        const ImVec2 flag[5]{ImVec2(fl, ft), ImVec2(fl + 10.f * s, ft), ImVec2(fl + 10.f * s, ft + 8.f * s),
                             ImVec2(fl + 5.f * s, ft + 12.f * s), ImVec2(fl, ft + 8.f * s)};
        dl->AddConvexPolyFilled(flag, 5, mcol);
        break;
    }
    case 35: { // gp + gp: two 3 x 14 #D4D4D8 grips, 14 px apart
        const float tp = std::round(c.y - 7.f * s), bt = tp + std::round(14.f * s);
        const float l = std::round(c.x - 10.f * s), r = std::round(c.x + 7.f * s), w = std::round(3.f * s);
        dl->AddRectFilled(ImVec2(l, tp), ImVec2(l + w, bt), ic, s);
        dl->AddRectFilled(ImVec2(r, tp), ImVec2(r + w, bt), ic, s);
        break;
    }
    case 36:   // band('one'): the 24 x 12 In..Out band with a 3 px grip on its right
    case 37:   // band(): with 2 px grips on both sides
    case 38: { // old(band()): the full band at 35 %
        const float a = icon_id == 38 ? .35f : 1.f;
        auto fa = [&](ImU32 col) {
            return (col & ~IM_COL32_A_MASK) |
                   (ImU32(float((col >> IM_COL32_A_SHIFT) & 0xFF) * a + .5f) << IM_COL32_A_SHIFT);
        };
        const float l = std::round(c.x - 12.f * s), tp = std::round(c.y - 6.f * s);
        const float r = l + std::round(24.f * s), bt = tp + std::round(12.f * s);
        dl->AddRectFilled(ImVec2(l, tp), ImVec2(r, bt), fa(IM_COL32(47, 92, 183, 153)), s);
        const ImU32 grip = fa(ic);
        if (icon_id == 36) {
            dl->AddRectFilled(ImVec2(r - std::round(3.f * s), tp), ImVec2(r, bt), grip, s,
                              ImDrawFlags_RoundCornersRight);
        } else {
            dl->AddRectFilled(ImVec2(l, tp), ImVec2(l + std::round(2.f * s), bt), grip, s,
                              ImDrawFlags_RoundCornersLeft);
            dl->AddRectFilled(ImVec2(r - std::round(2.f * s), tp), ImVec2(r, bt), grip, s,
                              ImDrawFlags_RoundCornersRight);
        }
        break;
    }
    case 39:   // em('bx'): the bar as a 26 x 9 box, 1 px #A6A6A6, r2
    case 40: { // em('bx dk'): the same filled #34343A, sitting 3 px off the picture's bottom
        const float l = std::round(c.x - 13.f * s);
        const float tp = icon_id == 40 ? std::round(c.y) : std::round(c.y - 4.5f * s);
        const ImVec2 a(l, tp), b(l + std::round(26.f * s), tp + std::round(9.f * s));
        if (icon_id == 40)
            dl->AddRectFilled(a, b, IM_COL32(52, 52, 58, 255), 2.f * s);
        dl->AddRect(a, b, rail_theme::U32(rail_theme::text_muted), 2.f * s, 0, std::max(1.f, std::round(s)));
        break;
    }
    default:
        dl->AddCircleFilled(c, 2.5f * s, ic, 10);
        break;
    }
}
}  // namespace

// The Replay readout's "type a time or tick" (Kara's #read). A time is h:mm:ss or mm:ss (the
// fields after the first under 60, the last may have decimals) or seconds written with a decimal
// point or an "s" ("680.5", "680 s"); it becomes the tick at `rate` ticks per second, the same
// tick / rate the readout shows. A plain whole number is a tick, as in 0.9.1. Spaces around the
// text are ignored; anything else (signs, letters, empty) is refused.
bool parse_replay_readout_tick(const char* text, double rate, std::int64_t* out_tick) {
    if (!text || !out_tick)
        return false;
    while (*text == ' ' || *text == '\t')
        ++text;
    std::size_t len = std::strlen(text);
    while (len && (text[len - 1] == ' ' || text[len - 1] == '\t'))
        --len;
    if (!len || len >= 64)
        return false;
    char buf[64];
    std::memcpy(buf, text, len);
    buf[len] = '\0';
    bool seconds_unit = false;
    if (buf[len - 1] == 's' || buf[len - 1] == 'S') {
        seconds_unit = true;
        buf[--len] = '\0';
        while (len && buf[len - 1] == ' ')
            buf[--len] = '\0';
        if (!len)
            return false;
    }
    // Split into up to three ':' fields of digits (a '.' allowed only in the last one).
    double fields[3]{};
    int count = 0;
    bool decimal = false;
    const char* p = buf;
    while (true) {
        if (count == 3)
            return false;
        const char* start = p;
        bool dot = false, digits = false;
        while (*p && *p != ':') {
            if (*p >= '0' && *p <= '9')
                digits = true;
            else if (*p == '.' && !dot)
                dot = true;
            else
                return false;
            ++p;
        }
        if (!digits)
            return false;
        char field[32];
        const std::size_t flen = std::size_t(p - start);
        if (flen >= sizeof(field))
            return false;
        std::memcpy(field, start, flen);
        field[flen] = '\0';
        fields[count++] = std::strtod(field, nullptr);
        decimal |= dot;
        if (!*p)
            break;
        if (dot)
            return false; // a decimal point only in the last field
        ++p;
    }
    if (count == 1 && !decimal && !seconds_unit) {
        // 0.9.1: a whole tick.
        if (!(fields[0] < 9.0e18))
            return false;
        *out_tick = static_cast<std::int64_t>(fields[0]);
        return true;
    }
    if (count > 1 && seconds_unit)
        return false;
    for (int i = 1; i < count; ++i)
        if (!(fields[i] < 60.0))
            return false;
    if (!std::isfinite(rate) || rate <= 0.0)
        return false;
    double seconds = 0.0;
    for (int i = 0; i < count; ++i)
        seconds = seconds * 60.0 + fields[i];
    const double tick = std::round(seconds * rate);
    if (!std::isfinite(tick) || tick < 0.0 || tick >= 9.0e18)
        return false;
    *out_tick = static_cast<std::int64_t>(tick);
    return true;
}

// 190 px docked at 32 px lane height (scales dynamically with bar_lane_h 24..64);
// 45 px when collapsed to the top #tab bar; 341 px in Curves; resizable in Anim.
float OverlayPanel::docked_transport_height(const EditorSnapshot& state) const {
    return docked_transport_height(state, panel_scale);
}
float OverlayPanel::docked_transport_height(const EditorSnapshot& state, float s) const {
    if (anim_whisper_ && !(curve_view_ && curve_fullscreen_))
        return 48 * s;
    if (rail_design_ && rail_design_->bar_collapsed &&
        (!rail_design_->bar_fold_spring.initialized || rail_design_->bar_fold_spring.value > 0.98f) &&
        !(curve_view_ && curve_fullscreen_))
        return 45 * s;
    if (anim_view_)
        return anim_dock_height() * s;
    (void)state;
    if (!curve_view_)
        return replay_bar_card_height(rail_design_.get()) * s;
    return 341 * s;
}
// The bottom dock as the scene viewport refuses it (8 px margin all round), at
// the viewport's layout scale: clicks, drags and the wheel over it never reach
// the 3D scene behind, whatever its mode or height.
ImVec4 OverlayPanel::scene_transport_guard(const EditorSnapshot& state, ImVec2 display,
                                           float scale) const {
    if (curve_view_ && curve_fullscreen_) {
        const float margin = 12 * scale;
        return ImVec4(0.0f, 0.0f, display.x, display.y - 0.0f * margin);
    }
    if (anim_whisper_) {
        // The Whisper Bar always sits centred at the bottom regardless of any
        // prior drag offset on the full dock.
        const float width = std::min(880.0f * scale, display.x - 24.0f * scale);
        const float height = 40.0f * scale;
        const float x0 = (display.x - width) * .5f;
        const float top = display.y - height - 10.0f * scale;
        return ImVec4(x0 - 8 * scale, top - 8 * scale, x0 + width + 8 * scale,
                      top + height + 8 * scale);
    }
    const bool collapsed = rail_design_ && rail_design_->bar_collapsed;
    const float height = docked_transport_height(state, scale);
    const float tab_h = collapsed ? 0.f : 44.f * scale;
    const float width = (collapsed && rail_design_->tab_w_spring.initialized)
                            ? rail_design_->tab_w_spring.value * scale
                            : 1120 * scale;
    const float base_left = (display.x - 1120 * scale) * .5f;
    const float x0 = base_left + rail_bar_offset_.x;
    const float bottom =
        display.y - bar_dock_gap(studio_layout_active(state)) * scale + rail_bar_offset_.y;
    const float top = bottom - height - tab_h;
    return ImVec4(x0 - 8 * scale, top - 8 * scale, x0 + width + 8 * scale, bottom + 8 * scale);
}
float OverlayPanel::rail_bottom_dock_top(const EditorSnapshot& state, ImVec2 display,
                                         float scale) const {
    if (curve_view_ && curve_fullscreen_)
        return display.y;
    if (anim_whisper_)
        return display.y - (40.0f + 10.0f) * scale;
    const bool collapsed = rail_design_ && rail_design_->bar_collapsed;
    const float tab_h = collapsed ? 0.f : 44.f * scale;
    const float dock_gap = bar_dock_gap(studio_layout_active(state));
    const float docked_top =
        display.y - docked_transport_height(state, scale) - dock_gap * scale - tab_h;
    // Floating/dragging the bottom bar upward off its dock should never squash
    // open Stage side drawers; only downward offsets adjust the bottom ceiling.
    const float clamped_offset =
        std::clamp(rail_bar_offset_.y, 0.f, std::max(8.f, dock_gap - kBarEdgeGap) * scale);
    return docked_top + clamped_offset;
}
void OverlayPanel::draw_kara_transport(const EditorSnapshot& state) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    namespace f = rail_fields;
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    sync_stage(state);
    // Stage: a live map with no replay; replay-only controls are omitted.
    const bool stage = state.stage;
    EditorCameraList list{};
    const bool have_list = editor_camera_list(list) && list.total == state.camera_count;
    EditorLiteReplayInfo info{};
    const bool have_info = editor_lite_replay_info(info);
    EditorReplayEvents events{};
    const bool have_events = editor_replay_events(events),
               kills_ready = have_events && events.status == 2;
    const auto recording = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(recording.state);
    // B-12 replay loop region and bookmarks: only while a replay workspace is
    // published (never in a Stage).
    loop_items_ = 0;
    for (auto& rect : loop_rects_)
        rect = ImVec4();
    loop_ws_ = stage ? nullptr : editor_demo_workspace_snapshot();
    if (loop_ws_ && !loop_ws_->available())
        loop_ws_.reset();
    if (!loop_ws_)
        loop_drag_ = 0;
    // A new replay session drops the Anim dock's playback and scrub.
    if (const auto graph = visualization_snapshot()) {
        if (graph->session_id() != anim_session_) {
            if (anim_session_)
                stop_anim_transport();
            anim_session_ = graph->session_id();
        }
    }
    if (locked)
        stop_anim_audio_sync();
    const bool curves_full = curve_view_ && curve_fullscreen_;
    if (anim_whisper_ && !curves_full) {
        stop_anim_audio_sync();
        draw_studio_whisper(state);
        return;
    }
    const float full_margin = std::round(12 * s);
    const float width = std::round(
        curves_full ? std::max(640 * s, io.DisplaySize.x - 2 * full_margin) : 1120 * s);
    // Smooth fold spring (0 = expanded, 1 = folded down to just the #tab pill).
    if (!d.bar_fold_spring.initialized)
        d.bar_fold_spring.snap(d.bar_collapsed ? 1.f : 0.f);
    const float fold_target = (d.bar_collapsed && !curves_full) ? 1.f : 0.f;
    if (d.bar_fold_spring.target != fold_target) {
        d.bar_fold_spring.set(fold_target);
        d.bar_fold_spring.kick(0.25f, fold_target > 0.5f ? 24.17f : 18.48f);
    }
    d.bar_fold_spring.step(io.DeltaTime, fold_target > 0.5f ? 24.17f : 18.48f, reduced_motion_);
    const float fold_t = std::clamp(d.bar_fold_spring.value, 0.f, 1.f);
    const bool fold_hidden = fold_t > 0.99f;
    const float target_design_h =
        curves_full ? std::max(341.f, (io.DisplaySize.y - 2 * full_margin) / s)
        : anim_view_ ? anim_dock_height()
        : curve_view_ ? 341.f
                      : replay_bar_card_height(&d);
    if (!d.bar_height_spring.initialized || curves_full || d.bar_side_dragging ||
        anim_.drag != 0 || (anim_view_ && (anim_.user_resized || anim_.drawer_h > 0.01f))) {
        d.bar_height_spring.snap(target_design_h);
    } else {
        if (std::abs(d.bar_height_spring.target - target_design_h) > 0.5f) {
            d.bar_height_spring.set(target_design_h);
            d.bar_height_spring.kick(0.25f, 28.56f);
        }
        d.bar_height_spring.step(io.DeltaTime, 28.56f, reduced_motion_, true, 0.25f, 1.0f);
    }
    const float height = std::round(d.bar_height_spring.value * s);
    const float tab_h = std::round(45.f * s);
    const float stroke = std::max(1.5f, 1.5f * s);
    const float half_stroke = stroke * 0.5f;
    auto kara_stroke_rect = [](ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 col, float r,
                               ImDrawFlags corners, float thick) {
        const float h = thick * 0.5f;
        draw->PathClear();
        draw->PathRect(ImVec2(a.x + h, a.y + h), ImVec2(b.x - h, b.y - h),
                       std::max(0.f, r - h), corners);
        draw->PathStroke(col, ImDrawFlags_Closed, thick);
    };
    // Escape closes Customise / Shortcuts panels before anything else.
    if ((d.customise_open || d.shortcuts_open) && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        d.customise_open = false;
        d.shortcuts_open = false;
        d.customise_hover_part = -1;
    }

    // Track per-part bounding boxes in screen space for Customise hover #ring.
    // Past the Customise parts: the single buttons and timeline areas a Shortcuts row points at
    // (Kara's #keys [data-h] rows light them with the same #ring).
    enum : int {
        kHiPlay = kPartCount,
        kHiBack,
        kHiNext,
        kHiLoop,
        kHiAdd,
        kHiSetIn,
        kHiRuler,
        kHiTime,
        kHiRange,
        kHiCount
    };
    ImVec4 part_rects[kHiCount]{};
    auto record_part = [&](int part, ImVec2 mn, ImVec2 mx) {
        if (part >= 0 && part < kHiCount)
            part_rects[part] = ImVec4(mn.x, mn.y, mx.x, mx.y);
    };

    unsigned outliner_count = 0;
    if (const auto scene_snap = editor_scene_sandbox_snapshot())
        outliner_count = std::min<unsigned>(scene_snap->count, scene_sandbox::kMaxItems);
    char outliner_badge[16]{};
    std::snprintf(outliner_badge, sizeof(outliner_badge), "%u", outliner_count);
    const float outliner_badge_w =
        std::max(22.f, std::ceil(k::TextWidth(outliner_badge, k::Role::Small)) + 10.f);
    // Kara .tool: 18 px icon, 3 px gap, 500 12 #A6A6A6 label (Outliner + its 5 px .count), 12 apart.
    auto tab_tool_w = [](const char* lbl) -> float {
        return 18.f + 3.f + std::ceil(k::TextWidth(lbl, k::Role::BodyMedium));
    };
    const float w_search = tab_tool_w("Search");
    const float w_collab = tab_tool_w("Collab");
    const float w_outliner = tab_tool_w("Outliner") + 5.f + outliner_badge_w;
    const float w_customise = tab_tool_w("Customise");
    const bool show_search = part_visible(d.bar_hidden_mask, kPartSearch);
    const bool show_collab = part_visible(d.bar_hidden_mask, kPartCollab);
    const bool show_outliner = part_visible(d.bar_hidden_mask, kPartOutliner);
    // Kara #4: keep all three mode pills (Replay | Curves | Anim) in both Replay and Stage modes.
    const int mode_count = 3;
    const float modes_w = mode_count * 72.f + (mode_count - 1) * 2.f + 6.f;
    // Kara #bar.low keeps ALL mode tabs + tab tools (Search, Collab, Outliner, Customise) +
    // flipped chevron; left padding animates 18.5 -> 6.25 px (symmetric around 34 px mode pill).
    // Kara #tab: 1.5 border + 18, the modes, a 1 px divider 13 after, the tools, #fold 5 after them
    // (28, margin-right -6), 10 padding + 1.5 border: 548.6 px with Search, Collab and Outliner.
    const float pill_x = 19.5f * (1.f - fold_t) + 6.25f * fold_t;
    float target_content_w = pill_x + modes_w + 13.f + 1.f;
    if (show_search)
        target_content_w += 12.f + w_search;
    if (show_collab)
        target_content_w += 12.f + w_collab;
    if (show_outliner)
        target_content_w += 12.f + w_outliner;
    target_content_w += 12.f + w_customise; // Customise (always visible so Minimal never strands user)
    target_content_w += 5.f + 28.f + 5.5f + 4.f * fold_t; // #fold
    if (!d.tab_w_spring.initialized)
        d.tab_w_spring.snap(target_content_w);
    else {
        d.tab_w_spring.set(target_content_w);
        d.tab_w_spring.step(io.DeltaTime, 20.f, reduced_motion_, true, 0.25f, 1.0f);
    }
    const float content_w = d.tab_w_spring.value;
    const float tab_total_w = std::round(content_w * s);
    const bool round_all = fold_t > 0.65f;

    const float left = (io.DisplaySize.x - width) * .5f;
    // Collapsed (.low): clamp against #tab's actual width & height so it can be dragged
    // cleanly all the way to the right, left, top, and bottom edges (Kara 12-18 fix).
    const float vis_w = d.bar_collapsed ? tab_total_w : width;
    float min_off_x = 8.f * s - left;
    float max_off_x = io.DisplaySize.x - 8.f * s - vis_w - left;
    if (max_off_x < min_off_x) {
        const float mid = (min_off_x + max_off_x) * 0.5f;
        min_off_x = max_off_x = mid;
    }
    // Up to 8 px under the screen's top edge; down to kBarEdgeGap above its bottom edge (docked at
    // kBarDockGap).
    const float dock_gap = bar_dock_gap(studio_layout_active(state));
    const float min_off_y =
        d.bar_collapsed
            ? -std::max(0.f, io.DisplaySize.y - tab_h - (8.f + dock_gap) * s - studio_strip_reserve_)
            : -std::max(0.f, io.DisplaySize.y - height - (8.f + dock_gap) * s - tab_h -
                                 studio_strip_reserve_);
    const float max_off_y = (dock_gap - kBarEdgeGap) * s;
    const float center_off_x =
        std::clamp((io.DisplaySize.x - vis_w) * 0.5f - left, min_off_x, max_off_x);
    if (!curves_full) {
        rail_bar_offset_.x = std::clamp(rail_bar_offset_.x, min_off_x, max_off_x);
        rail_bar_offset_.y = std::clamp(rail_bar_offset_.y, min_off_y, max_off_y);
    }
    const float fold_shift = fold_t * (height + 2.f * s);
    const ImVec2 card_pos =
        curves_full
            ? ImVec2(full_margin, full_margin)
            : ImVec2(std::round(left + rail_bar_offset_.x),
                     std::round(io.DisplaySize.y - height - dock_gap * s + rail_bar_offset_.y +
                                fold_shift));
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse |
                       ImGuiWindowFlags_NoBringToFrontOnFocus;
    bool bar_dragging_this_frame = false;
    auto update_bar_drag = [&]() {
        bar_dragging_this_frame = true;
        if (!d.bar_drag_active) {
            d.bar_drag_active = true;
            d.bar_drag_raw_offset = rail_bar_offset_;
        }
        d.bar_drag_raw_offset.x += io.MouseDelta.x;
        d.bar_drag_raw_offset.y += io.MouseDelta.y;
        float nx = std::clamp(d.bar_drag_raw_offset.x, min_off_x, max_off_x);
        const float ny = std::clamp(d.bar_drag_raw_offset.y, min_off_y, max_off_y);
        if (std::abs(nx - center_off_x) < 18.f * s)
            nx = center_off_x;
        rail_bar_offset_ = ImVec2(nx, ny);
    };

    const float card_alpha = std::clamp(1.f - fold_t * 1.45f, 0.f, 1.f);
    if (!fold_hidden) {
    ImGui::SetNextWindowPos(card_pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        curve_view_ ? ImVec2(17 * s, 17 * s) : ImVec2());
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * card_alpha);
    ImGui::Begin("##lite-timeline", nullptr,
                 flags | (fold_t > 0.1f ? ImGuiWindowFlags_NoInputs : ImGuiWindowFlags_None));
    ImGui::SetWindowFontScale(s / rail_font_dpi_);
    const auto o = ImGui::GetWindowPos();
    auto* dl = ImGui::GetWindowDrawList();
    const ImDrawFlags card_corners =
        curves_full ? ImDrawFlags_RoundCornersAll
                    : (ImDrawFlags_RoundCornersTopRight | ImDrawFlags_RoundCornersBottom);
    dl->AddRectFilled(o, ImVec2(o.x + width, o.y + height), t::U32(t::bg_surface), 6 * s,
                      card_corners);
    if (rail_background_) {
        // Crop past the baked PNG border + rounded corners inside replay_bar_bg.png
        // (2240x376) so only the subtle centered emblem watermark renders inside #card.
        constexpr float kBgCropU = 16.f / 2240.f;
        constexpr float kBgCropV = 12.f / 376.f;
        dl->AddImageRounded(rail_background_, ImVec2(o.x + stroke, o.y + stroke),
                            ImVec2(o.x + width - stroke, o.y + height - stroke),
                            ImVec2(kBgCropU, kBgCropV), ImVec2(1.f - kBgCropU, 1.f - kBgCropV),
                            ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), std::max(0.f, 6 * s - stroke),
                            card_corners);
    }
    if (curves_full || round_all || tab_total_w <= 2.f * stroke) {
        kara_stroke_rect(dl, o, ImVec2(o.x + width, o.y + height), t::U32(t::timeline_stroke),
                         6 * s, card_corners, stroke);
    } else {
        // Open top-left stroke: leave the #tab join completely unstroked so #tab + #card
        // share one seamless 1.5 px #373737 perimeter with zero horizontal seam or notch.
        const float lx = o.x + half_stroke;
        const float rx = o.x + width - half_stroke;
        const float ty = o.y + half_stroke;
        const float by = o.y + height - half_stroke;
        const float rad = std::max(0.f, 6.f * s - half_stroke);
        const float join_x = std::min(rx - rad, o.x + tab_total_w - stroke);
        dl->PathClear();
        dl->PathLineTo(ImVec2(join_x, ty));
        dl->PathArcTo(ImVec2(rx - rad, ty + rad), rad, 4.71238898f, 6.28318530f, 10);
        dl->PathArcTo(ImVec2(rx - rad, by - rad), rad, 0.0f, 1.57079633f, 10);
        dl->PathArcTo(ImVec2(lx + rad, by - rad), rad, 1.57079633f, 3.14159265f, 10);
        dl->PathLineTo(ImVec2(lx, o.y));
        dl->PathStroke(t::U32(t::timeline_stroke), ImDrawFlags_None, stroke);
    }
    if (curve_view_) {
        timeline_bar_drag_ = 0;
        timeline_ruler_scrubbing_ = false;
        timeline_panning_ = false;
        // The graph engine retains its revision/session-bound edits and preview cancellation.
        // The surrounding rail has no persisted Arrange geometry.
        ImGui::SetCursorPos(ImVec2(17 * s, 17 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(17 * s, 17 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * s, 7 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * s, 10 * s));
        draw_curve_workspace(state, list);
        ImGui::PopStyleVar(3);
    } else if (anim_view_) {
        timeline_bar_drag_ = 0;
        timeline_ruler_scrubbing_ = false;
        timeline_panning_ = false;
        cancel_position_graph();
        draw_anim_workspace(state);
    } else {
        cancel_position_graph();
        namespace dw = ::demo_workspace_wire;
        k::BeginRegion(o, 1120);
        {
            const bool sustained_busy =
                state.busy && (d.busy_since <= 0.0 || (ImGui::GetTime() - d.busy_since) >= 0.20);
            f::Greyed dim(!state.ready || state.busy, !state.ready || sustained_busy);
            auto screen = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
            const bool shot = lite_campath_timeline_;
            const bool have_rate = have_info && info.tick_rate > 1.0 && std::isfinite(info.tick_rate);
            const double rate = have_rate ? info.tick_rate : 64.0;
            const std::int64_t min_tick =
                have_info && (info.flags & 2) && info.total_ticks > 2 ? 1 : 0;
            const std::int64_t max_tick =
                have_info ? std::max<std::int64_t>(1, info.total_ticks - 1) : 1;
            const float range_min = shot ? 0.f : float(min_tick);
            const float range_max =
                shot ? float(std::max(state.duration, .001)) : float(max_tick);
            const float full_range = std::max(1e-4f, range_max - range_min);
            const float min_view_span = std::min(full_range, shot ? 0.1f : 1.f);
            const bool track_ready =
                !state.playing && !state.attach_preview &&
                (shot ? state.camera_count > 0
                      : (have_info && (info.flags & 2) && info.total_ticks > 0));
            const bool ws_editable = loop_ws_ && state.ready && !state.busy && !state.playing &&
                                     !locked && !loop_ws_->read_only();

            // Keep playhead synced before #top/#ruler/#lanes read it.
            if (shot) {
                if (!ImGui::IsAnyItemActive() && !timeline_ruler_scrubbing_ &&
                    (lite_shot_playhead_ != state.playhead ||
                     lite_shot_duration_ != state.duration ||
                     (have_list && lite_shot_revision_ != list.revision))) {
                    lite_shot_time_ = float(std::clamp(state.playhead, 0., state.duration));
                    lite_shot_playhead_ = state.playhead;
                    lite_shot_duration_ = state.duration;
                    lite_shot_revision_ = have_list ? list.revision : 0;
                }
            } else {
                if (!lite_replay_dragging_ && !timeline_ruler_scrubbing_)
                    lite_replay_cursor_ = std::max<std::int64_t>(min_tick, state.tick);
            }
            const std::int64_t cursor_tick =
                shot && have_info && have_rate
                    ? std::int64_t(std::llround(double(info.start_tick) + double(lite_shot_time_) * rate))
                    : lite_replay_cursor_;
            const float cursor_val = shot ? lite_shot_time_ : float(lite_replay_cursor_);

            // Match players & fight clusters (>= 4 kills within 12 s).
            std::vector<int> players;
            int player = -1;
            if (kills_ready)
                for (unsigned i = 0; i < events.player_count; ++i)
                    if (events.players[i].id) {
                        if (int(events.players[i].id) == replay_player_filter_)
                            player = int(players.size());
                        players.push_back(int(events.players[i].id));
                    }
            if (player < 0 && !players.empty()) {
                player = 0;
                replay_player_filter_ = players[0];
            }
            struct FightCluster {
                double start_tick;
                double end_tick;
                int count;
            };
            std::vector<FightCluster> fights;
            if (!stage && kills_ready && events.count >= 4) {
                const double gap_ticks = 12.0 * rate;
                std::vector<double> kticks;
                kticks.reserve(events.count);
                for (unsigned i = 0; i < events.count; ++i)
                    kticks.push_back(double(events.kills[i].tick));
                std::sort(kticks.begin(), kticks.end());
                std::size_t run0 = 0;
                for (std::size_t i = 1; i <= kticks.size(); ++i) {
                    if (i == kticks.size() || kticks[i] - kticks[i - 1] > gap_ticks) {
                        const int cnt = int(i - run0);
                        if (cnt >= 4)
                            fights.push_back(
                                {kticks[run0] - 2.0 * rate, kticks[i - 1] + 2.0 * rate, cnt});
                        run0 = i;
                    }
                }
            }

            // Active In/Out loop endpoints (with live drag override).
            const bool ws_available = loop_ws_ && loop_ws_->available();
            bool has_in = ws_available && loop_ws_->has_in();
            bool has_out = ws_available && loop_ws_->has_out();
            std::int64_t loop_in = loop_ws_ ? loop_ws_->in_tick : 0;
            std::int64_t loop_out = loop_ws_ ? loop_ws_->out_tick : 0;
            if (loop_drag_ == 1) {
                has_in = true;
                loop_in = loop_drag_tick_;
            } else if (loop_drag_ == 2) {
                has_out = true;
                loop_out = loop_drag_tick_;
            }
            const bool loop_complete = has_in && has_out && loop_out > loop_in;
            const bool loop_on = loop_ws_ && loop_ws_->loop_on();

            // Helper: jump to next/prev configured stop (Marks, Kills, Deaths, Fights).
            auto find_jump_tick = [&](int dir) -> double {
                const double lead = d.jump_early_3s ? 3.0 * rate : 0.0;
                std::vector<double> stops;
                if ((d.jump_filter_mask & 1u) && loop_ws_) {
                    const std::uint32_t mc = std::min(loop_ws_->marker_count, dw::kMaxMarkers);
                    for (std::uint32_t i = 0; i < mc; ++i)
                        stops.push_back(double(loop_ws_->markers[i].tick));
                }
                if (kills_ready) {
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto kind = replay_event_kind(events.kills[i], replay_player_filter_);
                        if (kind == ReplayEventKind::Kill && (d.jump_filter_mask & 2u))
                            stops.push_back(std::max(1.0, double(events.kills[i].tick) - lead));
                        else if (kind == ReplayEventKind::Death && (d.jump_filter_mask & 4u))
                            stops.push_back(std::max(1.0, double(events.kills[i].tick) - lead));
                    }
                }
                if (d.jump_filter_mask & 8u)
                    for (const auto& fc : fights)
                        stops.push_back(std::max(1.0, fc.start_tick - lead));
                std::sort(stops.begin(), stops.end());
                const double cur = double(cursor_tick);
                if (dir > 0) {
                    for (double tk : stops)
                        if (tk > cur + 4.0)
                            return tk;
                } else {
                    for (auto it = stops.rbegin(); it != stops.rend(); ++it)
                        if (*it < cur - 4.0)
                            return *it;
                }
                return -1.0;
            };

            // =================================================================
            // #top ROW (y = 10..44, height 34 px, x = 20..1100) — Kara v5 1:1
            // =================================================================
            const float kLeftX = 20.f;
            const float kRightX = 1100.f;
            const float kTopY = 10.f;
            float tx = kLeftX;

            // 1. [Add mark | In | Out] (Kara .seg: 1 px #1B1B1B rim, 2 px padding and gaps, 28 px
            //    buttons padded 10, 400 #A6A6A6, hover #1C1C1F + white)
            if (!stage && part_visible(d.bar_hidden_mask, kPartEdit)) {
                const float w_add = std::ceil(k::TextWidth("Add mark")) + 20.f;
                const float w_in = std::ceil(k::TextWidth("In")) + 20.f;
                const float w_out = std::ceil(k::TextWidth("Out")) + 20.f;
                const float seg_w = 3.f + w_add + 2.f + w_in + 2.f + w_out + 3.f;
                const ImVec2 smn = screen(tx, kTopY);
                const ImVec2 smx = screen(tx + seg_w, kTopY + 34.f);
                record_part(kPartEdit, smn, smx);
                dl->AddRectFilled(smn, smx, t::U32(t::bg_field), 6.f * s);
                kara_stroke_rect(dl, smn, smx, t::U32(t::border_chip), 6.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                const bool can_edit = !state.playing && !state.attach_preview && !locked;
                auto seg_btn = [&](const char* id, const char* lbl, float bx, float bw,
                                   const char* tip_txt, bool is_set = false) -> bool {
                    const ImVec2 b0 = screen(bx, kTopY + 3.f);
                    const ImVec2 b1 = screen(bx + bw, kTopY + 31.f);
                    ImGui::SetCursorScreenPos(b0);
                    const bool clk = ImGui::InvisibleButton(id, ImVec2(bw * s, 28.f * s));
                    const bool hov = ImGui::IsItemHovered();
                    if (hov && can_edit)
                        dl->AddRectFilled(b0, b1, IM_COL32(28, 28, 31, 255), 4.f * s);
                    const float tw = k::TextWidth(lbl);
                    const ImU32 ink = t::U32(hov && can_edit ? t::text_primary : t::text_muted);
                    k::PaintText(dl, k::Role::Body, lbl,
                                 ImVec2(b0.x + (bw - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                                 can_edit ? ink : fade_u32(ink, .35f));
                    // 0.9.1's "is set" mark: a #D4D4D8 underline (the In / Out grip colour) under In
                    // or Out while that point exists; the prototype has none, so it keeps 0.9.1's.
                    if (is_set)
                        dl->AddRectFilled(ImVec2(std::round(b0.x + 8.f * s), std::round(b1.y - 3.f * s)),
                                          ImVec2(std::round(b1.x - 8.f * s), std::round(b1.y - 1.f * s)),
                                          fade_u32(t::U32(t::pin_kill), can_edit ? 1.f : .35f), s);
                    if (hov && tip_txt)
                        k::ShowTooltip(tip_txt);
                    return clk && can_edit;
                };
                const float x_add = tx + 3.f, x_in = x_add + w_add + 2.f, x_out = x_in + w_in + 2.f;
                if (seg_btn("##kara-add-mark", "Add mark", x_add, w_add, "Add a mark here \xC2\xB7 M")) {
                    CameraPose pose{};
                    d.send(EditorAction::SetDemoMarker, double(cursor_tick), &pose);
                }
                auto loop_rect = [&](unsigned slot, float x0, float w) {
                    const ImVec2 a0 = screen(x0, kTopY + 3.f), a1 = screen(x0 + w, kTopY + 31.f);
                    loop_rects_[slot] = ImVec4(a0.x, a0.y, a1.x, a1.y);
                    ++loop_items_;
                };
                record_part(kHiAdd, screen(x_add, kTopY + 3.f), screen(x_add + w_add, kTopY + 31.f));
                record_part(kHiSetIn, screen(x_in, kTopY + 3.f), screen(x_in + w_in, kTopY + 31.f));
                if (ws_available)
                    loop_rect(kLoopMarkPill, x_add, w_add);
                if (seg_btn("##kara-set-in", "In", x_in, w_in, "Set In \xC2\xB7 [", has_in))
                    d.send(EditorAction::SetLoopIn, double(cursor_tick));
                if (ws_available)
                    loop_rect(kLoopInPill, x_in, w_in);
                if (seg_btn("##kara-set-out", "Out", x_out, w_out, "Set Out \xC2\xB7 ]", has_out))
                    d.send(EditorAction::SetLoopOut, double(cursor_tick));
                if (ws_available)
                    loop_rect(kLoopOutPill, x_out, w_out);
                tx += seg_w + 10.f;
            }

            // 2. Lift to Stage (Kara .box: 34, #0E0E0E + 1 px #29292D, r4, padded 12, 500 white;
            //    hover #17171A; disabled at 35 %)
            auto paint_box = [&](ImVec2 b0, ImVec2 b1, bool hov, bool dis) {
                dl->AddRectFilled(b0, b1, fade_u32(t::U32(hov && !dis ? t::bg_field_soft : t::bg_field),
                                                   dis ? .35f : 1.f),
                                  4.f * s);
                kara_stroke_rect(dl, b0, b1, fade_u32(t::U32(t::border_default), dis ? .35f : 1.f),
                                 4.f * s, ImDrawFlags_RoundCornersAll, s);
            };
            if (!stage && part_visible(d.bar_hidden_mask, kPartLift)) {
                const float lw = std::ceil(k::TextWidth("Lift to Stage", k::Role::BodyMedium)) + 24.f;
                const ImVec2 b0 = screen(tx, kTopY);
                const ImVec2 b1 = screen(tx + lw, kTopY + 34.f);
                record_part(kPartLift, b0, b1);
                ImGui::SetCursorScreenPos(b0);
                const bool dis = state.playing || state.attach_preview || locked;
                const bool clk = ImGui::InvisibleButton("##kara-lift-stage", ImVec2(lw * s, 34.f * s));
                const bool hov = ImGui::IsItemHovered();
                paint_box(b0, b1, hov, dis);
                k::PaintText(dl, k::Role::BodyMedium, "Lift to Stage", screen(tx + 12.f, kTopY + 9.5f),
                             15.f, fade_u32(t::U32(t::text_primary), dis ? .35f : 1.f));
                if (hov)
                    k::ShowTooltip("Rebuild In to Out in Stage, with the cameras inside it");
                if (clk && !dis) {
                    CameraPose lp{};
                    lp[0] = loop_complete ? double(loop_in) : 0.0;
                    lp[1] = loop_complete ? double(loop_out) : 0.0;
                    d.send(EditorAction::ReplayLiftToStage, 0.0, &lp);
                }
                tx += lw + 10.f;
            }

            // 3. 6-button Transport Segmented Pill [|< | < | Play/Pause | > | >| | Loop]
            {
                const float tw_seg = 6.f * 28.f + 5.f * 2.f + 6.f; // 184 px
                const ImVec2 t0 = screen(tx, kTopY);
                const ImVec2 t1 = screen(tx + tw_seg, kTopY + 34.f);
                dl->AddRectFilled(t0, t1, t::U32(t::bg_field), 6.f * s);
                kara_stroke_rect(dl, t0, t1, t::U32(t::border_chip), 6.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                static const char* const kTrIds[6]{
                    "##tr-prev", "##tr-back", "##tr-play", "##tr-fwd", "##tr-next", "##tr-loop"};
                static const char* const kTrTips[6]{
                    "Previous mark / kill / fight (right-click for Jump menu)",
                    "Back 5 ticks \xC2\xB7 Comma",
                    "Play or pause \xC2\xB7 P",
                    "Forward 5 ticks \xC2\xB7 Period",
                    "Next mark / kill / fight (right-click for Jump menu)",
                    "Loop In to Out \xC2\xB7 Shift+L"};
                for (int bi = 0; bi < 6; ++bi) {
                    const float bx = tx + 3.f + float(bi) * 30.f;
                    const ImVec2 b0 = screen(bx, kTopY + 3.f);
                    const ImVec2 b1 = screen(bx + 28.f, kTopY + 31.f);
                    ImGui::SetCursorScreenPos(b0);
                    const bool clicked = ImGui::InvisibleButton(kTrIds[bi], ImVec2(28.f * s, 28.f * s));
                    const bool hov = ImGui::IsItemHovered();
                    const bool is_loop = bi == 5;
                    const bool loop_active = is_loop && loop_on;
                    const bool dis = (bi == 0 || bi == 4)
                                         ? (stage || state.playing || state.attach_preview)
                                         : (is_loop ? (!loop_complete || !ws_editable)
                                                    : (stage && bi != 2));
                    if (loop_active)
                        dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
                    else if (hov && !dis)
                        dl->AddRectFilled(b0, b1, IM_COL32(28, 28, 31, 255), 4.f * s);
                    const ImVec2 c((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f);
                    const ImU32 ic_on = t::U32(bi == 2 || loop_active || hov ? t::text_primary
                                                                             : t::text_muted);
                    const ImU32 ic = dis ? fade_u32(ic_on, .35f) : ic_on;
                    const int glyph = (bi == 2) ? (state.paused ? 2 : 3)
                                    : (bi < 2)  ? bi
                                                : bi + 1;
                    draw_transport_glyph(dl, c, s, glyph, ic);
                    if (bi == 1 || bi == 2 || bi == 4 || bi == 5)
                        record_part(bi == 1 ? kHiBack : bi == 2 ? kHiPlay : bi == 4 ? kHiNext : kHiLoop,
                                    b0, b1);
                    if (ws_available && !stage) {
                        if (bi == 0) {
                            loop_rects_[kLoopPrevPill] = ImVec4(b0.x, b0.y, b1.x, b1.y);
                            ++loop_items_;
                        } else if (bi == 4) {
                            loop_rects_[kLoopNextPill] = ImVec4(b0.x, b0.y, b1.x, b1.y);
                            ++loop_items_;
                        } else if (is_loop) {
                            loop_rects_[kLoopTogglePill] = ImVec4(b0.x, b0.y, b1.x, b1.y);
                            ++loop_items_;
                        }
                    }
                    if (hov) {
                        k::ShowTooltip(kTrTips[bi]);
                        if ((bi == 0 || bi == 4) && ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
                            !d.rmb_hold_suppress_menu)
                            ImGui::OpenPopup("##kara-jump-menu");
                    }
                    if (clicked && !dis) {
                        if (bi == 0) {
                            const double tgt = find_jump_tick(-1);
                            if (tgt > 0.0 && valid_lite_seek_tick(tgt, have_info ? info.total_ticks : -1))
                                d.send(EditorAction::SeekReplayTick, tgt);
                        } else if (bi == 1) {
                            d.send(EditorAction::StepReplayTicks, -5.0);
                        } else if (bi == 2) {
                            d.send(EditorAction::PlayPause);
                        } else if (bi == 3) {
                            d.send(EditorAction::StepReplayTicks, 5.0);
                        } else if (bi == 4) {
                            const double tgt = find_jump_tick(1);
                            if (tgt > 0.0 && valid_lite_seek_tick(tgt, have_info ? info.total_ticks : -1))
                                d.send(EditorAction::SeekReplayTick, tgt);
                        } else if (bi == 5) {
                            d.send(EditorAction::ToggleLoopRegion, 2.0);
                        }
                    }
                }
                if (kara_pop_begin("##kara-jump-menu", 168.f, s)) {
                    kara_pop_header("Jump to", s);
                    bool jm = (d.jump_filter_mask & 1u) != 0;
                    bool jk = (d.jump_filter_mask & 2u) != 0;
                    bool jd = (d.jump_filter_mask & 4u) != 0;
                    bool jf = (d.jump_filter_mask & 8u) != 0;
                    if (kara_pop_tick("##jump-marks", "Marks", &jm, s))
                        d.jump_filter_mask = jm ? (d.jump_filter_mask | 1u) : (d.jump_filter_mask & ~1u);
                    if (kara_pop_tick("##jump-kills", "Kills", &jk, s))
                        d.jump_filter_mask = jk ? (d.jump_filter_mask | 2u) : (d.jump_filter_mask & ~2u);
                    if (kara_pop_tick("##jump-deaths", "Deaths", &jd, s))
                        d.jump_filter_mask = jd ? (d.jump_filter_mask | 4u) : (d.jump_filter_mask & ~4u);
                    if (kara_pop_tick("##jump-fights", "Fights", &jf, s))
                        d.jump_filter_mask = jf ? (d.jump_filter_mask | 8u) : (d.jump_filter_mask & ~8u);
                    kara_pop_sep(s);
                    kara_pop_tick("##jump-early", "Land 3 s early", &d.jump_early_3s, s);
                    kara_pop_end();
                }
                tx += tw_seg + 10.f;
            }

            // 4. Speed dropdown (80 x 34 px)
            if (part_visible(d.bar_hidden_mask, kPartSpeed)) {
                const double speeds[]{.05, .1, .25, .5, 1, 2, 4};
                const char* labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
                int speed = 4;
                for (int i = 0; i < 7; ++i)
                    if (std::abs(state.playback_speed - speeds[i]) < .0001)
                        speed = i;
                k::At(tx, kTopY);
                if (k::Dropdown("##rail-speed", &speed, labels, 7, 80))
                    d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
                loop_rects_[kLoopSpeed] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                                 ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                record_part(kPartSpeed, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                tx += 90.f;
            }
            tx += 8.f; // Kara [data-part=read] margin-left 8

            // 5. Two-line clickable Time + Tick readout (148 x 34 px)
            if (part_visible(d.bar_hidden_mask, kPartReadout)) {
                const float rw = 148.f;
                const ImVec2 r0 = screen(tx, kTopY);
                const ImVec2 r1 = screen(tx + rw, kTopY + 34.f);
                record_part(kPartReadout, r0, r1);
                if (ws_available && !stage) {
                    loop_rects_[kLoopReadout] = ImVec4(r0.x, r0.y, r1.x, r1.y);
                    ++loop_items_;
                }
                if (lite_tick_editing_ && !stage) {
                    k::At(tx, kTopY + 2.f);
                    k::InputField("##lite-tick", lite_tick_draft_, sizeof(lite_tick_draft_), 112);
                    const bool active_now = ImGui::IsItemActive();
                    if (ImGui::IsItemDeactivatedAfterEdit() ||
                        (active_now && ImGui::IsKeyPressed(ImGuiKey_Enter))) {
                        // A time (11:20, 0:11:20, 680.5) at the replay's tick rate, else a tick.
                        std::int64_t tick = 0;
                        if (parse_replay_readout_tick(lite_tick_draft_, rate, &tick) &&
                            valid_lite_seek_tick(double(tick), have_info ? info.total_ticks : -1))
                            d.send(EditorAction::SeekReplayTick, double(tick));
                        lite_tick_editing_ = false;
                    } else if (!active_now && ImGui::IsMouseClicked(0) && !ImGui::IsItemHovered()) {
                        lite_tick_editing_ = false;
                    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                        lite_tick_editing_ = false;
                    }
                } else {
                    ImGui::SetCursorScreenPos(r0);
                    if (ImGui::InvisibleButton("##kara-readout-btn", ImVec2(rw * s, 34.f * s)) &&
                        !stage && !state.playing && !state.attach_preview) {
                        std::snprintf(lite_tick_draft_, sizeof(lite_tick_draft_), "%lld",
                                      static_cast<long long>(cursor_tick));
                        lite_tick_editing_ = true;
                    }
                    const bool rhov = ImGui::IsItemHovered();
                    char now_s[24], tot_s[24];
                    if (shot) {
                        std::snprintf(now_s, sizeof(now_s), "%.2f s", lite_shot_time_);
                        std::snprintf(tot_s, sizeof(tot_s), "  / %.2f s", state.duration);
                    } else {
                        format_replay_mmss(double(cursor_tick) / rate, now_s, sizeof(now_s));
                        char tm[20];
                        format_replay_mmss(double(have_info ? info.total_ticks : max_tick) / rate,
                                           tm, sizeof(tm));
                        std::snprintf(tot_s, sizeof(tot_s), "  / %s", tm);
                    }
                    // Kara readout: line 1 "<b>11:20</b>  / 38:16" (500 white + dim), line 2 11 px
                    // "Tick  43545" #A6A6A6 + dim "  / 146926", 3 px below.
                    const float nw = k::TextWidth(now_s, k::Role::BodyMedium);
                    k::PaintText(dl, k::Role::BodyMedium, now_s, screen(tx, kTopY + 1.f), 15.f,
                                 t::U32(t::text_primary));
                    k::PaintText(dl, k::Role::Body, tot_s, screen(tx + nw, kTopY + 1.f), 15.f,
                                 t::U32(t::text_dim));
                    char l2_cur[32], l2_tot[32];
                    std::snprintf(l2_cur, sizeof(l2_cur), "Tick  %lld",
                                  static_cast<long long>(cursor_tick));
                    std::snprintf(l2_tot, sizeof(l2_tot), "  / %lld",
                                  static_cast<long long>(have_info ? info.total_ticks : max_tick));
                    const float c2w = k::TextWidth(l2_cur, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, l2_cur, screen(tx, kTopY + 19.f), 14.f,
                                 t::U32(rhov ? t::text_primary : t::text_muted));
                    k::PaintText(dl, k::Role::Small, l2_tot, screen(tx + c2w, kTopY + 19.f), 14.f,
                                 t::U32(t::text_dim));
                    if (rhov && !stage)
                        k::ShowTooltip("Click to type a time or tick");
                }
                tx += rw + 10.f;
            }

            // Right side of #top: Resume mm:ss | X chip + (i) Shortcuts button
            const float info_x = kRightX - 28.f;
            if (!stage && loop_ws_ && loop_ws_->resume() && !d.bar_resume_dismissed &&
                part_visible(d.bar_hidden_mask, kPartResume)) {
                char at[20], rlbl[40];
                format_replay_mmss(double(loop_ws_->resume_tick) / rate, at, sizeof(at));
                std::snprintf(rlbl, sizeof(rlbl), "Resume %s", at);
                // Kara .box [Resume 00:09 (padded 11 / 9, 32 tall) | vr 6 3 | x 28 + 3]: 400 white.
                const float text_w = 1.f + std::ceil(k::TextWidth(rlbl)) + 20.f;
                const float box_w = text_w + 3.f + 1.f + 3.f + 28.f + 3.f + 1.f;
                const float bx = info_x - 10.f - box_w;
                const ImVec2 b0 = screen(bx, kTopY);
                const ImVec2 b1 = screen(bx + box_w, kTopY + 34.f);
                record_part(kPartResume, b0, b1);
                dl->AddRectFilled(b0, b1, t::U32(t::bg_field), 4.f * s);
                kara_stroke_rect(dl, b0, b1, t::U32(t::border_default), 4.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                ImGui::SetCursorScreenPos(b0);
                const bool take_clk =
                    ImGui::InvisibleButton("##kara-resume-go", ImVec2(text_w * s, 34.f * s));
                const bool take_hov = ImGui::IsItemHovered();
                if (take_hov)
                    dl->AddRectFilled(ImVec2(b0.x + s, b0.y + s),
                                      ImVec2(b0.x + text_w * s, b1.y - s),
                                      t::U32(t::bg_field_soft), 3.f * s);
                k::PaintText(dl, k::Role::Body, rlbl, ImVec2(b0.x + 12.f * s, b0.y + 9.5f * s), 15.f,
                             t::U32(t::text_primary));
                if (take_hov)
                    k::ShowTooltip("Jump back to where you last left off");
                if (take_clk && !state.playing && !state.attach_preview) {
                    d.send(EditorAction::SeekReplayTick, double(loop_ws_->resume_tick));
                    d.send(EditorAction::DismissDemoResume, 0.0);
                    d.bar_resume_dismissed = true;
                }
                dl->AddRectFilled(screen(bx + text_w + 3.f, kTopY + 7.f),
                                  screen(bx + text_w + 4.f, kTopY + 27.f), t::U32(t::border_default));
                ImGui::SetCursorScreenPos(screen(bx + text_w + 7.f, kTopY + 3.f));
                const bool xclk =
                    ImGui::InvisibleButton("##kara-resume-x", ImVec2(28.f * s, 28.f * s));
                const bool xhov = ImGui::IsItemHovered();
                if (xhov)
                    dl->AddRectFilled(screen(bx + text_w + 7.f, kTopY + 3.f),
                                      screen(bx + text_w + 35.f, kTopY + 31.f),
                                      IM_COL32(28, 28, 31, 255), 4.f * s);
                draw_kara_x16(dl, screen(bx + text_w + 21.f, kTopY + 17.f), s,
                              t::U32(xhov ? t::text_primary : t::text_muted));
                if (xhov)
                    k::ShowTooltip("Dismiss");
                if (ws_available) {
                    loop_rects_[kLoopResumePill] = ImVec4(b0.x, b0.y, b0.x + text_w * s, b1.y);
                    loop_rects_[kLoopResumeClose] =
                        ImVec4(screen(bx + text_w + 7.f, kTopY + 3.f).x,
                               screen(bx + text_w + 7.f, kTopY + 3.f).y,
                               screen(bx + text_w + 35.f, kTopY + 31.f).x,
                               screen(bx + text_w + 35.f, kTopY + 31.f).y);
                    loop_items_ += 2;
                }
                if (xclk) {
                    d.send(EditorAction::DismissDemoResume, 0.0);
                    d.bar_resume_dismissed = true;
                }
            }

            // (i) Shortcuts & Anatomy button (28 x 28, right-aligned at x = 1072..1100)
            {
                ImGui::SetCursorScreenPos(screen(info_x, kTopY + 3.f));
                if (ImGui::InvisibleButton("##kara-bar-keys-btn", ImVec2(28.f * s, 28.f * s))) {
                    d.shortcuts_open = !d.shortcuts_open;
                    if (d.shortcuts_open)
                        d.customise_open = false;
                }
                const bool ihov = ImGui::IsItemHovered();
                const ImVec2 imn = ImGui::GetItemRectMin(), imx = ImGui::GetItemRectMax();
                // Kara #info: the kit's outline (i), #8B8B93, white on hover (no fill).
                k::PaintInfoButton(dl,
                                   ImVec2((imn.x + imx.x) * 0.5f - k::kInfoButtonSize * 0.5f * s,
                                          (imn.y + imx.y) * 0.5f - k::kInfoButtonSize * 0.5f * s),
                                   ihov || d.shortcuts_open);
                if (ihov)
                    k::ShowTooltip("Shortcuts");
            }

            // =================================================================
            // VERTICAL GEOMETRY FOR #marks / #ruler / #cams / #kills / #preview / #bottom
            // =================================================================
            const bool show_marks = part_visible(d.bar_hidden_mask, kPartMarks);
            const bool show_cams = part_visible(d.bar_hidden_mask, kPartCams);
            const bool show_kills = part_visible(d.bar_hidden_mask, kPartKills);
            const bool show_side = part_visible(d.bar_hidden_mask, kPartSide);
            const bool show_preview = part_visible(d.bar_hidden_mask, kPartPreview);
            const float kLaneH = std::clamp(d.bar_lane_h, 24.f, 64.f);
            const float kTrackX = kLeftX;
            const float track_end = show_side ? 1078.f : kRightX;
            const float track_w = track_end - kTrackX;

            // Kara #card rows: #top 10..44 + 15, #marks 20, #ruler 20 (its 1 px #29292D line inside),
            // the lanes, #preview 20 and #bottom 34, each after its gap.
            float cur_y = 59.f;
            const float kMarksY = cur_y;
            const float kMarksH = show_marks ? 20.f : 0.f;
            cur_y += kMarksH;
            const float kRulerY = cur_y;
            constexpr float kRulerH = 20.f;
            cur_y += kRulerH;
            const float kCamsY = cur_y;
            const float kCamsH = show_cams ? kLaneH : 0.f;
            cur_y += kCamsH;
            const float kKillsY = cur_y;
            const float kKillsH = show_kills ? kLaneH : 0.f;
            cur_y += kKillsH;
            const float kTimeBottom = cur_y;
            record_part(kHiRuler, screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH));
            record_part(kHiTime, screen(kTrackX, kRulerY), screen(track_end, kTimeBottom));
            const float kBarY = show_preview ? (cur_y + kBarPreviewGap) : cur_y;
            constexpr float kBarH = 20.f;
            if (show_preview)
                cur_y = kBarY + kBarH;
            const float kBottomY = cur_y + kBarBottomGap;

            // View window state (zoomable range in [range_min, range_max]).
            const auto cam_vis = visualization_snapshot();
            const char* active_view_id = shot ? "##lite-shot-position" : "##lite-replay-position";
            if (!shot) {
                const auto total = have_info && (info.flags & 2) ? info.total_ticks : -1;
                if (total != lite_replay_total_seen_) {
                    timeline_view_id_ = nullptr;
                    timeline_bar_drag_ = 0;
                    timeline_ruler_scrubbing_ = false;
                    timeline_panning_ = false;
                    lite_replay_total_seen_ = total;
                }
            }
            float span = 1.f;
            auto set_view = [&](float start, float end) {
                const float w = std::clamp(end - start, min_view_span, full_range);
                start = std::clamp(start, range_min, range_max - w);
                timeline_view_start_ = start;
                timeline_view_end_ = std::min(range_max, start + w);
                span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
            };
            if (timeline_view_id_ != active_view_id ||
                timeline_view_end_ <= timeline_view_start_ ||
                timeline_view_start_ < range_min || timeline_view_end_ > range_max) {
                timeline_view_id_ = active_view_id;
                set_view(range_min, range_max);
            }
            if (timeline_view_request_[1] > timeline_view_request_[0]) {
                set_view(timeline_view_request_[0], timeline_view_request_[1]);
                timeline_view_request_[0] = timeline_view_request_[1] = 0;
            }
            span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
            auto view_of_tick = [&](double tk) -> double {
                return shot ? (tk - (have_info ? double(info.start_tick) : 0.0)) / rate : tk;
            };
            auto x_of = [&](double v) -> float {
                return kTrackX + float((v - double(timeline_view_start_)) / double(span)) * track_w;
            };
            auto tick_of_x = [&](float x) -> double {
                const double v = double(timeline_view_start_) +
                                 double(x - kTrackX) / std::max(1.f, track_w) * double(span);
                return shot ? (have_info ? double(info.start_tick) : 0.0) + v * rate : v;
            };

            rail_track_rect_ =
                ImVec4(o.x + kTrackX * s, o.y + kRulerY * s, o.x + track_end * s, o.y + kTimeBottom * s);

            // Unified camera-to-view / camera-to-tick helpers shared by Range menu, #cams, and #bottom.
            auto cam_tick_of = [&](int ci) -> double {
                if (!cam_vis || ci < 0 || ci >= int(cam_vis->cameras().size()))
                    return 0.0;
                if (have_info && ci >= int(info.first) &&
                    ci < int(info.first + info.count) &&
                    info.ticks[std::size_t(ci - int(info.first))] > 0) {
                    return double(info.ticks[std::size_t(ci - int(info.first))]);
                }
                return (have_info ? double(info.start_tick) : 0.0) +
                       cam_vis->cameras()[std::size_t(ci)].time * rate;
            };
            auto cam_view_of = [&](int ci) -> double {
                if (!cam_vis || ci < 0 || ci >= int(cam_vis->cameras().size()))
                    return 0.0;
                return shot ? cam_vis->cameras()[std::size_t(ci)].time : cam_tick_of(ci);
            };
            int bar_active_cam = -1;
            if (cam_vis && !cam_vis->cameras().empty()) {
                const double tol = shot ? 0.02 : rate * 0.02;
                for (int ci = 0; ci < int(cam_vis->cameras().size()); ++ci) {
                    if (cam_view_of(ci) <= double(cursor_val) + tol)
                        bar_active_cam = ci;
                }
            }

            // =================================================================
            // #marks BAND (marks drawn first; range duration avoids mark boxes)
            // =================================================================
            if (show_marks && loop_ws_) {
                record_part(kPartMarks, screen(kTrackX, kMarksY), screen(track_end, kMarksY + kMarksH));
                dl->PushClipRect(screen(kTrackX, kMarksY), screen(track_end, kMarksY + kMarksH), true);
                const std::uint32_t mcount = std::min(loop_ws_->marker_count, dw::kMaxMarkers);
                struct VisibleMark {
                    std::uint32_t idx;
                    float x;
                };
                std::vector<VisibleMark> vmarks;
                vmarks.reserve(mcount);
                for (std::uint32_t mi = 0; mi < mcount; ++mi) {
                    const double mv = view_of_tick(double(loop_ws_->markers[mi].tick));
                    const float mx = x_of(mv);
                    if (mx >= kTrackX - 4.f && mx <= track_end - 4.f)
                        vmarks.push_back({mi, mx});
                }
                std::sort(vmarks.begin(), vmarks.end(),
                          [](const VisibleMark& a, const VisibleMark& b) { return a.x < b.x; });
                struct MarkBox {
                    float left;
                    float right;
                };
                std::vector<MarkBox> mboxes;
                mboxes.reserve(vmarks.size());
                for (std::size_t vi = 0; vi < vmarks.size(); ++vi) {
                    const std::uint32_t mi = vmarks[vi].idx;
                    const auto& mk = loop_ws_->markers[mi];
                    const float mx = vmarks[vi].x;
                    const float next_x =
                        (vi + 1 < vmarks.size()) ? vmarks[vi + 1].x : (track_end + 60.f);
                    const float rm = next_x - mx - 24.f;
                    const std::uint32_t rgb =
                        dw::kMarkerRgb[mk.color < dw::kMarkerColors ? mk.color : 0];
                    const ImU32 mcol = IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);
                    const char* lbl = mk.label[0] ? mk.label : "Mark";
                    // Kara .mark: 10x12 flag from x - 5, 3 px gap, 11/14 #A6A6A6 name cut with "..." to
                    // the room before the next mark (none under 24 px), pencil on hover.
                    const bool show_lbl = rm >= 24.f;
                    const float max_lbl =
                        show_lbl ? std::min(rm, track_end - (mx + 8.f) - 4.f) : 0.f;
                    const bool draw_lbl = max_lbl >= 16.f;
                    const float lw =
                        draw_lbl ? std::min(max_lbl, std::ceil(k::TextWidth(lbl, k::Role::Small))) : 0.f;
                    const float box_left = mx - 5.f;
                    const float box_right = draw_lbl ? (mx + 8.f + lw + 16.f) : (mx + 5.f);
                    mboxes.push_back({box_left, box_right});

                    // The flag stays Kara's 14 px tall shape; the hit box is the whole 20 px #marks
                    // row (as in 0.9.1) and at least 18 px wide round the flag, so it is easy to hit.
                    const float hit_left = std::min(box_left, mx - 9.f);
                    const float hit_w = std::max(box_right, mx + 9.f) - hit_left;
                    ImGui::SetCursorScreenPos(screen(hit_left, kMarksY));
                    char mid[40];
                    std::snprintf(mid, sizeof(mid), "##kara-mark-%u", mi);
                    const bool mclk = ImGui::InvisibleButton(mid, ImVec2(hit_w * s, kMarksH * s));
                    const bool mhov = ImGui::IsItemHovered();
                    // Kara flag(): a 10x12 shield, 1 px down.
                    const ImVec2 shield[5]{
                        screen(mx - 5.f, kMarksY + 1.f),
                        screen(mx + 5.f, kMarksY + 1.f),
                        screen(mx + 5.f, kMarksY + 9.f),
                        screen(mx, kMarksY + 13.f),
                        screen(mx - 5.f, kMarksY + 9.f),
                    };
                    dl->AddConvexPolyFilled(shield, 5, mcol);
                    if (draw_lbl) {
                        k::PaintFit(dl, k::Role::Small, lbl, screen(mx + 8.f, kMarksY), 14.f,
                                    t::U32(mhov ? t::text_primary : t::text_muted), max_lbl * s);
                        if (mhov && ws_editable) {
                            // Kara I.pen (12 px, stroke 1.3) 1 px after the name.
                            const float u = 12.f / 16.f;
                            auto P = [&](float x, float y) {
                                return screen(mx + 8.f + lw + 4.f + x * u, kMarksY + 1.f + y * u);
                            };
                            const ImU32 pc = t::U32(t::text_muted);
                            const ImVec2 pen[5]{P(3.5f, 12.5f), P(4.1f, 10.f), P(10.9f, 3.2f),
                                                P(12.8f, 5.1f), P(6.f, 11.9f)};
                            dl->AddPolyline(pen, 5, pc, ImDrawFlags_Closed, 1.3f * u * s);
                            dl->AddLine(P(9.6f, 4.2f), P(11.8f, 6.4f), pc, 1.3f * u * s);
                        }
                    }
                    if (mhov) {
                        // Kara's "Double-click to rename" with 0.9.1's other hints kept.
                        char mtip[200];
                        std::snprintf(mtip, sizeof(mtip),
                                      "%s \xC2\xB7 Click to seek\nDouble-click to rename, right-click "
                                      "to rename or recolour",
                                      lbl);
                        k::ShowTooltip(mtip);
                        if ((ImGui::IsMouseDoubleClicked(0) ||
                             (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !d.rmb_hold_suppress_menu)) &&
                            ws_editable) {
                            loop_popup_request_ = true;
                            loop_popup_focus_ = true;
                            loop_popup_tick_ = mk.tick;
                            loop_popup_color_ = mk.color;
                            std::memcpy(loop_popup_label_, mk.label, sizeof(loop_popup_label_));
                        } else if (mclk && !state.playing && !state.attach_preview) {
                            d.send(EditorAction::SeekReplayTick, double(mk.tick));
                        }
                    }
                }
                // Place #len ("70.0 s") only in a collision-free slot within 70 px of midpoint.
                if (loop_complete) {
                    const float xi_raw = x_of(view_of_tick(double(loop_in)));
                    const float xo_raw = x_of(view_of_tick(double(loop_out)));
                    if (xo_raw >= kTrackX && xi_raw <= track_end) {
                        const float ci = std::clamp(xi_raw, kTrackX, track_end);
                        const float co = std::clamp(xo_raw, kTrackX, track_end);
                        char dtxt[32];
                        std::snprintf(dtxt, sizeof(dtxt), "%.1f s",
                                      double(loop_out - loop_in) / rate);
                        const float w = k::TextWidth(dtxt, k::Role::Small);
                        const float center = (ci + co) * 0.5f - w * 0.5f;
                        auto is_free = [&](float x) {
                            if (x < kTrackX || x + w > track_end)
                                return false;
                            for (const auto& mb : mboxes) {
                                if (!(x + w + 6.f <= mb.left || x >= mb.right + 6.f))
                                    return false;
                            }
                            return true;
                        };
                        bool found = false;
                        float best_x = center;
                        float best_dist = 1e9f;
                        auto consider = [&](float x) {
                            const float dist = std::abs(x - center);
                            if (dist < 70.f && is_free(x) && (!found || dist < best_dist)) {
                                found = true;
                                best_x = x;
                                best_dist = dist;
                            }
                        };
                        consider(center);
                        for (const auto& mb : mboxes) {
                            consider(mb.left - 6.f - w);
                            consider(mb.right + 6.f);
                        }
                        if (found)
                            k::PaintText(dl, k::Role::Small, dtxt, screen(best_x, kMarksY), 14.f,
                                         t::U32(t::text_muted));
                    }
                }
                dl->PopClipRect();
            }

            // =================================================================
            // #ruler (y = kRulerY..kRulerY+20): ticks, In/Out band, #gi/#go grips, Range menu
            // =================================================================
            if (loop_drag_ && !ws_editable)
                loop_drag_ = 0;
            // Draggable #gi / #go grips claim hit testing before ruler scrub.
            bool grip_hovered = false;
            if (ws_available && !stage) {
                for (int which = 1; which <= 2; ++which) {
                    const bool has_pt = which == 1 ? has_in : has_out;
                    if (!has_pt)
                        continue;
                    const std::int64_t pt = which == 1 ? loop_in : loop_out;
                    const float gx = x_of(view_of_tick(double(pt)));
                    if (gx < kTrackX - 4.f || gx > track_end + 4.f)
                        continue;
                    const ImVec2 g0 = screen(gx - 6.f, kRulerY);
                    ImGui::SetCursorScreenPos(g0);
                    ImGui::InvisibleButton(which == 1 ? "##kara-gi" : "##kara-go",
                                           ImVec2(12.f * s, kRulerH * s));
                    const bool ghov = ImGui::IsItemHovered();
                    grip_hovered |= ghov;
                    loop_rects_[which == 1 ? kLoopInHandle : kLoopOutHandle] =
                        ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                               ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                    if (ghov)
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (ImGui::IsItemActivated() && ws_editable) {
                        loop_drag_ = which;
                        loop_drag_tick_ = pt;
                    }
                    if (loop_drag_ == which) {
                        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                            loop_drag_ = 0;
                        } else if (ImGui::IsMouseDown(0)) {
                            const float mx_d = std::clamp((io.MousePos.x - o.x) / s, kTrackX, track_end);
                            const std::int64_t raw_tk = std::llround(tick_of_x(mx_d));
                            loop_drag_tick_ =
                                which == 1
                                    ? dw::clamp_drag_in(raw_tk, has_out, loop_out, min_tick, max_tick)
                                    : dw::clamp_drag_out(raw_tk, has_in, loop_in, min_tick, max_tick);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        } else {
                            const std::int64_t ni = which == 1 ? loop_drag_tick_ : loop_in;
                            const std::int64_t no = which == 2 ? loop_drag_tick_ : loop_out;
                            loop_drag_ = 0;
                            if (has_in && has_out) {
                                CameraPose pose{};
                                pose[0] = double(ni);
                                pose[1] = double(no);
                                d.send(EditorAction::SetLoopRange, 0.0, &pose);
                            } else {
                                d.send(which == 1 ? EditorAction::SetLoopIn : EditorAction::SetLoopOut,
                                       double(which == 1 ? ni : no));
                            }
                        }
                    } else if (ghov) {
                        k::ShowTooltip(which == 1 ? "Drag to move In" : "Drag to move Out");
                    }
                }
            }

            // Ruler interactive strip
            ImGui::SetCursorScreenPos(screen(kTrackX, kRulerY));
            ImGui::InvisibleButton("##rail-ruler", ImVec2(track_w * s, kRulerH * s),
                                   ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
            const bool ruler_hovered = ImGui::IsItemHovered();
            if (ruler_hovered)
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            if (ruler_hovered && track_ready && !timeline_bar_drag_ && !grip_hovered)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ruler_hovered && ImGui::IsMouseDoubleClicked(0)) {
                timeline_ruler_scrubbing_ = false;
                set_view(range_min, range_max);
            } else if (ruler_hovered && track_ready && !timeline_bar_drag_ && !grip_hovered &&
                       ImGui::IsMouseClicked(0)) {
                timeline_ruler_scrub_origin_ = cursor_val;
                timeline_ruler_scrubbing_ = true;
            }
            // Right-click ruler -> Range menu (if not panning)
            if (ruler_hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                !timeline_panning_ && !d.rmb_hold_suppress_menu && !stage)
                ImGui::OpenPopup("##kara-range-menu");
            if (kara_pop_begin("##kara-range-menu", 232.f, s)) {
                static const char* const kKeyZ[]{"Z", nullptr};
                static const char* const kKeyShiftL[]{"Shift", "L", nullptr};
                static const char* const kKeyAltL[]{"Alt", "L", nullptr};
                if (kara_pop_row("##range-zoom", "Zoom to In and Out", s, loop_complete, false, kKeyZ))
                    set_view(float(view_of_tick(double(loop_in))),
                             float(view_of_tick(double(loop_out))));
                const bool have_cam_span =
                    cam_vis && cam_vis->cameras().size() >= 2 && have_info && have_rate;
                char match_lbl[48];
                std::snprintf(match_lbl, sizeof(match_lbl), "Match to cameras 1-%zu",
                              cam_vis ? cam_vis->cameras().size() : 0u);
                if (kara_pop_row("##range-match", match_lbl, s, have_cam_span && ws_editable)) {
                    const double t0 = cam_tick_of(0);
                    const double t1 = cam_tick_of(int(cam_vis->cameras().size()) - 1);
                    CameraPose pose{};
                    pose[0] = std::max(double(min_tick), t0);
                    pose[1] = std::min(double(max_tick), std::max(t0 + 16.0, t1));
                    d.send(EditorAction::SetLoopRange, 0.0, &pose);
                }
                kara_pop_sep(s);
                if (kara_pop_row("##range-loop", loop_on ? "Stop looping" : "Loop In to Out", s,
                                 loop_complete && ws_editable, false, kKeyShiftL))
                    d.send(EditorAction::ToggleLoopRegion, 2.0);
                if (kara_pop_row("##range-clear", "Clear In and Out", s,
                                 (has_in || has_out) && ws_editable, false, kKeyAltL))
                    d.send(EditorAction::ClearLoopRegion, 0.0);
                kara_pop_end();
            }

            if (timeline_ruler_scrubbing_) {
                if (!track_ready || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    if (shot)
                        lite_shot_time_ =
                            std::clamp(timeline_ruler_scrub_origin_, 0.f, float(state.duration));
                    else
                        lite_replay_cursor_ = std::max(
                            min_tick, std::int64_t(std::nearbyint(timeline_ruler_scrub_origin_)));
                    timeline_ruler_scrubbing_ = false;
                } else {
                    const float cur_span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
                    const float frac = std::clamp(
                        (io.MousePos.x - (o.x + kTrackX * s)) / std::max(1.f, track_w * s), 0.f, 1.f);
                    const float v = std::clamp(timeline_view_start_ + frac * cur_span, range_min,
                                               range_max);
                    if (shot)
                        lite_shot_time_ = std::clamp(v, 0.f, float(state.duration));
                    else
                        lite_replay_cursor_ = std::max(min_tick, std::int64_t(std::nearbyint(v)));
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (ImGui::IsMouseReleased(0) || !ImGui::IsMouseDown(0)) {
                        timeline_ruler_scrubbing_ = false;
                        if (shot) {
                            d.send(EditorAction::SeekShot, double(lite_shot_time_));
                        } else if (!stage &&
                                   valid_lite_seek_tick(double(lite_replay_cursor_), info.total_ticks)) {
                            d.send(EditorAction::SeekReplayTick, double(lite_replay_cursor_));
                        }
                    }
                }
            }
            // Resolve #preview zoom-bar input BEFORE painting ruler, #cams, #kills, and #head
            // so dragging or double-clicking the zoom bar never lags by one frame.
            constexpr float kPreviewThumbMin = 28.f, kPreviewHandleHit = 12.f;
            auto preview_thumb_of = [&](float& tx0, float& tx1) {
                tx0 = kTrackX + ((timeline_view_start_ - range_min) / full_range) * track_w;
                tx1 = kTrackX + ((timeline_view_end_ - range_min) / full_range) * track_w;
                if (tx1 - tx0 < kPreviewThumbMin) {
                    const float mid = std::clamp((tx0 + tx1) * 0.5f,
                                                 kTrackX + kPreviewThumbMin * 0.5f,
                                                 track_end - kPreviewThumbMin * 0.5f);
                    tx0 = mid - kPreviewThumbMin * 0.5f;
                    tx1 = mid + kPreviewThumbMin * 0.5f;
                }
            };
            bool bar_hovered = false;
            int bar_part = 0;
            if (show_preview) {
                ImGui::SetCursorScreenPos(screen(kTrackX, kBarY));
                ImGui::InvisibleButton("##rail-zoom-bar", ImVec2(track_w * s, kBarH * s));
                bar_hovered = ImGui::IsItemHovered();
                if (bar_hovered)
                    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
                float tx0 = 0.f, tx1 = 0.f;
                preview_thumb_of(tx0, tx1);
                const float mx_d = (io.MousePos.x - o.x) / s;
                if (bar_hovered) {
                    if (mx_d >= tx0 - 4.f && mx_d <= tx0 + kPreviewHandleHit)
                        bar_part = 2;
                    else if (mx_d >= tx1 - kPreviewHandleHit && mx_d <= tx1 + 4.f)
                        bar_part = 3;
                    else if (mx_d > tx0 + kPreviewHandleHit && mx_d < tx1 - kPreviewHandleHit)
                        bar_part = 1;
                }
                if (bar_hovered && ImGui::IsMouseDoubleClicked(0)) {
                    timeline_bar_drag_ = 0;
                    set_view(range_min, range_max);
                } else if (bar_hovered && ImGui::IsMouseClicked(0)) {
                    timeline_bar_cancel_start_ = timeline_view_start_;
                    timeline_bar_cancel_end_ = timeline_view_end_;
                    if (bar_part == 0) {
                        const float cur_span = timeline_view_end_ - timeline_view_start_;
                        const float target =
                            range_min + std::clamp((mx_d - kTrackX) / track_w, 0.f, 1.f) * full_range;
                        set_view(target - cur_span * 0.5f, target + cur_span * 0.5f);
                        timeline_bar_drag_ = 1;
                    } else {
                        timeline_bar_drag_ = bar_part;
                    }
                    timeline_bar_press_x_ = mx_d;
                    timeline_bar_start_ = timeline_view_start_;
                    timeline_bar_end_ = timeline_view_end_;
                }
                if (timeline_bar_drag_ != 0) {
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        set_view(timeline_bar_cancel_start_, timeline_bar_cancel_end_);
                        timeline_bar_drag_ = 0;
                    } else if (ImGui::IsMouseDown(0)) {
                        const float delta = (mx_d - timeline_bar_press_x_) / track_w * full_range;
                        if (timeline_bar_drag_ == 1) {
                            const float w = timeline_bar_end_ - timeline_bar_start_;
                            set_view(timeline_bar_start_ + delta, timeline_bar_start_ + delta + w);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                        } else if (timeline_bar_drag_ == 2) {
                            set_view(std::clamp(timeline_bar_start_ + delta, range_min,
                                                timeline_bar_end_ - min_view_span),
                                     timeline_bar_end_);
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        } else if (timeline_bar_drag_ == 3) {
                            set_view(timeline_bar_start_,
                                     std::clamp(timeline_bar_end_ + delta,
                                                timeline_bar_start_ + min_view_span, range_max));
                            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        }
                    } else {
                        timeline_bar_drag_ = 0;
                    }
                } else if (bar_hovered) {
                    ImGui::SetMouseCursor(bar_part >= 2 ? ImGuiMouseCursor_ResizeEW
                                                        : ImGuiMouseCursor_Hand);
                }
            }

            const bool over_time_area =
                ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                io.MousePos.x >= o.x + kTrackX * s && io.MousePos.x <= o.x + track_end * s &&
                io.MousePos.y >= o.y + kRulerY * s && io.MousePos.y <= o.y + kTimeBottom * s;
            if ((over_time_area || bar_hovered) && (io.MouseWheel != 0.f || io.MouseWheelH != 0.f) &&
                !timeline_bar_drag_) {
                const ImGuiID wheel_owner = ImGui::GetID("##rail-timeline-wheel");
                ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, wheel_owner);
                ImGui::SetKeyOwner(ImGuiKey_MouseWheelX, wheel_owner);
                if (ImGui::GetKeyData(ImGuiMod_Alt)->Down)
                    ImGui::SetKeyOwner(ImGuiMod_Alt, wheel_owner, ImGuiInputFlags_LockUntilRelease);
                if (io.MouseWheel != 0.f) {
                    const float cur_span = span;
                    if (io.KeyShift) {
                        const float shift = -io.MouseWheel * cur_span * 0.1f;
                        set_view(timeline_view_start_ + shift, timeline_view_end_ + shift);
                    } else {
                        const float frac = std::clamp(
                            (io.MousePos.x - (o.x + kTrackX * s)) / std::max(1.f, track_w * s),
                            0.f, 1.f);
                        const float pivot = timeline_view_start_ + frac * cur_span;
                        const float next_span = std::clamp(
                            cur_span * std::pow(.85f, io.MouseWheel), min_view_span, full_range);
                        set_view(pivot - frac * next_span, pivot - frac * next_span + next_span);
                    }
                }
                if (io.MouseWheelH != 0.f) {
                    const float shift = -io.MouseWheelH * span * 0.1f;
                    set_view(timeline_view_start_ + shift, timeline_view_end_ + shift);
                }
            }
            if (over_time_area &&
                (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.f) ||
                 ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) &&
                !timeline_panning_ && (timeline_view_end_ - timeline_view_start_) < full_range) {
                timeline_panning_ = true;
                timeline_pan_anchor_ = io.MousePos.x;
                timeline_pan_start_ = timeline_view_start_;
                timeline_pan_end_ = timeline_view_end_;
            }
            if (timeline_panning_) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                    ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                    const float pan_span = timeline_pan_end_ - timeline_pan_start_;
                    const float shift =
                        -(io.MousePos.x - timeline_pan_anchor_) / std::max(1.f, track_w * s) *
                        pan_span;
                    set_view(timeline_pan_start_ + shift, timeline_pan_start_ + shift + pan_span);
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                } else {
                    timeline_panning_ = false;
                }
            }

            // Paint #ruler background, ticks, labels, In..Out band & white grips
            // Kara #ruler: #171717, a 1 px #29292D line as its last row, In..Out rgba(47,92,183,.42).
            constexpr float kRulerIn = kRulerH - 1.f;
            dl->AddRectFilled(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerIn),
                              IM_COL32(23, 23, 23, 255));
            dl->AddRectFilled(screen(kTrackX, kRulerY + kRulerIn), screen(track_end, kRulerY + kRulerH),
                              t::U32(t::border_default));
            dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerIn), true);
            if (loop_complete) {
                const float xi = std::max(kTrackX, x_of(view_of_tick(double(loop_in))));
                const float xo = std::min(track_end, x_of(view_of_tick(double(loop_out))));
                if (xo > xi) {
                    dl->AddRectFilled(screen(xi, kRulerY), screen(xo, kRulerY + kRulerIn),
                                      IM_COL32(47, 92, 183, 107));
                    record_part(kHiRange, screen(xi, kRulerY), screen(xo, kRulerY + kRulerIn));
                }
            }
            // Kara seconds-based STEPS ruler (00:00, 05:00, 10:00... with 5 px label offset).
            double major_sec = 60.0, minor_sec = 15.0;
            const double sec_span = shot ? double(span) : double(span) / rate;
            kara_ruler_step(double(track_w) / std::max(1e-6, sec_span), !shot, major_sec,
                            minor_sec);
            const double major_step = shot ? major_sec : major_sec * rate;
            const double minor_step = shot ? minor_sec : minor_sec * rate;
            const long long k_min_m =
                std::max(0LL, static_cast<long long>(std::ceil(double(timeline_view_start_) / minor_step)));
            const long long k_max_m =
                static_cast<long long>(std::floor((double(timeline_view_end_) + minor_step * 1e-4) / minor_step));
            for (long long k = k_min_m; k <= k_max_m; ++k) {
                const double t_sec = double(k) * minor_sec;
                const double ratio = t_sec / major_sec;
                const bool is_major = std::abs(ratio - std::round(ratio)) < 1e-4;
                const float x = x_of(double(k) * minor_step);
                if (x >= kTrackX - 1.f && x <= track_end + 1.f) {
                    dl->AddLine(screen(x, kRulerY + kRulerIn - (is_major ? 6.f : 3.f)),
                                screen(x, kRulerY + kRulerIn),
                                is_major ? IM_COL32(93, 93, 93, 255) : IM_COL32(55, 55, 55, 255), s);
                }
            }
            const float head_px_d = x_of(double(cursor_val));
            const float in_px_d = has_in ? x_of(view_of_tick(double(loop_in))) : -1e6f;
            const float out_px_d = has_out ? x_of(view_of_tick(double(loop_out))) : -1e6f;
            const long long k_min_M =
                std::max(0LL, static_cast<long long>(std::floor(double(timeline_view_start_) / major_step)));
            const long long k_max_M =
                static_cast<long long>(std::floor((double(timeline_view_end_) + major_step * 1e-4) / major_step));
            float last_label_right = kTrackX - 8.f;
            for (long long k = k_min_M; k <= k_max_M; ++k) {
                const double t_sec = double(k) * major_sec;
                const float x = x_of(double(k) * major_step);
                if (x < kTrackX - 2.f || x > track_end + 2.f)
                    continue;
                char label[32];
                if (shot)
                    std::snprintf(label, sizeof(label), major_sec < 1.0 ? "%.2f s" : "%.0f s",
                                  std::max(0.0, t_sec));
                else
                    format_replay_mmss(std::max(0.0, t_sec), label, sizeof(label));
                const float lw = k::TextWidth(label, k::Role::Small);
                float lx = x + 5.f;
                if (x > track_end - 36.f && x - lw - 5.f >= kTrackX + 4.f)
                    lx = x - lw - 5.f;
                // Keep 00:00 clear of the playhead cap when playhead sits at the start.
                if (k == 0 && head_px_d < kTrackX + 12.f)
                    lx = std::max(lx, head_px_d + 7.f);
                // Kara #20: keep ruler numbers clear of the In / Out brackets.
                if (has_in && lx < in_px_d + 6.f && lx + lw > in_px_d - 4.f) {
                    if (lx >= in_px_d - 2.f)
                        lx = in_px_d + 6.f;
                    else if (in_px_d - lw - 6.f >= last_label_right + 6.f)
                        lx = in_px_d - lw - 6.f;
                }
                if (has_out && lx < out_px_d + 6.f && lx + lw > out_px_d - 4.f) {
                    if (out_px_d - lw - 6.f >= last_label_right + 6.f)
                        lx = out_px_d - lw - 6.f;
                    else
                        lx = out_px_d + 6.f;
                }
                if (lx >= last_label_right + 6.f && lx + lw <= track_end - 2.f) {
                    k::PaintText(dl, k::Role::Small, label, screen(lx, kRulerY + 3.f), 13.f,
                                 t::U32(t::text_muted));
                    last_label_right = lx + lw;
                }
            }
            // Kara .grip: 3 px #D4D4D8 r1, In from its time rightwards, Out up to its time.
            if (has_in) {
                const float xi = x_of(view_of_tick(double(loop_in)));
                if (xi >= kTrackX - 2.f && xi <= track_end + 2.f)
                    dl->AddRectFilled(screen(xi, kRulerY), screen(xi + 3.f, kRulerY + kRulerIn),
                                      t::U32(loop_drag_ == 1 ? t::text_primary : t::pin_kill), s);
            }
            if (has_out) {
                const float xo = x_of(view_of_tick(double(loop_out)));
                if (xo >= kTrackX - 2.f && xo <= track_end + 2.f)
                    dl->AddRectFilled(screen(xo - 3.f, kRulerY), screen(xo, kRulerY + kRulerIn),
                                      t::U32(loop_drag_ == 2 ? t::text_primary : t::pin_kill), s);
            }
            dl->PopClipRect();

            // =================================================================
            // DEDICATED #cams LANE (above #kills, height = kLaneH)
            // =================================================================
            const float up_extra = std::max(0.f, kLaneH - 32.f);
            if (show_cams) {
                record_part(kPartCams, screen(kTrackX, kCamsY), screen(track_end, kCamsY + kCamsH));
                // Kara #cams: a 1 px #29292D line as the lane's last row.
                dl->AddRectFilled(screen(kTrackX, kCamsY + kCamsH - 1.f),
                                  screen(track_end, kCamsY + kCamsH), t::U32(t::border_default));
                if (cam_vis && !cam_vis->cameras().empty() && span > 0) {
                    const auto& cams = cam_vis->cameras();
                    const int n_cams = int(cams.size());
                    const float dt_c = std::clamp(io.DeltaTime, 0.f, 0.033f);
                    for (int ci = 0; ci < std::min(n_cams, 64); ++ci) {
                        const float goal = (ci == bar_active_cam) ? 1.f : 0.f;
                        if (reduced_motion_ || dt_c <= 0.f) {
                            d.cam_chip_on[ci] = goal;
                            d.cam_chip_vel[ci] = 0.f;
                        } else {
                            const float diff = goal - d.cam_chip_on[ci];
                            if (std::abs(diff) > 0.004f || std::abs(d.cam_chip_vel[ci]) > 0.04f) {
                                constexpr float w_c = 22.f;
                                d.cam_chip_vel[ci] +=
                                    (diff * w_c * w_c - 2.f * w_c * d.cam_chip_vel[ci]) * dt_c;
                                d.cam_chip_on[ci] += d.cam_chip_vel[ci] * dt_c;
                            } else {
                                d.cam_chip_on[ci] = goal;
                                d.cam_chip_vel[ci] = 0.f;
                            }
                        }
                    }
                    // Kara weighted PAVA crowd() over ALL cameras so chips stay centered when
                    // zoomed out and peel smoothly to exact true_x when zooming in.
                    struct Chip {
                        int idx;
                        float true_x;
                        float draw_x;
                        float w;
                        float on;
                        float tw;
                    };
                    std::vector<Chip> chips;
                    chips.reserve(std::size_t(n_cams));
                    std::vector<float> off(std::size_t(n_cams), 0.f);
                    for (int ci = 0; ci < n_cams; ++ci) {
                        const float cx = x_of(cam_view_of(ci));
                        char num_txt[12];
                        std::snprintf(num_txt, sizeof(num_txt), "%d", ci + 1);
                        const float tw = k::TextWidth(num_txt, k::Role::Chip);
                        const float on =
                            ci < 64 ? std::clamp(d.cam_chip_on[ci], 0.f, 1.f)
                                    : (ci == bar_active_cam ? 1.f : 0.f);
                        const float base_w =
                            18.f + up_extra * 0.2f + (18.f - up_extra * 0.06f) * on;
                        const float cw = std::max(base_w, tw + (on > 0.35f ? 22.f : 10.f));
                        chips.push_back({ci, cx, cx, cw, on, tw});
                        if (ci > 0)
                            off[std::size_t(ci)] =
                                off[std::size_t(ci - 1)] + (chips[std::size_t(ci - 1)].w + cw) * 0.5f + 2.f;
                    }
                    struct PavaBlock {
                        float s;
                        float w;
                        int n;
                    };
                    std::vector<PavaBlock> blocks;
                    blocks.reserve(std::size_t(n_cams));
                    for (int i = 0; i < n_cams; ++i) {
                        const float k_w = 1.f + 3.f * chips[std::size_t(i)].on;
                        PavaBlock b{(chips[std::size_t(i)].true_x - off[std::size_t(i)]) * k_w, k_w, 1};
                        while (!blocks.empty() && blocks.back().s / blocks.back().w > b.s / b.w) {
                            const PavaBlock q = blocks.back();
                            blocks.pop_back();
                            b.s += q.s;
                            b.w += q.w;
                            b.n += q.n;
                        }
                        blocks.push_back(b);
                    }
                    int bi_idx = 0;
                    for (const auto& b : blocks) {
                        const float base = b.s / b.w;
                        for (int k_i = 0; k_i < b.n; ++k_i, ++bi_idx)
                            chips[std::size_t(bi_idx)].draw_x = base + off[std::size_t(bi_idx)];
                    }
                    dl->PushClipRect(screen(kTrackX, kCamsY), screen(track_end, kCamsY + kCamsH), true);
                    int hovered_cam = -1;
                    auto lerp_u32 = [](ImU32 a, ImU32 b, float t_v) -> ImU32 {
                        const float u = std::clamp(t_v, 0.f, 1.f);
                        const auto ch = [&](int shift) -> int {
                            const float ca = float((a >> shift) & 0xFFu);
                            const float cb = float((b >> shift) & 0xFFu);
                            return std::clamp(int(std::lround(ca + (cb - ca) * u)), 0, 255);
                        };
                        return IM_COL32(ch(0), ch(8), ch(16), ch(24));
                    };
                    for (const auto& ch : chips) {
                        // Draw 1x4 #8b8b93 true-time stem ONLY when pushed aside > 3 px (Kara crowd()).
                        if (std::abs(ch.draw_x - ch.true_x) > 3.f &&
                            ch.true_x >= kTrackX - 2.f && ch.true_x <= track_end + 2.f) {
                            dl->AddLine(screen(ch.true_x, kCamsY + kCamsH - 4.f),
                                        screen(ch.true_x, kCamsY + kCamsH),
                                        IM_COL32(139, 139, 147, 255), s);
                        }
                        if (ch.draw_x + ch.w * 0.5f < kTrackX - 8.f ||
                            ch.draw_x - ch.w * 0.5f > track_end + 8.f)
                            continue;
                        const float chip_h =
                            std::min(kCamsH - 4.f, (18.f + 2.f * ch.on) + up_extra * 0.36f);
                        const float chip_y0 = kCamsY + (kCamsH - chip_h) * 0.5f;
                        const ImVec2 mn = screen(ch.draw_x - ch.w * 0.5f, chip_y0);
                        const ImVec2 mx = screen(ch.draw_x + ch.w * 0.5f, chip_y0 + chip_h);
                        const bool chov =
                            ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            io.MousePos.x >= mn.x && io.MousePos.x <= mx.x &&
                            io.MousePos.y >= mn.y && io.MousePos.y <= mx.y;
                        if (chov)
                            hovered_cam = ch.idx;
                        const ImU32 idle_fill = t::U32(t::bg_field_soft);
                        const ImU32 idle_rim =
                            t::U32(chov ? t::text_muted : t::check_on_rim);
                        const ImU32 idle_txt =
                            t::U32(chov ? t::text_primary : t::text_muted);
                        const ImU32 fill = lerp_u32(idle_fill, t::U32(t::playhead), ch.on);
                        const ImU32 rim = lerp_u32(idle_rim, t::U32(t::playhead), ch.on);
                        const ImU32 txt = lerp_u32(idle_txt, t::U32(t::bg_surface), ch.on);
                        dl->AddRectFilled(mn, mx, fill, 4.f * s);
                        kara_stroke_rect(dl, mn, mx, rim, 4.f * s, ImDrawFlags_RoundCornersAll, s);
                        char num_txt[12];
                        std::snprintf(num_txt, sizeof(num_txt), "%d", ch.idx + 1);
                        if (ch.on > 0.35f) {
                            // Kara .cam.now: the 12 px video icon, 3 px gap, the number.
                            const float icon_w = 12.f + up_extra * 0.1f;
                            const float gap = 3.f;
                            const float total_w = icon_w + gap + ch.tw;
                            const float start_x = mn.x + (ch.w - total_w) * 0.5f * s;
                            const float icon_cx = start_x + icon_w * 0.5f * s;
                            const float icon_cy = (mn.y + mx.y) * 0.5f;
                            draw_kara_video(dl, ImVec2(icon_cx, icon_cy), icon_w * s, txt, 0.8f * s);
                            k::PaintText(dl, k::Role::Chip, num_txt,
                                         ImVec2(start_x + (icon_w + gap) * s,
                                                mn.y + (chip_h - 13.f) * 0.5f * s),
                                         13.f, txt);
                        } else {
                            k::PaintText(dl, k::Role::Chip, num_txt,
                                         ImVec2(mn.x + (ch.w - ch.tw) * 0.5f * s,
                                                mn.y + (chip_h - 13.f) * 0.5f * s),
                                         13.f, txt);
                        }
                    }
                    dl->PopClipRect();
                    if (hovered_cam >= 0) {
                        char ctip[96];
                        std::snprintf(ctip, sizeof(ctip),
                                      "Camera %d \xC2\xB7 %.2f s\nClick to jump to this camera.",
                                      hovered_cam + 1, cams[std::size_t(hovered_cam)].time);
                        k::ShowTooltip(ctip);
                        if (!state.playing && !state.attach_preview && ImGui::IsMouseClicked(0)) {
                            const double target_tick = cam_tick_of(hovered_cam);
                            d.send(EditorAction::SelectCamera, double(hovered_cam));
                            if (!shot && valid_lite_seek_tick(target_tick, info.total_ticks))
                                d.send(EditorAction::SeekReplayTick, target_tick);
                        }
                    }
                }
            }

            // =================================================================
            // DEDICATED #kills LANE (below #cams, height = kLaneH)
            // =================================================================
            if (show_kills) {
                record_part(kPartKills, screen(kTrackX, kKillsY), screen(track_end, kKillsY + kKillsH));
                dl->AddRectFilled(screen(kTrackX, kKillsY + kKillsH - 1.f),
                                  screen(track_end, kKillsY + kKillsH), t::U32(t::border_default));
                int hovered = -1;
                float nearest = 8.f * s;
                const float pin_h = std::min(kKillsH - 4.f, 20.f + up_extra * 0.625f);
                const float pin_r = (3.f + up_extra * 0.0625f) * s;
                const float pin_w = (2.f + up_extra * 0.03f) * s;
                const float marker_top = o.y + (kKillsY + (kKillsH - pin_h) * 0.5f) * s;
                const float marker_bot = marker_top + pin_h * s;
                const float lane_top = o.y + kKillsY * s;
                const float lane_bot = o.y + (kKillsY + kKillsH) * s;
                if (!stage && kills_ready && span > 0) {
                    dl->PushClipRect(screen(kTrackX, kKillsY), screen(track_end, kKillsY + kKillsH),
                                     true);
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto& ev = events.kills[i];
                        const auto kind = replay_event_kind(ev, replay_player_filter_);
                        if (kind == ReplayEventKind::Hidden)
                            continue;
                        const double tv = view_of_tick(double(ev.tick));
                        if (tv < timeline_view_start_ || tv > timeline_view_end_)
                            continue;
                        const float x = o.x + x_of(tv) * s;
                        const bool is_kill = kind == ReplayEventKind::Kill;
                        const ImU32 color = t::U32(is_kill ? t::pin_kill : t::pin_death);
                        dl->AddLine(ImVec2(x, marker_top), ImVec2(x, marker_bot), color, pin_w);
                        dl->AddCircleFilled(
                            ImVec2(x, is_kill ? (marker_top + pin_r) : (marker_bot - pin_r)), pin_r,
                            color, 14);
                        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            io.MousePos.y >= lane_top && io.MousePos.y <= lane_bot &&
                            std::abs(io.MousePos.x - x) <= nearest) {
                            nearest = std::abs(io.MousePos.x - x);
                            hovered = int(i);
                        }
                    }
                    if (hovered >= 0) {
                        // 0.9.1: the pin under the pointer turns white and a little bigger.
                        const auto& ev = events.kills[hovered];
                        const bool is_kill =
                            replay_event_kind(ev, replay_player_filter_) == ReplayEventKind::Kill;
                        const float x = o.x + x_of(view_of_tick(double(ev.tick))) * s;
                        dl->AddLine(ImVec2(x, marker_top - s), ImVec2(x, marker_bot + s),
                                    t::U32(t::text_primary), pin_w + s);
                        dl->AddCircleFilled(
                            ImVec2(x, is_kill ? (marker_top + pin_r) : (marker_bot - pin_r)),
                            pin_r + 0.8f * s, t::U32(t::text_primary), 14);
                    }
                    dl->PopClipRect();
                }
                if (hovered >= 0) {
                    const auto& ev = events.kills[hovered];
                    const bool is_kill =
                        replay_event_kind(ev, replay_player_filter_) == ReplayEventKind::Kill;
                    char mmss[20], tip[256];
                    format_replay_mmss(double(ev.tick) / rate, mmss, sizeof(mmss));
                    std::snprintf(tip, sizeof(tip),
                                  "%s \xC2\xB7 %s (tick %d)\n%s killed %s\nClick to jump here.",
                                  is_kill ? "Kill" : "Death", mmss, int(ev.tick),
                                  replay_player_name(events, ev.killer),
                                  replay_player_name(events, ev.victim));
                    k::ShowTooltip(tip);
                    if (!state.playing && !state.attach_preview && ImGui::IsMouseClicked(0))
                        d.send(EditorAction::SeekReplayTick, double(ev.tick));
                }
            }

            // =================================================================
            // WHITE #FFFFFF PLAYHEAD (#head) spanning #ruler + #cams + #kills
            // =================================================================
            {
                const float px_d = x_of(double(cursor_val));
                if (px_d >= kTrackX - 1.f && px_d <= track_end + 1.f) {
                    dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kTimeBottom), true);
                    const float cx = std::round(o.x + px_d * s) + 0.5f;
                    const ImU32 ph = t::U32(t::playhead);
                    dl->AddLine(ImVec2(cx, o.y + kRulerY * s), ImVec2(cx, o.y + kTimeBottom * s), ph,
                                2.f * s);
                    dl->AddRectFilled(ImVec2(cx - 5.f * s, o.y + kRulerY * s),
                                      ImVec2(cx + 5.f * s, o.y + (kRulerY + 8.f) * s), ph, 2.f * s);
                    dl->PopClipRect();
                }
            }

            // =================================================================
            // #side VERTICAL LANE-HEIGHT RESIZER (x = 1084..1100, 24..64 px)
            // =================================================================
            if (show_side) {
                const float side_x = 1084.f;
                const ImVec2 s_min = screen(side_x, kRulerY);
                const ImVec2 s_max = screen(side_x + 16.f, kTimeBottom);
                record_part(kPartSide, s_min, s_max);
                ImGui::SetCursorScreenPos(s_min);
                ImGui::InvisibleButton("##kara-side-resizer",
                                       ImVec2(16.f * s, (kTimeBottom - kRulerY) * s));
                const bool shov = ImGui::IsItemHovered();
                if (shov || d.bar_side_dragging)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                if (shov && ImGui::IsMouseDoubleClicked(0)) {
                    d.bar_lane_h = 32.f;
                    d.bar_side_dragging = false;
                } else if (shov && ImGui::IsMouseClicked(0)) {
                    d.bar_side_dragging = true;
                    d.bar_side_grab_y = io.MousePos.y;
                    d.bar_side_origin_h = d.bar_lane_h;
                }
                if (d.bar_side_dragging) {
                    if (ImGui::IsMouseDown(0)) {
                        const float dy = (d.bar_side_grab_y - io.MousePos.y) / s;
                        d.bar_lane_h = std::clamp(d.bar_side_origin_h + dy, 24.f, 64.f);
                    } else {
                        d.bar_side_dragging = false;
                    }
                }
                dl->AddRectFilled(ImVec2(s_min.x + 2.f * s, s_min.y + 2.f * s),
                                  ImVec2(s_max.x - 2.f * s, s_max.y - 2.f * s),
                                  IM_COL32(52, 52, 58, 255), 6.f * s);
                const float kcx = (s_min.x + s_max.x) * 0.5f;
                const ImU32 kcol = t::U32(shov || d.bar_side_dragging ? t::text_primary : t::text_muted);
                for (float ky : {s_min.y + 8.f * s, s_max.y - 8.f * s}) {
                    dl->AddCircleFilled(ImVec2(kcx, ky), 7.f * s, t::U32(t::bg_field_soft), 18);
                    dl->AddCircle(ImVec2(kcx, ky), 7.f * s, kcol, 18, s);
                }
                if (shov && !d.bar_side_dragging)
                    k::ShowTooltip("Drag to resize lane height (double-click to reset to 32 px).");
            }

            // =================================================================
            // #preview COMBINED ZOOM + MINIMAP STRIP (20 px tall, 10 px pill)
            // =================================================================
            if (show_preview) {
                float tx0 = 0.f, tx1 = 0.f;
                preview_thumb_of(tx0, tx1);
                const float rad = kBarH * 0.5f * s;
                const ImVec2 b_min = screen(kTrackX, kBarY);
                const ImVec2 b_max = screen(track_end, kBarY + kBarH);
                record_part(kPartPreview, b_min, b_max);
                record_part(kPartFights, b_min, b_max);
                // Kara .strip .bg: #0E0E0E + 1 px #29292D, r10; its marks inset 1 px.
                dl->AddRectFilled(b_min, b_max, t::U32(t::bg_field), rad);
                // Played fill
                const float play_x =
                    kTrackX + std::clamp((cursor_val - range_min) / full_range, 0.f, 1.f) * track_w;
                if (play_x > kTrackX + 2.f)
                    dl->AddRectFilled(screen(kTrackX + 1.f, kBarY + 1.f),
                                      screen(play_x, kBarY + kBarH - 1.f),
                                      IM_COL32(166, 166, 166, 15), rad, ImDrawFlags_RoundCornersLeft);
                // Warm amber fight-cluster bands (>= 4 kills in 12 s)
                if (!shot && !stage && part_visible(d.bar_hidden_mask, kPartFights)) {
                    const ImU32 fcol = d.customise_hover_part == kPartFights
                                           ? IM_COL32(245, 166, 76, 128)
                                           : IM_COL32(245, 166, 76, 46);
                    for (const auto& fc : fights) {
                        const float fa = std::clamp(
                            (float(fc.start_tick) - range_min) / full_range, 0.f, 1.f);
                        const float fb = std::clamp(
                            (float(fc.end_tick) - range_min) / full_range, 0.f, 1.f);
                        const float fx0 = kTrackX + fa * track_w;
                        const float fx1 = std::max(fx0 + 4.f, kTrackX + fb * track_w);
                        dl->AddRectFilled(screen(fx0, kBarY + 1.f),
                                          screen(fx1, kBarY + kBarH - 1.f), fcol, 2.f * s);
                    }
                }
                // In..Out tint on minimap
                if (loop_complete) {
                    const float ia = std::clamp(
                        float((view_of_tick(double(loop_in)) - range_min) / full_range), 0.f, 1.f);
                    const float ib = std::clamp(
                        float((view_of_tick(double(loop_out)) - range_min) / full_range), 0.f, 1.f);
                    dl->AddRectFilled(screen(kTrackX + ia * track_w, kBarY + 1.f),
                                      screen(kTrackX + ib * track_w, kBarY + kBarH - 1.f),
                                      IM_COL32(166, 166, 166, 26));
                }
                // Kill / death / mark ticks on minimap
                if (!shot && !stage && kills_ready) {
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto kind = replay_event_kind(events.kills[i], replay_player_filter_);
                        if (kind == ReplayEventKind::Hidden)
                            continue;
                        const float ex = kTrackX +
                                         std::clamp((float(events.kills[i].tick) - range_min) / full_range,
                                                    0.f, 1.f) *
                                             track_w;
                        const ImU32 ec = kind == ReplayEventKind::Kill ? t::U32(t::pin_kill)
                                                                       : t::U32(t::pin_death);
                        dl->AddRectFilled(screen(std::round(ex) - 1.f, kBarY + 5.f),
                                          screen(std::round(ex), kBarY + kBarH - 5.f), ec);
                    }
                }
                if (loop_ws_) {
                    const std::uint32_t mc = std::min(loop_ws_->marker_count, dw::kMaxMarkers);
                    for (std::uint32_t i = 0; i < mc; ++i) {
                        const float mx_m =
                            kTrackX +
                            std::clamp(float((view_of_tick(double(loop_ws_->markers[i].tick)) - range_min) /
                                             full_range),
                                       0.f, 1.f) *
                                track_w;
                        dl->AddRectFilled(screen(std::round(mx_m) - 1.f, kBarY + 5.f),
                                          screen(std::round(mx_m) + 1.f, kBarY + kBarH - 5.f),
                                          IM_COL32(245, 166, 76, 255));
                    }
                }
                kara_stroke_rect(dl, b_min, b_max, t::U32(t::border_default), rad,
                                 ImDrawFlags_RoundCornersAll, s);
                // View window outline + round 18x18 handles
                dl->AddRect(screen(tx0, kBarY + 1.f), screen(tx1, kBarY + kBarH - 1.f),
                            t::U32(bar_hovered || timeline_bar_drag_ ? t::text_hover : t::text_muted),
                            9.f * s, 0, s);
                for (int hi = 0; hi < 2; ++hi) {
                    const float hx = hi == 0 ? (tx0 + 9.f) : (tx1 - 9.f);
                    const bool hhot =
                        timeline_bar_drag_ == (hi + 2) || (bar_hovered && bar_part == (hi + 2));
                    dl->AddCircleFilled(screen(hx, kBarY + kBarH * 0.5f), 9.f * s,
                                        t::U32(t::bg_field_soft), 20);
                    dl->AddCircle(screen(hx, kBarY + kBarH * 0.5f), 9.f * s,
                                  hhot ? t::U32(t::text_primary) : IM_COL32(148, 148, 148, 255), 20, s);
                }
                // White playhead tick on minimap
                dl->AddLine(screen(play_x, kBarY - 2.f), screen(play_x, kBarY + kBarH + 2.f),
                            t::U32(t::playhead), 2.f * s);
                if (bar_hovered && timeline_bar_drag_ == 0)
                    k::ShowTooltip("Drag window to pan \xC2\xB7 Drag round ends to zoom \xC2\xB7 Double-click to fit.");
            }

            // =================================================================
            // #bottom ROW (y = kBottomY..kBottomY+34, Kara v5 1:1)
            // Left: FOV | Player [Hero v | < >] | Camera [Cam n/N | < >] | Seek here
            // Right: Pause after capture | [Play cinematic] (Primary blue)
            // =================================================================
            float bx = kLeftX;

            // 1. FOV readout / scrubbable drag field
            if (part_visible(d.bar_hidden_mask, kPartFov)) {
                // Kara: "FOV" #A6A6A6, 10 px, then a 64 px box with the value centred, 500 white.
                const ImVec2 fmin = screen(bx, kBottomY);
                constexpr float kFovBoxW = 66.f;
                k::PaintText(dl, k::Role::Body, "FOV", screen(bx, kBottomY + 9.5f), 15.f,
                             t::U32(t::text_muted));
                bx += std::ceil(k::TextWidth("FOV")) + 10.f;
                auto& fov = d.number("##lite-fov", state.horizontal_fov);
                f::Inert off(!state.paused || state.playing || state.attach_preview ||
                             !state.manual_active || state.horizontal_fov <= 0);
                k::At(bx, kBottomY);
                // Kara's box is 64; the field keeps 13 px each side (her .dk-num 12), so 66 here
                // shows "90.00" and its degree sign whole.
                auto e = f::DragField("##lite-fov", &fov.value, .1, 90, kFovBoxW, false, 0.0, true,
                                      "\xC2\xB0", 34.f);
                fov.active = e.active;
                loop_rects_[kLoopFov] = ImVec4(fmin.x, fmin.y, ImGui::GetItemRectMax().x,
                                               ImGui::GetItemRectMax().y);
                record_part(kPartFov, fmin, ImGui::GetItemRectMax());
                if (e.released && !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled)) {
                    const auto factor = lite_fov_factor(state.horizontal_fov, fov.value);
                    if (std::isfinite(factor))
                        editor_request_framing_factor(factor);
                }
                bx += kFovBoxW + 10.f;
            }

            // 2. Joined Player dropdown stepper [20x20 HeroIcon PlayerName v | < >]
            if (!stage && part_visible(d.bar_hidden_mask, kPartPlayer)) {
                auto paint_hero_avatar = [&](ImDrawList* draw, ImVec2 a0, ImVec2 a1,
                                             const char* model_path, const char* fallback_label) {
                    const float rr = 3.f * s;
                    const ImTextureID tex = k::HeroPortraitTexture(model_path);
                    if (tex) {
                        draw->AddImageRounded(tex, a0, a1, ImVec2(0.f, 0.f), ImVec2(1.f, 1.f),
                                              IM_COL32(255, 255, 255, 255), rr);
                        draw->AddRect(ImVec2(a0.x + 0.5f * s, a0.y + 0.5f * s),
                                      ImVec2(a1.x - 0.5f * s, a1.y - 0.5f * s),
                                      IM_COL32(255, 255, 255, 24), std::max(0.f, rr - 0.5f * s), 0,
                                      s);
                        return;
                    }
                    draw->AddRectFilled(a0, a1, IM_COL32(34, 34, 40, 255), rr);
                    draw->AddRect(ImVec2(a0.x + 0.5f * s, a0.y + 0.5f * s),
                                  ImVec2(a1.x - 0.5f * s, a1.y - 0.5f * s),
                                  t::U32(t::border_default), std::max(0.f, rr - 0.5f * s), 0, s);
                    char initial[2]{'?', '\0'};
                    if (fallback_label) {
                        for (const unsigned char* p =
                                 reinterpret_cast<const unsigned char*>(fallback_label);
                             *p; ++p) {
                            if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                                (*p >= '0' && *p <= '9')) {
                                initial[0] =
                                    (*p >= 'a' && *p <= 'z') ? char(*p - 'a' + 'A') : char(*p);
                                break;
                            }
                        }
                    }
                    const float iw = k::TextWidth(initial, k::Role::Small) * s;
                    k::PaintText(draw, k::Role::Small, initial,
                                 ImVec2((a0.x + a1.x - iw) * 0.5f,
                                        (a0.y + a1.y - 14.f * s) * 0.5f),
                                 14.f, t::U32(t::text_muted));
                };

                // Kara .box [#who 140 (20 px portrait r3, 8 gap, name 400 white "...", down #A6A6A6) |
                //   vr | 2 + two 28 px arrows + 2]: 203 wide.
                const float pw_name = 141.f;
                const float pw_tot = pw_name + 1.f + 61.f;
                const ImVec2 p0 = screen(bx, kBottomY);
                const ImVec2 p1 = screen(bx + pw_tot, kBottomY + 34.f);
                record_part(kPartPlayer, p0, p1);
                dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 4.f * s);
                const char* pname =
                    player >= 0 ? replay_player_name(events, replay_player_filter_) : "Players";
                char sel_model[128]{};
                if (player >= 0)
                    editor_player_hero_model(unsigned(replay_player_filter_), sel_model,
                                             sizeof(sel_model));
                const char* sel_hero = sel_model[0] ? attach_hero_name(sel_model) : nullptr;
                ImGui::SetCursorScreenPos(p0);
                const bool pdrop_clk =
                    ImGui::InvisibleButton("##kara-player-drop", ImVec2(pw_name * s, 34.f * s));
                const bool pdrop_hov = ImGui::IsItemHovered();
                const bool pmenu_open = ImGui::IsPopupOpen("##kara-player-menu");
                if ((pdrop_hov || pmenu_open) && !players.empty())
                    dl->AddRectFilled(ImVec2(p0.x + s, p0.y + s),
                                      ImVec2(p0.x + pw_name * s, p1.y - s),
                                      t::U32(t::bg_field_soft), 3.f * s);
                // Kara picture picker rule: 8 px left inset, 20x20 rounded hero head, 8 px gap.
                paint_hero_avatar(dl, screen(bx + 9.f, kBottomY + 7.f),
                                  screen(bx + 29.f, kBottomY + 27.f), sel_model,
                                  sel_hero ? sel_hero : pname);
                char pfit[64]{};
                fit_text_ellipsis(pname, pw_name - 1.f - 8.f - 20.f - 8.f - 8.f - 16.f - 8.f,
                                  k::Role::Body, pfit, sizeof(pfit));
                k::PaintText(dl, k::Role::Body, pfit, screen(bx + 37.f, kBottomY + 9.5f), 15.f,
                             t::U32(players.empty() ? t::text_dim : t::text_primary));
                draw_kara_down16(dl, screen(bx + pw_name - 16.f, kBottomY + 17.f), s,
                                 t::U32(t::text_muted));
                if (pdrop_hov && !pmenu_open && !players.empty()) {
                    char ptip[160]{};
                    if (sel_hero && *sel_hero)
                        std::snprintf(ptip, sizeof(ptip), "%s \xC2\xB7 %s\nClick to switch player.",
                                      pname, sel_hero);
                    else
                        std::snprintf(ptip, sizeof(ptip), "%s\nClick to switch player.", pname);
                    k::ShowTooltip(ptip);
                }
                if (pdrop_clk && !players.empty())
                    ImGui::OpenPopup("##kara-player-menu");

                // Kara .dk-menu dropdown: bg_surface, 1 px border_default, radius 6, shadow,
                // 30 px rows with 20x20 hero head icons, PlayerName · HeroName, and K/D.
                if (ImGui::IsPopupOpen("##kara-player-menu")) {
                    struct PlayerRowInfo {
                        int pid = 0;
                        const char* name = "";
                        const char* hero = nullptr;
                        char model[128]{};
                        char kd[24]{};
                        float name_w = 0.f;
                        float hero_w = 0.f;
                        float kd_w = 0.f;
                    };
                    std::vector<PlayerRowInfo> rows;
                    rows.reserve(players.size());
                    const k::ListLook& L = k::DropdownListLook();
                    const float pad_d = L.pad;
                    const float row_h_d = L.rowH;
                    float max_row_w = 248.f;
                    for (std::size_t pi = 0; pi < players.size(); ++pi) {
                        PlayerRowInfo row{};
                        row.pid = players[pi];
                        row.name = replay_player_name(events, row.pid);
                        if (editor_player_hero_model(unsigned(row.pid), row.model,
                                                     sizeof(row.model)))
                            row.hero = attach_hero_name(row.model);
                        unsigned pk = 0, pd = 0;
                        for (unsigned ei = 0; ei < events.count; ++ei) {
                            const auto ek = replay_event_kind(events.kills[ei], row.pid);
                            pk += ek == ReplayEventKind::Kill;
                            pd += ek == ReplayEventKind::Death;
                        }
                        std::snprintf(row.kd, sizeof(row.kd), "%uK / %uD", pk, pd);
                        row.name_w = std::ceil(k::TextWidth(row.name, k::Role::BodyMedium));
                        if (row.hero && *row.hero) {
                            char sep_hero[80]{};
                            std::snprintf(sep_hero, sizeof(sep_hero), " \xC2\xB7 %s", row.hero);
                            row.hero_w = std::ceil(k::TextWidth(sep_hero, k::Role::Small));
                        }
                        row.kd_w = std::ceil(k::TextWidth(row.kd, k::Role::Small));
                        const float wanted_w = 8.f + 20.f + 8.f + std::min(row.name_w, 190.f) +
                                               row.hero_w + 18.f + row.kd_w + 22.f;
                        max_row_w = std::max(max_row_w, wanted_w);
                        rows.push_back(row);
                    }
                    const float pop_w_d = std::clamp(max_row_w + pad_d * 2.f, 260.f, 416.f);
                    const float content_h_d = float(rows.size()) * row_h_d + pad_d * 2.f;
                    const float pop_w = std::round(pop_w_d * s);
                    const float max_pop_h =
                        std::max(120.f * s, std::min(420.f * s, io.DisplaySize.y - 24.f * s));
                    const bool scrollable = content_h_d * s > max_pop_h + 1.f;
                    const float pop_h = std::round(std::min(content_h_d * s, max_pop_h));
                    ImVec2 pop_pos(std::round(p0.x), std::round(p0.y - 5.f * s - pop_h));
                    if (pop_pos.y < 8.f * s)
                        pop_pos.y = std::round(p1.y + 5.f * s);
                    pop_pos.x = std::clamp(pop_pos.x, 8.f * s,
                                           std::max(8.f * s, io.DisplaySize.x - pop_w - 8.f * s));
                    pop_pos.y = std::clamp(pop_pos.y, 8.f * s,
                                           std::max(8.f * s, io.DisplaySize.y - pop_h - 8.f * s));
                    ImGui::SetNextWindowPos(pop_pos, ImGuiCond_Always);
                    ImGui::SetNextWindowSize(ImVec2(pop_w, pop_h), ImGuiCond_Always);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
                    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
                    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                    const ImGuiWindowFlags pop_flags =
                        ImGuiWindowFlags_NoBackground |
                        (scrollable ? ImGuiWindowFlags_None
                                    : (ImGuiWindowFlags_NoScrollbar |
                                       ImGuiWindowFlags_NoScrollWithMouse));
                    if (ImGui::BeginPopup("##kara-player-menu", pop_flags)) {
                        ImDrawList* pdl = ImGui::GetWindowDrawList();
                        const ImVec2 win_p = ImGui::GetWindowPos();
                        const ImVec2 win_sz = ImGui::GetWindowSize();
                        const ImRect frame_box(win_p,
                                               ImVec2(win_p.x + win_sz.x, win_p.y + win_sz.y));
                        k::DropShadow(pdl, frame_box, L.radius,
                                      L.shadow.w > 0.f ? L.shadow : ImVec4(0.f, 0.f, 0.f, 0.50f),
                                      L.shadowBlur > 0.f ? L.shadowBlur : 20.f,
                                      L.shadowY > 0.f ? L.shadowY : 6.f);
                        pdl->AddRectFilled(frame_box.Min, frame_box.Max, t::U32(L.bg),
                                           L.radius * s);
                        const float bt = std::max(1.f, std::round(s));
                        pdl->AddRect(ImVec2(frame_box.Min.x + bt * 0.5f,
                                            frame_box.Min.y + bt * 0.5f),
                                     ImVec2(frame_box.Max.x - bt * 0.5f,
                                            frame_box.Max.y - bt * 0.5f),
                                     t::U32(L.border), std::max(0.f, L.radius * s - bt * 0.5f), 0,
                                     bt);
                        const float pad_px = pad_d * s;
                        const float row_h_px = row_h_d * s;
                        const float inner_w = win_sz.x - pad_px * 2.f - (scrollable ? 10.f * s : 0.f);
                        const ImVec2 list_origin = ImGui::GetCursorScreenPos();
                        for (std::size_t ri = 0; ri < rows.size(); ++ri) {
                            const auto& row = rows[ri];
                            const ImVec2 r0(list_origin.x + pad_px,
                                            list_origin.y + pad_px + row_h_px * float(ri));
                            const ImVec2 r1(r0.x + inner_w, r0.y + row_h_px);
                            ImGui::SetCursorScreenPos(r0);
                            ImGui::PushID(int(ri));
                            const bool clicked =
                                ImGui::InvisibleButton("##pl-row", ImVec2(inner_w, row_h_px));
                            const bool hovered = ImGui::IsItemHovered();
                            ImGui::PopID();
                            const bool selected = row.pid == replay_player_filter_;
                            if (hovered || selected) {
                                pdl->AddRectFilled(
                                    r0, r1, t::U32(hovered ? L.rowHover : L.rowSelected),
                                    L.rowRadius * s);
                            }
                            const ImVec2 av0(r0.x + 8.f * s, r0.y + (row_h_px - 20.f * s) * 0.5f);
                            const ImVec2 av1(av0.x + 20.f * s, av0.y + 20.f * s);
                            paint_hero_avatar(pdl, av0, av1, row.model,
                                              row.hero ? row.hero : row.name);
                            const float right_zone_d = row.kd_w + 26.f;
                            const float left_budget_d =
                                std::max(40.f, inner_w / s - 36.f - right_zone_d - 10.f);
                            const float hero_budget_d =
                                (row.hero && *row.hero) ? std::min(row.hero_w, left_budget_d * 0.45f)
                                                        : 0.f;
                            const float name_budget_d =
                                std::max(36.f, left_budget_d - hero_budget_d);
                            char fit_name[72]{};
                            fit_text_ellipsis(row.name, name_budget_d, k::Role::BodyMedium,
                                              fit_name, sizeof(fit_name));
                            const float text_x = r0.x + 36.f * s;
                            k::PaintText(pdl, k::Role::BodyMedium, fit_name,
                                         ImVec2(text_x, r0.y + (row_h_px - 18.f * s) * 0.5f), 18.f,
                                         t::U32(hovered || selected ? t::text_primary
                                                                    : ImVec4(0.90f, 0.90f, 0.92f, 1.f)));
                            if (row.hero && *row.hero && hero_budget_d > 14.f) {
                                char sep_hero[80]{};
                                std::snprintf(sep_hero, sizeof(sep_hero), " \xC2\xB7 %s", row.hero);
                                char fit_hero[80]{};
                                fit_text_ellipsis(sep_hero, hero_budget_d, k::Role::Small, fit_hero,
                                                  sizeof(fit_hero));
                                const float actual_name_w =
                                    k::TextWidth(fit_name, k::Role::BodyMedium) * s;
                                k::PaintText(pdl, k::Role::Small, fit_hero,
                                             ImVec2(text_x + actual_name_w,
                                                    r0.y + (row_h_px - 14.f * s) * 0.5f + 0.5f * s),
                                             14.f, t::U32(t::text_muted));
                            }
                            const float kd_x = r1.x - (row.kd_w + 24.f) * s;
                            k::PaintText(pdl, k::Role::Small, row.kd,
                                         ImVec2(kd_x, r0.y + (row_h_px - 14.f * s) * 0.5f + 0.5f * s),
                                         14.f, t::U32(t::text_dim));
                            if (selected) {
                                const float cx = r1.x - 12.f * s;
                                const float cy = (r0.y + r1.y) * 0.5f;
                                const ImVec2 chk[3]{ImVec2(cx - 4.f * s, cy),
                                                    ImVec2(cx - 1.2f * s, cy + 3.f * s),
                                                    ImVec2(cx + 4.2f * s, cy - 3.2f * s)};
                                pdl->AddPolyline(chk, 3, t::U32(t::text_primary), ImDrawFlags_None,
                                                 1.5f * s);
                            }
                            if (clicked) {
                                replay_player_filter_ = row.pid;
                                if (state.ready && !state.busy && !state.playing &&
                                    !state.attach_preview)
                                    d.send(EditorAction::FocusReplayPlayer, row.pid);
                                ImGui::CloseCurrentPopup();
                            }
                        }
                        ImGui::SetCursorScreenPos(list_origin);
                        ImGui::Dummy(ImVec2(win_sz.x, content_h_d * s));
                        ImGui::EndPopup();
                    }
                    ImGui::PopStyleColor();
                    ImGui::PopStyleVar(3);
                }
                dl->AddRectFilled(screen(bx + pw_name, kBottomY + 1.f),
                                  screen(bx + pw_name + 1.f, kBottomY + 33.f), t::U32(t::border_default));
                kara_stroke_rect(dl, p0, p1, t::U32(t::border_default), 4.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                const bool pdis = players.empty() || state.playing || state.attach_preview;
                for (int dir = -1; dir <= 1; dir += 2) {
                    const float ax = bx + pw_name + 3.f + (dir < 0 ? 0.f : 28.f);
                    const ImVec2 a0 = screen(ax, kBottomY + 3.f);
                    const ImVec2 a1 = screen(ax + 28.f, kBottomY + 31.f);
                    ImGui::SetCursorScreenPos(a0);
                    const bool aclk = ImGui::InvisibleButton(
                        dir < 0 ? "##previous-player" : "##next-player", ImVec2(28.f * s, 28.f * s));
                    const bool ahov = ImGui::IsItemHovered();
                    if (ahov && !pdis)
                        dl->AddRectFilled(a0, a1, IM_COL32(28, 28, 31, 255), 4.f * s);
                    draw_transport_glyph(dl, ImVec2((a0.x + a1.x) * 0.5f, (a0.y + a1.y) * 0.5f), s,
                                         dir < 0 ? 1 : 4,
                                         pdis ? fade_u32(t::U32(t::text_muted), .35f)
                                              : t::U32(ahov ? t::text_primary : t::text_muted));
                    if (aclk && !pdis) {
                        player = (player + int(players.size()) + dir) % int(players.size());
                        replay_player_filter_ = players[player];
                        d.send(EditorAction::FocusReplayPlayer, replay_player_filter_);
                    }
                }
                bx += pw_tot + 10.f;
            }

            // 3. Joined Camera stepper [CamIcon Camera n/N | < >]
            if (part_visible(d.bar_hidden_mask, kPartCamera)) {
                // Kara .box [video 16 + "Camera " white + "4/5" dim (min 20) padded 8 | vr | arrows].
                char cam_num[32];
                const unsigned total_cams =
                    (cam_vis && !cam_vis->cameras().empty())
                        ? static_cast<unsigned>(cam_vis->cameras().size())
                        : state.camera_count;
                if (total_cams > 0) {
                    if (cam_vis && !cam_vis->cameras().empty()) {
                        if (bar_active_cam >= 0)
                            std::snprintf(cam_num, sizeof(cam_num), "%d/%u", bar_active_cam + 1,
                                          total_cams);
                        else
                            std::snprintf(cam_num, sizeof(cam_num), "-/%u", total_cams);
                    } else {
                        std::snprintf(cam_num, sizeof(cam_num), "%u/%u",
                                      std::min(state.selected_camera + 1u, total_cams), total_cams);
                    }
                } else {
                    std::snprintf(cam_num, sizeof(cam_num), "0");
                }
                const float cam_word_w = k::TextWidth("Camera ");
                const float cw_lbl = 1.f + 8.f + 16.f + 5.f + std::ceil(cam_word_w) +
                                     std::max(20.f, std::ceil(k::TextWidth(cam_num))) + 8.f;
                const float cw_tot = cw_lbl + 1.f + 61.f;
                const ImVec2 c0 = screen(bx, kBottomY);
                const ImVec2 c1 = screen(bx + cw_tot, kBottomY + 34.f);
                record_part(kPartCamera, c0, c1);
                dl->AddRectFilled(c0, c1, t::U32(t::bg_field), 4.f * s);
                kara_stroke_rect(dl, c0, c1, t::U32(t::border_default), 4.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                draw_kara_video(dl, screen(bx + 17.f, kBottomY + 17.f), 16.f * s,
                                t::U32(state.camera_count ? t::text_primary : t::text_dim), 0.8f * s * 16.f / 12.f);
                k::PaintText(dl, k::Role::Body, "Camera ", screen(bx + 30.f, kBottomY + 9.5f), 15.f,
                             t::U32(state.camera_count ? t::text_primary : t::text_dim));
                k::PaintText(dl, k::Role::Body, cam_num, screen(bx + 30.f + cam_word_w, kBottomY + 9.5f),
                             15.f, t::U32(t::text_dim));
                dl->AddRectFilled(screen(bx + cw_lbl, kBottomY + 1.f),
                                  screen(bx + cw_lbl + 1.f, kBottomY + 33.f), t::U32(t::border_default));
                const bool cdis =
                    !state.paused || state.playing || state.attach_preview || !state.camera_count;
                for (int dir = -1; dir <= 1; dir += 2) {
                    const float ax = bx + cw_lbl + 3.f + (dir < 0 ? 0.f : 28.f);
                    const ImVec2 a0 = screen(ax, kBottomY + 3.f);
                    const ImVec2 a1 = screen(ax + 28.f, kBottomY + 31.f);
                    ImGui::SetCursorScreenPos(a0);
                    const bool aclk = ImGui::InvisibleButton(
                        dir < 0 ? "##prev-camera" : "##next-camera", ImVec2(28.f * s, 28.f * s));
                    const bool ahov = ImGui::IsItemHovered();
                    if (ahov && !cdis)
                        dl->AddRectFilled(a0, a1, IM_COL32(28, 28, 31, 255), 4.f * s);
                    draw_transport_glyph(dl, ImVec2((a0.x + a1.x) * 0.5f, (a0.y + a1.y) * 0.5f), s,
                                         dir < 0 ? 1 : 4,
                                         cdis ? fade_u32(t::U32(t::text_muted), .35f)
                                              : t::U32(ahov ? t::text_primary : t::text_muted));
                    if (ahov)
                        k::ShowTooltip(dir < 0 ? "Previous camera \xC2\xB7 Page Up"
                                               : "Next camera \xC2\xB7 Page Down");
                    if (aclk && !cdis)
                        d.send(dir < 0 ? EditorAction::PreviousView : EditorAction::NextView);
                }
                bx += cw_tot + 10.f;
            }

            // 4. Seek here box button
            if (part_visible(d.bar_hidden_mask, kPartSeek)) {
                const float sw = std::ceil(k::TextWidth("Seek here", k::Role::BodyMedium)) + 26.f;
                const ImVec2 s0 = screen(bx, kBottomY);
                const ImVec2 s1 = screen(bx + sw, kBottomY + 34.f);
                record_part(kPartSeek, s0, s1);
                ImGui::SetCursorScreenPos(s0);
                const bool sdis = state.playing || state.attach_preview || !state.camera_count;
                const bool sclk = ImGui::InvisibleButton("Seek here###kara-seek-here",
                                                         ImVec2(sw * s, 34.f * s));
                const bool shov = ImGui::IsItemHovered();
                paint_box(s0, s1, shov, sdis);
                k::PaintText(dl, k::Role::BodyMedium, "Seek here", ImVec2(s0.x + 13.f * s, s0.y + 9.5f * s),
                             15.f, fade_u32(t::U32(t::text_primary), sdis ? .35f : 1.f));
                if (shov)
                    k::ShowTooltip("See what the path camera sees here");
                if (sclk && !sdis) {
                    const double target_s =
                        shot ? double(lite_shot_time_)
                             : (have_info && have_rate
                                    ? std::max(0.0, double(cursor_tick - info.start_tick) / rate)
                                    : 0.0);
                    d.send(EditorAction::SeekShot, target_s);
                }
                bx += sw + 10.f;
            }

            // Right side of #bottom: Pause after capture + Play cinematic (ONE Primary blue button!)
            float rx = kRightX;
            const bool can_stop_play = state.playing && !locked;
            const bool can_start_play =
                state.camera_count >= 2 && have_list && !state.playing && state.paused &&
                !state.attach_preview && !locked && !cinematic_preparing_;
            if (part_visible(d.bar_hidden_mask, kPartCine)) {
                const char* cine_lbl = can_stop_play ? "Stop cinematic" : "Play cinematic";
                const float cw = std::ceil(k::TextWidth(cine_lbl, k::Role::BodyMedium)) + 32.f;
                rx -= cw;
                k::At(rx, kBottomY);
                if (k::Button(can_stop_play ? "Stop cinematic###rail-play-cinematic"
                                            : "Play cinematic###rail-play-cinematic",
                              cw, k::Btn::Primary, !(can_stop_play || can_start_play))) {
                    if (can_stop_play) {
                        cinematic_preparing_ = false;
                        d.send(EditorAction::Stop);
                    } else {
                        EditorCinematicStatus previous{};
                        if (editor_cinematic_status(previous) &&
                            (!cinematic_token_ ||
                             std::int32_t(previous.token - cinematic_token_) > 0))
                            cinematic_token_ = previous.token;
                        if (!++cinematic_token_)
                            ++cinematic_token_;
                        CameraPose p{};
                        p[0] = list.revision;
                        if (d.send(EditorAction::PrepareCinematic, cinematic_token_, &p)) {
                            cinematic_revision_ = list.revision;
                            cinematic_preparing_ = true;
                        }
                    }
                }
                record_part(kPartCine, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                rx -= 15.f;
            }
            if (cinematic_preparing_) {
                EditorCinematicStatus completed{};
                if (!have_list || list.revision != cinematic_revision_ ||
                    ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                    cinematic_preparing_ = false;
                else if (editor_cinematic_status(completed) &&
                         completed.token == cinematic_token_ &&
                         completed.revision == cinematic_revision_) {
                    if (completed.state == 3)
                        cinematic_preparing_ = false;
                    else if (completed.state == 2 && state.ready && !state.busy && state.paused &&
                             !state.playing && !state.attach_preview && !locked &&
                             state.camera_count >= 2 && d.send(EditorAction::PlayPath))
                        cinematic_preparing_ = false;
                }
            }
            if (!stage && part_visible(d.bar_hidden_mask, kPartPauseAfter)) {
                const float pw = std::ceil(20.f + k::TextWidth("Pause after capture"));
                rx -= pw;
                auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
                bool paused = pause.value != 0;
                k::At(rx, kBottomY + 8.f);
                if (k::Checkbox("Pause after capture", &paused) &&
                    d.send(EditorAction::SetPauseAfterCapture, paused ? 1 : 0)) {
                    pause.value = paused ? 1 : 0;
                    pause.pending_until = ImGui::GetTime() + 1;
                }
                loop_rects_[kLoopPauseAfterCapture] =
                    ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                           ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
                record_part(kPartPauseAfter, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            }

            if (loop_ws_ && !shot)
                draw_replay_loop_marker_popup(state);
        }
        k::EndRegion();
    }
    // Subtle top-edge grab handle on #card hinting the bar can be dragged (Kara 12-18 #3).
    if (!curves_full) {
        const float grip_cx = std::min(1060.f, std::max(560.f, (content_w + 1120.f) * 0.5f));
        const ImVec2 g0(o.x + (grip_cx - 24.f) * s, o.y + 1.f * s);
        ImGui::SetCursorScreenPos(g0);
        ImGui::InvisibleButton("##kara-bar-grip", ImVec2(48.f * s, 8.f * s));
        const bool ghov = ImGui::IsItemHovered();
        const bool gact = ImGui::IsItemActive();
        if (gact && ImGui::IsMouseDragging(0))
            update_bar_drag();
        if (ghov && ImGui::IsMouseDoubleClicked(0)) {
            rail_bar_offset_ = ImVec2();
            d.bar_drag_raw_offset = ImVec2();
        }
        if (ghov || gact)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (ghov && !gact)
            k::ShowTooltip("Drag to move bar · Double-click to dock");
        const ImU32 gcol = gact   ? t::U32(t::text_primary)
                           : ghov ? t::U32(t::text_muted)
                                  : IM_COL32(93, 93, 99, 210);
        dl->AddRectFilled(ImVec2(o.x + (grip_cx - 18.f) * s, o.y + 3.5f * s),
                          ImVec2(o.x + (grip_cx + 18.f) * s, o.y + 6.5f * s), gcol, 1.5f * s);
    }
    // Kara's bar can be moved by its unused background with clean non-sticky center snap;
    // double-click docks it; right-click opens the bar context menu.
    const bool background = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
    if (background && ImGui::IsMouseDragging(0))
        update_bar_drag();
    const bool bare_hover = ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
                            (background || !ImGui::IsAnyItemActive()) &&
                            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (bare_hover) {
        if (ImGui::IsMouseDoubleClicked(0)) {
            rail_bar_offset_ = ImVec2();
            d.bar_drag_raw_offset = ImVec2();
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !d.rmb_hold_suppress_menu &&
            !timeline_panning_)
            ImGui::OpenPopup("##kara-bar-ctx");
    }
    if (kara_pop_begin("##kara-bar-ctx", 190.f, s)) {
        if (kara_pop_row("##ctx-customise", "Customise", s)) {
            d.customise_open = true;
            d.shortcuts_open = false;
        }
        if (kara_pop_row("##ctx-keys", "Shortcuts", s)) {
            d.shortcuts_open = true;
            d.customise_open = false;
        }
        kara_pop_sep(s);
        if (kara_pop_row("##ctx-hide", "Hide the timeline", s)) {
            d.bar_collapsed = true;
            d.customise_open = false;
            d.shortcuts_open = false;
        }
        if (kara_pop_row("##ctx-home", "Reset bar position", s,
                         rail_bar_offset_.x != 0.f || rail_bar_offset_.y != 0.f))
            rail_bar_offset_ = ImVec2();
        kara_pop_end();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    } // !fold_hidden

    // ----- Attached top-left #tab strip (Kara Replay Bar v5, z-index 2) ------
    // Drawn AFTER #card so #tab's open-bottom U-border and interior fill merge
    // seamlessly with #card's 1.5 px #373737 perimeter with zero notch.
    ImVec2 tab_origin{};
    if (!curves_full) {
        const unsigned mode = timeline_mode();
        // Kara #tab stands 42.5 px above #card (45.5 tall, sharing the card's top border); folded it is
        // a whole 45 px pill.
        const float tab_h_open = std::round(43.f * s);
        const float tab_win_h = std::round(tab_h_open * (1.f - fold_t) + tab_h * fold_t);
        const float tab_y_expanded = card_pos.y - tab_h_open;
        const float tab_y_collapsed = io.DisplaySize.y - tab_h - dock_gap * s + rail_bar_offset_.y;
        const ImVec2 tab_pos(
            card_pos.x, std::round(tab_y_expanded * (1.f - fold_t) + tab_y_collapsed * fold_t));
        tab_origin = tab_pos;

        ImGui::SetNextWindowPos(tab_pos);
        ImGui::SetNextWindowSize(ImVec2(tab_total_w, tab_win_h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::Begin("##kara-bar-tab", nullptr, flags);
        ImGui::SetWindowFontScale(s / rail_font_dpi_);
        auto* tdl = ImGui::GetWindowDrawList();
        const ImVec2 to = ImGui::GetWindowPos();
        const ImVec2 te(to.x + tab_total_w, to.y + tab_win_h);
        if (round_all) {
            tdl->AddRectFilled(to, te, t::U32(t::bg_surface), 6.f * s, ImDrawFlags_RoundCornersAll);
            kara_stroke_rect(tdl, to, te, t::U32(t::timeline_stroke), 6.f * s,
                             ImDrawFlags_RoundCornersAll, stroke);
        } else {
            // Fill #tab body down to card_pos.y and draw an open-bottom U-stroke meeting
            // #card's left wall and top-right stroke cleanly at pixel-exact corners.
            tdl->AddRectFilled(to, te, t::U32(t::bg_surface), 6.f * s, ImDrawFlags_RoundCornersTop);
            const float lx = to.x + half_stroke;
            const float rx = te.x - half_stroke;
            const float ty = to.y + half_stroke;
            const float rad = std::max(0.f, 6.f * s - half_stroke);
            tdl->PathClear();
            tdl->PathLineTo(ImVec2(lx, te.y));
            tdl->PathArcTo(ImVec2(lx + rad, ty + rad), rad, 3.14159265f, 4.71238898f, 10);
            tdl->PathArcTo(ImVec2(rx - rad, ty + rad), rad, 4.71238898f, 6.28318530f, 10);
            tdl->PathLineTo(ImVec2(rx, te.y));
            tdl->PathStroke(t::U32(t::timeline_stroke), ImDrawFlags_None, stroke);
        }

        k::BeginRegion(to, content_w);
        // The modes .seg on whole pixels (Chrome lays it out at 20 / 6 in a 45.5 tab), so its 1 px
        // #1B1B1B rim, the thumb and the divider after it stay crisp; everything in the tab follows.
        const float pill_x_px = std::round(to.x + pill_x * s);
        const float pill_y_px = std::floor(to.y + (6.5f - fold_t) * s);
        const float pill_xd = (pill_x_px - to.x) / s;
        const float pill_y = (pill_y_px - to.y) / s;
        const float pill_h = 34.f;
        const ImVec2 pill_a(pill_x_px, pill_y_px);
        const ImVec2 pill_b(pill_x_px + std::round(modes_w * s), pill_y_px + std::round(pill_h * s));
        tdl->AddRectFilled(pill_a, pill_b, t::U32(t::bg_field), 6.f * s);
        kara_stroke_rect(tdl, pill_a, pill_b, t::U32(t::border_chip), 6.f * s,
                         ImDrawFlags_RoundCornersAll, std::max(1.f, std::round(s)));

        const int active_slot = mode == 2u ? 1 : mode == 3u ? 2 : 0;
        if (!d.tab_glide_spring.initialized)
            d.tab_glide_spring.snap(float(active_slot));
        else {
            d.tab_glide_spring.set(float(active_slot));
            d.tab_glide_spring.step(io.DeltaTime, 22.f, reduced_motion_, true, 0.002f, 0.02f);
        }
        const float thumb_w = 72.f;
        const float thumb_x = std::round((3.f + d.tab_glide_spring.value * 74.f) * s);
        tdl->AddRectFilled(ImVec2(pill_x_px + thumb_x, pill_y_px + std::round(3.f * s)),
                           ImVec2(pill_x_px + thumb_x + std::round(thumb_w * s),
                                  pill_y_px + std::round(31.f * s)),
                           t::U32(t::button_default), 4.f * s);

        dock_mode_rects_[0] = ImVec4();
        dock_mode_rects_[1] = ImVec4();
        dock_mode_rects_[2] = ImVec4();
        dock_mode_rects_[3] = ImVec4();
        auto draw_mode_btn = [&](unsigned id, const char* label, float bx, float bw, bool active,
                                 bool disabled = false, const char* disabled_tip = nullptr) {
            ImGui::SetCursorScreenPos(ImVec2(to.x + bx * s, to.y + (pill_y + 3.f) * s));
            char wid[48];
            std::snprintf(wid, sizeof(wid), "##kara-mode-%u", id);
            if (ImGui::InvisibleButton(wid, ImVec2(bw * s, 28.f * s)) && !disabled) {
                if (d.bar_collapsed)
                    d.bar_collapsed = false;
                if (!active) {
                    set_dock_mode(id);
                    ImGui::ClearActiveID();
                }
            }
            const bool hov = ImGui::IsItemHovered();
            const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
            dock_mode_rects_[id] = ImVec4(mn.x, mn.y, mx.x, mx.y);
            if (!active && hov && !disabled)
                tdl->AddRectFilled(mn, mx, IM_COL32(28, 28, 31, 255), 4.f * s);
            const float tw = k::TextWidth(label);
            const ImVec4 ink = disabled        ? t::text_dim
                               : active || hov ? t::text_primary
                                               : t::text_muted;
            k::PaintText(tdl, k::Role::Body, label,
                         ImVec2(mn.x + (bw - tw) * 0.5f * s, mn.y + 6.5f * s), 15.f, t::U32(ink));
            if (disabled && hov && disabled_tip)
                k::ShowTooltip(disabled_tip, ImRect(mn, mx));
        };

        // Kara #4: keep Replay | Curves | Anim in both modes (in Stage-only sessions,
        // Replay stays in its fixed slot, gently muted until a replay is loaded).
        draw_mode_btn(0u, "Replay", pill_xd + 3.f, 72.f, !stage_ui_ && (mode == 0u || mode == 1u),
                      stage_ui_, "Open a replay to use Replay mode.");
        draw_mode_btn(2u, "Curves", pill_xd + 77.f, 72.f, mode == 2u);
        draw_mode_btn(3u, "Anim", pill_xd + 151.f, 72.f, mode == 3u);

        float tx = pill_xd + modes_w + 13.f;
        {
            const float vx = std::round(to.x + tx * s);
            tdl->AddRectFilled(ImVec2(vx, pill_a.y), ImVec2(vx + std::max(1.f, std::round(s)), pill_b.y),
                               t::U32(t::border_default));
        }
        tx += 1.f;
        auto draw_tab_tool = [&](const char* id, const char* lbl, float w, bool active,
                                 int part_id, int icon_kind, const char* tip_txt,
                                 const char* badge_txt = nullptr,
                                 float badge_w = 0.f) -> bool {
                tx += 12.f;
                ImGui::SetCursorScreenPos(ImVec2(to.x + tx * s, to.y + (pill_y + 3.f) * s));
                const bool clicked = ImGui::InvisibleButton(id, ImVec2(w * s, 28.f * s));
                const bool hov = ImGui::IsItemHovered();
                const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
                if (part_id >= 0)
                    record_part(part_id, mn, mx);
                // 0.9.1 marks a tool whose panel is open with a #29292D fill (the open .seg / menu
                // anchor look); it reaches 4 px past the tool so the icon is not on its edge.
                if (active)
                    tdl->AddRectFilled(ImVec2(std::round(mn.x - 4.f * s), std::round(mn.y)),
                                       ImVec2(std::round(mx.x + 4.f * s), std::round(mx.y)),
                                       t::U32(t::button_default), 4.f * s);
                const ImU32 ic = t::U32(active || hov ? t::text_primary : t::text_muted);
                // Kara svg(n, 18, 18, 1.2), drawn in an 18 px box at the tool's left.
                const float sw = 1.2f * s;
                auto P = [&](float x, float y) { return ImVec2(mn.x + x * s, mn.y + (5.f + y) * s); };
                if (icon_kind == 0) { // search
                    tdl->AddCircle(P(8.1f, 8.05f), 3.55f * s, ic, 20, sw);
                    tdl->AddLine(P(10.65f, 10.6f), P(14.55f, 14.55f), ic, sw);
                } else if (icon_kind == 1) { // collab
                    tdl->PathClear();
                    tdl->PathArcTo(P(11.468f, 6.4f), 2.f * s, -2.0756f, 2.0756f, 12);
                    tdl->PathStroke(ic, ImDrawFlags_None, sw);
                    tdl->AddCircle(P(6.95f, 6.35f), 1.8f * s, ic, 14, sw);
                    tdl->PathClear();
                    tdl->PathLineTo(P(3.3f, 14.6f));
                    tdl->PathLineTo(P(3.3f, 13.2f));
                    tdl->PathBezierCubicCurveTo(P(3.3f, 11.3f), P(5.f, 10.f), P(7.15f, 10.f), 10);
                    tdl->PathBezierCubicCurveTo(P(9.3f, 10.f), P(11.f, 11.3f), P(11.f, 13.2f), 10);
                    tdl->PathLineTo(P(11.f, 14.6f));
                    tdl->PathStroke(ic, ImDrawFlags_None, sw);
                    tdl->PathClear();
                    tdl->PathLineTo(P(12.3f, 10.25f));
                    tdl->PathBezierCubicCurveTo(P(13.9f, 10.6f), P(14.8f, 11.6f), P(14.8f, 13.2f), 10);
                    tdl->PathLineTo(P(14.8f, 14.6f));
                    tdl->PathStroke(ic, ImDrawFlags_None, sw);
                } else if (icon_kind == 2) { // outliner
                    tdl->AddLine(P(3.f, 4.6f), P(15.f, 4.6f), ic, sw);
                    const ImVec2 tr[3]{P(4.4f, 6.f), P(4.4f, 13.4f), P(6.2f, 13.4f)};
                    tdl->AddPolyline(tr, 3, ic, ImDrawFlags_None, sw);
                    tdl->AddLine(P(4.4f, 9.f), P(6.2f, 9.f), ic, sw);
                    tdl->AddLine(P(7.1f, 9.f), P(14.55f, 9.f), ic, sw);
                    tdl->AddLine(P(7.1f, 13.4f), P(15.f, 13.4f), ic, sw);
                } else { // Customise: three slider lines with knobs
                    for (int ri = -1; ri <= 1; ++ri) {
                        const float ry = 9.f + ri * 4.f;
                        tdl->AddLine(P(3.5f, ry), P(14.5f, ry), ic, sw);
                        const float kx = ri == 0 ? 11.f : 6.5f;
                        tdl->AddCircleFilled(P(kx, ry), 1.8f * s,
                                             t::U32(active ? t::button_default : t::bg_surface), 10);
                        tdl->AddCircle(P(kx, ry), 1.8f * s, ic, 10, sw);
                    }
                }
                k::PaintText(tdl, k::Role::BodyMedium, lbl, ImVec2(mn.x + 21.f * s, mn.y + 6.5f * s),
                             15.f, ic);
                if (badge_txt && badge_w > 0.f) {
                    // Kara .count: #17171A r3, at least 22 wide, 16 tall, 11 px.
                    const float bx = mn.x + (21.f + std::ceil(k::TextWidth(lbl, k::Role::BodyMedium)) + 5.f) * s;
                    const ImVec2 b0(bx, mn.y + 6.f * s);
                    const ImVec2 b1(bx + badge_w * s, mn.y + 22.f * s);
                    tdl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 3.f * s);
                    const float btw = k::TextWidth(badge_txt, k::Role::Chip);
                    k::PaintText(tdl, k::Role::Chip, badge_txt,
                                 ImVec2(b0.x + (badge_w - btw) * 0.5f * s, b0.y + 1.f * s), 14.f, ic);
                }
                if (hov && tip_txt)
                    k::ShowTooltip(tip_txt);
                tx += w;
                return clicked;
            };
        if (show_search && draw_tab_tool("##tab-search", "Search", w_search, studio_palette_open_,
                                         kPartSearch, 0, "Quick search across Dolly (K)."))
            studio_palette_open_ = !studio_palette_open_;
        if (show_collab && draw_tab_tool("##tab-collab", "Collab", w_collab, studio_collab_open_,
                                         kPartCollab, 1, "Open Live Collab session controls."))
            set_studio_collab_open(!studio_collab_open_);
        const bool outliner_open = (rail_mode_ == 1 && rail_selected_ == int(kRailTabScene));
        if (show_outliner &&
            draw_tab_tool("##tab-outliner", "Outliner", w_outliner, outliner_open, kPartOutliner, 2,
                          "Toggle the Scene Outliner drawer (O).", outliner_badge,
                          outliner_badge_w)) {
            if (outliner_open)
                rail_selected_ = -1;
            else
                open_rail_tab(kRailTabScene, true);
        }
        if (draw_tab_tool("##tab-customise", "Customise", w_customise, d.customise_open, -1, 3,
                          "Hide or show parts of the timeline bar.")) {
            if (d.bar_collapsed)
                d.bar_collapsed = false;
            d.customise_open = !d.customise_open;
            if (d.customise_open)
                d.shortcuts_open = false;
        }

        // #fold chevron button (collapses timeline to just the top bar), 5 px after the tools
        const float fold_x = tx + 5.f;
        ImGui::SetCursorScreenPos(ImVec2(to.x + fold_x * s, to.y + (pill_y + 3.f) * s));
        if (ImGui::InvisibleButton("##kara-bar-fold", ImVec2(28.f * s, 28.f * s))) {
            d.bar_collapsed = !d.bar_collapsed;
            if (d.bar_collapsed) {
                d.customise_open = false;
                d.shortcuts_open = false;
            }
        }
        {
            const bool fhov = ImGui::IsItemHovered();
            const ImVec2 fmn = ImGui::GetItemRectMin(), fmx = ImGui::GetItemRectMax();
            if (fhov)
                tdl->AddRectFilled(fmn, fmx, IM_COL32(28, 28, 31, 255), 4.f * s);
            const ImVec2 fc((fmn.x + fmx.x) * 0.5f, (fmn.y + fmx.y) * 0.5f);
            const ImU32 fcol = t::U32(fhov ? t::text_primary : t::text_muted);
            draw_kara_down16(tdl, fc, s, fcol, 1.f - 2.f * fold_t);
            if (fhov)
                k::ShowTooltip(d.bar_collapsed ? "Show the timeline" : "Hide the timeline");
        }
        k::EndRegion();

        // Allow dragging #tab background whether expanded or collapsed, plus right-click
        // Customise menu and double-click dock reset.
        const bool tab_bg = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
        if (tab_bg && ImGui::IsMouseDragging(0))
            update_bar_drag();
        const bool tab_bare_hover = ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
                                    (tab_bg || !ImGui::IsAnyItemActive()) &&
                                    !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (tab_bare_hover) {
            if (ImGui::IsMouseDoubleClicked(0)) {
                rail_bar_offset_ = ImVec2();
                d.bar_drag_raw_offset = ImVec2();
            }
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !d.rmb_hold_suppress_menu &&
                !timeline_panning_)
                ImGui::OpenPopup("##kara-tab-ctx");
        }
        if (kara_pop_begin("##kara-tab-ctx", 190.f, s)) {
            if (kara_pop_row("##tctx-customise", "Customise", s)) {
                d.bar_collapsed = false;
                d.customise_open = true;
                d.shortcuts_open = false;
            }
            if (kara_pop_row("##tctx-keys", "Shortcuts", s)) {
                d.bar_collapsed = false;
                d.shortcuts_open = true;
                d.customise_open = false;
            }
            kara_pop_sep(s);
            if (kara_pop_row("##tctx-hide", d.bar_collapsed ? "Show the timeline" : "Hide the timeline", s)) {
                d.bar_collapsed = !d.bar_collapsed;
                if (d.bar_collapsed) {
                    d.customise_open = false;
                    d.shortcuts_open = false;
                }
            }
            if (kara_pop_row("##tctx-home", "Reset bar position", s,
                             rail_bar_offset_.x != 0.f || rail_bar_offset_.y != 0.f)) {
                rail_bar_offset_ = ImVec2();
                d.bar_drag_raw_offset = ImVec2();
            }
            kara_pop_end();
        }
        ImGui::End();
        ImGui::PopStyleVar();
        if (!bar_dragging_this_frame)
            d.bar_drag_active = false;
        if (fold_hidden)
            return;
    } else if (!bar_dragging_this_frame) {
        d.bar_drag_active = false;
    }

    // Live #ring highlight drawn on foreground list so #tab and floating parts never clip. Kara
    // ring(): 1 px #A6A6A6, r4, rgba(255,255,255,.04), k = 1 round the timeline areas and 3 round
    // the rest (left x - k, top y - k + 1, height h + 2k - 2); none for fights (they glow instead).
    if (!d.customise_open && !d.shortcuts_open)
        d.customise_hover_part = -1;
    const int ring_part = d.customise_hover_part;
    if (ring_part >= 0 && ring_part < kHiCount && ring_part != kPartFights) {
        const ImVec4 hr = part_rects[ring_part];
        if (hr.z > hr.x + 1.f && hr.w > hr.y + 1.f) {
            auto* fg = ImGui::GetForegroundDrawList();
            const bool tight = ring_part == kPartCams || ring_part == kPartKills ||
                               ring_part == kPartPreview || ring_part == kPartMarks ||
                               ring_part == kPartSide || ring_part == kHiRuler || ring_part == kHiRange;
            const float kk = (tight ? 1.f : 3.f) * s;
            const ImVec2 ra(std::round(hr.x - kk), std::round(hr.y - kk + s));
            const ImVec2 rb(std::round(hr.z + kk), std::round(hr.w + kk - s));
            fg->AddRectFilled(ra, rb, IM_COL32(255, 255, 255, 10), 4.f * s);
            kara_stroke_rect(fg, ra, rb, t::U32(t::text_muted), 4.f * s, ImDrawFlags_RoundCornersAll,
                             std::max(1.f, std::round(s)));
        }
    }

    // ----- Floating 1120 px Customise (#custom) panel (tab-filtered per Kara #16) -
    if (d.customise_open && !curves_full) {
        d.customise_hover_part = -1;
        // Kara #16: filter Customise parts by the active tab (r=Replay, c=Curves, a=Anim).
        constexpr unsigned kTabR = 1u, kTabC = 2u, kTabA = 4u;
        const unsigned cur_tab = anim_view_ ? kTabA : (curve_view_ ? kTabC : kTabR);
        const bool show_stage_view = stage_ui_ || rail_mode_ == 1 || anim_view_;
        struct CustomItem {
            int part;
            const char* name;
            unsigned tabs;
            bool stage_only;
        };
        static const CustomItem kAllTab[]{
            {kPartSearch, "Search", kTabR | kTabC | kTabA, false},
            {kPartCollab, "Collab", kTabR | kTabC | kTabA, false},
            {kPartOutliner, "Outliner", kTabR | kTabC | kTabA, false},
            {kPartVTools, "Stage object tools", kTabR | kTabC | kTabA, true},
            {kPartVNav, "Stage view buttons", kTabR | kTabC | kTabA, true},
            {kPartVBall, "Stage view ring", kTabR | kTabC | kTabA, true},
        };
        static const CustomItem kAllTop[]{
            {kPartAnimAdd, "Add", kTabA, false},
            {kPartEdit, "Mark, In and Out", kTabR, false},
            {kPartLift, "Lift to Stage", kTabR, false},
            {kPartCurveSource, "Camera, Move, Face", kTabC, false},
            {kPartAnimRec, "Record and key", kTabA, false},
            {kPartSpeed, "Speed", kTabR | kTabC, false},
            {kPartReadout, "Time and tick", kTabR | kTabC | kTabA, false},
            {kPartCurveNorm, "Normalize", kTabC, false},
            {kPartCurveFit, "Fit and expand", kTabC, false},
            {kPartAnimTools, "Clip tools", kTabA, false},
            {kPartAnimBlend, "Blend", kTabA, false},
            {kPartAnimOverlays, "View overlays", kTabA, false},
            {kPartResume, "Resume", kTabR, false},
        };
        static const CustomItem kAllTime[]{
            {kPartMarks, "Marks and length", kTabR, false},
            {kPartCams, "Cameras", kTabR | kTabC | kTabA, false},
            {kPartKills, "Kills and deaths", kTabR, false},
            {kPartPreview, "Preview and slider", kTabR | kTabC | kTabA, false},
            {kPartFights, "Fights", kTabR, false},
            {kPartSide, "Lane height", kTabR | kTabC | kTabA, false},
        };
        static const CustomItem kAllBot[]{
            {kPartFov, "FOV", kTabR, false},
            {kPartPlayer, "Player", kTabR, false},
            {kPartCamera, "Camera", kTabR | kTabC, false},
            {kPartSeek, "Seek here", kTabR | kTabC, false},
            {kPartCurveEase, "Ease", kTabC, false},
            {kPartCurveUndo, "Undo and redo", kTabC, false},
            {kPartPauseAfter, "Pause after capture", kTabR | kTabC, false},
            {kPartCine, "Play cinematic", kTabR | kTabC, false},
        };
        struct BuiltCol {
            const char* head;
            std::vector<CustomItem> items;
        };
        std::vector<BuiltCol> cols;
        auto push_col = [&](const char* head, const CustomItem* src, std::size_t n) {
            BuiltCol bc{head, {}};
            for (std::size_t i = 0; i < n; ++i) {
                if ((src[i].tabs & cur_tab) == 0u)
                    continue;
                if (src[i].stage_only && !show_stage_view)
                    continue;
                bc.items.push_back(src[i]);
            }
            if (!bc.items.empty())
                cols.push_back(std::move(bc));
        };
        push_col(show_stage_view ? "Tab and Stage view" : "Tab", kAllTab, std::size(kAllTab));
        push_col("Top row", kAllTop, std::size(kAllTop));
        push_col("Timeline", kAllTime, std::size(kAllTime));
        push_col("Bottom row", kAllBot, std::size(kAllBot));
        int max_rows = 1;
        for (const auto& bc : cols)
            max_rows = std::max(max_rows, int(bc.items.size()));
        // Kara .panel: 1120 wide, 1 px #29292D, padding 18 20 20; header 32 + 18; h3 16 + 15; rows 38.
        const float cw = 1120.f * s;
        const float ch = (126.f + float(max_rows) * 38.f) * s;
        const float base_x = (io.DisplaySize.x - cw) * 0.5f + rail_bar_offset_.x;
        const float base_y = std::max(8.f * s, tab_origin.y - ch - 2.f * s);
        ImGui::SetNextWindowPos(ImVec2(base_x + d.custom_panel_offset.x,
                                       std::max(8.f * s, base_y + d.custom_panel_offset.y)));
        ImGui::SetNextWindowSize(ImVec2(cw, ch));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::Begin("##kara-customise-panel", nullptr, flags);
        ImGui::SetWindowFontScale(s / rail_font_dpi_);
        const ImVec2 po = ImGui::GetWindowPos();
        auto* pdl = ImGui::GetWindowDrawList();
        {
            // Kara .panel: 1 px #29292D rim inside the box, on whole pixels so it stays one crisp line.
            const ImVec2 pa(std::round(po.x), std::round(po.y));
            const ImVec2 pb(pa.x + std::round(cw), pa.y + std::round(ch));
            pdl->AddRectFilled(pa, pb, t::U32(t::bg_surface), 6.f * s);
            kara_stroke_rect(pdl, pa, pb, t::U32(t::border_default), 6.f * s, ImDrawFlags_RoundCornersAll,
                             std::max(1.f, std::round(s)));
        }
        k::BeginRegion(po, 1120.f);
        {
            const float title_w = paint_oracle(pdl, "Customise", ImVec2(po.x + 21.f * s, po.y + 19.f * s),
                                               24.f, 32.f, t::U32(t::text_primary), s);
            k::PaintText(pdl, k::Role::Body, "Click a part to hide it or bring it back",
                         ImVec2(po.x + 21.f * s + title_w + 16.f * s, po.y + 29.f * s), 15.f,
                         t::U32(t::text_dim));
        }
        // Full | Minimal | Mine presets
        static const char* const kPresetLabels[3]{"Full", "Minimal", "Mine"};
        int pre = d.customise_preset == 2                  ? 2
                  : d.bar_hidden_mask == 0u                ? 0
                  : d.bar_hidden_mask == kMinimalBarMask   ? 1
                                                           : 2;
        // Kara #presets (a plain .seg, no glide): each item hugs its label (.seg>button padding 0 10),
        // 2 px inside the 1 px #1B1B1B rim and 2 px apart, 34 tall; the selected one #29292D, hover
        // #1C1C1F. It sits 16 px before Reset, right-aligned in the header.
        const float reset_w = 8.f + 16.f + 8.f + std::ceil(k::TextWidth("Reset", k::Role::BodyMedium)) + 8.f;
        {
            static const char* const kPresetTips[3]{"Every part", "Only what a shot needs",
                                                    "Your own mix, kept as you hide and show parts"};
            float cell_w[3]{};
            float preset_w = 1.f + 2.f + 2.f * 2.f + 2.f + 1.f;
            for (int i = 0; i < 3; ++i) {
                cell_w[i] = std::ceil(k::TextWidth(kPresetLabels[i])) + 20.f;
                preset_w += cell_w[i];
            }
            const float px0 = std::round(po.x + (1071.f - 16.f - reset_w - 16.f - preset_w) * s);
            const float py0 = std::round(po.y + 18.f * s);
            const ImVec2 sa(px0, py0), sb(px0 + std::round(preset_w * s), py0 + std::round(34.f * s));
            pdl->AddRectFilled(sa, sb, t::U32(t::bg_field), 6.f * s);
            kara_stroke_rect(pdl, sa, sb, t::U32(t::border_chip), 6.f * s, ImDrawFlags_RoundCornersAll,
                             std::max(1.f, std::round(s)));
            ImGui::PushID("##kara-custom-presets");
            float cx = 3.f;
            int picked = -1;
            for (int i = 0; i < 3; ++i) {
                const ImVec2 c0(std::round(px0 + cx * s), py0 + std::round(3.f * s));
                const ImVec2 c1(std::round(px0 + (cx + cell_w[i]) * s), py0 + std::round(31.f * s));
                ImGui::SetCursorScreenPos(c0);
                if (ImGui::InvisibleButton(kPresetLabels[i], ImVec2(c1.x - c0.x, c1.y - c0.y)))
                    picked = i;
                const bool hov = ImGui::IsItemHovered();
                const bool on = pre == i;
                if (on || hov)
                    pdl->AddRectFilled(c0, c1, on ? t::U32(t::button_default) : IM_COL32(28, 28, 31, 255),
                                       4.f * s);
                k::PaintText(pdl, k::Role::Body, kPresetLabels[i],
                             ImVec2(c0.x + 10.f * s, c0.y + 6.5f * s), 15.f,
                             t::U32(on || hov ? t::text_primary : t::text_muted));
                if (hov)
                    k::ShowTooltip(kPresetTips[i]);
                cx += cell_w[i] + 2.f;
            }
            ImGui::PopID();
            if (picked >= 0 && picked != pre) { // like the kit's .seg: the current one does nothing
                pre = picked;
                d.customise_preset = pre;
                if (pre == 0)
                    d.bar_hidden_mask = 0u;
                else if (pre == 1)
                    d.bar_hidden_mask = kMinimalBarMask;
                else
                    d.bar_hidden_mask = d.bar_mine_mask;
            }
        }
        const bool reset_disabled = d.bar_hidden_mask == 0u && rail_bar_offset_.x == 0.f &&
                                    rail_bar_offset_.y == 0.f && d.bar_lane_h == 32.f;
        // Kara .quiet #all: reset icon + "Reset", 500 #A6A6A6 (white on hover), 28 tall, padded 8.
        ImGui::SetCursorScreenPos(ImVec2(po.x + (1071.f - 16.f - reset_w) * s, po.y + 21.f * s));
        if (ImGui::InvisibleButton("##kara-custom-reset", ImVec2(reset_w * s, 28.f * s)) && !reset_disabled) {
            d.bar_hidden_mask = 0u;
            d.customise_preset = 0;
            d.bar_lane_h = 32.f;
            rail_bar_offset_ = ImVec2();
            d.custom_panel_offset = ImVec2();
        }
        {
            const bool rhov = !reset_disabled && ImGui::IsItemHovered();
            const ImVec2 rmn = ImGui::GetItemRectMin(), rmx = ImGui::GetItemRectMax();
            const ImU32 rcol = fade_u32(t::U32(rhov ? t::text_primary : t::text_muted),
                                        reset_disabled ? .4f : 1.f);
            draw_kara_reset_icon(pdl, ImVec2(rmn.x + 16.f * s, (rmn.y + rmx.y) * 0.5f), s, rcol);
            k::PaintText(pdl, k::Role::BodyMedium, "Reset",
                         ImVec2(rmn.x + 32.f * s, rmn.y + 6.5f * s), 15.f, rcol);
        }
        ImGui::SetCursorScreenPos(ImVec2(po.x + 1071.f * s, po.y + 21.f * s));
        if (ImGui::InvisibleButton("##kara-custom-close", ImVec2(28.f * s, 28.f * s)))
            d.customise_open = false;
        {
            const bool chov = ImGui::IsItemHovered();
            const ImVec2 cmn = ImGui::GetItemRectMin(), cmx = ImGui::GetItemRectMax();
            if (chov)
                pdl->AddRectFilled(cmn, cmx, IM_COL32(28, 28, 31, 255), 4.f * s);
            draw_kara_x16(pdl, ImVec2((cmn.x + cmx.x) * 0.5f, (cmn.y + cmx.y) * 0.5f), s,
                          t::U32(chov ? t::text_primary : t::text_muted));
        }
        char pic_speed_buf[16]{};
        const float live_spd = state.playback_speed > 0.f ? float(state.playback_speed) : 1.f;
        if (std::abs(live_spd - std::round(live_spd)) < 0.01f)
            std::snprintf(pic_speed_buf, sizeof(pic_speed_buf), "%.0fx", live_spd);
        else
            std::snprintf(pic_speed_buf, sizeof(pic_speed_buf), "%.2gx", live_spd);
        char pic_time_buf[24]{};
        if (anim_view_ || curve_view_) {
            std::snprintf(pic_time_buf, sizeof(pic_time_buf), "%.1f",
                          anim_view_ ? anim_panel_time() : double(lite_shot_time_));
        } else {
            const double pic_rate = (have_info && info.tick_rate > 0.0) ? info.tick_rate : 64.0;
            const std::int64_t pic_tick =
                state.tick > 0 ? state.tick : (have_info ? info.start_tick : 0);
            const double pic_sec = double(pic_tick) / pic_rate;
            format_replay_mmss(pic_sec, pic_time_buf, sizeof(pic_time_buf));
        }

        const int num_cols = std::max(1, int(cols.size()));
        const float col_gap = 12.f; // Kara .groups gap
        const float cw_col = (1078.f - col_gap * float(num_cols - 1)) / float(num_cols);
        for (int c = 0; c < num_cols; ++c) {
            const float cx = 21.f + float(c) * (cw_col + col_gap);
            const auto& col = cols[std::size_t(c)];
            const int n_rows = int(col.items.size());
            paint_oracle(pdl, col.head, ImVec2(po.x + cx * s, po.y + 69.f * s), 16.f, 20.8f,
                         t::U32(t::text_primary), s);
            const float card_y = 105.f;
            const float row_h = 38.f;
            const float card_h = float(n_rows) * row_h;
            pdl->AddRectFilled(ImVec2(po.x + cx * s, po.y + card_y * s),
                               ImVec2(po.x + (cx + cw_col) * s, po.y + (card_y + card_h) * s),
                               t::U32(t::bg_field_soft), 8.f * s);
            for (int r = 0; r < n_rows; ++r) {
                const auto& item = col.items[std::size_t(r)];
                const bool on = part_visible(d.bar_hidden_mask, item.part);
                const float ry = card_y + float(r) * row_h;
                ImGui::SetCursorScreenPos(ImVec2(po.x + cx * s, po.y + ry * s));
                char rid[48];
                std::snprintf(rid, sizeof(rid), "##custom-part-%d", item.part);
                if (ImGui::InvisibleButton(rid, ImVec2(cw_col * s, row_h * s))) {
                    const std::uint64_t bit = std::uint64_t(1) << unsigned(item.part);
                    if (on)
                        d.bar_hidden_mask |= bit;
                    else
                        d.bar_hidden_mask &= ~bit;
                    if (d.bar_hidden_mask == 0u) {
                        d.customise_preset = 0;
                    } else if (d.bar_hidden_mask == kMinimalBarMask) {
                        d.customise_preset = 1;
                    } else {
                        d.bar_mine_mask = d.bar_hidden_mask;
                        d.customise_preset = 2;
                    }
                }
                const bool rhov = ImGui::IsItemHovered();
                if (rhov)
                    d.customise_hover_part = item.part;
                const ImVec2 rmn = ImGui::GetItemRectMin(), rmx = ImGui::GetItemRectMax();
                if (rhov)
                    pdl->AddRectFilled(rmn, rmx, IM_COL32(31, 31, 35, 255),
                                       (r == 0 || r == n_rows - 1) ? 8.f * s : 0.f,
                                       r == 0 && r == n_rows - 1 ? ImDrawFlags_RoundCornersAll
                                       : r == 0                  ? ImDrawFlags_RoundCornersTop
                                       : r == n_rows - 1         ? ImDrawFlags_RoundCornersBottom
                                                                 : ImDrawFlags_None);
                if (r + 1 < n_rows)
                    pdl->AddRectFilled(ImVec2(rmn.x, rmx.y - s), rmx, IM_COL32(36, 36, 40, 255));
                // Kara 46x26 miniature part thumbnail (.pic)
                const ImVec2 tmn(rmn.x + 6.f * s, rmn.y + 6.f * s);
                const ImVec2 tmx(rmn.x + 52.f * s, rmn.y + 32.f * s);
                if (on) {
                    pdl->AddRectFilled(tmn, tmx, IM_COL32(10, 10, 11, 255), 5.f * s);
                } else {
                    kara_stroke_rect(pdl, tmn, tmx, IM_COL32(52, 52, 58, 255), 5.f * s,
                                     ImDrawFlags_RoundCornersAll, s);
                }
                draw_kara_customise_pic(pdl, ImVec2((tmn.x + tmx.x) * 0.5f, (tmn.y + tmx.y) * 0.5f),
                                        s, item.part, on, pic_speed_buf, pic_time_buf);
                k::PaintText(pdl, k::Role::Body, item.name, ImVec2(rmn.x + 63.f * s, rmn.y + 11.5f * s),
                             15.f, t::U32(on ? (rhov ? t::text_primary : t::text_hover) : t::text_dim));
                draw_kara_eye(pdl, ImVec2(rmx.x - 21.f * s, (rmn.y + rmx.y) * 0.5f), s, on,
                              on ? t::U32(rhov ? t::text_primary : t::text_muted)
                                 : IM_COL32(106, 106, 112, 255));
            }
        }
        k::EndRegion();
        const bool pbg = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
        if (pbg && ImGui::IsMouseDragging(0)) {
            if (!d.custom_panel_drag_active) {
                d.custom_panel_drag_active = true;
                d.custom_panel_raw_offset = d.custom_panel_offset;
            }
            d.custom_panel_raw_offset.x += io.MouseDelta.x;
            d.custom_panel_raw_offset.y += io.MouseDelta.y;
            float nx = d.custom_panel_raw_offset.x;
            if (std::abs(nx) < 18.f * s)
                nx = 0.f;
            d.custom_panel_offset = ImVec2(nx, d.custom_panel_raw_offset.y);
        } else {
            d.custom_panel_drag_active = false;
        }
        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
            ImGui::IsMouseDoubleClicked(0)) {
            d.custom_panel_offset = ImVec2();
            d.custom_panel_raw_offset = ImVec2();
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    // ----- Floating 1120 px Shortcuts & Anatomy (#keys) panel ----------------
    if (d.shortcuts_open && !curves_full) {
        // 3-column shortcut reference (context-aware per active mode). `keys` are kbd chips split at
        // '+'; `how` is plain #A6A6A6 text. Replay follows Kara's HELP.r (rows whose action has no
        // code in the app are left out). `pic`: a shortcut picture, kPicPart + part for the Customise
        // picture of that part, kPicShut for the shut eye.
        struct KeyRow {
            const char* what;
            const char* how;
            const char* keys;
            int pic;
            int hi = -1; // the bar part the row lights (Kara data-h), -1 none
        };
        constexpr int kPicShut = 99, kPicPart = 100;
        // Kara HELP.r: what, how / keys, the part it lights and her picture. Rows she lacks are
        // 0.9.1's (Previous / next camera, Quick search); her Skip, Step size and camera-time rows
        // have no code yet and are left out.
        static const KeyRow kRep0[]{{"Play / pause", nullptr, "P", 0, kHiPlay},
                                    {"Step back / forward", nullptr, ",+.", 30, kHiBack},
                                    {"Where skip stops", "Right-click a skip arrow", nullptr, 31, kHiNext},
                                    {"Scrub", "Drag the ruler", nullptr, 33, kHiRuler},
                                    {"Type a time or tick", "Click the time", nullptr, kPicPart + kPartReadout,
                                     kPartReadout},
                                    {"Go to a camera", "Click its number", nullptr, 5, kPartCams},
                                    {"Previous / next camera", nullptr, "Page Up+Page Down", 2, kPartCams},
                                    {"Quick search", nullptr, "K", 14, kPartSearch}};
        static const KeyRow kRep1[]{{"Zoom time", "Scroll on the timeline", nullptr, 32, kHiTime},
                                    {"Fit entire range", "Double-click the ruler", nullptr, 32, kHiRuler},
                                    {"Pan time", "Right-drag the ruler", nullptr, 32, kHiRuler},
                                    {"Move or zoom the view", "Drag the zoom bar", nullptr, kPicPart + kPartPreview,
                                     kPartPreview},
                                    {"Lane height", "Drag the side bar", nullptr, 7, kPartSide},
                                    {"Move the bar", "Drag its background", nullptr, 39},
                                    {"Dock the bar", "Double-click its background", nullptr, 40},
                                    {"Hide or customise", "Right-click the bar", nullptr, kPicShut},
                                    {"See through the overlay", "Hold the right button", nullptr, 9}};
        static const KeyRow kRep2[]{{"Add mark at playhead", nullptr, "M", 34, kHiAdd},
                                    {"Jump to a mark", "Click it", nullptr, 11, kPartMarks},
                                    {"Rename or recolour", "Double-click it", nullptr, 11, kPartMarks},
                                    {"Set In / Out", nullptr, "[+]", 35, kHiSetIn},
                                    {"Move In or Out", "Drag an edge", nullptr, 36, kHiRange},
                                    {"Zoom, match, loop, clear", "Right-click it", nullptr, 37, kHiRange},
                                    {"Loop In to Out", nullptr, "Shift+L", 12, kHiLoop},
                                    {"Clear In and Out", nullptr, "Alt+L", 38, kHiRange},
                                    {"Rebuild it in Stage", "Click Lift to Stage", nullptr, kPicPart + kPartLift,
                                     kPartLift}};
        static const KeyRow kCur0[]{{"Play / pause", nullptr, "Space", 0},
                                    {"Previous / next key", nullptr, "PgUp / PgDn", 2},
                                    {"Move key value", "Drag diamond", nullptr, 16},
                                    {"Shape curve handle", "Drag circle", nullptr, 17},
                                    {"Solo channel", "Click gutter row", nullptr, 18},
                                    {"Expand to window", nullptr, "Shift+`", 19}};
        static const KeyRow kCur1[]{{"Zoom timeline", "Mouse wheel", nullptr, 6},
                                    {"Pan graph", "Right-drag plot", nullptr, 6},
                                    {"Fit curves to view", "Click Fit", nullptr, 19},
                                    {"Normalize channels", "Click Normalize", nullptr, 20},
                                    {"Delete speed key", nullptr, "Del", 21},
                                    {"Undo / redo edit", nullptr, "Ctrl+Z / Y", 22}};
        static const KeyRow kCur2[]{{"Linear / Easy / Step", "Bottom Ease seg", nullptr, 18},
                                    {"Add speed key", "Click Add key", nullptr, 27},
                                    {"Switch curve source", "Camera / Move / Face", nullptr, 25},
                                    {"Toggle loop", nullptr, "Shift+L", 12},
                                    {"Move / dock bar", "Drag / dbl-click bg", nullptr, 8},
                                    {"See through overlay", "Hold RMB", nullptr, 9}};
        static const KeyRow kAni0[]{{"Play / pause", nullptr, "Space", 0},
                                    {"Add or toggle key", nullptr, "I", 16},
                                    {"Clip tools", nullptr, "V / B / Y / X / H", 23},
                                    {"Delete selected", nullptr, "Del", 21},
                                    {"Split clip at blade", "Click with B", nullptr, 23},
                                    {"Cut / blend camera", "Right-click Cam lane", nullptr, 25}};
        static const KeyRow kAni1[]{{"Move / Rotate / Scale", nullptr, "G / R / S / T", 24},
                                    {"Look through camera", nullptr, "C", 25},
                                    {"Focus selected", nullptr, "F", 19},
                                    {"Orbit / Pan viewport", "Drag / Shift+Drag", nullptr, 28},
                                    {"Toggle Stage grid", "Grid button", nullptr, 29},
                                    {"Lock track row", "Click row padlock", nullptr, 26}};
        static const KeyRow kAni2[]{{"Zoom timeline", "Mouse wheel", nullptr, 6},
                                    {"Pan timeline", "Right-drag or H", nullptr, 6},
                                    {"Resize bar height", "Drag side bar", nullptr, 7},
                                    {"Loop range", nullptr, "Shift+L", 12},
                                    {"Quick search", nullptr, "K", 14},
                                    {"See through overlay", "Hold RMB", nullptr, 9}};
        const char* const kSecTitlesRep[3]{"Playback and cameras", "Navigate", "Marks and range"};
        const char* const kSecTitlesCur[3]{"Keys and handles", "View and zoom", "Curves and timing"};
        const char* const kSecTitlesAni[3]{"Playback and clips", "Stage viewport", "Timeline and tools"};
        const char* const* kSecTitles =
            curve_view_ ? kSecTitlesCur : anim_view_ ? kSecTitlesAni : kSecTitlesRep;
        const KeyRow* const kSecRowsRep[3]{kRep0, kRep1, kRep2};
        const KeyRow* const kSecRowsCur[3]{kCur0, kCur1, kCur2};
        const KeyRow* const kSecRowsAni[3]{kAni0, kAni1, kAni2};
        const int kSecCountRep[3]{int(std::size(kRep0)), int(std::size(kRep1)), int(std::size(kRep2))};
        const int kSecCountCur[3]{int(std::size(kCur0)), int(std::size(kCur1)), int(std::size(kCur2))};
        const int kSecCountAni[3]{int(std::size(kAni0)), int(std::size(kAni1)), int(std::size(kAni2))};
        const KeyRow* const* kSecRows =
            curve_view_ ? kSecRowsCur : anim_view_ ? kSecRowsAni : kSecRowsRep;
        const int* kSecCount = curve_view_ ? kSecCountCur : anim_view_ ? kSecCountAni : kSecCountRep;
        const int key_rows = std::max({kSecCount[0], kSecCount[1], kSecCount[2]});

        // Kara #keys: header 32 + 18, .ana 148 + 22, h3 16 + 15, rows 33, padding 20 + 1 px rim.
        const float kw = 1120.f * s;
        const float kh = (275.f + float(key_rows) * 33.f + 21.f) * s;
        const float base_x = (io.DisplaySize.x - kw) * 0.5f + rail_bar_offset_.x;
        const float base_y = std::max(8.f * s, tab_origin.y - kh - 2.f * s);
        ImGui::SetNextWindowPos(ImVec2(base_x + d.keys_panel_offset.x,
                                       std::max(8.f * s, base_y + d.keys_panel_offset.y)));
        ImGui::SetNextWindowSize(ImVec2(kw, kh));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::Begin("##kara-keys-panel", nullptr, flags);
        ImGui::SetWindowFontScale(s / rail_font_dpi_);
        const ImVec2 po = ImGui::GetWindowPos();
        auto* pdl = ImGui::GetWindowDrawList();
        {
            // Kara .panel: 1 px #29292D rim inside the box, on whole pixels so it stays one crisp line.
            const ImVec2 pa(std::round(po.x), std::round(po.y));
            const ImVec2 pb(pa.x + std::round(kw), pa.y + std::round(kh));
            pdl->AddRectFilled(pa, pb, t::U32(t::bg_surface), 6.f * s);
            kara_stroke_rect(pdl, pa, pb, t::U32(t::border_default), 6.f * s, ImDrawFlags_RoundCornersAll,
                             std::max(1.f, std::round(s)));
        }
        k::BeginRegion(po, 1120.f);
        const char* mode_title =
            curve_view_ ? "Curves" : anim_view_ ? "Anim" : "Replay timeline";
        {
            const float title_w = paint_oracle(pdl, mode_title, ImVec2(po.x + 21.f * s, po.y + 19.f * s),
                                               24.f, 32.f, t::U32(t::text_primary), s);
            // Only the Replay rows light their part on the bar (Kara #keys [data-h]); the Curves and
            // Anim rows have no part to light, so they go without the line.
            if (!curve_view_ && !anim_view_)
                k::PaintText(pdl, k::Role::Body, "Point at a row to see it on the bar",
                             ImVec2(po.x + 21.f * s + title_w + 16.f * s, po.y + 29.f * s), 15.f,
                             t::U32(t::text_dim));
        }
        d.customise_hover_part = -1;
        ImGui::SetCursorScreenPos(ImVec2(po.x + 1071.f * s, po.y + 21.f * s));
        if (ImGui::InvisibleButton("##kara-keys-close", ImVec2(28.f * s, 28.f * s)))
            d.shortcuts_open = false;
        {
            const bool chov = ImGui::IsItemHovered();
            const ImVec2 cmn = ImGui::GetItemRectMin(), cmx = ImGui::GetItemRectMax();
            if (chov)
                pdl->AddRectFilled(cmn, cmx, IM_COL32(28, 28, 31, 255), 4.f * s);
            draw_kara_x16(pdl, ImVec2((cmn.x + cmx.x) * 0.5f, (cmn.y + cmx.y) * 0.5f), s,
                          t::U32(chov ? t::text_primary : t::text_muted));
        }

        // Kara .ana (148 tall, #17171A r8): a mini ruler, lane and strip, and nine labelled parts.
        const ImVec2 A(po.x + 21.f * s, po.y + 69.f * s);
        auto AP = [&](float x, float y) { return ImVec2(A.x + x * s, A.y + y * s); };
        pdl->AddRectFilled(A, AP(1078.f, 148.f), t::U32(t::bg_field_soft), 8.f * s);
        pdl->AddRectFilled(AP(16.f, 26.f), AP(947.5f, 44.f), IM_COL32(38, 38, 42, 255));
        for (int ti = 0; 16.f + ti * 22.f <= 947.f; ++ti) {
            const bool major = ti % 5 == 0;
            const float x = 16.f + ti * 22.f;
            pdl->AddRectFilled(AP(x, 44.f - (major ? 8.f : 4.f)), AP(x + 1.f, 44.f),
                               major ? IM_COL32(139, 139, 147, 255) : IM_COL32(85, 85, 92, 255));
        }
        pdl->AddRectFilled(AP(16.f, 73.f), AP(947.5f, 74.f), IM_COL32(44, 44, 48, 255));
        pdl->AddRectFilled(AP(16.f, 81.f), AP(947.5f, 94.f), IM_COL32(31, 31, 35, 255), 7.f * s);
        kara_stroke_rect(pdl, AP(16.f, 81.f), AP(947.5f, 94.f), IM_COL32(52, 52, 58, 255), 7.f * s,
                         ImDrawFlags_RoundCornersAll, s);
        struct AnaCallout {
            const char* name;
            const char* note;
            float lead_top;
            int hi; // the bar part it lights (Kara .it data-h)
        };
        static const AnaCallout kAnaItems[9]{
            {"In to Out", "Loop range", 44.f, kHiRange},
            {"Camera", "Click to go there", 70.f, kPartCams},
            {"Current camera", "Where you are", 71.f, kPartCams},
            {"Kill", "By the picked player", 71.f, kPartKills},
            {"Death", "Of the picked player", 71.f, kPartKills},
            {"Your mark", "Name and colour it", 24.f, kPartMarks},
            {"Fight", "Many kills at once", 95.f, kPartPreview},
            {"Zoom bar", "What you see now", 97.f, kPartPreview},
            {"Side bar", "Double-click resets", 76.f, kPartSide},
        };
        for (int i = 0; i < 9; ++i) {
            const float cx = 16.f + 116.4f * (float(i) + 0.5f);
            {
                // Kara .ana .it: the column under the pointer turns rgba(255,255,255,.05), r6.
                const ImVec2 i0 = AP(cx - 58.2f, 0.f), i1 = AP(cx + 58.2f, 148.f);
                if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(i0, i1)) {
                    pdl->AddRectFilled(i0, i1, IM_COL32(255, 255, 255, 13), 6.f * s);
                    d.customise_hover_part = kAnaItems[i].hi;
                }
            }
            const ImU32 pin = t::U32(t::pin_kill);
            if (i == 0) { // In..Out band with 3 px grips
                pdl->AddRectFilled(AP(cx - 49.2f, 26.f), AP(cx + 49.2f, 44.f), IM_COL32(47, 92, 183, 153));
                pdl->AddRectFilled(AP(cx - 49.2f, 26.f), AP(cx - 46.2f, 44.f), pin);
                pdl->AddRectFilled(AP(cx + 46.2f, 26.f), AP(cx + 49.2f, 44.f), pin);
            } else if (i == 1 || i == 2) { // camera tags
                const bool now = i == 2;
                const float w = now ? 29.1f : 18.f;
                const ImVec2 t0 = AP(cx - w * .5f, 50.f), t1 = AP(cx + w * .5f, 68.f);
                pdl->AddRectFilled(t0, t1, now ? t::U32(t::playhead) : t::U32(t::bg_field_soft), 4.f * s);
                kara_stroke_rect(pdl, t0, t1, now ? t::U32(t::playhead) : t::U32(t::check_on_rim), 4.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                const char* num = now ? "4" : "2";
                const float nw = k::TextWidth(num, k::Role::Chip);
                const ImU32 ink = now ? t::U32(t::bg_surface) : t::U32(t::text_muted);
                if (now) {
                    draw_kara_video(pdl, AP(cx - 4.5f, 59.f), 12.f * s, ink, 0.8f * s);
                    k::PaintText(pdl, k::Role::Chip, num, AP(cx + 3.5f, 51.f), 16.f, ink);
                } else {
                    k::PaintText(pdl, k::Role::Chip, num, AP(cx - nw * .5f, 51.f), 16.f, ink);
                }
            } else if (i == 3 || i == 4) { // kill / death pins
                const bool kill = i == 3;
                const ImU32 col = t::U32(kill ? t::pin_kill : t::pin_death);
                pdl->AddRectFilled(AP(cx - 1.f, 49.f), AP(cx + 1.f, 69.f), col);
                pdl->AddCircleFilled(AP(cx, kill ? 52.f : 66.f), 3.f * s, col, 12);
            } else if (i == 5) { // mark flag
                const std::uint32_t rgb = ::demo_workspace_wire::kMarkerRgb[0];
                const ImU32 mcol =
                    IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);
                const ImVec2 shield[5]{AP(cx - 5.f, 10.f), AP(cx + 5.f, 10.f), AP(cx + 5.f, 18.f),
                                       AP(cx, 22.f), AP(cx - 5.f, 18.f)};
                pdl->AddConvexPolyFilled(shield, 5, mcol);
            } else if (i == 6) { // fight: amber band with a kill, a kill and a death tick
                pdl->AddRectFilled(AP(cx - 19.f, 81.f), AP(cx + 19.f, 94.f), IM_COL32(245, 166, 76, 102));
                pdl->AddRectFilled(AP(cx - 10.f, 83.f), AP(cx - 9.f, 92.f), pin);
                pdl->AddRectFilled(AP(cx - 1.f, 83.f), AP(cx, 92.f), pin);
                pdl->AddRectFilled(AP(cx + 8.f, 83.f), AP(cx + 9.f, 92.f), t::U32(t::pin_death));
            } else if (i == 7) { // zoom window with its round ends (the bar's .view and .hand)
                pdl->AddRectFilled(AP(cx - 37.f, 82.f), AP(cx + 37.f, 93.f), IM_COL32(44, 44, 48, 255), 6.f * s);
                kara_stroke_rect(pdl, AP(cx - 37.f, 82.f), AP(cx + 37.f, 93.f), t::U32(t::text_muted), 6.f * s,
                                 ImDrawFlags_RoundCornersAll, s);
                for (const float hx : {cx - 30.f, cx + 30.f}) {
                    pdl->AddCircleFilled(AP(hx, 87.5f), 8.f * s, t::U32(t::bg_field_soft), 20);
                    pdl->AddCircle(AP(hx, 87.5f), 8.f * s, IM_COL32(148, 148, 148, 255), 20, s);
                }
            } else { // side bar with its round ends
                pdl->AddRectFilled(AP(cx - 1.f, 30.f), AP(cx + 1.f, 70.f), IM_COL32(52, 52, 58, 255));
                for (const float hy : {30.f, 70.f}) {
                    pdl->AddCircleFilled(AP(cx, hy), 6.f * s, t::U32(t::bg_field_soft), 20);
                    pdl->AddCircle(AP(cx, hy), 6.f * s, IM_COL32(148, 148, 148, 255), 20, s);
                }
            }
            pdl->AddRectFilled(AP(cx - .5f, kAnaItems[i].lead_top), AP(cx + .5f, 104.f),
                               IM_COL32(93, 93, 93, 255));
            const float nw = k::TextWidth(kAnaItems[i].name, k::Role::BodyMedium);
            const float dw = k::TextWidth(kAnaItems[i].note, k::Role::Small);
            k::PaintText(pdl, k::Role::BodyMedium, kAnaItems[i].name, AP(cx - nw * 0.5f, 107.f), 15.f,
                         t::U32(t::text_primary));
            k::PaintText(pdl, k::Role::Small, kAnaItems[i].note, AP(cx - dw * 0.5f, 123.f), 14.f,
                         t::U32(t::text_dim));
        }

        const float col_w = (1078.f - 2.f * 16.f) / 3.f;
        for (int c = 0; c < 3; ++c) {
            const float cx = 21.f + c * (col_w + 16.f);
            paint_oracle(pdl, kSecTitles[c], ImVec2(po.x + cx * s, po.y + 239.f * s), 16.f, 20.8f,
                         t::U32(t::text_primary), s);
            const float cy = 275.f;
            const float rh = 33.f;
            const int n = kSecCount[c];
            pdl->AddRectFilled(ImVec2(po.x + cx * s, po.y + cy * s),
                               ImVec2(po.x + (cx + col_w) * s, po.y + (cy + n * rh) * s),
                               t::U32(t::bg_field_soft), 8.f * s);
            for (int r = 0; r < n; ++r) {
                const KeyRow& row = kSecRows[c][r];
                const float ry = cy + r * rh;
                const ImVec2 r0(po.x + cx * s, po.y + ry * s), r1(po.x + (cx + col_w) * s, po.y + (ry + rh) * s);
                const bool rhov = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(r0, r1);
                if (rhov && row.hi >= 0)
                    d.customise_hover_part = row.hi;
                if (rhov)
                    pdl->AddRectFilled(r0, r1, IM_COL32(31, 31, 35, 255),
                                       (r == 0 || r == n - 1) ? 8.f * s : 0.f,
                                       r == 0 && r == n - 1 ? ImDrawFlags_RoundCornersAll
                                       : r == 0             ? ImDrawFlags_RoundCornersTop
                                       : r == n - 1         ? ImDrawFlags_RoundCornersBottom
                                                            : ImDrawFlags_None);
                if (r + 1 < n)
                    pdl->AddRectFilled(ImVec2(r0.x, r1.y - s), r1, IM_COL32(36, 36, 40, 255));
                // Kara .kr .pic (46x24, r5, #0A0A0B) 5 in, then 11 px to the name.
                const ImVec2 kmn(std::round(po.x + (cx + 5.f) * s), std::round(po.y + (ry + 4.5f) * s));
                const ImVec2 kmx(kmn.x + std::round(46.f * s), kmn.y + std::round(24.f * s));
                pdl->AddRectFilled(kmn, kmx, IM_COL32(10, 10, 11, 255), 5.f * s);
                const ImVec2 kc(std::round((kmn.x + kmx.x) * 0.5f), std::round((kmn.y + kmx.y) * 0.5f));
                if (row.pic >= kPicPart)
                    draw_kara_customise_pic(pdl, kc, s, row.pic - kPicPart, true, "1x", "11:20");
                else if (row.pic == kPicShut)
                    draw_kara_eye(pdl, kc, s, false, t::U32(t::text_hover));
                else
                    draw_kara_shortcut_pic(pdl, kc, s, row.pic);
                k::PaintText(pdl, k::Role::Body, row.what, ImVec2(po.x + (cx + 62.f) * s, po.y + (ry + 9.f) * s),
                             15.f, t::U32(rhov ? t::text_primary : t::text_hover));
                float right = cx + col_w - 12.f;
                if (row.keys) {
                    // Kara .kr kbd: 20 tall, padded 6, at least 20, 1 px #34343A, 500 11 #D4D4D8, 4 apart.
                    char part[4][24]{};
                    int nk = 0;
                    for (const char* q = row.keys; *q && nk < 4;) {
                        const char* e = std::strchr(q, '+');
                        const std::size_t len = e ? std::size_t(e - q) : std::strlen(q);
                        std::snprintf(part[nk], sizeof(part[nk]), "%.*s", int(len), q);
                        ++nk;
                        q = e ? e + 1 : q + len;
                    }
                    for (int ki = nk - 1; ki >= 0; --ki) {
                        const float tw = k::TextWidth(part[ki], k::Role::Chip);
                        const float w = std::max(20.f, std::ceil(tw) + 12.f);
                        const ImVec2 c0(po.x + (right - w) * s, po.y + (ry + 6.5f) * s);
                        const ImVec2 c1(po.x + right * s, po.y + (ry + 26.5f) * s);
                        kara_stroke_rect(pdl, c0, c1, IM_COL32(52, 52, 58, 255), 4.f * s,
                                         ImDrawFlags_RoundCornersAll, s);
                        k::PaintText(pdl, k::Role::Chip, part[ki],
                                     ImVec2(c0.x + (w - tw) * .5f * s, c0.y + 1.f * s), 18.f,
                                     t::U32(t::text_hover));
                        right -= w + 4.f;
                    }
                } else if (row.how) {
                    const float hw = k::TextWidth(row.how);
                    k::PaintText(pdl, k::Role::Body, row.how,
                                 ImVec2(po.x + (right - hw) * s, po.y + (ry + 9.f) * s), 15.f,
                                 t::U32(rhov ? t::text_hover : t::text_muted));
                }
            }
        }
        k::EndRegion();
        const bool kbg = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
        if (kbg && ImGui::IsMouseDragging(0)) {
            if (!d.keys_panel_drag_active) {
                d.keys_panel_drag_active = true;
                d.keys_panel_raw_offset = d.keys_panel_offset;
            }
            d.keys_panel_raw_offset.x += io.MouseDelta.x;
            d.keys_panel_raw_offset.y += io.MouseDelta.y;
            float nx = d.keys_panel_raw_offset.x;
            if (std::abs(nx) < 18.f * s)
                nx = 0.f;
            d.keys_panel_offset = ImVec2(nx, d.keys_panel_raw_offset.y);
        } else {
            d.keys_panel_drag_active = false;
        }
        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
            ImGui::IsMouseDoubleClicked(0)) {
            d.keys_panel_offset = ImVec2();
            d.keys_panel_raw_offset = ImVec2();
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
}
}
