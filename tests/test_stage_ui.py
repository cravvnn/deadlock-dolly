"""Home page Replay | Stage: saved mode, the page's two views, START dispatch and
the Stage startup wording. Every DollyApp here uses a scratch APPDATA."""
from __future__ import annotations

import json
import os
from pathlib import Path
import tempfile
import time
import tkinter as tk
import unittest
from unittest.mock import Mock, patch

from dolly import settings as prefs, stage_mode
from dolly.controller import Controller, STAGE_NO_REPLAY_SEEK
from dolly.ui import library_page

from test_stage_mode import stage_controller

NATIVE = "Native (experimental)"
CONSOLE = "Console (legacy)"


class SessionModeSettingTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / "library.json"

    def tearDown(self):
        self.temp.cleanup()

    def test_defaults_round_trip_and_known_maps(self):
        self.assertEqual(prefs.load_session_mode(self.path), ("replay", "dl_hideout"))
        prefs.save_session_mode("stage", "dl_midtown", self.path)
        self.assertEqual(prefs.load_session_mode(self.path), ("stage", "dl_midtown"))
        prefs.save_session_mode("replay", "dl_hideout", self.path)
        self.assertEqual(prefs.load_session_mode(self.path), ("replay", "dl_hideout"))
        self.assertEqual(prefs.STAGE_MAP_IDS, stage_mode.STAGE_MAPS)
        self.assertEqual(tuple(key for key, _label, _text in library_page.STAGE_MAPS), stage_mode.STAGE_MAPS)

    def test_invalid_values_fall_back_and_are_refused_on_save(self):
        for raw in ({"version": 1, "session_mode": "STAGE", "stage_map": "hero_testing"},
                    {"version": 1, "session_mode": 1, "stage_map": None},
                    {"version": 1, "session_mode": ["stage"], "stage_map": "dl_midtown "},
                    [1, 2], "text"):
            self.path.write_text(json.dumps(raw), encoding="utf-8")
            self.assertEqual(prefs.load_session_mode(self.path), ("replay", "dl_hideout"), raw)
        self.path.write_text("{not json", encoding="utf-8")
        self.assertEqual(prefs.load_session_mode(self.path), ("replay", "dl_hideout"))
        for mode, stage in (("Stage", "dl_hideout"), ("stage", "hero_testing"), ("", ""), (None, None)):
            with self.assertRaises(ValueError):
                prefs.save_session_mode(mode, stage, self.path)
        self.assertEqual(prefs.normalize_session_mode("stage"), "stage")
        self.assertEqual(prefs.normalize_stage_map("dl_midtown"), "dl_midtown")
        self.assertEqual(prefs.normalize_stage_map("street_test"), "dl_hideout")

    def test_sort_and_mode_share_library_json_without_losing_each_other(self):
        # A library.json from an older Dolly holds the sort alone.
        self.path.write_text(json.dumps({"version": 1, "replay_sort": "size_desc"}), encoding="utf-8")
        self.assertEqual(prefs.load_session_mode(self.path), ("replay", "dl_hideout"))
        prefs.save_session_mode("stage", "dl_midtown", self.path)
        self.assertEqual(prefs.load_replay_sort(self.path), "size_desc")
        prefs.save_replay_sort("name_asc", self.path)
        self.assertEqual(prefs.load_session_mode(self.path), ("stage", "dl_midtown"))
        raw = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(raw, {"version": 1, "replay_sort": "name_asc",
                               "session_mode": "stage", "stage_map": "dl_midtown"})
        # Invalid neighbours are dropped, never carried forward.
        self.path.write_text(json.dumps({"version": 1, "replay_sort": "biggest", "stage_map": "x"}),
                             encoding="utf-8")
        prefs.save_session_mode("replay", "dl_hideout", self.path)
        self.assertNotIn("replay_sort", json.loads(self.path.read_text(encoding="utf-8")))

    def test_settings_json_is_untouched(self):
        # The mode lives in library.json: settings.json keeps the version every Dolly reads.
        settings_file = Path(self.temp.name) / "settings.json"
        prefs.save_settings(prefs.AppSettings(game_path="C:/g/deadlock.exe"), settings_file)
        before = settings_file.read_bytes()
        prefs.save_session_mode("stage", "dl_midtown", self.path)
        self.assertEqual(settings_file.read_bytes(), before)
        self.assertEqual(json.loads(before)["version"], prefs.SETTINGS_VERSION)
        self.assertNotIn("session_mode", json.loads(before))


