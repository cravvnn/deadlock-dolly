"""Cinematography pack: camera Look-At, rack-focus DOF, handheld shake and
viewport guides.

Pure and deterministic. Every evaluator here has a bit-for-bit (or ``< 1e-6``)
twin in ``native/include/dolly_cinema.hpp`` / ``native/src/dolly_cinema.cpp``;
``tests/test_cinema.py`` and ``native/tests/cinema_tests.cpp`` pin both sides
to the same reference values, so an authored AE / USD camera export matches
what native playback renders.

Order of application for one rendered frame at shot time ``phase``:

1. the authored camera path (and attach) is evaluated;
2. Look-At turns pitch / yaw toward the target (roll is kept);
3. the procedural shake adds a camera-local position offset and angle deltas,
   so the handheld feel survives while the camera tracks a target;
4. rack focus measures camera -> target and drives the Citadel focus distance.

Source conventions: +X forward at yaw 0, +Y at yaw 90, +Z up; positive pitch
looks down.
"""
from __future__ import annotations

import math
import struct
from dataclasses import dataclass, fields, replace
from typing import Any, Sequence

from . import phys_shake_wire
from .phys_shake_wire import (
    KNOCK_KINDS,
    KNOCK_LABELS,
    MAX_KNOCKS,
    PHYSICAL_RECIPES,
    PHYSICAL_SHAKE_DEFAULT,
    Knock,
    PhysicalShakeConfig,
    physical_recipe,
)


# Anchor ids are wire-stable: append only.
ANCHORS = ("origin", "pelvis", "chest", "head")
ANCHOR_LABELS = {"origin": "Origin", "pelvis": "Pelvis", "chest": "Chest", "head": "Head"}
ANCHOR_OFFSET_Z = {"origin": 0.0, "pelvis": 36.0, "chest": 52.0, "head": 66.0}

# Shake preset ids are wire-stable: append only.
SHAKE_PRESETS = ("off", "handheld", "breath", "walk", "impact")
SHAKE_LABELS = {"off": "Off", "handheld": "Handheld", "breath": "Breath", "walk": "Walk",
                "impact": "Impact"}

UID_MAX = 0xFFFFFFFF
REPLAY_HERO_UID_BIT = 0x80000000
WEIGHT_MIN, WEIGHT_MAX = 0.0, 1.0


def is_replay_hero_uid(uid: int) -> bool:
    return (isinstance(uid, int) and not isinstance(uid, bool)
            and (uid & REPLAY_HERO_UID_BIT) != 0 and (uid & ~REPLAY_HERO_UID_BIT) != 0)


def replay_hero_uid(entity_index: int) -> int:
    if not entity_index or entity_index < 0:
        return 0
    return REPLAY_HERO_UID_BIT | (int(entity_index) & ~REPLAY_HERO_UID_BIT)


def replay_hero_entity_index(uid: int) -> int:
    return (uid & ~REPLAY_HERO_UID_BIT) if is_replay_hero_uid(uid) else 0
OFFSET_LIMIT = 1000.0
FOCUS_OFFSET_MIN, FOCUS_OFFSET_MAX = -500.0, 500.0
SMOOTHING_MIN, SMOOTHING_MAX = 0.0, 2.0
INTENSITY_MIN, INTENSITY_MAX = 0.0, 3.0
SPEED_MIN, SPEED_MAX = 0.25, 4.0
SEED_MIN, SEED_MAX = 1, 9999
FOCUS_MIN, FOCUS_MAX = 1.0, 10000.0
MAX_SHAKE_KEYS = 16
SHAKE_KEY_TIME_MAX = 3600.0
SHAKE_KEY_OP_ADD = 10
SHAKE_KEY_OP_DELETE = 11
SHAKE_KEY_OP_CLEAR = 12


@dataclass(frozen=True)
class ShakeKey:
    time: float
    intensity: float
    speed: float = 1.0

    def validate(self) -> "ShakeKey":
        _number(self.time, "Shake key time", 0.0, SHAKE_KEY_TIME_MAX)
        _number(self.intensity, "Shake key intensity", INTENSITY_MIN, INTENSITY_MAX)
        _number(self.speed, "Shake key speed", SPEED_MIN, SPEED_MAX)
        return self


def _number(value, name, low, high) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{name} must be a finite number")
    if not low <= value <= high:
        raise ValueError(f"{name} must be between {low:g} and {high:g}")
    return float(value)


def _integer(value, name, low, high) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise ValueError(f"{name} must be a whole number between {low} and {high}")
    return value


