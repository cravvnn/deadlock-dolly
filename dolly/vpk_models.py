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
import struct
import tempfile
import threading

from . import panorama_assets

# 3: hero and NPC bodies moved from Misc to the new Characters category.
# 4: hero bodies carry their official Deadlock names (``astro`` -> Holliday).
CACHE_FORMAT = 4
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
PROP_CATEGORY_FILTERS = ("All", "Favorites", "Props", "Street", "Architecture",
                         "Vehicles", "Foliage", "Misc")
CHARACTER_SUBCATEGORIES = ("All", "Favorites", "Heroes", "Modded", "WIP / Legacy",
                           "Weapons & Gear", "NPCs & Bosses")

_CURRENT_HERO_PATHS = frozenset((
    "models/heroes_wip/abrams/abrams",
    "models/heroes_staging/archer/archer",
    "models/heroes_staging/astro/astro",
    "models/heroes_staging/bebop/bebop",
    "models/heroes_wip/bookworm/bookworm",
    "models/heroes_staging/chrono/chrono",
    "models/heroes_staging/digger/digger",
    "models/heroes_wip/doorman_v2/doorman",
    "models/heroes_wip/drifter/drifter",
    "models/heroes_wip/dynamo/dynamo",
    "models/heroes_wip/familiar/familiar",
    "models/heroes_wip/familiar/familiar_wip",
    "models/heroes_wip/fencer/fencer",
    "models/heroes_wip/frank/frank",
    "models/heroes_wip/geist/geist",
    "models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner",
    "models/heroes_staging/haze/haze",
    "models/heroes_staging/hornet_v3/hornet",
    "models/heroes_wip/inferno/inferno",
    "models/heroes_wip/ivy/ivy",
    "models/heroes_staging/kelvin_v2/kelvin",
    "models/heroes_wip/lash/lash",
    "models/heroes_staging/magician_v2/magician",
    "models/heroes_wip/mcginnis/mcginnis",
    "models/heroes_staging/mirage_v2/mirage",
    "models/heroes_staging/nano/nano_v2/nano",
    "models/heroes_wip/necro/necro",
    "models/heroes_wip/pocket/pocket",
    "models/heroes_wip/priest/priest",
    "models/heroes_wip/punkgoat/punkgoat",
    "models/heroes_staging/shiv/shiv",
    "models/heroes_wip/unicorn/unicorn",
    "models/heroes_wip/vampirebat/vampirebat",
    "models/heroes_staging/viper/viper",
    "models/heroes_staging/viscous/viscous",
    "models/heroes_staging/warden/warden",
    "models/heroes_wip/werewolf/werewolf",
    "models/heroes_wip/werewolf/transform/werewolf_transform",
    "models/heroes_wip/wraith/wraith",
    "models/heroes_staging/yamato_v2/yamato",
))
_LEGACY_HERO_PATHS = frozenset((
    "models/heroes_staging/archer_v2/archer_v2",
    "models/heroes_wip/artist/artist",
    "models/heroes_staging/atlas_detective_v2/atlas_detective",
    "models/heroes_wip/baba/baba",
    "models/heroes_wip/chessmaster/chessmaster",
    "models/heroes_wip/deadpack/deadpack",
    "models/heroes_staging/engineer/engineer",
    "models/heroes_wip/frank/artsource/basebody/frank_basebody",
    "models/heroes_staging/gen_man/gen_man",
    "models/heroes_wip/gen_man/gen_man",
    "models/heroes_staging/ghost/ghost",
    "models/heroes_staging/inferno_v4/inferno",
    "models/heroes_staging/magician/magician",
    "models/heroes_wip/nurse/nurse",
    "models/heroes_staging/operative/operative",
    "models/heroes_staging/prof_dynamo/prof_dynamo",
    "models/heroes_wip/ratking/ratking",
    "models/heroes_staging/shiv_ult/shiv_ult",
    "models/heroes_staging/synth/synth",
    "models/heroes_staging/tengu/tengu_v2/tengu",
    "models/heroes_staging/viscous/viscous_inflated",
    "models/heroes_staging/wraith/wraith",
    "models/heroes_staging/wraith_gen_man/wraith_gen_man",
    "models/heroes_staging/wraith_magician/wraith_magician",
    "models/heroes_staging/wrecker/wrecker",
))
_WEAPON_TOKENS = (
    "gun", "weapon", "sword", "bow", "arrow", "hat", "bomb", "projectile", "turret",
    "pet", "owl", "pigeon", "feather", "effect", "pickscreen", "picker", "pillow",
    "helper", "stage", "bubble", "hourglass", "crane", "hand", "mortar", "crossbow",
    "statue", "prefab", "boulder", "swoosh", "ability", "dagger", "spray", "bat",
    "chain", "nail", "bell", "door", "trolley", "key", "dragon", "horse", "shield",
    "canister", "gravestone", "grave", "ampoule", "piece", "grenade", "armor", "knights",
    "boot", "scraps", "crow", "leaf", "bg", "wall", "roller", "nashala", "profanity",
)
_VPK_CHUNK_RE = re.compile(r"_\d{3}\.vpk$", re.IGNORECASE)
_VPK_NUM_RE = re.compile(r"(\d+)")
_GAMEINFO_PATH_RE = re.compile(r'^\s*(?:Game|Mod)\s+"?([^"\s/][^"\r\n]*?)"?\s*(?://.*)?$', re.IGNORECASE)
MODS_SIG_NAME = ".mods_sig"
# Virtual prefix inside Dolly's session-only pak03_dir.vpk holding untouched
# stock .vmdl_c copies of character models overridden by active custom mods,
# so both the modded skin and the stock character can coexist in one scene.
DOLLY_STOCK_PREFIX = "models/dolly_stock/"
STOCK_SHADOW_VPK_NAME = "pak03_dir.vpk"
_VPK_SIGNATURE = 0x55AA1234
_VPK_VERSION = 2
_VPK_INLINE_ARCHIVE = 0x7FFF
_VPK_ENTRY_TERMINATOR = 0xFFFF


def is_dolly_stock_shadow_path(model: str) -> bool:
    """True for a session shadow path aliasing an untouched stock character model."""
    return isinstance(model, str) and model.replace("\\", "/").casefold().startswith(DOLLY_STOCK_PREFIX)


