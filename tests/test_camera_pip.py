"""Camera-preview PiP (B-16): the pip_camera_edit action (245), its dispatch
(filmmaker rule: edit a key, insert at the playhead, Attach refused, one Undo
step per gesture, merged wheel bursts), the ABI 6 multi-camera viewer tail and
the native contracts that mirror them."""
import copy
import struct
import unittest
from pathlib import Path

from dolly import camera_cuts, editor_wire, visualization_wire
from dolly.path import LATEST_FORMAT_VERSION, AttachKey, CameraCut, Keyframe, Project

import test_rig_appearance as appearance

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "native" / "include" / "dolly_editor.hpp"
PIP_CORE = ROOT / "native" / "include" / "dolly_camera_pip.hpp"
VIS_HEADER = ROOT / "native" / "include" / "dolly_visualization.hpp"


def key(time, x, yaw=0.0, pitch=0.0, aspect=1.6):
    return Keyframe(time=time, x=x, y=0.0, z=64.0, pitch=pitch, yaw=yaw, roll=0.0,
                    aspect_ratio=aspect)


def single():
    return Project(keyframes=[key(0.0, 0.0), key(2.0, 20.0), key(4.0, 40.0)])


def two_cameras():
    """Cam A (0) edited, Cam B (1) far away with two keys and a cut strip."""
    project, cam_b = camera_cuts.add_camera(single())
    project = camera_cuts.select_camera(project, cam_b)
    project.keyframes = [key(0.0, 1000.0, 90.0), key(4.0, 1040.0, 90.0)]
    project, _ = camera_cuts.add_cut(project, cam_b, 2.0, 1.0)
    return camera_cuts.select_camera(project, 0), cam_b


def edit(op, target, dpitch=0.0, dyaw=0.0, zoom=0.0, token=0, key_time=0.0):
    return [float(op), float(target), float(dpitch), float(dyaw), float(zoom), float(token),
            float(key_time)]


class WireTests(unittest.TestCase):
    def test_action_245_is_appended_last(self):
        from dolly.editor_actions import ACTION_ORDER
        names = ACTION_ORDER + editor_wire.EXTRA_ACTIONS
        self.assertEqual(editor_wire.PIP_ACTIONS, ("pip_camera_edit",))
        self.assertEqual(names[245], "pip_camera_edit")
        self.assertEqual(editor_wire.EXTRA_ACTIONS[-12:-11], editor_wire.PIP_ACTIONS)
        self.assertEqual(editor_wire.LAST_ACTION, 256)
        self.assertEqual(len(names), 257)
        self.assertEqual((editor_wire.PIP_OP_EDIT_KEY, editor_wire.PIP_OP_INSERT_AND_EDIT), (0, 1))
        header = HEADER.read_text(encoding="utf-8")
        self.assertIn("PipCameraEdit) == 245", header)
        self.assertIn("kEditorActionLast) == 256", header)
        self.assertIn("case A::PipCameraEdit:", header)  # it carries a pose
        core = PIP_CORE.read_text(encoding="utf-8")
        for text in ("kPipOpEditKey = 0", "kPipOpInsertAndEdit = 1", "kKeySnapEpsilon = 0.05",
                     "kKeyTimeTolerance = 1e-2"):
            self.assertIn(text, core)

    def test_no_project_format_bump(self):
        self.assertGreaterEqual(LATEST_FORMAT_VERSION, 26)

    def test_native_dispatch_guards(self):
        source = (ROOT / "native" / "src" / "dolly_editor_win.cpp").read_text(encoding="utf-8")
        self.assertIn("camera_pip::valid_pip_camera_edit(value, *pose_override)", source)
        self.assertIn("action == EditorAction::PipCameraEdit", source)  # a camera mutation

    def test_collab_classifies_it_as_a_camera_edit(self):
        from dolly import editor_dispatch
        self.assertIn("pip_camera_edit", editor_dispatch._COLLAB_CAMERA_ACTIONS)


