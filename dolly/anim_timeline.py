"""Animation timeline: the bottom dock's Anim mode, its JSON and DLYANM01.

Time is shot seconds (``0 .. duration_s``, 1 .. 300 s, 10 s by default), so
one timeline plays the same in Replay mode and on a future stage. The project
stores it as ``project["anim_timeline"]`` and omits it while it holds no
track, so older projects load (and save) exactly as before::

    {"duration_s": 10.0, "loop": true,
     "clips": [{"uid": 3, "clip_id": 123, "path": "models/.../x.vnmclip_c",
                "start_s": 0.0, "duration_s": 1.2, "trim_in_s": 0.0,
                "speed": 1.0, "loop": true, "in_place": true}],
     "poses": [{"uid": 3, "time_s": 1.4, "easing": "smooth", "pose": {...},
                "cloth": {...}, "bezier": [0.4646, 0.0, 0.252, 1.0]}],
     "moves": [{"uid": 5, "time_s": 0.0, "easing": "linear",
                "position": [x, y, z], "angles": [p, y, r], "scale": 1.0,
                "visible": true, "intensity": 4.0, "color": [1, 0.8, 0.6],
                "radius": 640.0, "inner_cone": 22.0, "outer_cone": 42.0,
                "softness": 0.35}],
     "fx": [{"id": 1, "path": "particles/.../x.vpcf", "start_s": 1.5,
             "duration_s": 3.0, "uid": 0, ...}]}

* ``clips`` are clip strips on a character (``uid``). Two strips that
  overlap on one character crossfade across the overlap.
* ``poses`` are whole-pose keys: a ``rig_pose`` holding only the pose layers
  (quick controls, bone overrides, hands / face / extras, limb IK). A key may
  also carry the character's complete ``cloth`` settings; the keys that do
  form the cloth track (sliders lerp, switches step at the middle).
* ``moves`` key any placed item's transform and visibility (``visible``,
  stepping at the middle); a light's key also carries its intensity, color,
  radius, cone angles and ``softness`` (0..1). Older keys without ``visible``,
  radius or ``softness`` take the object's current values when published.
* A pose or move key may carry ``bezier``: custom After Effects style handles
  ``[x1, y1, x2, y2]`` of the eased segment to its next key (the cubic Bezier
  from ``(0, 0)`` to ``(1, 1)``; ``x`` in ``0..1``, ``y`` in ``-0.5..1.5``).
  They replace the key's ``easing`` preset (kept as ``"smooth"``), sit on the
  DLYANM01 wire grid (``quantize_bezier``) and are omitted otherwise, so older
  projects load unchanged.
* ``fx`` are Stage FX cues: stock particle effects that play for a span, at a
  world point or riding on a placed object (:mod:`dolly.stage_fx`). They ride
  in their own DLYFX001 block (``stage_fx.pack``) in the Anim page's tail.

``pack`` writes the seqlocked DLYANM01 block of the 64 KiB Anim page
(``object_wire.SCENE_ANIM_OFFSET``); ``unpack`` reads it back for tests and
diagnostics. The editing helpers return new dicts (the project keeps the
previous one for Undo). ``evaluate_*`` mirror the native evaluator
(``dolly_anim_timeline.cpp``) for tests and previews.
"""
from __future__ import annotations

from bisect import bisect_left, bisect_right, insort
import copy
import math
import struct

from . import rig_pose, stage_constraints, stage_fx

MAGIC = b"DLYANM01"
# ABI 4: a key's easing word may carry Bezier handles (``EASING_BEZIER``). An
# ABI 3 block (presets only) still unpacks.
ABI = 4
ABI_PRESETS = 3
PAGE_BYTES = 65536
MAX_STRIPS = 64
MAX_POSE_KEYS = 128
MAX_MOVE_KEYS = 256
MAX_POSE_ROWS = 2048
MAX_ROWS_PER_KEY = rig_pose.MAX_WIRE_ROWS

DURATION_MIN = 1.0
DURATION_MAX = 300.0
DURATION_DEFAULT = 15.0
LOOP_END_DEFAULT = 10.0
STRIP_MIN = 0.05
TRIM_MAX = rig_pose.CLIP_MAX_TIME
SPEED_RANGE = rig_pose.CLIP_SPEED_RANGE
POSITION_LIMIT = 1_000_000.0
ANGLE_LIMIT = 100_000.0
SCALE_RANGE = (0.05, 20.0)
INTENSITY_RANGE = (0.0, 100.0)
SAME_TIME = 1e-3

EASINGS = ("linear", "smooth", "step")
EASING_LABELS = ("Linear", "Smooth", "Step")
DEFAULT_EASING = "smooth"
DEFAULT_POSE_EASING = "smooth"
DEFAULT_MOVE_EASING = "linear"
# Custom Bezier handles (native anim::BezierEase): x1 / x2 in 0..1, y1 / y2 in
# -0.5..1.5. On the wire the easing word sets bit 31 (bit 30 clear) and packs
# x1 (bits 0..6, k / 127), y1 (7..14, (k - 64) / 127), x2 (15..21), y2 (22..29).
BEZIER_X_RANGE = (0.0, 1.0)
BEZIER_Y_RANGE = (-0.5, 1.5)
EASING_BEZIER = 0x80000000
BEZIER_PRESETS = {"linear": (1 / 3, 1 / 3, 2 / 3, 2 / 3), "smooth": (1 / 3, 0.0, 2 / 3, 1.0)}

FLAG_LOOP = 1
FLAG_AUTOKEY = 2
CHAIN_BLEND_DEFAULT = 0.15
CHAIN_BLEND_MAX = 1.0
CHAIN_BLEND_SHARE = 0.4
HOLD_LEAD = 1e-4
STRIP_LOOP = 1
STRIP_IN_PLACE = 2
STRIP_MASKS = ("full", "upper", "lower", "arms", "head")
LEG_STRIP_MASKS = ("full", "lower")
STRIP_MASK_SHIFT = 2
STRIP_MASK_BITS = 0x7 << STRIP_MASK_SHIFT
STRIP_ADDITIVE = 1 << 5
STRIP_ADDITIVE_REFS = ("bind", "clip_first_frame", "identity")
STRIP_ADDITIVE_REF_SHIFT = 6
STRIP_ADDITIVE_REF_BITS = 0x3 << STRIP_ADDITIVE_REF_SHIFT
STRIP_WEIGHT_SHIFT = 8
STRIP_WEIGHT_BITS = 0xFF << STRIP_WEIGHT_SHIFT
MAX_ACTIVE_CLIPS = 6
MOVE_LIGHT = 1
MOVE_HIDDEN = 2

POSE_LAYERS = ("controls", "bones", "ik", *rig_pose.DETAIL_GROUPS, *rig_pose.ROOT_FIELDS)

HEADER = struct.Struct("<8s8I2f")
STRIP = struct.Struct("<3I4f")
POSE_KEY = struct.Struct("<4If")
MOVE_KEY = struct.Struct("<3I16f")
POSE_ROW = struct.Struct("<I3f")
STRIPS_OFFSET = HEADER.size
POSES_OFFSET = STRIPS_OFFSET + MAX_STRIPS * STRIP.size
MOVES_OFFSET = POSES_OFFSET + MAX_POSE_KEYS * POSE_KEY.size
ROWS_OFFSET = MOVES_OFFSET + MAX_MOVE_KEYS * MOVE_KEY.size
BLOCK_BYTES = ROWS_OFFSET + MAX_POSE_ROWS * POSE_ROW.size
assert HEADER.size == 48 and STRIP.size == 28 and POSE_KEY.size == 20
assert MOVE_KEY.size == 76 and POSE_ROW.size == 16
assert BLOCK_BYTES == 56624 and BLOCK_BYTES <= PAGE_BYTES

_CLIP_FIELDS = ("uid", "clip_id", "path", "start_s", "duration_s", "trim_in_s", "speed",
                "loop", "in_place", "mask", "additive", "additive_ref", "weight")
_POSE_FIELDS = ("uid", "time_s", "easing", "pose", "cloth", "bezier")
_MOVE_FIELDS = ("uid", "time_s", "easing", "position", "angles", "scale", "visible", "intensity",
                "color", "radius", "inner_cone", "outer_cone", "softness", "bezier")
_SHAPE_FIELDS = ("radius", "inner_cone", "outer_cone")
_CLIP_FIELD_SET = frozenset(_CLIP_FIELDS)
_POSE_FIELD_SET = frozenset(_POSE_FIELDS)
_MOVE_FIELD_SET = frozenset(_MOVE_FIELDS)
_POSE_LAYER_SET = frozenset(POSE_LAYERS)
_TIMELINE_FIELD_SET = frozenset(("duration_s", "loop", "clips", "poses", "moves", "fx", "constraints", "layers", "dense_streams"))
_HALF_DEG_TO_RAD = math.pi / 360.0
_RAD_TO_DEG = 180.0 / math.pi
RADIUS_RANGE = (16.0, 16384.0)
INNER_CONE_RANGE = (0.0, 89.0)
OUTER_CONE_RANGE = (1.0, 89.5)
SHAPE_DEFAULTS = {"radius": 640.0, "inner_cone": 22.0, "outer_cone": 42.0}
SOFTNESS_RANGE = (0.0, 1.0)


def _finite(value, label):
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number")
    return float(value)


def _ranged(value, low, high, label):
    number = _finite(value, label)
    if not low <= number <= high:
        raise ValueError(f"{label} must be between {low:g} and {high:g}")
    return number


def _time(value, label):
    """A timeline time in shot seconds, rounded to 0.1 ms."""
    return round(_ranged(value, 0.0, DURATION_MAX, label), 4) + 0.0


def _uid(value, label):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 < value <= 0xFFFFFFFF:
        raise ValueError(f"{label} must name a placed object")
    return value


def _flag(value, default, label):
    if value is None:
        return default
    if not isinstance(value, bool):
        raise ValueError(f"{label} must be true or false")
    return value


def _easing(value, label):
    value = DEFAULT_EASING if value is None else value
    if value not in EASINGS:
        raise ValueError(f"{label} easing must be one of {', '.join(EASINGS)}")
    return value


def _grid_x(x):
    return int(math.floor(min(1.0, max(0.0, x)) * 127.0 + 0.5))


def _grid_y(y):
    return int(min(254, max(1, math.floor(min(1.5, max(-0.5, y)) * 127.0 + 64.5))))


def _from_grid_x(k):
    return k / 127.0


def _from_grid_y(k):
    return (k - 64.0) / 127.0


def quantize_bezier(handles) -> list[float]:
    """``[x1, y1, x2, y2]`` clamped (x 0..1, y -0.5..1.5) onto the DLYANM01
    grid, rounded for JSON (re-quantizing gives the same grid point)."""
    if not isinstance(handles, (list, tuple)) or len(handles) != 4:
        raise ValueError("Bezier handles must be x1, y1, x2 and y2")
    x1, y1, x2, y2 = (_finite(value, "Bezier handle") for value in handles)
    return [round(_from_grid_x(_grid_x(x1)), 4) + 0.0, round(_from_grid_y(_grid_y(y1)), 4) + 0.0,
            round(_from_grid_x(_grid_x(x2)), 4) + 0.0, round(_from_grid_y(_grid_y(y2)), 4) + 0.0]


def pack_bezier(handles) -> int:
    """The DLYANM01 easing word of Bezier ``handles``."""
    x1, y1, x2, y2 = handles
    return (EASING_BEZIER | _grid_x(x1) | _grid_y(y1) << 7 | _grid_x(x2) << 15
            | _grid_y(y2) << 22)


def unpack_bezier(word):
    if word & 0xC0000000 != EASING_BEZIER:
        return None
    return quantize_bezier([_from_grid_x(word & 0x7F), _from_grid_y(word >> 7 & 0xFF),
                            _from_grid_x(word >> 15 & 0x7F), _from_grid_y(word >> 22 & 0xFF)])


def _bezier(value, label):
    if not isinstance(value, (list, tuple)) or len(value) != 4:
        raise ValueError(f"{label} bezier must hold x1, y1, x2 and y2")
    for index, item in enumerate(value):
        low, high = BEZIER_X_RANGE if index % 2 == 0 else BEZIER_Y_RANGE
        _ranged(item, low, high, f"{label} bezier")
    return quantize_bezier(value)


def _vector(value, limit, label):
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f"{label} must hold three numbers")
    return [round(_ranged(item, -limit, limit, label), 4) + 0.0 for item in value]


def pose_layers(pose) -> dict:
    pose = rig_pose.validate(pose or {})
    return rig_pose.validate({name: pose[name] for name in POSE_LAYERS if name in pose})


def _clip(value, label):
    if not isinstance(value, dict) or set(value) - set(_CLIP_FIELDS):
        raise ValueError(f"{label} must hold only {', '.join(_CLIP_FIELDS)}")
    path = value.get("path")
    identity = value.get("clip_id")
    if path is not None:
        path = rig_pose.clip_path(path)
        if identity is not None and identity != rig_pose.clip_id(path):
            raise ValueError(f"{label} clip_id does not match its path")
        identity = rig_pose.clip_id(path)
    if isinstance(identity, bool) or not isinstance(identity, int) \
            or not 0 < identity <= 0xFFFFFFFF:
        raise ValueError(f"{label} needs a clip path or a non-zero clip_id")
    result = {"uid": _uid(value.get("uid"), f"{label} uid"), "clip_id": identity}
    if path is not None:
        result["path"] = path
    result["start_s"] = _time(value.get("start_s", 0.0), f"{label} start")
    length = value.get("duration_s", 1.0)
    if isinstance(length, (int, float)) and not isinstance(length, bool) \
            and math.isfinite(length) and STRIP_MIN - 1e-5 <= length < STRIP_MIN:
        length = STRIP_MIN
    length = _ranged(length, STRIP_MIN, DURATION_MAX, f"{label} duration")
    result["duration_s"] = round(length, 4) + 0.0
    result["trim_in_s"] = round(_ranged(value.get("trim_in_s", 0.0), 0.0, TRIM_MAX,
                                        f"{label} trim"), 4) + 0.0
    result["speed"] = round(_ranged(value.get("speed", 1.0), *SPEED_RANGE, f"{label} speed"),
                            2) + 0.0
    result["loop"] = _flag(value.get("loop"), True, f"{label} loop")
    result["in_place"] = _flag(value.get("in_place"), True, f"{label} in place")
    mask = value.get("mask")
    if mask is not None:
        if mask not in STRIP_MASKS:
            raise ValueError(f"{label} mask must be one of {', '.join(STRIP_MASKS)}")
        if mask != "full":
            result["mask"] = mask
    additive = value.get("additive")
    if additive is not None:
        if not isinstance(additive, bool):
            raise ValueError(f"{label} additive must be true or false")
        if additive:
            result["additive"] = True
    additive_ref = value.get("additive_ref")
    if additive_ref is not None:
        if additive_ref not in STRIP_ADDITIVE_REFS:
            raise ValueError(f"{label} additive_ref must be one of {', '.join(STRIP_ADDITIVE_REFS)}")
        if additive_ref != "bind":
            result["additive_ref"] = additive_ref
    weight = value.get("weight")
    if weight is not None:
        w = round(_ranged(weight, 0.0, 1.0, f"{label} weight"), 2) + 0.0
        if w < 0.995:
            result["weight"] = w
    return result


