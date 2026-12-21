"""Windows kill-on-close & memory-capped Job Objects for helper subprocesses."""
from __future__ import annotations

from collections.abc import Mapping
from contextlib import contextmanager
import os
import subprocess
import threading
import time

_REAL_SUBPROCESS_RUN = subprocess.run

JOB_OBJECT_LIMIT_JOB_MEMORY = 0x0200
JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x2000

PARSER_MEMORY_LIMIT_BYTES = 2 * 1024 * 1024 * 1024  # 2 GiB cap for replay parsers / indexers
FFMPEG_MEMORY_LIMIT_BYTES = 3 * 1024 * 1024 * 1024  # 3 GiB cap for FFmpeg mux/encode helpers
MAX_TRANSIENT_HELPERS = 3

_OOM_EXIT_CODES = frozenset((
    0xC0000017,  # STATUS_NO_MEMORY
    0xC00000FD,  # STATUS_STACK_OVERFLOW (often triggered under tight commit limit)
    0x8007000E,  # E_OUTOFMEMORY
    -1073741801,  # signed 0xC0000017
    -1073741571,  # signed 0xC00000FD
    -2147024882,  # signed 0x8007000E
))


def helper_env(kind: str | None, base_env: Mapping[str, str] | None = None) -> dict[str, str] | None:
    """Return an environment with cooperative GC soft caps for Go / .NET helpers."""
    if not kind:
        return dict(base_env) if base_env is not None else None
    env = dict(os.environ if base_env is None else base_env)
    tag = kind.casefold()
    if tag == "go":
        env.setdefault("GOMEMLIMIT", "1700MiB")
        env.setdefault("GOGC", "75")
    elif tag == "dotnet":
        env.setdefault("DOTNET_GCHeapHardLimit", "0x60000000")
    return env


def is_memory_limit_exit(
    returncode: int | None,
    peak_bytes: int = 0,
    limit_bytes: int | None = None,
) -> bool:
    """Classify whether a helper process terminated due to its memory cap."""
    if returncode is None or returncode == 0:
        return False
    if returncode in _OOM_EXIT_CODES or (returncode & 0xFFFFFFFF) in _OOM_EXIT_CODES:
        return True
    if limit_bytes and limit_bytes > 0 and peak_bytes >= int(limit_bytes * 0.95):
        return True
    return False


class HelperPool:
    """Global concurrency limiter for transient helper subprocesses.

    Long-lived helpers such as ``DollyReplayServer.exe`` must NOT acquire slots
    from this pool (they run in their own dedicated ``ProcessJob`` instead) so
    interactive replay sessions cannot starve background indexing or exports.
    """

    def __init__(self, max_concurrent: int = MAX_TRANSIENT_HELPERS):
        if max_concurrent < 1:
            raise ValueError("max_concurrent must be at least 1")
        self.max_concurrent = int(max_concurrent)
        self._sem = threading.BoundedSemaphore(self.max_concurrent)
        self._lock = threading.Lock()
        self._active = 0

    @property
    def active(self) -> int:
        with self._lock:
            return self._active

    @contextmanager
    def acquire(self, cancel_event: threading.Event | None = None):
        while True:
            if cancel_event is not None and cancel_event.is_set():
                raise InterruptedError("Helper pool acquisition cancelled.")
            if self._sem.acquire(timeout=0.1 if cancel_event is not None else None):
                break
        with self._lock:
            self._active += 1
        try:
            yield
        finally:
            with self._lock:
                self._active -= 1
            self._sem.release()


HELPER_POOL = HelperPool(MAX_TRANSIENT_HELPERS)


