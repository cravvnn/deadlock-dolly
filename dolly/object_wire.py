"""Versioned wire blocks for the Object Picker and the Scene sandbox.

Two blocks live at the start of one appended 4 KiB page after the legacy tail
(which ends at 2 MiB + 24448 with the old MAPPING_BYTES 2 MiB + 24576), so every
existing offset is preserved:

- Object config (editor -> native): Open/active flag, selected index, aim
  distance, and a bounded list of placed objects.
- Object status (native -> editor): availability, active count and selected
  index. Placement itself comes back through the editor event ring, so no new
  status channel is needed.

The Scene sandbox then appends its own 32 KiB page after the replay-event
block (``2 MiB + 24576 + 4096 + 32768 = 2 MiB + 61440``). Its block is a
seqlocked header plus up to 64 fixed 396-byte rows; every field is
little-endian and tightly packed (no struct alignment padding)::

    header  <8s7I260s>                       296 bytes
      magic[8] "DLYSCN01", sequence, abi=2, flags, count, selected,
      capacity (=64), reserved, char cache_dir[260] (UTF-8, NUL-terminated)
    row     <4I14f256s64sf>                  396 bytes
      uid, flags, library_index, light_type,
      position[3], angles[3], scale,
      color[3], intensity, radius, inner_cone, outer_cone,
      char model[256], char name[64], softness (0..1, ABI 2)
    total   296 + 64 * 396 = 25,640 bytes (inside its 32,768-byte page; it
            runs over the retired ABI 1 rig slot, which nothing reads)

Row flag bits: 1 visible, 2 cast_shadows, 4 include_in_players, 8 is_light,
16 rig (a character model path; the runtime spawns it as a posable animatable
object when its skeleton is a character, else as a static prop), 128 plume
(the "plume" library row: a GPU volumetric emitter, never an engine entity),
256 volumetric_fog (a barn-backed light that scatters in the map's volumetric
fog). Bits 32 and 64 once carried a retired directional / ortho light mode:
never written, and dropped when read; they are never reused.

A plume row carries its look in the light fields: color, intensity (density
0..4), radius (32..2048), outer_cone (jet cone 5..89.5, 89.5 omnidirectional)
and softness (jet speed / 2000).

Barn-backed lights add the DLYLGT01 extension block in the sandbox page's
free tail (``SCENE_LIGHT_EXT_OFFSET`` = sandbox page + 25,664, ending well
before the status tail at + 28,672)::

    header  <8sI2H>   magic "DLYLGT01", sequence, abi=1, count
    row     <I3f>     uid, soft_y (-1 = linked to softness), luminaire_scale
                      (1 = default), reserved = 0
    total   16 + 64 * 16 = 1,040 bytes

Only lights with a non-default vertical softness or luminaire scale get a row;
an unpublished block (or a missing row) keeps the legacy desc bit for bit.

Riggable characters add a DLYRIG01 block in its own 12 KiB rig page right
after the sandbox page (``SCENE_RIG_OFFSET`` = 2 MiB + 94,208; ABI 1 sat at
sandbox page + 25,600 with 152 rows, that slot now stays zero)::

    header  <8s4I>   magic "DLYRIG01", sequence, abi=2, count, reserved=0
    row     <2I3f>   uid, key, value[3]
    total   24 + 512 * 20 = 10,264 bytes

``key`` < 14 is a quick control (``dolly.rig_pose.CONTROL_IDS`` order) with the
degrees in value[0]; a key with bit 31 is a bone override (pitch, yaw, roll);
``key`` 0x100 is the base preset (value[0] = 1 for the bundled idle pose), one
row per character however many bones the preset moves; ``key`` 0x101 is the
character's animation clip, one row packed NaN-proof by
``rig_pose.encode_clip_row`` (id as two exact integers, flags, speed, time);
``key`` 0x102 is its secondary-motion settings (``rig_pose.encode_cloth_row``),
one row and only when they differ from the defaults; ``key`` 0x103 is one
hands / face / extras group; a key whose low 16 bits are 0x104 is limb IK
(``rig_pose.encode_ik_rows``: one row per enabled limb, part and roll in the
key, the model-space target in the values, plus one pelvis row); ``key``
0x105 is the character's picked bodygroup mask (``rig_pose.encode_mesh_row``,
three exact 24-bit words plus a valid flag, only while not the model
default). ``key`` 0x106 sits on a prop's own uid and puts it on a character's
bone (``rig_pose.encode_attach_row``: the attach point in key bits 16..23,
the parent uid as two exact 16-bit halves; any bone is point 5 with the bone
key split over key bits 24..30 and the exact 24-bit value[2]); the prop's row
then holds its offset in that bone's frame and never carries the rig flag.
Header flag bits: 1 sandbox open/active, 2 favorite thumbnails pre-warmed.
``selected`` is 0xFFFFFFFF for "nothing selected".

All fields are validated the way ``editor_wire`` blocks are: magic, ABI,
sequence parity, finite numbers, bounded indices. A torn or malformed block is
never accepted.

The animation timeline (``dolly.anim_timeline``) appends one more seqlocked
block, DLYANM01, in its own 64 KiB Anim page right after the rig page
(``SCENE_ANIM_OFFSET`` = 2 MiB + 106,496). The 8 KiB waveform
page (DLYWAV01, whose unused tail holds the Post-FX block DLYPFX01 and the
cut blend / speed curve block DLYTME01, ``dolly.shot_timing``) and the 4 KiB Stage Collab page (DLYPER01,
``SCENE_COLLAB_OFFSET``) follow it, then the 16 KiB live FX filter page
(DLYFXF01, ``SCENE_FX_FILTER_OFFSET``), whose unused tail holds the replay
loop / bookmark block (DLYDWS01, ``SCENE_DEMO_WORKSPACE_OFFSET``).
``native_bridge.MAPPING_BYTES`` equals
``SCENE_CONSTRAINTS_MAPPING_BYTES`` (2,330,624) and the C++
``dolly_protocol.hpp`` ``kMappingBytes``; the 16 KiB Stage FX multi-CP
animation page (DLYFX002, ``SCENE_FX_CP_OFFSET`` = 2,297,856) and the 16 KiB
Stage Constraints page (DLYCON01, ``SCENE_CONSTRAINTS_OFFSET`` = 2,314,240)
are appended strictly after ``SCENE_FX_FILTER_MAPPING_BYTES`` (2,297,856) so
no prior offset shifts.
"""
from __future__ import annotations

