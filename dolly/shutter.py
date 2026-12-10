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
DEFAULT_ANGLE = 180
# Highest engine rate a motion-blur take may ask for. Provisional until the
# in-game gate G1 confirms the engine holds the step at this rate.
MAX_ENGINE_FPS = 3840.0
# Movie WAV audio rejects frame rates above 10,000 fps (dolly_sound_capture_win.cpp).
MAX_MOVIE_FPS = 10000.0

# Desktop labels (U+00D7 multiplication sign, U+00B0 degree sign; both Latin-1).
SAMPLE_LABELS = ("Off", "4×", "8×", "16×", "32×")
ANGLE_LABELS = ("90°", "180°", "360°")

RATE_MESSAGE = ("Motion blur asks the game for %d frames per second (limit %d). "
                "Lower the motion blur samples or the video FPS.")


@dataclass(frozen=True)
class Plan:
    samples: int = 1
    sub_steps: int = 1
    sharp: int = 0

    @property
    def active(self) -> bool:
        return self.sub_steps > 1

    @property
    def angle(self) -> int:
        """The effective shutter angle, exactly ``360 x A / S`` (0 when off)."""
        return 360 * self.samples // self.sub_steps if self.active else 0


OFF = Plan()


def valid_samples(samples) -> bool:
    return type(samples) is int and samples in SAMPLES


def valid_angle(angle) -> bool:
    return (isinstance(angle, (int, float)) and not isinstance(angle, bool)
            and math.isfinite(angle) and angle in ANGLES)


def plan(samples, angle=DEFAULT_ANGLE) -> Plan:
    """The sub-frame plan; :data:`OFF` for samples 1 or any invalid input."""
    if not valid_samples(samples) or not valid_angle(angle) or samples == 1:
        return OFF
    angle = int(angle)
    sub_steps = samples if angle == 360 else samples * 2 if angle == 180 else samples * 4
    return Plan(samples, sub_steps, samples // 2)


def engine_fps(fps, speed, sub_steps=1) -> float:
    """Engine frames per second the take asks the game for: ``fps x S / speed``."""
    speed = float(speed)
    if not math.isfinite(speed) or speed <= 0:
        return math.inf
    return float(fps) * float(sub_steps or 1) / speed


def limit_samples(fps, speed, samples, angle=DEFAULT_ANGLE) -> int:
    """The largest preset ``<= samples`` whose engine rate fits
    :data:`MAX_ENGINE_FPS` and whose movie rate ``fps x S`` fits
    :data:`MAX_MOVIE_FPS`; 1 when none does. ``speed`` is the slowest speed of
    the take (a speed curve's minimum, see :func:`min_speed`)."""
    if not valid_angle(angle):
        return 1
    for candidate in (32, 16, 8, 4):
        if candidate > samples:
            continue
        sub = plan(candidate, angle).sub_steps
        if (engine_fps(fps, speed, sub) <= MAX_ENGINE_FPS + 1e-6
                and float(fps) * float(sub) <= MAX_MOVIE_FPS + 1e-6):
            return candidate
    return 1


def min_speed(project, speed) -> float:
    """The slowest speed a take of ``project`` runs at: a speed curve's minimum
    at ``speed`` (B-10), else ``speed`` itself."""
    if project is not None and getattr(project, "speed_keys", None):
        from . import speed_curve
        speed_map = speed_curve.project_map(project, speed)
        if speed_map is not None:
            return speed_map.min_speed
    return float(speed)


def center_offset_frames(p: Plan) -> float:
    """Output frames between a frame's start and its sharp sub-frame
    (``m / S``); the recorded camera and depth sit there."""
    return p.sharp / p.sub_steps if p.active else 0.0


def samples_code(samples) -> int:
    return {4: 1, 8: 2, 16: 3, 32: 4}.get(samples, 0)


def angle_code(angle) -> int:
    return {90: 1, 360: 2}.get(int(angle) if valid_angle(angle) else 180, 0)


def samples_from_code(code) -> int:
    """1..32 for codes 0..4; 0 for a code outside the presets."""
    return 1 if code == 0 else (2 << code) if 1 <= code <= 4 else 0


def angle_from_code(code) -> int:
    """180 / 90 / 360 for codes 0..2; 0 for a code outside the presets."""
    return {0: 180, 1: 90, 2: 360}.get(code, 0)


def sample_label(samples) -> str:
    return SAMPLE_LABELS[SAMPLES.index(samples)] if samples in SAMPLES else SAMPLE_LABELS[0]


def angle_label(angle) -> str:
    return ANGLE_LABELS[ANGLES.index(angle)] if angle in ANGLES else ANGLE_LABELS[1]


def parse_samples(label) -> int:
    """A dropdown label ("Off", "8×") or number back to a preset (1 when unknown)."""
    if isinstance(label, int) and not isinstance(label, bool):
        return label if label in SAMPLES else 1
    text = str(label).strip().rstrip("x×").strip()
    try:
        value = int(text)
    except ValueError:
        return 1
    return value if value in SAMPLES else 1


def parse_angle(label) -> int:
    """A dropdown label ("180°") or number back to a preset (180 when unknown)."""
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


def limit_text(fps, speed, requested, effective) -> str:
    """The muted line under the row, only when the cap lowered the choice
    ("" otherwise)."""
    if requested <= 1 or effective == requested:
        return ""
    if effective > 1:
        return f"Limited to {effective}× at {int(fps)} FPS, {_speed_text(speed)} speed"
    return f"Not available at {int(fps)} FPS, {_speed_text(speed)} speed"


def describe(p: Plan) -> str:
    """"motion blur 8× at 180° (16 engine frames per video frame)"."""
    if not p.active:
        return ""
    return (f"motion blur {p.samples}x at {p.angle}° "
            f"({p.sub_steps} engine frames per video frame)")
