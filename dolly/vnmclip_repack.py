"""Template-backed Source 2 AnimGraph2 (.vnmclip_c) repacker and VPK v2 mod builder.

Repacks Stage hero animations into playable Deadlock override VPKs using a
stock donor ``.vnmclip_c`` from ``pak01_dir.vpk`` as template.

Enforces CSDK 13 / Deadlock AG2 hard rules:
  1. Donor Lock: exported ``m_nNumFrames``, ``m_flDuration``, and effective FPS
     are locked strictly to the donor clip. Stage poses are resampled onto the
     donor frame timestamps so server-side playback speed never drifts.
  2. Exact Quantization & Baking: encodes 48-bit smallest-three quaternions
     (bit-exact with ``native/src/dolly_vnmclip.cpp``) and uint16 quantized
     translation/scale tracks, bakes non-pelvis ``IK_*`` targets and weapon
     attachment bones, preserves donor ``m_events``, ``m_syncTrack``,
     ``m_rootMotion``, ``m_bIsAdditive``, and aim-matrix ``RelativeToFrame``.
  3. VPK v2 Packaging & Skeleton Exclusion: packs the repacked ``.vnmclip_c``
     at the exact donor archive path inside a valid Source 2 VPK v2 archive
     while strictly refusing any ``.vnmskel_c`` / ``.vnmskel`` file.

Round-trip validation runs before atomic commit to ``output_vpk_path``.
"""
from __future__ import annotations

import binascii
from dataclasses import dataclass, field
import hashlib
import math
import os
from pathlib import Path, PurePosixPath
import struct
import tempfile
from typing import Any, Mapping, Sequence

from . import kv3_writer, panorama_assets, scene_bake, source2_assets
from .kv3_writer import (
    COMPRESSION_LZ4,
    KVDocument,
    KVType,
    KVValue,
    kv_array,
    kv_blob,
    kv_bool,
    kv_double,
    kv_int32,
    kv_int64,
    kv_object,
    kv_uint32,
    read_resource_kv3,
    unwrap_kv,
    write_resource_kv3,
)

# Exact constants matching native/src/dolly_vnmclip.cpp
_QUAT_MIN = -0.70710678118654752440
_QUAT_RANGE = 1.41421356237309504880
_STATIC_RANGE_LENGTH = struct.unpack("<f", struct.pack("<f", 0.1))[0]
_STATIC_ROT_DOT = 1.0 - 1e-10
_STATIC_POS_EPS = 1e-6
_STATIC_SCALE_EPS = 1e-6
MAX_ALLOWED_ROTATION_ERROR_DEG = 0.15

_VPK_MAGIC = 0x55AA1234
_VPK_VERSION = 2
_VPK_INLINE_ARCHIVE = 0x7FFF
_VPK_TERMINATOR = 0xFFFF
_VPK_HEADER = struct.Struct("<7I")
_VPK_ENTRY = struct.Struct("<IHHIIH")

_FORBIDDEN_SKELETON_SUFFIXES = (".vnmskel_c", ".vnmskel")
_WEAPON_PREFIXES = ("weapon", "gun", "attach_weapon", "wand", "sword", "prop_", "book_")


@dataclass(frozen=True)
class BonePose:
    """Local or model-space bone transform: position (xyz), rotation (xyzw), uniform scale."""

    position: tuple[float, float, float] = (0.0, 0.0, 0.0)
    rotation: tuple[float, float, float, float] = (0.0, 0.0, 0.0, 1.0)
    scale: float = 1.0


@dataclass(frozen=True)
class DonorSkeleton:
    """Skeleton decoded from a donor clip's ``.vnmskel_c`` resource."""

    skeleton_id: str
    names: tuple[str, ...]
    parents: tuple[int, ...]
    bind_local: tuple[BonePose, ...]


@dataclass
class DecodedDonorClip:
    """Decoded stock donor ``.vnmclip_c`` template and uncompressed frame poses."""

    raw_bytes: bytes
    doc: KVDocument
    skeleton_id: str
    frame_count: int
    duration_s: float
    track_count: int
    is_additive: bool
    frames: list[list[BonePose]]  # [frame][track]
    event_count: int

    @property
    def effective_fps(self) -> float:
        if self.frame_count <= 1 or self.duration_s <= 0.0:
            return 30.0
        return float(self.frame_count - 1) / self.duration_s


@dataclass(frozen=True)
class ValidationResult:
    """Result of round-trip validation of a repacked clip (and optional VPK)."""

    passed: bool
    frame_count: int
    duration_s: float
    track_count: int
    event_count: int
    max_rotation_error_deg: float
    max_translation_error: float
    has_vnmskel: bool
    vpk_entry_count: int
    errors: tuple[str, ...] = ()


@dataclass(frozen=True)
class RepackReport:
    """Summary returned by :func:`export_stage_animation_mod`."""

    donor_clip_path: str
    output_vpk_path: str
    frame_count: int
    duration_s: float
    effective_fps: float
    track_count: int
    event_count: int
    max_rotation_error_deg: float
    max_translation_error: float
    baked_ik_bones: tuple[str, ...] = ()
    baked_weapon_bones: tuple[str, ...] = ()
    vpk_entries: tuple[str, ...] = ()
    passed: bool = True
    warnings: tuple[str, ...] = ()


# ---------------------------------------------------------------------------
# Quaternion & Transform Math


def _clamp(v: float, lo: float, hi: float) -> float:
    return lo if v < lo else (hi if v > hi else v)


def _lround_pos(v: float) -> int:
    """Match C++ std::lround for non-negative finite floats."""
    return int(math.floor(v + 0.5))


def quat_normalize(q: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    qx, qy, qz, qw = float(q[0]), float(q[1]), float(q[2]), float(q[3])
    n = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw)
    if not (n > 1e-12) or not math.isfinite(n):
        return (0.0, 0.0, 0.0, 1.0)
    inv = 1.0 / n
    return (qx * inv, qy * inv, qz * inv, qw * inv)


def quat_conjugate(q: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    return (-q[0], -q[1], -q[2], q[3])


def quat_mul(
    a: tuple[float, float, float, float],
    b: tuple[float, float, float, float],
) -> tuple[float, float, float, float]:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    )


def quat_rotate(
    q: tuple[float, float, float, float],
    v: tuple[float, float, float],
) -> tuple[float, float, float]:
    qx, qy, qz, qw = q
    vx, vy, vz = v
    tx = 2.0 * (qy * vz - qz * vy)
    ty = 2.0 * (qz * vx - qx * vz)
    tz = 2.0 * (qx * vy - qy * vx)
    return (
        vx + qw * tx + (qy * tz - qz * ty),
        vy + qw * ty + (qz * tx - qx * tz),
        vz + qw * tz + (qx * ty - qy * tx),
    )


