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
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Iterable, Mapping

from .collab_protocol import (E_BAD_REQUEST, EXACT_KEYS, LOCK_TTL_MS, ProtocolError, is_valid_key,
                              is_wire_key, key_namespace, lock_uid_for_key, parse_uid, state_to_wire_ops,
                              validate_hlc, validate_key, validate_wire_op)


def wall_ms() -> int:
    return time.time_ns() // 1_000_000


@dataclass(frozen=True, order=True)
class HLC:
    """Hybrid logical clock stamp. Ordered by ts_ms, then counter, then peer id."""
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
    """Issues increasing HLC stamps for one peer and absorbs remote ones."""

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
        """Stamp future ops for a new peer id, keeping time monotonic."""
        self.peer_id = peer_id


def canonical_json(value: Any) -> str:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


def _canonical_value(value: Any) -> Any:
    """A private, JSON-shaped copy (tuples become lists). Raises ValueError."""
    try:
        return json.loads(canonical_json(value))
    except TypeError as error:
        raise ValueError(f"collab values must be JSON data: {error}") from error


@dataclass(frozen=True)
class CrdtOp:
    key: str
    hlc: HLC
    value: Any = None
    deleted: bool = False
    _order: tuple = field(init=False, repr=False, compare=False)

    def __post_init__(self):
        if not is_wire_key(self.key):
            raise ProtocolError(E_BAD_REQUEST, f"bad key: {self.key!r}")
        if not isinstance(self.hlc, HLC):
            raise TypeError("hlc must be an HLC")
        value = None if self.deleted else _canonical_value(self.value)
        object.__setattr__(self, "value", value)
        object.__setattr__(self, "deleted", bool(self.deleted))
        # Equal stamps only come from a replayed or forged op; break the tie on
        # content so every replica still picks the same winner.
        object.__setattr__(self, "_order", (self.hlc, self.deleted, canonical_json(value)))

    def beats(self, other: "CrdtOp | None") -> bool:
        return other is None or self._order > other._order

    def to_wire(self) -> dict:
        return {"key": self.key, "hlc": self.hlc.to_wire(), "value": self.value, "deleted": self.deleted}

    def to_entry(self) -> dict:
        """The op as a state entry (its key is the state's map key)."""
        return {"hlc": self.hlc.to_wire(), "value": self.value, "deleted": self.deleted}

    @classmethod
    def from_wire(cls, data: Any) -> "CrdtOp":
        """Parse an op as the room does: ``deleted`` is true only when it is ``true``."""
        validate_wire_op(data)
        return cls(data["key"], HLC.from_wire(data["hlc"]), data.get("value"), data.get("deleted") is True)


# Stage state grouping ------------------------------------------------------------

NAMESPACE_DOMAINS = {
    "scene": "scene", "rig": "rigs",
    "anim_strip": "anim_strips", "anim_pose": "anim_poses", "anim_move": "anim_moves",
    "anim_fx": "anim_fx", "anim_con": "anim_constraints", "anim_cut": "anim_cuts",
    "anim_marker": "anim_markers",
    "cam": "cameras", "weather": "weather", "atmo": "atmosphere", "post_fx": "post_fx",
    "fx_filter": "fx_filter",
    "tl": "timelines",   # per-player timelines: ident "<owner>:<kind>[:<id>]"
}
EXACT_DOMAINS = {"anim_meta": "anim_meta", "anim_speed": "anim_speed", "stage:meta": "stage",
                 "stage:timeline_push": "timeline_push"}
DOMAINS = tuple(NAMESPACE_DOMAINS.values()) + tuple(EXACT_DOMAINS.values())
_DOMAIN_NAMESPACE = {domain: ns for ns, domain in NAMESPACE_DOMAINS.items()}
_DOMAIN_EXACT = {domain: key for key, domain in EXACT_DOMAINS.items()}


def empty_stage_state() -> dict:
    return {domain: {} for domain in DOMAINS}


def is_stage_state(state: Mapping) -> bool:
    """True when ``state`` is grouped by domain rather than keyed by CRDT key."""
    return all(isinstance(k, str) and (k in _DOMAIN_NAMESPACE or k in _DOMAIN_EXACT) for k in state)


def flatten_stage_state(state: Mapping, *, strict: bool = True) -> dict:
    """Grouped Stage state -> ``{crdt_key: value}``.

    ``{"scene": {"u1": {...}}, "weather": {"preset": "rain"}, "stage": {...}}``
    becomes ``{"scene:u1": {...}, "weather:preset": "rain", "stage:meta": {...}}``.
    Empty ``anim_meta`` / ``stage`` dicts mean "absent". With ``strict=False``
    keys Dolly does not write (e.g. a newer peer's field) are skipped instead
    of raising.
    """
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
    """``{crdt_key: value}`` -> grouped Stage state (all domains present).

    Keys outside Dolly's namespaces (see ``_as_flat``) are skipped.
    """
    grouped = empty_stage_state()
    for key, value in flat.items():
        if not is_valid_key(key):
            continue
        if key in EXACT_DOMAINS:
            grouped[EXACT_DOMAINS[key]] = copy.deepcopy(value)
        else:
            namespace, _, ident = key.partition(":")
            grouped[NAMESPACE_DOMAINS[namespace]][ident] = copy.deepcopy(value)
    return grouped


