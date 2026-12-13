"""Pose Library v2: reusable hero-tagged, partial-mask character poses with thumbnails.

A library pose holds only a character's *pose layers* (``POSE_LAYERS``): the
quick controls, bone overrides, hands, face, expression, asymmetric face
capture, extras and limb IK. It never stores the base preset, a clip, cloth
settings or bodygroups, so applying it keeps the character's own look and
motion setup.

Six curated built-in poses (ids ``0..5``) ship with Dolly and work on every
riggable hero (they only use the shared quick controls and detail sliders).
User poses live beside them in::

    %LOCALAPPDATA%\\DeadlockDolly\\pose_library\\poses.json

    {"format": 2, "poses": [{"id": 100, "name": "Haze Pose 1", "pose": {...},
                              "hero_tag": "hero_haze", "layer_mask": "full",
                              "thumbnail": "100.png"}]}

Format version 1 ``poses.json`` files load seamlessly with defaults
(``hero_tag=""``, ``layer_mask="full"``, ``thumbnail=""``). Optional 96x96 PNG
thumbnails live in an adjacent ``pose_thumbs/`` folder.

Written atomically, at most ``MAX_USER_POSES`` entries, with deterministic
integer ids from ``USER_ID_BASE`` upwards. The native Rig drawer reads a
plain index next to it (``poses.idx``, UTF-8, LF, tab separated, index format 1)::

    DLYPLIB1\\t1\\t<count>
    <id>\\t<builtin 0|1>\\t<name>

built-ins first, then user poses in id order; tabs and newlines never reach
a name. ``ensure_index`` writes it when a Stage or Scene sandbox session
starts, so the drawer always lists the built-ins.
"""
from __future__ import annotations

import copy
import io
import json
import math
import os
from pathlib import Path
import re
import struct
import zlib

from . import rig_pose

FORMAT = 2
SUPPORTED_FORMATS = (1, 2)
# Native Rig drawer parses poses.idx strictly as DLYPLIB1 format 1.
INDEX_FORMAT = 1
INDEX_MAGIC = "DLYPLIB1"
INDEX_NAME = "poses.idx"
STORE_NAME = "poses.json"
THUMBS_DIR_NAME = "pose_thumbs"
THUMB_SIZE = 96
THUMB_SIZE_MIN = 16
THUMB_SIZE_MAX = 512
STORE_DIR_ENV = "DOLLY_POSE_LIBRARY_DIR"
POSE_LAYERS = ("controls", "bones", "hands", "face", "face_expr", "face_lr", "extras", "ik")
MASK_MODES = ("full", "upper", "face", "hands")
DEFAULT_MASK = "full"
MAX_USER_POSES = 128
USER_ID_BASE = 100
MAX_POSE_ID = 65535
NAME_MAX = 64
NAME_MAX_BYTES = 255
HERO_TAG_MAX = 64
MAX_STORE_BYTES = 8 * 1024 * 1024
MAX_THUMB_BYTES = 2 * 1024 * 1024

_PNG_SIG = b"\x89PNG\r\n\x1a\n"
_HERO_TAG_RE = re.compile(r"[^a-z0-9_-]+")
_THUMB_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}\.png$")

# Control subsets for partial-mask merging.
UPPER_CONTROLS = frozenset((
    "head_pitch", "head_yaw", "head_roll",
    "spine_bend", "spine_twist", "spine_lean",
    "arm_l_raise", "arm_l_swing", "arm_r_raise", "arm_r_swing",
    "elbow_l", "elbow_r",
))
LOWER_CONTROLS = frozenset((
    "leg_l_stride", "leg_r_stride", "knee_l", "knee_r",
))
FACE_DETAIL_GROUPS = ("face", "face_expr", "face_lr")
HAND_DETAIL_GROUPS = ("hands",)
UPPER_IK_LIMBS = ("arm_l", "arm_r")
LOWER_IK_FIELDS = ("leg_l", "leg_r", "pelvis_z", "stretch")

# Bone token classification used to split Deep-tier bone overrides by mask.
_LOWER_BONE_TOKENS = frozenset((
    "pelvis", "hips", "hip", "leg", "thigh", "calf", "shin", "knee", "ankle",
    "foot", "ball", "toe", "toes", "heel", "butt", "buttock", "glute", "glutes",
))
_HAND_BONE_TOKENS = frozenset((
    "hand", "wrist", "finger", "thumb", "index", "middle", "ring", "pinky",
    "palm", "knuckle",
))
_FACE_BONE_TOKENS = frozenset((
    "eye", "eyes", "eyelid", "lid", "brow", "eyebrow", "jaw", "jawbone",
    "jawline", "lip", "lips", "cheek", "cheekbone", "nose", "nostril",
    "tongue", "teeth", "chin", "mouth", "squint", "ear", "face", "forehead",
    "temple", "philtrum", "nasolabial", "aboveeye", "nosebridge",
))
_UPPER_BONE_TOKENS = frozenset((
    "spine", "chest", "upperchest", "torso", "rib", "ribs", "pec", "pecs",
    "pect", "pectoral", "clavicle", "clav", "collar", "shoulder", "scapula",
    "scap", "neck", "head", "arm", "upperarm", "lowerarm", "forearm", "elbow",
))

# Standard Deadlock bone stems so partial masks classify bones even offline
# without a loaded model skeleton.
_EXTRA_TEMPLATE_BONES = (
    "pelvis", "root_motion", "hips", "hip",
    "spine_0", "spine_1", "spine_2", "spine_3", "chest",
    "neck_0", "neck_1", "head", "jaw", "tongue_0", "tongue_1",
    "lip_upper", "lip_lower", "chin", "nose",
    "wrist_L", "wrist_R", "foot_L", "foot_R", "thigh_L", "thigh_R",
    "calf_L", "calf_R", "knee_L", "knee_R", "toe_L", "toe_R",
    "shoulder_L", "shoulder_R", "forearm_L", "forearm_R",
    "cheek_L", "cheek_R", "eyebrow_L", "eyebrow_R",
    "lip_corner_L", "lip_corner_R",
)
_mask_bone_cache: dict[str, frozenset[str]] = {}