def quat_angle_deg(
    a: tuple[float, float, float, float],
    b: tuple[float, float, float, float],
) -> float:
    qa = quat_normalize(a)
    qb = quat_normalize(b)
    d = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3]
    sign = -1.0 if d < 0.0 else 1.0
    dx = qa[0] - sign * qb[0]
    dy = qa[1] - sign * qb[1]
    dz = qa[2] - sign * qb[2]
    dw = qa[3] - sign * qb[3]
    chord = math.sqrt(dx * dx + dy * dy + dz * dz + dw * dw)
    rad = 4.0 * math.asin(min(1.0, chord * 0.5))
    return math.degrees(rad)


def quat_slerp(
    a: tuple[float, float, float, float],
    b: tuple[float, float, float, float],
    t: float,
) -> tuple[float, float, float, float]:
    if t <= 0.0:
        return quat_normalize(a)
    if t >= 1.0:
        return quat_normalize(b)
    qa = quat_normalize(a)
    qb = quat_normalize(b)
    cos_v = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3]
    if cos_v < 0.0:
        qb = (-qb[0], -qb[1], -qb[2], -qb[3])
        cos_v = -cos_v
    if cos_v < 0.9995:
        ang = math.acos(min(1.0, cos_v))
        sin_a = math.sin(ang)
        wa = math.sin((1.0 - t) * ang) / sin_a
        wb = math.sin(t * ang) / sin_a
    else:
        wa = 1.0 - t
        wb = t
    return quat_normalize(
        (
            qa[0] * wa + qb[0] * wb,
            qa[1] * wa + qb[1] * wb,
            qa[2] * wa + qb[2] * wb,
            qa[3] * wa + qb[3] * wb,
        )
    )


def pose_concat(parent: BonePose, child: BonePose) -> BonePose:
    scaled = (
        child.position[0] * parent.scale,
        child.position[1] * parent.scale,
        child.position[2] * parent.scale,
    )
    rot_p = quat_rotate(parent.rotation, scaled)
    pos = (
        parent.position[0] + rot_p[0],
        parent.position[1] + rot_p[1],
        parent.position[2] + rot_p[2],
    )
    return BonePose(pos, quat_normalize(quat_mul(parent.rotation, child.rotation)), parent.scale * child.scale)


def pose_inverse(t: BonePose) -> BonePose:
    inv_q = quat_conjugate(quat_normalize(t.rotation))
    inv_s = 1.0 / t.scale if abs(t.scale) > 1e-8 else 1.0
    moved = quat_rotate(inv_q, t.position)
    return BonePose((-moved[0] * inv_s, -moved[1] * inv_s, -moved[2] * inv_s), inv_q, inv_s)


def pose_blend(a: BonePose, b: BonePose, alpha: float) -> BonePose:
    if alpha <= 0.0:
        return a
    if alpha >= 1.0:
        return b
    pos = (
        a.position[0] + (b.position[0] - a.position[0]) * alpha,
        a.position[1] + (b.position[1] - a.position[1]) * alpha,
        a.position[2] + (b.position[2] - a.position[2]) * alpha,
    )
    scale = a.scale + (b.scale - a.scale) * alpha
    return BonePose(pos, quat_slerp(a.rotation, b.rotation, alpha), scale)


def solve_fk_model(parents: Sequence[int], local_poses: Sequence[BonePose]) -> list[BonePose]:
    model: list[BonePose] = []
    for idx, pose in enumerate(local_poses):
        p = parents[idx] if idx < len(parents) else -1
        if 0 <= p < idx:
            model.append(pose_concat(model[p], pose))
        else:
            model.append(pose)
    return model


# ---------------------------------------------------------------------------
# Quantization (bit-exact match with native/src/dolly_vnmclip.cpp)


def decode_float16(value: int, start: float, length: float) -> float:
    return start + (float(value & 0xFFFF) / 65535.0) * length


def encode_float16(value: float, start: float, length: float) -> int:
    if not (length > 0.0) or not math.isfinite(value):
        return 0
    unit = _clamp((value - start) / length, 0.0, 1.0)
    return _lround_pos(unit * 65535.0) & 0xFFFF


def decode_quat48(a: int, b: int, c: int) -> tuple[float, float, float, float]:
    largest = (((a >> 15) & 1) << 1) | ((b >> 15) & 1)
    v0 = float(a & 0x7FFF) / 32767.0 * _QUAT_RANGE + _QUAT_MIN
    v1 = float(b & 0x7FFF) / 32767.0 * _QUAT_RANGE + _QUAT_MIN
    v2 = float(c & 0x7FFF) / 32767.0 * _QUAT_RANGE + _QUAT_MIN
    big = math.sqrt(max(0.0, 1.0 - (v0 * v0 + v1 * v1 + v2 * v2)))
    if largest == 0:
        q = (big, v0, v1, v2)
    elif largest == 1:
        q = (v0, big, v1, v2)
    elif largest == 2:
        q = (v0, v1, big, v2)
    else:
        q = (v0, v1, v2, big)
    return quat_normalize(q)


def encode_quat48(q: tuple[float, float, float, float]) -> tuple[int, int, int]:
    qn = quat_normalize(q)
    comps = (qn[0], qn[1], qn[2], qn[3])
    largest = 0
    best_abs = abs(comps[0])
    for i in range(1, 4):
        av = abs(comps[i])
        if av > best_abs:
            best_abs = av
            largest = i
    sign = -1.0 if comps[largest] < 0.0 else 1.0
    words: list[int] = []
    for i in range(4):
        if i == largest:
            continue
        unit = _clamp((comps[i] * sign - _QUAT_MIN) / _QUAT_RANGE, 0.0, 1.0)
        words.append(_lround_pos(unit * 32767.0) & 0x7FFF)
    w0 = words[0] | (((largest >> 1) & 1) << 15)
    w1 = words[1] | ((largest & 1) << 15)
    w2 = words[2]
    return (w0, w1, w2)


# ---------------------------------------------------------------------------
# Donor Clip & Skeleton Readers


def _read_quant_range(obj: KVValue) -> tuple[float, float]:
    return (float(obj["m_flRangeStart"].value), float(obj["m_flRangeLength"].value))


