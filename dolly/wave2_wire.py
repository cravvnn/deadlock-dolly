"""Wave 2 zero-ABI-shift shared-memory wire blocks & deterministic evaluators.

Mirrors ``native/include/dolly_wave2_wire.hpp`` byte-for-byte inside the unused
tail of the 16 KiB FX filter page (``2,296,192 .. 2,297,744``), so
``MAPPING_BYTES = 2,330,624`` and every prior shared-memory offset stay
unchanged:

* ``DLYPFX02`` (64 B @ 2,296,192): L3-16 God Rays + L3-04 Focus Peaking / Zebras
* ``DLYCAM02`` (256 B @ 2,296,256): XG-L3-04 Collision/Clip + XG-L1-01 Time Domain + XG-L3-01 Modifiers
* ``DLYSHC01`` (768 B @ 2,296,512): XG-L3-03 ReShade Shader Uniform Curves
* ``DLYCUT02`` (464 B @ 2,297,280): L1-08 Attach-Camera Metadata per ShotCamera
"""
from __future__ import annotations

import ast
import math
import struct
from typing import Any, Mapping, Sequence

# ---- Offsets (FX filter page starts at 2,281,472; ends at 2,297,856) --------
FX_FILTER_OFFSET = 2281472
POST_FX_EXT_OFFSET = FX_FILTER_OFFSET + 14720   # 2,296,192 (64 B)
CAMERA_EXT_OFFSET = FX_FILTER_OFFSET + 14784    # 2,296,256 (256 B)
SHADER_CURVES_OFFSET = FX_FILTER_OFFSET + 15040 # 2,296,512 (768 B)
CUT_ATTACH_OFFSET = FX_FILTER_OFFSET + 15808    # 2,297,280 (464 B)

# ---- 1. DLYPFX02 (L3-16 God Rays + L3-04 Focus Peaking & Zebras) ------------
POST_FX_EXT_MAGIC = b"DLYPFX02"
POST_FX_EXT_ABI = 1
POST_FX_EXT_STRUCT = struct.Struct("<8s4I10f")
assert POST_FX_EXT_STRUCT.size == 64

PFX2_GOD_RAYS = 1 << 0
PFX2_GOD_RAYS_AUTO_SUN = 1 << 1
PFX2_FOCUS_PEAKING = 1 << 2
PFX2_ZEBRAS = 1 << 3
PFX2_FLAG_MASK = 0xF
PEAKING_COLORS = ("cyan", "red", "green", "amber")


def default_post_fx_ext() -> dict[str, Any]:
    return {
        "god_rays": False,
        "god_rays_auto_sun": True,
        "focus_peaking": False,
        "zebras": False,
        "peaking_color": 0,
        "god_rays_intensity": 0.55,
        "god_rays_decay": 0.94,
        "god_rays_sun_x": 0.72,
        "god_rays_sun_y": 0.22,
        "god_rays_tint": 0.35,
        "focus_distance": 320.0,
        "focus_band": 0.12,
        "peaking_strength": 0.85,
        "zebra_threshold": 0.92,
    }


def _clamp(val: Any, lo: float, hi: float, default: float) -> float:
    try:
        f = float(val)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def pack_post_fx_ext(settings: Mapping[str, Any] | None = None, *, sequence: int = 0) -> bytes:
    s = dict(default_post_fx_ext())
    if settings:
        s.update(settings)
    flags = 0
    if s.get("god_rays"):
        flags |= PFX2_GOD_RAYS
    if s.get("god_rays_auto_sun", True):
        flags |= PFX2_GOD_RAYS_AUTO_SUN
    if s.get("focus_peaking"):
        flags |= PFX2_FOCUS_PEAKING
    if s.get("zebras"):
        flags |= PFX2_ZEBRAS
    color = max(0, min(3, int(s.get("peaking_color", 0) or 0)))
    return POST_FX_EXT_STRUCT.pack(
        POST_FX_EXT_MAGIC,
        int(sequence) & ~1,
        POST_FX_EXT_ABI,
        flags & PFX2_FLAG_MASK,
        color,
        _clamp(s.get("god_rays_intensity"), 0.0, 2.0, 0.55),
        _clamp(s.get("god_rays_decay"), 0.70, 0.99, 0.94),
        _clamp(s.get("god_rays_sun_x"), 0.0, 1.0, 0.72),
        _clamp(s.get("god_rays_sun_y"), 0.0, 1.0, 0.22),
        _clamp(s.get("god_rays_tint"), 0.0, 1.0, 0.35),
        _clamp(s.get("focus_distance"), 10.0, 5000.0, 320.0),
        _clamp(s.get("focus_band"), 0.02, 0.50, 0.12),
        _clamp(s.get("peaking_strength"), 0.20, 1.0, 0.85),
        _clamp(s.get("zebra_threshold"), 0.70, 1.0, 0.92),
        0.0,
    )


