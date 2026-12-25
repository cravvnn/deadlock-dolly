"""DLYLGT02 wire packer and lossless light-type conversion (Drop 2: C3-1 + C3-3).

Seqlocked 8 KiB page at offset 2,330,624 strictly after DLYCON01. Carries
per-light mount modes (World / Camera / Mounted / Chase / Drone / Orbit),
lock-on targeting, per-light Hero-Only Isolation, and lightweight per-light
Spotlight Beam Haze.
"""
from __future__ import annotations

import math
import struct
from typing import Iterable

MAGIC = b"DLYLGT02"
ABI = 1
OFFSET = 2330624
PAGE_BYTES = 8192
MAX_ROWS = 64
REPLAY_UID_BIT = 0x80000000

MOUNT_MODES = ("world", "camera", "mounted", "chase", "drone", "orbit")
MOUNT_MODE_CODE = {name: i for i, name in enumerate(MOUNT_MODES)}
MOUNT_MODE_LABELS = ("World", "Camera", "Mounted", "Chase", "Drone", "Orbit")

LOCK_ON_MODES = ("off", "target")
LOCK_ON_CODE = {name: i for i, name in enumerate(LOCK_ON_MODES)}

ANCHOR_POINTS = ("origin", "pelvis", "chest", "head", "hand_l", "hand_r")
ANCHOR_CODE = {name: i for i, name in enumerate(ANCHOR_POINTS)}
ANCHOR_LABELS = ("Origin", "Pelvis", "Chest", "Head", "Hand L", "Hand R")

ISOLATION_MODES = ("off", "all_heroes", "specific_hero")
ISOLATION_CODE = {name: i for i, name in enumerate(ISOLATION_MODES)}

HAZE_FLAG_ENABLED = 1 << 0

MAX_OFFSET = 8192.0
MAX_ORBIT_SPEED = 720.0
MAX_LAG_SECONDS = 4.0
MIN_HAZE_INTENSITY = 0.0
MAX_HAZE_INTENSITY = 2.5
DEF_HAZE_INTENSITY = 0.65
MIN_HAZE_G = 0.0
MAX_HAZE_G = 0.92
DEF_HAZE_G = 0.55
MIN_HAZE_FALLOFF = 0.2
MAX_HAZE_FALLOFF = 4.0
DEF_HAZE_FALLOFF = 1.2

HEADER_STRUCT = struct.Struct("<8s6I")
ROW_STRUCT = struct.Struct("<I6BH3I10f")
BLOCK_STRUCT = struct.Struct("<8s6I" + "I6BH3I10f" * MAX_ROWS)

assert HEADER_STRUCT.size == 32
assert ROW_STRUCT.size == 64
assert BLOCK_STRUCT.size == 4128 and BLOCK_STRUCT.size <= PAGE_BYTES

LOCAL_LIGHT_TYPES = frozenset(("omni", "spot", "barn"))
PARALLEL_LIGHT_TYPES = frozenset(("directional", "ortho"))


def _clamp_f(value, lo: float, hi: float, default: float) -> float:
    try:
        f = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def normalize_mount_mode(value, *, attach_camera: bool = False) -> str:
    if isinstance(value, int) and 0 <= value < len(MOUNT_MODES):
        mode = MOUNT_MODES[value]
    else:
        mode = str(value or "world").strip().lower()
        if mode not in MOUNT_MODE_CODE:
            mode = "world"
    if mode == "world" and attach_camera:
        return "camera"
    return mode


def normalize_lock_on_mode(value) -> str:
    if isinstance(value, int) and 0 <= value < len(LOCK_ON_MODES):
        return LOCK_ON_MODES[value]
    key = str(value or "off").strip().lower()
    return key if key in LOCK_ON_CODE else "off"


def normalize_anchor(value, default: str = "chest") -> str:
    if isinstance(value, int) and 0 <= value < len(ANCHOR_POINTS):
        return ANCHOR_POINTS[value]
    key = str(value or default).strip().lower()
    return key if key in ANCHOR_CODE else default


