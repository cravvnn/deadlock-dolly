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
namespace dolly {
namespace {
double rail_nice_sec_step(double secs_per_px) {
    static constexpr double kSteps[]{0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0,
                                     120.0, 300.0};
    const double target = std::max(1e-6, secs_per_px) * 84.0;
    for (double step : kSteps)
        if (step >= target)
            return step;
    return 300.0;
}

double rail_nice_tick_step(double ticks_per_px) {
    const double target = std::max(1e-6, ticks_per_px) * 126.0;
    double base = 1.0;
    while (base < 1e8) {
        for (double mult : {1.0, 2.0, 5.0}) {
            const double step = base * mult;
            if (step >= target)
                return step;
        }
        base *= 10.0;
    }
    return 100000.0;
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
}  // namespace

// 188 px docked; the curve view is 341 px (one After Effects-style graph for
// Camera, Move and Face); the Anim dock is 230 px by default and resizable
// (180 .. 560).
float OverlayPanel::docked_transport_height(const EditorSnapshot& state) const {
    return docked_transport_height(state, panel_scale);
}
float OverlayPanel::docked_transport_height(const EditorSnapshot& state, float s) const {
    if (anim_whisper_ && !(curve_view_ && curve_fullscreen_))
        return 48 * s;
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
    const float height = docked_transport_height(state, scale);
    const float width = 1120 * scale;
    const float x0 = (display.x - width) * .5f + rail_bar_offset_.x;
    const float top = display.y - height - 8 * scale + rail_bar_offset_.y;
    return ImVec4(x0 - 8 * scale, top - 8 * scale, x0 + width + 8 * scale,
                  top + height + 8 * scale);
}
float OverlayPanel::rail_bottom_dock_top(const EditorSnapshot& state, ImVec2 display,
                                         float scale) const {
    if (curve_view_ && curve_fullscreen_)
        return display.y;
    if (anim_whisper_)
        return display.y - (40.0f + 10.0f) * scale;
    const float docked_top = display.y - docked_transport_height(state, scale) - 8 * scale;
    const float top_room = std::max(0.f, docked_top - studio_strip_reserve_);
    const float clamped_offset = std::clamp(rail_bar_offset_.y, -top_room, 8 * scale);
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
    const float full_margin = 12 * s;
    const float width = curves_full ? std::max(640 * s, io.DisplaySize.x - 2 * full_margin) : 1120 * s;
    const float height = curves_full ? std::max(341 * s, io.DisplaySize.y - 2 * full_margin)
                                     : docked_transport_height(state);
    if (curves_full) {
        ImGui::SetNextWindowPos(ImVec2(full_margin, full_margin));
    } else {
        const float left = (io.DisplaySize.x - width) * .5f;
        rail_bar_offset_.x = std::clamp(rail_bar_offset_.x, -left, left);
        // The Studio tool strip rides on the dock's top edge: a dragged dock
        // stops where the strip would leave the screen.
        const float top_room =
            std::max(0.f, io.DisplaySize.y - height - 8 * s - studio_strip_reserve_);
        rail_bar_offset_.y = std::clamp(rail_bar_offset_.y, -top_room, 8 * s);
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
        k::BeginRegion(o, 1120);
        {
            f::Greyed dim(!state.ready || state.busy);
            draw_dock_modes();
            k::At(312, 17);
            const bool can_stop_play = state.playing && !locked;
            const bool can_start_play =
                state.camera_count >= 2 && have_list && !state.playing && state.paused &&
                !state.attach_preview && !locked && !cinematic_preparing_;
            if (k::Button(can_stop_play ? "Stop cinematic###rail-play-cinematic"
                                        : "Play cinematic###rail-play-cinematic",
                          108, k::Btn::Primary, !(can_stop_play || can_start_play))) {
                if (can_stop_play) {
                    cinematic_preparing_ = false;
                    d.send(EditorAction::Stop);
                } else {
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
                if (state.ready && !state.busy && !state.playing && !state.attach_preview)
                    d.send(EditorAction::FocusReplayPlayer, replay_player_filter_);
            };
            const char* nav_hint = "Wheel: zoom  |  Right-drag: pan";
            const float nav_hint_w = std::ceil(k::TextWidth(nav_hint, k::Role::Body));
            const bool can_return_fast =
                !stage && have_info && (info.flags & kLiteFlagClassicF9) &&
                (info.flags & kLiteFlagCanReturnFast);
            if (!can_return_fast)
                fast_return_prompt_dismissed_ = false;
            bool any_drawer_open = false;
            for (const auto& m : d.open)
                any_drawer_open = any_drawer_open || m.forward || m.value() > 0.01f;
            const bool fast_return_enabled =
                can_return_fast && state.ready && !state.busy && !state.playing && !locked;
            const bool show_fast_return_prompt =
                fast_return_enabled && !fast_return_prompt_dismissed_ && !any_drawer_open;
            const bool show_fast_return_header =
                can_return_fast && !show_fast_return_prompt;
            const float header_right_reserve = show_fast_return_header ? 196.f : nav_hint_w;
            if (!stage) {
                constexpr float kPlayerX = 434.f;
                constexpr float kNameX = kPlayerX + 35.f;
                k::At(kPlayerX, 17);
                if (k::ChevronButton("##previous-player", k::Dir::Left,
                                     players.empty() || state.playing || state.attach_preview)) {
                    player = (player + int(players.size()) - 1) % int(players.size());
                    replay_player_filter_ = players[player];
                    focus();
                }
                const char* name =
                    player >= 0 ? replay_player_name(events, replay_player_filter_) : "Players";
                const float max_name_w =
                    std::max(96.f, 1103.f - header_right_reserve - 20.f - (kNameX + 5.f + 30.f));
                const float name_width =
                    std::min({260.f, max_name_w, std::ceil(k::TextWidth(name) + 26.f)});
                char focus_btn[160];
                std::snprintf(focus_btn, sizeof(focus_btn), "%s###replay-player-focus", name);
                k::At(kNameX, 17);
                if (k::Button(focus_btn, name_width, k::Btn::Field, players.empty(), k::Align::Left))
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
                k::At(kNameX + name_width + 5.f, 17);
                if (k::ChevronButton("##next-player", k::Dir::Right,
                                     players.empty() || state.playing || state.attach_preview)) {
                    player = (player + 1) % int(players.size());
                    replay_player_filter_ = players[player];
                    focus();
                }
            }
            if (show_fast_return_header) {
                const ImU32 amber = IM_COL32(224, 166, 62, 255);
                const float btn_w = 114.f;
                const char* tag_lbl = "Native F9";
                const float tag_w = std::ceil(k::TextWidth(tag_lbl, k::Role::Small));
                const float btn_x = 1103.f - btn_w;
                const float tag_x = btn_x - 10.f - tag_w;
                const float dot_x = tag_x - 8.f;
                dl->AddCircleFilled(ImVec2(o.x + dot_x * s, o.y + 32.f * s), 3.5f * s, amber, 12);
                k::At(tag_x, 24);
                k::Text(tag_lbl, ImVec4(232 / 255.f, 184 / 255.f, 92 / 255.f, 1.f), k::Role::Small, 16, tag_w);
                k::At(btn_x, 17);
                if (k::Button("Fast Stream##return-fast-header", btn_w, k::Btn::Primary,
                              !fast_return_enabled)) {
                    d.send(EditorAction::ReturnToFastStream);
                }
                k::ItemTooltip("Return to Fast Stream at this tick so playing shots no longer "
                               "reloads the full replay from tick 0.");
            } else {
                k::At(1103.f - nav_hint_w, 24);
                k::Text(nav_hint, t::text_dim, k::Role::Body, 16, nav_hint_w, k::Align::Right);
            }
            const bool shot = lite_campath_timeline_;
            constexpr float kTrackX = 71.f;
            constexpr float kRulerY = 54.f, kRulerH = 20.f;
            constexpr float kLaneY = 76.f, kLaneH = 30.f;
            constexpr float kBarY = 111.f, kBarH = 13.f;
            constexpr float kThumbMin = 20.f, kThumbGrip = 7.f;
            const float track_end = shot ? (stage ? 972.f : 835.f) : 903.f;
            const float track_w = track_end - kTrackX;
            const bool have_rate = have_info && info.tick_rate > 1.0 && std::isfinite(info.tick_rate);
            const bool track_ready =
                !state.playing && !state.attach_preview &&
                (shot ? state.camera_count > 0
                      : (have_info && (info.flags & 2) && info.total_ticks > 0));
            const std::int64_t min_tick =
                have_info && (info.flags & 2) && info.total_ticks > 2 ? 1 : 0;
            const std::int64_t max_tick =
                have_info ? std::max<std::int64_t>(1, info.total_ticks - 1) : 1;
            const float range_min = shot ? 0.f : float(min_tick);
            const float range_max =
                shot ? float(std::max(state.duration, .001)) : float(max_tick);
            const float full_range = std::max(1e-4f, range_max - range_min);
            const float min_view_span = std::min(full_range, shot ? 0.1f : 1.f);
            auto screen = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };

            // Left gutter labels matching the Anim dock's ruler + lane gutter.
            k::At(17, 57);
            k::Text(shot ? "Sec" : "Time", t::text_dim, k::Role::Small, 14);
            k::At(17, 83);
            k::Text(shot ? "Shot" : "Replay", t::text_muted, k::Role::BodyMedium, 16);

            const auto guides = shot ? visualization_snapshot() : std::shared_ptr<const VisualizationPath>{};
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
            auto set_view = [&](float start, float end) {
                const float width = std::clamp(end - start, min_view_span, full_range);
                start = std::clamp(start, range_min, range_max - width);
                timeline_view_start_ = start;
                timeline_view_end_ = std::min(range_max, start + width);
            };
            if (timeline_view_id_ != active_view_id ||
                timeline_view_end_ <= timeline_view_start_ ||
                timeline_view_start_ < range_min || timeline_view_end_ > range_max) {
                timeline_view_id_ = active_view_id;
                if (shot && guides && guides->graph_keys().size() >= 2) {
                    const float first_k = std::max(range_min, float(guides->graph_keys().front().time));
                    const float last_k = std::min(range_max, float(guides->graph_keys().back().time));
                    if (last_k > first_k)
                        set_view(first_k, last_k);
                    else
                        set_view(range_min, range_max);
                    timeline_fit_count_ = guides->graph_keys().size();
                    timeline_fit_first_ = guides->graph_keys().front().time;
                    timeline_fit_last_ = guides->graph_keys().back().time;
                } else {
                    set_view(range_min, range_max);
                }
            }
            if (timeline_view_request_[1] > timeline_view_request_[0]) {
                set_view(timeline_view_request_[0], timeline_view_request_[1]);
                timeline_view_request_[0] = timeline_view_request_[1] = 0;
            }
            // Keep playhead synced before ruler/zoom-bar inputs run so both
            // ruler scrub and slider_row render from the exact same frame state.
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

            // B-12: the loop frame. Bracket handles claim the ruler band
            // before ##rail-ruler so they win the hover.
            const bool loop_anchored = !shot || (have_info && (info.flags & 1) && have_rate);
            ReplayLoopFrame loop{};
            loop.origin = o;
            loop.s = s;
            loop.track_x0 = kTrackX;
            loop.track_x1 = track_end;
            loop.view_start = timeline_view_start_;
            loop.view_end = timeline_view_end_;
            loop.range_min = range_min;
            loop.full_range = full_range;
            loop.shot = shot;
            loop.start_tick = have_info ? double(info.start_tick) : 0.0;
            loop.tick_rate = have_rate ? info.tick_rate : 64.0;
            loop.have_rate = have_rate;
            loop.min_tick = min_tick;
            loop.max_tick = max_tick;
            loop.cursor_tick = replay_loop_cursor_tick(state);
            loop.events = kills_ready ? &events : nullptr;
            loop.player_filter = replay_player_filter_;
            loop.editable = loop_ws_ && state.ready && !state.busy && !state.playing && !locked &&
                            !loop_ws_->read_only();
            if (loop_ws_ && loop_anchored)
                draw_replay_loop_handles(state, loop);

            // Interactive NLE ruler (y = 54..74): scrub, wheel zoom, right/middle pan,
            // double-click to fit the full replay or shot.
            ImGui::SetCursorScreenPos(screen(kTrackX, kRulerY));
            ImGui::InvisibleButton("##rail-ruler", ImVec2(track_w * s, kRulerH * s),
                                   ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonRight |
                                       ImGuiButtonFlags_MouseButtonMiddle);
            const bool ruler_hovered = ImGui::IsItemHovered();
            if (ruler_hovered)
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            if (ruler_hovered && track_ready && !timeline_bar_drag_)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            const bool ruler_right_cancelled =
                timeline_ruler_scrubbing_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
            if (ruler_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                timeline_ruler_scrubbing_ = false;
                set_view(range_min, range_max);
            } else if (ruler_hovered && track_ready && !timeline_bar_drag_ &&
                       ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                timeline_ruler_scrub_origin_ = shot ? lite_shot_time_ : float(lite_replay_cursor_);
                timeline_ruler_scrubbing_ = true;
            }
            if (timeline_ruler_scrubbing_) {
                if (!track_ready || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                    ruler_right_cancelled) {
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
                        (io.MousePos.x - (o.x + kTrackX * s)) / std::max(1.f, track_w * s), 0.f,
                        1.f);
                    const float v = std::clamp(timeline_view_start_ + frac * cur_span, range_min,
                                               range_max);
                    if (shot)
                        lite_shot_time_ = std::clamp(v, 0.f, float(state.duration));
                    else
                        lite_replay_cursor_ = std::max(min_tick, std::int64_t(std::nearbyint(v)));
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
                        !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                        timeline_ruler_scrubbing_ = false;
                        if (!stage && !shot &&
                            valid_lite_seek_tick(double(lite_replay_cursor_), info.total_ticks))
                            d.send(EditorAction::SeekReplayTick, double(lite_replay_cursor_));
                    }
                }
            }
            if (ruler_hovered && io.MouseWheel != 0.f && !timeline_bar_drag_) {
                const float cur_span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
                if (io.KeyShift) {
                    const float shift = -io.MouseWheel * cur_span * 0.1f;
                    set_view(timeline_view_start_ + shift, timeline_view_end_ + shift);
                } else {
                    const float frac = std::clamp(
                        (io.MousePos.x - (o.x + kTrackX * s)) / std::max(1.f, track_w * s), 0.f,
                        1.f);
                    const float pivot = timeline_view_start_ + frac * cur_span;
                    const float next_span =
                        std::clamp(cur_span * std::pow(.85f, io.MouseWheel), min_view_span, full_range);
                    set_view(pivot - frac * next_span, pivot - frac * next_span + next_span);
                }
            }
            if (ruler_hovered && !ruler_right_cancelled &&
                (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                 ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) &&
                (timeline_view_end_ - timeline_view_start_) < full_range) {
                timeline_panning_ = true;
                timeline_pan_anchor_ = io.MousePos.x;
                timeline_pan_start_ = timeline_view_start_;
                timeline_pan_end_ = timeline_view_end_;
            }

            // Bottom NLE zoom / scroll / mini-map bar (y = 111..124, matching Anim).
            auto thumb_of = [&](float& tx0, float& tx1) {
                tx0 = kTrackX + ((timeline_view_start_ - range_min) / full_range) * track_w;
                tx1 = kTrackX + ((timeline_view_end_ - range_min) / full_range) * track_w;
                if (tx1 - tx0 < kThumbMin) {
                    const float mid = std::clamp((tx0 + tx1) * .5f, kTrackX + kThumbMin * .5f,
                                                 track_end - kThumbMin * .5f);
                    tx0 = mid - kThumbMin * .5f;
                    tx1 = mid + kThumbMin * .5f;
                }
            };
            ImGui::SetCursorScreenPos(screen(kTrackX, kBarY));
            ImGui::InvisibleButton("##rail-zoom-bar", ImVec2(track_w * s, kBarH * s),
                                   ImGuiButtonFlags_MouseButtonLeft);
            const bool bar_hovered = ImGui::IsItemHovered();
            if (bar_hovered)
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            float bar_tx0 = 0.f, bar_tx1 = 0.f;
            thumb_of(bar_tx0, bar_tx1);
            const float mx_design = (io.MousePos.x - o.x) / s;
            int bar_part = 0;
            if (bar_hovered) {
                if (mx_design >= bar_tx0 && mx_design <= bar_tx0 + kThumbGrip)
                    bar_part = 2;
                else if (mx_design >= bar_tx1 - kThumbGrip && mx_design <= bar_tx1)
                    bar_part = 3;
                else if (mx_design > bar_tx0 + kThumbGrip && mx_design < bar_tx1 - kThumbGrip)
                    bar_part = 1;
            }
            if (bar_hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                timeline_bar_drag_ = 0;
                set_view(range_min, range_max);
            } else if (bar_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                timeline_bar_cancel_start_ = timeline_view_start_;
                timeline_bar_cancel_end_ = timeline_view_end_;
                if (bar_part == 0) {
                    const float cur_span = timeline_view_end_ - timeline_view_start_;
                    const float target =
                        range_min +
                        std::clamp((mx_design - kTrackX) / std::max(1.f, track_w), 0.f, 1.f) *
                            full_range;
                    set_view(target - cur_span * .5f, target + cur_span * .5f);
                    timeline_bar_drag_ = 1;
                } else {
                    timeline_bar_drag_ = bar_part;
                }
                timeline_bar_press_x_ = mx_design;
                timeline_bar_start_ = timeline_view_start_;
                timeline_bar_end_ = timeline_view_end_;
            }
            if (timeline_bar_drag_ != 0) {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                    ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    set_view(timeline_bar_cancel_start_, timeline_bar_cancel_end_);
                    timeline_bar_drag_ = 0;
                } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    const float delta =
                        (mx_design - timeline_bar_press_x_) / std::max(1.f, track_w) * full_range;
                    if (timeline_bar_drag_ == 1) {
                        const float width = timeline_bar_end_ - timeline_bar_start_;
                        set_view(timeline_bar_start_ + delta, timeline_bar_start_ + delta + width);
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                    } else if (timeline_bar_drag_ == 2) {
                        const float ns = std::clamp(timeline_bar_start_ + delta, range_min,
                                                    timeline_bar_end_ - min_view_span);
                        set_view(ns, timeline_bar_end_);
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    } else if (timeline_bar_drag_ == 3) {
                        const float ne = std::clamp(timeline_bar_end_ + delta,
                                                    timeline_bar_start_ + min_view_span, range_max);
                        set_view(timeline_bar_start_, ne);
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    }
                } else {
                    timeline_bar_drag_ = 0;
                }
            } else if (bar_hovered) {
                if (bar_part == 2 || bar_part == 3)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                else if (bar_part == 1)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            if (bar_hovered && io.MouseWheel != 0.f && timeline_bar_drag_ == 0) {
                const float cur_span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
                if (io.KeyShift) {
                    const float shift = -io.MouseWheel * cur_span * 0.1f;
                    set_view(timeline_view_start_ + shift, timeline_view_end_ + shift);
                } else {
                    const float frac =
                        std::clamp((mx_design - kTrackX) / std::max(1.f, track_w), 0.f, 1.f);
                    const float pivot = timeline_view_start_ + frac * cur_span;
                    const float next_span =
                        std::clamp(cur_span * std::pow(.85f, io.MouseWheel), min_view_span, full_range);
                    set_view(pivot - frac * next_span, pivot - frac * next_span + next_span);
                }
            }

            // Framed NLE event / shot track (slider_row keeps all existing
            // wheel-zoom, right/middle-drag pan start, Alt+drag camera retime,
            // and diagnostics — painted after ruler/zoom-bar inputs so there is
            // zero 1-frame lag).
            rail_track_rect_ =
                ImVec4(o.x + kTrackX * s, o.y + kLaneY * s, o.x + track_end * s,
                       o.y + (kLaneY + kLaneH) * s);
            SliderRow track{};
            float cursor_val = 0.f;
            {
                f::Inert inert(!track_ready);
                if (shot) {
                    track = slider_row("##lite-shot-position", "Shot", &lite_shot_time_, 0,
                                       float(std::max(state.duration, .001)), nullptr, 42,
                                       guides.get(), true);
                    lite_shot_time_ = std::clamp(lite_shot_time_, 0.f, float(state.duration));
                    cursor_val = lite_shot_time_;
                } else {
                    float cursor = float(lite_replay_cursor_);
                    track = slider_row(
                        "##lite-replay-position", "Tick", &cursor, float(min_tick),
                        float(max_tick), nullptr, 42, nullptr, true);
                    lite_replay_cursor_ =
                        std::max(min_tick, std::int64_t(std::nearbyint(cursor)));
                    lite_replay_dragging_ = track.active;
                    cursor_val = float(lite_replay_cursor_);
                }
            }
            // Shared pan update for both ruler and track lane (never mutates cursor_val).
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

            // ----- Paint NLE Ruler (y = 54..74) ----------------------------------
            const float span = std::max(1e-4f, timeline_view_end_ - timeline_view_start_);
            auto x_of = [&](double v) {
                return kTrackX + float((v - double(timeline_view_start_)) / double(span)) * track_w;
            };
            dl->AddRectFilled(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH),
                              t::U32(t::bg_field), 4 * s);
            dl->PushClipRect(screen(kTrackX, kRulerY), screen(track_end, kRulerY + kRulerH), true);
            const double step = shot ? rail_nice_sec_step(double(span) / track_w)
                                     : rail_nice_tick_step(double(span) / track_w);
            const double first_tick = std::floor(double(timeline_view_start_) / step) * step;
            float last_label_right = kTrackX - 8.f;
            for (double v = first_tick; v <= double(timeline_view_end_) + step * 1e-4; v += step) {
                const float x = x_of(v);
                if (x >= kTrackX - 2.f && x <= track_end + 2.f) {
                    dl->AddLine(screen(x, kRulerY + kRulerH - 6.f), screen(x, kRulerY + kRulerH),
                                t::U32(t::text_dim), s);
                    char label[48];
                    if (shot) {
                        std::snprintf(label, sizeof(label), step < 1.0 ? "%.2f" : "%.0f s",
                                      std::max(0.0, v));
                    } else if (have_rate && v >= 0.0) {
                        char mmss[20];
                        format_replay_mmss(v / info.tick_rate, mmss, sizeof(mmss));
                        std::snprintf(label, sizeof(label), "%s \xC2\xB7 %.0f", mmss, v);
                        if (x + 3.f + k::TextWidth(label, k::Role::Small) >
                            x_of(v + step) - 6.f)
                            std::snprintf(label, sizeof(label), "%s", mmss);
                    } else {
                        std::snprintf(label, sizeof(label), "%.0f", std::max(0.0, v));
                    }
                    const float lx = x + 3.f;
                    const float lw = k::TextWidth(label, k::Role::Small);
                    if (lx >= last_label_right + 6.f && lx + lw <= track_end + 2.f) {
                        k::PaintText(dl, k::Role::Small, label, screen(lx, kRulerY + 2.f), 14,
                                     t::U32(t::text_muted));
                        last_label_right = lx + lw;
                    }
                }
                for (int minor = 1; minor < 5; ++minor) {
                    const float mx = x_of(v + step * minor / 5.0);
                    if (mx >= kTrackX && mx <= track_end)
                        dl->AddLine(screen(mx, kRulerY + kRulerH - 3.f),
                                    screen(mx, kRulerY + kRulerH), t::U32(t::border_default), s);
                }
            }
            dl->PopClipRect();

