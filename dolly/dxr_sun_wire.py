"""C8-3 Opt-In DXR 1.1 Differential Sun Visibility & Adjustable Sun Shadows wire codec.

Mirrors ``native/include/dolly_dxr_sun_wire.hpp`` byte-for-byte:
- 128-byte seqlocked ``DLYDXR01`` block at offset 2,329,088 (0 B SHM growth;
  placed cleanly in the unused tail of the ``DLYCON01`` page after ``DLYUNHD1``).
- Presets: Custom (0), Golden (1), Noon (2), Dusk (3), LowDrama (4).
- EditorAction 287 (``SetDxrSun``) op codes 0..7.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any, Mapping, Sequence

MAGIC = b"DLYDXR01"
ABI = 1
OFFSET = 2329088

FLAG_ENABLED = 1 << 0
FLAG_PREFER_DXR11 = 1 << 1
FLAG_AFFECT_HEROES = 1 << 2
FLAG_SOFT_PENUMBRA = 1 << 3
FLAG_DEBUG_MASK = 1 << 4
FLAG_MASK = (
    FLAG_ENABLED
    | FLAG_PREFER_DXR11
    | FLAG_AFFECT_HEROES
    | FLAG_SOFT_PENUMBRA
    | FLAG_DEBUG_MASK
)

PRESET_CUSTOM = 0
PRESET_GOLDEN = 1
PRESET_NOON = 2
PRESET_DUSK = 3
PRESET_LOW_DRAMA = 4
PRESET_COUNT = 5

PRESET_NAMES = ("custom", "golden", "noon", "dusk", "low_drama")
PRESET_FROM_NAME = {name: i for i, name in enumerate(PRESET_NAMES)}

# EditorAction 287 op codes:
OP_SET_ENABLED = 0
OP_SET_PRESET = 1
OP_SET_ANGLES = 2
OP_SET_LOOK = 3
OP_SET_SUN_COLOR = 4
OP_SET_SHADOW_TINT = 5
OP_SET_FLAGS = 6
OP_RESET = 7
OP_COUNT = 8

WIRE_STRUCT = struct.Struct("<8s4I15f11I")
assert WIRE_STRUCT.size == 128
WIRE_BYTES = WIRE_STRUCT.size


def _clamp(val: Any, lo: float, hi: float, default: float) -> float:
    if isinstance(val, bool):
        return default
    try:
        f = float(val)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def _check_finite(val: Any, name: str, lo: float, hi: float) -> float:
    if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val):
        raise ValueError(f"DXR sun {name} must be a finite number")
    f = float(val)
    if not lo <= f <= hi:
        raise ValueError(f"DXR sun {name} must be between {lo:g} and {hi:g}")
    return f


def _check_rgb(val: Any, name: str) -> tuple[float, float, float]:
    if not isinstance(val, (list, tuple)) or len(val) != 3:
        raise ValueError(f"DXR sun {name} must have 3 RGB components")
    return (
        _check_finite(val[0], f"{name}[0]", 0.0, 1.0),
        _check_finite(val[1], f"{name}[1]", 0.0, 1.0),
        _check_finite(val[2], f"{name}[2]", 0.0, 1.0),
    )


@dataclass(frozen=True)
class DxrSunConfig:
    """Configuration for C8-3 DXR 1.1 Differential Sun Visibility & Sun Shadows."""

    flags: int = FLAG_PREFER_DXR11 | FLAG_AFFECT_HEROES | FLAG_SOFT_PENUMBRA
    preset: int = PRESET_GOLDEN
    azimuth_deg: float = 42.0
    elevation_deg: float = 22.0
    softness_deg: float = 1.6
    shadow_darkness: float = 0.65
    sun_intensity: float = 1.25
    sun_color_rgb: tuple[float, float, float] = (1.00, 0.84, 0.62)
    shadow_tint_rgb: tuple[float, float, float] = (0.26, 0.34, 0.52)
    bounce_lift: float = 0.20
    ray_distance: float = 4096.0
    contact_thickness: float = 28.0
    bias: float = 2.0
    sequence: int = 0

    @property
    def enabled(self) -> bool:
        return bool(self.flags & FLAG_ENABLED)

    @property
    def prefer_dxr11(self) -> bool:
        return bool(self.flags & FLAG_PREFER_DXR11)

    @property
    def affect_heroes(self) -> bool:
        return bool(self.flags & FLAG_AFFECT_HEROES)

    @property
    def soft_penumbra(self) -> bool:
        return bool(self.flags & FLAG_SOFT_PENUMBRA)

    @property
    def debug_mask(self) -> bool:
        return bool(self.flags & FLAG_DEBUG_MASK)

    def validate(self) -> "DxrSunConfig":
        if isinstance(self.flags, bool) or not isinstance(self.flags, int) or (self.flags & ~FLAG_MASK):
            raise ValueError("DXR sun flags invalid")
        if isinstance(self.preset, bool) or not isinstance(self.preset, int) or not 0 <= self.preset < PRESET_COUNT:
            raise ValueError("DXR sun preset out of range")
        _check_finite(self.azimuth_deg, "azimuth_deg", 0.0, 360.0)
        _check_finite(self.elevation_deg, "elevation_deg", 5.0, 85.0)
        _check_finite(self.softness_deg, "softness_deg", 0.25, 10.0)
        _check_finite(self.shadow_darkness, "shadow_darkness", 0.0, 1.0)
        _check_finite(self.sun_intensity, "sun_intensity", 0.0, 3.0)
        _check_rgb(self.sun_color_rgb, "sun_color_rgb")
        _check_rgb(self.shadow_tint_rgb, "shadow_tint_rgb")
        _check_finite(self.bounce_lift, "bounce_lift", 0.0, 1.0)
        _check_finite(self.ray_distance, "ray_distance", 128.0, 16384.0)
        _check_finite(self.contact_thickness, "contact_thickness", 4.0, 128.0)
        _check_finite(self.bias, "bias", 0.5, 32.0)
        return self

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        d = DXR_SUN_DEFAULT
        if (
            self.flags == d.flags
            and self.preset == d.preset
            and math.isclose(self.azimuth_deg, d.azimuth_deg, abs_tol=1e-5)
            and math.isclose(self.elevation_deg, d.elevation_deg, abs_tol=1e-5)
            and math.isclose(self.softness_deg, d.softness_deg, abs_tol=1e-5)
            and math.isclose(self.shadow_darkness, d.shadow_darkness, abs_tol=1e-5)
            and math.isclose(self.sun_intensity, d.sun_intensity, abs_tol=1e-5)
            and all(math.isclose(a, b, abs_tol=1e-5) for a, b in zip(self.sun_color_rgb, d.sun_color_rgb))
            and all(math.isclose(a, b, abs_tol=1e-5) for a, b in zip(self.shadow_tint_rgb, d.shadow_tint_rgb))
            and math.isclose(self.bounce_lift, d.bounce_lift, abs_tol=1e-5)
            and math.isclose(self.ray_distance, d.ray_distance, abs_tol=1e-4)
            and math.isclose(self.contact_thickness, d.contact_thickness, abs_tol=1e-5)
            and math.isclose(self.bias, d.bias, abs_tol=1e-5)
        ):
            return {}
        return {
            "enabled": self.enabled,
            "prefer_dxr11": self.prefer_dxr11,
            "affect_heroes": self.affect_heroes,
            "soft_penumbra": self.soft_penumbra,
            "debug_mask": self.debug_mask,
            "preset": PRESET_NAMES[self.preset],
            "azimuth_deg": round(self.azimuth_deg, 3),
            "elevation_deg": round(self.elevation_deg, 3),
            "softness_deg": round(self.softness_deg, 3),
            "shadow_darkness": round(self.shadow_darkness, 4),
            "sun_intensity": round(self.sun_intensity, 4),
            "sun_color_rgb": [round(v, 4) for v in self.sun_color_rgb],
            "shadow_tint_rgb": [round(v, 4) for v in self.shadow_tint_rgb],
            "bounce_lift": round(self.bounce_lift, 4),
            "ray_distance": round(self.ray_distance, 2),
            "contact_thickness": round(self.contact_thickness, 3),
            "bias": round(self.bias, 3),
        }

    @classmethod
    def from_dict(cls, raw: Any) -> "DxrSunConfig":
        if raw is None or raw == {}:
            return DXR_SUN_DEFAULT
        if not isinstance(raw, Mapping):
            raise ValueError("DXR sun config must be an object")
        allowed = {
            "enabled", "prefer_dxr11", "affect_heroes", "soft_penumbra", "debug_mask",
            "preset", "azimuth_deg", "elevation_deg", "softness_deg", "shadow_darkness",
            "sun_intensity", "sun_color_rgb", "shadow_tint_rgb", "bounce_lift",
            "ray_distance", "contact_thickness", "bias",
        }
        unknown = set(raw.keys()) - allowed
        if unknown:
            raise ValueError(f"Unknown DXR sun config field(s): {sorted(unknown)}")

        def _req_bool(key: str, default: bool) -> bool:
            v = raw.get(key, default)
            if not isinstance(v, bool):
                raise ValueError(f"DXR sun {key} must be a boolean")
            return v

        def _req_num(key: str, default: float) -> float:
            v = raw.get(key, default)
            if isinstance(v, bool) or not isinstance(v, (int, float)):
                raise ValueError(f"DXR sun {key} must be a number")
            return float(v)

        def _req_rgb(key: str, default: tuple[float, float, float]) -> tuple[float, float, float]:
            v = raw.get(key, default)
            if not isinstance(v, (list, tuple)) or len(v) != 3:
                raise ValueError(f"DXR sun {key} must be a 3-number list")
            out = []
            for elem in v:
                if isinstance(elem, bool) or not isinstance(elem, (int, float)):
                    raise ValueError(f"DXR sun {key} entries must be numbers")
                out.append(float(elem))
            return (out[0], out[1], out[2])

        d = DXR_SUN_DEFAULT
        flags = 0
        if _req_bool("enabled", d.enabled):
            flags |= FLAG_ENABLED
        if _req_bool("prefer_dxr11", d.prefer_dxr11):
            flags |= FLAG_PREFER_DXR11
        if _req_bool("affect_heroes", d.affect_heroes):
            flags |= FLAG_AFFECT_HEROES
        if _req_bool("soft_penumbra", d.soft_penumbra):
            flags |= FLAG_SOFT_PENUMBRA
        if _req_bool("debug_mask", d.debug_mask):
            flags |= FLAG_DEBUG_MASK
        raw_preset = raw.get("preset", d.preset)
        if isinstance(raw_preset, str):
            if raw_preset not in PRESET_FROM_NAME:
                raise ValueError(f"Unknown DXR sun preset: {raw_preset}")
            preset = PRESET_FROM_NAME[raw_preset]
        elif isinstance(raw_preset, bool) or not isinstance(raw_preset, int):
            raise ValueError("DXR sun preset must be an integer or preset name")
        else:
            preset = raw_preset
        return cls(
            flags=flags,
            preset=preset,
            azimuth_deg=_req_num("azimuth_deg", d.azimuth_deg),
            elevation_deg=_req_num("elevation_deg", d.elevation_deg),
            softness_deg=_req_num("softness_deg", d.softness_deg),
            shadow_darkness=_req_num("shadow_darkness", d.shadow_darkness),
            sun_intensity=_req_num("sun_intensity", d.sun_intensity),
            sun_color_rgb=_req_rgb("sun_color_rgb", d.sun_color_rgb),
            shadow_tint_rgb=_req_rgb("shadow_tint_rgb", d.shadow_tint_rgb),
            bounce_lift=_req_num("bounce_lift", d.bounce_lift),
            ray_distance=_req_num("ray_distance", d.ray_distance),
            contact_thickness=_req_num("contact_thickness", d.contact_thickness),
            bias=_req_num("bias", d.bias),
        ).validate()


DXR_SUN_DEFAULT = DxrSunConfig()


def preset_config(preset: int | str, *, enabled: bool = True) -> DxrSunConfig:
    """Return a cinema lighting preset matching dolly::dxr_sun_wire::preset_config."""
    if isinstance(preset, str):
        if preset not in PRESET_FROM_NAME:
            raise ValueError(f"Unknown DXR sun preset: {preset}")
        p = PRESET_FROM_NAME[preset]
    else:
        p = int(preset)
    if not 0 <= p < PRESET_COUNT:
        raise ValueError(f"DXR sun preset out of range: {p}")

    flags = (FLAG_ENABLED if enabled else 0) | FLAG_PREFER_DXR11 | FLAG_AFFECT_HEROES | FLAG_SOFT_PENUMBRA
    if p == PRESET_GOLDEN:
        return DxrSunConfig(
            flags=flags,
            preset=PRESET_GOLDEN,
            azimuth_deg=38.0,
            elevation_deg=16.0,
            softness_deg=2.2,
            shadow_darkness=0.72,
            sun_intensity=1.55,
            sun_color_rgb=(1.00, 0.76, 0.44),
            shadow_tint_rgb=(0.22, 0.30, 0.52),
            bounce_lift=0.22,
        )
    if p == PRESET_NOON:
        return DxrSunConfig(
            flags=flags,
            preset=PRESET_NOON,
            azimuth_deg=125.0,
            elevation_deg=74.0,
            softness_deg=0.85,
            shadow_darkness=0.58,
            sun_intensity=1.35,
            sun_color_rgb=(1.00, 0.98, 0.94),
            shadow_tint_rgb=(0.34, 0.42, 0.56),
            bounce_lift=0.30,
        )
    if p == PRESET_DUSK:
        return DxrSunConfig(
            flags=flags,
            preset=PRESET_DUSK,
            azimuth_deg=250.0,
            elevation_deg=11.0,
            softness_deg=3.2,
            shadow_darkness=0.78,
            sun_intensity=1.15,
            sun_color_rgb=(1.00, 0.52, 0.38),
            shadow_tint_rgb=(0.18, 0.22, 0.46),
            bounce_lift=0.16,
        )
    if p == PRESET_LOW_DRAMA:
        return DxrSunConfig(
            flags=flags,
            preset=PRESET_LOW_DRAMA,
            azimuth_deg=18.0,
            elevation_deg=9.0,
            softness_deg=1.1,
            shadow_darkness=0.88,
            sun_intensity=1.90,
            sun_color_rgb=(1.00, 0.82, 0.58),
            shadow_tint_rgb=(0.14, 0.18, 0.30),
            bounce_lift=0.10,
        )
    return replace(DXR_SUN_DEFAULT, flags=flags, preset=PRESET_CUSTOM)


def pack(sequence: int, config: DxrSunConfig) -> bytes:
    """Pack DxrSunConfig into the exact 128-byte DLYDXR01 wire block."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("Invalid DLYDXR01 sequence")
    config.validate()
    return WIRE_STRUCT.pack(
        MAGIC,
        sequence & ~1,
        ABI,
        config.flags & FLAG_MASK,
        config.preset,
        float(config.azimuth_deg),
        float(config.elevation_deg),
        float(config.softness_deg),
        float(config.shadow_darkness),
        float(config.sun_intensity),
        float(config.sun_color_rgb[0]),
        float(config.sun_color_rgb[1]),
        float(config.sun_color_rgb[2]),
        float(config.shadow_tint_rgb[0]),
        float(config.shadow_tint_rgb[1]),
        float(config.shadow_tint_rgb[2]),
        float(config.bounce_lift),
        float(config.ray_distance),
        float(config.contact_thickness),
        float(config.bias),
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    )


