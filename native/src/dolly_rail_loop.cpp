// B-12: the replay loop region and bookmarks on Kara's transport dock. The
// shaded In / Out span with its bracket handles and bookmark flags on the
// Replay timeline (read-only on an anchored Campaths shot), the mini-map band
// and pips, the bottom-row pills with the readout / Resume chip, and the
// bookmark popup. Everything reads DLYDWS01 (editor_demo_workspace_snapshot)
// and only draws while it is available, never in a Stage.
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace dolly {
namespace {
namespace dw = ::demo_workspace_wire;
namespace k = rail_kit;
namespace t = rail_theme;

constexpr float kRulerY = 54.f, kRulerH = 20.f;
constexpr float kLaneY = 76.f, kLaneH = 30.f;
constexpr float kBarY = 111.f;
constexpr float kRowY = 141.f;

void loop_mmss(double seconds, char* out, std::size_t cap) {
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

ImVec4 marker_color(unsigned index, float alpha = 1.f) {
    const std::uint32_t rgb = dw::kMarkerRgb[index < dw::kMarkerColors ? index : 0];
    return ImVec4(float((rgb >> 16) & 0xFF) / 255.f, float((rgb >> 8) & 0xFF) / 255.f,
                  float(rgb & 0xFF) / 255.f, alpha);
}

ImVec4 alpha_of(const ImVec4& c, float a) {
    return ImVec4(c.x, c.y, c.z, c.w * a);
}

ImVec4 last_item_rect() {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    return ImVec4(a.x, a.y, b.x, b.y);
}

// In / Out as the transport shows them: the published points, the live drag
// value in place of the dragged one.
struct LoopPoints {
    bool has_in = false, has_out = false;
    std::int64_t in = 0, out = 0;
    bool complete() const noexcept {
        return has_in && has_out && out > in;
    }
};
LoopPoints loop_points(const dw::Snapshot& ws, int drag, std::int64_t drag_tick) {
    LoopPoints p;
    p.has_in = ws.has_in();
    p.has_out = ws.has_out();
    p.in = ws.in_tick;
    p.out = ws.out_tick;
    if (drag == 1) {
        p.has_in = true;
        p.in = drag_tick;
    } else if (drag == 2) {
        p.has_out = true;
        p.out = drag_tick;
    }
    return p;
}

using Frame = ReplayLoopFrame;
// Ticks in the frame's view units (shot seconds on an anchored Campaths shot).
double view_of_tick(const Frame& f, double tick) {
    return f.shot ? (tick - f.start_tick) / std::max(1.0, f.tick_rate) : tick;
}
float x_of_view(const Frame& f, double v) {
    const double span = std::max(1e-9, f.view_end - f.view_start);
    return f.track_x0 + float((v - f.view_start) / span) * (f.track_x1 - f.track_x0);
}
float x_of_tick(const Frame& f, double tick) {
    return x_of_view(f, view_of_tick(f, tick));
}
double tick_of_x(const Frame& f, float x) {
    const double span = std::max(1e-9, f.view_end - f.view_start);
    const double v =
        f.view_start + double(x - f.track_x0) / std::max(1.f, f.track_x1 - f.track_x0) * span;
    return f.shot ? f.start_tick + v * std::max(1.0, f.tick_rate) : v;
}

void tick_label(const Frame& f, std::int64_t tick, char* out, std::size_t cap) {
    if (f.have_rate) {
        char mmss[24];
        loop_mmss(double(tick) / f.tick_rate, mmss, sizeof(mmss));
        std::snprintf(out, cap, "%s \xC2\xB7 tick %lld", mmss, static_cast<long long>(tick));
    } else {
        std::snprintf(out, cap, "tick %lld", static_cast<long long>(tick));
    }
}

// Shift while dragging a bracket: the nearest kill marker or bookmark within
// 6 px of the pointer, else `tick`.
std::int64_t snap_tick(const Frame& f, const dw::Snapshot& ws, std::int64_t tick, float mx) {
    std::int64_t best = tick;
    float best_d = 6.f;
    auto consider = [&](std::int64_t candidate) {
        const float d = std::abs(x_of_tick(f, double(candidate)) - mx);
        if (d <= best_d) {
            best_d = d;
            best = candidate;
        }
    };
    if (f.events)
        for (unsigned i = 0; i < f.events->count && i < kReplayKills; ++i)
            if (replay_event_kind(f.events->kills[i], f.player_filter) != ReplayEventKind::Hidden)
                consider(f.events->kills[i].tick);
    for (std::uint32_t i = 0; i < ws.marker_count && i < dw::kMaxMarkers; ++i)
        consider(ws.markers[i].tick);
    return best;
}

// The label a bookmark shows: its text, else "Bookmark".
const char* marker_text(const dw::Marker& m) {
    return m.label[0] ? m.label : "Bookmark";
}
} // namespace

void OverlayPanel::draw_replay_loop_handles(const EditorSnapshot& state, const ReplayLoopFrame& fr) {
    (void)state;
    loop_rects_[kLoopInHandle] = loop_rects_[kLoopOutHandle] = ImVec4();
    const auto ws = loop_ws_;
    if (!ws || (fr.shot && !fr.have_rate)) {
        loop_drag_ = 0;
        return;
    }
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = fr.s;
    auto screen = [&](float x, float y) { return ImVec2(fr.origin.x + x * s, fr.origin.y + y * s); };
    if (loop_drag_ && !fr.editable) {
        loop_drag_ = 0;
        ImGui::ClearActiveID();
    }
    const LoopPoints p = loop_points(*ws, loop_drag_, loop_drag_tick_);
    const float xi = x_of_tick(fr, double(p.in)), xo = x_of_tick(fr, double(p.out));
    const auto h = dw::handle_layout(p.has_in, xi, p.has_out, xo, fr.track_x0, fr.track_x1);
    for (int which = 1; which <= 2; ++which) {
        const dw::Span hit = which == 1 ? h.in_hit : h.out_hit;
        if (!hit.valid())
            continue;
        ImGui::SetCursorScreenPos(screen(hit.x0, kRulerY));
        ImGui::InvisibleButton(which == 1 ? "##loop-in-handle" : "##loop-out-handle",
                               ImVec2(std::max(1.f, (hit.x1 - hit.x0) * s), kRulerH * s),
                               ImGuiButtonFlags_MouseButtonLeft);
        ++loop_items_;
        loop_rects_[which == 1 ? kLoopInHandle : kLoopOutHandle] = last_item_rect();
        const bool hovered = ImGui::IsItemHovered();
        const std::int64_t published = which == 1 ? p.in : p.out;
        if (ImGui::IsItemActivated() && fr.editable) {
            loop_drag_ = which;
            loop_drag_tick_ = published;
        }
        if (loop_drag_ == which) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                // Esc or right-click cancels: nothing is sent.
                loop_drag_ = 0;
                ImGui::ClearActiveID();
            } else if (ImGui::IsItemActive()) {
                const float mx =
                    std::clamp((io.MousePos.x - fr.origin.x) / s, fr.track_x0, fr.track_x1);
                std::int64_t tick = std::llround(tick_of_x(fr, mx));
                if (io.KeyShift)
                    tick = snap_tick(fr, *ws, tick, mx);
                loop_drag_tick_ =
                    which == 1 ? dw::clamp_drag_in(tick, p.has_out, p.out, fr.min_tick, fr.max_tick)
                               : dw::clamp_drag_out(tick, p.has_in, p.in, fr.min_tick, fr.max_tick);
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            } else {
                // Released: one commit for the whole drag.
                const std::int64_t in = which == 1 ? loop_drag_tick_ : std::int64_t(ws->in_tick);
                const std::int64_t out = which == 2 ? loop_drag_tick_ : std::int64_t(ws->out_tick);
                const bool moved = which == 1 ? (!ws->has_in() || in != std::int64_t(ws->in_tick))
                                              : (!ws->has_out() || out != std::int64_t(ws->out_tick));
                loop_drag_ = 0;
                if (moved) {
                    if (ws->has_in() && ws->has_out()) {
                        CameraPose pose{};
                        pose[0] = double(in);
                        pose[1] = double(out);
                        d.send(EditorAction::SetLoopRange, 0, &pose);
                    } else {
                        d.send(which == 1 ? EditorAction::SetLoopIn : EditorAction::SetLoopOut,
                               double(which == 1 ? in : out));
                    }
                }
            }
        } else if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && fr.editable) {
                d.send(which == 1 ? EditorAction::SetLoopIn : EditorAction::SetLoopOut, -1.0);
            } else {
                char at[64], tip[160];
                tick_label(fr, published, at, sizeof(at));
                std::snprintf(tip, sizeof(tip), "%s %s - drag to move, right-click to clear",
                              which == 1 ? "In" : "Out", at);
                k::ShowTooltip(tip);
            }
        }
    }
    // A bracket scrolled out of the zoomed view: an edge chevron that pans to it.
    for (int which = 1; which <= 2; ++which) {
        const dw::Span chevron = which == 1 ? h.in_chevron : h.out_chevron;
        if (!chevron.valid())
            continue;
        ImGui::SetCursorScreenPos(screen(chevron.x0, kRulerY));
        if (ImGui::InvisibleButton(which == 1 ? "##loop-in-chevron" : "##loop-out-chevron",
                                   ImVec2((chevron.x1 - chevron.x0) * s, kRulerH * s))) {
            const float width = timeline_view_end_ - timeline_view_start_;
            const float target = float(view_of_tick(fr, double(which == 1 ? p.in : p.out)));
            const float start = std::clamp(target - width * .5f, fr.range_min,
                                           fr.range_min + fr.full_range - width);
            timeline_view_start_ = start;
            timeline_view_end_ = start + width;
        }
        ++loop_items_;
        if (ImGui::IsItemHovered())
            k::ShowTooltip(which == 1 ? "Loop In is off view - click to show it."
                                      : "Loop Out is off view - click to show it.");
    }
}

