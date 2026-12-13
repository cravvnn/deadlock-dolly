"""Parametric physical camera rigs for Deadlock Dolly (L3-19).

Rail / Dolly Track, Crane / Jib, Orbit, and Tripod Empty rigs are authored as
deterministic parametric objects and compiled into standard ``dolly.path.Keyframe``
sequences. Playback, speed curves, shutter motion blur, and camera/USD exports
therefore consume compiled rig shots with zero rig-specific special cases.

Source coordinate conventions (matching ``dolly.cinema``):
+X forward at yaw 0, +Y at yaw 90, +Z up; positive pitch looks down.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
from typing import TYPE_CHECKING, Any

from . import cinema

if TYPE_CHECKING:
    from .path import Keyframe, Project

STANDARD_ASPECT = 16.0 / 9.0
ASPECT_MIN = 0.5
ASPECT_MAX = 4.0


RIG_TYPES = ("rail", "crane", "orbit", "tripod")
RIG_LABELS = {
    "rail": "Rail / Dolly Track",
    "crane": "Crane / Jib",
    "orbit": "Orbit",
    "tripod": "Tripod Empty",
}
RIG_EASES = ("linear", "ease_in", "ease_out", "ease_in_out")
RAIL_MODES = ("polyline", "arc")
AIM_MODES = ("target", "tangent", "fixed")

MAX_CAMERA_RIGS = 32
MAX_RAIL_POINTS = 64
MIN_SAMPLES = 2
MAX_SAMPLES = 1000
DEFAULT_SAMPLES = 24
MIN_DURATION = 0.05
MAX_DURATION = 3600.0
MAX_TIME = 86400.0
COORD_LIMIT = 1e6
MAX_RADIUS = 1e5
MAX_BOOM = 1e5
MAX_BANK_LIMIT = 60.0
MAX_BANK_GAIN = 10.0
MAX_DAMPING = 10.0
MAX_SWEEP_DEGREES = 3600.0
MAX_ANGLE_STEP_DEG = 30.0
RIG_ID_LIMIT = 64
RIG_NAME_LIMIT = 64


def _finite(value: Any, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{label} must be a finite number")
    number = float(value)
    if not math.isfinite(number):
        raise ValueError(f"{label} must be a finite number")
    return number


def _bounded(value: Any, label: str, low: float, high: float) -> float:
    number = _finite(value, label)
    if not low <= number <= high:
        raise ValueError(f"{label} must be between {low:g} and {high:g}")
    return number


def _int_bounded(value: Any, label: str, low: int, high: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise ValueError(f"{label} must be a whole number between {low} and {high}")
    return value


def _vec3(value: Any, label: str, limit: float = COORD_LIMIT) -> tuple[float, float, float]:
    if not isinstance(value, (tuple, list)) or len(value) != 3:
        raise ValueError(f"{label} must be three numbers")
    return (
        _bounded(value[0], f"{label}[0]", -limit, limit),
        _bounded(value[1], f"{label}[1]", -limit, limit),
        _bounded(value[2], f"{label}[2]", -limit, limit),
    )


def _text(value: Any, label: str, limit: int, *, allow_empty: bool = False) -> str:
    if not isinstance(value, str):
        raise ValueError(f"{label} must be text")
    if not allow_empty and not value.strip():
        raise ValueError(f"{label} must be nonempty text")
    if len(value) > limit or any(ord(c) < 32 or ord(c) == 127 or 0xD800 <= ord(c) <= 0xDFFF for c in value):
        raise ValueError(f"{label} must be readable text no longer than {limit} characters")
    return value


def rig_ease_progress(ease: str, u: float) -> float:
    """Normalized progress ``e(u)`` in [0, 1] for ``u`` in [0, 1]."""
    if ease not in RIG_EASES:
        raise ValueError("Rig ease must be one of: " + ", ".join(RIG_EASES))
    if not math.isfinite(u):
        return 0.0
    u = min(1.0, max(0.0, float(u)))
    if ease == "linear":
        return u
    if ease == "ease_in":
        return u * u
    if ease == "ease_out":
        return 1.0 - (1.0 - u) * (1.0 - u)
    return u * u * (3.0 - 2.0 * u)


def aim_angles(position: tuple[float, float, float],
               target: tuple[float, float, float]) -> tuple[float, float | None] | None:
    """Source ``(pitch, yaw)`` aiming from ``position`` to ``target`` (matches ``cinema.apply_look_at``)."""
    dx = target[0] - position[0]
    dy = target[1] - position[1]
    dz = target[2] - position[2]
    horiz = math.hypot(dx, dy)
    if horiz < 1e-4 and abs(dz) < 1e-4:
        return None
    pitch = math.degrees(math.atan2(-dz, horiz))
    yaw = math.degrees(math.atan2(dy, dx)) if horiz >= 1e-4 else None
    return pitch, yaw


def _unwrap_step(previous: float, raw: float) -> float:
    """Advance ``previous`` by the shortest signed delta to ``raw`` (continuous unwrapping)."""
    return previous + cinema.wrap180(raw - previous)


@dataclass(frozen=True)
class CameraRig:
    """Parametric physical camera rig specification persisted in ``.dolly.json``."""

    rig_id: str
    rig_type: str = "rail"
    name: str = ""
    start_time: float = 0.0
    duration: float = 4.0
    samples: int = DEFAULT_SAMPLES
    ease: str = "ease_in_out"
    fov: float = 90.0
    aspect_ratio: float = STANDARD_ASPECT
    lens_scale: float | None = None
    # Shared target / focus options
    look_at_pos: tuple[float, float, float] | None = None
    look_at_uid: int = 0
    look_at_anchor: str = "head"
    look_at_offset: tuple[float, float, float] = (0.0, 0.0, 0.0)
    focus_uid: int = 0
    focus_anchor: str = "head"
    # Rail / Dolly Track parameters
    points: tuple[tuple[float, float, float], ...] = ()
    track_mode: str = "polyline"
    arc_height: float = 0.0
    aim_mode: str = "tangent"
    base_angles: tuple[float, float, float] = (0.0, 0.0, 0.0)
    bank_limit: float = 0.0
    bank_gain: float = 1.0
    # Crane / Jib parameters
    pivot: tuple[float, float, float] = (0.0, 0.0, 0.0)
    boom_length: float = 200.0
    start_yaw: float = 0.0
    end_yaw: float = 90.0
    start_pitch: float = 10.0
    end_pitch: float = 45.0
    stabilize_head: bool = True
    # Orbit parameters
    center: tuple[float, float, float] = (0.0, 0.0, 0.0)
    radius: float = 200.0
    height_offset: float = 64.0
    start_angle: float = 0.0
    end_angle: float = 360.0
    helix_lift: float = 0.0
    pitch_offset: float = 0.0
    yaw_offset: float = 0.0
    roll: float = 0.0
    # Tripod Empty parameters
    position: tuple[float, float, float] = (0.0, 0.0, 0.0)
    end_angles: tuple[float, float, float] | None = None
    pan_damping: float = 0.0
    tilt_damping: float = 0.0
    roll_damping: float = 0.0


def validate_rig(rig: Any) -> CameraRig:
    """Validate a :class:`CameraRig` and return it, or raise ``ValueError``."""
    if not isinstance(rig, CameraRig):
        raise ValueError("Camera rig must be a CameraRig")
    _text(rig.rig_id, "Rig id", RIG_ID_LIMIT)
    _text(rig.name, "Rig name", RIG_NAME_LIMIT, allow_empty=True)
    if rig.rig_type not in RIG_TYPES:
        raise ValueError("Rig type must be one of: " + ", ".join(RIG_TYPES))
    start_time = _bounded(rig.start_time, "Rig start time", 0.0, MAX_TIME)
    duration = _bounded(rig.duration, "Rig duration", MIN_DURATION, MAX_DURATION)
    if start_time + duration > MAX_TIME:
        raise ValueError("Rig end time exceeds the supported shot duration")
    _int_bounded(rig.samples, "Rig sample count", MIN_SAMPLES, MAX_SAMPLES)
    if rig.ease not in RIG_EASES:
        raise ValueError("Rig ease must be one of: " + ", ".join(RIG_EASES))
    _bounded(rig.fov, "Rig FOV", 1.0, 179.0)
    _bounded(rig.aspect_ratio, "Rig aspect ratio", ASPECT_MIN, ASPECT_MAX)
    if rig.lens_scale is not None:
        _bounded(rig.lens_scale, "Rig lens scale", 0.001, 100.0)
    if rig.look_at_pos is not None:
        _vec3(rig.look_at_pos, "Rig look_at_pos")
    _int_bounded(rig.look_at_uid, "Rig look_at_uid", 0, cinema.UID_MAX)
    if rig.look_at_anchor not in cinema.ANCHORS:
        raise ValueError("Rig look_at_anchor must be one of: " + ", ".join(cinema.ANCHORS))
    _vec3(rig.look_at_offset, "Rig look_at_offset", limit=cinema.OFFSET_LIMIT)
    _int_bounded(rig.focus_uid, "Rig focus_uid", 0, cinema.UID_MAX)
    if rig.focus_anchor not in cinema.ANCHORS:
        raise ValueError("Rig focus_anchor must be one of: " + ", ".join(cinema.ANCHORS))
    _vec3(rig.base_angles, "Rig base_angles", limit=MAX_SWEEP_DEGREES)

    if rig.rig_type == "rail":
        if not isinstance(rig.points, tuple) or not 2 <= len(rig.points) <= MAX_RAIL_POINTS:
            raise ValueError(f"Rail rig needs between 2 and {MAX_RAIL_POINTS} track points")
        for idx, pt in enumerate(rig.points):
            _vec3(pt, f"Rail point {idx}")
        if rig.track_mode not in RAIL_MODES:
            raise ValueError("Rail track_mode must be one of: " + ", ".join(RAIL_MODES))
        _bounded(rig.arc_height, "Rail arc_height", -MAX_RADIUS, MAX_RADIUS)
        if rig.aim_mode not in AIM_MODES:
            raise ValueError("Rail aim_mode must be one of: " + ", ".join(AIM_MODES))
        _bounded(rig.bank_limit, "Rail bank_limit", 0.0, MAX_BANK_LIMIT)
        _bounded(rig.bank_gain, "Rail bank_gain", 0.0, MAX_BANK_GAIN)
    elif rig.rig_type == "crane":
        _vec3(rig.pivot, "Crane pivot")
        _bounded(rig.boom_length, "Crane boom_length", 1e-3, MAX_BOOM)
        start_yaw = _bounded(rig.start_yaw, "Crane start_yaw", -MAX_SWEEP_DEGREES, MAX_SWEEP_DEGREES)
        end_yaw = _bounded(rig.end_yaw, "Crane end_yaw", -MAX_SWEEP_DEGREES, MAX_SWEEP_DEGREES)
        if abs(end_yaw - start_yaw) > MAX_SWEEP_DEGREES:
            raise ValueError(f"Crane yaw sweep cannot exceed {MAX_SWEEP_DEGREES:g} degrees")
        _bounded(rig.start_pitch, "Crane start_pitch", -89.0, 89.0)
        _bounded(rig.end_pitch, "Crane end_pitch", -89.0, 89.0)
        if type(rig.stabilize_head) is not bool:
            raise ValueError("Crane stabilize_head must be true or false")
    elif rig.rig_type == "orbit":
        _vec3(rig.center, "Orbit center")
        _bounded(rig.radius, "Orbit radius", 1e-3, MAX_RADIUS)
        _bounded(rig.height_offset, "Orbit height_offset", -MAX_RADIUS, MAX_RADIUS)
        start_angle = _bounded(rig.start_angle, "Orbit start_angle", -MAX_SWEEP_DEGREES, MAX_SWEEP_DEGREES)
        end_angle = _bounded(rig.end_angle, "Orbit end_angle", -MAX_SWEEP_DEGREES, MAX_SWEEP_DEGREES)
        if abs(end_angle - start_angle) > MAX_SWEEP_DEGREES:
            raise ValueError(f"Orbit angle sweep cannot exceed {MAX_SWEEP_DEGREES:g} degrees")
        _bounded(rig.helix_lift, "Orbit helix_lift", -MAX_RADIUS, MAX_RADIUS)
        _bounded(rig.pitch_offset, "Orbit pitch_offset", -89.0, 89.0)
        _bounded(rig.yaw_offset, "Orbit yaw_offset", -360.0, 360.0)
        _bounded(rig.roll, "Orbit roll", -180.0, 180.0)
    elif rig.rig_type == "tripod":
        _vec3(rig.position, "Tripod position")
        if rig.end_angles is not None:
            _vec3(rig.end_angles, "Tripod end_angles", limit=MAX_SWEEP_DEGREES)
        _bounded(rig.pan_damping, "Tripod pan_damping", 0.0, MAX_DAMPING)
        _bounded(rig.tilt_damping, "Tripod tilt_damping", 0.0, MAX_DAMPING)
        _bounded(rig.roll_damping, "Tripod roll_damping", 0.0, MAX_DAMPING)

    return rig


_COMMON_JSON_FIELDS = frozenset({
    "rig_id", "rig_type", "name", "start_time", "duration", "samples", "ease",
    "fov", "aspect_ratio", "lens_scale",
    "look_at_pos", "look_at_uid", "look_at_anchor", "look_at_offset",
    "focus_uid", "focus_anchor",
})
_TYPE_JSON_FIELDS = {
    "rail": frozenset({"points", "track_mode", "arc_height", "aim_mode", "base_angles",
                       "bank_limit", "bank_gain"}),
    "crane": frozenset({"pivot", "boom_length", "start_yaw", "end_yaw", "start_pitch",
                        "end_pitch", "stabilize_head", "base_angles"}),
    "orbit": frozenset({"center", "radius", "height_offset", "start_angle", "end_angle",
                        "helix_lift", "pitch_offset", "yaw_offset", "roll"}),
    "tripod": frozenset({"position", "base_angles", "end_angles", "pan_damping",
                         "tilt_damping", "roll_damping"}),
}


def rig_to_dict(rig: CameraRig) -> dict[str, Any]:
    """Serialize a validated :class:`CameraRig` to a JSON-compatible dictionary."""
    validate_rig(rig)
    out: dict[str, Any] = {
        "rig_id": rig.rig_id,
        "rig_type": rig.rig_type,
        "start_time": float(rig.start_time),
        "duration": float(rig.duration),
        "samples": int(rig.samples),
        "ease": rig.ease,
        "fov": float(rig.fov),
        "aspect_ratio": float(rig.aspect_ratio),
    }
    if rig.name:
        out["name"] = rig.name
    if rig.lens_scale is not None:
        out["lens_scale"] = float(rig.lens_scale)
    if rig.look_at_pos is not None:
        out["look_at_pos"] = [float(v) for v in rig.look_at_pos]
    if rig.look_at_uid:
        out["look_at_uid"] = int(rig.look_at_uid)
        out["look_at_anchor"] = rig.look_at_anchor
    if rig.look_at_offset != (0.0, 0.0, 0.0):
        out["look_at_offset"] = [float(v) for v in rig.look_at_offset]
    if rig.focus_uid:
        out["focus_uid"] = int(rig.focus_uid)
        out["focus_anchor"] = rig.focus_anchor

    if rig.rig_type == "rail":
        out["points"] = [[float(c) for c in pt] for pt in rig.points]
        out["track_mode"] = rig.track_mode
        if rig.arc_height != 0.0:
            out["arc_height"] = float(rig.arc_height)
        out["aim_mode"] = rig.aim_mode
        if rig.base_angles != (0.0, 0.0, 0.0):
            out["base_angles"] = [float(v) for v in rig.base_angles]
        if rig.bank_limit != 0.0:
            out["bank_limit"] = float(rig.bank_limit)
            out["bank_gain"] = float(rig.bank_gain)
    elif rig.rig_type == "crane":
        out["pivot"] = [float(v) for v in rig.pivot]
        out["boom_length"] = float(rig.boom_length)
        out["start_yaw"] = float(rig.start_yaw)
        out["end_yaw"] = float(rig.end_yaw)
        out["start_pitch"] = float(rig.start_pitch)
        out["end_pitch"] = float(rig.end_pitch)
        out["stabilize_head"] = bool(rig.stabilize_head)
        if rig.base_angles != (0.0, 0.0, 0.0):
            out["base_angles"] = [float(v) for v in rig.base_angles]
    elif rig.rig_type == "orbit":
        out["center"] = [float(v) for v in rig.center]
        out["radius"] = float(rig.radius)
        out["height_offset"] = float(rig.height_offset)
        out["start_angle"] = float(rig.start_angle)
        out["end_angle"] = float(rig.end_angle)
        if rig.helix_lift != 0.0:
            out["helix_lift"] = float(rig.helix_lift)
        if rig.pitch_offset != 0.0:
            out["pitch_offset"] = float(rig.pitch_offset)
        if rig.yaw_offset != 0.0:
            out["yaw_offset"] = float(rig.yaw_offset)
        if rig.roll != 0.0:
            out["roll"] = float(rig.roll)
    elif rig.rig_type == "tripod":
        out["position"] = [float(v) for v in rig.position]
        out["base_angles"] = [float(v) for v in rig.base_angles]
        if rig.end_angles is not None:
            out["end_angles"] = [float(v) for v in rig.end_angles]
        out["pan_damping"] = float(rig.pan_damping)
        out["tilt_damping"] = float(rig.tilt_damping)
        out["roll_damping"] = float(rig.roll_damping)

    return out


def rig_from_dict(value: Any) -> CameraRig:
    """Deserialize and validate a :class:`CameraRig` from a JSON object."""
    if not isinstance(value, dict):
        raise ValueError("Camera rig must be an object")
    if "rig_id" not in value or "rig_type" not in value:
        raise ValueError("Camera rig is missing required field: rig_id or rig_type")
    rig_type = value["rig_type"]
    if not isinstance(rig_type, str) or rig_type not in RIG_TYPES:
        raise ValueError("Rig type must be one of: " + ", ".join(RIG_TYPES))
    allowed = _COMMON_JSON_FIELDS | _TYPE_JSON_FIELDS[rig_type]
    unknown = set(value) - allowed
    if unknown:
        raise ValueError("Unknown camera rig field(s): " + ", ".join(sorted(unknown)))

    kwargs: dict[str, Any] = {
        "rig_id": value["rig_id"],
        "rig_type": rig_type,
    }
    if "name" in value:
        kwargs["name"] = value["name"]
    for float_field in (
        "start_time", "duration", "fov", "aspect_ratio", "lens_scale",
        "arc_height", "bank_limit", "bank_gain",
        "boom_length", "start_yaw", "end_yaw", "start_pitch", "end_pitch",
        "radius", "height_offset", "start_angle", "end_angle", "helix_lift",
        "pitch_offset", "yaw_offset", "roll",
        "pan_damping", "tilt_damping", "roll_damping",
    ):
        if float_field in value:
            raw = value[float_field]
            kwargs[float_field] = None if raw is None else _finite(raw, f"Rig {float_field}")
    for int_field in ("samples", "look_at_uid", "focus_uid"):
        if int_field in value:
            kwargs[int_field] = value[int_field]
    for str_field in ("ease", "look_at_anchor", "focus_anchor", "track_mode", "aim_mode"):
        if str_field in value:
            kwargs[str_field] = value[str_field]
    if "stabilize_head" in value:
        kwargs["stabilize_head"] = value["stabilize_head"]
    for vec_field, limit in (
        ("look_at_pos", COORD_LIMIT),
        ("look_at_offset", cinema.OFFSET_LIMIT),
        ("base_angles", MAX_SWEEP_DEGREES),
        ("end_angles", MAX_SWEEP_DEGREES),
        ("pivot", COORD_LIMIT),
        ("center", COORD_LIMIT),
        ("position", COORD_LIMIT),
    ):
        if vec_field in value:
            raw = value[vec_field]
            kwargs[vec_field] = None if raw is None else _vec3(raw, f"Rig {vec_field}", limit=limit)
    if "points" in value:
        raw_pts = value["points"]
        if not isinstance(raw_pts, (list, tuple)):
            raise ValueError("Rail points must be a list")
        kwargs["points"] = tuple(_vec3(pt, f"Rail point {i}") for i, pt in enumerate(raw_pts))

    return validate_rig(CameraRig(**kwargs))


# -- Geometry & compilation helpers -----------------------------------------------

def _resolve_target(rig: CameraRig, project: Project | None, time_s: float) -> tuple[float, float, float] | None:
    """Resolve optional look-at target at shot time ``time_s``."""
    ox, oy, oz = rig.look_at_offset
    if rig.look_at_uid and project is not None:
        anchor = cinema.anchor_position(project, rig.look_at_uid, rig.look_at_anchor, time_s)
        if anchor is not None:
            return (anchor[0] + ox, anchor[1] + oy, anchor[2] + oz)
    if rig.look_at_pos is not None:
        return (rig.look_at_pos[0] + ox, rig.look_at_pos[1] + oy, rig.look_at_pos[2] + oz)
    return None


def _catmull_rom(p0: tuple[float, float, float], p1: tuple[float, float, float],
                 p2: tuple[float, float, float], p3: tuple[float, float, float],
                 t: float) -> tuple[float, float, float]:
    t2 = t * t
    t3 = t2 * t
    return tuple(
        0.5 * (
            (2.0 * p1[i])
            + (-p0[i] + p2[i]) * t
            + (2.0 * p0[i] - 5.0 * p1[i] + 4.0 * p2[i] - p3[i]) * t2
            + (-p0[i] + 3.0 * p1[i] - 3.0 * p2[i] + p3[i]) * t3
        )
        for i in range(3)
    )  # type: ignore[return-value]


def _build_rail_lut(points: tuple[tuple[float, float, float], ...],
                    track_mode: str, arc_height: float,
                    subdivisions: int = 128) -> tuple[list[float], list[tuple[float, float, float]]]:
    """Build an arc-length-parameterized lookup table ``(cum_dist, positions)``."""
    if track_mode == "polyline":
        sampled = list(points)
    elif len(points) == 2:
        p0, p1 = points
        mid = ((p0[0] + p1[0]) * 0.5, (p0[1] + p1[1]) * 0.5, (p0[2] + p1[2]) * 0.5 + arc_height)
        sampled = []
        for i in range(subdivisions + 1):
            u = i / subdivisions
            om = 1.0 - u
            sampled.append((
                om * om * p0[0] + 2.0 * om * u * mid[0] + u * u * p1[0],
                om * om * p0[1] + 2.0 * om * u * mid[1] + u * u * p1[1],
                om * om * p0[2] + 2.0 * om * u * mid[2] + u * u * p1[2],
            ))
    else:
        n_seg = len(points) - 1
        ext = [
            (2.0 * points[0][0] - points[1][0],
             2.0 * points[0][1] - points[1][1],
             2.0 * points[0][2] - points[1][2]),
            *points,
            (2.0 * points[-1][0] - points[-2][0],
             2.0 * points[-1][1] - points[-2][1],
             2.0 * points[-1][2] - points[-2][2]),
        ]
        per_seg = max(8, subdivisions // n_seg)
        sampled = []
        for seg in range(n_seg):
            steps = per_seg + (1 if seg == n_seg - 1 else 0)
            for j in range(steps):
                u = j / per_seg
                sampled.append(_catmull_rom(ext[seg], ext[seg + 1], ext[seg + 2], ext[seg + 3], u))

    dists = [0.0]
    for a, b in zip(sampled, sampled[1:]):
        dists.append(dists[-1] + math.sqrt((b[0] - a[0]) ** 2 + (b[1] - a[1]) ** 2 + (b[2] - a[2]) ** 2))
    return dists, sampled


def _sample_lut(dists: list[float], positions: list[tuple[float, float, float]],
                fraction: float) -> tuple[tuple[float, float, float], tuple[float, float, float]]:
    """Sample ``(position, tangent)`` at arc-length fraction ``fraction`` in [0, 1]."""
    total = dists[-1]
    if total < 1e-6:
        return positions[0], (1.0, 0.0, 0.0)
    target_d = min(total, max(0.0, fraction * total))
    # Binary search active segment
    lo, hi = 0, len(dists) - 2
    while lo < hi:
        mid = (lo + hi + 1) // 2
        if dists[mid] <= target_d:
            lo = mid
        else:
            hi = mid - 1
    seg_len = dists[lo + 1] - dists[lo]
    a, b = positions[lo], positions[lo + 1]
    if seg_len < 1e-9:
        return a, (1.0, 0.0, 0.0)
    alpha = (target_d - dists[lo]) / seg_len
    pos = (
        a[0] + (b[0] - a[0]) * alpha,
        a[1] + (b[1] - a[1]) * alpha,
        a[2] + (b[2] - a[2]) * alpha,
    )
    tangent = ((b[0] - a[0]) / seg_len, (b[1] - a[1]) / seg_len, (b[2] - a[2]) / seg_len)
    return pos, tangent


def _effective_sample_count(rig: CameraRig, override: int | None) -> int:
    count = rig.samples if override is None else _int_bounded(override, "Sample count", MIN_SAMPLES, MAX_SAMPLES)
    if rig.rig_type == "orbit":
        sweep = abs(rig.end_angle - rig.start_angle)
        min_needed = math.ceil(sweep / MAX_ANGLE_STEP_DEG) + 1
        count = max(count, min_needed)
    elif rig.rig_type == "crane":
        sweep = abs(rig.end_yaw - rig.start_yaw)
        min_needed = math.ceil(sweep / MAX_ANGLE_STEP_DEG) + 1
        count = max(count, min_needed)
    return min(MAX_SAMPLES, max(MIN_SAMPLES, count))


def _make_keyframe(rig: CameraRig, time_s: float, pos: tuple[float, float, float],
                   pitch: float, yaw: float, roll: float) -> "Keyframe":
    from .path import Keyframe
    return Keyframe(
        time=round(float(time_s), 6) + 0.0,
        x=float(pos[0]),
        y=float(pos[1]),
        z=float(pos[2]),
        pitch=float(pitch),
        yaw=float(yaw),
        roll=float(roll),
        fov=float(rig.fov),
        aspect_ratio=float(rig.aspect_ratio),
        lens_scale=(None if rig.lens_scale is None else float(rig.lens_scale)),
    )


def _compile_rail(rig: CameraRig, project: Project | None, count: int) -> list[Keyframe]:
    dists, positions = _build_rail_lut(rig.points, rig.track_mode, rig.arc_height)
    keys: list[Keyframe] = []
    prev_yaw: float | None = None
    eps = 1.0 / max(count * 4, 64)
    for i in range(count):
        u = i / (count - 1)
        t = rig.start_time + u * rig.duration
        s = rig_ease_progress(rig.ease, u)
        pos, tangent = _sample_lut(dists, positions, s)
        target = _resolve_target(rig, project, t)
        if target is not None:
            aim = aim_angles(pos, target)
            if aim is not None:
                pitch, raw_yaw = aim
                yaw = rig.base_angles[1] if raw_yaw is None else raw_yaw
            else:
                pitch, yaw = rig.base_angles[0], rig.base_angles[1]
        elif rig.aim_mode == "tangent":
            horiz = math.hypot(tangent[0], tangent[1])
            pitch = math.degrees(math.atan2(-tangent[2], horiz)) + rig.base_angles[0]
            yaw = (math.degrees(math.atan2(tangent[1], tangent[0])) + rig.base_angles[1]
                   if horiz >= 1e-4 else rig.base_angles[1])
        else:
            pitch, yaw = rig.base_angles[0], rig.base_angles[1]

        if prev_yaw is not None:
            yaw = _unwrap_step(prev_yaw, yaw)
        prev_yaw = yaw

        roll = rig.base_angles[2]
        if rig.bank_limit > 0.0:
            _, t_prev = _sample_lut(dists, positions, max(0.0, s - eps))
            _, t_next = _sample_lut(dists, positions, min(1.0, s + eps))
            h_prev = math.degrees(math.atan2(t_prev[1], t_prev[0]))
            h_next = math.degrees(math.atan2(t_next[1], t_next[0]))
            d_heading = cinema.wrap180(h_next - h_prev)
            bank = d_heading * rig.bank_gain
            roll = max(-rig.bank_limit, min(rig.bank_limit, roll + bank))
        keys.append(_make_keyframe(rig, t, pos, pitch, yaw, roll))
    return keys


def _compile_crane(rig: CameraRig, project: Project | None, count: int) -> list[Keyframe]:
    keys: list[Keyframe] = []
    prev_yaw: float | None = None
    px, py, pz = rig.pivot
    for i in range(count):
        u = i / (count - 1)
        t = rig.start_time + u * rig.duration
        s = rig_ease_progress(rig.ease, u)
        az = rig.start_yaw + (rig.end_yaw - rig.start_yaw) * s
        el = rig.start_pitch + (rig.end_pitch - rig.start_pitch) * s
        az_rad = math.radians(az)
        el_rad = math.radians(el)
        horiz = rig.boom_length * math.cos(el_rad)
        pos = (
            px + horiz * math.cos(az_rad),
            py + horiz * math.sin(az_rad),
            pz + rig.boom_length * math.sin(el_rad),
        )
        target = _resolve_target(rig, project, t)
        if target is not None:
            aim = aim_angles(pos, target)
            if aim is not None:
                pitch, raw_yaw = aim
                yaw = az + rig.base_angles[1] if raw_yaw is None else raw_yaw
            else:
                pitch, yaw = rig.base_angles[0], az + rig.base_angles[1]
            if prev_yaw is not None:
                yaw = _unwrap_step(prev_yaw, yaw)
            roll = 0.0 if rig.stabilize_head else rig.base_angles[2]
        elif rig.stabilize_head:
            pitch = rig.base_angles[0]
            yaw = az + rig.base_angles[1]
            roll = 0.0
        else:
            pitch = -el + rig.base_angles[0]
            yaw = az + rig.base_angles[1]
            roll = rig.base_angles[2]
        prev_yaw = yaw
        keys.append(_make_keyframe(rig, t, pos, pitch, yaw, roll))
    return keys


def _compile_orbit(rig: CameraRig, project: Project | None, count: int) -> list[Keyframe]:
    keys: list[Keyframe] = []
    prev_yaw: float | None = None
    ox, oy, oz = rig.look_at_offset
    for i in range(count):
        u = i / (count - 1)
        t = rig.start_time + u * rig.duration
        s = rig_ease_progress(rig.ease, u)
        center = rig.center
        if rig.look_at_uid and project is not None:
            anchor = cinema.anchor_position(project, rig.look_at_uid, rig.look_at_anchor, t)
            if anchor is not None:
                center = (anchor[0] + ox, anchor[1] + oy, anchor[2] + oz)
        angle = rig.start_angle + (rig.end_angle - rig.start_angle) * s
        rad = math.radians(angle)
        z_off = rig.height_offset + rig.helix_lift * s
        pos = (
            center[0] + rig.radius * math.cos(rad),
            center[1] + rig.radius * math.sin(rad),
            center[2] + z_off,
        )
        if rig.look_at_pos is not None:
            target = (rig.look_at_pos[0] + ox, rig.look_at_pos[1] + oy, rig.look_at_pos[2] + oz)
            aim = aim_angles(pos, target)
            if aim is not None:
                pitch = aim[0] + rig.pitch_offset
                raw_yaw = (angle + 180.0) if aim[1] is None else aim[1]
                yaw = raw_yaw + rig.yaw_offset
            else:
                pitch = rig.pitch_offset
                yaw = angle + 180.0 + rig.yaw_offset
            if prev_yaw is not None:
                yaw = _unwrap_step(prev_yaw, yaw)
        else:
            # Analytical inward aim toward the orbit center keeps yaw strictly
            # continuous and unwrapped across arbitrary >180 degree sweeps.
            pitch = math.degrees(math.atan2(z_off, rig.radius)) + rig.pitch_offset
            yaw = angle + 180.0 + rig.yaw_offset
        prev_yaw = yaw
        keys.append(_make_keyframe(rig, t, pos, pitch, yaw, rig.roll))
    return keys


def _damp_axis(current: float, desired: float, dt: float, tau: float) -> float:
    if tau <= 0.0 or dt <= 0.0:
        return desired
    alpha = 1.0 - math.exp(-dt / tau)
    return current + (desired - current) * alpha


def _compile_tripod(rig: CameraRig, project: Project | None, count: int) -> list[Keyframe]:
    keys: list[Keyframe] = []
    pos = rig.position
    cur_pitch, cur_yaw, cur_roll = rig.base_angles
    prev_t = rig.start_time
    for i in range(count):
        u = i / (count - 1)
        t = rig.start_time + u * rig.duration
        dt = t - prev_t
        s = rig_ease_progress(rig.ease, u)
        target = _resolve_target(rig, project, t)
        if target is not None:
            aim = aim_angles(pos, target)
            if aim is not None:
                des_pitch = aim[0]
                des_yaw = cur_yaw if aim[1] is None else _unwrap_step(cur_yaw, aim[1])
            else:
                des_pitch, des_yaw = cur_pitch, cur_yaw
            des_roll = (
                rig.base_angles[2] + (rig.end_angles[2] - rig.base_angles[2]) * s
                if rig.end_angles is not None else rig.base_angles[2]
            )
        elif rig.end_angles is not None:
            des_pitch = rig.base_angles[0] + (rig.end_angles[0] - rig.base_angles[0]) * s
            des_yaw = rig.base_angles[1] + (rig.end_angles[1] - rig.base_angles[1]) * s
            des_roll = rig.base_angles[2] + (rig.end_angles[2] - rig.base_angles[2]) * s
        else:
            des_pitch, des_yaw, des_roll = rig.base_angles

        if i == 0:
            cur_pitch, cur_yaw, cur_roll = des_pitch, des_yaw, des_roll
        else:
            cur_pitch = _damp_axis(cur_pitch, des_pitch, dt, rig.tilt_damping)
            cur_yaw = _damp_axis(cur_yaw, des_yaw, dt, rig.pan_damping)
            cur_roll = _damp_axis(cur_roll, des_roll, dt, rig.roll_damping)
        prev_t = t
        keys.append(_make_keyframe(rig, t, pos, cur_pitch, cur_yaw, cur_roll))
    return keys


def compile_rig_to_keys(rig: CameraRig, *, project: Project | None = None,
                        sample_count: int | None = None) -> list[Keyframe]:
    """Deterministically compile ``rig`` into standard Dolly :class:`Keyframe`s."""
    validate_rig(rig)
    count = _effective_sample_count(rig, sample_count)
    if rig.rig_type == "rail":
        return _compile_rail(rig, project, count)
    if rig.rig_type == "crane":
        return _compile_crane(rig, project, count)
    if rig.rig_type == "orbit":
        return _compile_orbit(rig, project, count)
    return _compile_tripod(rig, project, count)


def rig_gizmo_points(rig: CameraRig, *, project: Project | None = None,
                     segments: int = 32) -> dict[str, Any]:
    """Deterministic 3D viewport gizmo geometry for ``rig``."""
    validate_rig(rig)
    segments = _int_bounded(segments, "Gizmo segments", 4, 256)
    keys = compile_rig_to_keys(rig, project=project, sample_count=min(MAX_SAMPLES, segments + 1))
    path_pts = [(k.x, k.y, k.z) for k in keys]
    gizmo: dict[str, Any] = {
        "rig_id": rig.rig_id,
        "rig_type": rig.rig_type,
        "path": path_pts,
    }
    if rig.rig_type == "rail":
        gizmo["control_points"] = list(rig.points)
    elif rig.rig_type == "crane":
        gizmo["pivot"] = rig.pivot
        gizmo["boom_start"] = path_pts[0]
        gizmo["boom_end"] = path_pts[-1]
    elif rig.rig_type == "orbit":
        gizmo["center"] = rig.center
        gizmo["radius"] = rig.radius
    elif rig.rig_type == "tripod":
        gizmo["pivot"] = rig.position
        target = _resolve_target(rig, project, rig.start_time)
        if target is not None:
            gizmo["aim_target"] = target
    return gizmo


# -- Project helpers (immutable, undo-friendly) -----------------------------------

def _upsert_rig(rigs: list[CameraRig], rig: CameraRig) -> list[CameraRig]:
    updated = [r for r in rigs if r.rig_id != rig.rig_id]
    if len(updated) >= MAX_CAMERA_RIGS:
        raise ValueError(f"A shot holds at most {MAX_CAMERA_RIGS} camera rigs")
    updated.append(rig)
    return updated


def apply_rig_to_project(project: Project, rig: CameraRig, *,
                         replace_existing: bool = True,
                         save_rig: bool = True,
                         sync_cinema: bool = False) -> Project:
    """Compile ``rig`` onto ``project`` and return a validated copy.

    When ``replace_existing`` is True (default), the active camera's keyframes
    are replaced with the compiled rig keys. Otherwise, compiled keys replace
    only keys falling inside ``[rig.start_time, rig.start_time + rig.duration]``.
    """
    validate_rig(rig)
    compiled = compile_rig_to_keys(rig, project=project)
    if replace_existing:
        keyframes = compiled
    else:
        t0 = rig.start_time - 1e-6
        t1 = rig.start_time + rig.duration + 1e-6
        kept = [k for k in project.keyframes if k.time < t0 or k.time > t1]
        keyframes = sorted([*kept, *compiled], key=lambda k: k.time)

    rigs = _upsert_rig(list(getattr(project, "camera_rigs", ())), rig) if save_rig else list(
        getattr(project, "camera_rigs", ()))
    updates: dict[str, Any] = {"keyframes": keyframes, "camera_rigs": rigs}
    if sync_cinema and rig.focus_uid:
        updates["cinema"] = replace(project.cinema, focus_uid=rig.focus_uid,
                                    focus_anchor=rig.focus_anchor)
    # Preserve continuous >180 degree rig sweeps cleanly in unwrapped mode when needed.
    if rig.rig_type in ("orbit", "crane"):
        sweep = abs((rig.end_angle - rig.start_angle) if rig.rig_type == "orbit"
                    else (rig.end_yaw - rig.start_yaw))
        if sweep > 180.0 and project.rotation_mode != "unwrapped":
            updates["rotation_mode"] = "unwrapped"
    candidate = replace(project, **updates)
    candidate.validate()
    return candidate


def add_rig(project: Project, rig: CameraRig, *, compile_keys: bool = True) -> Project:
    """Add or update ``rig`` on ``project``, optionally compiling its keys."""
    validate_rig(rig)
    if compile_keys:
        return apply_rig_to_project(project, rig, replace_existing=True, save_rig=True)
    rigs = _upsert_rig(list(getattr(project, "camera_rigs", ())), rig)
    candidate = replace(project, camera_rigs=rigs)
    candidate.validate()
    return candidate


def remove_rig(project: Project, rig_id: str) -> Project:
    """Remove ``rig_id`` from ``project.camera_rigs`` (leaving baked keyframes intact)."""
    rigs = [r for r in getattr(project, "camera_rigs", ()) if r.rig_id != rig_id]
    candidate = replace(project, camera_rigs=rigs)
    candidate.validate()
    return candidate


def compile_project_rig(project: Project, rig_id: str, *, replace_existing: bool = True) -> Project:
    """Recompile stored rig ``rig_id`` onto ``project``."""
    rig = next((r for r in getattr(project, "camera_rigs", ()) if r.rig_id == rig_id), None)
    if rig is None:
        raise ValueError(f"Camera rig not found: {rig_id}")
    return apply_rig_to_project(project, rig, replace_existing=replace_existing, save_rig=True)


def build_quick_rig(
    rig_type: str,
    *,
    anchor: tuple[float, float, float],
    yaw: float = 0.0,
    start_time: float = 0.0,
    duration: float = 4.0,
    span: float = 220.0,
    sweep: float = 360.0,
    lift: float = 0.0,
    ease: str = "ease_in_out",
    samples: int = 0,
    fov: float = 90.0,
    aspect_ratio: float = STANDARD_ASPECT,
    lens_scale: float | None = None,
    rig_id: str | None = None,
    name: str | None = None,
) -> CameraRig:
    """Build a ready-to-compile :class:`CameraRig` from compact quick-authoring inputs.

    Shared by both the desktop Physical Camera Rigs dialog and the in-game
    Camera Rig drawer so both surfaces compile identical deterministic paths.
    """
    if rig_type not in RIG_TYPES:
        raise ValueError("Rig type must be one of: " + ", ".join(RIG_TYPES))
    if ease not in RIG_EASES:
        raise ValueError("Rig ease must be one of: " + ", ".join(RIG_EASES))
    sx, sy, sz = _vec3(anchor, "Rig anchor")
    a0 = _finite(yaw, "Rig yaw")
    a1 = a0 + _bounded(sweep, "Rig sweep", -MAX_SWEEP_DEGREES, MAX_SWEEP_DEGREES)
    span_val = _bounded(span, "Rig span", 1.0, MAX_RADIUS)
    lift_val = _bounded(lift, "Rig lift", -COORD_LIMIT, COORD_LIMIT)
    dur_val = _bounded(duration, "Rig duration", MIN_DURATION, MAX_DURATION)
    count = int(samples) if int(samples) >= MIN_SAMPLES else max(
        DEFAULT_SAMPLES, int(abs(sweep) // 15) + 1
    )
    count = min(MAX_SAMPLES, max(MIN_SAMPLES, count))
    common: dict[str, Any] = dict(
        rig_id=rig_id or f"{rig_type}-1",
        name=name or RIG_LABELS[rig_type],
        rig_type=rig_type,
        start_time=max(0.0, _finite(start_time, "Rig start time")),
        duration=dur_val,
        samples=count,
        ease=ease,
        fov=_finite(fov, "Rig FOV"),
        aspect_ratio=_bounded(aspect_ratio, "Rig aspect ratio", ASPECT_MIN, ASPECT_MAX),
        lens_scale=lens_scale,
    )
    if rig_type == "rail":
        rad = math.radians(a0)
        dx = math.cos(rad) * span_val
        dy = math.sin(rad) * span_val
        return CameraRig(
            **common,
            points=((sx, sy, sz), (sx + dx, sy + dy, sz + lift_val)),
            track_mode="arc" if abs(lift_val) > 1e-6 else "polyline",
            arc_height=lift_val,
        )
    if rig_type == "crane":
        return CameraRig(
            **common,
            pivot=(sx, sy, sz),
            boom_length=max(1.0, abs(span_val)),
            start_yaw=a0,
            end_yaw=a1,
            start_pitch=10.0,
            end_pitch=45.0,
        )
    if rig_type == "orbit":
        return CameraRig(
            **common,
            center=(sx, sy, sz),
            radius=max(1.0, abs(span_val)),
            height_offset=64.0,
            start_angle=a0,
            end_angle=a1,
            helix_lift=lift_val,
        )
    return CameraRig(
        **common,
        position=(sx, sy, sz),
        base_angles=(0.0, a0, 0.0),
        end_angles=(0.0, a1, 0.0),
        pan_damping=0.25,
        tilt_damping=0.25,
    )


def build_stage_bone_camera_keyframes(
    project: Project,
    *,
    hero_uid: int,
    start_s: float,
    duration_s: float,
    offsets: Sequence[float] = (-95.0, 0.0, 12.0, 0.0, 0.0, 0.0),
    lock_vertical_aim: bool = False,
    bone_z_offset: float = 64.0,
    sample_hz: float = 12.0,
    fov: float = 90.0,
    aspect_ratio: float | None = None,
) -> list[Keyframe]:
    """Sample bone-following Stage camera keyframes for ``[start_s, start_s + duration_s]``.

    Evaluates the Stage hero's ``anim_timeline`` Move keys (falling back to its
    static placed transform), adds the bone height plus local 6-DoF offsets
    ``(forward, right, up, pitch, yaw, roll)``, and returns editable ``Keyframe``s
    compatible with Curves, multi-cam cuts, and AE/USD export.
    """
    uid = int(hero_uid)
    obj = next((o for o in (getattr(project, "objects", None) or ()) if int(getattr(o, "uid", 0) or 0) == uid), None)
    if obj is None:
        raise ValueError("Choose a placed Stage hero before appending a bone camera.")
    t0 = max(0.0, float(start_s))
    dur = max(0.25, min(60.0, float(duration_s)))
    hz = max(2.0, min(30.0, float(sample_hz or 12.0)))
    steps = max(2, min(180, int(round(dur * hz)) + 1))

    base_pos = tuple(float(v) for v in (getattr(obj, "position", None) or (0.0, 0.0, 0.0))[:3])
    base_ang = tuple(float(v) for v in (getattr(obj, "angles", None) or (0.0, 0.0, 0.0))[:3])
    scale = float(getattr(obj, "scale", 1.0) or 1.0)
    off = list(offsets[:6]) + [0.0] * max(0, 6 - len(offsets))
    fwd_off, right_off, up_off, dpitch, dyaw, droll = (float(v) for v in off[:6])

    tl = getattr(project, "anim_timeline", None) or {}
    def _move_t(m: dict[str, Any]) -> float:
        raw = m.get("time_s")
        if raw is None:
            raw = m.get("time", 0.0)
        return float(raw or 0.0)

    moves = sorted(
        [m for m in (tl.get("moves") or ()) if int(m.get("uid", 0) or 0) == uid],
        key=_move_t,
    )

    def _lerp_angle(a: float, b: float, u: float) -> float:
        d = (b - a + 180.0) % 360.0 - 180.0
        return a + d * u

    def _sample_hero(t: float) -> tuple[tuple[float, float, float], tuple[float, float, float]]:
        if not moves:
            return base_pos, base_ang
        if t <= _move_t(moves[0]):
            p = moves[0].get("position") or base_pos
            a = moves[0].get("angles") or base_ang
            return (float(p[0]), float(p[1]), float(p[2])), (float(a[0]), float(a[1]), float(a[2]))
        if t >= _move_t(moves[-1]):
            p = moves[-1].get("position") or base_pos
            a = moves[-1].get("angles") or base_ang
            return (float(p[0]), float(p[1]), float(p[2])), (float(a[0]), float(a[1]), float(a[2]))
        for i in range(len(moves) - 1):
            t_a = _move_t(moves[i])
            t_b = _move_t(moves[i + 1])
            if t_a <= t <= t_b:
                u = (t - t_a) / max(1e-6, t_b - t_a)
                pa = moves[i].get("position") or base_pos
                pb = moves[i + 1].get("position") or base_pos
                aa = moves[i].get("angles") or base_ang
                ab = moves[i + 1].get("angles") or base_ang
                pos = tuple(float(pa[k]) + (float(pb[k]) - float(pa[k])) * u for k in range(3))
                ang = tuple(_lerp_angle(float(aa[k]), float(ab[k]), u) for k in range(3))
                return pos, ang  # type: ignore[return-value]
        return base_pos, base_ang

    from .path import Keyframe

    aspect = float(aspect_ratio if aspect_ratio is not None else getattr(project, "standard_aspect", 16.0 / 9.0))
    clamped_fov = max(1.0, min(179.0, float(fov)))
    keys: list[Keyframe] = []
    for i in range(steps):
        u = i / float(steps - 1)
        t = round(t0 + u * dur, 4)
        pos, ang = _sample_hero(t)
        pitch = 0.0 if lock_vertical_aim else ang[0]
        yaw = ang[1]
        yr = math.radians(yaw)
        pr = math.radians(pitch)
        cp, sp = math.cos(pr), math.sin(pr)
        cy, sy = math.cos(yr), math.sin(yr)
        fwd = (cp * cy, cp * sy, -sp)
        right = (sy, -cy, 0.0)
        up = (sp * cy, sp * sy, cp)
        bx = pos[0]
        by = pos[1]
        bz = pos[2] + float(bone_z_offset) * scale
        cx = bx + fwd[0] * fwd_off + right[0] * right_off + up[0] * up_off
        cy_pos = by + fwd[1] * fwd_off + right[1] * right_off + up[1] * up_off
        cz = bz + fwd[2] * fwd_off + right[2] * right_off + up[2] * up_off
        out_pitch = max(-89.0, min(89.0, pitch + dpitch))
        out_yaw = ((yaw + dyaw + 180.0) % 360.0) - 180.0
        out_roll = max(-180.0, min(180.0, (0.0 if lock_vertical_aim else ang[2]) + droll))
        keys.append(
            Keyframe(
                time=t,
                x=round(cx, 3),
                y=round(cy_pos, 3),
                z=round(cz, 3),
                pitch=round(out_pitch, 3),
                yaw=round(out_yaw, 3),
                roll=round(out_roll, 3),
                fov=clamped_fov,
                aspect_ratio=aspect,
                source="free",
            )
        )
    return keys


__all__ = [
    "AIM_MODES", "COORD_LIMIT", "DEFAULT_SAMPLES", "MAX_ANGLE_STEP_DEG",
    "MAX_BANK_GAIN", "MAX_BANK_LIMIT", "MAX_BOOM", "MAX_CAMERA_RIGS",
    "MAX_DAMPING", "MAX_DURATION", "MAX_RADIUS", "MAX_RAIL_POINTS",
    "MAX_SAMPLES", "MAX_SWEEP_DEGREES", "MAX_TIME", "MIN_DURATION",
    "MIN_SAMPLES", "RAIL_MODES", "RIG_EASES", "RIG_LABELS", "RIG_TYPES",
    "CameraRig", "add_rig", "aim_angles", "apply_rig_to_project",
    "build_quick_rig", "build_stage_bone_camera_keyframes",
    "compile_project_rig", "compile_rig_to_keys", "remove_rig",
    "rig_ease_progress", "rig_from_dict", "rig_gizmo_points",
    "rig_to_dict", "validate_rig",
]
