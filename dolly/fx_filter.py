"""Live particle and ability effects filter (B-11).

A shot can hide particle systems by effect path, hide every particle, or solo
one system for a preview. The filter applies to the live view and to exports:

* Replay (Fast Replay Engine): ``DollyReplayServer`` withholds the hidden
  systems from the stream (``set_fx_filter``), destroying what a change hides
  at once and re-creating what it shows again.
* Stage: the native Stage FX spawner skips cues whose effect is suppressed.
* Hide all particles also journals ``r_drawparticles 0`` (Classic replay, Stage
  and every other particle source) and always restores it.

A particle create names its system by resource id: MurmurHash64B of the
lower-case ``particles/.../x.vpcf`` path, seed ``0xEDABCDEF``
(:func:`resource_hash`). No demo string table carries the paths, so the stock
VPK's effect list names them (:func:`write_names_file`); an unknown id shows as
``fx_<id>.vpcf`` and filters by id all the same.

The shot saves ``{"hide_all": bool, "hidden": [paths]}`` (``to_dict``); a solo
is a session preview and is never saved. The editor publishes the effects
showing around the tick and the filter over them in the DLYFXF01 block
(native/include/dolly_fx_filter_wire.hpp), mirrored here by ``HEADER`` and
``ITEM``.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import os
from pathlib import Path
import re
import struct
import tempfile
from typing import Any, Iterable

WIRE_MAGIC = b"DLYFXF01"
WIRE_ABI = 1
# Its own 16 KiB page after the Collab page (object_wire.SCENE_FX_FILTER_OFFSET).
WIRE_OFFSET = 2281472
PAGE_BYTES = 16384
HEADER = struct.Struct("<8s10I")
ITEM = struct.Struct("<IIBBH128s40s24s")
MAX_ITEMS = 64
BLOCK_BYTES = HEADER.size + MAX_ITEMS * ITEM.size
PATH_BYTES = 128
NAME_BYTES = 40
OWNER_BYTES = 24
assert HEADER.size == 48 and ITEM.size == 204 and BLOCK_BYTES == 13104
assert WIRE_OFFSET + BLOCK_BYTES <= WIRE_OFFSET + PAGE_BYTES

FLAG_AVAILABLE = 1 << 0
FLAG_HIDE_ALL = 1 << 1
FLAG_STAGE = 1 << 2
FLAG_SOLO = 1 << 3
ITEM_EMITTING = 1 << 0
ITEM_HIDDEN = 1 << 1
ITEM_SOLO = 1 << 2

CATEGORIES = ("Abilities", "Combat", "World")
# Hidden systems a shot may keep; each always has a row, so a mute can be undone.
MAX_HIDDEN = 48
# How long a system stays listed after its last instance ends (DollyReplayServer
# particles.Linger): 256 ticks, 4 s at 64 Hz.
LINGER_TICKS = 256
DRAW_PARTICLES_CVAR = "r_drawparticles"
NAMES_FILE = "fx_names.txt"

_PATH_CHARS = re.compile(r"[a-z0-9_./-]+")
_FALLBACK = re.compile(r"fx_([0-9a-f]{16})\.vpcf")
_SEED = 0xEDABCDEF
_M32 = 0xFFFFFFFF


# Resource ids -----------------------------------------------------------------------

def normalize_path(path: str) -> str:
    """Lower case, forward slashes and no compiled ``_c`` suffix."""
    text = str(path).strip().replace("\\", "/").lower()
    return text[:-2] if text.endswith("_c") else text


def _murmur64b(data: bytes, seed: int) -> int:
    m, r = 0x5BD1E995, 24

    def mix(h, k):
        k = (k * m) & _M32
        k ^= k >> r
        k = (k * m) & _M32
        return ((h * m) & _M32) ^ k

    h1 = (seed ^ len(data)) & _M32
    h2 = (seed >> 32) & _M32
    i, n = 0, len(data)
    while n - i >= 8:
        h1 = mix(h1, int.from_bytes(data[i:i + 4], "little"))
        h2 = mix(h2, int.from_bytes(data[i + 4:i + 8], "little"))
        i += 8
    if n - i >= 4:
        h1 = mix(h1, int.from_bytes(data[i:i + 4], "little"))
        i += 4
    tail = data[i:]
    if len(tail) == 3:
        h2 ^= tail[2] << 16
    if len(tail) >= 2:
        h2 ^= tail[1] << 8
    if tail:
        h2 ^= tail[0]
        h2 = (h2 * m) & _M32
    h1 = ((h1 ^ (h2 >> 18)) * m) & _M32
    h2 = ((h2 ^ (h1 >> 22)) * m) & _M32
    h1 = ((h1 ^ (h2 >> 17)) * m) & _M32
    h2 = ((h2 ^ (h1 >> 19)) * m) & _M32
    return (h1 << 32) | h2


def resource_hash(path: str) -> int:
    """The resource id a particle create carries for ``path`` (or the id an
    ``fx_<id>.vpcf`` fallback name stands for)."""
    text = normalize_path(path)
    fallback = _FALLBACK.fullmatch(text)
    if fallback:
        return int(fallback.group(1), 16)
    return _murmur64b(text.encode("utf-8"), _SEED)


def fallback_path(hash_value: int) -> str:
    return f"fx_{int(hash_value) & 0xFFFFFFFFFFFFFFFF:016x}.vpcf"


def valid_path(path: Any) -> bool:
    """A stock effect path (``particles/.../x.vpcf``) or an ``fx_<id>.vpcf`` name."""
    if not isinstance(path, str) or not path or len(path.encode("utf-8")) >= PATH_BYTES:
        return False
    if _FALLBACK.fullmatch(path):
        return True
    return (path == normalize_path(path) and path.startswith("particles/")
            and path.endswith(".vpcf") and _PATH_CHARS.fullmatch(path) is not None
            and ".." not in path and "//" not in path)


# Names and categories ---------------------------------------------------------------
# Mirrors native/replay_server/internal/particles/names.go Classify; both are
# tested against the same vectors.

_ABILITY_PREFIXES = ("particles/abilities/", "particles/heroes/", "particles/items/",
                     "particles/upgrades/", "particles/modifiers/", "particles/status_fx/",
                     "particles/dynamo/", "particles/familiar/")
_COMBAT_PREFIXES = ("particles/weapon_fx/", "particles/impact_fx/", "particles/blood_impact/",
                    "particles/blood_fx/")
_COMBAT_TOKENS = ("muzzle", "tracer", "impact", "bullet", "headshot", "lifesteal", "damage",
                  "_dmg", "_hit", "crit", "melee", "ricochet")
_OWNER_FOLDERS = ("particles/abilities/", "particles/weapon_fx/", "particles/heroes/",
                  "particles/upgrades/", "particles/items/")
_UPPER_WORDS = frozenset(("fx", "vfx", "ui", "hud", "aoe", "npc", "cp", "lod"))
_FRIENDLY_EFFECTS = {
    "particles/generic/holding_gold_neutral.vpcf": ("Souls Bag (Unsecured)", "Player", 2),
    "particles/generic/holding_gold_neutral_model.vpcf": ("Souls Bag Model", "Player", 2),
    "particles/generic/idol_carry.vpcf": ("Soul Urn (Carried)", "Player", 2),
    "particles/generic/idol_carry_model.vpcf": ("Soul Urn Model", "Player", 2),
    "particles/generic/holding_gold_idol.vpcf": ("Soul Urn Glow", "Player", 2),
}


def _words(text: str) -> str:
    out = []
    for word in re.split(r"[_\-\s]+", text):
        if not word:
            continue
        out.append(word.upper() if word in _UPPER_WORDS else word[:1].upper() + word[1:])
    return " ".join(out)


def classify(path: str) -> tuple[str, str, int]:
    """``(friendly name, owner, category index)`` of an effect path."""
    p = normalize_path(path)
    friendly = _FRIENDLY_EFFECTS.get(p)
    if friendly is not None:
        return friendly
    fallback = _FALLBACK.fullmatch(p)
    if fallback:
        return f"Effect {fallback.group(1)[:8]}", "Unknown", CATEGORIES.index("World")
    stem = p.rsplit("/", 1)[-1]
    stem = stem[:-5] if stem.endswith(".vpcf") else stem
    if p.startswith(_ABILITY_PREFIXES):
        category = 0
    elif p.startswith(_COMBAT_PREFIXES) or any(token in stem for token in _COMBAT_TOKENS):
        category = 1
    else:
        category = 2
    owner = ""
    for folder in _OWNER_FOLDERS:
        if p.startswith(folder):
            rest = p[len(folder):]
            if "/" in rest:
                owner = rest.split("/", 1)[0]
            break
    if not owner:
        if p.startswith("particles/npc/"):
            owner = "npc"
        elif p.startswith("particles/trooper/"):
            owner = "trooper"
    name = stem
    if owner and owner != "npc" and stem.startswith(owner + "_") and len(stem) > len(owner) + 1:
        name = stem[len(owner) + 1:]
    return _words(name), _words(owner) or CATEGORIES[category], category


# The shot's filter -------------------------------------------------------------------

@dataclass(frozen=True)
class FxFilter:
    """``hide_all`` and ``hidden`` (sorted effect paths) save with the shot;
    ``solo`` (one effect path, or ``""``) is a session preview only."""
    hide_all: bool = False
    hidden: tuple[str, ...] = ()
    solo: str = ""

    def validate(self) -> "FxFilter":
        if type(self.hide_all) is not bool:
            raise ValueError("Hide all particles must be on or off")
        if not isinstance(self.hidden, tuple) or len(self.hidden) > MAX_HIDDEN:
            raise ValueError(f"A shot can hide at most {MAX_HIDDEN} effects")
        for path in self.hidden:
            if not valid_path(path):
                raise ValueError("A hidden effect has an invalid path")
        if tuple(sorted(set(self.hidden))) != self.hidden:
            raise ValueError("Hidden effects must be unique and sorted")
        if self.solo != "" and not valid_path(self.solo):
            raise ValueError("The soloed effect has an invalid path")
        return self

    @property
    def saved(self) -> "FxFilter":
        """What the shot keeps: the solo dropped."""
        return replace(self, solo="") if self.solo else self

    @property
    def active(self) -> bool:
        return self.hide_all or bool(self.hidden) or bool(self.solo)

    def suppressed(self, path: str) -> bool:
        """Whether the effect at ``path`` is withheld."""
        if self.hide_all:
            return True
        if self.solo:
            return normalize_path(path) != self.solo
        return normalize_path(path) in self.hidden

    def with_hidden(self, path: str, hidden: bool) -> "FxFilter":
        path = normalize_path(path)
        if not valid_path(path):
            raise ValueError("That effect has no valid path")
        current = set(self.hidden)
        if hidden:
            if path not in current and len(current) >= MAX_HIDDEN:
                raise ValueError(f"A shot can hide at most {MAX_HIDDEN} effects; show one first")
            current.add(path)
        else:
            current.discard(path)
        return replace(self, hidden=tuple(sorted(current))).validate()

    def with_solo(self, path: str) -> "FxFilter":
        path = normalize_path(path) if path else ""
        if path and not valid_path(path):
            raise ValueError("That effect has no valid path")
        return replace(self, solo=path).validate()

    def with_hide_all(self, hide_all: bool) -> "FxFilter":
        return replace(self, hide_all=bool(hide_all))

    def to_dict(self) -> dict[str, Any]:
        return {"hide_all": self.hide_all, "hidden": list(self.hidden)}

    @classmethod
    def from_dict(cls, value: Any) -> "FxFilter":
        """Load a saved ``"fx_filter"`` object (a solo is never read back)."""
        if not isinstance(value, dict):
            raise ValueError("The FX filter must be an object")
        unknown = set(value) - {"hide_all", "hidden"}
        if unknown:
            raise ValueError("Unknown FX filter field: " + ", ".join(sorted(map(str, unknown))))
        hide_all = value.get("hide_all", False)
        hidden = value.get("hidden", [])
        if type(hide_all) is not bool:
            raise ValueError("FX filter hide_all must be true or false")
        if not isinstance(hidden, list) or not all(isinstance(p, str) for p in hidden):
            raise ValueError("FX filter hidden must be a list of effect paths")
        return cls(hide_all, tuple(sorted({normalize_path(p) for p in hidden}))).validate()

    def server_request(self) -> dict[str, Any]:
        """The ``set_fx_filter`` fields for DollyReplayServer."""
        return {"hide_all": self.hide_all,
                "hidden": sorted(resource_hash(p) for p in self.hidden),
                "solo": resource_hash(self.solo) if self.solo else 0}


FX_FILTER_DEFAULT = FxFilter()


# Catalog rows -----------------------------------------------------------------------

@dataclass(frozen=True)
class FxItem:
    """One particle system around the tick (or one Stage effect)."""
    hash: int
    path: str
    name: str
    owner: str
    category: int
    instances: int = 0
    emitting: bool = False
    last_tick: int = 0


def item_for(path: str, *, instances: int = 0, emitting: bool = False, last_tick: int = 0,
             owner: str | None = None, hash_value: int | None = None) -> FxItem:
    path = normalize_path(path)
    name, default_owner, category = classify(path)
    return FxItem(resource_hash(path) if hash_value is None else int(hash_value), path, name,
                  owner or default_owner, category, int(instances), bool(emitting), int(last_tick))


def items_from_server(reply: Any, names: dict[int, str] | None = None) -> list[FxItem]:
    """Rows of a DollyReplayServer ``fx_list`` reply. ``names`` (resource id ->
    path) names systems the server listed as ``fx_<id>.vpcf``."""
    fx = reply.get("fx") if isinstance(reply, dict) and "fx" in reply else reply
    rows = fx.get("items") if isinstance(fx, dict) else None
    out = []
    for row in rows or ():
        if not isinstance(row, dict):
            continue
        try:
            hash_value = int(row["hash"])
            path = str(row.get("path") or fallback_path(hash_value))
        except (KeyError, TypeError, ValueError):
            continue
        if _FALLBACK.fullmatch(path) and names and hash_value in names:
            path = names[hash_value]
        if not valid_path(path):
            path = fallback_path(hash_value)
        out.append(item_for(path, instances=int(row.get("instances", 0) or 0),
                            emitting=bool(row.get("emitting")),
                            last_tick=int(row.get("last_tick", 0) or 0), hash_value=hash_value))
    return out


def stage_items(cues: Iterable[dict], t: float, owners: dict[int, str] | None = None) -> list[FxItem]:
    """The Stage's placed FX cues grouped by effect: instances live at ``t``,
    emitting when any is, owned by the object the cue rides on."""
    groups: dict[str, dict] = {}
    for cue in cues or ():
        path = normalize_path(cue.get("path", ""))
        if not valid_path(path):
            continue
        start = float(cue.get("start_s", 0.0))
        end = start + float(cue.get("duration_s", 0.0))
        live = start <= t < end
        group = groups.setdefault(path, {"live": 0, "last": 0.0, "owner": None})
        group["live"] += int(live)
        group["last"] = max(group["last"], min(end, t) if start <= t else 0.0)
        uid = int(cue.get("uid", 0) or 0)
        if group["owner"] is None and uid and owners and uid in owners:
            group["owner"] = owners[uid][:OWNER_BYTES - 1]
    items = [item_for(path, instances=g["live"], emitting=g["live"] > 0,
                      last_tick=int(g["last"] * 1000), owner=g["owner"] or "Stage")
             for path, g in groups.items()]
    return order(items)


def order(items: Iterable[FxItem]) -> list[FxItem]:
    """Emitting first, then most recently seen, then by path."""
    return sorted(items, key=lambda it: (not it.emitting, -it.last_tick, it.path))


def rows(items: Iterable[FxItem], fx: FxFilter) -> list[tuple[FxItem, int]]:
    """The rows the block carries: every hidden (and the soloed) effect first so
    a mute can always be undone, then the live list, at most ``MAX_ITEMS``."""
    listed = order(items)
    by_hash = {it.hash: it for it in listed}
    pinned = [p for p in fx.hidden] + ([fx.solo] if fx.solo and fx.solo not in fx.hidden else [])
    keep: dict[int, FxItem] = {}
    for path in pinned:
        h = resource_hash(path)
        keep[h] = by_hash.get(h) or item_for(path, hash_value=h)
    for it in listed:
        if len(keep) >= MAX_ITEMS:
            break
        keep.setdefault(it.hash, it)
    hidden = {resource_hash(p) for p in fx.hidden}
    solo = resource_hash(fx.solo) if fx.solo else None
    out = []
    for it in order(keep.values()):
        flags = (ITEM_EMITTING if it.emitting else 0) | (ITEM_HIDDEN if it.hash in hidden else 0)
        flags |= ITEM_SOLO if it.hash == solo else 0
        out.append((it, flags))
    return out


def _text(value: str, size: int) -> bytes:
    raw = str(value).encode("utf-8", "replace")[:size - 1]
    return raw.decode("utf-8", "ignore").encode("utf-8").ljust(size, b"\0")


def pack(sequence: int, items: Iterable[FxItem], fx: FxFilter, *, available: bool = True,
         stage: bool = False, revision: int = 0, tick: int = 0, key: int = 0) -> bytes:
    """The DLYFXF01 block (``BLOCK_BYTES``)."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= _M32:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    fx.validate()
    listed = rows(items, fx) if available else []
    live = sum(1 for it, _ in listed if it.emitting)
    hidden = sum(1 for _, flags in listed if flags & ITEM_HIDDEN)
    flags = (FLAG_AVAILABLE if available else 0) | (FLAG_HIDE_ALL if fx.hide_all else 0)
    flags |= (FLAG_STAGE if stage else 0) | (FLAG_SOLO if any(f & ITEM_SOLO for _, f in listed) else 0)
    data = bytearray(BLOCK_BYTES)
    HEADER.pack_into(data, 0, WIRE_MAGIC, sequence, WIRE_ABI, flags, int(revision) & _M32,
                     len(listed), live, hidden, int(tick) & _M32, int(key) & _M32, 0)
    for index, (it, item_flags) in enumerate(listed):
        ITEM.pack_into(data, HEADER.size + index * ITEM.size, it.hash & _M32, it.hash >> 32,
                       it.category, item_flags, min(int(it.instances), 0xFFFF),
                       _text(it.path, PATH_BYTES), _text(it.name, NAME_BYTES),
                       _text(it.owner, OWNER_BYTES))
    return bytes(data)