def _pose_key(value, label):
    if not isinstance(value, dict) or not _POSE_FIELD_SET.issuperset(value):
        raise ValueError(f"{label} must hold only {', '.join(_POSE_FIELDS)}")
    pose = rig_pose.validate(value.get("pose") or {}, f"{label} pose")
    if not _POSE_LAYER_SET.issuperset(pose):
        raise ValueError(f"{label} pose holds only controls, bones, hands, face, extras, face_expr, face_lr, ik, root_pos and root_rot")
    if rig_pose.row_count(pose) + (value.get("cloth") is not None) > MAX_ROWS_PER_KEY:
        raise ValueError(f"{label} pose holds too many bones")
    result = {"uid": _uid(value.get("uid"), f"{label} uid"),
              "time_s": _time(value.get("time_s"), f"{label} time"),
              "easing": _easing(value.get("easing"), label), "pose": pose}
    if value.get("cloth") is not None:
        result["cloth"] = rig_pose.validate_cloth(value["cloth"], f"{label} cloth")
    _key_bezier(result, value, label)
    return result


def _key_bezier(result, value, label):
    if value.get("bezier") is not None:
        result["bezier"] = _bezier(value["bezier"], label)
        result["easing"] = "smooth"


def _move_key(value, label):
    if not isinstance(value, dict) or not _MOVE_FIELD_SET.issuperset(value):
        raise ValueError(f"{label} must hold only {', '.join(_MOVE_FIELDS)}")
    result = {"uid": _uid(value.get("uid"), f"{label} uid"),
              "time_s": _time(value.get("time_s"), f"{label} time"),
              "easing": _easing(value.get("easing"), label),
              "position": _vector(value.get("position"), POSITION_LIMIT, f"{label} position"),
              "angles": _vector(value.get("angles"), ANGLE_LIMIT, f"{label} angles"),
              "scale": round(_ranged(value.get("scale", 1.0), *SCALE_RANGE,
                                     f"{label} scale"), 4) + 0.0}
    if value.get("visible") is not None:
        result["visible"] = _flag(value["visible"], True, f"{label} visible")
    has_intensity = value.get("intensity") is not None
    has_color = value.get("color") is not None
    if has_intensity != has_color:
        raise ValueError(f"{label} light keys carry both intensity and color")
    if has_intensity:
        result["intensity"] = round(_ranged(value["intensity"], *INTENSITY_RANGE,
                                            f"{label} intensity"), 4) + 0.0
        color = value["color"]
        if not isinstance(color, (list, tuple)) or len(color) != 3:
            raise ValueError(f"{label} color must be red, green and blue")
        result["color"] = [round(_ranged(c, 0.0, 1.0, f"{label} color"), 4) + 0.0
                           for c in color]
    shape = [value.get(name) is not None for name in _SHAPE_FIELDS]
    if any(shape):
        if not all(shape) or not has_intensity:
            raise ValueError(f"{label} light keys carry radius and both cones together")
        for name, (low, high) in zip(_SHAPE_FIELDS, (RADIUS_RANGE, INNER_CONE_RANGE,
                                                     OUTER_CONE_RANGE)):
            result[name] = round(_ranged(value[name], low, high, f"{label} {name}"), 4) + 0.0
    if value.get("softness") is not None:
        if not has_intensity:
            raise ValueError(f"{label} softness belongs on a light key")
        result["softness"] = round(_ranged(value["softness"], *SOFTNESS_RANGE,
                                           f"{label} softness"), 4) + 0.0
    _key_bezier(result, value, label)
    return result


def _no_twins(keys, label):
    by_uid: dict[int, list[float]] = {}
    for key in keys:
        by_uid.setdefault(key["uid"], []).append(key["time_s"])
    for times in by_uid.values():
        if len(times) > 1:
            times.sort()
            for a, b in zip(times, times[1:]):
                if b - a < 1e-6:
                    raise ValueError(f"{label} holds two keys at one time for one object")


def validate(value, label: str = "Anim timeline") -> dict:
    if value is None or value == {}:
        return {}
    if not isinstance(value, dict) or not _TIMELINE_FIELD_SET.issuperset(value):
        raise ValueError(
            f"{label} must hold only duration_s, loop, clips, poses, moves, fx, constraints, layers and dense_streams"
        )
    duration = round(_ranged(value.get("duration_s", DURATION_DEFAULT), DURATION_MIN,
                             DURATION_MAX, f"{label} duration"), 4) + 0.0
    loop = _flag(value.get("loop"), True, f"{label} loop")
    lists = {}
    for name, limit, check in (("clips", MAX_STRIPS, _clip), ("moves", MAX_MOVE_KEYS, _move_key)):
        items = value.get(name, [])
        if not isinstance(items, (list, tuple)):
            raise ValueError(f"{label} {name} must be a list")
        if len(items) > limit:
            raise ValueError(f"{label} holds at most {limit} {name}")
        lists[name] = [check(item, f"{label} {name[:-1]} {index}")
                       for index, item in enumerate(items)]
    raw_poses = value.get("poses", [])
    if not isinstance(raw_poses, (list, tuple)):
        raise ValueError(f"{label} poses must be a list")
    if len(raw_poses) > MAX_POSE_KEYS:
        raise ValueError(f"{label} holds at most {MAX_POSE_KEYS} poses")
    pose_list = []
    total_pose_rows = 0
    for index, item in enumerate(raw_poses):
        validated_pose = _pose_key(item, f"{label} pose {index}")
        total_pose_rows += rig_pose.row_count(validated_pose["pose"]) + ("cloth" in validated_pose)
        pose_list.append(validated_pose)
    if total_pose_rows > MAX_POSE_ROWS:
        raise ValueError(f"{label} pose keys hold too many bones")
    lists["poses"] = pose_list
    lists["fx"] = stage_fx.validate(value.get("fx", []), f"{label} fx")
    lists["constraints"] = stage_constraints.validate(
        value.get("constraints", []), f"{label} constraints"
    )
    if value.get("layers"):
        from . import anim_layers
        lists["layers"] = anim_layers.validate(value.get("layers"), f"{label} layers")
    else:
        lists["layers"] = []
    if value.get("dense_streams"):
        from . import dense_anim
        lists["dense_streams"] = dense_anim.validate(value.get("dense_streams"), f"{label} dense_streams")
    else:
        lists["dense_streams"] = []
    _no_twins(lists["poses"], label)
    _no_twins(lists["moves"], label)
    if not any(lists.values()):
        return {}
    result = {"duration_s": duration, "loop": loop}
    for name in ("clips", "poses", "moves", "fx", "constraints", "layers", "dense_streams"):
        if lists[name]:
            result[name] = lists[name]
    return result


def is_empty(timeline) -> bool:
    return not validate(timeline)


def has_tracks(timeline) -> bool:
    try:
        return not is_empty(timeline)
    except ValueError:
        return False


def settings(timeline) -> tuple[float, bool]:
    timeline = timeline or {}
    return (float(timeline.get("duration_s", DURATION_DEFAULT)),
            bool(timeline.get("loop", True)))


def idle_settings(timeline) -> tuple[float, bool]:
    timeline = timeline if isinstance(timeline, dict) else {}
    duration = round(_ranged(timeline.get("duration_s", DURATION_DEFAULT), DURATION_MIN,
                             DURATION_MAX, "Timeline duration"), 4) + 0.0
    return duration, _flag(timeline.get("loop"), True, "Timeline loop")


PLAYBACK_END_MIN = 1e-3


def content_end(timeline) -> float:
    timeline = timeline or {}
    duration, _ = settings(timeline)
    end = 0.0
    for clip in timeline.get("clips", ()):
        end = max(end, float(clip["start_s"]) + float(clip["duration_s"]))
    for name in ("poses", "moves"):
        for key in timeline.get(name, ()):
            end = max(end, float(key["time_s"]))
    end = max(end, stage_fx.content_end(timeline.get("fx", ())))
    end = max(end, stage_constraints.content_end(timeline.get("constraints", ())))
    for layer in timeline.get("layers", ()):
        for wk in layer.get("weight_keys", ()):
            end = max(end, float(wk["time_s"]))
        for pk in layer.get("pose_keys", ()):
            end = max(end, float(pk["time_s"]))
    for ds in timeline.get("dense_streams", ()):
        end = max(end, float(ds.get("start_s", 0.0)) + float(ds.get("duration_s", 0.0)))
    return min(max(end, 0.0), duration)


def end_time(timeline) -> float:
    return content_end(timeline)


def playback_end(timeline) -> float:
    end = content_end(timeline)
    return end if end > PLAYBACK_END_MIN else settings(timeline)[0]


def _base(timeline, duration=None, loop=None):
    result = validate(timeline) or {}
    current_duration, current_loop = settings(timeline)
    result["duration_s"] = current_duration if duration is None else duration
    result["loop"] = current_loop if loop is None else loop
    return result


def _finish(result):
    return validate(result)


def set_duration(timeline, seconds) -> dict:
    seconds = round(_ranged(seconds, DURATION_MIN, DURATION_MAX, "Timeline duration"), 4) + 0.0
    return _finish(_base(timeline, duration=seconds))


def retime(timeline, factor) -> dict:
    factor = _finite(factor, "Retime factor")
    if factor <= 0:
        raise ValueError("Retime factor must be positive")
    timeline = validate(timeline)
    if not timeline:
        return {}
    result = copy.deepcopy(timeline)

    def scaled(value, low, high, label):
        value = round(value * factor, 4) + 0.0
        if not low <= value <= high:
            raise ValueError(f"Retiming would put the animation timeline's {label} at "
                             f"{value:g} s, outside {low:g} .. {high:g} s.")
        return value

    result["duration_s"] = scaled(timeline["duration_s"], DURATION_MIN, DURATION_MAX,
                                  "duration")
    for clip in result.get("clips", []):
        clip["start_s"] = scaled(clip["start_s"], 0.0, DURATION_MAX, "clip start")
        clip["duration_s"] = scaled(clip["duration_s"], STRIP_MIN, DURATION_MAX, "clip length")
    for name in ("poses", "moves"):
        for key in result.get(name, []):
            key["time_s"] = scaled(key["time_s"], 0.0, DURATION_MAX, "key time")
    if result.get("fx"):
        try:
            result["fx"] = stage_fx.retime(result["fx"], factor)
        except ValueError as exc:
            raise ValueError(f"Retiming would break the animation timeline: {exc}") from exc
    if result.get("constraints"):
        try:
            result["constraints"] = stage_constraints.retime(result["constraints"], factor)
        except ValueError as exc:
            raise ValueError(f"Retiming would break the animation timeline: {exc}") from exc
    try:
        return validate(result)
    except ValueError as exc:
        raise ValueError(f"Retiming would break the animation timeline: {exc}") from exc


def set_fx(timeline, cues) -> dict:
    result = _base(timeline)
    cues = stage_fx.validate(cues)
    if cues:
        result["fx"] = cues
    else:
        result.pop("fx", None)
    end = stage_fx.content_end(cues)
    if end > result["duration_s"]:
        result["duration_s"] = max(DURATION_MIN,
                                   min(DURATION_MAX, float(math.ceil(end - 1e-4))))
    return _finish(result)


def set_constraints(timeline, constraints) -> dict:
    result = _base(timeline)
    items = stage_constraints.validate(constraints)
    if items:
        result["constraints"] = items
    else:
        result.pop("constraints", None)
    end = stage_constraints.content_end(items)
    if end > result["duration_s"]:
        result["duration_s"] = max(DURATION_MIN,
                                   min(DURATION_MAX, float(math.ceil(end - 1e-4))))
    return _finish(result)


def set_loop(timeline, loop) -> dict:
    return _finish(_base(timeline, loop=bool(loop)))


def strip_drives_legs(mask) -> bool:
    return (mask or "full") in LEG_STRIP_MASKS


def decode_strip_flags(flags: int) -> dict:
    """Decode a DLYANM01 strip flags word into loop, in_place, mask, additive and weight."""
    if isinstance(flags, bool) or not isinstance(flags, int) or flags < 0:
        raise ValueError("The clip strip flags are invalid")
    allowed = (STRIP_LOOP | STRIP_IN_PLACE | STRIP_MASK_BITS | STRIP_ADDITIVE
               | STRIP_ADDITIVE_REF_BITS | STRIP_WEIGHT_BITS)
    if flags & ~allowed:
        raise ValueError("The clip strip flags are invalid")
    mask_idx = (flags & STRIP_MASK_BITS) >> STRIP_MASK_SHIFT
    if mask_idx >= len(STRIP_MASKS):
        raise ValueError("The clip strip mask is invalid")
    add_ref_idx = (flags & STRIP_ADDITIVE_REF_BITS) >> STRIP_ADDITIVE_REF_SHIFT
    if add_ref_idx >= len(STRIP_ADDITIVE_REFS) or (add_ref_idx != 0 and not (flags & STRIP_ADDITIVE)):
        raise ValueError("The clip strip additive_ref is invalid")
    w_raw = (flags & STRIP_WEIGHT_BITS) >> STRIP_WEIGHT_SHIFT
    if w_raw > 101:
        raise ValueError("The clip strip weight is invalid")
    weight = 1.0 if w_raw == 0 else round((w_raw - 1) / 100.0, 2) + 0.0
    return {
        "loop": bool(flags & STRIP_LOOP),
        "in_place": bool(flags & STRIP_IN_PLACE),
        "mask": STRIP_MASKS[mask_idx],
        "additive": bool(flags & STRIP_ADDITIVE),
        "additive_ref": STRIP_ADDITIVE_REFS[add_ref_idx],
        "weight": weight,
    }


