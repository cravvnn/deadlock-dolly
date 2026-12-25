"""Stock VPK hero voiceline, conversation chain, ability and weapon sound catalog.

Reads only the user's stock ``citadel/pak01_dir.vpk`` through the reviewed
read-only directory walk in :mod:`dolly.panorama_assets` (never modifies VPKs,
never touches custom mod VPKs). Writes a compact tab-separated disk cache
``vpk_sounds.idx`` beside ``vpk_models.idx`` / ``vpk_particles.idx`` so
subsequent launches open instantaneously and automatically rebuild when the
VPK fingerprint changes.

Conversations across multiple heroes (for example
``sounds/vo/artist/artist_match_start_artist_atlas_convo01_01.vsnd_c`` paired
with ``sounds/vo/atlas/atlas_match_start_artist_atlas_convo01_02.vsnd_c``) are
grouped into ordered :class:`ConversationChain` records so creators can
audition or drop a full back-and-forth exchange onto the Stage Audio Track in
one click.
"""
from __future__ import annotations

from array import array
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import threading

from . import anim_audio, file_ops, panorama_assets, source2_assets, stage_sfx, vpk_models

CACHE_FORMAT = 3
INDEX_NAME = "vpk_sounds.idx"
INDEX_HEADER_MAGIC = "DLYVSIDX"
CATALOG_DIR_ENV = "DOLLY_SOUND_CATALOG_DIR"
AUDIO_CACHE_SUBDIR = "vpk_audio"
_VO_LOC_REL = ("resource", "localization", "citadel_generated_vo", "citadel_generated_vo_english.txt")
_VDF_KV_RE = re.compile(r'^\s*"([^"]+)"\s+"((?:\\.|[^"\\])*)"')
# Deadlock's citadel_generated_vo_english.txt appends spatialization/role tags
# (e.g. _hero_3d, _hero_zipline_3d, _ping_2d, _announcer) that the compiled
# .vsnd_c stems do not carry.
_VO_LOC_SUFFIX_RE = re.compile(
    r"_(?:hero_zipline_3d|hero_3d|zipline_3d|ability_3d|ult_3d|ping_2d|"
    r"hero_announcer|announcer_tutorial|announcer|shopkeeper|idol|2d|3d)$"
)

CATEGORIES = ("Voicelines", "Abilities", "Weapons")
CATEGORY_FILTERS = ("All", "Conversations") + CATEGORIES

_COMPILED = ".vsnd_c"
_COMPILED_LEN = len(_COMPILED)
_MAX_SOUNDS = 250_000
_UPPER_LABEL_WORDS = frozenset(("vo", "sfx", "ult", "alt", "hp"))
_VO_SUFFIX_ENDINGS = ("3d", "2d", "announcer", "tutorial", "shopkeeper", "idol")
_CTRL_TRANS = str.maketrans({ch: " " for ch in (*range(0x20), 0x7F)})
_CATEGORY_SET = frozenset(CATEGORIES)

# Matches Deadlock conversation lines across hero folders, e.g.:
#   artist_match_start_artist_atlas_convo01_01
#   astro_match_start_atlas_astro_convo01_02_02
#   artist_match_start_artist_orion_convo02_05_alt_01
_CONVO_RE = re.compile(
    r"^(?P<speaker>[a-z0-9]+)_(?P<context>[a-z0-9_]+?)_convo(?P<num>\d+)_(?P<turn>\d+)(?:_(?P<variant>[a-z0-9_]+))?$"
)

_EXTRA_HERO_LABELS: dict[str, str] = {
    "announcer": "Announcer",
    "female_patron": "Sapphire Patron",
    "male_patron": "Amber Patron",
    "patron": "Patron",
    "shopkeeper": "Curiosity Shop",
    "mokrill": "Mo & Krill",
    "neutral_gremlin": "Neutral Gremlin",
    "artist": "Artist",
    "baba": "Baba",
    "bookworm": "Paige",
    "chessmaster": "Chessmaster",
    "doorman": "Doorman",
    "drifter": "Drifter",
    "familiar": "Rem",
    "fencer": "Fencer",
    "frank": "Victor",
    "necro": "Necro",
    "priest": "Priest",
    "punkgoat": "Billy",
    "skyrunner": "Skyrunner",
    "unicorn": "Unicorn",
    "vampirebat": "Mina",
    "werewolf": "Silver",
}


