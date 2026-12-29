"""Build-keyed 96x96 PNG thumbnail cache for the Stage FX particle browser.

Mirrors :mod:`dolly.vpk_thumbnails` in cache layout, atomic writes, and lazy
background rendering, storing particle tiles under::

    %LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox\\thumbs\\particles\\<sha1_16>.png

Each tile is keyed by the canonical ``particles/.../x.vpcf`` path's SHA-1
prefix (16 lowercase hex chars) and stamped with the stock VPK's build
fingerprint (``vpk_bytes`` + ``vpk_mtime_ns`` + renderer version). When the
Deadlock VPK build changes, stale particle PNGs under ``thumbs/particles/``
are invalidated automatically without touching model, light, or portrait tiles.

When a live GPU capture has not populated a tile yet, the offline renderer
extracts color and emitter/renderer hints from the compiled ``.vpcf_c`` payload
(when available) and synthesizes a deterministic 96x96 RGBA PNG matching
Kara's dark tile palette (pure stdlib: ``zlib`` + ``struct`` + ``math``).
"""
from __future__ import annotations

from collections.abc import Iterable
from dataclasses import dataclass
import hashlib
import logging
import math
import os
from pathlib import Path
import queue
import re
import struct
import tempfile
import threading
import zlib

try:
    import numpy as _np
except ImportError:  # pragma: no cover - optional acceleration
    _np = None

from . import stage_fx, vpk_models, vpk_particles

LOG = logging.getLogger("dolly.vpk_particle_thumbs")

THUMB_SIZE = 96
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
PARTICLE_THUMBS_SUBDIR = "particles"
THUMB_VERSION = "v1-particle-meta-1"
BUILD_STAMP_NAME = ".particle_thumb_build"
MAX_CACHED_THUMBNAILS = 4096
_MAX_VPCF_SCAN_BYTES = 512 * 1024

_PANEL_TOP = (21, 23, 27)
_PANEL_BOTTOM = (15, 16, 18)
_EDGE = (41, 41, 45)

_CATEGORY_PALETTES: dict[str, tuple[tuple[int, int, int], tuple[int, int, int]]] = {
    "Abilities": ((158, 99, 255), (235, 168, 255)),
    "Weapons": ((236, 152, 62), (255, 224, 138)),
    "Environment": ((66, 196, 168), (168, 240, 224)),
    "Items": ((232, 200, 121), (255, 238, 184)),
    "NPC": ((217, 92, 110), (248, 174, 182)),
}
_DEFAULT_PALETTE = ((148, 118, 236), (224, 198, 255))

_KEYWORD_STYLES: tuple[tuple[tuple[str, ...], str, tuple[int, int, int], tuple[int, int, int]], ...] = (
    (("fire", "flame", "burn", "inferno", "candle", "campfire", "ember", "lava"),
     "flame", (255, 118, 34), (255, 218, 96)),
    (("lightning", "electric", "gigawatt", "tesla", "shock", "volt", "arc", "beam", "laser"),
     "beam", (92, 208, 255), (192, 142, 255)),
    (("smoke", "fog", "cloud", "mist", "invis", "dust", "steam", "ash"),
     "smoke", (142, 162, 188), (206, 218, 234)),
    (("singularity", "portal", "vortex", "ring", "nova", "aoe", "slam", "wave", "pulse"),
     "ring", (166, 98, 255), (104, 216, 255)),
    (("muzzle", "flash", "tracer", "bullet", "shot", "impact", "spark", "explode", "bomb"),
     "spark", (255, 168, 56), (255, 240, 178)),
    (("water", "splash", "ice", "frost", "kelvin", "snow", "rain"),
     "burst", (82, 196, 248), (196, 240, 255)),
    (("heal", "regen", "buff", "spirit", "soul", "orb", "shield", "ward"),
     "orb", (84, 224, 152), (198, 255, 222)),
    (("blood", "gore", "vampire", "bat", "crimson", "bleed"),
     "burst", (214, 48, 68), (252, 138, 148)),
    (("trail", "ribbon", "rope", "tether", "whip", "lash", "chain"),
     "trail", (236, 118, 198), (146, 206, 255)),
)

_OPERATOR_HINTS: tuple[tuple[bytes, str, str], ...] = (
    (b"C_OP_LightningSnapshotGenerator", "beam", "lightning"),
    (b"C_OP_RenderRopes", "beam", "ropes"),
    (b"C_OP_RenderTrails", "trail", "trails"),
    (b"C_INIT_RingWave", "ring", "ring_wave"),
    (b"C_OP_Spin", "ring", "spin"),
    (b"C_OP_TurbulenceForce", "smoke", "turbulence"),
    (b"C_OP_RenderDeferredLight", "orb", "light"),
    (b"C_OP_RenderProjected", "ring", "projected"),
    (b"C_OP_RenderSprites", "burst", "sprites"),
    (b"C_OP_RenderModels", "orb", "models"),
)

