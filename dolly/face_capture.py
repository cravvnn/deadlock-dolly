"""Pure-UDP Live Link Face (Apple ARKit 52 Binary v2/v6 + OSC 1.0) receiver and FACS mapper.

Zero third-party dependencies: uses Python's standard library ``socket`` and
``struct`` to receive BOTH:
  * **Unreal Live Link Face native binary UDP packets** (default Live Link
    target on UDP port 11111 — packet version 6 or 2, 36-byte UUID, subject
    name, timecode, and 61 big-endian float32 ARKit blendshapes + head/eye
    angles), AND
  * **OSC 1.0 / ``#bundle`` packets** (Live Link Face OSC mode, FaceCap ``/W``
    + ``/HRT``, or packed ``/LiveLink`` / ``/blendshape/*`` streams).

Maps Apple's 52 ARKit blendshapes + head/eye rotation onto Deadlock Dolly's live
``rig_pose`` channels (and Deadlock's 24 native FACS morph controllers), smooths
them with a One-Euro adaptive filter, and optionally decimates a recorded take
into editable Anim timeline keyframes.

Quick CLI test with an iPhone running Unreal Live Link Face (Live Link target or OSC):
    py -3.12 -m dolly.face_capture --port 11111

Self-test without an iPhone (loopback synthetic packet stream):
    py -3.12 -m dolly.face_capture --self-test
"""
from __future__ import annotations

import argparse
import atexit
from collections import deque
from dataclasses import dataclass, field
import logging
import math
import socket
import struct
import threading
import time
from typing import Any, Callable
import weakref

from . import anim_timeline, rig_pose

LOG = logging.getLogger("dolly.face_capture")

DEFAULT_OSC_PORT = 11111
DEFAULT_OSC_HOST = "0.0.0.0"
MAX_DATAGRAM_BYTES = 16384
MAX_RECORDED_SAMPLES = 36000
_MAX_BUNDLE_DEPTH = 4
_ACTIVE_RECEIVERS: "weakref.WeakSet[LiveLinkFaceReceiver]" = weakref.WeakSet()


def shutdown_all_receivers() -> None:
    for rx in list(_ACTIVE_RECEIVERS):
        try:
            rx.stop()
        except Exception:
            pass


_shutdown_all_receivers = shutdown_all_receivers
atexit.register(shutdown_all_receivers)


def local_lan_ipv4_addresses() -> list[str]:
    """Return local non-loopback IPv4 addresses, preferring the active default route."""
    found: list[str] = []
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.connect(("8.8.8.8", 80))
            primary = str(sock.getsockname()[0])
            if primary and not primary.startswith("127."):
                found.append(primary)
        finally:
            sock.close()
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = str(info[4][0])
            if ip and not ip.startswith("127.") and not ip.startswith("169.254.") and ip not in found:
                found.append(ip)
    except OSError:
        pass
    return found or ["127.0.0.1"]

# Canonical Apple ARKit 52 blendshape names (exact Live Link Face order).
ARKIT_52: tuple[str, ...] = (
    "eyeBlinkLeft",
    "eyeLookDownLeft",
    "eyeLookInLeft",
    "eyeLookOutLeft",
    "eyeLookUpLeft",
    "eyeSquintLeft",
    "eyeWideLeft",
    "eyeBlinkRight",
    "eyeLookDownRight",
    "eyeLookInRight",
    "eyeLookOutRight",
    "eyeLookUpRight",
    "eyeSquintRight",
    "eyeWideRight",
    "jawForward",
    "jawLeft",
    "jawRight",
    "jawOpen",
    "mouthClose",
    "mouthFunnel",
    "mouthPucker",
    "mouthLeft",
    "mouthRight",
    "mouthSmileLeft",
    "mouthSmileRight",
    "mouthFrownLeft",
    "mouthFrownRight",
    "mouthDimpleLeft",
    "mouthDimpleRight",
    "mouthStretchLeft",
    "mouthStretchRight",
    "mouthRollLower",
    "mouthRollUpper",
    "mouthShrugLower",
    "mouthShrugUpper",
    "mouthPressLeft",
    "mouthPressRight",
    "mouthLowerDownLeft",
    "mouthLowerDownRight",
    "mouthUpperUpLeft",
    "mouthUpperUpRight",
    "browDownLeft",
    "browDownRight",
    "browInnerUp",
    "browOuterUpLeft",
    "browOuterUpRight",
    "cheekPuff",
    "cheekSquintLeft",
    "cheekSquintRight",
    "noseSneerLeft",
    "noseSneerRight",
    "tongueOut",
)

ARKIT_HEAD_AND_EYES: tuple[str, ...] = (
    "headYaw",
    "headPitch",
    "headRoll",
    "leftEyeYaw",
    "leftEyePitch",
    "leftEyeRoll",
    "rightEyeYaw",
    "rightEyePitch",
    "rightEyeRoll",
)

# 3D head translation in camera space (centimeters): +X right, +Y up, +Z toward camera.
ARKIT_HEAD_TRANSLATION: tuple[str, ...] = (
    "headX",
    "headY",
    "headZ",
)

HEAD_XYZ_MODES: tuple[str, ...] = ("lean", "root", "both")

_ARKIT_LOOKUP: dict[str, str] = {
    name.casefold(): name for name in (*ARKIT_52, *ARKIT_HEAD_AND_EYES, *ARKIT_HEAD_TRANSLATION)
}

# Deadlock's 24 native FACS morph controllers (native/src/dolly_rig_morphs.cpp).
FACS_24: tuple[tuple[str, bool], ...] = (
    ("eyeClosedAndLidRaiser", True),
    ("eyeClosed", True),
    ("upperLidRaiser", True),
    ("innerBrowRaiser", True),
    ("outerBrowRaiser", True),
    ("browLowerer", True),
    ("innerBrowLowerer", True),
    ("squint", True),
    ("cheekRaiser", True),
    ("lipCornerPuller", True),
    ("lipCornerDepressor", True),
    ("lipStretcher", True),
    ("chinRaiser", True),
    ("upperLipRaiser", True),
    ("noseWrinkler", True),
    ("nostrilDilator", True),
    ("lipPuckerer", True),
    ("upperLipTightener", True),
    ("lowerLipTightener", True),
    ("upperLipForward", True),
    ("lowerLipForward", True),
    ("lowerLipDepressor", True),
    ("jawOpen", False),
    ("jawSuckAndThrust", False),
)


def _clamp(value: float, low: float, high: float) -> float:
    if not math.isfinite(value):
        return 0.0
    return max(low, min(high, value))


def _clamp01(value: float) -> float:
    return _clamp(value, 0.0, 1.0)


def _pad4(offset: int) -> int:
    return (offset + 3) & ~3


def _read_osc_string(data: bytes, offset: int) -> tuple[str, int]:
    nul = data.find(b"\x00", offset)
    if nul < 0:
        raise ValueError("Unterminated OSC string")
    text = data[offset:nul].decode("utf-8", errors="replace")
    next_off = _pad4(nul + 1)
    if next_off > len(data):
        raise ValueError("Truncated OSC string padding")
    return text, next_off


