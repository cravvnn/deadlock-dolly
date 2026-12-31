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

KEYFRAMES_WIRE_MAGIC = b"DLYODKF1"
KEYFRAMES_WIRE_ABI = 1
KEYFRAMES_WIRE_OFFSET = 2329216  # DLYDXR01 (2329088) + 128, strictly inside DLYCON01 tail
MAX_KEYFRAMES = 32
KEYFRAMES_HEADER_STRUCT = struct.Struct("<8s4I")
KEYFRAMES_ROW_STRUCT = struct.Struct("<5f2I")
KEYFRAMES_WIRE_BYTES = KEYFRAMES_HEADER_STRUCT.size + MAX_KEYFRAMES * KEYFRAMES_ROW_STRUCT.size
assert KEYFRAMES_WIRE_BYTES == 920
assert KEYFRAMES_WIRE_OFFSET + KEYFRAMES_WIRE_BYTES <= 2314240 + 16384

EASING_MODES = ("smooth", "linear", "ease_in", "ease_out", "hold")
EASING_LABELS = ("Smooth", "Linear", "Ease in", "Ease out", "Hold")
EASING_CODE = {name: idx for idx, name in enumerate(EASING_MODES)}
EASING_FROM_CODE = {idx: name for idx, name in enumerate(EASING_MODES)}
KEYFRAME_TIME_TOL = 0.04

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


def _norm_easing(value: Any) -> str:
    if isinstance(value, int) and not isinstance(value, bool):
        return EASING_FROM_CODE.get(value, "smooth")
    key = str(value or "smooth").strip().lower()
    return key if key in EASING_CODE else "smooth"


def _clamp_time(value: Any) -> float:
    try:
        f = float(value)
    except (TypeError, ValueError):
        return 0.0
    if not math.isfinite(f):
        return 0.0
    return max(0.0, min(86400.0, round(f, 4)))


def _ease_weight(u: float, easing: str) -> float:
    u = max(0.0, min(1.0, float(u)))
    if easing == "linear":
        return u
    if easing == "ease_in":
        return u * u * u
    if easing == "ease_out":
        inv = 1.0 - u
        return 1.0 - inv * inv * inv
    if easing == "hold":
        return 0.0
    # Default: smoothstep (C1 zero-slope start/end for cinematic focus pulls).
    return u * u * (3.0 - 2.0 * u)


@dataclass(frozen=True)
class OpticalDofKeyframe:
    """Single Optical DOF keyframe along the shot or Anim timeline."""

    time: float
    focus_distance: float = 320.0
    aperture_fstop: float = 2.8
    focal_length_mm: float = 50.0
    max_coc_px: float = 24.0
    easing: str = "smooth"

    def normalized(self) -> "OpticalDofKeyframe":
        return OpticalDofKeyframe(
            time=_clamp_time(self.time),
            focus_distance=_clamp_f(self.focus_distance, "focus_distance", 320.0),
            aperture_fstop=_clamp_f(self.aperture_fstop, "aperture_fstop", 2.8),
            focal_length_mm=_clamp_f(self.focal_length_mm, "focal_length_mm", 50.0),
            max_coc_px=_clamp_f(self.max_coc_px, "max_coc_px", 24.0),
            easing=_norm_easing(self.easing),
        )

    def to_dict(self) -> dict[str, Any]:
        k = self.normalized()
        out: dict[str, Any] = {
            "t": round(k.time, 4),
            "focus": round(k.focus_distance, 4),
            "fstop": round(k.aperture_fstop, 4),
            "focal": round(k.focal_length_mm, 4),
            "max_coc": round(k.max_coc_px, 4),
        }
        if k.easing != "smooth":
            out["easing"] = k.easing
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "OpticalDofKeyframe":
        if not isinstance(raw, dict):
            raise ValueError("Optical DOF keyframe must be an object")
        return cls(
            time=raw.get("t", raw.get("time", 0.0)),
            focus_distance=raw.get("focus", raw.get("focus_distance", 320.0)),
            aperture_fstop=raw.get("fstop", raw.get("aperture_fstop", 2.8)),
            focal_length_mm=raw.get("focal", raw.get("focal_length_mm", 50.0)),
            max_coc_px=raw.get("max_coc", raw.get("max_coc_px", 24.0)),
            easing=raw.get("easing", "smooth"),
        ).normalized()


