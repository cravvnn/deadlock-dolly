"""Stock VPK particle catalog for Stage FX: the browsable ``.vpcf`` list.

Like :mod:`dolly.vpk_models`, only the stock ``citadel/pak01_dir.vpk`` is read,
through the reviewed read-only directory walk in :mod:`dolly.panorama_assets`
(never a payload, never a custom mod VPK).

Deadlock ships every effect as a tree: a top-level ``dynamo_singularity.vpcf_c``
plus children such as ``dynamo_singularity_ring.vpcf_c`` that it spawns
itself. The catalog keeps the standalone top-level effects only: a file is
dropped when a shorter ``_``-prefix of its stem exists as a sibling in the same
folder. HUD, UI, preview, debug and indicator effects and the non-stageable
folders (``ui``, ``dev``, ``template``, ``teams``, ``library``) never show.

The native Browse FX popup reads ``vpk_particles.idx`` beside
``vpk_models.idx`` (``%LOCALAPPDATA%\\DeadlockDolly\\cache\\scene_sandbox``,
or ``DOLLY_PARTICLE_CATALOG_DIR``): UTF-8, LF line endings, tab separated::

    DLYVPIDX\\t1\\t<vpk_bytes>\\t<vpk_mtime_ns>\\t<row_count>\\t<vpk_path>
    <id>\\t<category>\\t<favorite 0|1>\\t<display_name>\\t<vpcf_path>

``vpcf_path`` is the source path the engine creates an effect from
(``particles/.../x.vpcf``, the compiled ``_c`` dropped). Ids are the row
order, stable for one VPK build; curated favorites come first. The index is
rebuilt when the VPK's size or modification time changes.

The user's own favorites live beside the index, like the model browser's
``user_favorites.json``::

    user_fx_favorites.json   {"format": 1, "added": [...], "removed": [...]}

Effective favorites are ``(FAVORITES | added) - removed``, intersected with the
rows this VPK build has. A star click in Browse FX (``scene_anim_fx_favorite``)
rewrites both the JSON file and ``vpk_particles.idx`` (same rows, same ids,
one changed favorite bit), so the popup's star and Favorites pill follow on
its next reload; a rebuilt index keeps the overrides.
"""
from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path, PurePosixPath
import threading

from . import panorama_assets, stage_fx, vpk_models

CACHE_FORMAT = 2
INDEX_NAME = "vpk_particles.idx"
INDEX_HEADER_MAGIC = "DLYVPIDX"
INDEX_HEADER_COLUMNS = ("id", "category", "favorite", "display_name", "vpcf_path")
CATALOG_DIR_ENV = "DOLLY_PARTICLE_CATALOG_DIR"
USER_FAVORITES_NAME = "user_fx_favorites.json"
USER_FAVORITES_FORMAT = 1
MAX_USER_FAVORITES = 4096

CATEGORIES = ("Abilities", "Weapons", "Environment", "Items", "NPC")
CATEGORY_FILTERS = ("All", "Favorites") + CATEGORIES

# Curated effects that read well on a stage, each checked against the stock
# archive; one a build drops is simply no longer a favorite.
FAVORITES = (
    "particles/abilities/dynamo/dynamo_singularity.vpcf",
    "particles/abilities/haze/haze_invis_smoke_bomb.vpcf",
    "particles/abilities/vampirebat/vampirebat_batcloud_bats.vpcf",
    "particles/abilities/inferno/inferno_afterburn_debuff.vpcf",
    "particles/abilities/gigawatt/gigawatt_lightning_ball.vpcf",
    "particles/abilities/abrams/abrams_charge.vpcf",
    "particles/abilities/bebop/bebop_sticky_bomb_explode.vpcf",
    "particles/abilities/lash/lash_death_slam_start.vpcf",
    "particles/abilities/wraith/wraith_card_trick_club.vpcf",
    "particles/abilities/familiar/familiar_ambient_candle.vpcf",
    "particles/environment/creep_campfire.vpcf",
    "particles/environment/altar_portal.vpcf",
    "particles/environment/candle_flame.vpcf",
    "particles/burning_fx/burning_character.vpcf",
    "particles/template/template_water_splash_vertical_burst.vpcf",
)
# Curated favorites shown under a plainer label (and category) than their path
# gives; the template folder is otherwise hidden, so only these come from it.
FAVORITE_LABELS = {
    "particles/template/template_water_splash_vertical_burst.vpcf": ("Water splash",
                                                                     "Environment"),
}
_FAVORITE_SET = frozenset(FAVORITES)
_FAVORITE_ORDER = {path: index for index, path in enumerate(FAVORITES)}

_SKIP_PREFIXES = ("particles/ui/", "particles/dev/", "particles/template/",
                  "particles/teams/", "particles/library/")
