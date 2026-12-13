"""Offline external mocap retargeter (.bvh / .glb / .gltf) for Deadlock Dolly.

Pure-stdlib parser, humanoid bone mapper, rest-pose quaternion delta transfer,
floor foot-lock clamp, and budget-aware keyframe decimation into Dolly's
``anim_timeline`` pose keys.

Coordinate conventions
----------------------
* Standard BVH / glTF / Mixamo skeletons are right-handed Y-up (+Y up, +Z
  forward, +X character left).
* Deadlock / Source 2 character model space (:mod:`dolly.rig_pose`,
  ``native/src/dolly_rig_pose.cpp``) is right-handed Z-up (+X forward, +Y
  character left, +Z up).
* The axis permutation ``(x, y, z)_yup -> (z, x, y)_zup`` has determinant +1,
  so any Y-up quaternion ``(qx, qy, qz, qw)`` maps cleanly to Z-up as
  ``(qz, qx, qy, qw)``.
* Dolly's bone override angles ``[pitch, yaw, roll]`` (degrees in ``+/-180``)
  compose as ``Rz(yaw) * Ry(pitch) * Rx(roll)`` (matching
  ``rig::angles_quat`` and :func:`dolly.anim_timeline._angles_quat`).

Pure offline: no game access, no third-party dependencies.
"""
from __future__ import annotations

import base64
import copy
from dataclasses import dataclass, field
import json
import math
from pathlib import Path
import re
import struct
from typing import Any, Mapping, Sequence

from . import anim_timeline, rig_pose

MAX_MOCAP_FILE_BYTES = 64 * 1024 * 1024
MAX_MOCAP_JOINTS = 512
MAX_MOCAP_FRAMES = 60_000
DEFAULT_SAMPLE_HZ = 12.0
DEFAULT_RDP_TOLERANCE_DEG = 1.5
ZERO_ANGLE_EPS_DEG = 0.05

# glTF 2.0 constants
_GLB_MAGIC = b"glTF"
_GLB_VERSION = 2
_GLB_CHUNK_JSON = 0x4E4F534A
_GLB_CHUNK_BIN = 0x004E4942
_GLTF_COMPONENT_FORMAT = {
    5120: ("b", 1, 127.0),     # BYTE
    5121: ("B", 1, 255.0),     # UNSIGNED_BYTE
    5122: ("h", 2, 32767.0),   # SHORT
    5123: ("H", 2, 65535.0),   # UNSIGNED_SHORT
    5125: ("I", 4, 1.0),       # UNSIGNED_INT
    5126: ("f", 4, 1.0),       # FLOAT
}
_GLTF_TYPE_COUNTS = {
    "SCALAR": 1,
    "VEC2": 2,
    "VEC3": 3,
    "VEC4": 4,
    "MAT4": 16,
}

# Bone priority (lower number = higher priority when capping to MAX_BONES_PER_OBJECT).
CORE_DEADLOCK_BONES: tuple[str, ...] = (
    "pelvis",
    "spine_0", "spine_1", "spine_2", "spine_3",
    "neck_0", "head",
    "clavicle_L", "arm_upper_L", "arm_lower_L", "hand_L",
    "clavicle_R", "arm_upper_R", "arm_lower_R", "hand_R",
    "leg_upper_L", "leg_lower_L", "ankle_L", "ball_L",
    "leg_upper_R", "leg_lower_R", "ankle_R", "ball_R",
)

FOOT_DEADLOCK_BONES: frozenset[str] = frozenset((
    "ankle_L", "ankle_R", "ball_L", "ball_R",
))

# Clean-room canonical lookup: normalized lowercase token key -> Deadlock bone name.
# Covers Mixamo, Rokoko Studio, Blender Rigify, VRM / Unity Humanoid, and native
# Deadlock names. Normalization strips rig prefixes (mixamorig:, DEF-, ORG-, etc.)
# and collapses separators.
HUMANOID_BONE_MAP: dict[str, str] = {
    # -- Core body (Deadlock / Mixamo / Rokoko / VRM / Rigify) -----------------
    "pelvis": "pelvis",
    "hips": "pelvis",
    "hip": "pelvis",
    "root": "pelvis",
    "cog": "pelvis",

    "spine": "spine_0",
    "spine0": "spine_0",
    "spine00": "spine_0",
    "spine000": "spine_0",
    "lowerback": "spine_0",
    "waist": "spine_0",

    "spine1": "spine_1",
    "spine01": "spine_1",
    "spine001": "spine_1",
    "abdomen": "spine_1",
    "chest": "spine_1",

    "spine2": "spine_2",
    "spine02": "spine_2",
    "spine002": "spine_2",
    "upperchest": "spine_2",
    "ribcage": "spine_2",
    "torso": "spine_2",

    "spine3": "spine_3",
    "spine03": "spine_3",
    "spine003": "spine_3",

    "neck": "neck_0",
    "neck0": "neck_0",
    "neck1": "neck_0",
    "spine004": "neck_0",
    "spine005": "neck_0",

    "head": "head",
    "spine006": "head",

    # -- Left Arm --------------------------------------------------------------
    "claviclel": "clavicle_L",
    "leftclavicle": "clavicle_L",
    "leftshoulder": "clavicle_L",
    "shoulderl": "clavicle_L",
    "leftcollar": "clavicle_L",
    "collarl": "clavicle_L",

    "armupperl": "arm_upper_L",
    "leftarm": "arm_upper_L",
    "leftupperarm": "arm_upper_L",
    "upperarml": "arm_upper_L",
    "upperarml001": "arm_upper_L",
    "arml": "arm_upper_L",

    "armlowerl": "arm_lower_L",
    "leftforearm": "arm_lower_L",
    "leftlowerarm": "arm_lower_L",
    "lowerarml": "arm_lower_L",
    "forearml": "arm_lower_L",
    "forearml001": "arm_lower_L",

    "handl": "hand_L",
    "lefthand": "hand_L",
    "leftwrist": "hand_L",
    "wristl": "hand_L",

    # -- Right Arm -------------------------------------------------------------
    "clavicler": "clavicle_R",
    "rightclavicle": "clavicle_R",
    "rightshoulder": "clavicle_R",
    "shoulderr": "clavicle_R",
    "rightcollar": "clavicle_R",
    "collarr": "clavicle_R",

    "armupperr": "arm_upper_R",
    "rightarm": "arm_upper_R",
    "rightupperarm": "arm_upper_R",
    "upperarmr": "arm_upper_R",
    "upperarmr001": "arm_upper_R",
    "armr": "arm_upper_R",

    "armlowerr": "arm_lower_R",
    "rightforearm": "arm_lower_R",
    "rightlowerarm": "arm_lower_R",
    "lowerarmr": "arm_lower_R",
    "forearmr": "arm_lower_R",
    "forearmr001": "arm_lower_R",

    "handr": "hand_R",
    "righthand": "hand_R",
    "rightwrist": "hand_R",
    "wristr": "hand_R",

    # -- Left Leg --------------------------------------------------------------
    "legupperl": "leg_upper_L",
    "leftupleg": "leg_upper_L",
    "leftupperleg": "leg_upper_L",
    "leftthigh": "leg_upper_L",
    "thighl": "leg_upper_L",
    "thighl001": "leg_upper_L",
    "upperlegl": "leg_upper_L",
    "uplegl": "leg_upper_L",

    "leglowerl": "leg_lower_L",
    "leftleg": "leg_lower_L",
    "leftlowerleg": "leg_lower_L",
    "leftshin": "leg_lower_L",
    "leftcalf": "leg_lower_L",
    "shinl": "leg_lower_L",
    "shinl001": "leg_lower_L",
    "calfl": "leg_lower_L",
    "lowerlegl": "leg_lower_L",

    "anklel": "ankle_L",
    "leftfoot": "ankle_L",
    "leftankle": "ankle_L",
    "footl": "ankle_L",

    "balll": "ball_L",
    "lefttoebase": "ball_L",
    "lefttoes": "ball_L",
    "lefttoe": "ball_L",
    "toel": "ball_L",
    "toesl": "ball_L",

    # -- Right Leg -------------------------------------------------------------
    "legupperr": "leg_upper_R",
    "rightupleg": "leg_upper_R",
    "rightupperleg": "leg_upper_R",
    "rightthigh": "leg_upper_R",
    "thighr": "leg_upper_R",
    "thighr001": "leg_upper_R",
    "upperlegr": "leg_upper_R",
    "uplegr": "leg_upper_R",

    "leglowerr": "leg_lower_R",
    "rightleg": "leg_lower_R",
    "rightlowerleg": "leg_lower_R",
    "rightshin": "leg_lower_R",
    "rightcalf": "leg_lower_R",
    "shinr": "leg_lower_R",
    "shinr001": "leg_lower_R",
    "calfr": "leg_lower_R",
    "lowerlegr": "leg_lower_R",

    "ankler": "ankle_R",
    "rightfoot": "ankle_R",
    "rightankle": "ankle_R",
    "footr": "ankle_R",

    "ballr": "ball_R",
    "righttoebase": "ball_R",
    "righttoes": "ball_R",
    "righttoe": "ball_R",
    "toer": "ball_R",
    "toesr": "ball_R",
}