import math
import struct

from .object_library import (LIGHT_TYPE_IDS, MAX_OBJECTS, OBJECT_IDS,
                             is_custom_mesh_id, is_fog_volume_id, is_light_id,
                             is_plume_id)
from . import rig_pose
from .object_model import (DEFAULT_COLOR, DEFAULT_INNER_CONE, DEFAULT_INTENSITY,
                           DEFAULT_OUTER_CONE, DEFAULT_RADIUS, LIGHT_TYPES,
                           is_character_model)
from .native_effects import model_token

CONTROL_BYTES = 2 * 1024 * 1024
LEGACY_TAIL_BYTES = 24576
OBJECT_PAGE_BYTES = 4096

OBJECT_BASE = CONTROL_BYTES + LEGACY_TAIL_BYTES
OBJECT_MAPPING_BYTES = OBJECT_BASE + OBJECT_PAGE_BYTES

OBJECT_CONFIG_MAGIC = b"DLYOBJ01"   # 8 bytes
OBJECT_STATUS_MAGIC = b"DLYOBS01"   # 8 bytes
OBJECT_CONFIG_ABI = 1
OBJECT_STATUS_ABI = 1

POSITION_LIMIT = 1_000_000.0
ANGLE_LIMIT = 100_000.0
SCALE_MIN = 0.05
SCALE_MAX = 20.0
DISTANCE_MIN = 10.0
DISTANCE_MAX = 20000.0
DISTANCE_DEFAULT = 600.0

# magic, sequence, abi, flags, count, selected, reserved (bindable action)
OBJECT_CONFIG_HEADER = struct.Struct("<8s4IiI")
OBJECT_CONFIG_DISTANCE = struct.Struct("<d")
OBJECT_ROW = struct.Struct("<IQ3f3ff")
OBJECT_CONFIG = struct.Struct(
    "<8s4IiI" + "d" + "IQ3f3ff" * MAX_OBJECTS)

OBJECT_CONFIG_FLAGS = 0b11
OBJECT_STATUS_FLAGS = 0b111

OBJECT_CONFIG_OFFSET = OBJECT_BASE
# magic, sequence, abi, flags, active_count, selected, error
OBJECT_STATUS = struct.Struct("<8s4IiI")
OBJECT_STATUS_OFFSET = OBJECT_BASE + OBJECT_CONFIG.size

_OBJECT_INDEX = {name: index for index, name in enumerate(OBJECT_IDS)}

# -- Scene sandbox v2 -------------------------------------------------------
# After the replay-event page: OBJECT_MAPPING_BYTES + 32 KiB.
SCENE_SANDBOX_OFFSET = OBJECT_MAPPING_BYTES + 32768
SCENE_SANDBOX_PAGE_BYTES = 32768
SCENE_SANDBOX_MAPPING_BYTES = SCENE_SANDBOX_OFFSET + SCENE_SANDBOX_PAGE_BYTES
SCENE_SANDBOX_MAGIC = b"DLYSCN01"
SCENE_SANDBOX_ABI = 2
SCENE_SANDBOX_MODEL_BYTES = 256
SCENE_SANDBOX_NAME_BYTES = 64
SCENE_SANDBOX_CACHE_BYTES = 260
SCENE_SANDBOX_ALL_SELECTED = 0xFFFFFFFF
SCENE_SANDBOX_FLAG_ACTIVE = 1
SCENE_SANDBOX_FLAG_THUMBS = 2
SCENE_SANDBOX_FLAGS = 0b11
SCENE_SANDBOX_ROW_FLAG_VISIBLE = 1
SCENE_SANDBOX_ROW_FLAG_SHADOWS = 2
SCENE_SANDBOX_ROW_FLAG_PLAYERS = 4
SCENE_SANDBOX_ROW_FLAG_LIGHT = 8
SCENE_SANDBOX_ROW_FLAG_RIG = 16
SCENE_SANDBOX_ROW_FLAG_PLUME = 128
SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG = 256
SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA = 512
SCENE_SANDBOX_ROW_FLAG_NATURAL_FALLOFF = 1024
SCENE_SANDBOX_ROW_FLAG_FOG_VOLUME = 2048
SCENE_SANDBOX_ROW_FLAG_CUSTOM_MESH = 1 << 26
SCENE_SANDBOX_ROW_FLAG_HERO_ISOLATION = 1 << 27
SCENE_SANDBOX_ROW_FOG_HEIGHT_SHIFT = 16
SCENE_SANDBOX_ROW_FOG_HEIGHT_MASK = 0x00FF0000
SCENE_SANDBOX_ROW_FLAGS = (
    0b111110011111 | SCENE_SANDBOX_ROW_FLAG_CUSTOM_MESH
    | SCENE_SANDBOX_ROW_FLAG_HERO_ISOLATION
)
SCENE_SANDBOX_ROW_FLAG_RETIRED_LIGHT_MODE = 0b1100000

SCENE_SANDBOX_HEADER = struct.Struct("<8s7I260s")
SCENE_SANDBOX_ROW = struct.Struct("<4I14f256s64sf")
SCENE_SANDBOX = struct.Struct(
    "<8s7I260s" + "4I14f256s64sf" * MAX_OBJECTS)
