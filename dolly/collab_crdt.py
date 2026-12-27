"""Stage Mode collab state: a last-writer-wins element map ordered by HLC.

Every piece of shared Stage state lives under one namespaced key (see
collab_protocol.ID_NAMESPACES). Each key holds the op with the greatest
hybrid logical clock ``(ts_ms, counter, peer_id)`` (peer ids are the room's
positive integers); a delete is an op with
``deleted=True`` (a tombstone) so a late, older write cannot resurrect it,
while a newer write re-creates the key. Merging is commutative, associative
and idempotent, so replicas that saw the same ops in any order agree.

``SoftLockTable`` holds the advisory per-object edit locks, keyed by object
uid (``scene:<uid>`` and ``rig:<uid>`` share one lock), with a TTL; the room
enforces them when it merges ops from anyone but the host.
"""
from __future__ import annotations

import copy
import hashlib
import json
import math
import time
from collections import deque
from dataclasses import dataclass, field
from typing import Any, Callable, Iterable, Mapping

from .collab_protocol import (E_BAD_REQUEST, EXACT_KEYS, LOCK_TTL_MS, ProtocolError, is_valid_key,
                              is_wire_key, key_namespace, lock_uid_for_key, parse_uid, state_to_wire_ops,
                              validate_hlc, validate_key, validate_wire_op)


def wall_ms() -> int:
    return time.time_ns() // 1_000_000


@dataclass(frozen=True, order=True)
class HLC:
    ts_ms: int
    counter: int
    peer_id: int

    def to_wire(self) -> list:
        return [self.ts_ms, self.counter, self.peer_id]

    @classmethod
    def from_wire(cls, value: Any) -> "HLC":
        ts, counter, peer = validate_hlc(value)
        return cls(ts, counter, peer)


class HybridClock:

    def __init__(self, peer_id: int, now_ms: Callable[[], int] = wall_ms):
        self.peer_id = peer_id
        self._now_ms = now_ms
        self._ts = 0
        self._counter = 0

    @property
    def last(self) -> HLC:
        return HLC(self._ts, self._counter, self.peer_id)

    def now(self) -> HLC:
        physical = int(self._now_ms())
        if physical > self._ts:
            self._ts, self._counter = physical, 0
        else:
            self._counter += 1
        return HLC(self._ts, self._counter, self.peer_id)

    __call__ = now

    def observe(self, remote: HLC) -> None:
        physical = int(self._now_ms())
        ts = max(self._ts, remote.ts_ms, physical)
        if ts == self._ts and ts == remote.ts_ms:
            counter = max(self._counter, remote.counter) + 1
        elif ts == self._ts:
            counter = self._counter + 1
        elif ts == remote.ts_ms:
            counter = remote.counter + 1
        else:
            counter = 0
        self._ts, self._counter = ts, counter

    def rebind(self, peer_id: int) -> None:
        self.peer_id = peer_id


def canonical_json(value: Any) -> str:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


def _clone_json(value: Any) -> Any:
    """Fast private copy for already-normalized JSON data (no copy.deepcopy memo overhead)."""
    t = type(value)
    if t is dict:
        return {k: _clone_json(v) for k, v in value.items()}
    if t is list:
        return [_clone_json(v) for v in value]
    return value


def _clone_value(value: Any) -> Any:
    """Fast private copy for stage values (JSON data plus tuples; fallback to deepcopy)."""
    t = type(value)
    if t is str or t is int or t is float or t is bool or value is None:
        return value
    if t is dict:
        return {k: _clone_value(v) for k, v in value.items()}
    if t is list:
        return [_clone_value(v) for v in value]
    if t is tuple:
        return tuple(_clone_value(v) for v in value)
    return copy.deepcopy(value)


def _canonical_via_json(value: Any) -> Any:
    try:
        return json.loads(canonical_json(value))
    except TypeError as error:
        raise ValueError(f"collab values must be JSON data: {error}") from error


def _canonical_value(value: Any) -> Any:
    """Validate, JSON-normalize, and deep-copy ``value`` in one pass."""
    t = type(value)
    if value is None or t is str or t is int or t is bool:
        return value
    if t is float:
        if not math.isfinite(value):
            raise ValueError("Out of range float values are not JSON compliant")
        return value
    if t is list or t is tuple:
        return [_canonical_value(item) for item in value]
    if t is dict:
        out: dict[str, Any] = {}
        for k, v in value.items():
            kt = type(k)
            if kt is str:
                nk = k
            elif k is None:
                nk = "null"
            elif kt is bool:
                nk = "true" if k else "false"
            elif kt is int:
                nk = str(k)
            elif kt is float:
                if not math.isfinite(k):
                    raise ValueError("Out of range float values are not JSON compliant")
                nk = str(k)
            else:
                return _canonical_via_json(value)
            out[nk] = _canonical_value(v)
        return out
    return _canonical_via_json(value)


