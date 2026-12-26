"""Unit tests for Drop 5 (C4-5) 4-Way In-Place Hot Switcher in dolly.controller.

Verifies all 4 transitions (Replay->Replay, Stage->Stage, Replay->Stage,
Stage->Replay), same-asset fast paths, custom map mount guard, journal
flushing order, and cancel/fault safety matching dolly/FilmHotSwitch.tla.
"""
from __future__ import annotations

from pathlib import Path
import tempfile
import threading
from types import SimpleNamespace
import unittest

from dolly import controller as ctrl_mod
from dolly import launcher


class _FakeBridge:
    def __init__(self) -> None:
        self.calls: list[tuple] = []
        self.frame_count = 100

    def release(self) -> None:
        self.calls.append(("release",))

    def configure_editor(self, *, enabled: bool, stage: bool, owner: str) -> None:
        self.calls.append(("configure_editor", enabled, stage, owner))

    def configure_stage_fx(self, cues) -> None:
        self.calls.append(("configure_stage_fx", tuple(cues)))

    def configure_stage_constraints(self, items) -> None:
        self.calls.append(("configure_stage_constraints", tuple(items)))

    def configure_scene_sandbox(self, items, *, active: bool = False) -> None:
        self.calls.append(("configure_scene_sandbox", tuple(items), bool(active)))

    def scene_sandbox_status(self) -> dict:
        return {"world_ready": True, "world_generation": 2}

    def status(self) -> dict:
        return {"frame_count": self.frame_count, "state": "stopped"}


class _FakeFast:
    def __init__(self, log: list) -> None:
        self.log = log

    def pause(self) -> None:
        self.log.append("fast.pause")


class _StubController(ctrl_mod.Controller):
    def __init__(self, *, stage_map=None, demo=None, custom_map=None) -> None:
        self._op_lock = threading.RLock()
        self._state_lock = threading.RLock()
        self._state: dict = {}
        self._log_callback = None
        self._bridge = _FakeBridge()
        self._stage_map = stage_map
        self._demo = Path(demo) if demo else None
        self._native_active = True
        self._native_manual = True
        self._game_ui_visible = False
        self._game_ui_restore = {"hud": 1} if stage_map is None else {}
        self._playback_restore = {"pb": 1} if stage_map is None else {}
        self._replay_hud_restore = {"rh": 1} if stage_map is None else {}
        self._restore = {"r": 1} if stage_map is None else {}
        self._stage_restore = {"sr": 1} if stage_map is not None else {}
        self._stage_particles_hidden_at = 1.0 if stage_map is not None else None
        self._game_hero_restore = 1 if stage_map is None else None
        self._participant_follow = "p1" if stage_map is None else None
        self._session = SimpleNamespace(custom_map=custom_map)
        self.log: list = []
        self._fast = _FakeFast(self.log)
        self._fast_on = stage_map is None
        self._alive_flag = True

    def _native_bridge(self):
        return self._bridge

    def _alive(self) -> bool:
        return self._alive_flag

    def _fast_active(self) -> bool:
        return self._fast_on

    def _close_fast_replay(self) -> None:
        self._fast_on = False
        self.log.append("close_fast")

    def _release_replay_camera(self) -> None:
        self.log.append("release_replay_camera")

    def _restore_game_ui_settings(self) -> None:
        self.log.append(("restore_game_ui", self._stage_map))
        self._game_ui_restore.clear()

    def _restore_stage_settings(self) -> None:
        self.log.append(("restore_stage", self._stage_map))
        self._stage_restore.clear()

    def _request(self, cmd: str, timeout: float = 4.0, allow_error: bool = False):
        self.log.append(("cmd", cmd))
        if cmd == "demo_info":
            return "Currently not playing a demo."
        return ""

    def _enter_stage_map(self, bridge, cancel_event) -> None:
        self.log.append(("enter_stage_map", self._stage_map))

    def _finish_replay_startup(self, bridge, initial_frame, cancel_event) -> None:
        self.log.append(("finish_replay_startup", str(self._demo)))
        self._fast_on = True

    def _reassert_session_look_cvars(self, include_heavy=False, best_effort=True) -> None:
        self.log.append("reassert_look")

    def _publish_stage_weather_map(self, bridge) -> None:
        self.log.append(("publish_weather", self._stage_map))

    def probe(self):
        self.log.append(("probe", self._stage_map, str(self._demo) if self._demo else None))
        return {}

    def status(self):
        return {
            "stage": self._stage_map is not None,
            "stage_map": self._stage_map,
            "demo": str(self._demo) if self._demo else None,
        }


