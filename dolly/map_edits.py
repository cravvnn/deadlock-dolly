"""Interactive Map Pieces & Click-to-Mute Map Lamps model and wire codec (DLYMAP01).

Stores only explicitly edited map pieces (hidden or moved/rotated/scaled) and
muted map lamps so the Outliner remains uncluttered while persisting
deterministically across `.dolly.json` v34 saves and map reloads.

Wire layout mirrors ``native/include/dolly_map_edit_wire.hpp`` bit-for-bit:
  - Offset: 2,334,784 (tail of DLYLGT02 page, 0-byte SHM growth)
  - Size:   3,904 bytes (64-byte header + 48 x 80-byte rows)
"""
from __future__ import annotations

from dataclasses import dataclass, replace
import math
import struct
from typing import Any, Sequence

MAGIC = b"DLYMAP01"
ABI = 1
OFFSET = 2334784
MAX_EDITS = 48

FLAG_PIECE_PICK_MODE = 1 << 0
FLAG_LAMP_PICK_MODE = 1 << 1
FLAG_GIZMO_ENABLED = 1 << 2
FLAG_INVERT_MAP = 1 << 3
FLAG_ALL_LIGHTS_OFF = 1 << 4
FLAG_MASK = (
    FLAG_PIECE_PICK_MODE
    | FLAG_LAMP_PICK_MODE
    | FLAG_GIZMO_ENABLED
    | FLAG_INVERT_MAP
    | FLAG_ALL_LIGHTS_OFF
)

KIND_PIECE = 0
KIND_LAMP = 1
KINDS = ("piece", "lamp")
KIND_TO_CODE = {"piece": KIND_PIECE, "lamp": KIND_LAMP}

ROW_HIDDEN = 1 << 0
ROW_TRANSFORMED = 1 << 1
ROW_SELECTED = 1 << 2
ROW_FLAG_MASK = ROW_HIDDEN | ROW_TRANSFORMED | ROW_SELECTED

# MapEditAction (EditorAction 282) op codes passed in value:
OP_TOGGLE_PIECE_PICK = 0
OP_TOGGLE_LAMP_PICK = 1
OP_SELECT_OR_TOUCH = 2
OP_SET_HIDDEN = 3
OP_TRANSFORM = 4
OP_RESET_ONE = 5
OP_RESTORE_ALL_PIECES = 6
OP_TOGGLE_LAMP_MUTE = 7
OP_RESTORE_ALL_LAMPS = 8
OP_SELECT_UID = 9
OP_TOGGLE_ALL_LIGHTS_OFF = 10

SCALE_MIN = 0.05
SCALE_MAX = 20.0
POS_LIMIT = 1.0e6
ANGLE_LIMIT = 1.0e5
LABEL_BYTES = 12

HEADER_STRUCT = struct.Struct("<8s4IiI8I")
ROW_STRUCT = struct.Struct("<QIBBH3f3f3f3ff12s")
WIRE_SIZE = HEADER_STRUCT.size + ROW_STRUCT.size * MAX_EDITS

assert HEADER_STRUCT.size == 64
assert ROW_STRUCT.size == 80
assert WIRE_SIZE == 3904

_FNV64_OFFSET = 14695981039346656037
_FNV64_PRIME = 1099511628211
_MASK64 = 0xFFFFFFFFFFFFFFFF
_MASK32 = 0xFFFFFFFF


def _kind_code(kind: Any) -> int:
    if isinstance(kind, int) and not isinstance(kind, bool):
        if kind in (KIND_PIECE, KIND_LAMP):
            return kind
        raise ValueError(f"Unknown map edit kind code: {kind}")
    key = str(kind or "piece").strip().lower()
    if key in KIND_TO_CODE:
        return KIND_TO_CODE[key]
    raise ValueError(f"Unknown map edit kind: {kind!r}")


def _kind_name(kind: Any) -> str:
    return KINDS[_kind_code(kind)]


