"""Console replies that are late, flooded or unreadable, and the paths that recover from them."""
import json
from pathlib import Path
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch
import zipfile

from dolly import controller as C
from dolly.console import ConsoleError, ConsoleTimeout

FLOOD = ("Console response exceeds the configured size limit (1048576 bytes) for 'demo_goto'; "
         "the game console is flooding.")


class Process:
    def __init__(self):
        self.code = None

    def poll(self):
        return self.code


def make_controller(console, native=None):
    process = Process()
    c = C.Controller(lambda *a, **k: None)
    c._session = SimpleNamespace(pid=42, process=process, native=native, session_dir=Path("x"), command=[])
    c._console = console
    c._crash_suffix = lambda: ""
    return c, process


class HideoutConsole:
    is_connected = True

    def __init__(self, status_error):
        self.status_error = status_error
        self.on_status = None
        self.calls = []

    def request(self, command, timeout=2.0, **kw):
        self.calls.append(command)
        if command == "demo_info":
            return "Error - Not currently playing back a demo.\n"
        if command == "status":
            if self.on_status:
                self.on_status()
            raise self.status_error
        return ""

    def supports(self, name, timeout=2.0):
        return True

    def recent_output(self, **kw):
        return ""


class HideoutStatusTests(unittest.TestCase):
    def test_late_status_reply_polls_again(self):
        for error in (ConsoleTimeout("No complete response to 'status'."), ConsoleError(FLOOD)):
            with self.subTest(error=type(error).__name__):
                c, _ = make_controller(HideoutConsole(error))
                c._capture_game_build = lambda: None
                self.assertIsNone(c._automatic_hideout_check(0))

    def test_dead_game_during_status_still_surfaces(self):
        console = HideoutConsole(ConsoleError("socket closed"))
        c, process = make_controller(console)
        c._capture_game_build = lambda: None
        console.on_status = lambda: setattr(process, "code", 3)
        with self.assertRaises(RuntimeError) as caught:
            c._automatic_hideout_check(0)
        self.assertNotIsInstance(caught.exception, ConsoleError)
        self.assertIn("Deadlock crashed", str(caught.exception))


class RecoveryConsole:
    is_connected = True

    def __init__(self, demo_info=(), demo_goto=()):
        self.demo_info = list(demo_info)
        self.demo_goto = list(demo_goto)
        self.sent = []
        self.calls = []
        self.truncated = []

    def send(self, command):
        self.sent.append(command)

    def request(self, command, timeout=2.0, **kw):
        self.calls.append(command)
        if kw.get("allow_truncated"):
            self.truncated.append(command)
        queue = {"demo_info": self.demo_info, "demo_goto": self.demo_goto}.get(command)
        if queue is None:
            return ""
        item = queue.pop(0) if len(queue) > 1 else queue[0]
        if callable(item):
            item = item()
        if isinstance(item, BaseException):
            raise item
        return item


NOT_PLAYING = "Error - Not currently playing back a demo.\n"


def playing(tick=5):
    return f"Currently playing {tick} of 1000 ticks. Minutes:1.00 File:match.dem\n"


class ShotReplayReloadTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.demo = Path(folder.name) / "match.dem"
        self.demo.write_bytes(b"x")

    def make(self, console):
        native = SimpleNamespace(status=lambda: {"frame_count": 1, "tick": 5, "paused": True})
        c, process = make_controller(console, native)
        c._demo = self.demo
        for name in ("_require_unlocker", "_require_probe", "_remember_spectator_hero",
                     "_require_native_demo", "_wait_replay_camera"):
            setattr(c, name, lambda *a, **k: None)
        c._remember_replay_header = lambda p: {}
        c._recorder_active = lambda: False
        c._console_command_available = lambda n, t=2.0: True
        c._wait_paused_native_view = lambda *a, **k: {"tick": 5}
        c._probe_result = {"capabilities": {}}
        real_require_demo = c._require_demo
        self.require_demo_calls = 0

        def require_demo(*a, **k):
            # The first call is recovery's own entry check; later ones read the console.
            self.require_demo_calls += 1
            if self.require_demo_calls == 1:
                return {"playing": True, "tick": 100, "name": self.demo.name}
            return real_require_demo(*a, **k)
        c._require_demo = require_demo
        return c, process

    def test_flooded_or_partial_replies_poll_again(self):
        console = RecoveryConsole(
            demo_info=[ConsoleError(FLOOD), "Demo contents for match.dem:\n", NOT_PLAYING],
            demo_goto=[ConsoleError(FLOOD), ConsoleTimeout("late"), playing()])
        c, _ = self.make(console)
        checked = c._recover_replay_for_shot()
        self.assertEqual(checked["tick"], 5)
        self.assertEqual(sum(1 for call in console.sent if call.startswith("playdemo ")), 1)
        self.assertGreaterEqual(console.calls.count("demo_goto"), 3)
        self.assertIn("demo_info", console.truncated)
        self.assertIn("demo_goto", console.truncated)

    def test_dead_game_during_reload_still_surfaces(self):
        console = RecoveryConsole(demo_info=[NOT_PLAYING])
        c, process = self.make(console)

        def die():
            process.code = 3
            return ConsoleError("socket closed")
        console.demo_goto = [die]
        with self.assertRaises(RuntimeError) as caught:
            c._recover_replay_for_shot()
        self.assertIn("Deadlock crashed", str(caught.exception))
        self.assertEqual(console.calls.count("demo_goto"), 1)

    def test_cancel_reports_unloaded_replay(self):
        console = RecoveryConsole(demo_info=["Playing back demo: 'match.dem' at tick 5\n"])
        c, _ = self.make(console)
        messages = []
        c._message = lambda message, **k: messages.append((message, k.get("startup_stage")))
        c._replay_recovery_active = True
        threading.Timer(.3, c.cancel_replay_recovery).start()
        with self.assertRaises(RuntimeError) as caught:
            c._recover_replay_for_shot()
        expected = "Replay preparation cancelled; the replay is unloaded. Load replay, then Check camera support."
        self.assertEqual(str(caught.exception), expected)
        self.assertEqual(messages[-1], (expected, "cancelled"))
        self.assertEqual(c._replay_recovery["stage"], "cancelled")
        self.assertNotIn("close it", str(caught.exception))

    def test_failed_glow_reapply_fails_closed(self):
        console = RecoveryConsole(demo_info=[NOT_PLAYING], demo_goto=[playing()])
        c, _ = self.make(console)
        c._glow_disabled = True
        c._apply_citadel_glow = Mock(side_effect=RuntimeError("glow write refused"))
        with self.assertRaises(RuntimeError) as caught:
            c._recover_replay_for_shot()
        self.assertIn("glow write refused", str(caught.exception))
        self.assertNotEqual(c.status().get("startup_stage"), "replay_ready")


class PreshowTimescaleTests(unittest.TestCase):
    def test_failed_restore_after_intro_is_tracked(self):
        c, _ = make_controller(SimpleNamespace(is_connected=True))
        c._replay_camera = lambda: SimpleNamespace(
            identity={}, sample_startup=lambda: {"coherent": True, "ready": True})
        ticks = iter(range(5, 100))
        c._require_demo = lambda *a, **k: {"playing": True, "tick": next(ticks)}
        sent = []

        def request(command, **kw):
            sent.append(command)
            if command == "demo_timescale 1":
                raise ConsoleTimeout("late")
            return ""
        c._request = request
        with patch.object(C, "REPLAY_PRESHOW_TIMESCALE", 4.0):
            c._wait_replay_camera(None, None)
        self.assertIn("demo_timescale 1", sent)
        self.assertTrue(c._demo_speed_changed)


class DiagnosticsExportTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "logs").mkdir()
        (self.root / "logs" / "dolly.log").write_text("hello")
        self.session_dir = self.root / "logs" / "20261118_120000_abcdef0123"
        self.session_dir.mkdir()
        (self.session_dir / "launch.log").write_text("y")
        (self.session_dir / "engine_console.log").write_text("x")
        self.out = self.root / "out"
        self.out.mkdir()

    def test_unreadable_log_becomes_placeholder(self):
        real_tail = C._tail_file

        def locked(path, limit=2_000_000):
            if Path(path).name == "launch.log":
                raise PermissionError(13, "in use by another process", str(path))
            return real_tail(path, limit)
        engine_locked = PermissionError(13, "engine log in use", "engine_console.log")
        with patch.object(C, "ROOT", self.root), patch.object(C, "_tail_file", locked), \
                patch("dolly.game_logging.diagnostic_log", side_effect=engine_locked):
            result = C._write_diagnostics_archive(
                self.out / "dolly-diagnostics.zip", {"a": 1}, "hist",
                ("engine_console.log", "launch.log"), SimpleNamespace(session_dir=self.session_dir), [])
        with zipfile.ZipFile(result) as archive:
            self.assertEqual(json.loads(archive.read("diagnostics.json")), {"a": 1})
            self.assertIn(b"could not read", archive.read("session/launch.log"))
            self.assertIn(b"could not read", archive.read("session/engine_console.log"))
            self.assertEqual(archive.read("logs/dolly.log"), b"hello")

    def test_failed_archive_write_leaves_no_partial_zip(self):
        with patch.object(C, "ROOT", self.root):
            with self.assertRaises(TypeError):
                C._write_diagnostics_archive(self.out / "dolly-diagnostics.zip", {"bad": object()},
                                             None, (), None, [])
        self.assertEqual(list(self.out.iterdir()), [])

    def test_crash_dump_vanishing_during_sort_keeps_the_others(self):
        stable = self.root / "deadlock_a.mdmp"
        gone = self.root / "deadlock_b.mdmp"
        stable.write_bytes(b"a")
        gone.write_bytes(b"b")
        real_stat = Path.stat
        seen = {}

        def stat(path, *a, **k):
            if path.name == gone.name:
                seen[path.name] = seen.get(path.name, 0) + 1
                if seen[path.name] > 1:
                    raise FileNotFoundError(2, "gone", str(path))
            return real_stat(path, *a, **k)
        c = C.Controller(lambda *a, **k: None)
        with patch.object(C, "ROOT", self.root), patch.object(Path, "stat", stat):
            found = c._crash_dumps()
        self.assertIn(stable.resolve(), [path.resolve() for path in found])

    def test_saved_game_path_finds_dumps_before_any_launch(self):
        # Reopen Dolly after a crash and export straight away: no launch attempt.
        game = self.root / "Deadlock" / "game"
        executable_folder = game / "bin" / "win64"
        executable_folder.mkdir(parents=True)
        dump = executable_folder / "deadlock_2026_1115_143907_0_accessviolation.mdmp"
        dump.write_bytes(b"MDMP")
        elsewhere = self.root / "elsewhere"
        elsewhere.mkdir()
        c = C.Controller(lambda *a, **k: None)
        with patch.object(C, "ROOT", elsewhere):
            self.assertEqual(c._crash_dumps(), [])
            for saved in (self.root / "Deadlock", executable_folder / "deadlock.exe", executable_folder):
                with self.subTest(saved=saved):
                    found = c._crash_dumps(game_path=str(saved))
                    self.assertEqual([path.resolve() for path in found], [dump.resolve()])
            self.assertEqual(c._crash_dumps(game_path="  "), [])
            c._launch_attempt = {"game_path": str(self.root / "Deadlock")}
            self.assertEqual(len(c._crash_dumps(game_path=str(self.root / "Deadlock"))), 1)
            c._launch_attempt = None
            result = c.export_diagnostics(self.out / "saved.zip", game_path=str(self.root / "Deadlock"))
        with zipfile.ZipFile(result) as archive:
            report = json.loads(archive.read("diagnostics.json"))
            self.assertIn("crashes/" + dump.name, archive.namelist())
        self.assertEqual(report["crash_dumps"], [{"name": dump.name, "bytes": 4}])

    def test_crash_dump_vanishing_mid_export_does_not_fail(self):
        dump = self.root / "deadlock_a.mdmp"
        dump.write_bytes(b"a")
        real_stat = Path.stat
        seen = []

        def stat(path, *a, **k):
            if path.name == dump.name:
                seen.append(1)
                if len(seen) > 1:
                    raise FileNotFoundError(2, "gone", str(path))
            return real_stat(path, *a, **k)
        c = C.Controller(lambda *a, **k: None)
        c._crash_dumps = lambda game_path=None: [dump]
        with patch.object(C, "ROOT", self.root), patch.object(Path, "stat", stat):
            result = c.export_diagnostics(self.out / "report.zip")
        with zipfile.ZipFile(result) as archive:
            report = json.loads(archive.read("diagnostics.json"))
        self.assertEqual(report["crash_dumps"], [{"name": dump.name, "bytes": 1}])

    def test_oversized_crash_dump_is_omitted_to_stay_under_zip_budget(self):
        """B14: huge incompressible .mdmp files are omitted from the ZIP while crash_analysis stays intact."""
        import os

        big_dump = self.root / "deadlock_huge.mdmp"
        big_dump.write_bytes(os.urandom(300 * 1024))
        small_dump = self.root / "deadlock_small.mdmp"
        small_dump.write_bytes(b"MDMP_TINY")
        c = C.Controller(lambda *a, **k: None)
        c._crash_dumps = lambda game_path=None: [big_dump, small_dump]
        with patch.object(C, "ROOT", self.root):
            result = c.export_diagnostics(self.out / "capped.zip", max_bytes=128 * 1024)
        self.assertLessEqual(result.stat().st_size, 128 * 1024)
        with zipfile.ZipFile(result) as archive:
            names = set(archive.namelist())
            report = json.loads(archive.read("diagnostics.json"))
        self.assertIn("diagnostics.json", names)
        self.assertNotIn("crashes/" + big_dump.name, names)
        self.assertIn("crashes/" + small_dump.name, names)
        self.assertEqual([d["name"] for d in report["crash_dumps_omitted"]], [big_dump.name])
        self.assertEqual(len(report["crash_analysis"]), 2)

    def test_hdrop_payload_packs_wide_dropfiles_for_discord_paste(self):
        import struct
        from dolly import dialogs

        sample = self.out / "dolly-diagnostics.zip"
        sample.write_bytes(b"PK\x05\x06" + b"\x00" * 18)
        payload = dialogs.build_hdrop_payload((sample,))
        pfiles, px, py, fnc, fwide = struct.unpack("<IiiII", payload[:20])
        self.assertEqual((pfiles, px, py, fnc, fwide), (20, 0, 0, 0, 1))
        decoded = payload[20:].decode("utf-16-le")
        self.assertEqual(decoded, str(sample.resolve()) + "\0\0")
        self.assertFalse(dialogs.copy_file_to_clipboard(self.out / "missing.zip"))