_KV3_COLOR_RE = re.compile(
    rb"(?:m_ConstantColor|m_ColorMin|m_ColorMax|m_vColor|m_TintColor)"
    rb"\s*=\s*\[\s*(\d{1,3})\s*,\s*(\d{1,3})\s*,\s*(\d{1,3})"
)
_KV3_FLOAT_COLOR_RE = re.compile(
    rb"(?:m_ConstantColor|m_ColorMin|m_ColorMax|m_vColor)"
    rb"\s*=\s*\[\s*([01](?:\.\d+)?)\s*,\s*([01](?:\.\d+)?)\s*,\s*([01](?:\.\d+)?)"
)

_BUILD_GUARD = threading.Lock()
_PATH_LOCKS = tuple(threading.Lock() for _ in range(64))
_PRUNE_INTERVAL = 64
_PRUNE_LOCK = threading.Lock()
_PRUNE_COUNTS: dict[str, int] = {}

if _np is not None:
    _Y_1D = _np.arange(THUMB_SIZE, dtype=_np.float32)[:, None]
    _X_1D = _np.arange(THUMB_SIZE, dtype=_np.float32)[None, :]
    _BASE_RGB_NP = _np.empty((THUMB_SIZE, THUMB_SIZE, 3), dtype=_np.float32)
    _t = _np.arange(THUMB_SIZE, dtype=_np.float32) / max(1, THUMB_SIZE - 1)
    for _ch in range(3):
        _col = _np.floor(_PANEL_TOP[_ch] + (_PANEL_BOTTOM[_ch] - _PANEL_TOP[_ch]) * _t)
        _BASE_RGB_NP[:, :, _ch] = _col[:, None]
    _BASE_RGB_NP[0, :, :] = _EDGE
    _BASE_RGB_NP[-1, :, :] = _EDGE
    _BASE_RGB_NP[:, 0, :] = _EDGE
    _BASE_RGB_NP[:, -1, :] = _EDGE
    _PNG_TEMPLATE_NP = _np.empty((THUMB_SIZE, THUMB_SIZE * 4 + 1), dtype=_np.uint8)
    _PNG_TEMPLATE_NP[:, 0] = 0
    _PNG_TEMPLATE_NP[:, 4::4] = 255
else:
    _Y_1D = None
    _X_1D = None
    _BASE_RGB_NP = None
    _PNG_TEMPLATE_NP = None


@dataclass(frozen=True)
class ParticleVisualMeta:
    primary_rgb: tuple[int, int, int]
    secondary_rgb: tuple[int, int, int]
    shape: str
    density: float
    has_payload_colors: bool
    emitter_hints: tuple[str, ...] = ()


def canonical_particle_path(vpcf_path: str) -> str:
    if not isinstance(vpcf_path, str):
        raise ValueError("Choose a stock particle effect (particles/...vpcf)")
    normalized = vpcf_path.replace("\\", "/").lower()
    return stage_fx.effect_path(normalized)


def thumb_name(vpcf_path: str) -> str:
    canonical = canonical_particle_path(vpcf_path)
    digest = hashlib.sha1(canonical.casefold().encode("utf-8")).hexdigest()[:16]
    return f"{digest}.png"


def thumb_relpath(vpcf_path: str) -> str:
    return f"{vpk_models.THUMBS_DIR}/{PARTICLE_THUMBS_SUBDIR}/{thumb_name(vpcf_path)}"


def thumbs_dir(cache_dir=None) -> Path:
    root = Path(cache_dir) if cache_dir is not None else vpk_particles.default_cache_dir()
    return root / vpk_models.THUMBS_DIR / PARTICLE_THUMBS_SUBDIR


def thumbnail_path(vpcf_path: str, cache_dir=None) -> Path:
    return thumbs_dir(cache_dir) / thumb_name(vpcf_path)


def build_hash(vpk_size: int, vpk_mtime_ns: int, *, version: str = THUMB_VERSION) -> str:
    raw = f"{version}|{int(vpk_size)}|{int(vpk_mtime_ns)}".encode("utf-8")
    return hashlib.sha256(raw).hexdigest()[:24]


