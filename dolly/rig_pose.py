"""Riggable-character pose record: quick controls and sparse bone overrides.

A placed character carries an optional ``rig_pose``::

    {"preset": "idle",
     "controls": {"head_yaw": 25.0, "elbow_l": 90.0},
     "bones": {"9a3c12ef": [pitch, yaw, roll]}}

``preset`` is the Rig drawer's Posed | Bind mode. ``"idle"`` is Posed: the
character's active pose, built on the hero's bundled stand-idle base
(assets/rig_presets: frame 0 of its own stand-idle clip, extracted offline
from Deadlock's pak01_dir.vpk; the bind skeleton on a model without one)
with every clip, control, override, Root, limb IK, hands / face / extras and
cloth applied. ``"bind"`` is Bind: a non-destructive preview of
the raw rest rig with none of those applied and none of them cleared, so
switching back to Posed shows everything again. Toggling Bind stores
``"preset": "bind"`` explicitly, so the mode survives save and reload. A
pose with no preset is Bind too; on load (``upgrade_legacy``) a saved shot
from before Posed | Bind that has no preset but carries authored layers
(old builds applied them on the bind skeleton) becomes Posed, so it never
collapses into a raw T-pose. Posed travels as one DLYRIG01 row
(``PRESET_KEY``) however many bones it moves; Bind sends none. Newly placed
characters start in Posed.

Optional ``root_pos`` (x, y, z model units, within +/-2048) and ``root_rot``
(pitch, yaw, roll degrees, within +/-180) are the animator's Root: a
rig-local offset of the whole skeleton on top of the object's transform
(the object itself never moves). Game clips never drive it; it is keyed on
the Anim timeline with the other pose layers. Each is omitted at zero, so
older shots load unchanged, and costs one DLYRIG01 row (``ROOT_POS_KEY`` /
``ROOT_ROT_KEY``) otherwise. Resetting the pose clears it; freezing a clip
keeps it.

``controls`` are the Easy-tier sliders (degrees, clamped to each control's
range). ``bones`` are Deep-tier overrides keyed by the bone key the native
runtime derives from the skeleton's bone name (FNV-1a 32 over the lowercased
name with bit 31 set, as 8 lowercase hex digits), so the editor never needs
the model's skeleton to store a pose and a key stays valid for every build
that keeps the bone's name.

Angles are rotations about the character's model axes (+X forward, +Y left,
+Z up) at the bone pivot: positive pitch leans forward, positive yaw turns
left. The native solver (``native/src/dolly_rig_pose.cpp``) owns the meaning;
this module owns validation, clamping, editing and the DLYRIG01 rows.

An optional ``clip`` plays one of Deadlock's AnimGraph2 animation clips under
the controls and overrides::

    "clip": {"path": "models/heroes_wip/abrams/clips/x.vnmclip_c",
             "clip_id": 1234567890, "time": 0.0, "speed": 1.0,
             "loop": true, "in_place": true, "paused": false}

``path`` is the stock clip path (kept so saved shots stay readable);
``clip_id`` is FNV-1a 32 of the lowercase path, the id the native clip index
uses, and is re-derived from ``path`` whenever a path is stored. ``time`` is
the start (playing) or held (paused) time in seconds, ``speed`` 0.25..2.0 in
0.01 steps. The key is omitted when no clip plays, so older shots load
unchanged. It costs one DLYRIG01 row (``CLIP_KEY``), packed NaN-proof: the
32-bit id travels as two exact small integers, never bit-cast into a float.

An optional ``cloth`` record tunes the character's secondary motion (coat,
hair and chain drape, native ``dolly_rig_cloth.cpp``)::

    "cloth": {"enabled": true, "freeze": false, "tails": false, "stiffness": 0.45,
              "damping": 0.65, "gravity": 0.55, "wind": 0.5}

``tails`` (default off, may be omitted) lets anatomical tails (``tail_N``,
Calico's ``cat_tail_N``) join the simulation, muscle-stiff and damped; off
they keep exactly the pose (Extras -> Tail) and the clip.

Stiffness and damping are 0..1, gravity and wind 0..2, all in 0.01 steps.
It is omitted while every value is at its default (drape on, not frozen),
so older shots load unchanged, and costs one DLYRIG01 row (``CLOTH_KEY``)
otherwise. Resetting the pose keeps it.

Optional ``hands``, ``face``, ``extras`` and ``face_expr`` blocks hold the
character's hand shapes, eyes and expression, hero extras (Krill, wings,
tail) and the facial expression preset with its fine-tune sliders::

    "hands": {"preset_r": "fist", "curl_r": 100, "thumb_r": 90},
    "face": {"look_at": true, "head_follow": 30, "smile": 40},
    "extras": {"wing_fold": 60, "tail_curl": -25},
    "face_expr": {"preset": "happy", "strength": 100, "squint": 20}

Every control is a whole number in its range (``DETAILS``): percentages,
or degrees for ``eye_yaw``, ``eye_pitch``, ``krill_yaw`` and
``krill_pitch``. A hand preset (relax, fist, grip, point, open) sets the
absolute finger shape that curl, spread and thumb then fine-tune;
``look_at`` makes the eyes follow the viewport camera. A face preset
(happy, angry, sad, surprised, smirk, focused, shout, wink) is scaled by
``strength`` and the face sliders add on top of it. Zero values are
omitted and an all-zero block is dropped, so older shots load unchanged;
each non-default block costs one DLYRIG01 row (``DETAIL_KEY``). Resetting
the pose clears them; freezing a clip keeps them.

An optional ``ik`` block pins limbs with the native two-bone limb IK and
moves the pelvis (``dolly_rig_ik.cpp``)::

    "ik": {"pelvis_z": -16.0,
           "leg_l": {"target": [-10.806, 8.61, 8.7787], "roll": -3.7},
           "leg_r": {"target": [-0.8558, -10.9472, 8.7774], "roll": 10.1}}

Each enabled limb (``arm_l``, ``arm_r``, ``leg_l``, ``leg_r``) holds its hand
or ankle target in the character's model space (+X forward, +Y left, +Z up,
units at scale 1, 0.0001 steps, within +/-4096) and a ``roll`` in degrees
(-120..120, 0.1 steps) that turns the elbow or knee about the limb. A limb
that is off is omitted; ``pelvis_z`` (-40..40 u, 0.1 steps) lifts or lowers
the pelvis before the limbs solve and is omitted at 0. ``"stretch": true``
lets pinned legs lengthen (up to 1.35x) to stay on a distant target; it is
omitted while false (Lock to limit: a soft 99.6% of the natural length). The
block is omitted when nothing is on, so older shots load unchanged; each
enabled limb costs one DLYRIG01 row (``IK_KEY``), and a non-zero pelvis or
the stretch flag one meta row (value[2] carries ``IK_FLAG_STRETCH``). Resetting the pose clears
it; freezing a clip keeps it (the limbs stay pinned over the frozen frame).

An optional ``mesh_group_mask`` picks the character's bodygroups: bit ``i``
shows the model's mesh group ``i`` (its ``m_meshGroups`` order), 0..2^64-1.
It is omitted while the character shows its model default, so older shots
load unchanged; a picked mask costs one DLYRIG01 row (``MESH_KEY``). Resetting
or freezing the pose keeps it (it is the character's look, not its pose).

Pure: no I/O, no engine access.
"""
from __future__ import annotations

import math
import re

# Order is the wire control id (native rig::Control); never reorder.
CONTROLS = (
    ("head_pitch", "Head pitch", -60.0, 60.0),
    ("head_yaw", "Head yaw", -80.0, 80.0),
    ("spine_bend", "Spine bend", -45.0, 60.0),
    ("spine_twist", "Spine twist", -60.0, 60.0),
    ("arm_l_raise", "L arm raise", -30.0, 160.0),
    ("arm_l_swing", "L arm swing", -80.0, 170.0),
    ("arm_r_raise", "R arm raise", -30.0, 160.0),
    ("arm_r_swing", "R arm swing", -80.0, 170.0),
    ("elbow_l", "L elbow bend", 0.0, 150.0),
    ("elbow_r", "R elbow bend", 0.0, 150.0),
    ("leg_l_stride", "L leg stride", -60.0, 100.0),
    ("leg_r_stride", "R leg stride", -60.0, 100.0),
    ("knee_l", "L knee bend", 0.0, 150.0),
    ("knee_r", "R knee bend", 0.0, 150.0),
    ("head_roll", "Head roll", -45.0, 45.0),
    ("spine_lean", "Spine lean", -35.0, 35.0),
)
CONTROL_IDS = tuple(row[0] for row in CONTROLS)
CONTROL_INDEX = {name: index for index, name in enumerate(CONTROL_IDS)}
CONTROL_RANGES = {row[0]: (row[2], row[3]) for row in CONTROLS}

BONE_ANGLE_LIMIT = 180.0
BONE_KEY_BIT = 0x80000000
# Base presets in native rig::Preset order (the wire value); "bind" is the
# default and is never stored.
PRESETS = ("bind", "idle")
PRESET_KEY = 0x100
# The Rig drawer's Posed | Bind labels for each preset id.
PRESET_LABELS = {"bind": "Bind", "idle": "Posed"}
POSED = "idle"
# One row per character with a clip (native rig::kClipKey).
CLIP_KEY = 0x101
CLIP_FLAG_LOOP = 1
CLIP_FLAG_IN_PLACE = 2
CLIP_FLAG_PAUSED = 4
CLIP_SPEED_RANGE = (0.25, 2.0)
CLIP_MAX_TIME = 3600.0
CLIP_FIELDS = ("path", "clip_id", "time", "speed", "loop", "in_place", "paused")
_CLIP_PATH_RE = re.compile(r"^[a-z0-9_./+\-]+\.vnmclip_c$")
# One row per character whose secondary motion differs from the defaults
# (native rig::kClothKey): flags, then two amounts per value, each in 0.01
# steps packed as exact integers.
CLOTH_KEY = 0x102
CLOTH_FLAG_ENABLED = 1
CLOTH_FLAG_FREEZE = 2
CLOTH_FLAG_TAILS = 4
CLOTH_FLAGS = ("enabled", "freeze", "tails")
CLOTH_DEFAULTS = {"enabled": True, "freeze": False, "tails": False, "stiffness": 0.45,
                  "damping": 0.65, "gravity": 0.55, "wind": 0.5}
