"""E2E chaos tests for Fast Replay IPC crash recovery and scoped session cleanup.

Exercises the real DollyReplayServer.exe binary under forceful termination mid-playback
(without requiring a full 300 MB Deadlock replay by synthesizing a valid PBDEMS2 demo),
plus scoped gameinfo.gi restoration and per-PID movie-audio marker cleanup in
dolly.session_cleanup.
"""
from __future__ import annotations

import ctypes
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from dolly import fast_replay as fr
from dolly import game_processes, gameinfo_transaction, launcher, session_cleanup
from dolly import replay_stream as rs
from dolly.game_installation import validate_game

ROOT = Path(__file__).resolve().parents[1]

# Minimal PBDEMS2 command / message ids matching native/replay_server/internal/demofile.
_DEM_STOP = 0
_DEM_FILE_HEADER = 1
_DEM_FILE_INFO = 2
_DEM_SYNC_TICK = 3
_DEM_SEND_TABLES = 4
_DEM_CLASS_INFO = 5
_DEM_PACKET = 7
_DEM_SIGNON_PACKET = 8
_DEM_SPAWN_GROUPS = 16
_SIGNON_TICK = 0xFFFFFFFF

_NET_TICK = 4
_SVC_SERVER_INFO = 40
_SVC_PACKET_ENTITIES = 55

_SAMPLE_GAMEINFO = (
    b'"GameInfo"\r\n'
    b'{\r\n'
    b'  game "Deadlock"\r\n'
    b'  FileSystem\r\n'
    b'  {\r\n'
    b'    SearchPaths\r\n'
    b'    {\r\n'
    b'      Game "citadel"\r\n'
    b'      Game "core"\r\n'
    b'    }\r\n'
    b'  }\r\n'
    b'}\r\n'
)


def _varint(value: int) -> bytes:
    out = bytearray()
    value &= 0xFFFFFFFFFFFFFFFF
    while value >= 0x80:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    out.append(value)
    return bytes(out)


def _pb_varint(field: int, value: int) -> bytes:
    return _varint((field << 3) | 0) + _varint(value)


def _pb_bytes(field: int, payload: bytes) -> bytes:
    return _varint((field << 3) | 2) + _varint(len(payload)) + payload


def _pb_float(field: int, value: float) -> bytes:
    return _varint((field << 3) | 5) + struct.pack("<f", value)


class _BitWriter:
    """Minimal little-endian bitstream writer for Source 2 CDemoPacket net messages."""

    def __init__(self) -> None:
        self._val = 0
        self._bits = 0

    def write_bits(self, value: int, nbits: int) -> None:
        mask = (1 << nbits) - 1
        self._val |= (value & mask) << self._bits
        self._bits += nbits

    def write_ubitvar(self, value: int) -> None:
        if value < 16:
            self.write_bits(value, 6)
        elif value < 256:
            self.write_bits((value & 15) | 0x10, 6)
            self.write_bits(value >> 4, 4)
        elif value < 4096:
            self.write_bits((value & 15) | 0x20, 6)
            self.write_bits(value >> 4, 8)
        else:
            self.write_bits((value & 15) | 0x30, 6)
            self.write_bits(value >> 4, 28)

    def write_uvarint32(self, value: int) -> None:
        while value >= 0x80:
            self.write_bits((value & 0x7F) | 0x80, 8)
            value >>= 7
        self.write_bits(value, 8)

    def add_message(self, kind: int, body: bytes) -> None:
        self.write_ubitvar(kind)
        self.write_uvarint32(len(body))
        for b in body:
            self.write_bits(b, 8)

    def to_bytes(self) -> bytes:
        nbytes = (self._bits + 7) // 8
        return self._val.to_bytes(nbytes, "little") if nbytes else b""