bool OverlayPanel::draw_replay_loop_lane(const EditorSnapshot& state, const ReplayLoopFrame& fr,
                                         bool& seeked) {
    seeked = false;
    const auto ws = loop_ws_;
    if (!ws)
        return false;
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    auto* dl = ImGui::GetWindowDrawList();
    const float s = fr.s;
    auto screen = [&](float x, float y) { return ImVec2(fr.origin.x + x * s, fr.origin.y + y * s); };
    const LoopPoints p = loop_points(*ws, loop_drag_, loop_drag_tick_);
    const bool on = ws->loop_on(), held = ws->loop_held();
    dl->PushClipRect(screen(fr.track_x0, kRulerY), screen(fr.track_x1, kLaneY + kLaneH), true);
    // Shaded span (complete region) under the kill markers and the playhead.
    if (p.complete()) {
        const float xi = std::max(fr.track_x0, x_of_tick(fr, double(p.in)));
        const float xo = std::min(fr.track_x1, x_of_tick(fr, double(p.out)));
        if (xo > xi) {
            const ImVec4 fill = held && on ? alpha_of(t::accent_default, .08f)
                                : on       ? alpha_of(t::accent_default, .16f)
                                           : alpha_of(t::text_muted, .10f);
            dl->AddRectFilled(screen(xi, kLaneY), screen(xo, kLaneY + kLaneH), t::U32(fill));
            if (held && on) {
                // 4 px diagonal hatch while a shot plays, records or exports.
                dl->PushClipRect(screen(xi, kLaneY), screen(xo, kLaneY + kLaneH), true);
                const ImU32 hatch = t::U32(alpha_of(t::accent_default, .22f));
                for (float hx = xi - kLaneH; hx < xo; hx += 4.f)
                    dl->AddLine(screen(hx, kLaneY + kLaneH), screen(hx + kLaneH, kLaneY), hatch, s);
                dl->PopClipRect();
            }
            dl->AddRectFilled(screen(xi, kRulerY + kRulerH - 4.f), screen(xo, kRulerY + kRulerH),
                              t::U32(alpha_of(t::accent_default, .55f)));
            ++loop_items_;
        }
    }
    // Bracket handles: a literal [ and ], 2 px stems with 6 px serifs pointing
    // into the region. A lone point draws at 60 %.
    auto bracket = [&](float x, bool in, float alpha, bool hot) {
        if (x < fr.track_x0 - 1.f || x > fr.track_x1 + 1.f)
            return;
        const ImU32 col = t::U32(hot ? t::accent_hover : alpha_of(t::accent_default, alpha));
        const float dir = in ? 1.f : -1.f;
        dl->AddRectFilled(screen(x - 1.f, kRulerY), screen(x + 1.f, kLaneY + kLaneH), col);
        for (const float y : {kRulerY, kLaneY + kLaneH - 2.f}) {
            const float a = in ? x - 1.f : x + 1.f, b = a + dir * 6.f;
            dl->AddRectFilled(screen(std::min(a, b), y), screen(std::max(a, b), y + 2.f), col);
        }
        ++loop_items_;
    };
    const float alpha = p.complete() ? (on ? 1.f : .6f) : .6f;
    auto hot_rect = [&](unsigned slot) {
        const ImVec4 r = loop_rects_[slot];
        return r.z > r.x && io.MousePos.x >= r.x && io.MousePos.x <= r.z &&
               io.MousePos.y >= r.y && io.MousePos.y <= r.w;
    };
    if (p.has_in)
        bracket(x_of_tick(fr, double(p.in)), true, alpha,
                loop_drag_ == 1 || hot_rect(kLoopInHandle));
    if (p.has_out)
        bracket(x_of_tick(fr, double(p.out)), false, alpha,
                loop_drag_ == 2 || hot_rect(kLoopOutHandle));
    // Bookmarks: a 7 x 6 downward flag at the lane top and a faint stem, both
    // in the bookmark's colour, under the kill markers' lines.
    int hovered_flag = -1;
    float best = 6.f * s;
    const bool window_hovered =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const std::uint32_t count = std::min(ws->marker_count, dw::kMaxMarkers);
    for (std::uint32_t i = 0; i < count; ++i) {
        const dw::Marker& m = ws->markers[i];
        const double v = view_of_tick(fr, double(m.tick));
        if (v < fr.view_start || v > fr.view_end)
            continue;
        const float x = x_of_view(fr, v);
        const ImU32 col = t::U32(marker_color(m.color));
        const ImVec2 c = screen(x, kLaneY);
        dl->AddTriangleFilled(ImVec2(c.x - 3.5f * s, c.y), ImVec2(c.x + 3.5f * s, c.y),
                              ImVec2(c.x, c.y + 6.f * s), col);
        dl->AddLine(screen(x, kLaneY + 6.f), screen(x, kLaneY + kLaneH),
                    t::U32(marker_color(m.color, .35f)), s);
        ++loop_items_;
        if (!fr.shot && window_hovered && io.MousePos.y >= fr.origin.y + kLaneY * s &&
            io.MousePos.y <= fr.origin.y + (kLaneY + 8.f) * s &&
            std::abs(io.MousePos.x - c.x) <= best) {
            best = std::abs(io.MousePos.x - c.x);
            hovered_flag = int(i);
        }
    }
    if (hovered_flag >= 0) {
        const dw::Marker& m = ws->markers[hovered_flag];
        const ImVec2 c = screen(x_of_tick(fr, double(m.tick)), kLaneY);
        dl->AddTriangle(ImVec2(c.x - 4.5f * s, c.y), ImVec2(c.x + 4.5f * s, c.y),
                        ImVec2(c.x, c.y + 7.5f * s), t::U32(t::text_primary), s);
    }
    dl->PopClipRect();

    // Off-view brackets: 5 px accent chevrons pinned just outside the ruler.
    if (!fr.shot || fr.have_rate) {
        const auto h = dw::handle_layout(p.has_in, x_of_tick(fr, double(p.in)), p.has_out,
                                         x_of_tick(fr, double(p.out)), fr.track_x0, fr.track_x1);
        for (const auto& [edge, span] : {std::pair{h.in_edge, h.in_chevron},
                                         std::pair{h.out_edge, h.out_chevron}}) {
            if (!edge)
                continue;
            const float cx = (span.x0 + span.x1) * .5f, cy = kRulerY + kRulerH * .5f;
            const float dx = edge < 0 ? -2.5f : 2.5f;
            dl->AddTriangleFilled(screen(cx + dx, cy), screen(cx - dx, cy - 5.f),
                                  screen(cx - dx, cy + 5.f), t::U32(t::accent_default));
        }
    }

    // Drag readout bubble above the ruler, following the handle.
    if (loop_drag_) {
        char at[64];
        tick_label(fr, loop_drag_tick_, at, sizeof(at));
        const float w = std::ceil(k::TextWidth(at, k::Role::Small) + 14.f);
        const float x = std::clamp(x_of_tick(fr, double(loop_drag_tick_)) - w * .5f,
                                   fr.track_x0, fr.track_x1 - w);
        dl->AddRectFilled(screen(x, kRulerY - 21.f), screen(x + w, kRulerY - 3.f),
                          t::U32(t::bg_field), 4.f * s);
        dl->AddRect(screen(x, kRulerY - 21.f), screen(x + w, kRulerY - 3.f),
                    t::U32(t::accent_default), 4.f * s, 0, s);
        k::PaintText(dl, k::Role::Small, at, screen(x + 7.f, kRulerY - 19.f), 14,
                     t::U32(t::text_primary));
    }

    if (hovered_flag < 0)
        return false;
    const dw::Marker& m = ws->markers[hovered_flag];
    const bool can_seek = !state.playing && !state.attach_preview;
    char at[64], tip[200];
    tick_label(fr, m.tick, at, sizeof(at));
    std::snprintf(tip, sizeof(tip), "%s \xC2\xB7 %s - %s", marker_text(m), at,
                  can_seek ? "click to jump, right-click for options" : "right-click for options");
    if (!k::LastTooltip(nullptr))
        k::ShowTooltip(tip);
    if (can_seek && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        GImGui->ActiveIdHasBeenEditedBefore = GImGui->ActiveIdHasBeenEditedThisFrame = false;
        ImGui::ClearActiveID();
        lite_replay_dragging_ = false;
        timeline_ruler_scrubbing_ = false;
        seeked = true;
        d.send(EditorAction::SeekReplayTick, double(m.tick));
    } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && fr.editable) {
        loop_popup_request_ = true;
        loop_popup_focus_ = true;
        loop_popup_tick_ = m.tick;
        loop_popup_color_ = m.color;
        std::memcpy(loop_popup_label_, m.label, sizeof(loop_popup_label_));
    }
    return true;
}