class ProcessJob:
    """Windows kill-on-close job object wrapping a child process tree.

    When the handle closes (normally or because Dolly crashes/exits), Windows
    terminates every process assigned to the job so helpers such as FFmpeg or
    replay readers never linger as orphans. Optional ``memory_limit_bytes``
    caps total committed job memory for helper processes (never Deadlock.exe).
    """

    def __init__(self, process, *, required: bool = True, memory_limit_bytes: int | None = None):
        self.handle = None
        self.api = None
        self._extended_cls = None
        self.memory_limit_bytes = int(memory_limit_bytes) if memory_limit_bytes and memory_limit_bytes > 0 else None
        if os.name != "nt":
            return
        import ctypes as c
        from ctypes import wintypes as w

        class Basic(c.Structure):
            _fields_ = [
                ("process_time", c.c_int64),
                ("job_time", c.c_int64),
                ("flags", w.DWORD),
                ("min_ws", c.c_size_t),
                ("max_ws", c.c_size_t),
                ("active", w.DWORD),
                ("affinity", c.c_size_t),
                ("priority", w.DWORD),
                ("scheduling", w.DWORD),
            ]

        class Extended(c.Structure):
            _fields_ = [
                ("basic", Basic),
                ("io", c.c_uint64 * 6),
                ("process_memory", c.c_size_t),
                ("job_memory", c.c_size_t),
                ("peak_process", c.c_size_t),
                ("peak_job", c.c_size_t),
            ]

        api = c.WinDLL("kernel32", use_last_error=True)
        api.CreateJobObjectW.argtypes = [c.c_void_p, w.LPCWSTR]
        api.CreateJobObjectW.restype = w.HANDLE
        api.SetInformationJobObject.argtypes = [c.c_void_p, c.c_int, c.c_void_p, w.DWORD]
        api.SetInformationJobObject.restype = w.BOOL
        api.QueryInformationJobObject.argtypes = [c.c_void_p, c.c_int, c.c_void_p, w.DWORD, c.POINTER(w.DWORD)]
        api.QueryInformationJobObject.restype = w.BOOL
        api.AssignProcessToJobObject.argtypes = [c.c_void_p, w.HANDLE]
        api.AssignProcessToJobObject.restype = w.BOOL
        api.TerminateJobObject.argtypes = [c.c_void_p, w.UINT]
        api.TerminateJobObject.restype = w.BOOL
        api.CloseHandle.argtypes = [c.c_void_p]
        api.CloseHandle.restype = w.BOOL
        self.api = api
        self._extended_cls = Extended
        self.handle = api.CreateJobObjectW(None, None)
        if not self.handle:
            if required:
                raise c.WinError(c.get_last_error())
            return
        limits = Extended()
        limits.basic.flags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if self.memory_limit_bytes is not None:
            limits.basic.flags |= JOB_OBJECT_LIMIT_JOB_MEMORY
            limits.job_memory = self.memory_limit_bytes
        if not (
            api.SetInformationJobObject(self.handle, 9, c.byref(limits), c.sizeof(limits))
            and api.AssignProcessToJobObject(self.handle, int(process._handle))
        ):
            error = c.WinError(c.get_last_error())
            self.close()
            if required:
                raise error

    def peak_memory_bytes(self) -> int:
        if not self.handle or self.api is None or self._extended_cls is None:
            return 0
        import ctypes as c
        from ctypes import wintypes as w

        info = self._extended_cls()
        returned = w.DWORD(0)
        if not self.api.QueryInformationJobObject(
            self.handle, 9, c.byref(info), c.sizeof(info), c.byref(returned)
        ):
            return 0
        return int(info.peak_job)

    def terminate(self, exit_code: int = 1) -> None:
        if self.handle and self.api is not None:
            self.api.TerminateJobObject(self.handle, exit_code)

    def close(self) -> None:
        if self.handle and self.api is not None:
            self.api.CloseHandle(self.handle)
            self.handle = None

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()
        return False