CLOTH_RANGES = {"stiffness": (0.0, 1.0), "damping": (0.0, 1.0), "gravity": (0.0, 2.0),
                "wind": (0.0, 2.0)}
CLOTH_FIELDS = tuple(CLOTH_DEFAULTS)
# Hands / face / extras (native rig::Detail): the wire order is the tuple
# order, eight per group; never reorder. (id, group, low, high).
DETAIL_KEY = 0x103
DETAIL_BIAS = 128
DETAIL_GROUPS = ("hands", "face", "extras", "face_expr", "face_lr")
DETAILS = (
    ("preset_l", "hands", 0, 5), ("curl_l", "hands", -30, 100),
    ("spread_l", "hands", -30, 100), ("thumb_l", "hands", -50, 100),
    ("preset_r", "hands", 0, 5), ("curl_r", "hands", -30, 100),
    ("spread_r", "hands", -30, 100), ("thumb_r", "hands", -50, 100),
    ("look_at", "face", 0, 1), ("head_follow", "face", 0, 60),
    ("eye_yaw", "face", -40, 40), ("eye_pitch", "face", -30, 30),
    ("blink", "face", 0, 100), ("smile", "face", -100, 100),
    ("brows", "face", -100, 100), ("jaw", "face", 0, 100),
    ("krill_yaw", "extras", -60, 60), ("krill_pitch", "extras", -45, 45),
    ("krill_arms", "extras", -100, 100), ("krill_bend", "extras", -100, 100),
    ("wing_flap", "extras", -100, 100), ("wing_fold", "extras", 0, 100),
    ("tail_curl", "extras", -100, 100), ("tail_sway", "extras", -100, 100),
    ("preset", "face_expr", 0, 8), ("strength", "face_expr", 0, 100),
    ("squint", "face_expr", -100, 100), ("sneer", "face_expr", 0, 100),
    ("pucker", "face_expr", -100, 100), ("brow_tilt", "face_expr", -100, 100),
    ("jaw_side", "face_expr", -100, 100), ("tongue", "face_expr", 0, 100),
    # face_lr (Face Capture): left-minus-right halves on top of the symmetric
    # face sliders (+ left, - right), the sided cheeks, upper lip raise (-
    # press) and lower lip depress (- chin raise).
    ("blink_delta", "face_lr", -100, 100), ("smile_delta", "face_lr", -100, 100),
    ("brows_delta", "face_lr", -100, 100), ("squint_delta", "face_lr", -100, 100),
    ("cheek_l", "face_lr", 0, 100), ("cheek_r", "face_lr", 0, 100),
    ("upper_lip", "face_lr", -100, 100), ("lower_lip", "face_lr", -100, 100),
)
DETAIL_IDS = tuple(row[0] for row in DETAILS)
DETAIL_RANGES = {row[0]: (row[2], row[3]) for row in DETAILS}
GROUP_DETAILS = {group: tuple(row[0] for row in DETAILS if row[1] == group)
                 for group in DETAIL_GROUPS}
# Hand presets by wire value (0 none: curl, spread and thumb nudge the bind
# fingers) and the (curl, spread, thumb) each one sets.
HAND_PRESETS = ("none", "relax", "fist", "grip", "point", "open")
HAND_PRESET_SHAPES = {"relax": (35, 10, 20), "fist": (100, 0, 90), "grip": (70, 0, 60),
                      "point": (100, 0, 85), "open": (-15, 70, -30)}
_PRESET_DETAILS = ("preset_l", "preset_r")
# Face expression presets by wire value (native rig::FacePreset; 0 none).
FACE_PRESETS = ("none", "happy", "angry", "sad", "surprised", "smirk", "focused", "shout",
                "wink")
FACE_PRESET_LABELS = ("", "Happy", "Angry", "Sad", "Surprised", "Smirk", "Focused", "Shout",
                      "Wink")
# Limb IK (native rig::Limb order; the wire part id). Row kind IK_KEY in the
# low 16 bits of the key, the part in bits 16..18 and the roll in tenths of a
# degree plus 1200 in bits 19..30.
IK_KEY = 0x104
IK_LIMBS = ("arm_l", "arm_r", "leg_l", "leg_r")
IK_LIMB_LABELS = ("L Arm", "R Arm", "L Leg", "R Leg")
IK_PELVIS_PART = 4
IK_ROLL_LIMIT = 120.0
IK_PELVIS_LIMIT = 40.0
IK_TARGET_LIMIT = 4096.0
IK_FIELDS = (*IK_LIMBS, "pelvis_z", "stretch")
IK_FLAG_STRETCH = 1
IK_STRETCH_MAX = 1.35
# Bodygroups (row kind MESH_KEY): the 64-bit mask as three exact integers
# below 2^24, the last carrying MESH_VALID so a zero mask is not "no row".
MESH_KEY = 0x105
MESH_VALID = 1 << 16
MESH_MASK_MAX = (1 << 64) - 1
# Attached props (row kind ATTACH_KEY, on the prop's own uid): the parent
# character's uid and the attach point (native rig::AttachPoint order), or any
# bone of the parent's skeleton: point ATTACH_BONE_POINT with the bone key's
# bits 24..30 in key bits 24..30 and its low 24 bits as the exact value[2].
# A saved any-bone target is the key text ("9a3c12ef", like ``bones``).
ATTACH_KEY = 0x106
ATTACH_POINTS = ("hand_R", "hand_L", "head", "pelvis", "chest")
ATTACH_BONE_POINT = len(ATTACH_POINTS)
MAX_BONES_PER_OBJECT = 64
# Look at target (rows LOOK_TARGET_KEY / LOOK_POINT_KEY, native
# rig::kLookTargetKey / kLookPointKey): where the eyes and head aim while the
# face's Look at is on. Absent is the viewport camera (every older shot);
# ``{"mode": "object", "uid": n}`` aims at a placed object (value[0] = 1, the
# uid as two exact 16-bit halves in value[1] / value[2]); ``{"mode": "point",
# "pos": [x, y, z]}`` aims at a world point (value[0] = 2, value[1..2] = 0,
# then one LOOK_POINT_KEY row holding x, y, z).
LOOK_TARGET_KEY = 0x107
LOOK_POINT_KEY = 0x108
# The animator's Root (native rig::kRootPositionKey / kRootRotationKey).
ROOT_POS_KEY = 0x109
ROOT_ROT_KEY = 0x10A
ROOT_POS_LIMIT = 2048.0
ROOT_ROT_LIMIT = 180.0
ROOT_FIELDS = ("root_pos", "root_rot")
LOOK_TARGET_MODES = ("camera", "object", "point")
LOOK_POINT_LIMIT = 1_000_000.0
# DLYRIG01 capacity shared by every placed object (ABI 2, its own rig page).
MAX_WIRE_ROWS = 512

_KEY_RE = re.compile(r"^[0-9a-f]{8}$")

# Models with a bundled idle preset (native kIdlePresets); a new character of
# one of these spawns in its Idle pose.
# --- generated by tools/rig_presets.py header: models with an idle preset ---
IDLE_PRESET_MODELS = frozenset((
    "models/heroes_staging/archer/archer.vmdl",
    "models/heroes_staging/astro/astro.vmdl",
    "models/heroes_staging/bebop/bebop.vmdl",
    "models/heroes_staging/chrono/chrono.vmdl",
    "models/heroes_staging/digger/digger.vmdl",
    "models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner.vmdl",
    "models/heroes_staging/haze/haze.vmdl",
    "models/heroes_staging/hornet_v3/hornet.vmdl",
    "models/heroes_staging/kelvin_v2/kelvin.vmdl",
    "models/heroes_staging/magician_v2/magician.vmdl",
    "models/heroes_staging/mirage_v2/mirage.vmdl",
    "models/heroes_staging/nano/nano_v2/nano.vmdl",
    "models/heroes_staging/shiv/shiv.vmdl",
    "models/heroes_staging/viper/viper.vmdl",
    "models/heroes_staging/viscous/viscous.vmdl",
    "models/heroes_staging/warden/warden.vmdl",
    "models/heroes_staging/yamato_v2/yamato.vmdl",
    "models/heroes_wip/abrams/abrams.vmdl",
    "models/heroes_wip/artist/artist.vmdl",
    "models/heroes_wip/baba/baba.vmdl",
    "models/heroes_wip/bookworm/bookworm.vmdl",
    "models/heroes_wip/chessmaster/chessmaster.vmdl",
    "models/heroes_wip/deadpack/deadpack.vmdl",
    "models/heroes_wip/doorman_v2/doorman.vmdl",
    "models/heroes_wip/drifter/drifter.vmdl",
    "models/heroes_wip/dynamo/dynamo.vmdl",
    "models/heroes_wip/familiar/familiar_wip.vmdl",
    "models/heroes_wip/fencer/fencer.vmdl",
    "models/heroes_wip/frank/frank.vmdl",
    "models/heroes_wip/geist/geist.vmdl",
    "models/heroes_wip/inferno/inferno.vmdl",
    "models/heroes_wip/ivy/ivy.vmdl",
    "models/heroes_wip/lash/lash.vmdl",
    "models/heroes_wip/mcginnis/mcginnis.vmdl",
    "models/heroes_wip/necro/necro.vmdl",
    "models/heroes_wip/nurse/nurse.vmdl",
    "models/heroes_wip/pocket/pocket.vmdl",
    "models/heroes_wip/priest/priest.vmdl",
    "models/heroes_wip/punkgoat/punkgoat.vmdl",
    "models/heroes_wip/ratking/ratking.vmdl",
    "models/heroes_wip/unicorn/unicorn.vmdl",
    "models/heroes_wip/vampirebat/vampirebat.vmdl",
    "models/heroes_wip/werewolf/transform/werewolf_transform.vmdl",
    "models/heroes_wip/werewolf/werewolf.vmdl",
    "models/heroes_wip/wraith/wraith.vmdl",
    "models/npc/boss_tier_01_brazier_guardian/boss_tier_01_brazier_guardian.vmdl",
    "models/npc/boss_tier_02_sun_walker_v2/boss_tier_02_sun_walker.vmdl",
    "models/npc/midboss/midboss.vmdl",
    "models/npc/patron_amber/patron_amber.vmdl",
    "models/npc/patron_sapphire/patron_sapphire.vmdl",
    "models/npc_units/troopers/amber_medic_01/amber_medic_01.vmdl",
    "models/npc_units/troopers/amber_trooper_01/amber_trooper_01.vmdl",
    "models/npc_units/troopers/amber_trooper_01_melee/amber_trooper_01_melee.vmdl",
    "models/npc_units/troopers/sapphire_medic_01/sapphire_medic_01.vmdl",
    "models/npc_units/troopers/sapphire_trooper_01/sapphire_trooper_01.vmdl",
    "models/npc_units/troopers/sapphire_trooper_01_melee/sapphire_trooper_01_melee.vmdl",
))
# --- end of generated idle preset models ---


