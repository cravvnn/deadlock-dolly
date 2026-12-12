"""Stage Mode collab protocol v1, shared by the LAN host, the client and the relay.

Every message is one compact JSON object in one WebSocket text message, with
its type in ``"t"``. The Cloudflare relay (relay/src/protocol.ts, room.ts) and
``collab_ws.CollabLanServer`` speak the same protocol; this module holds the
constants and wire helpers the Python side relies on.

Client -> room
    hello          {"t","v","name","passcode"?,"create"?,"map"?,"default_role"?,"want_role"?}
    op             {"t","ops":[op...]}
    snapshot_push  {"t","state","replace"?}
    presence       {"t","pose"?,"selected_uid"?,"dragging_uid"?,"follow_peer_id"?,"activity"?,
                    "playhead_s"?,"duration_s"?,"playing"?,"loop"?,"name"?}
    lock           {"t","action":"acquire"|"release","uid"}
    role           {"t","target_peer_id","role":"editor"|"viewer"}      host only
    workshop       {"t","default_role","apply_to_existing"?}             host only
    kick           {"t","target_peer_id","reason"?}                      host only
    summon         {"t","pose"}                                          host only
    ping           {"t","ts"}  (or the bare text "ping")

Room -> client
    welcome  {"t","v","room","peer_id","role","color","map","default_role","peers","locks","state"}
    op       {"t","from","ops"}            ops from another peer that won on the room
    snapshot {"t","state"}                 merge into the replica
    presence {"t","from","pose","selected_uid","dragging_uid","follow_peer_id","activity",
              "playhead_s"?,"duration_s"?,"playing"?,"loop"?}   (a changed "name" re-sends peers)
    locks    {"t","locks":{uid:{"peer_id","name","color","expires_at"}}}
    peers    {"t","default_role","peers":[{"peer_id","name","role","color","selected_uid",
                                          "dragging_uid","follow_peer_id","activity"}]}
    summon   {"t","from","name","pose"}
    kicked   {"t","reason"}
    pong     {"t","ts"}  (or the bare text "pong"); ts is echoed verbatim
    err      {"t","code","msg", ...}

An op is ``{"key","hlc":[ts_ms,counter,peer_id],"value","deleted"}``; a state is
``{key: {"hlc","value","deleted"}}``. Peer ids and object uids are positive
integers. The room handles each socket's messages in order and answers a
JSON ping in that order too, so a client that follows a request with a ping
knows every ``err`` before the matching ``pong`` belongs to that request.
"""
from __future__ import annotations

import hashlib
import hmac
import json
import os
import re
import secrets
from typing import Any, Iterable, Mapping

PROTOCOL_VERSION = 1

# Room codes: six characters from an alphabet without 0/O, 1/I lookalikes.
ROOM_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
ROOM_CODE_LENGTH = 6
ROOM_CODE_PREFIX = "DOLLY-"

ROLE_HOST = "host"
ROLE_EDITOR = "editor"
ROLE_VIEWER = "viewer"
ROLES = (ROLE_HOST, ROLE_EDITOR, ROLE_VIEWER)
WRITE_ROLES = frozenset({ROLE_HOST, ROLE_EDITOR})
ASSIGNABLE_ROLES = frozenset({ROLE_EDITOR, ROLE_VIEWER})

