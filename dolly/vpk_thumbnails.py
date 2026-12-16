"""Lazy offline thumbnails for the Scene sandbox model browser and light tiles.

Every thumbnail is a 96 x 96 RGBA PNG written atomically to
``%LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox\\thumbs\\<sha1_16>.png``
(the stem is the model path's SHA-1, exactly what ``vpk_models.idx`` names).
The light tiles live under ``thumbs/lights/<type>.png``.

The preferred renderer decodes the stock ``.vmdl_c`` mesh offline through
``DollyNative.dll``'s self-contained ``dolly_render_vmdl_thumbnail`` C ABI
(no Direct3D, no game modules, no Pillow). When a payload is unavailable or
contains no renderable geometry, a pure-Python fallback (``zlib`` + ``struct``)
draws a deterministic category-tinted isometric silhouette (optionally sized
from bounded textual bounds).

Scrolling never blocks the UI: :class:`ThumbnailQueue` renders on one daemon
thread, drops duplicate requests and is bounded.
"""
from __future__ import annotations

from collections import OrderedDict
from collections.abc import Iterable
import ctypes
import hashlib
import logging
import math
import os
from pathlib import Path, PurePosixPath
import queue
import re
import struct
import tempfile
import threading
import zlib

from .vpk_models import THUMBS_DIR, thumb_name

LOG = logging.getLogger("dolly.vpk_thumbnails")

THUMB_SIZE = 96
SUPERSAMPLE = 2
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"

LIGHT_TYPES = ("omni", "spot", "directional", "ortho", "barn")
LIGHT_LABELS = {
    "omni": "Omni",
    "spot": "Spot",
    "directional": "Directional",
    "ortho": "Ortho",
    "barn": "Barn",
}
LIGHT_TYPE_LABELS = tuple(LIGHT_LABELS[name] for name in LIGHT_TYPES)
LIGHT_LABEL_TO_TYPE = {label: name for name, label in LIGHT_LABELS.items()}
LIGHT_TYPE_INDEX = {name: index for index, name in enumerate(LIGHT_TYPES)}

# Kara's desktop palette, pre-mixed for opaque PNG pixels.
_PANEL_TOP = (21, 23, 27)
_PANEL_BOTTOM = (15, 16, 18)
_EDGE = (41, 41, 45)
_LIGHT_INK = (232, 200, 121)
_CATEGORY_TINTS = {
    "Props": (47, 92, 183),
    "Street": (60, 143, 138),
    "Architecture": (90, 107, 138),
    "Vehicles": (176, 138, 62),
    "Foliage": (79, 138, 79),
    "Misc": (122, 90, 154),
    "Characters": (178, 86, 92),
}
_BOUNDS_LIMIT_BYTES = 8 * 1024 * 1024
# The thumbnail folder is bounded: the oldest model tiles are dropped once it
# holds more than this many PNGs. Light tiles are never evicted.
MAX_CACHED_THUMBNAILS = 4096
_NUMBER = re.compile(rb"[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?")

# Bump when the model renderer changes; ensure_model_thumbnail_version clears
# the old model tiles (never thumbs/lights/*.png) before the first new render.
THUMB_VERSION = "v4-characters-3d-1"
THUMB_VERSION_NAME = ".thumb_version"
THUMB_REFRESH_NAME = ".thumb_refresh"
_VERSION_GUARD = threading.Lock()
_MAX_NATIVE_PAYLOAD_BYTES = 96 * 1024 * 1024
_VMAT_PREFIX_BYTES = 32 * 1024
_VTEX_MIP_PREFIX_BYTES = 48 * 1024
_VTEX_CARD_PREFIX_BYTES = 200 * 1024
_VTEX_TARGET_MIP = 128
_VMAT_CACHE_LIMIT = 1024
_VTEX_CACHE_LIMIT = 256

_NATIVE_RENDERER = None
_NATIVE_FUNCS: dict[str, object] = {}
_NATIVE_LIBRARY = None
_NATIVE_LOADED = False
_NATIVE_GUARD = threading.Lock()

_TEX_CACHE_GUARD = threading.Lock()
_VMAT_COLOR_CACHE: OrderedDict[tuple[str, str], tuple[str, tuple[float, float, float]] | None] = OrderedDict()
_VTEX_MIP_CACHE: OrderedDict[tuple[str, str], tuple[int, int, bytes] | None] = OrderedDict()

# Exact hero character model stem -> Panorama hero portrait card stem
# (`panorama/images/heroes/<stem>_card_psd.vtex_c` or `*_sm_psd.vtex_c`).
# Weapons, turrets, pigeons and other sub-props under models/heroes_* are
# deliberately excluded so they render as textured 3D models.
_HERO_CARD_STEMS = {
    "abrams": "bull",
    "archer": "archer",
    "archer_v2": "archer",
    "artist": "artist",
    "astro": "astro",
    "atlas_detective": "bull",
    "baba": "baba",
    "bebop": "bebop",
    "boho": "hornet",
    "bookworm": "bookworm",
    "chessmaster": "chessmaster",
    "chrono": "chrono",
    "deadpack": "deadpack",
    "digger": "digger",
    "doorman": "doorman",
    "drifter": "drifter",
    "dynamo": "sumo",
    "engineer": "engineer",
    "familiar": "familiar",
    "familiar_wip": "familiar",
    "fencer": "fencer",
    "fortuna": "fortuna",
    "frank": "frank",
    "geist": "spectre",
    "gen_man": "trapper",
    "ghost": "spectre",
    "gigawatt_prisoner": "gigawatt",
    "graffiti_girl": "graf",
    "haze": "haze",
    "hornet": "hornet",
    "inferno": "inferno",
    "ivy": "tengu",
    "kelvin": "kelvin",
    "lash": "lash",
    "magician": "magician",
    "mcginnis": "engineer",
    "mirage": "mirage",
    "nano": "nano",
    "necro": "necro",
    "nurse": "nurse",
    "operative": "operative",
    "pocket": "synth",
    "priest": "priest",
    "prof_dynamo": "sumo",
    "punkgoat": "punkgoat",
    "ratking": "ratking",
    "shiv": "shiv",
    "synth": "synth",
    "tengu": "tengu",
    "unicorn": "unicorn",
    "vampirebat": "vampirebat",
    "viper": "kali",
    "viscous": "viscous",
    "warden": "warden",
    "werewolf": "werewolf",
    "werewolf_transform": "werewolf_wolf",
    "wraith": "wraith",
    "wrecker": "wrecker",
    "yamato": "yamato",
}