# Curated starter poses: (name, pose layers). Ids are the tuple index.
BUILTIN_POSES = (
    ("Heroic Stance", {
        "controls": {"head_pitch": -8.0, "spine_bend": -5.0, "arm_l_raise": 12.0,
                     "arm_r_raise": 12.0, "elbow_l": 15.0, "elbow_r": 15.0,
                     "leg_l_stride": 10.0, "leg_r_stride": -8.0},
        "hands": {"preset_l": "fist", "preset_r": "fist"},
        "face_expr": {"preset": "focused", "strength": 60}}),
    ("Action Sprint", {
        "controls": {"head_pitch": -15.0, "spine_bend": 20.0, "arm_l_swing": -45.0,
                     "arm_r_swing": 60.0, "elbow_l": 80.0, "elbow_r": 95.0,
                     "leg_l_stride": 55.0, "leg_r_stride": -35.0, "knee_l": 70.0,
                     "knee_r": 45.0},
        "hands": {"preset_l": "fist", "preset_r": "fist"},
        "face_expr": {"preset": "shout", "strength": 45}}),
    ("Guard Ready", {
        "controls": {"spine_bend": 12.0, "arm_l_raise": 20.0, "arm_l_swing": 55.0,
                     "arm_r_raise": 20.0, "arm_r_swing": 50.0, "elbow_l": 110.0,
                     "elbow_r": 115.0, "leg_l_stride": 15.0, "leg_r_stride": -10.0,
                     "knee_l": 20.0, "knee_r": 20.0},
        "hands": {"preset_l": "fist", "preset_r": "fist"},
        "face_expr": {"preset": "angry", "strength": 50}}),
    ("Casual Wave", {
        "controls": {"head_yaw": 10.0, "arm_r_raise": 140.0, "arm_r_swing": 20.0,
                     "elbow_r": 60.0},
        "hands": {"preset_r": "open", "preset_l": "relax"},
        "face_expr": {"preset": "happy", "strength": 80}}),
    ("Dramatic Look Back", {
        "controls": {"head_pitch": 5.0, "head_yaw": 70.0, "spine_twist": 35.0},
        "face": {"eye_yaw": 25},
        "face_expr": {"preset": "focused", "strength": 70}}),
    ("Arms Crossed", {
        "controls": {"head_pitch": -5.0, "arm_l_raise": 10.0, "arm_l_swing": 70.0,
                     "arm_r_raise": 10.0, "arm_r_swing": 70.0, "elbow_l": 130.0,
                     "elbow_r": 125.0},
        "hands": {"preset_l": "relax", "preset_r": "relax"},
        "face_expr": {"preset": "smirk", "strength": 60}}),
)


def default_store_dir() -> Path:
    """``%LOCALAPPDATA%\\DeadlockDolly\\pose_library`` (``DOLLY_POSE_LIBRARY_DIR``
    overrides it, as the native drawer does); never created here."""
    override = os.environ.get(STORE_DIR_ENV)
    if override:
        return Path(override)
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "DeadlockDolly" / "pose_library"


def _dir(store_dir) -> Path:
    if store_dir is None:
        return default_store_dir()
    path = Path(store_dir)
    if path.suffix.lower() == ".json":
        return path.parent
    return path


def clean_name(name) -> str:
    """A library name: no tabs, newlines or NULs, trimmed, at most 64 characters
    and 255 UTF-8 bytes (matching the native poses.idx limit)."""
    if not isinstance(name, str):
        raise ValueError("A pose name must be text")
    text = " ".join(name.replace("\0", " ").split())[:NAME_MAX].strip()
    while len(text.encode("utf-8")) > NAME_MAX_BYTES:
        text = text[:-1].rstrip()
    if not text:
        raise ValueError("A pose needs a name")
    return text


def clean_hero_tag(tag) -> str:
    """Normalize a hero tag (e.g. ``"hero_haze"``) or ``""`` for universal."""
    if tag is None:
        return ""
    if not isinstance(tag, str):
        raise ValueError("A hero tag must be text")
    text = _HERO_TAG_RE.sub("_", tag.strip().lower()).strip("_")[:HERO_TAG_MAX]
    return text


def validate_mask(mask) -> str:
    """Validate one partial-mask mode from :data:`MASK_MODES`."""
    if mask is None:
        return DEFAULT_MASK
    if not isinstance(mask, str) or mask not in MASK_MODES:
        raise ValueError(f"Pose mask must be one of {', '.join(MASK_MODES)}")
    return mask


def clean_thumbnail_name(name) -> str:
    """Validate a relative PNG thumbnail filename inside ``pose_thumbs/``."""
    if name is None or name == "":
        return ""
    if not isinstance(name, str):
        raise ValueError("Thumbnail name must be text")
    text = name.strip()
    if not text:
        return ""
    if "/" in text or "\\" in text or ".." in text or not _THUMB_NAME_RE.match(text):
        raise ValueError("Thumbnail must be a plain .png filename inside pose_thumbs/")
    return text


def extract_layers(pose) -> dict:
    """The library layers of ``pose`` (validated; ``{}`` when it holds none)."""
    current = rig_pose.validate(pose)
    return {name: current[name] for name in POSE_LAYERS if name in current}


def validate_layers(layers, label: str = "Library pose") -> dict:
    """A normalized library pose; raises for anything but valid pose layers."""
    if not isinstance(layers, dict) or set(layers) - set(POSE_LAYERS):
        raise ValueError(f"{label} must hold only {', '.join(POSE_LAYERS)}")
    return extract_layers(rig_pose.validate(layers, label))


