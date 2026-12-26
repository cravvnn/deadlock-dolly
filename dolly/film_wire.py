"""Kara In-Game Film Strip wire encoder/decoder (`DLYFLM01`) (Drop 5: C4-6).

Seqlocked 8 KiB page appended strictly at offset ``2,375,680`` so no earlier
shared-memory block offset moves.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import math
import struct
from typing import Sequence

from .film import Film, FilmPreflightReport, effective_duration_s

WIRE_MAGIC = b"DLYFLM01"
WIRE_ABI = 1
WIRE_OFFSET = 2375680
WIRE_PAGE_BYTES = 8192
MAX_VISIBLE_SHOTS = 16

FLAG_HAS_FILM = 1 << 0
FLAG_SWITCHING = 1 << 1
FLAG_CAN_EXPORT = 1 << 2
FLAG_DIRTY = 1 << 3
FLAG_HAS_MISSING = 1 << 4
FLAG_MASK = 0x1F

ROW_ACTIVE = 1 << 0
ROW_ENABLED = 1 << 1
ROW_MISSING = 1 << 2
ROW_FLAG_MASK = 0x07

MODES = ("replay", "stage")
MODE_CODE = {name: idx for idx, name in enumerate(MODES)}

TRANSITIONS = ("cut", "dissolve", "fade", "wipeleft", "wiperight")
TRANSITION_CODE = {name: idx for idx, name in enumerate(TRANSITIONS)}

HEADER_STRUCT = struct.Struct("<8s9I64s64s")
ROW_STRUCT = struct.Struct("<I4B2H64s48s")
assert HEADER_STRUCT.size == 172
assert ROW_STRUCT.size == 124
WIRE_SIZE = HEADER_STRUCT.size + ROW_STRUCT.size * MAX_VISIBLE_SHOTS
assert WIRE_SIZE == 2156 <= WIRE_PAGE_BYTES


def shot_hash32(shot_id: str) -> int:
    """Deterministic 32-bit FNV-1a hash of a shot ID (non-zero when non-empty)."""
    text = str(shot_id or "")
    h = 0x811C9DC5
    for b in text.encode("utf-8"):
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h or 1


def _pack_utf8(text: str, width: int) -> bytes:
    cleaned = "".join(" " if ord(ch) < 32 or ord(ch) == 127 else ch for ch in str(text or ""))
    raw = cleaned.encode("utf-8")[: width - 1].decode("utf-8", "ignore").encode("utf-8")
    return raw.ljust(width, b"\0")


def _unpack_utf8(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")


@dataclass(frozen=True)
class FilmWireRow:
    shot_id: str = ""
    shot_hash: int = 0
    mode: str = "replay"
    transition: str = "cut"
    active: bool = False
    enabled: bool = True
    missing: bool = False
    duration_s: float = 0.0
    transition_ms: int = 0
    label: str = ""
    detail: str = ""


@dataclass(frozen=True)
class FilmWireSnapshot:
    flags: int = 0
    shot_count: int = 0
    active_index: int = 0xFFFFFFFF
    window_start: int = 0
    total_duration_ms: int = 0
    film_name: str = ""
    status_line: str = ""
    rows: tuple[FilmWireRow, ...] = field(default_factory=tuple)


def build_film_wire_snapshot(
    film: Film | None,
    *,
    active_shot_id: str | None = None,
    switching: bool = False,
    dirty: bool = False,
    preflight_report: FilmPreflightReport | None = None,
    status_line: str = "",
) -> FilmWireSnapshot:
    """Project a `Film` + optional preflight report into a `FilmWireSnapshot`."""
    if film is None:
        return FilmWireSnapshot(
            flags=(FLAG_SWITCHING if switching else 0),
            status_line=status_line or "No film loaded",
        )

    missing_set = set(preflight_report.missing_shot_ids) if preflight_report is not None else set()
    active_idx = -1
    if active_shot_id:
        for idx, shot in enumerate(film.shots):
            if shot.shot_id == active_shot_id:
                active_idx = idx
                break

    window_start = 0
    if active_idx >= MAX_VISIBLE_SHOTS:
        window_start = max(0, active_idx - 2)
    visible = film.shots[window_start : window_start + MAX_VISIBLE_SHOTS]

    rows: list[FilmWireRow] = []
    for shot in visible:
        try:
            dur = effective_duration_s(shot)
        except ValueError:
            dur = max(0.0, float(shot.duration_s))
        detail = shot.stage_map or (shot.demo_path.rsplit("\\", 1)[-1].rsplit("/", 1)[-1] if shot.demo_path else "")
        rows.append(
            FilmWireRow(
                shot_id=shot.shot_id,
                shot_hash=shot_hash32(shot.shot_id),
                mode=shot.mode,
                transition=shot.transition_in,
                active=(shot.shot_id == active_shot_id),
                enabled=shot.enabled,
                missing=(shot.shot_id in missing_set),
                duration_s=dur,
                transition_ms=max(0, min(65535, int(round(shot.transition_duration_s * 1000.0)))),
                label=shot.label or shot.shot_id,
                detail=detail[:47],
            )
        )

    enabled_count = sum(1 for s in film.shots if s.enabled)
    has_missing = bool(missing_set) or (preflight_report is not None and not preflight_report.ok)
    can_export = enabled_count > 0 and not has_missing and not switching
    flags = FLAG_HAS_FILM
    if switching:
        flags |= FLAG_SWITCHING
    if can_export:
        flags |= FLAG_CAN_EXPORT
    if dirty:
        flags |= FLAG_DIRTY
    if has_missing:
        flags |= FLAG_HAS_MISSING

    total_ms = max(0, int(round(film.total_duration_s() * 1000.0)))
    line = status_line
    if not line:
        if switching:
            line = "Switching shot..."
        elif preflight_report is not None and not preflight_report.ok:
            line = preflight_report.summary()[:63]
        else:
            line = f"{enabled_count} shots · {film.total_duration_s():.1f}s"

    return FilmWireSnapshot(
        flags=flags,
        shot_count=len(film.shots),
        active_index=active_idx if active_idx >= 0 else 0xFFFFFFFF,
        window_start=window_start,
        total_duration_ms=total_ms,
        film_name=film.name,
        status_line=line,
        rows=tuple(rows),
    )


def pack_film_snapshot(snapshot: FilmWireSnapshot | None, *, sequence: int = 2) -> bytes:
    if type(sequence) is not int or sequence <= 0 or sequence > 0xFFFFFFFF:
        raise ValueError("Film wire sequence must be a positive uint32")
    snap = snapshot or FilmWireSnapshot()
    flags = int(snap.flags) & FLAG_MASK
    rows: Sequence[FilmWireRow] = tuple(snap.rows)[:MAX_VISIBLE_SHOTS]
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
        flags,
        max(0, int(snap.shot_count)) & 0xFFFFFFFF,
        active_idx & 0xFFFFFFFF,
        max(0, int(snap.window_start)) & 0xFFFFFFFF,
        len(rows),
        max(0, int(snap.total_duration_ms)) & 0xFFFFFFFF,
        0,
        _pack_utf8(snap.film_name, 64),
        _pack_utf8(snap.status_line, 64),
    )
    offset = HEADER_STRUCT.size
    for row in rows:
        shash = int(row.shot_hash) if row.shot_hash else (shot_hash32(row.shot_id) if row.shot_id else 0)
        rmode = MODE_CODE.get(str(row.mode).lower(), 0)
        rtrans = TRANSITION_CODE.get(str(row.transition).lower(), 0)
        rflags = (
            (ROW_ACTIVE if row.active else 0)
            | (ROW_ENABLED if row.enabled else 0)
            | (ROW_MISSING if row.missing else 0)
        )
        dur = float(row.duration_s)
        dur_ds = 0 if not math.isfinite(dur) or dur < 0.0 else min(65535, int(round(dur * 10.0)))
        tms = max(0, min(65535, int(row.transition_ms)))
        ROW_STRUCT.pack_into(
            buf,
            offset,
            shash & 0xFFFFFFFF,
            rmode,
            rtrans,
            rflags,
            0,
            dur_ds,
            tms,
            _pack_utf8(row.label or row.shot_id, 64),
            _pack_utf8(row.detail, 48),
        )
        offset += ROW_STRUCT.size
    return bytes(buf)


def unpack_film_snapshot(data: bytes | memoryview) -> dict:
    raw = bytes(data[:WIRE_SIZE])
    if len(raw) < WIRE_SIZE or not any(raw):
        return {"available": False, "flags": 0, "shot_count": 0, "rows": []}
    (
        magic,
        seq,
        abi,
        flags,
        shot_count,
        active_idx,
        win_start,
        vis_count,
        total_dur_ms,
        _reserved,
        film_name,
        status_line,
    ) = HEADER_STRUCT.unpack_from(raw, 0)
    if (
        magic != WIRE_MAGIC
        or (seq & 1)
        or seq == 0
        or abi != WIRE_ABI
        or (flags & ~FLAG_MASK)
        or vis_count > MAX_VISIBLE_SHOTS
    ):
        raise ValueError("Invalid DLYFLM01 film wire block")

    rows = []
    offset = HEADER_STRUCT.size
    for _ in range(vis_count):
        shash, rmode, rtrans, rflags, _res_b, dur_ds, tms, rlabel, rdetail = ROW_STRUCT.unpack_from(
            raw, offset
        )
        offset += ROW_STRUCT.size
        if rmode >= len(MODES) or rtrans >= len(TRANSITIONS) or (rflags & ~ROW_FLAG_MASK):
            raise ValueError("Invalid DLYFLM01 film wire row")
        rows.append(
            {
                "shot_hash": shash,
                "mode": MODES[rmode],
                "transition": TRANSITIONS[rtrans],
                "active": bool(rflags & ROW_ACTIVE),
                "enabled": bool(rflags & ROW_ENABLED),
                "missing": bool(rflags & ROW_MISSING),
                "duration_ds": dur_ds,
                "duration_s": round(dur_ds / 10.0, 1),
                "transition_ms": tms,
                "label": _unpack_utf8(rlabel),
                "detail": _unpack_utf8(rdetail),
            }
        )

    return {
        "available": True,
        "sequence": seq,
        "flags": flags,
        "has_film": bool(flags & FLAG_HAS_FILM),
        "switching": bool(flags & FLAG_SWITCHING),
        "can_export": bool(flags & FLAG_CAN_EXPORT),
        "dirty": bool(flags & FLAG_DIRTY),
        "has_missing": bool(flags & FLAG_HAS_MISSING),
        "shot_count": shot_count,
        "active_index": -1 if active_idx == 0xFFFFFFFF else active_idx,
        "window_start": win_start,
        "visible_count": vis_count,
        "total_duration_ms": total_dur_ms,
        "film_name": _unpack_utf8(film_name),
        "status_line": _unpack_utf8(status_line),
        "rows": rows,
    }


__all__ = (
    "FLAG_CAN_EXPORT",
    "FLAG_DIRTY",
    "FLAG_HAS_FILM",
    "FLAG_HAS_MISSING",
    "FLAG_MASK",
    "FLAG_SWITCHING",
    "FilmWireRow",
    "FilmWireSnapshot",
    "HEADER_STRUCT",
    "MAX_VISIBLE_SHOTS",
    "MODES",
    "MODE_CODE",
    "ROW_ACTIVE",
    "ROW_ENABLED",
    "ROW_FLAG_MASK",
    "ROW_MISSING",
    "ROW_STRUCT",
    "TRANSITIONS",
    "TRANSITION_CODE",
    "WIRE_ABI",
    "WIRE_MAGIC",
    "WIRE_OFFSET",
    "WIRE_PAGE_BYTES",
    "WIRE_SIZE",
    "build_film_wire_snapshot",
    "pack_film_snapshot",
    "shot_hash32",
    "unpack_film_snapshot",
)
