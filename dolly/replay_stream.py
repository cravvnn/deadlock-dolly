"""Client for DollyReplayServer.exe, the local live replay engine.

The helper indexes a replay, writes a stub demo for ``playdemo`` and then streams framed
demo records through a named shared-memory ring that the game-side ``DollyStreamBuffer``
reads after the bridge swaps it in. Control goes over a named pipe as newline-delimited
JSON. This module starts the helper in a kill-on-close job, performs the ready handshake,
sends control requests, reads the ring header for status, and always removes the helper
and its stub.

The ring layout is defined in ``native/include/dolly_replay_stream.hpp`` and
``native/replay_server/internal/ipc/ring.go``; ``HEADER`` mirrors it.
"""
from __future__ import annotations

import itertools
import json
import os
from pathlib import Path
import queue
import struct
import subprocess
import tempfile
import threading
import time
import weakref

from .native_capabilities import replay_stream_gate
from .process_job import ProcessJob

ABI = 1
MAGIC = b'DLYRSM01'
HEADER_BYTES = 4096
ENVELOPE = struct.Struct('<6I')
STUB_NAME_OFFSET = 256
STUB_NAME_BYTES = 512
REPLAY_NAME_OFFSET = 768
REPLAY_NAME_BYTES = 512

# name -> (offset, struct format)
HEADER = {
    'magic': (0, '8s'),
    'version': (8, '<I'),
    'header_bytes': (12, '<I'),
    'ring_capacity': (16, '<Q'),
    'ring_offset': (24, '<Q'),
    'write_pos': (32, '<Q'),
    'read_pos': (40, '<Q'),
    'ring_generation': (48, '<Q'),
    'cancel_generation': (56, '<Q'),
    'handed_server_tick': (64, '<I'),
    'active_replay_tick': (68, '<I'),
    'active_replay_time_bits': (72, '<I'),
    'active_seek_seq': (76, '<I'),
    'state_flags': (80, '<I'),
    'tick_interval_bits': (84, '<I'),
    'total_ticks': (88, '<I'),
    'handed_demo_tick': (92, '<I'),
    'attach_stub_offset': (96, '<Q'),
    'attach_demo_tick': (104, '<I'),
    'server_pid': (108, '<I'),
    'stall_count': (112, '<I'),
    'records_handed': (116, '<I'),
    'client_status': (120, '<I'),
    'stub_base_tick': (124, '<I'),
    'short_reads': (128, '<I'),
    'refused_seeks': (132, '<I'),
    'unexpected_calls': (136, '<I'),
    # What the game client has executed; the demo player peeks records ahead of it.
    'executed_demo_tick': (140, '<I'),
    'executed_server_tick': (144, '<I'),
}
_HEADER_FIELDS_END = max(offset + struct.calcsize(fmt) for offset, fmt in HEADER.values())

FLAGS = {
    'server_ready': 1 << 0,
    'stream_attached': 1 << 1,
    'paused': 1 << 2,
    'lockstep_export': 1 << 3,
    'closing': 1 << 4,
    'client_detached': 1 << 5,
    'at_end': 1 << 6,
    'armed': 1 << 7,
    'seeking': 1 << 8,
}
RECORD_FLAGS = {'seek': 1, 'loop': 2, 'step': 4, 'filter': 8, 'idle': 16}
NO_TICK = 0xFFFFFFFF

# Class masks accepted by set_filter (native/replay_server/internal/index/filter.go).
HIDE_STRIP = 1
HIDE_TROOPERS = 2
HIDE_NEUTRALS = 4
HIDE_SOUL_ORBS = 8

_READY_LIMIT = 64 * 1024
_REPLY_LIMIT = 1024 * 1024


_STUB_SEQ = itertools.count(1)


class ReplayStreamError(RuntimeError):
    """The helper failed to start, refused a request, or went away."""


def helper_path() -> Path:
    from .runtime import resource_root
    return resource_root() / 'native/bin/win64/DollyReplayServer.exe'


_KERNEL32_LOCK = threading.Lock()
_KERNEL32 = None


