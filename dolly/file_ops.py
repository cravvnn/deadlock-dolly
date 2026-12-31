"""Atomic file replacement and ordinary-path guards for local configuration IO.

Callers own file bounds, transaction policy, ownership and recovery decisions.
"""
from __future__ import annotations

import os
from pathlib import Path
import re
import stat
import string
import tempfile
import time
from typing import Callable, Mapping, TypeVar

_T = TypeVar("_T")

LOCK_RETRY_DELAYS = (0.1, 0.2, 0.3, 0.4)


def _transient_lock(error: OSError) -> bool:
    return isinstance(error, PermissionError) or getattr(error, "winerror", None) in (5, 32)


def retry_locked(action: Callable[[], _T], delays: tuple[float, ...] = LOCK_RETRY_DELAYS) -> _T:
    """Run one file operation, repeating it while a brief lock refuses it."""
    for delay in (*delays, None):
        try:
            return action()
        except OSError as error:
            if delay is None or not _transient_lock(error):
                raise
            time.sleep(delay)
    raise AssertionError("unreachable")


def replace_retrying(source: str | os.PathLike[str], destination: str | os.PathLike[str],
                     delays: tuple[float, ...] = LOCK_RETRY_DELAYS) -> None:
    retry_locked(lambda: os.replace(source, destination), delays)


def publish_new(temporary: str | os.PathLike[str], destination: str | os.PathLike[str]) -> None:
    """Publish a completed temporary under a name that must not exist yet.

    Raises FileExistsError rather than replacing anything. On POSIX the
    temporary keeps its own link, so the caller still removes it afterwards.
    """
    if os.name == "nt":
        os.rename(temporary, destination)
    else:
        os.link(temporary, destination)


def _read_only_mode(path: Path) -> int | None:
    if os.name != "nt" or not path.exists():
        return None
    mode = stat.S_IMODE(path.stat().st_mode)
    return None if mode & stat.S_IWRITE else mode


def _atomic_write(path: Path, data: bytes, mode: int | None = None) -> None:
    descriptor, name = tempfile.mkstemp(prefix=".dolly-write-", suffix=".tmp", dir=path.parent)
    temp = Path(name)
    writable = stat.S_IWRITE | stat.S_IREAD
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        if mode is not None:
            os.chmod(temp, mode)
        # Check the attribute first: a read-only file is no lock to wait out.
        original_mode = _read_only_mode(path)
        if original_mode is None:
            try:
                replace_retrying(temp, path)
            except PermissionError:
                original_mode = _read_only_mode(path)
                if original_mode is None:
                    raise  # Not read-only: a lock that outlasted the retries.
        if original_mode is not None:
            os.chmod(path, writable)
            try:
                replace_retrying(temp, path)
            except BaseException:
                try:
                    os.chmod(path, original_mode)
                except OSError:
                    pass
                raise
    finally:
        try:
            if temp.exists():
                os.chmod(temp, writable)
                temp.unlink()
        except OSError:
            pass  # A locked leftover must not hide the real write result.


def _plain_path(path: Path) -> bool:
    info = path.lstat()
    if stat.S_ISLNK(info.st_mode):
        return False
    if not getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400):
        return True
    return os.path.normcase(os.path.realpath(path)) == os.path.normcase(os.path.abspath(path))


def _plain_ancestors(path: Path) -> bool:
    return all(_plain_path(parent) for parent in (path, *path.parents))


SHOT_EXTENSION = ".dolly.json"
LEGACY_SHOT_EXTENSION = ".json"
MAX_TEMPLATE_DEPTH = 4
MAX_TEMPLATE_LENGTH = 180
MAX_WINDOWS_FILE_PATH = 259

OUTPUT_TEMPLATE_TOKENS = frozenset((
    "demo", "match", "shot", "hero", "tick", "pass", "res", "fps", "date", "take",
))

DEFAULT_OUTPUT_TEMPLATE = "Dolly_{shot}_{date}"

OUTPUT_TEMPLATE_PRESETS: tuple[tuple[str, str], ...] = (
    ("Standard (Dolly default)", DEFAULT_OUTPUT_TEMPLATE),
    ("Categorized by shot", "{shot}/{shot}_{date}_{take}"),
    ("By match & shot", "{match}/{shot}_{tick}_{fps}fps_{take}"),
    ("By demo & hero", "{demo}/{hero}_{shot}_{res}_{fps}fps_{take}"),
    ("Per-pass studio", "{shot}_{date}/{pass}/{shot}_{res}_{fps}fps_{take}"),
)

OUTPUT_TEMPLATE_BY_LABEL = {label: tpl for label, tpl in OUTPUT_TEMPLATE_PRESETS}

_BAD_SEGMENT_CHARS = re.compile(r'[<>:"/\\|?*\x00-\x1f\x7f\ud800-\udfff]')
_WINDOWS_RESERVED_NAMES = frozenset((
    "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$",
    *(f"{port}{num}" for port in ("COM", "LPT") for num in "0123456789¹²³"),
))

