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
const char* const groups[]{"Position", "Rotation", "Framing"};
const char* const channels[]{"X", "Y", "Z", "Pitch", "Yaw", "Roll", "Aspect ratio"};
unsigned channel_color(unsigned channel) {
    return channel == 0   ? ui::CURVE_X
           : channel == 1 ? ui::CURVE_Y
           : channel == 2 ? ui::CURVE_Z
           : channel < 6  ? ui::CURVE_ROTATION
                          : ui::ACCENT;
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
        rail_kit::BeginRegion(GetWindowPos(), 1120);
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
            draw_curve_anim_workspace(state, list);
            return;
        }
    } else {
        curve_anim_drag_ = {};
        curve_bezier_drag_ = {};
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
    // Cancel before DragScalar can blur/commit a typed value. The same right
    // click must not turn into a horizontal pan after the edit is cleared.
    const bool right_cancelled = curve_editing() && IsMouseClicked(ImGuiMouseButton_Right);
    if (right_cancelled) {
        position_graph_draft_ = position_graph_original_;
        cancel_position_graph();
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
            return;
        request_tangent(*graph, tangent_index_, tangent_axis_, tangent_mode_, tangent_draft_[0],
                        tangent_draft_[1]);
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
            return;
        if (request_curve(EditorAction::SetCameraCurveValue, *graph, position_graph_index_,
                          position_graph_axis_, position_graph_draft_)) {
            curve_value_pending_ = true;
            curve_value_pending_revision_ = list.revision;
            curve_value_pending_session_ = graph->session_id();
            curve_value_pending_until_ = GetTime() + 2.;
        }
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
    char camera_context[80]{};
    if (selected)
        std::snprintf(camera_context, sizeof(camera_context), "Camera %02u | %.2f s",
                      state.selected_camera + 1, graph->graph_keys()[state.selected_camera].time);
    else
        std::snprintf(camera_context, sizeof(camera_context), "Shot seconds");
    bool footer_camera_context = false;
    curve_group_controls_visible_ = !curve_compare_;
    if (rail_drawing_) {
        namespace k = rail_kit;
        namespace t = rail_theme;
        auto& d = *rail_design_;
        const auto o = GetWindowPos();
        auto* dl = GetWindowDrawList();
        dl->AddRectFilled(ImVec2(o.x + 312 * s, o.y + 22 * s), ImVec2(o.x + 313 * s, o.y + 42 * s),
                          t::U32(t::border_default));
        draw_curve_source_header(state);
        if (!curve_compare_) {
            const float x[]{485, 559, 635}, w[]{72, 74, 72};
            for (int i = 0; i < 3; ++i) {
                k::At(x[i], 17);
                if (k::Tab(groups[i], curve_group_ == i, w[i]) && curve_group_ != i) {
                    cancel_position_graph();
                    ClearActiveID();
                    curve_group_ = i;
                }
            }
        } else {
            k::At(485, 17);
            if (k::Button("Graphs", 72))
                OpenPopup("##curve-graphs");
            auto lo = GetItemRectMin(), hi = GetItemRectMax();
            curve_graphs_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
            SetNextWindowSize(ImVec2(180 * s, 133 * s));
            if (BeginPopup("##curve-graphs")) {
                k::BeginRegion(ImVec2(GetWindowPos().x + 12 * s, GetWindowPos().y + 12 * s), 156);
                k::Label("Visible graphs");
                k::VGap(6);
                k::Divider();
                k::VGap(10);
                for (unsigned i = 0; i < 3; ++i) {
                    bool on = (curve_lanes_ & (1u << i)) != 0;
                    if (k::Checkbox(groups[i], &on,
                                    on && (curve_lanes_ & (curve_lanes_ - 1)) == 0)) {
                        const auto proposed =
                            on ? curve_lanes_ | (1u << i) : curve_lanes_ & ~(1u << i);
                        if (proposed) {
                            curve_lanes_ = proposed;
                            cancel_position_graph();
                            ClearActiveID();
                        }
                    }
                    if (i < 2)
                        k::VGap(7);
                }
                k::EndRegion();
                EndPopup();
            }
            k::BeginRegion(o, 1120);
        }
        k::At(905, 23);
        if (k::Checkbox("Stack graphs", &curve_compare_)) {
            cancel_position_graph();
            ClearActiveID();
        }
        k::At(1009, 23);
        if (k::Checkbox("Show original", &curve_show_before_, !matching) && curve_show_before_ &&
            !curve_before_)
            curve_before_ = graph;
        const int first = curve_group_ == 0   ? 0
                          : curve_group_ == 1 ? 3
                                              : 6,
                  last = curve_group_ == 2 ? 6 : first + 2;
        const float axis_w = curve_group_ == 0 ? 34.f : curve_group_ == 1 ? 60.f : 94.f;
        if (!curve_compare_)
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
        const float context_x = curve_group_ == 1 && !curve_compare_ ? 213.f : 135.f;
        k::At(context_x, 64);
        k::Text(camera_context, t::text_muted);
        const float fit = context_x + 121;
        k::At(fit, 57);
        if (k::Button("Fit all###Fit", 31, k::Btn::Quiet, false, k::Align::Left))
            frame_all();
        auto lo = GetItemRectMin(), hi = GetItemRectMax();
        curve_frame_all_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
        k::At(fit + 43, 57);
        if (k::Button("Update original###Replace Before", 87, k::Btn::Quiet,
                      !matching || !curve_before_, k::Align::Left)) {
            curve_before_ = graph;
            curve_show_before_ = true;
        }
        // Ease bar (After Effects style) for the selected camera key's active
        // position axis on a smooth path: Easy Ease = auto tangents, Linear =
        // the secant slopes to its neighbours. Step belongs to Move / Face.
        {
            const bool position_shown =
                curve_compare_ ? (curve_lanes_ & 1u) != 0 : curve_group_ == 0;
            const bool ease_ok = editable && graph->smooth_position() && position_shown &&
                                 !curve_editing() && !right_cancelled;
            const unsigned axis = unsigned(curve_axes_[0]);
            double secant[2]{};
            int current = -1;
            if (selected && graph->smooth_position()) {
                const auto& keys = graph->graph_keys();
                const std::size_t i = state.selected_camera;
                auto slope_to = [&](std::size_t from, std::size_t to) {
                    const double dt = keys[to].time - keys[from].time;
                    return dt > 1e-9 ? (keys[to].pose[axis] - keys[from].pose[axis]) / dt : 0.0;
                };
                const bool before = i > 0, after = i + 1 < keys.size();
                secant[1] = after ? slope_to(i, i + 1) : before ? slope_to(i - 1, i) : 0.0;
                secant[0] = before ? slope_to(i - 1, i) : secant[1];
                const auto& slope = keys[i].tangents[axis];
                auto near_slope = [](double x, double y) {
                    return std::abs(x - y) <= 1e-6 * std::max(1.0, std::abs(y));
                };
                if (slope.mode == 0)
                    current = 1;
                else if (slope.mode == 3 && near_slope(slope.incoming, secant[0]) &&
                         near_slope(slope.outgoing, secant[1]))
                    current = 0;
            }
            auto easy_ease = [&] {
                if (ease_ok && current != 1)
                    request_tangent(*graph, state.selected_camera, axis, 0, 0, 0);
            };
            k::At(556, 64);
            k::Text("Ease", t::text_muted);
            const float ex[]{592, 658, 740}, ew[]{62, 78, 52};
            const char* labels[]{"Linear###curve-ease-linear", "Easy Ease###curve-ease-smooth",
                                 "Step###curve-ease-step"};
            for (int i = 0; i < 3; ++i) {
                k::At(ex[i], 57);
                if (k::Tab(labels[i], current == i, ew[i], !ease_ok || i == 2)) {
                    if (i == 1)
                        easy_ease();
                    else if (i == 0 && ease_ok && current != 0)
                        request_tangent(*graph, state.selected_camera, axis, 3, secant[0],
                                        secant[1]);
                }
                const auto elo = GetItemRectMin(), ehi = GetItemRectMax();
                curve_ease_rects_[i] = ImVec4(elo.x, elo.y, ehi.x, ehi.y);
                k::ItemTooltip(
                    i == 2 ? "Step holds Move and Face keys; a camera path stays continuous."
                    : !graph || !graph->smooth_position()
                        ? "Turn on Smooth position to ease camera keys."
                    : i == 0 ? "Linear: the selected key's slopes aim straight at its neighbours "
                               "(active position axis)."
                             : "Easy Ease (F9): automatic smooth tangents on the selected key "
                               "(active position axis).");
            }
            const bool dock_hot =
                IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
                IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
            curve_ease_key_live_ = dock_hot && !io.WantTextInput && ease_ok;
            if (curve_ease_key_live_ && IsKeyPressed(ImGuiKey_F9, false) && !io.KeyCtrl &&
                !io.KeyAlt && !io.KeyShift)
                easy_ease();
        }
        SetCursorPos(ImVec2(930 * s, 57 * s));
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
            SetTooltip("Show selected Position, Rotation and Framing graphs in aligned lanes.");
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
            SetTooltip(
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
                SetTooltip("Show every camera and the full curves; resets zoom and pan.");
            SameLine();
            BeginDisabled(!matching || !curve_before_);
            if (Button("Update original###Replace Before")) {
                curve_before_ = graph;
                curve_show_before_ = true;
            }
            EndDisabled();
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                SetTooltip("Use the current published curves as the read-only original snapshot.");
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
                    SetTooltip("Show every camera and the full curves; resets zoom and pan.");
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
                SetTooltip("Show every camera and the full curves; resets zoom and pan.");
            SameLine();
            BeginDisabled(!matching || !curve_before_);
            if (Button("Update original###Replace Before")) {
                curve_before_ = graph;
                curve_show_before_ = true;
            }
            EndDisabled();
            if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                SetTooltip("Use the current published curves as the read-only original snapshot.");
        }
    }

    curve_value_rect_ = ImVec4();
    if (!curve_compare_ && selected) {
        const int channel = curve_axes_[curve_group_];
        const char* units = channel < 3 ? "units" : channel < 6 ? "deg" : "ratio";
        // Keep precision editing on the same row when there is room. Smaller
        // windows get a separate row rather than overlapping the reference controls.
        const float value_width = CalcTextSize(channels[channel]).x + CalcTextSize(units).x +
                                  2 * GetStyle().ItemSpacing.x + 110 * s;
        const float previous_right = GetItemRectMax().x - GetWindowPos().x;
        if (!rail_drawing_ && previous_right + GetStyle().ItemSpacing.x + value_width <=
                                  GetWindowContentRegionMax().x)
            SameLine(GetWindowContentRegionMax().x - value_width);
        const auto& key = graph->graph_keys()[state.selected_camera];
        if (!position_graph_dragging_ && !position_value_editing_)
            position_graph_draft_ = key.authored_pose[channel];
        BeginDisabled(!editable || position_graph_dragging_ || right_cancelled ||
                      std::abs(key.authored_pose[channel]) > 1e8);
        TextDisabled("%s", channels[channel]);
        SameLine();
        SetNextItemWidth(110 * s);
        const double minimum = channel_min(channel), maximum = channel_max(channel);
        const auto value_id = GetID("##curve-value");
        const auto field_at = GetCursorScreenPos();
        const ImRect field(field_at, ImVec2(field_at.x + 110 * s, field_at.y + GetFrameHeight()));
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
            if (IsItemDeactivatedAfterEdit())
                commit_numeric();
            position_value_editing_ = false;
            clear_curve_preview();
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
    if (selected && position_lane && graph->smooth_position()) {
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
            SetTooltip(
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
        SetCursorPos(ImVec2(
            17 * s, (97 + (selected && position_lane && graph->smooth_position() ? 40 : 0)) * s));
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
        rail_drawing_ ? 150 * s : std::max(60 * s, GetContentRegionAvail().y - footer_height);
    // The graph area alone can scroll at small physical sizes or high DPI;
    // never trade away transport controls or draw a ruler over their hit boxes.
    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    BeginChild("##curve-plots", ImVec2(0, plot_space), ImGuiChildFlags_None,
               ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    if (!matching) {
        const auto at = GetCursorScreenPos();
        GetWindowDrawList()->AddRectFilled(
            at, ImVec2(at.x + GetContentRegionAvail().x, at.y + plot_space),
            GetColorU32(curve_color(ui::FIELD)), 3 * s);
        SetCursorScreenPos(ImVec2(at.x + 18 * s, at.y + 18 * s));
        TextDisabled(state.camera_count ? "Updating shot curves..."
                                        : "Capture a camera to start a curve.");
        SetCursorScreenPos(ImVec2(at.x, at.y + plot_space));
    } else {
        const double shot_start = graph->graph_keys().front().time;
        const double shot_end = graph->graph_keys().back().time;
        // An empty time span needs a fallback; a real subsecond shot does not.
        const double shot_span = shot_end > shot_start ? shot_end - shot_start : 1.;
        const bool keys_changed = curve_key_count_seen_ != graph->graph_keys().size() ||
                                  curve_start_seen_ != shot_start ||
                                  curve_duration_seen_ != shot_end;
        if (curve_fit_pending_ || keys_changed) {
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
        if (!curve_editing() && lite_shot_playhead_ != state.playhead) {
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
            };
            add(*graph, 0);
            if (curve_show_before_ && curve_before_)
                add(*curve_before_, curve_before_offsets_[channel]);
            const double padding = std::max(channel == 6  ? .08
                                            : channel < 3 ? 10.
                                                          : 3.,
                                            (high - low) * .15);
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
            draw->AddRectFilled(origin, ImVec2(origin.x + extent.x, origin.y + extent.y),
                                GetColorU32(curve_color(ui::FIELD)), 3 * s);
            for (int i = 0; i < 3; ++i) {
                const double value = scale.high - (scale.high - scale.low) * i * .5;
                const float y = a.y + (b.y - a.y) * i * .5f;
                draw->AddLine(ImVec2(a.x, y), ImVec2(b.x, y),
                              GetColorU32(curve_color(ui::EDGE, .65f)));
                char label[48];
                format_value(label, sizeof(label), value, channel);
                if (!(rail_drawing_ && curve_compare_))
                    draw->AddText(
                        ImVec2(a.x - 8 * s - CalcTextSize(label).x, y - GetFontSize() * .5f),
                        GetColorU32(ImGuiCol_TextDisabled), label);
            }
            const unsigned divisions = b.x - a.x > 600 * s ? 5 : 3;
            for (unsigned i = 0; i <= divisions; ++i) {
                const float x = time_left + (time_right - time_left) * float(i) / divisions;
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
            auto line = [&](const VisualizationPath& path, bool before) {
                const auto& times = path.point_times();
                const double offset = before ? curve_before_offsets_[channel] : 0;
                const ImU32 color = GetColorU32(curve_color(channel_color(channel)));
                float phase = 0;
                std::vector<ImVec2> strip;
                auto flush = [&] {
                    if (strip.size() >= 2)
                        draw->AddPolyline(strip.data(), int(strip.size()), color,
                                          ImDrawFlags_None, 1.7f * s);
                    strip.clear();
                };
                for (std::size_t i = 1; i < times.size(); ++i) {
                    if (times[i] < frame_start || times[i - 1] > frame_end) {
                        flush();
                        continue;
                    }
                    auto p = screen(times[i - 1], path.points()[i - 1][channel] + offset);
                    // Step channels hold to the arrival time, then jump. Do
                    // not leave a hole or draw a false diagonal at that edge.
                    const bool brk = path.channel_breaks(i, channel);
                    const double end_value =
                        brk ? path.points()[i - 1][channel] : path.points()[i][channel];
                    auto q = screen(times[i], end_value + offset);
                    if (!clip_segment(p, q, a, b)) {
                        flush();
                        continue;
                    }
                    if (before) {
                        dashed_line(draw, p, q, GetColorU32(curve_color(ui::CURVE_BEFORE, .38f)), s,
                                    phase);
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
            };
            if (curve_show_before_ && curve_before_)
                line(*curve_before_, true);
            if (curve_show_before_ && curve_before_ &&
                state.selected_camera < curve_before_->graph_keys().size()) {
                const auto& old = curve_before_->graph_keys()[state.selected_camera];
                curve_before_points_[channel] =
                    screen(old.time, old.pose[channel] + curve_before_offsets_[channel]);
            }
            // Normalize: the group's other axes overlay faintly, each on its
            // own fitted range (the active axis already fills the plot).
            if (rail_drawing_ && curve_normalize_ && group < 2) {
                const unsigned first = group == 0 ? 0 : 3;
                for (unsigned other = first; other < first + 3; ++other) {
                    if (other == channel)
                        continue;
                    fit_scale(other);
                    const auto& range = curve_scales_[other];
                    const double span = std::max(1e-9, range.high - range.low);
                    const auto& times = draw_graph->point_times();
                    const ImU32 faint = GetColorU32(curve_color(channel_color(other), .3f));
                    std::vector<ImVec2> strip;
                    auto flush = [&] {
                        if (strip.size() >= 2)
                            draw->AddPolyline(strip.data(), int(strip.size()), faint,
                                              ImDrawFlags_None, s);
                        strip.clear();
                    };
                    for (std::size_t i = 1; i < times.size(); ++i) {
                        if (times[i] < frame_start || times[i - 1] > frame_end) {
                            flush();
                            continue;
                        }
                        auto at = [&](std::size_t j, double value) {
                            return ImVec2(screen(times[j], scale.low).x,
                                          b.y - float((value - range.low) / span) * (b.y - a.y));
                        };
                        const bool brk = draw_graph->channel_breaks(i, other);
                        auto p = at(i - 1, draw_graph->points()[i - 1][other]);
                        auto q = at(i, brk ? draw_graph->points()[i - 1][other]
                                           : draw_graph->points()[i][other]);
                        if (!clip_segment(p, q, a, b)) {
                            flush();
                            continue;
                        }
                        if (strip.empty() || std::abs(strip.back().x - p.x) > 0.25f ||
                            std::abs(strip.back().y - p.y) > 0.25f) {
                            flush();
                            strip.push_back(p);
                        }
                        strip.push_back(q);
                        if (brk)
                            flush();
                    }
                    flush();
                }
            }
            line(*draw_graph, false);
            const float playhead_x = screen(lite_shot_time_, scale.low).x;
            draw->AddLine(ImVec2(playhead_x, a.y), ImVec2(playhead_x, b.y),
                          GetColorU32(curve_color(ui::ACCENT, .45f)), s);
            unsigned hit = ~0u;
            float nearest = 9 * s;
            for (unsigned index = 0; index < graph->graph_keys().size(); ++index) {
                const auto& key = graph->graph_keys()[index];
                if (key.time < frame_start || key.time > frame_end)
                    continue;
                const auto p = screen(key.time, key.pose[channel]);
                const bool active = index == state.selected_camera;
                if (active) {
                    curve_selected_points_[channel] = p;
                    position_graph_selected_point_ = p;
                }
                if (p.y < a.y || p.y > b.y)
                    continue;
                const float r = (active ? 4.f : 3.f) * s;
                const ImVec2 diamond[]{ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                                       ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
                draw->AddConvexPolyFilled(diamond, 4,
                                          active ? GetColorU32(curve_color(ui::TEXT))
                                                 : GetColorU32(curve_color(ui::FIELD)));
                draw->AddPolyline(diamond, 4, GetColorU32(curve_color(channel_color(channel))),
                                  ImDrawFlags_Closed, s);
                const float distance = std::sqrt((io.MousePos.x - p.x) * (io.MousePos.x - p.x) +
                                                 (io.MousePos.y - p.y) * (io.MousePos.y - p.y));
                if (hovered && distance < nearest) {
                    nearest = distance;
                    hit = index;
                }
            }
            int handle_hit = -1;
            double handle_times[2]{};
            const bool handles = selected && free_key && channel < 3 && graph->smooth_position();
            if (handles) {
                const auto& key = graph->graph_keys()[state.selected_camera];
                const auto point = screen(key.time, key.pose[channel]);
                const auto& slopes = key.tangents[channel];
                const double pixels_per_second = (time_right - time_left) / view_span;
                const double pixels_per_unit = (b.y - a.y) / (scale.high - scale.low);
                const bool active = tangent_dragging_ && tangent_axis_ == channel;
                if (active) {
                    const double value =
                        tangent_original_[tangent_side_] +
                        (tangent_mouse_y_ - io.MousePos.y) * tangent_units_per_pixel_ / tangent_dt_;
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
                    if (hovered && std::hypot(io.MousePos.x - tip.x, io.MousePos.y - tip.y) < 9 * s)
                        handle_hit = int(side);
                }
                if (handle_hit >= 0 && !curve_editing()) {
                    hit = ~0u;
                    curve_tooltip(
                        s, handle_hit ? "Departure handle" : "Arrival handle", nullptr,
                        "Drag vertically to change the slope.\nRight-click cancels the adjustment.");
                    if (IsMouseClicked(ImGuiMouseButton_Left) && editable && !right_cancelled) {
                        start_tangent(channel, unsigned(handle_hit), true);
                        tangent_dt_ = handle_times[handle_hit];
                        tangent_units_per_pixel_ =
                            (scale.high - scale.low) / std::max(1.f, b.y - a.y);
                    }
                }
                if (tangent_dragging_ && tangent_axis_ == channel &&
                    IsMouseReleased(ImGuiMouseButton_Left)) {
                    commit_tangent();
                    tangent_dragging_ = false;
                    clear_curve_preview();
                }
            }
            if (hit != ~0u && !curve_editing()) {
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
                    if (hit != state.selected_camera) {
                        request_curve(EditorAction::SelectCurveCamera, *graph, hit);
                        lite_shot_time_ = float(key.time);
                    } else if (editable && !curve_editing() &&
                               std::abs(key.authored_pose[channel]) <= 1e8) {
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
            }
            if (position_graph_dragging_ && position_graph_axis_ == int(channel)) {
                position_graph_draft_ = std::clamp(
                    position_graph_original_ + (double(position_graph_mouse_y_) - io.MousePos.y) *
                                                   position_graph_units_per_pixel_,
                    channel_min(channel), channel_max(channel));
                const auto& key = graph->graph_keys()[position_graph_index_];
                double displayed =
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
                    // Earlier camera wins an exact tie. Sources are read only;
                    // attached neighbors are valid alignment references too.
                    if (position_graph_index_)
                        consider(position_graph_index_ - 1);
                    if (position_graph_index_ + 1 < graph->graph_keys().size())
                        consider(position_graph_index_ + 1);
                }
                displayed = key.pose[channel] + position_graph_draft_ - position_graph_original_;
                const auto draft = screen(position_graph_time_, displayed);
                curve_draft_outside_ = draft.y < a.y || draft.y > b.y;
                curve_draft_point_ = ImVec2(draft.x, std::clamp(draft.y, a.y + 8 * s, b.y - 8 * s));
                const auto color = GetColorU32(curve_color(channel_color(channel)));
                if (curve_snapped_neighbor_ >= 0 && draft.y >= a.y && draft.y <= b.y)
                    draw->AddLine(ImVec2(a.x, draft.y), ImVec2(b.x, draft.y),
                                  GetColorU32(curve_color(channel_color(channel), .45f)), s);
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
                    if (position_graph_draft_ != position_graph_original_)
                        request_curve(EditorAction::SetCameraCurveValue, *graph,
                                      position_graph_index_, channel, position_graph_draft_);
                    position_graph_dragging_ = false;
                    clear_curve_preview();
                }
            }
            draw->PopClipRect();
            if (hovered && !curve_editing() && !right_cancelled) {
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
            SetTooltip("%s", reason);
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
            SetTooltip("Playback speed");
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
    const float y = GetWindowHeight() / s - 47;
    k::BeginRegion(o, 1120);
    k::At(17, y - 37);
    k::Text(reason, t::text_dim);
    k::At(17, y - 11);
    const auto divider = k::Place(1086, 1);
    GetWindowDrawList()->AddRectFilled(divider.Min, divider.Max, t::U32(t::border_default));
    k::At(17, y);
    if (k::Button("Play cinematic", 108, k::Btn::Primary,
                  !state.ready || state.busy || locked || state.camera_count < 2 || !matching ||
                      state.playing || !state.paused || state.attach_preview ||
                      cinematic_preparing_)) {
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
    k::At(135, y);
    if (k::Button("Seek here", 83, k::Btn::Secondary,
                  !state.ready || state.busy || locked || state.playing ||
                      state.attach_preview || !matching))
        d.send(EditorAction::SeekShot, lite_shot_time_);
    char shot[64];
    std::snprintf(shot, sizeof(shot), "%.2f / %.2f s", lite_shot_time_, state.duration);
    k::At(228, y + 7);
    k::Text(shot, t::text_muted);
    CameraPose p{};
    p[0] = list.revision;
    k::At(315, y);
    if (k::Button("Undo", 57, k::Btn::Secondary, !can_select || !(list.flags & 1)))
        d.send(EditorAction::UndoShot, 0, &p);
    k::At(382, y);
    if (k::Button("More", 56))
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
        if (k::Button("Redo", 132, k::Btn::Secondary, !can_select || !(list.flags & 2)))
            d.send(EditorAction::RedoShot, 0, &p);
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
    k::BeginRegion(o, 1120);
    k::At(751, y + 7);
    k::Text("Speed", t::text_muted);
    const double speeds[]{.05, .1, .25, .5, 1, 2, 4};
    const char* labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
    int speed = 4;
    for (int i = 0; i < 7; ++i)
        if (std::abs(speeds[i] - state.playback_speed) < .0001)
            speed = i;
    k::At(796, y);
    if (k::Dropdown("##curve-speed", &speed, labels, 7, 80,
                    !state.ready || state.busy || locked))
        d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
    auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
    bool value = pause.value != 0;
    k::At(886, y + 6);
    if (k::Checkbox("Pause after capture", &value) &&
        d.send(EditorAction::SetPauseAfterCapture, value ? 1 : 0)) {
        pause.value = value ? 1 : 0;
        pause.pending_until = GetTime() + 1;
    }
    k::At(1025, y);
    if (k::Button(state.paused ? "Resume" : "Pause", 78, k::Btn::Secondary,
                  !state.ready || state.busy || locked))
        d.send(EditorAction::PlayPause);
    k::EndRegion();
}

// ----- Curves dock sources: Camera | Move | Face ------------------------------------
namespace {
constexpr unsigned kAnimCurveColors[9]{0xE5675F, 0x7BC86C, 0x5AA2F0, 0xF08A7E, 0x9ADB8C,
                                       0x86B9F5, 0xB18CFF, 0xF2A65A, 0x6FD3C8};

constexpr float kCurveSourceX[3]{325, 383, 433}, kCurveSourceW[3]{56, 48, 44};
// Move / Face channel groups (the camera's Position / Rotation / Framing
// counterpart): group pills on row 1, its channel pills on row 2.
struct AnimCurveGroup {
    const char* label;
    unsigned channels[4];
    unsigned count;
    float w;
};
constexpr AnimCurveGroup kMoveCurveGroups[4]{
    {"Position###curve-anim-group-0", {0, 1, 2}, 3, 72},
    {"Rotation###curve-anim-group-1", {3, 4, 5}, 3, 74},
    {"Scale###curve-anim-group-2", {6}, 1, 56},
    {"Light###curve-anim-group-3", {7, 8}, 2, 52}};
constexpr AnimCurveGroup kFaceCurveGroups[4]{
    {"Eyes###curve-anim-group-0", {1, 5}, 2, 52},
    {"Brows###curve-anim-group-1", {3, 4}, 2, 58},
    {"Mouth###curve-anim-group-2", {2, 6, 7, 8}, 4, 60},
    {"Strength###curve-anim-group-3", {0}, 1, 72}};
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
    else if (channel < 3)
        std::snprintf(out, size, "%.2f", value);
    else if (channel < 6)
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
    // Camera | Move | Face: a segmented switcher; a source without keys on the
    // Scene selection is dimmed.
    static const char* const kIds[3]{"Camera###curve-source-0", "Move###curve-source-1",
                                     "Face###curve-source-2"};
    static const char* const kTips[3]{
        "Camera: the shot camera's position, rotation and framing curves.",
        "Move: the selected object's Move keys (position, rotation, scale and a light's "
        "intensity and softness).",
        "Face: the selected character's face sliders on its Pose keys."};
    curve_source_rect_ = ImVec4(1e9f, 1e9f, -1e9f, -1e9f);
    for (int source = 0; source < 3; ++source) {
        const bool available = (curve_sources_mask_ & (1u << source)) != 0;
        k::At(kCurveSourceX[source], 17);
        if (k::Tab(kIds[source], curve_source_ == source, kCurveSourceW[source], !available) &&
            available && curve_source_ != source) {
            cancel_position_graph();
            ImGui::ClearActiveID();
            curve_anim_drag_ = {};
            curve_bezier_drag_ = {};
            curve_source_ = source;
        }
        const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        curve_source_rect_ = ImVec4(std::min(curve_source_rect_.x, lo.x),
                                    std::min(curve_source_rect_.y, lo.y),
                                    std::max(curve_source_rect_.z, hi.x),
                                    std::max(curve_source_rect_.w, hi.y));
        k::ItemTooltip(available ? kTips[source]
                       : source == 1
                           ? "Move: select an object with Move keys in the Scene drawer."
                           : "Face: select a character with Pose keys in the Scene drawer.");
    }
    k::At(800, 23);
    k::Checkbox("Normalize", &curve_normalize_);
    {
        const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        curve_normalize_rect_ = ImVec4(lo.x, lo.y, hi.x, hi.y);
    }
    k::ItemTooltip("Normalize: scale each channel to its own range (0 to 100%) so curves of "
                   "different sizes overlay. The active channel stays editable.");
}

void OverlayPanel::draw_curve_anim_workspace(const EditorSnapshot& state,
                                             const EditorCameraList& list) {
    using namespace ImGui;
    namespace k = rail_kit;
    namespace t = rail_theme;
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
                          !state.renderlock_exporting && !locked;
    const bool can_select = state.ready && !state.busy && state.paused && !state.playing &&
                            !state.attach_preview && state.owner == EditorOwner::Panel && !locked;
    const auto graph = visualization_snapshot();
    const bool matching = graph && graph->enabled() && graph->project_revision() == list.revision &&
                          graph->camera_count() == list.total;
    const auto o = GetWindowPos();
    auto* dl = GetWindowDrawList();
    for (auto& rect : curve_ease_rects_)
        rect = ImVec4();
    curve_anim_plot_rect_ = ImVec4();
    curve_value_pill_[0] = '\0';

    draw_timeline_modes();
    dl->AddRectFilled(ImVec2(o.x + 312 * s, o.y + 22 * s), ImVec2(o.x + 313 * s, o.y + 42 * s),
                      t::U32(t::border_default));
    draw_curve_source_header(state);

    // The uid's keys, by time (the editor keeps its own order; indices are its).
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
    auto key_time = [&](int index) -> double {
        return face ? timeline->poses[std::size_t(index)].time
                    : timeline->moves[std::size_t(index)].time;
    };
    std::sort(keys.begin(), keys.end(),
              [&](int a, int b) { return key_time(a) < key_time(b); });
    const unsigned channel_count =
        face ? anim::kFaceCurveChannels
             : light ? anim::kMoveCurveChannels : anim::kMoveCurveObjectChannels;
    unsigned& channel_slot = curve_anim_channel_[face ? 1 : 0];
    if (channel_slot >= channel_count)
        channel_slot = 0;
    const unsigned channel = channel_slot;
    // Resolve the selected key by its time (a retime re-sorts the editor's list).
    curve_anim_key_ = -1;
    if (curve_anim_key_at_ >= 0)
        for (int index : keys)
            if (std::abs(key_time(index) - curve_anim_key_at_) < 1e-3) {
                curve_anim_key_ = index;
                break;
            }
    if (curve_anim_drag_.active &&
        (!editable || std::find(keys.begin(), keys.end(), curve_anim_drag_.key) == keys.end()))
        curve_anim_drag_ = {};
    if (curve_bezier_drag_.active &&
        (!editable || curve_bezier_drag_.key != curve_anim_key_))
        curve_bezier_drag_ = {};
    // The selected key's segment to its next key (the one its ease shapes).
    int next_key = -1;
    if (curve_anim_key_ >= 0) {
        const auto at = std::find(keys.begin(), keys.end(), curve_anim_key_);
        if (at != keys.end() && at + 1 != keys.end())
            next_key = *(at + 1);
    }
    curve_bezier_points_[0] = curve_bezier_points_[1] = ImVec2();
    auto key_value = [&](int index) -> double {
        return face ? anim::face_channel(timeline->poses[std::size_t(index)].pose, channel)
                    : anim::move_channel(timeline->moves[std::size_t(index)], channel);
    };
    auto key_easing = [&](int index) {
        return face ? timeline->poses[std::size_t(index)].easing
                    : timeline->moves[std::size_t(index)].easing;
    };
    auto key_bezier = [&](int index) {
        return face ? timeline->poses[std::size_t(index)].bezier
                    : timeline->moves[std::size_t(index)].bezier;
    };
    const EditorAction key_action =
        face ? EditorAction::SceneAnimPoseKey : EditorAction::SceneAnimMoveKey;
    auto send_easing = [&](anim::Easing easing) {
        if (!editable || curve_anim_key_ < 0 ||
            (key_easing(curve_anim_key_) == easing && !key_bezier(curve_anim_key_).on))
            return;
        CameraPose p{};
        p[0] = 2;
        p[1] = double(easing);
        d.send(key_action, double(curve_anim_key_), &p);
    };

    // Row 2: channel, context, Ease bar and the value pill.
    {
        const AnimCurveGroup* groups = face ? kFaceCurveGroups : kMoveCurveGroups;
        const unsigned group_count = face || light ? 4u : 3u;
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
        float gx = 485;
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
        // The object's name and the selected key (elided before the Ease bar at x = 556).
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
        const float max_ctx = std::max(0.f, 548.f - (cx + 10.f));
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
        k::At(556, 64);
        k::Text("Ease", t::text_muted);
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
             "Linear: constant speed into the next key."},
            {"Easy Ease###curve-ease-smooth", anim::Easing::Smooth, 658, 78,
             "Easy Ease (F9): slow out of the key and into the next."},
            {"Step###curve-ease-step", anim::Easing::Step, 740, 52,
             "Step: hold the value, then jump at the next key."}};
        for (unsigned i = 0; i < 3; ++i) {
            k::At(buttons[i].x, 57);
            if (k::Tab(buttons[i].label, current == buttons[i].easing, buttons[i].w,
                       !editable || curve_anim_key_ < 0))
                send_easing(buttons[i].easing);
            const auto lo = GetItemRectMin(), hi = GetItemRectMax();
            curve_ease_rects_[i] = ImVec4(lo.x, lo.y, hi.x, hi.y);
            k::ItemTooltip(curve_anim_key_ < 0 ? "Select a key to set its easing."
                                               : buttons[i].tip);
        }
        if (custom || curve_bezier_drag_.active) {
            k::At(800, 64);
            k::Text("Custom", kEaseGold);
        }
        char number[48];
        const double shown =
            curve_anim_drag_.active ? curve_anim_drag_.value
            : curve_anim_key_ >= 0  ? key_value(curve_anim_key_)
                                    : 0.0;
        if (curve_anim_key_ >= 0 || curve_anim_drag_.active) {
            format_anim_value(number, sizeof(number), face, channel, shown);
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s  %s",
                          face ? anim::kFaceCurveLabels[channel] : anim::kMoveCurveLabels[channel],
                          number);
        } else
            std::snprintf(curve_value_pill_, sizeof(curve_value_pill_), "%s",
                          face ? anim::kFaceCurveLabels[channel] : anim::kMoveCurveLabels[channel]);
        k::At(930, 57);
        k::Field(curve_value_pill_, 173, curve_anim_key_ < 0);
        k::ItemTooltip("The selected key's value. Drag the key up or down to change it, "
                       "sideways to retime it (Shift snaps to the playhead and other keys).");
    }

    // The plot: every sample through the evaluator, exactly as playback shows it.
    const ImVec2 box0(o.x + 17 * s, o.y + 97 * s), box1(o.x + 1103 * s, o.y + 247 * s);
    const ImVec2 a(box0.x + 62 * s, box0.y + 8 * s), b(box1.x - 12 * s, box1.y - 24 * s);
    curve_anim_plot_rect_ = ImVec4(a.x, a.y, b.x, b.y);
    curve_anim_points_.assign(timeline ? (face ? timeline->poses.size() : timeline->moves.size())
                                       : 0,
                              ImVec2());
    SetCursorScreenPos(box0);
    InvisibleButton("##curve-anim-plot", ImVec2(box1.x - box0.x, box1.y - box0.y),
                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = IsItemHovered();
    dl->AddRectFilled(box0, box1, t::U32(t::bg_field), 4 * s);
    const double duration =
        timeline ? std::max(0.1, double(std::max(timeline->duration, 0.1f))) : 1.0;
    const double now = timeline && timeline->active() ? scene_sandbox_runtime::anim_clock().time
                       : timeline                     ? double(timeline->playhead)
                                                      : 0.0;
    const float time_left = a.x + 6 * s, time_right = b.x - 6 * s;
    auto time_x = [&](double time) {
        return time_left + float(time / duration) * (time_right - time_left);
    };
    // The draft timeline: the dragged key's live value and time.
    anim::Timeline draft_storage;
    const anim::Timeline* plotted = timeline.get();
    if (curve_bezier_drag_.active && timeline) {
        draft_storage = *timeline;
        const auto index = std::size_t(curve_bezier_drag_.key);
        const float* h = curve_bezier_drag_.handles;
        const anim::BezierEase draft = anim::quantize_bezier(h[0], h[1], h[2], h[3]);
        if (face) {
            draft_storage.poses[index].bezier = draft;
            draft_storage.poses[index].easing = anim::Easing::Smooth;
        } else {
            draft_storage.moves[index].bezier = draft;
            draft_storage.moves[index].easing = anim::Easing::Smooth;
        }
        plotted = &draft_storage;
    } else if (curve_anim_drag_.active && timeline) {
        draft_storage = *timeline;
        const auto index = std::size_t(curve_anim_drag_.key);
        if (face) {
            anim::set_face_channel(draft_storage.poses[index].pose, channel,
                                   float(curve_anim_drag_.value));
            draft_storage.poses[index].time = float(curve_anim_drag_.time);
        } else {
            anim::set_move_channel(draft_storage.moves[index], channel,
                                   float(curve_anim_drag_.value));
            draft_storage.moves[index].time = float(curve_anim_drag_.time);
        }
        plotted = &draft_storage;
    }
    const int samples = std::clamp(int((time_right - time_left) / (2 * s)), 64, 900);
    std::vector<double> sample_times;
    sample_times.reserve(std::size_t(samples) + 1 + keys.size() * 2);
    for (int i = 0; i <= samples; ++i)
        sample_times.push_back(duration * i / samples);
    for (int index : keys) {
        const bool dragged = curve_anim_drag_.active && curve_anim_drag_.key == index;
        const double kt = std::clamp(
            dragged ? double(float(curve_anim_drag_.time)) : key_time(index), 0.0, duration);
        if (kt > 1e-5)
            sample_times.push_back(kt - 1e-5);
        sample_times.push_back(kt);
    }
    std::sort(sample_times.begin(), sample_times.end());
    sample_times.erase(std::unique(sample_times.begin(), sample_times.end(),
                                   [](double x, double y) { return std::abs(x - y) < 1e-7; }),
                       sample_times.end());
    auto channel_range = [&](unsigned ch) {
        double low = 1e300, high = -1e300;
        for (int i = 0; i <= samples; ++i) {
            float v = 0;
            if (timeline && anim::sample_curve(*timeline, face, uid, ch, duration * i / samples, v)) {
                low = std::min(low, double(v));
                high = std::max(high, double(v));
            }
        }
        if (curve_anim_drag_.active && ch == channel) {
            low = std::min(low, curve_anim_drag_.value);
            high = std::max(high, curve_anim_drag_.value);
        }
        if (low > high)
            low = high = 0;
        const double flat = face ? 10.0 : !face && ch == 6 ? .1 : ch < 3 ? 10.0 : 5.0;
        anim::CurveRange range = anim::curve_range(low, high, flat);
        const double pad = (range.high - range.low) * .12;
        range.low -= pad;
        range.high += pad;
        return range;
    };
    // While dragging, keep the range the drag started with (no jitter).
    anim::CurveRange drag_range{curve_anim_range_[0], curve_anim_range_[1]};
    auto hold_range = [&](const anim::CurveRange& held) {
        drag_range = held;
        curve_anim_range_[0] = held.low;
        curve_anim_range_[1] = held.high;
    };
    const anim::CurveRange range =
        curve_anim_drag_.active && curve_anim_drag_.moved ? drag_range : channel_range(channel);
    auto value_y = [&](const anim::CurveRange& r, double value) {
        const double unit = curve_normalize_ ? anim::curve_normalize(r, value)
                                             : (value - range.low) / (range.high - range.low);
        return b.y - float(unit) * (b.y - a.y);
    };
    // Grid and labels.
    for (int i = 0; i < 3; ++i) {
        const float y = a.y + (b.y - a.y) * i * .5f;
        dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), t::U32(ImVec4(1, 1, 1, .06f)));
        char label[48];
        if (curve_normalize_)
            std::snprintf(label, sizeof(label), "%d%%", 100 - i * 50);
        else
            format_anim_value(label, sizeof(label), face, channel,
                              range.high - (range.high - range.low) * i * .5);
        dl->AddText(ImVec2(a.x - 8 * s - CalcTextSize(label).x, y - GetFontSize() * .5f),
                    t::U32(t::text_dim), label);
    }
    for (int i = 0; i <= 5; ++i) {
        const float x = time_left + (time_right - time_left) * float(i) / 5;
        dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), t::U32(ImVec4(1, 1, 1, .04f)));
        char label[32];
        std::snprintf(label, sizeof(label), "%.2f s", duration * i / 5);
        const float w = CalcTextSize(label).x;
        dl->AddText(ImVec2(std::clamp(x - w * .5f, a.x, b.x - w), b.y + 6 * s),
                    t::U32(t::text_dim), label);
    }
    dl->PushClipRect(a, b, true);
    auto draw_channel = [&](unsigned ch, bool active) {
        const anim::CurveRange r = ch == channel ? range : channel_range(ch);
        const ImU32 color = t::U32(anim_curve_color(face, ch, active ? 1.f : .32f));
        const float thickness = (active ? 2.f : 1.f) * s;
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
    if (curve_normalize_)
        for (unsigned ch = 0; ch < channel_count; ++ch)
            if (ch != channel)
                draw_channel(ch, false);
    if (!keys.empty())
        draw_channel(channel, true);
    // Playhead.
    if (timeline) {
        const float x = time_x(std::clamp(now, 0.0, duration));
        dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), t::U32(t::Mix(t::accent_default,
                                                                   ImVec4(1, 1, 1, 1), .2f)),
                    s);
    }
    // Keys: Linear diamond, Easy Ease circle, Step square; the selected key gold.
    int hit = -1;
    for (int index : keys) {
        const bool dragged = curve_anim_drag_.active && curve_anim_drag_.key == index;
        const double time = dragged ? curve_anim_drag_.time : key_time(index);
        const double value = dragged ? curve_anim_drag_.value : key_value(index);
        const ImVec2 p(time_x(time), std::clamp(value_y(range, value), a.y + 2 * s, b.y - 2 * s));
        curve_anim_points_[std::size_t(index)] = p;
        const bool chosen = index == curve_anim_key_ || dragged;
        const ImU32 fill = t::U32(chosen ? kEaseGold : anim_curve_color(face, channel));
        const ImU32 edge = t::U32(chosen ? ImVec4(1, 1, 1, 1) : ImVec4(0, 0, 0, .55f));
        const float r = (chosen ? 5.5f : 4.5f) * s;
        switch (key_easing(index)) {
        case anim::Easing::Linear:
            dl->AddQuadFilled(ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y), ImVec2(p.x, p.y + r),
                              ImVec2(p.x - r, p.y), fill);
            dl->AddQuad(ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y), ImVec2(p.x, p.y + r),
                        ImVec2(p.x - r, p.y), edge, s);
            break;
        case anim::Easing::Step:
            dl->AddRectFilled(ImVec2(p.x - r * .8f, p.y - r * .8f),
                              ImVec2(p.x + r * .8f, p.y + r * .8f), fill);
            dl->AddRect(ImVec2(p.x - r * .8f, p.y - r * .8f), ImVec2(p.x + r * .8f, p.y + r * .8f),
                        edge, 0, 0, s);
            break;
        default:
            dl->AddCircleFilled(p, r, fill, 16);
            dl->AddCircle(p, r, edge, 16, s);
            if (key_bezier(index).on)
                dl->AddCircleFilled(p, 1.6f * s, edge, 8);
            break;
        }
        if (hovered && std::hypot(io.MousePos.x - p.x, io.MousePos.y - p.y) < 8 * s)
            hit = index;
    }
    dl->PopClipRect();
    // Bezier ease handles on the selected key's segment (not a Step hold): x is
    // the share of the segment's time, y its progress to the next key's value.
    // A flat segment uses a signed 48 px span inside the plot box anchored to
    // each endpoint (seg0 for handle 0, seg1 for handle 1) so Easy Ease arms
    // stay horizontal on both ends and never clip outside [a.y, b.y].
    int handle_hit = -1;
    ImVec2 seg0, seg1;
    float seg_dy = 0;
    bool flat_seg = false;
    const bool handles_shown =
        next_key >= 0 && !curve_anim_drag_.active &&
        (key_bezier(curve_anim_key_).on || key_easing(curve_anim_key_) != anim::Easing::Step);
    if (handles_shown) {
        seg0 = curve_anim_points_[std::size_t(curve_anim_key_)];
        seg1 = curve_anim_points_[std::size_t(next_key)];
        flat_seg = std::abs(seg1.y - seg0.y) < 24 * s;
        if (flat_seg)
            seg_dy = (seg0.y - a.y < 64 * s) ? 48 * s : -48 * s;
        else
            seg_dy = seg1.y - seg0.y;
    }
    auto handle_screen = [&](int idx, float hx, float hy) {
        const float px = seg0.x + hx * (seg1.x - seg0.x);
        const float py = !flat_seg   ? seg0.y + hy * seg_dy
                         : idx == 0  ? seg0.y + hy * seg_dy
                                     : seg1.y + (hy - 1.f) * seg_dy;
        return ImVec2(px, py);
    };
    if (handles_shown && seg1.x - seg0.x >= 12 * s) {
        anim::BezierEase shown = key_bezier(curve_anim_key_);
        if (!shown.on)
            shown = anim::bezier_preset(key_easing(curve_anim_key_));
        float h[4]{shown.x1, shown.y1, shown.x2, shown.y2};
        if (curve_bezier_drag_.active)
            std::copy(curve_bezier_drag_.handles, curve_bezier_drag_.handles + 4, h);
        const ImVec2 points[2]{handle_screen(0, h[0], h[1]), handle_screen(1, h[2], h[3])};
        const ImU32 arm = t::U32(ImVec4(kEaseGold.x, kEaseGold.y, kEaseGold.z, .7f));
        dl->PushClipRect(box0, box1, true);
        for (unsigned i = 0; i < 2; ++i) {
            curve_bezier_points_[i] = points[i];
            const ImVec2 anchor = i == 0 ? seg0 : seg1;
            dl->AddLine(anchor, points[i], arm, s);
            const bool hot = (curve_bezier_drag_.active && curve_bezier_drag_.handle == int(i)) ||
                             (hovered && !curve_bezier_drag_.active &&
                              std::hypot(io.MousePos.x - points[i].x,
                                         io.MousePos.y - points[i].y) < 7 * s);
            if (hot && !curve_bezier_drag_.active)
                handle_hit = int(i);
            dl->AddCircleFilled(points[i], (hot ? 4.5f : 3.5f) * s,
                                t::U32(hot ? ImVec4(1, 1, 1, 1) : kEaseGold), 12);
            dl->AddCircle(points[i], (hot ? 4.5f : 3.5f) * s, t::U32(ImVec4(0, 0, 0, .6f)), 12,
                          s);
        }
        dl->PopClipRect();
        if (handle_hit >= 0) {
            hit = -1;
            k::ShowTooltip(handle_hit == 0
                               ? "Ease out of this key: drag to shape the segment "
                                 "(snaps to Linear and Easy Ease).\nEsc or right-click cancels."
                               : "Ease into the next key: drag to shape the segment "
                                 "(snaps to Linear and Easy Ease).\nEsc or right-click cancels.");
        }
        if (hovered && handle_hit >= 0 && editable && IsMouseClicked(ImGuiMouseButton_Left)) {
            auto& drag = curve_bezier_drag_;
            drag.active = true;
            drag.key = curve_anim_key_;
            drag.handle = handle_hit;
            std::copy(h, h + 4, drag.handles);
            std::copy(h, h + 4, drag.original);
            drag.mouse = io.MousePos;
        }
    } else {
        curve_bezier_drag_ = {};
    }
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
    if (curve_bezier_drag_.active) {
        auto& drag = curve_bezier_drag_;
        if (IsMouseClicked(ImGuiMouseButton_Right) || IsKeyPressed(ImGuiKey_Escape, false)) {
            drag = {};
        } else {
            const float span_x = std::max(1.f, seg1.x - seg0.x);
            float hx = std::clamp((io.MousePos.x - seg0.x) / span_x, 0.f, 1.f);
            const float raw_hy = !flat_seg          ? (io.MousePos.y - seg0.y) / seg_dy
                                 : drag.handle == 0 ? (io.MousePos.y - seg0.y) / seg_dy
                                                    : 1.f + (io.MousePos.y - seg1.y) / seg_dy;
            float hy = std::clamp(raw_hy, anim::kBezierYMin, anim::kBezierYMax);
            // Snap to the Linear and Easy Ease handle points (6 px).
            const float third = drag.handle == 0 ? 1.f / 3 : 2.f / 3;
            const float snaps[2][2]{{third, third}, {third, drag.handle == 0 ? 0.f : 1.f}};
            for (const auto& snap : snaps) {
                const ImVec2 at = handle_screen(drag.handle, snap[0], snap[1]);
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
                if (editable && changed) {
                    // Back on a preset: the preset itself (op 2), no handles.
                    if (anim::bezier_linear(result))
                        send_easing(anim::Easing::Linear);
                    else if (result.same(anim::bezier_preset(anim::Easing::Smooth)))
                        send_easing(anim::Easing::Smooth);
                    else {
                        CameraPose p{};
                        p[0] = 5;
                        p[1] = result.x1;
                        p[2] = result.y1;
                        p[3] = result.x2;
                        p[4] = result.y2;
                        d.send(key_action, double(drag.key), &p);
                    }
                }
                drag = {};
            } else if (!IsMouseDown(ImGuiMouseButton_Left)) {
                drag = {};
            }
        }
    }
    // Click selects a key (and starts a drag); empty space clears the selection.
    if (hovered && IsMouseClicked(ImGuiMouseButton_Left) && !curve_anim_drag_.active &&
        !curve_bezier_drag_.active && handle_hit < 0) {
        if (hit >= 0) {
            curve_anim_key_ = hit;
            curve_anim_key_at_ = key_time(hit);
            if (editable) {
                curve_anim_drag_.active = true;
                curve_anim_drag_.moved = false;
                curve_anim_drag_.key = hit;
                curve_anim_drag_.value = curve_anim_drag_.original_value = key_value(hit);
                curve_anim_drag_.time = curve_anim_drag_.original_time = key_time(hit);
                curve_anim_drag_.mouse = io.MousePos;
                hold_range(range);
            }
        } else {
            curve_anim_key_ = -1;
            curve_anim_key_at_ = -1;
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
                hold_range(range);
            }
            if (drag.moved) {
                const anim::CurveRange& r = drag_range;
                const double per_pixel = (r.high - r.low) / std::max(1.f, b.y - a.y);
                double value = drag.original_value - double(delta.y) * per_pixel;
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
                drag.value = value;
                double time = drag.original_time + double(delta.x) * duration /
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
                drag.time = time;
            }
            if (IsMouseReleased(ImGuiMouseButton_Left)) {
                const bool retime = drag.moved && std::abs(drag.time - drag.original_time) > 1e-6;
                const bool revalue = drag.moved && drag.value != drag.original_value;
                if (editable && (retime || revalue)) {
                    CameraPose p{};
                    p[0] = 4;
                    p[1] = face ? double(unsigned(anim::kFaceCurveDetails[channel]))
                                : double(channel);
                    p[2] = drag.value;
                    p[3] = retime ? 1 : 0;
                    p[4] = retime ? drag.time : 0;
                    if (d.send(key_action, double(drag.key), &p))
                        curve_anim_key_at_ = retime ? drag.time : drag.original_time;
                }
                drag = {};
            }
        }
    }
    // F9: Easy Ease on the selected key while the dock is hovered or focused.
    const bool dock_hot =
        IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
        IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    curve_ease_key_live_ = dock_hot && !io.WantTextInput && editable && curve_anim_key_ >= 0;
    if (curve_ease_key_live_ && IsKeyPressed(ImGuiKey_F9, false) && !io.KeyCtrl && !io.KeyAlt &&
        !io.KeyShift)
        send_easing(anim::Easing::Smooth);

    const char* reason = locked              ? "Finish recording to edit curves"
                         : !item             ? "Select an object in the Scene drawer"
                         : keys.empty()      ? "No keys on this track yet"
                         : !state.paused || state.playing ? "Pause playback to edit curves"
                         : curve_anim_drag_.active
                             ? "Release applies | Shift snaps time | Right-click cancels"
                         : curve_bezier_drag_.active
                             ? "Release applies the ease | Esc or right-click cancels"
                             : "Drag keys: value / time | Drag handles: ease | F9 Easy Ease";
    draw_curve_rail_footer(state, list, reason, can_select, matching, locked);
}
} // namespace dolly
