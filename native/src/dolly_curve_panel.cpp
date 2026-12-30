#include "dolly_overlay_panel.hpp"
#include "dolly_anim_layers.hpp"
#include "dolly_anim_timeline.hpp"
#include "dolly_curve_sculpt.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_lite.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_icons.h"
#include "dolly_visualization_runtime.hpp"
#include "dolly_ui_tokens_generated.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dolly {
namespace {
const char* const groups[]{"Position", "Rotation", "Framing", "Speed"};
const char* const channels[]{"X", "Y", "Z", "Pitch", "Yaw", "Roll", "Aspect ratio"};
constexpr unsigned kAnimCurveColors[9]{0xF0525A, 0x7DC242, 0x4C8DF6, 0xF0525A, 0x7DC242,
                                       0x4C8DF6, 0xE9A23B, 0xE9A23B, 0x6FD3C8};
unsigned rail_curve_rgb(unsigned channel) {
    return channel < 3 ? kAnimCurveColors[channel] : kAnimCurveColors[channel % 9];
}
constexpr float kKeyDot = 3.75f, kKeyDotChosen = 5.0f, kHandleDot = 3.0f;
void key_circle(ImDrawList* draw, ImVec2 p, float s, ImU32 fill, bool chosen) {
    const float r = (chosen ? kKeyDotChosen : kKeyDot) * s;
    const ImVec2 d[]{ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                     ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
    draw->AddConvexPolyFilled(d, 4, chosen ? rail_theme::U32(255, 255, 255, 255) : fill);
    draw->AddPolyline(d, 4, rail_theme::U32(15, 16, 18, 255), ImDrawFlags_Closed,
                      (chosen ? 2.0f : 1.5f) * s);
}
void handle_dot(ImDrawList* draw, ImVec2 p, float s, bool hot, bool grabbed) {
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
                const double t_lo = a + seg * u, t_hi = b - seg * u;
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
double channel_min(unsigned channel) { return channel == 6 ? .5 : -1e8; }
double channel_max(unsigned channel) { return channel == 6 ? 4 : 1e8; }
bool request_curve(EditorAction action, const VisualizationPath& graph, unsigned index,
                   unsigned channel = 0, double value = 0) {
    CameraPose request{double(graph.project_revision()),
                       double(channel),
                       value,
                       graph.graph_keys()[index].time,
                       double(std::uint32_t(graph.session_id())),
                       double(std::uint32_t(graph.session_id() >> 32)),
                       0};
    return editor_enqueue(action, index, &request);
}
bool request_ease(const VisualizationPath& graph, unsigned index, std::uint32_t word) {
    return index + 1 < graph.graph_keys().size() &&
           request_curve(EditorAction::SetCameraEase, graph, index, 0, double(word));
}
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
    for (int preset = 0; preset < 2; ++preset) {
        const CameraEase p = camera_ease_preset(unsigned(preset));
        if (ease.x1 == p.x1 && ease.y1 == p.y1 && ease.x2 == p.x2 && ease.y2 == p.y2)
            return preset;
    }
    return -1;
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
struct ClippedPolyline {
    ImDrawList* dl;
    ImU32 color;
    float thickness;
    std::vector<ImVec2> strip;
    void flush() {
        if (strip.size() >= 2)
            dl->AddPolyline(strip.data(), int(strip.size()), color, ImDrawFlags_None, thickness);
        strip.clear();
    }
    void add_clipped(ImVec2 p, ImVec2 q, const ImVec2& lo, const ImVec2& hi) {
        if (clip_segment(p, q, lo, hi)) {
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
};
struct ScopedInlineDragStyle {
    int vars;
    ScopedInlineDragStyle(float s, ImVec4 text_col, float pad_y, bool rounded = false)
        : vars(rounded ? 2 : 1) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.14f, 0.14f, 0.16f, 0.9f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.18f, 0.18f, 0.22f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, text_col);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f * s, pad_y * s));
        if (rounded)
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.f * s);
    }
    ~ScopedInlineDragStyle() {
        ImGui::PopStyleVar(vars);
        ImGui::PopStyleColor(5);
    }
};
bool kara_is_dock_hot() {
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                  ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
           ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
}
void send_anim_playhead(RailDesignState& d, double time_s) {
    d.send_pose(EditorAction::SceneAnimTimeline, 0, {1, time_s});
}
void send_stage_loop(RailDesignState& d, bool next_on) {
    d.send_pose(EditorAction::SceneAnimTimeline, 0.0, {2, next_on ? 1 : 0});
}
void curve_tooltip(float scale, const char* title, const char* value, const char* help) {
    using namespace ImGui;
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

struct KaraCurveLayout {
    ImVec2 o{};
    float s = 1.f;
    float win_w = 1120.f, win_h = 359.f;
    float left_x = 20.f, right_x = 1100.f, gutter_w = 184.f;
    float track_x = 204.f, track_end = 1078.f;
    float time_left = 224.f, time_right = 1058.f;
    float top_y = 10.f, ruler_y = 59.f, ruler_h = 20.f;
    float cams_y = 79.f, cams_h = 32.f;
    float sculpt_y = 111.f, sculpt_h = 0.f;
    float graph_y = 111.f, graph_bot = 255.f;
    float preview_y = 275.f, preview_h = 20.f, bottom_y = 311.f;
    bool show_cams = true, show_sculpt = false, show_side = true, show_preview = true;
    ImVec2 pt(float x, float y) const noexcept { return ImVec2(o.x + x * s, o.y + y * s); }
};

KaraCurveLayout compute_kara_curve_layout(ImVec2 o, float s, float win_w, float win_h,
                                          std::uint64_t mask, float lane_h, bool fullscreen,
                                          bool want_cams, bool want_sculpt = false) {
    KaraCurveLayout L;
    L.o = o;
    L.s = s;
    L.win_w = std::max(720.f, win_w);
    L.win_h = std::max(260.f, win_h);
    L.right_x = L.win_w - 20.f;
    L.track_x = L.left_x + L.gutter_w;
    L.show_side = rail_part_visible(mask, kPartSide) && !fullscreen;
    L.track_end = L.show_side ? (L.right_x - 22.f) : L.right_x;
    L.time_left = L.track_x + 20.f;
    L.time_right = std::max(L.time_left + 40.f, L.track_end - 20.f);
    L.show_cams = want_cams && rail_part_visible(mask, kPartCams);
    L.cams_y = L.ruler_y + L.ruler_h;
    L.cams_h = L.show_cams ? std::clamp(lane_h, 24.f, 64.f) : 0.f;
    L.show_sculpt = want_sculpt;
    L.sculpt_y = L.cams_y + L.cams_h;
    L.sculpt_h = L.show_sculpt ? 32.f : 0.f;
    L.graph_y = L.sculpt_y + L.sculpt_h;
    L.show_preview = rail_part_visible(mask, kPartPreview);
    L.bottom_y = L.win_h - 48.f;
    L.preview_y = L.show_preview ? (L.bottom_y - 16.f - L.preview_h) : L.bottom_y;
    L.graph_bot = std::max(L.graph_y + 80.f, L.show_preview ? (L.preview_y - 20.f) : (L.bottom_y - 16.f));
    return L;
}

struct CurveSculptUiState {
    ImGuiContext* ctx = nullptr;
    bool active = false;
    bool window_init = false;
    std::uint64_t target_sig = 0;
    double range_start = 0.0;
    double range_end = 0.0;
    curve_sculpt::FeatherWindow win{0.6, 1.4, 3.6, 4.6, curve_sculpt::FalloffKind::Smoothstep};
    curve_sculpt::FilterKind filter = curve_sculpt::FilterKind::FrechetSmooth;
    float strength = 0.65f;
    float rdp_tol_deg = 2.0f;
    int drag_handle = -1; // 0..3 = t0..t3, 4 = body slide [t0..t3]
    double body_drag_mouse_t = 0.0;
    curve_sculpt::FeatherWindow body_drag_orig{};
    bool slider_dragging = false;
    // Bone curve mode state
    std::uint32_t bone_uid = 0;
    std::uint32_t bone_key = 0;
    int bone_axis = 0; // 0=Pitch, 1=Yaw, 2=Roll
    int bone_sel_key = -1;
    // Bone direct editing drag + optimistic hold
    bool bone_drag_active = false;
    bool bone_drag_moved = false;
    int bone_drag_axis_lock = 0; // 0=free, 1=angle, 2=time
    int bone_drag_key_idx = -1;
    std::uint32_t bone_drag_layer_id = 0;
    std::uint32_t bone_drag_key_id = 0;
    int bone_drag_base_idx = -1;
    std::array<float, 3> bone_drag_orig_euler{0.f, 0.f, 0.f};
    std::array<float, 3> bone_drag_euler{0.f, 0.f, 0.f};
    double bone_drag_orig_time = 0.0;
    double bone_drag_time = 0.0;
    ImVec2 bone_drag_mouse{0.f, 0.f};
    bool bone_hold_active = false;
    std::uint32_t bone_hold_uid = 0;
    std::uint32_t bone_hold_layer_id = 0;
    std::uint32_t bone_hold_key_id = 0;
    int bone_hold_base_idx = -1;
    std::uint32_t bone_hold_bone_key = 0;
    std::array<float, 3> bone_hold_euler{0.f, 0.f, 0.f};
    double bone_hold_time = 0.0;
    bool bone_hold_retime = false;
    std::uint32_t bone_hold_seq = 0;
    double bone_hold_until = 0.0;
};

CurveSculptUiState& curve_sculpt_ui() {
    static CurveSculptUiState st;
    ImGuiContext* cur = ImGui::GetCurrentContext();
    if (st.ctx != cur) {
        st = CurveSculptUiState{};
        st.ctx = cur;
    }
    return st;
}

void ensure_sculpt_window(CurveSculptUiState& sc, double start_t, double end_t,
                          double keys_lo = 1.0, double keys_hi = -1.0,
                          std::uint64_t target_sig = 0) noexcept {
    const double span = std::max(0.1, end_t - start_t);
    const bool need_init = !sc.window_init ||
                           (target_sig != 0 && sc.target_sig != target_sig) ||
                           std::abs(sc.range_start - start_t) > 0.05 ||
                           std::abs(sc.range_end - end_t) > 0.05;
    if (need_init) {
        if (keys_hi > keys_lo + 0.05) {
            const double klo = std::clamp(keys_lo, start_t, end_t);
            const double khi = std::clamp(keys_hi, klo, end_t);
            const double kspan = khi - klo;
            if (kspan > 0.05) {
                sc.win.t0 = klo;
                sc.win.t1 = klo + kspan * 0.15;
                sc.win.t2 = khi - kspan * 0.15;
                sc.win.t3 = khi;
            } else {
                sc.win.t0 = start_t + span * 0.10;
                sc.win.t1 = start_t + span * 0.28;
                sc.win.t2 = start_t + span * 0.68;
                sc.win.t3 = start_t + span * 0.86;
            }
        } else {
            sc.win.t0 = start_t + span * 0.10;
            sc.win.t1 = start_t + span * 0.28;
            sc.win.t2 = start_t + span * 0.68;
            sc.win.t3 = start_t + span * 0.86;
        }
        sc.range_start = start_t;
        sc.range_end = end_t;
        sc.target_sig = target_sig;
        sc.window_init = true;
    }
    sc.win.t0 = std::clamp(sc.win.t0, start_t, end_t);
    sc.win.t1 = std::clamp(sc.win.t1, sc.win.t0, end_t);
    sc.win.t2 = std::clamp(sc.win.t2, sc.win.t1, end_t);
    sc.win.t3 = std::clamp(sc.win.t3, sc.win.t2, end_t);
}

void kara_draw_dashed_polyline(ImDrawList* dl, const std::vector<ImVec2>& pts, ImU32 col,
                               float thickness, float dash_px, float gap_px) {
    if (pts.size() < 2 || !dl)
        return;
    const double dash = std::max(1.0, double(dash_px));
    const double gap = std::max(1.0, double(gap_px));
    const double period = dash + gap;
    const ImVec2 clip_min = dl->GetClipRectMin();
    const ImVec2 clip_max = dl->GetClipRectMax();
    const double pad = period * 2.0 + double(thickness) * 2.0;
    const double min_x = double(clip_min.x) - pad, max_x = double(clip_max.x) + pad;
    const double min_y = double(clip_min.y) - pad, max_y = double(clip_max.y) + pad;
    double phase = 0.0;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        const double x0 = double(pts[i].x), y0 = double(pts[i].y);
        const double x1 = double(pts[i + 1].x), y1 = double(pts[i + 1].y);
        if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1))
            continue;
        const double dx = x1 - x0, dy = y1 - y0;
        const double seg = std::hypot(dx, dy);
        if (!(seg > 1e-4) || !std::isfinite(seg))
            continue;
        // Liang-Barsky clip to expanded visible rect so off-screen spikes never loop heavily.
        double t0 = 0.0, t1 = 1.0;
        auto clip_edge = [&](double p, double q) -> bool {
            if (std::abs(p) < 1e-12)
                return q >= 0.0;
            const double r = q / p;
            if (p < 0.0) {
                if (r > t1)
                    return false;
                if (r > t0)
                    t0 = r;
            } else {
                if (r < t0)
                    return false;
                if (r < t1)
                    t1 = r;
            }
            return true;
        };
        if (!clip_edge(-dx, x0 - min_x) || !clip_edge(dx, max_x - x0) ||
            !clip_edge(-dy, y0 - min_y) || !clip_edge(dy, max_y - y0) || !(t1 > t0)) {
            phase = std::fmod(phase + seg, period);
            if (phase < 0.0 || !std::isfinite(phase))
                phase = 0.0;
            continue;
        }
        if (t0 > 0.0) {
            phase = std::fmod(phase + seg * t0, period);
            if (phase < 0.0 || !std::isfinite(phase))
                phase = 0.0;
        }
        const double cx0 = x0 + dx * t0, cy0 = y0 + dy * t0;
        const double cdx = dx * (t1 - t0), cdy = dy * (t1 - t0);
        const double cseg = seg * (t1 - t0);
        double pos = 0.0;
        int guard = 0;
        while (pos < cseg - 1e-6 && guard++ < 4096) {
            if (phase >= period - 1e-6 || phase < 0.0)
                phase = 0.0;
            const bool drawing = phase < dash;
            const double rem = drawing ? (dash - phase) : (period - phase);
            const double step = std::min(cseg - pos, std::max(rem, 1e-3));
            if (drawing && step > 0.1) {
                const double u0 = pos / cseg;
                const double u1 = std::min(1.0, (pos + step) / cseg);
                dl->AddLine(ImVec2(float(cx0 + cdx * u0), float(cy0 + cdy * u0)),
                            ImVec2(float(cx0 + cdx * u1), float(cy0 + cdy * u1)), col, thickness);
            }
            pos += step;
            phase += step;
            if (phase >= period - 1e-6)
                phase -= period;
        }
        if (t1 < 1.0) {
            phase = std::fmod(phase + seg * (1.0 - t1), period);
            if (phase < 0.0 || !std::isfinite(phase))
                phase = 0.0;
        }
    }
}

struct SculptBarResult {
    bool apply_clicked = false;
    bool cancel_clicked = false;
};

SculptBarResult kara_draw_sculpt_bar(ImDrawList* dl, const KaraCurveLayout& L,
                                     CurveSculptUiState& sc, bool can_apply) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    SculptBarResult res;
    if (!L.show_sculpt || L.sculpt_h <= 1.0f)
        return res;
    const float s = L.s;
    const float y = L.sculpt_y;
    const float h = L.sculpt_h;
    const ImVec4 acc = t::accent_default;
    const ImVec2 bar0 = L.pt(L.left_x, y), bar1 = L.pt(L.track_end, y + h);
    dl->AddRectFilled(bar0, bar1, t::U32(t::bg_field_soft));
    dl->AddLine(L.pt(L.left_x, y + h), L.pt(L.track_end, y + h), t::U32(t::border_default), s);

    auto draw_compact_drop = [&](const char* id, const char* pop_id, float x, float w,
                                 const char* const* items, int count, int& current,
                                 const char* tip) {
        const ImVec2 p0 = L.pt(x, y + 4.f), p1 = L.pt(x + w, y + h - 4.f);
        ImGui::SetCursorScreenPos(p0);
        const bool clk = ImGui::InvisibleButton(id, ImVec2(w * s, (h - 8.f) * s));
        const bool hov = ImGui::IsItemHovered();
        const bool open = ImGui::IsPopupOpen(pop_id);
        dl->AddRectFilled(p0, p1, t::U32(open || hov ? t::button_default : t::bg_field), 4.f * s);
        dl->AddRect(p0, p1, t::U32(open || hov ? t::text_muted : t::border_default), 4.f * s, 0, s);
        const char* lbl = items[std::clamp(current, 0, count - 1)];
        const std::string fit = k::FitText(lbl, std::max(20.f, w - 22.f), k::Role::Small, "\xE2\x80\xA6");
        k::PaintText(dl, k::Role::Small, fit.c_str(), L.pt(x + 8.f, y + (h - 12.f) * 0.5f), 12.f,
                     t::U32(open || hov ? t::text_primary : t::text_hover));
        const float chx = p1.x - 9.f * s, chy = (p0.y + p1.y) * 0.5f;
        const ImVec2 ch[3]{ImVec2(chx - 2.6f * s, chy - 1.2f * s), ImVec2(chx, chy + 1.6f * s),
                           ImVec2(chx + 2.6f * s, chy - 1.2f * s)};
        dl->AddPolyline(ch, 3, t::U32(hov || open ? t::text_primary : t::text_muted),
                        ImDrawFlags_None, 1.2f * s);
        if (hov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (!open && tip)
                k::ShowTooltip(tip);
        }
        if (clk)
            ImGui::OpenPopup(pop_id);
        if (k::BeginPopupMenu(pop_id)) {
            for (int i = 0; i < count; ++i)
                if (ImGui::MenuItem(items[i], nullptr, current == i))
                    current = i;
            k::EndPopupMenu();
        }
    };

    // Plain-English Kara labels (keeping curve_sculpt header labels intact for tests/protocol).
    static constexpr const char* kUiFalloffLabels[5]{"Soft edge", "Linear", "Ease in", "Ease out",
                                                     "Bell"};
    static constexpr const char* kUiFilterLabels[6]{"Smooth", "Add jitter", "Simplify",
                                                    "Round",  "Fade to rest", "Hold playhead"};

    // 1. Edge falloff dropdown aligned flush with L.left_x (104 px)
    int falloff_i = int(sc.win.falloff);
    draw_compact_drop("##kara-sculpt-falloff", "##kara-sculpt-falloff-pop", L.left_x, 104.f,
                      kUiFalloffLabels, int(curve_sculpt::FalloffKind::Count),
                      falloff_i, "How softly the edit blends in and out at the range edges.");
    sc.win.falloff = curve_sculpt::FalloffKind(
        std::clamp(falloff_i, 0, int(curve_sculpt::FalloffKind::Count) - 1));

    // 2. Filter dropdown (120 px)
    int filter_i = int(sc.filter);
    draw_compact_drop("##kara-sculpt-filter", "##kara-sculpt-filter-pop", L.left_x + 112.f, 120.f,
                      kUiFilterLabels, int(curve_sculpt::FilterKind::Count), filter_i,
                      "Choose how to shape keys inside the highlighted range.");
    sc.filter = curve_sculpt::FilterKind(
        std::clamp(filter_i, 0, int(curve_sculpt::FilterKind::Count) - 1));

    // 3. Strength / Tolerance interactive fill slider (156 px, Kara Cobalt Blue fill)
    {
        const float sx = L.left_x + 240.f, sw = 156.f;
        const ImVec2 p0 = L.pt(sx, y + 4.f), p1 = L.pt(sx + sw, y + h - 4.f);
        ImGui::SetCursorScreenPos(p0);
        ImGui::InvisibleButton("##kara-sculpt-strength", ImVec2(sw * s, (h - 8.f) * s));
        const bool hov = ImGui::IsItemHovered();
        const bool is_rdp = sc.filter == curve_sculpt::FilterKind::GeodesicRdp;
        if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            sc.slider_dragging = true;
        if (sc.slider_dragging) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float u = std::clamp((ImGui::GetIO().MousePos.x - p0.x) / std::max(1.f, p1.x - p0.x),
                                           0.f, 1.f);
                if (is_rdp)
                    sc.rdp_tol_deg = std::round((0.1f + u * 29.9f) * 10.f) / 10.f;
                else
                    sc.strength = std::round(u * 100.f) / 100.f;
            } else {
                sc.slider_dragging = false;
            }
        }
        const float frac = is_rdp ? std::clamp((sc.rdp_tol_deg - 0.1f) / 29.9f, 0.f, 1.f)
                                  : std::clamp(sc.strength, 0.f, 1.f);
        dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 4.f * s);
        if (frac > 0.005f)
            dl->AddRectFilled(p0, ImVec2(p0.x + (p1.x - p0.x) * frac, p1.y),
                              t::U32(t::Mix(t::bg_field, acc, sc.slider_dragging || hov ? 0.56f : 0.40f)),
                              4.f * s);
        dl->AddRect(p0, p1, t::U32(sc.slider_dragging || hov ? t::text_muted : t::border_default),
                    4.f * s, 0, s);
        char slbl[48];
        if (is_rdp)
            std::snprintf(slbl, sizeof(slbl), "Tolerance  %.1f\xC2\xB0", double(sc.rdp_tol_deg));
        else
            std::snprintf(slbl, sizeof(slbl), "Strength  %.0f%%", double(sc.strength * 100.f));
        const float tw = k::TextWidth(slbl, k::Role::Small);
        k::PaintText(dl, k::Role::Small, slbl,
                     L.pt(sx + (sw - tw) * 0.5f, y + (h - 12.f) * 0.5f), 12.f,
                     t::U32(t::text_primary));
        if (hov || sc.slider_dragging) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (!sc.slider_dragging)
                k::ShowTooltip(is_rdp ? "Geodesic RDP simplification tolerance in degrees (0.1 - 30 deg)."
                                      : "Filter blend strength (0 - 100%).");
        }
    }

    // 4. Clean Kara muted range summary + right-aligned Cancel + Primary Apply (above Play cinematic)
    const float apply_w = 66.f, cancel_w = 62.f;
    const float apply_x = L.track_end - apply_w;
    const float cancel_x = apply_x - 8.f - cancel_w;
    const float read_x = L.left_x + 410.f;
    if (cancel_x - read_x >= 120.f) {
        const double feather_s = std::max(0.0, (sc.win.t1 - sc.win.t0 + sc.win.t3 - sc.win.t2) * 0.5);
        char rbuf[64];
        std::snprintf(rbuf, sizeof(rbuf), "%.2fs - %.2fs \xC2\xB7 soft %.2fs",
                      sc.win.t1, sc.win.t2, feather_s);
        const std::string rfit = k::FitText(rbuf, cancel_x - read_x - 10.f, k::Role::Small, "\xE2\x80\xA6");
        k::PaintText(dl, k::Role::Small, rfit.c_str(), L.pt(read_x, y + (h - 12.f) * 0.5f), 12.f,
                     t::U32(t::text_muted));
    }

    // 5. Secondary Cancel button
    {
        const ImVec2 c0 = L.pt(cancel_x, y + 4.f), c1 = L.pt(cancel_x + cancel_w, y + h - 4.f);
        ImGui::SetCursorScreenPos(c0);
        const bool cclk = ImGui::InvisibleButton("##kara-sculpt-cancel", ImVec2(cancel_w * s, (h - 8.f) * s));
        const bool chov = ImGui::IsItemHovered();
        dl->AddRectFilled(c0, c1, t::U32(chov ? t::button_hover : t::bg_field), 4.f * s);
        dl->AddRect(c0, c1, t::U32(chov ? t::text_muted : t::border_default), 4.f * s, 0, s);
        const float cw = k::TextWidth("Cancel", k::Role::Small);
        k::PaintText(dl, k::Role::Small, "Cancel",
                     L.pt(cancel_x + (cancel_w - cw) * 0.5f, y + (h - 12.f) * 0.5f), 12.f,
                     t::U32(chov ? t::text_primary : t::text_hover));
        if (chov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            k::ShowTooltip("Discard live sculpt preview and close Sculpt mode.");
        }
        if (cclk) {
            sc.active = false;
            sc.drag_handle = -1;
            res.cancel_clicked = true;
        }
    }

    // 6. Primary Kara Cobalt Blue Apply button (aligned directly above Play cinematic)
    {
        const ImVec2 a0 = L.pt(apply_x, y + 4.f), a1 = L.pt(apply_x + apply_w, y + h - 4.f);
        ImGui::SetCursorScreenPos(a0);
        const bool aclk = ImGui::InvisibleButton("##kara-sculpt-apply", ImVec2(apply_w * s, (h - 8.f) * s));
        const bool ahov = ImGui::IsItemHovered();
        const bool aheld = ImGui::IsItemActive();
        dl->AddRectFilled(a0, a1,
                          t::U32(!can_apply ? t::bg_field
                                 : aheld    ? t::accent_pressed
                                 : ahov     ? t::accent_hover
                                            : t::accent_default),
                          4.f * s);
        if (!can_apply)
            dl->AddRect(a0, a1, t::U32(t::border_default), 4.f * s, 0, s);
        const float aw = k::TextWidth("Apply", k::Role::Small);
        k::PaintText(dl, k::Role::Small, "Apply",
                     L.pt(apply_x + (apply_w - aw) * 0.5f, y + (h - 12.f) * 0.5f), 12.f,
                     t::U32(!can_apply ? t::text_dim : t::text_on_accent));
        if (ahov && can_apply) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            k::ShowTooltip("Commit this feathered sculpt as one atomic Undo step.");
        }
        if (aclk && can_apply)
            res.apply_clicked = true;
    }
    return res;
}

template <class TimeX>
bool kara_draw_feather_overlay(ImDrawList* dl, const KaraCurveLayout& L, CurveSculptUiState& sc,
                               ImVec2 box0, ImVec2 box1, double view_t0, double view_span,
                               double range_start, double range_end, TimeX&& time_x) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    if (!sc.active)
        return false;
    const float s = L.s;
    const auto& io = ImGui::GetIO();
    const ImVec4 acc = t::accent_default;
    const float x_t0 = time_x(sc.win.t0);
    const float x_t1 = time_x(sc.win.t1);
    const float x_t2 = time_x(sc.win.t2);
    const float x_t3 = time_x(sc.win.t3);

    // 1. Canvas feather shading + falloff profile silhouette (Kara Cobalt Blue).
    dl->PushClipRect(box0, box1, true);
    const int steps = 48;
    const double span_w = std::max(1e-6, sc.win.t3 - sc.win.t0);
    std::vector<ImVec2> top_curve;
    top_curve.reserve(std::size_t(steps + 1));
    const float y_bot = box1.y;
    const float y_top = box0.y + 14.f * s;
    for (int i = 0; i <= steps; ++i) {
        const double ts = sc.win.t0 + span_w * (double(i) / double(steps));
        const float fw = std::clamp(curve_sculpt::feather_weight(ts, sc.win), 0.f, 1.f);
        top_curve.emplace_back(time_x(ts), y_bot - fw * (y_bot - y_top));
    }
    const ImU32 core_fill = t::U32(ImVec4(acc.x, acc.y, acc.z, 0.13f));
    const ImU32 skirt_fill = t::U32(ImVec4(acc.x, acc.y, acc.z, 0.07f));
    for (std::size_t i = 0; i + 1 < top_curve.size(); ++i) {
        const double ts_mid = sc.win.t0 + span_w * ((double(i) + 0.5) / double(steps));
        const bool in_core = ts_mid >= sc.win.t1 && ts_mid <= sc.win.t2;
        const ImVec2 quad[4]{top_curve[i], top_curve[i + 1],
                             ImVec2(top_curve[i + 1].x, y_bot), ImVec2(top_curve[i].x, y_bot)};
        dl->AddConvexPolyFilled(quad, 4, in_core ? core_fill : skirt_fill);
    }
    dl->AddPolyline(top_curve.data(), int(top_curve.size()),
                    t::U32(ImVec4(acc.x, acc.y, acc.z, 0.62f)), ImDrawFlags_None, 1.35f * s);
    const float xs[4]{x_t0, x_t1, x_t2, x_t3};
    for (int hi = 0; hi < 4; ++hi) {
        const bool inner = (hi == 1 || hi == 2);
        dl->AddLine(ImVec2(xs[hi], box0.y), ImVec2(xs[hi], box1.y),
                    t::U32(ImVec4(acc.x, acc.y, acc.z, inner ? 0.52f : 0.28f)), s);
    }

    // 2. Draggable [t0, t1, t2, t3] tab handles + center body rail along the top edge
    // Submitted BEFORE the plot InvisibleButton so ImGui routes hover/clicks deterministically.
    const float time_left_px = L.pt(L.time_left, 0.f).x;
    const float time_right_px = L.pt(L.time_right, 0.f).x;
    auto px_to_time_raw = [&](float px) {
        const double u = double(px - time_left_px) / std::max(1.f, time_right_px - time_left_px);
        return view_t0 + u * view_span;
    };
    auto px_to_time = [&](float px) { return std::clamp(px_to_time_raw(px), range_start, range_end); };
    const float hy0 = box0.y + 1.f * s;
    const float hy1 = box0.y + 11.f * s;
    static constexpr const char* kHandleNames[4]{"Left blend", "Range start", "Range end", "Right blend"};
    static constexpr const char* kHandleTips[4]{
        "Outer left edge where the blend fades to 0%", "Inner left edge at full strength",
        "Inner right edge at full strength", "Outer right edge where the blend fades to 0%"};
    bool any_hov = false;
    for (int hi = 0; hi < 4; ++hi) {
        const float hx = xs[hi];
        const bool inner = (hi == 1 || hi == 2);
        const bool visible_h = hx >= box0.x - 4.f * s && hx <= box1.x + 4.f * s;
        bool hov = false;
        const bool drag = sc.drag_handle == hi;
        if (visible_h) {
            const float hw = 6.f * s;
            const float bx0 = std::max(box0.x, hx - hw);
            const float bx1 = std::min(box1.x, hx + hw);
            if (bx1 > bx0 + 1.f) {
                ImGui::SetCursorScreenPos(ImVec2(bx0, hy0));
                char hid[32];
                std::snprintf(hid, sizeof(hid), "##kara-feather-h%d", hi);
                ImGui::InvisibleButton(hid, ImVec2(bx1 - bx0, hy1 - hy0 + 2.f * s));
                hov = ImGui::IsItemHovered();
                if (hov)
                    any_hov = true;
                if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    sc.drag_handle = hi;
                    sc.body_drag_orig = sc.win;
                }
            }
        }
        const ImU32 fill =
            inner ? t::U32(drag || hov ? t::text_primary : acc)
                  : t::U32(drag || hov ? t::Mix(t::bg_field, acc, 0.55f) : t::bg_field);
        const ImU32 rim = t::U32(drag || hov ? t::text_primary : acc);
        dl->AddRectFilled(ImVec2(hx - 3.f * s, hy0), ImVec2(hx + 3.f * s, hy1), fill, 1.5f * s);
        dl->AddRect(ImVec2(hx - 3.f * s, hy0), ImVec2(hx + 3.f * s, hy1), rim, 1.5f * s, 0,
                    1.1f * s);
        if (hov || drag) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            char tip[112];
            const double val = hi == 0 ? sc.win.t0 : hi == 1 ? sc.win.t1 : hi == 2 ? sc.win.t2 : sc.win.t3;
            std::snprintf(tip, sizeof(tip), "%s (%.2f s) - %s", kHandleNames[hi], val,
                          kHandleTips[hi]);
            k::ShowTooltip(tip);
        }
    }

    // Center draggable body bar spanning [t1..t2] to slide the whole feathered window.
    {
        const float bar_x0 = std::max(box0.x, x_t1 + 6.f * s);
        const float bar_x1 = std::min(box1.x, x_t2 - 6.f * s);
        const bool drag_body = sc.drag_handle == 4;
        bool body_hov = false;
        if (bar_x1 - bar_x0 >= 8.f * s) {
            ImGui::SetCursorScreenPos(ImVec2(bar_x0, hy0));
            ImGui::InvisibleButton("##kara-feather-body", ImVec2(bar_x1 - bar_x0, hy1 - hy0 + 2.f * s));
            body_hov = ImGui::IsItemHovered();
            if (body_hov)
                any_hov = true;
            if (body_hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                sc.drag_handle = 4;
                sc.body_drag_mouse_t = px_to_time_raw(io.MousePos.x);
                sc.body_drag_orig = sc.win;
            }
            const float rail_y0 = box0.y + 3.5f * s;
            const float rail_y1 = box0.y + 8.f * s;
            const ImVec4 rail_col = (drag_body || body_hov)
                                        ? ImVec4(acc.x, acc.y, acc.z, 0.78f)
                                        : ImVec4(acc.x, acc.y, acc.z, 0.36f);
            dl->AddRectFilled(ImVec2(bar_x0, rail_y0), ImVec2(bar_x1, rail_y1), t::U32(rail_col),
                              2.f * s);
            if (bar_x1 - bar_x0 >= 28.f * s) {
                const float mid_x = (bar_x0 + bar_x1) * 0.5f;
                const float mid_y = (rail_y0 + rail_y1) * 0.5f;
                const ImU32 dot_c = t::U32(drag_body || body_hov ? t::text_primary : t::text_hover);
                for (int di = -1; di <= 1; ++di)
                    dl->AddCircleFilled(ImVec2(mid_x + float(di) * 4.f * s, mid_y), 1.1f * s, dot_c, 8);
            }
            if (body_hov || drag_body) {
                ImGui::SetMouseCursor(drag_body ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_Hand);
                char btip[112];
                std::snprintf(btip, sizeof(btip),
                              "Sculpt range %.2f s - %.2f s\nDrag left or right to slide the entire window.",
                              sc.win.t1, sc.win.t2);
                k::ShowTooltip(btip);
            }
        }
    }
    dl->PopClipRect();

    if (sc.drag_handle >= 0) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            sc.win = sc.body_drag_orig;
            sc.drag_handle = -1;
        } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (sc.drag_handle == 4) {
                const double raw_dt = px_to_time_raw(io.MousePos.x) - sc.body_drag_mouse_t;
                const double min_dt = range_start - sc.body_drag_orig.t0;
                const double max_dt = range_end - sc.body_drag_orig.t3;
                const double dt = std::clamp(raw_dt, min_dt, max_dt);
                sc.win.t0 = sc.body_drag_orig.t0 + dt;
                sc.win.t1 = sc.body_drag_orig.t1 + dt;
                sc.win.t2 = sc.body_drag_orig.t2 + dt;
                sc.win.t3 = sc.body_drag_orig.t3 + dt;
            } else {
                const double nt = px_to_time(io.MousePos.x);
                if (sc.drag_handle == 0)
                    sc.win.t0 = std::min(nt, sc.win.t1);
                else if (sc.drag_handle == 1)
                    sc.win.t1 = std::clamp(nt, sc.win.t0, sc.win.t2);
                else if (sc.drag_handle == 2)
                    sc.win.t2 = std::clamp(nt, sc.win.t1, sc.win.t3);
                else if (sc.drag_handle == 3)
                    sc.win.t3 = std::max(nt, sc.win.t2);
            }
        } else {
            sc.drag_handle = -1;
        }
    }
    return sc.drag_handle >= 0 || any_hov;
}

