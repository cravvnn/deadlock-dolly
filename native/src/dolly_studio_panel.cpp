#include "dolly_lite.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_anim_timeline.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_fields.hpp"
#include "dolly_rail_icons.h"
#include "dolly_rail_kit.hpp"
#include "dolly_rail_theme.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_studio_kit.hpp"
#include "dolly_video.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace f = rail_fields;
namespace t = rail_theme;
namespace ss = scene_sandbox;
namespace sr = scene_sandbox_runtime;
}

void OverlayPanel::handle_studio_hotkeys(const EditorSnapshot& state) {
    auto& io = ImGui::GetIO();
    studio_keys_mask_ = 0;
    if (!state.enabled || !state.focused || rail_picker_mode_)
        return;
    const bool typing = io.WantTextInput || ImGui::IsAnyItemActive();
    const bool popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const bool panel_ready =
        state.owner == EditorOwner::Panel && !sandbox_interaction_active() && !popup_open;

    // Publish active Scene Studio shortcut bits so the editor hook yields them
    // to ImGui instead of also firing Replay shortcuts underneath. Keep a
    // modal's own toggle key yielded while it is open so pressing it closes it.
    if (panel_ready && !typing) {
        if (studio_settings_open_) {
            studio_keys_mask_ = 1u << unsigned(SceneKey::Settings);
        } else if (studio_collab_open_) {
            studio_keys_mask_ = 0;
        } else if (studio_palette_open_) {
            studio_keys_mask_ = 1u << unsigned(SceneKey::Search);
        } else {
            std::uint32_t mask = (1u << unsigned(SceneKey::Outliner)) |
                                 (1u << unsigned(SceneKey::Search)) |
                                 (1u << unsigned(SceneKey::Settings)) |
                                 (1u << unsigned(SceneKey::FxFilter));
            if (!state.stage)
                mask |= (1u << unsigned(SceneKey::StudioLayout));
            if (!curve_fullscreen_)
                mask |= (1u << unsigned(SceneKey::Whisper));
            if (rail_design_ && rail_design_->sandbox.selected != ~0u)
                mask |= (1u << unsigned(SceneKey::Drop));
            studio_keys_mask_ = mask;
        }
    }
    const auto loop_ws = state.stage ? nullptr : editor_demo_workspace_snapshot();
    const bool loop_keys_live =
        panel_ready && !typing && !state.stage && loop_ws && loop_ws->available() &&
        !anim_view_ && !curve_view_ && !studio_palette_open_ && !studio_settings_open_ &&
        !studio_collab_open_ && !state.playing &&
        !editor_recording_locks_cameras(editor_recording_status().state);
    if (loop_keys_live)
        for (unsigned i = 0; i < kReplayKeyCount; ++i)
            studio_keys_mask_ |= replay_key_mask_bit(ReplayKey(i));

    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) &&
        escape_handled_frame_ != ImGui::GetFrameCount()) {
        if (studio_settings_open_) {
            studio_settings_open_ = false;
            return;
        }
        if (studio_collab_open_) {
            if (studio_collab_view_ == 1)
                set_studio_collab_view(0);
            else
                studio_collab_open_ = false;
            return;
        }
        if (studio_palette_open_) {
            studio_palette_open_ = false;
            return;
        }
        if (!typing && !rail_drawers_open() && !curve_gesture_active() &&
            !sandbox_interaction_active() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && sandbox_has_selection()) {
            const auto scene_ptr = editor_scene_sandbox_snapshot();
            clear_sandbox_selection(scene_ptr.get(), ImGui::GetTime());
            escape_handled_frame_ = ImGui::GetFrameCount();
            return;
        }
    }

    const EditorBinding settings_binding = editor_scene_key(SceneKey::Settings);
    const bool settings_allowed =
        panel_ready && (!typing || (studio_settings_open_ && settings_binding.modifiers != 0));
    if (settings_allowed && scene_chord_pressed(SceneKey::Settings, false)) {
        studio_settings_open_ = !studio_settings_open_;
        studio_settings_focus_ = true;
        if (studio_settings_open_)
            studio_palette_open_ = studio_collab_open_ = false;
        return;
    }

    const EditorBinding search_binding = editor_scene_key(SceneKey::Search);
    const bool search_allowed =
        panel_ready && (!typing || (studio_palette_open_ && search_binding.modifiers != 0));
    if (search_allowed && scene_chord_pressed(SceneKey::Search, false)) {
        studio_palette_open_ = !studio_palette_open_;
        studio_palette_focus_ = true;
        studio_palette_cursor_ = 0;
        if (studio_palette_open_) {
            studio_settings_open_ = studio_collab_open_ = false;
            studio_palette_query_[0] = '\0';
        }
        return;
    }

    if (panel_ready && !typing && !studio_palette_open_ && !studio_settings_open_ &&
        !studio_collab_open_ && scene_chord_pressed(SceneKey::FxFilter, false)) {
        if (rail_stage_layout()) {
            if (rail_selected_ == int(kRailTabFx)) {
                rail_selected_ = -1;
            } else {
                open_rail_fx_drawer();
            }
        } else {
            if (!rail_design_)
                rail_design_ = std::make_shared<RailDesignState>();
            auto& sec = rail_design_->sections_for(0);
            sec.ensure_init();
            const int fx_idx = int(RailDesignState::KaraSection::FxFilter);
            const unsigned fx_tab = sec.dock[fx_idx].tab;
            if (rail_selected_ == int(fx_tab) && !sec.collapsed[fx_idx]) {
                rail_selected_ = -1;
            } else {
                sec.collapsed[fx_idx] = false;
                sec.dirty_measure = true;
                open_rail_tab(fx_tab, true);
            }
        }
        return;
    }

    if (loop_keys_live && rail_design_) {
        auto& d = *rail_design_;
        const double tick = double(replay_loop_cursor_tick(state));
        if (replay_chord_pressed(ReplayKey::LoopIn)) {
            d.send(EditorAction::SetLoopIn, tick);
            return;
        }
        if (replay_chord_pressed(ReplayKey::LoopOut)) {
            d.send(EditorAction::SetLoopOut, tick);
            return;
        }
        if (replay_chord_pressed(ReplayKey::LoopToggle)) {
            d.send(EditorAction::ToggleLoopRegion, 2.0);
            return;
        }
        if (replay_chord_pressed(ReplayKey::LoopClear)) {
            d.send(EditorAction::ClearLoopRegion, 0.0);
            return;
        }
        if (replay_chord_pressed(ReplayKey::AddMarker)) {
            CameraPose pose{};
            d.send(EditorAction::SetDemoMarker, tick, &pose);
            return;
        }
    }

    if (!panel_ready || typing || studio_palette_open_ || studio_settings_open_ ||
        studio_collab_open_)
        return;

    if (scene_chord_pressed(SceneKey::Outliner, false)) {
        if (rail_mode_ == 1 && rail_selected_ == int(kRailTabScene))
            rail_selected_ = -1;
        else
            open_rail_tab(kRailTabScene, true);
    }
    if (!curve_fullscreen_ && scene_chord_pressed(SceneKey::Whisper, false))
        anim_whisper_ = !anim_whisper_;
}

void OverlayPanel::draw_studio_whisper(const EditorSnapshot& state) {
    const SmallWindows small_windows;
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;
    const float bar_w = std::round(std::min(880.0f * s, dw - 24.0f * s));
    const float bar_h = std::round(40.0f * s);
    const float bar_x = std::round((dw - bar_w) * .5f);
    const float bar_y = std::round(dh - bar_h - 10.0f * s);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(bar_x, bar_y));
    ImGui::SetNextWindowSize(ImVec2(bar_w, bar_h));
    ImGui::Begin("##lite-timeline", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos();
    const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
    glass(dl, rail_background_, a, b, s, 10.0f);
    const float cy = (a.y + b.y) * .5f;
    float x = a.x + 10.0f * s;

    const auto timeline = editor_scene_anim_snapshot();
    const sr::AnimClock clock = sr::anim_clock();
    const auto collab_snap = collab_tl_.mirroring ? editor_collab_snapshot() : nullptr;
    const CollabPeer* mirror_peer =
        collab_snap && collab_snap->mirroring_timeline()
            ? collab_snap->find(collab_snap->follow_peer_id)
            : nullptr;
    const bool mirroring = mirror_peer != nullptr;
    const float duration =
        mirroring && mirror_peer->duration_s > 0.0f
            ? mirror_peer->duration_s
            : (timeline ? timeline->duration : anim::kDurationDefault);
    const bool playing_shown = mirroring ? mirror_peer->playing() : clock.playing;
    const double now = clock.active ? clock.time : (timeline ? double(timeline->playhead) : 0.0);

    {
        const ImVec2 p0(x, cy - 13.0f * s), p1(x + 34.0f * s, cy + 13.0f * s);
        const Press play = press("##whisper-play", p0, ImVec2(p1.x - p0.x, p1.y - p0.y));
        dl->AddRectFilled(p0, p1,
                          t::U32(mirroring      ? t::button_default
                                 : play.held    ? t::accent_pressed
                                 : play.hovered ? t::accent_hover
                                                : t::accent_default),
                          4.0f * s);
        icon(dl, playing_shown ? Ico::Pause : Ico::Play, ImVec2((p0.x + p1.x) * .5f, cy), s,
             t::U32(mirroring ? t::text_muted : t::text_on_accent));
        if (play.clicked && !mirroring)
            sr::set_anim_playing(!clock.playing);
        if (play.hovered)
            k::ShowTooltip(mirroring ? "Viewing followed peer's timeline — click Stop to control playback."
                                     : (clock.playing ? "Pause the Anim timeline." : "Play the Anim timeline."));
        x = p1.x + 12.0f * s;
    }

    // Time: the running value right-aligned in a fixed slot, so nothing
    // jitters while it counts.
    {
        char current[24], total[24];
        std::snprintf(current, sizeof(current), "%.2f", now);
        std::snprintf(total, sizeof(total), "/ %.2f s", double(duration));
        const float slot = std::ceil(k::TextWidth("000.00", k::Role::BodyMedium)) * s;
        const float current_w = k::TextWidth(current, k::Role::BodyMedium) * s;
        k::PaintText(dl, k::Role::BodyMedium, current,
                     ImVec2(x + std::max(0.0f, slot - current_w), cy - 9.0f * s), 18,
                     t::U32(t::text_primary));
        x += slot + 5.0f * s;
        k::PaintText(dl, k::Role::Body, total, ImVec2(x, cy - 9.0f * s), 18,
                     t::U32(t::text_muted));
        x += std::ceil(k::TextWidth("/ 000.00 s", k::Role::Body)) * s + 12.0f * s;
    }

    char whisper_key[32]{};
    scene_key_text(SceneKey::Whisper, whisper_key, sizeof(whisper_key));
    Pill expand;
    expand.glyph = Ico::ChevronUp;
    expand.label = "Full dock";
    expand.key = whisper_key;
    expand.filled = true;
    const float expand_x = b.x - 7.0f * s - pill_width(expand) * s;
    if (pill("##whisper-expand", expand, ImVec2(expand_x, cy - 13.0f * s), s,
             "Open the full timeline dock."))
        anim_whisper_ = false;

    const float track_x0 = x + 6.0f * s;
    const float track_x1 = expand_x - 18.0f * s;
    if (track_x1 > track_x0 + 40.0f * s) {
        const float track_w = track_x1 - track_x0;
        const Press scrub = press("##whisper-scrub", ImVec2(track_x0 - 6.0f * s, cy - 11.0f * s),
                                  ImVec2(track_w + 12.0f * s, 22.0f * s));
        const float fraction =
            duration > 1e-4f ? std::clamp(float(now / double(duration)), 0.0f, 1.0f) : 0.0f;
        const float thumb = track_x0 + track_w * fraction;
        dl->AddRectFilled(ImVec2(track_x0, cy - 2.0f * s), ImVec2(track_x1, cy + 2.0f * s),
                          t::U32(t::button_default), 2.0f * s);
        if (thumb > track_x0)
            dl->AddRectFilled(ImVec2(track_x0, cy - 2.0f * s), ImVec2(thumb, cy + 2.0f * s),
                              t::U32(t::accent_default), 2.0f * s);
        if (!state.stage) {
            EditorLiteReplayInfo rinfo{};
            if (const auto dws = editor_demo_workspace_snapshot();
                dws && dws->available() && dws->complete() && editor_lite_replay_info(rinfo) &&
                rinfo.total_ticks > 1) {
                const float lo = std::clamp(float(dws->in_tick) / float(rinfo.total_ticks), 0.0f, 1.0f);
                const float hi = std::clamp(float(dws->out_tick) / float(rinfo.total_ticks), lo, 1.0f);
                const ImU32 col = dws->loop_on()
                                      ? t::U32(t::accent_default)
                                      : ImGui::ColorConvertFloat4ToU32(ImVec4(
                                            t::text_muted.x, t::text_muted.y, t::text_muted.z, 0.45f));
                dl->AddRectFilled(ImVec2(track_x0 + track_w * lo, cy + 4.0f * s),
                                  ImVec2(std::max(track_x0 + track_w * hi, track_x0 + track_w * lo + 2.0f * s),
                                         cy + 7.0f * s),
                                  col, 1.5f * s);
            }
        }
        dl->AddCircleFilled(ImVec2(thumb, cy), (scrub.hovered || scrub.held ? 6.5f : 6.0f) * s,
                            t::U32(t::text_primary), 32);
        if (scrub.held && !mirroring && duration > 1e-4f) {
            const double seek =
                std::clamp(double((io.MousePos.x - track_x0) / track_w) * double(duration), 0.0,
                           double(duration));
            CameraPose p{};
            p[0] = 1;
            p[1] = seek;
            d.send(EditorAction::SceneAnimTimeline, 0, &p);
        }
    }
    ImGui::End();
}

