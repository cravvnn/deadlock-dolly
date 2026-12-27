"""Regression tests for F9 / server-reload hardening across Fast Replay Stream and Stage."""
from __future__ import annotations

from pathlib import Path
import unittest
from unittest.mock import patch

from dolly.controller import Controller
from dolly.path import Project
from test_fast_replay import ControllerFixture


class F9AndServerReloadHardeningTests(ControllerFixture, unittest.TestCase):
    def setUp(self):
        super().setUp()
        c = self.controller
        self.server = self.load_and_attach()
        c._seek_tick(9000)
        c._probe_result = {"capabilities": {"spec_goto": True, "cl_citadel_forceangles": True}}

    def test_f9_stays_on_fast_stream_without_reloading_or_dropping_look_cvars(self):
        c = self.controller
        sent_before = list(c._console.sent)
        cvar_values = {"citadel_hud_visible": 0, "citadel_hide_replay_hud": 1, "hud_free_cursor": 0}

        def fake_request(command, **_kw):
            parts = []
            for piece in command.split(";"):
                tokens = piece.strip().split()
                if not tokens:
                    continue
                if len(tokens) == 2:
                    cvar_values[tokens[0]] = int(float(tokens[1]))
                if tokens[0] in cvar_values:
                    parts.append(f"{tokens[0]} = {cvar_values[tokens[0]]}")
            return "\n".join(parts)

        with patch.object(Controller, "_request", lambda self, cmd, **kw: fake_request(cmd, **kw)), \
                patch.object(Controller, "_own_health_hud_value", lambda self: None), \
                patch.object(Controller, "_halt", lambda self, **kw: None), \
                patch.object(Controller, "_restore_spectator_view", lambda self: None), \
                patch.object(Controller, "_restore_spectator_hero", lambda self: None):
            c.toggle_game_ui(True)
        self.assertTrue(c._fast_active())
        self.assertEqual(c._console.sent, sent_before)
        self.assertEqual(cvar_values, {
            "citadel_hud_visible": 1,
            "citadel_hide_replay_hud": 1,
            "hud_free_cursor": 1,
        })
        self.assertFalse(hasattr(c, "handoff_to_native_f9"))
        self.assertFalse(hasattr(c, "return_to_fast_stream"))

    def test_load_replay_pauses_active_fast_stream_before_closing(self):
        c = self.controller
        # Resume the stream first so pause() must actively fire before close().
        c._request("demo_resume")
        self.server.calls.clear()
        c.load_replay()
        pause_idx = next(i for i, call in enumerate(self.server.calls) if call == ("pause",))
        close_idx = next(i for i, call in enumerate(self.server.calls) if call == ("close",))
        self.assertLess(pause_idx, close_idx)

    def test_toggle_game_ui_blocks_while_recording_except_internal_recovery(self):
        c = self.controller
        with patch.object(Controller, "_recorder_active", lambda self: True):
            # Fast Stream Replay
            with self.assertRaisesRegex(RuntimeError, "Finish recording before opening the game UI"):
                c.toggle_game_ui(True)
            # Stage mode
            c._stage_map = "dl_midtown"
            with self.assertRaisesRegex(RuntimeError, "Finish recording before playing the hero"):
                c.toggle_game_ui(True)
            # Internal error-recovery handoff (_allow_during_recording=True) is NOT blocked.
            c._stage_map = None

            class _Reached(Exception):
                pass

            with patch.object(Controller, "_remember_game_ui_settings", lambda self: None), \
                    patch.object(Controller, "_halt", lambda self, **kw: (_ for _ in ()).throw(_Reached())):
                with self.assertRaises(_Reached):
                    c.toggle_game_ui(True, _allow_during_recording=True)

    def test_play_pov_on_fast_stream_syncs_speed_and_lockstep_export(self):
        c = self.controller
        c._pov_active = True
        c._pov_ui_pending = False
        c._follow_active = True
        project = Project.from_dict({
            "version": 1,
            "name": "pov-fast",
            "start_tick": 9000,
            "tick_rate": 64.0,
            "keyframes": [
                {"time": 0.0, "x": 0.0, "y": 0.0, "z": 0.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0},
                {"time": 2.0, "x": 0.0, "y": 0.0, "z": 0.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0},
            ],
        })
        c._session.native.prepare = lambda *a, **k: None
        c._session.native.play = lambda *a, **k: None
        c._session.native.configure_editor = lambda **k: None

        class _NoopThread:
            def __init__(self, *a, **k):
                pass

            def start(self):
                pass

            def is_alive(self):
                return False

        with patch.object(Controller, "_recorder_active", lambda self: True), \
                patch.object(Controller, "_wait_for_recorder_ready", lambda self: None), \
                patch.object(Controller, "_prepare_native_shot_replay", lambda self: None), \
                patch("dolly.controller.threading.Thread", _NoopThread):
            c.play_pov(project, speed=0.5)
        self.assertEqual(c._fast.rate, 0.5)
        self.assertTrue(c._fast.exporting)

        with patch.object(Controller, "_halt", lambda self, **kw: None), \
                patch.object(Controller, "_finish_playback", lambda self: None):
            c.finish_pov_recording()
        self.assertFalse(c._fast.exporting)

    def test_prepare_pov_recording_seeks_when_fast_stream_and_engine_ticks_diverge(self):
        c = self.controller
        c._follow_active = True
        c._game_ui_visible = False
        c._demo = Path("161440090.dem")
        c._session.native._tick = 51160
        c._session.native._frame = 100
        # Fast replay ring reports 51164 while paused engine sits at 51160.
        fast_tick = [51164]
        seek_calls = []

        def fake_status():
            c._session.native._frame += 1
            return {"paused": True, "tick": c._session.native._tick,
                    "frame_count": c._session.native._frame, "demo_name": "161440090.dem"}

        def fake_seek(project, start):
            seek_calls.append(project.start_tick)
            fast_tick[0] = project.start_tick
            c._session.native._tick = project.start_tick
            return {"tick": project.start_tick, "playing": True, "name": "161440090.dem"}

        c._session.native.status = fake_status
        project = Project.from_dict({
            "version": 1,
            "name": "Player POV",
            "start_tick": 51164,
            "tick_rate": 64.0,
            "keyframes": [
                {"time": 0.0, "x": 0.0, "y": 0.0, "z": 0.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0},
                {"time": 2.0, "x": 0.0, "y": 0.0, "z": 0.0, "pitch": 0.0, "yaw": 0.0, "roll": 0.0, "fov": 90.0},
            ],
        })
        with patch.object(Controller, "_require_recording_bridge", lambda self, _m: self._session.native), \
                patch.object(Controller, "_request", lambda self, _cmd, **kw: ""), \
                patch.object(Controller, "_require_demo", lambda self, **kw: {"tick": fast_tick[0], "playing": True, "name": "161440090.dem"}), \
                patch.object(Controller, "_seek", lambda self, proj, st: fake_seek(proj, st)), \
                patch.object(Controller, "_require_connection", lambda self: None), \
                patch.object(Controller, "_require_native_demo", lambda self, *a, **kw: None), \
                patch.object(Controller, "_remember_game_ui_settings", lambda self: None), \
                patch.object(Controller, "_hide_game_ui", lambda self: None):
            c.prepare_pov_recording(project)
        self.assertEqual(seek_calls, [51164])
        self.assertEqual(c._recording_replay, (c._session, str(c._demo), 51164))

    def test_transition_replay_to_stage_flushes_replay_journals_and_reasserts_look_cvars(self):
        c = Controller.__new__(Controller)
        calls = []
        c._classic_map_no_snow = True
        c._glow_disabled = True
        c._healthbars_hidden = True
        c._healthbar_restore = {"citadel_hud_healthbar_show": 1}
        c._stage_map = None
        c._native_active = True
        c._native_manual = True
        c._game_ui_visible = False
        c._game_ui_restore = {"citadel_hud_visible": 1}
        c._playback_restore = {"host_timescale": 1}
        c._restore = {"fov_desired": 90}
        c._game_hero_restore = ("sess", Path("a.dem"), "hero.vmdl")

        class _FakeFast:
            def pause(self):
                calls.append("fast_pause")

        class _FakeBridge:
            def release(self):
                calls.append("release")

            def configure_editor(self, **kw):
                calls.append(f"configure_editor:{kw.get('stage')}")

        bridge = _FakeBridge()
        c._fast = _FakeFast()
        c._native_bridge = lambda: bridge
        c._alive = lambda: True
        c._fast_active = lambda: True
        c._close_fast_replay = lambda: calls.append("close_fast_replay")
        c._restore_game_ui_settings = lambda: calls.append("restore_ui")
        c._request = lambda cmd, **kw: calls.append(f"req:{cmd}")
        c._enter_stage_map = lambda b, ce=None: calls.append(f"enter_stage_map:{c._stage_map}")
        c._apply_seasonal_snow_disabled = lambda **kw: calls.append("apply_no_snow")
        c._apply_citadel_glow = lambda: calls.append("apply_glow")
        c._write_look_values = lambda vals: calls.append(("write_look", dict(vals)))
        c._publish_stage_weather_map = lambda b: calls.append("publish_weather")
        c.probe = lambda: calls.append("probe")
        c.status = lambda: {"stage": True, "stage_map": c._stage_map}

        c.transition_replay_to_stage_in_place(stage_map="dl_midtown")
        self.assertLess(calls.index("fast_pause"), calls.index("close_fast_replay"))
        self.assertIn("restore_ui", calls)
        self.assertEqual(c._game_ui_restore, {})
        self.assertEqual(c._playback_restore, {})
        self.assertEqual(c._restore, {})
        self.assertIsNone(c._game_hero_restore)
        self.assertIn("apply_no_snow", calls)
        self.assertIn("apply_glow", calls)
        self.assertIn(("write_look", {"citadel_hud_healthbar_show": 0}), calls)


if __name__ == "__main__":
    unittest.main()
