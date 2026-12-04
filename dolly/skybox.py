"""Sky swaps: the shot's sky choices and the stock sky cache the game loads.

A swapped sky replaces only the pixels where the game drew no geometry (the
far depth plane), so the map, heroes and effects stay exactly as rendered and
the fog layer blends over the new sky. Three kinds of sky:

* **Procedural** studio and cinematic skies the game builds itself: they need
  no file and work without a game install.
* **Stock** Deadlock skies from the stock ``pak01_dir.vpk``: each one is a
  BC6H cube texture (``materials/skybox/*_exr_*.vtex_c``). Its block data is
  copied once, read-only, into a small cache file
  (``%LOCALAPPDATA%\\DeadlockDolly\\cache\\skybox\\<id>.dlysky``) the game
  uploads as is; the GPU decodes the blocks.
* **Custom** equirectangular panoramas (``.png``, ``.jpg`` or Radiance
  ``.hdr``) named by path.

Sky ids are protocol-stable: append only, never reorder. The game mirrors the
order in ``native/include/dolly_atmosphere.hpp`` and tests assert the two stay
in step.
"""
from __future__ import annotations

import os
import struct
import threading
from pathlib import Path, PureWindowsPath

from . import vpk_models

# (id, label) of the skies the game builds itself, in wire order.
PROCEDURAL_SKIES = (
    ("studio_neutral", "Studio Neutral"),
    ("sunset_dusk", "Sunset Dusk"),
    ("midnight_moon", "Midnight Moon"),
    ("overcast_soft", "Overcast Soft"),
    ("neon_night", "Neon Night"),
)
# (id, label, texture prefix) of the curated stock skies, in wire order. The prefix
# names the compiled texture up to its content hash, which a game update may change.
STOCK_SKIES = (
    ("stock_dl_dusk", "Deadlock Dusk", "materials/skybox/sky_dl_dusk02_exr_"),
    ("stock_dl_late_dusk", "Deadlock Late Dusk", "materials/skybox/sky_dl_dusk03_exr_"),
    ("stock_midtown_dusk", "Midtown Dusk", "materials/skybox/dl_midtown_dusk_03_exr_"),
    ("stock_midtown_halloween", "Midtown Halloween",
     "materials/skybox/dl_midtown_halloween_01_exr_"),
    ("stock_hideout_sunset", "Hideout Sunset Clouds",
     "materials/skybox/sky_dl_hideout_sunset_clouds_01_exr_"),
    ("stock_hideout_winter", "Hideout Winter Sunset",
     "materials/skybox/sky_dl_hideout_sunset_clouds_01_winter_exr_"),
    ("stock_hideout_storm", "Hideout Storm", "materials/skybox/sky_dl_hideout_storm_01_exr_"),
    ("stock_sandbox", "Sandbox Sky", "materials/skybox/sky_dl_sandbox_exr_"),
    ("stock_new_york_sunset", "New York Sunset", "materials/skybox/new_york_sunset_exr_"),
    ("stock_spruit_sunrise", "Spruit Sunrise", "materials/skybox/spruit_sunrise_4k_exr_"),
    ("stock_overcast", "Overcast", "materials/skybox/sky_overcast_02_hdr_exr_"),
    ("stock_low_moon", "Low Moon", "materials/skybox/tests/src/lightingtest_psa_low_moon_exr_"),
    ("stock_night_urban", "Night Urban", "materials/skybox/tests/src/night_urban_sky_01_exr_"),
)
SKY_OFF = "off"
SKY_CUSTOM = "custom"
SKY_IDS = ((SKY_OFF,) + tuple(item[0] for item in PROCEDURAL_SKIES)
           + tuple(item[0] for item in STOCK_SKIES) + (SKY_CUSTOM,))
SKY_LABELS = {SKY_OFF: "Off (map sky)", SKY_CUSTOM: "Custom image",
              **{item[0]: item[1] for item in PROCEDURAL_SKIES},
              **{item[0]: f"Deadlock: {item[1]}" for item in STOCK_SKIES}}
SKY_LABEL_TO_ID = {label: sky for sky, label in SKY_LABELS.items()}
CUSTOM_SUFFIXES = (".png", ".jpg", ".jpeg", ".hdr")
# Matches weather.ATMO_PATH_BYTES: the path and its terminating NUL fit the wire.
PATH_BYTES = 520

# Cache file: "DLYSKY01", format (1 = BC6H unsigned cube), face size, mip count, face
# count, source entry length (u32 each), then every mip from the largest, six faces each.
CACHE_MAGIC = b"DLYSKY01"
CACHE_HEADER = struct.Struct("<8s5I")
CACHE_FORMAT_BC6H_CUBE = 1
# The largest face the cache keeps: 512 x 512 BC6H is 1.5 MiB for six faces.
CACHE_MAX_FACE = 512
_VTEX_FORMAT_BC6H = 19
_VTEX_FLAG_CUBE = 0x10
_MAX_VTEX_BYTES = 40 * 1024 * 1024


