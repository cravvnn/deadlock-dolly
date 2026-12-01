// The bottom dock's Anim mode: the shared Replay | Campaths | Curves | Anim
// mode pills and the calm Kara animation timeline (clip strips, pose and move
// keys of the placed scene, a scrubbable playhead).
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_visualization_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace t = rail_theme;
namespace sr = scene_sandbox_runtime;

// The dock's four modes share one pill strip (design px from the dock's left).
constexpr float kModeX[4]{17, 85, 173, 244};
constexpr float kModeW[4]{64, 84, 67, 56};
constexpr const char* kModeNames[4]{"Replay", "Campaths", "Curves", "Anim"};

// Anim dock geometry (design px).
constexpr float kGutter = 150;      // the lane labels
constexpr float kTrackX = 175;      // the ruler and lanes start
constexpr float kTrackEnd = 1103;   // and end
constexpr float kRulerY = 57, kRulerH = 18;
constexpr float kLanesY = 79;
constexpr float kClipLane = 24, kKeyLane = 22, kCameraLane = 18, kLaneGap = 2;
constexpr float kEdgeGrab = 6;      // clip edge trim band
constexpr float kDiamond = 5.5f;    // diamond half size
constexpr const char* kAnimInfo =
    "Drag playhead to scrub. Drag clip bars to move or trim edges; overlap two clips to "
    "crossfade. Drag diamonds to retime; right-click for easing.";

enum DragKind : int {
    DragNone = 0,
    DragScrub,
    DragStripMove,
    DragStripLeft,
    DragStripRight,
    DragPoseKey,
    DragMoveKey,
    DragResize,
};
enum LaneKind : int { LaneCamera = 0, LaneClip, LanePose, LaneMove };

struct Lane {
    LaneKind kind = LaneCamera;
    std::uint32_t uid = 0;
    float y = 0, h = 0;  // design px from the dock top (before scroll)
    std::string label;
    bool first = false;  // the item's first lane carries its name
};

std::string clip_label(const SceneSandboxConfig* scene, std::uint32_t uid, std::uint32_t id) {
    if (scene) {
        if (const auto* item = scene->find(uid)) {
            for (bool shared : {false, true}) {
                const auto catalog = sr::clip_catalog(item->model, shared);
                if (!catalog || !catalog->ready)
                    continue;
                for (const auto& row : catalog->rows)
                    if (row.id == id)
                        return row.name;
            }
        }
    }
    char text[32];
    std::snprintf(text, sizeof(text), "Clip %08x", id);
    return text;
}

float clip_seconds(const SceneSandboxConfig* scene, std::uint32_t uid, std::uint32_t id) {
    if (scene)
        if (const auto* item = scene->find(uid))
            for (bool shared : {false, true}) {
                const auto catalog = sr::clip_catalog(item->model, shared);
                if (!catalog || !catalog->ready)
                    continue;
                for (const auto& row : catalog->rows)
                    if (row.id == id && row.duration > 0.0f)
                        return row.duration;
            }
    sr::ClipStatus status{};
    if (sr::clip_status(uid, status) && status.clip_id == id && status.duration > 0.0f)
        return status.duration;
    return 1.0f;
}

double nice_step(double seconds_per_px) {
    static constexpr double steps[]{0.05, 0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60};
    for (double step : steps)
        if (step / seconds_per_px >= 64.0)
            return step;
    return 120.0;
}

}  // namespace

void OverlayPanel::set_dock_mode(unsigned mode) noexcept {
    if (mode > 3)
        return;
    const bool was_anim = anim_view_;
    curve_view_ = mode == 2;
    anim_view_ = mode == 3;
    if (mode < 2)
        lite_campath_timeline_ = mode == 1;
    lite_replay_dragging_ = false;
    timeline_view_id_ = nullptr;
    cancel_position_graph();
    if (was_anim && !anim_view_)
        cancel_anim_interaction();
}

bool OverlayPanel::draw_dock_modes() {
    // One pill strip for every mode (Replay, Campaths, Curves, Anim). Its right
    // edge is kDockModesEnd, so the Curves toolbar and Play cinematic start
    // after it at any resolution.
    const unsigned mode = timeline_mode();
    bool changed = false;
    for (unsigned i = 0; i < 4; ++i) {
        k::At(kModeX[i], 17);
        if (k::Tab(kModeNames[i], i == mode, kModeW[i]) && i != mode) {
            set_dock_mode(i);
            ImGui::ClearActiveID();
            changed = true;
        }
        const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        dock_mode_rects_[i] = ImVec4(low.x, low.y, high.x, high.y);
    }
    return changed;
}

void OverlayPanel::cancel_anim_interaction() noexcept {
    // No ImGui here: a device loss or a hidden overlay calls this too.
    if (anim_.drag == DragScrub)
        sr::clear_anim_scrub();
    anim_.drag = DragNone;
    anim_.drag_index = -1;
    anim_.time_editing = false;
}