def _register_finger_aliases() -> None:
    """Populate Mixamo, Rokoko, VRM, Rigify and Deadlock finger bone aliases."""
    finger_specs = (
        ("thumb", ("thumb",)),
        ("index", ("index",)),
        ("middle", ("middle",)),
        ("ring", ("ring",)),
        ("pinky", ("pinky", "little")),
    )
    for dl_finger, aliases in finger_specs:
        for side_dl, side_word, side_short in (("L", "left", "l"), ("R", "right", "r")):
            # Direct Deadlock names
            HUMANOID_BONE_MAP[f"finger{dl_finger}meta{side_short}"] = (
                f"finger_{dl_finger}_meta_{side_dl}"
            )
            for idx in (0, 1, 2):
                HUMANOID_BONE_MAP[f"finger{dl_finger}{idx}{side_short}"] = (
                    f"finger_{dl_finger}_{idx}_{side_dl}"
                )
            for alias in aliases:
                # Mixamo: LeftHandIndex1..3 -> finger_index_0..2_L
                for mx_idx, dl_idx in ((1, 0), (2, 1), (3, 2)):
                    HUMANOID_BONE_MAP[f"{side_word}hand{alias}{mx_idx}"] = (
                        f"finger_{dl_finger}_{dl_idx}_{side_dl}"
                    )
                # VRM / Rokoko: leftIndexProximal / Intermediate / Medial / Distal
                if dl_finger == "thumb":
                    HUMANOID_BONE_MAP[f"{side_word}{alias}metacarpal"] = f"finger_thumb_0_{side_dl}"
                    HUMANOID_BONE_MAP[f"{side_word}{alias}proximal"] = f"finger_thumb_0_{side_dl}"
                    HUMANOID_BONE_MAP[f"{side_word}{alias}medial"] = f"finger_thumb_1_{side_dl}"
                    HUMANOID_BONE_MAP[f"{side_word}{alias}intermediate"] = (
                        f"finger_thumb_1_{side_dl}"
                    )
                    HUMANOID_BONE_MAP[f"{side_word}{alias}distal"] = f"finger_thumb_2_{side_dl}"
                else:
                    HUMANOID_BONE_MAP[f"{side_word}{alias}metacarpal"] = (
                        f"finger_{dl_finger}_meta_{side_dl}"
                    )
                    HUMANOID_BONE_MAP[f"{side_word}{alias}proximal"] = (
                        f"finger_{dl_finger}_0_{side_dl}"
                    )
                    HUMANOID_BONE_MAP[f"{side_word}{alias}medial"] = (
                        f"finger_{dl_finger}_1_{side_dl}"
                    )
                    HUMANOID_BONE_MAP[f"{side_word}{alias}intermediate"] = (
                        f"finger_{dl_finger}_1_{side_dl}"
                    )
                    HUMANOID_BONE_MAP[f"{side_word}{alias}distal"] = (
                        f"finger_{dl_finger}_2_{side_dl}"
                    )
                # Blender Rigify: DEF-thumb.01.L..03.L and DEF-f_index.01.L..03.L
                rigify_stems = (alias,) if dl_finger == "thumb" else (f"f{alias}", alias)
                for stem in rigify_stems:
                    for rg_idx, dl_idx in (("01", 0), ("02", 1), ("03", 2)):
                        HUMANOID_BONE_MAP[f"{stem}{rg_idx}{side_short}"] = (
                            f"finger_{dl_finger}_{dl_idx}_{side_dl}"
                        )
                        HUMANOID_BONE_MAP[f"{stem}{side_short}{rg_idx}"] = (
                            f"finger_{dl_finger}_{dl_idx}_{side_dl}"
                        )


_register_finger_aliases()

_PREFIX_RE = re.compile(
    r"^(?:mixamorig\d*[:_]|def[-_]|org[-_]|mch[-_]|bip\d*[-_ ]|valvebiped\.bip\d*[-_]|"
    r"armature[:_/]|skeleton[:_/]|j_bip_[clr]_?)",
    re.IGNORECASE,
)
_NON_ALNUM_RE = re.compile(r"[^a-z0-9]+")


# -- Data structures -----------------------------------------------------------

@dataclass(frozen=True)
class MocapJoint:
    name: str
    parent: int  # -1 for root
    offset: tuple[float, float, float] = (0.0, 0.0, 0.0)
    rest_rot: tuple[float, float, float, float] = (0.0, 0.0, 0.0, 1.0)  # xyzw
    channels: tuple[str, ...] = ()


@dataclass(frozen=True)
class MocapFrame:
    time_s: float
    rotations: dict[str, tuple[float, float, float, float]] = field(default_factory=dict)
    translations: dict[str, tuple[float, float, float]] = field(default_factory=dict)


@dataclass
class MocapClip:
    source_format: str
    source_name: str
    frame_time: float
    joints: list[MocapJoint]
    frames: list[MocapFrame]

    @property
    def duration_s(self) -> float:
        if not self.frames:
            return 0.0
        return max(0.0, float(self.frames[-1].time_s) - float(self.frames[0].time_s))


@dataclass
class RetargetedKey:
    time_s: float
    pose: dict[str, Any]
    foot_z_before: float | None = None
    foot_z_after: float | None = None


@dataclass
class RetargetResult:
    keys: list[RetargetedKey]
    mapped_bones: dict[str, str]   # source_joint -> deadlock_bone
    bone_keys: dict[str, str]      # deadlock_bone -> rig_pose 8-hex key_text
    unmapped_bones: list[str]
    source_duration_s: float
    dropped_frames: int = 0


# -- Quaternion & math primitives (xyzw) ---------------------------------------

def quat_normalize(q: Sequence[float]) -> tuple[float, float, float, float]:
    x, y, z, w = float(q[0]), float(q[1]), float(q[2]), float(q[3])
    norm = math.sqrt(x * x + y * y + z * z + w * w)
    if not math.isfinite(norm) or norm < 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    return (x / norm, y / norm, z / norm, w / norm)


def quat_conjugate(q: Sequence[float]) -> tuple[float, float, float, float]:
    return (-float(q[0]), -float(q[1]), -float(q[2]), float(q[3]))


def quat_mul(
    a: Sequence[float], b: Sequence[float]
) -> tuple[float, float, float, float]:
    ax, ay, az, aw = float(a[0]), float(a[1]), float(a[2]), float(a[3])
    bx, by, bz, bw = float(b[0]), float(b[1]), float(b[2]), float(b[3])
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def quat_rotate_vec(
    q: Sequence[float], v: Sequence[float]
) -> tuple[float, float, float]:
    qx, qy, qz, qw = quat_normalize(q)
    vx, vy, vz = float(v[0]), float(v[1]), float(v[2])
    tx = 2.0 * (qy * vz - qz * vy)
    ty = 2.0 * (qz * vx - qx * vz)
    tz = 2.0 * (qx * vy - qy * vx)
    return (
        vx + qw * tx + (qy * tz - qz * ty),
        vy + qw * ty + (qz * tx - qx * tz),
        vz + qw * tz + (qx * ty - qy * tx),
    )


def quat_axis_angle(
    axis: Sequence[float], radians: float
) -> tuple[float, float, float, float]:
    ax, ay, az = float(axis[0]), float(axis[1]), float(axis[2])
    length = math.sqrt(ax * ax + ay * ay + az * az)
    if not math.isfinite(radians) or length < 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    half = radians * 0.5
    s = math.sin(half) / length
    return (ax * s, ay * s, az * s, math.cos(half))


def quat_slerp(
    a: Sequence[float], b: Sequence[float], u: float
) -> tuple[float, float, float, float]:
    qa = quat_normalize(a)
    qb = quat_normalize(b)
    dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3]
    if dot < 0.0:
        qb = (-qb[0], -qb[1], -qb[2], -qb[3])
        dot = -dot
    if dot > 0.9995:
        return quat_normalize((
            qa[0] + (qb[0] - qa[0]) * u,
            qa[1] + (qb[1] - qa[1]) * u,
            qa[2] + (qb[2] - qa[2]) * u,
            qa[3] + (qb[3] - qa[3]) * u,
        ))
    theta = math.acos(min(1.0, max(-1.0, dot)))
    sin_t = math.sin(theta)
    wa = math.sin((1.0 - u) * theta) / sin_t
    wb = math.sin(u * theta) / sin_t
    return quat_normalize((
        qa[0] * wa + qb[0] * wb,
        qa[1] * wa + qb[1] * wb,
        qa[2] * wa + qb[2] * wb,
        qa[3] * wa + qb[3] * wb,
    ))


def quat_delta(
    q_rest: Sequence[float], q_frame: Sequence[float]
) -> tuple[float, float, float, float]:
    """Rest-pose quaternion delta ``q_rest_inv * q_frame`` on the positive-w hemisphere."""
    delta = quat_normalize(quat_mul(quat_conjugate(quat_normalize(q_rest)), quat_normalize(q_frame)))
    if delta[3] < 0.0:
        delta = (-delta[0], -delta[1], -delta[2], -delta[3])
    return delta


def euler_channels_to_quat(channels: Sequence[tuple[str, float]]) -> tuple[float, float, float, float]:
    """Compose BVH-ordered rotation channels (degrees) into a local xyzw quaternion.

    In BVH, channel sequence ``(A, B, C)`` means intrinsic A then B then C, i.e.
    ``q = q_A * q_B * q_C``. Supports all 6 rotation orders (ZXY, XYZ, YXZ, etc.).
    """
    q = (0.0, 0.0, 0.0, 1.0)
    axes = {
        "xrotation": (1.0, 0.0, 0.0),
        "yrotation": (0.0, 1.0, 0.0),
        "zrotation": (0.0, 0.0, 1.0),
    }
    for name, deg in channels:
        axis = axes.get(name.lower())
        if axis is not None:
            q = quat_mul(q, quat_axis_angle(axis, math.radians(float(deg))))
    return quat_normalize(q)