def hero_label(hero_key: str) -> str:
    key = str(hero_key or "").strip().casefold()
    if not key:
        return "General"
    if key in vpk_models.HERO_DISPLAY_NAMES:
        return vpk_models.HERO_DISPLAY_NAMES[key]
    if key in _EXTRA_HERO_LABELS:
        return _EXTRA_HERO_LABELS[key]
    return key.replace("_", " ").title()


def _clean_line_label(stem: str, hero_key: str) -> str:
    text = stem
    prefix_len = len(hero_key)
    if (len(text) > prefix_len + 1 and text[prefix_len] == "_"
            and (text[:prefix_len].lower() if text.isascii() else text[:prefix_len].casefold()) == hero_key):
        text = text[prefix_len + 1:]
    if "_" not in text:
        if not text:
            return stem
        return text.upper() if text in _UPPER_LABEL_WORDS else text.capitalize()
    words = [w.upper() if w in _UPPER_LABEL_WORDS else w.capitalize()
             for w in text.split("_") if w]
    return " ".join(words) or stem


def parse_conversation_info(hero_key: str, stem: str) -> tuple[str, int]:
    lowered = stem.lower() if stem.isascii() else stem.casefold()
    if "_convo" not in lowered:
        return "", 0
    m = _CONVO_RE.match(lowered)
    if not m:
        return "", 0
    context = m.group("context")
    num = int(m.group("num"))
    turn = int(m.group("turn"))
    chain_id = f"{context}_convo{num:02d}"
    return chain_id, turn


@dataclass(frozen=True, slots=True)
class SoundRow:
    id: int
    category: str
    hero_key: str
    hero_name: str
    convo_id: str
    convo_turn: int
    name: str
    path: str
    transcript: str = ""

    @property
    def default_bus(self) -> str:
        return "voice" if self.category == "Voicelines" else "sfx"


@dataclass(frozen=True)
class ConversationChain:
    chain_id: str
    title: str
    heroes: tuple[str, ...]
    hero_keys: tuple[str, ...]
    turns: tuple[SoundRow, ...]


@dataclass(frozen=True)
class SoundCatalog:
    vpk: str
    size: int
    mtime_ns: int
    rows: tuple[SoundRow, ...]
    heroes: tuple[tuple[str, str], ...] = ()
    conversations: tuple[ConversationChain, ...] = ()

    @property
    def fingerprint(self) -> tuple[int, int]:
        return (self.size, self.mtime_ns)

    def by_id(self, row_id: int) -> SoundRow:
        if isinstance(row_id, bool) or not isinstance(row_id, int) or not 0 <= row_id < len(self.rows):
            raise ValueError("Choose a sound from the stock catalog")
        return self.rows[row_id]

    def conversation_by_id(self, chain_id: str) -> ConversationChain | None:
        key = str(chain_id or "").strip().casefold()
        for chain in self.conversations:
            if chain.chain_id.casefold() == key:
                return chain
        return None


def default_cache_dir() -> Path:
    forced = os.environ.get(CATALOG_DIR_ENV)
    return Path(forced) if forced else vpk_models.default_cache_dir()


def _is_valid_sound_entry(entry: str) -> bool:
    if not isinstance(entry, str) or not entry.endswith(_COMPILED) or len(entry) > 255:
        return False
    if "\\" in entry or ".." in entry or entry.startswith("/"):
        return False
    return entry.startswith(("sounds/vo/", "sounds/abilities/", "sounds/weapons/"))