SCENE_SANDBOX_STATUS_OFFSET = SCENE_SANDBOX_OFFSET + 28672
SCENE_SANDBOX_STATUS_MAGIC = b"DLYSNS01"
SCENE_SANDBOX_STATUS_ABI = 1
SCENE_SANDBOX_STATUS = struct.Struct("<8s16IQ192s")
# Editor -> native riggable-character poses (dolly_rig_pose.hpp RigWireBlock):
# ABI 2 lives in its own 12 KiB rig page after the sandbox page (512 rows);
# the ABI 1 slot at sandbox page + 25,600 is unused (DLYSCN01 ABI 2 rows now
# run over it; nothing reads it).
SCENE_RIG_OFFSET = SCENE_SANDBOX_MAPPING_BYTES
SCENE_RIG_PAGE_BYTES = 12288
SCENE_RIG_MAPPING_BYTES = SCENE_RIG_OFFSET + SCENE_RIG_PAGE_BYTES
SCENE_RIG_MAGIC = b"DLYRIG01"
SCENE_RIG_ABI = 2
SCENE_RIG_MAX_ROWS = rig_pose.MAX_WIRE_ROWS
SCENE_RIG_HEADER = struct.Struct("<8s4I")
SCENE_RIG_ROW = struct.Struct("<2I3f")
SCENE_RIG = struct.Struct("<8s4I" + "2I3f" * SCENE_RIG_MAX_ROWS)
assert SCENE_SANDBOX.size == 25640 and SCENE_RIG.size == 10264
assert SCENE_SANDBOX.size <= SCENE_SANDBOX_STATUS_OFFSET - SCENE_SANDBOX_OFFSET
# Editor -> native barn light extension (scene_sandbox.hpp kLightExt*), in the
# sandbox page between DLYSCN01 (25,640) and the status tail (28,672).
SCENE_LIGHT_EXT_OFFSET = SCENE_SANDBOX_OFFSET + 25664
SCENE_LIGHT_EXT_MAGIC = b"DLYLGT01"
SCENE_LIGHT_EXT_ABI = 1
SCENE_LIGHT_EXT_HEADER = struct.Struct("<8sI2H")
SCENE_LIGHT_EXT_ROW = struct.Struct("<I3f")
SCENE_LIGHT_EXT = struct.Struct("<8sI2H" + "I3f" * MAX_OBJECTS)
SCENE_LIGHT_EXT_LINKED = -1.0
assert SCENE_LIGHT_EXT.size == 1040
assert SCENE_LIGHT_EXT_OFFSET >= SCENE_SANDBOX_OFFSET + SCENE_SANDBOX.size
assert SCENE_LIGHT_EXT_OFFSET + SCENE_LIGHT_EXT.size <= SCENE_SANDBOX_STATUS_OFFSET
assert SCENE_RIG.size <= SCENE_RIG_PAGE_BYTES
SCENE_ANIM_OFFSET = SCENE_RIG_MAPPING_BYTES
SCENE_ANIM_PAGE_BYTES = 65536
# Appended 8 KiB Anim high-resolution waveform page (DLYWAV01: 2048 peaks + 2048 RMS).
SCENE_ANIM_WAVE_OFFSET = SCENE_ANIM_OFFSET + SCENE_ANIM_PAGE_BYTES
SCENE_ANIM_WAVE_PAGE_BYTES = 8192
SCENE_ANIM_MAPPING_BYTES = SCENE_ANIM_WAVE_OFFSET + SCENE_ANIM_WAVE_PAGE_BYTES
assert SCENE_ANIM_OFFSET == 2203648 and SCENE_ANIM_WAVE_OFFSET == 2269184 and SCENE_ANIM_MAPPING_BYTES == 2277376
# Appended 4 KiB Stage Collab page (DLYPER01: room state plus up to eight peers'
# presence, ``collab_wire.pack_collab_state``) right after the wave page.
SCENE_COLLAB_OFFSET = SCENE_ANIM_MAPPING_BYTES
SCENE_COLLAB_PAGE_BYTES = 4096
SCENE_COLLAB_MAPPING_BYTES = SCENE_COLLAB_OFFSET + SCENE_COLLAB_PAGE_BYTES
assert SCENE_COLLAB_OFFSET == 2277376 and SCENE_COLLAB_MAPPING_BYTES == 2281472
# Appended 16 KiB live FX filter page (DLYFXF01, ``fx_filter.pack``) after the
# Collab page. It ends the mapping:
# ``native_bridge.MAPPING_BYTES`` == ``SCENE_FX_FILTER_MAPPING_BYTES``.
SCENE_FX_FILTER_OFFSET = SCENE_COLLAB_MAPPING_BYTES
SCENE_FX_FILTER_PAGE_BYTES = 16384
SCENE_FX_FILTER_MAPPING_BYTES = SCENE_FX_FILTER_OFFSET + SCENE_FX_FILTER_PAGE_BYTES
assert SCENE_FX_FILTER_OFFSET == 2281472 and SCENE_FX_FILTER_MAPPING_BYTES == 2297856
# The B-12 replay loop / bookmark block (DLYDWS01, 1,360 bytes,
# ``demo_workspace_wire.pack``) lives in the unused tail of the FX filter page
# (DLYFXF01 uses 13,104 of its 16,384 bytes), so the mapping does not grow.
SCENE_DEMO_WORKSPACE_OFFSET = SCENE_FX_FILTER_OFFSET + 13312
SCENE_DEMO_WORKSPACE_BYTES = 1360
assert SCENE_DEMO_WORKSPACE_OFFSET == 2294784
assert SCENE_DEMO_WORKSPACE_OFFSET + SCENE_DEMO_WORKSPACE_BYTES <= SCENE_FX_FILTER_MAPPING_BYTES
# Appended 16 KiB Stage FX multi-CP animation page (DLYFX002, ``stage_fx.pack_cp``)
# strictly after ``SCENE_FX_FILTER_MAPPING_BYTES`` (2,297,856) so no existing
# block offset shifts.
SCENE_FX_CP_OFFSET = SCENE_FX_FILTER_MAPPING_BYTES
SCENE_FX_CP_PAGE_BYTES = 16384
SCENE_FX_CP_MAPPING_BYTES = SCENE_FX_CP_OFFSET + SCENE_FX_CP_PAGE_BYTES
assert SCENE_FX_CP_OFFSET == 2297856 and SCENE_FX_CP_MAPPING_BYTES == 2314240
# Appended 16 KiB Stage Constraints page (DLYCON01, ``stage_constraints.pack``)
# strictly after ``SCENE_FX_CP_MAPPING_BYTES`` (2,314,240) so no existing
# block offset shifts.
SCENE_CONSTRAINTS_OFFSET = SCENE_FX_CP_MAPPING_BYTES
SCENE_CONSTRAINTS_PAGE_BYTES = 16384
SCENE_CONSTRAINTS_MAPPING_BYTES = SCENE_CONSTRAINTS_OFFSET + SCENE_CONSTRAINTS_PAGE_BYTES
assert SCENE_CONSTRAINTS_OFFSET == 2314240 and SCENE_CONSTRAINTS_MAPPING_BYTES == 2330624
# Appended 8 KiB Stage + Replay Light Mount / Hero Isolation / Beam Haze page
# (DLYLGT02, ``light_mount_wire.pack_light_mounts``) strictly after DLYCON01.
SCENE_LIGHT_MOUNT_OFFSET = SCENE_CONSTRAINTS_MAPPING_BYTES
SCENE_LIGHT_MOUNT_PAGE_BYTES = 8192
SCENE_LIGHT_MOUNT_MAPPING_BYTES = SCENE_LIGHT_MOUNT_OFFSET + SCENE_LIGHT_MOUNT_PAGE_BYTES
assert SCENE_LIGHT_MOUNT_OFFSET == 2330624 and SCENE_LIGHT_MOUNT_MAPPING_BYTES == 2338816
# Appended 4 KiB Kara In-Game Export Queue page (DLYQUE01, ``render_queue_wire``)
# strictly after DLYLGT02.
SCENE_RENDER_QUEUE_OFFSET = SCENE_LIGHT_MOUNT_MAPPING_BYTES
SCENE_RENDER_QUEUE_PAGE_BYTES = 4096
SCENE_RENDER_QUEUE_MAPPING_BYTES = SCENE_RENDER_QUEUE_OFFSET + SCENE_RENDER_QUEUE_PAGE_BYTES
assert SCENE_RENDER_QUEUE_OFFSET == 2338816 and SCENE_RENDER_QUEUE_MAPPING_BYTES == 2342912
# Appended 32 KiB Custom Mesh & 3D Text page (DLYMSH01, ``custom_mesh_wire``)
# strictly after DLYQUE01.
SCENE_CUSTOM_MESH_OFFSET = SCENE_RENDER_QUEUE_MAPPING_BYTES
SCENE_CUSTOM_MESH_PAGE_BYTES = 32768
SCENE_CUSTOM_MESH_MAPPING_BYTES = SCENE_CUSTOM_MESH_OFFSET + SCENE_CUSTOM_MESH_PAGE_BYTES
assert SCENE_CUSTOM_MESH_OFFSET == 2342912 and SCENE_CUSTOM_MESH_MAPPING_BYTES == 2375680
# Appended 8 KiB Multi-Shot Film Strip page (DLYFLM01, ``film_wire``)
# strictly after DLYMSH01.
SCENE_FILM_STRIP_OFFSET = SCENE_CUSTOM_MESH_MAPPING_BYTES
SCENE_FILM_STRIP_PAGE_BYTES = 8192
SCENE_FILM_STRIP_MAPPING_BYTES = SCENE_FILM_STRIP_OFFSET + SCENE_FILM_STRIP_PAGE_BYTES
assert SCENE_FILM_STRIP_OFFSET == 2375680 and SCENE_FILM_STRIP_MAPPING_BYTES == 2383872
# Appended 16 KiB Stage FX Extended Cue Overflow page (DLYFX003, cues 32..95)
# strictly after DLYFLM01.
SCENE_STAGE_FX_EXT_OFFSET = SCENE_FILM_STRIP_MAPPING_BYTES
SCENE_STAGE_FX_EXT_PAGE_BYTES = 16384
SCENE_STAGE_FX_EXT_MAPPING_BYTES = SCENE_STAGE_FX_EXT_OFFSET + SCENE_STAGE_FX_EXT_PAGE_BYTES
assert SCENE_STAGE_FX_EXT_OFFSET == 2383872 and SCENE_STAGE_FX_EXT_MAPPING_BYTES == 2400256
# Appended 128 KiB Animation Layers page (DLYLAY01, ``anim_layers.pack``)
# strictly after DLYFX003 so no existing block offset shifts.
SCENE_ANIM_LAYERS_OFFSET = SCENE_STAGE_FX_EXT_MAPPING_BYTES
SCENE_ANIM_LAYERS_PAGE_BYTES = 131072
SCENE_ANIM_LAYERS_MAPPING_BYTES = SCENE_ANIM_LAYERS_OFFSET + SCENE_ANIM_LAYERS_PAGE_BYTES
assert SCENE_ANIM_LAYERS_OFFSET == 2400256 and SCENE_ANIM_LAYERS_MAPPING_BYTES == 2531328