def yup_quat_to_dolly_zup(q: Sequence[float]) -> tuple[float, float, float, float]:
    """Convert right-handed Y-up (+Z fwd, +X left, +Y up) quaternion to
    Deadlock right-handed Z-up (+X fwd, +Y left, +Z up)."""
    qx, qy, qz, qw = quat_normalize(q)
    return (qz, qx, qy, qw)


def yup_vec_to_dolly_zup(v: Sequence[float]) -> tuple[float, float, float]:
    """Convert right-handed Y-up vector ``(x, y, z)`` to Z-up ``(z, x, y)``."""
    return (float(v[2]), float(v[0]), float(v[1]))


def quat_to_dolly_angles(q: Sequence[float]) -> list[float]:
    """Convert a Z-up xyzw quaternion to Dolly's ``[pitch, yaw, roll]`` degrees.

    Exact inverse of ``dolly::rig::angles_quat`` (``Rz(yaw) * Ry(pitch) * Rx(roll)``),
    clamped to ``+/-rig_pose.BONE_ANGLE_LIMIT``.
    """
    x, y, z, w = quat_normalize(q)
    roll = math.atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y))
    sin_p = min(1.0, max(-1.0, 2.0 * (w * y - z * x)))
    pitch = math.asin(sin_p)
    yaw = math.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z))
    limit = rig_pose.BONE_ANGLE_LIMIT
    out = [
        round(min(limit, max(-limit, math.degrees(pitch))), 2) + 0.0,
        round(min(limit, max(-limit, math.degrees(yaw))), 2) + 0.0,
        round(min(limit, max(-limit, math.degrees(roll))), 2) + 0.0,
    ]
    return [0.0 if abs(v) < ZERO_ANGLE_EPS_DEG else v for v in out]


def _mat4_to_trs(mat: Sequence[float]) -> tuple[
    tuple[float, float, float], tuple[float, float, float, float]
]:
    """Extract (translation, rotation xyzw) from a glTF column-major 4x4 matrix."""
    if len(mat) != 16:
        return (0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)
    tx, ty, tz = float(mat[12]), float(mat[13]), float(mat[14])
    # Column vectors of upper-left 3x3
    c0 = (float(mat[0]), float(mat[1]), float(mat[2]))
    c1 = (float(mat[4]), float(mat[5]), float(mat[6]))
    c2 = (float(mat[8]), float(mat[9]), float(mat[10]))
    sx = math.sqrt(c0[0] ** 2 + c0[1] ** 2 + c0[2] ** 2) or 1.0
    sy = math.sqrt(c1[0] ** 2 + c1[1] ** 2 + c1[2] ** 2) or 1.0
    sz = math.sqrt(c2[0] ** 2 + c2[1] ** 2 + c2[2] ** 2) or 1.0
    r00, r10, r20 = c0[0] / sx, c0[1] / sx, c0[2] / sx
    r01, r11, r21 = c1[0] / sy, c1[1] / sy, c1[2] / sy
    r02, r12, r22 = c2[0] / sz, c2[1] / sz, c2[2] / sz
    trace = r00 + r11 + r22
    if trace > 0.0:
        s = math.sqrt(trace + 1.0) * 2.0
        qw = 0.25 * s
        qx = (r21 - r12) / s
        qy = (r02 - r20) / s
        qz = (r10 - r01) / s
    elif r00 > r11 and r00 > r22:
        s = math.sqrt(1.0 + r00 - r11 - r22) * 2.0
        qw = (r21 - r12) / s
        qx = 0.25 * s
        qy = (r01 + r10) / s
        qz = (r02 + r20) / s
    elif r11 > r22:
        s = math.sqrt(1.0 + r11 - r00 - r22) * 2.0
        qw = (r02 - r20) / s
        qx = (r01 + r10) / s
        qy = 0.25 * s
        qz = (r12 + r21) / s
    else:
        s = math.sqrt(1.0 + r22 - r00 - r11) * 2.0
        qw = (r10 - r01) / s
        qx = (r02 + r20) / s
        qy = (r12 + r21) / s
        qz = 0.25 * s
    return (tx, ty, tz), quat_normalize((qx, qy, qz, qw))


# -- Bone mapping --------------------------------------------------------------

def normalize_bone_token(name: str) -> str:
    """Normalize a source bone name for canonical humanoid lookup."""
    text = str(name or "").strip()
    if not text:
        return ""
    # Strip arbitrary Maya/FBX namespace prefix like "Character1:" or "Armature|"
    if ":" in text and not text.lower().startswith("mixamorig"):
        text = text.rsplit(":", 1)[-1]
    if "|" in text:
        text = text.rsplit("|", 1)[-1]
    while True:
        stripped = _PREFIX_RE.sub("", text)
        if stripped == text:
            break
        text = stripped
    # Normalize VRM J_Bip_L_UpperArm style if side was embedded before stripping
    return _NON_ALNUM_RE.sub("", text.lower())


def load_bone_overrides(source: Mapping[str, str] | str | Path | None) -> dict[str, str]:
    """Load user bone overrides from a dict or a JSON file path.

    JSON files may hold either a flat ``{"SourceBone": "deadlock_bone"}`` map or
    ``{"bone_overrides": {"SourceBone": "deadlock_bone"}}``. Mapping a source
    bone to ``""`` explicitly skips that bone.
    """
    if source is None:
        return {}
    raw: Any
    if isinstance(source, (str, Path)):
        path = Path(source)
        raw = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(raw, dict) and isinstance(raw.get("bone_overrides"), dict):
            raw = raw["bone_overrides"]
    elif isinstance(source, Mapping):
        raw = source
    else:
        raise ValueError("bone_overrides must be a mapping or path to a JSON file")
    if not isinstance(raw, Mapping):
        raise ValueError("bone_overrides JSON must be an object mapping source bones to target bones")
    result: dict[str, str] = {}
    for src, dst in raw.items():
        if not isinstance(src, str) or not src.strip():
            continue
        if dst is None or dst == "":
            result[src.strip()] = ""
        elif isinstance(dst, str):
            result[src.strip()] = dst.strip()
        else:
            raise ValueError(f"Bone override target for {src!r} must be a bone name string")
    return result


def map_bone_name(
    source_name: str,
    bone_overrides: Mapping[str, str] | None = None,
) -> tuple[str, str] | None:
    """Map one external skeleton bone name to ``(deadlock_bone_name, rig_pose_key_text)``.

    Returns ``None`` when the bone has no humanoid mapping (or is explicitly
    unmapped via ``bone_overrides``).
    """
    if not isinstance(source_name, str) or not source_name.strip():
        return None
    raw = source_name.strip()
    if bone_overrides:
        # 1. Exact match
        if raw in bone_overrides:
            target = bone_overrides[raw]
            if not target:
                return None
            return target, rig_pose.key_text(rig_pose.bone_key(target))
        # 2. Case-insensitive match
        raw_cf = raw.casefold()
        for k, v in bone_overrides.items():
            if k.casefold() == raw_cf:
                if not v:
                    return None
                return v, rig_pose.key_text(rig_pose.bone_key(v))

    # Special-case VRM J_Bip_L_UpperArm / J_Bip_R_Hand / J_Bip_C_Spine style
    m_vrm = re.match(r"^j_bip_([clr])_(.+)$", raw, re.IGNORECASE)
    if m_vrm:
        side_char, stem = m_vrm.group(1).lower(), m_vrm.group(2)
        side_word = {"l": "left", "r": "right", "c": ""}[side_char]
        token = _NON_ALNUM_RE.sub("", f"{side_word}{stem}".lower())
    else:
        token = normalize_bone_token(raw)

    target = HUMANOID_BONE_MAP.get(token)
    if not target:
        return None
    return target, rig_pose.key_text(rig_pose.bone_key(target))


def map_skeleton_bones(
    joint_names: Sequence[str],
    bone_overrides: Mapping[str, str] | str | Path | None = None,
) -> tuple[dict[str, str], dict[str, str], list[str]]:
    """Map every joint in ``joint_names`` to unique Deadlock bones.

    Returns ``(source_to_deadlock, deadlock_to_key_text, unmapped_sources)``.
    Explicit ``bone_overrides`` win over built-in aliases; otherwise the first
    joint mapping to a Deadlock bone owns it so twist/helper duplicates never
    clobber the main joint.
    """
    overrides = load_bone_overrides(bone_overrides)
    override_keys_cf = {k.casefold() for k in overrides}
    mapped: dict[str, str] = {}
    bone_keys: dict[str, str] = {}
    used_targets: set[str] = set()
    unmapped: list[str] = []

    # Pass 1: explicit user overrides first
    for name in joint_names:
        if name.strip().casefold() not in override_keys_cf:
            continue
        hit = map_bone_name(name, overrides)
        if hit is None:
            unmapped.append(name)
            continue
        dl_name, key_hex = hit
        if dl_name not in used_targets:
            mapped[name] = dl_name
            bone_keys[dl_name] = key_hex
            used_targets.add(dl_name)

    # Pass 2: automatic clean-room humanoid lookup for remaining joints
    for name in joint_names:
        if name in mapped or name in unmapped:
            continue
        hit = map_bone_name(name, None)
        if hit is None:
            unmapped.append(name)
            continue
        dl_name, key_hex = hit
        if dl_name in used_targets:
            unmapped.append(name)
            continue
        mapped[name] = dl_name
        bone_keys[dl_name] = key_hex
        used_targets.add(dl_name)

    return mapped, bone_keys, unmapped