def _parse_sound_entry(entry: str) -> tuple[str, str, str, str, int, str] | None:
    if not _is_valid_sound_entry(entry):
        return None
    parts = [p for p in entry.split("/") if p] if "//" in entry else entry.split("/")
    if len(parts) < 4:
        return None
    bucket = parts[1]
    raw_hero = parts[2]
    hero_key = raw_hero.lower() if raw_hero.isascii() else raw_hero.casefold()
    filename = parts[-1]
    stem = filename[:-_COMPILED_LEN]
    if stem.endswith(".vsnd"):
        stem = stem[:-5]
    if bucket == "vo":
        category = "Voicelines"
        convo_id, turn = parse_conversation_info(hero_key, stem)
        if hero_key == "announcer" and len(parts) >= 5:
            raw_sub = parts[3]
            hero_key = raw_sub.lower() if raw_sub.isascii() else raw_sub.casefold()
    elif bucket == "abilities":
        category = "Abilities"
        convo_id, turn = "", 0
    elif bucket == "weapons":
        category = "Weapons"
        convo_id, turn = "", 0
    else:
        return None
    return category, hero_key, convo_id, _clean_line_label(stem, hero_key), turn, stem


def _classify_entry(entry: str) -> tuple[str, str, str, str, int] | None:
    parsed = _parse_sound_entry(entry)
    return parsed[:5] if parsed is not None else None


def _convo_sort_key(chain: ConversationChain) -> tuple[str, str]:
    speakers = " & ".join(chain.heroes) if len(chain.heroes) > 1 else (
        chain.heroes[0] if chain.heroes else "Voiceline"
    )
    num_match = re.search(r"convo(\d+)$", chain.chain_id)
    num_label = f"Convo {int(num_match.group(1)):02d}" if num_match else chain.chain_id
    return (f"{speakers} \u00b7 {num_label}".casefold(), chain.chain_id.casefold())


def _build_chains(rows: tuple[SoundRow, ...]) -> tuple[ConversationChain, ...]:
    grouped: dict[str, list[SoundRow]] = {}
    for row in rows:
        if row.convo_id:
            grouped.setdefault(row.convo_id, []).append(row)
    chains: list[ConversationChain] = []
    for chain_id, members in sorted(grouped.items()):
        ordered = tuple(sorted(members, key=lambda r: (r.convo_turn, r.hero_key, r.id)))
        seen_keys: list[str] = []
        seen_names: list[str] = []
        for r in ordered:
            if r.hero_key not in seen_keys:
                seen_keys.append(r.hero_key)
                seen_names.append(r.hero_name)
        num_match = re.search(r"convo(\d+)$", chain_id)
        num_label = f"Convo {int(num_match.group(1)):02d}" if num_match else chain_id
        speakers = " ↔ ".join(seen_names) if len(seen_names) > 1 else (seen_names[0] if seen_names else "Voiceline")
        title = f"{speakers} · {num_label}"
        chains.append(ConversationChain(
            chain_id=chain_id,
            title=title,
            heroes=tuple(seen_names),
            hero_keys=tuple(seen_keys),
            turns=ordered,
        ))
    chains.sort(key=_convo_sort_key)
    return tuple(chains)


def _finalize_catalog(vpk: str, size: int, mtime_ns: int, rows: list[SoundRow]) -> SoundCatalog:
    row_tuple = tuple(rows)
    by_display: dict[str, str] = {}
    for r in row_tuple:
        key_d = r.hero_name.casefold()
        if key_d not in by_display or r.category == "Voicelines":
            by_display[key_d] = r.hero_name
    heroes = tuple(sorted(((name.casefold(), name) for name in by_display.values()),
                          key=lambda pair: pair[1].casefold()))
    chains = _build_chains(row_tuple)
    return SoundCatalog(vpk=vpk, size=size, mtime_ns=mtime_ns,
                        rows=row_tuple, heroes=heroes, conversations=chains)


