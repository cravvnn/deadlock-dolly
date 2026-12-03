"""Stock VPK model catalog for the Scene sandbox: the browsable ``.vmdl_c`` list.

Only the stock ``citadel/pak01_dir.vpk`` is read, through the reviewed read-only
helpers in :mod:`dolly.panorama_assets` (the directory tree, never a payload).
Custom mod VPKs are deliberately never scanned.

The catalog is cached beside Dolly's other local data::

    %LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox\\vpk_models.json
    %LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox\\vpk_models.idx
    %LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox\\user_favorites.json
    %LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox\\thumbs\\<sha1_16>.png

``vpk_models.idx`` is the native helper's index: UTF-8 text, LF line endings,
one row per model, tab separated with no tabs inside a field::

    DLYVMIDX\t2\t<vpk_bytes>\t<vpk_mtime_ns>\t<row_count>\t<vpk_path>
    <id>\t<category>\t<favorite 0|1>\t<display_name>\t<vmdl_path>\t<thumbs/x.png>

The first line is the fingerprint: the cache is rebuilt whenever the size or
modification time of ``pak01_dir.vpk`` differs, so a game update is picked up
automatically. Native readers can stop at the header (the row count is there),
and need no JSON parser: a single ``fgets``/``sscanf``-style loop is enough.
Format 2 adds the persistent user favorites below; format 1 headers rebuild.

``user_favorites.json`` stores the user's favorite overrides::

    {"format": 1, "added": ["models/..."], "removed": ["models/..."]}

Effective favorites are ``(FAVORITES | added) - removed``, intersected with the
rows that exist in this VPK build. Toggling a favorite rewrites both the JSON
cache and ``vpk_models.idx`` (same rows, same ids, one changed favorite bit) so
the native helper can pick the new bit up on its next throttled mtime check.

Ids are the row order (``0 .. count-1``) and are stable for one VPK build. They
are protocol indices, not object identities: the placed-object wire block has
its own stable ``uid``. Curated stock favorites are listed first so ``All``
opens on real props; a user favorite only changes the favorite bit, never the
order, so ids stay stable for the whole session.
"""
from __future__ import annotations

from dataclasses import dataclass
import binascii
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import tempfile
import threading

from . import panorama_assets

# 3: hero and NPC bodies moved from Misc to the new Characters category.
CACHE_FORMAT = 3
CACHE_DIR_NAME = "scene_sandbox"
JSON_NAME = "vpk_models.json"
INDEX_NAME = "vpk_models.idx"
USER_FAVORITES_NAME = "user_favorites.json"
USER_FAVORITES_FORMAT = 1
MAX_USER_FAVORITES = 4096
THUMBS_DIR = "thumbs"
INDEX_HEADER_MAGIC = "DLYVMIDX"
INDEX_HEADER_COLUMNS = ("id", "category", "favorite", "display_name", "vmdl_path", "thumb_relpath")
STOCK_VPK_NAME = "pak01_dir.vpk"

CATEGORIES = ("Props", "Street", "Architecture", "Vehicles", "Foliage", "Misc", "Characters")
CATEGORY_FILTERS = ("All", "Favorites") + CATEGORIES

# Curated starter list of reviewed stock props. Every path was checked against
# the stock pak01_dir.vpk; a path that disappears from a game build is simply
# no longer marked a favorite (the catalog never invents an entry). These rows
# are listed first in ``All``; toggling a favorite never reorders them.
FAVORITES = (
    "models/props_street/citi_crate_01.vmdl_c",
    "models/props_street/citi_crate_02.vmdl_c",
    "models/props_street/barrel_01.vmdl_c",
    "models/props_street/bin.vmdl_c",
    "models/props_street/citi_trashcan_01.vmdl_c",
    "models/props_street/ac_tall.vmdl_c",
    "models/props_street/atm_default_01.vmdl_c",
    "models/props_vehicles/car_01.vmdl_c",
    "models/props_vehicles/bus_front_01.vmdl_c",
    "models/foliage/fir_tree_01.vmdl_c",
    "models/foliage/fern_01/fern_01.vmdl_c",
    "models/props_gameplay/gold_crate.vmdl_c",
    "models/architecture/campus_01/campus_01_bench_01.vmdl_c",
    "models/architecture/arch_gov/chair_bank_01.vmdl_c",
    "models/architecture/arch_chinatown_01/chinatown_tea_barrel_01.vmdl_c",
)
_FAVORITE_SET = frozenset(FAVORITES)
_FAVORITE_ORDER = {model: index for index, model in enumerate(FAVORITES)}

