"""C8-2: Seqlocked DLYMAT01 shared-memory wire codec for Per-Instance Actor Look.

Mirrors ``native/include/dolly_actor_look_wire.hpp`` byte-for-byte:
- Placed in the unused 8,192-byte tail of the DLYMSH01 custom-mesh page at
  offset 2,342,912 + 24,576 = 2,367,488 (0-byte SHM growth).
- Binary layout (little-endian, tightly packed):
    Header  <8s6I>     32 bytes  (magic, sequence, abi, count, flags, reserved[2])
    Row     <4I22f2I>  112 bytes x 64 slots = 7,168 bytes
    Total:  7,200 bytes <= 8,192 bytes tail.
- Action 285 (``actor_look_action``) op codes 0..9 and JSON persistence helpers.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any, Mapping, Sequence

MAGIC = b"DLYMAT01"
ABI = 1
OFFSET = 2342912 + 24576
PAGE_TAIL_BYTES = 8192
MAX_SLOTS = 64

HEADER_FLAG_MUTED = 1 << 0
HEADER_FLAG_MASK = HEADER_FLAG_MUTED

FLAG_ENABLED = 1 << 0
FLAG_UNLIT = 1 << 1
FLAG_OUTLINE = 1 << 2
FLAG_CEL = 1 << 3
FLAG_FRESNEL_RIM = 1 << 4
FLAG_HOLOGRAM_SCAN = 1 << 5
FLAG_MASK = (
    FLAG_ENABLED
    | FLAG_UNLIT
    | FLAG_OUTLINE
    | FLAG_CEL
    | FLAG_FRESNEL_RIM
    | FLAG_HOLOGRAM_SCAN
)

PRESET_DEFAULT = 0
PRESET_CEL_NPR = 1
PRESET_CHROME = 2
PRESET_HOLOGRAM = 3
PRESET_MATTE_CLAY = 4
PRESET_GOLD_STATUE = 5
PRESET_SILHOUETTE = 6
PRESET_RIM_LIT = 7
PRESET_COUNT = 8

PRESET_NAMES = (
    "default",
    "cel_npr",
    "chrome",
    "hologram",
    "matte_clay",
    "gold_statue",
    "silhouette",
    "rim_lit",
)
PRESET_LABELS = (
    "Custom / Default",
    "Cel NPR",
    "Chrome",
    "Hologram",
    "Matte Clay",
    "Gold Statue",
    "Silhouette",
    "Rim Lit",
)
PRESET_NAME_TO_ID = {name: idx for idx, name in enumerate(PRESET_NAMES)}

UID_ALL_HEROES = 0
UID_REPLAY_BIT = 0x80000000
UID_MASTER_SENTINEL = 0xFFFFFFFF

# EditorAction 285 (actor_look_action) op codes carried in EditorEvent::value:
#   pose[0] = target uid (0 = All Heroes, Stage uid, Replay 0x80000000 | entity_index,
#             or 0xFFFFFFFF sentinel for master toggle / clear-all)
ACTION_ID = 285
OP_SET_ENABLED = 0
OP_SET_PRESET = 1
OP_SET_TINT = 2
OP_SET_EMISSIVE = 3
OP_SET_RIM = 4
OP_SET_SURFACE = 5
OP_SET_GRADE = 6
OP_SET_FLAGS = 7
OP_SET_SHADOW_TINT = 8
OP_RESET = 9
OP_COUNT = 10

HEADER_STRUCT = struct.Struct("<8s6I")
ROW_STRUCT = struct.Struct("<4I22f2I")
HEADER_BYTES = HEADER_STRUCT.size
ROW_BYTES = ROW_STRUCT.size
BLOCK_BYTES = HEADER_BYTES + MAX_SLOTS * ROW_BYTES

assert HEADER_BYTES == 32
assert ROW_BYTES == 112
assert BLOCK_BYTES == 7200
assert BLOCK_BYTES <= PAGE_TAIL_BYTES
assert OFFSET == 2367488

_M32 = 0xFFFFFFFF


def _number(value: Any, name: str, lo: float, hi: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{name} must be a finite number")
    val = float(value)
    if not lo <= val <= hi:
        raise ValueError(f"{name} must be between {lo:g} and {hi:g}")
    return val


def _uint32(value: Any, name: str, hi: int = _M32) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= hi:
        raise ValueError(f"{name} must be an integer between 0 and {hi}")
    return int(value)


def _rgb(value: Any, name: str) -> tuple[float, float, float]:
    if not isinstance(value, (tuple, list)) or len(value) != 3:
        raise ValueError(f"{name} must be an RGB triple")
    return (
        _number(value[0], f"{name}[0]", 0.0, 1.0),
        _number(value[1], f"{name}[1]", 0.0, 1.0),
        _number(value[2], f"{name}[2]", 0.0, 1.0),
    )


def _clamp_f(value: Any, lo: float, hi: float, default: float) -> float:
    if isinstance(value, bool):
        return default
    try:
        val = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(val):
        return default
    return max(lo, min(hi, val))


def _clamp_u32(value: Any, default: int = 0) -> int:
    if isinstance(value, bool):
        return default
    try:
        val = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(val) or val < 0.0 or val > float(_M32):
        return default
    return int(round(val)) & _M32


def _normalize_toon_bands(value: Any, default: int = 0) -> int:
    if isinstance(value, bool):
        return default
    try:
        val = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(val):
        return default
    n = int(round(val))
    if n <= 0:
        return 0
    if n == 1:
        return 2
    return min(6, max(2, n))


@dataclass(frozen=True)
class ActorLookOverride:
    """Per-actor (or All-Heroes uid=0) look shader override row (112 B on wire)."""

    uid: int = UID_ALL_HEROES
    flags: int = 0
    preset: int = PRESET_DEFAULT
    toon_bands: int = 0
    tint_rgb: tuple[float, float, float] = (1.0, 1.0, 1.0)
    tint_strength: float = 0.0
    emissive_rgb: tuple[float, float, float] = (1.0, 1.0, 1.0)
    emissive_strength: float = 0.0
    rim_rgb: tuple[float, float, float] = (0.4, 0.8, 1.0)
    rim_strength: float = 0.0
    rim_power: float = 3.0
    roughness_bias: float = 0.0
    metallic: float = 0.0
    outline_width: float = 0.0
    exposure: float = 0.0
    saturation: float = 1.0
    contrast: float = 1.0
    shadow_tint_rgb: tuple[float, float, float] = (0.18, 0.20, 0.32)

    @property
    def enabled(self) -> bool:
        return bool(self.flags & FLAG_ENABLED)

    @property
    def unlit(self) -> bool:
        return bool(self.flags & FLAG_UNLIT)

    @property
    def outline(self) -> bool:
        return bool(self.flags & FLAG_OUTLINE)

    @property
    def cel(self) -> bool:
        return bool(self.flags & FLAG_CEL)

    @property
    def fresnel_rim(self) -> bool:
        return bool(self.flags & FLAG_FRESNEL_RIM)

    @property
    def hologram_scan(self) -> bool:
        return bool(self.flags & FLAG_HOLOGRAM_SCAN)

    def validate(self) -> "ActorLookOverride":
        _uint32(self.uid, "Actor look uid")
        flags = _uint32(self.flags, "Actor look flags")
        if flags & ~FLAG_MASK:
            raise ValueError(f"Unknown actor look flags: 0x{flags:x}")
        _uint32(self.preset, "Actor look preset", PRESET_COUNT - 1)
        bands = _uint32(self.toon_bands, "Actor look toon_bands", 6)
        if bands != 0 and not 2 <= bands <= 6:
            raise ValueError("Actor look toon_bands must be 0 or between 2 and 6")
        _rgb(self.tint_rgb, "Actor look tint_rgb")
        _number(self.tint_strength, "Actor look tint_strength", 0.0, 1.0)
        _rgb(self.emissive_rgb, "Actor look emissive_rgb")
        _number(self.emissive_strength, "Actor look emissive_strength", 0.0, 4.0)
        _rgb(self.rim_rgb, "Actor look rim_rgb")
        _number(self.rim_strength, "Actor look rim_strength", 0.0, 3.0)
        _number(self.rim_power, "Actor look rim_power", 1.0, 8.0)
        _number(self.roughness_bias, "Actor look roughness_bias", -1.0, 1.0)
        _number(self.metallic, "Actor look metallic", 0.0, 1.0)
        _number(self.outline_width, "Actor look outline_width", 0.0, 3.0)
        _number(self.exposure, "Actor look exposure", -2.0, 2.0)
        _number(self.saturation, "Actor look saturation", 0.0, 2.0)
        _number(self.contrast, "Actor look contrast", 0.5, 2.0)
        _rgb(self.shadow_tint_rgb, "Actor look shadow_tint_rgb")
        return self

    def to_dict(self) -> dict[str, Any]:
        """Serialize non-default fields plus uid for project persistence."""
        self.validate()
        d = _DEFAULT_OVERRIDE
        out: dict[str, Any] = {"uid": int(self.uid)}
        if self.flags != d.flags:
            out["flags"] = int(self.flags)
        if self.preset != d.preset:
            out["preset"] = PRESET_NAMES[self.preset]
        if self.toon_bands != d.toon_bands:
            out["toon_bands"] = int(self.toon_bands)
        for name in ("tint_rgb", "emissive_rgb", "rim_rgb", "shadow_tint_rgb"):
            cur = getattr(self, name)
            ref = getattr(d, name)
            if any(not math.isclose(cur[i], ref[i], rel_tol=0.0, abs_tol=1e-6) for i in range(3)):
                out[name] = [round(float(c), 4) + 0.0 for c in cur]
        for name in (
            "tint_strength",
            "emissive_strength",
            "rim_strength",
            "rim_power",
            "roughness_bias",
            "metallic",
            "outline_width",
            "exposure",
            "saturation",
            "contrast",
        ):
            val = float(getattr(self, name))
            ref = float(getattr(d, name))
            if not math.isclose(val, ref, rel_tol=0.0, abs_tol=1e-6):
                out[name] = round(val, 4) + 0.0
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "ActorLookOverride":
        if isinstance(raw, ActorLookOverride):
            return raw.validate()
        if not isinstance(raw, Mapping):
            raise ValueError("Each actor look override must be an object")
        allowed = frozenset((
            "uid", "flags", "preset", "toon_bands",
            "tint_rgb", "tint_strength",
            "emissive_rgb", "emissive_strength",
            "rim_rgb", "rim_strength", "rim_power",
            "roughness_bias", "metallic", "outline_width",
            "exposure", "saturation", "contrast",
            "shadow_tint_rgb",
        ))
        unknown = set(raw) - allowed
        if unknown:
            raise ValueError("Unknown actor look field: " + sorted(unknown)[0])
        kwargs: dict[str, Any] = {}
        if "uid" in raw:
            kwargs["uid"] = _uint32(raw["uid"], "Actor look uid")
        if "flags" in raw:
            kwargs["flags"] = _uint32(raw["flags"], "Actor look flags")
        if "preset" in raw:
            p = raw["preset"]
            if isinstance(p, str):
                key = p.strip().lower()
                if key not in PRESET_NAME_TO_ID:
                    raise ValueError(f"Unknown actor look preset: {p!r}")
                kwargs["preset"] = PRESET_NAME_TO_ID[key]
            else:
                kwargs["preset"] = _uint32(p, "Actor look preset", PRESET_COUNT - 1)
        if "toon_bands" in raw:
            kwargs["toon_bands"] = _uint32(raw["toon_bands"], "Actor look toon_bands", 6)
        for name in ("tint_rgb", "emissive_rgb", "rim_rgb", "shadow_tint_rgb"):
            if name in raw:
                kwargs[name] = _rgb(raw[name], f"Actor look {name}")
        for name in (
            "tint_strength",
            "emissive_strength",
            "rim_strength",
            "rim_power",
            "roughness_bias",
            "metallic",
            "outline_width",
            "exposure",
            "saturation",
            "contrast",
        ):
            if name in raw:
                v = raw[name]
                kwargs[name] = float(v) if type(v) is int else v
        return cls(**kwargs).validate()


_DEFAULT_OVERRIDE = ActorLookOverride()


PRESETS: dict[int, ActorLookOverride] = {
    PRESET_DEFAULT: _DEFAULT_OVERRIDE,
    PRESET_CEL_NPR: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED | FLAG_CEL | FLAG_OUTLINE | FLAG_FRESNEL_RIM,
        preset=PRESET_CEL_NPR,
        toon_bands=3,
        tint_rgb=(1.00, 0.98, 0.95),
        tint_strength=0.08,
        emissive_rgb=(1.0, 1.0, 1.0),
        emissive_strength=0.0,
        rim_rgb=(1.00, 0.92, 0.72),
        rim_strength=0.65,
        rim_power=3.5,
        roughness_bias=0.15,
        metallic=0.0,
        outline_width=2.0,
        exposure=0.12,
        saturation=1.28,
        contrast=1.15,
        shadow_tint_rgb=(0.14, 0.16, 0.34),
    ),
    PRESET_CHROME: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED | FLAG_FRESNEL_RIM,
        preset=PRESET_CHROME,
        toon_bands=0,
        tint_rgb=(0.86, 0.90, 0.96),
        tint_strength=0.72,
        emissive_rgb=(1.0, 1.0, 1.0),
        emissive_strength=0.0,
        rim_rgb=(0.85, 0.93, 1.00),
        rim_strength=0.85,
        rim_power=2.8,
        roughness_bias=-0.85,
        metallic=0.98,
        outline_width=0.0,
        exposure=0.15,
        saturation=0.18,
        contrast=1.25,
        shadow_tint_rgb=(0.12, 0.15, 0.22),
    ),
    PRESET_HOLOGRAM: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED | FLAG_FRESNEL_RIM | FLAG_HOLOGRAM_SCAN,
        preset=PRESET_HOLOGRAM,
        toon_bands=0,
        tint_rgb=(0.12, 0.82, 1.00),
        tint_strength=0.85,
        emissive_rgb=(0.10, 0.88, 1.00),
        emissive_strength=0.65,
        rim_rgb=(0.35, 0.96, 1.00),
        rim_strength=2.10,
        rim_power=2.2,
        roughness_bias=-0.25,
        metallic=0.15,
        outline_width=0.0,
        exposure=0.20,
        saturation=1.30,
        contrast=1.10,
        shadow_tint_rgb=(0.04, 0.22, 0.36),
    ),
    PRESET_MATTE_CLAY: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED,
        preset=PRESET_MATTE_CLAY,
        toon_bands=0,
        tint_rgb=(0.82, 0.75, 0.68),
        tint_strength=0.82,
        emissive_rgb=(1.0, 1.0, 1.0),
        emissive_strength=0.0,
        rim_rgb=(0.95, 0.88, 0.80),
        rim_strength=0.0,
        rim_power=3.0,
        roughness_bias=0.95,
        metallic=0.0,
        outline_width=0.0,
        exposure=0.05,
        saturation=0.22,
        contrast=0.92,
        shadow_tint_rgb=(0.26, 0.21, 0.18),
    ),
    PRESET_GOLD_STATUE: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED | FLAG_FRESNEL_RIM,
        preset=PRESET_GOLD_STATUE,
        toon_bands=0,
        tint_rgb=(1.00, 0.78, 0.28),
        tint_strength=0.88,
        emissive_rgb=(1.00, 0.74, 0.20),
        emissive_strength=0.06,
        rim_rgb=(1.00, 0.88, 0.48),
        rim_strength=0.75,
        rim_power=3.2,
        roughness_bias=-0.58,
        metallic=0.95,
        outline_width=0.0,
        exposure=0.18,
        saturation=1.22,
        contrast=1.20,
        shadow_tint_rgb=(0.28, 0.18, 0.05),
    ),
    PRESET_SILHOUETTE: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED | FLAG_UNLIT | FLAG_OUTLINE | FLAG_FRESNEL_RIM,
        preset=PRESET_SILHOUETTE,
        toon_bands=0,
        tint_rgb=(0.06, 0.07, 0.10),
        tint_strength=0.96,
        emissive_rgb=(0.04, 0.05, 0.08),
        emissive_strength=0.0,
        rim_rgb=(0.95, 0.32, 0.38),
        rim_strength=1.35,
        rim_power=3.6,
        roughness_bias=0.50,
        metallic=0.0,
        outline_width=1.5,
        exposure=-1.60,
        saturation=0.10,
        contrast=1.40,
        shadow_tint_rgb=(0.03, 0.03, 0.05),
    ),
    PRESET_RIM_LIT: ActorLookOverride(
        uid=UID_ALL_HEROES,
        flags=FLAG_ENABLED | FLAG_FRESNEL_RIM,
        preset=PRESET_RIM_LIT,
        toon_bands=0,
        tint_rgb=(1.0, 1.0, 1.0),
        tint_strength=0.0,
        emissive_rgb=(1.0, 1.0, 1.0),
        emissive_strength=0.0,
        rim_rgb=(0.35, 0.85, 1.00),
        rim_strength=1.85,
        rim_power=2.6,
        roughness_bias=-0.10,
        metallic=0.0,
        outline_width=0.0,
        exposure=0.06,
        saturation=1.08,
        contrast=1.08,
        shadow_tint_rgb=(0.18, 0.20, 0.32),
    ),
}


def preset_override(preset_id: int | str, uid: int = UID_ALL_HEROES) -> ActorLookOverride:
    """Return a built-in actor look preset bound to ``uid`` (matches C++ preset_row)."""
    uid_u32 = _uint32(uid, "Actor look uid")
    if isinstance(preset_id, str):
        key = preset_id.strip().lower()
        if key not in PRESET_NAME_TO_ID:
            raise ValueError(f"Unknown actor look preset: {preset_id!r}")
        pid = PRESET_NAME_TO_ID[key]
    else:
        pid = _uint32(preset_id, "Actor look preset", PRESET_COUNT - 1)
    return replace(PRESETS[pid], uid=uid_u32).validate()


@dataclass(frozen=True)
class ActorLookConfig:
    """Collection of up to 64 per-actor look overrides packed into DLYMAT01."""

    overrides: tuple[ActorLookOverride, ...] = ()
    enabled: bool = True
    sequence: int = 0

    def validate(self) -> "ActorLookConfig":
        if type(self.enabled) is not bool:
            raise ValueError("Actor look enabled must be true or false")
        _uint32(self.sequence, "Actor look sequence")
        if not isinstance(self.overrides, tuple) or len(self.overrides) > MAX_SLOTS:
            raise ValueError(f"Actor look holds at most {MAX_SLOTS} overrides")
        seen: set[int] = set()
        for row in self.overrides:
            if not isinstance(row, ActorLookOverride):
                raise ValueError("Each actor look entry must be an ActorLookOverride")
            row.validate()
            if row.uid in seen:
                raise ValueError(f"Duplicate actor look uid: {row.uid}")
            seen.add(row.uid)
        return self

    @property
    def active(self) -> bool:
        return self.enabled and any(row.enabled for row in self.overrides)

    @property
    def is_default(self) -> bool:
        return self.enabled and len(self.overrides) == 0

    def find(self, uid: int) -> ActorLookOverride | None:
        target = int(uid) & _M32
        for row in self.overrides:
            if row.uid == target:
                return row
        return None

    def to_dict(self) -> dict[str, Any]:
        """Serialize non-default actor look settings for project persistence."""
        self.validate()
        out: dict[str, Any] = {}
        if not self.enabled:
            out["enabled"] = False
        if self.overrides:
            out["overrides"] = [row.to_dict() for row in self.overrides]
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "ActorLookConfig":
        if raw is None:
            return ACTOR_LOOK_DEFAULT
        if isinstance(raw, ActorLookConfig):
            return raw.validate()
        if not isinstance(raw, Mapping):
            raise ValueError("Actor look settings must be an object")
        allowed = frozenset(("enabled", "overrides"))
        unknown = set(raw) - allowed
        if unknown:
            raise ValueError("Unknown actor look setting: " + sorted(unknown)[0])
        enabled = raw.get("enabled", True)
        if type(enabled) is not bool:
            raise ValueError("Actor look enabled must be true or false")
        raw_rows = raw.get("overrides", ())
        if not isinstance(raw_rows, (list, tuple)) or len(raw_rows) > MAX_SLOTS:
            raise ValueError(f"Actor look overrides must be a list of at most {MAX_SLOTS} items")
        overrides = tuple(ActorLookOverride.from_dict(item) for item in raw_rows)
        return cls(overrides=overrides, enabled=enabled).validate()


ACTOR_LOOK_DEFAULT = ActorLookConfig()


def pack(sequence: int, config: ActorLookConfig) -> bytes:
    """Pack an ActorLookConfig into the exact 7,200-byte DLYMAT01 wire block."""
    if not isinstance(config, ActorLookConfig):
        raise ValueError("config must be an ActorLookConfig")
    config.validate()
    seq = _uint32(sequence, "DLYMAT01 sequence") & ~1
    hdr_flags = 0 if config.enabled else HEADER_FLAG_MUTED

    buf = bytearray(BLOCK_BYTES)
    HEADER_STRUCT.pack_into(
        buf, 0,
        MAGIC,
        seq,
        ABI,
        len(config.overrides),
        hdr_flags,
        0, 0,
    )
    pos = HEADER_BYTES
    for row in config.overrides:
        ROW_STRUCT.pack_into(
            buf, pos,
            row.uid,
            row.flags & FLAG_MASK,
            row.preset,
            row.toon_bands,
            float(row.tint_rgb[0]), float(row.tint_rgb[1]), float(row.tint_rgb[2]),
            float(row.tint_strength),
            float(row.emissive_rgb[0]), float(row.emissive_rgb[1]), float(row.emissive_rgb[2]),
            float(row.emissive_strength),
            float(row.rim_rgb[0]), float(row.rim_rgb[1]), float(row.rim_rgb[2]),
            float(row.rim_strength),
            float(row.rim_power),
            float(row.roughness_bias),
            float(row.metallic),
            float(row.outline_width),
            float(row.exposure),
            float(row.saturation),
            float(row.contrast),
            float(row.shadow_tint_rgb[0]),
            float(row.shadow_tint_rgb[1]),
            float(row.shadow_tint_rgb[2]),
            0, 0,
        )
        pos += ROW_BYTES
    return bytes(buf)


def unpack(raw: bytes | bytearray | memoryview) -> ActorLookConfig:
    """Unpack and validate a 7,200-byte DLYMAT01 wire block."""
    if len(raw) < BLOCK_BYTES:
        raise ValueError("DLYMAT01 wire block is truncated")
    magic, seq, abi, count, hdr_flags, r0, r1 = HEADER_STRUCT.unpack_from(raw, 0)
    if (
        magic != MAGIC
        or abi != ABI
        or (seq & 1)
        or count > MAX_SLOTS
        or (hdr_flags & ~HEADER_FLAG_MASK)
        or r0
        or r1
    ):
        raise ValueError("Invalid DLYMAT01 header")

    overrides: list[ActorLookOverride] = []
    pos = HEADER_BYTES
    for _ in range(count):
        vals = ROW_STRUCT.unpack_from(raw, pos)
        pos += ROW_BYTES
        uid, flags, preset, toon_bands = vals[:4]
        floats = vals[4:26]
        res0, res1 = vals[26], vals[27]
        if res0 or res1:
            raise ValueError("Non-zero reserved field in DLYMAT01 row")
        if not all(math.isfinite(f) for f in floats):
            raise ValueError("Non-finite float in DLYMAT01 row")
        overrides.append(
            ActorLookOverride(
                uid=uid,
                flags=flags,
                preset=preset,
                toon_bands=toon_bands,
                tint_rgb=(floats[0], floats[1], floats[2]),
                tint_strength=floats[3],
                emissive_rgb=(floats[4], floats[5], floats[6]),
                emissive_strength=floats[7],
                rim_rgb=(floats[8], floats[9], floats[10]),
                rim_strength=floats[11],
                rim_power=floats[12],
                roughness_bias=floats[13],
                metallic=floats[14],
                outline_width=floats[15],
                exposure=floats[16],
                saturation=floats[17],
                contrast=floats[18],
                shadow_tint_rgb=(floats[19], floats[20], floats[21]),
            ).validate()
        )
    return ActorLookConfig(
        overrides=tuple(overrides),
        enabled=not bool(hdr_flags & HEADER_FLAG_MUTED),
        sequence=seq,
    ).validate()


def _upsert_override(config: ActorLookConfig, updated: ActorLookOverride) -> ActorLookConfig:
    items = list(config.overrides)
    for idx, existing in enumerate(items):
        if existing.uid == updated.uid:
            items[idx] = updated
            return replace(config, overrides=tuple(items)).validate()
    if len(items) >= MAX_SLOTS:
        raise ValueError(f"Actor look already has the maximum of {MAX_SLOTS} overrides")
    items.append(updated)
    return replace(config, overrides=tuple(items)).validate()


def _remove_override(config: ActorLookConfig, uid: int) -> ActorLookConfig:
    items = tuple(row for row in config.overrides if row.uid != uid)
    return replace(config, overrides=items).validate()


def apply_action(
    config: ActorLookConfig,
    value: int | float,
    pose: Sequence[float] = (),
) -> ActorLookConfig:
    """Apply an EditorAction 285 (actor_look_action) payload onto ``config``."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError("Invalid actor look action op")
    op = int(round(value))
    if not 0 <= op < OP_COUNT:
        raise ValueError(f"Unknown actor look action op: {op}")

    p = list(pose) + [0.0] * max(0, 7 - len(pose))
    uid = _clamp_u32(p[0], UID_ALL_HEROES)

    if op == OP_RESET:
        clear_all = (uid == UID_MASTER_SENTINEL) or (_clamp_f(p[1], 0.0, 1.0, 0.0) >= 0.5)
        if clear_all:
            return replace(ACTOR_LOOK_DEFAULT, sequence=config.sequence).validate()
        return _remove_override(config, uid)

    if op == OP_SET_ENABLED:
        want_on = _clamp_f(p[1], 0.0, 1.0, 0.0) >= 0.5
        if uid == UID_MASTER_SENTINEL:
            return replace(config, enabled=want_on).validate()
        base = config.find(uid) or replace(_DEFAULT_OVERRIDE, uid=uid)
        new_flags = (base.flags | FLAG_ENABLED) if want_on else (base.flags & ~FLAG_ENABLED)
        return _upsert_override(config, replace(base, flags=new_flags).validate())

    if op == OP_SET_PRESET:
        if uid == UID_MASTER_SENTINEL:
            uid = UID_ALL_HEROES
        pid = int(round(_clamp_f(p[1], 0.0, float(PRESET_COUNT - 1), 0.0)))
        return _upsert_override(config, preset_override(pid, uid))

    if uid == UID_MASTER_SENTINEL:
        uid = UID_ALL_HEROES
    cur = config.find(uid) or replace(_DEFAULT_OVERRIDE, uid=uid)

    if op == OP_SET_TINT:
        rgb = (
            _clamp_f(p[1], 0.0, 1.0, cur.tint_rgb[0]),
            _clamp_f(p[2], 0.0, 1.0, cur.tint_rgb[1]),
            _clamp_f(p[3], 0.0, 1.0, cur.tint_rgb[2]),
        )
        strength = _clamp_f(p[4], 0.0, 1.0, cur.tint_strength)
        updated = replace(
            cur,
            flags=cur.flags | FLAG_ENABLED,
            tint_rgb=rgb,
            tint_strength=strength,
        ).validate()
        return _upsert_override(config, updated)

    if op == OP_SET_EMISSIVE:
        rgb = (
            _clamp_f(p[1], 0.0, 1.0, cur.emissive_rgb[0]),
            _clamp_f(p[2], 0.0, 1.0, cur.emissive_rgb[1]),
            _clamp_f(p[3], 0.0, 1.0, cur.emissive_rgb[2]),
        )
        strength = _clamp_f(p[4], 0.0, 4.0, cur.emissive_strength)
        updated = replace(
            cur,
            flags=cur.flags | FLAG_ENABLED,
            emissive_rgb=rgb,
            emissive_strength=strength,
        ).validate()
        return _upsert_override(config, updated)

    if op == OP_SET_RIM:
        rgb = (
            _clamp_f(p[1], 0.0, 1.0, cur.rim_rgb[0]),
            _clamp_f(p[2], 0.0, 1.0, cur.rim_rgb[1]),
            _clamp_f(p[3], 0.0, 1.0, cur.rim_rgb[2]),
        )
        strength = _clamp_f(p[4], 0.0, 3.0, cur.rim_strength)
        power = _clamp_f(p[5], 1.0, 8.0, cur.rim_power)
        flags = (cur.flags | FLAG_ENABLED | FLAG_FRESNEL_RIM) if strength > 1e-4 else (
            (cur.flags | FLAG_ENABLED) & ~FLAG_FRESNEL_RIM
        )
        updated = replace(
            cur,
            flags=flags,
            rim_rgb=rgb,
            rim_strength=strength,
            rim_power=power,
        ).validate()
        return _upsert_override(config, updated)

    if op == OP_SET_SURFACE:
        rough = _clamp_f(p[1], -1.0, 1.0, cur.roughness_bias)
        metal = _clamp_f(p[2], 0.0, 1.0, cur.metallic)
        outline = _clamp_f(p[3], 0.0, 3.0, cur.outline_width)
        bands = _normalize_toon_bands(p[4], cur.toon_bands)
        flags = cur.flags | FLAG_ENABLED
        flags = (flags | FLAG_OUTLINE) if outline > 1e-3 else (flags & ~FLAG_OUTLINE)
        flags = (flags | FLAG_CEL) if bands >= 2 else (flags & ~FLAG_CEL)
        updated = replace(
            cur,
            flags=flags,
            roughness_bias=rough,
            metallic=metal,
            outline_width=outline,
            toon_bands=bands,
        ).validate()
        return _upsert_override(config, updated)

    if op == OP_SET_GRADE:
        exp = _clamp_f(p[1], -2.0, 2.0, cur.exposure)
        sat = _clamp_f(p[2], 0.0, 2.0, cur.saturation)
        con = _clamp_f(p[3], 0.5, 2.0, cur.contrast)
        updated = replace(
            cur,
            flags=cur.flags | FLAG_ENABLED,
            exposure=exp,
            saturation=sat,
            contrast=con,
        ).validate()
        return _upsert_override(config, updated)

    if op == OP_SET_FLAGS:
        raw_flags = _clamp_u32(p[1], cur.flags) & FLAG_MASK
        updated = replace(cur, flags=raw_flags).validate()
        return _upsert_override(config, updated)

    if op == OP_SET_SHADOW_TINT:
        rgb = (
            _clamp_f(p[1], 0.0, 1.0, cur.shadow_tint_rgb[0]),
            _clamp_f(p[2], 0.0, 1.0, cur.shadow_tint_rgb[1]),
            _clamp_f(p[3], 0.0, 1.0, cur.shadow_tint_rgb[2]),
        )
        updated = replace(
            cur,
            flags=cur.flags | FLAG_ENABLED,
            shadow_tint_rgb=rgb,
        ).validate()
        return _upsert_override(config, updated)

    raise ValueError(f"Unhandled actor look action op: {op}")