MAX_FRAME_BYTES = 256 * 1024
MAX_PEERS = 8
MAX_SOCKETS = MAX_PEERS + 4      # sockets per room, joined or still saying hello
MAX_STATE_KEYS = 4096
MAX_KEY_CHARS = 256
MAX_NAME_CHARS = 32
MAX_ACTIVITY_CHARS = 64
MAX_REASON_CHARS = 200
MAX_MAP_CHARS = 64
MAX_PASSCODE_CHARS = 128
MAX_SAFE_INT = 2 ** 53 - 1
MAX_LOCKS_PER_PEER = 32          # active soft-locks one peer may hold at once
# Total encoded size of a room's state (every key and entry, tombstones too).
MAX_STATE_BYTES = 12 * 1024 * 1024
# Encoded size of one presence or summon pose.
MAX_POSE_BYTES = 1024
# Per-socket token bucket for JSON messages: burst capacity, steady refill rate,
# and how many messages in a row may be dropped before the socket is closed.
RATE_BUCKET_CAPACITY = 240
RATE_REFILL_PER_SEC = 120.0
RATE_MAX_DROPPED = 2000
LOCK_TTL_S = 15.0
LOCK_TTL_MS = int(LOCK_TTL_S * 1000)
IDLE_CLEANUP_S = 30 * 60.0       # an empty room keeps its state this long
# Budget for one message's encoded state or ops, below the frame cap so the
# envelope always fits.
STATE_CHUNK_BYTES = 192 * 1024
# Ops stamped further ahead of the room's clock than this are refused (LAN
# host), so one peer with a wrong clock cannot win every future edit.
MAX_CLOCK_SKEW_MS = 5 * 60 * 1000
# Presence is coalesced to at most this rate per peer (LAN host).
PRESENCE_MIN_INTERVAL_S = 1.0 / 30.0
PING_INTERVAL_S = 20.0

DEFAULT_LAN_PORT = 47830
DEFAULT_RELAY_URL = "wss://dolly-collab-relay.dolly-collab-relay.workers.dev"
RELAY_URL_ENV = "DOLLY_COLLAB_RELAY_URL"

# One color per peer slot, RGBA uint32 (0xRRGGBBAA), in the desktop theme's
# muted pastel family: mint accent, curve rose/sky/sage, gold, then the rest.
PEER_COLORS = (
    0x8BC1B8FF,  # mint
    0xD8AAA0FF,  # rose
    0x96B9D6FF,  # sky
    0xD7C27FFF,  # gold
    0xB9A6D9FF,  # lavender
    0xA9C3A4FF,  # sage
    0xE0A07AFF,  # apricot
    0xCF8CB4FF,  # orchid
)

# Message types.
T_HELLO = "hello"
T_WELCOME = "welcome"
T_OP = "op"
T_SNAPSHOT_PUSH = "snapshot_push"
T_SNAPSHOT = "snapshot"
T_PRESENCE = "presence"
T_LOCK = "lock"
T_LOCKS = "locks"
T_ROLE = "role"
T_WORKSHOP = "workshop"
T_KICK = "kick"
T_KICKED = "kicked"
T_SUMMON = "summon"
T_PEERS = "peers"
T_PING = "ping"
T_PONG = "pong"
T_ERR = "err"
HOST_ONLY_TYPES = frozenset({T_ROLE, T_WORKSHOP, T_KICK, T_SUMMON})

# Error codes (the relay's ErrorCode union).
E_BAD_REQUEST = "bad_request"
E_BAD_FRAME = "bad_frame"
E_NOT_JOINED = "not_joined"
E_ALREADY_JOINED = "already_joined"
E_ROOM_EXISTS = "room_exists"
E_NO_ROOM = "no_room"
E_BAD_PASSCODE = "bad_passcode"
E_ROOM_FULL = "room_full"
E_READ_ONLY = "read_only"
E_NOT_HOST = "not_host"
E_LOCKED = "locked"
E_NO_PEER = "no_peer"
E_BAD_ROLE = "bad_role"
E_STATE_FULL = "state_full"
E_TOO_LARGE = "too_large"
E_RATE_LIMITED = "rate_limited"
E_BAD_VERSION = "bad_version"

# Close codes (4000-4999 are application codes in RFC 6455).
CLOSE_NORMAL = 1000
CLOSE_GOING_AWAY = 1001
CLOSE_PROTOCOL_ERROR = 1002
CLOSE_INVALID_DATA = 1007
CLOSE_POLICY = 1008
CLOSE_TOO_BIG = 1009
CLOSE_BAD_REQUEST = 4000
CLOSE_BAD_PASSCODE = 4001
CLOSE_ROOM_FULL = 4002
CLOSE_KICKED = 4003
CLOSE_NO_ROOM = 4004
CLOSE_ROOM_EXISTS = 4005
CLOSE_RATE_LIMITED = 4008

