"""Effect-settling cleanup must not replace the error that stopped it."""
from types import SimpleNamespace as NS
import unittest
from unittest.mock import patch

from dolly import replay_warmup
from dolly.path import Keyframe, Project


class Cancelled(Exception):
    pass


class _Controller(replay_warmup.ReplayWarmupMixin):
    def __init__(self, cleanup_error):
        self.cleanup_error = cleanup_error
        self.requests = []
        self.armed = False
        self._session = object()
        self._demo = NS(name="replay.dem")
        self._camera_calibration = {}
        self._last_seek_details = {"game_tick_offset": 5, "verified": True, "actual_tick": 1000}
        self._bridge = NS(prepare=lambda *args: None,
                          status=lambda: {"tick": 900, "paused": False, "frame_count": 1})

    def _supports_native_flight(self):
        return True

    def _console_command_available(self, name):
        return True

    def _recorder_active(self):
        return False

    def _native_bridge(self):
        return self._bridge

    def _check_position_cancelled(self):
        if self.armed:
            raise Cancelled("cancelled")

    def _release_native_camera(self):
        pass

    def _seek_tick(self, tick):
        return {"tick": tick}

    def _detach_spectator_view(self):
        pass

    def _require_native_demo(self, status):
        pass

    def _message(self, *args, **kwargs):
        pass

    def _require_connection(self):
        pass

    def _alive(self):
        return True

    def _require_demo(self, **kwargs):
        if self.cleanup_error:
            raise RuntimeError("The console did not answer.")
        return {"tick": 900}

    def _request(self, command, **kwargs):
        self.requests.append(command)
        if "demo_pauseatservertick" in command:
            self.armed = True
        return ""


class WarmupCleanupTests(unittest.TestCase):
    def _run(self, cleanup_error):
        controller = _Controller(cleanup_error)
        project = Project(keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0), Keyframe(1, 1, 0, 0, 0, 0, 0)])
        project.tick_rate = 64
        with patch.object(replay_warmup, "packet_index", return_value=None):
            with self.assertRaises(Cancelled):
                controller._warm_replay_for_shot(project, 0, {"tick": 1000})
        self.assertFalse(controller._replay_warmup_active)
        return controller.requests

    def test_cancellation_disarms_the_pause_goal(self):
        self.assertEqual(self._run(False)[-1], "demo_resume; demo_pause")

    def test_failed_cleanup_keeps_the_cancellation(self):
        with self.assertLogs("dolly", "WARNING"):
            requests = self._run(True)
        self.assertNotIn("demo_resume; demo_pause", requests)

    def test_settled_start_check_accounts_for_cinema_shake(self):
        from dolly.cinema import CinemaSettings
        project = Project(
            keyframes=[
                Keyframe(0.0, 7491.373010535055, -611.610046128654, 150.11120559807216,
                         2.5294810304655586, 1.8759625579705248, 1.3469536883530682,
                         fov=90.0, aspect_ratio=1.77777778),
                Keyframe(1.1875, 7480.66177778585, -284.58373690430756, 150.11120559807216,
                         2.5294810304655586, 1.8759625579705248, 1.3469536883530682,
                         fov=90.0, aspect_ratio=1.77777778),
            ],
            cinema=CinemaSettings(shake_preset="walk", shake_intensity=1.46,
                                  shake_speed=0.76, shake_seed=1),
        )
        frame = project.evaluate(0.0)
        # Native Mode::Hold pose with Walk shake at t = 0.0 (shifted +1.123 u in X).
        native = {
            "paused": True,
            "tick": 5161,
            "applied_pose": [
                7492.496267034988, -611.7491629155546, 150.04457056691228,
                2.499976280620744, 1.8887023996273755, 1.6836921104707587,
                1.77777778,
            ],
        }
        # Without the project's cinema settings the raw pose delta (> 1 u) fails.
        with self.assertRaisesRegex(RuntimeError, "settled shot start"):
            replay_warmup.ReplayWarmupMixin._check_warmed_native_view(native, frame, 5161)
        # With cinema settings the shaken pose matches to < 1e-6 and passes.
        replay_warmup.ReplayWarmupMixin._check_warmed_native_view(
            native, frame, 5161, project=project, start=0.0)
        # An actual camera mismatch away from the expected shaken pose still fails closed.
        drifted = dict(native, applied_pose=[native["applied_pose"][0] + 2.5, *native["applied_pose"][1:]])
        with self.assertRaisesRegex(RuntimeError, "settled shot start"):
            replay_warmup.ReplayWarmupMixin._check_warmed_native_view(
                drifted, frame, 5161, project=project, start=0.0)

    def test_settled_start_check_accounts_for_cinema_look_at(self):
        from dolly.cinema import CinemaSettings
        project = Project(
            keyframes=[
                Keyframe(0.0, 100.0, 200.0, 50.0, 0.0, 0.0, 2.0, fov=90.0, aspect_ratio=1.77777778),
                Keyframe(1.0, 110.0, 200.0, 50.0, 0.0, 0.0, 2.0, fov=90.0, aspect_ratio=1.77777778),
            ],
            cinema=CinemaSettings(look_at_uid=42, look_at_weight=1.0,
                                  shake_preset="handheld", shake_intensity=1.0,
                                  shake_speed=1.0, shake_seed=1),
        )
        frame = project.evaluate(0.0)
        from dolly import cinema
        offsets = cinema.evaluate_shake("handheld", 1.0, 1.0, 1, 0.0)
        aimed = {
            "paused": True,
            "tick": 100,
            "applied_pose": [100.2, 199.8, 50.1, -18.5, 132.0, 2.0 + offsets[5], 1.77777778],
        }
        replay_warmup.ReplayWarmupMixin._check_warmed_native_view(
            aimed, frame, 100, project=project, start=0.0)
        # Origin drift beyond shake radius + 1.0 still fails closed.
        far = dict(aimed, applied_pose=[120.0, 200.0, 50.0, -18.5, 132.0, 2.0 + offsets[5], 1.77777778])
        with self.assertRaisesRegex(RuntimeError, "settled shot start"):
            replay_warmup.ReplayWarmupMixin._check_warmed_native_view(
                far, frame, 100, project=project, start=0.0)