# Paths that are not placeable props. The stock tree carries a lot of internal
# material: dev/tool helpers, ability-FX models, particle/blend geometry, UI
# markers and collision/proxy clutter. Everything the browser should show
# (props, street furniture, architecture, vehicles, foliage, items, heroes and
# characters) stays browsable.
_JUNK_PREFIXES = (
    "models/dev/",
    "models/editor/",
    "models/tools/",
    "models/_internal/",
    "particles/",
    "models/abilities/",
    "models/effects/",
    "models/fx/",
    "models/vfx/",
    "models/particles/",
    "models/particle/",
    "models/projectiles/",
    "models/ui/",
    "models/hud/",
)
# Substrings checked against the whole path. Each one was verified against
# pak01_dir.vpk: none removes a curated favorite, a vehicle, a piece of
# architecture, or a hero body model (hero pickscreen FX still drop).
_JUNK_TOKENS = ("skybox", "cubemap", "reflection_probe", "/error", "_brush", "artist_",
                "_fx", "_vfx", "_gib", "_collision", "_phys", "_hitbox", "_ragdoll",
                "_proxy", "_occluder", "clip_", "nodraw", "placeholder", "test_",
                "dev_", "debug_")
_MAX_MODELS = 200_000
_UPPER_WORDS = frozenset(("ac", "atm", "tv", "id", "npc", "fx", "vfx", "ui", "hud",
                          "lod", "uv", "hd", "xl", "md", "sm"))

# Category rules, checked in order; the first match wins. Keep them path-based
# (not name-based) so renames inside a family do not change its category.
_VEHICLE_PREFIXES = ("models/props_vehicles/", "models/vehicles/")
_FOLIAGE_PREFIXES = ("models/foliage/",)
_STREET_PREFIXES = ("models/props_street/", "models/street/", "models/railings/",
                    "models/pipes/", "models/clutter/", "models/props_city/",
                    "models/diner/", "models/wallstreet/")
_ARCHITECTURE_PREFIXES = ("models/architecture/", "models/props_structures/",
                          "models/factory/", "models/backdrop/", "models/buildings/",
                          "models/waterfront/", "models/rooftop/", "models/park/")
_PROP_PREFIXES = ("models/props/", "models/props_gameplay/", "models/props_endgame/",
                  "models/props_industrial/", "models/items/")
_FOLIAGE_WORDS = ("foliage", "canopy", "fir_tree", "fern", "bush", "shrub", "vine",
                  "flowers", "hedge", "grass")


@dataclass(frozen=True)
class ModelRow:
    """One catalog row; ``thumb`` is relative to the scene sandbox cache directory."""
    id: int
    category: str
    favorite: bool
    name: str
    model: str
    thumb: str

    def to_dict(self) -> dict:
        return {"id": self.id, "category": self.category, "favorite": self.favorite,
                "name": self.name, "model": self.model, "thumb": self.thumb}


@dataclass(frozen=True)
class Catalog:
    """A scanned or cached catalog plus the VPK fingerprint it belongs to."""
    vpk: str
    size: int
    mtime_ns: int
    rows: tuple[ModelRow, ...]

    @property
    def fingerprint(self) -> tuple[int, int]:
        return (self.size, self.mtime_ns)

    def by_id(self, model_id: int) -> ModelRow:
        if isinstance(model_id, bool) or not isinstance(model_id, int) \
                or not 0 <= model_id < len(self.rows):
            raise ValueError("Choose a model from the stock catalog")
        return self.rows[model_id]

    def favorites(self) -> tuple[ModelRow, ...]:
        return tuple(row for row in self.rows if row.favorite)


def default_cache_dir() -> Path:
    """``%LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox`` (never created here)."""
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "DeadlockDolly" / "cache" / CACHE_DIR_NAME