class DispatchTests(unittest.TestCase):
    make_app = appearance.AppearanceDispatchTests.make_app
    dispatch = appearance.AppearanceDispatchTests.dispatch
    event = staticmethod(appearance.AppearanceDispatchTests.event)

    def app_with(self, project):
        app = self.make_app()
        app.project = copy.deepcopy(project)
        return app

    def test_edit_key_nudges_aim_and_framing_in_one_step(self):
        app = self.app_with(single())
        steps = len(app.history_keys)
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 1, dpitch=5, dyaw=-10, key_time=2.0))
        changed = app.project.keyframes[1]
        self.assertAlmostEqual(changed.pitch, 5.0)
        self.assertAlmostEqual(changed.yaw, -10.0)
        self.assertEqual(len(app.project.keyframes), 3)
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertEqual(app.history_keys[-1], None)  # an aim drag is its own Undo step
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 1, zoom=0.5, key_time=2.0))
        self.assertAlmostEqual(app.project.keyframes[1].aspect_ratio, 0.8)
        self.assertEqual(len(app.history_keys), steps + 2)
        self.assertIn("reframed from the preview", app.status)

    def test_pitch_and_framing_are_clamped(self):
        app = self.app_with(single())
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 0, dpitch=170, key_time=0.0))
        self.assertAlmostEqual(app.project.keyframes[0].pitch, 89.0)
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 0, zoom=4.0, key_time=0.0))
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 0, zoom=4.0, key_time=0.0))
        self.assertAlmostEqual(app.project.keyframes[0].aspect_ratio, 4.0)

    def test_a_stale_key_is_refused(self):
        app = self.app_with(single())
        with self.assertRaises(ValueError):
            self.dispatch(app, "pip_camera_edit", 0, edit(0, 1, dyaw=3, key_time=2.5))
        with self.assertRaises(ValueError):
            self.dispatch(app, "pip_camera_edit", 0, edit(0, 9, dyaw=3, key_time=2.0))
        self.assertEqual(app.project.keyframes[1].yaw, 0.0)

    def test_insert_between_keys_samples_the_path_in_one_step(self):
        app = self.app_with(single())
        steps = len(app.history_keys)
        self.dispatch(app, "pip_camera_edit", 0, edit(1, 3.0, dyaw=12))
        keys = app.project.keyframes
        self.assertEqual([k.time for k in keys], [0.0, 2.0, 3.0, 4.0])
        self.assertAlmostEqual(keys[2].x, 30.0, places=4)  # sampled from the path
        self.assertAlmostEqual(keys[2].yaw, 12.0)
        self.assertEqual(len(app.history_keys), steps + 1)
        self.assertIn("new key 3", app.status)

    def test_insert_near_a_key_edits_it_and_a_static_camera_stays_static(self):
        app = self.app_with(single())
        self.dispatch(app, "pip_camera_edit", 0, edit(1, 2.03, dyaw=4))
        self.assertEqual(len(app.project.keyframes), 3)
        self.assertAlmostEqual(app.project.keyframes[1].yaw, 4.0)
        still = self.app_with(Project(keyframes=[key(1.0, 5.0)]))
        self.dispatch(still, "pip_camera_edit", 0, edit(1, 3.0, dpitch=2))
        self.assertEqual(len(still.project.keyframes), 1)
        self.assertAlmostEqual(still.project.keyframes[0].pitch, 2.0)

    def test_replay_inserts_land_on_ticks(self):
        app = self.app_with(single())
        self.dispatch(app, "pip_camera_edit", 0, edit(1, 3.004, dyaw=1))
        rate = app.project.tick_rate
        times = [k.time for k in app.project.keyframes]
        inserted = [t for t in times if t not in (0.0, 2.0, 4.0)][0]
        self.assertAlmostEqual(inserted * rate, round(inserted * rate))

    def test_attach_keys_and_segments_are_refused(self):
        project = single()
        project.keyframes[1].source = "attach"
        app = self.app_with(project)
        before = copy.deepcopy(app.project)
        for payload in (edit(0, 1, dyaw=3, key_time=2.0), edit(1, 3.0, dyaw=3)):
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                self.dispatch(app, "pip_camera_edit", 0, payload)
        self.assertEqual(app.project, before)

    def test_another_camera_is_edited_without_switching(self):
        project, cam_b = two_cameras()
        app = self.app_with(project)
        self.dispatch(app, "pip_camera_edit", cam_b, edit(1, 2.0, dyaw=-6))
        self.assertEqual(app.project.active_camera_id, 0)
        self.assertEqual(len(app.project.keyframes), 3)  # Cam A untouched
        cam_keys = app.project.camera_keys(cam_b)
        self.assertEqual([k.time for k in cam_keys], [0.0, 2.0, 4.0])
        self.assertAlmostEqual(cam_keys[1].yaw, 84.0)
        self.assertAlmostEqual(cam_keys[1].x, 1020.0, places=4)
        with self.assertRaises(ValueError):
            self.dispatch(app, "pip_camera_edit", 5, edit(0, 0, dyaw=1, key_time=0.0))

    def test_rotation_curve_overrides_take_the_nudge(self):
        project = single()
        project.keyframes[1].curve_yaw = 30.0
        app = self.app_with(project)
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 1, dyaw=5, key_time=2.0))
        self.assertAlmostEqual(app.project.keyframes[1].curve_yaw, 35.0)
        self.assertAlmostEqual(app.project.keyframes[1].yaw, 0.0)

    def test_a_wheel_burst_token_merges_into_one_step(self):
        app = self.app_with(single())
        steps = len(app.history_keys)
        self.dispatch(app, "pip_camera_edit", 0, edit(1, 3.0, zoom=0.9, token=7))
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 2, zoom=0.9, token=7, key_time=3.0))
        recorded = app.history_keys[steps:]
        self.assertEqual(len(recorded), 2)
        self.assertEqual(len(set(recorded)), 1)
        self.assertTrue(recorded[0].startswith("pip_insert:0:7"))
        self.dispatch(app, "pip_camera_edit", 0, edit(0, 2, zoom=0.9, token=8, key_time=3.0))
        self.assertNotEqual(app.history_keys[-1], recorded[0])

    def test_invalid_payloads_and_playback_are_refused(self):
        app = self.app_with(single())
        bad = (
            (0, edit(0, 1, key_time=2.0)),                 # nothing to change
            (0, edit(0, 1, zoom=1.0, key_time=2.0)),       # zoom 1 alone
            (0, edit(2, 1, dyaw=1)),                       # unknown op
            (0, edit(0, 1.5, dyaw=1, key_time=2.0)),       # fractional key
            (0, edit(0, 1, dpitch=200, key_time=2.0)),     # pitch bound
            (0, edit(0, 1, zoom=8, key_time=2.0)),         # zoom bound
            (0, edit(0, 1, dyaw=1, token=1.5, key_time=2.0)),
            (0, edit(1, 3.0, dyaw=1, key_time=1.0)),       # op 1 reserves pose[6]
            (8, edit(0, 1, dyaw=1, key_time=2.0)),         # camera id
            (-1, edit(0, 1, dyaw=1, key_time=2.0)),
            (0.5, edit(0, 1, dyaw=1, key_time=2.0)),
            (0, [0.0, 1.0, float("nan"), 0.0, 0.0, 0.0, 2.0]),
        )
        before = copy.deepcopy(app.project)
        for value, payload in bad:
            with self.subTest(value=value, payload=payload), self.assertRaises(ValueError):
                self.dispatch(app, "pip_camera_edit", value, payload)
        self.assertEqual(app.project, before)
        app.playing = True
        with self.assertRaises(ValueError):
            self.dispatch(app, "pip_camera_edit", 0, edit(0, 1, dyaw=1, key_time=2.0))


