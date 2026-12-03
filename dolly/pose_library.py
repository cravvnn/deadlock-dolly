"""Pose Library: reusable character poses for the Scene sandbox Rig drawer.

A library pose holds only a character's *pose layers* (``POSE_LAYERS``): the
quick controls, bone overrides, hands, face, expression, extras and limb IK.
It never stores the base preset, a clip, cloth settings or bodygroups, so
applying it keeps the character's own look and motion setup.

Six curated built-in poses (ids ``0..5``) ship with Dolly and work on every
riggable hero (they only use the shared quick controls and detail sliders).
User poses live beside them in::

    %LOCALAPPDATA%\\DeadlockDolly\\pose_library\\poses.json

    {"format": 1, "poses": [{"id": 100, "name": "Haze Pose 1", "pose": {...}}]}

written atomically, at most ``MAX_USER_POSES`` entries, with deterministic
integer ids from ``USER_ID_BASE`` upwards. The native Rig drawer reads a
plain index next to it (``poses.idx``, UTF-8, LF, tab separated)::

    DLYPLIB1\\t1\\t<count>
    <id>\\t<builtin 0|1>\\t<name>

built-ins first, then user poses in id order; tabs and newlines never reach
a name. ``ensure_index`` writes it when a Stage or Scene sandbox session
starts, so the drawer always lists the built-ins.
"""
from __future__ import annotations

import json
import os
from pathlib import Path

from . import rig_pose

FORMAT = 1
INDEX_MAGIC = "DLYPLIB1"
INDEX_NAME = "poses.idx"
STORE_NAME = "poses.json"
STORE_DIR_ENV = "DOLLY_POSE_LIBRARY_DIR"
POSE_LAYERS = ("controls", "bones", "hands", "face", "face_expr", "extras", "ik")
MAX_USER_POSES = 128
USER_ID_BASE = 100
MAX_POSE_ID = 65535
NAME_MAX = 64
NAME_MAX_BYTES = 255
MAX_STORE_BYTES = 8 * 1024 * 1024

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
    return Path(store_dir) if store_dir is not None else default_store_dir()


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


def extract_layers(pose) -> dict:
    """The library layers of ``pose`` (validated; ``{}`` when it holds none)."""
    current = rig_pose.validate(pose)
    return {name: current[name] for name in POSE_LAYERS if name in current}


def validate_layers(layers, label: str = "Library pose") -> dict:
    """A normalized library pose; raises for anything but valid pose layers."""
    if not isinstance(layers, dict) or set(layers) - set(POSE_LAYERS):
        raise ValueError(f"{label} must hold only {', '.join(POSE_LAYERS)}")
    return extract_layers(rig_pose.validate(layers, label))


def apply_layers(pose, layers) -> dict:
    """``pose`` with its pose layers replaced by ``layers``; the base preset,
    clip, cloth and bodygroups are kept."""
    current = rig_pose.validate(pose)
    result = {name: value for name, value in current.items() if name not in POSE_LAYERS}
    result.update(validate_layers(layers))
    return rig_pose.validate(result)


def _builtins() -> list[dict]:
    return [{"id": index, "name": name, "builtin": True, "pose": validate_layers(layers)}
            for index, (name, layers) in enumerate(BUILTIN_POSES)]


def _load_user(store_dir) -> list[dict]:
    """The stored user poses (invalid or duplicate entries are skipped)."""
    path = _dir(store_dir) / STORE_NAME
    try:
        if path.stat().st_size > MAX_STORE_BYTES:
            return []
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    if not isinstance(data, dict) or data.get("format") != FORMAT \
            or not isinstance(data.get("poses"), list):
        return []
    poses, seen = [], set()
    for entry in data["poses"]:
        try:
            identity = entry["id"]
            if isinstance(identity, bool) or not isinstance(identity, int) \
                    or not USER_ID_BASE <= identity <= MAX_POSE_ID or identity in seen:
                continue
            poses.append({"id": identity, "name": clean_name(entry["name"]), "builtin": False,
                          "pose": validate_layers(entry["pose"])})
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
    data = {"format": FORMAT,
            "poses": [{"id": item["id"], "name": item["name"], "pose": item["pose"]}
                      for item in poses]}
    _atomic_write(directory / STORE_NAME,
                  (json.dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8"))


def list_poses(store_dir=None) -> list[dict]:
    """Built-in poses then user poses: ``{"id", "name", "builtin", "pose"}``."""
    return _builtins() + _load_user(store_dir)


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


def save_pose(name, pose, store_dir=None) -> dict:
    """Save the pose layers of ``pose`` under ``name``; returns the new entry
    and rewrites the index. Raises for an empty pose or a full library."""
    layers = extract_layers(pose)
    if not layers:
        raise ValueError("Pose the character first before saving to the library")
    name = clean_name(name)
    poses = _load_user(store_dir)
    if len(poses) >= MAX_USER_POSES:
        raise ValueError(f"The Pose Library holds at most {MAX_USER_POSES} saved poses")
    identity = max((item["id"] for item in poses), default=USER_ID_BASE - 1) + 1
    if identity > MAX_POSE_ID:
        raise ValueError("The Pose Library is full")
    entry = {"id": identity, "name": name, "builtin": False, "pose": layers}
    _store_user(poses + [entry], store_dir)
    write_index(store_dir)
    return entry


def delete_pose(pose_id, store_dir=None) -> dict:
    """Remove one user pose (built-ins cannot be removed); returns the removed
    entry and rewrites the index."""
    if isinstance(pose_id, bool) or not isinstance(pose_id, int):
        raise ValueError("Choose a pose from the library")
    if 0 <= pose_id < len(BUILTIN_POSES):
        raise ValueError("Built-in poses cannot be removed")
    poses = _load_user(store_dir)
    for at, item in enumerate(poses):
        if item["id"] == pose_id:
            _store_user(poses[:at] + poses[at + 1:], store_dir)
            write_index(store_dir)
            return item
    raise ValueError("That pose is no longer in the Pose Library")


def index_text(poses) -> str:
    """The ``poses.idx`` text for ``poses`` (``list_poses`` entries)."""
    lines = [f"{INDEX_MAGIC}\t{FORMAT}\t{len(poses)}"]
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
    "BUILTIN_POSES", "FORMAT", "INDEX_MAGIC", "INDEX_NAME", "MAX_POSE_ID", "MAX_USER_POSES",
    "NAME_MAX", "POSE_LAYERS", "STORE_DIR_ENV", "STORE_NAME", "USER_ID_BASE", "apply_layers",
    "clean_name", "default_store_dir", "delete_pose", "ensure_index", "extract_layers",
    "get_pose", "index_text", "list_poses", "save_pose", "unique_name", "validate_layers",
    "write_index",
]