# CRDT key namespaces. A namespace takes an id after the colon; the exact keys
# stand alone. The room accepts any key (1..256 chars); Dolly only writes these.
ID_NAMESPACES = ("scene", "rig", "anim_strip", "anim_pose", "anim_move", "anim_fx",
                 "anim_con", "anim_cut", "anim_marker", "cam", "weather", "atmo",
                 "post_fx", "fx_filter")
# ``anim_speed``: the shot's whole speed curve (``{"keys": [...]}``), last
# writer wins on the whole curve so two peers never merge into one neither made.
EXACT_KEYS = ("anim_meta", "anim_cinema", "anim_speed", "stage:meta", "stage:timeline_push")
WEATHER_FIELDS = ("preset", "quality", "intensity", "wind", "precip", "ground", "lens")
ATMO_FIELDS = ("fog_color", "fog_opacity", "fog_start", "fog_end", "fog_clear_indoors",
               "sky_kind", "sky_index", "sky_path", "sky_yaw", "sky_exposure", "sky_tint")
STAGE_META_FIELDS = ("map_name", "map_events_paused", "warmup_seconds")
# ``post_fx:<group>``: the groups of a saved ``"post_fx"`` object (dolly.post_fx).
POST_FX_FIELDS = ("lut", "halation", "flare", "warp", "grain", "vignette")
# ``fx_filter:<field>``: the saved ``"fx_filter"`` object (dolly.fx_filter); a
# solo is a local preview and never shared.
FX_FILTER_FIELDS = ("hide_all", "hidden")
# Per-player timelines: ``tl:<owner peer id>:<kind>[:<id>]``. Each kind maps to
# the single-timeline key it namespaces (``tl:5:strip:x`` <-> ``anim_strip:x``).
# Only the owner (or the host) may write a ``tl:<owner>:*`` key.
TIMELINE_NAMESPACE = "tl"
TIMELINE_KINDS = {"strip": "anim_strip", "pose": "anim_pose", "move": "anim_move", "fx": "anim_fx",
                  "con": "anim_con", "cam": "cam", "cut": "anim_cut"}
TIMELINE_META = "meta"
TIMELINE_CINEMA = "cinema"
TIMELINE_SPEED = "speed"
_TIMELINE_LEGACY = {legacy: kind for kind, legacy in TIMELINE_KINDS.items()}
_TIMELINE_KEY = re.compile(r"^tl:([1-9][0-9]{0,15}):([a-z]+)(?::(.+))?$", re.S)
# Playhead / duration range carried in presence (one day).
MAX_TIMELINE_SECONDS = 86400.0
# Keys a JavaScript peer could mistake for object machinery; never valid.
RESERVED_KEYS = frozenset({"__proto__", "constructor", "prototype"})
# Soft-lockable keys: scene:<uid> or rig:<uid>, optionally with a sub-path.
_LOCK_KEY = re.compile(r"^(?:scene|rig):(\d+)(?:[:/.].*)?$", re.S)


class ProtocolError(ValueError):
    """A message or value that breaks protocol v1. ``code`` is an E_* value."""

    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code


def relay_url() -> str:
    """The relay to use: DOLLY_COLLAB_RELAY_URL when set, else the default."""
    return os.environ.get(RELAY_URL_ENV, "").strip() or DEFAULT_RELAY_URL


# Room codes -------------------------------------------------------------------

def generate_room_code() -> str:
    return "".join(secrets.choice(ROOM_ALPHABET) for _ in range(ROOM_CODE_LENGTH))


