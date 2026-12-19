// Shared shot-time curve workspace. Rendering never evaluates or seeks the game.
#include "dolly_overlay_panel.hpp"
#include "dolly_anim_timeline.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_lite.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_visualization_runtime.hpp"
#include "dolly_ui_tokens_generated.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace dolly {
namespace {
// After Effects-style gold: tangent handle diamonds and the selected key.
constexpr ImVec4 kEaseGold(0.949f, 0.757f, 0.306f, 1.f);
ImVec4 curve_color(unsigned rgb, float alpha = 1) {
    return ImVec4(float((rgb >> 16) & 255) / 255, float((rgb >> 8) & 255) / 255,
                  float(rgb & 255) / 255, alpha);
}
const char* const groups[]{"Position", "Rotation", "Framing", "Speed"};
const char* const channels[]{"X", "Y", "Z", "Pitch", "Yaw", "Roll", "Aspect ratio"};
unsigned channel_color(unsigned channel) {
    return channel == 0 || channel == 3   ? 0xF0525Au
           : channel == 1 || channel == 4 ? 0x7DC242u
           : channel == 2 || channel == 5 ? 0x4C8DF6u
                                          : 0xE9A23Bu;
}
// Kara Curves palette: X #F0525A, Y #7DC242, Z #4C8DF6, W/Aspect #E9A23B.
constexpr unsigned kAnimCurveColors[9]{0xF0525A, 0x7DC242, 0x4C8DF6, 0xF0525A, 0x7DC242,
                                       0x4C8DF6, 0xE9A23B, 0xE9A23B, 0x6FD3C8};
unsigned rail_curve_rgb(unsigned channel) {
    // The rail Curves card colours each group's channels X, Y, Z; Aspect (Framing's only
    // channel) takes the first colour like the prototype.
    return channel == 0 || channel == 6 ? 0xF0525Au
           : channel == 1 ? 0x7DC242u
           : channel == 2 ? 0x4C8DF6u
                          : kAnimCurveColors[channel % 9];
}
// Kara #graph key diamonds, hollow silver Bezier handles, and 10x8 rounded white playhead cap.
// Unselected keys are channel-colored diamonds (half-diagonal 3.5 px) with a 1.5 px #0F1012
// outline; the selected key is a white diamond (4.75 px, 2 px outline). Both grow with the lane
// height: z = 1 + (lane - 32) / 90 (prototype graph()).
constexpr float kKeyDot = 3.5f, kKeyDotChosen = 4.75f, kHandleDot = 2.75f;
float g_curve_key_zoom = 1.f;
// SVG `paint-order: stroke` with round joins: the outline sits under the fill, so the fill keeps
// its whole half-diagonal `r` and half the outline width shows around it.
void key_diamond(ImDrawList* draw, ImVec2 p, float r, float outline, ImU32 fill, ImU32 rim) {
    constexpr float kQ = 0.78539816f; // 45 degrees
    const float e = outline * .5f;
    draw->PathArcTo(ImVec2(p.x, p.y - r), e, -3 * kQ, -kQ, 4);
    draw->PathArcTo(ImVec2(p.x + r, p.y), e, -kQ, kQ, 4);
    draw->PathArcTo(ImVec2(p.x, p.y + r), e, kQ, 3 * kQ, 4);
    draw->PathArcTo(ImVec2(p.x - r, p.y), e, 3 * kQ, 5 * kQ, 4);
    draw->PathFillConvex(rim);
    const ImVec2 d[]{ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                     ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
    draw->AddConvexPolyFilled(d, 4, fill);
}
void key_circle(ImDrawList* draw, ImVec2 p, float s, ImU32 fill, bool chosen) {
    key_diamond(draw, p, (chosen ? kKeyDotChosen : kKeyDot) * g_curve_key_zoom * s,
                (chosen ? 2.0f : 1.5f) * s, chosen ? IM_COL32(255, 255, 255, 255) : fill,
                IM_COL32(15, 16, 18, 255));
}
// Kara hollow silver Bezier handle: #0F1012 fill with #D4D4D8 1.25 px stroke (white on hover/drag).
void handle_dot(ImDrawList* draw, ImVec2 p, ImVec2 key, float s, bool hot, bool grabbed) {
    (void)key;
    const float r = kHandleDot * g_curve_key_zoom * s;
    if (hot || grabbed)
        draw->AddCircle(p, r + 2.25f * s,
                        ImGui::GetColorU32(ImVec4(1, 1, 1, grabbed ? .9f : .55f)), 20, 1.25f * s);
    draw->AddCircleFilled(p, r, IM_COL32(15, 16, 18, 255), 16);
    draw->AddCircle(p, r,
                    (hot || grabbed) ? IM_COL32(255, 255, 255, 255) : IM_COL32(212, 212, 216, 255),
                    16, (hot || grabbed ? 1.5f : 1.25f) * s);
}
void curve_playhead_cap(ImDrawList* draw, float x, float top_y, float s, ImU32 col) {
    draw->AddRectFilled(ImVec2(x - 5.0f * s, top_y), ImVec2(x + 5.0f * s, top_y + 8.0f * s), col,
                        2.5f * s);
}
// Keep an overshoot handle dot inside the clickable plot box while preserving
// its tangent arm angle from `anchor`, so handles dragged to -0.5 or 1.5 stay
// visible and grabbable instead of hiding behind the header or off-edge.
ImVec2 clamp_handle_to_rect(ImVec2 anchor, ImVec2 point, ImVec2 lo, ImVec2 hi) {
    float t = 1.0f;
    const float dx = point.x - anchor.x, dy = point.y - anchor.y;
    if (dx < -1e-4f && point.x < lo.x)
        t = std::min(t, (lo.x - anchor.x) / dx);
    else if (dx > 1e-4f && point.x > hi.x)
        t = std::min(t, (hi.x - anchor.x) / dx);
    if (dy < -1e-4f && point.y < lo.y)
        t = std::min(t, (lo.y - anchor.y) / dy);
    else if (dy > 1e-4f && point.y > hi.y)
        t = std::min(t, (hi.y - anchor.y) / dy);
    t = std::clamp(t, 0.0f, 1.0f);
    return ImVec2(std::clamp(anchor.x + dx * t, lo.x, hi.x),
                  std::clamp(anchor.y + dy * t, lo.y, hi.y));
}
// Dense screen-pixel sample times across [t0, t1], with extra quadratic
// clusters near each key boundary so steep Bezier eases (e.g. x1 near 0) draw
// smoothly without straight chords at either end.
std::vector<double> build_curve_sample_times(double t0, double t1, int uniform_steps,
                                             const std::vector<double>& key_times) {
    const double span = std::max(1e-9, t1 - t0);
    std::vector<double> out;
    out.reserve(std::size_t(uniform_steps) + 1 + key_times.size() * 18);
    for (int i = 0; i <= uniform_steps; ++i)
        out.push_back(t0 + span * i / uniform_steps);
    static constexpr double kEdgeU[]{0.002, 0.006, 0.014, 0.028, 0.05, 0.085, 0.13};
    for (std::size_t i = 0; i < key_times.size(); ++i) {
        const double kt = key_times[i];
        if (kt >= t0 - 1e-9 && kt <= t1 + 1e-9) {
            if (kt - 1e-5 > t0)
                out.push_back(kt - 1e-5);
            out.push_back(kt);
        }
        if (i + 1 < key_times.size()) {
            const double a = key_times[i], b = key_times[i + 1];
            if (b <= t0 || a >= t1 || b <= a + 1e-6)
                continue;
            const double seg = b - a;
            for (double u : kEdgeU) {
                const double t_lo = a + seg * u;
                const double t_hi = b - seg * u;
                if (t_lo > t0 && t_lo < t1)
                    out.push_back(t_lo);
                if (t_hi > t0 && t_hi < t1)
                    out.push_back(t_hi);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end(),
                          [](double x, double y) { return std::abs(x - y) < 1e-7; }),
              out.end());
    return out;
}
double channel_min(unsigned channel) {
    return channel == 6 ? .5 : -1e8;
}
double channel_max(unsigned channel) {
    return channel == 6 ? 4 : 1e8;
}
bool request_curve(EditorAction action, const VisualizationPath& graph, unsigned index,
                   unsigned channel = 0, double value = 0) {
    CameraPose request{};
    request[0] = graph.project_revision();
    request[1] = channel;
    request[2] = value;
    request[3] = graph.graph_keys()[index].time;
    request[4] = std::uint32_t(graph.session_id());
    request[5] = std::uint32_t(graph.session_id() >> 32);
    return editor_enqueue(action, index, &request);
}
bool request_tangent(const VisualizationPath& graph, unsigned index, unsigned axis, unsigned mode,
                     double incoming, double outgoing) {
    CameraPose request{double(graph.project_revision()),
                       incoming,
                       outgoing,
                       graph.graph_keys()[index].time,
                       double(std::uint32_t(graph.session_id())),
                       double(std::uint32_t(graph.session_id() >> 32)),
                       0};
    return editor_enqueue(EditorAction::SetCameraPositionTangents, index * 12 + axis * 4 + mode,
                          &request);
}
// One camera key's outgoing segment ease (SetCameraEase): a curve request
// whose value is the ease word.
bool request_ease(const VisualizationPath& graph, unsigned index, std::uint32_t word) {
    if (index + 1 >= graph.graph_keys().size())
        return false;
    CameraPose request{};
    request[0] = graph.project_revision();
    request[1] = 0;
    request[2] = double(word);
    request[3] = graph.graph_keys()[index].time;
    request[4] = std::uint32_t(graph.session_id());
    request[5] = std::uint32_t(graph.session_id() >> 32);
    return editor_enqueue(EditorAction::SetCameraEase, index, &request);
}
// The Ease bar's choice for an ease word: 0 Linear, 1 Easy Ease, 2 Step, -1
// custom handles or the shot's own interpolation (no ease authored).
int ease_choice(std::uint32_t word) {
    if (word == (kCameraEasePreset | 0u))
        return 0;
    if (word == (kCameraEasePreset | 1u))
        return 1;
    if (word == (kCameraEasePreset | 2u))
        return 2;
    CameraEase ease;
    if (!camera_ease_handles(word, ease))
        return -1;
    const CameraEase linear = camera_ease_preset(0), smooth = camera_ease_preset(1);
    if (ease.x1 == linear.x1 && ease.y1 == linear.y1 && ease.x2 == linear.x2 &&
        ease.y2 == linear.y2)
        return 0;
    if (ease.x1 == smooth.x1 && ease.y1 == smooth.y1 && ease.x2 == smooth.x2 &&
        ease.y2 == smooth.y2)
        return 1;
    return -1;
}
void dashed_line(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 color, float scale, float& phase) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (!(length > 0))
        return;
    const float period = 10 * scale, dash = 5 * scale;
    // A clipped segment can be very long when zoomed; bound the work to its
    // visible portion before calling this helper.
    for (float at = -phase; at < length; at += period) {
        const float begin = std::max(0.f, at), end = std::min(length, at + dash);
        if (end <= begin)
            continue;
        draw->AddLine(ImVec2(a.x + dx * begin / length, a.y + dy * begin / length),
                      ImVec2(a.x + dx * end / length, a.y + dy * end / length), color, scale);
    }
    phase = std::fmod(phase + length, period);
}
bool clip_segment(ImVec2& a, ImVec2& b, const ImVec2& low, const ImVec2& high) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    float enter = 0, leave = 1;
    const float p[]{-dx, dx, -dy, dy}, q[]{a.x - low.x, high.x - a.x, a.y - low.y, high.y - a.y};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0)
                return false;
        } else if (p[i] < 0)
            enter = std::max(enter, q[i] / p[i]);
        else
            leave = std::min(leave, q[i] / p[i]);
        if (enter > leave)
            return false;
    }
    const auto original = a;
    a = ImVec2(original.x + enter * dx, original.y + enter * dy);
    b = ImVec2(original.x + leave * dx, original.y + leave * dy);
    return true;
}
void format_value(char* label, std::size_t size, double value, unsigned channel) {
    // Keep the ordinary value readable, without scientific notation at normal
    // world-coordinate magnitudes. Numeric editing retains the complete double.
    std::snprintf(label, size,
                  channel == 6              ? "%.3f"
                  : std::abs(value) < 10000 ? "%.1f"
                                            : "%.0f",
                  value);
}
void curve_tooltip(float scale, const char* title, const char* value, const char* help) {
    using namespace ImGui;
    // Plot children intentionally have no padding. Tooltips are separate
    // windows and must not inherit that zero-padding plotting style.
    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * scale, 8 * scale));
    PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * scale, 4 * scale));
    const auto* viewport = GetMainViewport();
    const float width = std::max(1.f, std::min(310 * scale, viewport->WorkSize.x - 36 * scale));
    SetNextWindowSizeConstraints(ImVec2(0, 0),
                                 ImVec2(std::max(1.f, viewport->WorkSize.x - 16 * scale),
                                        std::max(1.f, viewport->WorkSize.y - 16 * scale)));
    if (BeginTooltip()) {
        PushTextWrapPos(GetCursorPosX() + width);
        TextUnformatted(title);
        if (value && *value)
            TextUnformatted(value);
        PushStyleColor(ImGuiCol_Text, GetStyleColorVec4(ImGuiCol_TextDisabled));
        for (const char* line = help; line && *line;) {
            const char* end = std::strchr(line, '\n');
            TextUnformatted(line, end);
            line = end ? end + 1 : nullptr;
        }
        PopStyleColor();
        PopTextWrapPos();
        EndTooltip();
    }
    PopStyleVar(2);
}

// ---- The Kara Curves card (replay-bar prototype, Curves tab) ------------------------------
// Design px from the card window's top-left. The content starts at (20, 10); a 184 px gutter
// holds the camera label, the groups, channels and value labels; the ruler, the camera lane,
// the graph and the preview strip share x = 204 .. plot_r. With the lane-height side bar
// (#side, 16 px at x right - 16) they stop at content x 1058 (plot_r = right - 22); without
// it they run to the card's right edge. The camera lane is the bar's lane height tall.
struct CurveCard {
    ImVec2 o;
    float s = 1, w = 1120, h = 355, right = 1100, plot_r = 1078, lane = 32, graph_y = 111,
          graph_b = 247, strip_y = 267, bottom_y = 307;
    bool side = true;
    ImVec2 at(float x, float y) const { return ImVec2(o.x + x * s, o.y + y * s); }
};
constexpr float kCurveLeft = 20, kCurveTop = 10, kCurvePlotX = 204, kCurveRulerY = 59,
                kCurveCamsY = 79, kCurveCardH = 355, kCurveSideW = 16;
// Expanded to the window, the card's first row holds the mode tabs (draw_dock_modes): the
// Curves rows start below them.
float g_curve_card_top = 0;
// The bar's lane height (#side, 24 .. 64) and whether its side bar is shown, set each frame.
float g_curve_lane = 32;
bool g_curve_side = true;
CurveCard curve_card(float s) {
    CurveCard c;
    c.o = ImGui::GetWindowPos();
    c.o.y += g_curve_card_top * s;
    c.s = s;
    c.w = std::max(1120.f, ImGui::GetWindowWidth() / s);
    // The prototype's card is 187 + lane + max(136, 4 x lane) tall (kCurveCardH at lane 32);
    // the rows follow the card the bar gives us (the graph takes any difference).
    c.h = std::max(kCurveCardH - 60, ImGui::GetWindowHeight() / s - g_curve_card_top);
    c.right = c.w - 20;
    c.side = g_curve_side;
    c.plot_r = c.side ? c.right - kCurveSideW - 6 : c.right;
    // The prototype's card grows with the lane; while the bar gives a shorter card, the lane
    // stops where the graph would get under 136 px (never below 32), so the gutter's rows
    // always fit. Keys and chips scale with the lane actually drawn.
    c.lane = std::min(g_curve_lane, std::max(32.f, c.h - 108 - kCurveCamsY - 136));
    g_curve_key_zoom = 1.f + (c.lane - 32.f) / 90.f;
    c.graph_y = kCurveCamsY + c.lane;
    c.graph_b = std::max(c.graph_y + 40, c.h - 108);
    c.strip_y = c.h - 88;
    c.bottom_y = c.h - 48;
    return c;
}
constexpr ImU32 kCurveLine = IM_COL32(41, 41, 45, 255);     // #29292D
constexpr ImU32 kCurveBand = IM_COL32(23, 23, 23, 255);     // #171717 ruler / gutter head
constexpr ImU32 kCurveGrid = IM_COL32(28, 28, 31, 255);     // #1C1C1F
constexpr ImU32 kCurveZero = IM_COL32(48, 48, 53, 255);     // #303035
constexpr ImU32 kCurveKeyOn = IM_COL32(58, 58, 64, 255);    // #3A3A40 selected key line
constexpr ImU32 kCurveAxisText = IM_COL32(111, 111, 120, 255); // #6F6F78
constexpr ImU32 kCurveCardBg = IM_COL32(15, 16, 18, 255);   // #0F1012
ImU32 curve_alpha(ImVec4 c, float a) {
    c.w *= a;
    return rail_theme::U32(c);
}

enum CurveGlyph {
    kGlyphPrev,
    kGlyphBack,
    kGlyphPlay,
    kGlyphPause,
    kGlyphFwd,
    kGlyphNext,
    kGlyphLoop,
    kGlyphExpand,
    kGlyphRestore,
    kGlyphUndo,
    kGlyphRedo,
    kGlyphBin,
    kGlyphVideo,
    kGlyphCamera
};
// The prototype's 16 px stroke icons (svg stroke 1.5), drawn around `c`.
void curve_glyph(ImDrawList* dl, ImVec2 c, float s, int kind, ImU32 col) {
    const float sw = 1.5f * s;
    auto line = [&](float x0, float y0, float x1, float y1) {
        dl->AddLine(ImVec2(c.x + x0 * s, c.y + y0 * s), ImVec2(c.x + x1 * s, c.y + y1 * s), col,
                    sw);
    };
    auto poly = [&](std::initializer_list<ImVec2> pts, bool closed) {
        ImVec2 p[8];
        int n = 0;
        for (const auto& q : pts)
            if (n < 8)
                p[n++] = ImVec2(c.x + q.x * s, c.y + q.y * s);
        dl->AddPolyline(p, n, col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, sw);
    };
    switch (kind) {
    case kGlyphPrev:
        line(-4.5f, -4.5f, -4.5f, 4.5f);
        poly({ImVec2(4.5f, -4.2f), ImVec2(-2.2f, 0), ImVec2(4.5f, 4.2f)}, true);
        break;
    case kGlyphBack:
        poly({ImVec2(2.f, -3.8f), ImVec2(-2.2f, 0), ImVec2(2.f, 3.8f)}, false);
        break;
    case kGlyphPlay:
        poly({ImVec2(-3.5f, -5.f), ImVec2(5.f, 0), ImVec2(-3.5f, 5.f)}, true);
        break;
    case kGlyphPause:
        line(-2.5f, -4.5f, -2.5f, 4.5f);
        line(2.5f, -4.5f, 2.5f, 4.5f);
        break;
    case kGlyphFwd:
        poly({ImVec2(-2.f, -3.8f), ImVec2(2.2f, 0), ImVec2(-2.f, 3.8f)}, false);
        break;
    case kGlyphNext:
        line(4.5f, -4.5f, 4.5f, 4.5f);
        poly({ImVec2(-4.5f, -4.2f), ImVec2(2.2f, 0), ImVec2(-4.5f, 4.2f)}, true);
        break;
    case kGlyphLoop:
        poly({ImVec2(-4.5f, -.5f), ImVec2(-4.5f, -2.3f), ImVec2(-3.3f, -3.5f), ImVec2(4.5f, -3.5f)},
             false);
        poly({ImVec2(2.5f, -5.5f), ImVec2(4.5f, -3.5f), ImVec2(2.5f, -1.5f)}, false);
        poly({ImVec2(4.5f, .5f), ImVec2(4.5f, 2.3f), ImVec2(3.3f, 3.5f), ImVec2(-4.5f, 3.5f)},
             false);
        poly({ImVec2(-2.5f, 1.5f), ImVec2(-4.5f, 3.5f), ImVec2(-2.5f, 5.5f)}, false);
        break;
    case kGlyphExpand:
    case kGlyphRestore: {
        const bool out = kind == kGlyphExpand;
        // Corner arrows out to the top-left and bottom-right (in for Restore).
        const float tip = out ? 5.5f : 1.2f, tail = out ? 1.2f : 5.5f, head = out ? 3.3f : -3.3f;
        poly({ImVec2(-tip, -tip + head), ImVec2(-tip, -tip), ImVec2(-tip + head, -tip)}, false);
        line(-tip, -tip, -tail, -tail);
        poly({ImVec2(tip, tip - head), ImVec2(tip, tip), ImVec2(tip - head, tip)}, false);
        line(tip, tip, tail, tail);
        break;
    }
    case kGlyphUndo:
    case kGlyphRedo: {
        const float m = kind == kGlyphUndo ? 1.f : -1.f;
        poly({ImVec2(-2.f * m, -4.8f), ImVec2(-5.5f * m, -2.f), ImVec2(-2.f * m, .8f)}, false);
        poly({ImVec2(-5.f * m, -2.f), ImVec2(2.5f * m, -2.f), ImVec2(5.2f * m, 1.f),
              ImVec2(2.2f * m, 4.5f)},
             false);
        break;
    }
    case kGlyphBin:
        line(-5.f, -3.5f, 5.f, -3.5f);
        line(-1.6f, -5.5f, 1.6f, -5.5f);
        poly({ImVec2(-3.8f, -3.5f), ImVec2(-3.f, 5.5f), ImVec2(3.f, 5.5f), ImVec2(3.8f, -3.5f)},
             false);
        break;
    case kGlyphVideo:
        dl->AddRect(ImVec2(c.x - 6.f * s, c.y - 4.f * s), ImVec2(c.x + 2.f * s, c.y + 4.f * s), col,
                    1.5f * s, 0, 1.25f * s);
        poly({ImVec2(2.f, -1.3f), ImVec2(6.f, -3.3f), ImVec2(6.f, 3.3f), ImVec2(2.f, 1.3f)}, true);
        break;
    case kGlyphCamera:
        dl->AddRect(ImVec2(c.x - 6.5f * s, c.y - 3.5f * s), ImVec2(c.x + 6.5f * s, c.y + 5.f * s),
                    col, 2.f * s, 0, 1.25f * s);
        poly({ImVec2(-2.5f, -3.5f), ImVec2(-1.5f, -5.5f), ImVec2(1.5f, -5.5f), ImVec2(2.5f, -3.5f)},
             false);
        dl->AddCircle(ImVec2(c.x, c.y + .8f * s), 2.3f * s, col, 16, 1.25f * s);
        break;
    default:
        break;
    }
}