_SKIP_TOKENS = ("_hud", "_screen", "_ui_", "cast_range", "minimap", "_preview", "_debug",
                "_test", "_aoe_indicator", "_indicator")
_CATEGORY_PREFIXES = (
    ("Abilities", ("particles/abilities/", "particles/heroes/", "particles/dynamo/",
                   "particles/familiar/")),
    ("Weapons", ("particles/weapon_fx/", "particles/impact_fx/", "particles/blood_impact/",
                 "particles/blood_fx/")),
    ("Environment", ("particles/environment/", "particles/environmental/",
                     "particles/hideout/", "particles/fire/", "particles/burning_fx/",
                     "particles/event/", "particles/endgame/", "particles/vehicle/")),
    ("Items", ("particles/items/", "particles/upgrades/", "particles/modifiers/",
               "particles/status_fx/")),
)
_COMPILED = ".vpcf_c"
_MAX_EFFECTS = 200_000


@dataclass(frozen=True)
class ParticleRow:
    """One catalog row; ``path`` is the source ``.vpcf`` path."""
    id: int
    category: str
    favorite: bool
    name: str
    path: str


@dataclass(frozen=True)
class ParticleCatalog:
    vpk: str
    size: int
    mtime_ns: int
    rows: tuple[ParticleRow, ...]

    @property
    def fingerprint(self) -> tuple[int, int]:
        return (self.size, self.mtime_ns)

    def by_id(self, row_id: int) -> ParticleRow:
        if isinstance(row_id, bool) or not isinstance(row_id, int) \
                or not 0 <= row_id < len(self.rows):
            raise ValueError("Choose an effect from the stock catalog")
        return self.rows[row_id]

    def favorites(self) -> tuple[ParticleRow, ...]:
        return tuple(row for row in self.rows if row.favorite)


def default_cache_dir() -> Path:
    """``DOLLY_PARTICLE_CATALOG_DIR``, else the Scene sandbox cache folder."""
    forced = os.environ.get(CATALOG_DIR_ENV)
    return Path(forced) if forced else vpk_models.default_cache_dir()


def is_stageable(entry: str) -> bool:
    """True for a compiled stock effect that belongs in the browser (before
    the child collapse)."""
    if not isinstance(entry, str) or not entry.endswith(_COMPILED) or len(entry) > 255:
        return False
    pure = PurePosixPath(entry)
    if pure.is_absolute() or ".." in pure.parts or "\\" in entry or str(pure) != entry:
        return False
    if entry[:-2] in FAVORITE_LABELS:
        return stage_fx.valid_path(entry[:-2])
    if not entry.startswith("particles/") or entry.startswith(_SKIP_PREFIXES):
        return False
    if any(token in entry for token in _SKIP_TOKENS):
        return False
    return stage_fx.valid_path(entry[:-2])


def standalone(entries) -> list[str]:
    """The stageable compiled entries that are not a child of a sibling
    effect (``x_ring`` beside ``x`` in one folder). Curated favorites are
    always kept, and non-stageable entries never suppress stageable ones."""
    stageable = [entry for entry in entries if is_stageable(entry)]
    present = set(stageable)
    result = []
    for entry in stageable:
        if entry[:-2] in _FAVORITE_SET:
            result.append(entry)
            continue
        folder, _, leaf = entry.rpartition("/")
        parts = leaf[:-len(_COMPILED)].split("_")
        if any(f"{folder}/{'_'.join(parts[:count])}{_COMPILED}" in present
               for count in range(1, len(parts))):
            continue
        result.append(entry)
    return result


def category_for(path: str) -> str:
    if path in FAVORITE_LABELS:
        return FAVORITE_LABELS[path][1]
    for category, prefixes in _CATEGORY_PREFIXES:
        if path.startswith(prefixes):
            return category
    return "NPC"


def display_name(path: str) -> str:
    """The browser label: a curated favorite's own label, else from its path."""
    if path in FAVORITE_LABELS:
        return FAVORITE_LABELS[path][0]
    return stage_fx.display_name(path)


def scan(vpk_path) -> ParticleCatalog:
    """Walk the stock VPK directory tree and build the catalog (no payload read)."""
    vpk = Path(vpk_path)
    if vpk.name.casefold() != vpk_models.STOCK_VPK_NAME:
        raise ValueError("The effect catalog reads only the stock pak01_dir.vpk")
    size, mtime_ns = vpk_models.vpk_fingerprint(vpk)
    entries = panorama_assets.list_vpk_entries(vpk, prefixes=("particles/",),
                                               suffixes=(_COMPILED,), max_entries=_MAX_EFFECTS)
    paths = sorted((entry[:-2] for entry in standalone(sorted(entries))),
                   key=lambda path: (path not in _FAVORITE_SET, _FAVORITE_ORDER.get(path, 0),
                                     path))
    rows = tuple(ParticleRow(index, category_for(path), path in _FAVORITE_SET,
                             display_name(path), path)
                 for index, path in enumerate(paths))
    return ParticleCatalog(str(vpk), size, mtime_ns, rows)