class _MaterialTextureC(ctypes.Structure):
    _fields_ = [
        ("material", ctypes.c_char_p),
        ("rgba", ctypes.POINTER(ctypes.c_uint8)),
        ("width", ctypes.c_uint32),
        ("height", ctypes.c_uint32),
        ("tint", ctypes.c_float * 3),
    ]


def clear_texture_caches() -> None:
    """Clear the in-memory material and low-mip texture LRU caches (tests)."""
    with _TEX_CACHE_GUARD:
        _VMAT_COLOR_CACHE.clear()
        _VTEX_MIP_CACHE.clear()


def _native_dll_candidates() -> tuple[Path, ...]:
    from .runtime import application_root, resource_root
    relative = Path("native") / "bin" / "win64" / "DollyNative.dll"
    roots: list[Path] = []
    for root in (resource_root(), application_root()):
        resolved = Path(root).resolve()
        if resolved not in roots:
            roots.append(resolved)
    return tuple(root / relative for root in roots)


def _native_renderer():
    """``dolly_render_vmdl_thumbnail`` from the shipped helper, or ``None``."""
    global _NATIVE_RENDERER, _NATIVE_LIBRARY, _NATIVE_LOADED
    with _NATIVE_GUARD:
        if _NATIVE_LOADED:
            return _NATIVE_RENDERER
        _NATIVE_LOADED = True
        loader = getattr(ctypes, "WinDLL", None)
        if loader is None:
            return None
        try:
            dll = next((candidate for candidate in _native_dll_candidates()
                        if candidate.is_file() and not candidate.is_symlink()),
                       None)
            if dll is None:
                return None
            library = loader(str(dll.resolve()), use_last_error=True,
                             winmode=0x1100)
            function = library.dolly_render_vmdl_thumbnail
            function.argtypes = [
                ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                ctypes.c_uint32, ctypes.c_uint32,
                ctypes.POINTER(ctypes.c_uint8)]
            function.restype = ctypes.c_int
            _NATIVE_LIBRARY = library
            _NATIVE_RENDERER = function
            # Optional textured-thumbnail & hero-card exports (graceful if older DLL).
            try:
                fn_mats = library.dolly_extract_vmdl_materials
                fn_mats.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                                    ctypes.c_char_p, ctypes.c_size_t]
                fn_mats.restype = ctypes.c_int

                fn_vmat = library.dolly_extract_vmat_color
                fn_vmat.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                                    ctypes.c_char_p, ctypes.c_size_t,
                                    ctypes.POINTER(ctypes.c_float)]
                fn_vmat.restype = ctypes.c_int

                fn_vtex = library.dolly_decode_vtex_mip
                fn_vtex.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                                    ctypes.c_uint32,
                                    ctypes.POINTER(ctypes.c_uint32),
                                    ctypes.POINTER(ctypes.c_uint32),
                                    ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t]
                fn_vtex.restype = ctypes.c_int

                fn_tex = library.dolly_render_vmdl_thumbnail_textured
                fn_tex.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                                   ctypes.POINTER(_MaterialTextureC), ctypes.c_size_t,
                                   ctypes.c_uint32, ctypes.c_uint32,
                                   ctypes.POINTER(ctypes.c_uint8)]
                fn_tex.restype = ctypes.c_int

                fn_card = library.dolly_render_vtex_card
                fn_card.argtypes = [ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                                    ctypes.c_uint32, ctypes.c_uint32,
                                    ctypes.POINTER(ctypes.c_uint8)]
                fn_card.restype = ctypes.c_int

                _NATIVE_FUNCS["materials"] = fn_mats
                _NATIVE_FUNCS["vmat"] = fn_vmat
                _NATIVE_FUNCS["vtex"] = fn_vtex
                _NATIVE_FUNCS["textured"] = fn_tex
                _NATIVE_FUNCS["card"] = fn_card
            except AttributeError:
                pass
        except (OSError, AttributeError, ImportError, ValueError):
            LOG.debug("The native model thumbnail renderer is unavailable",
                      exc_info=True)
        return _NATIVE_RENDERER


def _lru_get(cache: OrderedDict, key):
    with _TEX_CACHE_GUARD:
        if key in cache:
            cache.move_to_end(key)
            return True, cache[key]
    return False, None


def _lru_put(cache: OrderedDict, key, value, limit: int) -> None:
    with _TEX_CACHE_GUARD:
        cache[key] = value
        cache.move_to_end(key)
        while len(cache) > limit:
            cache.popitem(last=False)


def _hero_portrait_candidates(model: str) -> tuple[str, ...]:
    """Stock Panorama portrait `.vtex_c` candidates for a playable hero model."""
    from . import vpk_models
    lower = vpk_models.canonical_model_path(model).replace("\\", "/").casefold()
    if not (lower.startswith("models/heroes_wip/") or lower.startswith("models/heroes_staging/")):
        return ()
    stem = PurePosixPath(lower).name
    for suffix in (".vmdl_c", ".vmdl"):
        if stem.endswith(suffix):
            stem = stem[:-len(suffix)]
            break
    card = _HERO_CARD_STEMS.get(stem)
    if not card:
        return ()
    return (
        f"panorama/images/heroes/{card}_card_psd.vtex_c",
        f"panorama/images/heroes/{card}_sm_psd.vtex_c",
        f"panorama/images/heroes/{card}_sm_png.vtex_c",
    )


def _render_hero_card(model: str, vpk_path) -> bytes | None:
    """RGBA pixels from a stock Panorama hero portrait card, or ``None``."""
    if vpk_path is None:
        return None
    _native_renderer()
    fn_card = _NATIVE_FUNCS.get("card")
    if fn_card is None:
        return None
    candidates = _hero_portrait_candidates(model)
    if not candidates:
        return None
    from . import vpk_models
    for resource in candidates:
        raw = vpk_models.read_vpk_asset_prefix(
            vpk_path, resource, max_bytes=_VTEX_CARD_PREFIX_BYTES)
        if not raw or len(raw) < 64:
            continue
        try:
            src = (ctypes.c_uint8 * len(raw)).from_buffer_copy(raw)
            out = (ctypes.c_uint8 * (THUMB_SIZE * THUMB_SIZE * 4))()
            if fn_card(src, len(raw), THUMB_SIZE, THUMB_SIZE, out) == 1:
                pixels = bytes(out)
                if any(pixels[3::4]):
                    return pixels
        except (OSError, ValueError, TypeError):
            LOG.debug("Hero portrait card render failed for %s", resource, exc_info=True)
    return None


