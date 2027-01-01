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
FLAG_ALLOW_OTHER_OWNERS = 1 << 4
FLAG_MASK = (
    FLAG_PARTICLE_FALLBACK
    | FLAG_ATTACH_AIMING
    | FLAG_AIMING_ZOOM_GAME
    | FLAG_INVERT_MAP
    | FLAG_ALLOW_OTHER_OWNERS
)

ANGLE_CHASE = 0
ANGLE_SIDE = 1
ANGLE_FRONT = 2
ANGLE_COUNT = 3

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
OP_SET_FRAMING_V3 = 4
OP_SET_TARGET_AND_BAKE = 5

WIRE_STRUCT = struct.Struct("<8s4I4f3f3f2ff3I10I")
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


def _norm_schema_offset(value: Any) -> int:
    try:
        off = int(value)
    except (TypeError, ValueError):
        return 0
    return off if 8 <= off <= 0x8000 else 0


@dataclass(frozen=True)
class ProjFollowV2Settings:
    """Projectile-Follow v2/v3, Attach aiming ADS sub-camera, and invert_map settings."""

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
    allow_other_owners: bool = False
    camera_angle: int = ANGLE_CHASE
    side_offset: float = 0.0
    owner_entity_offset: int = 0
    pawn_controller_offset: int = 0

    def normalized(self) -> "ProjFollowV2Settings":
        try:
            angle = int(self.camera_angle)
        except (TypeError, ValueError):
            angle = ANGLE_CHASE
        if not 0 <= angle < ANGLE_COUNT:
            angle = ANGLE_CHASE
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
            allow_other_owners=bool(self.allow_other_owners),
            camera_angle=angle,
            side_offset=_clamp_f(self.side_offset, -400.0, 400.0, 0.0),
            owner_entity_offset=_norm_schema_offset(self.owner_entity_offset),
            pawn_controller_offset=_norm_schema_offset(self.pawn_controller_offset),
        )

    def is_default(self) -> bool:
        c = self.normalized()
        return replace(c, owner_entity_offset=0, pawn_controller_offset=0) == PROJ_FOLLOW_V2_DEFAULT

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
            "allow_other_owners": c.allow_other_owners,
            "camera_angle": c.camera_angle,
            "side_offset": round(c.side_offset, 2),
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
            allow_other_owners=bool(raw.get("allow_other_owners", False)),
            camera_angle=raw.get("camera_angle", ANGLE_CHASE),
            side_offset=raw.get("side_offset", 0.0),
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
    if c.allow_other_owners:
        flags |= FLAG_ALLOW_OTHER_OWNERS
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
        c.side_offset,
        c.camera_angle,
        c.owner_entity_offset,
        c.pawn_controller_offset,
        *([0] * 10),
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
    side_offset, camera_angle, owner_entity_offset, pawn_controller_offset = vals[17:21]

    def _finite_in(v: float, lo: float, hi: float) -> bool:
        return math.isfinite(v) and lo <= v <= hi

    if (
        not _finite_in(blend_in_s, 0.0, 5.0)
        or not _finite_in(blend_out_s, 0.0, 5.0)
        or not _finite_in(hold_s, 0.0, 10.0)
        or not _finite_in(aiming_fov, 0.0, 150.0)
        or not _finite_in(aiming_blend_s, 0.0, 3.0)
        or not _finite_in(aiming_hold_s, 0.0, 5.0)
        or not _finite_in(side_offset, -400.0, 400.0)
        or camera_angle >= ANGLE_COUNT
        or (owner_entity_offset != 0 and not 8 <= owner_entity_offset <= 0x8000)
        or (pawn_controller_offset != 0 and not 8 <= pawn_controller_offset <= 0x8000)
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
        allow_other_owners=bool(flags & FLAG_ALLOW_OTHER_OWNERS),
        camera_angle=int(camera_angle),
        side_offset=side_offset,
        owner_entity_offset=int(owner_entity_offset),
        pawn_controller_offset=int(pawn_controller_offset),
    )
    return {
        "sequence": seq,
        "abi": abi,
        "flags": flags,
        "settings": settings,
    }


def _angle_delta_deg(a: float, b: float) -> float:
    return ((b - a + 180.0) % 360.0) - 180.0