def object_payload_bytes() -> int:
    return OBJECT_CONFIG.size + OBJECT_STATUS.size


def scene_sandbox_payload_bytes() -> int:
    return SCENE_SANDBOX.size


def scene_row_flags(obj) -> int:
    flags = 0
    if _truth(obj, "visible", True):
        flags |= SCENE_SANDBOX_ROW_FLAG_VISIBLE
    if _truth(obj, "cast_shadows", True):
        flags |= SCENE_SANDBOX_ROW_FLAG_SHADOWS
    if _truth(obj, "include_in_players", False):
        flags |= SCENE_SANDBOX_ROW_FLAG_PLAYERS
    library_id = obj.library_id if hasattr(obj, "library_id") else obj["library_id"]
    kind = obj.kind if hasattr(obj, "kind") else obj.get("kind", "")
    if kind == "light" or is_light_id(library_id):
        flags |= SCENE_SANDBOX_ROW_FLAG_LIGHT
        if _truth(obj, "volumetric_fog", False):
            flags |= SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG
        if _truth(obj, "attach_camera", False):
            flags |= SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA
        if _truth(obj, "natural_falloff", False):
            flags |= SCENE_SANDBOX_ROW_FLAG_NATURAL_FALLOFF
        if (_attr(obj, "isolation_mode", "off") or "off") != "off":
            flags |= SCENE_SANDBOX_ROW_FLAG_HERO_ISOLATION
    elif kind == "plume" or is_plume_id(library_id):
        flags |= SCENE_SANDBOX_ROW_FLAG_PLUME
    elif kind == "fog_volume" or is_fog_volume_id(library_id):
        flags |= SCENE_SANDBOX_ROW_FLAG_FOG_VOLUME
        hf = _finite(_attr(obj, "fog_height_falloff", 0.25), 0.0, 1.0, "fog height falloff")
        flags |= (int(round(hf * 255.0)) & 0xFF) << SCENE_SANDBOX_ROW_FOG_HEIGHT_SHIFT
    elif kind == "custom_mesh" or is_custom_mesh_id(library_id):
        flags |= SCENE_SANDBOX_ROW_FLAG_CUSTOM_MESH
    elif is_character_model(_attr(obj, "model", "") or ""):
        flags |= SCENE_SANDBOX_ROW_FLAG_RIG
    return flags