class PovRecorderTests(unittest.TestCase):
    def make(self, state):
        bridge = SimpleNamespace(video_status=lambda: {"state": state})
        c, _ = make_controller(SimpleNamespace(is_connected=True), bridge)
        c._pov_active = True
        c._recover_replay_for_shot = Mock(side_effect=AssertionError("POV reached replay recovery"))
        c.finish_pov_recording = Mock()
        return c

    def test_inactive_recorder_never_reaches_replay_recovery(self):
        c = self.make("idle")
        with self.assertRaises(RuntimeError) as caught:
            c.play_pov(SimpleNamespace())
        c._recover_replay_for_shot.assert_not_called()
        self.assertIn("start a new recording", str(caught.exception))
        c.finish_pov_recording.assert_called_once()

    def test_recorder_timeout_asks_for_a_new_recording(self):
        c = self.make("starting")
        with self.assertRaises(RuntimeError) as caught:
            c._wait_for_recorder_ready(timeout=0)
        self.assertIn("Finish recording and start a new recording", str(caught.exception))


class PlaybackGuardTests(unittest.TestCase):
    def test_relative_seek_refused_while_shot_plays(self):
        c, _ = make_controller(SimpleNamespace(is_connected=True))
        c._state["playing"] = True
        c._require_demo = Mock()
        with self.assertRaises(RuntimeError) as caught:
            c.seek_relative(5)
        self.assertIn("Stop shot playback", str(caught.exception))
        c._require_demo.assert_not_called()

    def test_speed_change_after_finished_console_shot(self):
        c, _ = make_controller(SimpleNamespace(is_connected=True))
        c._demo = Path("match.dem")
        c._require_demo = Mock(return_value={"playing": True})
        sent = []
        c._request = lambda command, **kw: sent.append(command) or ""
        c._playback_details = {"camera_backend": "console", "speed": 1.0}
        c._thread = None
        c.set_playback_speed(2)
        self.assertEqual(sent, ["demo_timescale 2"])
        c._thread = SimpleNamespace(is_alive=lambda: True)
        with self.assertRaises(RuntimeError):
            c.set_playback_speed(3)