def _resolve_vmat_color(vpk_path, vpk_key: str, mat_path: str, *, stock_only: bool = False):
    """Cached ``(vtex_path, (r, g, b))`` for one compiled material, or ``None``."""
    fn_vmat = _NATIVE_FUNCS.get("vmat")
    if fn_vmat is None or not mat_path:
        return None
    cache_key = (vpk_key + ("|stock" if stock_only else ""), mat_path.replace("\\", "/").casefold())
    hit, cached = _lru_get(_VMAT_COLOR_CACHE, cache_key)
    if hit:
        return cached
    from . import vpk_models
    raw = vpk_models.read_vpk_asset_prefix(
        vpk_path, mat_path, max_bytes=_VMAT_PREFIX_BYTES, stock_only=stock_only)
    result = None
    if raw and len(raw) >= 16:
        try:
            src = (ctypes.c_uint8 * len(raw)).from_buffer_copy(raw)
            path_buf = ctypes.create_string_buffer(256)
            tint = (ctypes.c_float * 3)(1.0, 1.0, 1.0)
            if fn_vmat(src, len(raw), path_buf, 256, tint) == 1:
                tex_path = path_buf.value.decode("ascii", "ignore").strip()
                tint_rgb = (float(tint[0]), float(tint[1]), float(tint[2]))
                if tex_path or tint_rgb != (1.0, 1.0, 1.0):
                    result = (tex_path, tint_rgb)
        except (OSError, ValueError, TypeError):
            pass
    _lru_put(_VMAT_COLOR_CACHE, cache_key, result, _VMAT_CACHE_LIMIT)
    return result


def _decode_vtex_low_mip(vpk_path, vpk_key: str, vtex_path: str, *, stock_only: bool = False):
    """Cached ``(width, height, rgba_bytes)`` decoded from one low mip, or ``None``."""
    fn_vtex = _NATIVE_FUNCS.get("vtex")
    if fn_vtex is None or not vtex_path:
        return None
    cache_key = (vpk_key + ("|stock" if stock_only else ""), vtex_path.replace("\\", "/").casefold())
    hit, cached = _lru_get(_VTEX_MIP_CACHE, cache_key)
    if hit:
        return cached
    from . import vpk_models
    raw = vpk_models.read_vpk_asset_prefix(
        vpk_path, vtex_path, max_bytes=_VTEX_MIP_PREFIX_BYTES, stock_only=stock_only)
    result = None
    if raw and len(raw) >= 64:
        try:
            src = (ctypes.c_uint8 * len(raw)).from_buffer_copy(raw)
            out_w = ctypes.c_uint32(0)
            out_h = ctypes.c_uint32(0)
            cap = _VTEX_TARGET_MIP * _VTEX_TARGET_MIP * 4
            out_buf = (ctypes.c_uint8 * cap)()
            if fn_vtex(src, len(raw), _VTEX_TARGET_MIP,
                       ctypes.byref(out_w), ctypes.byref(out_h),
                       out_buf, cap) == 1 and out_w.value > 0 and out_h.value > 0:
                nbytes = int(out_w.value) * int(out_h.value) * 4
                result = (int(out_w.value), int(out_h.value), bytes(out_buf[:nbytes]))
        except (OSError, ValueError, TypeError):
            pass
    _lru_put(_VTEX_MIP_CACHE, cache_key, result, _VTEX_CACHE_LIMIT)
    return result


def _render_native(payload: bytes, *, vpk_path=None, stock_only: bool = False) -> bytes | None:
    """RGBA pixels from the native textured (or clay) mesh renderer, or ``None``."""
    function = _native_renderer()
    if function is None or not payload or len(payload) > _MAX_NATIVE_PAYLOAD_BYTES:
        return None
    try:
        source = (ctypes.c_uint8 * len(payload)).from_buffer_copy(payload)
        output = (ctypes.c_uint8 * (THUMB_SIZE * THUMB_SIZE * 4))()
        fn_mats = _NATIVE_FUNCS.get("materials")
        fn_tex = _NATIVE_FUNCS.get("textured")
        if vpk_path is not None and fn_mats is not None and fn_tex is not None:
            mat_buf = ctypes.create_string_buffer(4096)
            written = fn_mats(source, len(payload), mat_buf, 4096)
            if written > 0:
                materials = [m for m in mat_buf.value.decode("ascii", "ignore").splitlines() if m]
                vpk_key = str(Path(vpk_path)).casefold()
                c_entries = []
                keep_alive = []
                for mat in materials[:16]:
                    resolved = _resolve_vmat_color(vpk_path, vpk_key, mat, stock_only=stock_only)
                    if resolved is None:
                        continue
                    vtex_path, tint_rgb = resolved
                    mip = (_decode_vtex_low_mip(vpk_path, vpk_key, vtex_path, stock_only=stock_only)
                           if vtex_path else None)
                    entry = _MaterialTextureC()
                    mat_bytes = mat.encode("ascii", "ignore")
                    keep_alive.append(mat_bytes)
                    entry.material = mat_bytes
                    entry.tint[0], entry.tint[1], entry.tint[2] = tint_rgb
                    if mip is not None:
                        mw, mh, rgba = mip
                        rgba_arr = (ctypes.c_uint8 * len(rgba)).from_buffer_copy(rgba)
                        keep_alive.append(rgba_arr)
                        entry.rgba = rgba_arr
                        entry.width = mw
                        entry.height = mh
                    else:
                        entry.rgba = None
                        entry.width = 0
                        entry.height = 0
                    c_entries.append(entry)
                if c_entries:
                    arr = (_MaterialTextureC * len(c_entries))(*c_entries)
                    if fn_tex(source, len(payload), arr, len(c_entries),
                              THUMB_SIZE, THUMB_SIZE, output) == 1:
                        pixels = bytes(output)
                        if any(pixels[3::4]):
                            return pixels
        if function(source, len(payload), THUMB_SIZE, THUMB_SIZE, output) != 1:
            return None
        pixels = bytes(output)
    except (OSError, ValueError, TypeError):
        LOG.debug("Native model thumbnail rendering failed", exc_info=True)
        return None
    if not any(pixels[3::4]):
        return None
    return pixels


