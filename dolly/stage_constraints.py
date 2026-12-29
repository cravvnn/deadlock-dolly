"""Stage Constraints: keyframable bone & object constraints, 1-Click Prop
Hand-Off, Bake-to-Keys, and the additive DLYCON01 shared-memory page.

A constraint drives a placed object (``slave_uid``) from a target object
(``target_uid``, or ``0`` for world space) and optional target anchor
(``origin``, ``pelvis``, ``chest``, ``head``, ``hand_l``, ``hand_r``,
``muzzle``, or a named bone via ``target_anchor="bone"`` and ``target_bone``).

Supported constraint kinds:
  - ``parent``: drives position and rotation.
  - ``point``:  drives position only.
  - ``orient``: drives rotation only.
  - ``aim``:    rotates ``slave_uid`` so +X aims at the target position (Z-up).

Constraints are stored as the optional ``"constraints"`` list of
``Project.anim_timeline`` (omitted while empty so older projects keep their
bytes unchanged) and replicate in Stage Collab under the additive
``anim_con:<id>`` CRDT namespace.

``pack`` writes the seqlocked ``DLYCON01`` block into its own 16 KiB additive
extension page appended strictly after ``DLYFX002``
(``object_wire.SCENE_FX_CP_MAPPING_BYTES`` = 2,314,240), so no existing
shared-memory offset shifts::

    header     <8s6I>        magic "DLYCON01", sequence, abi=1, flags=0,
                             constraint_count (0..64), key_count (0..512),
                             reserved=0  (32 bytes)
    constraint <8I7f48s>     id, slave_uid, target_uid, kind, target_anchor,
                             flags (bit0=maintain_offset, bit1=muted),
                             first_key, key_count, influence,
                             offset_pos[3], offset_rot[3],
                             char target_bone[48]  (108 bytes x 64 = 6,912)
    key        <2fI>         time_s, influence, easing  (12 bytes x 512 = 6,144)
    total      32 + 6,912 + 6,144 = 13,088 bytes (fits 16,384-byte page)
"""
from __future__ import annotations

import copy
from dataclasses import dataclass
import heapq
import math
import struct
from typing import Callable, Mapping, Sequence

MAGIC = b"DLYCON01"
ABI = 1
MAX_CONSTRAINTS = 64
MAX_INFLUENCE_KEYS = 512
BONE_NAME_BYTES = 48
MAX_BONE_NAME_BYTES = BONE_NAME_BYTES - 1

OFFSET = 2314240
PAGE_BYTES = 16384

KINDS = ("parent", "point", "orient", "aim")
KIND_LABELS = ("Parent", "Point", "Orient", "Aim")

ANCHORS = ("origin", "pelvis", "chest", "head", "hand_l", "hand_r", "muzzle", "bone")
ANCHOR_LABELS = ("Origin", "Pelvis", "Chest", "Head", "Hand L", "Hand R", "Muzzle", "Bone")

EASINGS = ("linear", "smooth", "step")
DEFAULT_EASING = "linear"

FLAG_MAINTAIN_OFFSET = 1 << 0
FLAG_MUTED = 1 << 1
VALID_FLAGS_MASK = FLAG_MAINTAIN_OFFSET | FLAG_MUTED

TIME_RANGE = (0.0, 300.0)
INFLUENCE_RANGE = (0.0, 1.0)
POSITION_LIMIT = 1_000_000.0
ANGLE_LIMIT = 3600.0
SAME_TIME = 1e-4

HEADER = struct.Struct("<8s6I")
CONSTRAINT = struct.Struct(f"<8I7f{BONE_NAME_BYTES}s")
INFLUENCE_KEY = struct.Struct("<2fI")
CONSTRAINTS_OFFSET = HEADER.size
KEYS_OFFSET = CONSTRAINTS_OFFSET + MAX_CONSTRAINTS * CONSTRAINT.size
BLOCK_BYTES = KEYS_OFFSET + MAX_INFLUENCE_KEYS * INFLUENCE_KEY.size
assert HEADER.size == 32 and CONSTRAINT.size == 108 and INFLUENCE_KEY.size == 12
assert BLOCK_BYTES == 13088 and BLOCK_BYTES <= PAGE_BYTES

_CONSTRAINT_FIELDS = (
    "id",
    "slave_uid",
    "target_uid",
    "kind",
    "target_anchor",
    "target_bone",
    "influence",
    "maintain_offset",
    "offset_pos",
    "offset_rot",
    "muted",
    "influence_keys",
)
_KEY_FIELDS = ("time_s", "influence", "easing")

_DEG_TO_RAD = math.pi / 180.0
_RAD_TO_DEG = 180.0 / math.pi


def _quat_normalize(q: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    x, y, z, w = q
    norm = math.sqrt(x * x + y * y + z * z + w * w)
    if norm <= 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    inv = 1.0 / norm
    return (x * inv, y * inv, z * inv, w * inv)


def _quat_conj(q: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    return (-q[0], -q[1], -q[2], q[3])


def _quat_mul(
    a: tuple[float, float, float, float],
    b: tuple[float, float, float, float],
) -> tuple[float, float, float, float]:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return _quat_normalize((
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ))


def _quat_axis_angle(axis: tuple[float, float, float], radians: float) -> tuple[float, float, float, float]:
    half = 0.5 * radians
    s = math.sin(half)
    c = math.cos(half)
    return (axis[0] * s, axis[1] * s, axis[2] * s, c)


def angles_to_quat(angles: Sequence[float]) -> tuple[float, float, float, float]:
    pitch = float(angles[0]) * _DEG_TO_RAD
    yaw = float(angles[1]) * _DEG_TO_RAD
    roll = float(angles[2]) * _DEG_TO_RAD
    q_roll = _quat_axis_angle((1.0, 0.0, 0.0), roll)
    q_pitch = _quat_axis_angle((0.0, 1.0, 0.0), pitch)
    q_yaw = _quat_axis_angle((0.0, 0.0, 1.0), yaw)
    return _quat_mul(q_yaw, _quat_mul(q_pitch, q_roll))


def quat_to_angles(q: tuple[float, float, float, float]) -> list[float]:
    x, y, z, w = _quat_normalize(q)
    roll = math.atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y))
    sin_pitch = max(-1.0, min(1.0, 2.0 * (w * y - z * x)))
    pitch = math.asin(sin_pitch)
    yaw = math.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z))
    return [pitch * _RAD_TO_DEG, yaw * _RAD_TO_DEG, roll * _RAD_TO_DEG]