def search(catalog: ParticleCatalog, query: str = "", category: str | None = None,
           *, limit: int | None = None) -> list[ParticleRow]:
    """Every whitespace token in the name or path, inside one category filter."""
    if category is not None and category not in CATEGORY_FILTERS:
        raise ValueError("Unknown effect category")
    tokens = str(query or "").casefold().split()
    rows = []
    for row in catalog.rows:
        if category == "Favorites" and not row.favorite:
            continue
        if category not in (None, "All", "Favorites") and row.category != category:
            continue
        if tokens:
            haystack = row.name.casefold() + " " + row.path.casefold()
            if not all(token in haystack for token in tokens):
                continue
        rows.append(row)
        if limit is not None and len(rows) >= limit:
            break
    return rows


def _index_document(catalog: ParticleCatalog) -> bytes:
    lines = ["\t".join((INDEX_HEADER_MAGIC, str(CACHE_FORMAT), str(catalog.size),
                        str(catalog.mtime_ns), str(len(catalog.rows)),
                        _field(catalog.vpk)))]
    for row in catalog.rows:
        lines.append("\t".join((str(row.id), row.category, "1" if row.favorite else "0",
                                _field(row.name), row.path)))
    return ("\n".join(lines) + "\n").encode("utf-8")


def _field(value: str) -> str:
    return "".join(" " if ord(ch) < 0x20 or ord(ch) == 0x7F else ch for ch in str(value))


def write_index(catalog: ParticleCatalog, cache_dir=None) -> Path:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    path = root / INDEX_NAME
    vpk_models._atomic_write(path, _index_document(catalog))
    return path