def decode_osc_packet(data: bytes, *, _depth: int = 0) -> list[tuple[str, list[object]]]:
    """Decode an OSC 1.0 message or ``#bundle`` into ``[(address, args), ...]``.

    Raises ``ValueError`` on malformed or truncated payloads.
    """
    if _depth > _MAX_BUNDLE_DEPTH:
        raise ValueError("OSC bundle nesting limit exceeded")
    if not data or len(data) > MAX_DATAGRAM_BYTES:
        raise ValueError("OSC packet size out of bounds")
    if data.startswith(b"#bundle\x00"):
        if len(data) < 16:
            raise ValueError("Truncated OSC bundle header")
        offset = 16  # 8 bytes "#bundle\0" + 8 bytes NTP timetag
        messages: list[tuple[str, list[object]]] = []
        while offset < len(data):
            if offset + 4 > len(data):
                raise ValueError("Truncated OSC bundle element size")
            (size,) = struct.unpack_from(">i", data, offset)
            offset += 4
            if size <= 0 or offset + size > len(data):
                raise ValueError("Invalid OSC bundle element size")
            messages.extend(decode_osc_packet(data[offset:offset + size], _depth=_depth + 1))
            offset += size
        return messages

    address, offset = _read_osc_string(data, 0)
    if not address.startswith("/"):
        raise ValueError("OSC address must start with '/'")
    if offset >= len(data):
        return [(address, [])]
    tags, offset = _read_osc_string(data, offset)
    if not tags.startswith(","):
        raise ValueError("OSC type tag string must start with ','")
    args: list[object] = []
    for tag in tags[1:]:
        if tag == "f":
            if offset + 4 > len(data):
                raise ValueError("Truncated OSC float32")
            (val,) = struct.unpack_from(">f", data, offset)
            offset += 4
            args.append(float(val))
        elif tag == "d":
            if offset + 8 > len(data):
                raise ValueError("Truncated OSC float64")
            (val,) = struct.unpack_from(">d", data, offset)
            offset += 8
            args.append(float(val))
        elif tag == "i":
            if offset + 4 > len(data):
                raise ValueError("Truncated OSC int32")
            (val,) = struct.unpack_from(">i", data, offset)
            offset += 4
            args.append(int(val))
        elif tag == "s":
            text, offset = _read_osc_string(data, offset)
            args.append(text)
        elif tag == "b":
            if offset + 4 > len(data):
                raise ValueError("Truncated OSC blob size")
            (blob_len,) = struct.unpack_from(">i", data, offset)
            offset += 4
            if blob_len < 0 or offset + blob_len > len(data):
                raise ValueError("Invalid OSC blob size")
            args.append(data[offset:offset + blob_len])
            offset = _pad4(offset + blob_len)
        elif tag == "T":
            args.append(True)
        elif tag == "F":
            args.append(False)
        elif tag in ("N", "I"):
            args.append(None)
        else:
            raise ValueError(f"Unsupported OSC type tag: {tag!r}")
    return [(address, args)]


def encode_osc_message(address: str, *args: object) -> bytes:
    """Encode an OSC 1.0 message (useful for self-tests and loopback verification)."""
    if not address.startswith("/"):
        raise ValueError("OSC address must start with '/'")
    def _osc_str(text: str) -> bytes:
        raw = text.encode("utf-8") + b"\x00"
        pad = (-len(raw)) & 3
        return raw + (b"\x00" * pad)

    tags = [","]
    payload = bytearray()
    for arg in args:
        if isinstance(arg, bool):
            tags.append("T" if arg else "F")
        elif isinstance(arg, int):
            tags.append("i")
            payload.extend(struct.pack(">i", arg))
        elif isinstance(arg, float):
            tags.append("f")
            payload.extend(struct.pack(">f", arg))
        elif isinstance(arg, str):
            tags.append("s")
            payload.extend(_osc_str(arg))
        else:
            raise TypeError(f"Unsupported OSC argument type: {type(arg).__name__}")
    return _osc_str(address) + _osc_str("".join(tags)) + bytes(payload)


def encode_livelink_binary_packet(
    blendshapes: dict[str, float] | list[float],
    head_eyes_rad: dict[str, float] | list[float] | None = None,
    *,
    subject: str = "iPhone",
    device_id: str = "00000000-0000-0000-0000-000000000000",
    version: int = 6,
    length_prefixed_device_id: bool = True,
) -> bytes:
    """Encode an Unreal Live Link Face binary v6 UDP datagram (61 big-endian floats)."""
    if isinstance(blendshapes, dict):
        bs_vals = [_clamp01(float(blendshapes.get(name, 0.0))) for name in ARKIT_52]
    else:
        bs_vals = [_clamp01(float(v)) for v in list(blendshapes)[:len(ARKIT_52)]]
        bs_vals.extend([0.0] * (len(ARKIT_52) - len(bs_vals)))
    if head_eyes_rad is None:
        he_vals = [0.0] * len(ARKIT_HEAD_AND_EYES)
    elif isinstance(head_eyes_rad, dict):
        he_vals = [float(head_eyes_rad.get(name, 0.0)) for name in ARKIT_HEAD_AND_EYES]
    else:
        he_vals = [float(v) for v in list(head_eyes_rad)[:len(ARKIT_HEAD_AND_EYES)]]
        he_vals.extend([0.0] * (len(ARKIT_HEAD_AND_EYES) - len(he_vals)))

    subj_bytes = subject.encode("utf-8")
    buf = bytearray()
    buf.append(version & 0xFF)
    if length_prefixed_device_id:
        dev_bytes = device_id.encode("utf-8")
        buf.extend(struct.pack(">i", len(dev_bytes)))
        buf.extend(dev_bytes)
    else:
        uuid_bytes = device_id.encode("ascii", errors="replace")[:37].ljust(37, b"0")
        buf.extend(uuid_bytes)
    buf.extend(struct.pack(">i", len(subj_bytes)))
    buf.extend(subj_bytes)
    # Timecode: frame_number (int32), sub_frame (float32), fps_num (int32), fps_den (int32)
    buf.extend(struct.pack(">ifii", 0, 0.0, 60, 1))
    all_floats = bs_vals + he_vals
    buf.append(len(all_floats) & 0xFF)
    buf.extend(struct.pack(f">{len(all_floats)}f", *all_floats))
    return bytes(buf)


def _try_decode_livelink_from_subject(data: bytes, pos: int) -> tuple[dict[str, float], dict[str, float], str] | None:
    if pos + 4 > len(data):
        return None
    (name_len,) = struct.unpack_from(">i", data, pos)
    pos += 4
    if name_len < 0 or name_len > 256 or pos + name_len + 17 > len(data):
        return None
    subject = data[pos:pos + name_len].decode("utf-8", errors="replace")
    pos += name_len
    pos += 16  # timecode (frame, subframe, fps_num, fps_den)
    count = data[pos]
    pos += 1
    if count < len(ARKIT_52) or count > 80:
        return None
    end = pos + count * 4
    if end != len(data):
        return None
    floats = struct.unpack_from(f">{count}f", data, pos)
    if not all(math.isfinite(v) and -0.25 <= v <= 1.5 for v in floats[:len(ARKIT_52)]):
        return None
    blendshapes = {
        name: _clamp01(float(val))
        for name, val in zip(ARKIT_52, floats[:len(ARKIT_52)])
    }
    head_eyes: dict[str, float] = {}
    if count >= len(ARKIT_52) + len(ARKIT_HEAD_AND_EYES):
        tail = floats[len(ARKIT_52):len(ARKIT_52) + len(ARKIT_HEAD_AND_EYES)]
        if not all(math.isfinite(v) and -3.5 <= v <= 3.5 for v in tail):
            return None
        for name, val in zip(ARKIT_HEAD_AND_EYES, tail):
            head_eyes[name] = math.degrees(float(val))
    return blendshapes, head_eyes, subject