def sky_wire_choice(sky: str) -> tuple[int, int]:
    """``(kind, index)`` of a sky on the atmosphere wire (weather.ATMO_SKY_*)."""
    if sky == SKY_OFF:
        return 0, 0
    if sky == SKY_CUSTOM:
        return 3, 0
    for index, item in enumerate(PROCEDURAL_SKIES):
        if item[0] == sky:
            return 1, index
    for index, item in enumerate(STOCK_SKIES):
        if item[0] == sky:
            return 2, index
    raise ValueError("Choose a sky from the list")


def sky_label(sky: str) -> str:
    return SKY_LABELS.get(sky, sky)


def is_stock(sky: str) -> bool:
    return any(item[0] == sky for item in STOCK_SKIES)


def validate_custom_path(path: str) -> str:
    """A custom sky image path: absolute, a supported image type, and short enough."""
    if not isinstance(path, str) or not path.strip():
        raise ValueError("Choose a sky image")
    if "\x00" in path or any("\ud800" <= character <= "\udfff" for character in path):
        raise ValueError("The sky image path is invalid")
    if len(path.encode("utf-8")) >= PATH_BYTES:
        raise ValueError("The sky image path is too long for the game to open")
    pure = PureWindowsPath(path)
    if not pure.is_absolute():
        raise ValueError("The sky image path must be a full path")
    if pure.suffix.casefold() not in CUSTOM_SUFFIXES:
        raise ValueError("The sky image must be a .png, .jpg or .hdr panorama")
    return path


def cache_directory() -> Path:
    """``%LOCALAPPDATA%\\DeadlockDolly\\cache\\skybox`` (never created here)."""
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "DeadlockDolly" / "cache" / "skybox"


def stock_cache_path(sky: str, cache_dir=None) -> Path:
    if not is_stock(sky):
        raise ValueError("Choose a stock sky")
    return Path(cache_dir or cache_directory()) / f"{sky}.dlysky"


def sky_file(settings, cache_dir=None) -> str:
    """The image file the game loads for the shot's sky ("" when none is needed)."""
    if not settings.sky_on:
        return ""
    if settings.sky == SKY_CUSTOM:
        return settings.sky_path
    if is_stock(settings.sky):
        return str(stock_cache_path(settings.sky, cache_dir))
    return ""


def stock_texture(vpk_path, sky: str) -> str | None:
    """The stock texture entry of a curated sky, or None when this build lacks it."""
    prefix = next((item[2] for item in STOCK_SKIES if item[0] == sky), None)
    if prefix is None:
        raise ValueError("Choose a stock sky")
    stock = vpk_models._stock_index(vpk_path)
    matches = sorted(name for name in stock.assets
                     if name.startswith(prefix) and name.endswith(".vtex_c")
                     and "/" not in name[len(prefix):])
    return matches[0] if matches else None