def normalize_room_code(text: str) -> str:
    """``"dolly-ab3 xyz"`` -> ``"AB3XYZ"``. Raises ValueError for anything else."""
    if not isinstance(text, str):
        raise ValueError("room code must be text")
    code = text.strip().upper()
    if code.startswith(ROOM_CODE_PREFIX):
        code = code[len(ROOM_CODE_PREFIX):]
    code = re.sub(r"[-\s]", "", code)
    if len(code) != ROOM_CODE_LENGTH or any(c not in ROOM_ALPHABET for c in code):
        raise ValueError(f"not a room code: {text!r}")
    return code


def is_room_code(text: str) -> bool:
    try:
        normalize_room_code(text)
    except ValueError:
        return False
    return True


def format_room_code(code: str) -> str:
    return ROOM_CODE_PREFIX + normalize_room_code(code)


def peer_color(index: int) -> int:
    return PEER_COLORS[index % len(PEER_COLORS)]


# Passcodes --------------------------------------------------------------------

def new_salt() -> str:
    """16 random bytes as hex."""
    return secrets.token_hex(16)


def hash_passcode(passcode: str, salt: str) -> str:
    """Hex scrypt digest of UTF-8 passcode with the hex salt."""
    return hashlib.scrypt(
        passcode.encode("utf-8"),
        salt=bytes.fromhex(salt),
        n=16384,
        r=8,
        p=1,
        dklen=32,
    ).hex()


def verify_passcode(passcode: str, salt: str, digest: str) -> bool:
    if not digest:
        return passcode == ""
    return hmac.compare_digest(hash_passcode(passcode, salt), digest)


# Values -----------------------------------------------------------------------