def pump(root, seconds=0.3):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        root.update()
        time.sleep(0.01)


class AppCase(unittest.TestCase):
    """A real DollyApp over a scratch APPDATA (no user profile is read or written)."""

    saved = None

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.env = patch.dict(os.environ, {"APPDATA": self.temp.name})
        self.env.start()
        if self.saved is not None:
            prefs.save_session_mode(*self.saved)
        from dolly import gui
        self.gui = gui
        self.root = tk.Tk()
        self.root.withdraw()
        with patch.object(gui.DollyApp, "_submit", return_value=False):
            self.app = gui.DollyApp(self.root)
        self.root.geometry("1200x810+0+0")
        self.app._select_page(self.app.setup_tab)
        pump(self.root)

    def show(self):
        """Map the window: the page only fits cards into a laid-out viewport."""
        self.root.deiconify()
        pump(self.root, 0.6)

    def tearDown(self):
        try:
            self.app.closed = True
            for job in self.root.tk.splitlist(self.root.tk.call("after", "info")):
                self.root.after_cancel(job)
            self.root.destroy()
        except tk.TclError:
            pass
        self.env.stop()
        self.temp.cleanup()


class LibraryPageModeTests(AppCase):
    def test_replay_view_is_the_default_and_unchanged(self):
        view, app = self.app.library_view, self.app
        self.assertEqual(view.mode, "replay")
        self.assertTrue(view.selected_card.visible and view.library_card.visible)
        self.assertFalse(view.stage_card.visible)
        for name in ("replay_tree", "selected_replay_text", "library_capture_toggle",
                     "home_camera_driver_combo", "play_replay_button", "cancel_startup_button"):
            self.assertIs(getattr(app, name), getattr(view, name))
        self.assertEqual(view.play_replay_button.cget("text"), "Open replay in Dolly")
        self.assertEqual(view.play_replay_button.cget("label"), "START")
        self.assertEqual(app.stage.subtitle_text.cget("text"), library_page.SUBTITLE)
        self.assertIn(view.stage_capture_toggle, app.capture_hotkey_checkboxes)
        self.assertIn(view.library_capture_toggle, app.capture_hotkey_checkboxes)

    def test_switching_swaps_cards_start_title_and_saves(self):
        view, app, page = self.app.library_view, self.app, self.app.library_view.library_page
        self.show()
        launch_top = view.launch_card.top
        view.mode_switch.buttons["stage"].invoke()
        pump(self.root)
        self.assertEqual(app.session_mode.get(), "stage")
        self.assertFalse(view.selected_card.visible or view.library_card.visible)
        self.assertTrue(view.stage_card.visible)
        self.assertEqual(view.launch_card.top, launch_top)
        self.assertEqual(view.play_replay_button.cget("text"), "Open stage in Dolly")
        self.assertEqual(view.play_replay_button.cget("label"), "START")
        self.assertEqual(app.stage.subtitle_text.cget("text"), library_page.STAGE_SUBTITLE)
        self.assertLessEqual(page.content_height, page.canvas.winfo_height())
        self.assertIsNone(page._bar_place)
        self.assertEqual(prefs.load_session_mode(), ("stage", "dl_hideout"))
        view.mode_switch.buttons["replay"].invoke()
        pump(self.root)
        self.assertTrue(view.selected_card.visible and view.library_card.visible)
        self.assertFalse(view.stage_card.visible)
        self.assertEqual(view.play_replay_button.cget("text"), "Open replay in Dolly")
        self.assertEqual(prefs.load_session_mode(), ("replay", "dl_hideout"))

    def test_map_choice_and_description(self):
        view, app = self.app.library_view, self.app
        view.set_mode("stage")
        pump(self.root)
        self.assertEqual(view.stage_map_label.get(), "Hideout")
        self.assertEqual(view.stage_map_text.get(), "Live Hideout - opens right after startup")
        self.assertEqual(tuple(view.stage_map_combo.cget("values")), ("Hideout", "Midtown"))
        view.stage_map_label.set("Midtown")
        self.assertEqual(app.stage_map.get(), "dl_midtown")
        self.assertEqual(view.stage_map_text.get(), "Live Midtown street map - ~4 s load, NPCs off")
        self.assertEqual(prefs.load_session_mode(), ("stage", "dl_midtown"))
        app.stage_map.set("dl_hideout")
        self.assertEqual(view.stage_map_label.get(), "Hideout")
        for text in (library_page.STAGE_INFO, library_page.STAGE_SUBTITLE, library_page.STAGE_DRIVER_NOTE,
                     *(t for row in library_page.STAGE_MAPS for t in row)):
            self.assertTrue(text.isascii() and "?" not in text, text)

    def test_console_driver_note_only_in_stage_mode(self):
        view, app = self.app.library_view, self.app
        app.camera_driver.set(CONSOLE)
        pump(self.root)
        self.assertFalse(view.stage_driver_note.winfo_manager())
        view.set_mode("stage")
        pump(self.root)
        self.assertTrue(view.stage_driver_note.winfo_manager())
        app.camera_driver.set(NATIVE)
        pump(self.root)
        self.assertFalse(view.stage_driver_note.winfo_manager())

    def test_no_scroll_at_design_and_compact_heights(self):
        view, page = self.app.library_view, self.app.library_view.library_page
        self.show()
        bars = self.app._bars_px()
        for page_height in (810, 700):
            geometry = f"{self.app._px(1200)}x{self.app._px(page_height) + bars}+0+0"
            self.root.geometry(geometry)
            heights = {}
            for mode in ("replay", "stage", "replay"):
                view.set_mode(mode)
                pump(self.root, 0.4)
                self.assertIsNone(page._bar_place, (geometry, mode))
                self.assertFalse(page._foot_packed, (geometry, mode))
                self.assertLessEqual(page.content_height, page.canvas.winfo_height(), (geometry, mode))
                heights.setdefault(mode, page.content_height)
                self.assertEqual(heights[mode], page.content_height, "switching back moved the page")
            self.assertGreaterEqual(int(view.replay_tree.cget("height")), library_page.TABLE_MIN_ROWS)

    def test_switch_locks_while_a_game_runs(self):
        view = self.app.library_view
        view.set_mode_enabled(False)
        self.assertEqual(str(view.stage_map_combo.cget("state")), "disabled")
        self.assertEqual(view.mode_switch.buttons["stage"].cget("state"), "disabled")
        view.mode_switch.buttons["stage"].invoke()
        self.assertEqual(view.mode, "replay")
        view.set_mode_enabled(True)
        self.assertEqual(str(view.stage_map_combo.cget("state")), "readonly")