def _to_f32_double(value: float) -> float:
    f = float(value)
    if not math.isfinite(f):
        return 0.0
    return struct.unpack("<f", struct.pack("<f", f))[0]


def _c_llround(value: float) -> int:
    """Round half away from zero to match C++ std::llround exactly."""
    t = math.trunc(value)
    frac = value - t
    if frac >= 0.5:
        return int(t) + 1
    if frac <= -0.5:
        return int(t) - 1
    return int(t)


def make_piece_key(
    kind: str | int,
    orig_pos: Sequence[float],
    orig_size: Sequence[float],
) -> int:
    """Deterministic 64-bit FNV-1a key matching dolly_map_edit_wire.hpp bit-for-bit.

    Quantizes orig_pos to 1 HU and orig_size to 2 HU after single-precision
    float promotion so Python and C++ always agree on every coordinate.
    """
    code = _kind_code(kind)
    if len(orig_pos) != 3 or len(orig_size) != 3:
        raise ValueError("orig_pos and orig_size must each have 3 elements")
    h = (_FNV64_OFFSET ^ code) & _MASK64
    h = (h * _FNV64_PRIME) & _MASK64

    def _mix_i32(v: int) -> None:
        nonlocal h
        u = v & _MASK32
        for shift in (0, 8, 16, 24):
            h ^= (u >> shift) & 0xFF
            h = (h * _FNV64_PRIME) & _MASK64

    for i in range(3):
        _mix_i32(_c_llround(_to_f32_double(orig_pos[i])))
    for i in range(3):
        _mix_i32(_c_llround(_to_f32_double(orig_size[i]) * 0.5))
    return h if h != 0 else 1


def hash_map_name(map_name: str) -> int:
    """Deterministic 32-bit FNV-1a hash of normalized map name (0 when empty)."""
    cleaned = str(map_name or "").strip().lower()
    if not cleaned:
        return 0
    h = 0x811C9DC5
    for byte in cleaned.encode("utf-8"):
        h ^= byte
        h = (h * 0x01000193) & _MASK32
    return h or 1


def _clean_vec3(
    values: Any,
    *,
    default: tuple[float, float, float] = (0.0, 0.0, 0.0),
    limit: float = POS_LIMIT,
) -> tuple[float, float, float]:
    if not isinstance(values, (list, tuple)) or len(values) < 3:
        return default
    out: list[float] = []
    for i in range(3):
        try:
            v = float(values[i])
        except (TypeError, ValueError):
            v = default[i]
        if not math.isfinite(v):
            v = default[i]
        v = max(-limit, min(limit, v))
        out.append(v)
    return (out[0], out[1], out[2])


def _clean_scale(value: Any, default: float = 1.0) -> float:
    try:
        v = float(value)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(v):
        return default
    return max(SCALE_MIN, min(SCALE_MAX, v))


def _clean_label(text: Any) -> str:
    raw = str(text or "")
    cleaned = "".join(" " if ord(ch) < 32 or ord(ch) == 127 else ch for ch in raw).strip()
    encoded = cleaned.encode("utf-8")[: LABEL_BYTES - 1]
    return encoded.decode("utf-8", errors="ignore")


def _pack_label(text: str) -> bytes:
    raw = _clean_label(text).encode("utf-8")[: LABEL_BYTES - 1]
    return raw.ljust(LABEL_BYTES, b"\0")