def resolve_vpk(path) -> Path | None:
    """The stock ``pak01_dir.vpk`` named by a game install, folder or VPK path.

    Accepts the installation root, ``game``, ``game/citadel``, the VPK itself,
    or any folder inside the installation (a few parents are checked). Returns
    ``None`` when no stock index is found; never looks at custom mod VPKs.
    """
    if path in (None, ""):
        return None
    value = Path(path).expanduser()
    if value.is_file():
        if value.name.casefold() == STOCK_VPK_NAME:
            return value
        if value.suffix.casefold() == ".vpk":
            return None
    candidates = []
    for parent in (value, *list(value.parents)[:4]):
        candidates.extend((parent / "citadel" / STOCK_VPK_NAME,
                           parent / "game" / "citadel" / STOCK_VPK_NAME,
                           parent / STOCK_VPK_NAME))
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def vpk_fingerprint(vpk_path) -> tuple[int, int]:
    """``(size, mtime_ns)`` of the stock index; a change invalidates the cache."""
    stat = Path(vpk_path).stat()
    return (int(stat.st_size), int(stat.st_mtime_ns))


_MAX_TREE_BYTES = 64 * 1024 * 1024
MAX_MODEL_BYTES = 64 * 1024 * 1024


class _StockIndex:
    """A parsed stock model/material/texture entry map, cached by VPK fingerprint."""

    __slots__ = ("fingerprint", "header_size", "tree_size", "entries", "casefold", "assets")

    def __init__(self, fingerprint, header_size, tree_size, entries, assets=None):
        self.fingerprint = fingerprint
        self.header_size = header_size
        self.tree_size = tree_size
        self.entries = entries
        self.casefold = {name.casefold(): name for name in entries}
        self.assets = assets if assets is not None else {}


_ENTRY_CACHE: dict[str, _StockIndex] = {}
_ENTRY_CACHE_GUARD = threading.Lock()


def _stock_index(vpk_path) -> _StockIndex:
    index = Path(vpk_path)
    if index.name.casefold() != STOCK_VPK_NAME:
        raise ValueError("The model browser reads only the stock pak01_dir.vpk")
    stat = index.stat()
    fingerprint = (int(stat.st_size), int(stat.st_mtime_ns))
    key = str(index.resolve()).casefold()
    with _ENTRY_CACHE_GUARD:
        cached = _ENTRY_CACHE.get(key)
        if cached is not None and cached.fingerprint == fingerprint:
            return cached
    header_size, tree_size, tree = panorama_assets._read_vpk_tree(
        index, _MAX_TREE_BYTES)
    entries = {}
    assets = {}
    for name, crc, preload, archive, offset, length in \
            panorama_assets._iter_vpk_tree(tree):
        lowered = name.casefold()
        if lowered.endswith(".vmdl_c"):
            entries[name] = (archive, offset, length, preload, crc)
        elif lowered.endswith(".vmat_c") or lowered.endswith(".vtex_c"):
            assets[lowered] = (archive, offset, length, preload)
    parsed = _StockIndex(fingerprint, header_size, tree_size, entries, assets)
    with _ENTRY_CACHE_GUARD:
        _ENTRY_CACHE[key] = parsed
    return parsed


def clear_entry_cache() -> None:
    """Drop the parsed stock entry map (tests and a game update only)."""
    with _ENTRY_CACHE_GUARD:
        _ENTRY_CACHE.clear()
        _CLIP_CACHE.clear()


_CLIP_CACHE: dict[str, tuple[tuple[int, int], dict[int, str]]] = {}
_CLIP_VARIANT = ".vnmclip+non_additive"


def clip_paths(vpk_path) -> dict[int, str]:
    """``{clip_id: path}`` of every visible stock animation clip (``.vnmclip_c``,
    generated ``+non_additive`` variants folded away) in ``pak01_dir.vpk``, keyed
    by ``rig_pose.clip_id``: how an in-game Clips pick (an id) becomes the
    readable path a saved shot stores. Parsed once per VPK fingerprint."""
    from . import rig_pose
    index = Path(vpk_path)
    if index.name.casefold() != STOCK_VPK_NAME:
        raise ValueError("Clips are read only from the stock pak01_dir.vpk")
    stat = index.stat()
    fingerprint = (int(stat.st_size), int(stat.st_mtime_ns))
    key = str(index.resolve()).casefold()
    with _ENTRY_CACHE_GUARD:
        cached = _CLIP_CACHE.get(key)
        if cached is not None and cached[0] == fingerprint:
            return cached[1]
    _header, _size, tree = panorama_assets._read_vpk_tree(index, _MAX_TREE_BYTES)
    paths, variants = {}, []
    for name, *_rest in panorama_assets._iter_vpk_tree(tree):
        lowered = name.replace("\\", "/").casefold()
        if not lowered.endswith(".vnmclip_c"):
            continue
        if _CLIP_VARIANT in lowered:
            variants.append(lowered)
            continue
        try:
            paths.setdefault(rig_pose.clip_id(lowered), lowered)
        except (UnicodeEncodeError, ValueError):
            continue
    visible = set(paths.values())
    for lowered in variants:
        # An orphan variant (no base clip) stays a visible clip of its own.
        base = lowered[:lowered.index(_CLIP_VARIANT)] + ".vnmclip_c"
        if base not in visible:
            try:
                paths.setdefault(rig_pose.clip_id(lowered), lowered)
            except (UnicodeEncodeError, ValueError):
                continue
    with _ENTRY_CACHE_GUARD:
        _CLIP_CACHE[key] = (fingerprint, paths)
    return paths