class GameFatalErrorTests(unittest.TestCase):
    """A crash message names the reason Deadlock itself logged before it exited."""

    def controller(self, folder, log=None):
        c, process = make_controller(SimpleNamespace(is_connected=False))
        c._session.session_dir = Path(folder)
        c._replay_requested = True
        c._replay_header = {"name": "1.dem"}
        process.code = 1
        if log is not None:
            (Path(folder) / "engine_console.log").write_bytes(log)
        return c

    def test_corrupt_game_files_are_named_with_the_steam_repair(self):
        log = (b"11/19 16:01:54 noise\r\n" * 4000 +
               "11/19 16:01:55 FATAL ERROR: Content file d:\\games\\Иван\\pak01.vpk is corrupt. "
               "Verify integrity of game files.\r\n".encode("utf-8") +
               b"11/19 16:01:55 ResetBreakpadAppId: Universe is 1\r\n")
        with tempfile.TemporaryDirectory() as folder:
            message = self.controller(folder, log)._game_death_message("running a console command")
        self.assertIn("Deadlock crashed", message)
        self.assertIn("pak01.vpk is corrupt", message)
        self.assertIn("Installed Files > Verify integrity of game files", message)
        self.assertNotIn("does not establish", message)
        self.assertIn("Your shot remains available", message)

    def test_other_fatal_errors_are_quoted_and_long_ones_trimmed(self):
        with tempfile.TemporaryDirectory() as folder:
            c = self.controller(folder, b"FATAL ERROR: first\nFATAL ERROR: Out of memory " + b"x" * 900 + b"\n")
            message = c._game_death_message("running a console command")
        self.assertIn("Deadlock reported: Out of memory", message)
        self.assertNotIn("first", message)
        self.assertNotIn("Installed Files", message)
        self.assertLess(len(message), 900)

    UNLOCKER_FATAL = (b"11/22 13:54:59 FATAL ERROR: CAppSystemDict:Unable to create interface "
                      b"Source2ServerConfig001 from server (Dependency of application)\n")

    def unlocker_message(self, report, *, beside_dll=False):
        with tempfile.TemporaryDirectory() as folder:
            c = self.controller(folder, self.UNLOCKER_FATAL)
            c._replay_requested = False
            target = Path(folder)
            if beside_dll:
                c._session.overlay_dir = target / "overlay"
                target = c._session.overlay_dir / "cvar_unlocker" / "bin" / "win64"
                target.mkdir(parents=True)
            if report is not None:
                (target / "dolly_unlocker_load.txt").write_bytes(report)
            return c._game_death_message("starting the replay editor")

    def test_a_policy_blocked_unlocker_names_smart_app_control(self):
        for beside_dll in (False, True):
            with self.subTest(beside_dll=beside_dll):
                message = self.unlocker_message(
                    b"DOLLY_UNLOCKER_LOAD_1\nstage load\nerror 4551\n", beside_dll=beside_dll)
                self.assertIn("Deadlock crashed (exit code 1", message)
                self.assertIn("error 4551: an Application Control policy blocked this file", message)
                self.assertIn("Smart App Control", message)
                self.assertNotIn("Deadlock reported", message)
                self.assertIn("Your shot remains available", message)

    def test_a_removed_or_changed_unlocker_names_quarantine(self):
        for report in (b"DOLLY_UNLOCKER_LOAD_1\nstage read\nerror 2\n",
                       b"DOLLY_UNLOCKER_LOAD_1\nstage hash\nerror 0\n"):
            with self.subTest(report=report):
                message = self.unlocker_message(report)
                self.assertIn("removed or changed", message)
                self.assertNotIn("Smart App Control", message)

    def test_other_unlocker_failures_keep_their_step_and_error(self):
        self.assertIn("could not load Dolly's cvar unlocker (error 126)",
                      self.unlocker_message(b"DOLLY_UNLOCKER_LOAD_1\nstage load\nerror 126\n"))
        self.assertIn("step: export, error 127",
                      self.unlocker_message(b"DOLLY_UNLOCKER_LOAD_1\nstage export\nerror 127\n"))

    def test_a_missing_or_malformed_unlocker_report_still_explains_the_interface(self):
        for report in (None, b"", b"DOLLY_UNLOCKER_LOAD_2\nstage load\nerror 4551\n",
                       b"DOLLY_UNLOCKER_LOAD_1\nstage load\nerror x\n",
                       b"DOLLY_UNLOCKER_LOAD_1\nstage elsewhere\nerror 5\n"):
            with self.subTest(report=report):
                message = self.unlocker_message(report)
                self.assertIn("could not start Dolly's cvar unlocker", message)
                self.assertNotIn("error 4551", message)
                self.assertNotIn("Deadlock reported", message)

    def test_without_a_fatal_line_or_log_the_message_is_unchanged(self):
        for log in (None, b"11/19 16:01:55 nothing fatal here\n"):
            with self.subTest(log=log), tempfile.TemporaryDirectory() as folder:
                message = self.controller(folder, log)._game_death_message("running a console command")
                self.assertIn("does not establish", message)
                self.assertNotIn("Deadlock reported", message)

    def test_a_clean_close_does_not_read_an_old_fatal_line(self):
        with tempfile.TemporaryDirectory() as folder:
            c = self.controller(folder, b"FATAL ERROR: old\n")
            c._session.process.code = 0
            self.assertNotIn("Deadlock reported", c._game_death_message("running a console command"))