def add_strip(timeline, uid, clip_id, start, length, *, path=None, trim_in=0.0, speed=1.0,
              loop=True, in_place=True, mask=None, additive=None, weight=None) -> tuple[dict, int]:
    result = _base(timeline)
    strip = {"uid": uid, "clip_id": clip_id, "start_s": start, "duration_s": length,
             "trim_in_s": trim_in, "speed": speed, "loop": loop, "in_place": in_place}
    if path:
        strip["path"] = path
    if mask is not None and mask != "full":
        strip["mask"] = mask
    if additive:
        strip["additive"] = True
    if weight is not None and weight < 0.995:
        strip["weight"] = weight
    clips = result.setdefault("clips", [])
    if len(clips) >= MAX_STRIPS:
        raise ValueError(f"The timeline holds at most {MAX_STRIPS} clip strips")
    clips.append(strip)
    return _finish(result), len(clips) - 1


def update_strip(timeline, index, *, start=None, length=None, trim_in=None, speed=None,
                 loop=None, in_place=None, mask=None, additive=None, weight=None) -> dict:
    result = _base(timeline)
    clips = result.get("clips", [])
    if not 0 <= index < len(clips):
        raise ValueError("Choose a clip strip first")
    strip = clips[index]
    for name, value in (("start_s", start), ("duration_s", length), ("trim_in_s", trim_in),
                        ("speed", speed), ("loop", loop), ("in_place", in_place)):
        if value is not None:
            strip[name] = value
    if mask is not None:
        if mask == "full":
            strip.pop("mask", None)
        else:
            strip["mask"] = mask
    if additive is not None:
        if additive:
            strip["additive"] = True
        else:
            strip.pop("additive", None)
    if weight is not None:
        if weight >= 0.995:
            strip.pop("weight", None)
        else:
            strip["weight"] = weight
    return _finish(result)


CLIPBOARD_LISTS = ("clips", "poses", "moves")
DUPLICATE_NUDGE = 0.25


def item_span(name, item) -> tuple[float, float]:
    if name == "clips":
        start = float(item["start_s"])
        return start, start + float(item["duration_s"])
    time_s = float(item["time_s"])
    return time_s, time_s


def paste_offset(spans, target, duration, *, grow=False) -> float:
    if not spans:
        return 0.0
    first = min(start for start, _end in spans)
    last = max(end for _start, end in spans)
    limit = DURATION_MAX if grow else float(duration)
    offset = float(target) - first
    if last - first <= limit:
        offset = min(offset, limit - last)
    return max(offset, -first)


def paste_items(timeline, items, offset, *, grow=False) -> dict:
    """``timeline`` with copies of clipboard ``items`` (``(list name, item)``,
    the name one of :data:`CLIPBOARD_LISTS`) shifted by ``offset`` seconds. A
    pasted key replaces a key of its object at the same time (as a capture
    does); ``grow`` lets the duration grow to hold the pasted content."""
    result = _base(timeline)
    duration = result["duration_s"]
    end = 0.0
    for name, item in items:
        if name not in CLIPBOARD_LISTS:
            raise ValueError("Only clip strips, pose keys and move keys paste on the Anim timeline")
        copy_ = copy.deepcopy(item)
        if name == "clips":
            copy_["start_s"] = round(max(0.0, float(copy_["start_s"]) + offset), 4) + 0.0
            clips = result.setdefault("clips", [])
            if len(clips) >= MAX_STRIPS:
                raise ValueError(f"The timeline holds at most {MAX_STRIPS} clip strips")
            clips.append(copy_)
            end = max(end, copy_["start_s"] + float(copy_["duration_s"]))
        else:
            copy_["time_s"] = round(min(DURATION_MAX, max(0.0, float(copy_["time_s"]) + offset)),
                                    4) + 0.0
            keys = result.setdefault(name, [])
            for index, existing in enumerate(keys):
                if (existing["uid"] == copy_["uid"]
                        and abs(existing["time_s"] - copy_["time_s"]) < SAME_TIME):
                    keys[index] = copy_
                    break
            else:
                limit = MAX_POSE_KEYS if name == "poses" else MAX_MOVE_KEYS
                if len(keys) >= limit:
                    raise ValueError(f"The timeline holds at most {limit} {name[:-1]} keys")
                keys.append(copy_)
            end = max(end, copy_["time_s"])
    if end > duration:
        if not grow:
            raise ValueError("The pasted items do not fit on the timeline")
        result["duration_s"] = max(DURATION_MIN, min(DURATION_MAX, float(math.ceil(end - 1e-4))))
    return _finish(result)


def chain_blend(blend, previous_length, length) -> float:
    values = [float(v) for v in (blend, previous_length, length)]
    if not all(math.isfinite(v) for v in values):
        return 0.0
    blend = min(CHAIN_BLEND_MAX, max(0.0, values[0]))
    return max(0.0, min(blend, values[1] * CHAIN_BLEND_SHARE, values[2] * CHAIN_BLEND_SHARE))


def _chain_anchor(strips, at_time):
    hit = None
    for index, strip in strips:
        if strip["start_s"] - 1e-4 <= at_time <= strip_end(strip) + 1e-4 and (
                hit is None or strip_end(strip) >= strip_end(hit[1])):
            hit = (index, strip)
    while hit is not None:
        reach = strip_end(hit[1])
        later = [(index, strip) for index, strip in strips
                 if strip["start_s"] <= reach + 1e-4 and strip_end(strip) > reach + 1e-4]
        if not later:
            break
        hit = max(later, key=lambda item: strip_end(item[1]))
    return hit


def plan_chain(timeline, uid, length, blend=CHAIN_BLEND_DEFAULT, *, at_time=None) -> dict | None:
    timeline = timeline or {}
    duration, _loop = settings(timeline)
    length = float(length)
    if not math.isfinite(length) or length < STRIP_MIN:
        length = STRIP_MIN
    strips = [(index, strip) for index, strip in enumerate(timeline.get("clips", []))
              if strip["uid"] == uid]
    at = None
    if at_time is not None:
        try:
            at = float(at_time)
        except (TypeError, ValueError):
            at = None
        if at is not None and not math.isfinite(at):
            at = None
    if at is not None:
        at = round(min(DURATION_MAX, max(0.0, at)), 4) + 0.0
        hit = _chain_anchor(strips, at)
    else:
        hit = None
        for index, strip in strips:
            if hit is None or strip_end(strip) >= strip_end(hit[1]):
                hit = (index, strip)
    start = overlap = 0.0
    after = None
    if hit is not None:
        after, last = hit
        overlap = chain_blend(blend, last["duration_s"], length)
        start = round(max(0.0, strip_end(last) - overlap), 4) + 0.0
        overlap = max(0.0, strip_end(last) - start)
    elif at is not None:
        start = at
    if start > DURATION_MAX - STRIP_MIN:
        return None
    length = min(length, DURATION_MAX - start)
    end = start + length
    if end > duration:
        duration = min(DURATION_MAX, float(math.ceil(end - 1e-4)))
    return {"start_s": start, "duration_s": length, "blend_s": overlap,
            "timeline_s": max(DURATION_MIN, duration), "after": after}


def chain_strip(timeline, uid, clip_id, length, blend=CHAIN_BLEND_DEFAULT, *, path=None,
                trim_in=0.0, speed=1.0, loop=True, in_place=True, at_time=None) -> tuple[dict, int]:
    plan = plan_chain(timeline, uid, length, blend, at_time=at_time)
    if plan is None:
        raise ValueError(f"The timeline ends at {DURATION_MAX:g} s; there is no room to chain")
    result, index = add_strip(timeline, uid, clip_id, plan["start_s"], plan["duration_s"],
                              path=path, trim_in=trim_in, speed=speed, loop=loop,
                              in_place=in_place)
    if plan["timeline_s"] > settings(result)[0]:
        result = set_duration(result, plan["timeline_s"])
    return result, index


def chain_count(timeline, uid) -> int:
    return sum(1 for strip in (timeline or {}).get("clips", []) if strip["uid"] == uid)


def delete_strip(timeline, index) -> dict:
    result = _base(timeline)
    clips = result.get("clips", [])
    if not 0 <= index < len(clips):
        raise ValueError("Choose a clip strip first")
    del clips[index]
    return _finish(result)


def _capture(result, name, key, limit):
    keys = result.setdefault(name, [])
    for index, existing in enumerate(keys):
        if existing["uid"] == key["uid"] and abs(existing["time_s"] - key["time_s"]) < SAME_TIME:
            key["easing"] = existing.get("easing", DEFAULT_EASING)
            if "bezier" in existing:
                key["bezier"] = list(existing["bezier"])
            keys[index] = key
            return index
    if len(keys) >= limit:
        raise ValueError(f"The timeline holds at most {limit} {name[:-1]} keys")
    keys.append(key)
    return len(keys) - 1


def has_cloth_track(timeline, uid) -> bool:
    return any(key["uid"] == uid and "cloth" in key for key in (timeline or {}).get("poses", []))


def capture_pose(timeline, uid, time_s, pose, easing=DEFAULT_EASING, *,
                 cloth=None) -> tuple[dict, int]:
    result = _base(timeline)
    time_s = _time(time_s, "Pose key time")
    if cloth is None:
        existing = key_at(result, "poses", uid, time_s)
        cloth = has_cloth_track(result, uid) or (
            existing is not None and "cloth" in result["poses"][existing])
    key = {"uid": uid, "time_s": time_s, "easing": easing, "pose": pose_layers(pose)}
    if cloth:
        key["cloth"] = rig_pose.cloth_of(pose or {})
    index = _capture(result, "poses", key, MAX_POSE_KEYS)
    return _finish(result), index


def _flag_of(obj, name) -> bool:
    value = obj.get(name, False) if isinstance(obj, dict) else getattr(obj, name, False)
    return bool(value() if callable(value) else value)


def _is_light(obj) -> bool:
    kind = obj.get("kind", "") if isinstance(obj, dict) else getattr(obj, "kind", "")
    return kind in ("light", "plume", "fog_volume") or _flag_of(obj, "is_light") or _flag_of(obj, "is_plume") or _flag_of(obj, "is_fog_volume")


def move_values(obj) -> dict:
    get = (lambda name, default=None: getattr(obj, name, default)) if not isinstance(obj, dict) \
        else (lambda name, default=None: obj.get(name, default))
    values = {"position": list(get("position", (0.0, 0.0, 0.0))),
              "angles": list(get("angles", (0.0, 0.0, 0.0))),
              "scale": float(get("scale", 1.0)),
              "visible": bool(get("visible", True))}
    if _is_light(obj):
        values["intensity"] = float(get("intensity", 1.0))
        values["color"] = list(get("color", (1.0, 1.0, 1.0)))
        for name in _SHAPE_FIELDS:
            values[name] = float(get(name, SHAPE_DEFAULTS[name]))
        values["softness"] = float(get("softness", 0.0) or 0.0)
    return values


def capture_move(timeline, uid, time_s, obj, easing=DEFAULT_MOVE_EASING) -> tuple[dict, int]:
    from .shot_history import clone_plain
    if timeline is None or timeline == {}:
        result = _base(timeline)
        key = {"uid": uid, "time_s": _time(time_s, "Move key time"), "easing": easing,
               **move_values(obj)}
        index = _capture(result, "moves", key, MAX_MOVE_KEYS)
        return _finish(result), index
    if not isinstance(timeline, dict) or not _TIMELINE_FIELD_SET.issuperset(timeline):
        result = _base(timeline)
        key = {"uid": uid, "time_s": _time(time_s, "Move key time"), "easing": easing,
               **move_values(obj)}
        index = _capture(result, "moves", key, MAX_MOVE_KEYS)
        return _finish(result), index
    duration = round(_ranged(timeline.get("duration_s", DURATION_DEFAULT), DURATION_MIN,
                             DURATION_MAX, "Anim timeline duration"), 4) + 0.0
    loop = _flag(timeline.get("loop"), True, "Anim timeline loop")
    raw_moves = timeline.get("moves", [])
    if not isinstance(raw_moves, list):
        result = _base(timeline)
        key = {"uid": uid, "time_s": _time(time_s, "Move key time"), "easing": easing,
               **move_values(obj)}
        index = _capture(result, "moves", key, MAX_MOVE_KEYS)
        return _finish(result), index
    raw_key = {"uid": uid, "time_s": _time(time_s, "Move key time"), "easing": easing,
               **move_values(obj)}
    moves = clone_plain(raw_moves)
    # Match _capture semantics: overwrite an existing key within SAME_TIME preserving easing/bezier.
    target_uid = _uid(raw_key["uid"], "Anim timeline move uid")
    target_time = raw_key["time_s"]
    hit_index = -1
    for idx, existing in enumerate(moves):
        if existing["uid"] == target_uid and abs(existing["time_s"] - target_time) < SAME_TIME:
            raw_key["easing"] = existing.get("easing", DEFAULT_EASING)
            if "bezier" in existing:
                raw_key["bezier"] = list(existing["bezier"])
            hit_index = idx
            break
    validated_key = _move_key(raw_key, "Anim timeline move")
    if hit_index >= 0:
        moves[hit_index] = validated_key
        index = hit_index
    else:
        if len(moves) >= MAX_MOVE_KEYS:
            raise ValueError(f"The timeline holds at most {MAX_MOVE_KEYS} move keys")
        for existing in moves:
            if existing["uid"] == target_uid and abs(existing["time_s"] - validated_key["time_s"]) < 1e-6:
                raise ValueError("Anim timeline holds two keys at one time for one object")
        moves.append(validated_key)
        index = len(moves) - 1
    result = {"duration_s": duration, "loop": loop}
    for name in ("clips", "poses", "fx", "constraints"):
        items = timeline.get(name)
        if items:
            result[name] = clone_plain(items)
    result["moves"] = moves
    return result, index