            // ----- B-12 loop span, brackets and bookmark flags (under the kills) --
            loop.view_start = timeline_view_start_;
            loop.view_end = timeline_view_end_;
            bool flag_hovered = false, flag_seeked = false;
            if (loop_ws_ && loop_anchored)
                flag_hovered = draw_replay_loop_lane(state, loop, flag_seeked);
            if (flag_seeked)
                track.committed = false;

            // ----- Kill / death markers inside the framed track lane -------------
            int hovered = -1;
            float nearest = 8 * s;
            const float lane_top = o.y + kLaneY * s;
            const float lane_bot = o.y + (kLaneY + kLaneH) * s;
            const float marker_top = shot ? (o.y + (kLaneY + 3.f) * s) : (o.y + (kLaneY + 4.f) * s);
            const float marker_bot =
                shot ? (o.y + (kLaneY + kLaneH - 3.f) * s) : (o.y + (kLaneY + kLaneH - 4.f) * s);
            if (!stage && kills_ready && span > 0 && (!shot || (have_info && (info.flags & 1)))) {
                dl->PushClipRect(screen(kTrackX, kLaneY), screen(track_end, kLaneY + kLaneH), true);
                for (unsigned i = 0; i < events.count; ++i) {
                    const auto& event = events.kills[i];
                    const auto kind = replay_event_kind(event, replay_player_filter_);
                    if (kind == ReplayEventKind::Hidden)
                        continue;
                    const double time =
                        shot ? double(event.tick - info.start_tick) / info.tick_rate : event.tick;
                    if (time < timeline_view_start_ || time > timeline_view_end_)
                        continue;
                    const float x = o.x + x_of(time) * s;
                    const bool is_kill = kind == ReplayEventKind::Kill;
                    const ImVec4 base = is_kill ? ImVec4(101 / 255.f, 181 / 255.f, 1.f, 1.f)
                                                : ImVec4(1.f, 114 / 255.f, 122 / 255.f, 1.f);
                    const ImU32 color = ImGui::GetColorU32(base);
                    dl->AddLine(ImVec2(x, marker_top), ImVec2(x, marker_bot), color, 2.f * s);
                    // A bookmark flag under the pointer wins over the kill line.
                    if (!flag_hovered &&
                        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                        io.MousePos.y >= lane_top && io.MousePos.y <= lane_bot &&
                        std::abs(io.MousePos.x - x) <= nearest) {
                        nearest = std::abs(io.MousePos.x - x);
                        hovered = int(i);
                    }
                }
                if (hovered >= 0) {
                    const auto& event = events.kills[hovered];
                    const double time =
                        shot ? double(event.tick - info.start_tick) / info.tick_rate : event.tick;
                    const float x = o.x + x_of(time) * s;
                    dl->AddLine(ImVec2(x, marker_top - 1.f * s), ImVec2(x, marker_bot + 1.f * s),
                                t::U32(t::text_primary), 3.f * s);
                }
                dl->PopClipRect();
            }
            if (hovered >= 0) {
                const bool can_seek = !state.playing && !state.attach_preview;
                const auto& event = events.kills[hovered];
                const char* hint = can_seek
                                       ? "Click to jump here, scroll to zoom."
                                       : (state.attach_preview
                                              ? "Detach to jump here, scroll to zoom."
                                              : "Scroll to zoom.");
                char tip[512];
                if (have_rate) {
                    char mmss[20];
                    format_replay_mmss(double(event.tick) / info.tick_rate, mmss, sizeof(mmss));
                    std::snprintf(
                        tip, sizeof(tip),
                        "%s (tick %d) - %s killed %s\nBlue = kill, Red = death. %s",
                        mmss, event.tick, replay_player_name(events, event.killer),
                        replay_player_name(events, event.victim), hint);
                } else {
                    std::snprintf(
                        tip, sizeof(tip),
                        "Tick %d - %s killed %s\nBlue = kill, Red = death. %s",
                        event.tick, replay_player_name(events, event.killer),
                        replay_player_name(events, event.victim), hint);
                }
                if (!k::LastTooltip(nullptr))
                    k::ShowTooltip(tip);
                if (can_seek && ImGui::IsMouseClicked(0)) {
                    GImGui->ActiveIdHasBeenEditedBefore = GImGui->ActiveIdHasBeenEditedThisFrame =
                        false;
                    ImGui::ClearActiveID();
                    lite_replay_dragging_ = false;
                    timeline_ruler_scrubbing_ = false;
                    track.committed = false;
                    d.send(EditorAction::SeekReplayTick, event.tick);
                }
            }