def canonical_model_path(model: str) -> str:
    """Strip ``models/dolly_stock/`` back to ``models/`` for hero/clip/preset lookup."""
    if not isinstance(model, str):
        return ""
    norm = model.replace("\\", "/")
    if norm.casefold().startswith(DOLLY_STOCK_PREFIX):
        return "models/" + norm[len(DOLLY_STOCK_PREFIX):]
    return norm


def dolly_stock_shadow_path(model: str) -> str:
    """Map a stock ``models/...`` path to its ``models/dolly_stock/...`` shadow path."""
    norm = str(model).replace("\\", "/")
    if norm.casefold().startswith(DOLLY_STOCK_PREFIX):
        return norm
    if norm.casefold().startswith("models/"):
        return DOLLY_STOCK_PREFIX + norm[len("models/"):]
    return DOLLY_STOCK_PREFIX + norm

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
    mod_pack: str = ""

    def to_dict(self) -> dict:
        data = {"id": self.id, "category": self.category, "favorite": self.favorite,
                "name": self.name, "model": self.model, "thumb": self.thumb}
        if self.mod_pack:
            data["mod_pack"] = self.mod_pack
        return data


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


def _vpk_sort_key(path: Path) -> tuple:
    """Natural numeric sort key so ``pak02_dir.vpk`` precedes ``pak10_dir.vpk``."""
    parts = _VPK_NUM_RE.split(path.name.casefold())
    return tuple((0, int(part)) if part.isdigit() else (1, part) for part in parts)


def _is_dolly_session_dir(candidate: Path, game_dir: Path) -> bool:
    """True when ``candidate`` lies inside a temporary ``citadel_dolly_*`` overlay."""
    try:
        rel = candidate.resolve().relative_to(game_dir.resolve())
    except (OSError, ValueError):
        return False
    return bool(rel.parts) and rel.parts[0].casefold().startswith("citadel_dolly_")


def _resolve_mod_dirs(vpk_path, *, mod_mounts=None, skip_mods: bool = False) -> tuple[Path, ...]:
    """Mounted custom mod directories in highest-priority-first order.

    Always excludes Dolly's own temporary ``citadel_dolly_*`` overlay directories
    so an active session's ``cvar_unlocker/pak03_dir.vpk`` is never scanned back
    in as a custom mod.
    """
    if skip_mods:
        return ()
    stock = Path(vpk_path)
    citadel_dir = stock.parent
    game_dir = citadel_dir.parent
    try:
        citadel_resolved = citadel_dir.resolve()
    except OSError:
        citadel_resolved = citadel_dir
    search_dirs: list[Path] = []
    seen_dirs: set[str] = set()

    def _add_dir(candidate: Path) -> None:
        try:
            resolved = candidate.resolve()
        except OSError:
            return
        key = str(resolved).casefold()
        if key in seen_dirs or resolved == citadel_resolved:
            return
        if _is_dolly_session_dir(resolved, game_dir):
            return
        if resolved.is_dir():
            seen_dirs.add(key)
            search_dirs.append(resolved)

    def _add_raw(raw_path: str) -> None:
        raw_rel = str(raw_path or "").strip().replace("\\", "/")
        if not raw_rel or "*" in raw_rel:
            return
        low = raw_rel.lower().strip("/")
        first = low.split("/", 1)[0]
        if low in ("citadel", "citadel_lv", "core", "|gameinfo_path|.") or first.startswith("citadel_dolly_"):
            return
        if low.startswith("|gameinfo_path|"):
            sub = raw_rel[len("|gameinfo_path|"):].lstrip("/")
            if sub and sub != ".":
                _add_dir(citadel_dir / sub)
            return
        _add_dir(game_dir / raw_rel)

    if mod_mounts is not None:
        for mount in mod_mounts:
            if isinstance(mount, (tuple, list)) and len(mount) >= 2:
                _add_raw(str(mount[1]))
            elif isinstance(mount, dict):
                _add_raw(str(mount.get("path", "")))
            else:
                _add_raw(str(mount))
        return tuple(search_dirs)

    gi = citadel_dir / "gameinfo.gi"
    if gi.is_file():
        try:
            text = gi.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            text = ""
        in_search = False
        for line in text.splitlines():
            stripped = line.strip()
            if not in_search:
                if stripped.lower().startswith("searchpaths"):
                    in_search = True
                continue
            if stripped.startswith("}"):
                break
            if stripped.startswith("//"):
                continue
            match = _GAMEINFO_PATH_RE.match(line)
            if not match:
                continue
            _add_raw(match.group(1))

    # Only fall back to citadel/addons when gameinfo.gi is absent; when
    # gameinfo.gi exists, trust its SearchPaths so unmounted addon folders
    # are not falsely shown as active mods.
    if not gi.is_file():
        _add_dir(citadel_dir / "addons")

    return tuple(search_dirs)


def discover_mod_vpks(vpk_path, *, mod_mounts=None, skip_mods: bool = False) -> tuple[Path, ...]:
    """Installed custom mod VPKs in ascending priority (lowest first, highest last).

    Reads ``citadel/gameinfo.gi`` ``SearchPaths`` (matching Deadlock Mod Manager,
    Grimoire Mod Manager and manual ``gameinfo.gi`` addon paths) while ignoring
    Dolly's own temporary ``citadel_dolly_*`` session overlays. When ``mod_mounts``
    is provided, restricts discovery to those exact mount paths. Unreadable or
    missing folders are silently skipped.
    """
    search_dirs = _resolve_mod_dirs(vpk_path, mod_mounts=mod_mounts, skip_mods=skip_mods)
    # Convert highest-first search_dirs into ascending overlay order (lowest first,
    # highest last so later overlays win). Inside one folder, pak01 < pak02 < pak10.
    ordered: list[Path] = []
    seen_vpks: set[str] = set()
    for folder in reversed(search_dirs):
        try:
            vpks = sorted(
                (p for p in folder.glob("*.vpk")
                 if p.is_file() and (p.name.casefold().endswith("_dir.vpk")
                                     or not _VPK_CHUNK_RE.search(p.name))),
                key=_vpk_sort_key,
            )
        except OSError:
            continue
        for vpk in vpks:
            key = str(vpk).casefold()
            if key not in seen_vpks:
                seen_vpks.add(key)
                ordered.append(vpk)
    return tuple(ordered)