class VisualizationTailTests(unittest.TestCase):
    def test_single_camera_shots_keep_their_bytes(self):
        data = visualization_wire.build_visualization(single())
        header = visualization_wire.HEADER.unpack_from(data)
        self.assertEqual(header[2], visualization_wire.ABI)
        self.assertEqual(header[-2] & visualization_wire.FLAG_MULTICAM, 0)

    def test_a_keyless_second_camera_keeps_abi_5(self):
        project, cam_b = camera_cuts.add_camera(single())
        project = camera_cuts.select_camera(project, 0)
        data = visualization_wire.build_visualization(project)
        header = visualization_wire.HEADER.unpack_from(data)
        self.assertIn(header[2], (visualization_wire.ABI, visualization_wire.MASTER_ABI))
        self.assertEqual(header[-2] & visualization_wire.FLAG_MULTICAM, 0)

    def test_multicam_tail_layout(self):
        project, cam_b = two_cameras()
        data = visualization_wire.build_visualization(project)
        header = visualization_wire.HEADER.unpack_from(data)
        abi, count, path_bytes = header[2], header[5], header[6]
        flags, tail_bytes = header[-2], header[-1]
        self.assertEqual(abi, visualization_wire.MULTICAM_ABI)
        self.assertTrue(flags & visualization_wire.FLAG_MULTICAM)
        self.assertTrue(flags & visualization_wire.FLAG_MASTER)  # the cut strip's master
        metadata = header[11]
        tail_at = visualization_wire.HEADER.size + count * 8 + metadata + path_bytes
        self.assertEqual(len(data), tail_at + tail_bytes)
        fields = visualization_wire.MULTICAM_HEADER.unpack_from(data, tail_at)
        master_bytes, active, mask, reserved = fields[:4]
        sizes, counts = fields[4:12], fields[12:20]
        self.assertEqual((active, mask, reserved), (0, 1 << cam_b, 0))
        self.assertGreater(master_bytes, 0)
        self.assertEqual(counts[0], count)
        self.assertEqual(counts[cam_b], 2)
        cursor = tail_at + visualization_wire.MULTICAM_HEADER.size + master_bytes
        times = struct.unpack_from("<2d", data, cursor)
        self.assertEqual(times, (0.0, 4.0))
        cursor += 16
        self.assertEqual(data[cursor:cursor + 2], b"\x00\x00")  # both keys manual
        cursor += 2
        self.assertEqual(struct.unpack_from("<d", data, cursor + 40)[0], 4.0)  # path end
        self.assertEqual(cursor + sizes[cam_b], len(data))

    def test_secondary_attach_keys_ride_in_the_tail(self):
        project, cam_b = two_cameras()
        project = camera_cuts.select_camera(project, cam_b)
        project.keyframes[1].source = "attach"
        project.keyframes[1].attach = AttachKey(handle=4097, entity_id=1,
                                                model="models/heroes/hornet/hornet.vmdl")
        project = camera_cuts.select_camera(project, 0)
        data = visualization_wire.build_visualization(project)
        header = visualization_wire.HEADER.unpack_from(data)
        count, path_bytes, metadata = header[5], header[6], header[11]
        tail_at = visualization_wire.HEADER.size + count * 8 + metadata + path_bytes
        fields = visualization_wire.MULTICAM_HEADER.unpack_from(data, tail_at)
        master_bytes, counts = fields[0], fields[12:20]
        cursor = tail_at + visualization_wire.MULTICAM_HEADER.size + master_bytes
        cursor += counts[cam_b] * 8
        self.assertEqual(data[cursor:cursor + counts[cam_b]], b"\x00\x01")
        native = (ROOT / "native" / "src" / "dolly_visualization.cpp").read_text(encoding="utf-8")
        self.assertIn("cam_key_counts[id]) * 9 + mc.cam_bytes[id]", native)
        self.assertIn("Viewer multi-camera key sources are invalid", native)
        ui = (ROOT / "native" / "src" / "dolly_camera_pip_ui.cpp").read_text(encoding="utf-8")
        self.assertIn("path.camera_track_key_sources(cam)", ui)

    def test_native_constants_match(self):
        text = VIS_HEADER.read_text(encoding="utf-8")
        self.assertIn("kVisualizationAbi = 6", text)
        self.assertIn("kVisualizationFlagMultiCam = 8u", text)
        self.assertIn('sizeof(VisualizationMultiCamHeader) == 80', text)
        self.assertEqual(visualization_wire.MULTICAM_HEADER.size, 80)

    def test_viewer_polls_faster_while_the_pip_is_open(self):
        source = (ROOT / "native" / "src" / "dolly_visualization_runtime_win.cpp").read_text(
            encoding="utf-8")
        self.assertIn("camera_pip::is_open()", source)