void OverlayPanel::draw_studio_palette(const EditorSnapshot& state) {
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;

    struct Entry {
        std::string title, sub, key;
        Ico glyph;
        int kind;
        int arg;
        std::uint32_t dot = 0;
    };
    std::vector<Entry> items;
    auto push = [&](Ico glyph, const char* title, const char* sub, int kind, int arg,
                    const char* key = "") {
        if (icontains(title, studio_palette_query_) || icontains(sub, studio_palette_query_))
            items.push_back({title, sub, key, glyph, kind, arg, 0});
    };
    char outliner_key[32]{}, whisper_key[32]{}, drop_key[32]{}, settings_key[32]{};
    scene_key_text(SceneKey::Outliner, outliner_key, sizeof(outliner_key));
    scene_key_text(SceneKey::Whisper, whisper_key, sizeof(whisper_key));
    scene_key_text(SceneKey::Drop, drop_key, sizeof(drop_key));
    scene_key_text(SceneKey::Settings, settings_key, sizeof(settings_key));
    const auto pal_scene = editor_scene_sandbox_snapshot();
    const bool sandbox_ui_open =
        state.stage || rail_mode_ == 1 || (pal_scene && pal_scene->count > 0);
    push(Ico::Camera, "Camera", "Stage and shot, cinematography, free camera", 0, 0);
    if (!state.stage)
        push(Ico::Look, "Look", "Depth of field, scene appearance, post-processing", 0, 3);
    if (sandbox_ui_open) {
        push(Ico::Plume, "FX", "Live FX filter, ambient particles, Stage FX", 0, int(kRailTabFx));
        push(Ico::Weather, "Weather", "Wind, precipitation, ground and haze, sky, lens", 0,
             int(kRailTabWeather));
        push(Ico::Rig, "Rig", "Pose, clips, limb IK, cloth, and appearance", 0, int(kRailTabRig));
    }
    push(Ico::Export, "Export", "Video, capture layers, stills, camera files", 0, 4);
    if (!state.stage) {
        push(Ico::Bone, "Bone camera", "Ride a player's bone (Replay)", 0, 2);
        push(Ico::Follow, "Follow", "Follow a player (Replay)", 0, 1);
        push(Ico::Campaths, "Campaths", "Saved camera keyframes (Replay)", 0, 5);
    }
    if (sandbox_ui_open) {
        push(Ico::Outliner, "Scene", "Open or close the Scene drawer", 1, 0, outliner_key);
        push(Ico::Library, "Library", "Open or close the Asset browser", 1, 1);
    }
    push(Ico::Dock, "Collapse timeline", "Collapse the timeline bar to its tabs, or expand it", 1,
         2, whisper_key);
    if (sandbox_ui_open) {
        push(Ico::Focus, "Anim focus", "Show only the selected object's timeline lanes, or all", 1,
             3);
        push(Ico::Drop, "Drop to surface", "Land the selected objects on what is below them", 1, 4,
             drop_key);
    }
    push(Ico::Save, "Save shot", "Cameras, scene, rig poses and the Anim timeline", 1, 5,
         "Ctrl+S");
    if (sandbox_ui_open)
        push(Ico::Deselect, "Clear selection", "Deselect and free the right edge", 1, 6);
    push(Ico::Settings, "Settings",
         "Gizmo size, constant screen-space gizmos, viewport preferences", 1, 8, settings_key);
    push(Ico::Monitor, pip_.open ? "Close camera preview" : "Camera preview",
         "A floating monitor of the Master Shot, any camera or key", 1, 22);
    {
        char fx_key[32]{};
        scene_key_text(SceneKey::FxFilter, fx_key, sizeof(fx_key));
        push(Ico::Plume, "FX filter", "Mute, solo or hide particle effects, live and in exports",
             1, 13, fx_key);
        const auto fx_pal = editor_fx_filter_snapshot();
        const auto collab_pal = editor_collab_snapshot();
        const bool fx_editable =
            fx_pal && fx_pal->available() && !state.playing &&
            !editor_recording_locks_cameras(editor_recording_status().state) &&
            !(collab_pal && collab_pal->view_only());
        if (fx_editable) {
            const bool hidden = fx_pal->hide_all();
            push(hidden ? Ico::Eye : Ico::EyeOff,
                 hidden ? "Show all particles" : "Hide all particles",
                 hidden ? "Bring every particle effect back"
                        : "Hide every particle effect (saved with the shot)",
                 1, 14);
            push(Ico::Close, "Reset FX filters", "Clear every mute, the solo and Hide all", 1, 15);
        }
    }
    const auto loop_pal = state.stage ? nullptr : editor_demo_workspace_snapshot();
    const bool loop_pal_on = loop_pal && loop_pal->available();
    EditorLiteReplayInfo loop_info{};
    const bool loop_rate = editor_lite_replay_info(loop_info) && loop_info.tick_rate > 1.0 &&
                           std::isfinite(loop_info.tick_rate);
    auto loop_mmss = [&](std::uint32_t tick, char* out, std::size_t cap) {
        const double secs = loop_rate ? double(tick) / loop_info.tick_rate : 0.0;
        const long long total = static_cast<long long>(std::floor(secs + 0.5));
        if (total >= 3600)
            std::snprintf(out, cap, "%lld:%02lld:%02lld", total / 3600, (total % 3600) / 60,
                          total % 60);
        else
            std::snprintf(out, cap, "%02lld:%02lld", total / 60, total % 60);
    };
    if (loop_pal_on) {
        const bool editable = !loop_pal->read_only() && !state.playing &&
                              !editor_recording_locks_cameras(editor_recording_status().state);
        char toggle_key[32]{}, in_key[32]{}, out_key[32]{}, clear_key[32]{}, mark_key[32]{};
        replay_key_label(ReplayKey::LoopToggle, toggle_key, sizeof(toggle_key));
        replay_key_label(ReplayKey::LoopIn, in_key, sizeof(in_key));
        replay_key_label(ReplayKey::LoopOut, out_key, sizeof(out_key));
        replay_key_label(ReplayKey::LoopClear, clear_key, sizeof(clear_key));
        replay_key_label(ReplayKey::AddMarker, mark_key, sizeof(mark_key));
        char sub[96];
        if (loop_pal->complete()) {
            char a[24], b2[24];
            loop_mmss(loop_pal->in_tick, a, sizeof(a));
            loop_mmss(loop_pal->out_tick, b2, sizeof(b2));
            std::snprintf(sub, sizeof(sub), "%s - %s \xC2\xB7 %s", a, b2,
                          loop_pal->loop_held() ? "held" : loop_pal->loop_on() ? "on" : "off");
        } else {
            std::snprintf(sub, sizeof(sub), "Set In ([) and Out (]) first");
        }
        if (editable) {
            push(Ico::Play, "Loop region", sub, 1, 16, toggle_key);
            push(Ico::Jump, "Set loop In here", "Mark the loop's start at the playhead", 1, 17,
                 in_key);
            push(Ico::Jump, "Set loop Out here", "Mark the loop's end at the playhead", 1, 18,
                 out_key);
            if (loop_pal->has_in() || loop_pal->has_out())
                push(Ico::Close, "Clear loop region", "Forget In, Out and the loop", 1, 19,
                     clear_key);
            if (loop_pal->marker_count < demo_workspace_wire::kMaxMarkers)
                push(Ico::Plus, "Add bookmark here", "Bookmark the playhead in this replay", 1, 20,
                     mark_key);
        }
        if (loop_pal->resume() && !state.playing && !state.attach_preview) {
            char title[48], at[24];
            loop_mmss(loop_pal->resume_tick, at, sizeof(at));
            std::snprintf(title, sizeof(title), "Resume at %s", at);
            push(Ico::Play, title, "Pick up this replay where you left off", 1, 21);
        }
        if (!state.playing && !state.attach_preview)
            for (std::uint32_t i = 0;
                 i < loop_pal->marker_count && i < demo_workspace_wire::kMaxMarkers; ++i) {
                const auto& m = loop_pal->markers[i];
                char at[24], msub[64];
                loop_mmss(m.tick, at, sizeof(at));
                std::snprintf(msub, sizeof(msub), "Bookmark \xC2\xB7 %s \xC2\xB7 tick %u", at,
                              m.tick);
                const std::size_t before = items.size();
                push(Ico::Jump, m.label[0] ? m.label : "Bookmark", msub, 3, int(i));
                if (items.size() > before)
                    items.back().dot =
                        demo_workspace_wire::kMarkerRgb[m.color < 8 ? m.color : 0] | (1u << 24);
            }
    }
    if (state.stage)
        push(Ico::People, "Stage Collab",
             "Collab: host or join a room, see who is here, workshop controls", 1, 12);
    const auto rec_pal = editor_recording_status();
    if (editor_recording_locks_cameras(rec_pal.state) &&
        rec_pal.state != video::State::finalizing)
        push(Ico::Export, "Finish recording", "Stop and save the active video recording", 1, 11);
    push(Ico::Close, "Stop / restore", "Release camera control and restore game view", 1, 9,
         "Backspace");
    push(Ico::Dock, "Console", "Toggle the Deadlock developer console", 1, 10, "F7");
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    const unsigned scene_count =
        scene_ptr ? std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems)) : 0u;
    for (unsigned i = 0; i < scene_count; ++i) {
        const ss::Item& item = scene_ptr->items[i];
        push(item_icon(item), item_display_name(item), "Select in the scene", 2, int(i),
             item_kind_label(item));
    }

    const int count = int(items.size());
    studio_palette_cursor_ = count ? std::clamp(studio_palette_cursor_, 0, count - 1) : 0;
    if (count && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
        studio_palette_cursor_ = (studio_palette_cursor_ + 1) % count;
        studio_palette_scroll_ = true;
    }
    if (count && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        studio_palette_cursor_ = (studio_palette_cursor_ + count - 1) % count;
        studio_palette_scroll_ = true;
    }

    auto run_entry = [&](const Entry& e) {
        studio_palette_open_ = false;
        if (e.kind == 0) {
            open_rail_tab(unsigned(e.arg), true);
        } else if (e.kind == 1) {
            if (e.arg == 0) {
                if (rail_mode_ == 1 && rail_selected_ == int(kRailTabScene))
                    rail_selected_ = -1;
                else
                    open_rail_tab(kRailTabScene, true);
            } else if (e.arg == 1) {
                open_rail_tab(kRailTabLibrary, true);
                sandbox.page = 1;
                d.send(EditorAction::SceneSandboxActive, 1);
                d.send(EditorAction::SceneSandboxPrewarm, 0);
            } else if (e.arg == 2) {
                d.bar_collapsed = !d.bar_collapsed;
            } else if (e.arg == 3) {
                anim_focus_selected_ = !anim_focus_selected_;
            } else if (e.arg == 4) {
                if (sandbox.selected < scene_count)
                    sandbox.drop_to_surface_req = true;
            } else if (e.arg == 5) {
                d.send(EditorAction::SaveShot, 0);
            } else if (e.arg == 6) {
                clear_sandbox_selection(scene_ptr.get(), ImGui::GetTime());
            } else if (e.arg == 8) {
                studio_settings_open_ = true;
                studio_settings_focus_ = true;
            } else if (e.arg == 9) {
                d.send(EditorAction::Stop);
            } else if (e.arg == 10) {
                d.send(EditorAction::Console, state.owner == EditorOwner::Console ? 0.0 : 1.0);
            } else if (e.arg == 11) {
                d.send(EditorAction::StopVideo);
            } else if (e.arg == 12) {
                set_studio_collab_open(true);
            } else if (e.arg == 13) {
                open_rail_fx_drawer();
            } else if (e.arg == 14) {
                const auto fx_now = editor_fx_filter_snapshot();
                d.send(EditorAction::SetFxHideAll, fx_now && fx_now->hide_all() ? 0.0 : 1.0);
            } else if (e.arg == 15) {
                d.send(EditorAction::ResetFxFilter, 0.0);
            } else if (e.arg == 22) {
                toggle_pip();
            } else if (e.arg >= 16 && e.arg <= 21 && loop_pal_on) {
                const double tick = double(replay_loop_cursor_tick(state));
                if (e.arg == 16) {
                    d.send(EditorAction::ToggleLoopRegion, 2.0);
                } else if (e.arg == 17) {
                    d.send(EditorAction::SetLoopIn, tick);
                } else if (e.arg == 18) {
                    d.send(EditorAction::SetLoopOut, tick);
                } else if (e.arg == 19) {
                    d.send(EditorAction::ClearLoopRegion, 0.0);
                } else if (e.arg == 20) {
                    CameraPose pose{};
                    d.send(EditorAction::SetDemoMarker, tick, &pose);
                } else if (loop_pal->resume()) {
                    d.send(EditorAction::SeekReplayTick, double(loop_pal->resume_tick));
                    d.send(EditorAction::DismissDemoResume, 0.0);
                }
            }
        } else if (e.kind == 3 && loop_pal_on &&
                   unsigned(e.arg) < std::min(loop_pal->marker_count,
                                              demo_workspace_wire::kMaxMarkers)) {
            d.send(EditorAction::SeekReplayTick, double(loop_pal->markers[e.arg].tick));
        } else if (e.kind == 2 && unsigned(e.arg) < scene_count) {
            sandbox.selected = unsigned(e.arg);
            sandbox.multi_select_mask = unsigned(e.arg) < 64u ? (1ull << e.arg) : 0ull;
            d.send(EditorAction::SceneSandboxSelect, e.arg);
        }
    };
    if (count && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
        run_entry(items[std::size_t(studio_palette_cursor_)]);
        return;
    }

    constexpr float kTop = 50.0f, kRow = 44.0f, kFoot = 34.0f, kListPad = 6.0f;
    const float card_w = std::round(std::min(560.0f * s, dw - 32.0f * s));
    const float card_y = std::round(std::min(118.0f * s, dh * .14f));
    const float list_room = std::max(kRow * s, dh - card_y - (kTop + kFoot + 2 * kListPad + 60.0f) * s);
    const float list_wanted = (count ? float(count) * kRow : 56.0f) * s;
    const float list_h = std::min({list_wanted, 8.0f * kRow * s, list_room});
    const float card_h = std::round((kTop + 2 * kListPad + kFoot) * s + list_h);
    const ImVec2 ca(std::round((dw - card_w) * .5f), card_y);
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    if (studio_palette_focus_)
        ImGui::SetNextWindowFocus();
    ImGui::Begin("##studio-palette", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), tint(t::bg_window, .6f));
    k::DropShadow(dl, ImRect(ca, cb), 10.0f, ImVec4(0, 0, 0, .55f), 44.0f, 16.0f);
    glass(dl, rail_background_, ca, cb, s, 10.0f);
    modal_rect_ = ImVec4(ca.x, ca.y, cb.x, cb.y);
    rail_drawer_rects_[2] = ImVec4(0, 0, dw, dh);
    if (ImGui::IsMouseClicked(0) && !ImRect(ca, cb).Contains(io.MousePos) &&
        !studio_palette_focus_) {
        studio_palette_open_ = false;
        ImGui::End();
        return;
    }

    const float esc_w = keycap_width("Esc") * s;
    const bool was_empty = studio_palette_query_[0] == 0;
    if (search_field("##studio-palette-query", studio_palette_query_,
                     int(sizeof(studio_palette_query_)),
                     ImRect(ImVec2(ca.x + 6.0f * s, ca.y + 10.0f * s),
                            ImVec2(cb.x - 24.0f * s - esc_w, ca.y + 40.0f * s)),
                     s, "Jump to an object, open a drawer or run an action", false,
                     &studio_palette_focus_) ||
        was_empty != (studio_palette_query_[0] == 0)) {
        studio_palette_cursor_ = 0;
        studio_palette_scroll_ = true;
    }
    keycap(dl, "Esc", ImVec2(cb.x - 14.0f * s - esc_w, ca.y + 15.0f * s), s);
    hairline(dl, ca.x + s, cb.x - s, ca.y + kTop * s, s);

    const ImVec2 list_at(ca.x + kListPad * s, ca.y + (kTop + kListPad) * s);
    const bool list_scrolls = list_wanted > list_h + .5f;
    ImGui::SetCursorScreenPos(list_at);
    ImGui::BeginChild("##studio-palette-list", ImVec2(card_w - 2 * kListPad * s, list_h),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground |
                          (list_scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
    auto* rdl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_w = ImGui::GetContentRegionAvail().x - (list_scrolls ? 4.0f * s : 0.0f);
    const bool pointer_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    int run = -1;
    if (!count) {
        k::PaintText(rdl, k::Role::Body, "Nothing matches.",
                     ImVec2(origin.x + 10.0f * s, origin.y + 10.0f * s), 18,
                     t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Small, "Try a drawer, an action or an object's name.",
                     ImVec2(origin.x + 10.0f * s, origin.y + 29.0f * s), 16, t::U32(t::text_dim));
    }
    for (int i = 0; i < count; ++i) {
        const Entry& e = items[std::size_t(i)];
        const ImVec2 p0(origin.x, origin.y + float(i) * kRow * s);
        const ImVec2 p1(p0.x + row_w, p0.y + (kRow - 2.0f) * s);
        ImGui::PushID(i);
        const Press row = press("##row", p0, ImVec2(row_w, (kRow - 2.0f) * s));
        ImGui::PopID();
        if (row.hovered && pointer_moved)
            studio_palette_cursor_ = i;
        if (row.clicked)
            run = i;
        const bool current = i == studio_palette_cursor_;
        if (current) {
            rdl->AddRectFilled(p0, p1, t::U32(t::list_selected), 5.0f * s);
            rdl->AddRectFilled(ImVec2(p0.x, p0.y + 9.0f * s),
                               ImVec2(p0.x + 3.0f * s, p1.y - 9.0f * s),
                               t::U32(t::text_primary), 1.5f * s);
            if (studio_palette_scroll_) {
                ImGui::SetCursorScreenPos(p0);
                ImGui::Dummy(ImVec2(1.0f, (kRow - 2.0f) * s));
                ImGui::SetScrollHereY(.5f);
            }
        } else if (row.hovered) {
            rdl->AddRectFilled(p0, p1, t::U32(t::list_hover), 5.0f * s);
        }
        const float cy = (p0.y + p1.y) * .5f;
        const ImVec2 box(p0.x + 10.0f * s, cy - 14.0f * s);
        rdl->AddRectFilled(box, ImVec2(box.x + 28.0f * s, box.y + 28.0f * s),
                           current ? t::U32(t::button_default) : t::U32(t::bg_field),
                           6.0f * s);
        icon(rdl, e.glyph, ImVec2(box.x + 14.0f * s, cy), s,
             t::U32(current ? t::text_primary : t::text_muted));
        float right = p1.x - 12.0f * s;
        if (!e.key.empty()) {
            if (e.kind == 2) {
                right -= badge_width(e.key.c_str()) * s;
                badge(rdl, e.key.c_str(), ImVec2(right, cy - 9.0f * s), s,
                      t::U32(t::button_default), t::U32(t::text_muted));
            } else {
                right -= keycap_width(e.key.c_str()) * s;
                keycap(rdl, e.key.c_str(), ImVec2(right, cy - 10.0f * s), s);
            }
            right -= 10.0f * s;
        }
        float text_x = box.x + 38.0f * s;
        if (e.dot) {
            const std::uint32_t rgb = e.dot & 0xFFFFFFu;
            rdl->AddCircleFilled(ImVec2(text_x + 4.0f * s, cy - 8.0f * s), 4.0f * s,
                                 IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255));
            text_x += 14.0f * s;
        }
        const float text_room = std::max(40.0f, (right - text_x) / s);
        k::PaintText(rdl, k::Role::BodyMedium,
                     fit_text(e.title.c_str(), text_room, k::Role::BodyMedium).c_str(),
                     ImVec2(text_x, cy - 17.0f * s), 18,
                     t::U32(current || row.hovered ? t::text_primary : t::text_muted));
        k::PaintText(rdl, k::Role::Small,
                     fit_text(e.sub.c_str(), text_room, k::Role::Small).c_str(),
                     ImVec2(text_x, cy + 1.0f * s), 16, t::U32(t::text_dim));
    }
    studio_palette_scroll_ = false;
    if (count) {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(1.0f, list_wanted));
    }
    ImGui::EndChild();

    const float foot_y = cb.y - kFoot * s;
    hairline(dl, ca.x + s, cb.x - s, foot_y, s);
    {
        float x = ca.x + 14.0f * s;
        const float chip_y = foot_y + 7.0f * s;
        auto hint = [&](const char* keys, const char* text) {
            keycap(dl, keys, ImVec2(x, chip_y), s);
            x += (keycap_width(keys) + 6.0f) * s;
            k::PaintText(dl, k::Role::Small, text, ImVec2(x, chip_y + 2.0f * s), 16,
                         t::U32(t::text_dim));
            x += (std::ceil(k::TextWidth(text, k::Role::Small)) + 14.0f) * s;
        };
        hint("Up", "");
        x -= 16.0f * s;
        hint("Down", "Navigate");
        hint("Enter", "Run");
        hint("Esc", "Close");
        char total[32];
        std::snprintf(total, sizeof(total), "%d result%s", count, count == 1 ? "" : "s");
        const float total_w = k::TextWidth(total, k::Role::Small) * s;
        k::PaintText(dl, k::Role::Small, total, ImVec2(cb.x - 14.0f * s - total_w, chip_y + 2.0f * s),
                     16, t::U32(t::text_dim));
    }
    ImGui::End();
    if (run >= 0)
        run_entry(items[std::size_t(run)]);
}