# -- Pure-stdlib BVH parser ----------------------------------------------------

def parse_bvh_text(text: str, *, source_name: str = "clip.bvh") -> MocapClip:
    """Parse a BVH motion-capture string into a normalized :class:`MocapClip`."""
    if not isinstance(text, str) or not text.strip():
        raise ValueError("BVH input is empty")
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    idx = 0
    total_lines = len(lines)

    if not lines or lines[0].upper() != "HIERARCHY":
        raise ValueError("BVH file must start with HIERARCHY")
    idx += 1

    joints: list[MocapJoint] = []
    # Temporary mutable records during hierarchy parse
    joint_records: list[dict[str, Any]] = []
    stack: list[int] = []  # indices into joint_records (-1 sentinel for End Site)

    motion_line_idx = -1
    while idx < total_lines:
        line = lines[idx]
        upper = line.upper()
        if upper == "MOTION":
            motion_line_idx = idx
            break
        parts = line.split()
        head = parts[0].upper()
        if head in ("ROOT", "JOINT"):
            if len(parts) < 2:
                raise ValueError(f"BVH {head} declaration is missing a name")
            if len(joint_records) >= MAX_MOCAP_JOINTS:
                raise ValueError(f"BVH exceeds maximum of {MAX_MOCAP_JOINTS} joints")
            joint_name = line[len(parts[0]):].strip()
            parent = stack[-1] if stack else -1
            if parent == -1 and head == "JOINT":
                raise ValueError("BVH JOINT declared outside ROOT hierarchy")
            rec = {
                "name": joint_name,
                "parent": parent,
                "offset": (0.0, 0.0, 0.0),
                "channels": (),
            }
            joint_records.append(rec)
            stack.append(len(joint_records) - 1)
        elif upper.startswith("END SITE") or upper == "ENDSITE":
            stack.append(-2)  # sentinel for End Site block
        elif line == "{":
            pass
        elif line == "}":
            if not stack:
                raise ValueError("Unmatched closing brace in BVH HIERARCHY")
            stack.pop()
        elif head == "OFFSET":
            if len(parts) != 4:
                raise ValueError(f"Invalid BVH OFFSET line: {line!r}")
            ox, oy, oz = float(parts[1]), float(parts[2]), float(parts[3])
            if not all(math.isfinite(v) for v in (ox, oy, oz)):
                raise ValueError("Non-finite BVH OFFSET")
            if stack and stack[-1] >= 0:
                joint_records[stack[-1]]["offset"] = (ox, oy, oz)
        elif head == "CHANNELS":
            if len(parts) < 3:
                raise ValueError(f"Invalid BVH CHANNELS line: {line!r}")
            count = int(parts[1])
            ch_names = tuple(parts[2:])
            if len(ch_names) != count:
                raise ValueError(f"BVH CHANNELS count mismatch: expected {count}, got {len(ch_names)}")
            if stack and stack[-1] >= 0:
                joint_records[stack[-1]]["channels"] = ch_names
        idx += 1

    if motion_line_idx < 0:
        raise ValueError("BVH file is missing MOTION section")
    if not joint_records:
        raise ValueError("BVH HIERARCHY contains no joints")

    for rec in joint_records:
        joints.append(MocapJoint(
            name=rec["name"],
            parent=rec["parent"],
            offset=rec["offset"],
            rest_rot=(0.0, 0.0, 0.0, 1.0),
            channels=rec["channels"],
        ))

    idx = motion_line_idx + 1
    num_frames: int | None = None
    frame_time: float | None = None
    while idx < total_lines and (num_frames is None or frame_time is None):
        line = lines[idx]
        low = line.lower()
        if low.startswith("frames:"):
            num_frames = int(line.split(":", 1)[1].strip())
            if num_frames < 0 or num_frames > MAX_MOCAP_FRAMES:
                raise ValueError(f"BVH frame count {num_frames} is out of bounds")
        elif low.startswith("frame time:"):
            frame_time = float(line.split(":", 1)[1].strip())
            if not math.isfinite(frame_time) or frame_time <= 0.0:
                raise ValueError(f"BVH Frame Time must be positive, got {frame_time!r}")
        else:
            break
        idx += 1

    if num_frames is None or frame_time is None:
        raise ValueError("BVH MOTION section must specify Frames and Frame Time")

    total_channels = sum(len(j.channels) for j in joints)
    if total_channels <= 0:
        raise ValueError("BVH HIERARCHY defines no animated channels")

    frames: list[MocapFrame] = []
    # Collect numeric tokens across remaining lines (tolerates wrapped frame lines)
    data_tokens: list[str] = []
    for line in lines[idx:]:
        data_tokens.extend(line.split())

    needed = num_frames * total_channels
    if len(data_tokens) < needed:
        # Tolerate slightly fewer rows than declared if at least 1 full frame exists
        actual_frames = len(data_tokens) // total_channels
        if actual_frames <= 0:
            raise ValueError(
                f"BVH MOTION data truncated: expected {needed} values, got {len(data_tokens)}"
            )
        num_frames = actual_frames

    cursor = 0
    for f_idx in range(num_frames):
        rotations: dict[str, tuple[float, float, float, float]] = {}
        translations: dict[str, tuple[float, float, float]] = {}
        for joint in joints:
            if not joint.channels:
                continue
            vals = [float(data_tokens[cursor + c]) for c in range(len(joint.channels))]
            cursor += len(joint.channels)
            if not all(math.isfinite(v) for v in vals):
                raise ValueError(f"Non-finite channel value in BVH frame {f_idx}")
            pos_map: dict[str, float] = {}
            rot_pairs: list[tuple[str, float]] = []
            for ch_name, val in zip(joint.channels, vals):
                ch_low = ch_name.lower()
                if ch_low in ("xposition", "yposition", "zposition"):
                    pos_map[ch_low[0]] = val
                elif ch_low in ("xrotation", "yrotation", "zrotation"):
                    rot_pairs.append((ch_low, val))
            if pos_map:
                ox, oy, oz = joint.offset
                translations[joint.name] = (
                    pos_map.get("x", ox),
                    pos_map.get("y", oy),
                    pos_map.get("z", oz),
                )
            if rot_pairs:
                rotations[joint.name] = euler_channels_to_quat(rot_pairs)
        frames.append(MocapFrame(
            time_s=round(f_idx * frame_time, 6),
            rotations=rotations,
            translations=translations,
        ))

    return MocapClip(
        source_format="bvh",
        source_name=source_name,
        frame_time=frame_time,
        joints=joints,
        frames=frames,
    )


def parse_bvh_file(path: str | Path) -> MocapClip:
    file_path = Path(path)
    size = file_path.stat().st_size
    if size > MAX_MOCAP_FILE_BYTES:
        raise ValueError(f"BVH file exceeds {MAX_MOCAP_FILE_BYTES // (1024 * 1024)} MiB limit")
    text = file_path.read_text(encoding="utf-8", errors="replace")
    return parse_bvh_text(text, source_name=file_path.name)


# -- Pure-stdlib GLB / glTF 2.0 parser -----------------------------------------

def _decode_gltf_buffer(
    buf_def: Mapping[str, Any],
    bin_chunk: bytes | None,
    base_dir: Path | None,
) -> bytes:
    uri = buf_def.get("uri")
    if uri is None:
        if bin_chunk is None:
            raise ValueError("glTF buffer has no uri and no GLB BIN chunk")
        return bin_chunk
    if not isinstance(uri, str):
        raise ValueError("glTF buffer uri must be a string")
    if uri.startswith("data:"):
        comma = uri.find(",")
        if comma < 0:
            raise ValueError("Malformed glTF data URI buffer")
        header = uri[:comma].lower()
        payload = uri[comma + 1:]
        if ";base64" not in header:
            raise ValueError("Only base64 glTF data URIs are supported")
        return base64.b64decode(payload)
    if base_dir is None:
        raise ValueError("External glTF buffer URI requires a file path on disk")
    if "://" in uri or uri.startswith("/") or "\\" in uri or ".." in Path(uri).parts:
        raise ValueError(f"Unsafe external glTF buffer URI: {uri!r}")
    resolved = (base_dir / uri).resolve()
    try:
        resolved.relative_to(base_dir.resolve())
    except ValueError as exc:
        raise ValueError(f"External glTF buffer escapes base directory: {uri!r}") from exc
    if resolved.stat().st_size > MAX_MOCAP_FILE_BYTES:
        raise ValueError("External glTF buffer exceeds size limit")
    return resolved.read_bytes()