def ensure_model_thumbnail_version(cache_dir=None) -> Path:
    """Invalidate model tiles written by an older renderer once per cache.

    The version stamp lives beside the tiles. A missing/old stamp deletes only
    the top-level model PNGs; ``thumbs/lights`` and the light tiles are kept.
    """
    root = (Path(cache_dir) if cache_dir is not None else _default_cache_dir())
    folder = root / THUMBS_DIR
    stamp = folder / THUMB_VERSION_NAME
    try:
        if stamp.read_text(encoding="ascii").strip() == THUMB_VERSION:
            return stamp
    except (OSError, UnicodeDecodeError):
        pass
    with _VERSION_GUARD:
        try:
            if stamp.read_text(encoding="ascii").strip() == THUMB_VERSION:
                return stamp
        except (OSError, UnicodeDecodeError):
            pass
        try:
            stale = [entry for entry in folder.glob("*.png") if entry.is_file()]
        except OSError:
            stale = []
        for entry in stale:
            try:
                entry.unlink()
            except OSError:
                pass
        _atomic_write(stamp, (THUMB_VERSION + "\n").encode("ascii"))
    return stamp



def refresh_character_thumbnails(cache_dir=None, *, game_path=None, vpk_path=None) -> tuple[int, int]:
    """Clear cached 3D character previews so swapped VPK skins re-render cleanly.

    Returns ``(removed, queued)``. Never removes light tiles (``thumbs/lights``)
    or 2D Anim timeline portraits (``thumbs/portraits``). Writes a refresh stamp
    so a running in-game overlay drops stale DX11 textures and picks up the new
    renders automatically.
    """
    import time
    from . import vpk_models

    root = Path(cache_dir) if cache_dir is not None else _default_cache_dir()
    folder = root / THUMBS_DIR
    clear_texture_caches()

    character_models: set[str] = set()
    character_rows = []
    catalog = None
    try:
        catalog = vpk_models.read_cache(root)
    except Exception:
        catalog = None
    if catalog is not None:
        if vpk_path is None and catalog.vpk:
            vpk_path = catalog.vpk
        for row in getattr(catalog, "rows", ()):
            if getattr(row, "category", "") == "Characters" and getattr(row, "model", ""):
                character_models.add(row.model)
                character_rows.append(row)
    if not character_models:
        for base in getattr(vpk_models, "_CURRENT_HERO_PATHS", ()):
            character_models.add(f"{base}.vmdl")
            character_models.add(f"{base}.vmdl_c")
    if vpk_path is None and game_path:
        try:
            vpk_path = vpk_models.resolve_vpk(game_path)
        except Exception:
            vpk_path = None

    removed = 0
    for model in sorted(character_models):
        tile = thumbnail_path(model, root)
        try:
            if tile.is_file():
                tile.unlink()
                removed += 1
        except OSError:
            pass
    stamp = folder / THUMB_REFRESH_NAME
    try:
        folder.mkdir(parents=True, exist_ok=True)
        _atomic_write(stamp, f"{time.time_ns()}\n".encode("ascii"))
    except OSError:
        pass

    queued = 0
    if character_rows and vpk_path is not None:
        try:
            if cache_dir is None:
                queued = request_thumbnails(character_rows, cache_dir=root, vpk_path=vpk_path)
            else:
                q = ThumbnailQueue(cache_dir=root, vpk_path=vpk_path)
                queued = q.request(character_rows)
                q.close()
        except Exception:
            LOG.debug("Could not re-queue character thumbnails", exc_info=True)
    return removed, queued


def thumbnail_path(model: str, cache_dir=None) -> Path:
    """``<cache_dir>/thumbs/<sha1_16>.png`` for a stock model path."""
    root = Path(cache_dir) if cache_dir is not None else _default_cache_dir()
    return root / THUMBS_DIR / f"{thumb_name(model)}.png"


def portrait_thumbnail_path(model: str, cache_dir=None) -> Path:
    """``<cache_dir>/thumbs/portraits/<sha1_16>.png`` for a hero's 2D timeline portrait."""
    root = Path(cache_dir) if cache_dir is not None else _default_cache_dir()
    return root / THUMBS_DIR / "portraits" / f"{thumb_name(model)}.png"


def ensure_hero_portrait(model: str, *, cache_dir=None, vpk_path=None) -> Path | None:
    """Write the cached 2D Panorama hero portrait PNG for timeline rows when available."""
    if vpk_path is None or not _hero_portrait_candidates(model):
        return None
    path = portrait_thumbnail_path(model, cache_dir)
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
        pixels = _render_hero_card(model, vpk_path)
        if pixels is None:
            return None
        _atomic_write(path, _png_bytes(THUMB_SIZE, THUMB_SIZE, bytearray(pixels)))
    return path


def light_thumbnail_path(light_type: str, cache_dir=None) -> Path:
    """``<cache_dir>/thumbs/lights/<type>.png`` for one of the five light types."""
    if light_type not in LIGHT_TYPES:
        raise ValueError("Choose a light type from the library")
    root = Path(cache_dir) if cache_dir is not None else _default_cache_dir()
    return root / THUMBS_DIR / "lights" / f"{light_type}.png"


def _default_cache_dir() -> Path:
    from .vpk_models import default_cache_dir
    return default_cache_dir()


def model_bounds(payload: bytes) -> tuple[float, float, float] | None:
    """Best-effort ``(x, y, z)`` bounds from a compiled model's textual KV3.

    Returns ``None`` for the usual binary payload, which is why the renderer has
    a silhouette fallback. Only a bounded prefix is inspected and only a finite,
    sane extent is accepted, so arbitrary binary data cannot produce garbage.
    """
    if not isinstance(payload, (bytes, bytearray)) or not payload:
        return None
    data = bytes(payload[:_BOUNDS_LIMIT_BYTES])

    def vector(key: bytes):
        position = data.find(key)
        if position < 0:
            return None
        window = data[position:position + 192]
        numbers = _NUMBER.findall(window)
        if len(numbers) < 3:
            return None
        try:
            values = tuple(float(number) for number in numbers[:3])
        except ValueError:
            return None
        if not all(math.isfinite(value) and abs(value) <= 100_000.0 for value in values):
            return None
        return values

    low, high = vector(b"m_vMinBounds"), vector(b"m_vMaxBounds")
    if low is None or high is None:
        return None
    extent = tuple(abs(b - a) for a, b in zip(low, high))
    if not all(math.isfinite(value) and 0.001 <= value <= 100_000.0 for value in extent):
        return None
    return extent