void OverlayPanel::draw_studio_settings(const EditorSnapshot&) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;

    constexpr float kHead = 48.0f, kFoot = 40.0f, kCardPad = 20.0f;
    const float card_w = std::round(std::min(460.0f * s, dw - 32.0f * s));
    const float body_h = 222.0f;
    const float card_h = std::round((kHead + body_h + kFoot) * s);
    const ImVec2 ca(std::round((dw - card_w) * .5f),
                    std::round(std::min(136.0f * s, (dh - card_h) * .35f)));
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    if (studio_settings_focus_)
        ImGui::SetNextWindowFocus();
    ImGui::Begin("##studio-settings", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    auto* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), tint(t::bg_window, .6f));
    k::DropShadow(dl, ImRect(ca, cb), 10.0f, ImVec4(0, 0, 0, .55f), 44.0f, 16.0f);
    glass(dl, rail_background_, ca, cb, s, 10.0f);
    modal_rect_ = ImVec4(ca.x, ca.y, cb.x, cb.y);
    rail_drawer_rects_[2] = ImVec4(0, 0, dw, dh);
    if (ImGui::IsMouseClicked(0) && !ImRect(ca, cb).Contains(io.MousePos) &&
        !studio_settings_focus_) {
        studio_settings_open_ = false;
        ImGui::End();
        return;
    }
    studio_settings_focus_ = false;

    const float head_cy = ca.y + kHead * .5f * s;
    k::PaintText(dl, k::Role::Title, "Settings",
                 ImVec2(ca.x + kCardPad * s, head_cy - 9.0f * s), 18, t::U32(t::text_primary));
    char key_text[32]{};
    scene_key_text(SceneKey::Settings, key_text, sizeof(key_text));
    if (key_text[0]) {
        const float kx =
            ca.x + (kCardPad + std::ceil(k::TextWidth("Settings", k::Role::Title)) + 10.0f) * s;
        keycap(dl, key_text, ImVec2(kx, head_cy - 10.0f * s), s);
    }
    const float close_x = cb.x - 14.0f * s - 26.0f * s;
    if (icon_button("##studio-settings-close", Ico::Close, ImVec2(close_x, head_cy - 13.0f * s), s,
                    "Close Settings (Esc).")) {
        studio_settings_open_ = false;
        ImGui::End();
        return;
    }
    hairline(dl, ca.x + s, cb.x - s, ca.y + kHead * s, s);

    const float inner_w = card_w / s - 2.0f * kCardPad;
    k::BeginRegion(ImVec2(ca.x + kCardPad * s, ca.y + (kHead + 16.0f) * s), inner_w);
    k::SectionTitle("Viewport gizmos");
    k::VGap(12);
    bool settings_changed = false;
    {
        float pct = std::round(std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f) * 100.0f);
        auto opts = f::Resets(100.0f);
        opts.snapStep = 10.0f;
        const auto e = f::SliderLine("3D gizmos & rings##studio-gizmo-size", &pct, 50.0f, 200.0f,
                                     "%.0f %%", 122, 0, opts);
        if (e.changed || e.released) {
            sandbox.gizmo_scale = std::clamp(pct / 100.0f, 0.5f, 2.0f);
            if (e.released)
                settings_changed = true;
        }
    }
    k::VGap(10);
    {
        float pct = std::round(std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f) * 100.0f);
        auto opts = f::Resets(100.0f);
        opts.snapStep = 10.0f;
        const auto e = f::SliderLine("Bone dots & IK##studio-bone-size", &pct, 50.0f, 200.0f,
                                     "%.0f %%", 122, 0, opts);
        if (e.changed || e.released) {
            sandbox.bone_dot_scale = std::clamp(pct / 100.0f, 0.5f, 2.0f);
            if (e.released)
                settings_changed = true;
        }
    }
    k::VGap(12);
    if (k::Checkbox("Constant screen-space size##studio-gizmo-const",
                    &sandbox.gizmo_constant_screen))
        settings_changed = true;
    k::VGap(6);
    f::Wrapped("Off by default: gizmos, bone rings and dots scale naturally in 3D space. Turn on "
               "to lock them to a steady size on screen as you zoom.",
               t::text_dim, k::Role::Small);
    k::VGap(12);
    if (k::Checkbox("Shape rig bone controls##studio-shape-rig", &sandbox.rig_shape_controls))
        settings_changed = true;
    k::ItemTooltip("Wrap major character bones (pelvis, spine, head, hands, feet) in color-coded "
                   "3D wireframe control shapes for faster picking.");
    k::EndRegion();

    const float foot_y = cb.y - kFoot * s;
    hairline(dl, ca.x + s, cb.x - s, foot_y, s);
    const bool modified = std::abs(sandbox.gizmo_scale - 1.0f) > 0.005f ||
                          std::abs(sandbox.bone_dot_scale - 1.0f) > 0.005f ||
                          sandbox.gizmo_constant_screen || sandbox.rig_shape_controls;
    k::BeginRegion(ImVec2(ca.x + kCardPad * s, foot_y + 5.0f * s), inner_w);
    k::BeginRow(30, 8);
    if (k::Button("Reset defaults##studio-settings-reset", 132, k::Btn::Secondary, !modified)) {
        sandbox.gizmo_scale = 1.0f;
        sandbox.bone_dot_scale = 1.0f;
        sandbox.gizmo_constant_screen = false;
        sandbox.rig_shape_controls = false;
        settings_changed = true;
    }
    if (settings_changed)
        viewport_settings_save(sandbox);
    k::EndRow();
    k::EndRegion();
    {
        const float esc_w = keycap_width("Esc") * s;
        const float close_lbl_w = std::ceil(k::TextWidth("Close", k::Role::Small)) * s;
        const float chip_y = foot_y + 10.0f * s;
        const float ex = cb.x - kCardPad * s - close_lbl_w - 6.0f * s - esc_w;
        keycap(dl, "Esc", ImVec2(ex, chip_y), s);
        k::PaintText(dl, k::Role::Small, "Close", ImVec2(ex + esc_w + 6.0f * s, chip_y + 2.0f * s),
                     16, t::U32(t::text_dim));
    }

    ImGui::End();
}

