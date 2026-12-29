"""Track interpolation: a dolly rail through the camera positions plus a push.

Spline and Smooth interpolate X, Y and Z independently over *time*, so the
timing of the keys bends the path: a key that is close in space but far away
in time, next to a fast segment, swings the camera wide or into a loop.

Track separates the two, like a physical dolly:

* The rail (shape) is a centripetal Catmull-Rom curve through the distinct key
  positions, parameterized by distance. It passes through every key and cannot
  form cusps or self-intersections inside a segment, whatever the timing.
* The push (timing) maps each key time to its distance along the rail. That
  distance-over-time curve is a C2 spline clamped into [0.5 * s, 2.0 * s] of
  adjacent non-zero segment speeds, so the camera reaches every key at its
  authored time, flows smoothly through sharp speed changes without stalling to
  zero speed mid-segment or at endpoints, and never moves backwards. Consecutive
  keys at one position remain a clean hold.
* Per-segment eases (Linear, Easy Ease, or custom Bezier handles) ease the push
  along the same 3D centripetal rail rather than flattening the segment into a
  straight line.

The composite motion is not a cubic in time, so it is sampled into contiguous
cubic Hermite pieces in shot seconds (values and exact time derivatives at
every sub-knot, with split incoming/outgoing derivatives at segment boundaries
when an eased segment meets an auto Track segment). Both the editor evaluator
and the native playback blob use the same table, so preview and playback are
identical.
"""

from __future__ import annotations

from bisect import bisect_right
from dataclasses import dataclass
from functools import lru_cache
import math

_GL = tuple(((1 + x) / 2, w / 2) for x, w in (
    (0.0, 0.5688888888888889),
    (-0.5384693101056831, 0.47862867049936647),
    (0.5384693101056831, 0.47862867049936647),
    (-0.906179845938664, 0.23692688505618908),
    (0.906179845938664, 0.23692688505618908),
))
ARC_TABLE_STEPS = 32
MIN_PIECES, MAX_PIECES = 2, 16
TOLERANCE = 0.05
MAX_SEGMENTS = 4095           # native path blob limit
_HOLD_EPSILON = 1e-6


@dataclass(frozen=True)
class TrackTable:
    times: tuple[float, ...]
    values: tuple[tuple[float, ...], tuple[float, ...], tuple[float, ...]]
    derivatives: tuple[tuple[float, ...], tuple[float, ...], tuple[float, ...]]
    incoming_derivatives: tuple[tuple[float, ...], tuple[float, ...], tuple[float, ...]] | None = None
    outgoing_derivatives: tuple[tuple[float, ...], tuple[float, ...], tuple[float, ...]] | None = None


Vec = tuple[float, float, float]


def _sub(a: Vec, b: Vec) -> Vec:
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _norm(a: Vec) -> float:
    return math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])