def read_vpk_entry(vpk_path, model: str, *,
                   max_payload_bytes: int = MAX_MODEL_BYTES) -> bytes:
    """Read one compiled stock model's full payload from ``pak01_dir.vpk``.

    The directory tree is parsed once per VPK fingerprint, so reading a hundred
    ``.vmdl_c`` files after the first is a seek and a read per model. Only the
    stock index and its paired archives are opened; custom mod VPKs are never
    inspected. The CRC from the directory tree is checked before the bytes are
    returned.
    """
    if not isinstance(model, str) or not model:
        raise ValueError("Choose a stock model to read")
    pure = PurePosixPath(model)
    if pure.is_absolute() or ".." in pure.parts or "\\" in model \
            or str(pure) != model \
            or not model.casefold().endswith(".vmdl_c"):
        raise ValueError("Invalid VPK model path")
    stock = _stock_index(vpk_path)
    entry = stock.entries.get(model)
    if entry is None:
        canonical = stock.casefold.get(model.casefold())
        if canonical is not None:
            model = canonical
            entry = stock.entries[canonical]
    if entry is None:
        raise ValueError("Named VPK resource missing: " + model)
    archive, offset, length, preload, crc = entry
    total = len(preload) + length
    if total > max_payload_bytes:
        raise ValueError("Named VPK model is larger than this build supports")
    index = Path(vpk_path)
    source = (index if archive == 0x7FFF
              else index.with_name(index.name[:-8] + "_" + f"{archive:03d}.vpk"))
    start = (offset + stock.header_size + stock.tree_size
             if archive == 0x7FFF else offset)
    with source.open("rb") as stream:
        stream.seek(start)
        payload = preload + stream.read(length)
    if len(payload) != total:
        raise ValueError("Truncated VPK resource payload")
    if binascii.crc32(payload) & 0xFFFFFFFF != crc:
        raise ValueError("VPK payload CRC mismatch")
    return payload


def read_vpk_asset_prefix(vpk_path, resource_path: str, *,
                          max_bytes: int = 65536) -> bytes | None:
    """Read up to ``max_bytes`` of a compiled ``.vmat_c`` or ``.vtex_c`` from ``pak01_dir.vpk``.

    Source 2 stores texture mips smallest-to-largest, so reading only a 32-48 KB
    prefix gives the full header plus all low mips up to 128x128 without touching
    multi-megabyte full-resolution mips on disk.
    """
    if not isinstance(resource_path, str) or not resource_path or max_bytes <= 0:
        return None
    normalized = resource_path.replace("\\", "/").strip()
    pure = PurePosixPath(normalized)
    if pure.is_absolute() or ".." in pure.parts:
        return None
    lowered = str(pure).casefold()
    if lowered.endswith(".vmat"):
        lowered += "_c"
    elif lowered.endswith(".vtex"):
        lowered += "_c"
    if not (lowered.endswith(".vmat_c") or lowered.endswith(".vtex_c")):
        return None
    try:
        stock = _stock_index(vpk_path)
    except (OSError, ValueError):
        return None
    entry = stock.assets.get(lowered)
    if entry is None:
        return None
    archive, offset, length, preload = entry
    if len(preload) >= max_bytes:
        return preload[:max_bytes]
    want_tail = min(length, max_bytes - len(preload))
    if want_tail <= 0:
        return preload
    index = Path(vpk_path)
    source = (index if archive == 0x7FFF
              else index.with_name(index.name[:-8] + "_" + f"{archive:03d}.vpk"))
    start = (offset + stock.header_size + stock.tree_size
             if archive == 0x7FFF else offset)
    try:
        with source.open("rb") as stream:
            stream.seek(start)
            tail = stream.read(want_tail)
    except OSError:
        return None
    return preload + tail