def decode_donor_clip(clip_bytes: bytes | bytearray | memoryview) -> DecodedDonorClip:
    """Decode a compiled ``.vnmclip_c`` resource and decompress all bone frames."""
    raw = bytes(clip_bytes)
    doc = read_resource_kv3(raw, "DATA")
    root = doc.root
    if root.kind != KVType.OBJECT:
        raise ValueError("Clip DATA block is not a KV3 object")

    skeleton_id = str(root["m_skeleton"].value).lower()
    frame_count = int(root["m_nNumFrames"].value)
    duration_s = float(root["m_flDuration"].value)
    is_additive = bool(root["m_bIsAdditive"].value) if "m_bIsAdditive" in root else False

    settings_arr = root["m_trackCompressionSettings"].value
    offsets_arr = [int(x.value) for x in root["m_compressedPoseOffsets"].value]
    if frame_count < 1 or len(offsets_arr) != frame_count:
        raise ValueError("Clip m_compressedPoseOffsets length disagrees with m_nNumFrames")

    pose_blob = bytes(root["m_compressedPoseData"].value)
    if len(pose_blob) % 2 != 0:
        raise ValueError("Odd m_compressedPoseData byte length")
    word_count = len(pose_blob) // 2
    words = struct.unpack(f"<{word_count}H", pose_blob) if word_count else ()

    parsed_tracks: list[tuple[Any, ...]] = []
    for item in settings_arr:
        rx = _read_quant_range(item["m_translationRangeX"])
        ry = _read_quant_range(item["m_translationRangeY"])
        rz = _read_quant_range(item["m_translationRangeZ"])
        rs = _read_quant_range(item["m_scaleRange"])
        read_off = int(item["m_nTrackReadOffset"].value)
        crot_vals = item["m_constantRotation"].value
        crot = quat_normalize(
            (
                float(crot_vals[0].value),
                float(crot_vals[1].value),
                float(crot_vals[2].value),
                float(crot_vals[3].value),
            )
        )
        r_static = bool(item["m_bIsRotationStatic"].value)
        t_static = bool(item["m_bIsTranslationStatic"].value)
        s_static = bool(item["m_bIsScaleStatic"].value)
        parsed_tracks.append((rx, ry, rz, rs, read_off, crot, r_static, t_static, s_static))

    frames: list[list[BonePose]] = []
    for f in range(frame_count):
        base = offsets_arr[f]
        row: list[BonePose] = []
        for rx, ry, rz, rs, read_off, crot, r_static, t_static, s_static in parsed_tracks:
            at = base + read_off
            if not r_static:
                rot = decode_quat48(words[at], words[at + 1], words[at + 2])
                at += 3
            else:
                rot = crot
            if not t_static:
                pos = (
                    decode_float16(words[at], rx[0], rx[1]),
                    decode_float16(words[at + 1], ry[0], ry[1]),
                    decode_float16(words[at + 2], rz[0], rz[1]),
                )
                at += 3
            else:
                pos = (rx[0], ry[0], rz[0])
            if not s_static:
                scale = decode_float16(words[at], rs[0], rs[1])
            else:
                scale = rs[0]
            row.append(BonePose(pos, rot, scale))
        frames.append(row)

    events_node = root.get("m_events")
    event_count = len(events_node.value) if (events_node and events_node.kind == KVType.ARRAY) else 0

    return DecodedDonorClip(
        raw_bytes=raw,
        doc=doc,
        skeleton_id=skeleton_id,
        frame_count=frame_count,
        duration_s=duration_s,
        track_count=len(parsed_tracks),
        is_additive=is_additive,
        frames=frames,
        event_count=event_count,
    )


def read_donor_skeleton(archive: source2_assets.StockArchive, skeleton_id: str) -> DonorSkeleton | None:
    """Load the donor clip's ``.vnmskel_c`` from ``StockArchive`` for bone name / parent lookup."""
    if not skeleton_id:
        return None
    path = skeleton_id.replace("\\", "/").strip()
    if not path.endswith("_c"):
        path += "_c"
    if not archive.exists(path):
        return None
    doc = read_resource_kv3(archive.read(path), "DATA")
    root = doc.root
    names_node = root.get("m_boneIDs")
    parents_node = root.get("m_parentIndices")
    pose_node = root.get("m_parentSpaceReferencePose")
    if not (names_node and parents_node and pose_node):
        return None
    names = tuple(str(x.value) for x in names_node.value)
    parents = tuple(int(x.value) for x in parents_node.value)
    bind_local: list[BonePose] = []
    for item in pose_node.value:
        vals = [float(c.value) for c in item.value]
        if len(vals) < 8:
            return None
        bind_local.append(
            BonePose(
                (vals[0], vals[1], vals[2]),
                quat_normalize((vals[4], vals[5], vals[6], vals[7])),
                vals[3],
            )
        )
    if len(names) != len(parents) or len(names) != len(bind_local):
        return None
    return DonorSkeleton(skeleton_id=skeleton_id.lower(), names=names, parents=parents, bind_local=tuple(bind_local))


# ---------------------------------------------------------------------------
# Resampling (Hard Rule 1) and IK / Weapon Bone Baking (Hard Rule 2)


def resample_pose_frames(
    src_frames: Sequence[Sequence[BonePose]],
    src_times: Sequence[float] | None,
    target_frame_count: int,
    target_duration_s: float,
) -> list[list[BonePose]]:
    """Resample ``src_frames`` onto the exact donor frame grid ``[0 .. target_duration_s]``."""
    if target_frame_count < 1:
        raise ValueError("target_frame_count must be >= 1")
    if not src_frames:
        raise ValueError("src_frames must be non-empty")

    src_n = len(src_frames)
    track_count = len(src_frames[0])
    if src_times is None:
        if src_n == 1:
            times = [0.0]
        else:
            dur = target_duration_s if target_duration_s > 0.0 else float(src_n - 1) / 30.0
            times = [i * dur / float(src_n - 1) for i in range(src_n)]
    else:
        times = [float(t) for t in src_times]
        if len(times) != src_n:
            raise ValueError("src_times length must match src_frames length")

    # Fast exact path when counts and timestamps already align.
    if src_n == target_frame_count and target_frame_count > 1:
        target_ts = [i * target_duration_s / float(target_frame_count - 1) for i in range(target_frame_count)]
        if all(abs(times[i] - target_ts[i]) <= 1e-6 for i in range(target_frame_count)):
            return [list(row) for row in src_frames]

    t_min = times[0]
    t_max = times[-1]
    out: list[list[BonePose]] = []
    for f in range(target_frame_count):
        if target_frame_count == 1 or target_duration_s <= 0.0:
            t_req = t_min
        else:
            frac = float(f) / float(target_frame_count - 1)
            # Sample at donor timestamp clamped to source range; if source span matches
            # donor duration or is shorter/longer, map within [t_min, t_max] cleanly.
            t_req = t_min + frac * target_duration_s
            if t_req > t_max:
                t_req = t_max
            elif t_req < t_min:
                t_req = t_min

        if src_n == 1 or t_req <= t_min:
            out.append(list(src_frames[0]))
            continue
        if t_req >= t_max:
            out.append(list(src_frames[-1]))
            continue

        # Locate bracketing interval [i0, i1]
        lo = 0
        hi = src_n - 1
        while lo + 1 < hi:
            mid = (lo + hi) // 2
            if times[mid] <= t_req:
                lo = mid
            else:
                hi = mid
        dt = times[hi] - times[lo]
        alpha = _clamp((t_req - times[lo]) / dt, 0.0, 1.0) if dt > 1e-9 else 0.0
        row_a = src_frames[lo]
        row_b = src_frames[hi]
        out.append([pose_blend(row_a[tr], row_b[tr], alpha) for tr in range(track_count)])
    return out


def _is_non_pelvis_ik_bone(name: str) -> bool:
    low = name.lower()
    if "pelvis" in low:
        return False
    return low.startswith("ik_") or "_ik_" in low or low.endswith("_ik") or "iktarget" in low


def _is_weapon_bone(name: str) -> bool:
    low = name.lower()
    if any(low.startswith(p) for p in _WEAPON_PREFIXES):
        return True
    return "_weapon" in low or "_gun" in low or "muzzle" in low