def is_safe_uint(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and 0 <= value <= MAX_SAFE_INT


def parse_uid(value: Any) -> int:
    """A positive integer from a JSON number or digit string; 0 when invalid."""
    if isinstance(value, str) and value.isascii() and value.isdigit():
        value = int(value)
    return value if is_safe_uint(value) and value > 0 else 0


def clamp_string(value: Any, limit: int, fallback: str = "") -> str:
    if not isinstance(value, str):
        return fallback
    return value.strip()[:limit]


def lock_uid_for_key(key: Any) -> int:
    """``"scene:42"``, ``"rig:42:pose"`` -> 42; 0 for keys that cannot be locked."""
    if not isinstance(key, str):
        return 0
    match = _LOCK_KEY.match(key)
    return parse_uid(match.group(1)) if match else 0


def is_lockable_key(key: Any) -> bool:
    return lock_uid_for_key(key) > 0


# Keys -------------------------------------------------------------------------

def is_wire_key(key: Any) -> bool:
    """What the room accepts as a key: any string of 1..256 characters except
    the reserved ``__proto__`` / ``constructor`` / ``prototype``."""
    return isinstance(key, str) and 0 < len(key) <= MAX_KEY_CHARS and key not in RESERVED_KEYS


def validate_wire_key(key: Any) -> str:
    if not is_wire_key(key):
        raise ProtocolError(E_BAD_REQUEST, f"bad key: {key!r}")
    return key


def key_namespace(key: str) -> str:
    """``"scene:abc"`` -> ``"scene"``; exact keys return themselves."""
    if key in EXACT_KEYS:
        return key
    return key.split(":", 1)[0]


def is_valid_key(key: Any) -> bool:
    """A key Dolly itself writes: a known namespace, or an exact key."""
    if not is_wire_key(key):
        return False
    if key in EXACT_KEYS:
        return True
    if key.startswith(TIMELINE_NAMESPACE + ":"):
        return split_timeline_key(key) is not None
    namespace, sep, ident = key.partition(":")
    if not sep or not ident or namespace not in ID_NAMESPACES:
        return False
    if any(ord(c) < 0x20 for c in ident):
        return False
    if namespace == "weather":
        return ident in WEATHER_FIELDS
    if namespace == "atmo":
        return ident in ATMO_FIELDS
    if namespace == "post_fx":
        return ident in POST_FX_FIELDS
    if namespace == "fx_filter":
        return ident in FX_FILTER_FIELDS
    return True


def split_timeline_key(key: Any) -> tuple[int, str] | None:
    """``"tl:5:strip:x"`` -> ``(5, "anim_strip:x")``, ``"tl:5:meta"`` -> ``(5, "anim_meta")``,
    ``"tl:5:cinema"`` -> ``(5, "anim_cinema")``, ``"tl:5:speed"`` -> ``(5, "anim_speed")``;
    else None."""
    if not isinstance(key, str):
        return None
    match = _TIMELINE_KEY.match(key)
    if not match:
        return None
    owner = parse_uid(match.group(1))
    kind, ident = match.group(2), match.group(3)
    if not owner:
        return None
    if kind == TIMELINE_META:
        return (owner, "anim_meta") if ident is None else None
    if kind == TIMELINE_CINEMA:
        return (owner, "anim_cinema") if ident is None else None
    if kind == TIMELINE_SPEED:
        return (owner, "anim_speed") if ident is None else None
    legacy = TIMELINE_KINDS.get(kind)
    if legacy is None or not ident or any(ord(c) < 0x20 for c in ident):
        return None
    return owner, f"{legacy}:{ident}"


def timeline_key(owner: int, legacy_key: str) -> str | None:
    """``(5, "anim_strip:x")`` -> ``"tl:5:strip:x"``; None for a key outside the timeline."""
    if legacy_key == "anim_meta":
        return f"{TIMELINE_NAMESPACE}:{int(owner)}:{TIMELINE_META}"
    if legacy_key == "anim_cinema":
        return f"{TIMELINE_NAMESPACE}:{int(owner)}:{TIMELINE_CINEMA}"
    if legacy_key == "anim_speed":
        return f"{TIMELINE_NAMESPACE}:{int(owner)}:{TIMELINE_SPEED}"
    namespace, sep, ident = legacy_key.partition(":")
    kind = _TIMELINE_LEGACY.get(namespace)
    if not sep or kind is None:
        return None
    return f"{TIMELINE_NAMESPACE}:{int(owner)}:{kind}:{ident}"


def timeline_owner(key: Any) -> int:
    """The owner peer id of a ``tl:<owner>:*`` key (any wire key starting ``tl:``); 0 otherwise."""
    if not isinstance(key, str) or not key.startswith(TIMELINE_NAMESPACE + ":"):
        return 0
    return parse_uid(key.split(":", 2)[1])


def may_write_key(key: Any, peer_id: int, role: str | None) -> bool:
    """The room's ownership guard: ``stage:timeline_push`` is host-only and
    ``tl:<owner>:*`` requires a positive owner matching this peer or the host."""
    if not isinstance(key, str):
        return False
    if key == "stage:timeline_push":
        return role == ROLE_HOST
    if key.startswith("tl:"):
        owner = timeline_owner(key)
        return bool(owner) and (owner == peer_id or role == ROLE_HOST)
    return True


def clamp_seconds(value: Any) -> float | None:
    """A presence playhead / duration: a finite JSON number in 0..86400, else None."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    if number != number or not 0.0 <= number <= MAX_TIMELINE_SECONDS:
        return None
    return number


def validate_key(key: Any) -> str:
    if not is_valid_key(key):
        raise ProtocolError(E_BAD_REQUEST, f"bad key: {key!r}")
    return key


# Ops and states on the wire -------------------------------------------------------

def validate_hlc(hlc: Any) -> tuple[int, int, int]:
    if not isinstance(hlc, (list, tuple)) or len(hlc) != 3 or not all(is_safe_uint(n) for n in hlc):
        raise ProtocolError(E_BAD_REQUEST, f"bad hlc: {hlc!r}")
    return hlc[0], hlc[1], hlc[2]


def validate_wire_op(op: Any) -> dict:
    """Check one op as the room does. Raises ProtocolError."""
    if not isinstance(op, dict):
        raise ProtocolError(E_BAD_REQUEST, "op must be an object")
    validate_wire_key(op.get("key"))
    validate_hlc(op.get("hlc"))
    return op


def state_to_wire_ops(state: Any) -> list[dict]:
    """``{key: entry}`` -> ``[op, ...]`` in key order. Raises ProtocolError."""
    if not isinstance(state, dict):
        raise ProtocolError(E_BAD_REQUEST, "state must be an object of key -> entry")
    ops = []
    for key in sorted(state):
        entry = state[key]
        if not isinstance(entry, dict):
            raise ProtocolError(E_BAD_REQUEST, f"state entry for {key!r} must be an object")
        ops.append(validate_wire_op({**entry, "key": key}))
    return ops


def wire_ops_to_state(ops: Iterable[Mapping]) -> dict:
    return {op["key"]: {"hlc": list(op["hlc"]), "value": op.get("value"), "deleted": op.get("deleted") is True}
            for op in ops}


# Messages ---------------------------------------------------------------------

def encode_message(message: dict, *, limit: int = MAX_FRAME_BYTES) -> str:
    """Compact JSON text for one message. Raises ProtocolError when too large."""
    if not isinstance(message, dict) or not isinstance(message.get("t"), str):
        raise ProtocolError(E_BAD_REQUEST, "message needs a string \"t\"")
    text = json.dumps(message, separators=(",", ":"), ensure_ascii=False, allow_nan=False)
    if len(text.encode("utf-8")) > limit:
        raise ProtocolError(E_TOO_LARGE, f"{message['t']} message exceeds {limit} bytes")
    return text


def decode_message(text: str | bytes) -> dict:
    """Parse one message: a JSON object. Raises ProtocolError."""
    if isinstance(text, (bytes, bytearray)):
        try:
            text = bytes(text).decode("utf-8")
        except UnicodeDecodeError as error:
            raise ProtocolError(E_BAD_REQUEST, "message is not UTF-8") from error
    # Every character is 1..4 UTF-8 bytes: only encode when the count is unclear.
    if len(text) > MAX_FRAME_BYTES or (len(text) * 4 > MAX_FRAME_BYTES
                                       and len(text.encode("utf-8", "surrogatepass")) > MAX_FRAME_BYTES):
        raise ProtocolError(E_TOO_LARGE, "message too large")
    try:
        message = json.loads(text)
    except ValueError as error:
        raise ProtocolError(E_BAD_REQUEST, "Frame is not a JSON object") from error
    if not isinstance(message, dict):
        raise ProtocolError(E_BAD_REQUEST, "Frame is not a JSON object")
    return message


def error_message(code: str, msg: str, **extra: Any) -> dict:
    return {"t": T_ERR, "code": code, "msg": msg, **extra}


# Chunking ---------------------------------------------------------------------

def _encoded_size(value: Any) -> int:
    return len(json.dumps(value, separators=(",", ":"), ensure_ascii=False).encode("utf-8"))


def encoded_size(value: Any) -> int:
    """UTF-8 byte length of ``value`` as compact JSON. Raises ValueError/TypeError."""
    return _encoded_size(value)


def chunk_wire_ops(ops: Iterable[dict], budget: int = STATE_CHUNK_BYTES) -> list[list[dict]]:
    """Split wire ops into lists whose encoded size stays under ``budget``.

    Raises ProtocolError when one op alone is over the budget.
    """
    chunks: list[list[dict]] = []
    current: list[dict] = []
    size = 2
    for op in ops:
        n = _encoded_size(op) + 1
        if n + 2 > budget:
            raise ProtocolError(E_TOO_LARGE, f"value for {op.get('key')!r} exceeds {budget} bytes")
        if current and size + n > budget:
            chunks.append(current)
            current, size = [], 2
        current.append(op)
        size += n
    if current:
        chunks.append(current)
    return chunks


def chunk_state(state: dict, budget: int = STATE_CHUNK_BYTES) -> list[dict]:
    """Split a ``{key: entry}`` state into states that each fit in one message.

    Always returns at least one (possibly empty) state. Merging the pieces in
    any order equals merging the whole state.
    """
    pieces = chunk_wire_ops(state_to_wire_ops(state), budget)
    return [wire_ops_to_state(piece) for piece in pieces] or [{}]