def decode_livelink_binary_packet(data: bytes) -> tuple[dict[str, float], dict[str, float], str]:
    """Decode an Unreal Live Link Face binary UDP packet (v2-v6).

    Handles both real-world Unreal Live Link Face wire variants on UDP 11111:
      1. Standard UE ``FNboSerializeToBuffer`` (iOS Live Link Face app):
         ``version(1B) + >i dev_len + dev_id + >i subj_len + subject + 16B timecode + count(1B) + count*>f``
      2. PyLiveLinkFace / fixed-UUID variant:
         ``version(1B) + 37B ($UUID) or 36B UUID + >i subj_len + subject + 16B timecode + count(1B) + count*>f``

    Returns ``(blendshapes, head_eyes_degrees, subject_name)`` or raises ``ValueError``.
    """
    if len(data) < 1 + 4 + 4 + 16 + 1 + len(ARKIT_52) * 4:
        raise ValueError("Packet too short for Live Link Face binary format")
    version = data[0]
    if version not in (2, 3, 4, 5, 6):
        raise ValueError(f"Unsupported Live Link Face binary version: {version}")

    # Variant 1: 4-byte big-endian length-prefixed device_id (official iOS Live Link Face)
    (dev_len,) = struct.unpack_from(">i", data, 1)
    if 0 <= dev_len <= 256:
        parsed = _try_decode_livelink_from_subject(data, 1 + 4 + dev_len)
        if parsed is not None:
            return parsed

    # Variant 2: fixed 37-byte ($UUID) or 36-byte UUID (PyLiveLinkFace / third-party)
    uuid_lengths = (37, 36) if data[1:2] == b"$" else (36, 37)
    for uuid_len in uuid_lengths:
        parsed = _try_decode_livelink_from_subject(data, 1 + uuid_len)
        if parsed is not None:
            return parsed

    raise ValueError("Packet does not match Unreal Live Link Face binary layout")


def decode_face_datagram(data: bytes) -> tuple[dict[str, float], dict[str, float], str]:
    """Auto-detect and decode either Unreal Live Link Face binary or OSC 1.0 UDP packet.

    Returns ``(blendshapes, head_eyes_degrees, protocol_tag)``.
    """
    if not data or len(data) > MAX_DATAGRAM_BYTES:
        raise ValueError("Datagram size out of bounds")
    if data.startswith(b"/") or data.startswith(b"#bundle\x00"):
        messages = decode_osc_packet(data)
        bs, he = parse_livelink_osc_messages(messages)
        return bs, he, "OSC"
    bs, he, subject = decode_livelink_binary_packet(data)
    tag = f"LiveLink ({subject})" if subject else "LiveLink"
    return bs, he, tag


def parse_livelink_osc_messages(
    messages: list[tuple[str, list[object]]],
) -> tuple[dict[str, float], dict[str, float]]:
    """Extract ``(blendshapes, head_and_eyes)`` from decoded Live Link Face OSC messages.

    Supports:
      * Per-channel OSC paths such as ``/jawOpen``, ``/blendshape/jawOpen``,
        ``/ARKit/eyeBlinkLeft``, ``/headYaw``, ``/headPitch``, ``/headRoll``.
      * FaceCap indexed blendshape messages ``/W <index:int> <weight:float>``.
      * Head rotation vectors ``/HRT <pitch> <yaw> <roll>`` or ``/headRotate``.
      * Packed 52-float or 61-float payloads on ``/LiveLink``, ``/ARKit``,
        ``/blendshapes``, or ``/face`` (leading subject-name string optional).
    """
    blendshapes: dict[str, float] = {}
    head_eyes: dict[str, float] = {}

    for address, args in messages:
        if not args:
            continue
        leaf = address.rsplit("/", 1)[-1]
        leaf_low = leaf.casefold()

        # FaceCap indexed blendshape: /W <idx> <value>
        if (leaf == "W" and len(args) >= 2
                and isinstance(args[0], int) and not isinstance(args[0], bool)
                and isinstance(args[1], (int, float)) and not isinstance(args[1], bool)):
            idx = int(args[0])
            val = float(args[1])
            if 0 <= idx < len(ARKIT_52) and math.isfinite(val):
                blendshapes[ARKIT_52[idx]] = _clamp01(val)
            continue

        # Head rotation triplet: /HRT or /headRotate (pitch, yaw, roll in degrees)
        if leaf_low in ("hrt", "headrotate", "headrotation") and len(args) >= 3:
            nums = [float(a) for a in args[:3]
                    if isinstance(a, (int, float)) and not isinstance(a, bool)]
            if len(nums) == 3 and all(math.isfinite(v) for v in nums):
                head_eyes["headPitch"] = nums[0]
                head_eyes["headYaw"] = nums[1]
                head_eyes["headRoll"] = nums[2]
                continue

        # Head translation triplet: /HT or /headTranslate (x, y, z in centimeters)
        if leaf_low in ("ht", "headtranslate", "headtranslation", "headpos", "headposition") and len(args) >= 3:
            nums = [float(a) for a in args[:3]
                    if isinstance(a, (int, float)) and not isinstance(a, bool)]
            if len(nums) == 3 and all(math.isfinite(v) for v in nums):
                head_eyes["headX"] = _clamp(nums[0], -200.0, 200.0)
                head_eyes["headY"] = _clamp(nums[1], -200.0, 200.0)
                head_eyes["headZ"] = _clamp(nums[2], -300.0, 300.0)
                continue

        # Packed 52 or 61 float vector: /LiveLink, /ARKit, /blendshapes, /face
        # Unreal Live Link Face tail angles are radians; convert explicitly to degrees.
        if leaf_low in ("livelink", "arkit", "blendshapes", "face"):
            floats = [float(a) for a in args if isinstance(a, (int, float)) and not isinstance(a, bool)]
            if len(floats) >= len(ARKIT_52):
                for name, val in zip(ARKIT_52, floats[:len(ARKIT_52)]):
                    blendshapes[name] = _clamp01(val)
                if len(floats) >= len(ARKIT_52) + len(ARKIT_HEAD_AND_EYES):
                    tail = floats[len(ARKIT_52):len(ARKIT_52) + len(ARKIT_HEAD_AND_EYES)]
                    for name, val in zip(ARKIT_HEAD_AND_EYES, tail):
                        if math.isfinite(val):
                            head_eyes[name] = math.degrees(val)
                continue

        # Single named channel (e.g. /jawOpen, /blendshape/eyeBlinkLeft, /headYaw in radians, /headX in cm)
        canonical = _ARKIT_LOOKUP.get(leaf_low)
        if canonical is not None:
            numeric = next((float(a) for a in args if isinstance(a, (int, float)) and not isinstance(a, bool)), None)
            if numeric is not None and math.isfinite(numeric):
                if canonical in ARKIT_HEAD_AND_EYES:
                    head_eyes[canonical] = math.degrees(numeric)
                elif canonical in ARKIT_HEAD_TRANSLATION:
                    head_eyes[canonical] = _clamp(numeric, -300.0, 300.0)
                else:
                    blendshapes[canonical] = _clamp01(numeric)

    return blendshapes, head_eyes


class OneEuroFilter:
    """Adaptive low-pass filter (Casiez et al., 2012) for jitter-free live mocap.

    Low ``min_cutoff`` removes micro-jitter at rest while ``beta`` increases the
    cutoff frequency during fast blinks and speech so responsiveness stays crisp.
    """

    def __init__(self, min_cutoff: float = 1.6, beta: float = 0.08, d_cutoff: float = 1.0):
        self.min_cutoff = max(0.05, float(min_cutoff))
        self.beta = max(0.0, float(beta))
        self.d_cutoff = max(0.05, float(d_cutoff))
        self._x_prev: float | None = None
        self._dx_prev: float = 0.0
        self._t_prev: float | None = None

    @staticmethod
    def _alpha(cutoff: float, dt: float) -> float:
        tau = 1.0 / (2.0 * math.pi * cutoff)
        return 1.0 / (1.0 + tau / max(dt, 1e-4))

    def reset(self) -> None:
        self._x_prev = None
        self._dx_prev = 0.0
        self._t_prev = None

    def filter(self, value: float, timestamp: float) -> float:
        if not math.isfinite(value):
            return self._x_prev if self._x_prev is not None else 0.0
        if self._x_prev is None or self._t_prev is None:
            self._x_prev = value
            self._dx_prev = 0.0
            self._t_prev = timestamp
            return value
        dt = max(1e-4, timestamp - self._t_prev)
        self._t_prev = timestamp
        dx = (value - self._x_prev) / dt
        a_d = self._alpha(self.d_cutoff, dt)
        dx_hat = a_d * dx + (1.0 - a_d) * self._dx_prev
        self._dx_prev = dx_hat
        cutoff = self.min_cutoff + self.beta * abs(dx_hat)
        a = self._alpha(cutoff, dt)
        x_hat = a * value + (1.0 - a) * self._x_prev
        self._x_prev = x_hat
        return x_hat