def _find_carrier_bone(name: str, name_to_idx: Mapping[str, int]) -> int:
    low = name.lower()
    left = low.endswith("_l") or "_l_" in low or "left" in low
    if "foot" in low or "leg" in low or "ankle" in low:
        candidates = ("ankle_l", "foot_l", "leg_lower_l") if left else ("ankle_r", "foot_r", "leg_lower_r")
    elif "hand" in low or "gun" in low or "weapon" in low or "wand" in low or "sword" in low or "book" in low:
        candidates = ("hand_l", "arm_lower_l") if left else ("hand_r", "arm_lower_r")
    else:
        candidates = ("hand_r", "hand_l", "pelvis")
    for cand in candidates:
        if cand in name_to_idx:
            return name_to_idx[cand]
    return -1


def bake_ik_and_weapon_tracks(
    donor: DecodedDonorClip,
    skeleton: DonorSkeleton | None,
    frames: list[list[BonePose]],
    explicitly_driven_tracks: set[int] | None = None,
) -> tuple[list[list[BonePose]], tuple[str, ...], tuple[str, ...]]:
    """Bake non-pelvis ``IK_*`` targets and weapon attachment tracks in parent-local space.

    When a Stage pose updates limb bones without explicitly supplying the
    corresponding ``IK_*`` or ``weapon_*`` helper track, this computes the
    target's carrier-relative model offset from the donor rest frame and writes
    the updated parent-local transform for every frame so Deadlock's AG2 runtime
    keeps IK effectors and weapons locked to the animated pose.
    """
    if skeleton is None or donor.is_additive or len(skeleton.names) != donor.track_count:
        return frames, (), ()

    driven = explicitly_driven_tracks or set()
    name_to_idx = {name.lower(): idx for idx, name in enumerate(skeleton.names)}

    ik_targets: list[tuple[int, int]] = []
    weapon_targets: list[tuple[int, int]] = []
    for idx, name in enumerate(skeleton.names):
        if idx in driven:
            continue
        if _is_non_pelvis_ik_bone(name):
            carrier = _find_carrier_bone(name, name_to_idx)
            if carrier >= 0 and carrier != idx:
                ik_targets.append((idx, carrier))
        elif _is_weapon_bone(name):
            # Only re-bake detached / root / pelvis-parented weapon bones whose parent is not already the carrier.
            carrier = _find_carrier_bone(name, name_to_idx)
            parent = skeleton.parents[idx]
            if carrier >= 0 and carrier != idx and parent != carrier:
                weapon_targets.append((idx, carrier))

    all_targets = ik_targets + weapon_targets
    if not all_targets:
        return frames, (), ()

    donor_ref_model = solve_fk_model(skeleton.parents, donor.frames[0])
    rel_offsets: dict[int, BonePose] = {}
    for target_idx, carrier_idx in all_targets:
        rel_offsets[target_idx] = pose_concat(pose_inverse(donor_ref_model[carrier_idx]), donor_ref_model[target_idx])

    baked_frames = [list(row) for row in frames]
    for f in range(len(baked_frames)):
        model_f = solve_fk_model(skeleton.parents, baked_frames[f])
        for target_idx, carrier_idx in all_targets:
            desired_model = pose_concat(model_f[carrier_idx], rel_offsets[target_idx])
            parent = skeleton.parents[target_idx]
            if 0 <= parent < len(model_f):
                local_pose = pose_concat(pose_inverse(model_f[parent]), desired_model)
            else:
                local_pose = desired_model
            baked_frames[f][target_idx] = local_pose
            model_f[target_idx] = desired_model

    return (
        baked_frames,
        tuple(skeleton.names[i] for i, _ in ik_targets),
        tuple(skeleton.names[i] for i, _ in weapon_targets),
    )


def convert_frames_to_additive(
    frames: Sequence[Sequence[BonePose]],
    *,
    relative_to_frame: int = 0,
) -> list[list[BonePose]]:
    """Convert absolute local pose frames into AG2 additive deltas relative to ``relative_to_frame``."""
    if not frames:
        return []
    ref_idx = max(0, min(len(frames) - 1, int(relative_to_frame)))
    ref = frames[ref_idx]
    out: list[list[BonePose]] = []
    for row in frames:
        delta_row: list[BonePose] = []
        for tr, pose in enumerate(row):
            base = ref[tr]
            dq = quat_normalize(quat_mul(quat_conjugate(quat_normalize(base.rotation)), quat_normalize(pose.rotation)))
            dp = (
                pose.position[0] - base.position[0],
                pose.position[1] - base.position[1],
                pose.position[2] - base.position[2],
            )
            ds = pose.scale - base.scale
            delta_row.append(BonePose(dp, dq, ds))
        out.append(delta_row)
    return out


# ---------------------------------------------------------------------------
# Track Compression & Template-Backed Repacker


def _make_range_kv(start: float, length: float) -> KVValue:
    return kv_object(
        {
            "m_flRangeStart": kv_double(float(start)),
            "m_flRangeLength": kv_double(float(length)),
        }
    )


def _same_rotation_track(frames: Sequence[Sequence[BonePose]], track: int) -> bool:
    q0 = quat_normalize(frames[0][track].rotation)
    for f in range(1, len(frames)):
        qf = quat_normalize(frames[f][track].rotation)
        d = abs(q0[0] * qf[0] + q0[1] * qf[1] + q0[2] * qf[2] + q0[3] * qf[3])
        if d < _STATIC_ROT_DOT:
            return False
    return True