def _normalize_keyframes(raw: Any) -> tuple[OpticalDofKeyframe, ...]:
    if not raw:
        return ()
    items: list[OpticalDofKeyframe] = []
    for entry in raw:
        if isinstance(entry, OpticalDofKeyframe):
            items.append(entry.normalized())
        elif isinstance(entry, dict):
            items.append(OpticalDofKeyframe.from_dict(entry))
    if not items:
        return ()
    items.sort(key=lambda k: k.time)
    deduped: list[OpticalDofKeyframe] = []
    for item in items:
        if deduped and abs(item.time - deduped[-1].time) <= 1e-3:
            deduped[-1] = item
        else:
            deduped.append(item)
    return tuple(deduped[:MAX_KEYFRAMES])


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
    keyframes: tuple[OpticalDofKeyframe, ...] = ()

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
            keyframes=_normalize_keyframes(self.keyframes),
        )

    def evaluate_at(self, time_s: float) -> "OpticalDof":
        """Evaluate animated lens parameters at ``time_s`` (matches C++ optical_dof::evaluate_at)."""
        s = self.normalized()
        keys = s.keyframes
        if not keys:
            return s
        t = _clamp_time(time_s)
        if len(keys) == 1 or t <= keys[0].time:
            k0 = keys[0]
            return replace(
                s,
                focus_distance=k0.focus_distance,
                aperture_fstop=k0.aperture_fstop,
                focal_length_mm=k0.focal_length_mm,
                max_coc_px=k0.max_coc_px,
            )
        if t >= keys[-1].time:
            kn = keys[-1]
            return replace(
                s,
                focus_distance=kn.focus_distance,
                aperture_fstop=kn.aperture_fstop,
                focal_length_mm=kn.focal_length_mm,
                max_coc_px=kn.max_coc_px,
            )
        for idx in range(len(keys) - 1):
            a, b = keys[idx], keys[idx + 1]
            if a.time <= t <= b.time:
                span = b.time - a.time
                if span <= 1e-6 or a.easing == "hold":
                    return replace(
                        s,
                        focus_distance=a.focus_distance,
                        aperture_fstop=a.aperture_fstop,
                        focal_length_mm=a.focal_length_mm,
                        max_coc_px=a.max_coc_px,
                    )
                w = _ease_weight((t - a.time) / span, a.easing)
                # Geometric/log-space focus pull keeps CoC transition visually uniform
                # across near-to-far racks (e.g. 60 in -> 1500 in).
                focus = math.exp(
                    math.log(max(10.0, a.focus_distance)) * (1.0 - w)
                    + math.log(max(10.0, b.focus_distance)) * w
                )
                return replace(
                    s,
                    focus_distance=_clamp_f(focus, "focus_distance", a.focus_distance),
                    aperture_fstop=_clamp_f(a.aperture_fstop + (b.aperture_fstop - a.aperture_fstop) * w,
                                            "aperture_fstop", a.aperture_fstop),
                    focal_length_mm=_clamp_f(a.focal_length_mm + (b.focal_length_mm - a.focal_length_mm) * w,
                                             "focal_length_mm", a.focal_length_mm),
                    max_coc_px=_clamp_f(a.max_coc_px + (b.max_coc_px - a.max_coc_px) * w,
                                        "max_coc_px", a.max_coc_px),
                )
        return s

    def upsert_keyframe(
        self,
        time_s: float,
        *,
        focus_distance: float | None = None,
        aperture_fstop: float | None = None,
        focal_length_mm: float | None = None,
        max_coc_px: float | None = None,
        easing: str | int | None = None,
        tol: float = KEYFRAME_TIME_TOL,
    ) -> "OpticalDof":
        s = self.normalized()
        t = _clamp_time(time_s)
        ev = s.evaluate_at(t)
        existing_idx = -1
        for i, k in enumerate(s.keyframes):
            if abs(k.time - t) <= tol:
                existing_idx = i
                break
        base_easing = s.keyframes[existing_idx].easing if existing_idx >= 0 else "smooth"
        new_kf = OpticalDofKeyframe(
            time=s.keyframes[existing_idx].time if existing_idx >= 0 else t,
            focus_distance=ev.focus_distance if focus_distance is None else focus_distance,
            aperture_fstop=ev.aperture_fstop if aperture_fstop is None else aperture_fstop,
            focal_length_mm=ev.focal_length_mm if focal_length_mm is None else focal_length_mm,
            max_coc_px=ev.max_coc_px if max_coc_px is None else max_coc_px,
            easing=base_easing if easing is None else _norm_easing(easing),
        ).normalized()
        items = list(s.keyframes)
        if existing_idx >= 0:
            items[existing_idx] = new_kf
        elif len(items) < MAX_KEYFRAMES:
            items.append(new_kf)
        else:
            # Replace nearest timestamp when already at MAX_KEYFRAMES.
            nearest = min(range(len(items)), key=lambda i: abs(items[i].time - t))
            items[nearest] = new_kf
        return replace(
            s,
            focus_distance=new_kf.focus_distance,
            aperture_fstop=new_kf.aperture_fstop,
            focal_length_mm=new_kf.focal_length_mm,
            max_coc_px=new_kf.max_coc_px,
            keyframes=_normalize_keyframes(items),
        ).normalized()

    def delete_keyframe(self, time_s: float, tol: float = 0.05) -> "OpticalDof":
        s = self.normalized()
        t = _clamp_time(time_s)
        kept = [k for k in s.keyframes if abs(k.time - t) > tol]
        return replace(s, keyframes=tuple(kept)).normalized()

    def clear_keyframes(self) -> "OpticalDof":
        s = self.normalized()
        return replace(s, keyframes=()).normalized()

    def set_keyframe_easing(self, time_s: float, easing: str | int, tol: float = 0.05) -> "OpticalDof":
        s = self.normalized()
        e_norm = _norm_easing(easing)
        if not s.keyframes:
            return s
        if time_s < 0.0:
            return replace(s, keyframes=tuple(replace(k, easing=e_norm) for k in s.keyframes)).normalized()
        t = _clamp_time(time_s)
        best = min(range(len(s.keyframes)), key=lambda i: abs(s.keyframes[i].time - t))
        if abs(s.keyframes[best].time - t) > tol:
            return s
        items = list(s.keyframes)
        items[best] = replace(items[best], easing=e_norm)
        return replace(s, keyframes=tuple(items)).normalized()

    def retime_keyframe(self, old_time_s: float, new_time_s: float, tol: float = 0.05) -> "OpticalDof":
        s = self.normalized()
        if not s.keyframes:
            return s
        old_t = _clamp_time(old_time_s)
        new_t = _clamp_time(new_time_s)
        best = min(range(len(s.keyframes)), key=lambda i: abs(s.keyframes[i].time - old_t))
        if abs(s.keyframes[best].time - old_t) > tol:
            return s
        moved = replace(s.keyframes[best], time=new_t).normalized()
        items = [k for i, k in enumerate(s.keyframes) if i != best]
        items.append(moved)
        return replace(s, keyframes=_normalize_keyframes(items)).normalized()

    def pack_keyframes_wire(self, sequence: int) -> bytes:
        s = self.normalized()
        keys = s.keyframes[:MAX_KEYFRAMES]
        out = bytearray(KEYFRAMES_WIRE_BYTES)
        KEYFRAMES_HEADER_STRUCT.pack_into(
            out, 0,
            KEYFRAMES_WIRE_MAGIC,
            int(sequence) & 0xFFFFFFFF,
            KEYFRAMES_WIRE_ABI,
            0,
            len(keys),
        )
        offset = KEYFRAMES_HEADER_STRUCT.size
        for k in keys:
            KEYFRAMES_ROW_STRUCT.pack_into(
                out, offset,
                float(k.time),
                float(k.focus_distance),
                float(k.aperture_fstop),
                float(k.focal_length_mm),
                float(k.max_coc_px),
                EASING_CODE[k.easing],
                0,
            )
            offset += KEYFRAMES_ROW_STRUCT.size
        return bytes(out)

    @classmethod
    def unpack_keyframes_wire(cls, raw: bytes) -> tuple[OpticalDofKeyframe, ...]:
        if len(raw) < KEYFRAMES_WIRE_BYTES:
            raise ValueError("Optical DOF keyframes wire block is truncated")
        magic, _seq, abi, _flags, count = KEYFRAMES_HEADER_STRUCT.unpack_from(raw, 0)
        if magic != KEYFRAMES_WIRE_MAGIC or abi != KEYFRAMES_WIRE_ABI:
            raise ValueError("Invalid Optical DOF keyframes wire magic or ABI")
        if count > MAX_KEYFRAMES:
            raise ValueError("Invalid Optical DOF keyframes wire count")
        rows: list[OpticalDofKeyframe] = []
        offset = KEYFRAMES_HEADER_STRUCT.size
        for _ in range(count):
            t, focus, fstop, focal, coc, easing_code, _res = KEYFRAMES_ROW_STRUCT.unpack_from(raw, offset)
            if easing_code not in EASING_FROM_CODE:
                raise ValueError("Invalid Optical DOF keyframe easing code")
            rows.append(OpticalDofKeyframe(
                time=t,
                focus_distance=focus,
                aperture_fstop=fstop,
                focal_length_mm=focal,
                max_coc_px=coc,
                easing=EASING_FROM_CODE[easing_code],
            ).normalized())
            offset += KEYFRAMES_ROW_STRUCT.size
        return _normalize_keyframes(rows)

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
        if s.keyframes:
            out["keyframes"] = [k.to_dict() for k in s.keyframes]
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
            keyframes=_normalize_keyframes(raw.get("keyframes", ())),
        ).normalized()

    def updated(self, **kwargs: Any) -> "OpticalDof":
        return replace(self, **kwargs).normalized()


OPTICAL_DOF_DEFAULT = OpticalDof()
