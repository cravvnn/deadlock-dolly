"""Riggable-character pose record: quick controls and sparse bone overrides.

A placed character carries an optional ``rig_pose``::

    {"preset": "idle",
     "controls": {"head_yaw": 25.0, "elbow_l": 90.0},
     "bones": {"9a3c12ef": [pitch, yaw, roll]}}

``preset`` picks the base layer the controls and overrides compose on:
``"idle"`` is the hero's bundled stand-idle pose (assets/rig_presets, from
DeadlockRigs), omitted for the bind pose so older shots load unchanged. It
travels as one DLYRIG01 row (``PRESET_KEY``) however many bones it moves; a
model without a bundled preset simply stays in its bind pose.

``controls`` are the Easy-tier sliders (degrees, clamped to each control's
range). ``bones`` are Deep-tier overrides keyed by the bone key the native
runtime derives from the skeleton's bone name (FNV-1a 32 over the lowercased
name with bit 31 set, as 8 lowercase hex digits), so the editor never needs
the model's skeleton to store a pose and a key stays valid for every build
that keeps the bone's name.

Angles are rotations about the character's model axes (+X forward, +Y left,
+Z up) at the bone pivot: positive pitch leans forward, positive yaw turns
left. The native solver (``native/src/dolly_rig_pose.cpp``) owns the meaning;
this module owns validation, clamping, editing and the DLYRIG01 rows.

Pure: no I/O, no engine access.
"""
from __future__ import annotations

import math
import re

# Order is the wire control id (native rig::Control); never reorder.
CONTROLS = (
    ("head_pitch", "Head pitch", -60.0, 60.0),
    ("head_yaw", "Head yaw", -80.0, 80.0),
    ("spine_bend", "Spine bend", -45.0, 60.0),
    ("spine_twist", "Spine twist", -60.0, 60.0),
    ("arm_l_raise", "L arm raise", -30.0, 160.0),
    ("arm_l_swing", "L arm swing", -80.0, 170.0),
    ("arm_r_raise", "R arm raise", -30.0, 160.0),
    ("arm_r_swing", "R arm swing", -80.0, 170.0),
    ("elbow_l", "L elbow bend", 0.0, 150.0),
    ("elbow_r", "R elbow bend", 0.0, 150.0),
    ("leg_l_stride", "L leg stride", -60.0, 100.0),
    ("leg_r_stride", "R leg stride", -60.0, 100.0),
    ("knee_l", "L knee bend", 0.0, 150.0),
    ("knee_r", "R knee bend", 0.0, 150.0),
)
CONTROL_IDS = tuple(row[0] for row in CONTROLS)
CONTROL_INDEX = {name: index for index, name in enumerate(CONTROL_IDS)}
CONTROL_RANGES = {row[0]: (row[2], row[3]) for row in CONTROLS}

BONE_ANGLE_LIMIT = 180.0
BONE_KEY_BIT = 0x80000000
# Base presets in native rig::Preset order (the wire value); "bind" is the
# default and is never stored.
PRESETS = ("bind", "idle")
PRESET_KEY = 0x100
MAX_BONES_PER_OBJECT = 64
# DLYRIG01 capacity shared by every placed object.
MAX_WIRE_ROWS = 152

_KEY_RE = re.compile(r"^[0-9a-f]{8}$")


def bone_key(name: str) -> int:
    """The runtime's key for a bone name (FNV-1a 32 of the lowercased name | bit 31)."""
    if not isinstance(name, str) or not name:
        raise ValueError("A bone name is required")
    value = 2166136261
    for char in name.encode("ascii", errors="strict").lower():
        value ^= char
        value = (value * 16777619) & 0xFFFFFFFF
    return value | BONE_KEY_BIT


def key_text(key: int) -> str:
    if isinstance(key, bool) or not isinstance(key, int) or not 0 <= key <= 0xFFFFFFFF \
            or not key & BONE_KEY_BIT:
        raise ValueError("A bone key must be a 32-bit value with bit 31 set")
    return f"{key:08x}"


def _finite(value, label):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def clamp_control(name: str, degrees) -> float:
    if name not in CONTROL_RANGES:
        raise ValueError("Unknown pose control")
    low, high = CONTROL_RANGES[name]
    return min(high, max(low, _finite(degrees, "Pose control")))