def display_name(model: str) -> str:
    """A clean label from a compiled model path (``ac_tall.vmdl_c`` -> ``AC Tall``)."""
    stem = PurePosixPath(model).name
    if stem.casefold().endswith(".vmdl_c"):
        stem = stem[:-len(".vmdl_c")]
    words = [word for word in re.split(r"[_\-\s]+", stem) if word]
    result = []
    for word in words:
        if word.isdigit():
            result.append(word)
        elif word.casefold() in _UPPER_WORDS:
            result.append(word.upper())
        else:
            result.append(word[:1].upper() + word[1:].lower())
    return " ".join(result) or stem or "Model"


def is_placeable(model: str) -> bool:
    """True for a stock compiled model path that belongs in the browser."""
    if not isinstance(model, str) or len(model) > 255:
        return False
    pure = PurePosixPath(model)
    if not model.casefold().endswith(".vmdl_c") or pure.is_absolute() \
            or ".." in pure.parts or "\\" in model or str(pure) != model:
        return False
    lower = model.casefold()
    if lower in ("models/error.vmdl_c", "error.vmdl_c"):
        return False
    if not lower.startswith("models/"):
        return False
    if lower.startswith(_JUNK_PREFIXES) or any(token in lower for token in _JUNK_TOKENS):
        return False
    return True


def _parent_stem(parent: str) -> str:
    """A short folder label for duplicate display names (``props_street`` -> ``street``)."""
    lower = parent.casefold()
    for prefix in ("props_", "prop_", "arch_", "models_"):
        if lower.startswith(prefix) and len(parent) > len(prefix):
            return parent[len(prefix):]
    return parent


def category_for(model: str) -> str:
    """One of :data:`CATEGORIES` for a stock model path."""
    from .object_model import is_character_model
    lower = model.casefold()
    if is_character_model(lower):
        return "Characters"
    if lower.startswith(_VEHICLE_PREFIXES) or "/vehicle" in lower:
        return "Vehicles"
    if lower.startswith(_FOLIAGE_PREFIXES) or any(word in lower for word in _FOLIAGE_WORDS):
        return "Foliage"
    if lower.startswith(_STREET_PREFIXES):
        return "Street"
    if lower.startswith(_ARCHITECTURE_PREFIXES):
        return "Architecture"
    if lower.startswith(_PROP_PREFIXES) or "/props_" in lower:
        return "Props"
    return "Misc"


def thumb_name(model: str) -> str:
    """The shared thumbnail stem: first 16 hex digits of the model path's SHA-1."""
    return hashlib.sha1(model.encode("utf-8")).hexdigest()[:16]


def thumb_relpath(model: str) -> str:
    return f"{THUMBS_DIR}/{thumb_name(model)}.png"


# -- persistent user favorites -------------------------------------------------
_FAVORITES_GUARD = threading.Lock()


def _stock_model_path(value) -> str | None:
    """A structurally valid stock ``.vmdl_c`` path, or ``None``."""
    if not isinstance(value, str) or not value or len(value) > 255:
        return None
    pure = PurePosixPath(value)
    if (not value.casefold().endswith(".vmdl_c") or pure.is_absolute()
            or ".." in pure.parts or "\\" in value or str(pure) != value
            or not value.casefold().startswith("models/")):
        return None
    return value


def _favorite_paths(value) -> frozenset[str]:
    """A bounded, validated path set from one JSON list (never raises)."""
    if not isinstance(value, list):
        return frozenset()
    paths = set()
    for item in value[:MAX_USER_FAVORITES]:
        path = _stock_model_path(item)
        if path is not None:
            paths.add(path)
    return frozenset(paths)


