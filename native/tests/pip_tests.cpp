// Camera-preview PiP (B-16) and boundless RMB mouse-look: the engine-free
// core (burst state machine and watchdog, smart-live scheduler, same-view
// mirror, lens math, the filmmaker edit rule, the PipCameraEdit payload,
// gesture math and window geometry), the Present <-> view-callback handoff,
// the boundless look controller, and the real DX11 freeze / restore /
// downsample passes on WARP (8-bit, sRGB, 10-bit, scRGB FP16 and MSAA).
#include "dolly_boundless_look.hpp"
#include "dolly_camera_pip.hpp"
#include "dolly_camera_pip_dx11.hpp"
#include "dolly_camera_pip_runtime.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace pip = dolly::camera_pip;
namespace look = dolly::boundless_look;

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

bool close_to(double a, double b, double eps = 1e-6) {
    return std::abs(a - b) <= eps;
}

// ------------------------------------------------------------ frame overrides
void override_tests() {
    expect(pip::parse_frame_override(nullptr, 4, 2) == 2, "no override keeps the default");
    expect(pip::parse_frame_override("", 4, 2) == 2, "empty override keeps the default");
    expect(pip::parse_frame_override("3", 4, 2) == 3, "a whole override applies");
    expect(pip::parse_frame_override("0", 4, 2) == 0, "zero is a valid override");
    expect(pip::parse_frame_override("5", 4, 2) == 2, "an override above the maximum is ignored");
    expect(pip::parse_frame_override("-1", 4, 2) == 2 && pip::parse_frame_override("1.5", 4, 2) == 2 &&
               pip::parse_frame_override("x", 4, 2) == 2 &&
               pip::parse_frame_override("99999999999", 4, 2) == 2,
           "malformed overrides are ignored");
    const auto config = pip::with_frame_overrides({}, "0", "0");
    expect(config.final_settle_frames == 0 && config.final_restore_frames == 0 &&
               config.drag_settle_frames == 0 && config.drag_restore_frames == 0,
           "the drag budget never exceeds the crisp one");
    const auto defaults = pip::with_frame_overrides({}, nullptr, nullptr);
    expect(defaults.final_settle_frames == 2 && defaults.final_restore_frames == 2 &&
               defaults.drag_settle_frames == 1 && defaults.drag_restore_frames == 2,
           "default K / R budgets");
    const auto widest = pip::with_frame_overrides({}, nullptr, "4");
    expect(widest.final_restore_frames == 4 && widest.drag_restore_frames == 4,
           "a restore override of 4 sets both the crisp and the drag budget");
    const auto three = pip::with_frame_overrides({}, nullptr, "3");
    expect(three.final_restore_frames == 3 && three.drag_restore_frames == 3,
           "a restore override of 3 also widens the drag budget");
    const auto too_wide = pip::with_frame_overrides({}, nullptr, "5");
    expect(too_wide.final_restore_frames == 2 && too_wide.drag_restore_frames == 2,
           "a restore override above 4 is ignored");
    const auto one = pip::with_frame_overrides({}, nullptr, "1");
    expect(one.final_restore_frames == 1 && one.drag_restore_frames == 1,
           "a lower restore override also caps the drag budget");
    const auto bad = pip::with_frame_overrides({}, nullptr, "x");
    expect(bad.final_restore_frames == 2 && bad.drag_restore_frames == 2,
           "a malformed restore override keeps both defaults");
}

// ------------------------------------------------------------ burst machine
// A fake view callback: every Present the game rendered one view, either the
// PiP camera (while the machine asked for it) or the main camera.
struct FakeView {
    std::uint32_t burst = 0;
    std::uint64_t pip_frames = 0, main_frames = 0;
    void render(const pip::PipBurstMachine& m) {
        if (m.override_active()) {
            burst = m.burst_id();
            ++pip_frames;
        } else {
            ++main_frames;
        }
    }
};

void burst_tests() {
    {
        pip::PipBurstMachine m;
        FakeView view;
        expect(m.idle() && !m.override_active(), "a new machine is idle");
        expect(m.start({2, 1, true}, view.pip_frames, view.main_frames), "Idle starts a burst");
        expect(!m.start({2, 1, true}, 0, 0), "a running burst cannot restart");
        auto a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.snapshot_main && !a.restore_main && !a.skip_effects && !a.capture,
               "Arming freezes the finished main frame");
        expect(m.state() == pip::PipBurstState::Settling && m.override_active(),
               "Arming hands the next view to the PiP camera");
        int settles = 0, captures = 0, restores = 0;
        for (int frame = 0; frame < 12 && !m.idle(); ++frame) {
            view.render(m);
            a = m.step(false, view.burst, view.pip_frames, view.main_frames);
            expect(a.restore_main, "every hidden frame restores the main frame");
            if (a.capture)
                ++captures;
            else if (m.state() == pip::PipBurstState::Restoring || a.finished)
                ++restores;
            else
                ++settles;
            expect(!a.aborted, "a confirmed burst never aborts");
        }
        expect(m.idle() && captures == 1 && m.captures() == 1, "one capture per burst");
        expect(settles == 2, "K = 2 settle frames");
        expect(restores >= 1, "R = 1 restore frame");
        expect(m.aborts() == 0, "no aborts");
    }
    {
        // K = 1, R = 2 (the default drag burst): both confirmed main views
        // after the capture stay frozen before the burst returns to Idle.
        pip::PipBurstMachine m;
        FakeView view;
        m.start({1, 2, false}, 0, 0);
        m.step(false, 0, 0, 0);
        view.render(m);
        auto a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.restore_main && a.skip_effects && m.state() == pip::PipBurstState::Capturing,
               "R = 2: the settle frame is hidden");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.capture && a.restore_main && !a.finished &&
                   m.state() == pip::PipBurstState::Restoring && !m.override_active(),
               "R = 2: the capture frame hands the view back to the main camera");
        // An unconfirmed Present (no main view yet) does not count.
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.restore_main && !a.finished && m.restore_remaining() == 2,
               "R = 2: an unconfirmed main view stays frozen and does not count");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.restore_main && !a.finished && m.state() == pip::PipBurstState::Restoring &&
                   m.restore_remaining() == 1,
               "R = 2: the first confirmed main view stays frozen");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.restore_main && a.finished && m.idle(),
               "R = 2: the second confirmed main view stays frozen, then Idle");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(!a.restore_main && !a.capture, "R = 2: the live main frame shows after the burst");
        expect(m.aborts() == 0, "R = 2: no aborts");
    }
    {
        // K = 1, R = 0 (only via DOLLY_PIP_RESTORE_FRAMES=0): capture then
        // straight to Idle.
        pip::PipBurstMachine m;
        FakeView view;
        m.start({1, 0, false}, 0, 0);
        m.step(false, 0, 0, 0);
        view.render(m);
        auto a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(!a.capture && a.skip_effects && m.state() == pip::PipBurstState::Capturing,
               "the settle frame skips effects");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.capture && a.finished && m.idle(), "R = 0 finishes on the capture frame");
    }
    {
        // Watchdog: the view callback never confirms (a loading screen).
        pip::PipBurstMachine m;
        m.start({2, 1, true}, 0, 0);
        m.step(false, 0, 0, 0);
        pip::FrameAction a{};
        int frames = 0;
        while (!m.idle() && frames < 20) {
            a = m.step(false, 0, 0, 0);
            ++frames;
        }
        expect(a.aborted && frames == int(pip::kMaxWaitFrames) && m.aborts() == 1,
               "an unconfirmed burst aborts after kMaxWaitFrames");
        expect(a.restore_main, "a watchdog abort still restores the main frame");
    }
    {
        // A stale burst id is not a confirmation.
        pip::PipBurstMachine m;
        m.start({1, 0, false}, 0, 0);
        m.step(false, 0, 0, 0);
        const auto a = m.step(false, m.burst_id() + 7, 5, 0);
        expect(!a.capture && m.state() == pip::PipBurstState::Settling && m.wait_frames() == 1,
               "another burst's view does not settle this one");
    }
    {
        // Suspension mid-burst aborts at once and restores the main frame.
        pip::PipBurstMachine m;
        FakeView view;
        m.start({2, 1, true}, 0, 0);
        m.step(false, 0, 0, 0);
        view.render(m);
        const auto a = m.step(true, view.burst, view.pip_frames, view.main_frames);
        expect(a.aborted && a.restore_main && a.skip_effects && m.idle() && !m.override_active(),
               "a suspend aborts and restores");
        pip::PipBurstMachine arming;
        arming.start({2, 1, true}, 0, 0);
        const auto b = arming.step(true, 0, 0, 0);
        expect(b.aborted && !b.restore_main, "an Arming abort has nothing to restore");
        expect(!m.reset(), "reset of an idle machine reports nothing");
        m.start({1, 0, false}, 0, 0);
        expect(m.reset() && m.idle(), "reset drops a running burst");
    }
    {
        // Restoring waits for a main-camera view, with the same watchdog.
        pip::PipBurstMachine m;
        FakeView view;
        m.start({0, 2, true}, 0, 0);
        auto a = m.step(false, 0, 0, 0);
        expect(a.snapshot_main && m.state() == pip::PipBurstState::Capturing && m.override_active(),
               "K = 0 arms straight into Capturing");
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(!a.capture && m.wait_frames() == 1, "K = 0 still waits for a confirmed PiP view");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.capture && m.state() == pip::PipBurstState::Restoring,
               "K = 0 captures the first confirmed PiP view");
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(!a.finished && m.wait_frames() == 1, "Restoring waits for a main view");
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        view.render(m);
        a = m.step(false, view.burst, view.pip_frames, view.main_frames);
        expect(a.finished && m.idle(), "R = 2 main views finish the burst");
    }
    {
        // Burst ids never wrap to 0 (0 is "no burst" for the view callback).
        pip::PipBurstMachine m;
        for (int i = 0; i < 3; ++i) {
            m.start({1, 0, false}, 0, 0);
            expect(m.burst_id() != 0, "burst ids are never 0");
            m.reset();
        }
    }
}