class _Rail:

    def __init__(self, points: list[Vec]):
        self.points = points
        count = len(points)
        scale = max(1.0, max(abs(c) for p in points for c in p))
        ext = [_sub(points[0], _sub(points[1], points[0]))] + points + [
            _sub(points[-1], _sub(points[-2], points[-1]))]
        knots = [0.0]
        for i in range(len(ext) - 1):
            knots.append(knots[-1] + max(math.sqrt(_norm(_sub(ext[i + 1], ext[i]))), 1e-12 * scale))
        tangents = []
        for i in range(1, count + 1):
            t0, t1, t2 = knots[i - 1], knots[i], knots[i + 1]
            p0, p1, p2 = ext[i - 1], ext[i], ext[i + 1]
            tangents.append(tuple(
                (p1[k] - p0[k]) / (t1 - t0) - (p2[k] - p0[k]) / (t2 - t0) + (p2[k] - p1[k]) / (t2 - t1)
                for k in range(3)))
        self.segments = []
        for j in range(count - 1):
            span = knots[j + 2] - knots[j + 1]
            self.segments.append((points[j], points[j + 1],
                                  tuple(c * span for c in tangents[j]),
                                  tuple(c * span for c in tangents[j + 1])))
        self.tables = []
        self.starts = [0.0]
        for j in range(count - 1):
            us, lengths = [0.0], [0.0]
            for step in range(1, ARC_TABLE_STEPS + 1):
                a, b = (step - 1) / ARC_TABLE_STEPS, step / ARC_TABLE_STEPS
                us.append(b)
                lengths.append(lengths[-1] + self._length(j, a, b))
            self.tables.append((us, lengths))
            self.starts.append(self.starts[-1] + lengths[-1])

    def point(self, j: int, u: float) -> Vec:
        p0, p1, m0, m1 = self.segments[j]
        u2, u3 = u * u, u * u * u
        h00, h10, h01, h11 = 2 * u3 - 3 * u2 + 1, u3 - 2 * u2 + u, -2 * u3 + 3 * u2, u3 - u2
        return tuple(h00 * p0[k] + h10 * m0[k] + h01 * p1[k] + h11 * m1[k] for k in range(3))

    def velocity(self, j: int, u: float) -> Vec:
        p0, p1, m0, m1 = self.segments[j]
        u2 = u * u
        d00, d10, d01, d11 = 6 * u2 - 6 * u, 3 * u2 - 4 * u + 1, -6 * u2 + 6 * u, 3 * u2 - 2 * u
        return tuple(d00 * p0[k] + d10 * m0[k] + d01 * p1[k] + d11 * m1[k] for k in range(3))

    def _length(self, j: int, a: float, b: float) -> float:
        return (b - a) * sum(w * _norm(self.velocity(j, a + (b - a) * x)) for x, w in _GL)

    def locate(self, s: float) -> tuple[int, float]:
        if s <= 0 or len(self.segments) == 0:
            return 0, 0.0
        j = min(max(bisect_right(self.starts, s) - 1, 0), len(self.segments) - 1)
        us, lengths = self.tables[j]
        local = min(max(s - self.starts[j], 0.0), lengths[-1])
        k = min(max(bisect_right(lengths, local) - 1, 0), len(us) - 2)
        a, b = us[k], us[k + 1]
        target = local - lengths[k]
        low, high = a, b
        u = a + (b - a) * (target / (lengths[k + 1] - lengths[k])) if lengths[k + 1] > lengths[k] else a
        for _ in range(8):
            error = self._length(j, a, u) - target
            speed = _norm(self.velocity(j, u))
            if error > 0:
                high = u
            else:
                low = u
            if abs(error) < 1e-9 * max(1.0, lengths[-1]):
                break
            step = u - error / speed if speed > 1e-12 else None
            u = step if step is not None and low < step < high else (low + high) / 2
        return j, u


def _push_tangents(times: list[float], distances: list[float]) -> list[float]:
    from .path import _spline_tangents

    count = len(times)
    secants = [(distances[i + 1] - distances[i]) / (times[i + 1] - times[i]) for i in range(count - 1)]
    slopes = _spline_tangents(times, distances) if count > 2 else [secants[0], secants[0]]
    result = []
    for i, slope in enumerate(slopes):
        around = [secants[k] for k in (i - 1, i) if 0 <= k < count - 1]
        min_secant = min(around)
        if min_secant <= 0:
            result.append(0.0)
        else:
            # Keeping every non-hold knot slope in [0.5 * s, 2.0 * s] guarantees
            # a strictly positive speed >= 0.5 * s everywhere inside every
            # moving Hermite segment (never stalling to 0 u/s on fast-slow-fast
            # ramps or endpoints), while keeping gentle ramps exact C2.
            result.append(min(max(slope, 0.5 * min_secant), 2.0 * min_secant))
    return result


def _hermite(v0: float, v1: float, d0: float, d1: float, span: float, u: float) -> tuple[float, float]:
    u2, u3 = u * u, u * u * u
    value = ((2 * u3 - 3 * u2 + 1) * v0 + (u3 - 2 * u2 + u) * span * d0
             + (-2 * u3 + 3 * u2) * v1 + (u3 - u2) * span * d1)
    rate = ((6 * u2 - 6 * u) * v0 + (3 * u2 - 4 * u + 1) * span * d0
            + (-6 * u2 + 6 * u) * v1 + (3 * u2 - 2 * u) * span * d1) / span
    return value, rate


@lru_cache(maxsize=32)
def build_track(times: tuple[float, ...], xs: tuple[float, ...], ys: tuple[float, ...],
                zs: tuple[float, ...], eases: tuple | None = None) -> TrackTable | None:
    count = len(times)
    if count < 2:
        return None
    if eases is not None and not any(e is not None for e in eases[:-1]):
        eases = None
    try:
        return _build(times, list(zip(xs, ys, zs)), eases)
    except (ArithmeticError, ValueError):
        return None


