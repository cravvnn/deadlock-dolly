"""Fast Replay Engine (beta) lifecycle and routing, offline: a simulated server, ring and game."""
from pathlib import Path
from types import SimpleNamespace
import hashlib
import json
import os
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

from dolly import demo_workspace
from dolly import fast_replay as fr
from dolly import replay_stream as rs
from dolly.console import parse_demo_info, parse_demo_tick
from dolly.controller import Controller
from dolly.replays import discover_replays
from dolly.ui.fast_replay_panel import filter_mask, parse_tick



# Replay workspaces (B-12) go to a temporary folder, never the user's APPDATA.
_WORKSPACES = None
_WORKSPACE_PATCH = None


def setUpModule():
    global _WORKSPACES, _WORKSPACE_PATCH
    _WORKSPACES = tempfile.TemporaryDirectory()
    _WORKSPACE_PATCH = patch.object(demo_workspace, "workspace_dir", lambda: Path(_WORKSPACES.name))
    _WORKSPACE_PATCH.start()


def tearDownModule():
    _WORKSPACE_PATCH.stop()
    _WORKSPACES.cleanup()

class FakeRing:
    def __init__(self, server):
        self.server = server

    def header(self):
        s = self.server
        header = {"flags": sorted(s.flags), "active_replay_tick": s.tick, "active_seek_seq": s.seek_seq,
                  "client_gate": s.gate, "total_ticks": s.total, "tick_interval": 1 / 64,
                  "stub_name": s.stub.name if s.stub else "", "replay_name": s.replay.name,
                  "handed_server_tick": s.handed}
        if s.execution:
            header["executed_server_tick"] = (s.executed + s.ahead) & 0xffffffff
        if s.demo_execution:
            header["executed_demo_tick"] = s.played
        return header


class FakeServer:
    """ReplayStreamClient's surface over a simulated server and game."""

    instances = []

    def __init__(self, replay, *, owner_pid, stub_dir, idle_seconds, attach_after=2, stub_outside=False):
        self.replay, self.owner_pid, self.stub_dir = Path(replay), owner_pid, Path(stub_dir)
        self.idle_seconds = idle_seconds
        self.attach_after = attach_after
        self.stub_outside = stub_outside
        self.flags = {"server_ready", "armed", "paused"}
        self.gate = "none"
        self.tick = rs.NO_TICK
        self.seek_seq = 0
        self.seq = 0
        self.total = 4000
        self.stub = None
        self.calls = []
        self.unread = 0
        self.running = True
        self.reads = 0
        # With model_player, the game reads queued records only while its demo player runs.
        self.model_player = False
        self.player_paused = False
        self.stuck = False
        self.queued = []
        # The game client executes a claimed record exec_lag ring reads later (the demo
        # player's lookahead). With execution the bridge publishes executed_server_tick.
        self.execution = False
        self.exec_lag = 0
        self.handed = rs.NO_TICK
        self.server_tick = 5000
        # The bridge publishes from the attach on; the stub's last tick is executed.
        self.executed = self.server_tick
        self.executing = []
        self.executed_at_pause = []
        # ahead models the client's curtime predicting past the records it executed. With
        # demo_execution the bridge publishes executed_demo_tick, the demo player's own tick:
        # it reaches a record's demo tick when the record is dispatched, then steps through
        # the idle keepalives queued behind it.
        self.ahead = 0
        self.demo_execution = False
        self.demo = 1000
        self.played = 1000
        self.played_at_pause = []
        FakeServer.instances.append(self)

    def player(self, paused):
        self.calls.append(("console", "demo_pause" if paused else "demo_resume"))
        self.player_paused = paused
        if paused:
            self.executed_at_pause.append(self.executed)
            self.played_at_pause.append(self.played)

    def _next_server(self, count=1):
        self.server_tick += count
        return self.server_tick

    def _next_demo(self):
        # Unread records are discarded, so the next one follows the player's tick.
        self.demo = max(self.demo, self.played) + 1
        return self.demo

    def _claimed(self, server_tick, demo_tick=None):
        self.handed = server_tick
        self.executing.append([self.exec_lag, server_tick, demo_tick])

    def _deliver(self, apply):
        # Records are read in ring order: nothing overtakes a record still queued.
        if self.model_player and (self.player_paused or self.stuck or self.queued):
            self.queued.append(apply)
        else:
            apply()

    @property
    def ring(self):
        self.reads += 1
        running = not (self.model_player and (self.player_paused or self.stuck))
        if running and self.executing:
            for item in self.executing:
                item[0] -= 1
            while self.executing and self.executing[0][0] < 0:
                _lag, self.executed, demo_tick = self.executing.pop(0)
                if demo_tick is not None:
                    self.played = demo_tick
        elif running and self.demo_execution and not self.queued:
            self.played += 1
        if self.queued and not self.player_paused and not self.stuck:
            queued, self.queued = self.queued, []
            for apply in queued:
                apply()
        if self.attach_after is not None and self.reads >= self.attach_after and "stream_attached" not in self.flags:
            if self.gate == "none" and ("engine_paused",) in self.calls:
                self.flags.add("stream_attached")
                self.tick = 100
        return FakeRing(self)

    def start(self):
        folder = self.stub_dir.parent / "elsewhere" if self.stub_outside else self.stub_dir
        folder.mkdir(parents=True, exist_ok=True)
        self.stub = folder / f"dolly_stream_{self.owner_pid}_{os.getpid()}.dem"
        self.stub.write_bytes(b"PBDEMS2\0stub")
        return {"ready": True, "ticks": self.total, "start_tick": 0, "tick_interval": 1 / 64, "index_ms": 12}

    def close(self):
        self.calls.append(("close",))
        self.running = False
        if self.stub is not None:
            self.stub.unlink(missing_ok=True)

    def _ordered(self):
        self.seq += 1
        return self.seq

    def play(self, rate=1.0):
        self.calls.append(("play", rate))
        self.flags.discard("paused")
        self.unread = 8
        return {"ok": True}

    def pause(self):
        self.calls.append(("pause",))
        self.flags.add("paused")
        return {"ok": True}

    def seek(self, tick, *, snap=True, full=False):
        seq = self._ordered()
        self.calls.append(("seek", tick, snap))
        server = self._next_server()
        demo = self._next_demo()

        def apply():
            self.tick, self.seek_seq = tick, seq
            self._claimed(server, demo)

        self._deliver(apply)
        return {"ok": True, "seek": {"seq": seq, "replay_tick": tick, "server_tick": server,
                                     "demo_tick": demo}}

    # Idle keepalives queued behind the stepped ticks, counted in produced_server_tick.
    idle_after_step = 7

    def step(self, count=1):
        self.calls.append(("step", count))
        if not self.exporting:
            last = self._next_server(count)

            def apply():
                self.tick += count
                self._claimed(last)

            self._deliver(apply)
            return {"ok": True, "status": {"produced_server_tick": last + self.idle_after_step}}
        return {"ok": True}

    exporting = False

    def set_loop(self, in_tick, out_tick, enabled=True):
        self.calls.append(("set_loop", in_tick, out_tick, enabled))
        return {"ok": True}

    filter_mask = 0

    def set_filter(self, mask):
        self.calls.append(("set_filter", mask))
        if mask == self.filter_mask:
            return {"ok": True}
        self.filter_mask = mask
        seq = self._ordered()
        tick = self.tick
        server = self._next_server()

        def apply():
            self.seek_seq = seq
            self._claimed(server)

        self._deliver(apply)
        return {"ok": True, "seek": {"seq": seq, "replay_tick": tick, "server_tick": server}}

    def set_export(self, enabled):
        self.calls.append(("set_export", enabled))
        self.exporting = enabled
        if enabled:
            self.flags.add("lockstep_export")
        else:
            self.flags.discard("lockstep_export")
        return {"ok": True}

    def status(self):
        return {"unread_records": self.unread, "at_end": False}