def _validate_owned_json(value: Any) -> Any:
    """Validate freshly-decoded JSON data in place when caller holds exclusive ownership."""
    t = type(value)
    if value is None or t is str or t is int or t is bool:
        return value
    if t is float:
        if not math.isfinite(value):
            raise ValueError("Out of range float values are not JSON compliant")
        return value
    if t is list:
        for i, item in enumerate(value):
            checked = _validate_owned_json(item)
            if checked is not item:
                value[i] = checked
        return value
    if t is dict:
        for k, v in value.items():
            if type(k) is not str:
                return _canonical_value(value)
            checked = _validate_owned_json(v)
            if checked is not v:
                value[k] = checked
        return value
    return _canonical_value(value)


def _json_equal(a: Any, b: Any) -> bool:
    """Structural equality matching ``canonical_json(a) == canonical_json(b)`` without serializing."""
    if a is b:
        if type(a) is float and not math.isfinite(a):
            raise ValueError("Out of range float values are not JSON compliant")
        return True
    ta, tb = type(a), type(b)
    if ta is tb:
        if ta is str or ta is int or ta is bool:
            return a == b
        if ta is float:
            if not (math.isfinite(a) and math.isfinite(b)):
                raise ValueError("Out of range float values are not JSON compliant")
            return a == b and (a != 0.0 or math.copysign(1.0, a) == math.copysign(1.0, b))
        if ta is dict:
            if len(a) != len(b):
                return False
            for k, va in a.items():
                if type(k) is not str:
                    return canonical_json(a) == canonical_json(b)
                if k not in b or not _json_equal(va, b[k]):
                    return False
            return True
        if ta is list:
            return len(a) == len(b) and all(_json_equal(x, y) for x, y in zip(a, b))
    if ta is bool or tb is bool:
        return False
    if (ta is list or ta is tuple) and (tb is list or tb is tuple):
        return len(a) == len(b) and all(_json_equal(x, y) for x, y in zip(a, b))
    if (ta is int or ta is float) and (tb is int or tb is float):
        return False
    if (a is None or ta in (str, int, float, bool, list, tuple, dict)) and (
            b is None or tb in (str, int, float, bool, list, tuple, dict)):
        return False
    return canonical_json(a) == canonical_json(b)


@dataclass(frozen=True)
class CrdtOp:
    key: str
    hlc: HLC
    value: Any = None
    deleted: bool = False
    _json_cache: str | None = field(default=None, init=False, repr=False, compare=False)
    _entry_json_cache: str | None = field(default=None, init=False, repr=False, compare=False)

    def __post_init__(self):
        if not is_wire_key(self.key):
            raise ProtocolError(E_BAD_REQUEST, f"bad key: {self.key!r}")
        if not isinstance(self.hlc, HLC):
            raise TypeError("hlc must be an HLC")
        deleted = bool(self.deleted)
        value = None if deleted else _canonical_value(self.value)
        object.__setattr__(self, "value", value)
        object.__setattr__(self, "deleted", deleted)

    def _tie_json(self) -> str:
        cached = self._json_cache
        if cached is None:
            cached = canonical_json(self.value)
            object.__setattr__(self, "_json_cache", cached)
        return cached

    def _entry_json(self) -> str:
        cached = self._entry_json_cache
        if cached is None:
            val_json = "null" if self.deleted else self._tie_json()
            del_json = "true" if self.deleted else "false"
            cached = (
                f'{{"deleted":{del_json},"hlc":[{self.hlc.ts_ms},{self.hlc.counter},'
                f'{self.hlc.peer_id}],"value":{val_json}}}'
            )
            object.__setattr__(self, "_entry_json_cache", cached)
        return cached

    @property
    def _order(self) -> tuple:
        return (self.hlc, self.deleted, self._tie_json())

    def beats(self, other: "CrdtOp | None") -> bool:
        if other is None:
            return True
        if self.hlc != other.hlc:
            return self.hlc > other.hlc
        if self.deleted != other.deleted:
            return self.deleted > other.deleted
        return self._tie_json() > other._tie_json()

    def to_wire(self) -> dict:
        return {"key": self.key, "hlc": self.hlc.to_wire(), "value": self.value, "deleted": self.deleted}

    def to_entry(self) -> dict:
        return {"hlc": self.hlc.to_wire(), "value": self.value, "deleted": self.deleted}

    @classmethod
    def from_wire(cls, data: Any) -> "CrdtOp":
        validate_wire_op(data)
        return cls(data["key"], HLC.from_wire(data["hlc"]), data.get("value"), data.get("deleted") is True)

    @classmethod
    def _from_owned_wire(cls, data: Any) -> "CrdtOp":
        """Build from freshly-decoded wire JSON owned exclusively by the caller."""
        validate_wire_op(data)
        hlc = HLC.from_wire(data["hlc"])
        deleted = data.get("deleted") is True
        value = None if deleted else _validate_owned_json(data.get("value"))
        op = object.__new__(cls)
        object.__setattr__(op, "key", data["key"])
        object.__setattr__(op, "hlc", hlc)
        object.__setattr__(op, "value", value)
        object.__setattr__(op, "deleted", deleted)
        object.__setattr__(op, "_json_cache", None)
        object.__setattr__(op, "_entry_json_cache", None)
        return op