def arkit_to_facs24(blendshapes: dict[str, float]) -> dict[str, tuple[float, float] | float]:
    """Map Apple ARKit 52 blendshapes onto Deadlock's 24 native FACS controllers.

    Sided controllers return ``(left, right)`` in ``0.0 .. 1.0``; scalar
    controllers (``jawOpen``, ``jawSuckAndThrust``) return a single float.
    """
    b = lambda name: _clamp01(float(blendshapes.get(name, 0.0)))
    eye_closed_l, eye_closed_r = b("eyeBlinkLeft"), b("eyeBlinkRight")
    lid_raise_l, lid_raise_r = b("eyeWideLeft"), b("eyeWideRight")
    jaw_fwd = b("jawForward")
    mouth_close = b("mouthClose")
    return {
        # Native dolly_rig_morphs.cpp: +1 = lid raiser (wide), -1 = closed.
        "eyeClosedAndLidRaiser": (
            _clamp(lid_raise_l - eye_closed_l, -1.0, 1.0),
            _clamp(lid_raise_r - eye_closed_r, -1.0, 1.0),
        ),
        "eyeClosed": (eye_closed_l, eye_closed_r),
        "upperLidRaiser": (lid_raise_l, lid_raise_r),
        "innerBrowRaiser": (b("browInnerUp"), b("browInnerUp")),
        "outerBrowRaiser": (b("browOuterUpLeft"), b("browOuterUpRight")),
        "browLowerer": (b("browDownLeft"), b("browDownRight")),
        "innerBrowLowerer": (b("browDownLeft") * 0.75, b("browDownRight") * 0.75),
        "squint": (b("eyeSquintLeft"), b("eyeSquintRight")),
        "cheekRaiser": (b("cheekSquintLeft"), b("cheekSquintRight")),
        "lipCornerPuller": (b("mouthSmileLeft"), b("mouthSmileRight")),
        "lipCornerDepressor": (b("mouthFrownLeft"), b("mouthFrownRight")),
        "lipStretcher": (b("mouthStretchLeft"), b("mouthStretchRight")),
        "chinRaiser": (b("mouthShrugLower"), b("mouthShrugLower")),
        "upperLipRaiser": (b("mouthUpperUpLeft"), b("mouthUpperUpRight")),
        "noseWrinkler": (b("noseSneerLeft"), b("noseSneerRight")),
        "nostrilDilator": (b("noseSneerLeft") * 0.65, b("noseSneerRight") * 0.65),
        "lipPuckerer": (b("mouthPucker"), b("mouthPucker")),
        "upperLipTightener": (b("mouthPressLeft"), b("mouthPressRight")),
        "lowerLipTightener": (b("mouthRollLower"), b("mouthRollLower")),
        "upperLipForward": (b("mouthFunnel"), b("mouthFunnel")),
        "lowerLipForward": (b("mouthFunnel") * 0.85, b("mouthFunnel") * 0.85),
        "lowerLipDepressor": (b("mouthLowerDownLeft"), b("mouthLowerDownRight")),
        "jawOpen": _clamp01(b("jawOpen") * (1.0 - 0.35 * mouth_close)),
        "jawSuckAndThrust": _clamp(jaw_fwd - b("mouthRollLower") * 0.4, -1.0, 1.0),
    }