def pack_light_ext(sequence, objects):
    """Pack the DLYLGT01 barn light extension: one row per light whose
    vertical softness or luminaire scale differs from the default."""
    sequence = _uint(sequence, "sequence")
    if not isinstance(objects, (list, tuple)) or len(objects) > MAX_OBJECTS:
        raise ValueError(f"At most {MAX_OBJECTS} objects can be placed")
    rows = []
    for index, obj in enumerate(objects):
        if not scene_row_flags(obj) & SCENE_SANDBOX_ROW_FLAG_LIGHT:
            continue
        soft_y = _attr(obj, "soft_y", None)
        scale = _attr(obj, "luminaire_scale", 1.0)
        if soft_y is None and scale == 1.0:
            continue
        soft_y = SCENE_LIGHT_EXT_LINKED if soft_y is None else _finite(soft_y, 0.0, 1.0,
                                                                         "vertical softness")
        scale = _finite(scale, 0.1, 10.0, "luminaire scale")
        rows.append((_uint(_attr(obj, "uid", 0) or index + 1, "uid"), soft_y, scale, 0.0))
    data = bytearray(SCENE_LIGHT_EXT.size)
    SCENE_LIGHT_EXT_HEADER.pack_into(data, 0, SCENE_LIGHT_EXT_MAGIC, sequence,
                                     SCENE_LIGHT_EXT_ABI, len(rows))
    offset = SCENE_LIGHT_EXT_HEADER.size
    for row in rows:
        SCENE_LIGHT_EXT_ROW.pack_into(data, offset, *row)
        offset += SCENE_LIGHT_EXT_ROW.size
    return bytes(data)


def unpack_light_ext(data):
    """Parse a DLYLGT01 block back into ``{uid: {"soft_y", "luminaire_scale"}}``."""
    if len(data) != SCENE_LIGHT_EXT.size:
        raise ValueError("Light extension block returned the wrong size")
    if not any(data):
        return None
    magic, sequence, abi, count = SCENE_LIGHT_EXT_HEADER.unpack_from(data)
    if magic != SCENE_LIGHT_EXT_MAGIC or abi != SCENE_LIGHT_EXT_ABI or sequence & 1 \
            or count > MAX_OBJECTS:
        raise ValueError("Light extension block does not match this build")
    rows = {}
    offset = SCENE_LIGHT_EXT_HEADER.size
    for _index in range(count):
        uid, soft_y, scale, reserved = SCENE_LIGHT_EXT_ROW.unpack_from(data, offset)
        offset += SCENE_LIGHT_EXT_ROW.size
        if not uid or uid in rows or reserved or not math.isfinite(soft_y) \
                or not math.isfinite(scale) or not 0.1 <= scale <= 10.0 \
                or not (soft_y == SCENE_LIGHT_EXT_LINKED or 0.0 <= soft_y <= 1.0):
            raise ValueError("Light extension row is invalid")
        rows[uid] = {"soft_y": None if soft_y == SCENE_LIGHT_EXT_LINKED else soft_y,
                     "luminaire_scale": scale}
    return {"sequence": sequence, "rows": rows}


def pack_rig(sequence, objects):
    """Pack the DLYRIG01 pose block: every placed character's sparse pose rows.

    Rows follow the object order; uids are resolved exactly as ``pack_sandbox``
    resolves them. A light or a non-character row never contributes pose
    rows; an attached prop contributes its one attach row.
    """
    sequence = _uint(sequence, "sequence")
    if not isinstance(objects, (list, tuple)) or len(objects) > MAX_OBJECTS:
        raise ValueError(f"At most {MAX_OBJECTS} objects can be placed")
    rows = []
    for index, obj in enumerate(objects):
        parent = _attr(obj, "attach_uid", 0) or 0
        if parent:
            uid = _uint(_attr(obj, "uid", 0) or index + 1, "uid")
            if parent == uid:
                raise ValueError("A prop cannot ride on itself")
            rows.append((uid, *rig_pose.encode_attach_row(
                _uint(parent, "attach uid"), _attr(obj, "attach_bone", "") or "")))
        pose = rig_pose.validate(_attr(obj, "rig_pose", {}) or {})
        if not pose:
            continue
        if scene_row_flags(obj) & SCENE_SANDBOX_ROW_FLAG_LIGHT \
                or not is_character_model(_attr(obj, "model", "") or ""):
            raise ValueError("Only a character can carry a rig pose")
        uid = _uint(_attr(obj, "uid", 0) or index + 1, "uid")
        for key, v0, v1, v2 in rig_pose.wire_rows(pose):
            rows.append((uid, key, v0, v1, v2))
    if len(rows) > SCENE_RIG_MAX_ROWS:
        raise ValueError("The scene holds too many posed bones")
    data = bytearray(SCENE_RIG.size)
    SCENE_RIG_HEADER.pack_into(data, 0, SCENE_RIG_MAGIC, sequence, SCENE_RIG_ABI, len(rows), 0)
    offset = SCENE_RIG_HEADER.size
    for row in rows:
        SCENE_RIG_ROW.pack_into(data, offset, *row)
        offset += SCENE_RIG_ROW.size
    return bytes(data)


