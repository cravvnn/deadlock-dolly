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
    return channel == 0   ? 0xF0525Au
           : channel == 1 ? 0x7DC242u
           : channel == 2 ? 0x4C8DF6u
                          : kAnimCurveColors[channel % 9];
}
// Kara #graph key diamonds, hollow silver Bezier handles, and 10x8 rounded white playhead cap.
// Unselected keys are channel-colored diamonds with a crisp #0F1012 rim; the selected key is a
// white diamond (4.75 px radius, 2 px #0F1012 rim).
constexpr float kKeyDot = 3.75f, kKeyDotChosen = 5.0f, kHandleDot = 3.0f;
void key_circle(ImDrawList* draw, ImVec2 p, float s, ImU32 fill, bool chosen) {
    const float r = (chosen ? kKeyDotChosen : kKeyDot) * s;
    const ImVec2 d[]{ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                     ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
    draw->AddConvexPolyFilled(d, 4, chosen ? rail_theme::U32(255, 255, 255, 255) : fill);
    draw->AddPolyline(d, 4, rail_theme::U32(15, 16, 18, 255), ImDrawFlags_Closed,
                      (chosen ? 2.0f : 1.5f) * s);
}
// Kara hollow silver Bezier handle: #0F1012 fill with #D4D4D8 1.25 px stroke (white on hover/drag).
void handle_dot(ImDrawList* draw, ImVec2 p, ImVec2 key, float s, bool hot, bool grabbed) {
    (void)key;
    const float r = kHandleDot * s;
    if (hot || grabbed)
        draw->AddCircle(p, r + 2.25f * s,
                        ImGui::GetColorU32(ImVec4(1, 1, 1, grabbed ? .9f : .55f)), 20, 1.25f * s);
    draw->AddCircleFilled(p, r, rail_theme::U32(15, 16, 18, 255), 16);
    draw->AddCircle(p, r,
                    (hot || grabbed) ? rail_theme::U32(255, 255, 255, 255) : rail_theme::U32(212, 212, 216, 255),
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

// ============================================================================
// Kara Curves v5 shared chrome (1:1 with docs/collab/prototype/index.html)
// ============================================================================
struct KaraCurveLayout {
    ImVec2 o{};
    float s = 1.f;
    float win_w = 1120.f;
    float win_h = 359.f;
    float left_x = 20.f;
    float right_x = 1100.f;
    float gutter_w = 184.f;
    float track_x = 204.f;
    float track_end = 1078.f;
    float time_left = 224.f;
    float time_right = 1058.f;
    float top_y = 10.f;
    float ruler_y = 59.f;
    float ruler_h = 20.f;
    float cams_y = 79.f;
    float cams_h = 32.f;
    float graph_y = 111.f;
    float graph_bot = 255.f;
    float preview_y = 275.f;
    float preview_h = 20.f;
    float bottom_y = 311.f;
    bool show_cams = true;
    bool show_side = true;
    bool show_preview = true;

    ImVec2 pt(float x, float y) const noexcept { return ImVec2(o.x + x * s, o.y + y * s); }
};

KaraCurveLayout compute_kara_curve_layout(ImVec2 o, float s, float win_w, float win_h,
                                          std::uint64_t mask, float lane_h, bool fullscreen,
                                          bool want_cams) {
    KaraCurveLayout L;
    L.o = o;
    L.s = s;
    L.win_w = std::max(720.f, win_w);
    L.win_h = std::max(260.f, win_h);
    L.left_x = 20.f;
    L.right_x = L.win_w - 20.f;
    L.gutter_w = 184.f;
    L.track_x = L.left_x + L.gutter_w;
    L.show_side = rail_part_visible(mask, kPartSide) && !fullscreen;
    L.track_end = L.show_side ? (L.right_x - 22.f) : L.right_x;
    L.time_left = L.track_x + 20.f;
    L.time_right = std::max(L.time_left + 40.f, L.track_end - 20.f);
    L.top_y = 10.f;
    L.ruler_y = 59.f;
    L.ruler_h = 20.f;
    L.show_cams = want_cams && rail_part_visible(mask, kPartCams);
    L.cams_y = L.ruler_y + L.ruler_h;
    L.cams_h = L.show_cams ? std::clamp(lane_h, 24.f, 64.f) : 0.f;
    L.graph_y = L.cams_y + L.cams_h;
    L.show_preview = rail_part_visible(mask, kPartPreview);
    L.bottom_y = L.win_h - 48.f;
    L.preview_h = 20.f;
    L.preview_y = L.show_preview ? (L.bottom_y - 16.f - L.preview_h) : L.bottom_y;
    L.graph_bot = std::max(L.graph_y + 80.f, L.show_preview ? (L.preview_y - 20.f) : (L.bottom_y - 16.f));
    return L;
}

void kara_curve_ruler_step(double pps, double& major_sec, double& minor_sec) {
    static constexpr double kSteps[][2]{{0.25, 0.05}, {0.5, 0.1},  {1.0, 0.25},  {2.0, 0.5},
                                        {5.0, 1.0},   {10.0, 2.0}, {15.0, 5.0},  {30.0, 10.0},
                                        {60.0, 15.0}, {120.0, 30.0}, {300.0, 60.0}};
    for (const auto& st : kSteps) {
        if (st[0] * pps >= 90.0) {
            major_sec = st[0];
            minor_sec = st[1];
            return;
        }
    }
    major_sec = 300.0;
    minor_sec = 60.0;
}

int kara_curve_nice_ticks(double lo, double hi, double* out, int max_out) {
    const double span = hi - lo;
    if (!(span > 1e-9) || max_out <= 0)
        return 0;
    const double raw = span / 3.2;
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    const double norm = raw / mag;
    const double step = (norm <= 1.2 ? 1.0 : norm <= 2.4 ? 2.0 : norm <= 5.5 ? 5.0 : 10.0) * mag;
    const double first = std::ceil(lo / step - 1e-9) * step;
    int n = 0;
    for (double v = first; v <= hi + step * 1e-6 && n < max_out; v += step)
        out[n++] = std::abs(v) < step * 1e-6 ? 0.0 : v;
    return n;
}

void kara_format_axis_tick(char* out, std::size_t cap, double v, bool ratio, bool face) {
    if (std::abs(v) < 1e-6)
        v = 0.0;
    if (face)
        std::snprintf(out, cap, "%.0f", v);
    else if (ratio)
        std::snprintf(out, cap, "%.2f", v);
    else if (std::abs(v - std::round(v)) < 1e-3 || std::abs(v) >= 100.0)
        std::snprintf(out, cap, "%.0f", v);
    else
        std::snprintf(out, cap, "%.1f", v);
}

void kara_format_gutter_val(char* out, std::size_t cap, double v, bool ratio, bool face) {
    if (std::abs(v) < 1e-6)
        v = 0.0;
    if (face)
        std::snprintf(out, cap, "%.0f", v);
    else if (ratio)
        std::snprintf(out, cap, "%.2f", v);
    else if (std::abs(v) >= 100.0 || std::abs(v - std::round(v)) < 0.05)
        std::snprintf(out, cap, "%.0f", v);
    else
        std::snprintf(out, cap, "%.1f", v);
}

// Exact Kara I.video outline (18x18 viewBox: rounded 10x10 body + right lens trapezoid).
void draw_kara_video_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw) {
    const float u = size / 18.f;
    const float ox = center.x - 9.f * u;
    const float oy = center.y - 9.f * u;
    auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
    dl->AddRect(P(2.0f, 4.0f), P(12.0f, 14.0f), col, 1.5f * u, 0, sw);
    const ImVec2 lens[4]{P(12.0f, 7.5f), P(16.6f, 4.9f), P(16.6f, 13.1f), P(12.0f, 10.5f)};
    dl->AddPolyline(lens, 4, col, ImDrawFlags_None, sw);
}

// Exact Kara I.camera outline (18x18 viewBox) for the left Cam A gutter label.
void draw_kara_camera_outline(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw) {
    const float u = size / 18.f;
    const float ox = center.x - 9.f * u;
    const float oy = center.y - 9.f * u;
    auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
    const ImVec2 body[8]{P(2.0f, 5.8f), P(5.0f, 5.8f), P(6.3f, 3.8f), P(11.7f, 3.8f),
                         P(13.0f, 5.8f), P(16.0f, 5.8f), P(16.0f, 14.2f), P(2.0f, 14.2f)};
    dl->AddPolyline(body, 8, col, ImDrawFlags_Closed, sw);
    dl->AddCircle(P(9.0f, 9.9f), 2.55f * u, col, 16, sw);
}

// Exact Kara I.expand / I.shrink diagonal double-arrow icon (18x18 viewBox).
void draw_kara_expand_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw,
                           bool shrink) {
    const float u = size / 18.f;
    const float ox = center.x - 9.f * u;
    const float oy = center.y - 9.f * u;
    auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
    if (!shrink) {
        const ImVec2 a1[3]{P(10.5f, 3.5f), P(14.5f, 3.5f), P(14.5f, 7.5f)};
        dl->AddPolyline(a1, 3, col, ImDrawFlags_None, sw);
        dl->AddLine(P(14.5f, 3.5f), P(10.0f, 8.0f), col, sw);
        const ImVec2 a2[3]{P(7.5f, 14.5f), P(3.5f, 14.5f), P(3.5f, 10.5f)};
        dl->AddPolyline(a2, 3, col, ImDrawFlags_None, sw);
        dl->AddLine(P(3.5f, 14.5f), P(8.0f, 10.0f), col, sw);
    } else {
        const ImVec2 a1[3]{P(10.0f, 4.0f), P(10.0f, 8.0f), P(14.0f, 8.0f)};
        dl->AddPolyline(a1, 3, col, ImDrawFlags_None, sw);
        dl->AddLine(P(14.5f, 3.5f), P(10.0f, 8.0f), col, sw);
        const ImVec2 a2[3]{P(8.0f, 14.0f), P(8.0f, 10.0f), P(4.0f, 10.0f)};
        dl->AddPolyline(a2, 3, col, ImDrawFlags_None, sw);
        dl->AddLine(P(3.5f, 14.5f), P(8.0f, 10.0f), col, sw);
    }
}

void draw_kara_trash_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw) {
    const float u = size / 18.f;
    const float ox = center.x - 9.f * u;
    const float oy = center.y - 9.f * u;
    auto P = [&](float x, float y) { return ImVec2(ox + x * u, oy + y * u); };
    dl->AddLine(P(3.5f, 5.2f), P(14.5f, 5.2f), col, sw);
    const ImVec2 lid[4]{P(6.8f, 5.2f), P(6.8f, 3.4f), P(11.2f, 3.4f), P(11.2f, 5.2f)};
    dl->AddPolyline(lid, 4, col, ImDrawFlags_None, sw);
    const ImVec2 cup[4]{P(4.8f, 5.2f), P(5.5f, 14.4f), P(12.5f, 14.4f), P(13.2f, 5.2f)};
    dl->AddPolyline(cup, 4, col, ImDrawFlags_None, sw);
    dl->AddLine(P(7.5f, 7.6f), P(7.7f, 12.2f), col, sw);
    dl->AddLine(P(10.5f, 7.6f), P(10.3f, 12.2f), col, sw);
}

void draw_kara_undo_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw,
                         bool redo) {
    const float u = size / 18.f;
    const float dir = redo ? 1.f : -1.f;
    auto P = [&](float dx, float dy) { return ImVec2(center.x + dx * dir * u, center.y + dy * u); };
    const ImVec2 head[3]{P(1.4f, -4.4f), P(4.4f, -1.6f), P(1.4f, 1.2f)};
    dl->AddPolyline(head, 3, col, ImDrawFlags_None, sw);
    const ImVec2 arc[5]{P(4.2f, -1.6f), P(-2.2f, -1.6f), P(-4.5f, 0.2f), P(-4.5f, 3.0f),
                        P(-1.8f, 4.4f)};
    dl->AddPolyline(arc, 5, col, ImDrawFlags_None, sw);
}

void draw_kara_transport_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col, int kind) {
    const float sw = 1.35f * s;
    switch (kind) {
    case 0: // |<
        dl->AddLine(ImVec2(c.x - 4.5f * s, c.y - 4.5f * s), ImVec2(c.x - 4.5f * s, c.y + 4.5f * s),
                    col, sw);
        dl->AddTriangle(ImVec2(c.x - 2.f * s, c.y), ImVec2(c.x + 4.5f * s, c.y - 4.2f * s),
                        ImVec2(c.x + 4.5f * s, c.y + 4.2f * s), col, sw);
        break;
    case 1: { // <
        const ImVec2 p[3]{ImVec2(c.x + 2.2f * s, c.y - 4.2f * s), ImVec2(c.x - 2.2f * s, c.y),
                          ImVec2(c.x + 2.2f * s, c.y + 4.2f * s)};
        dl->AddPolyline(p, 3, col, ImDrawFlags_None, sw);
        break;
    }
    case 2: // play triangle (hollow outline matching Kara)
        dl->AddTriangle(ImVec2(c.x - 3.5f * s, c.y - 4.8f * s), ImVec2(c.x + 4.8f * s, c.y),
                        ImVec2(c.x - 3.5f * s, c.y + 4.8f * s), col, sw);
        break;
    case 3: { // >
        const ImVec2 p[3]{ImVec2(c.x - 2.2f * s, c.y - 4.2f * s), ImVec2(c.x + 2.2f * s, c.y),
                          ImVec2(c.x - 2.2f * s, c.y + 4.2f * s)};
        dl->AddPolyline(p, 3, col, ImDrawFlags_None, sw);
        break;
    }
    case 4: // >|
        dl->AddTriangle(ImVec2(c.x + 2.f * s, c.y), ImVec2(c.x - 4.5f * s, c.y - 4.2f * s),
                        ImVec2(c.x - 4.5f * s, c.y + 4.2f * s), col, sw);
        dl->AddLine(ImVec2(c.x + 4.5f * s, c.y - 4.5f * s), ImVec2(c.x + 4.5f * s, c.y + 4.5f * s),
                    col, sw);
        break;
    case 5: { // loop arrows
        const ImVec2 top[4]{ImVec2(c.x - 4.5f * s, c.y - 1.f * s),
                            ImVec2(c.x - 4.5f * s, c.y - 3.5f * s),
                            ImVec2(c.x + 3.5f * s, c.y - 3.5f * s),
                            ImVec2(c.x + 1.5f * s, c.y - 5.5f * s)};
        dl->AddPolyline(top, 4, col, ImDrawFlags_None, sw);
        const ImVec2 bot[4]{ImVec2(c.x + 4.5f * s, c.y + 1.f * s),
                            ImVec2(c.x + 4.5f * s, c.y + 3.5f * s),
                            ImVec2(c.x - 3.5f * s, c.y + 3.5f * s),
                            ImVec2(c.x - 1.5f * s, c.y + 5.5f * s)};
        dl->AddPolyline(bot, 4, col, ImDrawFlags_None, sw);
        break;
    }
    case 6: // pause bars
        dl->AddRectFilled(ImVec2(c.x - 3.8f * s, c.y - 4.5f * s),
                          ImVec2(c.x - 1.2f * s, c.y + 4.5f * s), col, 1.f * s);
        dl->AddRectFilled(ImVec2(c.x + 1.2f * s, c.y - 4.5f * s),
                          ImVec2(c.x + 3.8f * s, c.y + 4.5f * s), col, 1.f * s);
        break;
    default:
        break;
    }
}

void kara_draw_side_resizer(ImDrawList* dl, const KaraCurveLayout& L, RailDesignState& d) {
    if (!L.show_side)
        return;
    namespace k = rail_kit;
    namespace t = rail_theme;
    const float s = L.s;
    const auto& io = ImGui::GetIO();
    const float side_x = L.right_x - 16.f;
    const ImVec2 s_min = L.pt(side_x, L.ruler_y);
    const ImVec2 s_max = L.pt(side_x + 16.f, L.graph_bot);
    d.bar_part_rects[kPartSide] = ImVec4(s_min.x, s_min.y, s_max.x, s_max.y);
    ImGui::SetCursorScreenPos(s_min);
    ImGui::InvisibleButton("##kara-curve-side-resizer",
                           ImVec2(16.f * s, std::max(16.f, L.graph_bot - L.ruler_y) * s));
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
                      rail_theme::U32(52, 52, 58, 255), 6.f * s);
    const float kcx = (s_min.x + s_max.x) * 0.5f;
    const ImU32 kcol = t::U32(shov || d.bar_side_dragging ? t::text_primary : t::text_muted);
    for (float ky : {s_min.y + 8.f * s, s_max.y - 8.f * s}) {
        dl->AddCircleFilled(ImVec2(kcx, ky), 7.f * s, t::U32(t::bg_field_soft), 18);
        dl->AddCircle(ImVec2(kcx, ky), 7.f * s, kcol, 18, s);
    }
    if (shov && !d.bar_side_dragging)
        k::ShowTooltip("Drag to resize curve height (double-click to reset).");
}

void kara_draw_curve_preview(ImDrawList* dl, const KaraCurveLayout& L, RailDesignState& d,
                             double full_start, double full_end, double& view_start,
                             double& view_end, double playhead,
                             const std::vector<double>& key_times, bool zoomable,
                             bool& fitted_out) {
    fitted_out = false;
    if (!L.show_preview)
        return;
    namespace k = rail_kit;
    namespace t = rail_theme;
    const float s = L.s;
    const auto& io = ImGui::GetIO();
    const float bx0 = L.track_x;
    const float bx1 = L.track_end;
    const float bw = std::max(40.f, bx1 - bx0);
    const float by = L.preview_y;
    const float bh = L.preview_h;
    const float rad = bh * 0.5f * s;
    const ImVec2 b_min = L.pt(bx0, by);
    const ImVec2 b_max = L.pt(bx1, by + bh);
    d.bar_part_rects[kPartPreview] = ImVec4(b_min.x, b_min.y, b_max.x, b_max.y);

    const double full_span = std::max(1e-6, full_end - full_start);
    const double min_span = std::min(full_span, 0.05);
    auto bar_thumb = [&](float& tx0, float& tx1) {
        const float u0 = float(std::clamp((view_start - full_start) / full_span, 0.0, 1.0));
        const float u1 = float(std::clamp((view_end - full_start) / full_span, 0.0, 1.0));
        const float min_w = std::min(bw, 44.f);
        tx0 = bx0 + u0 * bw;
        tx1 = bx0 + u1 * bw;
        if (tx1 - tx0 < min_w) {
            const float mid = (tx0 + tx1) * 0.5f;
            tx0 = std::clamp(mid - min_w * 0.5f, bx0, bx1 - min_w);
            tx1 = tx0 + min_w;
        }
    };

    float tx0 = bx0, tx1 = bx1;
    bar_thumb(tx0, tx1);

    ImGui::SetCursorScreenPos(b_min);
    ImGui::InvisibleButton("##kara-curve-preview-bar", ImVec2(bw * s, bh * s));
    const bool bar_hov = ImGui::IsItemHovered();
    int bar_part = 0;
    if (bar_hov) {
        const float mx_d = (io.MousePos.x - L.o.x) / s;
        if (std::abs(mx_d - (tx0 + 9.f)) <= 12.f)
            bar_part = 2;
        else if (std::abs(mx_d - (tx1 - 9.f)) <= 12.f)
            bar_part = 3;
        else if (mx_d >= tx0 && mx_d <= tx1)
            bar_part = 1;
    }
    if (zoomable) {
        if (bar_hov && ImGui::IsMouseDoubleClicked(0)) {
            view_start = full_start;
            view_end = full_end;
            d.curve_bar_drag = 0;
            fitted_out = true;
        } else if (bar_hov && ImGui::IsMouseClicked(0)) {
            if (bar_part != 0) {
                d.curve_bar_drag = bar_part;
                d.curve_bar_press_x = io.MousePos.x;
                d.curve_bar_start = view_start;
                d.curve_bar_end = view_end;
            } else {
                const float mx_d = (io.MousePos.x - L.o.x) / s;
                const double w = std::max(min_span, view_end - view_start);
                const double center = full_start + std::clamp(double(mx_d - bx0) / bw, 0.0, 1.0) * full_span;
                view_start = std::clamp(center - w * 0.5, full_start, std::max(full_start, full_end - w));
                view_end = view_start + w;
                d.curve_bar_drag = 1;
                d.curve_bar_press_x = io.MousePos.x;
                d.curve_bar_start = view_start;
                d.curve_bar_end = view_end;
            }
        }
        if (d.curve_bar_drag != 0) {
            if (ImGui::IsMouseDown(0)) {
                const double dt = double((io.MousePos.x - d.curve_bar_press_x) / (bw * s)) * full_span;
                if (d.curve_bar_drag == 1) {
                    const double w = std::max(min_span, d.curve_bar_end - d.curve_bar_start);
                    view_start = std::clamp(d.curve_bar_start + dt, full_start,
                                            std::max(full_start, full_end - w));
                    view_end = view_start + w;
                } else if (d.curve_bar_drag == 2) {
                    view_start = std::clamp(d.curve_bar_start + dt, full_start,
                                            std::max(full_start, d.curve_bar_end - min_span));
                    view_end = d.curve_bar_end;
                } else if (d.curve_bar_drag == 3) {
                    view_start = d.curve_bar_start;
                    view_end = std::clamp(d.curve_bar_end + dt,
                                          std::min(full_end, d.curve_bar_start + min_span), full_end);
                }
            } else {
                d.curve_bar_drag = 0;
            }
        }
        if (d.curve_bar_drag == 2 || d.curve_bar_drag == 3 || (bar_hov && (bar_part == 2 || bar_part == 3)))
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (d.curve_bar_drag == 1 || (bar_hov && bar_part == 1))
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        bar_thumb(tx0, tx1);
    }

    dl->AddRectFilled(b_min, b_max, t::U32(t::bg_field), rad);
    dl->AddRect(b_min, b_max, t::U32(t::border_default), rad, 0, s);
    // Keyframe ticks inside the preview bar.
    for (double kt : key_times) {
        const float u = float(std::clamp((kt - full_start) / full_span, 0.0, 1.0));
        const float kx = bx0 + 18.f + u * std::max(1.f, bw - 36.f);
        dl->AddLine(L.pt(kx, by + 5.f), L.pt(kx, by + bh - 5.f), rail_theme::U32(180, 180, 188, 220), s);
    }
    // View window outline + round 18x18 handles.
    dl->AddRect(L.pt(tx0, by + 1.f), L.pt(tx1, by + bh - 1.f),
                t::U32(bar_hov || d.curve_bar_drag ? t::text_hover : t::text_muted), 9.f * s, 0, s);
    for (int hi = 0; hi < 2; ++hi) {
        const float hx = hi == 0 ? (tx0 + 9.f) : (tx1 - 9.f);
        const bool hhot = d.curve_bar_drag == (hi + 2) || (bar_hov && bar_part == (hi + 2));
        dl->AddCircleFilled(L.pt(hx, by + bh * 0.5f), 9.f * s, t::U32(t::bg_field_soft), 20);
        dl->AddCircle(L.pt(hx, by + bh * 0.5f), 9.f * s,
                      hhot ? t::U32(t::text_primary) : rail_theme::U32(148, 148, 148, 255), 20, s);
    }
    // Playhead tick on preview bar.
    const float pu = float(std::clamp((playhead - full_start) / full_span, 0.0, 1.0));
    const float px = bx0 + 18.f + pu * std::max(1.f, bw - 36.f);
    dl->AddLine(L.pt(px, by - 2.f), L.pt(px, by + bh + 2.f), t::U32(t::playhead), 2.f * s);
    if (bar_hov && d.curve_bar_drag == 0 && zoomable)
        k::ShowTooltip("Drag window to pan \xC2\xB7 Drag round ends to zoom \xC2\xB7 Double-click to fit.");
}

struct KaraCurveRulerResult {
    bool start_scrub = false;
    bool double_clicked = false;
};