def arkit_to_rig_pose(
    blendshapes: dict[str, float],
    head_eyes: dict[str, float] | None = None,
    *,
    gain: float = 1.0,
    head_gain: float = 1.0,
    eye_gain: float = 1.0,
    head_xyz_gain: float = 1.0,
    drive_head: bool = True,
    drive_head_xyz: bool = True,
    head_xyz_mode: str = "lean",
    drive_eyes: bool = True,
    drive_morphs: bool = True,
    deadzone: float = 0.02,
) -> dict[str, Any]:
    """Map Apple ARKit 52 + 6-DoF head/eye pose onto a Deadlock Dolly ``rig_pose`` patch.

    The returned dict contains ``controls``, ``face``, ``face_expr`` and (with
    ``drive_morphs``) ``face_lr`` sub-dicts clamped strictly to
    ``rig_pose.CONTROL_RANGES`` and ``rig_pose.DETAIL_RANGES``, plus optional
    ``root_pos`` when 6-DoF head translation drives root translation.

    ``head_xyz_mode`` controls how calibrated 3D head movement ``(headX, headY, headZ)``
    in centimeters reacts on the character:
      * ``"lean"`` (default): natural upper-body lean via ``spine_bend`` (forward/back)
        and ``spine_lean`` (side-to-side), keeping feet planted.
      * ``"root"``: direct 6-DoF skeleton translation via ``root_pos`` ``[x, y, z]``.
      * ``"both"``: blended upper-body lean + subtle ``root_pos`` shift.
    """
    he = head_eyes or {}
    g = max(0.0, min(2.5, float(gain)))
    hg = max(0.0, min(2.0, float(head_gain)))
    eg = max(0.0, min(2.0, float(eye_gain)))
    xyz_g = max(0.0, min(2.5, float(head_xyz_gain)))
    xyz_mode = str(head_xyz_mode or "lean").strip().lower()
    if xyz_mode not in HEAD_XYZ_MODES:
        xyz_mode = "lean"
    dz = max(0.0, min(0.25, float(deadzone)))

    def _b(name: str) -> float:
        val = _clamp01(float(blendshapes.get(name, 0.0)))
        if val < dz:
            return 0.0
        return _clamp01((val - dz) / max(1e-4, 1.0 - dz))

    def _det(name: str, raw: float) -> int:
        lo, hi = rig_pose.DETAIL_RANGES[name]
        return int(round(_clamp(raw, float(lo), float(hi))))

    controls: dict[str, float] = {}
    face: dict[str, int] = {}
    face_expr: dict[str, int] = {}
    face_lr: dict[str, int] = {}
    root_pos: list[float] | None = None

    if drive_head and ("headYaw" in he or "headPitch" in he or "headRoll" in he):
        yaw_deg = float(he.get("headYaw", 0.0)) * hg
        pitch_deg = float(he.get("headPitch", 0.0)) * hg
        lo_y, hi_y = rig_pose.CONTROL_RANGES["head_yaw"]
        lo_p, hi_p = rig_pose.CONTROL_RANGES["head_pitch"]
        controls["head_yaw"] = round(_clamp(yaw_deg, lo_y, hi_y), 2)
        controls["head_pitch"] = round(_clamp(pitch_deg, lo_p, hi_p), 2)
        if "headRoll" in he:
            roll_deg = float(he.get("headRoll", 0.0)) * hg
            lo_r, hi_r = rig_pose.CONTROL_RANGES["head_roll"]
            controls["head_roll"] = round(_clamp(roll_deg, lo_r, hi_r), 2)

    if drive_head and drive_head_xyz and any(k in he for k in ARKIT_HEAD_TRANSLATION):
        dx_cm = float(he.get("headX", 0.0))
        dy_cm = float(he.get("headY", 0.0))
        dz_cm = float(he.get("headZ", 0.0))
        # Apply a small positional deadzone (~0.4 cm) so resting noise stays still.
        def _xyz_dz(val: float) -> float:
            if not math.isfinite(val) or abs(val) < 0.4:
                return 0.0
            return val - math.copysign(0.4, val)

        dx_cm = _xyz_dz(dx_cm)
        dy_cm = _xyz_dz(dy_cm)
        dz_cm = _xyz_dz(dz_cm)

        if xyz_mode in ("lean", "both"):
            lean_scale = 0.65 if xyz_mode == "both" else 1.0
            # +dz_cm (leaning toward camera) -> forward spine_bend (+Y); +dx_cm -> spine_lean (+X).
            bend = (dz_cm * 1.4 - dy_cm * 0.35) * xyz_g * lean_scale
            lean = dx_cm * 1.3 * xyz_g * lean_scale
            lo_b, hi_b = rig_pose.CONTROL_RANGES["spine_bend"]
            lo_l, hi_l = rig_pose.CONTROL_RANGES["spine_lean"]
            controls["spine_bend"] = round(_clamp(bend, max(lo_b, -30.0), min(hi_b, 42.0)), 2)
            controls["spine_lean"] = round(_clamp(lean, max(lo_l, -28.0), min(hi_l, 28.0)), 2)

        if xyz_mode in ("root", "both"):
            root_scale = 0.6 if xyz_mode == "both" else 1.0
            # 1 cm ~= 0.3937 Source units; Source model axes: +X forward, +Y left, +Z up.
            cm_to_u = 0.3937 * xyz_g * root_scale
            rx = round(_clamp(dz_cm * cm_to_u, -48.0, 48.0), 3)
            ry = round(_clamp(-dx_cm * cm_to_u, -48.0, 48.0), 3)
            rz = round(_clamp(dy_cm * cm_to_u, -36.0, 36.0), 3)
            root_pos = [rx, ry, rz]

    if drive_eyes:
        # Combine eye look blendshapes (left/right average) or explicit eye angles (degrees).
        look_right = 0.5 * (_b("eyeLookInLeft") + _b("eyeLookOutRight"))
        look_left = 0.5 * (_b("eyeLookOutLeft") + _b("eyeLookInRight"))
        look_up = 0.5 * (_b("eyeLookUpLeft") + _b("eyeLookUpRight"))
        look_down = 0.5 * (_b("eyeLookDownLeft") + _b("eyeLookDownRight"))
        eye_yaw = (look_right - look_left) * 40.0 * eg
        eye_pitch = (look_up - look_down) * 30.0 * eg
        if "leftEyeYaw" in he or "rightEyeYaw" in he:
            ey = 0.5 * (float(he.get("leftEyeYaw", 0.0)) + float(he.get("rightEyeYaw", 0.0)))
            eye_yaw = ey * eg
        if "leftEyePitch" in he or "rightEyePitch" in he:
            ep = 0.5 * (float(he.get("leftEyePitch", 0.0)) + float(he.get("rightEyePitch", 0.0)))
            eye_pitch = ep * eg
        face["look_at"] = 0
        face["eye_yaw"] = _det("eye_yaw", eye_yaw)
        face["eye_pitch"] = _det("eye_pitch", eye_pitch)

    if drive_morphs:
        blink = 0.5 * (_b("eyeBlinkLeft") + _b("eyeBlinkRight")) * 100.0 * g
        smile_l = _b("mouthSmileLeft") - _b("mouthFrownLeft")
        smile_r = _b("mouthSmileRight") - _b("mouthFrownRight")
        smile = 0.5 * (smile_l + smile_r) * 100.0 * g
        brows_l = max(_b("browInnerUp"), _b("browOuterUpLeft")) - _b("browDownLeft")
        brows_r = max(_b("browInnerUp"), _b("browOuterUpRight")) - _b("browDownRight")
        brows = 0.5 * (brows_l + brows_r) * 100.0 * g
        jaw = _b("jawOpen") * (1.0 - 0.35 * _b("mouthClose")) * 100.0 * g

        squint_l = _b("eyeSquintLeft") - _b("eyeWideLeft")
        squint_r = _b("eyeSquintRight") - _b("eyeWideRight")
        squint = 0.5 * (squint_l + squint_r) * 100.0 * g
        sneer = max(_b("noseSneerLeft"), _b("noseSneerRight")) * 100.0 * g
        pucker = (max(_b("mouthPucker"), _b("mouthFunnel") * 0.85)
                  - 0.5 * (_b("mouthStretchLeft") + _b("mouthStretchRight"))) * 100.0 * g
        brow_tilt = (_b("browInnerUp") - 0.5 * (_b("browOuterUpLeft") + _b("browOuterUpRight"))) * 100.0 * g
        jaw_side = (_b("jawRight") - _b("jawLeft")) * 100.0 * g
        tongue = _b("tongueOut") * 100.0 * g

        face["blink"] = _det("blink", blink)
        face["smile"] = _det("smile", smile)
        face["brows"] = _det("brows", brows)
        face["jaw"] = _det("jaw", jaw)

        face_expr["squint"] = _det("squint", squint)
        face_expr["sneer"] = _det("sneer", sneer)
        face_expr["pucker"] = _det("pucker", pucker)
        face_expr["brow_tilt"] = _det("brow_tilt", brow_tilt)
        face_expr["jaw_side"] = _det("jaw_side", jaw_side)
        face_expr["tongue"] = _det("tongue", tongue)

        # Asymmetry: the midpoint rides the symmetric sliders above, the half
        # difference rides face_lr (+ left, - right).
        def _half_delta(left: float, right: float) -> float:
            return 0.5 * (left - right) * 100.0 * g

        face_lr["blink_delta"] = _det("blink_delta",
                                      _half_delta(_b("eyeBlinkLeft"), _b("eyeBlinkRight")))
        face_lr["smile_delta"] = _det("smile_delta", _half_delta(smile_l, smile_r))
        face_lr["brows_delta"] = _det("brows_delta", _half_delta(brows_l, brows_r))
        face_lr["squint_delta"] = _det("squint_delta", _half_delta(squint_l, squint_r))
        face_lr["cheek_l"] = _det("cheek_l", _b("cheekSquintLeft") * 100.0 * g)
        face_lr["cheek_r"] = _det("cheek_r", _b("cheekSquintRight") * 100.0 * g)
        face_lr["upper_lip"] = _det("upper_lip", (
            0.5 * (_b("mouthUpperUpLeft") + _b("mouthUpperUpRight"))
            - 0.5 * (_b("mouthPressLeft") + _b("mouthPressRight"))) * 100.0 * g)
        face_lr["lower_lip"] = _det("lower_lip", (
            0.5 * (_b("mouthLowerDownLeft") + _b("mouthLowerDownRight"))
            - _b("mouthShrugLower")) * 100.0 * g)

    result: dict[str, Any] = {
        "controls": controls, "face": face, "face_expr": face_expr, "face_lr": face_lr,
    }
    if root_pos is not None:
        result["root_pos"] = root_pos
    return result


def face_asymmetry(patch: dict | None) -> dict[str, tuple[int, int]]:
    """Per-side ``(left, right)`` percentages of the sided face channels that
    a ``face_lr`` block splits (only the ones that differ)."""
    patch = patch or {}
    face = patch.get("face") or {}
    expr = patch.get("face_expr") or {}
    lr = patch.get("face_lr") or {}
    result: dict[str, tuple[int, int]] = {}
    for label, base, delta in (("Blink", face.get("blink", 0), lr.get("blink_delta", 0)),
                               ("Smile", face.get("smile", 0), lr.get("smile_delta", 0)),
                               ("Brows", face.get("brows", 0), lr.get("brows_delta", 0)),
                               ("Squint", expr.get("squint", 0), lr.get("squint_delta", 0))):
        if delta:
            result[label] = (int(max(-100, min(100, base + delta))),
                             int(max(-100, min(100, base - delta))))
    if lr.get("cheek_l", 0) != lr.get("cheek_r", 0):
        result["Cheek"] = (int(lr.get("cheek_l", 0)), int(lr.get("cheek_r", 0)))
    return result