def unpack_post_fx_ext(raw: bytes) -> dict[str, Any]:
    if len(raw) < POST_FX_EXT_STRUCT.size:
        raise ValueError("DLYPFX02 buffer too short")
    vals = POST_FX_EXT_STRUCT.unpack_from(raw, 0)
    if vals[0] != POST_FX_EXT_MAGIC or vals[2] != POST_FX_EXT_ABI:
        raise ValueError("Invalid DLYPFX02 header")
    flags = vals[3]
    return {
        "sequence": vals[1],
        "god_rays": bool(flags & PFX2_GOD_RAYS),
        "god_rays_auto_sun": bool(flags & PFX2_GOD_RAYS_AUTO_SUN),
        "focus_peaking": bool(flags & PFX2_FOCUS_PEAKING),
        "zebras": bool(flags & PFX2_ZEBRAS),
        "peaking_color": vals[4],
        "god_rays_intensity": vals[5],
        "god_rays_decay": vals[6],
        "god_rays_sun_x": vals[7],
        "god_rays_sun_y": vals[8],
        "god_rays_tint": vals[9],
        "focus_distance": vals[10],
        "focus_band": vals[11],
        "peaking_strength": vals[12],
        "zebra_threshold": vals[13],
    }


# ---- 2. DLYCAM02 (XG-L3-04 + XG-L1-01 + XG-L3-01) ---------------------------
CAMERA_EXT_MAGIC = b"DLYCAM02"
CAMERA_EXT_ABI = 1
CAM2_COLLISION_GUARD = 1 << 0
CAM2_CLIP_OVERRIDE = 1 << 1
CAM2_TIME_DOMAIN_TICKS = 1 << 2
CAM2_SPLINE_DRAG = 1 << 3
CAM2_FLAG_MASK = 0xF
MAX_CAMERA_MODS = 5

MOD_KINDS = {
    "none": 0,
    "spring_drag": 1,
    "handheld": 2,
    "horizon_lock": 3,
    "orbit_offset": 4,
    "safe_math": 5,
}
MOD_KIND_NAMES = {v: k for k, v in MOD_KINDS.items()}
MOD_HEADER_STRUCT = struct.Struct("<8s4I4f")
MOD_ENTRY_STRUCT = struct.Struct("<2I5fI2f")
MOD_PAD_STRUCT = struct.Struct("<4I")
CAMERA_EXT_BYTES = MOD_HEADER_STRUCT.size + MAX_CAMERA_MODS * MOD_ENTRY_STRUCT.size + MOD_PAD_STRUCT.size
assert MOD_ENTRY_STRUCT.size == 40
assert CAMERA_EXT_BYTES == 256


def default_camera_ext() -> dict[str, Any]:
    return {
        "collision_guard": False,
        "clip_override": False,
        "time_domain": "output_time",  # "output_time" | "game_ticks"
        "spline_drag": True,
        "collision_cushion": 18.0,
        "floor_clearance": 12.0,
        "near_clip": 4.0,
        "far_clip": 24000.0,
        "modifiers": [],
    }


