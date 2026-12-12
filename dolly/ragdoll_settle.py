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
DEFAULT_GRAVITY = 600.0            # u / s^2 downward (-Z)
DEFAULT_DT = 1.0 / 60.0            # seconds per simulation step
DEFAULT_SUBSTEPS = 2               # integration substeps per step
DEFAULT_CONSTRAINT_ITERS = 12      # XPBD distance + joint-limit passes per substep
DEFAULT_DAMPING = 2.2              # 1 / s linear velocity damping
DEFAULT_FRICTION = 0.72            # tangential ground friction (0..1)
DEFAULT_RESTITUTION = 0.08         # low bounce for natural body settle
DEFAULT_MAX_STEPS = 360            # 6 seconds of sim time at 60 Hz
DEFAULT_SETTLE_ENERGY = 45.0       # total kinetic energy threshold (~1 u/s RMS across 82.3 mass)
DEFAULT_SETTLE_SPEED = 2.5         # max joint speed threshold (u / s)
DEFAULT_SETTLE_HOLD_STEPS = 6      # consecutive calm steps before termination
MAX_SPEED = 2400.0                 # hard clamp on any joint speed (u / s)
MAX_IMPULSE = 2400.0               # hard clamp on initial linear impulse (u / s)
MAX_ANGULAR_SPEED_DEG = 720.0      # hard clamp on initial spin (deg / s)
MAP_GRID_NO_FLOOR_Z = -1.0e5       # sentinel below which a MapGrid floor layer is empty


# -- small pure-stdlib 3D vector helpers ----------------------------------------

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


# -- articulated humanoid skeleton definition -----------------------------------

@dataclass(frozen=True)
class JointSpec:
    """One articulated humanoid joint in bind/rest space (model units, +X fwd, +Y left, +Z up)."""

    name: str
    parent: str | None
    rest_pos: Vec3
    radius: float
    mass: float
    bone_name: str
    cone_limit_deg: float = 65.0
    hinge_max_deg: float | None = None
    hinge_sign: float = 0.0  # +1 bends toward +fwd (elbow), -1 bends toward -fwd (knee)


# 17-joint humanoid ragdoll chain:
#   pelvis -> spine -> chest -> neck -> head
#   chest  -> upper_arm_l -> forearm_l -> hand_l
#   chest  -> upper_arm_r -> forearm_r -> hand_r
#   pelvis -> thigh_l -> calf_l -> foot_l
#   pelvis -> thigh_r -> calf_r -> foot_r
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

# Rigid structural cross-braces keeping shoulder girdle and pelvis frame intact.
_STRUCTURAL_BRACES: tuple[tuple[str, str], ...] = (
    ("upper_arm_l", "upper_arm_r"),
    ("upper_arm_l", "spine"),
    ("upper_arm_r", "spine"),
    ("thigh_l", "thigh_r"),
    ("thigh_l", "spine"),
    ("thigh_r", "spine"),
    ("pelvis", "chest"),
)


# -- pluggable floor / ledge / stair / wall surface samplers --------------------

@dataclass(frozen=True)
class ContactResolution:
    """Result of resolving a sphere against a collision surface."""

    position: Vec3
    collided: bool
    normal: Vec3 = (0.0, 0.0, 1.0)


class SurfaceSampler(Protocol):
    """Pluggable collision surface queried by the capsule-chain ragdoll solver."""

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        """Push a sphere at ``(x, y, z)`` with ``radius`` out of solid geometry."""
        ...


class FlatFloorSurface:
    """Infinite horizontal floor plane at ``z``."""

    def __init__(self, z: float = 0.0) -> None:
        self.z = _finite_float(z, 0.0)

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        floor_top = self.z + radius
        if z < floor_top:
            return ContactResolution((x, y, floor_top), True, (0.0, 0.0, 1.0))
        return ContactResolution((x, y, z), False, (0.0, 0.0, 1.0))


