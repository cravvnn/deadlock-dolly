"""DLSS-compatible Windows startup and support logs, without a stdout handle.

The engine classifies any valid stdout file/pipe as a console application and
disables NVIDIA DLSS. Keep stderr, an engine-owned console file and received
console text instead. Output written only to stdout before the engine logger
starts cannot be recovered by these channels.
"""
from contextlib import ExitStack, contextmanager
import os
from pathlib import Path
import re
import subprocess
import threading
import time

ENGINE_LOG = "engine_console.log"
CONSOLE_LOG = "console_transcript.log"
SESSION_LOGS = (ENGINE_LOG, CONSOLE_LOG)
RETAINED_SESSIONS = 8
_SESSION_NAME = re.compile(r"\d{8}_\d{6}_[0-9a-f]{10}", re.IGNORECASE)
TRANSCRIPT_LIMIT = 8 * 1024 * 1024
_HANDLE_LOCK = threading.Lock()


@contextmanager
def gui_stdio(stderr_file):
    import msvcrt
    with _HANDLE_LOCK, open(os.devnull, "rb") as input_file:
        handles = [msvcrt.get_osfhandle(input_file.fileno()), msvcrt.get_osfhandle(stderr_file.fileno())]
        original = [os.get_handle_inheritable(handle) for handle in handles]
        info = subprocess.STARTUPINFO()
        info.dwFlags |= subprocess.STARTF_USESTDHANDLES
        info.hStdInput, info.hStdOutput, info.hStdError = handles[0], 0, handles[1]
        info.lpAttributeList = {"handle_list": handles}
        with ExitStack() as restore:
            for handle, inherited in reversed(list(zip(handles, original))):
                restore.callback(os.set_handle_inheritable, handle, inherited)
            for handle in handles:
                os.set_handle_inheritable(handle, True)
            yield {"startupinfo": info, "close_fds": True}


def spawn(command, stderr_file, **options):
    if any(name in options for name in ("stdin", "stdout", "stderr", "startupinfo", "close_fds")):
        raise ValueError("DLSS startup owns its standard handles.")
    with gui_stdio(stderr_file) as windows_options:
        return subprocess.Popen(command, **options, **windows_options)


_TRANSCRIPT_MARKER = b"\n[Dolly console transcript limit reached; see recent console output.]\n"


class TranscriptWriter:
    """Persistent bounded UTF-8 transcript file writer for one console session."""

    def __init__(self, path, *, limit: int = TRANSCRIPT_LIMIT) -> None:
        if limit < len(_TRANSCRIPT_MARKER):
            raise ValueError("Transcript limit is too small.")
        self._path = Path(path)
        self._limit = limit
        self._stream = None
        self._written = 0
        self._full = False

    def write(self, text: str) -> None:
        if not text or self._full:
            return
        if self._stream is None:
            self._stream = self._path.open("ab")
            self._written = self._stream.tell()
            if self._written >= self._limit:
                self._full = True
                self.close()
                return
        remaining = max(0, self._limit - self._written)
        if not remaining:
            self._full = True
            self.close()
            return
        data = text.encode("utf-8")
        if len(data) <= max(0, remaining - len(_TRANSCRIPT_MARKER)):
            self._stream.write(data)
            self._written += len(data)
            self._stream.flush()
            return
        prefix = data[:max(0, remaining - len(_TRANSCRIPT_MARKER))].decode(
            "utf-8", errors="ignore").encode("utf-8")
        tail = prefix + _TRANSCRIPT_MARKER[:remaining - len(prefix)]
        pad = b"\n" * max(0, remaining - len(prefix) - len(_TRANSCRIPT_MARKER))
        self._stream.write(tail + pad)
        self._stream.flush()
        self._written += len(tail) + len(pad)
        self._full = True
        self.close()

    def close(self) -> None:
        stream, self._stream = self._stream, None
        if stream is not None:
            try:
                stream.close()
            except OSError:
                pass


def append_transcript(path, text, *, limit=TRANSCRIPT_LIMIT):
    if limit < len(_TRANSCRIPT_MARKER):
        raise ValueError("Transcript limit is too small.")
    path = Path(path)
    with path.open("ab") as stream:
        remaining = max(0, limit - stream.tell())
        if not remaining:
            return
        data = text.encode("utf-8")
        if len(data) <= max(0, remaining - len(_TRANSCRIPT_MARKER)):
            stream.write(data)
        else:
            prefix = data[:max(0, remaining - len(_TRANSCRIPT_MARKER))].decode("utf-8", errors="ignore").encode("utf-8")
            stream.write(prefix + _TRANSCRIPT_MARKER[:remaining - len(prefix)])
            stream.write(b"\n" * max(0, remaining - len(prefix) - len(_TRANSCRIPT_MARKER)))