def encode_pose_tracks(
    frames: Sequence[Sequence[BonePose]],
) -> tuple[KVValue, KVValue, KVValue]:
    """Compress ``[frame][track]`` poses into KV3 ``settings``, ``offsets``, and ``pose_data`` blob."""
    frame_count = len(frames)
    if frame_count < 1:
        raise ValueError("Clip must have at least 1 frame")
    track_count = len(frames[0])
    if track_count < 1:
        raise ValueError("Clip must have at least 1 track")

    layouts: list[dict[str, Any]] = []
    stride = 0
    for tr in range(track_count):
        rot_static = _same_rotation_track(frames, tr)
        t_starts = [0.0, 0.0, 0.0]
        t_lengths = [_STATIC_RANGE_LENGTH, _STATIC_RANGE_LENGTH, _STATIC_RANGE_LENGTH]
        trans_static = True
        for axis in range(3):
            lo = frames[0][tr].position[axis]
            hi = lo
            for f in range(1, frame_count):
                v = frames[f][tr].position[axis]
                if v < lo:
                    lo = v
                if v > hi:
                    hi = v
            span = hi - lo
            t_starts[axis] = lo
            if span > _STATIC_POS_EPS:
                trans_static = False
                t_lengths[axis] = span
            else:
                t_lengths[axis] = _STATIC_RANGE_LENGTH

        s_lo = frames[0][tr].scale
        s_hi = s_lo
        for f in range(1, frame_count):
            v = frames[f][tr].scale
            if v < s_lo:
                s_lo = v
            if v > s_hi:
                s_hi = v
        s_span = s_hi - s_lo
        scale_static = s_span <= _STATIC_SCALE_EPS
        s_length = s_span if not scale_static else _STATIC_RANGE_LENGTH

        words_needed = (0 if rot_static else 3) + (0 if trans_static else 3) + (0 if scale_static else 1)
        read_offset = stride if words_needed else 0
        stride += words_needed
        layouts.append(
            {
                "rot_static": rot_static,
                "trans_static": trans_static,
                "scale_static": scale_static,
                "t_starts": t_starts,
                "t_lengths": t_lengths,
                "s_start": s_lo,
                "s_length": s_length,
                "words": words_needed,
                "read_offset": read_offset,
                "const_rot": quat_normalize(frames[0][tr].rotation),
            }
        )

    all_words: list[int] = []
    offsets: list[KVValue] = []
    for f in range(frame_count):
        offsets.append(kv_uint32(len(all_words)))
        row = frames[f]
        for tr, lay in enumerate(layouts):
            pose = row[tr]
            if not lay["rot_static"]:
                w0, w1, w2 = encode_quat48(pose.rotation)
                all_words.extend((w0, w1, w2))
            if not lay["trans_static"]:
                for axis in range(3):
                    all_words.append(
                        encode_float16(pose.position[axis], lay["t_starts"][axis], lay["t_lengths"][axis])
                    )
            if not lay["scale_static"]:
                all_words.append(encode_float16(pose.scale, lay["s_start"], lay["s_length"]))

    settings_items: list[KVValue] = []
    for lay in layouts:
        crot = lay["const_rot"]
        # Mirror Valve compiler: static tracks report read offset past dynamic stride (or 0 if stride==0).
        reported_offset = stride if lay["words"] == 0 else lay["read_offset"]
        settings_items.append(
            kv_object(
                {
                    "m_translationRangeX": _make_range_kv(lay["t_starts"][0], lay["t_lengths"][0]),
                    "m_translationRangeY": _make_range_kv(lay["t_starts"][1], lay["t_lengths"][1]),
                    "m_translationRangeZ": _make_range_kv(lay["t_starts"][2], lay["t_lengths"][2]),
                    "m_scaleRange": _make_range_kv(lay["s_start"], lay["s_length"]),
                    "m_nTrackReadOffset": kv_int64(reported_offset),
                    "m_constantRotation": kv_array(
                        [kv_double(crot[0]), kv_double(crot[1]), kv_double(crot[2]), kv_double(crot[3])]
                    ),
                    "m_bIsRotationStatic": kv_bool(lay["rot_static"]),
                    "m_bIsTranslationStatic": kv_bool(lay["trans_static"]),
                    "m_bIsScaleStatic": kv_bool(lay["scale_static"]),
                }
            )
        )

    pose_blob = struct.pack(f"<{len(all_words)}H", *all_words) if all_words else b""
    return kv_array(settings_items), kv_array(offsets), kv_blob(pose_blob)


def repack_vnmclip_bytes(
    donor: DecodedDonorClip,
    target_frames: Sequence[Sequence[BonePose]],
    *,
    compression: int = COMPRESSION_LZ4,
    version: int = 5,
    root_motion_transforms: Sequence[BonePose] | None = None,
) -> bytes:
    """Repack ``target_frames`` into a donor ``.vnmclip_c`` strictly preserving donor timing & metadata."""
    # Hard Rule 1: Donor Lock on frame count & duration
    if len(target_frames) != donor.frame_count:
        raise ValueError(
            f"Donor-lock violation: expected {donor.frame_count} frames, got {len(target_frames)}"
        )
    for f, row in enumerate(target_frames):
        if len(row) != donor.track_count:
            raise ValueError(
                f"Track count mismatch at frame {f}: expected {donor.track_count}, got {len(row)}"
            )

    doc = donor.doc.copy()
    root = doc.root

    settings_kv, offsets_kv, blob_kv = encode_pose_tracks(target_frames)
    root["m_trackCompressionSettings"] = settings_kv
    root["m_compressedPoseOffsets"] = offsets_kv
    root["m_compressedPoseData"] = blob_kv

    # Explicitly keep donor timing and flags locked (never altered).
    root["m_nNumFrames"] = kv_uint32(donor.frame_count)
    root["m_flDuration"] = kv_double(donor.duration_s)

    if root_motion_transforms is not None:
        if len(root_motion_transforms) not in (1, donor.frame_count):
            raise ValueError("root_motion_transforms length must be 1 or match donor frame count")
        rm = root.get("m_rootMotion")
        if rm is not None and rm.kind == KVType.OBJECT:
            rm["m_transforms"] = kv_array(
                [
                    kv_array(
                        [
                            kv_double(t.position[0]),
                            kv_double(t.position[1]),
                            kv_double(t.position[2]),
                            kv_double(t.scale),
                            kv_double(t.rotation[0]),
                            kv_double(t.rotation[1]),
                            kv_double(t.rotation[2]),
                            kv_double(t.rotation[3]),
                        ]
                    )
                    for t in root_motion_transforms
                ]
            )
            total = pose_concat(root_motion_transforms[-1], pose_inverse(root_motion_transforms[0]))
            rm["m_totalDelta"] = kv_array(
                [
                    kv_double(total.position[0]),
                    kv_double(total.position[1]),
                    kv_double(total.position[2]),
                    kv_double(total.scale),
                    kv_double(total.rotation[0]),
                    kv_double(total.rotation[1]),
                    kv_double(total.rotation[2]),
                    kv_double(total.rotation[3]),
                ]
            )
            rm["m_nNumFrames"] = kv_int32(len(root_motion_transforms))

    return write_resource_kv3(
        donor.raw_bytes,
        doc,
        block_tag="DATA",
        version=version,
        compression=compression,
    )


# ---------------------------------------------------------------------------
# Source 2 VPK v2 Builder (Hard Rule 3: strict .vnmskel_c exclusion)


def _canonicalize_vpk_segments(path: str) -> str:
    raw = str(path or "")
    if "\x00" in raw:
        raise ValueError(f"Invalid NUL byte in VPK entry path: {path!r}")
    norm = raw.replace("\\", "/").strip()
    if not norm or norm.startswith("/") or norm.endswith("/"):
        raise ValueError(f"Invalid VPK entry path: {path!r}")
    parts = norm.split("/")
    clean_parts: list[str] = []
    for seg in parts:
        seg_clean = seg.strip()
        if not seg_clean or seg_clean in (".", "..") or seg_clean.endswith("."):
            raise ValueError(f"Invalid VPK path segment {seg!r} in {path!r}")
        if ":" in seg_clean:
            raise ValueError(f"Invalid drive/colon in VPK entry path: {path!r}")
        clean_parts.append(seg_clean.lower())
    return "/".join(clean_parts)


def is_forbidden_skeleton_path(path: str) -> bool:
    raw = str(path or "").replace("\\", "/").strip().rstrip(".").lower()
    if raw.endswith(_FORBIDDEN_SKELETON_SUFFIXES):
        return True
    try:
        canon = _canonicalize_vpk_segments(path)
    except ValueError:
        return any(tok in raw for tok in _FORBIDDEN_SKELETON_SUFFIXES)
    return canon.endswith(_FORBIDDEN_SKELETON_SUFFIXES)