def _bone_tokens(name: str) -> set[str]:
    return {tok for tok in re.split(r"[^a-z0-9]+", name.lower()) if tok}


def _classify_bone_name(name: str) -> set[str]:
    """Return the mask categories (subset of ``{"lower", "upper", "face", "hands"}``)
    that ``name`` belongs to."""
    low = name.lower()
    tokens = _bone_tokens(name)
    cats: set[str] = set()
    if low == "root_motion" or tokens & _LOWER_BONE_TOKENS:
        cats.add("lower")
    if tokens & _HAND_BONE_TOKENS:
        cats.add("hands")
        cats.add("upper")
    if tokens & _FACE_BONE_TOKENS:
        cats.add("face")
        cats.add("upper")
    if tokens & _UPPER_BONE_TOKENS:
        cats.add("upper")
    return cats


def _bone_mask_sets(bone_names=None) -> dict[str, frozenset[str]]:
    """Build/extend cached ``{"lower", "upper", "face", "hands"}`` bone key_text sets."""
    if not _mask_bone_cache:
        buckets: dict[str, set[str]] = {"lower": set(), "upper": set(), "face": set(), "hands": set()}
        all_names = set(rig_pose._bundled_bone_names()) | set(_EXTRA_TEMPLATE_BONES)
        for name in all_names:
            cats = _classify_bone_name(name)
            if not cats:
                continue
            try:
                k = rig_pose.key_text(rig_pose.bone_key(name))
            except (ValueError, UnicodeError):
                continue
            for c in cats:
                buckets[c].add(k)
        for c, s in buckets.items():
            _mask_bone_cache[c] = frozenset(s)

    if not bone_names:
        return _mask_bone_cache

    extra: dict[str, set[str]] = {c: set(s) for c, s in _mask_bone_cache.items()}
    for name in bone_names:
        if not isinstance(name, str) or not name:
            continue
        cats = _classify_bone_name(name)
        if not cats:
            continue
        try:
            k = rig_pose.key_text(rig_pose.bone_key(name))
        except (ValueError, UnicodeError):
            continue
        for c in cats:
            extra[c].add(k)
    return {c: frozenset(s) for c, s in extra.items()}


def apply_layers(pose, layers) -> dict:
    """``pose`` with its pose layers replaced by ``layers``; the base preset,
    clip, cloth and bodygroups are kept."""
    current = rig_pose.validate(pose)
    result = {name: value for name, value in current.items() if name not in POSE_LAYERS}
    result.update(validate_layers(layers))
    return rig_pose.validate(result)


def apply_pose_with_mask(current_pose, saved_pose, mask: str = "full", *, bone_names=None) -> dict:
    """Merge ONLY the requested ``mask`` layer from ``saved_pose`` into ``current_pose``.

    * ``"full"``: replaces all pose layers while preserving preset/clip/cloth/bodygroups.
    * ``"upper"``: replaces upper-body controls (head, spine, arms, elbows), upper-body
      bone overrides (spine, neck, head, clavicles, arms, hands, face), arm IK, hands,
      and face/expression details, while keeping pelvis/leg bone overrides, leg controls,
      leg IK (``leg_l``, ``leg_r``, ``pelvis_z``, ``stretch``) and ``extras``.
    * ``"face"``: replaces ``face``, ``face_expr``, ``face_lr`` details and face-region
      bone overrides only.
    * ``"hands"``: replaces ``hands`` details and hand/wrist/finger bone overrides only.
    """
    mode = validate_mask(mask)
    current = rig_pose.validate(current_pose or {})
    saved = extract_layers(saved_pose or {})

    if mode == "full":
        return apply_layers(current, saved)

    result = copy.deepcopy(current)
    sets = _bone_mask_sets(bone_names)
    cur_bones = dict(result.get("bones", {}))
    sav_bones = saved.get("bones", {})

    if mode == "upper":
        # Quick controls: keep lower controls, replace upper controls
        cur_ctrl = dict(result.get("controls", {}))
        new_ctrl = {k: v for k, v in cur_ctrl.items() if k not in UPPER_CONTROLS}
        for k, v in saved.get("controls", {}).items():
            if k in UPPER_CONTROLS:
                new_ctrl[k] = v
        if new_ctrl:
            result["controls"] = new_ctrl
        else:
            result.pop("controls", None)

        # Bones: keep lower/pelvis overrides, replace upper-body overrides
        lower_keys = sets["lower"]
        upper_keys = sets["upper"]
        new_bones = {k: v for k, v in cur_bones.items() if k in lower_keys or k not in upper_keys}
        for k, v in sav_bones.items():
            if k in upper_keys and k not in lower_keys:
                new_bones[k] = list(v)
        if new_bones:
            result["bones"] = new_bones
        else:
            result.pop("bones", None)

        # IK: preserve leg IK & pelvis_z & stretch; replace arm IK
        cur_ik = dict(result.get("ik", {}))
        new_ik = {k: copy.deepcopy(v) for k, v in cur_ik.items() if k in LOWER_IK_FIELDS}
        sav_ik = saved.get("ik", {})
        for limb in UPPER_IK_LIMBS:
            if limb in sav_ik:
                new_ik[limb] = copy.deepcopy(sav_ik[limb])
        if new_ik:
            result["ik"] = new_ik
        else:
            result.pop("ik", None)

        # Upper detail groups: hands and face layers
        for group in (*HAND_DETAIL_GROUPS, *FACE_DETAIL_GROUPS):
            if group in saved:
                result[group] = copy.deepcopy(saved[group])
            else:
                result.pop(group, None)

        return rig_pose.validate(result)

    if mode == "face":
        for group in FACE_DETAIL_GROUPS:
            if group in saved:
                result[group] = copy.deepcopy(saved[group])
            else:
                result.pop(group, None)

        face_keys = sets["face"]
        new_bones = {k: v for k, v in cur_bones.items() if k not in face_keys}
        for k, v in sav_bones.items():
            if k in face_keys:
                new_bones[k] = list(v)
        if new_bones:
            result["bones"] = new_bones
        else:
            result.pop("bones", None)

        return rig_pose.validate(result)

    if mode == "hands":
        for group in HAND_DETAIL_GROUPS:
            if group in saved:
                result[group] = copy.deepcopy(saved[group])
            else:
                result.pop(group, None)

        hand_keys = sets["hands"]
        new_bones = {k: v for k, v in cur_bones.items() if k not in hand_keys}
        for k, v in sav_bones.items():
            if k in hand_keys:
                new_bones[k] = list(v)
        if new_bones:
            result["bones"] = new_bones
        else:
            result.pop("bones", None)

        return rig_pose.validate(result)

    raise ValueError(f"Unsupported pose mask: {mode!r}")