class ReplayTickRateFallbackTests(unittest.TestCase):
    def test_probe_falls_back_to_demo_info_tick_rate_when_packet_index_unavailable(self):
        from pathlib import Path
        from dolly import controller as ctrl
        from tests.core_helpers import FakeConsole

        class DemoInfoConsole(FakeConsole):
            def request(self, command, timeout=2.5, *, completion_patterns=(), allow_truncated=False):
                if command == "demo_goto":
                    return "Currently playing 100 of 3200 ticks. Minutes:1.67 File:match32.dem\n"
                if command == "demo_info":
                    return (
                        "Demo contents for match32.dem:\n"
                        "DemoFileHeader:\n"
                        "  demo_file_stamp: PBDEMS2\n"
                        "DemoFileInfo:\n"
                        "  playback_time: 100.0\n"
                        "  playback_ticks: 3200\n"
                    )
                return super().request(command, timeout=timeout,
                                       completion_patterns=completion_patterns,
                                       allow_truncated=allow_truncated)

        console = DemoInfoConsole()
        controller = ctrl.Controller()
        controller._session = NS(pid=4242, running=True, native=None,
                                 process=NS(poll=lambda: None), log=lambda *a: None)
        controller._console = console
        controller._demo = Path("match32.dem")
        controller._unlocker_pid = 4242
        with patch.object(ctrl, "packet_index", return_value=None):
            result = controller._probe()
            self.assertAlmostEqual(result["replay_tick_rate"], 32.0)
            self.assertAlmostEqual(result["demo"]["tick_rate"], 32.0)
            self.assertAlmostEqual(controller.replay_tick_rate(), 32.0)
            # Survives replay recovery replacing probe["demo"] with a demo_goto dict.
            controller._probe_result = dict(controller._probe_result,
                                            demo={"playing": True, "tick": 200, "name": "match32.dem"})
            self.assertAlmostEqual(controller.replay_tick_rate(), 32.0)