def _normalize_vpk_path(path: str) -> str:
    norm = _canonicalize_vpk_segments(path)
    pure = PurePosixPath(norm)
    if not norm or pure.is_absolute() or ".." in pure.parts or norm.endswith("/"):
        raise ValueError(f"Invalid VPK entry path: {path!r}")
    if is_forbidden_skeleton_path(norm):
        raise ValueError(f"Refusing forbidden skeleton override in VPK: {norm!r}")
    return norm


def build_vpk_v2_bytes(entries: Mapping[str, bytes]) -> bytes:
    """Pack ``{virtual_path: payload_bytes}`` into a self-contained Source 2 VPK v2 archive."""
    if not entries:
        raise ValueError("Cannot build an empty VPK archive")

    # Group as ext -> dir -> [(stem, payload)] while rejecting normalized duplicate paths.
    seen_paths: set[str] = set()
    grouped: dict[str, dict[str, list[tuple[str, bytes]]]] = {}
    for raw_path, payload in entries.items():
        norm = _normalize_vpk_path(raw_path)
        if norm in seen_paths:
            raise ValueError(f"Duplicate VPK entry path after normalization: {norm!r}")
        seen_paths.add(norm)
        data = bytes(payload)
        folder, sep, filename = norm.rpartition("/")
        dir_key = folder if sep else " "
        stem, dot, ext = filename.rpartition(".")
        if not dot or not stem:
            stem = filename
            ext_key = " "
        else:
            ext_key = ext
        grouped.setdefault(ext_key, {}).setdefault(dir_key, []).append((stem, data))

    tree = bytearray()
    data_section = bytearray()

    for ext_key in sorted(grouped):
        tree.extend(ext_key.encode("utf-8"))
        tree.append(0)
        dirs = grouped[ext_key]
        for dir_key in sorted(dirs):
            tree.extend(dir_key.encode("utf-8"))
            tree.append(0)
            for stem, payload in sorted(dirs[dir_key], key=lambda pair: pair[0]):
                crc = binascii.crc32(payload) & 0xFFFFFFFF
                offset = len(data_section)
                length = len(payload)
                data_section.extend(payload)
                tree.extend(stem.encode("utf-8"))
                tree.append(0)
                tree.extend(
                    _VPK_ENTRY.pack(
                        crc,
                        0,  # preload_bytes
                        _VPK_INLINE_ARCHIVE,
                        offset,
                        length,
                        _VPK_TERMINATOR,
                    )
                )
            tree.append(0)  # end of files in dir
        tree.append(0)  # end of dirs in ext
    tree.append(0)  # end of exts

    header = _VPK_HEADER.pack(
        _VPK_MAGIC,
        _VPK_VERSION,
        len(tree),
        len(data_section),
        0,   # archive_md5_section_size
        48,  # other_md5_section_size
        0,   # signature_section_size
    )
    tree_md5 = hashlib.md5(tree).digest()
    archive_md5 = hashlib.md5(b"").digest()
    whole_md5 = hashlib.md5(header + tree + data_section + tree_md5 + archive_md5).digest()
    return header + bytes(tree) + bytes(data_section) + tree_md5 + archive_md5 + whole_md5


def list_vpk_archive_paths(vpk_path: str | Path) -> list[str]:
    """Read every entry path from a VPK v1/v2 ``*_dir.vpk`` archive."""
    _hdr, _tree_sz, tree = panorama_assets._read_vpk_tree(Path(vpk_path), 64 * 1024 * 1024)
    return [key for key, *_rest in panorama_assets._iter_vpk_tree(tree)]


def write_vpk_v2_atomic(
    entries: Mapping[str, bytes],
    output_vpk_path: str | Path,
) -> Path:
    """Build, verify on disk in a staging file, and atomically commit a VPK v2 archive."""
    target = Path(output_vpk_path)
    target.parent.mkdir(parents=True, exist_ok=True)
    vpk_bytes = build_vpk_v2_bytes(entries)

    fd, tmp_name = tempfile.mkstemp(
        prefix=f".{target.stem}.",
        suffix="_dir.vpk",
        dir=str(target.parent),
    )
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(vpk_bytes)
            handle.flush()
            os.fsync(handle.fileno())

        # Verify staged VPK tree + CRC + skeleton exclusion before atomic rename.
        staged_paths = list_vpk_archive_paths(tmp_path)
        if any(is_forbidden_skeleton_path(p) for p in staged_paths):
            raise ValueError("Staged VPK violated .vnmskel_c exclusion invariant")
        read_back = panorama_assets.read_vpk_entries(tmp_path, staged_paths)
        for path, payload in entries.items():
            norm = _normalize_vpk_path(path)
            if read_back.get(norm) != bytes(payload):
                raise ValueError(f"Staged VPK payload mismatch for {norm}")

        os.replace(tmp_path, target)
        return target
    except Exception:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


# ---------------------------------------------------------------------------
# Built-in Round-Trip Validator