def _read_gltf_accessor(
    gltf: Mapping[str, Any],
    buffers: Sequence[bytes],
    accessor_index: int,
) -> list[tuple[float, ...]]:
    accessors = gltf.get("accessors") or []
    buffer_views = gltf.get("bufferViews") or []
    if not 0 <= accessor_index < len(accessors):
        raise ValueError(f"glTF accessor index {accessor_index} out of range")
    acc = accessors[accessor_index]
    bv_index = acc.get("bufferView")
    if bv_index is None or not 0 <= bv_index < len(buffer_views):
        raise ValueError("glTF accessor is missing a valid bufferView")
    bv = buffer_views[bv_index]
    buf_index = bv.get("buffer", 0)
    if not 0 <= buf_index < len(buffers):
        raise ValueError("glTF bufferView references missing buffer")
    buf = buffers[buf_index]

    comp_type = acc.get("componentType")
    if comp_type not in _GLTF_COMPONENT_FORMAT:
        raise ValueError(f"Unsupported glTF accessor componentType {comp_type!r}")
    fmt_char, comp_size, norm_div = _GLTF_COMPONENT_FORMAT[comp_type]
    acc_type = acc.get("type")
    if acc_type not in _GLTF_TYPE_COUNTS:
        raise ValueError(f"Unsupported glTF accessor type {acc_type!r}")
    comp_count = _GLTF_TYPE_COUNTS[acc_type]
    count = int(acc.get("count", 0))
    if count < 0 or count > MAX_MOCAP_FRAMES * 4:
        raise ValueError(f"glTF accessor count {count} out of bounds")
    normalized = bool(acc.get("normalized", False))

    elem_size = comp_count * comp_size
    stride = int(bv.get("byteStride") or elem_size)
    if stride < elem_size:
        raise ValueError("glTF bufferView byteStride is smaller than element size")
    base_offset = int(bv.get("byteOffset", 0)) + int(acc.get("byteOffset", 0))
    end_offset = base_offset + (count - 1) * stride + elem_size if count > 0 else base_offset
    if base_offset < 0 or end_offset > len(buf):
        raise ValueError("glTF accessor reads past end of buffer")

    unpacker = struct.Struct(f"<{comp_count}{fmt_char}")
    rows: list[tuple[float, ...]] = []
    for i in range(count):
        vals = unpacker.unpack_from(buf, base_offset + i * stride)
        if normalized and comp_type != 5126:
            fvals = tuple(max(-1.0, float(v) / norm_div) for v in vals)
        else:
            fvals = tuple(float(v) for v in vals)
        rows.append(fvals)
    return rows


def _sample_gltf_channel(
    times: Sequence[float],
    values: Sequence[tuple[float, ...]],
    interpolation: str,
    t: float,
    is_quat: bool,
) -> tuple[float, ...]:
    if not times or not values:
        return (0.0, 0.0, 0.0, 1.0) if is_quat else (0.0, 0.0, 0.0)
    if interpolation == "CUBICSPLINE":
        # Each key stores [in_tangent, value, out_tangent]
        key_count = len(times)
        if len(values) < key_count * 3:
            raise ValueError("CUBICSPLINE glTF sampler output is truncated")
        val_at = lambda k: values[3 * k + 1]
    else:
        val_at = lambda k: values[k]

    if t <= times[0] or len(times) == 1:
        v = val_at(0)
        return quat_normalize(v) if is_quat else v
    if t >= times[-1]:
        v = val_at(len(times) - 1)
        return quat_normalize(v) if is_quat else v

    # Binary search bracketing interval [lo, hi]
    lo, hi = 0, len(times) - 1
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if times[mid] <= t:
            lo = mid
        else:
            hi = mid
    if interpolation == "STEP":
        v = val_at(lo)
        return quat_normalize(v) if is_quat else v
    span = times[hi] - times[lo]
    u = (t - times[lo]) / span if span > 1e-12 else 0.0
    va = val_at(lo)
    vb = val_at(hi)
    if is_quat:
        return quat_slerp(va, vb, u)
    return tuple(a + (b - a) * u for a, b in zip(va, vb))


def parse_gltf_dict(
    gltf: Mapping[str, Any],
    *,
    bin_chunk: bytes | None = None,
    base_dir: Path | None = None,
    source_format: str = "gltf",
    source_name: str = "clip.gltf",
    animation_index: int = 0,
    sample_hz: float | None = None,
) -> MocapClip:
    """Parse a decoded glTF 2.0 JSON dict + optional BIN chunk into :class:`MocapClip`."""
    if not isinstance(gltf, Mapping):
        raise ValueError("glTF JSON root must be an object")
    nodes = gltf.get("nodes") or []
    animations = gltf.get("animations") or []
    if not nodes:
        raise ValueError("glTF contains no nodes")
    if not animations:
        raise ValueError("glTF contains no animations")
    if not 0 <= animation_index < len(animations):
        raise ValueError(f"glTF animation_index {animation_index} out of range")

    buf_defs = gltf.get("buffers") or []
    buffers = [_decode_gltf_buffer(b, bin_chunk, base_dir) for b in buf_defs]

    # Determine parent index for every glTF node
    node_parent: dict[int, int] = {}
    for parent_idx, node in enumerate(nodes):
        for child_idx in node.get("children") or ():
            if isinstance(child_idx, int) and 0 <= child_idx < len(nodes):
                node_parent[child_idx] = parent_idx

    anim = animations[animation_index]
    channels = anim.get("channels") or []
    samplers = anim.get("samplers") or []
    if not channels:
        raise ValueError("glTF animation has no channels")

    # Decode all rotation/translation channels first
    decoded_channels: list[dict[str, Any]] = []
    animated_nodes: set[int] = set()
    all_times: list[float] = []

    for ch in channels:
        target = ch.get("target") or {}
        node_idx = target.get("node")
        path = target.get("path")
        sampler_idx = ch.get("sampler")
        if node_idx is None or path not in ("rotation", "translation"):
            continue
        if not 0 <= node_idx < len(nodes) or not 0 <= sampler_idx < len(samplers):
            continue
        sampler = samplers[sampler_idx]
        interp = str(sampler.get("interpolation", "LINEAR")).upper()
        if interp not in ("LINEAR", "STEP", "CUBICSPLINE"):
            interp = "LINEAR"
        t_rows = _read_gltf_accessor(gltf, buffers, int(sampler["input"]))
        v_rows = _read_gltf_accessor(gltf, buffers, int(sampler["output"]))
        times = [row[0] for row in t_rows]
        if not times:
            continue
        all_times.extend(times)
        animated_nodes.add(int(node_idx))
        decoded_channels.append({
            "node": int(node_idx),
            "path": path,
            "interpolation": interp,
            "times": times,
            "values": v_rows,
        })

    if not decoded_channels:
        raise ValueError("glTF animation contains no rotation or translation channels")

    # Collect skeleton node indices: skin joints + animated nodes + their ancestors
    selected_nodes: set[int] = set(animated_nodes)
    for skin in gltf.get("skins") or ():
        for j_idx in skin.get("joints") or ():
            if isinstance(j_idx, int) and 0 <= j_idx < len(nodes):
                selected_nodes.add(j_idx)
    # Include ancestors of selected nodes so FK hierarchy stays connected
    for n_idx in list(selected_nodes):
        cur = node_parent.get(n_idx)
        visited: set[int] = {n_idx}
        while cur is not None and cur not in visited:
            visited.add(cur)
            selected_nodes.add(cur)
            cur = node_parent.get(cur)

    # Topological ordering (parents before children)
    ordered_nodes: list[int] = []
    visited_order: set[int] = set()

    def _visit(n_idx: int) -> None:
        if n_idx in visited_order:
            return
        p = node_parent.get(n_idx)
        if p is not None and p in selected_nodes:
            _visit(p)
        visited_order.add(n_idx)
        ordered_nodes.append(n_idx)

    for n_idx in sorted(selected_nodes):
        _visit(n_idx)

    if len(ordered_nodes) > MAX_MOCAP_JOINTS:
        ordered_nodes = ordered_nodes[:MAX_MOCAP_JOINTS]

    node_to_joint_idx = {n_idx: j_idx for j_idx, n_idx in enumerate(ordered_nodes)}
    joints: list[MocapJoint] = []
    node_to_name: dict[int, str] = {}
    used_names: set[str] = set()

    for n_idx in ordered_nodes:
        node = nodes[n_idx]
        raw_name = str(node.get("name") or f"node_{n_idx}").strip() or f"node_{n_idx}"
        j_name = raw_name
        suffix = 1
        while j_name in used_names:
            j_name = f"{raw_name}_{suffix}"
            suffix += 1
        used_names.add(j_name)
        node_to_name[n_idx] = j_name

        if "matrix" in node:
            offset, rest_rot = _mat4_to_trs(node["matrix"])
        else:
            t_raw = node.get("translation") or (0.0, 0.0, 0.0)
            r_raw = node.get("rotation") or (0.0, 0.0, 0.0, 1.0)
            offset = (float(t_raw[0]), float(t_raw[1]), float(t_raw[2]))
            rest_rot = quat_normalize(r_raw)
        p_node = node_parent.get(n_idx)
        parent_j = node_to_joint_idx[p_node] if p_node in node_to_joint_idx else -1
        joints.append(MocapJoint(
            name=j_name,
            parent=parent_j,
            offset=offset,
            rest_rot=rest_rot,
            channels=(),
        ))

    # Build frame timestamps
    t_min = min(all_times)
    t_max = max(all_times)
    duration = max(0.0, t_max - t_min)
    if sample_hz is not None and sample_hz > 0 and duration > 0.0:
        dt = 1.0 / float(sample_hz)
        count = max(2, int(math.floor(duration * sample_hz + 0.5)) + 1)
        count = min(count, MAX_MOCAP_FRAMES)
        sample_times = [t_min + (duration * i / (count - 1)) for i in range(count)]
        frame_time = duration / max(1, count - 1)
    else:
        unique_times = sorted({round(t, 6) for t in all_times})
        if len(unique_times) > MAX_MOCAP_FRAMES:
            step = (len(unique_times) - 1) / (MAX_MOCAP_FRAMES - 1)
            unique_times = [unique_times[int(round(i * step))] for i in range(MAX_MOCAP_FRAMES)]
        sample_times = unique_times
        if len(sample_times) >= 2:
            diffs = [b - a for a, b in zip(sample_times, sample_times[1:]) if b - a > 1e-6]
            frame_time = min(diffs) if diffs else (1.0 / 30.0)
        else:
            frame_time = 1.0 / 30.0

    frames: list[MocapFrame] = []
    for t in sample_times:
        rotations: dict[str, tuple[float, float, float, float]] = {}
        translations: dict[str, tuple[float, float, float]] = {}
        for ch in decoded_channels:
            j_name = node_to_name.get(ch["node"])
            if j_name is None:
                continue
            is_quat = ch["path"] == "rotation"
            sampled = _sample_gltf_channel(
                ch["times"], ch["values"], ch["interpolation"], t, is_quat
            )
            if is_quat:
                rotations[j_name] = (sampled[0], sampled[1], sampled[2], sampled[3])
            else:
                translations[j_name] = (sampled[0], sampled[1], sampled[2])
        frames.append(MocapFrame(
            time_s=round(t - t_min, 6),
            rotations=rotations,
            translations=translations,
        ))

    return MocapClip(
        source_format=source_format,
        source_name=source_name,
        frame_time=frame_time,
        joints=joints,
        frames=frames,
    )