// ------------------------------------------------------------ scheduler
void scheduler_tests() {
    pip::PipDirtyScheduler s;
    bool start = false, reclaim = false;
    pip::SchedulerInput in{};
    in.open = true;
    in.fingerprint = 1;
    // A fresh open captures once (crisp).
    auto plan = s.update(in, start, reclaim);
    expect(start && plan.crisp && plan.settle == 2 && plan.restore == 2, "opening captures once");
    s.note_burst_end(in.now_ms);
    // Nothing changes: no captures at all.
    int captures = 0;
    for (int i = 0; i < 300; ++i) {
        in.now_ms += 16;
        s.note_live_main_frame();
        s.update(in, start, reclaim);
        captures += start;
        if (reclaim)
            expect(i + 1 == int(pip::kIdleReclaimFrames), "reclaim fires after the idle budget");
    }
    expect(captures == 0, "0 captures while idle");
    // A discrete change captures once.
    in.fingerprint = 2;
    in.now_ms += 1000;
    plan = s.update(in, start, reclaim);
    expect(start && plan.crisp, "a discrete edit captures crisply");
    s.note_burst_end(in.now_ms);
    // A main-viewport drag: ~9 Hz, never back to back.
    in.main_drag = true;
    double first = -1, last = -1;
    captures = 0;
    for (int i = 0; i < 60; ++i) { // ~1 s at 60 Hz
        in.now_ms += 1000.0 / 60.0;
        in.fingerprint = 100 + std::uint64_t(i);
        s.note_live_main_frame();
        plan = s.update(in, start, reclaim);
        if (start) {
            expect(!plan.crisp && plan.settle == 1 && plan.restore == 2,
                   "drag bursts are cheap but still flush main-camera culling");
            if (last >= 0)
                expect(in.now_ms - last >= 110 - 1e-6, "main-drag bursts respect 110 ms");
            if (first < 0)
                first = in.now_ms;
            last = in.now_ms;
            ++captures;
            s.note_burst_end(in.now_ms);
        }
    }
    expect(captures >= 6 && captures <= 10, "a main drag captures at ~9 Hz");
    // Release: one crisp capture ~150 ms after the edit settles.
    in.main_drag = false;
    const double released = in.now_ms;
    bool crisp = false;
    for (int i = 0; i < 30 && !crisp; ++i) {
        in.now_ms += 1000.0 / 60.0;
        s.note_live_main_frame();
        plan = s.update(in, start, reclaim);
        if (start) {
            // A catch-up drag burst may still run; the crisp one waits.
            crisp = plan.crisp;
            if (crisp)
                expect(in.now_ms - released >= 150 - 17, "the trailing capture waits for the debounce");
            s.note_burst_end(in.now_ms);
        }
    }
    expect(crisp, "a trailing crisp capture follows the drag");
    // A PiP drag: ~13 Hz.
    in.pip_drag = true;
    captures = 0;
    for (int i = 0; i < 60; ++i) {
        in.now_ms += 1000.0 / 60.0;
        in.fingerprint = 500 + std::uint64_t(i);
        s.note_live_main_frame();
        s.update(in, start, reclaim);
        if (start) {
            ++captures;
            s.note_burst_end(in.now_ms);
        }
    }
    expect(captures >= 10 && captures <= 14, "a PiP drag captures at ~13 Hz");
    in.pip_drag = false;
    // Fly / orbit never captures, and never loses the pending capture.
    in.main_fly_orbit = true;
    in.fingerprint = 9999;
    captures = 0;
    for (int i = 0; i < 120; ++i) {
        in.now_ms += 16;
        s.note_live_main_frame();
        s.update(in, start, reclaim);
        captures += start;
    }
    expect(captures == 0, "fly / orbit defers every capture");
    in.main_fly_orbit = false;
    bool caught_up = false;
    for (int i = 0; i < 30 && !caught_up; ++i) {
        in.now_ms += 16;
        s.note_live_main_frame();
        s.update(in, start, reclaim);
        caught_up = start;
    }
    expect(caught_up, "the deferred capture runs once the view is free");
    s.note_burst_end(in.now_ms);
    // Suspended: nothing; manual refresh then captures crisply.
    in.suspended = true;
    s.request_manual_refresh();
    s.update(in, start, reclaim);
    expect(!start && s.manual_pending(), "suspension holds a manual refresh");
    in.suspended = false;
    s.update(in, start, reclaim);
    expect(!start && s.manual_pending(),
           "Refresh waits for one live main frame so frozen_ never snapshots a hidden PiP frame");
    s.note_live_main_frame();
    plan = s.update(in, start, reclaim);
    expect(start && plan.crisp && !s.manual_pending(), "Refresh captures crisply after a live main frame");
    s.note_burst_end(in.now_ms);
    // Live main frames gate drag bursts (the main view must breathe).
    pip::PipDirtyScheduler g;
    pip::SchedulerInput d{};
    d.open = true;
    d.pip_drag = true;
    d.fingerprint = 1;
    g.update(d, start, reclaim);
    g.note_burst_end(0);
    d.now_ms = 1000;
    d.fingerprint = 2;
    g.update(d, start, reclaim);
    expect(!start, "a drag burst waits for live main frames");
    for (int i = 0; i < 3; ++i)
        g.note_live_main_frame();
    d.now_ms += 1;
    d.fingerprint = 3;
    g.update(d, start, reclaim);
    expect(start, "three live main frames allow the next drag burst");
    // Closing resets.
    d.open = false;
    g.update(d, start, reclaim);
    expect(!start && !g.dirty() && !g.trailing_pending(), "closing clears the scheduler");
    // Implicit streaming (slider without a drag flag) is a drag.
    pip::PipDirtyScheduler st;
    pip::SchedulerInput t{};
    t.open = true;
    t.fingerprint = 1;
    st.update(t, start, reclaim);
    st.note_burst_end(0);
    int stream_captures = 0;
    for (int i = 0; i < 30; ++i) {
        t.now_ms += 16;
        t.fingerprint = 10 + std::uint64_t(i);
        st.note_live_main_frame();
        const auto p = st.update(t, start, reclaim);
        if (start) {
            ++stream_captures;
            if (i > 2)
                expect(!p.crisp, "a streaming edit captures drag bursts");
            st.note_burst_end(t.now_ms);
        }
    }
    expect(stream_captures <= 8, "a streaming edit is rate limited");
    // Fingerprint quantization ignores float noise.
    expect(pip::Fingerprint().add(1.00001, 1e-3).value() ==
               pip::Fingerprint().add(1.00002, 1e-3).value(),
           "sub-epsilon noise does not dirty");
    expect(pip::Fingerprint().add(1.0, 1e-3).value() != pip::Fingerprint().add(1.01, 1e-3).value(),
           "a real change dirties");
    expect(pip::Fingerprint().add(std::nan("")).value() ==
               pip::Fingerprint().add(std::nan("")).value(),
           "NaN hashes stably");
}