def validate_repacked_clip(
    repacked_bytes: bytes | bytearray | memoryview,
    donor: DecodedDonorClip,
    expected_frames: Sequence[Sequence[BonePose]],
    *,
    vpk_path: str | Path | None = None,
    donor_clip_path: str | None = None,
    max_rotation_error_deg: float = MAX_ALLOWED_ROTATION_ERROR_DEG,
) -> ValidationResult:
    """Round-trip parse and verify a repacked ``.vnmclip_c`` (and optional VPK archive)."""
    errors: list[str] = []
    raw = bytes(repacked_bytes)
    has_vnmskel = False
    vpk_entry_count = 0

    try:
        decoded = decode_donor_clip(raw)
    except Exception as exc:
        return ValidationResult(
            passed=False,
            frame_count=0,
            duration_s=0.0,
            track_count=0,
            event_count=0,
            max_rotation_error_deg=float("inf"),
            max_translation_error=float("inf"),
            has_vnmskel=False,
            vpk_entry_count=0,
            errors=(f"KV3 decode failed: {exc}",),
        )

    # Also validate Source 2 container block table parses cleanly via source2_assets.
    try:
        blocks = source2_assets.resource_blocks(raw)
        donor_blocks = source2_assets.resource_blocks(donor.raw_bytes)
        donor_non_data = [b[0] for b in donor_blocks if b[0] != "DATA"]
        repacked_non_data = [b[0] for b in blocks if b[0] != "DATA"]
        if donor_non_data != repacked_non_data:
            errors.append(f"Non-DATA block tags changed: {donor_non_data} vs {repacked_non_data}")
    except Exception as exc:
        errors.append(f"Resource block validation failed: {exc}")

    # Cross-check with native DollyNative KV3 decoder when available.
    native_root = source2_assets.native_kv3(raw, "DATA", 0)
    if native_root is not None:
        if int(native_root.get("m_nNumFrames", -1)) != donor.frame_count:
            errors.append("Native KV3 reader saw mismatched m_nNumFrames")

    if decoded.frame_count != donor.frame_count:
        errors.append(f"Frame count drift: {decoded.frame_count} != {donor.frame_count}")
    if abs(decoded.duration_s - donor.duration_s) > 1e-5:
        errors.append(f"Duration drift: {decoded.duration_s} != {donor.duration_s}")
    if decoded.track_count != donor.track_count:
        errors.append(f"Track count drift: {decoded.track_count} != {donor.track_count}")
    if decoded.is_additive != donor.is_additive:
        errors.append(f"m_bIsAdditive drift: {decoded.is_additive} != {donor.is_additive}")

    donor_events = unwrap_kv(donor.doc.root["m_events"]) if "m_events" in donor.doc.root else []
    repacked_events = unwrap_kv(decoded.doc.root["m_events"]) if "m_events" in decoded.doc.root else []
    if donor_events != repacked_events:
        errors.append(f"m_events not preserved ({len(repacked_events)} vs {len(donor_events)})")

    if "m_syncTrack" in donor.doc.root or "m_syncTrack" in decoded.doc.root:
        donor_sync = unwrap_kv(donor.doc.root["m_syncTrack"]) if "m_syncTrack" in donor.doc.root else None
        repacked_sync = unwrap_kv(decoded.doc.root["m_syncTrack"]) if "m_syncTrack" in decoded.doc.root else None
        if donor_sync != repacked_sync:
            errors.append("m_syncTrack not preserved")

    max_rot_err = 0.0
    max_pos_err = 0.0
    if len(expected_frames) == decoded.frame_count:
        for f in range(decoded.frame_count):
            exp_row = expected_frames[f]
            got_row = decoded.frames[f]
            if len(exp_row) != len(got_row):
                errors.append(f"Frame {f} track count mismatch")
                break
            for tr in range(len(got_row)):
                e_pose = exp_row[tr]
                g_pose = got_row[tr]
                if not all(
                    math.isfinite(v)
                    for v in (*g_pose.position, *g_pose.rotation, g_pose.scale)
                ):
                    errors.append(f"Non-finite decoded pose at frame {f} track {tr}")
                    break
                r_err = quat_angle_deg(e_pose.rotation, g_pose.rotation)
                if r_err > max_rot_err:
                    max_rot_err = r_err
                dx = e_pose.position[0] - g_pose.position[0]
                dy = e_pose.position[1] - g_pose.position[1]
                dz = e_pose.position[2] - g_pose.position[2]
                p_err = math.sqrt(dx * dx + dy * dy + dz * dz)
                if p_err > max_pos_err:
                    max_pos_err = p_err
    else:
        errors.append("Expected frames count disagrees with decoded frame count")

    if max_rot_err >= max_rotation_error_deg:
        errors.append(
            f"Max joint rotation error {max_rot_err:.4f} deg >= {max_rotation_error_deg:.4f} deg"
        )

    if vpk_path is not None:
        try:
            paths = list_vpk_archive_paths(vpk_path)
            vpk_entry_count = len(paths)
            has_vnmskel = any(is_forbidden_skeleton_path(p) for p in paths)
            if has_vnmskel:
                errors.append("VPK contains forbidden .vnmskel_c / .vnmskel file")
            if donor_clip_path is not None:
                norm_clip = _normalize_vpk_path(donor_clip_path)
                if norm_clip not in paths:
                    errors.append(f"Expected clip path {norm_clip!r} missing from VPK")
                else:
                    entry_data = panorama_assets.read_vpk_entry(Path(vpk_path), norm_clip)
                    if entry_data != raw:
                        errors.append("VPK clip payload differs from repacked .vnmclip_c")
        except Exception as exc:
            errors.append(f"VPK validation failed: {exc}")

    return ValidationResult(
        passed=(len(errors) == 0),
        frame_count=decoded.frame_count,
        duration_s=decoded.duration_s,
        track_count=decoded.track_count,
        event_count=decoded.event_count,
        max_rotation_error_deg=max_rot_err,
        max_translation_error=max_pos_err,
        has_vnmskel=has_vnmskel,
        vpk_entry_count=vpk_entry_count,
        errors=tuple(errors),
    )


# ---------------------------------------------------------------------------
# Stage Pose Extraction & High-Level Export Entrypoint


def _pose_from_actor_bake(
    actor: scene_bake.ActorBake,
    donor: DecodedDonorClip,
    skeleton: DonorSkeleton | None,
) -> tuple[list[list[BonePose]], list[float], set[int]]:
    """Map an ``ActorBake``'s joint samples onto the donor skeleton's track order."""
    if skeleton is None:
        raise ValueError("Donor skeleton (.vnmskel_c) is required to map Stage ActorBake tracks")
    actor_name_map = {name.lower(): idx for idx, name in enumerate(actor.joint_names)}
    track_to_actor: list[int] = []
    driven_tracks: set[int] = set()
    for tr, bname in enumerate(skeleton.names):
        a_idx = actor_name_map.get(bname.lower(), -1)
        track_to_actor.append(a_idx)
        if a_idx >= 0:
            driven_tracks.add(tr)

    src_count = len(actor.joint_samples)
    mapped: list[list[BonePose]] = []
    for f in range(src_count):
        js_row = actor.joint_samples[f]
        donor_ref = donor.frames[min(f, donor.frame_count - 1)]
        row: list[BonePose] = []
        for tr in range(donor.track_count):
            a_idx = track_to_actor[tr]
            if a_idx >= 0:
                tx, ty, tz, qx, qy, qz, qw = js_row[a_idx]
                row.append(
                    BonePose(
                        (float(tx), float(ty), float(tz)),
                        quat_normalize((float(qx), float(qy), float(qz), float(qw))),
                        donor_ref[tr].scale,
                    )
                )
            else:
                row.append(donor_ref[tr])
        mapped.append(row)
    return mapped, [], driven_tracks


def _map_named_pose_frames(
    named_frames: Sequence[Mapping[str, BonePose | Sequence[float]]],
    donor: DecodedDonorClip,
    skeleton: DonorSkeleton | None,
) -> tuple[list[list[BonePose]], set[int]]:
    """Map per-frame ``{bone_name: BonePose}`` dicts onto the donor track order."""
    if skeleton is None:
        raise ValueError("Donor skeleton (.vnmskel_c) is required to map named bone pose frames")
    track_names = [name.lower() for name in skeleton.names]
    driven: set[int] = set()
    out: list[list[BonePose]] = []
    for f, frame_map in enumerate(named_frames):
        low_map = {str(k).lower(): v for k, v in frame_map.items()}
        donor_ref = donor.frames[min(f, donor.frame_count - 1)]
        row: list[BonePose] = []
        for tr, bname in enumerate(track_names):
            val = low_map.get(bname)
            if val is None:
                row.append(donor_ref[tr])
                continue
            driven.add(tr)
            if isinstance(val, BonePose):
                row.append(val)
            else:
                seq = tuple(float(x) for x in val)
                if len(seq) == 8:
                    # Source 2 CTransform order: tx, ty, tz, scale, qx, qy, qz, qw
                    row.append(BonePose((seq[0], seq[1], seq[2]), quat_normalize(seq[4:8]), seq[3]))
                elif len(seq) == 7:
                    # DollyBake order: tx, ty, tz, qx, qy, qz, qw
                    row.append(BonePose((seq[0], seq[1], seq[2]), quat_normalize(seq[3:7]), donor_ref[tr].scale))
                else:
                    raise ValueError(f"Unsupported pose tuple length {len(seq)} for bone {bname!r}")
        out.append(row)
    return out, driven