def diff_snapshots(old_map: Mapping, new_map: Mapping,
                   hlc_gen: "Callable[[], HLC] | HybridClock") -> list[CrdtOp]:
    """The fewest ops that turn ``old_map`` into ``new_map``.

    Both maps are either ``{crdt_key: value}`` or grouped Stage state (see
    flatten_stage_state). ``hlc_gen`` stamps each op (a HybridClock or any
    callable returning a fresh HLC). Ops come out in key order.
    """
    stamp = hlc_gen.now if isinstance(hlc_gen, HybridClock) else hlc_gen
    old, new = _as_flat(old_map), _as_flat(new_map)
    ops: list[CrdtOp] = []
    for key in sorted(set(old) | set(new)):
        if key not in new:
            ops.append(CrdtOp(key, stamp(), None, True))
        elif key not in old or canonical_json(old[key]) != canonical_json(new[key]):
            ops.append(CrdtOp(key, stamp(), new[key], False))
    return ops


# Document ------------------------------------------------------------------------

class CollabDocument:
    """LWW element map over namespaced Stage keys. Tombstones are kept."""

    def __init__(self, clock: HybridClock | None = None):
        self.clock = clock
        self._entries: dict[str, CrdtOp] = {}

    # Merging ---------------------------------------------------------------------
    def apply_op(self, op: CrdtOp) -> bool:
        """Merge one op. True iff it won (it is newer than what the key held)."""
        if self.clock is not None:
            self.clock.observe(op.hlc)
        if not op.beats(self._entries.get(op.key)):
            return False
        self._entries[op.key] = op
        return True

    def apply_ops(self, ops: Iterable[CrdtOp]) -> list[CrdtOp]:
        """Merge ops in order; returns the ones that won."""
        return [op for op in ops if self.apply_op(op)]

    def export_state(self) -> dict:
        """Every entry, tombstones included, as the wire state ``{key: entry}`` in key order."""
        return {k: self._entries[k].to_entry() for k in sorted(self._entries)}

    def import_state(self, state: Mapping) -> list[CrdtOp]:
        """Merge a wire state (hydration or a snapshot). Returns winning ops."""
        return self.apply_ops([CrdtOp.from_wire(op) for op in state_to_wire_ops(state)])

    def replace_state(self, state: Mapping) -> None:
        """Make the document exactly ``state`` (a host's replacing snapshot)."""
        ops = [CrdtOp.from_wire(op) for op in state_to_wire_ops(state)]
        self._entries = {}
        self.apply_ops(ops)

    def restore_entry(self, key: str, op: CrdtOp | None) -> None:
        """Force ``key`` back to ``op`` (or absent) outside the merge order.

        Only for a client restoring the room's value after the room refused
        one of its optimistic ops; never for merging.
        """
        if op is None:
            self._entries.pop(key, None)
        else:
            self._entries[key] = op

    # Local edits -----------------------------------------------------------------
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
        """Diff the live state against ``new_state`` (flat or grouped) and apply."""
        if self.clock is None:
            raise RuntimeError("this document has no clock to stamp local edits")
        ops = diff_snapshots(self.flat_map(), new_state, self.clock)
        return self.apply_ops(ops)

    # Reading ---------------------------------------------------------------------
    def entry(self, key: str) -> CrdtOp | None:
        return self._entries.get(key)

    def entries(self) -> list[CrdtOp]:
        return [self._entries[k] for k in sorted(self._entries)]

    def get(self, key: str, default: Any = None) -> Any:
        op = self._entries.get(key)
        if op is None or op.deleted:
            return default
        return copy.deepcopy(op.value)

    def __contains__(self, key: str) -> bool:
        op = self._entries.get(key)
        return op is not None and not op.deleted

    def __len__(self) -> int:
        return sum(1 for op in self._entries.values() if not op.deleted)

    def keys(self) -> list[str]:
        return sorted(k for k, op in self._entries.items() if not op.deleted)

    def flat_map(self) -> dict:
        """Live values keyed by CRDT key."""
        return {k: copy.deepcopy(op.value) for k, op in sorted(self._entries.items()) if not op.deleted}

    def materialize_stage_state(self) -> dict:
        """Live values grouped by domain; every domain is present."""
        return group_flat_map(self.flat_map())

    def digest(self) -> str:
        """SHA-256 over every entry, tombstones and stamps included."""
        return hashlib.sha256(canonical_json(self.export_state()).encode("utf-8")).hexdigest()

    def value_digest(self) -> str:
        """SHA-256 over the live values only."""
        return hashlib.sha256(canonical_json(self.flat_map()).encode("utf-8")).hexdigest()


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


__all__ = ["HLC", "HybridClock", "CrdtOp", "CollabDocument", "SoftLock", "SoftLockTable", "lock_uid",
           "diff_snapshots", "flatten_stage_state", "group_flat_map", "empty_stage_state",
           "is_stage_state", "canonical_json", "DOMAINS", "EXACT_KEYS", "key_namespace", "wall_ms"]