// ------------------------------------------------------------ views and lenses
void lens_tests() {
    const dolly::CameraPose a{10, 20, 30, 5, 170, 0, 1.6};
    dolly::CameraPose b = a;
    expect(pip::pip_matches_main_view(a, 90, b, 90), "identical views mirror");
    b[4] = -190; // the same yaw
    expect(pip::pip_matches_main_view(a, 90, b, 90), "wrapped yaw still mirrors");
    b = a;
    b[0] += .02;
    expect(!pip::pip_matches_main_view(a, 90, b, 90), "a moved camera does not mirror");
    b = a;
    expect(!pip::pip_matches_main_view(a, 90, b, 90.1), "another FOV does not mirror");
    b[3] += .1;
    expect(!pip::pip_matches_main_view(a, 90, b, 90), "another pitch does not mirror");

    // Pinned lens, no aspect channel: the pinned FOV.
    dolly::CameraPose p{0, 0, 0, 0, 0, 0, 1.6};
    expect(close_to(pip::pip_horizontal_fov(p, 0, 90, 1.6, false), 90), "pinned lens without aspect");
    // Aspect channel at the pinned aspect: the pinned FOV.
    expect(close_to(pip::pip_horizontal_fov(p, 0, 90, 1.6, true), 90, 1e-9),
           "framing at the pinned aspect keeps the FOV");
    // Wider framing widens.
    p[6] = 2.4;
    expect(pip::pip_horizontal_fov(p, 0, 90, 1.6, true) > 90, "wider framing widens the FOV");
    // framing_for_fov inverts pip_horizontal_fov.
    for (double fov : {40.0, 75.0, 90.0, 110.0}) {
        dolly::CameraPose q{0, 0, 0, 0, 0, 0, pip::framing_for_fov(fov, 90, 1.6)};
        expect(q[6] >= pip::kMinFraming && q[6] <= pip::kMaxFraming, "framing stays in range");
        if (q[6] > pip::kMinFraming && q[6] < pip::kMaxFraming)
            expect(close_to(pip::pip_horizontal_fov(q, 0, 90, 1.6, true), fov, 1e-6),
                   "Jump re-fits the preview FOV on the pinned lens");
    }
    expect(pip::framing_for_fov(90, 0, 1.6) == 0 && pip::framing_for_fov(std::nan(""), 90, 1.6) == 0,
           "a bad lens basis gives no framing");
    // Captured lens scale wins.
    p[6] = 1.0;
    const double captured = pip::pip_horizontal_fov(p, std::tan(30 * 3.14159265358979 / 180), 90, 1.6, false);
    expect(close_to(captured, 60, 1e-6), "a captured lens scale sets the FOV");
    expect(pip::pip_horizontal_fov(p, 1e9, 90, 1.6, false) <= 178 &&
               pip::pip_horizontal_fov(p, 0, std::nan(""), 1.6, false) == 90,
           "the FOV is clamped and finite");

    // Optimistic drag offset.
    dolly::CameraPose o{0, 0, 0, 80, 170, 0, 1.0};
    pip::apply_drag_offset(o, 30, 40, 2.0);
    expect(close_to(o[3], 89) && close_to(o[4], -150) && close_to(o[6], 2.0), "drag offset clamps and wraps");
    pip::apply_drag_offset(o, 0, 0, 100);
    expect(close_to(o[6], pip::kMaxFraming), "zoom offset clamps the framing");

    // Output size: quantized, bounded, aspect kept.
    unsigned w = 0, h = 0;
    pip::pip_output_size(1920, 1080, 421, w, h);
    expect(w == 416 && h == 234, "output is quantized to 32 px at the view's aspect");
    pip::pip_output_size(1920, 1080, 100, w, h);
    expect(w == 320 && h == 180, "output has a floor");
    pip::pip_output_size(1920, 1080, 4000, w, h);
    expect(w == 960 && h == 540, "output has a ceiling");
    pip::pip_output_size(1080, 1920, 600, w, h);
    expect(h == 540 && w >= 300 && w <= 320, "portrait views cap the height");
    pip::pip_output_size(0, 0, std::nanf(""), w, h);
    expect(w == 640 && h == 360, "a degenerate input falls back");
}

// ------------------------------------------------------------ edit rule
void rule_tests() {
    const double times[] = {0.0, 2.0, 4.0};
    const std::uint32_t free_keys[] = {0, 0, 0};
    const std::uint32_t attach_mid[] = {0, 1, 0};
    pip::PipEditContext c{};
    c.cam_id = 1;
    c.key_times = times;
    c.key_count = 3;
    c.key_sources = free_keys;
    // Master at a key: edit it.
    c.time = 2.03;
    auto r = pip::resolve_pip_edit(c);
    expect(r.status == pip::PipEditStatus::EditKey && r.key_index == 1 && r.key_time == 2.0 &&
               r.cam_id == 1,
           "a playhead on a key edits that key");
    // Between keys: insert at the playhead.
    c.time = 3.0;
    r = pip::resolve_pip_edit(c);
    expect(r.status == pip::PipEditStatus::InsertKey && close_to(r.insert_time, 3.0),
           "a playhead between keys inserts one");
    // Past the ends: insert too.
    c.time = 9.0;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::InsertKey, "after the last key inserts");
    // Snap boundary.
    c.time = 2.0 + pip::kKeySnapEpsilon + 1e-3;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::InsertKey, "outside the snap inserts");
    // Inside a cut blend (Master): view only.
    c.time = 2.0;
    c.in_cut_blend = true;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::InsideBlend, "a cut blend is view only");
    c.kind = pip::PipSourceKind::CameraTrack;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::EditKey,
           "a camera source ignores the Master's blend");
    c.in_cut_blend = false;
    // Keyframe source: always that key.
    c.kind = pip::PipSourceKind::Keyframe;
    c.source_id = 2;
    c.time = 0.5;
    r = pip::resolve_pip_edit(c);
    expect(r.status == pip::PipEditStatus::EditKey && r.key_index == 2 && r.key_time == 4.0,
           "a Key source edits that key");
    c.source_id = 7;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::Unavailable, "a missing key is unavailable");
    // Attach keys and segments.
    c.kind = pip::PipSourceKind::Master;
    c.key_sources = attach_mid;
    c.time = 2.0;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::Attach, "an Attach key is view only");
    c.time = 3.0;
    r = pip::resolve_pip_edit(c);
    expect(r.status == pip::PipEditStatus::Attach && r.key_index == 1, "an Attach segment is view only");
    c.time = 1.0;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::InsertKey, "a free segment inserts");
    // One key: always Key 1 (a static camera stays static).
    c.key_count = 1;
    c.key_sources = free_keys;
    c.time = 50;
    r = pip::resolve_pip_edit(c);
    expect(r.status == pip::PipEditStatus::EditKey && r.key_index == 0, "a static camera edits Key 1");
    // No keys, view-only guests, bad cameras, bad time.
    c.key_count = 0;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::NoKeys, "no keys");
    c.key_count = 3;
    c.view_only = true;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::ViewOnly, "view-only guest");
    c.view_only = false;
    c.cam_id = 8;
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::Unavailable, "camera id out of range");
    c.cam_id = 0;
    c.time = std::nan("");
    expect(pip::resolve_pip_edit(c).status == pip::PipEditStatus::Unavailable, "NaN time");
}