def bone_key(name: str) -> int:
    """The runtime's key for a bone name (FNV-1a 32 of the lowercased name | bit 31)."""
    if not isinstance(name, str) or not name:
        raise ValueError("A bone name is required")
    value = 2166136261
    for char in name.encode("ascii", errors="strict").lower():
        value ^= char
        value = (value * 16777619) & 0xFFFFFFFF
    return value | BONE_KEY_BIT


def key_text(key: int) -> str:
    if isinstance(key, bool) or not isinstance(key, int) or not 0 <= key <= 0xFFFFFFFF \
            or not key & BONE_KEY_BIT:
        raise ValueError("A bone key must be a 32-bit value with bit 31 set")
    return f"{key:08x}"


def clip_id(path: str) -> int:
    """The native clip index id of a clip path: FNV-1a 32 of the lowercase path."""
    if not isinstance(path, str) or not path:
        raise ValueError("A clip path is required")
    value = 2166136261
    for char in path.encode("ascii", errors="strict").lower():
        value ^= char
        value = (value * 16777619) & 0xFFFFFFFF
    return value


def clip_path(path) -> str:
    """A stock clip path normalized like the native index (lowercase, forward
    slashes); raises for anything that is not a ``.vnmclip_c`` path."""
    if not isinstance(path, str):
        raise ValueError("A clip path must be text")
    text = path.replace("\\", "/").strip().casefold()
    if len(text) > 255 or not _CLIP_PATH_RE.match(text) or ".." in text \
            or text.startswith("/"):
        raise ValueError("A clip must be a stock .vnmclip_c path")
    return text


def _flag(value, default, label):
    if value is None:
        return default
    if not isinstance(value, bool):
        raise ValueError(f"{label} must be true or false")
    return value


def validate_clip(value, label: str = "Rig clip") -> dict:
    """A normalized copy of one clip record (see the module docstring)."""
    if not isinstance(value, dict) or set(value) - set(CLIP_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(CLIP_FIELDS)}")
    result = {}
    if value.get("path") is not None:
        result["path"] = clip_path(value["path"])
        identity = clip_id(result["path"])
    else:
        identity = value.get("clip_id")
        if isinstance(identity, bool) or not isinstance(identity, int) \
                or not 0 < identity <= 0xFFFFFFFF:
            raise ValueError(f"{label} needs a clip path or a 32-bit clip id")
    result["clip_id"] = identity
    time = _finite(value.get("time", 0.0), f"{label} time")
    result["time"] = min(CLIP_MAX_TIME, max(0.0, time))
    speed = _finite(value.get("speed", 1.0), f"{label} speed")
    low, high = CLIP_SPEED_RANGE
    result["speed"] = round(min(high, max(low, speed)), 2)
    result["loop"] = _flag(value.get("loop"), True, f"{label} loop")
    result["in_place"] = _flag(value.get("in_place"), True, f"{label} in place")
    result["paused"] = _flag(value.get("paused"), False, f"{label} paused")
    return result


def clip_flags(clip: dict) -> int:
    return ((CLIP_FLAG_LOOP if clip.get("loop", True) else 0)
            | (CLIP_FLAG_IN_PLACE if clip.get("in_place", True) else 0)
            | (CLIP_FLAG_PAUSED if clip.get("paused", False) else 0))


def encode_clip_row(clip: dict) -> tuple[float, float, float]:
    """The NaN-proof DLYRIG01 values of one validated clip (rig::encode_clip_row)."""
    clip = validate_clip(clip)
    identity = clip["clip_id"]
    centi = int(round(clip["speed"] * 100))
    high = (identity >> 16) | (clip_flags(clip) << 16)
    low = (identity & 0xFFFF) | (centi << 16)
    return float(high), float(low), float(clip["time"])


def decode_clip_row(v0, v1, v2) -> dict:
    """Inverse of ``encode_clip_row``; raises for a row native would reject."""
    for value in (v0, v1, v2):
        if not math.isfinite(value) or value < 0:
            raise ValueError("Rig clip row is not finite")
    if v0 != int(v0) or v1 != int(v1) or v0 >= 1 << 19 or v1 >= 1 << 24 or v2 > CLIP_MAX_TIME:
        raise ValueError("Rig clip row is out of range")
    high, low = int(v0), int(v1)
    flags, centi = high >> 16, low >> 16
    identity = ((high & 0xFFFF) << 16) | (low & 0xFFFF)
    if not identity or not 25 <= centi <= 200 or flags > 7:
        raise ValueError("Rig clip row is out of range")
    return {"clip_id": identity, "time": float(v2), "speed": centi / 100.0,
            "loop": bool(flags & CLIP_FLAG_LOOP), "in_place": bool(flags & CLIP_FLAG_IN_PLACE),
            "paused": bool(flags & CLIP_FLAG_PAUSED)}


def validate_cloth(value, label: str = "Rig cloth") -> dict:
    """A normalized, complete copy of one cloth record (see the module
    docstring); missing fields take their defaults."""
    if value is None:
        return dict(CLOTH_DEFAULTS)
    if not isinstance(value, dict) or set(value) - set(CLOTH_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(CLOTH_FIELDS)}")
    result = {"enabled": _flag(value.get("enabled"), True, f"{label} enabled"),
              "freeze": _flag(value.get("freeze"), False, f"{label} freeze"),
              "tails": _flag(value.get("tails"), False, f"{label} tails")}
    for name, (low, high) in CLOTH_RANGES.items():
        amount = _finite(value.get(name, CLOTH_DEFAULTS[name]), f"{label} {name}")
        result[name] = math.floor(min(high, max(low, amount)) * 100 + 0.5) / 100
    return result


def cloth_is_default(cloth) -> bool:
    return validate_cloth(cloth) == CLOTH_DEFAULTS


def encode_cloth_row(cloth) -> tuple[float, float, float]:
    """The exact-integer DLYRIG01 values of a cloth record (rig::encode_cloth_row)."""
    cloth = validate_cloth(cloth)
    flags = (CLOTH_FLAG_ENABLED if cloth["enabled"] else 0) \
        | (CLOTH_FLAG_FREEZE if cloth["freeze"] else 0) \
        | (CLOTH_FLAG_TAILS if cloth["tails"] else 0)
    centi = {name: int(math.floor(cloth[name] * 100 + 0.5)) for name in CLOTH_RANGES}
    return (float(flags), float(centi["stiffness"] | centi["damping"] << 8),
            float(centi["gravity"] | centi["wind"] << 8))


def decode_cloth_row(v0, v1, v2) -> dict:
    """Inverse of ``encode_cloth_row``; raises for a row native would reject."""
    for value in (v0, v1, v2):
        if not math.isfinite(value) or value < 0 or value != int(value) or value >= 1 << 16:
            raise ValueError("Rig cloth row is out of range")
    flags, first, second = int(v0), int(v1), int(v2)
    stiffness, damping = first & 0xFF, first >> 8
    gravity, wind = second & 0xFF, second >> 8
    if flags > 7 or stiffness > 100 or damping > 100 or gravity > 200 or wind > 200:
        raise ValueError("Rig cloth row is out of range")
    return {"enabled": bool(flags & CLOTH_FLAG_ENABLED), "freeze": bool(flags & CLOTH_FLAG_FREEZE),
            "tails": bool(flags & CLOTH_FLAG_TAILS),
            "stiffness": stiffness / 100, "damping": damping / 100,
            "gravity": gravity / 100, "wind": wind / 100}


def _detail_value(name, value, label):
    """One detail control as its wire integer (presets by name, look_at as a
    flag); raises outside the control's range."""
    if name in _PRESET_DETAILS:
        if isinstance(value, str):
            if value not in HAND_PRESETS:
                raise ValueError(f"{label} must be one of {', '.join(HAND_PRESETS)}")
            return HAND_PRESETS.index(value)
    elif name == "preset":
        if isinstance(value, str):
            if value not in FACE_PRESETS:
                raise ValueError(f"{label} must be one of {', '.join(FACE_PRESETS)}")
            return FACE_PRESETS.index(value)
    elif name == "look_at" and isinstance(value, bool):
        return int(value)
    amount = _finite(value, label)
    low, high = DETAIL_RANGES[name]
    if amount != int(amount) or not low <= amount <= high:
        raise ValueError(f"{label} must be a whole number between {low} and {high}")
    return int(amount)