# -- Pure-stdlib PNG encoding & crisp Kara placeholder thumbnails --------------

def _png_chunk(chunk_type: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


def _encode_rgb_png(width: int, height: int, rgb: bytes | bytearray, *, channels: int = 3) -> bytes:
    """Encode raw RGB (channels=3) or RGBA (channels=4) bytes as a valid PNG."""
    if width <= 0 or height <= 0:
        raise ValueError("PNG dimensions must be positive")
    if channels not in (3, 4):
        raise ValueError("PNG encoder supports 3 (RGB) or 4 (RGBA) channels")
    row_bytes = width * channels
    if len(rgb) != row_bytes * height:
        raise ValueError(f"Expected {row_bytes * height} raw image bytes, got {len(rgb)}")
    color_type = 2 if channels == 3 else 6
    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)  # filter type 0 (None)
        start = y * row_bytes
        raw_rows.extend(rgb[start:start + row_bytes])
    idat = zlib.compress(bytes(raw_rows), level=6)
    return _PNG_SIG + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")


def _parse_png_dimensions(data: bytes) -> tuple[int, int]:
    if len(data) < 24 or data[:8] != _PNG_SIG or data[12:16] != b"IHDR":
        raise ValueError("Not a valid PNG image")
    width, height = struct.unpack_from(">II", data, 16)
    if width <= 0 or height <= 0:
        raise ValueError("PNG has invalid dimensions")
    return width, height


def _validate_thumb_size(size: int) -> int:
    if isinstance(size, bool) or not isinstance(size, int) or not THUMB_SIZE_MIN <= size <= THUMB_SIZE_MAX:
        raise ValueError(f"Thumbnail size must be an integer between {THUMB_SIZE_MIN} and {THUMB_SIZE_MAX}")
    return size


def _blend_pixel(buf: bytearray, width: int, height: int, x: int, y: int,
                 color: tuple[int, int, int], alpha: float) -> None:
    if not (0 <= x < width and 0 <= y < height) or alpha <= 0.0:
        return
    a = min(1.0, max(0.0, alpha))
    idx = (y * width + x) * 3
    inv = 1.0 - a
    buf[idx] = int(buf[idx] * inv + color[0] * a + 0.5)
    buf[idx + 1] = int(buf[idx + 1] * inv + color[1] * a + 0.5)
    buf[idx + 2] = int(buf[idx + 2] * inv + color[2] * a + 0.5)


def _draw_capsule(buf: bytearray, w: int, h: int, p0: tuple[float, float],
                  p1: tuple[float, float], radius: float,
                  color: tuple[int, int, int], alpha: float = 1.0) -> None:
    x0, y0 = p0
    x1, y1 = p1
    dx, dy = x1 - x0, y1 - y0
    seg_len_sq = dx * dx + dy * dy
    pad = radius + 1.5
    min_x = max(0, int(math.floor(min(x0, x1) - pad)))
    max_x = min(w - 1, int(math.ceil(max(x0, x1) + pad)))
    min_y = max(0, int(math.floor(min(y0, y1) - pad)))
    max_y = min(h - 1, int(math.ceil(max(y0, y1) + pad)))
    for py in range(min_y, max_y + 1):
        fy = py + 0.5
        for px in range(min_x, max_x + 1):
            fx = px + 0.5
            if seg_len_sq < 1e-8:
                dist = math.hypot(fx - x0, fy - y0)
            else:
                t = max(0.0, min(1.0, ((fx - x0) * dx + (fy - y0) * dy) / seg_len_sq))
                dist = math.hypot(fx - (x0 + t * dx), fy - (y0 + t * dy))
            cov = max(0.0, min(1.0, radius + 0.75 - dist))
            if cov > 0.0:
                _blend_pixel(buf, w, h, px, py, color, cov * alpha)


def _draw_circle(buf: bytearray, w: int, h: int, center: tuple[float, float],
                 radius: float, color: tuple[int, int, int], alpha: float = 1.0) -> None:
    _draw_capsule(buf, w, h, center, center, radius, color, alpha)