def parse_glb_bytes(
    data: bytes,
    *,
    source_name: str = "clip.glb",
    animation_index: int = 0,
    sample_hz: float | None = None,
) -> MocapClip:
    """Parse a binary GLB v2 payload into a :class:`MocapClip`."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise ValueError("GLB payload must be bytes")
    raw = bytes(data)
    if len(raw) < 12:
        raise ValueError("GLB file is truncated (smaller than 12-byte header)")
    if len(raw) > MAX_MOCAP_FILE_BYTES:
        raise ValueError("GLB file exceeds size limit")
    magic, version, total_len = struct.unpack_from("<4sII", raw, 0)
    if magic != _GLB_MAGIC or version != _GLB_VERSION:
        raise ValueError("Not a valid glTF 2.0 GLB binary file")
    if total_len > len(raw) or total_len < 12:
        raise ValueError("GLB header length exceeds available data")

    json_chunk: bytes | None = None
    bin_chunk: bytes | None = None
    offset = 12
    while offset + 8 <= total_len:
        chunk_len, chunk_type = struct.unpack_from("<II", raw, offset)
        offset += 8
        if offset + chunk_len > total_len:
            raise ValueError("GLB chunk length exceeds file bounds")
        chunk_data = raw[offset:offset + chunk_len]
        offset += chunk_len
        if chunk_type == _GLB_CHUNK_JSON and json_chunk is None:
            json_chunk = chunk_data
        elif chunk_type == _GLB_CHUNK_BIN and bin_chunk is None:
            bin_chunk = chunk_data

    if json_chunk is None:
        raise ValueError("GLB file is missing its JSON chunk")
    gltf = json.loads(json_chunk.decode("utf-8"))
    return parse_gltf_dict(
        gltf,
        bin_chunk=bin_chunk,
        base_dir=None,
        source_format="glb",
        source_name=source_name,
        animation_index=animation_index,
        sample_hz=sample_hz,
    )


def load_mocap(
    path: str | Path,
    *,
    animation_index: int = 0,
    sample_hz: float | None = None,
) -> MocapClip:
    """Load a ``.bvh``, ``.glb``, or ``.gltf`` mocap file from disk."""
    file_path = Path(path)
    if not file_path.is_file():
        raise FileNotFoundError(f"Mocap file not found: {file_path}")
    size = file_path.stat().st_size
    if size > MAX_MOCAP_FILE_BYTES:
        raise ValueError(f"Mocap file exceeds {MAX_MOCAP_FILE_BYTES // (1024 * 1024)} MiB limit")
    ext = file_path.suffix.lower()
    if ext == ".bvh":
        return parse_bvh_file(file_path)
    if ext == ".glb":
        return parse_glb_bytes(
            file_path.read_bytes(),
            source_name=file_path.name,
            animation_index=animation_index,
            sample_hz=sample_hz,
        )
    if ext == ".gltf":
        gltf = json.loads(file_path.read_text(encoding="utf-8"))
        return parse_gltf_dict(
            gltf,
            bin_chunk=None,
            base_dir=file_path.parent,
            source_format="gltf",
            source_name=file_path.name,
            animation_index=animation_index,
            sample_hz=sample_hz,
        )
    raise ValueError(f"Unsupported mocap format {ext!r}; expected .bvh, .glb, or .gltf")


# -- Forward kinematics, retargeting & foot-lock -------------------------------

def _compute_fk_world_positions(
    joints: Sequence[MocapJoint],
    frame: MocapFrame,
    *,
    source_up: str = "y",
    unit_scale: float = 1.0,
) -> list[tuple[float, float, float]]:
    """Compute world-space joint positions in Dolly's Z-up space for one frame."""
    world_pos: list[tuple[float, float, float]] = []
    world_rot: list[tuple[float, float, float, float]] = []
    for joint in joints:
        local_t = frame.translations.get(joint.name, joint.offset)
        local_r = frame.rotations.get(joint.name, joint.rest_rot)
        if joint.parent < 0:
            wp = local_t
            wr = quat_normalize(local_r)
        else:
            pp = world_pos[joint.parent]
            pr = world_rot[joint.parent]
            rt = quat_rotate_vec(pr, local_t)
            wp = (pp[0] + rt[0], pp[1] + rt[1], pp[2] + rt[2])
            wr = quat_normalize(quat_mul(pr, local_r))
        world_pos.append(wp)
        world_rot.append(wr)

    result: list[tuple[float, float, float]] = []
    for p in world_pos:
        if source_up.lower() == "y":
            zx, zy, zz = yup_vec_to_dolly_zup(p)
        else:
            zx, zy, zz = float(p[0]), float(p[1]), float(p[2])
        result.append((zx * unit_scale, zy * unit_scale, zz * unit_scale))
    return result


def _is_foot_joint(joint_name: str, deadlock_bone: str | None) -> bool:
    if deadlock_bone in FOOT_DEADLOCK_BONES:
        return True
    low = joint_name.lower()
    return any(tok in low for tok in ("foot", "ankle", "toe", "ball"))


def _resample_clip(
    clip: MocapClip,
    *,
    sample_hz: float,
    max_duration_s: float | None = None,
) -> list[MocapFrame]:
    """Resample ``clip.frames`` uniformly at ``sample_hz`` up to ``max_duration_s``."""
    if not clip.frames:
        return []
    if len(clip.frames) == 1:
        return [clip.frames[0]]
    hz = float(sample_hz)
    if not math.isfinite(hz) or hz <= 0.0:
        raise ValueError("sample_hz must be a positive number")
    src_dur = clip.duration_s
    if max_duration_s is not None:
        max_d = float(max_duration_s)
        if not math.isfinite(max_d) or max_d < 0.0:
            raise ValueError("max_duration_s must be non-negative")
        target_dur = min(src_dur, max_d)
    else:
        target_dur = src_dur

    if target_dur <= 1e-6:
        return [clip.frames[0]]

    t0 = clip.frames[0].time_s
    step = 1.0 / hz
    times: list[float] = []
    t = 0.0
    while t < target_dur - 1e-6:
        times.append(t)
        t += step
    times.append(target_dur)

    src_times = [f.time_s - t0 for f in clip.frames]
    sampled: list[MocapFrame] = []
    cursor = 0
    last_idx = len(clip.frames) - 1
    for target_t in times:
        while cursor < last_idx - 1 and src_times[cursor + 1] <= target_t:
            cursor += 1
        fa = clip.frames[cursor]
        fb = clip.frames[min(cursor + 1, last_idx)]
        ta = src_times[cursor]
        tb = src_times[min(cursor + 1, last_idx)]
        span = tb - ta
        u = min(1.0, max(0.0, (target_t - ta) / span)) if span > 1e-9 else 0.0

        rots: dict[str, tuple[float, float, float, float]] = {}
        for j_name in set(fa.rotations) | set(fb.rotations):
            qa = fa.rotations.get(j_name, (0.0, 0.0, 0.0, 1.0))
            qb = fb.rotations.get(j_name, qa)
            rots[j_name] = quat_slerp(qa, qb, u)

        trans: dict[str, tuple[float, float, float]] = {}
        for j_name in set(fa.translations) | set(fb.translations):
            pa = fa.translations.get(j_name)
            pb = fb.translations.get(j_name)
            if pa is None:
                pa = pb
            if pb is None:
                pb = pa
            if pa is not None and pb is not None:
                trans[j_name] = (
                    pa[0] + (pb[0] - pa[0]) * u,
                    pa[1] + (pb[1] - pa[1]) * u,
                    pa[2] + (pb[2] - pa[2]) * u,
                )
        sampled.append(MocapFrame(time_s=round(target_t, 4), rotations=rots, translations=trans))
    return sampled


