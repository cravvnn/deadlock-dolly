"""Stage FX: stock particle cues on the Anim timeline and their DLYFX001 block.

A cue plays one stock Deadlock effect (``particles/.../x.vpcf``) for a span of
the Anim timeline's shot seconds, either at a world point or riding on a
placed object (a character's origin, pelvis, chest, head, a hand or the muzzle
of the gun it holds). The
project stores the cues as the optional ``"fx"`` list of
``Project.anim_timeline`` (omitted while empty, so other shots keep their
bytes and their format version)::

    {"id": 1, "path": "particles/abilities/dynamo/dynamo_singularity.vpcf",
     "name": "Dynamo Singularity", "start_s": 1.5, "duration_s": 3.0,
     "uid": 0, "anchor": "origin", "position": [x, y, z],
     "angles": [pitch, yaw, roll], "scale": 1.0, "cp1_radius": 0.0}

``uid`` 0 spawns at the world ``position`` turned by the world ``angles``;
any other uid follows that object and ``position`` is an offset (at most
1000 u on each axis) along the anchor's own axes, ``angles`` a turn within
them (``dolly_stage_fx.cpp`` ``place_on_frame``): a muzzle anchor
(``"muzzle"``, ``"muzzle_l"``, ``"muzzle_r"``) rides the model's muzzle
attachment, so +X runs down the barrel; every other anchor rides the object's
facing (+X forward, +Y left, +Z up). A model without a muzzle attachment uses
its weapon bone, else the hand. ``cp1_radius`` > 0 sets the effect's control
point 1 to ``(cp1_radius, scale, 0)``, the radius most stock area effects read.

``pack`` writes the seqlocked DLYFX001 block into the unused tail of the
64 KiB Anim page (``FX_OFFSET`` = Anim page + 57,344; the DLYANM01 block ends
at 56,624), so the shared mapping does not grow::

    header <8s4I>   magic "DLYFX001", sequence, abi = 1, flags = 0, count 0..32
    cue    <4I10f184s>  id, uid, anchor, flags = 0, start, duration,
                        position[3], angles[3], scale, cp1_radius,
                        char path[184] (ASCII, NUL-terminated)
    total  24 + 32 * 240 = 7,704 bytes (the tail holds 8,192)

The editing helpers return new lists (the project keeps the previous one for
Undo); ``active`` and ``content_end`` mirror ``dolly_stage_fx.cpp``.
"""
from __future__ import annotations

import copy
import math
import re
import struct

MAGIC = b"DLYFX001"
ABI = 1
WIRE_BASE_CUES = 32
EXT_MAGIC = b"DLYFX003"
EXT_ABI = 1
EXT_MAX_CUES = 64
EXT_OFFSET = 2383872
EXT_PAGE_BYTES = 16384
MAX_FX_CUES = WIRE_BASE_CUES + EXT_MAX_CUES
PATH_BYTES = 184
MAX_PATH_BYTES = PATH_BYTES - 1
MAX_NAME_CHARS = 64

START_RANGE = (0.0, 300.0)
DURATION_RANGE = (0.1, 300.0)
DURATION_DEFAULT = 3.0
SCALE_RANGE = (0.1, 10.0)
CP1_RANGE = (0.0, 2000.0)
OFFSET_LIMIT = 1000.0
POSITION_LIMIT = 1_000_000.0
ANGLE_LIMIT = 3600.0
REWIND_TOLERANCE = 0.05

# The muzzle anchors were appended after "hand_l": a block written before them
# never names them, so DLYFX001 keeps its ABI and every saved shot loads.
ANCHORS = ("origin", "pelvis", "chest", "head", "hand_r", "hand_l", "muzzle", "muzzle_l",
           "muzzle_r")
ANCHOR_LABELS = ("Origin", "Pelvis", "Chest", "Head", "Hand R", "Hand L", "Muzzle", "Muzzle L",
                 "Muzzle R")
MUZZLE_ANCHORS = ("muzzle", "muzzle_l", "muzzle_r")
MUZZLE_BURST = 0.25

ADD_SENTINEL = 0xFFFFFFFF
EDIT_MOVE, EDIT_DELETE, EDIT_RETARGET = 0, 1, 2
# 3 places a cue (its offset, its angles, or a reset of both), 4 adds a clip
# strip's stock FX events, 5 adds a muzzle flash on a character, 6 sets a
# CP0-CP3 keyframe, 7 edits or clears a CP0-CP3 track.
EDIT_PLACE, EDIT_CLIP_FX, EDIT_MUZZLE = 3, 4, 5
EDIT_CP_KEY, EDIT_CP_TRACK = 6, 7
CP_TRACK_SET, CP_TRACK_DELETE_KEY, CP_TRACK_CLEAR = 0, 1, 2
PLACE_OFFSET, PLACE_ANGLES, PLACE_RESET = 0, 1, 2
CLIP_STRIP_MAX = 64
TRACK_MAX = 7
CUE_TRACK_SHIFT = 8
CUE_TRACK_MASK = 0x700

# Additive DLYFX002 multi-CP animation block (CP0-CP3 keyframes and optional
# target-object bindings), appended in its own 16 KiB page strictly after
# object_wire.SCENE_FX_FILTER_MAPPING_BYTES (2,297,856).
CP_MAGIC = b"DLYFX002"
CP_ABI = 1
CP_COUNT = 4
MAX_CP_TRACKS = 128
MAX_CP_KEYS = 512
CP_INTERP_MODES = ("linear", "cubic")
CP_INTERP_LABELS = ("Linear", "Cubic")
CP_TIME_RANGE = (0.0, 300.0)
CP_VALUE_LIMIT = POSITION_LIMIT
CP_KEY_SAME_TIME = 1e-4
CP_HEADER = struct.Struct("<8s6I")
CP_TRACK = struct.Struct("<8I")
CP_KEY = struct.Struct("<4f")
CP_BLOCK_BYTES = CP_HEADER.size + MAX_CP_TRACKS * CP_TRACK.size + MAX_CP_KEYS * CP_KEY.size
CP_PAGE_BYTES = 16384
CP_OFFSET = 2297856
assert CP_HEADER.size == 32 and CP_TRACK.size == 32 and CP_KEY.size == 16
assert CP_BLOCK_BYTES == 12320 and CP_BLOCK_BYTES <= CP_PAGE_BYTES