def _find_same_time(sorted_pairs: list[tuple[float, int]], target_t: float) -> int:
    """Return the lowest list index in ``sorted_pairs`` within ``SAME_TIME`` of ``target_t``, or -1."""
    if not sorted_pairs:
        return -1
    pos = bisect_left(sorted_pairs, (target_t - SAME_TIME, -1))
    hit_idx = -1
    n = len(sorted_pairs)
    while pos < n:
        t_val, list_idx = sorted_pairs[pos]
        if t_val - target_t >= SAME_TIME:
            break
        if abs(t_val - target_t) < SAME_TIME:
            if hit_idx < 0 or list_idx < hit_idx:
                hit_idx = list_idx
        pos += 1
    return hit_idx


def batch_capture(timeline, *, poses=(), moves=()) -> dict:
    """Apply many pose and/or move captures to ``timeline`` in one O(K log K) pass.

    Clones and validates the base timeline once, indexes existing keys per uid,
    validates each incoming key once, enforces key/row budgets once, and runs
    ``_no_twins`` once.

    Each entry in ``poses`` may be a tuple ``(uid, time_s, pose[, easing[, cloth]])``
    or a dict with keys ``uid``, ``time_s``, ``pose`` (and optional ``easing``, ``cloth``).
    Each entry in ``moves`` may be a tuple ``(uid, time_s, obj[, easing])`` or a dict
    with keys ``uid``, ``time_s``, ``obj`` (and optional ``easing``).
    """
    result = _base(timeline)

    if poses:
        pose_list = result.setdefault("poses", [])
        cloth_counts: dict[int, int] = {}
        pose_index: dict[int, list[tuple[float, int]]] = {}
        for idx, existing in enumerate(pose_list):
            insort(pose_index.setdefault(existing["uid"], []), (existing["time_s"], idx))
            if "cloth" in existing:
                cloth_counts[existing["uid"]] = cloth_counts.get(existing["uid"], 0) + 1

        for item in poses:
            if isinstance(item, dict):
                uid = item["uid"]
                time_s = item["time_s"]
                pose = item["pose"]
                easing = item.get("easing", DEFAULT_EASING)
                cloth = item.get("cloth", None)
            else:
                n_item = len(item)
                uid, time_s, pose = item[0], item[1], item[2]
                easing = item[3] if n_item > 3 else DEFAULT_EASING
                cloth = item[4] if n_item > 4 else None
            t_val = _time(time_s, "Pose key time")
            uid_val = _uid(uid, "Anim timeline pose uid")
            pairs = pose_index.setdefault(uid_val, [])
            hit_idx = _find_same_time(pairs, t_val)
            if cloth is None:
                cloth = (cloth_counts.get(uid_val, 0) > 0) or (
                    hit_idx >= 0 and "cloth" in pose_list[hit_idx]
                )
            raw_key = {"uid": uid_val, "time_s": t_val, "easing": easing, "pose": pose_layers(pose)}
            if cloth:
                raw_key["cloth"] = rig_pose.cloth_of(pose or {})
            if hit_idx >= 0:
                existing = pose_list[hit_idx]
                had_cloth = "cloth" in existing
                old_t = existing["time_s"]
                raw_key["easing"] = existing.get("easing", DEFAULT_EASING)
                if "bezier" in existing:
                    raw_key["bezier"] = list(existing["bezier"])
                validated = _pose_key(raw_key, f"Anim timeline pose {hit_idx}")
                pose_list[hit_idx] = validated
                if validated["time_s"] != old_t:
                    pairs.remove((old_t, hit_idx))
                    insort(pairs, (validated["time_s"], hit_idx))
                has_cloth = "cloth" in validated
                if has_cloth != had_cloth:
                    cloth_counts[uid_val] = max(0, cloth_counts.get(uid_val, 0) + (1 if has_cloth else -1))
            else:
                if len(pose_list) >= MAX_POSE_KEYS:
                    raise ValueError(f"The timeline holds at most {MAX_POSE_KEYS} pose keys")
                validated = _pose_key(raw_key, f"Anim timeline pose {len(pose_list)}")
                new_idx = len(pose_list)
                pose_list.append(validated)
                insort(pairs, (validated["time_s"], new_idx))
                if "cloth" in validated:
                    cloth_counts[uid_val] = cloth_counts.get(uid_val, 0) + 1

        total_pose_rows = sum(
            rig_pose.row_count(k["pose"]) + ("cloth" in k) for k in pose_list
        )
        if total_pose_rows > MAX_POSE_ROWS:
            raise ValueError("Anim timeline pose keys hold too many bones")
        _no_twins(pose_list, "Anim timeline")

    if moves:
        move_list = result.setdefault("moves", [])
        move_index: dict[int, list[tuple[float, int]]] = {}
        for idx, existing in enumerate(move_list):
            insort(move_index.setdefault(existing["uid"], []), (existing["time_s"], idx))

        for item in moves:
            if isinstance(item, dict):
                uid = item["uid"]
                time_s = item["time_s"]
                obj = item["obj"]
                easing = item.get("easing", DEFAULT_MOVE_EASING)
            else:
                uid, time_s, obj = item[0], item[1], item[2]
                easing = item[3] if len(item) > 3 else DEFAULT_MOVE_EASING
            t_val = _time(time_s, "Move key time")
            uid_val = _uid(uid, "Anim timeline move uid")
            pairs = move_index.setdefault(uid_val, [])
            hit_idx = _find_same_time(pairs, t_val)
            raw_key = {"uid": uid_val, "time_s": t_val, "easing": easing, **move_values(obj)}
            if hit_idx >= 0:
                existing = move_list[hit_idx]
                old_t = existing["time_s"]
                raw_key["easing"] = existing.get("easing", DEFAULT_EASING)
                if "bezier" in existing:
                    raw_key["bezier"] = list(existing["bezier"])
                validated = _move_key(raw_key, f"Anim timeline move {hit_idx}")
                move_list[hit_idx] = validated
                if validated["time_s"] != old_t:
                    pairs.remove((old_t, hit_idx))
                    insort(pairs, (validated["time_s"], hit_idx))
            else:
                if len(move_list) >= MAX_MOVE_KEYS:
                    raise ValueError(f"The timeline holds at most {MAX_MOVE_KEYS} move keys")
                validated = _move_key(raw_key, f"Anim timeline move {len(move_list)}")
                new_idx = len(move_list)
                move_list.append(validated)
                insort(pairs, (validated["time_s"], new_idx))

        _no_twins(move_list, "Anim timeline")

    if not any(result.get(name) for name in ("clips", "poses", "moves", "fx", "constraints")):
        return {}
    out = {"duration_s": result["duration_s"], "loop": result["loop"]}
    for name in ("clips", "poses", "moves", "fx", "constraints"):
        items = result.get(name)
        if items:
            out[name] = items
    return out


def _key_list(result, name, index):
    keys = result.get(name, [])
    if not 0 <= index < len(keys):
        raise ValueError("Choose a keyframe first")
    return keys


def retime_key(timeline, name, index, time_s) -> dict:
    result = _base(timeline)
    keys = _key_list(result, name, index)
    time_s = _time(time_s, "Key time")
    for other_index, other in enumerate(keys):
        if other_index != index and other["uid"] == keys[index]["uid"] \
                and abs(other["time_s"] - time_s) < SAME_TIME:
            raise ValueError("Another key of this object sits at that time")
    keys[index]["time_s"] = time_s
    return _finish(result)


def set_key_easing(timeline, name, index, easing) -> dict:
    result = _base(timeline)
    keys = _key_list(result, name, index)
    keys[index]["easing"] = _easing(easing, "Key")
    keys[index].pop("bezier", None)
    return _finish(result)


def set_key_bezier(timeline, name, index, handles) -> dict:
    """Custom Bezier ``handles`` ``[x1, y1, x2, y2]`` on key ``index``'s
    segment to its next key, clamped (x 0..1, y -0.5..1.5) onto the wire grid."""
    result = _base(timeline)
    keys = _key_list(result, name, index)
    keys[index]["bezier"] = quantize_bezier(handles)
    keys[index]["easing"] = "smooth"
    return _finish(result)


def _unique_key_targets(result, targets) -> list[tuple[str, int]]:
    seen: set[tuple[str, int]] = set()
    ordered: list[tuple[str, int]] = []
    for name, index in targets:
        if name not in ("poses", "moves"):
            continue
        _key_list(result, name, index)
        pair = (name, int(index))
        if pair not in seen:
            seen.add(pair)
            ordered.append(pair)
    return ordered


def _apply_batch_key_times(result, updates: dict[tuple[str, int], float], *,
                           grow: bool = False, action_label: str = "Retiming") -> dict:
    if not updates:
        return _finish(result)
    selected = set(updates.keys())
    max_t = 0.0
    for (name, index), new_t in updates.items():
        if not math.isfinite(new_t) or new_t < 0.0 or new_t > DURATION_MAX:
            raise ValueError(f"{action_label} would move a key outside 0 .. {DURATION_MAX:g} s")
        max_t = max(max_t, new_t)
    tracks: dict[tuple[str, int], list[float]] = {}
    for name in ("poses", "moves"):
        keys = result.get(name, [])
        for idx, key in enumerate(keys):
            t = updates[(name, idx)] if (name, idx) in selected else float(key["time_s"])
            tracks.setdefault((name, int(key["uid"])), []).append(t)
    for times in tracks.values():
        times.sort()
        for prev, nxt in zip(times, times[1:]):
            if abs(nxt - prev) < SAME_TIME:
                raise ValueError(f"{action_label} would overlap two keys on the same track")
    for (name, index), new_t in updates.items():
        result[name][index]["time_s"] = round(float(new_t), 4) + 0.0
    if grow and max_t > result["duration_s"]:
        result["duration_s"] = max(DURATION_MIN, min(DURATION_MAX, float(math.ceil(max_t - 1e-4))))
    return _finish(result)


def batch_set_key_easing(timeline, targets, easing) -> dict:
    result = _base(timeline)
    chosen = _unique_key_targets(result, targets)
    if not chosen:
        raise ValueError("Select at least one pose or move key first")
    ease = _easing(easing, "Key")
    for name, index in chosen:
        result[name][index]["easing"] = ease
        result[name][index].pop("bezier", None)
    return _finish(result)


def reverse_keys(timeline, targets) -> dict:
    result = _base(timeline)
    chosen = _unique_key_targets(result, targets)
    if len(chosen) < 2:
        raise ValueError("Select at least two keys to reverse timing")
    times = [float(result[name][index]["time_s"]) for name, index in chosen]
    t_min, t_max = min(times), max(times)
    if t_max - t_min < SAME_TIME:
        return _finish(result)
    updates = {
        (name, index): round(min(DURATION_MAX, max(0.0, t_min + t_max - float(result[name][index]["time_s"]))), 4) + 0.0
        for name, index in chosen
    }
    return _apply_batch_key_times(result, updates, grow=False, action_label="Reversing keys")


def space_keys_evenly(timeline, targets) -> dict:
    result = _base(timeline)
    chosen = _unique_key_targets(result, targets)
    groups: dict[tuple[str, int], list[tuple[float, int]]] = {}
    for name, index in chosen:
        key = result[name][index]
        groups.setdefault((name, int(key["uid"])), []).append((float(key["time_s"]), index))
    updates: dict[tuple[str, int], float] = {}
    spaced_any = False
    for (name, _uid), entries in groups.items():
        if len(entries) < 3:
            continue
        entries.sort(key=lambda pair: (pair[0], pair[1]))
        first_t, last_t = entries[0][0], entries[-1][0]
        if last_t - first_t < SAME_TIME * (len(entries) - 1):
            continue
        spaced_any = True
        step = (last_t - first_t) / float(len(entries) - 1)
        for rank, (_old_t, idx) in enumerate(entries):
            new_t = first_t if rank == 0 else (last_t if rank == len(entries) - 1 else first_t + step * rank)
            updates[(name, idx)] = round(new_t, 4) + 0.0
    if not spaced_any:
        raise ValueError("Select at least three keys on a track to space evenly")
    return _apply_batch_key_times(result, updates, grow=False, action_label="Spacing keys")


def scale_keys(timeline, targets, factor, *, grow: bool = True) -> dict:
    factor = _finite(factor, "Scale factor")
    if not 0.25 <= factor <= 4.0 or abs(factor - 1.0) < 1e-4:
        raise ValueError("Choose a timing scale between 0.25x and 4.0x")
    result = _base(timeline)
    chosen = _unique_key_targets(result, targets)
    if len(chosen) < 2:
        raise ValueError("Select at least two keys to scale timing")
    times = [float(result[name][index]["time_s"]) for name, index in chosen]
    anchor = min(times)
    if max(times) - anchor < SAME_TIME:
        return _finish(result)
    updates = {
        (name, index): round(anchor + (float(result[name][index]["time_s"]) - anchor) * factor, 4) + 0.0
        for name, index in chosen
    }
    return _apply_batch_key_times(result, updates, grow=grow, action_label="Scaling keys")


MOVE_CHANNELS = ("x", "y", "z", "pitch", "yaw", "roll", "scale", "intensity", "softness",
                 "color_r", "color_g", "color_b", "radius", "inner_cone", "outer_cone")
FACE_CURVE_DETAILS = ("strength", "blink", "smile", "brows", "brow_tilt", "squint", "sneer",
                      "pucker", "jaw")
FACE_LR_CURVE_DETAILS = ("blink_delta", "smile_delta", "brows_delta", "squint_delta",
                         "cheek_l", "cheek_r", "upper_lip", "lower_lip")


