"""Keyframed speed multiplier curve over shot time (``Project.speed_keys``).

``speed(t_shot)`` is how many shot seconds pass per output second,
``dt_shot / dt_out = e(t_shot)`` with ``e = clamp(gain * s, SPEED_MIN,
SPEED_MAX)``, ``s`` the authored curve and ``gain`` the global Play / Export
speed. The authored curve is a polyline in shot time (``smooth`` segments are
``SMOOTH_STEPS`` linear sub-pieces of a smoothstep), so the output time
``t_out(t) = integral_0^t du / e(u)`` and its inverse are closed-form per piece
(log / exp). ``native/include/dolly_speed_curve.hpp`` mirrors this module line
for line, so Python and the native runtime agree to rounding.

A shot without speed keys never builds a map: every consumer keeps its
constant-speed code. The edit helpers below return a new validated
:class:`~dolly.path.Project` (the editor keeps the old one for Undo).

Editor action 242 ``scene_anim_speed`` (``valid_action``): ``pose[0]`` = op;
0 add a key at ``pose[1]`` s (``pose[2]`` = speed, or 0 for the curve's value
there; ``pose[3]`` = ease id); 1 move key ``value`` to ``pose[1]`` s,
``pose[2]`` x (``pose[6]`` = 1 merges a drag); 2 set key ``value``'s ease to
``pose[1]``; 3 delete key ``value``; 4 reset to a constant 1.0x.
"""
from __future__ import annotations

import math
from bisect import bisect_right
from dataclasses import dataclass, replace

from .path import (CUT_TIME_LIMIT, MAX_SPEED_KEYS, SPEED_EASES, SPEED_KEY_GAP, SPEED_MAX,
                   SPEED_MIN, Project, SpeedKey)

SMOOTH_STEPS = 16
SPEED_ADD, SPEED_EDIT, SPEED_EASE, SPEED_DELETE, SPEED_RESET = 0, 1, 2, 3, 4
SPEED_OPS = 5


@dataclass(frozen=True)
class Piece:
    """A linear piece of the effective speed from ``e0`` at ``begin`` to ``e1``
    at ``end`` (shot seconds); ``out0`` is the output time at ``begin``."""
    begin: float
    end: float
    e0: float
    e1: float
    out0: float


def _points(keys, duration: float) -> list[tuple[float, float]]:
    """Breakpoints (t, s) of the authored curve on [0, duration]."""
    if not keys:
        return [(0.0, 1.0), (duration, 1.0)]
    pts = []
    if keys[0].time_s > 0:
        pts.append((0.0, keys[0].speed))
    for a, b in zip(keys, keys[1:]):
        if a.ease == "step":
            pts += [(a.time_s, a.speed), (b.time_s, a.speed)]
        elif a.ease == "linear":
            pts.append((a.time_s, a.speed))
        else:
            for j in range(SMOOTH_STEPS):
                u = j / SMOOTH_STEPS
                pts.append((a.time_s + (b.time_s - a.time_s) * u,
                            a.speed + (b.speed - a.speed) * (u * u * (3 - 2 * u))))
    pts.append((keys[-1].time_s, keys[-1].speed))
    if keys[-1].time_s < duration:
        pts.append((duration, keys[-1].speed))
    return pts


def curve_points(keys, duration: float) -> list[tuple[float, float]]:
    """The authored polyline (gain 1, unclamped) the docks draw."""
    return _points(keys, duration)


def _span_out(dt: float, e0: float, e1: float) -> float:
    """Output seconds of a linear piece of length dt from speed e0 to e1."""
    r = (e1 - e0) / e0
    return dt / e0 * (math.log1p(r) / r if abs(r) > 1e-9 else 1 - r / 2)


@dataclass(frozen=True)
class SpeedMap:
    """The compiled curve of one shot at one gain (see the module docstring)."""
    pieces: tuple[Piece, ...]
    shot_duration: float
    out_duration: float

    @property
    def min_speed(self) -> float:
        return min(min(p.e0, p.e1) for p in self.pieces)

    @property
    def max_speed(self) -> float:
        return max(max(p.e0, p.e1) for p in self.pieces)

    def _begins(self) -> list[float]:
        return [p.begin for p in self.pieces]

    def speed_at(self, t: float) -> float:
        """The effective speed at shot time ``t`` (right-continuous at a step)."""
        n = len(self.pieces)
        i = min(max(bisect_right(self._begins(), t) - 1, 0), n - 1)
        p = self.pieces[i]
        u = min(max((t - p.begin) / (p.end - p.begin), 0.0), 1.0)
        return p.e0 + (p.e1 - p.e0) * u

    def out_time(self, t: float) -> float:
        """Output seconds at shot time ``t``."""
        if t <= 0:
            return t / self.pieces[0].e0
        if t >= self.shot_duration:
            return self.out_duration + (t - self.shot_duration) / self.pieces[-1].e1
        p = self.pieces[bisect_right(self._begins(), t) - 1]
        e = p.e0 + (p.e1 - p.e0) * (t - p.begin) / (p.end - p.begin)
        return p.out0 + _span_out(t - p.begin, p.e0, e)

    def shot_time(self, tau: float) -> float:
        """Shot seconds at output time ``tau`` (the inverse of :meth:`out_time`)."""
        if tau <= 0:
            return tau * self.pieces[0].e0
        if tau >= self.out_duration:
            return self.shot_duration + (tau - self.out_duration) * self.pieces[-1].e1
        p = self.pieces[bisect_right([q.out0 for q in self.pieces], tau) - 1]
        x = tau - p.out0
        z = (p.e1 - p.e0) / (p.end - p.begin) * x
        return min(p.end, p.begin + p.e0 * x * (math.expm1(z) / z if abs(z) > 1e-9
                                                 else 1 + z / 2))

    def advance(self, t: float, d_out: float) -> float:
        """The shot time ``d_out`` output seconds after shot time ``t``."""
        return self.shot_time(self.out_time(t) + d_out)

    def frames(self, fps: float) -> int:
        """Frames of a fixed-step take at ``fps``."""
        return max(1, math.ceil(self.out_duration * fps - 1e-6))