// ---- Live FX filter (B-11) -------------------------------------------------------------------
// The effect list the replay server (or the placed Stage FX cues) publishes in
// DLYFXF01: search, Hide all, the category tabs and one row per system with its
// emitting dot, friendly name, owner and file, instance count, Solo and mute.
// Rows name their system by resource id, so a list that reorders between frames
// never mutes the wrong effect.
namespace {
constexpr float kFxRowH = 40.0f, kFxRows = 6.0f, kFxWellPad = 4.0f;

const char* fx_file_name(const char* path) {
    const char* slash = std::strrchr(path, '/');
    return slash ? slash + 1 : path;
}

bool fx_row_matches(const fx_filter::Item& item, int category, int ability_slot, const char* query) {
    if (category == 4 && !item.hidden())
        return false;
    if (category >= 1 && category <= 3 && item.category != unsigned(category - 1))
        return false;
    if (category == 1 && ability_slot >= 1 && ability_slot <= 4 &&
        item.ability_slot() != unsigned(ability_slot))
        return false;
    return !query[0] || icontains(item.name, query) || icontains(item.owner, query) ||
           icontains(item.path, query);
}
}

void OverlayPanel::draw_live_fx_filter(const EditorSnapshot& state, bool locked, bool show_title) {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    const float s = k::Scale();
    const auto snap = editor_fx_filter_snapshot();
    static const fx_filter::Snapshot kEmpty{};
    const fx_filter::Snapshot& fx = snap ? *snap : kEmpty;
    const unsigned count = std::min(fx.count, fx_filter::kMaxItems);
    const auto collab = editor_collab_snapshot();
    const bool view_only = collab && collab->view_only();
    const bool off = !fx.available() || locked || state.playing || view_only;
    const fx_filter::Item* solo = fx.solo_item();

    if (show_title) {
        k::SectionTitle("Live FX filter",
                        "The effects that play right now. Hide the ones you do not want in the "
                        "shot, or solo one.");
        k::VGap(15);
    }

    {
        const bool hide_all = fx.hide_all();
        const char* hide_label = hide_all ? "Show all##fx-hide-all" : "Hide all##fx-hide-all";
        const float hide_w = 74.0f;
        k::BeginRow(34, 8);
        const ImRect field = k::Place(k::Avail() - hide_w - 8.0f, 34);
        search_field("##fx-filter-query", fx_filter_query_, int(sizeof(fx_filter_query_)), field,
                     s, "Search effects, heroes...");
        bool pressed = false;
        {
            f::Greyed dim(off);
            pressed = k::Button(hide_label, hide_w, k::Btn::Secondary);
        }
        k::ItemTooltip(hide_all ? "Bring every particle effect back."
                                : "Hide every particle effect in the live view and exports "
                                  "(r_drawparticles 0). Saved with the shot.");
        k::EndRow();
        if (pressed && !off)
            d.send(EditorAction::SetFxHideAll, hide_all ? 0.0 : 1.0);
    }

    k::VGap(10);
    {
        char hidden_tab[32];
        if (fx.hidden > 0)
            std::snprintf(hidden_tab, sizeof(hidden_tab), "Hidden %u", fx.hidden);
        else
            std::snprintf(hidden_tab, sizeof(hidden_tab), "Hidden");
        const char* tabs[5]{"All", "Abilities", "Combat", "World", hidden_tab};
        const bool any = fx.hide_all() || fx.hidden || fx.solo_active();
        const float reset_w = std::ceil(k::TextWidth("Reset") + 28.0f);
        auto* cdl = ImGui::GetWindowDrawList();
        k::BeginRow(28, 4);
        for (int ti = 0; ti < 5; ++ti) {
            const float cw = std::ceil(k::TextWidth(tabs[ti], k::Role::BodyMedium)) + 14.0f;
            const ImRect cr = k::Place(cw, 26.0f);
            char tid[32];
            std::snprintf(tid, sizeof(tid), "##fx-cat-%d", ti);
            const ImGuiID gid = ImGui::GetID(tid);
            ImGui::ItemAdd(cr, gid);
            bool chov = false, cheld = false;
            const bool cclk = ImGui::ButtonBehavior(cr, gid, &chov, &cheld);
            const bool active = fx_filter_category_ == ti;
            if (active)
                cdl->AddRectFilled(cr.Min, cr.Max, t::U32(t::button_default), 4.0f * s);
            else if (chov)
                cdl->AddRectFilled(cr.Min, cr.Max, t::U32(t::bg_field_soft), 4.0f * s);
            if (chov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const float tw = k::TextWidth(tabs[ti], k::Role::BodyMedium) * s;
            k::PaintText(cdl, k::Role::BodyMedium, tabs[ti],
                         ImVec2(cr.Min.x + (cr.GetWidth() - tw) * 0.5f, cr.Min.y + 4.0f * s), 18.0f,
                         t::U32(active || chov ? t::text_primary : t::text_muted));
            if (cclk) {
                fx_filter_category_ = ti;
                if (ti != 1)
                    fx_filter_ability_slot_ = 0;
            }
        }
        k::Spring(reset_w);
        bool reset = false;
        {
            const bool rdis = off || !any;
            const ImRect rr = k::Place(reset_w, 26.0f);
            const ImGuiID rid = ImGui::GetID("Reset##fx-reset");
            ImGui::ItemAdd(rr, rid);
            bool rhov = false, rheld = false;
            reset = !rdis && ImGui::ButtonBehavior(rr, rid, &rhov, &rheld);
            if (rhov && !rdis) {
                cdl->AddRectFilled(rr.Min, rr.Max, IM_COL32(28, 28, 31, 255), 4.0f * s);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            const ImU32 rcol = t::U32(rdis ? t::text_dim : (rhov ? t::text_primary : t::text_muted));
            const float cy = (rr.Min.y + rr.Max.y) * 0.5f;
            const ImVec2 ic(rr.Min.x + 10.0f * s, cy);
            const float sw = std::max(1.05f, 1.2f * s);
            cdl->PathClear();
            cdl->PathArcTo(ic, 4.0f * s, -2.55f, 2.25f, 16);
            cdl->PathStroke(rcol, ImDrawFlags_None, sw);
            const ImVec2 tip(ic.x - 3.3f * s, ic.y - 2.2f * s);
            const ImVec2 head[3]{ImVec2(tip.x - 0.3f * s, tip.y - 2.3f * s), tip,
                                 ImVec2(tip.x + 2.3f * s, tip.y + 0.2f * s)};
            cdl->AddPolyline(head, 3, rcol, ImDrawFlags_None, sw);
            k::PaintText(cdl, k::Role::BodyMedium, "Reset",
                         ImVec2(rr.Min.x + 20.0f * s, cy - 9.0f * s), 18.0f, rcol);
            if (rhov)
                k::ShowTooltip("Show every effect again: clears each mute, the solo and Hide all.");
        }
        k::EndRow();
        if (reset && !off && any)
            d.send(EditorAction::ResetFxFilter, 0.0);
    }

    if (fx_filter_category_ == 1) {
        k::VGap(6);
        auto* adl = ImGui::GetWindowDrawList();
        const char* slot_labels[5]{"All slots", "1", "2", "3", "4"};
        k::BeginRow(24, 4);
        k::Text("Ability", t::text_dim, k::Role::Small, 22);
        for (int si = 0; si < 5; ++si) {
            const float sw_px =
                std::max(si == 0 ? 52.0f : 24.0f, std::ceil(k::TextWidth(slot_labels[si], k::Role::Small)) + 12.0f);
            const ImRect sr = k::Place(sw_px, 22.0f);
            char sid[32];
            std::snprintf(sid, sizeof(sid), "##fx-ab-slot-%d", si);
            const ImGuiID gid = ImGui::GetID(sid);
            ImGui::ItemAdd(sr, gid);
            bool shov = false, sheld = false;
            const bool sclk = ImGui::ButtonBehavior(sr, gid, &shov, &sheld);
            const bool active = fx_filter_ability_slot_ == si;
            if (active)
                adl->AddRectFilled(sr.Min, sr.Max, t::U32(t::button_default), 4.0f * s);
            else if (shov)
                adl->AddRectFilled(sr.Min, sr.Max, t::U32(t::bg_field_soft), 4.0f * s);
            if (shov) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                k::ShowTooltip(si == 0 ? "Show all hero ability effects."
                                       : "Filter to hero Signature Ability slot effects.");
            }
            const float tw = k::TextWidth(slot_labels[si], k::Role::Small) * s;
            k::PaintText(adl, k::Role::Small, slot_labels[si],
                         ImVec2(sr.Min.x + (sr.GetWidth() - tw) * 0.5f, sr.Min.y + 3.0f * s), 16.0f,
                         t::U32(active || shov ? t::text_primary : t::text_muted));
            if (sclk)
                fx_filter_ability_slot_ = si;
        }
        k::EndRow();
    }

    k::VGap(10);
    constexpr float kKaraFxWellH = 242.0f;
    constexpr float kKaraFxRowH = 48.0f;
    std::vector<unsigned> rows;
    rows.reserve(count);
    for (unsigned i = 0; i < count; ++i)
        if (fx_row_matches(fx.items[i], fx_filter_category_, fx_filter_ability_slot_, fx_filter_query_))
            rows.push_back(i);
    if (!rows.empty()) {
        bool found_sel = false;
        for (unsigned idx : rows)
            if (fx.items[idx].hash == d.fx_selected_hash)
                found_sel = true;
        if (!found_sel)
            d.fx_selected_hash = fx.items[rows[0]].hash;
    }

    const ImRect well = k::Place(0, kKaraFxWellH);
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(well.Min, well.Max, t::U32(t::bg_field), 4.0f * s);
    dl->AddRect(well.Min, well.Max, t::U32(t::border_default), 4.0f * s, 0, std::max(1.0f, s));
    if (!d.measuring)
        fx_filter_well_rect_ = ImVec4(well.Min.x, well.Min.y, well.Max.x, well.Max.y);

    const ImVec2 list_at(well.Min.x + s, well.Min.y + s);
    const ImVec2 list_size(std::max(1.0f, well.GetWidth() - 2.0f * s),
                           std::max(1.0f, well.GetHeight() - 2.0f * s));
    const float list_wanted = float(rows.size()) * kKaraFxRowH * s;
    const bool scrolls = list_wanted > list_size.y + .5f;
    ImGui::SetCursorScreenPos(list_at);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 4.0f * s);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, t::text_dim);
    ImGui::BeginChild("##fx-filter-list", list_size,
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | (scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
    auto* rdl = ImGui::GetWindowDrawList();
    if (rows.empty()) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const char* line = !fx.available() ? "No effects to list yet."
                           : count == 0    ? "Nothing is emitting right now."
                                           : "No effect matches.";
        const char* sub = !fx.available()
                              ? (state.stage ? "Place Stage FX cues to filter them here."
                                             : "Load a replay; effects list as they play.")
                          : count == 0 ? "Scrub or play to a moment with effects."
                                       : "Clear the search or pick another tab.";
        const float pad = 10.0f * s;
        const float box_w = std::max(60.0f * s, list_size.x - 2.0f * pad);
        const float box_h = 48.0f * s;
        const ImVec2 b0(at.x + pad, at.y + pad);
        const ImVec2 b1(b0.x + box_w, b0.y + box_h);
        rdl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * s);
        rdl->AddRect(ImVec2(b0.x + 0.5f * s, b0.y + 0.5f * s),
                     ImVec2(b1.x - 0.5f * s, b1.y - 0.5f * s), t::U32(t::border_default),
                     3.5f * s, 0, s);
        k::StaticInfoIcon(rdl, ImVec2(b0.x + 10.0f * s, b0.y + 9.5f * s),
                          t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Body, line, ImVec2(b0.x + 31.0f * s, b0.y + 8.0f * s), 16,
                     t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Small, sub, ImVec2(b0.x + 31.0f * s, b0.y + 25.0f * s), 15,
                     t::U32(t::text_dim));
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_w = list_size.x - (scrolls ? 6.0f * s : 0.0f);
    std::uint64_t hovered_blink_hash = 0;
    const char* hovered_blink_path = nullptr;
    for (std::size_t at = 0; at < rows.size(); ++at) {
        const unsigned index = rows[at];
        const fx_filter::Item& item = fx.items[index];
        ImGui::PushID(int(index));
        const ImVec2 p0(origin.x, origin.y + float(at) * kKaraFxRowH * s);
        const ImVec2 p1(p0.x + row_w, p0.y + kKaraFxRowH * s);
        const float cy = (p0.y + p1.y) * .5f;
        const bool is_sel = (item.hash == d.fx_selected_hash);
        const bool shown = !fx.hide_all() && (solo ? solo == &item : !item.hidden());

        const float eye_x = p1.x - 32.0f * s;
        const float solo_w = badge_width("Solo") * s;
        const float solo_x = eye_x - 8.0f * s - solo_w;

        const bool row_mouse_over = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                                    ImGui::IsMouseHoveringRect(p0, p1);
        if (row_mouse_over && !d.measuring && !off && shown) {
            hovered_blink_hash = item.hash;
            hovered_blink_path = item.path;
        }

        if (is_sel)
            rdl->AddRectFilled(p0, p1, t::U32(t::list_selected));
        else if (row_mouse_over)
            rdl->AddRectFilled(p0, p1, t::U32(t::list_hover));
        if (at + 1 < rows.size())
            rdl->AddLine(ImVec2(p0.x, p1.y - s), ImVec2(p1.x, p1.y - s), t::U32(t::border_default), s);

        const bool show_solo = !item.hidden() && (row_mouse_over || is_sel || item.solo());
        float right = (show_solo ? solo_x : eye_x) - 8.0f * s;
        char instances[16]{};
        if (!item.hidden() && item.instances > 1) {
            std::snprintf(instances, sizeof(instances), "x%u", unsigned(item.instances));
            const float w = std::ceil(k::TextWidth(instances, k::Role::Small)) * s;
            right -= w;
            k::PaintText(rdl, k::Role::Small, instances, ImVec2(right, cy - 8.0f * s), 16,
                         t::U32(shown ? t::text_dim : t::icon_disabled));
            right -= 8.0f * s;
        }
        const std::uint8_t ab_slot = item.ability_slot();
        if (ab_slot >= 1u && ab_slot <= 4u) {
            char slot_txt[8];
            std::snprintf(slot_txt, sizeof(slot_txt), "A%u", unsigned(ab_slot));
            const float sw_px = badge_width(slot_txt) * s;
            right -= sw_px;
            badge(rdl, slot_txt, ImVec2(right, cy - 9.0f * s), s,
                  t::U32(t::bg_field_soft),
                  t::U32(shown ? t::text_muted : t::icon_disabled), 18.0f);
            right -= 6.0f * s;
        }

        const Press row = press("##fx-row", p0, ImVec2(std::max(1.0f, right - p0.x), p1.y - p0.y));
        if (row.clicked && !d.measuring)
            d.fx_selected_hash = item.hash;
        if (row.hovered)
            k::ShowTooltip(item.path);

        float x = p0.x + 8.0f * s;
        if (hovered_blink_hash == item.hash && item.hash != 0) {
            const bool blink_lit = ((std::uint64_t(ImGui::GetTime() * 1000.0) / 180ULL) & 1ULL) == 0ULL;
            rdl->AddCircleFilled(ImVec2(x + 3.0f * s, p0.y + 16.0f * s), 3.0f * s,
                                 blink_lit ? t::U32(t::accent_default) : t::U32(t::border_default));
            x += 10.0f * s;
        }
        const float text_w = std::max(20.0f, (right - x) / s);
        const ImVec4 name_col = !shown ? t::icon_disabled
                                       : (is_sel || row_mouse_over ? t::text_primary : t::text_muted);
        const ImVec4 sub_col = !shown ? t::icon_disabled : t::text_dim;
        k::PaintText(rdl, k::Role::BodyMedium,
                     fit_text(item.name, text_w, k::Role::BodyMedium).c_str(),
                     ImVec2(x, p0.y + 7.0f * s), 18, t::U32(name_col));
        char sub[96];
        std::snprintf(sub, sizeof(sub), "%s \xC2\xB7 %s", item.owner, fx_file_name(item.path));
        k::PaintText(rdl, k::Role::Small, fit_text(sub, text_w, k::Role::Small).c_str(),
                     ImVec2(x, p0.y + 25.0f * s), 16, t::U32(sub_col));

        ImGui::BeginDisabled(off);
        Press solo_hit{};
        if (show_solo) {
            solo_hit = press("##fx-solo", ImVec2(solo_x, cy - 10.0f * s), ImVec2(solo_w, 20.0f * s));
            badge(rdl, "Solo", ImVec2(solo_x, cy - 10.0f * s), s,
                  item.solo()        ? t::U32(t::button_default)
                  : solo_hit.hovered ? t::U32(t::button_hover)
                                     : t::U32(t::bg_field_soft),
                  t::U32(item.solo() || solo_hit.hovered ? t::text_primary : t::text_muted), 20.0f);
            if (solo_hit.hovered)
                k::ShowTooltip(item.solo() ? "Stop the solo; every effect shows again."
                                           : "Show only this effect while you look and export. "
                                             "Never saved with the shot.");
        }
        const bool eye = icon_button("##fx-eye", item.hidden() ? Ico::EyeOff : Ico::Eye,
                                     ImVec2(eye_x, cy - 12.0f * s), s,
                                     item.hidden() ? "Show this effect."
                                                   : "Mute this effect in the live view "
                                                     "and exports.",
                                     24.0f, false, 15.0f);
        ImGui::EndDisabled();
        if (!off) {
            const std::uint32_t lo = std::uint32_t(item.hash);
            const std::uint32_t hi = std::uint32_t(item.hash >> 32);
            if (solo_hit.clicked) {
                if (item.solo()) {
                    d.send(EditorAction::SetFxSolo, 0.0);
                } else {
                    CameraPose pose{};
                    pose[0] = double(lo);
                    pose[1] = double(hi);
                    d.send(EditorAction::SetFxSolo, 1.0, &pose);
                }
            } else if (eye) {
                CameraPose pose{};
                pose[0] = item.hidden() ? 0.0 : 1.0;
                pose[1] = double(lo);
                pose[2] = double(hi);
                d.send(EditorAction::SetFxHidden, double(index), &pose);
            }
        }
        ImGui::PopID();
    }
    if (!rows.empty()) {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(1.0f, list_wanted));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();

    if (!d.measuring) {
        fx_hover_blink_frame_ = ImGui::GetFrameCount();
        if (hovered_blink_hash != fx_hover_blink_hash_) {
            fx_hover_blink_hash_ = hovered_blink_hash;
            if (state.stage) {
                editor_set_fx_hover_blink(hovered_blink_hash, hovered_blink_path);
            } else {
                editor_set_fx_hover_blink(0, nullptr);
                CameraPose pose{};
                pose[2] = 1.0; // hover-blink sentinel
                if (hovered_blink_hash != 0) {
                    pose[0] = double(std::uint32_t(hovered_blink_hash));
                    pose[1] = double(std::uint32_t(hovered_blink_hash >> 32));
                    d.send(EditorAction::SetFxSolo, 1.0, &pose);
                } else {
                    d.send(EditorAction::SetFxSolo, 0.0, &pose);
                }
            }
        }
    }

    k::VGap(10);
    k::Text(view_only ? "Viewers browse the list; the host sets the filter."
                      : "Hover a row to blink it in-world. Applies to live view and exports.",
            t::text_dim, k::Role::Small, 16);
}