@dataclass(frozen=True)
class CinemaSettings:
    look_at_uid: int = 0
    look_at_anchor: str = "head"
    look_at_weight: float = 1.0
    look_at_offset: tuple[float, float, float] = (0.0, 0.0, 0.0)
    focus_uid: int = 0
    focus_anchor: str = "head"
    focus_offset: float = 0.0
    focus_smoothing: float = 0.0
    shake_preset: str = "off"
    shake_intensity: float = 1.0
    shake_speed: float = 1.0
    shake_seed: int = 1
    shake_keys: tuple[ShakeKey, ...] = ()

    def validate(self) -> "CinemaSettings":
        _integer(self.look_at_uid, "Look-At target", 0, UID_MAX)
        if self.look_at_anchor not in ANCHORS:
            raise ValueError("Choose a Look-At anchor")
        _number(self.look_at_weight, "Look-At blend", WEIGHT_MIN, WEIGHT_MAX)
        if not isinstance(self.look_at_offset, tuple) or len(self.look_at_offset) != 3:
            raise ValueError("Look-At offset must be three numbers")
        for value in self.look_at_offset:
            _number(value, "Look-At offset", -OFFSET_LIMIT, OFFSET_LIMIT)
        _integer(self.focus_uid, "Focus target", 0, UID_MAX)
        if self.focus_anchor not in ANCHORS:
            raise ValueError("Choose a focus anchor")
        _number(self.focus_offset, "Focus offset", FOCUS_OFFSET_MIN, FOCUS_OFFSET_MAX)
        _number(self.focus_smoothing, "Focus pull smoothing", SMOOTHING_MIN, SMOOTHING_MAX)
        if self.shake_preset not in SHAKE_PRESETS:
            raise ValueError("Choose a camera shake preset")
        _number(self.shake_intensity, "Shake intensity", INTENSITY_MIN, INTENSITY_MAX)
        _number(self.shake_speed, "Shake speed", SPEED_MIN, SPEED_MAX)
        _integer(self.shake_seed, "Shake seed", SEED_MIN, SEED_MAX)
        if not isinstance(self.shake_keys, tuple) or len(self.shake_keys) > MAX_SHAKE_KEYS:
            raise ValueError(f"Shake keys must be a tuple of at most {MAX_SHAKE_KEYS} entries")
        prev_t = -1.0
        for key in self.shake_keys:
            if not isinstance(key, ShakeKey):
                raise ValueError("Each shake key must be a ShakeKey")
            key.validate()
            if prev_t >= 0.0 and key.time <= prev_t:
                raise ValueError("Shake keys must have strictly increasing times")
            prev_t = key.time
        return self

    @property
    def look_at_enabled(self) -> bool:
        return self.look_at_uid != 0 and self.look_at_weight > 0.0

    @property
    def focus_enabled(self) -> bool:
        return self.focus_uid != 0

    @property
    def shake_enabled(self) -> bool:
        if self.shake_preset == "off":
            return False
        if not self.shake_keys:
            return self.shake_intensity > 0.0
        return any(k.intensity > 0.0 for k in self.shake_keys)

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        out = {"look_at_uid": self.look_at_uid, "look_at_anchor": self.look_at_anchor,
               "look_at_weight": self.look_at_weight,
               "look_at_offset": [float(v) for v in self.look_at_offset],
               "focus_uid": self.focus_uid, "focus_anchor": self.focus_anchor,
               "focus_offset": self.focus_offset, "focus_smoothing": self.focus_smoothing,
               "shake_preset": self.shake_preset, "shake_intensity": self.shake_intensity,
               "shake_speed": self.shake_speed, "shake_seed": self.shake_seed}
        if self.shake_keys:
            out["shake_keys"] = [
                [float(k.time), float(k.intensity), float(k.speed)] for k in self.shake_keys
            ]
        return out

    @classmethod
    def from_dict(cls, value) -> "CinemaSettings":
        if not isinstance(value, dict):
            raise ValueError("Cinematography settings must be an object")
        names = {item.name for item in _FIELDS}
        unknown = set(value) - names
        if unknown:
            raise ValueError("Unknown cinematography setting: " + sorted(unknown)[0])
        data = dict(value)
        if "look_at_offset" in data:
            offset = data["look_at_offset"]
            if not isinstance(offset, (list, tuple)) or len(offset) != 3:
                raise ValueError("Look-At offset must be three numbers")
            data["look_at_offset"] = tuple(offset)
        for name in ("look_at_weight", "focus_offset", "focus_smoothing", "shake_intensity",
                     "shake_speed"):
            if name in data and type(data[name]) is int:
                data[name] = float(data[name])
        if "look_at_offset" in data:
            data["look_at_offset"] = tuple(float(v) if type(v) is int else v
                                           for v in data["look_at_offset"])
        if "shake_keys" in data:
            raw_keys = data["shake_keys"]
            if not isinstance(raw_keys, (list, tuple)) or len(raw_keys) > MAX_SHAKE_KEYS:
                raise ValueError(f"Shake keys must be a list of at most {MAX_SHAKE_KEYS} entries")
            parsed_keys = []
            for item in raw_keys:
                if isinstance(item, ShakeKey):
                    parsed_keys.append(item)
                elif isinstance(item, (list, tuple)) and len(item) in (2, 3):
                    t = float(item[0]) if type(item[0]) is int else item[0]
                    inten = float(item[1]) if type(item[1]) is int else item[1]
                    spd = (float(item[2]) if type(item[2]) is int else item[2]) if len(item) == 3 else 1.0
                    parsed_keys.append(ShakeKey(t, inten, spd))
                else:
                    raise ValueError("Each shake key must be [time, intensity, speed]")
            data["shake_keys"] = tuple(parsed_keys)
        return cls(**data).validate()


