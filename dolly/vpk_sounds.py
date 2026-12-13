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
_MAX_SOUNDS = 250_000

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
    """Friendly display name for a VPK hero/announcer sound folder key."""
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
    prefix = f"{hero_key}_"
    if text.casefold().startswith(prefix.casefold()) and len(text) > len(prefix):
        text = text[len(prefix):]
    # Remove redundant "match_start_" prefix when already inside a convo display.
    words = [w for w in text.split("_") if w]
    return " ".join(w.upper() if w in ("vo", "sfx", "ult", "alt", "hp") else w.capitalize()
                    for w in words) or stem


def parse_conversation_info(hero_key: str, stem: str) -> tuple[str, int]:
    """Return ``(chain_id, turn_number)`` if ``stem`` belongs to a multi-line convo, else ``("", 0)``."""
    m = _CONVO_RE.match(stem.casefold())
    if not m:
        return "", 0
    context = m.group("context")
    num = int(m.group("num"))
    turn = int(m.group("turn"))
    # Normalize context so both speakers share the exact same chain_id.
    chain_id = f"{context}_convo{num:02d}"
    return chain_id, turn


@dataclass(frozen=True)
class SoundRow:
    """One indexed stock VPK sound entry."""
    id: int
    category: str       # "Voicelines", "Abilities", "Weapons"
    hero_key: str       # folder key, e.g. "atlas", "haze", "announcer"
    hero_name: str      # display label, e.g. "Abrams", "Haze", "Announcer"
    convo_id: str       # shared multi-hero chain id or ""
    convo_turn: int     # 1-based turn order inside convo_id or 0
    name: str           # human-readable line/sound label
    path: str           # compiled VPK path ("sounds/.../*.vsnd_c")
    transcript: str = ""  # official offline VO script line from citadel_generated_vo_english.txt

    @property
    def default_bus(self) -> str:
        return "voice" if self.category == "Voicelines" else "sfx"


@dataclass(frozen=True)
class ConversationChain:
    """Ordered multi-turn hero conversation stitched across speaker folders."""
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
    heroes: tuple[tuple[str, str], ...] = ()          # sorted (hero_key, hero_name)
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


def _classify_entry(entry: str) -> tuple[str, str, str, str, int] | None:
    """Return ``(category, hero_key, convo_id, display_name, turn)`` for one VPK sound."""
    if not _is_valid_sound_entry(entry):
        return None
    parts = PurePosixPath(entry).parts
    if len(parts) < 4:
        return None
    bucket = parts[1]
    hero_key = parts[2].casefold()
    stem = PurePosixPath(entry).stem  # drops .vsnd_c
    if stem.endswith(".vsnd"):
        stem = stem[:-5]
    if bucket == "vo":
        category = "Voicelines"
        convo_id, turn = parse_conversation_info(hero_key, stem)
        # Announcer subfolders like sounds/vo/announcer/female_patron/...
        if hero_key == "announcer" and len(parts) >= 5:
            hero_key = parts[3].casefold()
    elif bucket == "abilities":
        category = "Abilities"
        convo_id, turn = "", 0
    elif bucket == "weapons":
        category = "Weapons"
        convo_id, turn = "", 0
    else:
        return None
    return category, hero_key, convo_id, _clean_line_label(stem, hero_key), turn


def _convo_sort_key(chain: ConversationChain) -> tuple[str, str]:
    """Deterministic ASCII sort key shared 1-to-1 with native/src/dolly_sound_catalog.hpp."""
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
        # Sort identically to native/src/dolly_sound_catalog.hpp so chain indices match 1-to-1.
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
    # Deduplicate hero aliases that map to the same display name (e.g. atlas + abrams -> Abrams).
    by_display: dict[str, str] = {}
    for r in row_tuple:
        key_d = r.hero_name.casefold()
        # Prefer the VO hero key when present so conversation lookups stay natural.
        if key_d not in by_display or r.category == "Voicelines":
            by_display[key_d] = r.hero_name
    heroes = tuple(sorted(((name.casefold(), name) for name in by_display.values()),
                          key=lambda pair: pair[1].casefold()))
    chains = _build_chains(row_tuple)
    return SoundCatalog(vpk=vpk, size=size, mtime_ns=mtime_ns,
                        rows=row_tuple, heroes=heroes, conversations=chains)