void send_curve_sculpt_action(RailDesignState& d, std::uint32_t target, std::uint32_t uid,
                              std::uint32_t layer_id, std::uint32_t channel_idx,
                              std::uint32_t bone_or_detail, const CurveSculptUiState& sc) {
    const std::uint32_t filt = std::uint32_t(sc.filter);
    const std::uint32_t fall = std::uint32_t(sc.win.falloff);
    const std::uint32_t str_enc =
        sc.filter == curve_sculpt::FilterKind::GeodesicRdp
            ? std::uint32_t(std::clamp(std::lround(double(sc.rdp_tol_deg) * 100.0), 10l, 3000l))
            : std::uint32_t(std::clamp(std::lround(double(sc.strength) * 1000.0), 0l, 1000l));
    const std::uint32_t packed = (target & 0xFu) | ((filt & 0xFu) << 4) | ((fall & 0xFu) << 8) |
                                 ((channel_idx & 0xFFu) << 12) | ((str_enc & 0xFFFu) << 20);
    CameraPose p{double(packed), double(layer_id), double(bone_or_detail), sc.win.t0, sc.win.t1,
                 sc.win.t2, sc.win.t3};
    d.send(EditorAction::SceneCurveSculpt, target == kCurveSculptTargetCamera ? 0.0 : double(uid), &p);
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

void kara_format_val(char* out, std::size_t cap, double v, bool ratio, bool face, double int_eps) {
    if (std::abs(v) < 1e-6)
        v = 0.0;
    if (face)
        std::snprintf(out, cap, "%.0f", v);
    else if (ratio)
        std::snprintf(out, cap, "%.2f", v);
    else if (std::abs(v) >= 100.0 || std::abs(v - std::round(v)) < int_eps)
        std::snprintf(out, cap, "%.0f", v);
    else
        std::snprintf(out, cap, "%.1f", v);
}

void kara_draw_playhead(ImDrawList* dl, const KaraCurveLayout& L, float playhead_x,
                        float plot_min_x, float plot_max_x) {
    if (playhead_x < plot_min_x - 1.f || playhead_x > plot_max_x + 1.f)
        return;
    dl->PushClipRect(L.pt(L.track_x, L.ruler_y), L.pt(L.track_end, L.graph_bot), true);
    const float cx = std::round(playhead_x) + 0.5f;
    const ImU32 ph = rail_theme::U32(rail_theme::playhead);
    if (L.show_sculpt && L.sculpt_h > 1.f) {
        dl->AddLine(ImVec2(cx, L.pt(0.f, L.ruler_y).y), ImVec2(cx, L.pt(0.f, L.sculpt_y).y),
                    ph, 2.f * L.s);
        dl->AddLine(ImVec2(cx, L.pt(0.f, L.graph_y).y), ImVec2(cx, L.pt(0.f, L.graph_bot).y),
                    ph, 2.f * L.s);
    } else {
        dl->AddLine(ImVec2(cx, L.pt(0.f, L.ruler_y).y), ImVec2(cx, L.pt(0.f, L.graph_bot).y),
                    ph, 2.f * L.s);
    }
    curve_playhead_cap(dl, cx, L.pt(0.f, L.ruler_y).y, L.s, ph);
    dl->PopClipRect();
}

template <class ValueY>
void kara_draw_curve_grid(ImDrawList* dl, const KaraCurveLayout& L, ImVec2 plot_min, ImVec2 plot_max,
                          ImVec2 a, ImVec2 b, bool normalize, double low, double high, bool ratio,
                          bool face, ValueY&& value_y) {
    namespace k = rail_kit;
    const float s = L.s;
    const ImU32 grid_col = rail_theme::U32(28, 28, 31, 255);
    const ImU32 zero_col = rail_theme::U32(48, 48, 53, 255);
    const ImU32 lbl_col = rail_theme::U32(111, 111, 120, 255);
    auto paint_lbl = [&](const char* lbl, float y_px) {
        const float lw = k::TextWidth(lbl, k::Role::Small);
        k::PaintText(dl, k::Role::Small, lbl,
                     ImVec2(L.pt(L.track_x - 8.f - lw, 0.f).x, y_px - 6.f * s), 11.f, lbl_col);
    };
    if (normalize) {
        for (int i = 0; i < 3; ++i) {
            const float y_px = a.y + (b.y - a.y) * i * 0.5f;
            dl->AddLine(ImVec2(plot_min.x, y_px), ImVec2(plot_max.x, y_px), grid_col, s);
            char lbl[16];
            std::snprintf(lbl, sizeof(lbl), "%d%%", 100 - i * 50);
            paint_lbl(lbl, y_px);
        }
        return;
    }
    double yticks[12];
    const int nticks = kara_curve_nice_ticks(low, high, yticks, 12);
    for (int i = 0; i < nticks; ++i) {
        const float y_px = value_y(yticks[i]);
        if (y_px < L.pt(0.f, L.graph_y + 4.f).y || y_px > L.pt(0.f, L.graph_bot - 4.f).y)
            continue;
        dl->AddLine(ImVec2(plot_min.x, y_px), ImVec2(plot_max.x, y_px),
                    std::abs(yticks[i]) < 1e-6 ? zero_col : grid_col, s);
        char lbl[24];
        kara_format_val(lbl, sizeof(lbl), yticks[i], ratio, face, 1e-3);
        paint_lbl(lbl, y_px);
    }
}

template <class PanMouse>
void kara_curve_zoom_pan(bool can_interact, bool hovered, float time_left, float time_right,
                         double full_start, double full_end, double min_span, double& view_start,
                         double& view_end, bool& panning, PanMouse& pan_mouse, double& pan_start,
                         double& pan_end, bool* full_flag = nullptr) {
    const auto& io = ImGui::GetIO();
    const double full_span = std::max(1e-6, full_end - full_start);
    const double view_span = std::max(1e-6, view_end - view_start);
    if (hovered && can_interact) {
        if (io.MouseWheel != 0) {
            const double frac = std::clamp(
                double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)), 0.0, 1.0);
            const double anchor = view_start + view_span * frac;
            const double next = std::clamp(view_span * std::pow(.8, double(io.MouseWheel)),
                                           std::min(min_span, full_span), full_span);
            if (full_flag)
                *full_flag = next >= full_span - 1e-9;
            view_start = std::clamp(anchor - next * frac, full_start,
                                    std::max(full_start, full_end - next));
            view_end = view_start + next;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            panning = true;
            pan_mouse = PanMouse(io.MousePos.x);
            pan_start = view_start;
            pan_end = view_start + view_span;
        }
    }
    if (panning && ImGui::IsMouseDown(ImGuiMouseButton_Right) && (!full_flag || !*full_flag)) {
        const double width = pan_end - pan_start;
        const double delta = (double(pan_mouse) - io.MousePos.x) * width /
                             std::max(1.f, time_right - time_left);
        view_start = std::clamp(pan_start + delta, full_start, std::max(full_start, full_end - width));
        view_end = view_start + width;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right))
        panning = false;
}

struct CurveEaseSegment {
    int from = -1;
    ImVec2 p0{}, p1{};
    float dy = 0;
    bool flat = false;
};
CurveEaseSegment make_ease_segment(int from, ImVec2 p0, ImVec2 p1, float a_y, float b_y, float s) {
    CurveEaseSegment seg{from, p0, p1, 0, false};
    const float flat_span = std::clamp((b_y - a_y) * .35f, 48.f * s, 180.f * s);
    seg.flat = std::abs(p1.y - p0.y) < 24.f * s;
    seg.dy = seg.flat ? ((p0.y - a_y < flat_span + 16.f * s) ? flat_span : -flat_span)
                      : (p1.y - p0.y);
    return seg;
}
ImVec2 ease_handle_screen(const CurveEaseSegment& seg, int handle, double hx, double hy) {
    const float px = seg.p0.x + float(hx) * (seg.p1.x - seg.p0.x);
    const float py = !seg.flat || handle == 0 ? seg.p0.y + float(hy) * seg.dy
                                              : seg.p1.y + (1.f - float(hy)) * seg.dy;
    return ImVec2(px, py);
}
void drag_ease_handle_2d(const CurveEaseSegment& seg, int handle, ImVec2 mouse, float s,
                         double y_min, double y_max, double& out_hx, double& out_hy) {
    const float span_x = std::max(1.f, seg.p1.x - seg.p0.x);
    double hx = std::clamp(double((mouse.x - seg.p0.x) / span_x), 0.0, 1.0);
    const double raw_hy = !seg.flat || handle == 0 ? (mouse.y - seg.p0.y) / seg.dy
                                                   : 1.0 - (mouse.y - seg.p1.y) / seg.dy;
    double hy = std::clamp(raw_hy, y_min, y_max);
    const double third = handle == 0 ? 1.0 / 3 : 2.0 / 3;
    const double snaps[2][2]{{third, third}, {third, handle == 0 ? 0.0 : 1.0}};
    for (const auto& sn : snaps) {
        const ImVec2 at = ease_handle_screen(seg, handle, sn[0], sn[1]);
        if (std::hypot(mouse.x - at.x, mouse.y - at.y) < 6.f * s) {
            hx = sn[0];
            hy = sn[1];
        }
    }
    out_hx = hx;
    out_hy = hy;
}

struct ShownEaseHandle {
    int slot = 0, handle = 0;
    CurveEaseSegment seg;
};
struct EaseHandleEval {
    int hit = -1;
    int drag_shown = -1;
};
template <class GetHandles>
EaseHandleEval kara_draw_ease_handles(ImDrawList* dl, const ShownEaseHandle* shown, int count,
                                      ImVec2 plot_min, ImVec2 plot_max, float s, bool hovered,
                                      bool can_hit, bool drag_active, int drag_slot,
                                      ImVec2* out_slot_points, GetHandles&& get_handles) {
    EaseHandleEval res{};
    if (count <= 0)
        return res;
    const auto& io = ImGui::GetIO();
    float best = 12.f * s;
    ImVec2 pts[3]{}, anchors[3]{};
    const ImVec2 lo(plot_min.x + 6 * s, plot_min.y + 6 * s);
    const ImVec2 hi(plot_max.x - 6 * s, plot_max.y - 6 * s);
    for (int i = 0; i < count; ++i) {
        const auto& sh = shown[i];
        double h[4]{};
        get_handles(sh.seg.from, h);
        anchors[i] = sh.handle == 0 ? sh.seg.p0 : sh.seg.p1;
        pts[i] = clamp_handle_to_rect(
            anchors[i], ease_handle_screen(sh.seg, sh.handle, h[sh.handle * 2], h[sh.handle * 2 + 1]),
            lo, hi);
        out_slot_points[sh.slot] = pts[i];
        if (drag_active && drag_slot == sh.slot)
            res.drag_shown = i;
        if (hovered && can_hit && !drag_active) {
            const float dist = std::hypot(io.MousePos.x - pts[i].x, io.MousePos.y - pts[i].y);
            if (dist < best) {
                best = dist;
                res.hit = i;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        const bool grabbed = res.drag_shown == i, hot = grabbed || res.hit == i;
        dl->AddLine(anchors[i], pts[i],
                    hot ? rail_theme::U32(212, 212, 216, 255) : rail_theme::U32(139, 139, 147, 255), s);
        handle_dot(dl, pts[i], s, hot, grabbed);
    }
    return res;
}

struct CurvePlayGate {
    std::shared_ptr<const anim::Timeline> stage_tl;
    bool can_stage_play = false, can_replay_play = false, can_stop_replay = false, is_playing = false;
};
CurvePlayGate compute_curve_play_gate(const EditorSnapshot& state, bool matching, bool locked,
                                      bool cinematic_preparing) {
    CurvePlayGate g;
    g.stage_tl = editor_scene_anim_snapshot();
    const bool stage_playing = state.stage && scene_sandbox_runtime::anim_clock().playing;
    g.can_stage_play = state.stage && g.stage_tl != nullptr && state.ready && !state.busy &&
                       !locked && !state.playing && !state.attach_preview;
    g.can_replay_play = !state.stage && state.ready && !state.busy && !locked &&
                        state.camera_count >= 2 && matching && !state.playing &&
                        state.paused && !state.attach_preview && !cinematic_preparing;
    g.can_stop_replay = !state.stage && state.playing && !locked;
    g.is_playing = state.stage ? stage_playing : g.can_stop_replay;
    return g;
}

int poll_curve_f9_ease(bool live) {
    const auto& io = ImGui::GetIO();
    if (!live || !ImGui::IsKeyPressed(ImGuiKey_F9, false) || io.KeyAlt)
        return -1;
    if (!io.KeyCtrl && !io.KeyShift)
        return 1;
    if (!io.KeyCtrl && io.KeyShift)
        return 0;
    if (io.KeyCtrl && io.KeyShift)
        return 2;
    if (io.KeyCtrl && !io.KeyShift)
        return 3;
    return -1;
}

template <class OnPick>
void kara_draw_cam_group_list(ImDrawList* dl, const KaraCurveLayout& L, int current_group,
                              ImVec4* group_rects, OnPick&& on_pick) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    const float s = L.s;
    for (int gi = 0; gi < 4; ++gi) {
        const float gy = L.graph_y + 10.f + gi * 26.f;
        const ImVec2 g0 = L.pt(L.left_x, gy), g1 = L.pt(L.left_x + 62.f, gy + 24.f);
        ImGui::SetCursorScreenPos(g0);
        const bool clk = ImGui::InvisibleButton(groups[gi], ImVec2(62.f * s, 24.f * s));
        const bool hov = ImGui::IsItemHovered();
        group_rects[gi] = ImVec4(g0.x, g0.y, g1.x, g1.y);
        const bool active = (current_group == gi);
        k::PaintText(dl, active ? k::Role::BodyMedium : k::Role::Body, groups[gi],
                     L.pt(L.left_x, gy + 4.f), 14.f,
                     t::U32(active ? t::text_primary : hov ? t::text_hover : t::text_muted));
        if (clk && current_group != gi)
            on_pick(gi);
    }
}

bool kara_box_btn(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float s, float w_design, const char* id,
                  const char* label, bool enabled, bool active, bool border_active, bool muted_idle,
                  const char* tip) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    ImGui::SetCursorScreenPos(p0);
    const bool clk = ImGui::InvisibleButton(id, ImVec2(w_design * s, (p1.y - p0.y)));
    const bool hov = ImGui::IsItemHovered();
    dl->AddRectFilled(p0, p1,
                      t::U32(active ? t::button_default
                             : hov && enabled ? t::bg_field_soft : t::bg_field),
                      4.f * s);
    dl->AddRect(p0, p1, t::U32(border_active && active ? t::text_muted : t::border_default),
                4.f * s, 0, s);
    const float tw = k::TextWidth(label, k::Role::BodyMedium);
    k::PaintText(dl, k::Role::BodyMedium, label,
                 ImVec2(p0.x + (w_design - tw) * 0.5f * s, p0.y + 9.5f * s), 15.f,
                 t::U32(!enabled ? t::text_dim
                        : active || hov ? t::text_primary
                        : muted_idle ? t::text_muted : t::text_hover));
    if (hov && tip)
        k::ShowTooltip(tip);
    return clk && enabled;
}

void draw_kara_video_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw) {
    rail_icons::DrawMiniCam(dl, center, 1.f, col, size, sw);
}
void draw_kara_camera_outline(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw) {
    rail_icons::DrawGlyphOps(dl, center, size / 18.f, col,
                             "p -7 -3.2 -4 -3.2 -2.7 -5.2 2.7 -5.2 4 -3.2 7 -3.2 7 5.2 -7 5.2 ; C 0 0.9 2.55",
                             sw / (size / 18.f));
}
void draw_kara_expand_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw, bool shrink) {
    rail_icons::DrawGlyphOps(
        dl, center, size / 18.f, col,
        shrink ? "P 1 -5 1 -1 5 -1 ; P -1 5 -1 1 -5 1 ; L 5.5 -5.5 1 -1 L -5.5 5.5 -1 1"
               : "P 1.5 -5.5 5.5 -5.5 5.5 -1.5 ; P -1.5 5.5 -5.5 5.5 -5.5 1.5 ; L 5.5 -5.5 1 -1 L -5.5 5.5 -1 1",
        sw / (size / 18.f));
}
void draw_kara_trash_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw) {
    rail_icons::DrawGlyphOps(dl, center, size / 18.f, col,
                             "L -5.5 -3.8 5.5 -3.8 P -2.2 -3.8 -2.2 -5.6 2.2 -5.6 2.2 -3.8 ; "
                             "P -4.2 -3.8 -3.5 5.4 3.5 5.4 4.2 -3.8 ; L -1.5 -1.4 -1.3 3.2 L 1.5 -1.4 1.3 3.2",
                             sw / (size / 18.f));
}
void draw_kara_undo_icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, float sw, bool redo) {
    rail_icons::DrawGlyphOps(
        dl, center, size / 18.f, col,
        redo ? "P 1.4 -4.4 4.4 -1.6 1.4 1.2 ; P 4.2 -1.6 -2.2 -1.6 -4.5 0.2 -4.5 3 -1.8 4.4 ;"
             : "P -1.4 -4.4 -4.4 -1.6 -1.4 1.2 ; P -4.2 -1.6 2.2 -1.6 4.5 0.2 4.5 3 1.8 4.4 ;",
        sw / (size / 18.f));
}
void draw_kara_transport_icon(ImDrawList* dl, ImVec2 c, float s, ImU32 col, int kind) {
    static constexpr int kMap[7]{0, 1, 2, 4, 5, 6, 3};
    if (kind >= 0 && kind < 7)
        rail_icons::DrawTransportGlyph(dl, c, s, kMap[kind], col, false, true);
}