void OverlayPanel::draw_replay_loop_minimap(const ReplayLoopFrame& fr) {
    const auto ws = loop_ws_;
    if (!ws)
        return;
    auto* dl = ImGui::GetWindowDrawList();
    const float s = fr.s;
    auto screen = [&](float x, float y) { return ImVec2(fr.origin.x + x * s, fr.origin.y + y * s); };
    const float track_w = fr.track_x1 - fr.track_x0;
    auto bar_x = [&](double tick) {
        const float frac = std::clamp(
            float((view_of_tick(fr, tick) - fr.range_min) / std::max(1e-4f, fr.full_range)), 0.f, 1.f);
        return fr.track_x0 + frac * track_w;
    };
    const LoopPoints p = loop_points(*ws, loop_drag_, loop_drag_tick_);
    if (p.complete()) {
        const float xi = bar_x(double(p.in));
        const float xo = std::max(xi + 1.f, bar_x(double(p.out)));
        dl->AddRectFilled(screen(xi, kBarY + 2.f), screen(xo, kBarY + 11.f),
                          t::U32(alpha_of(t::accent_default, ws->loop_on() ? .30f : .15f)));
        ++loop_items_;
    }
    const std::uint32_t count = std::min(ws->marker_count, dw::kMaxMarkers);
    for (std::uint32_t i = 0; i < count; ++i) {
        const double v = view_of_tick(fr, double(ws->markers[i].tick));
        if (v < fr.range_min || v > fr.range_min + fr.full_range)
            continue;
        const float x = bar_x(double(ws->markers[i].tick));
        dl->AddLine(screen(x, kBarY + 3.f), screen(x, kBarY + 10.f),
                    t::U32(marker_color(ws->markers[i].color)), s);
        ++loop_items_;
    }
}

