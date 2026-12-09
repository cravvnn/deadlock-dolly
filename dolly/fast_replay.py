"""Fast Replay Engine (beta): Dolly's live replay stream session for one opened replay.

With the setting on, opening a replay starts ``DollyReplayServer.exe`` on the real ``.dem``,
plays the small stub demo it writes, and lets the bridge swap the stream in once the stub is
paused. From then on the replay clock is the server's: seeks, steps, pause, loop, entity
filters and lock-step export go to the server instead of ``demo_gototick``.

The demo player keeps running the whole time. Pausing pauses the server, which sends
lightweight idle keepalive ticks (``net_Tick`` + empty entity delta) so ``CDemoPlayer``'s
lookahead stays fed and entities hold still while a scrub or step is read on the next tick.
The bridge reports the stream's pause state and the real replay's tick and name.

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
_STUB_NAME = re.compile(r"^dolly_stream_(\d+)_(\d+)\.dem$", re.IGNORECASE)

# Live entity filters shown in the replay controls: (key, server class mask, label).
FILTERS = (("troopers", HIDE_TROOPERS, "Troopers"),
           ("neutrals", HIDE_NEUTRALS, "Neutrals"),
           ("soul_orbs", HIDE_SOUL_ORBS, "Soul orbs"))
FILTER_MASK = HIDE_TROOPERS | HIDE_NEUTRALS | HIDE_SOUL_ORBS

ATTACH_TIMEOUT = 20.0
LEAD_RECORDS = 4
LEAD_TIMEOUT = 5.0
SEEK_TIMEOUT = 3.0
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


def process_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        kernel.OpenProcess.restype = wintypes.HANDLE
        kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        kernel.WaitForSingleObject.restype = wintypes.DWORD
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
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
        return "The Fast Replay Engine needs Windows."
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
        return "This game build has no reviewed Fast Replay Engine profile."
    return None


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
                 clock=time.monotonic, sleep=time.sleep, total_ticks=None):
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
        self.loop = (False, 0, 0)
        self.exporting = False
        self._closed = False
        self._scrub_lock = threading.Condition()
        self._scrub_target = None
        self._scrub_thread = None
        self._scrub_error = None

    # Lifecycle -----------------------------------------------------------------------

    def start(self) -> Path:
        """Index the replay and write the stub; returns the stub path for ``playdemo``."""
        self.stub_dir.mkdir(parents=True, exist_ok=True)
        clean_stale_stubs(self.stub_dir)
        client = self._factory(self.replay, owner_pid=self.game_pid, stub_dir=self.stub_dir,
                               idle_seconds=STUB_IDLE_SECONDS)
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
            self._scrub_lock.notify_all()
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
        it resumes.
        """
        self._require()
        pause()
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
        resume()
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

    # Controls ------------------------------------------------------------------------

    def pause(self) -> dict:
        return self._call("pause")

    def play(self, rate=None) -> dict:
        if rate is not None:
            self.rate = float(rate)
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
        while remaining > 0:
            chunk = min(remaining, STEP_CHUNK)
            self._call("step", chunk)
            remaining -= chunk
        target = start + count
        if not wait or count == 0:
            return target
        deadline = self._clock() + timeout
        while True:
            header = self.header()
            if header:
                tick = header["active_replay_tick"]
                if tick != NO_TICK and (tick >= target or "at_end" in header["flags"]):
                    return int(tick)
            if not self.running:
                raise FastReplayError("DollyReplayServer.exe exited during a step.")
            if self._clock() >= deadline:
                raise FastReplayError("The game did not read the stepped ticks in time.")
            self._sleep(0.002)

    def seek(self, tick, *, wait=True, timeout=SEEK_TIMEOUT, full=False) -> int:
        """Seek the stream; with ``wait`` return once the game reads the seek record."""
        total = self.total_ticks
        tick = max(0, int(tick))
        if total:
            tick = min(tick, max(0, total - 1))
        reply = self._call("seek", tick, snap=True, full=full)
        seek = reply.get("seek") or {}
        actual = int(seek.get("replay_tick", tick))
        if reply.get("pending") or not wait:
            return actual
        seq = seek.get("seq")
        deadline = self._clock() + timeout
        while True:
            header = self.header()
            if header and (seq is None or header["active_seek_seq"] == seq) \
                    and header["active_replay_tick"] != NO_TICK:
                return actual
            if not self.running:
                raise FastReplayError("DollyReplayServer.exe exited during a seek.")
            if self._clock() >= deadline:
                raise FastReplayError("The game did not read the seek in time.")
            self._sleep(0.002)

    def scrub(self, tick) -> None:
        """Seek to the newest requested tick; requests made while one is sent are merged."""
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
            with self._scrub_lock:
                while self._scrub_target is None and not self._closed:
                    if not self._scrub_lock.wait(timeout=2.0):
                        self._scrub_thread = None
                        return
                if self._closed:
                    return
                target, self._scrub_target = self._scrub_target, None
            try:
                self.seek(target, wait=False)
                self._scrub_error = None
            except FastReplayError as exc:
                self._scrub_error = str(exc)
                LOG.warning("Fast Replay Engine scrub failed: %s", exc)

    def settle_scrub(self, timeout=SEEK_TIMEOUT) -> None:
        """Wait until queued scrubs are sent (for a caller that reads the result)."""
        deadline = self._clock() + timeout
        while True:
            with self._scrub_lock:
                idle = self._scrub_target is None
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
        return reply

    def set_filter(self, mask) -> dict:
        mask = int(mask)
        if mask & ~FILTER_MASK:
            raise FastReplayError("Unknown entity filter.")
        reply = self._call("set_filter", mask)
        self.hide_mask = mask
        return reply

    def begin_export(self, ticks) -> None:
        """Lock-step export: the server only produces the ticks the shot steps through."""
        self._call("set_export", True)
        self.exporting = True
        self._export_ticks = max(1, int(ticks))

    def end_export(self) -> None:
        if not self.exporting:
            return
        self.exporting = False
        self._call("set_export", False)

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
        self.play()
        if self.exporting:
            remaining, self._export_ticks = self._export_ticks, 0
            while remaining > 0:
                chunk = min(remaining, STEP_CHUNK)
                self._call("step", chunk)
                remaining -= chunk