// The prototype's 28 x 28 .cell / .icon: #A6A6A6 glyph, #1C1C1F + white on hover, 35 % when
// disabled. `white` keeps the glyph white (Play).
bool curve_cell(const char* id, const CurveCard& c, float x, float y, int glyph, bool disabled,
                const char* tip, ImVec4* rect = nullptr, bool white = false) {
    using namespace ImGui;
    namespace t = rail_theme;
    const ImVec2 lo = c.at(x, y), hi = c.at(x + 28, y + 28);
    SetCursorScreenPos(lo);
    BeginDisabled(disabled);
    const bool clicked = InvisibleButton(id, ImVec2(28 * c.s, 28 * c.s));
    EndDisabled();
    const bool hovered = IsItemHovered() && !disabled;
    const auto hp = rail_kit::HoverT(GetItemID(), hovered, IsItemActive() && !disabled);
    auto* dl = GetWindowDrawList();
    if (hp.hover > .01f)
        dl->AddRectFilled(lo, hi, curve_alpha(ImVec4(28 / 255.f, 28 / 255.f, 31 / 255.f, 1), hp.hover),
                          4 * c.s);
    ImVec4 col = white ? t::text_primary : t::Mix(t::text_muted, t::text_primary, hp.hover);
    if (disabled)
        col.w = .35f;
    const float k = 1.f - .04f * hp.press;
    curve_glyph(dl, ImVec2((lo.x + hi.x) * .5f, (lo.y + hi.y) * .5f), c.s * k, glyph, t::U32(col));
    if (tip && IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        rail_kit::ShowTooltip(tip);
    if (rect)
        *rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
    return clicked && !disabled;
}

// The prototype's .box: 34 tall, #0E0E0E, 1 px #29292D, radius 4, 500 12 white label; hover
// #17171A; pressed (`on`) #29292D with a #8B8B93 rim; 35 % when disabled; presses to 96 %.
bool curve_box(const char* id, const char* label, const CurveCard& c, float x, float y, float w,
               bool disabled, bool on = false, ImVec4* rect = nullptr, const char* tip = nullptr) {
    using namespace ImGui;
    namespace t = rail_theme;
    namespace k = rail_kit;
    const ImVec2 lo = c.at(x, y), hi = c.at(x + w, y + 34);
    SetCursorScreenPos(lo);
    BeginDisabled(disabled);
    const bool clicked = InvisibleButton(id, ImVec2(w * c.s, 34 * c.s));
    EndDisabled();
    const bool hovered = IsItemHovered() && !disabled;
    const auto hp = k::HoverT(GetItemID(), hovered, IsItemActive() && !disabled);
    const float a = disabled ? .35f : 1.f;
    const float shrink = .02f * hp.press;
    const ImVec2 d((hi.x - lo.x) * shrink, (hi.y - lo.y) * shrink);
    const ImVec2 l2(lo.x + d.x, lo.y + d.y), h2(hi.x - d.x, hi.y - d.y);
    auto* dl = GetWindowDrawList();
    const ImVec4 fill = on ? t::button_default : t::Mix(t::bg_field, t::bg_field_soft, hp.hover);
    dl->AddRectFilled(l2, h2, curve_alpha(fill, a), 4 * c.s);
    dl->AddRect(ImVec2(l2.x + (.5f * c.s - .5f), l2.y + (.5f * c.s - .5f)), ImVec2(h2.x - (.5f * c.s - .5f), h2.y - (.5f * c.s - .5f)),
                curve_alpha(on ? t::text_dim : t::border_default, a), 4 * c.s, 0, c.s);
    const float tw = k::TextWidth(label, k::Role::BodyMedium);
    k::PaintText(dl, k::Role::BodyMedium, label,
                 ImVec2((lo.x + hi.x) * .5f - tw * .5f * c.s, lo.y + 9.5f * c.s), 15,
                 curve_alpha(t::text_primary, a));
    if (tip && IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        k::ShowTooltip(tip);
    if (rect)
        *rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
    return clicked && !disabled;
}

// The prototype's .seg (glide): #0E0E0E + 1 px #1B1B1B, radius 6, padding 2, 28 px items 2 apart
// (padding 0 10), the #29292D thumb glides to the selected item; others #A6A6A6, hover #1C1C1F +
// white. Returns the clicked item (or -1); `hovered` gets the hovered item. `widths` may give
// fixed item widths (0 = hug the label). Item rects go to `rects` (screen px).
struct CurveSegItem {
    const char* id;
    const char* label;
    bool disabled;
    float w;
};
int curve_seg(const char* id, const CurveCard& c, float x, float y, const CurveSegItem* items,
              int count, int selected, bool all_disabled, ImVec4* rects = nullptr,
              int* hovered_out = nullptr, float* width_out = nullptr) {
    using namespace ImGui;
    namespace t = rail_theme;
    namespace k = rail_kit;
    auto* dl = GetWindowDrawList();
    float w[8]{}, total = 2;
    for (int i = 0; i < count && i < 8; ++i) {
        w[i] = items[i].w > 0 ? items[i].w
                              : std::ceil(k::TextWidth(items[i].label, k::Role::Body)) + 20.f;
        total += w[i] + 2;
    }
    if (width_out)
        *width_out = total;
    const ImVec2 lo = c.at(x, y), hi = c.at(x + total, y + 34);
    dl->AddRectFilled(lo, hi, t::U32(t::bg_field), 6 * c.s);
    dl->AddRect(ImVec2(lo.x + (.5f * c.s - .5f), lo.y + (.5f * c.s - .5f)), ImVec2(hi.x - (.5f * c.s - .5f), hi.y - (.5f * c.s - .5f)),
                t::U32(t::border_chip), 6 * c.s, 0, c.s);
    // The thumb glides (a short spring) to the selected item and fades out without one.
    PushID(id);
    auto* st = GetStateStorage();
    const ImGuiID kx = GetID("##thumb-x"), kw = GetID("##thumb-w"), ka = GetID("##thumb-a");
    float sel_x = x + 2, sel_w = 0;
    {
        float cx = x + 2;
        for (int i = 0; i < count && i < 8; ++i) {
            if (i == selected) {
                sel_x = cx;
                sel_w = w[i];
            }
            cx += w[i] + 2;
        }
    }
    float* tx = st->GetFloatRef(kx, -1e9f);
    float* tw_ = st->GetFloatRef(kw, 0);
    float* ta = st->GetFloatRef(ka, 0);
    const float dt = GetIO().DeltaTime;
    const float follow = 1.f - std::exp(-dt * 16.f);
    if (selected >= 0) {
        if (*tx < -1e8f || *ta < .01f) {
            *tx = sel_x;
            *tw_ = sel_w;
        } else {
            *tx += (sel_x - *tx) * follow;
            *tw_ += (sel_w - *tw_) * follow;
        }
    }
    *ta = k::Fade(*ta, selected >= 0 ? 1.f : 0.f, dt);
    if (*ta > .01f)
        dl->AddRectFilled(c.at(*tx, y + 3), c.at(*tx + *tw_, y + 31),
                          curve_alpha(t::button_default, *ta * (all_disabled ? .5f : 1.f)),
                          4 * c.s);
    int clicked = -1;
    float cx = x + 2;
    for (int i = 0; i < count && i < 8; ++i) {
        const bool off = all_disabled || items[i].disabled;
        const ImVec2 blo = c.at(cx, y + 3), bhi = c.at(cx + w[i], y + 31);
        SetCursorScreenPos(blo);
        BeginDisabled(off);
        const bool pressed = InvisibleButton(items[i].id, ImVec2(w[i] * c.s, 28 * c.s));
        EndDisabled();
        const bool hov = IsItemHovered() && !off;
        const auto hp = k::HoverT(GetItemID(), hov && i != selected, IsItemActive() && !off);
        if (hp.hover > .01f)
            dl->AddRectFilled(blo, bhi,
                              curve_alpha(ImVec4(28 / 255.f, 28 / 255.f, 31 / 255.f, 1), hp.hover),
                              4 * c.s);
        ImVec4 col = i == selected ? t::text_primary : t::Mix(t::text_muted, t::text_primary, hp.hover);
        if (off)
            col = i == selected ? t::Mix(t::text_muted, t::text_primary, .5f) : t::text_dim;
        const auto role = i == selected ? k::Role::BodyMedium : k::Role::Body;
        const float lw = k::TextWidth(items[i].label, role);
        k::PaintText(dl, role, items[i].label,
                     ImVec2((blo.x + bhi.x) * .5f - lw * .5f * c.s, blo.y + 6.5f * c.s), 15,
                     t::U32(col));
        if (rects)
            rects[i] = ImVec4(blo.x, blo.y, bhi.x, bhi.y);
        if (hovered_out && IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            *hovered_out = i;
        if (pressed && !off)
            clicked = i;
        cx += w[i] + 2;
    }
    PopID();
    return clicked;
}

// The ruler: 20 px #171717 band with a #29292D bottom line, 1 px #373737 ticks (3 tall),
// #5D5D5D majors (6 tall) and 11 px #A6A6A6 "10 s" labels 5 px right of each major (right-
// aligned near the end). STEPS keeps a major at least 90 px apart.
void curve_ruler(ImDrawList* dl, const CurveCard& c, float x0, float x1, float time_left,
                 float time_right, double t0, double t1) {
    namespace t = rail_theme;
    namespace k = rail_kit;
    const ImVec2 lo = c.at(x0, kCurveRulerY), hi = c.at(x1, kCurveRulerY + 20);
    dl->AddRectFilled(lo, hi, kCurveBand);
    dl->AddRectFilled(ImVec2(lo.x, hi.y - c.s), hi, kCurveLine);
    const double span = std::max(1e-6, t1 - t0);
    const double pps = (time_right - time_left) / c.s / span; // design px per second
    static constexpr double kSteps[][2]{{.25, .05}, {.5, .1},  {1, .25},   {2, .5},
                                        {5, 1},     {10, 2},   {15, 5},    {30, 10},
                                        {60, 15},   {120, 30}, {300, 60},  {600, 120}};
    double major = kSteps[11][0], minor = kSteps[11][1];
    for (const auto& q : kSteps)
        if (q[0] * pps >= 90) {
            major = q[0];
            minor = q[1];
            break;
        }
    auto x_of = [&](double time) {
        return time_left + float((time - t0) / span) * (time_right - time_left);
    };
    dl->PushClipRect(lo, hi, true);
    for (double tk = std::ceil(t0 / minor - 1e-9) * minor; tk <= t1 + 1e-9; tk += minor) {
        if (tk < -1e-6)
            continue;
        const bool big = std::abs(tk / major - std::round(tk / major)) < 1e-6;
        const float x = std::round(x_of(tk));
        dl->AddRectFilled(ImVec2(x, hi.y - c.s - (big ? 6 : 3) * c.s), ImVec2(x + c.s, hi.y - c.s),
                          big ? IM_COL32(93, 93, 93, 255) : IM_COL32(55, 55, 55, 255));
    }
    for (double tk = std::floor(t0 / major) * major; tk <= t1 + 1e-9; tk += major) {
        if (tk < -1e-6)
            continue;
        char label[24];
        std::snprintf(label, sizeof(label), "%g s", std::round(tk * 100) / 100);
        const float x = x_of(tk);
        const float lw = k::TextWidth(label, k::Role::Small) * c.s;
        const bool near_end = x > hi.x - 36 * c.s;
        k::PaintText(dl, k::Role::Small, label,
                     ImVec2(near_end ? x - 5 * c.s - lw : x + 5 * c.s, lo.y + 3 * c.s), 14,
                     t::U32(t::text_muted));
    }
    dl->PopClipRect();
}

// The gutter frame: the #171717 head beside the ruler, the camera label ("Cam A" by a muted
// camera icon), the 1 px #29292D rules between the lanes and the gutter, and the graph's
// bottom rule across the card.
void curve_gutter_frame(ImDrawList* dl, const CurveCard& c, const char* camera_label) {
    namespace t = rail_theme;
    namespace k = rail_kit;
    dl->AddRectFilled(c.at(kCurveLeft, kCurveRulerY), c.at(kCurvePlotX, kCurveRulerY + 20),
                      kCurveBand);
    dl->AddRectFilled(c.at(kCurveLeft, kCurveRulerY + 19), c.at(kCurvePlotX, kCurveRulerY + 20),
                      kCurveLine);
    dl->AddRectFilled(c.at(kCurveLeft, c.graph_y - 1), c.at(c.plot_r, c.graph_y), kCurveLine);
    dl->AddRectFilled(c.at(kCurveLeft, c.graph_b - 1), c.at(c.right, c.graph_b), kCurveLine);
    dl->AddRectFilled(c.at(kCurvePlotX, kCurveRulerY), c.at(kCurvePlotX + 1, c.graph_b), kCurveLine);
    const float mid = kCurveCamsY + c.lane * .5f;
    curve_glyph(dl, c.at(kCurveLeft + 10, mid), c.s, kGlyphCamera, t::U32(t::text_dim));
    k::PaintFit(dl, k::Role::Body, camera_label, c.at(kCurveLeft + 26, mid - 7.5f), 15,
                t::U32(t::text_hover), kCurvePlotX - kCurveLeft - 34);
}

// One camera chip in the camera lane: 18 x 18 #17171A, 1 px #5D5D5D, 11 px 500 number; the
// current camera is 36 x 20, white, with the video icon. Both grow with the lane height
// (prototype .cam: --cs 18 + up x .36, width 18 + up x .2 / 36 + up x .14, up = lane - 32).
// Returns true when clicked.
bool curve_chip(const char* id, const CurveCard& c, float cx, int number, bool now, bool disabled,
                const char* tip) {
    using namespace ImGui;
    namespace t = rail_theme;
    namespace k = rail_kit;
    const float up = c.lane - 32;
    const float w = now ? 36.f + up * .14f : 18.f + up * .2f,
                h = (now ? 20.f : 18.f) + up * .36f;
    const float mid = kCurveCamsY + c.lane * .5f;
    const ImVec2 lo(cx - w * .5f * c.s, c.o.y + (mid - h * .5f) * c.s),
        hi(cx + w * .5f * c.s, c.o.y + (mid + h * .5f) * c.s);
    SetCursorScreenPos(lo);
    BeginDisabled(disabled);
    const bool clicked = InvisibleButton(id, ImVec2(hi.x - lo.x, hi.y - lo.y));
    EndDisabled();
    const bool hov = IsItemHovered() && !disabled;
    const auto hp = k::HoverT(GetItemID(), hov, false);
    auto* dl = GetWindowDrawList();
    char text[8];
    std::snprintf(text, sizeof(text), "%d", number);
    const float tw = k::TextWidth(text, k::Role::Chip) * c.s;
    if (now) {
        dl->AddRectFilled(lo, hi, IM_COL32(255, 255, 255, 255), 4 * c.s);
        const float gx = (lo.x + hi.x) * .5f - (12 * c.s + tw + 3 * c.s) * .5f;
        curve_glyph(dl, ImVec2(gx + 6 * c.s, (lo.y + hi.y) * .5f), c.s * .78f, kGlyphVideo,
                    kCurveCardBg);
        k::PaintText(dl, k::Role::Chip, text, ImVec2(gx + 15 * c.s, lo.y + (h - 14) * .5f * c.s), 14,
                     kCurveCardBg);
    } else {
        dl->AddRectFilled(lo, hi, t::U32(t::bg_field_soft), 4 * c.s);
        dl->AddRect(ImVec2(lo.x + (.5f * c.s - .5f), lo.y + (.5f * c.s - .5f)), ImVec2(hi.x - (.5f * c.s - .5f), hi.y - (.5f * c.s - .5f)),
                    t::U32(t::Mix(t::icon_disabled, t::text_muted, hp.hover)), 4 * c.s, 0, c.s);
        k::PaintText(dl, k::Role::Chip, text,
                     ImVec2((lo.x + hi.x - tw) * .5f, lo.y + (h - 14) * .5f * c.s), 14,
                     t::U32(t::Mix(t::text_muted, t::text_primary, hp.hover)));
    }
    if (tip && IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        k::ShowTooltip(tip);
    return clicked && !disabled;
}

// The playhead across the ruler and the camera lane: 2 px white with a 10 x 8 cap on the ruler.
void curve_head(ImDrawList* dl, const CurveCard& c, float x, float bottom_y) {
    const ImU32 col = rail_theme::U32(rail_theme::playhead);
    const float top = c.o.y + kCurveRulerY * c.s;
    dl->AddRectFilled(ImVec2(x - c.s, top), ImVec2(x + c.s, bottom_y), col);
    dl->AddRectFilled(ImVec2(x - 5 * c.s, top), ImVec2(x + 5 * c.s, top + 8 * c.s), col, 2 * c.s);
}

// A double-click on the gutter's value labels (right-aligned at x 196, over the graph) fits the
// view, as a double-click on the ruler or the strip does (0.9.1's value ruler). `label_x0` is
// the widest label's left edge and y0 .. y1 the graph (screen px); never over a control.
bool curve_axis_double_click(const ImGuiWindow* window, const CurveCard& c, float label_x0,
                             float y0, float y1) {
    const ImGuiContext& g = *GImGui;
    const ImRect zone(ImVec2(label_x0 - 4 * c.s, y0), ImVec2(c.at(kCurvePlotX, 0).x, y1));
    return window && g.HoveredWindow == window && g.HoveredId == 0 && g.ActiveId == 0 &&
           label_x0 < zone.Max.x && zone.Contains(g.IO.MousePos) &&
           ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
}

// Kara #side in the Curves tab: the lane-height bar right of the plot (x right - 16 .. right,
// from the ruler to the graph's bottom), the same control and lane height as the Replay and
// Anim tabs: drag up to raise the lane (24 .. 64 px), double-click for 32. #34343A inset 2,
// radius 6; two 14 px #17171A knobs with a 1 px #A6A6A6 rim (white while hot).
void curve_side_bar(RailDesignState& d, const CurveCard& c) {
    using namespace ImGui;
    namespace t = rail_theme;
    namespace k = rail_kit;
    if (!c.side)
        return;
    const float s = c.s;
    const ImVec2 lo = c.at(c.right - kCurveSideW, kCurveRulerY), hi = c.at(c.right, c.graph_b);
    SetCursorScreenPos(lo);
    InvisibleButton("##curve-side-resizer", ImVec2(hi.x - lo.x, std::max(1.f, hi.y - lo.y)));
    const bool hov = IsItemHovered();
    const auto& io = GetIO();
    if (hov || d.bar_side_dragging)
        SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (hov && IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        d.bar_lane_h = 32.f;
        d.bar_side_dragging = false;
    } else if (hov && IsMouseClicked(ImGuiMouseButton_Left)) {
        d.bar_side_dragging = true;
        d.bar_side_grab_y = io.MousePos.y;
        d.bar_side_origin_h = d.bar_lane_h;
    }
    if (d.bar_side_dragging) {
        if (IsMouseDown(ImGuiMouseButton_Left)) {
            const float dy = (d.bar_side_grab_y - io.MousePos.y) / s;
            d.bar_lane_h = std::clamp(d.bar_side_origin_h + dy, 24.f, 64.f);
        } else {
            d.bar_side_dragging = false;
        }
    }
    auto* dl = GetWindowDrawList();
    dl->AddRectFilled(ImVec2(lo.x + 2 * s, lo.y + 2 * s), ImVec2(hi.x - 2 * s, hi.y - 2 * s),
                      IM_COL32(52, 52, 58, 255), 6 * s);
    const float kx = (lo.x + hi.x) * .5f;
    const ImU32 rim = t::U32(hov || d.bar_side_dragging ? t::text_primary : t::text_muted);
    for (float ky : {lo.y + 8 * s, hi.y - 8 * s}) {
        dl->AddCircleFilled(ImVec2(kx, ky), 7 * s, t::U32(t::bg_field_soft), 18);
        dl->AddCircle(ImVec2(kx, ky), 6.5f * s, rim, 18, s);
    }
    if (hov && !d.bar_side_dragging)
        k::ShowTooltip("Drag to resize lane height (double-click to reset to 32 px).");
}

// The preview strip (x 204 .. right, 20 tall): #0E0E0E, 1 px #29292D, radius 10, the played part,
// 1 px #D4D4D8 key ticks, the 2 px playhead, and the view window (1 px #A6A6A6, radius 9) with
// its two 18 px hands. Returns the strip's rect (screen px).
ImRect curve_strip(ImDrawList* dl, const CurveCard& c, double d0, double d1, double v0, double v1,
                   double now, const double* key_times, int key_count) {
    namespace t = rail_theme;
    // Times map inside a 20 px inset, like the graph above; the view window adds it back.
    const ImVec2 lo = c.at(kCurvePlotX, c.strip_y), hi = c.at(c.plot_r, c.strip_y + 20);
    const double span = std::max(1e-6, d1 - d0);
    const float in = 20 * c.s;
    auto x_of = [&](double time) {
        return lo.x + in + float(std::clamp((time - d0) / span, 0.0, 1.0)) * (hi.x - lo.x - 2 * in);
    };
    dl->AddRectFilled(lo, hi, t::U32(t::bg_field), 10 * c.s);
    const float px = x_of(now);
    if (px > lo.x + 1)
        dl->AddRectFilled(lo, ImVec2(px, hi.y), IM_COL32(166, 166, 166, 15), 10 * c.s,
                          ImDrawFlags_RoundCornersLeft);
    dl->AddRect(ImVec2(lo.x + (.5f * c.s - .5f), lo.y + (.5f * c.s - .5f)), ImVec2(hi.x - (.5f * c.s - .5f), hi.y - (.5f * c.s - .5f)),
                kCurveLine, 10 * c.s, 0, c.s);
    for (int i = 0; i < key_count; ++i) {
        const float kx = std::round(x_of(key_times[i]));
        dl->AddRectFilled(ImVec2(kx, lo.y + 4 * c.s), ImVec2(kx + c.s, hi.y - 4 * c.s),
                          t::U32(t::text_hover));
    }
    const float vx0 = x_of(v0) - in, vx1 = std::max(x_of(v1) + in, vx0 + 20 * c.s);
    dl->AddRect(ImVec2(vx0 + c.s, lo.y + c.s), ImVec2(vx1 - c.s, hi.y - c.s), t::U32(t::text_muted),
                9 * c.s, 0, c.s);
    for (float hx : {vx0 + 9 * c.s, vx1 - 9 * c.s}) {
        dl->AddCircleFilled(ImVec2(hx, (lo.y + hi.y) * .5f), 9 * c.s, t::U32(t::bg_field_soft), 24);
        dl->AddCircle(ImVec2(hx, (lo.y + hi.y) * .5f), 8.5f * c.s, IM_COL32(148, 148, 148, 255), 24,
                      c.s);
    }
    dl->AddRectFilled(ImVec2(px - c.s, lo.y - 2 * c.s), ImVec2(px + c.s, hi.y + 2 * c.s),
                      t::U32(t::playhead));
    return ImRect(lo, hi);
}

// The time readout: "46.39 / 54.00 s" (500 white, dim total) over 11 px "Key 4 of 5".
void curve_readout(ImDrawList* dl, const CurveCard& c, float x, double now, double total,
                   int key, int keys, const char* none = "No keys") {
    namespace t = rail_theme;
    namespace k = rail_kit;
    char a[24], b[32];
    std::snprintf(a, sizeof(a), "%.2f", now);
    std::snprintf(b, sizeof(b), " \xC2\xA0/ %.2f s", total);
    k::PaintText(dl, k::Role::BodyMedium, a, c.at(x, kCurveTop + 1), 15, t::U32(t::text_primary));
    k::PaintText(dl, k::Role::Body, b, c.at(x + k::TextWidth(a, k::Role::BodyMedium), kCurveTop + 1),
                 15, t::U32(t::text_dim));
    // Prototype #l2/#tk/#tt: "Key 4 of 5"; without keys "No speed keys" (Speed) or "No keys".
    // No key selected: "Key - of 5" ('-' as the bar's "-/5" camera count).
    char l1[24], l2[24], l3[24];
    l2[0] = l3[0] = '\0';
    if (keys <= 0) {
        std::snprintf(l1, sizeof(l1), "%s", none);
    } else {
        std::snprintf(l1, sizeof(l1), "%s", "Key");
        if (key >= 0)
            std::snprintf(l2, sizeof(l2), " \xC2\xA0%d", key + 1);
        else
            std::snprintf(l2, sizeof(l2), " \xC2\xA0-");
        std::snprintf(l3, sizeof(l3), " of %d", keys);
    }
    float lx = x;
    k::PaintText(dl, k::Role::Small, l1, c.at(lx, kCurveTop + 19), 14, t::U32(t::text_muted));
    lx += k::TextWidth(l1, k::Role::Small);
    k::PaintText(dl, k::Role::Small, l2, c.at(lx, kCurveTop + 19), 14, t::U32(t::text_muted));
    lx += k::TextWidth(l2, k::Role::Small);
    k::PaintText(dl, k::Role::Small, l3, c.at(lx, kCurveTop + 19), 14, t::U32(t::text_dim));
}

// A gutter row: plain text (#8B8B93; white when chosen or hovered), 26 tall.
bool curve_gutter_row(const char* id, const char* label, const CurveCard& c, float x, float y,
                      float w, float h, bool chosen, bool disabled, ImVec4* rect = nullptr) {
    using namespace ImGui;
    namespace t = rail_theme;
    namespace k = rail_kit;
    const ImVec2 lo = c.at(x, y), hi = c.at(x + w, y + h);
    SetCursorScreenPos(lo);
    BeginDisabled(disabled);
    const bool clicked = InvisibleButton(id, ImVec2(hi.x - lo.x, hi.y - lo.y));
    EndDisabled();
    const auto hp = k::HoverT(GetItemID(), IsItemHovered() && !disabled, false);
    const ImVec4 col = chosen ? t::text_primary
                       : disabled ? t::Mix(t::text_dim, t::bg_field, .35f)
                                  : t::Mix(t::text_dim, t::text_primary, hp.hover);
    k::PaintFit(GetWindowDrawList(), chosen ? k::Role::BodyMedium : k::Role::Body, label,
                ImVec2(lo.x + 2 * c.s, lo.y + (h - 15) * .5f * c.s), 15, t::U32(col), w - 4);
    if (rect)
        *rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
    return clicked && !disabled;
}

// "Nice" value rows for a range (the prototype: about four steps of 1, 2 or 5 x 10^n).
double curve_grid_step(double low, double high) {
    const double raw = std::max(1e-9, (high - low) / 4.2);
    const double ten = std::pow(10.0, std::floor(std::log10(raw)));
    for (double q : {1.0, 2.0, 5.0, 10.0})
        if (q * ten >= raw)
            return q * ten;
    return 10 * ten;
}
void curve_grid_label(char* out, std::size_t size, double value, double step) {
    if (std::abs(value) < step * 1e-6)
        value = 0;
    std::snprintf(out, size, step < .1 ? "%.2f" : step < 1 ? "%.1f" : "%.0f", value);
}

// The preview strip's view window: drag it to pan, drag a hand to resize it (the same time
// view the wheel zooms and a right-drag pans); a double-click asks for Fit.
void curve_strip_input(const char* id, const ImRect& r, float s, double d0, double d1, double* v0,
                       double* v1, double min_span, bool* fit) {
    using namespace ImGui;
    SetCursorScreenPos(r.Min);
    InvisibleButton(id, ImVec2(std::max(1.f, r.GetWidth()), std::max(1.f, r.GetHeight())));
    PushID(id);
    auto* st = GetStateStorage();
    const ImGuiID k_mode = GetID("##mode"), k_x = GetID("##x"), k_a = GetID("##a"),
                  k_b = GetID("##b");
    PopID();
    const auto& io = GetIO();
    const double span = std::max(1e-9, d1 - d0);
    const float in = 20 * s, width = std::max(1.f, r.GetWidth() - 2 * in);
    auto x_of = [&](double time) { return r.Min.x + in + float((time - d0) / span) * width; };
    if (IsItemHovered() && IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *fit = true;
        return;
    }
    const float x0 = x_of(*v0) - in, x1 = x_of(*v1) + in;
    auto mode_at = [&](float mx) {
        return std::abs(mx - (x0 + 9 * s)) <= 10 * s   ? 1
               : std::abs(mx - (x1 - 9 * s)) <= 10 * s ? 2
               : mx > x0 && mx < x1                   ? 3
                                                      : 0;
    };
    if (IsItemActivated()) {
        st->SetInt(k_mode, mode_at(io.MousePos.x));
        st->SetFloat(k_x, io.MousePos.x);
        st->SetFloat(k_a, float(*v0 - d0));
        st->SetFloat(k_b, float(*v1 - d0));
    }
    const int hover_mode = IsItemHovered() ? mode_at(io.MousePos.x) : 0;
    if (hover_mode == 1 || hover_mode == 2)
        SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (!IsItemActive())
        return;
    const int mode = st->GetInt(k_mode);
    const double dt = double(io.MousePos.x - st->GetFloat(k_x)) / width * span;
    const double a = d0 + st->GetFloat(k_a), b = d0 + st->GetFloat(k_b);
    if (mode == 1)
        *v0 = std::clamp(a + dt, d0, std::max(d0, b - min_span));
    else if (mode == 2)
        *v1 = std::clamp(b + dt, std::min(d1, a + min_span), d1);
    else if (mode == 3) {
        const double w = b - a;
        *v0 = std::clamp(a + dt, d0, std::max(d0, d1 - w));
        *v1 = *v0 + w;
    }
    if (mode)
        SetMouseCursor(mode == 3 ? ImGuiMouseCursor_Hand : ImGuiMouseCursor_ResizeEW);
}

// What the active graph source tells the shared rows this frame: the readout's "Key n of m",
// where its Ease bar ends (undo / redo follow it), and the transport's previous / next key
// press, which the source applies on its next frame.
struct CurveNav {
    int key = -1, keys = 0;
    float ease_end = 0;
    const char* none = "No keys";
};
CurveNav g_curve_nav;
int g_curve_nav_request = 0;

// The bottom row's Ease bar: "Ease" then [Linear | Easy ease | Step (| Custom)], after the
// Camera box and Seek here. Returns the clicked preset (0..2) or -1; the preset rects go to
// `rects` and where the bar ends to g_curve_nav.
int curve_ease_bar(const CurveCard& c, std::uint64_t mask, int current, bool custom,
                   bool disabled, ImVec4* rects, const char* const* tips) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    float x = kCurveLeft;
    if (rail_part_visible(mask, kPartCamera))
        x += 168 + 10;
    if (rail_part_visible(mask, kPartSeek))
        x += std::ceil(k::TextWidth("Seek here", k::Role::BodyMedium)) + 24 + 10;
    x += 10;
    auto* dl = ImGui::GetWindowDrawList();
    k::PaintText(dl, k::Role::Body, "Ease", c.at(x, c.bottom_y + 9.5f), 15, t::U32(t::text_muted));
    x += std::ceil(k::TextWidth("Ease", k::Role::Body)) + 10;
    const CurveSegItem items[4]{{"Linear###curve-ease-linear", "Linear", false, 0},
                                {"Easy ease###curve-ease-smooth", "Easy ease", false, 0},
                                {"Step###curve-ease-step", "Step", false, 0},
                                {"Custom###curve-ease-custom", "Custom", true, 68}};
    int hovered = -1;
    float w = 0;
    ImVec4 all[4]{};
    const int picked = curve_seg("##curve-ease", c, x, c.bottom_y, items, custom ? 4 : 3,
                                 custom ? 3 : current, disabled, all, &hovered, &w);
    for (int i = 0; i < 3; ++i)
        rects[i] = all[i];
    if (hovered >= 0 && hovered < 3 && tips && tips[hovered])
        k::ShowTooltip(tips[hovered]);
    else if (hovered == 3)
        k::ShowTooltip("You shaped this one with the gold handles");
    g_curve_nav.ease_end = x + w;
    return picked >= 0 && picked < 3 ? picked : -1;
}
} // namespace

void OverlayPanel::clear_curve_preview() noexcept {
    if (!curve_preview_token_)
        return;
    editor_enqueue(EditorAction::ClearCameraCurvePreview, curve_preview_index_,
                   &curve_preview_anchor_);
    visualization_end_native_preview(curve_preview_token_);
    curve_preview_token_ = 0;
}
void OverlayPanel::start_curve_preview(const VisualizationPath& graph, unsigned index,
                                       unsigned channel) {
    clear_curve_preview();
    curve_preview_token_ = visualization_begin_native_preview(graph, index, channel);
    curve_preview_index_ = index;
    curve_preview_anchor_ = {double(graph.project_revision()),
                             0,
                             0,
                             graph.graph_keys()[index].time,
                             double(std::uint32_t(graph.session_id())),
                             double(std::uint32_t(graph.session_id() >> 32)),
                             double(curve_preview_token_)};
    curve_preview_sent_at_ = -1e30;
}

bool OverlayPanel::draw_timeline_modes() {
    using namespace ImGui;
    const float s = panel_scale;
    if (rail_drawing_) {
        rail_kit::BeginRegion(GetWindowPos(), std::max(1120.0f, ImGui::GetWindowWidth() / s));
        return draw_dock_modes();
    }
    const int current = curve_view_ ? 2 : lite_campath_timeline_ ? 1 : 0;
    bool changed = false;
    const char* labels[]{"Replay###lite-timeline-mode", "Campaths###lite-campath-mode",
                         "Curves###lite-curves-mode"};
    if (GetWindowSize().x < (curve_view_ ? 790.f : 650.f) * s) {
        // A narrow custom timeline keeps its one-row transport. The same three
        // modes remain one click away rather than pushing the player selector
        // outside the window.
        const char* names[]{"Replay", "Campaths", "Curves"};
        SetNextItemWidth(94 * s);
        if (BeginCombo("##timeline-view", names[current], ImGuiComboFlags_HeightSmall)) {
            for (int i = stage_ui_ ? 1 : 0; i < 3; ++i)
                if (Selectable(names[i], i == current) && i != current) {
                    curve_view_ = i == 2;
                    if (i != 2)
                        lite_campath_timeline_ = i == 1;
                    lite_replay_dragging_ = false;
                    curve_resize_pending_ |= (current == 2) != (i == 2);
                    cancel_position_graph();
                    changed = true;
                    save_layout();
                }
            EndCombo();
        }
        return changed;
    }
    for (int i = stage_ui_ ? 1 : 0; i < 3; ++i) {
        if (i > (stage_ui_ ? 1 : 0))
            SameLine(0, 3 * s);
        if (i == current)
            PushStyleColor(ImGuiCol_Button, curve_color(ui::SELECTED));
        if (Button(labels[i], ImVec2((i == 1 ? 78.f : 64.f) * s, 0)) && current != i) {
            curve_view_ = i == 2;
            if (i != 2)
                lite_campath_timeline_ = i == 1;
            lite_replay_dragging_ = false;
            curve_resize_pending_ |= (current == 2) != (i == 2);
            cancel_position_graph();
            changed = true;
            save_layout();
        }
        if (i == current)
            PopStyleColor();
    }
    return changed;
}

void OverlayPanel::draw_curve_workspace(const EditorSnapshot& state, const EditorCameraList& list) {
    using namespace ImGui;
    const auto curve_color = [&](unsigned rgb, float alpha = 1.f) {
        return panel_color(rgb, alpha);
    };
    const float s = panel_scale;
    auto& io = GetIO();
    g_curve_card_top = rail_drawing_ && curve_fullscreen_ ? 44.f : 0.f;
    // The bar's lane height and side bar: the camera lane, the graph's top, the chips and the
    // key diamonds follow them (prototype #side, shown in Replay, Curves and Anim).
    g_curve_lane = rail_design_ ? std::clamp(rail_design_->bar_lane_h, 24.f, 64.f) : 32.f;
    g_curve_side =
        !rail_design_ || rail_part_visible(rail_design_->bar_hidden_mask, kPartSide);
    curve_ease_key_live_ = false;
    for (auto& rect : curve_ease_rects_)
        rect = ImVec4();
    curve_source_rect_ = curve_normalize_rect_ = curve_anim_plot_rect_ = ImVec4();
    if (curve_group_next_ >= 0) {
        curve_group_ = curve_group_next_;
        curve_group_next_ = -1;
    }
    if (rail_drawing_) {
        // Sources: the camera always; Move / Face for the Scene-selected
        // object's move keys / character's pose keys.
        const auto anim_timeline = editor_scene_anim_snapshot();
        const auto anim_scene = editor_scene_sandbox_snapshot();
        const unsigned chosen = sandbox_selection();
        const scene_sandbox::Item* item =
            anim_scene && chosen < std::min<unsigned>(anim_scene->count,
                                                      unsigned(scene_sandbox::kMaxItems))
                ? &anim_scene->items[chosen]
                : nullptr;
        curve_sources_mask_ = 1;
        if (item && anim_timeline) {
            if (anim_timeline->has_moves(item->uid))
                curve_sources_mask_ |= 2;
            if (item->rig() && anim_timeline->has_poses(item->uid))
                curve_sources_mask_ |= 4;
        }
        const std::uint32_t item_uid = item ? item->uid : 0;
        if (curve_target_source_ != 0) {
            if (GetTime() > curve_target_until_) {
                curve_target_source_ = 0;
                curve_target_uid_ = 0;
            } else if (item_uid == curve_target_uid_ &&
                       (curve_sources_mask_ & (1u << curve_target_source_))) {
                curve_source_ = curve_target_source_;
                curve_target_source_ = 0;
                curve_target_uid_ = 0;
                curve_anim_drag_ = {};
                curve_bezier_drag_ = {};
            }
        }
        if (item_uid != curve_anim_uid_) {
            curve_anim_uid_ = item_uid;
            curve_anim_key_ = -1;
            curve_anim_key_at_ = -1;
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
        }
        if (!(curve_sources_mask_ & (1u << curve_source_))) {
            curve_source_ = 0;
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
        }
        if (curve_source_ != 0) {
            cancel_position_graph();
            curve_camera_pending_ = {};
            curve_last_graph_.reset();
            draw_curve_anim_workspace(state, list);
            return;
        }
        if (curve_group_ == 3) {
            // Speed: the shot's speed curve, not a camera channel.
            cancel_position_graph();
            curve_camera_pending_ = {};
            curve_compare_ = false;
            draw_curve_speed_workspace(state, list);
            return;
        }
        speed_drag_ = {};
        // The rail's Camera graph is the same single After Effects-style
        // canvas as Move and Face: no stacked lanes or original overlay.
        curve_compare_ = false;
        curve_show_before_ = false;
        curve_before_.reset();
    } else {
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
        // The desktop-style header has no Speed group.
        if (curve_group_ > 2)
            curve_group_ = 0;
    }
    const auto graph = visualization_snapshot();
    const std::shared_ptr<const VisualizationPath>& published_graph = graph;
    const bool matching =
        graph && graph->enabled() && graph->session_id() &&
        graph->project_revision() == list.revision && graph->camera_count() == list.total &&
        graph->graph_keys().size() == list.total && list.total == state.camera_count &&
        graph->selected_camera() == state.selected_camera;
    const bool selected = matching && state.selected_camera < graph->graph_keys().size();
    const bool free_key = selected && !graph->graph_keys()[state.selected_camera].source;
    const bool locked = editor_recording_locks_cameras(editor_recording_status().state);
    const bool can_select = matching && state.enabled && state.focused && state.ready &&
                            state.paused && !state.busy && !state.playing &&
                            !state.attach_preview && !state.bone_picker && !state.object_picker &&
                            state.owner == EditorOwner::Panel && !locked;
    const bool editable = can_select && free_key;
    // The rail keeps the last matching graph on screen (read-only) while a
    // published edit catches up with the camera list, instead of blanking
    // the plot behind an "Updating" placeholder.
    curve_showing_last_ = false;
    std::shared_ptr<const VisualizationPath> shown_graph = matching ? graph : nullptr;
    if (matching) {
        curve_last_graph_ = graph;
        curve_last_graph_at_ = GetTime();
    } else if (rail_drawing_ && graph && graph->enabled() && curve_last_graph_ &&
               state.camera_count && curve_last_graph_->session_id() == graph->session_id() &&
               GetTime() - curve_last_graph_at_ < 2.0) {
        shown_graph = curve_last_graph_;
        curve_showing_last_ = true;
    }
    const bool showing = shown_graph != nullptr;
    const bool shown_selected =
        showing && state.selected_camera < shown_graph->graph_keys().size();
    const bool shown_free =
        shown_selected && !shown_graph->graph_keys()[state.selected_camera].source;
    // A released camera value or tangent edit stays on screen (its live
    // preview kept) until a matching graph publishes a new revision, or a
    // short timeout passes: the key never steps back while the edit travels.
    auto& camera_pending = curve_camera_pending_;
    if (camera_pending.active &&
        ((matching && graph->project_revision() != camera_pending.revision) || !graph ||
         graph->session_id() != camera_pending.session || GetTime() > camera_pending.until)) {
        camera_pending = {};
        if (!curve_editing())
            clear_curve_preview();
    }
    // A released camera ease stays drawn until the list revision moves.
    auto& ease_hold = curve_camera_ease_hold_;
    if (ease_hold.active &&
        ((matching && graph->project_revision() != ease_hold.revision) || !graph ||
         graph->session_id() != ease_hold.session || GetTime() > ease_hold.until))
        ease_hold = {};
    auto& ease_drag = curve_camera_ease_drag_;
    if (ease_drag.active && (!rail_drawing_ || !shown_selected || !editable))
        ease_drag = {};
    // The segment a key's ease word applies to, as drawn (a held release wins).
    auto ease_word = [&](const VisualizationPath& path, std::size_t segment) -> std::uint32_t {
        if (ease_hold.active && ease_hold.segment == int(segment))
            return ease_hold.word;
        return segment < path.graph_keys().size() ? path.graph_keys()[segment].ease : 0u;
    };
    auto send_ease = [&](unsigned segment, std::uint32_t word) {
        if (!editable || !graph || segment + 1 >= graph->graph_keys().size() ||
            ease_word(*graph, segment) == word || !request_ease(*graph, segment, word))
            return false;
        ease_hold = {};
        ease_hold.active = true;
        ease_hold.segment = int(segment);
        ease_hold.word = word;
        ease_hold.revision = list.revision;
        ease_hold.session = graph->session_id();
        ease_hold.until = GetTime() + .5;
        return true;
    };
    // Only the Kara rail holds (the classic panel keeps its own pending flag).
    CurveCameraPending classic_scratch;
    auto hold_camera = [&](int kind, unsigned index, unsigned axis) {
        if (!rail_drawing_) {
            classic_scratch = {};
            return &classic_scratch;
        }
        camera_pending = {};
        camera_pending.active = true;
        camera_pending.kind = kind;
        camera_pending.index = index;
        camera_pending.axis = axis;
        camera_pending.revision = list.revision;
        camera_pending.session = graph ? graph->session_id() : 0;
        camera_pending.until = GetTime() + .5;
        return &camera_pending;
    };
    // Cancel before DragScalar can blur/commit a typed value. The same right
    // click must not turn into a horizontal pan after the edit is cleared.
    const bool right_cancelled =
        (curve_editing() || curve_camera_ease_drag_.active || curve_scrubbing_) &&
        IsMouseClicked(ImGuiMouseButton_Right);
    if (right_cancelled) {
        curve_camera_ease_drag_ = {};
        if (curve_scrubbing_) {
            lite_shot_time_ = curve_scrub_origin_;
            curve_scrubbing_ = false;
            scene_sandbox_runtime::clear_anim_scrub();
        }
        if (curve_editing()) {
            position_graph_draft_ = position_graph_original_;
            cancel_position_graph();
        }
        ClearActiveID();
    }
    auto refit = [&] {
        curve_fit_pending_ = true;
        for (auto& scale : curve_scales_)
            scale.fitted = false;
    };
    if (curve_value_pending_ && graph) {
        if (curve_value_pending_session_ != graph->session_id() ||
            GetTime() > curve_value_pending_until_) {
            curve_value_pending_ = curve_frame_after_value_ = false;
        } else if (matching && graph->project_revision() != curve_value_pending_revision_) {
            if (curve_frame_after_value_)
                refit();
            curve_value_pending_ = curve_frame_after_value_ = false;
        }
    }
    if (graph && (!graph->session_id() || curve_session_ != graph->session_id())) {
        cancel_position_graph();
        curve_before_.reset();
        curve_show_before_ = false;
        curve_session_ = graph->session_id();
        curve_fit_pending_ = true;
        curve_angle_seeded_ = false;
        curve_duration_seen_ = -1;
        for (auto& scale : curve_scales_)
            scale.fitted = false;
    }
    if ((tangent_dragging_ || tangent_value_editing_) &&
        (!editable || !graph->smooth_position() || tangent_session_ != graph->session_id() ||
         tangent_revision_ != list.revision || tangent_index_ != state.selected_camera ||
         tangent_time_ != graph->graph_keys()[state.selected_camera].time ||
         IsKeyPressed(ImGuiKey_Escape))) {
        cancel_position_graph();
        ClearActiveID();
    }
    auto commit_tangent = [&] {
        if ((!tangent_dragging_ && !tangent_value_editing_) || !editable ||
            !graph->smooth_position() || tangent_session_ != graph->session_id() ||
            tangent_revision_ != list.revision || tangent_index_ != state.selected_camera ||
            tangent_time_ != graph->graph_keys()[state.selected_camera].time ||
            (tangent_draft_[0] == tangent_original_[0] &&
             tangent_draft_[1] == tangent_original_[1]))
            return false;
        if (!request_tangent(*graph, tangent_index_, tangent_axis_, tangent_mode_,
                             tangent_draft_[0], tangent_draft_[1]))
            return false;
        auto* held = hold_camera(2, tangent_index_, tangent_axis_);
        held->mode = tangent_mode_;
        held->incoming = tangent_draft_[0];
        held->outgoing = tangent_draft_[1];
        return true;
    };
    // The rail keeps a committed edit's live preview until it publishes.
    auto release_preview = [&](bool held) {
        if (!(rail_drawing_ && held))
            clear_curve_preview();
    };
    auto start_tangent = [&](unsigned axis, unsigned side, bool dragging) {
        const auto& key = graph->graph_keys()[state.selected_camera];
        const auto& slope = key.tangents[axis];
        tangent_dragging_ = dragging;
        tangent_value_editing_ = !dragging;
        tangent_side_ = side;
        tangent_axis_ = axis;
        tangent_mode_ = slope.mode == 2 ? 2 : 3;
        tangent_revision_ = list.revision;
        tangent_index_ = state.selected_camera;
        tangent_session_ = graph->session_id();
        tangent_time_ = key.time;
        tangent_original_[0] = tangent_draft_[0] = slope.incoming;
        tangent_original_[1] = tangent_draft_[1] = slope.outgoing;
        tangent_mouse_y_ = io.MousePos.y;
        start_curve_preview(*graph, state.selected_camera, axis);
    };
    const bool editing = position_graph_dragging_ || position_value_editing_;
    if (editing &&
        (!editable || curve_edit_session_ != graph->session_id() ||
         position_graph_revision_ != list.revision ||
         position_graph_index_ != state.selected_camera ||
         position_graph_time_ != graph->graph_keys()[state.selected_camera].time ||
         std::abs(graph->graph_keys()[state.selected_camera].authored_pose[position_graph_axis_]) >
             1e8 ||
         IsKeyPressed(ImGuiKey_Escape))) {
        cancel_position_graph();
        ClearActiveID();
    }
    auto commit_numeric = [&] {
        // Match ordinary field deactivation, including its original guards.
        // Fit all can be activated before this frame's numeric item is drawn.
        if (!position_value_editing_ || position_graph_escape_ || !editable ||
            curve_edit_session_ != graph->session_id() ||
            position_graph_revision_ != list.revision ||
            position_graph_index_ != state.selected_camera ||
            position_graph_time_ != graph->graph_keys()[state.selected_camera].time ||
            position_graph_draft_ == position_graph_original_)
            return false;
        if (!request_curve(EditorAction::SetCameraCurveValue, *graph, position_graph_index_,
                           position_graph_axis_, position_graph_draft_))
            return false;
        curve_value_pending_ = true;
        curve_value_pending_revision_ = list.revision;
        curve_value_pending_session_ = graph->session_id();
        curve_value_pending_until_ = GetTime() + 2.;
        auto* held = hold_camera(1, position_graph_index_, unsigned(position_graph_axis_));
        held->value = position_graph_draft_;
        held->original = position_graph_original_;
        return true;
    };
    auto frame_all = [&] {
        commit_numeric();
        commit_tangent();
        cancel_position_graph();
        ClearActiveID();
        refit();
        // The mouse blur can have queued the edit on the preceding frame.
        // Fit once more when that published revision arrives, not old samples.
        curve_frame_after_value_ = curve_value_pending_;
    };
    if (matching && !curve_editing()) {
        const bool mode_changed =
            curve_angle_seeded_ && curve_angles_unwrapped_ != graph->unwrapped_rotation();
        for (unsigned i = 0; i < 2; ++i) {
            const double seed = graph->graph_keys().front().pose[4 + i];
            if (mode_changed || (curve_angle_seeded_ && !graph->unwrapped_rotation() &&
                                 std::round((seed - curve_angle_seed_[i]) / 360.) != 0))
                curve_scales_[4 + i].fitted = false;
            curve_angle_seed_[i] = seed;
        }
        curve_angles_unwrapped_ = graph->unwrapped_rotation();
        curve_angle_seeded_ = true;
    }
    draw_timeline_modes();
    curve_frame_all_rect_ = ImVec4();
    curve_graphs_rect_ = ImVec4();
    for (auto& rect : curve_axis_rects_)
        rect = ImVec4();
    for (auto& compact : curve_lane_compact_axes_)
        compact = false;
    const float item_gap = GetStyle().ItemSpacing.x;
    const float pad_x = GetStyle().FramePadding.x;
    char speed[20];
    std::snprintf(speed, sizeof(speed), "%gx", state.playback_speed);
    float speed_text_width = CalcTextSize(speed).x;
    for (const char* label : {"0.05x", "0.25x", "0.5x", "1x", "2x", "4x"})
        speed_text_width = std::max(speed_text_width, CalcTextSize(label).x);
    const float speed_width = std::ceil(speed_text_width + GetFrameHeight() + 2 * pad_x);
    char transport_time[64]{};
    std::snprintf(transport_time, sizeof(transport_time), "%.2f / %.2f s", lite_shot_time_,
                  state.duration);
    const float left_transport = 196 * s + CalcTextSize(transport_time).x + CalcTextSize("Undo").x +
                                 CalcTextSize("More").x + 4 * pad_x + 4 * item_gap;
    const float right_transport = speed_width + GetFrameHeight() + GetStyle().ItemInnerSpacing.x +
                                  CalcTextSize("Pause after capture").x + 74 * s + 2 * item_gap;
    const float speed_label = CalcTextSize("Speed").x + item_gap;
    const float available_transport = GetWindowContentRegionMax().x - GetWindowContentRegionMin().x;
    const bool show_speed_label =
        left_transport + right_transport + speed_label + item_gap <= available_transport;
    const bool narrow =
        left_transport + right_transport + (show_speed_label ? speed_label : 0) + item_gap >
        available_transport;
    const bool compact_header = GetWindowSize().x < 790 * s;
    auto join_header = [&](float width, float gap) {
        const float previous_right = GetCurrentWindow()->DC.CursorPosPrevLine.x - GetWindowPos().x;
        if (previous_right + gap + width <= GetWindowContentRegionMax().x)
            SameLine(0, gap);
    };
    auto axis_button = [&](unsigned axis) {
        const bool active = curve_axes_[axis < 3 ? 0 : axis < 6 ? 1 : 2] == int(axis);
        if (rail_drawing_) {
            namespace k = rail_kit;
            char label[64];
            std::snprintf(label, sizeof(label), "%s###curve-axis-%u", channels[axis], axis);
            k::BeginRegion(GetCursorScreenPos(), axis < 3 ? 34 : axis < 6 ? 60 : 94);
            if (k::Tab(label, active, axis < 3 ? 34 : axis < 6 ? 60 : 94) && !active) {
                cancel_position_graph();
                ClearActiveID();
                curve_axes_[axis < 3 ? 0 : axis < 6 ? 1 : 2] = int(axis);
            }
            const auto low = GetItemRectMin(), high = GetItemRectMax();
            curve_axis_rects_[axis] = ImVec4(low.x, low.y, high.x, high.y);
            return;
        }
        PushStyleColor(ImGuiCol_Button, active ? curve_color(ui::SELECTED) : ImVec4(0, 0, 0, 0));
        PushStyleColor(ImGuiCol_Border,
                       active ? curve_color(ui::SELECTED_EDGE) : ImVec4(0, 0, 0, 0));
        PushStyleColor(ImGuiCol_Text, curve_color(active ? ui::SELECTED_INK : ui::TEXT));
        PushStyleVar(ImGuiStyleVar_FrameBorderSize, active ? s : 0.f);
        char label[64];
        std::snprintf(label, sizeof(label), "%s###curve-axis-%u", channels[axis], axis);
        if (Button(label) && !active) {
            cancel_position_graph();
            ClearActiveID();
            curve_axes_[axis < 3 ? 0 : axis < 6 ? 1 : 2] = int(axis);
            save_layout();
        }
        const auto low = GetItemRectMin(), high = GetItemRectMax();
        curve_axis_rects_[axis] = ImVec4(low.x, low.y, high.x, high.y);
        PopStyleVar();
        PopStyleColor(3);
    };
    char camera_context[96]{};
    if (rail_drawing_ && shown_selected) {
        // The active camera's name, the key and its time ("Cam A | Key 2 of 4 | 1.85 s").
        const auto cuts = editor_camera_cuts_snapshot();
        std::snprintf(camera_context, sizeof(camera_context), "%s | Key %u of %zu | %.2f s",
                      cuts ? cuts->name(cuts->active) : "Cam A", state.selected_camera + 1,
                      shown_graph->graph_keys().size(),
                      shown_graph->graph_keys()[state.selected_camera].time);
    } else if (selected)
        std::snprintf(camera_context, sizeof(camera_context), "Camera %02u | %.2f s",
                      state.selected_camera + 1, graph->graph_keys()[state.selected_camera].time);
    else
        std::snprintf(camera_context, sizeof(camera_context), "Shot seconds");
    bool footer_camera_context = false;
    curve_group_controls_visible_ = !curve_compare_;
    curve_fit_rect_ = ImVec4();
    if (rail_drawing_) {
        namespace k = rail_kit;
        namespace t = rail_theme;
        auto* dl = GetWindowDrawList();
        const CurveCard card = curve_card(s);
        const std::uint64_t cmask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
        k::BeginRegion(card.o, card.w);
        // The transport's previous / next key (pressed last frame): select that camera and move
        // the curves playhead to it, as a click on its key does.
        if (const int nav = std::exchange(g_curve_nav_request, 0);
            nav && can_select && !curve_editing()) {
            const auto& keys = graph->graph_keys();
            int target = -1;
            if (nav > 0) {
                for (unsigned i = 0; i < keys.size() && target < 0; ++i)
                    if (keys[i].time > double(lite_shot_time_) + .01)
                        target = int(i);
            } else {
                for (unsigned i = unsigned(keys.size()); i-- > 0 && target < 0;)
                    if (keys[i].time < double(lite_shot_time_) - .01)
                        target = int(i);
            }
            if (target >= 0) {
                if (unsigned(target) != state.selected_camera)
                    request_curve(EditorAction::SelectCurveCamera, *graph, unsigned(target));
                lite_shot_time_ = float(keys[std::size_t(target)].time);
            }
        }
        {
            const auto cuts = editor_camera_cuts_snapshot();
            curve_gutter_frame(dl, card, cuts ? cuts->name(cuts->active) : "Cam A");
        }
        draw_curve_source_header(state);
        // The gutter: Position | Rotation | Framing | Speed, then the group's channels.
        for (int i = 0; i < 4; ++i) {
            ImVec4 rect;
            if (curve_gutter_row(groups[i], groups[i], card, kCurveLeft,
                                 card.graph_y + 8 + float(i) * 26, 66, 26, curve_group_ == i, false,
                                 &rect) &&
                curve_group_ != i) {
                cancel_position_graph();
                ClearActiveID();
                // Speed takes over next frame: this frame's camera rows still index the
                // channel groups.
                if (i == 3)
                    curve_group_next_ = 3;
                else
                    curve_group_ = i;
            }
            curve_group_rects_[i] = rect;
        }
        const bool show_cfit = rail_part_visible(cmask, kPartCurveFit);
        if (show_cfit) {
            if (curve_box("Fit###Fit", "Fit", card, card.right - 28 - 10 - 28 - 6 - 42, kCurveTop,
                          42, !showing, false, &curve_fit_rect_,
                          "Show every key and the whole curve"))
                frame_all();
            curve_frame_all_rect_ = curve_fit_rect_;
        } else {
            curve_frame_all_rect_ = curve_fit_rect_ = ImVec4();
        }
        // Ease bar (After Effects style) on every camera group (Position, Rotation, Framing):
        // the selected key's outgoing segment (the last key's incoming one) eases with the 2D
        // cubic Bezier of Linear (1/3, 1/3, 2/3, 2/3), Easy Ease (1/3, 0, 2/3, 1) or Step for
        // all of its channels. A key without one keeps the shot's interpolation.
        if (rail_part_visible(cmask, kPartCurveEase)) {
            int target = -1;
            if (shown_selected && shown_graph->graph_keys().size() > 1)
                target = state.selected_camera + 1 < shown_graph->graph_keys().size()
                             ? int(state.selected_camera)
                             : int(state.selected_camera) - 1;
            const bool ease_ok = editable && target >= 0 && !curve_editing() &&
                                 !right_cancelled && !ease_drag.active;
            const bool dragging_target = ease_drag.active && ease_drag.segment == target;
            const std::uint32_t target_word =
                dragging_target
                    ? camera_ease_word(ease_drag.handles[0], ease_drag.handles[1],
                                       ease_drag.handles[2], ease_drag.handles[3])
                    : (target >= 0 ? ease_word(*shown_graph, std::size_t(target)) : 0u);
            const int current = target >= 0 ? ease_choice(target_word) : -1;
            auto apply_ease = [&](unsigned preset) {
                if (ease_ok)
                    send_ease(unsigned(target), kCameraEasePreset | preset);
            };
            static const char* const kTips[3]{
                "Linear: an even move from this key to the next, on every axis",
                "Easy ease \xC2\xB7 F9: slow out of this key and into the next",
                "Step: hold this key until the next one, then cut"};
            const bool custom = current < 0 && target >= 0 && (target_word || dragging_target);
            const int picked =
                curve_ease_bar(card, cmask, current, custom, !ease_ok, curve_ease_rects_, kTips);
            if (picked >= 0 && picked != current)
                apply_ease(unsigned(picked));
            const bool dock_hot =
                IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
                IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
            curve_ease_key_live_ = dock_hot && !io.WantTextInput && ease_ok;
            if (curve_ease_key_live_ && IsKeyPressed(ImGuiKey_F9, false) && !io.KeyAlt) {
                if (!io.KeyCtrl && !io.KeyShift && current != 1)
                    apply_ease(1);
                else if (!io.KeyCtrl && io.KeyShift && current != 0)
                    apply_ease(0);
                else if (io.KeyCtrl && io.KeyShift && current != 2)
                    apply_ease(2);
            }
        }
        g_curve_nav.key = shown_selected ? int(state.selected_camera) : -1;
        g_curve_nav.keys = showing ? int(shown_graph->graph_keys().size()) : 0;
        g_curve_nav.none = "No keys";
    } else {
        curve_group_controls_visible_ = !curve_compare_;
        if (!curve_compare_ && compact_header) {
            SameLine();
            SetNextItemWidth(100 * s);
            if (BeginCombo("##curve-group-picker", groups[curve_group_],
                           ImGuiComboFlags_HeightSmall)) {
                for (int i = 0; i < 3; ++i)
                    if (Selectable(groups[i], curve_group_ == i) && curve_group_ != i) {
                        cancel_position_graph();
                        ClearActiveID();
                        curve_group_ = i;
                        save_layout();
                    }
                EndCombo();
            }
        } else if (!curve_compare_) {
            SameLine(0, 14 * s);
            for (int i = 0; i < 3; ++i) {
                if (i)
                    SameLine(0, 3 * s);
                char label[64];
                std::snprintf(label, sizeof(label), "%s###curve-group-%d", groups[i], i);
                const bool active = i == curve_group_;
                if (active)
                    PushStyleColor(ImGuiCol_Button, curve_color(ui::SELECTED));
                if (Button(label, ImVec2(76 * s, 0)) && curve_group_ != i) {
                    cancel_position_graph();
                    ClearActiveID();
                    curve_group_ = i;
                    save_layout();
                }
                if (active)
                    PopStyleColor();
            }
        }
        join_header(CalcTextSize("Stack graphs").x + GetFrameHeight() +
                        GetStyle().ItemInnerSpacing.x,
                    compact_header ? 6 * s : 14 * s);
        if (Checkbox("Stack graphs###Compare", &curve_compare_)) {
            cancel_position_graph();
            ClearActiveID();
            curve_resize_pending_ = true;
            save_layout();
        }
        if (IsItemHovered())
            rail_kit::ShowTooltip("Show selected Position, Rotation and Framing graphs in aligned lanes.");
        if (curve_compare_) {
            const auto timeline_seed = GetCurrentWindow()->ID;
            join_header(CalcTextSize("Graphs").x + 2 * GetStyle().FramePadding.x, 8 * s);
            if (Button("Graphs"))
                OpenPopup("##curve-graphs");
            const auto low = GetItemRectMin(), high = GetItemRectMax();
            curve_graphs_rect_ = ImVec4(low.x, low.y, high.x, high.y);
            if (BeginPopup("##curve-graphs")) {
                TextDisabled("Visible graphs");
                Separator();
                PushOverrideID(timeline_seed);
                for (unsigned i = 0; i < 3; ++i) {
                    char label[64];
                    std::snprintf(label, sizeof(label), "%s###curve-lane-%u", groups[i], i);
                    bool active = (curve_lanes_ & (1u << i)) != 0;
                    BeginDisabled(active && (curve_lanes_ & (curve_lanes_ - 1)) == 0);
                    if (Checkbox(label, &active)) {
                        const unsigned proposed =
                            active ? curve_lanes_ | (1u << i) : curve_lanes_ & ~(1u << i);
                        if (proposed) {
                            curve_lanes_ = proposed;
                            curve_resize_pending_ = true;
                            cancel_position_graph();
                            ClearActiveID();
                            save_layout();
                        }
                    }
                    EndDisabled();
                }
                PopID();
                EndPopup();
            }
        }
        join_header(CalcTextSize("Show original").x + GetFrameHeight() +
                        GetStyle().ItemInnerSpacing.x,
                    8 * s);
        BeginDisabled(!matching);
        if (Checkbox("Show original###Show Before", &curve_show_before_) && curve_show_before_ &&
            !curve_before_)
            curve_before_ = graph;
        if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            rail_kit::ShowTooltip(
                "Show a read-only original snapshot. It stays fixed across edits and Undo until Update original.\nShortest-path yaw and roll share the current continuous angle branch; authored values stay unchanged.");
        EndDisabled();
        const float view_tools_width = CalcTextSize("Fit all").x +
                                       CalcTextSize("Update original").x +
                                       4 * GetStyle().FramePadding.x + GetStyle().ItemSpacing.x;
        const float header_right = GetCurrentWindow()->DC.CursorPosPrevLine.x - GetWindowPos().x;
        const bool inline_view_tools = curve_compare_ && !compact_header && !layout_custom_ &&
                                       !editor_custom_ && io.DisplaySize.y >= 650 * s &&
                                       header_right + GetStyle().ItemSpacing.x + view_tools_width <=
                                           GetWindowContentRegionMax().x;
        if (inline_view_tools) {
            SameLine();
            if (Button("Fit all###Fit"))
                frame_all();
            const auto low = GetItemRectMin(), high = GetItemRectMax();
            curve_frame_all_rect_ = ImVec4(low.x, low.y, high.x, high.y);
            if (IsItemHovered())
                rail_kit::ShowTooltip("Show every camera and the full curves; resets zoom and pan.");
            SameLine();
            BeginDisabled(!matching || !curve_before_);
            if (Button("Update original###Replace Before")) {
                curve_before_ = graph;
                curve_show_before_ = true;
            }
            EndDisabled();
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                rail_kit::ShowTooltip("Use the current published curves as the read-only original snapshot.");
            const float right = GetCurrentWindow()->DC.CursorPosPrevLine.x - GetWindowPos().x;
            if (right + GetStyle().ItemSpacing.x + CalcTextSize(camera_context).x <=
                GetWindowContentRegionMax().x) {
                SameLine();
                AlignTextToFramePadding();
                TextDisabled("%s", camera_context);
            } else
                footer_camera_context = true;
        }
        if (compact_header) {
            join_header(CalcTextSize("View").x + 2 * GetStyle().FramePadding.x, 6 * s);
            if (Button("View"))
                OpenPopup("##curve-view-options");
            if (BeginPopup("##curve-view-options")) {
                if (Button("Fit all###Fit")) {
                    frame_all();
                    CloseCurrentPopup();
                }
                const auto fit_min = GetItemRectMin(), fit_max = GetItemRectMax();
                curve_frame_all_rect_ = ImVec4(fit_min.x, fit_min.y, fit_max.x, fit_max.y);
                if (IsItemHovered())
                    rail_kit::ShowTooltip("Show every camera and the full curves; resets zoom and pan.");
                BeginDisabled(!matching || !curve_before_);
                if (Button("Update original###Replace Before")) {
                    curve_before_ = graph;
                    curve_show_before_ = true;
                    CloseCurrentPopup();
                }
                EndDisabled();
                EndPopup();
            }
        }
        Separator();

        if (!curve_compare_) {
            const int first = curve_group_ == 0 ? 0 : curve_group_ == 1 ? 3 : 6;
            const int last = curve_group_ == 2 ? 6 : first + 2;
            for (int axis = first; axis <= last; ++axis) {
                if (axis != first)
                    SameLine(0, 3 * s);
                axis_button(unsigned(axis));
            }
            SameLine();
        }
        if (!inline_view_tools)
            TextDisabled("%s", camera_context);
        if (!compact_header && !inline_view_tools) {
            SameLine();
            if (Button("Fit all###Fit"))
                frame_all();
            const auto fit_min = GetItemRectMin(), fit_max = GetItemRectMax();
            curve_frame_all_rect_ = ImVec4(fit_min.x, fit_min.y, fit_max.x, fit_max.y);
            if (IsItemHovered())
                rail_kit::ShowTooltip("Show every camera and the full curves; resets zoom and pan.");
            SameLine();
            BeginDisabled(!matching || !curve_before_);
            if (Button("Update original###Replace Before")) {
                curve_before_ = graph;
                curve_show_before_ = true;
            }
            EndDisabled();
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                rail_kit::ShowTooltip("Use the current published curves as the read-only original snapshot.");
        }
    }

    curve_value_rect_ = ImVec4();
    // The rail gutter's channel rows: each name in its curve colour and the selected key's
    // value, right-aligned in one column; the active channel's value is the editable cell.
    ImRect rail_value_cell;
    if (rail_drawing_ && !curve_compare_) {
        namespace k = rail_kit;
        namespace t = rail_theme;
        const CurveCard card = curve_card(s);
        auto* dl = GetWindowDrawList();
        const int first = curve_group_ == 0 ? 0 : curve_group_ == 1 ? 3 : 6;
        const int last = curve_group_ == 2 ? 6 : first + 2;
        char values[7][32]{};
        float name_w[7]{}, value_w[7]{}, column = 58;
        for (int axis = first; axis <= last; ++axis) {
            const char* name = axis == 6 ? "Aspect" : channels[axis];
            name_w[axis] = std::max(18.f, std::ceil(k::TextWidth(name, k::Role::BodyMedium)));
            if (shown_selected) {
                const double v =
                    shown_graph->graph_keys()[state.selected_camera].authored_pose[axis];
                std::snprintf(values[axis], sizeof(values[axis]),
                              axis == 6 ? "%.2f" : std::abs(v) >= 100 ? "%.0f" : "%.1f", v);
                value_w[axis] = std::ceil(k::TextWidth(values[axis], k::Role::Body));
            }
            column = std::max(column, name_w[axis] + 8 + value_w[axis]);
        }
        const float column_right = 86 + std::min(column, 96.f);
        for (int axis = first; axis <= last; ++axis) {
            const char* name = axis == 6 ? "Aspect" : channels[axis];
            const float ry = card.graph_y + 8 + float(axis - first) * 26;
            const bool active = curve_axes_[curve_group_] == axis;
            auto pick = [&] {
                if (active)
                    return;
                cancel_position_graph();
                ClearActiveID();
                curve_axes_[curve_group_] = axis;
            };
            // The whole row (name to value, 26 tall) picks the channel; the active row's value
            // is its own editable cell, so that row's button ends where the cell starts.
            const float cell_x = std::max(86 + name_w[axis] + 4, column_right - 48);
            const float row_r = active && shown_selected ? cell_x : column_right + 2;
            char id[48];
            std::snprintf(id, sizeof(id), "%s###curve-axis-%u", name, unsigned(axis));
            SetCursorScreenPos(card.at(86, ry));
            if (InvisibleButton(id, ImVec2((row_r - 86) * s, 26 * s)))
                pick();
            const auto lo = GetItemRectMin(), hi = GetItemRectMax();
            curve_axis_rects_[axis] = ImVec4(lo.x, lo.y, hi.x, hi.y);
            const ImVec4 col = curve_color(rail_curve_rgb(unsigned(axis)));
            k::PaintText(dl, k::Role::BodyMedium, name, card.at(86, ry + 5.5f), 15, t::U32(col));
            if (!shown_selected)
                continue;
            if (active) {
                rail_value_cell =
                    ImRect(card.at(cell_x, ry + 2), card.at(column_right + 2, ry + 24));
                continue;
            }
            const float vx = column_right - value_w[axis];
            k::PaintText(dl, k::Role::Body, values[axis], card.at(vx, ry + 5.5f), 15,
                         t::U32(t::text_hover));
        }
    }
    if (!curve_compare_ && (rail_drawing_ ? shown_selected : selected)) {
        const auto& graph = rail_drawing_ ? shown_graph : published_graph;
        const int channel = curve_axes_[curve_group_];
        const char* units = channel < 3 ? "units" : channel < 6 ? "deg" : "ratio";
        // Keep precision editing on the same row when there is room. Smaller
        // windows get a separate row rather than overlapping the reference controls.
        const float drag_w = rail_drawing_ ? std::max(8.f, rail_value_cell.GetWidth()) : 110.f * s;
        const float value_width = CalcTextSize(channels[channel]).x + CalcTextSize(units).x +
                                  2 * GetStyle().ItemSpacing.x + drag_w;
        const float previous_right = GetItemRectMax().x - GetWindowPos().x;
        if (rail_drawing_) {
            // The gutter's value cell: chrome-less, the value painted right-aligned.
            SetCursorScreenPos(rail_value_cell.Min);
        } else if (previous_right + GetStyle().ItemSpacing.x + value_width <=
                   GetWindowContentRegionMax().x)
            SameLine(GetWindowContentRegionMax().x - value_width);
        const auto& key = graph->graph_keys()[state.selected_camera];
        if (!position_graph_dragging_ && !position_value_editing_)
            position_graph_draft_ =
                camera_pending.active && camera_pending.kind == 1 &&
                        camera_pending.index == state.selected_camera &&
                        camera_pending.axis == unsigned(channel)
                    ? camera_pending.value
                    : key.authored_pose[channel];
        BeginDisabled(!editable || position_graph_dragging_ || right_cancelled ||
                      camera_pending.active || std::abs(key.authored_pose[channel]) > 1e8);
        const auto value_id = GetID("##curve-value");
        const bool rail_typing = rail_drawing_ && TempInputIsActive(value_id);
        if (rail_drawing_) {
            PushStyleVar(ImGuiStyleVar_FramePadding,
                         ImVec2(2 * s, std::max(0.f, (rail_value_cell.GetHeight() - GetFontSize()) * .5f)));
            PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
            PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
            PushStyleColor(ImGuiCol_FrameBg, rail_typing ? rail_theme::bg_field : ImVec4(0, 0, 0, 0));
            PushStyleColor(ImGuiCol_FrameBgHovered, rail_theme::bg_field_soft);
            PushStyleColor(ImGuiCol_FrameBgActive, rail_theme::bg_field_soft);
            PushStyleColor(ImGuiCol_Text, rail_typing ? rail_theme::text_primary : ImVec4(0, 0, 0, 0));
        } else {
            TextDisabled("%s", channels[channel]);
            SameLine();
        }
        SetNextItemWidth(drag_w);
        const double minimum = channel_min(channel), maximum = channel_max(channel);
        const auto field_at = GetCursorScreenPos();
        const ImRect field(field_at, ImVec2(field_at.x + drag_w, field_at.y + GetFrameHeight()));
        // TempInputScalar seeds its text from this format on the activation
        // frame, so choose full precision before either mouse or nav activation.
        const bool precise = GetActiveID() == value_id || TempInputIsActive(value_id) ||
                             GetCurrentContext()->NavActivateId == value_id ||
                             (IsMouseClicked(ImGuiMouseButton_Left) && IsWindowHovered() &&
                              field.Contains(io.MousePos));
        const char* value_format = precise                                   ? "%.17g"
                                   : std::abs(position_graph_draft_) < 10000 ? "%.3f"
                                                                             : "%.0f";
        DragScalar("##curve-value", ImGuiDataType_Double, &position_graph_draft_,
                   channel == 6 ? .002f : .25f, &minimum, &maximum, value_format,
                   ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat);
        const auto field_low = GetItemRectMin(), field_high = GetItemRectMax();
        curve_value_rect_ = ImVec4(field_low.x, field_low.y, field_high.x, field_high.y);
        if (rail_drawing_) {
            PopStyleColor(4);
            PopStyleVar(3);
            if (!rail_typing) {
                namespace k = rail_kit;
                char shown[32];
                std::snprintf(shown, sizeof(shown),
                              channel == 6 ? "%.2f" : std::abs(position_graph_draft_) >= 100 ? "%.0f" : "%.1f",
                              position_graph_draft_);
                const float tw = k::TextWidth(shown, k::Role::Body) * s;
                k::PaintText(GetWindowDrawList(), k::Role::Body, shown,
                             ImVec2(field_high.x - 2 * s - tw,
                                    (field_low.y + field_high.y) * .5f - 7.5f * s),
                             15, rail_theme::U32(rail_theme::text_primary));
            }
        }
        if (IsItemActivated()) {
            position_value_editing_ = true;
            position_graph_escape_ = false;
            position_graph_axis_ = channel;
            position_graph_revision_ = list.revision;
            position_graph_index_ = state.selected_camera;
            position_graph_time_ = key.time;
            position_graph_original_ = key.authored_pose[channel];
            curve_edit_session_ = graph->session_id();
            start_curve_preview(*graph, state.selected_camera, unsigned(channel));
        }
        if (IsItemDeactivated()) {
            const bool held = IsItemDeactivatedAfterEdit() && commit_numeric();
            position_value_editing_ = false;
            release_preview(held);
        }
        if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            char title[64];
            std::snprintf(title, sizeof(title), "%s value", channels[channel]);
            curve_tooltip(
                s, title, nullptr,
                channel == 4 || channel == 5
                    ? "Drag to adjust; Ctrl+click to type.\nInput keeps the authored rotation angle.\nRight-click cancels an active adjustment."
                    : "Drag to adjust; Ctrl+click to type.\nRight-click cancels an active adjustment.");
        }
        if (!rail_drawing_) {
            SameLine();
            TextDisabled("%s", units);
        }
        EndDisabled();
    }

    tangent_mode_rect_ = ImVec4();
    for (auto& rect : tangent_value_rects_)
        rect = ImVec4();
    for (auto& point : tangent_points_)
        point = ImVec2();
    const bool position_lane = curve_compare_ ? (curve_lanes_ & 1u) != 0 : curve_group_ == 0;
    // The rail edits slopes with the graph's gold handles and the Ease bar;
    // the numeric tangent row belongs to the classic layout.
    if (!rail_drawing_ && selected && position_lane && graph->smooth_position()) {
        const unsigned axis = unsigned(curve_axes_[0]);
        const auto& key = graph->graph_keys()[state.selected_camera];
        const auto& slope = key.tangents[axis];
        const char* modes[]{"Auto", "Flat", "Linked", "Broken"};
        const bool compact = GetContentRegionAvail().x < 440 * s;
        BeginDisabled(!editable || curve_editing() || right_cancelled);
        SetNextItemWidth((compact ? 78 : 92) * s);
        if (BeginCombo("##curve-tangent-mode", modes[slope.mode], ImGuiComboFlags_HeightSmall)) {
            for (unsigned mode = 0; mode < 4; ++mode)
                if (Selectable(modes[mode], slope.mode == mode) && mode != slope.mode) {
                    const double incoming = mode < 2                              ? 0
                                            : mode == 2 && !state.selected_camera ? slope.outgoing
                                                                                  : slope.incoming;
                    const double outgoing = mode < 2 ? 0 : mode == 2 ? incoming : slope.outgoing;
                    request_tangent(*graph, state.selected_camera, axis, mode, incoming, outgoing);
                }
            EndCombo();
        }
        const auto mode_low = GetItemRectMin(), mode_high = GetItemRectMax();
        tangent_mode_rect_ = ImVec4(mode_low.x, mode_low.y, mode_high.x, mode_high.y);
        EndDisabled();
        if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            rail_kit::ShowTooltip(
                "XYZ arrival/departure slopes in Smooth mode.\nAuto calculates; Flat stops; Linked shares a slope; Broken edits each side.");
        for (unsigned side = 0; side < 2; ++side) {
            SameLine();
            TextDisabled("%s", compact ? side ? "Out" : "In" : side ? "Departure" : "Arrival");
            SameLine();
            SetNextItemWidth((compact ? 64 : 86) * s);
            const bool active =
                tangent_value_editing_ && tangent_axis_ == axis && tangent_side_ == side;
            double value = active ? tangent_draft_[side] : side ? slope.outgoing : slope.incoming;
            BeginDisabled(!editable || tangent_dragging_ || position_graph_dragging_ ||
                          position_value_editing_ || (tangent_value_editing_ && !active) ||
                          right_cancelled || slope.mode < 2 || (!side && !state.selected_camera) ||
                          (side && state.selected_camera + 1 == graph->graph_keys().size()));
            PushID(int(side));
            const auto value_id = GetID("##curve-tangent-value");
            const auto field_at = GetCursorScreenPos();
            const ImRect field(field_at, ImVec2(field_at.x + (compact ? 64 : 86) * s,
                                                field_at.y + GetFrameHeight()));
            const bool precise = active || GetActiveID() == value_id ||
                                 TempInputIsActive(value_id) ||
                                 GetCurrentContext()->NavActivateId == value_id ||
                                 (IsMouseClicked(ImGuiMouseButton_Left) && IsWindowHovered() &&
                                  field.Contains(io.MousePos));
            DragScalar("##curve-tangent-value", ImGuiDataType_Double, &value, .25f, nullptr,
                       nullptr, precise ? "%.17g" : "%.3f", ImGuiSliderFlags_NoRoundToFormat);
            const auto low = GetItemRectMin(), high = GetItemRectMax();
            tangent_value_rects_[side] = ImVec4(low.x, low.y, high.x, high.y);
            if (IsItemActivated())
                start_tangent(axis, side, false);
            if (tangent_value_editing_ && tangent_axis_ == axis && tangent_side_ == side &&
                std::isfinite(value)) {
                tangent_draft_[side] = value;
                if (tangent_mode_ == 2)
                    tangent_draft_[1 - side] = value;
            }
            if (IsItemDeactivated()) {
                if (IsItemDeactivatedAfterEdit())
                    commit_tangent();
                tangent_value_editing_ = false;
                clear_curve_preview();
            }
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                curve_tooltip(
                    s, side ? "Departure slope" : "Arrival slope", nullptr,
                    "World units per shot second.\nDrag to adjust; Ctrl+click to type.\nRight-click cancels an active adjustment.");
            PopID();
            EndDisabled();
        }
        if (!compact) {
            SameLine();
            TextDisabled("units/s");
        }
    }

    // The rail plots in one child over the ruler, the camera lane and the graph (x 204 .. right).
    const CurveCard rail_card = curve_card(s);
    if (rail_drawing_)
        SetCursorScreenPos(rail_card.at(kCurvePlotX, kCurveRulerY));
    unsigned lanes[3]{}, count = 0;
    if (curve_compare_) {
        for (unsigned i = 0; i < 3; ++i)
            if (curve_lanes_ & (1u << i))
                lanes[count++] = i;
    } else
        lanes[count++] = unsigned(curve_group_);
    curve_lane_count_ = count;
    for (auto& rect : curve_plot_rects_)
        rect = ImVec4();
    for (auto& point : curve_selected_points_)
        point = ImVec2();
    curve_draft_point_ = ImVec2();
    curve_draft_outside_ = false;
    curve_snapped_neighbor_ = -1;
    for (auto& point : curve_before_points_)
        point = ImVec2();
    for (auto& offset : curve_before_offsets_)
        offset = 0;
    if (matching && curve_before_ && !graph->unwrapped_rotation() &&
        !curve_before_->unwrapped_rotation()) {
        // A periodic coordinate alignment, never an edit of the reference.
        // Unwrapped/full-turn authoring deliberately retains its distinct turns.
        for (unsigned channel = 4; channel <= 5; ++channel)
            curve_before_offsets_[channel] =
                360. * std::round((graph->graph_keys().front().pose[channel] -
                                   curve_before_->graph_keys().front().pose[channel]) /
                                  360.);
    }
    const unsigned footer_rows = narrow ? 2u : 1u;
    const float row_gap = GetStyle().ItemSpacing.y;
    const float transport_height = footer_rows * GetFrameHeight() + (footer_rows - 1) * row_gap;
    // EndChild and the hint each add a layout gap; the one-pixel separator
    // contributes its gap, but zero height, in this pinned ImGui version.
    const float footer_height =
        row_gap + GetTextLineHeightWithSpacing() + row_gap + transport_height + 2 * s;
    const float plot_space =
        rail_drawing_ ? (rail_card.graph_b - kCurveRulerY) * s
                      : std::max(60 * s, GetContentRegionAvail().y - footer_height);
    // The graph area alone can scroll at small physical sizes or high DPI;
    // never trade away transport controls or draw a ruler over their hit boxes.
    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    BeginChild("##curve-plots",
               ImVec2(rail_drawing_ ? (rail_card.plot_r - kCurvePlotX) * s : 0, plot_space),
               ImGuiChildFlags_None,
               ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    if (!showing && rail_drawing_) {
        // No graph yet: the empty ruler and a quiet line in the graph.
        namespace k = rail_kit;
        const auto at = GetCursorScreenPos();
        const float w = std::max(1.f, GetContentRegionAvail().x);
        curve_ruler(GetWindowDrawList(), rail_card, kCurvePlotX, rail_card.plot_r, at.x + 6 * s,
                    at.x + w - 6 * s, 0.0, std::max(1.0, double(state.duration)));
        const char* empty = state.camera_count ? "Updating shot curves..."
                                               : "Capture a camera to start a curve.";
        const float tw = k::TextWidth(empty, k::Role::Body) * s;
        k::PaintText(GetWindowDrawList(), k::Role::Body, empty,
                     ImVec2(at.x + (w - tw) * .5f, at.y + plot_space - 43 * s), 15,
                     rail_theme::U32(rail_theme::text_muted));
        SetCursorScreenPos(ImVec2(at.x, at.y + plot_space));
    } else if (!showing) {
        const auto at = GetCursorScreenPos();
        GetWindowDrawList()->AddRectFilled(
            at, ImVec2(at.x + GetContentRegionAvail().x, at.y + plot_space),
            GetColorU32(curve_color(ui::FIELD)), 3 * s);
        SetCursorScreenPos(ImVec2(at.x + 18 * s, at.y + 18 * s));
        TextDisabled(state.camera_count ? "Updating shot curves..."
                                        : "Capture a camera to start a curve.");
        SetCursorScreenPos(ImVec2(at.x, at.y + plot_space));
    } else {
        // The rail plots the last matching graph while an edit catches up.
        const auto& graph = shown_graph;
        const double shot_start = graph->graph_keys().front().time;
        const double shot_end = graph->graph_keys().back().time;
        // An empty time span needs a fallback; a real subsecond shot does not.
        const double shot_span = shot_end > shot_start ? shot_end - shot_start : 1.;
        const bool count_changed = curve_key_count_seen_ != graph->graph_keys().size();
        const bool bounds_changed =
            curve_start_seen_ != shot_start || curve_duration_seen_ != shot_end;
        const bool keys_changed = count_changed || bounds_changed;
        if (rail_drawing_ && !curve_fit_pending_ && !count_changed && bounds_changed) {
            // A retimed first or last key keeps the rail's deliberate zoom and
            // value range; a full view follows the new span.
            const bool was_full = curve_view_start_ <= curve_start_seen_ + 1e-9 &&
                                  curve_view_end_ >= curve_duration_seen_ - 1e-9;
            const double width = was_full ? shot_span
                                          : std::min(curve_view_end_ - curve_view_start_, shot_span);
            curve_view_start_ = was_full ? shot_start
                                         : std::clamp(curve_view_start_, shot_start,
                                                      std::max(shot_start, shot_end - width));
            curve_view_end_ = curve_view_start_ + width;
            curve_duration_seen_ = shot_end;
            curve_start_seen_ = shot_start;
        } else if (curve_fit_pending_ || keys_changed) {
            // Capture/removal or changed boundaries starts with the complete
            // path. Ordinary value revisions keep deliberate horizontal zoom.
            curve_panning_ = false;
            curve_view_start_ = shot_start;
            curve_view_end_ = shot_start + shot_span;
            curve_fit_pending_ = false;
            curve_duration_seen_ = shot_end;
            curve_start_seen_ = shot_start;
            curve_key_count_seen_ = graph->graph_keys().size();
            if (keys_changed)
                for (auto& scale : curve_scales_)
                    scale.fitted = false;
        }
        if (!curve_editing() && !curve_scrubbing_ && !curve_anim_scrubbing_ &&
            lite_shot_playhead_ != state.playhead) {
            lite_shot_time_ =
                float(std::clamp(state.playhead, shot_start, std::max(shot_start, shot_end)));
            lite_shot_playhead_ = state.playhead;
        }
        // Input updates the shared range for the next frame. All lanes in
        // this frame retain exactly the same mapping, even while zooming.
        const double frame_start = curve_view_start_, frame_end = curve_view_end_;
        const auto live_preview = visualization_preview_snapshot();
        const auto draw_graph =
            live_preview && live_preview->source == 2 && live_preview->token == curve_preview_token_
                ? live_preview->path
                : graph;
        auto fit_scale = [&](unsigned channel) {
            auto& scale = curve_scales_[channel];
            if (scale.fitted && scale.revision == graph->project_revision())
                return;
            double low = graph->graph_keys().front().pose[channel], high = low;
            const auto add = [&](const VisualizationPath& path, double offset) {
                for (const auto& pose : path.points()) {
                    low = std::min(low, pose[channel] + offset);
                    high = std::max(high, pose[channel] + offset);
                }
                for (const auto& key : path.graph_keys()) {
                    low = std::min(low, key.pose[channel] + offset);
                    high = std::max(high, key.pose[channel] + offset);
                }
                // Sample densely across the full path so overshoot Bezier arches
                // are caught even between pre-sampled points.
                if (path.graph_keys().size() > 1) {
                    const double t_a = path.graph_keys().front().time;
                    const double t_b = path.graph_keys().back().time;
                    constexpr int kFitSamples = 160;
                    CameraPose pose{};
                    for (int i = 0; i <= kFitSamples; ++i) {
                        const double t = t_a + (t_b - t_a) * (double(i) / kFitSamples);
                        if (path.evaluate_pose(t, pose)) {
                            low = std::min(low, pose[channel] + offset);
                            high = std::max(high, pose[channel] + offset);
                        }
                    }
                }
            };
            add(*graph, 0);
            if (curve_show_before_ && curve_before_)
                add(*curve_before_, curve_before_offsets_[channel]);
            const double span_v = high - low;
            const double flat_pad = channel == 6 ? .08 : channel < 3 ? 10. : 3.;
            const double padding = span_v > 1e-3
                                       ? std::max(span_v * .25, channel == 6 ? .02 : .25)
                                       : flat_pad;
            if (!scale.fitted) {
                scale.low = low - padding;
                scale.high = high + padding;
            } else {
                // Keep familiar bounds for in-range edits. Accepted drags,
                // numeric edits and Undo expand only the side that needs room.
                if (low < scale.low)
                    scale.low = low - padding;
                if (high > scale.high)
                    scale.high = high + padding;
            }
            scale.fitted = true;
            scale.revision = graph->project_revision();
        };
        const float ruler_extra = count == 3 && !rail_drawing_ ? 17 * s : 0;
        const float shared_lane_height = (plot_space - ruler_extra) / count;
        if (rail_drawing_) {
            // The ruler and the camera lane over the graph: a chip per camera key (the
            // selected one white); a click selects that camera like a click on its key.
            auto* draw = GetWindowDrawList();
            const ImVec2 top = GetCursorScreenPos();
            const float child_w = std::max(1.f, GetContentRegionAvail().x);
            const float tl = top.x + 20 * s, tr = top.x + child_w - 20 * s;
            const double span = std::max(1e-9, frame_end - frame_start);
            curve_ruler(draw, rail_card, kCurvePlotX, rail_card.plot_r, tl, tr, frame_start,
                        frame_end);
            const std::uint64_t mask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
            if (rail_part_visible(mask, kPartCams)) {
                const auto& keys = graph->graph_keys();
                draw->PushClipRect(rail_card.at(kCurvePlotX + 1, kCurveCamsY),
                                   rail_card.at(rail_card.plot_r, rail_card.graph_y - 1), true);
                for (unsigned i = 0; i < keys.size(); ++i) {
                    if (keys[i].time < frame_start - 1e-6 || keys[i].time > frame_end + 1e-6)
                        continue;
                    const float cx = tl + float((keys[i].time - frame_start) / span) * (tr - tl);
                    char id[32], tip[64];
                    std::snprintf(id, sizeof(id), "##curve-cam-%u", i);
                    std::snprintf(tip, sizeof(tip), "Camera %u at %.2f s", i + 1, keys[i].time);
                    if (curve_chip(id, rail_card, cx, int(i) + 1,
                                   shown_selected && i == state.selected_camera,
                                   !can_select || curve_editing(), tip) &&
                        i != state.selected_camera) {
                        request_curve(EditorAction::SelectCurveCamera, *graph, i);
                        lite_shot_time_ = float(keys[i].time);
                    }
                }
                draw->PopClipRect();
            }
            SetCursorScreenPos(top);
        }
        for (unsigned lane = 0; lane < count; ++lane) {
            const unsigned group = lanes[lane], channel = unsigned(curve_axes_[group]);
            fit_scale(channel);
            const bool last = lane + 1 == count;
            const float lane_start = GetCursorScreenPos().y;
            if (rail_drawing_ && curve_compare_)
                GetWindowDrawList()->AddRectFilled(
                    GetCursorScreenPos(),
                    ImVec2(GetCursorScreenPos().x + GetContentRegionAvail().x,
                           lane_start + shared_lane_height - 2 * s),
                    GetColorU32(curve_color(ui::FIELD)), 4 * s);
            if (curve_compare_) {
                const float title_width =
                    std::max({CalcTextSize(groups[0]).x, CalcTextSize(groups[1]).x,
                              CalcTextSize(groups[2]).x}) +
                    12 * s;
                const float left = GetCursorPosX();
                AlignTextToFramePadding();
                TextDisabled("%s", groups[group]);
                SameLine(left + title_width);
                char value[80]{};
                if (selected) {
                    char number[64];
                    format_value(number, sizeof(number),
                                 graph->graph_keys()[state.selected_camera].authored_pose[channel],
                                 channel);
                    std::snprintf(value, sizeof(value), "%s%s", number,
                                  channel < 3   ? " units"
                                  : channel < 6 ? " deg"
                                                : " ratio");
                }
                if (group < 2) {
                    const unsigned first = group == 0 ? 0 : 3;
                    float buttons_width = 6 * s;
                    for (unsigned axis = first; axis < first + 3; ++axis)
                        buttons_width +=
                            CalcTextSize(channels[axis]).x + 2 * GetStyle().FramePadding.x;
                    const float value_width = std::max(100 * s, CalcTextSize(value).x);
                    const bool compact_axes =
                        GetWindowSize().x < 530 * s ||
                        title_width + buttons_width + 2 * GetStyle().ItemSpacing.x + value_width >
                            GetWindowContentRegionMax().x - left;
                    curve_lane_compact_axes_[group] = compact_axes;
                    if (compact_axes) {
                        PushID(int(group));
                        SetNextItemWidth(90 * s);
                        if (BeginCombo("##lane-axis", channels[channel],
                                       ImGuiComboFlags_HeightSmall)) {
                            for (unsigned axis = first; axis < first + 3; ++axis)
                                if (Selectable(channels[axis], axis == channel)) {
                                    curve_axes_[group] = int(axis);
                                    cancel_position_graph();
                                    ClearActiveID();
                                    save_layout();
                                }
                            EndCombo();
                        }
                        PopID();
                    } else {
                        const auto* parent = GetCurrentWindow()->ParentWindow;
                        PushOverrideID(parent->ID);
                        for (unsigned axis = first; axis < first + 3; ++axis) {
                            if (axis != first)
                                SameLine(0, 3 * s);
                            axis_button(axis);
                        }
                        PopID();
                    }
                } else
                    TextUnformatted("Aspect ratio");
                if (selected) {
                    SameLine(GetWindowContentRegionMax().x - CalcTextSize(value).x);
                    AlignTextToFramePadding();
                    TextUnformatted(value);
                }
            }
            if (rail_drawing_ && curve_compare_)
                SetCursorScreenPos(ImVec2(GetCursorScreenPos().x, lane_start + 30 * s));
            const auto origin = GetCursorScreenPos();
            const float title_height = origin.y - lane_start;
            // Three lanes reserve the shared ruler once, instead of taking
            // its17px from the final plot. Keep every overview plot meaningful.
            const float minimum_extent =
                (rail_drawing_ ? 14.f : 42.f) * s + (count == 3 && last ? ruler_extra : 0);
            const float minimum_lane = curve_compare_
                                           ? title_height + minimum_extent +
                                                 (rail_drawing_ ? 2 * s : GetStyle().ItemSpacing.y)
                                           : 60 * s;
            const float lane_height =
                std::max(shared_lane_height + (last ? ruler_extra : 0), minimum_lane);
            const ImVec2 extent(
                std::max(1.f, GetContentRegionAvail().x),
                rail_drawing_ && !curve_compare_
                    ? lane_height
                    : std::max(minimum_extent, lane_height - title_height - GetStyle().ItemSpacing.y));
            // The rail's lane spans the ruler and the camera lane too (one hover target for
            // scrubbing); its graph starts under them (20 + the lane height).
            const bool rail_single = rail_drawing_ && !curve_compare_;
            const float graph_top =
                rail_single ? origin.y + (rail_card.graph_y - kCurveRulerY) * s : origin.y;
            const ImVec2 a(rail_single ? origin.x : origin.x + 62 * s,
                           rail_single ? std::round(graph_top + 10 * s) : origin.y + 7 * s);
            const ImVec2 b(rail_single ? origin.x + extent.x : origin.x + extent.x - 12 * s,
                           rail_single ? std::round(origin.y + extent.y - 10 * s)
                           : origin.y + extent.y -
                               (rail_drawing_ && curve_compare_ ? 4.f
                                : last                          ? 24.f
                                                                : 7.f) *
                                   s);
            const float time_inset = (rail_single ? 20.f : 6.f) * s;
            const float time_left = a.x + time_inset, time_right = b.x - time_inset;
            curve_plot_rects_[channel] = ImVec4(a.x, a.y, b.x, b.y);
            const auto& scale = curve_scales_[channel];
            const double view_span = std::max(1e-9, frame_end - frame_start);
            auto screen = [&](double time, double value) {
                return ImVec2(
                    time_left + float((time - frame_start) / view_span) * (time_right - time_left),
                    b.y - float((value - scale.low) / (scale.high - scale.low)) * (b.y - a.y));
            };
            PushID(int(channel));
            InvisibleButton("##curve-plot", extent,
                            ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            const bool hovered = IsItemHovered();
            auto* draw = GetWindowDrawList();
            if (!rail_single)
                draw->AddRectFilled(
                    origin, ImVec2(origin.x + extent.x, origin.y + extent.y),
                    rail_drawing_ ? IM_COL32(15, 16, 18, 255) : GetColorU32(curve_color(ui::FIELD)),
                    3 * s);
            const ImU32 grid_col =
                rail_drawing_ ? IM_COL32(28, 28, 31, 255) : GetColorU32(curve_color(ui::EDGE, .65f));
            const ImU32 zero_grid_col = IM_COL32(48, 48, 53, 255);
            if (rail_single) {
                // Value rows at a "nice" step (0 / 50 / 100 % when normalized), their labels
                // right-aligned in the gutter (x 196).
                auto* gutter = GetCurrentWindow()->ParentWindow->DrawList;
                float label_x0 = origin.x;
                auto row = [&](float y, const char* label, ImU32 col) {
                    draw->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), col);
                    namespace k = rail_kit;
                    const float lw = k::TextWidth(label, k::Role::Small) * s;
                    label_x0 = std::min(label_x0, origin.x - 8 * s - lw);
                    k::PaintText(gutter, k::Role::Small, label,
                                 ImVec2(origin.x - 8 * s - lw, y - 7 * s), 14, kCurveAxisText);
                };
                if (curve_normalize_) {
                    for (int pct : {0, 50, 100}) {
                        char label[16];
                        std::snprintf(label, sizeof(label), "%d%%", pct);
                        row(b.y - (b.y - a.y) * float(pct) / 100.f, label, kCurveGrid);
                    }
                } else {
                    const double step = curve_grid_step(scale.low, scale.high);
                    for (double v = std::ceil(scale.low / step) * step; v <= scale.high + 1e-9;
                         v += step) {
                        char label[32];
                        curve_grid_label(label, sizeof(label), v, step);
                        row(screen(frame_start, v).y, label,
                            std::abs(v) < step * 1e-6 ? kCurveZero : kCurveGrid);
                    }
                }
                if (!curve_editing() && !curve_camera_ease_drag_.active &&
                    curve_axis_double_click(GetCurrentWindow()->ParentWindow, rail_card, label_x0,
                                            graph_top, origin.y + extent.y)) {
                    if (curve_scrubbing_) {
                        curve_scrubbing_ = false;
                        scene_sandbox_runtime::clear_anim_scrub();
                    }
                    frame_all();
                }
            }
            for (int i = 0; i < (rail_single ? 0 : 3); ++i) {
                const double value = scale.high - (scale.high - scale.low) * i * .5;
                const float y = a.y + (b.y - a.y) * i * .5f;
                draw->AddLine(ImVec2(a.x, y), ImVec2(b.x, y),
                              (rail_drawing_ && std::abs(value) < 1e-6) ? zero_grid_col : grid_col);
                char label[48];
                if (rail_drawing_ && curve_normalize_)
                    std::snprintf(label, sizeof(label), "%d%%", 100 - i * 50);
                else
                    format_value(label, sizeof(label), value, channel);
                if (!(rail_drawing_ && curve_compare_))
                    draw->AddText(
                        ImVec2(a.x - 8 * s - CalcTextSize(label).x, y - GetFontSize() * .5f),
                        GetColorU32(ImGuiCol_TextDisabled), label);
            }
            if (rail_drawing_ && !rail_single && !curve_normalize_ && scale.low < 0.0 &&
                scale.high > 0.0) {
                const float zy = screen(frame_start, 0.0).y;
                if (zy > a.y + 4 * s && zy < b.y - 4 * s)
                    draw->AddLine(ImVec2(a.x, zy), ImVec2(b.x, zy), zero_grid_col);
            }
            if (rail_drawing_) {
                for (unsigned idx = 0; idx < graph->graph_keys().size(); ++idx) {
                    const double kt = graph->graph_keys()[idx].time;
                    if (kt < frame_start || kt > frame_end)
                        continue;
                    const float kx = screen(kt, scale.low).x;
                    draw->AddLine(ImVec2(kx, rail_single ? graph_top : a.y),
                                  ImVec2(kx, rail_single ? origin.y + extent.y : b.y),
                                  idx == state.selected_camera ? IM_COL32(58, 58, 64, 255)
                                                               : IM_COL32(28, 28, 31, 255));
                }
            }
            const unsigned divisions = b.x - a.x > 600 * s ? 5 : 3;
            for (unsigned i = 0; i <= divisions; ++i) {
                const float x = time_left + (time_right - time_left) * float(i) / divisions;
                if (!rail_drawing_)
                    draw->AddLine(ImVec2(x, a.y), ImVec2(x, b.y),
                                  GetColorU32(curve_color(ui::EDGE, .5f)));
                if (last && !rail_drawing_) {
                    char label[48];
                    std::snprintf(label, sizeof(label), "%.2f s",
                                  frame_start + view_span * i / divisions);
                    const float label_width = CalcTextSize(label).x;
                    draw->AddText(ImVec2(std::clamp(x - label_width * .5f, a.x, b.x - label_width),
                                         b.y + 6 * s),
                                  GetColorU32(ImGuiCol_TextDisabled), label);
                }
            }
            draw->PushClipRect(a, b, true);
            // Update active vertical drag BEFORE drawing curves/keys/handles so the curve
            // and key diamond bend on the exact same frame with zero IPC lag.
            if (position_graph_dragging_ && position_graph_axis_ == int(channel) &&
                position_graph_index_ < graph->graph_keys().size()) {
                position_graph_draft_ = std::clamp(
                    position_graph_original_ + (double(position_graph_mouse_y_) - io.MousePos.y) *
                                                   position_graph_units_per_pixel_,
                    channel_min(channel), channel_max(channel));
                const auto& key = graph->graph_keys()[position_graph_index_];
                const double displayed =
                    key.pose[channel] + position_graph_draft_ - position_graph_original_;
                if (io.KeyAlt) {
                    double nearest_value = 8.0 * s * position_graph_units_per_pixel_;
                    const auto consider = [&](unsigned index) {
                        const auto& neighbor = graph->graph_keys()[index];
                        double authored = neighbor.authored_pose[channel];
                        if (!std::isfinite(authored) || std::abs(authored) > 1e8)
                            return;
                        if ((channel == 4 || channel == 5) && !graph->unwrapped_rotation()) {
                            const double turns =
                                std::round((position_graph_original_ - key.pose[channel] -
                                            (authored - neighbor.pose[channel])) /
                                           360.);
                            authored += 360. * turns;
                        }
                        if (!std::isfinite(authored) || authored < channel_min(channel) ||
                            authored > channel_max(channel))
                            return;
                        const double distance = std::abs(neighbor.pose[channel] - displayed);
                        if (distance < nearest_value ||
                            (distance == nearest_value && curve_snapped_neighbor_ < 0)) {
                            nearest_value = distance;
                            curve_snapped_neighbor_ = int(index);
                            position_graph_draft_ = authored;
                        }
                    };
                    if (position_graph_index_)
                        consider(position_graph_index_ - 1);
                    if (position_graph_index_ + 1 < graph->graph_keys().size())
                        consider(position_graph_index_ + 1);
                }
            }
            auto live_key_delta = [&](unsigned idx, unsigned ch) -> double {
                if ((position_graph_dragging_ || position_value_editing_) &&
                    position_graph_axis_ == int(ch) && position_graph_index_ == idx)
                    return position_graph_draft_ - position_graph_original_;
                if (camera_pending.active && camera_pending.kind == 1 &&
                    camera_pending.index == idx && camera_pending.axis == ch)
                    return camera_pending.value - camera_pending.original;
                return 0.0;
            };
            auto live_sample_delta = [&](const VisualizationPath& path, double t,
                                         unsigned ch) -> double {
                if (draw_graph != graph)
                    return 0.0;
                const auto& gk = path.graph_keys();
                for (unsigned idx = 0; idx < gk.size(); ++idx) {
                    const double d_val = live_key_delta(idx, ch);
                    if (std::abs(d_val) <= 1e-12)
                        continue;
                    if (idx > 0 && t >= gk[idx - 1].time - 1e-9 && t <= gk[idx].time + 1e-9) {
                        const double span_t = std::max(1e-9, gk[idx].time - gk[idx - 1].time);
                        const double u = std::clamp((t - gk[idx - 1].time) / span_t, 0.0, 1.0);
                        const std::uint32_t w = ease_word(path, idx - 1);
                        if (w == (kCameraEasePreset | 2u))
                            return u >= 1.0 - 1e-6 ? d_val : 0.0;
                        const double prog = w ? camera_ease_progress(w, u)
                                              : (gk.size() == 2 ? u : u * u * (3.0 - 2.0 * u));
                        return d_val * prog;
                    }
                    if (idx + 1 < gk.size() && t >= gk[idx].time - 1e-9 &&
                        t <= gk[idx + 1].time + 1e-9) {
                        const double span_t = std::max(1e-9, gk[idx + 1].time - gk[idx].time);
                        const double u = std::clamp((t - gk[idx].time) / span_t, 0.0, 1.0);
                        const std::uint32_t w = ease_word(path, idx);
                        if (w == (kCameraEasePreset | 2u))
                            return u >= 1.0 - 1e-6 ? 0.0 : d_val;
                        const double prog = w ? camera_ease_progress(w, u)
                                              : (gk.size() == 2 ? u : u * u * (3.0 - 2.0 * u));
                        return d_val * (1.0 - prog);
                    }
                }
                return 0.0;
            };
            // Kara #graph styling: vivid channel palette and crisp 1.5 px active stroke.
            const unsigned curve_rgb = rail_drawing_ ? rail_curve_rgb(channel) : channel_color(channel);
            const float stroke = (rail_drawing_ ? 1.5f : 1.7f) * s;
            // Dense sample grid across the visible window (matching Move / Face,
            // with clustered endpoints so steep Bezier eases never look faceted).
            const int dense_steps =
                std::clamp(int((time_right - time_left) / (2 * s)), 64, 900);
            std::vector<double> cam_key_times;
            cam_key_times.reserve(draw_graph->graph_keys().size());
            for (const auto& k : draw_graph->graph_keys())
                cam_key_times.push_back(k.time);
            const auto dense_times =
                build_curve_sample_times(frame_start, frame_end, dense_steps, cam_key_times);
            auto segment_is_step = [&](const VisualizationPath& path, double time) {
                const auto& gk = path.graph_keys();
                if (gk.size() < 2)
                    return false;
                for (std::size_t i = 0; i + 1 < gk.size(); ++i)
                    if (time >= gk[i].time - 1e-9 && time < gk[i + 1].time - 1e-7)
                        return gk[i].ease == (kCameraEasePreset | 2u);
                return false;
            };
            auto line = [&](const VisualizationPath& path, bool before, double skip_a = 1e300,
                            double skip_b = -1e300) {
                const double offset = before ? curve_before_offsets_[channel] : 0;
                const ImU32 color = GetColorU32(curve_color(curve_rgb));
                float phase = 0;
                std::vector<ImVec2> strip;
                auto flush = [&] {
                    if (strip.size() >= 2)
                        draw->AddPolyline(strip.data(), int(strip.size()), color,
                                          ImDrawFlags_None, stroke);
                    strip.clear();
                };
                if (!rail_drawing_ || before) {
                    const auto& times = path.point_times();
                    for (std::size_t i = 1; i < times.size(); ++i) {
                        if (times[i] < frame_start || times[i - 1] > frame_end) {
                            flush();
                            continue;
                        }
                        auto p = screen(times[i - 1], path.points()[i - 1][channel] + offset);
                        const bool brk = path.channel_breaks(i, channel);
                        const double end_value =
                            brk ? path.points()[i - 1][channel] : path.points()[i][channel];
                        auto q = screen(times[i], end_value + offset);
                        if (!clip_segment(p, q, a, b)) {
                            flush();
                            continue;
                        }
                        if (before) {
                            dashed_line(draw, p, q, GetColorU32(curve_color(ui::CURVE_BEFORE, .38f)),
                                        s, phase);
                        } else {
                            if (strip.empty() || std::abs(strip.back().x - p.x) > 0.25f ||
                                std::abs(strip.back().y - p.y) > 0.25f) {
                                flush();
                                strip.push_back(p);
                            }
                            strip.push_back(q);
                            if (brk)
                                flush();
                        }
                    }
                    flush();
                    return;
                }
                const double first_t = path.graph_keys().front().time;
                const double last_t = path.graph_keys().back().time;
                CameraPose prev_pose{};
                double prev_t = 0;
                bool has_prev = false;
                for (double t : dense_times) {
                    if (t < first_t - 1e-9 || t > last_t + 1e-9 ||
                        (skip_a < skip_b && t > skip_a + 1e-7 && t < skip_b - 1e-7)) {
                        flush();
                        has_prev = false;
                        continue;
                    }
                    CameraPose cur_pose{};
                    if (!path.evaluate_pose(t, cur_pose)) {
                        flush();
                        has_prev = false;
                        continue;
                    }
                    if (has_prev) {
                        if (skip_a < skip_b && prev_t <= skip_a + 1e-7 && t >= skip_b - 1e-7) {
                            flush();
                        } else {
                            const double prev_val =
                                prev_pose[channel] + offset +
                                (before ? 0.0 : live_sample_delta(path, prev_t, channel));
                            const double cur_val =
                                cur_pose[channel] + offset +
                                (before ? 0.0 : live_sample_delta(path, t, channel));
                            const bool brk = segment_is_step(path, prev_t) &&
                                             std::abs(cur_val - prev_val) > 1e-9;
                            auto p = screen(prev_t, prev_val);
                            auto q = screen(t, brk ? prev_val : cur_val);
                            if (clip_segment(p, q, a, b)) {
                                if (strip.empty() || std::abs(strip.back().x - p.x) > 0.25f ||
                                    std::abs(strip.back().y - p.y) > 0.25f) {
                                    flush();
                                    strip.push_back(p);
                                }
                                strip.push_back(q);
                            } else {
                                flush();
                            }
                            if (brk)
                                flush();
                        }
                    }
                    prev_pose = cur_pose;
                    prev_t = t;
                    has_prev = true;
                }
                flush();
            };
            if (curve_show_before_ && curve_before_)
                line(*curve_before_, true);
            if (curve_show_before_ && curve_before_ &&
                state.selected_camera < curve_before_->graph_keys().size()) {
                const auto& old = curve_before_->graph_keys()[state.selected_camera];
                curve_before_points_[channel] =
                    screen(old.time, old.pose[channel] + curve_before_offsets_[channel]);
            }
            // Kara multi-channel display: sibling axes in Position (X/Y/Z) or Rotation
            // (Pitch/Yaw/Roll) stay visible alongside the active channel (shared scale normally,
            // own 0-100% scale when Normalize is checked), with clickable key diamonds.
            unsigned sibling_hit_ch = ~0u;
            unsigned sibling_hit_key = ~0u;
            float sibling_hit_dist = 9 * s;
            if (rail_drawing_ && !curve_compare_ && group < 2) {
                const unsigned first = group == 0 ? 0 : 3;
                const double first_t = draw_graph->graph_keys().front().time;
                const double last_t = draw_graph->graph_keys().back().time;
                for (unsigned other = first; other < first + 3; ++other) {
                    if (other == channel)
                        continue;
                    fit_scale(other);
                    const auto& range = curve_normalize_ ? curve_scales_[other] : scale;
                    const double span = std::max(1e-9, range.high - range.low);
                    const float alpha = 1.f; // the prototype draws every line at full strength
                    const ImU32 sib_col = GetColorU32(curve_color(rail_curve_rgb(other), alpha));
                    std::vector<ImVec2> strip;
                    auto flush = [&] {
                        if (strip.size() >= 2)
                            draw->AddPolyline(strip.data(), int(strip.size()), sib_col,
                                              ImDrawFlags_None, 1.25f * s);
                        strip.clear();
                    };
                    auto at = [&](double t, double value) {
                        return ImVec2(screen(t, scale.low).x,
                                      b.y - float((value - range.low) / span) * (b.y - a.y));
                    };
                    CameraPose prev_pose{};
                    double prev_t = 0;
                    bool has_prev = false;
                    for (double t : dense_times) {
                        if (t < first_t - 1e-9 || t > last_t + 1e-9) {
                            flush();
                            has_prev = false;
                            continue;
                        }
                        CameraPose cur_pose{};
                        if (!draw_graph->evaluate_pose(t, cur_pose)) {
                            flush();
                            has_prev = false;
                            continue;
                        }
                        if (has_prev) {
                            const bool brk = segment_is_step(*draw_graph, prev_t) &&
                                             std::abs(cur_pose[other] - prev_pose[other]) > 1e-9;
                            auto p = at(prev_t, prev_pose[other]);
                            auto q = at(t, brk ? prev_pose[other] : cur_pose[other]);
                            if (clip_segment(p, q, a, b)) {
                                if (strip.empty() || std::abs(strip.back().x - p.x) > 0.25f ||
                                    std::abs(strip.back().y - p.y) > 0.25f) {
                                    flush();
                                    strip.push_back(p);
                                }
                                strip.push_back(q);
                            } else {
                                flush();
                            }
                            if (brk)
                                flush();
                        }
                        prev_pose = cur_pose;
                        prev_t = t;
                        has_prev = true;
                    }
                    flush();
                    for (unsigned idx = 0; idx < graph->graph_keys().size(); ++idx) {
                        const auto& key = graph->graph_keys()[idx];
                        if (key.time < frame_start || key.time > frame_end)
                            continue;
                        const ImVec2 kp = at(key.time, key.pose[other]);
                        if (kp.y < a.y || kp.y > b.y)
                            continue;
                        // Every channel's keys are the same diamonds (prototype graph()).
                        key_circle(draw, kp, s, sib_col, false);
                        if (hovered) {
                            const float dist = std::hypot(io.MousePos.x - kp.x, io.MousePos.y - kp.y);
                            if (dist < sibling_hit_dist) {
                                sibling_hit_dist = dist;
                                sibling_hit_ch = other;
                                sibling_hit_key = idx;
                            }
                        }
                    }
                }
            }
            // The rail draws a drafted or held eased segment itself (C++, every
            // frame) from the two keys and the 2D cubic Bezier: the published
            // samples of that segment are skipped.
            int override_segment = -1;
            std::uint32_t override_word = 0;
            if (rail_drawing_) {
                if (ease_drag.active && ease_drag.segment >= 0 &&
                    std::size_t(ease_drag.segment) + 1 < graph->graph_keys().size()) {
                    override_segment = ease_drag.segment;
                    override_word = camera_ease_word(ease_drag.handles[0], ease_drag.handles[1],
                                                     ease_drag.handles[2], ease_drag.handles[3]);
                } else if (ease_hold.active && ease_hold.segment >= 0 &&
                           std::size_t(ease_hold.segment) + 1 < graph->graph_keys().size() &&
                           ease_hold.word != graph->graph_keys()[std::size_t(ease_hold.segment)].ease) {
                    override_segment = ease_hold.segment;
                    override_word = ease_hold.word;
                }
            }
            if (override_segment < 0 || draw_graph != graph) {
                line(*draw_graph, false);
                if (rail_drawing_)
                    curve_camera_draft_line_.clear();
            } else {
                const auto& from = graph->graph_keys()[std::size_t(override_segment)];
                const auto& to = graph->graph_keys()[std::size_t(override_segment) + 1];
                // The published curve outside the segment (dense).
                line(*graph, false, from.time, to.time);
                // The eased segment: v0 + (v1 - v0) * e(u), densely sampled
                // including endpoint clusters so steep Bezier drags stay silky.
                curve_camera_draft_line_.clear();
                const double v0 = from.pose[channel] +
                                  live_key_delta(unsigned(override_segment), channel);
                const double v1 = to.pose[channel] +
                                  live_key_delta(unsigned(override_segment + 1), channel);
                const bool step = override_word == (kCameraEasePreset | 2u);
                const std::vector<double> seg_keys{from.time, to.time};
                const auto seg_times =
                    build_curve_sample_times(from.time, to.time, 160, seg_keys);
                const double seg_span = std::max(1e-9, to.time - from.time);
                for (double time : seg_times) {
                    const double u = std::clamp((time - from.time) / seg_span, 0.0, 1.0);
                    double progress = camera_ease_progress(override_word, u);
                    if (channel >= 6)
                        progress = std::min(1.0, std::max(0.0, progress));
                    const double value = step ? (u >= 1.0 - 1e-6 ? v1 : v0)
                                              : v0 + (v1 - v0) * progress;
                    curve_camera_draft_line_.push_back(screen(time, value));
                }
                const ImU32 color = GetColorU32(curve_color(curve_rgb));
                std::vector<ImVec2> strip;
                auto flush = [&] {
                    if (strip.size() >= 2)
                        draw->AddPolyline(strip.data(), int(strip.size()), color,
                                          ImDrawFlags_None, stroke);
                    strip.clear();
                };
                for (std::size_t j = 1; j < curve_camera_draft_line_.size(); ++j) {
                    ImVec2 p = curve_camera_draft_line_[j - 1], q = curve_camera_draft_line_[j];
                    if (clip_segment(p, q, a, b)) {
                        if (strip.empty() || std::abs(strip.back().x - p.x) > 0.25f ||
                            std::abs(strip.back().y - p.y) > 0.25f) {
                            flush();
                            strip.push_back(p);
                        }
                        strip.push_back(q);
                    } else {
                        flush();
                    }
                }
                flush();
            }
            if (rail_drawing_ && state.stage && !curve_scrubbing_) {
                const auto clk = scene_sandbox_runtime::anim_clock();
                if (clk.running)
                    lite_shot_time_ = float(std::clamp(clk.time, shot_start, std::max(shot_start, shot_end)));
            }
            const float playhead_x = screen(lite_shot_time_, scale.low).x;
            const ImU32 ph_col = rail_drawing_ ? rail_theme::U32(rail_theme::playhead)
                                               : GetColorU32(curve_color(ui::ACCENT, .45f));
            if (rail_single) {
                // 2 px white over the ruler, the camera lane and the graph, capped on the ruler.
                if (playhead_x >= a.x - 1 && playhead_x <= b.x + 1) {
                    draw->PushClipRect(origin, ImVec2(origin.x + extent.x, origin.y + extent.y),
                                       false);
                    curve_head(draw, rail_card, playhead_x, origin.y + extent.y);
                    draw->PopClipRect();
                }
            } else {
                draw->AddLine(ImVec2(playhead_x, a.y), ImVec2(playhead_x, b.y), ph_col,
                              rail_drawing_ ? 1.5f * s : s);
                if (rail_drawing_ && playhead_x >= a.x - 4 * s && playhead_x <= b.x + 4 * s)
                    curve_playhead_cap(draw, playhead_x, a.y, s, ph_col);
            }
            unsigned hit = ~0u;
            float nearest = 9 * s;
            for (unsigned index = 0; index < graph->graph_keys().size(); ++index) {
                const auto& key = graph->graph_keys()[index];
                if (key.time < frame_start || key.time > frame_end)
                    continue;
                // Show active drags, numeric edits, and in-flight commits immediately.
                const double held_offset = live_key_delta(index, channel);
                const auto p = screen(key.time, key.pose[channel] + held_offset);
                const bool active = index == state.selected_camera;
                if (active) {
                    curve_selected_points_[channel] = p;
                    position_graph_selected_point_ = p;
                }
                if (p.y < a.y || p.y > b.y)
                    continue;
                if (rail_drawing_) {
                    // Kara #graph key diamonds: channel color with #0F1012 rim, white when chosen.
                    key_circle(draw, p, s, GetColorU32(curve_color(curve_rgb)), active);
                } else {
                    const float r = (active ? 4.f : 3.f) * s;
                    const ImVec2 diamond[]{ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                                           ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
                    draw->AddConvexPolyFilled(diamond, 4,
                                              active ? GetColorU32(curve_color(ui::TEXT))
                                                     : GetColorU32(curve_color(ui::FIELD)));
                    draw->AddPolyline(diamond, 4, GetColorU32(curve_color(curve_rgb)),
                                      ImDrawFlags_Closed, s);
                }
                const float distance = std::sqrt((io.MousePos.x - p.x) * (io.MousePos.x - p.x) +
                                                 (io.MousePos.y - p.y) * (io.MousePos.y - p.y));
                if (hovered && distance < nearest) {
                    nearest = distance;
                    hit = index;
                }
            }
            bool handle_hovered = false;
            int handle_hit = -1;
            float handle_best = 12 * s;
            double handle_times[2]{};
            // Both of the selected key's handles: its left (arrival) handle
            // and its right (departure) handle, each wherever a neighbour exists.
            // The classic panel's XYZ slope handles; the rail draws the After
            // Effects Bezier ease handles below instead.
            const bool handles =
                !rail_drawing_ && selected && free_key && channel < 3 && graph->smooth_position();
            if (handles) {
                const auto& key = graph->graph_keys()[state.selected_camera];
                const double held_offset =
                    camera_pending.active && camera_pending.kind == 1 &&
                            camera_pending.index == state.selected_camera &&
                            camera_pending.axis == channel
                        ? camera_pending.value - camera_pending.original
                        : 0.0;
                const auto point = screen(key.time, key.pose[channel] + held_offset);
                auto slopes = key.tangents[channel];
                if (camera_pending.active && camera_pending.kind == 2 &&
                    camera_pending.index == state.selected_camera &&
                    camera_pending.axis == channel) {
                    slopes.incoming = camera_pending.incoming;
                    slopes.outgoing = camera_pending.outgoing;
                }
                const double pixels_per_second = (time_right - time_left) / view_span;
                const double pixels_per_unit = (b.y - a.y) / (scale.high - scale.low);
                const bool active = tangent_dragging_ && tangent_axis_ == channel;
                if (active) {
                    double value =
                        tangent_original_[tangent_side_] +
                        (tangent_mouse_y_ - io.MousePos.y) * tangent_units_per_pixel_ / tangent_dt_;
                    if (rail_drawing_ && std::isfinite(value)) {
                        // Snap (6 px at the tip) to Linear, the secant slope
                        // to the neighbour, or back to where the drag began.
                        const auto& keys = graph->graph_keys();
                        const std::size_t i = state.selected_camera;
                        const std::size_t j = tangent_side_ ? i + 1 : i - 1;
                        double targets[2]{tangent_original_[tangent_side_],
                                          tangent_original_[tangent_side_]};
                        if (j < keys.size() && std::abs(keys[j].time - keys[i].time) > 1e-9)
                            targets[0] = (keys[j].pose[channel] - keys[i].pose[channel]) /
                                         (keys[j].time - keys[i].time);
                        double best = 6 * s;
                        for (const double target : targets) {
                            const double gap = std::abs((value - target) * tangent_dt_ *
                                                        pixels_per_unit);
                            if (std::isfinite(gap) && gap < best) {
                                best = gap;
                                value = target;
                            }
                        }
                    }
                    if (std::isfinite(value)) {
                        tangent_draft_[tangent_side_] = value;
                        if (tangent_mode_ == 2)
                            tangent_draft_[1 - tangent_side_] = value;
                    }
                }
                for (unsigned side = 0; side < 2; ++side) {
                    if ((!side && !state.selected_camera) ||
                        (side && state.selected_camera + 1 >= graph->graph_keys().size()))
                        continue;
                    if (point.x < a.x || point.x > b.x || point.y < a.y + 7 * s ||
                        point.y > b.y - 7 * s)
                        continue;
                    const double slope = active ? tangent_draft_[side]
                                         : side ? slopes.outgoing
                                                : slopes.incoming;
                    const double direction = side ? 1. : -1.;
                    const auto& neighbor = graph->graph_keys()[side ? state.selected_camera + 1
                                                                    : state.selected_camera - 1];
                    const double raw_x =
                        std::abs(neighbor.time - key.time) * pixels_per_second / 3.;
                    const double ratio = slope * (pixels_per_unit / pixels_per_second);
                    const double norm = std::hypot(1., ratio);
                    if (!std::isfinite(norm))
                        continue;
                    const double length = std::clamp(raw_x * norm, 28. * s, 56. * s);
                    double dx = direction * length / norm,
                           dy = -direction * length * (ratio / norm);
                    double fraction = 1;
                    if (dx > 0)
                        fraction = std::min(fraction, (b.x - 7 * s - point.x) / dx);
                    else if (dx < 0)
                        fraction = std::min(fraction, (a.x + 7 * s - point.x) / dx);
                    if (dy > 0)
                        fraction = std::min(fraction, (b.y - 7 * s - point.y) / dy);
                    else if (dy < 0)
                        fraction = std::min(fraction, (a.y + 7 * s - point.y) / dy);
                    if (fraction <= 0)
                        continue;
                    dx *= fraction;
                    dy *= fraction;
                    double dt = dx / pixels_per_second;
                    if (active && side == tangent_side_) {
                        dt = tangent_dt_;
                        dx = dt * pixels_per_second;
                        dy = -slope * dt * pixels_per_unit;
                    }
                    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dt) || dt == 0 ||
                        (!active && std::hypot(dx, dy) < 18 * s))
                        continue;
                    ImVec2 tip(point.x + float(dx), point.y + float(dy));
                    bool crowded = false;
                    if (!active)
                        for (unsigned index = 0; index < graph->graph_keys().size(); ++index) {
                            if (index == state.selected_camera)
                                continue;
                            const auto other = screen(graph->graph_keys()[index].time,
                                                      graph->graph_keys()[index].pose[channel]);
                            if (std::hypot(tip.x - other.x, tip.y - other.y) < 21 * s) {
                                crowded = true;
                                break;
                            }
                        }
                    if (crowded)
                        continue;
                    tip.y = std::clamp(tip.y, a.y + 4 * s, b.y - 4 * s);
                    tangent_points_[side] = tip;
                    handle_times[side] = dt;
                    const auto arm = GetColorU32(curve_color(channel_color(channel), .55f));
                    draw->AddLine(point, tip, arm, s);
                    if (rail_drawing_) {
                        // After Effects-style gold handle diamonds.
                        const float r = 4 * s;
                        draw->AddQuadFilled(ImVec2(tip.x, tip.y - r), ImVec2(tip.x + r, tip.y),
                                            ImVec2(tip.x, tip.y + r), ImVec2(tip.x - r, tip.y),
                                            GetColorU32(kEaseGold));
                    } else
                        draw->AddCircleFilled(tip, 3 * s,
                                              GetColorU32(curve_color(channel_color(channel))),
                                              12);
                    if (hovered) {
                        const float d = std::hypot(io.MousePos.x - tip.x, io.MousePos.y - tip.y);
                        if (d < handle_best) {
                            handle_best = d;
                            handle_hit = int(side);
                        }
                    }
                }
                if (handle_hit >= 0 && !curve_editing()) {
                    hit = ~0u;
                    handle_hovered = true;
                    SetMouseCursor(ImGuiMouseCursor_Hand);
                    curve_tooltip(
                        s, handle_hit ? "Departure handle" : "Arrival handle", nullptr,
                        "Drag vertically to change the slope.\nRight-click cancels the adjustment.");
                    // A committed edit still travelling finishes before the next
                    // starts (its request carries the revision it was made on).
                    if (IsMouseClicked(ImGuiMouseButton_Left) && editable && !right_cancelled &&
                        !camera_pending.active) {
                        start_tangent(channel, unsigned(handle_hit), true);
                        tangent_dt_ = handle_times[handle_hit];
                        tangent_units_per_pixel_ =
                            (scale.high - scale.low) / std::max(1.f, b.y - a.y);
                    }
                }
                if (tangent_dragging_ && tangent_axis_ == channel &&
                    IsMouseReleased(ImGuiMouseButton_Left)) {
                    const bool held = commit_tangent();
                    tangent_dragging_ = false;
                    release_preview(held);
                }
            }
            // The rail's After Effects ease handles: gold circles on both
            // sides of the selected key (its left handle shapes the incoming
            // segment, x2 / y2 of the previous key; its right handle the
            // outgoing one, x1 / y1; the first key also shows the partner
            // handle of its segment). x is the share of the segment's time, y
            // its progress to the next key's value; a flat segment uses a
            // signed 48 px span so Easy Ease arms stay horizontal. A drag
            // bends the curve live (drawn above) and sends one SetCameraEase
            // on release; Esc or a right click cancels it.
            if (rail_drawing_) {
                for (auto& point : curve_camera_handle_points_)
                    point = ImVec2();
            }
            if (rail_drawing_ && shown_selected && graph->graph_keys().size() > 1) {
                const auto& gkeys = graph->graph_keys();
                const std::size_t sel = state.selected_camera;
                struct EaseSegment {
                    int from = -1;
                    ImVec2 p0{}, p1{};
                    float dy = 0;
                    bool flat = false;
                };
                auto segment_of = [&](std::size_t from) {
                    EaseSegment g;
                    g.from = int(from);
                    g.p0 = screen(gkeys[from].time,
                                  gkeys[from].pose[channel] +
                                      live_key_delta(unsigned(from), channel));
                    g.p1 = screen(gkeys[from + 1].time,
                                  gkeys[from + 1].pose[channel] +
                                      live_key_delta(unsigned(from + 1), channel));
                    const float flat_span = std::clamp((b.y - a.y) * .35f, 48.f * s, 180.f * s);
                    g.flat = std::abs(g.p1.y - g.p0.y) < 24 * s;
                    g.dy = g.flat ? ((g.p0.y - a.y < flat_span + 16 * s) ? flat_span : -flat_span)
                                  : g.p1.y - g.p0.y;
                    return g;
                };
                auto handle_screen = [&](const EaseSegment& g, int idx, double hx, double hy) {
                    const float px = g.p0.x + float(hx) * (g.p1.x - g.p0.x);
                    const float py = !g.flat   ? g.p0.y + float(hy) * g.dy
                                     : idx == 0 ? g.p0.y + float(hy) * g.dy
                                                : g.p1.y + (1.f - float(hy)) * g.dy;
                    return ImVec2(px, py);
                };
                auto segment_handles = [&](std::size_t from, double* h) {
                    if (ease_drag.active && ease_drag.segment == int(from)) {
                        std::copy(ease_drag.handles, ease_drag.handles + 4, h);
                        return;
                    }
                    // No authored ease on a two-key shot: the segment plays
                    // linearly, so its handles read Linear until edited.
                    const std::uint32_t word = ease_word(*graph, from);
                    const CameraEase shown = word == 0 && gkeys.size() == 2
                                                 ? camera_ease_preset(0)
                                                 : camera_ease_shown(word);
                    h[0] = shown.x1;
                    h[1] = shown.y1;
                    h[2] = shown.x2;
                    h[3] = shown.y2;
                };
                auto stepped = [&](std::size_t from) {
                    return !(ease_drag.active && ease_drag.segment == int(from)) &&
                           ease_word(*graph, from) == (kCameraEasePreset | 2u);
                };
                auto unchanged_axis = [&](std::size_t from) {
                    return std::abs(gkeys[from + 1].pose[channel] - gkeys[from].pose[channel]) <=
                           1e-4;
                };
                struct ShownHandle {
                    int slot = 0, handle = 0;
                    EaseSegment g;
                };
                ShownHandle shown_handles[3];
                int shown_count = 0;
                if (sel + 1 < gkeys.size() && !stepped(sel) && !unchanged_axis(sel)) {
                    const EaseSegment g = segment_of(sel);
                    if (g.p1.x - g.p0.x >= 12 * s) {
                        shown_handles[shown_count++] = {0, 0, g};
                        if (sel == 0)
                            shown_handles[shown_count++] = {1, 1, g};
                    }
                }
                if (sel > 0 && sel < gkeys.size() && !stepped(sel - 1) && !unchanged_axis(sel - 1)) {
                    const EaseSegment g = segment_of(sel - 1);
                    if (g.p1.x - g.p0.x >= 12 * s) {
                        shown_handles[shown_count++] = {2, 1, g};
                        if (sel + 1 == gkeys.size())
                            shown_handles[shown_count++] = {0, 0, g};
                    }
                }
                int ease_hit = -1, drag_shown = -1;
                float ease_best = 12 * s;
                ImVec2 shown_points[3]{}, shown_anchors[3]{};
                for (int i = 0; i < shown_count; ++i) {
                    const auto& sh = shown_handles[i];
                    double h[4];
                    segment_handles(std::size_t(sh.g.from), h);
                    shown_anchors[i] = sh.handle == 0 ? sh.g.p0 : sh.g.p1;
                    const ImVec2 raw_point =
                        handle_screen(sh.g, sh.handle, h[sh.handle * 2], h[sh.handle * 2 + 1]);
                    const ImVec2 handle_lo(origin.x + 6 * s, graph_top + 6 * s);
                    const ImVec2 handle_hi(origin.x + extent.x - 6 * s, origin.y + extent.y - 6 * s);
                    shown_points[i] = clamp_handle_to_rect(shown_anchors[i], raw_point, handle_lo, handle_hi);
                    curve_camera_handle_points_[sh.slot] = shown_points[i];
                    if (ease_drag.active && ease_drag.slot == sh.slot)
                        drag_shown = i;
                    if (hovered && !ease_drag.active && !curve_editing()) {
                        const float dist = std::hypot(io.MousePos.x - shown_points[i].x,
                                                      io.MousePos.y - shown_points[i].y);
                        if (dist < ease_best) {
                            ease_best = dist;
                            ease_hit = i;
                        }
                    }
                }
                // Kara #graph handle arms (#8B8B93) and hollow silver circles.
                draw->PopClipRect();
                draw->PushClipRect(ImVec2(origin.x, graph_top), ImVec2(origin.x + extent.x, origin.y + extent.y), true);
                for (int i = 0; i < shown_count; ++i) {
                    const bool grabbed = drag_shown == i;
                    const bool hot = grabbed || ease_hit == i;
                    const ImU32 arm = hot ? IM_COL32(212, 212, 216, 255)
                                          : IM_COL32(139, 139, 147, 255);
                    draw->AddLine(shown_anchors[i], shown_points[i], arm, s);
                    handle_dot(draw, shown_points[i], shown_anchors[i], s, hot, grabbed);
                }
                draw->PopClipRect();
                draw->PushClipRect(a, b, true);
                if (ease_hit >= 0) {
                    hit = ~0u;
                    handle_hovered = true;
                    SetMouseCursor(ImGuiMouseCursor_Hand);
                    const auto& hit_sh = shown_handles[ease_hit];
                    const int slot = hit_sh.slot;
                    curve_tooltip(s,
                                  slot == 2 ? "Ease into this key"
                                  : slot == 0
                                      ? (hit_sh.g.from == int(sel) ? "Ease out of this key"
                                                                   : "Ease out of the previous key")
                                      : "Ease into the next key",
                                  nullptr,
                                  "Drag in any direction to shape the segment's Bezier ease\n"
                                  "(position, rotation and framing; snaps to Linear and Easy "
                                  "Ease).\nEsc or right-click cancels.");
                    if (IsMouseClicked(ImGuiMouseButton_Left) && editable && !right_cancelled) {
                        const auto& sh = shown_handles[ease_hit];
                        ease_drag = {};
                        segment_handles(std::size_t(sh.g.from), ease_drag.handles);
                        ease_drag.original = ease_word(*graph, std::size_t(sh.g.from));
                        ease_drag.active = true;
                        ease_drag.segment = sh.g.from;
                        ease_drag.handle = sh.handle;
                        ease_drag.slot = sh.slot;
                        drag_shown = ease_hit;
                    }
                }
                if (ease_drag.active && drag_shown < 0)
                    ease_drag = {};
                if (ease_drag.active && drag_shown >= 0) {
                    const EaseSegment g = shown_handles[drag_shown].g;
                    if (IsMouseClicked(ImGuiMouseButton_Right) ||
                        IsKeyPressed(ImGuiKey_Escape, false)) {
                        ease_drag = {};
                    } else {
                        const float span_x = std::max(1.f, g.p1.x - g.p0.x);
                        double hx = std::clamp(double((io.MousePos.x - g.p0.x) / span_x), 0.0, 1.0);
                        const double raw_hy = !g.flat ? (io.MousePos.y - g.p0.y) / g.dy
                                              : ease_drag.handle == 0
                                                  ? (io.MousePos.y - g.p0.y) / g.dy
                                                  : 1.0 - (io.MousePos.y - g.p1.y) / g.dy;
                        double hy = std::clamp(raw_hy, -0.5, 1.5);
                        // Snap to the Linear and Easy Ease handle points (6 px).
                        const double third = ease_drag.handle == 0 ? 1.0 / 3 : 2.0 / 3;
                        const double snaps[2][2]{{third, third},
                                                 {third, ease_drag.handle == 0 ? 0.0 : 1.0}};
                        for (const auto& snap : snaps) {
                            const ImVec2 at = handle_screen(g, ease_drag.handle, snap[0], snap[1]);
                            if (std::hypot(io.MousePos.x - at.x, io.MousePos.y - at.y) < 6 * s) {
                                hx = snap[0];
                                hy = snap[1];
                            }
                        }
                        ease_drag.handles[ease_drag.handle * 2] = hx;
                        ease_drag.handles[ease_drag.handle * 2 + 1] = hy;
                        if (IsMouseReleased(ImGuiMouseButton_Left)) {
                            const double* h = ease_drag.handles;
                            std::uint32_t word = camera_ease_word(h[0], h[1], h[2], h[3]);
                            // Back on a preset: the preset itself, no handles.
                            const int choice = ease_choice(word);
                            if (choice >= 0)
                                word = kCameraEasePreset | unsigned(choice);
                            const unsigned segment = unsigned(ease_drag.segment);
                            const bool unauthored_linear =
                                ease_drag.original == 0 && gkeys.size() == 2 && choice == 0;
                            const bool changed = word != ease_drag.original && !unauthored_linear &&
                                                 !(ease_drag.original &&
                                                   ease_choice(ease_drag.original) == choice &&
                                                   choice >= 0);
                            ease_drag = {};
                            if (changed)
                                send_ease(segment, word);
                        } else if (!IsMouseDown(ImGuiMouseButton_Left)) {
                            ease_drag = {};
                        }
                    }
                }
            }
            if (hit != ~0u && !curve_editing() && !ease_drag.active) {
                const auto& key = graph->graph_keys()[hit];
                char title[64], value[96];
                std::snprintf(title, sizeof(title), "Camera %02u | %.3f s", hit + 1, key.time);
                std::snprintf(value, sizeof(value), "%s: %.12g %s", channels[channel],
                              key.authored_pose[channel],
                              channel < 3   ? "units"
                              : channel < 6 ? "deg"
                                            : "ratio");
                curve_tooltip(
                    s, title, value,
                    key.source ? "Attached camera: edit attachment offsets."
                    : hit == state.selected_camera
                        ? "Drag vertically to adjust.\nAlt: align with a nearby camera value.\nRight-click: cancel the adjustment."
                        : "Click to select this camera.\nSelection keeps the replay in place.");
                if (IsMouseClicked(ImGuiMouseButton_Left) && can_select && !right_cancelled) {
                    const bool was_selected = (hit == state.selected_camera);
                    if (!was_selected) {
                        request_curve(EditorAction::SelectCurveCamera, *graph, hit);
                        lite_shot_time_ = float(key.time);
                    }
                    if ((was_selected || rail_drawing_) && editable && !curve_editing() &&
                        key.source == 0 && std::abs(key.authored_pose[channel]) <= 1e8) {
                        if (camera_pending.active && camera_pending.kind == 1)
                            camera_pending = {};
                        position_graph_dragging_ = true;
                        position_graph_escape_ = false;
                        position_graph_axis_ = int(channel);
                        position_graph_revision_ = list.revision;
                        position_graph_index_ = hit;
                        position_graph_time_ = key.time;
                        position_graph_original_ = position_graph_draft_ =
                            key.authored_pose[channel];
                        position_graph_mouse_y_ = io.MousePos.y;
                        position_graph_units_per_pixel_ =
                            float((scale.high - scale.low) / std::max(1.f, b.y - a.y));
                        curve_edit_session_ = graph->session_id();
                        start_curve_preview(*graph, hit, channel);
                    }
                }
            } else if (rail_drawing_ && sibling_hit_ch != ~0u && sibling_hit_key != ~0u &&
                       !curve_editing() && !ease_drag.active && !handle_hovered) {
                const auto& key = graph->graph_keys()[sibling_hit_key];
                char title[64], value[96];
                std::snprintf(title, sizeof(title), "Camera %02u | %.3f s", sibling_hit_key + 1,
                              key.time);
                std::snprintf(value, sizeof(value), "%s: %.12g %s", channels[sibling_hit_ch],
                              key.authored_pose[sibling_hit_ch],
                              sibling_hit_ch < 3 ? "units" : "deg");
                curve_tooltip(s, title, value, "Click to switch to this channel and select key.");
                if (IsMouseClicked(ImGuiMouseButton_Left) && can_select && !right_cancelled) {
                    curve_axes_[group] = int(sibling_hit_ch);
                    if (sibling_hit_key != state.selected_camera) {
                        request_curve(EditorAction::SelectCurveCamera, *graph, sibling_hit_key);
                        lite_shot_time_ = float(key.time);
                    }
                }
            }
            if (position_graph_dragging_ && position_graph_axis_ == int(channel)) {
                const auto& key = graph->graph_keys()[position_graph_index_];
                const double displayed =
                    key.pose[channel] + position_graph_draft_ - position_graph_original_;
                const auto draft = screen(position_graph_time_, displayed);
                curve_draft_outside_ = draft.y < a.y || draft.y > b.y;
                curve_draft_point_ = ImVec2(draft.x, std::clamp(draft.y, a.y + 8 * s, b.y - 8 * s));
                const auto color = GetColorU32(curve_color(curve_rgb));
                if (curve_snapped_neighbor_ >= 0 && draft.y >= a.y && draft.y <= b.y)
                    draw->AddLine(ImVec2(a.x, draft.y), ImVec2(b.x, draft.y),
                                  GetColorU32(curve_color(curve_rgb, .45f)), s);
                if (!rail_drawing_ || curve_draft_outside_)
                    draw->AddCircle(curve_draft_point_, 6 * s, color, 16, 2 * s);
                if (curve_draft_outside_) {
                    const float direction = draft.y < a.y ? -1.f : 1.f;
                    const float edge = direction < 0 ? a.y : b.y;
                    draw->AddTriangleFilled(ImVec2(draft.x, edge - direction * s),
                                            ImVec2(draft.x - 4 * s, edge - direction * 7 * s),
                                            ImVec2(draft.x + 4 * s, edge - direction * 7 * s),
                                            color);
                }
                if (IsMouseReleased(ImGuiMouseButton_Left)) {
                    bool held = false;
                    if (position_graph_draft_ != position_graph_original_ &&
                        request_curve(EditorAction::SetCameraCurveValue, *graph,
                                      position_graph_index_, channel, position_graph_draft_)) {
                        auto* pending = hold_camera(1, position_graph_index_, channel);
                        pending->value = position_graph_draft_;
                        pending->original = position_graph_original_;
                        held = true;
                    }
                    position_graph_dragging_ = false;
                    release_preview(held);
                }
            }
            draw->PopClipRect();
            if (hovered && !curve_editing() && !curve_camera_ease_drag_.active && !right_cancelled) {
                // A double-click on the value or time ruler fits the view.
                if (rail_drawing_ && IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                    (rail_single ? io.MousePos.y < graph_top
                                 : io.MousePos.x < a.x || io.MousePos.y > b.y)) {
                    if (curve_scrubbing_) {
                        curve_scrubbing_ = false;
                        scene_sandbox_runtime::clear_anim_scrub();
                    }
                    frame_all();
                } else if (rail_drawing_ && !curve_scrubbing_ && hit == ~0u && !handle_hovered &&
                           !state.playing && !state.attach_preview && !locked) {
                    const bool on_ruler =
                        (rail_single ? io.MousePos.y < origin.y + 20 * s : io.MousePos.y > b.y) &&
                        io.MousePos.x >= a.x && io.MousePos.x <= b.x;
                    const bool on_playhead = playhead_x >= a.x && playhead_x <= b.x &&
                                             std::abs(io.MousePos.x - playhead_x) <= 9 * s &&
                                             io.MousePos.y >= (rail_single ? origin.y : a.y - 4 * s) && io.MousePos.y <= b.y;
                    if (on_ruler || on_playhead)
                        SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (IsMouseClicked(ImGuiMouseButton_Left) &&
                        !IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                        (on_ruler || on_playhead)) {
                        curve_scrub_origin_ = lite_shot_time_;
                        curve_scrubbing_ = true;
                        if (scene_sandbox_runtime::anim_clock().playing)
                            scene_sandbox_runtime::set_anim_playing(false);
                        if (state.camera_count > 0 && (state.stage || state.paused))
                            editor_set_anim_camera_lock(true);
                    }
                }
                if (io.MouseWheel != 0) {
                    const double fraction = std::clamp(
                        double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)),
                        0., 1.);
                    const double anchor = frame_start + view_span * fraction;
                    const double next = std::clamp(view_span * std::pow(.8, io.MouseWheel),
                                                   std::min(.01, shot_span), shot_span);
                    curve_view_start_ = std::clamp(anchor - next * fraction, shot_start,
                                                   std::max(shot_start, shot_end - next));
                    curve_view_end_ = curve_view_start_ + next;
                }
                if (IsMouseClicked(ImGuiMouseButton_Right)) {
                    curve_panning_ = true;
                    curve_pan_mouse_ = io.MousePos.x;
                    curve_pan_start_ = curve_view_start_;
                    curve_pan_end_ = curve_view_end_;
                }
            }
            if (curve_scrubbing_) {
                SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
                    lite_shot_time_ = curve_scrub_origin_;
                    curve_scrubbing_ = false;
                    scene_sandbox_runtime::clear_anim_scrub();
                } else {
                    const double fraction = std::clamp(
                        double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)),
                        0., 1.);
                    const double t = std::clamp(frame_start + view_span * fraction, shot_start,
                                                std::max(shot_start, shot_end));
                    lite_shot_time_ = float(t);
                    const auto anim_tl = editor_scene_anim_snapshot();
                    const double anim_t =
                        anim_tl ? std::clamp(t, 0.0, double(anim_tl->duration)) : 0.0;
                    if (anim_tl)
                        scene_sandbox_runtime::set_anim_scrub(anim_t);
                    if (IsMouseReleased(ImGuiMouseButton_Left) ||
                        !IsMouseDown(ImGuiMouseButton_Left)) {
                        curve_scrubbing_ = false;
                        lite_shot_playhead_ = state.playhead;
                        if (anim_tl) {
                            scene_sandbox_runtime::clear_anim_scrub();
                            CameraPose p{};
                            p[0] = 1;
                            p[1] = anim_t;
                            editor_enqueue(EditorAction::SceneAnimTimeline, 0, &p);
                        }
                        if (!state.stage && state.ready && !state.busy && !locked &&
                            !state.playing && !state.attach_preview)
                            editor_enqueue(EditorAction::SeekShot, t);
                    }
                }
            }
            if (curve_panning_ && IsMouseDown(ImGuiMouseButton_Right)) {
                const double width = curve_pan_end_ - curve_pan_start_;
                const double delta = (curve_pan_mouse_ - io.MousePos.x) * width /
                                     std::max(1.f, time_right - time_left);
                curve_view_start_ = std::clamp(curve_pan_start_ + delta, shot_start,
                                               std::max(shot_start, shot_end - width));
                curve_view_end_ = curve_view_start_ + width;
            }
            if (!IsMouseDown(ImGuiMouseButton_Right))
                curve_panning_ = false;
            PopID();
        }
    }
    EndChild();
    PopStyleVar();
    if (editable && curve_editing() && curve_preview_token_ &&
        GetTime() - curve_preview_sent_at_ >= .1) {
        CameraPose request = curve_preview_anchor_;
        const bool tangent = tangent_dragging_ || tangent_value_editing_;
        if (tangent) {
            request[1] = tangent_draft_[0];
            request[2] = tangent_draft_[1];
        } else {
            request[1] = position_graph_axis_;
            request[2] = position_graph_draft_;
        }
        const double target = tangent ? tangent_index_ * 12 + tangent_axis_ * 4 + tangent_mode_
                                      : position_graph_index_;
        if (editor_enqueue(tangent ? EditorAction::PreviewCameraPositionTangents
                                   : EditorAction::PreviewCameraCurveValue,
                           target, &request))
            curve_preview_sent_at_ = GetTime();
    }
    const bool outside_range =
        selected &&
        std::abs(
            graph->graph_keys()[state.selected_camera].authored_pose[curve_axes_[curve_group_]]) >
            1e8;
    char snap_hint[96]{};
    if (curve_snapped_neighbor_ >= 0)
        std::snprintf(snap_hint, sizeof(snap_hint),
                      "Aligned: Camera %02u | Release applies | Right-click cancels",
                      curve_snapped_neighbor_ + 1);
    const char* reason =
        tangent_dragging_        ? "Release applies slope | Right-click cancels"
        : tangent_value_editing_ ? "Finish editing slope to apply | Right-click cancels"
        : position_graph_dragging_ && curve_draft_outside_
            ? "Release to apply and reveal key | Right-click cancels"
        : position_graph_dragging_ && curve_snapped_neighbor_ >= 0 ? snap_hint
        : position_graph_dragging_ ? "Release to apply | Alt aligns | Right-click cancels"
        : position_value_editing_  ? "Finish editing to apply | Right-click cancels"
        : locked                   ? "Finish recording to edit curves"
        : selected && !free_key    ? "Attached camera | edit attachment offsets"
        : outside_range            ? "Value exceeds editor range | Existing authoring is preserved"
        : !state.paused || state.playing ? "Pause playback to edit curves"
        : curve_show_before_ && curve_before_
            ? "Solid: Current | Dashed: Original | Wheel: zoom | Right-drag: pan"
        : rail_drawing_
            ? (curve_fullscreen_
                   ? "Drag keys: value | Drag handles: ease | F9 Easy Ease | Wheel zooms | "
                     "Right-drag pans | Shift+` / Esc restore"
                   : "Drag keys: value | Drag handles: ease | F9 Easy Ease | Wheel zooms | "
                     "Right-drag pans | Shift+` expand")
            : "Drag vertically | Alt aligns | Wheel zooms | Right-drag pans";
    if (rail_drawing_) {
        const std::uint64_t pmask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
        if (rail_part_visible(pmask, kPartPreview) && showing) {
            const auto& gkeys = shown_graph->graph_keys();
            std::vector<double> times;
            times.reserve(gkeys.size());
            for (const auto& key : gkeys)
                times.push_back(key.time);
            const double d0 = gkeys.front().time;
            const double d1 = std::max(d0 + 1e-3, gkeys.back().time);
            const ImRect strip =
                curve_strip(GetWindowDrawList(), rail_card, d0, d1, curve_view_start_,
                            curve_view_end_, lite_shot_time_, times.data(), int(times.size()));
            bool fit = false;
            if (!curve_editing() && !curve_scrubbing_)
                curve_strip_input("##curve-preview", strip, s, d0, d1, &curve_view_start_,
                                  &curve_view_end_, std::min(.01, d1 - d0), &fit);
            if (fit)
                frame_all();
        }
        // Only a blocking state reads in the graph; the how-to lines are in the (i) card.
        const char* rail_reason = locked ? "Finish recording to edit curves"
                                  : selected && !free_key
                                      ? "Attached camera: edit its attachment offsets"
                                  : outside_range
                                      ? "This value is beyond the editor's range; its authoring is kept"
                                  : !state.paused || state.playing ? "Pause playback to edit curves"
                                                                   : nullptr;
        (void)reason;
        draw_curve_rail_footer(state, list, rail_reason, can_select, matching, locked);
    } else {
        const bool ordinary_hint = !curve_editing() && !locked && (!selected || free_key) &&
                                   !outside_range && state.paused && !state.playing;
        const char* display_reason =
            compact_header && ordinary_hint && curve_show_before_ && curve_before_
                ? "Solid: Current | Dashed: Original | Wheel: zoom | Right-drag: pan"
                : reason;
        if (footer_camera_context)
            TextDisabled("%s | %s", camera_context, display_reason);
        else
            TextDisabled("%s", display_reason);
        if (compact_header && IsItemHovered())
            rail_kit::ShowTooltip(reason);
        const float footer_y = GetWindowContentRegionMax().y - row_gap - transport_height;
        SetCursorPosY(std::max(GetCursorPosY(), footer_y));
        Separator();
        BeginDisabled(!state.ready || state.busy || locked);
        BeginDisabled(state.camera_count < 2 || !matching || state.playing || !state.paused ||
                      state.attach_preview || cinematic_preparing_);
        PushStyleColor(ImGuiCol_Button, curve_color(ui::ACCENT));
        PushStyleColor(ImGuiCol_Text, curve_color(ui::ACCENT_INK));
        if (Button("Play cinematic", ImVec2(124 * s, 0))) {
            EditorCinematicStatus previous{};
            if (editor_cinematic_status(previous) &&
                (!cinematic_token_ || std::int32_t(previous.token - cinematic_token_) > 0))
                cinematic_token_ = previous.token;
            if (!++cinematic_token_)
                ++cinematic_token_;
            CameraPose request{};
            request[0] = list.revision;
            if (editor_enqueue(EditorAction::PrepareCinematic, cinematic_token_, &request)) {
                cinematic_revision_ = list.revision;
                cinematic_preparing_ = true;
            }
        }
        PopStyleColor(2);
        EndDisabled();
        SameLine();
        BeginDisabled(state.playing || state.attach_preview || !matching);
        action_button("Seek here", EditorAction::SeekShot, 72 * s, lite_shot_time_);
        EndDisabled();
        SameLine();
        TextDisabled("%.2f / %.2f s", lite_shot_time_, state.duration);
        SameLine();
        BeginDisabled(!matching || !state.paused || state.playing || state.attach_preview ||
                      !(list.flags & 1));
        CameraPose history_request{};
        history_request[0] = list.revision;
        if (Button("Undo"))
            editor_enqueue(EditorAction::UndoShot, 0, &history_request);
        EndDisabled();
        SameLine();
        if (Button("More"))
            OpenPopup("##curve-transport-more");
        if (BeginPopup("##curve-transport-more")) {
            TextUnformatted("Playback and camera");
            Separator();
            BeginDisabled(!state.paused || state.playing || state.attach_preview ||
                          !state.camera_count);
            action_button("< Previous", EditorAction::PreviousView, 100 * s);
            SameLine();
            action_button("Forward >", EditorAction::NextView, 100 * s);
            EndDisabled();
            BeginDisabled(!state.paused || state.playing || state.attach_preview ||
                          !(list.flags & 2));
            if (Button("Redo", ImVec2(100 * s, 0)))
                editor_enqueue(EditorAction::RedoShot, 0, &history_request);
            EndDisabled();
            BeginDisabled(!state.paused || state.playing || state.attach_preview ||
                          !state.manual_active || state.horizontal_fov <= 0);
            TextDisabled("FOV");
            SameLine();
            SetNextItemWidth(100 * s);
            if (!lite_fov_editing_)
                lite_fov_draft_ = float(state.horizontal_fov);
            InputFloat("##lite-fov", &lite_fov_draft_, 0, 0, "%.1f",
                       ImGuiInputTextFlags_AutoSelectAll);
            const bool fov_commit = IsItemDeactivatedAfterEdit();
            lite_fov_editing_ = IsItemActive();
            if (fov_commit) {
                const double factor = lite_fov_factor(state.horizontal_fov, lite_fov_draft_);
                if (std::isfinite(factor))
                    editor_request_framing_factor(factor);
            }
            EndDisabled();
            TextDisabled("Replay ticks, players and kills remain in Replay.");
            EndPopup();
        }
        if (!narrow)
            SameLine(std::max(GetCursorPosX(), GetWindowContentRegionMax().x - right_transport -
                                                   (show_speed_label ? speed_label : 0)));
        if (show_speed_label) {
            TextDisabled("Speed");
            SameLine();
        }
        SetNextItemWidth(speed_width);
        if (BeginCombo("##curve-speed", speed, ImGuiComboFlags_HeightSmall)) {
            for (double value : {.05, .1, .25, .5, 1., 2., 4.}) {
                char label[20];
                std::snprintf(label, sizeof(label), "%gx", value);
                if (Selectable(label, std::abs(state.playback_speed - value) < .0001))
                    editor_enqueue(EditorAction::SetPlaybackSpeed, value);
            }
            EndCombo();
        }
        if (!show_speed_label && IsItemHovered())
            rail_kit::ShowTooltip("Playback speed");
        SameLine();
        const auto now_ms = GetTickCount64();
        if (state.pause_after_capture == pause_capture_pending_value_ ||
            now_ms >= pause_capture_pending_until_)
            pause_capture_pending_until_ = 0;
        bool pause_after =
            pause_capture_pending_until_ ? pause_capture_pending_value_ : state.pause_after_capture;
        if (Checkbox("Pause after capture", &pause_after) &&
            editor_enqueue(EditorAction::SetPauseAfterCapture, pause_after ? 1 : 0)) {
            pause_capture_pending_value_ = pause_after;
            pause_capture_pending_until_ = now_ms + 1000;
        }
        SameLine();
        action_button(state.paused ? "Resume" : "Pause", EditorAction::PlayPause, 74 * s);
        EndDisabled();
        EditorCinematicStatus preparation{};
        const bool have_preparation = editor_cinematic_status(preparation) &&
                                      preparation.token == cinematic_token_ &&
                                      preparation.revision == cinematic_revision_;
        if (cinematic_preparing_) {
            if (!matching || list.revision != cinematic_revision_ ||
                IsKeyPressed(ImGuiKey_Escape, false))
                cinematic_preparing_ = false;
            else if (have_preparation) {
                if (preparation.state == 3)
                    cinematic_preparing_ = false;
                else if (preparation.state == 2 && state.ready && !state.busy && state.paused &&
                         !state.playing && !state.attach_preview && !locked &&
                         state.camera_count >= 2 && editor_enqueue(EditorAction::PlayPath, 0))
                    cinematic_preparing_ = false;
            }
        }
    }
}
// The rail Curves card's shared rows, for every graph source: the top row's transport, speed and
// time readout, and the bottom row (Camera, Seek here, undo / redo, FOV, Pause after capture and
// Play cinematic). The source's own Ease bar sits between Seek here and undo (g_curve_nav).
void OverlayPanel::draw_curve_rail_footer(const EditorSnapshot& state,
                                          const EditorCameraList& list, const char* reason,
                                          bool can_select, bool matching, bool locked) {
    using namespace ImGui;
    const float s = panel_scale;
    namespace k = rail_kit;
    namespace t = rail_theme;
    namespace f = rail_fields;
    auto& d = *rail_design_;
    const CurveCard card = curve_card(s);
    auto* dl = GetWindowDrawList();
    const auto stage_tl = editor_scene_anim_snapshot();
    const auto stage_clk = scene_sandbox_runtime::anim_clock();
    const std::uint64_t fmask = d.bar_hidden_mask;
    curve_side_bar(d, card);
    // A blocking state (recording, read-only, playing) reads quietly in the graph; the
    // ordinary how-to lines live in the (i) help card.
    if (reason && *reason) {
        const float tw = k::TextWidth(reason, k::Role::Body);
        const float mid = (kCurvePlotX + card.plot_r) * .5f;
        k::PaintFit(dl, k::Role::Body, reason,
                    card.at(std::max(kCurvePlotX + 8, mid - tw * .5f), card.graph_b - 16 - 12 - 15),
                    15, t::U32(t::text_muted), card.plot_r - kCurvePlotX - 16);
    }
    const auto& io = GetIO();
    const ImGuiID space_owner = GetID("##curve-space");
    const bool space_ready =
        state.ready && !state.busy && !locked && !io.WantTextInput && !curve_editing() &&
        !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_camera_ease_drag_.active && !curve_scrubbing_ && !curve_anim_scrubbing_ &&
        !io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !sandbox_interaction_active() &&
        state.owner != EditorOwner::Flight && !IsMouseDown(ImGuiMouseButton_Right) &&
        !IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const bool space_pressed =
        space_ready && IsKeyPressed(ImGuiKey_Space, ImGuiInputFlags_None, space_owner);
    if (space_ready)
        SetKeyOwner(ImGuiKey_Space, space_owner);

    // Stage mode plays the live timeline + camera path directly in native with zero
    // seek/skip, looping cleanly to the Anim loop distance.
    const bool anim_playing = stage_clk.playing;
    const bool can_stage_play = stage_tl != nullptr && state.ready && !state.busy && !locked &&
                                !state.playing && !state.attach_preview;
    auto toggle_stage_play = [&] {
        if (!can_stage_play)
            return;
        if (anim_playing) {
            scene_sandbox_runtime::set_anim_playing(false);
            CameraPose tp{};
            tp[0] = 1;
            tp[1] = std::clamp(stage_clk.time, 0.0, double(stage_tl->duration));
            d.send(EditorAction::SceneAnimTimeline, 0, &tp);
        } else {
            if (state.camera_count > 0)
                editor_set_anim_camera_lock(true);
            const double play_end = anim::playback_end(*stage_tl);
            const double now_t = stage_clk.running ? stage_clk.time : double(stage_tl->playhead);
            if (now_t >= play_end - 1e-3) {
                CameraPose tp{};
                tp[0] = 1;
                d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
            }
            scene_sandbox_runtime::set_anim_playing(true);
        }
    };
    const bool can_replay_play = state.ready && !state.busy && !locked &&
                                 state.camera_count >= 2 && matching && !state.playing &&
                                 state.paused && !state.attach_preview && !cinematic_preparing_;
    auto trigger_replay_play = [&] {
        if (!can_replay_play)
            return;
        EditorCinematicStatus previous{};
        if (editor_cinematic_status(previous) &&
            (!cinematic_token_ || std::int32_t(previous.token - cinematic_token_) > 0))
            cinematic_token_ = previous.token;
        if (!++cinematic_token_)
            ++cinematic_token_;
        CameraPose p{};
        p[0] = list.revision;
        if (d.send(EditorAction::PrepareCinematic, cinematic_token_, &p)) {
            cinematic_revision_ = list.revision;
            cinematic_preparing_ = true;
        }
    };
    const bool can_stop_replay = state.playing && !locked;

    // ---- Top row: [source] [prev back play fwd next loop] [1x v] 46.39 / 54.00 s ----------
    float tx = kCurveLeft;
    if (rail_part_visible(fmask, kPartCurveSource)) {
        float w = 2;
        for (const char* label : {"Camera", "Move", "Face"})
            w += std::ceil(k::TextWidth(label, k::Role::Body)) + 20.f + 2;
        tx += w + 10;
    }
    {
        const ImVec2 lo = card.at(tx, kCurveTop), hi = card.at(tx + 184, kCurveTop + 34);
        dl->AddRectFilled(lo, hi, t::U32(t::bg_field), 6 * s);
        dl->AddRect(ImVec2(lo.x + (.5f * s - .5f), lo.y + (.5f * s - .5f)), ImVec2(hi.x - (.5f * s - .5f), hi.y - (.5f * s - .5f)),
                    t::U32(t::border_chip), 6 * s, 0, s);
        const bool loop_on = state.stage && stage_tl != nullptr && stage_tl->loop;
        if (loop_on)
            dl->AddRectFilled(card.at(tx + 3 + 5 * 30, kCurveTop + 3),
                              card.at(tx + 3 + 5 * 30 + 28, kCurveTop + 31),
                              t::U32(t::button_default), 4 * s);
        const bool step_off = state.stage || state.playing || state.attach_preview ||
                              !state.ready || state.busy || locked;
        const bool playing_now = state.stage ? anim_playing : !state.paused;
        const bool play_off = state.stage ? !can_stage_play : (!state.ready || state.busy || locked);
        const bool loop_live = state.stage && stage_tl != nullptr && state.ready && !state.busy &&
                               !locked && !state.playing;
        const bool nav_off = g_curve_nav.keys <= 0 || !can_select;
        if (curve_cell("##curve-prev", card, tx + 3, kCurveTop + 3, kGlyphPrev, nav_off,
                       "Previous key"))
            g_curve_nav_request = -1;
        if (curve_cell("##curve-back", card, tx + 33, kCurveTop + 3, kGlyphBack, step_off,
                       "Back 5 ticks \xC2\xB7 Comma"))
            d.send(EditorAction::StepReplayTicks, -5.0);
        if (curve_cell("##curve-play", card, tx + 63, kCurveTop + 3,
                       playing_now ? kGlyphPause : kGlyphPlay, play_off,
                       state.stage ? "Play or pause the Stage timeline" : "Play or pause \xC2\xB7 P",
                       nullptr, true)) {
            if (state.stage)
                toggle_stage_play();
            else
                d.send(EditorAction::PlayPause);
        }
        if (curve_cell("##curve-fwd", card, tx + 93, kCurveTop + 3, kGlyphFwd, step_off,
                       "Forward 5 ticks \xC2\xB7 Period"))
            d.send(EditorAction::StepReplayTicks, 5.0);
        if (curve_cell("##curve-next", card, tx + 123, kCurveTop + 3, kGlyphNext, nav_off,
                       "Next key"))
            g_curve_nav_request = 1;
        if (curve_cell("##curve-loop", card, tx + 153, kCurveTop + 3, kGlyphLoop, !loop_live,
                       !state.stage ? "Loop: the Stage timeline repeats at the Anim loop distance"
                       : loop_on     ? "Loop on: playback repeats at the Anim loop distance"
                                     : "Loop off: playback stops at the Anim loop distance",
                       nullptr, loop_on)) {
            CameraPose tp{};
            tp[0] = 2;
            tp[1] = loop_on ? 0 : 1;
            d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
        }
        tx += 184 + 10;
    }
    if (rail_part_visible(fmask, kPartSpeed)) {
        const double speeds[]{.05, .1, .25, .5, 1, 2, 4};
        const char* labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
        int speed = 4;
        for (int i = 0; i < 7; ++i)
            if (std::abs(speeds[i] - state.playback_speed) < .0001)
                speed = i;
        k::BeginRegion(card.o, card.w);
        k::At(tx, kCurveTop);
        if (k::Dropdown("##curve-speed", &speed, labels, 7, 80,
                        !state.ready || state.busy || locked))
            d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
        k::ItemTooltip("Playback speed");
        tx += 80 + 10;
    }
    if (rail_part_visible(fmask, kPartReadout)) {
        double shown_t = lite_shot_time_, shown_dur = state.duration;
        if (state.stage && stage_tl) {
            shown_t = stage_clk.running ? stage_clk.time : double(stage_tl->playhead);
            shown_dur = curve_source_ == 0 && state.duration > 0.0
                            ? state.duration
                            : double(std::max(stage_tl->duration, 0.1f));
        }
        curve_readout(dl, card, tx + 8, shown_t, shown_dur, g_curve_nav.key, g_curve_nav.keys,
                      g_curve_nav.none);
    }

    // ---- Bottom row ---------------------------------------------------------------------
    const float y = card.bottom_y;
    float bx = kCurveLeft;
    if (rail_part_visible(fmask, kPartCamera)) {
        // [video Camera 4/5 | < >]: the previous / next camera view.
        const ImVec2 lo = card.at(bx, y), hi = card.at(bx + 168, y + 34);
        dl->AddRectFilled(lo, hi, t::U32(t::bg_field), 4 * s);
        dl->AddRect(ImVec2(lo.x + (.5f * s - .5f), lo.y + (.5f * s - .5f)), ImVec2(hi.x - (.5f * s - .5f), hi.y - (.5f * s - .5f)),
                    t::U32(t::border_default), 4 * s, 0, s);
        curve_glyph(dl, card.at(bx + 16, y + 17), s, kGlyphVideo, t::U32(t::text_primary));
        k::PaintText(dl, k::Role::BodyMedium, "Camera", card.at(bx + 29, y + 9.5f), 15,
                     t::U32(t::text_primary));
        char count[24];
        if (state.camera_count)
            std::snprintf(count, sizeof(count), "%u/%u",
                          std::min(state.selected_camera + 1, state.camera_count),
                          state.camera_count);
        else
            std::snprintf(count, sizeof(count), "0/0");
        k::PaintText(dl, k::Role::Body,
                     count, card.at(bx + 29 + k::TextWidth("Camera", k::Role::BodyMedium) + 5, y + 9.5f),
                     15, t::U32(t::text_dim));
        dl->AddRectFilled(card.at(bx + 107, y + 1), card.at(bx + 108, y + 33), t::U32(t::border_default));
        const bool cam_off = !can_select || !state.camera_count;
        if (curve_cell("##curve-cam-prev", card, bx + 110, y + 3, kGlyphBack, cam_off,
                       "Previous camera \xC2\xB7 Page Up"))
            d.send(EditorAction::PreviousView);
        if (curve_cell("##curve-cam-next", card, bx + 138, y + 3, kGlyphFwd, cam_off,
                       "Next camera \xC2\xB7 Page Down"))
            d.send(EditorAction::NextView);
        bx += 168 + 10;
    }
    if (rail_part_visible(fmask, kPartSeek)) {
        const float w = std::ceil(k::TextWidth("Seek here", k::Role::BodyMedium)) + 24;
        if (curve_box("##curve-seek", "Seek here", card, bx, y, w,
                      !state.ready || state.busy || locked || state.playing ||
                          state.attach_preview || !matching,
                      false, nullptr, "See what the path camera sees here"))
            d.send(EditorAction::SeekShot, lite_shot_time_);
        bx += w + 10;
    }
    bx = std::max(bx, g_curve_nav.ease_end);
    CameraPose p{};
    p[0] = list.revision;
    if (rail_part_visible(fmask, kPartCurveUndo)) {
        if (curve_cell("##curve-undo", card, bx + 10, y + 3, kGlyphUndo,
                       !can_select || !(list.flags & 1), "Undo")) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::UndoShot, 0, &p);
        }
        if (curve_cell("##curve-redo", card, bx + 38, y + 3, kGlyphRedo,
                       !can_select || !(list.flags & 2), "Redo")) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::RedoShot, 0, &p);
        }
        bx += 10 + 56;
    }
    {
        // The camera's FOV (0.9.1 kept it under More): the bar's [FOV 90.00 deg] box.
        bx += 10;
        k::BeginRegion(card.o, card.w);
        k::At(bx, y + 9.5f);
        k::Text("FOV", t::text_muted);
        const bool fov_off = !can_select || !state.manual_active || state.horizontal_fov <= 0;
        auto& n = d.number("##lite-fov", state.horizontal_fov);
        k::At(bx + std::ceil(k::TextWidth("FOV", k::Role::Body)) + 10, y);
        auto e = f::DragField("##lite-fov", &n.value, .1, 90, 72, fov_off, 0.0, true, "\xC2\xB0",
                              34);
        n.active = e.active;
        if (e.released && !fov_off) {
            auto factor = lite_fov_factor(state.horizontal_fov, n.value);
            if (std::isfinite(factor))
                editor_request_framing_factor(factor);
        }
        k::ItemTooltip("The camera's horizontal field of view: drag sideways or double-click to "
                       "type.");
    }
    // Right: [ ] Pause after capture   [Play cinematic]
    float rx = card.right;
    if (rail_part_visible(fmask, kPartCine)) {
        const char* label = state.stage ? (anim_playing ? "Stop###curve-stage-play"
                                                        : "Play cinematic###curve-stage-play")
                            : can_stop_replay ? "Stop cinematic###curve-replay-play"
                                              : "Play cinematic###curve-replay-play";
        const float w = std::ceil(k::TextWidth(label, k::Role::BodyMedium)) + 32;
        rx -= w;
        k::BeginRegion(card.o, card.w);
        k::At(rx, y);
        const bool off = state.stage ? !can_stage_play : !(can_stop_replay || can_replay_play);
        if (k::Button(label, w, k::Btn::Primary, off)) {
            if (state.stage)
                toggle_stage_play();
            else if (can_stop_replay) {
                cinematic_preparing_ = false;
                d.send(EditorAction::Stop);
            } else
                trigger_replay_play();
        }
        k::ItemTooltip(state.stage ? (anim_playing
                                          ? "Stop Stage playback at the current playhead (Space)."
                                          : "Play the Stage camera path and animations live "
                                            "(Space). Loops at the Anim loop distance when Loop "
                                            "is on.")
                       : can_stop_replay ? "Stop camera path playback and return to editing (Space)."
                                         : "Play the camera path cinematic (Space).");
        rx -= 15;
    }
    if (!state.stage && rail_part_visible(fmask, kPartPauseAfter)) {
        const float w = 12 + 8 + std::ceil(k::TextWidth("Pause after capture", k::Role::Body));
        rx -= w;
        auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
        bool value = pause.value != 0;
        k::BeginRegion(card.o, card.w);
        k::At(rx, y + 8);
        if (k::Checkbox("Pause after capture", &value) &&
            d.send(EditorAction::SetPauseAfterCapture, value ? 1 : 0)) {
            pause.value = value ? 1 : 0;
            pause.pending_until = GetTime() + 1;
        }
    }
    if (space_pressed) {
        if (state.stage)
            toggle_stage_play();
        else if (state.playing)
            d.send(EditorAction::Stop);
        else if (can_replay_play)
            trigger_replay_play();
        else if (curve_source_ != 0 && stage_tl != nullptr && state.paused &&
                 !state.attach_preview) {
            if (stage_clk.playing) {
                scene_sandbox_runtime::set_anim_playing(false);
                CameraPose tp{};
                tp[0] = 1;
                tp[1] = std::clamp(stage_clk.time, 0.0, double(stage_tl->duration));
                d.send(EditorAction::SceneAnimTimeline, 0, &tp);
            } else {
                const double play_end = anim::playback_end(*stage_tl);
                const double now_t =
                    stage_clk.running ? stage_clk.time : double(stage_tl->playhead);
                if (now_t >= play_end - 1e-3) {
                    CameraPose tp{};
                    tp[0] = 1;
                    d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
                }
                scene_sandbox_runtime::set_anim_playing(true);
            }
        }
    }
    if (!state.stage) {
        EditorCinematicStatus preparation{};
        const bool have_preparation = editor_cinematic_status(preparation) &&
                                      preparation.token == cinematic_token_ &&
                                      preparation.revision == cinematic_revision_;
        if (cinematic_preparing_) {
            if (!matching || list.revision != cinematic_revision_ ||
                IsKeyPressed(ImGuiKey_Escape, false))
                cinematic_preparing_ = false;
            else if (have_preparation) {
                if (preparation.state == 3)
                    cinematic_preparing_ = false;
                else if (preparation.state == 2 && state.ready && !state.busy && state.paused &&
                         !state.playing && !state.attach_preview && !locked &&
                         state.camera_count >= 2 && editor_enqueue(EditorAction::PlayPath, 0))
                    cinematic_preparing_ = false;
            }
        }
    }
    k::BeginRegion(card.o, card.w);
    k::EndRegion();
    g_curve_nav = {};
}