def unpack(data: bytes) -> dict | None:
    """Parse a DLYFXF01 block (``None`` for an unpublished, all-zero block)."""
    if len(data) != BLOCK_BYTES:
        raise ValueError("FX filter block returned the wrong size")
    if not any(data):
        return None
    (magic, sequence, abi, flags, revision, count, live, hidden, tick, key,
     reserved) = HEADER.unpack_from(data)
    if magic != WIRE_MAGIC or abi != WIRE_ABI or count > MAX_ITEMS or reserved or sequence & 1:
        raise ValueError("FX filter block does not match this build")
    items = []
    for index in range(count):
        lo, hi, category, item_flags, instances, path, name, owner = ITEM.unpack_from(
            data, HEADER.size + index * ITEM.size)
        items.append({"hash": lo | (hi << 32), "category": category, "flags": item_flags,
                      "instances": instances,
                      "path": path.split(b"\0", 1)[0].decode("utf-8", "replace"),
                      "name": name.split(b"\0", 1)[0].decode("utf-8", "replace"),
                      "owner": owner.split(b"\0", 1)[0].decode("utf-8", "replace")})
    return {"sequence": sequence, "flags": flags, "revision": revision, "live": live,
            "hidden": hidden, "tick": tick, "key": key, "items": items}


def split_hash(hash_value: int) -> tuple[float, float]:
    """A resource id as the two exact halves an editor action carries."""
    return float(hash_value & _M32), float((hash_value >> 32) & _M32)