void OverlayPanel::draw_replay_loop_pills(const EditorSnapshot& state, const ReplayLoopFrame& fr) {
    for (unsigned slot = kLoopInPill; slot <= kLoopResumeClose; ++slot)
        loop_rects_[slot] = ImVec4();
    const auto ws = loop_ws_;
    if (!ws)
        return;
    auto& d = *rail_design_;
    auto* dl = ImGui::GetWindowDrawList();
    const float s = fr.s;
    auto screen = [&](float x, float y) { return ImVec2(fr.origin.x + x * s, fr.origin.y + y * s); };
    // Campaths keeps Seek here at 105..188: everything shifts +93 and the
    // readout shrinks to 54 px.
    const float dx = fr.shot ? 93.f : 0.f;
    const bool can = fr.editable;
    const std::int64_t cursor = replay_loop_cursor_tick(state);
    const LoopPoints p = loop_points(*ws, loop_drag_, loop_drag_tick_);
    char key[32], tip[256];
    auto chord_tip = [&](ReplayKey which, const char* text) {
        replay_key_label(which, key, sizeof(key));
        if (key[0])
            std::snprintf(tip, sizeof(tip), "%s (%s).", text, key);
        else
            std::snprintf(tip, sizeof(tip), "%s.", text);
        k::ItemTooltip(tip);
    };
    auto divider = [&](float x) {
        dl->AddRectFilled(screen(x, 145.f), screen(x + 1.f, 167.f), t::U32(t::border_default));
        ++loop_items_;
    };
    // An accent bar inside a set point's pill.
    auto set_mark = [&] {
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        dl->AddRectFilled(ImVec2(a.x + 12.f * s, b.y - 5.f * s), ImVec2(b.x - 12.f * s, b.y - 3.f * s),
                          t::U32(t::accent_default), s);
    };

    divider(178.f + dx);
    // In / Out at the playhead.
    k::At(186.f + dx, kRowY);
    if (k::Button("In##loop-in", 44, p.has_in ? k::Btn::Field : k::Btn::Secondary, !can) && can)
        d.send(EditorAction::SetLoopIn, double(cursor));
    loop_rects_[kLoopInPill] = last_item_rect();
    ++loop_items_;
    if (p.has_in)
        set_mark();
    chord_tip(ReplayKey::LoopIn, "Set the loop In point at the playhead");
    k::At(234.f + dx, kRowY);
    if (k::Button("Out##loop-out", 48, p.has_out ? k::Btn::Field : k::Btn::Secondary, !can) && can)
        d.send(EditorAction::SetLoopOut, double(cursor));
    loop_rects_[kLoopOutPill] = last_item_rect();
    ++loop_items_;
    if (p.has_out)
        set_mark();
    chord_tip(ReplayKey::LoopOut, "Set the loop Out point at the playhead");
    // Loop toggle: Primary while on (faded while held), off until complete.
    {
        const bool on = ws->loop_on();
        const bool held = on && ws->loop_held();
        if (held)
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * .55f);
        k::At(286.f + dx, kRowY);
        const bool pressed = k::Button("Loop##loop-toggle", 58,
                                       on ? k::Btn::Primary : k::Btn::Secondary,
                                       !can || !p.complete());
        if (held)
            ImGui::PopStyleVar();
        loop_rects_[kLoopTogglePill] = last_item_rect();
        ++loop_items_;
        if (pressed && can && p.complete())
            d.send(EditorAction::ToggleLoopRegion, 2.0);
        if (held)
            k::ItemTooltip("Paused while a shot plays or records.");
        else if (!p.complete())
            chord_tip(ReplayKey::LoopToggle, "Set In ([) and Out (]) first, then loop the region");
        else
            chord_tip(ReplayKey::LoopToggle, "Loop the replay between In and Out");
    }
    k::At(348.f + dx, kRowY);
    const bool any_point = p.has_in || p.has_out;
    if (k::Button("Clear##loop-clear", 54, k::Btn::Quiet, !can || !any_point) && can && any_point)
        d.send(EditorAction::ClearLoopRegion, 0.0);
    loop_rects_[kLoopClearPill] = last_item_rect();
    ++loop_items_;
    chord_tip(ReplayKey::LoopClear, "Clear In, Out and the loop");
    divider(410.f + dx);
    // Bookmarks: add at the playhead, jump to the previous / next one.
    const std::uint32_t count = std::min(ws->marker_count, dw::kMaxMarkers);
    const bool full = count >= dw::kMaxMarkers;
    k::At(418.f + dx, kRowY);
    if (k::Button("+ Mark##loop-mark", 60, k::Btn::Secondary, !can || full) && can && !full &&
        dw::valid_tick(double(cursor))) {
        CameraPose pose{}; // colour 0, all-zero label: the desktop names it
        d.send(EditorAction::SetDemoMarker, double(cursor), &pose);
    }
    loop_rects_[kLoopMarkPill] = last_item_rect();
    ++loop_items_;
    if (full)
        k::ItemTooltip("This replay already has 32 bookmarks. Delete one to add another.");
    else
        chord_tip(ReplayKey::AddMarker, "Add a bookmark at the playhead");
    std::int64_t prev = -1, next = -1;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::int64_t tick = ws->markers[i].tick;
        if (tick < cursor)
            prev = tick;
        else if (tick > cursor && next < 0)
            next = tick;
    }
    const bool seek_off = state.playing || state.attach_preview;
    k::At(482.f + dx, kRowY);
    if (k::ChevronButton("##loop-prev-mark", k::Dir::Left, prev < 0 || seek_off) && prev >= 0 &&
        !seek_off)
        d.send(EditorAction::SeekReplayTick, double(prev));
    loop_rects_[kLoopPrevPill] = last_item_rect();
    ++loop_items_;
    k::ItemTooltip("Previous bookmark");
    k::At(516.f + dx, kRowY);
    if (k::ChevronButton("##loop-next-mark", k::Dir::Right, next < 0 || seek_off) && next >= 0 &&
        !seek_off)
        d.send(EditorAction::SeekReplayTick, double(next));
    loop_rects_[kLoopNextPill] = last_item_rect();
    ++loop_items_;
    k::ItemTooltip("Next bookmark");

    // Readout box (Replay 558..705, Campaths 651..705), by priority: the
    // Resume chip, the complete region, a lone point, nothing.
    const float box_x = fr.shot ? 651.f : 558.f, box_w = 705.f - box_x;
    loop_rects_[kLoopReadout] = ImVec4(screen(box_x, kRowY).x, screen(box_x, kRowY).y,
                                       screen(705.f, kRowY + 30.f).x, screen(705.f, kRowY + 30.f).y);
    if (ws->resume()) {
        char label[48], at[24];
        const auto take = [&] {
            d.send(EditorAction::SeekReplayTick, double(ws->resume_tick));
            d.send(EditorAction::DismissDemoResume, 0.0);
        };
        loop_mmss(fr.have_rate ? double(ws->resume_tick) / fr.tick_rate : 0.0, at, sizeof(at));
        tick_label(fr, ws->resume_tick, tip, sizeof(tip));
        char resume_tip[160];
        std::snprintf(resume_tip, sizeof(resume_tip),
                      "Pick up where you left off: %s. Dolly never jumps there on its own.", tip);
        if (fr.shot) {
            // 54 px cannot hold "Resume" with 8 px a side: the compact chip is a
            // Field pill with a jump glyph (play + bar); the tooltip names it.
            k::At(box_x, kRowY);
            if (k::Button("##loop-resume", box_w, k::Btn::Field, seek_off) && !seek_off)
                take();
            loop_rects_[kLoopResumePill] = last_item_rect();
            ++loop_items_;
            {
                const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                const ImVec2 c((a.x + b.x) * .5f, (a.y + b.y) * .5f);
                const ImU32 ink = t::U32(seek_off ? t::text_dim : t::text_primary);
                dl->AddTriangleFilled(ImVec2(c.x - 6.f * s, c.y - 6.f * s),
                                      ImVec2(c.x - 6.f * s, c.y + 6.f * s),
                                      ImVec2(c.x + 4.f * s, c.y), ink);
                dl->AddRectFilled(ImVec2(c.x + 5.f * s, c.y - 6.f * s),
                                  ImVec2(c.x + 7.f * s, c.y + 6.f * s), ink);
            }
            char shot_tip[200];
            std::snprintf(shot_tip, sizeof(shot_tip), "Resume at %s. %s", at, resume_tip);
            k::ItemTooltip(shot_tip);
        } else {
            std::snprintf(label, sizeof(label), "Resume %s##loop-resume", at);
            k::At(558.f, kRowY);
            if (k::Button(label, 122, k::Btn::Field, seek_off) && !seek_off)
                take();
            loop_rects_[kLoopResumePill] = last_item_rect();
            ++loop_items_;
            k::ItemTooltip(resume_tip);
            k::At(683.f, kRowY);
            if (k::Button("\xC3\x97##loop-resume-dismiss", 22, k::Btn::Quiet))
                d.send(EditorAction::DismissDemoResume, 0.0);
            loop_rects_[kLoopResumeClose] = last_item_rect();
            ++loop_items_;
            k::ItemTooltip("Dismiss the Resume offer");
        }
        return;
    }
    char readout[64] = "";
    if (p.complete()) {
        const double secs = fr.have_rate ? double(p.out - p.in) / fr.tick_rate : 0.0;
        const bool long_replay = fr.have_rate && double(fr.max_tick) / fr.tick_rate >= 3600.0;
        if (fr.shot || !fr.have_rate) {
            if (fr.have_rate)
                std::snprintf(readout, sizeof(readout), "%.1f s", secs);
            else
                std::snprintf(readout, sizeof(readout), "%lld t",
                              static_cast<long long>(p.out - p.in));
        } else if (long_replay) {
            const long long ticks = p.out - p.in;
            char grouped[24];
            if (ticks >= 1000)
                std::snprintf(grouped, sizeof(grouped), "%lld,%03lld", ticks / 1000, ticks % 1000);
            else
                std::snprintf(grouped, sizeof(grouped), "%lld", ticks);
            std::snprintf(readout, sizeof(readout), "%.1f s \xC2\xB7 %s ticks", secs, grouped);
        } else {
            char a[24], b[24];
            loop_mmss(double(p.in) / fr.tick_rate, a, sizeof(a));
            loop_mmss(double(p.out) / fr.tick_rate, b, sizeof(b));
            std::snprintf(readout, sizeof(readout), "%s - %s \xC2\xB7 %.1f s", a, b, secs);
        }
    } else if (!fr.shot && (p.has_in || p.has_out) && fr.have_rate) {
        char a[24];
        loop_mmss(double(p.has_in ? p.in : p.out) / fr.tick_rate, a, sizeof(a));
        std::snprintf(readout, sizeof(readout), "%s %s", p.has_in ? "In" : "Out", a);
    }
    if (readout[0]) {
        k::At(box_x, kRowY + 8.f);
        k::Text(readout, t::text_muted, k::Role::Small, 14, box_w, k::Align::Right);
        ++loop_items_;
    }
}

