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

const char* status_text(pip::PipEditStatus status) noexcept {
    switch (status) {
    case pip::PipEditStatus::EditKey: return "RMB aim / wheel edits";
    case pip::PipEditStatus::InsertKey: return "RMB aim / wheel adds a key";
    case pip::PipEditStatus::NoKeys: return "No camera keys yet";
    case pip::PipEditStatus::InsideBlend: return "Inside a cut blend: view only";
    case pip::PipEditStatus::Attach: return "Attach camera: view only";
    case pip::PipEditStatus::ViewOnly: return "View-only guest";
    case pip::PipEditStatus::Unavailable: break;
    }
    return "Preview only";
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
        return;
    }
    auto& io = ImGui::GetIO();
    const double now = ImGui::GetTime();
    // The PiP draws after draw_rail has returned, so it opens its own Kara kit
    // scope: k::TextWidth / k::PaintText read the active kit's fonts and scale
    // and would dereference a null kit without one. Rail layout scale, like
    // every other Kara surface; panel_scale is restored on every return.
    const float s = rail_layout_scale(io.DisplaySize);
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
                rail_label_);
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
    const float header = pip::kHeaderHeight * s, footer = pip::kFooterHeight * s;
    const ImVec2 image_a(a.x + 1.0f * s, a.y + header);
    const ImVec2 image_b(b.x - 1.0f * s, b.y - footer);
    pip_.image_rect = ImVec4(image_a.x, image_a.y, image_b.x, image_b.y);

    SmallWindows small_windows;
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(b.x - a.x, b.y - a.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    const bool visible = ImGui::Begin("##dolly_camera_pip", nullptr, flags);
    ImGui::PopStyleVar(2);
    if (!visible) {
        ImGui::End();
        return;
    }
    auto* dl = ImGui::GetWindowDrawList();
    glass(dl, 0, a, b, s, kRadius);

    // Header: title + source menu (left), Guides / Jump-Swap / Refresh / Close (right).
    const float cy = a.y + header * .5f;
    icon(dl, Ico::Monitor, ImVec2(a.x + 16.0f * s, cy), s, t::U32(t::text_muted));
    char source_label[48]{};
    switch (pip_.kind) {
    case pip::PipSourceKind::Master:
        // With several cameras, the camera the playhead's cut shows.
        if (have && cuts && cuts->camera_count() > 1 && cuts->has(edit_cam))
            std::snprintf(source_label, sizeof(source_label), "Master \xC2\xB7 %s",
                          cuts->name(edit_cam));
        else
            std::snprintf(source_label, sizeof(source_label), "Master Shot");
        break;
    case pip::PipSourceKind::CameraTrack:
        std::snprintf(source_label, sizeof(source_label), "%s",
                      cuts ? cuts->name(pip_.source_id) : "Cam");
        break;
    case pip::PipSourceKind::Keyframe:
        std::snprintf(source_label, sizeof(source_label), "Key %u", pip_.source_id + 1);
        break;
    }
    const float button = 24.0f;
    const float right = b.x - 4.0f * s;
    const ImVec2 close_at(right - button * s, cy - button * .5f * s);
    const ImVec2 refresh_at(close_at.x - (button + 2.0f) * s, close_at.y);
    const ImVec2 jump_at(refresh_at.x - (button + 2.0f) * s, close_at.y);
    const ImVec2 guides_at(jump_at.x - (button + 2.0f) * s, close_at.y);
    const auto rect_at = [&](ImVec2 at, float w, float h) {
        return ImVec4(at.x, at.y, at.x + w * s, at.y + h * s);
    };
    const ImVec2 source_at(a.x + 30.0f * s, cy - 11.0f * s);
    const float source_w = std::min(k::TextWidth(source_label, k::Role::Label) + 30.0f,
                                    std::max(40.0f, (guides_at.x - source_at.x) / s - 8.0f));
    pip_.controls[0] = rect_at(source_at, source_w, 22.0f);
    pip_.controls[1] = rect_at(guides_at, button, button);
    pip_.controls[2] = rect_at(jump_at, button, button);
    pip_.controls[3] = rect_at(refresh_at, button, button);
    pip_.controls[4] = rect_at(close_at, button, button);
    {
        const Press hit = press("##pip_source", source_at, ImVec2(source_w * s, 22.0f * s));
        if (hit.hovered || hit.held || pip_.menu_open)
            dl->AddRectFilled(source_at, ImVec2(source_at.x + source_w * s, source_at.y + 22.0f * s),
                              t::U32(hit.held ? t::button_pressed : t::button_hover), 4.0f * s);
        dl->PushClipRect(source_at, ImVec2(source_at.x + (source_w - 18.0f) * s, source_at.y + 22.0f * s),
                         true);
        k::PaintText(dl, k::Role::Label, source_label, ImVec2(source_at.x + 6.0f * s, cy - 9.0f * s),
                     18, t::U32(t::text_primary));
        dl->PopClipRect();
        icon(dl, Ico::ChevronDown, ImVec2(source_at.x + (source_w - 10.0f) * s, cy), s,
             t::U32(t::text_muted), 12.0f);
        if (hit.hovered)
            k::ShowTooltip("Preview source: the Master Shot, one camera or one saved key.");
        if (hit.clicked && !suspended)
            ImGui::OpenPopup("##pip_source_menu");
    }
    pip_.menu_open = false;
    {
        struct MenuEntry {
            bool separator = false;
            pip::PipSourceKind kind = pip::PipSourceKind::Master;
            std::uint32_t id = 0;
            bool selected = false;
            bool enabled = true;
            char label[48]{};
        };
        std::vector<MenuEntry> entries;
        entries.reserve(76);
        {
            MenuEntry master{};
            master.kind = pip::PipSourceKind::Master;
            master.selected = pip_.kind == pip::PipSourceKind::Master;
            std::snprintf(master.label, sizeof(master.label), "Master Shot");
            entries.push_back(master);
        }
        if (cuts && path && cuts->camera_count() > 1) {
            MenuEntry sep{};
            sep.separator = true;
            entries.push_back(sep);
            for (std::uint32_t id = 0; id < camera_cuts::kMaxCameras; ++id) {
                if (!cuts->has(id))
                    continue;
                const bool keyed = id == active ? !path->graph_keys().empty()
                                                : path->has_camera_track(id);
                MenuEntry cam{};
                cam.kind = pip::PipSourceKind::CameraTrack;
                cam.id = id;
                cam.selected =
                    pip_.kind == pip::PipSourceKind::CameraTrack && pip_.source_id == id;
                cam.enabled = keyed;
                std::snprintf(cam.label, sizeof(cam.label), "%s%s", cuts->name(id),
                              id == active ? " (edited)" : "");
                entries.push_back(cam);
            }
        }
        if (path && !path->graph_keys().empty()) {
            MenuEntry sep{};
            sep.separator = true;
            entries.push_back(sep);
            const std::size_t count = std::min<std::size_t>(path->graph_keys().size(), 64);
            for (std::size_t i = 0; i < count; ++i) {
                MenuEntry key_entry{};
                key_entry.kind = pip::PipSourceKind::Keyframe;
                key_entry.id = std::uint32_t(i);
                key_entry.selected =
                    pip_.kind == pip::PipSourceKind::Keyframe && pip_.source_id == i;
                std::snprintf(key_entry.label, sizeof(key_entry.label), "Key %zu  %.2f s", i + 1,
                              path->graph_keys()[i].time);
                entries.push_back(key_entry);
            }
        }

        // Kara's dropdown list look: bg/surface (#131418), 1 px border/default,
        // radius 6, 30 px Inter rows, soft drop shadow and viewport clamping.
        const k::ListLook& L = k::DropdownListLook();
        const float pad = L.pad * s;
        const float row_h = L.rowH * s;
        const float sep_h = 9.0f * s;
        float max_label_design = 132.0f;
        float inner_h = 0.0f;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].separator) {
                inner_h += sep_h;
            } else {
                max_label_design =
                    std::max(max_label_design, k::TextWidth(entries[i].label, L.role));
                inner_h += row_h;
                if (i + 1 < entries.size() && !entries[i + 1].separator)
                    inner_h += L.rowGap * s;
            }
        }
        const float content_h = inner_h + pad * 2.0f;
        const float max_pop_h =
            display.y > 40.0f * s ? std::min(320.0f * s, display.y - 24.0f * s) : 320.0f * s;
        const float pop_h = std::min(content_h, max_pop_h);
        const bool scrollable = content_h > pop_h + 0.5f;
        const float sb_w = scrollable ? ImGui::GetStyle().ScrollbarSize : 0.0f;
        const float pop_w = std::min(
            std::max(120.0f * s, display.x - 16.0f * s),
            std::max(168.0f * s,
                     (max_label_design + L.textX * 2.0f + 12.0f) * s + pad * 2.0f + sb_w));
        ImVec2 pos(source_at.x, source_at.y + (22.0f + L.gap) * s);
        if (pos.x + pop_w > display.x - 8.0f * s)
            pos.x = std::max(8.0f * s, display.x - pop_w - 8.0f * s);
        if (pos.y + pop_h > display.y - 8.0f * s)
            pos.y = source_at.y - L.gap * s - pop_h;
        pos.y = std::clamp(pos.y, 8.0f * s, std::max(8.0f * s, display.y - pop_h - 8.0f * s));

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(ImVec2(pop_w, pop_h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        if (ImGui::BeginPopup("##pip_source_menu",
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                                  ImGuiWindowFlags_NoScrollWithMouse |
                                  ImGuiWindowFlags_NoScrollbar)) {
            pip_.menu_open = true;
            auto* pdl = ImGui::GetWindowDrawList();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const ImRect box(p, ImVec2(p.x + pop_w, p.y + pop_h));
            if (L.shadow.w > 0.0f)
                k::DropShadow(pdl, box, L.radius, L.shadow, L.shadowBlur, L.shadowY);
            else
                k::DropShadow(pdl, box, L.radius, ImVec4(0, 0, 0, 0.45f), 14.0f, 4.0f);
            pdl->AddRectFilled(box.Min, box.Max, t::U32(L.bg), L.radius * s);
            if (L.border.w > 0.0f) {
                const float th = std::max(1.0f, s);
                pdl->AddRect(ImVec2(box.Min.x + th * 0.5f, box.Min.y + th * 0.5f),
                             ImVec2(box.Max.x - th * 0.5f, box.Max.y - th * 0.5f),
                             t::U32(L.border), std::max(0.0f, L.radius * s - th * 0.5f), 0, th);
            }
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
            const float text_y = (L.rowH - 18.0f) * 0.5f * s;
            auto draw_entries = [&](ImDrawList* list, float origin_x, float origin_y,
                                    float right_x) {
                float y = origin_y;
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    const MenuEntry& entry = entries[i];
                    if (entry.separator) {
                        hairline(list, origin_x + 4.0f * s, right_x - 4.0f * s, y + sep_h * 0.5f,
                                 s);
                        y += sep_h;
                        continue;
                    }
                    const ImRect ir(ImVec2(origin_x, y), ImVec2(right_x, y + row_h));
                    bool hovered = false, held = false;
                    if (entry.enabled) {
                        ImGui::PushID(int(i));
                        const ImGuiID iid = ImGui::GetID("##pip_item");
                        ImGui::ItemAdd(ir, iid);
                        if (ImGui::ButtonBehavior(ir, iid, &hovered, &held))
                            choose(entry.kind, entry.id);
                        ImGui::PopID();
                        if (hovered)
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    }
                    if (hovered || entry.selected)
                        list->AddRectFilled(ir.Min, ir.Max,
                                            t::U32(hovered ? L.rowHover : L.rowSelected),
                                            L.rowRadius * s);
                    const ImU32 ink = t::U32(!entry.enabled                ? L.textEmpty
                                             : (hovered || entry.selected) ? L.textSelected
                                                                           : L.text);
                    list->PushClipRect(ir.Min, ImVec2(ir.Max.x - L.textX * s, ir.Max.y), true);
                    k::PaintText(list, L.role, entry.label,
                                 ImVec2(ir.Min.x + L.textX * s, ir.Min.y + text_y), 18.0f, ink);
                    list->PopClipRect();
                    y += row_h;
                    if (i + 1 < entries.size() && !entries[i + 1].separator)
                        y += L.rowGap * s;
                }
            };
            if (scrollable) {
                const float view_h = std::max(1.0f, pop_h - pad * 2.0f);
                ImGui::SetCursorScreenPos(ImVec2(box.Min.x, box.Min.y + pad));
                if (ImGui::BeginChild("##pip_source_scroll", ImVec2(pop_w, view_h), 0,
                                      ImGuiWindowFlags_NoBackground)) {
                    const ImVec2 cp = ImGui::GetCursorScreenPos();
                    draw_entries(ImGui::GetWindowDrawList(), cp.x + pad, cp.y,
                                 cp.x + pop_w - pad - sb_w);
                    ImGui::SetCursorScreenPos(cp);
                    ImGui::Dummy(ImVec2(std::max(1.0f, pop_w - sb_w), inner_h));
                }
                ImGui::EndChild();
            } else {
                draw_entries(pdl, box.Min.x + pad, box.Min.y + pad, box.Max.x - pad);
                ImGui::SetCursorScreenPos(p);
                ImGui::Dummy(ImVec2(pop_w, pop_h));
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);
    }
    if (icon_button("##pip_guides", Ico::Grid, guides_at, s,
                    pip_.guides ? "Hide the framing guides" : "Show the framing guides", button,
                    pip_.guides))
        pip_.guides = !pip_.guides;
    {
        const bool can_jump = have && !jump_blocked && !view_only;
        const char* tip = pip_.jumped ? "Swap: return the main view to where it was"
                                      : "Jump: put the main view on this camera";
        if (icon_button("##pip_jump", pip_.jumped ? Ico::Swap : Ico::Jump, jump_at, s, tip,
                        button, pip_.jumped) &&
            can_jump) {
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
                    // Bring up the manual camera first (enter native flight
                    // owned by the panel, as the viewport does); the jump follows.
                    editor_enqueue(EditorAction::Panel, 2);
                    pip_.jump_pending = true;
                    pip_.jump_until = now + kJumpPendingSeconds;
                } else if (editor_request_pip_jump(shown, lens)) {
                    pip_.jumped = true;
                    ++pip_.jumps_sent;
                }
            }
        }
    }
    if (pip_.jump_pending) {
        if (now > pip_.jump_until || jump_blocked) {
            pip_.jump_pending = false;
        } else if (state.manual_active && editor_request_pip_jump(pip_.jump_pose, pip_.jump_lens)) {
            pip_.jump_pending = false;
            pip_.jumped = true;
            ++pip_.jumps_sent;
        }
    }
    if (icon_button("##pip_refresh", Ico::Refresh, refresh_at, s, "Refresh the preview", button))
        pip_.refresh_requested = true;
    bool close = icon_button("##pip_close", Ico::Close, close_at, s, "Close the camera preview",
                             button);

    // Header drag strip: the space between the source menu and the buttons.
    {
        const ImVec2 strip_a(source_at.x + source_w * s + 4.0f * s, a.y);
        const float strip_w = std::max(1.0f, guides_at.x - 4.0f * s - strip_a.x);
        pip_.controls[6] = ImVec4(strip_a.x, strip_a.y, strip_a.x + strip_w, a.y + header);
        ImGui::SetCursorScreenPos(strip_a);
        ImGui::InvisibleButton("##pip_move", ImVec2(strip_w, header));
        if (ImGui::IsItemActivated()) {
            pip_.window_drag = true;
            pip_.grab = ImVec2(io.MousePos.x - pip_.x, io.MousePos.y - pip_.y);
        }
        if (pip_.window_drag) {
            if (ImGui::IsItemActive()) {
                pip_.x = io.MousePos.x - pip_.grab.x;
                pip_.y = io.MousePos.y - pip_.grab.y;
                pip_.user_placed = true;
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            } else {
                pip_.window_drag = false;
            }
        } else if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        }
    }

    // ---- the image ----
    const ImVec2 image_size(std::max(1.0f, image_b.x - image_a.x), std::max(1.0f, image_b.y - image_a.y));
    dl->AddRectFilled(image_a, image_b, IM_COL32(6, 8, 11, 255));
    const bool has_image = pip_.texture && pip_.texture_w && pip_.texture_h;
    if (has_image) {
        const ImU32 tint_ink = suspended ? IM_COL32(150, 150, 150, 255) : IM_COL32_WHITE;
        dl->AddImage(pip_.texture, image_a, image_b, ImVec2(0, 0), ImVec2(1, 1), tint_ink);
    }
    // The shot's aspect matte is always drawn (the preview is the delivered frame).
    const auto guide = cinema::decode_framing_flags(editor_framing_grid_flags());
    const std::uint32_t matte = guide.aspect;
    const ImVec4 live = matte_frame(pip_.image_rect, matte);
    if (matte) {
        // The bars take the guides' chosen opacity, as on the main viewport.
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
        // The framing guides the main viewport shows, scaled into the
        // matte's active frame; rule of thirds when none is chosen.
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
            // Action safe (90 %) and the dimmer title safe (80 %).
            const struct {
                float inset;
                int alpha;
            } safe[]{{.05f, 90}, {.10f, 56}};
            for (const auto& area : safe)
                dl->AddRect(ImVec2(live.x + w * area.inset, live.y + h * area.inset),
                            ImVec2(live.z - w * area.inset, live.w - h * area.inset),
                            IM_COL32(235, 240, 248, area.alpha), 0, 0, line);
        }
        // B-07 social 9:16 UI safe zones (TikTok / Reels / Shorts).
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
            // No camera yet: capture the current view as the shot's first key.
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

    // RMB aim (and the wheel) over the image.
    const bool can_edit = have && !suspended && editable(pip_.edit.status);
    const bool image_hovered =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(image_a, image_b) && !pip_.menu_open && !pip_.window_drag &&
        !pip_.resize_drag;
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
            editor_consume_boundless_look_delta(dx, dy); // drop stale motion
        } else {
            pip_.status_until = now + 2.0;
        }
    }
    if (pip_.aim_active) {
        // End states first: the release commits exactly the pose held before
        // it, and the counts / warp that arrive with the release (the
        // cursor's return to its anchor) never turn the camera.
        // (Focus loss and every other interruption make can_edit false.)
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
        } else {
            double dx = 0, dy = 0;
            if (!editor_consume_boundless_look_delta(dx, dy)) {
                dx = double(io.MousePos.x - pip_.aim_last.x);
                dy = double(io.MousePos.y - pip_.aim_last.y);
            }
            pip_.aim_last = io.MousePos;
            const bool fine = io.KeyCtrl;
            const double step = pip::aim_degrees_per_pixel(fov, image_size.x, fine);
            // The viewport-fly convention: right turns right, down looks down.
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
        // The PiP owns this notch: no other overlay handler may read it.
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
    if (image_hovered && (pip_.aim_active || can_edit))
        ImGui::SetMouseCursor(pip_.aim_active ? ImGuiMouseCursor_None : ImGuiMouseCursor_Arrow);

    // ---- footer ----
    {
        const float fy = b.y - footer;
        hairline(dl, a.x + 6.0f * s, b.x - 6.0f * s, fy, s);
        char text[96]{};
        const bool flash = now < pip_.status_until || !editable(pip_.edit.status);
        if (suspended)
            std::snprintf(text, sizeof(text), "%s", state.playing ? "Paused while playing"
                                                                  : "Preview paused");
        else if (pip_.aim_active)
            std::snprintf(text, sizeof(text), "Aim  yaw %+.1f  pitch %+.1f", -pip_.live_dyaw,
                          pip_.live_dpitch);
        else if (pip_.wheel_active)
            std::snprintf(text, sizeof(text), "Framing x%.2f", pip_.live_zoom);
        else if (pip_.edit.status == pip::PipEditStatus::EditKey)
            std::snprintf(text, sizeof(text), "Key %u  %s", pip_.edit.key_index + 1,
                          status_text(pip_.edit.status));
        else if (pip_.edit.status == pip::PipEditStatus::InsertKey)
            std::snprintf(text, sizeof(text), "%.2f s  %s", pip_.edit.insert_time,
                          status_text(pip_.edit.status));
        else
            std::snprintf(text, sizeof(text), "%s", status_text(pip_.edit.status));
        dl->PushClipRect(ImVec2(a.x, fy), ImVec2(b.x - 64.0f * s, b.y), true);
        k::PaintText(dl, k::Role::Chip, text, ImVec2(a.x + 10.0f * s, fy + 3.0f * s), 16,
                     t::U32(flash && !editable(pip_.edit.status) ? t::status_busy : t::text_muted));
        dl->PopClipRect();
        char fov_text[24]{};
        std::snprintf(fov_text, sizeof(fov_text), pip_.mirror ? "LIVE  FOV %.0f" : "FOV %.0f", fov);
        const float tw = k::TextWidth(fov_text, k::Role::Chip) * s;
        k::PaintText(dl, k::Role::Chip, fov_text, ImVec2(b.x - 22.0f * s - tw, fy + 3.0f * s), 16,
                     t::U32(t::text_dim));
    }
    // Resize grip (bottom-right): width follows the pointer, height the view's aspect.
    {
        const float grip = 14.0f * s;
        const ImVec2 grip_a(b.x - grip, b.y - grip);
        pip_.controls[5] = ImVec4(grip_a.x, grip_a.y, b.x, b.y);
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
                pip_.refresh_requested = true; // a crisp frame at the new size
            }
        }
        if (ImGui::IsItemHovered() || pip_.resize_drag)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        const ImU32 ink = t::U32(pip_.resize_drag ? t::text_primary : t::text_dim);
        for (int i = 1; i <= 3; ++i) {
            const float o = float(i) * 3.5f * s;
            dl->AddLine(ImVec2(b.x - 3.0f * s - o, b.y - 3.0f * s),
                        ImVec2(b.x - 3.0f * s, b.y - 3.0f * s - o), ink, std::max(1.0f, s));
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