def join_hash(lo: Any, hi: Any) -> int:
    for half in (lo, hi):
        if isinstance(half, bool) or not isinstance(half, (int, float)) or half != int(half) \
                or not 0 <= half <= _M32:
            raise ValueError("The effect id is invalid")
    return int(lo) | (int(hi) << 32)


# Effect names for the replay server ---------------------------------------------------

def write_names_file(directory, paths: Iterable[str]) -> Path:
    """Write ``fx_names.txt`` (one effect path per line, LF) atomically and
    return its path; the replay server names systems from it."""
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    unique = sorted({normalize_path(p) for p in paths if normalize_path(p).endswith(".vpcf")})
    target = directory / NAMES_FILE
    fd, temp = tempfile.mkstemp(prefix=".fx_names.", dir=directory)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            handle.write("".join(path + "\n" for path in unique))
        os.replace(temp, target)
    except BaseException:
        try:
            os.unlink(temp)
        except OSError:
            pass
        raise
    return target


def names_map(paths: Iterable[str]) -> dict[int, str]:
    return {resource_hash(p): normalize_path(p) for p in paths}


def vpk_effect_paths(vpk_path) -> list[str]:
    """Every ``particles/*.vpcf`` in the stock VPK (directory walk, no payload)."""
    from . import panorama_assets, vpk_models
    vpk = Path(vpk_path)
    if vpk.name.casefold() != vpk_models.STOCK_VPK_NAME:
        raise ValueError("Effect names come only from the stock pak01_dir.vpk")
    entries = panorama_assets.list_vpk_entries(vpk, prefixes=("particles/",),
                                               suffixes=(".vpcf_c",), max_entries=400_000)
    return [entry[:-2] for entry in entries]


def ensure_names_file(vpk_path, directory) -> Path | None:
    """``fx_names.txt`` in ``directory``, rebuilt when the VPK changed; ``None``
    when the VPK cannot be read (systems then list by id)."""
    from . import vpk_models
    directory = Path(directory)
    target = directory / NAMES_FILE
    stamp = directory / (NAMES_FILE + ".stamp")
    try:
        size, mtime_ns = vpk_models.vpk_fingerprint(Path(vpk_path))
        key = f"{size}:{mtime_ns}"
        if target.is_file() and stamp.is_file() and stamp.read_text(encoding="utf-8") == key:
            return target
        write_names_file(directory, vpk_effect_paths(vpk_path))
        stamp.write_text(key, encoding="utf-8", newline="\n")
        return target
    except (OSError, ValueError):
        return target if target.is_file() else None