_FIELDS = fields(CinemaSettings)
CINEMA_DEFAULT = CinemaSettings()


def prune(settings: CinemaSettings, objects) -> CinemaSettings:
    uids = {getattr(obj, "uid", 0) for obj in objects or ()}
    changes = {}
    if settings.look_at_uid and not is_replay_hero_uid(settings.look_at_uid) \
            and settings.look_at_uid not in uids:
        changes["look_at_uid"] = 0
    if settings.focus_uid and not is_replay_hero_uid(settings.focus_uid) \
            and settings.focus_uid not in uids:
        changes["focus_uid"] = 0
    return replace(settings, **changes) if changes else settings


def summary(settings: CinemaSettings) -> str:
    """Right-aligned badge of the Camera drawer's Cinematography disclosure."""
    parts = []
    if settings.look_at_uid:
        parts.append("Look-At")
    if settings.shake_preset != "off":
        parts.append(SHAKE_LABELS[settings.shake_preset])
    return " · ".join(parts) or "Off"


_M32 = 0xFFFFFFFF
OCTAVE_FREQS = (1.0, 2.03, 4.17)
OCTAVE_WEIGHTS = (1.0, 0.45, 0.20)
OCTAVE_NORM = 1.65
SHAKE_CHANNELS = 6
SHAKE_TABLE = {
    "off": (0.0, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0)),
    "handheld": (1.1, (0.6, 0.9, 0.7), (0.45, 0.55, 0.35)),
    "breath": (0.32, (0.15, 0.2, 0.9), (0.35, 0.15, 0.12)),
    "walk": (1.9, (0.4, 1.4, 2.2), (0.6, 0.5, 0.85)),
    "impact": (6.5, (1.8, 2.2, 2.0), (1.4, 1.2, 1.6)),
}
WALK_BOB = 0.55
WALK_SWAY = 0.45


def splitmix32(value: int) -> int:
    z = (value + 0x9E3779B9) & _M32
    z = ((z ^ (z >> 16)) * 0x85EBCA6B) & _M32
    z = ((z ^ (z >> 13)) * 0xC2B2AE35) & _M32
    return z ^ (z >> 16)


def channel_salt(channel: int, octave: int) -> int:
    return ((channel * 3 + octave + 1) * 0x27D4EB2D) & _M32


def _lattice(cell: int, salt: int, seed_hash: int) -> float:
    return splitmix32((cell & _M32) ^ salt ^ seed_hash) / 4294967295.0 * 2.0 - 1.0


def value_noise(x: float, salt: int, seed_hash: int) -> float:
    cell = math.floor(x)
    f = x - cell
    u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0)
    a = _lattice(int(cell), salt, seed_hash)
    b = _lattice(int(cell) + 1, salt, seed_hash)
    return a + (b - a) * u


def fbm(t: float, channel: int, seed: int, base: float) -> float:
    seed_hash = splitmix32(seed & _M32)
    total = 0.0
    for octave in range(3):
        total += OCTAVE_WEIGHTS[octave] * value_noise(
            t * base * OCTAVE_FREQS[octave], channel_salt(channel, octave), seed_hash)
    return total / OCTAVE_NORM


def evaluate_shake(preset: str, intensity: float, speed: float, seed: int,
                   t: float) -> tuple[float, ...]:
    if preset not in SHAKE_TABLE:
        raise ValueError("Choose a camera shake preset")
    base, position, rotation = SHAKE_TABLE[preset]
    if preset == "off" or not intensity > 0.0 or not math.isfinite(t) \
            or not math.isfinite(speed):
        return (0.0,) * SHAKE_CHANNELS
    ts = t * speed
    if not math.isfinite(ts):
        return (0.0,) * SHAKE_CHANNELS
    amplitudes = position + rotation
    values = [fbm(ts, channel, seed, base) for channel in range(SHAKE_CHANNELS)]
    if preset == "walk":
        bob = WALK_BOB * math.sin(2.0 * math.pi * base * ts)
        sway = WALK_SWAY * math.sin(math.pi * base * ts)
        values[2] += bob
        values[0] += sway
        values[5] += sway
    return tuple(values[i] * amplitudes[i] * intensity for i in range(SHAKE_CHANNELS))


def angle_vectors(pitch: float, yaw: float, roll: float):
    sp, cp = math.sin(math.radians(pitch)), math.cos(math.radians(pitch))
    sy, cy = math.sin(math.radians(yaw)), math.cos(math.radians(yaw))
    sr, cr = math.sin(math.radians(roll)), math.cos(math.radians(roll))
    forward = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return forward, right, up


def apply_shake(position, angles, offsets):
    dx, dy, dz, dp, dw, dr = offsets
    forward, right, up = angle_vectors(*angles)
    xyz = tuple(position[i] + right[i] * dx + forward[i] * dy + up[i] * dz for i in range(3))
    return xyz, (angles[0] + dp, angles[1] + dw, angles[2] + dr)


def wrap180(value: float) -> float:
    return value - 360.0 * math.floor((value + 180.0) / 360.0)