def compile_map(keys, duration: float, gain: float = 1.0) -> SpeedMap:
    """The :class:`SpeedMap` of ``keys`` over ``[0, duration]`` at ``gain``."""
    duration = float(duration)
    if not math.isfinite(duration) or duration <= 0:
        duration = max(SPEED_KEY_GAP, keys[-1].time_s if keys else 0.0) or SPEED_KEY_GAP
    gain = float(gain)
    if not math.isfinite(gain) or gain <= 0:
        raise ValueError("The speed gain must be a positive number")
    pieces, out = [], 0.0
    pts = _points(keys, duration)
    for (a, sa), (b, sb) in zip(pts, pts[1:]):
        if b <= a or a >= duration:
            continue
        if b > duration:                       # a key past the shot end
            sb = sa + (sb - sa) * (duration - a) / (b - a)
            b = duration
        sa, sb = sa * gain, sb * gain
        cuts = [a]
        for bound in (SPEED_MIN, SPEED_MAX):   # split where the clamp starts or ends
            if (sa - bound) * (sb - bound) < 0:
                cuts.append(a + (b - a) * (bound - sa) / (sb - sa))
        cuts = sorted(cuts) + [b]
        for c0, c1 in zip(cuts, cuts[1:]):
            if c1 <= c0:
                continue
            e0 = min(SPEED_MAX, max(SPEED_MIN, sa + (sb - sa) * (c0 - a) / (b - a)))
            e1 = min(SPEED_MAX, max(SPEED_MIN, sa + (sb - sa) * (c1 - a) / (b - a)))
            pieces.append(Piece(c0, c1, e0, e1, out))
            out += _span_out(c1 - c0, e0, e1)
    if not pieces:
        speed = min(SPEED_MAX, max(SPEED_MIN, (keys[-1].speed if keys else 1.0) * gain))
        pieces.append(Piece(0.0, duration, speed, speed, 0.0))
        out = duration / speed
    return SpeedMap(tuple(pieces), duration, out)


def _shot_length(project: Project) -> float:
    shot_duration = getattr(project, "shot_duration", None)
    return float(shot_duration()) if callable(shot_duration) else float(project.duration)


def project_map(project: Project, gain: float = 1.0) -> SpeedMap | None:
    """The shot's map at ``gain``, or None when it has no speed keys."""
    if not project.speed_keys:
        return None
    return compile_map(project.speed_keys, _shot_length(project), gain)


def out_duration(project: Project, gain: float = 1.0) -> float:
    """Output seconds of the whole shot at ``gain`` (``duration / gain``
    without speed keys)."""
    speed_map = project_map(project, gain)
    return _shot_length(project) / gain if speed_map is None else speed_map.out_duration


def window_seconds(project: Project, t0: float, t1: float, gain: float = 1.0) -> float:
    """Output seconds of the shot window ``[t0, t1]`` at ``gain``
    (``(t1 - t0) / gain`` without speed keys)."""
    speed_map = project_map(project, gain)
    if speed_map is None:
        return (float(t1) - float(t0)) / gain
    return speed_map.out_time(float(t1)) - speed_map.out_time(float(t0))


def format_seconds(seconds: float) -> str:
    """``12.4 s`` under 100 s, else ``m:ss`` (the docks' Output readout)."""
    if seconds < 100:
        return f"{seconds:.1f} s"
    whole = int(round(seconds))
    return f"{whole // 60}:{whole % 60:02d}"


# -- edit helpers ---------------------------------------------------------------------

def _time(value) -> float:
    return round(min(CUT_TIME_LIMIT, max(0.0, _number(value, "Speed key time"))), 4) + 0.0


def _speed(value) -> float:
    return round(min(SPEED_MAX, max(SPEED_MIN, _number(value, "Speed"))), 4) + 0.0