def set_key_value(timeline, name, index, channel, value) -> dict:
    result = _base(timeline)
    keys = _key_list(result, name, index)
    key = keys[index]
    if isinstance(channel, bool) or not isinstance(channel, int):
        raise ValueError("Choose a graph channel")
    value = _finite(value, "Key value")
    if name == "moves":
        if not 0 <= channel < len(MOVE_CHANNELS):
            raise ValueError("Choose a graph channel")
        if channel < 3:
            key["position"][channel] = _ranged(value, -POSITION_LIMIT, POSITION_LIMIT,
                                               "Key position")
        elif channel < 6:
            key["angles"][channel - 3] = _ranged(value, -ANGLE_LIMIT, ANGLE_LIMIT, "Key angle")
        elif channel == 6:
            key["scale"] = round(min(max(value, SCALE_RANGE[0]), SCALE_RANGE[1]), 4) + 0.0
        else:
            if key.get("intensity") is None:
                raise ValueError("Intensity and softness belong to a light key")
            if channel in (9, 10, 11):
                color = list(key.get("color", (1.0, 1.0, 1.0)))
                color[channel - 9] = round(min(max(value, 0.0), 1.0), 4) + 0.0
                key["color"] = color
            else:
                low, high = {
                    7: INTENSITY_RANGE, 8: SOFTNESS_RANGE,
                    12: RADIUS_RANGE, 13: INNER_CONE_RANGE, 14: OUTER_CONE_RANGE,
                }[channel]
                key[MOVE_CHANNELS[channel]] = round(min(max(value, low), high), 4) + 0.0
    elif name == "poses":
        if not 0 <= channel < len(rig_pose.DETAIL_IDS) \
                or (rig_pose.DETAIL_IDS[channel] not in FACE_CURVE_DETAILS
                    and rig_pose.DETAIL_IDS[channel] not in FACE_LR_CURVE_DETAILS):
            raise ValueError("Choose a face channel")
        detail = rig_pose.DETAIL_IDS[channel]
        group = next(group for group, names in rig_pose.GROUP_DETAILS.items()
                     if detail in names)
        low, high = rig_pose.DETAIL_RANGES[detail]
        values = rig_pose.detail_values(key.get("pose") or {}, group)
        values[rig_pose.GROUP_DETAILS[group].index(detail)] = int(round(min(max(value, low),
                                                                             high)))
        key["pose"] = rig_pose.with_details(key.get("pose") or {}, group, values)
    else:
        raise ValueError("Choose a pose or move key")
    return _finish(result)


def delete_key(timeline, name, index) -> dict:
    result = _base(timeline)
    keys = _key_list(result, name, index)
    del keys[index]
    return _finish(result)


def delete_dense_stream(timeline, uid: int) -> dict:
    result = _base(timeline)
    target = int(uid)
    streams = [s for s in result.get("dense_streams", []) if int(s.get("uid", 0)) != target]
    result["dense_streams"] = streams
    return _finish(result)


def retime_dense_stream(timeline, uid: int, start_s: float) -> dict:
    result = _base(timeline)
    target = int(uid)
    clamped = round(max(0.0, min(DURATION_MAX, float(start_s))), 4) + 0.0
    updated = []
    for s in result.get("dense_streams", []):
        if int(s.get("uid", 0)) == target:
            copy_s = dict(s)
            copy_s["start_s"] = clamped
            updated.append(copy_s)
        else:
            updated.append(s)
    result["dense_streams"] = updated
    return _finish(result)


def clear_cloth_key(timeline, index) -> dict:
    result = _base(timeline)
    keys = _key_list(result, "poses", index)
    if "cloth" not in keys[index]:
        return _finish(result)
    keys[index].pop("cloth", None)
    if not keys[index].get("pose"):
        del keys[index]
    return _finish(result)


def key_at(timeline, name, uid, time_s):
    for index, key in enumerate((timeline or {}).get(name, [])):
        if key["uid"] == uid and abs(key["time_s"] - time_s) < SAME_TIME:
            return index
    return None


def has_track(timeline, name, uid) -> bool:
    return any(item["uid"] == uid for item in (timeline or {}).get(name, []))


def clear_moves(timeline, uid) -> dict:
    """Drop every move key of ``uid`` and keep the rest of the timeline.

    A prop's move keys hold its transform in the space it had when keyed:
    world for a free-standing prop, bone-local offsets for a held one.
    Attaching, detaching or moving a prop onto another bone changes that
    space, so object_picker clears the stale keys rather than feed world
    coordinates in as a bone offset (or the reverse)."""
    timeline = validate(timeline)
    if not timeline or not any(key["uid"] == uid for key in timeline.get("moves", [])):
        return timeline
    result = dict(timeline)
    result["moves"] = [key for key in result["moves"] if key["uid"] != uid]
    return validate(result)


def prune(timeline, objects) -> dict:
    timeline = validate(timeline)
    if not timeline:
        return {}
    uids = set()
    characters = set()
    for obj in objects or ():
        uid = getattr(obj, "uid", 0) if not isinstance(obj, dict) else obj.get("uid", 0)
        if uid:
            uids.add(uid)
            if _flag_of(obj, "is_character"):
                characters.add(uid)
    changed = False
    result = dict(timeline)
    for name, keep in (("clips", characters), ("poses", characters), ("moves", uids)):
        if name in result:
            orig = result[name]
            kept = [item for item in orig if item["uid"] in keep]
            if len(kept) != len(orig):
                result[name] = kept
                changed = True
    if "fx" in result:
        pruned_fx = stage_fx.prune(result["fx"], uids, characters=characters)
        if pruned_fx != result["fx"]:
            result["fx"] = pruned_fx
            changed = True
    if "constraints" in result:
        pruned_con = stage_constraints.prune(result["constraints"], uids)
        if pruned_con != result["constraints"]:
            result["constraints"] = pruned_con
            changed = True
    if not changed:
        return timeline
    return validate(result)


# -- DLYANM01 -------------------------------------------------------------------

def patch_header(data: bytearray, sequence: int, *, playhead: float = 0.0,
                 playhead_epoch: int = 0, autokey: bool = False) -> bytes:
    """Update only the 48-byte DLYANM01 header on an already-packed block buffer."""
    if isinstance(sequence, bool) or not isinstance(sequence, int) \
            or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    if isinstance(playhead_epoch, bool) or not isinstance(playhead_epoch, int) \
            or not 0 <= playhead_epoch <= 0xFFFFFFFF:
        raise ValueError("playhead_epoch must be an unsigned 32-bit integer")
    magic, _seq, abi, old_flags, n_clips, n_poses, n_moves, n_rows, _ep, duration, _ph = (
        HEADER.unpack_from(data, 0)
    )
    playhead = min(duration, max(0.0, _finite(playhead, "Playhead")))
    flags = (old_flags & FLAG_LOOP) | (FLAG_AUTOKEY if autokey else 0)
    HEADER.pack_into(data, 0, magic, sequence, abi, flags, n_clips, n_poses,
                     n_moves, n_rows, playhead_epoch, duration, playhead)
    return data

def pack(sequence, timeline, objects=None, *, playhead=0.0, playhead_epoch=0,
         autokey=False) -> bytes:
    """The DLYANM01 block (``BLOCK_BYTES``) for one validated timeline.

    Rows of objects that are no longer placed are dropped (``objects`` None
    keeps every row; an empty list places nothing, so it drops them all). An
    empty timeline still publishes a valid empty block.
    """
    if isinstance(sequence, bool) or not isinstance(sequence, int) \
            or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    if isinstance(playhead_epoch, bool) or not isinstance(playhead_epoch, int) \
            or not 0 <= playhead_epoch <= 0xFFFFFFFF:
        raise ValueError("playhead_epoch must be an unsigned 32-bit integer")
    raw = timeline if isinstance(timeline, dict) else {}
    timeline = validate(timeline)
    duration, loop = settings(timeline) if timeline else idle_settings(raw)
    playhead = min(duration, max(0.0, _finite(playhead, "Playhead")))
    lights = None
    uids = None
    current = {}
    if objects is not None:
        uids = set()
        lights = set()
        for obj in objects:
            uid = getattr(obj, "uid", 0) if not isinstance(obj, dict) else obj.get("uid", 0)
            uids.add(uid)
            current[uid] = move_values(obj)
            if _is_light(obj):
                lights.add(uid)

    def placed(item):
        return uids is None or item["uid"] in uids

    clips = [c for c in timeline.get("clips", []) if placed(c)]
    poses = [p for p in timeline.get("poses", []) if placed(p)]
    moves = [m for m in timeline.get("moves", []) if placed(m)]
    data = bytearray(BLOCK_BYTES)
    rows = []
    for index, clip in enumerate(clips):
        flags = (STRIP_LOOP if clip["loop"] else 0) | (STRIP_IN_PLACE if clip["in_place"] else 0)
        mask_idx = STRIP_MASKS.index(clip.get("mask", "full"))
        if mask_idx:
            flags |= mask_idx << STRIP_MASK_SHIFT
        if clip.get("additive"):
            flags |= STRIP_ADDITIVE
        add_ref_idx = STRIP_ADDITIVE_REFS.index(clip.get("additive_ref", "bind"))
        if add_ref_idx:
            flags |= add_ref_idx << STRIP_ADDITIVE_REF_SHIFT
        weight = clip.get("weight", 1.0)
        if weight < 0.995:
            enc = 1 + int(round(min(max(weight, 0.0), 1.0) * 100.0))
            flags |= enc << STRIP_WEIGHT_SHIFT
        STRIP.pack_into(data, STRIPS_OFFSET + index * STRIP.size, clip["uid"], clip["clip_id"],
                        flags, clip["start_s"], clip["duration_s"], clip["trim_in_s"],
                        clip["speed"])
    for index, key in enumerate(poses):
        payload = list(rig_pose.wire_rows(key["pose"]))
        if "cloth" in key:
            payload.append((rig_pose.CLOTH_KEY, *rig_pose.encode_cloth_row(key["cloth"])))
        POSE_KEY.pack_into(data, POSES_OFFSET + index * POSE_KEY.size, key["uid"],
                           _easing_word(key), len(rows), len(payload), key["time_s"])
        rows.extend(payload)
    if len(rows) > MAX_POSE_ROWS:
        raise ValueError("The timeline's pose keys hold too many bones")
    for index, row in enumerate(rows):
        POSE_ROW.pack_into(data, ROWS_OFFSET + index * POSE_ROW.size, *row)
    for index, key in enumerate(moves):
        light = "intensity" in key and (lights is None or key["uid"] in lights)
        now = current.get(key["uid"], {})
        visible = key.get("visible", now.get("visible", True))
        shape = [key.get(name, now.get(name, SHAPE_DEFAULTS[name])) if light else 0.0
                 for name in _SHAPE_FIELDS]
        softness = 0.0
        if light:
            softness = (float(key["softness"]) if "softness" in key
                        else float(now.get("softness", 0.0)))
        MOVE_KEY.pack_into(data, MOVES_OFFSET + index * MOVE_KEY.size, key["uid"],
                           _easing_word(key),
                           (MOVE_LIGHT if light else 0) | (0 if visible else MOVE_HIDDEN),
                           key["time_s"], *key["position"], *key["angles"], key["scale"],
                           key.get("intensity", 1.0) if light else 1.0,
                           *(key.get("color", (1.0, 1.0, 1.0)) if light else (1.0, 1.0, 1.0)),
                           *shape, softness)
    flags = (FLAG_LOOP if loop else 0) | (FLAG_AUTOKEY if autokey else 0)
    HEADER.pack_into(data, 0, MAGIC, sequence, ABI, flags, len(clips),
                     len(poses), len(moves), len(rows), playhead_epoch, duration, playhead)
    return bytes(data)