def unpack_rig(data):
    """Parse a DLYRIG01 block back into ``{uid: rig_pose}`` (tests, diagnostics)."""
    if len(data) != SCENE_RIG.size:
        raise ValueError("Rig pose block returned the wrong size")
    if not any(data):
        return None
    magic, sequence, abi, count, reserved = SCENE_RIG_HEADER.unpack_from(data)
    if magic != SCENE_RIG_MAGIC or abi != SCENE_RIG_ABI or sequence & 1 \
            or count > SCENE_RIG_MAX_ROWS or reserved:
        raise ValueError("Rig pose block does not match this build")
    poses = {}
    offset = SCENE_RIG_HEADER.size
    for _index in range(count):
        uid, key, v0, v1, v2 = SCENE_RIG_ROW.unpack_from(data, offset)
        offset += SCENE_RIG_ROW.size
        if uid == 0 or not (math.isfinite(v0) and math.isfinite(v1) and math.isfinite(v2)):
            raise ValueError("Rig pose row holds an invalid uid or non-finite value")
        pose = poses.setdefault(uid, {})
        if key & rig_pose.BONE_KEY_BIT:
            if any(abs(v) > rig_pose.BONE_ANGLE_LIMIT for v in (v0, v1, v2)):
                raise ValueError("Rig pose bone angles out of range")
            bone_key = f"{key:08x}"
            bones = pose.setdefault("bones", {})
            if bone_key in bones:
                raise ValueError("Rig pose block holds two rows for one bone")
            bones[bone_key] = [v0, v1, v2]
        elif key == rig_pose.PRESET_KEY:
            if "preset" in pose:
                raise ValueError("Rig pose block holds two presets for one character")
            if v0 != int(v0) or not 0 <= int(v0) < len(rig_pose.PRESETS) or v1 or v2:
                raise ValueError("Rig pose row names an unknown preset")
            pose["preset"] = rig_pose.PRESETS[int(v0)]
        elif key == rig_pose.CLIP_KEY:
            # The path stays editor-side; the wire carries the id only.
            if "clip" in pose:
                raise ValueError("Rig pose block holds two clips for one character")
            pose["clip"] = rig_pose.decode_clip_row(v0, v1, v2)
        elif key == rig_pose.CLOTH_KEY:
            if "cloth" in pose:
                raise ValueError("Rig pose block holds two cloth rows for one character")
            pose["cloth"] = rig_pose.decode_cloth_row(v0, v1, v2)
        elif key == rig_pose.DETAIL_KEY:
            group, block = rig_pose.decode_detail_row(v0, v1, v2)
            if group in pose:
                raise ValueError(f"Rig pose block holds two {group} rows for one character")
            pose[group] = block
        elif rig_pose.is_ik_key(key):
            rig_pose.decode_ik_row(key, v0, v1, v2, pose.setdefault("ik", {}))
        elif rig_pose.is_ik_pole_key(key):
            rig_pose.decode_ik_pole_row(key, v0, v1, v2, pose.setdefault("ik", {}))
        elif rig_pose.is_ik_target_space_key(key) or rig_pose.is_ik_pole_space_key(key):
            rig_pose.decode_ik_space_row(key, v0, v1, v2, uid, pose.setdefault("ik", {}))
        elif key == rig_pose.MESH_KEY:
            if "mesh_group_mask" in pose:
                raise ValueError("Rig pose block holds two bodygroup rows for one character")
            pose["mesh_group_mask"] = rig_pose.decode_mesh_row(v0, v1, v2)
        elif key == rig_pose.LOOK_TARGET_KEY:
            if "look_target" in pose:
                raise ValueError("Rig pose block holds two look targets for one character")
            target = rig_pose.decode_look_target_row(v0, v1, v2)
            if target.get("mode") == "object" and target.get("uid") == uid:
                raise ValueError("Rig pose look target names its own character")
            pose["look_target"] = target
        elif key == rig_pose.LOOK_POINT_KEY:
            target = pose.get("look_target")
            if not target or target.get("mode") != "point" or "pos" in target:
                raise ValueError("Rig pose look point row has no point target")
            target["pos"] = rig_pose.decode_look_point_row(v0, v1, v2)
        elif rig_pose.is_attach_key(key):
            if "attach" in pose:
                raise ValueError("Rig pose block holds two attach rows for one prop")
            parent, point = rig_pose.decode_attach_row(key, v0, v1, v2)
            if parent == uid:
                raise ValueError("Rig pose attach row names its own prop")
            pose["attach"] = {"uid": parent, "bone": point}
        elif key < len(rig_pose.CONTROL_IDS):
            if v1 or v2:
                raise ValueError("Rig pose control row carries trailing values")
            control_id = rig_pose.CONTROL_IDS[key]
            controls = pose.setdefault("controls", {})
            if control_id in controls:
                raise ValueError("Rig pose block holds two rows for one control")
            controls[control_id] = v0
        else:
            raise ValueError("Rig pose row names an unknown control")
    for pose in poses.values():
        target = pose.get("look_target")
        if target and target.get("mode") == "point" and "pos" not in target:
            raise ValueError("Rig pose look target point is missing its coordinates")
    return {"sequence": sequence, "poses": poses}


