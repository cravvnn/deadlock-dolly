"""Fast Replay Engine (beta): Dolly's live replay stream session for one opened replay.

With the setting on, opening a replay starts ``DollyReplayServer.exe`` on the real ``.dem``,
plays the small stub demo it writes, and lets the bridge swap the stream in once the stub is
paused. From then on the replay clock is the server's: seeks, steps, pause, loop, entity
filters and lock-step export go to the server instead of ``demo_gototick``.

Pausing pauses both the server and the game's demo player (the real ``demo_pause``), so the
client clock stops and looping particles, cloth and effects freeze. While paused the server
queues lightweight idle keepalive ticks (``net_Tick`` + empty entity delta) behind every
seek, step or filter record; the player is resumed just long enough to read that record and
paused again, and a scrub drag keeps it running until the drag settles. The bridge reports
the stream's pause state, so the replay reads as paused throughout, and the real replay's
tick and name.

Stub demos live in ``game/citadel/dolly_stream_cache``, never in ``replays``. Everything
here falls back to the classic path: the setting is off, the helper is missing, or the
running ``engine2.dll`` has no reviewed ``engine.replay_stream`` profile.
"""
from __future__ import annotations

import hashlib
import json
import logging
import os
from pathlib import Path
import re
import threading
import time

from .replay_stream import (HIDE_NEUTRALS, HIDE_SOUL_ORBS, HIDE_TROOPERS, NO_TICK,
                            ReplayStreamClient, ReplayStreamError, helper_path)
from .replays import STREAM_STUB_PREFIX, find_replay_folder, same_replay_name

LOG = logging.getLogger("dolly")

STREAM_CACHE_DIR = "dolly_stream_cache"
STUB_PREFIX = STREAM_STUB_PREFIX
_STUB_NAME = re.compile(r"^dolly_stream_(\d+)_(\d+)(?:_\d+)?\.dem$", re.IGNORECASE)

# Live entity filters shown in the replay controls: (key, server class mask, label).
FILTERS = (("troopers", HIDE_TROOPERS, "Troopers"),
           ("neutrals", HIDE_NEUTRALS, "Neutrals"),
           ("soul_orbs", HIDE_SOUL_ORBS, "Soul orbs"))
FILTER_MASK = HIDE_TROOPERS | HIDE_NEUTRALS | HIDE_SOUL_ORBS

ATTACH_TIMEOUT = 20.0
LEAD_RECORDS = 4
LEAD_TIMEOUT = 5.0
SEEK_TIMEOUT = 3.0
# Demo ticks the player runs past a seek record before a paused seek pauses it again. The
# client's curtime can predict a tick or two ahead while paused, so the executed server tick
# alone may pass the seek before the player has dispatched it; the player's own tick cannot.
# The server queues idle keepalives behind the seek, so these ticks are always there.
# Idle ticks played past a paused seek's demo_tick before demo_pause fires: 3 ticks clears
# client.dll's 2-tick interpolation window so every entity transform has updated on screen.
PAUSED_SETTLE_TICKS = 3
# A paused scrub drag pauses the player again once no newer target arrives for this long.
SCRUB_SETTLE_SECONDS = 0.15
# The stub's idle stretch: long enough for the stub to load and pause on a slow machine.
STUB_IDLE_SECONDS = 30.0
STEP_CHUNK = 1024
# Gate results that mean this game can never take the stream; the rest are retried.
FATAL_GATES = frozenset({"engine_unreviewed", "player_vtable", "buffer_vtable",
                         "header_proof", "unreadable", "unknown"})


class FastReplayError(RuntimeError):
    """The stream could not start, attach, or carry out a request."""


def is_stream_stub(name) -> bool:
    """Whether a file name is one of the stream's stub demos."""
    base = str(name).replace("\\", "/").rsplit("/", 1)[-1].casefold()
    return base.startswith(STUB_PREFIX) and base.endswith(".dem")


def citadel_dir(game_path) -> Path:
    return find_replay_folder(game_path).parent


def stream_cache_dir(game_path) -> Path:
    """``game/citadel/dolly_stream_cache``: beside ``replays``, never inside it."""
    return citadel_dir(game_path) / STREAM_CACHE_DIR


