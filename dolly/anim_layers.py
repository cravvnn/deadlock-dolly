"""Animation Layers Core (DLYLAY01, 128 KiB): non-destructive Override / Additive
pose layers with body-region masks, keyable weight curves, Solo > Mute
evaluation, deterministic `key_id` tracking, and Bake-Down / Merge-to-Base.

Mirrors ``native/include/dolly_anim_layers.hpp`` and
``native/src/dolly_anim_layers.cpp`` bit-for-bit so Python previews, DollyBake,
Blender export, and live Stage runtime evaluate identical poses.
"""
from __future__ import annotations

import copy
import math
import struct
from typing import Any

from . import anim_timeline, object_wire, rig_pose

MAGIC = b"DLYLAY01"
ABI = 1
PAGE_OFFSET = 2400256
PAGE_BYTES = 131072
MAX_LAYERS = 128
MAX_LAYERS_PER_CHAR = 8
MAX_WEIGHT_KEYS = 512
MAX_POSE_KEYS = 512
MAX_POSE_ROWS = 6144
NAME_BYTES = 20

LAYER_MODES = ("override", "additive")
LAYER_MASKS = ("full", "upper", "lower", "arms", "head", "face")
LAYER_MASK_LABELS = ("Full", "Upper", "Lower", "Arms", "Head", "Face")

FLAG_ADDITIVE = 1 << 0
FLAG_MUTED = 1 << 1
FLAG_SOLO = 1 << 2
FLAG_LOCKED = 1 << 3
FLAG_ACTIVE = 1 << 4
MASK_SHIFT = 5
MASK_BITS = 0x7 << MASK_SHIFT
FLAGS_VALID = FLAG_ADDITIVE | FLAG_MUTED | FLAG_SOLO | FLAG_LOCKED | FLAG_ACTIVE | MASK_BITS

HEADER = struct.Struct("<8s8I")
LAYER_DESC = struct.Struct("<4If4I20s")
WEIGHT_KEY = struct.Struct("<2fI")
POSE_KEY = struct.Struct("<If3I")
POSE_ROW = struct.Struct("<I3f")

LAYERS_OFFSET = HEADER.size
WEIGHT_KEYS_OFFSET = LAYERS_OFFSET + MAX_LAYERS * LAYER_DESC.size
POSE_KEYS_OFFSET = WEIGHT_KEYS_OFFSET + MAX_WEIGHT_KEYS * WEIGHT_KEY.size
POSE_ROWS_OFFSET = POSE_KEYS_OFFSET + MAX_POSE_KEYS * POSE_KEY.size
BLOCK_BYTES = POSE_ROWS_OFFSET + MAX_POSE_ROWS * POSE_ROW.size

assert HEADER.size == 40 and LAYER_DESC.size == 56 and WEIGHT_KEY.size == 12
assert POSE_KEY.size == 20 and POSE_ROW.size == 16
assert BLOCK_BYTES == 121896 and BLOCK_BYTES <= PAGE_BYTES

_DEG_TO_RAD = math.pi / 180.0
_RAD_TO_DEG = 180.0 / math.pi

_LAYER_FIELDS = frozenset((
    "layer_id", "uid", "name", "mode", "mask", "order", "weight",
    "muted", "solo", "locked", "active", "weight_keys", "pose_keys",
))
_WEIGHT_KEY_FIELDS = frozenset(("time_s", "weight", "easing", "bezier"))
_POSE_KEY_FIELDS = frozenset(("key_id", "time_s", "easing", "pose", "bezier"))

_CONTROL_MASKS = {
    "head_pitch": ("full", "upper", "head"),
    "head_yaw": ("full", "upper", "head"),
    "head_roll": ("full", "upper", "head"),
    "spine_bend": ("full", "upper"),
    "spine_twist": ("full", "upper"),
    "spine_lean": ("full", "upper"),
    "arm_l_raise": ("full", "upper", "arms"),
    "arm_l_swing": ("full", "upper", "arms"),
    "arm_r_raise": ("full", "upper", "arms"),
    "arm_r_swing": ("full", "upper", "arms"),
    "elbow_l": ("full", "upper", "arms"),
    "elbow_r": ("full", "upper", "arms"),
    "leg_l_stride": ("full", "lower"),
    "leg_r_stride": ("full", "lower"),
    "knee_l": ("full", "lower"),
    "knee_r": ("full", "lower"),
}


def _clamp01(v: float) -> float:
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else float(v))


def _lerp(a: float, b: float, u: float) -> float:
    return a + (b - a) * u