def apply_look_at(position, angles, target, weight: float):
    dx, dy, dz = (target[i] - position[i] for i in range(3))
    horiz = math.hypot(dx, dy)
    if horiz < 1e-4 and abs(dz) < 1e-4:
        return tuple(angles)
    pitch, yaw, roll = angles
    aim_pitch = math.degrees(math.atan2(-dz, horiz))
    out_pitch = pitch + wrap180(aim_pitch - pitch) * weight
    if horiz >= 1e-4:
        aim_yaw = math.degrees(math.atan2(dy, dx))
        out_yaw = yaw + wrap180(aim_yaw - yaw) * weight
    else:
        out_yaw = yaw
    return (out_pitch, out_yaw, roll)


def rack_focus_distance(camera, target, offset: float) -> float:
    distance = math.sqrt(sum((target[i] - camera[i]) ** 2 for i in range(3)))
    return min(FOCUS_MAX, max(FOCUS_MIN, distance + offset))


@dataclass
class RackFocusFilter:
    state: float = 0.0
    primed: bool = False

    def reset(self) -> None:
        self.state, self.primed = 0.0, False

    def sample(self, raw: float, dt: float, smoothing: float) -> float:
        if smoothing <= 0.0 or not self.primed or not math.isfinite(dt) or dt < 0.0:
            self.state = raw
        elif dt > 0.0:
            self.state += (raw - self.state) * (1.0 - math.exp(-dt / smoothing))
        self.primed = True
        return self.state


def find_object(objects, uid: int):
    if not uid:
        return None
    return next((obj for obj in objects or () if getattr(obj, "uid", 0) == uid), None)


def anchor_position(project, uid: int, anchor: str, phase: float):
    obj = find_object(getattr(project, "objects", ()), uid)
    if obj is None:
        return None
    position, scale = list(obj.position), float(obj.scale)
    timeline = getattr(project, "anim_timeline", None) or {}
    if timeline:
        from . import anim_timeline
        moved = anim_timeline.evaluate_move(timeline, uid, phase)
        if moved is not None:
            position, scale = list(moved["position"]), float(moved["scale"])
    if getattr(obj, "is_character", False):
        position[2] += ANCHOR_OFFSET_Z[anchor] * scale
    return (float(position[0]), float(position[1]), float(position[2]))


def look_at_target(project, settings: CinemaSettings, phase: float):
    if not settings.look_at_uid:
        return None
    anchor = anchor_position(project, settings.look_at_uid, settings.look_at_anchor, phase)
    if anchor is None:
        return None
    return tuple(anchor[i] + settings.look_at_offset[i] for i in range(3))


def focus_target(project, settings: CinemaSettings, phase: float):
    if not settings.focus_uid:
        return None
    return anchor_position(project, settings.focus_uid, settings.focus_anchor, phase)


def sample_shake_params(settings: CinemaSettings, t: float) -> tuple[float, float]:
    keys = settings.shake_keys
    if not keys or not math.isfinite(t):
        return float(settings.shake_intensity), float(settings.shake_speed)
    if len(keys) == 1 or t <= keys[0].time:
        return float(keys[0].intensity), float(keys[0].speed)
    if t >= keys[-1].time:
        return float(keys[-1].intensity), float(keys[-1].speed)
    for i in range(len(keys) - 1):
        a, b = keys[i], keys[i + 1]
        if t <= b.time:
            span = b.time - a.time
            u = max(0.0, min(1.0, (t - a.time) / span)) if span > 1e-9 else 0.0
            smooth = u * u * (3.0 - 2.0 * u)
            return (a.intensity + (b.intensity - a.intensity) * smooth,
                    a.speed + (b.speed - a.speed) * smooth)
    return float(keys[-1].intensity), float(keys[-1].speed)


def evaluate_settings_shake(settings: CinemaSettings, t: float) -> tuple[float, ...]:
    if settings.shake_preset == "off":
        return (0.0,) * SHAKE_CHANNELS
    intensity, speed = sample_shake_params(settings, t)
    return evaluate_shake(settings.shake_preset, intensity, speed, settings.shake_seed, t)


_SWAY_AMP = (1.05, 0.75, 0.65, 0.55, 0.85, 0.45)
_HANDS_AMP = (0.35, 0.45, 0.35, 0.50, 0.45, 0.32)
_RATTLE_AMP = (1.6, 1.4, 1.8, 1.75, 1.45, 2.25)