NAMESPACE_DOMAINS = {
    "scene": "scene", "rig": "rigs",
    "anim_strip": "anim_strips", "anim_pose": "anim_poses", "anim_move": "anim_moves",
    "anim_fx": "anim_fx", "anim_con": "anim_constraints", "anim_cut": "anim_cuts",
    "anim_marker": "anim_markers", "anim_layer": "anim_layers",
    "cam": "cameras", "weather": "weather", "atmo": "atmosphere", "post_fx": "post_fx",
    "fx_filter": "fx_filter",
    "tl": "timelines",
}
EXACT_DOMAINS = {"anim_meta": "anim_meta", "anim_speed": "anim_speed", "stage:meta": "stage",
                 "stage:timeline_push": "timeline_push"}
DOMAINS = tuple(NAMESPACE_DOMAINS.values()) + tuple(EXACT_DOMAINS.values())
_DOMAIN_NAMESPACE = {domain: ns for ns, domain in NAMESPACE_DOMAINS.items()}
_DOMAIN_EXACT = {domain: key for key, domain in EXACT_DOMAINS.items()}


def empty_stage_state() -> dict:
    return {domain: {} for domain in DOMAINS}


def is_stage_state(state: Mapping) -> bool:
    return all(isinstance(k, str) and (k in _DOMAIN_NAMESPACE or k in _DOMAIN_EXACT) for k in state)


def flatten_stage_state(state: Mapping, *, strict: bool = True) -> dict:
    flat: dict = {}
    for domain, items in state.items():
        if domain in _DOMAIN_EXACT:
            if items:
                flat[validate_key(_DOMAIN_EXACT[domain])] = items
            continue
        if domain not in _DOMAIN_NAMESPACE:
            if strict:
                raise ValueError(f"unknown Stage domain: {domain!r}")
            continue
        namespace = _DOMAIN_NAMESPACE[domain]
        for ident, value in items.items():
            key = f"{namespace}:{ident}"
            if strict:
                validate_key(key)
            elif not is_valid_key(key):
                continue
            flat[key] = value
    return flat


def _as_flat(state: Mapping) -> dict:
    """Either shape -> ``{crdt_key: value}`` holding only keys Dolly writes.

    The room accepts any wire key, so a replica can hold keys from a newer or
    foreign peer. They are left alone: never diffed, so never deleted.
    """
    if is_stage_state(state):
        return flatten_stage_state(state, strict=False)
    return {key: value for key, value in state.items() if is_valid_key(key)}


def group_flat_map(flat: Mapping) -> dict:
    grouped = empty_stage_state()
    for key, value in flat.items():
        if not is_valid_key(key):
            continue
        if key in EXACT_DOMAINS:
            grouped[EXACT_DOMAINS[key]] = _clone_value(value)
        else:
            namespace, _, ident = key.partition(":")
            grouped[NAMESPACE_DOMAINS[namespace]][ident] = _clone_value(value)
    return grouped


def diff_snapshots(old_map: Mapping, new_map: Mapping,
                   hlc_gen: "Callable[[], HLC] | HybridClock") -> list[CrdtOp]:
    stamp = hlc_gen.now if isinstance(hlc_gen, HybridClock) else hlc_gen
    old, new = _as_flat(old_map), _as_flat(new_map)
    ops: list[CrdtOp] = []
    for key in sorted(set(old) | set(new)):
        if key not in new:
            ops.append(CrdtOp(key, stamp(), None, True))
        elif key not in old or not _json_equal(old[key], new[key]):
            ops.append(CrdtOp(key, stamp(), new[key], False))
    return ops