def _normalize_q(q: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    x, y, z, w = q
    length = math.sqrt(x * x + y * y + z * z + w * w)
    if length <= 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    return (x / length, y / length, z / length, w / length)


def quat_mul(a: tuple[float, float, float, float],
             b: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return _normalize_q((
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ))


def quat_slerp(a_in: tuple[float, float, float, float],
               b_in: tuple[float, float, float, float],
               u: float) -> tuple[float, float, float, float]:
    u = _clamp01(u)
    a = _normalize_q(a_in)
    b = _normalize_q(b_in)
    d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]
    if d < 0.0:
        d = -d
        b = (-b[0], -b[1], -b[2], -b[3])
    if d > 0.9995:
        return _normalize_q((
            _lerp(a[0], b[0], u), _lerp(a[1], b[1], u),
            _lerp(a[2], b[2], u), _lerp(a[3], b[3], u),
        ))
    theta = math.acos(max(-1.0, min(1.0, d)))
    sin_t = math.sin(theta)
    w0 = math.sin((1.0 - u) * theta) / sin_t
    w1 = math.sin(u * theta) / sin_t
    return _normalize_q((
        a[0] * w0 + b[0] * w1, a[1] * w0 + b[1] * w1,
        a[2] * w0 + b[2] * w1, a[3] * w0 + b[3] * w1,
    ))


def euler_deg_to_quat(pitch_deg: float, yaw_deg: float, roll_deg: float) -> tuple[float, float, float, float]:
    """Source 2 bone rotation convention: roll (+X), pitch (+Y), yaw (+Z)."""
    hp = 0.5 * pitch_deg * _DEG_TO_RAD
    hy = 0.5 * yaw_deg * _DEG_TO_RAD
    hr = 0.5 * roll_deg * _DEG_TO_RAD
    cp, sp = math.cos(hp), math.sin(hp)
    cy, sy = math.cos(hy), math.sin(hy)
    cr, sr = math.cos(hr), math.sin(hr)
    return _normalize_q((
        cy * cp * sr - sy * sp * cr,
        cy * sp * cr + sy * cp * sr,
        sy * cp * cr - cy * sp * sr,
        cy * cp * cr + sy * sp * sr,
    ))


def quat_to_euler_deg(q_in: tuple[float, float, float, float]) -> tuple[float, float, float]:
    qx, qy, qz, qw = _normalize_q(q_in)
    sinr_cosp = 2.0 * (qw * qx + qy * qz)
    cosr_cosp = 1.0 - 2.0 * (qx * qx + qy * qy)
    roll = math.atan2(sinr_cosp, cosr_cosp) * _RAD_TO_DEG

    sinp = 2.0 * (qw * qy - qz * qx)
    if abs(sinp) >= 1.0:
        pitch = math.copysign(90.0, sinp)
    else:
        pitch = math.asin(sinp) * _RAD_TO_DEG

    siny_cosp = 2.0 * (qw * qz + qx * qy)
    cosy_cosp = 1.0 - 2.0 * (qy * qy + qz * qz)
    yaw = math.atan2(siny_cosp, cosy_cosp) * _RAD_TO_DEG
    return (round(pitch, 4) + 0.0, round(yaw, 4) + 0.0, round(roll, 4) + 0.0)


def _finite(v: Any, label: str) -> float:
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v):
        raise ValueError(f"{label} must be a finite number")
    return float(v)


def _uint(v: Any, label: str, *, allow_zero: bool = False) -> int:
    low = 0 if allow_zero else 1
    if isinstance(v, bool) or not isinstance(v, int) or not low <= v <= 0xFFFFFFFF:
        raise ValueError(f"{label} must be a valid 32-bit integer")
    return v


def _validate_weight_key(raw: Any, label: str) -> dict:
    if not isinstance(raw, dict) or not _WEIGHT_KEY_FIELDS.issuperset(raw):
        raise ValueError(f"{label} holds invalid fields")
    t = round(max(0.0, min(anim_timeline.DURATION_MAX, _finite(raw.get("time_s"), f"{label} time"))), 4) + 0.0
    w = round(_clamp01(_finite(raw.get("weight", 1.0), f"{label} weight")), 4) + 0.0
    easing = raw.get("easing", "smooth")
    if easing not in anim_timeline.EASINGS:
        raise ValueError(f"{label} easing must be one of {', '.join(anim_timeline.EASINGS)}")
    out = {"time_s": t, "weight": w, "easing": easing}
    if raw.get("bezier") is not None:
        out["bezier"] = anim_timeline.quantize_bezier(raw["bezier"])
        out["easing"] = "smooth"
    return out