class SlopedRampSurface:
    """Infinite sloped plane passing through ``origin`` with outward ``normal``."""

    def __init__(self, origin: Vec3 = (0.0, 0.0, 0.0), normal: Vec3 = (0.0, 0.0, 1.0)) -> None:
        self.origin = _finite_vec3(origin)
        n = _v_norm(_finite_vec3(normal, (0.0, 0.0, 1.0)), (0.0, 0.0, 1.0))
        # Ensure normal points upward when nearly horizontal.
        if n[2] < 0.0:
            n = _v_scale(n, -1.0)
        self.normal = n

    @classmethod
    def from_grade(cls, base_z: float = 0.0, slope_x: float = 0.0,
                   slope_y: float = 0.0, origin_xy: tuple[float, float] = (0.0, 0.0)) -> "SlopedRampSurface":
        """Build a ramp whose height is ``base_z + slope_x*(x - x0) + slope_y*(y - y0)``."""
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

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        rel = (x - self.origin[0], y - self.origin[1], z - self.origin[2])
        signed_dist = _v_dot(rel, self.normal)
        if signed_dist < radius:
            push = radius - signed_dist
            pos = (
                x + self.normal[0] * push,
                y + self.normal[1] * push,
                z + self.normal[2] * push,
            )
            return ContactResolution(pos, True, self.normal)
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
    """Staircase or ledge composed of solid step blocks over a base floor."""

    def __init__(self, steps: Sequence[StepBox], base_floor_z: float = 0.0) -> None:
        self.steps = tuple(steps)
        self.base_floor_z = _finite_float(base_floor_z, 0.0)

    @classmethod
    def ledge(cls, edge_x: float = 0.0, upper_z: float = 24.0, lower_z: float = 0.0,
              upper_side: str = "neg_x") -> "StairSurface":
        """Create a single drop-off ledge at ``x = edge_x``."""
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
        """Create a multi-step staircase along ``+X``."""
        sx = _finite_float(start_x, 0.0)
        run = max(1.0, _finite_float(step_run, 16.0))
        rise = max(0.5, _finite_float(step_rise, 10.0))
        count = max(1, int(step_count))
        bz = _finite_float(base_z, 0.0)
        boxes: list[StepBox] = []
        if descending:
            # Upper landing for x < start_x, then descending steps along +X.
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

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        px, py, pz = x, y, z
        collided = False
        normal: Vec3 = (0.0, 0.0, 1.0)

        for box in self.steps:
            cx = _clamp(px, box.min_x, box.max_x)
            cy = _clamp(py, box.min_y, box.max_y)
            cz = _clamp(pz, box.min_z, box.top_z)
            dx = px - cx
            dy = py - cy
            dz = pz - cz
            dist_sq = dx * dx + dy * dy + dz * dz
            if dist_sq >= radius * radius:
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
                normal = (nx, ny, nz)
            else:
                # Sphere center is inside the step box; push out along shallowest face.
                pen_top = (box.top_z - pz) + radius
                pen_min_x = (px - box.min_x) + radius
                pen_max_x = (box.max_x - px) + radius
                pen_min_y = (py - box.min_y) + radius
                pen_max_y = (box.max_y - py) + radius
                best = min(pen_top, pen_min_x, pen_max_x, pen_min_y, pen_max_y)
                if best == pen_top:
                    pz = box.top_z + radius
                    normal = (0.0, 0.0, 1.0)
                elif best == pen_max_x:
                    px = box.max_x + radius
                    normal = (1.0, 0.0, 0.0)
                elif best == pen_min_x:
                    px = box.min_x - radius
                    normal = (-1.0, 0.0, 0.0)
                elif best == pen_max_y:
                    py = box.max_y + radius
                    normal = (0.0, 1.0, 0.0)
                else:
                    py = box.min_y - radius
                    normal = (0.0, -1.0, 0.0)

        floor_top = self.base_floor_z + radius
        if pz < floor_top:
            pz = floor_top
            collided = True
            normal = (0.0, 0.0, 1.0)

        return ContactResolution((px, py, pz), collided, normal)


class WallPlaneSurface:
    """Vertical or angled solid half-space wall (solid where ``dot(p - origin, normal) < 0``)."""

    def __init__(self, origin: Vec3, normal: Vec3) -> None:
        self.origin = _finite_vec3(origin)
        self.normal = _v_norm(_finite_vec3(normal, (1.0, 0.0, 0.0)), (1.0, 0.0, 0.0))

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        rel = (x - self.origin[0], y - self.origin[1], z - self.origin[2])
        signed_dist = _v_dot(rel, self.normal)
        if signed_dist < radius:
            push = radius - signed_dist
            return ContactResolution(
                (x + self.normal[0] * push, y + self.normal[1] * push, z + self.normal[2] * push),
                True,
                self.normal,
            )
        return ContactResolution((x, y, z), False, self.normal)


