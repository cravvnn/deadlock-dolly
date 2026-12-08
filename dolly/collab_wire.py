"""Stage Collab presence block (DLYPER01) and the collab_command room-code codec.

The desktop publishes one seqlocked DLYPER01 block in the appended 4 KiB
Stage Collab page (``object_wire.SCENE_COLLAB_OFFSET``) so the in-game panel
can draw the room, its peers' cameras, selections and soft-locks. It mirrors
``native/include/dolly_collab_wire.hpp`` byte for byte:

* header ``<8s10I16s96s`` (160 bytes): magic, sequence, abi, state
  (``STATE_*``), mode (0 Relay, 1 LAN), local peer id, local role (0 Viewer,
  1 Editor, 2 Host), default role (0 Viewer, 1 Editor), flags
  (``FLAG_FOLLOW_ACTIVE`` 1 | ``FLAG_HAS_PASSCODE`` 2 | ``FLAG_HAS_WARNING`` 4 |
  ``FLAG_MIRROR_TIMELINE`` 8), follow peer id, peer count, room code[16],
  notice[96];
* eight peer rows ``<7I7d32s48s4fI`` (184 bytes each, ABI 2): peer id, role,
  flags (``PEER_*``), colour RGBA, selected uid, dragging uid, follow peer id,
  camera x, y, z, pitch, yaw, roll, fov, name[32], activity[48], then the
  peer's live Anim playback: playhead_s, duration_s (finite, 0..86400),
  two reserved floats (0) and timeline flags (``PEER_TL_*``).

Strings are UTF-8, truncated on a character boundary and always
NUL-terminated. ``pack_collab_state`` writes sequence 0; the bridge's seqlock
(``NativeBridge.publish_collab_state``) owns the live sequence word.
"""
from __future__ import annotations

import math
import struct
from typing import Any, Iterable, Mapping

COLLAB_MAGIC = b"DLYPER01"
COLLAB_ABI = 2
COLLAB_MAX_PEERS = 8
COLLAB_HEADER_STRUCT = struct.Struct("<8s10I16s96s")
COLLAB_PEER_STRUCT = struct.Struct("<7I7d32s48s4fI")
COLLAB_BLOCK_BYTES = COLLAB_HEADER_STRUCT.size + COLLAB_MAX_PEERS * COLLAB_PEER_STRUCT.size
assert COLLAB_HEADER_STRUCT.size == 160 and COLLAB_PEER_STRUCT.size == 184 and COLLAB_BLOCK_BYTES == 1632

STATE_DISCONNECTED, STATE_CONNECTING, STATE_CONNECTED, STATE_ERROR = 0, 1, 2, 3
STATES = ("disconnected", "connecting", "connected", "error")
MODE_RELAY, MODE_LAN = 0, 1
MODES = ("relay", "lan")
ROLE_VIEWER, ROLE_EDITOR, ROLE_HOST = 0, 1, 2
ROLE_NAMES = ("viewer", "editor", "host")

# Bits 0..2 keep their ABI 1 meaning (native/include/dolly_collab_wire.hpp).
FLAG_FOLLOW_ACTIVE = 1 << 0
FLAG_HAS_PASSCODE = 1 << 1
FLAG_HAS_WARNING = 1 << 2
FLAG_MIRROR_TIMELINE = 1 << 3   # actively mirroring the followed peer's timeline right now
FLAG_MIRROR_PREF = 1 << 4       # user's "Mirror followed peer's timeline" setting preference
HEADER_FLAGS = (FLAG_HAS_WARNING | FLAG_FOLLOW_ACTIVE | FLAG_HAS_PASSCODE
                | FLAG_MIRROR_TIMELINE | FLAG_MIRROR_PREF)

PEER_CAMERA_VALID = 1
PEER_DRAGGING = 2
PEER_IS_SELF = 4
PEER_FOLLOWING_ME = 8

PEER_TL_PLAYING = 1 << 0
PEER_TL_LOOP = 1 << 1
PEER_TL_HAS_TIMELINE = 1 << 2
PEER_TL_CLEAN_VIEW = 1 << 3
PEER_TL_FLAGS = PEER_TL_PLAYING | PEER_TL_LOOP | PEER_TL_HAS_TIMELINE | PEER_TL_CLEAN_VIEW
TIMELINE_SECONDS_MAX = 86400.0

