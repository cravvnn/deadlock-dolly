"""Bounded per-demo render take history and 1-click settings recall (L1-06).

Stores up to 20 completed render takes inside a replay's ``DemoWorkspace`` JSON
so editors can inspect recent takes and recall their codec, passes, FPS,
shutter, and resolution settings in one click without clobbering output paths.

This module is pure: no controller, no UI, no filesystem I/O. Every entry is
immutable and strictly validated at the JSON boundary.
"""
from __future__ import annotations

from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass
from datetime import datetime, timezone
import re
from typing import Any

from . import shutter

MAX_ENTRIES = 20
MAX_RENDER_HISTORY = MAX_ENTRIES
MAX_PASSES = 16
MAX_PASS_LEN = 32
MAX_CODEC_LEN = 64
MAX_RESOLUTION_LEN = 32
MAX_OUTPUT_PATH_LEN = 512
MAX_SHOT_NAME_LEN = 256
MAX_PRESET_SUMMARY_LEN = 256
MIN_FPS = 1
MAX_FPS = 1000
MIN_RESOLUTION_DIM = 16
MAX_RESOLUTION_DIM = 16384

SHUTTER_SAMPLES = shutter.SAMPLES
SHUTTER_ANGLES = shutter.ANGLES
LAYER_PASSES = frozenset(("world", "players", "effects", "sky"))

ENTRY_KEYS = frozenset((
    "codec",
    "passes",
    "fps",
    "shutter_samples",
    "shutter_angle",
    "resolution",
    "output_path",
    "timestamp_utc",
    "shot_name",
    "preset_summary",
))