@dataclass
class PhysicalSpringFilter:
    """3-axis 2nd-order spring-damper filter for optional multi-frame momentum ringout.

    Exact twin of ``dolly::cinema::PhysicalSpringFilter`` in C++.
    """

    pos: list[float] | None = None
    vel: list[float] | None = None
    primed: bool = False

    def reset(self) -> None:
        self.pos = [0.0, 0.0, 0.0]
        self.vel = [0.0, 0.0, 0.0]
        self.primed = False

    def step(
        self,
        raw_accel: Sequence[float],
        dt: float,
        weight_kg: float = 2.5,
    ) -> tuple[float, float, float]:
        if self.pos is None or self.vel is None:
            self.pos = [0.0, 0.0, 0.0]
            self.vel = [0.0, 0.0, 0.0]
        ax, ay, az = float(raw_accel[0]), float(raw_accel[1]), float(raw_accel[2])
        if not (math.isfinite(ax) and math.isfinite(ay) and math.isfinite(az)):
            ax, ay, az = 0.0, 0.0, 0.0
        if not self.primed or not math.isfinite(dt) or dt < 0.0 or dt > 0.5:
            self.pos = [ax, ay, az]
            self.vel = [0.0, 0.0, 0.0]
            self.primed = True
            return (ax, ay, az)
        if dt == 0.0:
            return (self.pos[0], self.pos[1], self.pos[2])

        w = max(0.2, min(25.0, float(weight_kg))) if math.isfinite(weight_kg) else 2.5
        mass_ratio = w / 2.5
        wn = 2.0 * math.pi * (3.2 * (mass_ratio ** -0.35))
        zeta = max(0.55, min(0.95, 0.62 + 0.08 * mass_ratio))
        wn2 = wn * wn
        damp = 2.0 * zeta * wn

        substeps = max(1, int(math.ceil(dt * 240.0)))
        h = dt / substeps
        target = (ax, ay, az)
        for _ in range(substeps):
            for c in range(3):
                acc = wn2 * (target[c] - self.pos[c]) - damp * self.vel[c]
                self.vel[c] += acc * h
                self.pos[c] += self.vel[c] * h
        return (self.pos[0], self.pos[1], self.pos[2])


