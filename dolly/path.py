"""Validated, deterministic camera paths for the Deadlock Dolly editor.

All timestamps are shot-relative seconds. This module has no game access and
never executes strings from a project. Position uses nonuniform cubic Hermite
interpolation; aspect-ratio zoom and smooth cvar tracks use shape-preserving
cubic Hermite interpolation so values cannot overshoot neighboring keys.
Legacy FOV values remain in saved shots solely for backwards compatibility.
"""

from __future__ import annotations

from bisect import bisect_right
from dataclasses import dataclass, field, replace
import json
import math
from pathlib import Path
import re
from typing import Any, Iterable

from .particles import (PARTICLE_DEFAULT, PARTICLE_IDS, PARTICLE_INTENSITY_DEFAULT,
                        PARTICLE_INTENSITY_MAX, PARTICLE_INTENSITY_MIN)
from .object_model import PlacedObject, assign_uids, validate_objects
from . import anim_audio, anim_timeline, camera_rigs
from .track_path import build_track
from .weather import WEATHER_OFF, WeatherSettings
from .cinema import CINEMA_DEFAULT, CinemaSettings
from .post_fx import POST_FX_DEFAULT, PostFx
from .fx_filter import FX_FILTER_DEFAULT, FxFilter
from .aov_profile import AOV_PROFILE_DEFAULT, AovProfile
from .hud_presets import HUD_PRESETS_DEFAULT, HudPresets
from .killfeed_wire import KillFeedConfig
from .optical_dof import OPTICAL_DOF_DEFAULT, OpticalDof
from .pov_smooth_wire import POV_SMOOTH_DEFAULT, PovSmoothConfig
from .phys_shake_wire import PHYSICAL_SHAKE_DEFAULT, PhysicalShakeConfig
from .proj_follow_wire import PROJ_FOLLOW_V2_DEFAULT, ProjFollowV2Settings
from .map_edits import MAP_EDITS_DEFAULT, MapEditsState
from .actor_look_wire import ActorLookConfig
from .dxr_sun_wire import DxrSunConfig

KILL_FEED_DEFAULT = KillFeedConfig()
from .file_ops import replace_retrying


FORMAT_NAME = "deadlock-dolly"
INTERPOLATIONS = ("linear", "smooth", "spline", "track")
NEW_SHOT_INTERPOLATION = "track"
FORMAT_VERSION = 2
VECTOR_FORMAT_VERSION = 3
CONFETTI_FORMAT_VERSION = 7
PARTICLE_FORMAT_VERSION = 8
LENS_FORMAT_VERSION = 9
SPLINE_FORMAT_VERSION = 10
OBJECTS_FORMAT_VERSION = 11
TANGENTS_FORMAT_VERSION = 12
RIGID_ATTACH_FORMAT_VERSION = 13
WEATHER_FORMAT_VERSION = 14
TRACK_FORMAT_VERSION = 15
SANDBOX_FORMAT_VERSION = 16
ANIM_FORMAT_VERSION = 17
CINEMA_FORMAT_VERSION = 18
STAGE_FX_FORMAT_VERSION = 19
MULTICAM_FORMAT_VERSION = 20
EASE_FORMAT_VERSION = 21
ANIM_AUDIO_FORMAT_VERSION = 22
WARMUP_FORMAT_VERSION = 23
POST_FX_FORMAT_VERSION = 24
FX_FILTER_FORMAT_VERSION = 25
SPEED_BLEND_FORMAT_VERSION = 26
CAMERA_RIG_FORMAT_VERSION = 27
REPLAY_MOMENT_FORMAT_VERSION = 28
AOV_PROFILE_FORMAT_VERSION = 29
CINEMA_CRAFT_FORMAT_VERSION = 30
TIER1_CRAFT_FORMAT_VERSION = 31
CUSTOM_MESH_FORMAT_VERSION = 32
ANIM_LAYERS_FORMAT_VERSION = 33
WAVE_D1_FORMAT_VERSION = 34
SCENE_CONTEXT_FORMAT_VERSION = 35
FRONTIER_D2_FORMAT_VERSION = 36
LATEST_FORMAT_VERSION = FRONTIER_D2_FORMAT_VERSION
WARMUP_SECONDS_DEFAULT = 2.0
WARMUP_SECONDS_MIN = 0.0
WARMUP_SECONDS_MAX = 600.0
MAX_OBJECTS = 64
CONFETTI_SPAWN_HEIGHT_DEFAULT = 250.0
CONFETTI_SPAWN_HEIGHT_MIN = 100.0
CONFETTI_SPAWN_HEIGHT_MAX = 1500.0
ATTACH_FORMAT_VERSION = 4
ROTATION_FORMAT_VERSION = 5
BLEND_FORMAT_VERSION = 6
MAX_PROJECT_BYTES = 8 * 1024 * 1024
PROJECT_NAME_LIMIT = 256
MAX_KEYS = 100_000
STANDARD_ASPECT = 16.0 / 9.0
ATTACH_POINTS = ("eyes", "weapon", "bone")
_BONE_NAME = re.compile(r"(?:[A-Za-z_][A-Za-z0-9_.]*|\$cloth_m[0-9]+p[0-9]+)")
ATTACH_BONE_LIMIT = 64
CURVE_CHANNELS = ("pitch", "yaw", "roll")
POSITION_CHANNELS = ("x", "y", "z")
TANGENT_MODES = ("auto", "flat", "linked", "broken")
# Camera key segment eases. An authored ease replaces the shot's
# interpolation on that key's outgoing segment for every channel (position,
# rotation and framing): value = left + (right - left) * e(u), e the 2D cubic
# Bezier of the key's handles on the anim_timeline wire grid. "linear" is the
# diagonal (1/3, 1/3, 2/3, 2/3), "smooth" Easy Ease (1/3, 0, 2/3, 1) and
# "step" holds the key's value until the next key.
CAMERA_EASES = ("linear", "smooth", "step")
CAMERA_EASE_PRESETS = {"linear": (1 / 3, 1 / 3, 2 / 3, 2 / 3), "smooth": (1 / 3, 0.0, 2 / 3, 1.0)}
# The u32 ease word of a key: 0 not authored, EASE_WORD_PRESET | preset index,
# or a DLYANM01 Bezier word (bit 31 set, bit 30 clear).
EASE_WORD_PRESET = 0x40000000
AUTHORED_POSITION_LIMIT = 1e8
ATTACH_OFFSET_LIMIT = 10000.0
ATTACH_SMOOTHING_MAX = 5.0
ATTACH_MODEL_LIMIT = 260
ASPECT_MIN = 0.5
ASPECT_MAX = 4.0

# These are names, never commands. Prefixes intentionally limit the generic
# numeric track editor to camera parameters. An allowed name is not a promise
# that the currently installed game exposes that cvar: the adapter checks it.
CAMERA_CVAR_PREFIXES = (
    "mat_dof_", "dof_", "citadel_camera_", "cam_",
    "r_camera_", "cl_camera_", "fov_", "r_citadel_depthoffield_",
)
CAMERA_CVAR_NAMES = frozenset({
    "r_dof", "r_depth_of_field", "mat_dof_enabled", "fov", "fov_cs_debug", "default_fov",
    "spec_fov", "r_aspectratio", "r_drawviewmodel", "cl_drawhud", "citadel_hud_visible",
    "mat_depth_blur_focal_distance", "mat_depth_blur_strength",
})
LEGACY_REMOVED_CVARS = frozenset({
    "r_dof_override",
    "r_dof_override_ranges",
    "r_dof_override_near_blurry",
    "r_dof_override_near_crisp",
    "r_dof_override_far_crisp",
    "r_dof_override_far_blurry",
    "r_dof_override_tilt_to_ground",
})
CVAR_COMPONENTS: dict[str, int] = {}
CvarValue = float | tuple[float, ...]
_CVAR_NUMBER = re.compile(r"[-+]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][-+]?\d+)?\Z", re.ASCII)
_CVAR_IDENTIFIER = re.compile(r"[a-z][a-z0-9_]{0,95}\Z", re.ASCII)


def validate_cvar_name(name: str) -> str:
    if not isinstance(name, str) or not _CVAR_IDENTIFIER.fullmatch(name):
        raise ValueError("Camera cvar names must be lowercase identifiers without spaces or punctuation")
    if name not in CAMERA_CVAR_NAMES and not name.startswith(CAMERA_CVAR_PREFIXES):
        raise ValueError(f"Not an allowed camera cvar: {name}")
    return name


