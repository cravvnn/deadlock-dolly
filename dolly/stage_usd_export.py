"""Full-Scene Stage USD (.usda) exporter for Deadlock Dolly.

Pure-stdlib ASCII OpenUSD generation extending ``dolly/camera_export.py``'s
Z-up conventions (``upAxis = "Z"``, ``metersPerUnit = 0.0254``). Requires zero
native ``pxr`` binaries and never packs or redistributes Valve meshes or
textures: Stage props and hero actors are exported as ``UsdGeomXform`` prims
annotated with VPK asset paths in ``customData`` for local resolution.

Scene hierarchy under ``/Dolly``:
  - ``/Dolly/Camera``     (``UsdGeomCamera`` matching ``camera_export.py``)
  - ``/Dolly/Keys``       (camera keyframe marker Xforms)
  - ``/Dolly/Lights``     (``UsdLux`` SphereLight, ShapingAPI spot, RectLight,
                           DistantLight, with animated transforms & properties)
  - ``/Dolly/Props``      (static & keyframed ``UsdGeomXform`` props & plumes)
  - ``/Dolly/Actors``     (hero/character ``UsdGeomXform`` with child
                           ``SkelRoot`` / ``Skeleton`` / ``SkelAnimation``)
"""
from __future__ import annotations

from bisect import bisect_right
import math
import os
import re
import tempfile
from pathlib import Path
from typing import Any

from . import anim_timeline, camera_export, object_library, rig_pose, scene_bake as scene_bake_mod
from .camera_export import (
    Frame,
    Take,
    USD_APERTURE,
    USD_HOLD,
    USD_METERS_PER_UNIT,
    comp_size,
    continuous,
    depth_of_field,
    load_take,
    number,
    usd_rotation,
    usd_rotations,
    usd_samples,
    usd_string,
    usd_tuple,
)
from .file_ops import publish_new, replace_retrying
from .object_model import PlacedObject
from .path import Project

STAGE_USD_EXPORTER = "deadlock-dolly-stage-usd"
STAGE_USD_SCHEMA_VERSION = 1

_IDENT_BAD_RE = re.compile(r"[^A-Za-z0-9_]+")
_HERO_PATH_RE = re.compile(
    r"^models/(?:heroes|heroes_wip|heroes_staging|npc|npc_units)/([^/]+)/"
)

_HUMANOID_JOINTS: tuple[tuple[str, int, tuple[float, float, float]], ...] = (
    ("root", -1, (0.0, 0.0, 0.0)),
    ("root/pelvis", 0, (0.0, 0.0, 38.0)),
    ("root/pelvis/spine", 1, (0.0, 0.0, 10.0)),
    ("root/pelvis/spine/chest", 2, (0.0, 0.0, 10.0)),
    ("root/pelvis/spine/chest/head", 3, (0.0, 0.0, 10.0)),
    ("root/pelvis/spine/chest/arm_L", 3, (0.0, 10.0, 0.0)),
    ("root/pelvis/spine/chest/arm_L/elbow_L", 5, (0.0, 12.0, 0.0)),
    ("root/pelvis/spine/chest/arm_L/elbow_L/hand_L", 6, (0.0, 10.0, 0.0)),
    ("root/pelvis/spine/chest/arm_R", 3, (0.0, -10.0, 0.0)),
    ("root/pelvis/spine/chest/arm_R/elbow_R", 8, (0.0, -12.0, 0.0)),
    ("root/pelvis/spine/chest/arm_R/elbow_R/hand_R", 9, (0.0, -10.0, 0.0)),
    ("root/pelvis/leg_L", 1, (0.0, 5.0, -4.0)),
    ("root/pelvis/leg_L/knee_L", 11, (0.0, 0.0, -18.0)),
    ("root/pelvis/leg_R", 1, (0.0, -5.0, -4.0)),
    ("root/pelvis/leg_R/knee_R", 13, (0.0, 0.0, -18.0)),
)

_IDENT_QUAT_XYZW = (0.0, 0.0, 0.0, 1.0)
_IDENT_QUAT_WXYZ = (1.0, 0.0, 0.0, 0.0)
_IDENT_QUAT_STR = "(1, 0, 0, 0)"
_HALF_DEG_TO_RAD = math.pi / 360.0
_DEG_TO_RAD = math.pi / 180.0
_RAD_TO_DEG = 180.0 / math.pi
_GIMBAL = camera_export.GIMBAL
_EASE_LINEAR = 0
_EASE_SMOOTH = 1
_EASE_STEP = 2
_EASE_BEZIER = 3
_PITCH_ONLY_JOINTS = frozenset((6, 9, 11, 12, 13, 14))
_PITCH_ROLL_JOINTS = frozenset((5, 8))
_CTRL_INDEX = rig_pose.CONTROL_INDEX
_CTRL_RANGES = tuple(rig_pose.CONTROL_RANGES[name] for name in rig_pose.CONTROL_IDS)
_CTRL_COUNT = len(rig_pose.CONTROL_IDS)
_IDX_SPINE_BEND = _CTRL_INDEX["spine_bend"]
_IDX_SPINE_TWIST = _CTRL_INDEX["spine_twist"]
_IDX_SPINE_LEAN = _CTRL_INDEX["spine_lean"]
_IDX_HEAD_PITCH = _CTRL_INDEX["head_pitch"]
_IDX_HEAD_YAW = _CTRL_INDEX["head_yaw"]
_IDX_HEAD_ROLL = _CTRL_INDEX["head_roll"]
_IDX_ARM_L_SWING = _CTRL_INDEX["arm_l_swing"]
_IDX_ARM_L_RAISE = _CTRL_INDEX["arm_l_raise"]
_IDX_ELBOW_L = _CTRL_INDEX["elbow_l"]
_IDX_ARM_R_SWING = _CTRL_INDEX["arm_r_swing"]
_IDX_ARM_R_RAISE = _CTRL_INDEX["arm_r_raise"]
_IDX_ELBOW_R = _CTRL_INDEX["elbow_r"]
_IDX_LEG_L_STRIDE = _CTRL_INDEX["leg_l_stride"]
_IDX_KNEE_L = _CTRL_INDEX["knee_l"]
_IDX_LEG_R_STRIDE = _CTRL_INDEX["leg_r_stride"]
_IDX_KNEE_R = _CTRL_INDEX["knee_r"]


def _classify_segments(keys: list[dict], times: list[float]) -> list[tuple[int, float, object]]:
    """Pre-classify each segment's easing kind, span, and wire-grid Bezier handles."""
    out: list[tuple[int, float, object]] = []
    gx = anim_timeline._grid_x
    gy = anim_timeline._grid_y
    fgx = anim_timeline._from_grid_x
    fgy = anim_timeline._from_grid_y
    for i in range(len(keys) - 1):
        k = keys[i]
        span = times[i + 1] - times[i]
        if span < 0.0:
            span = 0.0
        if "bezier" in k:
            x1, y1, x2, y2 = k["bezier"]
            grid = (fgx(gx(x1)), fgy(gy(y1)), fgx(gx(x2)), fgy(gy(y2)))
            out.append((_EASE_BEZIER, span, grid))
        else:
            easing = k.get("easing", "smooth")
            if easing == "linear":
                out.append((_EASE_LINEAR, span, None))
            elif easing == "step":
                out.append((_EASE_STEP, span, None))
            else:
                out.append((_EASE_SMOOTH, span, None))
    return out


def _light_usd_rot_continuous(
    pitch: float,
    yaw: float,
    roll: float,
    prev: tuple[float, float, float] | None,
) -> tuple[float, float, float]:
    """Allocation-free equivalent of ``continuous(usd_rotation(pitch, yaw, roll), prev)``."""
    pr = pitch * _DEG_TO_RAD
    yr = yaw * _DEG_TO_RAD
    rr = roll * _DEG_TO_RAD
    sp, cp = math.sin(pr), math.cos(pr)
    sy, cy = math.sin(yr), math.cos(yr)
    sr, cr = math.sin(rr), math.cos(rr)
    # columns = (right, up, -forward)
    # m[row][col]:
    m00 = -sr * sp * cy + cr * sy
    m10 = -sr * sp * sy - cr * cy
    m20 = -sr * cp
    r20 = 1.0 if m20 > 1.0 else (-1.0 if m20 < -1.0 else m20)
    if abs(r20) >= _GIMBAL:
        m11 = cr * sp * sy - sr * cy
        m12 = -cp * sy
        b0 = -math.copysign(90.0, r20)
        a0 = math.atan2(-m12, m11) * _RAD_TO_DEG
        c0 = 0.0
        if prev is None:
            return (a0, b0, c0)
        p0, p1, p2 = prev
        return (
            a0 - 360.0 * round((a0 - p0) / 360.0),
            b0 - 360.0 * round((b0 - p1) / 360.0),
            c0 - 360.0 * round((c0 - p2) / 360.0),
        )
    m21 = cr * cp
    m22 = sp
    a0 = math.atan2(m21, m22) * _RAD_TO_DEG
    b0 = -math.asin(r20) * _RAD_TO_DEG
    c0 = math.atan2(m10, m00) * _RAD_TO_DEG
    if prev is None:
        return (a0, b0, c0)
    p0, p1, p2 = prev
    u0a = a0 - 360.0 * round((a0 - p0) / 360.0)
    u0b = b0 - 360.0 * round((b0 - p1) / 360.0)
    u0c = c0 - 360.0 * round((c0 - p2) / 360.0)
    d0 = (u0a - p0) ** 2 + (u0b - p1) ** 2 + (u0c - p2) ** 2
    a1 = a0 + 180.0
    b1 = 180.0 - b0
    c1 = c0 + 180.0
    u1a = a1 - 360.0 * round((a1 - p0) / 360.0)
    u1b = b1 - 360.0 * round((b1 - p1) / 360.0)
    u1c = c1 - 360.0 * round((c1 - p2) / 360.0)
    d1 = (u1a - p0) ** 2 + (u1b - p1) ** 2 + (u1c - p2) ** 2
    return (u1a, u1b, u1c) if d1 < d0 else (u0a, u0b, u0c)


def _fmt_num(v: float) -> str:
    return format(round(v, 6), ".10g")


def _fmt3(a: float, b: float, c: float) -> str:
    return f"({round(a, 6):.10g}, {round(b, 6):.10g}, {round(c, 6):.10g})"


def _fmt4(w: float, x: float, y: float, z: float) -> str:
    return f"({round(w, 6):.10g}, {round(x, 6):.10g}, {round(y, 6):.10g}, {round(z, 6):.10g})"


def _usd_ident(raw: str, fallback: str, used: set[str]) -> str:
    cleaned = _IDENT_BAD_RE.sub("_", (raw or "").strip()).strip("_")
    if not cleaned:
        cleaned = fallback
    if cleaned[0].isdigit():
        cleaned = "_" + cleaned
    candidate = cleaned
    suffix = 2
    while candidate in used:
        candidate = f"{cleaned}_{suffix}"
        suffix += 1
    used.add(candidate)
    return candidate


def _normalize_vpk_path(path: str) -> str:
    return (path or "").replace("\\", "/").strip()


def _extract_hero_id(model: str) -> str:
    norm = _normalize_vpk_path(model).casefold()
    if norm.startswith("models/dolly_stock/"):
        norm = "models/" + norm[len("models/dolly_stock/"):]
    match = _HERO_PATH_RE.match(norm)
    return match.group(1) if match else ""


def _offset(position: tuple[float, float, float] | list[float],
            origin: tuple[float, float, float]) -> tuple[float, float, float]:
    return (float(position[0]) - origin[0],
            float(position[1]) - origin[1],
            float(position[2]) - origin[2])


def _unwrap_angle(angle: float, previous: float) -> float:
    return previous + ((angle - previous + 180.0) % 360.0 - 180.0)


def _object_rotations_xyz(angles_series: list[tuple[float, float, float]]) -> list[tuple[float, float, float]]:
    result: list[tuple[float, float, float]] = []
    prev: tuple[float, float, float] | None = None
    for pitch, yaw, roll in angles_series:
        curr = (float(roll), float(pitch), float(yaw))
        if prev is not None:
            curr = (_unwrap_angle(curr[0], prev[0]),
                    _unwrap_angle(curr[1], prev[1]),
                    _unwrap_angle(curr[2], prev[2]))
        result.append(curr)
        prev = curr
    return result


def _light_rotations_xyz(angles_series: list[tuple[float, float, float]]) -> list[tuple[float, float, float]]:
    result: list[tuple[float, float, float]] = []
    prev: tuple[float, float, float] | None = None
    for pitch, yaw, roll in angles_series:
        prev = continuous(usd_rotation(pitch, yaw, roll), prev)
        result.append(prev)
    return result