HEADER = struct.Struct("<8s4I")
CUE = struct.Struct(f"<4I10f{PATH_BYTES}s")
BLOCK_BYTES = HEADER.size + WIRE_BASE_CUES * CUE.size
EXT_BLOCK_BYTES = HEADER.size + EXT_MAX_CUES * CUE.size
# Offset of the block inside the Anim page, and the page's spare tail.
PAGE_OFFSET = 57344
PAGE_TAIL = 65536 - PAGE_OFFSET
assert HEADER.size == 24 and CUE.size == 240
assert BLOCK_BYTES == 7704 and BLOCK_BYTES <= PAGE_TAIL
assert EXT_BLOCK_BYTES == 15384 and EXT_BLOCK_BYTES <= EXT_PAGE_BYTES


FX_OFFSET = 2203648 + PAGE_OFFSET

_FIELDS = ("id", "path", "name", "start_s", "duration_s", "uid", "anchor", "position",
           "angles", "scale", "cp1_radius", "track", "cp_tracks")
_CP_TRACK_FIELDS = ("interp", "target_uid", "target_anchor", "keys")
_CP_KEY_FIELDS = ("t", "value")
_PATH_CHARS = re.compile(r"[A-Za-z0-9_./-]+")
_UPPER_WORDS = frozenset(("fx", "vfx", "ui", "hud", "aoe", "npc", "cp", "lod"))


def _finite(value, label):
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def _ranged(value, low, high, label, digits=4):
    number = _finite(value, label)
    if not low <= number <= high:
        raise ValueError(f"{label} must be between {low:g} and {high:g}")
    return round(number, digits) + 0.0


def _integer(value, low, high, label):
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise ValueError(f"{label} must be a whole number from {low} to {high}")
    return value


def _vector(value, limit, label):
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must hold three numbers")
    return [_ranged(item, -limit, limit, label) for item in value]


def valid_path(path) -> bool:
    if not isinstance(path, str) or not path or len(path) > MAX_PATH_BYTES:
        return False
    if not path.isascii() or not _PATH_CHARS.fullmatch(path):
        return False
    if not path.startswith("particles/") or not path.endswith(".vpcf"):
        return False
    if ".." in path or "//" in path or "\\" in path or path.endswith("/.vpcf"):
        return False
    return True


def effect_path(path) -> str:
    if isinstance(path, str) and path.endswith(".vpcf_c"):
        path = path[:-2]
    if not valid_path(path):
        raise ValueError("Choose a stock particle effect (particles/...vpcf)")
    return path


def display_name(path) -> str:
    stem = str(path).rsplit("/", 1)[-1]
    for suffix in (".vpcf_c", ".vpcf"):
        if stem.endswith(suffix):
            stem = stem[:-len(suffix)]
            break
    words = [word for word in re.split(r"[_\-\s]+", stem) if word]
    result = []
    for word in words:
        if word.isdigit():
            result.append(word)
        elif word.casefold() in _UPPER_WORDS:
            result.append(word.upper())
        else:
            result.append(word[:1].upper() + word[1:].lower())
    return (" ".join(result) or stem or "Effect")[:MAX_NAME_CHARS]


def _name(value, path, label):
    if value is None or value == "":
        return display_name(path)
    if not isinstance(value, str) or len(value) > MAX_NAME_CHARS \
            or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in value) or not value.strip():
        raise ValueError(f"{label} name must be 1 to {MAX_NAME_CHARS} printable characters")
    return value


def anchor_index(anchor) -> int:
    if anchor not in ANCHORS:
        raise ValueError("Choose an anchor: " + ", ".join(ANCHOR_LABELS))
    return ANCHORS.index(anchor)


def validate_cp_key(value, label: str = "CP key") -> dict:
    if isinstance(value, (list, tuple)) and len(value) == 4:
        t = _ranged(value[0], *CP_TIME_RANGE, f"{label} time")
        vec = _vector(value[1:4], CP_VALUE_LIMIT, f"{label} value")
        return {"t": t, "value": vec}
    if not isinstance(value, dict) or set(value) - set(_CP_KEY_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(_CP_KEY_FIELDS)}")
    t = _ranged(value.get("t"), *CP_TIME_RANGE, f"{label} time")
    vec = _vector(value.get("value"), CP_VALUE_LIMIT, f"{label} value")
    return {"t": t, "value": vec}


def validate_cp_track(value, label: str = "CP track") -> dict:
    if not isinstance(value, dict) or set(value) - set(_CP_TRACK_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(_CP_TRACK_FIELDS)}")
    interp = value.get("interp", "linear")
    if interp not in CP_INTERP_MODES:
        raise ValueError(f"{label} interp must be one of {', '.join(CP_INTERP_MODES)}")
    target_uid = _integer(value.get("target_uid", 0), 0, 0xFFFFFFFF, f"{label} target_uid")
    target_anchor = value.get("target_anchor", "origin")
    anchor_index(target_anchor)
    if target_uid == 0:
        target_anchor = "origin"
    raw_keys = value.get("keys", ())
    if raw_keys is None:
        raw_keys = ()
    if not isinstance(raw_keys, (list, tuple)):
        raise ValueError(f"{label} keys must be a list")
    if len(raw_keys) > MAX_CP_KEYS:
        raise ValueError(f"{label} holds at most {MAX_CP_KEYS} keys")
    keys = [validate_cp_key(k, f"{label} key {i}") for i, k in enumerate(raw_keys)]
    keys.sort(key=lambda item: item["t"])
    for i in range(1, len(keys)):
        if keys[i]["t"] - keys[i - 1]["t"] <= CP_KEY_SAME_TIME:
            raise ValueError(f"{label} holds two keys at the same time")
    return {
        "interp": interp,
        "target_uid": target_uid,
        "target_anchor": target_anchor,
        "keys": keys,
    }


