"""Per-demo replay workspace (B-12): loop region, bookmarks, resume tick and more.

One JSON file per replay under ``%APPDATA%\\DeadlockDolly\\demo_workspaces``,
named by a content key (``demo_key``) so a renamed or moved ``.dem`` finds its
workspace again. Nothing here ever writes beside a replay: the replays folder
is only read (the ``.dem`` fingerprint) and, once, cleaned of a legacy
``<demo>.dolly-demo.json`` after it was imported.

This module is pure: no controller, no UI. Every transform returns a new,
validated ``DemoWorkspace`` or raises ``ValueError`` with a user-facing
message.
"""
from __future__ import annotations

from dataclasses import dataclass, field, replace
from datetime import datetime, timezone
import hashlib
import json
import logging
import math
import os
from pathlib import Path
import re
import shutil
import tempfile
import threading
from typing import Any, NamedTuple

from .fast_replay import FILTER_MASK
from .file_ops import publish_new, replace_retrying, retry_locked
from .fx_filter import FX_FILTER_DEFAULT, MAX_HIDDEN, FxFilter, valid_path
from .render_history import (
    MAX_ENTRIES as MAX_RENDER_HISTORY,
    RenderTakeEntry,
    add_entry as _add_render_history_entry,
    parse_history as _parse_render_history,
    validate_history as _validate_render_history,
)
from .settings import _unique_object, settings_path

LOG = logging.getLogger("dolly.demo_workspace")

FORMAT = "dolly-demo-workspace"
VERSION = 1
INDEX_FORMAT = "dolly-demo-workspace-index"
MAX_WORKSPACE_BYTES = 64 * 1024
MAX_INDEX_BYTES = 256 * 1024
MAX_INDEX_ENTRIES = 512
MAX_MARKERS = 32
MAX_MARKER_LABEL_BYTES = 32
MARKER_COLORS = 8
MAX_RECENT_SHOTS = 8
MAX_SHOT_PATH = 512
MAX_NOTES_CHARS = 4000
MAX_HERO_RENAMES = 32
MAX_RENAME_CHARS = 64
MAX_NAME_CHARS = 260
MAX_TICK = 0x7FFFFFFF
KEY_SAMPLE = 65536
MAX_BACKUPS = 4
# The shortest loop the seek path can run without thrashing.
MIN_LOOP_TICKS = 16
# controller.MIN_SAFE_SEEK_TICK: tick 0 is never a seek target.
MIN_LOOP_TICK = 1
# A resume offer is only kept this far from either end of the replay.
RESUME_GUARD_SECONDS = 5.0