def render_placeholder_pose_thumb(pose_dict, size: int = THUMB_SIZE) -> bytes:
    """Render a crisp ``size x size`` dark Kara PNG silhouette preview for ``pose_dict``.

    Uses pure stdlib (no PIL required) so thumbnails always render cleanly offline.
    The silhouette reflects the pose's spine, head, arm, elbow, leg, knee, hand,
    and face layers in Kara's Dolly Blue palette.
    """
    dim = _validate_thumb_size(size)
    pose = rig_pose.validate(pose_dict or {})
    ctrl = pose.get("controls", {})

    # Kara "Dolly Blue" surface palette (#070809 -> #0f1012, border #29292d, accent #2f5cb7)
    buf = bytearray(dim * dim * 3)
    cx = dim * 0.5
    cy = dim * 0.45
    max_r = dim * 0.75
    for y in range(dim):
        for x in range(dim):
            d = math.hypot(x - cx, y - cy) / max_r
            v = max(0.0, min(1.0, 1.0 - d * 0.85))
            r = int(7 + 12 * v)
            g = int(8 + 14 * v)
            b = int(10 + 20 * v)
            idx = (y * dim + x) * 3
            buf[idx] = r
            buf[idx + 1] = g
            buf[idx + 2] = b

    # Subtle 1px card border (#29292d) and floor horizon line
    edge_col = (41, 41, 45)
    for i in range(dim):
        _blend_pixel(buf, dim, dim, i, 0, edge_col, 1.0)
        _blend_pixel(buf, dim, dim, i, dim - 1, edge_col, 1.0)
        _blend_pixel(buf, dim, dim, 0, i, edge_col, 1.0)
        _blend_pixel(buf, dim, dim, dim - 1, i, edge_col, 1.0)

    floor_y = int(round(dim * 0.86))
    for x in range(int(dim * 0.12), int(dim * 0.88)):
        _blend_pixel(buf, dim, dim, x, floor_y, (47, 92, 183), 0.35)

    # 2D stylized rig skeleton driven by pose quick controls
    s = dim / 96.0
    pelvis = (dim * 0.5, dim * 0.54)

    spine_lean = float(ctrl.get("spine_lean", 0.0))
    spine_bend = float(ctrl.get("spine_bend", 0.0))
    spine_ang = math.radians(spine_lean * 0.7 + spine_bend * 0.15)
    torso_len = 20.0 * s
    chest = (pelvis[0] + math.sin(spine_ang) * torso_len,
             pelvis[1] - math.cos(spine_ang) * torso_len)

    head_yaw = float(ctrl.get("head_yaw", 0.0))
    head_pitch = float(ctrl.get("head_pitch", 0.0))
    head_roll = float(ctrl.get("head_roll", 0.0))
    head_ang = spine_ang + math.radians(head_roll * 0.6 + head_yaw * 0.12)
    neck_len = 9.5 * s
    head_pos = (chest[0] + math.sin(head_ang) * neck_len,
                chest[1] - math.cos(head_ang) * neck_len + head_pitch * 0.04 * s)

    sh_half = 8.5 * s
    sh_l = (chest[0] - sh_half, chest[1] + 2.0 * s)
    sh_r = (chest[0] + sh_half, chest[1] + 2.0 * s)

    def _arm_pts(shoulder: tuple[float, float], side: float, raise_deg: float,
                 swing_deg: float, elbow_deg: float):
        # side: -1 left (viewer left), +1 right (viewer right)
        upper_len = 13.0 * s
        lower_len = 12.0 * s
        # Angle from straight down (+Y), outward by raise_deg
        ang1 = math.radians(15.0 + max(-30.0, min(160.0, raise_deg)) * 0.85 + swing_deg * 0.12)
        ex = shoulder[0] + side * math.sin(ang1) * upper_len
        ey = shoulder[1] + math.cos(ang1) * upper_len
        bend = math.radians(max(0.0, min(150.0, elbow_deg)) * 0.7)
        ang2 = ang1 - bend * 0.75
        hx = ex + side * math.sin(ang2) * lower_len
        hy = ey + math.cos(ang2) * lower_len - math.sin(bend) * 4.0 * s
        return (ex, ey), (hx, hy)

    el_l, ha_l = _arm_pts(
        sh_l, -1.0,
        float(ctrl.get("arm_l_raise", 0.0)),
        float(ctrl.get("arm_l_swing", 0.0)),
        float(ctrl.get("elbow_l", 0.0)),
    )
    el_r, ha_r = _arm_pts(
        sh_r, 1.0,
        float(ctrl.get("arm_r_raise", 0.0)),
        float(ctrl.get("arm_r_swing", 0.0)),
        float(ctrl.get("elbow_r", 0.0)),
    )

    hip_half = 5.5 * s
    hip_l = (pelvis[0] - hip_half, pelvis[1] + 1.5 * s)
    hip_r = (pelvis[0] + hip_half, pelvis[1] + 1.5 * s)

    def _leg_pts(hip: tuple[float, float], side: float, stride_deg: float, knee_deg: float):
        thigh_len = 15.0 * s
        shin_len = 14.5 * s
        ang1 = math.radians(6.0 + max(-60.0, min(100.0, stride_deg)) * 0.35)
        kx = hip[0] + side * math.sin(ang1) * thigh_len
        ky = hip[1] + math.cos(ang1) * thigh_len
        ang2 = ang1 - math.radians(max(0.0, min(150.0, knee_deg)) * 0.35)
        fx = kx + side * math.sin(ang2) * shin_len
        fy = min(float(floor_y) - 1.5 * s, ky + math.cos(ang2) * shin_len)
        return (kx, ky), (fx, fy)

    kn_l, ft_l = _leg_pts(hip_l, -1.0, float(ctrl.get("leg_l_stride", 0.0)), float(ctrl.get("knee_l", 0.0)))
    kn_r, ft_r = _leg_pts(hip_r, 1.0, float(ctrl.get("leg_r_stride", 0.0)), float(ctrl.get("knee_r", 0.0)))

    # Soft blue rim halo behind silhouette
    glow_col = (47, 92, 183)
    body_col = (210, 218, 226)
    joint_col = (94, 154, 240)
    limb_w = 2.6 * s
    torso_w = 4.2 * s

    segments = (
        (pelvis, chest, torso_w),
        (sh_l, sh_r, 2.8 * s),
        (hip_l, hip_r, 2.8 * s),
        (sh_l, el_l, limb_w), (el_l, ha_l, limb_w * 0.85),
        (sh_r, el_r, limb_w), (el_r, ha_r, limb_w * 0.85),
        (hip_l, kn_l, limb_w * 1.05), (kn_l, ft_l, limb_w * 0.9),
        (hip_r, kn_r, limb_w * 1.05), (kn_r, ft_r, limb_w * 0.9),
    )
    for p0, p1, rad in segments:
        _draw_capsule(buf, dim, dim, p0, p1, rad + 1.8 * s, glow_col, 0.25)
    _draw_circle(buf, dim, dim, head_pos, 6.2 * s + 1.8 * s, glow_col, 0.28)

    for p0, p1, rad in segments:
        _draw_capsule(buf, dim, dim, p0, p1, rad, body_col, 0.95)
    _draw_circle(buf, dim, dim, head_pos, 5.8 * s, (230, 236, 240), 0.98)

    # Highlight joints & active hand/face layers with Dolly Blue accents
    for pt in (pelvis, chest, el_l, el_r, kn_l, kn_r):
        _draw_circle(buf, dim, dim, pt, 1.8 * s, joint_col, 0.85)
    if pose.get("hands"):
        _draw_circle(buf, dim, dim, ha_l, 2.8 * s, (139, 193, 184), 0.95)
        _draw_circle(buf, dim, dim, ha_r, 2.8 * s, (139, 193, 184), 0.95)
    if pose.get("face") or pose.get("face_expr") or pose.get("face_lr"):
        eye_shift = max(-2.5, min(2.5, head_yaw * 0.03)) * s
        _draw_circle(buf, dim, dim, (head_pos[0] - 1.8 * s + eye_shift, head_pos[1] - 0.5 * s),
                     1.1 * s, (47, 92, 183), 0.95)
        _draw_circle(buf, dim, dim, (head_pos[0] + 1.8 * s + eye_shift, head_pos[1] - 0.5 * s),
                     1.1 * s, (47, 92, 183), 0.95)

    return _encode_rgb_png(dim, dim, buf, channels=3)


