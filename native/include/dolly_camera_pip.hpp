#pragma once
// Camera-preview picture-in-picture (B-16): the engine-free core.
//
// The PiP monitor renders a second camera through the game's own view hook
// and Present: for a short burst the view callback substitutes the preview
// camera in the engine's view setup while Present keeps showing a frozen copy
// of the main viewport, then one frame is downsampled into the PiP texture.
// This header holds every decision that does not need the engine or a GPU:
// the burst state machine and its watchdog, the smart-live scheduler, the
// same-view mirror test, the filmmaker edit rule for in-PiP aim / FOV edits,
// the PipCameraEdit (245) payload, the PiP window geometry and the lens math
// shared with the view callback. Pure and allocation-free; unit tested in
// native/tests/pip_tests.cpp.

#include "dolly_path.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace dolly::camera_pip {

enum class PipSourceKind : std::uint8_t {
    Master = 0,      // the cut-assembled Master Shot at the playhead (default)
    CameraTrack = 1, // one camera (Cam A..H, source id 0..7) at the playhead
    Keyframe = 2,    // one saved key (Key 1..N, source id 0..N-1) of the edited camera
};

enum class PipBurstState : std::uint8_t { Idle = 0, Arming, Settling, Capturing, Restoring };

constexpr unsigned kMaxCameras = 8;
// Present frames a burst may wait for the view callback before it aborts, so
// a stalled view (a loading screen, a map change) never freezes the viewport.
constexpr unsigned kMaxWaitFrames = 8;
// Consecutive idle Presents before the full-size copies are reclaimed (~2 s).
constexpr unsigned kIdleReclaimFrames = 120;
// A playhead this close to a key edits that key instead of inserting one.
constexpr double kKeySnapEpsilon = 0.05;
// PipCameraEdit op 0: the key's expected time must match to within this.
constexpr double kKeyTimeTolerance = 1e-2;
constexpr int kPipOpEditKey = 0;
constexpr int kPipOpInsertAndEdit = 1;
constexpr double kMaxInsertTime = 86400.0;
constexpr double kMaxDeltaPitch = 180.0;
constexpr double kMaxDeltaYaw = 360.0;
constexpr double kMinZoomFactor = 0.25, kMaxZoomFactor = 4.0;
constexpr double kMinFraming = 0.5, kMaxFraming = 4.0;
constexpr std::uint32_t kMaxMergeToken = 0x80000000u;
// Output texture bounds; the width is quantized so resizing the window does
// not recreate the texture every pixel.
constexpr unsigned kOutMinWidth = 320, kOutMaxWidth = 960;
constexpr unsigned kOutMinHeight = 180, kOutMaxHeight = 540;
constexpr unsigned kOutQuantum = 32;

// ---- scheduling ---------------------------------------------------------------------------

struct PipScheduleConfig {
    double pip_drag_min_interval_ms = 75.0;   // ~13 Hz while aiming in the PiP or scrubbing
    double main_drag_min_interval_ms = 110.0; // ~9 Hz while dragging main-viewport gizmos/bones
    double release_debounce_ms = 150.0;       // trailing crisp capture after edits settle
    unsigned min_live_main_frames = 3;        // live main Presents between drag bursts
    unsigned drag_settle_frames = 1;          // K while a drag runs
    // R: confirmed main-camera views shown frozen after every PiP capture.
    // While Source 2 renders the PiP camera its deferred GPU occlusion, PVS
    // and Hi-Z visibility (plus TAA history) follow that camera, and the
    // readback lags one to two frames. Two confirmed main views let it flush
    // before the live main frame is shown again, so geometry behind the PiP
    // camera never drops out of the main viewport (drag and crisp alike).
    unsigned drag_restore_frames = 2;         // R while a drag runs (wheel zoom, aim, scrub)
    unsigned final_settle_frames = 2;         // K on release / discrete edit / Refresh
    unsigned final_restore_frames = 2;        // R on release / discrete edit / Refresh
    unsigned idle_reclaim_frames = kIdleReclaimFrames;
};

// One optional env override (DOLLY_PIP_SETTLE_FRAMES / DOLLY_PIP_RESTORE_FRAMES)
// for live tuning without a rebuild: a whole number in [0, maximum], else
// `fallback`.
inline unsigned parse_frame_override(const char* text, unsigned maximum,
                                     unsigned fallback) noexcept {
    if (!text || !*text)
        return fallback;
    unsigned value = 0;
    for (const char* p = text; *p; ++p) {
        if (*p < '0' || *p > '9' || value > 100)
            return fallback;
        value = value * 10 + unsigned(*p - '0');
    }
    return value <= maximum ? value : fallback;
}