def pack_sandbox(sequence, objects, *, active=False, selected=-1, cache_dir="",
                 prewarmed=False):
    """Pack the Scene sandbox v2 config block.

    ``objects`` may be ``PlacedObject`` instances or equivalent dicts. Every
    row is re-validated here, so a corrupt caller can never publish a malformed
    mapping even if ``object_model.validate`` was skipped. ``uid`` is stable and
    non-zero: a legacy row with uid 0 gets its 1-based index, new rows carry the
    uid assigned when they were placed.
    """
    sequence = _uint(sequence, "sequence")
    if not isinstance(objects, (list, tuple)) or len(objects) > MAX_OBJECTS:
        raise ValueError(f"At most {MAX_OBJECTS} objects can be placed")
    count = len(objects)
    if isinstance(selected, bool) or not isinstance(selected, int) \
            or not (selected == -1 or 0 <= selected < count):
        raise ValueError("Selected object is out of range")
    if type(active) is not bool or type(prewarmed) is not bool:
        raise ValueError("Sandbox switches must be booleans")
    root = _text(cache_dir, SCENE_SANDBOX_CACHE_BYTES, "cache directory", truncate=False)
    flags = (SCENE_SANDBOX_FLAG_ACTIVE if active else 0) \
        | (SCENE_SANDBOX_FLAG_THUMBS if prewarmed else 0)

    data = bytearray(SCENE_SANDBOX.size)
    SCENE_SANDBOX_HEADER.pack_into(
        data, 0, SCENE_SANDBOX_MAGIC, sequence, SCENE_SANDBOX_ABI, flags, count,
        SCENE_SANDBOX_ALL_SELECTED if selected < 0 else selected, MAX_OBJECTS, 0, root)
    offset = SCENE_SANDBOX_HEADER.size
    seen_uids = set()
    for index, obj in enumerate(objects):
        library_id = obj.library_id if hasattr(obj, "library_id") else obj["library_id"]
        if library_id not in _OBJECT_INDEX:
            raise ValueError("Object names an entry outside the library")
        kind = obj.kind if hasattr(obj, "kind") else obj.get("kind", "")
        if kind and kind not in ("prop", "light", "plume", "fog_volume", "custom_mesh"):
            raise ValueError("Object kind must be prop, light, plume, fog_volume or custom_mesh")
        library_light = is_light_id(library_id)
        library_plume = is_plume_id(library_id)
        library_fog = is_fog_volume_id(library_id)
        library_custom_mesh = is_custom_mesh_id(library_id)
        if kind and ((kind == "light") != library_light
                     or (kind == "plume") != library_plume
                     or (kind == "fog_volume") != library_fog
                     or (kind == "custom_mesh") != library_custom_mesh):
            raise ValueError("Object kind does not match its library entry")
        light = kind == "light" or library_light
        plume = kind == "plume" or library_plume
        fog_vol = kind == "fog_volume" or library_fog
        custom_mesh = kind == "custom_mesh" or library_custom_mesh
        uid = _uint(_attr(obj, "uid", 0) or index + 1, "uid")
        if not uid or uid in seen_uids:
            raise ValueError("Object uids must be distinct and non-zero")
        seen_uids.add(uid)
        position = _vec(_attr(obj, "position", (0.0, 0.0, 0.0)), "position")
        angles = _vec(_attr(obj, "angles", (0.0, 0.0, 0.0)), "angles")
        if any(abs(v) > POSITION_LIMIT for v in position) \
                or any(abs(v) > ANGLE_LIMIT for v in angles):
            raise ValueError("Object transform is outside the reviewed range")
        scale = _finite(_attr(obj, "scale", 1.0), SCALE_MIN, SCALE_MAX, "scale")
        color = _color(_attr(obj, "color", DEFAULT_COLOR))
        intensity = _finite(_attr(obj, "intensity", DEFAULT_INTENSITY), 0.0,
                            4.0 if fog_vol else 100.0, "intensity")
        radius = _finite(_attr(obj, "radius", DEFAULT_RADIUS), 16.0, 16384.0, "radius")
        if fog_vol:
            inner = _finite(_attr(obj, "inner_cone", 1.0), 0.05, 20.0, "fog extent y ratio")
            outer = _finite(_attr(obj, "outer_cone", 0.5), 0.05, 20.0, "fog extent z ratio")
        else:
            inner = _finite(_attr(obj, "inner_cone", DEFAULT_INNER_CONE), 0.0, 89.0,
                            "inner cone")
            outer = _finite(_attr(obj, "outer_cone", DEFAULT_OUTER_CONE), 1.0, 89.5,
                            "outer cone")
            if outer < inner:
                raise ValueError("Object outer cone must be at least its inner cone")
        softness = _finite(_attr(obj, "softness", 0.0), 0.0, 1.0, "softness")
        light_type = _attr(obj, "light_type", "spot")
        if light_type not in LIGHT_TYPE_IDS:
            raise ValueError("Object light type is unknown")
        model = _attr(obj, "model", "") or ""
        if (light or plume or fog_vol or custom_mesh) and model:
            raise ValueError("A light, plume, fog volume or custom mesh cannot name a stock model")
        if model:
            _model(model)
        name = str(_attr(obj, "name", "") or "")
        SCENE_SANDBOX_ROW.pack_into(
            data, offset, uid, scene_row_flags(obj), _OBJECT_INDEX[library_id],
            LIGHT_TYPE_IDS[light_type], *position, *angles, scale, *color,
            intensity, radius, inner, outer, model.encode("utf-8"),
            _text(name, SCENE_SANDBOX_NAME_BYTES, "name"),
            softness if light or plume or fog_vol else 0.0)
        offset += SCENE_SANDBOX_ROW.size
    return bytes(data)


def unpack_sandbox(data):
    if len(data) != SCENE_SANDBOX.size:
        raise ValueError("Scene sandbox block returned the wrong size")
    if not any(data):
        return None
    (magic, sequence, abi, flags, count, selected, capacity, reserved,
     cache_dir) = SCENE_SANDBOX_HEADER.unpack_from(data)
    if (magic != SCENE_SANDBOX_MAGIC or abi != SCENE_SANDBOX_ABI or sequence & 1
            or flags & ~SCENE_SANDBOX_FLAGS or count > MAX_OBJECTS
            or capacity != MAX_OBJECTS or reserved
            or (selected != SCENE_SANDBOX_ALL_SELECTED and selected >= count)):
        raise ValueError("Scene sandbox block does not match this build")
    rows = []
    offset = SCENE_SANDBOX_HEADER.size
    for _index in range(count):
        values = SCENE_SANDBOX_ROW.unpack_from(data, offset)
        uid, row_flags, library_index, light_type = values[:4]
        row_flags &= ~SCENE_SANDBOX_ROW_FLAG_RETIRED_LIGHT_MODE
        allowed_flags = SCENE_SANDBOX_ROW_FLAGS | (
            SCENE_SANDBOX_ROW_FOG_HEIGHT_MASK
            if row_flags & SCENE_SANDBOX_ROW_FLAG_FOG_VOLUME else 0)
        if not uid or row_flags & ~allowed_flags \
                or library_index >= len(OBJECT_IDS) or light_type >= len(LIGHT_TYPES):
            raise ValueError("Scene sandbox row is invalid")
        position, angles = values[4:7], values[7:10]
        scale = values[10]
        color = values[11:14]
        intensity, radius, inner, outer = values[14:18]
        model = values[18].split(b"\0", 1)[0].decode("utf-8", errors="replace")
        name = values[19].split(b"\0", 1)[0].decode("utf-8", errors="replace")
        softness = values[20]
        if not all(math.isfinite(value) for value in
                   (*position, *angles, scale, *color, intensity, radius, inner, outer,
                    softness)):
            raise ValueError("Scene sandbox row contains a non-finite value")
        if not 0.0 <= softness <= 1.0:
            raise ValueError("Scene sandbox row softness is out of range")
        rows.append({"uid": uid, "flags": row_flags, "library_index": library_index,
                     "library_id": OBJECT_IDS[library_index], "light_type": light_type,
                     "position": position, "angles": angles, "scale": scale,
                     "color": color, "intensity": intensity, "radius": radius,
                     "inner_cone": inner, "outer_cone": outer, "model": model,
                     "name": name, "softness": softness})
        offset += SCENE_SANDBOX_ROW.size
    return {"sequence": sequence, "abi": abi,
            "active": bool(flags & SCENE_SANDBOX_FLAG_ACTIVE),
            "prewarmed": bool(flags & SCENE_SANDBOX_FLAG_THUMBS),
            "count": count, "selected": -1 if selected == SCENE_SANDBOX_ALL_SELECTED
            else selected, "capacity": capacity,
            "cache_dir": cache_dir.split(b"\0", 1)[0].decode("utf-8", errors="replace"),
            "objects": rows}


