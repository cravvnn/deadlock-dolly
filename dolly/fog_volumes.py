"""Localized fog volume authoring model, validation, persistence, and SDF math.

Localized fog volumes sculpt moody street haze or interior atmosphere without
washing out the whole map. Each volume is either an oriented box or an
ellipsoid/sphere in Source world space with density, RGB scatter tint, soft
edge falloff, and vertical height falloff.

At runtime, Dolly prefers native Source 2 ``env_volumetric_fog_volume`` when
verified for the active game build and falls back gracefully to the DX11 SDF
raymarch pass in ``EnvRendererDX11``. Both backends consume the same
``DLYSCN01`` scene sandbox row convention with zero shared-memory size change.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import math

FOG_VOLUME_ID = "fog_volume"
MAX_FOG_VOLUMES = 16
FOG_SHAPES = ("box", "sphere")
FOG_SHAPE_IDS = {name: index for index, name in enumerate(FOG_SHAPES)}
FOG_SHAPE_LIGHT_TYPES = {"box": "omni", "sphere": "spot"}
LIGHT_TYPE_FOG_SHAPES = {value: key for key, value in FOG_SHAPE_LIGHT_TYPES.items()}

FOG_DENSITY_MIN, FOG_DENSITY_MAX = 0.0, 4.0
FOG_EXTENT_MIN, FOG_EXTENT_MAX = 16.0, 16384.0
FOG_ASPECT_MIN, FOG_ASPECT_MAX = 0.05, 20.0
FOG_SCALE_MIN, FOG_SCALE_MAX = 0.05, 20.0
FOG_FALLOFF_MIN, FOG_FALLOFF_MAX = 0.0, 1.0
FOG_POSITION_LIMIT = 1_000_000.0
FOG_ANGLE_LIMIT = 100_000.0
FOG_NAME_MAX = 64

FOG_DEFAULT_SHAPE = "box"
FOG_DEFAULT_EXTENTS = (256.0, 256.0, 128.0)
FOG_DEFAULT_COLOR = (0.72, 0.78, 0.86)
FOG_DEFAULT_DENSITY = 0.85
FOG_DEFAULT_EDGE_FALLOFF = 0.35
FOG_DEFAULT_HEIGHT_FALLOFF = 0.25

FOG_VOLUME_PRESETS = {
    "alley_haze": {
        "shape": "box",
        "half_extents": [280.0, 180.0, 140.0],
        "color": [0.68, 0.75, 0.86],
        "density": 0.75,
        "edge_falloff": 0.40,
        "height_falloff": 0.30,
    },
    "street_mist": {
        "shape": "box",
        "half_extents": [420.0, 420.0, 96.0],
        "color": [0.78, 0.82, 0.88],
        "density": 0.60,
        "edge_falloff": 0.50,
        "height_falloff": 0.55,
    },
    "crypt_fog": {
        "shape": "sphere",
        "half_extents": [240.0, 240.0, 160.0],
        "color": [0.48, 0.58, 0.62],
        "density": 1.35,
        "edge_falloff": 0.45,
        "height_falloff": 0.40,
    },
    "neon_smoke": {
        "shape": "sphere",
        "half_extents": [200.0, 200.0, 140.0],
        "color": [0.92, 0.54, 0.72],
        "density": 1.05,
        "edge_falloff": 0.55,
        "height_falloff": 0.15,
    },
}
FOG_VOLUME_PRESET_IDS = tuple(FOG_VOLUME_PRESETS)


def _finite_vec3(value, label: str, limit: float | None = None) -> tuple[float, float, float]:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must be three numbers")
    out = []
    for item in value:
        if isinstance(item, bool) or not isinstance(item, (int, float)) or not math.isfinite(item):
            raise ValueError(f"{label} must be three finite numbers")
        if limit is not None and abs(item) > limit:
            raise ValueError(f"{label} is outside the reviewed range")
        out.append(float(item))
    return (out[0], out[1], out[2])


def _bounded(value, low: float, high: float, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"{label} must be between {low:g} and {high:g}")
    return float(value)


def source_basis(angles: tuple[float, float, float] | list[float]) -> tuple[
    tuple[float, float, float],
    tuple[float, float, float],
    tuple[float, float, float],
]:
    """Orthonormal Source (forward, left, up) basis from (pitch, yaw, roll) degrees.

    Matches ``dolly::scene_sandbox::build_transform`` so CPU and HLSL SDF
    evaluations agree bit-for-bit on rotated fog boxes.
    """
    pitch = math.radians(float(angles[0]))
    yaw = math.radians(float(angles[1]))
    roll = math.radians(float(angles[2]))
    sp, cp = math.sin(pitch), math.cos(pitch)
    sy, cy = math.sin(yaw), math.cos(yaw)
    sr, cr = math.sin(roll), math.cos(roll)
    forward = (cp * cy, cp * sy, -sp)
    left = (sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return forward, left, up


def _smoothstep(edge0: float, edge1: float, x: float) -> float:
    if edge1 <= edge0:
        return 1.0 if x >= edge1 else 0.0
    t = max(0.0, min(1.0, (x - edge0) / (edge1 - edge0)))
    return t * t * (3.0 - 2.0 * t)


@dataclass
class FogVolume:
    """One authored localized fog volume."""

    shape: str = FOG_DEFAULT_SHAPE
    position: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    angles: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    half_extents: list[float] = field(default_factory=lambda: list(FOG_DEFAULT_EXTENTS))
    scale: float = 1.0
    density: float = FOG_DEFAULT_DENSITY
    color: list[float] = field(default_factory=lambda: list(FOG_DEFAULT_COLOR))
    edge_falloff: float = FOG_DEFAULT_EDGE_FALLOFF
    height_falloff: float = FOG_DEFAULT_HEIGHT_FALLOFF
    visible: bool = True
    uid: int = 0
    name: str = ""

    def validate(self, label: str = "Fog volume") -> None:
        if not isinstance(self.shape, str) or self.shape not in FOG_SHAPES:
            raise ValueError(f"{label} shape must be box or sphere")
        _finite_vec3(self.position, f"{label}.position", FOG_POSITION_LIMIT)
        _finite_vec3(self.angles, f"{label}.angles", FOG_ANGLE_LIMIT)
        extents = _finite_vec3(self.half_extents, f"{label}.half_extents")
        for axis, value in zip(("x", "y", "z"), extents):
            _bounded(value, FOG_EXTENT_MIN, FOG_EXTENT_MAX, f"{label} extent {axis}")
        hx, hy, hz = extents
        _bounded(hy / hx, FOG_ASPECT_MIN, FOG_ASPECT_MAX, f"{label} Y/X aspect ratio")
        _bounded(hz / hx, FOG_ASPECT_MIN, FOG_ASPECT_MAX, f"{label} Z/X aspect ratio")
        _bounded(self.scale, FOG_SCALE_MIN, FOG_SCALE_MAX, f"{label} scale")
        _bounded(self.density, FOG_DENSITY_MIN, FOG_DENSITY_MAX, f"{label} density")
        color = _finite_vec3(self.color, f"{label}.color")
        for channel in color:
            if not 0.0 <= channel <= 1.0:
                raise ValueError(f"{label}.color must be between 0 and 1")
        _bounded(self.edge_falloff, FOG_FALLOFF_MIN, FOG_FALLOFF_MAX, f"{label} edge falloff")
        _bounded(self.height_falloff, FOG_FALLOFF_MIN, FOG_FALLOFF_MAX, f"{label} height falloff")
        if type(self.visible) is not bool:
            raise ValueError(f"{label} visible must be true or false")
        if isinstance(self.uid, bool) or not isinstance(self.uid, int) \
                or not 0 <= self.uid <= 0xFFFFFFFF:
            raise ValueError(f"{label} uid is invalid")
        if not isinstance(self.name, str) or len(self.name) > FOG_NAME_MAX or "\0" in self.name:
            raise ValueError(f"{label} name must be text no longer than {FOG_NAME_MAX} characters")

    def to_dict(self) -> dict:
        self.validate()
        return {
            "shape": self.shape,
            "position": [float(v) for v in self.position],
            "angles": [float(v) for v in self.angles],
            "half_extents": [float(v) for v in self.half_extents],
            "scale": float(self.scale),
            "density": float(self.density),
            "color": [float(v) for v in self.color],
            "edge_falloff": float(self.edge_falloff),
            "height_falloff": float(self.height_falloff),
            "visible": bool(self.visible),
            "uid": int(self.uid),
            "name": self.name,
        }

    @classmethod
    def from_dict(cls, value) -> "FogVolume":
        if not isinstance(value, dict):
            raise ValueError("Fog volume entry must be a JSON object")
        allowed = {
            "shape", "position", "angles", "half_extents", "scale", "density",
            "color", "edge_falloff", "height_falloff", "visible", "uid", "name",
        }
        extra = set(value) - allowed
        if extra:
            raise ValueError("Unknown fog volume field: " + ", ".join(sorted(str(k) for k in extra)))
        obj = cls(
            shape=value.get("shape", FOG_DEFAULT_SHAPE),
            position=list(value.get("position", [0.0, 0.0, 0.0])),
            angles=list(value.get("angles", [0.0, 0.0, 0.0])),
            half_extents=list(value.get("half_extents", list(FOG_DEFAULT_EXTENTS))),
            scale=value.get("scale", 1.0),
            density=value.get("density", FOG_DEFAULT_DENSITY),
            color=list(value.get("color", list(FOG_DEFAULT_COLOR))),
            edge_falloff=value.get("edge_falloff", FOG_DEFAULT_EDGE_FALLOFF),
            height_falloff=value.get("height_falloff", FOG_DEFAULT_HEIGHT_FALLOFF),
            visible=value.get("visible", True),
            uid=value.get("uid", 0),
            name=value.get("name", ""),
        )
        obj.validate()
        return obj

    def to_placed_object(self):
        """Convert to a Stage ``PlacedObject`` for ``.dolly.json`` and ``DLYSCN01``."""
        from .object_model import PlacedObject

        self.validate()
        hx, hy, hz = (float(v) for v in self.half_extents)
        return PlacedObject(
            library_id=FOG_VOLUME_ID,
            model="",
            position=[float(v) for v in self.position],
            angles=[float(v) for v in self.angles],
            scale=float(self.scale),
            kind=FOG_VOLUME_ID,
            name=self.name,
            light_type=FOG_SHAPE_LIGHT_TYPES[self.shape],
            color=[float(v) for v in self.color],
            intensity=float(self.density),
            radius=hx,
            inner_cone=hy / hx,
            outer_cone=hz / hx,
            softness=float(self.edge_falloff),
            cast_shadows=False,
            include_in_players=False,
            visible=bool(self.visible),
            uid=int(self.uid),
            fog_height_falloff=float(self.height_falloff),
        )

    @classmethod
    def from_placed_object(cls, obj) -> "FogVolume":
        """Reconstruct a ``FogVolume`` from a Stage ``PlacedObject``."""
        if not getattr(obj, "is_fog_volume", False):
            raise ValueError("PlacedObject is not a fog volume")
        hx = float(obj.radius)
        hy = hx * float(obj.inner_cone)
        hz = hx * float(obj.outer_cone)
        shape = LIGHT_TYPE_FOG_SHAPES.get(obj.light_type, FOG_DEFAULT_SHAPE)
        vol = cls(
            shape=shape,
            position=[float(v) for v in obj.position],
            angles=[float(v) for v in obj.angles],
            half_extents=[hx, hy, hz],
            scale=float(obj.scale),
            density=float(obj.intensity),
            color=[float(v) for v in obj.color],
            edge_falloff=float(obj.softness),
            height_falloff=float(getattr(obj, "fog_height_falloff", FOG_DEFAULT_HEIGHT_FALLOFF)),
            visible=bool(obj.visible),
            uid=int(obj.uid),
            name=str(obj.name),
        )
        vol.validate()
        return vol


def evaluate_sdf_density(volume: FogVolume, point: tuple[float, float, float] | list[float]) -> float:
    """Reference analytic SDF density at ``point`` (mirrors C++ and HLSL).

    Returns 0.0 outside the volume or when hidden/zero-density, and up to
    ``volume.density`` inside with soft edge and vertical height falloff.
    """
    if not volume.visible or volume.density <= 0.0:
        return 0.0
    hx = max(volume.half_extents[0] * volume.scale, 1.0)
    hy = max(volume.half_extents[1] * volume.scale, 1.0)
    hz = max(volume.half_extents[2] * volume.scale, 1.0)
    rel = (
        float(point[0]) - float(volume.position[0]),
        float(point[1]) - float(volume.position[1]),
        float(point[2]) - float(volume.position[2]),
    )
    ax, ay, az = source_basis(volume.angles)
    lx = rel[0] * ax[0] + rel[1] * ax[1] + rel[2] * ax[2]
    ly = rel[0] * ay[0] + rel[1] * ay[1] + rel[2] * ay[2]
    lz = rel[0] * az[0] + rel[1] * az[1] + rel[2] * az[2]

    min_ext = min(hx, hy, hz)
    if volume.shape == "sphere":
        nx, ny, nz = lx / hx, ly / hy, lz / hz
        signed_dist = (math.sqrt(nx * nx + ny * ny + nz * nz) - 1.0) * min_ext
    else:
        qx = abs(lx) - hx
        qy = abs(ly) - hy
        qz = abs(lz) - hz
        out_d = math.sqrt(max(qx, 0.0) ** 2 + max(qy, 0.0) ** 2 + max(qz, 0.0) ** 2)
        in_d = min(max(qx, max(qy, qz)), 0.0)
        signed_dist = out_d + in_d

    if signed_dist >= 0.0:
        return 0.0

    feather = max(volume.edge_falloff * min_ext, 1e-3)
    edge_weight = _smoothstep(0.0, feather, -signed_dist)

    h_norm = max(0.0, min(1.0, (lz + hz) / (2.0 * hz)))
    height_weight = math.exp(-volume.height_falloff * 4.0 * h_norm) if volume.height_falloff > 0.0 else 1.0

    return float(volume.density) * edge_weight * height_weight