// ----- Curves dock sources: Camera | Move | Face ------------------------------------
namespace {
// Move / Face channel groups (the camera's Position / Rotation / Framing
// counterpart): group pills on row 1, its channel pills on row 2.
struct AnimCurveGroup {
    const char* label;
    unsigned channels[4];
    unsigned count;
    float w;
};
constexpr AnimCurveGroup kMoveCurveGroups[6]{
    {"Position###curve-anim-group-0", {0, 1, 2}, 3, 78},
    {"Rotation###curve-anim-group-1", {3, 4, 5}, 3, 80},
    {"Scale###curve-anim-group-2", {6}, 1, 62},
    {"Light###curve-anim-group-3", {7, 8}, 2, 58},
    {"Color###curve-anim-group-4", {9, 10, 11}, 3, 60},
    {"Beam###curve-anim-group-5", {12, 13, 14}, 3, 60}};
constexpr AnimCurveGroup kFaceCurveGroups[4]{
    {"Eyes###curve-anim-group-0", {1, 5}, 2, 58},
    {"Brows###curve-anim-group-1", {3, 4}, 2, 64},
    {"Mouth###curve-anim-group-2", {2, 6, 7, 8}, 4, 66},
    {"Strength###curve-anim-group-3", {0}, 1, 78}};
constexpr const char* kFaceCurvePills[anim::kFaceCurveChannels]{
    "Strength", "Blink", "Smile", "Brows", "Tilt", "Squint", "Sneer", "Pucker", "Jaw"};

ImVec4 anim_curve_color(bool face, unsigned channel, float alpha = 1.f) {
    if (!face && channel < 3) {
        ImVec4 c = channel == 0 ? rail_theme::curve_x
                   : channel == 1 ? rail_theme::curve_y
                                  : rail_theme::curve_z;
        c.w = alpha;
        return c;
    }
    const unsigned rgb = kAnimCurveColors[channel % 9];
    return ImVec4(float((rgb >> 16) & 255) / 255.f, float((rgb >> 8) & 255) / 255.f,
                  float(rgb & 255) / 255.f, alpha);
}

void format_anim_value(char* out, std::size_t size, bool face, unsigned channel, double value) {
    if (face)
        std::snprintf(out, size, "%.0f", value);
    else if (channel < 3 || channel == 12)
        std::snprintf(out, size, "%.2f", value);
    else if (channel < 6 || channel == 13 || channel == 14)
        std::snprintf(out, size, "%.1f\xC2\xB0", value);
    else if (channel == 6)
        std::snprintf(out, size, "%.3fx", value);
    else
        std::snprintf(out, size, "%.2f", value);
}
} // namespace