if __name__ == "__main__":
    unittest.main()


class ChosenSpeedTests(unittest.TestCase):
    """Internal stops and take cleanup return to the user's chosen speed."""

    def _controller(self):
        c, _ = make_controller(SimpleNamespace(is_connected=True))
        c._demo = Path("match.dem")
        c._require_demo = Mock(return_value={"playing": False, "tick": 100})
        c._alive = lambda: True
        c._halt = lambda **kw: None
        c._native_bridge = lambda: None
        sent = []
        c._request = lambda command, **kw: sent.append(command) or ""
        c._playback_details = None
        c._thread = None
        c.set_playback_speed(.25)
        sent.clear()
        return c, sent

    def test_internal_stop_returns_to_chosen_speed(self):
        c, sent = self._controller()
        c._demo_speed_changed = True  # e.g. a shot, warm-up or take ran
        c.stop()
        self.assertIn("demo_timescale 0.25", " ".join(sent))
        self.assertNotIn("demo_timescale 1", " ".join(sent))
        # Restored, not pending (Play must still start), yet owned so final
        # cleanup can return the game to 1x.
        self.assertFalse(c._demo_speed_changed)
        self.assertTrue(c._speed_owned)
        sent.clear()
        c.stop(reset_speed=True)
        self.assertIn("demo_timescale 1", " ".join(sent))
        self.assertFalse(c._demo_speed_changed)
        self.assertFalse(c._speed_owned)

    def test_editing_stop_still_keeps_the_current_speed(self):
        c, sent = self._controller()
        c._demo_speed_changed = True
        c.stop(preserve_speed=True)
        self.assertNotIn("demo_timescale", " ".join(sent))

    def test_default_speed_keeps_the_old_reset(self):
        c, _ = make_controller(SimpleNamespace(is_connected=True))
        c._demo = Path("match.dem")
        c._require_demo = Mock(return_value={"playing": False, "tick": 100})
        c._alive, c._halt, c._native_bridge = (lambda: True), (lambda **kw: None), (lambda: None)
        sent = []
        c._request = lambda command, **kw: sent.append(command) or ""
        c._demo_speed_changed = True
        c.stop()
        self.assertIn("demo_timescale 1", " ".join(sent))
        self.assertFalse(c._demo_speed_changed)

    def test_finished_export_returns_to_chosen_speed(self):
        c, sent = self._controller()
        c._demo_speed_changed = False
        c._export_timing = {"fps": 60, "speed": 1.0,
                            "restore": {"host_framerate": 0.0, "r_wait_on_present": 0.0}}
        c._request = lambda command, **kw: sent.append(command) or (
            "host_framerate = 0" if command == "host_framerate" else
            "r_wait_on_present = 0" if command == "r_wait_on_present" else "")
        c.clear_export_timing()
        self.assertIn("demo_timescale 0.25", sent[0])
        self.assertNotIn("demo_timescale 1", sent[0])
        self.assertFalse(c._demo_speed_changed)
        self.assertTrue(c._speed_owned)
        self.assertIsNone(c._export_timing)

    def test_steam_startup_clean_exit_reports_steam_reason(self):
        with tempfile.TemporaryDirectory() as td:
            session_dir = Path(td)
            (session_dir / "engine_console.log").write_text(
                "12/13 18:34:13 Steam needs to be running\n"
                "12/13 18:34:13 [Client] ProcessServerInfo: Failed to initialize the game client!\n",
                encoding="utf-8",
            )
            c, _ = make_controller(SimpleNamespace(is_connected=False))
            c._session = SimpleNamespace(
                process=SimpleNamespace(poll=lambda: 0),
                session_dir=session_dir,
                native=object(),
            )
            c._replay_requested = False
            msg = c._game_death_message("waiting for hideout readiness")
            self.assertIn("Steam needs to be running", msg)
            self.assertNotIn("U.GG", msg)