ROOM_CODE_BYTES = 16
NOTICE_BYTES = 96
NAME_BYTES = 32
ACTIVITY_BYTES = 48
# collab_command join_room: four 48-bit little-endian chunks of ASCII in
# pose[1..4] (pose[5..6] stay 0), so a LAN "192.168.100.200:47830" fits.
COLLAB_CODE_CHUNKS = 4
COLLAB_CODE_CHUNK_BYTES = 6
COLLAB_CODE_MAX_BYTES = COLLAB_CODE_CHUNKS * COLLAB_CODE_CHUNK_BYTES   # 24
ROOM_CODE_CHUNKS = COLLAB_CODE_CHUNKS
ROOM_CODE_CHUNK_BYTES = COLLAB_CODE_CHUNK_BYTES
ROOM_CODE_MAX_CHARS = COLLAB_CODE_MAX_BYTES
_U32 = 0xFFFFFFFF


def role_code(role: Any) -> int:
    """``"host"`` / ``"editor"`` / ``"viewer"`` (or 0..2) -> the wire role."""
    if isinstance(role, int) and not isinstance(role, bool) and 0 <= role <= ROLE_HOST:
        return role
    try:
        return ROLE_NAMES.index(str(role).lower())
    except ValueError:
        return ROLE_VIEWER


def role_name(code: int) -> str:
    return ROLE_NAMES[code] if 0 <= code < len(ROLE_NAMES) else "viewer"


def _text(value: Any, size: int) -> bytes:
    """UTF-8, cut on a character boundary so ``size`` bytes keep a NUL."""
    data = str(value or "").replace("\0", "").encode("utf-8")
    limit = size - 1
    if len(data) > limit:
        data = data[:limit]
        while data and (data[-1] & 0xC0) == 0x80:
            data = data[:-1]
        if data and data[-1] & 0x80:   # a dangling lead byte
            data = data[:-1]
    return data