class NativeContractTests(unittest.TestCase):
    def test_sources_are_registered(self):
        cmake = (ROOT / "native" / "CMakeLists.txt").read_text(encoding="utf-8")
        for text in ("src/dolly_camera_pip_runtime_win.cpp", "src/dolly_camera_pip_ui.cpp",
                     "add_library(dolly_camera_pip_dx11", "add_test(NAME native_pip_tests"):
            self.assertIn(text, cmake)

    def test_boundless_look_is_wired_on_the_window_thread(self):
        overlay = (ROOT / "native" / "src" / "dolly_overlay_win.cpp").read_text(encoding="utf-8")
        self.assertIn("editor_boundless_look_window_tick(message)", overlay)
        self.assertIn("editor_set_boundless_rmb_look(on)", overlay)
        scene = (ROOT / "native" / "src" / "dolly_sandbox_scene_ui.cpp").read_text(encoding="utf-8")
        self.assertIn("editor_consume_boundless_look_delta(dx, dy)", scene)
        self.assertIn("pip_window_rect()", scene)

    def test_bridge_substitutes_only_the_view(self):
        bridge = (ROOT / "native" / "src" / "bridge_win.cpp").read_text(encoding="utf-8")
        self.assertIn("camera_pip::override_target(", bridge)
        self.assertIn("camera_pip::note_view(", bridge)
        self.assertIn("mat_tonemap_force_rate", bridge)