void kara_draw_side_resizer(ImDrawList* dl, const KaraCurveLayout& L, RailDesignState& d) {
    if (!L.show_side)
        return;
    const ImVec2 s_min = L.pt(L.right_x - 16.f, L.ruler_y);
    const ImVec2 s_max = L.pt(L.right_x, L.graph_bot);
    d.bar_part_rects[kPartSide] = ImVec4(s_min.x, s_min.y, s_max.x, s_max.y);
    rail_kit::DrawSideResizer(dl, s_min, s_max, L.s, "##kara-curve-side-resizer",
                              d.bar_side_dragging, d.bar_side_grab_y, d.bar_side_origin_h,
                              d.bar_lane_h,
                              "Drag to resize curve height (double-click to reset).", 16.f);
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
    const float bx0 = L.track_x, bx1 = L.track_end, bw = std::max(40.f, bx1 - bx0);
    const float by = L.preview_y, bh = L.preview_h, rad = bh * 0.5f * s;
    const ImVec2 b_min = L.pt(bx0, by), b_max = L.pt(bx1, by + bh);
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
            if (bar_part == 0) {
                const float mx_d = (io.MousePos.x - L.o.x) / s;
                const double w = std::max(min_span, view_end - view_start);
                const double center = full_start + std::clamp(double(mx_d - bx0) / bw, 0.0, 1.0) * full_span;
                view_start = std::clamp(center - w * 0.5, full_start, std::max(full_start, full_end - w));
                view_end = view_start + w;
                bar_part = 1;
            }
            d.curve_bar_drag = bar_part;
            d.curve_bar_press_x = io.MousePos.x;
            d.curve_bar_start = view_start;
            d.curve_bar_end = view_end;
        }
        if (d.curve_bar_drag != 0) {
            if (ImGui::IsMouseDown(0)) {
                const double dt = double((io.MousePos.x - d.curve_bar_press_x) / (bw * s)) * full_span;
                if (d.curve_bar_drag == 1) {
                    const double w = std::max(min_span, d.curve_bar_end - d.curve_bar_start);
                    view_start = std::clamp(d.curve_bar_start + dt, full_start, std::max(full_start, full_end - w));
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
    for (double kt : key_times) {
        const float u = float(std::clamp((kt - full_start) / full_span, 0.0, 1.0));
        const float kx = bx0 + 18.f + u * std::max(1.f, bw - 36.f);
        dl->AddLine(L.pt(kx, by + 5.f), L.pt(kx, by + bh - 5.f), rail_theme::U32(180, 180, 188, 220), s);
    }
    const float pu = float(std::clamp((playhead - full_start) / full_span, 0.0, 1.0));
    const float px = bx0 + 18.f + pu * std::max(1.f, bw - 36.f);
    k::DrawOverviewThumb(dl, L.pt(tx0, by + 1.f), L.pt(tx1, by + bh - 1.f), L.pt(px, 0.f).x,
                         b_min.y, b_max.y, 2.f * s, s, bar_hov || d.curve_bar_drag != 0,
                         d.curve_bar_drag, bar_hov, bar_part,
                         bar_hov && d.curve_bar_drag == 0 && zoomable);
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

    dl->AddRectFilled(L.pt(L.left_x, L.ruler_y), L.pt(L.track_end, L.ruler_y + L.ruler_h),
                      rail_theme::U32(23, 23, 23, 255));
    dl->AddLine(L.pt(L.left_x, L.ruler_y + L.ruler_h), L.pt(L.track_end, L.ruler_y + L.ruler_h),
                t::U32(t::border_default), s);
    dl->AddLine(L.pt(L.track_x, L.ruler_y), L.pt(L.track_x, L.graph_bot), t::U32(t::border_default), s);

    dl->PushClipRect(L.pt(L.track_x, L.ruler_y), L.pt(L.track_end, L.ruler_y + L.ruler_h), true);
    if (span_end > span_start) {
        const float xa = x_of(span_start), xb = x_of(span_end);
        const float ca = std::max(L.track_x, xa), cb = std::min(L.track_end, xb);
        if (cb > ca)
            dl->AddRectFilled(L.pt(ca, L.ruler_y), L.pt(cb, L.ruler_y + L.ruler_h - 1.f),
                              rail_theme::U32(47, 92, 183, 107));
        for (float xe : {xa, xb})
            if (xe >= L.track_x - 2.f && xe <= L.track_end + 2.f)
                dl->AddRectFilled(L.pt(xe - 1.f, L.ruler_y), L.pt(xe + 1.f, L.ruler_y + L.ruler_h - 1.f),
                                  rail_theme::U32(212, 212, 216, 255));
    }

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
        const bool is_major = std::abs(tv - std::round(tv / major_sec) * major_sec) < minor_sec * 0.15;
        dl->AddLine(L.pt(tx, L.ruler_y + L.ruler_h - (is_major ? 6.f : 3.f)),
                    L.pt(tx, L.ruler_y + L.ruler_h),
                    is_major ? rail_theme::U32(110, 110, 120, 220) : rail_theme::U32(72, 72, 80, 180), s);
        if (is_major) {
            char lbl[24];
            std::snprintf(lbl, sizeof(lbl), major_sec < 1.0 ? "%.2g s" : "%.0f s",
                          std::abs(tv) < 1e-6 ? 0.0 : tv);
            const float lw = k::TextWidth(lbl, k::Role::Small);
            if (tx + 4.f + lw <= L.track_end - 4.f)
                k::PaintText(dl, k::Role::Small, lbl, L.pt(tx + 4.f, L.ruler_y + 3.5f), 11.f,
                             rail_theme::U32(168, 168, 176, 255));
        }
    }
    dl->PopClipRect();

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
    const ImVec2 cmin = L.pt(L.left_x, L.cams_y), cmax = L.pt(L.track_end, L.cams_y + L.cams_h);
    d.bar_part_rects[kPartCams] = ImVec4(cmin.x, cmin.y, cmax.x, cmax.y);
    dl->AddLine(L.pt(L.left_x, L.cams_y + L.cams_h), cmax, t::U32(t::border_default), s);
    const float mid_y = L.cams_y + L.cams_h * 0.5f;
    if (is_camera_lane) {
        draw_kara_camera_outline(dl, L.pt(L.left_x + 11.f, mid_y), 16.f * s,
                                 t::U32(t::text_muted), 1.25f * s);
    } else {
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
    struct Chip { int idx; float true_x, draw_x, w; bool active; float tw; };
    std::vector<Chip> chips;
    const std::size_t cnt = std::size_t(n);
    chips.reserve(cnt);
    std::vector<float> raw_x(cnt), widths(cnt), weights(cnt), placed(cnt);
    for (int i = 0; i < n; ++i) {
        char num[12];
        std::snprintf(num, sizeof(num), "%d", i + 1);
        const float tw = k::TextWidth(num, k::Role::Small);
        const bool act = (i == active_idx);
        const float base_w = act ? (36.f + up_extra * 0.14f) : (18.f + up_extra * 0.2f);
        const float cw = std::max(base_w, tw + (act ? 22.f : 10.f));
        const float cx = x_of(times[std::size_t(i)]);
        chips.push_back({i, cx, cx, cw, act, tw});
        raw_x[std::size_t(i)] = cx;
        widths[std::size_t(i)] = cw;
        weights[std::size_t(i)] = act ? 4.f : 1.f;
    }
    k::SolvePavaChips(raw_x.data(), widths.data(), weights.data(), placed.data(), std::size_t(n));
    for (int i = 0; i < n; ++i)
        chips[std::size_t(i)].draw_x = placed[std::size_t(i)];

    int hovered_idx = -1;
    dl->PushClipRect(L.pt(L.track_x, L.cams_y), cmax, true);
    for (const auto& ch : chips) {
        if (std::abs(ch.draw_x - ch.true_x) > 3.f && ch.true_x >= L.track_x - 2.f &&
            ch.true_x <= L.track_end + 2.f)
            dl->AddLine(L.pt(ch.true_x, L.cams_y + L.cams_h - 4.f),
                        L.pt(ch.true_x, L.cams_y + L.cams_h), rail_theme::U32(139, 139, 147, 255), s);
        if (ch.draw_x + ch.w * 0.5f < L.track_x - 8.f || ch.draw_x - ch.w * 0.5f > L.track_end + 8.f)
            continue;
        const float chip_h = std::min(L.cams_h - 4.f, (ch.active ? 20.f : 18.f) + up_extra * 0.36f);
        const float chip_y0 = L.cams_y + (L.cams_h - chip_h) * 0.5f;
        const ImVec2 mn = L.pt(ch.draw_x - ch.w * 0.5f, chip_y0);
        const ImVec2 mx = L.pt(ch.draw_x + ch.w * 0.5f, chip_y0 + chip_h);
        const bool chov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                          io.MousePos.x >= mn.x && io.MousePos.x <= mx.x &&
                          io.MousePos.y >= mn.y && io.MousePos.y <= mx.y;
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
            const float start_x = mn.x + (ch.w - (15.f + ch.tw)) * 0.5f * s;
            draw_kara_video_icon(dl, ImVec2(start_x + 6.f * s, (mn.y + mx.y) * 0.5f), 12.f * s, txt, 1.25f * s);
            k::PaintText(dl, k::Role::Small, num,
                         ImVec2(start_x + 15.f * s, mn.y + (chip_h - 13.f) * 0.5f * s), 13.f, txt);
        } else {
            k::PaintText(dl, k::Role::Small, num,
                         ImVec2(mn.x + (ch.w - ch.tw) * 0.5f * s, mn.y + (chip_h - 13.f) * 0.5f * s), 13.f, txt);
        }
    }
    dl->PopClipRect();
    if (hovered_idx >= 0) {
        char ctip[96];
        std::snprintf(ctip, sizeof(ctip), "%s %d \xC2\xB7 %.2f s\nClick to select.",
                      is_camera_lane ? "Camera" : "Key", hovered_idx + 1, times[std::size_t(hovered_idx)]);
        k::ShowTooltip(ctip);
        if (interactive && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            return hovered_idx;
    }
    return -1;
}

struct KaraCurveTopArgs {
    double cur_time = 0.0, tot_time = 0.0;
    const char* line2 = "";
    bool playing = false, can_play = false, can_step = false;
    bool loop_on = false, can_loop = false, is_speed = false, can_fit = true;
    bool can_speed_add = false, can_speed_del = false, can_speed_reset = false;
};
struct KaraCurveTopActions {
    int transport_click = -1;
    bool fit_clicked = false, speed_add = false, speed_del = false, speed_reset = false;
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
    const float s = L.s, y = L.top_y;
    const std::uint64_t mask = d.bar_hidden_mask;
    float tx = L.left_x;
    const bool locked = editor_recording_locks_cameras(editor_recording_status().state);

    source_rect = ImVec4();
    if (rail_part_visible(mask, kPartCurveSource)) {
        static constexpr const char* kSrcLabels[4]{"Camera", "Move", "Bone", "Face"};
        static constexpr float kSrcW[4]{62.f, 50.f, 48.f, 48.f};
        const float pill_w = 3.f + kSrcW[0] + 2.f + kSrcW[1] + 2.f + kSrcW[2] + 2.f + kSrcW[3] + 3.f;
        const ImVec2 p0 = L.pt(tx, y), p1 = L.pt(tx + pill_w, y + 34.f);
        source_rect = d.bar_part_rects[kPartCurveSource] = ImVec4(p0.x, p0.y, p1.x, p1.y);
        dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(p0, p1, t::U32(t::border_chip), 6.f * s, 0, s);
        float sx = tx + 3.f;
        for (int si = 0; si < 4; ++si) {
            const bool avail = (sources_mask & (1u << si)) != 0, active = (curve_source == si);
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
            k::PaintText(dl, k::Role::BodyMedium, kSrcLabels[si],
                         ImVec2(b0.x + (kSrcW[si] - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                         t::U32(!avail ? t::text_dim : active || hov ? t::text_primary : t::text_muted));
            if (si > 0 && avail && curve_source == 0)
                dl->AddCircleFilled(ImVec2(b1.x - 5.f * s, b0.y + 5.f * s), 2.5f * s, t::U32(t::key_gold));
            if (clk && avail && curve_source != si) {
                curve_source = si;
                source_changed = true;
            }
            if (hov) {
                k::ShowTooltip(
                    si == 0 ? "Camera: the shot camera's position, rotation, framing and speed curves."
                    : si == 1 ? (avail ? "Move curves for the selected object."
                                       : "Move: add Move keys on an object in Anim, then select it.")
                    : si == 2 ? (avail ? "Bone rotation curves (unwrapped Pitch / Yaw / Roll) for the selected character."
                                       : "Bone: add Pose keys on a character in Anim, then select it.")
                              : (avail ? "Face & FaceLR curves for the selected character."
                                       : "Face: add Pose keys on a character in Anim, then select it."));
            }
            sx += kSrcW[si] + 2.f;
        }
        tx += pill_w + 10.f;
    }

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
            const ImU32 ic = t::U32(!en ? t::text_dim : on || hov ? t::text_primary : t::text_hover);
            draw_kara_transport_icon(dl, ImVec2((c0.x + c1.x) * 0.5f, (c0.y + c1.y) * 0.5f), s, ic,
                                     (ti == 2 && args.playing) ? 6 : ti);
            if (hov)
                k::ShowTooltip(kTrTips[ti]);
            if (clk && en)
                act.transport_click = ti;
        }
        tx += tr_w + 10.f;
    }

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
        tx += 90.f;
    }

    if (rail_part_visible(mask, kPartReadout)) {
        const ImVec2 r0 = L.pt(tx, y), r1 = L.pt(tx + 148.f, y + 34.f);
        d.bar_part_rects[kPartReadout] = ImVec4(r0.x, r0.y, r1.x, r1.y);
        char now_s[24], tot_s[24];
        std::snprintf(now_s, sizeof(now_s), "%.2f", args.cur_time);
        std::snprintf(tot_s, sizeof(tot_s), "  / %.2f s", args.tot_time);
        const float nw = k::TextWidth(now_s, k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, now_s, L.pt(tx + 2.f, y + 1.f), 15.f, t::U32(t::text_primary));
        k::PaintText(dl, k::Role::Body, tot_s, L.pt(tx + 2.f + nw, y + 1.f), 15.f, t::U32(t::text_dim));
        if (args.line2 && *args.line2)
            k::PaintText(dl, k::Role::Small, args.line2, L.pt(tx + 2.f, y + 18.f), 13.f, t::U32(t::text_muted));
    }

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
        rail_icons::DrawGlyphOps(dl, ic, s, icol, "C 0 0 6.2 c 0 -2.3 0.9 w 1.3 L 0 -0.3 0 3.1");
        if (ihov)
            k::ShowTooltip("Shortcuts and timeline anatomy");
        rx -= 10.f;
    }

    fullscreen_rect = fit_rect = frame_all_rect = ImVec4();
    if (rail_part_visible(mask, kPartCurveFit)) {
        rx -= 28.f;
        const ImVec2 e0 = L.pt(rx, y + 3.f), e1 = L.pt(rx + 28.f, y + 31.f);
        ImGui::SetCursorScreenPos(e0);
        if (ImGui::InvisibleButton("##kara-curve-expand", ImVec2(28.f * s, 28.f * s)))
            curve_fullscreen = !curve_fullscreen;
        const bool ehov = ImGui::IsItemHovered();
        fullscreen_rect = ImVec4(e0.x, e0.y, e1.x, e1.y);
        if (ehov || curve_fullscreen)
            dl->AddRectFilled(e0, e1, t::U32(curve_fullscreen ? t::button_default : t::bg_field_soft), 4.f * s);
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
            fit_rect = frame_all_rect = ImVec4(f0.x, f0.y, f1.x, f1.y);
            d.bar_part_rects[kPartCurveFit] = ImVec4(f0.x, f0.y, e1.x, f1.y);
            if (kara_box_btn(dl, f0, f1, s, 44.f, "##kara-curve-fit", "Fit", args.can_fit, false, false,
                             false, "Fit: show all keys and full curves (or double-click ruler)."))
                act.fit_clicked = true;
            rx -= 10.f;
        } else {
            d.bar_part_rects[kPartCurveFit] = fullscreen_rect;
        }
    }

    norm_rect = ImVec4();
    if (!args.is_speed) {
        if (rail_part_visible(mask, kPartCurveNorm)) {
            rx -= 86.f;
            const ImVec2 n0 = L.pt(rx, y), n1 = L.pt(rx + 86.f, y + 34.f);
            norm_rect = d.bar_part_rects[kPartCurveNorm] = ImVec4(n0.x, n0.y, n1.x, n1.y);
            if (kara_box_btn(dl, n0, n1, s, 86.f, "##kara-curve-normalize", "Normalize", true,
                             curve_normalize, true, false,
                             "Normalize: scale each channel to its own 0-100% range."))
                curve_normalize = !curve_normalize;
            rx -= 10.f;
        }
        auto& sc = curve_sculpt_ui();
        rx -= 66.f;
        const ImVec2 sc0 = L.pt(rx, y), sc1 = L.pt(rx + 66.f, y + 34.f);
        ImGui::SetCursorScreenPos(sc0);
        const bool sc_clk = ImGui::InvisibleButton("##kara-curve-sculpt", ImVec2(66.f * s, 34.f * s));
        const bool sc_hov = ImGui::IsItemHovered();
        const ImVec4 sc_bg = sc.active
                                 ? t::Mix(t::bg_field, t::accent_default, sc_hov ? 0.34f : 0.24f)
                                 : (sc_hov ? t::bg_field_soft : t::bg_field);
        const ImVec4 sc_rim = sc.active ? t::accent_default
                                        : (sc_hov ? t::text_muted : t::border_default);
        dl->AddRectFilled(sc0, sc1, t::U32(sc_bg), 4.f * s);
        dl->AddRect(sc0, sc1, t::U32(sc_rim), 4.f * s, 0, s);
        const float sc_tw = k::TextWidth("Sculpt", k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, "Sculpt",
                     ImVec2(sc0.x + (66.f - sc_tw) * 0.5f * s, sc0.y + 9.5f * s), 15.f,
                     t::U32(sc.active || sc_hov ? t::text_primary : t::text_hover));
        if (sc_hov)
            k::ShowTooltip("Sculpt: shape keys smoothly inside a feathered time range.");
        if (sc_clk) {
            sc.active = !sc.active;
            sc.drag_handle = -1;
            if (sc.active)
                sc.window_init = false;
        }
    } else if (speed_rects) {
        const float add_w = 82.f, del_w = 34.f, seg_w = add_w + del_w;
        rx -= seg_w;
        const ImVec2 g0 = L.pt(rx, y), g1 = L.pt(rx + seg_w, y + 34.f);
        dl->AddRectFilled(g0, g1, t::U32(t::bg_field), 4.f * s);
        dl->AddRect(g0, g1, t::U32(t::border_default), 4.f * s, 0, s);
        ImGui::SetCursorScreenPos(g0);
        const bool aclk = ImGui::InvisibleButton("##kara-speed-add", ImVec2(add_w * s, 34.f * s));
        const bool ahov = ImGui::IsItemHovered();
        speed_rects[0] = ImVec4(g0.x, g0.y, g0.x + add_w * s, g1.y);
        if (ahov && args.can_speed_add)
            dl->AddRectFilled(ImVec2(g0.x + s, g0.y + s), ImVec2(g0.x + add_w * s, g1.y - s),
                              t::U32(t::bg_field_soft), 3.f * s, ImDrawFlags_RoundCornersLeft);
        {
            const ImVec2 dc(g0.x + 14.f * s, g0.y + 17.f * s);
            const float r = 4.f * s;
            const ImVec2 dm[4]{ImVec2(dc.x, dc.y - r), ImVec2(dc.x + r, dc.y),
                               ImVec2(dc.x, dc.y + r), ImVec2(dc.x - r, dc.y)};
            dl->AddConvexPolyFilled(dm, 4,
                                    args.can_speed_add ? rail_theme::U32(232, 180, 74, 255) : t::U32(t::text_dim));
        }
        k::PaintText(dl, k::Role::BodyMedium, "Add key", ImVec2(g0.x + 24.f * s, g0.y + 9.5f * s), 15.f,
                     t::U32(!args.can_speed_add ? t::text_dim : ahov ? t::text_primary : t::text_hover));
        if (ahov)
            k::ShowTooltip("Add a speed key at the playhead.");
        if (aclk && args.can_speed_add)
            act.speed_add = true;

        dl->AddLine(ImVec2(g0.x + add_w * s, g0.y + s), ImVec2(g0.x + add_w * s, g1.y - s),
                    t::U32(t::border_default), s);
        ImGui::SetCursorScreenPos(ImVec2(g0.x + add_w * s, g0.y));
        const bool dclk = ImGui::InvisibleButton("##kara-speed-del", ImVec2(del_w * s, 34.f * s));
        const bool dhov = ImGui::IsItemHovered();
        speed_rects[1] = ImVec4(g0.x + add_w * s, g0.y, g1.x, g1.y);
        if (dhov && args.can_speed_del)
            dl->AddRectFilled(ImVec2(g0.x + (add_w + 1.f) * s, g0.y + s), ImVec2(g1.x - s, g1.y - s),
                              t::U32(t::bg_field_soft), 3.f * s, ImDrawFlags_RoundCornersRight);
        draw_kara_trash_icon(dl, ImVec2(g0.x + (add_w + del_w * 0.5f) * s, g0.y + 17.f * s), 16.f * s,
                             t::U32(!args.can_speed_del ? t::text_dim : dhov ? t::text_primary : t::text_muted),
                             1.3f * s);
        if (dhov)
            k::ShowTooltip("Delete selected speed key (Delete).");
        if (dclk && args.can_speed_del)
            act.speed_del = true;

        rx -= 94.f;
        const ImVec2 r0 = L.pt(rx, y), r1 = L.pt(rx + 86.f, y + 34.f);
        ImGui::SetCursorScreenPos(r0);
        const bool rclk = ImGui::InvisibleButton("##kara-speed-reset", ImVec2(86.f * s, 34.f * s));
        const bool rhov = ImGui::IsItemHovered();
        speed_rects[2] = ImVec4(r0.x, r0.y, r1.x, r1.y);
        if (rhov && args.can_speed_reset)
            dl->AddRectFilled(r0, r1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
        const float rw = k::TextWidth("Reset to 1x", k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, "Reset to 1x",
                     ImVec2(r0.x + (86.f - rw) * 0.5f * s, r0.y + 9.5f * s), 15.f,
                     t::U32(!args.can_speed_reset ? t::text_dim : rhov ? t::text_primary : t::text_muted));
        if (rhov)
            k::ShowTooltip("Remove every speed key so the shot plays at 1.0x.");
        if (rclk && args.can_speed_reset)
            act.speed_reset = true;
    }

    const auto& io = ImGui::GetIO();
    if ((kara_is_dock_hot() || curve_fullscreen) && !io.WantTextInput &&
        ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false) && io.KeyShift && !io.KeyCtrl && !io.KeyAlt)
        curve_fullscreen = !curve_fullscreen;
    return act;
}

struct KaraCurveBottomArgs {
    int cam_idx = -1, cam_count = 0;
    const char* stepper_label = "Camera";
    bool can_step_cam = false, can_seek = false, ease_ok = false;
    bool ease_has_auto = false, ease_auto_active = false;
    int ease_current = -1;
    bool ease_custom = false;
    const char* ease_labels[3]{"Linear", "Easy ease", "Step"};
    bool can_undo = false, can_redo = false, playing = false;
    bool can_play = false, can_stop = false, stage_loop_on = false, stage_loop_ok = false;
};
struct KaraCurveBottomActions {
    int step_cam = 0, ease_click = -1;
    bool ease_clear = false;
    bool seek_here = false, undo_click = false, redo_click = false, play_click = false, loop_toggle = false;
};