def pack_camera_ext(settings: Mapping[str, Any] | None = None, *, sequence: int = 0) -> bytes:
    s = dict(default_camera_ext())
    if settings:
        s.update(settings)
    flags = 0
    if s.get("collision_guard"):
        flags |= CAM2_COLLISION_GUARD
    if s.get("clip_override"):
        flags |= CAM2_CLIP_OVERRIDE
    if str(s.get("time_domain", "output_time")) == "game_ticks":
        flags |= CAM2_TIME_DOMAIN_TICKS
    if s.get("spline_drag", True):
        flags |= CAM2_SPLINE_DRAG
    mods = list(s.get("modifiers") or ())[:MAX_CAMERA_MODS]
    out = bytearray(CAMERA_EXT_BYTES)
    MOD_HEADER_STRUCT.pack_into(
        out,
        0,
        CAMERA_EXT_MAGIC,
        int(sequence) & ~1,
        CAMERA_EXT_ABI,
        flags & CAM2_FLAG_MASK,
        len(mods),
        _clamp(s.get("collision_cushion"), 4.0, 96.0, 18.0),
        _clamp(s.get("floor_clearance"), 4.0, 64.0, 12.0),
        _clamp(s.get("near_clip"), 1.0, 128.0, 4.0),
        _clamp(s.get("far_clip"), 512.0, 65536.0, 24000.0),
    )
    off = MOD_HEADER_STRUCT.size
    for m in mods:
        kind_raw = m.get("kind", 0)
        kind = int(kind_raw) if isinstance(kind_raw, int) else MOD_KINDS.get(str(kind_raw), 0)
        kind = max(0, min(5, kind))
        MOD_ENTRY_STRUCT.pack_into(
            out,
            off,
            kind,
            1 if m.get("enabled", True) else 0,
            _clamp(m.get("weight"), 0.0, 1.0, 1.0),
            _clamp(m.get("p0"), -10000.0, 10000.0, 0.0),
            _clamp(m.get("p1"), -10000.0, 10000.0, 0.0),
            _clamp(m.get("p2"), -10000.0, 10000.0, 0.0),
            _clamp(m.get("p3"), -10000.0, 10000.0, 0.0),
            max(1, int(m.get("seed", 1) or 1)) & 0xFFFFFFFF,
            0.0,
            0.0,
        )
        off += MOD_ENTRY_STRUCT.size
    return bytes(out)


def unpack_camera_ext(raw: bytes) -> dict[str, Any]:
    if len(raw) < CAMERA_EXT_BYTES:
        raise ValueError("DLYCAM02 buffer too short")
    hdr = MOD_HEADER_STRUCT.unpack_from(raw, 0)
    if hdr[0] != CAMERA_EXT_MAGIC or hdr[2] != CAMERA_EXT_ABI:
        raise ValueError("Invalid DLYCAM02 header")
    flags = hdr[3]
    mod_count = min(MAX_CAMERA_MODS, int(hdr[4]))
    mods = []
    off = MOD_HEADER_STRUCT.size
    for _ in range(mod_count):
        e = MOD_ENTRY_STRUCT.unpack_from(raw, off)
        mods.append({
            "kind": MOD_KIND_NAMES.get(e[0], "none"),
            "enabled": bool(e[1]),
            "weight": e[2],
            "p0": e[3],
            "p1": e[4],
            "p2": e[5],
            "p3": e[6],
            "seed": e[7],
        })
        off += MOD_ENTRY_STRUCT.size
    return {
        "sequence": hdr[1],
        "collision_guard": bool(flags & CAM2_COLLISION_GUARD),
        "clip_override": bool(flags & CAM2_CLIP_OVERRIDE),
        "time_domain": "game_ticks" if (flags & CAM2_TIME_DOMAIN_TICKS) else "output_time",
        "spline_drag": bool(flags & CAM2_SPLINE_DRAG),
        "collision_cushion": hdr[5],
        "floor_clearance": hdr[6],
        "near_clip": hdr[7],
        "far_clip": hdr[8],
        "modifiers": mods,
    }


# Safe AST-sandboxed math expression evaluator (zero eval/exec) for XG-L3-01.
_SAFE_FUNCS = {
    "sin": math.sin,
    "cos": math.cos,
    "tan": math.tan,
    "abs": abs,
    "min": min,
    "max": max,
    "sqrt": lambda x: math.sqrt(max(0.0, float(x))),
}
_SAFE_CONSTS = {"pi": math.pi, "tau": math.tau}