def _usd_samples_at(
    frame_indices: list[int],
    values,
    indent: str = "        ",
    prefixes: list[str] | None = None,
) -> str:
    if not frame_indices:
        return "{\n" + indent + "}"
    if prefixes is None:
        inner = indent + "    "
        prefixes = [f"{inner}{frame}: " for frame in frame_indices]
    return "{\n" + ",\n".join(map(str.__add__, prefixes, values)) + ",\n" + indent + "}"


def _usd_quatf(q_xyzw: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    return (q_xyzw[3], q_xyzw[0], q_xyzw[1], q_xyzw[2])


def _angles_to_usd_quatf(pitch: float, yaw: float, roll: float) -> tuple[float, float, float, float]:
    return _usd_quatf(anim_timeline._angles_quat((pitch, yaw, roll)))


def _translation_matrix4d(xyz: tuple[float, float, float]) -> str:
    tx, ty, tz = xyz
    rows = (
        (1.0, 0.0, 0.0, 0.0),
        (0.0, 1.0, 0.0, 0.0),
        (0.0, 0.0, 1.0, 0.0),
        (tx, ty, tz, 1.0),
    )
    return "(" + ", ".join(usd_tuple(row) for row in rows) + ")"


def _row_matrix4d(mat16: tuple[float, ...] | list[float]) -> str:
    rows = (mat16[0:4], mat16[4:8], mat16[8:12], mat16[12:16])
    return "(" + ", ".join(usd_tuple(row) for row in rows) + ")"


def _bake_frame_indices(phases: list[float], bake: Any) -> list[int]:
    if bake is None or getattr(bake, "frame_count", 0) <= 0:
        return []
    fc = int(bake.frame_count)
    fps = float(bake.fps)
    start_s = float(bake.start_s)
    out: list[int] = []
    for ph in phases:
        idx = int(round((float(ph) - start_s) * fps))
        if idx < 0:
            idx = 0
        elif idx >= fc:
            idx = fc - 1
        out.append(idx)
    return out


def _usd_token_array(tokens: list[str]) -> str:
    return "[" + ", ".join(usd_string(tok) for tok in tokens) + "]"


def _usd_bool(value: bool) -> str:
    return "true" if value else "false"


def _format_custom_data(entries: list[tuple[str, str, str]], indent: str) -> str:
    if not entries:
        return ""
    inner = indent + "    "
    lines = [f"{indent}customData = {{"]
    for usd_type, key, literal in entries:
        lines.append(f"{inner}{usd_type} {key} = {literal}")
    lines.append(f"{indent}}}")
    return "\n".join(lines)


def _has_move_keys(timeline: dict, uid: int) -> bool:
    if not timeline or not uid:
        return False
    return any(key.get("uid") == uid for key in timeline.get("moves", ()))


def _has_pose_keys(timeline: dict, uid: int) -> bool:
    if not timeline or not uid:
        return False
    return any(key.get("uid") == uid for key in timeline.get("poses", ()))


def _clip_paths_for(obj: PlacedObject, timeline: dict,
                    pre_clips: list[str] | None = None) -> list[str]:
    paths: list[str] = []
    seen: set[str] = set()
    rig_clip = (obj.rig_pose or {}).get("clip")
    if isinstance(rig_clip, dict) and rig_clip.get("path"):
        norm = _normalize_vpk_path(rig_clip["path"])
        if norm and norm not in seen:
            seen.add(norm)
            paths.append(norm)
    if pre_clips is not None:
        for norm in pre_clips:
            if norm and norm not in seen:
                seen.add(norm)
                paths.append(norm)
        return paths
    if timeline and obj.uid:
        for clip in timeline.get("clips", ()):
            if clip.get("uid") == obj.uid and clip.get("path"):
                norm = _normalize_vpk_path(clip["path"])
                if norm and norm not in seen:
                    seen.add(norm)
                    paths.append(norm)
    return paths


def _sphere_light_radius(luminaire_scale: float, softness: float) -> float:
    return max(1.0, 8.0 * float(luminaire_scale) * (1.0 + 3.0 * float(softness)))


def _spot_cone_softness(inner_cone: float, outer_cone: float, softness: float) -> float:
    ratio = (outer_cone - inner_cone) / outer_cone if outer_cone > 0.0 else 0.0
    return max(0.0, min(1.0, max(float(softness), ratio)))


def _distant_light_angle(softness: float) -> float:
    return 0.53 + 10.0 * float(softness)


def _build_camera_and_keys(
    project: Project,
    take: Take,
    width: int,
    height: int,
    origin: tuple[float, float, float],
) -> tuple[str, list[str]]:
    frames = take.frames
    vertical_aperture = USD_APERTURE * height / width
    holds = frozenset(frame for frame, _name in take.cuts)
    ox, oy, oz = origin
    translations = (_fmt3(f.position[0] - ox, f.position[1] - oy, f.position[2] - oz) for f in frames)
    rotations = (_fmt3(r[0], r[1], r[2]) for r in usd_rotations(frames))
    focals = [USD_APERTURE / 2 / math.tan(math.radians(f.fov) / 2) for f in frames]
    lenses, dof_warnings = depth_of_field(project, frames)
    dof = ""
    if lenses:
        stops = (_fmt_num(focal / 10 / aperture) if aperture else "0"
                 for focal, (_focus, aperture) in zip(focals, lenses))
        dof = (
            f"        float focusDistance.timeSamples = {usd_samples(frames, (_fmt_num(focus) for focus, _ in lenses), holds)}\n"
            f"        float fStop.timeSamples = {usd_samples(frames, stops, holds)}\n"
        )
    if all(frame.basis is not None for frame in frames):
        def matrix(frame: Frame) -> str:
            basis = frame.basis
            rows = [(*basis[i:i + 3], 0) for i in (0, 3, 6)] + [(*_offset(frame.position, origin), 1)]
            return "(" + ", ".join(usd_tuple(row) for row in rows) + ")"
        transform = (
            f"        matrix4d xformOp:transform.timeSamples = {usd_samples(frames, map(matrix, frames), holds)}\n"
            '        uniform token[] xformOpOrder = ["xformOp:transform"]'
        )
    else:
        transform = (
            f"        double3 xformOp:translate.timeSamples = {usd_samples(frames, translations, holds)}\n"
            f"        float3 xformOp:rotateXYZ.timeSamples = {usd_samples(frames, rotations, holds)}\n"
            '        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]'
        )
    keys = "".join(
        f"""
        def Xform "Key_{marker.key:02d}" (
            doc = "Dolly key {marker.key} @ {marker.time:.3f}s"
        )
        {{
            double3 xformOp:translate = {_fmt3(marker.position[0] - ox, marker.position[1] - oy, marker.position[2] - oz)}
            uniform token[] xformOpOrder = ["xformOp:translate"]
        }}
"""
        for marker in take.markers
    )
    block = f"""    def Camera "Camera"
    {{
        token projection = "perspective"
        float2 clippingRange = (1, 1000000)
        float horizontalAperture = {number(USD_APERTURE)}
        float verticalAperture = {number(vertical_aperture)}
        float focalLength.timeSamples = {usd_samples(frames, map(_fmt_num, focals), holds)}
{dof}{transform}
    }}

    def Xform "Keys"
    {{{keys}    }}"""
    return block, dof_warnings


def _resolve_move_track(timeline: dict, uid: int,
                        move_track: tuple[list[float], list[dict]] | None
                        ) -> tuple[list[float], list[dict]] | None:
    if move_track is not None:
        return move_track
    if not timeline or not uid:
        return None
    grouped = anim_timeline.group_keys_by_uid(timeline.get("moves", ()))
    return grouped.get(uid)


def _resolve_pose_track(timeline: dict, uid: int,
                        pose_track: tuple[list[float], list[dict]] | None
                        ) -> tuple[list[float], list[dict]] | None:
    if pose_track is not None:
        return pose_track
    if not timeline or not uid:
        return None
    grouped = anim_timeline.group_keys_by_uid(timeline.get("poses", ()))
    return grouped.get(uid)


def _build_light_prim(
    obj: PlacedObject,
    prim_name: str,
    origin: tuple[float, float, float],
    timeline: dict,
    frame_indices: list[int],
    phases: list[float],
    map_name: str | None,
    *,
    move_track: tuple[list[float], list[dict]] | None = None,
    monotonic_phases: bool = False,
    sample_prefixes: list[str] | None = None,
    xform_bake: Any = None,
    bake_indices: list[int] | None = None,
) -> str:
    light_type = obj.light_type
    if light_type == "omni":
        usd_type = "SphereLight"
        api_schemas: tuple[str, ...] = ()
    elif light_type == "spot":
        usd_type = "SphereLight"
        api_schemas = ("ShapingAPI",)
    elif light_type in ("barn", "ortho"):
        usd_type = "RectLight"
        api_schemas = ()
    elif light_type == "directional":
        usd_type = "DistantLight"
        api_schemas = ()
    else:
        usd_type = "SphereLight"
        api_schemas = ()

    custom_entries: list[tuple[str, str, str]] = [
        ("int", "dollyUid", str(int(obj.uid))),
        ("string", "dollyLibraryId", usd_string(obj.library_id)),
        ("string", "dollyLightType", usd_string(light_type)),
        ("double", "dollyRange", number(float(obj.radius))),
        ("double", "dollySoftness", number(float(obj.softness))),
        ("bool", "dollyCastShadows", _usd_bool(bool(obj.cast_shadows))),
    ]
    if obj.volumetric_fog:
        custom_entries.append(("bool", "dollyVolumetricFog", "true"))
    if obj.natural_falloff:
        custom_entries.append(("bool", "dollyNaturalFalloff", "true"))
    if map_name:
        custom_entries.append(("string", "mapName", usd_string(map_name)))

    meta_lines: list[str] = []
    if api_schemas:
        meta_lines.append(f"            prepend apiSchemas = {_usd_token_array(list(api_schemas))}")
    meta_lines.append(_format_custom_data(custom_entries, "            "))
    metadata = "\n".join(meta_lines)

    track = _resolve_move_track(timeline, obj.uid, move_track)
    body: list[str] = []
    size_x, size_y, _size_z = object_library.object_size(obj.library_id)
    ox, oy, oz = origin

    if track is not None:
        times, keys = track
        n_keys = len(keys)
        bezier_ease = anim_timeline.bezier_ease
        seg_info = _classify_segments(keys, times)
        _fmod = math.fmod
        def_intensity = float(obj.intensity)
        def_color = (float(obj.color[0]), float(obj.color[1]), float(obj.color[2]))
        def_inner = float(obj.inner_cone)
        def_outer = float(obj.outer_cone)
        def_softness = float(obj.softness)
        def_visible = bool(obj.visible)
        lum_scale = float(obj.luminaire_scale)

        color_strs: list[str] = []
        intensity_strs: list[str] = []
        pos_strs: list[str] = []
        rot_strs: list[str] = []
        vis_tokens: list[str] = []
        any_invisible = False
        radius_strs: list[str] = []
        cone_angle_strs: list[str] = []
        cone_soft_strs: list[str] = []
        width_strs: list[str] = []
        height_strs: list[str] = []
        dist_angle_strs: list[str] = []

        cursor = 0
        prev_rot: tuple[float, float, float] | None = None
        prev_ang_key: tuple[float, float, float] | None = None
        prev_rot_s = ""
        prev_pos_key: tuple[float, float, float] | None = None
        prev_pos_s = ""
        prev_col_key: tuple[float, float, float] | None = None
        prev_col_s = ""
        prev_int_val: float | None = None
        prev_int_s = ""
        prev_hold = -2
        last_vals = None

        for phase in phases:
            if monotonic_phases:
                while cursor < n_keys and times[cursor] <= phase:
                    cursor += 1
                idx = cursor
            else:
                idx = bisect_right(times, phase)

            if idx == 0:
                a = b = keys[0]
                u = 0.0
                hold = 0
            elif idx >= n_keys:
                a = b = keys[n_keys - 1]
                u = 0.0
                hold = n_keys - 1
            else:
                seg = idx - 1
                a = keys[seg]
                b = keys[idx]
                kind, span, bez = seg_info[seg]
                if span == 0.0:
                    u = 1.0
                    hold = idx
                elif kind == _EASE_STEP:
                    raw = (phase - times[seg]) / span
                    if raw >= 1.0:
                        u = 1.0
                        hold = idx
                    else:
                        u = 0.0
                        hold = seg
                else:
                    raw = (phase - times[seg]) / span
                    if raw <= 0.0:
                        u = 0.0
                        hold = seg
                    elif raw >= 1.0:
                        u = 1.0
                        hold = idx
                    elif kind == _EASE_LINEAR:
                        u = raw
                        hold = -1
                    elif kind == _EASE_SMOOTH:
                        u = raw * raw * (3.0 - 2.0 * raw)
                        hold = -1
                    else:
                        u = bezier_ease(bez, raw)
                        hold = seg if u == 0.0 else (idx if u == 1.0 else -1)

            if hold >= 0 and hold == prev_hold and last_vals is not None:
                c_s, i_s, p_s, r_s, v_tok, v_inv, ext = last_vals
                color_strs.append(c_s)
                intensity_strs.append(i_s)
                pos_strs.append(p_s)
                rot_strs.append(r_s)
                vis_tokens.append(v_tok)
                if v_inv:
                    any_invisible = True
                if usd_type == "SphereLight":
                    radius_strs.append(ext[0])
                    if light_type == "spot":
                        cone_angle_strs.append(ext[1])
                        cone_soft_strs.append(ext[2])
                elif usd_type == "RectLight":
                    width_strs.append(ext[0])
                    height_strs.append(ext[1])
                elif usd_type == "DistantLight":
                    dist_angle_strs.append(ext[0])
                continue

            ap, bp = a["position"], b["position"]
            aa, ba = a["angles"], b["angles"]
            px = ap[0] + (bp[0] - ap[0]) * u
            py = ap[1] + (bp[1] - ap[1]) * u
            pz = ap[2] + (bp[2] - ap[2]) * u
            dp = ba[0] - aa[0]
            if dp > 180.0 or dp < -180.0:
                dp = _fmod(dp, 360.0)
                if dp > 180.0:
                    dp -= 360.0
                elif dp < -180.0:
                    dp += 360.0
            dy = ba[1] - aa[1]
            if dy > 180.0 or dy < -180.0:
                dy = _fmod(dy, 360.0)
                if dy > 180.0:
                    dy -= 360.0
                elif dy < -180.0:
                    dy += 360.0
            dr = ba[2] - aa[2]
            if dr > 180.0 or dr < -180.0:
                dr = _fmod(dr, 360.0)
                if dr > 180.0:
                    dr -= 360.0
                elif dr < -180.0:
                    dr += 360.0
            ang_p = aa[0] + dp * u
            ang_y = aa[1] + dy * u
            ang_r = aa[2] + dr * u
            sc = a["scale"] + (b["scale"] - a["scale"]) * u

            if "visible" in a or "visible" in b:
                vis = bool((a if u < 0.5 else b).get("visible", True))
            else:
                vis = def_visible

            if "intensity" in a or "intensity" in b:
                ia, ib = a.get("intensity", 1.0), b.get("intensity", 1.0)
                ca, cb = a.get("color", (1.0, 1.0, 1.0)), b.get("color", (1.0, 1.0, 1.0))
                inten = ia + (ib - ia) * u
                cr = ca[0] + (cb[0] - ca[0]) * u
                cg = ca[1] + (cb[1] - ca[1]) * u
                cb_v = ca[2] + (cb[2] - ca[2]) * u
            else:
                inten = def_intensity
                cr, cg, cb_v = def_color

            if "inner_cone" in a or "inner_cone" in b or "outer_cone" in a or "outer_cone" in b or "radius" in a or "radius" in b:
                ica = a.get("inner_cone", b.get("inner_cone", anim_timeline.SHAPE_DEFAULTS["inner_cone"]))
                icb = b.get("inner_cone", ica)
                ic = ica + (icb - ica) * u
                oca = a.get("outer_cone", b.get("outer_cone", anim_timeline.SHAPE_DEFAULTS["outer_cone"]))
                ocb = b.get("outer_cone", oca)
                oc = oca + (ocb - oca) * u
            else:
                ic, oc = def_inner, def_outer

            if "softness" in a or "softness" in b:
                sa = a.get("softness", b.get("softness", 0.0))
                sb = b.get("softness", sa)
                sf = sa + (sb - sa) * u
            else:
                sf = def_softness

            ang_key = (ang_p, ang_y, ang_r)
            if ang_key != prev_ang_key:
                prev_rot = _light_usd_rot_continuous(ang_p, ang_y, ang_r, prev_rot)
                prev_rot_s = "(%.10g, %.10g, %.10g)" % prev_rot
                prev_ang_key = ang_key
            r_s = prev_rot_s

            col_key = (cr, cg, cb_v)
            if col_key != prev_col_key:
                prev_col_s = "(%.6g, %.6g, %.6g)" % col_key
                prev_col_key = col_key
            c_s = prev_col_s

            if inten != prev_int_val:
                prev_int_s = "%.10g" % inten
                prev_int_val = inten
            i_s = prev_int_s

            pos_key = (px, py, pz)
            if pos_key != prev_pos_key:
                prev_pos_s = "(%.10g, %.10g, %.10g)" % (px - ox, py - oy, pz - oz)
                prev_pos_key = pos_key
            p_s = prev_pos_s

            v_inv = not vis
            v_tok = '"inherited"' if vis else '"invisible"'
            if v_inv:
                any_invisible = True

            color_strs.append(c_s)
            intensity_strs.append(i_s)
            pos_strs.append(p_s)
            rot_strs.append(r_s)
            vis_tokens.append(v_tok)

            ext: tuple[str, ...] = ()
            if usd_type == "SphereLight":
                rad_s = "%.10g" % _sphere_light_radius(lum_scale, sf)
                radius_strs.append(rad_s)
                if light_type == "spot":
                    ca_s = "%.10g" % oc
                    cs_s = "%.6g" % _spot_cone_softness(ic, oc, sf)
                    cone_angle_strs.append(ca_s)
                    cone_soft_strs.append(cs_s)
                    ext = (rad_s, ca_s, cs_s)
                else:
                    ext = (rad_s,)
            elif usd_type == "RectLight":
                w_s = "%.10g" % (size_x * lum_scale * sc)
                h_s = "%.10g" % (size_y * lum_scale * sc)
                width_strs.append(w_s)
                height_strs.append(h_s)
                ext = (w_s, h_s)
            elif usd_type == "DistantLight":
                da_s = "%.10g" % _distant_light_angle(sf)
                dist_angle_strs.append(da_s)
                ext = (da_s,)

            prev_hold = hold
            last_vals = (c_s, i_s, p_s, r_s, v_tok, v_inv, ext)

        body.append(
            f"            color3f inputs:color.timeSamples = "
            f"{_usd_samples_at(frame_indices, color_strs, '            ', sample_prefixes)}"
        )
        body.append(
            f"            float inputs:intensity.timeSamples = "
            f"{_usd_samples_at(frame_indices, intensity_strs, '            ', sample_prefixes)}"
        )
        if usd_type == "SphereLight":
            body.append(
                f"            float inputs:radius.timeSamples = "
                f"{_usd_samples_at(frame_indices, radius_strs, '            ', sample_prefixes)}"
            )
            if light_type == "spot":
                body.append(
                    f"            float inputs:shaping:cone:angle.timeSamples = "
                    f"{_usd_samples_at(frame_indices, cone_angle_strs, '            ', sample_prefixes)}"
                )
                body.append(
                    f"            float inputs:shaping:cone:softness.timeSamples = "
                    f"{_usd_samples_at(frame_indices, cone_soft_strs, '            ', sample_prefixes)}"
                )
        elif usd_type == "RectLight":
            body.append(
                f"            float inputs:width.timeSamples = "
                f"{_usd_samples_at(frame_indices, width_strs, '            ', sample_prefixes)}"
            )
            body.append(
                f"            float inputs:height.timeSamples = "
                f"{_usd_samples_at(frame_indices, height_strs, '            ', sample_prefixes)}"
            )
        elif usd_type == "DistantLight":
            body.append(
                f"            float inputs:angle.timeSamples = "
                f"{_usd_samples_at(frame_indices, dist_angle_strs, '            ', sample_prefixes)}"
            )

        if xform_bake is not None and bake_indices:
            b_pos_strs: list[str] = []
            b_ang_series: list[tuple[float, float, float]] = []
            b_vis_tokens: list[str] = []
            b_any_inv = False
            for bi in bake_indices:
                tx, ty, tz, bp, by, br, _bs = xform_bake.samples[bi]
                b_pos_strs.append(_fmt3(tx - ox, ty - oy, tz - oz))
                b_ang_series.append((bp, by, br))
                vis = bool(xform_bake.visible[bi]) if bi < len(xform_bake.visible) else True
                if not vis:
                    b_any_inv = True
                b_vis_tokens.append('"inherited"' if vis else '"invisible"')
            b_rot_strs = [_fmt3(r[0], r[1], r[2]) for r in _light_rotations_xyz(b_ang_series)]
            if b_any_inv:
                body.append(
                    f"            token visibility.timeSamples = "
                    f"{_usd_samples_at(frame_indices, b_vis_tokens, '            ', sample_prefixes)}"
                )
            body.append(
                f"            double3 xformOp:translate.timeSamples = "
                f"{_usd_samples_at(frame_indices, b_pos_strs, '            ', sample_prefixes)}"
            )
            body.append(
                f"            float3 xformOp:rotateXYZ.timeSamples = "
                f"{_usd_samples_at(frame_indices, b_rot_strs, '            ', sample_prefixes)}"
            )
            body.append('            uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]')
        else:
            if any_invisible:
                body.append(
                    f"            token visibility.timeSamples = "
                    f"{_usd_samples_at(frame_indices, vis_tokens, '            ', sample_prefixes)}"
                )

            body.append(
                f"            double3 xformOp:translate.timeSamples = "
                f"{_usd_samples_at(frame_indices, pos_strs, '            ', sample_prefixes)}"
            )
            body.append(
                f"            float3 xformOp:rotateXYZ.timeSamples = "
                f"{_usd_samples_at(frame_indices, rot_strs, '            ', sample_prefixes)}"
            )
            body.append('            uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]')
    else:
        body.append(f"            color3f inputs:color = {usd_tuple(obj.color)}")
        body.append(f"            float inputs:intensity = {number(float(obj.intensity))}")
        if usd_type == "SphereLight":
            body.append(f"            float inputs:radius = {number(_sphere_light_radius(obj.luminaire_scale, obj.softness))}")
            if light_type == "spot":
                body.append(f"            float inputs:shaping:cone:angle = {number(float(obj.outer_cone))}")
                body.append(
                    f"            float inputs:shaping:cone:softness = "
                    f"{number(_spot_cone_softness(obj.inner_cone, obj.outer_cone, obj.softness))}"
                )
        elif usd_type == "RectLight":
            body.append(f"            float inputs:width = {number(size_x * obj.luminaire_scale * obj.scale)}")
            body.append(f"            float inputs:height = {number(size_y * obj.luminaire_scale * obj.scale)}")
        elif usd_type == "DistantLight":
            body.append(f"            float inputs:angle = {number(_distant_light_angle(obj.softness))}")

        if xform_bake is not None and bake_indices:
            b_pos_strs = []
            b_ang_series = []
            b_vis_tokens = []
            b_any_inv = False
            for bi in bake_indices:
                tx, ty, tz, bp, by, br, _bs = xform_bake.samples[bi]
                b_pos_strs.append(_fmt3(tx - ox, ty - oy, tz - oz))
                b_ang_series.append((bp, by, br))
                vis = bool(xform_bake.visible[bi]) if bi < len(xform_bake.visible) else True
                if not vis:
                    b_any_inv = True
                b_vis_tokens.append('"inherited"' if vis else '"invisible"')
            b_rot_strs = [_fmt3(r[0], r[1], r[2]) for r in _light_rotations_xyz(b_ang_series)]
            if b_any_inv:
                body.append(
                    f"            token visibility.timeSamples = "
                    f"{_usd_samples_at(frame_indices, b_vis_tokens, '            ', sample_prefixes)}"
                )
            body.append(
                f"            double3 xformOp:translate.timeSamples = "
                f"{_usd_samples_at(frame_indices, b_pos_strs, '            ', sample_prefixes)}"
            )
            body.append(
                f"            float3 xformOp:rotateXYZ.timeSamples = "
                f"{_usd_samples_at(frame_indices, b_rot_strs, '            ', sample_prefixes)}"
            )
            body.append('            uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]')
        else:
            if not obj.visible:
                body.append('            token visibility = "invisible"')

            rot = _light_rotations_xyz([tuple(obj.angles)])[0]
            body.append(f"            double3 xformOp:translate = {_fmt3(obj.position[0] - ox, obj.position[1] - oy, obj.position[2] - oz)}")
            body.append(f"            float3 xformOp:rotateXYZ = {_fmt3(rot[0], rot[1], rot[2])}")
            body.append('            uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]')

    body_text = "\n".join(body)
    return f"""        def {usd_type} "{prim_name}" (
{metadata}
        )
        {{
{body_text}
        }}"""


def _collect_bone_keys(obj: PlacedObject, timeline: dict,
                       pose_keys: list[dict] | None = None) -> list[str]:
    keys: set[str] = set((obj.rig_pose or {}).get("bones", {}).keys())
    if pose_keys is not None:
        for pose_key in pose_keys:
            bones = (pose_key.get("pose") or {}).get("bones")
            if bones:
                keys.update(bones.keys())
        return sorted(keys)
    if timeline and obj.uid:
        for pose_key in timeline.get("poses", ()):
            if pose_key.get("uid") == obj.uid:
                keys.update((pose_key.get("pose") or {}).get("bones", {}).keys())
    return sorted(keys)


def _merge_pose(base_pose: dict, keyed_pose: dict | None) -> dict:
    if not keyed_pose:
        return base_pose or {}
    merged = dict(base_pose or {})
    for layer in anim_timeline.POSE_LAYERS:
        if layer in keyed_pose:
            merged[layer] = keyed_pose[layer]
    return merged


def _pose_to_joint_trs(
    pose: dict,
    bone_keys: list[str],
    rest_locals: list[tuple[float, float, float]],
) -> tuple[list[tuple[float, float, float]], list[tuple[float, float, float, float]]]:
    controls = pose.get("controls", {}) or {}
    bones = pose.get("bones", {}) or {}
    ik = pose.get("ik", {}) or {}
    root_pos = pose.get("root_pos", (0.0, 0.0, 0.0))
    root_rot = pose.get("root_rot", (0.0, 0.0, 0.0))
    pelvis_z = float(ik.get("pelvis_z", 0.0))

    canonical_angles: list[tuple[float, float, float]] = [
        (float(root_rot[0]), float(root_rot[1]), float(root_rot[2])),
        (0.0, 0.0, 0.0),
        (float(controls.get("spine_bend", 0.0)),
         float(controls.get("spine_twist", 0.0)),
         float(controls.get("spine_lean", 0.0))),
        (0.0, 0.0, 0.0),
        (float(controls.get("head_pitch", 0.0)),
         float(controls.get("head_yaw", 0.0)),
         float(controls.get("head_roll", 0.0))),
        (float(controls.get("arm_l_swing", 0.0)),
         0.0,
         float(controls.get("arm_l_raise", 0.0))),
        (float(controls.get("elbow_l", 0.0)), 0.0, 0.0),
        (0.0, 0.0, 0.0),
        (float(controls.get("arm_r_swing", 0.0)),
         0.0,
         -float(controls.get("arm_r_raise", 0.0))),
        (float(controls.get("elbow_r", 0.0)), 0.0, 0.0),
        (0.0, 0.0, 0.0),
        (float(controls.get("leg_l_stride", 0.0)), 0.0, 0.0),
        (float(controls.get("knee_l", 0.0)), 0.0, 0.0),
        (float(controls.get("leg_r_stride", 0.0)), 0.0, 0.0),
        (float(controls.get("knee_r", 0.0)), 0.0, 0.0),
    ]

    translations = list(rest_locals)
    translations[0] = (
        rest_locals[0][0] + float(root_pos[0]),
        rest_locals[0][1] + float(root_pos[1]),
        rest_locals[0][2] + float(root_pos[2]),
    )
    translations[1] = (
        rest_locals[1][0],
        rest_locals[1][1],
        rest_locals[1][2] + pelvis_z,
    )

    rotations: list[tuple[float, float, float, float]] = [
        _angles_to_usd_quatf(*angles) for angles in canonical_angles
    ]
    for key in bone_keys:
        override = bones.get(key, (0.0, 0.0, 0.0))
        rotations.append(_angles_to_usd_quatf(float(override[0]), float(override[1]), float(override[2])))
    return translations, rotations


def _extract_pose_key(pose: dict, bone_keys: list[str]):
    """Pre-extract controls, IK pelvis, root TRS and precomputed bone quaternions once per key."""
    controls_dict = pose.get("controls") or {}
    has_controls = bool(controls_dict)
    controls = tuple(float(controls_dict.get(cid, 0.0)) for cid in rig_pose.CONTROL_IDS)

    ik = pose.get("ik") or {}
    pelvis_z = float(ik.get("pelvis_z", 0.0))
    ik_limbs = frozenset(name for name in rig_pose.IK_LIMBS if name in ik)
    ik_other = bool(ik_limbs) or bool(ik.get("stretch"))

    raw_rp = pose.get("root_pos")
    root_pos = (float(raw_rp[0]), float(raw_rp[1]), float(raw_rp[2])) if raw_rp else None
    raw_rr = pose.get("root_rot")
    root_rot = (float(raw_rr[0]), float(raw_rr[1]), float(raw_rr[2])) if raw_rr else None

    bones_dict = pose.get("bones") or {}
    has_bones = bool(bones_dict)
    bone_angles = []
    bone_quats = []
    angles_quat = anim_timeline._angles_quat
    for bk in bone_keys:
        raw = bones_dict.get(bk)
        if raw is not None:
            ang = (float(raw[0]), float(raw[1]), float(raw[2]))
            bone_angles.append(ang)
            bone_quats.append(angles_quat(ang))
        else:
            bone_angles.append((0.0, 0.0, 0.0))
            bone_quats.append(_IDENT_QUAT_XYZW)
    return (
        has_controls,
        controls,
        pelvis_z,
        ik_limbs,
        ik_other,
        root_pos,
        root_rot,
        has_bones,
        tuple(bone_angles),
        tuple(bone_quats),
    )


def _canonical_joint_angles(ctrl: tuple[float, ...], root_rot: tuple[float, float, float],
                            joint_idx: int) -> tuple[float, float, float]:
    if joint_idx == 0:
        return root_rot
    if joint_idx == 2:
        return (ctrl[_IDX_SPINE_BEND], ctrl[_IDX_SPINE_TWIST], ctrl[_IDX_SPINE_LEAN])
    if joint_idx == 4:
        return (ctrl[_IDX_HEAD_PITCH], ctrl[_IDX_HEAD_YAW], ctrl[_IDX_HEAD_ROLL])
    if joint_idx == 5:
        return (ctrl[_IDX_ARM_L_SWING], 0.0, ctrl[_IDX_ARM_L_RAISE])
    if joint_idx == 6:
        return (ctrl[_IDX_ELBOW_L], 0.0, 0.0)
    if joint_idx == 8:
        return (ctrl[_IDX_ARM_R_SWING], 0.0, -ctrl[_IDX_ARM_R_RAISE])
    if joint_idx == 9:
        return (ctrl[_IDX_ELBOW_R], 0.0, 0.0)
    if joint_idx == 11:
        return (ctrl[_IDX_LEG_L_STRIDE], 0.0, 0.0)
    if joint_idx == 12:
        return (ctrl[_IDX_KNEE_L], 0.0, 0.0)
    if joint_idx == 13:
        return (ctrl[_IDX_LEG_R_STRIDE], 0.0, 0.0)
    if joint_idx == 14:
        return (ctrl[_IDX_KNEE_R], 0.0, 0.0)
    return (0.0, 0.0, 0.0)


_DRIVEN_CANONICAL_JOINTS = (0, 2, 4, 5, 6, 8, 9, 11, 12, 13, 14)


def _build_skel_block(
    obj: PlacedObject,
    actor_prim_name: str,
    timeline: dict,
    frame_indices: list[int],
    phases: list[float],
    *,
    pose_track: tuple[list[float], list[dict]] | None = None,
    monotonic_phases: bool = False,
    skel_prefixes: list[str] | None = None,
) -> str:
    track = _resolve_pose_track(timeline, obj.uid, pose_track)
    pose_keys_list = track[1] if track is not None else []
    bone_keys = _collect_bone_keys(obj, timeline, pose_keys_list if track is not None else None)
    joint_specs: list[tuple[str, int, tuple[float, float, float]]] = list(_HUMANOID_JOINTS)
    for key in bone_keys:
        joint_specs.append((f"root/bone_{key}", 0, (0.0, 0.0, 0.0)))

    joint_names = [spec[0] for spec in joint_specs]
    rest_locals = [spec[2] for spec in joint_specs]

    bind_positions: list[tuple[float, float, float]] = []
    for _name, parent_idx, local in joint_specs:
        if parent_idx < 0:
            bind_positions.append(local)
        else:
            px, py, pz = bind_positions[parent_idx]
            bind_positions.append((px + local[0], py + local[1], pz + local[2]))

    bind_mats = "[" + ", ".join(_translation_matrix4d(pos) for pos in bind_positions) + "]"
    rest_mats = "[" + ", ".join(_translation_matrix4d(pos) for pos in rest_locals) + "]"
    scales_literal = "[" + ", ".join("(1, 1, 1)" for _ in joint_names) + "]"
    anim_path = f"</Dolly/Actors/{actor_prim_name}/Rig/Anim>"

    base_pose = obj.rig_pose or {}
    if track is not None:
        times, keys = track
        n_keys = len(keys)
        n_bones = len(bone_keys)
        n_joints = len(joint_names)
        bezier_ease = anim_timeline.bezier_ease
        angles_quat = anim_timeline._angles_quat
        ik_pelvis = rig_pose.ik_pelvis
        _round = round
        _sin = math.sin
        _cos = math.cos
        _sqrt = math.sqrt
        _acos = math.acos
        _half_rad = _HALF_DEG_TO_RAD
        seg_info = _classify_segments(keys, times)

        base_ext = _extract_pose_key(base_pose, bone_keys)
        base_controls = base_ext[1]
        base_pelvis_z = base_ext[2]
        base_root_pos = base_ext[5] or (0.0, 0.0, 0.0)
        base_root_rot = base_ext[6] or (0.0, 0.0, 0.0)
        base_bone_quats = base_ext[9]

        extracted = [_extract_pose_key(k["pose"], bone_keys) for k in keys]

        # Precompute static vs varying joints across base_pose and every keyframe.
        effective_ctrl_sets = [base_controls]
        effective_rrot_sets = [base_root_rot]
        effective_bone_sets = [base_bone_quats]
        for ext in extracted:
            effective_ctrl_sets.append(ext[1] if ext[0] else base_controls)
            effective_rrot_sets.append(ext[6] if ext[6] is not None else base_root_rot)
            effective_bone_sets.append(ext[9] if ext[7] else base_bone_quats)

        static_rot_strs: list[str] = [_IDENT_QUAT_STR] * n_joints
        # Partition varying canonical joints by Euler-to-quat specialization and
        # assign contiguous float slots in ``q_buf`` so each frame formats the
        # entire joint array in a single C ``%`` operation with zero per-joint
        # tuple/string allocations or ``join`` calls.
        pitch_specs: list[tuple[int, int, int]] = []  # (joint_idx, ctrl_idx, buf_off)
        pitch_roll_specs: list[tuple[int, int, int, float, int]] = []  # (j, p_idx, r_idx, r_sign, buf_off)
        xyz_specs: list[tuple[int, int, int, int, int]] = []  # (j, p_idx, y_idx, r_idx, buf_off); -1 => root_rot
        _PITCH_MAP = {
            6: _IDX_ELBOW_L, 9: _IDX_ELBOW_R,
            11: _IDX_LEG_L_STRIDE, 12: _IDX_KNEE_L,
            13: _IDX_LEG_R_STRIDE, 14: _IDX_KNEE_R,
        }
        _PR_MAP = {
            5: (_IDX_ARM_L_SWING, _IDX_ARM_L_RAISE, 1.0),
            8: (_IDX_ARM_R_SWING, _IDX_ARM_R_RAISE, -1.0),
        }
        _XYZ_MAP = {
            0: (-1, -1, -1),
            2: (_IDX_SPINE_BEND, _IDX_SPINE_TWIST, _IDX_SPINE_LEAN),
            4: (_IDX_HEAD_PITCH, _IDX_HEAD_YAW, _IDX_HEAD_ROLL),
        }
        varying_canonical_kind: dict[int, int] = {}
        for j in _DRIVEN_CANONICAL_JOINTS:
            first_ang = _canonical_joint_angles(effective_ctrl_sets[0], effective_rrot_sets[0], j)
            varies = False
            for idx_e in range(1, len(effective_ctrl_sets)):
                if _canonical_joint_angles(effective_ctrl_sets[idx_e], effective_rrot_sets[idx_e], j) != first_ang:
                    varies = True
                    break
            if varies:
                if j in _PITCH_MAP:
                    varying_canonical_kind[j] = 1
                elif j in _PR_MAP:
                    varying_canonical_kind[j] = 2
                else:
                    varying_canonical_kind[j] = 3
            else:
                q_wxyz = _usd_quatf(angles_quat(first_ang))
                static_rot_strs[j] = "(%.6g, %.6g, %.6g, %.6g)" % q_wxyz

        varying_bones: list[int] = []
        varying_bone_set: set[int] = set()
        for b in range(n_bones):
            first_q = effective_bone_sets[0][b]
            varies = any(effective_bone_sets[idx_e][b] != first_q for idx_e in range(1, len(effective_bone_sets)))
            if varies:
                varying_bones.append(b)
                varying_bone_set.add(b)
            else:
                static_rot_strs[15 + b] = "(%.6g, %.6g, %.6g, %.6g)" % (
                    first_q[3], first_q[0], first_q[1], first_q[2]
                )

        # Build the single per-actor rotation template and flat ``q_buf`` layout
        # in joint order 0..n_joints-1.
        fmt_parts: list[str] = []
        buf_off = 0
        bone_off: list[int] = [-1] * n_bones
        for j in range(15):
            kind_j = varying_canonical_kind.get(j, 0)
            if kind_j == 0:
                fmt_parts.append(static_rot_strs[j])
            elif kind_j == 1:
                fmt_parts.append("(%.6g, 0, %.6g, 0)")
                pitch_specs.append((j, _PITCH_MAP[j], buf_off))
                buf_off += 2
            elif kind_j == 2:
                fmt_parts.append("(%.6g, %.6g, %.6g, %.6g)")
                pi, ri, rs = _PR_MAP[j]
                pitch_roll_specs.append((j, pi, ri, rs, buf_off))
                buf_off += 4
            else:
                fmt_parts.append("(%.6g, %.6g, %.6g, %.6g)")
                pi, yi, ri = _XYZ_MAP[j]
                xyz_specs.append((j, pi, yi, ri, buf_off))
                buf_off += 4
        for b in range(n_bones):
            if b in varying_bone_set:
                fmt_parts.append("(%.6g, %.6g, %.6g, %.6g)")
                bone_off[b] = buf_off
                buf_off += 4
            else:
                fmt_parts.append(static_rot_strs[15 + b])
        rot_row_fmt = "[" + ", ".join(fmt_parts) + "]"
        q_buf = [0.0] * buf_off
        varying_bones_off = tuple((b, bone_off[b]) for b in varying_bones)

        # Precompute per-segment metadata including pre-scaled slerp vectors.
        seg_meta = []
        for s_idx in range(n_keys - 1):
            ea = extracted[s_idx]
            eb = extracted[s_idx + 1]
            ca, cb = ea[1], eb[1]
            active_ctrls = tuple(
                (c, ca[c], cb[c] - ca[c], _CTRL_RANGES[c][0], _CTRL_RANGES[c][1])
                for c in range(_CTRL_COUNT) if ca[c] != 0.0 or cb[c] != 0.0
            )
            shared_ik_limbs = bool(ea[3] & eb[3])
            ba_ang, bb_ang = ea[8], eb[8]
            seg_bones_active = ea[7] or eb[7]
            slerp_specs = []
            const_bones = []
            has_const_non_ident = False
            if seg_bones_active:
                qa_all, qb_all = ea[9], eb[9]
                varying_set_local = set()
                for b, boff in varying_bones_off:
                    if ba_ang[b] != bb_ang[b]:
                        varying_set_local.add(b)
                        ax, ay, az, aw = qa_all[b]
                        bx, by, bz, bw = qb_all[b]
                        dot = ax * bx + ay * by + az * bz + aw * bw
                        if dot < 0.0:
                            bx, by, bz, bw = -bx, -by, -bz, -bw
                            dot = -dot
                        if dot < 0.9995:
                            angle = _acos(1.0 if dot > 1.0 else dot)
                            inv_sin = 1.0 / _sin(angle)
                            slerp_specs.append((
                                boff,
                                ax * inv_sin, ay * inv_sin, az * inv_sin, aw * inv_sin,
                                bx * inv_sin, by * inv_sin, bz * inv_sin, bw * inv_sin,
                                True, angle,
                            ))
                        else:
                            slerp_specs.append((
                                boff, ax, ay, az, aw, bx, by, bz, bw, False, 0.0,
                            ))
                    else:
                        const_bones.append((boff, qa_all[b]))
                for b in range(n_bones):
                    if b not in varying_set_local:
                        qc = qa_all[b]
                        if abs(qc[0]) > 1e-11 or abs(qc[1]) > 1e-11 or abs(qc[2]) > 1e-11:
                            has_const_non_ident = True
                            break
            seg_meta.append((
                active_ctrls,
                shared_ik_limbs,
                seg_bones_active,
                tuple(slerp_specs),
                tuple(const_bones),
                has_const_non_ident,
            ))

        # Pre-format constant translation tail (joints 2..N-1 never move).
        r0x, r0y, r0z = rest_locals[0]
        r1x, r1y, r1z = rest_locals[1]
        rest_tail_str = ", ".join(_fmt3(t[0], t[1], t[2]) for t in rest_locals[2:])

        trans_frames: list[str] = []
        rot_frames: list[str] = []
        prev_canon_ang: list[object] = [None] * 15
        ctrl_buf = [0.0] * _CTRL_COUNT
        zero_ctrls = [0.0] * _CTRL_COUNT
        trans_fmt = "[(%.10g, %.10g, %.10g), (%.10g, %.10g, %.10g), " + rest_tail_str + "]"
        has_prev = False

        cursor = 0
        prev_hold = -2
        prev_interp_seg = -2
        last_trans_str = ""
        last_rot_str = ""
        last_tp_key = None

        for phase in phases:
            if monotonic_phases:
                while cursor < n_keys and times[cursor] <= phase:
                    cursor += 1
                idx = cursor
            else:
                idx = bisect_right(times, phase)

            if idx == 0:
                hold = 0
                seg = -1
                u = 0.0
            elif idx >= n_keys:
                hold = n_keys - 1
                seg = -1
                u = 0.0
            else:
                seg = idx - 1
                kind, span, bez = seg_info[seg]
                if span == 0.0:
                    hold = idx
                    u = 1.0
                elif kind == _EASE_STEP:
                    raw = (phase - times[seg]) / span
                    if raw >= 1.0:
                        hold = idx
                        u = 1.0
                    else:
                        hold = seg
                        u = 0.0
                else:
                    raw = (phase - times[seg]) / span
                    if raw <= 0.0:
                        hold = seg
                        u = 0.0
                    elif raw >= 1.0:
                        hold = idx
                        u = 1.0
                    elif kind == _EASE_LINEAR:
                        u = raw
                        hold = -1
                    elif kind == _EASE_SMOOTH:
                        u = raw * raw * (3.0 - 2.0 * raw)
                        hold = -1
                    else:
                        u = bezier_ease(bez, raw)
                        hold = seg if u <= 0.0 else (idx if u >= 1.0 else -1)

            if hold >= 0 and hold == prev_hold:
                trans_frames.append(last_trans_str)
                rot_frames.append(last_rot_str)
                continue

            if hold >= 0:
                ext = extracted[hold]
                ctrl = ext[1] if ext[0] else base_controls
                has_ik = ext[2] != 0.0 or ext[4]
                pelvis_z = ext[2] if has_ik else base_pelvis_z
                rpos = ext[5] if ext[5] is not None else base_root_pos
                rrot = ext[6] if ext[6] is not None else base_root_rot
                b_quats = ext[9] if ext[7] else base_bone_quats

                tp_key = (rpos, pelvis_z)
                if tp_key != last_tp_key:
                    last_trans_str = trans_fmt % (
                        r0x + rpos[0], r0y + rpos[1], r0z + rpos[2],
                        r1x, r1y, r1z + pelvis_z,
                    )
                    last_tp_key = tp_key

                for j, ci, o in pitch_specs:
                    p_ang = ctrl[ci]
                    if prev_canon_ang[j] == p_ang:
                        continue
                    prev_canon_ang[j] = p_ang
                    hp = p_ang * _half_rad
                    qy, qw = _sin(hp), _cos(hp)
                    if has_prev and q_buf[o] * qw + q_buf[o + 1] * qy < 0.0:
                        qw = -qw
                        qy = -qy
                    q_buf[o] = qw
                    q_buf[o + 1] = qy

                for j, pi, ri, rs, o in pitch_roll_specs:
                    ang2 = (ctrl[pi], ctrl[ri] * rs)
                    if prev_canon_ang[j] == ang2:
                        continue
                    prev_canon_ang[j] = ang2
                    hp = ang2[0] * _half_rad
                    hr = ang2[1] * _half_rad
                    cp, sp = _cos(hp), _sin(hp)
                    cr, sr = _cos(hr), _sin(hr)
                    qx, qy, qz, qw = sr * cp, cr * sp, -sr * sp, cr * cp
                    if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                        qw = -qw
                        qx = -qx
                        qy = -qy
                        qz = -qz
                    q_buf[o] = qw
                    q_buf[o + 1] = qx
                    q_buf[o + 2] = qy
                    q_buf[o + 3] = qz

                for j, pi, yi, ri, o in xyz_specs:
                    ang3 = rrot if pi < 0 else (ctrl[pi], ctrl[yi], ctrl[ri])
                    if prev_canon_ang[j] == ang3:
                        continue
                    prev_canon_ang[j] = ang3
                    hp = ang3[0] * _half_rad
                    hy = ang3[1] * _half_rad
                    hr = ang3[2] * _half_rad
                    cp, sp = _cos(hp), _sin(hp)
                    cy, sy = _cos(hy), _sin(hy)
                    cr, sr = _cos(hr), _sin(hr)
                    qx = sr * cp * cy - cr * sp * sy
                    qy = cr * sp * cy + sr * cp * sy
                    qz = cr * cp * sy - sr * sp * cy
                    qw = cr * cp * cy + sr * sp * sy
                    if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                        qw = -qw
                        qx = -qx
                        qy = -qy
                        qz = -qz
                    q_buf[o] = qw
                    q_buf[o + 1] = qx
                    q_buf[o + 2] = qy
                    q_buf[o + 3] = qz

                for b, o in varying_bones_off:
                    qx, qy, qz, qw = b_quats[b]
                    if has_prev:
                        if (q_buf[o] == qw and q_buf[o + 1] == qx
                                and q_buf[o + 2] == qy and q_buf[o + 3] == qz):
                            continue
                        if (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                            qw = -qw
                            qx = -qx
                            qy = -qy
                            qz = -qz
                    q_buf[o] = qw
                    q_buf[o + 1] = qx
                    q_buf[o + 2] = qy
                    q_buf[o + 3] = qz

                has_prev = True
                last_rot_str = rot_row_fmt % tuple(q_buf) if buf_off else rot_row_fmt
                prev_hold = hold
                prev_interp_seg = -2
                trans_frames.append(last_trans_str)
                rot_frames.append(last_rot_str)
                continue

            # Interpolated frame inside segment (seg, seg + 1) with 0 < u < 1.
            ea = extracted[seg]
            eb = extracted[seg + 1]
            active_ctrls, shared_ik_limbs, seg_bones_active, slerp_specs, const_bones, has_const_non_ident = seg_meta[seg]
            seg_changed = (seg != prev_interp_seg)
            prev_interp_seg = seg

            # Controls layer
            if active_ctrls:
                if seg_changed:
                    ctrl_buf[:] = zero_ctrls
                any_nz = False
                for c, ca_c, dc, lo, hi in active_ctrls:
                    v = ca_c + dc * u
                    if v:
                        if v < lo:
                            v = lo
                        elif v > hi:
                            v = hi
                        ctrl_buf[c] = v
                        any_nz = True
                    else:
                        ctrl_buf[c] = 0.0
                ctrl = ctrl_buf if any_nz else base_controls
            else:
                ctrl = base_controls

            # IK pelvis_z layer
            pelvis_raw = ea[2] + (eb[2] - ea[2]) * u
            pelvis_clamped = ik_pelvis(pelvis_raw) if pelvis_raw else 0.0
            has_ik = (
                pelvis_clamped != 0.0
                or shared_ik_limbs
                or (ea[4] if u < 0.5 else eb[4])
            )
            pelvis_z = pelvis_clamped if has_ik else base_pelvis_z

            # root_pos layer
            rpa, rpb = ea[5], eb[5]
            if rpa is None and rpb is None:
                rpos = base_root_pos
            else:
                ax, ay, az = rpa if rpa is not None else (0.0, 0.0, 0.0)
                bx, by, bz = rpb if rpb is not None else (0.0, 0.0, 0.0)
                vx = ax + (bx - ax) * u
                vy = ay + (by - ay) * u
                vz = az + (bz - az) * u
                if abs(vx) > 1e-9 or abs(vy) > 1e-9 or abs(vz) > 1e-9:
                    rx = _round(vx, 4) + 0.0
                    ry = _round(vy, 4) + 0.0
                    rz = _round(vz, 4) + 0.0
                    rpos = (rx, ry, rz) if (rx or ry or rz) else base_root_pos
                else:
                    rpos = base_root_pos

            # root_rot layer
            rra, rrb = ea[6], eb[6]
            if rra is None and rrb is None:
                rrot = base_root_rot
            else:
                ax, ay, az = rra if rra is not None else (0.0, 0.0, 0.0)
                bx, by, bz = rrb if rrb is not None else (0.0, 0.0, 0.0)
                vx = ax + (bx - ax) * u
                vy = ay + (by - ay) * u
                vz = az + (bz - az) * u
                if abs(vx) > 1e-9 or abs(vy) > 1e-9 or abs(vz) > 1e-9:
                    rx = _round(vx, 4) + 0.0
                    ry = _round(vy, 4) + 0.0
                    rz = _round(vz, 4) + 0.0
                    rrot = (rx, ry, rz) if (rx or ry or rz) else base_root_rot
                else:
                    rrot = base_root_rot

            tp_key = (rpos, pelvis_z)
            if tp_key != last_tp_key:
                last_trans_str = trans_fmt % (
                    r0x + rpos[0], r0y + rpos[1], r0z + rpos[2],
                    r1x, r1y, r1z + pelvis_z,
                )
                last_tp_key = tp_key

            for j, ci, o in pitch_specs:
                p_ang = ctrl[ci]
                if prev_canon_ang[j] == p_ang:
                    continue
                prev_canon_ang[j] = p_ang
                hp = p_ang * _half_rad
                qy, qw = _sin(hp), _cos(hp)
                if has_prev and q_buf[o] * qw + q_buf[o + 1] * qy < 0.0:
                    qw = -qw
                    qy = -qy
                q_buf[o] = qw
                q_buf[o + 1] = qy

            for j, pi, ri, rs, o in pitch_roll_specs:
                ang2 = (ctrl[pi], ctrl[ri] * rs)
                if prev_canon_ang[j] == ang2:
                    continue
                prev_canon_ang[j] = ang2
                hp = ang2[0] * _half_rad
                hr = ang2[1] * _half_rad
                cp, sp = _cos(hp), _sin(hp)
                cr, sr = _cos(hr), _sin(hr)
                qx, qy, qz, qw = sr * cp, cr * sp, -sr * sp, cr * cp
                if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                    qw = -qw
                    qx = -qx
                    qy = -qy
                    qz = -qz
                q_buf[o] = qw
                q_buf[o + 1] = qx
                q_buf[o + 2] = qy
                q_buf[o + 3] = qz

            for j, pi, yi, ri, o in xyz_specs:
                ang3 = rrot if pi < 0 else (ctrl[pi], ctrl[yi], ctrl[ri])
                if prev_canon_ang[j] == ang3:
                    continue
                prev_canon_ang[j] = ang3
                hp = ang3[0] * _half_rad
                hy = ang3[1] * _half_rad
                hr = ang3[2] * _half_rad
                cp, sp = _cos(hp), _sin(hp)
                cy, sy = _cos(hy), _sin(hy)
                cr, sr = _cos(hr), _sin(hr)
                qx = sr * cp * cy - cr * sp * sy
                qy = cr * sp * cy + sr * cp * sy
                qz = cr * cp * sy - sr * sp * cy
                qw = cr * cp * cy + sr * sp * sy
                if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                    qw = -qw
                    qx = -qx
                    qy = -qy
                    qz = -qz
                q_buf[o] = qw
                q_buf[o + 1] = qx
                q_buf[o + 2] = qy
                q_buf[o + 3] = qz

            # Bones layer: direct quaternion slerp with pre-scaled segment vectors.
            if not seg_bones_active:
                if seg_changed:
                    for b, o in varying_bones_off:
                        qx, qy, qz, qw = base_bone_quats[b]
                        if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                            qw = -qw
                            qx = -qx
                            qy = -qy
                            qz = -qz
                        q_buf[o] = qw
                        q_buf[o + 1] = qx
                        q_buf[o + 2] = qy
                        q_buf[o + 3] = qz
            elif has_const_non_ident:
                if seg_changed:
                    for o, q_c in const_bones:
                        qx, qy, qz, qw = q_c
                        if has_prev:
                            if (q_buf[o] == qw and q_buf[o + 1] == qx
                                    and q_buf[o + 2] == qy and q_buf[o + 3] == qz):
                                continue
                            if (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                                qw = -qw
                                qx = -qx
                                qy = -qy
                                qz = -qz
                        q_buf[o] = qw
                        q_buf[o + 1] = qx
                        q_buf[o + 2] = qy
                        q_buf[o + 3] = qz
                one_minus_u = 1.0 - u
                for o, ax, ay, az, aw, bx, by, bz, bw, use_slerp, angle in slerp_specs:
                    if use_slerp:
                        wa = _sin(one_minus_u * angle)
                        wb = _sin(u * angle)
                        qx = ax * wa + bx * wb
                        qy = ay * wa + by * wb
                        qz = az * wa + bz * wb
                        qw = aw * wa + bw * wb
                    else:
                        qx = ax * one_minus_u + bx * u
                        qy = ay * one_minus_u + by * u
                        qz = az * one_minus_u + bz * u
                        qw = aw * one_minus_u + bw * u
                        inv_l = 1.0 / (_sqrt(qx * qx + qy * qy + qz * qz + qw * qw) or 1.0)
                        qx *= inv_l
                        qy *= inv_l
                        qz *= inv_l
                        qw *= inv_l
                    if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                        qw = -qw
                        qx = -qx
                        qy = -qy
                        qz = -qz
                    q_buf[o] = qw
                    q_buf[o + 1] = qx
                    q_buf[o + 2] = qy
                    q_buf[o + 3] = qz
            else:
                one_minus_u = 1.0 - u
                any_non_ident = False
                computed_bones = []
                for o, ax, ay, az, aw, bx, by, bz, bw, use_slerp, angle in slerp_specs:
                    if use_slerp:
                        wa = _sin(one_minus_u * angle)
                        wb = _sin(u * angle)
                        qx = ax * wa + bx * wb
                        qy = ay * wa + by * wb
                        qz = az * wa + bz * wb
                        qw = aw * wa + bw * wb
                    else:
                        qx = ax * one_minus_u + bx * u
                        qy = ay * one_minus_u + by * u
                        qz = az * one_minus_u + bz * u
                        qw = aw * one_minus_u + bw * u
                        inv_l = 1.0 / (_sqrt(qx * qx + qy * qy + qz * qz + qw * qw) or 1.0)
                        qx *= inv_l
                        qy *= inv_l
                        qz *= inv_l
                        qw *= inv_l
                    if not any_non_ident and (abs(qx) > 1e-11 or abs(qy) > 1e-11 or abs(qz) > 1e-11):
                        any_non_ident = True
                    computed_bones.append((o, qw, qx, qy, qz))
                if not any_non_ident:
                    for b, o in varying_bones_off:
                        qx, qy, qz, qw = base_bone_quats[b]
                        if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                            qw = -qw
                            qx = -qx
                            qy = -qy
                            qz = -qz
                        q_buf[o] = qw
                        q_buf[o + 1] = qx
                        q_buf[o + 2] = qy
                        q_buf[o + 3] = qz
                    prev_interp_seg = -2
                else:
                    if seg_changed:
                        for o, q_c in const_bones:
                            qx, qy, qz, qw = q_c
                            if has_prev:
                                if (q_buf[o] == qw and q_buf[o + 1] == qx
                                        and q_buf[o + 2] == qy and q_buf[o + 3] == qz):
                                    continue
                                if (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                                    qw = -qw
                                    qx = -qx
                                    qy = -qy
                                    qz = -qz
                            q_buf[o] = qw
                            q_buf[o + 1] = qx
                            q_buf[o + 2] = qy
                            q_buf[o + 3] = qz
                    for o, qw, qx, qy, qz in computed_bones:
                        if has_prev and (q_buf[o] * qw + q_buf[o + 1] * qx + q_buf[o + 2] * qy + q_buf[o + 3] * qz) < 0.0:
                            qw = -qw
                            qx = -qx
                            qy = -qy
                            qz = -qz
                        q_buf[o] = qw
                        q_buf[o + 1] = qx
                        q_buf[o + 2] = qy
                        q_buf[o + 3] = qz

            has_prev = True
            last_rot_str = rot_row_fmt % tuple(q_buf) if buf_off else rot_row_fmt
            prev_hold = -1
            trans_frames.append(last_trans_str)
            rot_frames.append(last_rot_str)

        anim_body = (
            f"                    uniform token[] joints = {_usd_token_array(joint_names)}\n"
            f"                    float3[] translations.timeSamples = "
            f"{_usd_samples_at(frame_indices, trans_frames, '                    ', skel_prefixes)}\n"
            f"                    quatf[] rotations.timeSamples = "
            f"{_usd_samples_at(frame_indices, rot_frames, '                    ', skel_prefixes)}\n"
            f"                    half3[] scales = {scales_literal}"
        )
    else:
        trans, rots = _pose_to_joint_trs(base_pose, bone_keys, rest_locals)
        trans_literal = "[" + ", ".join(_fmt3(*t) for t in trans) + "]"
        rots_literal = "[" + ", ".join(_fmt4(*q) for q in rots) + "]"
        anim_body = (
            f"                    uniform token[] joints = {_usd_token_array(joint_names)}\n"
            f"                    float3[] translations = {trans_literal}\n"
            f"                    quatf[] rotations = {rots_literal}\n"
            f"                    half3[] scales = {scales_literal}"
        )

    return f"""
            def SkelRoot "Rig"
            {{
                def Skeleton "Skeleton" (
                    prepend apiSchemas = ["SkelBindingAPI"]
                )
                {{
                    rel skel:animationSource = {anim_path}
                    uniform token[] joints = {_usd_token_array(joint_names)}
                    uniform matrix4d[] bindTransforms = {bind_mats}
                    uniform matrix4d[] restTransforms = {rest_mats}
                }}

                def SkelAnimation "Anim"
                {{
{anim_body}
                }}
            }}"""


def _build_baked_skel_block(
    actor_bake: Any,
    actor_prim_name: str,
    frame_indices: list[int],
    bake_indices: list[int],
    *,
    skel_prefixes: list[str] | None = None,
) -> str:
    joint_paths = actor_bake.usd_joint_paths()
    jcount = len(joint_paths)
    bind_mats = "[" + ", ".join(_row_matrix4d(m) for m in actor_bake.bind_matrices) + "]"
    rest_mats = "[" + ", ".join(_row_matrix4d(m) for m in actor_bake.rest_matrices) + "]"
    scales_literal = "[" + ", ".join("(1, 1, 1)" for _ in range(jcount)) + "]"
    anim_path = f"</Dolly/Actors/{actor_prim_name}/Rig/Anim>"

    # Detect static joints & hold frames once so static joints are formatted only once
    # and repeated/held frames reuse their cached row strings.
    js = actor_bake.joint_samples
    first_bi = bake_indices[0]
    first_row = js[first_bi]
    t_buf = [""] * jcount
    r_buf = [""] * jcount
    prev_t: list[tuple[float, float, float]] = [(0.0, 0.0, 0.0)] * jcount
    prev_quats: list[tuple[float, float, float, float]] = [(1.0, 0.0, 0.0, 0.0)] * jcount
    for j in range(jcount):
        tx, ty, tz, qx, qy, qz, qw = first_row[j]
        ftx, fty, ftz = float(tx), float(ty), float(tz)
        fqw, fqx, fqy, fqz = float(qw), float(qx), float(qy), float(qz)
        prev_t[j] = (ftx, fty, ftz)
        prev_quats[j] = (fqw, fqx, fqy, fqz)
        t_buf[j] = _fmt3(ftx, fty, ftz)
        r_buf[j] = _fmt4(fqw, fqx, fqy, fqz)

    anim_t_joints: list[int] = list(range(jcount))
    anim_r_joints: list[int] = list(range(jcount))
    try:
        import numpy as np
        arr = np.asarray(js, dtype=np.float64)
        if arr.ndim == 3 and arr.shape[1] == jcount and arr.shape[2] == 7 and len(bake_indices) > 1:
            sub = arr[bake_indices]
            t_diff = np.any(sub[:, :, :3] != sub[0:1, :, :3], axis=(0, 2))
            r_diff = np.any(sub[:, :, 3:7] != sub[0:1, :, 3:7], axis=(0, 2))
            anim_t_joints = [int(j) for j in np.flatnonzero(t_diff)]
            anim_r_joints = [int(j) for j in np.flatnonzero(r_diff)]
    except Exception:
        pass

    last_t_str = "[" + ", ".join(t_buf) + "]"
    last_r_str = "[" + ", ".join(r_buf) + "]"
    trans_frames: list[str] = [last_t_str]
    rot_frames: list[str] = [last_r_str]
    prev_bi = first_bi

    for bi in bake_indices[1:]:
        if bi == prev_bi:
            trans_frames.append(last_t_str)
            rot_frames.append(last_r_str)
            continue
        row = js[bi]
        t_changed = False
        for j in anim_t_joints:
            s = row[j]
            cur_t = (float(s[0]), float(s[1]), float(s[2]))
            if cur_t != prev_t[j]:
                prev_t[j] = cur_t
                t_buf[j] = _fmt3(cur_t[0], cur_t[1], cur_t[2])
                t_changed = True
        if t_changed:
            last_t_str = "[" + ", ".join(t_buf) + "]"

        r_changed = False
        for j in anim_r_joints:
            s = row[j]
            fqx, fqy, fqz, fqw = float(s[3]), float(s[4]), float(s[5]), float(s[6])
            pq = prev_quats[j]
            if (pq[0] * fqw + pq[1] * fqx + pq[2] * fqy + pq[3] * fqz) < 0.0:
                fqw, fqx, fqy, fqz = -fqw, -fqx, -fqy, -fqz
            cur_q = (fqw, fqx, fqy, fqz)
            if cur_q != pq:
                prev_quats[j] = cur_q
                r_buf[j] = _fmt4(fqw, fqx, fqy, fqz)
                r_changed = True
        if r_changed:
            last_r_str = "[" + ", ".join(r_buf) + "]"

        trans_frames.append(last_t_str)
        rot_frames.append(last_r_str)
        prev_bi = bi

    anim_lines = [
        f"                    uniform token[] joints = {_usd_token_array(joint_paths)}",
        f"                    float3[] translations.timeSamples = "
        f"{_usd_samples_at(frame_indices, trans_frames, '                    ', skel_prefixes)}",
        f"                    quatf[] rotations.timeSamples = "
        f"{_usd_samples_at(frame_indices, rot_frames, '                    ', skel_prefixes)}",
        f"                    half3[] scales = {scales_literal}",
    ]
    morph_names = list(getattr(actor_bake, "morph_names", ()) or ())
    raw_mw = getattr(actor_bake, "morph_weights", None)
    if morph_names and raw_mw is not None and len(raw_mw) > 0:
        weight_frames: list[str] = []
        mw_prev_bi = -1
        mw_last_str = ""
        for bi in bake_indices:
            if bi == mw_prev_bi:
                weight_frames.append(mw_last_str)
                continue
            mw_last_str = "[" + ", ".join(_fmt_num(float(w)) for w in raw_mw[bi]) + "]"
            weight_frames.append(mw_last_str)
            mw_prev_bi = bi
        anim_lines.append(f"                    uniform token[] blendShapes = {_usd_token_array(morph_names)}")
        anim_lines.append(
            f"                    float[] blendShapeWeights.timeSamples = "
            f"{_usd_samples_at(frame_indices, weight_frames, '                    ', skel_prefixes)}"
        )
    anim_body = "\n".join(anim_lines)
    return f"""
            def SkelRoot "Rig"
            {{
                def Skeleton "Skeleton" (
                    prepend apiSchemas = ["SkelBindingAPI"]
                )
                {{
                    rel skel:animationSource = {anim_path}
                    uniform token[] joints = {_usd_token_array(joint_paths)}
                    uniform matrix4d[] bindTransforms = {bind_mats}
                    uniform matrix4d[] restTransforms = {rest_mats}
                }}

                def SkelAnimation "Anim"
                {{
{anim_body}
                }}
            }}"""


def _build_xform_prim(
    obj: PlacedObject,
    prim_name: str,
    origin: tuple[float, float, float],
    timeline: dict,
    frame_indices: list[int],
    phases: list[float],
    map_name: str | None,
    *,
    is_actor: bool,
    move_track: tuple[list[float], list[dict]] | None = None,
    pose_track: tuple[list[float], list[dict]] | None = None,
    pre_clips: list[str] | None = None,
    monotonic_phases: bool = False,
    sample_prefixes: list[str] | None = None,
    skel_prefixes: list[str] | None = None,
    actor_bake: Any = None,
    xform_bake: Any = None,
    bake_indices: list[int] | None = None,
) -> str:
    vpk_path = _normalize_vpk_path(obj.model)
    hero_id = _extract_hero_id(vpk_path) if is_actor else ""
    kind_label = "character" if is_actor else obj.resolved_kind

    custom_entries: list[tuple[str, str, str]] = []
    if vpk_path:
        custom_entries.append(("string", "vpkModelPath", usd_string(vpk_path)))
    custom_entries.append(("int", "dollyUid", str(int(obj.uid))))
    custom_entries.append(("string", "dollyLibraryId", usd_string(obj.library_id)))
    custom_entries.append(("string", "dollyKind", usd_string(kind_label)))
    if map_name:
        custom_entries.append(("string", "mapName", usd_string(map_name)))
    if hero_id:
        custom_entries.append(("string", "heroId", usd_string(hero_id)))
    if obj.attach_uid:
        custom_entries.append(("int", "dollyAttachUid", str(int(obj.attach_uid))))
        custom_entries.append(("string", "dollyAttachBone", usd_string(obj.attach_bone)))
    if is_actor:
        clip_paths = _clip_paths_for(obj, timeline, pre_clips)
        if clip_paths:
            custom_entries.append(("string[]", "dollyClipPaths", _usd_token_array(clip_paths)))

    metadata = _format_custom_data(custom_entries, "            ")
    track = _resolve_move_track(timeline, obj.uid, move_track)
    body: list[str] = []
    ox, oy, oz = origin

    if xform_bake is not None and bake_indices:
        pos_strs: list[str] = []
        ang_series: list[tuple[float, float, float]] = []
        scale_strs: list[str] = []
        vis_tokens: list[str] = []
        any_invisible = False
        for bi in bake_indices:
            tx, ty, tz, bp, by, br, bs = xform_bake.samples[bi]
            pos_strs.append(_fmt3(tx - ox, ty - oy, tz - oz))
            ang_series.append((bp, by, br))
            scale_strs.append(_fmt3(bs, bs, bs))
            vis = bool(xform_bake.visible[bi]) if bi < len(xform_bake.visible) else True
            if not vis:
                any_invisible = True
            vis_tokens.append('"inherited"' if vis else '"invisible"')
        rot_strs = [_fmt3(r[0], r[1], r[2]) for r in _object_rotations_xyz(ang_series)]
        if any_invisible:
            body.append(
                f"            token visibility.timeSamples = "
                f"{_usd_samples_at(frame_indices, vis_tokens, '            ', sample_prefixes)}"
            )
        body.append(
            f"            double3 xformOp:translate.timeSamples = "
            f"{_usd_samples_at(frame_indices, pos_strs, '            ', sample_prefixes)}"
        )
        body.append(
            f"            float3 xformOp:rotateXYZ.timeSamples = "
            f"{_usd_samples_at(frame_indices, rot_strs, '            ', sample_prefixes)}"
        )
        body.append(
            f"            float3 xformOp:scale.timeSamples = "
            f"{_usd_samples_at(frame_indices, scale_strs, '            ', sample_prefixes)}"
        )
        body.append(
            '            uniform token[] xformOpOrder = '
            '["xformOp:translate", "xformOp:rotateXYZ", "xformOp:scale"]'
        )
    elif track is not None:
        times, keys = track
        n_keys = len(keys)
        bezier_ease = anim_timeline.bezier_ease
        seg_info = _classify_segments(keys, times)
        _fmod = math.fmod
        def_visible = bool(obj.visible)

        pos_strs: list[str] = []
        rot_strs: list[str] = []
        scale_strs: list[str] = []
        vis_tokens: list[str] = []
        any_invisible = False

        cursor = 0
        prev_rot: tuple[float, float, float] | None = None
        prev_hold = -2
        last_vals = None

        for phase in phases:
            if monotonic_phases:
                while cursor < n_keys and times[cursor] <= phase:
                    cursor += 1
                idx = cursor
            else:
                idx = bisect_right(times, phase)

            if idx == 0:
                a = b = keys[0]
                u = 0.0
                hold = 0
            elif idx >= n_keys:
                a = b = keys[n_keys - 1]
                u = 0.0
                hold = n_keys - 1
            else:
                seg = idx - 1
                a = keys[seg]
                b = keys[idx]
                kind, span, bez = seg_info[seg]
                if span == 0.0:
                    u = 1.0
                    hold = idx
                elif kind == _EASE_STEP:
                    raw = (phase - times[seg]) / span
                    if raw >= 1.0:
                        u = 1.0
                        hold = idx
                    else:
                        u = 0.0
                        hold = seg
                else:
                    raw = (phase - times[seg]) / span
                    if raw <= 0.0:
                        u = 0.0
                        hold = seg
                    elif raw >= 1.0:
                        u = 1.0
                        hold = idx
                    elif kind == _EASE_LINEAR:
                        u = raw
                        hold = -1
                    elif kind == _EASE_SMOOTH:
                        u = raw * raw * (3.0 - 2.0 * raw)
                        hold = -1
                    else:
                        u = bezier_ease(bez, raw)
                        hold = seg if u == 0.0 else (idx if u == 1.0 else -1)

            if hold >= 0 and hold == prev_hold and last_vals is not None:
                p_s, r_s, s_s, v_tok, v_inv = last_vals
                pos_strs.append(p_s)
                rot_strs.append(r_s)
                scale_strs.append(s_s)
                vis_tokens.append(v_tok)
                if v_inv:
                    any_invisible = True
                continue

            ap, bp = a["position"], b["position"]
            aa, ba = a["angles"], b["angles"]
            px = ap[0] + (bp[0] - ap[0]) * u
            py = ap[1] + (bp[1] - ap[1]) * u
            pz = ap[2] + (bp[2] - ap[2]) * u
            dp = ba[0] - aa[0]
            if dp > 180.0 or dp < -180.0:
                dp = _fmod(dp, 360.0)
                if dp > 180.0:
                    dp -= 360.0
                elif dp < -180.0:
                    dp += 360.0
            dy = ba[1] - aa[1]
            if dy > 180.0 or dy < -180.0:
                dy = _fmod(dy, 360.0)
                if dy > 180.0:
                    dy -= 360.0
                elif dy < -180.0:
                    dy += 360.0
            dr = ba[2] - aa[2]
            if dr > 180.0 or dr < -180.0:
                dr = _fmod(dr, 360.0)
                if dr > 180.0:
                    dr -= 360.0
                elif dr < -180.0:
                    dr += 360.0
            ang_p = aa[0] + dp * u
            ang_y = aa[1] + dy * u
            ang_r = aa[2] + dr * u
            sc = a["scale"] + (b["scale"] - a["scale"]) * u

            if "visible" in a or "visible" in b:
                vis = bool((a if u < 0.5 else b).get("visible", True))
            else:
                vis = def_visible

            curr_r = (float(ang_r), float(ang_p), float(ang_y))
            if prev_rot is not None:
                curr_r = (
                    prev_rot[0] + ((curr_r[0] - prev_rot[0] + 180.0) % 360.0 - 180.0),
                    prev_rot[1] + ((curr_r[1] - prev_rot[1] + 180.0) % 360.0 - 180.0),
                    prev_rot[2] + ((curr_r[2] - prev_rot[2] + 180.0) % 360.0 - 180.0),
                )
            prev_rot = curr_r

            p_s = "(%.10g, %.10g, %.10g)" % (px - ox, py - oy, pz - oz)
            r_s = "(%.10g, %.10g, %.10g)" % curr_r
            sn = "%.10g" % sc
            s_s = f"({sn}, {sn}, {sn})"
            v_inv = not vis
            v_tok = '"inherited"' if vis else '"invisible"'
            if v_inv:
                any_invisible = True

            pos_strs.append(p_s)
            rot_strs.append(r_s)
            scale_strs.append(s_s)
            vis_tokens.append(v_tok)
            prev_hold = hold
            last_vals = (p_s, r_s, s_s, v_tok, v_inv)

        if any_invisible:
            body.append(
                f"            token visibility.timeSamples = "
                f"{_usd_samples_at(frame_indices, vis_tokens, '            ', sample_prefixes)}"
            )

        body.append(
            f"            double3 xformOp:translate.timeSamples = "
            f"{_usd_samples_at(frame_indices, pos_strs, '            ', sample_prefixes)}"
        )
        body.append(
            f"            float3 xformOp:rotateXYZ.timeSamples = "
            f"{_usd_samples_at(frame_indices, rot_strs, '            ', sample_prefixes)}"
        )
        body.append(
            f"            float3 xformOp:scale.timeSamples = "
            f"{_usd_samples_at(frame_indices, scale_strs, '            ', sample_prefixes)}"
        )
        body.append(
            '            uniform token[] xformOpOrder = '
            '["xformOp:translate", "xformOp:rotateXYZ", "xformOp:scale"]'
        )
    else:
        if not obj.visible:
            body.append('            token visibility = "invisible"')
        rot = _object_rotations_xyz([tuple(obj.angles)])[0]
        s = float(obj.scale)
        body.append(f"            double3 xformOp:translate = {_fmt3(obj.position[0] - ox, obj.position[1] - oy, obj.position[2] - oz)}")
        body.append(f"            float3 xformOp:rotateXYZ = {_fmt3(rot[0], rot[1], rot[2])}")
        body.append(f"            float3 xformOp:scale = {_fmt3(s, s, s)}")
        body.append(
            '            uniform token[] xformOpOrder = '
            '["xformOp:translate", "xformOp:rotateXYZ", "xformOp:scale"]'
        )

    skel_section = ""
    if is_actor:
        if actor_bake is not None and bake_indices:
            skel_section = _build_baked_skel_block(
                actor_bake, prim_name, frame_indices, bake_indices,
                skel_prefixes=skel_prefixes,
            )
        else:
            skel_section = _build_skel_block(
                obj, prim_name, timeline, frame_indices, phases,
                pose_track=pose_track, monotonic_phases=monotonic_phases,
                skel_prefixes=skel_prefixes,
            )

    body_text = "\n".join(body)
    return f"""        def Xform "{prim_name}" (
{metadata}
        )
        {{
{body_text}{skel_section}
        }}"""


def _prim_base_name(obj: PlacedObject, default_prefix: str) -> str:
    if obj.name:
        return obj.name
    if obj.is_character:
        hero = _extract_hero_id(obj.model)
        if hero:
            return f"Hero_{hero}_{obj.uid}" if obj.uid else f"Hero_{hero}"
    if obj.model:
        stem = Path(_normalize_vpk_path(obj.model)).stem
        if stem:
            return f"{stem}_{obj.uid}" if obj.uid else stem
    return f"{default_prefix}_{obj.uid}" if obj.uid else default_prefix


def build_stage_usd(
    project: Project,
    fps: float,
    *,
    camera_data: str | Path | None = None,
    width: int | None = None,
    height: int | None = None,
    speed: float = 1.0,
    video_frames: int | None = None,
    pov: bool = False,
    take: Take | None = None,
    map_name: str | None = None,
    game_path: str | Path | None = None,
    scene_bake: Any = None,
) -> tuple[str, list[str]]:
    if not math.isfinite(fps) or fps <= 0:
        raise ValueError(f"Invalid fps ({fps})")
    if not math.isfinite(speed) or speed <= 0:
        raise ValueError(f"Invalid export speed ({speed})")
    if video_frames is not None and video_frames < 1:
        raise ValueError(f"Invalid frame count ({video_frames})")

    project.validate()
    warnings: list[str] = []

    has_camera = (
        take is not None
        or camera_data is not None
        or bool(project.keyframes)
        or bool(project.camera_cuts)
    )
    resolved_take: Take | None = None
    if has_camera:
        resolved_take = (
            take if take is not None
            else load_take(project, fps, camera_data, speed, video_frames, pov)
        )
        warnings.extend(resolved_take.warnings)
        frame_indices = [f.frame for f in resolved_take.frames]
        phases = [f.phase for f in resolved_take.frames]
        origin = resolved_take.frames[0].position
        end_time_code = max(0, resolved_take.video_frames - 1)
        camera_source = resolved_take.source
    else:
        anim_end = anim_timeline.content_end(project.anim_timeline) if project.anim_timeline else 0.0
        duration = anim_end / speed if anim_end > 0.0 else 0.0
        count = int(math.floor(duration * fps + 1e-9)) + 1
        if video_frames is not None:
            count = min(count, video_frames)
        frame_indices = list(range(count))
        phases = [(idx / fps) * speed for idx in frame_indices]
        origin = (0.0, 0.0, 0.0)
        end_time_code = max(0, (video_frames or count) - 1)
        camera_source = "none"
        warnings.append("No camera keyframes; exported Stage without a camera prim.")

    default_width, default_height = comp_size(project.standard_aspect)
    resolved_width = width or (resolved_take.size[0] if resolved_take and resolved_take.size else default_width)
    resolved_height = height or (resolved_take.size[1] if resolved_take and resolved_take.size else default_height)

    sections: list[str] = []
    if resolved_take is not None:
        cam_block, dof_warnings = _build_camera_and_keys(
            project, resolved_take, resolved_width, resolved_height, origin
        )
        warnings.extend(dof_warnings)
        sections.append(cam_block)

    timeline = project.anim_timeline or {}
    # Pre-group timeline keys once in O(K) so per-object/per-frame sweeps are O(F + K).
    moves_by_uid = anim_timeline.group_keys_by_uid(timeline.get("moves", ())) if timeline else {}
    poses_by_uid = anim_timeline.group_keys_by_uid(timeline.get("poses", ())) if timeline else {}
    clips_by_uid: dict[int, list[str]] = {}
    if timeline:
        for clip in timeline.get("clips", ()):
            cid = clip.get("uid")
            cpath = clip.get("path")
            if cid and cpath:
                norm = _normalize_vpk_path(cpath)
                if norm:
                    clips_by_uid.setdefault(cid, []).append(norm)
    monotonic_phases = all(phases[i] <= phases[i + 1] for i in range(len(phases) - 1))

    lights = [obj for obj in project.objects if obj.is_light]
    actors = [obj for obj in project.objects if obj.is_character]
    props = [obj for obj in project.objects if not obj.is_light and not obj.is_character]
    prim_prefixes = [f"                {frame}: " for frame in frame_indices] if frame_indices else None
    skel_prefixes = [f"                        {frame}: " for frame in frame_indices] if (frame_indices and actors) else None

    resolved_bake = scene_bake
    if resolved_bake is None and game_path is not None and project.objects:
        b_start = min(phases) if phases else 0.0
        b_end = max(phases) if phases else b_start
        resolved_bake = scene_bake_mod.bake_project(
            project,
            game_path=game_path,
            fps=float(fps),
            start_s=float(b_start),
            end_s=float(b_end),
        )
    bake_indices = _bake_frame_indices(phases, resolved_bake) if resolved_bake is not None else []
    baked_actors = getattr(resolved_bake, "actors", {}) or {} if resolved_bake is not None else {}
    baked_xforms = getattr(resolved_bake, "xforms", {}) or {} if resolved_bake is not None else {}

    if lights:
        used_lights: set[str] = set()
        light_blocks = [
            _build_light_prim(
                obj,
                _usd_ident(_prim_base_name(obj, f"Light_{obj.light_type}"), "Light", used_lights),
                origin, timeline, frame_indices, phases, map_name,
                move_track=moves_by_uid.get(obj.uid) if obj.uid else None,
                monotonic_phases=monotonic_phases,
                sample_prefixes=prim_prefixes,
                xform_bake=baked_xforms.get(obj.uid) if obj.uid else None,
                bake_indices=bake_indices,
            )
            for obj in lights
        ]
        sections.append('    def Xform "Lights"\n    {\n' + "\n\n".join(light_blocks) + "\n    }")

    if props:
        used_props: set[str] = set()
        prop_blocks = [
            _build_xform_prim(
                obj,
                _usd_ident(_prim_base_name(obj, obj.library_id), "Prop", used_props),
                origin, timeline, frame_indices, phases, map_name,
                is_actor=False,
                move_track=moves_by_uid.get(obj.uid) if obj.uid else None,
                monotonic_phases=monotonic_phases,
                sample_prefixes=prim_prefixes,
                xform_bake=baked_xforms.get(obj.uid) if obj.uid else None,
                bake_indices=bake_indices,
            )
            for obj in props
        ]
        sections.append('    def Xform "Props"\n    {\n' + "\n\n".join(prop_blocks) + "\n    }")

    if actors:
        used_actors: set[str] = set()
        actor_blocks = [
            _build_xform_prim(
                obj,
                _usd_ident(_prim_base_name(obj, "Actor"), "Actor", used_actors),
                origin, timeline, frame_indices, phases, map_name,
                is_actor=True,
                move_track=moves_by_uid.get(obj.uid) if obj.uid else None,
                pose_track=poses_by_uid.get(obj.uid) if obj.uid else None,
                pre_clips=clips_by_uid.get(obj.uid, []) if obj.uid else [],
                monotonic_phases=monotonic_phases,
                sample_prefixes=prim_prefixes,
                skel_prefixes=skel_prefixes,
                actor_bake=baked_actors.get(obj.uid) if obj.uid else None,
                xform_bake=baked_xforms.get(obj.uid) if obj.uid else None,
                bake_indices=bake_indices,
            )
            for obj in actors
        ]
        sections.append('    def Xform "Actors"\n    {\n' + "\n\n".join(actor_blocks) + "\n    }")

    layer_meta_lines = [
        f"        string exporter = {usd_string(STAGE_USD_EXPORTER)}",
        f"        int schemaVersion = {STAGE_USD_SCHEMA_VERSION}",
        f"        string shot = {usd_string(project.name)}",
        f"        string cameraSource = {usd_string(camera_source)}",
        '        string timing = "encoded-frame-conform"',
        '        string projectionPolicy = "stable-camera"',
        f"        double3 origin = {usd_tuple(origin)}",
    ]
    if map_name:
        layer_meta_lines.append(f"        string mapName = {usd_string(map_name)}")
    if resolved_take is not None and resolved_take.cuts:
        names = ", ".join(usd_string(f"{frame}: {name}") for frame, name in resolved_take.cuts)
        layer_meta_lines.append(f"        string[] cameraCuts = [{names}]")
    layer_meta = "\n".join(layer_meta_lines)
    body = "\n\n".join(sections)

    stage = f"""#usda 1.0
(
    defaultPrim = "Dolly"
    doc = "Deadlock Dolly Stage Scene"
    customLayerData = {{
{layer_meta}
    }}
    metersPerUnit = {number(USD_METERS_PER_UNIT)}
    upAxis = "Z"
    framesPerSecond = {number(float(fps))}
    timeCodesPerSecond = {number(float(fps))}
    startTimeCode = 0
    endTimeCode = {end_time_code}
)

def Xform "Dolly"
{{
{body}
}}
"""
    return stage, warnings


_USD_STREAM_CHUNK_CHARS = 4 * 1024 * 1024


def _atomic_write_stage(path: str | Path, text: str, *, overwrite: bool) -> None:
    destination = Path(path)
    temporary: str | None = None
    try:
        with tempfile.NamedTemporaryFile(
            dir=destination.parent,
            prefix=f".{destination.name}.",
            suffix=".tmp",
            buffering=1024 * 1024,
            delete=False,
        ) as handle:
            temporary = handle.name
            n = len(text)
            for off in range(0, n, _USD_STREAM_CHUNK_CHARS):
                handle.write(text[off:off + _USD_STREAM_CHUNK_CHARS].encode("utf-8"))
            handle.flush()
            os.fsync(handle.fileno())
        if overwrite:
            replace_retrying(temporary, destination)
        else:
            publish_new(temporary, destination)
    finally:
        if temporary is not None:
            try:
                Path(temporary).unlink(missing_ok=True)
            except OSError:
                pass


def _atomic_write_stage_chunks(path: str | Path, chunks, *, overwrite: bool) -> None:
    destination = Path(path)
    temporary: str | None = None
    try:
        with tempfile.NamedTemporaryFile(
            dir=destination.parent,
            prefix=f".{destination.name}.",
            suffix=".tmp",
            buffering=1024 * 1024,
            delete=False,
        ) as handle:
            temporary = handle.name
            for chunk in chunks:
                if not chunk:
                    continue
                n = len(chunk)
                for off in range(0, n, _USD_STREAM_CHUNK_CHARS):
                    handle.write(chunk[off:off + _USD_STREAM_CHUNK_CHARS].encode("utf-8"))
            handle.flush()
            os.fsync(handle.fileno())
        if overwrite:
            replace_retrying(temporary, destination)
        else:
            publish_new(temporary, destination)
    finally:
        if temporary is not None:
            try:
                Path(temporary).unlink(missing_ok=True)
            except OSError:
                pass


def export_stage_usd(
    project: Project,
    path: str | Path,
    fps: float,
    *,
    overwrite: bool = False,
    **options,
) -> list[str]:
    stage, warnings = build_stage_usd(project, fps, **options)
    _atomic_write_stage(path, stage, overwrite=overwrite)
    return warnings