def evaluate_physical_shake(
    cfg: PhysicalShakeConfig,
    t: float,
    fov_deg: float = 90.0,
    ground_speed: float = 0.0,
    vel_accel: Sequence[float] | None = None,
) -> tuple[float, float, float, float, float, float]:
    """Evaluate unified physical rig shake + timeline knocks at time ``t``.

    Bit-exact (``< 1e-6``) twin of ``dolly::cinema::evaluate_physical_shake`` in C++.
    Returns ``(dx_right, dy_forward, dz_up, dpitch, dyaw, droll)``.
    """
    if not isinstance(cfg, PhysicalShakeConfig):
        cfg = PhysicalShakeConfig.from_dict(cfg)
    if not cfg.active or not math.isfinite(t):
        return (0.0, 0.0, 0.0, 0.0, 0.0, 0.0)

    fov_clamped = max(5.0, min(170.0, float(fov_deg))) if math.isfinite(fov_deg) else 90.0
    fov_rot_scale = math.tan(math.radians(fov_clamped) * 0.5) if cfg.match_fov else 1.0

    mass_ratio = max(0.2, min(25.0, float(cfg.weight_kg))) / 2.5
    freq_scale = mass_ratio ** -0.35
    hf_damp = mass_ratio ** -0.45
    inertia_gain = mass_ratio ** 0.40
    seed = max(1, min(9999, int(cfg.seed)))
    roll_scale = float(cfg.roll)
    out = [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]

    # 1. Ambient handheld rig layers (sway, hands, breathing), scaled by amount.
    if cfg.amount > 1e-6:
        if cfg.sway > 1e-6:
            scale = cfg.amount * cfg.sway
            sway_base = 0.38 * freq_scale
            for c in range(6):
                mult = roll_scale if c == 5 else 1.0
                out[c] += fbm(t, c, seed, sway_base) * _SWAY_AMP[c] * scale * mult

        if cfg.hands > 1e-6:
            scale = cfg.amount * cfg.hands * hf_damp
            hands_base = 2.35 * freq_scale
            for c in range(6):
                mult = roll_scale if c == 5 else 1.0
                out[c] += fbm(t, 6 + c, seed, hands_base) * _HANDS_AMP[c] * scale * mult

        if cfg.breathing > 1e-6:
            breath_hz = 0.26 * (0.85 + 0.15 * freq_scale)
            phase0 = (splitmix32((seed ^ 0x42525448) & _M32) / 4294967295.0) * 2.0 * math.pi
            ang = 2.0 * math.pi * breath_hz * t + phase0
            wave = 0.80 * math.sin(ang) + 0.20 * math.sin(2.0 * ang - 0.5)
            drift = 0.25 * fbm(t, 12, seed, 0.18)
            b = cfg.amount * cfg.breathing
            out[0] += b * 0.12 * drift
            out[1] += b * 0.18 * (wave * 0.35 + drift)
            out[2] += b * 0.95 * (wave + 0.30 * drift)
            out[3] += b * 0.42 * (-wave + 0.20 * fbm(t, 15, seed, 0.22))
            out[4] += b * 0.14 * fbm(t, 16, seed, 0.22)
            out[5] += b * 0.16 * (0.5 * math.sin(0.5 * ang) + 0.5 * fbm(t, 17, seed, 0.22)) * roll_scale

    # 2. Ground-speed footstep gait layer.
    gs = float(ground_speed) if math.isfinite(ground_speed) and ground_speed > 0.0 else 0.0
    if cfg.steps > 1e-6 and gs > 1.0:
        speed_norm = max(0.0, min(2.5, gs / 280.0))
        g = max(0.0, min(1.0, (gs - 1.0) / 44.0))
        gate = g * g * (3.0 - 2.0 * g)
        amp = cfg.steps * gate * min(speed_norm, 2.0)
        step_hz = (1.45 + 0.55 * min(speed_norm, 1.8)) * (0.85 + 0.15 * freq_scale)
        phase = 2.0 * math.pi * step_hz * t
        bob = math.sin(2.0 * phase) - 0.22 * math.cos(4.0 * phase)
        lat = math.sin(phase)
        nod = math.cos(2.0 * phase)
        out[0] += amp * (0.95 * lat + 0.25 * fbm(t, 18, seed, step_hz))
        out[1] += amp * (0.55 * math.cos(2.0 * phase) + 0.25 * fbm(t, 19, seed, step_hz))
        out[2] += amp * (1.85 * bob + 0.20 * fbm(t, 20, seed, step_hz))
        out[3] += amp * (0.52 * nod + 0.18 * fbm(t, 21, seed, step_hz))
        out[4] += amp * (0.28 * lat + 0.15 * fbm(t, 22, seed, step_hz))
        out[5] += amp * (0.72 * lat + 0.20 * fbm(t, 23, seed, step_hz)) * roll_scale

    # 3. Momentum / inertia lag from camera-local acceleration (right, forward, up).
    if cfg.momentum > 1e-6 and vel_accel is not None and len(vel_accel) >= 3:
        ax, ay, az = float(vel_accel[0]), float(vel_accel[1]), float(vel_accel[2])
        if math.isfinite(ax) and math.isfinite(ay) and math.isfinite(az):
            sx = math.tanh(ax / 420.0)
            sy = math.tanh(ay / 420.0)
            sz = math.tanh(az / 420.0)
            m = cfg.momentum * inertia_gain
            out[0] += -m * 2.20 * sx
            out[1] += -m * 2.60 * sy
            out[2] += -m * 2.00 * sz
            out[3] += m * (-2.10 * sy + 1.45 * sz)
            out[4] += m * (-1.35 * sx)
            out[5] += m * (2.40 * sx)

    # 4. Discrete timeline Knock impulses (Rattle, Push, Jolt).
    wn_k = 2.0 * math.pi * (5.2 * freq_scale)
    for knock in cfg.knocks[:MAX_KNOCKS]:
        dt = t - knock.time
        if dt < 0.0 or dt > knock.duration or not (knock.strength > 0.0) or not (knock.duration >= 0.05):
            continue
        u = dt / knock.duration
        tail = 1.0 - u
        kseed = max(1, min(9999, int(knock.seed)))
        dir_x = (splitmix32((kseed ^ 0x51A10001) & _M32) / 4294967295.0) * 2.0 - 1.0
        dir_y = (splitmix32((kseed ^ 0x51A10002) & _M32) / 4294967295.0) * 2.0 - 1.0
        dir_z = (splitmix32((kseed ^ 0x51A10003) & _M32) / 4294967295.0) * 2.0 - 1.0
        dir_roll = 1.0 if dir_x >= 0.0 else -1.0

        if knock.kind == "rattle":
            attack = (u / 0.06) if u < 0.06 else 1.0
            env = attack * math.exp(-4.2 * u) * tail * knock.strength * (0.45 + 0.55 * hf_damp)
            rattle_hz = 12.5 * freq_scale
            for c in range(6):
                noise = fbm(dt, 24 + c, kseed, rattle_hz)
                ring = math.sin(2.0 * math.pi * (rattle_hz * (1.0 + 0.09 * c)) * dt + c * 1.1)
                out[c] += env * _RATTLE_AMP[c] * (0.65 * noise + 0.35 * ring)
        elif knock.kind == "push":
            pulse = (u / 0.18) * math.exp(1.0 - u / 0.18) * tail
            rebound = math.cos(2.0 * math.pi * (1.15 * freq_scale) * dt)
            env = pulse * (0.78 + 0.22 * rebound) * knock.strength
            out[0] += env * 4.20 * dir_x
            out[1] += env * 3.60 * dir_y
            out[2] += env * 2.40 * (0.45 + 0.55 * dir_z)
            out[3] += env * (2.60 * (0.55 + 0.45 * dir_z) + 0.45 * fbm(dt, 27, kseed, 2.2))
            out[4] += env * (2.30 * dir_x + 0.35 * fbm(dt, 28, kseed, 2.2))
            out[5] += env * (3.10 * dir_roll)
        elif knock.kind == "jolt":
            snap = math.sin(0.5 * math.pi * (u / 0.04)) if u < 0.04 else 1.0
            decay = snap * math.exp(-5.8 * u) * tail * knock.strength
            spring = math.cos(wn_k * dt)
            out[0] += decay * (1.85 * dir_x * spring + 0.65 * fbm(dt, 24, kseed, 9.0))
            out[1] += decay * (-2.40 * spring + 0.55 * fbm(dt, 25, kseed, 9.0))
            out[2] += decay * (-3.20 * spring + 0.80 * fbm(dt, 26, kseed, 9.0))
            out[3] += decay * (3.60 * spring + 0.85 * fbm(dt, 27, kseed, 10.0))
            out[4] += decay * (2.10 * dir_x * spring + 0.70 * fbm(dt, 28, kseed, 10.0))
            out[5] += decay * (3.80 * dir_roll * spring + 0.90 * fbm(dt, 29, kseed, 10.0))

    # 5. Apply Match FOV optical scaling to rotational channels.
    out[3] *= fov_rot_scale
    out[4] *= fov_rot_scale
    out[5] *= fov_rot_scale
    return (out[0], out[1], out[2], out[3], out[4], out[5])