def load_vo_transcripts(vpk_path) -> dict[str, str]:
    vpk = Path(vpk_path)
    loc_file = vpk.parent.joinpath(*_VO_LOC_REL)
    if not loc_file.is_file():
        return {}
    exact: dict[str, str] = {}
    stripped: dict[str, str] = {}
    skip_keys = frozenset(("lang", "language", "tokens"))
    suffix_sub = _VO_LOC_SUFFIX_RE.sub
    suffix_endings = _VO_SUFFIX_ENDINGS
    vdf_match = _VDF_KV_RE.match
    try:
        text = loc_file.read_text(encoding="utf-8-sig", errors="replace")
    except OSError:
        return {}
    for line in text.splitlines():
        s = line.lstrip()
        if not s or s[0] != '"':
            continue
        if "\\" not in s:
            q2 = s.find('"', 1)
            if q2 <= 1:
                continue
            q3 = s.find('"', q2 + 1)
            if q3 < 0 or s[q2 + 1:q3].strip():
                continue
            q4 = s.find('"', q3 + 1)
            if q4 < 0:
                continue
            raw_key = s[1:q2]
            val = s[q3 + 1:q4].strip()
        else:
            m = vdf_match(s)
            if not m:
                continue
            raw_key = m.group(1)
            val = (
                m.group(2)
                .replace(r'\"', '"')
                .replace(r"\\", "\\")
                .replace(r"\n", " ")
                .replace(r"\t", " ")
                .strip()
            )
        if not val:
            continue
        key = raw_key.strip()
        key = key.lower() if key.isascii() else key.casefold()
        if not key or key in skip_keys:
            continue
        exact[key] = val
        if key.endswith(suffix_endings):
            base = suffix_sub("", key)
            if base and base != key and base not in stripped:
                stripped[base] = val
    out = stripped
    out.update(exact)
    return out


def _lookup_transcript(transcripts: dict[str, str], stem: str) -> str:
    if not transcripts or not stem:
        return ""
    cur = stem.lower() if stem.isascii() else stem.casefold()
    hit = transcripts.get(cur)
    if hit:
        return hit
    if cur.endswith(_VO_SUFFIX_ENDINGS):
        base = _VO_LOC_SUFFIX_RE.sub("", cur)
        if base != cur:
            hit = transcripts.get(base)
            if hit:
                return hit
            cur = base
    for _ in range(6):
        cut = cur.rfind("_")
        if cut <= 0:
            break
        cur = cur[:cut]
        hit = transcripts.get(cur)
        if hit:
            return hit
    return ""


def scan(vpk_path) -> SoundCatalog:
    vpk = Path(vpk_path)
    if vpk.name.casefold() != vpk_models.STOCK_VPK_NAME:
        raise ValueError("The sound catalog reads only the stock pak01_dir.vpk")
    size, mtime_ns = vpk_models.vpk_fingerprint(vpk)
    entries = panorama_assets.list_vpk_entries(
        vpk,
        prefixes=("sounds/vo/", "sounds/abilities/", "sounds/weapons/"),
        suffixes=(_COMPILED,),
        max_entries=_MAX_SOUNDS,
    )
    transcripts = load_vo_transcripts(vpk)
    rows: list[SoundRow] = []
    label_cache: dict[str, str] = {}
    parse_entry = _parse_sound_entry
    lookup_tr = _lookup_transcript
    row_cls = SoundRow
    append_row = rows.append
    for entry in sorted(entries):
        parsed = parse_entry(entry)
        if parsed is None:
            continue
        category, hero_key, convo_id, label, turn, stem = parsed
        hname = label_cache.get(hero_key)
        if hname is None:
            hname = hero_label(hero_key)
            label_cache[hero_key] = hname
        transcript = lookup_tr(transcripts, stem) if (category == "Voicelines" and transcripts) else ""
        append_row(row_cls(
            id=len(rows),
            category=category,
            hero_key=hero_key,
            hero_name=hname,
            convo_id=convo_id,
            convo_turn=turn,
            name=label,
            path=entry,
            transcript=transcript,
        ))
    return _finalize_catalog(str(vpk), size, mtime_ns, rows)


def _field(value: str) -> str:
    return str(value).translate(_CTRL_TRANS)


def _index_document(catalog: SoundCatalog) -> bytes:
    lines = ["\t".join((
        INDEX_HEADER_MAGIC, str(CACHE_FORMAT), str(catalog.size),
        str(catalog.mtime_ns), str(len(catalog.rows)), _field(catalog.vpk),
    ))]
    for r in catalog.rows:
        lines.append("\t".join((
            str(r.id), r.category, r.hero_key, _field(r.hero_name),
            r.convo_id, str(r.convo_turn), _field(r.name), r.path,
            _field(r.transcript),
        )))
    return ("\n".join(lines) + "\n").encode("utf-8")


def write_index(catalog: SoundCatalog, cache_dir=None) -> Path:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    root.mkdir(parents=True, exist_ok=True)
    path = root / INDEX_NAME
    vpk_models._atomic_write(path, _index_document(catalog))
    return path