def unpack(raw: bytes) -> DxrSunConfig:
    """Unpack and validate a 128-byte DLYDXR01 wire block."""
    if len(raw) < WIRE_BYTES:
        raise ValueError("DLYDXR01 block is truncated")
    vals = WIRE_STRUCT.unpack_from(raw, 0)
    magic, seq, abi, flags, preset = vals[:5]
    floats = vals[5:20]
    reserved = vals[20:31]
    if magic != MAGIC or abi != ABI or (seq & 1) or any(reserved):
        raise ValueError("Invalid DLYDXR01 header or reserved bytes")
    return DxrSunConfig(
        flags=flags,
        preset=preset,
        azimuth_deg=floats[0],
        elevation_deg=floats[1],
        softness_deg=floats[2],
        shadow_darkness=floats[3],
        sun_intensity=floats[4],
        sun_color_rgb=(floats[5], floats[6], floats[7]),
        shadow_tint_rgb=(floats[8], floats[9], floats[10]),
        bounce_lift=floats[11],
        ray_distance=floats[12],
        contact_thickness=floats[13],
        bias=floats[14],
        sequence=seq,
    ).validate()


def apply_action(config: DxrSunConfig, value: int | float, pose: Sequence[float]) -> DxrSunConfig:
    """Apply EditorAction 287 (SetDxrSun) op onto DxrSunConfig."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"Invalid DXR sun op: {value!r}")
    op = int(value)
    vals = list(pose) + [0.0] * max(0, 7 - len(pose))

    if op == OP_RESET:
        return DXR_SUN_DEFAULT
    if op == OP_SET_ENABLED:
        en = vals[0] >= 0.5
        flags = (config.flags | FLAG_ENABLED) if en else (config.flags & ~FLAG_ENABLED)
        return replace(config, flags=flags).validate()
    if op == OP_SET_PRESET:
        p = int(round(_clamp(vals[0], 0.0, float(PRESET_COUNT - 1), float(PRESET_GOLDEN))))
        en = (vals[1] >= 0.5) if vals[1] >= 0.0 else config.enabled
        return preset_config(p, enabled=en).validate()
    if op == OP_SET_ANGLES:
        return replace(
            config,
            preset=PRESET_CUSTOM,
            azimuth_deg=_clamp(vals[0], 0.0, 360.0, config.azimuth_deg),
            elevation_deg=_clamp(vals[1], 5.0, 85.0, config.elevation_deg),
            softness_deg=_clamp(vals[2], 0.25, 10.0, config.softness_deg),
        ).validate()
    if op == OP_SET_LOOK:
        return replace(
            config,
            preset=PRESET_CUSTOM,
            shadow_darkness=_clamp(vals[0], 0.0, 1.0, config.shadow_darkness),
            sun_intensity=_clamp(vals[1], 0.0, 3.0, config.sun_intensity),
            bounce_lift=_clamp(vals[2], 0.0, 1.0, config.bounce_lift),
            ray_distance=_clamp(vals[3], 128.0, 16384.0, config.ray_distance) if vals[3] > 0 else config.ray_distance,
            contact_thickness=_clamp(vals[4], 4.0, 128.0, config.contact_thickness) if vals[4] > 0 else config.contact_thickness,
            bias=_clamp(vals[5], 0.5, 32.0, config.bias) if vals[5] > 0 else config.bias,
        ).validate()
    if op == OP_SET_SUN_COLOR:
        return replace(
            config,
            preset=PRESET_CUSTOM,
            sun_color_rgb=(
                _clamp(vals[0], 0.0, 1.0, config.sun_color_rgb[0]),
                _clamp(vals[1], 0.0, 1.0, config.sun_color_rgb[1]),
                _clamp(vals[2], 0.0, 1.0, config.sun_color_rgb[2]),
            ),
        ).validate()
    if op == OP_SET_SHADOW_TINT:
        return replace(
            config,
            preset=PRESET_CUSTOM,
            shadow_tint_rgb=(
                _clamp(vals[0], 0.0, 1.0, config.shadow_tint_rgb[0]),
                _clamp(vals[1], 0.0, 1.0, config.shadow_tint_rgb[1]),
                _clamp(vals[2], 0.0, 1.0, config.shadow_tint_rgb[2]),
            ),
        ).validate()
    if op == OP_SET_FLAGS:
        if isinstance(vals[0], bool) or not isinstance(vals[0], (int, float)) or not math.isfinite(vals[0]):
            return config.validate()
        new_flags = int(round(vals[0])) & FLAG_MASK
        return replace(config, flags=new_flags).validate()
    raise ValueError(f"Unknown DXR sun op: {op}")