def validate_cp_tracks(value, label: str = "CP tracks") -> dict:
    if value is None or value == {}:
        return {}
    if not isinstance(value, dict):
        raise ValueError(f"{label} must be a dict")
    normalized: dict[int, dict] = {}
    for raw_cp, raw_track in value.items():
        if isinstance(raw_cp, bool):
            raise ValueError(f"{label} index must be 0..{CP_COUNT - 1}")
        if isinstance(raw_cp, int):
            cp = raw_cp
        elif isinstance(raw_cp, str) and raw_cp.isdigit():
            cp = int(raw_cp)
        else:
            raise ValueError(f"{label} index must be 0..{CP_COUNT - 1}")
        if not 0 <= cp < CP_COUNT or cp in normalized:
            raise ValueError(f"{label} index must be unique in 0..{CP_COUNT - 1}")
        track = validate_cp_track(raw_track, f"{label} CP{cp}")
        if track["target_uid"] or track["keys"]:
            normalized[cp] = track
    return {str(cp): normalized[cp] for cp in sorted(normalized)}


def validate_cue(value, label: str = "FX cue") -> dict:
    if not isinstance(value, dict) or set(value) - set(_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(_FIELDS)}")
    path = effect_path(value.get("path"))
    uid = _integer(value.get("uid", 0), 0, 0xFFFFFFFF, f"{label} uid")
    anchor = value.get("anchor", "origin")
    anchor_index(anchor)
    if uid == 0:
        anchor = "origin"
    limit = OFFSET_LIMIT if uid else POSITION_LIMIT
    track = _integer(value.get("track", 0), 0, TRACK_MAX, f"{label} track")
    cp_tracks = validate_cp_tracks(value.get("cp_tracks"), f"{label} cp_tracks")
    result = {
        "id": _integer(value.get("id"), 1, 0xFFFFFFFF, f"{label} id"),
        "path": path,
        "name": _name(value.get("name"), path, label),
        "start_s": _ranged(value.get("start_s", 0.0), *START_RANGE, f"{label} start"),
        "duration_s": _ranged(value.get("duration_s", DURATION_DEFAULT), *DURATION_RANGE,
                              f"{label} duration"),
        "uid": uid,
        "anchor": anchor,
        "position": _vector(value.get("position", (0.0, 0.0, 0.0)), limit,
                            f"{label} offset" if uid else f"{label} position"),
        "angles": _vector(value.get("angles", (0.0, 0.0, 0.0)), ANGLE_LIMIT,
                          f"{label} angles"),
        "scale": _ranged(value.get("scale", 1.0), *SCALE_RANGE, f"{label} scale"),
        "cp1_radius": _ranged(value.get("cp1_radius", 0.0), *CP1_RANGE, f"{label} CP1 radius"),
    }
    if track:
        result["track"] = track
    if cp_tracks:
        result["cp_tracks"] = cp_tracks
    return result


def validate(cues, label: str = "Stage FX") -> list:
    if cues is None:
        return []
    if not isinstance(cues, (list, tuple)):
        raise ValueError(f"{label} must be a list")
    if len(cues) > MAX_FX_CUES:
        raise ValueError(f"{label} holds at most {MAX_FX_CUES} effects")
    result = [validate_cue(cue, f"{label} cue {index}") for index, cue in enumerate(cues)]
    ids = [cue["id"] for cue in result]
    if len(set(ids)) != len(ids):
        raise ValueError(f"{label} holds two cues with one id")
    total_tracks = sum(len(cue.get("cp_tracks", {})) for cue in result)
    if total_tracks > MAX_CP_TRACKS:
        raise ValueError(f"{label} holds at most {MAX_CP_TRACKS} CP tracks")
    total_keys = sum(
        len(track["keys"])
        for cue in result
        for track in cue.get("cp_tracks", {}).values()
    )
    if total_keys > MAX_CP_KEYS:
        raise ValueError(f"{label} holds at most {MAX_CP_KEYS} CP keys")
    return result


def evaluate_cp_track(track: dict, local_t: float) -> list[float] | None:
    if isinstance(local_t, bool) or not isinstance(local_t, (int, float)) or not math.isfinite(local_t):
        return None
    keys = track.get("keys") or ()
    n = len(keys)
    if n == 0:
        return None
    t = float(local_t)
    if t <= keys[0]["t"] or n == 1:
        return list(keys[0]["value"])
    if t >= keys[-1]["t"]:
        return list(keys[-1]["value"])
    seg = 0
    for i in range(n - 1):
        if keys[i]["t"] <= t <= keys[i + 1]["t"]:
            seg = i
            break
    t1 = keys[seg]["t"]
    t2 = keys[seg + 1]["t"]
    span = t2 - t1
    u = 0.0 if span <= 0.0 else max(0.0, min(1.0, (t - t1) / span))
    p1 = keys[seg]["value"]
    p2 = keys[seg + 1]["value"]
    if track.get("interp", "linear") == "cubic":
        p0 = keys[max(0, seg - 1)]["value"]
        p3 = keys[min(n - 1, seg + 2)]["value"]
        u2 = u * u
        u3 = u2 * u
        return [
            0.5 * ((2.0 * p1[a])
                   + (-p0[a] + p2[a]) * u
                   + (2.0 * p0[a] - 5.0 * p1[a] + 4.0 * p2[a] - p3[a]) * u2
                   + (-p0[a] + 3.0 * p1[a] - 3.0 * p2[a] + p3[a]) * u3)
            for a in range(3)
        ]
    return [p1[a] + (p2[a] - p1[a]) * u for a in range(3)]