def apply_camera(project, settings: CinemaSettings, phase: float, position, angles):
    angles = tuple(angles)
    position = tuple(position)
    if settings.look_at_enabled:
        target = look_at_target(project, settings, phase)
        if target is not None:
            angles = apply_look_at(position, angles, target, settings.look_at_weight)
    if settings.shake_enabled:
        offsets = evaluate_settings_shake(settings, phase)
        position, angles = apply_shake(position, angles, offsets)
    return position, angles


# -- Wire -------------------------------------------------------------------------

# EditorCinemaConfig (also embedded in a DLYSHOT4 native shot): packed, LE.
CINEMA_MAGIC = b"DLYCINE1"
CINEMA_ABI = 1
CINEMA_WIRE = struct.Struct("<8s5I4f2I2fI2fI")
CINEMA_BYTES = CINEMA_WIRE.size
CINEMA_OFFSET = 2 * 1024 * 1024 + 60128

# Optional keyframeable shake block immediately after DLYCINE1 (60204..60412).
SHAKE_KEYS_MAGIC = b"DLYSHK1\0"
SHAKE_KEYS_ABI = 1
SHAKE_KEYS_HEADER = struct.Struct("<8sIHH")
SHAKE_KEY_ENTRY = struct.Struct("<3f")
SHAKE_KEYS_BYTES = SHAKE_KEYS_HEADER.size + MAX_SHAKE_KEYS * SHAKE_KEY_ENTRY.size
SHAKE_KEYS_OFFSET = 2 * 1024 * 1024 + 60204


def pack_shake_keys(sequence: int, settings: CinemaSettings, *, fixed_size: bool = True) -> bytes:
    """Pack ``DLYSHK1`` shake keyframes (fixed 208 B for mapping or compact for DLYSHOT4)."""
    settings.validate()
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= _M32:
        raise ValueError("Shake keys sequence must be an unsigned 32-bit number")
    keys = settings.shake_keys
    buf = bytearray(SHAKE_KEYS_HEADER.pack(SHAKE_KEYS_MAGIC, sequence, SHAKE_KEYS_ABI, len(keys)))
    for key in keys:
        buf.extend(SHAKE_KEY_ENTRY.pack(float(key.time), float(key.intensity), float(key.speed)))
    if fixed_size:
        for _ in range(MAX_SHAKE_KEYS - len(keys)):
            buf.extend(SHAKE_KEY_ENTRY.pack(0.0, 0.0, 0.0))
    return bytes(buf)


def unpack_shake_keys(data: bytes) -> tuple[ShakeKey, ...]:
    if len(data) < SHAKE_KEYS_HEADER.size:
        raise ValueError("Shake keys block is too small")
    magic, _seq, abi, count = SHAKE_KEYS_HEADER.unpack_from(data, 0)
    if magic != SHAKE_KEYS_MAGIC or abi != SHAKE_KEYS_ABI or count > MAX_SHAKE_KEYS:
        raise ValueError("Shake keys block does not match this build")
    need = SHAKE_KEYS_HEADER.size + count * SHAKE_KEY_ENTRY.size
    if len(data) not in (need, SHAKE_KEYS_BYTES):
        raise ValueError("Shake keys block has the wrong size")
    keys = []
    for i in range(count):
        t, inten, spd = SHAKE_KEY_ENTRY.unpack_from(
            data, SHAKE_KEYS_HEADER.size + i * SHAKE_KEY_ENTRY.size)
        keys.append(ShakeKey(float(t), float(inten), float(spd)).validate())
    return tuple(keys)


def pack(sequence: int, settings: CinemaSettings) -> bytes:
    settings.validate()
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= _M32:
        raise ValueError("Cinema sequence must be an unsigned 32-bit number")
    return CINEMA_WIRE.pack(
        CINEMA_MAGIC, sequence, CINEMA_ABI, 0, settings.look_at_uid,
        ANCHORS.index(settings.look_at_anchor), settings.look_at_weight, *settings.look_at_offset,
        settings.focus_uid, ANCHORS.index(settings.focus_anchor), settings.focus_offset,
        settings.focus_smoothing, SHAKE_PRESETS.index(settings.shake_preset),
        settings.shake_intensity, settings.shake_speed, settings.shake_seed)


def pack_shot_cinema(settings: CinemaSettings) -> bytes:
    """Pack DLYCINE1 plus optional compact DLYSHK1 tail for DLYSHOT4 playback."""
    base = pack(0, settings)
    if not settings.shake_keys:
        return base
    return base + pack_shake_keys(0, settings, fixed_size=False)