def engine_dll(game_path) -> Path:
    return citadel_dir(game_path).parent / "bin" / "win64" / "engine2.dll"


_WIN_KERNEL32 = None
_WIN_KERNEL32_LOCK = threading.Lock()


def _win_kernel32():
    global _WIN_KERNEL32
    if _WIN_KERNEL32 is not None:
        return _WIN_KERNEL32
    with _WIN_KERNEL32_LOCK:
        if _WIN_KERNEL32 is None:
            import ctypes
            from ctypes import wintypes
            kernel = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
            kernel.OpenProcess.restype = wintypes.HANDLE
            kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
            kernel.WaitForSingleObject.restype = wintypes.DWORD
            kernel.CloseHandle.argtypes = [wintypes.HANDLE]
            _WIN_KERNEL32 = kernel
    return _WIN_KERNEL32


def process_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if os.name == "nt":
        import ctypes
        kernel = _win_kernel32()
        handle = kernel.OpenProcess(0x00100000 | 0x1000, False, pid)  # SYNCHRONIZE | QUERY_LIMITED
        if not handle:
            return ctypes.get_last_error() == 5  # access denied: it exists
        try:
            return kernel.WaitForSingleObject(handle, 0) == 0x102  # WAIT_TIMEOUT
        finally:
            kernel.CloseHandle(handle)
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except OSError:
        return True
    return True


def clean_stale_stubs(directory, *, alive=process_alive) -> list[Path]:
    """Remove stub demos whose game has exited; returns the files removed.

    A stub names its game's pid. One that a running game may still read is kept, and a file
    the game still holds open stays for the next cleanup.
    """
    folder = Path(directory)
    removed = []
    try:
        candidates = list(folder.iterdir())
    except OSError:
        return removed
    for path in candidates:
        match = _STUB_NAME.match(path.name)
        if match is None or not path.is_file() or alive(int(match[1])):
            continue
        try:
            path.unlink()
        except OSError:
            continue
        removed.append(path)
    return removed


def reviewed_engines(profiles_dir=None) -> frozenset:
    """engine2.dll hashes whose profile carries a reviewed ``engine.replay_stream`` block."""
    if profiles_dir is None:
        from .runtime import resource_root
        profiles_dir = resource_root() / "native" / "profiles"
    hashes = set()
    for path in sorted(Path(profiles_dir).glob("*.json")):
        try:
            profile = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        engine = profile.get("engine") if isinstance(profile, dict) else None
        if isinstance(engine, dict) and isinstance(engine.get("replay_stream"), dict):
            digest = engine.get("sha256")
            if isinstance(digest, str) and re.fullmatch(r"[0-9a-f]{64}", digest):
                hashes.add(digest)
    return frozenset(hashes)


_ENGINE_HASHES: dict = {}


def file_sha256(path) -> str:
    path = Path(path)
    info = path.stat()
    key = (str(path), info.st_size, info.st_mtime_ns)
    cached = _ENGINE_HASHES.get(key)
    if cached is None:
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1 << 20), b""):
                digest.update(block)
        cached = _ENGINE_HASHES[key] = digest.hexdigest()
    return cached


def unavailable_reason(game_path, *, helper=None, profiles_dir=None):
    """Why the stream cannot run for this game, or None when it can."""
    if os.name != "nt":
        return "The replay stream requires Windows."
    executable = Path(helper) if helper is not None else helper_path()
    if not executable.is_file():
        return "DollyReplayServer.exe is not installed."
    if not game_path:
        return "The game folder is unknown."
    try:
        engine = engine_dll(game_path)
        digest = file_sha256(engine)
    except OSError:
        return "The game's engine2.dll could not be read."
    if digest not in reviewed_engines(profiles_dir):
        return "This game build has no reviewed replay stream profile."
    return None


def _reached(value, target) -> bool:
    """Whether uint32 counter ``value`` is at or past ``target`` (wrap-safe)."""
    return ((int(value) - int(target)) & 0xffffffff) < 0x80000000


