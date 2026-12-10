"""B-12 loop region controller logic: the classic fallback decision, engine
routing and holds, range export windows, the resume offer and the FX filter
hooks."""
from __future__ import annotations

import itertools
from pathlib import Path
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from dolly import demo_loop, demo_workspace as dw
from dolly import fast_replay as fr
from dolly.controller import Controller
from dolly.demo_loop import DemoWorkspaceMixin, classic_loop_decision, range_export_window
from dolly.fx_filter import FX_FILTER_DEFAULT


class FakeFast:
    def __init__(self):
        self.attached = True
        self.loop = (False, 0, 0)
        self.calls = []
        self.total_ticks = 100000
        self.info = {}
        self.exporting = False

    def set_loop(self, enabled, in_tick=0, out_tick=0):
        self.calls.append((bool(enabled), int(in_tick), int(out_tick)))
        self.loop = (bool(enabled), int(in_tick), int(out_tick))


class Ctrl(DemoWorkspaceMixin):
    def __init__(self, fast=None):
        self._stage_map = None
        self._fast = fast
        self._state = {"tick": 64 * 90, "total_ticks": 64 * 600}
        self._state_lock = threading.Lock()
        self._op_lock = threading.RLock()
        self._demo = None
        self.messages, self.requests, self.seeks = [], [], []

    def _message(self, text, **_kw):
        self.messages.append(text)

    def _fast_active(self):
        return self._fast is not None and self._fast.attached

    def replay_tick_rate(self):
        return 64.0

    def fast_replay_status(self):
        return {}

    def seek_replay_tick(self, tick):
        self._drop_resume_offer()
        self.seeks.append(int(tick))
        return {"tick": int(tick)}

    def _request(self, command, **_kw):
        self.requests.append(command)