def _finite(value: Any, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{label} must be a finite number")
    try:
        number = float(value)
    except (ValueError, TypeError, OverflowError) as exc:
        raise ValueError(f"{label} must be a finite number") from exc
    if not math.isfinite(number):
        raise ValueError(f"{label} must be a finite number")
    return number


def validate_cvar_value(name: str, value: Any, label: str = "Camera value") -> CvarValue:
    validate_cvar_name(name)
    count = CVAR_COMPONENTS.get(name, 1)
    if count == 1:
        return _finite(value, label)
    if not isinstance(value, (tuple, list)) or len(value) != count:
        raise ValueError(f"{name} needs {count} numbers separated by spaces")
    return tuple(_finite(component, f"{label} component {i + 1}")
                 for i, component in enumerate(value))


def parse_cvar_value(name: str, text: str, label: str = "Camera value") -> CvarValue:
    validate_cvar_name(name)
    if not isinstance(text, str):
        raise ValueError(f"{label} must be numeric text")
    parts = text.strip().split()
    count = CVAR_COMPONENTS.get(name, 1)
    if len(parts) != count or any(not _CVAR_NUMBER.fullmatch(part) for part in parts):
        if count > 1:
            raise ValueError(f"{name} needs {count} numbers separated by spaces")
        raise ValueError(f"{label} must be a finite number")
    numbers = tuple(float(part) for part in parts)
    return validate_cvar_value(name, numbers if count > 1 else numbers[0], label)


def format_cvar_value(value: CvarValue) -> str:
    values = value if isinstance(value, (tuple, list)) else (value,)
    return " ".join(format(_finite(component, "Camera value"), ".9g") for component in values)


def _json_cvar_value(value: CvarValue):
    return list(value) if isinstance(value, (tuple, list)) else value


def _choice(value: Any, options: tuple[str, ...], label: str) -> None:
    if not isinstance(value, str) or value not in options:
        raise ValueError(f"{label} must be one of: {', '.join(options)}")


def _object(value: Any, label: str) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise ValueError(f"{label} must be an object")
    return value


def _members(value: dict[str, Any], allowed: Iterable[str], label: str) -> None:
    unknown = set(value) - set(allowed)
    if unknown:
        raise ValueError(f"Unknown {label} field(s): {', '.join(map(str, sorted(unknown, key=str)))}")


def _array(value: Any, label: str) -> list[Any]:
    if not isinstance(value, list):
        raise ValueError(f"{label} must be an array")
    if len(value) > MAX_KEYS:
        raise ValueError(f"{label} exceeds the {MAX_KEYS:,} key limit")
    return value


@dataclass
class AttachKey:
    """Live attach target for one camera keyframe (project format version 4).

    ``offset`` is local XYZ plus pitch/yaw/roll applied after the target pose
    resolves, in the target's own frame. ``model`` is the model path captured
    at authoring time and is hashed into the native identity token.
    """

    handle: int = 0
    entity_id: int = 0
    model: str = ""
    point: str = "eyes"
    bone: str = ""
    offset: tuple[float, float, float, float, float, float] = (0.0, 0.0, 0.0, 0.0, 0.0, 0.0)
    smoothing: float = 0.0
    hide_body: bool = True
    clearance_mode: str = "exact"
    orientation_mode: str = "legacy"
    lock_vertical_aim: bool = False
    dead_eyes_mode: str = "off"
    dead_eyes_on_respawn: str = "hold"


def _validate_attach(attach: Any, label: str) -> None:
    for name in ("handle", "entity_id"):
        value = getattr(attach, name)
        if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF:
            raise ValueError(f"{label}.{name} must be an unsigned 32-bit integer")
    if not isinstance(attach.model, str) or len(attach.model) > ATTACH_MODEL_LIMIT \
            or any(ord(character) < 32 for character in attach.model):
        raise ValueError(f"{label}.model must be readable text no longer than {ATTACH_MODEL_LIMIT} characters")
    if not attach.handle and not attach.model.strip():
        raise ValueError(f"{label} needs a handle or a model identity")
    _choice(attach.point, ATTACH_POINTS, f"{label}.point")
    offset = attach.offset
    if not isinstance(offset, (tuple, list)) or len(offset) != 6:
        raise ValueError(f"{label}.offset needs six numbers (xyz and pitch/yaw/roll)")
    for index, value in enumerate(offset):
        number = _finite(value, f"{label}.offset[{index}]")
        if abs(number) > ATTACH_OFFSET_LIMIT:
            raise ValueError(f"{label}.offset[{index}] is outside the supported range")
    smoothing = _finite(attach.smoothing, f"{label}.smoothing")
    if not 0 <= smoothing <= ATTACH_SMOOTHING_MAX:
        raise ValueError(f"{label}.smoothing must be between 0 and {ATTACH_SMOOTHING_MAX:g} seconds")
    if type(attach.hide_body) is not bool:
        raise ValueError(f"{label}.hide_body must be true or false")
    _choice(attach.clearance_mode, ("exact", "auto"), f"{label}.clearance_mode")
    _choice(attach.orientation_mode, ("legacy", "rigid", "free"), f"{label}.orientation_mode")
    if type(attach.lock_vertical_aim) is not bool:
        raise ValueError(f"{label}.lock_vertical_aim must be true or false")
    _choice(attach.dead_eyes_mode, ("off", "hold", "ragdoll"), f"{label}.dead_eyes_mode")
    _choice(attach.dead_eyes_on_respawn, ("hold", "reacquire"), f"{label}.dead_eyes_on_respawn")
    if attach.point == "bone":
        name = attach.bone
        if not isinstance(name, str) or not 1 <= len(name) <= ATTACH_BONE_LIMIT \
                or not _BONE_NAME.fullmatch(name):
            raise ValueError(f"{label}.bone must be a bone name no longer than "
                             f"{ATTACH_BONE_LIMIT} characters")
    elif attach.bone:
        raise ValueError(f"{label}.bone is only valid for a bone attach point")


def _attach_dict(attach: AttachKey) -> dict[str, Any]:
    data = {"handle": attach.handle, "entity_id": attach.entity_id, "model": attach.model,
            "point": attach.point, "offset": list(attach.offset),
            "smoothing": attach.smoothing, "hide_body": attach.hide_body,
            "clearance_mode": attach.clearance_mode}
    if attach.bone:
        data["bone"] = attach.bone
    if attach.orientation_mode != "legacy":
        data["orientation_mode"] = attach.orientation_mode
    if attach.lock_vertical_aim:
        data["lock_vertical_aim"] = True
    if attach.dead_eyes_mode != "off":
        data["dead_eyes_mode"] = attach.dead_eyes_mode
    if attach.dead_eyes_on_respawn != "hold":
        data["dead_eyes_on_respawn"] = attach.dead_eyes_on_respawn
    return data


@dataclass(frozen=True)
class CameraTangent:

    mode: str = "auto"
    incoming: float | None = None
    outgoing: float | None = None


def _validate_camera_tangent(tangent: Any, label: str) -> None:
    if not isinstance(tangent, CameraTangent):
        raise ValueError(f"{label} must be a CameraTangent")
    _choice(tangent.mode, TANGENT_MODES, f"{label}.mode")
    if tangent.mode in ("auto", "flat"):
        if tangent.incoming is not None or tangent.outgoing is not None:
            raise ValueError(f"{label} {tangent.mode} mode cannot contain slopes")
        return
    incoming = _finite(tangent.incoming, f"{label}.incoming")
    outgoing = _finite(tangent.outgoing, f"{label}.outgoing")
    if tangent.mode == "linked" and incoming != outgoing:
        raise ValueError(f"{label} linked slopes must be equal")


def _authored_tangents(key: "Keyframe") -> dict[str, CameraTangent]:
    return {name: tangent for name, tangent in key.tangents.items() if tangent.mode != "auto"}


@dataclass
class Keyframe:
    time: float
    x: float
    y: float
    z: float
    pitch: float
    yaw: float
    roll: float
    fov: float = 90.0
    aspect_ratio: float = STANDARD_ASPECT
    source: str = "free"
    attach: AttachKey | None = None
    curve_pitch: float | None = None
    curve_yaw: float | None = None
    curve_roll: float | None = None
    source_blend: float = 0.0
    lens_scale: float | None = None
    tangents: dict[str, CameraTangent] = field(default_factory=dict)
    # Optional outgoing segment ease (None: the shot's interpolation and
    # tangents, exactly as older shots evaluate). ``ease_bezier`` holds custom
    # handles (x1, y1, x2, y2) on the anim_timeline wire grid and wins over
    # ``ease``.
    ease: str | None = None
    ease_bezier: tuple[float, float, float, float] | None = None


def _grid_bezier(handles: Any) -> tuple[float, float, float, float]:
    """Handles (x 0..1, y -0.5..1.5) quantized onto the DLYANM01 wire grid."""
    return tuple(anim_timeline.quantize_bezier(list(handles)))  # type: ignore[return-value]


def _validate_ease_bezier(value: Any, label: str) -> tuple[float, float, float, float]:
    if not isinstance(value, (list, tuple)) or len(value) != 4:
        raise ValueError(f"{label} must hold x1, y1, x2 and y2")
    for index, item in enumerate(value):
        number = _finite(item, label)
        low, high = anim_timeline.BEZIER_X_RANGE if index % 2 == 0 else anim_timeline.BEZIER_Y_RANGE
        if not low <= number <= high:
            raise ValueError(f"{label} handles must stay within x 0..1 and y -0.5..1.5")
    return _grid_bezier(value)


def camera_key_ease(key: "Keyframe"):
    if key.ease_bezier is not None:
        return _grid_bezier(key.ease_bezier)
    if key.ease is None:
        return None
    if key.ease == "smooth":
        return _grid_bezier(CAMERA_EASE_PRESETS["smooth"])
    return key.ease


def camera_ease_handles(key: "Keyframe", *, plays_linear: bool = False
                        ) -> tuple[float, float, float, float]:
    ease = camera_key_ease(key)
    if isinstance(ease, tuple):
        return ease
    linear = ease == "linear" or (ease is None and plays_linear)
    return _grid_bezier(CAMERA_EASE_PRESETS["linear" if linear else "smooth"])


def camera_plays_linear(project) -> bool:
    return len(project.keyframes) == 2 or project.interpolation == "linear"


def camera_ease_progress(ease, u: float) -> float:
    if not math.isfinite(u):
        return 0.0
    u = min(1.0, max(0.0, float(u)))
    if ease == "step":
        return 1.0 if u >= 1.0 else 0.0
    if ease == "linear":
        return u
    # The exact wire grid (k / 127), as anim_timeline.key_ease and the game evaluate it.
    x1, y1, x2, y2 = ease
    grid = (anim_timeline._from_grid_x(anim_timeline._grid_x(x1)),
            anim_timeline._from_grid_y(anim_timeline._grid_y(y1)),
            anim_timeline._from_grid_x(anim_timeline._grid_x(x2)),
            anim_timeline._from_grid_y(anim_timeline._grid_y(y2)))
    return anim_timeline.bezier_ease(grid, u)


def camera_ease_derivative(ease, u: float) -> float:
    if not math.isfinite(u):
        return 0.0
    u = min(1.0, max(0.0, float(u)))
    if ease == "step":
        return 0.0
    if ease == "linear":
        return 1.0
    x1, y1, x2, y2 = ease
    grid = (anim_timeline._from_grid_x(anim_timeline._grid_x(x1)),
            anim_timeline._from_grid_y(anim_timeline._grid_y(y1)),
            anim_timeline._from_grid_x(anim_timeline._grid_x(x2)),
            anim_timeline._from_grid_y(anim_timeline._grid_y(y2)))
    return anim_timeline.bezier_ease_derivative(grid, u)


def camera_ease_word(key: "Keyframe") -> int:
    """A key's u32 ease word (visualization key metadata): 0 when not authored,
    ``EASE_WORD_PRESET | preset`` (0 linear, 1 smooth, 2 step) or the DLYANM01
    Bezier word of its custom handles."""
    if key.ease_bezier is not None:
        return anim_timeline.pack_bezier(_grid_bezier(key.ease_bezier))
    if key.ease is None:
        return 0
    return EASE_WORD_PRESET | CAMERA_EASES.index(key.ease)


def camera_ease_from_word(word: int) -> tuple[str | None, tuple[float, float, float, float] | None]:
    if isinstance(word, bool) or not isinstance(word, int) or not 0 <= word <= 0xFFFFFFFF:
        raise ValueError("The camera ease is invalid")
    if word == 0:
        return None, None
    handles = anim_timeline.unpack_bezier(word)
    if handles is not None:
        return None, tuple(handles)
    if word & 0xC0000000 == EASE_WORD_PRESET and word & 0x3FFFFFFF < len(CAMERA_EASES):
        return CAMERA_EASES[word & 0x3FFFFFFF], None
    raise ValueError("The camera ease is invalid")


def _ease_authored(key: "Keyframe") -> bool:
    return key.ease is not None or key.ease_bezier is not None


@dataclass
class TrackKey:
    time: float
    value: CvarValue


@dataclass
class CvarTrack:
    name: str
    keys: list[TrackKey] = field(default_factory=list)
    interpolation: str = "linear"
    restore_value: CvarValue | None = None


CAMERA_FIELDS = ("x", "y", "z", "pitch", "yaw", "roll", "fov", "aspect_ratio")
_LEGACY_CAMERA_FIELDS = CAMERA_FIELDS[:-1]


def _keyframe_dict(key: Keyframe) -> dict[str, Any]:
    data: dict[str, Any] = {"time": key.time, **{name: getattr(key, name) for name in CAMERA_FIELDS}}
    if key.lens_scale is not None:
        data["lens_scale"] = key.lens_scale
    if key.source != "free":
        data["source"] = key.source
        data["attach"] = _attach_dict(key.attach)
    if key.source_blend:
        data["source_blend"] = key.source_blend
    for channel in CURVE_CHANNELS:
        override = getattr(key, "curve_" + channel)
        if override is not None:
            data["curve_" + channel] = override
    if key.ease is not None:
        data["ease"] = key.ease
    if key.ease_bezier is not None:
        data["ease_bezier"] = list(_grid_bezier(key.ease_bezier))
    authored = _authored_tangents(key)
    if authored:
        data["tangents"] = {
            channel: {"mode": tangent.mode, **(
                {"incoming": tangent.incoming, "outgoing": tangent.outgoing}
                if tangent.mode in ("linked", "broken") else {})}
            for channel, tangent in authored.items()
        }
    return data


def channel_value(key: Keyframe, name: str) -> float:
    if name == "lens_scale":
        return key.lens_scale if key.lens_scale is not None else .75
    if name in CURVE_CHANNELS:
        override = getattr(key, "curve_" + name)
        if override is not None:
            return override
    return getattr(key, name)


def _validate_times(keys: list[Any], label: str) -> None:
    previous = -math.inf
    for index, key in enumerate(keys):
        timestamp = _finite(key.time, f"{label}[{index}].time")
        if timestamp < 0:
            raise ValueError(f"{label} timestamps must be nonnegative")
        if timestamp <= previous:
            raise ValueError(f"{label} timestamps must be strictly increasing; duplicates are not allowed")
        previous = timestamp


def _unwrap(values: list[float]) -> list[float]:
    if not values:
        return []
    # Reducing first also avoids overflow when a user enters very large but
    # finite angles. Unwrapped mode deliberately skips this operation.
    authored = values
    values = [_wrap(value) for value in authored]
    result = [values[0]]
    for index, value in enumerate(values[1:], start=1):
        delta = (value - result[-1] + 180.0) % 360.0 - 180.0
        if delta == -180.0 and authored[index] > authored[index - 1]:
            delta = 180.0
        result.append(result[-1] + delta)
    return result


def branch_values(project: Project, name: str) -> list[float]:
    values = [float(channel_value(key, name)) for key in project.keyframes]
    return _unwrap(values) if project.rotation_mode == "shortest" and name in ("yaw", "roll") else values


def _wrap(value: float) -> float:
    return (value + 180.0) % 360.0 - 180.0


def _position_tangents(times: list[float], values: list[float]) -> list[float]:
    slopes = [(values[i + 1] - values[i]) / (times[i + 1] - times[i])
              for i in range(len(times) - 1)]
    if len(times) == 2:
        return [slopes[0], slopes[0]]
    return [slopes[0]] + [
        (values[i + 1] - values[i - 1]) / (times[i + 1] - times[i - 1])
        for i in range(1, len(times) - 1)
    ] + [slopes[-1]]


def _monotone_tangents(times: list[float], values: list[float]) -> list[float]:
    spacing = [times[i + 1] - times[i] for i in range(len(times) - 1)]
    slopes = [(values[i + 1] - values[i]) / spacing[i] for i in range(len(spacing))]
    if len(times) == 2:
        return [slopes[0], slopes[0]]
    derivatives = [0.0] * len(times)
    for i in range(1, len(times) - 1):
        left, right = slopes[i - 1], slopes[i]
        if left == 0 or right == 0 or (left > 0) != (right > 0):
            continue
        w1 = 2 * spacing[i] + spacing[i - 1]
        w2 = spacing[i] + 2 * spacing[i - 1]
        derivatives[i] = (w1 + w2) / (w1 / left + w2 / right)

    def endpoint(here_h: float, next_h: float, here_s: float, next_s: float) -> float:
        derivative = ((2 * here_h + next_h) * here_s - here_h * next_s) / (here_h + next_h)
        if here_s == 0 or (derivative > 0) != (here_s > 0):
            return 0.0
        if (here_s > 0) != (next_s > 0) and abs(derivative) > abs(3 * here_s):
            return 3 * here_s
        return derivative

    derivatives[0] = endpoint(spacing[0], spacing[1], slopes[0], slopes[1])
    derivatives[-1] = endpoint(spacing[-1], spacing[-2], slopes[-1], slopes[-2])
    return derivatives


def _spline_tangents(times: list[float], values: list[float]) -> list[float]:
    count = len(times)
    if count == 2:
        slope = (values[1] - values[0]) / (times[1] - times[0])
        return [slope, slope]
    spacing = [times[i + 1] - times[i] for i in range(count - 1)]
    slopes = [(values[i + 1] - values[i]) / spacing[i] for i in range(count - 1)]
    lower = [0.0] * count
    diagonal = [1.0] * count
    upper = [0.0] * count
    rhs = [0.0] * count
    for i in range(1, count - 1):
        lower[i] = spacing[i - 1]
        diagonal[i] = 2 * (spacing[i - 1] + spacing[i])
        upper[i] = spacing[i]
        rhs[i] = 6 * (slopes[i] - slopes[i - 1])
    for i in range(1, count - 1):
        factor = lower[i] / diagonal[i - 1]
        diagonal[i] -= factor * upper[i - 1]
        rhs[i] -= factor * rhs[i - 1]
    second = [0.0] * count
    for i in range(count - 2, 0, -1):
        second[i] = (rhs[i] - upper[i] * second[i + 1]) / diagonal[i]
    derivatives = [0.0] * count
    derivatives[0] = slopes[0] - spacing[0] * (2 * second[0] + second[1]) / 6
    for i in range(1, count - 1):
        derivatives[i] = slopes[i] - spacing[i] * (2 * second[i] + second[i + 1]) / 6
    derivatives[-1] = slopes[-1] + spacing[-1] * (second[-2] + 2 * second[-1]) / 6
    return derivatives


def _validate_authored_segment(left: float, right: float, span: float,
                               outgoing: float, incoming: float, label: str) -> None:
    depart, arrive = span * outgoing, span * incoming
    if not math.isfinite(depart) or not math.isfinite(arrive):
        raise ValueError(f"{label} slopes are too large for this camera interval")
    # Scale before forming polynomial coefficients: even finite derivatives
    # can otherwise overflow the derivative quadratic used to locate extrema.
    scale = max(abs(left), abs(right), abs(depart), abs(arrive), 1.0)
    p0, p1, m0, m1 = left / scale, right / scale, depart / scale, arrive / scale
    a, b, c = 2 * p0 - 2 * p1 + m0 + m1, -3 * p0 + 3 * p1 - 2 * m0 - m1, m0
    quadratic, linear = 3 * a, 2 * b
    candidates = [0.0, 1.0]
    if quadratic == 0:
        if linear != 0:
            candidates.append(-c / linear)
    else:
        discriminant = linear * linear - 4 * quadratic * c
        if discriminant >= 0:
            root = math.sqrt(discriminant)
            q = -.5 * (linear + math.copysign(root, linear))
            if q == 0:
                candidates.append(-linear / (2 * quadratic))
            else:
                candidates.extend((q / quadratic, c / q))
    for u in candidates:
        if not 0 <= u <= 1:
            continue
        u2, u3 = u * u, u * u * u
        value = ((2 * u3 - 3 * u2 + 1) * left
                 + (u3 - 2 * u2 + u) * depart
                 + (-2 * u3 + 3 * u2) * right + (u3 - u2) * arrive)
        if not math.isfinite(value) or abs(value) > AUTHORED_POSITION_LIMIT:
            raise ValueError(f"{label} leaves the supported camera position range "
                             f"(±{AUTHORED_POSITION_LIMIT:g} units); reduce the slopes")


def _auto_tangents(times, values, interpolation: str, monotone: bool) -> list[float] | None:
    try:
        if interpolation == "spline":
            tangents = _spline_tangents(times, values)
        else:
            tangents = (_monotone_tangents if monotone else _position_tangents)(times, values)
    except ArithmeticError:
        return None
    return tangents if all(math.isfinite(value) for value in tangents) else None


def _sample(times: list[float], values: list[float], time: float,
            interpolation: str, monotone: bool = True,
            tangents: tuple[float, ...] | None = None,
            incoming_tangents: tuple[float, ...] | None = None,
            outgoing_tangents: tuple[float, ...] | None = None) -> float:
    if time <= times[0] or len(times) == 1:
        return values[0]
    if time >= times[-1]:
        return values[-1]
    left = bisect_right(times, time) - 1
    if interpolation == "step":
        return values[left]
    span = times[left + 1] - times[left]
    fraction = (time - times[left]) / span
    if interpolation == "linear" or (len(times) == 2 and incoming_tangents is None):
        return (1 - fraction) * values[left] + fraction * values[left + 1]
    if tangents is None:
        tangents = _auto_tangents(times, values, interpolation, monotone)
        if tangents is None:
            return (1 - fraction) * values[left] + fraction * values[left + 1]
    u2, u3 = fraction * fraction, fraction * fraction * fraction
    incoming = tangents if incoming_tangents is None else incoming_tangents
    outgoing = tangents if outgoing_tangents is None else outgoing_tangents
    value = ((2 * u3 - 3 * u2 + 1) * values[left]
             + (u3 - 2 * u2 + fraction) * span * outgoing[left]
             + (-2 * u3 + 3 * u2) * values[left + 1]
             + (u3 - u2) * span * incoming[left + 1])
    if not math.isfinite(value):
        return (1 - fraction) * values[left] + fraction * values[left + 1]
    if monotone and interpolation != "spline":
        # Contain PCHIP overshoot at segment boundaries. The C2 spline is
        # intentionally unclamped: clamping it would flatten the curve into a
        # wall wherever it passes a key's value.
        low, high = sorted((values[left], values[left + 1]))
        value = max(low, min(high, value))
    return value


def _parse_keyframes(raw_keys: Any, version: int) -> list[Keyframe]:
    keyframes: list[Keyframe] = []
    for i, raw in enumerate(_array(raw_keys, "Camera keyframes")):
        key = _object(raw, f"Camera keyframe {i}")
        fields = CAMERA_FIELDS if version >= FORMAT_VERSION else _LEGACY_CAMERA_FIELDS
        allowed = ("time", *fields)
        if version >= ATTACH_FORMAT_VERSION:
            allowed += ("source", "attach")
        if version >= ROTATION_FORMAT_VERSION:
            allowed += tuple("curve_" + channel for channel in CURVE_CHANNELS)
        if version >= BLEND_FORMAT_VERSION:
            allowed += ("source_blend",)
        if version >= LENS_FORMAT_VERSION:
            allowed += ("lens_scale",)
        if version >= TANGENTS_FORMAT_VERSION:
            allowed += ("tangents",)
        if version >= EASE_FORMAT_VERSION:
            allowed += ("ease", "ease_bezier")
        _members(key, allowed, "camera keyframe")
        # A corrupt v2 shot must never silently lose its authored zoom.
        if version >= FORMAT_VERSION and "aspect_ratio" not in key:
            raise ValueError(f"Camera keyframe {i} is missing required field: aspect_ratio")
        if version == 1 and "fov" not in key:
            raise ValueError(f"Camera keyframe {i} is missing required field: fov")
        source = key.get("source", "free")
        attach = None
        raw_attach = key.get("attach")
        if raw_attach is not None:
            target = _object(raw_attach, f"Camera keyframe {i} attach")
            attach_members = ("handle", "entity_id", "model", "point", "bone", "offset",
                              "smoothing", "hide_body", "clearance_mode")
            if version >= RIGID_ATTACH_FORMAT_VERSION:
                attach_members += ("orientation_mode", "lock_vertical_aim")
            if version >= CINEMA_CRAFT_FORMAT_VERSION:
                attach_members += ("dead_eyes_mode", "dead_eyes_on_respawn")
            _members(target, attach_members, "attach key")
            offset = target.get("offset")
            if isinstance(offset, list):
                offset = tuple(offset)
            try:
                attach = AttachKey(**{**target, "offset": offset})
            except TypeError as exc:
                raise ValueError(f"Camera keyframe {i} attach has invalid fields") from exc
        try:
            pose = {name: key[name] for name in fields if name in key}
            if "source_blend" in key:
                pose["source_blend"] = key["source_blend"]
            if "lens_scale" in key:
                pose["lens_scale"] = key["lens_scale"]
            if "ease" in key:
                pose["ease"] = key["ease"]
            if "ease_bezier" in key:
                pose["ease_bezier"] = _validate_ease_bezier(
                    key["ease_bezier"], f"Camera keyframe {i} ease_bezier")
            if "tangents" in key:
                raw_tangents = _object(key["tangents"], f"Camera keyframe {i} tangents")
                _members(raw_tangents, POSITION_CHANNELS, "camera tangent channel")
                tangents = {}
                for channel, raw_tangent in raw_tangents.items():
                    tangent_data = _object(raw_tangent, f"Camera keyframe {i}.{channel} tangent")
                    _members(tangent_data, ("mode", "incoming", "outgoing"), "camera tangent")
                    if "mode" not in tangent_data:
                        raise ValueError("Camera tangent is missing required field: mode")
                    tangent = CameraTangent(**tangent_data)
                    _validate_camera_tangent(tangent, f"Camera keyframe {i}.{channel} tangent")
                    if tangent.mode != "auto":
                        tangents[channel] = tangent
                pose["tangents"] = tangents
            for channel in CURVE_CHANNELS:
                field_name = "curve_" + channel
                if field_name in key:
                    pose[field_name] = key[field_name]
            keyframes.append(Keyframe(time=key["time"], source=source, attach=attach, **pose))
        except TypeError as exc:
            raise ValueError(f"Camera keyframe {i} is missing required fields") from exc
    return keyframes


MAX_CAMERAS = 8
CAMERA_LETTERS = "ABCDEFGH"
CAMERA_NAME_BYTES = 24   # the DLYCUT01 name field, UTF-8 with a NUL
MAX_CAMERA_CUTS = 32
CUT_MIN = 0.05
CUT_TIME_LIMIT = 86400.0
CUT_HOLD = 1e-6
BLEND_MAX = 5.0
BLEND_EASES = ("linear", "smooth", "ease_in", "ease_out")   # wire ids 0..3
SPEED_MIN, SPEED_MAX = 0.05, 4.0
SPEED_EASES = ("linear", "smooth", "step")                  # wire ids 0..2
MAX_SPEED_KEYS = 64
SPEED_KEY_GAP = 0.01


def blend_weight(ease: str, u: float) -> float:
    u = min(1.0, max(0.0, u))
    if ease == "linear":
        return u
    if ease == "ease_in":
        return u * u
    if ease == "ease_out":
        return 1.0 - (1.0 - u) * (1.0 - u)
    return u * u * (3.0 - 2.0 * u)


def default_camera_name(cam_id: int) -> str:
    return f"Cam {CAMERA_LETTERS[cam_id]}"


@dataclass
class ShotCamera:
    id: int
    name: str
    keyframes: list[Keyframe] = field(default_factory=list)


@dataclass(frozen=True)
class CameraCut:
    cam_id: int
    start_s: float
    duration_s: float
    blend_s: float = 0.0
    blend_ease: str = "smooth"

    @property
    def end_s(self) -> float:
        return self.start_s + self.duration_s


def _camera_id(value: Any, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value < MAX_CAMERAS:
        raise ValueError(f"{label} must be a camera id from 0 to {MAX_CAMERAS - 1}")
    return value


def validate_camera_name(name: Any) -> str:
    if not isinstance(name, str) or not name.strip():
        raise ValueError("Camera names must be nonempty text")
    if any(ord(c) < 32 or ord(c) == 127 or 0xD800 <= ord(c) <= 0xDFFF for c in name):
        raise ValueError("Camera names cannot contain control characters")
    if len(name.encode("utf-8")) >= CAMERA_NAME_BYTES:
        raise ValueError(f"Camera names must be shorter than {CAMERA_NAME_BYTES} UTF-8 bytes")
    return name


def _cut_dict(cut: CameraCut) -> dict[str, Any]:
    return {"cam_id": cut.cam_id, "start_s": cut.start_s, "duration_s": cut.duration_s,
            **({"blend_s": cut.blend_s, "blend_ease": cut.blend_ease} if cut.blend_s > 0 else {})}


def _validate_cuts(cuts: Any, ids: Iterable[int]) -> None:
    if not isinstance(cuts, list) or len(cuts) > MAX_CAMERA_CUTS:
        raise ValueError(f"A shot holds at most {MAX_CAMERA_CUTS} camera cuts")
    known = set(ids)
    previous_end = -math.inf
    for index, cut in enumerate(cuts):
        if not isinstance(cut, CameraCut):
            raise ValueError(f"Camera cut {index} must be a CameraCut")
        if _camera_id(cut.cam_id, f"Camera cut {index} camera") not in known:
            raise ValueError(f"Camera cut {index} names a camera that is not in the shot")
        start = _finite(cut.start_s, f"Camera cut {index} start")
        length = _finite(cut.duration_s, f"Camera cut {index} length")
        if start < 0 or length < CUT_MIN - 1e-9 or start + length > CUT_TIME_LIMIT:
            raise ValueError(f"Camera cut {index} must start at 0 s or later and last at least "
                             f"{CUT_MIN:g} s")
        if start < previous_end - 1e-9:
            raise ValueError("Camera cuts must be sorted and must not overlap")
        previous_end = start + length
        blend = _finite(cut.blend_s, f"Camera cut {index} blend")
        if not 0 <= blend <= min(BLEND_MAX, length) + 1e-9:
            raise ValueError(f"Camera cut {index} blend must be 0 to {BLEND_MAX:g} s and fit "
                             "inside its strip")
        _choice(cut.blend_ease, BLEND_EASES, f"Camera cut {index} blend ease")


def _parse_cameras(raw: Any, version: int) -> list[ShotCamera]:
    cameras = []
    for index, item in enumerate(_array(raw, "Cameras")):
        entry = _object(item, f"Camera {index}")
        _members(entry, ("id", "name", "keyframes"), "camera")
        if "id" not in entry or "name" not in entry:
            raise ValueError(f"Camera {index} is missing its id or name")
        cam_id = _camera_id(entry["id"], f"Camera {index} id")
        if cam_id == 0 and "keyframes" in entry:
            raise ValueError("Cam A keeps its keys in the shot's keyframes")
        cameras.append(ShotCamera(cam_id, entry["name"],
                                  _parse_keyframes(entry.get("keyframes", []), version)))
    return cameras


def _parse_cuts(raw: Any, version: int = 0) -> list[CameraCut]:
    cuts = []
    members = ("cam_id", "start_s", "duration_s")
    if version >= SPEED_BLEND_FORMAT_VERSION:
        members += ("blend_s", "blend_ease")
    for index, item in enumerate(_array(raw, "Camera cuts")):
        entry = _object(item, f"Camera cut {index}")
        _members(entry, members, "camera cut")
        try:
            cuts.append(CameraCut(entry["cam_id"], entry["start_s"], entry["duration_s"],
                                  entry.get("blend_s", 0.0), entry.get("blend_ease", "smooth")))
        except KeyError as exc:
            raise ValueError(f"Camera cut {index} is missing required fields") from exc
    return cuts


@dataclass(frozen=True)
class SpeedKey:
    time_s: float
    speed: float
    ease: str = "smooth"


def _speed_key_dict(key: SpeedKey) -> dict[str, Any]:
    return {"time_s": key.time_s, "speed": key.speed, "ease": key.ease}


def _validate_speed_keys(keys: Any) -> None:
    if not isinstance(keys, list) or len(keys) > MAX_SPEED_KEYS:
        raise ValueError(f"A shot holds at most {MAX_SPEED_KEYS} speed keys")
    previous = -math.inf
    for index, key in enumerate(keys):
        if not isinstance(key, SpeedKey):
            raise ValueError(f"Speed key {index} must be a SpeedKey")
        time = _finite(key.time_s, f"Speed key {index} time")
        if not 0 <= time <= CUT_TIME_LIMIT:
            raise ValueError(f"Speed key {index} must be at 0 s or later")
        if time < previous + SPEED_KEY_GAP - 1e-9:
            raise ValueError(f"Speed keys must be sorted and at least {SPEED_KEY_GAP:g} s apart")
        previous = time
        speed = _finite(key.speed, f"Speed key {index} speed")
        if not SPEED_MIN - 1e-9 <= speed <= SPEED_MAX + 1e-9:
            raise ValueError(f"Speed key {index} must be {SPEED_MIN:g}x to {SPEED_MAX:g}x")
        _choice(key.ease, SPEED_EASES, f"Speed key {index} ease")


def _parse_speed_keys(raw: Any) -> list[SpeedKey]:
    keys = []
    for index, item in enumerate(_array(raw, "Speed keys")):
        entry = _object(item, f"Speed key {index}")
        _members(entry, ("time_s", "speed", "ease"), "speed key")
        try:
            keys.append(SpeedKey(entry["time_s"], entry["speed"], entry["ease"]))
        except KeyError as exc:
            raise ValueError(f"Speed key {index} is missing required fields") from exc
    return keys


_UNSET_TRACK = object()


@dataclass(frozen=True)
class CameraChannelSamples:
    times: tuple[float, ...]
    values: tuple[float, ...]
    interpolation: str
    monotone: bool
    tangents: tuple[float, ...] | None = None
    incoming_tangents: tuple[float, ...] | None = None
    outgoing_tangents: tuple[float, ...] | None = None
    key_times: tuple[float, ...] | None = None
    key_values: tuple[float, ...] | None = None
    eases: tuple | None = None
    clamp_ease: bool = False

    def eased_segment(self, time: float) -> int | None:
        if self.eases is None:
            return None
        times = self.key_times
        if len(times) < 2 or time <= times[0] or time >= times[-1]:
            return None
        left = bisect_right(times, time) - 1
        return left if self.eases[left] is not None else None

    def evaluate(self, time: float) -> float:
        time = _finite(time, "Evaluation time")
        left = self.eased_segment(time)
        if left is not None:
            times, values = self.key_times, self.key_values
            u = (time - times[left]) / (times[left + 1] - times[left])
            progress = camera_ease_progress(self.eases[left], u)
            if self.clamp_ease:
                progress = min(1.0, max(0.0, progress))
            return values[left] + (values[left + 1] - values[left]) * progress
        return _sample(self.times, self.values, time,
                       self.interpolation, self.monotone, self.tangents,
                       self.incoming_tangents, self.outgoing_tangents)


@dataclass
class Project:
    name: str = "Untitled"
    keyframes: list[Keyframe] = field(default_factory=list)
    tracks: list[CvarTrack] = field(default_factory=list)
    interpolation: str = "smooth"
    rotation_mode: str = "shortest"
    start_tick: int = 0
    tick_rate: float = 64.0
    warmup_seconds: float = WARMUP_SECONDS_DEFAULT
    setup_values: dict[str, CvarValue] = field(default_factory=dict)
    standard_aspect: float = STANDARD_ASPECT
    lens_interpolation: str = "smooth"
    confetti_enabled: bool = False
    confetti_spawn_height: float = CONFETTI_SPAWN_HEIGHT_DEFAULT
    confetti_despawn_on_ground: bool = False
    particles_preset: str = PARTICLE_DEFAULT
    particles_intensity: float = PARTICLE_INTENSITY_DEFAULT
    objects: list[PlacedObject] = field(default_factory=list)
    weather: WeatherSettings = WEATHER_OFF
    anim_timeline: dict = field(default_factory=dict)
    anim_audio: dict | None = None
    cinema: CinemaSettings = CINEMA_DEFAULT
    post_fx: PostFx = POST_FX_DEFAULT
    fx_filter: FxFilter = FX_FILTER_DEFAULT
    cameras: list[ShotCamera] = field(default_factory=list)
    camera_cuts: list[CameraCut] = field(default_factory=list)
    active_camera_id: int = 0
    speed_keys: list[SpeedKey] = field(default_factory=list)
    camera_rigs: list[camera_rigs.CameraRig] = field(default_factory=list)
    replay_moment: dict[str, Any] | None = None
    aov_profile: AovProfile = AOV_PROFILE_DEFAULT
    hud_presets: HudPresets = HUD_PRESETS_DEFAULT
    optical_dof: OpticalDof = OPTICAL_DOF_DEFAULT
    kill_feed: KillFeedConfig = KILL_FEED_DEFAULT
    pov_smoothing: PovSmoothConfig = POV_SMOOTH_DEFAULT
    physical_shake: PhysicalShakeConfig = PHYSICAL_SHAKE_DEFAULT
    proj_follow_v2: ProjFollowV2Settings = PROJ_FOLLOW_V2_DEFAULT
    map_edits: MapEditsState = MAP_EDITS_DEFAULT
    stage_map: str = ""
    session_mode: str = ""
    exposure_pin: float = 0.0
    stage_map_events_paused: bool = False
    replay_hud_visible: bool = False
    actor_look: ActorLookConfig = field(default_factory=ActorLookConfig)
    dxr_sun: DxrSunConfig = field(default_factory=DxrSunConfig)

    def validate(self) -> None:
        if not isinstance(self.name, str) or len(self.name) > PROJECT_NAME_LIMIT:
            raise ValueError(f"Project name must be text no longer than {PROJECT_NAME_LIMIT} characters")
        if any("\ud800" <= character <= "\udfff" for character in self.name):
            # Unpaired surrogates cannot be written as UTF-8, so the shot could
            # be opened but never saved again.
            raise ValueError("Project name contains an unpaired surrogate character; "
                             "retype the name without it")
        _choice(self.interpolation, INTERPOLATIONS, "Camera interpolation")
        _choice(self.rotation_mode, ("shortest", "unwrapped"), "Rotation mode")
        _choice(self.lens_interpolation, ("linear", "smooth", "step"), "Zoom interpolation")
        if not isinstance(self.confetti_enabled, bool):
            raise ValueError("Confetti enabled must be true or false")
        spawn_height = _finite(self.confetti_spawn_height, "Confetti spawn height")
        if not CONFETTI_SPAWN_HEIGHT_MIN <= spawn_height <= CONFETTI_SPAWN_HEIGHT_MAX:
            raise ValueError(
                f"Confetti spawn height must be between {CONFETTI_SPAWN_HEIGHT_MIN:g} "
                f"and {CONFETTI_SPAWN_HEIGHT_MAX:g} units")
        if not isinstance(self.confetti_despawn_on_ground, bool):
            raise ValueError("Confetti despawn on ground must be true or false")
        if self.particles_preset not in PARTICLE_IDS:
            raise ValueError("Choose a particle preset from the library")
        intensity = _finite(self.particles_intensity, "Particle intensity")
        if not PARTICLE_INTENSITY_MIN <= intensity <= PARTICLE_INTENSITY_MAX:
            raise ValueError(
                f"Particle intensity must be between {PARTICLE_INTENSITY_MIN:g} "
                f"and {PARTICLE_INTENSITY_MAX:g}")
        warmup = _finite(self.warmup_seconds, "Replay pre-roll")
        if not WARMUP_SECONDS_MIN <= warmup <= WARMUP_SECONDS_MAX:
            raise ValueError(
                f"Replay pre-roll must be between {WARMUP_SECONDS_MIN:g} "
                f"and {WARMUP_SECONDS_MAX:g} seconds")
        if not isinstance(self.weather, WeatherSettings):
            raise ValueError("Weather settings are invalid")
        self.weather.validate()
        standard_aspect = _finite(self.standard_aspect, "Standard aspect ratio")
        if not ASPECT_MIN <= standard_aspect <= ASPECT_MAX:
            raise ValueError(f"Standard aspect ratio must be between {ASPECT_MIN:g} and {ASPECT_MAX:g}")
        if isinstance(self.start_tick, bool) or not isinstance(self.start_tick, int) or self.start_tick < 0:
            raise ValueError("Start tick must be a nonnegative integer")
        if _finite(self.tick_rate, "Tick rate") <= 0:
            raise ValueError("Tick rate must be positive")
        self._validate_keyframes()

        _array(self.tracks, "Cvar tracks")
        seen: set[str] = set()
        for i, track in enumerate(self.tracks):
            if not isinstance(track, CvarTrack):
                raise ValueError(f"Cvar track {i} must be a CvarTrack")
            validate_cvar_name(track.name)
            if track.name in seen:
                raise ValueError(f"Duplicate cvar track: {track.name}")
            seen.add(track.name)
            _choice(track.interpolation, ("linear", "smooth", "step"), f"{track.name} interpolation")
            _array(track.keys, f"{track.name} keys")
            for index, key in enumerate(track.keys):
                if not isinstance(key, TrackKey):
                    raise ValueError(f"{track.name} key {index} must be a TrackKey")
                validate_cvar_value(track.name, key.value, f"{track.name} key {index}.value")
            _validate_times(track.keys, track.name)
            if track.restore_value is not None:
                validate_cvar_value(track.name, track.restore_value, f"{track.name} restore value")

        _object(self.setup_values, "Setup values")
        for name, value in self.setup_values.items():
            validate_cvar_name(name)
            validate_cvar_value(name, value, f"{name} setup value")

        if not isinstance(self.objects, list) or len(self.objects) > MAX_OBJECTS:
            raise ValueError(f"A shot can hold at most {MAX_OBJECTS} placed objects")
        validate_objects(self.objects, "Placed objects")
        anim_timeline.validate(self.anim_timeline)
        anim_audio.validate(self.anim_audio)
        if not isinstance(self.cinema, CinemaSettings):
            raise ValueError("Cinematography settings are invalid")
        self.cinema.validate()
        if not isinstance(self.post_fx, PostFx):
            raise ValueError("Post-FX settings are invalid")
        self.post_fx.validate()
        if not isinstance(self.fx_filter, FxFilter) or self.fx_filter.solo:
            raise ValueError("The shot's FX filter is invalid")
        self.fx_filter.validate()
        self._validate_cameras()
        _validate_speed_keys(self.speed_keys)
        self._validate_camera_rigs()
        if self.replay_moment is not None:
            from .replay_to_stage import validate_replay_moment_metadata
            validate_replay_moment_metadata(self.replay_moment)
        if not isinstance(self.aov_profile, AovProfile):
            raise ValueError("AOV export profile is invalid")
        self.aov_profile.validate()
        if not isinstance(self.hud_presets, HudPresets):
            raise ValueError("HUD presets are invalid")
        self.hud_presets.validate()
        if not isinstance(self.optical_dof, OpticalDof):
            raise ValueError("Optical DOF settings are invalid")
        self.optical_dof.normalized()
        if not isinstance(self.kill_feed, KillFeedConfig):
            raise ValueError("Kill-Feed settings are invalid")
        self.kill_feed.normalized()
        if not isinstance(self.pov_smoothing, PovSmoothConfig):
            raise ValueError("POV smoothing settings are invalid")
        self.pov_smoothing.validate()
        if not isinstance(self.physical_shake, PhysicalShakeConfig):
            raise ValueError("Physical shake settings are invalid")
        self.physical_shake.validate()
        if not isinstance(self.proj_follow_v2, ProjFollowV2Settings):
            raise ValueError("Projectile follow v2 settings are invalid")
        self.proj_follow_v2.normalized()
        if not isinstance(self.map_edits, MapEditsState):
            raise ValueError("Map edit settings are invalid")
        self.map_edits.normalized()
        if not isinstance(self.stage_map, str) or len(self.stage_map) > 128 or any(
                ord(ch) < 32 or ord(ch) == 127 or "\ud800" <= ch <= "\udfff" for ch in self.stage_map):
            raise ValueError("Stage map name is invalid")
        if self.session_mode not in ("", "replay", "stage"):
            raise ValueError("Session mode must be empty, replay, or stage")
        pin = _finite(self.exposure_pin, "Exposure pin")
        if pin != 0.0 and not 0.1 <= pin <= 4.0:
            raise ValueError("Exposure pin must be 0 (auto) or between 0.1 and 4")
        if type(self.stage_map_events_paused) is not bool:
            raise ValueError("Stage map events pause must be true or false")
        if type(self.replay_hud_visible) is not bool:
            raise ValueError("Replay HUD visibility must be true or false")
        if not isinstance(self.actor_look, ActorLookConfig):
            raise ValueError("Actor look settings are invalid")
        self.actor_look.validate()
        if not isinstance(self.dxr_sun, DxrSunConfig):
            raise ValueError("DXR sun settings are invalid")
        self.dxr_sun.validate()

    def _validate_camera_rigs(self) -> None:
        if not isinstance(self.camera_rigs, list) or len(self.camera_rigs) > camera_rigs.MAX_CAMERA_RIGS:
            raise ValueError(f"A shot holds at most {camera_rigs.MAX_CAMERA_RIGS} camera rigs")
        seen_ids: set[str] = set()
        for index, rig in enumerate(self.camera_rigs):
            try:
                camera_rigs.validate_rig(rig)
            except ValueError as exc:
                raise ValueError(f"Camera rig {index}: {exc}") from exc
            if rig.rig_id in seen_ids:
                raise ValueError(f"Duplicate camera rig id: {rig.rig_id}")
            seen_ids.add(rig.rig_id)

    def _validate_keyframes(self) -> None:
        _array(self.keyframes, "Camera keyframes")
        for i, key in enumerate(self.keyframes):
            if not isinstance(key, Keyframe):
                raise ValueError(f"Camera keyframe {i} must be a Keyframe")
            for name in CAMERA_FIELDS:
                _finite(getattr(key, name), f"Camera keyframe {i}.{name}")
            if not 1.0 <= key.fov <= 179.0:
                raise ValueError(f"Camera keyframe {i}.fov must be between 1 and 179 degrees")
            if key.lens_scale is not None and not .001 <= _finite(key.lens_scale, "Camera lens scale") <= 100:
                raise ValueError("Camera lens scale must be between 0.001 and 100")
            if not ASPECT_MIN <= key.aspect_ratio <= ASPECT_MAX:
                raise ValueError(
                    f"Camera keyframe {i}.aspect_ratio must be between {ASPECT_MIN:g} and {ASPECT_MAX:g}; "
                    "use the shot's standard aspect ratio instead of automatic 0")
            _choice(key.source, ("free", "attach"), f"Camera keyframe {i} source")
            _finite(key.source_blend, f"Camera keyframe {i} source blend")
            if not 0 <= key.source_blend <= 10:
                raise ValueError("Source blend must be between 0 and 10 seconds")
            if key.source == "free":
                if key.attach is not None:
                    raise ValueError(f"Camera keyframe {i} has attach data but a free source")
            else:
                if not isinstance(key.attach, AttachKey):
                    raise ValueError(f"Camera keyframe {i} needs an attach target")
                _validate_attach(key.attach, f"Camera keyframe {i}")
            for channel in CURVE_CHANNELS:
                override = getattr(key, "curve_" + channel)
                if override is not None:
                    _finite(override, f"Camera keyframe {i}.curve_{channel}")
            _object(key.tangents, f"Camera keyframe {i} tangents")
            _members(key.tangents, POSITION_CHANNELS, "camera tangent channel")
            for channel, tangent in key.tangents.items():
                _validate_camera_tangent(tangent, f"Camera keyframe {i}.{channel} tangent")
            if key.ease is not None:
                _choice(key.ease, CAMERA_EASES, f"Camera keyframe {i} ease")
            if key.ease_bezier is not None:
                key.ease_bezier = _validate_ease_bezier(key.ease_bezier,
                                                        f"Camera keyframe {i} ease_bezier")
        _validate_times(self.keyframes, "Camera keyframes")
        if self.interpolation == "smooth" and len(self.keyframes) > 1:
            for channel in POSITION_CHANNELS:
                authored = [key.tangents.get(channel, CameraTangent()).mode != "auto"
                            for key in self.keyframes]
                if not any(authored):
                    continue
                samples = self._camera_channel_samples(channel)
                if samples.incoming_tangents is None:
                    raise ValueError(f"Authored {channel.upper()} slopes cannot be represented at these camera times")
                for index in range(len(self.keyframes) - 1):
                    if authored[index] or authored[index + 1]:
                        _validate_authored_segment(
                            samples.values[index], samples.values[index + 1],
                            samples.times[index + 1] - samples.times[index],
                            samples.outgoing_tangents[index], samples.incoming_tangents[index + 1],
                            f"Authored {channel.upper()} segment {index + 1}",
                        )

    def _validate_cameras(self) -> None:
        if not isinstance(self.cameras, list) or len(self.cameras) > MAX_CAMERAS:
            raise ValueError(f"A shot holds at most {MAX_CAMERAS} cameras")
        ids = []
        for index, camera in enumerate(self.cameras):
            if not isinstance(camera, ShotCamera):
                raise ValueError(f"Camera {index} must be a ShotCamera")
            ids.append(_camera_id(camera.id, f"Camera {index} id"))
            validate_camera_name(camera.name)
        if ids and (ids[0] != 0 or ids != sorted(set(ids))):
            raise ValueError("Cameras must start with Cam A and have unique, ascending ids")
        active = _camera_id(self.active_camera_id, "Active camera")
        if active not in (ids or [0]):
            raise ValueError("The active camera is not in the shot")
        for camera in self.cameras:
            if camera.id == active:
                if camera.keyframes:
                    raise ValueError("The active camera keeps its keys in the shot's keyframes")
                continue
            if not isinstance(camera.keyframes, list):
                raise ValueError(f"{camera.name} keyframes must be a list")
            try:
                self.camera_view(camera.id)._validate_keyframes()
            except ValueError as exc:
                raise ValueError(f"{camera.name}: {exc}") from exc
        _validate_cuts(self.camera_cuts, ids or [0])


    @property
    def multicam(self) -> bool:
        return bool(self.camera_cuts) or len(self.cameras) > 1 or (
            len(self.cameras) == 1 and self.cameras[0].name != default_camera_name(0))

    def camera_ids(self) -> list[int]:
        return [camera.id for camera in self.cameras] or [0]

    def camera_entry(self, cam_id: int) -> ShotCamera | None:
        return next((camera for camera in self.cameras if camera.id == cam_id), None)

    def camera_name(self, cam_id: int) -> str:
        camera = self.camera_entry(cam_id)
        return camera.name if camera is not None else default_camera_name(cam_id)

    def camera_keys(self, cam_id: int) -> list[Keyframe]:
        if cam_id == self.active_camera_id:
            return self.keyframes
        camera = self.camera_entry(cam_id)
        if camera is None:
            raise ValueError("That camera is not in the shot")
        return camera.keyframes

    def all_camera_keys(self) -> list[Keyframe]:
        keys = list(self.keyframes)
        for camera in self.cameras:
            if camera.id != self.active_camera_id:
                keys.extend(camera.keyframes)
        return keys

    def camera_view(self, cam_id: int) -> "Project":
        return replace(self, keyframes=list(self.camera_keys(cam_id)), cameras=[],
                       camera_cuts=[], active_camera_id=0, speed_keys=[], camera_rigs=[])

    def with_active_camera(self, cam_id: int) -> "Project":
        if cam_id not in self.camera_ids():
            raise ValueError("That camera is not in the shot")
        if cam_id == self.active_camera_id:
            return replace(self)
        cameras = []
        for camera in self.cameras:
            if camera.id == self.active_camera_id:
                cameras.append(replace(camera, keyframes=list(self.keyframes)))
            elif camera.id == cam_id:
                cameras.append(replace(camera, keyframes=[]))
            else:
                cameras.append(replace(camera, keyframes=list(camera.keyframes)))
        return replace(self, keyframes=list(self.camera_keys(cam_id)), cameras=cameras,
                       active_camera_id=cam_id)

    def cut_at(self, time: float) -> CameraCut | None:
        starts = [cut.start_s for cut in self.camera_cuts]
        index = bisect_right(starts, time) - 1
        if index < 0:
            return None
        cut = self.camera_cuts[index]
        return cut if time <= cut.end_s + 1e-9 else None

    def _playable(self, cam_id: int) -> int | None:
        ids = self.camera_ids()
        for candidate in (cam_id, 0, self.active_camera_id, *ids):
            if candidate in ids and self.camera_keys(candidate):
                return candidate
        return None

    def playback_camera_at(self, time: float) -> int | None:
        if not self.camera_cuts:
            return self.active_camera_id if self.keyframes else None
        cut = self.cut_at(time)
        return self._playable(cut.cam_id if cut is not None else 0)

    def master_spans(self) -> list[tuple[float, float, int, float]]:
        """The cut-assembled camera as contiguous ``(begin, end, camera, offset)``
        spans; the camera plays its own time ``t + offset`` at shot time ``t``.

        Every cut strip replays its camera from that camera's first key
        (``offset = first key time - cut start``), so two strips of one
        camera each play it from its start. Uncovered time plays Cam A at the
        shot time (``offset`` 0). Spans cover ``0 .. duration`` (the last span
        holds past it); adjacent spans merge only when they play one camera
        at one offset. Empty without cut strips.
        """
        if not self.camera_cuts:
            return []
        end = self.duration
        edges = sorted({0.0, end, *(t for cut in self.camera_cuts
                                    for t in (cut.start_s, cut.end_s) if 0.0 <= t <= end)})
        spans: list[tuple[float, float, int, float]] = []
        for begin, finish in zip(edges, edges[1:]):
            if finish - begin <= 4 * CUT_HOLD:
                continue
            cut = self.cut_at((begin + finish) / 2)
            cam = self._playable(cut.cam_id if cut is not None else 0)
            if cam is None:
                continue
            offset = 0.0
            if cut is not None:
                offset = float(self.camera_keys(cam)[0].time) - cut.start_s
            if spans and spans[-1][2] == cam and spans[-1][3] == offset:
                spans[-1] = (spans[-1][0], finish, cam, offset)
            elif spans:
                spans[-1] = (spans[-1][0], begin, spans[-1][2], spans[-1][3])
                spans.append((begin, finish, cam, offset))
            else:
                spans.append((0.0, finish, cam, offset))
        return spans

    def master_locate(self, time: float) -> tuple[int, int, float]:
        spans = self.master_spans()
        if not spans:
            cam = self.playback_camera_at(time)
            if cam is None:
                raise ValueError("Add a camera keyframe before evaluating the shot")
            return -1, cam, time
        index = max(0, bisect_right([span[0] for span in spans], time) - 1)
        begin, end, cam, offset = spans[index]
        if index + 1 < len(spans) and time > end - CUT_HOLD:
            return index, cam, end - CUT_HOLD + offset
        return index, cam, time + offset

    def master_blends(self) -> list[tuple[int, float, float, str, int, float]]:
        """(span index, begin, end, ease, outgoing camera, outgoing offset) of
        every cut blend that plays, in span order.

        A span that starts exactly where a cut strip with ``blend_s > 0``
        starts blends in from the previous span's camera over
        ``[begin, begin + min(blend_s, strip length)]``. A strip at 0 s, one
        merged with the previous span, or a blend touching a camera with
        attach keys stays a hard cut.
        """
        spans = self.master_spans()
        if len(spans) < 2:
            return []
        starts = {cut.start_s: cut for cut in self.camera_cuts if cut.blend_s > 0}
        if not starts:
            return []
        attached: dict[int, bool] = {}

        def has_attach(cam: int) -> bool:
            if cam not in attached:
                attached[cam] = any(key.source == "attach" for key in self.camera_keys(cam))
            return attached[cam]

        blends = []
        for index in range(1, len(spans)):
            begin, _finish, cam, _offset = spans[index]
            cut = starts.get(begin)
            if cut is None:
                continue
            out_cam, out_offset = spans[index - 1][2], spans[index - 1][3]
            if has_attach(out_cam) or has_attach(cam):
                continue
            end = begin + min(cut.blend_s, cut.duration_s)
            if end - begin <= 4 * CUT_HOLD:
                continue
            blends.append((index, begin, end, cut.blend_ease, out_cam, out_offset))
        return blends

    def master_pose(self, time: float, cache: dict | None = None) -> dict[str, float]:
        if cache is None:
            cache = {}
        if not self.camera_cuts:
            if not self.keyframes:
                raise ValueError("Add a camera keyframe before evaluating the shot")
            fields = CAMERA_FIELDS + (("lens_scale",) if any(
                key.lens_scale is not None for key in self.keyframes) else ())
            return {name: self._master_channel(cache, self.active_camera_id, name, time)
                    for name in fields}
        if "spans" not in cache:
            cache["spans"] = self.master_spans()
            cache["blends"] = {blend[0]: blend for blend in self.master_blends()}
        spans = cache["spans"]
        fields = CAMERA_FIELDS + (("lens_scale",) if self.master_has_lens() else ())
        if not spans:
            raise ValueError("Add a camera keyframe before evaluating the shot")
        index = max(0, bisect_right([span[0] for span in spans], time) - 1)
        _begin, end, cam, offset = spans[index]
        if index + 1 < len(spans) and time > end - CUT_HOLD:
            time = end - CUT_HOLD
        blend = cache["blends"].get(index)
        if blend is None or not blend[1] <= time < blend[2]:
            return {name: self._master_channel(cache, cam, name, time + offset)
                    for name in fields}
        return {name: self.blend_value(cache, blend, cam, offset, name, time)
                for name in fields}

    def blend_value(self, cache: dict, blend: tuple, cam: int, offset: float, name: str,
                    time: float) -> float:
        """Channel ``name`` of cut blend ``blend`` (a :meth:`master_blends` row)
        into camera ``cam`` at ``offset``, at shot time ``time``.

        The outgoing camera keeps playing its own timeline; yaw and roll take
        the shortest way with the 360-degree branch fixed at the blend start,
        so the value is continuous across the window and equals the incoming
        camera's own value at the blend end.
        """
        index, a, b, ease, out_cam, out_offset = blend
        weight = blend_weight(ease, (time - a) / (b - a))
        outgoing = self._master_channel(cache, out_cam, name, time + out_offset)
        incoming = self._master_channel(cache, cam, name, time + offset)
        if name in ("yaw", "roll"):
            branch = cache.get(("branch", index, name))
            if branch is None:
                branch = math.floor((self._master_channel(cache, out_cam, name, a + out_offset)
                                     - self._master_channel(cache, cam, name, a + offset)
                                     + 180.0) / 360.0)
                cache[("branch", index, name)] = branch
            outgoing -= 360.0 * branch
        return outgoing + weight * (incoming - outgoing)

    def _master_channel(self, cache: dict, cam: int, name: str, at: float) -> float:
        key = ("channel", cam, name)
        samples = cache.get(key)
        if samples is None:
            view = self if not self.camera_cuts and cam == self.active_camera_id \
                else self.camera_view(cam)
            if name == "lens_scale" and not any(k.lens_scale is not None for k in view.keyframes):
                samples = float(channel_value(view.keyframes[0], "lens_scale"))
            else:
                samples = view._camera_channel_samples(name)
            cache[key] = samples
        return samples if isinstance(samples, float) else samples.evaluate(at)

    def master_camera_at(self, time: float) -> tuple[int, float]:
        _index, cam, at = self.master_locate(time)
        return cam, at

    @property
    def duration(self) -> float:
        ends = [self.keyframes[-1].time] if self.keyframes else [0.0]
        ends.extend(track.keys[-1].time for track in self.tracks if track.keys)
        ends.extend(camera.keyframes[-1].time for camera in self.cameras
                    if camera.id != self.active_camera_id and camera.keyframes)
        ends.extend(cut.end_s for cut in self.camera_cuts)
        return float(max(ends))

    def shot_duration(self) -> float:
        end = self.duration
        anim_end = anim_timeline.content_end(self.anim_timeline) if self.anim_timeline else 0.0
        return float(max(end, anim_end))

    def is_playable_shot(self) -> bool:
        """True when the shot has a playable span: >=2 keys on active camera,
        a multicam cut span, or a locked 1-key tripod camera with an active Anim timeline."""
        if len(self.keyframes) >= 2:
            return True
        if self.camera_cuts and self.duration > 0.0 and any(
                self.camera_keys(cid) for cid in self.camera_ids()):
            return True
        if len(self.keyframes) == 1 and self.anim_timeline:
            return anim_timeline.content_end(self.anim_timeline) > 0.0
        return False

    def playable_copy(self) -> "Project":
        copied = Project.from_dict(self.to_dict())
        if len(copied.keyframes) == 1 and not copied.camera_cuts:
            span = copied.shot_duration()
            if span > copied.keyframes[0].time:
                hold = Keyframe(**{**copied.keyframes[0].__dict__, "time": span})
                copied.keyframes.append(hold)
        return copied

    def retime(self, tick_rate: float) -> None:
        rate = _finite(tick_rate, "Tick rate")
        if rate <= 0:
            raise ValueError("Tick rate must be positive")
        factor = _finite(self.tick_rate, "Tick rate") / rate
        if not math.isfinite(factor) or factor <= 0:
            raise ValueError("This shot's current tick rate is invalid; set Ticks/second manually.")
        self.validate()
        keys = []
        for index, key in enumerate(self.keyframes):
            if key.source_blend * factor > 10:
                raise ValueError(
                    f"Retiming to {rate:g} ticks/second would stretch camera {index + 1:02d}'s source blend "
                    f"to {key.source_blend * factor:.1f} s, past the 10 s limit. Shorten that blend first.")
            tangents = {
                channel: (CameraTangent(tangent.mode,
                                        _finite(tangent.incoming / factor, "Incoming camera slope"),
                                        _finite(tangent.outgoing / factor, "Outgoing camera slope"))
                          if tangent.mode in ("linked", "broken") else tangent)
                for channel, tangent in key.tangents.items()
            }
            keys.append(replace(key, time=key.time * factor, tangents=tangents,
                                source_blend=key.source_blend * factor))
        tracks = [replace(track, keys=[replace(key, time=key.time * factor) for key in track.keys])
                  for track in self.tracks]
        anim = anim_timeline.retime(self.anim_timeline, factor)
        cameras = []
        for camera in self.cameras:
            if camera.id == self.active_camera_id or not camera.keyframes:
                cameras.append(replace(camera, keyframes=list(camera.keyframes)))
                continue
            view = replace(self.camera_view(camera.id), tracks=[], anim_timeline={})
            view.keyframes = [replace(key, tangents=dict(key.tangents)) for key in view.keyframes]
            try:
                view.retime(rate)
            except ValueError as exc:
                raise ValueError(f"{camera.name}: {exc}") from exc
            cameras.append(replace(camera, keyframes=view.keyframes))
        cuts = [CameraCut(cut.cam_id, round(cut.start_s * factor, 4) + 0.0,
                          max(CUT_MIN, round(cut.duration_s * factor, 4)),
                          round(cut.blend_s * factor, 4) + 0.0, cut.blend_ease)
                for cut in self.camera_cuts]
        for index in range(1, len(cuts)):
            previous = cuts[index - 1]
            if cuts[index].start_s < previous.end_s:
                cuts[index - 1] = replace(previous, duration_s=round(
                    cuts[index].start_s - previous.start_s, 4))
        for index, cut in enumerate(cuts):
            blend = min(cut.blend_s, BLEND_MAX, cut.duration_s)
            cuts[index] = replace(cut, blend_s=blend,
                                  blend_ease=cut.blend_ease if blend > 0 else "smooth")
        speed_keys: list[SpeedKey] = []
        for key in self.speed_keys:
            moved = replace(key, time_s=min(CUT_TIME_LIMIT, round(key.time_s * factor, 4) + 0.0))
            if speed_keys and moved.time_s < speed_keys[-1].time_s + SPEED_KEY_GAP - 1e-9:
                continue
            speed_keys.append(moved)
        rigs = [
            replace(
                rig,
                start_time=min(camera_rigs.MAX_TIME, round(rig.start_time * factor, 4) + 0.0),
                duration=min(camera_rigs.MAX_DURATION,
                             max(camera_rigs.MIN_DURATION, round(rig.duration * factor, 4) + 0.0)),
            )
            for rig in self.camera_rigs
        ]
        replace(self, keyframes=keys, tracks=tracks, tick_rate=rate, anim_timeline=anim,
                cameras=cameras, camera_cuts=cuts, speed_keys=speed_keys, camera_rigs=rigs).validate()
        for key, retimed in zip(self.keyframes, keys):
            key.time, key.tangents, key.source_blend = retimed.time, retimed.tangents, retimed.source_blend
        for track, retimed in zip(self.tracks, tracks):
            for key, retimed_key in zip(track.keys, retimed.keys):
                key.time = retimed_key.time
        self.anim_timeline = anim
        self.cameras = cameras
        self.camera_cuts = cuts
        self.speed_keys = speed_keys
        self.camera_rigs = rigs
        self.tick_rate = rate

    def camera_channel_samples(self, name: str) -> CameraChannelSamples:
        self.validate()
        if not self.keyframes:
            raise ValueError("Add a camera keyframe before evaluating the shot")
        return self._camera_channel_samples(name)

    def _position_track_table(self, times: tuple[float, ...]):
        if self.interpolation != "track" or len(times) <= 1:
            return None
        raw_eases = (tuple(camera_key_ease(key) for key in self.keyframes)
                     if any(_ease_authored(key) for key in self.keyframes[:-1]) else None)
        return build_track(times, *(tuple(branch_values(self, axis)) for axis in POSITION_CHANNELS),
                           eases=raw_eases)

    def _camera_channel_samples(self, name: str, *, _track_table=_UNSET_TRACK) -> CameraChannelSamples:
        fields = CAMERA_FIELDS + (("lens_scale",) if any(k.lens_scale is not None for k in self.keyframes) else ())
        if name not in fields:
            raise KeyError(name)
        times = tuple(float(key.time) for key in self.keyframes)
        values = tuple(branch_values(self, name))
        samples = self._legacy_channel_samples(name, times, values, _track_table=_track_table)
        if len(times) > 1 and any(_ease_authored(key) for key in self.keyframes[:-1]):
            raw_eases = tuple(camera_key_ease(key) for key in self.keyframes)
            if samples.interpolation == "track" and name in POSITION_CHANNELS:
                step_only = tuple("step" if e == "step" else None for e in raw_eases)
                if any(e is not None for e in step_only):
                    samples = replace(samples, key_times=times, key_values=values,
                                      eases=step_only, clamp_ease=False)
            else:
                samples = replace(samples, key_times=times, key_values=values,
                                  eases=raw_eases,
                                  clamp_ease=name in ("aspect_ratio", "lens_scale"))
        return samples

    def _legacy_channel_samples(self, name: str, times: tuple[float, ...],
                                values: tuple[float, ...], *,
                                _track_table=_UNSET_TRACK) -> CameraChannelSamples:
        interpolation = self.lens_interpolation if name in ("aspect_ratio", "lens_scale") else self.interpolation
        monotone = name not in ("x", "y", "z")
        tangents = None
        authored = (interpolation == "smooth" and name in POSITION_CHANNELS
                    and any(name in _authored_tangents(key) for key in self.keyframes))
        if interpolation == "track" and name in POSITION_CHANNELS and len(times) > 1:
            table = (self._position_track_table(times)
                     if _track_table is _UNSET_TRACK else _track_table)
            if table is None:
                return CameraChannelSamples(times, values, "linear", False)
            axis = POSITION_CHANNELS.index(name)
            return CameraChannelSamples(
                table.times, table.values[axis], "track", False,
                table.derivatives[axis],
                table.incoming_derivatives[axis] if table.incoming_derivatives is not None else None,
                table.outgoing_derivatives[axis] if table.outgoing_derivatives is not None else None,
            )
        if interpolation == "track":
            interpolation = "smooth"
        if interpolation not in ("step", "linear") and (len(times) > 2 or (authored and len(times) > 1)):
            derivatives = _auto_tangents(times, values, interpolation, monotone)
            if derivatives is None:
                interpolation = "linear"
            else:
                tangents = tuple(derivatives)
        incoming = outgoing = None
        if authored and tangents is not None:
            incoming_values, outgoing_values = list(tangents), list(tangents)
            for index, key in enumerate(self.keyframes):
                tangent = key.tangents.get(name, CameraTangent())
                if tangent.mode == "flat":
                    incoming_values[index] = outgoing_values[index] = 0.0
                elif tangent.mode in ("linked", "broken"):
                    incoming_values[index] = float(tangent.incoming)
                    outgoing_values[index] = float(tangent.outgoing)
            incoming, outgoing = tuple(incoming_values), tuple(outgoing_values)
        return CameraChannelSamples(times, values, interpolation, monotone, tangents, incoming, outgoing)

    def set_camera_ease(self, index: int, ease: str | None,
                        bezier: Iterable[float] | None = None) -> bool:
        """Author camera key ``index``'s outgoing segment ease: a preset
        ("linear", "smooth", "step"), custom ``bezier`` handles (quantized onto
        the wire grid; they win over ``ease``), or neither (the shot's
        interpolation again). Return whether the key changed."""
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(self.keyframes):
            raise ValueError("Choose a camera keyframe for its ease")
        if ease is not None:
            _choice(ease, CAMERA_EASES, "Camera ease")
        handles = None if bezier is None else _validate_ease_bezier(tuple(bezier), "Camera ease handles")
        if handles is not None:
            ease = None
        key = self.keyframes[index]
        if key.ease == ease and key.ease_bezier == handles:
            return False
        key.ease, key.ease_bezier = ease, handles
        return True

    def _camera_tangent_key(self, index: int, channel: str) -> Keyframe:
        _choice(channel, POSITION_CHANNELS, "Camera tangent channel")
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(self.keyframes):
            raise ValueError("Choose a camera keyframe for its tangent")
        return self.keyframes[index]

    def camera_tangent(self, index: int, channel: str) -> CameraTangent:
        return self._camera_tangent_key(index, channel).tangents.get(channel, CameraTangent())

    def camera_tangent_slopes(self, index: int, channel: str) -> tuple[float, float]:
        """Return effective incoming/outgoing world-units/second derivatives.

        Dormant authored handles do not change the result in Linear or Spline.
        An unrepresentable automatic derivative reports zero for the editor;
        channel evaluation retains its established finite linear fallback.
        """
        self._camera_tangent_key(index, channel)
        samples = self.camera_channel_samples(channel)
        if samples.interpolation == "track":
            knot = samples.times.index(float(self.keyframes[index].time))
            inc = samples.incoming_tangents or samples.tangents
            out = samples.outgoing_tangents or samples.tangents
            return inc[knot], out[knot]
        if samples.incoming_tangents is not None:
            return samples.incoming_tangents[index], samples.outgoing_tangents[index]
        if samples.tangents is not None:
            return samples.tangents[index], samples.tangents[index]
        if len(samples.times) == 1:
            return 0.0, 0.0

        def slope(left: int) -> float:
            value = ((samples.values[left + 1] - samples.values[left])
                     / (samples.times[left + 1] - samples.times[left]))
            return value if math.isfinite(value) else 0.0

        return slope(max(0, index - 1)), slope(min(index, len(samples.times) - 2))

    def set_camera_tangent(self, index: int, channel: str, mode: str, *,
                           incoming: float | None = None, outgoing: float | None = None) -> bool:
        key = self._camera_tangent_key(index, channel)
        tangent = CameraTangent(mode, incoming, outgoing)
        _validate_camera_tangent(tangent, "Camera tangent")
        tangents = dict(key.tangents)
        if mode == "auto":
            if channel not in tangents:
                return False
            del tangents[channel]
        elif self.camera_tangent(index, channel) == tangent:
            return False
        else:
            tangents[channel] = tangent
        keys = list(self.keyframes)
        keys[index] = replace(key, tangents=tangents)
        replace(self, keyframes=keys).validate()
        key.tangents = tangents
        return True

    def evaluate(self, time: float) -> dict[str, Any]:
        """Evaluate without state: forward playback and rewinds are identical.

        Camera and cvar channels hold their endpoint values outside their
        individual ranges. Setup values form the cvar baseline; a nonempty
        animated track overrides that baseline, including before its first key.
        ``restore_value`` is metadata for the runtime and is never animated.
        Pitch is interpolated directly in both modes. Only yaw and roll wrap
        between authored keys in shortest mode; unwrapped mode preserves
        authored full turns. Evaluated yaw/roll remain continuously unwrapped
        so crossing 180 degrees does not introduce a 360-degree command jump.
        Those equivalent angles do not alter authored keys or serialization.
        """
        self.validate()
        time = _finite(time, "Evaluation time")
        if self.camera_cuts:
            return self._evaluate_master(time)
        if not self.keyframes:
            raise ValueError("Add a camera keyframe before evaluating the shot")
        result: dict[str, Any] = {}
        fields = CAMERA_FIELDS + (("lens_scale",) if any(k.lens_scale is not None for k in self.keyframes) else ())
        track_table = (self._position_track_table(tuple(float(k.time) for k in self.keyframes))
                       if self.interpolation == "track" and len(self.keyframes) > 1 else _UNSET_TRACK)
        for name in fields:
            result[name] = self._camera_channel_samples(name, _track_table=track_table).evaluate(time)
        result["cvars"] = self._evaluate_cvars(time)
        return result

    def evaluate_cvars(self, time: float) -> dict[str, CvarValue]:
        """Evaluate only setup and animated cvar tracks at ``time``.

        Skips full ``Project.validate()`` and all camera channels, making it
        suitable for live native-playback monitoring loops where only cvars are
        needed.
        """
        time = _finite(time, "Evaluation time")
        return self._evaluate_cvars(time)

    def compile_evaluator(self) -> "ProjectEvaluator":
        """Validate once and compile a reusable evaluator for repeated / batch queries."""
        return ProjectEvaluator(self)

    def master_has_lens(self) -> bool:
        return any(key.lens_scale is not None for key in self.all_camera_keys())

    def _evaluate_master(self, time: float) -> dict[str, Any]:
        result: dict[str, Any] = self.master_pose(time)
        result["cvars"] = self._evaluate_cvars(time)
        return result

    def _evaluate_cvars(self, time: float) -> dict[str, CvarValue]:
        cvars = {name: validate_cvar_value(name, value) for name, value in self.setup_values.items()}
        for track in self.tracks:
            if track.keys:
                key_times = [float(key.time) for key in track.keys]
                values = [validate_cvar_value(track.name, key.value) for key in track.keys]
                count = CVAR_COMPONENTS.get(track.name, 1)
                if count == 1:
                    cvars[track.name] = _sample(key_times, values, time, track.interpolation)
                else:
                    cvars[track.name] = tuple(_sample(
                        key_times, [value[i] for value in values], time, track.interpolation,
                    ) for i in range(count))
        return cvars

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        if any(key.source_blend for key in self.keyframes):
            version = BLEND_FORMAT_VERSION
        elif any(getattr(key, "curve_" + channel) is not None
               for key in self.keyframes for channel in CURVE_CHANNELS) or any(
                   key.attach is not None and key.attach.bone for key in self.keyframes):
            version = ROTATION_FORMAT_VERSION
        elif any(key.source == "attach" for key in self.keyframes):
            version = ATTACH_FORMAT_VERSION
        elif (any(name in CVAR_COMPONENTS for name in self.setup_values)
              or any(track.name in CVAR_COMPONENTS for track in self.tracks)):
            version = VECTOR_FORMAT_VERSION
        else:
            version = FORMAT_VERSION
        particles_used = (self.confetti_enabled or
                          self.confetti_spawn_height != CONFETTI_SPAWN_HEIGHT_DEFAULT or
                          self.confetti_despawn_on_ground or
                          self.particles_preset != PARTICLE_DEFAULT or
                          self.particles_intensity != PARTICLE_INTENSITY_DEFAULT)
        if particles_used:
            version = PARTICLE_FORMAT_VERSION
        weather_used = (self.weather.enabled or self.weather.atmosphere_used
                        or self.weather.wet_ground > 0.0 or self.weather.lens_used)
        anim = anim_timeline.validate(self.anim_timeline)
        cinema_used = self.cinema != CINEMA_DEFAULT
        multicam = self.multicam
        audio = anim_audio.validate(self.anim_audio)
        warmup_custom = abs(float(self.warmup_seconds) - WARMUP_SECONDS_DEFAULT) > 1e-9
        post_fx_used = self.post_fx != POST_FX_DEFAULT
        fx_filter_used = self.fx_filter.saved != FX_FILTER_DEFAULT
        timing_used = bool(self.speed_keys) or any(cut.blend_s > 0 for cut in self.camera_cuts)
        rigs_used = bool(self.camera_rigs)
        replay_moment_data = None
        if self.replay_moment is not None:
            from .replay_to_stage import validate_replay_moment_metadata
            replay_moment_data = validate_replay_moment_metadata(self.replay_moment)
        aov_profile_used = not self.aov_profile.is_default()
        hud_presets_used = not self.hud_presets.is_default()
        optical_dof_used = not self.optical_dof.is_default()
        kill_feed_used = not self.kill_feed.is_default()
        pov_smoothing_used = not self.pov_smoothing.is_default
        physical_shake_used = not self.physical_shake.is_default
        proj_follow_v2_used = not self.proj_follow_v2.is_default()
        map_edits_used = not self.map_edits.is_default()
        wave_d1_used = (
            pov_smoothing_used
            or physical_shake_used
            or proj_follow_v2_used
            or map_edits_used
        )
        scene_context_used = (
            bool(self.stage_map.strip())
            or bool(self.session_mode)
            or abs(float(self.exposure_pin)) > 1e-9
            or bool(self.stage_map_events_paused)
            or bool(self.replay_hud_visible)
        )
        actor_look_data = self.actor_look.to_dict()
        dxr_sun_data = self.dxr_sun.to_dict()
        frontier_d2_used = bool(actor_look_data or dxr_sun_data)
        tier1_craft_used = (
            kill_feed_used
            or any(getattr(obj, "has_light_mount_ext", False) for obj in self.objects)
        )
        custom_mesh_used = any(getattr(obj, "is_custom_mesh", False) for obj in self.objects)
        cinema_craft_used = (
            hud_presets_used
            or optical_dof_used
            or not self.post_fx.optics_is_default
            or self.aov_profile.has_cinema_craft_fields()
            or any(
                key.attach is not None and (
                    key.attach.orientation_mode == "free"
                    or key.attach.dead_eyes_mode != "off"
                    or key.attach.dead_eyes_on_respawn != "hold"
                )
                for key in self.all_camera_keys()
            )
        )
        for used, fmt_ver in (
            (any(k.lens_scale is not None for k in self.keyframes), LENS_FORMAT_VERSION),
            (self.interpolation == "spline", SPLINE_FORMAT_VERSION),
            (any(_authored_tangents(key) for key in self.keyframes), TANGENTS_FORMAT_VERSION),
            (any(key.attach is not None and (key.attach.orientation_mode == "rigid" or key.attach.lock_vertical_aim)
                 for key in self.keyframes), RIGID_ATTACH_FORMAT_VERSION),
            (weather_used, WEATHER_FORMAT_VERSION),
            (self.interpolation == "track", TRACK_FORMAT_VERSION),
            (bool(self.objects), SANDBOX_FORMAT_VERSION),
            (bool(anim), ANIM_FORMAT_VERSION),
            (cinema_used, CINEMA_FORMAT_VERSION),
            (bool(anim.get("fx")), STAGE_FX_FORMAT_VERSION),
            (multicam, MULTICAM_FORMAT_VERSION),
            (any(_ease_authored(key) for key in self.all_camera_keys()), EASE_FORMAT_VERSION),
            (bool(audio), ANIM_AUDIO_FORMAT_VERSION),
            (warmup_custom, WARMUP_FORMAT_VERSION),
            (post_fx_used, POST_FX_FORMAT_VERSION),
            (fx_filter_used, FX_FILTER_FORMAT_VERSION),
            (timing_used, SPEED_BLEND_FORMAT_VERSION),
            (rigs_used, CAMERA_RIG_FORMAT_VERSION),
            (bool(replay_moment_data), REPLAY_MOMENT_FORMAT_VERSION),
            (aov_profile_used, AOV_PROFILE_FORMAT_VERSION),
            (cinema_craft_used, CINEMA_CRAFT_FORMAT_VERSION),
            (tier1_craft_used, TIER1_CRAFT_FORMAT_VERSION),
            (custom_mesh_used, CUSTOM_MESH_FORMAT_VERSION),
            (bool(anim.get("layers")) or bool(anim.get("dense_streams")), ANIM_LAYERS_FORMAT_VERSION),
            (wave_d1_used, WAVE_D1_FORMAT_VERSION),
            (scene_context_used, SCENE_CONTEXT_FORMAT_VERSION),
            (frontier_d2_used, FRONTIER_D2_FORMAT_VERSION),
        ):
            if used:
                version = fmt_ver
                particles_used = True
        return {
            "format": FORMAT_NAME,
            "version": version,
            "name": self.name,
            "interpolation": self.interpolation,
            "rotation_mode": self.rotation_mode,
            "standard_aspect": self.standard_aspect,
            "lens_interpolation": self.lens_interpolation,
            **({"confetti_enabled": self.confetti_enabled,
                "confetti_spawn_height": self.confetti_spawn_height,
                "confetti_despawn_on_ground": self.confetti_despawn_on_ground,
                "particles_preset": self.particles_preset,
                "particles_intensity": self.particles_intensity}
               if particles_used else {}),
            **({"objects": [obj.to_dict() for obj in self.objects]} if self.objects else {}),
            **({"weather": self.weather.to_dict()} if weather_used else {}),
            **({"anim_timeline": anim} if anim else {}),
            **({"anim_audio": audio} if audio else {}),
            **({"cinema": self.cinema.to_dict()} if cinema_used else {}),
            **({"post_fx": self.post_fx.to_dict()} if post_fx_used else {}),
            **({"fx_filter": self.fx_filter.saved.to_dict()} if fx_filter_used else {}),
            **({"speed_keys": [_speed_key_dict(key) for key in self.speed_keys]}
               if self.speed_keys else {}),
            **({"camera_rigs": [camera_rigs.rig_to_dict(rig) for rig in self.camera_rigs]}
               if rigs_used else {}),
            **({"replay_moment": replay_moment_data} if replay_moment_data else {}),
            **({"aov_profile": self.aov_profile.to_dict()} if aov_profile_used else {}),
            **({"hud_presets": self.hud_presets.to_dict()} if hud_presets_used else {}),
            **({"optical_dof": self.optical_dof.to_dict()} if optical_dof_used else {}),
            **({"kill_feed": self.kill_feed.to_dict()} if kill_feed_used else {}),
            **({"pov_smoothing": self.pov_smoothing.to_dict()} if pov_smoothing_used else {}),
            **({"physical_shake": self.physical_shake.to_dict()} if physical_shake_used else {}),
            **({"proj_follow_v2": self.proj_follow_v2.to_dict()} if proj_follow_v2_used else {}),
            **({"map_edits": self.map_edits.to_dict()} if map_edits_used else {}),
            **({"stage_map": self.stage_map.strip()} if self.stage_map.strip() else {}),
            **({"session_mode": self.session_mode} if self.session_mode else {}),
            **({"exposure_pin": round(float(self.exposure_pin), 4)} if abs(float(self.exposure_pin)) > 1e-9 else {}),
            **({"stage_map_events_paused": True} if self.stage_map_events_paused else {}),
            **({"replay_hud_visible": True} if self.replay_hud_visible else {}),
            **({"actor_look": actor_look_data} if actor_look_data else {}),
            **({"dxr_sun": dxr_sun_data} if dxr_sun_data else {}),
            **(self._multicam_dict() if multicam else {}),
            "start_tick": self.start_tick,
            "tick_rate": self.tick_rate,
            **({"warmup_seconds": float(self.warmup_seconds)} if warmup_custom else {}),
            "setup_values": {name: _json_cvar_value(value) for name, value in self.setup_values.items()},
            "keyframes": [_keyframe_dict(key) for key in self.camera_keys(0)],
            "tracks": [{"name": track.name, "interpolation": track.interpolation,
                        "restore_value": _json_cvar_value(track.restore_value),
                        "keys": [{"time": key.time, "value": _json_cvar_value(key.value)} for key in track.keys]}
                       for track in self.tracks],
        }

    def _multicam_dict(self) -> dict[str, Any]:
        cameras = self.cameras or [ShotCamera(0, default_camera_name(0))]
        return {
            "cameras": [{"id": camera.id, "name": camera.name, **(
                {"keyframes": [_keyframe_dict(key) for key in self.camera_keys(camera.id)]}
                if camera.id else {})} for camera in cameras],
            "camera_cuts": [_cut_dict(cut) for cut in self.camera_cuts],
            **({"active_camera": self.active_camera_id} if self.active_camera_id else {}),
        }

    @classmethod
    def from_dict(cls, value: dict[str, Any]) -> "Project":
        obj = _object(value, "Project")
        if obj.get("format", FORMAT_NAME) != FORMAT_NAME:
            if obj.get("format") == "deadlock-dolly-shot":
                raise ValueError(
                    "This file is an export NLE timing sidecar, not a reloadable Dolly shot project. "
                    "Use File > Save (or enable 'Save reloadable shot project' in Export) to save a .dolly.json shot."
                )
            raise ValueError("This is not a Deadlock Dolly project")
        version = obj.get("version")
        if isinstance(version, bool) or not isinstance(version, int) \
                or not 1 <= version <= LATEST_FORMAT_VERSION:
            raise ValueError(f"Unsupported project version: {version!r}; expected 1 through "
                             f"{LATEST_FORMAT_VERSION}")
        allowed = ["format", "version", "name", "interpolation", "rotation_mode",
                   "start_tick", "tick_rate", "setup_values", "keyframes", "tracks"]
        for min_ver, fields, required in (
            (FORMAT_VERSION, ("standard_aspect", "lens_interpolation"), True),
            (CONFETTI_FORMAT_VERSION, ("confetti_enabled", "confetti_spawn_height", "confetti_despawn_on_ground"), True),
            (PARTICLE_FORMAT_VERSION, ("particles_preset", "particles_intensity"), True),
            (OBJECTS_FORMAT_VERSION, ("objects",), False),
            (WEATHER_FORMAT_VERSION, ("weather",), False),
            (ANIM_FORMAT_VERSION, ("anim_timeline",), False),
            (CINEMA_FORMAT_VERSION, ("cinema",), False),
            (MULTICAM_FORMAT_VERSION, ("cameras", "camera_cuts", "active_camera"), False),
            (ANIM_AUDIO_FORMAT_VERSION, ("anim_audio",), False),
            (WARMUP_FORMAT_VERSION, ("warmup_seconds",), False),
            (POST_FX_FORMAT_VERSION, ("post_fx",), False),
            (FX_FILTER_FORMAT_VERSION, ("fx_filter",), False),
            (SPEED_BLEND_FORMAT_VERSION, ("speed_keys",), False),
            (CAMERA_RIG_FORMAT_VERSION, ("camera_rigs",), False),
            (REPLAY_MOMENT_FORMAT_VERSION, ("replay_moment",), False),
            (AOV_PROFILE_FORMAT_VERSION, ("aov_profile",), False),
            (CINEMA_CRAFT_FORMAT_VERSION, ("hud_presets", "optical_dof"), False),
            (TIER1_CRAFT_FORMAT_VERSION, ("kill_feed",), False),
            (WAVE_D1_FORMAT_VERSION, ("pov_smoothing", "physical_shake", "proj_follow_v2", "map_edits"), False),
            (SCENE_CONTEXT_FORMAT_VERSION, (
                "stage_map", "session_mode", "exposure_pin",
                "stage_map_events_paused", "replay_hud_visible",
            ), False),
            (FRONTIER_D2_FORMAT_VERSION, (
                "actor_look", "dxr_sun",
            ), False),
        ):
            if version >= min_ver:
                allowed.extend(fields)
                if required:
                    for field in fields:
                        if field not in obj:
                            raise ValueError(f"Project version {version} is missing required field: {field}")
        _members(obj, tuple(allowed), "project")
        keyframes = _parse_keyframes(obj.get("keyframes", []), version)
        tracks: list[CvarTrack] = []
        for i, raw in enumerate(_array(obj.get("tracks", []), "Cvar tracks")):
            track = _object(raw, f"Cvar track {i}")
            _members(track, ("name", "keys", "interpolation", "restore_value"), "cvar track")
            keys: list[TrackKey] = []
            for j, raw_key in enumerate(_array(track.get("keys", []), f"Cvar track {i} keys")):
                key = _object(raw_key, f"Cvar track {i} key {j}")
                _members(key, ("time", "value"), "cvar key")
                try:
                    keys.append(TrackKey(**key))
                except TypeError as exc:
                    raise ValueError(f"Cvar track {i} key {j} is missing required fields") from exc
            if "name" not in track:
                raise ValueError(f"Cvar track {i} is missing its name")
            if track["name"] in LEGACY_REMOVED_CVARS:
                continue
            tracks.append(CvarTrack(name=track["name"], keys=keys,
                                    interpolation=track.get("interpolation", "linear"),
                                    restore_value=track.get("restore_value")))
        raw_setup = _object(obj.get("setup_values", {}), "Setup values")
        clean_setup = {k: v for k, v in raw_setup.items() if k not in LEGACY_REMOVED_CVARS}
        objects: list[PlacedObject] = []
        for i, raw in enumerate(_array(obj.get("objects", []), "Placed objects")):
            try:
                objects.append(PlacedObject.from_dict(raw))
            except ValueError as exc:
                raise ValueError(f"Placed object {i} is invalid: {exc}") from exc
        assign_uids(objects)
        project = cls(name=obj.get("name", "Untitled"), keyframes=keyframes, tracks=tracks,
                      objects=objects,
                      interpolation=obj.get("interpolation", "smooth"),
                      rotation_mode=obj.get("rotation_mode", "shortest"),
                      start_tick=obj.get("start_tick", 0), tick_rate=obj.get("tick_rate", 64.0),
                      warmup_seconds=obj.get("warmup_seconds", WARMUP_SECONDS_DEFAULT),
                      setup_values=clean_setup,
                      standard_aspect=obj.get("standard_aspect", STANDARD_ASPECT),
                      lens_interpolation=obj.get("lens_interpolation", "smooth"),
                      confetti_enabled=obj.get("confetti_enabled", False),
                      confetti_spawn_height=obj.get("confetti_spawn_height",
                                                    CONFETTI_SPAWN_HEIGHT_DEFAULT),
                      confetti_despawn_on_ground=obj.get("confetti_despawn_on_ground", False),
                      particles_preset=obj.get("particles_preset", PARTICLE_DEFAULT),
                      particles_intensity=obj.get("particles_intensity",
                                                  PARTICLE_INTENSITY_DEFAULT),
                      weather=(WeatherSettings.from_dict(obj["weather"])
                               if "weather" in obj else WEATHER_OFF),
                      anim_timeline=anim_timeline.validate(obj.get("anim_timeline")),
                      anim_audio=anim_audio.validate(obj.get("anim_audio")),
                      cinema=(CinemaSettings.from_dict(obj["cinema"])
                              if "cinema" in obj else CINEMA_DEFAULT),
                      post_fx=(PostFx.from_dict(obj["post_fx"])
                               if "post_fx" in obj else POST_FX_DEFAULT),
                      fx_filter=(FxFilter.from_dict(obj["fx_filter"])
                                 if "fx_filter" in obj else FX_FILTER_DEFAULT))
        cameras = _parse_cameras(obj.get("cameras", []), version)
        cuts = _parse_cuts(obj.get("camera_cuts", []), version)
        project.speed_keys = _parse_speed_keys(obj.get("speed_keys", []))
        project.camera_rigs = [
            camera_rigs.rig_from_dict(raw)
            for raw in _array(obj.get("camera_rigs", []), "Camera rigs")
        ]
        if "replay_moment" in obj and obj["replay_moment"] is not None:
            from .replay_to_stage import validate_replay_moment_metadata
            project.replay_moment = validate_replay_moment_metadata(obj["replay_moment"])
        if "aov_profile" in obj and obj["aov_profile"] is not None:
            project.aov_profile = AovProfile.from_dict(obj["aov_profile"])
        if "hud_presets" in obj and obj["hud_presets"] is not None:
            project.hud_presets = HudPresets.from_dict(obj["hud_presets"])
        if "optical_dof" in obj and obj["optical_dof"] is not None:
            project.optical_dof = OpticalDof.from_dict(obj["optical_dof"])
        if "kill_feed" in obj and obj["kill_feed"] is not None:
            project.kill_feed = KillFeedConfig.from_dict(obj["kill_feed"])
        if "pov_smoothing" in obj and obj["pov_smoothing"] is not None:
            project.pov_smoothing = PovSmoothConfig.from_dict(obj["pov_smoothing"])
        if "physical_shake" in obj and obj["physical_shake"] is not None:
            project.physical_shake = PhysicalShakeConfig.from_dict(obj["physical_shake"])
        if "proj_follow_v2" in obj and obj["proj_follow_v2"] is not None:
            project.proj_follow_v2 = ProjFollowV2Settings.from_dict(obj["proj_follow_v2"])
        if "map_edits" in obj and obj["map_edits"] is not None:
            project.map_edits = MapEditsState.from_dict(obj["map_edits"])
        if "stage_map" in obj and obj["stage_map"] is not None:
            if not isinstance(obj["stage_map"], str):
                raise ValueError("Stage map name must be text")
            project.stage_map = obj["stage_map"].strip()
        if "session_mode" in obj and obj["session_mode"] is not None:
            if not isinstance(obj["session_mode"], str):
                raise ValueError("Session mode must be text")
            project.session_mode = obj["session_mode"].strip()
        if "exposure_pin" in obj and obj["exposure_pin"] is not None:
            project.exposure_pin = _finite(obj["exposure_pin"], "Exposure pin")
        if "stage_map_events_paused" in obj and obj["stage_map_events_paused"] is not None:
            if type(obj["stage_map_events_paused"]) is not bool:
                raise ValueError("Stage map events pause must be true or false")
            project.stage_map_events_paused = obj["stage_map_events_paused"]
        if "replay_hud_visible" in obj and obj["replay_hud_visible"] is not None:
            if type(obj["replay_hud_visible"]) is not bool:
                raise ValueError("Replay HUD visibility must be true or false")
            project.replay_hud_visible = obj["replay_hud_visible"]
        if "actor_look" in obj and obj["actor_look"] is not None:
            project.actor_look = ActorLookConfig.from_dict(obj["actor_look"])
        if "dxr_sun" in obj and obj["dxr_sun"] is not None:
            project.dxr_sun = DxrSunConfig.from_dict(obj["dxr_sun"])
        if project.proj_follow_v2.invert_map != project.map_edits.invert_map:
            inv = bool(project.proj_follow_v2.invert_map or project.map_edits.invert_map)
            project.proj_follow_v2 = project.proj_follow_v2.updated(invert_map=inv)
            project.map_edits = replace(project.map_edits, invert_map=inv).normalized()
        active = obj.get("active_camera", 0)
        if cameras or cuts or "active_camera" in obj:
            project.cameras = cameras
            project.camera_cuts = cuts
            project._validate_cameras_saved()
            if "active_camera" in obj:
                active_id = _camera_id(active, "Active camera")
                if active_id:
                    project = project.with_active_camera(active_id)
        project.validate()
        if version < TRACK_FORMAT_VERSION and project.interpolation == "track":
            raise ValueError("Track interpolation requires project version 15")
        if version < STAGE_FX_FORMAT_VERSION and project.anim_timeline.get("fx"):
            raise ValueError("Stage FX cues require project version 19")
        if version < VECTOR_FORMAT_VERSION and (
                any(name in CVAR_COMPONENTS for name in project.setup_values)
                or any(track.name in CVAR_COMPONENTS for track in project.tracks)):
            raise ValueError("Multi-component camera variables require project version 3")
        return project

    def _validate_cameras_saved(self) -> None:
        ids = [camera.id for camera in self.cameras]
        if self.camera_cuts and not ids:
            ids = [0]
        if ids and (ids[0] != 0 or ids != sorted(set(ids))):
            raise ValueError("Cameras must start with Cam A and have unique, ascending ids")

    def save(self, path: str | Path) -> None:
        import os
        import tempfile

        destination = Path(path)
        to_save = (replace(self, fx_filter=self.fx_filter.saved)
                   if isinstance(self.fx_filter, FxFilter) and self.fx_filter.solo
                   else self)
        encoded = (json.dumps(to_save.to_dict(), indent=2, ensure_ascii=False, allow_nan=False) + "\n").encode("utf-8")
        if len(encoded) > MAX_PROJECT_BYTES:
            raise ValueError("Project exceeds the 8 MiB file limit")
        destination.parent.mkdir(parents=True, exist_ok=True)
        temporary: str | None = None
        try:
            with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=f".{destination.name}.",
                                             suffix=".tmp", delete=False) as handle:
                temporary = handle.name
                handle.write(encoded)
                handle.flush()
                os.fsync(handle.fileno())
            replace_retrying(temporary, destination)
        finally:
            if temporary is not None:
                try:
                    Path(temporary).unlink(missing_ok=True)
                except OSError:
                    pass

    @classmethod
    def load(cls, path: str | Path) -> "Project":
        return cls.load_versioned(path)[0]

    @classmethod
    def load_versioned(cls, path: str | Path) -> tuple["Project", int]:
        def reject_constant(value: str) -> None:
            raise ValueError(f"Non-finite JSON number is not permitted: {value}")

        def unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
            result = {}
            for name, value in pairs:
                if name in result:
                    raise ValueError(f"Duplicate JSON field: {name}")
                result[name] = value
            return result

        with Path(path).open("rb") as handle:
            data = handle.read(MAX_PROJECT_BYTES + 1)
        if len(data) > MAX_PROJECT_BYTES:
            raise ValueError("Project exceeds the 8 MiB file limit")
        try:
            obj = json.loads(data.decode("utf-8-sig"), parse_constant=reject_constant,
                             object_pairs_hook=unique_object)
        except (UnicodeDecodeError, json.JSONDecodeError, RecursionError) as exc:
            raise ValueError(f"Invalid project JSON: {exc}") from exc
        return cls.from_dict(obj), obj["version"]


def _eval_samples_batch(samples: CameraChannelSamples, t_arr) -> Any:
    import numpy as np

    n_out = t_arr.shape[0]
    if n_out == 0:
        return np.empty(0, dtype=np.float64)
    times = samples.times
    values = samples.values
    if len(times) == 1:
        return np.full(n_out, values[0], dtype=np.float64)

    times_np = np.asarray(times, dtype=np.float64)
    values_np = np.asarray(values, dtype=np.float64)
    left = np.searchsorted(times_np, t_arr, side="right") - 1
    left = np.clip(left, 0, len(times) - 2)

    t0 = times_np[left]
    t1 = times_np[left + 1]
    v0 = values_np[left]
    v1 = values_np[left + 1]

    if samples.interpolation == "step":
        out = v0.copy()
    else:
        span = t1 - t0
        u = (t_arr - t0) / span
        if samples.interpolation == "linear" or (
                len(times) == 2 and samples.incoming_tangents is None):
            out = (1.0 - u) * v0 + u * v1
        else:
            tangents = samples.tangents
            if tangents is None:
                auto = _auto_tangents(times, values, samples.interpolation, samples.monotone)
                if auto is None:
                    out = (1.0 - u) * v0 + u * v1
                else:
                    tangents = tuple(auto)
            if tangents is not None:
                inc = np.asarray(
                    tangents if samples.incoming_tangents is None else samples.incoming_tangents,
                    dtype=np.float64,
                )
                out_t = np.asarray(
                    tangents if samples.outgoing_tangents is None else samples.outgoing_tangents,
                    dtype=np.float64,
                )
                u2 = u * u
                u3 = u2 * u
                out = (
                    (2.0 * u3 - 3.0 * u2 + 1.0) * v0
                    + (u3 - 2.0 * u2 + u) * span * out_t[left]
                    + (-2.0 * u3 + 3.0 * u2) * v1
                    + (u3 - u2) * span * inc[left + 1]
                )
                bad = ~np.isfinite(out)
                if np.any(bad):
                    out[bad] = (1.0 - u[bad]) * v0[bad] + u[bad] * v1[bad]
                if samples.monotone and samples.interpolation != "spline":
                    lo = np.minimum(v0, v1)
                    hi = np.maximum(v0, v1)
                    out = np.clip(out, lo, hi)

    out[t_arr <= times[0]] = values[0]
    out[t_arr >= times[-1]] = values[-1]

    if samples.eases is not None and samples.key_times is not None and len(samples.key_times) >= 2:
        kt = samples.key_times
        kv = samples.key_values
        kt_np = np.asarray(kt, dtype=np.float64)
        inside = (t_arr > kt[0]) & (t_arr < kt[-1])
        if np.any(inside):
            idxs = np.nonzero(inside)[0]
            k_left = np.searchsorted(kt_np, t_arr[idxs], side="right") - 1
            for pos, seg in zip(idxs.tolist(), k_left.tolist()):
                ease = samples.eases[seg]
                if ease is None:
                    continue
                u_val = (float(t_arr[pos]) - kt[seg]) / (kt[seg + 1] - kt[seg])
                progress = camera_ease_progress(ease, u_val)
                if samples.clamp_ease:
                    progress = min(1.0, max(0.0, progress))
                out[pos] = kv[seg] + (kv[seg + 1] - kv[seg]) * progress
    return out


class ProjectEvaluator:
    """Reusable evaluator compiled once from a validated :class:`Project`.

    Holds precomputed :class:`CameraChannelSamples`, pre-validated cvar tracks
    with precomputed tangents, and multicam spans/blends so repeated per-frame
    or batch evaluations avoid repeated ``Project.validate()`` and tangent
    recomputation.
    """

    def __init__(self, project: Project) -> None:
        project.validate()
        self.project = project
        self.multicam = bool(project.camera_cuts)
        self._setup_cvars: dict[str, CvarValue] = {
            name: validate_cvar_value(name, value)
            for name, value in project.setup_values.items()
        }

        compiled_tracks: list[tuple[str, tuple[float, ...], int, str, tuple[CameraChannelSamples, ...]]] = []
        for track in project.tracks:
            if not track.keys:
                continue
            key_times = tuple(float(k.time) for k in track.keys)
            values = [validate_cvar_value(track.name, k.value) for k in track.keys]
            count = CVAR_COMPONENTS.get(track.name, 1)
            interp = track.interpolation
            comps: list[CameraChannelSamples] = []
            if count == 1:
                comp_vals = tuple(float(v) for v in values)
                tangs = None
                if interp not in ("step", "linear") and len(key_times) > 2:
                    auto = _auto_tangents(key_times, comp_vals, interp, True)
                    tangs = tuple(auto) if auto is not None else None
                comps.append(CameraChannelSamples(key_times, comp_vals, interp, True, tangs))
            else:
                for i in range(count):
                    comp_vals = tuple(float(v[i]) for v in values)
                    tangs = None
                    if interp not in ("step", "linear") and len(key_times) > 2:
                        auto = _auto_tangents(key_times, comp_vals, interp, True)
                        tangs = tuple(auto) if auto is not None else None
                    comps.append(CameraChannelSamples(key_times, comp_vals, interp, True, tangs))
            compiled_tracks.append((track.name, key_times, count, interp, tuple(comps)))
        self._compiled_tracks = tuple(compiled_tracks)

        if not self.multicam:
            if not project.keyframes:
                raise ValueError("Add a camera keyframe before evaluating the shot")
            has_lens = any(k.lens_scale is not None for k in project.keyframes)
            self.fields = CAMERA_FIELDS + (("lens_scale",) if has_lens else ())
            track_table = (project._position_track_table(tuple(float(k.time) for k in project.keyframes))
                           if project.interpolation == "track" and len(project.keyframes) > 1
                           else _UNSET_TRACK)
            self._channels: tuple[tuple[str, CameraChannelSamples], ...] = tuple(
                (name, project._camera_channel_samples(name, _track_table=track_table))
                for name in self.fields
            )
            self._spans: tuple[tuple[float, float, int, float], ...] = ()
            self._span_begins: tuple[float, ...] = ()
            self._blends: dict[int, tuple] = {}
            self._cam_channels: dict[tuple[int, str], CameraChannelSamples | float] = {}
            self._blend_branches: dict[tuple[int, str], float] = {}
        else:
            spans = tuple(project.master_spans())
            if not spans:
                raise ValueError("Add a camera keyframe before evaluating the shot")
            self._spans = spans
            self._span_begins = tuple(s[0] for s in spans)
            blends_list = project.master_blends()
            self._blends = {b[0]: b for b in blends_list}
            self.fields = CAMERA_FIELDS + (("lens_scale",) if project.master_has_lens() else ())
            cam_ids = sorted({s[2] for s in spans} | {b[4] for b in blends_list})
            cam_channels: dict[tuple[int, str], CameraChannelSamples | float] = {}
            for cid in cam_ids:
                view = project.camera_view(cid)
                has_cam_lens = any(k.lens_scale is not None for k in view.keyframes)
                track_table = (view._position_track_table(tuple(float(k.time) for k in view.keyframes))
                               if view.interpolation == "track" and len(view.keyframes) > 1
                               else _UNSET_TRACK)
                for name in self.fields:
                    if name == "lens_scale" and not has_cam_lens:
                        cam_channels[(cid, name)] = float(channel_value(view.keyframes[0], "lens_scale"))
                    else:
                        cam_channels[(cid, name)] = view._camera_channel_samples(name, _track_table=track_table)
            self._cam_channels = cam_channels
            branches: dict[tuple[int, str], float] = {}
            for index, a, _b, _ease, out_cam, out_offset in blends_list:
                in_cam, in_offset = spans[index][2], spans[index][3]
                for name in ("yaw", "roll"):
                    out_s = cam_channels[(out_cam, name)]
                    in_s = cam_channels[(in_cam, name)]
                    out_v = out_s if isinstance(out_s, float) else out_s.evaluate(a + out_offset)
                    in_v = in_s if isinstance(in_s, float) else in_s.evaluate(a + in_offset)
                    branches[(index, name)] = math.floor((out_v - in_v + 180.0) / 360.0)
            self._blend_branches = branches
            self._channels = ()

    def evaluate_cvars(self, time: float) -> dict[str, CvarValue]:
        time = _finite(time, "Evaluation time")
        cvars = dict(self._setup_cvars)
        for name, _times, count, _interp, comps in self._compiled_tracks:
            if count == 1:
                cvars[name] = comps[0].evaluate(time)
            else:
                cvars[name] = tuple(comp.evaluate(time) for comp in comps)
        return cvars

    def _eval_cam_channel(self, cam: int, name: str, at: float) -> float:
        samples = self._cam_channels[(cam, name)]
        return samples if isinstance(samples, float) else samples.evaluate(at)

    def evaluate_pose(self, time: float) -> dict[str, float]:
        time = _finite(time, "Evaluation time")
        if not self.multicam:
            return {name: samples.evaluate(time) for name, samples in self._channels}
        spans = self._spans
        index = max(0, bisect_right(self._span_begins, time) - 1)
        _begin, end, cam, offset = spans[index]
        if index + 1 < len(spans) and time > end - CUT_HOLD:
            time = end - CUT_HOLD
        blend = self._blends.get(index)
        if blend is None or not blend[1] <= time < blend[2]:
            at = time + offset
            return {name: self._eval_cam_channel(cam, name, at) for name in self.fields}
        b_idx, a, b, ease, out_cam, out_offset = blend
        weight = blend_weight(ease, (time - a) / (b - a))
        out_at, in_at = time + out_offset, time + offset
        pose: dict[str, float] = {}
        for name in self.fields:
            outgoing = self._eval_cam_channel(out_cam, name, out_at)
            incoming = self._eval_cam_channel(cam, name, in_at)
            if name in ("yaw", "roll"):
                outgoing -= 360.0 * self._blend_branches[(b_idx, name)]
            pose[name] = outgoing + weight * (incoming - outgoing)
        return pose

    def evaluate(self, time: float) -> dict[str, Any]:
        result: dict[str, Any] = self.evaluate_pose(time)
        result["cvars"] = self.evaluate_cvars(time)
        return result

    def evaluate_batch(self, times: Iterable[float]) -> dict[str, Any]:
        """Vectorized NumPy evaluation over a sequence of shot timestamps.

        Returns a dict mapping each camera channel name to a 1D float64 ndarray
        plus ``"cvars"`` mapping each active cvar name to a 1D (scalar) or 2D
        (vector) float64 ndarray.
        """
        import numpy as np

        t_arr = np.asarray(list(times) if not isinstance(times, np.ndarray) else times, dtype=np.float64)
        if t_arr.ndim != 1:
            raise ValueError("Evaluation times must be a 1D sequence")
        if t_arr.size and not np.all(np.isfinite(t_arr)):
            raise ValueError("Evaluation time must be a finite number")

        n = t_arr.shape[0]
        result: dict[str, Any] = {}
        if not self.multicam:
            for name, samples in self._channels:
                result[name] = _eval_samples_batch(samples, t_arr)
        else:
            for name in self.fields:
                result[name] = np.empty(n, dtype=np.float64)
            if n:
                span_begins = np.asarray(self._span_begins, dtype=np.float64)
                span_idxs = np.maximum(0, np.searchsorted(span_begins, t_arr, side="right") - 1)
                n_spans = len(self._spans)
                for s_idx in np.unique(span_idxs).tolist():
                    mask = span_idxs == s_idx
                    _begin, end, cam, offset = self._spans[s_idx]
                    t_sub = t_arr[mask].copy()
                    if s_idx + 1 < n_spans:
                        t_sub = np.minimum(t_sub, end - CUT_HOLD)
                    in_at = t_sub + offset
                    for name in self.fields:
                        samples = self._cam_channels[(cam, name)]
                        if isinstance(samples, float):
                            result[name][mask] = samples
                        else:
                            result[name][mask] = _eval_samples_batch(samples, in_at)
                    blend = self._blends.get(s_idx)
                    if blend is not None:
                        b_idx, a, b, ease, out_cam, out_offset = blend
                        b_local = (t_sub >= a) & (t_sub < b)
                        if np.any(b_local):
                            pos_indices = np.nonzero(mask)[0][b_local]
                            t_b = t_sub[b_local]
                            u = np.clip((t_b - a) / (b - a), 0.0, 1.0)
                            if ease == "linear":
                                w = u
                            elif ease == "ease_in":
                                w = u * u
                            elif ease == "ease_out":
                                w = 1.0 - (1.0 - u) * (1.0 - u)
                            else:
                                w = u * u * (3.0 - 2.0 * u)
                            out_at = t_b + out_offset
                            for name in self.fields:
                                out_s = self._cam_channels[(out_cam, name)]
                                outgoing = (np.full(t_b.shape[0], out_s, dtype=np.float64)
                                            if isinstance(out_s, float)
                                            else _eval_samples_batch(out_s, out_at))
                                if name in ("yaw", "roll"):
                                    outgoing = outgoing - 360.0 * self._blend_branches[(b_idx, name)]
                                incoming = result[name][pos_indices]
                                result[name][pos_indices] = outgoing + w * (incoming - outgoing)

        cvars: dict[str, Any] = {}
        for name, val in self._setup_cvars.items():
            if isinstance(val, tuple):
                cvars[name] = np.broadcast_to(np.asarray(val, dtype=np.float64), (n, len(val))).copy()
            else:
                cvars[name] = np.full(n, float(val), dtype=np.float64)
        for name, _times, count, _interp, comps in self._compiled_tracks:
            if count == 1:
                cvars[name] = _eval_samples_batch(comps[0], t_arr)
            else:
                cvars[name] = np.column_stack([_eval_samples_batch(c, t_arr) for c in comps])
        result["cvars"] = cvars
        return result