def executed(header, server_tick, demo_tick=None, settle_ticks=0) -> bool:
    """Whether the game client has executed the record with ``server_tick``.

    The demo player claims records several ticks before the client executes them, so a
    claimed seek is not yet on screen. A bridge that does not publish the executed server
    tick (NO_TICK) only offers the claim, which then has to do.

    With ``demo_tick`` (the demo tick the record is framed at) the demo player's own tick
    must also have reached ``demo_tick + settle_ticks``: the executed server tick comes from
    the client's curtime, which can run a tick or two ahead of the records dispatched.
    """
    if server_tick is not None:
        done = header.get("executed_server_tick", NO_TICK)
        if done != NO_TICK and not _reached(done, server_tick):
            return False
    if demo_tick is not None:
        played = header.get("executed_demo_tick", NO_TICK)
        if played != NO_TICK and not _reached(played, (int(demo_tick) + settle_ticks) & 0xffffffff):
            return False
    return True


def split_commands(command: str) -> list[str]:
    """The ``;``-separated pieces of a console command line, outside quotes."""
    pieces, current, quoted = [], [], False
    for char in command:
        if char == '"':
            quoted = not quoted
        if char == ";" and not quoted:
            pieces.append("".join(current).strip())
            current = []
            continue
        current.append(char)
    pieces.append("".join(current).strip())
    return [piece for piece in pieces if piece]


STREAM_COMMANDS = frozenset({"demo_pause", "demo_resume", "demo_togglepause", "demo_gototick",
                             "demo_goto", "demo_info", "demo_pauseatservertick"})