class CollabDocument:

    def __init__(self, clock: HybridClock | None = None):
        self.clock = clock
        self._entries: dict[str, CrdtOp] = {}
        self._version = 0
        self._reset_version = 0
        self._recent_keys: deque[tuple[int, str]] = deque(maxlen=512)
        self._digest_cache: tuple[int, str] | None = None
        self._value_digest_cache: tuple[int, str] | None = None

    @property
    def version(self) -> int:
        return self._version

    def changed_keys_since(self, since_version: int) -> set[str] | None:
        """Keys modified since ``since_version``, or ``None`` if a full sync is needed."""
        if since_version == self._version:
            return set()
        if since_version < self._reset_version or since_version > self._version:
            return None
        if not self._recent_keys or self._recent_keys[0][0] > since_version + 1:
            return None
        keys: set[str] = set()
        for ver, key in reversed(self._recent_keys):
            if ver <= since_version:
                break
            keys.add(key)
        return keys

    def apply_op(self, op: CrdtOp) -> bool:
        if self.clock is not None:
            self.clock.observe(op.hlc)
        if not op.beats(self._entries.get(op.key)):
            return False
        self._entries[op.key] = op
        self._version += 1
        self._recent_keys.append((self._version, op.key))
        return True

    def apply_ops(self, ops: Iterable[CrdtOp]) -> list[CrdtOp]:
        return [op for op in ops if self.apply_op(op)]

    def export_state(self) -> dict:
        """Every entry, tombstones included, as the wire state ``{key: entry}`` in key order."""
        return {k: self._entries[k].to_entry() for k in sorted(self._entries)}

    def import_state(self, state: Mapping) -> list[CrdtOp]:
        """Merge a wire state (hydration or a snapshot). Returns winning ops."""
        return self.apply_ops([CrdtOp.from_wire(op) for op in state_to_wire_ops(state)])

    def replace_state(self, state: Mapping) -> None:
        ops = [CrdtOp.from_wire(op) for op in state_to_wire_ops(state)]
        self._entries = {}
        for op in ops:
            if self.clock is not None:
                self.clock.observe(op.hlc)
            if op.beats(self._entries.get(op.key)):
                self._entries[op.key] = op
        self._version += 1
        self._reset_version = self._version
        self._recent_keys.clear()

    def restore_entry(self, key: str, op: CrdtOp | None) -> None:
        current = self._entries.get(key)
        if current is op:
            return
        if op is None:
            self._entries.pop(key, None)
        else:
            self._entries[key] = op
        self._version += 1
        self._recent_keys.append((self._version, key))

    def _stamp(self) -> HLC:
        if self.clock is None:
            raise RuntimeError("this document has no clock to stamp local edits")
        return self.clock.now()

    def local_set(self, key: str, value: Any) -> CrdtOp:
        op = CrdtOp(key, self._stamp(), value, False)
        self.apply_op(op)
        return op

    def local_delete(self, key: str) -> CrdtOp:
        op = CrdtOp(key, self._stamp(), None, True)
        self.apply_op(op)
        return op

    def local_update(self, new_state: Mapping) -> list[CrdtOp]:
        if self.clock is None:
            raise RuntimeError("this document has no clock to stamp local edits")
        live = {k: op.value for k, op in self._entries.items() if not op.deleted}
        ops = diff_snapshots(live, new_state, self.clock)
        return self.apply_ops(ops)

    def entry(self, key: str) -> CrdtOp | None:
        return self._entries.get(key)

    def entries(self) -> list[CrdtOp]:
        return [self._entries[k] for k in sorted(self._entries)]

    def get(self, key: str, default: Any = None) -> Any:
        op = self._entries.get(key)
        if op is None or op.deleted:
            return default
        return _clone_json(op.value)

    def __contains__(self, key: str) -> bool:
        op = self._entries.get(key)
        return op is not None and not op.deleted

    def __len__(self) -> int:
        return sum(1 for op in self._entries.values() if not op.deleted)

    def keys(self) -> list[str]:
        return sorted(k for k, op in self._entries.items() if not op.deleted)

    def flat_map(self) -> dict:
        return {k: _clone_json(op.value) for k, op in sorted(self._entries.items()) if not op.deleted}

    def materialize_stage_state(self) -> dict:
        grouped = empty_stage_state()
        for key, op in sorted(self._entries.items()):
            if op.deleted or not is_valid_key(key):
                continue
            if key in EXACT_DOMAINS:
                grouped[EXACT_DOMAINS[key]] = _clone_json(op.value)
            else:
                namespace, _, ident = key.partition(":")
                grouped[NAMESPACE_DOMAINS[namespace]][ident] = _clone_json(op.value)
        return grouped

    def digest(self) -> str:
        cached = self._digest_cache
        if cached is not None and cached[0] == self._version:
            return cached[1]
        parts = [
            f"{json.dumps(k, separators=(',', ':'), ensure_ascii=False, allow_nan=False)}:{self._entries[k]._entry_json()}"
            for k in sorted(self._entries)
        ]
        result = hashlib.sha256(("{" + ",".join(parts) + "}").encode("utf-8")).hexdigest()
        self._digest_cache = (self._version, result)
        return result

    def value_digest(self) -> str:
        cached = self._value_digest_cache
        if cached is not None and cached[0] == self._version:
            return cached[1]
        parts = [
            f"{json.dumps(k, separators=(',', ':'), ensure_ascii=False, allow_nan=False)}:{op._tie_json()}"
            for k, op in sorted(self._entries.items())
            if not op.deleted
        ]
        result = hashlib.sha256(("{" + ",".join(parts) + "}").encode("utf-8")).hexdigest()
        self._value_digest_cache = (self._version, result)
        return result


