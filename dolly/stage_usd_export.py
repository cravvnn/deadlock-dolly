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

import math
import os
import re
import tempfile
from pathlib import Path

from . import anim_timeline, camera_export, object_library, rig_pose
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

# Canonical Z-up humanoid bone topology (inches) corresponding to Dolly's
# rig_pose controls and attach points: (joint_path, parent_index, rest_local).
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


def _usd_ident(raw: str, fallback: str, used: set[str]) -> str:
    """Sanitize a label into a unique valid USD prim identifier."""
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
    """Derive a hero/NPC identifier from a stock VPK character model path."""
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
    """Convert Source (pitch, yaw, roll) to continuous USD rotateXYZ (roll, pitch, yaw).

    For Z-up objects with +X forward, +Y left, +Z up, Rz(yaw) * Ry(pitch) * Rx(roll)
    maps directly to USD's ``xformOp:rotateXYZ = (roll, pitch, yaw)``.
    """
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
    """Convert Source (pitch, yaw, roll) to continuous USD -Z-emission rotateXYZ."""
    result: list[tuple[float, float, float]] = []
    prev: tuple[float, float, float] | None = None
    for pitch, yaw, roll in angles_series:
        prev = continuous(usd_rotation(pitch, yaw, roll), prev)
        result.append(prev)
    return result


def _usd_samples_at(frame_indices: list[int], values, indent: str = "        ") -> str:
    """Format a USD timeSamples dictionary for arbitrary frame indices."""
    inner = indent + "    "
    rows = "".join(f"{inner}{frame}: {value},\n" for frame, value in zip(frame_indices, values))
    return "{\n" + rows + indent + "}"


def _usd_quatf(q_xyzw: tuple[float, float, float, float]) -> tuple[float, float, float, float]:
    """Convert (x, y, z, w) quaternion to USD quatf (real, i, j, k) = (w, x, y, z)."""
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


