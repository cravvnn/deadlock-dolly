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
    draw->AddConvexPolyFilled(d, 4, chosen ? IM_COL32(255, 255, 255, 255) : fill);
    draw->AddPolyline(d, 4, IM_COL32(15, 16, 18, 255), ImDrawFlags_Closed,
                      (chosen ? 2.0f : 1.5f) * s);
}
// Kara hollow silver Bezier handle: #0F1012 fill with #D4D4D8 1.25 px stroke (white on hover/drag).
void handle_dot(ImDrawList* draw, ImVec2 p, ImVec2 key, float s, bool hot, bool grabbed) {
    (void)key;
    const float r = kHandleDot * s;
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
                rail_drawing_ ? IM_COL32(15, 16, 18, 255) : GetColorU32(curve_color(ui::FIELD)),
                3 * s);
            const ImU32 grid_col =
                rail_drawing_ ? IM_COL32(28, 28, 31, 255) : GetColorU32(curve_color(ui::EDGE, .65f));
            const ImU32 zero_grid_col = IM_COL32(48, 48, 53, 255);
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
                        draw->AddPolyline(d, 4, IM_COL32(15, 16, 18, 255), ImDrawFlags_Closed,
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
    if (BeginPopup("##curve-transport-more")) {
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
        auto e = f::DragField("##lite-fov", &n.value, .1, 90, 100,
                              !can_select || !state.manual_active || state.horizontal_fov <= 0);
        n.active = e.active;
        if (e.released && can_select && state.manual_active && state.horizontal_fov > 0) {
            auto factor = lite_fov_factor(state.horizontal_fov, n.value);
            if (std::isfinite(factor))
                editor_request_framing_factor(factor);
        }
        k::EndRow();
        k::EndRegion();
        EndPopup();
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

    draw_timeline_modes();
    {
        const float win_w_div = std::max(1120.0f, GetWindowWidth() / s);
        const float shift_div = std::max(0.0f, (win_w_div - 1120.0f) * 0.5f);
        dl->AddRectFilled(ImVec2(o.x + (179 + shift_div) * s, o.y + 22 * s),
                          ImVec2(o.x + (180 + shift_div) * s, o.y + 42 * s),
                          t::U32(t::border_default));
    }
    draw_curve_source_header(state);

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

    // Row 2: channel pills, context, Fit, the Ease bar and the value field.
    {
        const float win_w = std::max(1120.0f, GetWindowWidth() / s);
        const float center_shift = std::max(0.0f, (win_w - 1120.0f) * 0.5f);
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
        dl->AddRectFilled(ImVec2(o.x + (211 + center_shift) * s, o.y + 22 * s),
                          ImVec2(o.x + (212 + center_shift) * s, o.y + 42 * s),
                          t::U32(t::border_default));
        float gx = 221 + center_shift;
        for (unsigned g = 0; g < group_count; ++g) {
            k::At(gx, 17);
            if (k::Tab(groups[g].label, g == group, groups[g].w, keys.empty()) && g != group)
                pick_channel(groups[g].channels[0]);
            gx += groups[g].w + 2;
        }
        float cx = 17;
        for (unsigned c = 0; c < groups[group].count; ++c) {
            const unsigned ch = groups[group].channels[c];
            const char* name = face ? kFaceCurvePills[ch] : anim::kMoveCurveLabels[ch];
            char id[48];
            std::snprintf(id, sizeof(id), "%s###curve-anim-channel-%u", name, ch);
            const float w = std::max(34.f, std::ceil(k::TextWidth(name, k::Role::Body)) + 20.f);
            k::At(cx, 57);
            if (k::Tab(id, ch == channel, w, keys.empty()))
                pick_channel(ch);
            k::ItemTooltip(face ? anim::kFaceCurveLabels[ch] : anim::kMoveCurveLabels[ch]);
            cx += w + 2;
        }
        // The object's name and the selected key (elided before Fit).
        char name[24];
        std::snprintf(name, sizeof(name), "%s",
                      item && item->name[0] ? item->name : "Selected object");
        char context[96];
        if (keys.empty())
            std::snprintf(context, sizeof(context), "%s | No keys yet", name);
        else if (curve_anim_key_ >= 0) {
            const auto at = std::find(keys.begin(), keys.end(), curve_anim_key_) - keys.begin();
            std::snprintf(context, sizeof(context), "%s | Key %d of %zu | %.2f s", name,
                          int(at) + 1, keys.size(), key_time(curve_anim_key_));
        } else
            std::snprintf(context, sizeof(context), "%s | %zu keys", name, keys.size());
        const float max_ctx = std::max(0.f, (498.f + center_shift) - (cx + 10.f));
        if (max_ctx > 12.f) {
            if (k::TextWidth(context, k::Role::Body) > max_ctx) {
                std::size_t len = std::strlen(context);
                while (len > 3) {
                    context[--len] = '\0';
                    char ell[100];
                    std::snprintf(ell, sizeof(ell), "%s...", context);
                    if (k::TextWidth(ell, k::Role::Body) <= max_ctx) {
                        std::snprintf(context, sizeof(context), "%s", ell);
                        break;
                    }
                }
            }
            k::At(cx + 10, 64);
            k::Text(context, t::text_muted);
        }
        const std::uint64_t amask = rail_design_ ? rail_design_->bar_hidden_mask : 0u;
        if (rail_part_visible(amask, kPartCurveFit)) {
            k::At(502 + center_shift, 57);
            if (k::Button("Fit###curve-anim-fit", 46, k::Btn::Secondary, keys.empty()))
                request_fit();
            {
                const auto lo = GetItemRectMin(), hi = GetItemRectMax();
                curve_fit_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
            }
            k::ItemTooltip("Fit: show every key and the whole curve (or double-click a ruler). "
                           "Edits keep your zoom and value range.");
        } else {
            curve_fit_rect_ = ImVec4();
        }
        if (rail_part_visible(amask, kPartCurveEase)) {
            k::At(556 + center_shift, 64);
            k::Text("Ease", t::text_muted);
            k::ItemTooltip("Key ease (all axes): shapes the selected key's timing curve across all "
                           "channels so 3D motion stays on path.");
            // A key with custom Bezier handles lights none of the presets ("Custom").
            const bool custom = curve_anim_key_ >= 0 && key_bezier(curve_anim_key_).on;
            const anim::Easing current = curve_anim_key_ >= 0 && !custom
                                             ? key_easing(curve_anim_key_)
                                             : anim::Easing::Count;
            struct EaseButton {
                const char* label;
                anim::Easing easing;
                float x, w;
                const char* tip;
            };
            const EaseButton buttons[3]{
                {"Linear###curve-ease-linear", anim::Easing::Linear, 592, 62,
                 "Linear (all axes): constant speed into the next key."},
                {"Easy Ease###curve-ease-smooth", anim::Easing::Smooth, 658, 78,
                 "Easy Ease (F9, all axes): slow out of the key and into the next."},
                {"Step###curve-ease-step", anim::Easing::Step, 740, 52,
                 "Step (all axes): hold the value, then jump at the next key."}};
            for (unsigned i = 0; i < 3; ++i) {
                k::At(buttons[i].x + center_shift, 57);
                if (k::Tab(buttons[i].label, current == buttons[i].easing, buttons[i].w,
                           !editable || curve_anim_key_ < 0))
                    send_easing(curve_anim_key_, buttons[i].easing);
                const auto lo = GetItemRectMin(), hi = GetItemRectMax();
                curve_ease_rects_[i] = ImVec4(lo.x, lo.y, hi.x, hi.y);
                k::ItemTooltip(curve_anim_key_ < 0 ? "Select a key to set its easing."
                                                   : buttons[i].tip);
            }
            if (custom || curve_bezier_drag_.active) {
                k::At(800 + center_shift, 64);
                k::Text("Custom", t::text_primary);
                k::ItemTooltip("Custom Bezier key ease (applies across all axes).");
            }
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
        // The selected key's value: drag sideways or double-click to type;
        // the release is one op 4 value edit (one Undo step).
        k::At(win_w - 258, 64);
        k::Text(face ? kFaceCurvePills[channel] : anim::kMoveCurveLabels[channel],
                t::text_muted);
        k::At(win_w - 190, 57);
        auto& n = d.number("##curve-anim-value", shown);
        const bool value_off = !editable || curve_anim_key_ < 0 || curve_anim_drag_.active ||
                               curve_bezier_drag_.active;
        const double speed = face ? 1.0 : channel < 3 ? .25 : channel < 6 ? .1 : .01;
        auto e = f::DragField("##curve-anim-value", &n.value, speed, shown, 173, value_off);
        n.active = e.active;
        if (e.released && !value_off && std::isfinite(n.value) && n.value != shown) {
            const int index = curve_anim_key_;
            if (send_value(index, n.value, false, 0, key_time(index)))
                n.pending_until = clock + .5;
        }
        k::ItemTooltip(curve_anim_key_ < 0
                           ? "Select a key to edit its value."
                           : "The selected key's value: drag sideways or double-click to type. "
                             "Drag the key in the graph to change value and time (Shift snaps).");
    }

    // The plot: every sample through the evaluator, exactly as playback shows it.
    const float win_w = std::max(1120.0f, GetWindowWidth() / s);
    const float win_h = std::max(341.0f, GetWindowHeight() / s);
    const ImVec2 box0(o.x + 17 * s, o.y + 97 * s),
        box1(o.x + (win_w - 17) * s, o.y + (win_h - 94) * s);
    const ImVec2 a(box0.x + 62 * s, box0.y + 8 * s), b(box1.x - 12 * s, box1.y - 24 * s);
    curve_anim_plot_rect_ = ImVec4(a.x, a.y, b.x, b.y);
    curve_anim_points_.assign(timeline ? (face ? timeline->poses.size() : timeline->moves.size())
                                       : 0,
                              ImVec2());
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-anim-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    dl->AddRectFilled(box0, box1, IM_COL32(15, 16, 18, 255), 4 * s);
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
    const float time_left = a.x + 6 * s, time_right = b.x - 6 * s;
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
    // Grid and labels.
    for (int i = 0; i < 3; ++i) {
        const float y = a.y + (b.y - a.y) * i * .5f;
        const double grid_val = range.high - (range.high - range.low) * i * .5;
        dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y),
                    (!curve_normalize_ && std::abs(grid_val) < 1e-6) ? IM_COL32(48, 48, 53, 255)
                                                                     : IM_COL32(28, 28, 31, 255));
        char label[48];
        if (curve_normalize_)
            std::snprintf(label, sizeof(label), "%d%%", 100 - i * 50);
        else
            format_anim_value(label, sizeof(label), face, channel, grid_val);
        dl->AddText(ImVec2(a.x - 8 * s - CalcTextSize(label).x, y - GetFontSize() * .5f),
                    t::U32(t::text_dim), label);
    }
    if (!curve_normalize_ && range.low < 0.0 && range.high > 0.0) {
        const float zy = value_y(range, 0.0);
        if (zy > a.y + 4 * s && zy < b.y - 4 * s)
            dl->AddLine(ImVec2(a.x, zy), ImVec2(b.x, zy), IM_COL32(48, 48, 53, 255));
    }
    for (int index : keys) {
        const float kx = time_x(key_time(index));
        if (kx >= a.x && kx <= b.x)
            dl->AddLine(ImVec2(kx, a.y), ImVec2(kx, b.y),
                        index == curve_anim_key_ ? IM_COL32(58, 58, 64, 255)
                                                 : IM_COL32(28, 28, 31, 255));
    }
    for (int i = 0; i <= 5; ++i) {
        const float x = time_left + (time_right - time_left) * float(i) / 5;
        char label[32];
        std::snprintf(label, sizeof(label), "%.2f s", t0 + view_span * i / 5);
        const float w = CalcTextSize(label).x;
        dl->AddText(ImVec2(std::clamp(x - w * .5f, a.x, b.x - w), b.y + 6 * s),
                    t::U32(t::text_dim), label);
    }
    dl->PushClipRect(a, b, true);
    auto draw_channel = [&](unsigned ch, bool active) {
        const anim::CurveRange r =
            (ch == channel || !curve_normalize_) ? range : channel_range(ch);
        const ImU32 color =
            t::U32(anim_curve_color(face, ch, active ? 1.f : (curve_normalize_ ? .52f : .62f)));
        const float thickness = (active ? 1.75f : 1.25f) * s;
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
    if (timeline) {
        if (playhead_x >= a.x && playhead_x <= b.x) {
            const ImU32 ph_col = t::U32(t::playhead);
            dl->AddLine(ImVec2(playhead_x, a.y), ImVec2(playhead_x, b.y), ph_col, 1.5f * s);
            curve_playhead_cap(dl, playhead_x, a.y, s, ph_col);
        }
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

    const char* reason = locked              ? "Finish recording to edit curves"
                         : !item             ? "Select an object in the Scene drawer"
                         : keys.empty()      ? "No keys on this track yet"
                         : !state.paused || state.playing ? "Pause playback to edit curves"
                         : curve_anim_drag_.active
                             ? "Release applies | Shift snaps time | Right-click cancels"
                         : curve_bezier_drag_.active
                             ? "Release applies the ease | Esc or right-click cancels"
                         : curve_fullscreen_
                             ? "Drag keys: value / time | Drag gold handles: ease | F9 Easy Ease | "
                               "Wheel zooms | Right-drag pans | Shift+` / Esc restore"
                             : "Drag keys: value / time | Drag gold handles: ease | F9 Easy Ease | "
                               "Wheel zooms | Right-drag pans | Shift+` expand";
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
    const float win_w = std::max(1120.0f, GetWindowWidth() / s);
    const float win_h = std::max(341.0f, GetWindowHeight() / s);
    const float center_shift = std::max(0.0f, (win_w - 1120.0f) * 0.5f);
    dl->AddRectFilled(ImVec2(o.x + (211 + center_shift) * s, o.y + 22 * s),
                      ImVec2(o.x + (212 + center_shift) * s, o.y + 42 * s),
                      t::U32(t::border_default));
    draw_curve_source_header(state);
    k::BeginRegion(o, win_w);
    // Row 1: Position | Rotation | Framing | Speed, then the Output pill.
    {
        const float x[]{221, 301, 383, 463}, w[]{78, 80, 78, 66};
        for (int i = 0; i < 4; ++i) {
            k::At(x[i] + center_shift, 17);
            if (k::Tab(groups[i], curve_group_ == i, w[i]) && curve_group_ != i) {
                speed_drag_ = {};
                ClearActiveID();
                curve_group_ = i;
            }
            const auto glo = GetItemRectMin(), ghi = GetItemRectMax();
            curve_group_rects_[i] = ImVec4(glo.x, glo.y, ghi.x, ghi.y);
        }
    }
    auto format_seconds = [](char* out, std::size_t size, double seconds) {
        if (seconds < 100.0)
            std::snprintf(out, size, "%.1f s", seconds);
        else {
            const int whole = int(std::lround(seconds));
            std::snprintf(out, size, "%d:%02d", whole / 60, whole % 60);
        }
    };
    // A readout pill: a run of (text, colour) parts in one Kara field.
    struct Part {
        const char* text;
        ImVec4 color;
    };
    auto pill = [&](float x, float y, float w, float h, const Part* parts, int count,
                    ImVec4& rect) {
        const ImVec2 lo(o.x + x * s, o.y + y * s), hi(o.x + (x + w) * s, o.y + (y + h) * s);
        dl->AddRectFilled(lo, hi, t::U32(t::bg_field), 4 * s);
        dl->AddRect(lo, hi, t::U32(t::border_default), 4 * s, 0, s);
        dl->PushClipRect(lo, hi, true);
        float cx = x + 10;
        for (int i = 0; i < count; ++i) {
            k::PaintText(dl, k::Role::Small, parts[i].text, ImVec2(o.x + cx * s, o.y + (y + 4) * s),
                         14, t::U32(parts[i].color));
            cx += k::TextWidth(parts[i].text, k::Role::Small);
        }
        dl->PopClipRect();
        rect = ImVec4(lo.x, lo.y, hi.x, hi.y);
    };
    {
        char out_text[24], shot_text[24];
        format_seconds(out_text, sizeof(out_text), out_total);
        format_seconds(shot_text, sizeof(shot_text), shot);
        const bool curved = !shown.empty();
        const Part parts[]{{"Output ", t::text_muted},
                           {out_text, curved ? t::text_primary : t::text_muted},
                           {" \xC2\xB7 shot ", t::text_muted},
                           {shot_text, t::text_muted}};
        pill(543 + center_shift, 21, 207, 22, parts, 4, speed_rects_[3]);
        if (IsMouseHoveringRect(ImVec2(speed_rects_[3].x, speed_rects_[3].y),
                                ImVec2(speed_rects_[3].z, speed_rects_[3].w)))
            k::ShowTooltip("Output: the length the shot plays and exports at 1x with this speed "
                           "curve; shot: its authored length.");
    }

    // Row 2: + Key, Delete, Reset 1.0x, context, the Ease bar, the playhead
    // pill and the selected key's value.
    const bool selected = speed_sel_ >= 0 && speed_sel_ < key_count;
    const bool idle = !speed_drag_.active;
    k::At(17, 57);
    if (k::Button("+ Key###curve-speed-add", 68, k::Btn::Secondary,
                  !editable || !idle || key_count >= int(sc::kMaxKeys)))
        send(0, sc::kOpAdd, std::round(now * 10000.0) / 10000.0, 0, double(sc::kEaseSmooth));
    {
        const auto lo = GetItemRectMin(), hi = GetItemRectMax();
        speed_rects_[0] = ImVec4(lo.x, lo.y, hi.x, hi.y);
    }
    k::ItemTooltip("Add a speed key at the playhead (it keeps the curve's speed there).");
    k::At(89, 57);
    if (k::Button("Delete###curve-speed-delete", 68, k::Btn::Quiet, !editable || !idle || !selected) &&
        send(double(speed_sel_), sc::kOpDelete))
        speed_sel_ = -1;
    {
        const auto lo = GetItemRectMin(), hi = GetItemRectMax();
        speed_rects_[1] = ImVec4(lo.x, lo.y, hi.x, hi.y);
    }
    k::At(161, 57);
    if (k::Button("Reset 1.0x###curve-speed-reset", 96, k::Btn::Quiet,
                  !editable || !idle || key_count == 0) &&
        send(0, sc::kOpReset))
        speed_sel_ = -1;
    {
        const auto lo = GetItemRectMin(), hi = GetItemRectMax();
        speed_rects_[2] = ImVec4(lo.x, lo.y, hi.x, hi.y);
    }
    k::ItemTooltip("Remove every speed key: the shot plays at a constant 1.0x.");
    {
        char context[64];
        if (key_count == 0)
            std::snprintf(context, sizeof(context), "No speed keys");
        else if (selected)
            std::snprintf(context, sizeof(context), "Key %d of %d | %.2f s", speed_sel_ + 1,
                          key_count, speed_drag_.active ? speed_drag_.time
                                                        : keys[std::size_t(speed_sel_)].time);
        else
            std::snprintf(context, sizeof(context), "%d speed key%s", key_count,
                          key_count == 1 ? "" : "s");
        const float max_ctx = (540.f + center_shift) - 269.f;
        if (k::TextWidth(context, k::Role::Body) > max_ctx) {
            std::size_t len = std::strlen(context);
            while (len > 3) {
                context[--len] = '\0';
                char ell[72];
                std::snprintf(ell, sizeof(ell), "%s...", context);
                if (k::TextWidth(ell, k::Role::Body) <= max_ctx) {
                    std::snprintf(context, sizeof(context), "%s", ell);
                    break;
                }
            }
        }
        k::At(269, 64);
        k::Text(context, t::text_muted);
    }
    dl->AddRectFilled(ImVec2(o.x + (552 + center_shift) * s, o.y + 61 * s),
                      ImVec2(o.x + (553 + center_shift) * s, o.y + 83 * s),
                      t::U32(t::border_default));
    {
        k::At(558 + center_shift, 64);
        k::Text("Ease", t::text_muted);
        k::ItemTooltip("Speed key ease: how the speed changes from this key to the next.");
        const bool ease_ok = editable && idle && selected;
        const int current = selected ? int(keys[std::size_t(speed_sel_)].ease) : -1;
        const float ex[]{592, 658, 728}, ew[]{62, 66, 52};
        const char* labels[]{"Linear###curve-speed-linear", "Smooth###curve-speed-smooth",
                             "Step###curve-speed-step"};
        for (int i = 0; i < 3; ++i) {
            k::At(ex[i] + center_shift, 57);
            if (k::Tab(labels[i], current == i, ew[i], !ease_ok) && ease_ok && current != i)
                send(double(speed_sel_), sc::kOpEase, double(i));
            const auto elo = GetItemRectMin(), ehi = GetItemRectMax();
            curve_ease_rects_[i] = ImVec4(elo.x, elo.y, ehi.x, ehi.y);
        }
    }
    {
        const double speed_now = map.speed_at(now);
        char speed_text[24], out_text[32];
        std::snprintf(speed_text, sizeof(speed_text), "%.2fx", speed_now);
        std::snprintf(out_text, sizeof(out_text), " \xC2\xB7 out %.2f s", map.out_time(now));
        const Part parts[]{{speed_text, t::text_primary}, {out_text, t::text_muted}};
        pill(796 + center_shift, 61, 150, 22, parts, 2, speed_rects_[4]);
    }
    {
        const bool value_off = !editable || !selected || speed_drag_.active;
        const double published = selected ? keys[std::size_t(speed_sel_)].speed : 1.0;
        k::At(win_w - 17 - 96, 57);
        auto& n = d.number("##speed-value", published);
        auto e = f::DragField("##speed-value", &n.value, 0.005, 1.0, 96, value_off);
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
        k::ItemTooltip(selected ? "The selected key's speed (0.05x to 4x): drag sideways or "
                                  "double-click to type."
                                : "Select a speed key to edit its speed.");
    }

    // The plot: log2(speed) from 0.05x (bottom) to 4x (top); 1x sits at 68 %.
    const ImVec2 box0(o.x + 17 * s, o.y + 97 * s),
        box1(o.x + (win_w - 17) * s, o.y + (win_h - 94) * s);
    const ImVec2 a(box0.x + 62 * s, box0.y + 8 * s), b(box1.x - 12 * s, box1.y - 24 * s);
    speed_rects_[5] = ImVec4(a.x, a.y, b.x, b.y);
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-speed-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    dl->AddRectFilled(box0, box1, IM_COL32(15, 16, 18, 255), 4 * s);
    const float time_left = a.x + 6 * s, time_right = b.x - 6 * s;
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
    // Grid: 0.05x .. 4x, the dashed 1x line.
    {
        static constexpr struct {
            double speed;
            const char* label;
        } kGrid[]{{.05, "0.05x"}, {.1, "0.1x"}, {.25, "0.25x"}, {.5, "0.5x"}, {2, "2x"}, {4, "4x"}};
        for (const auto& line : kGrid) {
            const float y = speed_y(line.speed);
            dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), IM_COL32(28, 28, 31, 255), s);
            k::PaintText(dl, k::Role::Small, line.label,
                         ImVec2(a.x - 8 * s - k::TextWidth(line.label, k::Role::Small) * s,
                                y - 7 * s),
                         14, t::U32(t::text_dim));
        }
        const float y1 = speed_y(1.0);
        if (shown.empty())
            dl->AddLine(ImVec2(a.x, y1), ImVec2(b.x, y1), IM_COL32(93, 93, 93, 255), s);
        else
            for (float x = a.x; x < b.x; x += 10 * s)
                dl->AddLine(ImVec2(x, y1), ImVec2(std::min(b.x, x + 6 * s), y1),
                            IM_COL32(93, 93, 93, 255), s);
        k::PaintText(dl, k::Role::Small, "1x",
                     ImVec2(a.x - 8 * s - k::TextWidth("1x", k::Role::Small) * s, y1 - 7 * s), 14,
                     t::U32(t::text_muted));
        for (int i = 0; i < int(shown.size()); ++i) {
            const float kx = time_x(shown[std::size_t(i)].time);
            dl->AddLine(ImVec2(kx, a.y), ImVec2(kx, b.y),
                        i == speed_sel_ ? IM_COL32(58, 58, 64, 255) : IM_COL32(28, 28, 31, 255));
        }
        for (int i = 0; i <= 5; ++i) {
            const float x = time_left + (time_right - time_left) * float(i) / 5;
            char label[32];
            std::snprintf(label, sizeof(label), "%.2f s", shot * i / 5);
            const float w = CalcTextSize(label).x;
            dl->AddText(ImVec2(std::clamp(x - w * .5f, a.x, b.x - w), b.y + 6 * s),
                        t::U32(t::text_dim), label);
        }
    }
    dl->PushClipRect(a, b, true);
    // Kara Speed curve: silver #D4D4D8 1.5 px polyline, no area fill, silver/white diamonds.
    constexpr ImU32 kSpeedSilver = IM_COL32(212, 212, 216, 255);
    if (shown.empty()) {
        const char* hint =
            "Constant 1.0x. Double-click the graph or press + Key to add a speed key.";
        const float w = k::TextWidth(hint, k::Role::Small) * s;
        k::PaintText(dl, k::Role::Small, hint,
                     ImVec2((a.x + b.x - w) * .5f, speed_y(1.0) - 24 * s), 14,
                     t::U32(t::text_dim));
    } else {
        const auto pts = sc::points(shown.data(), shown.size(), shot);
        std::vector<ImVec2> line;
        line.reserve(pts.size());
        for (const auto& p : pts)
            line.emplace_back(time_x(p.t), speed_y(p.s));
        dl->AddPolyline(line.data(), int(line.size()), kSpeedSilver, ImDrawFlags_None, 1.5f * s);
    }
    // Playhead.
    {
        const float x = time_x(now);
        const ImU32 ph = t::U32(t::playhead);
        dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), ph, 1.5f * s);
        curve_playhead_cap(dl, x, a.y, s, ph);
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
    // Delete / Backspace remove the selected key.
    const bool dock_hot =
        IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if (dock_hot && !io.WantTextInput && editable && selected && idle &&
        (IsKeyPressed(ImGuiKey_Delete, false) || IsKeyPressed(ImGuiKey_Backspace, false)) &&
        send(double(speed_sel_), sc::kOpDelete))
        speed_sel_ = -1;

    const char* reason = locked          ? "Finish recording to edit curves"
                         : viewer        ? "Read-only: the host made you a Viewer in this Stage Collab room."
                         : !timing       ? "Open a shot to edit its speed curve"
                         : !can_select   ? "Pause playback to edit curves"
                         : speed_drag_.active
                             ? "Release applies | Shift holds the time | Right-click cancels"
                             : "Click a key to select | Drag: time / speed | Double-click adds a "
                               "key | Delete removes it";
    draw_curve_rail_footer(state, list, reason, can_select, matching, locked);
}
} // namespace dolly