def _png_bytes(width: int, height: int, pixels: bytearray) -> bytes:
    """Encode RGBA bytes as a PNG without any third-party dependency."""
    if len(pixels) != width * height * 4:
        raise ValueError("RGBA buffer has the wrong size")
    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)                      # filter: none
        raw += pixels[y * stride:(y + 1) * stride]

    def chunk(kind: bytes, body: bytes) -> bytes:
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", 0xFFFFFFFF & zlib.crc32(kind + body)))

    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (PNG_SIGNATURE + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(bytes(raw), 3)) + chunk(b"IEND", b""))


def _clamp(value, low, high):
    return low if value < low else high if value > high else value


def _mix(a, b, amount: float):
    return tuple(int(round(a[i] + (b[i] - a[i]) * amount)) for i in range(3))


def _shade(color, amount: float):
    target = (255, 255, 255) if amount >= 0 else (0, 0, 0)
    return _mix(color, target, abs(amount))


class _Raster:
    """A tiny supersampled RGB canvas: solid and alpha-blended polygon fills."""

    def __init__(self, width: int, height: int):
        self.width, self.height = width, height
        self.pixels = bytearray(width * height * 3)

    def gradient(self, top, bottom) -> None:
        for y in range(self.height):
            color = _mix(top, bottom, y / max(1, self.height - 1))
            row = y * self.width * 3
            for x in range(self.width):
                offset = row + x * 3
                self.pixels[offset:offset + 3] = bytes(color)

    def polygon(self, points, color, alpha: float = 1.0) -> None:
        if len(points) < 3 or alpha <= 0:
            return
        ys = [point[1] for point in points]
        first = max(0, int(math.floor(min(ys))))
        last = min(self.height - 1, int(math.ceil(max(ys))))
        edges = list(zip(points, points[1:] + points[:1]))
        stay = max(0.0, min(1.0, alpha))
        for y in range(first, last + 1):
            scan = y + 0.5
            crosses = []
            for (x1, y1), (x2, y2) in edges:
                if (y1 <= scan < y2) or (y2 <= scan < y1):
                    crosses.append(x1 + (scan - y1) / (y2 - y1) * (x2 - x1))
            crosses.sort()
            for left, right in zip(crosses[0::2], crosses[1::2]):
                start = max(0, int(math.floor(left + 0.5)))
                end = min(self.width - 1, int(math.ceil(right - 0.5)))
                for x in range(start, end + 1):
                    offset = (y * self.width + x) * 3
                    if stay >= 1.0:
                        self.pixels[offset:offset + 3] = bytes(color)
                    else:
                        for channel in range(3):
                            old = self.pixels[offset + channel]
                            self.pixels[offset + channel] = int(round(
                                old + (color[channel] - old) * stay))

    def ellipse(self, cx, cy, rx, ry, color, alpha=1.0) -> None:
        points = []
        for step in range(24):
            angle = step / 24 * math.tau
            points.append((cx + math.cos(angle) * rx, cy + math.sin(angle) * ry))
        self.polygon(points, color, alpha)


def _project(x, y, z, cx, cy, scale, zscale):
    return (cx + (x - y) * 0.8660254 * scale,
            cy - (x + y) * 0.5 * scale - z * zscale)


def _draw_box(raster, dims, center, colors, *, x=0.0, y=0.0, z=0.0) -> None:
    width, depth, height = dims
    cx, cy, scale, zscale = center
    half_w, half_d = width / 2, depth / 2

    def corner(px, py, pz):
        return _project(px + x, py + y, pz + z, cx, cy, scale, zscale)

    top = [corner(-half_w, -half_d, height), corner(half_w, -half_d, height),
           corner(half_w, half_d, height), corner(-half_w, half_d, height)]
    front = [corner(-half_w, half_d, 0), corner(half_w, half_d, 0),
             corner(half_w, half_d, height), corner(-half_w, half_d, height)]
    right = [corner(half_w, half_d, 0), corner(half_w, -half_d, 0),
             corner(half_w, -half_d, height), corner(half_w, half_d, height)]
    raster.polygon(front, colors[1])
    raster.polygon(right, colors[2])
    raster.polygon(top, colors[0])


def _vary(model: str, channel: int) -> float:
    digest = hashlib.sha1(model.encode("utf-8")).digest()
    return 0.85 + digest[channel % 20] / 255.0 * 0.30