def _detail_json(name, value):
    if name in _PRESET_DETAILS:
        return HAND_PRESETS[value]
    if name == "preset":
        return FACE_PRESETS[value]
    if name == "look_at":
        return bool(value)
    return value


def validate_details(value, group: str, label: str = "Rig details") -> dict:
    """A normalized copy of one ``hands`` / ``face`` / ``extras`` / ``face_expr`` block: only
    non-zero controls, in wire order (``{}`` when every control is at rest)."""
    if group not in DETAIL_GROUPS:
        raise ValueError("Unknown detail group")
    if value is None:
        return {}
    names = GROUP_DETAILS[group]
    if not isinstance(value, dict) or set(value) - set(names):
        raise ValueError(f"{label} {group} must hold only {', '.join(names)}")
    result = {}
    for name in names:
        if name in value:
            number = _detail_value(name, value[name], f"{label} {name}")
            if number:
                result[name] = _detail_json(name, number)
    return result


def detail_values(pose: dict, group: str) -> list[int]:
    """The eight wire integers of one group of a validated pose."""
    block = (pose or {}).get(group, {})
    return [_detail_value(name, block[name], name) if name in block else 0
            for name in GROUP_DETAILS[group]]


def encode_detail_row(group: str, values) -> tuple[float, float, float]:
    """The exact-integer DLYRIG01 values of one detail group (rig::encode_detail_row)."""
    if group not in DETAIL_GROUPS:
        raise ValueError("Unknown detail group")
    names = GROUP_DETAILS[group]
    values = list(values)
    if len(values) != len(names):
        raise ValueError("A detail group holds eight controls")
    biased = [_detail_value(name, v, name) + DETAIL_BIAS for name, v in zip(names, values)]
    return (float(DETAIL_GROUPS.index(group) | biased[0] << 8 | biased[1] << 16),
            float(biased[2] | biased[3] << 8 | biased[4] << 16),
            float(biased[5] | biased[6] << 8 | biased[7] << 16))


def decode_detail_row(v0, v1, v2) -> tuple[str, dict]:
    """Inverse of ``encode_detail_row``: ``(group, block)``; raises for a row
    native would reject (bad group, out-of-range control, all at rest)."""
    for value in (v0, v1, v2):
        if not math.isfinite(value) or value < 0 or value != int(value) or value >= 1 << 24:
            raise ValueError("Rig detail row is out of range")
    a, b, c = int(v0), int(v1), int(v2)
    if a & 0xFF >= len(DETAIL_GROUPS):
        raise ValueError("Rig detail row names an unknown group")
    group = DETAIL_GROUPS[a & 0xFF]
    biased = (a >> 8 & 0xFF, a >> 16, b & 0xFF, b >> 8 & 0xFF, b >> 16,
              c & 0xFF, c >> 8 & 0xFF, c >> 16)
    raw = {}
    for name, byte in zip(GROUP_DETAILS[group], biased):
        low, high = DETAIL_RANGES[name]
        if not low <= byte - DETAIL_BIAS <= high:
            raise ValueError("Rig detail row is out of range")
        raw[name] = byte - DETAIL_BIAS
    block = validate_details(raw, group)
    if not block:
        raise ValueError("Rig detail row is at rest")
    return group, block


def _tenth(value):
    return math.floor(value * 10 + 0.5) / 10


def ik_roll(value, label: str = "Limb roll") -> float:
    """A limb roll clamped to +/-120 degrees in 0.1 steps."""
    return _tenth(min(IK_ROLL_LIMIT, max(-IK_ROLL_LIMIT, _finite(value, label)))) + 0.0


def ik_pelvis(value, label: str = "Pelvis height") -> float:
    """A pelvis offset clamped to +/-40 units in 0.1 steps."""
    return _tenth(min(IK_PELVIS_LIMIT, max(-IK_PELVIS_LIMIT, _finite(value, label)))) + 0.0


def _ik_target(value, label):
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} target must be x, y and z")
    target = []
    for item in value:
        number = _finite(item, f"{label} target")
        if abs(number) > IK_TARGET_LIMIT:
            raise ValueError(f"{label} target must be within +/-{IK_TARGET_LIMIT:g} units")
        target.append(round(number, 4) + 0.0)
    return target


def validate_ik(value, label: str = "Rig IK") -> dict:
    """A normalized copy of one ``ik`` block (``{}`` when nothing is on): the
    enabled limbs in wire order, then a non-zero ``pelvis_z``."""
    if value is None:
        return {}
    if not isinstance(value, dict) or set(value) - set(IK_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(IK_FIELDS)}")
    result = {}
    for name in IK_LIMBS:
        limb = value.get(name)
        if limb is None:
            continue
        if not isinstance(limb, dict) or set(limb) - {"target", "roll"} or "target" not in limb:
            raise ValueError(f"{label} {name} must hold a target and a roll")
        result[name] = {"target": _ik_target(limb["target"], f"{label} {name}"),
                        "roll": ik_roll(limb.get("roll", 0.0), f"{label} {name} roll")}
    if value.get("pelvis_z") is not None:
        pelvis = ik_pelvis(value["pelvis_z"], f"{label} pelvis height")
        if pelvis:
            result["pelvis_z"] = pelvis
    stretch = value.get("stretch", False)
    if not isinstance(stretch, bool):
        raise ValueError(f"{label} stretch must be true or false")
    if stretch:
        result["stretch"] = True
    return result


def encode_ik_rows(ik) -> list[tuple[int, float, float, float]]:
    """The DLYRIG01 rows of one ``ik`` block (native rig::encode_ik_row)."""
    ik = validate_ik(ik)
    rows = []
    for part, name in enumerate(IK_LIMBS):
        if name in ik:
            tenths = int(math.floor((ik[name]["roll"] + IK_ROLL_LIMIT) * 10 + 0.5))
            rows.append((IK_KEY | part << 16 | tenths << 19, *map(float, ik[name]["target"])))
    if ik.get("pelvis_z") or ik.get("stretch"):
        rows.append((IK_KEY | IK_PELVIS_PART << 16, float(ik.get("pelvis_z", 0.0)), 0.0,
                     float(IK_FLAG_STRETCH) if ik.get("stretch") else 0.0))
    return rows


def is_ik_key(key: int) -> bool:
    return not key & BONE_KEY_BIT and key & 0xFFFF == IK_KEY


def decode_ik_row(key, v0, v1, v2, into: dict) -> dict:
    """Merge one IK row into ``into`` (an ``ik`` block); raises for a row the
    native decoder would reject (a repeated part, a bad roll or value)."""
    if not is_ik_key(key):
        raise ValueError("Not a limb IK row")
    for value in (v0, v1, v2):
        if not math.isfinite(value):
            raise ValueError("Rig IK row is not finite")
    part, tenths = key >> 16 & 7, key >> 19
    if part == IK_PELVIS_PART:
        if tenths or "pelvis_z" in into or "stretch" in into or v1 \
                or v2 not in (0, IK_FLAG_STRETCH) or (not v0 and not v2) \
                or abs(v0) > IK_PELVIS_LIMIT or ik_pelvis(v0) != round(v0, 4):
            raise ValueError("Rig IK pelvis row is out of range")
        if v0:
            into["pelvis_z"] = ik_pelvis(v0)
        if v2:
            into["stretch"] = True
        return into
    if part >= len(IK_LIMBS) or tenths > IK_ROLL_LIMIT * 20 or IK_LIMBS[part] in into:
        raise ValueError("Rig IK row names an unknown or repeated limb")
    if any(abs(v) > IK_TARGET_LIMIT for v in (v0, v1, v2)):
        raise ValueError("Rig IK target is out of range")
    into[IK_LIMBS[part]] = {"target": _ik_target([v0, v1, v2], "Rig IK"),
                            "roll": ik_roll(tenths / 10 - IK_ROLL_LIMIT)}
    return into


def validate_mesh_mask(value, label: str = "Mesh group mask") -> int:
    """A bodygroup mask as an int (0..2^64-1); raises on anything else."""
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= MESH_MASK_MAX:
        raise ValueError(f"{label} must be a whole number from 0 to 2^64-1")
    return value


def encode_mesh_row(mask: int) -> tuple[float, float, float]:
    mask = validate_mesh_mask(mask)
    return (float(mask & 0xFFFFFF), float(mask >> 24 & 0xFFFFFF),
            float(mask >> 48 | MESH_VALID))


def decode_mesh_row(v0, v1, v2) -> int:
    words = []
    for value in (v0, v1, v2):
        if not isinstance(value, (int, float)) or not math.isfinite(value) \
                or value != int(value) or not 0 <= value < 1 << 24:
            raise ValueError("Mesh group row values must be whole numbers below 2^24")
        words.append(int(value))
    if not words[2] & MESH_VALID or words[2] & ~(MESH_VALID | 0xFFFF):
        raise ValueError("Mesh group row is missing its valid flag")
    return words[0] | words[1] << 24 | (words[2] & 0xFFFF) << 48


