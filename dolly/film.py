"""Multi-Shot Film (`.dlyfilm` v1) model, validation, timeline math, and preflight (Drop 5: C4-5).

Pure module (zero Tk or native DLL imports) owning:
- `.dlyfilm` v1 JSON schema (`format="dolly-film"`, `version=1`)
- Strict path validation (rejects NUL bytes, control characters, and `..` traversal)
- Transition overlap validation (`transition_duration_s < min(prev, cur) * 0.5`)
- Timeline cut-point & total duration computation accounting for xfade overlap
- Preflight inspection of `.dolly.json`, `.dem`, custom stage maps, and trims
- Atomic persistence (`write_temp -> flush -> fsync -> replace_retrying`) and
  duplicate-key-rejecting load via `_unique_object`.
"""
from __future__ import annotations

from collections.abc import Collection, Mapping
from dataclasses import dataclass, field, replace
import hashlib
import hmac
import json
import math
import os
from pathlib import Path
import re
import secrets
import stat
from typing import Any, NamedTuple
import zipfile

from . import custom_maps, file_ops
from .path import Project
from .settings import _unique_object

FILM_FORMAT = "dolly-film"
FILM_VERSION = 1
FILM_EXTENSION = ".dlyfilm"
FILM_PACK_FORMAT = "dolly-film-pack"
FILM_PACK_VERSION = 1
FILM_PACK_EXTENSION = ".dlyfilmpack"
MAX_FILM_BYTES = 512 * 1024
MAX_FILM_SHOTS = 500
MAX_FILM_PACK_BYTES = 128 * 1024 * 1024
MAX_FILM_PACK_ENTRIES = 256

VALID_MODES = ("replay", "stage")
VALID_TRANSITIONS = ("cut", "dissolve", "fade", "wipeleft", "wiperight")
MIN_TRANSITION_S = 0.05
MAX_TRANSITION_S = 5.0
MIN_AUDIO_GAIN = 0.0
MAX_AUDIO_GAIN = 2.0
MIN_FPS = 1
MAX_FPS = 240

BUILTIN_STAGE_MAPS = frozenset(("dl_hideout", "dl_midtown"))

_SHOT_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}\Z")
_RESOLUTION_RE = re.compile(r"^([1-9][0-9]{1,4})x([1-9][0-9]{1,4})\Z", re.IGNORECASE)
_SLUG_STRIP_RE = re.compile(r"[^A-Za-z0-9._-]+")


class CutPoint(NamedTuple):
    """One enabled shot's placement on the stitched film timeline."""

    shot_id: str
    timeline_start_s: float
    timeline_end_s: float
    transition_in: str
    transition_duration_s: float


def _has_control_or_nul(text: str) -> bool:
    return any(ch == "\x00" or ord(ch) < 32 or ord(ch) == 127 for ch in text)