def load_vo_transcripts(vpk_path) -> dict[str, str]:
    """Load official offline VO transcripts beside ``pak01_dir.vpk`` (zero network)."""
    vpk = Path(vpk_path)
    loc_file = vpk.parent.joinpath(*_VO_LOC_REL)
    if not loc_file.is_file():
        return {}
    exact: dict[str, str] = {}
    stripped: dict[str, str] = {}
    try:
        with loc_file.open("r", encoding="utf-8-sig", errors="replace") as fh:
            for line in fh:
                m = _VDF_KV_RE.match(line)
                if not m:
                    continue
                key = m.group(1).strip().casefold()
                if not key or key in ("lang", "language", "tokens"):
                    continue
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
                exact[key] = val
                base = _VO_LOC_SUFFIX_RE.sub("", key)
                if base and base != key and base not in stripped:
                    stripped[base] = val
    except OSError:
        return {}
    out = stripped
    out.update(exact)
    return out


def _lookup_transcript(transcripts: dict[str, str], stem: str) -> str:
    if not transcripts or not stem:
        return ""
    cur = stem.casefold()
    hit = transcripts.get(cur)
    if hit:
        return hit
    base = _VO_LOC_SUFFIX_RE.sub("", cur)
    if base != cur:
        hit = transcripts.get(base)
        if hit:
            return hit
        cur = base
    # Strip trailing variant/alt suffixes (e.g. _alt_01, _02) only when the base stem exists.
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
    """Walk the stock VPK directory tree and build the sound catalog (no payload reads)."""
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
    for entry in sorted(entries):
        parsed = _classify_entry(entry)
        if parsed is None:
            continue
        category, hero_key, convo_id, label, turn = parsed
        transcript = ""
        if category == "Voicelines" and transcripts:
            stem = PurePosixPath(entry).stem
            if stem.endswith(".vsnd"):
                stem = stem[:-5]
            transcript = _lookup_transcript(transcripts, stem)
        rows.append(SoundRow(
            id=len(rows),
            category=category,
            hero_key=hero_key,
            hero_name=hero_label(hero_key),
            convo_id=convo_id,
            convo_turn=turn,
            name=label,
            path=entry,
            transcript=transcript,
        ))
    return _finalize_catalog(str(vpk), size, mtime_ns, rows)


def _field(value: str) -> str:
    return "".join(" " if ord(ch) < 0x20 or ord(ch) == 0x7F else ch for ch in str(value))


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
    """Parse ``vpk_sounds.idx``; return ``None`` when missing or malformed."""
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
    """Return the cached stock sound catalog, rebuilding automatically when the VPK changes."""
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


def search(
    catalog: SoundCatalog,
    query: str = "",
    *,
    category: str = "All",
    hero_key: str = "",
    limit: int | None = 500,
) -> list[SoundRow]:
    """Filter indexed sounds by category, hero (key or display name), and search query."""
    if category not in CATEGORY_FILTERS:
        raise ValueError(f"Unknown sound category: {category!r}")
    hkey = str(hero_key or "").strip().casefold()
    tokens = str(query or "").casefold().split()
    out: list[SoundRow] = []
    for row in catalog.rows:
        if category == "Conversations" and not row.convo_id:
            continue
        if category in CATEGORIES and row.category != category:
            continue
        if hkey and not _matches_hero(hkey, row.hero_key, row.hero_name):
            continue
        if tokens:
            hay = f"{row.hero_name} {row.hero_key} {row.name} {row.convo_id} {row.path} {row.transcript}".casefold()
            if not all(tok in hay for tok in tokens):
                continue
        out.append(row)
        if limit is not None and len(out) >= limit:
            break
    return out


def search_conversations(
    catalog: SoundCatalog,
    query: str = "",
    *,
    hero_key: str = "",
    limit: int | None = 300,
) -> list[ConversationChain]:
    """Filter multi-turn hero conversation chains by participating hero and query."""
    hkey = str(hero_key or "").strip().casefold()
    tokens = str(query or "").casefold().split()
    out: list[ConversationChain] = []
    for chain in catalog.conversations:
        if hkey and not any(_matches_hero(hkey, hk, hn) for hk, hn in zip(chain.hero_keys, chain.heroes)):
            continue
        if tokens:
            hay = " ".join((
                chain.title, chain.chain_id, *chain.heroes, *chain.hero_keys,
                *(t.transcript for t in chain.turns if t.transcript),
            )).casefold()
            if not all(tok in hay for tok in tokens):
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
    """Add one extracted VPK sound to ``project.anim_audio`` on its bus (Voice / SFX)."""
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
    """Stagger every turn of a hero conversation sequentially onto the ``voice`` bus."""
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
