"""Windows kill-on-close Job Objects for helper subprocesses."""
from __future__ import annotations

import os
import subprocess

_REAL_SUBPROCESS_RUN = subprocess.run


class ProcessJob:
    """Windows kill-on-close job object wrapping a child process tree.

    When the handle closes (normally or because Dolly crashes/exits), Windows
    terminates every process assigned to the job so helpers such as FFmpeg or
    replay readers never linger as orphans.
    """

    def __init__(self, process, *, required: bool = True):
        self.handle = None
        self.api = None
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
        api.AssignProcessToJobObject.argtypes = [c.c_void_p, w.HANDLE]
        api.AssignProcessToJobObject.restype = w.BOOL
        api.TerminateJobObject.argtypes = [c.c_void_p, w.UINT]
        api.TerminateJobObject.restype = w.BOOL
        api.CloseHandle.argtypes = [c.c_void_p]
        api.CloseHandle.restype = w.BOOL
        self.api = api
        self.handle = api.CreateJobObjectW(None, None)
        if not self.handle:
            if required:
                raise c.WinError(c.get_last_error())
            return
        limits = Extended()
        limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not (
            api.SetInformationJobObject(self.handle, 9, c.byref(limits), c.sizeof(limits))
            and api.AssignProcessToJobObject(self.handle, int(process._handle))
        ):
            error = c.WinError(c.get_last_error())
            self.close()
            if required:
                raise error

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
) -> subprocess.CompletedProcess:
    """Run ``command`` inside a Windows kill-on-close Job Object.

    Falls back to ``subprocess.run`` when tests patch ``subprocess.run`` or on
    non-Windows platforms. If job assignment is denied by an unusual host
    sandbox, the child still runs cleanly rather than failing the user action.
    """
    if os.name != "nt" or subprocess.run is not _REAL_SUBPROCESS_RUN:
        return subprocess.run(
            list(command),
            capture_output=capture_output,
            text=text,
            encoding=encoding,
            errors=errors,
            stdin=stdin,
            timeout=timeout,
            env=env,
            cwd=cwd,
            creationflags=creationflags,
        )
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
        env=env,
        cwd=cwd,
        creationflags=creationflags,
    )
    job = ProcessJob(process, required=False)
    try:
        try:
            stdout, stderr = process.communicate(timeout=timeout)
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
    finally:
        job.close()
    return subprocess.CompletedProcess(process.args, process.returncode, stdout, stderr)