def _is_real_number(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(float(value))


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def validate_path_string(
    raw: Any,
    *,
    field_name: str = "path",
    allow_empty: bool = False,
    base_dir: Path | None = None,
) -> Path | None:
    """Validate a film path string, rejecting NULs, control chars, and `..` traversal."""
    if raw is None or (isinstance(raw, str) and not raw.strip()):
        if allow_empty:
            return None
        raise ValueError(f"{field_name} must be a non-empty path.")
    if not isinstance(raw, str):
        raise ValueError(f"{field_name} must be a string path.")
    if _has_control_or_nul(raw):
        raise ValueError(f"{field_name} contains NUL or control characters.")
    cleaned = raw.strip()
    # Reject explicit parent traversal segments on both POSIX and Windows separators.
    parts = [seg for seg in cleaned.replace("\\", "/").split("/") if seg]
    if any(seg == ".." for seg in parts):
        raise ValueError(f"{field_name} must not contain '..' path traversal: {cleaned!r}")
    candidate = Path(cleaned)
    if any(p == ".." for p in candidate.parts):
        raise ValueError(f"{field_name} must not contain '..' path traversal: {cleaned!r}")
    if not candidate.is_absolute() and base_dir is not None:
        base_resolved = Path(base_dir).resolve()
        resolved = (base_resolved / candidate).resolve()
        try:
            resolved.relative_to(base_resolved)
        except ValueError as exc:
            raise ValueError(
                f"{field_name} escapes film directory '{base_resolved}': {cleaned!r}"
            ) from exc
        return resolved
    return candidate.resolve() if candidate.is_absolute() else candidate


def validate_shot_id(shot_id: Any) -> str:
    if not isinstance(shot_id, str) or not _SHOT_ID_RE.fullmatch(shot_id.strip()):
        raise ValueError(
            "shot_id must be a non-empty slug/hex (1..64 ASCII letters, digits, '.', '_', '-')."
        )
    return shot_id.strip()


def validate_resolution(resolution: Any) -> str:
    if resolution is None:
        return ""
    if not isinstance(resolution, str):
        raise ValueError("resolution must be a string like '1920x1080' or empty.")
    text = resolution.strip()
    if not text:
        return ""
    if _has_control_or_nul(text) or not _RESOLUTION_RE.fullmatch(text):
        raise ValueError(f"Invalid resolution {resolution!r}; expected 'WxH' (e.g. '1920x1080').")
    return text.lower()


def _clean_text(value: Any, *, field_name: str, default: str = "", max_len: int = 128) -> str:
    if value is None:
        return default
    if not isinstance(value, str):
        raise ValueError(f"{field_name} must be a string.")
    if _has_control_or_nul(value):
        raise ValueError(f"{field_name} contains NUL or control characters.")
    text = value.strip()
    return (text or default)[:max_len]


@dataclass
class FilmShot:
    shot_id: str
    shot_path: str
    label: str = ""
    mode: str = "replay"
    demo_path: str | None = None
    stage_map: str | None = None
    duration_s: float = 1.0
    trim_in_s: float = 0.0
    trim_out_s: float | None = None
    transition_in: str = "cut"
    transition_duration_s: float = 0.0
    audio_gain: float = 1.0
    enabled: bool = True

    def __post_init__(self) -> None:
        self.shot_id = validate_shot_id(self.shot_id)
        validate_path_string(self.shot_path, field_name="shot_path", allow_empty=False)
        self.shot_path = self.shot_path.strip()
        self.label = _clean_text(self.label, field_name="label", default=self.shot_id, max_len=128)
        if not isinstance(self.mode, str) or self.mode not in VALID_MODES:
            raise ValueError(f"Shot '{self.shot_id}' mode must be one of {VALID_MODES}, got {self.mode!r}.")
        if self.demo_path is not None and str(self.demo_path).strip():
            validate_path_string(self.demo_path, field_name="demo_path", allow_empty=False)
            self.demo_path = str(self.demo_path).strip()
        else:
            self.demo_path = None
        if self.stage_map is not None and str(self.stage_map).strip():
            smap = str(self.stage_map).strip()
            if _has_control_or_nul(smap):
                raise ValueError(f"Shot '{self.shot_id}' stage_map contains control characters.")
            if smap.lower() in BUILTIN_STAGE_MAPS:
                self.stage_map = smap.lower()
            else:
                from . import custom_maps
                self.stage_map = custom_maps.validate_custom_map_name(smap)
        else:
            self.stage_map = None

        if not _is_real_number(self.duration_s) or float(self.duration_s) <= 0.0:
            raise ValueError(f"Shot '{self.shot_id}' duration_s must be > 0, got {self.duration_s!r}.")
        self.duration_s = float(self.duration_s)

        if not _is_real_number(self.trim_in_s) or float(self.trim_in_s) < 0.0:
            raise ValueError(f"Shot '{self.shot_id}' trim_in_s must be >= 0, got {self.trim_in_s!r}.")
        self.trim_in_s = float(self.trim_in_s)

        if self.trim_out_s is not None:
            if not _is_real_number(self.trim_out_s):
                raise ValueError(f"Shot '{self.shot_id}' trim_out_s must be a finite number or None.")
            self.trim_out_s = float(self.trim_out_s)
            if self.trim_out_s <= self.trim_in_s:
                raise ValueError(
                    f"Shot '{self.shot_id}' trim_out_s ({self.trim_out_s}) must exceed trim_in_s ({self.trim_in_s})."
                )
            if self.trim_out_s > self.duration_s + 1e-6:
                raise ValueError(
                    f"Shot '{self.shot_id}' trim_out_s ({self.trim_out_s}) exceeds duration_s ({self.duration_s})."
                )
        elif self.trim_in_s >= self.duration_s:
            raise ValueError(
                f"Shot '{self.shot_id}' trim_in_s ({self.trim_in_s}) must be less than duration_s ({self.duration_s})."
            )

        if not isinstance(self.transition_in, str) or self.transition_in not in VALID_TRANSITIONS:
            raise ValueError(
                f"Shot '{self.shot_id}' transition_in must be one of {VALID_TRANSITIONS}, got {self.transition_in!r}."
            )
        if not _is_real_number(self.transition_duration_s):
            raise ValueError(f"Shot '{self.shot_id}' transition_duration_s must be a finite number.")
        self.transition_duration_s = float(self.transition_duration_s)
        if self.transition_in == "cut":
            if self.transition_duration_s != 0.0:
                raise ValueError(
                    f"Shot '{self.shot_id}' transition_duration_s must be 0.0 when transition_in is 'cut'."
                )
        else:
            if not (MIN_TRANSITION_S <= self.transition_duration_s <= MAX_TRANSITION_S):
                raise ValueError(
                    f"Shot '{self.shot_id}' transition_duration_s ({self.transition_duration_s}) "
                    f"must be between {MIN_TRANSITION_S} and {MAX_TRANSITION_S} for '{self.transition_in}'."
                )

        if not _is_real_number(self.audio_gain) or not (MIN_AUDIO_GAIN <= float(self.audio_gain) <= MAX_AUDIO_GAIN):
            raise ValueError(
                f"Shot '{self.shot_id}' audio_gain ({self.audio_gain}) must be in [{MIN_AUDIO_GAIN}, {MAX_AUDIO_GAIN}]."
            )
        self.audio_gain = float(self.audio_gain)
        if not isinstance(self.enabled, bool):
            raise ValueError(f"Shot '{self.shot_id}' enabled must be a bool.")

    def to_dict(self) -> dict[str, Any]:
        return {
            "shot_id": self.shot_id,
            "shot_path": self.shot_path,
            "label": self.label,
            "mode": self.mode,
            "demo_path": self.demo_path,
            "stage_map": self.stage_map,
            "duration_s": self.duration_s,
            "trim_in_s": self.trim_in_s,
            "trim_out_s": self.trim_out_s,
            "transition_in": self.transition_in,
            "transition_duration_s": self.transition_duration_s,
            "audio_gain": self.audio_gain,
            "enabled": self.enabled,
        }

    @classmethod
    def from_dict(cls, raw: Mapping[str, Any]) -> "FilmShot":
        if not isinstance(raw, Mapping):
            raise ValueError("Each film shot entry must be a JSON object.")
        return cls(
            shot_id=raw.get("shot_id", ""),  # type: ignore[arg-type]
            shot_path=raw.get("shot_path", ""),  # type: ignore[arg-type]
            label=raw.get("label", ""),  # type: ignore[arg-type]
            mode=raw.get("mode", "replay"),  # type: ignore[arg-type]
            demo_path=raw.get("demo_path"),  # type: ignore[arg-type]
            stage_map=raw.get("stage_map"),  # type: ignore[arg-type]
            duration_s=raw.get("duration_s", 1.0),  # type: ignore[arg-type]
            trim_in_s=raw.get("trim_in_s", 0.0),  # type: ignore[arg-type]
            trim_out_s=raw.get("trim_out_s"),  # type: ignore[arg-type]
            transition_in=raw.get("transition_in", "cut"),  # type: ignore[arg-type]
            transition_duration_s=raw.get("transition_duration_s", 0.0),  # type: ignore[arg-type]
            audio_gain=raw.get("audio_gain", 1.0),  # type: ignore[arg-type]
            enabled=raw.get("enabled", True),  # type: ignore[arg-type]
        )


def effective_duration_s(shot: FilmShot, *, resolved_duration_s: float | None = None) -> float:
    """Return the trimmed playable duration of *shot* in seconds (> 0)."""
    base_dur = float(resolved_duration_s) if resolved_duration_s is not None else float(shot.duration_s)
    end = base_dur if shot.trim_out_s is None else float(shot.trim_out_s)
    eff = end - float(shot.trim_in_s)
    if not math.isfinite(eff) or eff <= 0.0:
        raise ValueError(
            f"Shot '{shot.shot_id}' has non-positive effective duration ({eff:.4f}s)."
        )
    return round(eff, 6)


def max_transition_duration_s(prev_shot: FilmShot, cur_shot: FilmShot) -> float:
    """Return the strict exclusive upper bound for a transition between two adjacent shots."""
    return min(effective_duration_s(prev_shot), effective_duration_s(cur_shot)) * 0.5


def clamp_transition_duration_s(prev_shot: FilmShot, cur_shot: FilmShot, requested_s: float) -> float:
    """Clamp *requested_s* safely below ``min(eff(prev), eff(cur)) * 0.5`` (returns 0.0 if impossible)."""
    limit = max_transition_duration_s(prev_shot, cur_shot)
    safe_max = min(MAX_TRANSITION_S, max(0.0, limit - 0.005))
    if safe_max < MIN_TRANSITION_S:
        return 0.0
    return round(max(MIN_TRANSITION_S, min(float(requested_s), safe_max)), 4)


@dataclass
class Film:
    name: str = "Untitled Film"
    fps: int = 60
    resolution: str = ""
    codec: str = "auto"
    output_path: str = ""
    shots: list[FilmShot] = field(default_factory=list)
    format: str = FILM_FORMAT
    version: int = FILM_VERSION

    def __post_init__(self) -> None:
        if self.format != FILM_FORMAT:
            raise ValueError(f"Unsupported film format {self.format!r}; expected {FILM_FORMAT!r}.")
        if not _is_int(self.version) or self.version != FILM_VERSION:
            raise ValueError(f"Unsupported film version {self.version!r}; expected {FILM_VERSION}.")
        self.name = _clean_text(self.name, field_name="name", default="Untitled Film", max_len=128)
        if not _is_int(self.fps) or not (MIN_FPS <= self.fps <= MAX_FPS):
            raise ValueError(f"fps must be an integer in [{MIN_FPS}, {MAX_FPS}], got {self.fps!r}.")
        self.resolution = validate_resolution(self.resolution)
        self.codec = _clean_text(self.codec, field_name="codec", default="auto", max_len=48)
        if self.output_path:
            validate_path_string(self.output_path, field_name="output_path", allow_empty=False)
            self.output_path = self.output_path.strip()
        else:
            self.output_path = ""
        if not isinstance(self.shots, list):
            self.shots = list(self.shots)
        if len(self.shots) > MAX_FILM_SHOTS:
            raise ValueError(f"Film exceeds maximum shot count ({MAX_FILM_SHOTS}).")
        seen: set[str] = set()
        for shot in self.shots:
            if not isinstance(shot, FilmShot):
                raise ValueError("All entries in Film.shots must be FilmShot instances.")
            if shot.shot_id in seen:
                raise ValueError(f"Duplicate shot_id in film: {shot.shot_id!r}.")
            seen.add(shot.shot_id)

    def enabled_shots(self) -> list[FilmShot]:
        return [s for s in self.shots if s.enabled]

    def get_shot(self, shot_id: str) -> FilmShot | None:
        for s in self.shots:
            if s.shot_id == shot_id:
                return s
        return None

    def cut_points(self) -> list[CutPoint]:
        """Compute stitched timeline cut points accounting for xfade overlaps."""
        points: list[CutPoint] = []
        cursor = 0.0
        for idx, shot in enumerate(self.enabled_shots()):
            eff = effective_duration_s(shot)
            trans = shot.transition_in
            tdur = shot.transition_duration_s if (idx > 0 and trans != "cut") else 0.0
            start = max(0.0, round(cursor - tdur, 6))
            end = round(start + eff, 6)
            points.append(
                CutPoint(
                    shot_id=shot.shot_id,
                    timeline_start_s=start,
                    timeline_end_s=end,
                    transition_in=trans if idx > 0 else "cut",
                    transition_duration_s=tdur,
                )
            )
            cursor = end
        return points

    def total_duration_s(self) -> float:
        pts = self.cut_points()
        return pts[-1].timeline_end_s if pts else 0.0

    def to_dict(self) -> dict[str, Any]:
        return {
            "format": FILM_FORMAT,
            "version": FILM_VERSION,
            "name": self.name,
            "fps": int(self.fps),
            "resolution": self.resolution,
            "codec": self.codec,
            "output_path": self.output_path,
            "shots": [s.to_dict() for s in self.shots],
        }

    @classmethod
    def from_dict(cls, raw: Mapping[str, Any], *, base_dir: Path | None = None) -> "Film":
        if not isinstance(raw, Mapping):
            raise ValueError("Film document must be a JSON object.")
        if raw.get("format") != FILM_FORMAT:
            raise ValueError(f"Invalid film format: {raw.get('format')!r}")
        if raw.get("version") != FILM_VERSION:
            raise ValueError(f"Unsupported film version: {raw.get('version')!r}")
        raw_shots = raw.get("shots", [])
        if not isinstance(raw_shots, list):
            raise ValueError("Film 'shots' must be a list.")
        shots = [FilmShot.from_dict(item) for item in raw_shots]
        film = cls(
            name=raw.get("name", "Untitled Film"),  # type: ignore[arg-type]
            fps=raw.get("fps", 60),  # type: ignore[arg-type]
            resolution=raw.get("resolution", ""),  # type: ignore[arg-type]
            codec=raw.get("codec", "auto"),  # type: ignore[arg-type]
            output_path=raw.get("output_path", ""),  # type: ignore[arg-type]
            shots=shots,
        )
        validate_film(film, base_dir=base_dir)
        return film


def validate_transition_overlaps(film: Film, *, resolved_durations: Mapping[str, float] | None = None) -> None:
    """Enforce ``transition_duration_s < min(eff(prev), eff(cur)) * 0.5`` on enabled shots."""
    enabled = film.enabled_shots()
    for idx in range(1, len(enabled)):
        prev = enabled[idx - 1]
        cur = enabled[idx]
        if cur.transition_in == "cut":
            continue
        prev_eff = effective_duration_s(
            prev,
            resolved_duration_s=(resolved_durations or {}).get(prev.shot_id),
        )
        cur_eff = effective_duration_s(
            cur,
            resolved_duration_s=(resolved_durations or {}).get(cur.shot_id),
        )
        limit = min(prev_eff, cur_eff) * 0.5
        if cur.transition_duration_s >= limit:
            raise ValueError(
                f"Shot '{cur.shot_id}' transition '{cur.transition_in}' ({cur.transition_duration_s:.3f}s) "
                f"must be strictly less than half the shorter adjacent shot "
                f"({limit:.3f}s from '{prev.shot_id}'={prev_eff:.3f}s, '{cur.shot_id}'={cur_eff:.3f}s)."
            )


def validate_film(film: Film, *, base_dir: Path | None = None) -> None:
    """Run full structural, path, and transition-overlap validation on *film*."""
    if film.output_path:
        validate_path_string(film.output_path, field_name="output_path", base_dir=base_dir)
    seen: set[str] = set()
    for shot in film.shots:
        if shot.shot_id in seen:
            raise ValueError(f"Duplicate shot_id: {shot.shot_id!r}")
        seen.add(shot.shot_id)
        validate_path_string(shot.shot_path, field_name=f"shot[{shot.shot_id}].shot_path", base_dir=base_dir)
        if shot.demo_path:
            validate_path_string(shot.demo_path, field_name=f"shot[{shot.shot_id}].demo_path", base_dir=base_dir)
        effective_duration_s(shot)
    validate_transition_overlaps(film)


def total_duration_s(film: Film) -> float:
    return film.total_duration_s()


def cut_points(film: Film) -> list[CutPoint]:
    return film.cut_points()


@dataclass(frozen=True)
class FilmPreflightIssue:
    shot_id: str
    code: str
    message: str
    severity: str = "error"


@dataclass(frozen=True)
class FilmPreflightReport:
    ok: bool
    issues: tuple[FilmPreflightIssue, ...] = ()
    missing_shot_ids: tuple[str, ...] = ()
    resolved_durations: dict[str, float] = field(default_factory=dict)

    def error_messages(self) -> list[str]:
        return [i.message for i in self.issues if i.severity == "error"]

    def summary(self) -> str:
        errs = [i for i in self.issues if i.severity == "error"]
        if not errs:
            return "Ready"
        if len(errs) == 1:
            return errs[0].message
        return f"{len(errs)} preflight issues ({errs[0].message})"


def _normalize_staged_maps(staged_custom_map: Any) -> set[str]:
    if staged_custom_map is None:
        return set()
    if isinstance(staged_custom_map, str):
        return {staged_custom_map.strip().lower()} if staged_custom_map.strip() else set()
    map_name = getattr(staged_custom_map, "map_name", None)
    if isinstance(map_name, str) and map_name.strip():
        return {map_name.strip().lower()}
    if isinstance(staged_custom_map, Collection):
        result: set[str] = set()
        for item in staged_custom_map:
            result.update(_normalize_staged_maps(item))
        return result
    return set()


def resolve_film_asset_path(raw: str, *, base_dir: Path | None = None, field_name: str = "path") -> Path:
    resolved = validate_path_string(raw, field_name=field_name, base_dir=base_dir)
    assert resolved is not None
    if not resolved.is_absolute() and base_dir is not None:
        return (Path(base_dir).resolve() / resolved).resolve()
    return resolved.resolve()


def preflight_film(
    film: Film,
    *,
    base_dir: str | Path | None = None,
    staged_custom_map: Any = None,
) -> FilmPreflightReport:
    """Validate every enabled shot's files, projects, demos, custom maps, trims, and overlaps."""
    base = Path(base_dir).resolve() if base_dir is not None else None
    staged_maps = _normalize_staged_maps(staged_custom_map)
    issues: list[FilmPreflightIssue] = []
    missing_ids: list[str] = []
    resolved_durations: dict[str, float] = {}

    if film.output_path:
        try:
            validate_path_string(film.output_path, field_name="output_path", base_dir=base)
        except ValueError as exc:
            issues.append(FilmPreflightIssue("", "invalid_output_path", str(exc)))

    enabled = film.enabled_shots()
    if not enabled:
        issues.append(FilmPreflightIssue("", "no_enabled_shots", "Film has no enabled shots."))
        return FilmPreflightReport(ok=False, issues=tuple(issues))

    for shot in enabled:
        shot_missing = False
        # 1. Shot path + readable .dolly.json project
        resolved_shot: Path | None = None
        try:
            resolved_shot = resolve_film_asset_path(
                shot.shot_path, base_dir=base, field_name=f"shot[{shot.shot_id}].shot_path"
            )
        except ValueError as exc:
            issues.append(FilmPreflightIssue(shot.shot_id, "invalid_shot_path", str(exc)))
            shot_missing = True

        proj_dur: float | None = None
        if resolved_shot is not None:
            if not resolved_shot.is_file():
                issues.append(
                    FilmPreflightIssue(
                        shot.shot_id,
                        "missing_shot_file",
                        f"Shot '{shot.label}' missing .dolly.json: {resolved_shot}",
                    )
                )
                shot_missing = True
            else:
                try:
                    proj = Project.load(resolved_shot)
                    proj_dur = float(getattr(proj, "duration", 0.0) or 0.0)
                    if proj_dur <= 0.0:
                        issues.append(
                            FilmPreflightIssue(
                                shot.shot_id,
                                "invalid_shot_duration",
                                f"Shot '{shot.label}' project has zero duration.",
                            )
                        )
                    else:
                        resolved_durations[shot.shot_id] = proj_dur
                except Exception as exc:
                    issues.append(
                        FilmPreflightIssue(
                            shot.shot_id,
                            "unreadable_shot_project",
                            f"Shot '{shot.label}' failed to load project: {exc}",
                        )
                    )
                    shot_missing = True

        # 2. Trim bounds against resolved duration (or cached duration if project missing)
        dur_ref = proj_dur if (proj_dur is not None and proj_dur > 0.0) else shot.duration_s
        if shot.trim_in_s < 0.0 or shot.trim_in_s >= dur_ref:
            issues.append(
                FilmPreflightIssue(
                    shot.shot_id,
                    "invalid_trim",
                    f"Shot '{shot.label}' trim_in_s ({shot.trim_in_s:.3f}s) is out of range for duration {dur_ref:.3f}s.",
                )
            )
        elif shot.trim_out_s is not None and (
            shot.trim_out_s <= shot.trim_in_s or shot.trim_out_s > dur_ref + 1e-6
        ):
            issues.append(
                FilmPreflightIssue(
                    shot.shot_id,
                    "invalid_trim",
                    f"Shot '{shot.label}' trim_out_s ({shot.trim_out_s:.3f}s) is invalid for "
                    f"[{shot.trim_in_s:.3f}s, {dur_ref:.3f}s].",
                )
            )

        # 3. Mode-specific checks (replay .dem / stage custom map)
        if shot.mode == "replay" and shot.demo_path:
            try:
                resolved_demo = resolve_film_asset_path(
                    shot.demo_path, base_dir=base, field_name=f"shot[{shot.shot_id}].demo_path"
                )
                if not resolved_demo.is_file():
                    issues.append(
                        FilmPreflightIssue(
                            shot.shot_id,
                            "missing_demo_file",
                            f"Shot '{shot.label}' missing replay .dem: {resolved_demo}",
                        )
                    )
                    shot_missing = True
            except ValueError as exc:
                issues.append(FilmPreflightIssue(shot.shot_id, "invalid_demo_path", str(exc)))
                shot_missing = True
        elif shot.mode == "stage" and shot.stage_map:
            smap = shot.stage_map.strip().lower()
            if smap not in BUILTIN_STAGE_MAPS:
                try:
                    custom_maps.validate_custom_map_name(smap)
                except custom_maps.CustomMapError as exc:
                    issues.append(
                        FilmPreflightIssue(
                            shot.shot_id,
                            "invalid_stage_map",
                            f"Shot '{shot.label}' has invalid stage_map '{shot.stage_map}': {exc}",
                        )
                    )
                    shot_missing = True
                else:
                    if smap not in staged_maps:
                        issues.append(
                            FilmPreflightIssue(
                                shot.shot_id,
                                "unmounted_custom_map",
                                f"Shot '{shot.label}' requires custom stage map '{smap}', which is not staged/mounted.",
                            )
                        )
                        shot_missing = True

        if shot_missing:
            missing_ids.append(shot.shot_id)

    # 4. Transition overlap check against resolved durations
    for idx in range(1, len(enabled)):
        prev = enabled[idx - 1]
        cur = enabled[idx]
        if cur.transition_in == "cut":
            continue
        try:
            prev_eff = effective_duration_s(prev, resolved_duration_s=resolved_durations.get(prev.shot_id))
            cur_eff = effective_duration_s(cur, resolved_duration_s=resolved_durations.get(cur.shot_id))
        except ValueError:
            continue
        limit = min(prev_eff, cur_eff) * 0.5
        if cur.transition_duration_s >= limit:
            issues.append(
                FilmPreflightIssue(
                    cur.shot_id,
                    "invalid_transition_overlap",
                    f"Shot '{cur.label}' transition ({cur.transition_duration_s:.3f}s) must be < {limit:.3f}s.",
                )
            )

    ok = not any(i.severity == "error" for i in issues)
    return FilmPreflightReport(
        ok=ok,
        issues=tuple(issues),
        missing_shot_ids=tuple(missing_ids),
        resolved_durations=resolved_durations,
    )


def save_film(film: Film, path: str | Path) -> Path:
    """Atomically write *film* as UTF-8 `.dlyfilm` JSON via temp -> fsync -> replace_retrying."""
    target = Path(path)
    validate_film(film, base_dir=target.parent)
    target.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(film.to_dict(), indent=2, ensure_ascii=False).encode("utf-8")
    if len(raw) > MAX_FILM_BYTES:
        raise ValueError(f"Film file exceeds {MAX_FILM_BYTES} bytes ({len(raw)} bytes).")
    tmp = target.with_name(f".{target.name}.{secrets.token_hex(8)}.tmp")
    try:
        with tmp.open("wb") as handle:
            handle.write(raw)
            handle.flush()
            os.fsync(handle.fileno())
        file_ops.replace_retrying(tmp, target)
    finally:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
    return target


def load_film(path: str | Path) -> Film:
    """Load and validate a `.dlyfilm` JSON file, rejecting duplicate JSON keys and unsafe paths."""
    source = Path(path)
    raw_bytes = source.read_bytes()
    if len(raw_bytes) > MAX_FILM_BYTES:
        raise ValueError(f"Film file exceeds {MAX_FILM_BYTES} bytes ({len(raw_bytes)} bytes).")
    payload = json.loads(raw_bytes.decode("utf-8-sig"), object_pairs_hook=_unique_object)
    return Film.from_dict(payload, base_dir=source.parent)


def _slugify_id(name: str, fallback: str = "shot") -> str:
    slug = _SLUG_STRIP_RE.sub("-", str(name or "").strip().lower()).strip("-._")
    if not slug or not slug[0].isalnum():
        slug = fallback
    return slug[:48]


def film_shot_from_project(
    project: Project,
    shot_path: str | Path,
    *,
    demo_path: str | Path | None = None,
    stage_map: str | None = None,
    shot_id: str | None = None,
    label: str | None = None,
    mode: str | None = None,
    transition_in: str = "cut",
    transition_duration_s: float = 0.0,
    audio_gain: float = 1.0,
    trim_in_s: float = 0.0,
    trim_out_s: float | None = None,
    enabled: bool = True,
) -> FilmShot:
    """Build a validated FilmShot from a loaded Dolly Project and its `.dolly.json` path."""
    proj_name = str(getattr(project, "name", "") or "").strip() or Path(shot_path).stem.removesuffix(".dolly")
    duration = float(getattr(project, "duration", 0.0) or 0.0)
    if duration <= 0.0:
        raise ValueError(f"Project '{proj_name}' must have positive duration (> 0s) to add to a film.")
    inferred_mode = mode if mode is not None else ("stage" if stage_map else "replay")
    final_id = shot_id or f"{_slugify_id(proj_name)}-{secrets.token_hex(3)}"
    return FilmShot(
        shot_id=final_id,
        shot_path=str(shot_path),
        label=label or proj_name,
        mode=inferred_mode,
        demo_path=str(demo_path) if demo_path else None,
        stage_map=stage_map,
        duration_s=duration,
        trim_in_s=trim_in_s,
        trim_out_s=trim_out_s,
        transition_in=transition_in,
        transition_duration_s=transition_duration_s,
        audio_gain=audio_gain,
        enabled=enabled,
    )


def add_shot(film: Film, shot: FilmShot, *, index: int | None = None) -> FilmShot:
    """Insert *shot* into *film* (validating uniqueness and transition overlaps atomically)."""
    if len(film.shots) >= MAX_FILM_SHOTS:
        raise ValueError(f"Film exceeds maximum shot count ({MAX_FILM_SHOTS}).")
    if any(s.shot_id == shot.shot_id for s in film.shots):
        raise ValueError(f"Duplicate shot_id: {shot.shot_id!r}")
    candidate = list(film.shots)
    if index is None or index >= len(candidate):
        candidate.append(shot)
    else:
        candidate.insert(max(0, int(index)), shot)
    probe = Film(
        name=film.name,
        fps=film.fps,
        resolution=film.resolution,
        codec=film.codec,
        output_path=film.output_path,
        shots=candidate,
    )
    validate_transition_overlaps(probe)
    film.shots = candidate
    return shot


def remove_shot(film: Film, shot_id: str) -> bool:
    """Remove *shot_id* from *film*, clamping/validating neighboring transitions safely."""
    idx = next((i for i, s in enumerate(film.shots) if s.shot_id == shot_id), -1)
    if idx < 0:
        return False
    candidate = [s for s in film.shots if s.shot_id != shot_id]
    # If removing a shot made a following shot's transition exceed its new neighbor's half-length,
    # clamp it cleanly or fall back to cut so removal never strands the film in an invalid state.
    adjusted: list[FilmShot] = []
    prev_enabled: FilmShot | None = None
    for s in candidate:
        cur = s
        if cur.enabled and prev_enabled is not None and cur.transition_in != "cut":
            limit = max_transition_duration_s(prev_enabled, cur)
            if cur.transition_duration_s >= limit:
                clamped = clamp_transition_duration_s(prev_enabled, cur, cur.transition_duration_s)
                if clamped <= 0.0:
                    cur = replace(cur, transition_in="cut", transition_duration_s=0.0)
                else:
                    cur = replace(cur, transition_duration_s=clamped)
        adjusted.append(cur)
        if cur.enabled:
            prev_enabled = cur
    film.shots = adjusted
    return True


def move_shot(film: Film, shot_id: str, delta: int) -> bool:
    """Move *shot_id* by *delta* positions in *film.shots*."""
    idx = next((i for i, s in enumerate(film.shots) if s.shot_id == shot_id), -1)
    if idx < 0:
        return False
    target = idx + int(delta)
    if not (0 <= target < len(film.shots)) or target == idx:
        return False
    candidate = list(film.shots)
    item = candidate.pop(idx)
    candidate.insert(target, item)
    # Clamp any transition whose new neighbor is shorter.
    adjusted: list[FilmShot] = []
    prev_enabled: FilmShot | None = None
    for s in candidate:
        cur = s
        if cur.enabled and prev_enabled is not None and cur.transition_in != "cut":
            limit = max_transition_duration_s(prev_enabled, cur)
            if cur.transition_duration_s >= limit:
                clamped = clamp_transition_duration_s(prev_enabled, cur, cur.transition_duration_s)
                if clamped <= 0.0:
                    cur = replace(cur, transition_in="cut", transition_duration_s=0.0)
                else:
                    cur = replace(cur, transition_duration_s=clamped)
        adjusted.append(cur)
        if cur.enabled:
            prev_enabled = cur
    film.shots = adjusted
    return True


def update_shot(film: Film, shot_id: str, **changes: Any) -> FilmShot:
    """Atomically update fields on *shot_id* and validate the updated film."""
    idx = next((i for i, s in enumerate(film.shots) if s.shot_id == shot_id), -1)
    if idx < 0:
        raise KeyError(f"Unknown shot_id: {shot_id!r}")
    old = film.shots[idx]
    data = old.to_dict()
    data.update(changes)
    if data.get("transition_in") == "cut" and "transition_duration_s" not in changes:
        data["transition_duration_s"] = 0.0
    updated = FilmShot.from_dict(data)
    candidate = list(film.shots)
    candidate[idx] = updated
    probe = Film(
        name=film.name,
        fps=film.fps,
        resolution=film.resolution,
        codec=film.codec,
        output_path=film.output_path,
        shots=candidate,
    )
    validate_transition_overlaps(probe)
    film.shots = candidate
    return updated


_SHA256_HEX_RE = re.compile(r"^[0-9a-fA-F]{64}\Z")


def _resolve_pack_shot_source(shot: FilmShot, base: Path | None) -> Path:
    """Resolve *shot.shot_path* for packing, refusing missing files or symlink escapes."""
    validate_path_string(
        shot.shot_path,
        field_name=f"shot[{shot.shot_id}].shot_path",
        base_dir=base,
    )
    raw = Path(shot.shot_path)
    if not raw.is_absolute():
        if base is not None:
            base_resolved = base.resolve()
            cur = base
            for part in raw.parts:
                cur = cur / part
                if cur.is_symlink():
                    raise ValueError(
                        f"Shot '{shot.shot_id}' path traverses a symlink: {shot.shot_path!r}"
                    )
            resolved = cur.resolve()
            try:
                resolved.relative_to(base_resolved)
            except ValueError as exc:
                raise ValueError(
                    f"Shot '{shot.shot_id}' escapes film directory '{base_resolved}': {shot.shot_path!r}"
                ) from exc
        else:
            if raw.is_symlink() or raw.parent.is_symlink():
                raise ValueError(
                    f"Shot '{shot.shot_id}' shot_path must not be a symlink: {shot.shot_path!r}"
                )
            resolved = raw.resolve()
    else:
        if raw.is_symlink():
            raise ValueError(
                f"Shot '{shot.shot_id}' shot_path must not be a symlink: {shot.shot_path!r}"
            )
        if base is not None:
            base_resolved = base.resolve()
            try:
                rel = raw.relative_to(base)
            except ValueError:
                rel = None
            if rel is not None:
                cur = base
                for part in rel.parts:
                    cur = cur / part
                    if cur.is_symlink():
                        raise ValueError(
                            f"Shot '{shot.shot_id}' path traverses a symlink: {shot.shot_path!r}"
                        )
                resolved = raw.resolve()
                try:
                    resolved.relative_to(base_resolved)
                except ValueError as exc:
                    raise ValueError(
                        f"Shot '{shot.shot_id}' escapes film directory '{base_resolved}': {shot.shot_path!r}"
                    ) from exc
            else:
                if raw.parent.is_symlink():
                    raise ValueError(
                        f"Shot '{shot.shot_id}' parent directory must not be a symlink: {shot.shot_path!r}"
                    )
                resolved = raw.resolve()
        else:
            if raw.parent.is_symlink():
                raise ValueError(
                    f"Shot '{shot.shot_id}' parent directory must not be a symlink: {shot.shot_path!r}"
                )
            resolved = raw.resolve()

    if not resolved.is_file():
        raise FileNotFoundError(f"Shot '{shot.shot_id}' missing .dolly.json: {resolved}")
    return resolved


def export_film_pack(
    film: Film,
    dest_path: str | Path,
    *,
    base_dir: str | Path | None = None,
) -> Path:
    """Atomically bundle *film* and all shot `.dolly.json` files into a portable `.dlyfilmpack` ZIP."""
    target = Path(dest_path)
    base = Path(base_dir) if base_dir is not None else None
    validate_film(film, base_dir=base.resolve() if base is not None else None)

    if len(film.shots) + 2 > MAX_FILM_PACK_ENTRIES:
        raise ValueError(
            f"Film pack exceeds maximum entry limit ({MAX_FILM_PACK_ENTRIES} entries)."
        )

    shot_blobs: list[tuple[str, bytes]] = []
    manifest_shots: dict[str, dict[str, Any]] = {}
    portable_shots: list[FilmShot] = []
    total_bytes = 0

    for idx, shot in enumerate(film.shots, start=1):
        source_file = _resolve_pack_shot_source(shot, base)
        shot_bytes = source_file.read_bytes()
        total_bytes += len(shot_bytes)
        if total_bytes > MAX_FILM_PACK_BYTES:
            raise ValueError(
                f"Film pack exceeds maximum uncompressed size ({MAX_FILM_PACK_BYTES} bytes)."
            )
        member_name = f"shots/{idx:02d}_{shot.shot_id}.dolly.json"
        digest = hashlib.sha256(shot_bytes).hexdigest()
        shot_blobs.append((member_name, shot_bytes))
        manifest_shots[member_name] = {
            "shot_id": shot.shot_id,
            "sha256": digest,
            "size": len(shot_bytes),
            "demo_path": shot.demo_path,
            "demo_basename": Path(shot.demo_path).name if shot.demo_path else None,
        }
        portable_shots.append(replace(shot, shot_path=member_name))

    portable_film = Film(
        name=film.name,
        fps=film.fps,
        resolution=film.resolution,
        codec=film.codec,
        output_path="",
        shots=portable_shots,
    )
    film_bytes = json.dumps(portable_film.to_dict(), indent=2, ensure_ascii=False).encode("utf-8")
    if len(film_bytes) > MAX_FILM_BYTES:
        raise ValueError(f"Film file exceeds {MAX_FILM_BYTES} bytes ({len(film_bytes)} bytes).")
    film_sha256 = hashlib.sha256(film_bytes).hexdigest()

    manifest = {
        "format": FILM_PACK_FORMAT,
        "version": FILM_PACK_VERSION,
        "film_entry": "film.dlyfilm",
        "film_sha256": film_sha256,
        "film_name": film.name,
        "shots": manifest_shots,
    }
    manifest_bytes = json.dumps(manifest, indent=2, ensure_ascii=False).encode("utf-8")
    total_bytes += len(film_bytes) + len(manifest_bytes)
    if total_bytes > MAX_FILM_PACK_BYTES:
        raise ValueError(
            f"Film pack exceeds maximum uncompressed size ({MAX_FILM_PACK_BYTES} bytes)."
        )

    target.parent.mkdir(parents=True, exist_ok=True)
    tmp = target.with_name(f".{target.name}.{secrets.token_hex(8)}.tmp")
    try:
        with tmp.open("wb") as raw_handle:
            with zipfile.ZipFile(raw_handle, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("manifest.json", manifest_bytes)
                zf.writestr("film.dlyfilm", film_bytes)
                for member_name, shot_bytes in shot_blobs:
                    zf.writestr(member_name, shot_bytes)
            raw_handle.flush()
            os.fsync(raw_handle.fileno())
        file_ops.replace_retrying(tmp, target)
    finally:
        try:
            tmp.unlink(missing_ok=True)
        except OSError:
            pass
    return target


def _validate_pack_member_name(name: str, *, is_dir: bool = False) -> str:
    if not isinstance(name, str) or not name:
        raise ValueError("Film pack contains an empty archive entry name.")
    if _has_control_or_nul(name):
        raise ValueError(f"Film pack entry contains NUL or control characters: {name!r}")
    if "\\" in name or name.startswith("/") or ":" in name:
        raise ValueError(f"Film pack entry has an unsafe path: {name!r}")
    trimmed = name[:-1] if (is_dir and name.endswith("/")) else name
    if not trimmed or trimmed.endswith("/"):
        raise ValueError(f"Film pack entry has an invalid path: {name!r}")
    segments = trimmed.split("/")
    for seg in segments:
        if not seg or seg in (".", ".."):
            raise ValueError(f"Film pack entry contains path traversal: {name!r}")
    return trimmed


def _read_zip_member_bounded(zf: zipfile.ZipFile, info: zipfile.ZipInfo, remaining: int) -> bytes:
    chunks: list[bytes] = []
    read_total = 0
    with zf.open(info, "r") as stream:
        while True:
            chunk = stream.read(min(65536, remaining - read_total + 1))
            if not chunk:
                break
            read_total += len(chunk)
            if read_total > remaining:
                raise ValueError(
                    f"Film pack exceeds maximum uncompressed size ({MAX_FILM_PACK_BYTES} bytes)."
                )
            chunks.append(chunk)
    return b"".join(chunks)


def import_film_pack(
    pack_path: str | Path,
    extract_dir: str | Path,
) -> tuple[Film, Path]:
    """Validate and extract a `.dlyfilmpack` bundle into *extract_dir*, returning ``(Film, film_path)``."""
    pack = Path(pack_path)
    if not pack.is_file():
        raise FileNotFoundError(f"Film pack not found: {pack}")

    entries: dict[str, bytes] = {}
    seen_exact: set[str] = set()
    seen_folded: set[str] = set()
    total_uncompressed = 0

    try:
        with zipfile.ZipFile(pack, "r") as zf:
            infos = zf.infolist()
            if not infos:
                raise ValueError("Film pack archive is empty.")
            if len(infos) > MAX_FILM_PACK_ENTRIES:
                raise ValueError(
                    f"Film pack exceeds maximum entry limit ({MAX_FILM_PACK_ENTRIES})."
                )
            for info in infos:
                mode = (info.external_attr >> 16) & 0xFFFF
                if stat.S_ISLNK(mode):
                    raise ValueError(f"Film pack contains a symlink entry: {info.filename!r}")
                file_type = stat.S_IFMT(mode)
                if file_type and file_type not in (stat.S_IFREG, stat.S_IFDIR):
                    raise ValueError(
                        f"Film pack contains an unsupported special file: {info.filename!r}"
                    )
                is_dir = info.is_dir()
                norm_name = _validate_pack_member_name(info.filename, is_dir=is_dir)
                folded = norm_name.casefold()
                if norm_name in seen_exact or folded in seen_folded:
                    raise ValueError(f"Film pack contains duplicate member: {norm_name!r}")
                seen_exact.add(norm_name)
                seen_folded.add(folded)
                if is_dir:
                    continue
                if info.file_size < 0 or info.file_size > MAX_FILM_PACK_BYTES:
                    raise ValueError(
                        f"Film pack entry '{norm_name}' exceeds maximum size ({MAX_FILM_PACK_BYTES} bytes)."
                    )
                remaining = MAX_FILM_PACK_BYTES - total_uncompressed
                if remaining <= 0 and info.file_size > 0:
                    raise ValueError(
                        f"Film pack exceeds maximum uncompressed size ({MAX_FILM_PACK_BYTES} bytes)."
                    )
                blob = _read_zip_member_bounded(zf, info, remaining)
                total_uncompressed += len(blob)
                entries[norm_name] = blob
    except zipfile.BadZipFile as exc:
        raise ValueError(f"Invalid film pack archive: {exc}") from exc

    if "manifest.json" not in entries:
        raise ValueError("Film pack is missing manifest.json.")
    try:
        manifest = json.loads(
            entries["manifest.json"].decode("utf-8-sig"),
            object_pairs_hook=_unique_object,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"Film pack manifest.json is invalid JSON: {exc}") from exc

    if not isinstance(manifest, dict):
        raise ValueError("Film pack manifest.json must be a JSON object.")
    if manifest.get("format") != FILM_PACK_FORMAT:
        raise ValueError(f"Invalid film pack format: {manifest.get('format')!r}")
    if manifest.get("version") != FILM_PACK_VERSION:
        raise ValueError(f"Unsupported film pack version: {manifest.get('version')!r}")

    film_entry_raw = manifest.get("film_entry")
    if not isinstance(film_entry_raw, str):
        raise ValueError("Film pack manifest.json is missing a valid film_entry.")
    film_entry = _validate_pack_member_name(film_entry_raw, is_dir=False)
    if film_entry not in entries:
        raise ValueError(f"Film pack is missing film entry {film_entry!r}.")

    film_sha_expected = manifest.get("film_sha256")
    if film_sha_expected is not None:
        if not isinstance(film_sha_expected, str) or not _SHA256_HEX_RE.fullmatch(film_sha_expected):
            raise ValueError("Film pack manifest.json has an invalid film_sha256 digest.")
        actual_film_sha = hashlib.sha256(entries[film_entry]).hexdigest()
        if not hmac.compare_digest(actual_film_sha, film_sha_expected.lower()):
            raise ValueError(
                f"Film pack SHA-256 mismatch for {film_entry!r}: expected {film_sha_expected.lower()}, got {actual_film_sha}."
            )

    raw_shots = manifest.get("shots")
    if not isinstance(raw_shots, dict):
        raise ValueError("Film pack manifest.json 'shots' must be an object mapping entries to digests.")

    verified_shot_entries: set[str] = set()
    for raw_key, meta in raw_shots.items():
        if not isinstance(raw_key, str):
            raise ValueError("Film pack manifest shot keys must be strings.")
        entry_name = _validate_pack_member_name(raw_key, is_dir=False)
        if entry_name not in entries:
            raise ValueError(f"Film pack is missing manifest shot entry {entry_name!r}.")
        if isinstance(meta, dict):
            expected_sha = meta.get("sha256")
            expected_size = meta.get("size")
        elif isinstance(meta, str):
            expected_sha = meta
            expected_size = None
        else:
            raise ValueError(f"Film pack manifest metadata for {entry_name!r} is invalid.")
        if not isinstance(expected_sha, str) or not _SHA256_HEX_RE.fullmatch(expected_sha):
            raise ValueError(f"Film pack manifest has invalid sha256 for {entry_name!r}.")
        blob = entries[entry_name]
        if expected_size is not None:
            if not _is_int(expected_size) or expected_size != len(blob):
                raise ValueError(
                    f"Film pack size mismatch for {entry_name!r}: expected {expected_size}, got {len(blob)}."
                )
        actual_sha = hashlib.sha256(blob).hexdigest()
        if not hmac.compare_digest(actual_sha, expected_sha.lower()):
            raise ValueError(
                f"Film pack SHA-256 mismatch for {entry_name!r}: expected {expected_sha.lower()}, got {actual_sha}."
            )
        verified_shot_entries.add(entry_name)

    allowed_members = {"manifest.json", film_entry} | verified_shot_entries
    unexpected = sorted(set(entries) - allowed_members)
    if unexpected:
        raise ValueError(f"Film pack contains unlisted archive member(s): {', '.join(unexpected[:5])}")

    film_raw = entries[film_entry]
    if len(film_raw) > MAX_FILM_BYTES:
        raise ValueError(f"Film file exceeds {MAX_FILM_BYTES} bytes ({len(film_raw)} bytes).")
    try:
        film_payload = json.loads(
            film_raw.decode("utf-8-sig"),
            object_pairs_hook=_unique_object,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"Film pack {film_entry!r} is invalid JSON: {exc}") from exc
    parsed_film = Film.from_dict(film_payload)
    for shot in parsed_film.shots:
        norm_shot = _validate_pack_member_name(shot.shot_path, is_dir=False)
        if norm_shot not in verified_shot_entries:
            raise ValueError(
                f"Film pack shot '{shot.shot_id}' references unverified member {shot.shot_path!r}."
            )

    dest_root = Path(extract_dir)
    dest_root.mkdir(parents=True, exist_ok=True)
    dest_resolved = dest_root.resolve()

    to_write = [film_entry, *sorted(verified_shot_entries)]
    for member_name in to_write:
        cur = dest_resolved
        parts = member_name.split("/")
        for part in parts[:-1]:
            cur = cur / part
            if cur.is_symlink():
                raise ValueError(f"Extraction directory contains symlink at {cur}")
            cur.mkdir(exist_ok=True)
        dest_file = cur / parts[-1]
        if dest_file.is_symlink():
            raise ValueError(f"Extraction target is a symlink: {dest_file}")
        resolved_target = dest_file.resolve()
        try:
            resolved_target.relative_to(dest_resolved)
        except ValueError as exc:
            raise ValueError(f"Extraction target escapes destination: {member_name!r}") from exc
        tmp = resolved_target.with_name(f".{resolved_target.name}.{secrets.token_hex(8)}.tmp")
        try:
            with tmp.open("wb") as handle:
                handle.write(entries[member_name])
                handle.flush()
                os.fsync(handle.fileno())
            file_ops.replace_retrying(tmp, resolved_target)
        finally:
            try:
                tmp.unlink(missing_ok=True)
            except OSError:
                pass

    film_path = (dest_resolved / film_entry).resolve()
    return load_film(film_path), film_path


__all__ = (
    "BUILTIN_STAGE_MAPS",
    "CutPoint",
    "FILM_EXTENSION",
    "FILM_FORMAT",
    "FILM_PACK_EXTENSION",
    "FILM_PACK_FORMAT",
    "FILM_PACK_VERSION",
    "FILM_VERSION",
    "Film",
    "FilmPreflightIssue",
    "FilmPreflightReport",
    "FilmShot",
    "MAX_AUDIO_GAIN",
    "MAX_FILM_BYTES",
    "MAX_FILM_PACK_BYTES",
    "MAX_FILM_PACK_ENTRIES",
    "MAX_FILM_SHOTS",
    "MAX_FPS",
    "MAX_TRANSITION_S",
    "MIN_AUDIO_GAIN",
    "MIN_FPS",
    "MIN_TRANSITION_S",
    "VALID_MODES",
    "VALID_TRANSITIONS",
    "add_shot",
    "clamp_transition_duration_s",
    "cut_points",
    "effective_duration_s",
    "export_film_pack",
    "film_shot_from_project",
    "import_film_pack",
    "load_film",
    "max_transition_duration_s",
    "move_shot",
    "preflight_film",
    "remove_shot",
    "resolve_film_asset_path",
    "save_film",
    "total_duration_s",
    "update_shot",
    "validate_film",
    "validate_path_string",
    "validate_resolution",
    "validate_shot_id",
    "validate_transition_overlaps",
)