def cue_end(cue) -> float:
    return float(cue["start_s"]) + float(cue["duration_s"])


def content_end(cues) -> float:
    return max((cue_end(cue) for cue in cues or ()), default=0.0)


def live(cue, t) -> bool:
    return math.isfinite(t) and cue["start_s"] <= t < cue_end(cue)


def active(cues, t) -> list[int]:
    return [index for index, cue in enumerate(cues or ()) if live(cue, t)]


_ID_LANE: tuple[int, int] | None = None


def set_id_lane(lane: int | None, modulus: int = 64) -> None:
    global _ID_LANE
    if lane is None:
        _ID_LANE = None
        return
    if isinstance(modulus, bool) or not isinstance(modulus, int) or not 2 <= modulus <= 4096:
        raise ValueError("cue id lane modulus must be 2..4096")
    _ID_LANE = (int(lane) % modulus, modulus)


def next_id(cues) -> int:
    used = {cue["id"] for cue in cues or ()}
    candidate = max(used, default=0) + 1
    step = 1
    if _ID_LANE is not None:
        lane, step = _ID_LANE
        candidate += (lane - candidate) % step
        if candidate < 1:
            candidate += step
    if candidate > 0xFFFFFFFF:
        candidate = 1 if _ID_LANE is None else (_ID_LANE[0] or _ID_LANE[1])
    while candidate in used:
        candidate += step
    return candidate


def add_cue(cues, path, *, start_s=0.0, duration_s=DURATION_DEFAULT, uid=0, anchor="origin",
            position=(0.0, 0.0, 0.0), angles=(0.0, 0.0, 0.0), scale=1.0, cp1_radius=0.0,
            name=None) -> tuple[list, int]:
    result = copy.deepcopy(validate(cues))
    if len(result) >= MAX_FX_CUES:
        raise ValueError(f"The timeline holds at most {MAX_FX_CUES} effects")
    cue = {"id": next_id(result), "path": path, "start_s": start_s, "duration_s": duration_s,
           "uid": uid, "anchor": anchor, "position": list(position), "angles": list(angles),
           "scale": scale, "cp1_radius": cp1_radius}
    if name:
        cue["name"] = name
    result.append(cue)
    return validate(result), len(result) - 1


def paste_cues(cues, items, offset) -> list:
    """``cues`` with copies of ``items`` (cues) shifted by ``offset`` seconds,
    each under a new id, keeping their target, look and FX track."""
    result = copy.deepcopy(validate(cues))
    for item in items:
        if len(result) >= MAX_FX_CUES:
            raise ValueError(f"The timeline holds at most {MAX_FX_CUES} effects")
        cue = copy.deepcopy(validate_cue(item))
        cue["id"] = next_id(result)
        cue["start_s"] = round(min(START_RANGE[1], max(START_RANGE[0],
                                                       float(cue["start_s"]) + offset)), 4) + 0.0
        result.append(cue)
    return validate(result)


def stack_cues(cues, items) -> list | None:
    result = copy.deepcopy(validate(cues))
    copies = [copy.deepcopy(validate_cue(item)) for item in items]
    used: dict[int, int] = {}
    for cue in result:
        uid = int(cue.get("uid", 0))
        used[uid] = max(used.get(uid, -1), int(cue.get("track", 0)))
    moved: dict[tuple[int, int], int] = {}
    for cue in copies:
        uid = int(cue.get("uid", 0))
        source = int(cue.get("track", 0))
        if (uid, source) not in moved:
            moved[(uid, source)] = -1
    for uid in sorted({uid for uid, _source in moved}):
        top = used.get(uid, -1)
        for key in sorted(k for k in moved if k[0] == uid):
            top += 1
            if top > TRACK_MAX:
                return None
            moved[key] = top
    for cue in copies:
        if len(result) >= MAX_FX_CUES:
            raise ValueError(f"The timeline holds at most {MAX_FX_CUES} effects")
        cue["id"] = next_id(result)
        track = moved[(int(cue.get("uid", 0)), int(cue.get("track", 0)))]
        cue.pop("track", None)
        if track:
            cue["track"] = track
        result.append(cue)
    return validate(result)


def _at(result, index):
    if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(result):
        raise ValueError("Choose an effect on the timeline first")
    return result[index]


def update_cue(cues, index, **changes) -> list:
    result = copy.deepcopy(validate(cues))
    cue = _at(result, index)
    unknown = set(changes) - set(_FIELDS) - {"id"}
    if unknown or "id" in changes:
        raise ValueError("Only an effect's timing, target and look change")
    cue.update(changes)
    return validate(result)


def place_cue(cues, index, which, values=(0.0, 0.0, 0.0)) -> list:
    """Cue ``index`` with a new anchor-local offset (``PLACE_OFFSET``; a world
    cue's world point), new angles (``PLACE_ANGLES``) or both reset
    (``PLACE_RESET``: a world cue keeps its point and resets its angles)."""
    result = copy.deepcopy(validate(cues))
    cue = _at(result, index)
    if which == PLACE_OFFSET:
        return update_cue(result, index, position=list(values))
    if which == PLACE_ANGLES:
        return update_cue(result, index, angles=list(values))
    if which == PLACE_RESET:
        changes = {"angles": [0.0, 0.0, 0.0]}
        if cue["uid"]:
            changes["position"] = [0.0, 0.0, 0.0]
        return update_cue(result, index, **changes)
    raise ValueError("Choose an offset, angles or a reset")