def _pose_patch_vector(patch: dict[str, Any]) -> tuple[float, ...]:
    """Flatten a ``rig_pose`` face patch to a numeric vector for RDP decimation."""
    controls = patch.get("controls") or {}
    face = patch.get("face") or {}
    expr = patch.get("face_expr") or {}
    lr = patch.get("face_lr") or {}
    rpos = patch.get("root_pos") or (0.0, 0.0, 0.0)
    return (
        float(controls.get("head_yaw", 0.0)),
        float(controls.get("head_pitch", 0.0)),
        float(controls.get("head_roll", 0.0)),
        float(controls.get("spine_bend", 0.0)),
        float(controls.get("spine_lean", 0.0)),
        float(rpos[0]) if len(rpos) >= 3 else 0.0,
        float(rpos[1]) if len(rpos) >= 3 else 0.0,
        float(rpos[2]) if len(rpos) >= 3 else 0.0,
        float(face.get("eye_yaw", 0.0)),
        float(face.get("eye_pitch", 0.0)),
        float(face.get("blink", 0.0)),
        float(face.get("smile", 0.0)),
        float(face.get("brows", 0.0)),
        float(face.get("jaw", 0.0)),
        float(expr.get("squint", 0.0)),
        float(expr.get("sneer", 0.0)),
        float(expr.get("pucker", 0.0)),
        float(expr.get("brow_tilt", 0.0)),
        float(expr.get("jaw_side", 0.0)),
        float(expr.get("tongue", 0.0)),
        *(float(lr.get(name, 0.0)) for name in rig_pose.GROUP_DETAILS["face_lr"]),
    )


def decimate_face_frames(
    samples: list[tuple[float, dict[str, dict[str, float | int]]]],
    *,
    epsilon: float = 3.0,
    min_dt: float = 0.05,
) -> list[tuple[float, dict[str, dict[str, float | int]]]]:
    """Simplify dense 60 Hz face samples into editable Anim keyframes via RDP.

    Uses max-channel deviation against linear interpolation between segment
    endpoints so sharp blinks and phoneme peaks survive while redundant mid-line
    samples drop out cleanly.
    """
    if len(samples) <= 2:
        return list(samples)
    ordered = sorted(samples, key=lambda pair: pair[0])
    vectors = [_pose_patch_vector(patch) for _t, patch in ordered]
    eps = max(0.1, float(epsilon))

    def _rdp(start: int, end: int, keep: list[int]) -> None:
        if end <= start + 1:
            return
        t0, t1 = ordered[start][0], ordered[end][0]
        span = max(1e-6, t1 - t0)
        v0, v1 = vectors[start], vectors[end]
        best_idx = -1
        best_err = -1.0
        for idx in range(start + 1, end):
            u = (ordered[idx][0] - t0) / span
            vi = vectors[idx]
            err = max(abs(vi[c] - (v0[c] + (v1[c] - v0[c]) * u)) for c in range(len(vi)))
            if err > best_err:
                best_err = err
                best_idx = idx
        if best_err > eps and best_idx > start:
            _rdp(start, best_idx, keep)
            keep.append(best_idx)
            _rdp(best_idx, end, keep)

    keep_indices = [0]
    _rdp(0, len(ordered) - 1, keep_indices)
    keep_indices.append(len(ordered) - 1)
    keep_indices.sort()

    # Enforce minimum spacing so keys stay draggable on the Anim timeline and
    # never collapse onto an existing key within anim_timeline.SAME_TIME.
    filtered: list[tuple[float, dict[str, dict[str, float | int]]]] = []
    for idx in keep_indices:
        t_s, patch = ordered[idx]
        if filtered and (t_s - filtered[-1][0]) < max(min_dt, anim_timeline.SAME_TIME * 2.0):
            if idx == keep_indices[-1] and (t_s - filtered[-1][0]) < anim_timeline.SAME_TIME:
                filtered[-1] = (t_s, patch)
            elif idx == keep_indices[-1]:
                filtered.append((t_s, patch))
            continue
        filtered.append((t_s, patch))
    return filtered


# The layers a facial take owns: head rotation, optional upper-body lean, and face detail groups.
FACE_TAKE_GROUPS = ("face", "face_expr", "face_lr")
FACE_ONLY_CONTROLS = ("head_yaw", "head_pitch", "head_roll")
FACE_TAKE_CONTROLS = ("head_yaw", "head_pitch", "head_roll", "spine_bend", "spine_lean")


def _is_face_only_key(key: dict) -> bool:
    """Whether a Pose key holds nothing but facial-take layers (head turn and
    face groups): no body controls, bones, hands, extras, IK or cloth."""
    if key.get("cloth") is not None:
        return False
    for layer, value in (key.get("pose") or {}).items():
        if not value:
            continue
        if layer in FACE_TAKE_GROUPS:
            continue
        if layer == "controls" and set(value) <= set(FACE_ONLY_CONTROLS):
            continue
        return False
    return True


def _sample_face_patch(take: list[tuple[float, dict]], t: float) -> dict:
    """The facial take linearly interpolated at timeline time ``t`` (held at
    either end). ``take`` is sorted ``(time, patch)``."""
    if t <= take[0][0]:
        return take[0][1]
    if t >= take[-1][0]:
        return take[-1][1]
    for (t0, a), (t1, b) in zip(take, take[1:]):
        if t0 <= t <= t1:
            break
    u = (t - t0) / (t1 - t0) if t1 > t0 else 1.0
    result: dict[str, Any] = {}
    for group in (set(a) | set(b)) - {"root_pos"}:
        block_a, block_b = a.get(group) or {}, b.get(group) or {}
        block = {}
        for name in set(block_a) | set(block_b):
            va, vb = float(block_a.get(name, 0.0)), float(block_b.get(name, 0.0))
            value = va + (vb - va) * u
            if group == "controls":
                lo, hi = rig_pose.CONTROL_RANGES[name]
                block[name] = round(_clamp(value, lo, hi), 2)
            elif name == "look_at":
                block[name] = int(block_a.get(name, 0) if u < 0.5 else block_b.get(name, 0))
            else:
                lo, hi = rig_pose.DETAIL_RANGES[name]
                block[name] = int(round(_clamp(value, float(lo), float(hi))))
        result[group] = block
    if "root_pos" in a or "root_pos" in b:
        ra = a.get("root_pos") or [0.0, 0.0, 0.0]
        rb = b.get("root_pos") or [0.0, 0.0, 0.0]
        result["root_pos"] = [
            round(float(ra[i]) + (float(rb[i]) - float(ra[i])) * u, 3) for i in range(3)
        ]
    return result


def _merge_face_patch(pose: dict, patch: dict) -> dict:
    """``pose`` with only the take's head/lean controls, optional root_pos, and face groups replaced."""
    merged = dict(pose or {})
    for group in ("controls", *FACE_TAKE_GROUPS):
        if not patch.get(group):
            continue
        existing = dict(merged.get(group) or {})
        if group == "face_expr":
            # Avoid stacking a static preset on top of live captured morphs.
            existing.pop("preset", None)
            existing.pop("strength", None)
        if group == "controls":
            existing.update({k: v for k, v in patch[group].items() if k in FACE_TAKE_CONTROLS})
        else:
            existing.update(patch[group])
        merged[group] = existing
    if patch.get("root_pos") is not None:
        merged["root_pos"] = list(patch["root_pos"])
    return merged