def _kernel32():
    global _KERNEL32
    if _KERNEL32 is not None:
        return _KERNEL32
    with _KERNEL32_LOCK:
        if _KERNEL32 is None:
            import ctypes as c
            from ctypes import wintypes as w
            api = c.WinDLL('kernel32', use_last_error=True)
            api.OpenFileMappingW.argtypes = [w.DWORD, w.BOOL, w.LPCWSTR]
            api.OpenFileMappingW.restype = w.HANDLE
            api.MapViewOfFile.argtypes = [w.HANDLE, w.DWORD, w.DWORD, w.DWORD, c.c_size_t]
            api.MapViewOfFile.restype = c.c_void_p
            api.UnmapViewOfFile.argtypes = [c.c_void_p]
            api.UnmapViewOfFile.restype = w.BOOL
            api.CloseHandle.argtypes = [w.HANDLE]
            api.CloseHandle.restype = w.BOOL
            api.PeekNamedPipe.argtypes = [
                w.HANDLE, c.c_void_p, w.DWORD, c.POINTER(w.DWORD),
                c.POINTER(w.DWORD), c.POINTER(w.DWORD),
            ]
            api.PeekNamedPipe.restype = w.BOOL
            _KERNEL32 = api
    return _KERNEL32


class RingView:
    """Read access to the shared ring header, mapped by name."""

    def __init__(self, name: str):
        if os.name != 'nt':
            raise ReplayStreamError('The replay stream ring needs Windows')
        import ctypes as c
        api = _kernel32()
        self._c, self._api = c, api
        self._ring_lock = threading.RLock()
        self._handle = api.OpenFileMappingW(0x000F001F, False, name)
        if not self._handle:
            raise ReplayStreamError(f'Replay ring {name} is not available: {c.WinError(c.get_last_error())}')
        self.address = 0
        try:
            head = api.MapViewOfFile(self._handle, 0x0004, 0, 0, HEADER_BYTES)
            if not head:
                raise ReplayStreamError('Replay ring header could not be mapped')
            try:
                magic = c.string_at(head, 8)
                capacity, offset = struct.unpack_from('<QQ', c.string_at(head + 16, 16))
            finally:
                api.UnmapViewOfFile(head)
            if magic != MAGIC or offset != HEADER_BYTES or capacity & (capacity - 1) or not capacity:
                raise ReplayStreamError('Replay ring has an unknown layout')
            self.capacity = capacity
            self.size = HEADER_BYTES + capacity
            self.address = api.MapViewOfFile(self._handle, 0x0002 | 0x0004, 0, 0, self.size) or 0
            if not self.address:
                raise ReplayStreamError('Replay ring could not be mapped')
            if self.field('version') != ABI:
                raise ReplayStreamError('Replay ring version is not supported')
        except BaseException:
            self.close()
            raise

    def _require_open(self) -> int:
        address = self.address
        if not address:
            raise ReplayStreamError('The replay ring is closed')
        return address

    def field(self, name: str):
        offset, fmt = HEADER[name]
        size = struct.calcsize(fmt)
        with self._ring_lock:
            address = self._require_open()
            return struct.unpack(fmt, self._c.string_at(address + offset, size))[0]

    def header(self) -> dict:
        with self._ring_lock:
            address = self._require_open()
            data = self._c.string_at(address, _HEADER_FIELDS_END)
            stub = self._text_locked(address, STUB_NAME_OFFSET, STUB_NAME_BYTES)
            replay = self._text_locked(address, REPLAY_NAME_OFFSET, REPLAY_NAME_BYTES)
        out = {name: struct.unpack_from(fmt, data, offset)[0] for name, (offset, fmt) in HEADER.items()}
        out['flags'] = sorted(k for k, bit in FLAGS.items() if out['state_flags'] & bit)
        out['active_replay_time'] = struct.unpack('<f', struct.pack('<I', out['active_replay_time_bits']))[0]
        out['tick_interval'] = struct.unpack('<f', struct.pack('<I', out['tick_interval_bits']))[0]
        out['stub_name'] = stub
        out['replay_name'] = replay
        out['client_gate'] = replay_stream_gate(out['client_status'])
        return out

    def stub_name(self) -> str:
        return self._text(STUB_NAME_OFFSET, STUB_NAME_BYTES)

    def _text_locked(self, address: int, offset: int, size: int) -> str:
        raw = self._c.string_at(address + offset, size)
        return raw.split(b'\0', 1)[0].decode('utf-8', 'replace')

    def _text(self, offset: int, size: int) -> str:
        with self._ring_lock:
            return self._text_locked(self._require_open(), offset, size)

    def read(self, position: int, size: int) -> bytes:
        """Copy ``size`` ring bytes starting at logical offset ``position``."""
        if size > self.capacity:
            raise ValueError('read larger than the ring')
        at = position & (self.capacity - 1)
        first = min(size, self.capacity - at)
        with self._ring_lock:
            base = self._require_open() + HEADER_BYTES
            data = self._c.string_at(base + at, first)
            if first < size:
                data += self._c.string_at(base, size - first)
            return data

    def store_u32(self, name: str, value: int) -> None:
        offset, fmt = HEADER[name]
        if fmt != '<I':
            raise ValueError(name)
        with self._ring_lock:
            self._c.c_uint32.from_address(self._require_open() + offset).value = value

    def store_u64(self, name: str, value: int) -> None:
        offset, fmt = HEADER[name]
        if fmt != '<Q':
            raise ValueError(name)
        with self._ring_lock:
            self._c.c_uint64.from_address(self._require_open() + offset).value = value

    def close(self) -> None:
        with self._ring_lock:
            if self.address:
                self._api.UnmapViewOfFile(self.address)
                self.address = 0
            if self._handle:
                self._api.CloseHandle(self._handle)
                self._handle = None


