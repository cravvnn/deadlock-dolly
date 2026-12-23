"""Sub-frame motion blur for fixed-step exports (B-18): the plan math.

Mirrors ``native/include/dolly_shutter.hpp`` case for case (shared cases in
``native/tests/motion_blur_tests.cpp`` and ``tests/test_motion_blur.py``)::

    angle 360: S = A     angle 180: S = 2A     angle 90: S = 4A     m = A / 2

``A`` is the number of sub-frames blended (the user's "samples"), ``S`` the
engine frames rendered per output frame (``sub_steps``) and ``m`` the sharp
sub-frame that carries depth, the camera sample and the phase. The engine runs
at ``fps x S / speed``; ``A = 1`` is off and changes nothing.
"""
from __future__ import annotations

import math
from dataclasses import dataclass

SAMPLES = (1, 4, 8, 16, 32)
ANGLES = (90, 180, 360)
PROFILES = ("box", "trapezoid", "bell")
DEFAULT_ANGLE = 180
DEFAULT_PROFILE = "box"
MAX_ENGINE_FPS = 3840.0
MAX_PLAYERS_ENGINE_FPS = 600.0
MAX_MOVIE_FPS = 10000.0

ODT_MODES = ("deadlock", "agx", "aces", "custom_lut")
ODT_LABELS = ("Deadlock", "AgX", "ACES", "Custom LUT")
LUT_SHAPERS = ("srgb", "agx_log", "acescct")
LUT_SHAPER_LABELS = ("sRGB", "AgX Log", "ACEScct")

# Desktop labels (U+00D7 multiplication sign, U+00B0 degree sign; both Latin-1).
SAMPLE_LABELS = ("Off", "4×", "8×", "16×", "32×")
ANGLE_LABELS = ("90°", "180°", "360°")
PROFILE_LABELS = ("Box", "Trapezoid", "Bell")

RATE_MESSAGE = ("Motion blur asks the game for %d frames per second (limit %d). "
                "Lower the motion blur samples or the video FPS.")
PLAYERS_RATE_MESSAGE = ("Motion blur with the Players layer asks the game for %d frames per second "
                        "(Players limit %d). Lower the motion blur samples, shutter angle, or video FPS.")


def valid_profile(profile) -> bool:
    return isinstance(profile, str) and profile in PROFILES


def raw_weight(profile: str, sample_idx: int, samples: int) -> float:
    if samples <= 0 or not 0 <= sample_idx < samples:
        return 0.0
    if profile == "box" or samples == 1:
        return 1.0
    u = (sample_idx + 0.5) / float(samples)
    if profile == "trapezoid":
        ramp = 0.20
        edge = min(u, 1.0 - u)
        return min(1.0, edge / ramp)
    if profile == "bell":
        return 0.5 - 0.5 * math.cos(2.0 * math.pi * u)
    raise ValueError(f"Unsupported shutter profile: {profile!r}")


def weights(profile: str, samples: int) -> tuple[float, ...]:
    if not valid_profile(profile):
        raise ValueError(f"Unsupported shutter profile: {profile!r}")
    if samples <= 1:
        return (1.0,)
    raw = [raw_weight(profile, k, samples) for k in range(samples)]
    total = sum(raw)
    if total <= 0.0:
        return tuple(1.0 / samples for _ in range(samples))
    return tuple(v / total for v in raw)


def weight(profile: str, sample_idx: int, samples: int) -> float:
    if samples <= 0 or not 0 <= sample_idx < samples:
        return 0.0
    return weights(profile, samples)[sample_idx]


@dataclass(frozen=True)
class Plan:
    samples: int = 1
    sub_steps: int = 1
    sharp: int = 0
    win_start: int = 0
    profile: str = DEFAULT_PROFILE
    centered: bool = False

    @property
    def active(self) -> bool:
        return self.sub_steps > 1

    @property
    def angle(self) -> int:
        return 360 * self.samples // self.sub_steps if self.active else 0


OFF = Plan()


def valid_samples(samples) -> bool:
    return type(samples) is int and samples in SAMPLES


def valid_angle(angle) -> bool:
    return (isinstance(angle, (int, float)) and not isinstance(angle, bool)
            and math.isfinite(angle) and angle in ANGLES)