inline PipScheduleConfig with_frame_overrides(PipScheduleConfig config, const char* settle,
                                              const char* restore) noexcept {
    config.final_settle_frames = parse_frame_override(settle, 4, config.final_settle_frames);
    // An explicit restore override sets both R budgets, so a wider R (3 or 4)
    // also reaches live wheel zoom / drag frames while debugging.
    const unsigned parsed_restore = parse_frame_override(restore, 4, ~0u);
    if (parsed_restore <= 4) {
        config.final_restore_frames = parsed_restore;
        config.drag_restore_frames = parsed_restore;
    }
    // The drag budget never exceeds the crisp one.
    config.drag_settle_frames = std::min(config.drag_settle_frames, config.final_settle_frames);
    config.drag_restore_frames = std::min(config.drag_restore_frames, config.final_restore_frames);
    return config;
}

struct BurstPlan {
    unsigned settle = 0;
    unsigned restore = 0;
    bool crisp = false; // a final / discrete / manual capture (not a drag frame)
};

// What one Present must do for the PiP. Present applies these in order:
// snapshot (Arming), skip the effect passes, capture (effects + downsample),
// restore the frozen main frame, then mirror (same-view fast path).
struct FrameAction {
    bool snapshot_main = false;  // copy the finished main frame into the frozen copy
    bool skip_effects = false;   // this frame shows the PiP camera: effects are wasted
    bool capture = false;        // run the effects for the PiP view, then downsample
    bool restore_main = false;   // put the frozen main frame back on the back buffer
    bool aborted = false;        // a burst was dropped this frame (suspend / watchdog)
    bool finished = false;       // a burst returned to Idle this frame
};

// The render-thread burst state machine:
//   Idle -> Arming -> Settling(K) -> Capturing -> Restoring(R) -> Idle
// (K = 0 goes from Arming straight to Capturing.)
// Settling and Restoring only count Presents the view callback has confirmed
// (rendered_frames advanced for this burst id / the main view); an unconfirmed
// Present waits, and kMaxWaitFrames of them abort to Idle.
class PipBurstMachine {
public:
    PipBurstState state() const noexcept { return state_; }
    std::uint32_t burst_id() const noexcept { return burst_id_; }
    bool idle() const noexcept { return state_ == PipBurstState::Idle; }
    // Whether the view callback should render the PiP camera now.
    bool override_active() const noexcept {
        return state_ == PipBurstState::Settling || state_ == PipBurstState::Capturing;
    }
    unsigned settle_remaining() const noexcept { return settle_; }
    unsigned restore_remaining() const noexcept { return restore_; }
    unsigned wait_frames() const noexcept { return wait_; }
    std::uint64_t aborts() const noexcept { return aborts_; }
    std::uint64_t captures() const noexcept { return captures_; }

    // Idle -> Arming. `rendered_frames` / `main_frames` are the view
    // callback's counters as of this Present.
    bool start(const BurstPlan& plan, std::uint64_t rendered_frames,
               std::uint64_t main_frames) noexcept {
        if (state_ != PipBurstState::Idle)
            return false;
        state_ = PipBurstState::Arming;
        plan_ = plan;
        settle_ = plan.settle;
        restore_ = plan.restore;
        wait_ = 0;
        seen_pip_ = rendered_frames;
        seen_main_ = main_frames;
        burst_id_ = burst_id_ + 1 ? burst_id_ + 1 : 1;
        return true;
    }

    // One Present. `rendered_burst` / `rendered_frames` come from the view
    // callback (the last burst id it substituted and how many PiP views it
    // rendered); `main_frames` counts its main (non-PiP) manual views.
    // `suspended`: a capture is no longer allowed (aborts immediately).
    FrameAction step(bool suspended, std::uint32_t rendered_burst, std::uint64_t rendered_frames,
                     std::uint64_t main_frames) noexcept {
        FrameAction action;
        if (state_ == PipBurstState::Idle)
            return action;
        if (suspended) {
            // The back buffer may show the PiP camera: put the main frame back.
            action.restore_main = state_ != PipBurstState::Arming;
            action.skip_effects = action.restore_main;
            abort(action);
            return action;
        }
        switch (state_) {
        case PipBurstState::Arming:
            // This Present shows the finished main frame: freeze it, then let
            // the view callback switch cameras for the next frame. With no
            // settle budget the first confirmed PiP view is the capture.
            action.snapshot_main = true;
            state_ = settle_ == 0 ? PipBurstState::Capturing : PipBurstState::Settling;
            break;
        case PipBurstState::Settling:
        case PipBurstState::Capturing: {
            action.restore_main = true;
            const bool confirmed = rendered_burst == burst_id_ && rendered_frames != seen_pip_;
            if (!confirmed) {
                action.skip_effects = true;
                if (++wait_ >= kMaxWaitFrames)
                    abort(action);
                break;
            }
            seen_pip_ = rendered_frames;
            wait_ = 0;
            if (state_ == PipBurstState::Settling) {
                action.skip_effects = true;
                if (settle_ > 0)
                    --settle_;
                if (settle_ == 0)
                    state_ = PipBurstState::Capturing;
                break;
            }
            // Capturing: this frame is the settled PiP view.
            action.capture = true;
            ++captures_;
            seen_main_ = main_frames;
            if (restore_ == 0) {
                state_ = PipBurstState::Idle;
                action.finished = true;
            } else {
                state_ = PipBurstState::Restoring;
            }
            break;
        }
        case PipBurstState::Restoring: {
            action.restore_main = true;
            action.skip_effects = true;
            const bool confirmed = main_frames != seen_main_;
            if (!confirmed) {
                if (++wait_ >= kMaxWaitFrames)
                    abort(action);
                break;
            }
            seen_main_ = main_frames;
            wait_ = 0;
            if (restore_ > 0)
                --restore_;
            if (restore_ == 0) {
                state_ = PipBurstState::Idle;
                action.finished = true;
            }
            break;
        }
        case PipBurstState::Idle:
            break;
        }
        return action;
    }