def _unpack_label(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")


def _is_transform_identity(
    orig_pos: tuple[float, float, float],
    pos: tuple[float, float, float],
    angles: tuple[float, float, float],
    scale: float,
) -> bool:
    return (
        all(abs(pos[i] - orig_pos[i]) <= 1e-4 for i in range(3))
        and all(abs(angles[i]) <= 1e-4 for i in range(3))
        and abs(scale - 1.0) <= 1e-4
    )


@dataclass(frozen=True)
class MapPieceEdit:
    """Single edited map piece or muted map lamp override."""

    kind: str = "piece"
    piece_key: int = 0
    uid: int = 0
    orig_pos: tuple[float, float, float] = (0.0, 0.0, 0.0)
    orig_size: tuple[float, float, float] = (0.0, 0.0, 0.0)
    pos: tuple[float, float, float] = (0.0, 0.0, 0.0)
    angles: tuple[float, float, float] = (0.0, 0.0, 0.0)
    scale: float = 1.0
    hidden: bool = False
    transformed: bool = False
    label: str = ""

    def normalized(self) -> "MapPieceEdit":
        kind_s = _kind_name(self.kind)
        orig_pos = _clean_vec3(self.orig_pos, limit=POS_LIMIT)
        orig_size = _clean_vec3(self.orig_size, limit=POS_LIMIT)
        orig_size = (abs(orig_size[0]), abs(orig_size[1]), abs(orig_size[2]))
        pos = _clean_vec3(self.pos, default=orig_pos, limit=POS_LIMIT)
        angles = _clean_vec3(self.angles, limit=ANGLE_LIMIT)
        scale = _clean_scale(self.scale, 1.0)
        key = int(self.piece_key) & _MASK64
        if key == 0:
            key = make_piece_key(kind_s, orig_pos, orig_size)
        uid = max(0, int(self.uid) & _MASK32)
        hidden = bool(self.hidden)
        transformed = bool(self.transformed) and not _is_transform_identity(
            orig_pos, pos, angles, scale
        )
        if not transformed:
            pos = orig_pos
            angles = (0.0, 0.0, 0.0)
            scale = 1.0
        return MapPieceEdit(
            kind=kind_s,
            piece_key=key,
            uid=uid,
            orig_pos=orig_pos,
            orig_size=orig_size,
            pos=pos,
            angles=angles,
            scale=scale,
            hidden=hidden,
            transformed=transformed,
            label=_clean_label(self.label),
        )

    @property
    def is_effective(self) -> bool:
        return bool(self.hidden or self.transformed)

    @property
    def is_lamp(self) -> bool:
        return self.kind == "lamp"

    def to_dict(self) -> dict[str, Any]:
        r = self.normalized()
        out: dict[str, Any] = {
            "kind": r.kind,
            "piece_key": r.piece_key,
            "uid": r.uid,
            "orig_pos": [round(x, 3) for x in r.orig_pos],
            "orig_size": [round(x, 3) for x in r.orig_size],
            "hidden": r.hidden,
            "transformed": r.transformed,
        }
        if r.transformed:
            out["pos"] = [round(x, 3) for x in r.pos]
            out["angles"] = [round(x, 3) for x in r.angles]
            out["scale"] = round(r.scale, 4)
        if r.label:
            out["label"] = r.label
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "MapPieceEdit":
        if isinstance(raw, cls):
            return raw.normalized()
        if not isinstance(raw, dict):
            raise ValueError("MapPieceEdit entry must be a dict")
        orig_pos = _clean_vec3(raw.get("orig_pos", (0.0, 0.0, 0.0)), limit=POS_LIMIT)
        orig_size = _clean_vec3(raw.get("orig_size", (0.0, 0.0, 0.0)), limit=POS_LIMIT)
        transformed = bool(raw.get("transformed", False))
        pos = _clean_vec3(raw.get("pos", orig_pos), default=orig_pos, limit=POS_LIMIT)
        angles = _clean_vec3(raw.get("angles", (0.0, 0.0, 0.0)), limit=ANGLE_LIMIT)
        scale = _clean_scale(raw.get("scale", 1.0), 1.0)
        if not transformed and not _is_transform_identity(orig_pos, pos, angles, scale):
            transformed = True
        return cls(
            kind=_kind_name(raw.get("kind", "piece")),
            piece_key=int(raw.get("piece_key", 0) or 0) & _MASK64,
            uid=max(0, int(raw.get("uid", 0) or 0) & _MASK32),
            orig_pos=orig_pos,
            orig_size=orig_size,
            pos=pos,
            angles=angles,
            scale=scale,
            hidden=bool(raw.get("hidden", False)),
            transformed=transformed,
            label=str(raw.get("label", "") or ""),
        ).normalized()


@dataclass(frozen=True)
class MapEditsState:
    """Interactive map pieces and map lamps override state."""

    piece_pick_mode: bool = False
    lamp_pick_mode: bool = False
    gizmo_enabled: bool = True
    invert_map: bool = False
    all_lights_off: bool = False
    selected_uid: int = 0
    rows: tuple[MapPieceEdit, ...] = ()
    map_name: str = ""

    def normalized(self) -> "MapEditsState":
        seen_keys: set[int] = set()
        used_uids: set[int] = set()
        cleaned: list[MapPieceEdit] = []
        next_free_uid = 1
        for raw_row in self.rows:
            if len(cleaned) >= MAX_EDITS:
                break
            row = raw_row.normalized()
            if row.piece_key in seen_keys:
                continue
            uid = row.uid
            if uid == 0 or uid in used_uids:
                while next_free_uid in used_uids:
                    next_free_uid += 1
                uid = next_free_uid
                row = replace(row, uid=uid)
            seen_keys.add(row.piece_key)
            used_uids.add(uid)
            cleaned.append(row)
        sel = int(self.selected_uid) & _MASK32
        if sel not in used_uids:
            sel = 0
        return MapEditsState(
            piece_pick_mode=bool(self.piece_pick_mode),
            lamp_pick_mode=bool(self.lamp_pick_mode),
            gizmo_enabled=bool(self.gizmo_enabled),
            invert_map=bool(self.invert_map),
            all_lights_off=bool(self.all_lights_off),
            selected_uid=sel,
            rows=tuple(cleaned),
            map_name=str(self.map_name or "").strip(),
        )

    def is_default(self) -> bool:
        """True when there are no persistent map edits to write to .dolly.json."""
        has_effective = any(r.is_effective for r in self.rows)
        return not has_effective and not self.invert_map and not self.all_lights_off

    def next_uid(self) -> int:
        used = {r.uid for r in self.rows}
        candidate = (max(used) + 1) if used else 1
        if candidate > _MASK32 or candidate == 0:
            candidate = 1
            while candidate in used:
                candidate += 1
        return candidate

    def find_by_uid(self, uid: int) -> MapPieceEdit | None:
        target = int(uid) & _MASK32
        for r in self.rows:
            if r.uid == target:
                return r
        return None

    def find_by_key(self, piece_key: int) -> MapPieceEdit | None:
        target = int(piece_key) & _MASK64
        for r in self.rows:
            if r.piece_key == target:
                return r
        return None

    def selected_row(self) -> MapPieceEdit | None:
        if not self.selected_uid:
            return None
        return self.find_by_uid(self.selected_uid)

    def selected_index(self) -> int:
        if not self.selected_uid:
            return -1
        for idx, r in enumerate(self.rows):
            if r.uid == self.selected_uid:
                return idx
        return -1

    def to_dict(self) -> dict[str, Any]:
        """Serialize persistent map edits for .dolly.json v34 (empty dict when default)."""
        s = self.normalized()
        if s.is_default():
            return {}
        persistent = [r.to_dict() for r in s.rows if r.is_effective]
        out: dict[str, Any] = {}
        if persistent:
            out["rows"] = persistent
        if s.map_name:
            out["map_name"] = s.map_name
        if s.invert_map:
            out["invert_map"] = True
        if s.all_lights_off:
            out["all_lights_off"] = True
        return out

    @classmethod
    def from_dict(cls, raw: Any) -> "MapEditsState":
        if isinstance(raw, cls):
            return raw.normalized()
        if not isinstance(raw, dict) or not raw:
            return cls()
        raw_rows = raw.get("rows", ())
        rows: list[MapPieceEdit] = []
        if isinstance(raw_rows, (list, tuple)):
            for item in raw_rows:
                if len(rows) >= MAX_EDITS:
                    break
                if isinstance(item, dict):
                    rows.append(MapPieceEdit.from_dict(item))
        return cls(
            piece_pick_mode=False,
            lamp_pick_mode=False,
            gizmo_enabled=bool(raw.get("gizmo_enabled", True)),
            invert_map=bool(raw.get("invert_map", False)),
            all_lights_off=bool(raw.get("all_lights_off", False)),
            selected_uid=0,
            rows=tuple(rows),
            map_name=str(raw.get("map_name", "") or "").strip(),
        ).normalized()

    # ----- CRUD operations --------------------------------------------------

    def select_uid(self, uid: int) -> "MapEditsState":
        return select_uid(self, uid)

    def select_or_touch(
        self,
        orig_pos: Sequence[float],
        orig_size: Sequence[float],
        *,
        kind: str | int = "piece",
        piece_key: int = 0,
        label: str = "",
    ) -> "MapEditsState":
        return select_or_touch(
            self,
            orig_pos=orig_pos,
            orig_size=orig_size,
            kind=kind,
            piece_key=piece_key,
            label=label,
        )

    def set_hidden(self, uid: int, hidden: bool) -> "MapEditsState":
        return set_hidden(self, uid, hidden)

    def transform_piece(
        self,
        uid: int,
        pos: Sequence[float],
        angles: Sequence[float] = (0.0, 0.0, 0.0),
        scale: float = 1.0,
    ) -> "MapEditsState":
        return transform_piece(self, uid, pos, angles, scale)

    def reset_one(self, uid: int) -> "MapEditsState":
        return reset_one(self, uid)

    def restore_all_pieces(self) -> "MapEditsState":
        return restore_all_pieces(self)

    def toggle_lamp_mute(
        self,
        orig_pos: Sequence[float],
        orig_size_or_radius: Sequence[float] | float,
        *,
        piece_key: int = 0,
        label: str = "",
    ) -> "MapEditsState":
        return toggle_lamp_mute(
            self,
            orig_pos=orig_pos,
            orig_size_or_radius=orig_size_or_radius,
            piece_key=piece_key,
            label=label,
        )

    def restore_all_lamps(self) -> "MapEditsState":
        return restore_all_lamps(self)


MAP_EDITS_DEFAULT = MapEditsState()


def _prune_untouched(rows: Sequence[MapPieceEdit], keep_uid: int = 0) -> list[MapPieceEdit]:
    return [r for r in rows if r.is_effective or (keep_uid != 0 and r.uid == keep_uid)]


def select_uid(state: MapEditsState, uid: int) -> MapEditsState:
    """Select an existing edit row by uid (0 clears selection and prunes untouched rows)."""
    s = state.normalized()
    target = int(uid) & _MASK32
    kept = _prune_untouched(s.rows, keep_uid=target)
    selected = target if any(r.uid == target for r in kept) else 0
    return replace(s, rows=tuple(kept), selected_uid=selected).normalized()


def select_or_touch(
    state: MapEditsState,
    orig_pos: Sequence[float],
    orig_size: Sequence[float],
    *,
    kind: str | int = "piece",
    piece_key: int = 0,
    label: str = "",
) -> MapEditsState:
    """Select an existing map piece/lamp or touch a new selectable row without polluting Outliner."""
    s = state.normalized()
    kind_s = _kind_name(kind)
    pos3 = _clean_vec3(orig_pos, limit=POS_LIMIT)
    size3 = _clean_vec3(orig_size, limit=POS_LIMIT)
    size3 = (abs(size3[0]), abs(size3[1]), abs(size3[2]))
    key = (int(piece_key) & _MASK64) or make_piece_key(kind_s, pos3, size3)

    # First check if already tracked.
    existing = s.find_by_key(key)
    if existing is not None:
        kept = _prune_untouched(s.rows, keep_uid=existing.uid)
        if label and not existing.label:
            kept = [
                replace(r, label=_clean_label(label)) if r.uid == existing.uid else r
                for r in kept
            ]
        return replace(s, rows=tuple(kept), selected_uid=existing.uid).normalized()

    kept = _prune_untouched(s.rows, keep_uid=0)
    if len(kept) >= MAX_EDITS:
        return replace(s, rows=tuple(kept)).normalized()
    uid = replace(s, rows=tuple(kept)).next_uid()
    row_label = _clean_label(label) or (f"Lamp {uid}" if kind_s == "lamp" else f"Piece {uid}")
    new_row = MapPieceEdit(
        kind=kind_s,
        piece_key=key,
        uid=uid,
        orig_pos=pos3,
        orig_size=size3,
        pos=pos3,
        angles=(0.0, 0.0, 0.0),
        scale=1.0,
        hidden=False,
        transformed=False,
        label=row_label,
    ).normalized()
    kept.append(new_row)
    return replace(s, rows=tuple(kept), selected_uid=uid).normalized()


def set_hidden(state: MapEditsState, uid: int, hidden: bool) -> MapEditsState:
    """Hide or unhide a tracked map piece or lamp by uid."""
    s = state.normalized()
    target = (int(uid) & _MASK32) or s.selected_uid
    if not target:
        return s
    want_hidden = bool(hidden)
    updated: list[MapPieceEdit] = []
    found = False
    for r in s.rows:
        if r.uid == target:
            found = True
            nr = replace(r, hidden=want_hidden).normalized()
            if nr.is_effective or nr.uid == s.selected_uid:
                updated.append(nr)
        else:
            updated.append(r)
    if not found:
        return s
    sel = s.selected_uid if any(r.uid == s.selected_uid for r in updated) else 0
    return replace(s, rows=tuple(updated), selected_uid=sel).normalized()


def transform_piece(
    state: MapEditsState,
    uid: int,
    pos: Sequence[float],
    angles: Sequence[float] = (0.0, 0.0, 0.0),
    scale: float = 1.0,
) -> MapEditsState:
    """Apply world position, delta pitch/yaw/roll angles, and scale to a tracked map piece."""
    s = state.normalized()
    target = (int(uid) & _MASK32) or s.selected_uid
    if not target:
        return s
    pos3 = _clean_vec3(pos, limit=POS_LIMIT)
    ang3 = _clean_vec3(angles, limit=ANGLE_LIMIT)
    sc = _clean_scale(scale, 1.0)
    updated: list[MapPieceEdit] = []
    found = False
    for r in s.rows:
        if r.uid == target:
            found = True
            is_ident = _is_transform_identity(r.orig_pos, pos3, ang3, sc)
            nr = replace(
                r,
                pos=r.orig_pos if is_ident else pos3,
                angles=(0.0, 0.0, 0.0) if is_ident else ang3,
                scale=1.0 if is_ident else sc,
                transformed=not is_ident,
            ).normalized()
            updated.append(nr)
        else:
            updated.append(r)
    if not found:
        return s
    return replace(s, rows=tuple(updated)).normalized()


def reset_one(state: MapEditsState, uid: int) -> MapEditsState:
    """Remove a single edit row so the runtime restores its exact original engine state."""
    s = state.normalized()
    target = (int(uid) & _MASK32) or s.selected_uid
    if not target:
        return s
    kept = tuple(r for r in s.rows if r.uid != target)
    sel = 0 if s.selected_uid == target else s.selected_uid
    return replace(s, rows=kept, selected_uid=sel).normalized()


def restore_all_pieces(state: MapEditsState) -> MapEditsState:
    """Remove all map piece edits while preserving muted map lamps."""
    s = state.normalized()
    kept = tuple(r for r in s.rows if r.kind != "piece")
    sel = s.selected_uid if any(r.uid == s.selected_uid for r in kept) else 0
    return replace(s, rows=kept, selected_uid=sel).normalized()


def toggle_lamp_mute(
    state: MapEditsState,
    orig_pos: Sequence[float],
    orig_size_or_radius: Sequence[float] | float,
    *,
    piece_key: int = 0,
    label: str = "",
) -> MapEditsState:
    """Click-to-mute (or unmute and remove) a map lamp."""
    s = state.normalized()
    pos3 = _clean_vec3(orig_pos, limit=POS_LIMIT)
    if isinstance(orig_size_or_radius, (int, float)) and not isinstance(orig_size_or_radius, bool):
        rad = abs(float(orig_size_or_radius)) if math.isfinite(float(orig_size_or_radius)) else 256.0
        rad = max(0.0, min(POS_LIMIT, rad))
        size3 = (rad, rad, rad)
    else:
        raw_sz = _clean_vec3(orig_size_or_radius, default=(256.0, 256.0, 256.0), limit=POS_LIMIT)
        size3 = (abs(raw_sz[0]), abs(raw_sz[1]), abs(raw_sz[2]))
    key = (int(piece_key) & _MASK64) or make_piece_key(KIND_LAMP, pos3, size3)

    existing = s.find_by_key(key)
    if existing is not None:
        if existing.hidden:
            # Already muted: unmute cleanly by removing the override row.
            return reset_one(s, existing.uid)
        updated = tuple(
            replace(r, hidden=True).normalized() if r.uid == existing.uid else r
            for r in s.rows
        )
        return replace(s, rows=updated).normalized()

    kept = _prune_untouched(s.rows, keep_uid=s.selected_uid)
    if len(kept) >= MAX_EDITS:
        return s
    uid = replace(s, rows=tuple(kept)).next_uid()
    row_label = _clean_label(label) or f"Lamp {uid}"
    lamp = MapPieceEdit(
        kind="lamp",
        piece_key=key,
        uid=uid,
        orig_pos=pos3,
        orig_size=size3,
        pos=pos3,
        angles=(0.0, 0.0, 0.0),
        scale=1.0,
        hidden=True,
        transformed=False,
        label=row_label,
    ).normalized()
    kept.append(lamp)
    return replace(s, rows=tuple(kept)).normalized()


def restore_all_lamps(state: MapEditsState) -> MapEditsState:
    """Remove all muted map lamps and clear All lights off while preserving edited map pieces."""
    s = state.normalized()
    kept = tuple(r for r in s.rows if r.kind != "lamp")
    sel = s.selected_uid if any(r.uid == s.selected_uid for r in kept) else 0
    return replace(s, all_lights_off=False, rows=kept, selected_uid=sel).normalized()


# ----- DLYMAP01 wire codec (3,904 B @ offset 2,334,784) ---------------------

def pack_map_edit_wire(state: MapEditsState, seq: int = 2) -> bytes:
    """Pack a 3,904-byte seqlocked DLYMAP01 block matching dolly_map_edit_wire.hpp."""
    s = state.normalized()
    even_seq = int(seq) & 0xFFFFFFFE
    flags = 0
    if s.piece_pick_mode:
        flags |= FLAG_PIECE_PICK_MODE
    if s.lamp_pick_mode:
        flags |= FLAG_LAMP_PICK_MODE
    if s.gizmo_enabled:
        flags |= FLAG_GIZMO_ENABLED
    if s.invert_map:
        flags |= FLAG_INVERT_MAP
    if s.all_lights_off:
        flags |= FLAG_ALL_LIGHTS_OFF

    rows = s.rows[:MAX_EDITS]
    sel_idx = s.selected_index()
    if sel_idx >= len(rows):
        sel_idx = -1
    map_hash = hash_map_name(s.map_name)

    buf = bytearray(WIRE_SIZE)
    HEADER_STRUCT.pack_into(
        buf,
        0,
        MAGIC,
        even_seq,
        ABI,
        flags,
        len(rows),
        sel_idx,
        map_hash,
        0, 0, 0, 0, 0, 0, 0, 0,
    )
    offset = HEADER_STRUCT.size
    for idx, r in enumerate(rows):
        row_flags = 0
        if r.hidden:
            row_flags |= ROW_HIDDEN
        if r.transformed:
            row_flags |= ROW_TRANSFORMED
        if idx == sel_idx:
            row_flags |= ROW_SELECTED
        ROW_STRUCT.pack_into(
            buf,
            offset,
            r.piece_key & _MASK64,
            r.uid & _MASK32,
            _kind_code(r.kind),
            row_flags,
            0,
            r.orig_pos[0], r.orig_pos[1], r.orig_pos[2],
            r.orig_size[0], r.orig_size[1], r.orig_size[2],
            r.pos[0], r.pos[1], r.pos[2],
            r.angles[0], r.angles[1], r.angles[2],
            max(SCALE_MIN, min(SCALE_MAX, r.scale)),
            _pack_label(r.label),
        )
        offset += ROW_STRUCT.size
    return bytes(buf)


def unpack_map_edit_wire(buf: bytes | bytearray | memoryview) -> dict[str, Any]:
    """Decode a 3,904-byte DLYMAP01 block matching dolly_map_edit_wire.hpp::decode."""
    if len(buf) < WIRE_SIZE:
        raise ValueError(f"DLYMAP01 buffer too short: expected {WIRE_SIZE}, got {len(buf)}")
    hdr = HEADER_STRUCT.unpack_from(buf, 0)
    magic, seq, abi, flags, count, selected_index, map_hash = hdr[:7]
    if magic != MAGIC or abi != ABI or (seq & 1) != 0 or count > MAX_EDITS:
        raise ValueError("Invalid DLYMAP01 header")
    if selected_index < -1 or (selected_index >= 0 and selected_index >= count):
        raise ValueError("Invalid DLYMAP01 selected_index")

    rows: list[MapPieceEdit] = []
    offset = HEADER_STRUCT.size
    for _ in range(count):
        vals = ROW_STRUCT.unpack_from(buf, offset)
        offset += ROW_STRUCT.size
        piece_key, uid, kind_code, row_flags, _pad = vals[0:5]
        orig_pos = (vals[5], vals[6], vals[7])
        orig_size = (vals[8], vals[9], vals[10])
        pos = (vals[11], vals[12], vals[13])
        angles = (vals[14], vals[15], vals[16])
        scale = vals[17]
        label = _unpack_label(vals[18])
        if (
            piece_key == 0
            or uid == 0
            or kind_code > KIND_LAMP
            or not all(math.isfinite(x) for x in (*orig_pos, *orig_size, *pos, *angles, scale))
            or scale < SCALE_MIN
            or scale > SCALE_MAX
        ):
            raise ValueError("Invalid DLYMAP01 row")
        rows.append(
            MapPieceEdit(
                kind=KINDS[kind_code],
                piece_key=piece_key,
                uid=uid,
                orig_pos=orig_pos,
                orig_size=orig_size,
                pos=pos,
                angles=angles,
                scale=scale,
                hidden=bool(row_flags & ROW_HIDDEN),
                transformed=bool(row_flags & ROW_TRANSFORMED),
                label=label,
            )
        )

    selected_uid = rows[selected_index].uid if selected_index >= 0 else 0
    state = MapEditsState(
        piece_pick_mode=bool(flags & FLAG_PIECE_PICK_MODE),
        lamp_pick_mode=bool(flags & FLAG_LAMP_PICK_MODE),
        gizmo_enabled=bool(flags & FLAG_GIZMO_ENABLED),
        invert_map=bool(flags & FLAG_INVERT_MAP),
        all_lights_off=bool(flags & FLAG_ALL_LIGHTS_OFF),
        selected_uid=selected_uid,
        rows=tuple(rows),
    )
    return {
        "sequence": seq,
        "abi": abi,
        "flags": flags,
        "selected_index": selected_index,
        "map_hash": map_hash,
        "state": state,
    }