def record_face_take_to_timeline(
    timeline: dict | None,
    uid: int,
    samples: list[tuple[float, dict[str, dict[str, float | int]]]],
    *,
    base_pose: dict | None = None,
    start_time_s: float = 0.0,
    epsilon: float = 3.0,
    min_dt: float = 0.05,
    easing: str = anim_timeline.DEFAULT_EASING,
    replace_range: bool = True,
) -> tuple[dict, int]:
    """Decimate a recorded facial take and capture Pose keyframes onto ``timeline``.

    With ``replace_range`` the take owns its span: ``uid``'s earlier
    face-only keys inside it are dropped, keys that also pose the body keep
    every body layer and only take the recorded head turn and face (sampled
    at their time), and each new key starts from the body pose the timeline
    evaluates there (else ``base_pose``) so the body never snaps back. One
    returned timeline, so the whole take is a single Undo step.

    Returns ``(updated_timeline, keys_written)``.
    """
    decimated = decimate_face_frames(samples, epsilon=epsilon, min_dt=min_dt)
    if not decimated:
        return anim_timeline.validate(timeline or {}), 0
    t_origin = decimated[0][0]

    def _key_time(sample_t: float) -> float:
        return round(max(0.0, float(start_time_s) + (sample_t - t_origin)), 4) + 0.0

    take: list[tuple[float, dict]] = []
    for sample_t, patch in decimated:
        key_t = _key_time(sample_t)
        if key_t > anim_timeline.DURATION_MAX:
            break
        if take and abs(key_t - take[-1][0]) < anim_timeline.SAME_TIME:
            continue
        take.append((key_t, patch))
    updated = anim_timeline.validate(timeline or {})
    if not take:
        return updated, 0

    if replace_range:
        t_start, t_end = take[0][0], take[-1][0]
        # The dense take (not the decimated keys) for sampling under body keys.
        dense = sorted(((_key_time(t), p) for t, p in samples), key=lambda pair: pair[0])
        lo, hi = t_start - anim_timeline.SAME_TIME, t_end + anim_timeline.SAME_TIME
        kept = []
        for key in updated.get("poses", []):
            if key["uid"] == uid and lo <= key["time_s"] <= hi:
                if _is_face_only_key(key):
                    continue  # a stale facial take over this span
                key = dict(key)
                key["pose"] = rig_pose.validate(
                    _merge_face_patch(key["pose"], _sample_face_patch(dense, key["time_s"])))
            kept.append(key)
        updated = dict(updated)
        updated["poses"] = kept
        updated = anim_timeline.validate(updated)
        body_timeline = updated
        has_cloth = anim_timeline.has_cloth_track(body_timeline, uid)
        for key_t, patch in take:
            evaluated = anim_timeline.evaluate_pose(body_timeline, uid, key_t)
            body = dict(evaluated) if evaluated is not None else dict(base_pose or {})
            at = anim_timeline.key_at(updated, "poses", uid, key_t)
            if at is not None and updated["poses"][at].get("cloth") is not None:
                body["cloth"] = updated["poses"][at]["cloth"]  # keep the body key's cloth
            elif has_cloth:
                cloth_eval = anim_timeline.evaluate_cloth(body_timeline, uid, key_t)
                if cloth_eval is not None:
                    body["cloth"] = cloth_eval
            normalized = rig_pose.validate(_merge_face_patch(body, patch))
            updated, _idx = anim_timeline.capture_pose(updated, uid, key_t, normalized,
                                                       easing=easing)
        return updated, len(take)

    for key_t, patch in take:
        normalized = rig_pose.validate(_merge_face_patch(dict(base_pose or {}), patch))
        updated, _idx = anim_timeline.capture_pose(updated, uid, key_t, normalized, easing=easing)
    return updated, len(take)


@dataclass
class FaceCaptureConfig:
    host: str = DEFAULT_OSC_HOST
    port: int = DEFAULT_OSC_PORT
    smoothing_min_cutoff: float = 1.6
    smoothing_beta: float = 0.15
    gain: float = 1.0
    head_gain: float = 1.0
    eye_gain: float = 1.0
    head_xyz_gain: float = 1.0
    deadzone: float = 0.02
    drive_head: bool = True
    drive_head_xyz: bool = True
    head_xyz_mode: str = "lean"
    drive_eyes: bool = True
    drive_morphs: bool = True
    mirror: bool = True


@dataclass
class FaceCaptureStats:
    packets_received: int = 0
    packets_dropped: int = 0
    last_sender: str = ""
    last_protocol: str = ""
    last_drop_preview: str = ""
    last_packet_time: float = 0.0
    fps: float = 0.0
    calibrated: bool = False