def _render_model(model: str, category: str, extent=None) -> bytes:
    category = category if category in _CATEGORY_TINTS else "Misc"
    tint = _CATEGORY_TINTS[category]
    colors = (_shade(tint, 0.50), tint, _shade(tint, -0.42))
    raster = _Raster(THUMB_SIZE * SUPERSAMPLE, THUMB_SIZE * SUPERSAMPLE)
    raster.gradient(_PANEL_TOP, _PANEL_BOTTOM)
    size = THUMB_SIZE * SUPERSAMPLE
    cx, cy = size / 2, size * 0.54

    if extent is not None:
        longest = max(extent)
        dims = tuple(max(0.12, value / longest) for value in extent)
        # Bounds are extents; use the vertical one as height.
        scale = size * 0.55 / max(0.5, dims[0] + dims[1])
    else:
        if category == "Props":
            dims = (0.66, 0.66, 0.58)
        elif category == "Street":
            dims = (0.46, 0.46, 0.92)
        elif category == "Architecture":
            dims = (0.62, 0.74, 0.98)
        elif category == "Vehicles":
            dims = (1.02, 0.54, 0.28)
        elif category == "Foliage":
            dims = (0.18, 0.18, 0.50)
        else:
            dims = (0.52, 0.42, 0.70)
        dims = tuple(value * _vary(model, index) for index, value in enumerate(dims))
        scale = size * 0.52 / max(0.55, max(dims[0] + dims[1], dims[2] * 1.45))

    zscale = scale * 0.92
    center = (cx, cy, scale, zscale)
    raster.ellipse(cx, cy + size * 0.255, size * 0.33, size * 0.080,
                   (9, 10, 12), alpha=0.55)

    if category == "Foliage":
        _draw_box(raster, (dims[0], dims[1], dims[2]), center, colors, z=0)
        top = dims[2]
        for layer, (width, rise) in enumerate(((0.62, 0.30), (0.50, 0.52), (0.36, 0.74))):
            level = top * (0.7 + layer * 0.18)
            half = width * (1.0 + _vary(model, layer + 3) * 0.05) / 2
            diamond = [
                _project(0, -half, level + rise, cx, cy, scale, zscale),
                _project(half, 0, level + rise * 0.55, cx, cy, scale, zscale),
                _project(0, half, level + rise * 0.15, cx, cy, scale, zscale),
                _project(-half, 0, level + rise * 0.55, cx, cy, scale, zscale),
            ]
            raster.polygon(diamond, _shade((79, 138, 79), 0.18 * (layer + 1)))
    elif category == "Vehicles":
        _draw_box(raster, dims, center, colors)
        cabin = (dims[0] * 0.52, dims[1] * 0.84, dims[2] * 0.9)
        _draw_box(raster, cabin, center, (_shade(tint, 0.64), _shade(tint, 0.12), _shade(tint, -0.30)),
                  x=-dims[0] * 0.06, z=dims[2] * 0.86)
        for side in (-1, 1):
            raster.ellipse(cx + side * size * 0.10, cy + size * 0.14,
                           size * 0.045, size * 0.045, (24, 25, 28), alpha=0.95)
    elif category == "Architecture":
        _draw_box(raster, dims, center, colors)
        _draw_box(raster, (dims[0] * 0.52, dims[1] * 0.52, dims[2] * 0.22), center,
                  (_shade(tint, 0.60), _shade(tint, 0.08), _shade(tint, -0.34)),
                  x=dims[0] * 0.10, y=dims[1] * 0.10, z=dims[2] * 0.98)
    elif category == "Street":
        _draw_box(raster, dims, center, colors)
        _draw_box(raster, (dims[0] * 1.5, dims[1] * 1.5, dims[2] * 0.10), center,
                  (_shade(tint, 0.55), _shade(tint, 0.05), _shade(tint, -0.36)),
                  z=dims[2] * 0.98)
    elif category == "Misc":
        _draw_box(raster, (dims[0], dims[1], dims[2] * 0.16), center, colors, z=0)
        _draw_box(raster, (dims[0] * 0.62, dims[1] * 0.62, dims[2] * 0.66), center,
                  (_shade(tint, 0.55), _shade(tint, 0.02), _shade(tint, -0.38)),
                  z=dims[2] * 0.15)
        _draw_box(raster, (dims[0] * 0.30, dims[1] * 0.30, dims[2] * 0.20), center,
                  (_shade(tint, 0.62), _shade(tint, 0.16), _shade(tint, -0.24)),
                  z=dims[2] * 0.80)
    else:
        _draw_box(raster, dims, center, colors)

    return _finish(raster)


def _render_light(light_type: str) -> bytes:
    if light_type not in LIGHT_TYPES:
        raise ValueError("Choose a light type from the library")
    raster = _Raster(THUMB_SIZE * SUPERSAMPLE, THUMB_SIZE * SUPERSAMPLE)
    raster.gradient(_PANEL_TOP, _PANEL_BOTTOM)
    size = THUMB_SIZE * SUPERSAMPLE
    cx, cy = size / 2, size / 2
    ink = _LIGHT_INK
    soft = _shade(ink, -0.35)
    ray = _shade(ink, 0.20)

    def line(x1, y1, x2, y2, color, width=2.0):
        length = math.hypot(x2 - x1, y2 - y1) or 1.0
        nx, ny = -(y2 - y1) / length * width / 2, (x2 - x1) / length * width / 2
        raster.polygon([(x1 + nx, y1 + ny), (x2 + nx, y2 + ny),
                        (x2 - nx, y2 - ny), (x1 - nx, y1 - ny)], color)

    if light_type == "omni":
        raster.ellipse(cx, cy, size * 0.11, size * 0.11, ink)
        for step in range(8):
            angle = step / 8 * math.tau
            line(cx + math.cos(angle) * size * 0.17, cy + math.sin(angle) * size * 0.17,
                 cx + math.cos(angle) * size * 0.28, cy + math.sin(angle) * size * 0.28, ray, 3.0)
    elif light_type == "spot":
        raster.ellipse(cx, cy - size * 0.18, size * 0.075, size * 0.075, ink)
        raster.polygon([(cx - size * 0.09, cy - size * 0.13),
                        (cx + size * 0.09, cy - size * 0.13),
                        (cx + size * 0.24, cy + size * 0.25),
                        (cx - size * 0.24, cy + size * 0.25)], soft, alpha=0.85)
        raster.ellipse(cx, cy + size * 0.25, size * 0.24, size * 0.07, ray, alpha=0.65)
    elif light_type == "directional":
        raster.ellipse(cx - size * 0.15, cy - size * 0.06, size * 0.055, size * 0.055, ink)
        for offset in (-0.14, 0.0, 0.14):
            start = (cx - size * 0.03, cy + size * offset)
            end = (cx + size * 0.24, cy + size * (offset + 0.16))
            line(start[0], start[1], end[0], end[1], ray, 2.6)
            line(end[0], end[1], end[0] - size * 0.075, end[1] - size * 0.005, ray, 2.6)
            line(end[0], end[1], end[0] - size * 0.030, end[1] - size * 0.075, ray, 2.6)
    elif light_type == "ortho":
        left, right = cx - size * 0.23, cx + size * 0.23
        top, bottom = cy - size * 0.17, cy + size * 0.17
        for a, b, c, d in ((left, top, right, top), (left, bottom, right, bottom),
                           (left, top, left, bottom), (right, top, right, bottom)):
            line(a, b, c, d, ink, 2.4)
        for offset in (-0.07, 0.0, 0.07):
            line(cx - size * 0.13, cy + size * offset, cx + size * 0.13, cy + size * offset, ray, 2.0)
    else:  # barn doors
        raster.polygon([(cx - size * 0.26, cy - size * 0.12),
                        (cx + size * 0.18, cy - size * 0.22),
                        (cx + size * 0.24, cy + size * 0.20),
                        (cx - size * 0.18, cy + size * 0.22)], soft, alpha=0.9)
        line(cx + size * 0.02, cy - size * 0.18, cx + size * 0.24, cy - size * 0.28, ink, 3.0)
        line(cx - size * 0.02, cy + size * 0.18, cx - size * 0.24, cy + size * 0.28, ink, 3.0)
        raster.ellipse(cx - size * 0.04, cy, size * 0.07, size * 0.07, ray)
    return _finish(raster)