def _validate_pose_key(raw: Any, label: str, fallback_key_id: int) -> dict:
    if not isinstance(raw, dict) or not _POSE_KEY_FIELDS.issuperset(raw):
        raise ValueError(f"{label} holds invalid fields")
    key_id = _uint(raw.get("key_id", fallback_key_id), f"{label} key_id")
    t = round(max(0.0, min(anim_timeline.DURATION_MAX, _finite(raw.get("time_s"), f"{label} time"))), 4) + 0.0
    easing = raw.get("easing", "smooth")
    if easing not in anim_timeline.EASINGS:
        raise ValueError(f"{label} easing must be one of {', '.join(anim_timeline.EASINGS)}")
    pose = anim_timeline.pose_layers(raw.get("pose") or {})
    if rig_pose.row_count(pose) > anim_timeline.MAX_ROWS_PER_KEY:
        raise ValueError(f"{label} pose holds too many rows")
    out = {"key_id": key_id, "time_s": t, "easing": easing, "pose": pose}
    if raw.get("bezier") is not None:
        out["bezier"] = anim_timeline.quantize_bezier(raw["bezier"])
        out["easing"] = "smooth"
    return out


def validate(raw_layers: Any, label: str = "Anim layers") -> list[dict]:
    if not raw_layers:
        return []
    if not isinstance(raw_layers, (list, tuple)):
        raise ValueError(f"{label} must be a list")
    if len(raw_layers) > MAX_LAYERS:
        raise ValueError(f"{label} holds at most {MAX_LAYERS} layers")
    seen_ids: set[int] = set()
    per_char: dict[int, int] = {}
    total_wkeys = 0
    total_pkeys = 0
    total_rows = 0
    validated: list[dict] = []
    for idx, item in enumerate(raw_layers):
        l_label = f"{label} layer {idx}"
        if not isinstance(item, dict) or not _LAYER_FIELDS.issuperset(item):
            raise ValueError(f"{l_label} holds invalid fields")
        layer_id = _uint(item.get("layer_id", idx + 1), f"{l_label} layer_id")
        if layer_id in seen_ids:
            raise ValueError(f"{l_label} duplicates layer_id {layer_id}")
        seen_ids.add(layer_id)
        uid = _uint(item.get("uid"), f"{l_label} uid")
        per_char[uid] = per_char.get(uid, 0) + 1
        if per_char[uid] > MAX_LAYERS_PER_CHAR:
            raise ValueError(f"Character {uid} holds at most {MAX_LAYERS_PER_CHAR} layers")
        name = str(item.get("name") or f"Layer {per_char[uid]}").strip()[:NAME_BYTES - 1] or "Layer"
        mode = item.get("mode", "additive")
        if mode not in LAYER_MODES:
            raise ValueError(f"{l_label} mode must be override or additive")
        mask = item.get("mask", "full")
        if mask not in LAYER_MASKS:
            raise ValueError(f"{l_label} mask must be one of {', '.join(LAYER_MASKS)}")
        order = _uint(item.get("order", idx), f"{l_label} order", allow_zero=True)
        weight = round(_clamp01(_finite(item.get("weight", 1.0), f"{l_label} weight")), 4) + 0.0
        muted = bool(item.get("muted", False))
        solo = bool(item.get("solo", False))
        locked = bool(item.get("locked", False))
        active = bool(item.get("active", False))

        raw_wk = item.get("weight_keys") or []
        if not isinstance(raw_wk, (list, tuple)):
            raise ValueError(f"{l_label} weight_keys must be a list")
        wkeys = sorted(
            (_validate_weight_key(wk, f"{l_label} weight_key {wi}") for wi, wk in enumerate(raw_wk)),
            key=lambda k: k["time_s"],
        )
        total_wkeys += len(wkeys)
        if total_wkeys > MAX_WEIGHT_KEYS:
            raise ValueError(f"{label} exceeds {MAX_WEIGHT_KEYS} weight keys")

        raw_pk = item.get("pose_keys") or []
        if not isinstance(raw_pk, (list, tuple)):
            raise ValueError(f"{l_label} pose_keys must be a list")
        pkeys = sorted(
            (_validate_pose_key(pk, f"{l_label} pose_key {pi}", pi + 1) for pi, pk in enumerate(raw_pk)),
            key=lambda k: k["time_s"],
        )
        total_pkeys += len(pkeys)
        if total_pkeys > MAX_POSE_KEYS:
            raise ValueError(f"{label} exceeds {MAX_POSE_KEYS} pose keys")
        for pk in pkeys:
            total_rows += rig_pose.row_count(pk["pose"])
        if total_rows > MAX_POSE_ROWS:
            raise ValueError(f"{label} exceeds {MAX_POSE_ROWS} pose rows")

        entry: dict[str, Any] = {
            "layer_id": layer_id,
            "uid": uid,
            "name": name,
            "mode": mode,
            "mask": mask,
            "order": order,
            "weight": weight,
        }
        if muted:
            entry["muted"] = True
        if solo:
            entry["solo"] = True
        if locked:
            entry["locked"] = True
        if active:
            entry["active"] = True
        if wkeys:
            entry["weight_keys"] = wkeys
        if pkeys:
            entry["pose_keys"] = pkeys
        validated.append(entry)

    # Enforce at most one active layer per character.
    seen_active: set[int] = set()
    for layer in validated:
        if layer.get("active"):
            uid = layer["uid"]
            if uid in seen_active:
                layer.pop("active", None)
            else:
                seen_active.add(uid)
    validated.sort(key=lambda l: (l["uid"], l["order"], l["layer_id"]))
    return validated