def read_index(cache_dir=None) -> SoundCatalog | None:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    idx = root / INDEX_NAME
    try:
        text = idx.read_bytes().decode("utf-8")
    except (OSError, UnicodeDecodeError):
        return None
    lines = text.splitlines()
    if not lines:
        return None
    header = lines[0].split("\t")
    if len(header) != 6 or header[0] != INDEX_HEADER_MAGIC:
        return None
    try:
        fmt, size, mtime_ns, count = int(header[1]), int(header[2]), int(header[3]), int(header[4])
    except ValueError:
        return None
    if fmt != CACHE_FORMAT or count < 0 or len(lines) - 1 != count:
        return None
    vpk = header[5]
    rows: list[SoundRow] = []
    for i, line in enumerate(lines[1:]):
        cols = line.split("\t")
        if len(cols) != 9:
            return None
        try:
            row_id = int(cols[0])
            turn = int(cols[5])
        except ValueError:
            return None
        if row_id != i or cols[1] not in CATEGORIES:
            return None
        rows.append(SoundRow(
            id=row_id,
            category=cols[1],
            hero_key=cols[2],
            hero_name=cols[3],
            convo_id=cols[4],
            convo_turn=turn,
            name=cols[6],
            path=cols[7],
            transcript=cols[8],
        ))
    return _finalize_catalog(vpk, size, mtime_ns, rows)


_MEM_LOCK = threading.Lock()
_MEM_CACHE: dict[tuple[str, int, int], SoundCatalog] = {}


def load_or_scan(vpk_path=None, *, cache_dir=None) -> SoundCatalog:
    if vpk_path is None:
        from . import launcher
        game = launcher.discover_game()
        vpk_path = vpk_models.resolve_vpk(game) if game else None
    else:
        vpk_path = vpk_models.resolve_vpk(vpk_path) or Path(vpk_path)
    if not vpk_path or not Path(vpk_path).is_file():
        raise FileNotFoundError("Deadlock stock pak01_dir.vpk was not found.")
    vpk = Path(vpk_path)
    size, mtime_ns = vpk_models.vpk_fingerprint(vpk)
    key = (str(vpk).casefold(), size, mtime_ns)
    with _MEM_LOCK:
        cached = _MEM_CACHE.get(key)
    if cached is not None:
        return cached

    disk = read_index(cache_dir=cache_dir)
    if disk is not None and disk.fingerprint == (size, mtime_ns) and disk.vpk.casefold() == str(vpk).casefold():
        with _MEM_LOCK:
            _MEM_CACHE[key] = disk
        return disk

    fresh = scan(vpk)
    try:
        write_index(fresh, cache_dir=cache_dir)
    except OSError:
        pass
    with _MEM_LOCK:
        _MEM_CACHE[key] = fresh
    return fresh


def _matches_hero(filter_token: str, hero_key: str, hero_name: str) -> bool:
    if not filter_token:
        return True
    tok = filter_token.strip().casefold()
    return tok == hero_key.casefold() or tok == hero_name.casefold()


def _search_blob(catalog: SoundCatalog) -> tuple[str, array, tuple[str, ...]]:
    """Build a single newline-delimited lowercase search buffer for C-speed substring scans."""
    cached = getattr(catalog, "_search_blob_cache", None)
    if cached is not None:
        return cached
    hays: list[str] = []
    starts = array("I")
    by_hero: dict[str, list[int]] = {}
    pos = 1
    append_hay = hays.append
    append_start = starts.append
    for i, r in enumerate(catalog.rows):
        raw = f"{r.hero_name} {r.hero_key} {r.name} {r.convo_id} {r.path} {r.transcript}"
        if "\n" in raw:
            raw = raw.replace("\n", " ")
        low = raw.lower() if raw.isascii() else raw.casefold()
        append_hay(low)
        append_start(pos)
        pos += len(low) + 1
        hk = r.hero_key.lower() if r.hero_key.isascii() else r.hero_key.casefold()
        hn = r.hero_name.lower() if r.hero_name.isascii() else r.hero_name.casefold()
        by_hero.setdefault(hk, []).append(i)
        if hn != hk:
            by_hero.setdefault(hn, []).append(i)
    blob = "\n" + "\n".join(hays) + "\n"
    result = (blob, starts, tuple(hays))
    object.__setattr__(catalog, "_search_blob_cache", result)
    if getattr(catalog, "_hero_index_cache", None) is None:
        object.__setattr__(catalog, "_hero_index_cache", {k: tuple(v) for k, v in by_hero.items()})
    return result