def validate_look_target(value, label: str = "Look target") -> dict:
    """A normalized look target: ``{}`` for the viewport camera (None, ``{}``
    or mode "camera"), else an object uid or a world point; raises otherwise."""
    if value is None or value == {}:
        return {}
    if not isinstance(value, dict) or value.get("mode") not in LOOK_TARGET_MODES:
        raise ValueError(f"{label} must be the camera, a placed object or a world point")
    mode = value["mode"]
    if mode == "camera":
        if set(value) - {"mode"}:
            raise ValueError(f"{label} camera mode takes no other fields")
        return {}
    if mode == "object":
        uid = value.get("uid")
        if set(value) != {"mode", "uid"} or isinstance(uid, bool) or not isinstance(uid, int) \
                or not 0 < uid <= 0xFFFFFFFF:
            raise ValueError(f"{label} object needs a placed object's uid")
        return {"mode": "object", "uid": uid}
    pos = value.get("pos")
    if set(value) != {"mode", "pos"} or not isinstance(pos, (list, tuple)) or len(pos) != 3:
        raise ValueError(f"{label} point needs x, y and z")
    point = [_finite(v, f"{label} point") for v in pos]
    if any(abs(v) > LOOK_POINT_LIMIT for v in point):
        raise ValueError(f"{label} point is outside the reviewed range")
    return {"mode": "point", "pos": point}


def encode_look_rows(target) -> list[tuple[int, float, float, float]]:
    """The DLYRIG01 rows of a look target (none for the camera)."""
    target = validate_look_target(target)
    if not target:
        return []
    if target["mode"] == "object":
        uid = target["uid"]
        return [(LOOK_TARGET_KEY, 1.0, float(uid & 0xFFFF), float(uid >> 16))]
    x, y, z = (float(v) for v in target["pos"])
    return [(LOOK_TARGET_KEY, 2.0, 0.0, 0.0), (LOOK_POINT_KEY, x, y, z)]


def decode_look_target_row(v0, v1, v2) -> dict:
    """The look target a LOOK_TARGET_KEY row names (a point row still has to
    follow with its coordinates: ``{"mode": "point"}``)."""
    for value in (v0, v1, v2):
        if not isinstance(value, (int, float)) or not math.isfinite(value) \
                or value != int(value) or not 0 <= value <= 0xFFFF:
            raise ValueError("Bad look target row")
    if v0 == 1:
        uid = int(v1) | int(v2) << 16
        if not uid:
            raise ValueError("Bad look target row uid")
        return {"mode": "object", "uid": uid}
    if v0 == 2 and not v1 and not v2:
        return {"mode": "point"}
    raise ValueError("Bad look target row")


def decode_look_point_row(v0, v1, v2) -> list[float]:
    """The x, y, z a LOOK_POINT_KEY row holds."""
    point = [_finite(v, "Look point") for v in (v0, v1, v2)]
    if any(abs(v) > LOOK_POINT_LIMIT for v in point):
        raise ValueError("Look point is outside the reviewed range")
    return point


def look_target_of(pose: dict) -> dict:
    """The pose's look target (``{}`` for the viewport camera)."""
    return dict(validate(pose).get("look_target", {}))


def look_target_uid(pose) -> int:
    """The placed object uid a pose looks at, or 0."""
    target = pose.get("look_target") if isinstance(pose, dict) else None
    if isinstance(target, dict) and target.get("mode") == "object":
        uid = target.get("uid")
        return uid if isinstance(uid, int) and not isinstance(uid, bool) else 0
    return 0


def with_look_target(pose: dict, target) -> dict:
    """A new pose aiming its eyes at ``target`` (None, ``{}`` or camera mode
    for the viewport camera); everything else is kept."""
    result = validate(pose)
    target = validate_look_target(target)
    if target:
        result["look_target"] = target
    else:
        result.pop("look_target", None)
    return validate(result)


def is_attach_bone(point) -> bool:
    """Whether ``point`` is an any-bone attach target (bone key text)."""
    if not isinstance(point, str) or len(point) != 8 or point != point.lower():
        return False
    try:
        key = int(point, 16)
    except ValueError:
        return False
    return bool(key & BONE_KEY_BIT) and key != BONE_KEY_BIT


def valid_attach_target(point) -> bool:
    """A quick socket (``ATTACH_POINTS``) or an any-bone key text."""
    return point in ATTACH_POINTS or is_attach_bone(point)


def encode_attach_row(parent: int, point: str) -> tuple[int, float, float, float]:
    """The DLYRIG01 row that puts a prop on ``parent``'s ``point``: a socket id
    or the key text of any bone."""
    if not valid_attach_target(point):
        raise ValueError("Unknown attach point")
    if isinstance(parent, bool) or not isinstance(parent, int) or not 0 < parent <= 0xFFFFFFFF:
        raise ValueError("An attached prop needs its character's uid")
    if point in ATTACH_POINTS:
        return (ATTACH_KEY | ATTACH_POINTS.index(point) << 16, float(parent & 0xFFFF),
                float(parent >> 16), 0.0)
    bone = int(point, 16)
    return (ATTACH_KEY | ATTACH_BONE_POINT << 16 | (bone >> 24 & 0x7F) << 24,
            float(parent & 0xFFFF), float(parent >> 16), float(bone & 0xFFFFFF))


def is_attach_key(key: int) -> bool:
    return not key & BONE_KEY_BIT and key & 0xFFFF == ATTACH_KEY


def decode_attach_row(key, v0, v1, v2) -> tuple[int, str]:
    """``(parent uid, socket id or bone key text)`` of an attach row."""
    point = key >> 16 & 0xFF
    if not is_attach_key(key):
        raise ValueError("Bad attach row")
    if point == ATTACH_BONE_POINT:
        if not isinstance(v2, (int, float)) or not math.isfinite(v2) or v2 != int(v2) \
                or not 0 <= v2 <= 0xFFFFFF:
            raise ValueError("Bad attach row bone")
        bone = BONE_KEY_BIT | (key >> 24 & 0x7F) << 24 | int(v2)
        if bone == BONE_KEY_BIT:
            raise ValueError("Bad attach row bone")
        target = f"{bone:08x}"
    elif key >> 24 or point >= len(ATTACH_POINTS) or v2 != 0:
        raise ValueError("Bad attach row")
    else:
        target = ATTACH_POINTS[point]
    for value in (v0, v1):
        if not isinstance(value, (int, float)) or not math.isfinite(value) \
                or value != int(value) or not 0 <= value <= 0xFFFF:
            raise ValueError("Bad attach row parent")
    parent = int(v0) | int(v1) << 16
    if not parent:
        raise ValueError("Bad attach row parent")
    return parent, target


# Scene drawer Attachment requests (editor_wire.SANDBOX_ATTACH_ACTIONS): the
# event value packs index + 64 * op + 4096 * parent + 262144 * target, exactly
# like native rig::encode_attach_request. op 0 detach (parent and target 0),
# op 1 attach (target 0..4 a socket, else a bone key with bit 31 set).
ATTACH_OP_DETACH, ATTACH_OP_ATTACH = 0, 1


def encode_attach_request(index: int, op: int, parent: int = 0, target: int = 0) -> int:
    for field in (index, op, parent, target):
        if isinstance(field, bool) or not isinstance(field, int):
            raise ValueError("The attachment request is invalid")
    if not (0 <= index < 64 and 0 <= op < 64 and 0 <= parent < 64 and 0 <= target < (1 << 32)):
        raise ValueError("The attachment request field is out of range")
    request = index + 64 * op + 4096 * parent + 262144 * target
    decode_attach_request(request)
    return request


def decode_attach_request(value) -> tuple[int, int, int, int]:
    """``(index, op, parent index, target)``; raises on anything native refuses."""
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value) or value != int(value) \
            or not 0 <= value < 262144 * (1 << 32):
        raise ValueError("The attachment request is invalid")
    packed = int(value)
    index, op = packed % 64, packed // 64 % 64
    parent, target = packed // 4096 % 64, packed // 262144
    if op == ATTACH_OP_DETACH:
        if parent or target:
            raise ValueError("A detach request carries no parent or target")
    elif op == ATTACH_OP_ATTACH:
        if not (target < len(ATTACH_POINTS)
                or (target & BONE_KEY_BIT and target != BONE_KEY_BIT)) or parent == index:
            raise ValueError("The attachment target is invalid")
    else:
        raise ValueError("Unknown attachment op")
    return index, op, parent, target


def attach_target_text(target: int) -> str:
    """The saved ``attach_bone`` text of a request target."""
    if 0 <= target < len(ATTACH_POINTS):
        return ATTACH_POINTS[target]
    return key_text(target)


def _root_vector(value, limit, label):
    if value is None:
        return [0.0, 0.0, 0.0]
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must hold three numbers")
    result = []
    for item in value:
        number = _finite(item, label)
        if abs(number) > limit:
            raise ValueError(f"{label} must be within +/-{limit:g}")
        result.append(round(number, 4) + 0.0)
    return result


def root_of(pose: dict) -> tuple[list[float], list[float]]:
    """The pose's Root ``(position, rotation)`` (zeros when none is stored)."""
    current = validate(pose)
    return (list(current.get("root_pos", [0.0, 0.0, 0.0])),
            list(current.get("root_rot", [0.0, 0.0, 0.0])))


def with_root(pose: dict, position=None, rotation=None) -> dict:
    """A new pose with the animator's Root set (``None`` keeps that part;
    values are clamped to the Root limits). Everything else is kept."""
    result = validate(pose)
    for name, value, limit in (("root_pos", position, ROOT_POS_LIMIT),
                               ("root_rot", rotation, ROOT_ROT_LIMIT)):
        if value is None:
            continue
        if not isinstance(value, (list, tuple)) or len(value) != 3:
            raise ValueError("The Root needs three numbers")
        clamped = [min(limit, max(-limit, _finite(v, "Root"))) for v in value]
        result[name] = clamped
    return validate(result)


def without_root(pose: dict) -> dict:
    """A new pose with the Root back at (0, 0, 0) / (0, 0, 0)."""
    return with_root(pose, [0.0, 0.0, 0.0], [0.0, 0.0, 0.0])


def _finite(value, label):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def clamp_control(name: str, degrees) -> float:
    if name not in CONTROL_RANGES:
        raise ValueError("Unknown pose control")
    low, high = CONTROL_RANGES[name]
    return min(high, max(low, _finite(degrees, "Pose control")))