SAVE_CATEGORY_SUBDIRS: dict[str, tuple[str, ...]] = {
    "replay": ("Shots", "Replay"),
    "stage": ("Shots", "Stage"),
    "pack": ("ShotPacks",),
    "exports": ("Exports",),
}


def sanitize_path_segment(value: object, fallback: str = "item", *, max_len: int = 80) -> str:
    raw = "" if value is None else str(value)
    cleaned = _BAD_SEGMENT_CHARS.sub("_", raw)
    while ".." in cleaned:
        cleaned = cleaned.replace("..", "_")
    cleaned = cleaned.strip(" .")
    if max_len > 0 and len(cleaned) > max_len:
        cleaned = cleaned[:max_len].rstrip(" .")
    if not cleaned:
        cleaned = fallback
    base = cleaned.split(".", 1)[0].rstrip(" ").upper()
    if base in _WINDOWS_RESERVED_NAMES:
        cleaned = f"_{cleaned}"
    return cleaned


def validate_output_template(template: str) -> str:
    if not isinstance(template, str):
        raise ValueError("Output path template must be text.")
    text = template.strip().replace("\\", "/")
    if not text:
        raise ValueError("Output path template cannot be empty.")
    if len(text) > MAX_TEMPLATE_LENGTH:
        raise ValueError(f"Output path template exceeds {MAX_TEMPLATE_LENGTH} characters.")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or "\ud800" <= ch <= "\udfff" for ch in text):
        raise ValueError("Output path template contains illegal control characters.")
    if text.startswith("/") or ":" in text:
        raise ValueError("Output path template must be relative without drive prefixes.")

    segments = text.split("/")
    if len(segments) > MAX_TEMPLATE_DEPTH:
        raise ValueError(f"Output path template can nest at most {MAX_TEMPLATE_DEPTH} path levels.")

    formatter = string.Formatter()
    norm_segments: list[str] = []
    for seg in segments:
        if not seg or seg in (".", "..") or ".." in seg:
            raise ValueError(f"Unsafe path segment in output template: {seg!r}")
        if seg.endswith((" ", ".")):
            raise ValueError(f"Output template segment cannot end with a space or dot: {seg!r}")
        try:
            parsed = list(formatter.parse(seg))
        except ValueError as exc:
            raise ValueError(f"Malformed placeholder in output template: {exc}") from exc
        static_only = []
        for literal, field_name, format_spec, conversion in parsed:
            if any(ch in '<>:"|?*' for ch in literal):
                raise ValueError(f"Illegal filename character in output template segment: {seg!r}")
            static_only.append(literal)
            if field_name is not None:
                if conversion is not None or format_spec:
                    raise ValueError(f"Token {{{field_name}}} does not allow format specifiers or conversions.")
                if field_name not in OUTPUT_TEMPLATE_TOKENS:
                    allowed = ", ".join(sorted(OUTPUT_TEMPLATE_TOKENS))
                    raise ValueError(f"Unknown output template token {{{field_name}}}; allowed: {allowed}.")
        if len(parsed) == 1 and parsed[0][1] is None:
            if seg.split(".", 1)[0].rstrip(" ").upper() in _WINDOWS_RESERVED_NAMES:
                raise ValueError(f"Reserved Windows name is not allowed in output template: {seg!r}")
        norm_segments.append(seg)
    return "/".join(norm_segments)


def resolve_output_template(
    template: str,
    base_dir: str | Path,
    context: Mapping[str, object],
    *,
    suffix: str = ".mp4",
    auto_take: bool = True,
    max_takes: int = 999,
) -> Path:
    normalized = validate_output_template(template)
    root = Path(base_dir).expanduser().resolve()
    clean_suffix = str(suffix or ".mp4").strip()
    if not clean_suffix.startswith(".") or any(ch in '<>:"/\\|?*' for ch in clean_suffix):
        raise ValueError(f"Invalid output suffix: {suffix!r}")

    defaults = {
        "demo": "replay",
        "match": "match",
        "shot": "shot",
        "hero": "hero",
        "tick": "0",
        "pass": "color",
        "res": "1080p",
        "fps": "60",
        "date": "undated",
        "take": "t01",
    }
    values: dict[str, str] = {}
    for token, fallback in defaults.items():
        raw = context.get(token)
        if raw is None or str(raw).strip() == "":
            values[token] = fallback
        else:
            values[token] = sanitize_path_segment(raw, fallback=fallback, max_len=64)

    uses_take = "{take}" in normalized
    formatter = string.Formatter()

    def _build(take_index: int) -> Path:
        step_values = dict(values)
        if auto_take and uses_take:
            step_values["take"] = f"t{take_index:02d}"
        parts: list[str] = []
        for idx, seg in enumerate(normalized.split("/")):
            rendered = "".join(
                lit + (step_values[fname] if fname is not None else "")
                for lit, fname, _spec, _conv in formatter.parse(seg)
            )
            fallback = "shot" if idx == len(normalized.split("/")) - 1 else "dir"
            parts.append(sanitize_path_segment(rendered, fallback=fallback, max_len=80))
        if not uses_take and auto_take and take_index > 1:
            parts[-1] = sanitize_path_segment(f"{parts[-1]}_{take_index}", fallback="shot", max_len=84)
        parts[-1] = parts[-1] + clean_suffix
        candidate = root.joinpath(*parts)
        try:
            candidate.resolve().relative_to(root)
        except ValueError as exc:
            raise ValueError("Resolved output path escapes the export folder.") from exc
        if len(str(candidate)) > MAX_WINDOWS_FILE_PATH:
            raise ValueError(
                f"Resolved output path is too long for Windows ({len(str(candidate))} > {MAX_WINDOWS_FILE_PATH}): {candidate}"
            )
        return candidate

    def _taken(path: Path) -> bool:
        partial = path.with_name(path.stem + ".partial" + path.suffix)
        return path.exists() or path.is_symlink() or partial.exists() or partial.is_symlink()

    if not auto_take:
        return _build(1)
    for take_index in range(1, max(2, int(max_takes)) + 1):
        candidate = _build(take_index)
        if not _taken(candidate):
            return candidate
    raise ValueError("Could not find an unused take number inside the export folder.")