def eval_safe_math_expression(expr: str, t: float, *, duration: float = 10.0) -> float:
    """Evaluate a bounded pure-math camera modifier expression without ``eval``."""
    text = (expr or "").strip()
    if not text or len(text) > 120:
        raise ValueError("Expression must be 1..120 characters.")
    tree = ast.parse(text, mode="eval")
    variables = {"t": float(t), "u": float(t) / max(1e-6, float(duration)), **_SAFE_CONSTS}

    def _visit(node: ast.AST, depth: int = 0) -> float:
        if depth > 12:
            raise ValueError("Expression nesting too deep.")
        if isinstance(node, ast.Expression):
            return _visit(node.body, depth + 1)
        if isinstance(node, ast.Constant) and isinstance(node.value, (int, float)) and not isinstance(node.value, bool):
            return float(node.value)
        if isinstance(node, ast.Name):
            if node.id in variables:
                return float(variables[node.id])
            raise ValueError(f"Unsupported identifier: {node.id}")
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.UAdd, ast.USub)):
            v = _visit(node.operand, depth + 1)
            return v if isinstance(node.op, ast.UAdd) else -v
        if isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Add, ast.Sub, ast.Mult, ast.Div)):
            a = _visit(node.left, depth + 1)
            b = _visit(node.right, depth + 1)
            if isinstance(node.op, ast.Add):
                return a + b
            if isinstance(node.op, ast.Sub):
                return a - b
            if isinstance(node.op, ast.Mult):
                return a * b
            return a / b if abs(b) > 1e-9 else 0.0
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in _SAFE_FUNCS:
            if node.keywords or not (1 <= len(node.args) <= 2):
                raise ValueError("Unsupported function call arguments.")
            fn = _SAFE_FUNCS[node.func.id]
            args = [_visit(arg, depth + 1) for arg in node.args]
            return float(fn(*args))
        raise ValueError("Unsupported syntax in camera math expression.")

    val = _visit(tree)
    if not math.isfinite(val):
        return 0.0
    return max(-1000.0, min(1000.0, val))


def apply_camera_modifiers_py(
    settings: Mapping[str, Any],
    t: float,
    pos: Sequence[float],
    angles: Sequence[float],
    *,
    duration: float = 10.0,
) -> tuple[list[float], list[float]]:
    """Mirror ``wave2::apply_camera_modifiers`` in Python (+ optional safe math expr)."""
    p = [float(pos[0]), float(pos[1]), float(pos[2])]
    a = [float(angles[0]), float(angles[1]), float(angles[2])]
    for m in (settings.get("modifiers") or ())[:MAX_CAMERA_MODS]:
        if not m.get("enabled", True):
            continue
        w = _clamp(m.get("weight"), 0.0, 1.0, 1.0)
        if w <= 0.0:
            continue
        kind = str(m.get("kind", "none"))
        p0 = _clamp(m.get("p0"), -10000.0, 10000.0, 0.0)
        p1 = _clamp(m.get("p1"), -10000.0, 10000.0, 0.0)
        p2 = _clamp(m.get("p2"), -10000.0, 10000.0, 0.0)
        p3 = _clamp(m.get("p3"), -10000.0, 10000.0, 0.0)
        seed = max(1, int(m.get("seed", 1) or 1))
        if kind == "spring_drag":
            freq = max(0.25, min(12.0, p0 if p0 > 0.0 else 2.0))
            amp = max(0.0, min(64.0, p1 if p1 != 0.0 else 4.0))
            lag = math.sin(t * freq * 0.5) * math.exp(-0.08 * (max(0.0, t) % 10.0))
            p[2] += lag * amp * 0.25 * w
            a[0] += lag * amp * 0.15 * w
        elif kind == "handheld":
            freq = max(0.2, min(8.0, p0 if p0 > 0.0 else 1.6))
            amp = max(0.0, min(5.0, p1 if p1 > 0.0 else 1.0))
            ph = float(seed) * 1.37
            sx = math.sin(t * freq * 2.0 * math.pi + ph) * 0.65 + math.sin(t * freq * 4.7 * math.pi + ph * 1.9) * 0.35
            sy = math.cos(t * freq * 1.7 * math.pi + ph * 0.7) * 0.65 + math.sin(t * freq * 3.9 * math.pi + ph * 2.3) * 0.35
            sr = math.sin(t * freq * 1.1 * math.pi + ph * 1.3)
            p[0] += sx * 2.2 * amp * w
            p[1] += sy * 2.2 * amp * w
            p[2] += (sx - sy) * 1.4 * amp * w
            a[0] += sy * 0.65 * amp * w
            a[1] += sx * 0.55 * amp * w
            a[2] += sr * 0.85 * amp * w
        elif kind == "horizon_lock":
            target_roll = max(-45.0, min(45.0, p0))
            a[2] = a[2] + (target_roll - a[2]) * w
        elif kind == "orbit_offset":
            radius = max(0.0, min(500.0, p0))
            deg_s = max(-360.0, min(360.0, p1))
            lift = max(-200.0, min(200.0, p2))
            rad = math.radians(deg_s * t)
            p[0] += (math.cos(rad) - 1.0) * radius * w
            p[1] += math.sin(rad) * radius * w
            p[2] += lift * w
            a[1] += deg_s * t * w * 0.25
        elif kind == "safe_math":
            expr = m.get("expr")
            if isinstance(expr, str) and expr.strip():
                val = eval_safe_math_expression(expr, t, duration=duration)
                p[2] += val * w
            else:
                wave = math.sin(t * p1 * 2.0 * math.pi + p3)
                p[2] += wave * p0 * w
                a[2] += wave * p2 * w
    return p, a