def delete_cue(cues, index) -> list:
    result = copy.deepcopy(validate(cues))
    _at(result, index)
    del result[index]
    return validate(result)


def set_cp_key(cues, index, cp_index, t, value, *, interp=None, target_uid=None,
               target_anchor=None, tolerance=1e-3) -> list:
    result = copy.deepcopy(validate(cues))
    cue = _at(result, index)
    cp = _integer(cp_index, 0, CP_COUNT - 1, "CP index")
    key = validate_cp_key({"t": t, "value": value}, f"CP{cp} key")
    tracks = copy.deepcopy(cue.get("cp_tracks", {}))
    existing = tracks.get(str(cp), {"interp": "linear", "target_uid": 0,
                                    "target_anchor": "origin", "keys": []})
    if interp is not None:
        existing["interp"] = interp
    if target_uid is not None:
        existing["target_uid"] = target_uid
        if not target_uid:
            existing["target_anchor"] = "origin"
    if target_anchor is not None and existing["target_uid"]:
        existing["target_anchor"] = target_anchor
    keys = [k for k in existing["keys"] if abs(k["t"] - key["t"]) > tolerance]
    keys.append(key)
    existing["keys"] = keys
    tracks[str(cp)] = existing
    cue["cp_tracks"] = tracks
    return validate(result)


def delete_cp_key(cues, index, cp_index, t, *, tolerance=1e-3) -> list:
    result = copy.deepcopy(validate(cues))
    cue = _at(result, index)
    cp = _integer(cp_index, 0, CP_COUNT - 1, "CP index")
    t = _ranged(t, *CP_TIME_RANGE, "CP key time")
    tracks = copy.deepcopy(cue.get("cp_tracks", {}))
    existing = tracks.get(str(cp))
    if not existing:
        return result
    existing["keys"] = [k for k in existing["keys"] if abs(k["t"] - t) > tolerance]
    if existing["keys"] or existing["target_uid"]:
        tracks[str(cp)] = existing
    else:
        tracks.pop(str(cp), None)
    if tracks:
        cue["cp_tracks"] = tracks
    else:
        cue.pop("cp_tracks", None)
    return validate(result)


def set_cp_track(cues, index, cp_index, *, interp=None, target_uid=None,
                 target_anchor=None, keys=None) -> list:
    result = copy.deepcopy(validate(cues))
    cue = _at(result, index)
    cp = _integer(cp_index, 0, CP_COUNT - 1, "CP index")
    tracks = copy.deepcopy(cue.get("cp_tracks", {}))
    existing = tracks.get(str(cp), {"interp": "linear", "target_uid": 0,
                                    "target_anchor": "origin", "keys": []})
    if interp is not None:
        existing["interp"] = interp
    if target_uid is not None:
        existing["target_uid"] = target_uid
        if not target_uid:
            existing["target_anchor"] = "origin"
    if target_anchor is not None and existing["target_uid"]:
        existing["target_anchor"] = target_anchor
    if keys is not None:
        existing["keys"] = list(keys)
    tracks[str(cp)] = existing
    cue["cp_tracks"] = tracks
    return validate(result)


def clear_cp_track(cues, index, cp_index) -> list:
    result = copy.deepcopy(validate(cues))
    cue = _at(result, index)
    cp = _integer(cp_index, 0, CP_COUNT - 1, "CP index")
    tracks = copy.deepcopy(cue.get("cp_tracks", {}))
    tracks.pop(str(cp), None)
    if tracks:
        cue["cp_tracks"] = tracks
    else:
        cue.pop("cp_tracks", None)
    return validate(result)


def prune(cues, uids, *, characters=None) -> list:
    uids = set(uids or ())
    char_uids = None if characters is None else set(characters)
    kept = []
    for cue in validate(cues):
        if cue["uid"] != 0 and cue["uid"] not in uids:
            continue
        if char_uids is not None and cue["uid"] != 0 and cue["uid"] not in char_uids \
                and cue["anchor"] != "origin":
            cue = copy.deepcopy(cue)
            cue["anchor"] = "origin"
        if "cp_tracks" in cue:
            cue = copy.deepcopy(cue)
            cleaned = {}
            for cp_key, track in cue["cp_tracks"].items():
                tuid = track["target_uid"]
                if tuid != 0 and tuid not in uids:
                    track["target_uid"] = 0
                    track["target_anchor"] = "origin"
                elif char_uids is not None and tuid != 0 and tuid not in char_uids \
                        and track["target_anchor"] != "origin":
                    track["target_anchor"] = "origin"
                if track["target_uid"] or track["keys"]:
                    cleaned[cp_key] = track
            if cleaned:
                cue["cp_tracks"] = cleaned
            else:
                cue.pop("cp_tracks", None)
        kept.append(cue)
    return validate(kept)


def retime(cues, factor) -> list:
    factor = _finite(factor, "Retime factor")
    if factor <= 0:
        raise ValueError("Retime factor must be positive")
    result = copy.deepcopy(validate(cues))
    for cue in result:
        cue["start_s"] = round(cue["start_s"] * factor, 4) + 0.0
        cue["duration_s"] = round(cue["duration_s"] * factor, 4) + 0.0
        for name, (low, high) in (("start_s", START_RANGE), ("duration_s", DURATION_RANGE)):
            if not low <= cue[name] <= high:
                raise ValueError(f"Retiming would put an effect's {name[:-2]} at "
                                 f"{cue[name]:g} s, outside {low:g} .. {high:g} s.")
        for track in cue.get("cp_tracks", {}).values():
            for key in track["keys"]:
                key["t"] = round(key["t"] * factor, 4) + 0.0
                if not CP_TIME_RANGE[0] <= key["t"] <= CP_TIME_RANGE[1]:
                    raise ValueError(
                        f"Retiming would put a CP key at {key['t']:g} s, "
                        f"outside {CP_TIME_RANGE[0]:g} .. {CP_TIME_RANGE[1]:g} s.")
    return validate(result)