def _cleanup(state: dict) -> None:
    """Stop the helper and remove the stub; safe to call more than once."""
    pipe = state.pop('pipe', None)
    if pipe is not None:
        try:
            pipe.close()
        except OSError:
            pass
    ring = state.pop('ring', None)
    if ring is not None:
        ring.close()
    process = state.pop('process', None)
    job = state.pop('job', None)
    if process is not None:
        try:
            process.wait(timeout=state.get('grace', 5.0))
        except subprocess.TimeoutExpired:
            if job is not None:
                job.terminate()
            process.kill()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
        for stream in (process.stdout, process.stderr):
            if stream is not None:
                try:
                    stream.close()
                except OSError:
                    pass
    if job is not None:
        job.close()
    stub = state.pop('stub', None)
    if stub is not None:
        for _ in range(50):
            try:
                Path(stub).unlink(missing_ok=True)
                break
            except PermissionError:
                time.sleep(0.05)
            except OSError:
                break
    stub_dir = state.pop('stub_dir', None)
    if stub_dir is not None:
        try:
            os.rmdir(stub_dir)
        except OSError:
            pass


class ReplayStreamClient:
    """One DollyReplayServer.exe session.

    ``owner_pid`` names the pipe and ring and is the process the helper follows: pass the
    game's pid so the bridge inside it finds ``Local\\DollyReplayRing_<pid>``. The helper
    also dies with this process through the kill-on-close job.
    """

    def __init__(self, replay, *, owner_pid: int | None = None, helper: Path | None = None,
                 stub_dir: Path | None = None, ring_mb: int = 8, idle_seconds: float = 15.0,
                 start_tick: int = 0, hide_mask: int = 0, ready_timeout: float = 120.0,
                 attach_sync: str = 'full',
                 request_timeout: float = 30.0, fx_names: Path | None = None):
        self.replay = Path(replay)
        self.owner_pid = int(owner_pid or os.getpid())
        self.helper = Path(helper) if helper else helper_path()
        self.ring_mb = int(ring_mb)
        self.idle_seconds = float(idle_seconds)
        self.start_tick = int(start_tick)
        self.hide_mask = int(hide_mask)
        if attach_sync not in ('full', 'delta'):
            raise ValueError("attach_sync must be 'full' or 'delta'")
        self.attach_sync = attach_sync
        # Effect paths (one per line) that name particle systems in fx_list.
        self.fx_names = Path(fx_names) if fx_names else None
        self.ready_timeout = float(ready_timeout)
        self.request_timeout = float(request_timeout)
        self._stub_dir = Path(stub_dir) if stub_dir else None
        self._state: dict = {}
        self._finalizer = weakref.finalize(self, _cleanup, self._state)
        self._lock = threading.Lock()
        self._buffer = b''
        self._seq = 0
        self.epoch = 0
        self.info: dict | None = None
        self._stderr: list[bytes] = []

    # Lifecycle -----------------------------------------------------------------------

    def start(self) -> dict:
        if self.info is not None:
            return self.info
        if os.name != 'nt':
            raise ReplayStreamError('The live replay engine needs Windows')
        if not self.helper.is_file():
            raise ReplayStreamError('DollyReplayServer.exe is missing. Run tools/build_replay_server.py.')
        if not self.replay.is_file():
            raise ReplayStreamError(f'Replay not found: {self.replay}')
        if self._stub_dir is None:
            directory = Path(tempfile.mkdtemp(prefix='dolly-replay-'))
            self._state['stub_dir'] = str(directory)
        else:
            directory = self._stub_dir
            directory.mkdir(parents=True, exist_ok=True)
        stub = directory / f'dolly_stream_{self.owner_pid}_{os.getpid()}_{next(_STUB_SEQ)}.dem'
        self._state['stub'] = str(stub)
        command = [str(self.helper), 'serve', str(self.replay), '--pid', str(self.owner_pid),
                   '--stub', str(stub), f'--ring-mb={self.ring_mb}',
                   f'--idle-seconds={self.idle_seconds:g}', f'--start={self.start_tick}',
                   f'--hide={self.hide_mask}', f'--attach-sync={self.attach_sync}']
        if self.fx_names is not None and self.fx_names.is_file():
            command.append(f'--fx-names={self.fx_names}')
        try:
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE,
                                       creationflags=subprocess.CREATE_NO_WINDOW)
        except OSError as error:
            self.close()
            raise ReplayStreamError(f'DollyReplayServer.exe could not start: {error}') from error
        self._state['process'] = process
        self._state['job'] = ProcessJob(process, required=False)
        threading.Thread(target=self._drain_stderr, args=(process,), daemon=True).start()
        try:
            info = self._read_ready(process)
            if not info.get('ready'):
                raise ReplayStreamError(str(info.get('error') or 'DollyReplayServer.exe did not start'))
            if info.get('abi') != ABI:
                raise ReplayStreamError('DollyReplayServer.exe speaks an unsupported protocol')
            self._state['pipe'] = self._open_pipe(info['pipe'])
            self._state['ring'] = RingView(info['shm'])
        except BaseException:
            self.close()
            raise
        self.info = info
        return info

    def _drain_stderr(self, process) -> None:
        try:
            for line in process.stderr:
                if sum(map(len, self._stderr)) < 64 * 1024:
                    self._stderr.append(line)
        except (OSError, ValueError):
            pass

    def _read_ready(self, process) -> dict:
        lines: queue.Queue = queue.Queue()

        def reader():
            try:
                lines.put(process.stdout.readline(_READY_LIMIT))
            except (OSError, ValueError) as error:
                lines.put(error)

        threading.Thread(target=reader, daemon=True).start()
        try:
            line = lines.get(timeout=self.ready_timeout)
        except queue.Empty:
            raise ReplayStreamError('DollyReplayServer.exe did not report ready in time') from None
        if isinstance(line, Exception) or not line:
            process.poll()
            detail = b''.join(self._stderr).decode('utf-8', 'replace').strip()[-300:]
            raise ReplayStreamError('DollyReplayServer.exe exited before it was ready'
                                    + (': ' + detail if detail else ''))
        try:
            info = json.loads(line)
        except ValueError:
            raise ReplayStreamError('DollyReplayServer.exe sent an invalid ready line') from None
        if not isinstance(info, dict):
            raise ReplayStreamError('DollyReplayServer.exe sent an invalid ready line')
        return info

    def _open_pipe(self, name: str):
        deadline = time.monotonic() + 10
        while True:
            try:
                return open(name, 'r+b', buffering=0)
            except OSError:
                if time.monotonic() > deadline:
                    raise ReplayStreamError(f'Replay control pipe {name} is not available') from None
                time.sleep(0.02)

    def close(self) -> None:
        """Ask the helper to stop, then make sure it is gone and the stub removed."""
        pipe = self._state.get('pipe')
        if pipe is not None:
            acquired = self._lock.acquire(timeout=1.0)
            if acquired:
                try:
                    self._send({'op': 'close'})
                    self._receive(timeout=1.5)
                except (OSError, ReplayStreamError, ValueError):
                    pass
                finally:
                    self._lock.release()
        self._finalizer()
        self.info = None

    @property
    def running(self) -> bool:
        process = self._state.get('process')
        return process is not None and process.poll() is None

    @property
    def process(self):
        return self._state.get('process')

    @property
    def stub(self) -> Path | None:
        stub = self._state.get('stub')
        return Path(stub) if stub else None

    @property
    def ring(self) -> RingView:
        ring = self._state.get('ring')
        if ring is None:
            raise ReplayStreamError('The replay stream is not running')
        return ring

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, *_exc):
        self.close()
        return False

    # Requests ------------------------------------------------------------------------

    def _send(self, message: dict) -> None:
        pipe = self._state.get('pipe')
        if pipe is None:
            raise ReplayStreamError('The replay stream is not running')
        pipe.write(json.dumps(message, separators=(',', ':')).encode('utf-8') + b'\n')

    def _wait_pipe_readable(self, pipe, deadline: float) -> None:
        if os.name != 'nt':
            return
        try:
            import ctypes as c
            from ctypes import wintypes as w
            import msvcrt
            handle = msvcrt.get_osfhandle(pipe.fileno())
        except (AttributeError, OSError, ValueError, ImportError):
            return
        api = _kernel32()
        avail = w.DWORD(0)
        while True:
            ok = api.PeekNamedPipe(handle, None, 0, None, c.byref(avail), None)
            if not ok:
                err = c.get_last_error()
                if err in (109, 232, 233):  # ERROR_BROKEN_PIPE / NO_DATA / PIPE_NOT_CONNECTED
                    raise ReplayStreamError('DollyReplayServer.exe closed the control pipe')
                return  # Non-pipe handle in tests; fall through to read().
            if avail.value > 0:
                return
            if time.monotonic() > deadline:
                raise ReplayStreamError('DollyReplayServer.exe did not answer in time')
            time.sleep(0.002)

    def _receive(self, *, timeout: float | None = None) -> dict:
        pipe = self._state.get('pipe')
        limit = self.request_timeout if timeout is None else float(timeout)
        deadline = time.monotonic() + limit
        while b'\n' not in self._buffer:
            if time.monotonic() > deadline:
                raise ReplayStreamError('DollyReplayServer.exe did not answer in time')
            self._wait_pipe_readable(pipe, deadline)
            chunk = pipe.read(65536)
            if not chunk:
                raise ReplayStreamError('DollyReplayServer.exe closed the control pipe')
            self._buffer += chunk
            if len(self._buffer) > _REPLY_LIMIT:
                raise ReplayStreamError('DollyReplayServer.exe sent an oversized reply')
        line, self._buffer = self._buffer.split(b'\n', 1)
        reply = json.loads(line)
        if not isinstance(reply, dict):
            raise ReplayStreamError('DollyReplayServer.exe sent an invalid reply')
        return reply

    def request(self, op: str, *, ordered: bool = True, **fields) -> dict:
        """Send one request and return the reply. ``ordered`` requests carry seq/epoch."""
        message = {'op': op, **{k: v for k, v in fields.items() if v is not None}}
        with self._lock:
            if ordered:
                self._seq += 1
                message['seq'] = self._seq
                if self.epoch:
                    message['epoch'] = self.epoch
            self._send(message)
            reply = self._receive()
        if not reply.get('ok'):
            raise ReplayStreamError(f"{op}: {reply.get('error') or 'refused'}")
        return reply

    def open(self, replay_sha256: str | None = None) -> dict:
        return self.request('open', ordered=False,
                            replay_sha256=replay_sha256 or (self.info or {}).get('sha256'))['info']

    def seek(self, replay_tick: int, *, snap: bool = True, full: bool = False) -> dict:
        """Seeks; ``full`` sends a non-delta entity frame instead of a delta."""
        fields = {'replay_tick': int(replay_tick), 'snap': bool(snap)}
        if full:
            fields['full'] = True
        return self.request('seek', **fields)

    def play(self, rate: float = 1.0) -> dict:
        return self.request('play', rate=float(rate))

    def pause(self) -> dict:
        return self.request('pause')

    def step(self, count: int = 1) -> dict:
        return self.request('step', count=int(count))

    def set_loop(self, in_tick: int, out_tick: int, enabled: bool = True) -> dict:
        return self.request('set_loop', in_tick=int(in_tick), out_tick=int(out_tick), enabled=bool(enabled))

    def set_filter(self, hide_mask: int) -> dict:
        return self.request('set_filter', hide_mask=int(hide_mask))

    def set_fx_filter(self, hide_all: bool = False, hidden=(), solo: int = 0) -> dict:
        """Withhold particle systems (resource ids): every one, the hidden ones,
        or all but ``solo``. A change re-sends the tick (a ``seek`` reply)."""
        hidden = sorted({int(h) for h in hidden})
        if len(hidden) > 1024 or any(not 0 < h < 1 << 64 for h in hidden) \
                or not 0 <= int(solo) < 1 << 64:
            raise ValueError('set_fx_filter: invalid particle system ids')
        fields = {'hide_all': bool(hide_all)}
        if hidden:
            fields['hidden'] = hidden
        if solo:
            fields['solo'] = int(solo)
        return self.request('set_fx_filter', **fields)

    def fx_list(self, replay_tick: int | None = None) -> dict:
        """The particle systems showing around the handed (or a given) tick."""
        fields = {} if replay_tick is None else {'replay_tick': int(replay_tick)}
        return self.request('fx_list', ordered=False, **fields).get('fx') or {}

    def set_export(self, enabled: bool) -> dict:
        return self.request('set_export', enabled=bool(enabled))

    def status(self) -> dict:
        return self.request('status', ordered=False)['status']
