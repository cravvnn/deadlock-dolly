"""Lossless mmap Dense Animation Stream Sidecar (`Local\\DollyDenseAnim_<pid>`,
magic ``DLYDNS01``) + inline zlib-base64 `.dolly.json` codec.

Streams 60 Hz Replay-Lift v2 / `.bvh` mocap joint rotations and root motion
outside the 64 KiB `DLYANM01` page, eliminating the 2,048-row pose-key ceiling.
Mirrors ``native/include/dolly_dense_anim.hpp`` and ``native/src/dolly_dense_anim.cpp``.
"""
from __future__ import annotations

import base64
import math
import struct
import zlib
from typing import Any

from . import anim_layers, rig_pose

MAGIC = b"DLYDNS01"
ABI = 1
MAX_STREAMS = 16
MAX_BONES = 1024
MAX_MAPPING_BYTES = 8 * 1024 * 1024
FLAG_HAS_ROOT = 1 << 0

HEADER = struct.Struct("<8s5I3I")
STREAM_DESC = struct.Struct("<2I3f5I2I")

assert HEADER.size == 40 and STREAM_DESC.size == 48

_STREAM_FIELDS = frozenset((
    "uid", "fps", "start_s", "duration_s", "has_root", "bone_hashes",
    "frame_count", "data_zlib_b64", "frames",
))


def mapping_name(token: str) -> str:
    return f"Local\\DeadlockDollyNative_{token}.dense_anim"


def _encode_frames_b64(frame_floats: list[float]) -> str:
    raw = struct.pack(f"<{len(frame_floats)}f", *frame_floats)
    return base64.b64encode(zlib.compress(raw, level=6)).decode("ascii")


def _decode_frames_b64(b64_text: str, expected_floats: int) -> list[float]:
    raw = zlib.decompress(base64.b64decode(b64_text.encode("ascii")))
    if len(raw) != expected_floats * 4:
        raise ValueError("Dense stream frame payload byte size mismatch")
    return list(struct.unpack(f"<{expected_floats}f", raw))


def validate(raw_streams: Any, label: str = "Dense streams") -> list[dict]:
    if not raw_streams:
        return []
    if not isinstance(raw_streams, (list, tuple)):
        raise ValueError(f"{label} must be a list")
    if len(raw_streams) > MAX_STREAMS:
        raise ValueError(f"{label} holds at most {MAX_STREAMS} streams")
    out: list[dict] = []
    seen_uids: set[int] = set()
    for idx, item in enumerate(raw_streams):
        s_label = f"{label} stream {idx}"
        if not isinstance(item, dict) or not _STREAM_FIELDS.issuperset(item):
            raise ValueError(f"{s_label} holds invalid fields")
        uid = item.get("uid")
        if isinstance(uid, bool) or not isinstance(uid, int) or not 1 <= uid <= 0xFFFFFFFF:
            raise ValueError(f"{s_label} uid must be a valid placed object id")
        if uid in seen_uids:
            raise ValueError(f"{s_label} duplicates uid {uid}")
        seen_uids.add(uid)
        fps = float(item.get("fps", 60.0))
        if not math.isfinite(fps) or not 1.0 <= fps <= 240.0:
            raise ValueError(f"{s_label} fps must be 1..240")
        start_s = float(item.get("start_s", 0.0))
        duration_s = float(item.get("duration_s", 0.0))
        if not (math.isfinite(start_s) and start_s >= 0.0 and math.isfinite(duration_s) and duration_s >= 0.0):
            raise ValueError(f"{s_label} start_s/duration_s must be non-negative")
        has_root = bool(item.get("has_root", False))
        bone_hashes = [int(h) & 0xFFFFFFFF for h in (item.get("bone_hashes") or ())]
        if len(bone_hashes) > MAX_BONES:
            raise ValueError(f"{s_label} exceeds {MAX_BONES} bones")
        floats_per_frame = (7 if has_root else 0) + len(bone_hashes) * 4

        if "frames" in item and item["frames"] is not None:
            flat = [float(v) for v in item["frames"]]
            if floats_per_frame == 0 or len(flat) % floats_per_frame != 0:
                raise ValueError(f"{s_label} frames length does not align with frame stride")
            frame_count = len(flat) // floats_per_frame
            if frame_count <= 0:
                raise ValueError(f"{s_label} needs at least one frame")
            data_b64 = _encode_frames_b64(flat)
        else:
            frame_count = int(item.get("frame_count", 0))
            if frame_count <= 0:
                raise ValueError(f"{s_label} frame_count must be positive")
            data_b64 = str(item.get("data_zlib_b64") or "")
            if not data_b64:
                raise ValueError(f"{s_label} missing data_zlib_b64")
            # Validate payload decompresses cleanly to the exact float count.
            _decode_frames_b64(data_b64, frame_count * floats_per_frame)

        out.append({
            "uid": uid,
            "fps": round(fps, 4) + 0.0,
            "start_s": round(start_s, 4) + 0.0,
            "duration_s": round(duration_s, 4) + 0.0,
            "has_root": has_root,
            "bone_hashes": bone_hashes,
            "frame_count": frame_count,
            "data_zlib_b64": data_b64,
        })
    return out