def _whole(value, low, high):
    return math.isfinite(value) and value == int(value) and low <= value <= high


def valid_action(kind, value, pose) -> bool:
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not isinstance(pose, (list, tuple)) or len(pose) < 7:
        return False
    values = []
    for item in pose[:7]:
        if isinstance(item, bool) or not isinstance(item, (int, float)) \
                or not math.isfinite(item):
            return False
        values.append(float(item))
    value = float(value)
    if kind == 0:
        if not _whole(value, 0, 0xFFFFFFFF):
            return False
        uid, anchor, start, length, *offset = values
        limit = OFFSET_LIMIT if uid else POSITION_LIMIT
        return (_whole(uid, 0, 0xFFFFFFFF) and _whole(anchor, 0, len(ANCHORS) - 1)
                and START_RANGE[0] <= start <= START_RANGE[1]
                and DURATION_RANGE[0] <= length <= DURATION_RANGE[1]
                and all(abs(v) <= limit for v in offset))
    if kind == 1:
        if not _whole(value, 0, MAX_FX_CUES - 1):
            return False
        op = values[0]
        if op == EDIT_MOVE:
            return (START_RANGE[0] <= values[1] <= START_RANGE[1]
                    and DURATION_RANGE[0] <= values[2] <= DURATION_RANGE[1]
                    and not any(values[3:]))
        if op == EDIT_DELETE:
            return not any(values[1:])
        if op == EDIT_RETARGET:
            return (_whole(values[1], 0, 0xFFFFFFFF)
                    and _whole(values[2], 0, len(ANCHORS) - 1)
                    and SCALE_RANGE[0] <= values[3] <= SCALE_RANGE[1]
                    and CP1_RANGE[0] <= values[4] <= CP1_RANGE[1]
                    and _whole(values[5], 0, TRACK_MAX)
                    and not values[6])
        if op == EDIT_PLACE:
            which = values[4]
            if not _whole(which, 0, PLACE_RESET) or values[5] or values[6] not in (0.0, 1.0):
                return False
            if which == PLACE_RESET:
                return not any(values[1:4])
            limit = ANGLE_LIMIT if which == PLACE_ANGLES else POSITION_LIMIT
            return all(abs(v) <= limit for v in values[1:4])
        if op == EDIT_CLIP_FX:
            return value == 0 and _whole(values[1], 0, CLIP_STRIP_MAX - 1) \
                and not any(values[2:])
        if op == EDIT_MUZZLE:
            first = ANCHORS.index(MUZZLE_ANCHORS[0])
            return (value == 0 and _whole(values[1], 1, 0xFFFFFFFF)
                    and START_RANGE[0] <= values[2] <= START_RANGE[1]
                    and _whole(values[3], first, first + len(MUZZLE_ANCHORS) - 1)
                    and DURATION_RANGE[0] <= values[4] <= DURATION_RANGE[1]
                    and not any(values[5:]))
        if op == EDIT_CP_KEY:
            return (_whole(values[1], 0, CP_COUNT - 1)
                    and CP_TIME_RANGE[0] <= values[2] <= CP_TIME_RANGE[1]
                    and all(abs(v) <= CP_VALUE_LIMIT for v in values[3:6])
                    and _whole(values[6], 0, len(CP_INTERP_MODES) - 1))
        if op == EDIT_CP_TRACK:
            if not _whole(values[1], 0, CP_COUNT - 1):
                return False
            subop = values[2]
            if subop == CP_TRACK_SET:
                return (_whole(values[3], 0, len(CP_INTERP_MODES) - 1)
                        and _whole(values[4], 0, 0xFFFFFFFF)
                        and _whole(values[5], 0, len(ANCHORS) - 1)
                        and (values[4] != 0 or values[5] == 0)
                        and not values[6])
            if subop == CP_TRACK_DELETE_KEY:
                return (CP_TIME_RANGE[0] <= values[3] <= CP_TIME_RANGE[1]
                        and not any(values[4:]))
            if subop == CP_TRACK_CLEAR:
                return not any(values[3:])
            return False
    return False


# -- DLYFX001 -------------------------------------------------------------------