def _pack_easing(item: dict) -> int:
    if item.get("bezier") is not None:
        return anim_timeline.pack_bezier(item["bezier"])
    return anim_timeline.EASINGS.index(item.get("easing", "smooth"))


def _unpack_easing(word: int) -> tuple[str, list[float] | None]:
    handles = anim_timeline.unpack_bezier(word)
    if handles is not None:
        return "smooth", handles
    preset = word & 0x3
    if preset >= len(anim_timeline.EASINGS):
        preset = 1
    return anim_timeline.EASINGS[preset], None


def _pose_to_wire_rows(pose: dict) -> list[tuple[int, float, float, float]]:
    if not pose:
        return []
    return list(rig_pose.wire_rows(rig_pose.validate(pose)))


def pack(sequence: int, layers: list[dict] | None) -> bytes:
    """Pack validated animation layers into the 128 KiB DLYLAY01 wire block."""
    items = validate(layers or [])
    buf = bytearray(PAGE_BYTES)
    wk_idx = 0
    pk_idx = 0
    row_idx = 0

    for li, layer in enumerate(items):
        flags = (LAYER_MASKS.index(layer["mask"]) << MASK_SHIFT)
        if layer["mode"] == "additive":
            flags |= FLAG_ADDITIVE
        if layer.get("muted"):
            flags |= FLAG_MUTED
        if layer.get("solo"):
            flags |= FLAG_SOLO
        if layer.get("locked"):
            flags |= FLAG_LOCKED
        if layer.get("active"):
            flags |= FLAG_ACTIVE

        first_wk = wk_idx
        wkeys = layer.get("weight_keys") or []
        for wk in wkeys:
            WEIGHT_KEY.pack_into(
                buf, WEIGHT_KEYS_OFFSET + wk_idx * WEIGHT_KEY.size,
                float(wk["time_s"]), float(wk["weight"]), _pack_easing(wk),
            )
            wk_idx += 1

        first_pk = pk_idx
        pkeys = layer.get("pose_keys") or []
        for pk in pkeys:
            rows = _pose_to_wire_rows(pk["pose"])
            first_row = row_idx
            for key, v0, v1, v2 in rows:
                POSE_ROW.pack_into(
                    buf, POSE_ROWS_OFFSET + row_idx * POSE_ROW.size,
                    key, float(v0), float(v1), float(v2),
                )
                row_idx += 1
            POSE_KEY.pack_into(
                buf, POSE_KEYS_OFFSET + pk_idx * POSE_KEY.size,
                int(pk["key_id"]), float(pk["time_s"]), _pack_easing(pk),
                first_row, len(rows),
            )
            pk_idx += 1

        name_raw = layer["name"].encode("utf-8", errors="ignore")[:NAME_BYTES - 1]
        LAYER_DESC.pack_into(
            buf, LAYERS_OFFSET + li * LAYER_DESC.size,
            int(layer["layer_id"]), int(layer["uid"]), flags, int(layer["order"]),
            float(layer["weight"]), first_wk, len(wkeys), first_pk, len(pkeys),
            name_raw,
        )

    HEADER.pack_into(
        buf, 0, MAGIC, int(sequence) & 0xFFFFFFFF, ABI, 0,
        len(items), wk_idx, pk_idx, row_idx, 0,
    )
    return bytes(buf)


