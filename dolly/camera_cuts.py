"""Multi-camera cut switcher: camera and cut-strip edits and the DLYCUT01 block.

A shot may hold up to eight named cameras (``Cam A`` .. ``Cam H``, ids
0..7). Cam A is the shot's primary camera; the camera being edited keeps its
keys in ``Project.keyframes`` (see :class:`dolly.path.ShotCamera`), so every
camera tool (K capture, Replace, Delete, the Camera lane's diamonds and the
path guides) works on it. Cut strips on the Anim dock's Camera lane decide
which camera playback, Camera preview and video export show; the cut is
instant (:func:`dolly.native_path.compile_master`).

Every helper returns a new :class:`~dolly.path.Project` (the editor keeps
the previous one for Undo) and leaves its input untouched.

``pack`` writes the seqlocked DLYCUT01 block into the unused gap of the Anim
page between DLYANM01 (ends at 56,624) and DLYFX001 (57,344), so the shared
mapping does not grow::

    header  8s magic, I sequence, I abi, I active camera, I camera mask
            (bit n: camera n exists), I cut count, I flags (0)
    keys    8I key count per camera id
    names   8 x 24s UTF-8 camera names (NUL padded)
    cuts    32 x (I camera id, f start s, f length s)

Editor actions (``editor_wire.CAMERA_CUT_ACTIONS``): 195
``scene_anim_camera`` (``value`` = camera id, ``pose[0]`` = op: 0 edit this
camera, 1 add a new camera and edit it, 2 delete this camera, 3 rename it to
the name ``encode_name`` packs into ``pose[1..6]``) and 196
``scene_anim_cut`` (``pose[0]`` = op: 0 add a cut of camera ``value`` at
``pose[1]`` for ``pose[2]`` s; 1 move / trim cut ``value`` to ``pose[1]``,
``pose[2]``, ``pose[6]`` = 1 merges a drag; 2 switch cut ``value`` to camera
``pose[1]``; 3 split cut ``value`` at ``pose[1]``, ``pose[2]`` = 1 + the camera
of the second half or 0 to keep it; 4 delete cut ``value``; 5 blend cut
``value`` in over ``pose[1]`` s with ease id ``pose[2]`` (``BLEND_EASES``),
``pose[6]`` = 1 merges a drag).
"""
from __future__ import annotations

import math
import struct
from dataclasses import replace

from .path import (BLEND_EASES, BLEND_MAX, CAMERA_NAME_BYTES, CUT_MIN, CUT_TIME_LIMIT,
                   MAX_CAMERA_CUTS, MAX_CAMERAS, CameraCut, Project, ShotCamera,
                   default_camera_name, validate_camera_name)

MAGIC = b"DLYCUT01"
ABI = 1
PAGE_OFFSET = 56640
# object_wire.SCENE_ANIM_OFFSET (2 MiB + 106,496) + PAGE_OFFSET.
CUTS_OFFSET = 2203648 + PAGE_OFFSET
HEADER = struct.Struct("<8s6I")
KEYS = struct.Struct(f"<{MAX_CAMERAS}I")
NAME = struct.Struct(f"<{CAMERA_NAME_BYTES}s")
CUT = struct.Struct("<I2f")
NAMES_OFFSET = HEADER.size + KEYS.size
CUTS_OFFSET_IN_BLOCK = NAMES_OFFSET + MAX_CAMERAS * NAME.size
BLOCK_BYTES = CUTS_OFFSET_IN_BLOCK + MAX_CAMERA_CUTS * CUT.size
assert HEADER.size == 32 and CUT.size == 12 and BLOCK_BYTES == 640
# DLYANM01 ends at 56,624; DLYFX001 starts at 57,344.
assert 56624 <= PAGE_OFFSET and PAGE_OFFSET + BLOCK_BYTES <= 57344

CAMERA_SELECT, CAMERA_ADD, CAMERA_DELETE, CAMERA_RENAME = 0, 1, 2, 3
CUT_ADD, CUT_EDIT, CUT_SWITCH, CUT_SPLIT, CUT_DELETE, CUT_BLEND = 0, 1, 2, 3, 4, 5
CAMERA_OPS = 4
# A rename's name rides in pose[1..6]: at most NAME_MAX_BYTES UTF-8 bytes,
# zero padded to 24 and read as six little-endian uint32 words (exact doubles).
NAME_WORDS = 6
NAME_MAX_BYTES = CAMERA_NAME_BYTES - 1
CUT_OPS = 6