def resolve_build_key(*, vpk_path=None, vpk_size: int | None = None,
                      vpk_mtime_ns: int | None = None,
                      build_key: str | None = None) -> str:
    if build_key:
        return str(build_key).strip()
    if vpk_size is not None and vpk_mtime_ns is not None:
        return build_hash(vpk_size, vpk_mtime_ns)
    if vpk_path is not None:
        try:
            resolved = vpk_models.resolve_vpk(vpk_path)
            if resolved is not None:
                size, mtime_ns = vpk_models.vpk_fingerprint(resolved)
                return build_hash(size, mtime_ns)
        except OSError:
            pass
    return hashlib.sha256(f"{THUMB_VERSION}|offline".encode("utf-8")).hexdigest()[:24]


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
        os.replace(temporary, path)
    finally:
        try:
            if os.path.exists(temporary):
                os.unlink(temporary)
        except OSError:
            pass


def _path_lock(path: Path) -> threading.Lock:
    digest = hashlib.sha1(str(path).casefold().encode("utf-8")).digest()
    return _PATH_LOCKS[digest[0] & 63]


def ensure_particle_thumbnail_build(cache_dir=None, *, vpk_path=None,
                                    vpk_size: int | None = None,
                                    vpk_mtime_ns: int | None = None,
                                    build_key: str | None = None) -> tuple[str, int]:
    """Ensure ``thumbs/particles`` matches the current VPK build key.

    When the build key changes (a Deadlock update or renderer version bump),
    only ``*.png`` tiles inside ``thumbs/particles/`` are removed; model,
    light, and hero portrait tiles are never touched.

    Returns ``(active_build_key, invalidated_png_count)``.
    """
    expected = resolve_build_key(vpk_path=vpk_path, vpk_size=vpk_size,
                                 vpk_mtime_ns=vpk_mtime_ns, build_key=build_key)
    folder = thumbs_dir(cache_dir)
    stamp = folder / BUILD_STAMP_NAME
    try:
        if stamp.read_text(encoding="ascii").strip() == expected:
            return expected, 0
    except (OSError, UnicodeDecodeError):
        pass
    with _BUILD_GUARD:
        try:
            if stamp.read_text(encoding="ascii").strip() == expected:
                return expected, 0
        except (OSError, UnicodeDecodeError):
            pass
        removed = 0
        try:
            stale = [entry for entry in folder.glob("*.png") if entry.is_file()]
        except OSError:
            stale = []
        for entry in stale:
            try:
                entry.unlink()
                removed += 1
            except OSError:
                pass
        _atomic_write(stamp, (expected + "\n").encode("ascii"))
        return expected, removed


def _clamp_byte(value: float) -> int:
    return max(0, min(255, int(round(value))))


def _is_usable_color(rgb: tuple[int, int, int]) -> bool:
    r, g, b = rgb
    if max(r, g, b) < 24:
        return False
    return not (r >= 252 and g >= 252 and b >= 252)


def _brighten(rgb: tuple[int, int, int], factor: float = 1.35) -> tuple[int, int, int]:
    r, g, b = rgb
    return (
        _clamp_byte(min(255.0, r * factor + 32.0)),
        _clamp_byte(min(255.0, g * factor + 32.0)),
        _clamp_byte(min(255.0, b * factor + 32.0)),
    )


def _extract_payload_colors(payload: bytes) -> list[tuple[int, int, int]]:
    chunk = payload[:_MAX_VPCF_SCAN_BYTES]
    colors: list[tuple[int, int, int]] = []
    for match in _KV3_COLOR_RE.finditer(chunk):
        r, g, b = int(match.group(1)), int(match.group(2)), int(match.group(3))
        if 0 <= r <= 255 and 0 <= g <= 255 and 0 <= b <= 255:
            rgb = (r, g, b)
            if _is_usable_color(rgb) and rgb not in colors:
                colors.append(rgb)
                if len(colors) >= 4:
                    return colors
    for match in _KV3_FLOAT_COLOR_RE.finditer(chunk):
        r = _clamp_byte(float(match.group(1)) * 255.0)
        g = _clamp_byte(float(match.group(2)) * 255.0)
        b = _clamp_byte(float(match.group(3)) * 255.0)
        rgb = (r, g, b)
        if _is_usable_color(rgb) and rgb not in colors:
            colors.append(rgb)
            if len(colors) >= 4:
                return colors
    return colors


