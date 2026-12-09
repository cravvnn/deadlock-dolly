"""Per-demo workspace sidecar (``<demo>.dolly-demo.json``).

Persists non-destructive replay workspace metadata beside a ``.dem`` file
without ever modifying the replay itself: loop In/Out ticks, entity hide mask,
named tick bookmarks, replay notes, hero aliases and linked shot paths.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import json
import logging
import os
from pathlib import Path
import tempfile

from .fast_replay import FILTER_MASK

LOG = logging.getLogger("dolly.demo_sidecar")

SIDECAR_FORMAT = "deadlock-dolly-demo-workspace"
SIDECAR_VERSION = 1
SIDECAR_SUFFIX = ".dolly-demo.json"
MAX_SIDECAR_BYTES = 512 * 1024
MAX_MARKERS = 128
MAX_MARKER_LABEL = 64
MAX_NOTES_CHARS = 4000
MAX_LINKED_SHOTS = 64
MAX_HERO_RENAMES = 32
MAX_TICK = 0x7FFFFFFF


@dataclass(frozen=True)
class DemoMarker:
    tick: int
    label: str = ""

    def to_dict(self) -> dict:
        return {"tick": int(self.tick), "label": str(self.label)}


@dataclass(frozen=True)
class DemoWorkspace:
    loop_enabled: bool = False
    loop_in: int = 0
    loop_out: int = 0
    hide_mask: int = 0
    markers: tuple[DemoMarker, ...] = ()
    notes: str = ""
    hero_renames: tuple[tuple[str, str], ...] = ()
    linked_shots: tuple[str, ...] = ()

    def is_empty(self) -> bool:
        return (not self.loop_enabled and self.loop_in == 0 and self.loop_out == 0
                and self.hide_mask == 0 and not self.markers and not self.notes.strip()
                and not self.hero_renames and not self.linked_shots)

    def to_dict(self) -> dict:
        return {
            "format": SIDECAR_FORMAT,
            "version": SIDECAR_VERSION,
            "loop_enabled": bool(self.loop_enabled),
            "loop_in": int(self.loop_in),
            "loop_out": int(self.loop_out),
            "hide_mask": int(self.hide_mask) & FILTER_MASK,
            "markers": [m.to_dict() for m in self.markers],
            "notes": str(self.notes),
            "hero_renames": {k: v for k, v in self.hero_renames},
            "linked_shots": list(self.linked_shots),
        }

    @classmethod
    def from_dict(cls, data: object) -> "DemoWorkspace":
        if not isinstance(data, dict):
            return cls()
        if data.get("format") not in (None, SIDECAR_FORMAT):
            return cls()
        version = data.get("version", SIDECAR_VERSION)
        if isinstance(version, bool) or not isinstance(version, int) or version != SIDECAR_VERSION:
            return cls()

        def _tick(raw) -> int:
            if isinstance(raw, bool) or not isinstance(raw, int):
                return 0
            return max(0, min(MAX_TICK, raw))

        loop_in = _tick(data.get("loop_in", 0))
        loop_out = _tick(data.get("loop_out", 0))
        loop_enabled = bool(data.get("loop_enabled", False)) and loop_out > loop_in

        raw_mask = data.get("hide_mask", 0)
        hide_mask = (raw_mask & FILTER_MASK) if isinstance(raw_mask, int) and not isinstance(raw_mask, bool) else 0

        markers_by_tick: dict[int, DemoMarker] = {}
        raw_markers = data.get("markers")
        if isinstance(raw_markers, list):
            for entry in raw_markers[:MAX_MARKERS]:
                if not isinstance(entry, dict):
                    continue
                t = entry.get("tick")
                if isinstance(t, bool) or not isinstance(t, int) or not 0 <= t <= MAX_TICK:
                    continue
                label = _clean_text(entry.get("label", ""), MAX_MARKER_LABEL)
                markers_by_tick[t] = DemoMarker(t, label)
        markers = tuple(markers_by_tick[t] for t in sorted(markers_by_tick))

        notes = _clean_multiline(data.get("notes", ""), MAX_NOTES_CHARS)

        renames: list[tuple[str, str]] = []
        raw_renames = data.get("hero_renames")
        if isinstance(raw_renames, dict):
            for k, v in list(raw_renames.items())[:MAX_HERO_RENAMES]:
                ck = _clean_text(k, MAX_MARKER_LABEL)
                cv = _clean_text(v, MAX_MARKER_LABEL)
                if ck and cv:
                    renames.append((ck, cv))

        shots: list[str] = []
        raw_shots = data.get("linked_shots")
        if isinstance(raw_shots, list):
            seen: set[str] = set()
            for item in raw_shots:
                if not isinstance(item, str):
                    continue
                clean = item.strip()
                if clean and clean not in seen and len(clean) <= 512:
                    seen.add(clean)
                    shots.append(clean)
                    if len(shots) >= MAX_LINKED_SHOTS:
                        break

        return cls(
            loop_enabled=loop_enabled,
            loop_in=loop_in,
            loop_out=loop_out,
            hide_mask=hide_mask,
            markers=markers,
            notes=notes,
            hero_renames=tuple(renames),
            linked_shots=tuple(shots),
        )


def _clean_text(value: object, limit: int) -> str:
    if not isinstance(value, str):
        return ""
    cleaned = "".join(ch for ch in value if ch >= " " or ch == "\t").strip()
    return cleaned[:limit]


def _clean_multiline(value: object, limit: int) -> str:
    if not isinstance(value, str):
        return ""
    text = value.replace("\r\n", "\n").replace("\r", "\n")
    cleaned = "".join(ch for ch in text if ch >= " " or ch in ("\n", "\t"))
    return cleaned[:limit]


def sidecar_path(demo_path: "Path | str") -> Path:
    """Return the companion ``.dolly-demo.json`` path beside ``demo_path``."""
    demo = Path(demo_path)
    return demo.with_name(demo.name + SIDECAR_SUFFIX)


def load(demo_path: "Path | str | None") -> DemoWorkspace:
    """Load the per-demo workspace sidecar, returning an empty workspace if absent or unreadable."""
    if not demo_path:
        return DemoWorkspace()
    path = sidecar_path(demo_path)
    try:
        if not path.is_file() or path.is_symlink():
            return DemoWorkspace()
        if path.stat().st_size > MAX_SIDECAR_BYTES:
            LOG.warning("Ignoring oversized demo sidecar: %s", path)
            return DemoWorkspace()
        data = json.loads(path.read_text(encoding="utf-8"))
        return DemoWorkspace.from_dict(data)
    except (OSError, ValueError, TypeError) as exc:
        LOG.debug("Demo sidecar could not be read (%s): %s", path, exc)
        return DemoWorkspace()


def save(demo_path: "Path | str", workspace: DemoWorkspace) -> Path:
    """Atomically write ``workspace`` beside ``demo_path`` without touching the ``.dem``."""
    target = sidecar_path(demo_path)
    payload = json.dumps(workspace.to_dict(), indent=2, ensure_ascii=False) + "\n"
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".dolly-demo-", suffix=".tmp", dir=str(target.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_name, target)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise
    return target


def with_marker(workspace: DemoWorkspace, tick: int, label: str = "") -> DemoWorkspace:
    if isinstance(tick, bool) or not isinstance(tick, int) or not 0 <= tick <= MAX_TICK:
        raise ValueError("Bookmark tick must be a whole non-negative integer.")
    clean = _clean_text(label, MAX_MARKER_LABEL) or f"Tick {tick}"
    by_tick = {m.tick: m for m in workspace.markers}
    if tick not in by_tick and len(by_tick) >= MAX_MARKERS:
        raise ValueError(f"At most {MAX_MARKERS} bookmarks can be stored per replay.")
    by_tick[tick] = DemoMarker(tick, clean)
    return replace(workspace, markers=tuple(by_tick[t] for t in sorted(by_tick)))


def without_marker(workspace: DemoWorkspace, tick: int) -> DemoWorkspace:
    kept = tuple(m for m in workspace.markers if m.tick != int(tick))
    return replace(workspace, markers=kept)


def with_notes(workspace: DemoWorkspace, notes: str) -> DemoWorkspace:
    return replace(workspace, notes=_clean_multiline(notes, MAX_NOTES_CHARS))


def with_linked_shot(workspace: DemoWorkspace, shot_path: "Path | str") -> DemoWorkspace:
    clean = str(shot_path).strip()
    if not clean or len(clean) > 512:
        return workspace
    items = [s for s in workspace.linked_shots if s != clean]
    items.insert(0, clean)
    return replace(workspace, linked_shots=tuple(items[:MAX_LINKED_SHOTS]))