def validate(value, label: str = "Rig pose") -> dict:
    """A normalized copy of ``value`` (empty dict for no pose); raises on bad input.

    Zero controls and all-zero bone overrides are dropped, so an untouched
    character saves exactly like a prop.
    """
    if value is None or value == {}:
        return {}
    if not isinstance(value, dict) \
            or set(value) - {"controls", "bones", "preset", "clip", "cloth", "ik",
                             "mesh_group_mask", "look_target", *ROOT_FIELDS, *DETAIL_GROUPS}:
        raise ValueError(f"{label} must hold only a preset, a clip, cloth, hands, face, "
                         "extras, face_expr, ik, mesh_group_mask, look_target, root_pos, "
                         "root_rot, controls and bones")
    preset = value.get("preset", "bind")
    if preset not in PRESETS:
        raise ValueError(f"{label} preset must be one of {', '.join(PRESETS)}")
    controls_in = value.get("controls", {})
    bones_in = value.get("bones", {})
    if not isinstance(controls_in, dict) or not isinstance(bones_in, dict):
        raise ValueError(f"{label} controls and bones must be objects")
    controls = {}
    for name, degrees in controls_in.items():
        if name not in CONTROL_RANGES:
            raise ValueError(f"{label} has an unknown control: {name}")
        degrees = _finite(degrees, f"{label} {name}")
        low, high = CONTROL_RANGES[name]
        if not low <= degrees <= high:
            raise ValueError(f"{label} {name} must be between {low:g} and {high:g}")
        if degrees:
            controls[name] = degrees
    if len(bones_in) > MAX_BONES_PER_OBJECT:
        raise ValueError(f"{label} can override at most {MAX_BONES_PER_OBJECT} bones")
    bones = {}
    for key, angles in bones_in.items():
        if not isinstance(key, str) or not _KEY_RE.match(key) or not int(key, 16) & BONE_KEY_BIT:
            raise ValueError(f"{label} has an invalid bone key")
        if not isinstance(angles, (list, tuple)) or len(angles) != 3:
            raise ValueError(f"{label} bone {key} must be pitch, yaw and roll")
        values = [_finite(v, f"{label} bone {key}") for v in angles]
        if any(abs(v) > BONE_ANGLE_LIMIT for v in values):
            raise ValueError(f"{label} bone angles must be within +/-{BONE_ANGLE_LIMIT:g}")
        if any(values):
            bones[key] = values
    result = {}
    # Posed always travels. Bind travels when stated on a pose that holds
    # anything else (an explicit toggle, so a Bind character with hidden edits
    # saves and reloads as Bind; see upgrade_legacy for saved shots that never
    # stated a preset); a bare Bind is the empty pose, exactly like a prop.
    if preset != "bind":
        result["preset"] = preset
    if value.get("clip") is not None:
        result["clip"] = validate_clip(value["clip"], f"{label} clip")
    if value.get("cloth") is not None:
        cloth = validate_cloth(value["cloth"], f"{label} cloth")
        if cloth != CLOTH_DEFAULTS:
            result["cloth"] = cloth
    for group in DETAIL_GROUPS:
        block = validate_details(value.get(group), group, label)
        if block:
            result[group] = block
    ik = validate_ik(value.get("ik"), f"{label} IK")
    if ik:
        result["ik"] = ik
    if value.get("mesh_group_mask") is not None:
        result["mesh_group_mask"] = validate_mesh_mask(value["mesh_group_mask"],
                                                       f"{label} mesh_group_mask")
    look = validate_look_target(value.get("look_target"), f"{label} look target")
    if look:
        result["look_target"] = look
    for name, limit in (("root_pos", ROOT_POS_LIMIT), ("root_rot", ROOT_ROT_LIMIT)):
        vector = _root_vector(value.get(name), limit, f"{label} {name}")
        if any(vector):
            result[name] = vector
    if controls:
        result["controls"] = {name: controls[name] for name in CONTROL_IDS if name in controls}
    if bones:
        result["bones"] = dict(sorted(bones.items()))
    if preset == "bind" and "preset" in value and result:
        result = {"preset": "bind", **result}
    return result


def wire_rows(pose: dict) -> list[tuple[int, float, float, float]]:
    """``(key, v0, v1, v2)`` DLYRIG01 rows for one validated pose.

    A non-bind preset is a single leading row whatever it moves; a clip is the
    next single row.
    """
    rows = []
    preset = (pose or {}).get("preset", "bind")
    if preset != "bind":
        rows.append((PRESET_KEY, float(PRESETS.index(preset)), 0.0, 0.0))
    if (pose or {}).get("clip"):
        rows.append((CLIP_KEY, *encode_clip_row(pose["clip"])))
    if (pose or {}).get("cloth") and not cloth_is_default(pose["cloth"]):
        rows.append((CLOTH_KEY, *encode_cloth_row(pose["cloth"])))
    for group in DETAIL_GROUPS:
        if (pose or {}).get(group):
            rows.append((DETAIL_KEY, *encode_detail_row(group, detail_values(pose, group))))
    if (pose or {}).get("ik"):
        rows.extend(encode_ik_rows(pose["ik"]))
    if (pose or {}).get("mesh_group_mask") is not None:
        rows.append((MESH_KEY, *encode_mesh_row(pose["mesh_group_mask"])))
    if (pose or {}).get("look_target"):
        rows.extend(encode_look_rows(pose["look_target"]))
    for name, key in (("root_pos", ROOT_POS_KEY), ("root_rot", ROOT_ROT_KEY)):
        vector = (pose or {}).get(name)
        if vector and any(vector):
            rows.append((key, float(vector[0]), float(vector[1]), float(vector[2])))
    for name, degrees in (pose or {}).get("controls", {}).items():
        rows.append((CONTROL_INDEX[name], float(degrees), 0.0, 0.0))
    for key, angles in (pose or {}).get("bones", {}).items():
        rows.append((int(key, 16), float(angles[0]), float(angles[1]), float(angles[2])))
    return rows


def row_count(pose: dict) -> int:
    pose = pose or {}
    preset = 1 if pose.get("preset", "bind") != "bind" else 0
    clip = 1 if pose.get("clip") else 0
    cloth = 1 if pose.get("cloth") and not cloth_is_default(pose["cloth"]) else 0
    details = sum(1 for group in DETAIL_GROUPS if pose.get(group))
    ik = len(validate_ik(pose.get("ik"))) if pose.get("ik") else 0
    mesh = 1 if pose.get("mesh_group_mask") is not None else 0
    look = len(encode_look_rows(pose["look_target"])) if pose.get("look_target") else 0
    root = sum(1 for name in ROOT_FIELDS if pose.get(name) and any(pose[name]))
    return preset + clip + cloth + details + ik + mesh + look + root \
        + len(pose.get("controls", {})) + len(pose.get("bones", {}))


def model_key(model) -> str:
    """A model path as the preset table keys it: lowercase, forward slashes, no
    compiled ``_c`` suffix ("" for anything that is not a model path)."""
    if not isinstance(model, str):
        return ""
    key = model.replace("\\", "/").casefold()
    if key.startswith("models/dolly_stock/"):
        key = "models/" + key[len("models/dolly_stock/"):]
    return key[:-2] if key.endswith(".vmdl_c") else key


def has_idle_preset(model) -> bool:
    """Whether ``model`` (either slash, any case, with or without ``_c``) has a
    bundled idle preset."""
    return model_key(model) in IDLE_PRESET_MODELS


def default_pose(model) -> dict:
    """The rig pose a newly placed character starts in: Posed (its natural
    standing idle when the model has one, never a T-pose preview), so every
    clip and pose edit shows at once. Saved shots without a ``rig_pose``
    still load as Bind."""
    from .object_model import is_character_model  # object_model imports this module
    # Posed for every character: the idle base, else the bind skeleton.
    return {"preset": POSED} if has_idle_preset(model) or is_character_model(model) else {}


# The authored layers a pre-Posed shot could carry on its implicit bind base:
# any one of them in a rig pose saved without a "preset" means the character
# was posed (old builds applied every edit on the bind skeleton).
_AUTHORED_FIELDS = ("controls", "bones", "clip", "ik", "cloth", "look_target",
                    *ROOT_FIELDS, *DETAIL_GROUPS)


def upgrade_legacy(value):
    """A saved shot's ``rig_pose`` brought to the Posed | Bind model.

    Shots from before Posed | Bind stored no ``preset`` for the bind base and
    still applied every control, override, clip, IK, hands / face / extras,
    cloth and Root edit on it. Such a pose (no ``preset`` key, any authored
    layer) loads as Posed (``"idle"``) so it never collapses into a raw
    T-pose. An explicit ``"preset"`` (``"bind"`` included) is kept as is, and
    a pose with nothing authored stays Bind. Returns the normalized pose.
    """
    current = validate(value)
    if isinstance(value, dict) and "preset" not in value \
            and any(current.get(name) for name in _AUTHORED_FIELDS):
        current = {"preset": POSED, **current}
    return validate(current)


def _mode_only(current: dict) -> dict:
    """A pose holding only ``current``'s Posed | Bind mode, stated exactly as
    ``current`` states it (an implicit Bind stays implicit)."""
    return {"preset": current["preset"]} if "preset" in current else {}


def _restate_mode(current: dict, result: dict) -> dict:
    """``result`` with ``current``'s mode stated exactly as ``current`` states
    it. A bare explicit Bind normalizes to ``{}`` on the way, so a pose rebuilt
    from it layer by layer would otherwise come back implicit."""
    rest = {name: value for name, value in result.items() if name != "preset"}
    return validate({**_mode_only(current), **rest})


def preset_of(pose: dict) -> str:
    """The pose's base preset name ("bind" when none is stored)."""
    return validate(pose).get("preset", "bind")