def unpack(data: bytes) -> dict:
    """Decode a DLYLAY01 block back into validated Python dicts."""
    if len(data) < BLOCK_BYTES:
        raise ValueError("DLYLAY01 block is truncated")
    magic, sequence, abi, _flags, layer_count, wk_count, pk_count, row_count, _res = (
        HEADER.unpack_from(data, 0)
    )
    if magic != MAGIC or abi != ABI:
        raise ValueError("Invalid DLYLAY01 header")
    if (layer_count > MAX_LAYERS or wk_count > MAX_WEIGHT_KEYS
            or pk_count > MAX_POSE_KEYS or row_count > MAX_POSE_ROWS):
        raise ValueError("DLYLAY01 counts out of range")

    layers: list[dict] = []
    for li in range(layer_count):
        (layer_id, uid, lflags, order, weight, first_wk, n_wk, first_pk, n_pk,
         name_raw) = LAYER_DESC.unpack_from(data, LAYERS_OFFSET + li * LAYER_DESC.size)
        name = name_raw.split(b"\0", 1)[0].decode("utf-8", errors="replace") or "Layer"
        mask_idx = (lflags & MASK_BITS) >> MASK_SHIFT
        mask = LAYER_MASKS[mask_idx] if mask_idx < len(LAYER_MASKS) else "full"

        wkeys = []
        for wi in range(n_wk):
            t, w, eword = WEIGHT_KEY.unpack_from(
                data, WEIGHT_KEYS_OFFSET + (first_wk + wi) * WEIGHT_KEY.size
            )
            easing, bezier = _unpack_easing(eword)
            wk_dict: dict[str, Any] = {"time_s": round(t, 4), "weight": round(w, 4), "easing": easing}
            if bezier is not None:
                wk_dict["bezier"] = bezier
            wkeys.append(wk_dict)

        pkeys = []
        for pi in range(n_pk):
            key_id, t, eword, first_r, n_r = POSE_KEY.unpack_from(
                data, POSE_KEYS_OFFSET + (first_pk + pi) * POSE_KEY.size
            )
            easing, bezier = _unpack_easing(eword)
            rig_buf = bytearray(object_wire.SCENE_RIG.size)
            object_wire.SCENE_RIG_HEADER.pack_into(
                rig_buf, 0, object_wire.SCENE_RIG_MAGIC, 2, object_wire.SCENE_RIG_ABI, n_r, 0
            )
            for ri in range(n_r):
                rkey, v0, v1, v2 = POSE_ROW.unpack_from(
                    data, POSE_ROWS_OFFSET + (first_r + ri) * POSE_ROW.size
                )
                object_wire.SCENE_RIG_ROW.pack_into(
                    rig_buf, object_wire.SCENE_RIG_HEADER.size + ri * object_wire.SCENE_RIG_ROW.size,
                    1, rkey, v0, v1, v2,
                )
            decoded = (object_wire.unpack_rig(bytes(rig_buf)) or {}).get("poses", {}) if n_r else {}
            pk_dict: dict[str, Any] = {
                "key_id": key_id,
                "time_s": round(t, 4),
                "easing": easing,
                "pose": rig_pose.validate(decoded.get(1, {})),
            }
            if bezier is not None:
                pk_dict["bezier"] = bezier
            pkeys.append(pk_dict)

        entry: dict[str, Any] = {
            "layer_id": layer_id,
            "uid": uid,
            "name": name,
            "mode": "additive" if (lflags & FLAG_ADDITIVE) else "override",
            "mask": mask,
            "order": order,
            "weight": round(weight, 4),
        }
        if lflags & FLAG_MUTED:
            entry["muted"] = True
        if lflags & FLAG_SOLO:
            entry["solo"] = True
        if lflags & FLAG_LOCKED:
            entry["locked"] = True
        if lflags & FLAG_ACTIVE:
            entry["active"] = True
        if wkeys:
            entry["weight_keys"] = wkeys
        if pkeys:
            entry["pose_keys"] = pkeys
        layers.append(entry)

    return {"sequence": sequence, "layers": validate(layers)}


def _eval_key_u(key: dict, u: float) -> float:
    if key.get("bezier") is not None:
        return anim_timeline.bezier_ease(key["bezier"], u)
    return anim_timeline.ease(key.get("easing", "smooth"), u)


def evaluate_layer_weight(layer: dict, time_s: float) -> float:
    base_w = _clamp01(float(layer.get("weight", 1.0)))
    wkeys = layer.get("weight_keys") or []
    if not wkeys:
        return base_w
    if time_s <= wkeys[0]["time_s"]:
        return _clamp01(base_w * float(wkeys[0]["weight"]))
    if time_s >= wkeys[-1]["time_s"]:
        return _clamp01(base_w * float(wkeys[-1]["weight"]))
    for i in range(len(wkeys) - 1):
        a, b = wkeys[i], wkeys[i + 1]
        if a["time_s"] <= time_s <= b["time_s"]:
            span = b["time_s"] - a["time_s"]
            u = _eval_key_u(a, (time_s - a["time_s"]) / span) if span > 1e-7 else 0.0
            return _clamp01(base_w * _lerp(float(a["weight"]), float(b["weight"]), u))
    return base_w


