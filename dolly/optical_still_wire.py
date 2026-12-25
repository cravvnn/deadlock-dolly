"""Optical Sub-Frame Accumulation & Zero-Relaunch Off-Axis Tiled Still wire (`DLYOPT01`).

Lives inside the verified 976-byte free tail of the Media shared-memory mapping
at offset ``7,216`` (immediately after ``DLYAOV01`` at ``6,192..7,216``,
strictly before ``STATUS_OFFSET = 8,192``; zero growth to ``MAPPING_BYTES``).
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct

WIRE_MAGIC = b"DLYOPT01"
WIRE_ABI = 1
WIRE_OFFSET = 7216
WIRE_SIZE = 256

MODES = ("off", "still_optical_hdr", "video_joint_dof", "video_ssaa_4x", "tiled_still")
MODE_CODE = {name: idx for idx, name in enumerate(MODES)}

FLAG_ACTIVE = 1 << 0
FLAG_OPTICAL_DOF = 1 << 1
FLAG_SSAA_HALTON = 1 << 2
FLAG_TILED = 1 << 3
FLAG_SUPPRESS_POST_DOF = 1 << 4
FLAG_SUPPRESS_POST_FX = 1 << 5
FLAG_FREEZE_WEATHER = 1 << 6
FLAG_PRESERVE_SHEAR = 1 << 7
FLAG_EXPOSURE_PINNED = 1 << 8
FLAG_MASK = 0x1FF

WIRE_STRUCT = struct.Struct("<8s10I8f2I14f2I26I")
assert WIRE_STRUCT.size == WIRE_SIZE


@dataclass(frozen=True)
class OpticalStillConfig:
    mode: str = "off"
    flags: int = 0
    optical_samples: int = 1
    ssaa_samples: int = 1
    sample_index: int = 0
    sharp_index: int = 0
    sobol_seed: int = 0
    blades: int = 9
    aperture_fstop: float = 2.8
    focal_length_mm: float = 50.0
    focus_distance: float = 220.0
    sensor_width_mm: float = 36.0
    blade_rotation_deg: float = 0.0
    anamorphic_squeeze: float = 1.0
    world_scale: float = 1.0
    fov_overscan: float = 1.0
    tile_index: int = 0
    tile_count: int = 0
    tile_origin_px: tuple[float, float] = (0.0, 0.0)
    tile_size_px: tuple[float, float] = (0.0, 0.0)
    full_size_px: tuple[float, float] = (0.0, 0.0)
    proj_scale: tuple[float, float] = (1.0, 1.0)
    proj_offset: tuple[float, float] = (0.0, 0.0)
    jitter_px: tuple[float, float] = (0.0, 0.0)
    manual_aperture_uv: tuple[float, float] = (0.0, 0.0)
    use_manual_uv: bool = False
    odt_mode: int = 0

    def updated(self, **kwargs) -> "OpticalStillConfig":
        return replace(self, **kwargs)


def _clamp(v: float, lo: float, hi: float) -> float:
    f = float(v)
    if not math.isfinite(f):
        return lo
    return max(lo, min(hi, f))


def pack_optical_still(cfg: OpticalStillConfig | None, *, sequence: int = 2) -> bytes:
    if type(sequence) is not int or sequence <= 0 or (sequence & 1) or sequence > 0xFFFFFFFE:
        raise ValueError("DLYOPT01 sequence must be a positive even uint32")
    c = cfg or OpticalStillConfig()
    mode_code = MODE_CODE.get(str(c.mode), 0)
    flags = int(c.flags) & FLAG_MASK
    if mode_code == 0:
        flags = 0
    opt_samples = int(c.optical_samples)
    if opt_samples not in (1, 4, 8, 16, 32, 64):
        opt_samples = 1
    ssaa = int(c.ssaa_samples) if int(c.ssaa_samples) in (1, 2, 4) else 1
    sample_idx = max(0, min(opt_samples - 1, int(c.sample_index)))
    sharp_idx = max(0, min(opt_samples - 1, int(c.sharp_index)))
    blades = int(c.blades)
    if blades != 0 and not (5 <= blades <= 12):
        blades = 9
    return WIRE_STRUCT.pack(
        WIRE_MAGIC,
        sequence,
        WIRE_ABI,
        mode_code,
        flags,
        opt_samples,
        ssaa,
        sample_idx,
        sharp_idx,
        int(c.sobol_seed) & 0xFFFFFFFF,
        blades,
        _clamp(c.aperture_fstop, 1.2, 22.0),
        _clamp(c.focal_length_mm, 14.0, 200.0),
        _clamp(c.focus_distance, 10.0, 5000.0),
        _clamp(c.sensor_width_mm, 12.0, 70.0),
        _clamp(c.blade_rotation_deg, 0.0, 360.0),
        _clamp(c.anamorphic_squeeze, 0.5, 2.0),
        _clamp(c.world_scale, 0.0, 8.0),
        _clamp(c.fov_overscan, 1.0, 1.15),
        max(0, int(c.tile_index)),
        max(0, int(c.tile_count)),
        float(c.tile_origin_px[0]),
        float(c.tile_origin_px[1]),
        _clamp(c.tile_size_px[0], 0.0, 16384.0),
        _clamp(c.tile_size_px[1], 0.0, 16384.0),
        _clamp(c.full_size_px[0], 0.0, 16384.0),
        _clamp(c.full_size_px[1], 0.0, 16384.0),
        _clamp(c.proj_scale[0], 0.25, 32.0),
        _clamp(c.proj_scale[1], 0.25, 32.0),
        _clamp(c.proj_offset[0], -32.0, 32.0),
        _clamp(c.proj_offset[1], -32.0, 32.0),
        _clamp(c.jitter_px[0], -1.0, 1.0),
        _clamp(c.jitter_px[1], -1.0, 1.0),
        _clamp(c.manual_aperture_uv[0], -1.0, 1.0),
        _clamp(c.manual_aperture_uv[1], -1.0, 1.0),
        1 if c.use_manual_uv else 0,
        max(0, min(3, int(c.odt_mode))),
        *([0] * 26),
    )


def unpack_optical_still(data: bytes | memoryview) -> OpticalStillConfig:
    raw = bytes(data[:WIRE_SIZE])
    if len(raw) != WIRE_SIZE or not any(raw):
        return OpticalStillConfig()
    vals = WIRE_STRUCT.unpack(raw)
    magic, seq, abi, mode_code, flags = vals[0], vals[1], vals[2], vals[3], vals[4]
    if magic != WIRE_MAGIC or (seq & 1) or abi != WIRE_ABI or mode_code >= len(MODES) or (flags & ~FLAG_MASK):
        raise ValueError("Invalid DLYOPT01 optical still wire block")
    return OpticalStillConfig(
        mode=MODES[mode_code],
        flags=flags,
        optical_samples=vals[5],
        ssaa_samples=vals[6],
        sample_index=vals[7],
        sharp_index=vals[8],
        sobol_seed=vals[9],
        blades=vals[10],
        aperture_fstop=vals[11],
        focal_length_mm=vals[12],
        focus_distance=vals[13],
        sensor_width_mm=vals[14],
        blade_rotation_deg=vals[15],
        anamorphic_squeeze=vals[16],
        world_scale=vals[17],
        fov_overscan=vals[18],
        tile_index=vals[19],
        tile_count=vals[20],
        tile_origin_px=(vals[21], vals[22]),
        tile_size_px=(vals[23], vals[24]),
        full_size_px=(vals[25], vals[26]),
        proj_scale=(vals[27], vals[28]),
        proj_offset=(vals[29], vals[30]),
        jitter_px=(vals[31], vals[32]),
        manual_aperture_uv=(vals[33], vals[34]),
        use_manual_uv=bool(vals[35]),
        odt_mode=vals[36],
    )


__all__ = (
    "FLAG_ACTIVE",
    "FLAG_EXPOSURE_PINNED",
    "FLAG_FREEZE_WEATHER",
    "FLAG_MASK",
    "FLAG_OPTICAL_DOF",
    "FLAG_PRESERVE_SHEAR",
    "FLAG_SSAA_HALTON",
    "FLAG_SUPPRESS_POST_DOF",
    "FLAG_SUPPRESS_POST_FX",
    "FLAG_TILED",
    "MODES",
    "OpticalStillConfig",
    "WIRE_ABI",
    "WIRE_MAGIC",
    "WIRE_OFFSET",
    "WIRE_SIZE",
    "pack_optical_still",
    "unpack_optical_still",
)