def game_tree(root: Path):
    """A Deadlock install with a reviewed engine2.dll, a replay and the profiles folder."""
    game = root / "Deadlock"
    (game / "game/bin/win64").mkdir(parents=True)
    (game / "game/citadel/replays").mkdir(parents=True)
    engine = game / "game/bin/win64/engine2.dll"
    engine.write_bytes(b"engine2 reviewed")
    profiles = root / "profiles"
    profiles.mkdir()
    digest = hashlib.sha256(engine.read_bytes()).hexdigest()
    (profiles / "deadlock-test.json").write_text(json.dumps(
        {"engine": {"sha256": digest, "replay_stream": {"demo_player_file_offset": "0x20"}}}),
        encoding="utf-8")
    replay = game / "game/citadel/replays/143834373.dem"
    replay.write_bytes(b"PBDEMS2\0replay")
    helper = root / "DollyReplayServer.exe"
    helper.write_bytes(b"MZ")
    return SimpleNamespace(game=game, exe=game / "game/bin/win64/deadlock.exe", engine=engine,
                           profiles=profiles, replay=replay, helper=helper,
                           cache=game / "game/citadel/dolly_stream_cache",
                           replays=game / "game/citadel/replays")


def session_for(tree, **options):
    server = {}

    def factory(replay, **kwargs):
        server["it"] = FakeServer(replay, **kwargs, **options)
        return server["it"]

    fast = fr.FastReplay(tree.replay, game_pid=4321, stub_dir=tree.cache, client_factory=factory,
                         clock=Clock(), sleep=lambda _delay: None, total_ticks=104576)
    return fast, server


class Clock:
    def __init__(self):
        self.now = 0.0

    def __call__(self):
        self.now += 0.01
        return self.now