def validate(value, label: str = "Rig pose") -> dict:
    """A normalized copy of ``value`` (empty dict for no pose); raises on bad input.

    Zero controls and all-zero bone overrides are dropped, so an untouched
    character saves exactly like a prop.
    """
    if value is None or value == {}:
        return {}
    if not isinstance(value, dict) or set(value) - {"controls", "bones", "preset"}:
        raise ValueError(f"{label} must hold only a preset, controls and bones")
    preset = value.get("preset", "bind")
    if preset not in PRESETS:
        raise ValueError(f"{label} preset must be one of {', '.join(PRESETS)}")
    controls_in = value.get("controls", {})
    bones_in = value.get("bones", {})
    if not isinstance(controls_in, dict) or not isinstance(bones_in, dict):
        raise ValueError(f"{label} controls and bones must be objects")
    controls = {}
    for name, degrees in controls_in.items():
        if name not in CONTROL_RANGES:
            raise ValueError(f"{label} has an unknown control: {name}")
        degrees = _finite(degrees, f"{label} {name}")
        low, high = CONTROL_RANGES[name]
        if not low <= degrees <= high:
            raise ValueError(f"{label} {name} must be between {low:g} and {high:g}")
        if degrees:
            controls[name] = degrees
    if len(bones_in) > MAX_BONES_PER_OBJECT:
        raise ValueError(f"{label} can override at most {MAX_BONES_PER_OBJECT} bones")
    bones = {}
    for key, angles in bones_in.items():
        if not isinstance(key, str) or not _KEY_RE.match(key) or not int(key, 16) & BONE_KEY_BIT:
            raise ValueError(f"{label} has an invalid bone key")
        if not isinstance(angles, (list, tuple)) or len(angles) != 3:
            raise ValueError(f"{label} bone {key} must be pitch, yaw and roll")
        values = [_finite(v, f"{label} bone {key}") for v in angles]
        if any(abs(v) > BONE_ANGLE_LIMIT for v in values):
            raise ValueError(f"{label} bone angles must be within +/-{BONE_ANGLE_LIMIT:g}")
        if any(values):
            bones[key] = values
    result = {}
    if preset != "bind":
        result["preset"] = preset
    if controls:
        result["controls"] = {name: controls[name] for name in CONTROL_IDS if name in controls}
    if bones:
        result["bones"] = dict(sorted(bones.items()))
    return result


def wire_rows(pose: dict) -> list[tuple[int, float, float, float]]:
    """``(key, v0, v1, v2)`` DLYRIG01 rows for one validated pose.

    A non-bind preset is a single leading row whatever it moves.
    """
    rows = []
    preset = (pose or {}).get("preset", "bind")
    if preset != "bind":
        rows.append((PRESET_KEY, float(PRESETS.index(preset)), 0.0, 0.0))
    for name, degrees in (pose or {}).get("controls", {}).items():
        rows.append((CONTROL_INDEX[name], float(degrees), 0.0, 0.0))
    for key, angles in (pose or {}).get("bones", {}).items():
        rows.append((int(key, 16), float(angles[0]), float(angles[1]), float(angles[2])))
    return rows


def row_count(pose: dict) -> int:
    pose = pose or {}
    preset = 1 if pose.get("preset", "bind") != "bind" else 0
    return preset + len(pose.get("controls", {})) + len(pose.get("bones", {}))


def preset_of(pose: dict) -> str:
    """The pose's base preset name ("bind" when none is stored)."""
    return validate(pose).get("preset", "bind")


def with_preset(pose: dict, preset: str) -> dict:
    """A new pose with its base preset set; controls and overrides are kept."""
    if preset not in PRESETS:
        raise ValueError("Unknown pose preset")
    result = validate(pose)
    if preset == "bind":
        result.pop("preset", None)
    else:
        result["preset"] = preset
    return validate(result)


def with_control(pose: dict, name: str, degrees) -> dict:
    """A new pose with one quick control set (clamped); 0 removes it."""
    result = validate(pose)
    controls = dict(result.get("controls", {}))
    value = clamp_control(name, degrees)
    if value:
        controls[name] = value
    else:
        controls.pop(name, None)
    if controls:
        result["controls"] = controls
    else:
        result.pop("controls", None)
    return validate(result)


def with_bone(pose: dict, key: int, angles) -> dict:
    """A new pose with one bone override set (clamped); all-zero removes it."""
    result = validate(pose)
    text = key_text(key)
    if not isinstance(angles, (list, tuple)) or len(angles) != 3:
        raise ValueError("A bone override needs pitch, yaw and roll")
    values = [min(BONE_ANGLE_LIMIT, max(-BONE_ANGLE_LIMIT, _finite(v, "Bone angle")))
              for v in angles]
    bones = dict(result.get("bones", {}))
    if any(values):
        if text not in bones and len(bones) >= MAX_BONES_PER_OBJECT:
            raise ValueError(f"A character can override at most {MAX_BONES_PER_OBJECT} bones")
        bones[text] = values
    else:
        bones.pop(text, None)
    if bones:
        result["bones"] = bones
    else:
        result.pop("bones", None)
    return validate(result)


def without_bone(pose: dict, key: int) -> dict:
    return with_bone(pose, key, (0.0, 0.0, 0.0))


__all__ = [
    "BONE_ANGLE_LIMIT", "BONE_KEY_BIT", "CONTROLS", "CONTROL_IDS", "CONTROL_INDEX",
    "CONTROL_RANGES", "MAX_BONES_PER_OBJECT", "MAX_WIRE_ROWS", "PRESETS", "PRESET_KEY",
    "bone_key", "clamp_control", "key_text", "preset_of", "row_count", "validate",
    "wire_rows", "with_bone", "with_control", "with_preset", "without_bone",
]