namespace {
constexpr const char kViewportSettingsFile[] = "viewport_settings.txt";
constexpr const char kViewportSettingsHeader[] = "DLYVIEWPORT 1";
}

void viewport_settings_load(SandboxUiState& sandbox, const std::string& dir) {
    if (dir.empty() || sandbox.viewport_settings_dir == dir)
        return;
    sandbox.viewport_settings_dir = dir;
    try {
        std::ifstream file(std::filesystem::u8path(dir) / kViewportSettingsFile, std::ios::binary);
        std::string line;
        if (!file || !std::getline(file, line))
            return;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line != kViewportSettingsHeader)
            return;
        while (std::getline(file, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = line.substr(0, eq);
            const std::string val = line.substr(eq + 1);
            char* end = nullptr;
            if (key == "gizmo_scale") {
                const float v = std::strtof(val.c_str(), &end);
                if (end && end != val.c_str() && std::isfinite(v))
                    sandbox.gizmo_scale = std::clamp(v, 0.5f, 2.0f);
            } else if (key == "bone_dot_scale") {
                const float v = std::strtof(val.c_str(), &end);
                if (end && end != val.c_str() && std::isfinite(v))
                    sandbox.bone_dot_scale = std::clamp(v, 0.5f, 2.0f);
            } else if (key == "gizmo_constant_screen") {
                sandbox.gizmo_constant_screen = (val == "1" || val == "true");
            } else if (key == "rig_shape_controls") {
                sandbox.rig_shape_controls = (val == "1" || val == "true");
            }
        }
    } catch (...) {
    }
}