def _finish(raster: _Raster) -> bytes:
    """Downsample, apply the rounded-card alpha and encode a PNG."""
    size = THUMB_SIZE
    factor = SUPERSAMPLE
    width = raster.width
    height = raster.height
    output = bytearray(size * size * 4)
    for y in range(size):
        for x in range(size):
            total = [0, 0, 0]
            alpha = 0.0
            for sy in range(factor):
                for sx in range(factor):
                    px, py = x * factor + sx, y * factor + sy
                    offset = (py * width + px) * 3
                    total[0] += raster.pixels[offset]
                    total[1] += raster.pixels[offset + 1]
                    total[2] += raster.pixels[offset + 2]
                    # Rounded rectangle coverage at this subsample.
                    cx = min(max(px + 0.5, 10 * factor), size * factor - 10 * factor)
                    cy = min(max(py + 0.5, 10 * factor), size * factor - 10 * factor)
                    distance = math.hypot(px + 0.5 - cx, py + 0.5 - cy)
                    alpha += _clamp(10 * factor - distance + 0.5, 0.0, 1.0)
            samples = factor * factor
            offset = (y * size + x) * 4
            output[offset] = total[0] // samples
            output[offset + 1] = total[1] // samples
            output[offset + 2] = total[2] // samples
            output[offset + 3] = int(round(alpha / samples * 255))
    return _png_bytes(size, size, output)


def render_model_thumbnail(model: str, category: str = "Misc", *,
                           payload: bytes | None = None,
                           vpk_path=None) -> bytes:
    """PNG bytes for a model; textured 3D standing renders win over fallback."""
    if not isinstance(model, str) or not model:
        raise ValueError("A thumbnail needs a model path")
    from . import vpk_models
    stock_only = vpk_models.is_dolly_stock_shadow_path(model)
    if payload is None and vpk_path is not None:
        payload = _read_payload(vpk_path, model)
    if payload:
        pixels = _render_native(payload, vpk_path=vpk_path, stock_only=stock_only)
        if pixels is not None:
            return _png_bytes(THUMB_SIZE, THUMB_SIZE, bytearray(pixels))
    extent = model_bounds(payload) if payload else None
    return _render_model(model, category, extent)


def render_light_thumbnail(light_type: str) -> bytes:
    """PNG bytes for one light picker tile."""
    return _render_light(light_type)


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp",
                                             dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
        os.replace(temporary, path)
    finally:
        try:
            if os.path.exists(temporary):
                os.unlink(temporary)
        except OSError:
            pass


_PATH_LOCKS = tuple(threading.Lock() for _ in range(64))


def _path_lock(path: Path) -> threading.Lock:
    digest = hashlib.sha1(str(path).casefold().encode("utf-8")).digest()
    return _PATH_LOCKS[digest[0] & 63]


def _prune_thumbs(root: Path) -> int:
    """Keep the model thumbnail folder under ``MAX_CACHED_THUMBNAILS`` tiles.

    Oldest files (by mtime) are removed first. Light tiles live in ``lights/``
    and are never considered. A prune racing another process is harmless: a
    missing image is simply rendered again later.
    """
    folder = root / THUMBS_DIR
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


def _read_payload(vpk_path, model: str) -> bytes | None:
    """The compiled-model payload for the native mesh renderer."""
    if vpk_path is None:
        return None
    try:
        from . import vpk_models
        return vpk_models.read_vpk_entry(vpk_path, model)
    except (OSError, ValueError):
        return None


_MOD_STAMPS_NAME = ".mod_thumbs.json"
_MOD_STAMPS_CACHE: dict[str, tuple[tuple[int, int] | None, dict[str, str]]] = {}
_PRUNE_WRITES: dict[str, int] = {}
_PRUNE_GUARD = threading.Lock()


def _maybe_prune_thumbs(root: Path) -> int:
    stride = 64 if MAX_CACHED_THUMBNAILS >= 64 else 1
    if stride > 1:
        key = str(root).casefold()
        with _PRUNE_GUARD:
            count = _PRUNE_WRITES.get(key, 0) + 1
            _PRUNE_WRITES[key] = count
        if count % stride != 0:
            return 0
    return _prune_thumbs(root)


def _sync_mod_thumb_stamp(cache_dir, model: str, stamp: str, path: Path) -> bool:
    """Return True if a stale cached PNG was invalidated because the model's mod stamp changed."""
    import json
    root = Path(cache_dir) if cache_dir is not None else path.parent.parent
    stamp_file = root / _MOD_STAMPS_NAME
    root_key = str(root).casefold()
    key = model.casefold()
    with _VERSION_GUARD:
        try:
            st = stamp_file.stat()
            file_sig: tuple[int, int] | None = (st.st_size, st.st_mtime_ns)
        except OSError:
            file_sig = None
        cached = _MOD_STAMPS_CACHE.get(root_key)
        if cached is not None and cached[0] == file_sig:
            stamps = cached[1]
        else:
            try:
                loaded = json.loads(stamp_file.read_text(encoding="utf-8"))
                stamps = loaded if isinstance(loaded, dict) else {}
            except (OSError, ValueError):
                stamps = {}
            _MOD_STAMPS_CACHE[root_key] = (file_sig, stamps)
        previous = str(stamps.get(key, ""))
        if previous == stamp:
            return False
        if stamp:
            stamps[key] = stamp
        else:
            stamps.pop(key, None)
        try:
            if path.exists():
                path.unlink()
        except OSError:
            pass
        try:
            _atomic_write(stamp_file, json.dumps(stamps, separators=(",", ":")).encode("utf-8"))
            st = stamp_file.stat()
            _MOD_STAMPS_CACHE[root_key] = ((st.st_size, st.st_mtime_ns), stamps)
        except OSError:
            _MOD_STAMPS_CACHE.pop(root_key, None)
        return True