    // Drop any burst (resize, device loss, close). Returns whether one ran.
    bool reset() noexcept {
        const bool active = state_ != PipBurstState::Idle;
        state_ = PipBurstState::Idle;
        settle_ = restore_ = wait_ = 0;
        return active;
    }

private:
    void abort(FrameAction& action) noexcept {
        action.aborted = true;
        state_ = PipBurstState::Idle;
        settle_ = restore_ = wait_ = 0;
        ++aborts_;
    }

    PipBurstState state_ = PipBurstState::Idle;
    BurstPlan plan_{};
    unsigned settle_ = 0, restore_ = 0, wait_ = 0;
    std::uint32_t burst_id_ = 0;
    std::uint64_t seen_pip_ = 0, seen_main_ = 0;
    std::uint64_t aborts_ = 0, captures_ = 0;
};

// The preview target one burst renders. It is latched when the burst arms and
// re-published unchanged for every Settling / Capturing frame of that burst,
// so the temporal history the settle frames build is for the captured pose.
// A request that moved meanwhile is reported, and a follow-up burst captures
// it with its own full settle.
template <class Target>
class BurstTargetLatch {
public:
    void arm(std::uint32_t burst_id, const Target& target, std::uint64_t fingerprint) noexcept {
        burst_id_ = burst_id;
        target_ = target;
        fingerprint_ = fingerprint;
        armed_ = true;
    }
    void clear() noexcept { armed_ = false; }
    bool armed() const noexcept { return armed_; }
    std::uint32_t burst_id() const noexcept { return burst_id_; }
    // The target to publish for `burst_id` (null when that burst was never
    // latched). `moved`: the live request differs from the latched one.
    const Target* held(std::uint32_t burst_id, std::uint64_t live_fingerprint,
                       bool& moved) const noexcept {
        moved = false;
        if (!armed_ || burst_id != burst_id_)
            return nullptr;
        moved = live_fingerprint != fingerprint_;
        return &target_;
    }

private:
    Target target_{};
    std::uint64_t fingerprint_ = 0;
    std::uint32_t burst_id_ = 0;
    bool armed_ = false;
};

// Cheap 64-bit FNV-1a over the state a capture depends on. Doubles are
// quantized so float noise below `epsilon` never dirties the preview.
class Fingerprint {
public:
    Fingerprint& add(std::uint64_t value) noexcept {
        for (int i = 0; i < 8; ++i) {
            hash_ ^= (value >> (8 * i)) & 0xffu;
            hash_ *= 1099511628211ull;
        }
        return *this;
    }
    Fingerprint& add(double value, double epsilon = 1e-4) noexcept {
        if (!std::isfinite(value))
            return add(std::uint64_t(0x7ff8000000000001ull));
        const double q = std::round(value / epsilon);
        return add(std::uint64_t(std::int64_t(std::clamp(q, -9.0e18, 9.0e18))));
    }
    std::uint64_t value() const noexcept { return hash_; }

private:
    std::uint64_t hash_ = 1469598103934665603ull;
};

// Everything outside the camera that changes what the preview shows. Each
// field is a sequence, revision or hash the caller reads from its published
// snapshot; any change recaptures. ImGui-only overlays (the aspect matte and
// the guides) are drawn over the texture and never belong here.
struct PipSceneInputs {
    std::uint32_t scene_sequence = 0;    // DLYSCN01 props, lights, characters
    std::uint32_t rig_sequence = 0;      // DLYRIG01 poses
    std::uint32_t stage_fx_sequence = 0; // DLYFX001 cues
    std::uint32_t fx_filter_sequence = 0, fx_filter_revision = 0; // DLYFXF01
    std::uint64_t live_drag = 0; // in-flight gizmo / light / bone / IK override values
    std::uint64_t cinema = 0;    // Look-At, Shake and Rack Focus settings
    std::uint64_t look = 0;      // appearance, exposure pin, DOF, debug view, confetti
};

inline Fingerprint& add_scene(Fingerprint& print, const PipSceneInputs& in) noexcept {
    return print.add(std::uint64_t(in.scene_sequence))
        .add(std::uint64_t(in.rig_sequence))
        .add(std::uint64_t(in.stage_fx_sequence))
        .add(std::uint64_t(in.fx_filter_sequence) << 32 | in.fx_filter_revision)
        .add(in.live_drag)
        .add(in.cinema)
        .add(in.look);
}