def _clip_paths_for(obj: PlacedObject, timeline: dict) -> list[str]:
    paths: list[str] = []
    seen: set[str] = set()
    rig_clip = (obj.rig_pose or {}).get("clip")
    if isinstance(rig_clip, dict) and rig_clip.get("path"):
        norm = _normalize_vpk_path(rig_clip["path"])
        if norm and norm not in seen:
            seen.add(norm)
            paths.append(norm)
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
    """Build the ``Camera`` and ``Keys`` prims matching ``camera_export.build_usda``."""
    frames = take.frames
    vertical_aperture = USD_APERTURE * height / width
    holds = frozenset(frame for frame, _name in take.cuts)
    translations = (usd_tuple(_offset(f.position, origin)) for f in frames)
    rotations = (usd_tuple(r) for r in usd_rotations(frames))
    focals = [USD_APERTURE / 2 / math.tan(math.radians(f.fov) / 2) for f in frames]
    lenses, dof_warnings = depth_of_field(project, frames)
    dof = ""
    if lenses:
        stops = (number(focal / 10 / aperture) if aperture else "0"
                 for focal, (_focus, aperture) in zip(focals, lenses))
        dof = (
            f"        float focusDistance.timeSamples = {usd_samples(frames, (number(focus) for focus, _ in lenses), holds)}\n"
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
            double3 xformOp:translate = {usd_tuple(_offset(marker.position, origin))}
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
        float focalLength.timeSamples = {usd_samples(frames, map(number, focals), holds)}
{dof}{transform}
    }}

    def Xform "Keys"
    {{{keys}    }}"""
    return block, dof_warnings


def _build_light_prim(
    obj: PlacedObject,
    prim_name: str,
    origin: tuple[float, float, float],
    timeline: dict,
    frame_indices: list[int],
    phases: list[float],
    map_name: str | None,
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

    animated = _has_move_keys(timeline, obj.uid)
    body: list[str] = []
    size_x, size_y, _size_z = object_library.object_size(obj.library_id)

    if animated:
        samples = [anim_timeline.evaluate_move(timeline, obj.uid, phase) for phase in phases]
        positions = [s["position"] if s else obj.position for s in samples]
        angles = [tuple(s["angles"]) if s else tuple(obj.angles) for s in samples]
        scales = [float(s["scale"]) if s else float(obj.scale) for s in samples]
        intensities = [float(s.get("intensity", obj.intensity)) if s else float(obj.intensity) for s in samples]
        colors = [tuple(s.get("color", obj.color)) if s else tuple(obj.color) for s in samples]
        inner_cones = [float(s.get("inner_cone", obj.inner_cone)) if s else float(obj.inner_cone) for s in samples]
        outer_cones = [float(s.get("outer_cone", obj.outer_cone)) if s else float(obj.outer_cone) for s in samples]
        softnesses = [float(s.get("softness", obj.softness)) if s else float(obj.softness) for s in samples]
        visibilities = [bool(s.get("visible", obj.visible)) if s else bool(obj.visible) for s in samples]

        body.append(
            f"            color3f inputs:color.timeSamples = "
            f"{_usd_samples_at(frame_indices, (usd_tuple(c) for c in colors), '            ')}"
        )
        body.append(
            f"            float inputs:intensity.timeSamples = "
            f"{_usd_samples_at(frame_indices, (number(v) for v in intensities), '            ')}"
        )
        if usd_type == "SphereLight":
            radii = (_sphere_light_radius(obj.luminaire_scale, sf) for sf in softnesses)
            body.append(
                f"            float inputs:radius.timeSamples = "
                f"{_usd_samples_at(frame_indices, (number(r) for r in radii), '            ')}"
            )
            if light_type == "spot":
                cone_softs = (
                    _spot_cone_softness(ic, oc, sf)
                    for ic, oc, sf in zip(inner_cones, outer_cones, softnesses)
                )
                body.append(
                    f"            float inputs:shaping:cone:angle.timeSamples = "
                    f"{_usd_samples_at(frame_indices, (number(oc) for oc in outer_cones), '            ')}"
                )
                body.append(
                    f"            float inputs:shaping:cone:softness.timeSamples = "
                    f"{_usd_samples_at(frame_indices, (number(cs) for cs in cone_softs), '            ')}"
                )
        elif usd_type == "RectLight":
            widths = (size_x * obj.luminaire_scale * sc for sc in scales)
            heights = (size_y * obj.luminaire_scale * sc for sc in scales)
            body.append(
                f"            float inputs:width.timeSamples = "
                f"{_usd_samples_at(frame_indices, (number(w) for w in widths), '            ')}"
            )
            body.append(
                f"            float inputs:height.timeSamples = "
                f"{_usd_samples_at(frame_indices, (number(h) for h in heights), '            ')}"
            )
        elif usd_type == "DistantLight":
            ang_diams = (_distant_light_angle(sf) for sf in softnesses)
            body.append(
                f"            float inputs:angle.timeSamples = "
                f"{_usd_samples_at(frame_indices, (number(a) for a in ang_diams), '            ')}"
            )

        if any(not v for v in visibilities):
            vis_tokens = ('"inherited"' if v else '"invisible"' for v in visibilities)
            body.append(
                f"            token visibility.timeSamples = "
                f"{_usd_samples_at(frame_indices, vis_tokens, '            ')}"
            )

        rotations = _light_rotations_xyz(angles)
        body.append(
            f"            double3 xformOp:translate.timeSamples = "
            f"{_usd_samples_at(frame_indices, (usd_tuple(_offset(p, origin)) for p in positions), '            ')}"
        )
        body.append(
            f"            float3 xformOp:rotateXYZ.timeSamples = "
            f"{_usd_samples_at(frame_indices, (usd_tuple(r) for r in rotations), '            ')}"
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

        if not obj.visible:
            body.append('            token visibility = "invisible"')

        rot = _light_rotations_xyz([tuple(obj.angles)])[0]
        body.append(f"            double3 xformOp:translate = {usd_tuple(_offset(obj.position, origin))}")
        body.append(f"            float3 xformOp:rotateXYZ = {usd_tuple(rot)}")
        body.append('            uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]')

    body_text = "\n".join(body)
    return f"""        def {usd_type} "{prim_name}" (
{metadata}
        )
        {{
{body_text}
        }}"""


def _collect_bone_keys(obj: PlacedObject, timeline: dict) -> list[str]:
    keys: set[str] = set((obj.rig_pose or {}).get("bones", {}).keys())
    if timeline and obj.uid:
        for pose_key in timeline.get("poses", ()):
            if pose_key.get("uid") == obj.uid:
                keys.update((pose_key.get("pose") or {}).get("bones", {}).keys())
    return sorted(keys)


def _merge_pose(base_pose: dict, keyed_pose: dict | None) -> dict:
    """Layer an evaluated timeline pose over the actor's static rig_pose."""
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
    """Evaluate local translations and USD quatf rotations for every skeleton joint."""
    controls = pose.get("controls", {}) or {}
    bones = pose.get("bones", {}) or {}
    ik = pose.get("ik", {}) or {}
    root_pos = pose.get("root_pos", (0.0, 0.0, 0.0))
    root_rot = pose.get("root_rot", (0.0, 0.0, 0.0))
    pelvis_z = float(ik.get("pelvis_z", 0.0))

    # Angles (pitch, yaw, roll) for the 15 canonical humanoid joints.
    canonical_angles: list[tuple[float, float, float]] = [
        (float(root_rot[0]), float(root_rot[1]), float(root_rot[2])),  # 0: root
        (0.0, 0.0, 0.0),  # 1: pelvis
        (float(controls.get("spine_bend", 0.0)),
         float(controls.get("spine_twist", 0.0)),
         float(controls.get("spine_lean", 0.0))),  # 2: spine
        (0.0, 0.0, 0.0),  # 3: chest
        (float(controls.get("head_pitch", 0.0)),
         float(controls.get("head_yaw", 0.0)),
         float(controls.get("head_roll", 0.0))),  # 4: head
        (float(controls.get("arm_l_swing", 0.0)),
         0.0,
         float(controls.get("arm_l_raise", 0.0))),  # 5: arm_L
        (float(controls.get("elbow_l", 0.0)), 0.0, 0.0),  # 6: elbow_L
        (0.0, 0.0, 0.0),  # 7: hand_L
        (float(controls.get("arm_r_swing", 0.0)),
         0.0,
         -float(controls.get("arm_r_raise", 0.0))),  # 8: arm_R
        (float(controls.get("elbow_r", 0.0)), 0.0, 0.0),  # 9: elbow_R
        (0.0, 0.0, 0.0),  # 10: hand_R
        (float(controls.get("leg_l_stride", 0.0)), 0.0, 0.0),  # 11: leg_L
        (float(controls.get("knee_l", 0.0)), 0.0, 0.0),  # 12: knee_L
        (float(controls.get("leg_r_stride", 0.0)), 0.0, 0.0),  # 13: leg_R
        (float(controls.get("knee_r", 0.0)), 0.0, 0.0),  # 14: knee_R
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


def _build_skel_block(
    obj: PlacedObject,
    actor_prim_name: str,
    timeline: dict,
    frame_indices: list[int],
    phases: list[float],
) -> str:
    """Build ``SkelRoot`` / ``Skeleton`` / ``SkelAnimation`` for a Stage character."""
    bone_keys = _collect_bone_keys(obj, timeline)
    joint_specs: list[tuple[str, int, tuple[float, float, float]]] = list(_HUMANOID_JOINTS)
    for key in bone_keys:
        joint_specs.append((f"root/bone_{key}", 0, (0.0, 0.0, 0.0)))

    joint_names = [spec[0] for spec in joint_specs]
    rest_locals = [spec[2] for spec in joint_specs]

    # Accumulate bind positions in skeleton space from parent indices.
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

    animated_pose = _has_pose_keys(timeline, obj.uid)
    base_pose = obj.rig_pose or {}
    if animated_pose:
        trans_frames: list[str] = []
        rot_frames: list[str] = []
        prev_rots: list[tuple[float, float, float, float]] | None = None
        for phase in phases:
            keyed = anim_timeline.evaluate_pose(timeline, obj.uid, phase)
            merged = _merge_pose(base_pose, keyed)
            trans, rots = _pose_to_joint_trs(merged, bone_keys, rest_locals)
            if prev_rots is not None:
                continuous_rots: list[tuple[float, float, float, float]] = []
                for prev_q, curr_q in zip(prev_rots, rots):
                    if sum(a * b for a, b in zip(prev_q, curr_q)) < 0.0:
                        curr_q = tuple(-v for v in curr_q)  # type: ignore[assignment]
                    continuous_rots.append(curr_q)
                rots = continuous_rots
            prev_rots = rots
            trans_frames.append("[" + ", ".join(usd_tuple(t) for t in trans) + "]")
            rot_frames.append("[" + ", ".join(usd_tuple(q) for q in rots) + "]")

        anim_body = (
            f"                    uniform token[] joints = {_usd_token_array(joint_names)}\n"
            f"                    float3[] translations.timeSamples = "
            f"{_usd_samples_at(frame_indices, trans_frames, '                    ')}\n"
            f"                    quatf[] rotations.timeSamples = "
            f"{_usd_samples_at(frame_indices, rot_frames, '                    ')}\n"
            f"                    half3[] scales = {scales_literal}"
        )
    else:
        trans, rots = _pose_to_joint_trs(base_pose, bone_keys, rest_locals)
        trans_literal = "[" + ", ".join(usd_tuple(t) for t in trans) + "]"
        rots_literal = "[" + ", ".join(usd_tuple(q) for q in rots) + "]"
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
        clip_paths = _clip_paths_for(obj, timeline)
        if clip_paths:
            custom_entries.append(("string[]", "dollyClipPaths", _usd_token_array(clip_paths)))

    metadata = _format_custom_data(custom_entries, "            ")
    animated = _has_move_keys(timeline, obj.uid)
    body: list[str] = []

    if animated:
        samples = [anim_timeline.evaluate_move(timeline, obj.uid, phase) for phase in phases]
        positions = [s["position"] if s else obj.position for s in samples]
        angles = [tuple(s["angles"]) if s else tuple(obj.angles) for s in samples]
        scales = [float(s["scale"]) if s else float(obj.scale) for s in samples]
        visibilities = [bool(s.get("visible", obj.visible)) if s else bool(obj.visible) for s in samples]

        if any(not v for v in visibilities):
            vis_tokens = ('"inherited"' if v else '"invisible"' for v in visibilities)
            body.append(
                f"            token visibility.timeSamples = "
                f"{_usd_samples_at(frame_indices, vis_tokens, '            ')}"
            )

        rotations = _object_rotations_xyz(angles)
        body.append(
            f"            double3 xformOp:translate.timeSamples = "
            f"{_usd_samples_at(frame_indices, (usd_tuple(_offset(p, origin)) for p in positions), '            ')}"
        )
        body.append(
            f"            float3 xformOp:rotateXYZ.timeSamples = "
            f"{_usd_samples_at(frame_indices, (usd_tuple(r) for r in rotations), '            ')}"
        )
        body.append(
            f"            float3 xformOp:scale.timeSamples = "
            f"{_usd_samples_at(frame_indices, (usd_tuple((s, s, s)) for s in scales), '            ')}"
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
        body.append(f"            double3 xformOp:translate = {usd_tuple(_offset(obj.position, origin))}")
        body.append(f"            float3 xformOp:rotateXYZ = {usd_tuple(rot)}")
        body.append(f"            float3 xformOp:scale = {usd_tuple((s, s, s))}")
        body.append(
            '            uniform token[] xformOpOrder = '
            '["xformOp:translate", "xformOp:rotateXYZ", "xformOp:scale"]'
        )

    skel_section = ""
    if is_actor:
        skel_section = _build_skel_block(obj, prim_name, timeline, frame_indices, phases)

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
) -> tuple[str, list[str]]:
    """Build a complete Z-up ASCII ``.usda`` Stage scene and return ``(stage_text, warnings)``."""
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
    lights = [obj for obj in project.objects if obj.is_light]
    actors = [obj for obj in project.objects if obj.is_character]
    props = [obj for obj in project.objects if not obj.is_light and not obj.is_character]

    if lights:
        used_lights: set[str] = set()
        light_blocks = [
            _build_light_prim(
                obj,
                _usd_ident(_prim_base_name(obj, f"Light_{obj.light_type}"), "Light", used_lights),
                origin, timeline, frame_indices, phases, map_name,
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


def _atomic_write_stage(path: str | Path, text: str, *, overwrite: bool) -> None:
    destination = Path(path)
    temporary: str | None = None
    try:
        with tempfile.NamedTemporaryFile(
            dir=destination.parent,
            prefix=f".{destination.name}.",
            suffix=".tmp",
            delete=False,
        ) as handle:
            temporary = handle.name
            handle.write(text.encode("utf-8"))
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
    """Write a complete Stage scene to ``path`` as ASCII ``.usda`` atomically."""
    stage, warnings = build_stage_usd(project, fps, **options)
    _atomic_write_stage(path, stage, overwrite=overwrite)
    return warnings