def parse_vpcf_metadata(payload: bytes | None, vpcf_path: str = "",
                        category: str = "") -> ParticleVisualMeta:
    cat = category or (vpk_particles.category_for(vpcf_path) if vpcf_path else "")
    primary, secondary = _CATEGORY_PALETTES.get(cat, _DEFAULT_PALETTE)
    shape = "burst"
    lowered = str(vpcf_path or "").casefold()
    for keywords, kw_shape, kw_primary, kw_secondary in _KEYWORD_STYLES:
        if any(word in lowered for word in keywords):
            shape = kw_shape
            primary, secondary = kw_primary, kw_secondary
            break

    hints: list[str] = []
    has_payload_colors = False
    if payload:
        chunk = payload[:_MAX_VPCF_SCAN_BYTES]
        for token, op_shape, hint in _OPERATOR_HINTS:
            if token in chunk:
                hints.append(hint)
                if len(hints) == 1:
                    shape = op_shape
        extracted = _extract_payload_colors(chunk)
        if extracted:
            has_payload_colors = True
            primary = extracted[0]
            secondary = extracted[1] if len(extracted) > 1 else _brighten(primary)

    seed = hashlib.sha1(lowered.encode("utf-8")).digest()
    density = 0.45 + (seed[0] / 255.0) * 0.45 + (0.08 if hints else 0.0)
    return ParticleVisualMeta(
        primary_rgb=primary,
        secondary_rgb=secondary,
        shape=shape,
        density=min(1.0, density),
        has_payload_colors=has_payload_colors,
        emitter_hints=tuple(hints),
    )