# Soft locks ----------------------------------------------------------------------

def lock_uid(target: Any) -> int:
    """A lock id from a uid (int or digit string) or a lockable key; raises otherwise."""
    uid = lock_uid_for_key(target) if isinstance(target, str) and not target.isdigit() else parse_uid(target)
    if not uid:
        raise ProtocolError(E_BAD_REQUEST, f"not a lockable object: {target!r}")
    return uid


@dataclass
class SoftLock:
    uid: int
    owner: int
    expires_ms: int


class SoftLockTable:
    """Advisory edit locks on object uids, one owner each, with a TTL.

    Methods take a uid or a lockable key (``scene:<uid>``/``rig:<uid>...``).
    """

    def __init__(self, ttl_ms: int = LOCK_TTL_MS, now_ms: Callable[[], int] = wall_ms):
        self.ttl_ms = int(ttl_ms)
        self._now_ms = now_ms
        self._locks: dict[int, SoftLock] = {}

    def expire(self) -> list[int]:
        """Drop locks past their TTL; returns their uids."""
        now = self._now_ms()
        gone = sorted(uid for uid, lock in self._locks.items() if lock.expires_ms <= now)
        for uid in gone:
            del self._locks[uid]
        return gone

    def owner(self, target: Any) -> int | None:
        self.expire()
        lock = self._locks.get(lock_uid(target))
        return lock.owner if lock else None

    def is_locked_by_other(self, target: Any, peer_id: int) -> bool:
        owner = self.owner(target)
        return owner is not None and owner != peer_id

    def acquire(self, target: Any, peer_id: int, *, host_override: bool = False) -> bool:
        """Take or renew a lock. A lock held by another peer moves only with ``host_override``."""
        uid = lock_uid(target)
        owner = self.owner(uid)
        if owner is not None and owner != peer_id and not host_override:
            return False
        self._locks[uid] = SoftLock(uid, peer_id, self._now_ms() + self.ttl_ms)
        return True

    def renew(self, target: Any, peer_id: int) -> bool:
        uid = lock_uid(target)
        if self.owner(uid) != peer_id:
            return False
        self._locks[uid].expires_ms = self._now_ms() + self.ttl_ms
        return True

    def release(self, target: Any, peer_id: int, *, host_override: bool = False) -> bool:
        uid = lock_uid(target)
        owner = self.owner(uid)
        if owner is None or (owner != peer_id and not host_override):
            return False
        del self._locks[uid]
        return True

    def release_all_for_peer(self, peer_id: int) -> list[int]:
        """Drop every lock the peer holds; returns the uids that were still live."""
        live = set(self.held_by(peer_id))
        for uid in [uid for uid, lock in self._locks.items() if lock.owner == peer_id]:
            del self._locks[uid]
        return sorted(live)

    def held_by(self, peer_id: int) -> list[int]:
        self.expire()
        return sorted(uid for uid, lock in self._locks.items() if lock.owner == peer_id)

    def entries(self) -> list[SoftLock]:
        self.expire()
        return [self._locks[uid] for uid in sorted(self._locks)]

    def snapshot(self, describe: Callable[[int], Mapping] | None = None) -> dict:
        """The wire lock map ``{"<uid>": {"peer_id", "expires_at", ...describe(peer_id)}}``."""
        return {str(lock.uid): {"peer_id": lock.owner, **(describe(lock.owner) if describe else {}),
                                "expires_at": lock.expires_ms}
                for lock in self.entries()}

    def load(self, locks: Any) -> None:
        """Mirror a room's lock map (client side). Malformed rows are skipped."""
        self._locks = {}
        if not isinstance(locks, Mapping):
            return
        for key, info in locks.items():
            uid = parse_uid(key)
            if not uid or not isinstance(info, Mapping):
                continue
            owner, expires = parse_uid(info.get("peer_id")), info.get("expires_at")
            if owner and isinstance(expires, (int, float)) and not isinstance(expires, bool):
                self._locks[uid] = SoftLock(uid, owner, int(expires))

    def __len__(self) -> int:
        self.expire()
        return len(self._locks)