def _bc6h_bytes(size: int) -> int:
    blocks = max(1, (size + 3) // 4)
    return blocks * blocks * 16


def cube_from_vtex(data: bytes) -> tuple[int, list[bytes]]:
    """``(face size, mips)`` of a compiled BC6H cube texture, largest mip first, each mip
    six faces of block data, keeping mips no larger than CACHE_MAX_FACE."""
    if len(data) < 16:
        raise ValueError("Not a compiled texture")
    header, header_version, resource_version, table_rel, blocks = struct.unpack_from(
        "<IHHII", data, 0)
    if header_version != 12 or resource_version != 1 or not 16 <= header <= len(data) \
            or not 0 < blocks <= 64:
        raise ValueError("Not a compiled texture")
    table = 8 + table_rel
    offset = None
    for index in range(blocks):
        row = table + index * 12
        if row + 12 > header:
            raise ValueError("Truncated texture header")
        tag, rel, length = struct.unpack_from("<4sII", data, row)
        if tag == b"DATA":
            offset, data_length = row + 4 + rel, length
            break
    if offset is None or data_length < 40 or offset + 40 > header:
        raise ValueError("The texture has no data block")
    version, flags = struct.unpack_from("<HH", data, offset)
    width, height, depth = struct.unpack_from("<HHH", data, offset + 20)
    fmt, mips = data[offset + 26], data[offset + 27]
    extra_rel, extra_count = struct.unpack_from("<II", data, offset + 32)
    if version != 1 or fmt != _VTEX_FORMAT_BC6H or not flags & _VTEX_FLAG_CUBE \
            or width != height or depth > 1 or not 0 < mips <= 16 or width < 4 \
            or (width & (width - 1)) != 0:
        raise ValueError("Not a BC6H sky cube")
    for index in range(min(extra_count, 16)):
        row = offset + 32 + extra_rel + index * 12
        if row + 12 > header:
            raise ValueError("Truncated texture extra data")
        if struct.unpack_from("<I", data, row)[0] == 4:
            raise ValueError("Compressed sky mips are not supported")
    # Mips run smallest to largest, six faces each.
    cursor = header
    stored = []
    for level in range(mips - 1, -1, -1):
        size = max(1, width >> level)
        length = _bc6h_bytes(size) * 6
        if cursor + length > len(data):
            raise ValueError("Truncated sky texture")
        stored.append((size, data[cursor:cursor + length]))
        cursor += length
    kept = [(size, chunk) for size, chunk in reversed(stored)
            if 4 <= size <= CACHE_MAX_FACE]
    if not kept:
        raise ValueError("The sky texture has no usable mip")
    return kept[0][0], [chunk for _size, chunk in kept]


def pack_cache(face: int, mips: list[bytes], source_length: int = 0) -> bytes:
    if not mips or face < 4 or (face & (face - 1)) != 0:
        raise ValueError("Sky cache requires a power-of-two face and at least one mip")
    expected = face
    for chunk in mips:
        if len(chunk) != _bc6h_bytes(expected) * 6:
            raise ValueError("Sky mip sizes do not match")
        expected = max(1, expected // 2)
    return CACHE_HEADER.pack(CACHE_MAGIC, CACHE_FORMAT_BC6H_CUBE, face, len(mips), 6,
                             source_length & 0xffffffff) + b"".join(mips)


def read_cache_header(path) -> tuple[int, int, int, int] | None:
    """``(format, face, mips, source length)`` of a cache file, or None."""
    try:
        with open(path, "rb") as stream:
            head = stream.read(CACHE_HEADER.size)
    except OSError:
        return None
    if len(head) != CACHE_HEADER.size:
        return None
    magic, fmt, face, mips, faces, source = CACHE_HEADER.unpack(head)
    if magic != CACHE_MAGIC or fmt != CACHE_FORMAT_BC6H_CUBE or faces != 6:
        return None
    return fmt, face, mips, source


def _read_stock_texture(vpk_path, entry: str) -> bytes:
    stock = vpk_models._stock_index(vpk_path)
    archive, offset, length, preload = stock.assets[entry]
    total = len(preload) + length
    if total > _MAX_VTEX_BYTES:
        raise ValueError("The stock sky texture is larger than this build supports")
    data = vpk_models.read_vpk_asset_prefix(vpk_path, entry, max_bytes=total)
    if data is None or len(data) != total:
        raise ValueError("The stock sky texture could not be read")
    return data


_cache_lock = threading.Lock()


def ensure_stock_cache(sky: str, vpk_path, cache_dir=None) -> Path | None:
    """Writes the stock sky's cache file once (read-only VPK access). Returns its path,
    or None when the stock VPK or this sky's texture is not available."""
    target = stock_cache_path(sky, cache_dir)
    vpk = vpk_models.resolve_vpk(vpk_path) if vpk_path else None
    with _cache_lock:
        if vpk is None:
            return target if read_cache_header(target) else None
        try:
            entry = stock_texture(vpk, sky)
        except (OSError, ValueError):
            entry = None
        if entry is None:
            return target if read_cache_header(target) else None
        stock = vpk_models._stock_index(vpk)
        _archive, _offset, length, preload = stock.assets[entry]
        source = (len(preload) + length) & 0xffffffff
        current = read_cache_header(target)
        if current is not None and current[3] == source:
            return target
        face, mips = cube_from_vtex(_read_stock_texture(vpk, entry))
        data = pack_cache(face, mips, source)
        target.parent.mkdir(parents=True, exist_ok=True)
        temporary = target.with_name(target.name + f".{os.getpid()}.tmp")
        try:
            temporary.write_bytes(data)
            os.replace(temporary, target)
        finally:
            try:
                temporary.unlink()
            except OSError:
                pass
        return target


def prepare_async(sky: str, vpk_path, on_done=None, cache_dir=None) -> bool:
    """Builds a stock sky's cache on a worker thread (the game retries until the file
    appears). False when ``sky`` is not a stock sky."""
    if not is_stock(sky):
        return False

    def work():
        try:
            path = ensure_stock_cache(sky, vpk_path, cache_dir)
        except (OSError, ValueError):
            path = None
        if on_done is not None:
            on_done(path)

    threading.Thread(target=work, name="dolly-sky-cache", daemon=True).start()
    return True


__all__ = [
    "PROCEDURAL_SKIES", "STOCK_SKIES", "SKY_IDS", "SKY_LABELS", "SKY_LABEL_TO_ID",
    "SKY_OFF", "SKY_CUSTOM", "CUSTOM_SUFFIXES", "sky_wire_choice", "sky_label", "is_stock",
    "validate_custom_path", "cache_directory", "stock_cache_path", "sky_file",
    "stock_texture", "cube_from_vtex", "pack_cache", "read_cache_header",
    "ensure_stock_cache", "prepare_async",
]