void OverlayPanel::draw_curve_source_header(const EditorSnapshot& state) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    (void)state;
    const float s = panel_scale;
    const CurveCard card = curve_card(s);
    // Camera | Move | Face: the prototype's glide segment at the card's top-left; a source
    // without keys on the Scene selection is dimmed. While Camera is active, a quiet gold dot
    // marks Move / Face when the selected object has those curves.
    static const char* const kIds[3]{"Camera###curve-source-0", "Move###curve-source-1",
                                     "Face###curve-source-2"};
    static const char* const kLabels[3]{"Camera", "Move", "Face"};
    const auto anim_timeline = editor_scene_anim_snapshot();
    const auto anim_scene = editor_scene_sandbox_snapshot();
    const unsigned chosen = sandbox_selection();
    const scene_sandbox::Item* sel_item =
        anim_scene && chosen < std::min<unsigned>(anim_scene->count,
                                                  unsigned(scene_sandbox::kMaxItems))
            ? &anim_scene->items[chosen]
            : nullptr;
    const char* sel_name =
        sel_item && sel_item->name[0] ? sel_item->name : "selected object";
    const std::uint64_t hmask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
    auto* dl = ImGui::GetWindowDrawList();
    curve_source_rect_ = ImVec4();
    if (rail_part_visible(hmask, kPartCurveSource)) {
        CurveSegItem items[3];
        for (int source = 0; source < 3; ++source)
            items[source] = {kIds[source], kLabels[source],
                             (curve_sources_mask_ & (1u << source)) == 0, 0};
        ImVec4 rects[3]{};
        int hovered = -1;
        const int picked = curve_seg("##curve-source", card, kCurveLeft, kCurveTop, items, 3,
                                     curve_source_, false, rects, &hovered);
        if (picked >= 0 && picked != curve_source_) {
            cancel_position_graph();
            ImGui::ClearActiveID();
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
            curve_source_ = picked;
        }
        curve_source_rect_ = ImVec4(rects[0].x - 3 * s, rects[0].y - 3 * s, rects[2].z + 3 * s,
                                    rects[2].w + 3 * s);
        for (int source = 1; source < 3; ++source)
            if (!items[source].disabled && curve_source_ == 0)
                dl->AddCircleFilled(ImVec2(rects[source].z - 5.0f * s, rects[source].y + 5.0f * s),
                                    2.5f * s, t::U32(t::key_gold));
        if (hovered == 0) {
            k::ShowTooltip("Camera: the shot camera's position, rotation and framing curves.");
        } else if (hovered > 0 && !items[hovered].disabled) {
            std::size_t key_count = 0;
            if (anim_timeline && sel_item) {
                if (hovered == 1) {
                    for (const auto& m : anim_timeline->moves)
                        if (m.uid == sel_item->uid)
                            ++key_count;
                } else {
                    for (const auto& p : anim_timeline->poses)
                        if (p.uid == sel_item->uid)
                            ++key_count;
                }
            }
            char tip[192];
            std::snprintf(tip, sizeof(tip),
                          hovered == 1
                              ? "Move curves for %s (%zu keys): position, rotation and scale."
                              : "Face curves for %s (%zu keys): face sliders on Pose keys.",
                          sel_name, key_count);
            k::ShowTooltip(tip);
        } else if (hovered > 0) {
            k::ShowTooltip(
                hovered == 1
                    ? "Move: add Move keys on an object in Anim (or right-click a root-motion clip "
                      "-> Bake movement to Move keys), then select it or right-click a key -> Edit "
                      "Move curves."
                    : "Face: add Pose keys on a character in Anim, then select it or right-click "
                      "a Pose key -> Edit Face curves.");
        }
    }
    // The right end of the top row: [Normalize] [Fit] [expand] [info]. Normalize is a pressed
    // box (hidden on the Camera graph's Speed group, whose key tools take its place).
    const bool show_fitx = rail_part_visible(hmask, kPartCurveFit);
    const float norm_right = card.right - 28 - (show_fitx ? 10 + 28 + 6 + 42 + 10 : 10);
    if ((curve_source_ != 0 || curve_group_ != 3) && rail_part_visible(hmask, kPartCurveNorm)) {
        if (curve_box("##curve-normalize", "Normalize", card, norm_right - 84, kCurveTop, 84, false,
                      curve_normalize_, &curve_normalize_rect_,
                      "Give every line the full height, so small moves show too"))
            curve_normalize_ = !curve_normalize_;
    } else {
        curve_normalize_rect_ = ImVec4();
    }
    // Expand / Restore (the whole window) and the help card.
    if (show_fitx) {
        if (curve_cell("##curve-fullscreen", card, card.right - 66, kCurveTop + 3,
                       curve_fullscreen_ ? kGlyphRestore : kGlyphExpand, false,
                       curve_fullscreen_ ? "Back to the dock \xC2\xB7 Shift+` or Esc"
                                         : "Expand to the whole window \xC2\xB7 Shift+`",
                       &curve_fullscreen_rect_))
            curve_fullscreen_ = !curve_fullscreen_;
    } else {
        curve_fullscreen_rect_ = ImVec4();
    }
    static constexpr k::HelpRow kCurveHelpEdit[]{
        {"Drag key diamond", "Edit value (and time on Move / Face)"},
        {"Drag Bezier handles", "Shape 2D Bezier ease (-0.5 to 1.5, all axes)"},
        {"[F9]", "Easy Ease selected key"},
        {"[Esc] / Right-click", "Cancel active drag"}};
    static constexpr k::HelpRow kCurveHelpView[]{
        {"[Space]", "Play / stop cinematic or timeline"},
        {"Drag ruler / playhead", "Scrub time live across the curve"},
        {"[Shift]+[`]", "Expand / restore Curves fullscreen"},
        {"[Wheel]", "Zoom time around pointer"},
        {"[RMB] drag", "Pan time"},
        {"Fit / double-click ruler", "Fit curves and handles to view"},
        {"Normalize", "Overlay channels on 0-100% scale"}};
    static constexpr k::HelpSection kCurveHelp[]{
        {"Editing", kCurveHelpEdit, int(std::size(kCurveHelpEdit)), 0},
        {"Navigation & View", kCurveHelpView, int(std::size(kCurveHelpView)), 1},
    };
    k::BeginRegion(card.o, card.w);
    k::At(card.right - 28 + 6, kCurveTop + 9);
    k::InfoButton("##curve-info", "Curve editor", kCurveHelp, int(std::size(kCurveHelp)));
    const auto& io = ImGui::GetIO();
    const bool dock_hot =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if ((dock_hot || curve_fullscreen_) && !io.WantTextInput && !curve_editing() &&
        !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_camera_ease_drag_.active &&
        ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false) && io.KeyShift && !io.KeyCtrl &&
        !io.KeyAlt) {
        curve_fullscreen_ = !curve_fullscreen_;
    }
}