def apply_camera_collision_guard_py(
    pos: Sequence[float],
    *,
    floor_z: float | None = None,
    hit_pos: Sequence[float] | None = None,
    hit_normal: Sequence[float] | None = None,
    cushion: float = 18.0,
    floor_clearance: float = 12.0,
) -> tuple[list[float], bool]:
    p = [float(pos[0]), float(pos[1]), float(pos[2])]
    adjusted = False
    if floor_z is not None and math.isfinite(floor_z):
        min_z = float(floor_z) + _clamp(floor_clearance, 4.0, 64.0, 12.0)
        if p[2] < min_z:
            p[2] = min_z
            adjusted = True
    if hit_pos is not None and hit_normal is not None:
        nx, ny, nz = float(hit_normal[0]), float(hit_normal[1]), float(hit_normal[2])
        nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
        if nlen > 1e-6:
            ux, uy, uz = nx / nlen, ny / nlen, nz / nlen
            dist = (p[0] - float(hit_pos[0])) * ux + (p[1] - float(hit_pos[1])) * uy + (p[2] - float(hit_pos[2])) * uz
            c = _clamp(cushion, 4.0, 96.0, 18.0)
            if dist < c:
                push = c - dist
                p[0] += ux * push
                p[1] += uy * push
                p[2] += uz * push
                adjusted = True
    return p, adjusted


def apply_camera_model_collision_guard_py(
    pos: Sequence[float],
    capsules: Sequence[Mapping[str, Any]],
    *,
    cushion: float = 18.0,
) -> tuple[list[float], bool]:
    """Keep camera cushioned outside live Replay heroes and placed Stage models (XG-L3-04)."""
    p = [float(pos[0]), float(pos[1]), float(pos[2])]
    adjusted = False
    c = _clamp(cushion, 4.0, 96.0, 18.0)
    for cap in capsules:
        cx = float(cap.get("x", 0.0))
        cy = float(cap.get("y", 0.0))
        z0 = float(cap.get("z0", 0.0))
        z1 = float(cap.get("z1", 84.0))
        if z0 > z1:
            z0, z1 = z1, z0
        radius = max(4.0, float(cap.get("radius", 24.0)))
        cz = max(z0, min(z1, p[2]))
        dx, dy, dz = p[0] - cx, p[1] - cy, p[2] - cz
        min_r = radius + c
        d2 = dx * dx + dy * dy + dz * dz
        if d2 < min_r * min_r:
            d = math.sqrt(d2)
            if d > 1e-4:
                push = min_r - d
                p[0] += (dx / d) * push
                p[1] += (dy / d) * push
                p[2] += (dz / d) * push
            else:
                p[0] += min_r
            adjusted = True
    return p, adjusted