void viewport_settings_save(const SandboxUiState& sandbox) {
    const std::string& dir = !sandbox.viewport_settings_dir.empty()
                                 ? sandbox.viewport_settings_dir
                                 : sandbox.catalog_cache.cache_dir();
    if (dir.empty())
        return;
    try {
        const auto folder = std::filesystem::u8path(dir);
        std::error_code dir_ec;
        std::filesystem::create_directories(folder, dir_ec);
        const auto target = folder / kViewportSettingsFile;
        auto temp = target;
        temp += ".tmp";
        {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file)
                return;
            char buf[128];
            std::snprintf(buf, sizeof(buf),
                          "%s\ngizmo_scale=%.3f\nbone_dot_scale=%.3f\n"
                          "gizmo_constant_screen=%d\nrig_shape_controls=%d\n",
                          kViewportSettingsHeader,
                          double(std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f)),
                          double(std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f)),
                          sandbox.gizmo_constant_screen ? 1 : 0,
                          sandbox.rig_shape_controls ? 1 : 0);
            file << buf;
            file.flush();
            if (!file)
                return;
        }
        std::error_code ec;
        std::filesystem::rename(temp, target, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(target, rm_ec);
            ec.clear();
            std::filesystem::rename(temp, target, ec);
            if (ec)
                std::filesystem::remove(temp, rm_ec);
        }
    } catch (...) {
    }
}