// ------------------------------------------------------------ payload
void payload_tests() {
    pip::PipEditResolution edit{};
    edit.status = pip::PipEditStatus::EditKey;
    edit.cam_id = 3;
    edit.key_index = 4;
    edit.key_time = 2.5;
    double value = 0;
    dolly::CameraPose pose{};
    expect(pip::encode_pip_camera_edit(edit, 1.5, -2.0, 0.0, 0, value, pose) && value == 3 &&
               pose[0] == pip::kPipOpEditKey && pose[1] == 4 && pose[2] == 1.5 && pose[3] == -2.0 &&
               pose[4] == 0 && pose[5] == 0 && pose[6] == 2.5,
           "op 0 payload");
    pip::PipEditResolution insert{};
    insert.status = pip::PipEditStatus::InsertKey;
    insert.cam_id = 0;
    insert.insert_time = 3.25;
    expect(pip::encode_pip_camera_edit(insert, 0, 0, 0.8, 17, value, pose) && value == 0 &&
               pose[0] == pip::kPipOpInsertAndEdit && pose[1] == 3.25 && pose[4] == 0.8 &&
               pose[5] == 17 && pose[6] == 0,
           "op 1 payload with a merge token");
    expect(!pip::encode_pip_camera_edit(insert, 0, 0, 0, 0, value, pose), "a no-op edit is refused");
    expect(!pip::encode_pip_camera_edit(insert, 0, 0, 1.0, 0, value, pose), "zoom 1 alone is a no-op");
    pip::PipEditResolution blend{};
    blend.status = pip::PipEditStatus::InsideBlend;
    expect(!pip::encode_pip_camera_edit(blend, 1, 1, 0, 0, value, pose), "view-only statuses never encode");
    const dolly::CameraPose ok{0, 1, 1, 1, 0, 0, 1};
    expect(pip::valid_pip_camera_edit(7, ok) && !pip::valid_pip_camera_edit(8, ok) &&
               !pip::valid_pip_camera_edit(-1, ok) && !pip::valid_pip_camera_edit(1.5, ok),
           "camera id bounds");
    auto bad = ok;
    bad[2] = 181;
    expect(!pip::valid_pip_camera_edit(0, bad), "pitch delta bound");
    bad = ok;
    bad[3] = std::nan("");
    expect(!pip::valid_pip_camera_edit(0, bad), "NaN rejected");
    bad = ok;
    bad[4] = 0.1;
    expect(!pip::valid_pip_camera_edit(0, bad), "zoom bound");
    bad = ok;
    bad[5] = 1.5;
    expect(!pip::valid_pip_camera_edit(0, bad), "fractional token");
    bad = ok;
    bad[0] = 2;
    expect(!pip::valid_pip_camera_edit(0, bad), "unknown op");
    bad = ok;
    bad[1] = 1.5;
    expect(!pip::valid_pip_camera_edit(0, bad), "fractional key index");
    bad = ok;
    bad[1] = double(dolly::NativePath::max_camera_keys);
    expect(!pip::valid_pip_camera_edit(0, bad), "key index bound");
    const dolly::CameraPose ins{1, 3.0, 1, 0, 0, 0, 0};
    auto ins_bad = ins;
    ins_bad[6] = 1;
    expect(pip::valid_pip_camera_edit(0, ins) && !pip::valid_pip_camera_edit(0, ins_bad),
           "op 1 reserves its last field");
    ins_bad = ins;
    ins_bad[1] = -1;
    expect(!pip::valid_pip_camera_edit(0, ins_bad), "negative insert time");
}

// ------------------------------------------------------------ gestures and window
void gesture_tests() {
    expect(close_to(pip::aim_degrees_per_pixel(90, 450, false), .2), "dragging across turns about the FOV");
    expect(close_to(pip::aim_degrees_per_pixel(90, 450, true), .05), "Ctrl is fine aim");
    expect(close_to(pip::aim_degrees_per_pixel(std::nan(""), 10, false), 90.0 / 120), "aim math is bounded");
    expect(pip::wheel_zoom_factor(1, false) < 1 && pip::wheel_zoom_factor(-1, false) > 1,
           "wheel up narrows, wheel down widens");
    expect(close_to(pip::wheel_zoom_factor(1, false) * pip::wheel_zoom_factor(-1, false), 1),
           "wheel notches are reversible");
    expect(close_to(pip::wheel_zoom_factor(4, true), pip::wheel_zoom_factor(1, false)), "Ctrl wheel is a quarter step");
    expect(pip::wheel_zoom_factor(std::nan(""), false) == 1, "NaN wheel is no zoom");

    const float s = 1.0f;
    const auto r = pip::default_window(1920, 1080, s, 16.0f / 9.0f, false, {});
    expect(close_to(r.width(), pip::kDefaultWidth) && r.x1 <= 1920 - pip::kMargin + .5f && r.y0 >= 74,
           "default top-right below the Classic rail");
    expect(close_to(r.height(), std::round(pip::kDefaultWidth / (16.0 / 9.0)) + pip::kHeaderHeight + pip::kFooterHeight),
           "window height follows the view's aspect");
    const pip::Rect inspector{1520, 0, 1920, 900};
    const auto studio = pip::default_window(1920, 1080, s, 16.0f / 9.0f, true, inspector);
    expect(!studio.overlaps(inspector) && studio.y0 >= 8, "Studio steps left of the inspector");
    expect(close_to(pip::clamp_window_width(10, 1920, s), pip::kMinWidth) &&
               close_to(pip::clamp_window_width(5000, 1920, s), pip::kMaxWidth) &&
               close_to(pip::clamp_window_width(5000, 700, s), 700 - 2 * pip::kMargin),
           "window width bounds");
    float x = -50, y = 5000;
    pip::clamp_window(x, y, 420, 290, 1920, 1080, s, 74, 48);
    expect(x == 8 && y == 1080 - 48 - 290, "dragging off-screen clamps");
    const pip::Rect rr{10, 10, 20, 20};
    expect(rr.contains(15, 15) && !rr.contains(25, 15) && rr.contains(22, 15, 4) &&
               !pip::Rect{}.contains(0, 0),
           "rect hit tests");
}

// ------------------------------------------------------------ runtime handoff
void runtime_tests() {
    pip::clear_target();
    pip::PipCameraTarget out{};
    expect(!pip::override_target(out), "no target by default");
    pip::PipCameraTarget t{};
    t.pose = {1, 2, 3, 4, 5, 6, 1.5};
    t.lens_scale = .7;
    t.time = 3.5;
    t.apply_cinema = true;
    t.burst_id = 42;
    pip::publish_target(t);
    expect(pip::override_target(out) && out.pose == t.pose && out.lens_scale == .7 &&
               out.time == 3.5 && out.apply_cinema && out.burst_id == 42,
           "the view callback reads the published target");
    // The lease: a Present that stops re-publishing cannot strand the camera.
    int views = 1;
    while (pip::override_target(out) && views < 100)
        ++views;
    expect(views == 16 && !pip::override_target(out), "the target expires after 16 unpublished views");
    pip::publish_target(t);
    expect(pip::override_target(out), "a re-publish renews the lease");
    pip::clear_target();
    expect(!pip::override_target(out), "clear_target stops the override");
    pip::publish_target(t);
    pip::note_abort();
    expect(!pip::override_target(out) && pip::take_abort() && !pip::take_abort(),
           "an abort clears the target and is taken once");
    const auto pip_before = pip::rendered_frames(), main_before = pip::main_frames();
    pip::note_view(true, 9);
    pip::note_view(false, 0);
    expect(pip::rendered_burst() == 9 && pip::rendered_frames() == pip_before + 1 &&
               pip::main_frames() == main_before + 1,
           "view reports count PiP and main frames");
    double fov = 0, aspect = 0;
    bool channel = false;
    pip::publish_lens_basis(90, 1.6, true);
    expect(pip::lens_basis(fov, aspect, channel) && fov == 90 && aspect == 1.6 && channel,
           "lens basis round trip");
    pip::publish_rendered_fov(72);
    expect(pip::rendered_fov() == 72, "rendered FOV round trip");
    pip::set_open(true);
    expect(pip::is_open(), "open flag");
    pip::set_open(false);
    expect(!pip::is_open(), "closed flag");
}