KaraCurveRulerResult kara_draw_curve_ruler(ImDrawList* dl, const KaraCurveLayout& L,
                                           double view_start, double view_end, double span_start,
                                           double span_end, bool can_scrub) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    KaraCurveRulerResult res;
    const float s = L.s;
    const double view_span = std::max(1e-6, view_end - view_start);
    auto x_of = [&](double tv) -> float {
        return L.time_left + float((tv - view_start) / view_span) * (L.time_right - L.time_left);
    };

    // #ruler dark band spanning left gutter + track, plus vertical gutter divider down to graph_bot.
    dl->AddRectFilled(L.pt(L.left_x, L.ruler_y), L.pt(L.track_end, L.ruler_y + L.ruler_h),
                      rail_theme::U32(23, 23, 23, 255));
    dl->AddLine(L.pt(L.left_x, L.ruler_y + L.ruler_h), L.pt(L.track_end, L.ruler_y + L.ruler_h),
                t::U32(t::border_default), s);
    dl->AddLine(L.pt(L.track_x, L.ruler_y), L.pt(L.track_x, L.graph_bot),
                t::U32(t::border_default), s);

    // Translucent blue shot span bar + bright 2px silver end caps (Kara #ruler).
    dl->PushClipRect(L.pt(L.track_x, L.ruler_y), L.pt(L.track_end, L.ruler_y + L.ruler_h), true);
    if (span_end > span_start) {
        const float xa = x_of(span_start);
        const float xb = x_of(span_end);
        const float ca = std::max(L.track_x, xa);
        const float cb = std::min(L.track_end, xb);
        if (cb > ca)
            dl->AddRectFilled(L.pt(ca, L.ruler_y), L.pt(cb, L.ruler_y + L.ruler_h - 1.f),
                              rail_theme::U32(47, 92, 183, 107));
        if (xa >= L.track_x - 2.f && xa <= L.track_end + 2.f)
            dl->AddRectFilled(L.pt(xa - 1.f, L.ruler_y), L.pt(xa + 1.f, L.ruler_y + L.ruler_h - 1.f),
                              rail_theme::U32(212, 212, 216, 255));
        if (xb >= L.track_x - 2.f && xb <= L.track_end + 2.f)
            dl->AddRectFilled(L.pt(xb - 1.f, L.ruler_y), L.pt(xb + 1.f, L.ruler_y + L.ruler_h - 1.f),
                              rail_theme::U32(212, 212, 216, 255));
    }

    // Major & minor ticks + labels (0 s, 10 s, 20 s, ...).
    const double pps = double(L.time_right - L.time_left) / view_span;
    double major_sec = 10.0, minor_sec = 2.0;
    kara_curve_ruler_step(pps, major_sec, minor_sec);
    const double t_min = view_start - (double(L.time_left - L.track_x) / std::max(1e-6, pps));
    const double t_max = view_end + (double(L.track_end - L.time_right) / std::max(1e-6, pps));
    const double first_minor = std::floor(t_min / minor_sec) * minor_sec;
    for (int iter = 0; iter < 400; ++iter) {
        const double tv = first_minor + iter * minor_sec;
        if (tv > t_max + minor_sec * 0.5)
            break;
        if (tv < -1e-6)
            continue;
        const float tx = x_of(tv);
        if (tx < L.track_x || tx > L.track_end)
            continue;
        const double rem = std::abs(tv - std::round(tv / major_sec) * major_sec);
        const bool is_major = rem < minor_sec * 0.15;
        const float tick_h = is_major ? 6.f : 3.f;
        dl->AddLine(L.pt(tx, L.ruler_y + L.ruler_h - tick_h), L.pt(tx, L.ruler_y + L.ruler_h),
                    is_major ? rail_theme::U32(110, 110, 120, 220) : rail_theme::U32(72, 72, 80, 180), s);
        if (is_major) {
            char lbl[24];
            if (major_sec < 1.0)
                std::snprintf(lbl, sizeof(lbl), "%.2g s", std::abs(tv) < 1e-6 ? 0.0 : tv);
            else
                std::snprintf(lbl, sizeof(lbl), "%.0f s", std::abs(tv) < 1e-6 ? 0.0 : tv);
            const float lw = k::TextWidth(lbl, k::Role::Small);
            if (tx + 4.f + lw <= L.track_end - 4.f)
                k::PaintText(dl, k::Role::Small, lbl, L.pt(tx + 4.f, L.ruler_y + 3.5f), 11.f,
                             rail_theme::U32(168, 168, 176, 255));
        }
    }
    dl->PopClipRect();

    // Ruler scrub & double-click Fit hit target.
    ImGui::SetCursorScreenPos(L.pt(L.track_x, L.ruler_y));
    ImGui::InvisibleButton("##kara-curve-ruler-hit",
                           ImVec2(std::max(1.f, L.track_end - L.track_x) * s, L.ruler_h * s));
    if (ImGui::IsItemHovered()) {
        if (can_scrub)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            res.double_clicked = true;
        else if (can_scrub && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            res.start_scrub = true;
    }
    return res;
}

// Kara #cams lane for Curves: left gutter label + PAVA-spaced numbered chips.
// Returns clicked key index (0..n-1) or -1.
int kara_draw_curve_cams(ImDrawList* dl, const KaraCurveLayout& L, RailDesignState& d,
                         const char* lane_label, bool is_camera_lane,
                         const std::vector<double>& times, int active_idx, double view_start,
                         double view_end, bool interactive) {
    if (!L.show_cams)
        return -1;
    namespace k = rail_kit;
    namespace t = rail_theme;
    const float s = L.s;
    const auto& io = ImGui::GetIO();
    d.bar_part_rects[kPartCams] = ImVec4(L.pt(L.left_x, L.cams_y).x, L.pt(L.left_x, L.cams_y).y,
                                         L.pt(L.track_end, L.cams_y + L.cams_h).x,
                                         L.pt(L.track_end, L.cams_y + L.cams_h).y);
    dl->AddLine(L.pt(L.left_x, L.cams_y + L.cams_h), L.pt(L.track_end, L.cams_y + L.cams_h),
                t::U32(t::border_default), s);
    // Left gutter: crisp outline icon + label (no lock on Curves).
    const float mid_y = L.cams_y + L.cams_h * 0.5f;
    if (is_camera_lane) {
        draw_kara_camera_outline(dl, L.pt(L.left_x + 11.f, mid_y), 16.f * s,
                                 t::U32(t::text_muted), 1.25f * s);
    } else {
        // Small diamond icon for Move/Face track
        const ImVec2 c = L.pt(L.left_x + 11.f, mid_y);
        const float r = 4.2f * s;
        const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                            ImVec2(c.x - r, c.y)};
        dl->AddPolyline(pts, 4, t::U32(t::text_muted), ImDrawFlags_Closed, 1.3f * s);
    }
    k::PaintText(dl, k::Role::Body, lane_label ? lane_label : "Cam A",
                 L.pt(L.left_x + 26.f, mid_y - 7.f), 13.f, t::U32(t::text_hover));

    const int n = int(times.size());
    if (n <= 0)
        return -1;
    const double view_span = std::max(1e-6, view_end - view_start);
    auto x_of = [&](double tv) -> float {
        return L.time_left + float((tv - view_start) / view_span) * (L.time_right - L.time_left);
    };
    const float up_extra = std::max(0.f, L.cams_h - 32.f);
    struct Chip {
        int idx;
        float true_x;
        float draw_x;
        float w;
        bool active;
        float tw;
    };
    std::vector<Chip> chips;
    chips.reserve(std::size_t(n));
    std::vector<float> off(std::size_t(n), 0.f);
    for (int i = 0; i < n; ++i) {
        char num[12];
        std::snprintf(num, sizeof(num), "%d", i + 1);
        const float tw = k::TextWidth(num, k::Role::Small);
        const bool act = (i == active_idx);
        const float base_w = act ? (36.f + up_extra * 0.14f) : (18.f + up_extra * 0.2f);
        const float cw = std::max(base_w, tw + (act ? 22.f : 10.f));
        const float cx = x_of(times[std::size_t(i)]);
        chips.push_back({i, cx, cx, cw, act, tw});
        if (i > 0)
            off[std::size_t(i)] =
                off[std::size_t(i - 1)] + (chips[std::size_t(i - 1)].w + cw) * 0.5f + 2.f;
    }
    struct Block {
        float s_sum;
        float w_sum;
        int cnt;
    };
    std::vector<Block> blocks;
    blocks.reserve(std::size_t(n));
    for (int i = 0; i < n; ++i) {
        const float kw = chips[std::size_t(i)].active ? 4.f : 1.f;
        Block b{(chips[std::size_t(i)].true_x - off[std::size_t(i)]) * kw, kw, 1};
        while (!blocks.empty() && blocks.back().s_sum / blocks.back().w_sum > b.s_sum / b.w_sum) {
            const Block q = blocks.back();
            blocks.pop_back();
            b.s_sum += q.s_sum;
            b.w_sum += q.w_sum;
            b.cnt += q.cnt;
        }
        blocks.push_back(b);
    }
    int bi = 0;
    for (const auto& b : blocks) {
        const float base = b.s_sum / b.w_sum;
        for (int ci = 0; ci < b.cnt; ++ci, ++bi)
            chips[std::size_t(bi)].draw_x = base + off[std::size_t(bi)];
    }

    int hovered_idx = -1;
    dl->PushClipRect(L.pt(L.track_x, L.cams_y), L.pt(L.track_end, L.cams_y + L.cams_h), true);
    for (const auto& ch : chips) {
        if (std::abs(ch.draw_x - ch.true_x) > 3.f && ch.true_x >= L.track_x - 2.f &&
            ch.true_x <= L.track_end + 2.f) {
            dl->AddLine(L.pt(ch.true_x, L.cams_y + L.cams_h - 4.f),
                        L.pt(ch.true_x, L.cams_y + L.cams_h), rail_theme::U32(139, 139, 147, 255), s);
        }
        if (ch.draw_x + ch.w * 0.5f < L.track_x - 8.f ||
            ch.draw_x - ch.w * 0.5f > L.track_end + 8.f)
            continue;
        const float chip_h = std::min(L.cams_h - 4.f, (ch.active ? 20.f : 18.f) + up_extra * 0.36f);
        const float chip_y0 = L.cams_y + (L.cams_h - chip_h) * 0.5f;
        const ImVec2 mn = L.pt(ch.draw_x - ch.w * 0.5f, chip_y0);
        const ImVec2 mx = L.pt(ch.draw_x + ch.w * 0.5f, chip_y0 + chip_h);
        const bool chov =
            ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
            io.MousePos.x >= mn.x && io.MousePos.x <= mx.x && io.MousePos.y >= mn.y &&
            io.MousePos.y <= mx.y;
        if (chov)
            hovered_idx = ch.idx;
        const ImU32 fill = ch.active ? t::U32(t::playhead)
                                     : t::U32(chov ? t::button_default : t::bg_field_soft);
        const ImU32 rim = ch.active ? t::U32(t::playhead)
                                    : t::U32(chov ? t::text_muted : t::check_on_rim);
        const ImU32 txt = ch.active ? t::U32(t::bg_surface)
                                    : t::U32(chov ? t::text_primary : t::text_muted);
        dl->AddRectFilled(mn, mx, fill, 4.f * s);
        dl->AddRect(mn, mx, rim, 4.f * s, 0, s);
        char num[12];
        std::snprintf(num, sizeof(num), "%d", ch.idx + 1);
        if (ch.active && is_camera_lane) {
            const float icon_w = 12.f;
            const float gap = 3.f;
            const float total_w = icon_w + gap + ch.tw;
            const float start_x = mn.x + (ch.w - total_w) * 0.5f * s;
            draw_kara_video_icon(dl, ImVec2(start_x + icon_w * 0.5f * s, (mn.y + mx.y) * 0.5f),
                                 12.f * s, txt, 1.25f * s);
            k::PaintText(dl, k::Role::Small, num,
                         ImVec2(start_x + (icon_w + gap) * s, mn.y + (chip_h - 13.f) * 0.5f * s),
                         13.f, txt);
        } else {
            k::PaintText(dl, k::Role::Small, num,
                         ImVec2(mn.x + (ch.w - ch.tw) * 0.5f * s, mn.y + (chip_h - 13.f) * 0.5f * s),
                         13.f, txt);
        }
    }
    dl->PopClipRect();
    if (hovered_idx >= 0) {
        char ctip[96];
        std::snprintf(ctip, sizeof(ctip), "%s %d \xC2\xB7 %.2f s\nClick to select.",
                      is_camera_lane ? "Camera" : "Key", hovered_idx + 1,
                      times[std::size_t(hovered_idx)]);
        k::ShowTooltip(ctip);
        if (interactive && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            return hovered_idx;
    }
    return -1;
}

struct KaraCurveTopArgs {
    double cur_time = 0.0;
    double tot_time = 0.0;
    const char* line2 = "";
    bool playing = false;
    bool can_play = false;
    bool can_step = false;
    bool loop_on = false;
    bool can_loop = false;
    bool is_speed = false;
    bool can_fit = true;
    // Speed-only controls:
    bool can_speed_add = false;
    bool can_speed_del = false;
    bool can_speed_reset = false;
};

struct KaraCurveTopActions {
    int transport_click = -1; // 0=|<, 1=<, 2=play/stop, 3=>, 4=>|, 5=loop
    bool fit_clicked = false;
    bool speed_add = false;
    bool speed_del = false;
    bool speed_reset = false;
};