void OverlayPanel::draw_replay_lift_modal(const EditorSnapshot& state) {
    if (state.replay_lift_state == kEditorLiftIdle || !rail_design_)
        return;
    auto& d = *rail_design_;
    const auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x, dh = io.DisplaySize.y;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBackground;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    ImGui::Begin("##replay-lift-backdrop", nullptr, flags | ImGuiWindowFlags_NoFocusOnAppearing);
    auto* bdl = ImGui::GetWindowDrawList();
    bdl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), ImGui::GetColorU32(ImVec4(0.03f, 0.04f, 0.06f, 0.56f)));
    ImGui::End();

    const bool loading = state.replay_lift_state == kEditorLiftSampling ||
                         state.replay_lift_state == kEditorLiftOpeningStage;
    const bool ready = state.replay_lift_state == kEditorLiftReady;
    const bool is_err = state.replay_lift_state == kEditorLiftError;

    constexpr float kCardW = 420.0f;
    constexpr float kPad = 20.0f;
    const float body_h = loading ? 116.0f : (ready ? 136.0f : 124.0f);
    const float card_w = std::round(kCardW * s);
    const float card_h = std::round(body_h * s);
    const ImVec2 ca(std::round((dw - card_w) * 0.5f), std::round((dh - card_h) * 0.44f));
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    ImGui::SetNextWindowPos(ca);
    ImGui::SetNextWindowSize(ImVec2(card_w, card_h));
    ImGui::Begin("##replay-lift-modal", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    auto* dl = ImGui::GetWindowDrawList();
    glass(dl, rail_background_, ca, cb, s, 12.0f);

    const char* heading =
        state.replay_lift_state == kEditorLiftSampling       ? "Lifting replay span to Stage"
        : state.replay_lift_state == kEditorLiftOpeningStage ? "Opening in Stage"
        : ready                                              ? "Stage shot ready"
                                                             : "Lift to Stage failed";
    const char* badge_txt =
        state.replay_lift_state == kEditorLiftSampling       ? "Sampling"
        : state.replay_lift_state == kEditorLiftOpeningStage ? "Loading"
        : ready                                              ? "Saved"
                                                             : "Error";
    const char* detail =
        state.message[0]
            ? state.message
            : (state.replay_lift_state == kEditorLiftSampling
                   ? "Sampling animated heroes, nearby map entities, and camera motion..."
               : state.replay_lift_state == kEditorLiftOpeningStage
                   ? "Loading Midtown and spawning lifted heroes & map entities onto Stage..."
               : ready ? "Saved to DeadlockDolly/Shots/Stage. Open directly in Stage mode?"
                       : "Unable to complete Replay-to-Stage capture.");

    const float content_w = kCardW - 2.0f * kPad;
    k::BeginRegion(ImVec2(ca.x + kPad * s, ca.y + 18.0f * s), content_w);
    k::BeginRow(20, 8);
    k::Text(heading, t::text_primary, k::Role::Title, 20);
    const float bw = std::ceil(k::TextWidth(badge_txt, k::Role::Small));
    k::Spring(bw);
    k::Text(badge_txt,
            is_err ? t::status_error : (ready ? t::accent_hover : t::text_dim),
            k::Role::Small, 20, bw, k::Align::Right);
    k::EndRow();
    k::VGap(10);
    k::Text(fit_text(detail, content_w, k::Role::Body).c_str(), t::text_muted, k::Role::Body, 18,
            content_w);
    if (loading) {
        k::VGap(18);
        const ImVec2 bar_a(ca.x + kPad * s, ca.y + (body_h - 24.0f) * s);
        const ImVec2 bar_b(cb.x - kPad * s, bar_a.y + 5.0f * s);
        dl->AddRectFilled(bar_a, bar_b, t::U32(t::bg_field), 3.0f * s);
        const float span = bar_b.x - bar_a.x;
        const float seg_w = span * 0.34f;
        const float t_phase = std::fmod(float(ImGui::GetTime()) * 0.75f, 1.0f);
        const float sx = bar_a.x + (span - seg_w) * (0.5f - 0.5f * std::cos(t_phase * 6.2831853f));
        dl->AddRectFilled(ImVec2(sx, bar_a.y), ImVec2(sx + seg_w, bar_b.y),
                          t::U32(t::accent_default), 3.0f * s);
    } else if (ready) {
        k::VGap(18);
        k::BeginRow(32, 8);
        const float stay_w = 132.0f;
        if (k::Button("Stay in Replay##lift-modal-stay", stay_w, k::Btn::Secondary))
            d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpDismiss));
        if (k::Button("Open in Stage##lift-modal-open", 0.0f, k::Btn::Primary))
            d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpOpenInStage));
        k::EndRow();
    } else {
        k::VGap(18);
        k::BeginRow(32, 8);
        k::Spring(110.0f);
        if (k::Button("Dismiss##lift-modal-dismiss", 110.0f, k::Btn::Secondary))
            d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpDismiss));
        k::EndRow();
    }
    k::EndRegion();
    if (!loading && ImGui::IsKeyPressed(ImGuiKey_Escape))
        d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpDismiss));
    ImGui::End();
}