def ensure_thumbnail(model: str, category: str = "Misc", *, cache_dir=None,
                     vpk_path=None, payload: bytes | None = None) -> Path:
    """The cached thumbnail for ``model``, rendering it first when missing.

    Safe under concurrent calls: the PNG is written to a temporary file and
    replaced atomically, and an existing non-empty file is never rewritten
    unless an active custom VPK mod changed the model.
    """
    ensure_model_thumbnail_version(cache_dir)
    path = thumbnail_path(model, cache_dir)
    mod_stamp = ""
    if payload is None and vpk_path is not None:
        from . import vpk_models
        mod_stamp = vpk_models.mod_model_stamp(vpk_path, model)
        _sync_mod_thumb_stamp(cache_dir, model, mod_stamp, path)
    try:
        if path.stat().st_size > 8:
            if vpk_path is not None:
                ensure_hero_portrait(model, cache_dir=cache_dir, vpk_path=vpk_path)
            return path
    except OSError:
        pass
    with _path_lock(path):
        try:
            if path.stat().st_size > 8:
                if vpk_path is not None:
                    ensure_hero_portrait(model, cache_dir=cache_dir, vpk_path=vpk_path)
                return path
        except OSError:
            pass
        # Render ALL characters (both stock and modded) as textured 3D standing
        # models so modded skins show up cleanly and tiles share one cohesive look.
        data = payload if payload is not None else _read_payload(vpk_path, model)
        _atomic_write(path, render_model_thumbnail(
            model, category, payload=data, vpk_path=vpk_path))
        if vpk_path is not None:
            ensure_hero_portrait(model, cache_dir=cache_dir, vpk_path=vpk_path)
        _maybe_prune_thumbs(path.parent.parent)
    return path


def ensure_light_thumbnail(light_type: str, *, cache_dir=None) -> Path:
    """The cached tile for one light type, rendering it first when missing."""
    ensure_model_thumbnail_version(cache_dir)
    path = light_thumbnail_path(light_type, cache_dir)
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
        _atomic_write(path, render_light_thumbnail(light_type))
    return path


class ThumbnailQueue:
    """One bounded background worker for thumbnail requests (never blocks the UI)."""

    def __init__(self, *, cache_dir=None, vpk_path=None, max_pending: int = 256,
                 name: str = "dolly-thumbnails"):
        self.cache_dir = cache_dir
        self.vpk_path = vpk_path
        ensure_model_thumbnail_version(cache_dir)
        self._queue: queue.Queue = queue.Queue(maxsize=max(1, int(max_pending)))
        self._pending: set[str] = set()
        self._guard = threading.Lock()
        self._stop = threading.Event()
        self._started = False
        self._thread = threading.Thread(target=self._run, name=name, daemon=True)

    def start(self) -> "ThumbnailQueue":
        with self._guard:
            if not self._started and not self._stop.is_set():
                self._started = True
                self._thread.start()
        return self

    def submit(self, model: str, category: str = "Misc") -> bool:
        """Queue one model; a duplicate, cached or full queue is skipped."""
        if not isinstance(model, str) or not model or self._stop.is_set():
            return False
        ensure_model_thumbnail_version(self.cache_dir)
        path = thumbnail_path(model, self.cache_dir)
        needs_portrait = (self.vpk_path is not None and bool(_hero_portrait_candidates(model))
                          and not (portrait_thumbnail_path(model, self.cache_dir).is_file()
                                   and portrait_thumbnail_path(model, self.cache_dir).stat().st_size > 8))
        try:
            if path.stat().st_size > 8 and not needs_portrait:
                return False
        except OSError:
            pass
        return self._enqueue(("model", model, category), str(path))

    def submit_light(self, light_type: str) -> bool:
        """Queue one light tile; a cached or already queued tile is skipped."""
        if light_type not in LIGHT_TYPES or self._stop.is_set():
            return False
        path = light_thumbnail_path(light_type, self.cache_dir)
        try:
            if path.stat().st_size > 8:
                return False
        except OSError:
            pass
        return self._enqueue(("light", light_type, ""), str(path))

    def _enqueue(self, item, path) -> bool:
        key = path.casefold()
        with self._guard:
            if self._stop.is_set() or key in self._pending:
                return False
            try:
                self._queue.put_nowait(item)
            except queue.Full:
                return False
            self._pending.add(key)
            if not self._started:
                self._started = True
                self._thread.start()
        return True

    def request(self, rows: Iterable) -> int:
        """Queue rows (``ModelRow`` or ``(model, category)`` pairs); returns the count."""
        count = 0
        for row in rows:
            model = getattr(row, "model", None)
            category = getattr(row, "category", "Misc")
            if model is None and isinstance(row, (tuple, list)) and len(row) == 2:
                model, category = row
            if self.submit(str(model), str(category)):
                count += 1
        return count

    def empty(self) -> bool:
        with self._guard:
            return not self._pending

    def wait_idle(self, timeout: float = 10.0) -> bool:
        """Block until queued work finishes (tests and shutdown only)."""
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
                kind, value, category = item
                if kind == "light":
                    ensure_light_thumbnail(value, cache_dir=self.cache_dir)
                else:
                    ensure_thumbnail(value, category, cache_dir=self.cache_dir,
                                     vpk_path=self.vpk_path)
            except Exception:  # a thumbnail must never stop the browser
                LOG.debug("Thumbnail render failed", exc_info=True)
            finally:
                if item is not None:
                    kind, value, _category = item
                    path = (light_thumbnail_path(value, self.cache_dir) if kind == "light"
                            else thumbnail_path(value, self.cache_dir))
                    with self._guard:
                        self._pending.discard(str(path).casefold())
                self._queue.task_done()


_QUEUE: ThumbnailQueue | None = None
_QUEUE_GUARD = threading.Lock()


def shared_queue(*, cache_dir=None, vpk_path=None) -> ThumbnailQueue:
    """Dolly's process-wide thumbnail worker, created on first use."""
    global _QUEUE
    with _QUEUE_GUARD:
        if _QUEUE is None:
            _QUEUE = ThumbnailQueue(cache_dir=cache_dir, vpk_path=vpk_path)
        elif vpk_path is not None:
            _QUEUE.vpk_path = vpk_path
        return _QUEUE


def request_thumbnails(rows: Iterable, *, cache_dir=None, vpk_path=None) -> int:
    """Queue visible browser rows for background rendering; never blocks."""
    return shared_queue(cache_dir=cache_dir, vpk_path=vpk_path).request(rows)


__all__ = [
    "LIGHT_LABELS", "LIGHT_TYPE_INDEX", "LIGHT_TYPE_LABELS", "LIGHT_TYPES",
    "PNG_SIGNATURE", "THUMB_SIZE", "THUMB_VERSION", "ThumbnailQueue",
    "ensure_light_thumbnail", "ensure_model_thumbnail_version",
    "ensure_thumbnail", "light_thumbnail_path", "model_bounds",
    "refresh_character_thumbnails", "render_light_thumbnail",
    "render_model_thumbnail", "request_thumbnails",
    "shared_queue", "thumbnail_path",
]