def pack(sequence, cues) -> bytes:
    """The DLYFX001 block (``BLOCK_BYTES`` = 7,704 bytes) carrying cues ``0..31``."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) \
            or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    cues = validate(cues)
    base_cues = cues[:WIRE_BASE_CUES]
    data = bytearray(BLOCK_BYTES)
    HEADER.pack_into(data, 0, MAGIC, sequence, ABI, 0, len(base_cues))
    for index, cue in enumerate(base_cues):
        cflags = (int(cue.get("track", 0)) & 0x7) << CUE_TRACK_SHIFT
        CUE.pack_into(data, HEADER.size + index * CUE.size, cue["id"], cue["uid"],
                      ANCHORS.index(cue["anchor"]), cflags, cue["start_s"], cue["duration_s"],
                      *cue["position"], *cue["angles"], cue["scale"], cue["cp1_radius"],
                      cue["path"].encode("ascii"))
    return bytes(data)


def unpack(data) -> dict | None:
    """Parse a DLYFX001 block back into ``{"sequence", "cues"}`` (``None`` for
    an unpublished, all-zero block). Names come back from the paths."""
    if len(data) != BLOCK_BYTES:
        raise ValueError("Stage FX block returned the wrong size")
    if not any(data):
        return None
    magic, sequence, abi, flags, count = HEADER.unpack_from(data)
    if magic != MAGIC or abi != ABI or flags or count > WIRE_BASE_CUES or sequence & 1:
        raise ValueError("Stage FX block does not match this build")
    cues = []
    for index in range(count):
        values = CUE.unpack_from(data, HEADER.size + index * CUE.size)
        identity, uid, anchor, cflags = values[:4]
        start, length = values[4:6]
        raw = values[-1]
        if (cflags & ~CUE_TRACK_MASK) or anchor >= len(ANCHORS) or (uid == 0 and anchor != 0) \
                or b"\0" not in raw:
            raise ValueError("Stage FX cue is out of range")
        track = (cflags & CUE_TRACK_MASK) >> CUE_TRACK_SHIFT
        path = raw.split(b"\0", 1)[0].decode("ascii", "replace")
        item = {"id": identity, "path": path, "start_s": round(start, 4),
                "duration_s": round(length, 4), "uid": uid, "anchor": ANCHORS[anchor],
                "position": [round(v, 4) for v in values[6:9]],
                "angles": [round(v, 4) for v in values[9:12]],
                "scale": round(values[12], 4), "cp1_radius": round(values[13], 4)}
        if track:
            item["track"] = track
        cues.append(item)
    return {"sequence": sequence, "cues": validate(cues)}


# -- DLYFX003 (extended cue overflow block, cues 32..95) ------------------------

def pack_ext(cues_or_seq, sequence_or_cues=0, *, sequence=None) -> bytes:
    """The additive DLYFX003 overflow block (``EXT_BLOCK_BYTES`` = 15,384 bytes)
    carrying cues ``32..95`` at ``EXT_OFFSET`` (2,383,872).

    Accepts ``pack_ext(cues, sequence=seq)`` (or ``pack_ext(seq, cues)`` to
    mirror ``pack``/``pack_cp``).
    """
    if isinstance(cues_or_seq, int) and not isinstance(cues_or_seq, bool):
        seq = cues_or_seq if sequence is None else sequence
        cues = sequence_or_cues
    else:
        cues = cues_or_seq
        seq = sequence_or_cues if sequence is None else sequence
    if isinstance(seq, bool) or not isinstance(seq, int) or not 0 <= seq <= 0xFFFFFFFF:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    validated = validate(cues)
    overflow = validated[WIRE_BASE_CUES:WIRE_BASE_CUES + EXT_MAX_CUES]
    data = bytearray(EXT_BLOCK_BYTES)
    HEADER.pack_into(data, 0, EXT_MAGIC, seq, EXT_ABI, 0, len(overflow))
    for index, cue in enumerate(overflow):
        cflags = (int(cue.get("track", 0)) & 0x7) << CUE_TRACK_SHIFT
        CUE.pack_into(data, HEADER.size + index * CUE.size, cue["id"], cue["uid"],
                      ANCHORS.index(cue["anchor"]), cflags, cue["start_s"], cue["duration_s"],
                      *cue["position"], *cue["angles"], cue["scale"], cue["cp1_radius"],
                      cue["path"].encode("ascii"))
    return bytes(data)


def unpack_ext(data) -> dict | None:
    """Parse a DLYFX003 overflow block back into ``{"sequence", "cues"}``
    (``None`` for an unpublished, all-zero block)."""
    if len(data) != EXT_BLOCK_BYTES:
        raise ValueError("Stage FX ext block returned the wrong size")
    if not any(data):
        return None
    magic, sequence, abi, flags, count = HEADER.unpack_from(data)
    if magic != EXT_MAGIC or abi != EXT_ABI or flags or count > EXT_MAX_CUES or sequence & 1:
        raise ValueError("Stage FX ext block does not match this build")
    cues = []
    for index in range(count):
        values = CUE.unpack_from(data, HEADER.size + index * CUE.size)
        identity, uid, anchor, cflags = values[:4]
        start, length = values[4:6]
        raw = values[-1]
        if (cflags & ~CUE_TRACK_MASK) or anchor >= len(ANCHORS) or (uid == 0 and anchor != 0) \
                or b"\0" not in raw:
            raise ValueError("Stage FX ext cue is out of range")
        track = (cflags & CUE_TRACK_MASK) >> CUE_TRACK_SHIFT
        path = raw.split(b"\0", 1)[0].decode("ascii", "replace")
        item = {"id": identity, "path": path, "start_s": round(start, 4),
                "duration_s": round(length, 4), "uid": uid, "anchor": ANCHORS[anchor],
                "position": [round(v, 4) for v in values[6:9]],
                "angles": [round(v, 4) for v in values[9:12]],
                "scale": round(values[12], 4), "cp1_radius": round(values[13], 4)}
        if track:
            item["track"] = track
        cues.append(item)
    return {"sequence": sequence, "cues": validate(cues)}


# -- DLYFX002 (multi-CP animation tracks) --------------------------------------

def pack_cp(sequence, cues) -> bytes:
    """The additive DLYFX002 block (``CP_BLOCK_BYTES`` = 12,320 bytes) carrying
    CP0-CP3 keyframe curves and optional target-object bindings for ``cues``."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) \
            or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    cues = validate(cues)
    tracks = []
    keys = []
    for cue in cues:
        cp_tracks = cue.get("cp_tracks")
        if not cp_tracks:
            continue
        for cp_str, track in cp_tracks.items():
            cp = int(cp_str)
            first_key = len(keys)
            track_keys = track["keys"]
            keys.extend(track_keys)
            tracks.append((
                cue["id"],
                cp,
                CP_INTERP_MODES.index(track["interp"]),
                track["target_uid"],
                ANCHORS.index(track["target_anchor"]),
                first_key,
                len(track_keys),
                0,
            ))
    if len(tracks) > MAX_CP_TRACKS or len(keys) > MAX_CP_KEYS:
        raise ValueError("Stage FX CP tracks exceed wire capacity")
    data = bytearray(CP_BLOCK_BYTES)
    CP_HEADER.pack_into(data, 0, CP_MAGIC, sequence, CP_ABI, 0, len(tracks), len(keys), 0)
    track_base = CP_HEADER.size
    for index, row in enumerate(tracks):
        CP_TRACK.pack_into(data, track_base + index * CP_TRACK.size, *row)
    key_base = track_base + MAX_CP_TRACKS * CP_TRACK.size
    for index, key in enumerate(keys):
        CP_KEY.pack_into(data, key_base + index * CP_KEY.size, key["t"], *key["value"])
    return bytes(data)