// Whether a capture is not allowed now. A burst armed under any of these
// would be refused by the view callback (it renders the PiP camera only for
// the paused, unattached, panel-owned manual camera), so Present never arms.
struct PipSuspendInputs {
    bool playing = false, busy = false, ready = true, recording = false;
    bool bone_picker = false, object_picker = false, panel_owner = true, focused = true;
    bool paused = true, stage = false, attach_preview = false;
    bool manual_active = true;     // the editor's manual camera is live
    bool collab_following = false; // Stage Collab Follow rides a peer's camera
};

inline bool pip_suspended(const PipSuspendInputs& in) noexcept {
    return in.playing || in.busy || !in.ready || in.recording || in.bone_picker ||
           in.object_picker || !in.panel_owner || !in.focused || (!in.paused && !in.stage) ||
           in.attach_preview || !in.manual_active || in.collab_following;
}

// The shot clock the preview evaluates at: a live playhead scrub wins, then
// the running Anim clock, then the Anim timeline's playhead while it drives
// the shot (Stage, the Anim dock, or a timeline with content), else the
// Replay playhead (the Replay transport, Timeline and Curves).
struct PipClockInputs {
    bool scrubbing = false;
    double scrub_time = 0;
    bool anim_running = false;
    double anim_time = 0;
    bool timeline_drives = false;
    bool has_timeline = false;
    double timeline_playhead = 0;
    double replay_playhead = 0;
};

inline double select_pip_clock(const PipClockInputs& in) noexcept {
    const auto finite_or = [](double value, double fallback) {
        return std::isfinite(value) ? value : fallback;
    };
    const double replay = finite_or(in.replay_playhead, 0.0);
    if (in.scrubbing)
        return finite_or(in.scrub_time, replay);
    if (in.anim_running)
        return finite_or(in.anim_time, replay);
    if (in.timeline_drives && in.has_timeline)
        return finite_or(in.timeline_playhead, replay);
    return replay;
}

// The time and cinema shaping of the preview target. The Master Shot is the
// delivered frame: every camera's segment takes the shot's Look-At / Shake /
// Rack Focus at the exact timeline time (as Anim Camera Lock and shot playback
// do), never the cut strip's remapped camera time. One camera or one key
// shapes only when it is the edited camera.
struct PipTargetTiming {
    double time = 0;
    bool apply_cinema = false;
};

inline PipTargetTiming pip_target_timing(PipSourceKind kind, double clock, double edit_time,
                                         bool edited_camera) noexcept {
    if (kind == PipSourceKind::Master)
        return {clock, true};
    if (kind == PipSourceKind::Keyframe)
        return {edit_time, edited_camera};
    return {clock, edited_camera};
}

// The Master preview always plays the cut-assembled shot; the Anim dock's
// edited-camera solo only changes the dock's own Camera Lock.
inline bool pip_master_uses_cuts(bool has_master, bool has_cuts) noexcept {
    return has_master && has_cuts;
}

struct SchedulerInput {
    double now_ms = 0;
    bool open = false;
    bool suspended = false;      // a capture is not allowed (playback, export, focus, ...)
    bool main_fly_orbit = false; // RMB fly / MMB orbit of the main viewport: defer
    bool main_drag = false;      // a main-viewport gizmo / bone / IK / light drag
    bool pip_drag = false;       // an in-PiP aim drag, wheel burst or playhead scrub
    std::uint64_t fingerprint = 0;
};

// The smart-live scheduler: 0 captures while nothing changes, ~9-13 Hz
// drag bursts while something is being dragged, and one crisp burst
// release_debounce_ms after the edit settles.
class PipDirtyScheduler {
public:
    explicit PipDirtyScheduler(const PipScheduleConfig& config = {}) noexcept
        : config_(config) {}
    const PipScheduleConfig& config() const noexcept { return config_; }
    void set_config(const PipScheduleConfig& config) noexcept { config_ = config; }

    void request_manual_refresh() noexcept { manual_ = true; }
    void mark_dirty() noexcept { dirty_ = true; }
    bool dirty() const noexcept { return dirty_; }
    bool trailing_pending() const noexcept { return trailing_; }
    bool manual_pending() const noexcept { return manual_; }
    unsigned idle_frames() const noexcept { return idle_frames_; }
    // A main-viewport Present that showed the live main camera.
    void note_live_main_frame() noexcept {
        if (live_main_frames_ < 0xffffu)
            ++live_main_frames_;
    }
    // The burst machine returned to Idle (finished or aborted).
    void note_burst_end(double now_ms) noexcept {
        last_burst_end_ms_ = now_ms;
        live_main_frames_ = 0;
    }
    void close() noexcept {
        dirty_ = trailing_ = was_dragging_ = streaming_ = false;
        manual_ = false;
        fingerprint_known_ = false;
        idle_frames_ = 0;
    }