def _number(value, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def _index(project: Project, index) -> SpeedKey:
    if (isinstance(index, bool) or not isinstance(index, int)
            or not 0 <= index < len(project.speed_keys)):
        raise ValueError("Choose a speed key first")
    return project.speed_keys[index]


def _with(project: Project, keys: list[SpeedKey]) -> Project:
    candidate = replace(project, speed_keys=keys)
    candidate.validate()
    return candidate


def value_at(project: Project, time_s: float) -> float:
    """The authored curve's value at ``time_s`` (1.0 with no keys)."""
    if not project.speed_keys:
        return 1.0
    keys = project.speed_keys
    return compile_map(keys, max(project.duration, time_s, keys[-1].time_s, SPEED_KEY_GAP)
                       ).speed_at(time_s)


def add_key(project: Project, time_s: float, speed: float | None = None,
            ease: str = "smooth") -> tuple[Project, int]:
    """Add a key at ``time_s``; ``speed`` None keeps the curve's value there.
    A key within ``SPEED_KEY_GAP`` of an existing key replaces its speed."""
    if ease not in SPEED_EASES:
        raise ValueError("Choose a speed ease: " + ", ".join(SPEED_EASES))
    time = _time(time_s)
    value = _speed(value_at(project, time) if speed is None else speed)
    keys = list(project.speed_keys)
    for index, key in enumerate(keys):
        if abs(key.time_s - time) < SPEED_KEY_GAP - 1e-9:
            if key.speed == value:
                return project, index
            keys[index] = replace(key, speed=value)
            return _with(project, keys), index
    if len(keys) >= MAX_SPEED_KEYS:
        raise ValueError(f"A shot holds at most {MAX_SPEED_KEYS} speed keys")
    index = bisect_right([key.time_s for key in keys], time)
    keys.insert(index, SpeedKey(time, value, ease))
    return _with(project, keys), index


def edit_key(project: Project, index: int, time_s: float, speed: float) -> Project:
    """Move key ``index`` to ``time_s`` (kept ``SPEED_KEY_GAP`` from its
    neighbours) and set its speed."""
    key = _index(project, index)
    keys = list(project.speed_keys)
    low = keys[index - 1].time_s + SPEED_KEY_GAP if index > 0 else 0.0
    high = keys[index + 1].time_s - SPEED_KEY_GAP if index + 1 < len(keys) else CUT_TIME_LIMIT
    time = round(min(high, max(low, _time(time_s))), 4) + 0.0
    value = _speed(speed)
    if time == key.time_s and value == key.speed:
        return project
    keys[index] = replace(key, time_s=time, speed=value)
    return _with(project, keys)


def set_ease(project: Project, index: int, ease: str) -> Project:
    key = _index(project, index)
    if ease not in SPEED_EASES:
        raise ValueError("Choose a speed ease: " + ", ".join(SPEED_EASES))
    if key.ease == ease:
        return project
    keys = list(project.speed_keys)
    keys[index] = replace(key, ease=ease)
    return _with(project, keys)


def delete_key(project: Project, index: int) -> Project:
    _index(project, index)
    return _with(project, [key for i, key in enumerate(project.speed_keys) if i != index])


def reset(project: Project) -> Project:
    """A constant 1.0x (no keys)."""
    if not project.speed_keys:
        return project
    return _with(project, [])


# -- editor action 242 scene_anim_speed ---------------------------------------------

def _whole(value: float, low: float, high: float) -> bool:
    return value == math.floor(value) and low <= value <= high


def valid_action(value, pose) -> bool:
    """Mirror of ``speed_curve::valid_action`` (native)."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        return False
    if not isinstance(pose, (list, tuple)) or len(pose) != 7 or any(
            isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v)
            for v in pose):
        return False
    op = pose[0]
    if not _whole(op, 0, SPEED_OPS - 1):
        return False
    op = int(op)
    tolerance = 1e-9
    if op == SPEED_ADD:
        return (value == 0 and 0 <= pose[1] <= CUT_TIME_LIMIT
                and (pose[2] == 0 or SPEED_MIN - tolerance <= pose[2] <= SPEED_MAX + tolerance)
                and _whole(pose[3], 0, len(SPEED_EASES) - 1)
                and pose[4] == 0 and pose[5] == 0 and pose[6] == 0)
    if not _whole(value, 0, MAX_SPEED_KEYS - 1):
        return False
    if op == SPEED_EDIT:
        return (0 <= pose[1] <= CUT_TIME_LIMIT
                and SPEED_MIN - tolerance <= pose[2] <= SPEED_MAX + tolerance
                and pose[3] == 0 and pose[4] == 0 and pose[5] == 0 and pose[6] in (0, 1))
    if op == SPEED_EASE:
        return _whole(pose[1], 0, len(SPEED_EASES) - 1) and all(v == 0 for v in pose[2:])
    if op == SPEED_DELETE:
        return all(v == 0 for v in pose[1:])
    return value == 0 and all(v == 0 for v in pose[1:])


__all__ = [
    "Piece", "SMOOTH_STEPS", "SPEED_ADD", "SPEED_DELETE", "SPEED_EASE", "SPEED_EDIT",
    "SPEED_OPS", "SPEED_RESET", "SpeedMap", "add_key", "compile_map", "curve_points",
    "delete_key", "edit_key", "format_seconds", "out_duration", "project_map", "reset",
    "set_ease", "valid_action", "value_at", "window_seconds",
]
