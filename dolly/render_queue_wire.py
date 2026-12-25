"""Kara In-Game Export Queue Drawer (Drop 3: C4-4) wire encoder/decoder (`DLYQUE01`).

Seqlocked 4 KiB page appended at offset ``2,338,816`` right after ``DLYLGT02``
so no earlier shared-memory block offset moves.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import math
import struct
from typing import Iterable, Sequence

WIRE_MAGIC = b"DLYQUE01"
WIRE_ABI = 1
WIRE_OFFSET = 2338816
WIRE_PAGE_BYTES = 4096
MAX_VISIBLE_ROWS = 16

QUEUE_STATES = (
    "idle",
    "running",
    "pausing",
    "paused",
    "paused_after_crash",
    "fault",
    "completed",
)
QUEUE_STATE_CODE = {name: idx for idx, name in enumerate(QUEUE_STATES)}

ITEM_STATES = (
    "pending",
    "preparing",
    "running",
    "paused_crash",
    "completed",
    "failed",
    "skipped",
    "cancelled",
)
ITEM_STATE_CODE = {name: idx for idx, name in enumerate(ITEM_STATES)}

ITEM_KINDS = ("shot", "film_shot", "film_stitch", "still")
ITEM_KIND_CODE = {name: idx for idx, name in enumerate(ITEM_KINDS)}

FLAG_CAN_START = 1 << 0
FLAG_CAN_PAUSE = 1 << 1
FLAG_CAN_RESUME = 1 << 2
FLAG_CAN_SKIP = 1 << 3
FLAG_CAN_RETRY = 1 << 4
FLAG_CAN_CANCEL = 1 << 5
FLAG_HAS_WAL_RECOVERY = 1 << 6
FLAG_MASK = 0x7F

ROW_FLAG_ACTIVE = 1 << 0
ROW_FLAG_CAN_RETRY = 1 << 1
ROW_FLAG_CAN_SKIP = 1 << 2
ROW_FLAG_BLOCKED_DEP = 1 << 3
ROW_FLAG_MASK = 0x0F

ROW_STRUCT = struct.Struct("<I4B2H64s52s")
HEADER_STRUCT = struct.Struct("<8s11I2f3I64s64s")
assert ROW_STRUCT.size == 128
assert HEADER_STRUCT.size == 200
WIRE_SIZE = HEADER_STRUCT.size + ROW_STRUCT.size * MAX_VISIBLE_ROWS
assert WIRE_SIZE == 2248 <= WIRE_PAGE_BYTES


def item_hash32(item_id: str) -> int:
    """Deterministic 32-bit FNV-1a hash of an item ID (non-zero when non-empty)."""
    text = str(item_id or "")
    h = 0x811C9DC5
    for b in text.encode("utf-8"):
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h or 1


def _pack_utf8(text: str, width: int) -> bytes:
    cleaned = "".join(" " if ord(ch) < 32 or ord(ch) == 127 else ch for ch in str(text or ""))
    raw = cleaned.encode("utf-8")[: width - 1]
    return raw.ljust(width, b"\0")


def _unpack_utf8(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")


@dataclass(frozen=True)
class QueueRowSnapshot:
    item_id: str = ""
    item_hash: int = 0
    state: str = "pending"
    kind: str = "shot"
    mode: str = "replay"
    attempt: int = 0
    progress: float = 0.0
    active: bool = False
    can_retry: bool = False
    can_skip: bool = False
    blocked_by_dep: bool = False
    label: str = ""
    summary: str = ""


@dataclass(frozen=True)
class QueueWireSnapshot:
    queue_state: str = "idle"
    flags: int = 0
    total_count: int = 0
    completed_count: int = 0
    failed_count: int = 0
    skipped_count: int = 0
    active_index: int = 0xFFFFFFFF
    window_start: int = 0
    active_progress: float = 0.0
    eta_seconds: float = -1.0
    wal_generation: int = 0
    active_label: str = ""
    status_line: str = ""
    rows: tuple[QueueRowSnapshot, ...] = field(default_factory=tuple)


def pack_queue_snapshot(snapshot: QueueWireSnapshot | None, *, sequence: int = 2) -> bytes:
    if type(sequence) is not int or sequence <= 0 or (sequence & 1) or sequence > 0xFFFFFFFE:
        raise ValueError("Render queue wire sequence must be a positive even uint32")
    snap = snapshot or QueueWireSnapshot()
    qstate = QUEUE_STATE_CODE.get(str(snap.queue_state), 0)
    flags = int(snap.flags) & FLAG_MASK
    rows: Sequence[QueueRowSnapshot] = tuple(snap.rows)[:MAX_VISIBLE_ROWS]
    progress = float(snap.active_progress)
    if not math.isfinite(progress):
        progress = 0.0
    progress = max(0.0, min(1.0, progress))
    eta = float(snap.eta_seconds)
    if not math.isfinite(eta):
        eta = -1.0
    active_idx = int(snap.active_index)
    if active_idx < 0:
        active_idx = 0xFFFFFFFF

    buf = bytearray(WIRE_SIZE)
    HEADER_STRUCT.pack_into(
        buf,
        0,
        WIRE_MAGIC,
        sequence,
        WIRE_ABI,
        qstate,
        flags,
        max(0, int(snap.total_count)),
        max(0, int(snap.completed_count)),
        max(0, int(snap.failed_count)),
        max(0, int(snap.skipped_count)),
        active_idx & 0xFFFFFFFF,
        max(0, int(snap.window_start)),
        len(rows),
        progress,
        eta,
        max(0, int(snap.wal_generation)) & 0xFFFFFFFF,
        0,
        0,
        _pack_utf8(snap.active_label, 64),
        _pack_utf8(snap.status_line, 64),
    )
    offset = HEADER_STRUCT.size
    for row in rows:
        ihash = int(row.item_hash) if row.item_hash else (item_hash32(row.item_id) if row.item_id else 0)
        rstate = ITEM_STATE_CODE.get(str(row.state), 0)
        rkind = ITEM_KIND_CODE.get(str(row.kind), 0)
        rmode = 1 if str(row.mode).lower() == "stage" else 0
        rattempt = max(0, min(255, int(row.attempt)))
        rp = float(row.progress)
        rp = 0.0 if not math.isfinite(rp) else max(0.0, min(1.0, rp))
        pq15 = int(round(rp * 32768.0))
        rflags = (
            (ROW_FLAG_ACTIVE if row.active else 0)
            | (ROW_FLAG_CAN_RETRY if row.can_retry else 0)
            | (ROW_FLAG_CAN_SKIP if row.can_skip else 0)
            | (ROW_FLAG_BLOCKED_DEP if row.blocked_by_dep else 0)
        )
        ROW_STRUCT.pack_into(
            buf,
            offset,
            ihash & 0xFFFFFFFF,
            rstate,
            rkind,
            rmode,
            rattempt,
            pq15,
            rflags,
            _pack_utf8(row.label or row.item_id, 64),
            _pack_utf8(row.summary, 52),
        )
        offset += ROW_STRUCT.size
    return bytes(buf)


def unpack_queue_snapshot(data: bytes | memoryview) -> dict:
    raw = bytes(data[:WIRE_SIZE])
    if len(raw) < WIRE_SIZE or not any(raw):
        return {"available": False, "queue_state": "idle", "rows": []}
    (
        magic,
        seq,
        abi,
        qstate,
        flags,
        total,
        completed,
        failed,
        skipped,
        active_idx,
        win_start,
        vis_count,
        progress,
        eta,
        wal_gen,
        _r0,
        _r1,
        active_label,
        status_line,
    ) = HEADER_STRUCT.unpack_from(raw, 0)
    if (
        magic != WIRE_MAGIC
        or (seq & 1)
        or abi != WIRE_ABI
        or qstate >= len(QUEUE_STATES)
        or (flags & ~FLAG_MASK)
        or vis_count > MAX_VISIBLE_ROWS
        or not math.isfinite(progress)
        or not math.isfinite(eta)
    ):
        raise ValueError("Invalid DLYQUE01 render queue wire block")
    rows = []
    offset = HEADER_STRUCT.size
    for _ in range(vis_count):
        ihash, rstate, rkind, rmode, rattempt, pq15, rflags, rlabel, rsum = ROW_STRUCT.unpack_from(raw, offset)
        offset += ROW_STRUCT.size
        rows.append(
            {
                "item_hash": ihash,
                "state": ITEM_STATES[rstate] if rstate < len(ITEM_STATES) else "pending",
                "kind": ITEM_KINDS[rkind] if rkind < len(ITEM_KINDS) else "shot",
                "mode": "stage" if rmode else "replay",
                "attempt": rattempt,
                "progress": min(1.0, pq15 / 32768.0),
                "active": bool(rflags & ROW_FLAG_ACTIVE),
                "can_retry": bool(rflags & ROW_FLAG_CAN_RETRY),
                "can_skip": bool(rflags & ROW_FLAG_CAN_SKIP),
                "blocked_by_dep": bool(rflags & ROW_FLAG_BLOCKED_DEP),
                "label": _unpack_utf8(rlabel),
                "summary": _unpack_utf8(rsum),
            }
        )
    return {
        "available": True,
        "sequence": seq,
        "queue_state": QUEUE_STATES[qstate],
        "flags": flags,
        "total_count": total,
        "completed_count": completed,
        "failed_count": failed,
        "skipped_count": skipped,
        "active_index": -1 if active_idx == 0xFFFFFFFF else active_idx,
        "window_start": win_start,
        "active_progress": progress,
        "eta_seconds": eta,
        "wal_generation": wal_gen,
        "active_label": _unpack_utf8(active_label),
        "status_line": _unpack_utf8(status_line),
        "rows": rows,
    }


__all__ = (
    "FLAG_CAN_CANCEL",
    "FLAG_CAN_PAUSE",
    "FLAG_CAN_RESUME",
    "FLAG_CAN_RETRY",
    "FLAG_CAN_SKIP",
    "FLAG_CAN_START",
    "FLAG_HAS_WAL_RECOVERY",
    "FLAG_MASK",
    "ITEM_KINDS",
    "ITEM_STATES",
    "MAX_VISIBLE_ROWS",
    "QUEUE_STATES",
    "QueueRowSnapshot",
    "QueueWireSnapshot",
    "ROW_FLAG_ACTIVE",
    "ROW_FLAG_BLOCKED_DEP",
    "ROW_FLAG_CAN_RETRY",
    "ROW_FLAG_CAN_SKIP",
    "WIRE_ABI",
    "WIRE_MAGIC",
    "WIRE_OFFSET",
    "WIRE_PAGE_BYTES",
    "WIRE_SIZE",
    "item_hash32",
    "pack_queue_snapshot",
    "unpack_queue_snapshot",
)