def read_user_favorites(cache_dir=None) -> tuple[frozenset[str], frozenset[str]]:
    """The user's ``(added, removed)`` overrides; corrupt or missing files are empty."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    try:
        document = json.loads((root / USER_FAVORITES_NAME).read_bytes().decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError):
        return frozenset(), frozenset()
    if not isinstance(document, dict) or document.get("format") != USER_FAVORITES_FORMAT:
        return frozenset(), frozenset()
    return _favorite_paths(document.get("added")), _favorite_paths(document.get("removed"))


def write_user_favorites(added, removed, cache_dir=None) -> Path:
    """Atomically write the bounded favorite overrides; returns the file path."""
    added_paths = sorted({path for path in map(_stock_model_path, added or ())
                          if path is not None})
    removed_paths = sorted({path for path in map(_stock_model_path, removed or ())
                            if path is not None})
    document = {"format": USER_FAVORITES_FORMAT,
                "added": added_paths[:MAX_USER_FAVORITES],
                "removed": removed_paths[:MAX_USER_FAVORITES]}
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    path = root / USER_FAVORITES_NAME
    _atomic_write(path, json.dumps(document, ensure_ascii=False,
                                   separators=(",", ":")).encode("utf-8"))
    return path


def _favorite_state(model: str, added, removed) -> bool:
    """``(FAVORITES | added) - removed`` for one catalog path."""
    return model in added or (model in _FAVORITE_SET and model not in removed)


def _apply_favorite_sets(catalog: Catalog, added, removed) -> Catalog:
    rows = tuple(ModelRow(row.id, row.category,
                          _favorite_state(row.model, added, removed),
                          row.name, row.model, row.thumb)
                 for row in catalog.rows)
    if rows == catalog.rows:
        return catalog
    return Catalog(catalog.vpk, catalog.size, catalog.mtime_ns, rows)


def apply_user_favorites(catalog: Catalog, cache_dir=None) -> Catalog:
    """Return ``catalog`` with the persisted favorite overrides applied.

    Overrides for paths that are not in this catalog are ignored, so a game
    build that drops a model never invents a row. The row order (and therefore
    every row ``id``) never changes here.
    """
    if not isinstance(catalog, Catalog):
        raise ValueError("Expected a stock model catalog")
    added, removed = read_user_favorites(cache_dir)
    return _apply_favorite_sets(catalog, added, removed)


def toggle_favorite(model_path, cache_dir=None) -> bool:
    """Toggle one catalog model's favorite bit and rewrite the native index.

    Returns the new favorite state. The catalog must already be cached (the
    browser has been opened at least once). The JSON cache and
    ``vpk_models.idx`` are rewritten atomically with the exact same rows, ids
    and order; only the row's favorite bit changes.
    """
    path = _stock_model_path(model_path)
    if path is None:
        raise ValueError("Choose a model from the stock catalog")
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    with _FAVORITES_GUARD:
        catalog = read_cache(root)
        if catalog is None:
            parsed = read_index(root)
            if parsed is None:
                raise ValueError("Open the model browser before changing favorites")
            header, rows = parsed
            catalog = Catalog(header[5], int(header[2]), int(header[3]), tuple(rows))
        if not any(row.model == path for row in catalog.rows):
            raise ValueError("Choose a model from the stock catalog")
        added, removed = read_user_favorites(root)
        favorite = not _favorite_state(path, added, removed)
        if favorite:
            added, removed = added | {path}, removed - {path}
        else:
            added, removed = added - {path}, removed | {path}
        write_user_favorites(added, removed, root)
        updated = _apply_favorite_sets(catalog, added, removed)
        _atomic_write(root / JSON_NAME, _json_document(updated))
        _atomic_write(root / INDEX_NAME, _index_document(updated))
        return favorite


def scan(vpk_path, *, cache_dir=None) -> Catalog:
    """Walk the stock VPK directory tree and build the catalog. No payload reads.

    Curated favorites come first (in :data:`FAVORITES` order), then every other
    row alphabetically. When ``cache_dir`` is given, the user's added/removed
    favorites are applied to the favorite bit (never to the order).
    """
    vpk = Path(vpk_path)
    if vpk.name.casefold() != STOCK_VPK_NAME:
        raise ValueError("The model catalog reads only the stock pak01_dir.vpk")
    size, mtime_ns = vpk_fingerprint(vpk)
    entries = panorama_assets.list_vpk_entries(
        vpk, suffixes=(".vmdl_c",), max_entries=_MAX_MODELS)
    models = sorted((model for model in entries if is_placeable(model)),
                    key=lambda value: (value not in _FAVORITE_SET,
                                       _FAVORITE_ORDER.get(value, 0),
                                       value.casefold(), value))
    if len(models) > _MAX_MODELS:
        raise ValueError("The stock model catalog is larger than this build supports")
    # Duplicate stems are common across architecture families; qualify those
    # rows with their parent folder so two tiles never read identically.
    stems = [display_name(model) for model in models]
    counts = {}
    for stem in stems:
        counts[stem] = counts.get(stem, 0) + 1
    rows = []
    for index, (model, stem) in enumerate(zip(models, stems)):
        name = stem
        if counts[stem] > 1:
            parent = PurePosixPath(model).parent.name
            if parent and parent not in ("models", "."):
                name = f"{stem} · {display_name(_parent_stem(parent))}"
        rows.append(ModelRow(index, category_for(model), model in _FAVORITE_SET,
                             name, model, thumb_relpath(model)))
    catalog = Catalog(str(vpk), size, mtime_ns, tuple(rows))
    return apply_user_favorites(catalog, cache_dir) if cache_dir is not None else catalog


def search(catalog: Catalog, query: str = "", category: str | None = None,
           *, favorites_only: bool = False, limit: int | None = None) -> list[ModelRow]:
    """Case-insensitive multi-token search with category filtering.

    Every whitespace-separated token must occur in the display name or the model
    path, so ``"street barrel"`` finds ``props_street/barrel_01``. ``category``
    accepts one of :data:`CATEGORY_FILTERS`; ``None`` means all.
    """
    if not isinstance(catalog, Catalog):
        raise ValueError("Expected a stock model catalog")
    if category is not None and category not in CATEGORY_FILTERS:
        raise ValueError("Unknown model category")
    tokens = str(query or "").casefold().split()
    favorite = category == "Favorites" or favorites_only
    rows = []
    for row in catalog.rows:
        if favorite and not row.favorite:
            continue
        if category not in (None, "All", "Favorites") and row.category != category:
            continue
        if tokens:
            haystack = row.name.casefold() + " " + row.model.casefold()
            if not all(token in haystack for token in tokens):
                continue
        rows.append(row)
        if limit is not None and len(rows) >= limit:
            break
    return rows


def _json_document(catalog: Catalog) -> bytes:
    document = {
        "format": CACHE_FORMAT,
        "vpk": {"path": catalog.vpk, "size": catalog.size, "mtime_ns": catalog.mtime_ns},
        "categories": list(CATEGORIES),
        "count": len(catalog.rows),
        "models": [row.to_dict() for row in catalog.rows],
    }
    return json.dumps(document, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def _index_document(catalog: Catalog) -> bytes:
    header = (INDEX_HEADER_MAGIC, str(CACHE_FORMAT), str(catalog.size),
              str(catalog.mtime_ns), str(len(catalog.rows)), catalog.vpk)
    lines = ["\t".join(header)]
    for row in catalog.rows:
        lines.append("\t".join((
            str(row.id), row.category, "1" if row.favorite else "0",
            _field(row.name), _field(row.model), _field(row.thumb))))
    return ("\n".join(lines) + "\n").encode("utf-8")


def _field(value: str) -> str:
    """Tab-separated fields cannot carry tabs or newlines; none are legal in a path."""
    return str(value).replace("\t", " ").replace("\r", " ").replace("\n", " ")


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp",
                                             dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        try:
            if os.path.exists(temporary):
                os.unlink(temporary)
        except OSError:
            pass


def write_cache(catalog: Catalog, cache_dir=None) -> Path:
    """Write the JSON cache and the native index, both atomically."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    root.mkdir(parents=True, exist_ok=True)
    _atomic_write(root / JSON_NAME, _json_document(catalog))
    _atomic_write(root / INDEX_NAME, _index_document(catalog))
    return root