// ------------------------------------------------------------ boundless look
void look_tests() {
    const look::Rect client{100, 50, 1380, 770};
    {
        // Engage with raw input: anchor saved, clip, park; >720 degrees of
        // accumulated yaw never stops at a screen edge.
        look::Controller c;
        c.add_raw(0, 0); // raw input available
        c.request(true);
        auto a = c.tick(true, true, {700, 400}, client);
        expect(a.engaged_now && a.clip && a.clip_rect.left == 100 && c.engaged() && c.parked(),
               "RMB engages, clips and parks");
        expect(c.anchor().x == 700 && c.anchor().y == 400, "the press point is the anchor");
        expect(c.drop_mouse_move(), "parked moves are not pointer motion");
        const double rate = 0.06; // degrees per count
        double yaw = 0, total_dx = 0;
        for (int frame = 0; frame < 600; ++frame) {
            for (int packet = 0; packet < 4; ++packet)
                c.add_raw(30, 0); // 120 counts / frame: far past any screen edge
            // The OS cursor drifted toward the edge; the tick warps it back.
            a = c.tick(true, true, {700 + 5, 400}, client);
            expect(a.warp && a.warp_to.x == 700 && a.warp_to.y == 400, "drift warps back to the anchor");
            double dx = 0, dy = 0;
            expect(c.consume(dx, dy), "raw counts drive the look while parked");
            total_dx += dx;
            yaw -= dx * rate;
        }
        expect(total_dx == 600.0 * 120 && yaw < -720 * 2, "yaw accumulates past 720 degrees");
        // Release restores the anchor and unclips.
        a = c.tick(false, true, {700, 400}, client);
        expect(a.released_now && a.unclip && a.warp && a.warp_to.x == 700 && a.warp_to.y == 400 &&
                   !c.engaged() && !c.parked(),
               "RMB up unclips and puts the cursor back");
        double dx = 1, dy = 1;
        expect(!c.consume(dx, dy) && dx == 0 && dy == 0, "nothing to consume after release");
    }
    {
        // Every release path: focus loss / Escape / mode switch (allowed off),
        // the overlay no longer wanting the look, and teardown.
        look::Controller c;
        c.add_raw(1, 1);
        c.request(true);
        c.tick(true, true, {110, 110}, client);
        auto a = c.tick(true, false, {110, 110}, client);
        expect(a.released_now && a.unclip, "losing focus / ownership releases");
        c.tick(true, true, {120, 120}, client);
        c.request(false);
        a = c.tick(true, true, {120, 120}, client);
        expect(a.released_now && a.warp_to.x == 120, "the overlay dropping the look releases");
        c.request(true);
        c.tick(true, true, {130, 130}, client);
        a = c.release();
        expect(a.released_now && a.unclip && a.warp_to.x == 130, "teardown releases");
        a = c.release();
        expect(!a.released_now && !a.unclip && !a.warp, "a second release is a no-op");
        c.tick(true, true, {40, 40}, look::Rect{});
        expect(!c.engaged(), "an empty client rect never engages");
    }
    {
        // Headless / no raw input: engaged (clipped) but never parked; the
        // overlay falls back to io.MousePos deltas.
        look::Controller c;
        c.request(true);
        const auto a = c.tick(true, true, {500, 300}, client);
        expect(a.engaged_now && !c.parked() && !c.drop_mouse_move(), "no raw input: no parking");
        const auto b = c.tick(true, true, {560, 300}, client);
        expect(!b.warp, "the unparked cursor is never warped");
        double dx = 7, dy = 7;
        expect(!c.consume(dx, dy) && dx == 0 && dy == 0, "consume reports the fallback");
        // A raw packet after engagement upgrades to parking.
        c.add_raw(5, -3);
        c.tick(true, true, {560, 300}, client);
        expect(c.parked(), "raw input upgrades to parking");
    }
    {
        // Counts outside the look are ignored; packets and backlog are clamped.
        look::Controller c;
        c.add_raw(500, 500);
        c.request(true);
        c.tick(true, true, {0 + 200, 200}, client);
        double dx = 0, dy = 0;
        c.consume(dx, dy);
        expect(dx == 0 && dy == 0, "counts before engagement are not a turn");
        c.add_raw(100000, -100000);
        c.consume(dx, dy);
        expect(dx == look::Controller::kMaxPacket && dy == -look::Controller::kMaxPacket,
               "one packet is clamped");
        for (int i = 0; i < 1000; ++i)
            c.add_raw(look::Controller::kMaxPacket, 0);
        c.consume(dx, dy);
        expect(dx == look::Controller::kMaxBacklog, "the backlog is bounded");
        // A client rect change re-clips.
        const auto a = c.tick(true, true, {200, 200}, look::Rect{0, 0, 800, 600});
        expect(a.clip && a.clip_rect.right == 800, "a moved window re-clips");
        expect(c.packets() > 0, "packets are counted");
    }
    {
        // Force release (overlay disable, device loss, shutdown, disconnect,
        // WM_NCDESTROY): withdraws the request and ends the look atomically.
        look::Controller c;
        c.add_raw(0, 0);
        c.request(true);
        c.tick(true, true, {500, 300}, client);
        expect(c.engaged(), "engaged before the force release");
        auto a = c.force_release();
        expect(a.released_now && a.unclip && !c.engaged() && !c.wanted() && !c.parked(),
               "force release unclips and withdraws the request");
        look::Rect held{};
        expect(!c.active_clip(held), "no clip is held after a force release");
        a = c.tick(true, true, {500, 300}, client);
        expect(!a.engaged_now && !c.engaged(),
               "the next window tick cannot re-engage a force-released look");
        a = c.force_release();
        expect(!a.released_now && !a.unclip, "a second force release is a no-op");
        // An overlay that already withdrew the look: release still drains.
        c.request(true);
        c.tick(true, true, {500, 300}, client);
        c.request(false);
        a = c.force_release();
        expect(a.released_now && a.unclip, "a withdrawn but engaged look still force-releases");
    }
    {
        // The clip a ClipCursor hook reads is the validated, non-empty rect,
        // published before the look reads as engaged; never a zero rect.
        look::Controller c;
        look::Rect held{1, 2, 3, 4};
        expect(!c.active_clip(held) && held.left == 1, "no clip before engagement");
        c.request(true);
        c.tick(true, true, {500, 300}, look::Rect{});
        expect(!c.engaged() && !c.active_clip(held), "an empty rect never engages or clips");
        c.tick(true, true, {500, 300}, client);
        expect(c.active_clip(held) && held.left == 100 && held.right == 1380 && !held.empty(),
               "the hook reads the engaged client rect");
        c.tick(false, true, {500, 300}, client);
        expect(!c.active_clip(held), "the hook reads no clip after release");
    }
    {
        // The hook racing the window thread: every clip it observes is the
        // full client rect, never empty or torn.
        look::Controller c;
        c.add_raw(0, 0);
        std::atomic<bool> stop{false};
        std::atomic<int> torn{0}, seen{0};
        std::thread hook([&] {
            look::Rect r{};
            while (!stop.load()) {
                if (c.active_clip(r)) {
                    ++seen;
                    if (r.empty() || r.left != 100 || r.top != 50 || r.right != 1380 ||
                        r.bottom != 770)
                        ++torn;
                }
            }
        });
        for (int i = 0; i < 20000; ++i) {
            c.request(true);
            c.tick(true, true, {500, 300}, client);
            if (i & 1)
                c.tick(false, true, {500, 300}, client);
            else
                c.force_release();
        }
        stop = true;
        hook.join();
        expect(torn.load() == 0, "a racing hook never reads an empty or torn clip");
        expect(!c.engaged(), "the race ends released");
    }
    {
        // Withdrawing the look while held asks for a window wake (Escape
        // with RMB still down must unclip before the next mouse event).
        look::Controller c;
        expect(!c.request(true), "asking for the look needs no wake");
        c.tick(true, true, {500, 300}, client);
        expect(c.request(false), "withdrawing an engaged look asks for a wake");
        expect(!c.request(false), "a repeated withdrawal does not wake again");
        c.tick(true, true, {500, 300}, client);
        expect(!c.engaged() && !c.request(false), "after the release nothing needs waking");
    }
    {
        // The press point anchors the look even when the overlay asks a frame
        // later, and the first raw packet after engagement turns the camera.
        look::Controller c;
        c.add_raw(0, 0);
        c.note_press({640, 360});
        c.request(true);
        auto a = c.tick(true, true, {660, 372}, client); // the cursor moved since the press
        expect(a.engaged_now && c.anchor().x == 640 && c.anchor().y == 360,
               "the WM_RBUTTONDOWN point is the anchor");
        expect(a.warp && a.warp_to.x == 640 && a.warp_to.y == 360,
               "engagement parks the cursor back on the press point");
        expect(!c.press_known(), "the press is consumed by the engagement");
        c.add_raw(12, -4); // the packet whose message engaged the look
        double dx = 0, dy = 0;
        expect(c.consume(dx, dy) && dx == 12 && dy == -4,
               "the triggering raw packet is not dropped");
        a = c.tick(false, true, {640, 360}, client);
        expect(a.warp_to.x == 640 && a.warp_to.y == 360, "release restores the press point");
        // A press outside the client rect is clamped inside the clip.
        c.note_press({5, 5});
        c.tick(true, true, {500, 300}, client);
        expect(c.anchor().x == 100 && c.anchor().y == 50, "the anchor stays inside the clip");
        c.release();
        // A button-up forgets a press that never engaged.
        c.note_press({900, 500});
        c.note_button_up();
        c.tick(true, true, {700, 400}, client);
        expect(c.anchor().x == 700 && c.anchor().y == 400, "a stale press never anchors");
    }
}