def quat_rotate(q: tuple[float, float, float, float], v: Sequence[float]) -> list[float]:
    ux, uy, uz, w = _quat_normalize(q)
    vx, vy, vz = float(v[0]), float(v[1]), float(v[2])
    tx = 2.0 * (uy * vz - uz * vy)
    ty = 2.0 * (uz * vx - ux * vz)
    tz = 2.0 * (ux * vy - uy * vx)
    return [
        vx + w * tx + (uy * tz - uz * ty),
        vy + w * ty + (uz * tx - ux * tz),
        vz + w * tz + (ux * ty - uy * tx),
    ]


def quat_slerp(
    a: tuple[float, float, float, float],
    b: tuple[float, float, float, float],
    t: float,
) -> tuple[float, float, float, float]:
    u = max(0.0, min(1.0, float(t)))
    ax, ay, az, aw = _quat_normalize(a)
    bx, by, bz, bw = _quat_normalize(b)
    dot = ax * bx + ay * by + az * bz + aw * bw
    if dot < 0.0:
        bx, by, bz, bw = -bx, -by, -bz, -bw
        dot = -dot
    if dot > 0.9995:
        return _quat_normalize((
            ax + (bx - ax) * u,
            ay + (by - ay) * u,
            az + (bz - az) * u,
            aw + (bw - aw) * u,
        ))
    theta_0 = math.acos(max(-1.0, min(1.0, dot)))
    sin_theta_0 = math.sin(theta_0)
    theta = theta_0 * u
    s0 = math.cos(theta) - dot * math.sin(theta) / sin_theta_0
    s1 = math.sin(theta) / sin_theta_0
    return _quat_normalize((
        s0 * ax + s1 * bx,
        s0 * ay + s1 * by,
        s0 * az + s1 * bz,
        s0 * aw + s1 * bw,
    ))


def look_at_quat(origin: Sequence[float], target: Sequence[float]) -> tuple[float, float, float, float]:
    dx = float(target[0]) - float(origin[0])
    dy = float(target[1]) - float(origin[1])
    dz = float(target[2]) - float(origin[2])
    horiz = math.hypot(dx, dy)
    if horiz <= 1e-8 and abs(dz) <= 1e-8:
        return (0.0, 0.0, 0.0, 1.0)
    yaw = math.atan2(dy, dx) * _RAD_TO_DEG
    pitch = -math.atan2(dz, horiz) * _RAD_TO_DEG
    return angles_to_quat((pitch, yaw, 0.0))


def _lerp3(a: Sequence[float], b: Sequence[float], u: float) -> list[float]:
    return [float(a[i]) + (float(b[i]) - float(a[i])) * u for i in range(3)]