def _prioritize_bones(
    bones: dict[str, list[float]],
    key_to_dl: Mapping[str, str],
    max_bones: int,
) -> dict[str, list[float]]:
    if len(bones) <= max_bones:
        return bones
    core_rank = {name: i for i, name in enumerate(CORE_DEADLOCK_BONES)}

    def _sort_key(item: tuple[str, list[float]]) -> tuple[int, float, str]:
        hex_key, angles = item
        dl_name = key_to_dl.get(hex_key, "")
        rank = core_rank.get(dl_name, len(CORE_DEADLOCK_BONES))
        mag = max(abs(a) for a in angles)
        return (rank, -mag, hex_key)

    kept = sorted(bones.items(), key=_sort_key)[:max_bones]
    return dict(sorted(kept))


def _pose_interp_error(
    a: RetargetedKey, b: RetargetedKey, mid: RetargetedKey
) -> float:
    """Maximum angular (degrees) or root-position deviation of ``mid`` from linear a->b."""
    span = b.time_s - a.time_s
    u = (mid.time_s - a.time_s) / span if span > 1e-9 else 0.0
    max_err = 0.0

    bones_a = a.pose.get("bones", {})
    bones_b = b.pose.get("bones", {})
    bones_m = mid.pose.get("bones", {})
    for k in set(bones_a) | set(bones_b) | set(bones_m):
        va = bones_a.get(k, (0.0, 0.0, 0.0))
        vb = bones_b.get(k, (0.0, 0.0, 0.0))
        vm = bones_m.get(k, (0.0, 0.0, 0.0))
        for ca, cb, cm in zip(va, vb, vm):
            interp = ca + (cb - ca) * u
            err = abs(cm - interp)
            if err > max_err:
                max_err = err

    ra = a.pose.get("root_pos", (0.0, 0.0, 0.0))
    rb = b.pose.get("root_pos", (0.0, 0.0, 0.0))
    rm = mid.pose.get("root_pos", (0.0, 0.0, 0.0))
    for ca, cb, cm in zip(ra, rb, rm):
        # 1 model unit of root shift is roughly comparable to 1 degree of posture change
        err = abs(cm - (ca + (cb - ca) * u))
        if err > max_err:
            max_err = err
    return max_err


def _rdp_indices(keys: Sequence[RetargetedKey], epsilon: float) -> list[int]:
    """Ramer-Douglas-Peucker index selection in pose space."""
    n = len(keys)
    if n <= 2 or epsilon <= 0.0:
        return list(range(n))

    keep = [False] * n
    keep[0] = True
    keep[-1] = True
    stack = [(0, n - 1)]
    while stack:
        lo, hi = stack.pop()
        if hi - lo <= 1:
            continue
        best_idx = -1
        best_err = -1.0
        for i in range(lo + 1, hi):
            err = _pose_interp_error(keys[lo], keys[hi], keys[i])
            if err > best_err:
                best_err = err
                best_idx = i
        if best_err > epsilon and best_idx >= 0:
            keep[best_idx] = True
            stack.append((lo, best_idx))
            stack.append((best_idx, hi))
    return [i for i, flag in enumerate(keep) if flag]