def pack(sequence: int, streams: list[dict] | None) -> bytes:
    """Pack validated dense streams into a DLYDNS01 sidecar payload."""
    items = validate(streams or [])
    header_bytes = HEADER.size + len(items) * STREAM_DESC.size
    body_chunks: list[bytes] = []
    descs: list[tuple] = []
    cursor = header_bytes

    for s in items:
        bone_hashes = s["bone_hashes"]
        has_root = bool(s["has_root"])
        frame_count = int(s["frame_count"])
        floats_per_frame = (7 if has_root else 0) + len(bone_hashes) * 4
        frame_stride_bytes = floats_per_frame * 4

        hashes_offset = cursor
        hashes_bytes = struct.pack(f"<{len(bone_hashes)}I", *bone_hashes) if bone_hashes else b""
        body_chunks.append(hashes_bytes)
        cursor += len(hashes_bytes)

        frames_offset = cursor
        raw_frames = zlib.decompress(base64.b64decode(s["data_zlib_b64"].encode("ascii")))
        if len(raw_frames) != frame_count * frame_stride_bytes:
            raise ValueError("Dense stream frame byte size mismatch during pack")
        body_chunks.append(raw_frames)
        cursor += len(raw_frames)

        if cursor > MAX_MAPPING_BYTES:
            raise ValueError("Dense stream sidecar exceeds 8 MiB cap")

        descs.append((
            int(s["uid"]),
            FLAG_HAS_ROOT if has_root else 0,
            float(s["fps"]),
            float(s["start_s"]),
            float(s["duration_s"]),
            frame_count,
            len(bone_hashes),
            hashes_offset,
            frames_offset,
            frame_stride_bytes,
            0, 0,
        ))

    buf = bytearray(cursor)
    HEADER.pack_into(buf, 0, MAGIC, int(sequence) & 0xFFFFFFFF, ABI, 0, len(items), cursor, 0, 0, 0)
    for i, desc in enumerate(descs):
        STREAM_DESC.pack_into(buf, HEADER.size + i * STREAM_DESC.size, *desc)
    pos = header_bytes
    for chunk in body_chunks:
        buf[pos:pos + len(chunk)] = chunk
        pos += len(chunk)
    return bytes(buf)


def unpack(data: bytes) -> dict:
    """Decode a DLYDNS01 payload back into validated Python stream dicts."""
    if len(data) < HEADER.size:
        raise ValueError("DLYDNS01 payload is truncated")
    magic, seq, abi, _flags, count, total_bytes, _r0, _r1, _r2 = HEADER.unpack_from(data, 0)
    if magic != MAGIC or abi != ABI or count > MAX_STREAMS or total_bytes > len(data):
        raise ValueError("Invalid DLYDNS01 header")
    streams: list[dict] = []
    for i in range(count):
        (uid, sflags, fps, start_s, duration_s, frame_count, bone_count,
         hashes_off, frames_off, stride_bytes, _sr0, _sr1) = STREAM_DESC.unpack_from(
            data, HEADER.size + i * STREAM_DESC.size
        )
        has_root = bool(sflags & FLAG_HAS_ROOT)
        bone_hashes = (
            list(struct.unpack_from(f"<{bone_count}I", data, hashes_off)) if bone_count else []
        )
        raw_frames = data[frames_off:frames_off + frame_count * stride_bytes]
        b64 = base64.b64encode(zlib.compress(raw_frames, level=6)).decode("ascii")
        streams.append({
            "uid": uid,
            "fps": round(fps, 4) + 0.0,
            "start_s": round(start_s, 4) + 0.0,
            "duration_s": round(duration_s, 4) + 0.0,
            "has_root": has_root,
            "bone_hashes": bone_hashes,
            "frame_count": frame_count,
            "data_zlib_b64": b64,
        })
    return {"sequence": seq, "streams": validate(streams)}


