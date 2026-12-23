"""W3-2: Pre-Tonemap 5-Stage 'True Lens Fill' Optical DOF settings & DLYODOF1 wire block.

Seqlocked 96-byte shared-memory block at offset 2,327,456 (immediately after DLYPFX03
inside the DLYCON01 16 KiB extension tail). Distinct from legacy DLYDOF01.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any

WIRE_MAGIC = b"DLYODOF1"
WIRE_ABI = 1
WIRE_OFFSET = 2327456  # kEditorStageConstraintsOffset (2314240) + 13216 (right after DLYPFX03)
WIRE_STRUCT = struct.Struct("<8s4I15f3I")
assert WIRE_STRUCT.size == 96

FLAG_ENABLED = 1 << 0
FLAG_RACK_LINK = 1 << 1
FLAG_CATSEYE = 1 << 2
FLAG_AUTOFOCUS_LOCK = 1 << 3
FLAG_MASK = 0xF

QUALITY_MODES = ("draft", "balanced", "cinema")
QUALITY_LABELS = ("Draft", "Balanced", "Cinema")
QUALITY_CODE = {name: idx for idx, name in enumerate(QUALITY_MODES)}
QUALITY_FROM_CODE = {idx: name for idx, name in enumerate(QUALITY_MODES)}

RANGES = {
    "aperture_fstop": (1.2, 22.0),
    "focal_length_mm": (14.0, 200.0),
    "focus_distance": (10.0, 5000.0),
    "sensor_width_mm": (12.0, 70.0),
    "max_coc_px": (2.0, 64.0),
    "blade_rotation": (0.0, 360.0),
    "anamorphic_squeeze": (0.5, 2.0),
    "catseye_strength": (0.0, 1.0),
    "bokeh_highlight_boost": (0.0, 4.0),
    "bokeh_threshold": (0.5, 10.0),
    "near_bias": (0.0, 2.0),
    "far_bias": (0.0, 2.0),
    "pull_push_strength": (0.0, 1.0),
}

# Engine DOF ConVars suppressed while Optical DOF is active (journaled in _dof_shader_restore).
SUPPRESS_ENGINE_DOF_CVARS = ("r_depth_of_field", "r_citadel_depthoffield_enable")


def _clamp_f(value: Any, name: str, default: float) -> float:
    lo, hi = RANGES[name]
    try:
        f = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def _clamp_blades(value: Any) -> int:
    try:
        b = int(round(float(value)))
    except (TypeError, ValueError):
        return 7
    if b <= 0:
        return 0
    return max(5, min(9, b))


def _norm_quality(value: Any) -> str:
    if isinstance(value, int):
        return QUALITY_FROM_CODE.get(value, "balanced")
    key = str(value or "balanced").strip().lower()
    return key if key in QUALITY_CODE else "balanced"


@dataclass(frozen=True)
class OpticalDof:
    """True Lens Fill scene-linear Optical DOF settings."""

    enabled: bool = False
    rack_link: bool = True
    catseye_enabled: bool = True
    autofocus_lock: bool = False
    blades: int = 7
    aperture_fstop: float = 2.8
    focal_length_mm: float = 50.0
    focus_distance: float = 320.0
    sensor_width_mm: float = 36.0
    max_coc_px: float = 24.0
    blade_rotation: float = 0.0
    anamorphic_squeeze: float = 1.0
    catseye_strength: float = 0.35
    bokeh_highlight_boost: float = 1.0
    bokeh_threshold: float = 1.5
    near_bias: float = 1.0
    far_bias: float = 1.0
    pull_push_strength: float = 0.85
    quality: str = "balanced"

    def normalized(self) -> "OpticalDof":
        return OpticalDof(
            enabled=bool(self.enabled),
            rack_link=bool(self.rack_link),
            catseye_enabled=bool(self.catseye_enabled),
            autofocus_lock=bool(self.autofocus_lock),
            blades=_clamp_blades(self.blades),
            aperture_fstop=_clamp_f(self.aperture_fstop, "aperture_fstop", 2.8),
            focal_length_mm=_clamp_f(self.focal_length_mm, "focal_length_mm", 50.0),
            focus_distance=_clamp_f(self.focus_distance, "focus_distance", 320.0),
            sensor_width_mm=_clamp_f(self.sensor_width_mm, "sensor_width_mm", 36.0),
            max_coc_px=_clamp_f(self.max_coc_px, "max_coc_px", 24.0),
            blade_rotation=_clamp_f(self.blade_rotation, "blade_rotation", 0.0),
            anamorphic_squeeze=_clamp_f(self.anamorphic_squeeze, "anamorphic_squeeze", 1.0),
            catseye_strength=_clamp_f(self.catseye_strength, "catseye_strength", 0.35),
            bokeh_highlight_boost=_clamp_f(self.bokeh_highlight_boost, "bokeh_highlight_boost", 1.0),
            bokeh_threshold=_clamp_f(self.bokeh_threshold, "bokeh_threshold", 1.5),
            near_bias=_clamp_f(self.near_bias, "near_bias", 1.0),
            far_bias=_clamp_f(self.far_bias, "far_bias", 1.0),
            pull_push_strength=_clamp_f(self.pull_push_strength, "pull_push_strength", 0.85),
            quality=_norm_quality(self.quality),
        )

    def is_default(self) -> bool:
        return self.normalized() == OPTICAL_DOF_DEFAULT

    def wire_flags(self) -> int:
        flags = 0
        if self.enabled:
            flags |= FLAG_ENABLED
        if self.rack_link:
            flags |= FLAG_RACK_LINK
        if self.catseye_enabled:
            flags |= FLAG_CATSEYE
        if self.autofocus_lock:
            flags |= FLAG_AUTOFOCUS_LOCK
        return flags

    def pack_wire(self, sequence: int) -> bytes:
        s = self.normalized()
        return WIRE_STRUCT.pack(
            WIRE_MAGIC,
            int(sequence) & 0xFFFFFFFF,
            WIRE_ABI,
            s.wire_flags(),
            int(s.blades),
            float(s.aperture_fstop),
            float(s.focal_length_mm),
            float(s.focus_distance),
            float(s.sensor_width_mm),
            float(s.max_coc_px),
            float(s.blade_rotation),
            float(s.anamorphic_squeeze),
            float(s.catseye_strength),
            float(s.bokeh_highlight_boost),
            float(s.bokeh_threshold),
            float(s.near_bias),
            float(s.far_bias),
            float(s.pull_push_strength),
            0.0,
            0.0,
            QUALITY_CODE[s.quality],
            0,
            0,
        )

    @classmethod
    def unpack_wire(cls, raw: bytes) -> "OpticalDof":
        if len(raw) < WIRE_STRUCT.size:
            raise ValueError("Optical DOF wire block is truncated")
        vals = WIRE_STRUCT.unpack_from(raw, 0)
        magic, _seq, abi, flags, blades = vals[:5]
        if magic != WIRE_MAGIC or abi != WIRE_ABI:
            raise ValueError("Invalid Optical DOF wire magic or ABI")
        if flags & ~FLAG_MASK:
            raise ValueError("Unknown Optical DOF wire flags")
        floats = vals[5:18]
        quality = vals[20]
        if quality not in QUALITY_FROM_CODE:
            raise ValueError("Invalid Optical DOF quality code")
        return cls(
            enabled=bool(flags & FLAG_ENABLED),
            rack_link=bool(flags & FLAG_RACK_LINK),
            catseye_enabled=bool(flags & FLAG_CATSEYE),
            autofocus_lock=bool(flags & FLAG_AUTOFOCUS_LOCK),
            blades=blades,
            aperture_fstop=floats[0],
            focal_length_mm=floats[1],
            focus_distance=floats[2],
            sensor_width_mm=floats[3],
            max_coc_px=floats[4],
            blade_rotation=floats[5],
            anamorphic_squeeze=floats[6],
            catseye_strength=floats[7],
            bokeh_highlight_boost=floats[8],
            bokeh_threshold=floats[9],
            near_bias=floats[10],
            far_bias=floats[11],
            pull_push_strength=floats[12],
            quality=QUALITY_FROM_CODE[quality],
        ).normalized()

    def to_dict(self) -> dict[str, Any]:
        s = self.normalized()
        out: dict[str, Any] = {}
        d = OPTICAL_DOF_DEFAULT
        if s.enabled != d.enabled:
            out["enabled"] = s.enabled
        if s.rack_link != d.rack_link:
            out["rack_link"] = s.rack_link
        if s.catseye_enabled != d.catseye_enabled:
            out["catseye_enabled"] = s.catseye_enabled
        if s.autofocus_lock != d.autofocus_lock:
            out["autofocus_lock"] = s.autofocus_lock
        if s.blades != d.blades:
            out["blades"] = s.blades
        for field_name in RANGES:
            v = getattr(s, field_name)
            dv = getattr(d, field_name)
            if abs(v - dv) > 1e-6:
                out[field_name] = round(v, 4)
        if s.quality != d.quality:
            out["quality"] = s.quality
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "OpticalDof":
        if not isinstance(raw, dict) or not raw:
            return OPTICAL_DOF_DEFAULT
        d = OPTICAL_DOF_DEFAULT
        return cls(
            enabled=bool(raw.get("enabled", d.enabled)),
            rack_link=bool(raw.get("rack_link", d.rack_link)),
            catseye_enabled=bool(raw.get("catseye_enabled", d.catseye_enabled)),
            autofocus_lock=bool(raw.get("autofocus_lock", d.autofocus_lock)),
            blades=raw.get("blades", d.blades),
            aperture_fstop=raw.get("aperture_fstop", d.aperture_fstop),
            focal_length_mm=raw.get("focal_length_mm", d.focal_length_mm),
            focus_distance=raw.get("focus_distance", d.focus_distance),
            sensor_width_mm=raw.get("sensor_width_mm", d.sensor_width_mm),
            max_coc_px=raw.get("max_coc_px", d.max_coc_px),
            blade_rotation=raw.get("blade_rotation", d.blade_rotation),
            anamorphic_squeeze=raw.get("anamorphic_squeeze", d.anamorphic_squeeze),
            catseye_strength=raw.get("catseye_strength", d.catseye_strength),
            bokeh_highlight_boost=raw.get("bokeh_highlight_boost", d.bokeh_highlight_boost),
            bokeh_threshold=raw.get("bokeh_threshold", d.bokeh_threshold),
            near_bias=raw.get("near_bias", d.near_bias),
            far_bias=raw.get("far_bias", d.far_bias),
            pull_push_strength=raw.get("pull_push_strength", d.pull_push_strength),
            quality=raw.get("quality", d.quality),
        ).normalized()

    def updated(self, **kwargs: Any) -> "OpticalDof":
        return replace(self, **kwargs).normalized()


OPTICAL_DOF_DEFAULT = OpticalDof()