def _interpolate_pose(a: dict, b: dict, u: float) -> dict:
    out: dict[str, Any] = {}
    ctrl_names = set((a.get("controls") or {}).keys()) | set((b.get("controls") or {}).keys())
    if ctrl_names:
        ctrls = {}
        for name in ctrl_names:
            va = float((a.get("controls") or {}).get(name, 0.0))
            vb = float((b.get("controls") or {}).get(name, 0.0))
            val = _lerp(va, vb, u)
            if abs(val) > 1e-4:
                ctrls[name] = round(val, 4) + 0.0
        if ctrls:
            out["controls"] = ctrls

    for grp in rig_pose.DETAIL_GROUPS:
        da = a.get(grp) or {}
        db = b.get(grp) or {}
        names = set(da.keys()) | set(db.keys())
        if names:
            merged = {}
            for name in names:
                val = int(round(_lerp(float(da.get(name, 0)), float(db.get(name, 0)), u)))
                if val != 0:
                    merged[name] = val
            if merged:
                out[grp] = merged

    for rf in rig_pose.ROOT_FIELDS:
        ra = a.get(rf) or [0.0, 0.0, 0.0]
        rb = b.get(rf) or [0.0, 0.0, 0.0]
        if rf in a or rf in b:
            rv = [round(_lerp(float(ra[i]), float(rb[i]), u), 4) + 0.0 for i in range(3)]
            if any(abs(v) > 1e-4 for v in rv):
                out[rf] = rv

    ba = a.get("bones") or {}
    bb = b.get("bones") or {}
    bone_keys = set(ba.keys()) | set(bb.keys())
    if bone_keys:
        bones = {}
        for bk in bone_keys:
            ea = ba.get(bk, (0.0, 0.0, 0.0))
            eb = bb.get(bk, (0.0, 0.0, 0.0))
            qa = euler_deg_to_quat(float(ea[0]), float(ea[1]), float(ea[2]))
            qb = euler_deg_to_quat(float(eb[0]), float(eb[1]), float(eb[2]))
            p, y, r = quat_to_euler_deg(quat_slerp(qa, qb, u))
            if abs(p) > 1e-4 or abs(y) > 1e-4 or abs(r) > 1e-4:
                bones[bk] = [p, y, r]
        if bones:
            out["bones"] = bones

    return rig_pose.validate(out)


def evaluate_layer_pose(layer: dict, time_s: float) -> dict | None:
    pkeys = layer.get("pose_keys") or []
    if not pkeys:
        return None
    if time_s <= pkeys[0]["time_s"]:
        return copy.deepcopy(pkeys[0]["pose"])
    if time_s >= pkeys[-1]["time_s"]:
        return copy.deepcopy(pkeys[-1]["pose"])
    for i in range(len(pkeys) - 1):
        a, b = pkeys[i], pkeys[i + 1]
        if a["time_s"] <= time_s <= b["time_s"]:
            span = b["time_s"] - a["time_s"]
            u = _eval_key_u(a, (time_s - a["time_s"]) / span) if span > 1e-7 else 0.0
            return _interpolate_pose(a["pose"], b["pose"], u)
    return copy.deepcopy(pkeys[-1]["pose"])


def _mask_allows_group(mask: str, group: str) -> bool:
    if mask == "full":
        return True
    if group == "hands":
        return mask in ("upper", "arms")
    if group in ("face", "face_expr", "face_lr"):
        return mask in ("upper", "head", "face")
    if group == "extras":
        return mask == "upper"
    return False


def _compose_single_layer(acc: dict, lp: dict, mode: str, mask: str, w: float,
                          bone_mask_fn=None) -> dict:
    additive = (mode == "additive")
    res = copy.deepcopy(acc)

    # Quick controls
    src_c = lp.get("controls") or {}
    dst_c = dict(res.get("controls") or {})
    for name in set(src_c.keys()) | set(dst_c.keys()):
        allowed = _CONTROL_MASKS.get(name, ("full",))
        if mask not in allowed:
            continue
        a = float(dst_c.get(name, 0.0))
        b = float(src_c.get(name, 0.0))
        val = (a + b * w) if additive else _lerp(a, b, w)
        low, high = rig_pose.CONTROL_RANGES[name]
        val = max(low, min(high, val))
        if abs(val) > 1e-4:
            dst_c[name] = round(val, 4) + 0.0
        else:
            dst_c.pop(name, None)
    if dst_c:
        res["controls"] = dst_c
    else:
        res.pop("controls", None)

    # Details (hands, face, extras, face_expr, face_lr)
    for grp in rig_pose.DETAIL_GROUPS:
        if not _mask_allows_group(mask, grp):
            continue
        src_d = lp.get(grp) or {}
        dst_d = dict(res.get(grp) or {})
        for name in set(src_d.keys()) | set(dst_d.keys()):
            a = float(dst_d.get(name, 0))
            b = float(src_d.get(name, 0))
            val = (a + b * w) if additive else _lerp(a, b, w)
            low, high = rig_pose.DETAIL_RANGES[name]
            ival = int(round(max(low, min(high, val))))
            if ival != 0:
                dst_d[name] = ival
            else:
                dst_d.pop(name, None)
        if dst_d:
            res[grp] = dst_d
        else:
            res.pop(grp, None)

    # Root pos & rot
    if mask in ("full", "lower"):
        for rf, limit in (("root_pos", rig_pose.ROOT_POS_LIMIT), ("root_rot", rig_pose.ROOT_ROT_LIMIT)):
            if rf in lp or rf in res:
                ra = res.get(rf) or [0.0, 0.0, 0.0]
                rb = lp.get(rf) or [0.0, 0.0, 0.0]
                rv = []
                for i in range(3):
                    v = (float(ra[i]) + float(rb[i]) * w) if additive else _lerp(float(ra[i]), float(rb[i]), w)
                    rv.append(round(max(-limit, min(limit, v)), 4) + 0.0)
                if any(abs(v) > 1e-4 for v in rv):
                    res[rf] = rv
                else:
                    res.pop(rf, None)

    # Bone overrides (SO(3) slerp / quaternion composition)
    if mask != "face":
        src_b = lp.get("bones") or {}
        dst_b = dict(res.get("bones") or {})
        for bk, eb in src_b.items():
            if bone_mask_fn is not None and not bone_mask_fn(mask, bk):
                continue
            ea = dst_b.get(bk, (0.0, 0.0, 0.0))
            qa = euler_deg_to_quat(float(ea[0]), float(ea[1]), float(ea[2]))
            qb = euler_deg_to_quat(float(eb[0]), float(eb[1]), float(eb[2]))
            if additive:
                qd = quat_slerp((0.0, 0.0, 0.0, 1.0), qb, w)
                qr = quat_mul(qa, qd)
            else:
                qr = quat_slerp(qa, qb, w)
            p, y, r = quat_to_euler_deg(qr)
            if abs(p) > 1e-4 or abs(y) > 1e-4 or abs(r) > 1e-4:
                dst_b[bk] = [p, y, r]
            else:
                dst_b.pop(bk, None)
        if dst_b:
            res["bones"] = dst_b
        else:
            res.pop("bones", None)

    return rig_pose.validate(res, max_bones=max(rig_pose.MAX_BONES_PER_OBJECT, len(res.get("bones") or ())))