class Sandbox(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        root = Path(self._tmp.name)
        patcher = patch.object(dw, "workspace_dir", lambda: root / "workspaces")
        patcher.start()
        self.addCleanup(patcher.stop)
        dw._INDEX_CACHE.clear()
        self.demo = root / "match.dem"
        self.demo.write_bytes(b"PBDEMS2" * 100)

    def ctrl(self, fast=None):
        ctrl = Ctrl(fast)
        ctrl._demo = self.demo
        ctrl.open_demo_workspace(self.demo)
        return ctrl


class ClassicDecisionTests(unittest.TestCase):
    BASE = dict(in_tick=1000, out_tick=2000, enabled=True, armed=True, paused=False, busy=False,
                playing_shot=False, recording=False, attach_preview=False, now=10.0, last_jump=0.0)

    def decide(self, tick, prev_tick=None, **changes):
        return classic_loop_decision(tick=tick, prev_tick=prev_tick, **dict(self.BASE, **changes))

    def test_jumps_only_past_out_when_everything_allows_it(self):
        self.assertEqual(self.decide(2001, 1995), ("jump", True))
        self.assertEqual(self.decide(1999, 1995), ("idle", True))
        for flag in ("paused", "busy", "playing_shot", "recording", "attach_preview"):
            with self.subTest(flag=flag):
                self.assertEqual(self.decide(2001, 1995, **{flag: True})[0], "idle")
        self.assertEqual(self.decide(2001, 1995, enabled=False)[0], "idle")
        self.assertEqual(self.decide(2001, 1995, last_jump=9.5)[0], "idle")   # cooldown

    def test_truth_table_never_jumps_unless_all_conditions_hold(self):
        flags = ("paused", "busy", "playing_shot", "recording", "attach_preview")
        for values in itertools.product((False, True), repeat=len(flags)):
            action, _ = self.decide(2005, 2000, **dict(zip(flags, values)))
            self.assertEqual(action, "jump" if not any(values) else "idle")

    def test_a_seek_past_out_disarms_and_a_seek_before_it_rearms(self):
        action, armed = self.decide(5000, 1500)          # seek far past Out
        self.assertEqual((action, armed), ("idle", False))
        action, armed = self.decide(5010, 5000, armed=armed)   # plays on
        self.assertEqual((action, armed), ("idle", False))
        action, armed = self.decide(1200, 5010, armed=armed)   # seek back inside
        self.assertTrue(armed)
        self.assertEqual(self.decide(2003, 1990, armed=armed)[0], "jump")


class MixinTests(Sandbox):
    def test_mutations_send_the_effective_loop(self):
        fast = FakeFast()
        ctrl = self.ctrl(fast)
        ctrl.set_loop_in(1000)
        self.assertEqual(fast.calls, [])
        ctrl.set_loop_out(2000)
        self.assertEqual(fast.calls[-1], (True, 1000, 2000))
        ctrl.toggle_loop_region(False)
        self.assertEqual(fast.calls[-1], (False, 1000, 2000))
        ctrl.toggle_loop_region()
        self.assertEqual(fast.calls[-1], (True, 1000, 2000))
        count = len(fast.calls)
        ctrl._apply_loop()                       # idempotent
        self.assertEqual(len(fast.calls), count)
        ctrl.clear_loop_region()
        self.assertEqual(fast.loop[0], False)
        with self.assertRaisesRegex(ValueError, "Set In"):
            ctrl.toggle_loop_region(True)

    def test_suspension_nests_and_restores(self):
        fast = FakeFast()
        ctrl = self.ctrl(fast)
        ctrl.set_loop_range(1000, 2000)
        with ctrl._loop_suspended():
            self.assertEqual(fast.loop[0], False)
            with ctrl._loop_suspended():
                self.assertEqual(fast.loop[0], False)
            self.assertEqual(fast.loop[0], False)
            self.assertTrue(ctrl.demo_workspace_status()["loop_held"])
            self.assertTrue(ctrl._ws.loop_enabled)          # the user's toggle is untouched
        self.assertEqual(fast.loop, (True, 1000, 2000))
        with self.assertRaises(RuntimeError):
            with ctrl._loop_suspended():
                raise RuntimeError("take failed")
        self.assertEqual(fast.loop, (True, 1000, 2000))

    def test_classic_sessions_keep_loop_and_markers(self):
        ctrl = self.ctrl()
        ctrl.set_loop_range(1000, 2000)
        ctrl.set_demo_marker(1500, "Fight", 4)
        ctrl.set_demo_marker(1600)
        status = ctrl.demo_workspace_status()
        self.assertFalse(status["seamless"])
        self.assertEqual([m["label"] for m in status["markers"]], ["Fight", "Mark 1"])
        self.assertEqual(dw.load(self.demo).workspace.markers[0].color, 4)

    def test_classic_step_jumps_and_resumes(self):
        ctrl = self.ctrl()
        ctrl.set_loop_range(1000, 2000)
        self.assertFalse(ctrl.classic_loop_step(10.0, {"tick": 1990, "paused": False}))
        self.assertTrue(ctrl.classic_loop_step(10.1, {"tick": 2004, "paused": False}))
        ctrl.classic_loop_jump()
        self.assertEqual((ctrl.seeks, ctrl.requests), ([1000], ["demo_resume"]))
        self.assertFalse(ctrl.classic_loop_step(10.2, {"tick": 2008, "paused": False}))  # cooldown
        ctrl._stage_map = "street_test"
        self.assertFalse(ctrl.classic_loop_step(20.0, {"tick": 2008, "paused": False}))

    def test_stage_refuses(self):
        ctrl = self.ctrl()
        ctrl._stage_map = "street_test"
        with self.assertRaisesRegex(RuntimeError, "live stage has no replay to loop"):
            ctrl.set_loop_in(10)
        self.assertEqual(ctrl.demo_workspace_status(), {"available": False, "stage": True})

    def test_handoff_keeps_the_workspace(self):
        fast = FakeFast()
        ctrl = self.ctrl(fast)
        ctrl.set_loop_range(1000, 2000)
        ws = ctrl._ws
        ctrl._fast = None                         # the stream closes (Native F9)
        ctrl.open_demo_workspace(self.demo)       # load_replay re-opens the same replay
        self.assertIs(ctrl._ws, ws)
        ctrl._fast = FakeFast()                    # return_to_fast_stream re-attaches
        ctrl._load_demo_workspace(ctrl._fast)
        self.assertEqual(ctrl._fast.loop, (True, 1000, 2000))

    def test_read_only_newer_workspace(self):
        ctrl = self.ctrl()
        ctrl.close_demo_workspace()
        key = dw.demo_key(self.demo)
        dw.workspace_path(key).parent.mkdir(parents=True, exist_ok=True)
        dw.workspace_path(key).write_text('{"format": "dolly-demo-workspace", "version": 9}', encoding="utf-8")
        ctrl.open_demo_workspace(self.demo)
        self.assertTrue(ctrl.demo_workspace_status()["read_only"])
        with self.assertRaisesRegex(RuntimeError, "newer Dolly"):
            ctrl.set_loop_in(10)


class PlayHoldTests(Sandbox):
    def make(self):
        fast = FakeFast()
        ctrl = Controller.__new__(Controller)
        ctrl._stage_map = None
        ctrl._fast = fast
        ctrl._state = {"tick": 0, "total_ticks": 64 * 600}
        ctrl._state_lock = threading.Lock()
        ctrl._op_lock = threading.RLock()
        ctrl._native_manual = False
        ctrl._thread = None
        ctrl._demo = self.demo
        ctrl._ws = None
        ctrl.open_demo_workspace(self.demo)
        ctrl._message = lambda *_a, **_k: None
        ctrl.set_loop_range(1000, 2000)
        return ctrl, fast

    def test_play_holds_the_loop_and_releases_on_failure(self):
        ctrl, fast = self.make()
        seen = []

        def failing(self, *args):
            seen.append((self._loop_hold, self._fast.loop[0]))
            raise RuntimeError("no camera")

        with patch.multiple(Controller, _native_bridge=lambda self: None,
                            _fast_keeps_game_view=lambda self: False, _recorder_active=lambda self: False,
                            _stop_before_new_shot=lambda self, **_k: None, _play_held=failing):
            with self.assertRaises(RuntimeError):
                ctrl.play(SimpleNamespace(duration=5.0))
        self.assertEqual(seen, [(1, False)])
        self.assertEqual(ctrl._loop_hold, 0)
        self.assertEqual(fast.loop, (True, 1000, 2000))

    def test_a_running_take_keeps_the_hold_until_it_ends(self):
        ctrl, fast = self.make()
        with patch.multiple(Controller, _native_bridge=lambda self: None,
                            _fast_keeps_game_view=lambda self: False, _recorder_active=lambda self: False,
                            _stop_before_new_shot=lambda self, **_k: None,
                            _play_held=lambda self, *a: None):
            ctrl.play(SimpleNamespace(duration=5.0))
        self.assertEqual(fast.loop[0], False)
        ctrl._end_fast_export()                     # the take ends
        self.assertEqual(fast.loop, (True, 1000, 2000))

    def test_play_rejects_a_bad_end(self):
        ctrl, _fast = self.make()
        with self.assertRaises(ValueError):
            ctrl.play(SimpleNamespace(duration=5.0), end=float("nan"))


class ExportSuspendTests(unittest.TestCase):
    def test_begin_and_end_export_suspend_and_resume(self):
        fast = fr.FastReplay.__new__(fr.FastReplay)
        calls = []
        fast._call = lambda *args: calls.append(args) or {}
        fast.loop = (False, 0, 0)
        fast._loop_sent = (False, 0, 0)
        fast.exporting = False
        fast._known_total = 10000
        fast.set_loop(True, 100, 200)
        fast.begin_export(50)
        self.assertEqual(calls[-2:], [("set_loop", 100, 200, False), ("set_export", True)])
        self.assertEqual(fast.loop, (True, 100, 200))
        fast.end_export()
        self.assertEqual(calls[-2:], [("set_export", False), ("set_loop", 100, 200, True)])
        calls.clear()
        fast.set_loop(False, 100, 200)
        fast.begin_export(50)
        fast.end_export()
        self.assertEqual(calls, [("set_loop", 100, 200, False), ("set_export", True), ("set_export", False)])


class RangeExportTests(Sandbox):
    def test_pov_window_and_bound(self):
        plan = range_export_window("pov", in_tick=6400, out_tick=8320, tick_rate=64.0)
        self.assertEqual((plan["ok"], plan["start_tick"], plan["seconds"]), (True, 6400, 30.0))
        long = range_export_window("pov", in_tick=0, out_tick=64 * 190, tick_rate=64.0)
        self.assertFalse(long["ok"])
        self.assertEqual(long["reason"], "In/Out is 3:10. Player POV exports 0.1 to 120 s.")

    def test_camera_path_window_clamps_and_reports_no_overlap(self):
        plan = range_export_window("path", in_tick=1000, out_tick=2000, tick_rate=64.0,
                                   start_tick=1640, duration=20.0)
        self.assertEqual((plan["t0"], plan["t1"]), (0.0, (2000 - 1640) / 64.0))
        clamped = range_export_window("path", in_tick=1000, out_tick=9000, tick_rate=64.0,
                                      start_tick=1640, duration=20.0)
        self.assertEqual(clamped["t1"], 20.0)
        none = range_export_window("path", in_tick=100, out_tick=500, tick_rate=64.0,
                                   start_tick=1640, duration=20.0)
        self.assertEqual(none["reason"], "The In/Out range does not overlap this shot.")

    def test_toggle_resets_when_the_region_becomes_incomplete(self):
        ctrl = self.ctrl()
        with self.assertRaises(ValueError):
            ctrl.set_export_loop_range(True)
        ctrl.set_loop_range(1000, 2000)
        ctrl.set_export_loop_range(True)
        self.assertEqual(ctrl.loop_export_window(), (1000, 2000))
        ctrl.set_loop_out(None)
        self.assertIsNone(ctrl.loop_export_window())
        self.assertFalse(ctrl.demo_workspace_status()["export_range"])


class ResumeTests(Sandbox):
    def test_last_tick_only_at_close_inside_the_guards(self):
        ctrl = self.ctrl()
        ctrl.set_loop_in(500)
        self.assertIsNone(dw.load(self.demo).workspace.last_tick)
        ctrl.close_demo_workspace()
        self.assertEqual(dw.load(self.demo).workspace.last_tick, 64 * 90)
        ctrl = self.ctrl()
        ctrl._state["tick"] = 64 * 2                      # inside the first 5 s
        ctrl.close_demo_workspace()
        self.assertIsNone(dw.load(self.demo).workspace.last_tick)

    def test_offer_never_seeks_and_drops_on_an_explicit_seek(self):
        ctrl = self.ctrl()
        ctrl.close_demo_workspace()
        ctrl = self.ctrl()
        self.assertEqual(ctrl.demo_workspace_status()["resume_tick"], 64 * 90)
        self.assertEqual(ctrl.seeks, [])
        ctrl.seek_replay_tick(10)
        self.assertIsNone(ctrl.demo_workspace_status()["resume_tick"])

    def test_offer_expires_and_is_dismissed(self):
        ctrl = self.ctrl()
        ctrl.close_demo_workspace()
        ctrl = self.ctrl()
        ctrl.dismiss_demo_resume()
        self.assertIsNone(ctrl.demo_workspace_status()["resume_tick"])
        ctrl = self.ctrl()
        ctrl._resume_offer = 64 * 90
        ctrl._resume_offer_at -= demo_loop.RESUME_OFFER_SECONDS + 1
        self.assertIsNone(ctrl.demo_workspace_status()["resume_tick"])


class DispatchTests(Sandbox):
    def app(self, ctrl):
        ctrl.status = lambda: {"game_running": False}
        texts = []
        app = SimpleNamespace(controller=ctrl, playing=False, video_export=None, _layer_queue=None,
                              _active_layer_take=None, _still_run=None,
                              status_text=SimpleNamespace(set=texts.append))
        return app, texts

    def send(self, app, action, value, pose=None):
        from dolly import editor_dispatch
        published = []
        editor_dispatch._demo_workspace_action(app, {"action": action, "value": value, "pose": pose or []},
                                               None, lambda: published.append(True))
        return published

    def test_marker_label_travels_in_the_pose(self):
        from dolly.demo_workspace_wire import pack_label_pose
        ctrl = self.ctrl()
        app, _texts = self.app(ctrl)
        self.assertTrue(self.send(app, "set_demo_marker", 4000, [3.0] + pack_label_pose("Teamfight ult")))
        self.send(app, "set_demo_marker", 4100, [0.0] * 7)
        self.assertEqual([(m.tick, m.label, m.color) for m in ctrl._ws.markers],
                         [(4000, "Teamfight ult", 3), (4100, "Mark 1", 0)])
        self.send(app, "set_loop_range", 0, [1000.0, 2000.0])
        self.assertTrue(ctrl._ws.loop_enabled)
        self.send(app, "toggle_loop_region", 2)
        self.assertFalse(ctrl._ws.loop_enabled)
        self.send(app, "set_loop_in", -1)
        self.assertIsNone(ctrl._ws.loop_in)

    def test_refusals_are_status_lines(self):
        ctrl = self.ctrl()
        app, texts = self.app(ctrl)
        self.send(app, "set_loop_range", 0, [1000.0, 1005.0])
        self.assertEqual(texts[-1], "Loop region must be at least 16 ticks.")
        app.playing = True
        self.send(app, "set_loop_in", 10)
        self.assertIn("Stop playback", texts[-1])
        app.playing = False
        ctrl._stage_map = "street_test"
        self.send(app, "set_demo_marker", 10)
        self.assertEqual(texts[-1], "A live stage has no replay to loop.")
        with self.assertRaises(ValueError):
            ctrl._stage_map = None
            self.send(app, "set_loop_in", 1.5)


class FxHookTests(Sandbox):
    FX = FX_FILTER_DEFAULT.with_hidden("particles/abilities/x.vpcf", True)

    def app(self, ctrl, **changes):
        from dolly.path import Project
        values = dict(controller=ctrl, project=Project(name="Untitled shot", keyframes=[], tracks=[]),
                      file_path=None, dirty=False, _fx_adopted_key=None, shot_history=None)
        values.update(changes)
        return SimpleNamespace(**values)

    def test_remember_never_stores_a_solo(self):
        ctrl = self.ctrl()
        ctrl.remember_demo_fx_filter(self.FX.with_solo("particles/abilities/y.vpcf"))
        stored = dw.load(self.demo).workspace.fx_filter
        self.assertEqual((stored.hidden, stored.solo), (self.FX.hidden, ""))

    def test_adopt_only_into_an_untitled_clean_default_shot(self):
        from dolly.gui import DollyApp
        ctrl = self.ctrl()
        ctrl.remember_demo_fx_filter(self.FX)
        app = self.app(ctrl)
        self.assertTrue(DollyApp._adopt_demo_fx_filter(app))
        self.assertEqual(app.project.fx_filter, self.FX)
        self.assertFalse(app.dirty)
        for changes in ({"file_path": Path("C:/shots/a.json")}, {"dirty": True}):
            with self.subTest(changes=changes):
                other = self.app(ctrl, **changes)
                self.assertFalse(DollyApp._adopt_demo_fx_filter(other))
                self.assertEqual(other.project.fx_filter, FX_FILTER_DEFAULT)
        # Disconnecting/closing the replay clears _fx_adopted_key so reopening re-adopts.
        ctrl.close_demo_workspace()
        self.assertFalse(DollyApp._adopt_demo_fx_filter(app))
        self.assertIsNone(app._fx_adopted_key)


class ReviewRegressionTests(Sandbox):
    def test_checkpoint_prefers_live_fast_or_bridge_tick(self):
        ctrl = self.ctrl()
        ctrl._state["tick"] = 10  # stale initial probe (< 5 s guard)
        ctrl._fast = SimpleNamespace(
            attached=True, total_ticks=64 * 600, loop=(False, 0, 0),
            current=lambda: {"tick": 64 * 90, "total_ticks": 64 * 600},
        )
        ctrl.checkpoint_demo_workspace()
        self.assertEqual(dw.load(self.demo).workspace.last_tick, 64 * 90)

        ctrl._fast = None
        ctrl._native_bridge = lambda: SimpleNamespace(status=lambda: {"tick": 64 * 120})
        ctrl.checkpoint_demo_workspace()
        self.assertEqual(dw.load(self.demo).workspace.last_tick, 64 * 120)

    def test_collision_does_not_overwrite_original_workspace(self):
        sha_a, sha_b = "a" * 64, "b" * 64
        ctrl = self.ctrl()
        ctrl.open_demo_workspace(self.demo, sha256=sha_a)
        ctrl.set_demo_notes("demo A note")
        ctrl.close_demo_workspace()
        # Re-open without sha256 (loads Demo A's <key>.json), then attach with sha_b.
        ctrl.open_demo_workspace(self.demo)
        ctrl._state["tick"] = 64 * 150
        ctrl.open_demo_workspace(self.demo, sha256=sha_b)
        reloaded_a = dw.load(self.demo, sha256=sha_a).workspace
        self.assertEqual(reloaded_a.notes, "demo A note")
        self.assertEqual(reloaded_a.last_tick, 5760)

    def test_out_of_range_loop_clamped_in_memory_only(self):
        ctrl = self.ctrl()
        ctrl.set_loop_range(100, 9000)
        ctrl._state["total_ticks"] = 5000
        status = ctrl.demo_workspace_status()
        self.assertEqual((status["in_tick"], status["out_tick"]), (100, 4999))
        # Saved file keeps the original out_tick untouched.
        self.assertEqual(dw.load(self.demo).workspace.loop_out, 9000)

    def test_reshade_binding_collision_migrates_b12_shortcut_unbound(self):
        import json
        from dolly import settings as mod
        p = self.demo.parent / "settings.json"
        mod.save_settings(mod.AppSettings(), p)
        raw = json.loads(p.read_text(encoding="utf-8"))
        for name in mod.REPLAY_LOOP_ACTIONS:
            raw["action_bindings"].pop(name, None)
        raw["reshade_binding"] = {"key": "LeftBracket", "ctrl": False, "alt": False, "shift": False}
        loaded = mod._decode_settings(json.dumps(raw).encode("utf-8"))
        self.assertIsNone(loaded.action_bindings["set_loop_in"])
        self.assertEqual(loaded.reshade_binding.key, "LeftBracket")
        self.assertTrue(any("ReShade overlay" in w for w in loaded.migration_warnings))

    def test_fast_replay_begin_export_resumes_loop_on_rpc_failure(self):
        from dolly.fast_replay import FastReplay, FastReplayError
        fr = FastReplay.__new__(FastReplay)
        fr.exporting = False
        fr._export_ticks = 0
        calls = []
        fr.suspend_loop = lambda: calls.append("suspend")
        fr.resume_loop = lambda: calls.append("resume")
        def boom(op, *args):
            raise FastReplayError("rpc down")
        fr._call = boom
        with self.assertRaises(FastReplayError):
            fr.begin_export(100)
        self.assertEqual(calls, ["suspend", "resume"])
        self.assertFalse(fr.exporting)

    def test_prepare_native_recording_and_replay_accept_nonzero_start(self):
        from dolly.controller import Controller
        from dolly.path import Keyframe, Project
        proj = Project(
            name="Range",
            start_tick=1000,
            tick_rate=64.0,
            keyframes=[
                Keyframe(time=0.0, x=0, y=0, z=0, pitch=0, yaw=0, roll=0, fov=90),
                Keyframe(time=10.0, x=100, y=0, z=0, pitch=0, yaw=0, roll=0, fov=90),
            ],
        )
        ctrl = Controller.__new__(Controller)
        ctrl._op_lock = threading.RLock()
        ctrl._stage_map = None
        ctrl._recording_replay = None
        ctrl._recording_warmup = None
        ctrl._session = object()
        ctrl._demo = Path("demo.dem")
        ctrl._native_active = True
        ctrl._stop_event = threading.Event()
        ctrl._debug_view = SimpleNamespace(suspended=False)
        ctrl._recorder_active = lambda: False
        ctrl._require_probe = lambda: None
        ctrl._require_demo = lambda: {"tick": 1320}
        ctrl._native_bridge = lambda: SimpleNamespace(
            status=lambda: {"paused": True, "tick": 1320, "applied_pose": (0, 0, 0, 0, 0, 0, 90)},
            video_status=lambda: {"state": "recording"},
        )
        ctrl._native_pose = lambda status, key: status[key]
        ctrl.stop = lambda: None
        ctrl._recover_replay_for_shot = lambda: None
        seeks = []
        ctrl._seek = lambda p, t: (seeks.append(t) or {"tick": 1320})
        ctrl._seek_shot_time = lambda p, t, pos: t
        ctrl._warm_replay_for_shot = lambda p, t, pos, calibrate=True: {
            **pos, "replay_warmup": {"performed": True},
        }
        ctrl.enter_native_flight = lambda pose=None: None
        ctrl._message = lambda *a, **kw: None
        ctrl.prepare_native_recording(proj, start_time=5.0)
        self.assertEqual(seeks, [5.0])
        ctrl._recorder_active = lambda: True
        warmed = ctrl._prepare_native_shot_replay(proj, start=5.0)
        self.assertIsNotNone(warmed)
        self.assertEqual(warmed["start"], 5.0)


if __name__ == "__main__":
    unittest.main()