class HotSwitchTests(unittest.TestCase):
    def _make_demo(self, root: Path, name: str) -> Path:
        p = root / name
        p.write_bytes(b"PBDEMS2\0" + b"\0" * 64)
        return p

    def test_replay_to_replay_same_demo_is_fast_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            dem = self._make_demo(Path(tmp), "match_a.dem")
            c = _StubController(stage_map=None, demo=dem)
            res = c.switch_session_for_shot("replay", demo_path=dem)
            self.assertFalse(res["stage"])
            self.assertEqual(res["demo"], str(dem))
            # Fast path releases bridge without demo_stop or reload.
            self.assertIn(("release",), c._bridge.calls)
            self.assertEqual(c.log, [])

    def test_replay_to_replay_different_demo_tears_down_cleanly(self):
        with tempfile.TemporaryDirectory() as tmp:
            dem_a = self._make_demo(Path(tmp), "match_a.dem")
            dem_b = self._make_demo(Path(tmp), "match_b.dem")
            c = _StubController(stage_map=None, demo=dem_a)
            res = c.switch_session_for_shot("replay", demo_path=dem_b)
            self.assertFalse(res["stage"])
            self.assertEqual(res["demo"], str(dem_b))
            self.assertIn(("release",), c._bridge.calls)
            self.assertIn("fast.pause", c.log)
            self.assertIn("close_fast", c.log)
            self.assertIn(("cmd", "demo_stop"), c.log)
            self.assertIn(("finish_replay_startup", str(dem_b)), c.log)
            self.assertIn(("configure_editor", True, False, "panel"), c._bridge.calls)
            self.assertEqual(c._game_ui_restore, {})

    def test_stage_to_stage_same_map_is_fast_path(self):
        c = _StubController(stage_map="dl_midtown")
        res = c.switch_session_for_shot("stage", stage_map="dl_midtown")
        self.assertTrue(res["stage"])
        self.assertEqual(res["stage_map"], "dl_midtown")
        self.assertIn(("release",), c._bridge.calls)
        self.assertEqual(c.log, [])

    def test_stage_to_stage_different_map_reloads_and_flushes(self):
        c = _StubController(stage_map="dl_midtown")
        res = c.switch_session_for_shot("stage", stage_map="dl_hideout")
        self.assertTrue(res["stage"])
        self.assertEqual(res["stage_map"], "dl_hideout")
        self.assertIn(("configure_stage_fx", ()), c._bridge.calls)
        self.assertIn(("restore_stage", "dl_midtown"), c.log)
        self.assertIn(("enter_stage_map", "dl_hideout"), c.log)
        self.assertIn(("configure_editor", True, True, "panel"), c._bridge.calls)

    def test_replay_to_stage_flushes_journals_before_switching_stage_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            dem = self._make_demo(Path(tmp), "match_a.dem")
            c = _StubController(stage_map=None, demo=dem)
            res = c.switch_session_for_shot("stage", stage_map="dl_midtown")
            self.assertTrue(res["stage"])
            self.assertEqual(res["stage_map"], "dl_midtown")
            self.assertIsNone(c._demo)
            self.assertIn(("restore_game_ui", None), c.log)
            self.assertIn(("cmd", "sv_cheats 1"), c.log)
            self.assertIn(("configure_editor", True, True, "panel"), c._bridge.calls)
            self.assertEqual(c._state.get("startup_stage"), "editing_ready")

    def test_stage_to_replay_restores_stage_journals_and_loads_demo(self):
        with tempfile.TemporaryDirectory() as tmp:
            dem = self._make_demo(Path(tmp), "match_b.dem")
            c = _StubController(stage_map="dl_midtown")
            res = c.switch_session_for_shot("replay", demo_path=dem)
            self.assertFalse(res["stage"])
            self.assertIsNone(c._stage_map)
            self.assertEqual(res["demo"], str(dem))
            self.assertIn(("configure_scene_sandbox", (), False), c._bridge.calls)
            self.assertIn(("configure_stage_fx", ()), c._bridge.calls)
            self.assertIn(("restore_stage", "dl_midtown"), c.log)
            self.assertIn(("cmd", "disconnect"), c.log)
            self.assertIn(("configure_editor", True, False, "panel"), c._bridge.calls)
            self.assertIn(("finish_replay_startup", str(dem)), c.log)

    def test_fault_after_stop_clears_stale_mode_and_releases_bridge(self):
        with tempfile.TemporaryDirectory() as tmp:
            dem = self._make_demo(Path(tmp), "match_fail.dem")
            c = _StubController(stage_map="dl_midtown")

            def _boom(bridge, initial_frame, cancel_event):
                raise RuntimeError("Simulated demo load failure")

            c._finish_replay_startup = _boom
            with self.assertRaises(RuntimeError):
                c.switch_session_for_shot("replay", demo_path=dem)
            self.assertIsNone(c._demo)
            self.assertIsNone(c._stage_map)
            self.assertIn(("release",), c._bridge.calls)

    def test_unmounted_custom_stage_map_fails_fast_without_teardown(self):
        c = _StubController(stage_map="dl_midtown", custom_map={"map_name": "other_custom"})
        with self.assertRaises(ValueError) as ctx:
            c.switch_session_for_shot("stage", stage_map="greenscreen_arena")
        self.assertIn("not mounted", str(ctx.exception))
        self.assertEqual(c._bridge.calls, [])
        self.assertEqual(c._stage_map, "dl_midtown")

    def test_cancel_event_stops_switch_cleanly_without_corrupting_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            dem = self._make_demo(Path(tmp), "match_c.dem")
            c = _StubController(stage_map="dl_midtown")
            ev = threading.Event()
            ev.set()
            with self.assertRaises(RuntimeError) as ctx:
                c.switch_session_for_shot("replay", demo_path=dem, cancel_event=ev)
            self.assertIn("cancelled", str(ctx.exception).lower())
            self.assertFalse(c._native_active)
            self.assertIn(("release",), c._bridge.calls)
            self.assertEqual(c._stage_map, "dl_midtown")


if __name__ == "__main__":
    unittest.main()