def pack_cached(cache: dict, sequence, timeline, objects=None, *, playhead=0.0,
                playhead_epoch=0, autokey=False) -> bytes:
    """Pack a DLYANM01 block reusing unchanged validated/packed sections.

    ``cache`` is a caller-owned dict (e.g. per-``NativeBridge`` instance). Each
    section (``clips``, ``poses``, ``moves``, ``fx``, ``constraints``) is keyed
    by a detached structural copy of its raw inputs so any in-place mutation is
    detected immediately while unchanged pose/clip sections skip validation,
    ``rig_pose.wire_rows``, and struct packing entirely.
    """
    from .shot_history import clone_plain

    if isinstance(sequence, bool) or not isinstance(sequence, int) \
            or not 0 <= sequence <= 0xFFFFFFFF:
        raise ValueError("sequence must be an unsigned 32-bit integer")
    if isinstance(playhead_epoch, bool) or not isinstance(playhead_epoch, int) \
            or not 0 <= playhead_epoch <= 0xFFFFFFFF:
        raise ValueError("playhead_epoch must be an unsigned 32-bit integer")

    if timeline is None or timeline == {}:
        duration, loop = idle_settings({})
        playhead_v = min(duration, max(0.0, _finite(playhead, "Playhead")))
        data = bytearray(BLOCK_BYTES)
        flags = (FLAG_LOOP if loop else 0) | (FLAG_AUTOKEY if autokey else 0)
        HEADER.pack_into(data, 0, MAGIC, sequence, ABI, flags, 0, 0, 0, 0,
                         playhead_epoch, duration, playhead_v)
        return bytes(data)

    if not isinstance(timeline, dict) or not _TIMELINE_FIELD_SET.issuperset(timeline):
        raise ValueError(
            "Anim timeline must hold only duration_s, loop, clips, poses, moves, fx and constraints"
        )
    duration = round(_ranged(timeline.get("duration_s", DURATION_DEFAULT), DURATION_MIN,
                             DURATION_MAX, "Anim timeline duration"), 4) + 0.0
    loop = _flag(timeline.get("loop"), True, "Anim timeline loop")

    uids = None
    lights = None
    obj_defaults = {}
    if objects is not None:
        uid_set = set()
        light_set = set()
        for obj in objects:
            if isinstance(obj, dict):
                uid = obj.get("uid", 0)
                is_l = _is_light(obj)
                vis = bool(obj.get("visible", True))
                if is_l:
                    obj_defaults[uid] = (
                        True, vis,
                        float(obj.get("radius", SHAPE_DEFAULTS["radius"])),
                        float(obj.get("inner_cone", SHAPE_DEFAULTS["inner_cone"])),
                        float(obj.get("outer_cone", SHAPE_DEFAULTS["outer_cone"])),
                        float(obj.get("softness", 0.0) or 0.0),
                    )
                    light_set.add(uid)
                else:
                    obj_defaults[uid] = (False, vis)
            else:
                uid = getattr(obj, "uid", 0)
                is_l = _is_light(obj)
                vis = bool(getattr(obj, "visible", True))
                if is_l:
                    obj_defaults[uid] = (
                        True, vis,
                        float(getattr(obj, "radius", SHAPE_DEFAULTS["radius"])),
                        float(getattr(obj, "inner_cone", SHAPE_DEFAULTS["inner_cone"])),
                        float(getattr(obj, "outer_cone", SHAPE_DEFAULTS["outer_cone"])),
                        float(getattr(obj, "softness", 0.0) or 0.0),
                    )
                    light_set.add(uid)
                else:
                    obj_defaults[uid] = (False, vis)
            uid_set.add(uid)
        uids = frozenset(uid_set)
        lights = frozenset(light_set)

    # 1. Clips section
    raw_clips = timeline.get("clips", [])
    clips_entry = cache.get("clips")
    if clips_entry is not None and clips_entry[1] == uids and clips_entry[0] == raw_clips:
        clips_bytes, n_clips, has_clips = clips_entry[2], clips_entry[3], clips_entry[4]
    else:
        if not isinstance(raw_clips, (list, tuple)):
            raise ValueError("Anim timeline clips must be a list")
        if len(raw_clips) > MAX_STRIPS:
            raise ValueError(f"Anim timeline holds at most {MAX_STRIPS} clips")
        valid_clips = [_clip(item, f"Anim timeline clip {i}") for i, item in enumerate(raw_clips)]
        placed_clips = [c for c in valid_clips if uids is None or c["uid"] in uids]
        n_clips = len(placed_clips)
        buf = bytearray(n_clips * STRIP.size)
        for index, clip in enumerate(placed_clips):
            cflags = (STRIP_LOOP if clip["loop"] else 0) | (STRIP_IN_PLACE if clip["in_place"] else 0)
            mask_idx = STRIP_MASKS.index(clip.get("mask", "full"))
            if mask_idx:
                cflags |= mask_idx << STRIP_MASK_SHIFT
            if clip.get("additive"):
                cflags |= STRIP_ADDITIVE
            add_ref_idx = STRIP_ADDITIVE_REFS.index(clip.get("additive_ref", "bind"))
            if add_ref_idx:
                cflags |= add_ref_idx << STRIP_ADDITIVE_REF_SHIFT
            weight = clip.get("weight", 1.0)
            if weight < 0.995:
                enc = 1 + int(round(min(max(weight, 0.0), 1.0) * 100.0))
                cflags |= enc << STRIP_WEIGHT_SHIFT
            STRIP.pack_into(buf, index * STRIP.size, clip["uid"], clip["clip_id"],
                            cflags, clip["start_s"], clip["duration_s"], clip["trim_in_s"],
                            clip["speed"])
        clips_bytes = bytes(buf)
        has_clips = bool(valid_clips)
        cache["clips"] = (clone_plain(raw_clips), uids, clips_bytes, n_clips, has_clips)

    # 2. Poses + rows section
    raw_poses = timeline.get("poses", [])
    poses_entry = cache.get("poses")
    if poses_entry is not None and poses_entry[1] == uids and poses_entry[0] == raw_poses:
        poses_bytes, n_poses, rows_bytes, n_rows, has_poses = (
            poses_entry[2], poses_entry[3], poses_entry[4], poses_entry[5], poses_entry[6]
        )
    else:
        if not isinstance(raw_poses, (list, tuple)):
            raise ValueError("Anim timeline poses must be a list")
        if len(raw_poses) > MAX_POSE_KEYS:
            raise ValueError(f"Anim timeline holds at most {MAX_POSE_KEYS} poses")
        valid_poses = []
        total_pose_rows = 0
        for index, item in enumerate(raw_poses):
            vp = _pose_key(item, f"Anim timeline pose {index}")
            total_pose_rows += rig_pose.row_count(vp["pose"]) + ("cloth" in vp)
            valid_poses.append(vp)
        if total_pose_rows > MAX_POSE_ROWS:
            raise ValueError("Anim timeline pose keys hold too many bones")
        _no_twins(valid_poses, "Anim timeline")
        placed_poses = [p for p in valid_poses if uids is None or p["uid"] in uids]
        n_poses = len(placed_poses)
        pbuf = bytearray(n_poses * POSE_KEY.size)
        rows = []
        for index, key in enumerate(placed_poses):
            payload = list(rig_pose.wire_rows(key["pose"]))
            if "cloth" in key:
                payload.append((rig_pose.CLOTH_KEY, *rig_pose.encode_cloth_row(key["cloth"])))
            POSE_KEY.pack_into(pbuf, index * POSE_KEY.size, key["uid"],
                               _easing_word(key), len(rows), len(payload), key["time_s"])
            rows.extend(payload)
        if len(rows) > MAX_POSE_ROWS:
            raise ValueError("The timeline's pose keys hold too many bones")
        n_rows = len(rows)
        rbuf = bytearray(n_rows * POSE_ROW.size)
        for index, row in enumerate(rows):
            POSE_ROW.pack_into(rbuf, index * POSE_ROW.size, *row)
        poses_bytes = bytes(pbuf)
        rows_bytes = bytes(rbuf)
        has_poses = bool(valid_poses)
        cache["poses"] = (clone_plain(raw_poses), uids, poses_bytes, n_poses, rows_bytes, n_rows, has_poses)

    # 3. Moves section (with per-key incremental validation/packing)
    raw_moves = timeline.get("moves", [])
    move_env_defaults = None
    if isinstance(raw_moves, (list, tuple)) and objects is not None:
        env_items = {}
        for m in raw_moves:
            if isinstance(m, dict):
                mu = m.get("uid")
                if mu in obj_defaults and mu not in env_items:
                    env_items[mu] = obj_defaults[mu]
        move_env_defaults = (uids, env_items)
    elif objects is None:
        move_env_defaults = (None, None)

    moves_entry = cache.get("moves")
    if (moves_entry is not None and move_env_defaults is not None
            and moves_entry[1] == move_env_defaults and moves_entry[0] == raw_moves):
        moves_bytes, n_moves, has_moves = moves_entry[2], moves_entry[3], moves_entry[4]
    else:
        if not isinstance(raw_moves, (list, tuple)):
            raise ValueError("Anim timeline moves must be a list")
        if len(raw_moves) > MAX_MOVE_KEYS:
            raise ValueError(f"Anim timeline holds at most {MAX_MOVE_KEYS} moves")
        prev_raw_moves = moves_entry[0] if moves_entry is not None else None
        prev_env = moves_entry[1] if moves_entry is not None else None
        prev_valid = moves_entry[5] if moves_entry is not None else None
        prev_slices = moves_entry[6] if moves_entry is not None else None
        can_reuse_keys = (
            prev_raw_moves is not None
            and prev_valid is not None
            and prev_slices is not None
            and prev_env is not None
            and move_env_defaults is not None
            and prev_env[0] == uids
        )
        prev_env_map = prev_env[1] if can_reuse_keys else None
        cur_env_map = move_env_defaults[1] if move_env_defaults is not None else None
        valid_moves = []
        raw_clones = []
        key_slices: list[bytes | None] = []
        n_prev = len(prev_raw_moves) if can_reuse_keys else 0
        for i, item in enumerate(raw_moves):
            if (can_reuse_keys and i < n_prev and item == prev_raw_moves[i]):
                mu = prev_valid[i]["uid"]
                if prev_env_map is None or prev_env_map.get(mu) == cur_env_map.get(mu):
                    valid_moves.append(prev_valid[i])
                    raw_clones.append(prev_raw_moves[i])
                    key_slices.append(prev_slices[i])
                    continue
            vm = _move_key(item, f"Anim timeline move {i}")
            valid_moves.append(vm)
            raw_clones.append(clone_plain(item))
            key_slices.append(None)
        _no_twins(valid_moves, "Anim timeline")
        placed_indices = [i for i, m in enumerate(valid_moves) if uids is None or m["uid"] in uids]
        n_moves = len(placed_indices)
        msize = MOVE_KEY.size
        mbuf = bytearray(n_moves * msize)
        for out_idx, src_idx in enumerate(placed_indices):
            off = out_idx * msize
            cached_slice = key_slices[src_idx]
            if cached_slice is not None:
                mbuf[off:off + msize] = cached_slice
                continue
            key = valid_moves[src_idx]
            uid_k = key["uid"]
            light = "intensity" in key and (lights is None or uid_k in lights)
            d = obj_defaults.get(uid_k)
            visible = key.get("visible", d[1] if d is not None else True)
            if light:
                if d is not None and d[0]:
                    shape0 = key.get("radius", d[2])
                    shape1 = key.get("inner_cone", d[3])
                    shape2 = key.get("outer_cone", d[4])
                    softness = float(key["softness"]) if "softness" in key else d[5]
                else:
                    shape0 = key.get("radius", SHAPE_DEFAULTS["radius"])
                    shape1 = key.get("inner_cone", SHAPE_DEFAULTS["inner_cone"])
                    shape2 = key.get("outer_cone", SHAPE_DEFAULTS["outer_cone"])
                    softness = float(key["softness"]) if "softness" in key else 0.0
                inten = key.get("intensity", 1.0)
                col = key.get("color", (1.0, 1.0, 1.0))
            else:
                shape0 = shape1 = shape2 = softness = 0.0
                inten = 1.0
                col = (1.0, 1.0, 1.0)
            MOVE_KEY.pack_into(mbuf, off, uid_k,
                               _easing_word(key),
                               (MOVE_LIGHT if light else 0) | (0 if visible else MOVE_HIDDEN),
                               key["time_s"], *key["position"], *key["angles"], key["scale"],
                               inten, col[0], col[1], col[2], shape0, shape1, shape2, softness)
            key_slices[src_idx] = bytes(mbuf[off:off + msize])
        moves_bytes = bytes(mbuf)
        has_moves = bool(valid_moves)
        if move_env_defaults is not None:
            cache["moves"] = (
                raw_clones, move_env_defaults, moves_bytes, n_moves, has_moves,
                valid_moves, key_slices,
            )
        else:
            cache.pop("moves", None)

    # 4. FX & Constraints validation (cached)
    raw_fx = timeline.get("fx", [])
    fx_entry = cache.get("fx")
    if fx_entry is not None and fx_entry[0] == raw_fx:
        has_fx = fx_entry[1]
    else:
        valid_fx = stage_fx.validate(raw_fx, "Anim timeline fx")
        has_fx = bool(valid_fx)
        cache["fx"] = (clone_plain(raw_fx), has_fx)

    raw_constraints = timeline.get("constraints", [])
    con_entry = cache.get("constraints")
    if con_entry is not None and con_entry[0] == raw_constraints:
        has_constraints = con_entry[1]
    else:
        valid_con = stage_constraints.validate(raw_constraints, "Anim timeline constraints")
        has_constraints = bool(valid_con)
        cache["constraints"] = (clone_plain(raw_constraints), has_constraints)

    if not (has_clips or has_poses or has_moves or has_fx or has_constraints):
        duration, loop = idle_settings(timeline)
    playhead_v = min(duration, max(0.0, _finite(playhead, "Playhead")))

    data = bytearray(BLOCK_BYTES)
    if clips_bytes:
        data[STRIPS_OFFSET:STRIPS_OFFSET + len(clips_bytes)] = clips_bytes
    if poses_bytes:
        data[POSES_OFFSET:POSES_OFFSET + len(poses_bytes)] = poses_bytes
    if rows_bytes:
        data[ROWS_OFFSET:ROWS_OFFSET + len(rows_bytes)] = rows_bytes
    if moves_bytes:
        data[MOVES_OFFSET:MOVES_OFFSET + len(moves_bytes)] = moves_bytes
    flags = (FLAG_LOOP if loop else 0) | (FLAG_AUTOKEY if autokey else 0)
    HEADER.pack_into(data, 0, MAGIC, sequence, ABI, flags, n_clips,
                     n_poses, n_moves, n_rows, playhead_epoch, duration, playhead_v)
    return bytes(data)


def _easing_word(key) -> int:
    if "bezier" in key:
        return pack_bezier(key["bezier"])
    return EASINGS.index(key["easing"])


def _unpack_easing(word, abi, what):
    handles = unpack_bezier(word) if abi >= ABI else None
    if handles is not None:
        return "smooth", handles
    if word >= len(EASINGS):
        raise ValueError(f"Anim timeline {what} key is out of range")
    return EASINGS[word], None