def _coerce_thumbnail_png(png_bytes_or_rgb, size: int) -> bytes:
    """Normalize PNG bytes, raw RGB/RGBA bytes, ``(w, h, bytes)``, or PIL Image to ``size x size`` PNG."""
    dim = _validate_thumb_size(size)

    # PIL Image support (optional)
    if hasattr(png_bytes_or_rgb, "convert") and hasattr(png_bytes_or_rgb, "resize"):
        img = png_bytes_or_rgb.convert("RGBA")
        if img.size != (dim, dim):
            resampler = getattr(getattr(img, "__class__", None), "Resampling", None)
            filt = getattr(resampler, "LANCZOS", 1) if resampler is not None else 1
            img = img.resize((dim, dim), filt)
        out = io.BytesIO()
        img.save(out, format="PNG")
        return out.getvalue()

    # Tuple (w, h, raw_bytes)
    if isinstance(png_bytes_or_rgb, tuple) and len(png_bytes_or_rgb) == 3:
        w, h, raw = png_bytes_or_rgb
        if not isinstance(w, int) or not isinstance(h, int) or w <= 0 or h <= 0:
            raise ValueError("Thumbnail (width, height, bytes) tuple has invalid dimensions")
        raw_b = bytes(raw)
        if len(raw_b) == w * h * 3:
            ch = 3
        elif len(raw_b) == w * h * 4:
            ch = 4
        else:
            raise ValueError("Raw thumbnail byte count does not match width * height * channels")
        if (w, h) != (dim, dim):
            try:
                from PIL import Image
                mode = "RGB" if ch == 3 else "RGBA"
                img = Image.frombytes(mode, (w, h), raw_b)
                img = img.resize((dim, dim), Image.Resampling.LANCZOS)
                out = io.BytesIO()
                img.save(out, format="PNG")
                return out.getvalue()
            except ImportError:
                pass
        return _encode_rgb_png(w, h, raw_b, channels=ch)

    if not isinstance(png_bytes_or_rgb, (bytes, bytearray, memoryview)):
        raise ValueError("Thumbnail data must be PNG bytes, raw RGB/RGBA bytes, or a PIL Image")
    data = bytes(png_bytes_or_rgb)
    if len(data) > MAX_THUMB_BYTES:
        raise ValueError("Thumbnail exceeds maximum allowed size")

    if data.startswith(_PNG_SIG):
        w, h = _parse_png_dimensions(data)
        if (w, h) != (dim, dim):
            try:
                from PIL import Image
                img = Image.open(io.BytesIO(data)).convert("RGBA")
                img = img.resize((dim, dim), Image.Resampling.LANCZOS)
                out = io.BytesIO()
                img.save(out, format="PNG")
                return out.getvalue()
            except ImportError:
                return data
        return data

    if len(data) == dim * dim * 3:
        return _encode_rgb_png(dim, dim, data, channels=3)
    if len(data) == dim * dim * 4:
        return _encode_rgb_png(dim, dim, data, channels=4)
    raise ValueError(
        f"Thumbnail bytes must be a valid PNG or {dim}x{dim} RGB/RGBA buffer"
    )


def thumbnail_path(library_path, thumbnail_or_id) -> Path:
    """Resolve the absolute path of a pose thumbnail inside ``pose_thumbs/``."""
    base = _dir(library_path)
    if isinstance(thumbnail_or_id, int) and not isinstance(thumbnail_or_id, bool):
        if not 0 <= thumbnail_or_id <= MAX_POSE_ID:
            raise ValueError("Pose id out of range for thumbnail")
        filename = f"{thumbnail_or_id}.png"
    else:
        filename = clean_thumbnail_name(thumbnail_or_id)
        if not filename:
            raise ValueError("Thumbnail filename is required")
    return base / THUMBS_DIR_NAME / filename