def _hero_index(catalog: SoundCatalog) -> dict[str, tuple[int, ...]]:
    cached = getattr(catalog, "_hero_index_cache", None)
    if cached is not None:
        return cached
    by_hero: dict[str, list[int]] = {}
    for i, r in enumerate(catalog.rows):
        hk = r.hero_key.lower() if r.hero_key.isascii() else r.hero_key.casefold()
        hn = r.hero_name.lower() if r.hero_name.isascii() else r.hero_name.casefold()
        by_hero.setdefault(hk, []).append(i)
        if hn != hk:
            by_hero.setdefault(hn, []).append(i)
    result = {k: tuple(v) for k, v in by_hero.items()}
    object.__setattr__(catalog, "_hero_index_cache", result)
    return result


def _category_buckets(catalog: SoundCatalog) -> dict[str, tuple[int, ...]]:
    cached = getattr(catalog, "_cat_buckets_cache", None)
    if cached is not None:
        return cached
    buckets: dict[str, list[int]] = {
        "Voicelines": [], "Abilities": [], "Weapons": [], "Conversations": [],
    }
    for i, r in enumerate(catalog.rows):
        buckets[r.category].append(i)
        if r.convo_id:
            buckets["Conversations"].append(i)
    result = {k: tuple(v) for k, v in buckets.items()}
    object.__setattr__(catalog, "_cat_buckets_cache", result)
    return result


def _category_search_blob(catalog: SoundCatalog, category: str) -> tuple[str, array, tuple[int, ...], tuple[str, ...]]:
    cache = getattr(catalog, "_cat_blob_cache", None)
    if cache is None:
        cache = {}
        object.__setattr__(catalog, "_cat_blob_cache", cache)
    hit = cache.get(category)
    if hit is not None:
        return hit
    _blob, _starts, all_hays = _search_blob(catalog)
    indices = _category_buckets(catalog)[category]
    cat_hays = [all_hays[i] for i in indices]
    starts = array("I")
    pos = 1
    append_start = starts.append
    for h in cat_hays:
        append_start(pos)
        pos += len(h) + 1
    blob = "\n" + "\n".join(cat_hays) + "\n"
    result = (blob, starts, indices, all_hays)
    cache[category] = result
    return result


def _chain_search_cache(catalog: SoundCatalog) -> tuple[tuple[str, ...], tuple[frozenset[str], ...]]:
    cached = getattr(catalog, "_chain_search_cache", None)
    if cached is not None:
        return cached
    hays: list[str] = []
    hero_sets: list[frozenset[str]] = []
    for chain in catalog.conversations:
        raw = " ".join((
            chain.title, chain.chain_id, *chain.heroes, *chain.hero_keys,
            *(t.transcript for t in chain.turns if t.transcript),
        ))
        hays.append(raw.lower() if raw.isascii() else raw.casefold())
        tokens_h = set()
        for hk in chain.hero_keys:
            tokens_h.add(hk.lower() if hk.isascii() else hk.casefold())
        for hn in chain.heroes:
            tokens_h.add(hn.lower() if hn.isascii() else hn.casefold())
        hero_sets.append(frozenset(tokens_h))
    result = (tuple(hays), tuple(hero_sets))
    object.__setattr__(catalog, "_chain_search_cache", result)
    return result