def plan(samples, angle=DEFAULT_ANGLE, profile=DEFAULT_PROFILE, centered=False) -> Plan:
    if not valid_samples(samples) or not valid_angle(angle) or samples == 1:
        return OFF
    prof = profile if valid_profile(profile) else DEFAULT_PROFILE
    angle = int(angle)
    sub_steps = samples if angle == 360 else samples * 2 if angle == 180 else samples * 4
    win_start = (sub_steps - samples) // 2 if centered else 0
    sharp = win_start + samples // 2
    return Plan(samples, sub_steps, sharp, win_start, prof, bool(centered))


def engine_fps(fps, speed, sub_steps=1) -> float:
    speed = float(speed)
    if not math.isfinite(speed) or speed <= 0:
        return math.inf
    return float(fps) * float(sub_steps or 1) / speed


def limit_samples(fps, speed, samples, angle=DEFAULT_ANGLE, *,
                  max_engine_fps: float = MAX_ENGINE_FPS) -> int:
    if not valid_angle(angle):
        return 1
    for candidate in (32, 16, 8, 4):
        if candidate > samples:
            continue
        sub = plan(candidate, angle).sub_steps
        if (engine_fps(fps, speed, sub) <= max_engine_fps + 1e-6
                and float(fps) * float(sub) <= MAX_MOVIE_FPS + 1e-6):
            return candidate
    return 1


def min_speed(project, speed) -> float:
    if project is not None and getattr(project, "speed_keys", None):
        from . import speed_curve
        speed_map = speed_curve.project_map(project, speed)
        if speed_map is not None:
            return speed_map.min_speed
    return float(speed)


def center_offset_frames(p: Plan) -> float:
    return p.sharp / p.sub_steps if p.active else 0.0


def samples_code(samples) -> int:
    return {4: 1, 8: 2, 16: 3, 32: 4}.get(samples, 0)


def angle_code(angle) -> int:
    return {90: 1, 360: 2}.get(int(angle) if valid_angle(angle) else 180, 0)


def samples_from_code(code) -> int:
    return 1 if code == 0 else (2 << code) if 1 <= code <= 4 else 0


def angle_from_code(code) -> int:
    return {0: 180, 1: 90, 2: 360}.get(code, 0)


def sample_label(samples) -> str:
    return SAMPLE_LABELS[SAMPLES.index(samples)] if samples in SAMPLES else SAMPLE_LABELS[0]


def angle_label(angle) -> str:
    return ANGLE_LABELS[ANGLES.index(angle)] if angle in ANGLES else ANGLE_LABELS[1]


def parse_samples(label) -> int:
    if isinstance(label, int) and not isinstance(label, bool):
        return label if label in SAMPLES else 1
    text = str(label).strip().rstrip("x×").strip()
    try:
        value = int(text)
    except ValueError:
        return 1
    return value if value in SAMPLES else 1


def parse_angle(label) -> int:
    if isinstance(label, (int, float)) and not isinstance(label, bool):
        return int(label) if label in ANGLES else DEFAULT_ANGLE
    text = str(label).strip().rstrip("°").strip()
    try:
        value = int(text)
    except ValueError:
        return DEFAULT_ANGLE
    return value if value in ANGLES else DEFAULT_ANGLE


def _speed_text(speed) -> str:
    return f"{float(speed):g}×"


def profile_code(profile) -> int:
    return PROFILES.index(profile) if profile in PROFILES else 0


def profile_from_code(code) -> str:
    return PROFILES[code] if isinstance(code, int) and 0 <= code < len(PROFILES) else DEFAULT_PROFILE


def profile_label(profile) -> str:
    return PROFILE_LABELS[PROFILES.index(profile)] if profile in PROFILES else PROFILE_LABELS[0]


def parse_profile(label) -> str:
    if isinstance(label, int) and not isinstance(label, bool):
        return profile_from_code(label)
    text = str(label or "").strip().lower()
    return text if text in PROFILES else DEFAULT_PROFILE


def limit_text(fps, speed, requested, effective, *, players_cap: bool = False) -> str:
    if requested <= 1 or effective == requested:
        return ""
    suffix = " (Players 600 Hz cap)" if players_cap else " speed"
    if effective > 1:
        return f"Limited to {effective}× at {int(fps)} FPS, {_speed_text(speed)}{suffix}"
    if players_cap:
        return f"Exceeds Players 600 Hz cap at {int(fps)} FPS, {_speed_text(speed)}"
    return f"Not available at {int(fps)} FPS, {_speed_text(speed)} speed"


def describe(p: Plan) -> str:
    if not p.active:
        return ""
    return (f"motion blur {p.samples}x at {p.angle}° "
            f"({p.sub_steps} engine frames per video frame)")
