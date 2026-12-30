"""Unified Physical Camera Shake & Timeline Knocks wire codec (DLYPSHK1).

Mirrors ``native/include/dolly_phys_shake_wire.hpp`` byte-for-byte:
- Config block ``DLYPSHK1``: 512 B at shared-memory offset 2,327,808 (seqlock at +8).
- Up to 16 discrete timeline ``Knock`` impulses (``Rattle``, ``Push``, ``Jolt``).
- JSON schema helpers for ``.dolly.json`` v34 omit default fields for backward compatibility.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any, Mapping, Sequence

OFFSET = 2327808
ABI = 1
MAGIC = b"DLYPSHK1"
MAX_KNOCKS = 16

FLAG_ENABLED = 1 << 0
FLAG_MATCH_FOV = 1 << 1
FLAG_PHYSICAL_MODE = 1 << 2
FLAGS_VALID = FLAG_ENABLED | FLAG_MATCH_FOV | FLAG_PHYSICAL_MODE

APPLY_PATHS = 1 << 0
APPLY_FREECAM = 1 << 1
APPLY_SPECTATING = 1 << 2
APPLY_PREVIEW = 1 << 3
APPLY_ALL = APPLY_PATHS | APPLY_FREECAM | APPLY_SPECTATING | APPLY_PREVIEW

KNOCK_KINDS = ("rattle", "push", "jolt")
KNOCK_LABELS = {"rattle": "Rattle", "push": "Push", "jolt": "Jolt"}

# EditorAction 280 (set_physical_shake) op codes:
OP_SET_PARAMS = 0
OP_SET_FLAGS = 1
OP_APPLY_RECIPE = 2
OP_ADD_KNOCK = 3
OP_DELETE_KNOCK = 4
OP_CLEAR_KNOCKS = 5

HEADER_STRUCT = struct.Struct("<8s4I8f4I")
KNOCK_STRUCT = struct.Struct("<3f2I")
PAD_BYTES = 120
WIRE_BYTES = HEADER_STRUCT.size + MAX_KNOCKS * KNOCK_STRUCT.size + PAD_BYTES

assert HEADER_STRUCT.size == 72
assert KNOCK_STRUCT.size == 20
assert WIRE_BYTES == 512

_M32 = 0xFFFFFFFF


def _number(value: Any, name: str, low: float, high: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{name} must be a finite number")
    val = float(value)
    if not low <= val <= high:
        raise ValueError(f"{name} must be between {low:g} and {high:g}")
    return val


def _integer(value: Any, name: str, low: int, high: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise ValueError(f"{name} must be a whole number between {low} and {high}")
    return int(value)


def _clamp(value: Any, low: float, high: float, default: float) -> float:
    if isinstance(value, bool):
        return default
    try:
        val = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(val):
        return default
    return max(low, min(high, val))


@dataclass(frozen=True)
class Knock:
    """One discrete timeline impact impulse (Rattle, Push, or Jolt)."""

    time: float = 0.0
    strength: float = 1.0
    duration: float = 0.45
    kind: str = "rattle"
    seed: int = 1

    def validate(self) -> "Knock":
        _number(self.time, "Knock time", 0.0, 36000.0)
        _number(self.strength, "Knock strength", 0.0, 3.0)
        _number(self.duration, "Knock duration", 0.05, 10.0)
        if self.kind not in KNOCK_KINDS:
            raise ValueError("Choose a knock kind (rattle, push, or jolt)")
        _integer(self.seed, "Knock seed", 1, 9999)
        return self

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        return {
            "time": round(float(self.time), 4) + 0.0,
            "strength": round(float(self.strength), 4) + 0.0,
            "duration": round(float(self.duration), 4) + 0.0,
            "kind": self.kind,
            "seed": int(self.seed),
        }

    @classmethod
    def from_dict(cls, raw: Any) -> "Knock":
        if isinstance(raw, Knock):
            return raw.validate()
        if not isinstance(raw, Mapping):
            raise ValueError("Each knock must be an object")
        allowed = frozenset(("time", "strength", "duration", "kind", "seed"))
        unknown = set(raw) - allowed
        if unknown:
            raise ValueError("Unknown knock field: " + sorted(unknown)[0])
        kind = raw.get("kind", "rattle")
        if isinstance(kind, int) and not isinstance(kind, bool) and 0 <= kind < len(KNOCK_KINDS):
            kind = KNOCK_KINDS[kind]
        return cls(
            time=float(raw.get("time", 0.0)) if type(raw.get("time", 0.0)) is int else raw.get("time", 0.0),
            strength=float(raw.get("strength", 1.0)) if type(raw.get("strength", 1.0)) is int else raw.get("strength", 1.0),
            duration=float(raw.get("duration", 0.45)) if type(raw.get("duration", 0.45)) is int else raw.get("duration", 0.45),
            kind=kind,
            seed=raw.get("seed", 1),
        ).validate()


@dataclass(frozen=True)
class PhysicalShakeConfig:
    """Unified physical camera rig shake + timeline knocks configuration."""

    enabled: bool = False
    match_fov: bool = True
    physical_mode: bool = False
    apply_mask: int = APPLY_ALL
    amount: float = 0.0
    sway: float = 0.6
    hands: float = 0.5
    breathing: float = 0.35
    steps: float = 0.0
    roll: float = 0.35
    weight_kg: float = 2.5
    momentum: float = 0.25
    seed: int = 1
    knocks: tuple[Knock, ...] = ()
    sequence: int = 0

    def validate(self) -> "PhysicalShakeConfig":
        for attr in ("enabled", "match_fov", "physical_mode"):
            if type(getattr(self, attr)) is not bool:
                raise ValueError(f"Physical shake {attr} must be true or false")
        _integer(self.apply_mask, "Physical shake apply_mask", 0, APPLY_ALL)
        _number(self.amount, "Physical shake amount", 0.0, 3.0)
        _number(self.sway, "Physical shake sway", 0.0, 3.0)
        _number(self.hands, "Physical shake hands", 0.0, 3.0)
        _number(self.breathing, "Physical shake breathing", 0.0, 3.0)
        _number(self.steps, "Physical shake steps", 0.0, 3.0)
        _number(self.roll, "Physical shake roll", 0.0, 3.0)
        _number(self.weight_kg, "Physical shake weight_kg", 0.2, 25.0)
        _number(self.momentum, "Physical shake momentum", 0.0, 2.0)
        _integer(self.seed, "Physical shake seed", 1, 9999)
        _integer(self.sequence, "Physical shake sequence", 0, _M32)
        if not isinstance(self.knocks, tuple) or len(self.knocks) > MAX_KNOCKS:
            raise ValueError(f"Physical shake holds at most {MAX_KNOCKS} knocks")
        for knock in self.knocks:
            if not isinstance(knock, Knock):
                raise ValueError("Each physical shake knock must be a Knock")
            knock.validate()
        return self

    @property
    def active(self) -> bool:
        """Whether physical shake or any timeline knock produces non-zero motion."""
        return self.enabled and (
            self.amount > 1e-6
            or self.momentum > 1e-6
            or self.steps > 1e-6
            or len(self.knocks) > 0
        )

    @property
    def is_default(self) -> bool:
        """Whether all persisted authoring fields match defaults."""
        return self.to_dict() == {}

    def to_dict(self) -> dict[str, Any]:
        """Serialize non-default fields for .dolly.json v34."""
        self.validate()
        d = PHYSICAL_SHAKE_DEFAULT
        out: dict[str, Any] = {}
        for attr in ("enabled", "match_fov", "physical_mode"):
            if getattr(self, attr) != getattr(d, attr):
                out[attr] = getattr(self, attr)
        if self.apply_mask != d.apply_mask:
            out["apply_mask"] = self.apply_mask
        if self.seed != d.seed:
            out["seed"] = self.seed
        for name in (
            "amount", "sway", "hands", "breathing",
            "steps", "roll", "weight_kg", "momentum",
        ):
            val = float(getattr(self, name))
            if not math.isclose(val, float(getattr(d, name)), rel_tol=0.0, abs_tol=1e-6):
                out[name] = round(val, 4) + 0.0
        if self.knocks:
            out["knocks"] = [k.to_dict() for k in self.knocks]
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "PhysicalShakeConfig":
        """Parse and validate a .dolly.json v34 physical_shake dict."""
        if raw is None:
            return PHYSICAL_SHAKE_DEFAULT
        if isinstance(raw, PhysicalShakeConfig):
            return raw.validate()
        if not isinstance(raw, Mapping):
            raise ValueError("Physical shake settings must be an object")
        allowed = frozenset((
            "enabled", "match_fov", "physical_mode", "apply_mask",
            "amount", "sway", "hands", "breathing", "steps", "roll",
            "weight_kg", "momentum", "seed", "knocks",
        ))
        unknown = set(raw) - allowed
        if unknown:
            raise ValueError("Unknown physical shake setting: " + sorted(unknown)[0])
        kwargs: dict[str, Any] = {}
        for attr in ("enabled", "match_fov", "physical_mode"):
            if attr in raw:
                if type(raw[attr]) is not bool:
                    raise ValueError(f"Physical shake {attr} must be true or false")
                kwargs[attr] = raw[attr]
        for attr in ("apply_mask", "seed"):
            if attr in raw:
                kwargs[attr] = raw[attr]
        for name in (
            "amount", "sway", "hands", "breathing",
            "steps", "roll", "weight_kg", "momentum",
        ):
            if name in raw:
                v = raw[name]
                kwargs[name] = float(v) if type(v) is int else v
        if "knocks" in raw:
            raw_knocks = raw["knocks"]
            if not isinstance(raw_knocks, (list, tuple)) or len(raw_knocks) > MAX_KNOCKS:
                raise ValueError(f"Physical shake knocks must be a list of at most {MAX_KNOCKS} items")
            kwargs["knocks"] = tuple(Knock.from_dict(item) for item in raw_knocks)
        return cls(**kwargs).validate()


PHYSICAL_SHAKE_DEFAULT = PhysicalShakeConfig()

# Starting physical recipes corresponding to cinema Shake presets (0..4).
# Mirrored identically by dolly::cinema::physical_recipe(Shake) in C++.
PHYSICAL_RECIPES: dict[str, PhysicalShakeConfig] = {
    "off": PhysicalShakeConfig(
        enabled=False, match_fov=True, physical_mode=False, apply_mask=APPLY_ALL,
        amount=0.0, sway=0.6, hands=0.5, breathing=0.35, steps=0.0, roll=0.35,
        weight_kg=2.5, momentum=0.25, seed=1,
    ),
    "handheld": PhysicalShakeConfig(
        enabled=True, match_fov=True, physical_mode=True, apply_mask=APPLY_ALL,
        amount=1.0, sway=0.65, hands=0.55, breathing=0.35, steps=0.15, roll=0.35,
        weight_kg=2.5, momentum=0.30, seed=1,
    ),
    "breath": PhysicalShakeConfig(
        enabled=True, match_fov=True, physical_mode=True, apply_mask=APPLY_ALL,
        amount=0.8, sway=0.35, hands=0.12, breathing=1.10, steps=0.0, roll=0.18,
        weight_kg=4.5, momentum=0.15, seed=1,
    ),
    "walk": PhysicalShakeConfig(
        enabled=True, match_fov=True, physical_mode=True, apply_mask=APPLY_ALL,
        amount=0.9, sway=0.70, hands=0.45, breathing=0.40, steps=1.15, roll=0.65,
        weight_kg=2.2, momentum=0.45, seed=1,
    ),
    "impact": PhysicalShakeConfig(
        enabled=True, match_fov=True, physical_mode=True, apply_mask=APPLY_ALL,
        amount=1.6, sway=0.90, hands=1.35, breathing=0.25, steps=0.40, roll=1.10,
        weight_kg=1.2, momentum=0.85, seed=1,
    ),
}
_PRESET_ORDER = ("off", "handheld", "breath", "walk", "impact")


def physical_recipe(preset: str | int) -> PhysicalShakeConfig:
    """Return the starting physical shake recipe for a Shake preset name or id."""
    if isinstance(preset, int) and not isinstance(preset, bool):
        if 0 <= preset < len(_PRESET_ORDER):
            return PHYSICAL_RECIPES[_PRESET_ORDER[preset]]
        raise ValueError("Choose a valid camera shake recipe preset")
    key = str(preset).strip().lower()
    if key not in PHYSICAL_RECIPES:
        raise ValueError(f"Unknown camera shake recipe preset: {preset!r}")
    return PHYSICAL_RECIPES[key]


def pack(config: PhysicalShakeConfig, *, sequence: int | None = None) -> bytes:
    """Pack a PhysicalShakeConfig into the exact 512-byte DLYPSHK1 wire block."""
    config.validate()
    seq = config.sequence if sequence is None else _integer(sequence, "DLYPSHK1 sequence", 0, _M32)
    seq &= ~1
    flags = (
        (FLAG_ENABLED if config.enabled else 0)
        | (FLAG_MATCH_FOV if config.match_fov else 0)
        | (FLAG_PHYSICAL_MODE if config.physical_mode else 0)
    )
    buf = bytearray(WIRE_BYTES)
    HEADER_STRUCT.pack_into(
        buf, 0,
        MAGIC,
        seq,
        ABI,
        flags,
        config.apply_mask & APPLY_ALL,
        float(config.amount),
        float(config.sway),
        float(config.hands),
        float(config.breathing),
        float(config.steps),
        float(config.roll),
        float(config.weight_kg),
        float(config.momentum),
        max(1, min(9999, int(config.seed))),
        len(config.knocks),
        0, 0,
    )
    offset = HEADER_STRUCT.size
    for knock in config.knocks:
        KNOCK_STRUCT.pack_into(
            buf, offset,
            float(knock.time),
            float(knock.strength),
            float(knock.duration),
            KNOCK_KINDS.index(knock.kind),
            max(1, min(9999, int(knock.seed))),
        )
        offset += KNOCK_STRUCT.size
    return bytes(buf)


def unpack(data: bytes) -> PhysicalShakeConfig:
    """Unpack and validate a 512-byte DLYPSHK1 wire block."""
    if len(data) < WIRE_BYTES:
        raise ValueError("DLYPSHK1 block is truncated")
    vals = HEADER_STRUCT.unpack_from(data, 0)
    magic, seq, abi, flags, apply_mask = vals[:5]
    amount, sway, hands, breathing, steps, roll, weight_kg, momentum = vals[5:13]
    seed, knock_count = vals[13], vals[14]
    if magic != MAGIC or abi != ABI or (seq & 1) or knock_count > MAX_KNOCKS:
        raise ValueError("Invalid DLYPSHK1 header or knock count")
    knocks: list[Knock] = []
    offset = HEADER_STRUCT.size
    for _ in range(knock_count):
        k_time, k_strength, k_dur, k_kind, k_seed = KNOCK_STRUCT.unpack_from(data, offset)
        if k_kind >= len(KNOCK_KINDS):
            raise ValueError(f"Invalid DLYPSHK1 knock kind: {k_kind}")
        knocks.append(Knock(
            time=float(k_time),
            strength=float(k_strength),
            duration=float(k_dur),
            kind=KNOCK_KINDS[k_kind],
            seed=max(1, min(9999, int(k_seed))),
        ).validate())
        offset += KNOCK_STRUCT.size
    return PhysicalShakeConfig(
        enabled=bool(flags & FLAG_ENABLED),
        match_fov=bool(flags & FLAG_MATCH_FOV),
        physical_mode=bool(flags & FLAG_PHYSICAL_MODE),
        apply_mask=apply_mask & APPLY_ALL,
        amount=float(amount),
        sway=float(sway),
        hands=float(hands),
        breathing=float(breathing),
        steps=float(steps),
        roll=float(roll),
        weight_kg=float(weight_kg),
        momentum=float(momentum),
        seed=max(1, min(9999, int(seed))),
        knocks=tuple(knocks),
        sequence=seq,
    ).validate()


def apply_editor_op(config: PhysicalShakeConfig, op: int, pose: Sequence[float]) -> PhysicalShakeConfig:
    """Apply an EditorAction 280 (set_physical_shake) payload onto config."""
    values = list(pose) + [0.0] * max(0, 7 - len(pose))
    if op == OP_SET_PARAMS:
        new_amount = _clamp(values[0], 0.0, 3.0, config.amount)
        new_weight = _clamp(values[1], 0.2, 25.0, config.weight_kg)
        new_momentum = _clamp(values[2], 0.0, 2.0, config.momentum)
        new_steps = _clamp(values[3], 0.0, 3.0, config.steps)
        new_enabled = (
            new_amount > 1e-6
            or new_momentum > 1e-6
            or new_steps > 1e-6
            or bool(config.knocks)
        )
        return replace(
            config,
            enabled=new_enabled,
            physical_mode=True,
            amount=new_amount,
            weight_kg=new_weight,
            momentum=new_momentum,
            steps=new_steps,
            sway=_clamp(values[4], 0.0, 3.0, config.sway),
            hands=_clamp(values[5], 0.0, 3.0, config.hands),
            breathing=_clamp(values[6], 0.0, 3.0, config.breathing),
        ).validate()
    if op == OP_SET_FLAGS:
        return replace(
            config,
            enabled=values[0] >= 0.5,
            match_fov=values[1] >= 0.5,
            physical_mode=True,
            roll=_clamp(values[2], 0.0, 3.0, config.roll),
            apply_mask=int(round(_clamp(values[3], 0.0, float(APPLY_ALL), float(config.apply_mask)))) & APPLY_ALL,
            seed=int(round(_clamp(values[4], 1.0, 9999.0, float(config.seed)))),
        ).validate()
    if op == OP_APPLY_RECIPE:
        preset_idx = int(round(_clamp(values[0], 0.0, float(len(_PRESET_ORDER) - 1), 0.0)))
        recipe = physical_recipe(preset_idx)
        return replace(
            recipe,
            seed=config.seed,
            apply_mask=config.apply_mask,
            knocks=config.knocks,
        ).validate()
    if op == OP_ADD_KNOCK:
        k_time = _clamp(values[0], 0.0, 36000.0, 0.0)
        k_kind_idx = int(round(_clamp(values[1], 0.0, float(len(KNOCK_KINDS) - 1), 0.0)))
        k_strength = _clamp(values[2], 0.0, 3.0, 1.0)
        k_duration = _clamp(values[3], 0.05, 10.0, 0.45)
        k_seed = int(round(_clamp(values[4], 1.0, 9999.0, 1.0)))
        new_knock = Knock(
            time=k_time,
            strength=k_strength,
            duration=k_duration,
            kind=KNOCK_KINDS[k_kind_idx],
            seed=k_seed,
        ).validate()
        items = list(config.knocks)
        # Replace an existing knock within 50 ms so repeated nudges edit in place.
        replaced = False
        for i, existing in enumerate(items):
            if abs(existing.time - new_knock.time) <= 0.05:
                items[i] = new_knock
                replaced = True
                break
        if not replaced:
            if len(items) >= MAX_KNOCKS:
                raise ValueError(f"Physical shake already has the maximum of {MAX_KNOCKS} knocks")
            items.append(new_knock)
        items.sort(key=lambda k: k.time)
        return replace(config, enabled=True, physical_mode=True, knocks=tuple(items)).validate()
    if op == OP_DELETE_KNOCK:
        if isinstance(values[0], bool) or not isinstance(values[0], (int, float)) or not math.isfinite(values[0]):
            return config
        idx = int(round(values[0]))
        items = list(config.knocks)
        if 0 <= idx < len(items):
            items.pop(idx)
        return replace(config, knocks=tuple(items)).validate()
    if op == OP_CLEAR_KNOCKS:
        return replace(config, knocks=()).validate()
    raise ValueError(f"Unknown physical shake op: {op}")