void OverlayPanel::stop_anim_transport() noexcept {
    cancel_anim_interaction();
    sr::clear_anim_overrides();
}

float OverlayPanel::anim_dock_height() const noexcept {
    return std::clamp(anim_.height, 180.0f, 560.0f);
}

void OverlayPanel::draw_anim_workspace(const EditorSnapshot& state) {
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const ImVec2 o = ImGui::GetWindowPos();
    auto* dl = ImGui::GetWindowDrawList();
    const float height = anim_dock_height();
    const auto timeline = editor_scene_anim_snapshot();
    const auto scene = editor_scene_sandbox_snapshot();
    const auto clock = sr::anim_clock();
    const bool has_tracks = timeline && timeline->active();
    const float duration = timeline ? timeline->duration : anim::kDurationDefault;
    const bool loop = timeline ? timeline->loop : true;
    const bool editable = state.ready && !state.busy && state.paused && !state.playing &&
                          !state.attach_preview;
    double now = has_tracks ? clock.time : 0.0;
    if (anim_.drag == DragScrub)
        now = anim_.scrub_time;
    auto screen = [&](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
    anim_.rects[0] = ImVec4(o.x, o.y, o.x + 1120 * s, o.y + height * s);

    // Selection: the drawer's placed object (a character for poses and clips).
    const unsigned selected = sandbox_selection();
    const unsigned scene_count =
        scene ? std::min<unsigned>(scene->count, unsigned(scene_sandbox::kMaxItems)) : 0u;
    const scene_sandbox::Item* chosen =
        scene && selected < scene_count ? &scene->items[selected] : nullptr;
    const bool chosen_character = chosen && chosen->rig();

    auto send_playhead = [&](double time) {
        CameraPose p{};
        p[0] = 1;
        p[1] = std::clamp(time, 0.0, double(duration));
        d.send(EditorAction::SceneAnimTimeline, 0, &p);
    };

    // ----- Toolbar -------------------------------------------------------------
    k::BeginRegion(o, 1120);
    draw_dock_modes();
    dl->AddRectFilled(screen(312, 22), screen(313, 42), t::U32(t::border_default));
    {
        const bool playing = clock.playing;
        k::At(325, 17);
        if (k::Button(playing ? "Pause###anim-play" : "Play###anim-play", 64,
                      playing ? k::Btn::Primary : k::Btn::Secondary, !has_tracks || !editable)) {
            if (playing) {
                sr::set_anim_playing(false);
                send_playhead(clock.time);
            } else {
                sr::set_anim_playing(true);
            }
        }
        anim_.rects[1] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::At(393, 17);
        if (k::Tab("Loop###anim-loop", loop, 52) && has_tracks && editable) {
            CameraPose p{};
            p[0] = 2;
            p[1] = loop ? 0 : 1;
            d.send(EditorAction::SceneAnimTimeline, 0, &p);
        }
        anim_.rects[2] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        // Click-to-type time: "t" moves the playhead, "t / d" also sets the
        // timeline's duration.
        k::At(449, 17);
        if (anim_.time_editing) {
            if (!anim_.time_focus) {
                ImGui::SetKeyboardFocusHere();
                anim_.time_focus = true;
            }
            k::InputField("##anim-time-input", anim_.time_draft, int(sizeof(anim_.time_draft)),
                          118);
            const bool done = ImGui::IsItemDeactivated() || ImGui::IsKeyPressed(ImGuiKey_Enter);
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                anim_.time_editing = false;
            } else if (done && anim_.time_focus && !ImGui::IsItemActive()) {
                anim_.time_editing = false;
                char* end = nullptr;
                const double typed = std::strtod(anim_.time_draft, &end);
                const char* slash = std::strchr(anim_.time_draft, '/');
                if (slash) {
                    const double span = std::strtod(slash + 1, nullptr);
                    if (std::isfinite(span) && span >= anim::kDurationMin &&
                        span <= anim::kDurationMax && std::abs(span - duration) > 1e-4) {
                        CameraPose p{};
                        p[0] = 0;
                        p[1] = std::round(span * 100.0) / 100.0;
                        d.send(EditorAction::SceneAnimTimeline, 0, &p);
                    }
                }
                if (end != anim_.time_draft && std::isfinite(typed))
                    send_playhead(typed);
            }
        } else {
            char text[48];
            std::snprintf(text, sizeof(text), "%.2f / %.2f s###anim-time", now, double(duration));
            if (k::Button(text, 118, k::Btn::Field, !editable, k::Align::Left)) {
                std::snprintf(anim_.time_draft, sizeof(anim_.time_draft), "%.2f / %.2f", now,
                              double(duration));
                anim_.time_editing = true;
                anim_.time_focus = false;
            }
            k::ItemTooltip("Click to type a time; \"t / d\" also sets the duration.");
        }
        anim_.rects[3] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::At(575, 17);
        if (k::Button("+ Key Pose###anim-key-pose", 92, k::Btn::Secondary,
                      !editable || !chosen_character)) {
            CameraPose p{};
            p[0] = 0;
            p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
            d.send(EditorAction::SceneAnimPoseKey, double(selected), &p);
        }
        if (!chosen_character)
            k::ItemTooltip("Select a character in the Scene or Rig drawer first.");
        anim_.rects[4] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::At(671, 17);
        if (k::Button("+ Key Move###anim-key-move", 92, k::Btn::Secondary,
                      !editable || !chosen)) {
            CameraPose p{};
            p[0] = 0;
            p[1] = std::clamp(now, 0.0, double(anim::kDurationMax));
            d.send(EditorAction::SceneAnimMoveKey, double(selected), &p);
        }
        if (!chosen)
            k::ItemTooltip("Select a placed object in the Scene drawer first.");
        anim_.rects[5] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::At(767, 17);
        if (k::Button("+ Add Clip###anim-add-clip", 92, k::Btn::Secondary,
                      !editable || !chosen_character)) {
            const auto poses = editor_scene_rig_snapshot();
            const rig::Pose* pose = poses ? poses->find(chosen->uid) : nullptr;
            if (pose && pose->clip.active()) {
                const float speed = pose->clip.speed;
                const float length =
                    std::max(anim::kStripMinLength,
                             clip_seconds(scene.get(), chosen->uid, pose->clip.id) / speed);
                CameraPose p{};
                p[0] = 0;
                p[1] = double(pose->clip.id);
                p[2] = std::clamp(now, 0.0, double(anim::kDurationMax));
                p[3] = std::min(double(anim::kDurationMax), double(length));
                p[4] = speed;
                p[5] = (pose->clip.loop ? anim::kStripLoop : 0u) |
                       (pose->clip.in_place ? anim::kStripInPlace : 0u);
                d.send(EditorAction::SceneAnimClip, double(selected), &p);
            } else {
                // No clip yet: open Browse clips for the character; picking one
                // there sets its clip, and + Add Clip places it.
                auto& popup = d.sandbox.clip_popup;
                clip_popup_close(d);
                popup.open = true;
                popup.uid = chosen->uid;
                popup.frame = ImGui::GetFrameCount();
            }
        }
        k::ItemTooltip(chosen_character ? "Adds the character's clip at the playhead, or opens "
                                          "Browse clips when it has none."
                                        : "Select a character in the Scene or Rig drawer first.");
        anim_.rects[6] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::At(867, 17);
        const bool can_delete = editable && anim_.sel_kind != 0 && anim_.sel_index >= 0;
        if (k::Button("Delete###anim-delete", 72, k::Btn::Secondary, !can_delete) ||
            (can_delete && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
             !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false))) {
            CameraPose p{};
            const EditorAction action = anim_.sel_kind == 1   ? EditorAction::SceneAnimClip
                                        : anim_.sel_kind == 2 ? EditorAction::SceneAnimPoseKey
                                                              : EditorAction::SceneAnimMoveKey;
            p[0] = anim_.sel_kind == 1 ? 2 : 3;
            if (d.send(action, double(anim_.sel_index), &p)) {
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
                // The button greys out with nothing selected; let go of it.
                ImGui::ClearActiveID();
            }
        }
        anim_.rects[7] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        k::At(1087, 24);
        k::InfoButton("##anim-info", kAnimInfo);
        anim_.rects[8] = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                                ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
    }

    // ----- Lanes ---------------------------------------------------------------
    std::vector<Lane> lanes;
    float y = kLanesY;
    lanes.push_back({LaneCamera, 0, y, kCameraLane, "Camera", true});
    y += kCameraLane + kLaneGap * 3;
    for (unsigned i = 0; i < scene_count; ++i) {
        const auto& item = scene->items[i];
        if (!item.uid || !item.rig())
            continue;
        const char* name = item.name[0] ? item.name : "Character";
        lanes.push_back({LaneClip, item.uid, y, kClipLane, name, true});
        y += kClipLane + kLaneGap;
        lanes.push_back({LanePose, item.uid, y, kKeyLane, "Pose", false});
        y += kKeyLane + kLaneGap;
        if (timeline && timeline->has_moves(item.uid)) {
            lanes.push_back({LaneMove, item.uid, y, kKeyLane, "Move", false});
            y += kKeyLane + kLaneGap;
        }
        y += kLaneGap * 2;
    }
    for (unsigned i = 0; i < scene_count; ++i) {
        const auto& item = scene->items[i];
        if (!item.uid || item.rig() || !timeline || !timeline->has_moves(item.uid))
            continue;
        const char* name = item.name[0] ? item.name : (item.is_light ? "Light" : "Prop");
        lanes.push_back({LaneMove, item.uid, y, kKeyLane, name, true});
        y += kKeyLane + kLaneGap;
    }
    const float lanes_bottom = height - 12;
    const float content = y - kLanesY;
    const float visible = lanes_bottom - kLanesY;
    anim_.scroll = std::clamp(anim_.scroll, 0.0f, std::max(0.0f, content - visible));

    // ----- View: zoomable seconds ----------------------------------------------
    if (!anim_.fitted || anim_.fitted_duration != duration) {
        anim_.view_start = 0.0;
        anim_.view_end = duration;
        anim_.fitted = true;
        anim_.fitted_duration = duration;
    }
    const double span = std::max(0.05, anim_.view_end - anim_.view_start);
    const float track_w = kTrackEnd - kTrackX;
    auto x_of = [&](double time) {
        return kTrackX + float((time - anim_.view_start) / span) * track_w;
    };
    auto time_of = [&](float screen_x) {
        const float design = (screen_x - o.x) / s;
        return anim_.view_start + double(design - kTrackX) / track_w * span;
    };
    anim_.rects[9] = ImVec4(o.x + kTrackX * s, o.y + kRulerY * s, o.x + kTrackEnd * s,
                            o.y + (kRulerY + kRulerH) * s);
    anim_.rects[10] = ImVec4(o.x + 17 * s, o.y + kLanesY * s, o.x + kTrackEnd * s,
                             o.y + lanes_bottom * s);

    // Ruler.
    const double step = nice_step(span / track_w);
    dl->AddRectFilled(screen(kTrackX, kRulerY), screen(kTrackEnd, kRulerY + kRulerH),
                      t::U32(t::bg_field), 4 * s);
    const ImVec2 track_clip_min = screen(kTrackX, kRulerY);
    const ImVec2 track_clip_max = screen(kTrackEnd, lanes_bottom);
    dl->PushClipRect(track_clip_min, track_clip_max, true);
    for (double tick = std::floor(anim_.view_start / step) * step; tick <= anim_.view_end + 1e-9;
         tick += step) {
        const float x = x_of(tick);
        dl->AddLine(screen(x, kRulerY + kRulerH - 6), screen(x, kRulerY + kRulerH),
                    t::U32(t::text_dim), s);
        char label[24];
        std::snprintf(label, sizeof(label), step < 1.0 ? "%.2f" : "%.0f s", tick);
        k::PaintText(dl, k::Role::Small, label, screen(x + 3, kRulerY + 1), 14,
                     t::U32(t::text_muted));
        for (int minor = 1; minor < 5; ++minor) {
            const float mx = x_of(tick + step * minor / 5.0);
            dl->AddLine(screen(mx, kRulerY + kRulerH - 3), screen(mx, kRulerY + kRulerH),
                        t::U32(t::border_default), s);
        }
    }
    // The timeline's end.
    if (duration < anim_.view_end)
        dl->AddRectFilled(screen(x_of(duration), kRulerY), screen(kTrackEnd, lanes_bottom),
                          ImGui::GetColorU32(ImVec4(0, 0, 0, .18f)));
    dl->PopClipRect();

    // Lane bodies.
    const float scroll = anim_.scroll;
    auto lane_top = [&](const Lane& lane) { return lane.y - scroll; };
    dl->PushClipRect(screen(17, kLanesY), screen(kTrackEnd, lanes_bottom), true);
    for (const Lane& lane : lanes) {
        const float top = lane_top(lane);
        if (top + lane.h < kLanesY || top > lanes_bottom)
            continue;
        dl->AddRectFilled(screen(kTrackX, top), screen(kTrackEnd, top + lane.h),
                          t::U32(lane.kind == LaneCamera ? t::bg_window : t::bg_field), 3 * s);
        const bool title = lane.first || lane.kind == LaneCamera;
        if (title) {
            k::PaintText(dl, k::Role::BodyMedium, lane.label.c_str(),
                         screen(17, top + (lane.h - 16) * .5f), 16,
                         t::U32(lane.kind == LaneCamera ? t::text_muted : t::text_primary));
            if (lane.kind == LaneClip)
                k::PaintText(dl, k::Role::Small, "Clip", screen(kTrackX - 34, top + 5), 14,
                             t::U32(t::text_dim));
        } else {
            k::PaintText(dl, k::Role::Small, lane.label.c_str(),
                         screen(kTrackX - 34, top + (lane.h - 14) * .5f), 14,
                         t::U32(t::text_dim));
        }
    }
    dl->PopClipRect();

    // ----- Hit testing and gestures ---------------------------------------------
    ImGui::SetCursorScreenPos(screen(17, kRulerY));
    ImGui::InvisibleButton("##anim-tracks",
                           ImVec2((kTrackEnd - 17) * s, (lanes_bottom - kRulerY) * s),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = io.MousePos;
    const float mouse_y = (mouse.y - o.y) / s;
    const float mouse_x = (mouse.x - o.x) / s;
    const bool in_ruler = mouse_y >= kRulerY && mouse_y < kRulerY + kRulerH + 2;
    const Lane* lane_hit = nullptr;
    if (mouse_y >= kLanesY && mouse_y < lanes_bottom)
        for (const Lane& lane : lanes)
            if (mouse_y >= lane_top(lane) && mouse_y < lane_top(lane) + lane.h)
                lane_hit = &lane;
    const double px_time = span / track_w;  // seconds per design px

    // Wheel: zoom over the ruler (or with Ctrl), scroll the lanes otherwise.
    if (hovered && io.MouseWheel != 0.0f) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        if (in_ruler || io.KeyCtrl) {
            const double pivot = std::clamp(time_of(mouse.x), anim_.view_start, anim_.view_end);
            const double factor = std::pow(0.85, double(io.MouseWheel));
            const double new_span = std::clamp(span * factor, 0.25, double(anim::kDurationMax));
            const double ratio = (pivot - anim_.view_start) / span;
            anim_.view_start = std::max(0.0, pivot - ratio * new_span);
            anim_.view_end = anim_.view_start + new_span;
        } else {
            anim_.scroll = std::clamp(anim_.scroll - io.MouseWheel * 30.0f, 0.0f,
                                      std::max(0.0f, content - visible));
        }
    }

    // What lies under the pointer: a key diamond, a clip edge or body.
    int hit_kind = 0, hit_index = -1;  // 1 strip, 2 pose key, 3 move key
    int hit_edge = 0;                  // -1 left, 1 right (strips)
    if (timeline && lane_hit && mouse_x >= kTrackX - kDiamond && mouse_x <= kTrackEnd) {
        if (lane_hit->kind == LanePose || lane_hit->kind == LaneMove) {
            const bool poses = lane_hit->kind == LanePose;
            const std::size_t count = poses ? timeline->poses.size() : timeline->moves.size();
            float best = kDiamond + 2;
            for (std::size_t i = 0; i < count; ++i) {
                const std::uint32_t uid = poses ? timeline->poses[i].uid : timeline->moves[i].uid;
                if (uid != lane_hit->uid)
                    continue;
                const float time = poses ? timeline->poses[i].time : timeline->moves[i].time;
                const float distance = std::abs(x_of(time) - mouse_x);
                if (distance <= best) {
                    best = distance;
                    hit_kind = poses ? 2 : 3;
                    hit_index = int(i);
                }
            }
        } else if (lane_hit->kind == LaneClip) {
            for (std::size_t i = 0; i < timeline->strips.size(); ++i) {
                const auto& strip = timeline->strips[i];
                if (strip.uid != lane_hit->uid)
                    continue;
                const float x0 = x_of(strip.start), x1 = x_of(strip.end());
                if (mouse_x < x0 - 2 || mouse_x > x1 + 2)
                    continue;
                hit_kind = 1;
                hit_index = int(i);
                hit_edge = mouse_x - x0 <= kEdgeGrab ? -1 : x1 - mouse_x <= kEdgeGrab ? 1 : 0;
            }
        }
    }
    if (hovered && anim_.drag == DragNone && hit_kind == 1 && hit_edge != 0)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    const bool gestures = editable && has_tracks;
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && anim_.drag == DragNone &&
        editable) {
        anim_.press_x = mouse_x;
        anim_.moved = false;
        if (hit_kind == 1 && gestures) {
            anim_.sel_kind = 1;
            anim_.sel_index = hit_index;
            anim_.drag = hit_edge < 0 ? DragStripLeft : hit_edge > 0 ? DragStripRight : DragStripMove;
            anim_.drag_index = hit_index;
            anim_.draft_strip = timeline->strips[std::size_t(hit_index)];
            anim_.origin_strip = anim_.draft_strip;
        } else if ((hit_kind == 2 || hit_kind == 3) && gestures) {
            anim_.sel_kind = hit_kind;
            anim_.sel_index = hit_index;
            anim_.drag = hit_kind == 2 ? DragPoseKey : DragMoveKey;
            anim_.drag_index = hit_index;
            anim_.origin_time = hit_kind == 2 ? timeline->poses[std::size_t(hit_index)].time
                                              : timeline->moves[std::size_t(hit_index)].time;
            anim_.draft_time = anim_.origin_time;
        } else if (has_tracks && (in_ruler || lane_hit)) {
            // The ruler, or empty lane space, moves the playhead.
            if (!lane_hit || lane_hit->kind == LaneCamera || hit_kind == 0) {
                if (lane_hit && !in_ruler)
                    anim_.sel_kind = 0, anim_.sel_index = -1;
                anim_.drag = DragScrub;
                anim_.scrub_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
                sr::set_anim_scrub(anim_.scrub_time);
            }
        }
    }
    if (anim_.drag != DragNone && anim_.drag != DragResize) {
        const bool held = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const float dx = mouse_x - anim_.press_x;
        anim_.moved |= std::abs(dx) >= 3.0f;
        const double delta = double(dx) * px_time;
        auto snap = [&](double time) {
            return io.KeyAlt ? time : std::round(time * 100.0) / 100.0;
        };
        switch (anim_.drag) {
        case DragScrub:
            anim_.scrub_time = std::clamp(time_of(mouse.x), 0.0, double(duration));
            sr::set_anim_scrub(anim_.scrub_time);
            if (!held) {
                // The release commits the playhead once (no Undo step).
                sr::clear_anim_scrub();
                send_playhead(anim_.scrub_time);
                anim_.drag = DragNone;
            }
            break;
        case DragStripMove:
        case DragStripLeft:
        case DragStripRight: {
            anim::Strip draft = anim_.origin_strip;
            if (anim_.drag == DragStripMove) {
                draft.start = float(std::clamp(snap(draft.start + delta), 0.0,
                                               double(anim::kDurationMax) - draft.length));
            } else if (anim_.drag == DragStripLeft) {
                const double end = double(draft.end());
                const double start = std::clamp(snap(draft.start + delta), 0.0,
                                                end - double(anim::kStripMinLength));
                const double trim = double(draft.trim_in) + (start - draft.start) * draft.speed;
                if (trim >= 0.0) {
                    draft.trim_in = float(trim);
                    draft.start = float(start);
                    draft.length = float(end - start);
                }
            } else {
                draft.length = float(std::clamp(snap(double(draft.length) + delta),
                                                double(anim::kStripMinLength),
                                                double(anim::kDurationMax) - draft.start));
            }
            anim_.draft_strip = draft;
            if (!held) {
                if (anim_.moved && anim_.drag_index >= 0) {
                    CameraPose p{};
                    p[0] = 1;
                    p[1] = draft.start;
                    p[2] = draft.length;
                    p[3] = draft.trim_in;
                    p[4] = draft.speed;
                    p[5] = (draft.loop ? anim::kStripLoop : 0u) |
                           (draft.in_place ? anim::kStripInPlace : 0u);
                    d.send(EditorAction::SceneAnimClip, double(anim_.drag_index), &p);
                }
                anim_.drag = DragNone;
            }
            break;
        }
        case DragPoseKey:
        case DragMoveKey: {
            anim_.draft_time = float(std::clamp(snap(anim_.origin_time + delta), 0.0,
                                                double(anim::kDurationMax)));
            if (!held) {
                const EditorAction action = anim_.drag == DragPoseKey
                                                ? EditorAction::SceneAnimPoseKey
                                                : EditorAction::SceneAnimMoveKey;
                if (anim_.moved) {
                    CameraPose p{};
                    p[0] = 1;
                    p[1] = anim_.draft_time;
                    d.send(action, double(anim_.drag_index), &p);
                } else {
                    // A click selects the key and jumps the playhead to it.
                    send_playhead(anim_.origin_time);
                }
                anim_.drag = DragNone;
            }
            break;
        }
        default:
            break;
        }
    }
    // Right click: easing for a key, loop / in place for a strip.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && gestures && hit_kind) {
        anim_.sel_kind = hit_kind;
        anim_.sel_index = hit_index;
        anim_.menu_kind = hit_kind;
        anim_.menu_index = hit_index;
        ImGui::OpenPopup("##anim-menu");
    }
    if (ImGui::BeginPopup("##anim-menu")) {
        const bool strip_menu = anim_.menu_kind == 1 && timeline &&
                                anim_.menu_index < int(timeline->strips.size());
        const bool key_menu =
            (anim_.menu_kind == 2 || anim_.menu_kind == 3) && timeline &&
            anim_.menu_index < int(anim_.menu_kind == 2 ? timeline->poses.size()
                                                         : timeline->moves.size());
        const EditorAction key_action = anim_.menu_kind == 2 ? EditorAction::SceneAnimPoseKey
                                                             : EditorAction::SceneAnimMoveKey;
        if (key_menu) {
            const anim::Easing current =
                anim_.menu_kind == 2 ? timeline->poses[std::size_t(anim_.menu_index)].easing
                                     : timeline->moves[std::size_t(anim_.menu_index)].easing;
            static constexpr anim::Easing order[]{anim::Easing::Smooth, anim::Easing::Linear,
                                                  anim::Easing::Step};
            for (anim::Easing easing : order)
                if (ImGui::MenuItem(anim::kEasingLabels[std::size_t(easing)], nullptr,
                                    current == easing)) {
                    CameraPose p{};
                    p[0] = 2;
                    p[1] = double(easing);
                    d.send(key_action, double(anim_.menu_index), &p);
                }
            ImGui::Separator();
            if (ImGui::MenuItem("Delete")) {
                CameraPose p{};
                p[0] = 3;
                d.send(key_action, double(anim_.menu_index), &p);
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
            }
        } else if (strip_menu) {
            const auto& strip = timeline->strips[std::size_t(anim_.menu_index)];
            auto edit = [&](bool clip_loop, bool in_place) {
                CameraPose p{};
                p[0] = 1;
                p[1] = strip.start;
                p[2] = strip.length;
                p[3] = strip.trim_in;
                p[4] = strip.speed;
                p[5] = (clip_loop ? anim::kStripLoop : 0u) | (in_place ? anim::kStripInPlace : 0u);
                d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
            };
            if (ImGui::MenuItem("Loop clip", nullptr, strip.loop))
                edit(!strip.loop, strip.in_place);
            if (ImGui::MenuItem("In place", nullptr, strip.in_place))
                edit(strip.loop, !strip.in_place);
            ImGui::Separator();
            if (ImGui::MenuItem("Delete")) {
                CameraPose p{};
                p[0] = 2;
                d.send(EditorAction::SceneAnimClip, double(anim_.menu_index), &p);
                anim_.sel_kind = 0;
                anim_.sel_index = -1;
            }
        } else {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (timeline) {
        // A selection the publication no longer holds goes away.
        const std::size_t limit = anim_.sel_kind == 1   ? timeline->strips.size()
                                  : anim_.sel_kind == 2 ? timeline->poses.size()
                                  : anim_.sel_kind == 3 ? timeline->moves.size()
                                                        : 0;
        if (anim_.sel_index >= int(limit))
            anim_.sel_kind = 0, anim_.sel_index = -1;
    }

    // ----- Paint tracks ---------------------------------------------------------
    dl->PushClipRect(screen(kTrackX, kLanesY), screen(kTrackEnd, lanes_bottom), true);
    const ImU32 accent = t::U32(t::accent_default);
    // The camera lane: the campath's camera times and the shot's extent.
    if (const auto graph = visualization_snapshot()) {
        const Lane& camera = lanes.front();
        const float top = lane_top(camera);
        if (state.duration > 0) {
            const float x1 = x_of(state.duration);
            dl->AddRectFilled(screen(x_of(0), top + 7), screen(x1, top + 11),
                              t::U32(t::border_default), 2 * s);
        }
        for (const auto& key : graph->graph_keys()) {
            const float x = x_of(key.time);
            dl->AddLine(screen(x, top + 3), screen(x, top + camera.h - 3), t::U32(t::text_muted),
                        1.5f * s);
        }
    }
    if (timeline) {
        // Clip bars, with the crossfade ramp where two overlap.
        for (std::size_t i = 0; i < timeline->strips.size(); ++i) {
            anim::Strip strip = timeline->strips[i];
            const bool dragging = (anim_.drag == DragStripMove || anim_.drag == DragStripLeft ||
                                   anim_.drag == DragStripRight) &&
                                  anim_.drag_index == int(i);
            if (dragging)
                strip = anim_.draft_strip;
            const Lane* lane = nullptr;
            for (const Lane& candidate : lanes)
                if (candidate.kind == LaneClip && candidate.uid == strip.uid)
                    lane = &candidate;
            if (!lane)
                continue;
            const float top = lane_top(*lane) + 2, bottom = lane_top(*lane) + lane->h - 2;
            const float x0 = x_of(strip.start), x1 = x_of(strip.end());
            const bool chosen_strip = anim_.sel_kind == 1 && anim_.sel_index == int(i);
            ImVec4 fill = t::accent_default;
            fill.w = chosen_strip ? .55f : .32f;
            dl->AddRectFilled(screen(x0, top), screen(x1, bottom), t::U32(fill), 4 * s);
            dl->AddRect(screen(x0, top), screen(x1, bottom),
                        chosen_strip ? t::U32(t::text_primary) : accent, 4 * s, 0,
                        chosen_strip ? 1.5f * s : s);
            // Trim grips.
            dl->AddRectFilled(screen(x0 + 1, top + 5), screen(x0 + 3, bottom - 5),
                              t::U32(t::text_primary));
            dl->AddRectFilled(screen(x1 - 3, top + 5), screen(x1 - 1, bottom - 5),
                              t::U32(t::text_primary));
        }
        const auto pairs = anim::overlaps(*timeline);
        for (const auto& overlap : pairs) {
            const auto& a = timeline->strips[overlap.a];
            const Lane* lane = nullptr;
            for (const Lane& candidate : lanes)
                if (candidate.kind == LaneClip && candidate.uid == a.uid)
                    lane = &candidate;
            if (!lane)
                continue;
            const float top = lane_top(*lane) + 2, bottom = lane_top(*lane) + lane->h - 2;
            const float x0 = x_of(overlap.start), x1 = x_of(overlap.end);
            // A soft ramp: the incoming clip's weight rises across the overlap.
            const ImU32 clear = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.0f));
            const ImU32 soft = ImGui::GetColorU32(ImVec4(1, 1, 1, 0.18f));
            dl->AddRectFilledMultiColor(screen(x0, top), screen(x1, bottom), clear, soft, soft,
                                        clear);
            dl->AddLine(screen(x0, bottom - 1), screen(x1, top + 1), t::U32(t::text_primary),
                        1.25f * s);
        }
        // Clip names, after any fade-in ramp so the ramp never crosses them.
        for (std::size_t i = 0; i < timeline->strips.size(); ++i) {
            anim::Strip strip = timeline->strips[i];
            if ((anim_.drag == DragStripMove || anim_.drag == DragStripLeft ||
                 anim_.drag == DragStripRight) &&
                anim_.drag_index == int(i))
                strip = anim_.draft_strip;
            const Lane* lane = nullptr;
            for (const Lane& candidate : lanes)
                if (candidate.kind == LaneClip && candidate.uid == strip.uid)
                    lane = &candidate;
            if (!lane)
                continue;
            const float top = lane_top(*lane) + 2, bottom = lane_top(*lane) + lane->h - 2;
            float x0 = std::max(x_of(strip.start), kTrackX);
            for (const auto& overlap : pairs)
                if (overlap.b == i)
                    x0 = std::max(x0, x_of(overlap.end));
            const float x1 = x_of(strip.end()) - 4;
            if (x1 - x0 < 24)
                continue;
            const std::string name = clip_label(scene.get(), strip.uid, strip.clip_id);
            dl->PushClipRect(screen(x0, top), screen(x1, bottom), true);
            k::PaintText(dl, k::Role::Small, name.c_str(), screen(x0 + 6, top + 3), 14,
                         t::U32(t::text_primary));
            dl->PopClipRect();
        }
        // Diamonds: pose keys and move keys (a key at 0 s shows whole).
        dl->PushClipRect(screen(kTrackX - kDiamond - 1, kLanesY), screen(kTrackEnd + kDiamond + 1, lanes_bottom),
                         false);
        auto diamond = [&](float x, float cy, bool chosen_key, anim::Easing easing) {
            const ImVec2 c = screen(x, cy);
            const float r = kDiamond * s;
            const ImVec2 pts[4]{ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                                ImVec2(c.x - r, c.y)};
            const ImU32 fill = chosen_key ? t::U32(t::text_primary) : accent;
            if (easing == anim::Easing::Step) {
                dl->AddRectFilled(ImVec2(c.x - r * .8f, c.y - r * .8f),
                                  ImVec2(c.x + r * .8f, c.y + r * .8f), fill, s);
            } else {
                dl->AddConvexPolyFilled(pts, 4, fill);
                if (easing == anim::Easing::Linear)
                    dl->AddPolyline(pts, 4, t::U32(t::bg_window), ImDrawFlags_Closed, s);
            }
        };
        for (std::size_t i = 0; i < timeline->poses.size(); ++i) {
            const auto& key = timeline->poses[i];
            for (const Lane& lane : lanes)
                if (lane.kind == LanePose && lane.uid == key.uid) {
                    const bool dragging = anim_.drag == DragPoseKey && anim_.drag_index == int(i);
                    diamond(x_of(dragging ? anim_.draft_time : key.time),
                            lane_top(lane) + lane.h * .5f,
                            anim_.sel_kind == 2 && anim_.sel_index == int(i), key.easing);
                }
        }
        for (std::size_t i = 0; i < timeline->moves.size(); ++i) {
            const auto& key = timeline->moves[i];
            for (const Lane& lane : lanes)
                if (lane.kind == LaneMove && lane.uid == key.uid) {
                    const bool dragging = anim_.drag == DragMoveKey && anim_.drag_index == int(i);
                    diamond(x_of(dragging ? anim_.draft_time : key.time),
                            lane_top(lane) + lane.h * .5f,
                            anim_.sel_kind == 3 && anim_.sel_index == int(i), key.easing);
                }
        }
        dl->PopClipRect();
    }
    dl->PopClipRect();
    if (!has_tracks) {
        const char* hint = scene_count
                               ? "Select a character, then + Key Pose, + Key Move or + Add Clip."
                               : "Place a character or a prop in the Scene drawer to animate it.";
        k::PaintText(dl, k::Role::Body, hint, screen(kTrackX + 12, kLanesY + kCameraLane + 14),
                     16, t::U32(t::text_dim));
    }
    // Playhead: a crisp accent line through the ruler and every lane.
    {
        const float x = x_of(now);
        if (x >= kTrackX - 1 && x <= kTrackEnd + 1) {
            const ImVec2 top = screen(x, kRulerY), bottom = screen(x, lanes_bottom);
            dl->AddLine(ImVec2(std::round(top.x) + .5f, top.y),
                        ImVec2(std::round(bottom.x) + .5f, bottom.y), accent, 1.5f * s);
            const ImVec2 head(std::round(top.x) + .5f, top.y);
            dl->AddTriangleFilled(ImVec2(head.x - 5 * s, head.y), ImVec2(head.x + 5 * s, head.y),
                                  ImVec2(head.x, head.y + 7 * s), accent);
        }
        anim_.playhead_x = o.x + x * s;
    }
    // The dock's top edge resizes it (180 .. 560 px).
    {
        const ImVec2 grip_min(o.x + 60 * s, o.y), grip_max(o.x + 1060 * s, o.y + 5 * s);
        ImGui::SetCursorScreenPos(grip_min);
        ImGui::InvisibleButton("##anim-resize", ImVec2(grip_max.x - grip_min.x, grip_max.y - grip_min.y));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive())
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive() && io.MouseDelta.y != 0.0f)
            anim_.height = std::clamp(anim_.height - io.MouseDelta.y / s, 180.0f, 560.0f);
    }
    k::EndRegion();
}

}  // namespace dolly