def discover_loose_mod_models(vpk_path, *, mod_mounts=None,
                              skip_mods: bool = False) -> tuple[tuple[str, Path, Path], ...]:
    """Loose (unpacked) ``models/**/*.vmdl_c`` files in mounted mod dirs, ascending priority."""
    search_dirs = _resolve_mod_dirs(vpk_path, mod_mounts=mod_mounts, skip_mods=skip_mods)
    found: list[tuple[str, Path, Path]] = []
    for folder in reversed(search_dirs):
        models_root = folder / "models"
        try:
            if not models_root.is_dir() or models_root.is_symlink():
                continue
        except OSError:
            continue
        try:
            paths = sorted(models_root.rglob("*.vmdl_c"), key=lambda p: str(p).casefold())
        except OSError:
            continue
        for file_path in paths:
            if len(found) >= _MAX_MODELS:
                return tuple(found)
            try:
                if not file_path.is_file() or file_path.is_symlink():
                    continue
                rel = file_path.relative_to(folder).as_posix()
            except (OSError, ValueError):
                continue
            if len(rel) > 255 or is_dolly_stock_shadow_path(rel):
                continue
            found.append((rel, file_path, folder))
    return tuple(found)


def _discover_loose_mod_assets(search_dirs: tuple[Path, ...]) -> tuple[tuple[str, Path], ...]:
    """Loose ``.vmat_c`` / ``.vtex_c`` files under ``models/`` or ``materials/``, ascending priority."""
    found: list[tuple[str, Path]] = []
    for folder in reversed(search_dirs):
        for root_name in ("models", "materials"):
            sub = folder / root_name
            try:
                if not sub.is_dir() or sub.is_symlink():
                    continue
            except OSError:
                continue
            for ext in ("*.vmat_c", "*.vtex_c"):
                try:
                    paths = sorted(sub.rglob(ext), key=lambda p: str(p).casefold())
                except OSError:
                    continue
                for file_path in paths:
                    try:
                        if not file_path.is_file() or file_path.is_symlink():
                            continue
                        rel = file_path.relative_to(folder).as_posix().casefold()
                    except (OSError, ValueError):
                        continue
                    found.append((rel, file_path))
    return tuple(found)


def _mod_mounts_cache_key(mod_mounts) -> tuple[str, ...] | None:
    if mod_mounts is None:
        return None
    out: list[str] = []
    for mount in mod_mounts:
        if isinstance(mount, (tuple, list)) and len(mount) >= 2:
            raw = str(mount[1])
        elif isinstance(mount, dict):
            raw = str(mount.get("path", ""))
        else:
            raw = str(mount)
        norm = raw.strip().replace("\\", "/").strip("/").casefold()
        if norm:
            out.append(norm)
    return tuple(out)


_MOD_FP_TTL_S = 2.0
_MOD_FP_CACHE: dict[tuple[str, tuple[str, ...] | None], tuple[float, str]] = {}
_MOD_FP_GUARD = threading.Lock()


def mod_fingerprint(vpk_path, *, mod_mounts=None, skip_mods: bool = False) -> str:
    """Deterministic fingerprint of active custom mod VPKs and loose models."""
    if skip_mods:
        return "vanilla|shadow2"
    import time
    cache_key = (str(Path(vpk_path).resolve()).casefold(),
                 tuple(str(m) for m in mod_mounts) if mod_mounts is not None else None)
    now = time.monotonic()
    with _MOD_FP_GUARD:
        cached = _MOD_FP_CACHE.get(cache_key)
        if cached is not None and now - cached[0] < _MOD_FP_TTL_S:
            return cached[1]
    mods = discover_mod_vpks(vpk_path, mod_mounts=mod_mounts)
    loose = discover_loose_mod_models(vpk_path, mod_mounts=mod_mounts)
    if not mods and not loose:
        result = ""
    else:
        hasher = hashlib.sha1()
        for vpk in mods:
            try:
                st = vpk.stat()
            except OSError:
                continue
            hasher.update(f"vpk|{vpk.resolve()}|{st.st_size}|{st.st_mtime_ns}\n".encode("utf-8"))
        for rel, file_path, _folder in loose:
            try:
                st = file_path.stat()
            except OSError:
                continue
            hasher.update(f"loose|{rel}|{file_path.resolve()}|{st.st_size}|{st.st_mtime_ns}\n".encode("utf-8"))
        result = hasher.hexdigest()[:16] + "|shadow2"
    with _MOD_FP_GUARD:
        if len(_MOD_FP_CACHE) >= 32:
            _MOD_FP_CACHE.clear()
        _MOD_FP_CACHE[cache_key] = (now, result)
    return result


class _StockIndex:
    """A parsed stock + custom-mod overlay model/material/texture entry map."""

    __slots__ = ("fingerprint", "mod_sig", "entries", "casefold", "assets",
                 "stock_entries", "stock_casefold", "stock_assets",
                 "modded_models", "modded_assets")

    def __init__(self, fingerprint, mod_sig, entries, assets,
                 stock_entries=None, stock_assets=None,
                 modded_models=frozenset(), modded_assets=frozenset()):
        self.fingerprint = fingerprint
        self.mod_sig = mod_sig
        self.entries = entries
        self.casefold = {name.casefold(): name for name in entries}
        self.assets = assets
        self.stock_entries = stock_entries if stock_entries is not None else entries
        self.stock_casefold = {name.casefold(): name for name in self.stock_entries}
        self.stock_assets = stock_assets if stock_assets is not None else assets
        self.modded_models = modded_models
        self.modded_assets = modded_assets


_ENTRY_CACHE: dict[str, _StockIndex] = {}
_ENTRY_CACHE_GUARD = threading.Lock()