def _round(value: float) -> float:
    """A cut time in shot seconds, rounded to 0.1 ms like the Anim timeline."""
    return round(float(value), 4) + 0.0


def _number(value, label):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def _known(project: Project, cam_id) -> int:
    if (isinstance(cam_id, bool) or not isinstance(cam_id, int)
            or cam_id not in project.camera_ids()):
        raise ValueError("Choose a camera of this shot")
    return cam_id


def _cameras(project: Project) -> list[ShotCamera]:
    """The explicit camera list (Cam A listed when the shot had none)."""
    return [replace(camera, keyframes=list(camera.keyframes)) for camera in project.cameras] or [
        ShotCamera(0, default_camera_name(0))]


def _normalized(project: Project) -> Project:
    """Drop the camera list again once only an unrenamed Cam A remains with no cuts,
    so the shot saves byte-identically to a single-camera shot."""
    if (len(project.cameras) == 1 and not project.camera_cuts
            and project.cameras[0].name == default_camera_name(0)
            and project.active_camera_id == 0):
        project = replace(project, cameras=[])
    project.validate()
    return project


# -- cameras ----------------------------------------------------------------------

def select_camera(project: Project, cam_id: int) -> Project:
    """Edit ``cam_id``: its keys become ``keyframes``."""
    return _normalized(project.with_active_camera(_known(project, cam_id)))


def add_camera(project: Project, name: str | None = None) -> tuple[Project, int]:
    """Add the next free camera id (``Cam B`` ...) and edit it."""
    cameras = _cameras(project)
    if len(cameras) >= MAX_CAMERAS:
        raise ValueError(f"A shot holds at most {MAX_CAMERAS} cameras")
    used = {camera.id for camera in cameras}
    cam_id = next(i for i in range(MAX_CAMERAS) if i not in used)
    name = validate_camera_name(name if name is not None else default_camera_name(cam_id))
    cameras = sorted([*cameras, ShotCamera(cam_id, name)], key=lambda camera: camera.id)
    candidate = replace(project, cameras=cameras)
    return _normalized(candidate.with_active_camera(cam_id)), cam_id


def rename_camera(project: Project, cam_id: int, name: str) -> Project:
    _known(project, cam_id)
    name = validate_camera_name(name)
    cameras = [replace(camera, name=name) if camera.id == cam_id else camera
               for camera in _cameras(project)]
    return _normalized(replace(project, cameras=cameras))


def delete_camera(project: Project, cam_id: int) -> Project:
    """Delete a non-primary camera, its keys and every cut strip it owns."""
    _known(project, cam_id)
    if cam_id == 0:
        raise ValueError("Cam A is the shot's primary camera and cannot be deleted")
    if project.active_camera_id == cam_id:
        project = project.with_active_camera(0)
    cameras = [camera for camera in _cameras(project) if camera.id != cam_id]
    cuts = [cut for cut in project.camera_cuts if cut.cam_id != cam_id]
    return _normalized(replace(project, cameras=cameras, camera_cuts=cuts))


# -- cut strips -------------------------------------------------------------------

def _free_span(cuts: list[CameraCut], start: float, skip: int = -1) -> tuple[float, float]:
    """The free gap around ``start`` (other strips than ``skip``)."""
    low, high = 0.0, CUT_TIME_LIMIT
    for index, cut in enumerate(cuts):
        if index == skip:
            continue
        if cut.end_s <= start + 1e-9:
            low = max(low, cut.end_s)
        elif cut.start_s >= start - 1e-9:
            high = min(high, cut.start_s)
        else:
            raise ValueError("Another cut strip already covers that time")
    return low, high


def _sorted(cuts: list[CameraCut]) -> list[CameraCut]:
    return sorted(cuts, key=lambda cut: cut.start_s)


def _blend(blend_s: float, ease: str, length: float) -> tuple[float, str]:
    """A blend clamped to ``[0, min(BLEND_MAX, length)]``; 0 resets the ease."""
    blend = _round(min(max(0.0, _number(blend_s, "Cut blend")), BLEND_MAX, length))
    if ease not in BLEND_EASES:
        raise ValueError("Choose a blend ease: " + ", ".join(BLEND_EASES))
    return (blend, ease) if blend > 0 else (0.0, "smooth")