def _png_chunk(kind: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(kind + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", crc)


def _encode_png_rgba(width: int, height: int, rgba: bytes) -> bytes:
    stride = width * 4
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        start = y * stride
        rows.extend(rgba[start:start + stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(rows), level=6)
    return (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def _blend_add(buf: bytearray, size: int, x: int, y: int,
               rgb: tuple[int, int, int], alpha: float) -> None:
    if alpha <= 0.0 or not (0 <= x < size and 0 <= y < size):
        return
    offset = (y * size + x) * 4
    a = min(1.0, alpha)
    buf[offset] = min(255, int(buf[offset] + rgb[0] * a))
    buf[offset + 1] = min(255, int(buf[offset + 1] + rgb[1] * a))
    buf[offset + 2] = min(255, int(buf[offset + 2] + rgb[2] * a))
    buf[offset + 3] = 255


def _stamp_glow(buf: bytearray, size: int, cx: float, cy: float, radius: float,
                rgb: tuple[int, int, int], intensity: float, falloff: float = 2.0) -> None:
    if radius <= 0.5 or intensity <= 0.0:
        return
    x0 = max(1, int(math.floor(cx - radius)))
    x1 = min(size - 2, int(math.ceil(cx + radius)))
    y0 = max(1, int(math.floor(cy - radius)))
    y1 = min(size - 2, int(math.ceil(cy + radius)))
    inv_r = 1.0 / radius
    for y in range(y0, y1 + 1):
        dy = (y - cy) * inv_r
        dy2 = dy * dy
        for x in range(x0, x1 + 1):
            dx = (x - cx) * inv_r
            d2 = dx * dx + dy2
            if d2 >= 1.0:
                continue
            w = (1.0 - math.sqrt(d2)) ** falloff
            _blend_add(buf, size, x, y, rgb, w * intensity)


def _stamp_segment(buf: bytearray, size: int, x0: float, y0: float, x1: float, y1: float,
                   thickness: float, rgb: tuple[int, int, int], intensity: float) -> None:
    steps = max(4, int(math.hypot(x1 - x0, y1 - y0) * 1.1))
    for i in range(steps + 1):
        t = i / steps
        _stamp_glow(buf, size, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t,
                    thickness, rgb, intensity, falloff=1.7)


def _stamp_glow_np(buf, size: int, cx: float, cy: float, radius: float,
                   rgb, intensity: float, falloff: float = 2.0) -> None:
    if radius <= 0.5 or intensity <= 0.0:
        return
    x0 = max(1, int(math.floor(cx - radius)))
    x1 = min(size - 2, int(math.ceil(cx + radius)))
    y0 = max(1, int(math.floor(cy - radius)))
    y1 = min(size - 2, int(math.ceil(cy + radius)))
    if x0 > x1 or y0 > y1:
        return
    inv_r = _np.float32(1.0 / radius)
    dy = (_Y_1D[y0:y1 + 1] - _np.float32(cy)) * inv_r
    dx = (_X_1D[:, x0:x1 + 1] - _np.float32(cx)) * inv_r
    d2 = dx * dx + dy * dy
    _np.minimum(d2, _np.float32(1.0), out=d2)
    _np.sqrt(d2, out=d2)
    w = _np.subtract(_np.float32(1.0), d2, out=d2)
    if falloff == 2.0:
        w *= w
    else:
        _np.power(w, _np.float32(falloff), out=w)
    w *= _np.float32(intensity)
    _np.minimum(w, _np.float32(1.0), out=w)
    sub = buf[y0:y1 + 1, x0:x1 + 1]
    sub += w[:, :, None] * rgb
    _np.minimum(sub, _np.float32(255.0), out=sub)


def _stamp_segment_np(buf, size: int, x0: float, y0: float, x1: float, y1: float,
                      thickness: float, rgb, intensity: float) -> None:
    if thickness <= 0.5 or intensity <= 0.0:
        return
    bx0 = max(1, int(math.floor(min(x0, x1) - thickness)))
    bx1 = min(size - 2, int(math.ceil(max(x0, x1) + thickness)))
    by0 = max(1, int(math.floor(min(y0, y1) - thickness)))
    by1 = min(size - 2, int(math.ceil(max(y0, y1) + thickness)))
    if bx0 > bx1 or by0 > by1:
        return
    vx = _np.float32(x1 - x0)
    vy = _np.float32(y1 - y0)
    seg_len2 = float(vx * vx + vy * vy)
    px = _X_1D[:, bx0:bx1 + 1] - _np.float32(x0)
    py = _Y_1D[by0:by1 + 1] - _np.float32(y0)
    if seg_len2 > 1e-6:
        t = (px * vx + py * vy) * _np.float32(1.0 / seg_len2)
        _np.clip(t, _np.float32(0.0), _np.float32(1.0), out=t)
        dx = px - t * vx
        dy = py - t * vy
    else:
        dx = px
        dy = py
    inv_r = _np.float32(1.0 / thickness)
    d2 = (dx * dx + dy * dy) * (inv_r * inv_r)
    _np.minimum(d2, _np.float32(1.0), out=d2)
    _np.sqrt(d2, out=d2)
    w = _np.subtract(_np.float32(1.0), d2, out=d2)
    _np.power(w, _np.float32(1.7), out=w)
    gain = min(1.0, intensity * (1.2 + thickness * 0.28))
    w *= _np.float32(gain)
    _np.minimum(w, _np.float32(1.0), out=w)
    sub = buf[by0:by1 + 1, bx0:bx1 + 1]
    sub += w[:, :, None] * rgb
    _np.minimum(sub, _np.float32(255.0), out=sub)


def _encode_png_rgb_np(rgb_buf) -> bytes:
    size = rgb_buf.shape[0]
    raw = _PNG_TEMPLATE_NP.copy()
    u8 = rgb_buf.astype(_np.uint8)
    raw[:, 1::4] = u8[:, :, 0]
    raw[:, 2::4] = u8[:, :, 1]
    raw[:, 3::4] = u8[:, :, 2]
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    idat = zlib.compress(raw.tobytes(), level=1)
    return (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def render_particle_thumbnail(vpcf_path: str, category: str = "", *,
                              payload: bytes | None = None,
                              vpk_path=None) -> bytes:
    canonical = canonical_particle_path(vpcf_path)
    data = payload
    if data is None and vpk_path is not None:
        data = _read_vpcf_payload(vpk_path, canonical)
    meta = parse_vpcf_metadata(data, canonical, category)
    digest = hashlib.sha1(canonical.casefold().encode("utf-8")).digest()

    size = THUMB_SIZE
    use_np = _BASE_RGB_NP is not None and size == THUMB_SIZE
    if use_np:
        buf = _BASE_RGB_NP.copy()
        glow = _stamp_glow_np
        segment = _stamp_segment_np
    else:
        buf = bytearray(size * size * 4)
        for y in range(size):
            t = y / max(1, size - 1)
            br = int(_PANEL_TOP[0] + (_PANEL_BOTTOM[0] - _PANEL_TOP[0]) * t)
            bg = int(_PANEL_TOP[1] + (_PANEL_BOTTOM[1] - _PANEL_TOP[1]) * t)
            bb = int(_PANEL_TOP[2] + (_PANEL_BOTTOM[2] - _PANEL_TOP[2]) * t)
            row_off = y * size * 4
            for x in range(size):
                off = row_off + x * 4
                if x == 0 or y == 0 or x == size - 1 or y == size - 1:
                    buf[off], buf[off + 1], buf[off + 2], buf[off + 3] = _EDGE[0], _EDGE[1], _EDGE[2], 255
                else:
                    buf[off], buf[off + 1], buf[off + 2], buf[off + 3] = br, bg, bb, 255
        glow = _stamp_glow
        segment = _stamp_segment

    cx = size * 0.5
    cy = size * 0.5
    primary = _np.array(meta.primary_rgb, dtype=_np.float32) if use_np else meta.primary_rgb
    secondary = _np.array(meta.secondary_rgb, dtype=_np.float32) if use_np else meta.secondary_rgb
    phase = (digest[1] / 255.0) * math.tau

    glow(buf, size, cx, cy, 42.0, primary, 0.28, falloff=1.8)

    if meta.shape == "ring":
        ring_r = 25.0 + (digest[2] / 255.0) * 6.0
        dots = 28
        for i in range(dots):
            a = phase + (i / dots) * math.tau
            px = cx + math.cos(a) * ring_r
            py = cy + math.sin(a) * ring_r * 0.78
            glow(buf, size, px, py, 7.0, primary, 0.48, falloff=1.9)
            if i % 3 == 0:
                glow(buf, size, px, py, 3.6, secondary, 0.65, falloff=1.5)
        glow(buf, size, cx, cy, 14.0, secondary, 0.55, falloff=2.2)
    elif meta.shape == "beam":
        angle = -0.55 + ((digest[2] / 255.0) - 0.5) * 0.55
        dx, dy = math.cos(angle) * 34.0, math.sin(angle) * 34.0
        pts = [(cx - dx, cy - dy)]
        for i in range(1, 5):
            u = i / 5.0
            jitter = (((digest[3 + i] / 255.0) - 0.5) * 14.0)
            pts.append((cx - dx + 2.0 * dx * u - math.sin(angle) * jitter,
                        cy - dy + 2.0 * dy * u + math.cos(angle) * jitter))
        pts.append((cx + dx, cy + dy))
        for a_pt, b_pt in zip(pts, pts[1:]):
            segment(buf, size, a_pt[0], a_pt[1], b_pt[0], b_pt[1], 7.5, primary, 0.34)
            segment(buf, size, a_pt[0], a_pt[1], b_pt[0], b_pt[1], 2.8, secondary, 0.72)
        glow(buf, size, pts[0][0], pts[0][1], 9.0, secondary, 0.6)
        glow(buf, size, pts[-1][0], pts[-1][1], 9.0, secondary, 0.6)
    elif meta.shape == "flame":
        for i in range(9):
            u = i / 8.0
            sway = math.sin(phase + u * 4.2) * (6.0 * u)
            py = size * 0.74 - u * 48.0
            rad = (1.0 - u * 0.65) * 19.0
            col = primary if u < 0.55 else secondary
            glow(buf, size, cx + sway, py, rad, col, 0.45 * (1.0 - u * 0.35), falloff=1.7)
        for i in range(6):
            ex = cx + (((digest[4 + i] / 255.0) - 0.5) * 38.0)
            ey = size * 0.22 + (digest[10 + i] / 255.0) * 44.0
            glow(buf, size, ex, ey, 3.2, secondary, 0.75, falloff=1.6)
    elif meta.shape == "smoke":
        for i in range(10):
            a = phase + i * 0.72
            dist = 6.0 + (digest[2 + i] / 255.0) * 20.0
            px = cx + math.cos(a) * dist
            py = cy + math.sin(a) * dist * 0.85
            rad = 14.0 + (digest[12 + (i % 6)] / 255.0) * 12.0
            col = primary if i % 2 == 0 else secondary
            glow(buf, size, px, py, rad, col, 0.24, falloff=1.5)
    elif meta.shape == "trail":
        pts = []
        for i in range(8):
            u = i / 7.0
            tx = 16.0 + u * 64.0
            ty = cy + math.sin(phase + u * 3.8) * 18.0
            pts.append((tx, ty))
        for i, (a_pt, b_pt) in enumerate(zip(pts, pts[1:])):
            w = 3.5 + (i / 7.0) * 5.5
            segment(buf, size, a_pt[0], a_pt[1], b_pt[0], b_pt[1], w, primary, 0.32)
            segment(buf, size, a_pt[0], a_pt[1], b_pt[0], b_pt[1], w * 0.45, secondary, 0.55)
        glow(buf, size, pts[-1][0], pts[-1][1], 11.0, secondary, 0.8)
    elif meta.shape == "orb":
        glow(buf, size, cx, cy, 26.0, primary, 0.72, falloff=1.8)
        glow(buf, size, cx - 3.0, cy - 3.0, 14.0, secondary, 0.85, falloff=1.6)
        for i in range(6):
            a = phase + (i / 6.0) * math.tau
            glow(buf, size, cx + math.cos(a) * 28.0, cy + math.sin(a) * 28.0,
                 4.0, secondary, 0.65, falloff=1.6)
    elif meta.shape == "spark":
        rays = 8 + (digest[2] % 5)
        for i in range(rays):
            a = phase + (i / rays) * math.tau
            length = 16.0 + (digest[3 + (i % 12)] / 255.0) * 20.0
            segment(buf, size, cx, cy, cx + math.cos(a) * length, cy + math.sin(a) * length,
                    3.6, primary, 0.38)
            glow(buf, size, cx + math.cos(a) * length, cy + math.sin(a) * length,
                 3.0, secondary, 0.78, falloff=1.5)
        glow(buf, size, cx, cy, 13.0, secondary, 0.88, falloff=1.8)
    else:
        count = int(10 + meta.density * 8)
        for i in range(count):
            a = phase + (i / count) * math.tau + ((digest[i % 16] / 255.0) - 0.5) * 0.4
            dist = 8.0 + (digest[(i * 3 + 2) % 20] / 255.0) * 26.0
            rad = 4.5 + (digest[(i * 5 + 1) % 20] / 255.0) * 8.0
            col = primary if i % 3 else secondary
            glow(buf, size, cx + math.cos(a) * dist, cy + math.sin(a) * dist,
                 rad, col, 0.52, falloff=1.8)
        glow(buf, size, cx, cy, 15.0, secondary, 0.72, falloff=2.0)

    if use_np:
        return _encode_png_rgb_np(buf)
    return _encode_png_rgba(size, size, bytes(buf))


def _read_vpcf_payload(vpk_path, canonical_vpcf: str) -> bytes | None:
    if vpk_path is None:
        return None
    try:
        compiled = canonical_vpcf if canonical_vpcf.endswith("_c") else canonical_vpcf + "_c"
        return vpk_models.read_vpk_asset_prefix(
            vpk_path, compiled, max_bytes=_MAX_VPCF_SCAN_BYTES, stock_only=True)
    except (OSError, ValueError):
        return None


def _prune_particle_thumbs(folder: Path) -> int:
    try:
        entries = [entry for entry in folder.iterdir()
                   if entry.is_file() and entry.suffix.casefold() == ".png"]
    except OSError:
        return 0
    excess = len(entries) - MAX_CACHED_THUMBNAILS
    if excess <= 0:
        return 0
    aged = []
    for entry in entries:
        try:
            aged.append((entry.stat().st_mtime_ns, entry))
        except OSError:
            continue
    aged.sort(key=lambda item: item[0])
    removed = 0
    for _stamp, entry in aged[:excess]:
        try:
            entry.unlink()
            removed += 1
        except OSError:
            pass
    return removed


def _maybe_prune_particle_thumbs(folder: Path) -> int:
    key = str(folder).casefold()
    with _PRUNE_LOCK:
        count = _PRUNE_COUNTS.get(key, 0) + 1
        if count < _PRUNE_INTERVAL:
            _PRUNE_COUNTS[key] = count
            return 0
        _PRUNE_COUNTS[key] = 0
    return _prune_particle_thumbs(folder)


def ensure_particle_thumbnail(vpcf_path: str, category: str = "", *,
                              cache_dir=None, vpk_path=None,
                              payload: bytes | None = None,
                              build_key: str | None = None) -> Path:
    canonical = canonical_particle_path(vpcf_path)
    ensure_particle_thumbnail_build(cache_dir, vpk_path=vpk_path, build_key=build_key)
    path = thumbnail_path(canonical, cache_dir)
    try:
        if path.stat().st_size > 8:
            return path
    except OSError:
        pass
    with _path_lock(path):
        try:
            if path.stat().st_size > 8:
                return path
        except OSError:
            pass
        png = render_particle_thumbnail(canonical, category, payload=payload, vpk_path=vpk_path)
        _atomic_write(path, png)
        _maybe_prune_particle_thumbs(path.parent)
    return path


class ParticleThumbnailQueue:

    def __init__(self, *, cache_dir=None, vpk_path=None, build_key: str | None = None,
                 max_pending: int = 256, name: str = "dolly-particle-thumbs"):
        self.cache_dir = cache_dir
        self.vpk_path = vpk_path
        self.build_key = build_key
        verified_key, _removed = ensure_particle_thumbnail_build(
            cache_dir, vpk_path=vpk_path, build_key=build_key
        )
        self._verified_build_key = verified_key
        self._verified_vpk_path = vpk_path
        self._queue: queue.Queue = queue.Queue(maxsize=max(1, int(max_pending)))
        self._pending: set[str] = set()
        self._guard = threading.Lock()
        self._stop = threading.Event()
        self._started = False
        self._thread = threading.Thread(target=self._run, name=name, daemon=True)

    def start(self) -> "ParticleThumbnailQueue":
        with self._guard:
            if not self._started and not self._stop.is_set():
                self._started = True
                self._thread.start()
        return self

    def submit(self, vpcf_path: str, category: str = "") -> bool:
        if not isinstance(vpcf_path, str) or not vpcf_path or self._stop.is_set():
            return False
        try:
            canonical = canonical_particle_path(vpcf_path)
        except ValueError:
            return False
        if self.vpk_path != self._verified_vpk_path:
            self._verified_build_key, _ = ensure_particle_thumbnail_build(
                self.cache_dir, vpk_path=self.vpk_path, build_key=self.build_key
            )
            self._verified_vpk_path = self.vpk_path
        path = thumbnail_path(canonical, self.cache_dir)
        try:
            if path.stat().st_size > 8:
                return False
        except OSError:
            pass
        key = str(path).casefold()
        with self._guard:
            if self._stop.is_set() or key in self._pending:
                return False
            try:
                self._queue.put_nowait((canonical, category))
            except queue.Full:
                return False
            self._pending.add(key)
            if not self._started:
                self._started = True
                self._thread.start()
        return True

    def request(self, rows: Iterable) -> int:
        count = 0
        for row in rows:
            path = getattr(row, "path", None)
            category = getattr(row, "category", "")
            if path is None and isinstance(row, (tuple, list)) and len(row) == 2:
                path, category = row
            if path and self.submit(str(path), str(category)):
                count += 1
        return count

    def empty(self) -> bool:
        with self._guard:
            return not self._pending

    def wait_idle(self, timeout: float = 10.0) -> bool:
        import time
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.empty():
                return True
            time.sleep(0.01)
        return self.empty()

    def close(self, wait: bool = True) -> None:
        self._stop.set()
        try:
            self._queue.put_nowait(None)
        except queue.Full:
            pass
        if wait and self._thread.is_alive():
            self._thread.join(timeout=5.0)

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                item = self._queue.get(timeout=0.25)
            except queue.Empty:
                continue
            try:
                if item is None:
                    return
                canonical, category = item
                ensure_particle_thumbnail(
                    canonical, category, cache_dir=self.cache_dir,
                    vpk_path=self.vpk_path, build_key=self.build_key)
            except Exception:
                LOG.debug("Particle thumbnail render failed", exc_info=True)
            finally:
                if item is not None:
                    canonical, _category = item
                    path = thumbnail_path(canonical, self.cache_dir)
                    with self._guard:
                        self._pending.discard(str(path).casefold())
                self._queue.task_done()


_QUEUE: ParticleThumbnailQueue | None = None
_QUEUE_GUARD = threading.Lock()


def shared_queue(*, cache_dir=None, vpk_path=None,
                 build_key: str | None = None) -> ParticleThumbnailQueue:
    global _QUEUE
    with _QUEUE_GUARD:
        if _QUEUE is None:
            _QUEUE = ParticleThumbnailQueue(
                cache_dir=cache_dir, vpk_path=vpk_path, build_key=build_key)
        else:
            if vpk_path is not None:
                _QUEUE.vpk_path = vpk_path
            if build_key is not None:
                _QUEUE.build_key = build_key
        return _QUEUE


def request_particle_thumbnails(rows: Iterable, *, cache_dir=None, vpk_path=None,
                                build_key: str | None = None) -> int:
    return shared_queue(cache_dir=cache_dir, vpk_path=vpk_path,
                        build_key=build_key).request(rows)


__all__ = [
    "BUILD_STAMP_NAME",
    "MAX_CACHED_THUMBNAILS",
    "PARTICLE_THUMBS_SUBDIR",
    "PNG_SIGNATURE",
    "ParticleThumbnailQueue",
    "ParticleVisualMeta",
    "THUMB_SIZE",
    "THUMB_VERSION",
    "build_hash",
    "canonical_particle_path",
    "ensure_particle_thumbnail",
    "ensure_particle_thumbnail_build",
    "parse_vpcf_metadata",
    "render_particle_thumbnail",
    "request_particle_thumbnails",
    "resolve_build_key",
    "shared_queue",
    "thumb_name",
    "thumb_relpath",
    "thumbnail_path",
    "thumbs_dir",
]