def unpack(data) -> dict | None:
    """Parse a DLYANM01 block back into ``{"timeline", "playhead", "playhead_epoch",
    "sequence", "autokey"}``."""
    from . import object_wire
    if len(data) != BLOCK_BYTES:
        raise ValueError("Anim timeline block returned the wrong size")
    if not any(data):
        return None
    (magic, sequence, abi, flags, strip_count, pose_count, move_count, row_count, playhead_epoch,
     duration, playhead) = HEADER.unpack_from(data)
    if magic != MAGIC or abi not in (ABI, ABI_PRESETS) or sequence & 1 or flags & ~(FLAG_LOOP | FLAG_AUTOKEY) \
            or strip_count > MAX_STRIPS or pose_count > MAX_POSE_KEYS \
            or move_count > MAX_MOVE_KEYS or row_count > MAX_POSE_ROWS \
            or not math.isfinite(duration) or not DURATION_MIN <= duration <= DURATION_MAX \
            or not math.isfinite(playhead) or not 0.0 <= playhead <= duration:
        raise ValueError("Anim timeline block does not match this build")
    timeline = {"duration_s": round(duration, 4), "loop": bool(flags & FLAG_LOOP)}
    clips = []
    for index in range(strip_count):
        uid, identity, sflags, start, length, trim, speed = STRIP.unpack_from(
            data, STRIPS_OFFSET + index * STRIP.size)
        entry = {"uid": uid, "clip_id": identity, "start_s": round(start, 4),
                 "duration_s": round(length, 4), "trim_in_s": round(trim, 4),
                 "speed": round(speed, 2), "loop": bool(sflags & STRIP_LOOP),
                 "in_place": bool(sflags & STRIP_IN_PLACE)}
        mask_idx = (sflags & STRIP_MASK_BITS) >> STRIP_MASK_SHIFT
        if 0 < mask_idx < len(STRIP_MASKS):
            entry["mask"] = STRIP_MASKS[mask_idx]
        if sflags & STRIP_ADDITIVE:
            entry["additive"] = True
        add_ref_idx = (sflags & STRIP_ADDITIVE_REF_BITS) >> STRIP_ADDITIVE_REF_SHIFT
        if 0 < add_ref_idx < len(STRIP_ADDITIVE_REFS):
            entry["additive_ref"] = STRIP_ADDITIVE_REFS[add_ref_idx]
        w_raw = (sflags & STRIP_WEIGHT_BITS) >> STRIP_WEIGHT_SHIFT
        if 1 <= w_raw <= 101:
            entry["weight"] = round((w_raw - 1) / 100.0, 2) + 0.0
        clips.append(entry)
    poses = []
    for index in range(pose_count):
        uid, easing, first, count, time_s = POSE_KEY.unpack_from(
            data, POSES_OFFSET + index * POSE_KEY.size)
        easing, handles = _unpack_easing(easing, abi, "pose")
        if first + count > row_count or count > MAX_ROWS_PER_KEY:
            raise ValueError("Anim timeline pose key is out of range")
        payload = [POSE_ROW.unpack_from(data, ROWS_OFFSET + (first + row) * POSE_ROW.size)
                   for row in range(count)]
        cloth = [row for row in payload if row[0] == rig_pose.CLOTH_KEY]
        payload = [row for row in payload if row[0] != rig_pose.CLOTH_KEY]
        if len(cloth) > 1:
            raise ValueError("Anim timeline pose key holds two cloth rows")
        rig = bytearray(object_wire.SCENE_RIG.size)
        object_wire.SCENE_RIG_HEADER.pack_into(rig, 0, object_wire.SCENE_RIG_MAGIC, 2,
                                               object_wire.SCENE_RIG_ABI, len(payload), 0)
        for row, (key, v0, v1, v2) in enumerate(payload):
            object_wire.SCENE_RIG_ROW.pack_into(
                rig, object_wire.SCENE_RIG_HEADER.size + row * object_wire.SCENE_RIG_ROW.size,
                1, key, v0, v1, v2)
        decoded = (object_wire.unpack_rig(bytes(rig)) or {}).get("poses", {}) if payload else {}
        item = {"uid": uid, "time_s": round(time_s, 4), "easing": easing,
                "pose": rig_pose.validate(decoded.get(1, {}))}
        if cloth:
            item["cloth"] = rig_pose.decode_cloth_row(*cloth[0][1:])
        if handles is not None:
            item["bezier"] = handles
        poses.append(item)
    moves = []
    for index in range(move_count):
        values = MOVE_KEY.unpack_from(data, MOVES_OFFSET + index * MOVE_KEY.size)
        uid, easing, mflags, time_s = values[:4]
        easing, handles = _unpack_easing(easing, abi, "move")
        if mflags & ~(MOVE_LIGHT | MOVE_HIDDEN):
            raise ValueError("Anim timeline move key is out of range")
        key = {"uid": uid, "time_s": round(time_s, 4), "easing": easing,
               "position": [round(v, 4) for v in values[4:7]],
               "angles": [round(v, 4) for v in values[7:10]], "scale": round(values[10], 4),
               "visible": not mflags & MOVE_HIDDEN}
        if mflags & MOVE_LIGHT:
            key["intensity"] = round(values[11], 4)
            key["color"] = [round(v, 4) for v in values[12:15]]
            for name, value in zip(_SHAPE_FIELDS, values[15:18]):
                key[name] = round(value, 4)
            key["softness"] = round(values[18], 4)
        if handles is not None:
            key["bezier"] = handles
        moves.append(key)
    for name, items in (("clips", clips), ("poses", poses), ("moves", moves)):
        if items:
            timeline[name] = items
    return {"sequence": sequence, "playhead": playhead, "playhead_epoch": playhead_epoch,
            "autokey": bool(flags & FLAG_AUTOKEY), "timeline": validate(timeline)}


def ease(easing, u) -> float:
    u = min(1.0, max(0.0, float(u))) if math.isfinite(u) else 0.0
    if easing == "linear":
        return u
    if easing == "smooth":
        return u * u * (3.0 - 2.0 * u)
    return 1.0 if u >= 1.0 else 0.0


def bezier_ease(handles, u) -> float:
    if not math.isfinite(u):
        return 0.0
    u = min(1.0, max(0.0, float(u)))
    x1, y1, x2, y2 = (float(v) for v in handles)
    x1 = min(1.0, max(0.0, x1 if math.isfinite(x1) else 0.0))
    x2 = min(1.0, max(0.0, x2 if math.isfinite(x2) else 1.0))
    y1 = y1 if math.isfinite(y1) else 0.0
    y2 = y2 if math.isfinite(y2) else 1.0

    def curve(p1, p2, t):
        v = 1.0 - t
        return 3.0 * v * v * t * p1 + 3.0 * v * t * t * p2 + t * t * t

    def slope(p1, p2, t):
        v = 1.0 - t
        return 3.0 * v * v * p1 + 6.0 * v * t * (p2 - p1) + 3.0 * t * t * (1.0 - p2)

    epsilon = 1e-9
    t = u
    solved = False
    for _step in range(8):
        error = curve(x1, x2, t) - u
        if abs(error) < epsilon:
            solved = True
            break
        d = slope(x1, x2, t)
        if abs(d) < 1e-6:
            break
        t -= error / d
        if t < 0.0 or t > 1.0:
            break
    if not solved:
        low, high = 0.0, 1.0
        t = u
        for _step in range(60):
            x = curve(x1, x2, t)
            if abs(x - u) < epsilon:
                break
            if x < u:
                low = t
            else:
                high = t
            t = 0.5 * (low + high)
    return curve(y1, y2, t)


def bezier_ease_derivative(handles, u) -> float:
    """Return dy/du of the 2D cubic Bezier ease at normalized time u in [0, 1]."""
    if not math.isfinite(u):
        return 0.0
    u = min(1.0, max(0.0, float(u)))
    x1, y1, x2, y2 = (float(v) for v in handles)
    x1 = min(1.0, max(0.0, x1 if math.isfinite(x1) else 0.0))
    x2 = min(1.0, max(0.0, x2 if math.isfinite(x2) else 1.0))
    y1 = y1 if math.isfinite(y1) else 0.0
    y2 = y2 if math.isfinite(y2) else 1.0

    def curve(p1, p2, t):
        v = 1.0 - t
        return 3.0 * v * v * t * p1 + 3.0 * v * t * t * p2 + t * t * t

    def slope(p1, p2, t):
        v = 1.0 - t
        return 3.0 * v * v * p1 + 6.0 * v * t * (p2 - p1) + 3.0 * t * t * (1.0 - p2)

    if u <= 0.0:
        t = 0.0
    elif u >= 1.0:
        t = 1.0
    else:
        epsilon = 1e-9
        t = u
        solved = False
        for _step in range(8):
            error = curve(x1, x2, t) - u
            if abs(error) < epsilon:
                solved = True
                break
            d = slope(x1, x2, t)
            if abs(d) < 1e-6:
                break
            t -= error / d
            if t < 0.0 or t > 1.0:
                break
        if not solved:
            low, high = 0.0, 1.0
            t = u
            for _step in range(60):
                t = 0.5 * (low + high)
                error = curve(x1, x2, t) - u
                if abs(error) < epsilon:
                    break
                if error < 0.0:
                    low = t
                else:
                    high = t
    dx = slope(x1, x2, t)
    dy = slope(y1, y2, t)
    if abs(dy) <= 1e-12:
        return 0.0
    if abs(dx) <= 1e-6:
        return math.copysign(25.0, dy)
    val = dy / dx
    if not math.isfinite(val):
        return 0.0
    return max(-25.0, min(25.0, val))


def key_ease(key, u) -> float:
    """A key's segment ease: its custom Bezier (on the wire grid, exactly as
    the game evaluates it), else its easing preset."""
    if "bezier" in key:
        x1, y1, x2, y2 = key["bezier"]
        grid = (_from_grid_x(_grid_x(x1)), _from_grid_y(_grid_y(y1)),
                _from_grid_x(_grid_x(x2)), _from_grid_y(_grid_y(y2)))
        return bezier_ease(grid, u)
    return ease(key["easing"], u)


def lerp_angle(a, b, u) -> float:
    delta = math.fmod(b - a, 360.0)
    if delta > 180.0:
        delta -= 360.0
    elif delta < -180.0:
        delta += 360.0
    return a + delta * u


def wrap_time(time_s, duration, loop) -> float:
    if not math.isfinite(time_s) or not duration > 0:
        return 0.0
    if not loop:
        return min(duration, max(0.0, time_s))
    return time_s % duration


def seek_time(time_s, duration, loop) -> float:
    if math.isfinite(time_s) and math.isfinite(duration) and duration > 0 and 0.0 <= time_s <= duration:
        return float(time_s)
    return wrap_time(time_s, duration, loop)


def strip_end(strip) -> float:
    return strip["start_s"] + strip["duration_s"]


def strip_clip_time(strip, t) -> float:
    return strip["trim_in_s"] + max(0.0, t - strip["start_s"]) * strip["speed"]


def crossfade_weight(a, b, t) -> float:
    begin, end = b["start_s"], min(strip_end(a), strip_end(b))
    if not end > begin:
        return 1.0
    return ease("smooth", (t - begin) / (end - begin))


def hold_clip_time(strip) -> float:
    lead = min(HOLD_LEAD, strip["duration_s"] * 0.5)
    return strip_clip_time(strip, strip_end(strip) - lead)


def clip_layers(timeline, uid, t, *, max_clips: int = MAX_ACTIVE_CLIPS):
    ended = None
    active = []
    for strip in (timeline or {}).get("clips", []):
        if strip["uid"] != uid or t < strip["start_s"]:
            continue
        if t >= strip_end(strip):
            if ended is None or strip_end(strip) > strip_end(ended) or (
                    strip_end(strip) == strip_end(ended)
                    and strip["start_s"] >= ended["start_s"]):
                ended = strip
            continue
        active.append(strip)
    if not active:
        return [] if ended is None else [(ended, hold_clip_time(ended), 1.0)]
    active.sort(key=lambda s: s["start_s"])
    if len(active) > max_clips:
        active = active[-max_clips:]
    weights = [1.0] * len(active)
    if len(active) == 2:
        weight = crossfade_weight(active[0], active[1], t)
        weights[0], weights[1] = 1.0 - weight, weight
    elif len(active) > 2:
        for i in range(1, len(active)):
            cur = active[i]
            if cur.get("mask", "full") != "full" or cur.get("additive", False):
                continue
            for j in range(i - 1, -1, -1):
                prev = active[j]
                if prev.get("mask", "full") == "full" and not prev.get("additive", False):
                    w = crossfade_weight(prev, cur, t)
                    weights[j] *= 1.0 - w
                    weights[i] = w
                    break
    return [(s, strip_clip_time(s, t), weights[i]) for i, s in enumerate(active)]


def chain_order(timeline, uid) -> list[int]:
    clips = (timeline or {}).get("clips", [])
    order = [index for index, strip in enumerate(clips) if strip["uid"] == uid]
    return sorted(order, key=lambda index: clips[index]["start_s"])


def compose(a, b):
    c, s = math.cos(a[2]), math.sin(a[2])
    return (a[0] + c * b[0] - s * b[1], a[1] + s * b[0] + c * b[1], a[2] + b[2])


def inverse(a):
    c, s = math.cos(a[2]), math.sin(a[2])
    return (-(c * a[0] + s * a[1]), -(-s * a[0] + c * a[1]), -a[2])


def chain_offset(timeline, index, motion):
    """The ground offset strip ``index`` plays under (mirrors
    ``anim::chain_offset``): a travelling strip starts where the strip before it
    is when it comes in; two In place strips carry nothing. ``motion(strip,
    clip_time)`` is the ground root motion ``(x, y, yaw)`` the sampler shows."""
    clips = (timeline or {}).get("clips", [])
    if not 0 <= index < len(clips):
        return (0.0, 0.0, 0.0)
    order = chain_order(timeline, clips[index]["uid"])
    offset = (0.0, 0.0, 0.0)
    travelled = False
    for at in range(1, len(order)):
        if order[at - 1] == index:
            break
        before, strip = clips[order[at - 1]], clips[order[at]]
        if not travelled and before["in_place"] and strip["in_place"]:
            continue
        travelled = True
        handoff = (strip_clip_time(before, strip["start_s"])
                   if strip["start_s"] < strip_end(before) else hold_clip_time(before))
        offset = compose(compose(offset, motion(before, handoff)),
                         inverse(motion(strip, strip_clip_time(strip, strip["start_s"]))))
    return offset


def group_keys_by_uid(keys) -> dict[int, tuple[list[float], list[dict]]]:
    """Group keyframe dicts by ``uid``, sorted stably by ``time_s`` for O(log K) / O(F+K) lookup."""
    grouped: dict[int, list[dict]] = {}
    for key in keys or ():
        uid = key["uid"]
        bucket = grouped.get(uid)
        if bucket is None:
            grouped[uid] = [key]
        else:
            bucket.append(key)
    result: dict[int, tuple[list[float], list[dict]]] = {}
    for uid, items in grouped.items():
        if len(items) > 1:
            items.sort(key=lambda item: item["time_s"])
        result[uid] = ([item["time_s"] for item in items], items)
    return result


def bracket_sorted(times: list[float], keys: list[dict], t: float,
                   cursor: int = 0, *, monotonic: bool = False) -> tuple[dict | None, dict | None, int]:
    """Bracket ``t`` against a sorted key list, returning ``(before, after, next_cursor)``.

    Matches ``_bracket`` identically: ``before`` is the last key with
    ``time_s <= t`` and ``after`` is the first key with ``time_s > t``.
    """
    count = len(times)
    if monotonic:
        idx = cursor
        while idx < count and times[idx] <= t:
            idx += 1
    else:
        idx = bisect_right(times, t)
    before = keys[idx - 1] if idx > 0 else None
    after = keys[idx] if idx < count else None
    return before, after, idx