void OverlayPanel::draw_stage_bone_picker_popover(const EditorSnapshot& state) {
    (void)state;
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& bp = sandbox.bone_picker;
    if (!bp.open())
        return;

    const auto info = sr::rig_info(bp.target_uid);
    if (!info || info->names.empty()) {
        bp.close();
        return;
    }

    auto commit_bone = [&](std::uint32_t key, const char* bname) {
        if (bp.mode == SandboxUiState::BonePickerMode::RigPose) {
            sandbox.rig_bone_key = key;
            sandbox.rig_region = int(rig::Region::Count);
            sandbox.pose_section = 4;
        } else if (bp.mode == SandboxUiState::BonePickerMode::ConstraintAnchor) {
            sandbox.constraint_bone_key = key;
            std::snprintf(sandbox.constraint_bone_name, sizeof(sandbox.constraint_bone_name), "%s",
                          bname ? bname : "");
        } else if (bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera) {
            sandbox.stage_bone_cam_point = 2;
            sandbox.stage_cam_bone_uid = bp.target_uid;
            sandbox.stage_cam_bone_key = key;
            std::snprintf(sandbox.stage_cam_bone_name, sizeof(sandbox.stage_cam_bone_name), "%s",
                          bname ? bname : "");
        } else if (bp.mode == SandboxUiState::BonePickerMode::IkSpaceBone) {
            // Zero-pop switch of the selected limb target or pole into target_uid + bone key.
            const auto scene_snap = editor_scene_sandbox_snapshot();
            const auto rig_poses = editor_scene_rig_snapshot();
            if (scene_snap && bp.slave_scene_idx < scene_snap->count) {
                const auto& slave_item = scene_snap->items[bp.slave_scene_idx];
                const auto slave_info = sr::rig_info(slave_item.uid);
                const std::size_t limb_i =
                    std::size_t(std::clamp(bp.ik_limb, 0, int(rig::kLimbCount) - 1));
                rig::BoneTransform dst_frame{};
                bool dst_ok = false;
                for (std::size_t bi = 0; bi < info->names.size() && bi < info->bone_frames.size();
                     ++bi) {
                    if (rig::bone_key(info->names[bi]) == key) {
                        dst_frame = info->bone_frames[bi];
                        dst_ok = true;
                        break;
                    }
                }
                if (slave_info && dst_ok) {
                    rig::BoneTransform model_frame{};
                    for (int a = 0; a < 3; ++a)
                        model_frame.position[a] = slave_info->root_position[a];
                    model_frame.rotation = slave_info->root_rotation;
                    model_frame.scale = slave_info->root_scale;
                    rig::BoneTransform src_frame = model_frame;
                    float cur_pt[3]{};
                    const auto* pub_pose = rig_poses ? rig_poses->find(slave_item.uid) : nullptr;
                    const auto& lt =
                        pub_pose ? pub_pose->ik.limbs[limb_i] : sandbox.ik_edit.value.limbs[limb_i];
                    if (bp.ik_for_pole) {
                        if (lt.pole_mode == rig::PoleMode::Position) {
                            for (int a = 0; a < 3; ++a)
                                cur_pt[a] = lt.pole[a];
                            if (lt.pole_space == rig::IkSpace::World) {
                                src_frame = rig::BoneTransform{};
                            } else if (lt.pole_space == rig::IkSpace::Pelvis) {
                                const std::size_t n = std::min(slave_info->classes.size(),
                                                               slave_info->bone_frames.size());
                                for (std::size_t b = 0; b < n; ++b) {
                                    if (slave_info->classes[b].role == rig::Role::Pelvis) {
                                        src_frame = slave_info->bone_frames[b];
                                        break;
                                    }
                                }
                            } else if (lt.pole_space == rig::IkSpace::Object &&
                                       lt.pole_space_uid != 0) {
                                bool found = false;
                                if (lt.pole_space_bone != 0) {
                                    if (const auto tinfo = sr::rig_info(lt.pole_space_uid)) {
                                        const std::size_t n = std::min(tinfo->names.size(),
                                                                       tinfo->bone_frames.size());
                                        for (std::size_t b = 0; b < n; ++b) {
                                            if (rig::bone_key(tinfo->names[b]) ==
                                                lt.pole_space_bone) {
                                                src_frame = tinfo->bone_frames[b];
                                                found = true;
                                                break;
                                            }
                                        }
                                    }
                                }
                                if (!found) {
                                    const unsigned sn = std::min<unsigned>(
                                        scene_snap->count, unsigned(ss::kMaxItems));
                                    for (unsigned oi = 0; oi < sn; ++oi) {
                                        if (scene_snap->items[oi].uid == lt.pole_space_uid) {
                                            ss::Transform stf{};
                                            if (ss::build_transform(scene_snap->items[oi], stf)) {
                                                src_frame = rig::BoneTransform{};
                                                for (int a = 0; a < 3; ++a)
                                                    src_frame.position[a] = stf.position[a];
                                                src_frame.rotation = {stf.quat[0], stf.quat[1],
                                                                      stf.quat[2], stf.quat[3]};
                                                src_frame.scale = stf.scale;
                                            }
                                            break;
                                        }
                                    }
                                }
                            }
                        } else {
                            rig::promote_roll_to_pole(slave_info->ik_elbow[limb_i],
                                                      slave_info->ik_pole_dir[limb_i],
                                                      slave_info->ik_limb_length[limb_i], cur_pt);
                        }
                    } else {
                        for (int a = 0; a < 3; ++a)
                            cur_pt[a] = slave_info->ik_end[limb_i][a];
                    }
                    float converted[3]{};
                    if (rig::ik_space_convert_point(src_frame, dst_frame, cur_pt, converted)) {
                        const std::uint32_t op = bp.ik_for_pole ? 3u : 2u;
                        const std::uint32_t hdr = op | (std::uint32_t(limb_i) << 4) |
                                                  (std::uint32_t(rig::IkSpace::Object) << 8);
                        CameraPose p{};
                        p[0] = double(hdr);
                        p[1] = double(rig::quantize_ik_target(converted[0]));
                        p[2] = double(rig::quantize_ik_target(converted[1]));
                        p[3] = double(rig::quantize_ik_target(converted[2]));
                        p[4] = double(bp.target_uid);
                        p[5] = double(key);
                        p[6] = 0.0;
                        d.send(EditorAction::SceneSandboxRigIkSpace, double(bp.slave_scene_idx),
                               &p);
                    }
                }
            }
        }
        bp.close();
    };

    // If the user clicked a 3D bone dot directly on the hero, commit immediately.
    if (bp.viewport_picked_key != 0) {
        commit_bone(bp.viewport_picked_key, bp.viewport_picked_name);
        return;
    }

    const auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x, dh = io.DisplaySize.y;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBackground;

    const char* hero_name = "Hero";
    if (const auto scene_ptr = editor_scene_sandbox_snapshot()) {
        const unsigned count = std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems));
        for (unsigned i = 0; i < count; ++i) {
            if (scene_ptr->items[i].uid == bp.target_uid) {
                hero_name = item_display_name(scene_ptr->items[i]);
                break;
            }
        }
    }
    const char* mode_label =
        bp.mode == SandboxUiState::BonePickerMode::RigPose            ? "Pose"
        : bp.mode == SandboxUiState::BonePickerMode::ConstraintAnchor ? "Constraint"
        : bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera  ? "Bone camera"
        : bp.mode == SandboxUiState::BonePickerMode::IkSpaceBone      ? "IK space"
                                                                      : "Attach";

    static constexpr const char* kRegionLabels[5] = {"All", "Head", "Torso", "Arms", "Legs"};
    const std::size_t known = std::min(info->names.size(), info->classes.size());
    std::vector<std::size_t> matches;
    matches.reserve(known);
    for (std::size_t b = 0; b < known; ++b) {
        const auto& cls = info->classes[b];
        if (bp.common_only && cls.helper)
            continue;
        if (bp.region >= 0) {
            const rig::Region r = cls.region;
            const bool reg_ok =
                (bp.region == 0 && r == rig::Region::Head) ||
                (bp.region == 1 && r == rig::Region::Torso) ||
                (bp.region == 2 && (r == rig::Region::LeftArm || r == rig::Region::RightArm)) ||
                (bp.region == 3 && (r == rig::Region::LeftLeg || r == rig::Region::RightLeg));
            if (!reg_ok)
                continue;
        }
        if (bp.search[0] && !icontains(info->names[b].c_str(), bp.search))
            continue;
        matches.push_back(b);
    }

    constexpr float kPopW = 316.0f;
    constexpr float kPad = 14.0f;
    constexpr float kListRowH = 26.0f;
    const float list_h = std::clamp(float(std::max<std::size_t>(matches.size(), 1)) * kListRowH + 6.0f,
                                    72.0f, 224.0f);
    const float pop_h = 44.0f + 10.0f + 30.0f + 8.0f + 26.0f + 6.0f + 24.0f + 10.0f + list_h + kPad;
    const float w_px = std::round(kPopW * s);
    const float h_px = std::round(std::min(pop_h * s, dh - 140.0f * s));

    float px = dw - w_px - 18.0f * s;
    float py = 12.0f * s;
    if (bp.anchor_screen.x > 0.0f) {
        px = bp.anchor_screen.x + 12.0f * s;
        py = bp.anchor_screen.y;
    }
    const float max_bottom = dh - 80.0f * s;
    px = std::round(std::clamp(px, 10.0f * s, std::max(10.0f * s, dw - w_px - 10.0f * s)));
    py = std::round(std::clamp(py, 10.0f * s, std::max(10.0f * s, max_bottom - h_px)));

    ImGui::SetNextWindowPos(ImVec2(px, py));
    ImGui::SetNextWindowSize(ImVec2(w_px, h_px));
    ImGui::Begin("##stage-bone-picker", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos();
    const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
    glass(dl, rail_background_, a, b, s, 10.0f);

    const float head_cy = a.y + 22.0f * s;
    k::PaintText(dl, k::Role::Title, "Pick bone", ImVec2(a.x + kPad * s, head_cy - 9.0f * s), 18,
                 t::U32(t::text_primary));
    char tag_buf[64];
    std::snprintf(tag_buf, sizeof(tag_buf), "%s \xC2\xB7 %s", hero_name, mode_label);
    const float title_w = std::ceil(k::TextWidth("Pick bone", k::Role::Title)) * s;
    const float close_x = b.x - kPad * s - 24.0f * s;
    const float tag_x = a.x + kPad * s + title_w + 8.0f * s;
    const float tag_room = std::max(40.0f, (close_x - 6.0f * s - tag_x) / s);
    k::PaintText(dl, k::Role::Small, fit_text(tag_buf, tag_room, k::Role::Small).c_str(),
                 ImVec2(tag_x, head_cy - 7.0f * s), 16, t::U32(t::text_muted));
    if (icon_button("##stage-bp-close", Ico::Close, ImVec2(close_x, head_cy - 12.0f * s), s,
                    "Close Stage Bone Picker (Esc).", 24.0f, false, 14.0f)) {
        bp.close();
        ImGui::End();
        return;
    }
    hairline(dl, a.x + s, b.x - s, a.y + 44.0f * s, s);

    const float inner_w = kPopW - 2.0f * kPad;
    float y = a.y + 54.0f * s;
    search_field("##stage-bp-search", bp.search, int(sizeof(bp.search)),
                 ImRect(ImVec2(a.x + kPad * s, y), ImVec2(b.x - kPad * s, y + 30.0f * s)), s,
                 "Search joints or click a bone in 3D");
    y += 38.0f * s;

    k::BeginRegion(ImVec2(a.x + kPad * s, y), inner_w);
    {
        const float half = std::floor((inner_w - 4.0f) * 0.5f);
        k::BeginRow(26, 4);
        if (k::Tab("Common##stage-bp-common", bp.common_only, half))
            bp.common_only = true;
        if (k::Tab("All joints##stage-bp-all", !bp.common_only, 0.0f))
            bp.common_only = false;
        k::EndRow();
    }
    k::VGap(6);
    {
        const float rw = std::floor((inner_w - 16.0f) / 5.0f);
        k::BeginRow(24, 4);
        for (int ri = 0; ri < 5; ++ri) {
            char rid[36];
            std::snprintf(rid, sizeof(rid), "%s##stage-bp-reg-%d", kRegionLabels[ri], ri);
            if (k::Tab(rid, bp.region == (ri - 1), ri == 4 ? 0.0f : rw))
                bp.region = ri - 1;
        }
        k::EndRow();
    }
    k::EndRegion();
    y += (26.0f + 6.0f + 24.0f + 10.0f) * s;

    const float child_h = std::max(48.0f * s, b.y - kPad * s - y);
    ImGui::SetCursorScreenPos(ImVec2(a.x + kPad * s, y));
    ImGui::BeginChild("##stage-bp-list", ImVec2(inner_w * s, child_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);
    ImGui::SetWindowFontScale(font_scale);
    bp.hovered_key = 0;
    const std::uint32_t active_key =
        bp.mode == SandboxUiState::BonePickerMode::RigPose            ? sandbox.rig_bone_key
        : bp.mode == SandboxUiState::BonePickerMode::ConstraintAnchor ? sandbox.constraint_bone_key
        : bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera  ? sandbox.stage_cam_bone_key
                                                                      : 0u;
    if (matches.empty()) {
        k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "No matching joints.",
                     ImGui::GetCursorScreenPos(), 16, t::U32(t::text_dim));
    } else {
        auto* ldl = ImGui::GetWindowDrawList();
        const float lw = ImGui::GetContentRegionAvail().x;
        for (std::size_t idx : matches) {
            const char* bname = info->names[idx].c_str();
            const std::uint32_t bkey = rig::bone_key(bname);
            const rig::Region r = info->classes[idx].region;
            const char* rtag = r == rig::Region::Head     ? "Head"
                             : r == rig::Region::Torso    ? "Torso"
                             : (r == rig::Region::LeftArm || r == rig::Region::RightArm) ? "Arm"
                             : (r == rig::Region::LeftLeg || r == rig::Region::RightLeg) ? "Leg"
                                                                                         : "Other";
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + lw, p0.y + kListRowH * s);
            char row_id[80];
            std::snprintf(row_id, sizeof(row_id), "##stage-bp-row-%u", bkey);
            const Press pr = press(row_id, p0, ImVec2(lw, kListRowH * s));
            const bool is_sel = bkey == active_key;
            if (is_sel) {
                ldl->AddRectFilled(p0, p1, t::U32(t::list_selected), 4.0f * s);
                ldl->AddRect(p0, p1, t::U32(t::border_chip), 4.0f * s, 0, s);
            } else if (pr.hovered) {
                ldl->AddRectFilled(p0, p1, t::U32(t::list_hover), 4.0f * s);
            }
            if (pr.hovered)
                bp.hovered_key = bkey;
            const float rtag_w = std::ceil(k::TextWidth(rtag, k::Role::Small)) * s;
            const float name_room = std::max(40.0f, (lw - rtag_w - 22.0f * s) / s);
            k::PaintText(ldl, k::Role::BodyMedium,
                         fit_text(bname, name_room, k::Role::BodyMedium).c_str(),
                         ImVec2(p0.x + 8.0f * s, p0.y + 4.0f * s), 18,
                         t::U32(is_sel || pr.hovered ? t::text_primary : t::text_muted));
            k::PaintText(ldl, k::Role::Small, rtag,
                         ImVec2(p1.x - rtag_w - 8.0f * s, p0.y + 5.0f * s), 16,
                         t::U32(t::text_dim));
            ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y + 1.0f * s));
            if (pr.clicked) {
                commit_bone(bkey, bname);
                break;
            }
        }
    }
    ImGui::EndChild();

    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        bp.close();
    ImGui::End();
}

}