def build_stream_from_poses(uid: int, samples: list[tuple[float, dict]], *,
                            fps: float = 60.0) -> dict:
    """Pack a sequence of `(time_s, rig_pose_dict)` frames into a lossless
    dense stream dict (with inline zlib-base64 payload)."""
    if not samples:
        raise ValueError("At least one pose sample is required")
    ordered = sorted(samples, key=lambda pair: pair[0])
    start_s = max(0.0, float(ordered[0][0]))
    end_s = max(start_s, float(ordered[-1][0]))
    duration_s = max(0.0, end_s - start_s)

    bone_set: set[str] = set()
    has_root = False
    for _t, pose in ordered:
        bone_set.update((pose.get("bones") or {}).keys())
        if pose.get("root_pos") is not None or pose.get("root_rot") is not None:
            has_root = True

    sorted_keys = sorted(bone_set)
    bone_hashes = [int(k, 16) for k in sorted_keys]
    flat: list[float] = []
    for _t, pose in ordered:
        if has_root:
            rp = pose.get("root_pos") or [0.0, 0.0, 0.0]
            rr = pose.get("root_rot") or [0.0, 0.0, 0.0]
            qr = anim_layers.euler_deg_to_quat(float(rr[0]), float(rr[1]), float(rr[2]))
            flat.extend((float(rp[0]), float(rp[1]), float(rp[2]), qr[0], qr[1], qr[2], qr[3]))
        bones = pose.get("bones") or {}
        for bk in sorted_keys:
            ang = bones.get(bk, (0.0, 0.0, 0.0))
            q = anim_layers.euler_deg_to_quat(float(ang[0]), float(ang[1]), float(ang[2]))
            flat.extend(q)

    return validate([{
        "uid": uid,
        "fps": fps,
        "start_s": start_s,
        "duration_s": duration_s,
        "has_root": has_root,
        "bone_hashes": bone_hashes,
        "frames": flat,
    }])[0]


def sample_pose(stream: dict, time_s: float) -> dict:
    """Sample a validated dense stream at `time_s` into a `rig_pose` dict."""
    frame_count = int(stream["frame_count"])
    bone_hashes = stream["bone_hashes"]
    has_root = bool(stream["has_root"])
    floats_per_frame = (7 if has_root else 0) + len(bone_hashes) * 4
    flat = _decode_frames_b64(stream["data_zlib_b64"], frame_count * floats_per_frame)

    rel = max(0.0, float(time_s) - float(stream["start_s"]))
    exact = rel * float(stream["fps"])
    max_idx = frame_count - 1
    i0 = 0 if exact <= 0.0 else min(max_idx, int(exact))
    i1 = min(max_idx, i0 + 1)
    alpha = 0.0 if i0 == i1 else max(0.0, min(1.0, exact - i0))

    b0 = i0 * floats_per_frame
    b1 = i1 * floats_per_frame
    off = 0
    out: dict[str, Any] = {}
    if has_root:
        rp = [
            round(flat[b0 + k] + (flat[b1 + k] - flat[b0 + k]) * alpha, 4) + 0.0
            for k in range(3)
        ]
        q0 = (flat[b0 + 3], flat[b0 + 4], flat[b0 + 5], flat[b0 + 6])
        q1 = (flat[b1 + 3], flat[b1 + 4], flat[b1 + 5], flat[b1 + 6])
        rr = list(anim_layers.quat_to_euler_deg(anim_layers.quat_slerp(q0, q1, alpha)))
        if any(abs(v) > 1e-4 for v in rp):
            out["root_pos"] = rp
        if any(abs(v) > 1e-4 for v in rr):
            out["root_rot"] = rr
        off = 7

    bones = {}
    for bi, bh in enumerate(bone_hashes):
        o0 = b0 + off + bi * 4
        o1 = b1 + off + bi * 4
        q0 = (flat[o0], flat[o0 + 1], flat[o0 + 2], flat[o0 + 3])
        q1 = (flat[o1], flat[o1 + 1], flat[o1 + 2], flat[o1 + 3])
        p, y, r = anim_layers.quat_to_euler_deg(anim_layers.quat_slerp(q0, q1, alpha))
        if abs(p) > 1e-4 or abs(y) > 1e-4 or abs(r) > 1e-4:
            bones[rig_pose.key_text(bh)] = [p, y, r]
    if bones:
        out["bones"] = bones
    return rig_pose.validate(out, max_bones=MAX_BONES)
