"""Regression tests for F9 / server-reload hardening across Replay, Fast Stream, and Stage."""
from __future__ import annotations

from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from dolly.controller import (
    Controller,
    DRAW_PARTICLES_CVAR,
    EXPOSURE_LOCK_CVARS,
    EXPOSURE_PIN_CVAR,
    NO_POP_IN_CVARS,
)
from dolly.path import Project
from test_fast_replay import ControllerFixture


class F9AndServerReloadHardeningTests(ControllerFixture, unittest.TestCase):
    def setUp(self):
        super().setUp()
        c = self.controller
        self.server = self.load_and_attach()
        c._seek_tick(9000)
        c._probe_result = {"capabilities": {"spec_goto": True, "cl_citadel_forceangles": True}}
        self.waits = []
        self.seeks = []
        self.flights = []
        test = self

        def wait(_self, _check, label, *_args, **_kwargs):
            test.waits.append((label, _self._loop_hold))
            return {"tick": 5}

        def seek(_self, tick):
            test.seeks.append((int(tick), _self._fast_active(), _self._loop_hold))
            return {"tick": int(tick)}

        def on_request(command):
            if command == "demo_pause":
                for server in self.servers:
                    server.calls.append(("engine_paused",))

        c._console.on_request = on_request
        patcher = patch.multiple(
            Controller,
            _startup_wait=wait,
            _wait_replay_camera=lambda *a, **k: None,
            _handoff_seek=seek,
            _require_demo=lambda self, require_tick=True: {
                "name": "143834373.dem", "tick": 9000, "paused": True,
            },
            enter_native_flight=lambda self, *a, **k: test.flights.append(k.get("owner", "flight")),
        )
        patcher.start()
        self.addCleanup(patcher.stop)

    def _enable_all_session_look_settings(self):
        c = self.controller
        c._near_opacity_restore = {"r_citadel_near_fade": 0}
        no_pop_key = next(iter(NO_POP_IN_CVARS))
        c._no_pop_in_restore = {no_pop_key: 0}
        c._classic_map_no_snow = True
        ae_key = next(iter(EXPOSURE_LOCK_CVARS))
        c._ae_lock_restore = {ae_key: 0}
        c._exposure_pin_restore = {EXPOSURE_PIN_CVAR: 0.0}
        c._exposure_pin_value = 1.25
        c._particles_hidden_restore = {DRAW_PARTICLES_CVAR: 1}
        c._healthbars_hidden = True
        c._healthbar_restore = {"citadel_hud_healthbar_show": 1}
        c._glow_disabled = True
        return no_pop_key, ae_key

    def test_handoff_and_return_reassert_all_session_look_cvars(self):
        c = self.controller
        no_pop_key, ae_key = self._enable_all_session_look_settings()
        writes, snow_calls, glow_calls = [], [], []

        with patch.object(Controller, "_write_look_values", lambda self, vals: writes.append(dict(vals))), \
                patch.object(Controller, "_apply_seasonal_snow_disabled",
                             lambda self, **kw: snow_calls.append(kw)), \
                patch.object(Controller, "_apply_citadel_glow", lambda self: glow_calls.append(True)):
            c.handoff_to_native_f9()
            self.assertEqual(len(snow_calls), 1)
            self.assertEqual(len(glow_calls), 1)
            merged = {}
            for w in writes:
                merged.update(w)
            self.assertEqual(merged["r_citadel_near_fade"], 1)
            self.assertEqual(merged[no_pop_key], NO_POP_IN_CVARS[no_pop_key])
            self.assertEqual(merged[ae_key], EXPOSURE_LOCK_CVARS[ae_key])
            self.assertEqual(merged[EXPOSURE_PIN_CVAR], 1.25)
            self.assertEqual(merged[DRAW_PARTICLES_CVAR], 0)
            self.assertEqual(merged["citadel_hud_healthbar_show"], 0)

            writes.clear()
            snow_calls.clear()
            glow_calls.clear()
            c.return_to_fast_stream()
            self.assertTrue(c._fast_active())
            self.assertEqual(len(snow_calls), 1)
            self.assertEqual(len(glow_calls), 1)
            merged_back = {}
            for w in writes:
                merged_back.update(w)
            self.assertEqual(merged_back["r_citadel_near_fade"], 1)
            self.assertEqual(merged_back[EXPOSURE_PIN_CVAR], 1.25)
            self.assertEqual(merged_back[DRAW_PARTICLES_CVAR], 0)

    def test_loop_stays_suspended_across_full_f9_handoff_and_fast_stream_return(self):
        c = self.controller
        c.handoff_to_native_f9()
        self.assertTrue(self.waits)
        self.assertTrue(all(hold > 0 for _, hold in self.waits), self.waits)
        self.assertTrue(all(hold > 0 for _, _, hold in self.seeks), self.seeks)
        self.assertEqual(c._loop_hold, 0)

        self.waits.clear()
        self.seeks.clear()
        c.return_to_fast_stream()
        self.assertTrue(self.waits)
        self.assertTrue(all(hold > 0 for _, hold in self.waits), self.waits)
        self.assertTrue(all(hold > 0 for _, _, hold in self.seeks), self.seeks)
        self.assertEqual(c._loop_hold, 0)

    def test_load_replay_pauses_active_fast_stream_before_closing(self):
        c = self.controller
        # Resume the stream first so pause() must actively fire before close().
        c._request("demo_resume")
        self.server.calls.clear()
        c.load_replay()
        pause_idx = next(i for i, call in enumerate(self.server.calls) if call == ("pause",))
        close_idx = next(i for i, call in enumerate(self.server.calls) if call == ("close",))
        self.assertLess(pause_idx, close_idx)

    def test_return_to_fast_stream_failure_closes_unattached_helper_and_keeps_classic_f9(self):
        c = self.controller
        c.handoff_to_native_f9()
        self.assertTrue(c._classic_f9_handoff)
        prior_handoff = dict(c._fast_handoff)

        def fail_wait(_self, _check, label, *_args, **_kwargs):
            if "replay stream" in label:
                raise RuntimeError("stub load timed out")
            return {"tick": 5}

        with patch.object(Controller, "_startup_wait", fail_wait):
            with self.assertRaisesRegex(RuntimeError, "stub load timed out"):
                c.return_to_fast_stream()

        # The failed helper was closed (never leaked) and classic F9 state remains recoverable.
        self.assertIsNone(c._fast)
        self.assertIn(("close",), self.servers[-1].calls)
        self.assertTrue(c._classic_f9_handoff)
        self.assertEqual(c._fast_handoff, prior_handoff)
        self.assertTrue(c.fast_replay_status()["can_return"])
        self.assertEqual(c._loop_hold, 0)

    def test_return_to_fast_stream_preserves_panel_owner_when_invoked_from_panel(self):
        c = self.controller
        c.handoff_to_native_f9()
        self.flights.clear()
        c._session.native.editor_status = lambda: {"input_mode": "panel"}
        c.return_to_fast_stream()
        self.assertEqual(self.flights, ["panel"])

    def test_handoff_preserves_followed_participant_hero_for_native_f9(self):
        c = self.controller
        c._participant_follow = {
            "session": c._session,
            "demo": c._demo,
            "identifier": 7,
        }
        c._session.native.editor_roster = lambda: {
            "available": True,
            "players": [
                {"player_id": 7, "entity_index": 12, "handle": 99,
                 "model_path": "models/heroes_staging/atlas/atlas.vmdl"},
            ],
        }
        c.handoff_to_native_f9()
        self.assertEqual(
            c._game_hero_restore,
            (c._session, c._demo, "models/heroes_staging/atlas/atlas.vmdl"),
        )

    def test_toggle_game_ui_blocks_while_recording_in_all_modes_except_internal_recovery(self):
        c = self.controller
        with patch.object(Controller, "_recorder_active", lambda self: True):
            # Fast Stream
            with self.assertRaisesRegex(RuntimeError, "Finish recording before opening Native F9"):
                c.toggle_game_ui(True)
            # Classic Replay
            c._close_fast_replay()
            with self.assertRaisesRegex(RuntimeError, "Finish recording before opening the game UI"):
                c.toggle_game_ui(True)
            # Stage mode
            c._stage_map = "dl_midtown"
            with self.assertRaisesRegex(RuntimeError, "Finish recording before playing the hero"):
                c.toggle_game_ui(True)
            # Internal error-recovery handoff (_stream_handoff=False) is NOT blocked.
            c._stage_map = None

            class _Reached(Exception):
                pass

            with patch.object(Controller, "_remember_game_ui_settings", lambda self: None), \
                    patch.object(Controller, "_halt", lambda self, **kw: (_ for _ in ()).throw(_Reached())):
                with self.assertRaises(_Reached):
                    c.toggle_game_ui(True, _stream_handoff=False)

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
        c._classic_f9_handoff = True
        c._fast_handoff = {"tick": 100}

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
        self.assertFalse(c._classic_f9_handoff)
        self.assertIsNone(c._fast_handoff)
        self.assertIn("apply_no_snow", calls)
        self.assertIn("apply_glow", calls)
        self.assertIn(("write_look", {"citadel_hud_healthbar_show": 0}), calls)


if __name__ == "__main__":
    unittest.main()