def normalize_isolation_mode(value) -> str:
    if isinstance(value, int) and 0 <= value < len(ISOLATION_MODES):
        return ISOLATION_MODES[value]
    key = str(value or "off").strip().lower()
    return key if key in ISOLATION_CODE else "off"


def normalize_uid(value) -> int:
    try:
        v = int(value)
    except (TypeError, ValueError):
        return 0
    return v & 0xFFFFFFFF if v > 0 else 0


def lossless_light_type_intensity(intensity: float, old_type: str, new_type: str,
                                  *, ref_distance: float = 240.0) -> float:
    """Convert light intensity across Local <-> Parallel light types without losing look.

    Local lights (omni/spot/barn) attenuate quadratically normalized at 100 u;
    Parallel lights (directional/ortho) apply uniform linear radiance.
    """
    val = _clamp_f(intensity, 0.0, 100.0, 1.0)
    old_local = str(old_type or "spot").lower() in LOCAL_LIGHT_TYPES
    new_local = str(new_type or "spot").lower() in LOCAL_LIGHT_TYPES
    if old_local == new_local:
        return val
    # Perceptual scale factor between 100u-normalized local falloff and parallel sun-like intensity.
    dist = max(100.0, min(1000.0, float(ref_distance)))
    ratio = (dist / 100.0) ** 2  # ~5.76x at 240 u
    scaled = val / ratio if old_local and not new_local else val * ratio
    return _clamp_f(scaled, 0.05 if val > 0.0 else 0.0, 100.0, val)


def _attr(obj, name: str, default):
    if isinstance(obj, dict):
        return obj.get(name, default)
    return getattr(obj, name, default)


def _is_light(obj) -> bool:
    if isinstance(obj, dict):
        return obj.get("kind") == "light" or str(obj.get("library_id", "")).startswith("light_")
    return bool(getattr(obj, "is_light", False))