def _run_in_job_unlocked(
    command,
    *,
    capture_output: bool = False,
    text: bool = False,
    encoding: str | None = None,
    errors: str | None = None,
    stdin=None,
    timeout: float | None = None,
    env=None,
    cwd=None,
    creationflags: int = 0,
    memory_limit_bytes: int | None = None,
    cancel_event: threading.Event | None = None,
    helper_kind: str | None = None,
) -> subprocess.CompletedProcess:
    effective_env = helper_env(helper_kind, env) if helper_kind else env
    if os.name != "nt" or subprocess.run is not _REAL_SUBPROCESS_RUN:
        if cancel_event is not None and cancel_event.is_set():
            raise InterruptedError("Helper execution cancelled.")
        kwargs = {
            "capture_output": capture_output,
            "text": text,
            "encoding": encoding,
            "errors": errors,
            "stdin": stdin,
            "timeout": timeout,
            "cwd": cwd,
            "creationflags": creationflags,
        }
        if effective_env is not None:
            kwargs["env"] = effective_env
        return subprocess.run(list(command), **kwargs)
    stdout_pipe = subprocess.PIPE if capture_output else None
    stderr_pipe = subprocess.PIPE if capture_output else None
    process = subprocess.Popen(
        list(command),
        stdout=stdout_pipe,
        stderr=stderr_pipe,
        stdin=stdin,
        text=text,
        encoding=encoding,
        errors=errors,
        env=effective_env,
        cwd=cwd,
        creationflags=creationflags,
    )
    job = ProcessJob(process, required=False, memory_limit_bytes=memory_limit_bytes)
    peak_bytes = 0
    try:
        try:
            if cancel_event is None:
                stdout, stderr = process.communicate(timeout=timeout)
            else:
                deadline = (time.monotonic() + float(timeout)) if timeout is not None else None
                while True:
                    if cancel_event.is_set():
                        job.terminate(1)
                        process.kill()
                        try:
                            process.communicate(timeout=2.0)
                        except subprocess.TimeoutExpired:
                            pass
                        raise InterruptedError("Helper execution cancelled.")
                    slice_timeout = 0.25
                    if deadline is not None:
                        remaining = deadline - time.monotonic()
                        if remaining <= 0.0:
                            raise subprocess.TimeoutExpired(process.args, timeout)
                        slice_timeout = min(slice_timeout, remaining)
                    try:
                        stdout, stderr = process.communicate(timeout=slice_timeout)
                        break
                    except subprocess.TimeoutExpired:
                        continue
        except subprocess.TimeoutExpired as exc:
            job.terminate(1)
            process.kill()
            try:
                stdout, stderr = process.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                stdout, stderr = exc.stdout, exc.stderr
            raise subprocess.TimeoutExpired(
                exc.cmd, exc.timeout, output=stdout, stderr=stderr
            ) from None
        except BaseException:
            job.terminate(1)
            process.kill()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
            raise
        peak_bytes = job.peak_memory_bytes()
    finally:
        job.close()
    result = subprocess.CompletedProcess(process.args, process.returncode, stdout, stderr)
    result.peak_memory_bytes = peak_bytes  # type: ignore[attr-defined]
    result.memory_limit_exceeded = is_memory_limit_exit(  # type: ignore[attr-defined]
        process.returncode, peak_bytes, memory_limit_bytes
    )
    return result


def run_in_job(
    command,
    *,
    capture_output: bool = False,
    text: bool = False,
    encoding: str | None = None,
    errors: str | None = None,
    stdin=None,
    timeout: float | None = None,
    env=None,
    cwd=None,
    creationflags: int = 0,
    memory_limit_bytes: int | None = None,
    cancel_event: threading.Event | None = None,
    helper_kind: str | None = None,
    pool: HelperPool | None = None,
) -> subprocess.CompletedProcess:
    """Run ``command`` inside a Windows kill-on-close (and optional memory-capped) Job Object.

    Falls back to ``subprocess.run`` when tests patch ``subprocess.run`` or on
    non-Windows platforms. If job assignment is denied by an unusual host
    sandbox, the child still runs cleanly rather than failing the user action.
    """
    if pool is not None:
        with pool.acquire(cancel_event=cancel_event):
            return _run_in_job_unlocked(
                command,
                capture_output=capture_output,
                text=text,
                encoding=encoding,
                errors=errors,
                stdin=stdin,
                timeout=timeout,
                env=env,
                cwd=cwd,
                creationflags=creationflags,
                memory_limit_bytes=memory_limit_bytes,
                cancel_event=cancel_event,
                helper_kind=helper_kind,
            )
    return _run_in_job_unlocked(
        command,
        capture_output=capture_output,
        text=text,
        encoding=encoding,
        errors=errors,
        stdin=stdin,
        timeout=timeout,
        env=env,
        cwd=cwd,
        creationflags=creationflags,
        memory_limit_bytes=memory_limit_bytes,
        cancel_event=cancel_event,
        helper_kind=helper_kind,
    )