def export_stage_animation_mod(
    project: Any,
    hero_uid: int,
    donor_clip_path: str,
    output_vpk_path: str | Path,
    game_root: str | Path | None = None,
    *,
    pose_frames: Sequence[Sequence[BonePose]] | Sequence[Mapping[str, BonePose | Sequence[float]]] | None = None,
    pose_times: Sequence[float] | None = None,
    bake: scene_bake.SceneBake | None = None,
    compression: int = COMPRESSION_LZ4,
    version: int = 5,
    convert_to_additive: bool = False,
    relative_to_frame: int = 0,
) -> RepackReport:
    """Export a Stage hero's evaluated animation as a playable Deadlock override ``*_dir.vpk``.

    Ready for Desktop Export and Kara in-game Export (``ExportVnmClipMod`` action 283).
    """
    norm_donor = _normalize_vpk_path(donor_clip_path)
    if not norm_donor.lower().endswith(".vnmclip_c"):
        raise ValueError(f"donor_clip_path must end with .vnmclip_c: {donor_clip_path!r}")

    vpk_path = scene_bake.resolve_vpk_path(game_root)
    if vpk_path is None:
        raise FileNotFoundError(f"Could not locate Deadlock pak01_dir.vpk from game_root={game_root!r}")

    archive = source2_assets.StockArchive.open(vpk_path)
    donor_bytes = archive.read(norm_donor)
    donor = decode_donor_clip(donor_bytes)
    skeleton = read_donor_skeleton(archive, donor.skeleton_id)

    warnings: list[str] = []
    driven_tracks: set[int] = set()
    used_donor_fallback = False
    src_frames: list[list[BonePose]]
    src_times: Sequence[float] | None = pose_times

    if pose_frames is not None:
        if not pose_frames:
            raise ValueError("pose_frames must not be empty")
        first = pose_frames[0]
        if isinstance(first, Mapping):
            src_frames, driven_tracks = _map_named_pose_frames(pose_frames, donor, skeleton)  # type: ignore[arg-type]
        else:
            src_frames = [list(row) for row in pose_frames]  # type: ignore[arg-type]
            driven_tracks = set(range(donor.track_count))
    else:
        effective_bake = bake
        if effective_bake is None and project is not None:
            result = scene_bake.bake_project(
                project,
                game_path=vpk_path,
                fps=max(30.0, donor.effective_fps),
                start_s=0.0,
                end_s=donor.duration_s,
            )
            if isinstance(result, scene_bake.SceneBake):
                effective_bake = result

        if effective_bake is not None and int(hero_uid) in effective_bake.actors:
            actor = effective_bake.actors[int(hero_uid)]
            src_frames, _unused, driven_tracks = _pose_from_actor_bake(actor, donor, skeleton)
            fps = effective_bake.fps if effective_bake.fps > 0.0 else 60.0
            src_times = [i / fps for i in range(len(src_frames))]
        else:
            # Fallback to donor frames when neither explicit pose_frames nor native SceneBake is available.
            warnings.append("Using donor clip pose frames (SceneBake actor unavailable)")
            src_frames = [list(row) for row in donor.frames]
            driven_tracks = set(range(donor.track_count))
            src_times = None
            used_donor_fallback = True

    # Hard Rule 1: Resample onto donor frame timestamps & lock frame count + duration.
    resampled = resample_pose_frames(src_frames, src_times, donor.frame_count, donor.duration_s)

    if donor.is_additive and convert_to_additive and not used_donor_fallback:
        resampled = convert_frames_to_additive(resampled, relative_to_frame=relative_to_frame)

    # Hard Rule 2: Bake non-pelvis IK_* targets & weapon attachment bones.
    baked_frames, baked_ik, baked_weapon = bake_ik_and_weapon_tracks(
        donor,
        skeleton,
        resampled,
        explicitly_driven_tracks=driven_tracks,
    )

    repacked_bytes = repack_vnmclip_bytes(
        donor,
        baked_frames,
        compression=compression,
        version=version,
    )

    # Validate repacked .vnmclip_c BEFORE touching the output VPK.
    pre_check = validate_repacked_clip(repacked_bytes, donor, baked_frames)
    if not pre_check.passed:
        raise ValueError("Repacked clip failed round-trip validation: " + "; ".join(pre_check.errors))

    # Hard Rule 3: Pack into VPK v2 at exact donor archive path (strictly refusing .vnmskel_c)
    # and atomically commit only after staging verification passes.
    entries = {norm_donor: repacked_bytes}
    out_path = write_vpk_v2_atomic(entries, output_vpk_path)

    # Final end-to-end validation against committed VPK.
    final_check = validate_repacked_clip(
        repacked_bytes,
        donor,
        baked_frames,
        vpk_path=out_path,
        donor_clip_path=norm_donor,
    )
    if not final_check.passed:
        raise ValueError("Committed VPK failed validation: " + "; ".join(final_check.errors))

    return RepackReport(
        donor_clip_path=norm_donor,
        output_vpk_path=str(out_path),
        frame_count=final_check.frame_count,
        duration_s=final_check.duration_s,
        effective_fps=donor.effective_fps,
        track_count=final_check.track_count,
        event_count=final_check.event_count,
        max_rotation_error_deg=final_check.max_rotation_error_deg,
        max_translation_error=final_check.max_translation_error,
        baked_ik_bones=baked_ik,
        baked_weapon_bones=baked_weapon,
        vpk_entries=(norm_donor,),
        passed=True,
        warnings=tuple(warnings),
    )


__all__ = [
    "BonePose",
    "DecodedDonorClip",
    "DonorSkeleton",
    "MAX_ALLOWED_ROTATION_ERROR_DEG",
    "RepackReport",
    "ValidationResult",
    "bake_ik_and_weapon_tracks",
    "build_vpk_v2_bytes",
    "convert_frames_to_additive",
    "decode_donor_clip",
    "decode_float16",
    "decode_quat48",
    "encode_float16",
    "encode_pose_tracks",
    "encode_quat48",
    "export_stage_animation_mod",
    "is_forbidden_skeleton_path",
    "list_vpk_archive_paths",
    "pose_blend",
    "pose_concat",
    "pose_inverse",
    "quat_angle_deg",
    "quat_normalize",
    "quat_slerp",
    "read_donor_skeleton",
    "repack_vnmclip_bytes",
    "resample_pose_frames",
    "solve_fk_model",
    "validate_repacked_clip",
    "write_vpk_v2_atomic",
]
