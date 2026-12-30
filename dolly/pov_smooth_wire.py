"""Zero-Phase Lookahead POV Smoothing wire codec (DLYPOVS1) and sidecar codec (DLYPVS01).

Mirrors ``native/include/dolly_pov_smooth_wire.hpp`` byte-for-byte:
- Config block ``DLYPOVS1``: 128 B at shared-memory offset 2,328,320 (seqlock at +8).
- Curve sidecar ``DLYPVS01``: 32 B header + N x 16 B samples in
  ``Local\\DeadlockDollyNative_<token>.pov_smooth``.
- JSON schema helpers for ``.dolly.json`` v34 omit default fields for backward compatibility.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any, Mapping, Sequence

OFFSET = 2328320
ABI = 1
MAGIC = b"DLYPOVS1"
SIDECAR_MAGIC = b"DLYPVS01"
SIDECAR_ABI = 1
MAX_SIDECAR_SAMPLES = 131072

FLAG_ENABLED = 1 << 0
FLAG_LOOKAHEAD_READY = 1 << 1
FLAG_USE_SIDECAR = 1 << 2
FLAG_SHOT_LOCK = 1 << 3
FLAGS_VALID = FLAG_ENABLED | FLAG_LOOKAHEAD_READY | FLAG_USE_SIDECAR | FLAG_SHOT_LOCK

# EditorAction 279 (set_pov_smoothing) op codes:
OP_SET_CORE = 0
OP_SET_FINE = 1
OP_RESET = 2

WIRE_STRUCT = struct.Struct("<8s4I10f4I32s4I")
SIDECAR_HEADER = struct.Struct("<8s5If")
SIDECAR_SAMPLE = struct.Struct("<i3f")

assert WIRE_STRUCT.size == 128
assert SIDECAR_HEADER.size == 32
assert SIDECAR_SAMPLE.size == 16

WIRE_BYTES = WIRE_STRUCT.size
SIDECAR_HEADER_BYTES = SIDECAR_HEADER.size
SIDECAR_SAMPLE_BYTES = SIDECAR_SAMPLE.size
MAX_SIDECAR_BYTES = SIDECAR_HEADER_BYTES + MAX_SIDECAR_SAMPLES * SIDECAR_SAMPLE_BYTES

_M32 = 0xFFFFFFFF


def sidecar_mapping_name(token: str) -> str:
    """Return the Windows named shared-memory tag for the DLYPVS01 sidecar."""
    return f"Local\\DeadlockDollyNative_{token}.pov_smooth"


def _number(value: Any, name: str, low: float, high: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{name} must be a finite number")
    val = float(value)
    if not low <= val <= high:
        raise ValueError(f"{name} must be between {low:g} and {high:g}")
    return val


def _uint32(value: Any, name: str, high: int = _M32) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= high:
        raise ValueError(f"{name} must be an integer between 0 and {high}")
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
class PovSmoothConfig:
    """Configuration for D1-1 Zero-Phase Lookahead POV Smoothing."""

    enabled: bool = False
    lookahead_ready: bool = False
    use_sidecar: bool = False
    shot_lock: bool = True
    target_slot: int = 0
    amount: float = 0.0
    lookahead_ms: float = 120.0
    small_jitter: float = 0.5
    flick_guard: float = 0.5
    shot_strength: float = 0.8
    steps: float = 0.25
    landing: float = 0.25
    lean: float = 0.0
    limit_deg: float = 25.0
    tick_rate: float = 60.0
    sample_count: int = 0
    first_tick: int = 0
    last_tick: int = 0
    curve_generation: int = 0
    sidecar_token: str = ""
    sequence: int = 0

    def validate(self) -> "PovSmoothConfig":
        """Validate all wire ranges and token constraints."""
        for attr in ("enabled", "lookahead_ready", "use_sidecar", "shot_lock"):
            if type(getattr(self, attr)) is not bool:
                raise ValueError(f"POV smoothing {attr} must be true or false")
        _uint32(self.target_slot, "POV smoothing target_slot")
        _number(self.amount, "POV smoothing amount", 0.0, 1.0)
        _number(self.lookahead_ms, "POV smoothing lookahead_ms", 0.0, 600.0)
        _number(self.small_jitter, "POV smoothing small_jitter", 0.0, 1.0)
        _number(self.flick_guard, "POV smoothing flick_guard", 0.0, 1.0)
        _number(self.shot_strength, "POV smoothing shot_strength", 0.0, 1.0)
        _number(self.steps, "POV smoothing steps", 0.0, 1.0)
        _number(self.landing, "POV smoothing landing", 0.0, 1.0)
        _number(self.lean, "POV smoothing lean", 0.0, 1.0)
        _number(self.limit_deg, "POV smoothing limit_deg", 0.0, 180.0)
        _number(self.tick_rate, "POV smoothing tick_rate", 1.0, 512.0)
        _uint32(self.sample_count, "POV smoothing sample_count", MAX_SIDECAR_SAMPLES)
        _uint32(self.first_tick, "POV smoothing first_tick")
        _uint32(self.last_tick, "POV smoothing last_tick")
        _uint32(self.curve_generation, "POV smoothing curve_generation")
        _uint32(self.sequence, "POV smoothing sequence")
        if not isinstance(self.sidecar_token, str):
            raise ValueError("POV smoothing sidecar_token must be text")
        if "\x00" in self.sidecar_token or len(self.sidecar_token.encode("utf-8")) >= 32:
            raise ValueError("POV smoothing sidecar_token must be at most 31 UTF-8 bytes without NUL")
        return self

    @property
    def active(self) -> bool:
        """Whether POV smoothing modifies rendered eye angles."""
        return self.enabled and self.amount > 1e-4

    @property
    def is_default(self) -> bool:
        """Whether all persisted authoring fields match defaults."""
        return self.to_dict() == {}

    def to_dict(self) -> dict[str, Any]:
        """Serialize non-default authored settings for .dolly.json v34."""
        self.validate()
        d = POV_SMOOTH_DEFAULT
        out: dict[str, Any] = {}
        if self.enabled != d.enabled:
            out["enabled"] = self.enabled
        if self.shot_lock != d.shot_lock:
            out["shot_lock"] = self.shot_lock
        if self.target_slot != d.target_slot:
            out["target_slot"] = self.target_slot
        for name in (
            "amount", "lookahead_ms", "small_jitter", "flick_guard",
            "shot_strength", "steps", "landing", "lean", "limit_deg",
        ):
            val = float(getattr(self, name))
            if not math.isclose(val, float(getattr(d, name)), rel_tol=0.0, abs_tol=1e-6):
                out[name] = round(val, 4) + 0.0
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "PovSmoothConfig":
        """Parse and validate a .dolly.json v34 pov_smoothing dict."""
        if raw is None:
            return POV_SMOOTH_DEFAULT
        if not isinstance(raw, Mapping):
            raise ValueError("POV smoothing settings must be an object")
        allowed = frozenset((
            "enabled", "shot_lock", "target_slot", "amount", "lookahead_ms",
            "small_jitter", "flick_guard", "shot_strength", "steps",
            "landing", "lean", "limit_deg",
        ))
        unknown = set(raw) - allowed
        if unknown:
            raise ValueError("Unknown POV smoothing setting: " + sorted(unknown)[0])
        kwargs: dict[str, Any] = {}
        for name in ("enabled", "shot_lock"):
            if name in raw:
                if type(raw[name]) is not bool:
                    raise ValueError(f"POV smoothing {name} must be true or false")
                kwargs[name] = raw[name]
        if "target_slot" in raw:
            kwargs["target_slot"] = _uint32(raw["target_slot"], "POV smoothing target_slot")
        for name in (
            "amount", "lookahead_ms", "small_jitter", "flick_guard",
            "shot_strength", "steps", "landing", "lean", "limit_deg",
        ):
            if name in raw:
                v = raw[name]
                kwargs[name] = float(v) if type(v) is int else v
        return cls(**kwargs).validate()


POV_SMOOTH_DEFAULT = PovSmoothConfig()


def pack(config: PovSmoothConfig, *, sequence: int | None = None) -> bytes:
    """Pack a PovSmoothConfig into the exact 128-byte DLYPOVS1 wire block."""
    config.validate()
    seq = config.sequence if sequence is None else _uint32(sequence, "POV smoothing sequence")
    seq &= ~1
    flags = (
        (FLAG_ENABLED if config.enabled else 0)
        | (FLAG_LOOKAHEAD_READY if config.lookahead_ready else 0)
        | (FLAG_USE_SIDECAR if config.use_sidecar else 0)
        | (FLAG_SHOT_LOCK if config.shot_lock else 0)
    )
    token_bytes = config.sidecar_token.encode("utf-8")[:31].ljust(32, b"\x00")
    return WIRE_STRUCT.pack(
        MAGIC,
        seq,
        ABI,
        flags,
        config.target_slot,
        float(config.amount),
        float(config.lookahead_ms),
        float(config.small_jitter),
        float(config.flick_guard),
        float(config.shot_strength),
        float(config.steps),
        float(config.landing),
        float(config.lean),
        float(config.limit_deg),
        float(config.tick_rate),
        min(config.sample_count, MAX_SIDECAR_SAMPLES),
        config.first_tick,
        config.last_tick,
        config.curve_generation,
        token_bytes,
        0, 0, 0, 0,
    )


def unpack(data: bytes) -> PovSmoothConfig:
    """Unpack and validate a 128-byte DLYPOVS1 wire block."""
    if len(data) < WIRE_BYTES:
        raise ValueError("DLYPOVS1 block is truncated")
    vals = WIRE_STRUCT.unpack_from(data, 0)
    magic, seq, abi, flags, target_slot = vals[:5]
    (
        amount, lookahead_ms, small_jitter, flick_guard, shot_strength,
        steps, landing, lean, limit_deg, tick_rate,
    ) = vals[5:15]
    sample_count, first_tick, last_tick, curve_gen = vals[15:19]
    token_raw = vals[19]
    if magic != MAGIC or abi != ABI or (seq & 1):
        raise ValueError("Invalid DLYPOVS1 header or sequence")
    nul = token_raw.find(b"\x00")
    if nul < 0:
        raise ValueError("DLYPOVS1 sidecar_token is not NUL-terminated")
    token = token_raw[:nul].decode("utf-8")
    return PovSmoothConfig(
        enabled=bool(flags & FLAG_ENABLED),
        lookahead_ready=bool(flags & FLAG_LOOKAHEAD_READY),
        use_sidecar=bool(flags & FLAG_USE_SIDECAR),
        shot_lock=bool(flags & FLAG_SHOT_LOCK),
        target_slot=target_slot,
        amount=amount,
        lookahead_ms=lookahead_ms,
        small_jitter=small_jitter,
        flick_guard=flick_guard,
        shot_strength=shot_strength,
        steps=steps,
        landing=landing,
        lean=lean,
        limit_deg=limit_deg,
        tick_rate=tick_rate,
        sample_count=min(sample_count, MAX_SIDECAR_SAMPLES),
        first_tick=first_tick,
        last_tick=last_tick,
        curve_generation=curve_gen,
        sidecar_token=token,
        sequence=seq,
    ).validate()


def pack_sidecar(
    samples: Sequence[tuple[int, float, float, float]],
    *,
    sequence: int = 0,
    target_slot: int = 0,
    first_tick: int | None = None,
    tick_rate: float = 60.0,
) -> bytes:
    """Pack smoothed (tick, pitch, yaw, roll) samples into a DLYPVS01 sidecar payload."""
    _uint32(sequence, "DLYPVS01 sequence")
    _uint32(target_slot, "DLYPVS01 target_slot")
    _number(tick_rate, "DLYPVS01 tick_rate", 1.0, 512.0)
    count = min(len(samples), MAX_SIDECAR_SAMPLES)
    if first_tick is None:
        first_tick = max(0, int(samples[0][0])) if count > 0 else 0
    _uint32(first_tick, "DLYPVS01 first_tick")

    total = SIDECAR_HEADER_BYTES + count * SIDECAR_SAMPLE_BYTES
    buf = bytearray(total)
    SIDECAR_HEADER.pack_into(
        buf, 0,
        SIDECAR_MAGIC,
        int(sequence) & _M32,
        SIDECAR_ABI,
        target_slot,
        count,
        first_tick,
        float(tick_rate),
    )
    offset = SIDECAR_HEADER_BYTES
    for i in range(count):
        tick, pitch, yaw, roll = samples[i]
        SIDECAR_SAMPLE.pack_into(
            buf, offset,
            int(tick), float(pitch), float(yaw), float(roll),
        )
        offset += SIDECAR_SAMPLE_BYTES
    return bytes(buf)


def unpack_sidecar(data: bytes) -> dict[str, Any]:
    """Decode a DLYPVS01 sidecar payload into header metadata and sample tuples."""
    if len(data) < SIDECAR_HEADER_BYTES:
        raise ValueError("DLYPVS01 payload is truncated")
    magic, seq, abi, target_slot, count, first_tick, tick_rate = SIDECAR_HEADER.unpack_from(data, 0)
    if magic != SIDECAR_MAGIC or abi != SIDECAR_ABI or count > MAX_SIDECAR_SAMPLES:
        raise ValueError("Invalid DLYPVS01 sidecar header")
    if not math.isfinite(tick_rate) or not 1.0 <= tick_rate <= 512.0:
        raise ValueError("Invalid DLYPVS01 tick_rate")
    need = SIDECAR_HEADER_BYTES + count * SIDECAR_SAMPLE_BYTES
    if len(data) < need:
        raise ValueError("DLYPVS01 sample payload is truncated")
    samples: list[tuple[int, float, float, float]] = []
    offset = SIDECAR_HEADER_BYTES
    for _ in range(count):
        tick, pitch, yaw, roll = SIDECAR_SAMPLE.unpack_from(data, offset)
        samples.append((int(tick), float(pitch), float(yaw), float(roll)))
        offset += SIDECAR_SAMPLE_BYTES
    return {
        "sequence": seq,
        "target_slot": target_slot,
        "sample_count": count,
        "first_tick": first_tick,
        "tick_rate": float(tick_rate),
        "samples": samples,
    }


def apply_editor_op(config: PovSmoothConfig, op: int, pose: Sequence[float]) -> PovSmoothConfig:
    """Apply an EditorAction 279 (set_pov_smoothing) payload onto config."""
    values = list(pose) + [0.0] * max(0, 7 - len(pose))
    if op == OP_RESET:
        return POV_SMOOTH_DEFAULT
    if op == OP_SET_CORE:
        return replace(
            config,
            enabled=values[0] >= 0.5,
            amount=_clamp(values[1], 0.0, 1.0, config.amount),
            lookahead_ms=_clamp(values[2], 0.0, 600.0, config.lookahead_ms),
            shot_lock=values[3] >= 0.5,
            shot_strength=_clamp(values[4], 0.0, 1.0, config.shot_strength),
            limit_deg=_clamp(values[5], 0.0, 180.0, config.limit_deg),
        ).validate()
    if op == OP_SET_FINE:
        return replace(
            config,
            small_jitter=_clamp(values[0], 0.0, 1.0, config.small_jitter),
            flick_guard=_clamp(values[1], 0.0, 1.0, config.flick_guard),
            steps=_clamp(values[2], 0.0, 1.0, config.steps),
            landing=_clamp(values[3], 0.0, 1.0, config.landing),
            lean=_clamp(values[4], 0.0, 1.0, config.lean),
        ).validate()
    raise ValueError(f"Unknown POV smoothing op: {op}")