class SavedStageModeTests(AppCase):
    saved = ("stage", "dl_midtown")

    def test_saved_stage_mode_opens_on_stage(self):
        view = self.app.library_view
        self.assertEqual(view.mode, "stage")
        self.assertEqual(view.stage_map_label.get(), "Midtown")
        self.assertTrue(view.stage_card.visible)
        self.assertEqual(self.app.stage.subtitle_text.cget("text"), library_page.STAGE_SUBTITLE)


class StartDispatchTests(AppCase):
    def submitted(self):
        calls = []

        def submit(label, function, callback=None):
            calls.append((label, function, callback))
            return True
        return calls, submit

    def start(self):
        calls, submit = self.submitted()
        errors = []
        with patch.object(self.app, "_submit", side_effect=submit), \
                patch.object(self.app, "_error", side_effect=lambda title, exc: errors.append(str(exc))), \
                patch.object(self.app.controller, "status", return_value={"game_running": False}):
            self.app._start_editing_session()
        return calls, errors

    def test_stage_mode_calls_start_stage_with_the_replay_lifecycle(self):
        app = self.app
        app.game_path.set("C:/Deadlock/game/bin/win64/deadlock.exe")
        app.camera_driver.set(NATIVE)
        app.session_mode.set("stage")
        app.stage_map.set("dl_midtown")
        calls, errors = self.start()
        self.assertEqual(errors, [])
        self.assertEqual(len(calls), 1)
        label, function, callback = calls[0]
        self.assertEqual(label, "Starting stage editor")
        self.assertEqual(callback, app._editing_started)
        self.assertIsNotNone(app.startup_cancel)
        self.assertTrue(app.startup_bar.running)
        with patch.object(app.controller, "start_stage", return_value={"stage_map": "dl_midtown"}) as stage, \
                patch.object(app.controller, "start_editing") as replay, \
                patch.object(app, "_commit_settings") as commit:
            function()
        replay.assert_not_called()
        commit.assert_called_once()
        self.assertNotIn("demo_path", commit.call_args.kwargs)
        self.assertEqual(stage.call_args.args, ("C:/Deadlock/game/bin/win64/deadlock.exe", "dl_midtown"))
        self.assertIs(stage.call_args.kwargs["native"], True)
        self.assertIs(stage.call_args.kwargs["cancel_event"], app.startup_cancel)

    def test_replay_mode_still_calls_start_editing(self):
        app = self.app
        app.game_path.set("C:/Deadlock/game/bin/win64/deadlock.exe")
        app.demo_path.set("C:/replays/match.dem")
        app.camera_driver.set(NATIVE)
        app.session_mode.set("replay")
        calls, errors = self.start()
        self.assertEqual(errors, [])
        self.assertEqual(calls[0][0], "Starting replay editor")
        with patch.object(app.controller, "start_stage") as stage, \
                patch.object(app.controller, "start_editing", return_value={}) as replay, \
                patch.object(app, "_commit_settings"):
            calls[0][1]()
        stage.assert_not_called()
        self.assertEqual(replay.call_args.args[:2], ("C:/Deadlock/game/bin/win64/deadlock.exe", "C:/replays/match.dem"))

    def test_stage_refuses_console_driver_and_missing_game(self):
        app = self.app
        app.session_mode.set("stage")
        app.game_path.set("C:/Deadlock/game/bin/win64/deadlock.exe")
        app.camera_driver.set(CONSOLE)
        calls, errors = self.start()
        self.assertEqual(calls, [])
        self.assertIn("Stage mode needs the Native camera driver", errors[0])
        self.assertIsNone(app.startup_cancel)
        app.camera_driver.set(NATIVE)
        app.game_path.set("")
        calls, errors = self.start()
        self.assertEqual(calls, [])
        self.assertIn("Deadlock executable", errors[0])

    def test_stage_ready_copy(self):
        app = self.app
        with (patch.object(self.gui.editor_session, "configure"),
              patch.object(app, "_submit", return_value=False),
              patch.object(app, "_offer_replay_tick_rate") as offer):
            app._editing_started({"stage_map": "dl_hideout", "game_running": True})
            self.assertTrue(app.startup_progress.get().startswith("Stage ready."))
            offer.assert_not_called()
            app._editing_started({"stage_map": None, "game_running": True})
            self.assertTrue(app.startup_progress.get().startswith("Replay paused and ready."))
            offer.assert_called_once_with({"stage_map": None, "game_running": True})