def add_cut(project: Project, cam_id: int, start_s: float,
            duration_s: float, blend_s: float = 0.0,
            blend_ease: str = "smooth") -> tuple[Project, int]:
    """Add a cut strip of ``cam_id``; it is shortened to the free gap it starts in."""
    _known(project, cam_id)
    if len(project.camera_cuts) >= MAX_CAMERA_CUTS:
        raise ValueError(f"A shot holds at most {MAX_CAMERA_CUTS} cut strips")
    start = _round(max(0.0, _number(start_s, "Cut start")))
    length = _number(duration_s, "Cut length")
    low, high = _free_span(project.camera_cuts, start)
    length = _round(min(length, high - start))
    if length < CUT_MIN - 1e-9:
        raise ValueError("There is no room for a cut strip there")
    cut = CameraCut(cam_id, start, length, *_blend(blend_s, blend_ease, length))
    cuts = _sorted([*project.camera_cuts, cut])
    candidate = replace(project, cameras=_cameras(project), camera_cuts=cuts)
    return _normalized(candidate), cuts.index(cut)


def paste_cuts(project: Project, cuts, offset: float) -> Project:
    """``project`` with copies of cut strips ``cuts`` shifted by ``offset``
    seconds, each shortened to the free gap it lands in (refused when one has
    no room or names a camera the shot no longer holds)."""
    for cut in cuts:
        project, _index = add_cut(project, cut.cam_id, max(0.0, cut.start_s + offset),
                                  cut.duration_s, cut.blend_s, cut.blend_ease)
    return project


def _cut(project: Project, index) -> CameraCut:
    if (isinstance(index, bool) or not isinstance(index, int)
            or not 0 <= index < len(project.camera_cuts)):
        raise ValueError("Choose a cut strip on the Camera lane first")
    return project.camera_cuts[index]


def edit_cut(project: Project, index: int, start_s: float, duration_s: float) -> Project:
    """Move / trim cut ``index``; it stays clear of its neighbours."""
    cut = _cut(project, index)
    start = _round(max(0.0, _number(start_s, "Cut start")))
    length = _round(_number(duration_s, "Cut length"))
    previous_end = project.camera_cuts[index - 1].end_s if index > 0 else 0.0
    next_start = (project.camera_cuts[index + 1].start_s
                  if index + 1 < len(project.camera_cuts) else CUT_TIME_LIMIT)
    start = max(start, _round(previous_end))
    length = _round(min(length, next_start - start))
    if length < CUT_MIN - 1e-9:
        raise ValueError(f"A cut strip lasts at least {CUT_MIN:g} s")
    blend, ease = _blend(cut.blend_s, cut.blend_ease, length)
    if start == cut.start_s and length == cut.duration_s and blend == cut.blend_s:
        return project
    cuts = list(project.camera_cuts)
    cuts[index] = CameraCut(cut.cam_id, start, length, blend, ease)
    return _normalized(replace(project, camera_cuts=cuts))


def switch_cut(project: Project, index: int, cam_id: int) -> Project:
    cut = _cut(project, index)
    _known(project, cam_id)
    if cut.cam_id == cam_id:
        return project
    cuts = list(project.camera_cuts)
    cuts[index] = replace(cut, cam_id=cam_id)
    return _normalized(replace(project, camera_cuts=cuts))


def split_cut(project: Project, index: int, time_s: float,
              cam_id: int | None = None) -> tuple[Project, int]:
    """Split cut ``index`` at ``time_s``; both halves keep its camera unless
    ``cam_id`` names the camera of the second half."""
    cut = _cut(project, index)
    if cam_id is not None:
        _known(project, cam_id)
    if len(project.camera_cuts) >= MAX_CAMERA_CUTS:
        raise ValueError(f"A shot holds at most {MAX_CAMERA_CUTS} cut strips")
    at = _round(_number(time_s, "Split time"))
    if not cut.start_s + CUT_MIN - 1e-9 <= at <= cut.end_s - CUT_MIN + 1e-9:
        raise ValueError("Split a cut strip inside it, at least "
                         f"{CUT_MIN:g} s from either end")
    cuts = list(project.camera_cuts)
    first = _round(at - cut.start_s)
    cuts[index] = CameraCut(cut.cam_id, cut.start_s, first,
                            *_blend(cut.blend_s, cut.blend_ease, first))
    second = cut.cam_id if cam_id is None else cam_id
    cuts.insert(index + 1, CameraCut(second, at, _round(cut.end_s - at)))
    return _normalized(replace(project, camera_cuts=cuts)), index + 1


