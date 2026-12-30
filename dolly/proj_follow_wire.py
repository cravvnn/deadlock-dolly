"""Projectile-Follow v2 & Attach ADS Sub-Framing wire codec (DLYPRJ02).

Extends DLYKFD01 with per-ability-slot filtering (slots 1..4), smoothstep
blend_in / blend_out / hold timers, particle-CP fallback for VFX-only casts,
Attach aiming (ADS) sub-camera framing, and minimap invert_map toggle.

Wire layout mirrors ``native/include/dolly_proj_follow_wire.hpp`` bit-for-bit:
  - Offset: 2,327,680 (unused tail of DLYCON01 page strictly after DLYKFD01)
  - Size:   128 bytes
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any

MAGIC = b"DLYPRJ02"
ABI = 1
OFFSET = 2327680

FLAG_PARTICLE_FALLBACK = 1 << 0
FLAG_ATTACH_AIMING = 1 << 1
FLAG_AIMING_ZOOM_GAME = 1 << 2
FLAG_INVERT_MAP = 1 << 3
FLAG_MASK = (
    FLAG_PARTICLE_FALLBACK
    | FLAG_ATTACH_AIMING
    | FLAG_AIMING_ZOOM_GAME
    | FLAG_INVERT_MAP
)

SLOT_1 = 1 << 0
SLOT_2 = 1 << 1
SLOT_3 = 1 << 2
SLOT_4 = 1 << 3
SLOT_ALL = SLOT_1 | SLOT_2 | SLOT_3 | SLOT_4

# SetProjectileFollowV2 (EditorAction 281) op codes passed in value:
OP_SET_SLOTS_AND_TIMING = 0
OP_SET_AIMING = 1
OP_SET_AIMING_ROT = 2
OP_SET_INVERT_MAP = 3

WIRE_STRUCT = struct.Struct("<8s4I4f3f3f2f14I")
WIRE_SIZE = WIRE_STRUCT.size
assert WIRE_SIZE == 128


def _clamp_f(value: Any, lo: float, hi: float, default: float) -> float:
    try:
        f = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def _clean_vec3(
    values: Any,
    lo: float,
    hi: float,
    default: tuple[float, float, float] = (0.0, 0.0, 0.0),
) -> tuple[float, float, float]:
    if not isinstance(values, (list, tuple)) or len(values) < 3:
        return default
    return (
        _clamp_f(values[0], lo, hi, default[0]),
        _clamp_f(values[1], lo, hi, default[1]),
        _clamp_f(values[2], lo, hi, default[2]),
    )


def _norm_slot_mask(value: Any) -> int:
    try:
        mask = int(value) & SLOT_ALL
    except (TypeError, ValueError):
        return SLOT_ALL
    return mask if mask != 0 else SLOT_ALL


@dataclass(frozen=True)
class ProjFollowV2Settings:
    """Projectile-Follow v2, Attach aiming ADS sub-camera, and invert_map settings."""

    slot_mask: int = SLOT_ALL
    blend_in_s: float = 0.25
    blend_out_s: float = 0.35
    hold_s: float = 0.50
    particle_fallback: bool = True
    attach_aiming: bool = False
    aiming_zoom_game: bool = True
    aiming_fov: float = 0.0
    aiming_offset: tuple[float, float, float] = (0.0, 0.0, 0.0)
    aiming_rotate: tuple[float, float, float] = (0.0, 0.0, 0.0)
    aiming_blend_s: float = 0.18
    aiming_hold_s: float = 0.10
    invert_map: bool = False

    def normalized(self) -> "ProjFollowV2Settings":
        return ProjFollowV2Settings(
            slot_mask=_norm_slot_mask(self.slot_mask),
            blend_in_s=_clamp_f(self.blend_in_s, 0.0, 5.0, 0.25),
            blend_out_s=_clamp_f(self.blend_out_s, 0.0, 5.0, 0.35),
            hold_s=_clamp_f(self.hold_s, 0.0, 10.0, 0.50),
            particle_fallback=bool(self.particle_fallback),
            attach_aiming=bool(self.attach_aiming),
            aiming_zoom_game=bool(self.aiming_zoom_game),
            aiming_fov=_clamp_f(self.aiming_fov, 0.0, 150.0, 0.0),
            aiming_offset=_clean_vec3(self.aiming_offset, -500.0, 500.0),
            aiming_rotate=_clean_vec3(self.aiming_rotate, -180.0, 180.0),
            aiming_blend_s=_clamp_f(self.aiming_blend_s, 0.0, 3.0, 0.18),
            aiming_hold_s=_clamp_f(self.aiming_hold_s, 0.0, 5.0, 0.10),
            invert_map=bool(self.invert_map),
        )

    def is_default(self) -> bool:
        return self.normalized() == PROJ_FOLLOW_V2_DEFAULT

    def updated(self, **changes: Any) -> "ProjFollowV2Settings":
        return replace(self, **changes).normalized()

    def slot_allowed(self, slot_1_to_4: int) -> bool:
        mask = _norm_slot_mask(self.slot_mask)
        if slot_1_to_4 < 1 or slot_1_to_4 > 4:
            return (mask & SLOT_ALL) == SLOT_ALL
        return (mask & (1 << (slot_1_to_4 - 1))) != 0

    def to_dict(self) -> dict[str, Any]:
        c = self.normalized()
        return {
            "slot_mask": c.slot_mask,
            "blend_in_s": round(c.blend_in_s, 3),
            "blend_out_s": round(c.blend_out_s, 3),
            "hold_s": round(c.hold_s, 3),
            "particle_fallback": c.particle_fallback,
            "attach_aiming": c.attach_aiming,
            "aiming_zoom_game": c.aiming_zoom_game,
            "aiming_fov": round(c.aiming_fov, 2),
            "aiming_offset": [round(x, 3) for x in c.aiming_offset],
            "aiming_rotate": [round(x, 3) for x in c.aiming_rotate],
            "aiming_blend_s": round(c.aiming_blend_s, 3),
            "aiming_hold_s": round(c.aiming_hold_s, 3),
            "invert_map": c.invert_map,
        }

    @classmethod
    def from_dict(cls, raw: Any) -> "ProjFollowV2Settings":
        if isinstance(raw, cls):
            return raw.normalized()
        if not isinstance(raw, dict):
            return cls()
        return cls(
            slot_mask=raw.get("slot_mask", SLOT_ALL),
            blend_in_s=raw.get("blend_in_s", 0.25),
            blend_out_s=raw.get("blend_out_s", 0.35),
            hold_s=raw.get("hold_s", 0.50),
            particle_fallback=bool(raw.get("particle_fallback", True)),
            attach_aiming=bool(raw.get("attach_aiming", False)),
            aiming_zoom_game=bool(raw.get("aiming_zoom_game", True)),
            aiming_fov=raw.get("aiming_fov", 0.0),
            aiming_offset=raw.get("aiming_offset", (0.0, 0.0, 0.0)),
            aiming_rotate=raw.get("aiming_rotate", (0.0, 0.0, 0.0)),
            aiming_blend_s=raw.get("aiming_blend_s", 0.18),
            aiming_hold_s=raw.get("aiming_hold_s", 0.10),
            invert_map=bool(raw.get("invert_map", False)),
        ).normalized()


PROJ_FOLLOW_V2_DEFAULT = ProjFollowV2Settings()


def pack_proj_follow_v2(settings: ProjFollowV2Settings, seq: int = 2) -> bytes:
    """Pack a 128-byte seqlocked DLYPRJ02 block matching dolly_proj_follow_wire.hpp."""
    c = settings.normalized()
    even_seq = int(seq) & 0xFFFFFFFE
    flags = 0
    if c.particle_fallback:
        flags |= FLAG_PARTICLE_FALLBACK
    if c.attach_aiming:
        flags |= FLAG_ATTACH_AIMING
    if c.aiming_zoom_game:
        flags |= FLAG_AIMING_ZOOM_GAME
    if c.invert_map:
        flags |= FLAG_INVERT_MAP
    return WIRE_STRUCT.pack(
        MAGIC,
        even_seq,
        ABI,
        flags,
        c.slot_mask,
        c.blend_in_s,
        c.blend_out_s,
        c.hold_s,
        c.aiming_fov,
        c.aiming_offset[0],
        c.aiming_offset[1],
        c.aiming_offset[2],
        c.aiming_rotate[0],
        c.aiming_rotate[1],
        c.aiming_rotate[2],
        c.aiming_blend_s,
        c.aiming_hold_s,
        *([0] * 14),
    )


def unpack_proj_follow_v2(buf: bytes | bytearray | memoryview) -> dict[str, Any]:
    """Decode a 128-byte DLYPRJ02 block matching dolly_proj_follow_wire.hpp::decode."""
    if len(buf) < WIRE_SIZE:
        raise ValueError(f"DLYPRJ02 buffer too short: expected {WIRE_SIZE}, got {len(buf)}")
    vals = WIRE_STRUCT.unpack_from(buf, 0)
    magic, seq, abi, flags, slot_mask = vals[0:5]
    if magic != MAGIC or abi != ABI or (seq & 1) != 0:
        raise ValueError("Invalid DLYPRJ02 header")
    blend_in_s, blend_out_s, hold_s, aiming_fov = vals[5:9]
    aiming_offset = (vals[9], vals[10], vals[11])
    aiming_rotate = (vals[12], vals[13], vals[14])
    aiming_blend_s, aiming_hold_s = vals[15], vals[16]

    def _finite_in(v: float, lo: float, hi: float) -> bool:
        return math.isfinite(v) and lo <= v <= hi

    if (
        not _finite_in(blend_in_s, 0.0, 5.0)
        or not _finite_in(blend_out_s, 0.0, 5.0)
        or not _finite_in(hold_s, 0.0, 10.0)
        or not _finite_in(aiming_fov, 0.0, 150.0)
        or not _finite_in(aiming_blend_s, 0.0, 3.0)
        or not _finite_in(aiming_hold_s, 0.0, 5.0)
        or not all(_finite_in(x, -500.0, 500.0) for x in aiming_offset)
        or not all(_finite_in(x, -180.0, 180.0) for x in aiming_rotate)
    ):
        raise ValueError("Invalid DLYPRJ02 float field")

    settings = ProjFollowV2Settings(
        slot_mask=_norm_slot_mask(slot_mask),
        blend_in_s=blend_in_s,
        blend_out_s=blend_out_s,
        hold_s=hold_s,
        particle_fallback=bool(flags & FLAG_PARTICLE_FALLBACK),
        attach_aiming=bool(flags & FLAG_ATTACH_AIMING),
        aiming_zoom_game=bool(flags & FLAG_AIMING_ZOOM_GAME),
        aiming_fov=aiming_fov,
        aiming_offset=aiming_offset,
        aiming_rotate=aiming_rotate,
        aiming_blend_s=aiming_blend_s,
        aiming_hold_s=aiming_hold_s,
        invert_map=bool(flags & FLAG_INVERT_MAP),
    )
    return {
        "sequence": seq,
        "abi": abi,
        "flags": flags,
        "settings": settings,
    }