// ------------------------------------------------------------ capture policy
void policy_tests() {
    {
        // The latched burst target: Settling / Capturing re-publish the pose
        // latched at Idle -> Arming, and a moved request is reported.
        pip::BurstTargetLatch<pip::PipCameraTarget> latch;
        bool moved = true;
        expect(!latch.held(1, 0, moved) && !moved, "nothing is held before a burst arms");
        pip::PipCameraTarget armed{};
        armed.pose = {1, 2, 3, 4, 5, 6, 1.0};
        armed.time = 2.0;
        latch.arm(7, armed, 0xabcull);
        const auto* held = latch.held(7, 0xabcull, moved);
        expect(held && held->pose == armed.pose && held->time == 2.0 && !moved,
               "the armed target is published unchanged");
        held = latch.held(7, 0xdefull, moved);
        expect(held && held->pose == armed.pose && moved,
               "a request that moved mid-burst keeps the latched pose and is reported");
        expect(!latch.held(8, 0xabcull, moved), "another burst id is never served a stale target");
        latch.clear();
        expect(!latch.held(7, 0xabcull, moved), "clear drops the latch");
        // End to end: the moved request dirties the scheduler for a follow-up.
        pip::PipDirtyScheduler sched;
        bool start = false, reclaim = false;
        pip::SchedulerInput in{};
        in.open = true;
        in.fingerprint = 1;
        in.now_ms = 1000;
        sched.update(in, start, reclaim);
        expect(start, "the first request starts a burst");
        latch.arm(9, armed, 1);
        held = latch.held(9, 2, moved);
        if (moved)
            sched.mark_dirty();
        sched.note_burst_end(1100);
        sched.note_live_main_frame();
        in.now_ms = 1200;
        in.fingerprint = 2;
        sched.update(in, start, reclaim);
        expect(start, "a target moved in flight gets its own follow-up burst");
    }
    {
        // Suspend: Collab Follow, a missing manual camera and a finalizing
        // recording suspend like playback.
        pip::PipSuspendInputs in{};
        expect(!pip::pip_suspended(in), "a paused panel-owned manual camera may capture");
        auto with = [&](auto change) {
            auto copy = in;
            change(copy);
            return pip::pip_suspended(copy);
        };
        expect(with([](auto& c) { c.collab_following = true; }), "Collab Follow suspends");
        expect(with([](auto& c) { c.manual_active = false; }), "no manual camera suspends");
        expect(with([](auto& c) { c.recording = true; }), "a recording (incl. finalizing) suspends");
        expect(with([](auto& c) { c.playing = true; }) && with([](auto& c) { c.busy = true; }) &&
                   with([](auto& c) { c.ready = false; }) &&
                   with([](auto& c) { c.bone_picker = true; }) &&
                   with([](auto& c) { c.object_picker = true; }) &&
                   with([](auto& c) { c.panel_owner = false; }) &&
                   with([](auto& c) { c.focused = false; }) &&
                   with([](auto& c) { c.attach_preview = true; }),
               "every view-callback refusal suspends");
        expect(with([](auto& c) { c.paused = false; }), "an unpaused replay suspends");
        expect(!with([](auto& c) {
                   c.paused = false;
                   c.stage = true;
               }),
               "a Stage captures unpaused");
    }
    {
        // The scene fingerprint: every scene-affecting state dirties it.
        const pip::PipSceneInputs base{};
        const auto hash = [](const pip::PipSceneInputs& in) {
            pip::Fingerprint print;
            pip::add_scene(print, in);
            return print.value();
        };
        const auto h0 = hash(base);
        auto changed = [&](auto change) {
            auto copy = base;
            change(copy);
            return hash(copy) != h0;
        };
        expect(changed([](auto& c) { c.scene_sequence = 2; }), "a DLYSCN01 change recaptures");
        expect(changed([](auto& c) { c.rig_sequence = 2; }), "a DLYRIG01 change recaptures");
        expect(changed([](auto& c) { c.stage_fx_sequence = 2; }), "a DLYFX001 change recaptures");
        expect(changed([](auto& c) { c.fx_filter_sequence = 2; }) &&
                   changed([](auto& c) { c.fx_filter_revision = 2; }),
               "a DLYFXF01 change recaptures");
        expect(changed([](auto& c) { c.live_drag = 5; }), "a live gizmo / bone drag recaptures");
        expect(changed([](auto& c) { c.cinema = 5; }), "a cinema change recaptures");
        expect(changed([](auto& c) { c.look = 5; }), "an appearance / DOF change recaptures");
        // Mid-drag: each moved frame dirties, so the scheduler streams.
        pip::PipDirtyScheduler sched;
        bool start = false, reclaim = false;
        pip::SchedulerInput in{};
        in.open = true;
        in.main_drag = true;
        int bursts = 0;
        for (int frame = 0; frame < 120; ++frame) { // 2 s at 60 Hz
            in.now_ms = 1000.0 + frame * (1000.0 / 60.0);
            pip::PipSceneInputs scene{};
            scene.live_drag = std::uint64_t(frame) * 7919u; // the dragged prop moves
            pip::Fingerprint print;
            pip::add_scene(print, scene);
            in.fingerprint = print.value();
            sched.update(in, start, reclaim);
            if (start) {
                ++bursts;
                sched.note_burst_end(in.now_ms);
            }
            sched.note_live_main_frame();
        }
        expect(bursts >= 16 && bursts <= 20, "a live drag streams captures at ~9-10 Hz");
    }
    {
        // The preview clock: Replay transport, scrub, the Anim clock.
        pip::PipClockInputs in{};
        in.replay_playhead = 12.5;
        in.has_timeline = true; // a published (empty) timeline at 0
        expect(pip::select_pip_clock(in) == 12.5, "Replay mode follows the Replay playhead");
        in.timeline_drives = true;
        in.timeline_playhead = 3.0;
        expect(pip::select_pip_clock(in) == 3.0, "the Anim timeline drives when it is active");
        in.anim_running = true;
        in.anim_time = 4.0;
        expect(pip::select_pip_clock(in) == 4.0, "a running Anim clock wins");
        in.scrubbing = true;
        in.scrub_time = 5.0;
        expect(pip::select_pip_clock(in) == 5.0, "a live playhead scrub wins");
        in.scrub_time = std::nan("");
        expect(pip::select_pip_clock(in) == 12.5, "a non-finite clock falls back");
    }
    {
        // In-PiP aim: the release is decided before any counts are consumed.
        expect(pip::aim_frame_end(false, false, false) == pip::AimFrameEnd::Continue,
               "a held button keeps turning");
        expect(pip::aim_frame_end(false, false, true) == pip::AimFrameEnd::Commit,
               "a released button commits");
        expect(pip::aim_frame_end(true, false, true) == pip::AimFrameEnd::Cancel &&
                   pip::aim_frame_end(false, true, true) == pip::AimFrameEnd::Cancel,
               "Escape / an interruption cancel even on the release frame");
        // Simulated frames: the warp back to the anchor arrives with the
        // release and must not change the committed pose.
        double live_yaw = 0;
        const double step = .1;
        const struct {
            double dx;
            bool released;
        } frames[]{{10, false}, {5, false}, {-400, true}}; // -400: the release's warp
        double committed = std::nan("");
        for (const auto& f : frames) {
            const auto end = pip::aim_frame_end(false, false, f.released);
            if (end == pip::AimFrameEnd::Commit) {
                committed = live_yaw;
                break;
            }
            live_yaw -= f.dx * step;
        }
        expect(close_to(committed, -1.5), "releasing RMB commits the pose held before release");
    }
    {
        // Target timing: Master shapes every camera at the timeline clock.
        auto t = pip::pip_target_timing(pip::PipSourceKind::Master, 10.0, 2.5, false);
        expect(t.time == 10.0 && t.apply_cinema,
               "Master: the timeline clock, cinema on every camera");
        t = pip::pip_target_timing(pip::PipSourceKind::CameraTrack, 10.0, 2.5, false);
        expect(t.time == 10.0 && !t.apply_cinema, "another camera alone stays unshaped");
        t = pip::pip_target_timing(pip::PipSourceKind::CameraTrack, 10.0, 2.5, true);
        expect(t.apply_cinema, "the edited camera alone is shaped");
        t = pip::pip_target_timing(pip::PipSourceKind::Keyframe, 10.0, 2.5, true);
        expect(t.time == 2.5 && t.apply_cinema, "a key previews at its own time");
        expect(pip::pip_master_uses_cuts(true, true) && !pip::pip_master_uses_cuts(false, true) &&
                   !pip::pip_master_uses_cuts(true, false),
               "Master uses the cut-assembled shot whenever it exists (solo = false)");
    }
    {
        // Same-view mirror on the poses really rendered.
        const dolly::CameraPose path{10, 20, 30, 5, 40, 0, 1.0};
        dolly::CameraPose shaped = path;
        shaped[4] += 12; // Look-At turned the locked main view
        pip::MainViewSource lock{};
        lock.locked = lock.shaped = true;
        lock.pose = path;
        lock.time = 3.0;
        expect(pip::pip_same_view(true, shaped, 90, lock, path, 90, 3.0, true),
               "Anim Camera Lock with Look-At still mirrors the same camera");
        expect(!pip::pip_same_view(true, shaped, 90, lock, path, 90, 3.5, true),
               "another time never mirrors a shaped view");
        expect(!pip::pip_same_view(true, path, 90, lock, path, 90, 3.0, false),
               "an unshaped preview never mirrors a shaped main view");
        pip::MainViewSource free_view{};
        expect(pip::pip_same_view(true, path, 90, free_view, path, 90, 0.0, false),
               "an unshaped preview of the live pose mirrors");
        expect(!pip::pip_same_view(true, path, 90, free_view, path, 90, 0.0, true),
               "a shaped preview never mirrors an unshaped main view");
        expect(!pip::pip_same_view(false, path, 90, free_view, path, 90, 0.0, false),
               "no manual camera, no mirror");
        // The runtime round trip.
        pip::publish_main_source(lock);
        const auto back = pip::main_source();
        expect(back.locked && back.shaped && back.pose == path && back.time == 3.0,
               "the main view source round-trips");
        pip::publish_main_source(pip::MainViewSource{});
        expect(!pip::main_source().locked, "an unlocked main view clears the source");
    }
}