def _build(times: tuple[float, ...], positions: list[Vec],
           eases: tuple | None = None) -> TrackTable | None:
    from .path import camera_ease_derivative, camera_ease_progress

    count = len(times)
    scale = max(1.0, max(abs(c) for p in positions for c in p))
    knots = [positions[0]]
    knot_of = [0]
    for p in positions[1:]:
        if _norm(_sub(p, knots[-1])) > _HOLD_EPSILON * scale:
            knots.append(p)
        knot_of.append(len(knots) - 1)
    if len(knots) == 1:
        zero = tuple(0.0 for _ in times)
        return TrackTable(tuple(times), tuple(tuple(p[k] for p in positions) for k in range(3)),
                          (zero, zero, zero))
    rail = _Rail(knots)
    distances = [rail.starts[knot_of[i]] for i in range(count)]
    push = _push_tangents(list(times), distances)

    def sample(t: float, interval: int) -> tuple[Vec, Vec]:
        span = times[interval + 1] - times[interval]
        u = min(max((t - times[interval]) / span, 0.0), 1.0)
        d0, d1 = distances[interval], distances[interval + 1]
        ease = None if eases is None else eases[interval]
        if ease is not None and ease != "step":
            progress = camera_ease_progress(ease, u)
            d_prog = camera_ease_derivative(ease, u)
            if progress < 0.0:
                s, rate = d0, 0.0
            elif progress > 1.0:
                s, rate = d1, 0.0
            else:
                s = d0 + (d1 - d0) * progress
                rate = ((d1 - d0) / span) * d_prog
        else:
            s, rate = _hermite(d0, d1, push[interval], push[interval + 1], span, u)
            s = min(max(s, d0), d1)
        j, v = rail.locate(s)
        point = rail.point(j, v)
        direction = rail.velocity(j, v)
        length = _norm(direction)
        if length <= 1e-12 or abs(rate) <= 1e-12:
            return point, (0.0, 0.0, 0.0)
        return point, tuple(c / length * rate for c in direction)

    budget = max(1, MAX_SEGMENTS // max(1, count - 1))
    cap = min(MAX_PIECES, budget)
    out_t: list[float] = [times[0]]
    out_p: list[Vec] = [positions[0]]
    out_in_d: list[Vec] = [(0.0, 0.0, 0.0)]
    out_out_d: list[Vec] = [(0.0, 0.0, 0.0)]
    split_needed = False

    for i in range(count - 1):
        t0, t1 = times[i], times[i + 1]
        ease = None if eases is None else eases[i]
        if ease == "step" or distances[i] == distances[i + 1]:
            if i == 0:
                out_in_d[0] = (0.0, 0.0, 0.0)
            out_out_d[-1] = (0.0, 0.0, 0.0)
            if out_in_d[-1] != out_out_d[-1]:
                split_needed = True
            out_t.append(t1)
            out_p.append(positions[i + 1])
            out_in_d.append((0.0, 0.0, 0.0))
            out_out_d.append((0.0, 0.0, 0.0))
            continue
        pieces = min(MIN_PIECES, cap)
        while True:
            grid = [t0 + (t1 - t0) * k / pieces for k in range(pieces + 1)]
            grid[-1] = t1
            states = [sample(t, i) for t in grid]
            states[0] = (positions[i], states[0][1])
            states[-1] = (positions[i + 1], states[-1][1])
            worst = 0.0
            for k in range(pieces):
                a, b = grid[k], grid[k + 1]
                mid = (a + b) / 2
                exact = sample(mid, i)[0]
                approx = tuple(_hermite(states[k][0][c], states[k + 1][0][c], states[k][1][c],
                                        states[k + 1][1][c], b - a, 0.5)[0] for c in range(3))
                worst = max(worst, _norm(_sub(exact, approx)))
            if worst <= TOLERANCE or pieces >= cap:
                break
            pieces = min(pieces * 2, cap)
        if i == 0:
            out_in_d[0] = states[0][1]
        out_out_d[-1] = states[0][1]
        if any(abs(out_in_d[-1][c] - out_out_d[-1][c]) > 1e-9 for c in range(3)):
            split_needed = True
        out_t.extend(grid[1:])
        out_p.extend(state[0] for state in states[1:])
        for state in states[1:]:
            out_in_d.append(state[1])
            out_out_d.append(state[1])

    if not all(math.isfinite(c) for p in out_p + out_in_d + out_out_d for c in p):
        return None
    in_cols = tuple(tuple(d[k] for d in out_in_d) for k in range(3))
    out_cols = tuple(tuple(d[k] for d in out_out_d) for k in range(3))
    return TrackTable(
        tuple(out_t),
        tuple(tuple(p[k] for p in out_p) for k in range(3)),
        out_cols,
        in_cols if split_needed else None,
        out_cols if split_needed else None,
    )
