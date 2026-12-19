// Camera-preview PiP monitor (B-16): Kara's floating, draggable and resizable
// preview window. It picks the preview camera (the cut-assembled Master Shot,
// one camera of a multi-camera shot or one saved key), publishes what the
// next Present should capture (OverlayPanel::pip_request), shows the captured
// texture with the shot's aspect matte and optional guides, and turns an RMB
// aim drag or the wheel over the image into one PipCameraEdit (245) by the
// filmmaker rule (camera_pip::resolve_pip_edit). Jump puts the main viewport
// on the preview camera; Swap returns it.
//
// The window never captures anything itself: dolly_overlay_win.cpp runs the
// burst machine and scheduler on the Present thread from pip_request().

#include "dolly_overlay_panel.hpp"
#include "dolly_camera_cuts.hpp"
#include "dolly_camera_pip.hpp"
#include "dolly_camera_pip_runtime.hpp"
#include "dolly_cinema.hpp"
#include "dolly_collab_wire.hpp"
#include "dolly_fx_filter_wire.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_shot_timing.hpp"
#include "dolly_stage_fx.hpp"
#include "dolly_studio_kit.hpp"
#include "dolly_video.hpp"
#include "dolly_visualization_runtime.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace dolly {
namespace {

namespace pip = camera_pip;

// A wheel burst ends (and commits one Undo step) this long after its last notch.
constexpr double kWheelCommitSeconds = 0.25;
// The optimistic offset waits this long for the viewer packet to reflect an edit.
constexpr double kAwaitSeconds = 0.5;
// A Jump waits this long for the manual camera to come up.
constexpr double kJumpPendingSeconds = 1.0;

// The camera a key list belongs to and its authored key times / Attach flags.
struct KeyList {
    std::vector<double> times;
    std::vector<std::uint32_t> sources;
    bool sources_known = false;
};

void collect_keys(const VisualizationPath& path, std::uint32_t cam, std::uint32_t active,
                  KeyList& out) {
    out.times.clear();
    out.sources.clear();
    out.sources_known = false;
    if (cam == active) {
        for (const auto& key : path.graph_keys()) {
            out.times.push_back(key.time);
            out.sources.push_back(key.source);
        }
        out.sources_known = true;
    } else {
        out.times = path.camera_track_key_times(cam);
        // ABI 6 carries the other cameras' key sources too, so an Attach key
        // of Cam B..H is refused up front like the edited camera's.
        const auto& sources = path.camera_track_key_sources(cam);
        if (sources.size() == out.times.size() && !sources.empty()) {
            out.sources = sources;
            out.sources_known = true;
        }
    }
}

// FNV-1a over the shot's cinematography (Look-At, Shake, Rack Focus).
std::uint64_t cinema_fingerprint(bool have, const cinema::Settings& c) noexcept {
    pip::Fingerprint print;
    print.add(std::uint64_t(have));
    if (!have)
        return print.value();
    print.add(std::uint64_t(c.look_at_uid)).add(std::uint64_t(c.look_at_anchor))
        .add(c.look_at_weight);
    for (double v : c.look_at_offset)
        print.add(v);
    print.add(std::uint64_t(c.focus_uid)).add(std::uint64_t(c.focus_anchor)).add(c.focus_offset)
        .add(c.focus_smoothing);
    print.add(std::uint64_t(c.shake)).add(c.shake_intensity).add(c.shake_speed)
        .add(std::uint64_t(c.shake_seed)).add(std::uint64_t(c.shake_key_count));
    for (std::uint32_t i = 0; i < c.shake_key_count && i < c.shake_keys.size(); ++i) {
        const auto& key = c.shake_keys[i];
        print.add(key.time).add(key.intensity).add(key.speed);
    }
    return print.value();
}

// FNV-1a over the EditorSnapshot fields that change the rendered look.
std::uint64_t look_fingerprint(const EditorSnapshot& state) noexcept {
    pip::Fingerprint print;
    print.add(std::uint64_t(state.scene_appearance_flags)).add(state.exposure_pin)
        .add(std::uint64_t(state.debug_view))
        .add(std::uint64_t(state.citadel_dof_available) | std::uint64_t(state.citadel_dof_enabled) << 1)
        .add(state.citadel_dof_sensor).add(state.citadel_dof_focus)
        .add(std::uint64_t(state.confetti_enabled) |
             std::uint64_t(state.confetti_despawn_on_ground) << 1)
        .add(state.confetti_spawn_height).add(std::uint64_t(std::int64_t(state.confetti_preset)))
        .add(state.confetti_intensity);
    return print.value();
}

bool editable(pip::PipEditStatus status) noexcept {
    return status == pip::PipEditStatus::EditKey || status == pip::PipEditStatus::InsertKey;
}

// The matte's active frame inside an image rect (`preset` 0: the full image).
ImVec4 matte_frame(ImVec4 image, std::uint32_t preset) noexcept {
    if (!preset)
        return image;
    const auto frame = cinema::matte_rect(image.z - image.x, image.w - image.y, preset);
    if (!(frame.x1 > frame.x0 && frame.y1 > frame.y0))
        return image;
    return ImVec4(image.x + frame.x0, image.y + frame.y0, image.x + frame.x1, image.y + frame.y1);
}

} // namespace

void OverlayPanel::set_pip_open(bool open) noexcept {
    if (pip_.open == open)
        return;
    if (!open)
        cancel_pip_interaction();
    pip_.open = open;
    pip_.texture = 0;
    pip_.texture_w = pip_.texture_h = 0;
    pip_.burst_state = 0;
    pip_.refresh_requested = open;
    pip_.request = PipFrameRequest{};
    pip_.request.open = open;
    pip::set_open(open);
}