class StageSessionGuardTests(AppCase):
    def stage_status(self):
        return {"game_running": True, "connected": True, "stage_map": "dl_midtown",
                "startup_stage": "editing_ready", "unlocker_ready": True, "playing": False,
                "camera_backend": "native", "message": "Stage ready."}

    def test_replay_only_controls_are_off_on_a_stage(self):
        app = self.app
        app.video_reconstructed_audio.set(True)
        app._refresh_video(self.stage_status())
        self.assertFalse(app.video_reconstructed_audio.get())
        self.assertEqual(str(app.video_reconstructed_audio_check.cget("state")), "disabled")
        # Reference SFX (on by default for a stage) stands in for game audio.
        self.assertTrue(app.video_sfx_ref.get())
        self.assertEqual(str(app.video_game_audio_check.cget("state")), "disabled")
        errors = []
        with patch.object(app.controller, "status", return_value=self.stage_status()), \
                patch.object(app, "_error", side_effect=lambda title, exc: errors.append(str(exc))), \
                patch.object(app, "_submit") as submit:
            app._seek()
        submit.assert_not_called()
        self.assertIn("no replay to seek", errors[0])
        from dolly.path import Keyframe, Project
        app.project = Project(name="Stage", keyframes=[
            Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
        ])
        app.time_text.set("0.0")
        def fail_error(title, exc):
            raise RuntimeError(f"{title}: {exc}") from exc
        # In-game Seek here (`allow_stage=True`) still positions the stage camera.
        with patch.object(app.controller, "status", return_value=self.stage_status()), \
                patch.object(app, "_error", side_effect=fail_error), \
                patch.object(app, "_submit") as submit:
            app._seek(allow_stage=True)
        submit.assert_called_once()
        # Capture on a stage ignores "Replay timing" so keyframe 2 spaces out
        # instead of colliding at t=0.0.
        app.capture_mode.set("Replay timing")
        app.segment_seconds.set("2.5")
        captured_times = []
        def fake_capture(t):
            captured_times.append(t)
            return Keyframe(time=t, x=1, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0)
        with patch.object(app.controller, "status", return_value={**self.stage_status(), "tick": 0}), \
                patch.object(app, "_error", side_effect=fail_error), \
                patch.object(app.controller, "capture", side_effect=fake_capture), \
                patch.object(app, "_submit", side_effect=lambda _title, fn, done: done(fn())):
            app._capture_view("append")
        self.assertEqual(captured_times, [2.5])
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.5])
        self.check_stage_export()

    def test_stage_anim_capture_lands_at_the_anim_playhead(self):
        # Stage + Anim: Add camera lands at the Anim playhead, sorted by time,
        # and a capture within 0.02 s of a camera updates it in place.
        from dolly import anim_timeline
        from dolly.path import Keyframe, Project
        app = self.app
        tracks, _ = anim_timeline.add_strip({}, 7, 0x1001, 0.0, 1.0)
        app.project = Project(name="Stage", anim_timeline=tracks, keyframes=[
            Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
            Keyframe(time=5.0, x=5, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
        ])
        app.capture_mode.set("Timed shot")
        app.segment_seconds.set("2.5")
        shots = iter(range(100, 200))

        def fail_error(title, exc):
            raise RuntimeError(f"{title}: {exc}") from exc

        def fake_capture(t):
            return Keyframe(time=t, x=next(shots), y=0, z=0, pitch=0, yaw=0, roll=0,
                            aspect_ratio=1.0)

        def capture(status, playhead):
            app._anim_playhead = playhead
            with patch.object(app.controller, "status", return_value=status), \
                    patch.object(app, "_error", side_effect=fail_error), \
                    patch.object(app.controller, "capture", side_effect=fake_capture), \
                    patch.object(app, "_submit", side_effect=lambda _title, fn, done: done(fn())):
                app._capture_view("append")

        stage = {**self.stage_status(), "tick": 0}
        capture(stage, 2.35)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.35, 5.0])
        self.assertEqual(app.project.keyframes[1].x, 100)
        self.assertIn("Captured view 2 at 2.35 seconds", app.status_text.get())
        # Within 0.02 s of the 5 s camera: updated in place, its time kept.
        capture(stage, 4.99)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.35, 5.0])
        self.assertEqual(app.project.keyframes[2].x, 101)
        self.assertIn("Updated view 3 at 5 seconds", app.status_text.get())
        # Past the tolerance: a new camera at the playhead.
        capture(stage, 5.03)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.35, 5.0, 5.03])
        # Stage without Anim tracks: untouched playhead (0.0 s) keeps segment
        # spacing, while scrubbing the Anim playhead places the camera there.
        app.project = Project(name="Stage", keyframes=[
            Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
        ])
        capture(stage, 0.0)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.5])
        capture(stage, 7.0)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.5, 7.0])
        # Replay mode ignores the Anim playhead, tracks or not.
        app.project = Project(name="Replay", anim_timeline=tracks, keyframes=[
            Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
        ])
        capture({**stage, "stage_map": None}, 7.0)
        self.assertEqual([k.time for k in app.project.keyframes], [0.0, 2.5])

    def check_stage_export(self):
        """Stage Export (shares the guard test's app: one more Tk app per run
        exhausts the GDI budget of the whole suite)."""
        app = self.app
        app.video_source.set("Player POV")
        app._video_source_changed()
        app.video_reconstructed_audio.set(True)
        app._refresh_video(self.stage_status())
        state = lambda widget: str(widget.cget("state"))
        # Player POV, its replay duration, Reconstructed audio and RenderLock
        # read a replay: locked to the Camera path on a stage.
        self.assertEqual(app.video_source.get(), "Camera path")
        for widget in (app.video_source_combo, app.video_pov_duration_combo,
                       app.video_reconstructed_audio_check, app.renderlock_export_button):
            self.assertEqual(state(widget), "disabled")
        self.assertEqual(app.renderlock_status_text.get(), self.gui.STAGE_RENDERLOCK_HINT)
        self.assertEqual(app.video_start_button.cget("text"), "Record video")
        # The camera files and every other export setting stay available.
        # Reference SFX reads the Stage Anim timeline: offered (on) for Stage takes.
        self.assertTrue(app.video_sfx_ref.get())
        for widget in (app.video_ae_camera_check, app.video_usd_camera_check,
                       app.video_sfx_ref_check, app.video_depth_checkbox,
                       app.video_fixed_checkbox, *app.video_layer_checkboxes):
            self.assertNotEqual(state(widget), "disabled")
        for widget in (app.video_fps_combo, app.video_bitrate_combo, app.video_codec_combo,
                       app.video_speed_combo):
            self.assertEqual(state(widget), "readonly")
        # Reference SFX replaces live game audio on a stage: one WAV per take.
        self.assertEqual(state(app.video_game_audio_check), "disabled")
        self.assertTrue(self.gui.stage_sfx_only(True, app))
        self.assertFalse(self.gui.stage_sfx_only(False, app))
        info = app.video_audio_info
        if info is not None:
            self.assertIn(self.gui.STAGE_GAME_AUDIO_HINT, str(getattr(info, "text", "")))
        app.video_sfx_ref.set(False)
        app._refresh_video(self.stage_status())
        self.assertNotEqual(state(app.video_game_audio_check), "disabled")
        self.assertFalse(self.gui.stage_sfx_only(True, app))
        app.video_sfx_ref.set(True)
        app._refresh_video(self.stage_status())
        app.video_depth.set(True)
        app._refresh_video(self.stage_status())
        self.assertNotEqual(state(app.video_depth_exr_checkbox), "disabled")
        # A real-time stage take is sized at Export speed (its shot plays at it).
        from dolly.path import Keyframe, Project
        app.project = Project(name="Stage", keyframes=[
            Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0),
            Keyframe(time=2.0, x=5, y=0, z=0, pitch=0, yaw=0, roll=0, aspect_ratio=1.0)])
        app.video_fps.set("30")
        app.video_fixed_step.set(False)
        app.video_export_speed.set("0.25")
        self.assertIn("240 frames", self.gui.take_estimate_text(app))
        # RenderLock refuses a stage even when asked directly.
        with patch.object(app.controller, "status", return_value=self.stage_status()), \
                patch.object(app, "_submit") as submit:
            app._export_renderlock(destination="unused.crav")
        submit.assert_not_called()
        self.assertEqual(app.renderlock_status_text.get(), self.gui.STAGE_RENDERLOCK_HINT)
        # Back on a replay the source, its duration, audio and RenderLock return.
        replay = {**self.stage_status(), "stage_map": None}
        app._refresh_video(replay)
        self.assertEqual(state(app.video_source_combo), "readonly")
        self.assertEqual(state(app.video_pov_duration_combo), "readonly")
        self.assertNotEqual(state(app.video_reconstructed_audio_check), "disabled")
        self.assertNotEqual(state(app.renderlock_export_button), "disabled")
        self.assertNotEqual(app.renderlock_status_text.get(), self.gui.STAGE_RENDERLOCK_HINT)
        self.assertIn("60 frames", self.gui.take_estimate_text(app))

    def test_replay_session_keeps_reconstructed_audio(self):
        app = self.app
        status = {**self.stage_status(), "stage_map": None}
        app._refresh_video(status)
        self.assertNotEqual(str(app.video_reconstructed_audio_check.cget("state")), "disabled")

    def test_idle_hint_names_the_stage(self):
        app = self.app
        app._last_controller_message = ""
        app.session_mode.set("stage")
        app._poll()
        self.assertEqual(app.status_text.get(), self.gui.IDLE_STAGE_HINT)
        self.assertEqual(app.play_replay_button.cget("text"), "Open stage in Dolly")
        app.session_mode.set("replay")
        app._poll()
        self.assertEqual(app.status_text.get(), self.gui.IDLE_REPLAY_HINT)
        self.assertEqual(app.play_replay_button.cget("text"), "Open replay in Dolly")