def _bracket(keys, uid, t):
    before = after = None
    for key in keys:
        if key["uid"] != uid:
            continue
        if key["time_s"] <= t:
            if before is None or key["time_s"] >= before["time_s"]:
                before = key
        elif after is None or key["time_s"] < after["time_s"]:
            after = key
    return before, after


def _segment(before, after, t):
    span = after["time_s"] - before["time_s"]
    return key_ease(before, (t - before["time_s"]) / span) if span > 0 else 1.0


def evaluate_move_pair(before, after, t):
    """Evaluate a move track from an already-bracketed ``(before, after)`` pair."""
    if before is None and after is None:
        return None
    a = before or after
    b = after or before
    u = _segment(a, b, t) if before is not None and after is not None else 0.0
    ap, bp = a["position"], b["position"]
    aa, ba = a["angles"], b["angles"]
    result = {
        "position": [ap[0] + (bp[0] - ap[0]) * u,
                     ap[1] + (bp[1] - ap[1]) * u,
                     ap[2] + (bp[2] - ap[2]) * u],
        "angles": [lerp_angle(aa[0], ba[0], u),
                   lerp_angle(aa[1], ba[1], u),
                   lerp_angle(aa[2], ba[2], u)],
        "scale": a["scale"] + (b["scale"] - a["scale"]) * u,
    }
    if "visible" in a or "visible" in b:
        result["visible"] = (a if u < 0.5 else b).get("visible", True)
    if "intensity" in a or "intensity" in b:
        ia, ib = a.get("intensity", 1.0), b.get("intensity", 1.0)
        ca, cb = a.get("color", (1.0, 1.0, 1.0)), b.get("color", (1.0, 1.0, 1.0))
        result["intensity"] = ia + (ib - ia) * u
        result["color"] = [ca[0] + (cb[0] - ca[0]) * u,
                           ca[1] + (cb[1] - ca[1]) * u,
                           ca[2] + (cb[2] - ca[2]) * u]
    if "radius" in a or "radius" in b or "inner_cone" in a or "inner_cone" in b or "outer_cone" in a or "outer_cone" in b:
        for name in _SHAPE_FIELDS:
            va = a.get(name, b.get(name, SHAPE_DEFAULTS[name]))
            vb = b.get(name, va)
            result[name] = va + (vb - va) * u
    if "softness" in a or "softness" in b:
        va = a.get("softness", b.get("softness", 0.0))
        vb = b.get("softness", va)
        result["softness"] = va + (vb - va) * u
    return result


def evaluate_move(timeline, uid, t):
    before, after = _bracket((timeline or {}).get("moves", []), uid, t)
    return evaluate_move_pair(before, after, t)


def blend_cloth(a, b, u) -> dict:
    if not u > 0:
        return dict(a)
    if u >= 1:
        return dict(b)
    result = dict(a if u < 0.5 else b)
    for name in rig_pose.CLOTH_RANGES:
        result[name] = a[name] + (b[name] - a[name]) * u
    return result


def evaluate_cloth(timeline, uid, t):
    keys = [key for key in (timeline or {}).get("poses", []) if "cloth" in key]
    before, after = _bracket(keys, uid, t)
    if before is None and after is None:
        return None
    if before is None or after is None:
        return dict((before or after)["cloth"])
    return blend_cloth(before["cloth"], after["cloth"], _segment(before, after, t))


def _angles_quat(angles):
    hp = angles[0] * _HALF_DEG_TO_RAD
    hy = angles[1] * _HALF_DEG_TO_RAD
    hr = angles[2] * _HALF_DEG_TO_RAD
    cr, sr = math.cos(hr), math.sin(hr)
    cp, sp = math.cos(hp), math.sin(hp)
    cy, sy = math.cos(hy), math.sin(hy)
    return (sr * cp * cy - cr * sp * sy, cr * sp * cy + sr * cp * sy,
            cr * cp * sy - sr * sp * cy, cr * cp * cy + sr * sp * sy)


def _quat_angles(q):
    x, y, z, w = q
    roll = math.atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y))
    s = 2.0 * (w * y - z * x)
    pitch = math.asin(1.0 if s > 1.0 else (-1.0 if s < -1.0 else s))
    yaw = math.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z))
    return [pitch * _RAD_TO_DEG, yaw * _RAD_TO_DEG, roll * _RAD_TO_DEG]


def slerp(a, b, u):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    cosine = ax * bx + ay * by + az * bz + aw * bw
    if cosine < 0.0:
        bx, by, bz, bw = -bx, -by, -bz, -bw
        cosine = -cosine
    wa, wb = 1.0 - u, u
    if cosine < 0.9995:
        angle = math.acos(1.0 if cosine > 1.0 else cosine)
        inv_sin = 1.0 / math.sin(angle)
        wa = math.sin((1.0 - u) * angle) * inv_sin
        wb = math.sin(u * angle) * inv_sin
    qx = ax * wa + bx * wb
    qy = ay * wa + by * wb
    qz = az * wa + bz * wb
    qw = aw * wa + bw * wb
    length = math.sqrt(qx * qx + qy * qy + qz * qz + qw * qw) or 1.0
    inv_len = 1.0 / length
    return (qx * inv_len, qy * inv_len, qz * inv_len, qw * inv_len)


def blend_bone(a, b, u):
    return _quat_angles(slerp(_angles_quat(a), _angles_quat(b), u))


def evaluate_pose(timeline, uid, t):
    before, after = _bracket((timeline or {}).get("poses", []), uid, t)
    if before is None and after is None:
        return None
    if before is None or after is None:
        return copy.deepcopy((before or after)["pose"])
    u = _segment(before, after, t)
    if u <= 0:
        return copy.deepcopy(before["pose"])
    if u >= 1:
        return copy.deepcopy(after["pose"])
    a, b = before["pose"], after["pose"]
    result = {}
    controls = {}
    for name in rig_pose.CONTROL_IDS:
        value = a.get("controls", {}).get(name, 0.0)
        value += (b.get("controls", {}).get(name, 0.0) - value) * u
        if value:
            controls[name] = rig_pose.clamp_control(name, value)
    if controls:
        result["controls"] = controls
    bones = {}
    for key in sorted(set(a.get("bones", {})) | set(b.get("bones", {}))):
        angles = blend_bone(a.get("bones", {}).get(key, [0.0] * 3),
                            b.get("bones", {}).get(key, [0.0] * 3), u)
        if any(abs(v) > 1e-9 for v in angles):
            bones[key] = angles
    if bones:
        result["bones"] = bones
    for group in rig_pose.DETAIL_GROUPS:
        values_a = rig_pose.detail_values(a, group)
        values_b = rig_pose.detail_values(b, group)
        block = {}
        for name, va, vb in zip(rig_pose.GROUP_DETAILS[group], values_a, values_b):
            if name in ("preset_l", "preset_r", "look_at", "preset"):
                value = va if u < 0.5 else vb
            else:
                value = int(math.floor(va + (vb - va) * u + 0.5))
            if value:
                block[name] = value
        block = rig_pose.validate_details(block, group)
        if block:
            result[group] = block
    ik = {}
    ik_a, ik_b = a.get("ik", {}), b.get("ik", {})
    for name in rig_pose.IK_LIMBS:
        if name in ik_a and name in ik_b:
            ik[name] = {"target": [x + (y - x) * u for x, y in zip(ik_a[name]["target"],
                                                                 ik_b[name]["target"])],
                        "roll": ik_a[name]["roll"] + (ik_b[name]["roll"] - ik_a[name]["roll"]) * u}
        elif name in (ik_a if u < 0.5 else ik_b):
            ik[name] = copy.deepcopy((ik_a if u < 0.5 else ik_b)[name])
    pelvis = ik_a.get("pelvis_z", 0.0) + (ik_b.get("pelvis_z", 0.0) - ik_a.get("pelvis_z", 0.0)) * u
    if pelvis:
        ik["pelvis_z"] = pelvis
    if (ik_a if u < 0.5 else ik_b).get("stretch"):
        ik["stretch"] = True
    if ik:
        result["ik"] = ik
    for name in rig_pose.ROOT_FIELDS:
        va = a.get(name, [0.0, 0.0, 0.0])
        vb = b.get(name, [0.0, 0.0, 0.0])
        vector = [x + (y - x) * u for x, y in zip(va, vb)]
        if any(abs(v) > 1e-9 for v in vector):
            result[name] = vector
    return rig_pose.validate(result)


def _rdp_move_samples(samples: list[tuple[float, list[float], list[float]]],
                      pos_eps: float = 0.75, yaw_eps: float = 0.75) -> list[int]:
    n = len(samples)
    if n <= 2:
        return list(range(n))

    def _recurse(lo: int, hi: int, out: set[int]) -> None:
        if hi <= lo + 1:
            return
        t0, p0, a0 = samples[lo]
        t1, p1, a1 = samples[hi]
        dt = t1 - t0
        best_i = -1
        best_err = 0.0
        for i in range(lo + 1, hi):
            ti, pi, ai = samples[i]
            u = (ti - t0) / dt if dt > 1e-9 else 0.0
            ex = pi[0] - (p0[0] + (p1[0] - p0[0]) * u)
            ey = pi[1] - (p0[1] + (p1[1] - p0[1]) * u)
            ez = pi[2] - (p0[2] + (p1[2] - p0[2]) * u)
            pos_err = math.sqrt(ex * ex + ey * ey + ez * ez) / max(pos_eps, 1e-3)
            yaw_interp = lerp_angle(a0[1], a1[1], u)
            dyaw = abs(((ai[1] - yaw_interp + 180.0) % 360.0) - 180.0) / max(yaw_eps, 1e-3)
            err = max(pos_err, dyaw)
            if err > best_err:
                best_err = err
                best_i = i
        if best_i >= 0 and best_err > 1.0:
            out.add(best_i)
            _recurse(lo, best_i, out)
            _recurse(best_i, hi, out)

    keep = {0, n - 1}
    _recurse(0, n - 1, keep)
    return sorted(keep)


def bake_strip_root_motion_to_moves(
    timeline,
    strip_index: int,
    base_position,
    base_angles,
    base_scale: float,
    sample_planar_fn,
    *,
    sample_hz: float = 12.0,
    pos_eps: float = 0.75,
    yaw_eps: float = 0.75,
) -> tuple[dict, int]:
    tl = validate(timeline)
    strips = tl.get("clips", [])
    if not 0 <= strip_index < len(strips):
        raise ValueError("Choose a clip strip first")
    strip = strips[strip_index]
    if strip.get("in_place", True):
        raise ValueError("This clip strip is already In place")
    uid = int(strip["uid"])
    start_s = float(strip["start_s"])
    length_s = float(strip["duration_s"])
    end_s = min(float(tl["duration_s"]), start_s + length_s)
    if end_s <= start_s + 1e-4:
        raise ValueError("This clip strip is too short to bake")

    start_move = evaluate_move(tl, uid, start_s)
    origin = list(start_move["position"] if start_move else base_position)
    angles0 = list(start_move["angles"] if start_move else base_angles)
    scale0 = float(start_move["scale"] if start_move else base_scale)
    if not math.isfinite(scale0) or scale0 <= 0.0:
        scale0 = 1.0

    loop = bool(strip.get("loop", True))
    t_clip0 = strip_clip_time(strip, start_s)
    m0 = sample_planar_fn(t_clip0, loop)
    inv_m0 = inverse(m0)

    steps = max(2, min(96, int(math.ceil((end_s - start_s) * max(2.0, float(sample_hz))))))
    yaw0_rad = math.radians(float(angles0[1]))
    c0, s0 = math.cos(yaw0_rad), math.sin(yaw0_rad)

    samples: list[tuple[float, list[float], list[float]]] = []
    max_travel = 0.0
    max_yaw_delta = 0.0
    for i in range(steps + 1):
        u = float(i) / float(steps)
        t = start_s + (end_s - start_s) * u
        mt = sample_planar_fn(strip_clip_time(strip, t), loop)
        rel_x, rel_y, rel_yaw = compose(inv_m0, mt)
        wx = origin[0] + (c0 * rel_x - s0 * rel_y) * scale0
        wy = origin[1] + (s0 * rel_x + c0 * rel_y) * scale0
        wz = origin[2]
        dyaw_deg = ((math.degrees(rel_yaw) + 180.0) % 360.0) - 180.0
        wyaw = ((angles0[1] + dyaw_deg + 180.0) % 360.0) - 180.0
        travel = math.hypot(wx - origin[0], wy - origin[1])
        max_travel = max(max_travel, travel)
        max_yaw_delta = max(max_yaw_delta, abs(dyaw_deg))
        samples.append((round(t, 4), [round(wx, 3), round(wy, 3), round(wz, 3)],
                        [round(angles0[0], 3), round(wyaw, 3), round(angles0[2], 3)]))

    if max_travel < 0.5 and max_yaw_delta < 0.5:
        raise ValueError("This clip has no root motion to bake")

    kept = _rdp_move_samples(samples, pos_eps=pos_eps, yaw_eps=yaw_eps)
    room = max(0, MAX_MOVE_KEYS - len(tl.get("moves", [])))
    if room < 2:
        raise ValueError(f"Timeline already has {MAX_MOVE_KEYS} Move keys")
    if len(kept) > room:
        stride = max(1, (len(kept) - 1) // max(1, room - 1))
        thinned = kept[::stride]
        if thinned[-1] != kept[-1]:
            if len(thinned) >= room:
                thinned[-1] = kept[-1]
            else:
                thinned.append(kept[-1])
        kept = thinned[:room]

    move_batch = [
        (uid, samples[idx][0],
         {"position": samples[idx][1], "angles": samples[idx][2], "scale": scale0, "visible": True},
         "smooth")
        for idx in kept
    ]
    updated = batch_capture(tl, moves=move_batch)
    written = len(move_batch)
    updated = update_strip(updated, strip_index, in_place=True)
    return updated, written