def newest_sessions(logs_root):
    limit = time.strftime("%Y%m%d_%H%M%S", time.gmtime(time.time() + 86400))
    folders = [path.parent for path in Path(logs_root).glob("*/session.json")
               if _SESSION_NAME.fullmatch(path.parent.name)]
    return sorted(folders, key=lambda folder: (folder.name[:15] <= limit, folder.name), reverse=True)


def prune_session_logs(logs_root, *, keep=RETAINED_SESSIONS):
    try:
        folders = newest_sessions(logs_root)
    except OSError:
        return
    for folder in folders[keep:]:
        for name in SESSION_LOGS:
            try:
                (folder / name).unlink(missing_ok=True)
            except OSError:
                continue


def fatal_error(session_dir, *, tail=256_000, limit=300):
    """The last reason the engine logged for stopping itself, or None.

    Deadlock ends some crashes on purpose and says why first, for example a
    damaged content file. Read only the end of this launch's logs.
    """
    for name in SESSION_LOGS:
        try:
            with (Path(session_dir) / name).open("rb") as stream:
                size = stream.seek(0, os.SEEK_END)
                stream.seek(max(0, size - tail))
                text = stream.read(tail).decode("utf-8", errors="replace")
        except OSError:
            continue
        found = text.rfind("FATAL ERROR:")
        if found < 0:
            continue
        reason = " ".join(text[found + len("FATAL ERROR:"):].splitlines()[0].split())
        if reason:
            return reason if len(reason) <= limit else reason[:limit].rstrip() + "..."
    return None


def steam_startup_failure(session_dir, *, tail=256_000):
    for name in SESSION_LOGS:
        try:
            with (Path(session_dir) / name).open("rb") as stream:
                size = stream.seek(0, os.SEEK_END)
                stream.seek(max(0, size - tail))
                text = stream.read(tail).decode("utf-8", errors="replace")
        except OSError:
            continue
        if ("Steam needs to be running" in text
                or "ProcessServerInfo: Failed to initialize the game client!" in text):
            return True
    return False


UNLOCKER_REPORT = "dolly_unlocker_load.txt"
_BLOCKED_BY_POLICY = {
    5: "access was denied",
    225: "the file was flagged by antivirus",
    226: "the file was flagged by antivirus",
    1260: "a Windows policy blocked this file",
    4551: "an Application Control policy blocked this file",
}


def unlocker_load_failure(*directories):
    for directory in directories:
        if not directory:
            continue
        try:
            with (Path(directory) / UNLOCKER_REPORT).open("rb") as stream:
                lines = stream.read(256).decode("ascii", errors="replace").split("\n")
        except OSError:
            continue
        if len(lines) < 3 or lines[0] != "DOLLY_UNLOCKER_LOAD_1":
            continue
        stage, error = lines[1].partition(" "), lines[2].partition(" ")
        if (stage[0] != "stage" or error[0] != "error" or not error[2].isdecimal()
                or stage[2] not in ("flags", "path", "read", "hash", "load", "export")):
            continue
        return {"stage": stage[2], "error": int(error[2])}
    return None


def unlocker_failure_advice(failure):
    stage = failure.get("stage") if failure else None
    code = failure.get("error", 0) if failure else 0
    blocked = _BLOCKED_BY_POLICY.get(code)
    if stage in ("load", "read") and blocked:
        return (f"Windows refused to load Dolly's cvar unlocker (error {code}: {blocked}). "
                "Smart App Control and some antivirus products block unsigned DLLs like this one. "
                "Turn off Smart App Control in Windows Security > App & browser control, or allow "
                "Dolly's folder and the Deadlock folder in your security software, then launch again.")
    if stage in ("read", "hash"):
        return ("Dolly's cvar unlocker was removed or changed after Dolly copied it into the game "
                "folder. Antivirus quarantine usually does this. Allow Dolly's folder and the "
                "Deadlock folder in your security software, then launch again.")
    if stage == "load":
        return (f"Windows could not load Dolly's cvar unlocker (error {code}). "
                "Export diagnostics so the cause can be checked.")
    if stage is not None:
        return (f"Dolly's native camera could not start its cvar unlocker (step: {stage}, "
                f"error {code}). Export diagnostics so the cause can be checked.")
    return ("Deadlock could not start Dolly's cvar unlocker. Windows security software that "
            "blocks or removes unsigned DLLs (Smart App Control, antivirus) is the usual cause. "
            "Allow Dolly's folder and the Deadlock folder, then launch again; export diagnostics "
            "if it keeps happening.")


def diagnostic_log(path, *, limit=2_000_000):
    path = Path(path)
    with path.open("rb") as stream:
        size = stream.seek(0, os.SEEK_END)
        stream.seek(0)
        if size <= limit:
            data = stream.read(limit)
        else:
            marker = b"\n[Dolly omitted the middle of this log; startup and latest output follow.]\n"
            head = min(64_000, limit // 2)
            data = stream.read(head)
            stream.seek(-(limit - head - len(marker)), os.SEEK_END)
            data += marker + stream.read(limit - head - len(marker))
    return data.decode("utf-8-sig", errors="replace")