def map_camera_eval_time(
    output_time_s: float,
    *,
    time_domain: str = "output_time",
    game_time_s: float | None = None,
    duration_s: float = 10.0,
) -> float:
    """Resolve camera evaluation time under Output Seconds vs Game Ticks (XG-L1-01)."""
    t = float(game_time_s) if (time_domain == "game_ticks" and game_time_s is not None) else float(output_time_s)
    return max(0.0, min(max(0.0, float(duration_s)), t))


# ---- 3. DLYSHC01 (XG-L3-03 ReShade Shader Uniform Curves) -------------------
SHADER_CURVES_MAGIC = b"DLYSHC01"
SHADER_CURVES_ABI = 1
MAX_SHADER_CURVES = 8
MAX_SHADER_CURVE_KEYS = 6
SHADER_HEADER_STRUCT = struct.Struct("<8s4I")
SHADER_CURVE_STRUCT = struct.Struct("<32s2I13f")
SHADER_PAD_STRUCT = struct.Struct("<2I")
SHADER_CURVES_BYTES = (
    SHADER_HEADER_STRUCT.size + MAX_SHADER_CURVES * SHADER_CURVE_STRUCT.size + SHADER_PAD_STRUCT.size
)
assert SHADER_CURVE_STRUCT.size == 92
assert SHADER_CURVES_BYTES == 768


def pack_shader_curves(curves: Sequence[Mapping[str, Any]] | None = None, *, sequence: int = 0) -> bytes:
    items = list(curves or ())[:MAX_SHADER_CURVES]
    out = bytearray(SHADER_CURVES_BYTES)
    SHADER_HEADER_STRUCT.pack_into(out, 0, SHADER_CURVES_MAGIC, int(sequence) & ~1, SHADER_CURVES_ABI, len(items), 0)
    off = SHADER_HEADER_STRUCT.size
    for c in items:
        name = str(c.get("uniform_name") or "").encode("utf-8")[:31]
        name_padded = name + b"\x00" * (32 - len(name))
        keys = sorted(
            [(float(k[0]), float(k[1])) for k in (c.get("keys") or ())],
            key=lambda kv: kv[0],
        )[:MAX_SHADER_CURVE_KEYS]
        kt = [kv[0] for kv in keys] + [0.0] * (MAX_SHADER_CURVE_KEYS - len(keys))
        kv = [kv[1] for kv in keys] + [0.0] * (MAX_SHADER_CURVE_KEYS - len(keys))
        SHADER_CURVE_STRUCT.pack_into(
            out,
            off,
            name_padded,
            len(keys),
            max(1, min(15, int(c.get("component_mask", 1) or 1))),
            _clamp(c.get("base_value"), -1e6, 1e6, 0.0),
            *kt,
            *kv,
        )
        off += SHADER_CURVE_STRUCT.size
    return bytes(out)


def unpack_shader_curves(raw: bytes) -> list[dict[str, Any]]:
    if len(raw) < SHADER_CURVES_BYTES:
        raise ValueError("DLYSHC01 buffer too short")
    hdr = SHADER_HEADER_STRUCT.unpack_from(raw, 0)
    if hdr[0] != SHADER_CURVES_MAGIC or hdr[2] != SHADER_CURVES_ABI:
        raise ValueError("Invalid DLYSHC01 header")
    count = min(MAX_SHADER_CURVES, int(hdr[3]))
    out = []
    off = SHADER_HEADER_STRUCT.size
    for _ in range(count):
        e = SHADER_CURVE_STRUCT.unpack_from(raw, off)
        n = min(MAX_SHADER_CURVE_KEYS, int(e[1]))
        times = e[4 : 4 + n]
        vals = e[10 : 10 + n]
        out.append({
            "uniform_name": e[0].split(b"\x00", 1)[0].decode("utf-8", errors="ignore"),
            "component_mask": e[2],
            "base_value": e[3],
            "keys": list(zip(times, vals)),
        })
        off += SHADER_CURVE_STRUCT.size
    return out