void OverlayPanel::cancel_pip_interaction() noexcept {
    pip_.aim_active = false;
    pip_.window_drag = pip_.resize_drag = false;
    pip_.live_dpitch = pip_.live_dyaw = 0;
    pip_.live_zoom = 1;
    pip_.wheel_active = false;
    pip_.wheel_last = -1;
    pip_.wheel_token = 0;
    if (pip_.menu_open) {
        pip_.menu_open = false;
        if (ImGui::GetCurrentContext())
            ImGui::ClosePopupsExceptModals();
    }
}

bool OverlayPanel::pip_preview_offset(CameraPose& pose) const noexcept {
    if (!pip_.open)
        return false;
    const double dpitch = pip_.live_dpitch + pip_.sent_dpitch;
    const double dyaw = pip_.live_dyaw + pip_.sent_dyaw;
    const double zoom = pip_.live_zoom * pip_.sent_zoom;
    if (dpitch == 0 && dyaw == 0 && zoom == 1)
        return false;
    pip::apply_drag_offset(pose, dpitch, dyaw, zoom);
    return true;
}

void OverlayPanel::draw_camera_pip(const EditorSnapshot& state) {
    auto& request = pip_.request;
    const int frame = ImGui::GetFrameCount();
    request = PipFrameRequest{};
    request.frame = frame;
    request.open = pip_.open;
    pip_.rect = pip_.image_rect = ImVec4();
    for (auto& control : pip_.controls)
        control = ImVec4();
    if (!pip_.open) {
        cancel_pip_interaction();
        if (rail_design_)
            rail_design_->pip_shown = false;
        return;
    }
    auto& io = ImGui::GetIO();
    const double now = ImGui::GetTime();
    // The PiP draws after draw_rail has returned, so it opens its own Kara kit
    // scope: k::TextWidth / k::PaintText read the active kit's fonts and scale
    // and would dereference a null kit without one. Rail layout scale, like
    // every other Kara surface; panel_scale is restored on every return.
    const float s = rail_layout_scale(io.DisplaySize, rail_display_dpi_);
    struct PanelScaleRestore {
        float& scale;
        const float previous;
        ~PanelScaleRestore() { scale = previous; }
    } restore_scale{panel_scale, panel_scale};
    panel_scale = s;
    if (!rail_design_)
        rail_design_ = std::make_shared<RailDesignState>();
    k::Scope kit_scope(rail_design_->kit);
    k::SetFonts(rail_font_, rail_medium_, rail_small_, rail_chip_, rail_heading_, rail_font_dpi_,
                rail_label_, rail_font_px_);
    k::SetScale(s);
    const ImVec2 display = io.DisplaySize;
    if (display.x < 64 || display.y < 64)
        return;
    const auto path = visualization_snapshot();
    const auto cuts = editor_camera_cuts_snapshot();
    const auto timing = editor_shot_timing_snapshot();
    const auto collab = editor_collab_snapshot();
    const bool view_only = collab && collab->view_only();
    const auto timeline = editor_scene_anim_snapshot();
    double clock = state.playhead;
    {
        // The shot clock the Anim dock, Camera Lock and the 3D frustum share
        // while the Anim timeline drives the shot, else the Replay playhead.
        const auto anim = scene_sandbox_runtime::anim_clock();
        pip::PipClockInputs in{};
        in.scrubbing = anim_.drag == 1; // the Anim dock's playhead scrub
        in.scrub_time = anim_.scrub_time;
        in.anim_running = anim.running;
        in.anim_time = anim.time;
        in.timeline_drives = state.stage || timeline_mode() == 3;
        in.has_timeline = timeline != nullptr;
        in.timeline_playhead = timeline ? double(timeline->playhead) : 0.0;
        in.replay_playhead = state.playhead;
        clock = pip::select_pip_clock(in);
    }

    // A new viewer session (another shot) starts the PiP fresh.
    const std::uint64_t session = path ? path->session_id() : 0;
    if (session != pip_.session) {
        pip_.session = session;
        cancel_pip_interaction();
        pip_.sent_dpitch = pip_.sent_dyaw = 0;
        pip_.sent_zoom = 1;
        pip_.awaiting = false;
        pip_.jumped = false;
        pip_.jump_pending = false;
        pip_.kind = pip::PipSourceKind::Master;
        pip_.source_id = 0;
        pip_.refresh_requested = true;
    }
    // The sent edit is visible once the viewer packet changes (or times out).
    const std::uint32_t revision = path ? path->project_revision() : 0;
    if (pip_.awaiting && (revision != pip_.await_revision || now > pip_.await_until)) {
        pip_.awaiting = false;
        pip_.sent_dpitch = pip_.sent_dyaw = 0;
        pip_.sent_zoom = 1;
    }
    // A pending wheel burst is discarded (never committed) whenever the shot
    // changed under it (Undo, another edit), the playhead moved or the
    // preview source changed: its framing delta is for a stale key.
    if (pip_.wheel_active &&
        (revision != pip_.wheel_revision || !(std::abs(clock - pip_.wheel_clock) < 1e-6) ||
         pip_.wheel_kind != pip_.kind || pip_.wheel_source != pip_.source_id)) {
        pip_.wheel_active = false;
        pip_.live_zoom = 1;
        pip_.wheel_last = -1;
    }

    // ---- the preview camera ----
    const std::uint32_t active =
        cuts ? cuts->active : path ? path->active_camera_id() : 0u;
    CameraPose pose{};
    double lens = 0.0;
    double edit_time = clock;
    std::uint32_t edit_cam = active;
    bool have = false;
    if (path && path->camera_count()) {
        switch (pip_.kind) {
        case pip::PipSourceKind::Master:
            // The Master preview is the delivered shot: the Anim dock's
            // edited-camera solo never applies to it.
            if (pip::pip_master_uses_cuts(path->has_master(), cuts && !cuts->cuts.empty())) {
                have = path->evaluate_master(clock, pose, &lens);
                edit_cam = camera_cuts::playback_camera(*cuts, clock, false);
                // A cut strip replays its camera from that camera's first key.
                const int cut = cuts->cut_at(clock);
                if (cut >= 0) {
                    double first = 0.0;
                    if (edit_cam == active) {
                        if (!path->graph_keys().empty())
                            first = path->graph_keys().front().time;
                    } else if (!path->camera_track_key_times(edit_cam).empty()) {
                        first = path->camera_track_key_times(edit_cam).front();
                    }
                    edit_time = clock + first - double(cuts->cuts[std::size_t(cut)].start);
                }
            } else {
                have = path->evaluate_pose(clock, pose, &lens);
            }
            break;
        case pip::PipSourceKind::CameraTrack:
            edit_cam = pip_.source_id;
            if (edit_cam == active)
                have = path->evaluate_pose(clock, pose, &lens);
            else if (path->has_camera_track(edit_cam))
                have = path->evaluate_camera_track(edit_cam, clock, pose, &lens);
            break;
        case pip::PipSourceKind::Keyframe:
            if (pip_.source_id < path->graph_keys().size()) {
                edit_time = path->graph_keys()[pip_.source_id].time;
                have = path->evaluate_pose(edit_time, pose, &lens);
            }
            break;
        }
    }
    if (!have && pip_.kind != pip::PipSourceKind::Master) {
        // The chosen camera or key went away: fall back to the Master Shot.
        pip_.kind = pip::PipSourceKind::Master;
        pip_.source_id = 0;
    }

    // ---- the filmmaker edit rule ----
    static KeyList keys;
    pip::PipEditContext context{};
    context.kind = pip_.kind;
    context.source_id = pip_.source_id;
    context.cam_id = edit_cam;
    context.time = edit_time;
    context.view_only = view_only;
    if (path && have) {
        collect_keys(*path, edit_cam, active, keys);
        context.key_times = keys.times.empty() ? nullptr : keys.times.data();
        context.key_count = keys.times.size();
        context.key_sources = keys.sources_known && !keys.sources.empty() ? keys.sources.data()
                                                                          : nullptr;
    }
    if (pip_.kind == pip::PipSourceKind::Master && cuts && timing &&
        timing->cut_count == cuts->cuts.size()) {
        const int cut = cuts->cut_at(clock);
        if (cut >= 0) {
            const double start = double(cuts->cuts[std::size_t(cut)].start);
            const double blend = double(timing->blends[std::size_t(cut)].effective);
            context.in_cut_blend = blend > 0 && clock >= start - 1e-6 && clock < start + blend;
        }
    }
    const auto resolution = have ? pip::resolve_pip_edit(context) : pip::PipEditResolution{};
    if (!pip_.aim_active && !pip_.wheel_active)
        pip_.edit = resolution;
    pip_.status = pip_.edit.status;

    // ---- the lens ----
    double pinned_fov = state.horizontal_fov, pinned_aspect = 0;
    bool aspect_channel = false;
    if (!pip::lens_basis(pinned_fov, pinned_aspect, aspect_channel))
        pinned_fov = state.horizontal_fov > 1 ? state.horizontal_fov : 90.0;
    CameraPose shown = pose;
    pip_preview_offset(shown);
    const double fov = pip::pip_horizontal_fov(shown, lens, pinned_fov, pinned_aspect,
                                               aspect_channel);

    // ---- suspend conditions ----
    // Every condition under which the view callback would refuse the PiP
    // camera (bridge_win.cpp panel_view / Collab Follow) suspends here, so
    // Present never arms a burst that cannot render.
    const bool recording = editor_recording_locks_cameras(editor_recording_status().state);
    pip::PipSuspendInputs suspend{};
    suspend.playing = state.playing;
    suspend.busy = state.busy;
    suspend.ready = state.ready;
    suspend.recording = recording;
    suspend.bone_picker = state.bone_picker;
    suspend.object_picker = state.object_picker;
    suspend.panel_owner = state.owner == EditorOwner::Panel;
    suspend.focused = state.focused;
    suspend.paused = state.paused;
    suspend.stage = state.stage;
    suspend.attach_preview = state.attach_preview;
    suspend.manual_active = state.manual_active;
    suspend.collab_following = collab && collab->connected() && collab->following();
    const bool suspended = pip::pip_suspended(suspend);
    // Jump brings up the manual camera itself when !state.manual_active, so it
    // stays enabled whenever the only missing condition is manual_active.
    auto jump_suspend = suspend;
    jump_suspend.manual_active = true;
    const bool jump_blocked = pip::pip_suspended(jump_suspend);
    if (suspended)
        cancel_pip_interaction();
    // Playback and recording hide the floating window (the frame is the
    // delivered shot then); it comes back when they end.
    if (state.playing || recording) {
        pip_.jump_pending = false;
        return;
    }

    // ---- the window ----
    const float view_aspect = state.view_width && state.view_height
                                  ? float(state.view_width) / float(state.view_height)
                                  : display.x / display.y;
    const bool studio = studio_layout_active(state);
    if (!pip_.placed) {
        pip::Rect avoid{};
        if (studio) {
            const ImVec4 inspector = studio_rect(2);
            avoid = {inspector.x, inspector.y, inspector.z, inspector.w};
        }
        const auto placed = pip::default_window(display.x, display.y, s, view_aspect, studio, avoid);
        pip_.x = placed.x0;
        pip_.y = placed.y0;
        pip_.width = placed.width();
        pip_.placed = true;
    }
    pip_.width = pip::clamp_window_width(pip_.width, display.x, s);
    float height = pip::window_height(pip_.width, view_aspect, s);
    const float top_guard = 8.0f * s, bottom_guard = 8.0f * s;
    pip::clamp_window(pip_.x, pip_.y, pip_.width, height, display.x, display.y, s, top_guard,
                      bottom_guard);
    const ImVec2 a(std::round(pip_.x), std::round(pip_.y));
    const ImVec2 b(a.x + std::round(pip_.width), a.y + std::round(height));
    pip_.rect = ImVec4(a.x, a.y, b.x, b.y);
    const ImVec2 image_a = a;
    const ImVec2 image_b = b;
    pip_.image_rect = ImVec4(image_a.x, image_a.y, image_b.x, image_b.y);

    // Kara window.PIP: it opens on the 'fade' token (T 0.16 s), from transparent and
    // 0.97 of its size about its top-right corner.
    auto& fade = rail_design_->pip_fade;
    if (!rail_design_->pip_shown) {
        rail_design_->pip_shown = true;
        fade.snap(reduced_motion_ ? 1.f : 0.f);
    }
    fade.set(1.f);
    fade.step(io.DeltaTime, 39.27f, reduced_motion_, true, 0.001f, 0.01f);
    const float appear = std::clamp(fade.value, 0.f, 1.f);
    // RMB-hold see-through fades PiP to 0.30; 3D drag keeps PiP solid (1.0).
    const float pip_alpha = (rail_design_ ? rail_design_->see_through_alpha : 1.0f) * appear;
    SmallWindows small_windows;
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(b.x - a.x, b.y - a.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * pip_alpha);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    const bool visible = ImGui::Begin("##dolly_camera_pip", nullptr, flags);
    ImGui::PopStyleVar(3);
    if (!visible) {
        ImGui::End();
        return;
    }
    auto* dl = ImGui::GetWindowDrawList();
    const int appear_v0 = dl->VtxBuffer.Size;
    const float radius = 4.0f * s;
    // Kara 12-18 raw picture viewport: #0E0E0E fill, soft lift shadow, 4 px radius,
    // 1 px inside #29292D rim drawn over the image so there is no chrome frame.
    k::DropShadow(dl, ImRect(a, b), 4.0f, ImVec4(0, 0, 0, 0.45f), 32.0f, 12.0f);
    dl->AddRectFilled(a, b, t::U32(t::bg_field), radius);

    // ---- the image ----
    const ImVec2 image_size(std::max(1.0f, image_b.x - image_a.x), std::max(1.0f, image_b.y - image_a.y));
    const bool has_image = pip_.texture && pip_.texture_w && pip_.texture_h;
    if (has_image) {
        const ImU32 tint_ink = suspended ? IM_COL32(150, 150, 150, 255) : IM_COL32_WHITE;
        dl->AddImageRounded(pip_.texture, image_a, image_b, ImVec2(0, 0), ImVec2(1, 1), tint_ink,
                            radius);
    }
    // The shot's aspect matte is always drawn (the preview is the delivered frame).
    const auto guide = cinema::decode_framing_flags(editor_framing_grid_flags());
    const std::uint32_t matte = guide.aspect;
    const ImVec4 live = matte_frame(pip_.image_rect, matte);
    if (matte) {
        const ImU32 bar =
            ImGui::GetColorU32(ImVec4(0, 0, 0, float(std::min(guide.opacity, 100u)) / 100.0f));
        if (live.y > image_a.y)
            dl->AddRectFilled(image_a, ImVec2(image_b.x, live.y), bar);
        if (live.w < image_b.y)
            dl->AddRectFilled(ImVec2(image_a.x, live.w), image_b, bar);
        if (live.x > image_a.x)
            dl->AddRectFilled(ImVec2(image_a.x, live.y), ImVec2(live.x, live.w), bar);
        if (live.z < image_b.x)
            dl->AddRectFilled(ImVec2(live.z, live.y), ImVec2(image_b.x, live.w), bar);
    }
    if (pip_.guides) {
        const ImU32 ink = IM_COL32(235, 240, 248, 90);
        const float line = std::max(1.0f, s);
        const float w = live.z - live.x, h = live.w - live.y;
        std::uint32_t bits = guide.guides & cinema::kGuideBits;
        if (!bits)
            bits = cinema::kGuideThirds;
        dl->PushClipRect(image_a, image_b, true);
        if (bits & cinema::kGuideThirds) {
            for (int i = 1; i < 3; ++i) {
                const float x = std::round(live.x + w * float(i) / 3.0f);
                const float y = std::round(live.y + h * float(i) / 3.0f);
                dl->AddLine(ImVec2(x, live.y), ImVec2(x, live.w), ink, line);
                dl->AddLine(ImVec2(live.x, y), ImVec2(live.z, y), ink, line);
            }
        }
        if (bits & cinema::kGuideCross) {
            const float arm = 8.0f * s;
            const ImVec2 c(std::round(live.x + w * .5f), std::round(live.y + h * .5f));
            dl->AddLine(ImVec2(c.x - arm, c.y), ImVec2(c.x + arm, c.y), ink, line);
            dl->AddLine(ImVec2(c.x, c.y - arm), ImVec2(c.x, c.y + arm), ink, line);
        }
        if (bits & cinema::kGuideSafe) {
            const struct {
                float inset;
                int alpha;
            } safe[]{{.05f, 90}, {.10f, 56}};
            for (const auto& area : safe)
                dl->AddRect(ImVec2(live.x + w * area.inset, live.y + h * area.inset),
                            ImVec2(live.z - w * area.inset, live.w - h * area.inset),
                            IM_COL32(235, 240, 248, area.alpha), 0, 0, line);
        }
        if (guide.aspect == cinema::kAspectVertical && guide.social_safe >= 1 &&
            guide.social_safe < cinema::kSocialPresetCount && w > 24.0f && h > 24.0f) {
            static constexpr float kSocial[cinema::kSocialPresetCount][4]{
                {0, 0, 0, 0},
                {.13f, .22f, .15f, .45f},
                {.14f, .20f, .14f, .50f},
                {.12f, .21f, .15f, .48f},
            };
            const auto* spec = kSocial[guide.social_safe];
            const float top_y = live.y + h * spec[0], bot_y = live.w - h * spec[1];
            const float right_x = live.z - w * spec[2], right_y = live.y + h * spec[3];
            const ImU32 fill = IM_COL32(235, 77, 82, 41), edge = IM_COL32(245, 117, 117, 133);
            dl->AddRectFilled(ImVec2(live.x, live.y), ImVec2(live.z, top_y), fill);
            dl->AddRectFilled(ImVec2(live.x, bot_y), ImVec2(live.z, live.w), fill);
            dl->AddRectFilled(ImVec2(right_x, right_y), ImVec2(live.z, bot_y), fill);
            dl->AddLine(ImVec2(live.x, top_y), ImVec2(live.z, top_y), edge, line);
            dl->AddLine(ImVec2(live.x, bot_y), ImVec2(live.z, bot_y), edge, line);
            dl->AddLine(ImVec2(right_x, right_y), ImVec2(right_x, bot_y), edge, line);
        }
        dl->PopClipRect();
    }
    if (!has_image) {
        const char* text = !have ? "No camera to preview" : suspended ? "Preview paused"
                                                                       : "Capturing...";
        const float tw = k::TextWidth(text, k::Role::Body) * s;
        const ImVec2 center((image_a.x + image_b.x) * .5f, (image_a.y + image_b.y) * .5f);
        k::PaintText(dl, k::Role::Body, text, ImVec2(center.x - tw * .5f, center.y - 22.0f * s), 18,
                     t::U32(t::text_muted));
        if (have && !suspended) {
            Pill capture{Ico::Refresh, "Capture"};
            capture.filled = true;
            const float pw = pill_width(capture) * s;
            const ImVec2 at(center.x - pw * .5f, center.y + 2.0f * s);
            pip_.controls[7] = ImVec4(at.x, at.y, at.x + pw, at.y + 26.0f * s);
            if (pill("##pip_capture", capture, at, s, "Capture the preview now"))
                pip_.refresh_requested = true;
        } else if (!have && !suspended && !view_only) {
            Pill capture{Ico::Monitor, "Capture camera here"};
            capture.filled = true;
            const float pw = pill_width(capture) * s;
            const ImVec2 at(center.x - pw * .5f, center.y + 2.0f * s);
            pip_.controls[7] = ImVec4(at.x, at.y, at.x + pw, at.y + 26.0f * s);
            if (pill("##pip_capture_camera", capture, at, s,
                     "Capture a camera key from the current view"))
                editor_enqueue(EditorAction::Capture);
        }
    }

    // 1 px inside rim (#29292D) over the picture.
    {
        const float th = std::max(1.0f, s);
        dl->AddRect(ImVec2(a.x + th * 0.5f, a.y + th * 0.5f),
                    ImVec2(b.x - th * 0.5f, b.y - th * 0.5f), t::U32(t::border_default),
                    std::max(0.0f, radius - th * 0.5f), 0, th);
    }

    const bool win_hovered =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(a, b);
    // Hover-revealed 24x24 Close X top-right (8 px inset) + 20x20 corner resize grip.
    const float close_sz = 24.0f * s;
    const ImVec2 close_a(b.x - (8.0f + 24.0f) * s, a.y + 8.0f * s);
    const ImVec2 close_b(close_a.x + close_sz, close_a.y + close_sz);
    pip_.controls[4] = ImVec4(close_a.x, close_a.y, close_b.x, close_b.y);

    const float grip = 20.0f * s;
    const ImVec2 grip_a(b.x - grip, b.y - grip);
    pip_.controls[5] = ImVec4(grip_a.x, grip_a.y, b.x, b.y);
    pip_.controls[6] = ImVec4(a.x, a.y, b.x, b.y);

    // Close button (hover-revealed, Kara .pip__x: #29292D, hover #33333A, pressed #222226).
    bool close = false;
    {
        const Press hit = press("##pip_close", close_a, ImVec2(close_sz, close_sz));
        const float show = k::Fade(ImGui::GetStateStorage()->GetFloat(ImGui::GetID("##pip_x_fade"), 0.0f),
                                   (win_hovered || hit.hovered || hit.held) ? 1.0f : 0.0f, io.DeltaTime);
        ImGui::GetStateStorage()->SetFloat(ImGui::GetID("##pip_x_fade"), show);
        if (show > 0.01f) {
            ImVec4 bg = hit.held ? t::button_pressed : (hit.hovered ? t::button_hover : t::button_default);
            bg.w *= show;
            dl->AddRectFilled(close_a, close_b, t::U32(bg), 4.0f * s);
            ImVec4 ink = t::text_primary;
            ink.w *= show;
            icon(dl, Ico::Close, ImVec2((close_a.x + close_b.x) * 0.5f, (close_a.y + close_b.y) * 0.5f),
                 s, t::U32(ink), 14.0f);
        }
        if (hit.hovered)
            k::ShowTooltip("Close");
        if (hit.clicked)
            close = true;
    }

    // Resize grip (bottom-right 20x20 hit area, hover-revealed 7x7 L corner stroke).
    {
        ImGui::SetCursorScreenPos(grip_a);
        ImGui::InvisibleButton("##pip_resize", ImVec2(grip, grip));
        if (ImGui::IsItemActivated()) {
            pip_.resize_drag = true;
            pip_.grab = io.MousePos;
            pip_.grab_width = pip_.width;
        }
        if (pip_.resize_drag) {
            if (ImGui::IsItemActive()) {
                pip_.width = pip::clamp_window_width(pip_.grab_width + io.MousePos.x - pip_.grab.x,
                                                     display.x, s);
                pip_.user_placed = true;
            } else {
                pip_.resize_drag = false;
                pip_.refresh_requested = true;
            }
        }
        const bool grip_hov = ImGui::IsItemHovered() || pip_.resize_drag;
        if (grip_hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        const float show = k::Fade(ImGui::GetStateStorage()->GetFloat(ImGui::GetID("##pip_g_fade"), 0.0f),
                                   (win_hovered || pip_.resize_drag) ? 1.0f : 0.0f, io.DeltaTime);
        ImGui::GetStateStorage()->SetFloat(ImGui::GetID("##pip_g_fade"), show);
        if (show > 0.01f) {
            // 7x7 L-shaped corner at 6 px inset from bottom-right with 3 px bend.
            const float x1 = b.x - 6.0f * s, y1 = b.y - 6.0f * s;
            const float x0 = x1 - 7.0f * s, y0 = y1 - 7.0f * s;
            const float r = 3.0f * s;
            ImVec4 ink = t::text_primary;
            ink.w *= show;
            ImVec4 sh(0, 0, 0, 0.80f * show);
            auto draw_l = [&](ImVec2 off, ImU32 col, float th) {
                dl->PathClear();
                dl->PathLineTo(ImVec2(x1 + off.x, y0 + off.y));
                dl->PathLineTo(ImVec2(x1 + off.x, y1 - r + off.y));
                dl->PathArcTo(ImVec2(x1 - r + off.x, y1 - r + off.y), r, 0.0f, 1.5707963f, 8);
                dl->PathLineTo(ImVec2(x0 + off.x, y1 + off.y));
                dl->PathStroke(col, 0, th);
            };
            draw_l(ImVec2(0, 1.0f * s), t::U32(sh), std::max(1.4f * s, 1.4f));
            draw_l(ImVec2(0, 0), t::U32(ink), std::max(1.4f * s, 1.4f));
        }
    }

    // Drag anywhere on the picture (LMB) to move the PiP window.
    {
        const bool over_btn =
            ImGui::IsMouseHoveringRect(close_a, close_b) ||
            ImGui::IsMouseHoveringRect(grip_a, b) ||
            (!has_image && pip_.controls[7].z > pip_.controls[7].x &&
             ImGui::IsMouseHoveringRect(ImVec2(pip_.controls[7].x, pip_.controls[7].y),
                                        ImVec2(pip_.controls[7].z, pip_.controls[7].w)));
        if (!pip_.window_drag && !pip_.resize_drag && !pip_.aim_active && !pip_.menu_open &&
            win_hovered && !over_btn && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            pip_.window_drag = true;
            pip_.grab = ImVec2(io.MousePos.x - pip_.x, io.MousePos.y - pip_.y);
        }
        if (pip_.window_drag) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                pip_.x = io.MousePos.x - pip_.grab.x;
                pip_.y = io.MousePos.y - pip_.grab.y;
                pip_.user_placed = true;
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            } else {
                pip_.window_drag = false;
            }
        }
    }

    // Pending jump completion (triggered via context menu).
    const bool can_jump = have && !jump_blocked && !view_only;
    if (pip_.jump_pending) {
        if (now > pip_.jump_until || jump_blocked) {
            pip_.jump_pending = false;
        } else if (state.manual_active && editor_request_pip_jump(pip_.jump_pose, pip_.jump_lens)) {
            pip_.jump_pending = false;
            pip_.jumped = true;
            ++pip_.jumps_sent;
        }
    }

    // RMB aim (and wheel) over the image; a short RMB click without drag opens
    // the camera source & viewport options menu.
    const bool can_edit = have && !suspended && editable(pip_.edit.status);
    const bool image_hovered =
        win_hovered && !pip_.menu_open && !pip_.window_drag && !pip_.resize_drag &&
        !ImGui::IsMouseHoveringRect(close_a, close_b) && !ImGui::IsMouseHoveringRect(grip_a, b);
    const auto commit = [&](double dpitch, double dyaw, double zoom, std::uint32_t token) {
        double value = 0;
        CameraPose payload{};
        if (!pip::encode_pip_camera_edit(pip_.edit, dpitch, dyaw, zoom, token, value, payload))
            return false;
        if (!editor_enqueue(EditorAction::PipCameraEdit, value, &payload))
            return false;
        ++pip_.edits_sent;
        pip_.sent_dpitch += dpitch;
        pip_.sent_dyaw += dyaw;
        pip_.sent_zoom *= zoom > 0 ? zoom : 1.0;
        pip_.awaiting = true;
        pip_.await_revision = path ? path->project_revision() : 0;
        pip_.await_until = now + kAwaitSeconds;
        pip_.refresh_requested = true;
        return true;
    };
    if (!pip_.aim_active && image_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (can_edit && !pip_.wheel_active) {
            pip_.aim_active = true;
            pip_.aim_last = io.MousePos;
            pip_.live_dpitch = pip_.live_dyaw = 0;
            pip_.live_zoom = 1;
            double dx = 0, dy = 0;
            editor_consume_boundless_look_delta(dx, dy);
        } else if (!suspended) {
            ImGui::OpenPopup("##pip_source_menu");
        }
    }
    if (pip_.aim_active) {
        const auto end = pip::aim_frame_end(ImGui::IsKeyPressed(ImGuiKey_Escape, false),
                                            !can_edit, !ImGui::IsMouseDown(ImGuiMouseButton_Right));
        if (end == pip::AimFrameEnd::Cancel) {
            cancel_pip_interaction();
        } else if (end == pip::AimFrameEnd::Commit) {
            double drop_x = 0, drop_y = 0;
            editor_consume_boundless_look_delta(drop_x, drop_y);
            const double dpitch = pip_.live_dpitch, dyaw = pip_.live_dyaw;
            pip_.aim_active = false;
            pip_.live_dpitch = pip_.live_dyaw = 0;
            if (std::abs(dpitch) > 1e-4 || std::abs(dyaw) > 1e-4)
                commit(dpitch, dyaw, 0.0, 0);
            else if (!suspended)
                ImGui::OpenPopup("##pip_source_menu");
        } else {
            double dx = 0, dy = 0;
            if (!editor_consume_boundless_look_delta(dx, dy)) {
                dx = double(io.MousePos.x - pip_.aim_last.x);
                dy = double(io.MousePos.y - pip_.aim_last.y);
            }
            pip_.aim_last = io.MousePos;
            const bool fine = io.KeyCtrl;
            const double step = pip::aim_degrees_per_pixel(fov, image_size.x, fine);
            pip_.live_dyaw = std::clamp(pip_.live_dyaw - dx * step, -pip::kMaxDeltaYaw,
                                        pip::kMaxDeltaYaw);
            pip_.live_dpitch = std::clamp(pip_.live_dpitch + dy * step, -pip::kMaxDeltaPitch,
                                          pip::kMaxDeltaPitch);
        }
    }
    if (image_hovered && !pip_.aim_active && io.MouseWheel != 0.0f && can_edit) {
        if (!pip_.wheel_active) {
            pip_.wheel_active = true;
            pip_.live_zoom = 1;
            pip_.wheel_revision = revision;
            pip_.wheel_clock = clock;
            pip_.wheel_kind = pip_.kind;
            pip_.wheel_source = pip_.source_id;
            pip_.wheel_token = pip_.next_token++;
            if (pip_.next_token == 0 || pip_.next_token > pip::kMaxMergeToken)
                pip_.next_token = 1;
        }
        pip_.live_zoom = std::clamp(pip_.live_zoom * pip::wheel_zoom_factor(io.MouseWheel, io.KeyCtrl),
                                    pip::kMinZoomFactor, pip::kMaxZoomFactor);
        pip_.wheel_last = now;
        io.MouseWheel = 0.0f;
    } else if (image_hovered && io.MouseWheel != 0.0f) {
        pip_.status_until = now + 2.0;
        io.MouseWheel = 0.0f;
    }
    if (pip_.wheel_active && (now - pip_.wheel_last > kWheelCommitSeconds || !can_edit)) {
        const double zoom = pip_.live_zoom;
        const std::uint32_t token = pip_.wheel_token;
        pip_.wheel_active = false;
        pip_.live_zoom = 1;
        if (can_edit && std::abs(zoom - 1.0) > 1e-4)
            commit(0.0, 0.0, zoom, token);
    }
    if (image_hovered && pip_.aim_active)
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);

    // Context menu (right-click): Source selector + Framing guides + Jump / Swap + Refresh.
    pip_.menu_open = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f * s, 6.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6.0f * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, t::bg_surface);
    ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
    if (ImGui::BeginPopup("##pip_source_menu")) {
        pip_.menu_open = true;
        const auto choose = [&](pip::PipSourceKind kind, std::uint32_t id) {
            if (pip_.kind != kind || pip_.source_id != id) {
                cancel_pip_interaction();
                pip_.sent_dpitch = pip_.sent_dyaw = 0;
                pip_.sent_zoom = 1;
                pip_.awaiting = false;
                pip_.kind = kind;
                pip_.source_id = id;
                pip_.refresh_requested = true;
            }
            ImGui::CloseCurrentPopup();
        };
        if (ImGui::MenuItem("Master Shot", nullptr, pip_.kind == pip::PipSourceKind::Master))
            choose(pip::PipSourceKind::Master, 0);
        if (cuts && path && cuts->camera_count() > 1) {
            ImGui::Separator();
            for (std::uint32_t id = 0; id < camera_cuts::kMaxCameras; ++id) {
                if (!cuts->has(id))
                    continue;
                const bool keyed = id == active ? !path->graph_keys().empty()
                                                : path->has_camera_track(id);
                char label[48];
                std::snprintf(label, sizeof(label), "%s%s", cuts->name(id),
                              id == active ? " (edited)" : "");
                if (ImGui::MenuItem(label, nullptr,
                                    pip_.kind == pip::PipSourceKind::CameraTrack &&
                                        pip_.source_id == id,
                                    keyed))
                    choose(pip::PipSourceKind::CameraTrack, id);
            }
        }
        if (path && !path->graph_keys().empty()) {
            ImGui::Separator();
            const std::size_t count = std::min<std::size_t>(path->graph_keys().size(), 16);
            for (std::size_t i = 0; i < count; ++i) {
                char label[48];
                std::snprintf(label, sizeof(label), "Key %zu  %.2f s", i + 1,
                              path->graph_keys()[i].time);
                if (ImGui::MenuItem(label, nullptr,
                                    pip_.kind == pip::PipSourceKind::Keyframe &&
                                        pip_.source_id == i))
                    choose(pip::PipSourceKind::Keyframe, std::uint32_t(i));
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Framing guides", nullptr, pip_.guides))
            pip_.guides = !pip_.guides;
        if (ImGui::MenuItem(pip_.jumped ? "Swap back to previous view" : "Jump main view here",
                            nullptr, pip_.jumped, can_jump)) {
            if (pip_.jumped) {
                if (editor_request_pip_jump(pip_.swap_pose, 0.0)) {
                    pip_.jumped = false;
                    ++pip_.jumps_sent;
                }
            } else {
                pip_.swap_pose = state.pose;
                pip_.jump_pose = shown;
                pip_.jump_lens = lens;
                if (!state.manual_active) {
                    editor_enqueue(EditorAction::Panel, 2);
                    pip_.jump_pending = true;
                    pip_.jump_until = now + kJumpPendingSeconds;
                } else if (editor_request_pip_jump(shown, lens)) {
                    pip_.jumped = true;
                    ++pip_.jumps_sent;
                }
            }
        }
        if (ImGui::MenuItem("Refresh preview"))
            pip_.refresh_requested = true;
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    if (appear < 0.999f) {
        const float k = 0.97f + 0.03f * appear;
        for (int v = appear_v0; v < dl->VtxBuffer.Size; ++v) {
            ImVec2& p = dl->VtxBuffer[v].pos;
            p = ImVec2(b.x + (p.x - b.x) * k, a.y + (p.y - a.y) * k);
        }
    }
    ImGui::End();
    if (close) {
        set_pip_open(false);
        return;
    }

    // ---- the capture request for the next Present ----
    request.visible = true;
    request.capture_allowed = !suspended && have;
    request.has_target = have;
    request.image_width = image_size.x;
    request.fov = fov;
    request.main_drag = sandbox_drag_active() || anim_.drag > 1;
    request.pip_drag = pip_.aim_active || pip_.wheel_active || anim_.drag == 1;
    request.main_fly_orbit = viewport_fly_hides_cursor() || sandbox_orbit_active();
    cinema::Settings cine{};
    const bool have_cine = editor_cinema_config(cine);
    if (have) {
        // Master: the shot's cinema on every camera at the timeline clock.
        const auto timing_of = pip::pip_target_timing(pip_.kind, clock, edit_time, edit_cam == active);
        request.target.pose = shown;
        request.target.lens_scale = lens;
        request.target.time = timing_of.time;
        request.target.apply_cinema = timing_of.apply_cinema;
        const bool shaped = timing_of.apply_cinema && have_cine &&
                            (cine.look_at_enabled() || cine.shake_enabled() ||
                             cine.focus_enabled());
        request.same_view = pip::pip_same_view(state.manual_active, state.pose,
                                               state.horizontal_fov, pip::main_source(), shown,
                                               fov, timing_of.time, shaped);
    }
    pip::Fingerprint print;
    print.add(std::uint64_t(pip_.kind)).add(std::uint64_t(pip_.source_id));
    for (double part : shown)
        print.add(part, 1e-3);
    print.add(fov, 1e-2).add(lens, 1e-5).add(edit_time, 1e-3).add(request.target.time, 1e-3);
    print.add(std::uint64_t(request.target.apply_cinema));
    print.add(std::uint64_t(revision));
    // The scene the camera looks at: props, lights, characters, poses, FX
    // cues, the FX filter, live drags, cinematography and the look. The
    // aspect matte and guides are ImGui-only and never recapture.
    {
        pip::PipSceneInputs scene{};
        if (const auto config = editor_scene_sandbox_snapshot())
            scene.scene_sequence = config->sequence;
        if (const auto rig = editor_scene_rig_snapshot())
            scene.rig_sequence = rig->sequence;
        if (const auto fx = editor_stage_fx_snapshot())
            scene.stage_fx_sequence = fx->sequence;
        if (const auto filter = editor_fx_filter_snapshot()) {
            scene.fx_filter_sequence = filter->sequence;
            scene.fx_filter_revision = filter->revision;
        }
        scene.live_drag = scene_sandbox_runtime::live_drag_fingerprint();
        scene.cinema = cinema_fingerprint(have_cine, cine);
        scene.look = look_fingerprint(state);
        pip::add_scene(print, scene);
    }
    unsigned out_w = 0, out_h = 0;
    pip::pip_output_size(state.view_width ? state.view_width : unsigned(display.x),
                         state.view_height ? state.view_height : unsigned(display.y),
                         image_size.x, out_w, out_h);
    print.add(std::uint64_t(out_w) << 32 | out_h);
    if (request.same_view)
        for (double part : state.pose)
            print.add(part, 1e-3);
    request.fingerprint = print.value();
}

} // namespace dolly