class WarmupAndSeekB06Tests(unittest.TestCase):
    def test_project_warmup_seconds_roundtrip_and_bounds(self):
        from dolly.path import Project, Keyframe, WARMUP_FORMAT_VERSION, WARMUP_SECONDS_DEFAULT
        base = Project(name="default", keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0, 90)])
        self.assertEqual(base.warmup_seconds, WARMUP_SECONDS_DEFAULT)
        self.assertNotIn("warmup_seconds", base.to_dict())
        custom = Project(name="long", warmup_seconds=12.5, keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0, 90)])
        raw = custom.to_dict()
        self.assertEqual(raw["version"], WARMUP_FORMAT_VERSION)
        self.assertEqual(raw["warmup_seconds"], 12.5)
        loaded = Project.from_dict(raw)
        self.assertAlmostEqual(loaded.warmup_seconds, 12.5)
        with self.assertRaises(ValueError):
            Project(warmup_seconds=-1.0).validate()
        with self.assertRaises(ValueError):
            Project(warmup_seconds=601.0).validate()

    def test_zero_warmup_seconds_skips_warmup_immediately(self):
        from dolly.path import Project
        class Host(replay_warmup.ReplayWarmupMixin):
            _last_seek_details = {"verified": True, "actual_tick": 500, "game_tick_offset": 10}
            def _supports_native_flight(self):
                return True
        host = Host()
        project = Project(start_tick=500, warmup_seconds=0.0)
        res = host._warm_replay_for_shot(project, 0.0, {"tick": 500})
        self.assertFalse(res["replay_warmup"]["performed"])
        self.assertEqual(res["replay_warmup"]["reason"], "disabled")
        self.assertEqual(res["replay_warmup"]["seconds"], 0.0)

    def test_retry_last_seek_uses_last_target_tick(self):
        from dolly import controller as ctrl
        from dolly.path import Project
        c = ctrl.Controller()
        with self.assertRaisesRegex(RuntimeError, "No previous replay seek"):
            c.retry_last_seek(Project(start_tick=100, tick_rate=64.0))
        c._last_seek_details = {"target_tick": 228, "actual_tick": 228, "verified": True, "elapsed_ms": 42.5}
        self.assertEqual(c.status()["last_seek"]["elapsed_ms"], 42.5)
        called = []
        c.seek = lambda project, shot_time: called.append(shot_time) or {"tick": 228}
        c.retry_last_seek(Project(start_tick=100, tick_rate=64.0))
        self.assertEqual(len(called), 1)
        self.assertAlmostEqual(called[0], 2.0)

    def test_seek_and_warm_forward_eliminates_backward_seek(self):
        import threading
        from dolly.path import Keyframe, Project

        class _ForwardHost(replay_warmup.ReplayWarmupMixin):
            def __init__(self):
                self._session = object()
                self._demo = NS(name="replay.dem")
                self._camera_calibration = {}
                self._last_seek_details = {}
                self._stop_event = threading.Event()
                self.seeks = []
                self.requests = []
                self.live_tick = 0
                self.frame = 10
                self._armed = False

            def _supports_native_flight(self):
                return True

            def _console_command_available(self, name):
                return True

            def _recorder_active(self):
                return False

            def _native_bridge(self):
                host = self

                class _B:
                    def prepare(self, *args):
                        pass

                    def status(self):
                        host.frame += 1
                        if host._armed:
                            host.live_tick = 1000
                            return {"tick": 1000, "paused": True, "frame_count": host.frame}
                        return {"tick": host.live_tick, "paused": True, "frame_count": host.frame}

                return _B()

            def _check_position_cancelled(self):
                pass

            def _release_native_camera(self):
                pass

            def _detach_spectator_view(self):
                pass

            def _require_native_demo(self, status):
                pass

            def _message(self, *args, **kwargs):
                pass

            def _require_connection(self):
                pass

            def _alive(self):
                return True

            def _seek_shot_time(self, project, start, positioned):
                return start

            def _require_demo(self, **kwargs):
                return {"tick": self.live_tick}

            def _seek_tick(self, tick):
                self.seeks.append(tick)
                self.live_tick = tick
                self._last_seek_details = {
                    "target_tick": tick,
                    "actual_tick": tick,
                    "verified": True,
                    "game_tick_offset": 500,
                }
                return {"tick": tick}

            def _request(self, command, **kwargs):
                self.requests.append(command)
                if "demo_pauseatservertick 1500" in command:
                    self._armed = True
                return ""

        host = _ForwardHost()
        project = Project(
            start_tick=1000,
            tick_rate=64.0,
            warmup_seconds=2.0,
            keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0), Keyframe(1, 1, 0, 0, 0, 0, 0)],
        )
        with patch.object(replay_warmup, "packet_index", return_value=None):
            res = host._seek_and_warm_forward(project, 0.0)
        self.assertIsNotNone(res)
        self.assertEqual(host.seeks, [872])  # Single forward seek directly to lead; zero backward seek.
        self.assertTrue(res["replay_warmup"]["performed"])
        self.assertEqual(res["tick"], 1000)
        self.assertEqual(host._last_seek_details["actual_tick"], 1000)

    def test_oom_crash_hint_detects_engine_console_oom_and_access_kind(self):
        import tempfile
        from pathlib import Path
        from dolly import controller as ctrl
        from dolly import crash_dumps

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            eng = root / "engine_console.log"
            eng.write_text(
                "12/14 18:37:13 [RenderSystem] ERROR! D3D call failed! hr = E_OUTOFMEMORY\n"
                "12/14 18:37:14 *** VB \"<unknown>\": Failed to allocate!\n",
                encoding="utf-8",
            )
            self.assertEqual(crash_dumps.engine_console_oom_hint(eng), crash_dumps.KNOWN_OOM_CRASH_HINT)
            game = root / "game"
            dump_dir = game / "bin" / "win64"
            dump_dir.mkdir(parents=True)
            dump = dump_dir / "deadlock_test.mdmp"
            dump.write_bytes(b"MDMP")
            sdir = root / "20261214_215307_afe3e2f16d"
            sdir.mkdir()
            (sdir / "engine_console.log").write_text(eng.read_text(encoding="utf-8"), encoding="utf-8")
            c = ctrl.Controller()
            c._session = NS(session_dir=sdir, command=[str(dump_dir / "deadlock.exe")])
            fake_report = {
                "faulting_module": "client.dll",
                "module_offset": "0x2609EF7",
                "access": "write",
                "access_address": "0x0",
                "exception_code": "0xC0000005",
            }
            with patch.object(crash_dumps, "analyse", return_value=fake_report):
                suffix = c._crash_suffix()
            self.assertIn("write at 0x0", suffix)
            self.assertNotIn("read at 0x0", suffix)
            self.assertIn("E_OUTOFMEMORY", suffix)


if __name__ == "__main__":
    unittest.main()