void OverlayPanel::draw_replay_loop_marker_popup(const EditorSnapshot& state) {
    auto& d = *rail_design_;
    const float s = panel_scale;
    if (loop_popup_request_) {
        loop_popup_request_ = false;
        ImGui::OpenPopup("##loop-marker-popup");
    }
    // Kara .pop.med (index.html editMark): 236 wide, #070809 + 1 px #29292D, r4, padding 10; the name
    // box first (32 tall, #0E0E0E + #29292D, r4, 13 px, padded 10), then 20 px swatches 3 apart (a 14 px
    // r3 colour, the chosen one ringed white) and the bin at the right. Enter saves; the quiet Save
    // under them is the app's own.
    const float popup_font_scale =
        k::ExactWindowFontScale(k::fonts::Get(k::Role::Body), 13.0f * s);
    ImGui::SetNextWindowSize(ImVec2(std::round(236 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 10 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3 * s, 8 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.f, s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 4 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.f, s));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * s, 9.5f * s));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x070809));
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
    if (ImGui::BeginPopup("##loop-marker-popup")) {
        const auto ws = loop_ws_;
        const dw::Marker* marker = ws ? ws->marker_at(loop_popup_tick_) : nullptr;
        if (!marker || !ws->available() || ws->read_only() || state.playing) {
            ImGui::CloseCurrentPopup();
        } else {
            ++loop_items_;
            auto* dl = ImGui::GetWindowDrawList();
            auto send_marker = [&](int color, const char* label) {
                CameraPose pose{};
                pose[0] = double(color);
                double slots[dw::kLabelSlots]{};
                dw::pack_label_pose(label, slots);
                for (unsigned i = 0; i < dw::kLabelSlots; ++i)
                    pose[1 + i] = slots[i];
                d.send(EditorAction::SetDemoMarker, double(loop_popup_tick_), &pose);
            };
            if (loop_popup_focus_) {
                ImGui::SetKeyboardFocusHere();
                loop_popup_focus_ = false;
            }
            const float inner_w = ImGui::GetContentRegionAvail().x;
            ImGui::SetNextItemWidth(inner_w);
            ImGui::SetWindowFontScale(popup_font_scale);
            const bool active_before = ImGui::GetActiveID() == ImGui::GetID("##loop-marker-name");
            ImGui::PushStyleColor(ImGuiCol_Border, active_before ? t::Rgb(0x5D5D5D) : t::border_default);
            const bool entered =
                ImGui::InputText("##loop-marker-name", loop_popup_label_, sizeof(loop_popup_label_),
                                 ImGuiInputTextFlags_EnterReturnsTrue |
                                     ImGuiInputTextFlags_AutoSelectAll);
            ImGui::PopStyleColor();
            ImGui::SetWindowFontScale(1.0f);
            // Eight swatches; a click recolours at once.
            const ImVec2 row0 = ImGui::GetCursorScreenPos();
            for (int i = 0; i < int(dw::kMarkerColors); ++i) {
                ImGui::SetCursorScreenPos(ImVec2(row0.x + (-3.f + 23.f * float(i)) * s, row0.y));
                ImGui::PushID(i);
                const ImVec2 a = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::InvisibleButton("##swatch", ImVec2(20 * s, 20 * s));
                ImGui::PopID();
                const ImVec2 b(a.x + 20 * s, a.y + 20 * s);
                dl->AddRectFilled(ImVec2(a.x + 3 * s, a.y + 3 * s), ImVec2(b.x - 3 * s, b.y - 3 * s),
                                  t::U32(marker_color(unsigned(i))), 3 * s);
                if (i == loop_popup_color_ || ImGui::IsItemHovered())
                    dl->AddRect(ImVec2(a.x + .5f * s, a.y + .5f * s), ImVec2(b.x - .5f * s, b.y - .5f * s),
                                t::U32(i == loop_popup_color_ ? t::text_primary : t::text_muted),
                                4 * s, 0, std::max(1.f, s));
                if (clicked && i != loop_popup_color_) {
                    loop_popup_color_ = i;
                    send_marker(i, marker->label);
                }
            }
            // Bin (Kara I.bin, 16 px, stroke 1): deletes the mark.
            ImGui::SetCursorScreenPos(ImVec2(row0.x + inner_w - 24 * s, row0.y - 2 * s));
            const bool remove = ImGui::InvisibleButton("Delete##loop-marker-delete", ImVec2(24 * s, 24 * s));
            {
                const bool hov = ImGui::IsItemHovered();
                const ImVec2 c(row0.x + inner_w - 12 * s, row0.y + 10 * s);
                const ImU32 col = t::U32(hov ? t::text_primary : t::text_muted);
                auto P = [&](float x, float y) { return ImVec2(c.x + (x - 8.f) * s, c.y + (y - 8.f) * s); };
                dl->AddLine(P(3.5f, 4.75f), P(12.5f, 4.75f), col, s);
                const ImVec2 lid[4]{P(6.5f, 4.5f), P(6.5f, 3.25f), P(9.5f, 3.25f), P(9.5f, 4.5f)};
                dl->AddPolyline(lid, 4, col, ImDrawFlags_None, s);
                const ImVec2 can[4]{P(4.75f, 4.75f), P(5.25f, 12.75f), P(10.75f, 12.75f), P(11.25f, 4.75f)};
                dl->AddPolyline(can, 4, col, ImDrawFlags_None, s);
                dl->AddLine(P(7.f, 7.f), P(7.f, 10.5f), col, s);
                dl->AddLine(P(9.f, 7.f), P(9.f, 10.5f), col, s);
                if (hov)
                    k::ShowTooltip("Delete");
            }
            // The app's Save, as a Kara .quiet button (28 tall, 500 #A6A6A6, white on hover).
            const float save_w = std::ceil(k::TextWidth("Save", k::Role::BodyMedium)) + 16.f;
            ImGui::SetCursorScreenPos(ImVec2(row0.x + inner_w - save_w * s, row0.y + 26 * s));
            const bool save = ImGui::InvisibleButton("Save##loop-marker-save", ImVec2(save_w * s, 28 * s));
            {
                const bool hov = ImGui::IsItemHovered();
                const ImVec2 mn = ImGui::GetItemRectMin();
                k::PaintText(dl, k::Role::BodyMedium, "Save", ImVec2(mn.x + 8 * s, mn.y + 6.5f * s), 15,
                             t::U32(hov ? t::text_primary : t::text_muted));
            }
            if (remove) {
                d.send(EditorAction::RemoveDemoMarker, double(loop_popup_tick_));
                ImGui::CloseCurrentPopup();
            } else if (save || entered) {
                if (std::strncmp(loop_popup_label_, marker->label, dw::kLabelBytes) != 0)
                    send_marker(loop_popup_color_, loop_popup_label_);
                ImGui::CloseCurrentPopup();
            } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(7);
}
} // namespace dolly
