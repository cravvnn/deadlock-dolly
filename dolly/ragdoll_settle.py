"""Deterministic capsule-chain ragdoll pose settler (L2-14, Phase 1).

100% Dolly-owned, zero-hook XPBD/Verlet humanoid ragdoll solver that drops an
articulated 17-joint skeleton onto a pluggable floor/ledge/stair/wall surface
(including an adapter for ``dolly_map_grid`` height fields), settles it until
kinetic energy falls below threshold, and emits standard :mod:`dolly.rig_pose`
and :mod:`dolly.anim_timeline` keyframes.

Coordinate convention matches Source 2 / :mod:`dolly.rig_pose`:
``+X`` forward, ``+Y`` left, ``+Z`` up, lengths in Source units (~1 u = 2.54 cm,
hero standing height ~72 u). Pure Python stdlib; fully deterministic and
NaN/Inf-safe.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import math
from typing import Any, Callable, Mapping, Protocol, Sequence

from . import anim_timeline, rig_pose

Vec3 = tuple[float, float, float]

# Physics safety and default tuning constants (Source units / seconds).
DEFAULT_GRAVITY = 600.0
DEFAULT_DT = 1.0 / 60.0
DEFAULT_SUBSTEPS = 2
DEFAULT_CONSTRAINT_ITERS = 12      # XPBD distance + joint-limit passes per substep
DEFAULT_DAMPING = 2.2
DEFAULT_FRICTION = 0.72
DEFAULT_RESTITUTION = 0.08
DEFAULT_MAX_STEPS = 360            # 6 seconds of sim time at 60 Hz
DEFAULT_SETTLE_ENERGY = 45.0       # total kinetic energy threshold (~1 u/s RMS across 82.3 mass)
DEFAULT_SETTLE_SPEED = 2.5
DEFAULT_SETTLE_HOLD_STEPS = 6
MAX_SPEED = 2400.0
MAX_IMPULSE = 2400.0
MAX_ANGULAR_SPEED_DEG = 720.0
MAP_GRID_NO_FLOOR_Z = -1.0e5


def _v_add(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def _v_sub(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _v_scale(v: Vec3, s: float) -> Vec3:
    return (v[0] * s, v[1] * s, v[2] * s)


def _v_dot(a: Vec3, b: Vec3) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _v_cross(a: Vec3, b: Vec3) -> Vec3:
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def _v_len_sq(v: Vec3) -> float:
    return v[0] * v[0] + v[1] * v[1] + v[2] * v[2]


def _v_len(v: Vec3) -> float:
    return math.sqrt(_v_len_sq(v))


def _v_norm(v: Vec3, fallback: Vec3 = (0.0, 0.0, 1.0)) -> Vec3:
    length = _v_len(v)
    if not math.isfinite(length) or length < 1e-8:
        return fallback
    inv = 1.0 / length
    return (v[0] * inv, v[1] * inv, v[2] * inv)


def _clamp(value: float, low: float, high: float) -> float:
    if not math.isfinite(value):
        return 0.0 if low <= 0.0 <= high else low
    return min(high, max(low, value))


def _finite_float(value: Any, default: float = 0.0) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return float(default)
    val = float(value)
    return val if math.isfinite(val) else float(default)


def _finite_vec3(value: Any, default: Vec3 = (0.0, 0.0, 0.0),
                 limit: float | None = None) -> Vec3:
    if not isinstance(value, (list, tuple)) or len(value) < 3:
        out = default
    else:
        out = (
            _finite_float(value[0], default[0]),
            _finite_float(value[1], default[1]),
            _finite_float(value[2], default[2]),
        )
    if limit is not None and limit > 0.0:
        length = _v_len(out)
        if length > limit:
            out = _v_scale(out, limit / length)
    return out


def _wrap_deg(angle: float) -> float:
    if not math.isfinite(angle):
        return 0.0
    wrapped = math.remainder(angle, 360.0)
    if wrapped <= -180.0:
        wrapped += 360.0
    return wrapped


def _rotate_z(v: Vec3, yaw_deg: float) -> Vec3:
    rad = math.radians(yaw_deg)
    c = math.cos(rad)
    s = math.sin(rad)
    return (v[0] * c - v[1] * s, v[0] * s + v[1] * c, v[2])


@dataclass(frozen=True)
class JointSpec:

    name: str
    parent: str | None
    rest_pos: Vec3
    radius: float
    mass: float
    bone_name: str
    cone_limit_deg: float = 65.0
    hinge_max_deg: float | None = None
    hinge_sign: float = 0.0


HUMANOID_JOINTS: tuple[JointSpec, ...] = (
    JointSpec("pelvis", None, (0.0, 0.0, 38.0), 6.5, 14.0, "pelvis", cone_limit_deg=180.0),
    JointSpec("spine", "pelvis", (0.0, 0.0, 46.5), 6.0, 10.0, "spine_1", cone_limit_deg=35.0),
    JointSpec("chest", "spine", (0.0, 0.0, 55.5), 6.5, 12.0, "spine_2", cone_limit_deg=35.0),
    JointSpec("neck", "chest", (0.0, 0.0, 62.5), 3.2, 2.5, "neck_0", cone_limit_deg=42.0),
    JointSpec("head", "neck", (0.0, 0.0, 68.5), 4.8, 5.0, "head", cone_limit_deg=48.0),
    JointSpec("upper_arm_l", "chest", (0.0, 8.5, 55.0), 3.8, 3.0, "arm_upper_L", cone_limit_deg=25.0),
    JointSpec("forearm_l", "upper_arm_l", (0.0, 11.0, 43.0), 3.0, 2.2, "arm_lower_L", cone_limit_deg=105.0),
    JointSpec("hand_l", "forearm_l", (1.0, 11.5, 32.0), 2.4, 1.2, "hand_L",
              cone_limit_deg=140.0, hinge_max_deg=140.0, hinge_sign=1.0),
    JointSpec("upper_arm_r", "chest", (0.0, -8.5, 55.0), 3.8, 3.0, "arm_upper_R", cone_limit_deg=25.0),
    JointSpec("forearm_r", "upper_arm_r", (0.0, -11.0, 43.0), 3.0, 2.2, "arm_lower_R", cone_limit_deg=105.0),
    JointSpec("hand_r", "forearm_r", (1.0, -11.5, 32.0), 2.4, 1.2, "hand_R",
              cone_limit_deg=140.0, hinge_max_deg=140.0, hinge_sign=1.0),
    JointSpec("thigh_l", "pelvis", (0.0, 5.0, 36.0), 4.5, 6.5, "leg_upper_L", cone_limit_deg=20.0),
    JointSpec("calf_l", "thigh_l", (0.0, 5.5, 20.0), 3.6, 4.5, "leg_lower_L", cone_limit_deg=95.0),
    JointSpec("foot_l", "calf_l", (0.5, 5.5, 4.0), 3.2, 2.0, "ankle_L",
              cone_limit_deg=140.0, hinge_max_deg=140.0, hinge_sign=-1.0),
    JointSpec("thigh_r", "pelvis", (0.0, -5.0, 36.0), 4.5, 6.5, "leg_upper_R", cone_limit_deg=20.0),
    JointSpec("calf_r", "thigh_r", (0.0, -5.5, 20.0), 3.6, 4.5, "leg_lower_R", cone_limit_deg=95.0),
    JointSpec("foot_r", "calf_r", (0.5, -5.5, 4.0), 3.2, 2.0, "ankle_R",
              cone_limit_deg=140.0, hinge_max_deg=140.0, hinge_sign=-1.0),
)

JOINT_INDEX: dict[str, int] = {spec.name: idx for idx, spec in enumerate(HUMANOID_JOINTS)}
REST_PELVIS_Z: float = HUMANOID_JOINTS[JOINT_INDEX["pelvis"]].rest_pos[2]

_STRUCTURAL_BRACES: tuple[tuple[str, str], ...] = (
    ("upper_arm_l", "upper_arm_r"),
    ("upper_arm_l", "spine"),
    ("upper_arm_r", "spine"),
    ("thigh_l", "thigh_r"),
    ("thigh_l", "spine"),
    ("thigh_r", "spine"),
    ("pelvis", "chest"),
)


@dataclass(frozen=True)
class ContactResolution:

    position: Vec3
    collided: bool
    normal: Vec3 = (0.0, 0.0, 1.0)


class SurfaceSampler(Protocol):

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        ...


class FlatFloorSurface:

    def __init__(self, z: float = 0.0) -> None:
        self.z = _finite_float(z, 0.0)

    def resolve_sphere_xyz(self, x: float, y: float, z: float, radius: float):
        floor_top = self.z + radius
        if z < floor_top:
            return (x, y, floor_top, 0.0, 0.0, 1.0)
        return None

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        floor_top = self.z + radius
        if z < floor_top:
            return ContactResolution((x, y, floor_top), True, (0.0, 0.0, 1.0))
        return ContactResolution((x, y, z), False, (0.0, 0.0, 1.0))


class SlopedRampSurface:

    def __init__(self, origin: Vec3 = (0.0, 0.0, 0.0), normal: Vec3 = (0.0, 0.0, 1.0)) -> None:
        self.origin = _finite_vec3(origin)
        n = _v_norm(_finite_vec3(normal, (0.0, 0.0, 1.0)), (0.0, 0.0, 1.0))
        if n[2] < 0.0:
            n = _v_scale(n, -1.0)
        self.normal = n

    @classmethod
    def from_grade(cls, base_z: float = 0.0, slope_x: float = 0.0,
                   slope_y: float = 0.0, origin_xy: tuple[float, float] = (0.0, 0.0)) -> "SlopedRampSurface":
        sx = _finite_float(slope_x, 0.0)
        sy = _finite_float(slope_y, 0.0)
        normal = _v_norm((-sx, -sy, 1.0), (0.0, 0.0, 1.0))
        return cls((_finite_float(origin_xy[0]), _finite_float(origin_xy[1]), _finite_float(base_z)), normal)

    def height_at(self, x: float, y: float) -> float:
        if abs(self.normal[2]) < 1e-6:
            return self.origin[2]
        return self.origin[2] - (
            self.normal[0] * (x - self.origin[0]) + self.normal[1] * (y - self.origin[1])
        ) / self.normal[2]

    def resolve_sphere_xyz(self, x: float, y: float, z: float, radius: float):
        ox, oy, oz = self.origin
        nx, ny, nz = self.normal
        signed_dist = (x - ox) * nx + (y - oy) * ny + (z - oz) * nz
        if signed_dist < radius:
            push = radius - signed_dist
            return (x + nx * push, y + ny * push, z + nz * push, nx, ny, nz)
        return None

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        hit = self.resolve_sphere_xyz(x, y, z, radius)
        if hit is not None:
            return ContactResolution((hit[0], hit[1], hit[2]), True, (hit[3], hit[4], hit[5]))
        return ContactResolution((x, y, z), False, self.normal)


@dataclass(frozen=True)
class StepBox:
    """One solid axis-aligned step/ledge block extending down to ``min_z``."""

    min_x: float
    max_x: float
    min_y: float
    max_y: float
    top_z: float
    min_z: float = -10000.0


class StairSurface:

    def __init__(self, steps: Sequence[StepBox], base_floor_z: float = 0.0) -> None:
        self.steps = tuple(steps)
        self.base_floor_z = _finite_float(base_floor_z, 0.0)

    @classmethod
    def ledge(cls, edge_x: float = 0.0, upper_z: float = 24.0, lower_z: float = 0.0,
              upper_side: str = "neg_x") -> "StairSurface":
        ex = _finite_float(edge_x, 0.0)
        uz = _finite_float(upper_z, 24.0)
        lz = _finite_float(lower_z, 0.0)
        if upper_side == "pos_x":
            box = StepBox(ex, 1e5, -1e5, 1e5, uz, lz - 1000.0)
        else:
            box = StepBox(-1e5, ex, -1e5, 1e5, uz, lz - 1000.0)
        return cls((box,), base_floor_z=lz)

    @classmethod
    def staircase(cls, start_x: float = 0.0, step_run: float = 16.0, step_rise: float = 10.0,
                  step_count: int = 4, base_z: float = 0.0, descending: bool = True) -> "StairSurface":
        sx = _finite_float(start_x, 0.0)
        run = max(1.0, _finite_float(step_run, 16.0))
        rise = max(0.5, _finite_float(step_rise, 10.0))
        count = max(1, int(step_count))
        bz = _finite_float(base_z, 0.0)
        boxes: list[StepBox] = []
        if descending:
            top_z = bz + count * rise
            boxes.append(StepBox(-1e5, sx, -1e5, 1e5, top_z, bz - 1000.0))
            for i in range(count):
                x0 = sx + i * run
                x1 = x0 + run
                z_top = bz + (count - 1 - i) * rise
                if z_top > bz + 1e-4:
                    boxes.append(StepBox(x0, x1, -1e5, 1e5, z_top, bz - 1000.0))
        else:
            for i in range(count):
                x0 = sx + i * run
                x1 = x0 + run if i < count - 1 else 1e5
                z_top = bz + (i + 1) * rise
                boxes.append(StepBox(x0, x1, -1e5, 1e5, z_top, bz - 1000.0))
        return cls(boxes, base_floor_z=bz)

    def resolve_sphere_xyz(self, x: float, y: float, z: float, radius: float):
        px, py, pz = x, y, z
        collided = False
        nx, ny, nz = 0.0, 0.0, 1.0
        r_sq = radius * radius

        for box in self.steps:
            cx = box.min_x if px < box.min_x else (box.max_x if px > box.max_x else px)
            cy = box.min_y if py < box.min_y else (box.max_y if py > box.max_y else py)
            cz = box.min_z if pz < box.min_z else (box.top_z if pz > box.top_z else pz)
            dx = px - cx
            dy = py - cy
            dz = pz - cz
            dist_sq = dx * dx + dy * dy + dz * dz
            if dist_sq >= r_sq:
                continue
            collided = True
            if dist_sq > 1e-10:
                dist = math.sqrt(dist_sq)
                inv = 1.0 / dist
                nx, ny, nz = dx * inv, dy * inv, dz * inv
                push = radius - dist
                px += nx * push
                py += ny * push
                pz += nz * push
            else:
                pen_top = (box.top_z - pz) + radius
                pen_min_x = (px - box.min_x) + radius
                pen_max_x = (box.max_x - px) + radius
                pen_min_y = (py - box.min_y) + radius
                pen_max_y = (box.max_y - py) + radius
                best = min(pen_top, pen_min_x, pen_max_x, pen_min_y, pen_max_y)
                if best == pen_top:
                    pz = box.top_z + radius
                    nx, ny, nz = 0.0, 0.0, 1.0
                elif best == pen_max_x:
                    px = box.max_x + radius
                    nx, ny, nz = 1.0, 0.0, 0.0
                elif best == pen_min_x:
                    px = box.min_x - radius
                    nx, ny, nz = -1.0, 0.0, 0.0
                elif best == pen_max_y:
                    py = box.max_y + radius
                    nx, ny, nz = 0.0, 1.0, 0.0
                else:
                    py = box.min_y - radius
                    nx, ny, nz = 0.0, -1.0, 0.0

        floor_top = self.base_floor_z + radius
        if pz < floor_top:
            pz = floor_top
            collided = True
            nx, ny, nz = 0.0, 0.0, 1.0

        if collided:
            return (px, py, pz, nx, ny, nz)
        return None

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        hit = self.resolve_sphere_xyz(x, y, z, radius)
        if hit is not None:
            return ContactResolution((hit[0], hit[1], hit[2]), True, (hit[3], hit[4], hit[5]))
        return ContactResolution((x, y, z), False, (0.0, 0.0, 1.0))


class WallPlaneSurface:

    def __init__(self, origin: Vec3, normal: Vec3) -> None:
        self.origin = _finite_vec3(origin)
        self.normal = _v_norm(_finite_vec3(normal, (1.0, 0.0, 0.0)), (1.0, 0.0, 0.0))

    def resolve_sphere_xyz(self, x: float, y: float, z: float, radius: float):
        ox, oy, oz = self.origin
        nx, ny, nz = self.normal
        signed_dist = (x - ox) * nx + (y - oy) * ny + (z - oz) * nz
        if signed_dist < radius:
            push = radius - signed_dist
            return (x + nx * push, y + ny * push, z + nz * push, nx, ny, nz)
        return None

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        hit = self.resolve_sphere_xyz(x, y, z, radius)
        if hit is not None:
            return ContactResolution((hit[0], hit[1], hit[2]), True, (hit[3], hit[4], hit[5]))
        return ContactResolution((x, y, z), False, self.normal)


class CompositeSurface:

    def __init__(self, surfaces: Sequence[SurfaceSampler]) -> None:
        self.surfaces = tuple(surfaces)
        self._fast = tuple(getattr(s, "resolve_sphere_xyz", None) for s in self.surfaces)

    def resolve_sphere_xyz(self, x: float, y: float, z: float, radius: float):
        px, py, pz = x, y, z
        collided = False
        nx, ny, nz = 0.0, 0.0, 1.0
        for surface, fast_fn in zip(self.surfaces, self._fast):
            if fast_fn is not None:
                hit = fast_fn(px, py, pz, radius)
                if hit is not None:
                    px, py, pz, nx, ny, nz = hit
                    collided = True
            else:
                res = surface.resolve_sphere(px, py, pz, radius)
                if res.collided:
                    px, py, pz = res.position
                    nx, ny, nz = res.normal
                    collided = True
        if collided:
            return (px, py, pz, nx, ny, nz)
        return None

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        hit = self.resolve_sphere_xyz(x, y, z, radius)
        if hit is not None:
            return ContactResolution((hit[0], hit[1], hit[2]), True, (hit[3], hit[4], hit[5]))
        return ContactResolution((x, y, z), False, (0.0, 0.0, 1.0))


class CallableHeightSurface:
    """Wraps a plain ``height_fn(x, y, z) -> floor_z`` callback as a ``SurfaceSampler``."""

    def __init__(self, height_fn: Callable[[float, float, float], float],
                 sample_eps: float = 2.0) -> None:
        self._height_fn = height_fn
        self._eps = max(0.25, _finite_float(sample_eps, 2.0))

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        h = _finite_float(self._height_fn(x, y, z), 0.0)
        if z < h + radius:
            eps = self._eps
            hx = _finite_float(self._height_fn(x + eps, y, z), h)
            hy = _finite_float(self._height_fn(x, y + eps, z), h)
            normal = _v_norm((-(hx - h) / eps, -(hy - h) / eps, 1.0), (0.0, 0.0, 1.0))
            return ContactResolution((x, y, h + radius), True, normal)
        return ContactResolution((x, y, z), False, (0.0, 0.0, 1.0))


class MapGridSurface:

    def __init__(
        self,
        *,
        width: int,
        height: int,
        origin_x: float,
        origin_y: float,
        cell_units: float,
        floor_z: Sequence[Sequence[float]],
        street_z: Sequence[float] | None = None,
        air_map: Sequence[int] | None = None,
        step_up_margin: float = 28.0,
        fallback_z: float = 0.0,
    ) -> None:
        if width < 1 or height < 1 or cell_units <= 0.0:
            raise ValueError("MapGridSurface requires positive width, height, and cell_units")
        n = int(width) * int(height)
        if len(floor_z) != n:
            raise ValueError(f"MapGridSurface floor_z length {len(floor_z)} != {n}")
        self.width = int(width)
        self.height = int(height)
        self._w_max = self.width - 1
        self._h_max = self.height - 1
        self.origin_x = _finite_float(origin_x, 0.0)
        self.origin_y = _finite_float(origin_y, 0.0)
        self.cell_units = _finite_float(cell_units, 32.0)
        self._inv_cell = 1.0 / self.cell_units
        self.floor_z = floor_z
        self.street_z = street_z if street_z is not None and len(street_z) == n else None
        self.air_map = air_map if air_map is not None and len(air_map) == n else None
        self.step_up_margin = max(0.0, _finite_float(step_up_margin, 28.0))
        self.fallback_z = _finite_float(fallback_z, 0.0)

    @classmethod
    def from_map_grid(cls, grid: Mapping[str, Any] | Any, **kwargs: Any) -> "MapGridSurface":
        get = grid.get if isinstance(grid, Mapping) else (lambda k, d=None: getattr(grid, k, d))
        return cls(
            width=int(get("width", 0)),
            height=int(get("height", 0)),
            origin_x=float(get("origin_x", 0.0)),
            origin_y=float(get("origin_y", 0.0)),
            cell_units=float(get("cell_units", 0.0)),
            floor_z=get("floor_z", ()),
            street_z=get("street_z", None),
            air_map=get("air_map", None),
            fallback_z=float(get("street_z_median", 0.0)),
            **kwargs,
        )

    def _cell_coords(self, x: float, y: float) -> tuple[int, int]:
        gx = int(math.floor((x - self.origin_x) * self._inv_cell))
        gy = int(math.floor((y - self.origin_y) * self._inv_cell))
        return (
            0 if gx < 0 else (self._w_max if gx > self._w_max else gx),
            0 if gy < 0 else (self._h_max if gy > self._h_max else gy),
        )

    def _is_wall(self, gx: int, gy: int) -> bool:
        if self.air_map is None:
            return False
        return int(self.air_map[gy * self.width + gx]) > 127

    def _floor_height_idx(self, idx: int, z: float) -> float:
        limit = z + self.step_up_margin
        best_below = -1.0e300
        has_below = False
        min_valid = 1.0e300
        has_valid = False
        isfinite = math.isfinite
        for h in self.floor_z[idx]:
            fh = float(h)
            if isfinite(fh) and fh > MAP_GRID_NO_FLOOR_Z:
                has_valid = True
                if fh < min_valid:
                    min_valid = fh
                if fh <= limit and fh > best_below:
                    best_below = fh
                    has_below = True
        if has_below:
            return best_below
        if has_valid:
            return min_valid
        if self.street_z is not None:
            sz = float(self.street_z[idx])
            if isfinite(sz) and sz > MAP_GRID_NO_FLOOR_Z:
                return sz
        return self.fallback_z

    def floor_height_at(self, x: float, y: float, z: float) -> float:
        gx = int(math.floor((x - self.origin_x) * self._inv_cell))
        gy = int(math.floor((y - self.origin_y) * self._inv_cell))
        if gx < 0:
            gx = 0
        elif gx > self._w_max:
            gx = self._w_max
        if gy < 0:
            gy = 0
        elif gy > self._h_max:
            gy = self._h_max
        return self._floor_height_idx(gy * self.width + gx, z)

    def resolve_sphere_xyz(self, x: float, y: float, z: float, radius: float):
        px, py, pz = x, y, z
        collided = False
        nx, ny, nz = 0.0, 0.0, 1.0

        inv_c = self._inv_cell
        ox = self.origin_x
        oy = self.origin_y
        w = self.width
        w_max = self._w_max
        h_max = self._h_max
        gx = int(math.floor((px - ox) * inv_c))
        gy = int(math.floor((py - oy) * inv_c))
        if gx < 0:
            gx = 0
        elif gx > w_max:
            gx = w_max
        if gy < 0:
            gy = 0
        elif gy > h_max:
            gy = h_max

        air_map = self.air_map
        if air_map is not None and int(air_map[gy * w + gx]) > 127:
            best_dist = float("inf")
            best_px, best_py = px, py
            best_nx, best_ny = 1.0, 0.0
            cu = self.cell_units
            cell_min_x = ox + gx * cu
            cell_max_x = cell_min_x + cu
            cell_min_y = oy + gy * cu
            cell_max_y = cell_min_y + cu
            if gx + 1 < w and int(air_map[gy * w + gx + 1]) <= 127:
                tx = cell_max_x + radius
                d = abs(tx - px)
                if d < best_dist:
                    best_dist = d
                    best_px, best_py, best_nx, best_ny = tx, py, 1.0, 0.0
            if gx - 1 >= 0 and int(air_map[gy * w + gx - 1]) <= 127:
                tx = cell_min_x - radius
                d = abs(tx - px)
                if d < best_dist:
                    best_dist = d
                    best_px, best_py, best_nx, best_ny = tx, py, -1.0, 0.0
            if gy + 1 < self.height and int(air_map[(gy + 1) * w + gx]) <= 127:
                ty = cell_max_y + radius
                d = abs(ty - py)
                if d < best_dist:
                    best_dist = d
                    best_px, best_py, best_nx, best_ny = px, ty, 0.0, 1.0
            if gy - 1 >= 0 and int(air_map[(gy - 1) * w + gx]) <= 127:
                ty = cell_min_y - radius
                d = abs(ty - py)
                if d < best_dist:
                    best_dist = d
                    best_px, best_py, best_nx, best_ny = px, ty, 0.0, -1.0
            if math.isfinite(best_dist):
                px, py = best_px, best_py
                collided = True
                nx, ny, nz = best_nx, best_ny, 0.0
                gx = int(math.floor((px - ox) * inv_c))
                gy = int(math.floor((py - oy) * inv_c))
                gx = 0 if gx < 0 else (w_max if gx > w_max else gx)
                gy = 0 if gy < 0 else (h_max if gy > h_max else gy)

        floor_h = self._floor_height_idx(gy * w + gx, pz)
        if pz < floor_h + radius:
            gx_p = gx + 1 if gx < w_max else w_max
            gy_p = gy + 1 if gy < h_max else h_max
            hx = self._floor_height_idx(gy * w + gx_p, pz)
            hy = self._floor_height_idx(gy_p * w + gx, pz)
            sx = -(hx - floor_h) * inv_c
            sy = -(hy - floor_h) * inv_c
            slen = math.sqrt(sx * sx + sy * sy + 1.0)
            inv_s = 1.0 / slen
            nx, ny, nz = sx * inv_s, sy * inv_s, inv_s
            pz = floor_h + radius
            collided = True

        if collided:
            return (px, py, pz, nx, ny, nz)
        return None

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        hit = self.resolve_sphere_xyz(x, y, z, radius)
        if hit is not None:
            return ContactResolution((hit[0], hit[1], hit[2]), True, (hit[3], hit[4], hit[5]))
        return ContactResolution((x, y, z), False, (0.0, 0.0, 1.0))


@dataclass(frozen=True)
class RagdollConfig:

    gravity: float = DEFAULT_GRAVITY
    dt: float = DEFAULT_DT
    substeps: int = DEFAULT_SUBSTEPS
    constraint_iterations: int = DEFAULT_CONSTRAINT_ITERS
    damping: float = DEFAULT_DAMPING
    friction: float = DEFAULT_FRICTION
    restitution: float = DEFAULT_RESTITUTION
    max_steps: int = DEFAULT_MAX_STEPS
    settle_energy: float = DEFAULT_SETTLE_ENERGY
    settle_speed: float = DEFAULT_SETTLE_SPEED
    settle_hold_steps: int = DEFAULT_SETTLE_HOLD_STEPS
    scale: float = 1.0


@dataclass(frozen=True)
class RagdollSettleResult:

    joint_positions: dict[str, Vec3]
    bone_lengths: dict[str, float]
    max_bone_length_error: float
    root_position: Vec3
    root_yaw: float
    rig_pose_patch: dict[str, Any]
    move_key_obj: dict[str, Any]
    steps_run: int
    settled: bool
    final_kinetic_energy: float
    final_max_speed: float
    sim_time_s: float = 0.0


def _solve_distance(
    positions: list[Vec3],
    inv_masses: list[float],
    i: int,
    j: int,
    rest_len: float,
) -> None:
    wi = inv_masses[i]
    wj = inv_masses[j]
    w_sum = wi + wj
    if w_sum <= 0.0:
        return
    delta = _v_sub(positions[j], positions[i])
    dist = _v_len(delta)
    if dist < 1e-8:
        positions[j] = (positions[i][0], positions[i][1], positions[i][2] + rest_len)
        return
    diff = (dist - rest_len) / (dist * w_sum)
    corr_i = _v_scale(delta, wi * diff)
    corr_j = _v_scale(delta, -wj * diff)
    positions[i] = _v_add(positions[i], corr_i)
    positions[j] = _v_add(positions[j], corr_j)


def _orthonormal_frame(left_vec: Vec3, up_vec: Vec3) -> tuple[Vec3, Vec3, Vec3]:
    up = _v_norm(up_vec, (0.0, 0.0, 1.0))
    fwd = _v_norm(_v_cross(left_vec, up), (1.0, 0.0, 0.0))
    left = _v_norm(_v_cross(up, fwd), (0.0, 1.0, 0.0))
    return fwd, left, up


def _pelvis_frame(positions: list[Vec3]) -> tuple[Vec3, Vec3, Vec3]:
    p_pelvis = positions[JOINT_INDEX["pelvis"]]
    p_spine = positions[JOINT_INDEX["spine"]]
    p_tl = positions[JOINT_INDEX["thigh_l"]]
    p_tr = positions[JOINT_INDEX["thigh_r"]]
    return _orthonormal_frame(_v_sub(p_tl, p_tr), _v_sub(p_spine, p_pelvis))


def _chest_frame(positions: list[Vec3]) -> tuple[Vec3, Vec3, Vec3]:
    p_spine = positions[JOINT_INDEX["spine"]]
    p_chest = positions[JOINT_INDEX["chest"]]
    p_al = positions[JOINT_INDEX["upper_arm_l"]]
    p_ar = positions[JOINT_INDEX["upper_arm_r"]]
    return _orthonormal_frame(_v_sub(p_al, p_ar), _v_sub(p_chest, p_spine))


def _apply_cone_limit(
    positions: list[Vec3],
    inv_masses: list[float],
    parent_idx: int,
    child_idx: int,
    rest_len: float,
    ref_dir: Vec3,
    max_angle_deg: float,
) -> None:
    if max_angle_deg >= 179.5:
        return
    wi = inv_masses[parent_idx]
    wj = inv_masses[child_idx]
    w_sum = wi + wj
    if w_sum <= 0.0:
        return
    delta = _v_sub(positions[child_idx], positions[parent_idx])
    dist = _v_len(delta)
    if dist < 1e-8:
        return
    cur_dir = _v_scale(delta, 1.0 / dist)
    ref = _v_norm(ref_dir, cur_dir)
    cos_a = _clamp(_v_dot(cur_dir, ref), -1.0, 1.0)
    max_rad = math.radians(max_angle_deg)
    cos_max = math.cos(max_rad)
    if cos_a >= cos_max:
        return
    perp = _v_sub(cur_dir, _v_scale(ref, cos_a))
    if _v_len_sq(perp) < 1e-10:
        ortho = (1.0, 0.0, 0.0) if abs(ref[0]) < 0.9 else (0.0, 1.0, 0.0)
        perp = _v_cross(ref, ortho)
    perp_u = _v_norm(perp)
    target_dir = _v_add(_v_scale(ref, cos_max), _v_scale(perp_u, math.sin(max_rad)))
    target_vec = _v_scale(target_dir, rest_len)
    err = _v_sub(target_vec, delta)
    positions[parent_idx] = _v_add(positions[parent_idx], _v_scale(err, -wi / w_sum))
    positions[child_idx] = _v_add(positions[child_idx], _v_scale(err, wj / w_sum))


def _apply_hinge_limit(
    positions: list[Vec3],
    inv_masses: list[float],
    grandparent_idx: int,
    parent_idx: int,
    child_idx: int,
    rest_len: float,
    bend_ref_fwd: Vec3,
    hinge_sign: float,
    max_bend_deg: float,
    lateral_slack_deg: float = 12.0,
) -> None:
    wp = inv_masses[parent_idx]
    wc = inv_masses[child_idx]
    w_sum = wp + wc
    if w_sum <= 0.0:
        return
    parent_dir = _v_norm(_v_sub(positions[parent_idx], positions[grandparent_idx]), (0.0, 0.0, -1.0))
    child_delta = _v_sub(positions[child_idx], positions[parent_idx])
    child_len = _v_len(child_delta)
    if child_len < 1e-8:
        return
    child_dir = _v_scale(child_delta, 1.0 / child_len)

    # Build hinge plane: parent_dir (straight = 0 deg) and bend_dir (90 deg flexion).
    bend_raw = _v_scale(bend_ref_fwd, hinge_sign)
    bend_proj = _v_sub(bend_raw, _v_scale(parent_dir, _v_dot(bend_raw, parent_dir)))
    if _v_len_sq(bend_proj) < 1e-8:
        return
    bend_dir = _v_norm(bend_proj)
    hinge_axis = _v_norm(_v_cross(parent_dir, bend_dir))

    c_straight = _v_dot(child_dir, parent_dir)
    c_bend = _v_dot(child_dir, bend_dir)
    c_lat = _v_dot(child_dir, hinge_axis)

    max_lat = math.sin(math.radians(lateral_slack_deg))
    lat_clamped = _clamp(c_lat, -max_lat, max_lat)

    bend_angle = math.atan2(c_bend, c_straight)
    clamped_angle = _clamp(bend_angle, 0.0, math.radians(max_bend_deg))

    if abs(clamped_angle - bend_angle) < 1e-6 and abs(lat_clamped - c_lat) < 1e-6:
        return

    in_plane_scale = math.sqrt(max(0.0, 1.0 - lat_clamped * lat_clamped))
    target_dir = _v_add(
        _v_add(
            _v_scale(parent_dir, math.cos(clamped_angle) * in_plane_scale),
            _v_scale(bend_dir, math.sin(clamped_angle) * in_plane_scale),
        ),
        _v_scale(hinge_axis, lat_clamped),
    )
    target_vec = _v_scale(_v_norm(target_dir, parent_dir), rest_len)
    err = _v_sub(target_vec, child_delta)
    positions[parent_idx] = _v_add(positions[parent_idx], _v_scale(err, -wp / w_sum))
    positions[child_idx] = _v_add(positions[child_idx], _v_scale(err, wc / w_sum))


def _dir_to_local_euler(
    world_dir: Vec3,
    rest_local_dir: Vec3,
    frame_fwd: Vec3,
    frame_left: Vec3,
    frame_up: Vec3,
) -> tuple[float, float, float]:
    u = _v_norm(world_dir, frame_up)
    lx = _v_dot(u, frame_fwd)
    ly = _v_dot(u, frame_left)
    lz = _v_dot(u, frame_up)
    cur = _v_norm((lx, ly, lz), rest_local_dir)
    rest = _v_norm(rest_local_dir, (0.0, 0.0, 1.0))

    dot = _clamp(_v_dot(rest, cur), -1.0, 1.0)
    angle = math.acos(dot)
    if angle < 1e-5:
        return (0.0, 0.0, 0.0)
    axis = _v_cross(rest, cur)
    if _v_len_sq(axis) < 1e-10:
        axis = (0.0, 1.0, 0.0)
    else:
        axis = _v_norm(axis)

    half = 0.5 * angle
    sh = math.sin(half)
    qx, qy, qz, qw = axis[0] * sh, axis[1] * sh, axis[2] * sh, math.cos(half)

    sinp = _clamp(2.0 * (qw * qy - qz * qx), -1.0, 1.0)
    pitch = math.degrees(math.asin(sinp))
    yaw = math.degrees(math.atan2(2.0 * (qw * qz + qx * qy), 1.0 - 2.0 * (qy * qy + qz * qz)))
    roll = math.degrees(math.atan2(2.0 * (qw * qx + qy * qz), 1.0 - 2.0 * (qx * qx + qy * qy)))
    return (
        round(_clamp(pitch, -rig_pose.BONE_ANGLE_LIMIT, rig_pose.BONE_ANGLE_LIMIT), 2) + 0.0,
        round(_clamp(yaw, -rig_pose.BONE_ANGLE_LIMIT, rig_pose.BONE_ANGLE_LIMIT), 2) + 0.0,
        round(_clamp(roll, -rig_pose.BONE_ANGLE_LIMIT, rig_pose.BONE_ANGLE_LIMIT), 2) + 0.0,
    )


def _extract_rig_pose_and_root(
    positions: list[Vec3],
    radii: list[float],
    scale: float,
) -> tuple[Vec3, float, dict[str, Any]]:
    p_fwd, p_left, p_up = _pelvis_frame(positions)
    c_fwd, c_left, c_up = _chest_frame(positions)

    pelvis_pos = positions[JOINT_INDEX["pelvis"]]
    lowest_z = min(positions[i][2] - radii[i] for i in range(len(positions)))
    root_position: Vec3 = (
        round(pelvis_pos[0], 4) + 0.0,
        round(pelvis_pos[1], 4) + 0.0,
        round(lowest_z, 4) + 0.0,
    )

    horiz_fwd = (p_fwd[0], p_fwd[1], 0.0)
    if _v_len_sq(horiz_fwd) < 1e-4:
        horiz_fwd = (p_up[0], p_up[1], 0.0)
    if _v_len_sq(horiz_fwd) < 1e-4:
        horiz_fwd = (1.0, 0.0, 0.0)
    root_yaw = round(_wrap_deg(math.degrees(math.atan2(horiz_fwd[1], horiz_fwd[0]))), 2) + 0.0

    # Pelvis tilt relative to upright yaw-aligned world frame.
    world_fwd = _rotate_z((1.0, 0.0, 0.0), root_yaw)
    world_left = _rotate_z((0.0, 1.0, 0.0), root_yaw)
    world_up = (0.0, 0.0, 1.0)

    pelvis_pitch = math.degrees(math.atan2(_v_dot(p_up, world_fwd), _v_dot(p_up, world_up)))
    pelvis_roll = math.degrees(math.atan2(-_v_dot(p_up, world_left), _v_dot(p_up, world_up)))
    pelvis_euler = [
        round(_clamp(pelvis_pitch, -rig_pose.BONE_ANGLE_LIMIT, rig_pose.BONE_ANGLE_LIMIT), 2) + 0.0,
        0.0,
        round(_clamp(pelvis_roll, -rig_pose.BONE_ANGLE_LIMIT, rig_pose.BONE_ANGLE_LIMIT), 2) + 0.0,
    ]

    # Compute per-bone local overrides in canonical Deadlock bone keys.
    bones: dict[str, list[float]] = {}
    if any(abs(a) >= 0.05 for a in pelvis_euler):
        bones[rig_pose.key_text(rig_pose.bone_key("pelvis"))] = pelvis_euler
    for idx, spec in enumerate(HUMANOID_JOINTS):
        if spec.parent is None:
            continue
        p_idx = JOINT_INDEX[spec.parent]
        world_dir = _v_sub(positions[idx], positions[p_idx])
        rest_dir = _v_sub(spec.rest_pos, HUMANOID_JOINTS[p_idx].rest_pos)
        if spec.name in ("neck", "head", "upper_arm_l", "forearm_l", "hand_l",
                         "upper_arm_r", "forearm_r", "hand_r"):
            f_fwd, f_left, f_up = c_fwd, c_left, c_up
        else:
            f_fwd, f_left, f_up = p_fwd, p_left, p_up
        euler = _dir_to_local_euler(world_dir, rest_dir, f_fwd, f_left, f_up)
        if any(abs(a) >= 0.05 for a in euler):
            bkey = rig_pose.key_text(rig_pose.bone_key(spec.bone_name))
            bones[bkey] = list(euler)

    def _angle_deg(a: Vec3, b: Vec3) -> float:
        return math.degrees(math.acos(_clamp(_v_dot(_v_norm(a), _v_norm(b)), -1.0, 1.0)))

    spine_dir = _v_norm(_v_sub(positions[JOINT_INDEX["chest"]], positions[JOINT_INDEX["pelvis"]]), p_up)
    head_dir = _v_norm(_v_sub(positions[JOINT_INDEX["head"]], positions[JOINT_INDEX["chest"]]), c_up)
    controls_raw: dict[str, float] = {
        "spine_bend": math.degrees(math.atan2(_v_dot(spine_dir, p_fwd), max(1e-4, _v_dot(spine_dir, p_up)))),
        "spine_lean": math.degrees(math.atan2(_v_dot(spine_dir, p_left), max(1e-4, _v_dot(spine_dir, p_up)))),
        "spine_twist": math.degrees(math.atan2(_v_dot(c_fwd, p_left), max(1e-4, _v_dot(c_fwd, p_fwd)))),
        "head_pitch": math.degrees(math.atan2(_v_dot(head_dir, c_fwd), max(1e-4, _v_dot(head_dir, c_up)))),
        "head_roll": math.degrees(math.atan2(_v_dot(head_dir, c_left), max(1e-4, _v_dot(head_dir, c_up)))),
    }

    for side, s_sign in (("l", 1.0), ("r", -1.0)):
        u_arm = _v_norm(_v_sub(positions[JOINT_INDEX[f"forearm_{side}"]],
                               positions[JOINT_INDEX[f"upper_arm_{side}"]]), (0.0, 0.0, -1.0))
        l_arm = _v_norm(_v_sub(positions[JOINT_INDEX[f"hand_{side}"]],
                               positions[JOINT_INDEX[f"forearm_{side}"]]), (0.0, 0.0, -1.0))
        controls_raw[f"arm_{side}_raise"] = math.degrees(
            math.atan2(_v_dot(u_arm, _v_scale(c_left, s_sign)), max(1e-4, -_v_dot(u_arm, c_up)))
        )
        controls_raw[f"arm_{side}_swing"] = math.degrees(
            math.atan2(_v_dot(u_arm, c_fwd), max(1e-4, -_v_dot(u_arm, c_up)))
        )
        controls_raw[f"elbow_{side}"] = _angle_deg(u_arm, l_arm)

        u_leg = _v_norm(_v_sub(positions[JOINT_INDEX[f"calf_{side}"]],
                               positions[JOINT_INDEX[f"thigh_{side}"]]), (0.0, 0.0, -1.0))
        l_leg = _v_norm(_v_sub(positions[JOINT_INDEX[f"foot_{side}"]],
                               positions[JOINT_INDEX[f"calf_{side}"]]), (0.0, 0.0, -1.0))
        controls_raw[f"leg_{side}_stride"] = math.degrees(
            math.atan2(_v_dot(u_leg, p_fwd), max(1e-4, -_v_dot(u_leg, p_up)))
        )
        controls_raw[f"knee_{side}"] = _angle_deg(u_leg, l_leg)

    controls = {}
    for name, deg in controls_raw.items():
        clamped = round(rig_pose.clamp_control(name, _finite_float(deg, 0.0)), 2) + 0.0
        if abs(clamped) >= 0.05:
            controls[name] = clamped

    pose_candidate: dict[str, Any] = {
        "preset": rig_pose.POSED,
        "controls": controls,
        "bones": bones,
    }
    validated_pose = rig_pose.validate(pose_candidate)
    return root_position, root_yaw, validated_pose


def settle_ragdoll(
    origin: Vec3 = (0.0, 0.0, 0.0),
    *,
    yaw: float = 0.0,
    surface: SurfaceSampler | None = None,
    impulse: Vec3 = (0.0, 0.0, 0.0),
    angular_velocity: Vec3 = (0.0, 0.0, 0.0),
    config: RagdollConfig | None = None,
) -> RagdollSettleResult:
    cfg = config or RagdollConfig()
    surf: SurfaceSampler = surface if surface is not None else FlatFloorSurface(0.0)

    safe_origin = _finite_vec3(origin, (0.0, 0.0, 0.0))
    safe_yaw = _wrap_deg(_finite_float(yaw, 0.0))
    safe_impulse = _finite_vec3(impulse, (0.0, 0.0, 0.0), limit=MAX_IMPULSE)
    safe_spin_deg = _finite_vec3(angular_velocity, (0.0, 0.0, 0.0), limit=MAX_ANGULAR_SPEED_DEG)
    safe_spin_rad = (
        math.radians(safe_spin_deg[0]),
        math.radians(safe_spin_deg[1]),
        math.radians(safe_spin_deg[2]),
    )

    scale = _clamp(_finite_float(cfg.scale, 1.0), 0.1, 10.0)
    gravity = _clamp(_finite_float(cfg.gravity, DEFAULT_GRAVITY), 0.0, 4000.0)
    dt_step = _clamp(_finite_float(cfg.dt, DEFAULT_DT), 1.0 / 240.0, 1.0 / 15.0)
    substeps = max(1, min(8, int(cfg.substeps)))
    dt = dt_step / substeps
    iters = max(2, min(32, int(cfg.constraint_iterations)))
    damping = _clamp(_finite_float(cfg.damping, DEFAULT_DAMPING), 0.0, 30.0)
    friction = _clamp(_finite_float(cfg.friction, DEFAULT_FRICTION), 0.0, 1.0)
    max_steps = max(1, min(3600, int(cfg.max_steps)))
    settle_energy = max(0.0, _finite_float(cfg.settle_energy, DEFAULT_SETTLE_ENERGY))
    settle_speed = max(0.0, _finite_float(cfg.settle_speed, DEFAULT_SETTLE_SPEED))
    hold_target = max(1, int(cfg.settle_hold_steps))

    n = len(HUMANOID_JOINTS)
    masses = [max(0.1, spec.mass) for spec in HUMANOID_JOINTS]
    inv_masses = [1.0 / m for m in masses]
    radii = [max(0.5, spec.radius * scale) for spec in HUMANOID_JOINTS]

    positions: list[Vec3] = []
    for spec in HUMANOID_JOINTS:
        local = _v_scale(spec.rest_pos, scale)
        rotated = _rotate_z(local, safe_yaw)
        positions.append(_v_add(safe_origin, rotated))

    bone_constraints: list[tuple[int, int, float]] = []
    for idx, spec in enumerate(HUMANOID_JOINTS):
        if spec.parent is not None:
            p_idx = JOINT_INDEX[spec.parent]
            rest_len = _v_len(_v_sub(spec.rest_pos, HUMANOID_JOINTS[p_idx].rest_pos)) * scale
            bone_constraints.append((p_idx, idx, rest_len))

    brace_constraints: list[tuple[int, int, float]] = []
    for a_name, b_name in _STRUCTURAL_BRACES:
        ia, ib = JOINT_INDEX[a_name], JOINT_INDEX[b_name]
        rest_len = _v_len(_v_sub(HUMANOID_JOINTS[ib].rest_pos, HUMANOID_JOINTS[ia].rest_pos)) * scale
        brace_constraints.append((ia, ib, rest_len))

    pelvis_start = positions[JOINT_INDEX["pelvis"]]
    prev_positions: list[Vec3] = []
    is_static_drop = _v_len_sq(safe_impulse) < 1e-6 and _v_len_sq(safe_spin_rad) < 1e-6
    for idx, pos in enumerate(positions):
        rel = _v_sub(pos, pelvis_start)
        v_spin = _v_cross(safe_spin_rad, rel)
        v0 = _v_add(safe_impulse, v_spin)
        if is_static_drop and idx > 0:
            height_bias = max(0.0, rel[2]) * 0.45
            lean = _rotate_z((height_bias, -height_bias * 0.25, 0.0), safe_yaw)
            v0 = _v_add(v0, lean)
        v_len = _v_len(v0)
        if v_len > MAX_SPEED:
            v0 = _v_scale(v0, MAX_SPEED / v_len)
        prev_positions.append(_v_sub(pos, _v_scale(v0, dt)))

    damp_factor = math.exp(-damping * dt)
    grav_dz = -gravity * dt * dt
    restitution_clamped = _clamp(_finite_float(cfg.restitution, DEFAULT_RESTITUTION), 0.0, 0.5)
    inv_dt = 1.0 / dt
    damp_inv_dt = damp_factor * inv_dt
    max_speed_sq = MAX_SPEED * MAX_SPEED
    static_thresh = 10.0 * dt
    static_thresh_sq = static_thresh * static_thresh
    vn_thresh = 4.0 * dt
    one_minus_friction = 1.0 - friction

    # Flat mutable coordinate arrays eliminate per-step Vec3 tuple allocations.
    px = [p[0] for p in positions]
    py = [p[1] for p in positions]
    pz = [p[2] for p in positions]
    ox = [p[0] for p in prev_positions]
    oy = [p[1] for p in prev_positions]
    oz = [p[2] for p in prev_positions]
    gnx = [0.0] * n
    gny = [0.0] * n
    gnz = [1.0] * n
    grounded = [False] * n

    # Precompute weighted distance constraints (bone + structural braces) and mid-capsule radii.
    bone_dist = tuple(
        (p, c, r_len, inv_masses[p] / (inv_masses[p] + inv_masses[c]), inv_masses[c] / (inv_masses[p] + inv_masses[c]))
        for p, c, r_len in bone_constraints
        if (inv_masses[p] + inv_masses[c]) > 0.0
    )
    all_dist = bone_dist + tuple(
        (ia, ib, r_len, inv_masses[ia] / (inv_masses[ia] + inv_masses[ib]), inv_masses[ib] / (inv_masses[ia] + inv_masses[ib]))
        for ia, ib, r_len in brace_constraints
        if (inv_masses[ia] + inv_masses[ib]) > 0.0
    )
    bone_mids = tuple((p, c, 0.5 * (radii[p] + radii[c])) for p, c, _ in bone_constraints)

    # Hoist all joint indices, rest lengths, and cone/hinge trig constants outside the loop.
    i_pelvis = JOINT_INDEX["pelvis"]
    i_spine = JOINT_INDEX["spine"]
    i_chest = JOINT_INDEX["chest"]
    i_neck = JOINT_INDEX["neck"]
    i_head = JOINT_INDEX["head"]
    i_ual = JOINT_INDEX["upper_arm_l"]
    i_fal = JOINT_INDEX["forearm_l"]
    i_hl = JOINT_INDEX["hand_l"]
    i_uar = JOINT_INDEX["upper_arm_r"]
    i_far = JOINT_INDEX["forearm_r"]
    i_hr = JOINT_INDEX["hand_r"]
    i_tl = JOINT_INDEX["thigh_l"]
    i_kl = JOINT_INDEX["calf_l"]
    i_ftl = JOINT_INDEX["foot_l"]
    i_tr = JOINT_INDEX["thigh_r"]
    i_kr = JOINT_INDEX["calf_r"]
    i_ftr = JOINT_INDEX["foot_r"]

    def _cone_spec(pi: int, ci: int, r_len: float):
        deg = HUMANOID_JOINTS[ci].cone_limit_deg
        rad = math.radians(deg)
        wsum = inv_masses[pi] + inv_masses[ci]
        return (pi, ci, r_len, math.cos(rad), math.sin(rad), inv_masses[pi] / wsum, inv_masses[ci] / wsum)

    def _hinge_spec(gp: int, pi: int, ci: int, sign: float):
        r_len = _v_len(_v_sub(HUMANOID_JOINTS[ci].rest_pos, HUMANOID_JOINTS[pi].rest_pos)) * scale
        max_rad = math.radians(HUMANOID_JOINTS[ci].hinge_max_deg or 140.0)
        wsum = inv_masses[pi] + inv_masses[ci]
        return (gp, pi, ci, r_len, sign, max_rad, inv_masses[pi] / wsum, inv_masses[ci] / wsum)

    c_pelvis_spine = _cone_spec(i_pelvis, i_spine, bone_constraints[0][2])
    c_spine_chest = _cone_spec(i_spine, i_chest, bone_constraints[1][2])
    c_chest_neck = _cone_spec(i_chest, i_neck, bone_constraints[2][2])
    c_neck_head = _cone_spec(i_neck, i_head, bone_constraints[3][2])

    arm_len_l = _v_len(_v_sub(HUMANOID_JOINTS[i_fal].rest_pos, HUMANOID_JOINTS[i_ual].rest_pos)) * scale
    arm_len_r = _v_len(_v_sub(HUMANOID_JOINTS[i_far].rest_pos, HUMANOID_JOINTS[i_uar].rest_pos)) * scale
    c_arm_l = _cone_spec(i_ual, i_fal, arm_len_l)
    c_arm_r = _cone_spec(i_uar, i_far, arm_len_r)
    h_arm_l = _hinge_spec(i_ual, i_fal, i_hl, 1.0)
    h_arm_r = _hinge_spec(i_uar, i_far, i_hr, 1.0)

    thigh_len_l = _v_len(_v_sub(HUMANOID_JOINTS[i_kl].rest_pos, HUMANOID_JOINTS[i_tl].rest_pos)) * scale
    thigh_len_r = _v_len(_v_sub(HUMANOID_JOINTS[i_kr].rest_pos, HUMANOID_JOINTS[i_tr].rest_pos)) * scale
    c_leg_l = _cone_spec(i_tl, i_kl, thigh_len_l)
    c_leg_r = _cone_spec(i_tr, i_kr, thigh_len_r)
    h_leg_l = _hinge_spec(i_tl, i_kl, i_ftl, -1.0)
    h_leg_r = _hinge_spec(i_tr, i_kr, i_ftr, -1.0)
    max_lat_sin = math.sin(math.radians(12.0))

    sqrt = math.sqrt
    isfinite = math.isfinite
    atan2 = math.atan2
    cos_fn = math.cos
    sin_fn = math.sin
    half_iters = iters // 2
    resolve_xyz = getattr(surf, "resolve_sphere_xyz", None)
    resolve_slow = surf.resolve_sphere
    sx0, sy0, sz0 = safe_origin

    def _frame_from(lx: float, ly: float, lz: float, ux: float, uy: float, uz: float):
        ul = sqrt(ux * ux + uy * uy + uz * uz)
        if ul < 1e-8 or not isfinite(ul):
            ux, uy, uz = 0.0, 0.0, 1.0
        else:
            inv = 1.0 / ul
            ux *= inv; uy *= inv; uz *= inv
        fx = ly * uz - lz * uy
        fy = lz * ux - lx * uz
        fz = lx * uy - ly * ux
        fl = sqrt(fx * fx + fy * fy + fz * fz)
        if fl < 1e-8 or not isfinite(fl):
            fx, fy, fz = 1.0, 0.0, 0.0
        else:
            inv = 1.0 / fl
            fx *= inv; fy *= inv; fz *= inv
        nlx = uy * fz - uz * fy
        nly = uz * fx - ux * fz
        nlz = ux * fy - uy * fx
        nll = sqrt(nlx * nlx + nly * nly + nlz * nlz)
        if nll < 1e-8 or not isfinite(nll):
            nlx, nly, nlz = 0.0, 1.0, 0.0
        else:
            inv = 1.0 / nll
            nlx *= inv; nly *= inv; nlz *= inv
        return fx, fy, fz, nlx, nly, nlz, ux, uy, uz

    def _cone_fast(spec, rx: float, ry: float, rz: float) -> None:
        pi, ci, r_len, cos_max, sin_max, wi_w, wj_w = spec
        dx = px[ci] - px[pi]
        dy = py[ci] - py[pi]
        dz = pz[ci] - pz[pi]
        dist = sqrt(dx * dx + dy * dy + dz * dz)
        if dist < 1e-8:
            return
        inv_d = 1.0 / dist
        cdx, cdy, cdz = dx * inv_d, dy * inv_d, dz * inv_d
        rl = sqrt(rx * rx + ry * ry + rz * rz)
        if rl < 1e-8:
            rx, ry, rz = cdx, cdy, cdz
        else:
            inv_r = 1.0 / rl
            rx *= inv_r; ry *= inv_r; rz *= inv_r
        cos_a = cdx * rx + cdy * ry + cdz * rz
        if cos_a > 1.0:
            cos_a = 1.0
        elif cos_a < -1.0:
            cos_a = -1.0
        if cos_a >= cos_max:
            return
        ppx = cdx - rx * cos_a
        ppy = cdy - ry * cos_a
        ppz = cdz - rz * cos_a
        pl2 = ppx * ppx + ppy * ppy + ppz * ppz
        if pl2 < 1e-10:
            if abs(rx) < 0.9:
                ppx, ppy, ppz = 0.0, rz, -ry
            else:
                ppx, ppy, ppz = -rz, 0.0, rx
            pl2 = ppx * ppx + ppy * ppy + ppz * ppz
        inv_p = 1.0 / sqrt(pl2) if pl2 > 1e-16 else 0.0
        ppx *= inv_p; ppy *= inv_p; ppz *= inv_p
        ex = (rx * cos_max + ppx * sin_max) * r_len - dx
        ey = (ry * cos_max + ppy * sin_max) * r_len - dy
        ez = (rz * cos_max + ppz * sin_max) * r_len - dz
        px[pi] -= ex * wi_w; py[pi] -= ey * wi_w; pz[pi] -= ez * wi_w
        px[ci] += ex * wj_w; py[ci] += ey * wj_w; pz[ci] += ez * wj_w

    def _hinge_fast(spec, bfx: float, bfy: float, bfz: float) -> None:
        gp, pi, ci, r_len, sign, max_bend_rad, wp_w, wc_w = spec
        pdx = px[pi] - px[gp]
        pdy = py[pi] - py[gp]
        pdz = pz[pi] - pz[gp]
        pl = sqrt(pdx * pdx + pdy * pdy + pdz * pdz)
        if pl < 1e-8:
            pdx, pdy, pdz = 0.0, 0.0, -1.0
        else:
            inv_pl = 1.0 / pl
            pdx *= inv_pl; pdy *= inv_pl; pdz *= inv_pl
        cdx = px[ci] - px[pi]
        cdy = py[ci] - py[pi]
        cdz = pz[ci] - pz[pi]
        cl = sqrt(cdx * cdx + cdy * cdy + cdz * cdz)
        if cl < 1e-8:
            return
        inv_cl = 1.0 / cl
        udx, udy, udz = cdx * inv_cl, cdy * inv_cl, cdz * inv_cl
        brx, bry, brz = bfx * sign, bfy * sign, bfz * sign
        dot_bp = brx * pdx + bry * pdy + brz * pdz
        bpx = brx - pdx * dot_bp
        bpy = bry - pdy * dot_bp
        bpz = brz - pdz * dot_bp
        bp2 = bpx * bpx + bpy * bpy + bpz * bpz
        if bp2 < 1e-8:
            return
        inv_bp = 1.0 / sqrt(bp2)
        bpx *= inv_bp; bpy *= inv_bp; bpz *= inv_bp
        hax = pdy * bpz - pdz * bpy
        hay = pdz * bpx - pdx * bpz
        haz = pdx * bpy - pdy * bpx
        hl = sqrt(hax * hax + hay * hay + haz * haz)
        if hl < 1e-8:
            hax, hay, haz = 0.0, 0.0, 1.0
        else:
            inv_h = 1.0 / hl
            hax *= inv_h; hay *= inv_h; haz *= inv_h
        c_straight = udx * pdx + udy * pdy + udz * pdz
        c_bend = udx * bpx + udy * bpy + udz * bpz
        c_lat = udx * hax + udy * hay + udz * haz
        lat_c = -max_lat_sin if c_lat < -max_lat_sin else (max_lat_sin if c_lat > max_lat_sin else c_lat)
        bend_a = atan2(c_bend, c_straight)
        clamp_a = 0.0 if bend_a < 0.0 else (max_bend_rad if bend_a > max_bend_rad else bend_a)
        if abs(clamp_a - bend_a) < 1e-6 and abs(lat_c - c_lat) < 1e-6:
            return
        rem2 = 1.0 - lat_c * lat_c
        in_plane = sqrt(rem2) if rem2 > 0.0 else 0.0
        ca = cos_fn(clamp_a) * in_plane
        sa = sin_fn(clamp_a) * in_plane
        tx = pdx * ca + bpx * sa + hax * lat_c
        ty = pdy * ca + bpy * sa + hay * lat_c
        tz = pdz * ca + bpz * sa + haz * lat_c
        tl = sqrt(tx * tx + ty * ty + tz * tz)
        if tl < 1e-8:
            tx, ty, tz = pdx, pdy, pdz
        else:
            inv_t = 1.0 / tl
            tx *= inv_t; ty *= inv_t; tz *= inv_t
        ex = tx * r_len - cdx
        ey = ty * r_len - cdy
        ez = tz * r_len - cdz
        px[pi] -= ex * wp_w; py[pi] -= ey * wp_w; pz[pi] -= ez * wp_w
        px[ci] += ex * wc_w; py[ci] += ey * wc_w; pz[ci] += ez * wc_w

    calm_steps = 0
    steps_run = 0
    settled = False
    kinetic_energy = 0.0
    max_speed = 0.0

    for step in range(1, max_steps + 1):
        steps_run = step
        for _ in range(substeps):
            for i in range(n):
                vx = (px[i] - ox[i]) * damp_inv_dt
                vy = (py[i] - oy[i]) * damp_inv_dt
                vz = (pz[i] - oz[i]) * damp_inv_dt
                spd_sq = vx * vx + vy * vy + vz * vz
                if spd_sq > max_speed_sq:
                    sc = MAX_SPEED / sqrt(spd_sq)
                    vx *= sc; vy *= sc; vz *= sc
                ox[i] = px[i]; oy[i] = py[i]; oz[i] = pz[i]
                px[i] += vx * dt
                py[i] += vy * dt
                pz[i] += vz * dt + grav_dz

            for i in range(n):
                grounded[i] = False
                gnx[i] = 0.0; gny[i] = 0.0; gnz[i] = 1.0

            for it in range(iters):
                for ia, ib, r_len, wi_w, wj_w in all_dist:
                    dx = px[ib] - px[ia]
                    dy = py[ib] - py[ia]
                    dz = pz[ib] - pz[ia]
                    dist = sqrt(dx * dx + dy * dy + dz * dz)
                    if dist < 1e-8:
                        px[ib] = px[ia]; py[ib] = py[ia]; pz[ib] = pz[ia] + r_len
                    else:
                        diff = (dist - r_len) / dist
                        di = diff * wi_w
                        dj = diff * wj_w
                        px[ia] += dx * di; py[ia] += dy * di; pz[ia] += dz * di
                        px[ib] -= dx * dj; py[ib] -= dy * dj; pz[ib] -= dz * dj

                if it >= half_iters:
                    p_fx, p_fy, p_fz, _plx, _ply, _plz, p_ux, p_uy, p_uz = _frame_from(
                        px[i_tl] - px[i_tr], py[i_tl] - py[i_tr], pz[i_tl] - pz[i_tr],
                        px[i_spine] - px[i_pelvis], py[i_spine] - py[i_pelvis], pz[i_spine] - pz[i_pelvis],
                    )
                    c_fx, c_fy, c_fz, c_lx, c_ly, c_lz, c_ux, c_uy, c_uz = _frame_from(
                        px[i_ual] - px[i_uar], py[i_ual] - py[i_uar], pz[i_ual] - pz[i_uar],
                        px[i_chest] - px[i_spine], py[i_chest] - py[i_spine], pz[i_chest] - pz[i_spine],
                    )
                    _cone_fast(c_pelvis_spine, p_ux, p_uy, p_uz)
                    _cone_fast(c_spine_chest, p_ux, p_uy, p_uz)
                    _cone_fast(c_chest_neck, c_ux, c_uy, c_uz)
                    _cone_fast(c_neck_head, c_ux, c_uy, c_uz)

                    _cone_fast(c_arm_l, -0.9 * c_ux + 0.35 * c_lx, -0.9 * c_uy + 0.35 * c_ly, -0.9 * c_uz + 0.35 * c_lz)
                    _hinge_fast(h_arm_l, c_fx, c_fy, c_fz)
                    _cone_fast(c_arm_r, -0.9 * c_ux - 0.35 * c_lx, -0.9 * c_uy - 0.35 * c_ly, -0.9 * c_uz - 0.35 * c_lz)
                    _hinge_fast(h_arm_r, c_fx, c_fy, c_fz)

                    _cone_fast(c_leg_l, -p_ux, -p_uy, -p_uz)
                    _hinge_fast(h_leg_l, p_fx, p_fy, p_fz)
                    _cone_fast(c_leg_r, -p_ux, -p_uy, -p_uz)
                    _hinge_fast(h_leg_r, p_fx, p_fy, p_fz)

                if resolve_xyz is not None:
                    for i in range(n):
                        hit = resolve_xyz(px[i], py[i], pz[i], radii[i])
                        if hit is not None:
                            px[i], py[i], pz[i], gnx[i], gny[i], gnz[i] = hit
                            grounded[i] = True
                    for p_idx, c_idx, mid_r in bone_mids:
                        mx = 0.5 * (px[p_idx] + px[c_idx])
                        my = 0.5 * (py[p_idx] + py[c_idx])
                        mz = 0.5 * (pz[p_idx] + pz[c_idx])
                        hit = resolve_xyz(mx, my, mz, mid_r)
                        if hit is not None:
                            push_x = hit[0] - mx
                            push_y = hit[1] - my
                            push_z = hit[2] - mz
                            px[p_idx] += push_x; py[p_idx] += push_y; pz[p_idx] += push_z
                            px[c_idx] += push_x; py[c_idx] += push_y; pz[c_idx] += push_z
                            grounded[p_idx] = True
                            grounded[c_idx] = True
                else:
                    for i in range(n):
                        res = resolve_slow(px[i], py[i], pz[i], radii[i])
                        if res.collided:
                            px[i], py[i], pz[i] = res.position
                            gnx[i], gny[i], gnz[i] = res.normal
                            grounded[i] = True
                    for p_idx, c_idx, mid_r in bone_mids:
                        mx = 0.5 * (px[p_idx] + px[c_idx])
                        my = 0.5 * (py[p_idx] + py[c_idx])
                        mz = 0.5 * (pz[p_idx] + pz[c_idx])
                        res = resolve_slow(mx, my, mz, mid_r)
                        if res.collided:
                            push_x = res.position[0] - mx
                            push_y = res.position[1] - my
                            push_z = res.position[2] - mz
                            px[p_idx] += push_x; py[p_idx] += push_y; pz[p_idx] += push_z
                            px[c_idx] += push_x; py[c_idx] += push_y; pz[c_idx] += push_z
                            grounded[p_idx] = True
                            grounded[c_idx] = True

            for _ in range(3):
                for ia, ib, r_len, wi_w, wj_w in bone_dist:
                    dx = px[ib] - px[ia]
                    dy = py[ib] - py[ia]
                    dz = pz[ib] - pz[ia]
                    dist = sqrt(dx * dx + dy * dy + dz * dz)
                    if dist < 1e-8:
                        px[ib] = px[ia]; py[ib] = py[ia]; pz[ib] = pz[ia] + r_len
                    else:
                        diff = (dist - r_len) / dist
                        di = diff * wi_w
                        dj = diff * wj_w
                        px[ia] += dx * di; py[ia] += dy * di; pz[ia] += dz * di
                        px[ib] -= dx * dj; py[ib] -= dy * dj; pz[ib] -= dz * dj
                if resolve_xyz is not None:
                    for i in range(n):
                        hit = resolve_xyz(px[i], py[i], pz[i], radii[i])
                        if hit is not None:
                            px[i], py[i], pz[i], gnx[i], gny[i], gnz[i] = hit
                            grounded[i] = True
                else:
                    for i in range(n):
                        res = resolve_slow(px[i], py[i], pz[i], radii[i])
                        if res.collided:
                            px[i], py[i], pz[i] = res.position
                            gnx[i], gny[i], gnz[i] = res.normal
                            grounded[i] = True

            if friction > 0.0:
                for i in range(n):
                    if not grounded[i]:
                        continue
                    dx = px[i] - ox[i]
                    dy = py[i] - oy[i]
                    dz = pz[i] - oz[i]
                    if dx * dx + dy * dy + dz * dz < static_thresh_sq:
                        ox[i] = px[i]; oy[i] = py[i]; oz[i] = pz[i]
                        continue
                    nx_i, ny_i, nz_i = gnx[i], gny[i], gnz[i]
                    vn = dx * nx_i + dy * ny_i + dz * nz_i
                    vtx = dx - nx_i * vn
                    vty = dy - ny_i * vn
                    vtz = dz - nz_i * vn
                    if vtx * vtx + vty * vty + vtz * vtz < static_thresh_sq:
                        kvx = kvy = kvz = 0.0
                    else:
                        kvx = vtx * one_minus_friction
                        kvy = vty * one_minus_friction
                        kvz = vtz * one_minus_friction
                    kept_vn = (vn if vn > 0.0 else 0.0) * restitution_clamped
                    if kept_vn < vn_thresh:
                        kept_vn = 0.0
                    ox[i] = px[i] - (kvx + nx_i * kept_vn)
                    oy[i] = py[i] - (kvy + ny_i * kept_vn)
                    oz[i] = pz[i] - (kvz + nz_i * kept_vn)

        ke = 0.0
        step_max_speed_sq = 0.0
        for i in range(n):
            vx = (px[i] - ox[i]) * inv_dt
            vy = (py[i] - oy[i]) * inv_dt
            vz = (pz[i] - oz[i]) * inv_dt
            spd_sq = vx * vx + vy * vy + vz * vz
            if not isfinite(spd_sq):
                px[i] = ox[i] = sx0
                py[i] = oy[i] = sy0
                pz[i] = oz[i] = sz0
                spd_sq = 0.0
            ke += 0.5 * masses[i] * spd_sq
            if spd_sq > step_max_speed_sq:
                step_max_speed_sq = spd_sq
        kinetic_energy = ke
        max_speed = sqrt(step_max_speed_sq)

        if kinetic_energy <= settle_energy and max_speed <= settle_speed:
            calm_steps += 1
            if calm_steps >= hold_target:
                settled = True
                break
        else:
            calm_steps = 0

    positions = [(px[i], py[i], pz[i]) for i in range(n)]

    bone_lengths: dict[str, float] = {}
    max_rel_err = 0.0
    for p_idx, c_idx, r_len in bone_constraints:
        actual = _v_len(_v_sub(positions[c_idx], positions[p_idx]))
        bone_lengths[HUMANOID_JOINTS[c_idx].name] = round(actual, 4) + 0.0
        if r_len > 1e-6:
            max_rel_err = max(max_rel_err, abs(actual - r_len) / r_len)

    root_position, root_yaw, pose_patch = _extract_rig_pose_and_root(positions, radii, scale)
    move_key_obj: dict[str, Any] = {
        "position": list(root_position),
        "angles": [0.0, root_yaw, 0.0],
        "scale": round(scale, 4) + 0.0,
        "visible": True,
    }
    joint_map = {
        HUMANOID_JOINTS[i].name: (
            round(positions[i][0], 4) + 0.0,
            round(positions[i][1], 4) + 0.0,
            round(positions[i][2], 4) + 0.0,
        )
        for i in range(n)
    }

    return RagdollSettleResult(
        joint_positions=joint_map,
        bone_lengths=bone_lengths,
        max_bone_length_error=round(max_rel_err, 6) + 0.0,
        root_position=root_position,
        root_yaw=root_yaw,
        rig_pose_patch=pose_patch,
        move_key_obj=move_key_obj,
        steps_run=steps_run,
        settled=settled,
        final_kinetic_energy=round(kinetic_energy, 4) + 0.0,
        final_max_speed=round(max_speed, 4) + 0.0,
        sim_time_s=round(steps_run * dt_step, 4) + 0.0,
    )


def settle_ragdoll_to_timeline(
    timeline: dict[str, Any] | None,
    uid: int,
    time_s: float,
    origin: Vec3 = (0.0, 0.0, 0.0),
    *,
    yaw: float = 0.0,
    surface: SurfaceSampler | None = None,
    impulse: Vec3 = (0.0, 0.0, 0.0),
    angular_velocity: Vec3 = (0.0, 0.0, 0.0),
    config: RagdollConfig | None = None,
    easing: str = anim_timeline.DEFAULT_EASING,
    base_pose: dict[str, Any] | None = None,
    actor_scale: float | None = None,
    actor_visible: bool = True,
    write_move_key: bool = True,
) -> tuple[dict[str, Any], RagdollSettleResult]:
    """Settle a ragdoll and write Pose + Move keyframes into ``timeline`` as one step.

    Returns ``(updated_timeline, result)`` without mutating the input ``timeline``
    so the caller can commit it as a single Undo step.
    """
    cfg = config or RagdollConfig()
    if actor_scale is not None:
        cfg = RagdollConfig(
            gravity=cfg.gravity,
            dt=cfg.dt,
            substeps=cfg.substeps,
            constraint_iterations=cfg.constraint_iterations,
            damping=cfg.damping,
            friction=cfg.friction,
            restitution=cfg.restitution,
            max_steps=cfg.max_steps,
            settle_energy=cfg.settle_energy,
            settle_speed=cfg.settle_speed,
            settle_hold_steps=cfg.settle_hold_steps,
            scale=actor_scale,
        )

    result = settle_ragdoll(
        origin,
        yaw=yaw,
        surface=surface,
        impulse=impulse,
        angular_velocity=angular_velocity,
        config=cfg,
    )

    merged_pose = dict(rig_pose.validate(base_pose or {}))
    for key in ("controls", "bones", "root_pos", "root_rot"):
        if key in result.rig_pose_patch:
            merged_pose[key] = result.rig_pose_patch[key]
        else:
            merged_pose.pop(key, None)
    merged_pose.pop("ik", None)
    merged_pose["preset"] = rig_pose.POSED
    validated_pose = rig_pose.validate(merged_pose)

    updated, _ = anim_timeline.capture_pose(
        timeline,
        uid,
        time_s,
        validated_pose,
        easing=easing,
    )
    if write_move_key:
        move_obj = dict(result.move_key_obj)
        move_obj["visible"] = bool(actor_visible)
        updated, _ = anim_timeline.capture_move(
            updated,
            uid,
            time_s,
            move_obj,
            easing=easing,
        )

    updated = anim_timeline.validate(updated)
    return updated, result