class CompositeSurface:
    """Combines multiple surfaces (e.g., floor + walls + stairs)."""

    def __init__(self, surfaces: Sequence[SurfaceSampler]) -> None:
        self.surfaces = tuple(surfaces)

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        px, py, pz = x, y, z
        collided = False
        normal: Vec3 = (0.0, 0.0, 1.0)
        for surface in self.surfaces:
            res = surface.resolve_sphere(px, py, pz, radius)
            if res.collided:
                px, py, pz = res.position
                collided = True
                normal = res.normal
        return ContactResolution((px, py, pz), collided, normal)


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
    """Height & wall collision adapter for ``dolly::map_grid::MapGrid`` data.

    Accepts a dict or object exposing the ``dolly_map_grid.hpp`` ``MapGrid``
    fields (``width``, ``height``, ``origin_x``, ``origin_y``, ``cell_units``,
    ``floor_z``, optional ``street_z`` and ``air_map``).
    """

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
        self.origin_x = _finite_float(origin_x, 0.0)
        self.origin_y = _finite_float(origin_y, 0.0)
        self.cell_units = _finite_float(cell_units, 32.0)
        self.floor_z = floor_z
        self.street_z = street_z if street_z is not None and len(street_z) == n else None
        self.air_map = air_map if air_map is not None and len(air_map) == n else None
        self.step_up_margin = max(0.0, _finite_float(step_up_margin, 28.0))
        self.fallback_z = _finite_float(fallback_z, 0.0)

    @classmethod
    def from_map_grid(cls, grid: Mapping[str, Any] | Any, **kwargs: Any) -> "MapGridSurface":
        """Build from a dict or object carrying ``dolly::map_grid::MapGrid`` fields."""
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
        gx = int(math.floor((x - self.origin_x) / self.cell_units))
        gy = int(math.floor((y - self.origin_y) / self.cell_units))
        return (
            max(0, min(self.width - 1, gx)),
            max(0, min(self.height - 1, gy)),
        )

    def _is_wall(self, gx: int, gy: int) -> bool:
        if self.air_map is None:
            return False
        return int(self.air_map[gy * self.width + gx]) > 127

    def floor_height_at(self, x: float, y: float, z: float) -> float:
        """Query the best walkable floor height at ``(x, y)`` for an actor near ``z``."""
        gx, gy = self._cell_coords(x, y)
        idx = gy * self.width + gx
        layers = self.floor_z[idx]
        valid = [float(h) for h in layers if math.isfinite(h) and h > MAP_GRID_NO_FLOOR_Z]
        if valid:
            # Prefer highest floor at or below z + step_up_margin.
            below = [h for h in valid if h <= z + self.step_up_margin]
            if below:
                return max(below)
            return min(valid)
        if self.street_z is not None:
            sz = float(self.street_z[idx])
            if math.isfinite(sz) and sz > MAP_GRID_NO_FLOOR_Z:
                return sz
        return self.fallback_z

    def resolve_sphere(self, x: float, y: float, z: float, radius: float) -> ContactResolution:
        px, py, pz = x, y, z
        collided = False
        normal: Vec3 = (0.0, 0.0, 1.0)

        gx, gy = self._cell_coords(px, py)
        if self._is_wall(gx, gy):
            # Push horizontally toward the nearest open 4-neighbor cell boundary.
            best_dist = float("inf")
            best_pos = (px, py)
            best_n = (1.0, 0.0, 0.0)
            cell_min_x = self.origin_x + gx * self.cell_units
            cell_max_x = cell_min_x + self.cell_units
            cell_min_y = self.origin_y + gy * self.cell_units
            cell_max_y = cell_min_y + self.cell_units
            candidates = (
                (gx + 1, gy, cell_max_x + radius, py, (1.0, 0.0, 0.0)),
                (gx - 1, gy, cell_min_x - radius, py, (-1.0, 0.0, 0.0)),
                (gx, gy + 1, px, cell_max_y + radius, (0.0, 1.0, 0.0)),
                (gx, gy - 1, px, cell_min_y - radius, (0.0, -1.0, 0.0)),
            )
            for nx_i, ny_i, tx, ty, nvec in candidates:
                if 0 <= nx_i < self.width and 0 <= ny_i < self.height and not self._is_wall(nx_i, ny_i):
                    d = math.hypot(tx - px, ty - py)
                    if d < best_dist:
                        best_dist = d
                        best_pos = (tx, ty)
                        best_n = nvec
            if math.isfinite(best_dist):
                px, py = best_pos
                collided = True
                normal = best_n

        floor_h = self.floor_height_at(px, py, pz)
        if pz < floor_h + radius:
            step = self.cell_units
            hx = self.floor_height_at(px + step, py, pz)
            hy = self.floor_height_at(px, py + step, pz)
            slope_n = _v_norm((-(hx - floor_h) / step, -(hy - floor_h) / step, 1.0), (0.0, 0.0, 1.0))
            pz = floor_h + radius
            collided = True
            normal = slope_n

        return ContactResolution((px, py, pz), collided, normal)