def with_preset(pose: dict, preset: str) -> dict:
    """A new pose with its base preset set; controls and overrides are kept."""
    if preset not in PRESETS:
        raise ValueError("Unknown pose preset")
    result = validate(pose)
    # Bind is stored explicitly, so a character toggled to Bind keeps that
    # mode (and every hidden edit) across save and reload.
    result["preset"] = preset
    return validate(result)


def with_control(pose: dict, name: str, degrees) -> dict:
    """A new pose with one quick control set (clamped); 0 removes it."""
    result = validate(pose)
    controls = dict(result.get("controls", {}))
    value = clamp_control(name, degrees)
    if value:
        controls[name] = value
    else:
        controls.pop(name, None)
    if controls:
        result["controls"] = controls
    else:
        result.pop("controls", None)
    return validate(result)


def with_bone(pose: dict, key: int, angles) -> dict:
    """A new pose with one bone override set (clamped); all-zero removes it."""
    result = validate(pose)
    text = key_text(key)
    if not isinstance(angles, (list, tuple)) or len(angles) != 3:
        raise ValueError("A bone override needs pitch, yaw and roll")
    values = [min(BONE_ANGLE_LIMIT, max(-BONE_ANGLE_LIMIT, _finite(v, "Bone angle")))
              for v in angles]
    bones = dict(result.get("bones", {}))
    if any(values):
        if text not in bones and len(bones) >= MAX_BONES_PER_OBJECT:
            raise ValueError(f"A character can override at most {MAX_BONES_PER_OBJECT} bones")
        bones[text] = values
    else:
        bones.pop(text, None)
    if bones:
        result["bones"] = bones
    else:
        result.pop("bones", None)
    return validate(result)


def without_bone(pose: dict, key: int) -> dict:
    return with_bone(pose, key, (0.0, 0.0, 0.0))


def clip_of(pose: dict) -> dict:
    """The pose's validated clip record, or ``{}`` when no clip plays."""
    return dict(validate(pose).get("clip", {}))


def with_clip(pose: dict, clip) -> dict:
    """A new pose playing ``clip`` (a clip record); ``None`` or ``{}`` stops it.
    The base preset, controls and overrides are kept."""
    result = validate(pose)
    if clip:
        result["clip"] = validate_clip(clip)
    else:
        result.pop("clip", None)
    return validate(result)


def cloth_of(pose: dict) -> dict:
    """The pose's complete cloth settings (the defaults when none are stored)."""
    return validate_cloth(validate(pose).get("cloth"))


def with_cloth(pose: dict, cloth) -> dict:
    """A new pose with its cloth settings replaced (``None`` restores the
    defaults); everything else is kept."""
    result = validate(pose)
    cloth = validate_cloth(cloth)
    if cloth == CLOTH_DEFAULTS:
        result.pop("cloth", None)
    else:
        result["cloth"] = cloth
    return validate(result)


def details_of(pose: dict, group: str) -> dict:
    """One validated ``hands`` / ``face`` / ``extras`` / ``face_expr`` block (``{}`` at rest)."""
    if group not in DETAIL_GROUPS:
        raise ValueError("Unknown detail group")
    return dict(validate(pose).get(group, {}))


def with_details(pose: dict, group: str, values) -> dict:
    """A new pose with one whole detail group replaced: ``values`` is a block
    (``{"curl_r": 40}``; missing controls rest) or the eight wire integers;
    ``None`` or all zero clears it. Everything else is kept."""
    if group not in DETAIL_GROUPS:
        raise ValueError("Unknown detail group")
    result = validate(pose)
    if isinstance(values, (list, tuple)):
        names = GROUP_DETAILS[group]
        if len(values) != len(names):
            raise ValueError("A detail group holds eight controls")
        values = {name: _detail_json(name, _detail_value(name, v, name))
                  for name, v in zip(names, values)}
    block = validate_details(values, group)
    if block:
        result[group] = block
    else:
        result.pop(group, None)
    return validate(result)


def ik_of(pose: dict) -> dict:
    """The pose's validated ``ik`` block (``{}`` when nothing is on)."""
    return dict(validate(pose).get("ik", {}))


def _with_ik(pose: dict, ik: dict) -> dict:
    result = validate(pose)
    ik = validate_ik(ik)
    if ik:
        result["ik"] = ik
    else:
        result.pop("ik", None)
    return validate(result)


def with_ik_limb(pose: dict, limb: str, target=None, roll=0.0) -> dict:
    """A new pose with one limb's IK set (``target`` x, y, z in model space)
    or turned off (``target`` None). Everything else is kept."""
    if limb not in IK_LIMBS:
        raise ValueError("Unknown limb")
    ik = ik_of(pose)
    if target is None:
        ik.pop(limb, None)
    else:
        ik[limb] = {"target": list(target), "roll": roll}
    return _with_ik(pose, ik)


def with_pelvis(pose: dict, pelvis_z) -> dict:
    """A new pose with the pelvis offset set (0 removes it)."""
    ik = ik_of(pose)
    ik["pelvis_z"] = pelvis_z
    return _with_ik(pose, ik)


def with_ik_stretch(pose: dict, stretch: bool) -> dict:
    """A new pose with the legs' Limit (False) / Stretch (True) setting."""
    ik = ik_of(pose)
    if stretch:
        ik["stretch"] = True
    else:
        ik.pop("stretch", None)
    return _with_ik(pose, ik)


def without_ik(pose: dict) -> dict:
    """A new pose with every limb off and the pelvis back at 0."""
    return _with_ik(pose, {})


def mesh_mask_of(pose: dict):
    """The picked bodygroup mask, or ``None`` while the model default shows."""
    return validate(pose).get("mesh_group_mask")


def with_mesh_mask(pose: dict, mask) -> dict:
    """A new pose showing bodygroup ``mask`` (``None`` back to the model
    default); everything else is kept."""
    result = validate(pose)
    if mask is None:
        result.pop("mesh_group_mask", None)
    else:
        result["mesh_group_mask"] = validate_mesh_mask(mask)
    return validate(result)


def _keep_look(current: dict, result: dict) -> dict:
    if current.get("mesh_group_mask") is not None:
        result = with_mesh_mask(result, current["mesh_group_mask"])
    if current.get("look_target"):
        result = with_look_target(result, current["look_target"])
    return result


def reset_pose(pose: dict) -> dict:
    """Reset pose: the quick controls, overrides, Root, hands, face,
    face_expr, extras, limb IK and clip go; the Posed | Bind mode, the cloth
    settings and the bodygroups stay."""
    current = validate(pose)
    return _restate_mode(current, _keep_look(
        current, with_cloth(validate(_mode_only(current)), current.get("cloth"))))


def mode_label(pose: dict) -> str:
    """``"Posed"`` or ``"Bind"``: the Rig drawer's mode for ``pose``."""
    return PRESET_LABELS[preset_of(pose)]


def without_leg_pins(pose: dict) -> dict:
    """A new pose with Pin feet off (both legs' IK disabled). The pelvis
    offset goes too unless an arm is still pinned (it was the feet's lock).
    Applying a clip uses this so a walk or run is never pinned in place."""
    ik = ik_of(pose)
    if "leg_l" not in ik and "leg_r" not in ik:
        return validate(pose)
    ik.pop("leg_l", None)
    ik.pop("leg_r", None)
    if "arm_l" not in ik and "arm_r" not in ik:
        ik.pop("pelvis_z", None)
    return _with_ik(pose, ik)


def frozen(pose: dict, bones) -> dict:
    """Freeze to pose: a new pose on the same base preset whose only edits are
    ``bones`` (``{"9a3c12ef": [pitch, yaw, roll]}`` or integer keys), the
    evaluated clip frame baked into editable overrides. The clip and the quick
    controls go; the hands, face, face_expr, extras and limb IK stay (they
    still layer on top, so pinned limbs stay pinned); at most
    ``MAX_BONES_PER_OBJECT`` bones."""
    if not isinstance(bones, dict):
        raise ValueError("Frozen bones must be an object")
    if len(bones) > MAX_BONES_PER_OBJECT:
        raise ValueError(f"A character can override at most {MAX_BONES_PER_OBJECT} bones")
    current = validate(pose)
    result = with_cloth(validate(_mode_only(current)), current.get("cloth"))
    for group in DETAIL_GROUPS:
        if current.get(group):
            result = with_details(result, group, current[group])
    if current.get("ik"):
        result = _with_ik(result, current["ik"])
    for key, angles in bones.items():
        result = with_bone(result, int(key, 16) if isinstance(key, str) else key, angles)
    # The animator's Root is never part of a clip frame: it stays.
    result = with_root(result, current.get("root_pos"), current.get("root_rot"))
    return _restate_mode(current, _keep_look(current, result))


# -- Mirror (left <-> right) ---------------------------------------------------

_MIRROR_CONTROL_PAIRS = (("arm_l_raise", "arm_r_raise"), ("arm_l_swing", "arm_r_swing"),
                         ("elbow_l", "elbow_r"), ("leg_l_stride", "leg_r_stride"),
                         ("knee_l", "knee_r"))
_MIRROR_CONTROL_NEGATE = ("head_yaw", "spine_twist", "head_roll", "spine_lean")
_MIRROR_DETAIL_PAIRS = {"hands": (("preset_l", "preset_r"), ("curl_l", "curl_r"),
                                  ("spread_l", "spread_r"), ("thumb_l", "thumb_r")),
                        "face_lr": (("cheek_l", "cheek_r"),)}
_MIRROR_DETAIL_NEGATE = {"face": ("eye_yaw",), "face_expr": ("jaw_side",),
                         "face_lr": ("blink_delta", "smile_delta", "brows_delta",
                                     "squint_delta"),
                         "extras": ("krill_yaw", "tail_sway")}