def evaluate_stack(layers: list[dict] | None, uid: int, time_s: float,
                   base_pose: dict | None, *, bone_mask_fn=None) -> dict:
    """Evaluate all non-muted layers for `uid` onto `base_pose` at `time_s`,
    honoring Solo > Mute, order, Override/Additive, masks, and weight curves."""
    base = base_pose or {}
    acc = rig_pose.validate(base, max_bones=max(rig_pose.MAX_BONES_PER_OBJECT, len(base.get("bones") or ())))
    if not layers:
        return acc
    char_layers = [l for l in layers if l["uid"] == uid]
    char_layers.sort(key=lambda l: (l.get("order", 0), l["layer_id"]))
    any_solo = any(not l.get("muted") and l.get("solo") for l in char_layers)
    for layer in char_layers:
        if layer.get("muted"):
            continue
        if any_solo and not layer.get("solo"):
            continue
        w = evaluate_layer_weight(layer, time_s)
        if w <= 1e-5:
            continue
        lp = evaluate_layer_pose(layer, time_s)
        if lp is None:
            continue
        acc = _compose_single_layer(acc, lp, layer["mode"], layer["mask"], w, bone_mask_fn=bone_mask_fn)
    return acc


def next_layer_id(layers: list[dict]) -> int:
    return max((int(l["layer_id"]) for l in layers), default=0) + 1


def next_key_id(layer: dict) -> int:
    return max((int(k["key_id"]) for k in layer.get("pose_keys") or ()), default=0) + 1


def add_layer(layers: list[dict], uid: int, *, name: str | None = None,
              mode: str = "additive", mask: str = "full",
              select: bool = True) -> tuple[list[dict], int]:
    items = copy.deepcopy(validate(layers))
    char_layers = [l for l in items if l["uid"] == uid]
    if len(char_layers) >= MAX_LAYERS_PER_CHAR:
        raise ValueError(f"At most {MAX_LAYERS_PER_CHAR} layers per character")
    lid = next_layer_id(items)
    if select:
        for l in items:
            if l["uid"] == uid:
                l.pop("active", None)
    order = max((int(l.get("order", 0)) for l in char_layers), default=-1) + 1
    entry: dict[str, Any] = {
        "layer_id": lid,
        "uid": uid,
        "name": (name or f"Layer {len(char_layers) + 1}")[:NAME_BYTES - 1],
        "mode": mode,
        "mask": mask,
        "order": order,
        "weight": 1.0,
    }
    if select:
        entry["active"] = True
    items.append(entry)
    return validate(items), lid