void OverlayPanel::draw_curve_anim_workspace(const EditorSnapshot& state,
                                             const EditorCameraList& list) {
    using namespace ImGui;
    namespace k = rail_kit;
    namespace t = rail_theme;
    namespace f = rail_fields;
    const float s = panel_scale;
    auto& io = GetIO();
    auto& d = *rail_design_;
    const bool face = curve_source_ == 2;
    const auto timeline = editor_scene_anim_snapshot();
    const auto scene = editor_scene_sandbox_snapshot();
    const std::uint32_t uid = curve_anim_uid_;
    const scene_sandbox::Item* item = scene ? scene->find(uid) : nullptr;
    const bool locked = editor_recording_locks_cameras(editor_recording_status().state);
    const bool editable = timeline && item && state.ready && !state.busy && state.paused &&
                          !state.playing && !state.attach_preview &&
                          !state.blender_exporting && !locked;
    const bool can_select = state.ready && !state.busy && state.paused && !state.playing &&
                            !state.attach_preview && state.owner == EditorOwner::Panel && !locked;
    const auto graph = visualization_snapshot();
    const bool matching = graph && graph->enabled() && graph->project_revision() == list.revision &&
                          graph->camera_count() == list.total;
    const auto o = GetWindowPos();
    auto* dl = GetWindowDrawList();
    const double clock = GetTime();
    for (auto& rect : curve_ease_rects_)
        rect = ImVec4();
    curve_anim_plot_rect_ = curve_fit_rect_ = ImVec4();
    curve_value_pill_[0] = '\0';
    // A right click or Esc that cancels a drag this frame never also pans.
    const bool was_dragging =
        curve_anim_drag_.active || curve_bezier_drag_.active || curve_anim_scrubbing_;

    draw_timeline_modes();
    const CurveCard card = curve_card(s);
    {
        const auto cuts = editor_camera_cuts_snapshot();
        curve_gutter_frame(dl, card, cuts ? cuts->name(cuts->active) : "Cam A");
    }
    draw_curve_source_header(state);
    (void)o;

    // The uid's keys (the editor keeps its own order; indices are its).
    std::vector<int> keys;
    bool light = false;
    if (timeline) {
        const std::size_t n = face ? timeline->poses.size() : timeline->moves.size();
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t key_uid = face ? timeline->poses[i].uid : timeline->moves[i].uid;
            if (key_uid != uid)
                continue;
            keys.push_back(int(i));
            if (!face && timeline->moves[i].light)
                light = true;
        }
    }
    const unsigned channel_count =
        face ? anim::kFaceCurveChannels
             : light ? anim::kMoveCurveChannels : anim::kMoveCurveObjectChannels;
    unsigned& channel_slot = curve_anim_channel_[face ? 1 : 0];
    if (channel_slot >= channel_count)
        channel_slot = 0;
    const unsigned channel = channel_slot;
    const auto has_key = [&](int index) {
        return std::find(keys.begin(), keys.end(), index) != keys.end();
    };

    // A released edit stays on screen until the timeline publishes it (its
    // sequence advances) so a key or handle never flashes back while the
    // edit travels to the editor; a short timeout ends a refused edit.
    auto& pending = curve_anim_pending_;
    if (pending.active) {
        const bool published = timeline && timeline->sequence != pending.sequence;
        if (published || !timeline || clock > pending.until || pending.uid != uid ||
            pending.face != face || !has_key(pending.key)) {
            if (!published && pending.kind == 1 &&
                std::abs(curve_anim_key_at_ - pending.time) < 1e-6)
                curve_anim_key_at_ = pending.original_time;
            pending = {};
        }
    }
    if (curve_anim_drag_.active && (!editable || !has_key(curve_anim_drag_.key)))
        curve_anim_drag_ = {};
    if (curve_bezier_drag_.active && (!editable || !has_key(curve_bezier_drag_.segment)))
        curve_bezier_drag_ = {};

    // The plotted timeline: the published one with the held edit, then the
    // live drag on top. Keys, handles and curves all read it.
    anim::Timeline draft_storage;
    const anim::Timeline* plotted = timeline.get();
    if (timeline && (pending.active || curve_bezier_drag_.active || curve_anim_drag_.active)) {
        draft_storage = *timeline;
        auto set_value = [&](int index, unsigned ch, double value, double time) {
            const auto i = std::size_t(index);
            if (face) {
                anim::set_face_channel(draft_storage.poses[i].pose, ch, float(value));
                draft_storage.poses[i].time = float(time);
            } else {
                anim::set_move_channel(draft_storage.moves[i], ch, float(value));
                draft_storage.moves[i].time = float(time);
            }
        };
        auto set_ease = [&](int index, const anim::BezierEase& bezier, anim::Easing easing) {
            const auto i = std::size_t(index);
            if (face) {
                draft_storage.poses[i].bezier = bezier;
                draft_storage.poses[i].easing = easing;
            } else {
                draft_storage.moves[i].bezier = bezier;
                draft_storage.moves[i].easing = easing;
            }
        };
        if (pending.active) {
            if (pending.kind == 1)
                set_value(pending.key, pending.channel, pending.value, pending.time);
            else if (pending.kind == 2)
                set_ease(pending.key,
                         anim::quantize_bezier(pending.handles[0], pending.handles[1],
                                               pending.handles[2], pending.handles[3]),
                         anim::Easing::Smooth);
            else if (pending.kind == 3)
                set_ease(pending.key, anim::BezierEase{}, anim::Easing(pending.easing));
        }
        if (curve_bezier_drag_.active) {
            const float* h = curve_bezier_drag_.handles;
            set_ease(curve_bezier_drag_.segment, anim::quantize_bezier(h[0], h[1], h[2], h[3]),
                     anim::Easing::Smooth);
        } else if (curve_anim_drag_.active) {
            set_value(curve_anim_drag_.key, channel, curve_anim_drag_.value,
                      curve_anim_drag_.time);
        }
        plotted = &draft_storage;
    }
    auto key_time = [&](int index) -> double {
        return face ? plotted->poses[std::size_t(index)].time
                    : plotted->moves[std::size_t(index)].time;
    };
    auto key_value = [&](int index) -> double {
        return face ? anim::face_channel(plotted->poses[std::size_t(index)].pose, channel)
                    : anim::move_channel(plotted->moves[std::size_t(index)], channel);
    };
    auto key_easing = [&](int index) {
        return face ? plotted->poses[std::size_t(index)].easing
                    : plotted->moves[std::size_t(index)].easing;
    };
    auto key_bezier = [&](int index) {
        return face ? plotted->poses[std::size_t(index)].bezier
                    : plotted->moves[std::size_t(index)].bezier;
    };
    std::sort(keys.begin(), keys.end(), [&](int a, int b) { return key_time(a) < key_time(b); });
    // Resolve the selected key by its (shown) time: a retime re-sorts the
    // editor's list, and the held edit already shows the key at its new time.
    // On Undo of a retime the old index still exists at the restored time.
    const int prev_selected_key = curve_anim_key_;
    curve_anim_key_ = -1;
    if (curve_anim_drag_.active)
        curve_anim_key_ = curve_anim_drag_.key;
    else if (curve_anim_key_at_ >= 0) {
        for (int index : keys)
            if (std::abs(key_time(index) - curve_anim_key_at_) < 1e-3) {
                curve_anim_key_ = index;
                break;
            }
        if (curve_anim_key_ < 0 && prev_selected_key >= 0 &&
            std::find(keys.begin(), keys.end(), prev_selected_key) != keys.end()) {
            curve_anim_key_ = prev_selected_key;
            curve_anim_key_at_ = key_time(prev_selected_key);
        }
    }
    if (curve_bezier_drag_.active && curve_bezier_drag_.key != curve_anim_key_)
        curve_bezier_drag_ = {};
    // The selected key's neighbours: its left handle shapes prev -> key, its
    // right handle key -> next.
    int prev_key = -1, next_key = -1;
    if (curve_anim_key_ >= 0) {
        const auto at = std::find(keys.begin(), keys.end(), curve_anim_key_);
        if (at != keys.end()) {
            if (at != keys.begin())
                prev_key = *(at - 1);
            if (at + 1 != keys.end())
                next_key = *(at + 1);
        }
    }
    for (auto& point : curve_bezier_points_)
        point = ImVec2();
    const EditorAction key_action =
        face ? EditorAction::SceneAnimPoseKey : EditorAction::SceneAnimMoveKey;
    auto hold = [&](int kind, int index) {
        pending = {};
        pending.active = true;
        pending.kind = kind;
        pending.key = index;
        pending.channel = channel;
        pending.face = face;
        pending.uid = uid;
        pending.sequence = timeline ? timeline->sequence : 0;
        pending.until = clock + .5;
        return &pending;
    };
    auto send_easing = [&](int index, anim::Easing easing) {
        if (!editable || index < 0 || !has_key(index) ||
            (key_easing(index) == easing && !key_bezier(index).on))
            return;
        CameraPose p{};
        p[0] = 2;
        p[1] = double(easing);
        if (d.send(key_action, double(index), &p))
            hold(3, index)->easing = int(easing);
    };
    auto send_value = [&](int index, double value, bool retime, double time,
                          double original_time) {
        CameraPose p{};
        p[0] = 4;
        p[1] = face ? double(unsigned(anim::kFaceCurveDetails[channel])) : double(channel);
        p[2] = value;
        p[3] = retime ? 1 : 0;
        p[4] = retime ? time : 0;
        if (!d.send(key_action, double(index), &p))
            return false;
        auto* held = hold(1, index);
        held->value = value;
        held->time = retime ? time : original_time;
        held->original_time = original_time;
        curve_anim_key_at_ = held->time;
        return true;
    };
    auto request_fit = [&] {
        curve_anim_view_valid_ = false;
        curve_anim_time_full_ = true;
    };

    // The gutter: the groups, then the group's channels with the selected key's values (the
    // active one editable); Fit at the top right and the Ease bar in the bottom row.
    {
        const AnimCurveGroup* groups = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned group_count = face ? 4u : light ? 6u : 3u;
        unsigned group = 0;
        for (unsigned g = 0; g < group_count; ++g)
            for (unsigned c = 0; c < groups[g].count; ++c)
                if (groups[g].channels[c] == channel)
                    group = g;
        auto pick_channel = [&](unsigned picked) {
            if (picked == channel_slot)
                return;
            channel_slot = picked;
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
            ClearActiveID();
        };
        const float graph_h = card.graph_b - card.graph_y - 16;
        const float group_row = std::min(26.f, std::floor(graph_h / float(group_count)));
        for (unsigned g = 0; g < group_count; ++g) {
            const char* label = groups[g].label;
            char shown[24];
            std::snprintf(shown, sizeof(shown), "%.*s",
                          int(std::strstr(label, "###") ? std::strstr(label, "###") - label
                                                         : std::strlen(label)),
                          label);
            if (curve_gutter_row(label, shown, card, kCurveLeft,
                                 card.graph_y + 8 + float(g) * group_row, 66, group_row,
                                 g == group, keys.empty()) &&
                g != group)
                pick_channel(groups[g].channels[0]);
        }
        const unsigned channel_rows = groups[group].count;
        const float channel_row = std::min(26.f, std::floor(graph_h / float(channel_rows)));
        char values[4][32]{};
        float name_w[4]{}, value_w[4]{}, column = 58;
        for (unsigned c = 0; c < channel_rows; ++c) {
            const unsigned ch = groups[group].channels[c];
            const char* name = face ? kFaceCurvePills[ch] : anim::kMoveCurveLabels[ch];
            name_w[c] = std::max(18.f, std::ceil(k::TextWidth(name, k::Role::BodyMedium)));
            if (curve_anim_key_ >= 0) {
                const double v = face ? anim::face_channel(
                                            plotted->poses[std::size_t(curve_anim_key_)].pose, ch)
                                      : anim::move_channel(
                                            plotted->moves[std::size_t(curve_anim_key_)], ch);
                format_anim_value(values[c], sizeof(values[c]), face, ch, v);
                value_w[c] = std::ceil(k::TextWidth(values[c], k::Role::Body));
            }
            column = std::max(column, name_w[c] + 8 + value_w[c]);
        }
        const float column_right = 86 + std::min(column, 96.f);
        ImRect value_cell;
        for (unsigned c = 0; c < channel_rows; ++c) {
            const unsigned ch = groups[group].channels[c];
            const char* name = face ? kFaceCurvePills[ch] : anim::kMoveCurveLabels[ch];
            const float ry = card.graph_y + 8 + float(c) * channel_row;
            // The whole row (name to value) picks the channel; the active row's value is its
            // own editable cell, so that row's button ends where the cell starts.
            const float cell_x = std::max(86 + name_w[c] + 4, column_right - 48);
            const float row_r = ch == channel && curve_anim_key_ >= 0 ? cell_x : column_right + 2;
            char id[48];
            std::snprintf(id, sizeof(id), "%s###curve-anim-channel-%u", name, ch);
            SetCursorScreenPos(card.at(86, ry));
            BeginDisabled(keys.empty());
            if (InvisibleButton(id, ImVec2((row_r - 86) * s, channel_row * s)))
                pick_channel(ch);
            EndDisabled();
            const bool hot = IsItemHovered();
            k::ItemTooltip(face ? anim::kFaceCurveLabels[ch] : anim::kMoveCurveLabels[ch]);
            const ImVec4 col = anim_curve_color(face, ch);
            (void)hot;
            k::PaintText(dl, k::Role::BodyMedium, name,
                         card.at(86, ry + (channel_row - 15) * .5f), 15, t::U32(col));
            if (curve_anim_key_ < 0)
                continue;
            if (ch == channel) {
                value_cell = ImRect(card.at(cell_x, ry + (channel_row - 22) * .5f),
                                    card.at(column_right + 2, ry + (channel_row + 22) * .5f));
                continue;
            }
            const float vx = column_right - value_w[c];
            k::PaintText(dl, k::Role::Body, values[c],
                         card.at(vx, ry + (channel_row - 15) * .5f), 15, t::U32(t::text_hover));
        }
        const std::uint64_t amask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
        if (rail_part_visible(amask, kPartCurveFit)) {
            if (curve_box("Fit###curve-anim-fit", "Fit", card, card.right - 28 - 10 - 28 - 6 - 42,
                          kCurveTop, 42, keys.empty(), false, &curve_fit_rect_,
                          "Show every key and the whole curve"))
                request_fit();
        } else {
            curve_fit_rect_ = ImVec4();
        }
        if (rail_part_visible(amask, kPartCurveEase)) {
            // A key with custom Bezier handles lights none of the presets ("Custom").
            const bool custom = curve_anim_key_ >= 0 && key_bezier(curve_anim_key_).on;
            const anim::Easing current = curve_anim_key_ >= 0 && !custom
                                             ? key_easing(curve_anim_key_)
                                             : anim::Easing::Count;
            static const anim::Easing kPresets[3]{anim::Easing::Linear, anim::Easing::Smooth,
                                                  anim::Easing::Step};
            int current_i = -1;
            for (int i = 0; i < 3; ++i)
                if (current == kPresets[i])
                    current_i = i;
            static const char* const kTips[3]{
                "Linear: constant speed into the next key, on every channel",
                "Easy ease \xC2\xB7 F9: slow out of the key and into the next",
                "Step: hold the value, then jump at the next key"};
            const int picked = curve_ease_bar(card, amask, current_i,
                                              custom || curve_bezier_drag_.active,
                                              !editable || curve_anim_key_ < 0, curve_ease_rects_,
                                              kTips);
            if (picked >= 0)
                send_easing(curve_anim_key_, kPresets[picked]);
        } else {
            curve_ease_rects_[0] = curve_ease_rects_[1] = curve_ease_rects_[2] = ImVec4();
        }
        const char* channel_label =
            face ? anim::kFaceCurveLabels[channel] : anim::kMoveCurveLabels[channel];
        char number[48];
        const double shown = curve_anim_key_ >= 0 ? key_value(curve_anim_key_) : 0.0;
        if (curve_anim_key_ >= 0) {
            format_anim_value(number, sizeof(number), face, channel, shown);
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s  %s", channel_label,
                          number);
        } else
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s", channel_label);
        // The selected key's value: drag sideways or double-click to type; the release is one
        // op 4 value edit (one Undo step).
        if (curve_anim_key_ >= 0 && value_cell.GetWidth() > 0) {
            auto& n = d.number("##curve-anim-value", shown);
            const bool value_off = !editable || curve_anim_drag_.active ||
                                   curve_bezier_drag_.active;
            const double speed = face ? 1.0 : channel < 3 ? .25 : channel < 6 ? .1 : .01;
            float cell_value = float(n.value);
            SetNextItemAllowOverlap();
            auto e = f::DragCell("##curve-anim-value", value_cell, &cell_value, float(speed),
                                 -1e9f, 1e9f, face ? "%.0f" : "%.2f", value_off);
            if (e.changed || e.active)
                n.value = cell_value;
            n.active = e.active;
            if (e.released && !value_off && std::isfinite(n.value) && n.value != shown) {
                const int index = curve_anim_key_;
                if (send_value(index, n.value, false, 0, key_time(index)))
                    n.pending_until = clock + .5;
            }
            if (e.hovered || e.active)
                dl->AddRectFilled(value_cell.Min, value_cell.Max, t::U32(t::bg_field_soft), 4 * s);
            if (!e.typing) {
                char text[48];
                format_anim_value(text, sizeof(text), face, channel, n.value);
                const float tw = k::TextWidth(text, k::Role::Body) * s;
                k::PaintText(dl, k::Role::Body, text,
                             ImVec2(value_cell.Max.x - 2 * s - tw,
                                    (value_cell.Min.y + value_cell.Max.y) * .5f - 7.5f * s),
                             15, t::U32(t::text_primary));
            }
            if (e.hovered && !e.active)
                k::ShowTooltip("The selected key's value: drag sideways or double-click to type. "
                               "Drag the key in the graph to change value and time (Shift "
                               "snaps).");
        }
    }

    // The plot: every sample through the evaluator, exactly as playback shows it.
    // The plot: one hover target over the ruler, the camera lane and the graph (x 204 .. right);
    // the graph's values keep 10 px clear of its edges.
    const ImVec2 box0 = card.at(kCurvePlotX, kCurveRulerY), box1 = card.at(card.plot_r, card.graph_b);
    const float graph_top = card.o.y + card.graph_y * s;
    // Whole-pixel value edges keep the lines crisp (the mouse works in whole pixels too).
    const ImVec2 a(box0.x, std::round(graph_top + 10 * s)), b(box1.x, std::round(box1.y - 10 * s));
    curve_anim_plot_rect_ = ImVec4(a.x, a.y, b.x, b.y);
    curve_anim_points_.assign(timeline ? (face ? timeline->poses.size() : timeline->moves.size())
                                       : 0,
                              ImVec2());
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-anim-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    const double duration =
        timeline ? std::max(0.1, double(std::max(timeline->duration, 0.1f))) : 1.0;
    const auto anim_now = scene_sandbox_runtime::anim_clock();
    const double now = timeline && anim_now.running ? anim_now.time
                       : timeline                  ? double(timeline->playhead)
                                                   : 0.0;
    // The time window: the whole timeline until the wheel zooms in.
    double& view_t0 = curve_anim_time_view_[0];
    double& view_t1 = curve_anim_time_view_[1];
    if (curve_anim_time_full_ || !(view_t1 > view_t0)) {
        view_t0 = 0;
        view_t1 = duration;
    } else {
        const double span = std::min(view_t1 - view_t0, duration);
        view_t0 = std::clamp(view_t0, 0.0, duration - span);
        view_t1 = view_t0 + span;
    }
    const double t0 = view_t0, view_span = std::max(1e-6, view_t1 - view_t0);
    const float time_left = a.x + 20 * s, time_right = b.x - 20 * s;
    auto time_x = [&](double time) {
        return time_left + float((time - t0) / view_span) * (time_right - time_left);
    };
    const int samples = std::clamp(int((time_right - time_left) / (2 * s)), 64, 900);
    std::vector<double> anim_key_times;
    anim_key_times.reserve(keys.size());
    for (int index : keys)
        anim_key_times.push_back(key_time(index));
    const auto sample_times = build_curve_sample_times(t0, t0 + view_span, samples, anim_key_times);
    // A channel's fitted range over the published curve (the whole timeline).
    auto channel_range = [&](unsigned ch) {
        double low = 1e300, high = -1e300;
        const int count = 240;
        for (int i = 0; i <= count; ++i) {
            float v = 0;
            if (timeline && anim::sample_curve(*timeline, face, uid, ch, duration * i / count, v)) {
                low = std::min(low, double(v));
                high = std::max(high, double(v));
            }
        }
        if (low > high)
            low = high = 0;
        const double flat = face ? 10.0 : ch == 6 ? .1 : ch < 3 ? 10.0 : 5.0;
        anim::CurveRange range = anim::curve_range(low, high, flat);
        const double pad = (range.high - range.low) * .12;
        range.low -= pad;
        range.high += pad;
        return range;
    };
    // The value range is the user's: fitted on open, on an object, channel
    // or first-key change, on Fit or a ruler double-click; an edit (value,
    // ease or retime) never re-fits it, so the graph never jumps under the
    // cursor. A key beyond it rests on the edge until Fit.
    {
        const unsigned view_key = (face ? 1u : 0u) | (channel << 1) | (keys.empty() ? 256u : 0u);
        if (!curve_anim_view_valid_ || curve_anim_view_uid_ != uid ||
            curve_anim_view_key_ != view_key) {
            if (curve_anim_view_uid_ != uid)
                curve_anim_time_full_ = true;
            const anim::CurveRange fresh = channel_range(channel);
            curve_anim_view_[0] = fresh.low;
            curve_anim_view_[1] = fresh.high;
            curve_anim_view_valid_ = true;
            curve_anim_view_uid_ = uid;
            curve_anim_view_key_ = view_key;
        }
    }
    const anim::CurveRange range{curve_anim_view_[0], curve_anim_view_[1]};
    auto value_y = [&](const anim::CurveRange& r, double value) {
        const double unit = anim::curve_normalize(r, value);
        return b.y - float(unit) * (b.y - a.y);
    };
    // The ruler, then value rows at a "nice" step (0 / 50 / 100 % when normalized) with their
    // labels right-aligned in the gutter, and the key lines.
    curve_ruler(dl, card, kCurvePlotX, card.plot_r, time_left, time_right, t0, t0 + view_span);
    {
        float label_x0 = a.x;
        auto row = [&](float y, const char* label, ImU32 col) {
            dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), col);
            const float lw = k::TextWidth(label, k::Role::Small) * s;
            label_x0 = std::min(label_x0, a.x - 8 * s - lw);
            k::PaintText(dl, k::Role::Small, label, ImVec2(a.x - 8 * s - lw, y - 7 * s), 14,
                         kCurveAxisText);
        };
        if (curve_normalize_) {
            for (int pct : {0, 50, 100}) {
                char label[16];
                std::snprintf(label, sizeof(label), "%d%%", pct);
                row(b.y - (b.y - a.y) * float(pct) / 100.f, label, kCurveGrid);
            }
        } else {
            const double step = curve_grid_step(range.low, range.high);
            for (double v = std::ceil(range.low / step) * step; v <= range.high + 1e-9; v += step) {
                char label[32];
                curve_grid_label(label, sizeof(label), v, step);
                row(value_y(range, v), label, std::abs(v) < step * 1e-6 ? kCurveZero : kCurveGrid);
            }
        }
        if (!curve_anim_drag_.active && !curve_bezier_drag_.active &&
            curve_axis_double_click(GetCurrentWindow(), card, label_x0, graph_top, box1.y)) {
            if (curve_anim_scrubbing_) {
                curve_anim_scrubbing_ = false;
                scene_sandbox_runtime::clear_anim_scrub();
            }
            request_fit();
        }
    }
    for (int index : keys) {
        const float kx = time_x(key_time(index));
        if (kx >= a.x && kx <= b.x)
            dl->AddLine(ImVec2(kx, graph_top), ImVec2(kx, box1.y),
                        index == curve_anim_key_ ? kCurveKeyOn : kCurveGrid);
    }
    dl->PushClipRect(ImVec2(box0.x, graph_top), box1, true);
    auto draw_channel = [&](unsigned ch, bool active) {
        const anim::CurveRange r =
            (ch == channel || !curve_normalize_) ? range : channel_range(ch);
        const ImU32 color = t::U32(anim_curve_color(face, ch));
        const float thickness = (active ? 1.5f : 1.25f) * s;
        std::vector<ImVec2> strip;
        strip.reserve(sample_times.size());
        auto flush = [&] {
            if (strip.size() >= 2)
                dl->AddPolyline(strip.data(), int(strip.size()), color, ImDrawFlags_None,
                                thickness);
            strip.clear();
        };
        for (double time : sample_times) {
            float v = 0;
            if (!plotted || !anim::sample_curve(*plotted, face, uid, ch, time, v)) {
                flush();
                continue;
            }
            strip.emplace_back(time_x(time), value_y(r, v));
        }
        flush();
    };
    if (curve_normalize_) {
        for (unsigned ch = 0; ch < channel_count; ++ch)
            if (ch != channel)
                draw_channel(ch, false);
    } else if (!keys.empty()) {
        const AnimCurveGroup* grp_list = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned grp_count = face ? 4u : light ? 6u : 3u;
        for (unsigned g = 0; g < grp_count; ++g) {
            bool in_g = false;
            for (unsigned ci = 0; ci < grp_list[g].count; ++ci)
                if (grp_list[g].channels[ci] == channel)
                    in_g = true;
            if (!in_g)
                continue;
            for (unsigned ci = 0; ci < grp_list[g].count; ++ci)
                if (grp_list[g].channels[ci] != channel)
                    draw_channel(grp_list[g].channels[ci], false);
            break;
        }
    }
    if (!keys.empty())
        draw_channel(channel, true);
    // Playhead.
    const float playhead_x = time_x(std::clamp(now, 0.0, duration));
    if (timeline && playhead_x >= a.x - 1 && playhead_x <= b.x + 1) {
        dl->PushClipRect(box0, box1, false);
        curve_head(dl, card, playhead_x, box1.y);
        dl->PopClipRect();
    }
    // Keys: Kara diamonds (Step uses a small square); selected key is crisp white.
    int hit = -1;
    for (int index : keys) {
        const bool dragged = curve_anim_drag_.active && curve_anim_drag_.key == index;
        const ImVec2 p(time_x(key_time(index)),
                       std::clamp(value_y(range, key_value(index)), a.y + 2 * s, b.y - 2 * s));
        curve_anim_points_[std::size_t(index)] = p;
        const bool chosen = index == curve_anim_key_ || dragged;
        const ImU32 fill =
            chosen ? IM_COL32(255, 255, 255, 255) : t::U32(anim_curve_color(face, channel));
        const ImU32 edge = IM_COL32(15, 16, 18, 255);
        const float r = (chosen ? kKeyDotChosen : kKeyDot) * g_curve_key_zoom * s;
        switch (key_easing(index)) {
        case anim::Easing::Step: {
            // The same outline as the diamonds: under the fill, half its width outside.
            const float h = r * .75f, e = (chosen ? 2.0f : 1.5f) * s * .5f;
            dl->AddRectFilled(ImVec2(p.x - h - e, p.y - h - e), ImVec2(p.x + h + e, p.y + h + e),
                              edge, e);
            dl->AddRectFilled(ImVec2(p.x - h, p.y - h), ImVec2(p.x + h, p.y + h), fill);
            break;
        }
        default:
            key_circle(dl, p, s, fill, chosen);
            break;
        }
        if (hovered && p.x >= a.x - 4 * s && p.x <= b.x + 4 * s &&
            std::hypot(io.MousePos.x - p.x, io.MousePos.y - p.y) < 8 * s)
            hit = index;
    }
    dl->PopClipRect();
    // Bezier ease handles (After Effects style) on the selected key: its left
    // handle shapes the incoming segment (prev -> key: x2, y2 of prev), its
    // right handle the outgoing one (key -> next: x1, y1 of the key); on the
    // first key the outgoing segment's partner handle shows too. x is the
    // share of the segment's time, y its progress to the next key's value.
    // Flat segments where this channel did not change hide handles so shared
    // key easing is not mistaken for a per-axis curve edit.
    struct Segment {
        int from = -1, to = -1;
        ImVec2 p0{}, p1{};
        float dy = 0;
        bool flat = false;
    };
    auto segment_of = [&](int from, int to) {
        Segment g;
        g.from = from;
        g.to = to;
        g.p0 = curve_anim_points_[std::size_t(from)];
        g.p1 = curve_anim_points_[std::size_t(to)];
        g.flat = std::abs(g.p1.y - g.p0.y) < 24 * s;
        const float flat_dy = std::clamp((b.y - a.y) * .35f, 48.f * s, 180.f * s);
        g.dy = g.flat ? ((g.p0.y - a.y < flat_dy + 16 * s) ? flat_dy : -flat_dy)
                      : g.p1.y - g.p0.y;
        return g;
    };
    auto handle_screen = [&](const Segment& g, int idx, float hx, float hy) {
        const float px = g.p0.x + hx * (g.p1.x - g.p0.x);
        const float py = !g.flat    ? g.p0.y + hy * g.dy
                         : idx == 0 ? g.p0.y + hy * g.dy
                                    : g.p1.y + (1.f - hy) * g.dy;
        return ImVec2(px, py);
    };
    auto segment_handles = [&](int owner, float* h) {
        anim::BezierEase shown = key_bezier(owner);
        if (!shown.on)
            shown = anim::bezier_preset(key_easing(owner));
        h[0] = shown.x1;
        h[1] = shown.y1;
        h[2] = shown.x2;
        h[3] = shown.y2;
        if (curve_bezier_drag_.active && curve_bezier_drag_.segment == owner)
            std::copy(curve_bezier_drag_.handles, curve_bezier_drag_.handles + 4, h);
    };
    auto eased = [&](int owner) {
        return key_bezier(owner).on || key_easing(owner) != anim::Easing::Step;
    };
    auto unchanged_axis = [&](int from, int to) {
        return std::abs(key_value(to) - key_value(from)) <= 1e-4;
    };
    struct Shown {
        int slot = 0, handle = 0;
        Segment g;
    };
    Shown shown_handles[3];
    int shown_count = 0;
    if (curve_anim_key_ >= 0 && !curve_anim_drag_.active) {
        if (next_key >= 0 && eased(curve_anim_key_) &&
            !unchanged_axis(curve_anim_key_, next_key)) {
            const Segment g = segment_of(curve_anim_key_, next_key);
            if (g.p1.x - g.p0.x >= 12 * s) {
                shown_handles[shown_count++] = {0, 0, g};
                if (prev_key < 0)
                    shown_handles[shown_count++] = {1, 1, g};
            }
        }
        if (prev_key >= 0 && eased(prev_key) && !unchanged_axis(prev_key, curve_anim_key_)) {
            const Segment g = segment_of(prev_key, curve_anim_key_);
            if (g.p1.x - g.p0.x >= 12 * s)
                shown_handles[shown_count++] = {2, 1, g};
        }
    }
    int handle_hit = -1, drag_shown = -1;
    if (shown_count) {
        float handle_best = 12 * s;
        ImVec2 shown_points[3]{}, shown_anchors[3]{};
        const ImVec2 handle_lo(box0.x + 6 * s, graph_top + 6 * s);
        const ImVec2 handle_hi(box1.x - 6 * s, box1.y - 6 * s);
        for (int i = 0; i < shown_count; ++i) {
            const auto& sh = shown_handles[i];
            float h[4];
            segment_handles(sh.g.from, h);
            shown_anchors[i] = sh.handle == 0 ? sh.g.p0 : sh.g.p1;
            const ImVec2 raw_point =
                handle_screen(sh.g, sh.handle, h[sh.handle * 2], h[sh.handle * 2 + 1]);
            shown_points[i] = clamp_handle_to_rect(shown_anchors[i], raw_point, handle_lo, handle_hi);
            curve_bezier_points_[sh.slot] = shown_points[i];
            if (curve_bezier_drag_.active && curve_bezier_drag_.slot == sh.slot)
                drag_shown = i;
            if (hovered && !curve_bezier_drag_.active) {
                const float dist = std::hypot(io.MousePos.x - shown_points[i].x,
                                              io.MousePos.y - shown_points[i].y);
                if (dist < handle_best) {
                    handle_best = dist;
                    handle_hit = i;
                }
            }
        }
        dl->PushClipRect(ImVec2(box0.x, graph_top), box1, true);
        for (int i = 0; i < shown_count; ++i) {
            const bool grabbed = drag_shown == i;
            const bool hot = grabbed || handle_hit == i;
            const ImU32 arm = hot ? IM_COL32(212, 212, 216, 255) : IM_COL32(139, 139, 147, 255);
            dl->AddLine(shown_anchors[i], shown_points[i], arm, s);
            handle_dot(dl, shown_points[i], shown_anchors[i], s, hot, grabbed);
        }
        dl->PopClipRect();
        if (handle_hit >= 0) {
            hit = -1;
            SetMouseCursor(ImGuiMouseCursor_Hand);
            const int slot = shown_handles[handle_hit].slot;
            k::ShowTooltip(slot == 2 ? "Ease into this key (its left handle): drag to shape the "
                                       "incoming segment (snaps to Linear and Easy Ease).\n"
                                       "Esc or right-click cancels."
                           : slot == 0 ? "Ease out of this key (its right handle): drag to shape "
                                         "the outgoing segment (snaps to Linear and Easy Ease).\n"
                                         "Esc or right-click cancels."
                                       : "Ease into the next key: drag to shape the segment "
                                         "(snaps to Linear and Easy Ease).\n"
                                         "Esc or right-click cancels.");
        }
        if (hovered && handle_hit >= 0 && editable && IsMouseClicked(ImGuiMouseButton_Left)) {
            const auto& sh = shown_handles[handle_hit];
            auto& drag = curve_bezier_drag_;
            drag = {};
            segment_handles(sh.g.from, drag.handles);
            std::copy(drag.handles, drag.handles + 4, drag.original);
            drag.active = true;
            drag.key = curve_anim_key_;
            drag.segment = sh.g.from;
            drag.handle = sh.handle;
            drag.slot = sh.slot;
            drag.mouse = io.MousePos;
            drag_shown = handle_hit;
        }
    }
    if (curve_bezier_drag_.active && drag_shown < 0)
        curve_bezier_drag_ = {};
    if (keys.empty()) {
        const char* empty = face ? "Key a pose (+ Key Pose in Anim) to graph the face."
                                 : "Key a move (+ Key Move in Anim) to graph it.";
        const float tw = k::TextWidth(empty, k::Role::Body) * s;
        k::PaintText(dl, k::Role::Body, empty, ImVec2((a.x + b.x - tw) * .5f, b.y - 18 * s), 15,
                     t::U32(t::text_muted));
    }
    // Hover tooltip.
    if (hit >= 0 && !curve_anim_drag_.active && !curve_bezier_drag_.active) {
        char number[48], tip[160];
        format_anim_value(number, sizeof(number), face, channel, key_value(hit));
        const char* ease_name = key_bezier(hit).on ? "Custom"
                                : key_easing(hit) == anim::Easing::Smooth
                                    ? "Easy Ease"
                                    : anim::kEasingLabels[std::size_t(key_easing(hit))];
        std::snprintf(tip, sizeof(tip), "%s %s at %.2f s (%s)\nDrag: value and time; Shift snaps.",
                      face ? anim::kFaceCurveLabels[channel] : anim::kMoveCurveLabels[channel],
                      number, key_time(hit), ease_name);
        k::ShowTooltip(tip);
    }
    // A handle drag: the draft follows the mouse; release commits once.
    if (curve_bezier_drag_.active && drag_shown >= 0) {
        auto& drag = curve_bezier_drag_;
        const Segment g = shown_handles[drag_shown].g;
        if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            drag = {};
        } else {
            const float span_x = std::max(1.f, g.p1.x - g.p0.x);
            float hx = std::clamp((io.MousePos.x - g.p0.x) / span_x, 0.f, 1.f);
            const float raw_hy = !g.flat            ? (io.MousePos.y - g.p0.y) / g.dy
                                 : drag.handle == 0 ? (io.MousePos.y - g.p0.y) / g.dy
                                                    : 1.f - (io.MousePos.y - g.p1.y) / g.dy;
            float hy = std::clamp(raw_hy, anim::kBezierYMin, anim::kBezierYMax);
            // Snap to the Linear and Easy Ease handle points (6 px).
            const float third = drag.handle == 0 ? 1.f / 3 : 2.f / 3;
            const float snaps[2][2]{{third, third}, {third, drag.handle == 0 ? 0.f : 1.f}};
            for (const auto& snap : snaps) {
                const ImVec2 at = handle_screen(g, drag.handle, snap[0], snap[1]);
                if (std::hypot(io.MousePos.x - at.x, io.MousePos.y - at.y) < 6 * s) {
                    hx = snap[0];
                    hy = snap[1];
                }
            }
            drag.handles[drag.handle * 2] = hx;
            drag.handles[drag.handle * 2 + 1] = hy;
            if (IsMouseReleased(ImGuiMouseButton_Left)) {
                const float* h = drag.handles;
                const anim::BezierEase result = anim::quantize_bezier(h[0], h[1], h[2], h[3]);
                const float* o0 = drag.original;
                const bool changed =
                    !result.same(anim::quantize_bezier(o0[0], o0[1], o0[2], o0[3]));
                const int owner = drag.segment;
                drag = {};
                if (editable && changed) {
                    // Back on a preset: the preset itself (op 2), no handles.
                    if (anim::bezier_linear(result))
                        send_easing(owner, anim::Easing::Linear);
                    else if (result.same(anim::bezier_preset(anim::Easing::Smooth)))
                        send_easing(owner, anim::Easing::Smooth);
                    else {
                        CameraPose p{};
                        p[0] = 5;
                        p[1] = result.x1;
                        p[2] = result.y1;
                        p[3] = result.x2;
                        p[4] = result.y2;
                        if (d.send(key_action, double(owner), &p)) {
                            auto* held = hold(2, owner);
                            held->handles[0] = result.x1;
                            held->handles[1] = result.y1;
                            held->handles[2] = result.x2;
                            held->handles[3] = result.y2;
                            // Expand only an overflowing side so an overshoot
                            // arch stays visible instead of clipping flat.
                            if (plotted) {
                                double lo = curve_anim_view_[0], hi = curve_anim_view_[1];
                                for (double t : sample_times) {
                                    float v = 0;
                                    if (anim::sample_curve(*plotted, face, uid, channel, t, v)) {
                                        lo = std::min(lo, double(v));
                                        hi = std::max(hi, double(v));
                                    }
                                }
                                const double pad = std::max(1e-3, (hi - lo) * 0.12);
                                if (lo < curve_anim_view_[0])
                                    curve_anim_view_[0] = lo - pad;
                                if (hi > curve_anim_view_[1])
                                    curve_anim_view_[1] = hi + pad;
                            }
                        }
                    }
                }
            } else if (!IsMouseDown(ImGuiMouseButton_Left)) {
                drag = {};
            }
        }
    }
    // A double-click on either ruler fits the view.
    const bool ruler_double_click = hovered && IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                                    io.MousePos.y < graph_top && !curve_bezier_drag_.active;
    if (ruler_double_click) {
        if (curve_anim_scrubbing_) {
            curve_anim_scrubbing_ = false;
            scene_sandbox_runtime::clear_anim_scrub();
        }
        request_fit();
    }
    // Click selects a key (and starts a drag), grabs the ruler or playhead
    // needle to scrub, or clears the selection on empty plot space.
    const bool anim_scrub_ok =
        timeline && !state.playing && !state.attach_preview &&
        !editor_recording_locks_cameras(editor_recording_status().state);
    const bool on_time_ruler = io.MousePos.y < box0.y + 20 * s && io.MousePos.x >= a.x &&
                               io.MousePos.x <= b.x;
    const bool on_playhead = anim_scrub_ok && playhead_x >= a.x && playhead_x <= b.x &&
                             std::abs(io.MousePos.x - playhead_x) <= 9 * s &&
                             io.MousePos.y >= box0.y && io.MousePos.y <= b.y;
    if (hovered && !ruler_double_click && !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_anim_scrubbing_ && handle_hit < 0) {
        if (hit < 0 && anim_scrub_ok && (on_time_ruler || on_playhead))
            SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (IsMouseClicked(ImGuiMouseButton_Left)) {
            if (hit >= 0 && io.MousePos.x >= a.x && io.MousePos.y >= graph_top &&
                io.MousePos.y <= b.y + 2 * s) {
                curve_anim_key_ = hit;
                curve_anim_key_at_ = key_time(hit);
                if (editable) {
                    curve_anim_drag_.active = true;
                    curve_anim_drag_.moved = false;
                    curve_anim_drag_.key = hit;
                    curve_anim_drag_.value = curve_anim_drag_.original_value = key_value(hit);
                    curve_anim_drag_.time = curve_anim_drag_.original_time = key_time(hit);
                    curve_anim_drag_.mouse = io.MousePos;
                }
            } else if (anim_scrub_ok && (on_time_ruler || on_playhead)) {
                curve_anim_scrubbing_ = true;
                if (scene_sandbox_runtime::anim_clock().playing)
                    scene_sandbox_runtime::set_anim_playing(false);
            } else if (io.MousePos.x >= a.x && io.MousePos.y >= graph_top &&
                       io.MousePos.y <= b.y + 2 * s) {
                curve_anim_key_ = -1;
                curve_anim_key_at_ = -1;
            }
        }
    }
    if (curve_anim_scrubbing_) {
        SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (!timeline || IsMouseClicked(ImGuiMouseButton_Right) ||
            IsKeyPressed(ImGuiKey_Escape, false)) {
            curve_anim_scrubbing_ = false;
            scene_sandbox_runtime::clear_anim_scrub();
        } else {
            const double fraction = std::clamp(
                double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)), 0.,
                1.);
            const double t = std::clamp(t0 + view_span * fraction, 0.0, duration);
            scene_sandbox_runtime::set_anim_scrub(t);
            lite_shot_time_ = float(t);
            if (IsMouseReleased(ImGuiMouseButton_Left) || !IsMouseDown(ImGuiMouseButton_Left)) {
                curve_anim_scrubbing_ = false;
                scene_sandbox_runtime::clear_anim_scrub();
                CameraPose p{};
                p[0] = 1;
                p[1] = t;
                d.send(EditorAction::SceneAnimTimeline, 0, &p);
            }
        }
    }
    if (curve_anim_drag_.active) {
        auto& drag = curve_anim_drag_;
        if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            drag = {};
        } else {
            const ImVec2 delta(io.MousePos.x - drag.mouse.x, io.MousePos.y - drag.mouse.y);
            if (!drag.moved && std::hypot(delta.x, delta.y) >= 3 * s)
                drag.moved = true;
            if (drag.moved) {
                // Dominant-axis deadzone (12 px): dragging a key vertically to edit X
                // never accidentally retimes the shared Move/Pose key and shifts Y/Z,
                // and dragging horizontally to retime never accidentally shifts value.
                const float ax = std::abs(delta.x);
                const float ay = std::abs(delta.y);
                const float axis_deadzone = 12.0f * s;
                const bool edit_val = !(ay < axis_deadzone && ax > ay);
                const bool edit_time = !(ax < axis_deadzone && ay > ax);

                // The held range: the plot never rescales under the cursor.
                double value = drag.original_value;
                if (edit_val) {
                    const double per_pixel = (range.high - range.low) / std::max(1.f, b.y - a.y);
                    value = drag.original_value - double(delta.y) * per_pixel;
                    value = face ? std::round(value) : std::round(value * 100.0) / 100.0;
                    // The setter's clamp, so the plotted draft matches the result.
                    if (face) {
                        rig::Pose probe;
                        anim::set_face_channel(probe, channel, float(value));
                        value = anim::face_channel(probe, channel);
                    } else {
                        anim::MoveKey probe = timeline->moves[std::size_t(drag.key)];
                        anim::set_move_channel(probe, channel, float(value));
                        value = anim::move_channel(probe, channel);
                    }
                }
                drag.value = value;
                double time = drag.original_time;
                if (edit_time) {
                    time = drag.original_time + double(delta.x) * view_span /
                                                    std::max(1.f, time_right - time_left);
                    time = std::clamp(time, 0.0, double(anim::kDurationMax));
                    if (io.KeyShift) {
                        // Shift snaps to the playhead and the other keys (8 px).
                        double best = 8 * s;
                        auto snap = [&](double target) {
                            const double gap = std::abs(time_x(target) - time_x(time));
                            if (gap < best) {
                                best = gap;
                                return true;
                            }
                            return false;
                        };
                        double snapped = time;
                        if (snap(now))
                            snapped = now;
                        for (int index : keys)
                            if (index != drag.key && snap(key_time(index)))
                                snapped = key_time(index);
                        time = snapped;
                    }
                    time = std::round(time * 1e4) / 1e4;
                    // Never land on another key of this object.
                    for (int index : keys)
                        if (index != drag.key && std::abs(key_time(index) - time) < 5e-3)
                            time = drag.time;
                }
                drag.time = time;
            }
            if (IsMouseReleased(ImGuiMouseButton_Left)) {
                const bool retime = drag.moved && std::abs(drag.time - drag.original_time) > 1e-6;
                const bool revalue = drag.moved && drag.value != drag.original_value;
                const CurveAnimDrag released = drag;
                drag = {};
                if (editable && (retime || revalue))
                    send_value(released.key, released.value, retime, released.time,
                               released.original_time);
            }
        }
    }
    // The wheel zooms time around the pointer; a right-drag pans it.
    if (hovered && !was_dragging && !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_anim_scrubbing_) {
        if (io.MouseWheel != 0) {
            const double fraction = std::clamp(
                double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)), 0.,
                1.);
            const double anchor = t0 + view_span * fraction;
            const double next = std::clamp(view_span * std::pow(.8, double(io.MouseWheel)),
                                           std::min(.05, duration), duration);
            curve_anim_time_full_ = next >= duration - 1e-9;
            view_t0 = std::clamp(anchor - next * fraction, 0.0, duration - next);
            view_t1 = view_t0 + next;
        }
        if (IsMouseClicked(ImGuiMouseButton_Right)) {
            curve_anim_panning_ = true;
            curve_anim_pan_mouse_ = io.MousePos.x;
            curve_anim_pan_start_[0] = t0;
            curve_anim_pan_start_[1] = t0 + view_span;
        }
    }
    if (curve_anim_panning_ && IsMouseDown(ImGuiMouseButton_Right) && !curve_anim_time_full_) {
        const double width = curve_anim_pan_start_[1] - curve_anim_pan_start_[0];
        const double shift = double(curve_anim_pan_mouse_ - io.MousePos.x) * width /
                             std::max(1.f, time_right - time_left);
        view_t0 =
            std::clamp(curve_anim_pan_start_[0] + shift, 0.0, std::max(0.0, duration - width));
        view_t1 = view_t0 + width;
    }
    if (!IsMouseDown(ImGuiMouseButton_Right))
        curve_anim_panning_ = false;
    // F9 Smooth, Shift+F9 Linear, Ctrl+Shift+F9 Step on the selected key.
    const bool dock_hot =
        IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    curve_ease_key_live_ = dock_hot && !io.WantTextInput && editable && curve_anim_key_ >= 0;
    if (curve_ease_key_live_ && IsKeyPressed(ImGuiKey_F9, false) && !io.KeyAlt) {
        if (!io.KeyCtrl && !io.KeyShift)
            send_easing(curve_anim_key_, anim::Easing::Smooth);
        else if (!io.KeyCtrl && io.KeyShift)
            send_easing(curve_anim_key_, anim::Easing::Linear);
        else if (io.KeyCtrl && io.KeyShift)
            send_easing(curve_anim_key_, anim::Easing::Step);
    }

    // The preview strip: the whole timeline, its keys, the playhead and the time view.
    if (rail_part_visible(d.bar_hidden_mask, kPartPreview)) {
        std::vector<double> times;
        times.reserve(keys.size());
        for (int index : keys)
            times.push_back(key_time(index));
        const ImRect strip = curve_strip(dl, card, 0.0, duration, view_t0, view_t1,
                                         std::clamp(now, 0.0, duration), times.data(),
                                         int(times.size()));
        bool fit = false;
        if (!was_dragging && !curve_anim_drag_.active && !curve_bezier_drag_.active) {
            double v0 = view_t0, v1 = view_t1;
            curve_strip_input("##curve-anim-preview", strip, s, 0.0, duration, &v0, &v1,
                              std::min(.05, duration), &fit);
            if (v0 != view_t0 || v1 != view_t1) {
                view_t0 = v0;
                view_t1 = v1;
                curve_anim_time_full_ = view_t1 - view_t0 >= duration - 1e-9;
            }
        }
        if (fit)
            request_fit();
    }
    // The transport's previous / next key (pressed last frame): select it and move the
    // timeline's playhead there.
    if (const int nav = std::exchange(g_curve_nav_request, 0); nav && !keys.empty()) {
        int target = -1;
        if (nav > 0) {
            for (int index : keys)
                if (target < 0 && key_time(index) > now + .01)
                    target = index;
        } else {
            for (auto it = keys.rbegin(); it != keys.rend() && target < 0; ++it)
                if (key_time(*it) < now - .01)
                    target = *it;
        }
        if (target >= 0 && !curve_anim_drag_.active && !curve_bezier_drag_.active) {
            curve_anim_key_ = target;
            curve_anim_key_at_ = key_time(target);
            if (anim_scrub_ok) {
                CameraPose p{};
                p[0] = 1;
                p[1] = std::clamp(key_time(target), 0.0, duration);
                d.send(EditorAction::SceneAnimTimeline, 0, &p);
            }
        }
    }
    {
        int at = -1;
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == curve_anim_key_)
                at = int(i);
        g_curve_nav.key = at;
        g_curve_nav.keys = int(keys.size());
        g_curve_nav.none = "No keys";
    }
    // Only a blocking state reads in the graph; the how-to lines are in the (i) card.
    const char* reason = locked              ? "Finish recording to edit curves"
                         : !item             ? "Select an object in the Scene drawer"
                         : !state.paused || state.playing ? "Pause playback to edit curves"
                                                          : nullptr;
    draw_curve_rail_footer(state, list, reason, can_select, matching, locked);
}