            if (!stage && !shot && track.committed &&
                valid_lite_seek_tick(double(lite_replay_cursor_), info.total_ticks))
                d.send(EditorAction::SeekReplayTick, double(lite_replay_cursor_));

            // ----- Keyframeable Camera Shake envelope + markers on Shot timeline -
            if (shot) {
                cinema::Settings cine{};
                if (editor_cinema_config(cine) && cine.shake != cinema::Shake::Off &&
                    cine.shake_key_count > 0) {
                    dl->PushClipRect(screen(kTrackX, kLaneY), screen(track_end, kLaneY + kLaneH),
                                     true);
                    const float bot_y = kLaneY + kLaneH - 2.5f;
                    const float max_h = std::max(6.0f, kLaneH - 6.0f);
                    constexpr int kWaveSteps = 48;
                    ImVec2 prev_pt{};
                    bool has_prev = false;
                    const ImU32 wave_col = IM_COL32(245, 166, 76, 135);
                    for (int step = 0; step <= kWaveSteps; ++step) {
                        const double ts = double(timeline_view_start_) +
                                          double(span) * (double(step) / double(kWaveSteps));
                        double inten = 0.0, spd = 1.0;
                        cinema::sample_shake_params(cine, ts, inten, spd);
                        const float frac =
                            float(std::clamp(inten / cinema::kIntensityMax, 0.0, 1.0));
                        const ImVec2 pt = screen(x_of(ts), bot_y - frac * max_h);
                        if (has_prev)
                            dl->AddLine(prev_pt, pt, wave_col, 1.3f * s);
                        prev_pt = pt;
                        has_prev = true;
                    }
                    const ImU32 shake_fill = IM_COL32(245, 158, 66, 245);
                    for (std::uint32_t i = 0;
                         i < cine.shake_key_count && i < cinema::kMaxShakeKeys; ++i) {
                        const auto& sk = cine.shake_keys[i];
                        const float sx = x_of(sk.time);
                        if (sx < kTrackX - 6.f || sx > track_end + 6.f)
                            continue;
                        const float frac =
                            float(std::clamp(sk.intensity / cinema::kIntensityMax, 0.0, 1.0));
                        const ImVec2 c = screen(sx, bot_y - frac * max_h);
                        const float r = 4.0f * s;
                        const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                                            ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y)};
                        dl->AddConvexPolyFilled(pts, 4, shake_fill);
                        dl->AddPolyline(pts, 4, t::U32(t::bg_window), ImDrawFlags_Closed, s);
                        if (std::hypot(io.MousePos.x - c.x, io.MousePos.y - c.y) <= 7.0f * s) {
                            char tip[96];
                            std::snprintf(tip, sizeof(tip),
                                          "Camera shake key \xC2\xB7 %.2f s \xC2\xB7 %.0f%% (%.2fx)",
                                          sk.time, sk.intensity * 100.0, sk.speed);
                            k::ShowTooltip(tip);
                        }
                    }
                    dl->PopClipRect();
                }
            }

            // ----- Playhead needle + top drag cap (matching Anim) ----------------
            {
                const float px_design = x_of(double(cursor_val));
                if (px_design >= kTrackX - 1.f && px_design <= track_end + 1.f) {
                    const ImVec2 top = screen(px_design, kRulerY);
                    const ImVec2 bot = screen(px_design, kLaneY + kLaneH);
                    const float cx = std::round(top.x) + .5f;
                    const ImU32 accent = t::U32(t::accent_default);
                    dl->AddLine(ImVec2(cx, top.y), ImVec2(cx, bot.y), accent, 1.5f * s);
                    dl->AddTriangleFilled(ImVec2(cx - 5 * s, top.y), ImVec2(cx + 5 * s, top.y),
                                          ImVec2(cx, top.y + 7 * s), accent);
                }
            }

            // ----- Paint Bottom NLE Zoom / Scroll / Mini-Map Bar -----------------
            {
                float tx0 = 0.f, tx1 = 0.f;
                thumb_of(tx0, tx1);
                const float radius = kBarH * .5f * s;
                const ImVec2 trough_min = screen(kTrackX, kBarY);
                const ImVec2 trough_max = screen(track_end, kBarY + kBarH);
                dl->AddRectFilled(trough_min, trough_max, t::U32(t::bg_window), radius);
                dl->AddRect(trough_min, trough_max, t::U32(t::border_default), radius, 0, s);
                // Mini-map event pips (kills in Replay, camera keys in Campaths).
                if (!shot && !stage && kills_ready) {
                    for (unsigned i = 0; i < events.count; ++i) {
                        const auto& event = events.kills[i];
                        const auto kind = replay_event_kind(event, replay_player_filter_);
                        if (kind == ReplayEventKind::Hidden)
                            continue;
                        const float frac = std::clamp(
                            (float(event.tick) - range_min) / full_range, 0.f, 1.f);
                        const float ex = kTrackX + frac * track_w;
                        const ImU32 ec =
                            kind == ReplayEventKind::Kill
                                ? ImGui::GetColorU32(ImVec4(101 / 255.f, 181 / 255.f, 1.f, .55f))
                                : ImGui::GetColorU32(ImVec4(1.f, 114 / 255.f, 122 / 255.f, .55f));
                        dl->AddLine(screen(ex, kBarY + 3.f), screen(ex, kBarY + kBarH - 3.f), ec,
                                    s);
                    }
                } else if (shot && guides) {
                    for (const auto& cam : guides->cameras()) {
                        const float frac =
                            std::clamp((float(cam.time) - range_min) / full_range, 0.f, 1.f);
                        const float cx = kTrackX + frac * track_w;
                        dl->AddLine(screen(cx, kBarY + 3.f), screen(cx, kBarY + kBarH - 3.f),
                                    t::U32(ImVec4(t::camera_marker_selected.x,
                                                  t::camera_marker_selected.y,
                                                  t::camera_marker_selected.z, .65f)),
                                    s);
                    }
                }
                if (loop_ws_ && loop_anchored)
                    draw_replay_loop_minimap(loop);
                const float play_x =
                    kTrackX + std::clamp((cursor_val - range_min) / full_range, 0.f, 1.f) * track_w;
                dl->AddLine(screen(play_x, kBarY + 2.f), screen(play_x, kBarY + kBarH - 2.f),
                            t::U32(ImVec4(t::accent_default.x, t::accent_default.y,
                                          t::accent_default.z, .75f)),
                            s);
                const bool hot = timeline_bar_drag_ != 0 || (bar_hovered && bar_part != 0);
                const ImVec4 thumb =
                    timeline_bar_drag_ ? t::Mix(t::button_hover, t::accent_default, .45f)
                    : hot              ? t::Mix(t::button_hover, t::accent_default, .3f)
                                       : t::Mix(t::button_hover, t::text_muted, .22f);
                const ImVec2 thumb_min = screen(tx0, kBarY);
                const ImVec2 thumb_max = screen(tx1, kBarY + kBarH);
                dl->AddRectFilled(thumb_min, thumb_max, t::U32(thumb), radius);
                dl->AddRect(thumb_min, thumb_max,
                            t::U32(hot ? t::accent_hover
                                       : t::Mix(t::border_default, t::text_muted, .5f)),
                            radius, 0, s);
                const ImU32 grip = t::U32(hot ? t::text_primary : t::text_muted);
                for (const float edge : {tx0 + kThumbGrip * .5f, tx1 - kThumbGrip * .5f})
                    for (const float offset : {-1.25f, 1.25f})
                        dl->AddLine(screen(edge + offset, kBarY + 3.5f),
                                    screen(edge + offset, kBarY + kBarH - 3.5f), grip, s);
                if (bar_hovered && timeline_bar_drag_ == 0)
                    k::ShowTooltip(
                        "Drag to pan, drag an end to zoom, click to jump, double-click to fit all.");
            }

            // ----- Right-side live readouts (mm:ss + Tick / Shot time) -----------
            char readout[64];
            if (shot) {
                if (stage) {
                    std::snprintf(readout, sizeof(readout), "%.2f / %.2f s", lite_shot_time_,
                                  state.duration);
                    k::At(984, 83);
                    k::Text(readout, t::text_muted, k::Role::Body, 16, 119, k::Align::Right);
                } else {
                    std::snprintf(readout, sizeof(readout), "%.3f s", lite_shot_time_);
                    k::At(850, 83);
                    k::Text(readout, t::text_muted, k::Role::Body, 16, 58, k::Align::Right);
                }
            }
            if (!stage) {
                if (!shot && have_rate && have_info && info.total_ticks > 0) {
                    char cur_t[20], tot_t[20], clock_line[48];
                    format_replay_mmss(double(lite_replay_cursor_) / info.tick_rate, cur_t,
                                       sizeof(cur_t));
                    format_replay_mmss(double(info.total_ticks) / info.tick_rate, tot_t,
                                       sizeof(tot_t));
                    std::snprintf(clock_line, sizeof(clock_line), "%s / %s", cur_t, tot_t);
                    k::At(922, 57);
                    k::Text(clock_line, t::text_muted, k::Role::Small, 14, 181, k::Align::Right);
                }
                std::snprintf(readout, sizeof(readout), "/ %lld",
                              static_cast<long long>(have_info ? info.total_ticks : 0));
                if (!lite_tick_editing_)
                    std::snprintf(lite_tick_draft_, sizeof(lite_tick_draft_), "%d", state.tick);
                k::At(922, 83);
                k::Text("Tick", t::text_muted, k::Role::Body, 16);
                {
                    f::Inert off(state.playing || state.attach_preview);
                    k::At(954, 76);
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
                    k::At(1042, 83);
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
            // B-12: In / Out / Loop / Clear, bookmarks and the readout in the
            // free band before Pause after capture.
            if (loop_ws_) {
                draw_replay_loop_pills(state, loop);
                if (!shot)
                    draw_replay_loop_marker_popup(state);
            }
            if (!stage) {
                auto& pause = d.number("##pause-after-capture", state.pause_after_capture ? 1 : 0);
                bool paused = pause.value != 0;
                k::At(717, 147);
                if (k::Checkbox("Pause after capture", &paused) &&
                    d.send(EditorAction::SetPauseAfterCapture, paused ? 1 : 0)) {
                    pause.value = paused ? 1 : 0;
                    pause.pending_until = ImGui::GetTime() + 1;
                }
                loop_rects_[kLoopPauseAfterCapture] =
                    ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                           ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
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
            loop_rects_[kLoopSpeed] = ImVec4(screen(864, 141).x, screen(864, 141).y,
                                             ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
            k::At(1007, 148);
            k::Text("FOV", t::text_muted);
            auto& fov = d.number("##lite-fov", state.horizontal_fov);
            f::Inert off(!state.paused || state.playing || state.attach_preview ||
                         !state.manual_active || state.horizontal_fov <= 0);
            k::At(1039, 141);
            auto e = f::DragField("##lite-fov", &fov.value, .1, 90, 64);
            fov.active = e.active;
            loop_rects_[kLoopFov] = ImVec4(screen(1007, 141).x, screen(1007, 141).y,
                                           ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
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
    if (!stage && !curve_view_ && !anim_view_ && have_info &&
        (info.flags & kLiteFlagClassicF9) && (info.flags & kLiteFlagCanReturnFast) &&
        state.ready && !state.busy && !state.playing && !locked && !fast_return_prompt_dismissed_) {
        bool any_drawer_open = false;
        for (const auto& m : d.open)
            any_drawer_open = any_drawer_open || m.forward || m.value() > 0.01f;
        if (!any_drawer_open) {
            const float bw = 740.f * s;
            const float bh = 42.f * s;
            const float bx = o.x + (width - bw) * 0.5f;
            const float by = std::max(8.f * s, o.y - studio_strip_reserve_ - bh - 6.f * s);
            ImGui::SetNextWindowPos(ImVec2(bx, by));
            ImGui::SetNextWindowSize(ImVec2(bw, bh));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
            ImGui::Begin("##fast-return-prompt", nullptr, flags);
            ImGui::SetWindowFontScale(s / rail_font_dpi_);
            const auto bo = ImGui::GetWindowPos();
            auto* bdl = ImGui::GetWindowDrawList();
            bdl->AddRectFilled(bo, ImVec2(bo.x + bw, bo.y + bh), t::U32(t::bg_surface), 6 * s);
            bdl->AddRect(ImVec2(bo.x + .5f * s, bo.y + .5f * s),
                         ImVec2(bo.x + bw - .5f * s, bo.y + bh - .5f * s),
                         IM_COL32(216, 154, 60, 140), 6 * s, 0, s);
            k::BeginRegion(bo, 740.f);
            bdl->AddCircleFilled(ImVec2(bo.x + 18.f * s, bo.y + bh * 0.5f), 3.8f * s,
                                 IM_COL32(224, 166, 62, 255), 12);
            k::At(30, 13);
            k::Text("Left Native F9  \xC2\xB7  Switch back to Fast Stream so shots don't reload?",
                    t::text_primary, k::Role::Body, 16);
            k::At(494, 6);
            if (k::Button("Return to Fast Stream##return-fast-prompt", 168, k::Btn::Primary)) {
                fast_return_prompt_dismissed_ = true;
                d.send(EditorAction::ReturnToFastStream);
            }
            k::At(670, 6);
            if (k::Button("Stay##stay-classic-f9", 56, k::Btn::Secondary)) {
                fast_return_prompt_dismissed_ = true;
            }
            k::EndRegion();
            ImGui::End();
            ImGui::PopStyleVar();
        }
    }
}
}