def bake_layer_down(layers: list[dict], base_poses: list[dict], uid: int,
                    layer_id: int) -> tuple[list[dict], list[dict]]:
    """Bake `layer_id` into the layer directly beneath it (or Base `poses` if
    it is the bottom layer) at the union of both layers' key times, preserving
    visually identical motion."""
    items = copy.deepcopy(validate(layers))
    char_layers = [l for l in items if l["uid"] == uid]
    char_layers.sort(key=lambda l: (l.get("order", 0), l["layer_id"]))
    pos = next((i for i, l in enumerate(char_layers) if l["layer_id"] == layer_id), -1)
    if pos < 0:
        raise ValueError(f"Layer {layer_id} not found for uid {uid}")
    top = char_layers[pos]
    new_base = copy.deepcopy(base_poses)

    if pos == 0:
        # Bake into Base pose track.
        char_base = [k for k in new_base if k["uid"] == uid]
        other_base = [k for k in new_base if k["uid"] != uid]
        times = sorted({round(k["time_s"], 4) for k in char_base}
                       | {round(k["time_s"], 4) for k in top.get("pose_keys") or ()}
                       | {round(k["time_s"], 4) for k in top.get("weight_keys") or ()})
        if not times:
            times = [0.0]
        base_by_t = {round(k["time_s"], 4): k for k in char_base}
        baked_keys = []
        for t in times:
            base_p = anim_timeline.evaluate_pose({"poses": char_base}, uid, t) or {}
            w = evaluate_layer_weight(top, t) if not top.get("muted") else 0.0
            lp = evaluate_layer_pose(top, t)
            merged = (
                _compose_single_layer(base_p, lp, top["mode"], top["mask"], w)
                if (lp is not None and w > 1e-5) else base_p
            )
            orig = base_by_t.get(t)
            entry = {
                "uid": uid,
                "time_s": t,
                "easing": orig["easing"] if orig else "smooth",
                "pose": merged,
            }
            if orig and orig.get("cloth") is not None:
                entry["cloth"] = copy.deepcopy(orig["cloth"])
            if orig and orig.get("bezier") is not None:
                entry["bezier"] = list(orig["bezier"])
            baked_keys.append(entry)
        new_base = other_base + baked_keys
    else:
        below = char_layers[pos - 1]
        times = sorted({round(k["time_s"], 4) for k in below.get("pose_keys") or ()}
                       | {round(k["time_s"], 4) for k in top.get("pose_keys") or ()}
                       | {round(k["time_s"], 4) for k in top.get("weight_keys") or ()})
        if not times:
            times = [0.0]
        below_by_t = {round(k["time_s"], 4): k for k in below.get("pose_keys") or ()}
        kid = next_key_id(below)
        baked_pkeys = []
        for t in times:
            below_p = evaluate_layer_pose(below, t) or {}
            w = evaluate_layer_weight(top, t) if not top.get("muted") else 0.0
            lp = evaluate_layer_pose(top, t)
            merged = (
                _compose_single_layer(below_p, lp, top["mode"], top["mask"], w)
                if (lp is not None and w > 1e-5) else below_p
            )
            orig = below_by_t.get(t)
            pk = {
                "key_id": orig["key_id"] if orig else kid,
                "time_s": t,
                "easing": orig["easing"] if orig else "smooth",
                "pose": merged,
            }
            if not orig:
                kid += 1
            if orig and orig.get("bezier") is not None:
                pk["bezier"] = list(orig["bezier"])
            baked_pkeys.append(pk)
        below["pose_keys"] = baked_pkeys
        if top.get("active"):
            below["active"] = True

    remaining = [l for l in items if l["layer_id"] != layer_id]
    return validate(remaining), new_base


def merge_all_to_base(layers: list[dict], base_poses: list[dict],
                      uid: int) -> tuple[list[dict], list[dict]]:
    """Collapse all layers for `uid` into the Base pose track."""
    items = copy.deepcopy(validate(layers))
    char_layers = [l for l in items if l["uid"] == uid]
    if not char_layers:
        return items, copy.deepcopy(base_poses)
    new_base = copy.deepcopy(base_poses)
    char_base = [k for k in new_base if k["uid"] == uid]
    other_base = [k for k in new_base if k["uid"] != uid]
    times_set = {round(k["time_s"], 4) for k in char_base}
    for l in char_layers:
        times_set.update(round(k["time_s"], 4) for k in l.get("pose_keys") or ())
        times_set.update(round(k["time_s"], 4) for k in l.get("weight_keys") or ())
    times = sorted(times_set) or [0.0]
    base_by_t = {round(k["time_s"], 4): k for k in char_base}
    baked = []
    for t in times:
        base_p = anim_timeline.evaluate_pose({"poses": char_base}, uid, t) or {}
        final_p = evaluate_stack(char_layers, uid, t, base_p)
        orig = base_by_t.get(t)
        entry = {
            "uid": uid,
            "time_s": t,
            "easing": orig["easing"] if orig else "smooth",
            "pose": final_p,
        }
        if orig and orig.get("cloth") is not None:
            entry["cloth"] = copy.deepcopy(orig["cloth"])
        if orig and orig.get("bezier") is not None:
            entry["bezier"] = list(orig["bezier"])
        baked.append(entry)
    remaining = [l for l in items if l["uid"] != uid]
    return validate(remaining), other_base + baked