# -- simulation configuration and result types ----------------------------------

@dataclass(frozen=True)
class RagdollConfig:
    """Deterministic simulation parameters for capsule-chain ragdoll settling."""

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
    """Output of a ragdoll settle run, ready for timeline baking or inspection."""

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


# -- internal constraint solver helpers -----------------------------------------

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
        # Degenerate coincidence: nudge deterministically along +Z.
        positions[j] = (positions[i][0], positions[i][1], positions[i][2] + rest_len)
        return
    diff = (dist - rest_len) / (dist * w_sum)
    corr_i = _v_scale(delta, wi * diff)
    corr_j = _v_scale(delta, -wj * diff)
    positions[i] = _v_add(positions[i], corr_i)
    positions[j] = _v_add(positions[j], corr_j)


def _orthonormal_frame(left_vec: Vec3, up_vec: Vec3) -> tuple[Vec3, Vec3, Vec3]:
    """Build a right-handed ``(fwd, left, up)`` frame from approximate left & up vectors."""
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
    # Project cur_dir onto the cone boundary around ref.
    perp = _v_sub(cur_dir, _v_scale(ref, cos_a))
    if _v_len_sq(perp) < 1e-10:
        # Antipodal fallback: pick deterministic orthogonal axis.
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
    """Enforce anatomical one-way hinge flexion (knees bend back, elbows bend forward)."""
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

    # Decompose child_dir into (along parent, along bend, lateral out-of-plane).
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


# -- settled pose -> rig_pose conversion ----------------------------------------

def _dir_to_local_euler(
    world_dir: Vec3,
    rest_local_dir: Vec3,
    frame_fwd: Vec3,
    frame_left: Vec3,
    frame_up: Vec3,
) -> tuple[float, float, float]:
    """Compute local ``(pitch, yaw, roll)`` degrees rotating ``rest_local_dir`` to ``world_dir``."""
    u = _v_norm(world_dir, frame_up)
    # Express u in the parent frame (x=fwd, y=left, z=up).
    lx = _v_dot(u, frame_fwd)
    ly = _v_dot(u, frame_left)
    lz = _v_dot(u, frame_up)
    cur = _v_norm((lx, ly, lz), rest_local_dir)
    rest = _v_norm(rest_local_dir, (0.0, 0.0, 1.0))

    # Shortest-arc axis-angle rotation from rest to cur, converted to small Euler degrees.
    dot = _clamp(_v_dot(rest, cur), -1.0, 1.0)
    angle = math.acos(dot)
    if angle < 1e-5:
        return (0.0, 0.0, 0.0)
    axis = _v_cross(rest, cur)
    if _v_len_sq(axis) < 1e-10:
        axis = (0.0, 1.0, 0.0)
    else:
        axis = _v_norm(axis)

    # Axis-angle -> quaternion -> ZYX Euler (yaw about +Z, pitch about +Y, roll about +X).
    half = 0.5 * angle
    sh = math.sin(half)
    qx, qy, qz, qw = axis[0] * sh, axis[1] * sh, axis[2] * sh, math.cos(half)

    # Pitch (about +Y, positive leans forward), Yaw (about +Z), Roll (about +X).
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
    """Convert settled world joint positions into ``(root_pos, root_yaw, validated_rig_pose)``."""
    p_fwd, p_left, p_up = _pelvis_frame(positions)
    c_fwd, c_left, c_up = _chest_frame(positions)

    pelvis_pos = positions[JOINT_INDEX["pelvis"]]
    # Ground anchor under the ragdoll's lowest contact point.
    lowest_z = min(positions[i][2] - radii[i] for i in range(len(positions)))
    root_position: Vec3 = (
        round(pelvis_pos[0], 4) + 0.0,
        round(pelvis_pos[1], 4) + 0.0,
        round(lowest_z, 4) + 0.0,
    )

    # Horizontal facing yaw from pelvis forward (fallback to pelvis up when lying flat).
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

    # Store pelvis pitch/roll as a canonical pelvis bone override so the pose
    # round-trips cleanly through both rig_pose.validate and anim_timeline.pack/unpack.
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

    # Derive Easy-tier controls for immediate viewport / Rig drawer clarity.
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