_CODEC_RE = re.compile(r"[A-Za-z0-9_.-]{1,64}\Z", re.ASCII)
_PASS_RE = re.compile(r"[a-z][a-z0-9_-]{0,31}\Z", re.ASCII)
_RESOLUTION_RE = re.compile(r"(\d{2,5})x(\d{2,5})\Z", re.ASCII)
_TIMESTAMP_RE = re.compile(r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z\Z", re.ASCII)


def _is_int(value: Any) -> bool:
    """Return True when value is an int and not a bool."""
    return isinstance(value, int) and not isinstance(value, bool)


def _has_control(text: str) -> bool:
    """Return True when text contains ASCII control characters or DEL."""
    return any(ord(ch) < 32 or ord(ch) == 127 for ch in text)


def _strip_control(text: str) -> str:
    """Drop ASCII control characters and trim surrounding whitespace."""
    return "".join(ch for ch in text if not _has_control(ch)).strip()


def now_utc() -> str:
    """Return the current UTC time in strict ``YYYY-MM-DDTHH:MM:SSZ`` format."""
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _valid_timestamp(value: Any) -> bool:
    """Check that value is a real ISO-8601 UTC timestamp."""
    if not isinstance(value, str) or not _TIMESTAMP_RE.fullmatch(value):
        return False
    try:
        datetime.strptime(value, "%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        return False
    return True


def _valid_resolution(value: Any) -> bool:
    """Check empty string or ``WIDTHxHEIGHT`` within supported pixel bounds."""
    if not isinstance(value, str) or len(value) > MAX_RESOLUTION_LEN:
        return False
    if value == "":
        return True
    match = _RESOLUTION_RE.fullmatch(value)
    if match is None:
        return False
    width, height = int(match.group(1)), int(match.group(2))
    return (MIN_RESOLUTION_DIM <= width <= MAX_RESOLUTION_DIM
            and MIN_RESOLUTION_DIM <= height <= MAX_RESOLUTION_DIM)


def _valid_passes(value: Any) -> bool:
    """Check that passes is a bounded tuple of unique lowercase pass tokens."""
    if not isinstance(value, tuple) or len(value) > MAX_PASSES:
        return False
    seen: set[str] = set()
    for item in value:
        if not isinstance(item, str) or not _PASS_RE.fullmatch(item) or item in seen:
            return False
        seen.add(item)
    return True


def build_preset_summary(
    codec: str,
    fps: int,
    resolution: str = "",
    passes: Sequence[str] = (),
    shutter_samples: int = 1,
    shutter_angle: int = 180,
) -> str:
    """Build a compact single-line summary describing a render take's settings."""
    parts = [codec, f"{fps} FPS"]
    if resolution:
        parts.append(resolution)
    if shutter_samples > 1:
        parts.append(f"{shutter_samples}x {shutter_angle}deg")
    if passes:
        parts.append("+".join(passes))
    return " · ".join(parts)[:MAX_PRESET_SUMMARY_LEN]


@dataclass(frozen=True)
class RenderTakeEntry:
    """One recorded render take and its recallable export settings."""

    codec: str
    passes: tuple[str, ...]
    fps: int
    shutter_samples: int = 1
    shutter_angle: int = 180
    resolution: str = ""
    output_path: str = ""
    timestamp_utc: str = ""
    shot_name: str = ""
    preset_summary: str = ""

    def to_dict(self) -> dict[str, Any]:
        """Serialize to a strict JSON-compatible dictionary."""
        return {
            "codec": self.codec,
            "passes": list(self.passes),
            "fps": int(self.fps),
            "shutter_samples": int(self.shutter_samples),
            "shutter_angle": int(self.shutter_angle),
            "resolution": self.resolution,
            "output_path": self.output_path,
            "timestamp_utc": self.timestamp_utc,
            "shot_name": self.shot_name,
            "preset_summary": self.preset_summary,
        }

    def validate(self) -> RenderTakeEntry:
        """Validate every field strictly and return self or raise ValueError."""
        return validate_entry(self)

    def recall_settings(self) -> dict[str, Any]:
        """Extract the 1-click recall payload for export controls."""
        return recall_settings(self)

    @classmethod
    def from_dict(cls, data: Any) -> RenderTakeEntry:
        """Strictly deserialize and validate one render history JSON object."""
        if not isinstance(data, dict):
            raise ValueError("A render history entry must be a JSON object.")
        if set(data) != ENTRY_KEYS:
            raise ValueError("A render history entry has missing or unknown fields.")
        raw_passes = data["passes"]
        if not isinstance(raw_passes, list) or any(not isinstance(p, str) for p in raw_passes):
            raise ValueError("Render history passes must be a list of pass names.")
        entry = cls(
            codec=data["codec"],
            passes=tuple(raw_passes),
            fps=data["fps"],
            shutter_samples=data["shutter_samples"],
            shutter_angle=data["shutter_angle"],
            resolution=data["resolution"],
            output_path=data["output_path"],
            timestamp_utc=data["timestamp_utc"],
            shot_name=data["shot_name"],
            preset_summary=data["preset_summary"],
        )
        return entry.validate()


def validate_entry(entry: Any) -> RenderTakeEntry:
    """Strictly validate a ``RenderTakeEntry`` and raise ``ValueError`` on any defect."""
    if not isinstance(entry, RenderTakeEntry):
        raise ValueError("Render history entry must be a RenderTakeEntry.")
    if not isinstance(entry.codec, str) or not _CODEC_RE.fullmatch(entry.codec):
        raise ValueError("Render history codec is invalid.")
    if not _valid_passes(entry.passes):
        raise ValueError("Render history passes are invalid.")
    if not _is_int(entry.fps) or not MIN_FPS <= entry.fps <= MAX_FPS:
        raise ValueError(f"Render history FPS must be an integer between {MIN_FPS} and {MAX_FPS}.")
    if not _is_int(entry.shutter_samples) or entry.shutter_samples not in SHUTTER_SAMPLES:
        raise ValueError("Render history shutter_samples must be 1, 4, 8, 16 or 32.")
    if not _is_int(entry.shutter_angle) or entry.shutter_angle not in SHUTTER_ANGLES:
        raise ValueError("Render history shutter_angle must be 90, 180 or 360.")
    if not _valid_resolution(entry.resolution):
        raise ValueError("Render history resolution must be empty or WIDTHxHEIGHT.")
    if (not isinstance(entry.output_path, str) or not entry.output_path.strip()
            or len(entry.output_path) > MAX_OUTPUT_PATH_LEN or _has_control(entry.output_path)):
        raise ValueError("Render history output_path is invalid.")
    if not _valid_timestamp(entry.timestamp_utc):
        raise ValueError("Render history timestamp_utc must be YYYY-MM-DDTHH:MM:SSZ.")
    if (not isinstance(entry.shot_name, str) or len(entry.shot_name) > MAX_SHOT_NAME_LEN
            or _has_control(entry.shot_name)):
        raise ValueError("Render history shot_name is invalid.")
    if (not isinstance(entry.preset_summary, str)
            or len(entry.preset_summary) > MAX_PRESET_SUMMARY_LEN
            or _has_control(entry.preset_summary)):
        raise ValueError("Render history preset_summary is invalid.")
    return entry


def sanitize_entry(raw: RenderTakeEntry | Mapping[str, Any]) -> RenderTakeEntry:
    """Normalize a take record or mapping into a validated ``RenderTakeEntry``.

    Trims whitespace, strips control characters from display strings, normalizes
    passes and resolution casing, fills missing ``timestamp_utc`` and
    ``preset_summary``, and validates all bounds. Raises ``ValueError`` when
    required fields are missing or out of range.
    """
    # Convert dataclass or mapping into a uniform dict without mutating caller data.
    if isinstance(raw, RenderTakeEntry):
        data: dict[str, Any] = raw.to_dict()
    elif isinstance(raw, Mapping):
        unknown = set(raw) - ENTRY_KEYS
        if unknown:
            raise ValueError("Unknown render history fields: " + ", ".join(sorted(map(str, unknown))))
        data = dict(raw)
    else:
        raise ValueError("Render history entry must be a RenderTakeEntry or mapping.")

    # Normalize codec, resolution, and passes.
    codec_raw = data.get("codec")
    if not isinstance(codec_raw, str):
        raise ValueError("Render history codec must be a string.")
    codec = _strip_control(codec_raw)

    raw_passes = data.get("passes", ("color",))
    if isinstance(raw_passes, str) or not isinstance(raw_passes, Iterable):
        raise ValueError("Render history passes must be a sequence of pass names.")
    passes_list: list[str] = []
    seen_passes: set[str] = set()
    for item in raw_passes:
        if not isinstance(item, str):
            raise ValueError("Each render history pass must be a string.")
        token = _strip_control(item).lower()
        if not token:
            continue
        if token not in seen_passes:
            seen_passes.add(token)
            passes_list.append(token)
    passes = tuple(passes_list)

    fps = data.get("fps")
    shutter_samples = data.get("shutter_samples", 1)
    shutter_angle = data.get("shutter_angle", shutter.DEFAULT_ANGLE)

    res_raw = data.get("resolution", "")
    if not isinstance(res_raw, str):
        raise ValueError("Render history resolution must be a string.")
    resolution = _strip_control(res_raw).lower().replace("×", "x").replace(" ", "")

    # Normalize output path, timestamp, shot name, and default summary.
    out_raw = data.get("output_path")
    if not isinstance(out_raw, str):
        raise ValueError("Render history output_path must be a string.")
    output_path = out_raw.strip()

    ts_raw = data.get("timestamp_utc")
    timestamp_utc = now_utc() if ts_raw in (None, "") else str(ts_raw).strip()

    shot_raw = data.get("shot_name", "")
    if shot_raw is None:
        shot_name = ""
    elif isinstance(shot_raw, str):
        shot_name = _strip_control(shot_raw)[:MAX_SHOT_NAME_LEN]
    else:
        raise ValueError("Render history shot_name must be a string.")

    summary_raw = data.get("preset_summary", "")
    if summary_raw is None:
        preset_summary = ""
    elif isinstance(summary_raw, str):
        preset_summary = _strip_control(summary_raw)[:MAX_PRESET_SUMMARY_LEN]
    else:
        raise ValueError("Render history preset_summary must be a string.")

    if not preset_summary and _is_int(fps) and _is_int(shutter_samples) and _is_int(shutter_angle):
        preset_summary = build_preset_summary(
            codec=codec,
            fps=fps,
            resolution=resolution,
            passes=passes,
            shutter_samples=shutter_samples,
            shutter_angle=shutter_angle,
        )

    entry = RenderTakeEntry(
        codec=codec,
        passes=passes,
        fps=fps,  # type: ignore[arg-type]
        shutter_samples=shutter_samples,  # type: ignore[arg-type]
        shutter_angle=shutter_angle,  # type: ignore[arg-type]
        resolution=resolution,
        output_path=output_path,
        timestamp_utc=timestamp_utc,
        shot_name=shot_name,
        preset_summary=preset_summary,
    )
    return validate_entry(entry)


def validate_history(entries: Any, *, max_entries: int = MAX_ENTRIES) -> tuple[RenderTakeEntry, ...]:
    """Validate a bounded tuple of ``RenderTakeEntry`` records."""
    if not _is_int(max_entries) or max_entries < 1:
        raise ValueError("max_entries must be a positive integer.")
    if not isinstance(entries, tuple) or len(entries) > max_entries:
        raise ValueError(f"Render history keeps at most {max_entries} takes.")
    for entry in entries:
        validate_entry(entry)
    return entries


def parse_history(raw: Any, *, max_entries: int = MAX_ENTRIES) -> tuple[RenderTakeEntry, ...]:
    """Strictly parse a JSON array of render history entries."""
    if not _is_int(max_entries) or max_entries < 1:
        raise ValueError("max_entries must be a positive integer.")
    if not isinstance(raw, list):
        raise ValueError("Render history must be a JSON list.")
    if len(raw) > max_entries:
        raise ValueError(f"Render history keeps at most {max_entries} takes.")
    return tuple(RenderTakeEntry.from_dict(item) for item in raw)


def add_entry(
    history: Sequence[RenderTakeEntry],
    entry: RenderTakeEntry | Mapping[str, Any],
    *,
    max_entries: int = MAX_ENTRIES,
) -> tuple[RenderTakeEntry, ...]:
    """Append a sanitized take entry with FIFO eviction capped at ``max_entries``."""
    if not _is_int(max_entries) or max_entries < 1:
        raise ValueError("max_entries must be a positive integer.")
    if not isinstance(history, Sequence) or isinstance(history, (str, bytes)):
        raise ValueError("Existing render history must be a sequence.")

    # Validate existing records and normalize the incoming take.
    existing = tuple(validate_entry(item) for item in history)
    clean_entry = sanitize_entry(entry)

    # Append newest take at the tail and evict oldest entries FIFO past the cap.
    combined = existing + (clean_entry,)
    return combined[-max_entries:]


def recall_settings(entry: RenderTakeEntry | Mapping[str, Any]) -> dict[str, Any]:
    """Extract a validated 1-click recall dictionary for UI export controls.

    Deliberately excludes ``output_path`` and ``timestamp_utc`` so recalling a
    past take's settings never overwrites a previous rendered file.
    """
    validated = validate_entry(entry) if isinstance(entry, RenderTakeEntry) else sanitize_entry(entry)
    pass_set = frozenset(validated.passes)
    layers = [name for name in validated.passes if name in LAYER_PASSES]
    return {
        "codec": validated.codec,
        "passes": list(validated.passes),
        "fps": validated.fps,
        "shutter_samples": validated.shutter_samples,
        "shutter_angle": validated.shutter_angle,
        "resolution": validated.resolution,
        "depth": "depth" in pass_set or "depth_exr" in pass_set,
        "depth_exr": "depth_exr" in pass_set,
        "layers": layers,
        "bundle_audio": "audio" in pass_set,
        "camera_track": "camera_track" in pass_set,
        "shot_name": validated.shot_name,
        "preset_summary": validated.preset_summary,
    }


__all__ = (
    "ENTRY_KEYS",
    "LAYER_PASSES",
    "MAX_ENTRIES",
    "MAX_RENDER_HISTORY",
    "RenderTakeEntry",
    "SHUTTER_ANGLES",
    "SHUTTER_SAMPLES",
    "add_entry",
    "build_preset_summary",
    "now_utc",
    "parse_history",
    "recall_settings",
    "sanitize_entry",
    "validate_entry",
    "validate_history",
)