def evaluate_shader_curve_py(curve: Mapping[str, Any], t: float) -> float:
    keys = sorted([(float(k[0]), float(k[1])) for k in (curve.get("keys") or ())], key=lambda kv: kv[0])
    if not keys:
        return float(curve.get("base_value", 0.0) or 0.0)
    if len(keys) == 1 or t <= keys[0][0]:
        return keys[0][1]
    if t >= keys[-1][0]:
        return keys[-1][1]
    for i in range(len(keys) - 1):
        ta, va = keys[i]
        tb, vb = keys[i + 1]
        if ta <= t <= tb:
            span = tb - ta
            if span <= 1e-6:
                return vb
            u = max(0.0, min(1.0, (t - ta) / span))
            u = u * u * (3.0 - 2.0 * u)
            return va + (vb - va) * u
    return keys[-1][1]


# ---- 4. DLYCUT02 (L1-08 Attach-Camera Metadata per ShotCamera) --------------
CUT_ATTACH_MAGIC = b"DLYCUT02"
CUT_ATTACH_ABI = 1
MAX_CUT_ATTACH_SLOTS = 8
CUT_ATTACH_HEADER = struct.Struct("<8sI2H")
CUT_ATTACH_SLOT = struct.Struct("<5I9f")
CUT_ATTACH_BYTES = CUT_ATTACH_HEADER.size + MAX_CUT_ATTACH_SLOTS * CUT_ATTACH_SLOT.size
assert CUT_ATTACH_SLOT.size == 56
assert CUT_ATTACH_BYTES == 464

CUT_ATTACH_ROLES = ("none", "selected", "victim", "killer", "hero_slot")


def pack_cut_attach(slots: Mapping[int, Mapping[str, Any]] | None = None, *, sequence: int = 0) -> bytes:
    out = bytearray(CUT_ATTACH_BYTES)
    mask = 0
    off = CUT_ATTACH_HEADER.size
    for cam_id in range(MAX_CUT_ATTACH_SLOTS):
        cfg = (slots or {}).get(cam_id)
        if cfg and cfg.get("enabled", True) and (int(cfg.get("target_handle", 0) or 0) or int(cfg.get("role_id", 0) or 0)):
            mask |= 1 << cam_id
            offs = list(cfg.get("offsets") or (-95.0, 0.0, 12.0, 0.0, 0.0, 0.0))[:6]
            offs += [0.0] * (6 - len(offs))
            CUT_ATTACH_SLOT.pack_into(
                out,
                off,
                int(cfg.get("target_handle", 0) or 0) & 0xFFFFFFFF,
                max(0, min(4, int(cfg.get("role_id", 0) or 0))),
                max(0, min(2, int(cfg.get("point", 0) or 0))),
                1 if cfg.get("lock_vertical_aim") else 0,
                int(cfg.get("bone_key", 0) or 0) & 0xFFFFFFFF,
                *[float(v) for v in offs],
                _clamp(cfg.get("fov"), 15.0, 150.0, 90.0),
                0.0,
                0.0,
            )
        off += CUT_ATTACH_SLOT.size
    CUT_ATTACH_HEADER.pack_into(out, 0, CUT_ATTACH_MAGIC, int(sequence) & ~1, CUT_ATTACH_ABI, mask)
    return bytes(out)


def unpack_cut_attach(raw: bytes) -> dict[int, dict[str, Any]]:
    if len(raw) < CUT_ATTACH_BYTES:
        raise ValueError("DLYCUT02 buffer too short")
    magic, _seq, abi, mask = CUT_ATTACH_HEADER.unpack_from(raw, 0)
    if magic != CUT_ATTACH_MAGIC or abi != CUT_ATTACH_ABI:
        raise ValueError("Invalid DLYCUT02 header")
    res: dict[int, dict[str, Any]] = {}
    off = CUT_ATTACH_HEADER.size
    for cam_id in range(MAX_CUT_ATTACH_SLOTS):
        if mask & (1 << cam_id):
            e = CUT_ATTACH_SLOT.unpack_from(raw, off)
            res[cam_id] = {
                "enabled": True,
                "target_handle": e[0],
                "role_id": e[1],
                "point": e[2],
                "lock_vertical_aim": bool(e[3]),
                "bone_key": e[4],
                "offsets": list(e[5:11]),
                "fov": e[11],
            }
        off += CUT_ATTACH_SLOT.size
    return res