    // Once per Present while the burst machine is Idle. `reclaim` turns true
    // exactly once when the preview has been idle idle_reclaim_frames.
    BurstPlan update(const SchedulerInput& in, bool& start, bool& reclaim) noexcept {
        start = false;
        reclaim = false;
        BurstPlan plan{};
        if (!in.open) {
            close();
            return plan;
        }
        if (!fingerprint_known_ || in.fingerprint != fingerprint_) {
            // A second change within the debounce window is a continuous edit
            // (a slider or a scrub without an explicit drag flag).
            if (fingerprint_known_ && in.now_ms - last_change_ms_ <= config_.release_debounce_ms)
                streaming_ = true;
            fingerprint_ = in.fingerprint;
            fingerprint_known_ = true;
            last_change_ms_ = in.now_ms;
            dirty_ = true;
        }
        if (streaming_ && in.now_ms - last_change_ms_ > config_.release_debounce_ms)
            streaming_ = false;
        const bool dragging = in.main_drag || in.pip_drag || streaming_;
        if (in.suspended || in.main_fly_orbit) {
            // Nothing is lost: the pending capture runs once the view is free.
            count_idle(reclaim);
            return plan;
        }
        if (manual_) {
            if (live_main_frames_ < 1) {
                count_idle(reclaim, true);
                return plan;
            }
            manual_ = dirty_ = trailing_ = was_dragging_ = false;
            return begin(plan, start, config_.final_settle_frames,
                         config_.final_restore_frames, true);
        }
        if (dragging) {
            was_dragging_ = true;
            trailing_ = false;
            const double interval = in.main_drag ? config_.main_drag_min_interval_ms
                                                 : config_.pip_drag_min_interval_ms;
            if (dirty_ && in.now_ms - last_burst_end_ms_ >= interval &&
                live_main_frames_ >= config_.min_live_main_frames) {
                dirty_ = false;
                return begin(plan, start, config_.drag_settle_frames,
                             config_.drag_restore_frames, false);
            }
            count_idle(reclaim, true);
            return plan;
        }
        if (was_dragging_) {
            was_dragging_ = false;
            trailing_ = true;
            // A gesture flag released now; an implicit stream already waited.
            release_deadline_ms_ = std::max(in.now_ms, last_change_ms_ +
                                                           config_.release_debounce_ms);
            if (!(in.main_drag || in.pip_drag) &&
                in.now_ms >= last_change_ms_ + config_.release_debounce_ms)
                release_deadline_ms_ = in.now_ms;
        }
        if (trailing_) {
            if (in.now_ms >= release_deadline_ms_ && live_main_frames_ >= 1) {
                trailing_ = dirty_ = false;
                return begin(plan, start, config_.final_settle_frames,
                             config_.final_restore_frames, true);
            }
            count_idle(reclaim, true);
            return plan;
        }
        if (dirty_ && live_main_frames_ >= 1) {
            dirty_ = false;
            return begin(plan, start, config_.final_settle_frames,
                         config_.final_restore_frames, true);
        }
        count_idle(reclaim, dirty_);
        return plan;
    }

private:
    BurstPlan begin(BurstPlan& plan, bool& start, unsigned settle, unsigned restore,
                    bool crisp) noexcept {
        plan.settle = settle;
        plan.restore = restore;
        plan.crisp = crisp;
        start = true;
        idle_frames_ = 0;
        return plan;
    }
    void count_idle(bool& reclaim, bool busy = false) noexcept {
        if (busy) {
            idle_frames_ = 0;
            return;
        }
        if (idle_frames_ < config_.idle_reclaim_frames && ++idle_frames_ == config_.idle_reclaim_frames)
            reclaim = true;
    }

    PipScheduleConfig config_{};
    bool dirty_ = false, trailing_ = false, was_dragging_ = false, manual_ = false;
    bool streaming_ = false, fingerprint_known_ = false;
    std::uint64_t fingerprint_ = 0;
    double last_change_ms_ = -1.0e18, last_burst_end_ms_ = -1.0e18;
    double release_deadline_ms_ = 0;
    unsigned live_main_frames_ = 0xffffu;
    unsigned idle_frames_ = 0;
};

// ---- views and lenses ---------------------------------------------------------------------

inline double shortest_degrees(double a, double b) noexcept {
    return std::abs(std::remainder(a - b, 360.0));
}

// The same-view mirror fast path: the preview camera is the main camera, so
// the finished main frame is downsampled directly (0 hidden frames).
inline bool pip_matches_main_view(const CameraPose& main_pose, double main_fov,
                                  const CameraPose& pip_pose, double pip_fov) noexcept {
    for (int i = 0; i < 3; ++i)
        if (!(std::abs(main_pose[std::size_t(i)] - pip_pose[std::size_t(i)]) < 1e-2))
            return false;
    for (int i = 3; i < 6; ++i)
        if (!(shortest_degrees(main_pose[std::size_t(i)], pip_pose[std::size_t(i)]) < .05))
            return false;
    return std::abs(main_fov - pip_fov) < .05;
}

// What the main view rendered last: while Anim Camera Lock drives it, the
// camera path pose before the shot's cinema shaping and the time it was
// shaped at, so a preview of that camera can still take the mirror path.
struct MainViewSource {
    bool locked = false;  // Anim Camera Lock produced the main pose
    bool shaped = false;  // and Look-At / Shake moved it
    CameraPose pose{};    // the pose before shaping
    double time = 0;
};