def _catalog_from_document(document, expected) -> Catalog | None:
    if not isinstance(document, dict) or document.get("format") != CACHE_FORMAT:
        return None
    vpk = document.get("vpk")
    if not isinstance(vpk, dict):
        return None
    try:
        size, mtime_ns = int(vpk["size"]), int(vpk["mtime_ns"])
        path = str(vpk["path"])
    except (KeyError, TypeError, ValueError):
        return None
    if expected is not None and (size, mtime_ns) != expected:
        return None
    models = document.get("models")
    if not isinstance(models, list) or len(models) > _MAX_MODELS:
        return None
    if "count" in document and document["count"] != len(models):
        return None
    rows = []
    for index, raw in enumerate(models):
        if not isinstance(raw, dict) or set(raw) != {"id", "category", "favorite", "name",
                                                     "model", "thumb"}:
            return None
        if raw["id"] != index or raw["category"] not in CATEGORIES \
                or type(raw["favorite"]) is not bool \
                or not isinstance(raw["name"], str) or not raw["name"] \
                or not is_placeable(raw["model"]) \
                or raw["thumb"] != thumb_relpath(raw["model"]):
            return None
        rows.append(ModelRow(index, raw["category"], raw["favorite"], raw["name"],
                             raw["model"], raw["thumb"]))
    return Catalog(path, size, mtime_ns, tuple(rows))