def pack_light_mounts(objects: Iterable, *, sequence: int = 2) -> bytes:
    """Pack DLYLGT02 seqlocked block for all lights in `objects`."""
    seq = int(sequence) & 0xFFFFFFFE
    rows: list[tuple] = []
    for obj in objects:
        if len(rows) >= MAX_ROWS or not _is_light(obj):
            continue
        uid = normalize_uid(_attr(obj, "uid", 0))
        if uid == 0:
            continue
        attach_cam = bool(_attr(obj, "attach_camera", False))
        mount_mode = normalize_mount_mode(_attr(obj, "mount_mode", "world"), attach_camera=attach_cam)
        lock_mode = normalize_lock_on_mode(_attr(obj, "lock_on_mode", "off"))
        mount_anchor = normalize_anchor(_attr(obj, "mount_anchor", "chest"), "chest")
        lock_anchor = normalize_anchor(_attr(obj, "lock_anchor", "chest"), "chest")
        iso_mode = normalize_isolation_mode(_attr(obj, "isolation_mode", "off"))
        beam_haze = bool(_attr(obj, "beam_haze", False))
        haze_flags = HAZE_FLAG_ENABLED if beam_haze else 0
        mount_target = normalize_uid(_attr(obj, "mount_target_uid", 0))
        lock_target = normalize_uid(_attr(obj, "lock_target_uid", 0))
        iso_target = normalize_uid(_attr(obj, "isolation_target_uid", 0))
        raw_off = _attr(obj, "mount_offset", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
        off0 = _clamp_f(raw_off[0] if len(raw_off) > 0 else 0.0, -MAX_OFFSET, MAX_OFFSET, 0.0)
        off1 = _clamp_f(raw_off[1] if len(raw_off) > 1 else 0.0, -MAX_OFFSET, MAX_OFFSET, 0.0)
        off2 = _clamp_f(raw_off[2] if len(raw_off) > 2 else 0.0, -MAX_OFFSET, MAX_OFFSET, 0.0)
        orbit_spd = _clamp_f(_attr(obj, "orbit_speed_deg", 0.0), -MAX_ORBIT_SPEED, MAX_ORBIT_SPEED, 0.0)
        lag_s = _clamp_f(_attr(obj, "mount_lag", 0.0), 0.0, MAX_LAG_SECONDS, 0.0)
        haze_int = _clamp_f(_attr(obj, "beam_haze_intensity", DEF_HAZE_INTENSITY),
                            MIN_HAZE_INTENSITY, MAX_HAZE_INTENSITY, DEF_HAZE_INTENSITY)
        haze_g = _clamp_f(_attr(obj, "beam_haze_g", DEF_HAZE_G), MIN_HAZE_G, MAX_HAZE_G, DEF_HAZE_G)
        haze_fall = _clamp_f(_attr(obj, "beam_haze_falloff", DEF_HAZE_FALLOFF),
                             MIN_HAZE_FALLOFF, MAX_HAZE_FALLOFF, DEF_HAZE_FALLOFF)
        # Prevent self-targeting cycles on mount/lock targets.
        if mount_target == uid:
            mount_target = 0
            if mount_mode in ("mounted", "chase", "drone", "orbit"):
                mount_mode = "world"
        if lock_target == uid:
            lock_target = 0
            lock_mode = "off"
        rows.append((
            uid,
            MOUNT_MODE_CODE[mount_mode],
            LOCK_ON_CODE[lock_mode],
            ANCHOR_CODE[mount_anchor],
            ANCHOR_CODE[lock_anchor],
            ISOLATION_CODE[iso_mode],
            haze_flags,
            0,
            mount_target,
            lock_target,
            iso_target,
            off0, off1, off2,
            orbit_spd, lag_s,
            haze_int, haze_g, haze_fall,
            0.0, 0.0,
        ))
    buf = bytearray(BLOCK_STRUCT.size)
    HEADER_STRUCT.pack_into(buf, 0, MAGIC, seq, ABI, 0, len(rows), 0, 0)
    pos = HEADER_STRUCT.size
    for row in rows:
        ROW_STRUCT.pack_into(buf, pos, *row)
        pos += ROW_STRUCT.size
    return bytes(buf)


def unpack_light_mounts(data: bytes) -> dict:
    """Decode DLYLGT02 block into a dictionary for tests and diagnostics."""
    if len(data) < BLOCK_STRUCT.size:
        raise ValueError("DLYLGT02 buffer too short")
    magic, seq, abi, flags, count, _r0, _r1 = HEADER_STRUCT.unpack_from(data, 0)
    if magic != MAGIC or abi != ABI or flags != 0 or count > MAX_ROWS:
        raise ValueError("Invalid DLYLGT02 header")
    out = []
    pos = HEADER_STRUCT.size
    for _ in range(count):
        vals = ROW_STRUCT.unpack_from(data, pos)
        pos += ROW_STRUCT.size
        out.append({
            "uid": vals[0],
            "mount_mode": MOUNT_MODES[vals[1]] if vals[1] < len(MOUNT_MODES) else "world",
            "lock_on_mode": LOCK_ON_MODES[vals[2]] if vals[2] < len(LOCK_ON_MODES) else "off",
            "mount_anchor": ANCHOR_POINTS[vals[3]] if vals[3] < len(ANCHOR_POINTS) else "chest",
            "lock_anchor": ANCHOR_POINTS[vals[4]] if vals[4] < len(ANCHOR_POINTS) else "chest",
            "isolation_mode": ISOLATION_MODES[vals[5]] if vals[5] < len(ISOLATION_MODES) else "off",
            "beam_haze": bool(vals[6] & HAZE_FLAG_ENABLED),
            "mount_target_uid": vals[8],
            "lock_target_uid": vals[9],
            "isolation_target_uid": vals[10],
            "mount_offset": [vals[11], vals[12], vals[13]],
            "orbit_speed_deg": vals[14],
            "mount_lag": vals[15],
            "beam_haze_intensity": vals[16],
            "beam_haze_g": vals[17],
            "beam_haze_falloff": vals[18],
        })
    return {"sequence": seq, "abi": abi, "rows": out}
