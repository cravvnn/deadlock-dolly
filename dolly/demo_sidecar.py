"""Legacy per-demo sidecar reader (``<demo>.dolly-demo.json``).

Before B-12 the replay workspace was written beside the ``.dem`` in the game's
replays folder. ``dolly.demo_workspace`` now keeps it under the user's
settings folder; this module only reads an old sidecar once so
``demo_workspace.load`` can import it (and then remove it). Nothing here
writes.
"""
from __future__ import annotations

from dataclasses import dataclass
import json
import logging
from pathlib import Path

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
class LegacyWorkspace:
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
    def from_dict(cls, data: object) -> "LegacyWorkspace":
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


def load_for_import(demo_path: "Path | str | None") -> LegacyWorkspace | None:
    """Read a legacy sidecar for one-time migration; returns None if absent,
    oversized, malformed, or of an unknown format/version so the file is kept."""
    if not demo_path:
        return None
    path = sidecar_path(demo_path)
    try:
        if not path.is_file() or path.is_symlink():
            return None
        if path.stat().st_size > MAX_SIDECAR_BYTES:
            LOG.warning("Ignoring oversized demo sidecar: %s", path)
            return None
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, TypeError) as exc:
        LOG.debug("Demo sidecar could not be read (%s): %s", path, exc)
        return None
    if not isinstance(data, dict):
        return None
    if data.get("format") not in (None, SIDECAR_FORMAT):
        return None
    version = data.get("version", SIDECAR_VERSION)
    if isinstance(version, bool) or not isinstance(version, int) or version != SIDECAR_VERSION:
        return None
    return LegacyWorkspace.from_dict(data)


def load(demo_path: "Path | str | None") -> LegacyWorkspace:
    """Read a legacy sidecar leniently (an empty workspace when absent or unreadable)."""
    loaded = load_for_import(demo_path)
    return loaded if loaded is not None else LegacyWorkspace()