def source(*parts):
    return (ROOT.joinpath(*parts)).read_text(encoding="utf-8")


class ReviewFixContractTests(unittest.TestCase):
    """Source contracts for the B-16 review fixes (the behaviour itself is
    unit tested in native/tests/pip_tests.cpp)."""

    def test_boundless_look_force_release_on_every_teardown(self):
        overlay = source("native", "src", "dolly_overlay_win.cpp")
        editor = source("native", "src", "dolly_editor_win.cpp")
        header = source("native", "include", "dolly_editor.hpp")
        self.assertIn("bool editor_force_release_boundless_rmb_look() noexcept;", header)
        self.assertIn("gBoundlessLook.force_release()", editor)
        # release_device (device loss, disable), shutdown and WM_NCDESTROY.
        self.assertGreaterEqual(overlay.count("editor_force_release_boundless_rmb_look();"), 3)
        shutdown = overlay[overlay.index("void shutdown_overlay() noexcept {"):]
        self.assertLess(shutdown.index("editor_force_release_boundless_rmb_look();"),
                        shutdown.index("release_device();"))
        ncdestroy = overlay[overlay.index("if (message == WM_NCDESTROY) {"):]
        self.assertLess(ncdestroy.index("editor_force_release_boundless_rmb_look();"),
                        ncdestroy.index("release_device();"))
        # A disconnect force-releases too, and a disabled overlay still drains.
        self.assertIn("// A lost editor connection must never leave the cursor clipped.\n"
                      "        editor_force_release_boundless_rmb_look();", editor)
        self.assertIn("editor_boundless_look_engaged());", overlay)

    def test_clip_hook_reads_a_locked_non_empty_rect(self):
        editor = source("native", "src", "dolly_editor_win.cpp")
        look = source("native", "include", "dolly_boundless_look.hpp")
        self.assertNotIn("gBoundlessClip", editor)
        self.assertIn("gBoundlessLook.active_clip(held)", editor)
        self.assertIn("if (!engaged_.load(std::memory_order_acquire) || clip_.empty())", look)
        self.assertIn("WM_CAPTURECHANGED", editor)
        self.assertIn("PostMessageW(window, WM_NULL, 0, 0);", editor)

    def test_first_raw_packet_and_press_anchor(self):
        editor = source("native", "src", "dolly_editor_win.cpp")
        raw = editor[editor.index("void process_raw(RAWINPUT* raw, bool suppress) noexcept {"):]
        self.assertLess(raw.index("editor_boundless_look_window_tick(WM_INPUT);"),
                        raw.index("gBoundlessLook.add_raw(m.lLastX, m.lLastY);"))
        self.assertIn("note_boundless_press(window, lparam, true);", editor)

    def test_suspend_matches_the_view_callback(self):
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        for text in ("suspend.manual_active = state.manual_active;",
                     "suspend.collab_following = collab && collab->connected() && collab->following();",
                     "editor_recording_locks_cameras(editor_recording_status().state)",
                     "pip::pip_suspended(suspend)"):
            self.assertIn(text, ui)
        overlay = source("native", "src", "dolly_overlay_win.cpp")
        self.assertIn("!reshade_overlay_pending() && !pip_recording;", overlay)

    def test_fingerprint_covers_the_scene_not_the_matte(self):
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        for text in ("editor_scene_sandbox_snapshot()", "editor_scene_rig_snapshot()",
                     "editor_stage_fx_snapshot()", "editor_fx_filter_snapshot()",
                     "scene_sandbox_runtime::live_drag_fingerprint()",
                     "cinema_fingerprint(have_cine, cine)", "look_fingerprint(state)",
                     "state.scene_appearance_flags", "state.exposure_pin", "state.citadel_dof_focus",
                     "state.debug_view", "state.confetti_preset"):
            self.assertIn(text, ui)
        self.assertNotIn("print.add(std::uint64_t(matte));", ui)
        runtime = source("native", "src", "dolly_scene_sandbox_runtime_win.cpp")
        self.assertIn("std::uint64_t live_drag_fingerprint() noexcept {", runtime)

    def test_clock_jump_and_master_solo(self):
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        self.assertIn("in.timeline_drives = state.stage || timeline_mode() == 3;", ui)
        self.assertNotIn("timeline->active()", ui)
        self.assertIn("in.replay_playhead = state.playhead;", ui)
        self.assertIn("jump_suspend.manual_active = true;", ui)
        self.assertIn("editor_enqueue(EditorAction::Panel, 2);", ui)
        self.assertNotIn("EditorAction::Panel, 1", ui)
        self.assertNotIn("editor_anim_camera_solo()", ui)
        self.assertIn("pip::pip_master_uses_cuts(path->has_master()", ui)
        self.assertIn("cine.focus_enabled()", ui)

    def test_interrupted_gestures_never_commit(self):
        overlay = source("native", "src", "dolly_overlay_win.cpp")
        block = overlay[overlay.index("    if (!sandbox_drawn) {"):]
        self.assertLess(block.index("panel_ui.cancel_pip_interaction();"),
                        block.index("sandbox_interaction_active.store(false"))
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        self.assertIn("revision != pip_.wheel_revision", ui)
        self.assertIn("pip_.wheel_kind != pip_.kind", ui)
        aim = ui[ui.index("    if (pip_.aim_active) {"):]
        self.assertLess(aim.index("pip::aim_frame_end("),
                        aim.index("if (!editor_consume_boundless_look_delta(dx, dy)) {"))

    def test_weather_pip_surfaces_are_reclaimed(self):
        weather = source("native", "src", "dolly_weather_runtime_win.cpp")
        header = source("native", "include", "dolly_weather_runtime.hpp")
        overlay = source("native", "src", "dolly_overlay_win.cpp")
        self.assertIn("void reclaim_pip_surfaces() noexcept;", header)
        self.assertIn("void reclaim_pip_surfaces() noexcept {", weather)
        self.assertGreaterEqual(overlay.count("weather_runtime::reclaim_pip_surfaces();"), 2)
        self.assertIn("if (reclaim)\n                pip_reclaim_transient();", overlay)
        self.assertIn("else if (pip_playing_or_rec) {\n                pip_reclaim_transient();",
                      overlay)
        self.assertLess(overlay.index("pip_resources.restore(immediate, buffer, target);"),
                        overlay.index("else if (pip_playing_or_rec) {"))

    def test_master_cinema_and_same_view(self):
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        self.assertIn("pip::pip_target_timing(pip_.kind, clock, edit_time, edit_cam == active)", ui)
        self.assertIn("pip::main_source()", ui)
        bridge = source("native", "src", "bridge_win.cpp")
        self.assertIn("camera_pip::publish_main_source(main_source);", bridge)
        self.assertIn("main_source.pose = evaluated;", bridge)
        lock = bridge[bridge.index("main_source.pose = evaluated;"):]
        self.assertLess(lock.index("main_source.pose = evaluated;"),
                        lock.index("shape_with_cinema(manual_cine, time, evaluated"))

    def test_latched_burst_target_and_rendered_fov(self):
        overlay = source("native", "src", "dolly_overlay_win.cpp")
        self.assertIn("pip_latch.arm(pip_machine.burst_id(), pip_req.target, pip_req.fingerprint);",
                      overlay)
        self.assertIn("pip_latch.held(pip_machine.burst_id(), pip_req.fingerprint, moved)", overlay)
        self.assertNotIn("auto pip_target = pip_req.target;", overlay)
        self.assertIn("camera_pip::rendered_fov()", overlay)

    def test_shader_setup_checks_every_object(self):
        dx = source("native", "src", "dolly_camera_pip_dx11.cpp")
        self.assertIn("return vs_ && downsample_ps_ && copy_back_ps_ && linear_ && params_ && "
                      "opaque_ && raster_ &&\n           no_depth_;", dx)
        self.assertIn("give_up(\"camera pip: state creation failed\")", dx)

    def test_exposure_lock_respects_a_mid_burst_user_lock(self):
        bridge = source("native", "src", "bridge_win.cpp")
        restore = bridge[bridge.index("    void restore() noexcept {"):]
        restore = restore[:restore.index("};")]
        self.assertIn("if (!user_exposure_lock())", restore)
        self.assertIn("cvar.write(saved);", restore)

    def test_window_hides_during_playback_and_recording(self):
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        self.assertIn("if (state.playing || recording) {", ui)
        self.assertIn("editor_enqueue(EditorAction::Capture);", ui)
        self.assertIn("Master \\xC2\\xB7 %s", ui)
        self.assertIn("guide.opacity", ui)
        self.assertIn("cinema::kGuideSafe", ui)

    def test_source_menu_uses_kara_dropdown_styling(self):
        ui = source("native", "src", "dolly_camera_pip_ui.cpp")
        self.assertIn("k::DropdownListLook()", ui)
        self.assertIn("k::DropShadow(", ui)
        self.assertIn("k::PaintText(list, L.role, entry.label", ui)
        self.assertNotIn("ImGui::Selectable(", ui)
        self.assertNotIn("ImGui::Separator(", ui)


if __name__ == "__main__":
    unittest.main()