def _finite(value, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def _ranged(value, low: float, high: float, label: str) -> float:
    number = _finite(value, label)
    if not low <= number <= high:
        raise ValueError(f"{label} must be between {low:g} and {high:g}")
    return number


def _uint(value, label: str, *, allow_zero: bool = False) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{label} must be an integer")
    low = 0 if allow_zero else 1
    if not low <= value <= 0xFFFFFFFF:
        raise ValueError(f"{label} is out of range")
    return int(value)


def _vec3(value, limit: float, label: str) -> list[float]:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must hold 3 numbers")
    return [round(_ranged(v, -limit, limit, f"{label}[{i}]"), 4) + 0.0 for i, v in enumerate(value)]


def _valid_bone_name(name: str, label: str) -> str:
    if not isinstance(name, str):
        raise ValueError(f"{label} must be text")
    text = name.strip()
    if len(text.encode("ascii", "ignore")) != len(text):
        raise ValueError(f"{label} must be ASCII")
    if len(text) > MAX_BONE_NAME_BYTES:
        raise ValueError(f"{label} must be at most {MAX_BONE_NAME_BYTES} bytes")
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError(f"{label} holds control characters")
    return text


def _validate_influence_key(value, label: str) -> dict:
    if not isinstance(value, Mapping):
        raise ValueError(f"{label} must be an object")
    extra = set(value) - set(_KEY_FIELDS)
    if extra:
        raise ValueError(f"{label} has unknown fields: {sorted(extra)}")
    time_s = round(_ranged(value.get("time_s"), *TIME_RANGE, f"{label} time_s"), 4) + 0.0
    influence = round(_ranged(value.get("influence"), *INFLUENCE_RANGE, f"{label} influence"), 4) + 0.0
    easing = value.get("easing", DEFAULT_EASING)
    if easing not in EASINGS:
        raise ValueError(f"{label} easing must be one of {EASINGS}")
    return {"time_s": time_s, "influence": influence, "easing": easing}


def _validate_constraint(value, label: str) -> dict:
    if not isinstance(value, Mapping):
        raise ValueError(f"{label} must be an object")
    extra = set(value) - set(_CONSTRAINT_FIELDS)
    if extra:
        raise ValueError(f"{label} has unknown fields: {sorted(extra)}")
    cid = _uint(value.get("id"), f"{label} id", allow_zero=False)
    slave_uid = _uint(value.get("slave_uid"), f"{label} slave_uid", allow_zero=False)
    target_uid = _uint(value.get("target_uid", 0), f"{label} target_uid", allow_zero=True)
    kind = value.get("kind", "parent")
    if kind not in KINDS:
        raise ValueError(f"{label} kind must be one of {KINDS}")

    raw_anchor = value.get("target_anchor", "origin")
    raw_bone = value.get("target_bone", "")
    if not isinstance(raw_anchor, str) or not raw_anchor.strip():
        raise ValueError(f"{label} target_anchor must be a non-empty string")
    anchor_str = raw_anchor.strip()
    if anchor_str in ANCHORS:
        target_anchor = anchor_str
        target_bone = _valid_bone_name(raw_bone, f"{label} target_bone") if target_anchor == "bone" else ""
    else:
        target_anchor = "bone"
        target_bone = _valid_bone_name(anchor_str, f"{label} target_bone")
    if target_anchor == "bone" and not target_bone:
        raise ValueError(f"{label} target_bone is required when target_anchor is 'bone'")
    if target_uid == 0 and target_anchor != "origin":
        raise ValueError(f"{label} world target (target_uid=0) must use target_anchor='origin'")

    influence = round(_ranged(value.get("influence", 1.0), *INFLUENCE_RANGE, f"{label} influence"), 4) + 0.0
    maintain_offset = bool(value.get("maintain_offset", True))
    muted = bool(value.get("muted", False))
    offset_pos = _vec3(value.get("offset_pos", [0.0, 0.0, 0.0]), POSITION_LIMIT, f"{label} offset_pos")
    offset_rot = _vec3(value.get("offset_rot", [0.0, 0.0, 0.0]), ANGLE_LIMIT, f"{label} offset_rot")

    raw_keys = value.get("influence_keys", [])
    if not isinstance(raw_keys, (list, tuple)):
        raise ValueError(f"{label} influence_keys must be a list")
    keys = [_validate_influence_key(k, f"{label} influence_keys[{i}]") for i, k in enumerate(raw_keys)]
    keys.sort(key=lambda item: item["time_s"])
    for idx in range(1, len(keys)):
        if abs(keys[idx]["time_s"] - keys[idx - 1]["time_s"]) < SAME_TIME:
            raise ValueError(f"{label} holds two influence keys at the same time")

    out = {
        "id": cid,
        "slave_uid": slave_uid,
        "target_uid": target_uid,
        "kind": kind,
        "target_anchor": target_anchor,
        "influence": influence,
        "maintain_offset": maintain_offset,
        "offset_pos": offset_pos,
        "offset_rot": offset_rot,
        "muted": muted,
    }
    if target_bone:
        out["target_bone"] = target_bone
    if keys:
        out["influence_keys"] = keys
    return out


def validate(value, label: str = "Stage constraints") -> list[dict]:
    if value is None or value == []:
        return []
    if not isinstance(value, (list, tuple)):
        raise ValueError(f"{label} must be a list")
    if len(value) > MAX_CONSTRAINTS:
        raise ValueError(f"{label} holds at most {MAX_CONSTRAINTS} constraints")
    items = [_validate_constraint(item, f"{label}[{i}]") for i, item in enumerate(value)]
    seen_ids: set[int] = set()
    total_keys = 0
    for item in items:
        cid = item["id"]
        if cid in seen_ids:
            raise ValueError(f"{label} holds duplicate constraint id {cid}")
        seen_ids.add(cid)
        total_keys += len(item.get("influence_keys", ()))
    if total_keys > MAX_INFLUENCE_KEYS:
        raise ValueError(f"{label} holds at most {MAX_INFLUENCE_KEYS} influence keys total")
    return items


def next_id(constraints: Sequence[Mapping]) -> int:
    highest = 0
    for item in constraints or ():
        try:
            highest = max(highest, int(item.get("id", 0)))
        except (TypeError, ValueError):
            pass
    return highest + 1


def content_end(constraints: Sequence[Mapping]) -> float:
    end = 0.0
    for item in constraints or ():
        for key in item.get("influence_keys", ()):
            end = max(end, float(key.get("time_s", 0.0)))
    return end


def retime(constraints: Sequence[Mapping], factor: float) -> list[dict]:
    factor = _finite(factor, "Retime factor")
    if factor <= 0.0:
        raise ValueError("Retime factor must be positive")
    validated = validate(constraints)
    if not validated:
        return []
    out = copy.deepcopy(validated)
    for item in out:
        for key in item.get("influence_keys", ()):
            scaled = round(key["time_s"] * factor, 4) + 0.0
            if not TIME_RANGE[0] <= scaled <= TIME_RANGE[1]:
                raise ValueError(f"Retimed constraint key {scaled:g} s is out of range")
            key["time_s"] = scaled
    return validate(out)


def prune(constraints: Sequence[Mapping], live_uids: set[int]) -> list[dict]:
    kept = []
    for item in validate(constraints):
        if item["slave_uid"] not in live_uids:
            continue
        if item["target_uid"] != 0 and item["target_uid"] not in live_uids:
            continue
        kept.append(item)
    return kept


@dataclass(frozen=True)
class ConstraintOrder:

    ordered: list[dict]
    rejected_ids: list[int]
    cycle_uids: list[int]


def resolve_constraint_order(constraints: Sequence[Mapping]) -> ConstraintOrder:
    validated = validate(constraints)
    if not validated:
        return ConstraintOrder(ordered=[], rejected_ids=[], cycle_uids=[])

    active: list[dict] = []
    rejected_ids: list[int] = []
    cycle_uid_set: set[int] = set()

    for item in validated:
        if item.get("muted"):
            continue
        if item["target_uid"] != 0 and item["target_uid"] == item["slave_uid"]:
            rejected_ids.append(item["id"])
            cycle_uid_set.add(item["slave_uid"])
            continue
        active.append(item)

    nodes: set[int] = set()
    adj: dict[int, set[int]] = {}
    indegree: dict[int, int] = {}
    for item in active:
        s = item["slave_uid"]
        t = item["target_uid"]
        nodes.add(s)
        indegree.setdefault(s, 0)
        adj.setdefault(s, set())
        if t != 0:
            nodes.add(t)
            indegree.setdefault(t, 0)
            adj.setdefault(t, set())
            if s not in adj[t]:
                adj[t].add(s)
                indegree[s] += 1

    ready = [uid for uid in nodes if indegree[uid] == 0]
    heapq.heapify(ready)
    uid_order: list[int] = []
    while ready:
        u = heapq.heappop(ready)
        uid_order.append(u)
        for v in sorted(adj.get(u, ())):
            indegree[v] -= 1
            if indegree[v] == 0:
                heapq.heappush(ready, v)

    resolved_uids = set(uid_order)
    remaining_cycle_uids = sorted(nodes - resolved_uids)
    cycle_uid_set.update(remaining_cycle_uids)

    by_slave: dict[int, list[dict]] = {}
    for item in active:
        s = item["slave_uid"]
        t = item["target_uid"]
        if s in remaining_cycle_uids or (t != 0 and t in remaining_cycle_uids):
            rejected_ids.append(item["id"])
        else:
            by_slave.setdefault(s, []).append(item)

    ordered: list[dict] = []
    for uid in uid_order:
        group = by_slave.get(uid)
        if group:
            group.sort(key=lambda c: c["id"])
            ordered.extend(group)

    rejected_ids.sort()
    return ConstraintOrder(
        ordered=ordered,
        rejected_ids=rejected_ids,
        cycle_uids=sorted(cycle_uid_set),
    )


def _iter_ik_space_edges(rig_poses) -> list[tuple[int, int]]:
    """Collect (child_uid, parent_uid) edges from IK Object target/pole spaces."""
    edges: list[tuple[int, int]] = []
    if not rig_poses:
        return edges
    items = rig_poses.items() if isinstance(rig_poses, Mapping) else [
        (int(getattr(obj, "uid", 0) or 0), getattr(obj, "rig_pose", None)) for obj in rig_poses
    ]
    for child_uid, pose in items:
        if not child_uid or not isinstance(pose, Mapping):
            continue
        ik = pose.get("ik")
        if not isinstance(ik, Mapping):
            continue
        for limb in ("arm_l", "arm_r", "leg_l", "leg_r"):
            entry = ik.get(limb)
            if not isinstance(entry, Mapping):
                continue
            if entry.get("target_space") == "object":
                puid = int(entry.get("target_space_uid", 0) or 0)
                if puid:
                    edges.append((int(child_uid), puid))
            if entry.get("pole_mode") == "position" and entry.get("pole_space") == "object":
                puid = int(entry.get("pole_space_uid", 0) or 0)
                if puid:
                    edges.append((int(child_uid), puid))
    return edges


def would_create_cycle(
    constraints: Sequence[Mapping] | None,
    rig_poses,
    child_uid: int,
    parent_uid: int,
) -> bool:
    """Return True if adding edge (child_uid depends on parent_uid) closes a cycle
    across the unified DLYCON01 constraints + PropAttach + IK Object-space DAG."""
    child = int(child_uid or 0)
    parent = int(parent_uid or 0)
    if not child or not parent:
        return False
    if child == parent:
        return True
    # Build parent -> children adjacency and check if child can already reach parent
    # (i.e., parent depends on child transitively).
    parents_of: dict[int, set[int]] = {}
    for raw in (constraints or ()):
        if not isinstance(raw, Mapping) or raw.get("muted"):
            continue
        s = int(raw.get("slave_uid", 0) or 0)
        t = int(raw.get("target_uid", 0) or 0)
        if s and t:
            parents_of.setdefault(s, set()).add(t)
    for c_uid, p_uid in _iter_ik_space_edges(rig_poses):
        parents_of.setdefault(c_uid, set()).add(p_uid)
    if not isinstance(rig_poses, Mapping) and rig_poses:
        for obj in rig_poses:
            c_uid = int(getattr(obj, "uid", 0) or 0)
            p_uid = int(getattr(obj, "attach_uid", 0) or 0)
            if c_uid and p_uid:
                parents_of.setdefault(c_uid, set()).add(p_uid)
    visited: set[int] = set()
    stack = [parent]
    while stack:
        node = stack.pop()
        if node == child:
            return True
        if node in visited:
            continue
        visited.add(node)
        for nxt in parents_of.get(node, ()):
            if nxt not in visited:
                stack.append(nxt)
    return False


# -- Evaluation & offset math --------------------------------------------------

def evaluate_influence(constraint: Mapping, t: float) -> float:
    if constraint.get("muted"):
        return 0.0
    keys = constraint.get("influence_keys") or ()
    if not keys:
        return max(0.0, min(1.0, float(constraint.get("influence", 1.0))))
    t = float(t)
    if t <= keys[0]["time_s"]:
        return max(0.0, min(1.0, float(keys[0]["influence"])))
    if t >= keys[-1]["time_s"]:
        return max(0.0, min(1.0, float(keys[-1]["influence"])))
    before = keys[0]
    after = keys[-1]
    for idx in range(len(keys) - 1):
        if keys[idx]["time_s"] <= t <= keys[idx + 1]["time_s"]:
            before = keys[idx]
            after = keys[idx + 1]
            break
    span = after["time_s"] - before["time_s"]
    if span <= 1e-9:
        return max(0.0, min(1.0, float(after["influence"])))
    u = max(0.0, min(1.0, (t - before["time_s"]) / span))
    easing = before.get("easing", DEFAULT_EASING)
    if easing == "step":
        return max(0.0, min(1.0, float(after["influence"] if u >= 1.0 else before["influence"])))
    if easing == "smooth":
        u = u * u * (3.0 - 2.0 * u)
    val = float(before["influence"]) + (float(after["influence"]) - float(before["influence"])) * u
    return max(0.0, min(1.0, val))


def compute_maintain_offset(
    slave_pos: Sequence[float],
    slave_angles: Sequence[float],
    target_pos: Sequence[float],
    target_angles: Sequence[float],
    kind: str = "parent",
) -> tuple[list[float], list[float]]:
    if kind not in KINDS:
        raise ValueError(f"Constraint kind must be one of {KINDS}")
    s_pos = [float(slave_pos[i]) for i in range(3)]
    t_pos = [float(target_pos[i]) for i in range(3)]
    q_s = angles_to_quat(slave_angles)
    q_t = angles_to_quat(target_angles)

    if kind == "parent":
        delta = [s_pos[i] - t_pos[i] for i in range(3)]
        local_pos = quat_rotate(_quat_conj(q_t), delta)
        local_rot = quat_to_angles(_quat_mul(_quat_conj(q_t), q_s))
        return (
            [round(v, 4) + 0.0 for v in local_pos],
            [round(v, 4) + 0.0 for v in local_rot],
        )
    if kind == "point":
        delta = [s_pos[i] - t_pos[i] for i in range(3)]
        return ([round(v, 4) + 0.0 for v in delta], [0.0, 0.0, 0.0])
    if kind == "orient":
        local_rot = quat_to_angles(_quat_mul(_quat_conj(q_t), q_s))
        return ([0.0, 0.0, 0.0], [round(v, 4) + 0.0 for v in local_rot])
    q_aim = look_at_quat(s_pos, t_pos)
    local_rot = quat_to_angles(_quat_mul(_quat_conj(q_aim), q_s))
    return ([0.0, 0.0, 0.0], [round(v, 4) + 0.0 for v in local_rot])


def _solve_single_target(
    constraint: Mapping,
    slave_pos: Sequence[float],
    slave_quat: tuple[float, float, float, float],
    target_pos: Sequence[float],
    target_quat: tuple[float, float, float, float],
) -> tuple[list[float], tuple[float, float, float, float], bool, bool]:
    kind = constraint["kind"]
    maintain = bool(constraint.get("maintain_offset", True))
    off_pos = constraint.get("offset_pos", (0.0, 0.0, 0.0)) if maintain else (0.0, 0.0, 0.0)
    off_rot = constraint.get("offset_rot", (0.0, 0.0, 0.0)) if maintain else (0.0, 0.0, 0.0)
    q_off = angles_to_quat(off_rot) if maintain else (0.0, 0.0, 0.0, 1.0)

    if kind == "parent":
        rotated_off = quat_rotate(target_quat, off_pos)
        pos = [float(target_pos[i]) + rotated_off[i] for i in range(3)]
        rot = _quat_mul(target_quat, q_off)
        return pos, rot, True, True
    if kind == "point":
        pos = [float(target_pos[i]) + float(off_pos[i]) for i in range(3)]
        return pos, slave_quat, True, False
    if kind == "orient":
        rot = _quat_mul(target_quat, q_off)
        return [float(slave_pos[i]) for i in range(3)], rot, False, True
    q_aim = look_at_quat(slave_pos, target_pos)
    rot = _quat_mul(q_aim, q_off)
    return [float(slave_pos[i]) for i in range(3)], rot, False, True


def evaluate_constraints(
    constraints: Sequence[Mapping],
    base_transforms: Mapping[int, tuple[Sequence[float], Sequence[float]]],
    t: float,
    anchor_resolver: Callable[[int, str, str, Sequence[float], Sequence[float]], tuple[Sequence[float], Sequence[float]]] | None = None,
) -> tuple[dict[int, tuple[list[float], list[float]]], ConstraintOrder]:
    order = resolve_constraint_order(constraints)
    transforms: dict[int, tuple[list[float], list[float]]] = {
        int(uid): ([float(p[0]), float(p[1]), float(p[2])], [float(a[0]), float(a[1]), float(a[2])])
        for uid, (p, a) in base_transforms.items()
    }
    if not order.ordered:
        return transforms, order

    grouped: list[tuple[int, list[dict]]] = []
    for item in order.ordered:
        s_uid = item["slave_uid"]
        if grouped and grouped[-1][0] == s_uid:
            grouped[-1][1].append(item)
        else:
            grouped.append((s_uid, [item]))

    for s_uid, group in grouped:
        if s_uid not in transforms:
            continue
        base_pos, base_angles = transforms[s_uid]
        base_quat = angles_to_quat(base_angles)

        pos_samples: list[tuple[float, list[float]]] = []
        rot_samples: list[tuple[float, tuple[float, float, float, float]]] = []

        for item in group:
            w = evaluate_influence(item, t)
            if w <= 1e-7:
                continue
            t_uid = item["target_uid"]
            if t_uid == 0:
                t_pos = [0.0, 0.0, 0.0]
                t_angles = [0.0, 0.0, 0.0]
            else:
                if t_uid not in transforms:
                    continue
                t_pos, t_angles = transforms[t_uid]
                if anchor_resolver is not None:
                    r_pos, r_ang = anchor_resolver(
                        t_uid,
                        item["target_anchor"],
                        item.get("target_bone", ""),
                        t_pos,
                        t_angles,
                    )
                    t_pos = [float(r_pos[i]) for i in range(3)]
                    t_angles = [float(r_ang[i]) for i in range(3)]
            t_quat = angles_to_quat(t_angles)
            c_pos, c_quat, has_pos, has_rot = _solve_single_target(
                item, base_pos, base_quat, t_pos, t_quat
            )
            if has_pos:
                pos_samples.append((w, c_pos))
            if has_rot:
                rot_samples.append((w, c_quat))

        out_pos = list(base_pos)
        if pos_samples:
            w_sum = sum(w for w, _ in pos_samples)
            if w_sum > 1e-7:
                blended = [
                    sum(w * p[i] for w, p in pos_samples) / w_sum
                    for i in range(3)
                ]
                total_w = min(1.0, w_sum)
                out_pos = _lerp3(base_pos, blended, total_w)

        out_quat = base_quat
        if rot_samples:
            w_sum = sum(w for w, _ in rot_samples)
            if w_sum > 1e-7:
                acc_w, acc_q = rot_samples[0]
                for w_i, q_i in rot_samples[1:]:
                    acc_w += w_i
                    acc_q = quat_slerp(acc_q, q_i, w_i / acc_w)
                total_w = min(1.0, w_sum)
                out_quat = quat_slerp(base_quat, acc_q, total_w)

        transforms[s_uid] = (out_pos, quat_to_angles(out_quat))

    return transforms, order


def set_influence_key(
    constraint: Mapping,
    time_s: float,
    influence: float,
    easing: str = DEFAULT_EASING,
) -> dict:
    item = copy.deepcopy(dict(constraint))
    t = round(_ranged(time_s, *TIME_RANGE, "Influence key time"), 4) + 0.0
    inf = round(_ranged(influence, *INFLUENCE_RANGE, "Influence"), 4) + 0.0
    if easing not in EASINGS:
        raise ValueError(f"Easing must be one of {EASINGS}")
    keys = [dict(k) for k in item.get("influence_keys", ())]
    replaced = False
    for idx, k in enumerate(keys):
        if abs(float(k["time_s"]) - t) < SAME_TIME:
            keys[idx] = {"time_s": t, "influence": inf, "easing": easing}
            replaced = True
            break
    if not replaced:
        keys.append({"time_s": t, "influence": inf, "easing": easing})
    keys.sort(key=lambda k: k["time_s"])
    item["influence_keys"] = keys
    return _validate_constraint(item, "Constraint")


def add_constraint(
    constraints: Sequence[Mapping],
    *,
    slave_uid: int,
    target_uid: int,
    kind: str = "parent",
    target_anchor: str = "origin",
    target_bone: str = "",
    influence: float = 1.0,
    maintain_offset: bool = True,
    offset_pos: Sequence[float] = (0.0, 0.0, 0.0),
    offset_rot: Sequence[float] = (0.0, 0.0, 0.0),
    influence_keys: Sequence[Mapping] = (),
    base_transforms: Mapping[int, tuple[Sequence[float], Sequence[float]]] | None = None,
    anchor_resolver=None,
) -> tuple[list[dict], dict]:
    existing = validate(constraints)
    off_p = list(offset_pos)
    off_r = list(offset_rot)
    if maintain_offset and base_transforms is not None and slave_uid in base_transforms:
        s_pos, s_ang = base_transforms[slave_uid]
        if target_uid == 0:
            t_pos, t_ang = [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]
        elif target_uid in base_transforms:
            t_pos, t_ang = base_transforms[target_uid]
            if anchor_resolver is not None:
                t_pos, t_ang = anchor_resolver(target_uid, target_anchor, target_bone, t_pos, t_ang)
        else:
            t_pos, t_ang = None, None
        if t_pos is not None:
            off_p, off_r = compute_maintain_offset(s_pos, s_ang, t_pos, t_ang, kind=kind)

    new_item: dict = {
        "id": next_id(existing),
        "slave_uid": int(slave_uid),
        "target_uid": int(target_uid),
        "kind": kind,
        "target_anchor": target_anchor,
        "influence": float(influence),
        "maintain_offset": bool(maintain_offset),
        "offset_pos": off_p,
        "offset_rot": off_r,
        "muted": False,
    }
    if target_bone:
        new_item["target_bone"] = target_bone
    if influence_keys:
        new_item["influence_keys"] = list(influence_keys)

    candidate = validate([*existing, new_item])
    order = resolve_constraint_order(candidate)
    if new_item["id"] in order.rejected_ids:
        raise ValueError(
            f"Constraint {slave_uid} -> {target_uid} would create a dependency cycle"
        )
    return candidate, candidate[-1]


def handoff_prop_constraint(
    constraints: Sequence[Mapping],
    *,
    prop_uid: int,
    new_target_uid: int,
    time_s: float,
    base_transforms: Mapping[int, tuple[Sequence[float], Sequence[float]]],
    new_target_anchor: str = "hand_r",
    new_target_bone: str = "",
    kind: str = "parent",
    transition_s: float = 0.0,
    anchor_resolver=None,
) -> tuple[list[dict], dict]:
    t = round(_ranged(time_s, *TIME_RANGE, "Hand-off time"), 4) + 0.0
    trans = _ranged(transition_s, 0.0, 10.0, "Hand-off transition")
    prop_uid = _uint(prop_uid, "prop_uid")
    new_target_uid = _uint(new_target_uid, "new_target_uid", allow_zero=True)
    if new_target_uid == prop_uid:
        raise ValueError("Cannot hand off a prop to itself")
    if prop_uid not in base_transforms:
        raise ValueError(f"Prop uid {prop_uid} is missing from scene transforms")
    if new_target_uid != 0 and new_target_uid not in base_transforms:
        raise ValueError(f"Target uid {new_target_uid} is missing from scene transforms")

    existing = validate(constraints)
    solved_at_t, _order = evaluate_constraints(
        existing, base_transforms, t, anchor_resolver=anchor_resolver
    )
    prop_pos, prop_angles = solved_at_t[prop_uid]

    if new_target_uid == 0:
        tgt_pos, tgt_angles = [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]
        anchor = "origin"
        bone = ""
    else:
        tgt_pos, tgt_angles = solved_at_t[new_target_uid]
        anchor = new_target_anchor
        bone = new_target_bone
        if anchor_resolver is not None:
            r_pos, r_ang = anchor_resolver(new_target_uid, anchor, bone, tgt_pos, tgt_angles)
            tgt_pos = [float(r_pos[i]) for i in range(3)]
            tgt_angles = [float(r_ang[i]) for i in range(3)]

    off_pos, off_rot = compute_maintain_offset(
        prop_pos, prop_angles, tgt_pos, tgt_angles, kind=kind
    )

    updated: list[dict] = []
    for item in existing:
        if item["slave_uid"] != prop_uid or item.get("muted"):
            updated.append(copy.deepcopy(item))
            continue
        cur_inf = evaluate_influence(item, t)
        c = copy.deepcopy(item)
        if trans <= 1e-6:
            if not c.get("influence_keys") and t > SAME_TIME:
                c = set_influence_key(c, 0.0, cur_inf, easing="step")
            elif t > SAME_TIME:
                prev_keys = [k for k in c["influence_keys"] if k["time_s"] < t - SAME_TIME]
                if prev_keys:
                    prev_keys[-1]["easing"] = "step"
                    c["influence_keys"] = prev_keys + [
                        k for k in c["influence_keys"] if k["time_s"] >= t - SAME_TIME
                    ]
            c = set_influence_key(c, t, 0.0, easing="step")
        else:
            t_end = min(TIME_RANGE[1], round(t + trans, 4))
            c = set_influence_key(c, t, cur_inf, easing="smooth")
            c = set_influence_key(c, t_end, 0.0, easing="smooth")
        updated.append(c)

    if trans <= 1e-6:
        new_keys = []
        if t > SAME_TIME:
            new_keys.append({"time_s": 0.0, "influence": 0.0, "easing": "step"})
        new_keys.append({"time_s": t, "influence": 1.0, "easing": "step"})
    else:
        t_end = min(TIME_RANGE[1], round(t + trans, 4))
        new_keys = []
        if t > SAME_TIME:
            new_keys.append({"time_s": 0.0, "influence": 0.0, "easing": "step"})
        new_keys.append({"time_s": t, "influence": 0.0, "easing": "smooth"})
        new_keys.append({"time_s": t_end, "influence": 1.0, "easing": "smooth"})

    candidate, created = add_constraint(
        updated,
        slave_uid=prop_uid,
        target_uid=new_target_uid,
        kind=kind,
        target_anchor=anchor,
        target_bone=bone,
        influence=1.0,
        maintain_offset=True,
        offset_pos=off_pos,
        offset_rot=off_rot,
        influence_keys=new_keys,
    )
    return candidate, created


def bake_constraints_to_timeline(
    timeline: Mapping | None,
    constraints: Sequence[Mapping] | None = None,
    *,
    slave_uid: int,
    t_start: float,
    t_end: float,
    fps: float = 30.0,
    base_transforms_fn: Callable[[float], Mapping[int, tuple[Sequence[float], Sequence[float]]]] | None = None,
    anchor_resolver=None,
    remove_constraints: bool = False,
    easing: str = "linear",
    object_template: Mapping | None = None,
) -> tuple[dict, list[dict], int]:
    from . import anim_timeline

    slave_uid = _uint(slave_uid, "slave_uid")
    t0 = _ranged(t_start, *TIME_RANGE, "Bake start")
    t1 = _ranged(t_end, *TIME_RANGE, "Bake end")
    if t1 < t0:
        raise ValueError("Bake end time must be >= start time")
    rate = _ranged(fps, 1.0, 240.0, "Bake fps")

    tl = anim_timeline.validate(timeline) if timeline else {}
    src_constraints = validate(
        constraints if constraints is not None else tl.get("constraints", [])
    )

    existing_other_moves = sum(
        1 for k in tl.get("moves", ()) if int(k.get("uid", 0)) != slave_uid
    )
    budget = max(1, anim_timeline.MAX_MOVE_KEYS - existing_other_moves)

    span = t1 - t0
    if span <= 1e-6:
        sample_times = [round(t0, 4) + 0.0]
    else:
        steps = max(1, int(math.ceil(span * rate)))
        if steps + 1 > budget:
            steps = max(1, budget - 1)
        sample_times = [
            round(t0 + span * (i / steps), 4) + 0.0
            for i in range(steps + 1)
        ]
        deduped = [sample_times[0]]
        for ts in sample_times[1:]:
            if abs(ts - deduped[-1]) >= anim_timeline.SAME_TIME:
                deduped.append(ts)
        if abs(deduped[-1] - round(t1, 4)) >= anim_timeline.SAME_TIME:
            deduped.append(round(t1, 4) + 0.0)
        sample_times = deduped

    def _default_transforms(ts: float) -> dict[int, tuple[list[float], list[float]]]:
        uids: set[int] = {slave_uid}
        for c in src_constraints:
            uids.add(c["slave_uid"])
            if c["target_uid"] != 0:
                uids.add(c["target_uid"])
        out: dict[int, tuple[list[float], list[float]]] = {}
        for uid in uids:
            sample = anim_timeline.evaluate_move(tl, uid, ts)
            if sample is not None:
                out[uid] = (list(sample["position"]), list(sample["angles"]))
            else:
                out[uid] = ([0.0, 0.0, 0.0], [0.0, 0.0, 0.0])
        return out

    sampler = base_transforms_fn or _default_transforms
    template = dict(object_template) if object_template is not None else {}

    move_batch = []
    for ts in sample_times:
        base_at_t = sampler(ts)
        solved_at_t, _order = evaluate_constraints(
            src_constraints, base_at_t, ts, anchor_resolver=anchor_resolver
        )
        if slave_uid not in solved_at_t:
            continue
        pos, ang = solved_at_t[slave_uid]
        obj_state = dict(template)
        existing_move = anim_timeline.evaluate_move(tl, slave_uid, ts)
        if existing_move is not None:
            obj_state.setdefault("scale", existing_move.get("scale", 1.0))
            obj_state.setdefault("visible", existing_move.get("visible", True))
        obj_state["position"] = [round(v, 4) + 0.0 for v in pos]
        obj_state["angles"] = [round(v, 4) + 0.0 for v in ang]
        obj_state.setdefault("scale", 1.0)
        obj_state.setdefault("visible", True)
        move_batch.append((slave_uid, ts, obj_state, easing))
    baked_tl = anim_timeline.batch_capture(tl, moves=move_batch) if move_batch else copy.deepcopy(tl)
    keys_written = len(move_batch)

    new_constraints: list[dict] = []
    for item in src_constraints:
        if item["slave_uid"] == slave_uid:
            if remove_constraints:
                continue
            muted_copy = copy.deepcopy(item)
            muted_copy["muted"] = True
            new_constraints.append(muted_copy)
        else:
            new_constraints.append(copy.deepcopy(item))

    baked_tl = anim_timeline.set_constraints(baked_tl, new_constraints)
    return baked_tl, new_constraints, keys_written


# -- DLYCON01 Wire Packing / Unpacking -----------------------------------------

def pack(sequence: int, constraints: Sequence[Mapping]) -> bytes:
    """Pack validated constraints into the seqlocked 13,088-byte DLYCON01 block."""
    items = validate(constraints)
    key_records: list[bytes] = []
    constraint_records: list[bytes] = []

    for item in items:
        keys = item.get("influence_keys", ())
        first_key = len(key_records)
        key_count = len(keys)
        for k in keys:
            key_records.append(INFLUENCE_KEY.pack(
                float(k["time_s"]),
                float(k["influence"]),
                EASINGS.index(k["easing"]),
            ))
        flags = 0
        if item.get("maintain_offset", True):
            flags |= FLAG_MAINTAIN_OFFSET
        if item.get("muted", False):
            flags |= FLAG_MUTED
        bone_bytes = item.get("target_bone", "").encode("ascii")
        if len(bone_bytes) > MAX_BONE_NAME_BYTES:
            raise ValueError("Constraint target_bone exceeds wire capacity")
        bone_padded = bone_bytes.ljust(BONE_NAME_BYTES, b"\x00")
        constraint_records.append(CONSTRAINT.pack(
            int(item["id"]),
            int(item["slave_uid"]),
            int(item["target_uid"]),
            KINDS.index(item["kind"]),
            ANCHORS.index(item["target_anchor"]),
            flags,
            first_key,
            key_count,
            float(item["influence"]),
            float(item["offset_pos"][0]),
            float(item["offset_pos"][1]),
            float(item["offset_pos"][2]),
            float(item["offset_rot"][0]),
            float(item["offset_rot"][1]),
            float(item["offset_rot"][2]),
            bone_padded,
        ))

    buf = bytearray(BLOCK_BYTES)
    HEADER.pack_into(
        buf,
        0,
        MAGIC,
        int(sequence) & 0xFFFFFFFF,
        ABI,
        0,
        len(constraint_records),
        len(key_records),
        0,
    )
    offset = CONSTRAINTS_OFFSET
    for rec in constraint_records:
        buf[offset:offset + CONSTRAINT.size] = rec
        offset += CONSTRAINT.size
    offset = KEYS_OFFSET
    for rec in key_records:
        buf[offset:offset + INFLUENCE_KEY.size] = rec
        offset += INFLUENCE_KEY.size
    return bytes(buf)


def unpack(data: bytes | bytearray | memoryview) -> tuple[int, list[dict]]:
    """Unpack a DLYCON01 block -> ``(sequence, constraints)``."""
    view = memoryview(data)
    if len(view) < BLOCK_BYTES:
        raise ValueError(f"DLYCON01 block requires at least {BLOCK_BYTES} bytes")
    magic, sequence, abi, flags, con_count, key_count, reserved = HEADER.unpack_from(view, 0)
    if magic != MAGIC:
        raise ValueError(f"Unexpected DLYCON01 magic {magic!r}")
    if abi != ABI:
        raise ValueError(f"Unsupported DLYCON01 ABI {abi}")
    if flags != 0 or reserved != 0:
        raise ValueError("DLYCON01 header holds non-zero reserved/flags bits")
    if con_count > MAX_CONSTRAINTS:
        raise ValueError(f"DLYCON01 constraint_count {con_count} exceeds {MAX_CONSTRAINTS}")
    if key_count > MAX_INFLUENCE_KEYS:
        raise ValueError(f"DLYCON01 key_count {key_count} exceeds {MAX_INFLUENCE_KEYS}")

    all_keys: list[dict] = []
    for i in range(key_count):
        ts, inf, ease_idx = INFLUENCE_KEY.unpack_from(view, KEYS_OFFSET + i * INFLUENCE_KEY.size)
        if ease_idx >= len(EASINGS):
            raise ValueError(f"DLYCON01 key {i} easing {ease_idx} is out of range")
        all_keys.append({
            "time_s": round(float(ts), 4) + 0.0,
            "influence": round(float(inf), 4) + 0.0,
            "easing": EASINGS[ease_idx],
        })

    items: list[dict] = []
    for i in range(con_count):
        fields = CONSTRAINT.unpack_from(view, CONSTRAINTS_OFFSET + i * CONSTRAINT.size)
        (
            cid,
            slave_uid,
            target_uid,
            kind_idx,
            anchor_idx,
            c_flags,
            first_key,
            c_key_count,
            influence,
            ox,
            oy,
            oz,
            rx,
            ry,
            rz,
            bone_raw,
        ) = fields
        if kind_idx >= len(KINDS):
            raise ValueError(f"DLYCON01 constraint {i} kind {kind_idx} is out of range")
        if anchor_idx >= len(ANCHORS):
            raise ValueError(f"DLYCON01 constraint {i} anchor {anchor_idx} is out of range")
        if c_flags & ~VALID_FLAGS_MASK:
            raise ValueError(f"DLYCON01 constraint {i} holds unknown flags 0x{c_flags:x}")
        if first_key + c_key_count > key_count:
            raise ValueError(f"DLYCON01 constraint {i} key slice out of bounds")
        bone_name = bone_raw.split(b"\x00", 1)[0].decode("ascii")
        item: dict = {
            "id": cid,
            "slave_uid": slave_uid,
            "target_uid": target_uid,
            "kind": KINDS[kind_idx],
            "target_anchor": ANCHORS[anchor_idx],
            "influence": round(float(influence), 4) + 0.0,
            "maintain_offset": bool(c_flags & FLAG_MAINTAIN_OFFSET),
            "offset_pos": [round(float(ox), 4) + 0.0, round(float(oy), 4) + 0.0, round(float(oz), 4) + 0.0],
            "offset_rot": [round(float(rx), 4) + 0.0, round(float(ry), 4) + 0.0, round(float(rz), 4) + 0.0],
            "muted": bool(c_flags & FLAG_MUTED),
        }
        if bone_name:
            item["target_bone"] = bone_name
        if c_key_count:
            item["influence_keys"] = all_keys[first_key:first_key + c_key_count]
        items.append(item)

    return int(sequence), validate(items)