def search(
    catalog: SoundCatalog,
    query: str = "",
    *,
    category: str = "All",
    hero_key: str = "",
    limit: int | None = 500,
) -> list[SoundRow]:
    if category not in CATEGORY_FILTERS:
        raise ValueError(f"Unknown sound category: {category!r}")
    hkey = str(hero_key or "").strip().casefold()
    tokens = str(query or "").casefold().split()
    rows = catalog.rows
    if not rows or (limit is not None and limit <= 0):
        return []

    if not hkey and not tokens:
        if category == "All":
            return list(rows[:limit]) if limit is not None else list(rows)
        indices = _category_buckets(catalog)[category]
        if limit is not None:
            indices = indices[:limit]
        return [rows[i] for i in indices]

    if hkey:
        by_hero = _hero_index(catalog)
        indices = by_hero.get(hkey, ())
        if not indices:
            return []
        if not tokens:
            out: list[SoundRow] = []
            for i in indices:
                row = rows[i]
                if category == "Conversations" and not row.convo_id:
                    continue
                if category in _CATEGORY_SET and row.category != category:
                    continue
                out.append(row)
                if limit is not None and len(out) >= limit:
                    break
            return out
        _blob, _starts, hays = _search_blob(catalog)
        tok0 = tokens[0]
        rest = tokens[1:]
        out = []
        for i in indices:
            row = rows[i]
            if category == "Conversations" and not row.convo_id:
                continue
            if category in _CATEGORY_SET and row.category != category:
                continue
            hay = hays[i]
            if tok0 in hay and (not rest or all(tok in hay for tok in rest)):
                out.append(row)
                if limit is not None and len(out) >= limit:
                    break
        return out

    # Text search without hero filter: jump directly between matching lines in C
    # via ``blob.find(longest_token)`` over either the full or category-scoped blob.
    from bisect import bisect_right
    anchor = max(tokens, key=len) if len(tokens) > 1 else tokens[0]
    rest = tuple(tok for tok in tokens if tok != anchor) if len(tokens) > 1 else ()
    out = []
    if category == "All":
        blob, starts, hays = _search_blob(catalog)
        find_in_blob = blob.find
        pos = find_in_blob(anchor, 1)
        while pos != -1:
            idx = bisect_right(starts, pos) - 1
            if not rest or all(tok in hays[idx] for tok in rest):
                out.append(rows[idx])
                if limit is not None and len(out) >= limit:
                    break
            next_nl = find_in_blob("\n", pos)
            if next_nl == -1:
                break
            pos = find_in_blob(anchor, next_nl + 1)
        return out

    blob, starts, indices, hays = _category_search_blob(catalog, category)
    find_in_blob = blob.find
    pos = find_in_blob(anchor, 1)
    while pos != -1:
        pos_idx = bisect_right(starts, pos) - 1
        row_idx = indices[pos_idx]
        if not rest or all(tok in hays[row_idx] for tok in rest):
            out.append(rows[row_idx])
            if limit is not None and len(out) >= limit:
                break
        next_nl = find_in_blob("\n", pos)
        if next_nl == -1:
            break
        pos = find_in_blob(anchor, next_nl + 1)
    return out


def search_conversations(
    catalog: SoundCatalog,
    query: str = "",
    *,
    hero_key: str = "",
    limit: int | None = 300,
) -> list[ConversationChain]:
    hkey = str(hero_key or "").strip().casefold()
    tokens = str(query or "").casefold().split()
    chains = catalog.conversations
    if not hkey and not tokens:
        return list(chains[:limit]) if limit is not None else list(chains)
    hays, hero_sets = _chain_search_cache(catalog)
    out: list[ConversationChain] = []
    if not tokens:
        for chain, hset in zip(chains, hero_sets):
            if hkey in hset:
                out.append(chain)
                if limit is not None and len(out) >= limit:
                    break
        return out
    tok0 = tokens[0]
    rest = tokens[1:]
    for chain, hay, hset in zip(chains, hays, hero_sets):
        if hkey and hkey not in hset:
            continue
        if tok0 not in hay:
            continue
        if rest and not all(tok in hay for tok in rest):
            continue
        out.append(chain)
        if limit is not None and len(out) >= limit:
            break
    return out


def audio_cache_dir(cache_dir=None) -> Path:
    root = Path(cache_dir) if cache_dir is not None else default_cache_dir()
    out = root / AUDIO_CACHE_SUBDIR
    out.mkdir(parents=True, exist_ok=True)
    return out