def _stock_index(vpk_path, *, mod_mounts=None, skip_mods: bool = False) -> _StockIndex:
    index = Path(vpk_path)
    if index.name.casefold() != STOCK_VPK_NAME:
        raise ValueError("The model browser reads only the stock pak01_dir.vpk")
    stat = index.stat()
    fingerprint = (int(stat.st_size), int(stat.st_mtime_ns))
    mounts_key = _mod_mounts_cache_key(mod_mounts)
    mod_sig = mod_fingerprint(index, mod_mounts=mod_mounts, skip_mods=skip_mods)
    key = (str(index.resolve()).casefold(), mounts_key, bool(skip_mods))
    with _ENTRY_CACHE_GUARD:
        cached = _ENTRY_CACHE.get(key)
        if cached is not None and cached.fingerprint == fingerprint and cached.mod_sig == mod_sig:
            return cached
    header_size, tree_size, tree = panorama_assets._read_vpk_tree(
        index, _MAX_TREE_BYTES)
    entries = {}
    casefold_map = {}
    assets = {}
    for name, crc, preload, archive, offset, length in \
            panorama_assets._iter_vpk_tree(tree):
        lowered = name.casefold()
        if lowered.endswith(".vmdl_c"):
            entries[name] = (index, header_size, tree_size, archive, offset, length, preload, crc)
            casefold_map[lowered] = name
        elif lowered.endswith(".vmat_c") or lowered.endswith(".vtex_c"):
            assets[lowered] = (index, header_size, tree_size, archive, offset, length, preload)

    # Snapshot untouched stock tables before overlaying custom mod VPKs so
    # shadow stock coexistence entries and thumbnails can always read stock bytes.
    stock_entries = dict(entries)
    stock_assets = dict(assets)

    # Overlay custom mod VPKs and loose files in ascending priority (highest-priority mod wins).
    modded_models: set[str] = set()
    modded_assets: set[str] = set()
    search_dirs = _resolve_mod_dirs(index, mod_mounts=mod_mounts, skip_mods=skip_mods)
    for mod_vpk in discover_mod_vpks(index, mod_mounts=mod_mounts, skip_mods=skip_mods):
        try:
            m_hdr, m_tree_sz, m_tree = panorama_assets._read_vpk_tree(
                mod_vpk, _MAX_TREE_BYTES)
            for name, crc, preload, archive, offset, length in \
                    panorama_assets._iter_vpk_tree(m_tree):
                lowered = name.casefold()
                if is_dolly_stock_shadow_path(lowered):
                    continue
                if lowered.endswith(".vmdl_c"):
                    canonical = casefold_map.get(lowered, name)
                    entries[canonical] = (mod_vpk, m_hdr, m_tree_sz, archive, offset, length, preload, crc)
                    casefold_map[lowered] = canonical
                    modded_models.add(lowered)
                elif lowered.endswith(".vmat_c") or lowered.endswith(".vtex_c"):
                    assets[lowered] = (mod_vpk, m_hdr, m_tree_sz, archive, offset, length, preload)
                    modded_assets.add(lowered)
        except Exception:
            continue
    for rel, file_path, _folder in discover_loose_mod_models(index, mod_mounts=mod_mounts, skip_mods=skip_mods):
        lowered = rel.casefold()
        if is_dolly_stock_shadow_path(lowered):
            continue
        try:
            st = file_path.stat()
        except OSError:
            continue
        canonical = casefold_map.get(lowered, rel)
        entries[canonical] = (file_path, -1, 0, -1, 0, int(st.st_size), b"", int(st.st_mtime_ns) & 0xFFFFFFFF)
        casefold_map[lowered] = canonical
        modded_models.add(lowered)
    for rel_lower, file_path in _discover_loose_mod_assets(search_dirs):
        try:
            size = int(file_path.stat().st_size)
        except OSError:
            continue
        assets[rel_lower] = (file_path, -1, 0, -1, 0, size, b"")
        modded_assets.add(rel_lower)

    parsed = _StockIndex(fingerprint, mod_sig, entries, assets,
                         stock_entries, stock_assets,
                         frozenset(modded_models), frozenset(modded_assets))
    with _ENTRY_CACHE_GUARD:
        _ENTRY_CACHE[key] = parsed
    return parsed


def is_modded_model(vpk_path, model: str) -> bool:
    """True when ``model`` is supplied or overridden by an active custom mod VPK."""
    if not vpk_path or not isinstance(model, str) or not model:
        return False
    try:
        stock = _stock_index(vpk_path)
    except (OSError, ValueError):
        return False
    return model.casefold() in stock.modded_models


def mod_model_stamp(vpk_path, model: str) -> str:
    """Change stamp when ``model`` comes from a custom mod VPK (``""`` for stock)."""
    if not vpk_path or not isinstance(model, str) or not model:
        return ""
    try:
        stock = _stock_index(vpk_path)
    except (OSError, ValueError):
        return ""
    lowered = model.casefold()
    if lowered not in stock.modded_models:
        return ""
    canonical = stock.casefold.get(lowered)
    if canonical is None:
        return ""
    src_vpk, _hdr, _tsz, _arch, _off, _len, _pre, crc = stock.entries[canonical]
    return f"{stock.mod_sig}:{crc:08x}:{src_vpk.name}"