// The Camera graph's Speed group: the shot's speed multiplier curve
// (DLYTME01 keys) on a log2 axis from 0.05x to 4x. Edits go through
// scene_anim_speed (242), one send per gesture; a key drag drafts locally.
void OverlayPanel::draw_curve_speed_workspace(const EditorSnapshot& state,
                                              const EditorCameraList& list) {
    using namespace ImGui;
    namespace k = rail_kit;
    namespace t = rail_theme;
    namespace f = rail_fields;
    namespace sc = speed_curve;
    const float s = panel_scale;
    auto& io = GetIO();
    auto& d = *rail_design_;
    const auto o = GetWindowPos();
    auto* dl = GetWindowDrawList();
    const double clock = GetTime();
    for (auto& rect : speed_rects_)
        rect = ImVec4();
    for (auto& rect : curve_ease_rects_)
        rect = ImVec4();
    curve_fit_rect_ = ImVec4();
    speed_points_.clear();
    const auto timing = editor_shot_timing_snapshot();
    const bool locked = editor_recording_locks_cameras(editor_recording_status().state);
    const auto graph = visualization_snapshot();
    const bool matching = graph && graph->enabled() && graph->project_revision() == list.revision &&
                          graph->camera_count() == list.total;
    const bool can_select = state.ready && !state.busy && state.paused && !state.playing &&
                            !state.attach_preview && state.owner == EditorOwner::Panel && !locked;
    const auto collab = editor_collab_snapshot();
    const bool viewer = collab && collab->view_only();
    const bool editable = timing != nullptr && can_select && !viewer && !state.blender_exporting;
    const double shot = std::max(timing && timing->shot_duration > 0 ? timing->shot_duration
                                                                     : double(state.duration),
                                 sc::kSpeedKeyGap);
    static const std::vector<sc::Key> kNoKeys;
    const std::vector<sc::Key>& keys = timing ? timing->keys : kNoKeys;
    const int key_count = int(keys.size());

    // The selection follows the published keys: cleared when the count
    // changes or the selected key moves away under it (while allowing a short
    // IPC handoff window after a horizontal drag commit).
    if (speed_pending_frames_ > 0)
        --speed_pending_frames_;
    if (speed_pending_frames_ <= 0)
        speed_pending_time_ = -1;
    const bool count_changed = std::uint32_t(key_count) != speed_seen_keys_;
    bool time_drifted = false;
    if (speed_sel_ >= 0 && speed_sel_ < key_count && speed_seen_time_ >= 0) {
        const double cur_time = keys[std::size_t(speed_sel_)].time;
        const bool at_seen = std::abs(cur_time - speed_seen_time_) <= 0.011;
        const bool at_pending =
            speed_pending_time_ >= 0 && std::abs(cur_time - speed_pending_time_) <= 0.011;
        if (at_pending) {
            speed_seen_time_ = cur_time;
            speed_pending_time_ = -1;
            speed_pending_frames_ = 0;
        } else if (!at_seen) {
            time_drifted = true;
        }
    }
    if (count_changed || (speed_sel_ >= 0 && (speed_sel_ >= key_count || time_drifted))) {
        speed_sel_ = -1;
        speed_pending_time_ = -1;
        speed_pending_frames_ = 0;
    }
    if (speed_drag_.active && (speed_drag_.index >= key_count || !editable))
        speed_drag_ = {};
    speed_seen_keys_ = std::uint32_t(key_count);
    if (speed_sel_ >= 0 && speed_pending_time_ < 0)
        speed_seen_time_ = keys[std::size_t(speed_sel_)].time;

    // The keys as drawn: the draft replaces the dragged key.
    std::vector<sc::Key> shown = keys;
    if (speed_drag_.active) {
        shown[std::size_t(speed_drag_.index)].time = speed_drag_.time;
        shown[std::size_t(speed_drag_.index)].speed = speed_drag_.speed;
    }
    sc::Map map;
    if (!shown.empty())
        map.compile(shown.data(), shown.size(), shot);
    const double out_total = map.empty() ? shot : map.out_duration();
    if (!speed_drag_.active && lite_shot_playhead_ != state.playhead) {
        lite_shot_time_ = float(std::clamp(state.playhead, 0.0, shot));
        lite_shot_playhead_ = state.playhead;
    }
    double now = double(lite_shot_time_);
    if (state.stage) {
        const auto clk = scene_sandbox_runtime::anim_clock();
        if (clk.running)
            now = clk.time;
    }
    now = std::clamp(now, 0.0, shot);
    auto send = [&](double index, std::uint32_t op, double a = 0, double b = 0, double c = 0) {
        if (!editable)
            return false;
        CameraPose p{};
        p[0] = double(op);
        p[1] = a;
        p[2] = b;
        p[3] = c;
        return d.send(EditorAction::SceneAnimSpeed, index, &p);
    };
    static const char* const kEaseNames[sc::kEases]{"Linear", "Smooth", "Step"};

    draw_timeline_modes();
    const CurveCard card = curve_card(s);
    const std::uint64_t smask = d.bar_hidden_mask;
    {
        const auto cuts = editor_camera_cuts_snapshot();
        curve_gutter_frame(dl, card, cuts ? cuts->name(cuts->active) : "Cam A");
    }
    draw_curve_source_header(state);
    k::BeginRegion(o, card.w);
    // The gutter's groups: Position | Rotation | Framing | Speed.
    for (int i = 0; i < 4; ++i) {
        ImVec4 rect;
        if (curve_gutter_row(groups[i], groups[i], card, kCurveLeft,
                             card.graph_y + 8 + float(i) * 26, 66, 26, curve_group_ == i, false,
                             &rect) &&
            curve_group_ != i) {
            speed_drag_ = {};
            ClearActiveID();
            curve_group_ = i;
        }
        curve_group_rects_[i] = rect;
    }
    auto format_seconds = [](char* out, std::size_t size, double seconds) {
        if (seconds < 100.0)
            std::snprintf(out, size, "%.1f s", seconds);
        else {
            const int whole = int(std::lround(seconds));
            std::snprintf(out, size, "%d:%02d", whole / 60, whole % 60);
        }
    };
    const bool selected = speed_sel_ >= 0 && speed_sel_ < key_count;
    const bool idle = !speed_drag_.active;
    // The gutter's readouts: the selected key's speed (or the speed at the playhead), the
    // shot's own length (Path) and how long it plays with this curve (Plays).
    {
        char path_text[24], plays_text[24];
        format_seconds(path_text, sizeof(path_text), shot);
        format_seconds(plays_text, sizeof(plays_text), out_total);
        const double published_now = selected ? keys[std::size_t(speed_sel_)].speed : map.speed_at(now);
        char key_text[24];
        std::snprintf(key_text, sizeof(key_text), "%.2fx", published_now);
        // Label | value rows, the values right-aligned in one column (as the channel rows).
        const char* key_label = selected ? "Key" : "Speed";
        const float ry0 = card.graph_y + 8;
        float column = 58;
        {
            const char* labels[3]{key_label, "Path", "Plays"};
            const char* values[3]{key_text, path_text, plays_text};
            for (int i = 0; i < 3; ++i)
                column = std::max(column, std::ceil(k::TextWidth(labels[i], k::Role::BodyMedium)) +
                                              8 + std::ceil(k::TextWidth(values[i], k::Role::BodyMedium)));
        }
        const float vr = 86 + column;
        k::PaintText(dl, k::Role::BodyMedium, key_label, card.at(86, ry0 + 5.5f), 15,
                     t::U32(selected ? t::text_primary : t::text_muted));
        k::PaintText(dl, k::Role::Body, "Path", card.at(86, ry0 + 26 + 5.5f), 15,
                     t::U32(t::text_muted));
        k::PaintText(dl, k::Role::Body, "Plays", card.at(86, ry0 + 52 + 5.5f), 15,
                     t::U32(t::text_muted));
        k::PaintText(dl, k::Role::BodyMedium, path_text,
                     card.at(vr - k::TextWidth(path_text, k::Role::BodyMedium), ry0 + 26 + 5.5f), 15,
                     t::U32(t::text_hover));
        k::PaintText(dl, k::Role::BodyMedium, plays_text,
                     card.at(vr - k::TextWidth(plays_text, k::Role::BodyMedium), ry0 + 52 + 5.5f), 15,
                     t::U32(t::text_hover));
        speed_rects_[3] = ImVec4(card.at(86, ry0 + 26).x, card.at(86, ry0 + 26).y,
                                 card.at(vr, ry0 + 78).x, card.at(vr, ry0 + 78).y);
        if (IsMouseHoveringRect(ImVec2(speed_rects_[3].x, speed_rects_[3].y),
                                ImVec2(speed_rects_[3].z, speed_rects_[3].w)))
            k::ShowTooltip("Path: the shot's authored length. Plays: how long it plays and "
                           "exports at 1x with this speed curve.");
        // The value cell: the selected key's speed (0.05x to 4x), drag sideways or double-click
        // to type; without a selection, the speed at the playhead.
        const float kw = std::ceil(k::TextWidth(key_text, k::Role::BodyMedium));
        const ImRect cell(card.at(vr - std::max(44.f, kw + 4), ry0 + 2), card.at(vr + 2, ry0 + 24));
        speed_rects_[4] = ImVec4(cell.Min.x, cell.Min.y, cell.Max.x, cell.Max.y);
        const bool value_off = !editable || !selected || speed_drag_.active;
        const double published = published_now;
        auto& n = d.number("##speed-value", published);
        float cell_value = float(n.value);
        auto e = f::DragCell("##speed-value", cell, &cell_value, .005f, float(sc::kSpeedMin),
                             float(sc::kSpeedMax), "%.2f", value_off);
        if (e.changed || e.active)
            n.value = cell_value;
        n.active = e.active;
        if (e.released && !value_off && std::isfinite(n.value)) {
            const double value = std::clamp(n.value, sc::kSpeedMin, sc::kSpeedMax);
            if (std::abs(value - published) > 1e-9) {
                const auto& key = keys[std::size_t(speed_sel_)];
                if (send(double(speed_sel_), sc::kOpEdit, key.time, value))
                    n.pending_until = clock + .5;
            }
            n.value = value;
        }
        if ((e.hovered || e.active) && !value_off)
            dl->AddRectFilled(cell.Min, cell.Max, t::U32(t::bg_field_soft), 4 * s);
        if (!e.typing) {
            char text[24];
            std::snprintf(text, sizeof(text), "%.2fx", selected ? n.value : published);
            k::PaintText(dl, k::Role::BodyMedium, text,
                         card.at(vr - k::TextWidth(text, k::Role::BodyMedium), ry0 + 5.5f), 15,
                         t::U32(selected ? t::text_primary : t::text_hover));
        }
        // The Speed row's tooltip keeps 0.9.1's playhead pill: the speed at the playhead and
        // the output time it plays at ("0.35x Â· out 4.12 s").
        const ImVec2 row_lo = card.at(86, ry0), row_hi = card.at(vr + 2, ry0 + 26);
        if ((e.hovered || (IsMouseHoveringRect(row_lo, row_hi) && IsWindowHovered())) &&
            !e.active && !speed_drag_.active) {
            char tip[192];
            std::snprintf(tip, sizeof(tip),
                          "%s\nAt the playhead: %.2fx \xC2\xB7 out %.2f s",
                          !selected   ? "Select a speed key to edit its speed."
                          : value_off ? "The selected key's speed (0.05x to 4x)."
                                      : "The selected key's speed (0.05x to 4x): drag sideways "
                                        "or double-click to type.",
                          map.speed_at(now), map.out_time(now));
            k::ShowTooltip(tip, ImRect(row_lo, row_hi));
        }
    }
    // The top row's key tools in Normalize's place: [<> Add key | bin]  Reset to 1x, then Fit
    // (prototype PARTS 'fitx' shows in Speed too). The speed graph always shows the whole shot;
    // Fit resets the time and value view the camera curves share, like the prototype's
    // setView(D0, D1).
    {
        const bool fit_slot = rail_part_visible(smask, kPartCurveFit);
        if (fit_slot) {
            if (curve_box("Fit###Fit", "Fit", card, card.right - 28 - 10 - 28 - 6 - 42, kCurveTop,
                          42, false, false, &curve_fit_rect_,
                          "Show every key and the whole curve")) {
                curve_fit_pending_ = true;
                for (auto& scale : curve_scales_)
                    scale.fitted = false;
                curve_anim_view_valid_ = false;
                curve_anim_time_full_ = true;
            }
        }
        const float right = fit_slot ? card.right - 28 - 10 - 28 - 6 - 42 - 10 : card.right - 28 - 10;
        const float add_w = 10 + 8 + 8 + std::ceil(k::TextWidth("Add key", k::Role::Body)) + 10;
        const float reset_w = 16 + std::ceil(k::TextWidth("Reset to 1x", k::Role::BodyMedium));
        const float seg_w = 2 + add_w + 2 + 28 + 2;
        const float x0 = right - reset_w - 6 - seg_w;
        const ImVec2 lo = card.at(x0, kCurveTop), hi = card.at(x0 + seg_w, kCurveTop + 34);
        dl->AddRectFilled(lo, hi, t::U32(t::bg_field), 6 * s);
        dl->AddRect(ImVec2(lo.x + (.5f * s - .5f), lo.y + (.5f * s - .5f)), ImVec2(hi.x - (.5f * s - .5f), hi.y - (.5f * s - .5f)),
                    t::U32(t::border_chip), 6 * s, 0, s);
        const bool add_off = !editable || !idle || key_count >= int(sc::kMaxKeys);
        {
            const ImVec2 blo = card.at(x0 + 2, kCurveTop + 3), bhi = card.at(x0 + 2 + add_w, kCurveTop + 31);
            SetCursorScreenPos(blo);
            BeginDisabled(add_off);
            const bool pressed = InvisibleButton("+ Key###curve-speed-add", ImVec2(bhi.x - blo.x, bhi.y - blo.y));
            EndDisabled();
            speed_rects_[0] = ImVec4(blo.x, blo.y, bhi.x, bhi.y);
            const auto hp = k::HoverT(GetItemID(), IsItemHovered() && !add_off, false);
            if (hp.hover > .01f)
                dl->AddRectFilled(blo, bhi, curve_alpha(ImVec4(28 / 255.f, 28 / 255.f, 31 / 255.f, 1), hp.hover), 4 * s);
            const ImVec2 dc(blo.x + 14 * s, (blo.y + bhi.y) * .5f);
            const float r = 5.6f * s;
            const ImVec2 dia[4]{ImVec2(dc.x, dc.y - r), ImVec2(dc.x + r, dc.y), ImVec2(dc.x, dc.y + r),
                                ImVec2(dc.x - r, dc.y)};
            dl->AddConvexPolyFilled(dia, 4, curve_alpha(t::key_gold, add_off ? .35f : 1.f));
            k::PaintText(dl, k::Role::Body, "Add key", ImVec2(blo.x + 26 * s, blo.y + 6.5f * s), 15,
                         t::U32(add_off ? t::text_dim : t::Mix(t::text_muted, t::text_primary, hp.hover)));
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip("Add a speed key at the playhead");
            if (pressed && !add_off)
                send(0, sc::kOpAdd, std::round(now * 10000.0) / 10000.0, 0, double(sc::kEaseSmooth));
        }
        if (curve_cell("Delete###curve-speed-delete", card, x0 + 2 + add_w + 2, kCurveTop + 3,
                       kGlyphBin, !editable || !idle || !selected,
                       "Delete this key \xC2\xB7 Del", &speed_rects_[1]) &&
            send(double(speed_sel_), sc::kOpDelete))
            speed_sel_ = -1;
        {
            const float rx = x0 + seg_w + 6;
            const ImVec2 blo = card.at(rx, kCurveTop + 3), bhi = card.at(rx + reset_w, kCurveTop + 31);
            const bool reset_off = !editable || !idle || key_count == 0;
            SetCursorScreenPos(blo);
            BeginDisabled(reset_off);
            const bool pressed = InvisibleButton("Reset 1.0x###curve-speed-reset", ImVec2(bhi.x - blo.x, bhi.y - blo.y));
            EndDisabled();
            speed_rects_[2] = ImVec4(blo.x, blo.y, bhi.x, bhi.y);
            const auto hp = k::HoverT(GetItemID(), IsItemHovered() && !reset_off, false);
            if (hp.hover > .01f)
                dl->AddRectFilled(blo, bhi, curve_alpha(t::button_default, hp.hover), 4 * s);
            k::PaintText(dl, k::Role::BodyMedium, "Reset to 1x", ImVec2(blo.x + 8 * s, blo.y + 6.5f * s), 15,
                         t::U32(reset_off ? t::text_dim : t::Mix(t::text_muted, t::text_primary, hp.hover)));
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip("Remove all speed keys");
            if (pressed && !reset_off && send(0, sc::kOpReset))
                speed_sel_ = -1;
        }
    }
    // The bottom row's Ease bar: how the speed changes from the selected key to the next.
    if (rail_part_visible(smask, kPartCurveEase)) {
        const bool ease_ok = editable && idle && selected;
        const int current = selected ? int(keys[std::size_t(speed_sel_)].ease) : -1;
        static const char* const kTips[3]{"Linear: the speed changes evenly to the next key",
                                          "Easy ease: the speed eases out and in",
                                          "Step: hold this speed until the next key"};
        const int picked =
            curve_ease_bar(card, smask, current, false, !ease_ok, curve_ease_rects_, kTips);
        if (picked >= 0 && ease_ok && picked != current)
            send(double(speed_sel_), sc::kOpEase, double(picked));
    }

    // The plot: log2(speed) from 0.05x (bottom) to 4x (top); one hover target over the
    // ruler, the camera lane and the graph.
    const ImVec2 box0 = card.at(kCurvePlotX, kCurveRulerY), box1 = card.at(card.plot_r, card.graph_b);
    const float graph_top = card.o.y + card.graph_y * s;
    const ImVec2 a(box0.x, std::round(graph_top + 16 * s)), b(box1.x, std::round(box1.y - 16 * s));
    speed_rects_[5] = ImVec4(a.x, a.y, b.x, b.y);
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-speed-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    const float time_left = a.x + 20 * s, time_right = b.x - 20 * s;
    auto time_x = [&](double time) {
        return time_left + float(time / shot) * (time_right - time_left);
    };
    auto x_time = [&](float x) {
        return std::clamp(double((x - time_left) / std::max(1.f, time_right - time_left)) * shot,
                          0.0, shot);
    };
    const double log_low = std::log2(sc::kSpeedMin), log_high = std::log2(sc::kSpeedMax);
    auto speed_y = [&](double speed) {
        const double v = std::clamp(std::log2(std::max(speed, 1e-6)), log_low, log_high);
        return b.y - float((v - log_low) / (log_high - log_low)) * (b.y - a.y);
    };
    auto y_speed = [&](float y) {
        const double u = std::clamp(double((b.y - y) / std::max(1.f, b.y - a.y)), 0.0, 1.0);
        return std::exp2(log_low + u * (log_high - log_low));
    };
    // The ruler, the speed rows (0.05x, 0.25x, the dashed 1x, 4x) with their labels in the
    // gutter, and the key lines.
    curve_ruler(dl, card, kCurvePlotX, card.plot_r, time_left, time_right, 0.0, shot);
    {
        static constexpr struct {
            double speed;
            const char* label;
        } kGrid[]{{.05, "0.05x"}, {.25, "0.25x"}, {1, "1x"}, {4, "4x"}};
        for (const auto& line : kGrid) {
            const float y = speed_y(line.speed);
            if (line.speed == 1) {
                for (float x = a.x; x < b.x; x += 10 * s)
                    dl->AddLine(ImVec2(x, y), ImVec2(std::min(b.x, x + 6 * s), y),
                                IM_COL32(93, 93, 93, 255), s);
            } else {
                dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), kCurveGrid, s);
            }
            const float lw = k::TextWidth(line.label, k::Role::Small) * s;
            k::PaintText(dl, k::Role::Small, line.label, ImVec2(a.x - 8 * s - lw, y - 7 * s), 14,
                         kCurveAxisText);
        }
        for (int i = 0; i < int(shown.size()); ++i) {
            const float kx = time_x(shown[std::size_t(i)].time);
            dl->AddLine(ImVec2(kx, graph_top), ImVec2(kx, box1.y),
                        i == speed_sel_ ? kCurveKeyOn : kCurveGrid);
        }
    }
    // The camera lane: the shot's cameras, a click selects one (as in the camera graph).
    if (graph && matching && rail_part_visible(smask, kPartCams)) {
        const auto& cams = graph->graph_keys();
        dl->PushClipRect(card.at(kCurvePlotX + 1, kCurveCamsY), card.at(card.plot_r, card.graph_y - 1),
                         true);
        for (unsigned i = 0; i < cams.size(); ++i) {
            if (cams[i].time < -1e-6 || cams[i].time > shot + 1e-6)
                continue;
            char id[32], tip[64];
            std::snprintf(id, sizeof(id), "##curve-speed-cam-%u", i);
            std::snprintf(tip, sizeof(tip), "Camera %u at %.2f s", i + 1, cams[i].time);
            if (curve_chip(id, card, time_x(cams[i].time), int(i) + 1,
                           state.selected_camera == i, !can_select, tip) &&
                state.selected_camera != i)
                request_curve(EditorAction::SelectCurveCamera, *graph, i);
        }
        dl->PopClipRect();
    }
    dl->PushClipRect(ImVec2(box0.x, graph_top), box1, true);
    // Kara Speed curve: silver #D4D4D8 1.5 px polyline, no area fill, silver/white diamonds.
    constexpr ImU32 kSpeedSilver = IM_COL32(212, 212, 216, 255);
    if (shown.empty()) {
        const char* hint = "Plays at 1x. Double-click here to add a speed key.";
        const float w = k::TextWidth(hint, k::Role::Body) * s;
        k::PaintText(dl, k::Role::Body, hint, ImVec2((a.x + b.x - w) * .5f, speed_y(1.0) - 24 * s),
                     15, t::U32(t::text_muted));
        dl->AddLine(ImVec2(a.x, speed_y(1.0)), ImVec2(b.x, speed_y(1.0)), kSpeedSilver, 1.5f * s);
    } else {
        const auto pts = sc::points(shown.data(), shown.size(), shot);
        std::vector<ImVec2> line;
        line.reserve(pts.size() + 2);
        // The speed holds before the first key and after the last: the line runs edge to edge.
        if (!pts.empty())
            line.emplace_back(a.x, speed_y(pts.front().s));
        for (const auto& p : pts)
            line.emplace_back(time_x(p.t), speed_y(p.s));
        if (!pts.empty())
            line.emplace_back(b.x, speed_y(pts.back().s));
        dl->AddPolyline(line.data(), int(line.size()), kSpeedSilver, ImDrawFlags_None, 1.5f * s);
    }
    // Keys.
    int hover_key = -1;
    for (int i = 0; i < int(shown.size()); ++i) {
        const ImVec2 p(time_x(shown[std::size_t(i)].time), speed_y(shown[std::size_t(i)].speed));
        speed_points_.push_back(p);
        if (hovered && std::hypot(io.MousePos.x - p.x, io.MousePos.y - p.y) <= 7 * s)
            hover_key = i;
    }
    for (int i = 0; i < int(speed_points_.size()); ++i)
        key_circle(dl, speed_points_[std::size_t(i)], s, kSpeedSilver, i == speed_sel_);
    dl->PopClipRect();
    // The playhead: 2 px white over the ruler, the camera lane and the graph.
    curve_head(dl, card, time_x(now), box1.y);
    // The preview strip: the whole shot, its speed keys and the playhead.
    if (rail_part_visible(smask, kPartPreview)) {
        std::vector<double> times;
        for (const auto& key : shown)
            times.push_back(key.time);
        curve_strip(dl, card, 0.0, shot, 0.0, shot, now, times.data(), int(times.size()));
    }
    // The transport's previous / next key: select that speed key and move the playhead there.
    if (const int nav = std::exchange(g_curve_nav_request, 0); nav && key_count && idle) {
        int target = -1;
        if (nav > 0) {
            for (int i = 0; i < key_count && target < 0; ++i)
                if (keys[std::size_t(i)].time > now + .01)
                    target = i;
        } else {
            for (int i = key_count - 1; i >= 0 && target < 0; --i)
                if (keys[std::size_t(i)].time < now - .01)
                    target = i;
        }
        if (target >= 0) {
            speed_sel_ = target;
            speed_seen_time_ = keys[std::size_t(target)].time;
            if (can_select) {
                lite_shot_time_ = float(keys[std::size_t(target)].time);
                const auto anim_tl = editor_scene_anim_snapshot();
                if (state.stage && anim_tl) {
                    CameraPose p{};
                    p[0] = 1;
                    p[1] = std::clamp(keys[std::size_t(target)].time, 0.0, double(anim_tl->duration));
                    d.send(EditorAction::SceneAnimTimeline, 0, &p);
                }
            }
        }
    }
    g_curve_nav.key = selected ? speed_sel_ : -1;
    g_curve_nav.keys = key_count;
    g_curve_nav.none = "No speed keys";

    // Interaction: click selects (and starts a drag), a click on the empty
    // plot moves the playhead, a double-click there adds a key.
    if (speed_drag_.active) {
        auto& drag = speed_drag_;
        if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            drag = {};
        } else {
            const float dx = io.MousePos.x - drag.press_x, dy = io.MousePos.y - drag.press_y;
            drag.moved |= std::abs(dx) >= 3 * s || std::abs(dy) >= 3 * s;
            if (drag.moved) {
                const std::size_t i = std::size_t(drag.index);
                const double low = i > 0 ? keys[i - 1].time + sc::kSpeedKeyGap : 0.0;
                const double high = i + 1 < keys.size()
                                        ? keys[i + 1].time - sc::kSpeedKeyGap
                                        : std::max(shot, keys.back().time);
                const double time =
                    io.KeyShift ? drag.press_time
                                : drag.press_time + double(dx / std::max(1.f, time_right - time_left)) * shot;
                drag.time = std::round(std::clamp(time, std::min(low, high), std::max(low, high)) *
                                       10000.0) /
                            10000.0;
                double speed = std::round(std::clamp(y_speed(io.MousePos.y), sc::kSpeedMin,
                                                     sc::kSpeedMax) * 100.0) / 100.0;
                if (std::abs(speed - 1.0) <= 0.03)
                    speed = 1.0;
                drag.speed = std::clamp(speed, sc::kSpeedMin, sc::kSpeedMax);
                SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            }
            if (!IsMouseDown(ImGuiMouseButton_Left)) {
                if (drag.moved && (drag.time != drag.press_time || drag.speed != drag.press_speed)) {
                    CameraPose p{};
                    p[0] = double(sc::kOpEdit);
                    p[1] = drag.time;
                    p[2] = drag.speed;
                    if (editable && d.send(EditorAction::SceneAnimSpeed, double(drag.index), &p)) {
                        speed_pending_time_ = drag.time;
                        speed_pending_frames_ = 60;
                    }
                }
                drag = {};
            }
        }
    } else if (hovered && IsMouseDoubleClicked(ImGuiMouseButton_Left) && hover_key < 0 &&
               io.MousePos.y >= graph_top) {
        if (editable && key_count < int(sc::kMaxKeys))
            send(0, sc::kOpAdd, std::round(x_time(io.MousePos.x) * 10000.0) / 10000.0, 0,
                 double(sc::kEaseSmooth));
    } else if (hovered && IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_key >= 0) {
            speed_sel_ = hover_key;
            speed_seen_time_ = keys[std::size_t(hover_key)].time;
            if (editable) {
                speed_drag_.active = true;
                speed_drag_.moved = false;
                speed_drag_.index = hover_key;
                speed_drag_.time = speed_drag_.press_time = keys[std::size_t(hover_key)].time;
                speed_drag_.speed = speed_drag_.press_speed = keys[std::size_t(hover_key)].speed;
                speed_drag_.press_x = io.MousePos.x;
                speed_drag_.press_y = io.MousePos.y;
            }
        } else if (can_select) {
            const double t_new = x_time(io.MousePos.x);
            lite_shot_time_ = float(t_new);
            const auto anim_tl = editor_scene_anim_snapshot();
            if (state.stage && anim_tl) {
                CameraPose p{};
                p[0] = 1;
                p[1] = std::clamp(t_new, 0.0, double(anim_tl->duration));
                d.send(EditorAction::SceneAnimTimeline, 0, &p);
            }
        }
    }
    if (hover_key >= 0 && !speed_drag_.active) {
        const auto& key = shown[std::size_t(hover_key)];
        char tip[64];
        std::snprintf(tip, sizeof(tip), "%.2f s \xC2\xB7 %.2fx \xC2\xB7 %s", key.time, key.speed,
                      kEaseNames[std::min<std::uint32_t>(key.ease, sc::kEases - 1)]);
        k::ShowTooltip(tip);
    } else if (speed_drag_.active && speed_drag_.moved) {
        char tip[48];
        std::snprintf(tip, sizeof(tip), "%.2f s \xC2\xB7 %.2fx", speed_drag_.time,
                      speed_drag_.speed);
        k::ShowTooltip(tip);
    }
    // Delete / Backspace remove the selected key.
    const bool dock_hot =
        IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if (dock_hot && !io.WantTextInput && editable && selected && idle &&
        (IsKeyPressed(ImGuiKey_Delete, false) || IsKeyPressed(ImGuiKey_Backspace, false)) &&
        send(double(speed_sel_), sc::kOpDelete))
        speed_sel_ = -1;

    // Only a blocking state reads in the graph; the how-to lines are in the (i) card.
    const char* reason = locked          ? "Finish recording to edit curves"
                         : viewer        ? "Read-only: the host made you a Viewer in this Stage Collab room."
                         : !timing       ? "Open a shot to edit its speed curve"
                         : !can_select   ? "Pause playback to edit curves"
                                         : nullptr;
    draw_curve_rail_footer(state, list, reason, can_select, matching, locked);
}
} // namespace dolly