// ------------------------------------------------------------ DX11 on WARP
struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
};

bool make_gpu(Gpu& gpu) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1,
                                       D3D11_SDK_VERSION, &gpu.device, nullptr, &gpu.context));
}

ComPtr<ID3D11Texture2D> make_back_buffer(Gpu& gpu, DXGI_FORMAT format, UINT w, UINT h,
                                         UINT samples = 1) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc = {samples, 0};
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture;
    gpu.device->CreateTexture2D(&desc, nullptr, &texture);
    return texture;
}

ComPtr<ID3D11RenderTargetView> make_rtv(Gpu& gpu, ID3D11Texture2D* texture) {
    ComPtr<ID3D11RenderTargetView> view;
    if (texture)
        gpu.device->CreateRenderTargetView(texture, nullptr, &view);
    return view;
}

// The first texel of a single-sample texture, as raw bytes (up to 8).
std::vector<std::uint8_t> read_texel(Gpu& gpu, ID3D11Texture2D* texture, UINT x = 0, UINT y = 0) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    ComPtr<ID3D11Texture2D> source = texture;
    if (desc.SampleDesc.Count > 1) {
        D3D11_TEXTURE2D_DESC resolved = desc;
        resolved.SampleDesc = {1, 0};
        resolved.BindFlags = 0;
        ComPtr<ID3D11Texture2D> single;
        gpu.device->CreateTexture2D(&resolved, nullptr, &single);
        gpu.context->ResolveSubresource(single.Get(), 0, texture, 0, desc.Format);
        source = single;
        desc = resolved;
    }
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    std::vector<std::uint8_t> out;
    if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)))
        return out;
    gpu.context->CopyResource(staging.Get(), source.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return out;
    const UINT bpp = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
    const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch + x * bpp;
    out.assign(row, row + bpp);
    gpu.context->Unmap(staging.Get(), 0);
    return out;
}