def _windows_known_folder_documents() -> Path | None:
    if os.name != "nt":
        return None
    try:
        import ctypes
        from ctypes import wintypes

        class _GUID(ctypes.Structure):
            _fields_ = [
                ("Data1", wintypes.DWORD),
                ("Data2", wintypes.WORD),
                ("Data3", wintypes.WORD),
                ("Data4", ctypes.c_ubyte * 8),
            ]

        # FOLDERID_Documents {FDD39AD0-238F-46AF-ADB4-6C85480369C7}
        folder_id = _GUID(
            0xFDD39AD0, 0x238F, 0x46AF,
            (ctypes.c_ubyte * 8)(0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7),
        )
        shell32 = ctypes.WinDLL("shell32")
        ole32 = ctypes.WinDLL("ole32")
        shell32.SHGetKnownFolderPath.argtypes = [
            ctypes.POINTER(_GUID), wintypes.DWORD, wintypes.HANDLE,
            ctypes.POINTER(ctypes.c_wchar_p),
        ]
        shell32.SHGetKnownFolderPath.restype = ctypes.c_long
        ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
        ole32.CoTaskMemFree.restype = None
        ptr = ctypes.c_wchar_p()
        hr = shell32.SHGetKnownFolderPath(ctypes.byref(folder_id), 0, None, ctypes.byref(ptr))
        if hr != 0 or not ptr.value:
            return None
        try:
            resolved = Path(ptr.value)
        finally:
            ole32.CoTaskMemFree(ptr)
        return resolved if resolved.is_dir() else None
    except Exception:
        return None


def _fallback_local_save_root() -> Path:
    base = os.environ.get("LOCALAPPDATA")
    if base:
        return Path(base) / "DeadlockDolly"
    return Path.home() / "DeadlockDolly"


def categorized_save_root(base_root: str | Path | None = None) -> Path:
    if base_root is not None:
        return Path(base_root).expanduser()
    docs = _windows_known_folder_documents()
    if docs is None:
        candidate = Path.home() / "Documents"
        docs = candidate if candidate.is_dir() else None
    anchor = docs if docs is not None else Path.home()
    return anchor / "DeadlockDolly"


def categorized_save_dir(category: str, *, base_root: str | Path | None = None,
                         create: bool = True) -> Path:
    key = str(category or "").strip().casefold()
    if key not in SAVE_CATEGORY_SUBDIRS:
        raise ValueError(f"Unknown save category {category!r}; expected {', '.join(sorted(SAVE_CATEGORY_SUBDIRS))}.")
    folder = categorized_save_root(base_root).joinpath(*SAVE_CATEGORY_SUBDIRS[key])
    if create:
        try:
            folder.mkdir(parents=True, exist_ok=True)
        except OSError:
            if base_root is not None:
                raise
            # Controlled Folder Access or read-only redirected Documents: fall
            # back to %LOCALAPPDATA%\DeadlockDolly so saving never fails.
            folder = _fallback_local_save_root().joinpath(*SAVE_CATEGORY_SUBDIRS[key])
            folder.mkdir(parents=True, exist_ok=True)
    return folder


def suggest_shot_filename(name: str, *, pack: bool = False) -> str:
    stem = sanitize_path_segment(name, fallback="shot", max_len=80)
    for ext in (SHOT_EXTENSION, LEGACY_SHOT_EXTENSION, ".dlypack"):
        if stem.casefold().endswith(ext):
            stem = stem[:-len(ext)].rstrip(" .") or "shot"
    return stem + (".dlypack" if pack else SHOT_EXTENSION)