def anim_layer_key(uid: int, layer_id: int) -> str:
    """CRDT key for an animation layer's metadata & weight curve: ``anim_layer:<uid>:<layer_id>``."""
    return validate_key(f"anim_layer:{int(uid)}:{int(layer_id)}")


def anim_layer_pose_key(uid: int, layer_id: int, key_id: int) -> str:
    """CRDT key for one animation layer pose key: ``anim_layer:<uid>:<layer_id>:k:<key_id>``."""
    return validate_key(f"anim_layer:{int(uid)}:{int(layer_id)}:k:{int(key_id)}")


def layers_to_crdt_map(layers: Iterable[Mapping[str, Any]] | None) -> dict[str, dict[str, Any]]:
    """Decompose validated animation layers into per-layer and per-key_id CRDT entries
    so concurrent edits on different layers or different pose keys merge without drops."""
    out: dict[str, dict[str, Any]] = {}
    for layer in layers or ():
        uid = int(layer["uid"])
        lid = int(layer["layer_id"])
        meta = {k: _clone_value(v) for k, v in layer.items() if k != "pose_keys"}
        out[anim_layer_key(uid, lid)] = meta
        for pk in layer.get("pose_keys") or ():
            kid = int(pk["key_id"])
            out[anim_layer_pose_key(uid, lid, kid)] = _clone_value(pk)
    return out


def crdt_map_to_layers(entries: Mapping[str, Any]) -> list[dict[str, Any]]:
    """Reassemble validated animation layers from a flat CRDT map or ``anim_layers`` domain."""
    from . import anim_layers
    meta_by_id: dict[tuple[int, int], dict[str, Any]] = {}
    pkeys_by_id: dict[tuple[int, int], list[dict[str, Any]]] = {}
    for raw_key, value in (entries or {}).items():
        if not isinstance(value, Mapping):
            continue
        ident = raw_key[len("anim_layer:"):] if raw_key.startswith("anim_layer:") else raw_key
        parts = ident.split(":")
        if len(parts) == 2 and parts[0].isdigit() and parts[1].isdigit():
            uid, lid = int(parts[0]), int(parts[1])
            meta_by_id[(uid, lid)] = _clone_value(dict(value))
        elif len(parts) == 4 and parts[0].isdigit() and parts[1].isdigit() and parts[2] == "k" and parts[3].isdigit():
            uid, lid = int(parts[0]), int(parts[1])
            pkeys_by_id.setdefault((uid, lid), []).append(_clone_value(dict(value)))
    assembled: list[dict[str, Any]] = []
    for pair in sorted(meta_by_id):
        layer = dict(meta_by_id[pair])
        pkeys = pkeys_by_id.get(pair)
        if pkeys:
            layer["pose_keys"] = sorted(pkeys, key=lambda k: (float(k.get("time_s", 0.0)), int(k.get("key_id", 0))))
        else:
            layer.pop("pose_keys", None)
        assembled.append(layer)
    return anim_layers.validate(assembled) if assembled else []


__all__ = ["HLC", "HybridClock", "CrdtOp", "CollabDocument", "SoftLock", "SoftLockTable", "lock_uid",
           "diff_snapshots", "flatten_stage_state", "group_flat_map", "empty_stage_state",
           "is_stage_state", "canonical_json", "DOMAINS", "EXACT_KEYS", "key_namespace", "wall_ms",
           "anim_layer_key", "anim_layer_pose_key", "layers_to_crdt_map", "crdt_map_to_layers"]