void dx11_tests() {
    Gpu gpu;
    if (!make_gpu(gpu)) {
        std::printf("SKIP: no WARP device\n");
        return;
    }
    expect(pip_dx11::typed_format(DXGI_FORMAT_B8G8R8A8_TYPELESS) == DXGI_FORMAT_B8G8R8A8_UNORM &&
               pip_dx11::typeless_format(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ==
                   DXGI_FORMAT_R8G8B8A8_TYPELESS &&
               pip_dx11::read_format(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) == DXGI_FORMAT_B8G8R8A8_UNORM &&
               pip_dx11::is_float_hdr(DXGI_FORMAT_R16G16B16A16_FLOAT) &&
               !pip_dx11::is_float_hdr(DXGI_FORMAT_R10G10B10A2_UNORM) &&
               pip_dx11::typed_format(DXGI_FORMAT_R32G32B32A32_FLOAT) == DXGI_FORMAT_UNKNOWN,
           "format helpers");
    {
        // A partial pass-object failure never leaves a half-built set behind:
        // the call fails cleanly, nothing null is bound or mapped, and the
        // next call rebuilds everything and captures.
        auto bb = make_back_buffer(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36);
        for (unsigned step = 1; step <= 8 && bb; ++step) {
            pip_dx11::Resources res;
            res.inject_creation_failure_for_test(step);
            char what[96];
            std::snprintf(what, sizeof(what), "creation step %u failing fails the capture", step);
            expect(!res.capture(gpu.device.Get(), gpu.context.Get(), bb.Get(), 320, 180) &&
                       !res.shaders_ready() && !res.has_frame(),
                   what);
            std::snprintf(what, sizeof(what), "a retry after step %u rebuilds and captures", step);
            expect(res.capture(gpu.device.Get(), gpu.context.Get(), bb.Get(), 320, 180) &&
                       res.shaders_ready() && res.has_frame(),
                   what);
        }
    }
    struct Case {
        DXGI_FORMAT format;
        UINT samples;
        const char* name;
    } cases[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, 1, "RGBA8"},
        {DXGI_FORMAT_B8G8R8A8_UNORM, 1, "BGRA8"},
        {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1, "RGBA8 sRGB"},
        {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 1, "BGRA8 sRGB"},
        {DXGI_FORMAT_R10G10B10A2_UNORM, 1, "RGB10A2"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RGBA16F"},
        {DXGI_FORMAT_R8G8B8A8_UNORM, 4, "RGBA8 MSAA x4"},
        {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 4, "BGRA8 sRGB MSAA x4"},
    };
    for (const auto& test : cases) {
        UINT quality = 0;
        if (test.samples > 1 &&
            (FAILED(gpu.device->CheckMultisampleQualityLevels(test.format, test.samples, &quality)) ||
             !quality)) {
            std::printf("SKIP: %s (no MSAA support)\n", test.name);
            continue;
        }
        auto bb = make_back_buffer(gpu, test.format, 256, 144, test.samples);
        auto rtv = make_rtv(gpu, bb.Get());
        char what[128];
        std::snprintf(what, sizeof(what), "%s back buffer", test.name);
        expect(bb && rtv, what);
        if (!bb || !rtv)
            continue;
        pip_dx11::Resources res;
        // The main frame: a known colour.
        const float main_color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
        gpu.context->ClearRenderTargetView(rtv.Get(), main_color);
        const auto before = read_texel(gpu, bb.Get(), 17, 9);
        std::snprintf(what, sizeof(what), "%s snapshot", test.name);
        expect(res.snapshot(gpu.device.Get(), gpu.context.Get(), bb.Get()) && res.has_snapshot(), what);
        // The preview camera's frame: another colour.
        const float pip_color[4] = {1.0f, 0.0f, 0.0f, 1.0f};
        gpu.context->ClearRenderTargetView(rtv.Get(), pip_color);
        std::snprintf(what, sizeof(what), "%s capture", test.name);
        expect(res.capture(gpu.device.Get(), gpu.context.Get(), bb.Get(), 320, 180) &&
                   res.has_frame() && res.output() && res.output_width() == 320 &&
                   res.output_height() == 180,
               what);
        if (res.output()) {
            ComPtr<ID3D11Resource> out_resource;
            res.output()->GetResource(&out_resource);
            ComPtr<ID3D11Texture2D> out_texture;
            out_resource.As(&out_texture);
            const auto texel = read_texel(gpu, out_texture.Get(), 160, 90);
            std::snprintf(what, sizeof(what), "%s downsample is the preview colour (gamma encoded)",
                          test.name);
            expect(texel.size() == 4 && texel[0] >= 250 && texel[1] <= 3 && texel[2] <= 3, what);
        }
        // Restore puts the main frame back bit for bit.
        std::snprintf(what, sizeof(what), "%s restore", test.name);
        expect(res.restore(gpu.context.Get(), bb.Get(), rtv.Get()), what);
        const auto after = read_texel(gpu, bb.Get(), 17, 9);
        std::snprintf(what, sizeof(what), "%s restored main frame matches", test.name);
        bool same = before.size() == after.size() && !before.empty();
        for (std::size_t i = 0; same && i < before.size(); ++i)
            same = std::abs(int(before[i]) - int(after[i])) <= (test.samples > 1 ? 1 : 0);
        expect(same, what);
        // VRAM accounting: 0 once the textures are released.
        std::snprintf(what, sizeof(what), "%s VRAM accounting", test.name);
        expect(res.vram_bytes() > res.transient_bytes() && res.transient_bytes() > 0, what);
        res.release_transient();
        expect(res.transient_bytes() == 0 && res.vram_bytes() == 320u * 180u * 4u && res.has_frame(),
               "idle reclaim keeps only the output");
        expect(!res.restore(gpu.context.Get(), bb.Get(), rtv.Get()), "nothing to restore after reclaim");
        res.release_textures();
        expect(res.vram_bytes() == 0 && !res.has_frame() && !res.output(), "closed PiP holds 0 bytes");
        res.release();
    }
    // A resized back buffer is never restored from a stale copy.
    {
        pip_dx11::Resources res;
        auto bb = make_back_buffer(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64);
        auto bb2 = make_back_buffer(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32);
        auto rtv2 = make_rtv(gpu, bb2.Get());
        expect(res.snapshot(gpu.device.Get(), gpu.context.Get(), bb.Get()), "snapshot before resize");
        expect(!res.restore(gpu.context.Get(), bb2.Get(), rtv2.Get()), "a size change refuses restore");
        expect(!res.capture(gpu.device.Get(), gpu.context.Get(), bb.Get(), 0, 10) &&
                   !res.capture(gpu.device.Get(), gpu.context.Get(), nullptr, 320, 180) &&
                   !res.snapshot(gpu.device.Get(), gpu.context.Get(), nullptr),
               "bad arguments fail closed");
        auto unsupported = make_back_buffer(gpu, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 16);
        expect(!unsupported || !res.snapshot(gpu.device.Get(), gpu.context.Get(), unsupported.Get()),
               "an unsupported format fails closed");
    }
    // Every pass leaves the context state it found.
    {
        pip_dx11::Resources res;
        auto bb = make_back_buffer(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64);
        auto rtv = make_rtv(gpu, bb.Get());
        auto other = make_back_buffer(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 8, 8);
        auto other_rtv = make_rtv(gpu, other.Get());
        ID3D11RenderTargetView* bound = other_rtv.Get();
        gpu.context->OMSetRenderTargets(1, &bound, nullptr);
        const D3D11_VIEWPORT viewport{1, 2, 3, 4, 0, 1};
        gpu.context->RSSetViewports(1, &viewport);
        res.snapshot(gpu.device.Get(), gpu.context.Get(), bb.Get());
        res.capture(gpu.device.Get(), gpu.context.Get(), bb.Get(), 320, 180);
        res.restore(gpu.context.Get(), bb.Get(), rtv.Get());
        ID3D11RenderTargetView* now = nullptr;
        gpu.context->OMGetRenderTargets(1, &now, nullptr);
        UINT count = 1;
        D3D11_VIEWPORT got{};
        gpu.context->RSGetViewports(&count, &got);
        expect(now == other_rtv.Get() && got.TopLeftX == 1 && got.Width == 3,
               "the passes restore the caller's state");
        if (now)
            now->Release();
    }
}

} // namespace

int main() {
    override_tests();
    burst_tests();
    scheduler_tests();
    lens_tests();
    rule_tests();
    payload_tests();
    gesture_tests();
    runtime_tests();
    look_tests();
    policy_tests();
    dx11_tests();
    if (failures) {
        std::printf("%d PiP test(s) failed\n", failures);
        return 1;
    }
    std::printf("PiP tests passed\n");
    return 0;
}