def evaluate_cut_attach_world_pose(
    attach_cfg: Mapping[str, Any],
    target_pos: Sequence[float],
    target_angles: Sequence[float],
    *,
    bone_z_offset: float = 64.0,
) -> dict[str, float]:
    """Evaluate a role-bound attach camera into world space prior to CameraCut blending (L1-08)."""
    offs = list(attach_cfg.get("offsets") or (-95.0, 0.0, 12.0, 0.0, 0.0, 0.0))[:6]
    offs += [0.0] * (6 - len(offs))
    fwd_off, right_off, up_off, dpitch, dyaw, droll = (float(v) for v in offs)
    lock_aim = bool(attach_cfg.get("lock_vertical_aim"))
    pitch = 0.0 if lock_aim else float(target_angles[0])
    yaw = float(target_angles[1])
    roll = 0.0 if lock_aim else float(target_angles[2])
    yr, pr = math.radians(yaw), math.radians(pitch)
    cp, sp = math.cos(pr), math.sin(pr)
    cy, sy = math.cos(yr), math.sin(yr)
    fwd = (cp * cy, cp * sy, -sp)
    right = (sy, -cy, 0.0)
    up = (sp * cy, sp * sy, cp)
    bx, by, bz = float(target_pos[0]), float(target_pos[1]), float(target_pos[2]) + float(bone_z_offset)
    return {
        "x": round(bx + fwd[0] * fwd_off + right[0] * right_off + up[0] * up_off, 3),
        "y": round(by + fwd[1] * fwd_off + right[1] * right_off + up[1] * up_off, 3),
        "z": round(bz + fwd[2] * fwd_off + right[2] * right_off + up[2] * up_off, 3),
        "pitch": round(max(-89.0, min(89.0, pitch + dpitch)), 3),
        "yaw": round(((yaw + dyaw + 180.0) % 360.0) - 180.0, 3),
        "roll": round(max(-180.0, min(180.0, roll + droll)), 3),
        "fov": round(_clamp(attach_cfg.get("fov"), 15.0, 150.0, 90.0), 3),
    }


__all__ = [
    "CAMERA_EXT_ABI", "CAMERA_EXT_BYTES", "CAMERA_EXT_MAGIC", "CAMERA_EXT_OFFSET",
    "CAM2_CLIP_OVERRIDE", "CAM2_COLLISION_GUARD", "CAM2_SPLINE_DRAG", "CAM2_TIME_DOMAIN_TICKS",
    "CUT_ATTACH_ABI", "CUT_ATTACH_BYTES", "CUT_ATTACH_MAGIC", "CUT_ATTACH_OFFSET", "CUT_ATTACH_ROLES",
    "MAX_CAMERA_MODS", "MAX_CUT_ATTACH_SLOTS", "MAX_SHADER_CURVES", "MAX_SHADER_CURVE_KEYS",
    "MOD_KINDS", "MOD_KIND_NAMES", "PEAKING_COLORS",
    "PFX2_FOCUS_PEAKING", "PFX2_GOD_RAYS", "PFX2_GOD_RAYS_AUTO_SUN", "PFX2_ZEBRAS",
    "POST_FX_EXT_ABI", "POST_FX_EXT_MAGIC", "POST_FX_EXT_OFFSET", "POST_FX_EXT_STRUCT",
    "SHADER_CURVES_ABI", "SHADER_CURVES_BYTES", "SHADER_CURVES_MAGIC", "SHADER_CURVES_OFFSET",
    "apply_camera_collision_guard_py", "apply_camera_modifiers_py", "default_camera_ext",
    "default_post_fx_ext", "eval_safe_math_expression", "evaluate_cut_attach_world_pose",
    "evaluate_shader_curve_py", "map_camera_eval_time",
    "pack_camera_ext", "pack_cut_attach", "pack_post_fx_ext", "pack_shader_curves",
    "unpack_camera_ext", "unpack_cut_attach", "unpack_post_fx_ext", "unpack_shader_curves",
]