def _write_synthetic_demo(path: Path, ticks: int = 128) -> Path:
    """Write a compact valid PBDEMS2 demo that DollyReplayServer.exe can index and stream."""
    # FlattenedSerializer with one empty CWorld serializer so schema init succeeds.
    serializer = _pb_varint(1, 0) + _pb_varint(2, 0)
    flat = _pb_bytes(1, serializer) + _pb_bytes(2, b"CWorld")
    send_tables = _pb_bytes(1, _varint(len(flat)) + flat)

    class_entry = _pb_varint(1, 1) + _pb_bytes(2, b"CWorld")
    class_info = _pb_bytes(1, class_entry)

    # CSVCMsg_ServerInfo: max_classes=16 (field 11), tick_interval=1/64 (field 13).
    server_info = _pb_varint(11, 16) + _pb_float(13, 1.0 / 64.0)
    signon_bits = _BitWriter()
    signon_bits.add_message(_SVC_SERVER_INFO, server_info)
    signon_pkt = _pb_bytes(3, signon_bits.to_bytes())

    file_header = _pb_bytes(1, b"PBDEMS2\x00")

    buf = bytearray(b"PBDEMS2\x00" + b"\x00" * 8)

    def emit(kind: int, tick: int, payload: bytes) -> int:
        offset = len(buf)
        buf.extend(_varint(kind))
        buf.extend(_varint(tick))
        buf.extend(_varint(len(payload)))
        buf.extend(payload)
        return offset

    emit(_DEM_FILE_HEADER, _SIGNON_TICK, file_header)
    emit(_DEM_SEND_TABLES, _SIGNON_TICK, send_tables)
    emit(_DEM_CLASS_INFO, _SIGNON_TICK, class_info)
    emit(_DEM_SIGNON_PACKET, _SIGNON_TICK, signon_pkt)
    emit(_DEM_SYNC_TICK, _SIGNON_TICK, b"")

    base_server_tick = 100
    for t in range(ticks):
        server_tick = base_server_tick + t
        pw = _BitWriter()
        # CNETMsg_Tick: tick (field 1)
        pw.add_message(_NET_TICK, _pb_varint(1, server_tick))
        # CSVCMsg_PacketEntities: max_entries(1)=64, updated_entries(2)=0,
        # legacy_is_delta(3), delta_from(6), server_tick(12)
        pe = _pb_varint(1, 64) + _pb_varint(2, 0) + _pb_varint(12, server_tick)
        if t == 0:
            pe += _pb_varint(3, 0)
        else:
            pe += _pb_varint(3, 1) + _pb_varint(6, server_tick - 1)
        pw.add_message(_SVC_PACKET_ENTITIES, pe)
        emit(_DEM_PACKET, t, _pb_bytes(3, pw.to_bytes()))

    last_tick = ticks - 1
    emit(_DEM_STOP, last_tick, b"")
    sg_off = emit(_DEM_SPAWN_GROUPS, last_tick, b"")
    file_info = _pb_float(1, last_tick / 64.0) + _pb_varint(2, last_tick)
    fi_off = emit(_DEM_FILE_INFO, last_tick, file_info)

    struct.pack_into("<II", buf, 8, fi_off, sg_off)
    path.write_bytes(buf)
    return path


def _find_replay_server() -> Path | None:
    env_override = os.environ.get("DOLLY_REPLAY_SERVER")
    candidates = [
        Path(env_override) if env_override else None,
        ROOT / "native/bin/win64/DollyReplayServer.exe",
        ROOT / "assets/bin/win64/DollyReplayServer.exe",
        ROOT / "bin/win64/DollyReplayServer.exe",
    ]
    for candidate in candidates:
        if candidate is not None and candidate.is_file():
            return candidate
    return None


def _stub_packet_ends(path: Path) -> list[tuple[int, int]]:
    data = path.read_bytes()
    pos, out = 16, []

    def read_uvarint(at: int) -> tuple[int, int]:
        val = shift = 0
        while True:
            b = data[at]
            at += 1
            val |= (b & 0x7F) << shift
            if b < 0x80:
                return val, at
            shift += 7

    while pos < len(data):
        cmd, pos = read_uvarint(pos)
        tick, pos = read_uvarint(pos)
        size, pos = read_uvarint(pos)
        pos += size
        if (cmd & ~64) == _DEM_PACKET:
            out.append((pos, tick))
    return out