class FastReplay:
    """One stream session: the helper, its stub and the replay clock it owns."""

    def __init__(self, replay, *, game_pid, stub_dir, client_factory=ReplayStreamClient,
                 clock=time.monotonic, sleep=time.sleep, total_ticks=None, fx_names=None):
        self.replay = Path(replay)
        self.game_pid = int(game_pid)
        self.stub_dir = Path(stub_dir)
        self._factory = client_factory
        self._clock = clock
        self._sleep = sleep
        self._known_total = total_ticks
        self.client = None
        self.info: dict = {}
        self.attached_once = False
        self.rate = 1.0
        self.hide_mask = 0
        # The live FX filter sent to the server (set_fx_filter fields) and the
        # effect names file it reads at start.
        self.fx_request = None
        self.fx_names = fx_names
        self.loop = (False, 0, 0)
        # The loop the server was last told (differs from ``loop`` while suspended).
        self._loop_sent = (False, 0, 0)
        self.exporting = False
        self._closed = False
        self._scrub_lock = threading.Condition()
        self._scrub_target = None
        self._scrub_thread = None
        self._scrub_error = None
        # The game's demo player: the real console pause/resume and whether it is paused.
        # The player lock orders them against the server's own pause state.
        self._pause_player = None
        self._resume_player = None
        self._player_lock = threading.RLock()
        self._player_paused = False
        self._scrub_resumed = False
        self._scrub_seq = None
        self._scrub_server_tick = None
        self._scrub_demo_tick = None

    # Lifecycle -----------------------------------------------------------------------

    def start(self) -> Path:
        """Index the replay and write the stub; returns the stub path for ``playdemo``."""
        self.stub_dir.mkdir(parents=True, exist_ok=True)
        clean_stale_stubs(self.stub_dir)
        extra = {"fx_names": self.fx_names} if self.fx_names else {}
        client = self._factory(self.replay, owner_pid=self.game_pid, stub_dir=self.stub_dir,
                               idle_seconds=STUB_IDLE_SECONDS, **extra)
        self.client = client
        try:
            self.info = dict(client.start())
        except ReplayStreamError as exc:
            self.client = None
            raise FastReplayError(str(exc)) from exc
        stub = client.stub
        if stub is None or Path(stub).parent.resolve() != self.stub_dir.resolve():
            self.close()
            raise FastReplayError("The replay stream wrote its stub outside the stream cache.")
        if any(c in str(stub) for c in '\r\n\x00";+'):
            self.close()
            raise FastReplayError("The stream cache path contains console separators.")
        return Path(stub)

    @property
    def stub(self):
        return self.client.stub if self.client is not None else None

    @property
    def running(self) -> bool:
        return self.client is not None and not self._closed and bool(self.client.running)

    def header(self) -> dict | None:
        if self.client is None or self._closed:
            return None
        try:
            return self.client.ring.header()
        except (ReplayStreamError, OSError, ValueError):
            return None

    @property
    def attached(self) -> bool:
        header = self.header()
        return bool(header and "stream_attached" in header["flags"] and self.running)

    def matches(self, name) -> bool:
        """Whether a demo name the game reports is this session's replay or its stub."""
        if same_replay_name(self.replay, name):
            return True
        stub = self.stub
        return stub is not None and same_replay_name(stub, name)

    @property
    def total_ticks(self) -> int | None:
        if self._known_total:
            return int(self._known_total)
        header = self.header()
        if header and header.get("total_ticks"):
            return int(header["total_ticks"])
        ticks = self.info.get("ticks")
        return int(ticks) if isinstance(ticks, int) else None

    def close(self) -> None:
        """Stop scrubbing and export, stop the helper, and remove its stub."""
        if self._closed:
            return
        with self._scrub_lock:
            self._closed = True
            self._scrub_target = None
            scrub_thread = self._scrub_thread
            self._scrub_thread = None
            self._scrub_lock.notify_all()
        if scrub_thread is not None and scrub_thread is not threading.current_thread():
            scrub_thread.join(timeout=1.0)
        client, self.client = self.client, None
        if client is None:
            return
        if self.exporting:
            try:
                client.set_export(False)
            except (ReplayStreamError, OSError, ValueError):
                pass
            self.exporting = False
        try:
            client.close()
        except Exception:  # noqa: BLE001 - teardown keeps going
            LOG.warning("Fast Replay Engine helper did not close cleanly", exc_info=True)
        clean_stale_stubs(self.stub_dir)

    def _require(self):
        if self.client is None or self._closed:
            raise FastReplayError("The Fast Replay Engine is not running.")
        return self.client

    def _call(self, name, *args, **kwargs):
        try:
            return getattr(self._require(), name)(*args, **kwargs)
        except ReplayStreamError as exc:
            raise FastReplayError(str(exc)) from exc

    # Attach --------------------------------------------------------------------------

    def attach(self, *, pause, resume, cancelled=None, timeout=ATTACH_TIMEOUT) -> dict:
        """Pause the stub, wait for the bridge to swap the stream in, fill the lead, resume.

        ``pause`` and ``resume`` send the real console ``demo_pause`` / ``demo_resume``: the
        bridge only swaps into a paused player, and the player reads the stream only after
        it resumes. Both are kept: later pauses and resumes drive the same demo player.
        """
        self._require()
        self._pause_player, self._resume_player = pause, resume
        self.pause_player()
        deadline = self._clock() + timeout
        header = None
        while True:
            if cancelled is not None and cancelled():
                raise FastReplayError("Replay loading was cancelled.")
            if not self.running:
                raise FastReplayError("DollyReplayServer.exe exited before the game attached.")
            header = self.header()
            if header and "stream_attached" in header["flags"]:
                break
            gate = header.get("client_gate") if header else None
            if gate in FATAL_GATES:
                raise FastReplayError(f"The game refused the replay stream ({gate}).")
            if self._clock() >= deadline:
                raise FastReplayError("The game did not attach the replay stream in time"
                                      + (f" (last check: {gate})." if gate and gate != "none" else "."))
            self._sleep(0.02)
        self._call("play", 1.0)
        deadline = self._clock() + LEAD_TIMEOUT
        while True:
            status = self._call("status")
            if int(status.get("unread_records", 0)) >= LEAD_RECORDS or status.get("at_end"):
                break
            if self._clock() >= deadline:
                raise FastReplayError("The replay stream did not fill its lead in time.")
            self._sleep(0.005)
        self.resume_player()
        self.attached_once = True
        return header

    # Clock ---------------------------------------------------------------------------

    def current(self) -> dict:
        """The replay position as ``_require_demo`` reports it."""
        header = self.header()
        if not header:
            raise FastReplayError("The replay stream is not running.")
        tick = header["active_replay_tick"]
        if tick == NO_TICK:
            tick = int(self.info.get("start_tick", 0))
        interval = header.get("tick_interval") or self.info.get("tick_interval") or 0
        return {"playing": True, "tick": int(tick), "total_ticks": self.total_ticks,
                "name": self.replay.name, "paused": "paused" in header["flags"],
                "tick_rate": (1.0 / interval) if interval else None}

    @property
    def paused(self) -> bool:
        header = self.header()
        return bool(header and "paused" in header["flags"])

    # Demo player ---------------------------------------------------------------------

    @property
    def player_paused(self) -> bool:
        with self._player_lock:
            return self._player_paused

    @property
    def scrub_resumed(self) -> bool:
        with self._scrub_lock:
            return bool(self._scrub_resumed)

    def pause_player(self) -> None:
        """The real ``demo_pause``: stop the game's clock, particles and cloth."""
        with self._player_lock:
            if self._player_paused:
                return
            if self._pause_player is not None:
                try:
                    self._pause_player()
                except FastReplayError:
                    raise
                except Exception as exc:  # noqa: BLE001 - console failures surface as stream errors
                    raise FastReplayError(f"The replay could not be paused: {exc}") from exc
            self._player_paused = True

    def resume_player(self) -> None:
        """The real ``demo_resume``: let the game read the stream again."""
        with self._player_lock:
            if not self._player_paused:
                return
            if self._resume_player is not None:
                try:
                    self._resume_player()
                except FastReplayError:
                    raise
                except Exception as exc:  # noqa: BLE001 - console failures surface as stream errors
                    raise FastReplayError(f"The replay could not be resumed: {exc}") from exc
            self._player_paused = False

    def _resume_briefly(self) -> bool:
        """Resume a paused player so it reads the record just queued; True if it did."""
        with self._player_lock:
            if not self._player_paused:
                return False
            self.resume_player()
            return True

    def _repause(self) -> None:
        """Pause the player again unless the session was played meanwhile."""
        with self._player_lock:
            if self._player_paused or not self.paused:
                return
            try:
                self.pause_player()
            except FastReplayError as exc:
                LOG.warning("Fast Replay Engine could not pause the replay again: %s", exc)

    # Controls ------------------------------------------------------------------------

    def pause(self) -> dict:
        """Pause the player, then the server, which keeps idle keepalives queued."""
        with self._player_lock:
            with self._scrub_lock:
                self._scrub_resumed = False
                self._scrub_lock.notify_all()
            self.pause_player()
            return self._call("pause")

    def play(self, rate=None, *, steps=0) -> dict:
        """Play the server, which queues its lead before replying, then resume the player.

        ``steps`` queues that many lock-step export ticks before the player resumes.
        """
        if rate is not None:
            self.rate = float(rate)
        with self._player_lock:
            with self._scrub_lock:
                self._scrub_resumed = False
                self._scrub_lock.notify_all()
            reply = self._call("play", self.rate)
            remaining = int(steps)
            while remaining > 0:
                chunk = min(remaining, STEP_CHUNK)
                self._call("step", chunk)
                remaining -= chunk
            self.resume_player()
            return reply

    def set_observed_player_paused(self, paused: bool) -> None:
        """Align cached ``_player_paused`` with the engine's live ``CDemoPlayer::IsPaused()``."""
        with self._player_lock:
            self._player_paused = bool(paused)

    def sync_external_pause(self, paused: bool) -> dict | None:
        """Adopt a pause/resume that Deadlock's console already applied to engine2.

        Updates ``_player_paused`` without re-sending ``demo_pause`` / ``demo_resume``
        to the console and switches ``DollyReplayServer`` to match so the stream ring
        never stalls after a console ``demo_resume``.
        """
        paused = bool(paused)
        with self._player_lock:
            with self._scrub_lock:
                self._scrub_resumed = False
                self._scrub_lock.notify_all()
            self._player_paused = paused
            if paused:
                if self.paused:
                    return None
                return self._call("pause")
            if not self.paused:
                return None
            return self._call("play", self.rate)

    def step(self, count=1, *, wait=True, timeout=SEEK_TIMEOUT) -> int:
        """Play ``count`` ticks forward while paused; a backward step is a seek.

        With ``wait`` it returns once the game has read the last stepped tick (or the
        replay ended), so the caller sees the tick the viewport shows.
        """
        count = int(count)
        start = self.current()["tick"]
        if count < 0:
            return self.seek(max(0, start + count), wait=wait, timeout=timeout)
        remaining = count
        reply = None
        while remaining > 0:
            chunk = min(remaining, STEP_CHUNK)
            reply = self._call("step", chunk)
            remaining -= chunk
        target = start + count
        if count == 0:
            return target
        status = reply.get("status") if isinstance(reply, dict) else None
        produced = status.get("produced_server_tick") if isinstance(status, dict) else None
        # A paused player reads the stepped ticks only while resumed, so it always waits.
        resumed = self._resume_briefly()
        if not wait and not resumed:
            return target
        try:
            deadline = self._clock() + timeout
            read = None
            server_tick = None
            while True:
                header = self.header()
                if header:
                    tick = header["active_replay_tick"]
                    if read is None and tick != NO_TICK \
                            and (tick >= target or "at_end" in header["flags"]):
                        read = int(tick)
                        server_tick = self._step_server_tick(header, produced)
                    if read is not None and executed(header, server_tick):
                        return read
                if not self.running:
                    raise FastReplayError("DollyReplayServer.exe exited during a step.")
                if self._clock() >= deadline:
                    if read is not None:
                        LOG.warning("Fast Replay Engine: the game read the stepped ticks but "
                                    "did not confirm executing them in time")
                        return read
                    raise FastReplayError("The game did not read the stepped ticks in time.")
                self._sleep(0.002)
        finally:
            if resumed:
                self._repause()

    @staticmethod
    def _step_server_tick(header, produced):
        """The server tick whose execution shows the last stepped tick.

        Once the last stepped tick is claimed, the handed server tick is at or past its
        record; the server's produced tick also counts the idle keepalives queued behind
        the steps. The earlier of the two is still at or past the last step.
        """
        found = [int(t) for t in (header.get("handed_server_tick"), produced)
                 if t is not None and t != NO_TICK]
        if not found:
            return None
        best = found[0]
        for t in found[1:]:
            if not _reached(t, best):
                best = t
        return best

    def _send_seek(self, tick, full=False):
        """Send a seek; returns (replay tick, seek seq or None, server tick or None, demo tick
        or None, pending)."""
        total = self.total_ticks
        tick = max(0, int(tick))
        if total:
            tick = min(tick, max(0, total - 1))
        reply = self._call("seek", tick, snap=True, full=full)
        seek = reply.get("seek") or {}
        return (int(seek.get("replay_tick", tick)), seek.get("seq"), seek.get("server_tick"),
                seek.get("demo_tick"), bool(reply.get("pending")))

    def _wait_seek(self, seq, timeout, what="seek", server_tick=None, demo_tick=None,
                   settle_ticks=0) -> None:
        """Wait until the game has read the seek record with ``seq`` and, when the bridge
        publishes it, executed its ``server_tick`` and played ``settle_ticks`` demo ticks past
        its ``demo_tick``: the demo player claims records ahead of the client, so a claimed
        seek is not on screen yet."""
        deadline = self._clock() + timeout
        read = False
        while True:
            header = self.header()
            if header and (seq is None or _reached(header["active_seek_seq"], seq)) \
                    and header["active_replay_tick"] != NO_TICK:
                read = True
                if executed(header, server_tick, demo_tick, settle_ticks):
                    return
            if not self.running:
                raise FastReplayError(f"DollyReplayServer.exe exited during a {what}.")
            if self._clock() >= deadline:
                if read:
                    LOG.warning("Fast Replay Engine: the game read the %s but did not confirm "
                                "executing it in time", what)
                    return
                raise FastReplayError(f"The game did not read the {what} in time.")
            self._sleep(0.002)

    def _read_paused(self, seq, timeout, what, server_tick=None, demo_tick=None) -> None:
        """While paused, resume the player until it executes record ``seq`` and plays
        PAUSED_SETTLE_TICKS past it, then pause it."""
        if not self._resume_briefly():
            return
        try:
            self._wait_seek(seq, timeout, what, server_tick, demo_tick, PAUSED_SETTLE_TICKS)
        finally:
            self._repause()

    def seek(self, tick, *, wait=True, timeout=SEEK_TIMEOUT, full=False) -> int:
        """Seek the stream; with ``wait`` return once the game reads the seek record.

        While paused the server queues the seek record and idle keepalives behind it; the
        player is resumed until it reads the seek, then paused again.
        """
        actual, seq, server_tick, demo_tick, pending = self._send_seek(tick, full)
        if pending or not wait:
            return actual
        if self.player_paused:
            self._read_paused(seq, timeout, "seek", server_tick, demo_tick)
        else:
            self._wait_seek(seq, timeout, server_tick=server_tick, demo_tick=demo_tick)
        return actual

    def scrub(self, tick) -> None:
        """Seek to the newest requested tick; requests made while one is sent are merged.

        A paused player is resumed for the drag so every target streams in, and paused
        again once the drag settles, unless the replay was played meanwhile.
        """
        with self._scrub_lock:
            if self._closed:
                raise FastReplayError("The Fast Replay Engine is not running.")
            self._scrub_target = int(tick)
            if self._scrub_thread is None or not self._scrub_thread.is_alive():
                self._scrub_thread = threading.Thread(target=self._scrub_worker, daemon=True,
                                                      name="DollyFastReplayScrub")
                self._scrub_thread.start()
            self._scrub_lock.notify_all()

    def _scrub_worker(self) -> None:
        while True:
            settle = False
            with self._scrub_lock:
                while self._scrub_target is None and not self._closed:
                    if self._scrub_resumed:
                        if not self._scrub_lock.wait(timeout=SCRUB_SETTLE_SECONDS):
                            settle = True
                            break
                    elif not self._scrub_lock.wait(timeout=2.0):
                        self._scrub_thread = None
                        return
                if self._closed:
                    return
                target, self._scrub_target = self._scrub_target, None
            if settle:
                self._settle_scrub_player()
                continue
            try:
                _actual, seq, server_tick, demo_tick, pending = self._send_seek(target)
                if not pending:
                    resumed = self._resume_briefly()
                    with self._scrub_lock:
                        self._scrub_seq = seq
                        self._scrub_server_tick = server_tick
                        self._scrub_demo_tick = demo_tick
                        if resumed:
                            self._scrub_resumed = True
                self._scrub_error = None
            except FastReplayError as exc:
                self._scrub_error = str(exc)
                LOG.warning("Fast Replay Engine scrub failed: %s", exc)

    def _settle_scrub_player(self) -> None:
        """The drag went quiet: once the last target is read, pause the player again."""
        with self._scrub_lock:
            seq = self._scrub_seq
            server_tick = self._scrub_server_tick
            demo_tick = self._scrub_demo_tick
        deadline = self._clock() + SEEK_TIMEOUT
        while True:
            with self._scrub_lock:
                if self._scrub_target is not None or self._closed or not self._scrub_resumed:
                    return  # a newer target arrived or another control took over
            header = self.header()
            if (header is None or not self.running or seq is None
                    or (_reached(header["active_seek_seq"], seq)
                        and executed(header, server_tick, demo_tick, PAUSED_SETTLE_TICKS))
                    or self._clock() >= deadline):
                break
            self._sleep(0.002)
        with self._player_lock:
            with self._scrub_lock:
                if self._scrub_target is not None or self._closed or not self._scrub_resumed:
                    return
                self._scrub_resumed = False
            self._repause()

    def settle_scrub(self, timeout=SEEK_TIMEOUT, *, paused=False) -> None:
        """Wait until queued scrubs are sent (for a caller that reads the result).

        With ``paused`` it also waits for a paused drag to pause the player again.
        """
        deadline = self._clock() + timeout
        while True:
            with self._scrub_lock:
                idle = self._scrub_target is None and not (paused and self._scrub_resumed)
            if idle or self._clock() >= deadline:
                return
            self._sleep(0.005)

    def set_loop(self, enabled, in_tick=0, out_tick=0) -> dict:
        in_tick, out_tick = int(in_tick), int(out_tick)
        if enabled and not 0 <= in_tick < out_tick:
            raise FastReplayError("Choose a loop In tick before its Out tick.")
        total = self.total_ticks
        if enabled and total and out_tick > total:
            raise FastReplayError(f"The loop Out tick must be at most {total}.")
        reply = self._call("set_loop", in_tick, out_tick, bool(enabled))
        self.loop = (bool(enabled), in_tick, out_tick)
        self._loop_sent = self.loop
        return reply

    def suspend_loop(self) -> None:
        """Turn the server loop off for a take; ``self.loop`` (what the user set)
        is kept so ``resume_loop`` restores it."""
        enabled, in_tick, out_tick = self.loop
        if not enabled or getattr(self, "_loop_sent", self.loop)[0] is False:
            return
        self._call("set_loop", in_tick, out_tick, False)
        self._loop_sent = (False, in_tick, out_tick)

    def resume_loop(self) -> None:
        """Re-send ``self.loop`` after ``suspend_loop``."""
        if getattr(self, "_loop_sent", self.loop) == self.loop:
            return
        enabled, in_tick, out_tick = self.loop
        self._call("set_loop", in_tick, out_tick, bool(enabled))
        self._loop_sent = self.loop

    def set_filter(self, mask) -> dict:
        mask = int(mask)
        if mask & ~FILTER_MASK:
            raise FastReplayError("Unknown entity filter.")
        reply = self._call("set_filter", mask)
        self.hide_mask = mask
        seek = reply.get("seek") if isinstance(reply, dict) else None
        if seek and self.player_paused:
            # The filter record is read on the player's next tick.
            self._read_paused(seek.get("seq"), SEEK_TIMEOUT, "filter", seek.get("server_tick"),
                              seek.get("demo_tick"))
        return reply

    def set_fx_filter(self, hide_all=False, hidden=(), solo=0) -> dict:
        """Withhold particle systems live (``fx_filter.FxFilter.server_request``)."""
        request = {"hide_all": bool(hide_all), "hidden": sorted(int(h) for h in hidden),
                   "solo": int(solo)}
        reply = self._call("set_fx_filter", **request)
        self.fx_request = request
        seek = reply.get("seek") if isinstance(reply, dict) else None
        if seek and self.player_paused:
            # The filter record is read on the player's next tick.
            self._read_paused(seek.get("seq"), SEEK_TIMEOUT, "FX filter", seek.get("server_tick"),
                              seek.get("demo_tick"))
        return reply

    def fx_list(self) -> dict:
        """The particle systems showing around the handed tick (``fx_list``)."""
        return self._call("fx_list")

    def begin_export(self, ticks) -> None:
        """Lock-step export: the server only produces the ticks the shot steps through.
        The loop is suspended first: an export crosses Out linearly."""
        self.suspend_loop()
        try:
            self._call("set_export", True)
        except BaseException:
            try:
                self.resume_loop()
            except Exception:
                pass
            raise
        self.exporting = True
        self._export_ticks = max(1, int(ticks))

    def end_export(self) -> None:
        if not self.exporting:
            return
        self.exporting = False
        self._call("set_export", False)
        self.resume_loop()

    # Console shim --------------------------------------------------------------------

    @staticmethod
    def handles(piece: str) -> bool:
        parts = piece.split()
        return bool(parts) and parts[0].casefold() in STREAM_COMMANDS

    def run(self, piece: str) -> str:
        """Carry out one demo console command on the stream; returns console-like output."""
        parts = piece.split()
        name, args = parts[0].casefold(), parts[1:]
        if name == "demo_pause":
            self.pause()
            return ""
        if name == "demo_resume":
            self._resume()
            return ""
        if name == "demo_togglepause":
            if self.paused:
                self._resume()
            else:
                self.pause()
            return ""
        if name in ("demo_gototick", "demo_goto") and args:
            try:
                target = int(args[0])
            except ValueError:
                raise FastReplayError(f"{name}: expected a tick") from None
            if len(args) > 1 and args[1] not in ("0", "false"):
                target += self.current()["tick"]
            self.seek(target)
            if len(args) > 2 and args[2] not in ("0", "false"):
                self.pause()
            return ""
        current = self.current()
        if name == "demo_goto":
            total = current["total_ticks"] or current["tick"]
            interval = 1.0 / current["tick_rate"] if current["tick_rate"] else 0.0
            minutes = total * interval / 60.0
            return (f"Currently playing {current['tick']} of {max(total, current['tick'])} ticks. "
                    f"Minutes:{minutes:.2f} File:{current['name']}\n")
        if name == "demo_info":
            return f"Playing back demo: '{current['name']}' at tick {current['tick']}\n"
        if name == "demo_pauseatservertick":
            # It counts stream server ticks; a streamed replay needs no settling run.
            return ""
        raise FastReplayError(f"{name} is not a replay stream command.")

    def _resume(self) -> None:
        steps = 0
        if self.exporting:
            steps, self._export_ticks = self._export_ticks, 0
        self.play(steps=steps)