_KEY_RE = re.compile(r"[0-9a-f]{24}(?:-[0-9a-f]{8})?")
_SHA_RE = re.compile(r"[0-9a-f]{64}")
_UPDATED_RE = re.compile(r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z")
_TOP_KEYS = frozenset(("format", "version", "demo", "updated", "loop", "markers", "last_tick",
                       "hide_mask", "fx_filter", "recent_shots", "notes", "hero_renames",
                       "render_history"))
_REQUIRED_TOP_KEYS = _TOP_KEYS - frozenset(("render_history",))
_DEMO_KEYS = frozenset(("key", "name", "size", "sha256", "total_ticks", "tick_rate"))


class _Keep:
    def __repr__(self) -> str:
        return "KEEP"


KEEP: Any = _Keep()

_LOCK = threading.RLock()
# Workspace files whose last load failed (malformed, oversized or unreadable):
# the next save backs them up first.
_UNREAD: set[str] = set()
_KEY_CACHE: dict[tuple[str, int, int], str] = {}
_INDEX_CACHE: dict[str, Any] = {}


# Validation helpers ------------------------------------------------------------------

def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _tick_ok(value: Any) -> bool:
    return _is_int(value) and 0 <= value <= MAX_TICK


def _has_control(text: str, allowed: str = "") -> bool:
    return any((ord(ch) < 32 or ord(ch) == 127) and ch not in allowed for ch in text)


def clean_label(label: Any) -> str:
    """A bookmark label: control characters dropped, trimmed, at most 32 UTF-8
    bytes (cut on a code-point boundary)."""
    text = "".join(ch for ch in str(label or "") if not _has_control(ch)).strip()
    data = text.encode("utf-8")
    if len(data) > MAX_MARKER_LABEL_BYTES:
        cut = MAX_MARKER_LABEL_BYTES
        while cut > 0 and (data[cut] & 0xC0) == 0x80:
            cut -= 1
        text = data[:cut].decode("utf-8").strip()
    return text


def _valid_shot(path: Any) -> bool:
    return (isinstance(path, str) and 1 <= len(path) <= MAX_SHOT_PATH and not _has_control(path)
            and path.lower().endswith(".json") and _absolute(path))


def _absolute(path: str) -> bool:
    return os.path.isabs(path) or bool(re.match(r"^[A-Za-z]:[\\/]", path)) or path.startswith("\\\\")


def _now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def format_time(seconds: float) -> str:
    """``12:34`` (or ``1:02:03`` past an hour)."""
    total = max(0, int(seconds))
    hours, rest = divmod(total, 3600)
    minutes, secs = divmod(rest, 60)
    return f"{hours}:{minutes:02d}:{secs:02d}" if hours else f"{minutes}:{secs:02d}"


# Model -------------------------------------------------------------------------------

@dataclass(frozen=True)
class Marker:
    tick: int
    label: str
    color: int = 0

    def to_dict(self) -> dict:
        return {"tick": int(self.tick), "label": str(self.label), "color": int(self.color)}


@dataclass(frozen=True)
class DemoWorkspace:
    key: str = ""
    name: str = ""
    size: int = 0
    sha256: str = ""
    total_ticks: int | None = None
    tick_rate: float | None = None
    updated: str = ""
    loop_in: int | None = None
    loop_out: int | None = None
    loop_enabled: bool = False
    markers: tuple[Marker, ...] = ()
    last_tick: int | None = None
    hide_mask: int = 0
    fx_filter: FxFilter = field(default=FX_FILTER_DEFAULT)
    recent_shots: tuple[str, ...] = ()
    notes: str = ""
    hero_renames: tuple[tuple[str, str], ...] = ()
    render_history: tuple[RenderTakeEntry, ...] = ()

    # Derived ---------------------------------------------------------------------

    @property
    def loop_complete(self) -> bool:
        return (self.loop_in is not None and self.loop_out is not None
                and self.loop_out - self.loop_in >= MIN_LOOP_TICKS)

    @property
    def linked_shots(self) -> tuple[str, ...]:
        """The pre-B-12 name of ``recent_shots``."""
        return self.recent_shots

    def is_empty(self) -> bool:
        """Nothing worth a file (the demo identity alone is not)."""
        return (self.loop_in is None and self.loop_out is None and not self.loop_enabled
                and not self.markers and self.last_tick is None and self.hide_mask == 0
                and self.fx_filter == FX_FILTER_DEFAULT and not self.recent_shots
                and not self.notes.strip() and not self.hero_renames
                and not self.render_history)

    def content(self) -> dict:
        """``to_dict`` without the ``updated`` stamp (what decides a save)."""
        data = self.to_dict()
        data.pop("updated", None)
        return data

    # Serialization ---------------------------------------------------------------

    def to_dict(self) -> dict:
        return {
            "format": FORMAT,
            "version": VERSION,
            "demo": {"key": self.key, "name": self.name, "size": int(self.size),
                     "sha256": self.sha256, "total_ticks": self.total_ticks,
                     "tick_rate": self.tick_rate},
            "updated": self.updated or _now(),
            "loop": {"in_tick": self.loop_in, "out_tick": self.loop_out,
                     "enabled": bool(self.loop_enabled)},
            "markers": [m.to_dict() for m in self.markers],
            "last_tick": self.last_tick,
            "hide_mask": int(self.hide_mask),
            "fx_filter": self.fx_filter.to_dict(),
            "recent_shots": list(self.recent_shots),
            "notes": self.notes,
            "hero_renames": dict(self.hero_renames),
            "render_history": [entry.to_dict() for entry in self.render_history],
        }

    @classmethod
    def from_dict(cls, data: Any, *, key: str | None = None) -> "DemoWorkspace":
        """Strict v1 parse: any violation raises ``ValueError`` (no salvage)."""
        if not isinstance(data, dict):
            raise ValueError("A replay workspace must be a JSON object.")
        keys = set(data)
        if not (_REQUIRED_TOP_KEYS <= keys <= _TOP_KEYS):
            raise ValueError("The replay workspace has missing or unknown fields.")
        if data["format"] != FORMAT or not _is_int(data["version"]) or data["version"] != VERSION:
            raise ValueError("The replay workspace format is not supported.")
        demo = data["demo"]
        if not isinstance(demo, dict) or set(demo) != _DEMO_KEYS:
            raise ValueError("The replay workspace demo has missing or unknown fields.")
        loop = data["loop"]
        if not isinstance(loop, dict) or set(loop) != {"in_tick", "out_tick", "enabled"}:
            raise ValueError("The replay workspace loop has missing or unknown fields.")
        markers = data["markers"]
        if not isinstance(markers, list):
            raise ValueError("Replay bookmarks must be a list.")
        parsed_markers = []
        for entry in markers:
            if not isinstance(entry, dict) or set(entry) != {"tick", "label", "color"}:
                raise ValueError("A replay bookmark has missing or unknown fields.")
            parsed_markers.append(Marker(entry["tick"], entry["label"], entry["color"]))
        fx = data["fx_filter"]
        if not isinstance(fx, dict) or set(fx) != {"hide_all", "hidden"}:
            raise ValueError("The replay workspace FX filter has missing or unknown fields.")
        hidden = fx["hidden"]
        if not isinstance(hidden, list):
            raise ValueError("The replay workspace FX filter is invalid.")
        renames = data["hero_renames"]
        if not isinstance(renames, dict):
            raise ValueError("Hero renames must be an object.")
        shots = data["recent_shots"]
        if not isinstance(shots, list):
            raise ValueError("Recent shots must be a list.")
        parsed_history = (_parse_render_history(data["render_history"])
                          if "render_history" in data else ())
        rate = demo["tick_rate"]
        workspace = cls(
            key=demo["key"], name=demo["name"], size=demo["size"], sha256=demo["sha256"],
            total_ticks=demo["total_ticks"],
            tick_rate=float(rate) if isinstance(rate, (int, float)) and not isinstance(rate, bool) else rate,
            updated=data["updated"], loop_in=loop["in_tick"], loop_out=loop["out_tick"],
            loop_enabled=loop["enabled"], markers=tuple(parsed_markers),
            last_tick=data["last_tick"], hide_mask=data["hide_mask"],
            fx_filter=FxFilter(fx["hide_all"], tuple(hidden)) if all(isinstance(p, str) for p in hidden)
            else FxFilter(fx["hide_all"], ("",)),
            recent_shots=tuple(shots), notes=data["notes"],
            hero_renames=tuple(renames.items()),
            render_history=parsed_history)
        if not isinstance(data["updated"], str) or not _UPDATED_RE.fullmatch(data["updated"]):
            raise ValueError("The replay workspace timestamp is invalid.")
        workspace.validate(key=key)
        return workspace

    def validate(self, *, key: str | None = None) -> "DemoWorkspace":
        # demo
        if not isinstance(self.key, str) or not _KEY_RE.fullmatch(self.key):
            raise ValueError("The replay workspace key is invalid.")
        if key is not None and self.key != key:
            raise ValueError("The replay workspace belongs to another replay.")
        if (not isinstance(self.name, str) or not 1 <= len(self.name) <= MAX_NAME_CHARS
                or _has_control(self.name) or "/" in self.name or "\\" in self.name):
            raise ValueError("The replay workspace demo name is invalid.")
        if not _is_int(self.size) or self.size < 0:
            raise ValueError("The replay workspace demo size is invalid.")
        if not isinstance(self.sha256, str) or (self.sha256 and not _SHA_RE.fullmatch(self.sha256)):
            raise ValueError("The replay workspace SHA-256 is invalid.")
        if self.total_ticks is not None and not (_is_int(self.total_ticks) and 1 <= self.total_ticks <= MAX_TICK):
            raise ValueError("The replay workspace length is invalid.")
        if self.tick_rate is not None and not (isinstance(self.tick_rate, float) and math.isfinite(self.tick_rate)
                                               and 1 < self.tick_rate <= 1024):
            raise ValueError("The replay workspace tick rate is invalid.")
        if not isinstance(self.updated, str) or (self.updated and not _UPDATED_RE.fullmatch(self.updated)):
            raise ValueError("The replay workspace timestamp is invalid.")
        # loop
        for value in (self.loop_in, self.loop_out):
            if value is not None and not _tick_ok(value):
                raise ValueError("A loop point is not a valid replay tick.")
        if self.loop_in is not None and self.loop_out is not None \
                and self.loop_out - self.loop_in < MIN_LOOP_TICKS:
            raise ValueError(f"Loop region must be at least {MIN_LOOP_TICKS} ticks.")
        if type(self.loop_enabled) is not bool:
            raise ValueError("The loop toggle must be on or off.")
        if self.loop_enabled and not self.loop_complete:
            raise ValueError("Set In ([) and Out (]) first.")
        # markers
        if not isinstance(self.markers, tuple) or len(self.markers) > MAX_MARKERS:
            raise ValueError(f"A replay keeps at most {MAX_MARKERS} bookmarks.")
        previous = -1
        for marker in self.markers:
            if not isinstance(marker, Marker) or not _tick_ok(marker.tick) or marker.tick <= previous:
                raise ValueError("Bookmarks must have unique, ascending replay ticks.")
            previous = marker.tick
            label = marker.label
            if (not isinstance(label, str) or not label.strip() or _has_control(label)
                    or len(label.encode("utf-8")) > MAX_MARKER_LABEL_BYTES):
                raise ValueError("A bookmark label is empty or longer than 32 bytes.")
            if not _is_int(marker.color) or not 0 <= marker.color < MARKER_COLORS:
                raise ValueError("A bookmark colour is out of range.")
        if self.last_tick is not None and not _tick_ok(self.last_tick):
            raise ValueError("The resume tick is invalid.")
        if not _is_int(self.hide_mask) or self.hide_mask & ~FILTER_MASK or self.hide_mask < 0:
            raise ValueError("The replay entity filter is invalid.")
        if not isinstance(self.fx_filter, FxFilter) or self.fx_filter.solo:
            raise ValueError("The replay FX filter is invalid.")
        if type(self.fx_filter.hide_all) is not bool or not isinstance(self.fx_filter.hidden, tuple) \
                or len(self.fx_filter.hidden) > MAX_HIDDEN \
                or any(not valid_path(p) for p in self.fx_filter.hidden) \
                or tuple(sorted(set(self.fx_filter.hidden))) != self.fx_filter.hidden:
            raise ValueError("The replay FX filter is invalid.")
        if (not isinstance(self.recent_shots, tuple) or len(self.recent_shots) > MAX_RECENT_SHOTS
                or len(set(self.recent_shots)) != len(self.recent_shots)
                or any(not _valid_shot(p) for p in self.recent_shots)):
            raise ValueError("The replay's recent shots are invalid.")
        if (not isinstance(self.notes, str) or len(self.notes) > MAX_NOTES_CHARS
                or _has_control(self.notes, "\n\t")):
            raise ValueError("Replay notes are invalid.")
        if not isinstance(self.hero_renames, tuple) or len(self.hero_renames) > MAX_HERO_RENAMES:
            raise ValueError("Hero renames are invalid.")
        for pair in self.hero_renames:
            if (not isinstance(pair, tuple) or len(pair) != 2
                    or any(not isinstance(v, str) or not 1 <= len(v) <= MAX_RENAME_CHARS or _has_control(v)
                           for v in pair)):
                raise ValueError("Hero renames are invalid.")
        if len({k for k, _ in self.hero_renames}) != len(self.hero_renames):
            raise ValueError("Hero renames are invalid.")
        _validate_render_history(self.render_history)
        return self


class Loaded(NamedTuple):
    workspace: DemoWorkspace
    key: str
    state: str  # "ok" | "missing" | "invalid" | "newer"


# Location and key --------------------------------------------------------------------

def workspace_dir() -> Path:
    return settings_path().parent / "demo_workspaces"


def workspace_path(key: str) -> Path:
    if not isinstance(key, str) or not _KEY_RE.fullmatch(key):
        raise ValueError("The replay workspace key is invalid.")
    return workspace_dir() / f"{key}.json"


def demo_key(path) -> str:
    """Size plus the first and last 64 KiB: stable across a rename or move."""
    demo = Path(path)
    if demo.is_symlink():
        raise ValueError("Replay workspaces are not kept for linked replay files.")
    absolute = os.path.normcase(os.path.abspath(demo))
    info = demo.stat()
    cache_key = (absolute, int(info.st_size), int(info.st_mtime_ns))
    cached = _KEY_CACHE.get(cache_key)
    if cached is not None:
        return cached
    size = int(info.st_size)
    digest = hashlib.sha256(b"dolly-demo-key-v1" + size.to_bytes(8, "little"))
    with open(demo, "rb") as handle:
        digest.update(handle.read(min(KEY_SAMPLE, size)))
        tail = min(KEY_SAMPLE, max(0, size - KEY_SAMPLE))
        if tail:
            handle.seek(size - tail)
            digest.update(handle.read(tail))
    key = digest.hexdigest()[:24]
    if len(_KEY_CACHE) > 1024:
        _KEY_CACHE.clear()
    _KEY_CACHE[cache_key] = key
    return key


def _norm(path: Path) -> str:
    return os.path.normcase(os.path.abspath(path))


# Load --------------------------------------------------------------------------------

def _read_bounded(path: Path, limit: int) -> bytes:
    def read() -> bytes:
        with path.open("rb") as handle:
            return handle.read(limit + 1)
    return retry_locked(read)


def _decode(data: bytes, key: str) -> tuple[DemoWorkspace | None, str]:
    """``(workspace, state)``: ``ok`` / ``newer`` / ``invalid``."""
    if len(data) > MAX_WORKSPACE_BYTES:
        return None, "invalid"
    try:
        raw = json.loads(data.decode("utf-8"), object_pairs_hook=_unique_object)
    except (UnicodeDecodeError, ValueError, RecursionError):
        return None, "invalid"
    if (isinstance(raw, dict) and raw.get("format") == FORMAT and _is_int(raw.get("version"))
            and raw["version"] > VERSION):
        return None, "newer"
    try:
        return DemoWorkspace.from_dict(raw, key=key), "ok"
    except (ValueError, TypeError):
        return None, "invalid"


def _identity(workspace: DemoWorkspace, key: str, demo: Path, size: int, sha256: str) -> DemoWorkspace:
    name = demo.name if 1 <= len(demo.name) <= MAX_NAME_CHARS else workspace.name or "replay.dem"
    return replace(workspace, key=key, name=name, size=size,
                   sha256=workspace.sha256 or sha256)


def load(demo_path, *, sha256: str = "") -> Loaded:
    """The workspace for ``demo_path`` (an empty one when there is none yet).

    ``state`` is ``ok``, ``missing``, ``invalid`` (malformed file: an empty
    workspace, and the next save backs the file up first) or ``newer`` (a
    later Dolly wrote it: read-only, never written).
    """
    demo = Path(demo_path)
    key = demo_key(demo)
    size = int(demo.stat().st_size)
    sha256 = sha256 if isinstance(sha256, str) and _SHA_RE.fullmatch(sha256 or "") else ""
    loaded = _load_key(key, demo, size, sha256)
    stored = loaded.workspace.sha256
    if loaded.state == "ok" and sha256 and stored and stored != sha256:
        # Same fingerprint, different file: never share that workspace.
        loaded = _load_key(f"{key}-{sha256[:8]}", demo, size, sha256)
    if loaded.state == "missing" and not loaded.key.count("-"):
        imported = _import_legacy(demo, loaded.key, size, sha256)
        if imported is not None:
            return imported
    return loaded


def _load_key(key: str, demo: Path, size: int, sha256: str) -> Loaded:
    path = workspace_path(key)
    empty = _identity(DemoWorkspace(), key, demo, size, sha256)
    with _LOCK:
        try:
            data = _read_bounded(path, MAX_WORKSPACE_BYTES)
        except FileNotFoundError:
            return Loaded(empty, key, "missing")
        except OSError as exc:
            LOG.warning("Replay workspace could not be read (%s): %s", path, exc)
            _UNREAD.add(_norm(path))
            return Loaded(empty, key, "invalid")
        workspace, state = _decode(data, key)
        if state == "newer":
            LOG.warning("Replay workspace %s was saved by a newer Dolly; it is read-only here.", path)
            return Loaded(empty, key, "newer")
        if workspace is None:
            LOG.warning("Replay workspace %s is invalid; starting empty. It is backed up on the next save.",
                        path)
            _UNREAD.add(_norm(path))
            return Loaded(empty, key, "invalid")
        _UNREAD.discard(_norm(path))
    return Loaded(_identity(workspace, key, demo, size, sha256), key, "ok")


# Save --------------------------------------------------------------------------------

def _backup_invalid(target: Path) -> bool:
    """Copy unreadable or invalid content aside before it is replaced.

    Returns False when the existing file already holds the same content (the
    save can be skipped is decided by the caller). Raises when a backup that
    is needed cannot be made, or when the file belongs to a newer Dolly.
    """
    unread = _norm(target) in _UNREAD
    try:
        data = _read_bounded(target, MAX_WORKSPACE_BYTES)
    except FileNotFoundError:
        return True
    key = target.stem
    workspace, state = _decode(data, key)
    if state == "newer":
        raise ValueError("This replay workspace was saved by a newer Dolly; it is left unchanged.")
    if workspace is not None and not unread:
        return True
    staging: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(mode="wb", dir=target.parent, prefix=target.name + ".",
                                         suffix=".invalid.tmp", delete=False) as destination:
            staging = Path(destination.name)
            with target.open("rb") as source:
                shutil.copyfileobj(source, destination)
            destination.flush()
            os.fsync(destination.fileno())
        publish_new(staging, staging.with_suffix(""))
    finally:
        if staging is not None:
            try:
                staging.unlink(missing_ok=True)
            except OSError:
                pass
    _UNREAD.discard(_norm(target))
    _prune_backups(target)
    return True


def _prune_backups(target: Path) -> None:
    backups = sorted(target.parent.glob(target.name + ".*.invalid"),
                     key=lambda p: (p.stat().st_mtime_ns, p.name))
    for stale in backups[:-MAX_BACKUPS] if len(backups) > MAX_BACKUPS else ():
        try:
            stale.unlink()
        except OSError:
            LOG.debug("Could not remove an old workspace backup %s", stale, exc_info=True)


def _existing_content(target: Path) -> dict | None:
    try:
        data = _read_bounded(target, MAX_WORKSPACE_BYTES)
    except OSError:
        return None
    workspace, state = _decode(data, target.stem)
    return workspace.content() if state == "ok" and workspace is not None else None


def save(key: str, workspace: DemoWorkspace) -> DemoWorkspace:
    """Atomically write ``workspace`` (deleting the file when it is empty).

    Returns the workspace as stored (with its ``updated`` stamp). Raises
    ``OSError`` / ``ValueError``; the previous file is then left in place.
    """
    target = workspace_path(key)
    if workspace.key != key:
        workspace = replace(workspace, key=key)
    workspace.validate(key=key)
    with _LOCK:
        if workspace.is_empty():
            if target.exists():
                _backup_invalid(target)
                try:
                    target.unlink()
                except FileNotFoundError:
                    pass
            _update_index(key, None)
            return workspace
        if _norm(target) not in _UNREAD and _existing_content(target) == workspace.content():
            return workspace
        stored = replace(workspace, updated=_now())
        payload = (json.dumps(stored.to_dict(), indent=2, ensure_ascii=False) + "\n").encode("utf-8")
        if len(payload) > MAX_WORKSPACE_BYTES:
            raise ValueError("The replay workspace is larger than 64 KiB.")
        directory = workspace_dir()
        directory.mkdir(parents=True, exist_ok=True)
        _backup_invalid(target)
        fd, tmp_name = tempfile.mkstemp(prefix=f"{key}.", suffix=".tmp", dir=str(directory))
        try:
            with os.fdopen(fd, "wb") as handle:
                handle.write(payload)
                handle.flush()
                os.fsync(handle.fileno())
            replace_retrying(tmp_name, target)
        except BaseException:
            try:
                os.unlink(tmp_name)
            except OSError:
                pass
            raise
        _UNREAD.discard(_norm(target))
        _update_index(key, stored)
        return stored


# Transforms --------------------------------------------------------------------------

def _clamp_tick(tick: int, total_ticks: int | None) -> int:
    if isinstance(tick, bool) or not isinstance(tick, (int, float)) or not math.isfinite(tick) \
            or tick != int(tick):
        raise ValueError("Choose a whole replay tick.")
    high = MAX_TICK if total_ticks is None else max(MIN_LOOP_TICK, int(total_ticks) - 1)
    return max(MIN_LOOP_TICK, min(high, int(tick)))


def with_loop(ws: DemoWorkspace, *, in_tick: Any = KEEP, out_tick: Any = KEEP, enabled: Any = KEEP,
              total_ticks: int | None = None) -> DemoWorkspace:
    """Set or clear the loop points and toggle (the one place the rules live).

    Setting In at or after Out clears Out (and Out at or before In clears In);
    completing a region auto-enables it once; clearing a point disables it.
    """
    was_complete = ws.loop_complete
    new_in, new_out = ws.loop_in, ws.loop_out
    both = in_tick is not KEEP and out_tick is not KEEP
    if in_tick is not KEEP:
        new_in = None if in_tick is None else _clamp_tick(in_tick, total_ticks)
    if out_tick is not KEEP:
        new_out = None if out_tick is None else _clamp_tick(out_tick, total_ticks)
    if new_in is not None and new_out is not None and new_out <= new_in:
        if both:
            raise ValueError("Loop Out must come after In.")
        if in_tick is not KEEP:
            new_out = None
        else:
            new_in = None
    if new_in is not None and new_out is not None and new_out - new_in < MIN_LOOP_TICKS:
        raise ValueError(f"Loop region must be at least {MIN_LOOP_TICKS} ticks.")
    complete = new_in is not None and new_out is not None
    if enabled is KEEP:
        new_enabled = ws.loop_enabled and complete
        if complete and not was_complete and (in_tick is not KEEP or out_tick is not KEEP):
            new_enabled = True
    else:
        new_enabled = bool(enabled)
        if new_enabled and not complete:
            raise ValueError("Set In ([) and Out (]) first.")
    if not complete:
        new_enabled = False
    return replace(ws, loop_in=new_in, loop_out=new_out, loop_enabled=new_enabled).validate()


def auto_label(ws: DemoWorkspace) -> str:
    used = set()
    for marker in ws.markers:
        match = re.fullmatch(r"Mark (\d+)", marker.label)
        if match:
            used.add(int(match.group(1)))
    number = 1
    while number in used:
        number += 1
    return f"Mark {number}"


def with_marker(ws: DemoWorkspace, tick: int, label: str = "", color: int = 0) -> DemoWorkspace:
    if not _tick_ok(tick):
        raise ValueError("Bookmark tick must be a whole non-negative replay tick.")
    if not _is_int(color) or not 0 <= color < MARKER_COLORS:
        raise ValueError("Choose one of the eight bookmark colours.")
    by_tick = {m.tick: m for m in ws.markers}
    clean = clean_label(label)
    if not clean:
        clean = by_tick[tick].label if tick in by_tick else auto_label(ws)
    if tick not in by_tick and len(by_tick) >= MAX_MARKERS:
        raise ValueError(f"A replay keeps at most {MAX_MARKERS} bookmarks.")
    by_tick[tick] = Marker(int(tick), clean, int(color))
    return replace(ws, markers=tuple(by_tick[t] for t in sorted(by_tick))).validate()


def without_marker(ws: DemoWorkspace, tick: int) -> DemoWorkspace:
    return replace(ws, markers=tuple(m for m in ws.markers if m.tick != int(tick))).validate()


def resume_tick_for(tick: Any, *, total_ticks: int | None, tick_rate: float | None) -> int | None:
    """``tick`` when it is at least 5 s from both ends of the replay, else None."""
    if not _tick_ok(tick) or not tick_rate or tick_rate <= 0:
        return None
    seconds = tick / float(tick_rate)
    if seconds < RESUME_GUARD_SECONDS:
        return None
    if total_ticks is not None and seconds > total_ticks / float(tick_rate) - RESUME_GUARD_SECONDS:
        return None
    return int(tick)


def with_last_tick(ws: DemoWorkspace, tick: Any, *, total_ticks: int | None,
                   tick_rate: float | None) -> DemoWorkspace:
    return replace(ws, last_tick=resume_tick_for(tick, total_ticks=total_ticks,
                                                 tick_rate=tick_rate)).validate()


def with_fx_filter(ws: DemoWorkspace, fx: FxFilter) -> DemoWorkspace:
    if not isinstance(fx, FxFilter):
        raise ValueError("The FX filter is invalid.")
    return replace(ws, fx_filter=fx.saved).validate()


def with_recent_shot(ws: DemoWorkspace, path: Any) -> DemoWorkspace:
    """Push a saved shot to the front (an invalid path leaves ``ws`` as is)."""
    clean = str(path or "").strip()
    if not _valid_shot(clean):
        return ws
    items = [clean] + [p for p in ws.recent_shots if os.path.normcase(p) != os.path.normcase(clean)]
    return replace(ws, recent_shots=tuple(items[:MAX_RECENT_SHOTS])).validate()


def without_missing_shots(ws: DemoWorkspace) -> DemoWorkspace:
    kept = tuple(p for p in ws.recent_shots if Path(p).is_file())
    return ws if kept == ws.recent_shots else replace(ws, recent_shots=kept)


def with_notes(ws: DemoWorkspace, text: Any) -> DemoWorkspace:
    raw = str(text or "").replace("\r\n", "\n").replace("\r", "\n")
    notes = "".join(ch for ch in raw if not _has_control(ch, "\n\t"))[:MAX_NOTES_CHARS]
    return replace(ws, notes=notes).validate()


def with_hide_mask(ws: DemoWorkspace, mask: int) -> DemoWorkspace:
    if not _is_int(mask) or mask & ~FILTER_MASK or mask < 0:
        raise ValueError("Unknown entity filter.")
    return replace(ws, hide_mask=int(mask)).validate()


def with_render_take(ws: DemoWorkspace, entry: RenderTakeEntry | dict[str, Any]) -> DemoWorkspace:
    """Append a completed render take with FIFO cap 20 (L1-06)."""
    updated = _add_render_history_entry(ws.render_history, entry, max_entries=MAX_RENDER_HISTORY)
    return replace(ws, render_history=updated).validate()


def without_render_history(ws: DemoWorkspace) -> DemoWorkspace:
    """Clear all saved render takes for this replay workspace."""
    return replace(ws, render_history=()).validate()


def with_demo(ws: DemoWorkspace, *, total_ticks: Any = None, tick_rate: Any = None,
              sha256: str = "") -> DemoWorkspace:
    """Record the replay length / rate / SHA-256 once they are known."""
    changes: dict[str, Any] = {}
    if _is_int(total_ticks) and 1 <= total_ticks <= MAX_TICK:
        changes["total_ticks"] = int(total_ticks)
    if isinstance(tick_rate, (int, float)) and not isinstance(tick_rate, bool) \
            and math.isfinite(tick_rate) and 1 < tick_rate <= 1024:
        changes["tick_rate"] = float(tick_rate)
    if isinstance(sha256, str) and _SHA_RE.fullmatch(sha256):
        changes["sha256"] = sha256
    return replace(ws, **changes) if changes else ws


# Summary and library index -----------------------------------------------------------

def _badge(loop: bool, markers: int, shots: int, resume_seconds: float | None) -> str:
    parts = []
    if loop:
        parts.append("Loop")
    if markers:
        parts.append(f"{markers} marker" + ("" if markers == 1 else "s"))
    if shots:
        parts.append(f"{shots} shot" + ("" if shots == 1 else "s"))
    if not parts and resume_seconds is not None:
        parts.append("Resume " + format_time(resume_seconds))
    return " · ".join(parts)


def _resume_seconds(ws: DemoWorkspace) -> float | None:
    if ws.last_tick is None:
        return None
    rate = ws.tick_rate or 64.0
    return ws.last_tick / rate


def summary(ws: DemoWorkspace) -> str:
    """``Loop · 3 markers · 2 shots`` ("" when there is nothing to show)."""
    return _badge(ws.loop_complete, len(ws.markers), len(ws.recent_shots), _resume_seconds(ws))


def index_path() -> Path:
    return workspace_dir() / "index.json"


def read_index() -> dict[str, dict]:
    """The library index (an unreadable index is treated as empty)."""
    with _LOCK:
        path = index_path()
        try:
            stat = path.stat()
        except OSError:
            _INDEX_CACHE.clear()
            return {}
        stamp = (_norm(path), stat.st_size, stat.st_mtime_ns)
        if _INDEX_CACHE.get("stamp") == stamp:
            return dict(_INDEX_CACHE["entries"])
        entries: dict[str, dict] = {}
        try:
            data = _read_bounded(path, MAX_INDEX_BYTES)
            if len(data) <= MAX_INDEX_BYTES:
                raw = json.loads(data.decode("utf-8"), object_pairs_hook=_unique_object)
                if (isinstance(raw, dict) and raw.get("format") == INDEX_FORMAT and raw.get("version") == 1
                        and isinstance(raw.get("entries"), dict)):
                    for key, entry in raw["entries"].items():
                        if _KEY_RE.fullmatch(str(key)) and _valid_entry(entry):
                            entries[key] = entry
        except (OSError, UnicodeDecodeError, ValueError, RecursionError):
            LOG.debug("Replay workspace index unreadable; treating it as empty", exc_info=True)
            entries = {}
        _INDEX_CACHE.update(stamp=stamp, entries=entries)
        return dict(entries)


def _valid_entry(entry: Any) -> bool:
    if not isinstance(entry, dict) or set(entry) != {"name", "size", "loop", "markers", "shots",
                                                     "resume", "updated"}:
        return False
    resume = entry["resume"]
    return (isinstance(entry["name"], str) and _is_int(entry["size"]) and type(entry["loop"]) is bool
            and _is_int(entry["markers"]) and _is_int(entry["shots"])
            and (resume is None or (isinstance(resume, (int, float)) and not isinstance(resume, bool)
                                    and math.isfinite(resume)))
            and isinstance(entry["updated"], str))


def _entry(ws: DemoWorkspace) -> dict:
    return {"name": ws.name, "size": int(ws.size), "loop": ws.loop_complete,
            "markers": len(ws.markers), "shots": len(ws.recent_shots),
            "resume": _resume_seconds(ws), "updated": ws.updated or _now()}


def _update_index(key: str, ws: DemoWorkspace | None) -> None:
    with _LOCK:
        try:
            entries = dict(read_index())
            if ws is None or ws.is_empty():
                if key not in entries:
                    return
                entries.pop(key, None)
            else:
                entry = _entry(ws)
                if entries.get(key) == entry:
                    return
                entries[key] = entry
            if len(entries) > MAX_INDEX_ENTRIES:
                ordered = sorted(entries.items(), key=lambda item: item[1].get("updated", ""))
                entries = dict(ordered[-MAX_INDEX_ENTRIES:])
            payload = json.dumps({"format": INDEX_FORMAT, "version": 1, "entries": entries},
                                 ensure_ascii=False, sort_keys=True).encode("utf-8") + b"\n"
            while len(payload) > MAX_INDEX_BYTES and entries:
                ordered = sorted(entries.items(), key=lambda item: item[1].get("updated", ""))
                entries = dict(ordered[len(ordered) // 8 + 1:])
                payload = json.dumps({"format": INDEX_FORMAT, "version": 1, "entries": entries},
                                     ensure_ascii=False, sort_keys=True).encode("utf-8") + b"\n"
            directory = workspace_dir()
            directory.mkdir(parents=True, exist_ok=True)
            fd, tmp_name = tempfile.mkstemp(prefix="index.", suffix=".tmp", dir=str(directory))
            try:
                with os.fdopen(fd, "wb") as handle:
                    handle.write(payload)
                    handle.flush()
                    os.fsync(handle.fileno())
                replace_retrying(tmp_name, index_path())
            except BaseException:
                try:
                    os.unlink(tmp_name)
                except OSError:
                    pass
                raise
            _INDEX_CACHE.clear()
        except (OSError, ValueError):
            # The index is a cache: a failed write never fails the save.
            LOG.debug("Replay workspace index could not be updated", exc_info=True)


def lookup_badge(name: str, size: int) -> str | None:
    """The Replay Library badge for a ``.dem`` by name and size, without
    opening it (None when the index has no entry)."""
    folded = str(name).casefold()
    for entry in read_index().values():
        if entry["size"] == int(size) and entry["name"].casefold() == folded:
            return _badge(entry["loop"], entry["markers"], entry["shots"], entry["resume"]) or None
    return None


def repair_index(demo_path) -> Loaded | None:
    """Compute the real key for a selected replay and correct its index entry.
    Runs on a worker (it reads the ``.dem`` fingerprint)."""
    try:
        loaded = load(demo_path)
    except (OSError, ValueError):
        return None
    if loaded.state == "ok":
        _update_index(loaded.key, loaded.workspace)
    elif loaded.state == "missing":
        _update_index(loaded.key, None)
    return loaded


# Legacy import -----------------------------------------------------------------------

def _import_legacy(demo: Path, key: str, size: int, sha256: str) -> Loaded | None:
    from . import demo_sidecar
    legacy_path = demo_sidecar.sidecar_path(demo)
    try:
        if not legacy_path.is_file() or legacy_path.is_symlink():
            return None
    except OSError:
        return None
    legacy = demo_sidecar.load_for_import(demo)
    if legacy is None:
        return None
    workspace, truncated = from_legacy(legacy)
    workspace = _identity(workspace, key, demo, size, sha256)
    try:
        stored = save(key, workspace)
    except (OSError, ValueError) as exc:
        LOG.warning("The legacy replay sidecar %s could not be imported: %s", legacy_path, exc)
        return Loaded(workspace, key, "ok")
    if truncated:
        LOG.warning("Imported %s but kept it: it holds more than this workspace keeps (%s).",
                    legacy_path, truncated)
    else:
        try:
            legacy_path.unlink()
        except OSError as exc:
            LOG.warning("Imported %s but could not remove it: %s", legacy_path, exc)
    return Loaded(stored, key, "ok")


def from_legacy(legacy) -> tuple[DemoWorkspace, str]:
    """Map a ``demo_sidecar.LegacyWorkspace``; returns ``(workspace, reason)``
    where ``reason`` names what had to be dropped ("" when nothing was)."""
    dropped = []
    loop_in = legacy.loop_in or None
    loop_out = legacy.loop_out or None
    if loop_in is not None and loop_out is not None and loop_out - loop_in < MIN_LOOP_TICKS:
        loop_in = loop_out = None
        dropped.append("a loop shorter than 16 ticks")
    enabled = bool(legacy.loop_enabled) and loop_in is not None and loop_out is not None
    markers = []
    cut_label = False
    for marker in sorted(legacy.markers, key=lambda m: m.tick)[:MAX_MARKERS]:
        label = clean_label(marker.label)
        if label != str(marker.label).strip():
            cut_label = True
        markers.append(Marker(int(marker.tick), label or f"Tick {marker.tick}", 0))
    if len(legacy.markers) > MAX_MARKERS:
        dropped.append(f"{len(legacy.markers) - MAX_MARKERS} bookmarks")
    if cut_label:
        dropped.append("long bookmark labels")
    shots = []
    for path in legacy.linked_shots:
        if _valid_shot(path) and path not in shots:
            shots.append(path)
    if len(shots) > MAX_RECENT_SHOTS or len(shots) != len(legacy.linked_shots):
        dropped.append("linked shots")
    renames = tuple((k[:MAX_RENAME_CHARS], v[:MAX_RENAME_CHARS])
                    for k, v in legacy.hero_renames[:MAX_HERO_RENAMES] if k and v)
    workspace = DemoWorkspace(
        key="0" * 24, name="replay.dem", loop_in=loop_in, loop_out=loop_out, loop_enabled=enabled,
        markers=tuple(markers), hide_mask=int(legacy.hide_mask) & FILTER_MASK,
        recent_shots=tuple(shots[:MAX_RECENT_SHOTS]),
        notes=with_notes(DemoWorkspace(key="0" * 24, name="replay.dem"), legacy.notes).notes,
        hero_renames=renames)
    return workspace, ", ".join(dropped)