def unpack_cp(data) -> dict | None:
    """Parse a DLYFX002 block back into ``{"sequence", "tracks"}`` (``None`` for
    an unpublished, all-zero block). ``tracks`` maps ``(cue_id, cp_index)`` to
    a validated CP track dict."""
    if len(data) != CP_BLOCK_BYTES:
        raise ValueError("Stage FX CP block returned the wrong size")
    if not any(data):
        return None
    magic, sequence, abi, flags, track_count, key_count, reserved = CP_HEADER.unpack_from(data)
    if (magic != CP_MAGIC or abi != CP_ABI or flags or reserved or sequence & 1
            or track_count > MAX_CP_TRACKS or key_count > MAX_CP_KEYS):
        raise ValueError("Stage FX CP block does not match this build")
    track_base = CP_HEADER.size
    key_base = track_base + MAX_CP_TRACKS * CP_TRACK.size
    all_keys = []
    for index in range(key_count):
        t, x, y, z = CP_KEY.unpack_from(data, key_base + index * CP_KEY.size)
        if not (math.isfinite(t) and math.isfinite(x) and math.isfinite(y) and math.isfinite(z)):
            raise ValueError("Stage FX CP key is non-finite")
        all_keys.append({"t": round(t, 4) + 0.0,
                         "value": [round(x, 4) + 0.0, round(y, 4) + 0.0, round(z, 4) + 0.0]})
    tracks: dict[tuple[int, int], dict] = {}
    for index in range(track_count):
        (cue_id, cp, interp_idx, target_uid, target_anchor_idx,
         first_key, count, tflags) = CP_TRACK.unpack_from(data, track_base + index * CP_TRACK.size)
        if (cue_id == 0 or cp >= CP_COUNT or interp_idx >= len(CP_INTERP_MODES)
                or target_anchor_idx >= len(ANCHORS) or (target_uid == 0 and target_anchor_idx != 0)
                or tflags != 0 or first_key + count > key_count
                or (target_uid == 0 and count == 0) or (cue_id, cp) in tracks):
            raise ValueError("Stage FX CP track is out of range")
        track_keys = all_keys[first_key:first_key + count]
        for k_i in range(1, len(track_keys)):
            if track_keys[k_i]["t"] <= track_keys[k_i - 1]["t"] + CP_KEY_SAME_TIME:
                raise ValueError("Stage FX CP track keys are not strictly increasing")
        tracks[(cue_id, cp)] = validate_cp_track({
            "interp": CP_INTERP_MODES[interp_idx],
            "target_uid": target_uid,
            "target_anchor": ANCHORS[target_anchor_idx],
            "keys": track_keys,
        })
    return {"sequence": sequence, "tracks": tracks}


__all__ = [
    "ABI", "ADD_SENTINEL", "ANCHORS", "ANCHOR_LABELS", "BLOCK_BYTES", "CLIP_STRIP_MAX",
    "CP1_RANGE", "CP_ABI", "CP_BLOCK_BYTES", "CP_COUNT", "CP_INTERP_LABELS", "CP_INTERP_MODES",
    "CP_KEY_SAME_TIME", "CP_MAGIC", "CP_OFFSET", "CP_PAGE_BYTES", "CP_TIME_RANGE",
    "CP_TRACK_CLEAR", "CP_TRACK_DELETE_KEY", "CP_TRACK_SET", "CP_VALUE_LIMIT",
    "DURATION_DEFAULT", "DURATION_RANGE", "EDIT_CLIP_FX", "EDIT_CP_KEY", "EDIT_CP_TRACK",
    "EDIT_DELETE", "EDIT_MOVE", "EDIT_MUZZLE", "EDIT_PLACE", "EDIT_RETARGET",
    "EXT_ABI", "EXT_BLOCK_BYTES", "EXT_MAGIC", "EXT_MAX_CUES", "EXT_OFFSET", "EXT_PAGE_BYTES",
    "FX_OFFSET",
    "MAGIC", "MAX_CP_KEYS", "MAX_CP_TRACKS", "MAX_FX_CUES", "MUZZLE_ANCHORS", "MUZZLE_BURST",
    "OFFSET_LIMIT", "PAGE_OFFSET", "PLACE_ANGLES", "PLACE_OFFSET", "PLACE_RESET", "SCALE_RANGE",
    "START_RANGE", "WIRE_BASE_CUES", "active", "add_cue", "anchor_index", "clear_cp_track",
    "content_end",
    "cue_end", "delete_cp_key", "delete_cue", "display_name", "effect_path", "evaluate_cp_track",
    "live", "next_id", "pack", "pack_cp", "pack_ext", "place_cue", "prune", "retime", "set_cp_key",
    "set_cp_track", "set_id_lane", "unpack", "unpack_cp", "unpack_ext", "update_cue", "valid_action",
    "valid_path", "validate", "validate_cp_key", "validate_cp_track", "validate_cp_tracks",
    "validate_cue",
]