def read_index(cache_dir=None) -> ParticleCatalog | None:
    """Parse ``vpk_particles.idx``; ``None`` when missing or malformed."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    try:
        text = (root / INDEX_NAME).read_bytes().decode("utf-8")
    except (OSError, UnicodeDecodeError):
        return None
    if "\r" in text or not text.endswith("\n"):
        return None
    lines = text[:-1].split("\n")
    header = lines[0].split("\t")
    if len(header) != 6 or header[0] != INDEX_HEADER_MAGIC or header[1] != str(CACHE_FORMAT):
        return None
    try:
        size, mtime_ns, count = int(header[2]), int(header[3]), int(header[4])
    except ValueError:
        return None
    if size < 0 or mtime_ns < 0 or count < 0 or not header[5] \
            or count != len(lines) - 1 or count > _MAX_EFFECTS:
        return None
    rows = []
    for line in lines[1:]:
        fields = line.split("\t")
        if len(fields) != 5 or fields[0] != str(len(rows)) or fields[1] not in CATEGORIES \
                or fields[2] not in ("0", "1") or not fields[3] \
                or not stage_fx.valid_path(fields[4]):
            return None
        rows.append(ParticleRow(len(rows), fields[1], fields[2] == "1", fields[3], fields[4]))
    return ParticleCatalog(header[5], size, mtime_ns, tuple(rows))


# -- persistent user favorites -------------------------------------------------
_FAVORITES_GUARD = threading.Lock()


def _favorite_paths(value) -> frozenset[str]:
    """A bounded, validated ``.vpcf`` path set from one JSON list (never raises)."""
    if not isinstance(value, list):
        return frozenset()
    return frozenset(item for item in value[:MAX_USER_FAVORITES]
                     if isinstance(item, str) and stage_fx.valid_path(item))


def read_user_favorites(cache_dir=None) -> tuple[frozenset[str], frozenset[str]]:
    """The user's ``(added, removed)`` effect overrides; a corrupt or missing
    file is empty."""
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    try:
        document = json.loads((root / USER_FAVORITES_NAME).read_bytes().decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError):
        return frozenset(), frozenset()
    fmt = document.get("format") if isinstance(document, dict) else None
    if type(fmt) is not int or fmt != USER_FAVORITES_FORMAT:
        return frozenset(), frozenset()
    return _favorite_paths(document.get("added")), _favorite_paths(document.get("removed"))


def write_user_favorites(added, removed, cache_dir=None) -> Path:
    """Atomically write the bounded effect overrides; returns the file path."""
    def clean(values):
        return sorted({value for value in values or ()
                       if isinstance(value, str) and stage_fx.valid_path(value)})
    document = {"format": USER_FAVORITES_FORMAT,
                "added": clean(added)[:MAX_USER_FAVORITES],
                "removed": clean(removed)[:MAX_USER_FAVORITES]}
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    path = root / USER_FAVORITES_NAME
    vpk_models._atomic_write(path, json.dumps(document, ensure_ascii=False,
                                              separators=(",", ":")).encode("utf-8"))
    return path


def _favorite_state(path: str, added, removed) -> bool:
    """``(FAVORITES | added) - removed`` for one catalog path."""
    return (path in _FAVORITE_SET or path in added) and path not in removed


def _apply_favorite_sets(catalog: ParticleCatalog, added, removed) -> ParticleCatalog:
    rows = tuple(ParticleRow(row.id, row.category, _favorite_state(row.path, added, removed),
                             row.name, row.path)
                 for row in catalog.rows)
    if rows == catalog.rows:
        return catalog
    return ParticleCatalog(catalog.vpk, catalog.size, catalog.mtime_ns, rows)


def apply_user_favorites(catalog: ParticleCatalog, cache_dir=None) -> ParticleCatalog:
    """``catalog`` with the persisted favorite overrides applied. Overrides for
    effects this catalog lacks are ignored; row order and ids never change."""
    if not isinstance(catalog, ParticleCatalog):
        raise ValueError("Expected a stock effect catalog")
    added, removed = read_user_favorites(cache_dir)
    return _apply_favorite_sets(catalog, added, removed)


def toggle_favorite(effect_path, cache_dir=None) -> bool:
    """Toggle one catalog effect's favorite bit and rewrite the native index.

    Returns the new favorite state. The index must already exist (Browse FX
    lists it). ``user_fx_favorites.json`` and ``vpk_particles.idx`` are
    rewritten atomically with the exact same rows, ids and order; only the
    row's favorite bit changes.
    """
    if not isinstance(effect_path, str) or not stage_fx.valid_path(effect_path):
        raise ValueError("Choose an effect from the stock catalog")
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    with _FAVORITES_GUARD:
        catalog = read_index(root)
        if catalog is None:
            raise ValueError("Open Browse FX before changing favorites")
        row = next((row for row in catalog.rows if row.path == effect_path), None)
        if row is None:
            raise ValueError("Choose an effect from the stock catalog")
        # Flip the star the popup shows (the index's bit).
        added, removed = read_user_favorites(root)
        favorite = not row.favorite
        # Minimal overrides: a curated effect is only ever "removed", any
        # other only ever "added".
        curated = effect_path in _FAVORITE_SET
        added, removed = added - {effect_path}, removed - {effect_path}
        if favorite and not curated:
            added = added | {effect_path}
        elif not favorite and curated:
            removed = removed | {effect_path}
        write_user_favorites(added, removed, root)
        rows = tuple(ParticleRow(item.id, item.category, favorite, item.name, item.path)
                     if item.path == effect_path else item for item in catalog.rows)
        write_index(ParticleCatalog(catalog.vpk, catalog.size, catalog.mtime_ns, rows), root)
        return favorite


def ensure_catalog(vpk_path, *, cache_dir=None, force: bool = False) -> ParticleCatalog:
    """The catalog for ``vpk_path`` (any path ``vpk_models.resolve_vpk``
    understands), rescanned and rewritten only when the VPK changed."""
    vpk = vpk_models.resolve_vpk(vpk_path)
    if vpk is None:
        raise ValueError("Choose the Deadlock installation to browse its stock effects")
    expected = vpk_models.vpk_fingerprint(vpk)
    if not force:
        cached = read_index(cache_dir)
        if cached is not None and cached.fingerprint == expected \
                and Path(cached.vpk) == Path(vpk):
            catalog = apply_user_favorites(cached, cache_dir)
            if catalog is not cached:
                write_index(catalog, cache_dir)
            return catalog
    catalog = scan(vpk)
    if catalog.fingerprint != expected:
        raise ValueError("Deadlock's stock archive is changing; try Browse FX again")
    catalog = apply_user_favorites(catalog, cache_dir)
    write_index(catalog, cache_dir)
    return catalog


__all__ = [
    "CACHE_FORMAT", "CATALOG_DIR_ENV", "CATEGORIES", "CATEGORY_FILTERS", "FAVORITE_LABELS",
    "FAVORITES", "display_name",
    "INDEX_HEADER_COLUMNS", "INDEX_HEADER_MAGIC", "INDEX_NAME", "MAX_USER_FAVORITES",
    "ParticleCatalog", "ParticleRow", "USER_FAVORITES_FORMAT", "USER_FAVORITES_NAME",
    "apply_user_favorites", "category_for", "default_cache_dir", "ensure_catalog",
    "is_stageable", "read_index", "read_user_favorites", "scan", "search", "standalone",
    "toggle_favorite", "write_index", "write_user_favorites",
]