def read_cache(cache_dir=None, expected=None) -> Catalog | None:
    """Read the JSON cache, or ``None`` when it is missing, stale or malformed."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    try:
        raw = (root / JSON_NAME).read_bytes()
        document = json.loads(raw.decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError):
        return None
    return _catalog_from_document(document, expected)


def read_index(cache_dir=None) -> tuple[tuple[str, ...], list[ModelRow]] | None:
    """Parse the native index back into ``(header, rows)``; ``None`` when malformed."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    try:
        text = (root / INDEX_NAME).read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        return None
    lines = text.splitlines()
    if not lines:
        return None
    header = tuple(lines[0].split("\t"))
    if len(header) != 6 or header[0] != INDEX_HEADER_MAGIC \
            or header[1] != str(CACHE_FORMAT):
        return None
    rows = []
    for line in lines[1:]:
        fields = line.split("\t")
        if len(fields) != 6:
            return None
        try:
            row = ModelRow(int(fields[0]), fields[1], fields[2] == "1", fields[3],
                           fields[4], fields[5])
        except ValueError:
            return None
        if row.id != len(rows) or row.category not in CATEGORIES \
                or fields[2] not in ("0", "1") or not is_placeable(row.model) \
                or row.thumb != thumb_relpath(row.model):
            return None
        rows.append(row)
    try:
        count = int(header[4])
    except ValueError:
        return None
    if count != len(rows):
        return None
    return header, rows


def load_catalog(vpk_path=None, *, cache_dir=None, force: bool = False) -> Catalog:
    """Return the catalog for ``vpk_path``, rebuilding the cache when stale.

    ``vpk_path`` may be any path :func:`resolve_vpk` understands. A missing
    stock VPK raises ``ValueError`` so the caller can show a plain message.
    Persisted user favorites are applied to the favorite bit; they never change
    the row order.
    """
    vpk = resolve_vpk(vpk_path)
    if vpk is None:
        raise ValueError("Choose the Deadlock installation to browse its stock models")
    expected = vpk_fingerprint(vpk)
    if not force:
        cached = read_cache(cache_dir, expected)
        if cached is not None:
            cached = apply_user_favorites(cached, cache_dir)
            index = read_index(cache_dir)
            try:
                stale = (index is None or int(index[0][2]) != cached.size
                         or int(index[0][3]) != cached.mtime_ns
                         or len(index[1]) != len(cached.rows)
                         or [row.favorite for row in index[1]]
                         != [row.favorite for row in cached.rows])
            except (IndexError, TypeError, ValueError):
                stale = True
            if stale:
                write_cache(cached, cache_dir)   # repair a missing/stale native index
            return cached
    catalog = scan(vpk, cache_dir=cache_dir)
    if catalog.fingerprint != expected:
        # The VPK changed while the tree was read; the next call retries.
        raise ValueError("Deadlock's stock archive is changing; try the model browser again")
    write_cache(catalog, cache_dir)
    return catalog


def catalog_signature(catalog: Catalog) -> tuple:
    """A cheap change token for UI/publication caches."""
    return (catalog.vpk, catalog.size, catalog.mtime_ns, len(catalog.rows))


__all__ = [
    "CACHE_FORMAT", "CATEGORIES", "CATEGORY_FILTERS", "Catalog", "FAVORITES",
    "INDEX_HEADER_COLUMNS", "INDEX_HEADER_MAGIC", "JSON_NAME", "INDEX_NAME",
    "MAX_MODEL_BYTES", "MAX_USER_FAVORITES", "ModelRow", "THUMBS_DIR",
    "USER_FAVORITES_FORMAT", "USER_FAVORITES_NAME", "apply_user_favorites",
    "catalog_signature", "category_for", "clear_entry_cache", "default_cache_dir",
    "display_name", "is_placeable", "load_catalog", "read_cache", "read_index",
    "read_user_favorites", "read_vpk_entry", "resolve_vpk", "scan", "search",
    "thumb_name", "thumb_relpath", "toggle_favorite", "vpk_fingerprint",
    "write_cache", "write_user_favorites",
]