class LiveLinkFaceReceiver:
    """Threaded pure-UDP OSC receiver for Apple Live Link Face (iPhone TrueDepth)."""

    def __init__(
        self,
        config: FaceCaptureConfig | None = None,
        *,
        on_frame: Callable[[dict, dict, float], None] | None = None,
    ):
        self.config = config or FaceCaptureConfig()
        self._on_frame = on_frame
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._sock: socket.socket | None = None
        self._thread: threading.Thread | None = None
        self._filters: dict[str, OneEuroFilter] = {}
        self._neutral_blendshapes: dict[str, float] = {}
        self._neutral_head_eyes: dict[str, float] = {}
        self._raw_blendshapes: dict[str, float] = {}
        self._raw_head_eyes: dict[str, float] = {}
        self._smoothed_blendshapes: dict[str, float] = {}
        self._smoothed_head_eyes: dict[str, float] = {}
        self._latest_pose: dict[str, dict[str, float | int]] = {}
        self._latest_facs24: dict[str, tuple[float, float] | float] = {}
        self._stats = FaceCaptureStats()
        self._recording = False
        self._recorded_samples: list[tuple[float, dict[str, dict[str, float | int]]]] = []
        self._fps_times: deque[float] = deque()

    @property
    def bound_port(self) -> int:
        sock = self._sock
        if sock is None:
            return self.config.port
        return int(sock.getsockname()[1])

    def start(self) -> int:
        """Bind the UDP socket and start the background receiver thread. Returns bound port."""
        if self._thread is not None and self._thread.is_alive():
            return self.bound_port
        self._stop.clear()
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        else:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.settimeout(0.15)
        sock.bind((self.config.host, int(self.config.port)))
        self._sock = sock
        self._thread = threading.Thread(target=self._run, name="dolly-livelink-osc", daemon=True)
        self._thread.start()
        _ACTIVE_RECEIVERS.add(self)
        return self.bound_port

    def stop(self) -> None:
        self._stop.set()
        _ACTIVE_RECEIVERS.discard(self)
        sock = self._sock
        self._sock = None
        if sock is not None:
            try:
                sock.close()
            except OSError:
                pass
        thread = self._thread
        self._thread = None
        if thread is not None and thread.is_alive():
            thread.join(timeout=1.0)

    def calibrate_neutral(self) -> None:
        """Capture the current resting expression & head tilt as the zero baseline."""
        with self._lock:
            self._neutral_blendshapes = dict(self._raw_blendshapes)
            self._neutral_head_eyes = dict(self._raw_head_eyes)
            self._smoothed_blendshapes.clear()
            self._smoothed_head_eyes.clear()
            self._filters.clear()
            self._stats.calibrated = True

    def clear_calibration(self) -> None:
        with self._lock:
            self._neutral_blendshapes.clear()
            self._neutral_head_eyes.clear()
            self._smoothed_blendshapes.clear()
            self._smoothed_head_eyes.clear()
            self._filters.clear()
            self._stats.calibrated = False

    def start_recording(self) -> None:
        with self._lock:
            self._recorded_samples = []
            self._recording = True

    def stop_recording(self) -> list[tuple[float, dict[str, dict[str, float | int]]]]:
        with self._lock:
            self._recording = False
            samples = list(self._recorded_samples)
            self._recorded_samples = []
            return samples

    def head_xyz_cm(self) -> tuple[float, float, float]:
        """Calibrated, smoothed 3D head delta (x, y, z) in centimeters."""
        with self._lock:
            return (
                float(self._smoothed_head_eyes.get("headX", 0.0)),
                float(self._smoothed_head_eyes.get("headY", 0.0)),
                float(self._smoothed_head_eyes.get("headZ", 0.0)),
            )

    def snapshot(self) -> tuple[dict, dict, FaceCaptureStats]:
        with self._lock:
            return (
                dict(self._latest_pose),
                dict(self._latest_facs24),
                FaceCaptureStats(**self._stats.__dict__),
            )

    def process_datagram(self, data: bytes, sender: str = "", now: float | None = None) -> bool:
        """Decode and process one UDP datagram (Unreal Live Link binary or OSC 1.0)."""
        ts = time.monotonic() if now is None else float(now)
        try:
            raw_bs, raw_he, proto = decode_face_datagram(data)
        except ValueError:
            with self._lock:
                self._stats.packets_dropped += 1
                self._stats.last_sender = sender or self._stats.last_sender
                self._stats.last_drop_preview = data[:12].hex(" ")
            return False
        if not raw_bs and not raw_he:
            return False

        cb = self._on_frame
        with self._lock:
            self._raw_blendshapes.update(raw_bs)
            self._raw_head_eyes.update(raw_he)
            # Filter only channels updated in this datagram so unbundled per-channel
            # streams do not distort One-Euro derivatives on untouched channels.
            for name, val in raw_bs.items():
                zeroed = _clamp01(val - self._neutral_blendshapes.get(name, 0.0))
                flt = self._filters.get(name)
                if flt is None:
                    flt = OneEuroFilter(self.config.smoothing_min_cutoff, self.config.smoothing_beta)
                    self._filters[name] = flt
                self._smoothed_blendshapes[name] = _clamp01(flt.filter(zeroed, ts))
            for name, val in raw_he.items():
                if name in ARKIT_HEAD_TRANSLATION and name not in self._neutral_head_eyes:
                    # Auto-anchor 3D head XYZ origin on the first sample so resting position starts at 0.
                    self._neutral_head_eyes[name] = val
                zeroed = val - self._neutral_head_eyes.get(name, 0.0)
                flt = self._filters.get(name)
                if flt is None:
                    flt = OneEuroFilter(self.config.smoothing_min_cutoff, self.config.smoothing_beta)
                    self._filters[name] = flt
                self._smoothed_head_eyes[name] = flt.filter(zeroed, ts)

            pose = arkit_to_rig_pose(
                self._smoothed_blendshapes,
                self._smoothed_head_eyes,
                gain=self.config.gain,
                head_gain=self.config.head_gain,
                eye_gain=self.config.eye_gain,
                head_xyz_gain=self.config.head_xyz_gain,
                drive_head=self.config.drive_head,
                drive_head_xyz=self.config.drive_head_xyz,
                head_xyz_mode=self.config.head_xyz_mode,
                drive_eyes=self.config.drive_eyes,
                drive_morphs=self.config.drive_morphs,
                deadzone=self.config.deadzone,
            )
            facs24 = arkit_to_facs24(self._smoothed_blendshapes)
            self._latest_pose = pose
            self._latest_facs24 = facs24
            self._stats.packets_received += 1
            self._stats.last_sender = sender
            self._stats.last_protocol = proto
            self._stats.last_packet_time = ts
            self._fps_times.append(ts)
            cutoff = ts - 1.0
            while self._fps_times and self._fps_times[0] < cutoff:
                self._fps_times.popleft()
            self._stats.fps = float(len(self._fps_times))
            if self._recording and len(self._recorded_samples) < MAX_RECORDED_SAMPLES:
                self._recorded_samples.append((ts, pose))

        if cb is not None:
            try:
                cb(pose, facs24, ts)
            except Exception:
                LOG.debug("LiveLinkFaceReceiver frame callback failed", exc_info=True)
        return True

    def _run(self) -> None:
        while not self._stop.is_set():
            sock = self._sock
            if sock is None:
                return
            try:
                data, addr = sock.recvfrom(MAX_DATAGRAM_BYTES)
            except socket.timeout:
                continue
            except OSError:
                return
            sender = f"{addr[0]}:{addr[1]}" if addr else ""
            self.process_datagram(data, sender=sender)


def _format_live_line(pose: dict, stats: FaceCaptureStats) -> str:
    face = pose.get("face") or {}
    expr = pose.get("face_expr") or {}
    ctrl = pose.get("controls") or {}
    return (
        f"[{stats.fps:4.1f} Hz | {stats.last_sender or 'waiting'}] "
        f"jaw={face.get('jaw', 0):3d} smile={face.get('smile', 0):+4d} "
        f"blink={face.get('blink', 0):3d} brows={face.get('brows', 0):+4d} "
        f"squint={expr.get('squint', 0):+4d} pucker={expr.get('pucker', 0):+4d} "
        f"head=({ctrl.get('head_yaw', 0.0):+5.1f}, {ctrl.get('head_pitch', 0.0):+5.1f})"
    )


def _run_self_test() -> int:
    receiver = LiveLinkFaceReceiver(FaceCaptureConfig(host="127.0.0.1", port=0))
    port = receiver.start()
    try:
        sender = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            vec = [0.0] * 61
            vec[ARKIT_52.index("jawOpen")] = 0.72
            vec[ARKIT_52.index("mouthSmileLeft")] = 0.65
            vec[ARKIT_52.index("mouthSmileRight")] = 0.65
            vec[ARKIT_52.index("eyeBlinkLeft")] = 0.40
            vec[ARKIT_52.index("eyeBlinkRight")] = 0.40
            vec[52] = 0.25  # headYaw rad (~14.3 deg)
            vec[53] = -0.15  # headPitch rad (~-8.6 deg)
            pkt = encode_osc_message("/LiveLink", *vec)
            for _ in range(5):
                sender.sendto(pkt, ("127.0.0.1", port))
                time.sleep(0.02)
        finally:
            sender.close()
        time.sleep(0.08)
        pose, _facs, stats = receiver.snapshot()
        print("Self-test OK:", _format_live_line(pose, stats))
        return 0 if stats.packets_received >= 1 else 1
    finally:
        receiver.stop()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Deadlock Dolly Live Link Face OSC monitor")
    parser.add_argument("--host", default=DEFAULT_OSC_HOST, help="Bind host (default 0.0.0.0)")
    parser.add_argument("--port", type=int, default=DEFAULT_OSC_PORT, help="UDP port (default 11111)")
    parser.add_argument("--self-test", action="store_true", help="Send synthetic loopback packets and exit")
    args = parser.parse_args(argv)
    if args.self_test:
        return _run_self_test()
    receiver = LiveLinkFaceReceiver(FaceCaptureConfig(host=args.host, port=args.port))
    port = receiver.start()
    print(f"Listening for Unreal Live Link Face OSC on UDP {args.host}:{port} (Ctrl+C to stop)...")
    try:
        while True:
            time.sleep(0.1)
            pose, _facs, stats = receiver.snapshot()
            if stats.packets_received:
                print("\r" + _format_live_line(pose, stats), end="", flush=True)
    except KeyboardInterrupt:
        print()
    finally:
        receiver.stop()
    return 0


__all__ = [
    "ARKIT_52", "ARKIT_HEAD_AND_EYES", "DEFAULT_OSC_HOST", "DEFAULT_OSC_PORT",
    "FACS_24", "FaceCaptureConfig", "FaceCaptureStats", "LiveLinkFaceReceiver",
    "OneEuroFilter", "arkit_to_facs24", "arkit_to_rig_pose",
    "decimate_face_frames", "decode_face_datagram",
    "decode_livelink_binary_packet", "decode_osc_packet",
    "encode_livelink_binary_packet", "encode_osc_message",
    "local_lan_ipv4_addresses", "parse_livelink_osc_messages",
    "record_face_take_to_timeline", "shutdown_all_receivers",
]

if __name__ == "__main__":
    raise SystemExit(main())