class StubPlacementAndCleanup(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tree = game_tree(Path(self.temp.name))

    def test_cache_sits_beside_replays_never_inside(self):
        for selection in (self.tree.exe, self.tree.game, self.tree.game / "game", self.tree.game / "game/citadel"):
            cache = fr.stream_cache_dir(selection)
            self.assertEqual(cache, self.tree.cache)
            self.assertNotIn("replays", [part.casefold() for part in cache.parts])

    def test_start_writes_the_stub_into_the_cache(self):
        fast, server = session_for(self.tree)
        stub = fast.start()
        self.addCleanup(fast.close)
        self.assertEqual(stub.parent, self.tree.cache)
        self.assertTrue(fr.is_stream_stub(stub.name))
        self.assertEqual(list(self.tree.replays.glob("dolly_stream_*")), [])
        self.assertEqual(server["it"].owner_pid, 4321)
        fast.close()
        self.assertFalse(stub.exists())

    def test_a_stub_outside_the_cache_is_refused(self):
        fast, server = session_for(self.tree, stub_outside=True)
        with self.assertRaisesRegex(fr.FastReplayError, "outside the stream cache"):
            fast.start()
        self.assertIn(("close",), server["it"].calls)

    def test_stale_stubs_of_exited_games_are_removed(self):
        self.tree.cache.mkdir()
        dead = self.tree.cache / "dolly_stream_111_9.dem"
        live = self.tree.cache / "dolly_stream_222_9.dem"
        other = self.tree.cache / "notes.dem"
        for path in (dead, live, other):
            path.write_bytes(b"x")
        removed = fr.clean_stale_stubs(self.tree.cache, alive=lambda pid: pid == 222)
        self.assertEqual(removed, [dead])
        self.assertTrue(live.exists() and other.exists())
        self.assertEqual(fr.clean_stale_stubs(self.tree.cache / "missing"), [])

    def test_replay_library_never_lists_stubs(self):
        (self.tree.replays / "dolly_stream_1_2.dem").write_bytes(b"x")
        (self.tree.replays / "DOLLY_STREAM_3_4.DEM").write_bytes(b"x")
        names = [entry.name for entry in discover_replays(self.tree.replays)]
        self.assertEqual(names, ["143834373.dem"])


class Availability(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tree = game_tree(Path(self.temp.name))

    @unittest.skipUnless(os.name == "nt", "Windows only")
    def test_reviewed_engine_and_helper(self):
        self.assertIsNone(fr.unavailable_reason(self.tree.exe, helper=self.tree.helper,
                                                profiles_dir=self.tree.profiles))

    @unittest.skipUnless(os.name == "nt", "Windows only")
    def test_missing_helper_unreviewed_engine_or_unknown_game_fall_back(self):
        self.assertIn("DollyReplayServer.exe", fr.unavailable_reason(
            self.tree.exe, helper=self.tree.helper.with_name("missing.exe"), profiles_dir=self.tree.profiles))
        self.tree.engine.write_bytes(b"engine2 from a newer build")
        self.assertIn("no reviewed", fr.unavailable_reason(self.tree.exe, helper=self.tree.helper,
                                                           profiles_dir=self.tree.profiles))
        self.assertIn("unknown", fr.unavailable_reason("", helper=self.tree.helper,
                                                       profiles_dir=self.tree.profiles))

    def test_shipped_profiles_review_the_6899_engine(self):
        from dolly.runtime import resource_root
        self.assertIn("b229deb4240fe5cf5ea5a21fc00e462b9a848bf0c7052e078c9a2bf9f4ce6b9b",
                      fr.reviewed_engines(resource_root() / "native/profiles"))


class SessionControls(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tree = game_tree(Path(self.temp.name))
        self.fast, self.server = session_for(self.tree)
        self.fast.start()
        self.addCleanup(self.fast.close)
        self.sim = self.server["it"]
        self.console = []

    def attach(self):
        def pause():
            self.console.append("demo_pause")
            if ("engine_paused",) not in self.sim.calls:
                self.sim.calls.append(("engine_paused",))

        return self.fast.attach(pause=pause, resume=lambda: self.console.append("demo_resume"))

    def test_attach_pauses_waits_fills_the_lead_then_resumes(self):
        self.attach()
        self.assertEqual(self.console, ["demo_pause", "demo_resume"])
        self.assertTrue(self.fast.attached)
        self.assertIn(("play", 1.0), self.sim.calls)
        self.assertTrue(self.fast.attached_once)

    def test_a_refusing_engine_fails_the_attach(self):
        self.sim.gate = "engine_unreviewed"
        with self.assertRaisesRegex(fr.FastReplayError, "engine_unreviewed"):
            self.attach()
        self.assertNotIn("demo_resume", self.console)

    def test_attach_times_out_when_the_game_never_swaps(self):
        self.sim.attach_after = None
        self.sim.gate = "not_paused"
        with self.assertRaisesRegex(fr.FastReplayError, "in time"):
            self.attach()

    def test_console_commands_on_the_stream(self):
        self.attach()
        self.assertTrue(fr.FastReplay.handles("demo_pause"))
        self.assertFalse(fr.FastReplay.handles("demo_timescale 2"))
        self.fast.run("demo_pause")
        self.assertTrue(self.fast.paused)
        self.fast.run("demo_gototick 5000 0 1")
        self.assertEqual(self.sim.tick, 5000)
        self.assertEqual(self.sim.calls[-2][:3], ("seek", 5000, True))
        self.assertEqual(self.sim.calls[-1], ("pause",))
        self.fast.run("demo_goto 10 1")
        self.assertEqual(self.sim.tick, 5010)
        status = parse_demo_tick(self.fast.run("demo_goto"))
        self.assertEqual((status["tick"], status["total_ticks"], status["name"]),
                         (5010, 104576, "143834373.dem"))
        info = parse_demo_info(self.fast.run("demo_info"))
        self.assertEqual((info["name"], info["tick"]), ("143834373.dem", 5010))
        self.fast.run("demo_resume")
        self.assertFalse(self.fast.paused)
        self.assertEqual(self.fast.run("demo_pauseatservertick 99"), "")
        # demo_pause and demo_resume also reach the game's real demo player.
        self.assertEqual(self.console[-2:], ["demo_pause", "demo_resume"])

    def test_split_commands_keeps_quoted_semicolons(self):
        self.assertEqual(fr.split_commands('demo_timescale 1; demo_resume;  ;echo "a;b"'),
                         ["demo_timescale 1", "demo_resume", 'echo "a;b"'])

    def test_steps_scrubs_loop_filters_and_export(self):
        self.attach()
        self.fast.pause()
        self.sim.tick = 200
        self.assertEqual(self.fast.step(1), 201)
        self.assertEqual(self.fast.step(-1), 200)
        self.assertEqual(self.sim.calls[-1][:2], ("seek", 200))
        self.fast.step(2500)
        steps = [call[1] for call in self.sim.calls if call[0] == "step"]
        self.assertEqual(steps, [1, 1024, 1024, 452])
        # A scrub drag: only the newest target needs to reach the server.
        for tick in range(300, 340):
            self.fast.scrub(tick)
        self.fast.settle_scrub()
        for _ in range(200):
            if self.sim.tick == 339:
                break
            time.sleep(0.01)
        self.assertEqual(self.sim.tick, 339)
        self.fast.set_loop(True, 1000, 2000)
        self.assertEqual(self.sim.calls[-1], ("set_loop", 1000, 2000, True))
        with self.assertRaises(fr.FastReplayError):
            self.fast.set_loop(True, 2000, 1000)
        self.fast.set_filter(rs.HIDE_TROOPERS | rs.HIDE_SOUL_ORBS)
        self.assertEqual(self.sim.calls[-1], ("set_filter", 10))
        with self.assertRaises(fr.FastReplayError):
            self.fast.set_filter(rs.HIDE_STRIP)
        self.fast.begin_export(1500)
        # The loop is suspended for the export (crossed linearly) and restored after.
        self.assertEqual(self.sim.calls[-2:], [("set_loop", 1000, 2000, False), ("set_export", True)])
        self.assertEqual(self.fast.loop, (True, 1000, 2000))
        self.fast.run("demo_resume")
        self.assertEqual([c for c in self.sim.calls if c[0] in ("set_export", "step")][-3:],
                         [("set_export", True), ("step", 1024), ("step", 476)])
        self.fast.end_export()
        self.assertEqual(self.sim.calls[-2:], [("set_export", False), ("set_loop", 1000, 2000, True)])
        self.fast.close()
        self.assertEqual(self.sim.calls[-1], ("close",))

    def test_close_turns_export_off(self):
        self.attach()
        self.fast.begin_export(10)
        self.fast.close()
        self.assertEqual(self.sim.calls[-2:], [("set_export", False), ("close",)])


class PausedPlayer(unittest.TestCase):
    """A paused replay pauses the game's demo player; reads while paused resume it briefly."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tree = game_tree(Path(self.temp.name))
        self.fast, self.server = session_for(self.tree)
        self.fast.start()
        self.addCleanup(self.fast.close)
        self.sim = self.server["it"]
        self.sim.model_player = True

        def pause():
            self.sim.player(True)
            if ("engine_paused",) not in self.sim.calls:
                self.sim.calls.append(("engine_paused",))

        self.fast.attach(pause=pause, resume=lambda: self.sim.player(False))
        self.assertFalse(self.fast.player_paused)

    def events(self, since):
        return [call[1] if call[0] == "console" else call[0] for call in self.sim.calls[since:]]

    def mark(self):
        return len(self.sim.calls)

    def test_pause_and_play_drive_the_real_demo_player(self):
        start = self.mark()
        self.fast.pause()
        self.assertEqual(self.events(start), ["demo_pause", "pause"])
        self.assertTrue(self.fast.paused and self.fast.player_paused)
        # A second pause sends no console command.
        start = self.mark()
        self.fast.pause()
        self.assertEqual(self.events(start), ["pause"])
        # Play fills the lead first, then resumes the player.
        start = self.mark()
        self.fast.play()
        self.assertEqual(self.events(start), ["play", "demo_resume"])
        self.assertFalse(self.fast.paused or self.fast.player_paused)
        start = self.mark()
        self.fast.run("demo_togglepause")
        self.fast.run("demo_togglepause")
        self.assertEqual(self.events(start), ["demo_pause", "pause", "play", "demo_resume"])

    def test_a_playing_seek_needs_no_console(self):
        start = self.mark()
        self.assertEqual(self.fast.seek(3000), 3000)
        self.assertEqual(self.events(start), ["seek"])

    def test_paused_seek_resumes_until_read_then_pauses(self):
        self.fast.pause()
        start = self.mark()
        self.assertEqual(self.fast.seek(5000), 5000)
        self.assertEqual(self.events(start), ["seek", "demo_resume", "demo_pause"])
        self.assertEqual(self.sim.tick, 5000)
        self.assertTrue(self.fast.player_paused)

    def test_a_paused_seek_that_times_out_still_pauses_the_player(self):
        self.fast.pause()
        self.sim.stuck = True
        start = self.mark()
        with self.assertRaisesRegex(fr.FastReplayError, "in time"):
            self.fast.seek(5000)
        self.assertEqual(self.events(start), ["seek", "demo_resume", "demo_pause"])
        self.assertTrue(self.fast.player_paused)

    def test_paused_step_resumes_until_read_then_pauses(self):
        self.fast.pause()
        self.sim.tick = 200
        start = self.mark()
        self.assertEqual(self.fast.step(3), 203)
        self.assertEqual(self.events(start), ["step", "demo_resume", "demo_pause"])
        self.assertTrue(self.fast.player_paused)
        # A backward step is a paused seek.
        start = self.mark()
        self.assertEqual(self.fast.step(-3), 200)
        self.assertEqual(self.events(start), ["seek", "demo_resume", "demo_pause"])

    def test_paused_filter_resumes_until_read_then_pauses(self):
        self.fast.pause()
        start = self.mark()
        self.fast.set_filter(rs.HIDE_TROOPERS)
        self.assertEqual(self.events(start), ["set_filter", "demo_resume", "demo_pause"])
        self.assertTrue(self.fast.player_paused)
        # The same mask produces no record and no console command.
        start = self.mark()
        self.fast.set_filter(rs.HIDE_TROOPERS)
        self.assertEqual(self.events(start), ["set_filter"])

    def wait_for(self, predicate, seconds=3.0):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if predicate():
                return True
            time.sleep(0.005)
        return False

    def test_paused_scrub_streams_then_pauses_once_the_drag_settles(self):
        self.fast.pause()
        start = self.mark()
        for tick in range(300, 340):
            self.fast.scrub(tick)
            time.sleep(0.002)
        self.assertTrue(self.wait_for(lambda: self.sim.tick == 339))
        self.fast.settle_scrub(paused=True)
        self.assertTrue(self.wait_for(lambda: self.fast.player_paused))
        console = [e for e in self.events(start) if e.startswith("demo_")]
        self.assertEqual(console, ["demo_resume", "demo_pause"])
        self.assertTrue(self.fast.paused)

    def test_play_during_a_paused_scrub_is_never_paused_again(self):
        self.fast.pause()
        self.fast.scrub(400)
        self.assertTrue(self.wait_for(lambda: not self.fast.player_paused))
        start = self.mark()
        self.fast.play()
        time.sleep(fr.SCRUB_SETTLE_SECONDS * 3)
        self.fast.settle_scrub(paused=True)
        self.assertFalse(self.fast.player_paused)
        self.assertFalse(self.fast.paused)
        self.assertNotIn("demo_pause", self.events(start))

    def test_export_resume_queues_steps_before_the_player_resumes(self):
        self.fast.pause()
        self.fast.begin_export(100)
        start = self.mark()
        self.fast.run("demo_resume")
        self.assertEqual(self.events(start), ["play", "step", "demo_resume"])

    # Execution: the demo player claims records ahead of the client, so a claimed seek is
    # not on screen yet. The player is paused again only once the client executed it.

    def test_a_claimed_seek_is_not_yet_executed(self):
        # Without the published executed tick the old claim-only wait pauses too early.
        self.sim.exec_lag = 5
        self.fast.pause()
        self.fast.seek(5000)
        self.assertLess(self.sim.executed_at_pause[-1], self.sim.handed)

    def test_paused_seek_pauses_only_after_the_client_executes_it(self):
        self.sim.execution, self.sim.exec_lag = True, 5
        self.fast.pause()
        start = self.mark()
        with self.assertNoLogs("dolly", level="WARNING"):
            self.assertEqual(self.fast.seek(5000), 5000)
        self.assertEqual(self.events(start), ["seek", "demo_resume", "demo_pause"])
        self.assertEqual(self.sim.executed_at_pause[-1], self.sim.handed)
        self.assertTrue(self.fast.player_paused)

    def test_paused_step_waits_for_the_last_step_not_the_idle_keepalives(self):
        self.sim.execution, self.sim.exec_lag = True, 4
        self.fast.pause()
        self.sim.tick = 200
        start = self.mark()
        with self.assertNoLogs("dolly", level="WARNING"):
            self.assertEqual(self.fast.step(3), 203)
        self.assertEqual(self.events(start), ["step", "demo_resume", "demo_pause"])
        # The last stepped record was executed; the keepalives behind it never had to be.
        self.assertEqual(self.sim.executed_at_pause[-1], self.sim.handed)

    def test_step_server_tick_is_the_earlier_bound(self):
        pick = fr.FastReplay._step_server_tick
        self.assertEqual(pick({"handed_server_tick": 103}, 110), 103)
        self.assertEqual(pick({"handed_server_tick": rs.NO_TICK}, 110), 110)
        self.assertEqual(pick({}, None), None)
        self.assertEqual(pick({"handed_server_tick": 2}, 0xfffffffe), 0xfffffffe)

    def test_paused_filter_pauses_only_after_the_client_executes_it(self):
        self.sim.execution, self.sim.exec_lag = True, 6
        self.fast.pause()
        start = self.mark()
        self.fast.set_filter(rs.HIDE_TROOPERS)
        self.assertEqual(self.events(start), ["set_filter", "demo_resume", "demo_pause"])
        self.assertEqual(self.sim.executed_at_pause[-1], self.sim.handed)

    def test_a_seek_read_but_never_executed_still_returns_and_pauses(self):
        self.sim.execution, self.sim.exec_lag = True, 10 ** 6
        self.fast.pause()
        with self.assertLogs("dolly", level="WARNING") as logs:
            self.assertEqual(self.fast.seek(5000), 5000)
        self.assertIn("executing", logs.output[0])
        self.assertTrue(self.fast.player_paused)

    def test_paused_seek_waits_for_the_player_when_curtime_runs_ahead(self):
        # curtime predicted a tick ahead during the pause: the executed server tick passes
        # the seek as soon as it is claimed, before the player dispatched it.
        self.sim.execution, self.sim.demo_execution, self.sim.exec_lag = True, True, 4
        self.sim.ahead = 1
        self.fast.pause()
        with self.assertNoLogs("dolly", level="WARNING"):
            self.assertEqual(self.fast.seek(5000), 5000)
        seek_demo = self.sim.demo
        self.assertEqual(self.sim.executed_at_pause[-1], self.sim.handed)
        self.assertGreaterEqual(self.sim.played_at_pause[-1], seek_demo + fr.PAUSED_SETTLE_TICKS)
        self.assertTrue(self.fast.player_paused)

    def test_curtime_ahead_without_the_demo_tick_pauses_too_early(self):
        # The server-tick check alone re-pauses before the seek is dispatched.
        self.sim.execution, self.sim.exec_lag, self.sim.ahead = True, 4, 1
        self.fast.pause()
        self.fast.seek(5000)
        self.assertLess(self.sim.executed_at_pause[-1], self.sim.handed)

    def test_paused_scrub_settles_after_the_player_passes_the_last_target(self):
        self.sim.execution, self.sim.demo_execution, self.sim.exec_lag = True, True, 6
        self.sim.ahead = 2
        self.fast.pause()
        for tick in range(300, 320):
            self.fast.scrub(tick)
            time.sleep(0.002)
        self.assertTrue(self.wait_for(lambda: self.sim.tick == 319))
        self.fast.settle_scrub(paused=True)
        self.assertTrue(self.wait_for(lambda: self.fast.player_paused))
        self.assertEqual(self.sim.executed_at_pause[-1], self.sim.handed)
        self.assertGreaterEqual(self.sim.played_at_pause[-1], self.sim.demo + fr.PAUSED_SETTLE_TICKS)

    def test_paused_scrub_settles_once_the_last_target_is_executed(self):
        self.sim.execution, self.sim.exec_lag = True, 60
        self.fast.pause()
        for tick in range(300, 320):
            self.fast.scrub(tick)
            time.sleep(0.002)
        self.assertTrue(self.wait_for(lambda: self.sim.tick == 319))
        self.fast.settle_scrub(paused=True)
        self.assertTrue(self.wait_for(lambda: self.fast.player_paused))
        self.assertEqual(self.sim.executed_at_pause[-1], self.sim.handed)

    def test_execution_checks_the_demo_tick(self):
        header = {"executed_server_tick": 12, "executed_demo_tick": 401}
        self.assertTrue(fr.executed(header, 11, 400))
        self.assertFalse(fr.executed(header, 11, 400, 2))
        self.assertTrue(fr.executed(dict(header, executed_demo_tick=402), 11, 400, 2))
        self.assertFalse(fr.executed(dict(header, executed_demo_tick=402), 13, 400, 2))
        self.assertTrue(fr.executed({"executed_server_tick": 12, "executed_demo_tick": rs.NO_TICK}, 11, 400, 2))
        self.assertTrue(fr.executed({"executed_server_tick": 12}, 11, 400, 2))
        self.assertTrue(fr.executed({"executed_demo_tick": 1}, None, 0xffffffff, 2))
        self.assertFalse(fr.executed({"executed_demo_tick": 0}, None, 0xffffffff, 2))

    def test_execution_checks_are_wrap_safe(self):
        self.assertTrue(fr.executed({}, 10))
        self.assertTrue(fr.executed({"executed_server_tick": rs.NO_TICK}, 10))
        self.assertTrue(fr.executed({"executed_server_tick": 9}, None))
        self.assertFalse(fr.executed({"executed_server_tick": 9}, 10))
        self.assertTrue(fr.executed({"executed_server_tick": 10}, 10))
        self.assertTrue(fr.executed({"executed_server_tick": 3}, 0xfffffffe))
        self.assertFalse(fr.executed({"executed_server_tick": 0xfffffffe}, 3))

    def test_seek_seq_is_reached_wrap_safe(self):
        self.assertTrue(fr._reached(5, 5))
        self.assertTrue(fr._reached(6, 5))
        self.assertFalse(fr._reached(4, 5))
        self.assertTrue(fr._reached(1, 0xffffffff))


class FakeConsole:
    is_connected = True

    def __init__(self):
        self.requests, self.sent = [], []

    on_request = None

    def request(self, command, timeout=3.0, **_kwargs):
        self.requests.append(command)
        if self.on_request is not None:
            self.on_request(command)
        return ""

    def send(self, command):
        self.sent.append(command)


class ControllerFixture:
    """A controller on a simulated game whose replay can run on a simulated stream."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.tree = game_tree(Path(self.temp.name))
        self.controller = Controller()
        c = self.controller
        c._console = FakeConsole()
        c._session = SimpleNamespace(pid=4321, process=SimpleNamespace(poll=lambda: None),
                                     native=SimpleNamespace(status=lambda: {}))
        c._demo = self.tree.replay
        c._unlocker_pid = 4321
        c._launch_attempt = {"game_path": str(self.tree.exe)}
        c.fast_replay_enabled = True
        self.servers = []
        for name in ("stop", "_capture_game_build", "_remember_replay_header"):
            patcher = patch.object(Controller, name, lambda *a, **k: None)
            patcher.start()
            self.addCleanup(patcher.stop)
        patcher = patch("dolly.controller.launcher._validate_demo", lambda path: Path(path))
        patcher.start()
        self.addCleanup(patcher.stop)
        patcher = patch("dolly.fast_replay_control.unavailable_reason", lambda game: None)
        self.reason = patcher.start()
        self.addCleanup(patcher.stop)
        patcher = patch("dolly.fast_replay_control.packet_index",
                        lambda path: SimpleNamespace(total_ticks=104576, tick_rate=64.0))
        patcher.start()
        self.addCleanup(patcher.stop)

        def factory(replay, **kwargs):
            server = FakeServer(replay, **kwargs)
            self.servers.append(server)
            return server

        class Simulated(fr.FastReplay):
            def __init__(self, *args, **kwargs):
                super().__init__(*args, client_factory=factory, clock=Clock(), sleep=lambda _d: None,
                                 **kwargs)

        patcher = patch("dolly.fast_replay_control.FastReplay", Simulated)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.addCleanup(lambda: c._close_fast_replay())

    def load_and_attach(self):
        c = self.controller
        c.load_replay(fast=True)
        server = self.servers[-1]
        server.calls.append(("engine_paused",))
        self.assertTrue(c._attach_fast_replay())
        return server


class ControllerIntegration(ControllerFixture, unittest.TestCase):
    def test_load_plays_the_stub_from_the_cache_and_keeps_the_real_identity(self):
        c = self.controller
        c.load_replay(fast=True)
        sent = c._console.sent[-1]
        self.assertIn("dolly_stream_cache/dolly_stream_4321_", sent)
        self.assertNotIn("/replays/", sent.replace("\\", "/"))
        # Markers, tracks and the timeline read the controller's replay, never the stub.
        self.assertEqual(c._demo, self.tree.replay)
        self.assertTrue(c._same_replay("143834373.dem"))
        self.assertTrue(c._same_replay(self.servers[-1].stub.name))
        self.assertFalse(c._same_replay("other.dem"))
        self.assertTrue(c._startup_evidence["fast_replay"]["used"])

    def test_disabled_or_unavailable_opens_the_replay_classically(self):
        c = self.controller
        c.fast_replay_enabled = False
        c.load_replay(fast=True)
        self.assertEqual(c._console.sent[-1], 'playdemo "' + self.tree.replay.as_posix() + '"')
        self.assertIsNone(c._fast)
        c.fast_replay_enabled = True
        with patch("dolly.fast_replay_control.unavailable_reason", lambda game: "no reviewed profile"):
            c.load_replay(fast=True)
        self.assertEqual(c._console.sent[-1], 'playdemo "' + self.tree.replay.as_posix() + '"')
        self.assertEqual(c._startup_evidence["fast_replay"]["reason"], "no reviewed profile")
        # The manual Load replay control (no automatic attach) always opens it classically.
        c.load_replay()
        self.assertIsNone(c._fast)
        self.assertEqual(c._console.sent[-1], 'playdemo "' + self.tree.replay.as_posix() + '"')
        # Without the native bridge nothing can swap the stream in.
        c._session.native = None
        c.load_replay(fast=True)
        self.assertIsNone(c._fast)
        self.assertIn("bridge", c._startup_evidence["fast_replay"]["reason"])

    def test_failed_attach_closes_the_stream_for_the_classic_reload(self):
        c = self.controller
        c.load_replay(fast=True)
        server = self.servers[-1]
        server.gate = "header_proof"
        self.assertFalse(c._attach_fast_replay())
        self.assertIsNone(c._fast)
        self.assertIn(("close",), server.calls)
        self.assertEqual(c._console.requests, ["demo_pause"])

    def test_replay_clock_and_commands_route_to_the_stream(self):
        c = self.controller
        server = self.load_and_attach()
        self.assertEqual(c._console.requests, ["demo_pause", "demo_resume"])
        c._request("demo_timescale 2; demo_resume")
        self.assertEqual(c._console.requests[-1], "demo_timescale 2")
        self.assertEqual(server.calls[-1], ("play", 1.0))
        c._request("demo_pause")
        self.assertEqual(server.calls[-1], ("pause",))
        # The pause also stops the game's own clock with the real demo_pause.
        self.assertEqual(c._console.requests[-2:], ["demo_timescale 2", "demo_pause"])
        info = c._require_demo()
        self.assertEqual((info["name"], info["total_ticks"], info["paused"]), ("143834373.dem", 104576, True))
        self.assertEqual(c.status()["total_ticks"], 104576)
        settled = c._seek_tick(9000)
        self.assertEqual(settled["tick"], 9000)
        self.assertTrue(c._last_seek_details["verified"])
        self.assertFalse(any("demo_gototick" in r for r in c._console.requests))

    def test_instant_seek_step_loop_filter_and_scrub(self):
        c = self.controller
        server = self.load_and_attach()
        with patch.object(Controller, "_refuse_replay_seek", lambda self: None):
            result = c.seek_replay_tick(12000)
        self.assertEqual(result["tick"], 12000)
        self.assertEqual(c._last_seek_details["engine"], "fast_replay")
        moved = c.step_replay_ticks(1)
        self.assertEqual((moved["tick"], moved["moved_ticks"]), (12001, 1))
        back = c.step_replay_ticks(-1)
        self.assertEqual(back["tick"], 12000)
        c.set_replay_loop(True, 11000, 13000)
        self.assertIn(("set_loop", 11000, 13000, True), server.calls)
        c.set_replay_filter(rs.HIDE_TROOPERS | rs.HIDE_NEUTRALS)
        self.assertIn(("set_filter", 6), server.calls)
        with self.assertRaises(ValueError):
            c.set_replay_filter(rs.HIDE_STRIP)
        status = c.fast_replay_status()
        self.assertTrue(status["active"])
        self.assertEqual((status["hide_mask"], status["loop_in"], status["loop_out"]), (6, 11000, 13000))
        c.scrub_replay_tick(500)
        c._fast.settle_scrub()
        self.assertFalse(any("demo_gototick" in r for r in c._console.requests))

    def test_lock_step_export_starts_and_always_ends(self):
        c = self.controller
        server = self.load_and_attach()
        c._playback_details = {}
        project = SimpleNamespace(duration=10.0, tick_rate=64.0)
        c._begin_fast_export(project, 2.0)
        self.assertEqual(c._playback_details["fast_replay_export"]["ticks"], 512)
        c._request("demo_timescale 1; demo_resume")
        steps = sum(call[1] for call in server.calls if call[0] == "step")
        self.assertEqual(steps, 512 + 128)
        c._end_fast_export()
        self.assertIn(("set_export", False), server.calls[-2:])
        c._end_fast_export()
        self.assertEqual(sum(call == ("set_export", False) for call in server.calls), 1)

    def test_shot_preparation_never_reloads_a_streamed_replay(self):
        c = self.controller
        self.load_and_attach()
        c._probe_result = {"capabilities": {}}
        sent = list(c._console.sent)
        with patch.object(Controller, "_require_probe", lambda self: None):
            info = c._recover_replay_for_shot()
        self.assertEqual(info["name"], "143834373.dem")
        self.assertEqual(c._console.sent, sent)
        self.assertNotIn("disconnect", c._console.requests)

    def test_teardown_on_switch_disconnect_and_game_exit(self):
        c = self.controller
        first = self.load_and_attach()
        c.load_replay(fast=True)
        self.assertIn(("close",), first.calls)
        second = self.servers[-1]
        c._close_fast_replay()
        self.assertIn(("close",), second.calls)
        self.assertIsNone(c._fast)
        self.assertEqual(list(self.tree.cache.glob("dolly_stream_*.dem")), [])


class FakeBridge:
    """Native view telemetry for a streamed replay: every status is a fresh frame."""

    def __init__(self, tick):
        self.tick = tick
        self.frame = 0
        self.state = "armed"
        self.calls = []
        self.applied = [1.0, 2.0, 3.0, 4.0, 5.0, 0.0, 16 / 9]
        self.original = [10.0, 20.0, 30.0, -5.0, 90.0, 0.0, 16 / 9]

    def status(self):
        self.frame += 1
        return {"state": self.state, "frame_count": self.frame, "paused": True, "tick": self.tick(),
                "demo_name": "143834373.dem", "applied_pose": list(self.applied),
                "original_pose": list(self.original), "phase": 0.0}

    def start_flight(self):
        self.calls.append(("start_flight",))

    def configure_editor(self, **options):
        self.calls.append(("configure_editor", options))

    def prepare(self, *args):
        self.calls.append(("prepare",) + args[1:])


def pose_of(values):
    return dict(zip(("x", "y", "z", "pitch", "yaw", "roll", "aspect_ratio"), values))


class StreamCamera(ControllerFixture, unittest.TestCase):
    """Replay controls on the stream keep the camera, the followed player and the game UI."""

    def setUp(self):
        super().setUp()
        c = self.controller
        self.server = self.load_and_attach()
        self.bridge = FakeBridge(lambda: c._fast.current()["tick"])
        c._session.native = self.bridge
        c._fast.pause()
        for name in ("_refuse_replay_seek", "_require_probe"):
            patcher = patch.object(Controller, name, lambda *a, **k: None)
            patcher.start()
            self.addCleanup(patcher.stop)
        self.flight = patch.object(Controller, "enter_native_flight").start()
        self.addCleanup(patch.stopall)

    def seeks(self):
        return [call[1] for call in self.server.calls if call[0] == "seek"]

    # Part C: timeline seek, kill-marker click and tick step

    def test_free_native_camera_keeps_its_pose_and_moves_the_paused_tick(self):
        c = self.controller
        c._native_active = c._native_manual = True
        c._set_paused_pose(pose_of(self.bridge.applied), 100)
        with patch.object(Controller, "_halt") as halt:
            result = c.seek_replay_tick(12000)
        self.assertEqual(result["tick"], 12000)
        halt.assert_not_called()
        self.flight.assert_not_called()
        self.assertEqual(c._paused_tick, 12000)
        self.assertEqual({k: c._paused_pose[k] for k in pose_of(self.bridge.applied)},
                         pose_of(self.bridge.applied))
        self.assertIn(("configure_editor", {"owner": "panel"}), self.bridge.calls)
        self.assertIn("Camera held fixed", c.status()["message"])
        self.assertFalse(any("demo_gototick" in r for r in c._console.requests))

    def test_free_stock_camera_enters_native_flight_at_the_displayed_pose(self):
        c = self.controller
        c.seek_replay_tick(12000)
        self.flight.assert_called_once_with(pose=pose_of(self.bridge.original), owner="panel")

    def test_followed_player_is_found_again_after_the_seek_executed(self):
        c = self.controller
        intent = dict(session=c._session, demo=c._demo, identifier=7, settings=None)
        c._participant_follow = intent
        seen = {}

        def resume(_self, got, pose):
            seen.update(intent=got, pose=pose, tick=c._fast.current()["tick"],
                        player_paused=c._fast.player_paused)
            return True

        with patch.object(Controller, "_halt") as halt, \
                patch.object(Controller, "_resume_participant_follow", resume), \
                patch.object(Controller, "_wait_paused_native_view",
                             wraps=c._wait_paused_native_view) as wait:
            c.seek_replay_tick(12000)
        halt.assert_called_once_with(native_action="release", _preserve_participant=True)
        self.assertEqual(wait.call_args.kwargs["expected_tick"], 12000)
        self.assertEqual(seen, dict(intent=intent, pose=pose_of(self.bridge.original), tick=12000,
                                    player_paused=True))
        self.flight.assert_not_called()
        self.assertIn("Following the selected player", c.status()["message"])

    def test_an_unavailable_followed_player_keeps_the_camera_and_the_intent(self):
        c = self.controller
        intent = dict(session=c._session, demo=c._demo, identifier=7, settings=None)
        c._participant_follow = intent
        with patch.object(Controller, "_halt"), \
                patch.object(Controller, "_resume_participant_follow", return_value=False):
            c.seek_replay_tick(12000)
        self.assertIs(c._participant_follow, intent)
        self.assertNotIn("Replay tick", c.status().get("message") or "")

    def test_a_failed_followed_seek_drops_the_follow_intent(self):
        c = self.controller
        c._participant_follow = dict(session=c._session, demo=c._demo, identifier=7, settings=None)
        with patch.object(Controller, "_halt"), \
                patch.object(Controller, "_resume_participant_follow", side_effect=RuntimeError("gone")):
            with self.assertRaises(RuntimeError):
                c.seek_replay_tick(12000)
        self.assertIsNone(c._participant_follow)

    def test_stock_game_follow_rig_stays_on_its_hero(self):
        c = self.controller
        c._follow_active = True
        with patch.object(Controller, "_halt") as halt:
            c.seek_replay_tick(12000)
        halt.assert_not_called()
        self.flight.assert_not_called()
        self.assertIn("Following the selected player", c.status()["message"])

    def test_tick_step_refollows_the_player(self):
        c = self.controller
        c._fast.seek(12000)
        intent = dict(session=c._session, demo=c._demo, identifier=7, settings=None)
        c._participant_follow = intent
        with patch.object(Controller, "_halt"), \
                patch.object(Controller, "_resume_participant_follow", return_value=True) as resume:
            moved = c.step_replay_ticks(2)
        self.assertEqual(moved["tick"], 12002)
        resume.assert_called_once_with(intent, pose_of(self.bridge.original))

    def test_relative_seek_uses_the_stream_and_keeps_the_flight_camera(self):
        c = self.controller
        c._fast.seek(12000)
        c._native_active = c._native_manual = True
        c.seek_relative(2.0)
        self.assertEqual(self.seeks()[-1], 12000 + 128)
        self.flight.assert_not_called()
        self.assertIn(("configure_editor", {"owner": "flight"}), self.bridge.calls)
        self.assertFalse(any("demo_gototick" in r or r == "demo_info" for r in c._console.requests))

    # Part B: shot seek and Play cinematic

    def test_shot_seek_keeps_the_native_view_and_never_hands_back_the_hero(self):
        c = self.controller
        project = SimpleNamespace(duration=10.0, start_tick=1000, tick_rate=64.0,
                                  evaluate=lambda _t: {"cvars": {}})
        with patch.object(Controller, "stop") as stop, \
                patch.object(Controller, "_require_native_dof_support"), \
                patch.object(Controller, "_snapshot"), \
                patch.object(Controller, "_detach_spectator_view") as detach, \
                patch("dolly.controller.packet_index", lambda *a, **k: None):
            c.seek(project, 2.0)
        stop.assert_called_once_with(_native_action="native_hold", _keep_game_ui=True)
        detach.assert_called_once_with()
        self.assertEqual(self.seeks()[-1], 1128)
        self.assertTrue(c._native_active and c._native_manual)
        self.assertEqual(c._paused_tick, 1128)
        self.assertEqual(self.bridge.calls[-1], ("configure_editor", {"owner": "panel"}))
        self.assertIn(("prepare", 2.0, 1.0, True), [call[:4] for call in self.bridge.calls])

    def test_classic_shot_seek_still_stops_fully(self):
        c = self.controller
        c._close_fast_replay()
        with patch.object(Controller, "stop") as stop, \
                patch.object(Controller, "_require_demo", side_effect=RuntimeError("stop here")):
            with self.assertRaisesRegex(RuntimeError, "stop here"):
                c.seek(SimpleNamespace(), 0.0)
        stop.assert_called_once_with()

    def play_until_probe(self, c):
        class Reached(Exception):
            pass

        def probe(_self):
            raise Reached()

        with patch.object(Controller, "stop") as stop, \
                patch.object(Controller, "_require_probe", probe), \
                patch.object(Controller, "_recorder_active", return_value=False), \
                patch.object(Controller, "_health_panel_held", return_value=False), \
                patch("dolly.controller.compile_effects", lambda project: None):
            try:
                c.play(SimpleNamespace())
            except Reached:
                return stop, True
        return stop, False

    def test_play_on_the_stream_keeps_the_game_ui_journal_for_the_shot(self):
        c = self.controller
        c._game_ui_restore = {"citadel_spectator_mode": 0}
        stop, reached = self.play_until_probe(c)
        self.assertTrue(reached)
        stop.assert_called_once_with(preserve_layers=False, _keep_game_ui=True)

    def test_classic_play_still_requires_the_game_ui_restored(self):
        c = self.controller
        c._close_fast_replay()
        c._game_ui_restore = {"citadel_spectator_mode": 0}
        with self.assertRaisesRegex(RuntimeError, "Previous settings"):
            self.play_until_probe(c)

    def test_positioning_on_the_stream_puts_the_camera_in_freecam(self):
        c = self.controller
        c._game_ui_restore = {}
        with patch("dolly.fast_replay_control.read_cvar_value", return_value=0), \
                patch.object(Controller, "_suppress_own_health_hud") as suppress, \
                patch.object(Controller, "_verify_game_ui_values") as verify:
            c._fast_freecam_for_positioning()
        suppress.assert_called_once_with()
        verify.assert_called_once_with({"citadel_spectator_mode": 1})
        self.assertIn("citadel_spectator_mode 1", c._console.requests)
        self.assertEqual(c._game_ui_restore, {"citadel_spectator_mode": 0})
        c._console.requests.clear()
        with patch("dolly.fast_replay_control.read_cvar_value", return_value=1):
            c._fast_freecam_for_positioning()
        self.assertEqual(c._console.requests, ["citadel_spectator_mode"])


class StopKeepingGameUi(unittest.TestCase):
    def test_only_a_kept_game_ui_skips_the_hero_handoff(self):
        c = Controller()
        c._session = None
        with patch.object(Controller, "_halt", return_value=None) as halt, \
                patch.object(Controller, "_restore_playback_settings", return_value=None), \
                patch.object(Controller, "_restore_game_ui_settings", return_value=None) as ui:
            c.stop(preserve_layers=True, _native_action="native_hold", _keep_game_ui=True)
            halt.assert_called_once_with(native_action="native_hold")
            ui.assert_not_called()
            c.stop(preserve_layers=True)
            halt.assert_called_with(native_action="release")
            ui.assert_called_once_with()


class NativeF9Handoff(ControllerFixture, unittest.TestCase):
    """F9 on the stream reopens the real replay classically at the same tick.

    The stub's synthetic 100,000,000-tick length made Deadlock's F9 timeline jump to
    ~5477:19 and skip forever; the native timeline must only ever see the real .dem.
    """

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
            test.waits.append(label)
            return {"tick": 5}

        def seek(_self, tick):
            test.seeks.append((int(tick), _self._fast_active()))
            return {"tick": int(tick)}

        patcher = patch.multiple(
            Controller, _startup_wait=wait, _wait_replay_camera=lambda *a, **k: None,
            _handoff_seek=seek, _require_demo=lambda self, require_tick=True: {
                "name": "143834373.dem", "tick": 9000, "paused": True},
            enter_native_flight=lambda self, *a, **k: test.flights.append(True))
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_handoff_captures_the_tick_then_plays_the_real_replay_there(self):
        c = self.controller
        sidecar_saves, messages = [], []
        original_save = c.checkpoint_demo_workspace
        original_message = c._message
        with patch.object(Controller, "checkpoint_demo_workspace",
                          lambda self: (sidecar_saves.append((self._ws, self._fast is not None)),
                                        original_save())), \
                patch.object(Controller, "_message",
                             lambda self, text, **kw: (messages.append(text), original_message(text, **kw))):
            result = c.handoff_to_native_f9()
        self.assertEqual(messages[0], "Opening Native F9 at tick 9,000…")
        self.assertEqual(result["tick"], 9000)
        self.assertTrue(result["paused"])
        # The replay workspace was checkpointed while the stream was still open.
        self.assertTrue(sidecar_saves and sidecar_saves[0][1])
        # The stream closed and the real .dem (never the stub) was loaded with playdemo.
        self.assertIsNone(c._fast)
        self.assertIn(("close",), self.server.calls)
        self.assertEqual(c._console.sent[-1], 'playdemo "' + self.tree.replay.as_posix() + '"')
        self.assertEqual(c._demo, self.tree.replay)
        # Seek on the classic replay (not the stream) to the captured tick, kept paused.
        self.assertEqual(self.seeks, [(9000, False)])
        self.assertEqual(c._console.requests[-1], "demo_pause")
        self.assertNotIn("demo_resume", c._console.requests[-1:])
        self.assertTrue(c._classic_f9_handoff)
        self.assertEqual(c._probe_result["demo"]["tick"], 9000)
        status = c.fast_replay_status()
        self.assertEqual((status["replay_mode"], status["handoff_tick"], status["can_return"]),
                         ("classic_f9", 9000, True))

    def test_a_playing_stream_resumes_after_the_handoff(self):
        c = self.controller
        c._request("demo_resume")
        c.handoff_to_native_f9()
        self.assertEqual(c._console.requests[-1], "demo_resume")

    def test_f9_on_the_stream_hands_off_once_then_toggles_instantly(self):
        c = self.controller

        class Reached(Exception):
            pass

        def halt(self, **_kwargs):
            raise Reached()

        handoff = Mock(side_effect=lambda: c._close_fast_replay())
        with patch.object(Controller, "handoff_to_native_f9", handoff), \
                patch.object(Controller, "_remember_game_ui_settings", lambda self: None), \
                patch.object(Controller, "_halt", halt):
            with self.assertRaises(Reached):
                c.toggle_game_ui(enabled=True)
            handoff.assert_called_once_with()
            # The classic session's next F9 opens the game UI without another reload.
            with self.assertRaises(Reached):
                c.toggle_game_ui(enabled=True)
            handoff.assert_called_once_with()

    def test_internal_game_ui_handoffs_keep_the_stream(self):
        c = self.controller

        class Reached(Exception):
            pass

        def halt(self, **_kwargs):
            raise Reached()

        handoff = Mock()
        with patch.object(Controller, "handoff_to_native_f9", handoff), \
                patch.object(Controller, "_remember_game_ui_settings", lambda self: None), \
                patch.object(Controller, "_halt", halt):
            with self.assertRaises(Reached):
                c.toggle_game_ui(True, _stream_handoff=False)
        handoff.assert_not_called()
        self.assertTrue(c._fast_active())

    def test_return_to_fast_stream_reattaches_at_the_current_tick(self):
        c = self.controller
        c.handoff_to_native_f9()
        self.seeks.clear()

        def on_request(command):
            if command == "demo_pause":
                for server in self.servers:
                    server.calls.append(("engine_paused",))

        c._console.on_request = on_request
        status = c.return_to_fast_stream()
        self.assertTrue(c._fast_active())
        self.assertIn("dolly_stream_cache", c._console.sent[-1])
        self.assertFalse(c._classic_f9_handoff)
        self.assertEqual(status["replay_mode"], "fast_stream")
        self.assertEqual(self.seeks, [(9000, True)])
        self.assertEqual(self.flights, [True])
        with self.assertRaises(RuntimeError):
            c.return_to_fast_stream()

    def test_the_next_replay_load_uses_the_stream_again(self):
        c = self.controller
        c.handoff_to_native_f9()
        self.assertTrue(c._classic_f9_handoff)
        c.load_replay(fast=True)
        self.assertFalse(c._classic_f9_handoff)
        self.assertIsNotNone(c._fast)
        self.assertIn("dolly_stream_cache", c._console.sent[-1])

    def test_status_outside_any_handoff(self):
        c = self.controller
        self.assertEqual(c.fast_replay_status()["replay_mode"], "fast_stream")
        c._close_fast_replay()
        status = c.fast_replay_status()
        self.assertEqual((status["replay_mode"], status["can_return"]), ("classic", False))

    def test_return_to_fast_stream_keeps_paused_when_console_paused_is_none(self):
        c = self.controller
        c.handoff_to_native_f9()
        c._console.requests.clear()
        with patch.object(c, "_require_demo", lambda: {"tick": 9000, "paused": None, "name": c._demo.name}):
            c.return_to_fast_stream()
        self.assertNotIn("demo_resume", c._console.requests)

    def test_wait_handoff_replay_expect_stub_ignores_already_loaded_real_demo(self):
        c = self.controller
        # Real .dem must NOT satisfy expect_stub=True before the stub loads (via bridge OR console).
        polls = []
        bridge_demos = [c._demo.name, c._fast.stub.name]

        class StubBridge:
            def status(self):
                name = bridge_demos.pop(0) if len(bridge_demos) > 1 else bridge_demos[0]
                return {"state": "armed", "demo_name": name, "frame_count": 10}

        def run_wait(check, label, stop_event, timeout=None):
            if "waiting for the replay stream" in label:
                # First poll sees the old real .dem -> must return None!
                first = check()
                polls.append(first)
                # Second poll sees the stub -> must succeed!
                second = check()
                polls.append(second)
                self.assertIsNone(first)
                self.assertIsNotNone(second)

        with patch.object(c, "_startup_wait", run_wait), \
                patch.object(c, "_require_demo", lambda: {"tick": 100, "name": c._fast.stub.name}):
            c._wait_handoff_replay(StubBridge(), 1, "the replay stream", expect_stub=True)
        self.assertEqual(len(polls), 2)

        # Also verify the console-only check rejects real .dem under the real "name" key.
        console_demos = [c._demo.name, c._fast.stub.name]
        console_polls = []

        def run_console_wait(check, label, stop_event, timeout=None):
            if "waiting for the replay stream" in label:
                first = check()
                console_polls.append(first)
                second = check()
                console_polls.append(second)
                self.assertIsNone(first)
                self.assertIsNotNone(second)

        def next_console():
            name = console_demos.pop(0) if len(console_demos) > 1 else console_demos[0]
            return {"tick": 100, "name": name}

        with patch.object(c, "_startup_wait", run_console_wait), \
                patch.object(c, "_require_demo", next_console):
            c._wait_handoff_replay(None, 1, "the replay stream", expect_stub=True)
        self.assertEqual(len(console_polls), 2)

    def test_handoff_state_clears_on_disconnect_and_stage_guard(self):
        c = self.controller
        c.handoff_to_native_f9()
        self.assertTrue(c.fast_replay_status()["can_return"])
        c._stage_map = "dl_midtown"
        self.assertFalse(c.fast_replay_status()["can_return"])
        with self.assertRaisesRegex(RuntimeError, "live stage"):
            c.return_to_fast_stream()
        c._stage_map = None
        c._console.close = lambda: None
        c.disconnect()
        self.assertFalse(c._classic_f9_handoff)
        self.assertIsNone(c._fast_handoff)
        self.assertFalse(c.fast_replay_status()["can_return"])

    def test_handoff_missing_demo_keeps_live_stream_intact(self):
        c = self.controller
        c._demo = c._demo.parent / "deleted_replay.dem"
        with self.assertRaises(Exception):
            c.handoff_to_native_f9()
        self.assertTrue(c._fast_active())
        self.assertFalse(c._classic_f9_handoff)


class AutomaticStartup(ControllerFixture, unittest.TestCase):
    """The editor startup: zero console commands from the user, fallback when refused."""

    def start(self, gate="none"):
        c = self.controller

        def on_request(command):
            if command == "demo_pause":
                for server in self.servers:
                    server.gate = gate
                    server.calls.append(("engine_paused",))

        c._console.on_request = on_request
        bridge = SimpleNamespace(status=lambda: {})
        quiet = lambda *args, **kwargs: None
        with patch.multiple(Controller, _startup_wait=quiet, _wait_replay_camera=quiet, probe=quiet,
                            toggle_console=quiet, enter_native_flight=quiet,
                            _record_native_renderer=quiet, status=lambda self: {}):
            c._finish_replay_startup(bridge, 0, None)
        return c

    def test_startup_attaches_and_pauses_on_the_stream(self):
        c = self.start()
        server = self.servers[-1]
        self.assertIn("dolly_stream_cache", c._console.sent[-1])
        # The stub handshake, then the editor pause on both the server and the demo player.
        self.assertEqual(c._console.requests, ["demo_pause", "demo_resume", "demo_pause"])
        self.assertEqual(server.calls[-1], ("pause",))
        self.assertTrue(c._fast_active())
        self.assertTrue(c._startup_evidence["fast_replay"]["attached"])

    def test_a_refused_stream_reopens_the_real_replay(self):
        c = self.start(gate="engine_unreviewed")
        self.assertEqual(len(c._console.sent), 2)
        self.assertIn("dolly_stream_cache", c._console.sent[0])
        self.assertEqual(c._console.sent[1], 'playdemo "' + self.tree.replay.as_posix() + '"')
        self.assertIsNone(c._fast)
        self.assertIn(("close",), self.servers[-1].calls)
        # The classic editor pause reaches the game's demo player.
        self.assertEqual(c._console.requests[-1], "demo_pause")


class DispatchAndPanel(unittest.TestCase):
    def test_in_game_timeline_drag_scrubs_without_the_operation_queue(self):
        from dolly.editor_dispatch import _dispatch
        controller = SimpleNamespace(_fast_active=lambda: True, scrub_replay_tick=Mock(),
                                     status=lambda: {"playing": False}, seek_replay_tick=Mock())
        app = SimpleNamespace(busy=False, controller=controller, preview_attach=False, _submit=Mock())
        self.assertTrue(_dispatch(app, {"action": "seek_replay_tick", "value": 777.0}, Mock(),
                                  publish=lambda: None))
        controller.scrub_replay_tick.assert_called_once_with(777)
        app._submit.assert_not_called()
        controller.seek_replay_tick.assert_not_called()

    def test_in_game_timeline_seek_resumes_follow_when_player_selected(self):
        from dolly.editor_dispatch import _dispatch
        controller = SimpleNamespace(
            _fast_active=lambda: True,
            scrub_replay_tick=Mock(),
            seek_replay_tick=Mock(),
            status=lambda: {"playing": False, "participant_follow_player_id": 7},
        )
        submitted = []
        app = SimpleNamespace(
            busy=False,
            controller=controller,
            preview_attach=False,
            _submit=lambda label, fn, **kw: submitted.append((label, fn)),
        )
        _dispatch(app, {"action": "seek_replay_tick", "value": 888.0}, Mock(), publish=lambda: None)
        controller.scrub_replay_tick.assert_not_called()
        self.assertEqual(len(submitted), 1)
        submitted[0][1]()
        controller.seek_replay_tick.assert_called_once_with(888)

    def test_panel_values(self):
        self.assertEqual(filter_mask({"troopers": True, "neutrals": False, "soul_orbs": True}), 10)
        self.assertEqual(filter_mask({}), 0)
        self.assertEqual(parse_tick(" 120 ", "Loop In"), 120)
        for bad in ("-1", "1.5", "x"):
            with self.assertRaises(ValueError):
                parse_tick(bad, "Loop In")


class Settings(unittest.TestCase):
    def test_setting_defaults_on_and_round_trips_in_library_json(self):
        from dolly import settings as st
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "settings.json"
            self.assertTrue(st.load_settings(path).fast_replay_engine)
            self.assertTrue(Controller().fast_replay_enabled)
            st.save_settings(st.AppSettings(fast_replay_engine=False), path)
            self.assertFalse(st.load_settings(path).fast_replay_engine)
            saved = json.loads(path.read_text(encoding="utf-8"))
            self.assertNotIn("fast_replay_engine", saved)
            library = json.loads((Path(temp) / "library.json").read_text(encoding="utf-8"))
            self.assertIs(library["fast_replay_engine"], False)
            with self.assertRaises(ValueError):
                st.AppSettings(fast_replay_engine=1)


class RingName(unittest.TestCase):
    def test_header_reads_the_replay_name(self):
        self.assertEqual((rs.REPLAY_NAME_OFFSET, rs.REPLAY_NAME_BYTES), (768, 512))
        self.assertLessEqual(rs.STUB_NAME_OFFSET + rs.STUB_NAME_BYTES, rs.REPLAY_NAME_OFFSET)


if __name__ == "__main__":
    unittest.main()