def decode_sound_pcm(
    vpk_path,
    sound_path: str,
    *,
    ffmpeg=None,
    archive=None,
) -> tuple[array, int, int, float]:
    """Decode one ``.vsnd_c`` into 48 kHz 16-bit stereo PCM ``(pcm, rate, ch, duration_s)``."""
    arc = archive if archive is not None else source2_assets.open_archive(vpk_path)
    if arc is None:
        raise FileNotFoundError("Could not open Deadlock stock VPK archive.")
    payload = arc.read(sound_path)
    if ffmpeg is None:
        from .audio_lipsync import find_ffmpeg
        ffmpeg = find_ffmpeg()
    pcm = stage_sfx.decode_vsnd(payload, ffmpeg=ffmpeg)
    frames = len(pcm) // stage_sfx.CHANNELS
    duration_s = frames / float(stage_sfx.SAMPLE_RATE) if frames > 0 else 0.0
    return pcm, stage_sfx.SAMPLE_RATE, stage_sfx.CHANNELS, duration_s


def extract_sound_wav(
    vpk_path,
    sound_path: str,
    *,
    ffmpeg=None,
    cache_dir=None,
    archive=None,
) -> tuple[Path, float]:
    """Decode and cache a VPK ``.vsnd_c`` as a reusable 48 kHz stereo PCM WAV on disk.

    Returns ``(wav_path, duration_s)``. Reuses the cached file if already extracted.
    """
    digest = hashlib.sha256(sound_path.casefold().encode("utf-8")).hexdigest()[:12]
    stem = PurePosixPath(sound_path).stem
    if stem.endswith(".vsnd"):
        stem = stem[:-5]
    safe = file_ops.sanitize_path_segment(stem, fallback="vo", max_len=64)
    dest = audio_cache_dir(cache_dir) / f"{digest}_{safe}.wav"
    if dest.is_file() and dest.stat().st_size > 44:
        import wave
        try:
            with wave.open(str(dest), "rb") as wf:
                dur = wf.getnframes() / float(max(1, wf.getframerate()))
                if dur > 0.0:
                    return dest, round(dur, 4)
        except (wave.Error, OSError):
            pass

    pcm, rate, ch, dur = decode_sound_pcm(vpk_path, sound_path, ffmpeg=ffmpeg, archive=archive)
    stage_sfx.write_wav(dest, pcm)
    return dest, round(dur, 4)


def drop_sound_to_track(
    track,
    row: SoundRow,
    wav_path: str | Path,
    *,
    start_s: float = 0.0,
    duration_s: float = 0.0,
    bus: str | None = None,
    gain_db: float = 0.0,
) -> dict | None:
    chosen_bus = bus if bus in anim_audio.AUDIO_BUSES else row.default_bus
    label = f"{row.hero_name}: {row.name}"[:128]
    return anim_audio.add_clip(
        track,
        str(wav_path),
        bus=chosen_bus,
        start_s=start_s,
        duration_s=duration_s,
        gain_db=gain_db,
        name=label,
    )


def drop_conversation_to_track(
    track,
    chain: ConversationChain,
    extracted_turns: list[tuple[SoundRow, Path, float]],
    *,
    start_s: float = 0.0,
    turn_gap_s: float = 0.25,
    gain_db: float = 0.0,
) -> dict | None:
    cursor = max(0.0, float(start_s))
    gap = max(0.0, min(5.0, float(turn_gap_s)))
    current = track
    for row, wav_path, dur in extracted_turns:
        label = f"{row.hero_name} ({row.convo_turn:02d}): {row.name}"[:128]
        current = anim_audio.add_clip(
            current,
            str(wav_path),
            bus="voice",
            start_s=cursor,
            duration_s=max(0.0, float(dur)),
            gain_db=gain_db,
            name=label,
        )
        cursor += max(0.2, float(dur)) + gap
    return current


__all__ = [
    "AUDIO_CACHE_SUBDIR", "CACHE_FORMAT", "CATEGORIES", "CATEGORY_FILTERS",
    "ConversationChain", "INDEX_HEADER_MAGIC", "INDEX_NAME", "SoundCatalog", "SoundRow",
    "audio_cache_dir", "decode_sound_pcm", "default_cache_dir",
    "drop_conversation_to_track", "drop_sound_to_track", "extract_sound_wav",
    "hero_label", "load_or_scan", "parse_conversation_info", "read_index",
    "scan", "search", "search_conversations", "write_index",
]