_MIRROR_IK_PAIRS = (("arm_l", "arm_r"), ("leg_l", "leg_r"))
# Sided bone names every hero skeleton shares; the bundled idle presets add
# the rest (cloth, armour and hero-specific chains).
_MIRROR_TEMPLATE_BONES = tuple(
    f"{stem}_{side}" for stem in (
        "clavicle", "arm_upper", "arm_lower", "hand", "leg_upper", "leg_lower", "ankle",
        "ball", "eye", "eyelid_upper", "eyelid_lower", "brow",
        *(f"finger_{finger}_{joint}" for finger in ("thumb", "index", "middle", "ring",
                                                    "pinky")
          for joint in ("meta", "0", "1", "2")))
    for side in ("L", "R"))
_SIDE_TOKENS = {"l": "r", "r": "l", "left": "right", "right": "left"}
_mirror_cache: dict = {}


def mirror_bone_name(name: str) -> str:
    """The opposite-side bone name (``arm_upper_L`` -> ``arm_upper_R``,
    ``shoulder_left`` -> ``shoulder_right``); a centre bone returns itself.
    Sides are whole ``_`` separated tokens, so ``spine_0`` or ``tail_1``
    never change."""
    if not isinstance(name, str) or not name:
        return name
    parts = name.split("_")
    changed = False
    for at, part in enumerate(parts):
        swap = _SIDE_TOKENS.get(part.lower())
        if swap is None:
            continue
        if part.isupper():
            swap = swap.upper()
        elif part[:1].isupper():
            swap = swap.capitalize()
        parts[at] = swap
        changed = True
    return "_".join(parts) if changed else name


def _bundled_bone_names() -> tuple:
    if "bundled" not in _mirror_cache:
        import json
        from pathlib import Path
        from . import runtime
        names = set(_MIRROR_TEMPLATE_BONES)
        path = (runtime.resource_root(Path(__file__).resolve().parent.parent)
                / "assets" / "rig_presets" / "idle_poses.json")
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            for preset in data.get("presets", ()):
                names.update(name for name in preset.get("bones", {}) if isinstance(name, str))
        except (OSError, ValueError, AttributeError, TypeError):
            pass
        _mirror_cache["bundled"] = tuple(sorted(names))
    return _mirror_cache["bundled"]


def _mirror_pairs(names) -> dict:
    """``{key_text: partner_key_text}`` for every sided bone in ``names``."""
    pairs = {}
    for name in names:
        partner = mirror_bone_name(name)
        if partner == name:
            continue
        try:
            a, b = key_text(bone_key(name)), key_text(bone_key(partner))
        except (ValueError, UnicodeError):
            continue
        pairs[a] = b
        pairs[b] = a
    return pairs


def mirror_key_map(bone_names=None) -> dict:
    """The cached left <-> right bone key lookup (``{key_text: partner}``):
    every sided bone of the bundled idle presets and the common hero
    templates, plus ``bone_names`` when given."""
    if "pairs" not in _mirror_cache:
        _mirror_cache["pairs"] = _mirror_pairs(_bundled_bone_names())
    if not bone_names:
        return _mirror_cache["pairs"]
    extra = _mirror_pairs(name for name in bone_names if isinstance(name, str))
    if not extra:
        return _mirror_cache["pairs"]
    merged = dict(_mirror_cache["pairs"])
    merged.update(extra)
    return merged


def _swap(block: dict, pairs) -> dict:
    result = dict(block)
    for left, right in pairs:
        a, b = block.get(left), block.get(right)
        result.pop(left, None)
        result.pop(right, None)
        if b is not None:
            result[left] = b
        if a is not None:
            result[right] = a
    return result


def _negate(block: dict, names) -> dict:
    result = dict(block)
    for name in names:
        value = result.get(name)
        if isinstance(value, (int, float)) and not isinstance(value, bool):
            result[name] = -value + 0
    return result


def mirror_pose(pose: dict, bone_names=None) -> dict:
    """Mirror a pose left to right about the character's forward axis (+X):
    left and right controls, hands, IK limbs and sided bones swap; yaw-like
    and sideways values flip sign (IK targets mirror across Y, and so do the
    Root's offset, yaw and roll). The base preset, clip, cloth and
    bodygroups are kept. ``bone_names`` (the
    character's skeleton, when known) extends the bundled bone lookup."""
    current = validate(pose)
    result = dict(current)
    if current.get("controls"):
        result["controls"] = _negate(_swap(current["controls"], _MIRROR_CONTROL_PAIRS),
                                     _MIRROR_CONTROL_NEGATE)
    for group, pairs in _MIRROR_DETAIL_PAIRS.items():
        if current.get(group):
            result[group] = _swap(current[group], pairs)
    for group, names in _MIRROR_DETAIL_NEGATE.items():
        if current.get(group):
            result[group] = _negate(result[group], names)
    if current.get("ik"):
        ik = _swap(current["ik"], _MIRROR_IK_PAIRS)
        for limb in IK_LIMBS:
            if limb in ik:
                target = list(ik[limb]["target"])
                target[1] = -target[1] + 0.0
                ik[limb] = {"target": target, "roll": -ik[limb]["roll"] + 0.0}
        result["ik"] = ik
    if current.get("bones"):
        lookup = mirror_key_map(bone_names)
        mirrored = {}
        for key, (pitch, yaw, roll) in current["bones"].items():
            mirrored[lookup.get(key, key)] = [
                pitch, min(BONE_ANGLE_LIMIT, max(-BONE_ANGLE_LIMIT, -yaw)) + 0.0,
                min(BONE_ANGLE_LIMIT, max(-BONE_ANGLE_LIMIT, -roll)) + 0.0]
        result["bones"] = mirrored
    # The Root mirrors across the character's forward (+X) / up (+Z) plane:
    # the sideways offset (+Y is the character's left, as for IK targets)
    # and the yaw and roll flip; forward, height and pitch stay.
    if current.get("root_pos"):
        x, y, z = current["root_pos"]
        result["root_pos"] = [x, -y + 0.0, z]
    if current.get("root_rot"):
        pitch, yaw, roll = current["root_rot"]
        result["root_rot"] = [pitch, -yaw + 0.0, -roll + 0.0]
    return validate(result)


__all__ = [
    "BONE_ANGLE_LIMIT", "BONE_KEY_BIT", "CLOTH_DEFAULTS", "CLOTH_FIELDS", "CLOTH_FLAG_ENABLED",
    "CLOTH_FLAG_FREEZE", "CLOTH_FLAG_TAILS", "CLOTH_FLAGS", "CLOTH_KEY", "CLOTH_RANGES", "CLIP_FIELDS", "CLIP_FLAG_IN_PLACE", "CLIP_FLAG_LOOP",
    "CLIP_FLAG_PAUSED", "CLIP_KEY", "CLIP_MAX_TIME", "CLIP_SPEED_RANGE", "CONTROLS",
    "CONTROL_IDS", "CONTROL_INDEX", "CONTROL_RANGES", "IDLE_PRESET_MODELS",
    "MAX_BONES_PER_OBJECT", "MAX_WIRE_ROWS", "PRESETS", "PRESET_KEY", "bone_key",
    "clamp_control", "clip_flags", "clip_id", "clip_of", "clip_path", "decode_clip_row",
    "default_pose", "encode_clip_row", "frozen", "has_idle_preset", "key_text", "model_key",
    "preset_of", "row_count", "validate", "validate_clip", "wire_rows", "with_bone",
    "with_clip", "with_control", "with_preset", "without_bone", "cloth_is_default", "cloth_of",
    "decode_cloth_row", "encode_cloth_row", "reset_pose", "validate_cloth", "with_cloth",
    "DETAILS", "DETAIL_BIAS", "DETAIL_GROUPS", "DETAIL_IDS", "DETAIL_KEY", "DETAIL_RANGES",
    "GROUP_DETAILS", "HAND_PRESETS", "HAND_PRESET_SHAPES", "decode_detail_row", "detail_values",
    "FACE_PRESETS", "FACE_PRESET_LABELS",
    "details_of", "encode_detail_row", "validate_details", "with_details",
    "IK_FIELDS", "IK_KEY", "IK_LIMBS", "IK_LIMB_LABELS", "IK_PELVIS_LIMIT", "IK_PELVIS_PART",
    "IK_ROLL_LIMIT", "IK_TARGET_LIMIT", "decode_ik_row", "encode_ik_rows", "ik_of", "ik_pelvis",
    "ik_roll", "is_ik_key", "validate_ik", "with_ik_limb", "with_ik_stretch", "with_pelvis",
    "without_ik", "IK_FLAG_STRETCH", "IK_STRETCH_MAX",
    "ATTACH_KEY", "ATTACH_POINTS", "MESH_KEY", "MESH_MASK_MAX", "MESH_VALID",
    "ATTACH_BONE_POINT", "ATTACH_OP_ATTACH", "ATTACH_OP_DETACH", "attach_target_text",
    "decode_attach_request", "encode_attach_request", "is_attach_bone", "valid_attach_target",
    "decode_attach_row", "decode_mesh_row", "encode_attach_row", "encode_mesh_row",
    "is_attach_key", "mesh_mask_of", "validate_mesh_mask", "with_mesh_mask",
    "mirror_bone_name", "mirror_key_map", "mirror_pose",
    "LOOK_POINT_KEY", "LOOK_POINT_LIMIT", "LOOK_TARGET_KEY", "LOOK_TARGET_MODES",
    "decode_look_point_row", "decode_look_target_row", "encode_look_rows", "look_target_of",
    "look_target_uid", "validate_look_target", "with_look_target",
    "PRESET_LABELS", "POSED", "mode_label", "upgrade_legacy", "without_leg_pins",
    "ROOT_FIELDS", "ROOT_POS_KEY", "ROOT_POS_LIMIT", "ROOT_ROT_KEY", "ROOT_ROT_LIMIT",
    "root_of", "with_root", "without_root",
]