// The same-view mirror test on the poses the two views really render. A
// shaped preview mirrors only a main view shaped the same way (the locked
// camera path at the same time); an unshaped one compares the live pose.
inline bool pip_same_view(bool manual_active, const CameraPose& main_pose, double main_fov,
                          const MainViewSource& main_source, const CameraPose& pip_pose,
                          double pip_fov, double pip_time, bool pip_shaped) noexcept {
    if (!manual_active)
        return false;
    if (pip_shaped) {
        return main_source.locked && main_source.shaped &&
               std::abs(main_source.time - pip_time) < 1e-3 &&
               pip_matches_main_view(main_source.pose, main_fov, pip_pose, pip_fov);
    }
    return !(main_source.locked && main_source.shaped) &&
           pip_matches_main_view(main_pose, main_fov, pip_pose, pip_fov);
}

// Horizontal FOV the view callback renders for `pose` (bridge_win.cpp's
// manual-camera lens): a captured lens scale wins; otherwise the pinned lens
// re-fit to the framing channel when the aspect channel is live.
inline double pip_horizontal_fov(const CameraPose& pose, double lens_scale, double pinned_fov,
                                 double pinned_aspect, bool aspect_channel) noexcept {
    constexpr double pi = 3.14159265358979323846;
    double fov = pinned_fov;
    if (lens_scale > 0.0)
        fov = aspect_channel ? 2 * 180 / pi * std::atan(lens_scale * pose[6])
                             : 360 / pi * std::atan(lens_scale);
    else if (aspect_channel && pinned_aspect > 0.01)
        fov = 2 * 180 / pi * std::atan(std::tan(pinned_fov * pi / 360) * pose[6] / pinned_aspect);
    if (!std::isfinite(fov))
        fov = std::isfinite(pinned_fov) && pinned_fov > 1 ? pinned_fov : 90.0;
    return std::clamp(fov, 2.0, 178.0);
}

// The framing channel that makes the pinned main lens render the preview's
// horizontal FOV (Jump: the main viewport becomes the PiP camera).
inline double framing_for_fov(double horizontal_fov, double pinned_fov,
                              double pinned_aspect) noexcept {
    constexpr double pi = 3.14159265358979323846;
    const double base = std::tan(pinned_fov * pi / 360);
    if (!(base > 1e-6) || !(pinned_aspect > .01) || !std::isfinite(horizontal_fov))
        return 0.0;
    const double framing = std::tan(std::clamp(horizontal_fov, 2.0, 178.0) * pi / 360) /
                           base * pinned_aspect;
    return std::isfinite(framing) ? std::clamp(framing, kMinFraming, kMaxFraming) : 0.0;
}

// The optimistic in-PiP offset on top of the evaluated camera.
inline void apply_drag_offset(CameraPose& pose, double dpitch, double dyaw,
                              double zoom_factor) noexcept {
    pose[3] = std::clamp(pose[3] + dpitch, -89.0, 89.0);
    pose[4] = std::remainder(pose[4] + dyaw, 360.0);
    if (zoom_factor > 0.0 && std::isfinite(zoom_factor))
        pose[6] = std::clamp(pose[6] * zoom_factor, kMinFraming, kMaxFraming);
}

// Output texture size for a back buffer and the PiP image width on screen.
inline void pip_output_size(unsigned bb_width, unsigned bb_height, float display_width,
                            unsigned& out_w, unsigned& out_h) noexcept {
    const double aspect = bb_width && bb_height ? double(bb_width) / double(bb_height) : 16.0 / 9.0;
    double w = std::isfinite(display_width) && display_width > 0 ? double(display_width) : 640.0;
    w = std::clamp(std::round(w / kOutQuantum) * kOutQuantum, double(kOutMinWidth),
                   double(kOutMaxWidth));
    double h = std::round(w / aspect);
    if (h > kOutMaxHeight) {
        h = kOutMaxHeight;
        w = std::max(double(kOutMinWidth), std::round(h * aspect));
    }
    h = std::clamp(h, double(kOutMinHeight), double(kOutMaxHeight));
    out_w = unsigned(w);
    out_h = unsigned(h);
}

// ---- the filmmaker edit rule ---------------------------------------------------------------

enum class PipEditStatus : std::uint8_t {
    EditKey = 0,  // nudge an existing key (op 0)
    InsertKey,    // insert a key at the playhead, then nudge it (op 1)
    NoKeys,       // the camera has no key yet
    InsideBlend,  // the playhead is inside a cross-camera cut blend
    Attach,       // the key / segment is an Attach camera
    ViewOnly,     // a read-only Collab guest
    Unavailable,  // nothing to edit (no shot, bad source)
};

struct PipEditContext {
    PipSourceKind kind = PipSourceKind::Master;
    std::uint32_t source_id = 0; // camera id (CameraTrack) or key index (Keyframe)
    std::uint32_t cam_id = 0;    // the owning camera (Master: the playing cut's camera)
    const double* key_times = nullptr;
    std::size_t key_count = 0;
    // Per-key Attach flags when known (the edited camera); nullptr otherwise.
    const std::uint32_t* key_sources = nullptr;
    double time = 0;
    bool in_cut_blend = false;
    bool view_only = false;
};