class StageControllerGuardTests(unittest.TestCase):
    def test_replay_tick_and_relative_seeks_are_refused_on_a_stage(self):
        controller, console = stage_controller()
        for call in (lambda: controller.seek_replay_tick(100), lambda: controller.seek_relative(5)):
            with self.assertRaisesRegex(RuntimeError, STAGE_NO_REPLAY_SEEK):
                call()
        self.assertFalse(any("demo_goto" in sent for sent in console.requests))


class FakeMonitor:
    identity = {"pid": 1234}

    def __init__(self, _session):
        pass

    def sample(self):
        return {"coherent": True, "started": True, "ready": True, "completed": 4, "total": 4,
                "intro_phase": 3}

    def advance_intro(self):
        return False

    def close(self):
        pass


class StartupWordingTests(unittest.TestCase):
    def preload_messages(self, stage):
        controller, console = stage_controller(stage=stage)
        console.values["citadel_hud_visible"] = 1.0
        controller._startup_evidence = {}
        controller._automatic_hideout_check = lambda _frame: {"method": "test"}
        messages = []
        original = controller._message

        def record(message, **changes):
            messages.append(message)
            return original(message, **changes)
        controller._message = record

        def wait(ready, _label, _cancel, timeout=None):
            for _ in range(10):
                result = ready()
                if result is not None:
                    return result
            raise AssertionError("preload never settled")
        controller._startup_wait = wait
        with patch("dolly.controller.PreloadMonitor", FakeMonitor):
            controller._wait_dashboard_preload(0, None)
        return messages

    def test_stage_startup_says_stage(self):
        messages = self.preload_messages("dl_midtown")
        self.assertIn("shaders loading, please wait - 4 of 4 in the current batch. "
                      "Your stage will open automatically when ready.", messages)
        self.assertEqual(messages[-1], "Map and shader preload complete. Opening your stage...")
        self.assertFalse(any("replay" in message.lower() for message in messages), messages)

    def test_replay_startup_keeps_its_wording(self):
        messages = self.preload_messages(None)
        self.assertIn("shaders loading, please wait - 4 of 4 in the current batch. "
                      "Your replay will open automatically when ready.", messages)
        self.assertEqual(messages[-1], "Map and shader preload complete. Opening your selected replay\u2026")

    def test_preload_unavailable_wording(self):
        controller, _ = stage_controller()
        controller._startup_evidence = {}
        stage = str(controller._preload_unavailable({}, 130.0, "no_progress"))
        self.assertIn("Dolly continues opening your stage", stage)
        self.assertNotIn("replay", stage)
        controller._stage_map = None
        replay = str(controller._preload_unavailable({}, 130.0, "no_progress"))
        self.assertIn("load the selected replay from Startup controls", replay)


if __name__ == "__main__":
    unittest.main()