def _string(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")


def _u32(value: Any) -> int:
    try:
        number = int(value or 0)
    except (TypeError, ValueError):
        return 0
    return number & _U32 if number >= 0 else 0


def _finite(value: Any, default: float = 0.0) -> float:
    try:
        number = float(value)
    except (TypeError, ValueError):
        return default
    return number if math.isfinite(number) else default


def _seconds(value: Any) -> float:
    """A playhead / duration for the wire: finite, clamped to 0..86400 (0 when invalid).

    Rounded to float32 so a packed block reads back exactly.
    """
    number = _finite(value)
    number = min(max(number, 0.0), TIMELINE_SECONDS_MAX)
    return struct.unpack("<f", struct.pack("<f", number))[0]


def _rgba(color: Any) -> int:
    """A peer colour -> ``0xRRGGBBAA``.

    Integers are always ``0xRRGGBBAA`` (what ``collab_protocol`` assigns), so
    ``0x00C8FFFF`` stays as it is; only a 6-digit ``#RRGGBB`` string gains a
    full alpha byte (an 8-digit ``#RRGGBBAA`` string is taken as written).
    """
    if isinstance(color, str):
        text = color.strip().lstrip("#")
        try:
            value = int(text, 16)
        except ValueError:
            return 0
        if len(text) == 6:
            return ((value & 0xFFFFFF) << 8) | 0xFF
        return value & _U32 if len(text) == 8 else 0
    return _u32(color)


def pack_collab_state(*, sequence: int = 0, state: int = STATE_DISCONNECTED, mode: int = MODE_RELAY,
                      local_peer_id: int = 0, local_role: Any = ROLE_VIEWER,
                      default_role: Any = ROLE_EDITOR, flags: int = 0, follow_peer_id: int = 0,
                      room_code: str = "", notice: str = "",
                      peers: Iterable[Mapping] = ()) -> bytes:
    """The 1632-byte DLYPER01 block.

    Each peer is a mapping with ``peer_id``, ``role``, ``flags``, ``color``
    (an ``0xRRGGBBAA`` int or a ``#RRGGBB`` string), ``selected_uid``, ``dragging_uid``,
    ``follow_peer_id``, ``pose`` (``[x, y, z, pitch, yaw, roll, fov]`` or
    None), ``name``, ``activity`` and optionally ``playhead_s``, ``duration_s`` and
    ``timeline_flags`` (``PEER_TL_*``). Rows past ``COLLAB_MAX_PEERS`` are dropped.
    """
    if state not in range(len(STATES)):
        raise ValueError("Stage Collab state must be 0..3")
    if mode not in (MODE_RELAY, MODE_LAN):
        raise ValueError("Stage Collab mode must be 0 (Relay) or 1 (LAN)")
    rows = list(peers)[:COLLAB_MAX_PEERS]
    header = COLLAB_HEADER_STRUCT.pack(
        COLLAB_MAGIC, _u32(sequence), COLLAB_ABI, state, mode, _u32(local_peer_id),
        role_code(local_role), min(role_code(default_role), ROLE_EDITOR), _u32(flags) & HEADER_FLAGS,
        _u32(follow_peer_id), len(rows), _text(room_code, ROOM_CODE_BYTES), _text(notice, NOTICE_BYTES))
    body = bytearray()
    for peer in rows:
        pose = peer.get("pose")
        flags_value = _u32(peer.get("flags")) & 0xF
        if isinstance(pose, (list, tuple)) and len(pose) >= 7:
            values = [_finite(pose[i]) for i in range(7)]
            flags_value |= PEER_CAMERA_VALID
        else:
            values = [0.0] * 6 + [90.0]
            flags_value &= ~PEER_CAMERA_VALID
        if _u32(peer.get("dragging_uid")):
            flags_value |= PEER_DRAGGING
        body += COLLAB_PEER_STRUCT.pack(
            _u32(peer.get("peer_id")), role_code(peer.get("role")), flags_value,
            _rgba(peer.get("color")), _u32(peer.get("selected_uid")), _u32(peer.get("dragging_uid")),
            _u32(peer.get("follow_peer_id")), *values,
            _text(peer.get("name"), NAME_BYTES), _text(peer.get("activity"), ACTIVITY_BYTES),
            _seconds(peer.get("playhead_s")), _seconds(peer.get("duration_s")), 0.0, 0.0,
            _u32(peer.get("timeline_flags")) & PEER_TL_FLAGS)
    body += b"\0" * (COLLAB_PEER_STRUCT.size * (COLLAB_MAX_PEERS - len(rows)))
    return header + bytes(body)


def disconnected_state(notice: str = "") -> bytes:
    return pack_collab_state(state=STATE_DISCONNECTED, notice=notice)


def unpack_collab_state(buf: bytes) -> dict:
    """A DLYPER01 block -> dict (tests and diagnostics). Raises ValueError."""
    data = bytes(buf)
    if len(data) < COLLAB_BLOCK_BYTES:
        raise ValueError("Stage Collab block is truncated")
    (magic, sequence, abi, state, mode, local_peer_id, local_role, default_role, flags,
     follow_peer_id, peer_count, room_code, notice) = COLLAB_HEADER_STRUCT.unpack_from(data)
    if magic != COLLAB_MAGIC or abi != COLLAB_ABI:
        raise ValueError("Not a DLYPER01 Stage Collab block")
    if sequence & 1:
        raise ValueError("Stage Collab block is being written")
    if (state >= len(STATES) or mode > MODE_LAN or local_role > ROLE_HOST or default_role > ROLE_EDITOR
            or flags & ~HEADER_FLAGS or peer_count > COLLAB_MAX_PEERS):
        raise ValueError("Stage Collab block holds an invalid field")
    peers = []
    for index in range(peer_count):
        fields = COLLAB_PEER_STRUCT.unpack_from(data, COLLAB_HEADER_STRUCT.size + index * COLLAB_PEER_STRUCT.size)
        pose = list(fields[7:14])
        if not all(math.isfinite(v) for v in pose):
            raise ValueError("Stage Collab peer camera is not finite")
        playhead, duration, timeline_flags = fields[16], fields[17], fields[20]
        if not all(math.isfinite(v) and 0.0 <= v <= TIMELINE_SECONDS_MAX for v in (playhead, duration)):
            raise ValueError("Stage Collab peer playback is out of range")
        if timeline_flags & ~PEER_TL_FLAGS:
            raise ValueError("Stage Collab peer timeline flags are invalid")
        peers.append({
            "peer_id": fields[0], "role": fields[1], "role_name": role_name(fields[1]), "flags": fields[2],
            "color_rgba": fields[3], "selected_uid": fields[4], "dragging_uid": fields[5],
            "follow_peer_id": fields[6], "pose": pose, "camera_valid": bool(fields[2] & PEER_CAMERA_VALID),
            "dragging": bool(fields[2] & PEER_DRAGGING), "is_self": bool(fields[2] & PEER_IS_SELF),
            "following_me": bool(fields[2] & PEER_FOLLOWING_ME),
            "name": _string(fields[14]), "activity": _string(fields[15]),
            "playhead_s": playhead, "duration_s": duration, "timeline_flags": timeline_flags,
            "playing": bool(timeline_flags & PEER_TL_PLAYING), "loop": bool(timeline_flags & PEER_TL_LOOP),
            "has_timeline": bool(timeline_flags & PEER_TL_HAS_TIMELINE),
            "clean_view": bool(timeline_flags & PEER_TL_CLEAN_VIEW),
        })
    return {"sequence": sequence, "abi": abi, "state": state, "state_name": STATES[state], "mode": mode,
            "local_peer_id": local_peer_id, "local_role": local_role, "default_role": default_role,
            "flags": flags, "follow_active": bool(flags & FLAG_FOLLOW_ACTIVE),
            "has_passcode": bool(flags & FLAG_HAS_PASSCODE), "has_warning": bool(flags & FLAG_HAS_WARNING),
            "mirror_timeline": bool(flags & FLAG_MIRROR_TIMELINE),
            "mirror_pref": bool(flags & FLAG_MIRROR_PREF),
            "follow_peer_id": follow_peer_id, "peer_count": peer_count,
            "room_code": _string(room_code), "notice": _string(notice), "peers": peers}


# collab_command join_room code chunks ----------------------------------------------

def encode_room_code_chunks(code: str) -> tuple[float, float, float, float]:
    """Up to 24 ASCII bytes -> four little-endian 48-bit integers as doubles.

    The same chunk encoding the SceneAnimAudio marker rename uses: byte ``i``
    of a chunk is bits ``8*i .. 8*i+7``; unused bytes are zero (NUL padding).
    The four chunks travel in ``pose[1..4]``.
    """
    if not isinstance(code, str) or not code.isascii():
        raise ValueError("A room code must be ASCII text")
    raw = code.encode("ascii")
    if len(raw) > COLLAB_CODE_MAX_BYTES or b"\0" in raw:
        raise ValueError(f"A room code holds at most {COLLAB_CODE_MAX_BYTES} characters")
    raw = raw.ljust(COLLAB_CODE_MAX_BYTES, b"\0")
    a, b, c, d = (float(int.from_bytes(raw[start:start + COLLAB_CODE_CHUNK_BYTES], "little"))
                  for start in range(0, COLLAB_CODE_MAX_BYTES, COLLAB_CODE_CHUNK_BYTES))
    return a, b, c, d


def decode_room_code_chunks(*chunks: Any) -> str:
    """Three or four 48-bit chunks -> the ASCII room code (stops at the first NUL).

    Takes the chunks as arguments or as one sequence (``decode(pose[1:5])``).
    """
    if len(chunks) == 1 and isinstance(chunks[0], (list, tuple)):
        chunks = tuple(chunks[0])
    if not 1 <= len(chunks) <= COLLAB_CODE_CHUNKS:
        raise ValueError("The room code payload is invalid")
    raw = bytearray()
    for word in chunks:
        if (isinstance(word, bool) or not isinstance(word, (int, float)) or not math.isfinite(word)
                or word < 0 or word >= float(1 << 48) or word != int(word)):
            raise ValueError("The room code payload is invalid")
        raw += int(word).to_bytes(COLLAB_CODE_CHUNK_BYTES, "little")
    text = bytes(raw).split(b"\0", 1)[0]
    if not text.isascii():
        raise ValueError("The room code payload is not ASCII")
    return text.decode("ascii").strip()


__all__ = [
    "COLLAB_MAGIC", "COLLAB_ABI", "COLLAB_MAX_PEERS", "COLLAB_HEADER_STRUCT", "COLLAB_PEER_STRUCT",
    "COLLAB_BLOCK_BYTES", "pack_collab_state", "unpack_collab_state", "disconnected_state",
    "encode_room_code_chunks", "decode_room_code_chunks", "role_code", "role_name",
    "COLLAB_CODE_CHUNKS", "COLLAB_CODE_MAX_BYTES", "FLAG_HAS_WARNING", "FLAG_FOLLOW_ACTIVE",
    "FLAG_HAS_PASSCODE", "FLAG_MIRROR_TIMELINE", "PEER_TL_PLAYING", "PEER_TL_LOOP", "PEER_TL_HAS_TIMELINE",
]