struct PipEditResolution {
    PipEditStatus status = PipEditStatus::Unavailable;
    std::uint32_t cam_id = 0;
    std::uint32_t key_index = 0;
    double key_time = 0;    // the key edited (op 0)
    double insert_time = 0; // the new key's time (op 1)
};

inline PipEditResolution resolve_pip_edit(const PipEditContext& c) noexcept {
    PipEditResolution r;
    r.cam_id = c.cam_id;
    if (c.view_only) {
        r.status = PipEditStatus::ViewOnly;
        return r;
    }
    if (c.cam_id >= kMaxCameras) {
        r.status = PipEditStatus::Unavailable;
        return r;
    }
    if (!c.key_times || c.key_count == 0) {
        r.status = PipEditStatus::NoKeys;
        return r;
    }
    const auto attach = [&](std::size_t i) { return c.key_sources && c.key_sources[i] == 1u; };
    const auto edit = [&](std::size_t i) {
        r.key_index = std::uint32_t(i);
        r.key_time = c.key_times[i];
        r.status = attach(i) ? PipEditStatus::Attach : PipEditStatus::EditKey;
        return r;
    };
    if (c.kind == PipSourceKind::Keyframe) {
        if (c.source_id >= c.key_count) {
            r.status = PipEditStatus::Unavailable;
            return r;
        }
        return edit(c.source_id);
    }
    if (c.kind == PipSourceKind::Master && c.in_cut_blend) {
        r.status = PipEditStatus::InsideBlend;
        return r;
    }
    if (c.key_count == 1)
        return edit(0); // a static camera stays static: always Key 1
    if (!std::isfinite(c.time)) {
        r.status = PipEditStatus::Unavailable;
        return r;
    }
    std::size_t nearest = 0;
    double best = std::abs(c.time - c.key_times[0]);
    for (std::size_t i = 1; i < c.key_count; ++i) {
        const double distance = std::abs(c.time - c.key_times[i]);
        if (distance < best) {
            best = distance;
            nearest = i;
        }
    }
    if (best <= kKeySnapEpsilon)
        return edit(nearest);
    // Between keys (or past either end): the segment's owning key decides
    // whether this is an Attach segment.
    std::size_t owner = 0;
    for (std::size_t i = 0; i < c.key_count; ++i)
        if (c.key_times[i] <= c.time)
            owner = i;
    if (attach(owner)) {
        r.status = PipEditStatus::Attach;
        r.key_index = std::uint32_t(owner);
        r.key_time = c.key_times[owner];
        return r;
    }
    r.status = PipEditStatus::InsertKey;
    r.insert_time = std::clamp(c.time, 0.0, kMaxInsertTime);
    return r;
}

// ---- PipCameraEdit (EditorAction 245) -----------------------------------------------------
//   value: camera id 0..7
//   op 0 kPipOpEditKey:  pose = {0, key_index, dpitch, dyaw, zoom, merge_token, key_time}
//   op 1 kPipOpInsertAndEdit: pose = {1, time_s, dpitch, dyaw, zoom, merge_token, 0}
// zoom 0 leaves the framing alone, else multiplies it (0.25..4). merge_token
// 0 is one standalone Undo step; a positive token coalesces a wheel burst.

inline bool whole(double value) noexcept {
    return std::isfinite(value) && value == std::floor(value);
}

inline bool valid_pip_camera_edit(double value, const CameraPose& pose) noexcept {
    for (double part : pose)
        if (!std::isfinite(part))
            return false;
    if (!whole(value) || value < 0 || value >= kMaxCameras || !whole(pose[0]))
        return false;
    const double dpitch = pose[2], dyaw = pose[3], zoom = pose[4], token = pose[5];
    if (std::abs(dpitch) > kMaxDeltaPitch || std::abs(dyaw) > kMaxDeltaYaw)
        return false;
    if (zoom != 0.0 && (zoom < kMinZoomFactor || zoom > kMaxZoomFactor))
        return false;
    if (!whole(token) || token < 0 || token > double(kMaxMergeToken))
        return false;
    if (dpitch == 0.0 && dyaw == 0.0 && (zoom == 0.0 || zoom == 1.0))
        return false; // nothing to change
    if (pose[0] == kPipOpEditKey)
        return whole(pose[1]) && pose[1] >= 0 && pose[1] < double(NativePath::max_camera_keys) &&
               pose[6] >= 0 && pose[6] <= kMaxInsertTime;
    if (pose[0] == kPipOpInsertAndEdit)
        return pose[1] >= 0 && pose[1] <= kMaxInsertTime && pose[6] == 0.0;
    return false;
}