def save_pose_thumbnail(library_path, pose_id: int, png_bytes_or_rgb,
                        size: int = THUMB_SIZE) -> str:
    """Save a pose's ``size x size`` PNG thumbnail inside ``pose_thumbs/<pose_id>.png``.

    ``library_path`` may be either the pose library directory or the ``poses.json``
    file path. Returns the relative thumbnail filename (``"<pose_id>.png"``).
    """
    from .file_ops import _atomic_write
    if isinstance(pose_id, bool) or not isinstance(pose_id, int) or not 0 <= pose_id <= MAX_POSE_ID:
        raise ValueError("pose_id must be an integer between 0 and 65535")
    png_data = _coerce_thumbnail_png(png_bytes_or_rgb, size=size)
    filename = f"{pose_id}.png"
    target = _dir(library_path) / THUMBS_DIR_NAME / filename
    target.parent.mkdir(parents=True, exist_ok=True)
    _atomic_write(target, png_data)
    return filename


def load_pose_thumbnail(library_path, pose_id_or_name) -> bytes | None:
    """Read raw PNG bytes for one pose thumbnail, or ``None`` if absent/unreadable."""
    try:
        path = thumbnail_path(library_path, pose_id_or_name)
        if not path.is_file() or path.stat().st_size > MAX_THUMB_BYTES:
            return None
        data = path.read_bytes()
        _parse_png_dimensions(data)
        return data
    except (OSError, ValueError):
        return None


# -- Library storage & CRUD ----------------------------------------------------

def _builtins() -> list[dict]:
    return [
        {
            "id": index,
            "name": name,
            "builtin": True,
            "pose": validate_layers(layers),
            "hero_tag": "",
            "layer_mask": DEFAULT_MASK,
            "thumbnail": "",
        }
        for index, (name, layers) in enumerate(BUILTIN_POSES)
    ]


def _load_user(store_dir) -> list[dict]:
    """The stored user poses (v1 and v2 ``poses.json``; invalid/duplicate entries skipped)."""
    path = _dir(store_dir) / STORE_NAME
    try:
        if path.stat().st_size > MAX_STORE_BYTES:
            return []
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    if not isinstance(data, dict) or data.get("format") not in SUPPORTED_FORMATS \
            or not isinstance(data.get("poses"), list):
        return []
    poses, seen = [], set()
    for entry in data["poses"]:
        try:
            identity = entry["id"]
            if isinstance(identity, bool) or not isinstance(identity, int) \
                    or not USER_ID_BASE <= identity <= MAX_POSE_ID or identity in seen:
                continue
            hero_tag = clean_hero_tag(entry.get("hero_tag", ""))
            layer_mask = validate_mask(entry.get("layer_mask", DEFAULT_MASK))
            thumbnail = clean_thumbnail_name(entry.get("thumbnail", ""))
            poses.append({
                "id": identity,
                "name": clean_name(entry["name"]),
                "builtin": False,
                "pose": validate_layers(entry["pose"]),
                "hero_tag": hero_tag,
                "layer_mask": layer_mask,
                "thumbnail": thumbnail,
            })
            seen.add(identity)
        except (KeyError, TypeError, ValueError):
            continue
        if len(poses) >= MAX_USER_POSES:
            break
    return sorted(poses, key=lambda item: item["id"])