def set_cut_blend(project: Project, index: int, blend_s: float,
                  ease: str | None = None) -> Project:
    """Blend cut ``index`` in from the outgoing camera over ``blend_s`` seconds
    (clamped to ``[0, min(BLEND_MAX, strip length)]``; 0 is a hard cut and
    resets the ease). Returns ``project`` itself when nothing changes."""
    cut = _cut(project, index)
    blend, ease = _blend(blend_s, cut.blend_ease if ease is None else ease, cut.duration_s)
    if blend == cut.blend_s and ease == cut.blend_ease:
        return project
    cuts = list(project.camera_cuts)
    cuts[index] = replace(cut, blend_s=blend, blend_ease=ease)
    return _normalized(replace(project, camera_cuts=cuts))


def delete_cut(project: Project, index: int) -> Project:
    _cut(project, index)
    cuts = [cut for i, cut in enumerate(project.camera_cuts) if i != index]
    return _normalized(replace(project, camera_cuts=cuts))


# -- the DLYCUT01 block ------------------------------------------------------------

def pack(sequence: int, project: Project | None) -> bytes:
    """The DLYCUT01 block (``BLOCK_BYTES``) for one shot's cameras and cuts."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("Camera cut sequence must be a 32-bit integer")
    data = bytearray(BLOCK_BYTES)
    project = project if project is not None else Project()
    ids = project.camera_ids()
    mask = 0
    for cam_id in ids:
        mask |= 1 << cam_id
        struct.pack_into("<I", data, HEADER.size + 4 * cam_id, len(project.camera_keys(cam_id)))
        name = project.camera_name(cam_id).encode("utf-8")
        NAME.pack_into(data, NAMES_OFFSET + cam_id * NAME.size, name)
    for index, cut in enumerate(project.camera_cuts[:MAX_CAMERA_CUTS]):
        CUT.pack_into(data, CUTS_OFFSET_IN_BLOCK + index * CUT.size, cut.cam_id,
                      cut.start_s, cut.duration_s)
    HEADER.pack_into(data, 0, MAGIC, sequence, ABI, project.active_camera_id, mask,
                     len(project.camera_cuts), 0)
    return bytes(data)


def unpack(data: bytes) -> dict | None:
    """Decode a block for tests and diagnostics (None for an invalid block)."""
    if len(data) != BLOCK_BYTES:
        return None
    magic, sequence, abi, active, mask, count, flags = HEADER.unpack_from(data, 0)
    if (magic != MAGIC or abi != ABI or flags or sequence & 1 or count > MAX_CAMERA_CUTS
            or not mask & 1 or mask >> MAX_CAMERAS or active >= MAX_CAMERAS
            or not mask >> active & 1):
        return None
    keys = KEYS.unpack_from(data, HEADER.size)
    cameras = []
    for cam_id in range(MAX_CAMERAS):
        if mask >> cam_id & 1:
            raw = NAME.unpack_from(data, NAMES_OFFSET + cam_id * NAME.size)[0]
            cameras.append({"id": cam_id, "name": raw.split(b"\0", 1)[0].decode("utf-8"),
                            "keys": keys[cam_id]})
    cuts = []
    for index in range(count):
        cam_id, start, length = CUT.unpack_from(data, CUTS_OFFSET_IN_BLOCK + index * CUT.size)
        if cam_id >= MAX_CAMERAS or not mask >> cam_id & 1:
            return None
        cuts.append({"cam_id": cam_id, "start_s": start, "duration_s": length})
    return {"sequence": sequence, "active": active, "cameras": cameras, "cuts": cuts}


# -- editor actions (195 scene_anim_camera, 196 scene_anim_cut) --------------------

def encode_name(name: str) -> list[float]:
    """The six rename words of ``name`` (native ``camera_cuts::encode_name``)."""
    name = validate_camera_name(name)
    raw = name.encode("utf-8")
    if len(raw) > NAME_MAX_BYTES:
        raise ValueError(f"Camera names must be shorter than {CAMERA_NAME_BYTES} UTF-8 bytes")
    padded = raw.ljust(NAME_WORDS * 4, b"\0")
    return [float(word) for word in struct.unpack(f"<{NAME_WORDS}I", padded)]


def decode_name(words) -> str:
    """The name six rename words hold (native ``camera_cuts::decode_name``);
    raises on anything the native check refuses."""
    if not isinstance(words, (list, tuple)) or len(words) != NAME_WORDS:
        raise ValueError("A camera name is six words")
    values = []
    for word in words:
        if isinstance(word, bool) or not isinstance(word, (int, float)) \
                or not math.isfinite(word) or word != int(word) or not 0 <= word <= 0xFFFFFFFF:
            raise ValueError("A camera name word must be a whole 32-bit number")
        values.append(int(word))
    raw = struct.pack(f"<{NAME_WORDS}I", *values)
    text = raw.rstrip(b"\0")
    if b"\0" in text or len(text) > NAME_MAX_BYTES:
        raise ValueError("A camera name is at most 23 bytes with no NUL inside")
    try:
        name = text.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError("A camera name must be UTF-8 text") from exc
    return validate_camera_name(name)


def valid_action(kind: int, value, pose) -> bool:
    """Mirror of ``camera_cuts::valid_action``: 0 the camera action, 1 the cut action."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        return False
    if value != int(value) or not 0 <= value < (MAX_CAMERAS if kind == 0 else MAX_CAMERA_CUTS):
        return False
    if len(pose) != 7 or any(isinstance(v, bool) or not isinstance(v, (int, float))
                             or not math.isfinite(v) for v in pose):
        return False
    op = pose[0]
    if op != int(op) or not 0 <= op < (CAMERA_OPS if kind == 0 else CUT_OPS):
        return False
    op = int(op)
    if kind == 0:
        if op != CAMERA_RENAME:
            return all(v == 0 for v in pose[1:])
        try:
            decode_name(list(pose[1:]))
        except ValueError:
            return False
        return True
    if op in (CUT_ADD, CUT_EDIT):
        return (0 <= pose[1] <= CUT_TIME_LIMIT and CUT_MIN - 1e-6 <= pose[2] <= CUT_TIME_LIMIT
                and all(v == 0 for v in pose[3:6]) and pose[6] in (0, 1)
                and (op == CUT_EDIT or pose[6] == 0))
    if op == CUT_SWITCH:
        return (pose[1] == int(pose[1]) and 0 <= pose[1] < MAX_CAMERAS
                and all(v == 0 for v in pose[2:]))
    if op == CUT_BLEND:
        return (0 <= pose[1] <= BLEND_MAX and pose[2] == math.floor(pose[2])
                and 0 <= pose[2] <= len(BLEND_EASES) - 1 and all(v == 0 for v in pose[3:6])
                and pose[6] in (0, 1))
    if op == CUT_SPLIT:
        # pose[2] = 1 + the camera of the second half (0 keeps the cut's).
        return (0 <= pose[1] <= CUT_TIME_LIMIT and pose[2] == math.floor(pose[2])
                and 0 <= pose[2] <= MAX_CAMERAS and all(v == 0 for v in pose[3:]))
    return all(v == 0 for v in pose[1:])


__all__ = [
    "ABI", "BLOCK_BYTES", "CAMERA_ADD", "CAMERA_DELETE", "CAMERA_RENAME", "CAMERA_SELECT",
    "CUTS_OFFSET", "NAME_MAX_BYTES", "NAME_WORDS", "decode_name", "encode_name",
    "CUT_ADD", "CUT_BLEND", "CUT_DELETE", "CUT_EDIT", "CUT_SPLIT", "CUT_SWITCH", "MAGIC", "PAGE_OFFSET",
    "add_camera", "add_cut", "delete_camera", "delete_cut", "edit_cut", "pack",
    "rename_camera", "select_camera", "set_cut_blend", "split_cut", "switch_cut", "unpack", "valid_action",
]
