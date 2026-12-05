#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
#include "dolly_visualization_runtime.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
namespace dolly {
// 188 px docked; the curve view is 341 px (one After Effects-style graph for
// Camera, Move and Face); the Anim dock is 230 px by default and resizable
// (180 .. 560).
float OverlayPanel::docked_transport_height(const EditorSnapshot& state) const {
    return docked_transport_height(state, panel_scale);
}
float OverlayPanel::docked_transport_height(const EditorSnapshot& state, float s) const {
    if (anim_view_)
        return anim_dock_height() * s;
    (void)state;
    if (!curve_view_)
        return 188 * s;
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
    const float height = docked_transport_height(state, scale);
    const float width = 1120 * scale;
    const float x0 = (display.x - width) * .5f + rail_bar_offset_.x;
    const float top = display.y - height - 8 * scale + rail_bar_offset_.y;
    return ImVec4(x0 - 8 * scale, top - 8 * scale, x0 + width + 8 * scale,
                  top + height + 8 * scale);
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
    // A new replay session drops the Anim dock's playback and scrub.
    if (const auto graph = visualization_snapshot()) {
        if (graph->session_id() != anim_session_) {
            if (anim_session_)
                stop_anim_transport();
            anim_session_ = graph->session_id();
        }
    }
    const bool curves_full = curve_view_ && curve_fullscreen_;
    const float full_margin = 12 * s;
    const float width = curves_full ? std::max(640 * s, io.DisplaySize.x - 2 * full_margin) : 1120 * s;
    const float height = curves_full ? std::max(341 * s, io.DisplaySize.y - 2 * full_margin)
                                     : docked_transport_height(state);
    if (curves_full) {
        ImGui::SetNextWindowPos(ImVec2(full_margin, full_margin));
    } else {
        const float left = (io.DisplaySize.x - width) * .5f;
        rail_bar_offset_.x = std::clamp(rail_bar_offset_.x, -left, left);
        rail_bar_offset_.y =
            std::clamp(rail_bar_offset_.y, -(io.DisplaySize.y - height - 8 * s), 8 * s);
        ImGui::SetNextWindowPos(ImVec2(left + rail_bar_offset_.x,
                                       io.DisplaySize.y - height - 8 * s + rail_bar_offset_.y));
    }
    ImGui::SetNextWindowSize(ImVec2(width, height));
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        curve_view_ ? ImVec2(17 * s, 17 * s) : ImVec2());
    ImGui::Begin("##lite-timeline", nullptr, flags);
    ImGui::SetWindowFontScale(s / rail_font_dpi_);
    const auto o = ImGui::GetWindowPos();
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(o, ImVec2(o.x + width, o.y + height), t::U32(t::bg_surface), 6 * s);
    if (rail_background_)
        dl->AddImageRounded(rail_background_, o, ImVec2(o.x + width, o.y + height), ImVec2(),
                            ImVec2(1, 1), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), 6 * s);
    dl->AddRect(ImVec2(o.x + .5f * s, o.y + .5f * s),
                ImVec2(o.x + width - .5f * s, o.y + height - .5f * s), t::U32(t::timeline_stroke),
                6 * s, 0, s);
    if (curve_view_) {
        // The graph engine retains its revision/session-bound edits and preview cancellation.
        // The surrounding rail has no persisted Arrange geometry.
        ImGui::SetCursorPos(ImVec2(17 * s, 17 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(17 * s, 17 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * s, 7 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * s, 10 * s));
        draw_curve_workspace(state, list);
        ImGui::PopStyleVar(3);
    } else if (anim_view_) {
        cancel_position_graph();
        draw_anim_workspace(state);
    } else {
        cancel_position_graph();
        k::BeginRegion(o, 1120);
        {
            f::Greyed dim(!state.ready || state.busy);
            draw_dock_modes();
            k::At(312, 17);
            if (k::Button("Play cinematic", 108, k::Btn::Primary,
                          state.camera_count < 2 || !have_list || state.playing || !state.paused ||
                              state.attach_preview || locked || cinematic_preparing_)) {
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
            // Player identity is supplied by the replay index; no preview names or kills.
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
            auto focus = [&]() {
                if (state.ready && !state.busy && state.paused && !state.playing &&
                    !state.attach_preview)
                    d.send(EditorAction::FocusReplayPlayer, replay_player_filter_);
            };
            if (!stage) {
            k::At(503.5f, 17);
            if (k::ChevronButton("##previous-player", k::Dir::Left,
                                 players.empty() || state.playing || state.attach_preview)) {
                player = (player + int(players.size()) - 1) % int(players.size());
                replay_player_filter_ = players[player];
                focus();
            }
            const char* name =
                player >= 0 ? replay_player_name(events, replay_player_filter_) : "Players";
            const float name_width = std::min(300.f, std::ceil(k::TextWidth(name) + 26));
            k::At(538.5f, 17);
            if (k::Button(name, name_width, k::Btn::Field, players.empty(), k::Align::Left))
                focus();
            if (ImGui::IsItemHovered()) {
                char tooltip[512];
                unsigned kills = 0, deaths = 0;
                for (unsigned i = 0; i < events.count; ++i) {
                    auto kind = replay_event_kind(events.kills[i], replay_player_filter_);
                    kills += kind == ReplayEventKind::Kill;
                    deaths += kind == ReplayEventKind::Death;
                }
                std::snprintf(
                    tooltip, sizeof(tooltip),
                    "%s\n%u kills | %u deaths\nClick the name or arrows to follow this player.",
                    name, kills, deaths);
                k::ShowTooltip(tooltip);
            }
            k::At(538.5f + name_width + 5, 17);
            if (k::ChevronButton("##next-player", k::Dir::Right,
                                 players.empty() || state.playing || state.attach_preview)) {
                player = (player + 1) % int(players.size());
                replay_player_filter_ = players[player];
                focus();
            }
            }
            k::At(743, 24);
            k::Text(stage ? "Wheel: zoom" : "Kills  |  Wheel: zoom", t::text_dim, k::Role::Body, 16,
                    360, k::Align::Right);
            const bool shot = lite_campath_timeline_;
            const float track_end = shot ? 835.f : 903.f;
            rail_track_rect_ =
                ImVec4(o.x + 71 * s, o.y + 94 * s, o.x + track_end * s, o.y + 94 * s);
            k::At(17, 85);
            k::Text(shot ? "Shot" : "Tick", t::text_muted);
            SliderRow track{};
            {
                f::Inert inert(state.playing || state.attach_preview ||
                               (shot ? !state.camera_count
                                     : !(have_info && (info.flags & 2) && info.total_ticks > 0)));
                if (shot) {
                    if (!ImGui::IsAnyItemActive() &&
                        (lite_shot_playhead_ != state.playhead ||
                         lite_shot_duration_ != state.duration ||
                         (have_list && lite_shot_revision_ != list.revision))) {
                        lite_shot_time_ = float(std::clamp(state.playhead, 0., state.duration));
                        lite_shot_playhead_ = state.playhead;
                        lite_shot_duration_ = state.duration;
                        lite_shot_revision_ = have_list ? list.revision : 0;
                    }
                    const auto guides = visualization_snapshot();
                    track = slider_row("##lite-shot-position", "Shot", &lite_shot_time_, 0,
                                       float(std::max(state.duration, .001)), nullptr, 42,
                                       guides.get(), true);
                    lite_shot_time_ = std::clamp(lite_shot_time_, 0.f, float(state.duration));
                } else {
                    const auto total = have_info && (info.flags & 2) ? info.total_ticks : -1;
                    if (total != lite_replay_total_seen_) {
                        timeline_view_id_ = nullptr;
                        lite_replay_total_seen_ = total;
                    }
                    const std::int64_t min_tick =
                        have_info && (info.flags & 2) && info.total_ticks > 2 ? 1 : 0;
                    const std::int64_t max_tick =
                        have_info ? std::max<std::int64_t>(1, info.total_ticks - 1) : 1;
                    if (!lite_replay_dragging_)
                        lite_replay_cursor_ = std::max<std::int64_t>(min_tick, state.tick);
                    float cursor = float(lite_replay_cursor_);
                    track = slider_row(
                        "##lite-replay-position", "Tick", &cursor, float(min_tick),
                        float(max_tick), nullptr, 42, nullptr, true);
                    lite_replay_cursor_ =
                        std::max(min_tick, std::int64_t(std::nearbyint(cursor)));
                    lite_replay_dragging_ = track.active;
                }
            }
            // Kill lane and ruler use the exact same zoom/pan window as the real slider.
            const float span = timeline_view_end_ - timeline_view_start_;
            int hovered = -1;
            float nearest = 8 * s;
            if (!stage && kills_ready && span > 0 && (!shot || (have_info && (info.flags & 1))))
                for (unsigned i = 0; i < events.count; ++i) {
                    const auto& event = events.kills[i];
                    const auto kind = replay_event_kind(event, replay_player_filter_);
                    if (kind == ReplayEventKind::Hidden)
                        continue;
                    const double time =
                        shot ? double(event.tick - info.start_tick) / info.tick_rate : event.tick;
                    if (time < timeline_view_start_ || time > timeline_view_end_)
                        continue;
                    const float x = timeline_x0_ + (timeline_x1_ - timeline_x0_) *
                                                       float((time - timeline_view_start_) / span);
                    const auto color = kind == ReplayEventKind::Kill
                                           ? ImGui::GetColorU32(ImVec4(101 / 255.f, 181 / 255.f,
                                                                       255 / 255.f, 1))
                                           : ImGui::GetColorU32(ImVec4(255 / 255.f, 114 / 255.f,
                                                                       122 / 255.f, 1));
                    dl->AddLine(ImVec2(x, timeline_y_ - 18 * s), ImVec2(x, timeline_y_ - 7 * s),
                                color, 3 * s);
                    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                        io.MousePos.y >= timeline_y_ - 28 * s &&
                        io.MousePos.y <= timeline_y_ - 7 * s &&
                        std::abs(io.MousePos.x - x) <= nearest) {
                        nearest = std::abs(io.MousePos.x - x);
                        hovered = int(i);
                    }
                }
            if (hovered >= 0 && !state.playing && !state.attach_preview) {
                const auto& event = events.kills[hovered];
                char tip[512];
                std::snprintf(
                    tip, sizeof(tip),
                    "T %d  %s killed %s\nBlue: kills. Red: deaths. Click to seek; zoom to separate markers.",
                    event.tick, replay_player_name(events, event.killer),
                    replay_player_name(events, event.victim));
                k::ShowTooltip(tip);
                if (ImGui::IsMouseClicked(0)) {
                    GImGui->ActiveIdHasBeenEditedBefore = GImGui->ActiveIdHasBeenEditedThisFrame =
                        false;
                    ImGui::ClearActiveID();
                    lite_replay_dragging_ = false;
                    track.committed = false;
                    d.send(EditorAction::SeekReplayTick, event.tick);
                }
            }
            if (!stage && !shot && track.committed &&
                valid_lite_seek_tick(double(lite_replay_cursor_), info.total_ticks))
                d.send(EditorAction::SeekReplayTick, double(lite_replay_cursor_));
            for (unsigned i = 0; i <= 4; ++i) {
                const float fraction = i / 4.f;
                char label[32];
                const float v = timeline_view_start_ + span * fraction;
                std::snprintf(label, sizeof(label), shot ? "%.2f s" : "%.0f", v);
                const float tw = k::TextWidth(label, k::Role::Small);
                k::At(71 + (track_end - 71) * fraction - tw * .5f, 108);
                k::Text(label, t::text_dim, k::Role::Small, 16);
            }
            char readout[64];
            if (shot) {
                std::snprintf(readout, sizeof(readout), "%.3f s", lite_shot_time_);
                k::At(853, 86);
                k::Text(readout, t::text_muted, k::Role::Body, 16, 56, k::Align::Right);
            }
            std::snprintf(readout, sizeof(readout), "/ %lld",
                          static_cast<long long>(have_info ? info.total_ticks : 0));
            if (!lite_tick_editing_)
                std::snprintf(lite_tick_draft_, sizeof(lite_tick_draft_), "%d", state.tick);
            if (!stage) {
            k::At(934, 86);
            k::Text("Tick", t::text_muted, k::Role::Body, 16);
            {
                f::Inert off(state.playing || state.attach_preview);
                k::At(966, 79);
                k::InputField("##lite-tick", lite_tick_draft_, sizeof(lite_tick_draft_), 80);
                lite_tick_editing_ = ImGui::IsItemActive();
                if (ImGui::IsItemDeactivatedAfterEdit() ||
                    (lite_tick_editing_ && ImGui::IsKeyPressed(ImGuiKey_Enter))) {
                    char* end = nullptr;
                    auto tick = std::strtoll(lite_tick_draft_, &end, 10);
                    if (end != lite_tick_draft_ && !*end &&
                        valid_lite_seek_tick(double(tick), have_info ? info.total_ticks : -1))
                        d.send(EditorAction::SeekReplayTick, double(tick));
                }
                k::At(1054, 86);
                k::Text(readout, t::text_dim);
            }
            }
            // Stage has no replay to pause: the shot row starts at the left.
            const float row = stage ? -88.f : 0.f;
            if (!stage) {
                k::At(17, 141);
                if (k::Button(state.paused ? "Resume" : "Pause", 78))
                    d.send(EditorAction::PlayPause);
            }
            if (shot) {
                k::At(105 + row, 141);
                if (k::Button("Seek here", 83, k::Btn::Secondary,
                              state.playing || state.attach_preview || !state.camera_count))
                    d.send(EditorAction::SeekShot, lite_shot_time_);
            }
            k::At((shot ? 198 : 105) + row, 141);
            if (k::ChevronButton("##prev-camera", k::Dir::Left,
                                 !state.paused || state.playing || state.attach_preview ||
                                     !state.camera_count))
                d.send(EditorAction::PreviousView);
            k::At((shot ? 233 : 140) + row, 141);
            if (k::ChevronButton("##next-camera", k::Dir::Right,
                                 !state.paused || state.playing || state.attach_preview ||
                                     !state.camera_count))
                d.send(EditorAction::NextView);
            if (!stage) {
                auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
                bool paused = pause.value != 0;
                k::At(717, 147);
                if (k::Checkbox("Pause after capture", &paused) &&
                    d.send(EditorAction::SetPauseAfterCapture, paused ? 1 : 0)) {
                    pause.value = paused ? 1 : 0;
                    pause.pending_until = ImGui::GetTime() + 1;
                }
            }
            k::At(864, 148);
            k::Text("Speed", t::text_muted);
            const double speeds[]{.05, .1, .25, .5, 1, 2, 4};
            const char* labels[]{"0.05x", "0.1x", "0.25x", "0.5x", "1x", "2x", "4x"};
            int speed = 4;
            for (int i = 0; i < 7; ++i)
                if (std::abs(state.playback_speed - speeds[i]) < .0001)
                    speed = i;
            k::At(909, 141);
            if (k::Dropdown("##rail-speed", &speed, labels, 7, 80))
                d.send(EditorAction::SetPlaybackSpeed, speeds[speed]);
            k::At(1007, 148);
            k::Text("FOV", t::text_muted);
            auto& fov = d.number("##lite-fov", state.horizontal_fov);
            f::Inert off(!state.paused || state.playing || state.attach_preview ||
                         !state.manual_active || state.horizontal_fov <= 0);
            k::At(1039, 141);
            auto e = f::DragField("##lite-fov", &fov.value, .1, 90, 64);
            fov.active = e.active;
            if (e.released && !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled)) {
                const auto factor = lite_fov_factor(state.horizontal_fov, fov.value);
                if (std::isfinite(factor))
                    editor_request_framing_factor(factor);
            }
        }
        k::EndRegion();
    }
    // Kara's bar can be moved by its unused background; double-click docks it.
    // A press on bare background makes the window's own move id active (ImGui
    // does so even for NoMove windows): that press owns the drag until the
    // release, even when the pointer outruns the bar.
    const bool background = GImGui->ActiveId == ImGui::GetCurrentWindow()->MoveId;
    if (background && ImGui::IsMouseDragging(0)) {
        rail_bar_offset_.x += io.MouseDelta.x;
        rail_bar_offset_.y += io.MouseDelta.y;
    }
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
        (background || !ImGui::IsAnyItemActive()) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::IsMouseDoubleClicked(0))
            rail_bar_offset_ = ImVec2();
    }
    ImGui::End();
    ImGui::PopStyleVar();
}
}