def _store_user(poses, store_dir) -> None:
    from .file_ops import _atomic_write
    directory = _dir(store_dir)
    directory.mkdir(parents=True, exist_ok=True)
    data = {
        "format": FORMAT,
        "poses": [
            {
                "id": item["id"],
                "name": item["name"],
                "pose": item["pose"],
                "hero_tag": clean_hero_tag(item.get("hero_tag", "")),
                "layer_mask": validate_mask(item.get("layer_mask", DEFAULT_MASK)),
                "thumbnail": clean_thumbnail_name(item.get("thumbnail", "")),
            }
            for item in poses
        ],
    }
    _atomic_write(directory / STORE_NAME,
                  (json.dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8"))


def list_poses(store_dir=None, *, hero_tag: str | None = None,
               include_universal: bool = True, layer_mask: str | None = None) -> list[dict]:
    """Built-in poses then user poses: ``{"id", "name", "builtin", "pose",
    "hero_tag", "layer_mask", "thumbnail"}``.

    Optional ``hero_tag`` filters to poses matching that hero (plus universal
    ``hero_tag == ""`` poses when ``include_universal`` is True). Optional
    ``layer_mask`` filters to one mask mode from :data:`MASK_MODES`.
    """
    entries = _builtins() + _load_user(store_dir)
    if hero_tag is not None:
        wanted_tag = clean_hero_tag(hero_tag)
        if wanted_tag:
            entries = [
                item for item in entries
                if item["hero_tag"] == wanted_tag
                or (include_universal and item["hero_tag"] == "")
            ]
        else:
            entries = [item for item in entries if item["hero_tag"] == ""]
    if layer_mask is not None:
        wanted_mask = validate_mask(layer_mask)
        entries = [item for item in entries if item["layer_mask"] == wanted_mask]
    return entries


def get_pose(pose_id, store_dir=None) -> dict:
    """One library entry by id; raises ``ValueError`` when it does not exist."""
    if isinstance(pose_id, bool) or not isinstance(pose_id, int):
        raise ValueError("Choose a pose from the library")
    for item in list_poses(store_dir):
        if item["id"] == pose_id:
            return item
    raise ValueError("That pose is no longer in the Pose Library")


def unique_name(base: str, store_dir=None) -> str:
    """``"<base> N"`` with the smallest N >= 1 no library pose uses yet."""
    base = clean_name(base)[:NAME_MAX - 6].rstrip()
    taken = {item["name"].casefold() for item in list_poses(store_dir)}
    number = 1
    while f"{base} {number}".casefold() in taken:
        number += 1
    return f"{base} {number}"


def save_pose(name, pose, store_dir=None, *, hero_tag: str = "",
              layer_mask: str = DEFAULT_MASK, thumbnail=None,
              render_thumbnail: bool = False, thumb_size: int = THUMB_SIZE) -> dict:
    """Save the pose layers of ``pose`` under ``name``; returns the new entry
    and rewrites the index. Raises for an empty pose or a full library.

    Optional v2 metadata: ``hero_tag`` (e.g. ``"hero_haze"`` or ``""`` for
    universal), ``layer_mask`` (one of :data:`MASK_MODES`), and ``thumbnail``
    (PNG/RGB bytes, PIL Image, relative ``.png`` filename, or auto-rendered
    placeholder when ``render_thumbnail=True``).
    """
    layers = extract_layers(pose)
    if not layers:
        raise ValueError("Pose the character first before saving to the library")
    name = clean_name(name)
    tag = clean_hero_tag(hero_tag)
    mask = validate_mask(layer_mask)
    poses = _load_user(store_dir)
    if len(poses) >= MAX_USER_POSES:
        raise ValueError(f"The Pose Library holds at most {MAX_USER_POSES} saved poses")
    identity = max((item["id"] for item in poses), default=USER_ID_BASE - 1) + 1
    if identity > MAX_POSE_ID:
        raise ValueError("The Pose Library is full")

    thumb_name = ""
    if thumbnail is not None:
        if isinstance(thumbnail, str):
            thumb_name = clean_thumbnail_name(thumbnail)
        else:
            thumb_name = save_pose_thumbnail(store_dir, identity, thumbnail, size=thumb_size)
    elif render_thumbnail:
        png = render_placeholder_pose_thumb(layers, size=thumb_size)
        thumb_name = save_pose_thumbnail(store_dir, identity, png, size=thumb_size)

    entry = {
        "id": identity,
        "name": name,
        "builtin": False,
        "pose": layers,
        "hero_tag": tag,
        "layer_mask": mask,
        "thumbnail": thumb_name,
    }
    _store_user(poses + [entry], store_dir)
    write_index(store_dir)
    return entry


def delete_pose(pose_id, store_dir=None) -> dict:
    """Remove one user pose (built-ins cannot be removed); returns the removed
    entry, deletes any cached thumbnail, and rewrites the index."""
    if isinstance(pose_id, bool) or not isinstance(pose_id, int):
        raise ValueError("Choose a pose from the library")
    if 0 <= pose_id < len(BUILTIN_POSES):
        raise ValueError("Built-in poses cannot be removed")
    poses = _load_user(store_dir)
    for at, item in enumerate(poses):
        if item["id"] == pose_id:
            _store_user(poses[:at] + poses[at + 1:], store_dir)
            write_index(store_dir)
            if item.get("thumbnail"):
                try:
                    thumb = thumbnail_path(store_dir, item["thumbnail"])
                    if thumb.is_file():
                        thumb.unlink()
                except (OSError, ValueError):
                    pass
            return item
    raise ValueError("That pose is no longer in the Pose Library")


def index_text(poses) -> str:
    """The ``poses.idx`` text for ``poses`` (``list_poses`` entries, native index format 1)."""
    lines = [f"{INDEX_MAGIC}\t{INDEX_FORMAT}\t{len(poses)}"]
    for item in poses:
        name = " ".join(str(item["name"]).replace("\t", " ").splitlines()).strip()
        lines.append(f"{int(item['id'])}\t{1 if item['builtin'] else 0}\t{name}")
    return "\n".join(lines) + "\n"


def write_index(store_dir=None) -> Path:
    """Rewrite ``poses.idx`` from the library; returns its path."""
    from .file_ops import _atomic_write
    directory = _dir(store_dir)
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / INDEX_NAME
    _atomic_write(path, index_text(list_poses(store_dir)).encode("utf-8"))
    return path


def ensure_index(store_dir=None):
    """Write ``poses.idx`` when it is missing or stale; returns its path, or
    ``None`` when the folder cannot be written (the drawer then falls back to
    the built-in names)."""
    try:
        directory = _dir(store_dir)
        path = directory / INDEX_NAME
        text = index_text(list_poses(store_dir))
        try:
            if path.read_text(encoding="utf-8") == text:
                return path
        except (OSError, ValueError):
            pass
        return write_index(store_dir)
    except OSError:
        return None


__all__ = [
    "BUILTIN_POSES", "DEFAULT_MASK", "FACE_DETAIL_GROUPS", "FORMAT", "HAND_DETAIL_GROUPS",
    "HERO_TAG_MAX", "INDEX_FORMAT", "INDEX_MAGIC", "INDEX_NAME", "LOWER_CONTROLS",
    "LOWER_IK_FIELDS", "MASK_MODES", "MAX_POSE_ID", "MAX_USER_POSES", "NAME_MAX", "POSE_LAYERS",
    "STORE_DIR_ENV", "STORE_NAME", "SUPPORTED_FORMATS", "THUMBS_DIR_NAME", "THUMB_SIZE",
    "UPPER_CONTROLS", "UPPER_IK_LIMBS", "USER_ID_BASE", "apply_layers", "apply_pose_with_mask",
    "clean_hero_tag", "clean_name", "clean_thumbnail_name", "default_store_dir", "delete_pose",
    "ensure_index", "extract_layers", "get_pose", "index_text", "list_poses",
    "load_pose_thumbnail", "render_placeholder_pose_thumb", "save_pose", "save_pose_thumbnail",
    "thumbnail_path", "unique_name", "validate_layers", "validate_mask", "write_index",
]