def unpack_sandbox_status(data):
    if len(data) != SCENE_SANDBOX_STATUS.size:
        raise ValueError("Scene sandbox status block returned the wrong size")
    if not any(data):
        return None
    fields = SCENE_SANDBOX_STATUS.unpack(data)
    magic, sequence, abi = fields[0], fields[1], fields[2]
    if magic != SCENE_SANDBOX_STATUS_MAGIC or abi != SCENE_SANDBOX_STATUS_ABI or (sequence & 1):
        raise ValueError("Scene sandbox status block does not match this build")
    return {
        "sequence": sequence,
        "available": bool(fields[3]),
        "world_ready": bool(fields[4]),
        "spawned_props": fields[5],
        "spawned_lights": fields[6],
        "loading_models": fields[7],
        "failed_models": fields[8],
        "pending_items": fields[9],
        "rejected_rows": fields[10],
        "world_generation": fields[11],
        "last_error": fields[12],
        "ticks": fields[13],
        "model_cache_entries": fields[14],
        "last_owner_handle": fields[15],
        "rigged_characters": fields[16],
        "world_ptr": fields[17],
        "last_error_text": fields[18].split(b"\0", 1)[0].decode("utf-8", errors="replace"),
    }


def pack_config(sequence, objects, *, active=False, preview=False, selected=-1,
                distance=DISTANCE_DEFAULT):
    sequence = _uint(sequence, "sequence")
    if not isinstance(objects, (list, tuple)) or len(objects) > MAX_OBJECTS:
        raise ValueError(f"At most {MAX_OBJECTS} objects can be placed")
    flags = (int(bool(active)) | (int(bool(preview)) << 1))
    if not -1 <= selected < max(1, len(objects)):
        raise ValueError("Selected object is out of range")
    distance = _finite(distance, DISTANCE_MIN, DISTANCE_MAX, "aim distance")

    data = bytearray(OBJECT_CONFIG.size)
    OBJECT_CONFIG_HEADER.pack_into(data, 0, OBJECT_CONFIG_MAGIC, sequence,
                                   OBJECT_CONFIG_ABI, flags, len(objects), int(selected), 0)
    OBJECT_CONFIG_DISTANCE.pack_into(data, OBJECT_CONFIG_HEADER.size, distance)
    offset = OBJECT_CONFIG_HEADER.size + OBJECT_CONFIG_DISTANCE.size
    for obj in objects:
        library_id = obj.library_id if hasattr(obj, "library_id") else obj["library_id"]
        if library_id not in _OBJECT_INDEX:
            raise ValueError("Object names an entry outside the library")
        model = (obj.model if hasattr(obj, "model") else obj.get("model", "")) or ""
        token = model_token(model) if model else 0
        position = obj.position if hasattr(obj, "position") else obj["position"]
        angles = obj.angles if hasattr(obj, "angles") else obj["angles"]
        scale = obj.scale if hasattr(obj, "scale") else obj["scale"]
        values = _vec(position, "position") + _vec(angles, "angles")
        if any(abs(v) > POSITION_LIMIT for v in values[:3]) or any(abs(v) > ANGLE_LIMIT for v in values[3:]):
            raise ValueError("Object transform is outside the reviewed range")
        if isinstance(scale, bool) or not isinstance(scale, (int, float)) \
                or not math.isfinite(scale) or not SCALE_MIN <= scale <= SCALE_MAX:
            raise ValueError("Object scale is outside the reviewed range")
        OBJECT_ROW.pack_into(data, offset, _OBJECT_INDEX[library_id], token, *values, float(scale))
        offset += OBJECT_ROW.size
    return bytes(data)


def unpack_status(data):
    if len(data) != OBJECT_STATUS.size:
        raise ValueError("Native object status returned the wrong size")
    if not any(data):
        return None
    magic, sequence, abi, flags, active, selected, error = OBJECT_STATUS.unpack(data)
    if (magic != OBJECT_STATUS_MAGIC or abi != OBJECT_STATUS_ABI or sequence & 1
            or flags & ~OBJECT_STATUS_FLAGS):
        raise ValueError("Native object status does not match this build")
    if active > MAX_OBJECTS or not -1 <= selected < MAX_OBJECTS:
        raise ValueError("Native object status has an out-of-range index")
    return {"sequence": sequence, "available": bool(flags & 1), "active": bool(flags & 2),
            "preview": bool(flags & 4), "active_count": active, "selected": selected,
            "error": error}


def _uint(value, name):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF:
        raise ValueError(f"Invalid object {name}")
    return value


def _finite(value, low, high, name):
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"Object {name} is outside the reviewed range")
    return float(value)


def _vec(value, name):
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"Object {name} must be three numbers")
    result = []
    for item in value:
        if isinstance(item, bool) or not isinstance(item, (int, float)) or not math.isfinite(item):
            raise ValueError(f"Object {name} must be three finite numbers")
        result.append(float(item))
    return result


def _color(value):
    result = []
    for item in _vec(value, "color"):
        if not 0.0 <= item <= 1.0:
            raise ValueError("Object color must be between 0 and 1")
        result.append(item)
    return result


def _attr(obj, name, default):
    return getattr(obj, name, default) if hasattr(obj, name) else obj.get(name, default)


def _truth(obj, name, default):
    value = _attr(obj, name, default)
    if type(value) is not bool:
        raise ValueError(f"Object {name.replace('_', ' ')} must be true or false")
    return value


def _model(value):
    if not isinstance(value, str) or not value.casefold().endswith(".vmdl_c") \
            or not value.casefold().startswith("models/") \
            or "\\" in value or "\0" in value or value.startswith("/") \
            or ".." in value.split("/"):
        raise ValueError("Object model must be a stock .vmdl_c path")
    raw = value.encode("utf-8")
    if len(raw) >= SCENE_SANDBOX_MODEL_BYTES:
        raise ValueError("Object model path is too long for the scene sandbox row")
    return raw


def _text(value, capacity, label, *, truncate=True):
    """UTF-8 text in a NUL-terminated field; ``str`` is never split mid-codepoint."""
    raw = str(value).replace("\0", "").encode("utf-8")
    if len(raw) >= capacity:
        if not truncate:
            raise ValueError(f"Object {label} is too long for the scene sandbox row")
        raw = raw[:capacity - 1].decode("utf-8", errors="ignore").encode("utf-8")
    return raw