def _claim_one(ring: rs.RingView) -> tuple[int, int] | None:
    read = ring.field("read_pos")
    write = ring.field("write_pos")
    if read == write:
        return None
    env = rs.ENVELOPE.unpack(ring.read(read, rs.ENVELOPE.size))
    total, server_tick, replay_tick, time_bits, seq, _flags = env
    ring.store_u64("read_pos", read + ((total + 7) & ~7))
    ring.store_u32("handed_server_tick", server_tick)
    ring.store_u32("active_replay_tick", replay_tick)
    ring.store_u32("active_replay_time_bits", time_bits)
    ring.store_u32("active_seek_seq", seq)
    return server_tick, replay_tick


def _sim_attach(fast: fr.FastReplay) -> None:
    stub = fast.stub
    assert stub is not None
    ends = _stub_packet_ends(stub)
    assert len(ends) >= 5
    swap_end, swap_tick = ends[min(5, len(ends) - 1)]
    ring = fast.client.ring
    ring.store_u64("attach_stub_offset", swap_end)
    ring.store_u32("attach_demo_tick", swap_tick)
    ring.store_u32("state_flags", ring.field("state_flags") | rs.FLAGS["stream_attached"])


@unittest.skipUnless(os.name == "nt", "Windows named pipes and shared memory")
class FastReplayChaosE2ETests(unittest.TestCase):
    """Force-kill chaos tests against the real DollyReplayServer.exe binary."""

    def setUp(self) -> None:
        self.helper = _find_replay_server()
        if self.helper is None:
            self.skipTest(
                "DollyReplayServer.exe not built in native/bin/win64, assets/bin/win64, or bin/win64"
            )
        self.temp = tempfile.TemporaryDirectory(prefix="dolly-chaos-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.demo = _write_synthetic_demo(self.root / "synthetic_chaos.dem", ticks=160)
        self.cache = self.root / "dolly_stream_cache"

    def _new_fast_replay(self) -> fr.FastReplay:
        helper = self.helper

        def factory(replay, **kwargs):
            return rs.ReplayStreamClient(
                replay,
                helper=helper,
                idle_seconds=4.0,
                ready_timeout=20.0,
                request_timeout=5.0,
                **{k: v for k, v in kwargs.items() if k != "idle_seconds"},
            )

        return fr.FastReplay(
            self.demo,
            game_pid=os.getpid(),
            stub_dir=self.cache,
            client_factory=factory,
        )

    def test_kill_server_mid_unpaused_playback_detects_death_cleans_up_and_restarts(self) -> None:
        fast = self._new_fast_replay()
        self.addCleanup(fast.close)
        stub = fast.start()
        self.assertTrue(stub.is_file())
        shm_name = fast.info["shm"]

        # Simulate engine pausing and swapping the stream buffer in, then starting unpaused playback.
        _sim_attach(fast)
        fast.attach(pause=lambda: None, resume=lambda: None, timeout=10.0)
        self.assertTrue(fast.running)
        self.assertTrue(fast.attached)
        self.assertFalse(fast.paused)

        # Drain a couple of live records so playback is actively streaming.
        ring = fast.client.ring
        claimed = []
        deadline = time.monotonic() + 5.0
        while len(claimed) < 3 and time.monotonic() < deadline:
            item = _claim_one(ring)
            if item is not None:
                claimed.append(item)
            else:
                time.sleep(0.005)
        self.assertGreaterEqual(len(claimed), 3)

        # Forcefully kill DollyReplayServer.exe mid-unpaused-playback (TerminateProcess).
        proc = fast.client.process
        self.assertIsNotNone(proc)
        proc.kill()
        proc.wait(timeout=5.0)

        # Client and SHM status must immediately detect server death without hanging.
        self.assertFalse(fast.running)
        self.assertFalse(fast.attached)

        started = time.monotonic()
        with self.assertRaises((fr.FastReplayError, rs.ReplayStreamError, OSError)):
            fast.pause()
        self.assertLess(time.monotonic() - started, 2.0)

        started = time.monotonic()
        with self.assertRaises((fr.FastReplayError, rs.ReplayStreamError, OSError)):
            fast.seek(20, wait=True, timeout=5.0)
        self.assertLess(time.monotonic() - started, 2.0)

        # Closing releases RingView/pipe handles, deletes the stub, and frees the SHM object.
        started = time.monotonic()
        fast.close()
        self.assertLess(time.monotonic() - started, 2.0)
        self.assertFalse(stub.exists())
        with self.assertRaises(rs.ReplayStreamError):
            rs.RingView(shm_name)

        # Clean restart/fallback for the same game PID succeeds right away.
        restarted = self._new_fast_replay()
        self.addCleanup(restarted.close)
        stub2 = restarted.start()
        self.assertTrue(stub2.is_file())
        _sim_attach(restarted)
        restarted.attach(pause=lambda: None, resume=lambda: None, timeout=10.0)
        self.assertTrue(restarted.running and restarted.attached)
        restarted.close()
        self.assertFalse(stub2.exists())

    def test_kill_server_during_active_wait_seek_aborts_promptly(self) -> None:
        fast = self._new_fast_replay()
        self.addCleanup(fast.close)
        fast.start()
        _sim_attach(fast)
        fast.attach(pause=lambda: None, resume=lambda: None, timeout=10.0)

        # Start a waiting seek while the simulated game stops consuming records, then kill server.
        errors: list[BaseException] = []
        done = threading.Event()

        def do_seek() -> None:
            try:
                fast.seek(80, wait=True, timeout=10.0)
            except BaseException as exc:  # noqa: BLE001 - test captures exact failure
                errors.append(exc)
            finally:
                done.set()

        t = threading.Thread(target=do_seek, daemon=True)
        started = time.monotonic()
        t.start()
        time.sleep(0.05)
        fast.client.process.kill()
        fast.client.process.wait(timeout=5.0)
        self.assertTrue(done.wait(timeout=3.0), "waiting seek hung after server TerminateProcess")
        self.assertLess(time.monotonic() - started, 3.0)
        self.assertTrue(errors)
        self.assertIsInstance(errors[0], (fr.FastReplayError, rs.ReplayStreamError, OSError))
        fast.close()


class SessionCleanupHardeningTests(unittest.TestCase):
    """Scoped gameinfo.gi restoration and stale movie-audio marker cleanup tests."""

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="dolly-cleanup-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.game_root = self.root / "Deadlock"
        (self.game_root / "game/bin/win64").mkdir(parents=True)
        (self.game_root / "game/bin/win64/deadlock.exe").write_bytes(b"MZ")
        (self.game_root / "game/citadel/bin/win64").mkdir(parents=True)
        (self.game_root / "game/citadel/bin/win64/server.dll").write_bytes(b"MZ")
        self.gameinfo = self.game_root / "game/citadel/gameinfo.gi"
        self.gameinfo.write_bytes(_SAMPLE_GAMEINFO)
        self.paths = validate_game(self.game_root)
        self.logs = self.root / "logs"
        self.logs.mkdir()

    def _make_session(self, name: str, *, pid: int, write_to_gameinfo: bool = True):
        session_dir = self.logs / name
        session_dir.mkdir(parents=True)
        overlay = self.paths.game_dir / f"citadel_dolly_{name}"
        overlay.mkdir()
        dll = overlay / "cvar_unlocker/bin/win64/server.dll"
        dll.parent.mkdir(parents=True)
        dll.write_bytes(b"generated-dll")

        backup = session_dir / "original.gameinfo.gi"
        backup.write_bytes(_SAMPLE_GAMEINFO)
        patched_text = launcher.make_gameinfo(
            _SAMPLE_GAMEINFO.decode("utf-8"), overlay.name, isolated_settings=True
        )
        patched = patched_text.encode("utf-8")
        if write_to_gameinfo:
            self.paths.gameinfo.write_bytes(patched)

        orig_sha = hashlib.sha256(_SAMPLE_GAMEINFO).hexdigest()
        patched_sha = hashlib.sha256(patched).hexdigest()
        marker = {
            "owner": "Deadlock Dolly",
            "session_dir": str(session_dir),
            "original_gameinfo": str(self.paths.gameinfo),
            "original_sha256": orig_sha,
        }
        (overlay / ".dolly-session.json").write_text(json.dumps(marker, indent=2), encoding="utf-8")
        record = {
            **marker,
            "overlay_dir": str(overlay),
            "backup_name": backup.name,
            "patched_sha256": patched_sha,
            "config_state": "mounted",
            "pid": pid,
        }
        gameinfo_transaction.save_record(session_dir, record)
        return session_dir, overlay, patched

    def _exited_handle(self) -> int:
        # Spawn a trivial process that exits immediately and duplicate its handle for wait_and_cleanup.
        proc = subprocess.Popen([sys.executable, "-c", "pass"])
        proc.wait(timeout=10)
        api = ctypes.WinDLL("kernel32", use_last_error=True)
        api.GetCurrentProcess.restype = ctypes.c_void_p
        api.DuplicateHandle.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint, ctypes.c_int, ctypes.c_uint,
        ]
        api.DuplicateHandle.restype = ctypes.c_int
        dup = ctypes.c_void_p()
        own = api.GetCurrentProcess()
        ok = api.DuplicateHandle(
            own, int(proc._handle), own, ctypes.byref(dup), 0x00100000 | 0x1000, False, 0
        )
        self.assertTrue(ok)
        return int(dup.value)

    @unittest.skipUnless(sys.platform == "win32", "wait_and_cleanup requires Windows handles")
    def test_wait_and_cleanup_restores_own_gameinfo_when_other_deadlock_running(self) -> None:
        session, overlay, _patched = self._make_session("exited_own", pid=51001)
        other_game = game_processes.GameProcess(52002, "deadlock.exe", None, 1, None)
        handle = self._exited_handle()
        with patch.object(game_processes, "running_processes", return_value={"deadlock.exe"}), \
             patch.object(game_processes, "running_game_processes", return_value=[other_game]):
            rc = session_cleanup.wait_and_cleanup(session, handle, 0)
        self.assertEqual(rc, 0)
        self.assertEqual(self.paths.gameinfo.read_bytes(), _SAMPLE_GAMEINFO)
        self.assertEqual(gameinfo_transaction.load_record(session)["config_state"], "restored")
        self.assertFalse(overlay.exists())

    @unittest.skipUnless(sys.platform == "win32", "wait_and_cleanup requires Windows handles")
    def test_wait_and_cleanup_restores_gameinfo_even_when_overlay_locked(self) -> None:
        session, overlay, _patched = self._make_session("locked_overlay", pid=51003)
        other_game = game_processes.GameProcess(52004, "deadlock.exe", None, 1, None)
        handle = self._exited_handle()
        with patch.object(game_processes, "running_processes", return_value={"deadlock.exe"}), \
             patch.object(game_processes, "running_game_processes", return_value=[other_game]), \
             patch.object(session_cleanup, "remove_overlay", side_effect=PermissionError("locked")):
            rc = session_cleanup.wait_and_cleanup(session, handle, 0)
        self.assertEqual(rc, 0)
        self.assertEqual(self.paths.gameinfo.read_bytes(), _SAMPLE_GAMEINFO)
        self.assertEqual(gameinfo_transaction.load_record(session)["config_state"], "restored")
        self.assertTrue((overlay / ".dolly-session.json").is_file())

    @unittest.skipUnless(sys.platform == "win32", "wait_and_cleanup requires Windows handles")
    def test_wait_and_cleanup_preserves_other_active_dolly_session_gameinfo(self) -> None:
        dead_session, dead_overlay, _ = self._make_session(
            "dead_s", pid=51005, write_to_gameinfo=False
        )
        _active_session, _active_overlay, active_patched = self._make_session(
            "active_n", pid=52006, write_to_gameinfo=True
        )
        other_game = game_processes.GameProcess(52006, "deadlock.exe", None, 1, None)
        handle = self._exited_handle()
        with patch.object(game_processes, "running_processes", return_value={"deadlock.exe"}), \
             patch.object(game_processes, "running_game_processes", return_value=[other_game]):
            rc = session_cleanup.wait_and_cleanup(dead_session, handle, 0)
        self.assertEqual(rc, 0)
        # Active session's gameinfo.gi must be untouched and dead session must not be marked conflict.
        self.assertEqual(self.paths.gameinfo.read_bytes(), active_patched)
        self.assertEqual(gameinfo_transaction.load_record(dead_session)["config_state"], "mounted")
        self.assertTrue(dead_overlay.exists())

    @unittest.skipUnless(sys.platform == "win32", "wait_and_cleanup requires Windows handles")
    def test_wait_and_cleanup_defers_if_session_pid_still_live(self) -> None:
        session, overlay, patched = self._make_session("same_pid", pid=53007)
        same_pid_game = game_processes.GameProcess(53007, "deadlock.exe", None, 1, None)
        handle = self._exited_handle()
        with patch.object(game_processes, "running_processes", return_value={"deadlock.exe"}), \
             patch.object(game_processes, "running_game_processes", return_value=[same_pid_game]):
            rc = session_cleanup.wait_and_cleanup(session, handle, 0)
        self.assertEqual(rc, 0)
        self.assertEqual(self.paths.gameinfo.read_bytes(), patched)
        self.assertEqual(gameinfo_transaction.load_record(session)["config_state"], "mounted")
        self.assertTrue(overlay.exists())

    @unittest.skipUnless(sys.platform == "win32", "wait_and_cleanup requires Windows handles")
    def test_stale_movie_audio_ready_marker_cleaned_for_exited_pid_only(self) -> None:
        exited_pid = 991234
        live_pid = 991235
        exited_marker = Path(tempfile.gettempdir()) / f"dolly_movie_audio_{exited_pid}.ready"
        live_marker = Path(tempfile.gettempdir()) / f"dolly_movie_audio_{live_pid}.ready"
        exited_marker.write_text("pcm-sample-map-v1", encoding="ascii")
        live_marker.write_text("pcm-sample-map-v1", encoding="ascii")
        self.addCleanup(lambda: exited_marker.unlink(missing_ok=True))
        self.addCleanup(lambda: live_marker.unlink(missing_ok=True))

        session, _overlay, _patched = self._make_session("marker_clean", pid=exited_pid)
        live_game = game_processes.GameProcess(live_pid, "deadlock.exe", None, 1, None)
        handle = self._exited_handle()
        with patch.object(game_processes, "running_processes", return_value={"deadlock.exe"}), \
             patch.object(game_processes, "running_game_processes", return_value=[live_game]):
            rc = session_cleanup.wait_and_cleanup(session, handle, 0)
        self.assertEqual(rc, 0)
        self.assertFalse(exited_marker.exists(), "exited session's movie-audio marker was left behind")
        self.assertTrue(live_marker.exists(), "live game's movie-audio marker was wrongly deleted")

        # Also verify recover_orphans cleans up a stale marker for an orphaned exited session.
        orphan_pid = 991236
        orphan_marker = Path(tempfile.gettempdir()) / f"dolly_movie_audio_{orphan_pid}.ready"
        orphan_marker.write_text("pcm-sample-map-v1", encoding="ascii")
        self.addCleanup(lambda: orphan_marker.unlink(missing_ok=True))
        self._make_session("orphan_marker", pid=orphan_pid)
        recovered = session_cleanup.recover_orphans(self.paths, game_is_running=lambda: False)
        self.assertEqual(len(recovered), 1)
        self.assertFalse(orphan_marker.exists(), "recover_orphans did not delete stale movie-audio marker")


if __name__ == "__main__":
    unittest.main()