# -- main ragdoll simulation entry point ----------------------------------------

def settle_ragdoll(
    origin: Vec3 = (0.0, 0.0, 0.0),
    *,
    yaw: float = 0.0,
    surface: SurfaceSampler | None = None,
    impulse: Vec3 = (0.0, 0.0, 0.0),
    angular_velocity: Vec3 = (0.0, 0.0, 0.0),
    config: RagdollConfig | None = None,
) -> RagdollSettleResult:
    """Run a deterministic capsule-chain ragdoll drop and settle onto ``surface``.

    Parameters:
        origin: World ``(x, y, z)`` of the character's ground/feet anchor at t=0.
        yaw: Initial character heading in degrees (+X forward, +Y left).
        surface: Pluggable collision surface (defaults to ``FlatFloorSurface(0.0)``).
        impulse: Initial linear velocity ``(vx, vy, vz)`` in units/s (knockback).
        angular_velocity: Initial spin ``(wx, wy, wz)`` in deg/s about pelvis.
        config: Optional :class:`RagdollConfig` overriding physics constants.
    """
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

    # Place joints in world space from origin + yaw + scale.
    positions: list[Vec3] = []
    for spec in HUMANOID_JOINTS:
        local = _v_scale(spec.rest_pos, scale)
        rotated = _rotate_z(local, safe_yaw)
        positions.append(_v_add(safe_origin, rotated))

    # Precompute exact bone constraints and structural braces.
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

    # Initialize Verlet previous positions from initial linear impulse + angular spin.
    pelvis_start = positions[JOINT_INDEX["pelvis"]]
    prev_positions: list[Vec3] = []
    # Add a tiny deterministic forward-right lean seed when impulse/spin are zero
    # so a perfectly vertical standing ragdoll collapses naturally instead of balancing on its heels.
    is_static_drop = _v_len_sq(safe_impulse) < 1e-6 and _v_len_sq(safe_spin_rad) < 1e-6
    for idx, pos in enumerate(positions):
        rel = _v_sub(pos, pelvis_start)
        v_spin = _v_cross(safe_spin_rad, rel)
        v0 = _v_add(safe_impulse, v_spin)
        if is_static_drop and idx > 0:
            # Gentle deterministic topple perturbation proportional to height above pelvis.
            height_bias = max(0.0, rel[2]) * 0.45
            lean = _rotate_z((height_bias, -height_bias * 0.25, 0.0), safe_yaw)
            v0 = _v_add(v0, lean)
        v_len = _v_len(v0)
        if v_len > MAX_SPEED:
            v0 = _v_scale(v0, MAX_SPEED / v_len)
        prev_positions.append(_v_sub(pos, _v_scale(v0, dt)))

    damp_factor = math.exp(-damping * dt)
    grav_disp = (0.0, 0.0, -gravity * dt * dt)

    calm_steps = 0
    steps_run = 0
    settled = False
    kinetic_energy = 0.0
    max_speed = 0.0

    for step in range(1, max_steps + 1):
        steps_run = step
        for _ in range(substeps):
            # 1. Verlet integration with damping and speed clamp.
            for i in range(n):
                vel = _v_scale(_v_sub(positions[i], prev_positions[i]), damp_factor / dt)
                spd = _v_len(vel)
                if spd > MAX_SPEED:
                    vel = _v_scale(vel, MAX_SPEED / spd)
                prev_positions[i] = positions[i]
                positions[i] = _v_add(_v_add(positions[i], _v_scale(vel, dt)), grav_disp)

            # 2. Iterative XPBD distance, anatomical cone/hinge limits, and surface collision.
            grounded = [False] * n
            normals: list[Vec3] = [(0.0, 0.0, 1.0)] * n

            for it in range(iters):
                for p_idx, c_idx, r_len in bone_constraints:
                    _solve_distance(positions, inv_masses, p_idx, c_idx, r_len)
                for ia, ib, r_len in brace_constraints:
                    _solve_distance(positions, inv_masses, ia, ib, r_len)

                # Apply anatomical cone & hinge limits on the second half of iterations.
                if it >= iters // 2:
                    p_fwd, p_left, p_up = _pelvis_frame(positions)
                    c_fwd, c_left, c_up = _chest_frame(positions)

                    # Spine / neck / head cone limits along torso axis.
                    _apply_cone_limit(positions, inv_masses, JOINT_INDEX["pelvis"], JOINT_INDEX["spine"],
                                      bone_constraints[0][2], p_up, HUMANOID_JOINTS[JOINT_INDEX["spine"]].cone_limit_deg)
                    _apply_cone_limit(positions, inv_masses, JOINT_INDEX["spine"], JOINT_INDEX["chest"],
                                      bone_constraints[1][2], p_up, HUMANOID_JOINTS[JOINT_INDEX["chest"]].cone_limit_deg)
                    _apply_cone_limit(positions, inv_masses, JOINT_INDEX["chest"], JOINT_INDEX["neck"],
                                      bone_constraints[2][2], c_up, HUMANOID_JOINTS[JOINT_INDEX["neck"]].cone_limit_deg)
                    _apply_cone_limit(positions, inv_masses, JOINT_INDEX["neck"], JOINT_INDEX["head"],
                                      bone_constraints[3][2], c_up, HUMANOID_JOINTS[JOINT_INDEX["head"]].cone_limit_deg)

                    # Upper limbs cone limits relative to chest downward-outward rest.
                    for side, s_sign in (("l", 1.0), ("r", -1.0)):
                        u_idx = JOINT_INDEX[f"upper_arm_{side}"]
                        f_idx = JOINT_INDEX[f"forearm_{side}"]
                        h_idx = JOINT_INDEX[f"hand_{side}"]
                        arm_rest = _v_norm(_v_add(_v_scale(c_up, -0.9), _v_scale(c_left, 0.35 * s_sign)))
                        arm_len = _v_len(_v_sub(HUMANOID_JOINTS[f_idx].rest_pos,
                                                HUMANOID_JOINTS[u_idx].rest_pos)) * scale
                        _apply_cone_limit(positions, inv_masses, u_idx, f_idx, arm_len,
                                          arm_rest, HUMANOID_JOINTS[f_idx].cone_limit_deg)
                        hand_len = _v_len(_v_sub(HUMANOID_JOINTS[h_idx].rest_pos,
                                                 HUMANOID_JOINTS[f_idx].rest_pos)) * scale
                        _apply_hinge_limit(positions, inv_masses, u_idx, f_idx, h_idx, hand_len,
                                           c_fwd, 1.0, HUMANOID_JOINTS[h_idx].hinge_max_deg or 140.0)

                    # Lower limbs cone limits + backward-only knee hinge.
                    for side in ("l", "r"):
                        t_idx = JOINT_INDEX[f"thigh_{side}"]
                        k_idx = JOINT_INDEX[f"calf_{side}"]
                        ft_idx = JOINT_INDEX[f"foot_{side}"]
                        thigh_len = _v_len(_v_sub(HUMANOID_JOINTS[k_idx].rest_pos,
                                                  HUMANOID_JOINTS[t_idx].rest_pos)) * scale
                        _apply_cone_limit(positions, inv_masses, t_idx, k_idx, thigh_len,
                                          _v_scale(p_up, -1.0), HUMANOID_JOINTS[k_idx].cone_limit_deg)
                        calf_len = _v_len(_v_sub(HUMANOID_JOINTS[ft_idx].rest_pos,
                                                 HUMANOID_JOINTS[k_idx].rest_pos)) * scale
                        _apply_hinge_limit(positions, inv_masses, t_idx, k_idx, ft_idx, calf_len,
                                           p_fwd, -1.0, HUMANOID_JOINTS[ft_idx].hinge_max_deg or 140.0)

                # Surface collision for every joint sphere.
                for i in range(n):
                    px, py, pz = positions[i]
                    res = surf.resolve_sphere(px, py, pz, radii[i])
                    if res.collided:
                        positions[i] = res.position
                        grounded[i] = True
                        normals[i] = res.normal

                # Capsule midpoint collision so long bones drape over sharp stair/ledge edges.
                for p_idx, c_idx, _ in bone_constraints:
                    mid = _v_scale(_v_add(positions[p_idx], positions[c_idx]), 0.5)
                    mid_r = 0.5 * (radii[p_idx] + radii[c_idx])
                    res = surf.resolve_sphere(mid[0], mid[1], mid[2], mid_r)
                    if res.collided:
                        push = _v_sub(res.position, mid)
                        positions[p_idx] = _v_add(positions[p_idx], push)
                        positions[c_idx] = _v_add(positions[c_idx], push)
                        grounded[p_idx] = True
                        grounded[c_idx] = True

            # 3. Final distance-preservation polish so bone lengths stay tight.
            for _ in range(3):
                for p_idx, c_idx, r_len in bone_constraints:
                    _solve_distance(positions, inv_masses, p_idx, c_idx, r_len)
                for i in range(n):
                    px, py, pz = positions[i]
                    res = surf.resolve_sphere(px, py, pz, radii[i])
                    if res.collided:
                        positions[i] = res.position
                        grounded[i] = True
                        normals[i] = res.normal

            # 4. Tangential ground friction & low-speed static-friction sleep on colliding joints.
            if friction > 0.0:
                static_thresh = 10.0 * dt
                for i in range(n):
                    if not grounded[i]:
                        continue
                    disp = _v_sub(positions[i], prev_positions[i])
                    if _v_len(disp) < static_thresh:
                        prev_positions[i] = positions[i]
                        continue
                    nrm = normals[i]
                    vn = _v_dot(disp, nrm)
                    vt = _v_sub(disp, _v_scale(nrm, vn))
                    vt_len = _v_len(vt)
                    if vt_len < static_thresh:
                        kept_vt = (0.0, 0.0, 0.0)
                    else:
                        kept_vt = _v_scale(vt, 1.0 - friction)
                    kept_vn = max(0.0, vn) * _clamp(_finite_float(cfg.restitution, DEFAULT_RESTITUTION), 0.0, 0.5)
                    if kept_vn < 4.0 * dt:
                        kept_vn = 0.0
                    new_disp = _v_add(kept_vt, _v_scale(nrm, kept_vn))
                    prev_positions[i] = _v_sub(positions[i], new_disp)

        # Check kinetic energy & max speed at end of step.
        ke = 0.0
        step_max_speed = 0.0
        for i in range(n):
            v = _v_scale(_v_sub(positions[i], prev_positions[i]), 1.0 / dt)
            spd_sq = _v_len_sq(v)
            if not math.isfinite(spd_sq):
                positions[i] = safe_origin
                prev_positions[i] = safe_origin
                spd_sq = 0.0
            ke += 0.5 * masses[i] * spd_sq
            spd = math.sqrt(spd_sq)
            if spd > step_max_speed:
                step_max_speed = spd
        kinetic_energy = ke
        max_speed = step_max_speed

        if kinetic_energy <= settle_energy and max_speed <= settle_speed:
            calm_steps += 1
            if calm_steps >= hold_target:
                settled = True
                break
        else:
            calm_steps = 0

    # Measure final bone lengths and max relative error.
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


# -- Undo-safe Anim timeline baking ---------------------------------------------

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

    # Merge onto optional base_pose (preserving non-pose metadata like cloth/mesh/look).
    merged_pose = dict(rig_pose.validate(base_pose or {}))
    for key in ("controls", "bones", "root_pos", "root_rot"):
        if key in result.rig_pose_patch:
            merged_pose[key] = result.rig_pose_patch[key]
        else:
            merged_pose.pop(key, None)
    # Clear limb IK pins so settled bone overrides are not fought by old IK targets.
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