def simplify_pov_samples_to_keyframes(
    samples: list[dict[str, Any]],
    duration: float,
    *,
    min_keys: int = 2,
    max_keys: int = 24,
    pos_tol: float = 10.0,
    angle_tol: float = 2.5,
) -> list[dict[str, float]]:
    """Simplify captured POV/Projectile Follow samples into smooth camera keyframes.

    Uses Ramer-Douglas-Peucker in combined 3D + orientation space so straight hero
    motion stays sparse while projectile blend-in, chase curve, impact hold, and
    return transitions retain accurate spline control points.
    """
    cleaned: list[tuple[float, float, float, float, float, float, float, float]] = []
    last_t = -1.0
    for s in samples or ():
        if not isinstance(s, dict):
            continue
        t_raw = s.get("time", s.get("phase"))
        pose = s.get("applied_pose") or s.get("original_pose")
        if t_raw is None or not isinstance(pose, (list, tuple)) or len(pose) < 6:
            continue
        try:
            t = float(t_raw)
            vals = [float(pose[i]) for i in range(6)]
            fov_raw = s.get("applied_fov", s.get("original_fov", 90.0))
            fov = float(fov_raw) if fov_raw is not None else 90.0
        except (TypeError, ValueError):
            continue
        if not math.isfinite(t) or t < 0.0 or not all(math.isfinite(v) for v in vals):
            continue
        if not math.isfinite(fov) or not 10.0 <= fov <= 160.0:
            fov = 90.0
        if t <= last_t + 1e-4:
            continue
        last_t = t
        cleaned.append((t, vals[0], vals[1], vals[2], vals[3], vals[4], vals[5], fov))

    if len(cleaned) < 2:
        return []

    t0 = cleaned[0][0]
    dur = max(0.1, float(duration) if math.isfinite(duration) and duration > 0 else (cleaned[-1][0] - t0))
    pts: list[tuple[float, float, float, float, float, float, float, float]] = []
    for p in cleaned:
        ct = round(max(0.0, min(dur, p[0] - t0)), 4)
        if pts and ct <= pts[-1][0] + 1e-4:
            # Keep the latest pose at the clamped end timestamp rather than emitting duplicates.
            pts[-1] = (pts[-1][0], *p[1:])
            continue
        pts.append((ct, *p[1:]))
    if len(pts) < 2 or pts[-1][0] <= pts[0][0] + 1e-4:
        return []

    def _point_error(i: int, a: int, b: int) -> float:
        pa, pb, pi = pts[a], pts[b], pts[i]
        span = pb[0] - pa[0]
        u = (pi[0] - pa[0]) / span if span > 1e-6 else 0.0
        pos_err = math.sqrt(
            sum(((pa[k] + (pb[k] - pa[k]) * u) - pi[k]) ** 2 for k in (1, 2, 3))
        )
        ang_err = max(
            abs(_angle_delta_deg(pa[k] + _angle_delta_deg(pa[k], pb[k]) * u, pi[k]))
            for k in (4, 5, 6)
        )
        fov_err = abs((pa[7] + (pb[7] - pa[7]) * u) - pi[7])
        return max(pos_err / max(1e-3, pos_tol), ang_err / max(1e-3, angle_tol), fov_err / 2.0)

    keep: set[int] = {0, len(pts) - 1}
    # Iteratively insert the worst-error split point until tolerance or max_keys is reached.
    cap = max(min_keys, int(max_keys))
    while len(keep) < cap:
        ordered = sorted(keep)
        best_idx = -1
        best_err = 0.0
        for seg in range(len(ordered) - 1):
            a, b = ordered[seg], ordered[seg + 1]
            for i in range(a + 1, b):
                err = _point_error(i, a, b)
                if err > best_err:
                    best_err = err
                    best_idx = i
        if best_idx < 0 or (best_err < 1.0 and len(keep) >= min_keys):
            break
        keep.add(best_idx)

    result: list[dict[str, float]] = []
    for idx in sorted(keep):
        p = pts[idx]
        result.append({
            "time": round(p[0], 4),
            "x": round(p[1], 3),
            "y": round(p[2], 3),
            "z": round(p[3], 3),
            "pitch": round(p[4], 3),
            "yaw": round(p[5], 3),
            "roll": round(p[6], 3),
            "fov": round(p[7], 2),
        })
    return result