def clear_entry_cache() -> None:
    """Drop the parsed stock entry map (tests and a game update only)."""
    with _ENTRY_CACHE_GUARD:
        _ENTRY_CACHE.clear()
        _CLIP_CACHE.clear()
    with _MOD_FP_GUARD:
        _MOD_FP_CACHE.clear()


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
                   max_payload_bytes: int = MAX_MODEL_BYTES,
                   stock_only: bool = False) -> bytes:
    """Read one compiled model's full payload from ``pak01_dir.vpk`` (or active mod overlay).

    When ``stock_only=True`` or ``model`` uses the ``models/dolly_stock/`` shadow
    prefix, reads the untouched stock bytes from ``pak01_dir.vpk`` regardless of
    any active custom mod overriding the canonical path.
    """
    if not isinstance(model, str) or not model:
        raise ValueError("Choose a stock model to read")
    pure = PurePosixPath(model)
    if pure.is_absolute() or ".." in pure.parts or "\\" in model \
            or str(pure) != model \
            or not model.casefold().endswith(".vmdl_c"):
        raise ValueError("Invalid VPK model path")
    if is_dolly_stock_shadow_path(model):
        stock_only = True
        model = canonical_model_path(model)
    stock = _stock_index(vpk_path)
    table = stock.stock_entries if stock_only else stock.entries
    cf_table = stock.stock_casefold if stock_only else stock.casefold
    entry = table.get(model)
    if entry is None:
        canonical = cf_table.get(model.casefold())
        if canonical is not None:
            model = canonical
            entry = table[canonical]
    if entry is None:
        raise ValueError("Named VPK resource missing: " + model)
    src_vpk, hdr_size, tree_size, archive, offset, length, preload, crc = entry
    if hdr_size == -1:
        if length > max_payload_bytes:
            raise ValueError("Named VPK model is larger than this build supports")
        return src_vpk.read_bytes()
    total = len(preload) + length
    if total > max_payload_bytes:
        raise ValueError("Named VPK model is larger than this build supports")
    source = (src_vpk if archive == 0x7FFF
              else src_vpk.with_name(src_vpk.name[:-8] + "_" + f"{archive:03d}.vpk"))
    start = (offset + hdr_size + tree_size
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
                          max_bytes: int = 65536,
                          stock_only: bool = False) -> bytes | None:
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
    assets = stock.stock_assets if stock_only else stock.assets
    entry = assets.get(lowered)
    if entry is None:
        return None
    src_vpk, hdr_size, tree_size, archive, offset, length, preload = entry
    if hdr_size == -1:
        try:
            with src_vpk.open("rb") as stream:
                return stream.read(max_bytes)
        except OSError:
            return None
    if len(preload) >= max_bytes:
        return preload[:max_bytes]
    want_tail = min(length, max_bytes - len(preload))
    if want_tail <= 0:
        return preload
    source = (src_vpk if archive == 0x7FFF
              else src_vpk.with_name(src_vpk.name[:-8] + "_" + f"{archive:03d}.vpk"))
    start = (offset + hdr_size + tree_size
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


# Official Deadlock hero names keyed by the hero body model's file stem (the
# internal codename). Only hero body models under the hero folders use them
# (see :func:`hero_display_name`); a prop that merely shares a word keeps its
# plain path-derived label.
HERO_DISPLAY_NAMES = {
    # Current heroes.
    "abrams": "Abrams",
    "archer": "Grey Talon",
    "astro": "Holliday",
    "bebop": "Bebop",
    "bookworm": "Paige",
    "chrono": "Paradox",
    "digger": "Mo & Krill",
    "doorman": "The Doorman",
    "drifter": "Drifter",
    "dynamo": "Dynamo",
    "familiar": "Rem",
    "familiar_wip": "Rem (WIP)",
    "fencer": "Apollo",
    "frank": "Victor",
    "geist": "Lady Geist",
    "gigawatt": "Seven",
    "gigawatt_prisoner": "Seven",
    "haze": "Haze",
    "hornet": "Vindicta",
    "inferno": "Infernus",
    "ivy": "Ivy",
    "kelvin": "Kelvin",
    "lash": "Lash",
    "magician": "Sinclair",
    "mcginnis": "McGinnis",
    "mirage": "Mirage",
    "nano": "Calico",
    "necro": "Graves",
    "pocket": "Pocket",
    "priest": "Venator",
    "punkgoat": "Billy",
    "shiv": "Shiv",
    "unicorn": "Celeste",
    "vampirebat": "Mina",
    "viper": "Vyper",
    "viscous": "Viscous",
    "warden": "Warden",
    "werewolf": "Silver",
    "werewolf_transform": "Silver (Transformed)",
    "wraith": "Wraith",
    "yamato": "Yamato",
    # Legacy, unreleased and work-in-progress heroes.
    "archer_v2": "Grey Talon",
    "artist": "Violet",
    "atlas": "Abrams",
    "atlas_detective": "Abrams Detective",
    "baba": "Baba",
    "chessmaster": "Solomon",
    "deadpack": "Deadman Danny",
    "engineer": "McGinnis",
    "forge": "McGinnis",
    "frank_basebody": "Victor Basebody",
    "ghost": "Lady Geist",
    "krill": "Mo & Krill",
    "nurse": "Nurse Harrow",
    "operative": "Raven",
    "orion": "Grey Talon",
    "prof_dynamo": "Prof. Dynamo",
    "ratking": "Rat King",
    "slork": "Fathom",
    "synth": "Pocket",
    "tengu": "Ivy",
    "wrecker": "Wrecker",
    "yakuza": "The Boss",
}
# Older codenames that never appear in the current body's model path, so a
# search for them still finds the hero (mirrored by native
# dolly_sandbox_catalog.cpp hero_search_aliases).
HERO_SEARCH_ALIASES = {
    "abrams": ("atlas",),
    "archer": ("orion",),
    "archer_v2": ("orion",),
    "digger": ("krill",),
    "engineer": ("forge",),
    "geist": ("ghost",),
    "ivy": ("tengu",),
    "mcginnis": ("engineer", "forge"),
    "pocket": ("synth",),
}
_HERO_BODY_PREFIXES = ("models/heroes/", "models/heroes_wip/", "models/heroes_staging/")
_CURRENT_HERO_NAMES = frozenset(HERO_DISPLAY_NAMES[path.rsplit("/", 1)[1]]
                                for path in _CURRENT_HERO_PATHS
                                if path.rsplit("/", 1)[1] in HERO_DISPLAY_NAMES)


def _model_view(model: str) -> str:
    """Canonical lowercase path without the ``.vmdl_c`` / ``.vmdl`` suffix."""
    lo = canonical_model_path(str(model or "")).casefold()
    if lo.endswith(".vmdl_c"):
        return lo[:-7]
    if lo.endswith(".vmdl"):
        return lo[:-5]
    return lo


def hero_codename(model: str) -> str:
    """The internal codename (file stem) of a hero body model, else ``""``.

    Only body models under the hero folders count (stock shadows under
    ``models/dolly_stock/`` resolve to their stock path first); weapons, pets,
    helpers and every prop return ``""``.
    """
    view = _model_view(model)
    if not view.startswith(_HERO_BODY_PREFIXES):
        return ""
    from .object_model import is_character_model
    if not is_character_model(canonical_model_path(str(model or ""))):
        return ""
    if classify_character(model) not in ("Heroes", "WIP / Legacy"):
        return ""
    return view.rsplit("/", 1)[-1]


def hero_display_name(model: str) -> str | None:
    """The official hero name for a hero body model, or ``None``.

    A legacy body whose name is also a current hero's reads ``(Legacy)`` so
    both rows stay distinct in the ``All`` list.
    """
    codename = hero_codename(model)
    name = HERO_DISPLAY_NAMES.get(codename)
    if name is None:
        return None
    if _model_view(model) in _LEGACY_HERO_PATHS and name in _CURRENT_HERO_NAMES:
        return f"{name} (Legacy)"
    return name


def library_display_name(model: str) -> str:
    """Library label: the official hero name for hero bodies, else :func:`display_name`."""
    return hero_display_name(model) or display_name(model)


def hero_search_aliases(model: str) -> tuple[str, ...]:
    """Extra lowercase search tokens (older codenames) for a hero body model."""
    return HERO_SEARCH_ALIASES.get(hero_codename(model), ())


def tooltip_alias(name: str, model: str) -> str:
    """The internal codename to show in a tile tooltip, or ``""``.

    Shown only for hero bodies whose label does not already spell the codename
    (``Holliday`` shows ``astro``; ``Haze`` shows nothing). Mirrors native
    ``sandbox_catalog::tooltip_alias``.
    """
    codename = hero_codename(model)
    if not codename:
        return ""
    if codename.replace("_", " ") in str(name or "").casefold():
        return ""
    return codename


def _search_haystack(row) -> str:
    haystack = row.name.casefold() + " " + row.model.casefold()
    aliases = hero_search_aliases(row.model) if row.category == "Characters" else ()
    if aliases:
        haystack += " " + " ".join(aliases)
    return haystack


def is_placeable(model: str) -> bool:
    """True for a stock compiled model path that belongs in the browser."""
    if not isinstance(model, str) or len(model) > 255:
        return False
    pure = PurePosixPath(model)
    if not model.casefold().endswith(".vmdl_c") or pure.is_absolute() \
            or ".." in pure.parts or "\\" in model or str(pure) != model:
        return False
    lower = canonical_model_path(model).casefold()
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
    lower = canonical_model_path(model).casefold()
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


def _clamp_utf8_bytes(text: str, limit: int = 64) -> str:
    encoded = text.encode("utf-8")
    if len(encoded) <= limit:
        return text
    return encoded[:limit].decode("utf-8", errors="ignore").rstrip()


def _mod_folder_label(mount_dir: Path, default: str = "addons") -> str:
    """Short readable mod pack label derived from one mounted addon folder."""
    folder = mount_dir.name.strip()
    if folder.casefold().startswith("addons_") and len(folder) > 7:
        folder = folder[7:]
    elif folder.casefold().startswith("addons-") and len(folder) > 7:
        folder = folder[7:]
    if not folder or folder.casefold() == "addons":
        return _clamp_utf8_bytes(default, 64)
    return _clamp_utf8_bytes(folder, 64)


def _mod_pack_label(mod_vpk: Path) -> str:
    """Short readable mod pack label derived from the VPK's parent folder."""
    stem = mod_vpk.stem
    if stem.casefold().endswith("_dir"):
        stem = stem[:-4]
    default = stem if stem and stem.casefold() != "pak01" else "addons"
    return _mod_folder_label(mod_vpk.parent, default=default)


def _apply_favorite_sets(catalog: Catalog, added, removed) -> Catalog:
    rows = tuple(ModelRow(row.id, row.category,
                          _favorite_state(row.model, added, removed),
                          row.name, row.model, row.thumb, row.mod_pack)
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


def classify_character(model: str) -> str:
    """Sub-category inside the Characters Library tab (mirrors native classify_character)."""
    lo = canonical_model_path(str(model or "")).casefold()
    if lo.startswith("models/npc/") or lo.startswith("models/npc_units/"):
        return "NPCs & Bosses"
    view = lo[:-7] if lo.endswith(".vmdl_c") else (lo[:-5] if lo.endswith(".vmdl") else lo)
    if view in _CURRENT_HERO_PATHS:
        return "Heroes"
    if view in _LEGACY_HERO_PATHS:
        return "WIP / Legacy"
    if any(tok in lo for tok in _WEAPON_TOKENS):
        return "Weapons & Gear"
    parts = view.split("/")
    if len(parts) >= 2:
        folder, stem = parts[-2], parts[-1]
        if stem == folder:
            return "Heroes"
    return "Weapons & Gear"


def search_characters(catalog: Catalog, query: str = "", subcategory: str = "Heroes",
                      *, limit: int | None = None) -> list[ModelRow]:
    """Filter ``catalog`` to Characters matching ``subcategory`` and multi-token ``query``."""
    if not isinstance(catalog, Catalog):
        raise ValueError("Expected a stock model catalog")
    if subcategory not in CHARACTER_SUBCATEGORIES:
        raise ValueError("Unknown character subcategory")
    tokens = str(query or "").casefold().split()
    rows = []
    for row in catalog.rows:
        if row.category != "Characters":
            continue
        if subcategory == "Favorites" and not row.favorite:
            continue
        if subcategory == "Modded" and not row.mod_pack:
            continue
        if subcategory not in ("All", "Favorites", "Modded") and classify_character(row.model) != subcategory:
            continue
        if tokens:
            haystack = _search_haystack(row)
            if row.mod_pack:
                haystack += " " + row.mod_pack.casefold() + " mod"
            if not all(token in haystack for token in tokens):
                continue
        rows.append(row)
        if limit is not None and len(rows) >= limit:
            break
    return rows


def _pack_vpk_v2(entries: dict[str, bytes]) -> bytes:
    """Build a self-contained inline Source 2 VPK v2 archive in memory."""
    grouped: dict[tuple[str, str], list[tuple[str, bytes]]] = {}
    for virtual_path, payload in entries.items():
        pure = PurePosixPath(virtual_path.replace("\\", "/"))
        if "." not in pure.name:
            continue
        name, extension = pure.name.rsplit(".", 1)
        directory = pure.parent.as_posix()
        if directory == ".":
            directory = " "
        grouped.setdefault((extension, directory), []).append((name, payload))
    tree = bytearray()
    data = bytearray()
    for extension in sorted({key[0] for key in grouped}):
        tree += extension.encode("utf-8") + b"\0"
        for (ext, directory), members in sorted(grouped.items()):
            if ext != extension:
                continue
            tree += directory.encode("utf-8") + b"\0"
            for name, payload in sorted(members):
                tree += name.encode("utf-8") + b"\0"
                tree += struct.pack(
                    "<IHHIIH",
                    binascii.crc32(payload) & 0xFFFFFFFF,
                    0,
                    _VPK_INLINE_ARCHIVE,
                    len(data),
                    len(payload),
                    _VPK_ENTRY_TERMINATOR,
                )
                data += payload
            tree += b"\0"
        tree += b"\0"
    tree += b"\0"
    header = struct.pack(
        "<IIIIIII",
        _VPK_SIGNATURE,
        _VPK_VERSION,
        len(tree),
        len(data),
        0,
        0,
        0,
    )
    return bytes(header) + bytes(tree) + bytes(data)


def stock_shadow_candidates(vpk_path, *, mod_mounts=None, skip_mods: bool = False) -> tuple[str, ...]:
    """Canonical stock character ``.vmdl_c`` paths currently overridden by active mods."""
    stock = _stock_index(vpk_path, mod_mounts=mod_mounts, skip_mods=skip_mods)
    if not stock.modded_models:
        return ()
    candidates: list[str] = []
    for lowered in sorted(stock.modded_models):
        canonical = stock.stock_casefold.get(lowered)
        if canonical is None:
            continue
        if not is_placeable(canonical) or category_for(canonical) != "Characters":
            continue
        shadow = dolly_stock_shadow_path(canonical)
        if len(shadow) <= 255:
            candidates.append(canonical)
    return tuple(candidates)


def build_stock_shadow_vpk(vpk_path, destination, *, mod_mounts=None,
                           skip_mods: bool = False) -> int:
    """Pack untouched stock character ``.vmdl_c`` bytes into a session ``pak03_dir.vpk``.

    Every stock character model overridden by an active custom mod VPK or loose
    file is copied verbatim under ``models/dolly_stock/<rest>`` so both the
    modded skin and the stock character can be placed side by side in the same
    Scene session. Returns the number of models packed (writes nothing when 0).
    """
    vpk = resolve_vpk(vpk_path)
    if vpk is None:
        return 0
    candidates = stock_shadow_candidates(vpk, mod_mounts=mod_mounts, skip_mods=skip_mods)
    if not candidates:
        return 0
    packed: dict[str, bytes] = {}
    for canonical in candidates:
        try:
            payload = read_vpk_entry(vpk, canonical, stock_only=True)
        except (OSError, ValueError):
            continue
        packed[dolly_stock_shadow_path(canonical)] = payload
    if not packed:
        return 0
    _atomic_write(Path(destination), _pack_vpk_v2(packed))
    return len(packed)


def scan(vpk_path, *, cache_dir=None, mod_mounts=None, skip_mods: bool = False) -> Catalog:
    """Walk the stock VPK (plus any active custom mod VPKs) and build the catalog.

    Curated favorites come first (in :data:`FAVORITES` order), then every other
    row alphabetically. When ``cache_dir`` is given, the user's added/removed
    favorites are applied to the favorite bit (never to the order). When an
    active custom mod overrides a stock character model, a companion untouched
    stock shadow entry (``models/dolly_stock/...``) is included so both stock
    and modded skins can coexist in one scene.
    """
    vpk = Path(vpk_path)
    if vpk.name.casefold() != STOCK_VPK_NAME:
        raise ValueError("The model catalog reads only the stock pak01_dir.vpk")
    size, mtime_ns = vpk_fingerprint(vpk)
    stock_list = list(panorama_assets.list_vpk_entries(
        vpk, suffixes=(".vmdl_c",), max_entries=_MAX_MODELS))
    stock_by_lower = {m.casefold(): m for m in stock_list}
    entries = list(stock_list)
    seen_lower = set(stock_by_lower)
    mod_pack_by_model: dict[str, str] = {}
    for mod_vpk in discover_mod_vpks(vpk, mod_mounts=mod_mounts, skip_mods=skip_mods):
        pack_label = _mod_pack_label(mod_vpk)
        try:
            for m in panorama_assets.list_vpk_entries(
                    mod_vpk, suffixes=(".vmdl_c",), max_entries=_MAX_MODELS):
                lo = m.casefold()
                if is_dolly_stock_shadow_path(lo):
                    continue
                mod_pack_by_model[lo] = pack_label
                if lo not in seen_lower:
                    seen_lower.add(lo)
                    entries.append(m)
        except Exception:
            continue
    for rel, _file_path, folder in discover_loose_mod_models(
            vpk, mod_mounts=mod_mounts, skip_mods=skip_mods):
        lo = rel.casefold()
        if is_dolly_stock_shadow_path(lo):
            continue
        mod_pack_by_model[lo] = _mod_folder_label(folder)
        if lo not in seen_lower:
            seen_lower.add(lo)
            entries.append(rel)
    # For every stock character model overridden by a mod, also expose its
    # untouched stock copy via the session shadow path (models/dolly_stock/...).
    shadow_models: set[str] = set()
    for lo in sorted(mod_pack_by_model):
        stock_orig = stock_by_lower.get(lo)
        if stock_orig is None:
            continue
        if not is_placeable(stock_orig) or category_for(stock_orig) != "Characters":
            continue
        shadow = dolly_stock_shadow_path(stock_orig)
        if is_placeable(shadow) and shadow.casefold() not in seen_lower:
            seen_lower.add(shadow.casefold())
            entries.append(shadow)
            shadow_models.add(shadow)
    models = sorted((model for model in entries if is_placeable(model)),
                    key=lambda value: (value not in _FAVORITE_SET,
                                       _FAVORITE_ORDER.get(value, 0),
                                       value.casefold(), value))
    if len(models) > _MAX_MODELS:
        raise ValueError("The stock model catalog is larger than this build supports")
    # Duplicate stems are common across architecture families; qualify those
    # rows with their parent folder so two tiles never read identically.
    stems = [library_display_name(model) for model in models]
    counts = {}
    for model, stem in zip(models, stems):
        if model not in shadow_models:
            counts[stem] = counts.get(stem, 0) + 1
    rows = []
    for index, (model, stem) in enumerate(zip(models, stems)):
        if model in shadow_models:
            base = stem
            if counts.get(stem, 0) > 1:
                parent = PurePosixPath(canonical_model_path(model)).parent.name
                if parent and parent not in ("models", "."):
                    base = f"{stem} · {display_name(_parent_stem(parent))}"
            name = f"{base} (Stock)"
        else:
            name = stem
            if counts.get(stem, 0) > 1:
                parent = PurePosixPath(model).parent.name
                if parent and parent not in ("models", "."):
                    name = f"{stem} · {display_name(_parent_stem(parent))}"
        rows.append(ModelRow(index, category_for(model), model in _FAVORITE_SET,
                             name, model, thumb_relpath(model),
                             "" if model in shadow_models else mod_pack_by_model.get(model.casefold(), "")))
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
            haystack = _search_haystack(row)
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
        cols = [str(row.id), row.category, "1" if row.favorite else "0",
                _field(row.name), _field(row.model), _field(row.thumb)]
        if row.mod_pack:
            cols.append(_field(row.mod_pack))
        lines.append("\t".join(cols))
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
        if not isinstance(raw, dict):
            return None
        keys = set(raw)
        if not {"id", "category", "favorite", "name", "model", "thumb"}.issubset(keys) \
                or not keys.issubset({"id", "category", "favorite", "name", "model", "thumb",
                                      "mod_pack"}):
            return None
        mod_pack = raw.get("mod_pack", "")
        if not isinstance(mod_pack, str):
            return None
        if raw["id"] != index or raw["category"] not in CATEGORIES \
                or type(raw["favorite"]) is not bool \
                or not isinstance(raw["name"], str) or not raw["name"] \
                or not is_placeable(raw["model"]) \
                or raw["thumb"] != thumb_relpath(raw["model"]):
            return None
        rows.append(ModelRow(index, raw["category"], raw["favorite"], raw["name"],
                             raw["model"], raw["thumb"], mod_pack))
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
        if len(fields) not in (6, 7):
            return None
        try:
            row = ModelRow(int(fields[0]), fields[1], fields[2] == "1", fields[3],
                           fields[4], fields[5], fields[6] if len(fields) == 7 else "")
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


def load_catalog(vpk_path=None, *, cache_dir=None, force: bool = False,
                 mod_mounts=None, skip_mods: bool = False) -> Catalog:
    """Return the catalog for ``vpk_path``, rebuilding the cache when stale.

    ``vpk_path`` may be any path :func:`resolve_vpk` understands. A missing
    stock VPK raises ``ValueError`` so the caller can show a plain message.
    Persisted user favorites are applied to the favorite bit; they never change
    the row order. Active custom mod VPKs are overlaid and tracked via ``.mods_sig``.
    """
    vpk = resolve_vpk(vpk_path)
    if vpk is None:
        raise ValueError("Choose the Deadlock installation to browse its stock models")
    expected = vpk_fingerprint(vpk)
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    current_mods = mod_fingerprint(vpk, mod_mounts=mod_mounts, skip_mods=skip_mods)
    try:
        cached_mods = (root / MODS_SIG_NAME).read_text(encoding="utf-8").strip()
    except OSError:
        cached_mods = ""
    mods_changed = current_mods != cached_mods
    if not force and not mods_changed:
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
    catalog = scan(vpk, cache_dir=cache_dir, mod_mounts=mod_mounts, skip_mods=skip_mods)
    if catalog.fingerprint != expected:
        # The VPK changed while the tree was read; the next call retries.
        raise ValueError("Deadlock's stock archive is changing; try the model browser again")
    write_cache(catalog, cache_dir)
    if current_mods:
        try:
            _atomic_write(root / MODS_SIG_NAME, current_mods.encode("utf-8"))
        except OSError:
            pass
    elif cached_mods:
        try:
            (root / MODS_SIG_NAME).unlink(missing_ok=True)
        except OSError:
            pass
    return catalog


def catalog_signature(catalog: Catalog) -> tuple:
    """A cheap change token for UI/publication caches."""
    return (catalog.vpk, catalog.size, catalog.mtime_ns, len(catalog.rows))


__all__ = [
    "CACHE_FORMAT", "CATEGORIES", "CATEGORY_FILTERS", "CHARACTER_SUBCATEGORIES",
    "DOLLY_STOCK_PREFIX", "PROP_CATEGORY_FILTERS", "STOCK_SHADOW_VPK_NAME",
    "Catalog", "FAVORITES", "HERO_DISPLAY_NAMES", "HERO_SEARCH_ALIASES",
    "INDEX_HEADER_COLUMNS", "INDEX_HEADER_MAGIC", "JSON_NAME", "INDEX_NAME",
    "MAX_MODEL_BYTES", "MAX_USER_FAVORITES", "MODS_SIG_NAME", "ModelRow", "THUMBS_DIR",
    "USER_FAVORITES_FORMAT", "USER_FAVORITES_NAME", "apply_user_favorites",
    "build_stock_shadow_vpk", "canonical_model_path",
    "catalog_signature", "category_for", "classify_character", "clear_entry_cache",
    "default_cache_dir", "discover_mod_vpks", "display_name",
    "dolly_stock_shadow_path", "hero_codename", "hero_display_name", "hero_search_aliases",
    "is_dolly_stock_shadow_path", "is_modded_model", "library_display_name",
    "is_placeable", "load_catalog", "mod_fingerprint", "mod_model_stamp",
    "read_cache", "read_index", "read_user_favorites", "read_vpk_entry",
    "resolve_vpk", "scan", "search", "search_characters", "stock_shadow_candidates",
    "thumb_name", "thumb_relpath", "toggle_favorite", "tooltip_alias", "vpk_fingerprint",
    "write_cache", "write_user_favorites",
]