inline bool encode_pip_camera_edit(const PipEditResolution& target, double dpitch, double dyaw,
                                   double zoom_factor, std::uint32_t merge_token, double& value,
                                   CameraPose& pose) noexcept {
    pose = CameraPose{};
    value = double(target.cam_id);
    if (target.status == PipEditStatus::EditKey) {
        pose = {double(kPipOpEditKey), double(target.key_index), dpitch, dyaw, zoom_factor,
                double(merge_token), target.key_time};
    } else if (target.status == PipEditStatus::InsertKey) {
        pose = {double(kPipOpInsertAndEdit), target.insert_time, dpitch, dyaw, zoom_factor,
                double(merge_token), 0.0};
    } else {
        return false;
    }
    return valid_pip_camera_edit(value, pose);
}

// ---- in-PiP gesture math -------------------------------------------------------------------

// Degrees per pixel for an RMB aim drag: dragging across the whole image
// turns about the visible horizontal FOV ("grab the frame"); Ctrl is fine.
inline double aim_degrees_per_pixel(double pip_fov, float image_width, bool fine) noexcept {
    const double width = std::max(double(image_width), 120.0);
    const double fov = std::isfinite(pip_fov) && pip_fov > 1 ? pip_fov : 90.0;
    return fov / width * (fine ? .25 : 1.0);
}

// How one frame of an in-PiP RMB aim drag ends. It is decided before any of
// the frame's mouse counts are consumed: Escape or an interruption cancels
// (nothing is sent), a released button commits the pose held before the
// release, and only a held button keeps turning.
enum class AimFrameEnd : std::uint8_t { Continue = 0, Commit, Cancel };

inline AimFrameEnd aim_frame_end(bool escape, bool interrupted, bool released) noexcept {
    if (escape || interrupted)
        return AimFrameEnd::Cancel;
    return released ? AimFrameEnd::Commit : AimFrameEnd::Continue;
}

// Framing factor for `notches` of the wheel. The framing channel scales the
// view's tangent, so wheel up (a smaller factor) zooms in to a narrower FOV.
inline double wheel_zoom_factor(double notches, bool fine) noexcept {
    if (!std::isfinite(notches))
        return 1.0;
    return std::pow(.92, std::clamp(notches, -24.0, 24.0) * (fine ? .25 : 1.0));
}

// ---- floating window geometry --------------------------------------------------------------

struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float width() const noexcept { return x1 - x0; }
    float height() const noexcept { return y1 - y0; }
    bool empty() const noexcept { return !(x1 > x0 && y1 > y0); }
    bool contains(float x, float y, float pad = 0) const noexcept {
        return !empty() && x >= x0 - pad && x <= x1 + pad && y >= y0 - pad && y <= y1 + pad;
    }
    bool overlaps(const Rect& o) const noexcept {
        return !empty() && !o.empty() && x0 < o.x1 && o.x0 < x1 && y0 < o.y1 && o.y0 < y1;
    }
};

// Raw 16:9 picture-only camera viewport (Kara 12-18: no header or footer chrome,
// 400 px default width, 280..960 px resize bounds, 8 px viewport margin).
constexpr float kHeaderHeight = 0.0f, kFooterHeight = 0.0f;
constexpr float kDefaultWidth = 400.0f, kMinWidth = 280.0f, kMaxWidth = 960.0f;
constexpr float kMargin = 8.0f;

inline float clamp_window_width(float width, float display_w, float scale) noexcept {
    const float high = std::max(kMinWidth * scale, std::min(kMaxWidth * scale, display_w - 2.0f * kMargin * scale));
    return std::clamp(width, kMinWidth * scale, high);
}

// The window's full height for an image of `width` at the view's aspect.
inline float window_height(float width, float view_aspect, float scale) noexcept {
    const float aspect = std::isfinite(view_aspect) && view_aspect > .2f ? view_aspect : 16.0f / 9.0f;
    return std::round(width / aspect) + (kHeaderHeight + kFooterHeight) * scale;
}

// Keep the window on screen below `top_guard` and above `bottom_guard`.
inline void clamp_window(float& x, float& y, float w, float h, float display_w, float display_h,
                         float scale, float top_guard, float bottom_guard) noexcept {
    const float pad = kMargin * scale;
    x = std::clamp(x, pad, std::max(pad, display_w - w - pad));
    y = std::clamp(y, top_guard, std::max(top_guard, display_h - bottom_guard - h));
}

// Default top-right placement (aligned with right edge of top rail at x = display_w - 59 - w, y = 85),
// stepped left of `avoid` when they would overlap.
inline Rect default_window(float display_w, float display_h, float scale, float view_aspect,
                           bool studio, const Rect& avoid) noexcept {
    const float w = clamp_window_width(kDefaultWidth * scale, display_w, scale);
    const float h = window_height(w, view_aspect, scale);
    float x = display_w - w - (studio ? kMargin : 59.0f) * scale;
    float y = studio ? kMargin * scale : 85.0f * scale;
    Rect r{x, y, x + w, y + h};
    if (r.overlaps(avoid)) {
        x = avoid.x0 - w - kMargin * scale;
        r = {x, y, x + w, y + h};
    }
    clamp_window(r.x0, r.y0, w, h, display_w, display_h, scale, kMargin * scale, kMargin * scale);
    r.x1 = r.x0 + w;
    r.y1 = r.y0 + h;
    return r;
}

} // namespace dolly::camera_pip