KaraCurveTopActions kara_draw_curve_top(ImDrawList* dl, const KaraCurveLayout& L,
                                        RailDesignState& d, const EditorSnapshot& state,
                                        const KaraCurveTopArgs& args, unsigned sources_mask,
                                        int& curve_source, bool& curve_normalize,
                                        bool& curve_fullscreen, ImVec4& source_rect,
                                        ImVec4& norm_rect, ImVec4& fit_rect,
                                        ImVec4& frame_all_rect, ImVec4& fullscreen_rect,
                                        ImVec4* speed_rects, bool& source_changed) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    KaraCurveTopActions act;
    source_changed = false;
    const float s = L.s;
    const std::uint64_t mask = d.bar_hidden_mask;
    const float y = L.top_y;
    float tx = L.left_x;
    const bool locked = editor_recording_locks_cameras(editor_recording_status().state);

    // 1. [Camera | Move | Face] segmented pill
    source_rect = ImVec4();
    if (rail_part_visible(mask, kPartCurveSource)) {
        static constexpr const char* kSrcLabels[3]{"Camera", "Move", "Face"};
        static constexpr float kSrcW[3]{68.f, 56.f, 54.f};
        const float pill_w = 3.f + kSrcW[0] + 2.f + kSrcW[1] + 2.f + kSrcW[2] + 3.f;
        const ImVec2 p0 = L.pt(tx, y), p1 = L.pt(tx + pill_w, y + 34.f);
        source_rect = ImVec4(p0.x, p0.y, p1.x, p1.y);
        d.bar_part_rects[kPartCurveSource] = source_rect;
        dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(p0, p1, t::U32(t::border_chip), 6.f * s, 0, s);
        float sx = tx + 3.f;
        for (int si = 0; si < 3; ++si) {
            const bool avail = (sources_mask & (1u << si)) != 0;
            const bool active = (curve_source == si);
            const ImVec2 b0 = L.pt(sx, y + 3.f), b1 = L.pt(sx + kSrcW[si], y + 31.f);
            ImGui::SetCursorScreenPos(b0);
            char wid[32];
            std::snprintf(wid, sizeof(wid), "##kara-csrc-%d", si);
            const bool clk = ImGui::InvisibleButton(wid, ImVec2(kSrcW[si] * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered();
            if (active)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov && avail)
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const float tw = k::TextWidth(kSrcLabels[si], k::Role::BodyMedium);
            const ImU32 ink = !avail           ? t::U32(t::text_dim)
                              : active || hov  ? t::U32(t::text_primary)
                                               : t::U32(t::text_muted);
            k::PaintText(dl, k::Role::BodyMedium, kSrcLabels[si],
                         ImVec2(b0.x + (kSrcW[si] - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f, ink);
            if (si > 0 && avail && curve_source == 0)
                dl->AddCircleFilled(ImVec2(b1.x - 5.f * s, b0.y + 5.f * s), 2.5f * s,
                                    t::U32(t::key_gold));
            if (clk && avail && curve_source != si) {
                curve_source = si;
                source_changed = true;
            }
            if (hov) {
                k::ShowTooltip(
                    si == 0 ? "Camera: the shot camera's position, rotation, framing and speed curves."
                    : si == 1
                        ? (avail ? "Move curves for the selected object."
                                 : "Move: add Move keys on an object in Anim, then select it.")
                        : (avail ? "Face curves for the selected character."
                                 : "Face: add Pose keys on a character in Anim, then select it."));
            }
            sx += kSrcW[si] + 2.f;
        }
        tx += pill_w + 10.f;
    }

    // 2. [|< < ▷ > >| ↻] 6-cell transport pill (184 x 34)
    {
        const float tr_w = 184.f;
        const ImVec2 t0 = L.pt(tx, y), t1 = L.pt(tx + tr_w, y + 34.f);
        dl->AddRectFilled(t0, t1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(t0, t1, t::U32(t::border_chip), 6.f * s, 0, s);
        static constexpr const char* kTrTips[6]{"Start of shot", "Previous key", "Play / Stop (Space)",
                                                "Next key",      "End of shot",  "Toggle loop"};
        for (int ti = 0; ti < 6; ++ti) {
            const float cx = tx + 4.f + ti * 29.5f;
            const ImVec2 c0 = L.pt(cx, y + 3.f), c1 = L.pt(cx + 28.f, y + 31.f);
            ImGui::SetCursorScreenPos(c0);
            char tid[32];
            std::snprintf(tid, sizeof(tid), "##kara-ctr-%d", ti);
            const bool clk = ImGui::InvisibleButton(tid, ImVec2(28.f * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered();
            const bool en = ti == 2 ? args.can_play : ti == 5 ? args.can_loop : args.can_step;
            const bool on = (ti == 5 && args.loop_on);
            if (on)
                dl->AddRectFilled(c0, c1, t::U32(t::button_default), 4.f * s);
            else if (hov && en)
                dl->AddRectFilled(c0, c1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const ImU32 ic = !en            ? t::U32(t::text_dim)
                             : on || hov    ? t::U32(t::text_primary)
                                            : t::U32(t::text_hover);
            const int gkind = (ti == 2 && args.playing) ? 6 : ti;
            draw_kara_transport_icon(dl, ImVec2((c0.x + c1.x) * 0.5f, (c0.y + c1.y) * 0.5f), s, ic,
                                     gkind);
            if (hov)
                k::ShowTooltip(kTrTips[ti]);
            if (clk && en)
                act.transport_click = ti;
        }
        tx += tr_w + 10.f;
    }

    // 3. [1x v] speed dropdown (80 x 34)
    if (rail_part_visible(mask, kPartSpeed)) {
        static constexpr double kSpeeds[]{0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 4.0};
        static constexpr const char* kSpLbl[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
        int sp = 4;
        for (int i = 0; i < 7; ++i)
            if (std::abs(kSpeeds[i] - state.playback_speed) < 0.001)
                sp = i;
        const ImVec2 s0 = L.pt(tx, y), s1 = L.pt(tx + 80.f, y + 34.f);
        d.bar_part_rects[kPartSpeed] = ImVec4(s0.x, s0.y, s1.x, s1.y);
        k::At(tx, y);
        if (k::Dropdown("##kara-curve-speed-dd", &sp, kSpLbl, 7, 80.f,
                        !state.ready || state.busy || locked))
            d.send(EditorAction::SetPlaybackSpeed, kSpeeds[sp]);
        tx += 80.f + 10.f;
    }

    // 4. Two-line time / key readout
    if (rail_part_visible(mask, kPartReadout)) {
        const float rw = 148.f;
        const ImVec2 r0 = L.pt(tx, y), r1 = L.pt(tx + rw, y + 34.f);
        d.bar_part_rects[kPartReadout] = ImVec4(r0.x, r0.y, r1.x, r1.y);
        char now_s[24], tot_s[24];
        std::snprintf(now_s, sizeof(now_s), "%.2f", args.cur_time);
        std::snprintf(tot_s, sizeof(tot_s), "  / %.2f s", args.tot_time);
        const float nw = k::TextWidth(now_s, k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, now_s, L.pt(tx + 2.f, y + 1.f), 15.f,
                     t::U32(t::text_primary));
        k::PaintText(dl, k::Role::Body, tot_s, L.pt(tx + 2.f + nw, y + 1.f), 15.f,
                     t::U32(t::text_dim));
        if (args.line2 && *args.line2)
            k::PaintText(dl, k::Role::Small, args.line2, L.pt(tx + 2.f, y + 18.f), 13.f,
                         t::U32(t::text_muted));
    }

    // Right side (right-to-left from L.right_x):
    // (i) Shortcuts button (28 x 28)
    float rx = L.right_x;
    {
        rx -= 28.f;
        const ImVec2 i0 = L.pt(rx, y + 3.f), i1 = L.pt(rx + 28.f, y + 31.f);
        ImGui::SetCursorScreenPos(i0);
        if (ImGui::InvisibleButton("##kara-curve-keys-btn", ImVec2(28.f * s, 28.f * s))) {
            d.shortcuts_open = !d.shortcuts_open;
            if (d.shortcuts_open)
                d.customise_open = false;
        }
        const bool ihov = ImGui::IsItemHovered();
        if (d.shortcuts_open)
            dl->AddRectFilled(i0, i1, t::U32(t::button_default), 4.f * s);
        const ImVec2 ic((i0.x + i1.x) * 0.5f, (i0.y + i1.y) * 0.5f);
        const ImU32 icol = t::U32(ihov || d.shortcuts_open ? t::text_primary : t::text_muted);
        dl->AddCircle(ic, 6.2f * s, icol, 20, 1.25f * s);
        dl->AddCircleFilled(ImVec2(ic.x, ic.y - 2.3f * s), 0.9f * s, icol, 10);
        dl->AddLine(ImVec2(ic.x, ic.y - 0.3f * s), ImVec2(ic.x, ic.y + 3.1f * s), icol, 1.3f * s);
        if (ihov)
            k::ShowTooltip("Shortcuts and timeline anatomy");
        rx -= 10.f;
    }

    // [⤢] Expand / Restore icon button + [Fit] box button
    fullscreen_rect = ImVec4();
    fit_rect = frame_all_rect = ImVec4();
    if (rail_part_visible(mask, kPartCurveFit)) {
        rx -= 28.f;
        const ImVec2 e0 = L.pt(rx, y + 3.f), e1 = L.pt(rx + 28.f, y + 31.f);
        ImGui::SetCursorScreenPos(e0);
        if (ImGui::InvisibleButton("##kara-curve-expand", ImVec2(28.f * s, 28.f * s)))
            curve_fullscreen = !curve_fullscreen;
        const bool ehov = ImGui::IsItemHovered();
        fullscreen_rect = ImVec4(e0.x, e0.y, e1.x, e1.y);
        if (ehov || curve_fullscreen)
            dl->AddRectFilled(e0, e1, t::U32(curve_fullscreen ? t::button_default : t::bg_field_soft),
                              4.f * s);
        draw_kara_expand_icon(dl, ImVec2((e0.x + e1.x) * 0.5f, (e0.y + e1.y) * 0.5f), 16.f * s,
                              t::U32(ehov || curve_fullscreen ? t::text_primary : t::text_muted),
                              1.3f * s, curve_fullscreen);
        if (ehov)
            k::ShowTooltip(curve_fullscreen ? "Restore Curves to the bottom dock (Shift+` or Esc)."
                                            : "Expand Curves fullscreen (Shift+`).");
        rx -= 10.f;

        if (!args.is_speed) {
            rx -= 44.f;
            const ImVec2 f0 = L.pt(rx, y), f1 = L.pt(rx + 44.f, y + 34.f);
            ImGui::SetCursorScreenPos(f0);
            const bool fclk = ImGui::InvisibleButton("##kara-curve-fit", ImVec2(44.f * s, 34.f * s));
            const bool fhov = ImGui::IsItemHovered();
            fit_rect = frame_all_rect = ImVec4(f0.x, f0.y, f1.x, f1.y);
            d.bar_part_rects[kPartCurveFit] = ImVec4(f0.x, f0.y, e1.x, f1.y);
            dl->AddRectFilled(f0, f1,
                              t::U32(fhov && args.can_fit ? t::bg_field_soft : t::bg_field),
                              4.f * s);
            dl->AddRect(f0, f1, t::U32(t::border_default), 4.f * s, 0, s);
            const float fw = k::TextWidth("Fit", k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, "Fit",
                         ImVec2(f0.x + (44.f - fw) * 0.5f * s, f0.y + 9.5f * s), 15.f,
                         t::U32(!args.can_fit ? t::text_dim
                                : fhov        ? t::text_primary
                                              : t::text_hover));
            if (fhov)
                k::ShowTooltip("Fit: show all keys and full curves (or double-click ruler).");
            if (fclk && args.can_fit)
                act.fit_clicked = true;
            rx -= 10.f;
        } else {
            d.bar_part_rects[kPartCurveFit] = fullscreen_rect;
        }
    }

    // Normalize (Camera/Move/Face) OR Speed [Reset to 1x] + [◆ Add key | 🗑]
    norm_rect = ImVec4();
    if (!args.is_speed) {
        if (rail_part_visible(mask, kPartCurveNorm)) {
            rx -= 86.f;
            const ImVec2 n0 = L.pt(rx, y), n1 = L.pt(rx + 86.f, y + 34.f);
            ImGui::SetCursorScreenPos(n0);
            const bool nclk =
                ImGui::InvisibleButton("##kara-curve-normalize", ImVec2(86.f * s, 34.f * s));
            const bool nhov = ImGui::IsItemHovered();
            norm_rect = ImVec4(n0.x, n0.y, n1.x, n1.y);
            d.bar_part_rects[kPartCurveNorm] = norm_rect;
            dl->AddRectFilled(n0, n1,
                              t::U32(curve_normalize ? t::button_default
                                     : nhov          ? t::bg_field_soft
                                                     : t::bg_field),
                              4.f * s);
            dl->AddRect(n0, n1,
                        t::U32(curve_normalize ? t::text_muted : t::border_default), 4.f * s, 0, s);
            const float nw = k::TextWidth("Normalize", k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, "Normalize",
                         ImVec2(n0.x + (86.f - nw) * 0.5f * s, n0.y + 9.5f * s), 15.f,
                         t::U32(curve_normalize || nhov ? t::text_primary : t::text_hover));
            if (nhov)
                k::ShowTooltip("Normalize: scale each channel to its own 0-100% range.");
            if (nclk)
                curve_normalize = !curve_normalize;
        }
    } else if (speed_rects) {
        // [◆ Add key | 🗑] joined box (116 x 34)
        const float add_w = 82.f, del_w = 34.f, seg_w = add_w + del_w;
        rx -= seg_w;
        const ImVec2 g0 = L.pt(rx, y), g1 = L.pt(rx + seg_w, y + 34.f);
        dl->AddRectFilled(g0, g1, t::U32(t::bg_field), 4.f * s);
        dl->AddRect(g0, g1, t::U32(t::border_default), 4.f * s, 0, s);
        // Add key segment
        ImGui::SetCursorScreenPos(g0);
        const bool aclk =
            ImGui::InvisibleButton("##kara-speed-add", ImVec2(add_w * s, 34.f * s));
        const bool ahov = ImGui::IsItemHovered();
        speed_rects[0] = ImVec4(g0.x, g0.y, g0.x + add_w * s, g1.y);
        if (ahov && args.can_speed_add)
            dl->AddRectFilled(ImVec2(g0.x + s, g0.y + s),
                              ImVec2(g0.x + add_w * s, g1.y - s), t::U32(t::bg_field_soft),
                              3.f * s, ImDrawFlags_RoundCornersLeft);
        {
            const ImVec2 dc(g0.x + 14.f * s, g0.y + 17.f * s);
            const float r = 4.f * s;
            const ImVec2 dm[4]{ImVec2(dc.x, dc.y - r), ImVec2(dc.x + r, dc.y),
                               ImVec2(dc.x, dc.y + r), ImVec2(dc.x - r, dc.y)};
            dl->AddConvexPolyFilled(dm, 4,
                                    args.can_speed_add ? rail_theme::U32(232, 180, 74, 255)
                                                       : t::U32(t::text_dim));
        }
        k::PaintText(dl, k::Role::BodyMedium, "Add key", ImVec2(g0.x + 24.f * s, g0.y + 9.5f * s),
                     15.f,
                     t::U32(!args.can_speed_add ? t::text_dim
                            : ahov              ? t::text_primary
                                                : t::text_hover));
        if (ahov)
            k::ShowTooltip("Add a speed key at the playhead.");
        if (aclk && args.can_speed_add)
            act.speed_add = true;

        // Divider + Delete bin segment
        dl->AddLine(ImVec2(g0.x + add_w * s, g0.y + 1.f * s),
                    ImVec2(g0.x + add_w * s, g1.y - 1.f * s), t::U32(t::border_default), s);
        ImGui::SetCursorScreenPos(ImVec2(g0.x + add_w * s, g0.y));
        const bool dclk =
            ImGui::InvisibleButton("##kara-speed-del", ImVec2(del_w * s, 34.f * s));
        const bool dhov = ImGui::IsItemHovered();
        speed_rects[1] = ImVec4(g0.x + add_w * s, g0.y, g1.x, g1.y);
        if (dhov && args.can_speed_del)
            dl->AddRectFilled(ImVec2(g0.x + (add_w + 1.f) * s, g0.y + s),
                              ImVec2(g1.x - s, g1.y - s), t::U32(t::bg_field_soft), 3.f * s,
                              ImDrawFlags_RoundCornersRight);
        draw_kara_trash_icon(dl, ImVec2(g0.x + (add_w + del_w * 0.5f) * s, g0.y + 17.f * s),
                             16.f * s,
                             t::U32(!args.can_speed_del ? t::text_dim
                                    : dhov              ? t::text_primary
                                                        : t::text_muted),
                             1.3f * s);
        if (dhov)
            k::ShowTooltip("Delete selected speed key (Delete).");
        if (dclk && args.can_speed_del)
            act.speed_del = true;

        // Quiet "Reset to 1x" button left of the pill
        rx -= 8.f + 86.f;
        const ImVec2 r0 = L.pt(rx, y), r1 = L.pt(rx + 86.f, y + 34.f);
        ImGui::SetCursorScreenPos(r0);
        const bool rclk =
            ImGui::InvisibleButton("##kara-speed-reset", ImVec2(86.f * s, 34.f * s));
        const bool rhov = ImGui::IsItemHovered();
        speed_rects[2] = ImVec4(r0.x, r0.y, r1.x, r1.y);
        if (rhov && args.can_speed_reset)
            dl->AddRectFilled(r0, r1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
        const float rw = k::TextWidth("Reset to 1x", k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, "Reset to 1x",
                     ImVec2(r0.x + (86.f - rw) * 0.5f * s, r0.y + 9.5f * s), 15.f,
                     t::U32(!args.can_speed_reset ? t::text_dim
                            : rhov                ? t::text_primary
                                                  : t::text_muted));
        if (rhov)
            k::ShowTooltip("Remove every speed key so the shot plays at 1.0x.");
        if (rclk && args.can_speed_reset)
            act.speed_reset = true;
    }

    // Shift+` fullscreen shortcut
    const auto& io = ImGui::GetIO();
    const bool dock_hot =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if ((dock_hot || curve_fullscreen) && !io.WantTextInput &&
        ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false) && io.KeyShift && !io.KeyCtrl &&
        !io.KeyAlt) {
        curve_fullscreen = !curve_fullscreen;
    }
    return act;
}

struct KaraCurveBottomArgs {
    int cam_idx = -1;
    int cam_count = 0;
    const char* stepper_label = "Camera";
    bool can_step_cam = false;
    bool can_seek = false;
    bool ease_ok = false;
    int ease_current = -1; // 0 Linear, 1 Easy ease, 2 Step, -1 none/custom
    bool ease_custom = false;
    const char* ease_labels[3]{"Linear", "Easy ease", "Step"};
    bool can_undo = false;
    bool can_redo = false;
    bool playing = false;
    bool can_play = false;
    bool can_stop = false;
    bool stage_loop_on = false;
    bool stage_loop_ok = false;
};

struct KaraCurveBottomActions {
    int step_cam = 0; // -1 prev, +1 next
    bool seek_here = false;
    int ease_click = -1; // 0, 1, 2
    bool undo_click = false;
    bool redo_click = false;
    bool play_click = false;
    bool loop_toggle = false;
};

KaraCurveBottomActions kara_draw_curve_bottom(ImDrawList* dl, const KaraCurveLayout& L,
                                              RailDesignState& d, const EditorSnapshot& state,
                                              const KaraCurveBottomArgs& args,
                                              ImVec4* ease_rects) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    KaraCurveBottomActions act;
    const float s = L.s;
    const std::uint64_t mask = d.bar_hidden_mask;
    const float y = L.bottom_y;
    float bx = L.left_x;

    // 1. Joined [🎥 Camera 4/5 | < >] stepper (162 x 34)
    if (rail_part_visible(mask, kPartCamera)) {
        const float cw_info = 101.f;
        const float cw_tot = cw_info + 1.f + 60.f;
        const ImVec2 c0 = L.pt(bx, y), c1 = L.pt(bx + cw_tot, y + 34.f);
        d.bar_part_rects[kPartCamera] = ImVec4(c0.x, c0.y, c1.x, c1.y);
        dl->AddRectFilled(c0, c1, t::U32(t::bg_field), 4.f * s);
        dl->AddRect(c0, c1, t::U32(t::border_default), 4.f * s, 0, s);
        draw_kara_video_icon(dl, L.pt(bx + 16.f, y + 17.f), 14.f * s, t::U32(t::text_hover),
                             1.3f * s);
        const char* slbl = args.stepper_label ? args.stepper_label : "Camera";
        k::PaintText(dl, k::Role::BodyMedium, slbl, L.pt(bx + 28.f, y + 9.5f), 15.f,
                     t::U32(t::text_primary));
        char ratio[20];
        if (args.cam_count > 0 && args.cam_idx >= 0)
            std::snprintf(ratio, sizeof(ratio), "%d/%d", args.cam_idx + 1, args.cam_count);
        else
            std::snprintf(ratio, sizeof(ratio), "0/%d", args.cam_count);
        const float lw = k::TextWidth(slbl, k::Role::BodyMedium);
        k::PaintText(dl, k::Role::Small, ratio, L.pt(bx + 28.f + lw + 6.f, y + 10.5f), 13.f,
                     t::U32(t::text_muted));
        dl->AddLine(L.pt(bx + cw_info, y + 1.f), L.pt(bx + cw_info, y + 33.f),
                    t::U32(t::border_default), s);
        for (int bi = 0; bi < 2; ++bi) {
            const float sx = bx + cw_info + 1.f + bi * 30.f;
            const ImVec2 s0 = L.pt(sx, y), s1 = L.pt(sx + 30.f, y + 34.f);
            ImGui::SetCursorScreenPos(s0);
            const bool clk = ImGui::InvisibleButton(bi == 0 ? "##kara-ccam-prev" : "##kara-ccam-next",
                                                    ImVec2(30.f * s, 34.f * s));
            const bool hov = ImGui::IsItemHovered();
            if (hov && args.can_step_cam)
                dl->AddRectFilled(ImVec2(s0.x + s, s0.y + s), ImVec2(s1.x - s, s1.y - s),
                                  t::U32(t::bg_field_soft), 3.f * s);
            const ImVec2 mid((s0.x + s1.x) * 0.5f, (s0.y + s1.y) * 0.5f);
            const float dir = bi == 0 ? -1.f : 1.f;
            const ImVec2 ch[3]{ImVec2(mid.x - 2.f * dir * s, mid.y - 4.f * s),
                               ImVec2(mid.x + 2.f * dir * s, mid.y),
                               ImVec2(mid.x - 2.f * dir * s, mid.y + 4.f * s)};
            dl->AddPolyline(ch, 3,
                            t::U32(!args.can_step_cam ? t::text_dim
                                   : hov              ? t::text_primary
                                                      : t::text_muted),
                            ImDrawFlags_None, 1.35f * s);
            if (hov)
                k::ShowTooltip(bi == 0 ? "Previous camera" : "Next camera");
            if (clk && args.can_step_cam)
                act.step_cam = bi == 0 ? -1 : 1;
        }
        bx += cw_tot + 10.f;
    }

    // 2. [Seek here] box button (84 x 34)
    if (rail_part_visible(mask, kPartSeek)) {
        const float sw = 84.f;
        const ImVec2 s0 = L.pt(bx, y), s1 = L.pt(bx + sw, y + 34.f);
        d.bar_part_rects[kPartSeek] = ImVec4(s0.x, s0.y, s1.x, s1.y);
        ImGui::SetCursorScreenPos(s0);
        const bool clk = ImGui::InvisibleButton("##kara-curve-seek", ImVec2(sw * s, 34.f * s));
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(s0, s1, t::U32(hov && args.can_seek ? t::bg_field_soft : t::bg_field),
                          4.f * s);
        dl->AddRect(s0, s1, t::U32(t::border_default), 4.f * s, 0, s);
        const float tw = k::TextWidth("Seek here", k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, "Seek here",
                     ImVec2(s0.x + (sw - tw) * 0.5f * s, s0.y + 9.5f * s), 15.f,
                     t::U32(!args.can_seek ? t::text_dim
                            : hov          ? t::text_primary
                                           : t::text_muted));
        if (hov)
            k::ShowTooltip("Seek the replay to the current playhead time.");
        if (clk && args.can_seek)
            act.seek_here = true;
        bx += sw + 14.f;
    }

    // 3. Ease [Linear | Easy ease | Step (+ Custom)] segmented pill
    if (rail_part_visible(mask, kPartCurveEase)) {
        const ImVec2 el0 = L.pt(bx, y);
        k::PaintText(dl, k::Role::Body, "Ease", L.pt(bx, y + 9.5f), 15.f, t::U32(t::text_muted));
        bx += 38.f;
        const float ew[3]{58.f, 76.f, 48.f};
        const float custom_w = args.ease_custom ? 62.f : 0.f;
        const float pill_w =
            3.f + ew[0] + 2.f + ew[1] + 2.f + ew[2] + (args.ease_custom ? (2.f + custom_w) : 0.f) + 3.f;
        const ImVec2 p0 = L.pt(bx, y), p1 = L.pt(bx + pill_w, y + 34.f);
        d.bar_part_rects[kPartCurveEase] = ImVec4(el0.x, p0.y, p1.x, p1.y);
        dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(p0, p1, t::U32(t::border_chip), 6.f * s, 0, s);
        float ex = bx + 3.f;
        static constexpr const char* kETips[3]{
            "Linear (all axes): even move from this key to the next.",
            "Easy ease (F9, all axes): smooth slow-out and slow-in S-curve.",
            "Step (all axes): hold this key until the next one, then cut."};
        for (int i = 0; i < 3; ++i) {
            const ImVec2 b0 = L.pt(ex, y + 3.f), b1 = L.pt(ex + ew[i], y + 31.f);
            ImGui::SetCursorScreenPos(b0);
            char eid[32];
            std::snprintf(eid, sizeof(eid), "##kara-cease-%d", i);
            const bool clk = ImGui::InvisibleButton(eid, ImVec2(ew[i] * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered();
            if (ease_rects)
                ease_rects[i] = ImVec4(b0.x, b0.y, b1.x, b1.y);
            const bool active = (args.ease_current == i);
            if (active)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov && args.ease_ok)
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const char* lbl = args.ease_labels[i];
            const float tw = k::TextWidth(lbl, k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, lbl,
                         ImVec2(b0.x + (ew[i] - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                         t::U32(!args.ease_ok ? t::text_dim
                                : active || hov ? t::text_primary
                                                : t::text_muted));
            if (hov)
                k::ShowTooltip(kETips[i]);
            if (clk && args.ease_ok && !active)
                act.ease_click = i;
            ex += ew[i] + 2.f;
        }
        if (args.ease_custom) {
            const ImVec2 b0 = L.pt(ex, y + 3.f), b1 = L.pt(ex + custom_w, y + 31.f);
            dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            const float tw = k::TextWidth("Custom", k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, "Custom",
                         ImVec2(b0.x + (custom_w - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                         t::U32(t::text_primary));
        }
        bx += pill_w + 10.f;
    }

    // 4. [↶] [↷] Undo / Redo icon buttons (28 x 28 each)
    if (rail_part_visible(mask, kPartCurveUndo)) {
        const ImVec2 u0 = L.pt(bx, y + 3.f), u1 = L.pt(bx + 28.f, y + 31.f);
        ImGui::SetCursorScreenPos(u0);
        const bool uclk = ImGui::InvisibleButton("##kara-curve-undo", ImVec2(28.f * s, 28.f * s));
        const bool uhov = ImGui::IsItemHovered();
        if (uhov && args.can_undo)
            dl->AddRectFilled(u0, u1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
        draw_kara_undo_icon(dl, ImVec2((u0.x + u1.x) * 0.5f, (u0.y + u1.y) * 0.5f), 16.f * s,
                            t::U32(!args.can_undo ? t::text_dim
                                   : uhov         ? t::text_primary
                                                  : t::text_muted),
                            1.3f * s, false);
        if (uhov)
            k::ShowTooltip("Undo (Ctrl+Z)");
        if (uclk && args.can_undo)
            act.undo_click = true;

        const ImVec2 r0 = L.pt(bx + 30.f, y + 3.f), r1 = L.pt(bx + 58.f, y + 31.f);
        ImGui::SetCursorScreenPos(r0);
        const bool rclk = ImGui::InvisibleButton("##kara-curve-redo", ImVec2(28.f * s, 28.f * s));
        const bool rhov = ImGui::IsItemHovered();
        if (rhov && args.can_redo)
            dl->AddRectFilled(r0, r1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
        draw_kara_undo_icon(dl, ImVec2((r0.x + r1.x) * 0.5f, (r0.y + r1.y) * 0.5f), 16.f * s,
                            t::U32(!args.can_redo ? t::text_dim
                                   : rhov         ? t::text_primary
                                                  : t::text_muted),
                            1.3f * s, true);
        if (rhov)
            k::ShowTooltip("Redo (Ctrl+Y)");
        if (rclk && args.can_redo)
            act.redo_click = true;
        d.bar_part_rects[kPartCurveUndo] = ImVec4(u0.x, u0.y, r1.x, r1.y);
    }

    // Right side (right-to-left from L.right_x):
    float rx = L.right_x;
    if (rail_part_visible(mask, kPartCine)) {
        const char* plbl = args.playing ? "Stop cinematic" : "Play cinematic";
        const float pw = 118.f;
        rx -= pw;
        const ImVec2 p0 = L.pt(rx, y), p1 = L.pt(rx + pw, y + 34.f);
        d.bar_part_rects[kPartCine] = ImVec4(p0.x, p0.y, p1.x, p1.y);
        const bool en = args.playing ? args.can_stop : args.can_play;
        ImGui::SetCursorScreenPos(p0);
        const bool clk = ImGui::InvisibleButton("##kara-curve-cine-play", ImVec2(pw * s, 34.f * s));
        const bool hov = ImGui::IsItemHovered();
        const ImU32 bg = !en ? rail_theme::U32(42, 54, 86, 160)
                             : (hov ? t::U32(t::accent_hover) : t::U32(t::accent_default));
        dl->AddRectFilled(p0, p1, bg, 4.f * s);
        const float tw = k::TextWidth(plbl, k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, plbl,
                     ImVec2(p0.x + (pw - tw) * 0.5f * s, p0.y + 9.5f * s), 15.f,
                     en ? t::U32(t::text_primary) : t::U32(t::text_muted));
        if (hov)
            k::ShowTooltip(args.playing ? "Stop playback (Space)."
                                        : "Play camera path cinematic (Space).");
        if (clk && en)
            act.play_click = true;
        rx -= 16.f;
    }

    if (state.stage) {
        const float lw = 60.f;
        rx -= lw;
        const ImVec2 l0 = L.pt(rx, y), l1 = L.pt(rx + lw, y + 34.f);
        ImGui::SetCursorScreenPos(l0);
        const bool clk = ImGui::InvisibleButton("##kara-curve-stage-loop", ImVec2(lw * s, 34.f * s));
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(l0, l1,
                          t::U32(args.stage_loop_on ? t::button_default
                                 : hov              ? t::bg_field_soft
                                                    : t::bg_field),
                          4.f * s);
        dl->AddRect(l0, l1, t::U32(args.stage_loop_on ? t::text_muted : t::border_default),
                    4.f * s, 0, s);
        const float tw = k::TextWidth("Loop", k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, "Loop",
                     ImVec2(l0.x + (lw - tw) * 0.5f * s, l0.y + 9.5f * s), 15.f,
                     t::U32(!args.stage_loop_ok ? t::text_dim
                            : args.stage_loop_on || hov ? t::text_primary
                                                        : t::text_muted));
        if (clk && args.stage_loop_ok)
            act.loop_toggle = true;
    } else if (rail_part_visible(mask, kPartPauseAfter)) {
        const float cw = 18.f + 8.f + k::TextWidth("Pause after capture", k::Role::Body);
        rx -= cw;
        auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
        bool pval = pause.value != 0;
        const ImVec2 c0 = L.pt(rx, y + 6.f);
        k::At(rx, y + 6.f);
        if (k::Checkbox("Pause after capture", &pval) &&
            d.send(EditorAction::SetPauseAfterCapture, pval ? 1 : 0)) {
            pause.value = pval ? 1 : 0;
            pause.pending_until = ImGui::GetTime() + 1.0;
        }
        d.bar_part_rects[kPartPauseAfter] =
            ImVec4(c0.x, c0.y, L.pt(rx + cw, y + 28.f).x, L.pt(rx + cw, y + 28.f).y);
    }

    return act;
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
    if (rail_drawing_) {
        namespace k = rail_kit;
        namespace t = rail_theme;
        auto& d = *rail_design_;
        const auto o = GetWindowPos();
        auto* dl = GetWindowDrawList();
        const float win_w = std::max(720.f, GetWindowWidth() / s);
        const float win_h = std::max(260.f, GetWindowHeight() / s);
        const KaraCurveLayout L = compute_kara_curve_layout(
            o, s, win_w, win_h, d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true);
        k::BeginRegion(o, L.win_w);
        draw_dock_modes();

        curve_frame_all_rect_ = curve_fit_rect_ = curve_graphs_rect_ = curve_value_rect_ = ImVec4();
        for (auto& rect : curve_axis_rects_)
            rect = ImVec4();
        for (auto& rect : curve_plot_rects_)
            rect = ImVec4();
        for (auto& point : curve_selected_points_)
            point = ImVec2();
        for (auto& point : curve_camera_handle_points_)
            point = ImVec2();
        curve_draft_point_ = ImVec2();
        curve_draft_outside_ = false;
        curve_snapped_neighbor_ = -1;
        curve_lane_count_ = 1;
        curve_group_controls_visible_ = true;

        // Time bounds & playhead sync.
        double shot_start = 0.0;
        double shot_end = std::max(0.1, double(state.duration));
        double shot_span = shot_end;
        std::vector<double> cam_key_times;
        if (showing) {
            shot_start = shown_graph->graph_keys().front().time;
            shot_end = shown_graph->graph_keys().back().time;
            shot_span = shot_end > shot_start ? (shot_end - shot_start) : 1.0;
            cam_key_times.reserve(shown_graph->graph_keys().size());
            for (const auto& gk : shown_graph->graph_keys())
                cam_key_times.push_back(gk.time);
            const bool count_changed = curve_key_count_seen_ != shown_graph->graph_keys().size();
            const bool bounds_changed =
                curve_start_seen_ != shot_start || curve_duration_seen_ != shot_end;
            const bool keys_changed = count_changed || bounds_changed;
            if (!curve_fit_pending_ && !count_changed && bounds_changed) {
                const bool was_full = curve_view_start_ <= curve_start_seen_ + 1e-9 &&
                                      curve_view_end_ >= curve_duration_seen_ - 1e-9;
                const double width =
                    was_full ? shot_span : std::min(curve_view_end_ - curve_view_start_, shot_span);
                curve_view_start_ = was_full ? shot_start
                                             : std::clamp(curve_view_start_, shot_start,
                                                          std::max(shot_start, shot_end - width));
                curve_view_end_ = curve_view_start_ + width;
                curve_duration_seen_ = shot_end;
                curve_start_seen_ = shot_start;
            } else if (curve_fit_pending_ || keys_changed) {
                curve_panning_ = false;
                curve_view_start_ = shot_start;
                curve_view_end_ = shot_start + shot_span;
                curve_fit_pending_ = false;
                curve_duration_seen_ = shot_end;
                curve_start_seen_ = shot_start;
                curve_key_count_seen_ = shown_graph->graph_keys().size();
                if (keys_changed)
                    for (auto& sc : curve_scales_)
                        sc.fitted = false;
            }
            if (!curve_editing() && !curve_scrubbing_ && !curve_anim_scrubbing_ &&
                lite_shot_playhead_ != state.playhead) {
                lite_shot_time_ =
                    float(std::clamp(state.playhead, shot_start, std::max(shot_start, shot_end)));
                lite_shot_playhead_ = state.playhead;
            }
            if (state.stage && !curve_scrubbing_) {
                const auto clk = scene_sandbox_runtime::anim_clock();
                if (clk.running)
                    lite_shot_time_ =
                        float(std::clamp(clk.time, shot_start, std::max(shot_start, shot_end)));
            }
        } else {
            curve_view_start_ = 0.0;
            curve_view_end_ = std::max(0.1, double(state.duration));
        }

        const auto stage_tl = editor_scene_anim_snapshot();
        const auto stage_clk = scene_sandbox_runtime::anim_clock();
        const bool stage_anim_playing = state.stage && stage_clk.playing;
        const bool can_stage_play = state.stage && stage_tl != nullptr && state.ready &&
                                    !state.busy && !locked && !state.playing &&
                                    !state.attach_preview;
        const bool can_replay_play = !state.stage && state.ready && !state.busy && !locked &&
                                     state.camera_count >= 2 && matching && !state.playing &&
                                     state.paused && !state.attach_preview && !cinematic_preparing_;
        const bool can_stop_replay = !state.stage && state.playing && !locked;
        const bool is_playing_now = state.stage ? stage_anim_playing : can_stop_replay;
        auto toggle_play = [&] {
            if (state.stage) {
                if (!can_stage_play)
                    return;
                if (stage_anim_playing) {
                    scene_sandbox_runtime::set_anim_playing(false);
                    CameraPose tp{};
                    tp[0] = 1;
                    tp[1] = std::clamp(stage_clk.time, 0.0, double(stage_tl->duration));
                    d.send(EditorAction::SceneAnimTimeline, 0, &tp);
                } else {
                    if (state.camera_count > 0)
                        editor_set_anim_camera_lock(true);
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
            } else {
                if (can_stop_replay) {
                    cinematic_preparing_ = false;
                    d.send(EditorAction::Stop);
                } else if (can_replay_play) {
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
                }
            }
        };

        // Space shortcut for cinematic / Stage playback.
        const ImGuiID space_owner = GetID("##curve-space");
        const bool space_ready =
            state.ready && !state.busy && !locked && !io.WantTextInput && !curve_editing() &&
            !curve_anim_drag_.active && !curve_bezier_drag_.active &&
            !curve_camera_ease_drag_.active && !curve_scrubbing_ && !curve_anim_scrubbing_ &&
            !io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !sandbox_interaction_active() &&
            state.owner != EditorOwner::Flight && !IsMouseDown(ImGuiMouseButton_Right) &&
            !IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (space_ready)
            SetKeyOwner(ImGuiKey_Space, space_owner);
        if (space_ready && IsKeyPressed(ImGuiKey_Space, ImGuiInputFlags_None, space_owner))
            toggle_play();

        // Poll pending replay cinematic preparation.
        if (!state.stage && cinematic_preparing_) {
            EditorCinematicStatus preparation{};
            const bool have_prep = editor_cinematic_status(preparation) &&
                                   preparation.token == cinematic_token_ &&
                                   preparation.revision == cinematic_revision_;
            if (!matching || list.revision != cinematic_revision_ ||
                IsKeyPressed(ImGuiKey_Escape, false)) {
                cinematic_preparing_ = false;
            } else if (have_prep) {
                if (preparation.state == 3)
                    cinematic_preparing_ = false;
                else if (preparation.state == 2 && state.ready && !state.busy && state.paused &&
                         !state.playing && !state.attach_preview && !locked &&
                         state.camera_count >= 2 && editor_enqueue(EditorAction::PlayPath, 0))
                    cinematic_preparing_ = false;
            }
        }

        // 1. #top ROW
        char key_line2[48]{};
        if (shown_selected)
            std::snprintf(key_line2, sizeof(key_line2), "Key  %u of %zu",
                          state.selected_camera + 1, shown_graph->graph_keys().size());
        else if (showing)
            std::snprintf(key_line2, sizeof(key_line2), "%zu camera%s",
                          shown_graph->graph_keys().size(),
                          shown_graph->graph_keys().size() == 1 ? "" : "s");
        else
            std::snprintf(key_line2, sizeof(key_line2), "No cameras");
        KaraCurveTopArgs targs;
        targs.cur_time = double(lite_shot_time_);
        targs.tot_time = showing ? shot_end : double(state.duration);
        targs.line2 = key_line2;
        targs.playing = is_playing_now;
        targs.can_play = state.stage ? can_stage_play : (can_replay_play || can_stop_replay);
        targs.can_step = can_select && state.camera_count > 0;
        targs.loop_on = state.stage && stage_tl != nullptr && stage_tl->loop;
        targs.can_loop =
            state.stage && stage_tl != nullptr && state.ready && !state.busy && !locked &&
            !state.playing;
        targs.is_speed = false;
        targs.can_fit = showing;
        bool source_changed = false;
        const auto tact = kara_draw_curve_top(
            dl, L, d, state, targs, curve_sources_mask_, curve_source_, curve_normalize_,
            curve_fullscreen_, curve_source_rect_, curve_normalize_rect_, curve_fit_rect_,
            curve_frame_all_rect_, curve_fullscreen_rect_, nullptr, source_changed);
        if (source_changed) {
            cancel_position_graph();
            ClearActiveID();
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
        }
        if (tact.fit_clicked)
            frame_all();
        if (tact.transport_click == 0 && showing) {
            lite_shot_time_ = float(shot_start);
            if (can_select)
                request_curve(EditorAction::SelectCurveCamera, *shown_graph, 0);
        } else if (tact.transport_click == 1 && can_select && state.camera_count > 0) {
            d.send(EditorAction::PreviousView);
        } else if (tact.transport_click == 2) {
            toggle_play();
        } else if (tact.transport_click == 3 && can_select && state.camera_count > 0) {
            d.send(EditorAction::NextView);
        } else if (tact.transport_click == 4 && showing && !shown_graph->graph_keys().empty()) {
            const unsigned last_idx = unsigned(shown_graph->graph_keys().size() - 1);
            lite_shot_time_ = float(shot_end);
            if (can_select)
                request_curve(EditorAction::SelectCurveCamera, *shown_graph, last_idx);
        } else if (tact.transport_click == 5 && targs.can_loop) {
            CameraPose tp{};
            tp[0] = 2;
            tp[1] = targs.loop_on ? 0 : 1;
            d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
        }

        const double frame_start = curve_view_start_;
        const double frame_end = std::max(curve_view_start_ + 1e-6, curve_view_end_);
        const double view_span = std::max(1e-6, frame_end - frame_start);

        // 2. #ruler BAND
        const bool can_scrub_curve =
            showing && !state.playing && !state.attach_preview && !locked && !curve_editing() &&
            !ease_drag.active;
        const auto rres = kara_draw_curve_ruler(dl, L, frame_start, frame_end, shot_start, shot_end,
                                                can_scrub_curve);
        if (rres.double_clicked && showing) {
            if (curve_scrubbing_) {
                curve_scrubbing_ = false;
                scene_sandbox_runtime::clear_anim_scrub();
            }
            frame_all();
        } else if (rres.start_scrub) {
            curve_scrub_origin_ = lite_shot_time_;
            curve_scrubbing_ = true;
            if (scene_sandbox_runtime::anim_clock().playing)
                scene_sandbox_runtime::set_anim_playing(false);
            if (state.camera_count > 0 && (state.stage || state.paused))
                editor_set_anim_camera_lock(true);
        }

        // 3. #cams LANE (Cam A + numbered camera chips)
        {
            const auto cuts = editor_camera_cuts_snapshot();
            const char* cam_name = cuts ? cuts->name(cuts->active) : "Cam A";
            const int active_ci = shown_selected ? int(state.selected_camera) : -1;
            const int clicked_cam =
                kara_draw_curve_cams(dl, L, d, cam_name, true, cam_key_times, active_ci,
                                     frame_start, frame_end, can_select && showing);
            if (clicked_cam >= 0 && showing &&
                std::size_t(clicked_cam) < shown_graph->graph_keys().size()) {
                if (unsigned(clicked_cam) != state.selected_camera)
                    request_curve(EditorAction::SelectCurveCamera, *shown_graph,
                                  unsigned(clicked_cam));
                lite_shot_time_ = float(shown_graph->graph_keys()[std::size_t(clicked_cam)].time);
            }
        }

        // 4. #gutc LEFT GUTTER (#grps | #chs | #axis) + #plot GRAPH CANVAS
        dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot),
                    t::U32(t::border_default), s);

        // #grps column (x = 20..82): Position / Rotation / Framing / Speed
        {
            const float gx = L.left_x;
            const float gw = 62.f;
            for (int gi = 0; gi < 4; ++gi) {
                const float gy = L.graph_y + 10.f + gi * 26.f;
                const ImVec2 g0 = L.pt(gx, gy), g1 = L.pt(gx + gw, gy + 24.f);
                ImGui::SetCursorScreenPos(g0);
                const bool clk = ImGui::InvisibleButton(groups[gi], ImVec2(gw * s, 24.f * s));
                const bool hov = ImGui::IsItemHovered();
                curve_group_rects_[gi] = ImVec4(g0.x, g0.y, g1.x, g1.y);
                const bool active = (curve_group_ == gi);
                k::PaintText(dl, active ? k::Role::BodyMedium : k::Role::Body, groups[gi],
                             L.pt(gx, gy + 4.f), 14.f,
                             t::U32(active ? t::text_primary
                                    : hov  ? t::text_hover
                                           : t::text_muted));
                if (clk && curve_group_ != gi) {
                    cancel_position_graph();
                    ClearActiveID();
                    d.curve_solo = false;
                    if (gi == 3)
                        curve_group_next_ = 3;
                    else
                        curve_group_ = gi;
                }
            }
        }

        const unsigned group = unsigned(std::clamp(curve_group_, 0, 2));
        const unsigned first_ch = group == 0 ? 0u : group == 1 ? 3u : 6u;
        const unsigned last_ch = group == 2 ? 6u : first_ch + 2u;
        const unsigned channel = unsigned(curve_axes_[group]);
        const ImVec2 plot_min = L.pt(L.track_x, L.graph_y);
        const ImVec2 plot_max = L.pt(L.track_end, L.graph_bot);
        const ImVec2 a(L.pt(L.track_x, L.graph_y + 10.f));
        const ImVec2 b(L.pt(L.track_end, L.graph_bot - 10.f));
        const float time_left_px = L.pt(L.time_left, 0.f).x;
        const float time_right_px = L.pt(L.time_right, 0.f).x;
        curve_plot_rects_[channel] = ImVec4(a.x, a.y, b.x, b.y);

        // #chs column (x = 84..154): colored channel labels + tabular values (inline editable on active)
        {
            static constexpr const char* kShortCh[7]{"X", "Y", "Z", "Pitch", "Yaw", "Roll", "Aspect"};
            const float cx = L.left_x + 64.f;
            const float cw = 70.f;
            for (unsigned ch = first_ch; ch <= last_ch; ++ch) {
                const int row = int(ch - first_ch);
                const float cy = L.graph_y + 10.f + row * 26.f;
                const bool is_active = (ch == channel);
                const bool dimmed = d.curve_solo && !is_active;
                const ImVec2 r0 = L.pt(cx, cy), r1 = L.pt(cx + cw, cy + 24.f);
                curve_axis_rects_[ch] = ImVec4(r0.x, r0.y, r1.x, r1.y);

                // Clickable label portion selects channel or toggles solo when already active.
                const float lbl_w = ch < 3 ? 20.f : 34.f;
                ImGui::SetCursorScreenPos(r0);
                char cid[32];
                std::snprintf(cid, sizeof(cid), "##kara-cch-%u", ch);
                const bool clk = ImGui::InvisibleButton(cid, ImVec2(lbl_w * s, 24.f * s));
                const bool lhov = ImGui::IsItemHovered();
                const ImU32 ccol = GetColorU32(curve_color(rail_curve_rgb(ch), dimmed ? 0.38f : 1.f));
                k::PaintText(dl, is_active ? k::Role::BodyMedium : k::Role::Body, kShortCh[ch],
                             L.pt(cx, cy + 4.f), 14.f, ccol);
                if (lhov)
                    k::ShowTooltip(is_active ? "Click to solo or unsolo this curve."
                                             : "Click to edit this channel.");
                if (clk) {
                    if (is_active) {
                        d.curve_solo = !d.curve_solo;
                    } else {
                        cancel_position_graph();
                        ClearActiveID();
                        curve_axes_[group] = int(ch);
                        d.curve_solo = false;
                    }
                }

                // Right-aligned tabular value (interactive inline DragScalar on active channel).
                if (shown_selected) {
                    const auto& key = shown_graph->graph_keys()[state.selected_camera];
                    const float val_x = cx + lbl_w;
                    const float val_w = cw - lbl_w;
                    if (is_active) {
                        if (!position_graph_dragging_ && !position_value_editing_) {
                            position_graph_draft_ =
                                camera_pending.active && camera_pending.kind == 1 &&
                                        camera_pending.index == state.selected_camera &&
                                        camera_pending.axis == ch
                                    ? camera_pending.value
                                    : key.authored_pose[ch];
                        }
                        const bool dis = !editable || position_graph_dragging_ || right_cancelled ||
                                         camera_pending.active ||
                                         std::abs(key.authored_pose[ch]) > 1e8;
                        BeginDisabled(dis);
                        SetCursorScreenPos(L.pt(val_x, cy + 1.f));
                        SetNextItemWidth(val_w * s);
                        PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
                        PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.14f, 0.14f, 0.16f, 0.9f));
                        PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.18f, 0.18f, 0.22f, 1.f));
                        PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
                        PushStyleColor(ImGuiCol_Text,
                                       dimmed ? ImVec4(0.6f, 0.6f, 0.65f, 0.45f)
                                              : ImVec4(0.92f, 0.92f, 0.95f, 1.f));
                        PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f * s, 3.f * s));
                        PushStyleVar(ImGuiStyleVar_FrameRounding, 3.f * s);
                        const double minimum = channel_min(ch), maximum = channel_max(ch);
                        const auto value_id = GetID("##curve-value");
                        const auto field_at = GetCursorScreenPos();
                        const ImRect field(field_at,
                                           ImVec2(field_at.x + val_w * s, field_at.y + 22.f * s));
                        const bool precise =
                            GetActiveID() == value_id || TempInputIsActive(value_id) ||
                            GetCurrentContext()->NavActivateId == value_id ||
                            (IsMouseClicked(ImGuiMouseButton_Left) && IsWindowHovered() &&
                             field.Contains(io.MousePos));
                        const char* vfmt =
                            precise                                   ? "%.17g"
                            : ch == 6                                 ? "%.2f"
                            : std::abs(position_graph_draft_) >= 100. ? "%.0f"
                                                                      : "%.1f";
                        DragScalar("##curve-value", ImGuiDataType_Double, &position_graph_draft_,
                                   ch == 6 ? .002f : .25f, &minimum, &maximum, vfmt,
                                   ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat);
                        const auto flo = GetItemRectMin(), fhi = GetItemRectMax();
                        curve_value_rect_ = ImVec4(flo.x, flo.y, fhi.x, fhi.y);
                        if (IsItemActivated()) {
                            position_value_editing_ = true;
                            position_graph_escape_ = false;
                            position_graph_axis_ = int(ch);
                            position_graph_revision_ = list.revision;
                            position_graph_index_ = state.selected_camera;
                            position_graph_time_ = key.time;
                            position_graph_original_ = key.authored_pose[ch];
                            curve_edit_session_ = shown_graph->session_id();
                            start_curve_preview(*shown_graph, state.selected_camera, ch);
                        }
                        if (IsItemDeactivated()) {
                            const bool held = IsItemDeactivatedAfterEdit() && commit_numeric();
                            position_value_editing_ = false;
                            release_preview(held);
                        }
                        if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            char tip_t[64];
                            std::snprintf(tip_t, sizeof(tip_t), "%s value", channels[ch]);
                            curve_tooltip(s, tip_t, nullptr,
                                          "Drag sideways to adjust; Ctrl+click to type.\n"
                                          "Right-click cancels.");
                        }
                        PopStyleVar(2);
                        PopStyleColor(5);
                        EndDisabled();
                    } else {
                        char vbuf[24];
                        kara_format_gutter_val(vbuf, sizeof(vbuf), key.authored_pose[ch], ch == 6,
                                               false);
                        const float vw = k::TextWidth(vbuf, k::Role::Small);
                        k::PaintText(dl, k::Role::Small, vbuf,
                                     L.pt(cx + cw - vw - 2.f, cy + 5.f), 13.f,
                                     dimmed ? rail_theme::U32(139, 139, 147, 100)
                                            : t::U32(t::text_hover));
                        // Clicking the sibling value also switches active channel.
                        ImGui::SetCursorScreenPos(L.pt(val_x, cy));
                        char svid[32];
                        std::snprintf(svid, sizeof(svid), "##kara-cchv-%u", ch);
                        if (ImGui::InvisibleButton(svid, ImVec2(val_w * s, 24.f * s))) {
                            cancel_position_graph();
                            ClearActiveID();
                            curve_axes_[group] = int(ch);
                            d.curve_solo = false;
                        }
                    }
                }
            }
        }

        // #plot background
        dl->AddRectFilled(plot_min, plot_max, rail_theme::U32(15, 16, 18, 255));
        if (!showing) {
            const char* empty_msg = state.camera_count ? "Updating shot curves..."
                                                       : "Capture a camera to start a curve.";
            k::PaintText(dl, k::Role::Body, empty_msg, L.pt(L.track_x + 20.f, L.graph_y + 18.f),
                         14.f, t::U32(t::text_muted));
        } else {
            const auto& g = shown_graph;
            const auto live_preview = visualization_preview_snapshot();
            const auto draw_graph =
                live_preview && live_preview->source == 2 &&
                        live_preview->token == curve_preview_token_
                    ? live_preview->path
                    : g;
            auto fit_scale = [&](unsigned ch) {
                auto& sc = curve_scales_[ch];
                if (sc.fitted && sc.revision == g->project_revision())
                    return;
                double low = g->graph_keys().front().pose[ch], high = low;
                for (const auto& pose : g->points()) {
                    low = std::min(low, pose[ch]);
                    high = std::max(high, pose[ch]);
                }
                for (const auto& key : g->graph_keys()) {
                    low = std::min(low, key.pose[ch]);
                    high = std::max(high, key.pose[ch]);
                }
                if (g->graph_keys().size() > 1) {
                    const double t_a = g->graph_keys().front().time;
                    const double t_b = g->graph_keys().back().time;
                    CameraPose pose{};
                    for (int i = 0; i <= 160; ++i) {
                        const double t_s = t_a + (t_b - t_a) * (double(i) / 160.0);
                        if (g->evaluate_pose(t_s, pose)) {
                            low = std::min(low, pose[ch]);
                            high = std::max(high, pose[ch]);
                        }
                    }
                }
                const double span_v = high - low;
                const double flat_pad = ch == 6 ? .08 : ch < 3 ? 10. : 3.;
                const double padding =
                    span_v > 1e-3 ? std::max(span_v * .22, ch == 6 ? .02 : .25) : flat_pad;
                if (!sc.fitted) {
                    sc.low = low - padding;
                    sc.high = high + padding;
                } else {
                    if (low < sc.low)
                        sc.low = low - padding;
                    if (high > sc.high)
                        sc.high = high + padding;
                }
                sc.fitted = true;
                sc.revision = g->project_revision();
            };
            for (unsigned ch = first_ch; ch <= last_ch; ++ch)
                fit_scale(ch);

            // Shared scale across sibling axes when Normalize is OFF (matching Kara index.html).
            CurveScale active_scale = curve_scales_[channel];
            if (!curve_normalize_ && group < 2) {
                double slo = curve_scales_[first_ch].low, shi = curve_scales_[first_ch].high;
                for (unsigned ch = first_ch + 1; ch <= last_ch; ++ch) {
                    slo = std::min(slo, curve_scales_[ch].low);
                    shi = std::max(shi, curve_scales_[ch].high);
                }
                if (shi > slo + 1e-6) {
                    active_scale.low = slo;
                    active_scale.high = shi;
                }
            }
            const double active_span = std::max(1e-9, active_scale.high - active_scale.low);
            auto screen_pt = [&](double time, double value, const CurveScale& sc) {
                const double sp = std::max(1e-9, sc.high - sc.low);
                return ImVec2(time_left_px +
                                  float((time - frame_start) / view_span) *
                                      (time_right_px - time_left_px),
                              b.y - float((value - sc.low) / sp) * (b.y - a.y));
            };
            auto screen = [&](double time, double value) {
                return screen_pt(time, value, active_scale);
            };

            // Plot interactive hit area (double-click on #axis gutter also fits).
            SetCursorScreenPos(plot_min);
            InvisibleButton("##kara-curve-plot",
                            ImVec2(plot_max.x - plot_min.x, plot_max.y - plot_min.y),
                            ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            const bool hovered = IsItemHovered();
            // Double-click on the #axis column fits too.
            const ImVec2 axis_min = L.pt(L.left_x + 136.f, L.graph_y);
            const ImVec2 axis_max = L.pt(L.track_x, L.graph_bot);
            if (IsMouseHoveringRect(axis_min, axis_max) &&
                IsMouseDoubleClicked(ImGuiMouseButton_Left))
                frame_all();

            // Nice-step Y gridlines + right-aligned #axis labels in the gutter.
            const ImU32 grid_col = rail_theme::U32(28, 28, 31, 255);
            const ImU32 zero_col = rail_theme::U32(48, 48, 53, 255);
            if (curve_normalize_) {
                for (int i = 0; i < 3; ++i) {
                    const float y_px = a.y + (b.y - a.y) * i * 0.5f;
                    dl->AddLine(ImVec2(plot_min.x, y_px), ImVec2(plot_max.x, y_px), grid_col, s);
                    char lbl[16];
                    std::snprintf(lbl, sizeof(lbl), "%d%%", 100 - i * 50);
                    const float lw = k::TextWidth(lbl, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, lbl,
                                 ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y_px - 6.f * s), 11.f,
                                 rail_theme::U32(111, 111, 120, 255));
                }
            } else {
                double yticks[12];
                const int nticks = kara_curve_nice_ticks(active_scale.low, active_scale.high,
                                                         yticks, 12);
                for (int i = 0; i < nticks; ++i) {
                    const float y_px = screen(frame_start, yticks[i]).y;
                    if (y_px < L.pt(0.f, L.graph_y + 4.f).y ||
                        y_px > L.pt(0.f, L.graph_bot - 4.f).y)
                        continue;
                    const bool is_zero = std::abs(yticks[i]) < 1e-6;
                    dl->AddLine(ImVec2(plot_min.x, y_px), ImVec2(plot_max.x, y_px),
                                is_zero ? zero_col : grid_col, s);
                    char lbl[24];
                    kara_format_axis_tick(lbl, sizeof(lbl), yticks[i], channel == 6, false);
                    const float lw = k::TextWidth(lbl, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, lbl,
                                 ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y_px - 6.f * s), 11.f,
                                 rail_theme::U32(111, 111, 120, 255));
                }
            }
            // Vertical key lines.
            for (unsigned idx = 0; idx < g->graph_keys().size(); ++idx) {
                const double kt = g->graph_keys()[idx].time;
                if (kt < frame_start || kt > frame_end)
                    continue;
                const float kx = screen(kt, active_scale.low).x;
                dl->AddLine(ImVec2(kx, plot_min.y), ImVec2(kx, plot_max.y),
                            idx == state.selected_camera ? rail_theme::U32(58, 58, 64, 255) : grid_col, s);
            }

            dl->PushClipRect(plot_min, plot_max, true);
            // Update active vertical drag BEFORE drawing so curve bends with zero lag.
            if (position_graph_dragging_ && position_graph_axis_ == int(channel) &&
                position_graph_index_ < g->graph_keys().size()) {
                position_graph_draft_ = std::clamp(
                    position_graph_original_ + (double(position_graph_mouse_y_) - io.MousePos.y) *
                                                   position_graph_units_per_pixel_,
                    channel_min(channel), channel_max(channel));
                const auto& key = g->graph_keys()[position_graph_index_];
                const double displayed =
                    key.pose[channel] + position_graph_draft_ - position_graph_original_;
                if (io.KeyAlt) {
                    double nearest_value = 8.0 * s * position_graph_units_per_pixel_;
                    const auto consider = [&](unsigned index) {
                        const auto& neighbor = g->graph_keys()[index];
                        double authored = neighbor.authored_pose[channel];
                        if (!std::isfinite(authored) || std::abs(authored) > 1e8)
                            return;
                        if ((channel == 4 || channel == 5) && !g->unwrapped_rotation()) {
                            const double turns =
                                std::round((position_graph_original_ - key.pose[channel] -
                                            (authored - neighbor.pose[channel])) /
                                           360.);
                            authored += 360. * turns;
                        }
                        if (!std::isfinite(authored) || authored < channel_min(channel) ||
                            authored > channel_max(channel))
                            return;
                        const double dist = std::abs(neighbor.pose[channel] - displayed);
                        if (dist < nearest_value ||
                            (dist == nearest_value && curve_snapped_neighbor_ < 0)) {
                            nearest_value = dist;
                            curve_snapped_neighbor_ = int(index);
                            position_graph_draft_ = authored;
                        }
                    };
                    if (position_graph_index_)
                        consider(position_graph_index_ - 1);
                    if (position_graph_index_ + 1 < g->graph_keys().size())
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
            auto live_sample_delta = [&](const VisualizationPath& path, double t_s,
                                         unsigned ch) -> double {
                if (draw_graph != g)
                    return 0.0;
                const auto& gk = path.graph_keys();
                for (unsigned idx = 0; idx < gk.size(); ++idx) {
                    const double d_val = live_key_delta(idx, ch);
                    if (std::abs(d_val) <= 1e-12)
                        continue;
                    if (idx > 0 && t_s >= gk[idx - 1].time - 1e-9 && t_s <= gk[idx].time + 1e-9) {
                        const double span_t = std::max(1e-9, gk[idx].time - gk[idx - 1].time);
                        const double u = std::clamp((t_s - gk[idx - 1].time) / span_t, 0.0, 1.0);
                        const std::uint32_t w = ease_word(path, idx - 1);
                        if (w == (kCameraEasePreset | 2u))
                            return u >= 1.0 - 1e-6 ? d_val : 0.0;
                        const double prog = w ? camera_ease_progress(w, u)
                                              : (gk.size() == 2 ? u : u * u * (3.0 - 2.0 * u));
                        return d_val * prog;
                    }
                    if (idx + 1 < gk.size() && t_s >= gk[idx].time - 1e-9 &&
                        t_s <= gk[idx + 1].time + 1e-9) {
                        const double span_t = std::max(1e-9, gk[idx + 1].time - gk[idx].time);
                        const double u = std::clamp((t_s - gk[idx].time) / span_t, 0.0, 1.0);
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

            const int dense_steps =
                std::clamp(int((time_right_px - time_left_px) / (2 * s)), 64, 900);
            const auto dense_times =
                build_curve_sample_times(frame_start, frame_end, dense_steps, cam_key_times);
            auto segment_is_step = [&](const VisualizationPath& path, double t_s) {
                const auto& gk = path.graph_keys();
                for (std::size_t i = 0; i + 1 < gk.size(); ++i)
                    if (t_s >= gk[i].time - 1e-9 && t_s < gk[i + 1].time - 1e-7)
                        return ease_word(path, i) == (kCameraEasePreset | 2u);
                return false;
            };

            // Sibling curves (1.25 px, dimmed to 13% when soloed, clickable diamonds).
            unsigned sibling_hit_ch = ~0u, sibling_hit_key = ~0u;
            float sibling_hit_dist = 9.f * s;
            if (group < 2) {
                const double first_t = draw_graph->graph_keys().front().time;
                const double last_t = draw_graph->graph_keys().back().time;
                for (unsigned other = first_ch; other <= last_ch; ++other) {
                    if (other == channel)
                        continue;
                    const CurveScale& rng = curve_normalize_ ? curve_scales_[other] : active_scale;
                    const float alpha = d.curve_solo ? 0.13f : (curve_normalize_ ? 0.65f : 0.85f);
                    const ImU32 sib_col = GetColorU32(curve_color(rail_curve_rgb(other), alpha));
                    std::vector<ImVec2> strip;
                    auto flush = [&] {
                        if (strip.size() >= 2)
                            dl->AddPolyline(strip.data(), int(strip.size()), sib_col,
                                            ImDrawFlags_None, 1.35f * s);
                        strip.clear();
                    };
                    CameraPose prev_pose{};
                    double prev_t = 0;
                    bool has_prev = false;
                    for (double t_s : dense_times) {
                        if (t_s < first_t - 1e-9 || t_s > last_t + 1e-9) {
                            flush();
                            has_prev = false;
                            continue;
                        }
                        CameraPose cur_pose{};
                        if (!draw_graph->evaluate_pose(t_s, cur_pose)) {
                            flush();
                            has_prev = false;
                            continue;
                        }
                        if (has_prev) {
                            const bool brk = segment_is_step(*draw_graph, prev_t) &&
                                             std::abs(cur_pose[other] - prev_pose[other]) > 1e-9;
                            auto p = screen_pt(prev_t, prev_pose[other], rng);
                            auto q = screen_pt(t_s, brk ? prev_pose[other] : cur_pose[other], rng);
                            if (clip_segment(p, q, plot_min, plot_max)) {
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
                        prev_t = t_s;
                        has_prev = true;
                    }
                    flush();
                    for (unsigned idx = 0; idx < g->graph_keys().size(); ++idx) {
                        const auto& key = g->graph_keys()[idx];
                        if (key.time < frame_start || key.time > frame_end)
                            continue;
                        const ImVec2 kp = screen_pt(key.time, key.pose[other], rng);
                        if (kp.y < plot_min.y || kp.y > plot_max.y)
                            continue;
                        const float r = 3.5f * s;
                        const ImVec2 dm[4]{ImVec2(kp.x, kp.y - r), ImVec2(kp.x + r, kp.y),
                                           ImVec2(kp.x, kp.y + r), ImVec2(kp.x - r, kp.y)};
                        dl->AddConvexPolyFilled(dm, 4, sib_col);
                        dl->AddPolyline(dm, 4, rail_theme::U32(15, 16, 18, d.curve_solo ? 64 : 255),
                                        ImDrawFlags_Closed, 1.3f * s);
                        if (hovered && !d.curve_solo) {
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

            // Active channel curve (with live ease-drag/hold segment override).
            const unsigned curve_rgb = rail_curve_rgb(channel);
            const ImU32 active_col = GetColorU32(curve_color(curve_rgb));
            const float stroke_w = 1.6f * s;
            auto draw_active_line = [&](const VisualizationPath& path, double skip_a = 1e300,
                                        double skip_b = -1e300) {
                std::vector<ImVec2> strip;
                auto flush = [&] {
                    if (strip.size() >= 2)
                        dl->AddPolyline(strip.data(), int(strip.size()), active_col,
                                        ImDrawFlags_None, stroke_w);
                    strip.clear();
                };
                const double first_t = path.graph_keys().front().time;
                const double last_t = path.graph_keys().back().time;
                CameraPose prev_pose{};
                double prev_t = 0;
                bool has_prev = false;
                for (double t_s : dense_times) {
                    if (t_s < first_t - 1e-9 || t_s > last_t + 1e-9 ||
                        (skip_a < skip_b && t_s > skip_a + 1e-7 && t_s < skip_b - 1e-7)) {
                        flush();
                        has_prev = false;
                        continue;
                    }
                    CameraPose cur_pose{};
                    if (!path.evaluate_pose(t_s, cur_pose)) {
                        flush();
                        has_prev = false;
                        continue;
                    }
                    if (has_prev) {
                        if (skip_a < skip_b && prev_t <= skip_a + 1e-7 && t_s >= skip_b - 1e-7) {
                            flush();
                        } else {
                            const double pv =
                                prev_pose[channel] + live_sample_delta(path, prev_t, channel);
                            const double cv =
                                cur_pose[channel] + live_sample_delta(path, t_s, channel);
                            const bool brk = segment_is_step(path, prev_t) &&
                                             std::abs(cv - pv) > 1e-9;
                            auto p = screen(prev_t, pv);
                            auto q = screen(t_s, brk ? pv : cv);
                            if (clip_segment(p, q, plot_min, plot_max)) {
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
                    prev_t = t_s;
                    has_prev = true;
                }
                flush();
            };

            int override_segment = -1;
            std::uint32_t override_word = 0;
            if (ease_drag.active && ease_drag.segment >= 0 &&
                std::size_t(ease_drag.segment) + 1 < g->graph_keys().size()) {
                override_segment = ease_drag.segment;
                override_word = camera_ease_word(ease_drag.handles[0], ease_drag.handles[1],
                                                 ease_drag.handles[2], ease_drag.handles[3]);
            } else if (ease_hold.active && ease_hold.segment >= 0 &&
                       std::size_t(ease_hold.segment) + 1 < g->graph_keys().size() &&
                       ease_hold.word != g->graph_keys()[std::size_t(ease_hold.segment)].ease) {
                override_segment = ease_hold.segment;
                override_word = ease_hold.word;
            }
            if (override_segment < 0 || draw_graph != g) {
                draw_active_line(*draw_graph);
                curve_camera_draft_line_.clear();
            } else {
                const auto& from = g->graph_keys()[std::size_t(override_segment)];
                const auto& to = g->graph_keys()[std::size_t(override_segment) + 1];
                draw_active_line(*g, from.time, to.time);
                curve_camera_draft_line_.clear();
                const double v0 =
                    from.pose[channel] + live_key_delta(unsigned(override_segment), channel);
                const double v1 =
                    to.pose[channel] + live_key_delta(unsigned(override_segment + 1), channel);
                const bool step = override_word == (kCameraEasePreset | 2u);
                const std::vector<double> seg_keys{from.time, to.time};
                const auto seg_times = build_curve_sample_times(from.time, to.time, 160, seg_keys);
                const double seg_span = std::max(1e-9, to.time - from.time);
                for (double t_s : seg_times) {
                    const double u = std::clamp((t_s - from.time) / seg_span, 0.0, 1.0);
                    double progress = camera_ease_progress(override_word, u);
                    if (channel >= 6)
                        progress = std::clamp(progress, 0.0, 1.0);
                    const double val =
                        step ? (u >= 1.0 - 1e-6 ? v1 : v0) : v0 + (v1 - v0) * progress;
                    curve_camera_draft_line_.push_back(screen(t_s, val));
                }
                std::vector<ImVec2> strip;
                auto flush = [&] {
                    if (strip.size() >= 2)
                        dl->AddPolyline(strip.data(), int(strip.size()), active_col,
                                        ImDrawFlags_None, stroke_w);
                    strip.clear();
                };
                for (std::size_t j = 1; j < curve_camera_draft_line_.size(); ++j) {
                    ImVec2 p = curve_camera_draft_line_[j - 1], q = curve_camera_draft_line_[j];
                    if (clip_segment(p, q, plot_min, plot_max)) {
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

            // Active channel key diamonds.
            unsigned hit = ~0u;
            float nearest = 9.f * s;
            for (unsigned index = 0; index < g->graph_keys().size(); ++index) {
                const auto& key = g->graph_keys()[index];
                if (key.time < frame_start || key.time > frame_end)
                    continue;
                const auto p = screen(key.time, key.pose[channel] + live_key_delta(index, channel));
                const bool active = (index == state.selected_camera);
                if (active) {
                    curve_selected_points_[channel] = p;
                    position_graph_selected_point_ = p;
                }
                if (p.y < plot_min.y || p.y > plot_max.y)
                    continue;
                key_circle(dl, p, s, active_col, active);
                const float dist = std::hypot(io.MousePos.x - p.x, io.MousePos.y - p.y);
                if (hovered && dist < nearest) {
                    nearest = dist;
                    hit = index;
                }
            }

            // Bezier ease handles on selected key (hollow silver circles + #8B8B93 arms).
            bool handle_hovered = false;
            if (shown_selected && g->graph_keys().size() > 1) {
                const auto& gkeys = g->graph_keys();
                const std::size_t sel = state.selected_camera;
                struct EaseSegment {
                    int from = -1;
                    ImVec2 p0{}, p1{};
                    float dy = 0;
                    bool flat = false;
                };
                auto segment_of = [&](std::size_t from) {
                    EaseSegment seg;
                    seg.from = int(from);
                    seg.p0 = screen(gkeys[from].time,
                                    gkeys[from].pose[channel] +
                                        live_key_delta(unsigned(from), channel));
                    seg.p1 = screen(gkeys[from + 1].time,
                                    gkeys[from + 1].pose[channel] +
                                        live_key_delta(unsigned(from + 1), channel));
                    const float flat_span = std::clamp((b.y - a.y) * .35f, 48.f * s, 180.f * s);
                    seg.flat = std::abs(seg.p1.y - seg.p0.y) < 24 * s;
                    seg.dy = seg.flat
                                 ? ((seg.p0.y - a.y < flat_span + 16 * s) ? flat_span : -flat_span)
                                 : seg.p1.y - seg.p0.y;
                    return seg;
                };
                auto handle_screen = [&](const EaseSegment& seg, int idx, double hx, double hy) {
                    const float px = seg.p0.x + float(hx) * (seg.p1.x - seg.p0.x);
                    const float py = !seg.flat  ? seg.p0.y + float(hy) * seg.dy
                                     : idx == 0 ? seg.p0.y + float(hy) * seg.dy
                                                : seg.p1.y + (1.f - float(hy)) * seg.dy;
                    return ImVec2(px, py);
                };
                auto segment_handles = [&](std::size_t from, double* h) {
                    if (ease_drag.active && ease_drag.segment == int(from)) {
                        std::copy(ease_drag.handles, ease_drag.handles + 4, h);
                        return;
                    }
                    const std::uint32_t word = ease_word(*g, from);
                    const CameraEase shown_e = word == 0 && gkeys.size() == 2
                                                   ? camera_ease_preset(0)
                                                   : camera_ease_shown(word);
                    h[0] = shown_e.x1;
                    h[1] = shown_e.y1;
                    h[2] = shown_e.x2;
                    h[3] = shown_e.y2;
                };
                auto stepped = [&](std::size_t from) {
                    return !(ease_drag.active && ease_drag.segment == int(from)) &&
                           ease_word(*g, from) == (kCameraEasePreset | 2u);
                };
                auto unchanged_axis = [&](std::size_t from) {
                    return std::abs(gkeys[from + 1].pose[channel] - gkeys[from].pose[channel]) <=
                           1e-4;
                };
                struct ShownHandle {
                    int slot = 0, handle = 0;
                    EaseSegment seg;
                };
                ShownHandle shown_handles[3];
                int shown_count = 0;
                if (sel + 1 < gkeys.size() && !stepped(sel) && !unchanged_axis(sel)) {
                    const EaseSegment seg = segment_of(sel);
                    if (seg.p1.x - seg.p0.x >= 12 * s) {
                        shown_handles[shown_count++] = {0, 0, seg};
                        if (sel == 0)
                            shown_handles[shown_count++] = {1, 1, seg};
                    }
                }
                if (sel > 0 && sel < gkeys.size() && !stepped(sel - 1) &&
                    !unchanged_axis(sel - 1)) {
                    const EaseSegment seg = segment_of(sel - 1);
                    if (seg.p1.x - seg.p0.x >= 12 * s) {
                        shown_handles[shown_count++] = {2, 1, seg};
                        if (sel + 1 == gkeys.size())
                            shown_handles[shown_count++] = {0, 0, seg};
                    }
                }
                int ease_hit = -1, drag_shown = -1;
                float ease_best = 12.f * s;
                ImVec2 shown_points[3]{}, shown_anchors[3]{};
                const ImVec2 hlo(plot_min.x + 6 * s, plot_min.y + 6 * s);
                const ImVec2 hhi(plot_max.x - 6 * s, plot_max.y - 6 * s);
                for (int i = 0; i < shown_count; ++i) {
                    const auto& sh = shown_handles[i];
                    double h[4];
                    segment_handles(std::size_t(sh.seg.from), h);
                    shown_anchors[i] = sh.handle == 0 ? sh.seg.p0 : sh.seg.p1;
                    const ImVec2 raw_p =
                        handle_screen(sh.seg, sh.handle, h[sh.handle * 2], h[sh.handle * 2 + 1]);
                    shown_points[i] = clamp_handle_to_rect(shown_anchors[i], raw_p, hlo, hhi);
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
                for (int i = 0; i < shown_count; ++i) {
                    const bool grabbed = (drag_shown == i);
                    const bool hot = grabbed || (ease_hit == i);
                    const ImU32 arm =
                        hot ? rail_theme::U32(212, 212, 216, 255) : rail_theme::U32(139, 139, 147, 255);
                    dl->AddLine(shown_anchors[i], shown_points[i], arm, s);
                    handle_dot(dl, shown_points[i], shown_anchors[i], s, hot, grabbed);
                }
                if (ease_hit >= 0) {
                    hit = ~0u;
                    handle_hovered = true;
                    SetMouseCursor(ImGuiMouseCursor_Hand);
                    const auto& hit_sh = shown_handles[ease_hit];
                    curve_tooltip(s,
                                  hit_sh.slot == 2 ? "Ease into this key"
                                  : hit_sh.slot == 0
                                      ? (hit_sh.seg.from == int(sel) ? "Ease out of this key"
                                                                     : "Ease out of previous key")
                                      : "Ease into next key",
                                  nullptr,
                                  "Drag to shape the Bezier ease (snaps to Linear and Easy ease).\n"
                                  "Esc or right-click cancels.");
                    if (IsMouseClicked(ImGuiMouseButton_Left) && editable && !right_cancelled) {
                        const auto& sh = shown_handles[ease_hit];
                        ease_drag = {};
                        segment_handles(std::size_t(sh.seg.from), ease_drag.handles);
                        ease_drag.original = ease_word(*g, std::size_t(sh.seg.from));
                        ease_drag.active = true;
                        ease_drag.segment = sh.seg.from;
                        ease_drag.handle = sh.handle;
                        ease_drag.slot = sh.slot;
                        drag_shown = ease_hit;
                    }
                }
                if (ease_drag.active && drag_shown < 0)
                    ease_drag = {};
                if (ease_drag.active && drag_shown >= 0) {
                    const EaseSegment seg = shown_handles[drag_shown].seg;
                    if (IsMouseClicked(ImGuiMouseButton_Right) ||
                        IsKeyPressed(ImGuiKey_Escape, false)) {
                        ease_drag = {};
                    } else {
                        const float span_x = std::max(1.f, seg.p1.x - seg.p0.x);
                        double hx =
                            std::clamp(double((io.MousePos.x - seg.p0.x) / span_x), 0.0, 1.0);
                        const double raw_hy = !seg.flat ? (io.MousePos.y - seg.p0.y) / seg.dy
                                              : ease_drag.handle == 0
                                                  ? (io.MousePos.y - seg.p0.y) / seg.dy
                                                  : 1.0 - (io.MousePos.y - seg.p1.y) / seg.dy;
                        double hy = std::clamp(raw_hy, -0.5, 1.5);
                        const double third = ease_drag.handle == 0 ? 1.0 / 3 : 2.0 / 3;
                        const double snaps[2][2]{{third, third},
                                                 {third, ease_drag.handle == 0 ? 0.0 : 1.0}};
                        for (const auto& sn : snaps) {
                            const ImVec2 at = handle_screen(seg, ease_drag.handle, sn[0], sn[1]);
                            if (std::hypot(io.MousePos.x - at.x, io.MousePos.y - at.y) < 6 * s) {
                                hx = sn[0];
                                hy = sn[1];
                            }
                        }
                        ease_drag.handles[ease_drag.handle * 2] = hx;
                        ease_drag.handles[ease_drag.handle * 2 + 1] = hy;
                        if (IsMouseReleased(ImGuiMouseButton_Left)) {
                            const double* h = ease_drag.handles;
                            std::uint32_t word = camera_ease_word(h[0], h[1], h[2], h[3]);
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

            // Key click / vertical drag handling.
            if (hit != ~0u && !curve_editing() && !ease_drag.active) {
                const auto& key = g->graph_keys()[hit];
                char tip_t[64], tip_v[96];
                std::snprintf(tip_t, sizeof(tip_t), "Camera %02u \xC2\xB7 %.3f s", hit + 1,
                              key.time);
                std::snprintf(tip_v, sizeof(tip_v), "%s: %.12g %s", channels[channel],
                              key.authored_pose[channel],
                              channel < 3   ? "units"
                              : channel < 6 ? "deg"
                                            : "ratio");
                curve_tooltip(s, tip_t, tip_v,
                              key.source ? "Attached camera: edit attachment offsets."
                                         : "Drag vertically to adjust.\nAlt: align with neighbor.\n"
                                           "Right-click: cancel.");
                if (IsMouseClicked(ImGuiMouseButton_Left) && can_select && !right_cancelled) {
                    const bool was_selected = (hit == state.selected_camera);
                    if (!was_selected) {
                        request_curve(EditorAction::SelectCurveCamera, *g, hit);
                        lite_shot_time_ = float(key.time);
                    }
                    if (editable && !curve_editing() && key.source == 0 &&
                        std::abs(key.authored_pose[channel]) <= 1e8) {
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
                            float(active_span / std::max(1.f, b.y - a.y));
                        curve_edit_session_ = g->session_id();
                        start_curve_preview(*g, hit, channel);
                    }
                }
            } else if (sibling_hit_ch != ~0u && sibling_hit_key != ~0u && !curve_editing() &&
                       !ease_drag.active && !handle_hovered) {
                const auto& key = g->graph_keys()[sibling_hit_key];
                char tip_t[64], tip_v[96];
                std::snprintf(tip_t, sizeof(tip_t), "Camera %02u \xC2\xB7 %.3f s",
                              sibling_hit_key + 1, key.time);
                std::snprintf(tip_v, sizeof(tip_v), "%s: %.12g %s", channels[sibling_hit_ch],
                              key.authored_pose[sibling_hit_ch],
                              sibling_hit_ch < 3 ? "units" : "deg");
                curve_tooltip(s, tip_t, tip_v, "Click to switch to this channel and select key.");
                if (IsMouseClicked(ImGuiMouseButton_Left) && can_select && !right_cancelled) {
                    curve_axes_[group] = int(sibling_hit_ch);
                    d.curve_solo = false;
                    if (sibling_hit_key != state.selected_camera) {
                        request_curve(EditorAction::SelectCurveCamera, *g, sibling_hit_key);
                        lite_shot_time_ = float(key.time);
                    }
                }
            }

            if (position_graph_dragging_ && position_graph_axis_ == int(channel)) {
                const auto& key = g->graph_keys()[position_graph_index_];
                const double displayed =
                    key.pose[channel] + position_graph_draft_ - position_graph_original_;
                const auto draft = screen(position_graph_time_, displayed);
                curve_draft_outside_ = draft.y < a.y || draft.y > b.y;
                curve_draft_point_ = ImVec2(draft.x, std::clamp(draft.y, a.y + 8 * s, b.y - 8 * s));
                if (curve_snapped_neighbor_ >= 0 && draft.y >= a.y && draft.y <= b.y)
                    dl->AddLine(ImVec2(plot_min.x, draft.y), ImVec2(plot_max.x, draft.y),
                                GetColorU32(curve_color(curve_rgb, 0.45f)), s);
                if (curve_draft_outside_) {
                    dl->AddCircle(curve_draft_point_, 6 * s, active_col, 16, 2 * s);
                    const float dir = draft.y < a.y ? -1.f : 1.f;
                    const float edge = dir < 0 ? a.y : b.y;
                    dl->AddTriangleFilled(ImVec2(draft.x, edge - dir * s),
                                          ImVec2(draft.x - 4 * s, edge - dir * 7 * s),
                                          ImVec2(draft.x + 4 * s, edge - dir * 7 * s), active_col);
                }
                if (IsMouseReleased(ImGuiMouseButton_Left)) {
                    bool held = false;
                    if (position_graph_draft_ != position_graph_original_ &&
                        request_curve(EditorAction::SetCameraCurveValue, *g, position_graph_index_,
                                      channel, position_graph_draft_)) {
                        auto* pending = hold_camera(1, position_graph_index_, channel);
                        pending->value = position_graph_draft_;
                        pending->original = position_graph_original_;
                        held = true;
                    }
                    position_graph_dragging_ = false;
                    release_preview(held);
                }
            }
            dl->PopClipRect();

            // Plot wheel zoom, RMB pan, and playhead grab.
            const float playhead_x = screen(lite_shot_time_, active_scale.low).x;
            if (hovered && !curve_editing() && !ease_drag.active && !right_cancelled) {
                if (!curve_scrubbing_ && hit == ~0u && !handle_hovered && can_scrub_curve &&
                    playhead_x >= plot_min.x && playhead_x <= plot_max.x &&
                    std::abs(io.MousePos.x - playhead_x) <= 8 * s) {
                    SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (IsMouseClicked(ImGuiMouseButton_Left)) {
                        curve_scrub_origin_ = lite_shot_time_;
                        curve_scrubbing_ = true;
                        if (scene_sandbox_runtime::anim_clock().playing)
                            scene_sandbox_runtime::set_anim_playing(false);
                        if (state.camera_count > 0 && (state.stage || state.paused))
                            editor_set_anim_camera_lock(true);
                    }
                }
                if (io.MouseWheel != 0) {
                    const double frac = std::clamp(
                        double((io.MousePos.x - time_left_px) /
                               std::max(1.f, time_right_px - time_left_px)),
                        0.0, 1.0);
                    const double anchor = frame_start + view_span * frac;
                    const double next = std::clamp(view_span * std::pow(.8, io.MouseWheel),
                                                   std::min(.01, shot_span), shot_span);
                    curve_view_start_ = std::clamp(anchor - next * frac, shot_start,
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
                if (IsMouseClicked(ImGuiMouseButton_Right) ||
                    IsKeyPressed(ImGuiKey_Escape, false)) {
                    lite_shot_time_ = curve_scrub_origin_;
                    curve_scrubbing_ = false;
                    scene_sandbox_runtime::clear_anim_scrub();
                } else {
                    const double frac = std::clamp(
                        double((io.MousePos.x - time_left_px) /
                               std::max(1.f, time_right_px - time_left_px)),
                        0.0, 1.0);
                    const double t_s = std::clamp(frame_start + view_span * frac, shot_start,
                                                  std::max(shot_start, shot_end));
                    lite_shot_time_ = float(t_s);
                    const auto anim_tl = editor_scene_anim_snapshot();
                    const double anim_t =
                        anim_tl ? std::clamp(t_s, 0.0, double(anim_tl->duration)) : 0.0;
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
                            editor_enqueue(EditorAction::SeekShot, t_s);
                    }
                }
            }
            if (curve_panning_ && IsMouseDown(ImGuiMouseButton_Right)) {
                const double w_pan = curve_pan_end_ - curve_pan_start_;
                const double delta = (curve_pan_mouse_ - io.MousePos.x) * w_pan /
                                     std::max(1.f, time_right_px - time_left_px);
                curve_view_start_ = std::clamp(curve_pan_start_ + delta, shot_start,
                                               std::max(shot_start, shot_end - w_pan));
                curve_view_end_ = curve_view_start_ + w_pan;
            }
            if (!IsMouseDown(ImGuiMouseButton_Right))
                curve_panning_ = false;

            // Continuous white playhead spanning #ruler + #cams + #plot, stopping at graph_bot.
            if (playhead_x >= plot_min.x - 1.f && playhead_x <= plot_max.x + 1.f) {
                dl->PushClipRect(L.pt(L.track_x, L.ruler_y), L.pt(L.track_end, L.graph_bot), true);
                const float cx = std::round(playhead_x) + 0.5f;
                const ImU32 ph = t::U32(t::playhead);
                dl->AddLine(ImVec2(cx, L.pt(0.f, L.ruler_y).y),
                            ImVec2(cx, L.pt(0.f, L.graph_bot).y), ph, 2.f * s);
                curve_playhead_cap(dl, cx, L.pt(0.f, L.ruler_y).y, s, ph);
                dl->PopClipRect();
            }
        }

        // 5. #side VERTICAL LANE-HEIGHT RESIZER
        kara_draw_side_resizer(dl, L, d);

        // 6. #preview ZOOM / OVERVIEW STRIP
        bool preview_fitted = false;
        kara_draw_curve_preview(dl, L, d, shot_start, shot_start + shot_span, curve_view_start_,
                                curve_view_end_, double(lite_shot_time_), cam_key_times, showing,
                                preview_fitted);
        if (preview_fitted)
            frame_all();

        // 7. #bottom ROW
        int ease_target = -1;
        if (shown_selected && shown_graph->graph_keys().size() > 1)
            ease_target = state.selected_camera + 1 < shown_graph->graph_keys().size()
                              ? int(state.selected_camera)
                              : int(state.selected_camera) - 1;
        const bool ease_ok = editable && ease_target >= 0 && !curve_editing() && !right_cancelled &&
                             !ease_drag.active;
        const bool dragging_target = ease_drag.active && ease_drag.segment == ease_target;
        const std::uint32_t target_word =
            dragging_target
                ? camera_ease_word(ease_drag.handles[0], ease_drag.handles[1], ease_drag.handles[2],
                                   ease_drag.handles[3])
                : (ease_target >= 0 ? ease_word(*shown_graph, std::size_t(ease_target)) : 0u);
        const int cur_ease = ease_target >= 0 ? ease_choice(target_word) : -1;
        KaraCurveBottomArgs bargs;
        bargs.cam_idx = shown_selected ? int(state.selected_camera) : -1;
        bargs.cam_count = int(state.camera_count);
        bargs.stepper_label = "Camera";
        bargs.can_step_cam = can_select && state.camera_count > 0;
        bargs.can_seek =
            state.ready && !state.busy && !locked && !state.playing && !state.attach_preview &&
            matching;
        bargs.ease_ok = ease_ok;
        bargs.ease_current = cur_ease;
        bargs.ease_custom = (cur_ease < 0 && ease_target >= 0 && (target_word || dragging_target));
        bargs.can_undo = can_select && ((list.flags & 1u) != 0);
        bargs.can_redo = can_select && ((list.flags & 2u) != 0);
        bargs.playing = is_playing_now;
        bargs.can_play = state.stage ? can_stage_play : can_replay_play;
        bargs.can_stop = state.stage ? can_stage_play : can_stop_replay;
        bargs.stage_loop_on = targs.loop_on;
        bargs.stage_loop_ok = targs.can_loop;
        const auto bact = kara_draw_curve_bottom(dl, L, d, state, bargs, curve_ease_rects_);
        if (bact.step_cam < 0)
            d.send(EditorAction::PreviousView);
        else if (bact.step_cam > 0)
            d.send(EditorAction::NextView);
        if (bact.seek_here)
            d.send(EditorAction::SeekShot, lite_shot_time_);
        if (bact.ease_click >= 0 && ease_ok)
            send_ease(unsigned(ease_target), kCameraEasePreset | unsigned(bact.ease_click));
        if (bact.undo_click) {
            CameraPose up{};
            up[0] = list.revision;
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::UndoShot, 0, &up);
        }
        if (bact.redo_click) {
            CameraPose rp{};
            rp[0] = list.revision;
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::RedoShot, 0, &rp);
        }
        if (bact.play_click)
            toggle_play();
        if (bact.loop_toggle && targs.can_loop) {
            CameraPose tp{};
            tp[0] = 2;
            tp[1] = targs.loop_on ? 0 : 1;
            d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
        }

        // F9 / Shift+F9 / Ctrl+Shift+F9 Ease hotkeys.
        const bool dock_hot =
            IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
            IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        curve_ease_key_live_ = dock_hot && !io.WantTextInput && ease_ok;
        if (curve_ease_key_live_ && IsKeyPressed(ImGuiKey_F9, false) && !io.KeyAlt) {
            if (!io.KeyCtrl && !io.KeyShift && cur_ease != 1)
                send_ease(unsigned(ease_target), kCameraEasePreset | 1u);
            else if (!io.KeyCtrl && io.KeyShift && cur_ease != 0)
                send_ease(unsigned(ease_target), kCameraEasePreset | 0u);
            else if (io.KeyCtrl && io.KeyShift && cur_ease != 2)
                send_ease(unsigned(ease_target), kCameraEasePreset | 2u);
        }

        // Live preview streaming at 10 Hz while dragging a key value or tangent.
        if (editable && curve_editing() && curve_preview_token_ &&
            GetTime() - curve_preview_sent_at_ >= 0.1) {
            CameraPose req = curve_preview_anchor_;
            const bool is_tan = tangent_dragging_ || tangent_value_editing_;
            if (is_tan) {
                req[1] = tangent_draft_[0];
                req[2] = tangent_draft_[1];
            } else {
                req[1] = position_graph_axis_;
                req[2] = position_graph_draft_;
            }
            const double target = is_tan ? tangent_index_ * 12 + tangent_axis_ * 4 + tangent_mode_
                                         : position_graph_index_;
            if (editor_enqueue(is_tan ? EditorAction::PreviewCameraPositionTangents
                                      : EditorAction::PreviewCameraCurveValue,
                               target, &req))
                curve_preview_sent_at_ = GetTime();
        }

        k::EndRegion();
        return;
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
        const auto o = GetWindowPos();
        auto* dl = GetWindowDrawList();
        const float win_w = std::max(1120.0f, GetWindowWidth() / s);
        const float center_shift = std::max(0.0f, (win_w - 1120.0f) * 0.5f);
        k::BeginRegion(o, win_w);
        // Subtle divider between Source (Camera | Move | Face) and Group tabs.
        dl->AddRectFilled(ImVec2(o.x + (211 + center_shift) * s, o.y + 22 * s),
                          ImVec2(o.x + (212 + center_shift) * s, o.y + 42 * s),
                          t::U32(t::border_default));
        // Row 1: Camera | Move | Face, the group tabs and Normalize (the
        // same clean single-canvas header as Move and Face).
        draw_curve_source_header(state);
        {
            const float x[]{221, 301, 383, 463}, w[]{78, 80, 78, 66};
            for (int i = 0; i < 4; ++i) {
                k::At(x[i] + center_shift, 17);
                if (k::Tab(groups[i], curve_group_ == i, w[i]) && curve_group_ != i) {
                    cancel_position_graph();
                    ClearActiveID();
                    // Speed takes over next frame: this frame's camera rows
                    // still index the channel groups.
                    if (i == 3)
                        curve_group_next_ = 3;
                    else
                        curve_group_ = i;
                }
                const auto glo = GetItemRectMin(), ghi = GetItemRectMax();
                curve_group_rects_[i] = ImVec4(glo.x, glo.y, ghi.x, ghi.y);
            }
        }
        // Row 2: channel pills, context, Fit, the Ease bar and the value.
        const int first = curve_group_ == 0   ? 0
                          : curve_group_ == 1 ? 3
                                              : 6,
                  last = curve_group_ == 2 ? 6 : first + 2;
        const float axis_w = curve_group_ == 0 ? 34.f : curve_group_ == 1 ? 60.f : 94.f;
        for (int axis = first; axis <= last; ++axis) {
            k::At(17 + (axis - first) * (axis_w + 2), 57);
            if (k::Tab(channels[axis], curve_axes_[curve_group_] == axis, axis_w)) {
                curve_axes_[curve_group_] = axis;
                cancel_position_graph();
                ClearActiveID();
            }
            auto lo = GetItemRectMin(), hi = GetItemRectMax();
            curve_axis_rects_[axis] = ImVec4(lo.x, lo.y, hi.x, hi.y);
        }
        const float fit_x = 502.f + center_shift;
        const float context_x = 17 + (last - first + 1) * (axis_w + 2) + 8;
        const float max_ctx = std::max(0.f, (fit_x - 4.f) - context_x);
        if (k::TextWidth(camera_context, k::Role::Body) > max_ctx) {
            std::size_t len = std::strlen(camera_context);
            while (len > 3) {
                camera_context[--len] = '\0';
                char ell[100];
                std::snprintf(ell, sizeof(ell), "%s...", camera_context);
                if (k::TextWidth(ell, k::Role::Body) <= max_ctx) {
                    std::snprintf(camera_context, sizeof(camera_context), "%s", ell);
                    break;
                }
            }
        }
        k::At(context_x, 64);
        k::Text(camera_context, t::text_muted);
        const std::uint64_t cmask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
        const bool show_cfit = rail_part_visible(cmask, kPartCurveFit);
        const bool show_cease = rail_part_visible(cmask, kPartCurveEase);
        if (show_cfit) {
            k::At(fit_x, 57);
            if (k::Button("Fit###Fit", 46, k::Btn::Secondary, !showing))
                frame_all();
            auto lo = GetItemRectMin(), hi = GetItemRectMax();
            curve_frame_all_rect_ = curve_fit_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
            k::ItemTooltip("Fit: show every camera key and the whole curve (or double-click a "
                           "ruler). Edits keep your zoom and value range.");
        } else {
            curve_frame_all_rect_ = curve_fit_rect_ = ImVec4();
        }
        if (show_cfit && show_cease) {
            // A hairline keeps Fit apart from the Ease label.
            dl->AddRectFilled(ImVec2(o.x + (552 + center_shift) * s, o.y + 61 * s),
                              ImVec2(o.x + (553 + center_shift) * s, o.y + 83 * s),
                              t::U32(t::border_default));
        }
        // Ease bar (After Effects style) on every camera group (Position,
        // Rotation, Framing): the selected key's outgoing segment (the last
        // key's incoming one) eases with the 2D cubic Bezier of Linear (1/3,
        // 1/3, 2/3, 2/3), Easy Ease (1/3, 0, 2/3, 1) or Step for all of its
        // channels. A key without one keeps the shot's interpolation.
        if (show_cease) {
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
            k::At(558 + center_shift, 64);
            k::Text("Ease", t::text_muted);
            k::ItemTooltip("Key ease (all axes): one shared timing curve across Position, "
                           "Rotation and Framing so 3D motion stays on-path.");
            const float ex[]{592, 658, 740}, ew[]{62, 78, 52};
            const char* labels[]{"Linear###curve-ease-linear", "Easy Ease###curve-ease-smooth",
                                 "Step###curve-ease-step"};
            for (int i = 0; i < 3; ++i) {
                k::At(ex[i] + center_shift, 57);
                if (k::Tab(labels[i], current == i, ew[i], !ease_ok) && current != i)
                    apply_ease(unsigned(i));
                const auto elo = GetItemRectMin(), ehi = GetItemRectMax();
                curve_ease_rects_[i] = ImVec4(elo.x, elo.y, ehi.x, ehi.y);
                k::ItemTooltip(i == 0 ? "Linear (all axes): an even move from this key to the next."
                               : i == 1 ? "Easy Ease (F9, all axes): slow out of this key and into "
                                          "the next, a true S-curve."
                                        : "Step (all axes): hold this key until the next one, then cut.");
            }
            if (current < 0 && target >= 0 && (target_word || dragging_target)) {
                k::At(796 + center_shift, 64);
                k::Text("Custom", t::text_primary);
            }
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
        SetCursorPos(ImVec2((win_w - 190) * s, 57 * s));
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
            if (rail_kit::BeginPopupMenu("##curve-graphs")) {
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
                rail_kit::EndPopupMenu();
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
            if (rail_kit::BeginPopupMenu("##curve-view-options")) {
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
                rail_kit::EndPopupMenu();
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
    if (!curve_compare_ && (rail_drawing_ ? shown_selected : selected)) {
        const auto& graph = rail_drawing_ ? shown_graph : published_graph;
        const int channel = curve_axes_[curve_group_];
        const char* units = channel < 3 ? "units" : channel < 6 ? "deg" : "ratio";
        // Keep precision editing on the same row when there is room. Smaller
        // windows get a separate row rather than overlapping the reference controls.
        const float drag_w = (rail_drawing_ && channel == 6 ? 96.f : 110.f) * s;
        const float value_width = CalcTextSize(channels[channel]).x + CalcTextSize(units).x +
                                  2 * GetStyle().ItemSpacing.x + drag_w;
        const float previous_right = GetItemRectMax().x - GetWindowPos().x;
        if (rail_drawing_) {
            // Right-align cleanly to the plot's right edge (win_w - 17 design px),
            // staying clear of the Ease bar and never clipping in docked or fullscreen views.
            const float win_w = std::max(1120.0f, GetWindowWidth() / s);
            const float center_shift = std::max(0.0f, (win_w - 1120.0f) * 0.5f);
            SetCursorPos(ImVec2(std::max((798.f + center_shift) * s,
                                         (win_w - 17.f) * s - value_width),
                                57.f * s));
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
        TextDisabled("%s", channels[channel]);
        SameLine();
        SetNextItemWidth(drag_w);
        const double minimum = channel_min(channel), maximum = channel_max(channel);
        const auto value_id = GetID("##curve-value");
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
        SameLine();
        TextDisabled("%s", units);
        EndDisabled();
    }

    if (rail_drawing_)
        SetCursorPos(ImVec2(17 * s, 97 * s));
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

    if (rail_drawing_)
        SetCursorPos(ImVec2(17 * s, 97 * s));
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
        rail_drawing_ ? std::max(150 * s, GetWindowHeight() - 191 * s)
                      : std::max(60 * s, GetContentRegionAvail().y - footer_height);
    // The graph area alone can scroll at small physical sizes or high DPI;
    // never trade away transport controls or draw a ruler over their hit boxes.
    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    BeginChild("##curve-plots", ImVec2(0, plot_space), ImGuiChildFlags_None,
               ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    if (!showing) {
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
                std::max(minimum_extent, lane_height - title_height - GetStyle().ItemSpacing.y));
            const ImVec2 a(origin.x + 62 * s, origin.y + 7 * s);
            const ImVec2 b(origin.x + extent.x - 12 * s, origin.y + extent.y -
                                                             (rail_drawing_ && curve_compare_ ? 4.f
                                                              : last                          ? 24.f
                                                                     : 7.f) *
                                                                 s);
            const float time_left = a.x + 6 * s, time_right = b.x - 6 * s;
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
            draw->AddRectFilled(
                origin, ImVec2(origin.x + extent.x, origin.y + extent.y),
                rail_drawing_ ? rail_theme::U32(15, 16, 18, 255) : GetColorU32(curve_color(ui::FIELD)),
                3 * s);
            const ImU32 grid_col =
                rail_drawing_ ? rail_theme::U32(28, 28, 31, 255) : GetColorU32(curve_color(ui::EDGE, .65f));
            const ImU32 zero_grid_col = rail_theme::U32(48, 48, 53, 255);
            for (int i = 0; i < 3; ++i) {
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
            if (rail_drawing_ && !curve_normalize_ && scale.low < 0.0 && scale.high > 0.0) {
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
                    draw->AddLine(ImVec2(kx, a.y), ImVec2(kx, b.y),
                                  idx == state.selected_camera ? rail_theme::U32(58, 58, 64, 255)
                                                               : rail_theme::U32(28, 28, 31, 255));
                }
            }
            const unsigned divisions = b.x - a.x > 600 * s ? 5 : 3;
            for (unsigned i = 0; i <= divisions; ++i) {
                const float x = time_left + (time_right - time_left) * float(i) / divisions;
                if (!rail_drawing_)
                    draw->AddLine(ImVec2(x, a.y), ImVec2(x, b.y),
                                  GetColorU32(curve_color(ui::EDGE, .5f)));
                if (last && !(rail_drawing_ && curve_compare_)) {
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
            const float stroke = (rail_drawing_ ? 1.75f : 1.7f) * s;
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
                    const float alpha = curve_normalize_ ? .58f : .68f;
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
                        const float r = 3.25f * s;
                        const ImVec2 d[]{ImVec2(kp.x, kp.y - r), ImVec2(kp.x + r, kp.y),
                                         ImVec2(kp.x, kp.y + r), ImVec2(kp.x - r, kp.y)};
                        draw->AddConvexPolyFilled(d, 4, sib_col);
                        draw->AddPolyline(d, 4, rail_theme::U32(15, 16, 18, 255), ImDrawFlags_Closed,
                                          1.25f * s);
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
            draw->AddLine(ImVec2(playhead_x, a.y), ImVec2(playhead_x, b.y), ph_col,
                          rail_drawing_ ? 1.5f * s : s);
            if (rail_drawing_ && playhead_x >= a.x - 4 * s && playhead_x <= b.x + 4 * s)
                curve_playhead_cap(draw, playhead_x, a.y, s, ph_col);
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
                    const ImVec2 handle_lo(origin.x + 6 * s, origin.y + 6 * s);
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
                draw->PushClipRect(origin, ImVec2(origin.x + extent.x, origin.y + extent.y), true);
                for (int i = 0; i < shown_count; ++i) {
                    const bool grabbed = drag_shown == i;
                    const bool hot = grabbed || ease_hit == i;
                    const ImU32 arm = hot ? rail_theme::U32(212, 212, 216, 255)
                                          : rail_theme::U32(139, 139, 147, 255);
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
                    (io.MousePos.x < a.x || io.MousePos.y > b.y)) {
                    if (curve_scrubbing_) {
                        curve_scrubbing_ = false;
                        scene_sandbox_runtime::clear_anim_scrub();
                    }
                    frame_all();
                } else if (rail_drawing_ && !curve_scrubbing_ && hit == ~0u && !handle_hovered &&
                           !state.playing && !state.attach_preview && !locked) {
                    const bool on_ruler = io.MousePos.y > b.y && io.MousePos.x >= a.x &&
                                          io.MousePos.x <= b.x;
                    const bool on_playhead = playhead_x >= a.x && playhead_x <= b.x &&
                                             std::abs(io.MousePos.x - playhead_x) <= 9 * s &&
                                             io.MousePos.y >= a.y - 4 * s && io.MousePos.y <= b.y;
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
        draw_curve_rail_footer(state, list, reason, can_select, matching, locked);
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
        if (rail_kit::BeginPopupMenu("##curve-transport-more")) {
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
            const bool follow_fov_legacy =
                !state.stage && state.follow_active && !state.manual_active;
            const bool fov_disabled_legacy =
                state.attach_preview || state.horizontal_fov <= 0 ||
                editor_recording_locks_cameras(editor_recording_status().state) ||
                (follow_fov_legacy ? !state.ready
                                   : (!state.paused || state.playing || !state.manual_active));
            BeginDisabled(fov_disabled_legacy);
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
                if (follow_fov_legacy) {
                    editor_set_follow_fov_override(std::clamp(double(lite_fov_draft_), 10.0, 170.0));
                } else {
                    const double factor = lite_fov_factor(state.horizontal_fov, lite_fov_draft_);
                    if (std::isfinite(factor))
                        editor_request_framing_factor(factor);
                }
            }
            EndDisabled();
            TextDisabled("Replay ticks, players and kills remain in Replay.");
            rail_kit::EndPopupMenu();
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
// The rail Curves footer (the hint, Play cinematic, Seek, Undo, More, Speed,
// Pause after capture and Pause / Resume), shared by every graph source.
void OverlayPanel::draw_curve_rail_footer(const EditorSnapshot& state,
                                          const EditorCameraList& list, const char* reason,
                                          bool can_select, bool matching, bool locked) {
    using namespace ImGui;
    const float s = panel_scale;
    namespace k = rail_kit;
    namespace t = rail_theme;
    namespace f = rail_fields;
    auto& d = *rail_design_;
    const auto o = GetWindowPos();
    const float win_w = std::max(1120.0f, GetWindowWidth() / s);
    const float y = GetWindowHeight() / s - 47;
    const auto stage_tl = editor_scene_anim_snapshot();
    const auto stage_clk = scene_sandbox_runtime::anim_clock();
    k::BeginRegion(o, win_w);
    k::At(17, y - 37);
    k::Text(reason, t::text_dim);
    k::At(17, y - 11);
    const auto divider = k::Place(win_w - 34, 1);
    GetWindowDrawList()->AddRectFilled(divider.Min, divider.Max, t::U32(t::border_default));
    k::At(17, y);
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
    if (state.stage) {
        // Stage mode: play the live timeline + camera path directly in native
        // with zero seek/skip, looping cleanly to the Anim loop distance.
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
                const double now_t =
                    stage_clk.running ? stage_clk.time : double(stage_tl->playhead);
                if (now_t >= play_end - 1e-3) {
                    CameraPose tp{};
                    tp[0] = 1;
                    d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
                }
                scene_sandbox_runtime::set_anim_playing(true);
            }
        };
        if (k::Button(anim_playing ? "Stop###curve-stage-play"
                                   : "Play cinematic###curve-stage-play",
                      108, k::Btn::Primary, !can_stage_play) ||
            space_pressed) {
            toggle_stage_play();
        }
        k::ItemTooltip(anim_playing
                           ? "Stop Stage playback at the current playhead (Space)."
                           : "Play the Stage camera path and animations live (Space). Loops at "
                             "the Anim loop distance when Loop is on.");
    } else {
        const bool can_replay_play = state.ready && !state.busy && !locked &&
                                     state.camera_count >= 2 && matching && !state.playing &&
                                     state.paused && !state.attach_preview &&
                                     !cinematic_preparing_;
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
        if (k::Button(can_stop_replay ? "Stop cinematic###curve-replay-play"
                                      : "Play cinematic###curve-replay-play",
                      108, k::Btn::Primary, !(can_stop_replay || can_replay_play))) {
            if (can_stop_replay) {
                cinematic_preparing_ = false;
                d.send(EditorAction::Stop);
            } else {
                trigger_replay_play();
            }
        }
        k::ItemTooltip(can_stop_replay ? "Stop camera path playback and return to editing (Space)."
                                       : "Play the camera path cinematic (Space).");
        if (space_pressed) {
            if (state.playing) {
                d.send(EditorAction::Stop);
            } else if (can_replay_play) {
                trigger_replay_play();
            } else if (curve_source_ != 0 && stage_tl != nullptr && state.paused &&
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
    const std::uint64_t fmask = d.bar_hidden_mask;
    if (rail_part_visible(fmask, kPartSeek)) {
        k::At(135, y);
        if (k::Button("Seek here", 92, k::Btn::Secondary,
                      !state.ready || state.busy || locked || state.playing ||
                          state.attach_preview || !matching))
            d.send(EditorAction::SeekShot, lite_shot_time_);
    }
    char shot[64];
    if (state.stage && stage_tl) {
        const double shown_t = stage_clk.running ? stage_clk.time : double(stage_tl->playhead);
        const double shown_dur =
            curve_source_ == 0 && state.duration > 0.0
                ? state.duration
                : double(std::max(stage_tl->duration, 0.1f));
        std::snprintf(shot, sizeof(shot), "%.2f / %.2f s", shown_t, shown_dur);
    } else {
        std::snprintf(shot, sizeof(shot), "%.2f / %.2f s", lite_shot_time_, state.duration);
    }
    if (rail_part_visible(fmask, kPartReadout)) {
        k::At(237, y + 7);
        k::Text(shot, t::text_muted);
    }
    CameraPose p{};
    p[0] = list.revision;
    if (rail_part_visible(fmask, kPartCurveUndo)) {
        k::At(326, y);
        if (k::Button("Undo", 60, k::Btn::Secondary, !can_select || !(list.flags & 1))) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::UndoShot, 0, &p);
        }
    }
    k::At(394, y);
    if (k::Button("More", 60))
        OpenPopup("##curve-transport-more");
    SetNextWindowSize(ImVec2(296 * s, 184 * s));
    if (rail_kit::BeginPopupMenu("##curve-transport-more")) {
        k::BeginRegion(ImVec2(GetWindowPos().x + 12 * s, GetWindowPos().y + 12 * s), 272);
        k::Text("Playback and camera", t::text_primary, k::Role::BodyMedium);
        k::VGap(6);
        k::Divider();
        k::VGap(10);
        k::BeginRow(30, 8);
        if (k::Button("< Previous", 132, k::Btn::Secondary, !can_select || !state.camera_count))
            d.send(EditorAction::PreviousView);
        if (k::Button("Forward >", 132, k::Btn::Secondary, !can_select || !state.camera_count))
            d.send(EditorAction::NextView);
        k::EndRow();
        k::VGap(10);
        if (k::Button("Redo", 132, k::Btn::Secondary, !can_select || !(list.flags & 2))) {
            clear_sandbox_override();
            clear_curve_and_anim_holds();
            d.send(EditorAction::RedoShot, 0, &p);
        }
        k::VGap(10);
        k::BeginRow(30, 10);
        k::Label("FOV", 34);
        auto& n = d.number("##lite-fov", state.horizontal_fov);
        const bool follow_fov_menu = !state.stage && state.follow_active && !state.manual_active;
        const bool fov_disabled_menu =
            state.attach_preview || state.horizontal_fov <= 0 ||
            editor_recording_locks_cameras(editor_recording_status().state) ||
            (follow_fov_menu ? !state.ready : (!can_select || !state.manual_active));
        auto e = f::DragField("##lite-fov", &n.value, .1,
                              follow_fov_menu ? state.horizontal_fov : 90.0, 100,
                              fov_disabled_menu);
        const bool menu_rclick =
            follow_fov_menu && !fov_disabled_menu && ImGui::IsItemHovered() &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        n.active = e.active;
        if (follow_fov_menu && !fov_disabled_menu) {
            if (menu_rclick) {
                editor_set_follow_fov_override(0.0);
                n.pending_until = 0.0;
            } else if (e.changed || e.released) {
                n.value = std::clamp(n.value, 10.0, 170.0);
                if (editor_set_follow_fov_override(n.value))
                    n.pending_until = ImGui::GetTime() + 0.5;
            }
        } else if (e.released && can_select && state.manual_active && state.horizontal_fov > 0) {
            auto factor = lite_fov_factor(state.horizontal_fov, n.value);
            if (std::isfinite(factor))
                editor_request_framing_factor(factor);
        }
        k::EndRow();
        k::EndRegion();
        rail_kit::EndPopupMenu();
    }
    k::BeginRegion(o, win_w);
    const double speeds[]{.05, .1, .25, .5, 1, 2, 4};
    const char* labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
    int speed = 4;
    for (int i = 0; i < 7; ++i)
        if (std::abs(speeds[i] - state.playback_speed) < .0001)
            speed = i;
    if (state.stage) {
        const bool loop_on = stage_tl != nullptr && stage_tl->loop;
        const bool loop_live =
            stage_tl != nullptr && state.ready && !state.busy && !locked && !state.playing;
        k::At(win_w - 220, y);
        if (k::Tab("Loop###curve-stage-loop", loop_on, 64, !loop_live)) {
            CameraPose tp{};
            tp[0] = 2;
            tp[1] = loop_on ? 0 : 1;
            d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
        }
        k::ItemTooltip(loop_on ? "Loop on: playback repeats at the Anim loop distance."
                               : "Loop off: playback stops at the Anim loop distance.");
        k::At(win_w - 144, y + 7);
        k::Text("Speed", t::text_muted);
        k::At(win_w - 97, y);
        if (k::Dropdown("##curve-speed", &speed, labels, 7, 80,
                        !state.ready || state.busy || locked))
            d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
    } else {
        k::At(win_w - 369, y + 7);
        k::Text("Speed", t::text_muted);
        k::At(win_w - 324, y);
        if (k::Dropdown("##curve-speed", &speed, labels, 7, 80,
                        !state.ready || state.busy || locked))
            d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
        auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
        bool value = pause.value != 0;
        k::At(win_w - 234, y + 6);
        if (k::Checkbox("Pause after capture", &value) &&
            d.send(EditorAction::SetPauseAfterCapture, value ? 1 : 0)) {
            pause.value = value ? 1 : 0;
            pause.pending_until = GetTime() + 1;
        }
        k::At(win_w - 95, y);
        if (k::Button(state.paused ? "Resume" : "Pause", 78, k::Btn::Secondary,
                      !state.ready || state.busy || locked))
            d.send(EditorAction::PlayPause);
    }
    k::EndRegion();
}

// ----- Curves dock sources: Camera | Move | Face ------------------------------------
namespace {
constexpr float kCurveSourceX[3]{17, 87, 147}, kCurveSourceW[3]{68, 58, 54};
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
    (void)state;
    const float s = panel_scale;
    const float win_w = std::max(1120.0f, ImGui::GetWindowWidth() / s);
    const float center_shift = std::max(0.0f, (win_w - 1120.0f) * 0.5f);
    // Camera | Move | Face: a segmented switcher; a source without keys on the
    // Scene selection is dimmed. When Camera is active and the selected object
    // has Move or Face curves, a quiet Kara gold dot highlights those tabs.
    static const char* const kIds[3]{"Camera###curve-source-0", "Move###curve-source-1",
                                     "Face###curve-source-2"};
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
    curve_source_rect_ = ImVec4(1e9f, 1e9f, -1e9f, -1e9f);
    if (rail_part_visible(hmask, kPartCurveSource)) {
        for (int source = 0; source < 3; ++source) {
            const bool available = (curve_sources_mask_ & (1u << source)) != 0;
            k::At(kCurveSourceX[source] + center_shift, 17);
            if (k::Tab(kIds[source], curve_source_ == source, kCurveSourceW[source], !available) &&
                available && curve_source_ != source) {
                cancel_position_graph();
                ImGui::ClearActiveID();
                curve_anim_drag_ = {};
                curve_bezier_drag_ = {};
                curve_source_ = source;
            }
            const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
            if (source > 0 && available && curve_source_ == 0) {
                dl->AddCircleFilled(ImVec2(hi.x - 5.0f * s, lo.y + 5.0f * s), 2.5f * s,
                                    rail_theme::U32(rail_theme::key_gold));
            }
            curve_source_rect_ = ImVec4(std::min(curve_source_rect_.x, lo.x),
                                        std::min(curve_source_rect_.y, lo.y),
                                        std::max(curve_source_rect_.z, hi.x),
                                        std::max(curve_source_rect_.w, hi.y));
            if (source == 0) {
                k::ItemTooltip("Camera: the shot camera's position, rotation and framing curves.");
            } else if (available) {
                std::size_t key_count = 0;
                if (anim_timeline && sel_item) {
                    if (source == 1) {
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
                              source == 1
                                  ? "Move curves for %s (%zu keys): position, rotation and scale."
                                  : "Face curves for %s (%zu keys): face sliders on Pose keys.",
                              sel_name, key_count);
                k::ItemTooltip(tip);
            } else {
                k::ItemTooltip(
                    source == 1
                        ? "Move: add Move keys on an object in Anim (or right-click a root-motion clip "
                          "-> Bake movement to Move keys), then select it or right-click a key -> Edit "
                          "Move curves."
                        : "Face: add Pose keys on a character in Anim, then select it or right-click "
                          "a Pose key -> Edit Face curves.");
            }
        }
    } else {
        curve_source_rect_ = ImVec4();
    }
    // Normalize (hidden on the Camera graph's Speed group, whose Output
    // pill takes its place).
    if ((curve_source_ != 0 || curve_group_ != 3) && rail_part_visible(hmask, kPartCurveNorm)) {
        k::At(642 + center_shift, 23);
        k::Checkbox("Normalize", &curve_normalize_);
        {
            const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
            curve_normalize_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
        }
        k::ItemTooltip("Normalize: scale each channel to its own range (0 to 100%) so curves "
                       "of different sizes overlay. The active channel stays editable.");
    } else {
        curve_normalize_rect_ = ImVec4();
    }
    // Expand / Restore (After Effects-style fullscreen graph) + formatted Kara
    // help card, anchored cleanly at the top-right in both docked and expanded views.
    if (rail_part_visible(hmask, kPartCurveFit)) {
        k::At(win_w - 122, 17);
        if (k::Button(curve_fullscreen_ ? "Restore###curve-fullscreen" : "Expand###curve-fullscreen",
                      80, k::Btn::Secondary)) {
            curve_fullscreen_ = !curve_fullscreen_;
        }
        {
            const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
            curve_fullscreen_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
        }
        k::ItemTooltip(curve_fullscreen_
                           ? "Restore Curves to the bottom dock (Shift+` or Esc)."
                           : "Expand Curves to fill the Deadlock window (Shift+` while hovering). "
                             "Press Shift+` or Esc to restore.");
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
    k::At(win_w - 33, 24);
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

    const float win_w = std::max(720.f, GetWindowWidth() / s);
    const float win_h = std::max(260.f, GetWindowHeight() / s);
    const KaraCurveLayout L = compute_kara_curve_layout(
        o, s, win_w, win_h, d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true);
    k::BeginRegion(o, L.win_w);
    draw_dock_modes();

    const double duration =
        timeline ? std::max(0.1, double(std::max(timeline->duration, 0.1f))) : 1.0;
    const auto anim_now = scene_sandbox_runtime::anim_clock();
    const double now = timeline && anim_now.running ? anim_now.time
                       : timeline                  ? double(timeline->playhead)
                                                   : 0.0;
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
    std::vector<double> anim_key_times;
    anim_key_times.reserve(keys.size());
    for (int index : keys)
        anim_key_times.push_back(key_time(index));

    const bool can_anim_play = timeline != nullptr && state.ready && !state.busy && !locked &&
                               !state.playing && !state.attach_preview;
    auto toggle_anim_play = [&] {
        if (!can_anim_play)
            return;
        if (anim_now.playing) {
            scene_sandbox_runtime::set_anim_playing(false);
            CameraPose tp{};
            tp[0] = 1;
            tp[1] = std::clamp(anim_now.time, 0.0, duration);
            d.send(EditorAction::SceneAnimTimeline, 0, &tp);
        } else {
            if (state.camera_count > 0)
                editor_set_anim_camera_lock(true);
            const double play_end = anim::playback_end(*timeline);
            if (now >= play_end - 1e-3) {
                CameraPose tp{};
                tp[0] = 1;
                d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
            }
            scene_sandbox_runtime::set_anim_playing(true);
        }
    };

    // 1. #top ROW
    const char* item_name = item && item->name[0] ? item->name : "Object";
    char line2[64];
    int sel_pos = -1;
    if (curve_anim_key_ >= 0) {
        const auto at = std::find(keys.begin(), keys.end(), curve_anim_key_);
        if (at != keys.end())
            sel_pos = int(at - keys.begin());
    }
    if (keys.empty())
        std::snprintf(line2, sizeof(line2), "No keys yet");
    else if (sel_pos >= 0)
        std::snprintf(line2, sizeof(line2), "Key  %d of %zu", sel_pos + 1, keys.size());
    else
        std::snprintf(line2, sizeof(line2), "%zu key%s", keys.size(), keys.size() == 1 ? "" : "s");
    KaraCurveTopArgs targs;
    targs.cur_time = now;
    targs.tot_time = duration;
    targs.line2 = line2;
    targs.playing = anim_now.playing;
    targs.can_play = can_anim_play;
    targs.can_step = editable && !keys.empty();
    targs.loop_on = timeline != nullptr && timeline->loop;
    targs.can_loop = timeline != nullptr && state.ready && !state.busy && !locked && !state.playing;
    targs.is_speed = false;
    targs.can_fit = !keys.empty();
    bool src_changed = false;
    const auto tact = kara_draw_curve_top(
        dl, L, d, state, targs, curve_sources_mask_, curve_source_, curve_normalize_,
        curve_fullscreen_, curve_source_rect_, curve_normalize_rect_, curve_fit_rect_,
        curve_frame_all_rect_, curve_fullscreen_rect_, nullptr, src_changed);
    if (src_changed) {
        cancel_position_graph();
        ClearActiveID();
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
    }
    if (tact.fit_clicked)
        request_fit();
    auto select_anim_key_pos = [&](int pos) {
        if (pos < 0 || pos >= int(keys.size()))
            return;
        curve_anim_key_ = keys[std::size_t(pos)];
        curve_anim_key_at_ = key_time(curve_anim_key_);
        lite_shot_time_ = float(curve_anim_key_at_);
    };
    if (tact.transport_click == 0 && !keys.empty())
        select_anim_key_pos(0);
    else if (tact.transport_click == 1 && !keys.empty())
        select_anim_key_pos(sel_pos > 0 ? sel_pos - 1 : 0);
    else if (tact.transport_click == 2)
        toggle_anim_play();
    else if (tact.transport_click == 3 && !keys.empty())
        select_anim_key_pos(sel_pos >= 0 && sel_pos + 1 < int(keys.size()) ? sel_pos + 1
                                                                           : int(keys.size()) - 1);
    else if (tact.transport_click == 4 && !keys.empty())
        select_anim_key_pos(int(keys.size()) - 1);
    else if (tact.transport_click == 5 && targs.can_loop) {
        CameraPose tp{};
        tp[0] = 2;
        tp[1] = targs.loop_on ? 0 : 1;
        d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
    }

    // 2. #ruler BAND
    const bool anim_scrub_ok_top =
        timeline && !state.playing && !state.attach_preview && !locked &&
        !curve_anim_drag_.active && !curve_bezier_drag_.active;
    const auto rres =
        kara_draw_curve_ruler(dl, L, t0, t0 + view_span, 0.0, duration, anim_scrub_ok_top);
    if (rres.double_clicked) {
        if (curve_anim_scrubbing_) {
            curve_anim_scrubbing_ = false;
            scene_sandbox_runtime::clear_anim_scrub();
        }
        request_fit();
    } else if (rres.start_scrub) {
        curve_anim_scrubbing_ = true;
        if (scene_sandbox_runtime::anim_clock().playing)
            scene_sandbox_runtime::set_anim_playing(false);
    }

    // 3. #cams LANE (Object/Hero name + numbered key chips)
    {
        const int clicked = kara_draw_curve_cams(dl, L, d, item_name, false, anim_key_times,
                                                 sel_pos, t0, t0 + view_span, !keys.empty());
        if (clicked >= 0)
            select_anim_key_pos(clicked);
    }

    // 4. #gutc LEFT GUTTER (#grps | #chs | #axis) + #plot
    dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot),
                t::U32(t::border_default), s);
    {
        const AnimCurveGroup* grp_list = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned group_count = face ? 4u : light ? 6u : 3u;
        unsigned group = 0;
        for (unsigned g = 0; g < group_count; ++g)
            for (unsigned c = 0; c < grp_list[g].count; ++c)
                if (grp_list[g].channels[c] == channel)
                    group = g;
        auto pick_channel = [&](unsigned picked) {
            if (picked == channel_slot)
                return;
            channel_slot = picked;
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
            d.curve_solo = false;
            ClearActiveID();
        };
        const float grp_step = group_count > 4 ? 21.f : 26.f;
        for (unsigned g = 0; g < group_count; ++g) {
            const float gy = L.graph_y + 10.f + float(g) * grp_step;
            const ImVec2 g0 = L.pt(L.left_x, gy), g1 = L.pt(L.left_x + 62.f, gy + grp_step - 2.f);
            ImGui::SetCursorScreenPos(g0);
            const char* raw = grp_list[g].label;
            const char* hash = std::strstr(raw, "###");
            char clean[32];
            const std::size_t nlen = hash ? std::min<std::size_t>(std::size_t(hash - raw), 31)
                                          : std::min<std::size_t>(std::strlen(raw), 31);
            std::memcpy(clean, raw, nlen);
            clean[nlen] = '\0';
            char gid[40];
            std::snprintf(gid, sizeof(gid), "##kara-agrp-%u", g);
            const bool clk = ImGui::InvisibleButton(gid, ImVec2(62.f * s, (grp_step - 2.f) * s));
            const bool hov = ImGui::IsItemHovered();
            const bool active = (g == group);
            k::PaintText(dl, active ? k::Role::BodyMedium : k::Role::Body, clean,
                         L.pt(L.left_x, gy + 3.f), 14.f,
                         t::U32(keys.empty() ? t::text_dim
                                : active     ? t::text_primary
                                : hov        ? t::text_hover
                                             : t::text_muted));
            if (clk && !keys.empty() && g != group)
                pick_channel(grp_list[g].channels[0]);
        }

        // #chs column: colored channels + inline value editor on active channel.
        const float cx = L.left_x + 64.f;
        const float cw = 72.f;
        const float ch_step = grp_list[group].count > 3 ? 23.f : 26.f;
        for (unsigned ci = 0; ci < grp_list[group].count; ++ci) {
            const unsigned ch = grp_list[group].channels[ci];
            const char* cname = face ? kFaceCurvePills[ch] : anim::kMoveCurveLabels[ch];
            const float cy = L.graph_y + 10.f + float(ci) * ch_step;
            const bool is_active = (ch == channel);
            const bool dimmed = d.curve_solo && !is_active;
            const float lbl_w = (!face && ch < 3) ? 18.f : 38.f;
            ImGui::SetCursorScreenPos(L.pt(cx, cy));
            char cid[32];
            std::snprintf(cid, sizeof(cid), "##kara-ach-%u", ch);
            const bool clk = ImGui::InvisibleButton(cid, ImVec2(lbl_w * s, (ch_step - 2.f) * s));
            const ImU32 ccol = t::U32(anim_curve_color(face, ch, dimmed ? 0.38f : 1.f));
            k::PaintText(dl, is_active ? k::Role::Small : k::Role::Small, cname,
                         L.pt(cx, cy + 4.f), 13.f, ccol);
            if (clk && !keys.empty()) {
                if (is_active)
                    d.curve_solo = !d.curve_solo;
                else
                    pick_channel(ch);
            }
            if (curve_anim_key_ >= 0) {
                const double ch_val =
                    face ? anim::face_channel(plotted->poses[std::size_t(curve_anim_key_)].pose, ch)
                         : anim::move_channel(plotted->moves[std::size_t(curve_anim_key_)], ch);
                if (is_active) {
                    auto& n = d.number("##curve-anim-value", ch_val);
                    const bool value_off = !editable || curve_anim_key_ < 0 ||
                                           curve_anim_drag_.active || curve_bezier_drag_.active;
                    const float speed_step = face ? 1.0f : ch < 3 ? .25f : ch < 6 ? .1f : .01f;
                    BeginDisabled(value_off);
                    SetCursorScreenPos(L.pt(cx + lbl_w, cy + 1.f));
                    SetNextItemWidth((cw - lbl_w) * s);
                    PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
                    PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.14f, 0.14f, 0.16f, 0.9f));
                    PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.18f, 0.18f, 0.22f, 1.f));
                    PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
                    PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.92f, 0.95f, 1.f));
                    PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f * s, 2.f * s));
                    DragScalar("##curve-anim-value", ImGuiDataType_Double, &n.value, speed_step,
                               nullptr, nullptr, face ? "%.0f" : "%.1f");
                    n.active = IsItemActive();
                    if (IsItemDeactivatedAfterEdit() && !value_off && std::isfinite(n.value) &&
                        n.value != ch_val) {
                        const int idx = curve_anim_key_;
                        if (send_value(idx, n.value, false, 0, key_time(idx)))
                            n.pending_until = clock + 0.5;
                    }
                    PopStyleVar();
                    PopStyleColor(5);
                    EndDisabled();
                } else {
                    char vbuf[24];
                    kara_format_gutter_val(vbuf, sizeof(vbuf), ch_val, !face && ch == 6, face);
                    const float vw = k::TextWidth(vbuf, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, vbuf, L.pt(cx + cw - vw - 2.f, cy + 4.f), 12.f,
                                 dimmed ? rail_theme::U32(139, 139, 147, 100) : t::U32(t::text_hover));
                }
            }
        }
        const char* channel_label =
            face ? anim::kFaceCurveLabels[channel] : anim::kMoveCurveLabels[channel];
        char number[48];
        if (curve_anim_key_ >= 0) {
            format_anim_value(number, sizeof(number), face, channel, key_value(curve_anim_key_));
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s  %s", channel_label,
                          number);
        } else {
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s", channel_label);
        }
    }

    // The plot: every sample through the evaluator, exactly as playback shows it.
    const ImVec2 box0 = L.pt(L.track_x, L.graph_y);
    const ImVec2 box1 = L.pt(L.track_end, L.graph_bot);
    const ImVec2 a(box0.x, box0.y + 10.f * s), b(box1.x, box1.y - 10.f * s);
    curve_anim_plot_rect_ = ImVec4(a.x, a.y, b.x, b.y);
    curve_anim_points_.assign(timeline ? (face ? timeline->poses.size() : timeline->moves.size())
                                       : 0,
                              ImVec2());
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-anim-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    dl->AddRectFilled(box0, box1, rail_theme::U32(15, 16, 18, 255));
    const float time_left = L.pt(L.time_left, 0.f).x;
    const float time_right = L.pt(L.time_right, 0.f).x;
    auto time_x = [&](double time) {
        return time_left + float((time - t0) / view_span) * (time_right - time_left);
    };
    const int samples = std::clamp(int((time_right - time_left) / (2 * s)), 64, 900);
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
    // Nice-step grid & right-aligned #axis labels in the gutter.
    {
        const ImU32 gcol = rail_theme::U32(28, 28, 31, 255);
        const ImU32 zcol = rail_theme::U32(48, 48, 53, 255);
        if (curve_normalize_) {
            for (int i = 0; i < 3; ++i) {
                const float y_px = a.y + (b.y - a.y) * i * .5f;
                dl->AddLine(ImVec2(box0.x, y_px), ImVec2(box1.x, y_px), gcol, s);
                char lbl[16];
                std::snprintf(lbl, sizeof(lbl), "%d%%", 100 - i * 50);
                const float lw = k::TextWidth(lbl, k::Role::Small);
                k::PaintText(dl, k::Role::Small, lbl,
                             ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y_px - 6.f * s), 11.f,
                             rail_theme::U32(111, 111, 120, 255));
            }
        } else {
            double yticks[12];
            const int nticks = kara_curve_nice_ticks(range.low, range.high, yticks, 12);
            for (int i = 0; i < nticks; ++i) {
                const float y_px = value_y(range, yticks[i]);
                if (y_px < L.pt(0.f, L.graph_y + 4.f).y || y_px > L.pt(0.f, L.graph_bot - 4.f).y)
                    continue;
                dl->AddLine(ImVec2(box0.x, y_px), ImVec2(box1.x, y_px),
                            std::abs(yticks[i]) < 1e-6 ? zcol : gcol, s);
                char lbl[24];
                kara_format_axis_tick(lbl, sizeof(lbl), yticks[i], !face && channel == 6, face);
                const float lw = k::TextWidth(lbl, k::Role::Small);
                k::PaintText(dl, k::Role::Small, lbl,
                             ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y_px - 6.f * s), 11.f,
                             rail_theme::U32(111, 111, 120, 255));
            }
        }
        for (int index : keys) {
            const float kx = time_x(key_time(index));
            if (kx >= box0.x && kx <= box1.x)
                dl->AddLine(ImVec2(kx, box0.y), ImVec2(kx, box1.y),
                            index == curve_anim_key_ ? rail_theme::U32(58, 58, 64, 255) : gcol, s);
        }
    }
    dl->PushClipRect(box0, box1, true);
    auto draw_channel = [&](unsigned ch, bool active) {
        const anim::CurveRange r =
            (ch == channel || !curve_normalize_) ? range : channel_range(ch);
        const float alpha = active ? 1.f : (d.curve_solo ? 0.13f : (curve_normalize_ ? .60f : .78f));
        const ImU32 color = t::U32(anim_curve_color(face, ch, alpha));
        const float thickness = (active ? 1.6f : 1.3f) * s;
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
    // Playhead spanning #ruler + #cams + #plot (drawn after PopClipRect below).
    const float playhead_x = time_x(std::clamp(now, 0.0, duration));
    // Keys: Kara diamonds (Step uses a small square); selected key is crisp white.
    int hit = -1;
    for (int index : keys) {
        const bool dragged = curve_anim_drag_.active && curve_anim_drag_.key == index;
        const ImVec2 p(time_x(key_time(index)),
                       std::clamp(value_y(range, key_value(index)), a.y + 2 * s, b.y - 2 * s));
        curve_anim_points_[std::size_t(index)] = p;
        const bool chosen = index == curve_anim_key_ || dragged;
        const ImU32 fill =
            chosen ? rail_theme::U32(255, 255, 255, 255) : t::U32(anim_curve_color(face, channel));
        const ImU32 edge = rail_theme::U32(15, 16, 18, 255);
        const float r = (chosen ? kKeyDotChosen : kKeyDot) * s;
        switch (key_easing(index)) {
        case anim::Easing::Step:
            dl->AddRectFilled(ImVec2(p.x - r * .75f, p.y - r * .75f),
                              ImVec2(p.x + r * .75f, p.y + r * .75f), fill);
            dl->AddRect(ImVec2(p.x - r * .75f, p.y - r * .75f),
                        ImVec2(p.x + r * .75f, p.y + r * .75f), edge, 0, 0,
                        (chosen ? 2.0f : 1.5f) * s);
            break;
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
        const ImVec2 handle_lo(box0.x + 6 * s, box0.y + 6 * s);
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
        dl->PushClipRect(box0, box1, true);
        for (int i = 0; i < shown_count; ++i) {
            const bool grabbed = drag_shown == i;
            const bool hot = grabbed || handle_hit == i;
            const ImU32 arm = hot ? rail_theme::U32(212, 212, 216, 255) : rail_theme::U32(139, 139, 147, 255);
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
        const ImVec2 size = CalcTextSize(empty);
        dl->AddText(ImVec2((a.x + b.x - size.x) * .5f, (a.y + b.y - size.y) * .5f),
                    t::U32(t::text_dim), empty);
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
    const bool ruler_double_click =
        hovered && IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
        (io.MousePos.x < a.x || io.MousePos.y > b.y) && !curve_bezier_drag_.active;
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
    const bool on_time_ruler =
        io.MousePos.y > b.y && io.MousePos.x >= a.x && io.MousePos.x <= b.x;
    const bool on_playhead = anim_scrub_ok && playhead_x >= a.x && playhead_x <= b.x &&
                             std::abs(io.MousePos.x - playhead_x) <= 9 * s &&
                             io.MousePos.y >= a.y - 4 * s && io.MousePos.y <= b.y;
    if (hovered && !ruler_double_click && !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_anim_scrubbing_ && handle_hit < 0) {
        if (hit < 0 && anim_scrub_ok && (on_time_ruler || on_playhead))
            SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (IsMouseClicked(ImGuiMouseButton_Left)) {
            if (hit >= 0 && io.MousePos.x >= a.x && io.MousePos.y <= b.y + 2 * s) {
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
            } else if (io.MousePos.x >= a.x && io.MousePos.y <= b.y + 2 * s) {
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

    // Continuous playhead from #ruler through #cams and #plot.
    if (timeline && playhead_x >= box0.x - 1.f && playhead_x <= box1.x + 1.f) {
        dl->PushClipRect(L.pt(L.track_x, L.ruler_y), L.pt(L.track_end, L.graph_bot), true);
        const float cx = std::round(playhead_x) + 0.5f;
        const ImU32 ph_col = t::U32(t::playhead);
        dl->AddLine(ImVec2(cx, L.pt(0.f, L.ruler_y).y), ImVec2(cx, L.pt(0.f, L.graph_bot).y),
                    ph_col, 2.f * s);
        curve_playhead_cap(dl, cx, L.pt(0.f, L.ruler_y).y, s, ph_col);
        dl->PopClipRect();
    }

    // 5. #side + 6. #preview
    kara_draw_side_resizer(dl, L, d);
    {
        bool prev_fitted = false;
        const double old_v0 = view_t0, old_v1 = view_t1;
        kara_draw_curve_preview(dl, L, d, 0.0, duration, view_t0, view_t1, now, anim_key_times,
                                true, prev_fitted);
        if (prev_fitted)
            request_fit();
        else if (view_t0 != old_v0 || view_t1 != old_v1)
            curve_anim_time_full_ = (view_t1 - view_t0) >= duration - 1e-6;
    }

    // 7. #bottom ROW
    const bool custom_ease = curve_anim_key_ >= 0 && key_bezier(curve_anim_key_).on;
    const int cur_anim_ease =
        (curve_anim_key_ >= 0 && !custom_ease) ? int(key_easing(curve_anim_key_)) : -1;
    KaraCurveBottomArgs bargs;
    bargs.cam_idx = sel_pos;
    bargs.cam_count = int(keys.size());
    bargs.stepper_label = "Key";
    bargs.can_step_cam = !keys.empty();
    bargs.can_seek = timeline != nullptr && state.ready && !state.busy && !locked && !state.playing;
    bargs.ease_ok = editable && curve_anim_key_ >= 0;
    bargs.ease_current = cur_anim_ease;
    bargs.ease_custom = custom_ease || curve_bezier_drag_.active;
    bargs.can_undo = can_select && ((list.flags & 1u) != 0);
    bargs.can_redo = can_select && ((list.flags & 2u) != 0);
    bargs.playing = anim_now.playing;
    bargs.can_play = can_anim_play;
    bargs.can_stop = can_anim_play;
    bargs.stage_loop_on = targs.loop_on;
    bargs.stage_loop_ok = targs.can_loop;
    const auto bact = kara_draw_curve_bottom(dl, L, d, state, bargs, curve_ease_rects_);
    if (bact.step_cam < 0 && !keys.empty())
        select_anim_key_pos(sel_pos > 0 ? sel_pos - 1 : 0);
    else if (bact.step_cam > 0 && !keys.empty())
        select_anim_key_pos(sel_pos >= 0 && sel_pos + 1 < int(keys.size()) ? sel_pos + 1
                                                                           : int(keys.size()) - 1);
    if (bact.seek_here && timeline) {
        CameraPose tp{};
        tp[0] = 1;
        tp[1] = std::clamp(now, 0.0, duration);
        d.send(EditorAction::SceneAnimTimeline, 0, &tp);
    }
    if (bact.ease_click >= 0 && bargs.ease_ok)
        send_easing(curve_anim_key_, anim::Easing(bact.ease_click));
    if (bact.undo_click) {
        CameraPose up{};
        up[0] = list.revision;
        clear_sandbox_override();
        clear_curve_and_anim_holds();
        d.send(EditorAction::UndoShot, 0, &up);
    }
    if (bact.redo_click) {
        CameraPose rp{};
        rp[0] = list.revision;
        clear_sandbox_override();
        clear_curve_and_anim_holds();
        d.send(EditorAction::RedoShot, 0, &rp);
    }
    if (bact.play_click)
        toggle_anim_play();
    if (bact.loop_toggle && targs.can_loop) {
        CameraPose tp{};
        tp[0] = 2;
        tp[1] = targs.loop_on ? 0 : 1;
        d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
    }
    k::EndRegion();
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

    const float win_w = std::max(720.f, GetWindowWidth() / s);
    const float win_h = std::max(260.f, GetWindowHeight() / s);
    const KaraCurveLayout L = compute_kara_curve_layout(
        o, s, win_w, win_h, d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true);
    k::BeginRegion(o, L.win_w);
    draw_dock_modes();

    const bool selected = speed_sel_ >= 0 && speed_sel_ < key_count;
    const bool idle = !speed_drag_.active;
    const auto stage_tl = editor_scene_anim_snapshot();
    const auto stage_clk = scene_sandbox_runtime::anim_clock();
    const bool stage_anim_playing = state.stage && stage_clk.playing;
    const bool can_stage_play = state.stage && stage_tl != nullptr && state.ready && !state.busy &&
                                !locked && !state.playing && !state.attach_preview;
    const bool can_replay_play = !state.stage && state.ready && !state.busy && !locked &&
                                 state.camera_count >= 2 && matching && !state.playing &&
                                 state.paused && !state.attach_preview && !cinematic_preparing_;
    const bool can_stop_replay = !state.stage && state.playing && !locked;
    const bool is_playing_now = state.stage ? stage_anim_playing : can_stop_replay;
    auto toggle_play = [&] {
        if (state.stage) {
            if (!can_stage_play)
                return;
            if (stage_anim_playing) {
                scene_sandbox_runtime::set_anim_playing(false);
                CameraPose tp{};
                tp[0] = 1;
                tp[1] = std::clamp(stage_clk.time, 0.0, double(stage_tl->duration));
                d.send(EditorAction::SceneAnimTimeline, 0, &tp);
            } else {
                if (state.camera_count > 0)
                    editor_set_anim_camera_lock(true);
                scene_sandbox_runtime::set_anim_playing(true);
            }
        } else {
            if (can_stop_replay) {
                cinematic_preparing_ = false;
                d.send(EditorAction::Stop);
            } else if (can_replay_play) {
                EditorCinematicStatus prev{};
                if (editor_cinematic_status(prev) &&
                    (!cinematic_token_ || std::int32_t(prev.token - cinematic_token_) > 0))
                    cinematic_token_ = prev.token;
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
    };

    // 1. #top ROW (with Reset to 1x + [◆ Add key | 🗑] right controls)
    char line2[64];
    if (key_count == 0)
        std::snprintf(line2, sizeof(line2), "No speed keys");
    else if (selected)
        std::snprintf(line2, sizeof(line2), "Key  %d of %d", speed_sel_ + 1, key_count);
    else
        std::snprintf(line2, sizeof(line2), "%d speed key%s", key_count, key_count == 1 ? "" : "s");
    KaraCurveTopArgs targs;
    targs.cur_time = now;
    targs.tot_time = shot;
    targs.line2 = line2;
    targs.playing = is_playing_now;
    targs.can_play = state.stage ? can_stage_play : (can_replay_play || can_stop_replay);
    targs.can_step = can_select;
    targs.loop_on = state.stage && stage_tl != nullptr && stage_tl->loop;
    targs.can_loop =
        state.stage && stage_tl != nullptr && state.ready && !state.busy && !locked &&
        !state.playing;
    targs.is_speed = true;
    targs.can_fit = true;
    targs.can_speed_add = editable && idle && key_count < int(sc::kMaxKeys);
    targs.can_speed_del = editable && idle && selected;
    targs.can_speed_reset = editable && idle && key_count > 0;
    bool src_changed = false;
    const auto tact = kara_draw_curve_top(
        dl, L, d, state, targs, curve_sources_mask_, curve_source_, curve_normalize_,
        curve_fullscreen_, curve_source_rect_, curve_normalize_rect_, curve_fit_rect_,
        curve_frame_all_rect_, curve_fullscreen_rect_, speed_rects_, src_changed);
    if (src_changed) {
        speed_drag_ = {};
        ClearActiveID();
    }
    if (tact.speed_add)
        send(0, sc::kOpAdd, std::round(now * 10000.0) / 10000.0, 0, double(sc::kEaseSmooth));
    if (tact.speed_del && send(double(speed_sel_), sc::kOpDelete))
        speed_sel_ = -1;
    if (tact.speed_reset && send(0, sc::kOpReset))
        speed_sel_ = -1;
    if (tact.transport_click == 0)
        lite_shot_time_ = 0.f;
    else if (tact.transport_click == 1 && can_select && state.camera_count > 0)
        d.send(EditorAction::PreviousView);
    else if (tact.transport_click == 2)
        toggle_play();
    else if (tact.transport_click == 3 && can_select && state.camera_count > 0)
        d.send(EditorAction::NextView);
    else if (tact.transport_click == 4)
        lite_shot_time_ = float(shot);
    else if (tact.transport_click == 5 && targs.can_loop) {
        CameraPose tp{};
        tp[0] = 2;
        tp[1] = targs.loop_on ? 0 : 1;
        d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
    }

    // 2. #ruler BAND
    const auto rres = kara_draw_curve_ruler(dl, L, 0.0, shot, 0.0, shot, can_select && idle);
    if (rres.start_scrub) {
        const double frac = std::clamp(
            double((io.MousePos.x - L.pt(L.time_left, 0.f).x) /
                   std::max(1.f, L.pt(L.time_right - L.time_left, 0.f).x - L.o.x)),
            0.0, 1.0);
        lite_shot_time_ = float(std::clamp(frac * shot, 0.0, shot));
    }

    // 3. #cams LANE (camera chips if shot has cameras)
    {
        const auto cuts = editor_camera_cuts_snapshot();
        const char* cam_name = cuts ? cuts->name(cuts->active) : "Cam A";
        std::vector<double> ctimes;
        if (graph && graph->enabled()) {
            ctimes.reserve(graph->graph_keys().size());
            for (const auto& gk : graph->graph_keys())
                ctimes.push_back(gk.time);
        }
        const int active_ci =
            graph && state.selected_camera < ctimes.size() ? int(state.selected_camera) : -1;
        const int clicked = kara_draw_curve_cams(dl, L, d, cam_name, true, ctimes, active_ci, 0.0,
                                                 shot, can_select);
        if (clicked >= 0 && std::size_t(clicked) < ctimes.size()) {
            lite_shot_time_ = float(ctimes[std::size_t(clicked)]);
            if (graph && unsigned(clicked) != state.selected_camera)
                request_curve(EditorAction::SelectCurveCamera, *graph, unsigned(clicked));
        }
    }

    // 4. #gutc LEFT GUTTER (#grps | #chs | #axis) + #plot
    dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot),
                t::U32(t::border_default), s);

    // #grps column
    for (int gi = 0; gi < 4; ++gi) {
        const float gy = L.graph_y + 10.f + gi * 26.f;
        const ImVec2 g0 = L.pt(L.left_x, gy), g1 = L.pt(L.left_x + 62.f, gy + 24.f);
        ImGui::SetCursorScreenPos(g0);
        const bool clk = ImGui::InvisibleButton(groups[gi], ImVec2(62.f * s, 24.f * s));
        const bool hov = ImGui::IsItemHovered();
        curve_group_rects_[gi] = ImVec4(g0.x, g0.y, g1.x, g1.y);
        const bool active = (curve_group_ == gi);
        k::PaintText(dl, active ? k::Role::BodyMedium : k::Role::Body, groups[gi],
                     L.pt(L.left_x, gy + 4.f), 14.f,
                     t::U32(active ? t::text_primary : hov ? t::text_hover : t::text_muted));
        if (clk && curve_group_ != gi) {
            speed_drag_ = {};
            ClearActiveID();
            curve_group_ = gi;
        }
    }

    // #chs column: Key (inline editable speed), Path (shot duration), Plays (output duration)
    {
        auto format_sec = [](char* out, std::size_t cap, double secs) {
            if (secs < 100.0)
                std::snprintf(out, cap, "%.1f s", secs);
            else {
                const int whole = int(std::lround(secs));
                std::snprintf(out, cap, "%d:%02d", whole / 60, whole % 60);
            }
        };
        const float cx = L.left_x + 64.f;
        const float cw = 76.f;
        // Row 0: Key speed
        const float y0 = L.graph_y + 10.f;
        k::PaintText(dl, k::Role::Small, "Key", L.pt(cx, y0 + 5.f), 13.f, t::U32(t::text_muted));
        {
            const bool value_off = !editable || !selected || speed_drag_.active;
            const double published =
                selected ? (speed_drag_.active ? speed_drag_.speed
                                               : keys[std::size_t(speed_sel_)].speed)
                         : 1.0;
            auto& n = d.number("##speed-value", published);
            BeginDisabled(value_off);
            SetCursorScreenPos(L.pt(cx + 28.f, y0 + 1.f));
            SetNextItemWidth((cw - 28.f) * s);
            PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
            PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.14f, 0.14f, 0.16f, 0.9f));
            PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.18f, 0.18f, 0.22f, 1.f));
            PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
            PushStyleColor(ImGuiCol_Text,
                           selected ? ImVec4(0.95f, 0.95f, 0.97f, 1.f)
                                    : ImVec4(0.55f, 0.55f, 0.58f, 1.f));
            PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f * s, 3.f * s));
            const double sp_min = sc::kSpeedMin, sp_max = sc::kSpeedMax;
            DragScalar("##speed-value", ImGuiDataType_Double, &n.value, 0.005f, &sp_min, &sp_max,
                       selected ? "%.2fx" : "--", ImGuiSliderFlags_AlwaysClamp);
            n.active = IsItemActive();
            if (IsItemDeactivatedAfterEdit() && !value_off && std::isfinite(n.value)) {
                const double val = std::clamp(n.value, sc::kSpeedMin, sc::kSpeedMax);
                if (std::abs(val - published) > 1e-9) {
                    const auto& key = keys[std::size_t(speed_sel_)];
                    if (send(double(speed_sel_), sc::kOpEdit, key.time, val))
                        n.pending_until = clock + 0.5;
                }
                n.value = val;
            }
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                k::ShowTooltip(selected ? "Selected key speed (0.05x to 4x): drag or Ctrl+click."
                                        : "Select a speed key to edit its speed.");
            PopStyleVar();
            PopStyleColor(5);
            EndDisabled();
        }
        // Row 1: Path duration (speed_rects_[3])
        const float y1 = L.graph_y + 36.f;
        char shot_s[24];
        format_sec(shot_s, sizeof(shot_s), shot);
        k::PaintText(dl, k::Role::Small, "Path", L.pt(cx, y1 + 5.f), 13.f, t::U32(t::text_muted));
        {
            const float sw = k::TextWidth(shot_s, k::Role::Small);
            k::PaintText(dl, k::Role::Small, shot_s, L.pt(cx + cw - sw, y1 + 5.f), 13.f,
                         t::U32(t::text_hover));
        }
        speed_rects_[3] = ImVec4(L.pt(cx, y1).x, L.pt(cx, y1).y, L.pt(cx + cw, y1 + 22.f).x,
                                 L.pt(cx + cw, y1 + 22.f).y);
        // Row 2: Plays duration (speed_rects_[4])
        const float y2 = L.graph_y + 62.f;
        char out_s[24];
        format_sec(out_s, sizeof(out_s), out_total);
        k::PaintText(dl, k::Role::Small, "Plays", L.pt(cx, y2 + 5.f), 13.f, t::U32(t::text_muted));
        {
            const float ow = k::TextWidth(out_s, k::Role::Small);
            k::PaintText(dl, k::Role::Small, out_s, L.pt(cx + cw - ow, y2 + 5.f), 13.f,
                         t::U32(shown.empty() ? t::text_muted : t::text_primary));
        }
        speed_rects_[4] = ImVec4(L.pt(cx, y2).x, L.pt(cx, y2).y, L.pt(cx + cw, y2 + 22.f).x,
                                 L.pt(cx + cw, y2 + 22.f).y);
        if (IsMouseHoveringRect(ImVec2(speed_rects_[3].x, speed_rects_[3].y),
                                ImVec2(speed_rects_[4].z, speed_rects_[4].w))) {
            char tip[128];
            std::snprintf(tip, sizeof(tip),
                          "Path: authored length (%s)\nPlays: output duration with speed curve (%s)\n"
                          "At playhead: %.2fx \xC2\xB7 out %.2f s",
                          shot_s, out_s, map.speed_at(now), map.out_time(now));
            k::ShowTooltip(tip);
        }
    }

    // The plot: log2(speed) from 0.05x (bottom) to 4x (top); 1x dashed reference line.
    const ImVec2 box0 = L.pt(L.track_x, L.graph_y);
    const ImVec2 box1 = L.pt(L.track_end, L.graph_bot);
    const ImVec2 a(box0.x, box0.y + 10.f * s), b(box1.x, box1.y - 10.f * s);
    speed_rects_[5] = ImVec4(a.x, a.y, b.x, b.y);
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-speed-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    dl->AddRectFilled(box0, box1, rail_theme::U32(15, 16, 18, 255));
    const float time_left = L.pt(L.time_left, 0.f).x;
    const float time_right = L.pt(L.time_right, 0.f).x;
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
    // Grid & right-aligned #axis labels in the gutter (4x, 1x, 0.25x, 0.05x).
    {
        static constexpr struct {
            double speed;
            const char* label;
            bool label_it;
        } kGrid[]{{.05, "0.05x", true}, {.25, "0.25x", true}, {.5, "0.5x", false},
                  {2, "2x", false},     {4, "4x", true}};
        for (const auto& line : kGrid) {
            const float y = speed_y(line.speed);
            dl->AddLine(ImVec2(box0.x, y), ImVec2(box1.x, y), rail_theme::U32(28, 28, 31, 255), s);
            if (line.label_it) {
                const float lw = k::TextWidth(line.label, k::Role::Small);
                k::PaintText(dl, k::Role::Small, line.label,
                             ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y - 6.f * s), 11.f,
                             rail_theme::U32(111, 111, 120, 255));
            }
        }
        const float y1 = speed_y(1.0);
        if (shown.empty())
            dl->AddLine(ImVec2(box0.x, y1), ImVec2(box1.x, y1), rail_theme::U32(93, 93, 93, 255), s);
        else
            for (float x = box0.x; x < box1.x; x += 10 * s)
                dl->AddLine(ImVec2(x, y1), ImVec2(std::min(box1.x, x + 6 * s), y1),
                            rail_theme::U32(93, 93, 93, 255), s);
        {
            const float lw = k::TextWidth("1x", k::Role::Small);
            k::PaintText(dl, k::Role::Small, "1x",
                         ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y1 - 6.f * s), 11.f,
                         t::U32(t::text_muted));
        }
        for (int i = 0; i < int(shown.size()); ++i) {
            const float kx = time_x(shown[std::size_t(i)].time);
            dl->AddLine(ImVec2(kx, box0.y), ImVec2(kx, box1.y),
                        i == speed_sel_ ? rail_theme::U32(58, 58, 64, 255) : rail_theme::U32(28, 28, 31, 255), s);
        }
    }
    dl->PushClipRect(box0, box1, true);
    const ImU32 kSpeedSilver = rail_theme::U32(212, 212, 216, 255);
    if (shown.empty()) {
        const char* hint = "Constant 1.0x. Double-click or press Add key.";
        const float w = k::TextWidth(hint, k::Role::Small) * s;
        k::PaintText(dl, k::Role::Small, hint,
                     ImVec2((box0.x + box1.x - w) * 0.5f, speed_y(1.0) - 22.f * s), 13.f,
                     t::U32(t::text_dim));
    } else {
        const auto pts = sc::points(shown.data(), shown.size(), shot);
        std::vector<ImVec2> line;
        line.reserve(pts.size());
        for (const auto& p : pts)
            line.emplace_back(time_x(p.t), speed_y(p.s));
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

    // Continuous playhead from #ruler through #cams and #plot.
    {
        const float px = time_x(now);
        if (px >= box0.x - 1.f && px <= box1.x + 1.f) {
            dl->PushClipRect(L.pt(L.track_x, L.ruler_y), L.pt(L.track_end, L.graph_bot), true);
            const float cx = std::round(px) + 0.5f;
            const ImU32 ph = t::U32(t::playhead);
            dl->AddLine(ImVec2(cx, L.pt(0.f, L.ruler_y).y), ImVec2(cx, L.pt(0.f, L.graph_bot).y),
                        ph, 2.f * s);
            curve_playhead_cap(dl, cx, L.pt(0.f, L.ruler_y).y, s, ph);
            dl->PopClipRect();
        }
    }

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
                                : drag.press_time +
                                      double(dx / std::max(1.f, time_right - time_left)) * shot;
                drag.time = std::round(std::clamp(time, std::min(low, high), std::max(low, high)) *
                                       10000.0) /
                            10000.0;
                double speed = std::round(std::clamp(y_speed(io.MousePos.y), sc::kSpeedMin,
                                                     sc::kSpeedMax) * 100.0) /
                               100.0;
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
    } else if (hovered && IsMouseDoubleClicked(ImGuiMouseButton_Left) && hover_key < 0) {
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
    const bool dock_hot =
        IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                        ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if (dock_hot && !io.WantTextInput && editable && selected && idle &&
        (IsKeyPressed(ImGuiKey_Delete, false) || IsKeyPressed(ImGuiKey_Backspace, false)) &&
        send(double(speed_sel_), sc::kOpDelete))
        speed_sel_ = -1;

    // 5. #side + 6. #preview
    kara_draw_side_resizer(dl, L, d);
    {
        std::vector<double> sktimes;
        sktimes.reserve(shown.size());
        for (const auto& sk : shown)
            sktimes.push_back(sk.time);
        double vs = 0.0, ve = shot;
        bool dummy_fit = false;
        kara_draw_curve_preview(dl, L, d, 0.0, shot, vs, ve, now, sktimes, false, dummy_fit);
    }

    // 7. #bottom ROW
    KaraCurveBottomArgs bargs;
    bargs.cam_idx = (graph && state.selected_camera < state.camera_count)
                        ? int(state.selected_camera)
                        : -1;
    bargs.cam_count = int(state.camera_count);
    bargs.stepper_label = "Camera";
    bargs.can_step_cam = can_select && state.camera_count > 0;
    bargs.can_seek = state.ready && !state.busy && !locked && !state.playing &&
                     !state.attach_preview && matching;
    bargs.ease_ok = editable && idle && selected;
    bargs.ease_current = selected ? int(keys[std::size_t(speed_sel_)].ease) : -1;
    bargs.ease_custom = false;
    bargs.ease_labels[0] = "Linear";
    bargs.ease_labels[1] = "Smooth";
    bargs.ease_labels[2] = "Step";
    bargs.can_undo = can_select && ((list.flags & 1u) != 0);
    bargs.can_redo = can_select && ((list.flags & 2u) != 0);
    bargs.playing = is_playing_now;
    bargs.can_play = state.stage ? can_stage_play : can_replay_play;
    bargs.can_stop = state.stage ? can_stage_play : can_stop_replay;
    bargs.stage_loop_on = targs.loop_on;
    bargs.stage_loop_ok = targs.can_loop;
    const auto bact = kara_draw_curve_bottom(dl, L, d, state, bargs, curve_ease_rects_);
    if (bact.step_cam < 0)
        d.send(EditorAction::PreviousView);
    else if (bact.step_cam > 0)
        d.send(EditorAction::NextView);
    if (bact.seek_here)
        d.send(EditorAction::SeekShot, lite_shot_time_);
    if (bact.ease_click >= 0 && bargs.ease_ok)
        send(double(speed_sel_), sc::kOpEase, double(bact.ease_click));
    if (bact.undo_click) {
        CameraPose up{};
        up[0] = list.revision;
        clear_sandbox_override();
        clear_curve_and_anim_holds();
        d.send(EditorAction::UndoShot, 0, &up);
    }
    if (bact.redo_click) {
        CameraPose rp{};
        rp[0] = list.revision;
        clear_sandbox_override();
        clear_curve_and_anim_holds();
        d.send(EditorAction::RedoShot, 0, &rp);
    }
    if (bact.play_click)
        toggle_play();
    if (bact.loop_toggle && targs.can_loop) {
        CameraPose tp{};
        tp[0] = 2;
        tp[1] = targs.loop_on ? 0 : 1;
        d.send(EditorAction::SceneAnimTimeline, 0.0, &tp);
    }
    k::EndRegion();
}
} // namespace dolly