def decimate_keys_to_budget(
    keys: Sequence[RetargetedKey],
    *,
    max_keys: int,
    max_rows: int,
    rdp_tolerance_deg: float = DEFAULT_RDP_TOLERANCE_DEG,
    key_to_dl: Mapping[str, str] | None = None,
) -> list[RetargetedKey]:
    """Decimate retargeted pose keys via RDP + uniform fallback to fit timeline budgets.

    Guarantees ``len(result) <= max_keys`` and
    ``sum(rig_pose.row_count(k.pose) for k in result) <= max_rows``.
    """
    if not keys or max_keys <= 0 or max_rows <= 0:
        return []

    def _rows(seq: Sequence[RetargetedKey]) -> int:
        return sum(rig_pose.row_count(k.pose) for k in seq)

    def _fits(seq: Sequence[RetargetedKey]) -> bool:
        return len(seq) <= max_keys and _rows(seq) <= max_rows

    # Initial RDP pass at requested tolerance
    tol = max(0.0, float(rdp_tolerance_deg))
    indices = _rdp_indices(keys, tol)
    candidate = [keys[i] for i in indices]
    if _fits(candidate):
        return candidate

    # Progressive RDP relaxation to preserve high-curvature motion peaks
    low_tol = max(tol, 0.25)
    high_tol = low_tol
    while high_tol < 720.0:
        high_tol *= 2.0
        cand_idx = _rdp_indices(keys, high_tol)
        cand = [keys[i] for i in cand_idx]
        if _fits(cand):
            # Binary search between low_tol and high_tol to retain maximum fidelity
            lo, hi = low_tol, high_tol
            best = cand
            for _ in range(10):
                mid = 0.5 * (lo + hi)
                mid_cand = [keys[i] for i in _rdp_indices(keys, mid)]
                if _fits(mid_cand):
                    best = mid_cand
                    hi = mid
                else:
                    lo = mid
            return best

    # Fallback: uniform stride selection (always keeping first and last when >= 2 fit)
    n = len(keys)
    max_rows_per_key = max((rig_pose.row_count(k.pose) for k in keys), default=1)
    safe_count = min(max_keys, n, max(1, max_rows // max(1, max_rows_per_key)))
    while safe_count >= 1:
        if safe_count == 1:
            uniform = [keys[0]]
        else:
            uniform = [
                keys[int(round(i * (n - 1) / (safe_count - 1)))]
                for i in range(safe_count)
            ]
            # Deduplicate any identical index
            dedup: list[RetargetedKey] = []
            seen_t: set[float] = set()
            for item in uniform:
                if item.time_s not in seen_t:
                    seen_t.add(item.time_s)
                    dedup.append(item)
            uniform = dedup
        if _fits(uniform):
            return uniform
        safe_count -= 1

    # Last-resort trim: shrink bone count on the first key so it strictly fits max_rows
    first = keys[0]
    pose = copy.deepcopy(first.pose)
    non_bone_rows = rig_pose.row_count(pose) - len(pose.get("bones", {}))
    allowed_bones = max(0, max_rows - non_bone_rows)
    if "bones" in pose:
        trimmed = _prioritize_bones(pose["bones"], key_to_dl or {}, allowed_bones)
        if trimmed:
            pose["bones"] = trimmed
        else:
            pose.pop("bones", None)
    pose = rig_pose.validate(pose)
    if rig_pose.row_count(pose) <= max_rows:
        return [RetargetedKey(
            time_s=first.time_s,
            pose=pose,
            foot_z_before=first.foot_z_before,
            foot_z_after=first.foot_z_after,
        )]
    return []


def retarget_mocap(
    clip: MocapClip,
    *,
    sample_hz: float = DEFAULT_SAMPLE_HZ,
    max_duration_s: float | None = None,
    foot_lock: bool = True,
    floor_z: float = 0.0,
    bone_overrides: Mapping[str, str] | str | Path | None = None,
    rdp_tolerance_deg: float = DEFAULT_RDP_TOLERANCE_DEG,
    max_keys: int = anim_timeline.MAX_POSE_KEYS,
    max_rows: int = anim_timeline.MAX_POSE_ROWS,
    unit_scale: float = 1.0,
    source_up: str = "y",
) -> RetargetResult:
    """Retarget a parsed :class:`MocapClip` into Dolly pose keys.

    Computes rest-pose quaternion deltas ``q_rest_inv * q_frame`` converted to
    Dolly's ``[pitch, yaw, roll]`` bone overrides, optional FK floor foot-lock
    clamping (``min_foot_z >= floor_z``), and RDP/uniform decimation within
    ``max_keys`` and ``max_rows``.
    """
    if not isinstance(clip, MocapClip):
        raise ValueError("clip must be a MocapClip")
    if not math.isfinite(floor_z):
        raise ValueError("floor_z must be finite")
    if not math.isfinite(unit_scale) or unit_scale <= 0.0:
        raise ValueError("unit_scale must be positive and finite")

    joint_names = [j.name for j in clip.joints]
    mapped, bone_keys, unmapped = map_skeleton_bones(joint_names, bone_overrides)
    joint_by_name = {j.name: j for j in clip.joints}
    key_to_dl = {v: k for k, v in bone_keys.items()}

    sampled_frames = _resample_clip(clip, sample_hz=sample_hz, max_duration_s=max_duration_s)
    if not sampled_frames:
        return RetargetResult(
            keys=[],
            mapped_bones=mapped,
            bone_keys=bone_keys,
            unmapped_bones=unmapped,
            source_duration_s=clip.duration_s,
            dropped_frames=0,
        )

    # Identify root joint and foot joint indices for FK root motion & foot-lock
    root_joint = next((j for j in clip.joints if j.parent < 0), clip.joints[0])
    foot_indices = [
        idx for idx, j in enumerate(clip.joints)
        if _is_foot_joint(j.name, mapped.get(j.name))
    ]

    # Reference rest root position in Dolly Z-up space
    rest_root_raw = root_joint.offset
    if source_up.lower() == "y":
        rest_root_zup = tuple(v * unit_scale for v in yup_vec_to_dolly_zup(rest_root_raw))
    else:
        rest_root_zup = tuple(float(v) * unit_scale for v in rest_root_raw)

    raw_keys: list[RetargetedKey] = []
    for frame in sampled_frames:
        bones_out: dict[str, list[float]] = {}
        for src_name, dl_name in mapped.items():
            joint = joint_by_name[src_name]
            q_frame = frame.rotations.get(src_name)
            if q_frame is None:
                continue
            q_d = quat_delta(joint.rest_rot, q_frame)
            q_zup = yup_quat_to_dolly_zup(q_d) if source_up.lower() == "y" else q_d
            angles = quat_to_dolly_angles(q_zup)
            if any(angles):
                bones_out[bone_keys[dl_name]] = angles

        bones_out = _prioritize_bones(bones_out, key_to_dl, rig_pose.MAX_BONES_PER_OBJECT)

        # Compute root translation delta (if animated) and FK foot-lock lift
        root_pos = [0.0, 0.0, 0.0]
        if root_joint.name in frame.translations:
            rt_raw = frame.translations[root_joint.name]
            if source_up.lower() == "y":
                rt_zup = tuple(v * unit_scale for v in yup_vec_to_dolly_zup(rt_raw))
            else:
                rt_zup = tuple(float(v) * unit_scale for v in rt_raw)
            root_pos = [
                rt_zup[0] - rest_root_zup[0],
                rt_zup[1] - rest_root_zup[1],
                rt_zup[2] - rest_root_zup[2],
            ]

        foot_z_before: float | None = None
        foot_z_after: float | None = None
        if foot_indices:
            fk_pos = _compute_fk_world_positions(
                clip.joints, frame, source_up=source_up, unit_scale=unit_scale
            )
            foot_z_before = min(fk_pos[i][2] for i in foot_indices)
            foot_z_after = foot_z_before
            if foot_lock and foot_z_before < floor_z:
                lift = floor_z - foot_z_before
                root_pos[2] += lift
                foot_z_after = foot_z_before + lift

        pose_dict: dict[str, Any] = {}
        if bones_out:
            pose_dict["bones"] = bones_out
        if any(abs(v) >= 1e-3 for v in root_pos):
            lim = rig_pose.ROOT_POS_LIMIT
            pose_dict["root_pos"] = [
                round(min(lim, max(-lim, v)), 4) + 0.0 for v in root_pos
            ]
        validated = rig_pose.validate(pose_dict)
        raw_keys.append(RetargetedKey(
            time_s=frame.time_s,
            pose=validated,
            foot_z_before=foot_z_before,
            foot_z_after=foot_z_after,
        ))

    decimated = decimate_keys_to_budget(
        raw_keys,
        max_keys=max_keys,
        max_rows=max_rows,
        rdp_tolerance_deg=rdp_tolerance_deg,
        key_to_dl=key_to_dl,
    )
    return RetargetResult(
        keys=decimated,
        mapped_bones=mapped,
        bone_keys=bone_keys,
        unmapped_bones=unmapped,
        source_duration_s=clip.duration_s,
        dropped_frames=max(0, len(raw_keys) - len(decimated)),
    )


# -- High-level Stage Project integration --------------------------------------

def _extract_timeline(project: Any) -> dict[str, Any]:
    if project is None:
        return {}
    if isinstance(project, Mapping):
        if "anim_timeline" in project:
            return anim_timeline.validate(project.get("anim_timeline") or {})
        if "objects" in project:
            return {}
        return anim_timeline.validate(dict(project))
    raw = getattr(project, "anim_timeline", None)
    return anim_timeline.validate(raw or {})


def import_mocap_to_stage_project(
    project: Any,
    uid: int,
    path: str | Path,
    *,
    start_s: float = 0.0,
    max_duration_s: float | None = None,
    sample_hz: float = DEFAULT_SAMPLE_HZ,
    foot_lock: bool = True,
    floor_z: float = 0.0,
    bone_overrides: Mapping[str, str] | str | Path | None = None,
    easing: str = "linear",
    replace_existing: bool = True,
    rdp_tolerance_deg: float = DEFAULT_RDP_TOLERANCE_DEG,
    unit_scale: float = 1.0,
    source_up: str = "y",
    animation_index: int = 0,
) -> dict[str, Any]:
    """Import an external ``.bvh`` / ``.glb`` / ``.gltf`` mocap clip onto character ``uid``.

    Returns a brand-new validated ``anim_timeline`` dict (without mutating
    ``project``) so the caller can commit the import as a single Undo step.
    Strictly respects :data:`dolly.anim_timeline.MAX_POSE_KEYS` and
    :data:`dolly.anim_timeline.MAX_POSE_ROWS` across the whole timeline.
    """
    if isinstance(uid, bool) or not isinstance(uid, int) or not 0 < uid <= 0xFFFFFFFF:
        raise ValueError("uid must be a valid placed character uid")
    if not isinstance(start_s, (int, float)) or isinstance(start_s, bool) or not math.isfinite(start_s):
        raise ValueError("start_s must be a finite number")
    if not 0.0 <= float(start_s) <= anim_timeline.DURATION_MAX:
        raise ValueError(f"start_s must be between 0 and {anim_timeline.DURATION_MAX:g} s")
    if easing not in anim_timeline.EASINGS:
        raise ValueError(f"easing must be one of {', '.join(anim_timeline.EASINGS)}")

    clip = load_mocap(path, animation_index=animation_index)
    remaining_timeline_span = anim_timeline.DURATION_MAX - float(start_s)
    eff_max_dur = (
        min(float(max_duration_s), remaining_timeline_span)
        if max_duration_s is not None
        else remaining_timeline_span
    )
    clip_span = min(clip.duration_s, eff_max_dur)
    end_window = float(start_s) + clip_span

    base_tl = copy.deepcopy(_extract_timeline(project))
    had_timeline = bool(base_tl)
    orig_duration, orig_loop = anim_timeline.settings(base_tl)
    existing_poses = list(base_tl.get("poses", []))

    if replace_existing:
        kept_poses = [
            k for k in existing_poses
            if k["uid"] != uid
            or k["time_s"] < float(start_s) - anim_timeline.SAME_TIME
            or k["time_s"] > end_window + anim_timeline.SAME_TIME
        ]
    else:
        kept_poses = existing_poses

    used_keys = len(kept_poses)
    used_rows = sum(rig_pose.row_count(k["pose"]) + ("cloth" in k) for k in kept_poses)
    avail_keys = anim_timeline.MAX_POSE_KEYS - used_keys
    avail_rows = anim_timeline.MAX_POSE_ROWS - used_rows
    if avail_keys <= 0 or avail_rows <= 0:
        raise ValueError("Animation timeline has no remaining pose key or bone row budget")

    retargeted = retarget_mocap(
        clip,
        sample_hz=sample_hz,
        max_duration_s=eff_max_dur,
        foot_lock=foot_lock,
        floor_z=floor_z,
        bone_overrides=bone_overrides,
        rdp_tolerance_deg=rdp_tolerance_deg,
        max_keys=avail_keys,
        max_rows=avail_rows,
        unit_scale=unit_scale,
        source_up=source_up,
    )
    if not retargeted.keys:
        raise ValueError("Mocap clip produced no retargetable pose keyframes")

    # Rebuild timeline with kept poses, then insert retargeted keys
    if kept_poses:
        base_tl["poses"] = kept_poses
    else:
        base_tl.pop("poses", None)
    result_tl = anim_timeline.validate(base_tl)

    latest_time = 0.0
    last_written_t: float | None = None
    for key in retargeted.keys:
        t_shot = round(min(anim_timeline.DURATION_MAX, float(start_s) + key.time_s), 4) + 0.0
        if last_written_t is not None and abs(t_shot - last_written_t) < anim_timeline.SAME_TIME:
            continue
        result_tl, _idx = anim_timeline.capture_pose(
            result_tl, uid, t_shot, key.pose, easing=easing, cloth=False
        )
        last_written_t = t_shot
        latest_time = max(latest_time, t_shot)

    if had_timeline:
        result_tl = anim_timeline.set_loop(result_tl, orig_loop)
        current_dur = max(orig_duration, anim_timeline.settings(result_tl)[0])
        if current_dur > anim_timeline.settings(result_tl)[0]:
            result_tl = anim_timeline.set_duration(result_tl, current_dur)

    current_dur, _loop = anim_timeline.settings(result_tl)
    if latest_time > current_dur:
        grown = max(
            anim_timeline.DURATION_MIN,
            min(anim_timeline.DURATION_MAX, float(math.ceil(latest_time - 1e-4))),
        )
        result_tl = anim_timeline.set_duration(result_tl, grown)

    return anim_timeline.validate(result_tl)


__all__ = [
    "CORE_DEADLOCK_BONES",
    "DEFAULT_RDP_TOLERANCE_DEG",
    "DEFAULT_SAMPLE_HZ",
    "FOOT_DEADLOCK_BONES",
    "HUMANOID_BONE_MAP",
    "MAX_MOCAP_FILE_BYTES",
    "MAX_MOCAP_FRAMES",
    "MAX_MOCAP_JOINTS",
    "MocapClip",
    "MocapFrame",
    "MocapJoint",
    "RetargetResult",
    "RetargetedKey",
    "decimate_keys_to_budget",
    "euler_channels_to_quat",
    "import_mocap_to_stage_project",
    "load_bone_overrides",
    "load_mocap",
    "map_bone_name",
    "map_skeleton_bones",
    "normalize_bone_token",
    "parse_bvh_file",
    "parse_bvh_text",
    "parse_glb_bytes",
    "parse_gltf_dict",
    "quat_conjugate",
    "quat_delta",
    "quat_mul",
    "quat_normalize",
    "quat_rotate_vec",
    "quat_slerp",
    "quat_to_dolly_angles",
    "retarget_mocap",
    "yup_quat_to_dolly_zup",
    "yup_vec_to_dolly_zup",
]