def unpack(data: bytes) -> CinemaSettings:
    if len(data) < CINEMA_BYTES:
        raise ValueError("Cinema block has the wrong size")
    (magic, _sequence, abi, flags, look_uid, look_anchor, weight, ox, oy, oz, focus_uid,
     focus_anchor, focus_offset, smoothing, preset, intensity, speed, seed) = CINEMA_WIRE.unpack_from(data, 0)
    if magic != CINEMA_MAGIC or abi != CINEMA_ABI or flags or look_anchor >= len(ANCHORS) \
            or focus_anchor >= len(ANCHORS) or preset >= len(SHAKE_PRESETS):
        raise ValueError("Cinema block does not match this build")
    shake_keys: tuple[ShakeKey, ...] = ()
    if len(data) > CINEMA_BYTES:
        shake_keys = unpack_shake_keys(data[CINEMA_BYTES:])
    return CinemaSettings(look_uid, ANCHORS[look_anchor], weight, (ox, oy, oz), focus_uid,
                          ANCHORS[focus_anchor], focus_offset, smoothing, SHAKE_PRESETS[preset],
                          intensity, speed, seed, shake_keys).validate()


# -- Viewport guides (DLYGRID1 flags) ----------------------------------------------

GUIDE_THIRDS = 0x1
GUIDE_CROSS = 0x2
GUIDE_SAFE = 0x4
GUIDE_BITS = GUIDE_THIRDS | GUIDE_CROSS | GUIDE_SAFE
FRAMING_EXTENDED = 0x8000
ASPECT_SHIFT, ASPECT_MASK = 4, 0x7
OPACITY_SHIFT, OPACITY_MASK = 8, 0x7F
SOCIAL_SHIFT, SOCIAL_MASK = 16, 0x3
SOCIAL_SAFE_PRESETS = ("Off", "TikTok", "Reels", "Shorts")
ASPECT_PRESETS = (
    ("Off", 0.0),
    ("2.39:1 Scope", 2.39),
    ("2.00:1", 2.0),
    ("1.85:1", 1.85),
    ("16:9", 16.0 / 9.0),
    ("9:16", 9.0 / 16.0),
    ("4:3", 4.0 / 3.0),
    ("1:1 Square", 1.0),
)
assert len(ASPECT_PRESETS) == ASPECT_MASK + 1
ASPECT_VERTICAL = 5
OPACITY_DEFAULT = 75
GUIDE_DEFAULT = (0, OPACITY_DEFAULT, GUIDE_THIRDS | GUIDE_CROSS)


@dataclass(frozen=True)
class FramingGuide:
    guides: int = GUIDE_THIRDS | GUIDE_CROSS
    aspect: int = 0
    opacity: int = OPACITY_DEFAULT
    social_safe: int = 0

    @property
    def active(self) -> bool:
        return bool(self.guides & GUIDE_BITS) or self.aspect != 0


def framing_flags(enabled: bool, guide: FramingGuide = FramingGuide()) -> int:
    """DLYGRID1 ``flags``. The untouched default stays the legacy ``1``."""
    if not enabled or not guide.active:
        return 0
    if guide == FramingGuide():
        return 1
    return (FRAMING_EXTENDED | (guide.guides & GUIDE_BITS)
            | (guide.aspect & ASPECT_MASK) << ASPECT_SHIFT
            | (guide.opacity & OPACITY_MASK) << OPACITY_SHIFT
            | (guide.social_safe & SOCIAL_MASK) << SOCIAL_SHIFT)


def decode_framing_flags(flags: int) -> FramingGuide | None:
    """The guide a DLYGRID1 ``flags`` word shows, or None while hidden."""
    if not valid_framing_flags(flags):
        return None
    if not flags & FRAMING_EXTENDED:
        return FramingGuide() if flags & 1 else None
    guide = FramingGuide(flags & GUIDE_BITS, flags >> ASPECT_SHIFT & ASPECT_MASK,
                         flags >> OPACITY_SHIFT & OPACITY_MASK,
                         flags >> SOCIAL_SHIFT & SOCIAL_MASK)
    return guide if guide.active else None


def valid_framing_flags(flags: int) -> bool:
    if not flags & FRAMING_EXTENDED:
        return flags in (0, 1)
    allowed = FRAMING_EXTENDED | GUIDE_BITS | ASPECT_MASK << ASPECT_SHIFT \
        | OPACITY_MASK << OPACITY_SHIFT | SOCIAL_MASK << SOCIAL_SHIFT
    return (not flags & ~allowed and (flags >> ASPECT_SHIFT & ASPECT_MASK) < len(ASPECT_PRESETS)
            and (flags >> OPACITY_SHIFT & OPACITY_MASK) <= 100
            and (flags >> SOCIAL_SHIFT & SOCIAL_MASK) < len(SOCIAL_SAFE_PRESETS))


def matte_rect(width: float, height: float, aspect: int):
    if not 0 < aspect < len(ASPECT_PRESETS) or width <= 0 or height <= 0:
        return (0.0, 0.0, float(width), float(height))
    ratio = ASPECT_PRESETS[aspect][1]
    if width / height > ratio:
        inner = height * ratio
        x0 = (width - inner) * 0.5
        return (x0, 0.0, x0 + inner, float(height))
    inner = width / ratio
    y0 = (height - inner) * 0.5
    return (0.0, y0, float(width), y0 + inner)