class ConsoleBatchAndDecoderTests(unittest.TestCase):
    @staticmethod
    def _pack_prnt(text: str) -> bytes:
        import struct
        from dolly import console
        payload = (b"\x00" * 28) + text.encode("utf-8") + b"\x00"
        return console._HEADER.pack(b"PRNT", console.VCONSOLE_VERSION,
                                    console._HEADER.size + len(payload), 0) + payload

    def test_vconsole_decoder_cursor_handles_splits_compaction_and_errors(self):
        from dolly import console
        decoder = console.VConsoleDecoder()
        frames = b"".join(self._pack_prnt(f"line-{i}\n") for i in range(400))
        # Feed in awkward 73-byte slices to force cross-packet buffering and compaction.
        out = []
        for idx in range(0, len(frames), 73):
            out.extend(decoder.feed(frames[idx:idx + 73]))
        self.assertEqual(len(out), 400)
        self.assertEqual(out[0], "line-0\n")
        self.assertEqual(out[-1], "line-399\n")

        bad = console._HEADER.pack(b"bad!", console.VCONSOLE_VERSION, 12, 0)
        with self.assertRaises(ConsoleError):
            console.VConsoleDecoder().feed(bad)
        short_prnt = console._HEADER.pack(b"PRNT", console.VCONSOLE_VERSION, 20, 0) + b"\x00" * 8
        with self.assertRaises(ConsoleError):
            console.VConsoleDecoder().feed(short_prnt)

    def test_request_batch_and_persistent_transcript_over_loopback(self):
        import socket
        from dolly import console, graphics_profiles

        received_batches = []
        cvars = {f"r_test_cvar_{i}": str(i) for i in range(40)}
        cvars["r_silent_cvar"] = ""

        server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server.bind(("127.0.0.1", 0))
        port = server.getsockname()[1]
        server.listen(1)
        self.addCleanup(server.close)
        stop = threading.Event()

        def serve():
            conn, _addr = server.accept()
            with conn:
                conn.settimeout(0.5)
                buf = bytearray()
                while not stop.is_set():
                    try:
                        chunk = conn.recv(65536)
                    except socket.timeout:
                        continue
                    if not chunk:
                        break
                    buf.extend(chunk)
                    cmds_in_recv = []
                    while len(buf) >= console._HEADER.size:
                        kind, _ver, length, _h = console._HEADER.unpack_from(buf)
                        if len(buf) < length:
                            break
                        payload = bytes(buf[console._HEADER.size:length]).rstrip(b"\x00").decode("utf-8")
                        del buf[:length]
                        if kind == b"CMND":
                            cmds_in_recv.append(payload)
                    if not cmds_in_recv:
                        continue
                    received_batches.append(len(cmds_in_recv))
                    replies = bytearray()
                    for cmd in cmds_in_recv:
                        if cmd == 'echo ""':
                            replies.extend(self._pack_prnt("\n"))
                        elif cmd.startswith("echo "):
                            marker = cmd[5:]
                            replies.extend(self._pack_prnt(f"> echo {marker}\n{marker}\n"))
                        elif cmd.startswith("help "):
                            target = cmd[5:]
                            if target == "missing_cmd":
                                replies.extend(self._pack_prnt(f"Unknown command: {target}\n"))
                            else:
                                replies.extend(self._pack_prnt(f"{target} : command help\n"))
                        elif cmd in cvars:
                            val = cvars[cmd]
                            if val:
                                replies.extend(self._pack_prnt(f'"{cmd}" = "{val}"\n'))
                    conn.sendall(bytes(replies))

        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        with tempfile.TemporaryDirectory() as td:
            transcript = Path(td) / "console_transcript.log"
            client = console.ConsoleClient(protocol="vconsole", transcript_path=transcript)
            try:
                client.connect("127.0.0.1", port, timeout=2.0)
                names = [f"r_test_cvar_{i}" for i in range(40)] + ["r_silent_cvar"]
                outputs = client.request_batch(names, timeout=3.0)
                self.assertEqual(len(outputs), len(names))
                for i in range(40):
                    self.assertIn(f'"r_test_cvar_{i}" = "{i}"', outputs[i])
                self.assertEqual(outputs[-1], "")
                # All 41 commands sent in 1 round-trip.
                self.assertEqual(len(received_batches), 1)

                avail = client.supports_batch(("spec_goto", "missing_cmd", "demo_pause"), timeout=2.0)
                self.assertEqual(avail, {"spec_goto": True, "missing_cmd": False, "demo_pause": True})
            finally:
                stop.set()
                client.close()
                thread.join(timeout=2.0)
            self.assertTrue(transcript.is_file())
            self.assertIn("r_test_cvar_39", transcript.read_text(encoding="utf-8"))

            # audit_runtime uses query_batch and falls back to individual query on error.
            session = Path(td) / "session"
            session.mkdir()
            (session / "editing-session.json").write_text(json.dumps({
                "format": 1,
                "profile": {"name": "Test"},
                "quality_values": {
                    "setting.r_effects_bloom": "1",
                    "setting.r_depth_of_field": "0",
                },
            }), encoding="utf-8")
            with patch("dolly.editing_session.descriptor", return_value={
                "profile": {"name": "Test"},
                "quality_values": {
                    "setting.r_effects_bloom": "1",
                    "setting.r_depth_of_field": "0",
                },
            }):
                batch_calls = []
                report = graphics_profiles.audit_runtime(
                    session,
                    lambda name: self.fail("should not fall back"),
                    query_batch=lambda items: batch_calls.append(list(items)) or [
                        '"r_effects_bloom" = "1"', '"r_depth_of_field" = "0"'
                    ],
                )
                self.assertEqual(len(batch_calls), 1)
                self.assertEqual(report["mismatches"], [])
                self.assertEqual(report["observed"], {"r_effects_bloom": 1.0, "r_depth_of_field": 0.0})

                # Fallback path when query_batch fails.
                fallback_seen = []
                report2 = graphics_profiles.audit_runtime(
                    session,
                    lambda name: fallback_seen.append(name) or (
                        '"r_effects_bloom" = "1"' if name == "r_effects_bloom" else '"r_depth_of_field" = "0"'
                    ),
                    query_batch=lambda items: (_ for _ in ()).throw(RuntimeError("boom")),
                )
                self.assertEqual(len(fallback_seen), 2)
                self.assertEqual(report2["mismatches"], [])