KaraCurveBottomActions kara_draw_curve_bottom(ImDrawList* dl, const KaraCurveLayout& L,
                                              RailDesignState& d, const EditorSnapshot& state,
                                              const KaraCurveBottomArgs& args, ImVec4* ease_rects,
                                              ImVec4* auto_rect = nullptr) {
    namespace k = rail_kit;
    namespace t = rail_theme;
    KaraCurveBottomActions act;
    const float s = L.s, y = L.bottom_y;
    const std::uint64_t mask = d.bar_hidden_mask;
    float bx = L.left_x;

    if (rail_part_visible(mask, kPartCamera)) {
        const float cw_info = 101.f, cw_tot = cw_info + 61.f;
        const ImVec2 c0 = L.pt(bx, y), c1 = L.pt(bx + cw_tot, y + 34.f);
        d.bar_part_rects[kPartCamera] = ImVec4(c0.x, c0.y, c1.x, c1.y);
        dl->AddRectFilled(c0, c1, t::U32(t::bg_field), 4.f * s);
        dl->AddRect(c0, c1, t::U32(t::border_default), 4.f * s, 0, s);
        draw_kara_video_icon(dl, L.pt(bx + 16.f, y + 17.f), 14.f * s, t::U32(t::text_hover), 1.3f * s);
        const char* slbl = args.stepper_label ? args.stepper_label : "Camera";
        k::PaintText(dl, k::Role::BodyMedium, slbl, L.pt(bx + 28.f, y + 9.5f), 15.f, t::U32(t::text_primary));
        char ratio[20];
        std::snprintf(ratio, sizeof(ratio), "%d/%d",
                      args.cam_count > 0 && args.cam_idx >= 0 ? args.cam_idx + 1 : 0, args.cam_count);
        k::PaintText(dl, k::Role::Small, ratio,
                     L.pt(bx + 34.f + k::TextWidth(slbl, k::Role::BodyMedium), y + 10.5f), 13.f,
                     t::U32(t::text_muted));
        dl->AddLine(L.pt(bx + cw_info, y + 1.f), L.pt(bx + cw_info, y + 33.f), t::U32(t::border_default), s);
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
            dl->AddPolyline(ch, 3, t::U32(!args.can_step_cam ? t::text_dim : hov ? t::text_primary : t::text_muted),
                            ImDrawFlags_None, 1.35f * s);
            if (hov)
                k::ShowTooltip(bi == 0 ? "Previous camera" : "Next camera");
            if (clk && args.can_step_cam)
                act.step_cam = bi == 0 ? -1 : 1;
        }
        bx += cw_tot + 10.f;
    }

    if (rail_part_visible(mask, kPartSeek)) {
        const ImVec2 s0 = L.pt(bx, y), s1 = L.pt(bx + 84.f, y + 34.f);
        d.bar_part_rects[kPartSeek] = ImVec4(s0.x, s0.y, s1.x, s1.y);
        if (kara_box_btn(dl, s0, s1, s, 84.f, "##kara-curve-seek", "Seek here", args.can_seek, false,
                         false, true, "Seek the replay to the current playhead time."))
            act.seek_here = true;
        bx += 98.f;
    }

    if (rail_part_visible(mask, kPartCurveEase)) {
        const ImVec2 el0 = L.pt(bx, y);
        k::PaintText(dl, k::Role::Body, "Ease", L.pt(bx, y + 9.5f), 15.f, t::U32(t::text_muted));
        bx += 38.f;
        const float auto_w = args.ease_has_auto ? 46.f : 0.f;
        const float ew[3]{args.ease_has_auto ? 54.f : 58.f, args.ease_has_auto ? 74.f : 76.f,
                          args.ease_has_auto ? 46.f : 48.f};
        const float custom_w = args.ease_custom ? 62.f : 0.f;
        const float pill_w = 3.f + (args.ease_has_auto ? (auto_w + 2.f) : 0.f) + ew[0] + 2.f + ew[1] + 2.f + ew[2] +
                             (args.ease_custom ? (2.f + custom_w) : 0.f) + 3.f;
        const ImVec2 p0 = L.pt(bx, y), p1 = L.pt(bx + pill_w, y + 34.f);
        d.bar_part_rects[kPartCurveEase] = ImVec4(el0.x, p0.y, p1.x, p1.y);
        dl->AddRectFilled(p0, p1, t::U32(t::bg_field), 6.f * s);
        dl->AddRect(p0, p1, t::U32(t::border_chip), 6.f * s, 0, s);
        float ex = bx + 3.f;
        if (args.ease_has_auto) {
            const ImVec2 b0 = L.pt(ex, y + 3.f), b1 = L.pt(ex + auto_w, y + 31.f);
            ImGui::SetCursorScreenPos(b0);
            const bool clk = ImGui::InvisibleButton("##kara-cease-auto", ImVec2(auto_w * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered(), active = args.ease_auto_active;
            if (auto_rect)
                *auto_rect = ImVec4(b0.x, b0.y, b1.x, b1.y);
            if (active)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov && args.ease_ok)
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const float tw = k::TextWidth("Auto", k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, "Auto",
                         ImVec2(b0.x + (auto_w - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                         t::U32(!args.ease_ok ? t::text_dim : active || hov ? t::text_primary : t::text_muted));
            if (hov)
                k::ShowTooltip("Auto (Ctrl+F9): follow the shot curve (Track / Smooth / Spline) smoothly through keys.");
            if (clk && args.ease_ok && !active)
                act.ease_clear = true;
            ex += auto_w + 2.f;
        }
        static constexpr const char* kETips[3]{
            "Linear (all axes): even move from this key to the next.",
            "Easy ease (F9, all axes): brakes to a stop at both keys; click Auto to flow through.",
            "Step (all axes): hold this key until the next one, then cut."};
        for (int i = 0; i < 3; ++i) {
            const ImVec2 b0 = L.pt(ex, y + 3.f), b1 = L.pt(ex + ew[i], y + 31.f);
            ImGui::SetCursorScreenPos(b0);
            char eid[32];
            std::snprintf(eid, sizeof(eid), "##kara-cease-%d", i);
            const bool clk = ImGui::InvisibleButton(eid, ImVec2(ew[i] * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered(), active = (args.ease_current == i);
            if (ease_rects)
                ease_rects[i] = ImVec4(b0.x, b0.y, b1.x, b1.y);
            if (active)
                dl->AddRectFilled(b0, b1, t::U32(t::button_default), 4.f * s);
            else if (hov && args.ease_ok)
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            const float tw = k::TextWidth(args.ease_labels[i], k::Role::BodyMedium);
            k::PaintText(dl, k::Role::BodyMedium, args.ease_labels[i],
                         ImVec2(b0.x + (ew[i] - tw) * 0.5f * s, b0.y + 6.5f * s), 15.f,
                         t::U32(!args.ease_ok ? t::text_dim : active || hov ? t::text_primary : t::text_muted));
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

    if (rail_part_visible(mask, kPartCurveUndo)) {
        const ImVec2 u0 = L.pt(bx, y + 3.f), r1 = L.pt(bx + 58.f, y + 31.f);
        for (int ri = 0; ri < 2; ++ri) {
            const bool en = ri == 0 ? args.can_undo : args.can_redo;
            const ImVec2 b0 = L.pt(bx + ri * 30.f, y + 3.f), b1 = L.pt(bx + ri * 30.f + 28.f, y + 31.f);
            ImGui::SetCursorScreenPos(b0);
            const bool clk = ImGui::InvisibleButton(ri == 0 ? "##kara-curve-undo" : "##kara-curve-redo",
                                                    ImVec2(28.f * s, 28.f * s));
            const bool hov = ImGui::IsItemHovered();
            if (hov && en)
                dl->AddRectFilled(b0, b1, rail_theme::U32(28, 28, 31, 255), 4.f * s);
            draw_kara_undo_icon(dl, ImVec2((b0.x + b1.x) * 0.5f, (b0.y + b1.y) * 0.5f), 16.f * s,
                                t::U32(!en ? t::text_dim : hov ? t::text_primary : t::text_muted),
                                1.3f * s, ri == 1);
            if (hov)
                k::ShowTooltip(ri == 0 ? "Undo (Ctrl+Z)" : "Redo (Ctrl+Y)");
            if (clk && en)
                (ri == 0 ? act.undo_click : act.redo_click) = true;
        }
        d.bar_part_rects[kPartCurveUndo] = ImVec4(u0.x, u0.y, r1.x, r1.y);
    }

    float rx = L.right_x;
    if (rail_part_visible(mask, kPartCine)) {
        const char* plbl = args.playing ? "Stop cinematic" : "Play cinematic";
        rx -= 118.f;
        const ImVec2 p0 = L.pt(rx, y), p1 = L.pt(rx + 118.f, y + 34.f);
        d.bar_part_rects[kPartCine] = ImVec4(p0.x, p0.y, p1.x, p1.y);
        const bool en = args.playing ? args.can_stop : args.can_play;
        ImGui::SetCursorScreenPos(p0);
        const bool clk = ImGui::InvisibleButton("##kara-curve-cine-play", ImVec2(118.f * s, 34.f * s));
        const bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(p0, p1,
                          !en ? rail_theme::U32(42, 54, 86, 160)
                              : (hov ? t::U32(t::accent_hover) : t::U32(t::accent_default)),
                          4.f * s);
        const float tw = k::TextWidth(plbl, k::Role::BodyMedium);
        k::PaintText(dl, k::Role::BodyMedium, plbl,
                     ImVec2(p0.x + (118.f - tw) * 0.5f * s, p0.y + 9.5f * s), 15.f,
                     en ? t::U32(t::text_primary) : t::U32(t::text_muted));
        if (hov)
            k::ShowTooltip(args.playing ? "Stop playback (Space)." : "Play camera path cinematic (Space).");
        if (clk && en)
            act.play_click = true;
        rx -= 16.f;
    }

    if (state.stage) {
        rx -= 60.f;
        const ImVec2 l0 = L.pt(rx, y), l1 = L.pt(rx + 60.f, y + 34.f);
        if (kara_box_btn(dl, l0, l1, s, 60.f, "##kara-curve-stage-loop", "Loop", args.stage_loop_ok,
                         args.stage_loop_on, true, true, nullptr))
            act.loop_toggle = true;
    } else if (rail_part_visible(mask, kPartPauseAfter)) {
        const float cw = 26.f + k::TextWidth("Pause after capture", k::Role::Body);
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
constexpr unsigned kFaceCurveTotalChannels = anim::kFaceCurveChannels + 8u;
constexpr rig::Detail kFaceLrDetails[8]{
    rig::Detail::BlinkDelta, rig::Detail::SmileDelta, rig::Detail::BrowsDelta,
    rig::Detail::SquintDelta, rig::Detail::CheekL,    rig::Detail::CheekR,
    rig::Detail::UpperLip,   rig::Detail::LowerLip};
constexpr const char* kFaceLrLabels[8]{
    "Blink L/R", "Smile L/R", "Brows L/R", "Squint L/R",
    "Cheek L",   "Cheek R",   "Upper Lip", "Lower Lip"};
constexpr AnimCurveGroup kFaceCurveGroups[6]{
    {"Eyes###curve-anim-group-0", {1, 5}, 2, 58},
    {"Brows###curve-anim-group-1", {3, 4}, 2, 64},
    {"Mouth###curve-anim-group-2", {2, 6, 7, 8}, 4, 66},
    {"Strength###curve-anim-group-3", {0}, 1, 78},
    {"L/R###curve-anim-group-4", {9, 10, 11, 12}, 4, 58},
    {"Cheek###curve-anim-group-5", {13, 14, 15, 16}, 4, 58}};
constexpr const char* kFaceCurvePills[kFaceCurveTotalChannels]{
    "Strength",  "Blink",     "Smile",     "Brows",
    "Tilt",      "Squint",    "Sneer",     "Pucker",
    "Jaw",       "Blink L/R", "Smile L/R", "Brows L/R",
    "Squint L/R","Cheek L",   "Cheek R",   "Upper",
    "Lower"};
rig::Detail face_slot_detail(unsigned slot) noexcept {
    return slot < anim::kFaceCurveChannels ? anim::kFaceCurveDetails[slot]
                                           : kFaceLrDetails[std::min(slot - anim::kFaceCurveChannels, 7u)];
}
const char* face_slot_label(unsigned slot) noexcept {
    return slot < anim::kFaceCurveChannels ? anim::kFaceCurveLabels[slot]
                                           : kFaceLrLabels[std::min(slot - anim::kFaceCurveChannels, 7u)];
}
float face_slot_value(const rig::Pose& pose, unsigned slot) noexcept {
    return slot < anim::kFaceCurveChannels ? anim::face_channel(pose, slot)
                                           : float(pose.detail(face_slot_detail(slot)));
}
bool set_face_slot_value(rig::Pose& pose, unsigned slot, float v) noexcept {
    return slot < anim::kFaceCurveChannels ? anim::set_face_channel(pose, slot, v)
                                           : pose.set_detail(face_slot_detail(slot), v);
}
bool sample_face_slot(const anim::Timeline& tl, std::uint32_t uid, unsigned slot, double t,
                      float& out) {
    if (slot < anim::kFaceCurveChannels)
        return anim::sample_curve(tl, true, uid, slot, t, out);
    rig::Pose p{};
    if (!anim::evaluate_pose(tl, uid, t, p))
        return false;
    out = float(p.detail(face_slot_detail(slot)));
    return true;
}

ImVec4 anim_curve_color(bool face, unsigned channel, float alpha = 1.f) {
    if (!face && channel < 3) {
        ImVec4 c = channel == 0 ? rail_theme::curve_x
                   : channel == 1 ? rail_theme::curve_y : rail_theme::curve_z;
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
}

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
void OverlayPanel::send_curve_undo_redo(std::uint32_t revision, bool redo) {
    CameraPose p{};
    p[0] = revision;
    clear_sandbox_override();
    clear_curve_and_anim_holds();
    const auto map_snap = editor_map_edit_snapshot();
    const bool unified = (map_snap && map_snap->sequence != 0u) ||
                         editor_phys_shake_config().sequence != 0u ||
                         editor_pov_smooth_config().sequence != 0u ||
                         editor_proj_follow_v2_config().sequence != 0u;
    if (unified)
        rail_design_->send(EditorAction::UnifiedTimelineHistory, redo ? 1.0 : 0.0, &p);
    else
        rail_design_->send(redo ? EditorAction::RedoShot : EditorAction::UndoShot, 0, &p);
}
void OverlayPanel::toggle_curve_playback(const EditorSnapshot& state, const EditorCameraList& list,
                                         const anim::Timeline* stage_tl, bool can_stage_play,
                                         bool can_replay_play, bool can_stop_replay,
                                         bool rewind_stage_end) {
    auto& d = *rail_design_;
    if (state.stage) {
        if (!can_stage_play || !stage_tl)
            return;
        const auto clk = scene_sandbox_runtime::anim_clock();
        if (clk.playing) {
            scene_sandbox_runtime::set_anim_playing(false);
            send_anim_playhead(d, std::clamp(clk.time, 0.0, double(stage_tl->duration)));
        } else {
            if (state.camera_count > 0)
                editor_set_anim_camera_lock(true);
            if (rewind_stage_end) {
                const double now_t = clk.running ? clk.time : double(stage_tl->playhead);
                if (now_t >= anim::playback_end(*stage_tl) - 1e-3)
                    send_anim_playhead(d, 0.0);
            }
            scene_sandbox_runtime::set_anim_playing(true);
        }
        return;
    }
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
        if (d.send_pose(EditorAction::PrepareCinematic, cinematic_token_, {list.revision})) {
            cinematic_revision_ = list.revision;
            cinematic_preparing_ = true;
        }
    }
}
void OverlayPanel::poll_curve_cinematic_prepare(const EditorSnapshot& state,
                                                const EditorCameraList& list, bool matching,
                                                bool locked) {
    if (state.stage || !cinematic_preparing_)
        return;
    EditorCinematicStatus preparation{};
    const bool have_prep = editor_cinematic_status(preparation) &&
                           preparation.token == cinematic_token_ &&
                           preparation.revision == cinematic_revision_;
    if (!matching || list.revision != cinematic_revision_ ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        cinematic_preparing_ = false;
    else if (have_prep && (preparation.state == 3 ||
                           (preparation.state == 2 && state.ready && !state.busy && state.paused &&
                            !state.playing && !state.attach_preview && !locked &&
                            state.camera_count >= 2 && editor_enqueue(EditorAction::PlayPath, 0))))
        cinematic_preparing_ = false;
}
bool OverlayPanel::poll_overlay_space(const EditorSnapshot& state, ImGuiID owner,
                                      bool ready) const {
    const auto& io = ImGui::GetIO();
    const bool space_ready =
        ready && !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
        !sandbox_interaction_active() && !studio_palette_open_ &&
        state.owner != EditorOwner::Flight && !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (!space_ready)
        return false;
    ImGui::SetKeyOwner(ImGuiKey_Space, owner);
    return ImGui::IsKeyPressed(ImGuiKey_Space, ImGuiInputFlags_None, owner);
}

void OverlayPanel::draw_curve_workspace(const EditorSnapshot& state, const EditorCameraList& list) {
    using namespace ImGui;
    namespace k = rail_kit;
    namespace t = rail_theme;
    const auto curve_color = [&](unsigned rgb, float alpha = 1.f) {
        return panel_color(rgb, alpha);
    };
    const float s = panel_scale;
    auto& io = GetIO();
    curve_ease_key_live_ = false;
    curve_ease_auto_rect_ = ImVec4();
    for (auto& rect : curve_ease_rects_)
        rect = ImVec4();
    curve_source_rect_ = curve_normalize_rect_ = curve_anim_plot_rect_ = ImVec4();
    if (curve_group_next_ >= 0) {
        curve_group_ = curve_group_next_;
        curve_group_next_ = -1;
    }
    {
        const auto anim_timeline = editor_scene_anim_snapshot();
        const auto anim_layers_snap = editor_anim_layers_snapshot();
        const auto anim_scene = editor_scene_sandbox_snapshot();
        const unsigned chosen = sandbox_selection();
        const scene_sandbox::Item* item =
            anim_scene && chosen < std::min<unsigned>(anim_scene->count, unsigned(scene_sandbox::kMaxItems))
                ? &anim_scene->items[chosen] : nullptr;
        curve_sources_mask_ = 1;
        if (item) {
            if (anim_timeline && anim_timeline->has_moves(item->uid))
                curve_sources_mask_ |= 2u;
            bool has_any_poses = anim_timeline && anim_timeline->has_poses(item->uid);
            if (!has_any_poses && anim_layers_snap) {
                for (const auto& ly : anim_layers_snap->layers)
                    if (ly.uid == item->uid && !ly.pose_keys.empty()) {
                        has_any_poses = true;
                        break;
                    }
            }
            if (item->rig() && has_any_poses) {
                curve_sources_mask_ |= 4u; // Bone
                curve_sources_mask_ |= 8u; // Face (+ FaceLR)
            }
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
            cancel_position_graph();
            curve_camera_pending_ = {};
            curve_compare_ = false;
            draw_curve_speed_workspace(state, list);
            return;
        }
        speed_drag_ = {};
        curve_compare_ = false;
        curve_show_before_ = false;
        curve_before_.reset();
    }
    const auto graph = visualization_snapshot();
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
    curve_showing_last_ = false;
    std::shared_ptr<const VisualizationPath> shown_graph = matching ? graph : nullptr;
    if (matching) {
        curve_last_graph_ = graph;
        curve_last_graph_at_ = GetTime();
    } else if (graph && graph->enabled() && curve_last_graph_ &&
               state.camera_count && curve_last_graph_->session_id() == graph->session_id() &&
               GetTime() - curve_last_graph_at_ < 2.0) {
        shown_graph = curve_last_graph_;
        curve_showing_last_ = true;
    }
    const bool showing = shown_graph != nullptr;
    const bool shown_selected = showing && state.selected_camera < shown_graph->graph_keys().size();
    auto& camera_pending = curve_camera_pending_;
    if (camera_pending.active &&
        ((matching && graph->project_revision() != camera_pending.revision) || !graph ||
         graph->session_id() != camera_pending.session || GetTime() > camera_pending.until)) {
        camera_pending = {};
        if (!curve_editing())
            clear_curve_preview();
    }
    auto& ease_hold = curve_camera_ease_hold_;
    if (ease_hold.active &&
        ((matching && graph->project_revision() != ease_hold.revision) || !graph ||
         graph->session_id() != ease_hold.session || GetTime() > ease_hold.until))
        ease_hold = {};
    auto& ease_drag = curve_camera_ease_drag_;
    if (ease_drag.active && (!shown_selected || !editable))
        ease_drag = {};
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
    auto hold_camera = [&](int kind, unsigned index, unsigned axis) {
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
    // Cancel before DragScalar blurs so the same right-click cannot commit or start a pan.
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
    auto release_preview = [&](bool held) {
        if (!held)
            clear_curve_preview();
    };
    if ((position_graph_dragging_ || position_value_editing_) &&
        (!editable || curve_edit_session_ != graph->session_id() ||
         position_graph_revision_ != list.revision ||
         position_graph_index_ != state.selected_camera ||
         position_graph_time_ != graph->graph_keys()[state.selected_camera].time ||
         std::abs(graph->graph_keys()[state.selected_camera].authored_pose[position_graph_axis_]) > 1e8 ||
         IsKeyPressed(ImGuiKey_Escape))) {
        cancel_position_graph();
        ClearActiveID();
    }
    auto commit_numeric = [&] {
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
        cancel_position_graph();
        ClearActiveID();
        refit();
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

    auto& d = *rail_design_;
    const auto o = GetWindowPos();
    auto* dl = GetWindowDrawList();
    auto& sc = curve_sculpt_ui();
    const KaraCurveLayout L = compute_kara_curve_layout(
        o, s, std::max(720.f, GetWindowWidth() / s), std::max(260.f, GetWindowHeight() / s),
        d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true, sc.active);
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

    double shot_start = 0.0, shot_end = std::max(0.1, double(state.duration)), shot_span = shot_end;
    std::vector<double> cam_key_times;
    if (showing) {
        shot_start = shown_graph->graph_keys().front().time;
        shot_end = shown_graph->graph_keys().back().time;
        shot_span = shot_end > shot_start ? (shot_end - shot_start) : 1.0;
        cam_key_times.reserve(shown_graph->graph_keys().size());
        for (const auto& gk : shown_graph->graph_keys())
            cam_key_times.push_back(gk.time);
        const bool count_changed = curve_key_count_seen_ != shown_graph->graph_keys().size();
        const bool bounds_changed = curve_start_seen_ != shot_start || curve_duration_seen_ != shot_end;
        const bool keys_changed = count_changed || bounds_changed;
        if (!curve_fit_pending_ && !count_changed && bounds_changed) {
            const bool was_full = curve_view_start_ <= curve_start_seen_ + 1e-9 &&
                                  curve_view_end_ >= curve_duration_seen_ - 1e-9;
            const double width = was_full ? shot_span : std::min(curve_view_end_ - curve_view_start_, shot_span);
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
            lite_shot_time_ = float(std::clamp(state.playhead, shot_start, std::max(shot_start, shot_end)));
            lite_shot_playhead_ = state.playhead;
        }
        if (state.stage && !curve_scrubbing_) {
            const auto clk = scene_sandbox_runtime::anim_clock();
            if (clk.running)
                lite_shot_time_ = float(std::clamp(clk.time, shot_start, std::max(shot_start, shot_end)));
        }
        if (!curve_panning_ && !curve_scrubbing_ && !curve_editing() && d.curve_bar_drag == 0) {
            const bool curve_playing =
                state.playing || (state.stage && scene_sandbox_runtime::anim_clock().playing);
            double rel_t0 = curve_view_start_ - shot_start;
            double rel_t1 = curve_view_end_ - shot_start;
            if (curve_scroll_follow_.update(curve_playing, double(lite_shot_time_) - shot_start,
                                            shot_span, rel_t0, rel_t1)) {
                curve_view_start_ = shot_start + rel_t0;
                curve_view_end_ = shot_start + rel_t1;
            }
        }
    } else {
        curve_view_start_ = 0.0;
        curve_view_end_ = std::max(0.1, double(state.duration));
        curve_scroll_follow_.reset();
    }

    const auto pg = compute_curve_play_gate(state, matching, locked, cinematic_preparing_);
    auto toggle_play = [&] {
        toggle_curve_playback(state, list, pg.stage_tl.get(), pg.can_stage_play,
                              pg.can_replay_play, pg.can_stop_replay, true);
    };

    const bool curve_space_ok =
        ((state.ready && !state.busy) || pg.can_stop_replay) && !locked && !curve_editing() &&
        !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_camera_ease_drag_.active && !curve_scrubbing_ && !curve_anim_scrubbing_;
    if (poll_overlay_space(state, GetID("##curve-space"), curve_space_ok))
        toggle_play();
    poll_curve_cinematic_prepare(state, list, matching, locked);

    char key_line2[48]{};
    if (shown_selected)
        std::snprintf(key_line2, sizeof(key_line2), "Key  %u of %zu",
                      state.selected_camera + 1, shown_graph->graph_keys().size());
    else if (showing)
        std::snprintf(key_line2, sizeof(key_line2), "%zu camera%s", shown_graph->graph_keys().size(),
                      shown_graph->graph_keys().size() == 1 ? "" : "s");
    else
        std::snprintf(key_line2, sizeof(key_line2), "No cameras");
    KaraCurveTopArgs targs;
    targs.cur_time = double(lite_shot_time_);
    targs.tot_time = showing ? shot_end : double(state.duration);
    targs.line2 = key_line2;
    targs.playing = pg.is_playing;
    targs.can_play = state.stage ? pg.can_stage_play : (pg.can_replay_play || pg.can_stop_replay);
    targs.can_step = can_select && state.camera_count > 0;
    targs.loop_on = state.stage && pg.stage_tl != nullptr && pg.stage_tl->loop;
    targs.can_loop = state.stage && pg.stage_tl != nullptr && state.ready && !state.busy && !locked && !state.playing;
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
    } else if (tact.transport_click == 1 && can_select && state.camera_count > 0)
        d.send(EditorAction::PreviousView);
    else if (tact.transport_click == 2)
        toggle_play();
    else if (tact.transport_click == 3 && can_select && state.camera_count > 0)
        d.send(EditorAction::NextView);
    else if (tact.transport_click == 4 && showing && !shown_graph->graph_keys().empty()) {
        const unsigned last_idx = unsigned(shown_graph->graph_keys().size() - 1);
        lite_shot_time_ = float(shot_end);
        if (can_select)
            request_curve(EditorAction::SelectCurveCamera, *shown_graph, last_idx);
    } else if (tact.transport_click == 5 && targs.can_loop)
        send_stage_loop(d, !targs.loop_on);

    const double frame_start = curve_view_start_;
    const double frame_end = std::max(curve_view_start_ + 1e-6, curve_view_end_);
    const double view_span = std::max(1e-6, frame_end - frame_start);

    const bool can_scrub_curve =
        showing && !state.playing && !state.attach_preview && !locked && !curve_editing() && !ease_drag.active;
    const auto rres = kara_draw_curve_ruler(dl, L, frame_start, frame_end, shot_start, shot_end, can_scrub_curve);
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

    {
        const auto cuts = editor_camera_cuts_snapshot();
        const int clicked_cam = kara_draw_curve_cams(
            dl, L, d, cuts ? cuts->name(cuts->active) : "Cam A", true, cam_key_times,
            shown_selected ? int(state.selected_camera) : -1, frame_start, frame_end, can_select && showing);
        if (clicked_cam >= 0 && showing && std::size_t(clicked_cam) < shown_graph->graph_keys().size()) {
            if (unsigned(clicked_cam) != state.selected_camera)
                request_curve(EditorAction::SelectCurveCamera, *shown_graph, unsigned(clicked_cam));
            lite_shot_time_ = float(shown_graph->graph_keys()[std::size_t(clicked_cam)].time);
        }
    }

    dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot), t::U32(t::border_default), s);
    kara_draw_cam_group_list(dl, L, curve_group_, curve_group_rects_, [&](int gi) {
        cancel_position_graph();
        ClearActiveID();
        d.curve_solo = false;
        if (gi == 3)
            curve_group_next_ = 3;
        else
            curve_group_ = gi;
    });

    const unsigned group = unsigned(std::clamp(curve_group_, 0, 2));
    const unsigned first_ch = group == 0 ? 0u : group == 1 ? 3u : 6u;
    const unsigned last_ch = group == 2 ? 6u : first_ch + 2u;
    const unsigned channel = unsigned(curve_axes_[group]);
    if (sc.active && showing) {
        const auto& gks = shown_graph->graph_keys();
        const double klo = gks.empty() ? shot_start : gks.front().time;
        const double khi = gks.empty() ? (shot_start + shot_span) : gks.back().time;
        const std::uint64_t sig = 0x1000000000000001ULL ^ std::uint64_t(gks.size() << 4);
        ensure_sculpt_window(sc, shot_start, shot_start + shot_span, klo, khi, sig);
        const auto sres = kara_draw_sculpt_bar(dl, L, sc, editable && gks.size() >= 2);
        if (sres.apply_clicked) {
            send_curve_sculpt_action(d, kCurveSculptTargetCamera, 0u, 0u, channel, 0u, sc);
            sc.active = false;
        }
    }
    const ImVec2 plot_min = L.pt(L.track_x, L.graph_y), plot_max = L.pt(L.track_end, L.graph_bot);
    const ImVec2 a(L.pt(L.track_x, L.graph_y + 10.f)), b(L.pt(L.track_end, L.graph_bot - 10.f));
    const float time_left_px = L.pt(L.time_left, 0.f).x, time_right_px = L.pt(L.time_right, 0.f).x;
    curve_plot_rects_[channel] = ImVec4(a.x, a.y, b.x, b.y);

    {
        static constexpr const char* kShortCh[7]{"X", "Y", "Z", "Pitch", "Yaw", "Roll", "Aspect"};
        const float cx = L.left_x + 64.f, cw = 70.f;
        for (unsigned ch = first_ch; ch <= last_ch; ++ch) {
            const float cy = L.graph_y + 10.f + int(ch - first_ch) * 26.f;
            const bool is_active = (ch == channel), dimmed = d.curve_solo && !is_active;
            const ImVec2 r0 = L.pt(cx, cy), r1 = L.pt(cx + cw, cy + 24.f);
            curve_axis_rects_[ch] = ImVec4(r0.x, r0.y, r1.x, r1.y);
            const float lbl_w = ch < 3 ? 20.f : 34.f;
            SetCursorScreenPos(r0);
            char cid[32];
            std::snprintf(cid, sizeof(cid), "##kara-cch-%u", ch);
            const bool clk = InvisibleButton(cid, ImVec2(lbl_w * s, 24.f * s));
            const bool lhov = IsItemHovered();
            k::PaintText(dl, is_active ? k::Role::BodyMedium : k::Role::Body, kShortCh[ch],
                         L.pt(cx, cy + 4.f), 14.f,
                         GetColorU32(curve_color(rail_curve_rgb(ch), dimmed ? 0.38f : 1.f)));
            if (lhov)
                k::ShowTooltip(is_active ? "Click to solo or unsolo this curve." : "Click to edit this channel.");
            if (clk) {
                if (is_active)
                    d.curve_solo = !d.curve_solo;
                else {
                    cancel_position_graph();
                    ClearActiveID();
                    curve_axes_[group] = int(ch);
                    d.curve_solo = false;
                }
            }
            if (shown_selected) {
                const auto& key = shown_graph->graph_keys()[state.selected_camera];
                const float val_x = cx + lbl_w, val_w = cw - lbl_w;
                if (is_active) {
                    if (!position_graph_dragging_ && !position_value_editing_) {
                        position_graph_draft_ =
                            camera_pending.active && camera_pending.kind == 1 &&
                                    camera_pending.index == state.selected_camera && camera_pending.axis == ch
                                ? camera_pending.value : key.authored_pose[ch];
                    }
                    const bool dis = !editable || position_graph_dragging_ || right_cancelled ||
                                     camera_pending.active || std::abs(key.authored_pose[ch]) > 1e8;
                    BeginDisabled(dis);
                    SetCursorScreenPos(L.pt(val_x, cy + 1.f));
                    SetNextItemWidth(val_w * s);
                    {
                        ScopedInlineDragStyle drag_style(
                            s, dimmed ? ImVec4(0.6f, 0.6f, 0.65f, 0.45f) : ImVec4(0.92f, 0.92f, 0.95f, 1.f),
                            3.f, true);
                        const double minimum = channel_min(ch), maximum = channel_max(ch);
                        const auto value_id = GetID("##curve-value");
                        const auto field_at = GetCursorScreenPos();
                        const ImRect field(field_at, ImVec2(field_at.x + val_w * s, field_at.y + 22.f * s));
                        const bool precise = GetActiveID() == value_id || TempInputIsActive(value_id) ||
                                             GetCurrentContext()->NavActivateId == value_id ||
                                             (IsMouseClicked(ImGuiMouseButton_Left) && IsWindowHovered() &&
                                              field.Contains(io.MousePos));
                        const char* vfmt = precise ? "%.17g" : ch == 6 ? "%.2f"
                                           : std::abs(position_graph_draft_) >= 100. ? "%.0f" : "%.1f";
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
                                          "Drag sideways to adjust; Ctrl+click to type.\nRight-click cancels.");
                        }
                    }
                    EndDisabled();
                } else {
                    char vbuf[24];
                    kara_format_val(vbuf, sizeof(vbuf), key.authored_pose[ch], ch == 6, false, 0.05);
                    const float vw = k::TextWidth(vbuf, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, vbuf, L.pt(cx + cw - vw - 2.f, cy + 5.f), 13.f,
                                 dimmed ? rail_theme::U32(139, 139, 147, 100) : t::U32(t::text_hover));
                    SetCursorScreenPos(L.pt(val_x, cy));
                    char svid[32];
                    std::snprintf(svid, sizeof(svid), "##kara-cchv-%u", ch);
                    if (InvisibleButton(svid, ImVec2(val_w * s, 24.f * s))) {
                        cancel_position_graph();
                        ClearActiveID();
                        curve_axes_[group] = int(ch);
                        d.curve_solo = false;
                    }
                }
            }
        }
    }

    dl->AddRectFilled(plot_min, plot_max, rail_theme::U32(15, 16, 18, 255));
    if (!showing) {
        const char* empty_msg = state.camera_count ? "Updating shot curves..." : "Capture a camera to start a curve.";
        k::PaintText(dl, k::Role::Body, empty_msg, L.pt(L.track_x + 20.f, L.graph_y + 18.f), 14.f,
                     t::U32(t::text_muted));
    } else {
        const auto& g = shown_graph;
        const auto live_preview = visualization_preview_snapshot();
        const auto draw_graph =
            live_preview && live_preview->source == 2 && live_preview->token == curve_preview_token_
                ? live_preview->path : g;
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
                const double t_a = g->graph_keys().front().time, t_b = g->graph_keys().back().time;
                CameraPose pose{};
                for (int i = 0; i <= 160; ++i) {
                    if (g->evaluate_pose(t_a + (t_b - t_a) * (double(i) / 160.0), pose)) {
                        low = std::min(low, pose[ch]);
                        high = std::max(high, pose[ch]);
                    }
                }
            }
            const double span_v = high - low, flat_pad = ch == 6 ? .08 : ch < 3 ? 10. : 3.;
            const double padding = span_v > 1e-3 ? std::max(span_v * .22, ch == 6 ? .02 : .25) : flat_pad;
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
            return ImVec2(time_left_px + float((time - frame_start) / view_span) * (time_right_px - time_left_px),
                          b.y - float((value - sc.low) / sp) * (b.y - a.y));
        };
        auto screen = [&](double time, double value) { return screen_pt(time, value, active_scale); };

        kara_draw_curve_grid(dl, L, plot_min, plot_max, a, b, curve_normalize_, active_scale.low,
                             active_scale.high, channel == 6, false,
                             [&](double v) { return screen(frame_start, v).y; });
        for (unsigned idx = 0; idx < g->graph_keys().size(); ++idx) {
            const double kt = g->graph_keys()[idx].time;
            if (kt < frame_start || kt > frame_end)
                continue;
            const float kx = screen(kt, active_scale.low).x;
            dl->AddLine(ImVec2(kx, plot_min.y), ImVec2(kx, plot_max.y),
                        idx == state.selected_camera ? rail_theme::U32(58, 58, 64, 255)
                                                     : rail_theme::U32(28, 28, 31, 255), s);
        }
        const bool feather_busy =
            sc.active && kara_draw_feather_overlay(
                             dl, L, sc, plot_min, plot_max, frame_start, view_span, shot_start,
                             shot_start + shot_span,
                             [&](double ts) { return screen(ts, active_scale.low).x; });
        SetCursorScreenPos(plot_min);
        InvisibleButton("##kara-curve-plot", ImVec2(plot_max.x - plot_min.x, plot_max.y - plot_min.y),
                        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = !feather_busy && IsItemHovered();
        if (IsMouseHoveringRect(L.pt(L.left_x + 136.f, L.graph_y), L.pt(L.track_x, L.graph_bot)) &&
            IsMouseDoubleClicked(ImGuiMouseButton_Left))
            frame_all();

        dl->PushClipRect(plot_min, plot_max, true);
        if (position_graph_dragging_ && position_graph_axis_ == int(channel) &&
            position_graph_index_ < g->graph_keys().size()) {
            position_graph_draft_ = std::clamp(
                position_graph_original_ + (double(position_graph_mouse_y_) - io.MousePos.y) *
                                               position_graph_units_per_pixel_,
                channel_min(channel), channel_max(channel));
            const auto& key = g->graph_keys()[position_graph_index_];
            const double displayed = key.pose[channel] + position_graph_draft_ - position_graph_original_;
            if (io.KeyAlt) {
                double nearest_value = 8.0 * s * position_graph_units_per_pixel_;
                const auto consider = [&](unsigned index) {
                    const auto& neighbor = g->graph_keys()[index];
                    double authored = neighbor.authored_pose[channel];
                    if (!std::isfinite(authored) || std::abs(authored) > 1e8)
                        return;
                    if ((channel == 4 || channel == 5) && !g->unwrapped_rotation()) {
                        const double turns = std::round((position_graph_original_ - key.pose[channel] -
                                                         (authored - neighbor.pose[channel])) / 360.);
                        authored += 360. * turns;
                    }
                    if (!std::isfinite(authored) || authored < channel_min(channel) || authored > channel_max(channel))
                        return;
                    const double dist = std::abs(neighbor.pose[channel] - displayed);
                    if (dist < nearest_value || (dist == nearest_value && curve_snapped_neighbor_ < 0)) {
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
        auto live_sample_delta = [&](const VisualizationPath& path, double t_s, unsigned ch) -> double {
            if (draw_graph != g)
                return 0.0;
            const auto& gk = path.graph_keys();
            for (unsigned idx = 0; idx < gk.size(); ++idx) {
                const double d_val = live_key_delta(idx, ch);
                if (std::abs(d_val) <= 1e-12)
                    continue;
                if (idx > 0 && t_s >= gk[idx - 1].time - 1e-9 && t_s <= gk[idx].time + 1e-9) {
                    const double u = std::clamp((t_s - gk[idx - 1].time) / std::max(1e-9, gk[idx].time - gk[idx - 1].time), 0.0, 1.0);
                    const std::uint32_t w = ease_word(path, idx - 1);
                    if (w == (kCameraEasePreset | 2u))
                        return u >= 1.0 - 1e-6 ? d_val : 0.0;
                    const double prog = w ? camera_ease_progress(w, u) : (gk.size() == 2 ? u : u * u * (3.0 - 2.0 * u));
                    return d_val * prog;
                }
                if (idx + 1 < gk.size() && t_s >= gk[idx].time - 1e-9 && t_s <= gk[idx + 1].time + 1e-9) {
                    const double u = std::clamp((t_s - gk[idx].time) / std::max(1e-9, gk[idx + 1].time - gk[idx].time), 0.0, 1.0);
                    const std::uint32_t w = ease_word(path, idx);
                    if (w == (kCameraEasePreset | 2u))
                        return u >= 1.0 - 1e-6 ? 0.0 : d_val;
                    const double prog = w ? camera_ease_progress(w, u) : (gk.size() == 2 ? u : u * u * (3.0 - 2.0 * u));
                    return d_val * (1.0 - prog);
                }
            }
            return 0.0;
        };

        const int dense_steps = std::clamp(int((time_right_px - time_left_px) / (2 * s)), 64, 900);
        const auto dense_times = build_curve_sample_times(frame_start, frame_end, dense_steps, cam_key_times);
        auto segment_is_step = [&](const VisualizationPath& path, double t_s) {
            const auto& gk = path.graph_keys();
            for (std::size_t i = 0; i + 1 < gk.size(); ++i)
                if (t_s >= gk[i].time - 1e-9 && t_s < gk[i + 1].time - 1e-7)
                    return ease_word(path, i) == (kCameraEasePreset | 2u);
            return false;
        };

        auto draw_path_ch = [&](const VisualizationPath& path, unsigned ch, const CurveScale& sc,
                                ImU32 col, float thick, bool with_delta, double skip_a = 1e300,
                                double skip_b = -1e300) {
            ClippedPolyline poly{dl, col, thick, {}};
            const double first_t = path.graph_keys().front().time, last_t = path.graph_keys().back().time;
            CameraPose prev_pose{};
            double prev_t = 0;
            bool has_prev = false;
            for (double t_s : dense_times) {
                if (t_s < first_t - 1e-9 || t_s > last_t + 1e-9 ||
                    (skip_a < skip_b && t_s > skip_a + 1e-7 && t_s < skip_b - 1e-7)) {
                    poly.flush();
                    has_prev = false;
                    continue;
                }
                CameraPose cur_pose{};
                if (!path.evaluate_pose(t_s, cur_pose)) {
                    poly.flush();
                    has_prev = false;
                    continue;
                }
                if (has_prev) {
                    if (skip_a < skip_b && prev_t <= skip_a + 1e-7 && t_s >= skip_b - 1e-7) {
                        poly.flush();
                    } else {
                        const double pv = prev_pose[ch] + (with_delta ? live_sample_delta(path, prev_t, ch) : 0.0);
                        const double cv = cur_pose[ch] + (with_delta ? live_sample_delta(path, t_s, ch) : 0.0);
                        const bool brk = segment_is_step(path, prev_t) && std::abs(cv - pv) > 1e-9;
                        poly.add_clipped(screen_pt(prev_t, pv, sc), screen_pt(t_s, brk ? pv : cv, sc),
                                         plot_min, plot_max);
                        if (brk)
                            poly.flush();
                    }
                }
                prev_pose = cur_pose;
                prev_t = t_s;
                has_prev = true;
            }
            poly.flush();
        };

        unsigned sibling_hit_ch = ~0u, sibling_hit_key = ~0u;
        float sibling_hit_dist = 9.f * s;
        if (group < 2) {
            for (unsigned other = first_ch; other <= last_ch; ++other) {
                if (other == channel)
                    continue;
                const CurveScale& rng = curve_normalize_ ? curve_scales_[other] : active_scale;
                const float alpha = d.curve_solo ? 0.13f : (curve_normalize_ ? 0.65f : 0.85f);
                const ImU32 sib_col = GetColorU32(curve_color(rail_curve_rgb(other), alpha));
                draw_path_ch(*draw_graph, other, rng, sib_col, 1.35f * s, false);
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

        const unsigned curve_rgb = rail_curve_rgb(channel);
        const ImU32 active_col = GetColorU32(curve_color(curve_rgb));
        const float stroke_w = 1.6f * s;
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
            draw_path_ch(*draw_graph, channel, active_scale, active_col, stroke_w, true);
            curve_camera_draft_line_.clear();
        } else {
            const auto& from = g->graph_keys()[std::size_t(override_segment)];
            const auto& to = g->graph_keys()[std::size_t(override_segment) + 1];
            draw_path_ch(*g, channel, active_scale, active_col, stroke_w, true, from.time, to.time);
            curve_camera_draft_line_.clear();
            const double v0 = from.pose[channel] + live_key_delta(unsigned(override_segment), channel);
            const double v1 = to.pose[channel] + live_key_delta(unsigned(override_segment + 1), channel);
            const bool step = override_word == (kCameraEasePreset | 2u);
            const std::vector<double> seg_keys{from.time, to.time};
            const auto seg_times = build_curve_sample_times(from.time, to.time, 160, seg_keys);
            const double seg_span = std::max(1e-9, to.time - from.time);
            for (double t_s : seg_times) {
                const double u = std::clamp((t_s - from.time) / seg_span, 0.0, 1.0);
                double progress = camera_ease_progress(override_word, u);
                if (channel >= 6)
                    progress = std::clamp(progress, 0.0, 1.0);
                const double val = step ? (u >= 1.0 - 1e-6 ? v1 : v0) : v0 + (v1 - v0) * progress;
                curve_camera_draft_line_.push_back(screen(t_s, val));
            }
            ClippedPolyline poly{dl, active_col, stroke_w, {}};
            for (std::size_t j = 1; j < curve_camera_draft_line_.size(); ++j)
                poly.add_clipped(curve_camera_draft_line_[j - 1], curve_camera_draft_line_[j], plot_min, plot_max);
            poly.flush();
        }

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

        bool handle_hovered = false;
        if (shown_selected && g->graph_keys().size() > 1) {
            const auto& gkeys = g->graph_keys();
            const std::size_t sel = state.selected_camera;
            auto segment_of = [&](std::size_t from) {
                return make_ease_segment(
                    int(from),
                    screen(gkeys[from].time, gkeys[from].pose[channel] + live_key_delta(unsigned(from), channel)),
                    screen(gkeys[from + 1].time,
                           gkeys[from + 1].pose[channel] + live_key_delta(unsigned(from + 1), channel)),
                    a.y, b.y, s);
            };
            auto segment_handles = [&](std::size_t from, double* h) {
                if (ease_drag.active && ease_drag.segment == int(from)) {
                    std::copy(ease_drag.handles, ease_drag.handles + 4, h);
                    return;
                }
                const std::uint32_t word = ease_word(*g, from);
                const CameraEase e = word == 0 && gkeys.size() == 2 ? camera_ease_preset(0)
                                                                    : camera_ease_shown(word);
                h[0] = e.x1; h[1] = e.y1; h[2] = e.x2; h[3] = e.y2;
            };
            auto stepped = [&](std::size_t from) {
                return !(ease_drag.active && ease_drag.segment == int(from)) &&
                       ease_word(*g, from) == (kCameraEasePreset | 2u);
            };
            auto unchanged_axis = [&](std::size_t from) {
                return std::abs(gkeys[from + 1].pose[channel] - gkeys[from].pose[channel]) <= 1e-4;
            };
            ShownEaseHandle shown_handles[3];
            int shown_count = 0;
            if (sel + 1 < gkeys.size() && !stepped(sel) && !unchanged_axis(sel)) {
                const CurveEaseSegment seg = segment_of(sel);
                if (seg.p1.x - seg.p0.x >= 12 * s) {
                    shown_handles[shown_count++] = {0, 0, seg};
                    if (sel == 0)
                        shown_handles[shown_count++] = {1, 1, seg};
                }
            }
            if (sel > 0 && sel < gkeys.size() && !stepped(sel - 1) && !unchanged_axis(sel - 1)) {
                const CurveEaseSegment seg = segment_of(sel - 1);
                if (seg.p1.x - seg.p0.x >= 12 * s) {
                    shown_handles[shown_count++] = {2, 1, seg};
                    if (sel + 1 == gkeys.size())
                        shown_handles[shown_count++] = {0, 0, seg};
                }
            }
            const auto ev = kara_draw_ease_handles(
                dl, shown_handles, shown_count, plot_min, plot_max, s, hovered, !curve_editing(),
                ease_drag.active, ease_drag.slot, curve_camera_handle_points_,
                [&](int from, double* h) { segment_handles(std::size_t(from), h); });
            const int ease_hit = ev.hit;
            int drag_shown = ev.drag_shown;
            if (ease_hit >= 0) {
                hit = ~0u;
                handle_hovered = true;
                SetMouseCursor(ImGuiMouseCursor_Hand);
                const auto& hit_sh = shown_handles[ease_hit];
                curve_tooltip(s,
                              hit_sh.slot == 2 ? "Ease into this key"
                              : hit_sh.slot == 0
                                  ? (hit_sh.seg.from == int(sel) ? "Ease out of this key" : "Ease out of previous key")
                                  : "Ease into next key",
                              nullptr,
                              "Drag to shape the Bezier ease (snaps to Linear and Easy ease).\nEsc or right-click cancels.");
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
                if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
                    ease_drag = {};
                } else {
                    drag_ease_handle_2d(shown_handles[drag_shown].seg, ease_drag.handle, io.MousePos, s,
                                        -0.5, 1.5, ease_drag.handles[ease_drag.handle * 2],
                                        ease_drag.handles[ease_drag.handle * 2 + 1]);
                    if (IsMouseReleased(ImGuiMouseButton_Left)) {
                        const double* h = ease_drag.handles;
                        std::uint32_t word = camera_ease_word(h[0], h[1], h[2], h[3]);
                        const int choice = ease_choice(word);
                        if (choice >= 0)
                            word = kCameraEasePreset | unsigned(choice);
                        const unsigned segment = unsigned(ease_drag.segment);
                        const bool unauthored_linear = ease_drag.original == 0 && gkeys.size() == 2 && choice == 0;
                        const bool changed = word != ease_drag.original && !unauthored_linear &&
                                             !(ease_drag.original && ease_choice(ease_drag.original) == choice && choice >= 0);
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
            const auto& key = g->graph_keys()[hit];
            char tip_t[64], tip_v[96];
            std::snprintf(tip_t, sizeof(tip_t), "Camera %02u \xC2\xB7 %.3f s", hit + 1, key.time);
            std::snprintf(tip_v, sizeof(tip_v), "%s: %.12g %s", channels[channel],
                          key.authored_pose[channel], channel < 3 ? "units" : channel < 6 ? "deg" : "ratio");
            curve_tooltip(s, tip_t, tip_v,
                          key.source ? "Attached camera: edit attachment offsets."
                                     : "Drag vertically to adjust.\nAlt: align with neighbor.\nRight-click: cancel.");
            if (IsMouseClicked(ImGuiMouseButton_Left) && can_select && !right_cancelled) {
                if (hit != state.selected_camera) {
                    request_curve(EditorAction::SelectCurveCamera, *g, hit);
                    lite_shot_time_ = float(key.time);
                }
                if (editable && !curve_editing() && key.source == 0 && std::abs(key.authored_pose[channel]) <= 1e8) {
                    if (camera_pending.active && camera_pending.kind == 1)
                        camera_pending = {};
                    position_graph_dragging_ = true;
                    position_graph_escape_ = false;
                    position_graph_axis_ = int(channel);
                    position_graph_revision_ = list.revision;
                    position_graph_index_ = hit;
                    position_graph_time_ = key.time;
                    position_graph_original_ = position_graph_draft_ = key.authored_pose[channel];
                    position_graph_mouse_y_ = io.MousePos.y;
                    position_graph_units_per_pixel_ = float(active_span / std::max(1.f, b.y - a.y));
                    curve_edit_session_ = g->session_id();
                    start_curve_preview(*g, hit, channel);
                }
            }
        } else if (sibling_hit_ch != ~0u && sibling_hit_key != ~0u && !curve_editing() &&
                   !ease_drag.active && !handle_hovered) {
            const auto& key = g->graph_keys()[sibling_hit_key];
            char tip_t[64], tip_v[96];
            std::snprintf(tip_t, sizeof(tip_t), "Camera %02u \xC2\xB7 %.3f s", sibling_hit_key + 1, key.time);
            std::snprintf(tip_v, sizeof(tip_v), "%s: %.12g %s", channels[sibling_hit_ch],
                          key.authored_pose[sibling_hit_ch], sibling_hit_ch < 3 ? "units" : "deg");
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
            const auto draft = screen(position_graph_time_,
                                      key.pose[channel] + position_graph_draft_ - position_graph_original_);
            curve_draft_outside_ = draft.y < a.y || draft.y > b.y;
            curve_draft_point_ = ImVec2(draft.x, std::clamp(draft.y, a.y + 8 * s, b.y - 8 * s));
            if (curve_snapped_neighbor_ >= 0 && draft.y >= a.y && draft.y <= b.y)
                dl->AddLine(ImVec2(plot_min.x, draft.y), ImVec2(plot_max.x, draft.y),
                            GetColorU32(curve_color(curve_rgb, 0.45f)), s);
            if (curve_draft_outside_) {
                dl->AddCircle(curve_draft_point_, 6 * s, active_col, 16, 2 * s);
                const float dir = draft.y < a.y ? -1.f : 1.f, edge = dir < 0 ? a.y : b.y;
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

        if (sc.active && showing) {
            const float param = sc.filter == curve_sculpt::FilterKind::GeodesicRdp ? sc.rdp_tol_deg
                                                                                    : sc.strength;
            std::vector<curve_sculpt::ScalarSample> in_s;
            in_s.reserve(dense_times.size());
            for (double ts : dense_times) {
                CameraPose sp{};
                if (g->evaluate_pose(ts, sp))
                    in_s.push_back({ts, float(sp[channel])});
            }
            if (in_s.size() >= 2) {
                const auto filt_s = curve_sculpt::apply_scalar_filter(
                    in_s, sc.filter, sc.win, param, 0.f, double(lite_shot_time_));
                std::vector<ImVec2> ppts;
                ppts.reserve(filt_s.size());
                for (const auto& pt : filt_s)
                    ppts.push_back(screen(pt.time, double(pt.value)));
                dl->PushClipRect(plot_min, plot_max, true);
                kara_draw_dashed_polyline(dl, ppts, rail_theme::U32(236, 255, 250, 235), 2.0f * s,
                                          6.f * s, 4.f * s);
                dl->PopClipRect();
            }
        }

        const float playhead_x = screen(lite_shot_time_, active_scale.low).x;
        const bool can_plot_nav = !curve_editing() && !ease_drag.active && !right_cancelled && !feather_busy;
        if (hovered && can_plot_nav && !curve_scrubbing_ && hit == ~0u && !handle_hovered &&
            can_scrub_curve && playhead_x >= plot_min.x && playhead_x <= plot_max.x &&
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
        kara_curve_zoom_pan(can_plot_nav, hovered, time_left_px, time_right_px, shot_start, shot_end,
                            .01, curve_view_start_, curve_view_end_, curve_panning_, curve_pan_mouse_,
                            curve_pan_start_, curve_pan_end_);
        if (curve_scrubbing_) {
            SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
                lite_shot_time_ = curve_scrub_origin_;
                curve_scrubbing_ = false;
                scene_sandbox_runtime::clear_anim_scrub();
            } else {
                const double frac = std::clamp(
                    double((io.MousePos.x - time_left_px) / std::max(1.f, time_right_px - time_left_px)),
                    0.0, 1.0);
                const double t_s = std::clamp(frame_start + view_span * frac, shot_start, std::max(shot_start, shot_end));
                lite_shot_time_ = float(t_s);
                const auto anim_tl = editor_scene_anim_snapshot();
                const double anim_t = anim_tl ? std::clamp(t_s, 0.0, double(anim_tl->duration)) : 0.0;
                if (anim_tl)
                    scene_sandbox_runtime::set_anim_scrub(anim_t);
                if (IsMouseReleased(ImGuiMouseButton_Left) || !IsMouseDown(ImGuiMouseButton_Left)) {
                    curve_scrubbing_ = false;
                    lite_shot_playhead_ = state.playhead;
                    if (anim_tl) {
                        scene_sandbox_runtime::clear_anim_scrub();
                        CameraPose p{};
                        p[0] = 1;
                        p[1] = anim_t;
                        editor_enqueue(EditorAction::SceneAnimTimeline, 0, &p);
                    }
                    if (!state.stage && state.ready && !state.busy && !locked && !state.playing &&
                        !state.attach_preview)
                        editor_enqueue(EditorAction::SeekShot, t_s);
                }
            }
        }
        kara_draw_playhead(dl, L, playhead_x, plot_min.x, plot_max.x);
    }

    kara_draw_side_resizer(dl, L, d);
    bool preview_fitted = false;
    kara_draw_curve_preview(dl, L, d, shot_start, shot_start + shot_span, curve_view_start_,
                            curve_view_end_, double(lite_shot_time_), cam_key_times, showing, preview_fitted);
    if (preview_fitted)
        frame_all();

    int ease_target = -1;
    if (shown_selected && shown_graph->graph_keys().size() > 1)
        ease_target = state.selected_camera + 1 < shown_graph->graph_keys().size()
                          ? int(state.selected_camera) : int(state.selected_camera) - 1;
    const bool ease_ok = editable && ease_target >= 0 && !curve_editing() && !right_cancelled && !ease_drag.active;
    const bool dragging_target = ease_drag.active && ease_drag.segment == ease_target;
    const std::uint32_t target_word =
        dragging_target ? camera_ease_word(ease_drag.handles[0], ease_drag.handles[1],
                                           ease_drag.handles[2], ease_drag.handles[3])
                        : (ease_target >= 0 ? ease_word(*shown_graph, std::size_t(ease_target)) : 0u);
    const int cur_ease = ease_target >= 0 ? ease_choice(target_word) : -1;
    KaraCurveBottomArgs bargs;
    bargs.cam_idx = shown_selected ? int(state.selected_camera) : -1;
    bargs.cam_count = int(state.camera_count);
    bargs.can_step_cam = can_select && state.camera_count > 0;
    bargs.can_seek = state.ready && !state.busy && !locked && !state.playing && !state.attach_preview && matching;
    bargs.ease_ok = ease_ok;
    bargs.ease_has_auto = true;
    bargs.ease_auto_active = (ease_target >= 0 && target_word == 0u && !dragging_target);
    bargs.ease_current = cur_ease;
    bargs.ease_custom = (cur_ease < 0 && ease_target >= 0 && (target_word || dragging_target));
    bargs.can_undo = can_select && ((list.flags & 1u) != 0);
    bargs.can_redo = can_select && ((list.flags & 2u) != 0);
    bargs.playing = pg.is_playing;
    bargs.can_play = state.stage ? pg.can_stage_play : pg.can_replay_play;
    bargs.can_stop = state.stage ? pg.can_stage_play : pg.can_stop_replay;
    bargs.stage_loop_on = targs.loop_on;
    bargs.stage_loop_ok = targs.can_loop;
    const auto bact = kara_draw_curve_bottom(dl, L, d, state, bargs, curve_ease_rects_, &curve_ease_auto_rect_);
    if (bact.step_cam < 0)
        d.send(EditorAction::PreviousView);
    else if (bact.step_cam > 0)
        d.send(EditorAction::NextView);
    if (bact.seek_here)
        d.send(EditorAction::SeekShot, lite_shot_time_);
    if (bact.ease_clear && ease_ok)
        send_ease(unsigned(ease_target), 0u);
    if (bact.ease_click >= 0 && ease_ok)
        send_ease(unsigned(ease_target), kCameraEasePreset | unsigned(bact.ease_click));
    if (bact.undo_click)
        send_curve_undo_redo(list.revision, false);
    if (bact.redo_click)
        send_curve_undo_redo(list.revision, true);
    if (bact.play_click)
        toggle_play();
    if (bact.loop_toggle && targs.can_loop)
        send_stage_loop(d, !targs.loop_on);

    curve_ease_key_live_ = kara_is_dock_hot() && !io.WantTextInput && ease_ok;
    if (const int f9 = poll_curve_f9_ease(curve_ease_key_live_); f9 >= 0) {
        if (f9 == 3) {
            if (target_word != 0u)
                send_ease(unsigned(ease_target), 0u);
        } else if (cur_ease != f9) {
            send_ease(unsigned(ease_target), kCameraEasePreset | unsigned(f9));
        }
    }

    // Stream live preview at 10 Hz while dragging a key value.
    if (editable && curve_editing() && curve_preview_token_ && GetTime() - curve_preview_sent_at_ >= 0.1) {
        CameraPose req = curve_preview_anchor_;
        req[1] = position_graph_axis_;
        req[2] = position_graph_draft_;
        if (editor_enqueue(EditorAction::PreviewCameraCurveValue, position_graph_index_, &req))
            curve_preview_sent_at_ = GetTime();
    }
    k::EndRegion();
}

void OverlayPanel::draw_curve_anim_workspace(const EditorSnapshot& state,
                                             const EditorCameraList& list) {
    using namespace ImGui;
    namespace k = rail_kit;
    namespace t = rail_theme;
    const float s = panel_scale;
    auto& io = GetIO();
    auto& d = *rail_design_;
    const bool bone_mode = curve_source_ == 2;
    const bool face = curve_source_ == 3;
    auto& sc = curve_sculpt_ui();
    const auto timeline = editor_scene_anim_snapshot();
    const auto layers_snap = editor_anim_layers_snapshot();
    const auto scene = editor_scene_sandbox_snapshot();
    const std::uint32_t uid = curve_anim_uid_;
    const scene_sandbox::Item* item = scene ? scene->find(uid) : nullptr;
    const bool locked = editor_recording_locks_cameras(editor_recording_status().state);
    const bool editable = (timeline || layers_snap) && item && state.ready && !state.busy && state.paused &&
                          !state.playing && !state.attach_preview && !state.blender_exporting && !locked;
    const bool can_select = state.ready && !state.busy && state.paused && !state.playing &&
                            !state.attach_preview && state.owner == EditorOwner::Panel && !locked;
    const auto o = GetWindowPos();
    auto* dl = GetWindowDrawList();
    const double clock = GetTime();
    for (auto& rect : curve_ease_rects_)
        rect = ImVec4();
    curve_anim_plot_rect_ = curve_fit_rect_ = ImVec4();
    curve_value_pill_[0] = '\0';
    const bool was_dragging = curve_anim_drag_.active || curve_bezier_drag_.active || curve_anim_scrubbing_;

    // ---- Drop 7A (C5-4): Bone Mode with Continuous Euler Unwrap, Direct Editing & Live SO(3) Sculpting ----
    if (bone_mode) {
        const anim_layers::Layer* active_layer =
            (layers_snap && uid) ? layers_snap->active_layer(uid) : nullptr;
        const bool base_has_poses = timeline && timeline->has_poses(uid);
        const bool use_layer_keys =
            active_layer && (!active_layer->pose_keys.empty() || !base_has_poses);
        const std::uint32_t active_layer_id = use_layer_keys ? active_layer->layer_id : 0u;
        const bool bone_editable = editable && !(use_layer_keys && active_layer->locked);
        const std::uint32_t cur_seq = use_layer_keys ? (layers_snap ? layers_snap->sequence : 0u)
                                                     : (timeline ? timeline->sequence : 0u);
        if (sc.bone_hold_active &&
            (sc.bone_hold_uid != uid || sc.bone_hold_layer_id != active_layer_id ||
             cur_seq != sc.bone_hold_seq || clock > sc.bone_hold_until)) {
            sc.bone_hold_active = false;
        }
        struct BonePoseRef {
            double time = 0.0;
            const rig::Pose* pose = nullptr;
            anim::Easing easing = anim::Easing::Smooth;
            std::uint32_t key_id = 0;
            int base_idx = -1;
        };
        std::vector<BonePoseRef> pose_refs;
        if (use_layer_keys) {
            for (const auto& pk : active_layer->pose_keys)
                pose_refs.push_back({pk.time, &pk.pose,
                                     anim::Easing(std::min<unsigned>(pk.easing, 2u)), pk.key_id, -1});
        } else if (timeline) {
            for (std::size_t i = 0; i < timeline->poses.size(); ++i)
                if (timeline->poses[i].uid == uid)
                    pose_refs.push_back({double(timeline->poses[i].time), &timeline->poses[i].pose,
                                         timeline->poses[i].easing, 0u, int(i)});
        }
        std::sort(pose_refs.begin(), pose_refs.end(),
                  [](const BonePoseRef& a, const BonePoseRef& b) { return a.time < b.time; });
        const auto rig_info = uid ? scene_sandbox_runtime::rig_info(uid) : nullptr;
        auto bone_name_of = [&](std::uint32_t bkey) -> std::string {
            if (rig_info) {
                for (const std::string& nm : rig_info->names)
                    if (rig::bone_key(nm) == bkey)
                        return nm;
            }
            char buf[24];
            std::snprintf(buf, sizeof(buf), "Bone %04X", unsigned(bkey & 0xFFFFu));
            return buf;
        };
        std::vector<std::uint32_t> bone_keys;
        for (const auto& pr : pose_refs) {
            for (const auto& ov : pr.pose->bones) {
                if (std::find(bone_keys.begin(), bone_keys.end(), ov.key) == bone_keys.end())
                    bone_keys.push_back(ov.key);
            }
        }
        if (sc.bone_uid != uid) {
            sc.bone_uid = uid;
            sc.bone_key = bone_keys.empty() ? 0u : bone_keys.front();
            sc.bone_sel_key = pose_refs.empty() ? -1 : 0;
            sc.bone_drag_active = false;
            sc.bone_hold_active = false;
        }
        if (!bone_keys.empty() &&
            std::find(bone_keys.begin(), bone_keys.end(), sc.bone_key) == bone_keys.end()) {
            sc.bone_key = bone_keys.front();
        }
        if (sc.bone_sel_key >= int(pose_refs.size()))
            sc.bone_sel_key = int(pose_refs.size()) - 1;
        if (sc.bone_drag_active &&
            (!bone_editable || sc.bone_drag_key_idx < 0 ||
             sc.bone_drag_key_idx >= int(pose_refs.size()))) {
            sc.bone_drag_active = false;
        }

        const KaraCurveLayout L = compute_kara_curve_layout(
            o, s, std::max(720.f, GetWindowWidth() / s), std::max(260.f, GetWindowHeight() / s),
            d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true, sc.active);
        k::BeginRegion(o, L.win_w);
        draw_dock_modes();

        const double duration =
            timeline ? std::max(0.1, double(std::max(timeline->duration, 0.1f))) : 6.0;
        const auto anim_now = scene_sandbox_runtime::anim_clock();
        const double now =
            timeline && anim_now.running ? anim_now.time : timeline ? double(timeline->playhead) : 0.0;
        double& view_t0 = curve_anim_time_view_[0];
        double& view_t1 = curve_anim_time_view_[1];
        if (curve_anim_time_full_ || !(view_t1 > view_t0)) {
            view_t0 = 0.0;
            view_t1 = duration;
            curve_anim_scroll_follow_.reset();
        } else {
            const double span = std::min(view_t1 - view_t0, duration);
            view_t0 = std::clamp(view_t0, 0.0, duration - span);
            view_t1 = view_t0 + span;
            if (!curve_anim_panning_ && !curve_anim_scrubbing_ && d.curve_bar_drag == 0)
                curve_anim_scroll_follow_.update(anim_now.playing, now, duration, view_t0, view_t1);
        }
        const double t0 = view_t0, view_span = std::max(1e-6, view_t1 - view_t0);

        auto ref_matches_hold = [&](const BonePoseRef& pr) {
            if (!sc.bone_hold_active || sc.bone_hold_bone_key != sc.bone_key)
                return false;
            return use_layer_keys ? (pr.key_id != 0 && pr.key_id == sc.bone_hold_key_id)
                                  : (pr.base_idx >= 0 && pr.base_idx == sc.bone_hold_base_idx);
        };
        std::vector<double> key_times;
        std::vector<std::array<float, 3>> key_eulers;
        std::vector<curve_sculpt::QuatSample> key_quats;
        key_times.reserve(pose_refs.size());
        key_eulers.reserve(pose_refs.size());
        key_quats.reserve(pose_refs.size());
        for (std::size_t ki = 0; ki < pose_refs.size(); ++ki) {
            const auto& pr = pose_refs[ki];
            const rig::BoneAngles* ang = sc.bone_key ? pr.pose->find(sc.bone_key) : nullptr;
            std::array<float, 3> eu{ang ? ang->pitch : 0.f, ang ? ang->yaw : 0.f,
                                    ang ? ang->roll : 0.f};
            double kt = pr.time;
            if (sc.bone_drag_active && sc.bone_drag_key_idx == int(ki)) {
                eu = sc.bone_drag_euler;
                kt = sc.bone_drag_time;
            } else if (ref_matches_hold(pr)) {
                eu = sc.bone_hold_euler;
                if (sc.bone_hold_retime)
                    kt = sc.bone_hold_time;
            }
            key_times.push_back(kt);
            key_eulers.push_back(eu);
            key_quats.push_back({kt, anim_layers::euler_deg_to_quat(eu[0], eu[1], eu[2])});
        }
        curve_sculpt::unwrap_euler_deg(key_eulers);

        auto send_bone_angle = [&](int ref_idx, std::array<float, 3> euler) -> bool {
            if (!bone_editable || !sc.bone_key || ref_idx < 0 || ref_idx >= int(pose_refs.size()))
                return false;
            const auto& pr = pose_refs[std::size_t(ref_idx)];
            const double target_ref = use_layer_keys ? double(pr.key_id) : double(pr.base_idx);
            if (!use_layer_keys && pr.base_idx < 0)
                return false;
            CameraPose p{double(kAnimLayerOpSetPoseKeyBone), double(active_layer_id), target_ref,
                         double(sc.bone_key), double(euler[0]), double(euler[1]), double(euler[2])};
            if (!d.send(EditorAction::SceneAnimLayer, double(uid), &p))
                return false;
            sc.bone_hold_active = true;
            sc.bone_hold_uid = uid;
            sc.bone_hold_layer_id = active_layer_id;
            sc.bone_hold_key_id = pr.key_id;
            sc.bone_hold_base_idx = pr.base_idx;
            sc.bone_hold_bone_key = sc.bone_key;
            sc.bone_hold_euler = euler;
            sc.bone_hold_time = pr.time;
            sc.bone_hold_retime = false;
            sc.bone_hold_seq = cur_seq;
            sc.bone_hold_until = clock + 0.5;
            return true;
        };
        auto send_bone_retime = [&](int ref_idx, double new_time) -> bool {
            if (!bone_editable || ref_idx < 0 || ref_idx >= int(pose_refs.size()))
                return false;
            const auto& pr = pose_refs[std::size_t(ref_idx)];
            const double clamped_t =
                std::round(std::clamp(new_time, 0.0, double(anim::kDurationMax)) * 10000.0) / 10000.0;
            bool ok = false;
            if (use_layer_keys) {
                CameraPose p{double(kAnimLayerOpRetimePoseKey), double(active_layer_id),
                             double(pr.key_id), clamped_t, 0.0, 0.0, 0.0};
                ok = d.send(EditorAction::SceneAnimLayer, double(uid), &p);
            } else if (pr.base_idx >= 0) {
                ok = d.send_pose(EditorAction::SceneAnimPoseKey, double(pr.base_idx),
                                 {1.0, clamped_t});
            }
            if (ok) {
                if (!sc.bone_hold_active) {
                    sc.bone_hold_active = true;
                    sc.bone_hold_uid = uid;
                    sc.bone_hold_layer_id = active_layer_id;
                    sc.bone_hold_key_id = pr.key_id;
                    sc.bone_hold_base_idx = pr.base_idx;
                    sc.bone_hold_bone_key = sc.bone_key;
                    sc.bone_hold_euler = key_eulers[std::size_t(ref_idx)];
                    sc.bone_hold_seq = cur_seq;
                }
                sc.bone_hold_time = clamped_t;
                sc.bone_hold_retime = true;
                sc.bone_hold_until = clock + 0.5;
            }
            return ok;
        };
        auto send_bone_easing = [&](int ref_idx, anim::Easing easing) {
            if (!bone_editable || ref_idx < 0 || ref_idx >= int(pose_refs.size()))
                return;
            const auto& pr = pose_refs[std::size_t(ref_idx)];
            if (pr.easing == easing)
                return;
            if (use_layer_keys) {
                CameraPose p{double(kAnimLayerOpSetPoseKeyEasing), double(active_layer_id),
                             double(pr.key_id), double(int(easing)), 0.0, 0.0, 0.0};
                d.send(EditorAction::SceneAnimLayer, double(uid), &p);
            } else if (pr.base_idx >= 0) {
                d.send_pose(EditorAction::SceneAnimPoseKey, double(pr.base_idx),
                            {2.0, double(int(easing))});
            }
        };
        auto select_bone_key = [&](int pos) {
            if (pos < 0 || pos >= int(pose_refs.size()))
                return;
            sc.bone_sel_key = pos;
            lite_shot_time_ = float(key_times[std::size_t(pos)]);
        };

        const bool can_anim_play = timeline != nullptr && state.ready && !state.busy && !locked &&
                                   !state.playing && !state.attach_preview;
        auto toggle_bone_play = [&] {
            if (!can_anim_play)
                return;
            if (anim_now.playing) {
                scene_sandbox_runtime::set_anim_playing(false);
                send_anim_playhead(d, std::clamp(anim_now.time, 0.0, duration));
            } else {
                if (state.camera_count > 0)
                    editor_set_anim_camera_lock(true);
                if (now >= anim::playback_end(*timeline) - 1e-3)
                    send_anim_playhead(d, 0.0);
                scene_sandbox_runtime::set_anim_playing(true);
            }
        };
        const bool bone_space_ok =
            can_anim_play && !sc.bone_drag_active && !curve_anim_scrubbing_;
        if (poll_overlay_space(state, GetID("##curve-bone-space"), bone_space_ok))
            toggle_bone_play();

        const char* item_name = item && item->name[0] ? item->name : "Character";
        char line2[64];
        if (use_layer_keys)
            std::snprintf(line2, sizeof(line2), "%s \xC2\xB7 %zu key%s",
                          active_layer->name.empty() ? "Layer" : active_layer->name.c_str(),
                          pose_refs.size(), pose_refs.size() == 1 ? "" : "s");
        else
            std::snprintf(line2, sizeof(line2), "Base \xC2\xB7 %zu key%s",
                          pose_refs.size(), pose_refs.size() == 1 ? "" : "s");

        KaraCurveTopArgs targs;
        targs.cur_time = now;
        targs.tot_time = duration;
        targs.line2 = line2;
        targs.playing = anim_now.playing;
        targs.can_play = can_anim_play;
        targs.can_step = editable && !pose_refs.empty();
        targs.loop_on = timeline != nullptr && timeline->loop;
        targs.can_loop = timeline != nullptr && state.ready && !state.busy && !locked && !state.playing;
        targs.can_fit = !pose_refs.empty();
        bool src_changed = false;
        const auto tact = kara_draw_curve_top(
            dl, L, d, state, targs, curve_sources_mask_, curve_source_, curve_normalize_,
            curve_fullscreen_, curve_source_rect_, curve_normalize_rect_, curve_fit_rect_,
            curve_frame_all_rect_, curve_fullscreen_rect_, nullptr, src_changed);
        if (src_changed) {
            cancel_position_graph();
            ClearActiveID();
            sc.bone_drag_active = false;
        }
        if (tact.fit_clicked)
            curve_anim_time_full_ = true;
        if (tact.transport_click == 0 && !pose_refs.empty())
            select_bone_key(0);
        else if (tact.transport_click == 1 && !pose_refs.empty())
            select_bone_key(std::max(0, sc.bone_sel_key - 1));
        else if (tact.transport_click == 2)
            toggle_bone_play();
        else if (tact.transport_click == 3 && !pose_refs.empty())
            select_bone_key(std::min(int(pose_refs.size()) - 1, sc.bone_sel_key + 1));
        else if (tact.transport_click == 4 && !pose_refs.empty())
            select_bone_key(int(pose_refs.size()) - 1);
        else if (tact.transport_click == 5 && targs.can_loop)
            send_stage_loop(d, !targs.loop_on);

        const bool bone_scrub_ok_top = timeline && !state.playing && !state.attach_preview &&
                                       !locked && !sc.bone_drag_active;
        const auto rres = kara_draw_curve_ruler(dl, L, t0, t0 + view_span, 0.0, duration,
                                                bone_scrub_ok_top);
        if (rres.double_clicked) {
            if (curve_anim_scrubbing_) {
                curve_anim_scrubbing_ = false;
                scene_sandbox_runtime::clear_anim_scrub();
            }
            curve_anim_time_full_ = true;
        } else if (rres.start_scrub) {
            curve_anim_scrubbing_ = true;
            if (scene_sandbox_runtime::anim_clock().playing)
                scene_sandbox_runtime::set_anim_playing(false);
        }
        {
            const int clicked = kara_draw_curve_cams(dl, L, d, item_name, false, key_times,
                                                     sc.bone_sel_key, t0, t0 + view_span,
                                                     !pose_refs.empty());
            if (clicked >= 0)
                select_bone_key(clicked);
        }

        // Sculpt strip (when active) - auto-frames directly over actual pose keyframes.
        if (sc.active) {
            const double klo = key_times.empty() ? 0.0 : key_times.front();
            const double khi = key_times.empty() ? duration : key_times.back();
            const std::uint64_t bsig = 0x2000000000000000ULL ^ (std::uint64_t(uid) << 24) ^
                                       (std::uint64_t(active_layer_id) << 8) ^
                                       std::uint64_t(sc.bone_key & 0xFFu);
            ensure_sculpt_window(sc, 0.0, duration, klo, khi, bsig);
            const auto sres = kara_draw_sculpt_bar(
                dl, L, sc, bone_editable && sc.bone_key != 0 && pose_refs.size() >= 2);
            if (sres.apply_clicked) {
                send_curve_sculpt_action(d, kCurveSculptTargetBone, uid, active_layer_id,
                                         std::uint32_t(sc.bone_axis), sc.bone_key, sc);
                sc.active = false;
            }
        }

        dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot),
                    t::U32(t::border_default), s);

        // Left gutter: Bone dropdown + Pitch / Yaw / Roll axis rows with inline editable DragScalar.
        static constexpr const char* kAxisLbl[3]{"Pitch", "Yaw", "Roll"};
        {
            const float gx = L.left_x, gw = L.gutter_w - 30.f;
            const float drop_y = L.graph_y + 8.f;
            const ImVec2 d0 = L.pt(gx, drop_y), d1 = L.pt(gx + gw, drop_y + 24.f);
            ImGui::SetCursorScreenPos(d0);
            const bool bclk = ImGui::InvisibleButton("##kara-bone-pick", ImVec2(gw * s, 24.f * s));
            const bool bhov = ImGui::IsItemHovered();
            const bool bopen = ImGui::IsPopupOpen("##kara-bone-pick-pop");
            dl->AddRectFilled(d0, d1, t::U32(bhov || bopen ? t::button_default : t::bg_field), 4.f * s);
            dl->AddRect(d0, d1, t::U32(bhov || bopen ? t::text_muted : t::border_default), 4.f * s, 0, s);
            const std::string bname = sc.bone_key ? bone_name_of(sc.bone_key) : std::string("No keyed bone");
            const std::string bfit = k::FitText(bname, gw - 22.f, k::Role::Small, "\xE2\x80\xA6");
            k::PaintText(dl, k::Role::Small, bfit.c_str(), L.pt(gx + 7.f, drop_y + 5.5f), 13.f,
                         t::U32(sc.bone_key ? t::text_primary : t::text_dim));
            const float chx = d1.x - 9.f * s, chy = (d0.y + d1.y) * 0.5f;
            const ImVec2 ch[3]{ImVec2(chx - 2.6f * s, chy - 1.2f * s), ImVec2(chx, chy + 1.6f * s),
                               ImVec2(chx + 2.6f * s, chy - 1.2f * s)};
            dl->AddPolyline(ch, 3, t::U32(bhov || bopen ? t::text_primary : t::text_muted),
                            ImDrawFlags_None, 1.2f * s);
            if (bhov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (bclk && !bone_keys.empty())
                ImGui::OpenPopup("##kara-bone-pick-pop");
            if (k::BeginPopupMenu("##kara-bone-pick-pop")) {
                for (std::uint32_t bk : bone_keys) {
                    const std::string nm = bone_name_of(bk);
                    if (ImGui::MenuItem(nm.c_str(), nullptr, bk == sc.bone_key)) {
                        sc.bone_key = bk;
                        sc.bone_drag_active = false;
                        sc.bone_hold_active = false;
                    }
                }
                k::EndPopupMenu();
            }

            const ImVec4 kAxisCol[3]{t::curve_x, t::curve_y, t::curve_z};
            const float axis_step = sc.active ? 22.f : 26.f;
            const float lbl_w = 54.f;
            for (int ai = 0; ai < 3; ++ai) {
                const float ay = L.graph_y + 38.f + float(ai) * axis_step;
                const bool is_act = (sc.bone_axis == ai);
                const bool dimmed = d.curve_solo && !is_act;
                if (is_act)
                    dl->AddRectFilled(L.pt(gx, ay), L.pt(gx + gw, ay + axis_step - 3.f),
                                      rail_theme::U32(28, 28, 33, 180), 3.f * s);
                ImGui::SetCursorScreenPos(L.pt(gx, ay));
                char aid[32];
                std::snprintf(aid, sizeof(aid), "##kara-baxis-%d", ai);
                const float btn_w = (is_act && sc.bone_sel_key >= 0 && sc.bone_key != 0) ? lbl_w : gw;
                const bool clk = ImGui::InvisibleButton(aid, ImVec2(btn_w * s, (axis_step - 2.f) * s));
                const bool ahov = ImGui::IsItemHovered();
                ImVec4 col = kAxisCol[ai];
                col.w = dimmed ? 0.35f : 1.0f;
                dl->AddCircleFilled(L.pt(gx + 7.f, ay + (axis_step - 3.f) * 0.5f), 3.f * s,
                                    t::U32(col));
                k::PaintText(dl, is_act ? k::Role::BodyMedium : k::Role::Body, kAxisLbl[ai],
                             L.pt(gx + 16.f, ay + 2.5f), 14.f,
                             t::U32(is_act || ahov ? t::text_primary : t::text_hover));
                if (sc.bone_sel_key >= 0 && std::size_t(sc.bone_sel_key) < key_eulers.size()) {
                    const double cur_deg =
                        double(key_eulers[std::size_t(sc.bone_sel_key)][std::size_t(ai)]);
                    if (is_act && sc.bone_key != 0) {
                        auto& n = d.number("##curve-bone-value", cur_deg);
                        const bool val_off = !bone_editable || sc.bone_drag_active;
                        BeginDisabled(val_off);
                        SetCursorScreenPos(L.pt(gx + lbl_w, ay + 1.f));
                        SetNextItemWidth((gw - lbl_w - 2.f) * s);
                        {
                            ScopedInlineDragStyle drag_style(
                                s, ImVec4(0.92f, 0.92f, 0.95f, 1.f), 2.f);
                            const double lo_lim = -180.0, hi_lim = 180.0;
                            DragScalar("##curve-bone-value", ImGuiDataType_Double, &n.value, 0.5f,
                                       &lo_lim, &hi_lim, "%.1f\xC2\xB0",
                                       ImGuiSliderFlags_AlwaysClamp);
                            n.active = IsItemActive();
                            if (IsItemDeactivatedAfterEdit() && !val_off && std::isfinite(n.value) &&
                                std::abs(n.value - cur_deg) > 1e-4) {
                                std::array<float, 3> eu = key_eulers[std::size_t(sc.bone_sel_key)];
                                eu[std::size_t(ai)] = float(std::clamp(n.value, -180.0, 180.0));
                                if (send_bone_angle(sc.bone_sel_key, eu))
                                    n.pending_until = clock + 0.5;
                            }
                        }
                        EndDisabled();
                    } else {
                        char vbuf[24];
                        std::snprintf(vbuf, sizeof(vbuf), "%.1f\xC2\xB0", cur_deg);
                        const float vw = k::TextWidth(vbuf, k::Role::Small);
                        k::PaintText(dl, k::Role::Small, vbuf, L.pt(gx + gw - vw - 4.f, ay + 3.5f),
                                     12.f, t::U32(dimmed ? t::text_dim : t::text_hover));
                    }
                }
                if (clk) {
                    if (is_act)
                        d.curve_solo = !d.curve_solo;
                    else {
                        sc.bone_axis = ai;
                        d.curve_solo = false;
                    }
                }
            }
        }

        // Plot box
        const ImVec2 box0 = L.pt(L.track_x, L.graph_y), box1 = L.pt(L.track_end, L.graph_bot);
        const ImVec2 a(box0.x, box0.y + 10.f * s), b(box1.x, box1.y - 10.f * s);
        curve_anim_plot_rect_ = ImVec4(a.x, a.y, b.x, b.y);
        dl->AddRectFilled(box0, box1, rail_theme::U32(15, 16, 18, 255));
        const float time_left = L.pt(L.time_left, 0.f).x, time_right = L.pt(L.time_right, 0.f).x;
        auto time_x = [&](double time) {
            return time_left + float((time - t0) / view_span) * (time_right - time_left);
        };

        // Sample dense SO(3) SLERP track honoring each key's easing + continuous Euler unwrap!
        const int dense_n = std::clamp(int((time_right - time_left) / (3.f * s)), 48, 320);
        std::vector<double> dtimes;
        dtimes.reserve(std::size_t(dense_n + 1));
        for (int i = 0; i <= dense_n; ++i)
            dtimes.push_back(t0 + view_span * double(i) / double(dense_n));
        // Build time-sorted order for sampling so live dragged retimes interpolate accurately.
        std::vector<std::size_t> sort_ord(pose_refs.size());
        for (std::size_t i = 0; i < pose_refs.size(); ++i)
            sort_ord[i] = i;
        std::sort(sort_ord.begin(), sort_ord.end(),
                  [&](std::size_t lhs, std::size_t rhs) { return key_times[lhs] < key_times[rhs]; });
        auto sample_quat_at = [&](double ts) {
            if (sort_ord.empty())
                return rig::Quat{0.f, 0.f, 0.f, 1.f};
            if (sort_ord.size() == 1 || ts <= key_quats[sort_ord.front()].time)
                return key_quats[sort_ord.front()].q;
            if (ts >= key_quats[sort_ord.back()].time)
                return key_quats[sort_ord.back()].q;
            for (std::size_t si = 0; si + 1 < sort_ord.size(); ++si) {
                const std::size_t i0 = sort_ord[si], i1 = sort_ord[si + 1];
                if (ts >= key_quats[i0].time && ts <= key_quats[i1].time) {
                    const anim::Easing e = pose_refs[i0].easing;
                    if (e == anim::Easing::Step)
                        return ts >= key_quats[i1].time - 1e-6 ? key_quats[i1].q : key_quats[i0].q;
                    const double span_k = std::max(1e-9, key_quats[i1].time - key_quats[i0].time);
                    const float u = float(std::clamp((ts - key_quats[i0].time) / span_k, 0.0, 1.0));
                    const float w = (e == anim::Easing::Linear) ? u : (u * u * (3.f - 2.f * u));
                    return anim_layers::quat_slerp(key_quats[i0].q, key_quats[i1].q, w);
                }
            }
            return key_quats[sort_ord.back()].q;
        };
        std::vector<curve_sculpt::QuatSample> dense_quats;
        std::vector<std::array<float, 3>> dense_eulers;
        if (!key_quats.empty()) {
            dense_quats.reserve(dtimes.size());
            dense_eulers.reserve(dtimes.size());
            for (double ts : dtimes) {
                const rig::Quat q = sample_quat_at(ts);
                dense_quats.push_back({ts, q});
                float p = 0.f, yv = 0.f, r = 0.f;
                anim_layers::quat_to_euler_deg(q, p, yv, r);
                dense_eulers.push_back({p, yv, r});
            }
            curve_sculpt::unwrap_euler_deg(dense_eulers);
            if (!key_eulers.empty()) {
                const std::size_t first_ord = sort_ord.front();
                const double t_ref = key_quats[first_ord].time;
                std::size_t best_i = 0;
                double best_dt = 1e9;
                for (std::size_t i = 0; i < dtimes.size(); ++i) {
                    const double dt = std::abs(dtimes[i] - t_ref);
                    if (dt < best_dt) {
                        best_dt = dt;
                        best_i = i;
                    }
                }
                for (int ax = 0; ax < 3; ++ax) {
                    const float shift =
                        std::round((key_eulers[first_ord][std::size_t(ax)] -
                                    dense_eulers[best_i][std::size_t(ax)]) / 360.f) * 360.f;
                    if (std::abs(shift) > 1.f)
                        for (auto& e : dense_eulers)
                            e[std::size_t(ax)] += shift;
                }
            }
        }

        // Compute live 60 fps sculpted SO(3) preview when Sculpt is active!
        std::vector<std::array<float, 3>> sculpt_eulers;
        std::vector<std::size_t> rdp_kept;
        if (sc.active && dense_quats.size() >= 2) {
            const float param = sc.filter == curve_sculpt::FilterKind::GeodesicRdp ? sc.rdp_tol_deg
                                                                                    : sc.strength;
            const auto filt_q = curve_sculpt::apply_quat_filter(
                dense_quats, sc.filter, sc.win, param, now, 1337u, &rdp_kept);
            sculpt_eulers.reserve(filt_q.size());
            for (const auto& qs : filt_q) {
                float p = 0.f, yv = 0.f, r = 0.f;
                anim_layers::quat_to_euler_deg(qs.q, p, yv, r);
                sculpt_eulers.push_back({p, yv, r});
            }
            curve_sculpt::unwrap_euler_deg(sculpt_eulers);
            if (!dense_eulers.empty() && !sculpt_eulers.empty()) {
                for (int ax = 0; ax < 3; ++ax) {
                    const float shift =
                        std::round((dense_eulers[0][std::size_t(ax)] - sculpt_eulers[0][std::size_t(ax)]) / 360.f) *
                        360.f;
                    if (std::abs(shift) > 1.f)
                        for (auto& e : sculpt_eulers)
                            e[std::size_t(ax)] += shift;
                }
            }
        }

        // Y-axis range across all 3 axes (or solo active axis).
        double low = 1e300, high = -1e300;
        auto include_val = [&](float v) {
            low = std::min(low, double(v));
            high = std::max(high, double(v));
        };
        for (const auto& e : dense_eulers)
            for (int ax = 0; ax < 3; ++ax)
                if (!d.curve_solo || ax == sc.bone_axis)
                    include_val(e[std::size_t(ax)]);
        for (const auto& e : key_eulers)
            for (int ax = 0; ax < 3; ++ax)
                if (!d.curve_solo || ax == sc.bone_axis)
                    include_val(e[std::size_t(ax)]);
        if (low > high) {
            low = -45.0;
            high = 45.0;
        }
        const anim::CurveRange raw_r = anim::curve_range(low, high, 15.0);
        const double pad = (raw_r.high - raw_r.low) * 0.14;
        const anim::CurveRange range{raw_r.low - pad, raw_r.high + pad};
        auto value_y = [&](double v) {
            return b.y - float(anim::curve_normalize(range, v)) * (b.y - a.y);
        };

        kara_draw_curve_grid(dl, L, box0, box1, a, b, curve_normalize_, range.low, range.high,
                             false, false, value_y);
        for (std::size_t ki = 0; ki < key_times.size(); ++ki) {
            const float kx = time_x(key_times[ki]);
            if (kx >= box0.x && kx <= box1.x)
                dl->AddLine(ImVec2(kx, box0.y), ImVec2(kx, box1.y),
                            int(ki) == sc.bone_sel_key ? rail_theme::U32(58, 58, 64, 255)
                                                       : rail_theme::U32(28, 28, 31, 255),
                            s);
        }

        // Submit Sculpt feather handles & center drag rail BEFORE the plot InvisibleButton!
        const bool feather_busy =
            sc.active && kara_draw_feather_overlay(dl, L, sc, box0, box1, t0, view_span, 0.0,
                                                   duration, time_x);
        SetCursorScreenPos(box0);
        InvisibleButton("##curve-bone-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = !feather_busy && IsItemHovered();

        // Plot original Pitch / Yaw / Roll curves + live dashed Sculpt preview!
        dl->PushClipRect(box0, box1, true);
        const ImVec4 kAxisCol[3]{t::curve_x, t::curve_y, t::curve_z};
        const ImU32 kPreviewCol[3]{rail_theme::U32(255, 150, 156, 240),
                                   rail_theme::U32(180, 245, 130, 240),
                                   rail_theme::U32(140, 200, 255, 240)};
        for (int pass = 0; pass < 2; ++pass) {
            for (int ax = 0; ax < 3; ++ax) {
                const bool is_act = (ax == sc.bone_axis);
                if ((pass == 0 && is_act) || (pass == 1 && !is_act))
                    continue;
                ImVec4 col = kAxisCol[ax];
                col.w = sc.active ? (is_act ? 0.50f : 0.32f)
                                  : (is_act ? 1.0f : (d.curve_solo ? 0.14f : 0.78f));
                if (dense_eulers.size() >= 2) {
                    ClippedPolyline poly{dl, t::U32(col), (is_act ? 1.8f : 1.3f) * s, {}};
                    poly.strip.reserve(dense_eulers.size());
                    for (std::size_t i = 0; i < dense_eulers.size(); ++i)
                        poly.strip.emplace_back(time_x(dtimes[i]),
                                                value_y(double(dense_eulers[i][std::size_t(ax)])));
                    poly.flush();
                }
                if (sc.active && sculpt_eulers.size() >= 2 && (!d.curve_solo || is_act)) {
                    std::vector<ImVec2> ppts;
                    ppts.reserve(sculpt_eulers.size());
                    for (std::size_t i = 0; i < sculpt_eulers.size(); ++i)
                        ppts.emplace_back(time_x(dtimes[i]),
                                          value_y(double(sculpt_eulers[i][std::size_t(ax)])));
                    kara_draw_dashed_polyline(dl, ppts, kPreviewCol[ax],
                                              (is_act ? 2.2f : 1.5f) * s, 6.f * s, 4.f * s);
                }
            }
        }
        // Subtle clickable sibling-axis dots + active-axis key dots.
        int bhit = -1;
        int bsib_hit = -1;
        int bsib_axis = sc.bone_axis;
        if (!d.curve_solo) {
            for (int ax = 0; ax < 3; ++ax) {
                if (ax == sc.bone_axis)
                    continue;
                const ImU32 scol = t::U32(ImVec4(kAxisCol[ax].x, kAxisCol[ax].y, kAxisCol[ax].z, 0.85f));
                for (std::size_t ki = 0; ki < key_eulers.size(); ++ki) {
                    const float kx = time_x(key_times[ki]);
                    const float py = value_y(double(key_eulers[ki][std::size_t(ax)]));
                    if (py < a.y - 4.f * s || py > b.y + 4.f * s)
                        continue;
                    const ImVec2 sp(kx, std::clamp(py, a.y + 2.f * s, b.y - 2.f * s));
                    dl->AddCircleFilled(sp, 3.1f * s, scol, 14);
                    dl->AddCircle(sp, 3.1f * s, rail_theme::U32(15, 16, 18, 220), 14, 1.1f * s);
                    if (hovered && sp.x >= a.x - 4.f * s && sp.x <= b.x + 4.f * s &&
                        std::hypot(io.MousePos.x - sp.x, io.MousePos.y - sp.y) < 7.5f * s) {
                        bsib_hit = int(ki);
                        bsib_axis = ax;
                    }
                }
            }
        }
        for (std::size_t ki = 0; ki < key_eulers.size(); ++ki) {
            const float kx = time_x(key_times[ki]);
            const float ky = std::clamp(value_y(double(key_eulers[ki][std::size_t(sc.bone_axis)])),
                                        a.y + 2.f * s, b.y - 2.f * s);
            const bool chosen = int(ki) == sc.bone_sel_key ||
                                (sc.bone_drag_active && sc.bone_drag_key_idx == int(ki));
            const ImU32 fill = chosen ? rail_theme::U32(255, 255, 255, 255) : t::U32(kAxisCol[sc.bone_axis]);
            const float r = (chosen ? kKeyDotChosen : kKeyDot) * s;
            if (pose_refs[ki].easing == anim::Easing::Step) {
                dl->AddRectFilled(ImVec2(kx - r * .75f, ky - r * .75f),
                                  ImVec2(kx + r * .75f, ky + r * .75f), fill);
                dl->AddRect(ImVec2(kx - r * .75f, ky - r * .75f),
                            ImVec2(kx + r * .75f, ky + r * .75f),
                            rail_theme::U32(15, 16, 18, 255), 0, 0, (chosen ? 2.0f : 1.5f) * s);
            } else {
                key_circle(dl, ImVec2(kx, ky), s, fill, chosen);
            }
            if (hovered && kx >= a.x - 4.f * s && kx <= b.x + 4.f * s &&
                std::hypot(io.MousePos.x - kx, io.MousePos.y - ky) < 8.5f * s)
                bhit = int(ki);
        }
        if (pose_refs.empty() || bone_keys.empty()) {
            const char* msg = pose_refs.empty()
                                  ? "Add Pose keys in Anim to graph bone rotation curves."
                                  : "Rotate a bone on a Pose key to graph Pitch / Yaw / Roll.";
            const ImVec2 sz = CalcTextSize(msg);
            dl->AddText(ImVec2((a.x + b.x - sz.x) * 0.5f, (a.y + b.y - sz.y) * 0.5f),
                        t::U32(t::text_dim), msg);
        }
        dl->PopClipRect();

        if (bhit >= 0 && !sc.bone_drag_active && !curve_anim_scrubbing_) {
            SetMouseCursor(ImGuiMouseCursor_Hand);
            const char* en = pose_refs[std::size_t(bhit)].easing == anim::Easing::Smooth
                                 ? "Easy Ease"
                                 : anim::kEasingLabels[std::size_t(pose_refs[std::size_t(bhit)].easing)];
            char btip[176];
            std::snprintf(btip, sizeof(btip),
                          "%s %.1f\xC2\xB0 at %.2f s (%s)\nDrag up/down: angle; left/right: retime; Alt: both; Shift: snap.",
                          kAxisLbl[sc.bone_axis],
                          double(key_eulers[std::size_t(bhit)][std::size_t(sc.bone_axis)]),
                          key_times[std::size_t(bhit)], en);
            k::ShowTooltip(btip);
        } else if (bsib_hit >= 0 && !sc.bone_drag_active && !curve_anim_scrubbing_) {
            SetMouseCursor(ImGuiMouseCursor_Hand);
            char btip[144];
            std::snprintf(btip, sizeof(btip),
                          "%s %.1f\xC2\xB0 at %.2f s\nClick and drag to edit %s directly.",
                          kAxisLbl[bsib_axis],
                          double(key_eulers[std::size_t(bsib_hit)][std::size_t(bsib_axis)]),
                          key_times[std::size_t(bsib_hit)], kAxisLbl[bsib_axis]);
            k::ShowTooltip(btip);
        }

        const float playhead_x = time_x(std::clamp(now, 0.0, duration));
        const bool bone_on_playhead = bone_scrub_ok_top && playhead_x >= a.x && playhead_x <= b.x &&
                                      std::abs(io.MousePos.x - playhead_x) <= 9.f * s &&
                                      io.MousePos.y >= a.y - 4.f * s && io.MousePos.y <= b.y;
        if (hovered && !sc.bone_drag_active && !curve_anim_scrubbing_) {
            if (bhit < 0 && bsib_hit < 0 && bone_on_playhead)
                SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (IsMouseClicked(ImGuiMouseButton_Left)) {
                if ((bhit >= 0 || bsib_hit >= 0) && sc.bone_key != 0) {
                    const int target_ki = bhit >= 0 ? bhit : bsib_hit;
                    if (bhit < 0)
                        sc.bone_axis = bsib_axis;
                    select_bone_key(target_ki);
                    if (bone_editable) {
                        sc.bone_drag_active = true;
                        sc.bone_drag_moved = false;
                        sc.bone_drag_axis_lock = 0;
                        sc.bone_drag_key_idx = target_ki;
                        sc.bone_drag_layer_id = active_layer_id;
                        sc.bone_drag_key_id = pose_refs[std::size_t(target_ki)].key_id;
                        sc.bone_drag_base_idx = pose_refs[std::size_t(target_ki)].base_idx;
                        sc.bone_drag_orig_euler = sc.bone_drag_euler =
                            key_eulers[std::size_t(target_ki)];
                        sc.bone_drag_orig_time = sc.bone_drag_time =
                            key_times[std::size_t(target_ki)];
                        sc.bone_drag_mouse = io.MousePos;
                    }
                } else if (bone_on_playhead) {
                    curve_anim_scrubbing_ = true;
                    if (scene_sandbox_runtime::anim_clock().playing)
                        scene_sandbox_runtime::set_anim_playing(false);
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
                const double frac = std::clamp(
                    double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)),
                    0.0, 1.0);
                const double ts = std::clamp(t0 + view_span * frac, 0.0, duration);
                scene_sandbox_runtime::set_anim_scrub(ts);
                lite_shot_time_ = float(ts);
                if (IsMouseReleased(ImGuiMouseButton_Left) || !IsMouseDown(ImGuiMouseButton_Left)) {
                    curve_anim_scrubbing_ = false;
                    scene_sandbox_runtime::clear_anim_scrub();
                    send_anim_playhead(d, ts);
                }
            }
        }
        if (sc.bone_drag_active) {
            if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
                sc.bone_drag_active = false;
            } else {
                const ImVec2 delta(io.MousePos.x - sc.bone_drag_mouse.x,
                                   io.MousePos.y - sc.bone_drag_mouse.y);
                if (!sc.bone_drag_moved && std::hypot(delta.x, delta.y) >= 3.f * s) {
                    sc.bone_drag_moved = true;
                    sc.bone_drag_axis_lock =
                        io.KeyAlt ? 0 : (std::abs(delta.y) >= std::abs(delta.x) ? 1 : 2);
                }
                if (sc.bone_drag_moved) {
                    const bool free_2d = io.KeyAlt || sc.bone_drag_axis_lock == 0;
                    const bool edit_ang = free_2d || sc.bone_drag_axis_lock == 1;
                    const bool edit_time = free_2d || sc.bone_drag_axis_lock == 2;
                    sc.bone_drag_euler = sc.bone_drag_orig_euler;
                    if (edit_ang) {
                        double deg = double(sc.bone_drag_orig_euler[std::size_t(sc.bone_axis)]) -
                                     double(delta.y) * (range.high - range.low) /
                                         std::max(1.f, b.y - a.y);
                        deg = std::clamp(std::round(deg * 10.0) / 10.0, -180.0, 180.0);
                        sc.bone_drag_euler[std::size_t(sc.bone_axis)] = float(deg);
                    }
                    double nt = sc.bone_drag_orig_time;
                    if (edit_time) {
                        nt = std::clamp(sc.bone_drag_orig_time +
                                            double(delta.x) * view_span /
                                                std::max(1.f, time_right - time_left),
                                        0.0, double(anim::kDurationMax));
                        if (io.KeyShift) {
                            double best = 8.0 * s, snapped = nt;
                            auto snap = [&](double target) {
                                const double gap = std::abs(time_x(target) - time_x(nt));
                                if (gap < best) {
                                    best = gap;
                                    snapped = target;
                                }
                            };
                            snap(now);
                            for (std::size_t ki = 0; ki < key_times.size(); ++ki)
                                if (int(ki) != sc.bone_drag_key_idx)
                                    snap(key_times[ki]);
                            nt = snapped;
                        }
                        nt = std::round(nt * 1e4) / 1e4;
                        for (std::size_t ki = 0; ki < key_times.size(); ++ki)
                            if (int(ki) != sc.bone_drag_key_idx &&
                                std::abs(key_times[ki] - nt) < 5e-3)
                                nt = sc.bone_drag_time;
                    }
                    sc.bone_drag_time = nt;
                    SetMouseCursor(free_2d ? ImGuiMouseCursor_ResizeAll
                                           : (edit_ang ? ImGuiMouseCursor_ResizeNS
                                                       : ImGuiMouseCursor_ResizeEW));
                    char pill[96];
                    if (edit_ang && edit_time)
                        std::snprintf(pill, sizeof(pill), "%s  %.1f\xC2\xB0  @ %.2f s",
                                      kAxisLbl[sc.bone_axis],
                                      double(sc.bone_drag_euler[std::size_t(sc.bone_axis)]), nt);
                    else if (edit_ang)
                        std::snprintf(pill, sizeof(pill), "%s  %.1f\xC2\xB0",
                                      kAxisLbl[sc.bone_axis],
                                      double(sc.bone_drag_euler[std::size_t(sc.bone_axis)]));
                    else
                        std::snprintf(pill, sizeof(pill), "%.2f s", nt);
                    const float pw = k::TextWidth(pill, k::Role::Small) * s + 14.f * s;
                    const float ph = 20.f * s;
                    const float px = std::clamp(io.MousePos.x + 12.f * s, box0.x + 4.f * s,
                                                std::max(box0.x + 4.f * s, box1.x - pw - 4.f * s));
                    const float py = std::clamp(io.MousePos.y - ph - 8.f * s, box0.y + 4.f * s,
                                                std::max(box0.y + 4.f * s, box1.y - ph - 4.f * s));
                    dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph),
                                      rail_theme::U32(19, 20, 23, 240), 4.f * s);
                    dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph),
                                t::U32(t::border_default), 4.f * s, 0, s);
                    k::PaintText(dl, k::Role::Small, pill, ImVec2(px + 7.f * s, py + 4.f * s),
                                 12.f, t::U32(t::text_primary));
                }
                if (IsMouseReleased(ImGuiMouseButton_Left) || !IsMouseDown(ImGuiMouseButton_Left)) {
                    const bool reang = sc.bone_drag_moved &&
                                       std::abs(sc.bone_drag_euler[std::size_t(sc.bone_axis)] -
                                                sc.bone_drag_orig_euler[std::size_t(sc.bone_axis)]) > 1e-3f;
                    const bool retime = sc.bone_drag_moved &&
                                        std::abs(sc.bone_drag_time - sc.bone_drag_orig_time) > 1e-4;
                    const int dki = sc.bone_drag_key_idx;
                    const std::array<float, 3> deu = sc.bone_drag_euler;
                    const double dt = sc.bone_drag_time;
                    sc.bone_drag_active = false;
                    if (bone_editable) {
                        if (reang)
                            send_bone_angle(dki, deu);
                        if (retime)
                            send_bone_retime(dki, dt);
                    }
                }
            }
        }

        kara_curve_zoom_pan(!feather_busy && !sc.bone_drag_active && !curve_anim_scrubbing_,
                            hovered, time_left, time_right, 0.0, duration, 0.05, view_t0, view_t1,
                            curve_anim_panning_, curve_anim_pan_mouse_, curve_anim_pan_start_[0],
                            curve_anim_pan_start_[1], &curve_anim_time_full_);

        curve_ease_key_live_ =
            kara_is_dock_hot() && !io.WantTextInput && bone_editable && sc.bone_sel_key >= 0;
        if (const int f9 = poll_curve_f9_ease(curve_ease_key_live_); f9 >= 0) {
            static constexpr anim::Easing kMap[3]{anim::Easing::Linear, anim::Easing::Smooth,
                                                  anim::Easing::Step};
            send_bone_easing(sc.bone_sel_key, kMap[f9]);
        }

        kara_draw_playhead(dl, L, playhead_x, box0.x, box1.x);
        kara_draw_side_resizer(dl, L, d);
        {
            bool prev_fitted = false;
            kara_draw_curve_preview(dl, L, d, 0.0, duration, view_t0, view_t1, now, key_times,
                                    true, prev_fitted);
            if (prev_fitted)
                curve_anim_time_full_ = true;
        }
        KaraCurveBottomArgs bargs;
        bargs.cam_idx = sc.bone_sel_key;
        bargs.cam_count = int(pose_refs.size());
        bargs.stepper_label = "Key";
        bargs.can_step_cam = !pose_refs.empty();
        bargs.can_seek = timeline != nullptr && state.ready && !state.busy && !locked && !state.playing;
        bargs.ease_ok = bone_editable && sc.bone_sel_key >= 0;
        bargs.ease_current =
            (sc.bone_sel_key >= 0 && std::size_t(sc.bone_sel_key) < pose_refs.size())
                ? int(pose_refs[std::size_t(sc.bone_sel_key)].easing)
                : -1;
        bargs.can_undo = can_select && ((list.flags & 1u) != 0);
        bargs.can_redo = can_select && ((list.flags & 2u) != 0);
        bargs.playing = anim_now.playing;
        bargs.can_play = bargs.can_stop = can_anim_play;
        bargs.stage_loop_on = targs.loop_on;
        bargs.stage_loop_ok = targs.can_loop;
        const auto bact = kara_draw_curve_bottom(dl, L, d, state, bargs, curve_ease_rects_);
        if (bact.step_cam < 0 && !pose_refs.empty())
            select_bone_key(std::max(0, sc.bone_sel_key - 1));
        else if (bact.step_cam > 0 && !pose_refs.empty())
            select_bone_key(std::min(int(pose_refs.size()) - 1, sc.bone_sel_key + 1));
        if (bact.seek_here && timeline)
            send_anim_playhead(d, std::clamp(now, 0.0, duration));
        if (bact.ease_click >= 0 && bargs.ease_ok)
            send_bone_easing(sc.bone_sel_key, anim::Easing(bact.ease_click));
        if (bact.undo_click)
            send_curve_undo_redo(list.revision, false);
        if (bact.redo_click)
            send_curve_undo_redo(list.revision, true);
        if (bact.play_click)
            toggle_bone_play();
        if (bact.loop_toggle && targs.can_loop)
            send_stage_loop(d, !targs.loop_on);
        k::EndRegion();
        return;
    }

    const anim_layers::Layer* active_face_layer =
        (face && layers_snap && uid) ? layers_snap->active_layer(uid) : nullptr;
    const bool base_has_face_poses = timeline && timeline->has_poses(uid);
    const bool use_face_layer =
        active_face_layer && (!active_face_layer->pose_keys.empty() || !base_has_face_poses);
    const std::uint32_t face_layer_id = use_face_layer ? active_face_layer->layer_id : 0u;
    const bool anim_editable = editable && !(use_face_layer && active_face_layer->locked);

    anim::Timeline layer_tl_storage;
    std::vector<std::uint32_t> layer_pose_key_ids;
    if (use_face_layer) {
        if (timeline) {
            layer_tl_storage.duration = timeline->duration;
            layer_tl_storage.playhead = timeline->playhead;
            layer_tl_storage.loop = timeline->loop;
            layer_tl_storage.autokey = timeline->autokey;
        }
        layer_tl_storage.sequence = layers_snap ? layers_snap->sequence : 0u;
        layer_tl_storage.poses.reserve(active_face_layer->pose_keys.size());
        layer_pose_key_ids.reserve(active_face_layer->pose_keys.size());
        for (const auto& lpk : active_face_layer->pose_keys) {
            anim::PoseKey pk{};
            pk.uid = uid;
            pk.time = float(lpk.time);
            pk.easing = anim::Easing(std::min<unsigned>(lpk.easing, 2u));
            pk.pose = lpk.pose;
            layer_tl_storage.poses.push_back(std::move(pk));
            layer_pose_key_ids.push_back(lpk.key_id);
        }
    }
    const anim::Timeline* base_tl = use_face_layer ? &layer_tl_storage : timeline.get();
    const std::uint32_t base_seq = base_tl ? base_tl->sequence : 0u;

    std::vector<int> keys;
    bool light = false;
    if (base_tl) {
        const std::size_t n = face ? base_tl->poses.size() : base_tl->moves.size();
        for (std::size_t i = 0; i < n; ++i) {
            if ((face ? base_tl->poses[i].uid : base_tl->moves[i].uid) != uid)
                continue;
            keys.push_back(int(i));
            if (!face && base_tl->moves[i].light)
                light = true;
        }
    }
    const unsigned channel_count =
        face ? kFaceCurveTotalChannels : light ? anim::kMoveCurveChannels : anim::kMoveCurveObjectChannels;
    unsigned& channel_slot = curve_anim_channel_[face ? 1 : 0];
    if (channel_slot >= channel_count)
        channel_slot = 0;
    const unsigned channel = channel_slot;
    const auto has_key = [&](int index) {
        return std::find(keys.begin(), keys.end(), index) != keys.end();
    };

    auto& pending = curve_anim_pending_;
    if (pending.active) {
        const bool published = base_tl && base_seq != pending.sequence;
        if (published || !base_tl || clock > pending.until || pending.uid != uid ||
            pending.face != face || !has_key(pending.key)) {
            if (published && pending.from_drag && base_tl && has_key(pending.key)) {
                const double pub_v =
                    face ? face_slot_value(base_tl->poses[std::size_t(pending.key)].pose,
                                           pending.channel)
                         : anim::move_channel(base_tl->moves[std::size_t(pending.key)],
                                              pending.channel);
                if (std::abs(pub_v - pending.value) <= 1.0)
                    curve_anim_view_seq_ = base_seq;
            }
            if (!published && pending.kind == 1 && std::abs(curve_anim_key_at_ - pending.time) < 1e-6)
                curve_anim_key_at_ = pending.original_time;
            pending = {};
        }
    }
    if (curve_anim_drag_.active && (!anim_editable || !has_key(curve_anim_drag_.key)))
        curve_anim_drag_ = {};
    if (curve_bezier_drag_.active && (!anim_editable || use_face_layer || !has_key(curve_bezier_drag_.segment)))
        curve_bezier_drag_ = {};

    anim::Timeline draft_storage;
    const anim::Timeline* plotted = base_tl;
    if (base_tl && (pending.active || curve_bezier_drag_.active || curve_anim_drag_.active)) {
        draft_storage = *base_tl;
        auto set_value = [&](int index, unsigned ch, double value, double time) {
            const auto i = std::size_t(index);
            if (face) {
                set_face_slot_value(draft_storage.poses[i].pose, ch, float(value));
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
            set_value(curve_anim_drag_.key, channel, curve_anim_drag_.value, curve_anim_drag_.time);
        }
        plotted = &draft_storage;
    }
    auto key_time = [&](int index) -> double {
        return face ? plotted->poses[std::size_t(index)].time : plotted->moves[std::size_t(index)].time;
    };
    auto key_value = [&](int index) -> double {
        return face ? face_slot_value(plotted->poses[std::size_t(index)].pose, channel)
                    : anim::move_channel(plotted->moves[std::size_t(index)], channel);
    };
    auto key_easing = [&](int index) {
        return face ? plotted->poses[std::size_t(index)].easing : plotted->moves[std::size_t(index)].easing;
    };
    auto key_bezier = [&](int index) {
        return face ? plotted->poses[std::size_t(index)].bezier : plotted->moves[std::size_t(index)].bezier;
    };
    std::sort(keys.begin(), keys.end(), [&](int a, int b) { return key_time(a) < key_time(b); });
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
        if (curve_anim_key_ < 0 && prev_selected_key >= 0 && has_key(prev_selected_key)) {
            curve_anim_key_ = prev_selected_key;
            curve_anim_key_at_ = key_time(prev_selected_key);
        }
    }
    if (curve_bezier_drag_.active && curve_bezier_drag_.key != curve_anim_key_)
        curve_bezier_drag_ = {};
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
    const EditorAction key_action = face ? EditorAction::SceneAnimPoseKey : EditorAction::SceneAnimMoveKey;
    auto hold = [&](int kind, int index) {
        pending = {};
        pending.active = true;
        pending.kind = kind;
        pending.key = index;
        pending.channel = channel;
        pending.face = face;
        pending.uid = uid;
        pending.sequence = base_seq;
        pending.until = clock + .5;
        return &pending;
    };
    auto send_easing = [&](int index, anim::Easing easing) {
        if (!anim_editable || index < 0 || !has_key(index) ||
            (key_easing(index) == easing && !key_bezier(index).on))
            return;
        if (use_face_layer) {
            if (std::size_t(index) >= layer_pose_key_ids.size())
                return;
            CameraPose p{double(kAnimLayerOpSetPoseKeyEasing), double(face_layer_id),
                         double(layer_pose_key_ids[std::size_t(index)]), double(int(easing)),
                         0.0, 0.0, 0.0};
            if (d.send(EditorAction::SceneAnimLayer, double(uid), &p))
                hold(3, index)->easing = int(easing);
            return;
        }
        if (d.send_pose(key_action, double(index), {2, double(easing)}))
            hold(3, index)->easing = int(easing);
    };
    auto send_value = [&](int index, double value, bool retime, double time, double original_time,
                          bool from_drag = false) {
        if (!anim_editable)
            return false;
        if (use_face_layer) {
            if (std::size_t(index) >= layer_pose_key_ids.size())
                return false;
            CameraPose p{double(kAnimLayerOpSetPoseKeyFace), double(face_layer_id),
                         double(layer_pose_key_ids[std::size_t(index)]),
                         double(unsigned(face_slot_detail(channel))), value,
                         retime ? 1.0 : 0.0, retime ? time : 0.0};
            if (!d.send(EditorAction::SceneAnimLayer, double(uid), &p))
                return false;
            auto* held = hold(1, index);
            held->from_drag = from_drag;
            held->value = value;
            held->time = retime ? time : original_time;
            held->original_time = original_time;
            curve_anim_key_at_ = held->time;
            return true;
        }
        CameraPose p{};
        p[0] = 4;
        p[1] = face ? double(unsigned(face_slot_detail(channel))) : double(channel);
        p[2] = value;
        p[3] = retime ? 1 : 0;
        p[4] = retime ? time : 0;
        if (!d.send(key_action, double(index), &p))
            return false;
        auto* held = hold(1, index);
        held->from_drag = from_drag;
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

    const KaraCurveLayout L = compute_kara_curve_layout(
        o, s, std::max(720.f, GetWindowWidth() / s), std::max(260.f, GetWindowHeight() / s),
        d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true, sc.active);
    k::BeginRegion(o, L.win_w);
    draw_dock_modes();

    const double duration = timeline ? std::max(0.1, double(std::max(timeline->duration, 0.1f))) : 1.0;
    const auto anim_now = scene_sandbox_runtime::anim_clock();
    const double now = timeline && anim_now.running ? anim_now.time : timeline ? double(timeline->playhead) : 0.0;
    double& view_t0 = curve_anim_time_view_[0];
    double& view_t1 = curve_anim_time_view_[1];
    if (curve_anim_time_full_ || !(view_t1 > view_t0)) {
        view_t0 = 0;
        view_t1 = duration;
        curve_anim_scroll_follow_.reset();
    } else {
        const double span = std::min(view_t1 - view_t0, duration);
        view_t0 = std::clamp(view_t0, 0.0, duration - span);
        view_t1 = view_t0 + span;
        if (!curve_anim_panning_ && !curve_anim_scrubbing_ && d.curve_bar_drag == 0)
            curve_anim_scroll_follow_.update(anim_now.playing, now, duration, view_t0, view_t1);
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
            send_anim_playhead(d, std::clamp(anim_now.time, 0.0, duration));
        } else {
            if (state.camera_count > 0)
                editor_set_anim_camera_lock(true);
            if (now >= anim::playback_end(*timeline) - 1e-3)
                send_anim_playhead(d, 0.0);
            scene_sandbox_runtime::set_anim_playing(true);
        }
    };
    const bool anim_curve_space_ok =
        can_anim_play && !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_anim_scrubbing_;
    if (poll_overlay_space(state, GetID("##curve-anim-space"), anim_curve_space_ok))
        toggle_anim_play();

    const char* item_name = item && item->name[0] ? item->name : "Object";
    char line2[64];
    int sel_pos = -1;
    if (curve_anim_key_ >= 0) {
        const auto at = std::find(keys.begin(), keys.end(), curve_anim_key_);
        if (at != keys.end())
            sel_pos = int(at - keys.begin());
    }
    if (keys.empty()) {
        if (use_face_layer)
            std::snprintf(line2, sizeof(line2), "%s \xC2\xB7 No keys yet",
                          active_face_layer->name.empty() ? "Layer" : active_face_layer->name.c_str());
        else
            std::snprintf(line2, sizeof(line2), "No keys yet");
    } else if (use_face_layer) {
        const char* ln = active_face_layer->name.empty() ? "Layer" : active_face_layer->name.c_str();
        if (sel_pos >= 0)
            std::snprintf(line2, sizeof(line2), "%s \xC2\xB7 Key %d/%zu", ln, sel_pos + 1, keys.size());
        else
            std::snprintf(line2, sizeof(line2), "%s \xC2\xB7 %zu key%s", ln, keys.size(),
                          keys.size() == 1 ? "" : "s");
    } else if (sel_pos >= 0)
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
        select_anim_key_pos(sel_pos >= 0 && sel_pos + 1 < int(keys.size()) ? sel_pos + 1 : int(keys.size()) - 1);
    else if (tact.transport_click == 4 && !keys.empty())
        select_anim_key_pos(int(keys.size()) - 1);
    else if (tact.transport_click == 5 && targs.can_loop)
        send_stage_loop(d, !targs.loop_on);

    const bool anim_scrub_ok_top = timeline && !state.playing && !state.attach_preview && !locked &&
                                   !curve_anim_drag_.active && !curve_bezier_drag_.active;
    const auto rres = kara_draw_curve_ruler(dl, L, t0, t0 + view_span, 0.0, duration, anim_scrub_ok_top);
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

    {
        const int clicked = kara_draw_curve_cams(dl, L, d, item_name, false, anim_key_times,
                                                 sel_pos, t0, t0 + view_span, !keys.empty());
        if (clicked >= 0)
            select_anim_key_pos(clicked);
    }

    if (sc.active) {
        const double klo = anim_key_times.empty() ? 0.0 : anim_key_times.front();
        const double khi = anim_key_times.empty() ? duration : anim_key_times.back();
        const std::uint64_t msig = (face ? 0x3000000000000000ULL : 0x4000000000000000ULL) ^
                                   (std::uint64_t(uid) << 24) ^
                                   (std::uint64_t(face_layer_id) << 8);
        ensure_sculpt_window(sc, 0.0, duration, klo, khi, msig);
        const auto sres = kara_draw_sculpt_bar(dl, L, sc, anim_editable && keys.size() >= 2);
        if (sres.apply_clicked) {
            send_curve_sculpt_action(
                d, face ? kCurveSculptTargetFace : kCurveSculptTargetMove, uid,
                face_layer_id, channel,
                face ? std::uint32_t(face_slot_detail(channel)) : 0u, sc);
            sc.active = false;
        }
    }

    dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot), t::U32(t::border_default), s);
    {
        const AnimCurveGroup* grp_list = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned group_count = face ? 6u : light ? 6u : 3u;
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
        const float grp_top = (sc.active && group_count > 4) ? 5.f : 10.f;
        const float grp_step = (sc.active && group_count > 4) ? 16.5f : (group_count > 4 ? 21.f : 26.f);
        for (unsigned g = 0; g < group_count; ++g) {
            const float gy = L.graph_y + grp_top + float(g) * grp_step;
            SetCursorScreenPos(L.pt(L.left_x, gy));
            const char* raw = grp_list[g].label;
            const char* hash = std::strstr(raw, "###");
            char clean[32];
            const std::size_t nlen = std::min<std::size_t>(hash ? std::size_t(hash - raw) : std::strlen(raw), 31);
            std::memcpy(clean, raw, nlen);
            clean[nlen] = '\0';
            char gid[40];
            std::snprintf(gid, sizeof(gid), "##kara-agrp-%u", g);
            const bool clk = InvisibleButton(gid, ImVec2(62.f * s, (grp_step - 2.f) * s));
            const bool hov = IsItemHovered(), active = (g == group);
            k::PaintText(dl, active ? k::Role::BodyMedium : k::Role::Body, clean,
                         L.pt(L.left_x, gy + 3.f), 14.f,
                         t::U32(keys.empty() ? t::text_dim : active ? t::text_primary : hov ? t::text_hover : t::text_muted));
            if (clk && !keys.empty() && g != group)
                pick_channel(grp_list[g].channels[0]);
        }

        const float cx = L.left_x + 64.f, cw = 72.f;
        const float ch_step = grp_list[group].count > 3 ? 23.f : 26.f;
        for (unsigned ci = 0; ci < grp_list[group].count; ++ci) {
            const unsigned ch = grp_list[group].channels[ci];
            const char* cname = face ? kFaceCurvePills[ch] : anim::kMoveCurveLabels[ch];
            const float cy = L.graph_y + 10.f + float(ci) * ch_step;
            const bool is_active = (ch == channel), dimmed = d.curve_solo && !is_active;
            const float lbl_w = (!face && ch < 3) ? 18.f : 38.f;
            SetCursorScreenPos(L.pt(cx, cy));
            char cid[32];
            std::snprintf(cid, sizeof(cid), "##kara-ach-%u", ch);
            const bool clk = InvisibleButton(cid, ImVec2(lbl_w * s, (ch_step - 2.f) * s));
            k::PaintText(dl, k::Role::Small, cname, L.pt(cx, cy + 4.f), 13.f,
                         t::U32(anim_curve_color(face, ch, dimmed ? 0.38f : 1.f)));
            if (clk && !keys.empty()) {
                if (is_active)
                    d.curve_solo = !d.curve_solo;
                else
                    pick_channel(ch);
            }
            if (curve_anim_key_ >= 0) {
                const double ch_val =
                    face ? face_slot_value(plotted->poses[std::size_t(curve_anim_key_)].pose, ch)
                         : anim::move_channel(plotted->moves[std::size_t(curve_anim_key_)], ch);
                if (is_active) {
                    auto& n = d.number("##curve-anim-value", ch_val);
                    const bool value_off = !anim_editable || curve_anim_key_ < 0 ||
                                           curve_anim_drag_.active || curve_bezier_drag_.active;
                    const float speed_step = face ? 1.0f : ch < 3 ? .25f : ch < 6 ? .1f : .01f;
                    BeginDisabled(value_off);
                    SetCursorScreenPos(L.pt(cx + lbl_w, cy + 1.f));
                    SetNextItemWidth((cw - lbl_w) * s);
                    {
                        ScopedInlineDragStyle drag_style(s, ImVec4(0.92f, 0.92f, 0.95f, 1.f), 2.f);
                        DragScalar("##curve-anim-value", ImGuiDataType_Double, &n.value, speed_step,
                                   nullptr, nullptr, face ? "%.0f" : "%.1f");
                        n.active = IsItemActive();
                        if (IsItemDeactivatedAfterEdit() && !value_off && std::isfinite(n.value) && n.value != ch_val) {
                            const int idx = curve_anim_key_;
                            if (send_value(idx, n.value, false, 0, key_time(idx))) {
                                n.pending_until = clock + 0.5;
                                if (curve_anim_view_valid_ &&
                                    (n.value < curve_anim_view_[0] || n.value > curve_anim_view_[1])) {
                                    const double lo = std::min(curve_anim_view_[0], n.value);
                                    const double hi = std::max(curve_anim_view_[1], n.value);
                                    const double pad = std::max(face ? 10.0 : 1.0, (hi - lo) * 0.12);
                                    if (n.value < curve_anim_view_[0])
                                        curve_anim_view_[0] = n.value - pad;
                                    if (n.value > curve_anim_view_[1])
                                        curve_anim_view_[1] = n.value + pad;
                                }
                            }
                        }
                    }
                    EndDisabled();
                } else {
                    char vbuf[24];
                    kara_format_val(vbuf, sizeof(vbuf), ch_val, !face && ch == 6, face, 0.05);
                    const float vw = k::TextWidth(vbuf, k::Role::Small);
                    k::PaintText(dl, k::Role::Small, vbuf, L.pt(cx + cw - vw - 2.f, cy + 4.f), 12.f,
                                 dimmed ? rail_theme::U32(139, 139, 147, 100) : t::U32(t::text_hover));
                }
            }
        }
        const char* channel_label = face ? face_slot_label(channel) : anim::kMoveCurveLabels[channel];
        if (curve_anim_key_ >= 0) {
            char number[48];
            format_anim_value(number, sizeof(number), face, channel, key_value(curve_anim_key_));
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s  %s", channel_label, number);
        } else {
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s", channel_label);
        }
    }

    const ImVec2 box0 = L.pt(L.track_x, L.graph_y), box1 = L.pt(L.track_end, L.graph_bot);
    const ImVec2 a(box0.x, box0.y + 10.f * s), b(box1.x, box1.y - 10.f * s);
    curve_anim_plot_rect_ = ImVec4(a.x, a.y, b.x, b.y);
    curve_anim_points_.assign(base_tl ? (face ? base_tl->poses.size() : base_tl->moves.size()) : 0, ImVec2());
    dl->AddRectFilled(box0, box1, rail_theme::U32(15, 16, 18, 255));
    const float time_left = L.pt(L.time_left, 0.f).x, time_right = L.pt(L.time_right, 0.f).x;
    auto time_x = [&](double time) {
        return time_left + float((time - t0) / view_span) * (time_right - time_left);
    };
    const int samples = std::clamp(int((time_right - time_left) / (2 * s)), 64, 900);
    const auto sample_times = build_curve_sample_times(t0, t0 + view_span, samples, anim_key_times);
    unsigned grp_chs[4]{channel, 0, 0, 0};
    unsigned grp_ch_n = 1;
    {
        const AnimCurveGroup* grp_list = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned grp_count = face ? 6u : light ? 6u : 3u;
        for (unsigned g = 0; g < grp_count; ++g) {
            bool in_g = false;
            for (unsigned ci = 0; ci < grp_list[g].count; ++ci)
                if (grp_list[g].channels[ci] == channel)
                    in_g = true;
            if (!in_g)
                continue;
            grp_ch_n = grp_list[g].count;
            for (unsigned ci = 0; ci < grp_ch_n; ++ci)
                grp_chs[ci] = grp_list[g].channels[ci];
            break;
        }
    }
    auto key_value_of = [&](int index, unsigned ch) -> double {
        return face ? face_slot_value(plotted->poses[std::size_t(index)].pose, ch)
                    : anim::move_channel(plotted->moves[std::size_t(index)], ch);
    };
    auto channel_raw_bounds = [&](unsigned ch, double& low, double& high) {
        low = 1e300;
        high = -1e300;
        const anim::Timeline* src_tl = plotted ? plotted : base_tl;
        if (src_tl) {
            for (int idx : keys) {
                const double kv = face ? face_slot_value(src_tl->poses[std::size_t(idx)].pose, ch)
                                       : anim::move_channel(src_tl->moves[std::size_t(idx)], ch);
                low = std::min(low, kv);
                high = std::max(high, kv);
            }
            for (int i = 0; i <= 240; ++i) {
                float v = 0;
                const bool ok =
                    face ? sample_face_slot(*src_tl, uid, ch, duration * i / 240, v)
                         : anim::sample_curve(*src_tl, false, uid, ch, duration * i / 240, v);
                if (ok) {
                    low = std::min(low, double(v));
                    high = std::max(high, double(v));
                }
            }
        }
    };
    auto pad_curve_range = [&](double low, double high, unsigned ref_ch, bool has_neg_face) {
        if (low > high)
            low = high = 0.0;
        if (face && (high - low) < 1.0) {
            // Flat face tracks start on a usable percentage canvas so users can drag
            // straight from 0 to 100 (or -100..100) on the graph without hitting a +-10 wall.
            low = has_neg_face ? std::min(low, -100.0) : std::min(low, 0.0);
            high = std::max(high, 100.0);
        }
        const double flat = face ? 10.0 : ref_ch == 6 ? .1 : ref_ch < 3 ? 10.0 : 5.0;
        anim::CurveRange r = anim::curve_range(low, high, flat);
        const double pad = (r.high - r.low) * .12;
        r.low -= pad;
        r.high += pad;
        return r;
    };
    auto channel_range = [&](unsigned ch) {
        double low = 1e300, high = -1e300;
        channel_raw_bounds(ch, low, high);
        const bool neg = face && rig::detail_info(face_slot_detail(ch)).min < 0;
        return pad_curve_range(low, high, ch, neg);
    };
    auto visible_raw_bounds = [&](double& low, double& high, bool& has_neg_face) {
        low = 1e300;
        high = -1e300;
        has_neg_face = false;
        const bool union_group = !curve_normalize_ && !d.curve_solo && grp_ch_n > 1;
        const unsigned n_vis = union_group ? grp_ch_n : 1u;
        for (unsigned ci = 0; ci < n_vis; ++ci) {
            const unsigned ch = union_group ? grp_chs[ci] : channel;
            double cl = 1e300, ch_hi = -1e300;
            channel_raw_bounds(ch, cl, ch_hi);
            if (cl <= ch_hi) {
                low = std::min(low, cl);
                high = std::max(high, ch_hi);
            }
            if (face && rig::detail_info(face_slot_detail(ch)).min < 0)
                has_neg_face = true;
        }
    };
    {
        const unsigned view_key = (face ? 1u : 0u) | (channel << 1) | (keys.empty() ? 256u : 0u) |
                                  ((face_layer_id & 0x3FFu) << 10);
        const bool view_reset = !curve_anim_view_valid_ || curve_anim_view_uid_ != uid ||
                                curve_anim_view_key_ != view_key ||
                                curve_anim_view_solo_ != d.curve_solo ||
                                curve_anim_view_norm_ != curve_normalize_;
        if (view_reset) {
            if (curve_anim_view_uid_ != uid)
                curve_anim_time_full_ = true;
            double vlo = 1e300, vhi = -1e300;
            bool vneg = false;
            visible_raw_bounds(vlo, vhi, vneg);
            const anim::CurveRange fresh = pad_curve_range(vlo, vhi, channel, vneg);
            curve_anim_view_[0] = fresh.low;
            curve_anim_view_[1] = fresh.high;
            curve_anim_view_valid_ = true;
            curve_anim_view_solo_ = d.curve_solo;
            curve_anim_view_norm_ = curve_normalize_;
            curve_anim_view_uid_ = uid;
            curve_anim_view_seq_ = base_seq;
            curve_anim_view_key_ = view_key;
        } else if (!curve_anim_drag_.active && !curve_bezier_drag_.active && !pending.active &&
                   base_tl && base_seq != curve_anim_view_seq_) {
            // Keep the Y window steady across direct on-graph drags, but auto-expand
            // whenever an external/Rig/left-number/sibling update grows past the view.
            curve_anim_view_seq_ = base_seq;
            double vlo = 1e300, vhi = -1e300;
            bool vneg = false;
            visible_raw_bounds(vlo, vhi, vneg);
            if (vlo <= vhi &&
                (vlo < curve_anim_view_[0] + 1e-6 || vhi > curve_anim_view_[1] - 1e-6)) {
                const double span = std::max(vhi - vlo, face ? 20.0 : channel == 6 ? 0.2 : 10.0);
                const double pad = span * 0.12;
                curve_anim_view_[0] = std::min(curve_anim_view_[0], vlo - pad);
                curve_anim_view_[1] = std::max(curve_anim_view_[1], vhi + pad);
            }
        }
    }
    const anim::CurveRange range{curve_anim_view_[0], curve_anim_view_[1]};
    auto value_y = [&](const anim::CurveRange& r, double value) {
        return b.y - float(anim::curve_normalize(r, value)) * (b.y - a.y);
    };
    kara_draw_curve_grid(dl, L, box0, box1, a, b, curve_normalize_, range.low, range.high,
                         !face && channel == 6, face, [&](double v) { return value_y(range, v); });
    for (int index : keys) {
        const float kx = time_x(key_time(index));
        if (kx >= box0.x && kx <= box1.x)
            dl->AddLine(ImVec2(kx, box0.y), ImVec2(kx, box1.y),
                        index == curve_anim_key_ ? rail_theme::U32(58, 58, 64, 255)
                                                 : rail_theme::U32(28, 28, 31, 255), s);
    }
    // Submit Sculpt feather handles & center drag bar BEFORE the plot InvisibleButton!
    const bool feather_busy =
        sc.active && kara_draw_feather_overlay(dl, L, sc, box0, box1, t0, view_span, 0.0, duration,
                                               time_x);
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-anim-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = !feather_busy && IsItemHovered();

    dl->PushClipRect(box0, box1, true);
    auto draw_channel = [&](unsigned ch, bool active) {
        const anim::CurveRange r = (ch == channel || !curve_normalize_) ? range : channel_range(ch);
        const float alpha = active ? 1.f : (d.curve_solo ? 0.13f : (curve_normalize_ ? .60f : .78f));
        ClippedPolyline poly{dl, t::U32(anim_curve_color(face, ch, alpha)), (active ? 1.6f : 1.3f) * s, {}};
        poly.strip.reserve(sample_times.size());
        for (double time : sample_times) {
            float v = 0;
            const bool ok = plotted &&
                            (face ? sample_face_slot(*plotted, uid, ch, time, v)
                                  : anim::sample_curve(*plotted, false, uid, ch, time, v));
            if (!ok) {
                poly.flush();
                continue;
            }
            poly.strip.emplace_back(time_x(time), value_y(r, v));
        }
        poly.flush();
    };
    if (curve_normalize_) {
        for (unsigned ch = 0; ch < channel_count; ++ch)
            if (ch != channel)
                draw_channel(ch, false);
    } else if (!keys.empty()) {
        const AnimCurveGroup* grp_list = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned grp_count = face ? 6u : light ? 6u : 3u;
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
    if (sc.active && !keys.empty() && plotted) {
        std::vector<curve_sculpt::ScalarSample> in_s;
        in_s.reserve(sample_times.size());
        for (double ts : sample_times) {
            float v = 0.f;
            const bool ok = face ? sample_face_slot(*plotted, uid, channel, ts, v)
                                 : anim::sample_curve(*plotted, false, uid, channel, ts, v);
            if (ok)
                in_s.push_back({ts, v});
        }
        if (in_s.size() >= 2) {
            const float param = sc.filter == curve_sculpt::FilterKind::GeodesicRdp ? sc.rdp_tol_deg
                                                                                    : sc.strength;
            const auto filt_s =
                curve_sculpt::apply_scalar_filter(in_s, sc.filter, sc.win, param, 0.f, now);
            std::vector<ImVec2> ppts;
            ppts.reserve(filt_s.size());
            for (const auto& pt : filt_s)
                ppts.emplace_back(time_x(pt.time), value_y(range, double(pt.value)));
            kara_draw_dashed_polyline(dl, ppts, rail_theme::U32(236, 255, 250, 235), 2.0f * s,
                                      6.f * s, 4.f * s);
        }
    }
    const float playhead_x = time_x(std::clamp(now, 0.0, duration));
    int hit = -1;
    int sib_hit = -1;
    unsigned sib_hit_ch = channel;
    // Draw subtle clickable key dots on non-active visible sibling curves so users
    // can pick and drag any curve in the group directly on the graph.
    if (!curve_normalize_ && !d.curve_solo && !keys.empty()) {
        for (unsigned ci = 0; ci < grp_ch_n; ++ci) {
            const unsigned sch = grp_chs[ci];
            if (sch == channel)
                continue;
            const ImU32 scol = t::U32(anim_curve_color(face, sch, 0.85f));
            for (int index : keys) {
                const float py = value_y(range, key_value_of(index, sch));
                if (py < a.y - 4.f * s || py > b.y + 4.f * s)
                    continue;
                const ImVec2 sp(time_x(key_time(index)), std::clamp(py, a.y + 2 * s, b.y - 2 * s));
                const float sr = 3.1f * s;
                dl->AddCircleFilled(sp, sr, scol, 14);
                dl->AddCircle(sp, sr, rail_theme::U32(15, 16, 18, 220), 14, 1.1f * s);
                if (hovered && sp.x >= a.x - 4 * s && sp.x <= b.x + 4 * s &&
                    std::hypot(io.MousePos.x - sp.x, io.MousePos.y - sp.y) < 7.5f * s) {
                    sib_hit = index;
                    sib_hit_ch = sch;
                }
            }
        }
    }
    for (int index : keys) {
        const bool dragged = curve_anim_drag_.active && curve_anim_drag_.key == index;
        const ImVec2 p(time_x(key_time(index)),
                       std::clamp(value_y(range, key_value(index)), a.y + 2 * s, b.y - 2 * s));
        curve_anim_points_[std::size_t(index)] = p;
        const bool chosen = index == curve_anim_key_ || dragged;
        const ImU32 fill = chosen ? rail_theme::U32(255, 255, 255, 255) : t::U32(anim_curve_color(face, channel));
        const float r = (chosen ? kKeyDotChosen : kKeyDot) * s;
        if (key_easing(index) == anim::Easing::Step) {
            dl->AddRectFilled(ImVec2(p.x - r * .75f, p.y - r * .75f), ImVec2(p.x + r * .75f, p.y + r * .75f), fill);
            dl->AddRect(ImVec2(p.x - r * .75f, p.y - r * .75f), ImVec2(p.x + r * .75f, p.y + r * .75f),
                        rail_theme::U32(15, 16, 18, 255), 0, 0, (chosen ? 2.0f : 1.5f) * s);
        } else {
            key_circle(dl, p, s, fill, chosen);
        }
        if (hovered && p.x >= a.x - 4 * s && p.x <= b.x + 4 * s &&
            std::hypot(io.MousePos.x - p.x, io.MousePos.y - p.y) < 8 * s)
            hit = index;
    }
    dl->PopClipRect();

    auto segment_of = [&](int from, int to) {
        return make_ease_segment(from, curve_anim_points_[std::size_t(from)],
                                 curve_anim_points_[std::size_t(to)], a.y, b.y, s);
    };
    auto segment_handles = [&](int owner, float* h) {
        anim::BezierEase shown = key_bezier(owner);
        if (!shown.on)
            shown = anim::bezier_preset(key_easing(owner));
        h[0] = shown.x1; h[1] = shown.y1; h[2] = shown.x2; h[3] = shown.y2;
        if (curve_bezier_drag_.active && curve_bezier_drag_.segment == owner)
            std::copy(curve_bezier_drag_.handles, curve_bezier_drag_.handles + 4, h);
    };
    auto eased = [&](int owner) { return key_bezier(owner).on || key_easing(owner) != anim::Easing::Step; };
    auto unchanged_axis = [&](int from, int to) { return std::abs(key_value(to) - key_value(from)) <= 1e-4; };
    ShownEaseHandle shown_handles[3];
    int shown_count = 0;
    if (curve_anim_key_ >= 0 && !curve_anim_drag_.active && !use_face_layer) {
        if (next_key >= 0 && eased(curve_anim_key_) && !unchanged_axis(curve_anim_key_, next_key)) {
            const CurveEaseSegment g = segment_of(curve_anim_key_, next_key);
            if (g.p1.x - g.p0.x >= 12 * s) {
                shown_handles[shown_count++] = {0, 0, g};
                if (prev_key < 0)
                    shown_handles[shown_count++] = {1, 1, g};
            }
        }
        if (prev_key >= 0 && eased(prev_key) && !unchanged_axis(prev_key, curve_anim_key_)) {
            const CurveEaseSegment g = segment_of(prev_key, curve_anim_key_);
            if (g.p1.x - g.p0.x >= 12 * s)
                shown_handles[shown_count++] = {2, 1, g};
        }
    }
    int handle_hit = -1, drag_shown = -1;
    if (shown_count) {
        dl->PushClipRect(box0, box1, true);
        const auto ev = kara_draw_ease_handles(
            dl, shown_handles, shown_count, box0, box1, s, hovered, true, curve_bezier_drag_.active,
            curve_bezier_drag_.slot, curve_bezier_points_, [&](int owner, double* hd) {
                float hf[4]{};
                segment_handles(owner, hf);
                for (int j = 0; j < 4; ++j)
                    hd[j] = double(hf[j]);
            });
        dl->PopClipRect();
        handle_hit = ev.hit;
        drag_shown = ev.drag_shown;
        if (handle_hit >= 0) {
            hit = -1;
            SetMouseCursor(ImGuiMouseCursor_Hand);
            const int slot = shown_handles[handle_hit].slot;
            k::ShowTooltip(slot == 2 ? "Ease into this key (its left handle): drag to shape the "
                                       "incoming segment (snaps to Linear and Easy Ease).\nEsc or right-click cancels."
                           : slot == 0 ? "Ease out of this key (its right handle): drag to shape "
                                         "the outgoing segment (snaps to Linear and Easy Ease).\nEsc or right-click cancels."
                                       : "Ease into the next key: drag to shape the segment "
                                         "(snaps to Linear and Easy Ease).\nEsc or right-click cancels.");
        }
        if (hovered && handle_hit >= 0 && editable && IsMouseClicked(ImGuiMouseButton_Left)) {
            const auto& sh = shown_handles[handle_hit];
            auto& drag = curve_bezier_drag_;
            drag = {};
            segment_handles(sh.seg.from, drag.handles);
            std::copy(drag.handles, drag.handles + 4, drag.original);
            drag.active = true;
            drag.key = curve_anim_key_;
            drag.segment = sh.seg.from;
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
        dl->AddText(ImVec2((a.x + b.x - size.x) * .5f, (a.y + b.y - size.y) * .5f), t::U32(t::text_dim), empty);
    }
    if (hit >= 0 && !curve_anim_drag_.active && !curve_bezier_drag_.active) {
        char number[48], tip[192];
        format_anim_value(number, sizeof(number), face, channel, key_value(hit));
        const char* ease_name = key_bezier(hit).on ? "Custom"
                                : key_easing(hit) == anim::Easing::Smooth
                                    ? "Easy Ease" : anim::kEasingLabels[std::size_t(key_easing(hit))];
        std::snprintf(tip, sizeof(tip), "%s %s at %.2f s (%s)\nDrag up/down: value (locks time); left/right: retime; Alt: both; Shift: snap.",
                      face ? face_slot_label(channel) : anim::kMoveCurveLabels[channel],
                      number, key_time(hit), ease_name);
        k::ShowTooltip(tip);
    } else if (sib_hit >= 0 && handle_hit < 0 && !curve_anim_drag_.active && !curve_bezier_drag_.active) {
        SetMouseCursor(ImGuiMouseCursor_Hand);
        char number[48], tip[160];
        format_anim_value(number, sizeof(number), face, sib_hit_ch, key_value_of(sib_hit, sib_hit_ch));
        std::snprintf(tip, sizeof(tip), "%s %s at %.2f s\nClick and drag to edit %s directly.",
                      face ? face_slot_label(sib_hit_ch) : anim::kMoveCurveLabels[sib_hit_ch],
                      number, key_time(sib_hit),
                      face ? face_slot_label(sib_hit_ch) : anim::kMoveCurveLabels[sib_hit_ch]);
        k::ShowTooltip(tip);
    }
    if (curve_bezier_drag_.active && drag_shown >= 0) {
        auto& drag = curve_bezier_drag_;
        if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            drag = {};
        } else {
            double hx = 0, hy = 0;
            drag_ease_handle_2d(shown_handles[drag_shown].seg, drag.handle, io.MousePos, s,
                                anim::kBezierYMin, anim::kBezierYMax, hx, hy);
            drag.handles[drag.handle * 2] = float(hx);
            drag.handles[drag.handle * 2 + 1] = float(hy);
            if (IsMouseReleased(ImGuiMouseButton_Left)) {
                const float* h = drag.handles;
                const anim::BezierEase result = anim::quantize_bezier(h[0], h[1], h[2], h[3]);
                const float* o0 = drag.original;
                const bool changed = !result.same(anim::quantize_bezier(o0[0], o0[1], o0[2], o0[3]));
                const int owner = drag.segment;
                drag = {};
                if (editable && changed) {
                    if (anim::bezier_linear(result))
                        send_easing(owner, anim::Easing::Linear);
                    else if (result.same(anim::bezier_preset(anim::Easing::Smooth)))
                        send_easing(owner, anim::Easing::Smooth);
                    else {
                        if (d.send_pose(key_action, double(owner), {5, result.x1, result.y1, result.x2, result.y2})) {
                            auto* held = hold(2, owner);
                            held->handles[0] = result.x1; held->handles[1] = result.y1;
                            held->handles[2] = result.x2; held->handles[3] = result.y2;
                            if (plotted) {
                                double lo = curve_anim_view_[0], hi = curve_anim_view_[1];
                                for (double t : sample_times) {
                                    float v = 0;
                                    const bool ok =
                                        face ? sample_face_slot(*plotted, uid, channel, t, v)
                                             : anim::sample_curve(*plotted, false, uid, channel, t, v);
                                    if (ok) {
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
    const bool ruler_double_click = hovered && IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                                    (io.MousePos.x < a.x || io.MousePos.y > b.y) && !curve_bezier_drag_.active;
    if (ruler_double_click) {
        if (curve_anim_scrubbing_) {
            curve_anim_scrubbing_ = false;
            scene_sandbox_runtime::clear_anim_scrub();
        }
        request_fit();
    }
    const bool anim_scrub_ok = timeline && !state.playing && !state.attach_preview && !locked;
    const bool on_time_ruler = io.MousePos.y > b.y && io.MousePos.x >= a.x && io.MousePos.x <= b.x;
    const bool on_playhead = anim_scrub_ok && playhead_x >= a.x && playhead_x <= b.x &&
                             std::abs(io.MousePos.x - playhead_x) <= 9 * s &&
                             io.MousePos.y >= a.y - 4 * s && io.MousePos.y <= b.y;
    if (hovered && !ruler_double_click && !curve_anim_drag_.active && !curve_bezier_drag_.active &&
        !curve_anim_scrubbing_ && handle_hit < 0) {
        if (hit < 0 && sib_hit < 0 && anim_scrub_ok && (on_time_ruler || on_playhead))
            SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (IsMouseClicked(ImGuiMouseButton_Left)) {
            if ((hit >= 0 || sib_hit >= 0) && io.MousePos.x >= a.x && io.MousePos.y <= b.y + 2 * s) {
                const int target_hit = hit >= 0 ? hit : sib_hit;
                const unsigned target_ch = hit >= 0 ? channel : sib_hit_ch;
                if (hit < 0 && target_ch != channel_slot) {
                    channel_slot = target_ch;
                    // Keep the group's current Y window locked across this click so dragging
                    // the sibling dot begins smoothly without jumping.
                    curve_anim_view_key_ = (face ? 1u : 0u) | (target_ch << 1) |
                                           (keys.empty() ? 256u : 0u) |
                                           ((face_layer_id & 0x3FFu) << 10);
                    ClearActiveID();
                }
                curve_anim_key_ = target_hit;
                curve_anim_key_at_ = key_time(target_hit);
                if (anim_editable) {
                    curve_anim_drag_.active = true;
                    curve_anim_drag_.moved = false;
                    curve_anim_drag_.axis_lock = 0;
                    curve_anim_drag_.key = target_hit;
                    curve_anim_drag_.value = curve_anim_drag_.original_value = key_value_of(target_hit, target_ch);
                    curve_anim_drag_.time = curve_anim_drag_.original_time = key_time(target_hit);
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
        if (!timeline || IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            curve_anim_scrubbing_ = false;
            scene_sandbox_runtime::clear_anim_scrub();
        } else {
            const double fraction = std::clamp(
                double((io.MousePos.x - time_left) / std::max(1.f, time_right - time_left)), 0., 1.);
            const double t = std::clamp(t0 + view_span * fraction, 0.0, duration);
            scene_sandbox_runtime::set_anim_scrub(t);
            lite_shot_time_ = float(t);
            if (IsMouseReleased(ImGuiMouseButton_Left) || !IsMouseDown(ImGuiMouseButton_Left)) {
                curve_anim_scrubbing_ = false;
                scene_sandbox_runtime::clear_anim_scrub();
                send_anim_playhead(d, t);
            }
        }
    }
    if (curve_anim_drag_.active) {
        auto& drag = curve_anim_drag_;
        if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            drag = {};
        } else {
            const ImVec2 delta(io.MousePos.x - drag.mouse.x, io.MousePos.y - drag.mouse.y);
            if (!drag.moved && std::hypot(delta.x, delta.y) >= 3 * s) {
                drag.moved = true;
                // Latch single-axis lock so vertical value drags never accidentally shift
                // shared main pose/move key timing; hold Alt to adjust both simultaneously.
                drag.axis_lock = io.KeyAlt ? 0 : (std::abs(delta.y) >= std::abs(delta.x) ? 1 : 2);
            }
            if (drag.moved) {
                const bool free_2d = io.KeyAlt || drag.axis_lock == 0;
                const bool edit_val = free_2d || drag.axis_lock == 1;
                const bool edit_time = free_2d || drag.axis_lock == 2;
                double value = drag.original_value;
                if (edit_val) {
                    value = drag.original_value - double(delta.y) * (range.high - range.low) / std::max(1.f, b.y - a.y);
                    value = face ? std::round(value) : std::round(value * 100.0) / 100.0;
                    if (face) {
                        rig::Pose probe;
                        set_face_slot_value(probe, channel, float(value));
                        value = face_slot_value(probe, channel);
                    } else {
                        anim::MoveKey probe = timeline->moves[std::size_t(drag.key)];
                        anim::set_move_channel(probe, channel, float(value));
                        value = anim::move_channel(probe, channel);
                    }
                }
                drag.value = value;
                double time = drag.original_time;
                if (edit_time) {
                    time = std::clamp(drag.original_time + double(delta.x) * view_span / std::max(1.f, time_right - time_left),
                                      0.0, double(anim::kDurationMax));
                    if (io.KeyShift) {
                        double best = 8 * s, snapped = time;
                        auto snap = [&](double target) {
                            const double gap = std::abs(time_x(target) - time_x(time));
                            if (gap < best) {
                                best = gap;
                                snapped = target;
                            }
                        };
                        snap(now);
                        for (int index : keys)
                            if (index != drag.key)
                                snap(key_time(index));
                        time = snapped;
                    }
                    time = std::round(time * 1e4) / 1e4;
                    for (int index : keys)
                        if (index != drag.key && std::abs(key_time(index) - time) < 5e-3)
                            time = drag.time;
                }
                drag.time = time;
                SetMouseCursor(free_2d ? ImGuiMouseCursor_ResizeAll
                                       : (edit_val ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeEW));
                char num[32], pill[96];
                format_anim_value(num, sizeof(num), face, channel, drag.value);
                if (edit_val && edit_time)
                    std::snprintf(pill, sizeof(pill), "%s  %s  @ %.2f s",
                                  face ? face_slot_label(channel) : anim::kMoveCurveLabels[channel],
                                  num, drag.time);
                else if (edit_val)
                    std::snprintf(pill, sizeof(pill), "%s  %s",
                                  face ? face_slot_label(channel) : anim::kMoveCurveLabels[channel],
                                  num);
                else
                    std::snprintf(pill, sizeof(pill), "%.2f s", drag.time);
                const float pw = k::TextWidth(pill, k::Role::Small) * s + 14.f * s;
                const float ph = 20.f * s;
                const float px = std::clamp(io.MousePos.x + 12.f * s, box0.x + 4.f * s,
                                            std::max(box0.x + 4.f * s, box1.x - pw - 4.f * s));
                const float py = std::clamp(io.MousePos.y - ph - 8.f * s, box0.y + 4.f * s,
                                            std::max(box0.y + 4.f * s, box1.y - ph - 4.f * s));
                dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph),
                                  rail_theme::U32(19, 20, 23, 240), 4.f * s);
                dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph),
                            t::U32(t::border_default), 4.f * s, 0, s);
                k::PaintText(dl, k::Role::Small, pill, ImVec2(px + 7.f * s, py + 4.f * s), 12.f,
                             t::U32(t::text_primary));
            }
            if (IsMouseReleased(ImGuiMouseButton_Left)) {
                const bool retime = drag.moved && std::abs(drag.time - drag.original_time) > 1e-6;
                const bool revalue = drag.moved && drag.value != drag.original_value;
                const CurveAnimDrag released = drag;
                drag = {};
                if (anim_editable && (retime || revalue))
                    send_value(released.key, released.value, retime, released.time, released.original_time, true);
            }
        }
    }
    kara_curve_zoom_pan(!feather_busy && !was_dragging && !curve_anim_drag_.active &&
                            !curve_bezier_drag_.active && !curve_anim_scrubbing_,
                        hovered, time_left, time_right, 0.0, duration, .05, view_t0, view_t1,
                        curve_anim_panning_, curve_anim_pan_mouse_, curve_anim_pan_start_[0],
                        curve_anim_pan_start_[1], &curve_anim_time_full_);

    curve_ease_key_live_ = kara_is_dock_hot() && !io.WantTextInput && anim_editable && curve_anim_key_ >= 0;
    if (const int f9 = poll_curve_f9_ease(curve_ease_key_live_); f9 >= 0) {
        static constexpr anim::Easing kMap[3]{anim::Easing::Linear, anim::Easing::Smooth,
                                              anim::Easing::Step};
        send_easing(curve_anim_key_, kMap[f9]);
    }

    if (timeline)
        kara_draw_playhead(dl, L, playhead_x, box0.x, box1.x);

    kara_draw_side_resizer(dl, L, d);
    {
        bool prev_fitted = false;
        const double old_v0 = view_t0, old_v1 = view_t1;
        kara_draw_curve_preview(dl, L, d, 0.0, duration, view_t0, view_t1, now, anim_key_times, true, prev_fitted);
        if (prev_fitted)
            request_fit();
        else if (view_t0 != old_v0 || view_t1 != old_v1)
            curve_anim_time_full_ = (view_t1 - view_t0) >= duration - 1e-6;
    }

    const bool custom_ease = curve_anim_key_ >= 0 && key_bezier(curve_anim_key_).on;
    KaraCurveBottomArgs bargs;
    bargs.cam_idx = sel_pos;
    bargs.cam_count = int(keys.size());
    bargs.stepper_label = "Key";
    bargs.can_step_cam = !keys.empty();
    bargs.can_seek = timeline != nullptr && state.ready && !state.busy && !locked && !state.playing;
    bargs.ease_ok = anim_editable && curve_anim_key_ >= 0;
    bargs.ease_current = (curve_anim_key_ >= 0 && !custom_ease) ? int(key_easing(curve_anim_key_)) : -1;
    bargs.ease_custom = custom_ease || curve_bezier_drag_.active;
    bargs.can_undo = can_select && ((list.flags & 1u) != 0);
    bargs.can_redo = can_select && ((list.flags & 2u) != 0);
    bargs.playing = anim_now.playing;
    bargs.can_play = bargs.can_stop = can_anim_play;
    bargs.stage_loop_on = targs.loop_on;
    bargs.stage_loop_ok = targs.can_loop;
    const auto bact = kara_draw_curve_bottom(dl, L, d, state, bargs, curve_ease_rects_);
    if (bact.step_cam < 0 && !keys.empty())
        select_anim_key_pos(sel_pos > 0 ? sel_pos - 1 : 0);
    else if (bact.step_cam > 0 && !keys.empty())
        select_anim_key_pos(sel_pos >= 0 && sel_pos + 1 < int(keys.size()) ? sel_pos + 1 : int(keys.size()) - 1);
    if (bact.seek_here && timeline)
        send_anim_playhead(d, std::clamp(now, 0.0, duration));
    if (bact.ease_click >= 0 && bargs.ease_ok)
        send_easing(curve_anim_key_, anim::Easing(bact.ease_click));
    if (bact.undo_click)
        send_curve_undo_redo(list.revision, false);
    if (bact.redo_click)
        send_curve_undo_redo(list.revision, true);
    if (bact.play_click)
        toggle_anim_play();
    if (bact.loop_toggle && targs.can_loop)
        send_stage_loop(d, !targs.loop_on);
    k::EndRegion();
}

// Speed multiplier curve (DLYTME01 keys) on a log2 axis from 0.05x to 4x; action 242.
void OverlayPanel::draw_curve_speed_workspace(const EditorSnapshot& state,
                                              const EditorCameraList& list) {
    using namespace ImGui;
    namespace k = rail_kit;
    namespace t = rail_theme;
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
    const bool editable = timing != nullptr && can_select && !(collab && collab->view_only()) && !state.blender_exporting;
    const double shot = std::max(timing && timing->shot_duration > 0 ? timing->shot_duration : double(state.duration),
                                 sc::kSpeedKeyGap);
    static const std::vector<sc::Key> kNoKeys;
    const std::vector<sc::Key>& keys = timing ? timing->keys : kNoKeys;
    const int key_count = int(keys.size());

    if (speed_pending_frames_ > 0)
        --speed_pending_frames_;
    if (speed_pending_frames_ <= 0)
        speed_pending_time_ = -1;
    const bool count_changed = std::uint32_t(key_count) != speed_seen_keys_;
    bool time_drifted = false;
    if (speed_sel_ >= 0 && speed_sel_ < key_count && speed_seen_time_ >= 0) {
        const double cur_time = keys[std::size_t(speed_sel_)].time;
        if (speed_pending_time_ >= 0 && std::abs(cur_time - speed_pending_time_) <= 0.011) {
            speed_seen_time_ = cur_time;
            speed_pending_time_ = -1;
            speed_pending_frames_ = 0;
        } else if (std::abs(cur_time - speed_seen_time_) > 0.011) {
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
        return d.send_pose(EditorAction::SceneAnimSpeed, index, {double(op), a, b, c, 0, 0, 0});
    };
    static const char* const kEaseNames[sc::kEases]{"Linear", "Smooth", "Step"};

    const KaraCurveLayout L = compute_kara_curve_layout(
        o, s, std::max(720.f, GetWindowWidth() / s), std::max(260.f, GetWindowHeight() / s),
        d.bar_hidden_mask, d.bar_lane_h, curve_fullscreen_, true);
    k::BeginRegion(o, L.win_w);
    draw_dock_modes();

    const bool selected = speed_sel_ >= 0 && speed_sel_ < key_count, idle = !speed_drag_.active;
    const auto pg = compute_curve_play_gate(state, matching, locked, cinematic_preparing_);
    auto toggle_play = [&] {
        toggle_curve_playback(state, list, pg.stage_tl.get(), pg.can_stage_play,
                              pg.can_replay_play, pg.can_stop_replay, false);
    };
    const bool speed_space_ok =
        ((state.ready && !state.busy) || pg.can_stop_replay) && !locked && !speed_drag_.active;
    if (poll_overlay_space(state, GetID("##curve-speed-space"), speed_space_ok))
        toggle_play();
    poll_curve_cinematic_prepare(state, list, matching, locked);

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
    targs.playing = pg.is_playing;
    targs.can_play = state.stage ? pg.can_stage_play : (pg.can_replay_play || pg.can_stop_replay);
    targs.can_step = can_select;
    targs.loop_on = state.stage && pg.stage_tl != nullptr && pg.stage_tl->loop;
    targs.can_loop = state.stage && pg.stage_tl != nullptr && state.ready && !state.busy && !locked && !state.playing;
    targs.is_speed = true;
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
    else if (tact.transport_click == 5 && targs.can_loop)
        send_stage_loop(d, !targs.loop_on);

    const auto rres = kara_draw_curve_ruler(dl, L, 0.0, shot, 0.0, shot, can_select && idle);
    if (rres.start_scrub) {
        const double frac = std::clamp(
            double((io.MousePos.x - L.pt(L.time_left, 0.f).x) /
                   std::max(1.f, L.pt(L.time_right - L.time_left, 0.f).x - L.o.x)),
            0.0, 1.0);
        lite_shot_time_ = float(std::clamp(frac * shot, 0.0, shot));
    }

    {
        const auto cuts = editor_camera_cuts_snapshot();
        std::vector<double> ctimes;
        if (graph && graph->enabled()) {
            ctimes.reserve(graph->graph_keys().size());
            for (const auto& gk : graph->graph_keys())
                ctimes.push_back(gk.time);
        }
        const int clicked = kara_draw_curve_cams(
            dl, L, d, cuts ? cuts->name(cuts->active) : "Cam A", true, ctimes,
            graph && state.selected_camera < ctimes.size() ? int(state.selected_camera) : -1,
            0.0, shot, can_select);
        if (clicked >= 0 && std::size_t(clicked) < ctimes.size()) {
            lite_shot_time_ = float(ctimes[std::size_t(clicked)]);
            if (graph && unsigned(clicked) != state.selected_camera)
                request_curve(EditorAction::SelectCurveCamera, *graph, unsigned(clicked));
        }
    }

    dl->AddLine(L.pt(L.left_x, L.graph_bot), L.pt(L.track_end, L.graph_bot), t::U32(t::border_default), s);
    kara_draw_cam_group_list(dl, L, curve_group_, curve_group_rects_, [&](int gi) {
        speed_drag_ = {};
        ClearActiveID();
        curve_group_ = gi;
    });

    {
        auto format_sec = [](char* out, std::size_t cap, double secs) {
            if (secs < 100.0)
                std::snprintf(out, cap, "%.1f s", secs);
            else {
                const int whole = int(std::lround(secs));
                std::snprintf(out, cap, "%d:%02d", whole / 60, whole % 60);
            }
        };
        const float cx = L.left_x + 64.f, cw = 76.f, y0 = L.graph_y + 10.f;
        k::PaintText(dl, k::Role::Small, "Key", L.pt(cx, y0 + 5.f), 13.f, t::U32(t::text_muted));
        {
            const bool value_off = !editable || !selected || speed_drag_.active;
            const double published =
                selected ? (speed_drag_.active ? speed_drag_.speed : keys[std::size_t(speed_sel_)].speed) : 1.0;
            auto& n = d.number("##speed-value", published);
            BeginDisabled(value_off);
            SetCursorScreenPos(L.pt(cx + 28.f, y0 + 1.f));
            SetNextItemWidth((cw - 28.f) * s);
            {
                ScopedInlineDragStyle drag_style(
                    s, selected ? ImVec4(0.95f, 0.95f, 0.97f, 1.f) : ImVec4(0.55f, 0.55f, 0.58f, 1.f), 3.f);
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
            }
            EndDisabled();
        }
        char shot_s[24], out_s[24];
        format_sec(shot_s, sizeof(shot_s), shot);
        format_sec(out_s, sizeof(out_s), out_total);
        auto draw_row = [&](float ry, const char* lbl, const char* val, ImU32 vcol, ImVec4& rect) {
            k::PaintText(dl, k::Role::Small, lbl, L.pt(cx, ry + 5.f), 13.f, t::U32(t::text_muted));
            k::PaintText(dl, k::Role::Small, val,
                         L.pt(cx + cw - k::TextWidth(val, k::Role::Small), ry + 5.f), 13.f, vcol);
            const ImVec2 p0 = L.pt(cx, ry), p1 = L.pt(cx + cw, ry + 22.f);
            rect = ImVec4(p0.x, p0.y, p1.x, p1.y);
        };
        draw_row(L.graph_y + 36.f, "Path", shot_s, t::U32(t::text_hover), speed_rects_[3]);
        draw_row(L.graph_y + 62.f, "Plays", out_s,
                 t::U32(shown.empty() ? t::text_muted : t::text_primary), speed_rects_[4]);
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

    const ImVec2 box0 = L.pt(L.track_x, L.graph_y), box1 = L.pt(L.track_end, L.graph_bot);
    const ImVec2 a(box0.x, box0.y + 10.f * s), b(box1.x, box1.y - 10.f * s);
    speed_rects_[5] = ImVec4(a.x, a.y, b.x, b.y);
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-speed-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    dl->AddRectFilled(box0, box1, rail_theme::U32(15, 16, 18, 255));
    const float time_left = L.pt(L.time_left, 0.f).x, time_right = L.pt(L.time_right, 0.f).x;
    auto time_x = [&](double time) { return time_left + float(time / shot) * (time_right - time_left); };
    auto x_time = [&](float x) {
        return std::clamp(double((x - time_left) / std::max(1.f, time_right - time_left)) * shot, 0.0, shot);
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
    {
        static constexpr struct { double speed; const char* label; bool label_it; } kGrid[]{
            {.05, "0.05x", true}, {.25, "0.25x", true}, {.5, "0.5x", false}, {2, "2x", false}, {4, "4x", true}};
        for (const auto& line : kGrid) {
            const float y = speed_y(line.speed);
            dl->AddLine(ImVec2(box0.x, y), ImVec2(box1.x, y), rail_theme::U32(28, 28, 31, 255), s);
            if (line.label_it)
                k::PaintText(dl, k::Role::Small, line.label,
                             ImVec2(L.pt(L.track_x - 8.f - k::TextWidth(line.label, k::Role::Small), 0.f).x,
                                    y - 6.f * s), 11.f, rail_theme::U32(111, 111, 120, 255));
        }
        const float y1 = speed_y(1.0);
        if (shown.empty())
            dl->AddLine(ImVec2(box0.x, y1), ImVec2(box1.x, y1), rail_theme::U32(93, 93, 93, 255), s);
        else
            for (float x = box0.x; x < box1.x; x += 10 * s)
                dl->AddLine(ImVec2(x, y1), ImVec2(std::min(box1.x, x + 6 * s), y1),
                            rail_theme::U32(93, 93, 93, 255), s);
        k::PaintText(dl, k::Role::Small, "1x",
                     ImVec2(L.pt(L.track_x - 8.f - k::TextWidth("1x", k::Role::Small), 0.f).x, y1 - 6.f * s),
                     11.f, t::U32(t::text_muted));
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
        k::PaintText(dl, k::Role::Small, hint,
                     ImVec2((box0.x + box1.x - k::TextWidth(hint, k::Role::Small) * s) * 0.5f,
                            speed_y(1.0) - 22.f * s), 13.f, t::U32(t::text_dim));
    } else {
        const auto pts = sc::points(shown.data(), shown.size(), shot);
        std::vector<ImVec2> line;
        line.reserve(pts.size());
        for (const auto& p : pts)
            line.emplace_back(time_x(p.t), speed_y(p.s));
        dl->AddPolyline(line.data(), int(line.size()), kSpeedSilver, ImDrawFlags_None, 1.5f * s);
    }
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

    kara_draw_playhead(dl, L, time_x(now), box0.x, box1.x);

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
                const double high = i + 1 < keys.size() ? keys[i + 1].time - sc::kSpeedKeyGap
                                                        : std::max(shot, keys.back().time);
                const double time = io.KeyShift ? drag.press_time
                                                : drag.press_time + double(dx / std::max(1.f, time_right - time_left)) * shot;
                drag.time = std::round(std::clamp(time, std::min(low, high), std::max(low, high)) * 10000.0) / 10000.0;
                double speed = std::round(std::clamp(y_speed(io.MousePos.y), sc::kSpeedMin, sc::kSpeedMax) * 100.0) / 100.0;
                if (std::abs(speed - 1.0) <= 0.03)
                    speed = 1.0;
                drag.speed = std::clamp(speed, sc::kSpeedMin, sc::kSpeedMax);
                SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            }
            if (!IsMouseDown(ImGuiMouseButton_Left)) {
                if (drag.moved && (drag.time != drag.press_time || drag.speed != drag.press_speed)) {
                    if (send(double(drag.index), sc::kOpEdit, drag.time, drag.speed)) {
                        speed_pending_time_ = drag.time;
                        speed_pending_frames_ = 60;
                    }
                }
                drag = {};
            }
        }
    } else if (hovered && IsMouseDoubleClicked(ImGuiMouseButton_Left) && hover_key < 0) {
        if (editable && key_count < int(sc::kMaxKeys))
            send(0, sc::kOpAdd, std::round(x_time(io.MousePos.x) * 10000.0) / 10000.0, 0, double(sc::kEaseSmooth));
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
            if (state.stage && pg.stage_tl)
                send_anim_playhead(d, std::clamp(t_new, 0.0, double(pg.stage_tl->duration)));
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
        std::snprintf(tip, sizeof(tip), "%.2f s \xC2\xB7 %.2fx", speed_drag_.time, speed_drag_.speed);
        k::ShowTooltip(tip);
    }
    if (kara_is_dock_hot() && !io.WantTextInput && editable && selected && idle &&
        (IsKeyPressed(ImGuiKey_Delete, false) || IsKeyPressed(ImGuiKey_Backspace, false)) &&
        send(double(speed_sel_), sc::kOpDelete))
        speed_sel_ = -1;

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

    KaraCurveBottomArgs bargs;
    bargs.cam_idx = (graph && state.selected_camera < state.camera_count) ? int(state.selected_camera) : -1;
    bargs.cam_count = int(state.camera_count);
    bargs.can_step_cam = can_select && state.camera_count > 0;
    bargs.can_seek = state.ready && !state.busy && !locked && !state.playing && !state.attach_preview && matching;
    bargs.ease_ok = editable && idle && selected;
    bargs.ease_current = selected ? int(keys[std::size_t(speed_sel_)].ease) : -1;
    bargs.ease_labels[1] = "Smooth";
    bargs.can_undo = can_select && ((list.flags & 1u) != 0);
    bargs.can_redo = can_select && ((list.flags & 2u) != 0);
    bargs.playing = pg.is_playing;
    bargs.can_play = state.stage ? pg.can_stage_play : pg.can_replay_play;
    bargs.can_stop = state.stage ? pg.can_stage_play : pg.can_stop_replay;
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
    if (bact.undo_click)
        send_curve_undo_redo(list.revision, false);
    if (bact.redo_click)
        send_curve_undo_redo(list.revision, true);
    if (bact.play_click)
        toggle_play();
    if (bact.loop_toggle && targs.can_loop)
        send_stage_loop(d, !targs.loop_on);
    k::EndRegion();
}
}
