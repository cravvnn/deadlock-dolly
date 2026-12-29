"""Pure project edits for placed objects, driven by the Object Picker UI.

The Object Picker is its own feature: the desktop toggle only decides whether the
mode is open; the in-game right-side window and scene canvas send placement,
selection and deletion as editor events. This module turns those events into
validated project mutations. It is a leaf: no engine access, no Tk, no wire.

The placed list lives on the project (``Project.objects``) so it persists with
the shot. Every edit deep-copies the list so a rejected edit never mutates the
live project.
"""
from __future__ import annotations

from copy import copy as shallow_copy, deepcopy
import math
import re

from .fog_volumes import (FOG_DEFAULT_COLOR, FOG_DEFAULT_DENSITY,
                          FOG_DEFAULT_EDGE_FALLOFF, FOG_DEFAULT_EXTENTS,
                          FOG_DEFAULT_HEIGHT_FALLOFF, FOG_DEFAULT_SHAPE,
                          FOG_SHAPE_LIGHT_TYPES, FOG_SHAPES)
from .object_library import (CUSTOM_MESH_ID, FOG_VOLUME_ID, LIGHT_TYPE_IDS,
                             MAX_FOG_VOLUMES, MAX_OBJECTS, MAX_PLUMES,
                             OBJECT_IDS, OBJECT_LABELS, PLUME_ID,
                             STOCK_PROP_ID, TEXT3D_ID, is_custom_mesh_id,
                             is_fog_volume_id, is_light_id, is_plume_id,
                             light_library_id, light_type_for)
from .object_model import (DEFAULT_COLOR, DEFAULT_INNER_CONE, DEFAULT_INTENSITY,
                           DEFAULT_OUTER_CONE, DEFAULT_RADIUS, NAME_MAX,
                           PLUME_DEFAULT_COLOR, PLUME_DEFAULT_CONE, PLUME_DEFAULT_DENSITY,
                           PLUME_DEFAULT_RADIUS, PLUME_DEFAULT_SOFTNESS,
                           POSITION_LIMIT, PlacedObject, assign_uids)

DISTANCE_MIN = 10.0
DISTANCE_MAX = 20000.0
DISTANCE_DEFAULT = 600.0

DUPLICATE_OFFSET = 24.0
FOCUS_DISTANCE = 210.0
FOCUS_DISTANCE_MIN = 180.0
FOCUS_DISTANCE_MAX = 240.0
FOCUS_SIDE_DEGREES = 25.0
FOCUS_HEIGHT = 64.0
FOCUS_LOOK_HEIGHT = 32.0


def objects(project) -> list:
    return list(getattr(project, "objects", None) or [])


def _rig_rows(obj) -> int:
    """DLYRIG01 rows one object costs: its pose plus its attach row."""
    from . import rig_pose
    return rig_pose.row_count(obj.rig_pose) + (1 if getattr(obj, "attach_uid", 0) else 0)


def plume_count(project) -> int:
    return sum(1 for obj in objects(project) if obj.is_plume)


def _check_plume_room(items, adding: int = 1) -> None:
    if sum(1 for obj in items if obj.is_plume) + adding > MAX_PLUMES:
        raise ValueError(f"A shot holds at most {MAX_PLUMES} volumetric plumes; "
                         "delete one before adding another")


def fog_volume_count(project) -> int:
    return sum(1 for obj in objects(project) if obj.is_fog_volume)


def _check_fog_volume_room(items, adding: int = 1) -> None:
    if sum(1 for obj in items if obj.is_fog_volume) + adding > MAX_FOG_VOLUMES:
        raise ValueError(f"A shot holds at most {MAX_FOG_VOLUMES} localized fog volumes; "
                         "delete one before adding another")


_UID_LANE: tuple[int, int] | None = None


def set_uid_lane(lane: int | None, modulus: int = 64) -> None:
    global _UID_LANE
    if lane is None:
        _UID_LANE = None
        return
    if isinstance(modulus, bool) or not isinstance(modulus, int) or not 2 <= modulus <= 4096:
        raise ValueError("uid lane modulus must be 2..4096")
    _UID_LANE = (int(lane) % modulus, modulus)


def _next_uid(items) -> int:
    highest = max((getattr(item, "uid", 0) for item in items), default=0)
    uid = max(1, highest + 1)
    if _UID_LANE is not None:
        lane, modulus = _UID_LANE
        uid += (lane - uid) % modulus
    return min(0xFFFFFFFF, uid)


def _cow_assign_uids(existing: list) -> None:
    """Assign missing/duplicate UIDs without mutating shared source objects."""
    from .shot_history import clone_placed_object
    seen = set()
    needs_assign = False
    for obj in existing:
        uid = getattr(obj, "uid", 0)
        if not uid or uid in seen:
            needs_assign = True
            break
        seen.add(uid)
    if not needs_assign:
        return
    seen.clear()
    for i, obj in enumerate(existing):
        uid = getattr(obj, "uid", 0)
        if not uid or uid in seen:
            existing[i] = clone_placed_object(obj)
        seen.add(uid)
    assign_uids(existing)


def _cow_project(project):
    if _is_real_project(project):
        copied = shallow_copy(project)
        copied.objects = list(project.objects)
        return copied
    return deepcopy(project)


def _cow_project_for_index(project, index: int):
    from .shot_history import clone_placed_object
    if _is_real_project(project):
        copied = shallow_copy(project)
        objs = list(project.objects)
        objs[index] = clone_placed_object(objs[index])
        copied.objects = objs
        return copied
    return deepcopy(project)


def _validate_single_object(candidate, index: int) -> None:
    item = candidate.objects[index]
    if isinstance(item, PlacedObject) and _is_real_project(candidate):
        item.validate(f"Placed objects entry {index}")
    else:
        candidate.validate()


def place(project, library_id, position, *, angles=None, scale=1.0, model="", name="",
          light_type=None):
    if library_id not in OBJECT_IDS:
        raise ValueError("Choose an object from the library")
    current = objects(project)
    if len(current) >= MAX_OBJECTS:
        raise ValueError(f"Place at most {MAX_OBJECTS} objects in a shot")
    if not isinstance(position, (list, tuple)) or len(position) != 3:
        raise ValueError("Placement needs a world position")
    plume = is_plume_id(library_id)
    fog_vol = is_fog_volume_id(library_id)
    custom_mesh = is_custom_mesh_id(library_id)
    if plume:
        _check_plume_room(current)
    if fog_vol:
        _check_fog_volume_room(current)
    candidate = _cow_project(project)
    existing = list(getattr(candidate, "objects", None) or [])
    _cow_assign_uids(existing)
    light = is_light_id(library_id)
    item = PlacedObject(library_id=library_id,
                        model="" if light or plume or fog_vol or custom_mesh else str(model),
                        position=[float(v) for v in position],
                        angles=[float(v) for v in (angles or (0.0, 0.0, 0.0))],
                        scale=float(scale),
                        kind=("light" if light else "plume" if plume
                              else "fog_volume" if fog_vol
                              else "custom_mesh" if custom_mesh else "prop"),
                        name=str(name), uid=_next_uid(existing),
                        light_type=str(light_type or (FOG_SHAPE_LIGHT_TYPES[FOG_DEFAULT_SHAPE]
                                                      if fog_vol else light_type_for(library_id))))
    if custom_mesh:
        item.color = [1.0, 1.0, 1.0]
        item.cast_shadows = False
    if plume:
        item.color = list(PLUME_DEFAULT_COLOR)
        item.intensity = PLUME_DEFAULT_DENSITY
        item.radius = PLUME_DEFAULT_RADIUS
        item.inner_cone = 0.0
        item.outer_cone = PLUME_DEFAULT_CONE
        item.softness = PLUME_DEFAULT_SOFTNESS
        item.cast_shadows = False
    elif fog_vol:
        hx, hy, hz = FOG_DEFAULT_EXTENTS
        item.color = list(FOG_DEFAULT_COLOR)
        item.intensity = FOG_DEFAULT_DENSITY
        item.radius = hx
        item.inner_cone = hy / hx
        item.outer_cone = hz / hx
        item.softness = FOG_DEFAULT_EDGE_FALLOFF
        item.fog_height_falloff = FOG_DEFAULT_HEIGHT_FALLOFF
        item.cast_shadows = False
    existing.append(item)
    candidate.objects = existing
    _validate_single_object(candidate, len(existing) - 1)
    return candidate


def place_stock_prop(project, model, position, *, name="", angles=None, scale=1.0):
    """Place one stock VPK model; its path is the wire row's model field.

    A character with a bundled idle preset starts in its natural Idle pose
    (weapons and props in its hands); the Bind pose stays one click away.
    Characters start included in the Players matte.
    """
    from . import rig_pose
    if not isinstance(model, str) or not model.casefold().endswith(".vmdl_c"):
        raise ValueError("Choose a stock model from the catalog")
    candidate = place(project, STOCK_PROP_ID, position, angles=angles, scale=scale,
                      model=model, name=name or _model_label(model))
    item = candidate.objects[-1]
    if item.is_character:
        item.include_in_players = True
        pose = rig_pose.default_pose(model)
        others = sum(_rig_rows(obj) for obj in candidate.objects[:-1])
        if pose and others + rig_pose.row_count(pose) <= rig_pose.MAX_WIRE_ROWS:
            item.rig_pose = pose
            _validate_single_object(candidate, len(candidate.objects) - 1)
    return candidate


def place_light(project, light_type, position, *, name="", angles=None, scale=1.0,
                color=None, intensity=None, radius=None, inner_cone=None, outer_cone=None,
                softness=None):
    if light_type not in LIGHT_TYPE_IDS:
        raise ValueError("Choose a light type from the library")
    candidate = place(project, light_library_id(light_type), position, angles=angles,
                      scale=scale, name=name or OBJECT_LABELS[light_library_id(light_type)],
                      light_type=light_type)
    item = candidate.objects[-1]
    if color is not None:
        item.color = [float(v) for v in color]
    if intensity is not None:
        item.intensity = float(intensity)
    if radius is not None:
        item.radius = float(radius)
    if inner_cone is not None:
        item.inner_cone = float(inner_cone)
    if outer_cone is not None:
        item.outer_cone = float(outer_cone)
    if softness is not None:
        item.softness = float(softness)
    _validate_single_object(candidate, len(candidate.objects) - 1)
    return candidate


PLUME_PRESETS = {
    "smoke": {"color": [0.42, 0.42, 0.44], "intensity": 1.6, "jet": 420.0, "cone": 45.0},
    "steam": {"color": [0.92, 0.94, 0.97], "intensity": 1.0, "jet": 900.0, "cone": 28.0},
    "mist": {"color": [0.76, 0.80, 0.86], "intensity": 0.55, "jet": 120.0, "cone": 89.5},
    "ember": {"color": [1.0, 0.52, 0.22], "intensity": 1.2, "jet": 650.0, "cone": 35.0},
}
PLUME_PRESET_IDS = tuple(PLUME_PRESETS)


def place_plume(project, position, *, name="", angles=None):
    taken = {obj.name for obj in objects(project) if obj.name}
    label = name or _unique_light_name(OBJECT_LABELS[PLUME_ID], taken)
    return place(project, PLUME_ID, position,
                 angles=angles if angles is not None else (-90.0, 0.0, 0.0), name=label)


def place_fog_volume(project, position, *, shape=FOG_DEFAULT_SHAPE,
                     half_extents=FOG_DEFAULT_EXTENTS, density=FOG_DEFAULT_DENSITY,
                     color=FOG_DEFAULT_COLOR, edge_falloff=FOG_DEFAULT_EDGE_FALLOFF,
                     height_falloff=FOG_DEFAULT_HEIGHT_FALLOFF, name="", angles=None,
                     scale=1.0):
    if shape not in FOG_SHAPES:
        raise ValueError("Fog volume shape must be box or sphere")
    taken = {obj.name for obj in objects(project) if obj.name}
    label = name or _unique_light_name(OBJECT_LABELS[FOG_VOLUME_ID], taken)
    candidate = place(project, FOG_VOLUME_ID, position, angles=angles, scale=scale,
                      name=label, light_type=FOG_SHAPE_LIGHT_TYPES[shape])
    item = candidate.objects[-1]
    hx, hy, hz = (float(v) for v in half_extents)
    item.radius = hx
    item.inner_cone = hy / hx
    item.outer_cone = hz / hx
    item.intensity = float(density)
    item.color = [float(v) for v in color]
    item.softness = float(edge_falloff)
    item.fog_height_falloff = float(height_falloff)
    _validate_single_object(candidate, len(candidate.objects) - 1)
    return candidate


def place_custom_mesh(project, mesh_path: str, position, *, name: str = "",
                      angles=None, scale: float = 1.0, shader: str = "lit_npr",
                      unlit: bool = False):
    from pathlib import Path
    if not isinstance(mesh_path, str) or not mesh_path.strip():
        raise ValueError("Choose a .glb or .obj mesh file")
    label = name or Path(mesh_path).stem or "Custom Mesh"
    candidate = place(project, CUSTOM_MESH_ID, position, angles=angles,
                      scale=scale, name=label[:NAME_MAX])
    item = candidate.objects[-1]
    item.mesh_path = mesh_path.strip()
    item.mesh_shader = str(shader or "lit_npr")
    item.mesh_unlit = bool(unlit)
    _validate_single_object(candidate, len(candidate.objects) - 1)
    return candidate


def place_text3d(project, text: str = "DOLLY", position=(0.0, 0.0, 0.0), *,
                 font: str = "Segoe UI", size: float = 24.0, extrude: float = 4.0,
                 bevel: float = 0.5, name: str = "", angles=None, scale: float = 1.0,
                 shader: str = "lit_npr", unlit: bool = False):
    clean_text = str(text if text is not None else "DOLLY")
    taken = {obj.name for obj in objects(project) if obj.name}
    base_name = name or (clean_text.strip()[:32] if clean_text.strip() else "3D Text")
    label = _unique_light_name(base_name, taken) if base_name in taken else base_name
    candidate = place(project, TEXT3D_ID, position, angles=angles,
                      scale=scale, name=label[:NAME_MAX])
    item = candidate.objects[-1]
    item.text3d_content = clean_text
    item.text3d_font = str(font or "Segoe UI")
    item.text3d_size = float(size)
    item.text3d_extrude = float(extrude)
    item.text3d_bevel = float(bevel)
    item.mesh_shader = str(shader or "lit_npr")
    item.mesh_unlit = bool(unlit)
    _validate_single_object(candidate, len(candidate.objects) - 1)
    return candidate


def plume_preset_changes(preset: str) -> dict:
    from .object_model import PLUME_JET_MAX
    if preset not in PLUME_PRESETS:
        raise ValueError("Choose a plume preset")
    values = PLUME_PRESETS[preset]
    return {"color": list(values["color"]), "intensity": values["intensity"],
            "softness": round(values["jet"] / PLUME_JET_MAX, 4) + 0.0,
            "inner_cone": 0.0, "outer_cone": values["cone"]}


def fog_preset_changes(preset: str) -> dict:
    from .fog_volumes import FOG_SHAPE_LIGHT_TYPES, FOG_VOLUME_PRESETS
    if preset not in FOG_VOLUME_PRESETS:
        raise ValueError("Choose a fog volume preset")
    values = FOG_VOLUME_PRESETS[preset]
    hx, hy, hz = (float(v) for v in values["half_extents"])
    return {
        "light_type": FOG_SHAPE_LIGHT_TYPES[values["shape"]],
        "color": list(values["color"]),
        "intensity": float(values["density"]),
        "radius": hx,
        "inner_cone": round(hy / hx, 4) + 0.0,
        "outer_cone": round(hz / hx, 4) + 0.0,
        "softness": float(values["edge_falloff"]),
        "fog_height_falloff": float(values["height_falloff"]),
    }


def _model_label(model: str) -> str:
    from .vpk_models import library_display_name
    return library_display_name(model)


def _prune_cinema(project):
    from . import cinema
    current = getattr(project, "cinema", None)
    if isinstance(current, cinema.CinemaSettings):
        project.cinema = cinema.prune(current, project.objects)


def _prune_look_targets(project):
    from . import rig_pose
    from .shot_history import clone_placed_object
    current = list(getattr(project, "objects", None) or [])
    uids = {obj.uid for obj in current if obj.uid}
    changed = False
    for idx, obj in enumerate(current):
        target = rig_pose.look_target_uid(obj.rig_pose)
        if target and (target not in uids or target == obj.uid):
            cloned = clone_placed_object(obj)
            cloned.rig_pose = rig_pose.with_look_target(cloned.rig_pose, None)
            current[idx] = cloned
            changed = True
    if changed:
        project.objects = current


def _prune_ik_space_targets(project):
    from . import rig_pose
    from .shot_history import clone_placed_object
    current = list(getattr(project, "objects", None) or [])
    uids = {obj.uid for obj in current if obj.uid}
    any_changed = False
    for idx, obj in enumerate(current):
        if not isinstance(obj.rig_pose, dict) or not obj.rig_pose.get("ik"):
            continue
        ik = rig_pose.ik_of(obj.rig_pose)
        next_pose = obj.rig_pose
        changed = False
        for limb_name, limb in ik.items():
            if not isinstance(limb, dict):
                continue
            if limb.get("target_space") == "object":
                tuid = int(limb.get("target_space_uid", 0) or 0)
                if tuid not in uids or tuid == obj.uid:
                    next_pose = rig_pose.with_ik_space(next_pose, limb_name, for_pole=False, space="model")
                    changed = True
            if limb.get("pole_space") == "object":
                puid = int(limb.get("pole_space_uid", 0) or 0)
                if puid not in uids or puid == obj.uid:
                    next_pose = rig_pose.with_ik_space(next_pose, limb_name, for_pole=True, space="model")
                    changed = True
        if changed:
            cloned = clone_placed_object(obj)
            cloned.rig_pose = next_pose
            current[idx] = cloned
            any_changed = True
    if any_changed:
        project.objects = current


def _prune_light_mounts(project):
    from .shot_history import clone_placed_object
    current = list(getattr(project, "objects", None) or [])
    uids = {obj.uid for obj in current if obj.uid}
    any_changed = False
    for idx, obj in enumerate(current):
        if not obj.is_light:
            continue
        clear_mount = (obj.mount_target_uid and (obj.mount_target_uid & 0x80000000) == 0
                       and (obj.mount_target_uid not in uids or obj.mount_target_uid == obj.uid))
        clear_lock = (obj.lock_target_uid and (obj.lock_target_uid & 0x80000000) == 0
                      and (obj.lock_target_uid not in uids or obj.lock_target_uid == obj.uid))
        clear_iso = (obj.isolation_target_uid and (obj.isolation_target_uid & 0x80000000) == 0
                     and (obj.isolation_target_uid not in uids or obj.isolation_target_uid == obj.uid))
        if clear_mount or clear_lock or clear_iso:
            cloned = clone_placed_object(obj)
            if clear_mount:
                cloned.mount_target_uid = 0
                if cloned.mount_mode in ("mounted", "chase", "drone", "orbit"):
                    cloned.mount_mode = "world"
            if clear_lock:
                cloned.lock_target_uid = 0
                if cloned.lock_on_mode == "target":
                    cloned.lock_on_mode = "off"
            if clear_iso:
                cloned.isolation_target_uid = 0
                if cloned.isolation_mode == "specific_hero":
                    cloned.isolation_mode = "off"
            current[idx] = cloned
            any_changed = True
    if any_changed:
        project.objects = current


def _prune_anim_timeline(project):
    from . import anim_timeline
    current = getattr(project, "anim_timeline", None)
    if isinstance(current, dict) and current:
        project.anim_timeline = anim_timeline.prune(current, project.objects)


def _clear_stale_moves(project, uid):
    from . import anim_timeline
    current = getattr(project, "anim_timeline", None)
    if uid and isinstance(current, dict) and current:
        project.anim_timeline = anim_timeline.clear_moves(current, uid)


def remove(project, index):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    gone = current[index].uid
    gone_uids = {gone} if gone else set()
    if gone_uids:
        changed = True
        while changed:
            changed = False
            for obj in current:
                if obj.uid and obj.attach_uid in gone_uids and obj.uid not in gone_uids:
                    gone_uids.add(obj.uid)
                    changed = True
    candidate = deepcopy(project)
    candidate.objects = [obj for i, obj in enumerate(candidate.objects)
                         if i != index and not (obj.attach_uid and obj.attach_uid in gone_uids)]
    _prune_look_targets(candidate)
    _prune_ik_space_targets(candidate)
    _prune_light_mounts(candidate)
    _prune_cinema(candidate)
    _prune_anim_timeline(candidate)
    candidate.validate()
    return candidate


def attached_props(project, index) -> list[int]:
    current = objects(project)
    if not 0 <= index < len(current) or not current[index].uid:
        return []
    uid = current[index].uid
    return [i for i, obj in enumerate(current) if obj.attach_uid == uid]


def hero_prop_index(project, index, identity) -> int:
    from . import hero_props
    current = objects(project)
    for i in attached_props(project, index):
        if hero_props.is_prop_model(identity, current[i].model):
            return i
    return -1


def toggle_hero_prop(project, index, identity):
    """Spawn hero prop ``identity`` (any ``HERO_PROPS`` entry, not only the
    character's own signature props) onto the character at ``index`` (its
    attach point, its curated offset), or remove it when the character
    already holds it. Returns ``(project, added)``."""
    from . import hero_props
    from . import rig_pose
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    character = current[index]
    if not character.is_character:
        raise ValueError("Only a placed character can hold a hero prop")
    if not hero_props.can_hold(character.model, identity):
        raise ValueError("Choose one of the hero props")
    held = hero_prop_index(project, index, identity)
    if held >= 0:
        return remove(project, held), False
    if len(current) >= MAX_OBJECTS:
        raise ValueError(f"Place at most {MAX_OBJECTS} objects in a shot")
    if sum(_rig_rows(obj) for obj in current) + 1 > rig_pose.MAX_WIRE_ROWS:
        raise ValueError("The scene holds too many posed bones; reset a pose first")
    prop = hero_props.HERO_PROPS[identity]
    candidate = deepcopy(project)
    existing = list(getattr(candidate, "objects", None) or [])
    assign_uids(existing)
    label = character.name or _model_label(character.model)
    item = PlacedObject(library_id=STOCK_PROP_ID, model=prop.model,
                        position=list(prop.position), angles=list(prop.angles),
                        scale=float(prop.scale), kind="prop",
                        name=f"{label} {prop.label}"[:NAME_MAX], uid=_next_uid(existing),
                        cast_shadows=character.cast_shadows,
                        include_in_players=character.include_in_players,
                        attach_uid=existing[index].uid, attach_bone=prop.point)
    candidate.objects = existing + [item]
    candidate.validate()
    return candidate, True


def clear_objects(project):
    if not objects(project):
        return deepcopy(project)
    candidate = deepcopy(project)
    candidate.objects = []
    _prune_cinema(candidate)
    _prune_anim_timeline(candidate)
    candidate.validate()
    return candidate


def _next_name(name: str) -> str:
    if not isinstance(name, str) or not name:
        return ""
    match = re.search(r"(\d+)$", name)
    if match is None:
        return (name + " 2")[:NAME_MAX]
    digits = match.group(1)
    value = int(digits) + 1
    replacement = str(value).zfill(len(digits)) if digits.startswith("0") else str(value)
    return (name[:match.start()] + replacement)[:NAME_MAX]


def duplicate(project, index, *, offset=DUPLICATE_OFFSET):
    """Clone one placed object with a fresh uid, a small X offset and a new name.

    The clone is appended and becomes the last row, which is what both the
    desktop list and the in-game drawer select afterwards.
    """
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if len(current) >= MAX_OBJECTS:
        raise ValueError(f"Place at most {MAX_OBJECTS} objects in a shot")
    if isinstance(offset, bool) or not isinstance(offset, (int, float)) \
            or not math.isfinite(offset) or not 0 <= offset <= POSITION_LIMIT:
        raise ValueError("Duplicate offset is invalid")
    candidate = _cow_project(project)
    existing = list(getattr(candidate, "objects", None) or [])
    _cow_assign_uids(existing)
    source = existing[index]
    if source.is_plume:
        _check_plume_room(existing)
    if source.is_fog_volume:
        _check_fog_volume_room(existing)
    from .shot_history import clone_placed_object
    clone = clone_placed_object(source)
    clone.uid = _next_uid(existing)
    offset_x = source.position[0] + float(offset)
    clone.position = [offset_x if abs(offset_x) <= POSITION_LIMIT else source.position[0],
                      source.position[1], source.position[2]]
    clone.name = _next_name(source.name)
    from . import rig_pose
    if sum(_rig_rows(obj) for obj in existing) + _rig_rows(clone) > rig_pose.MAX_WIRE_ROWS:
        # The shared pose block is full: the copy starts at rest (a held prop
        # copy stands on its own at its offset from the bone).
        clone.rig_pose = {}
        if clone.attach_uid and sum(_rig_rows(obj) for obj in existing) + 1 \
                > rig_pose.MAX_WIRE_ROWS:
            clone.attach_uid, clone.attach_bone = 0, ""
    existing.append(clone)
    candidate.objects = existing
    _validate_single_object(candidate, len(existing) - 1)
    return candidate


def aim_from_camera(project, index, position, angles):
    """Point one placed object along the live camera pose.

    Lights keep the camera's pitch and yaw (so a spot/barn/directional light
    shines exactly where the camera looks) with roll flattened; props also take
    the camera's roll so the object aligns with the view.
    """
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if current[index].attach_uid:
        raise ValueError("Held props follow their character's bone and cannot aim from camera")
    if not isinstance(position, (list, tuple)) or len(position) != 3 \
            or any(isinstance(value, bool) or not isinstance(value, (int, float))
                   or not math.isfinite(value) for value in position):
        raise ValueError("Camera aim needs a world position")
    if not isinstance(angles, (list, tuple)) or len(angles) != 3 \
            or any(isinstance(value, bool) or not isinstance(value, (int, float))
                   or not math.isfinite(value) for value in angles):
        raise ValueError("Camera aim needs three camera angles")
    values = [float(value) for value in angles]
    if current[index].is_light or current[index].is_plume:
        values[2] = 0.0
    return set_transform(project, index, position=[float(v) for v in position], angles=values)


def focus_pose(obj, distance=FOCUS_DISTANCE):
    if isinstance(distance, bool) or not isinstance(distance, (int, float)) \
            or not math.isfinite(distance) \
            or not FOCUS_DISTANCE_MIN <= distance <= FOCUS_DISTANCE_MAX:
        raise ValueError(f"Focus distance must be between {FOCUS_DISTANCE_MIN:g} "
                         f"and {FOCUS_DISTANCE_MAX:g} units")
    position = list(getattr(obj, "position", (0.0, 0.0, 0.0)) or ())
    angles = list(getattr(obj, "angles", (0.0, 0.0, 0.0)) or ())
    if len(position) != 3 or len(angles) != 3 \
            or any(isinstance(value, bool) or not isinstance(value, (int, float))
                   or not math.isfinite(value) for value in (*position, *angles)):
        raise ValueError("Placed object transform is invalid")
    radians = math.radians(float(angles[1]) + FOCUS_SIDE_DEGREES)
    x = float(position[0]) + math.cos(radians) * float(distance)
    y = float(position[1]) + math.sin(radians) * float(distance)
    z = float(position[2]) + FOCUS_HEIGHT
    look = math.degrees(math.atan2(position[1] - y, position[0] - x)) % 360.0
    pitch = math.degrees(math.atan2(z - (position[2] + FOCUS_LOOK_HEIGHT), float(distance)))
    return {"x": x, "y": y, "z": z, "pitch": pitch, "yaw": look, "roll": 0.0}


def select(project, index):
    count = len(objects(project))
    if index < 0 or index >= count:
        return -1
    return int(index)


def _is_real_project(project):
    cls = type(project)
    return cls.__name__ == "Project" and cls.__module__ == "dolly.path"


def _clone_project_fast(project):
    from .shot_history import clone_project
    if _is_real_project(project):
        return clone_project(project)
    return deepcopy(project)


def set_transform(project, index, *, position=None, angles=None, scale=None):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    candidate = _cow_project_for_index(project, index)
    item = candidate.objects[index]
    if position is not None:
        item.position = [float(v) for v in position]
    if angles is not None:
        item.angles = [float(v) for v in angles]
    if scale is not None:
        item.scale = float(scale)
    _validate_single_object(candidate, index)
    return candidate


def _finite_triple(values, label):
    if not isinstance(values, (list, tuple)) or len(values) != 3 \
            or any(isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v)
                   for v in values):
        raise ValueError(f"{label} needs three finite numbers")
    return [float(v) for v in values]


def attach(project, index, parent_index, target, *, position, angles, scale):
    """Put the prop at ``index`` on the character at ``parent_index``.

    ``target`` is a quick socket (``rig_pose.ATTACH_POINTS``) or the key text
    of any bone of that character; ``position``, ``angles`` and ``scale`` are
    the prop's new offset in that bone's frame (the native drawer computes it
    from the live bone, zero for Snap to bone or the current world pose for
    Keep world pose). Re-attaching a held prop retargets it in one edit.

    The prop's move keys are cleared whenever its frame changes (a world prop
    attaching, or a held prop moving to another character or bone): they hold
    world positions (or offsets in the old bone's frame) that the bone-local
    follow would misplace. Re-attaching to the same bone keeps them."""
    from . import rig_pose
    current = objects(project)
    if not 0 <= index < len(current) or not 0 <= parent_index < len(current):
        raise ValueError("Choose a placed prop and character first")
    prop, parent = current[index], current[parent_index]
    if index == parent_index:
        raise ValueError("An object cannot ride on itself")
    if not prop.is_light and not prop.model and not getattr(prop, "is_plume", False):
        raise ValueError("Choose a valid placed object to attach")
    if not rig_pose.valid_attach_target(target):
        raise ValueError("Choose a socket or a bone to attach to")
    if prop.uid:
        by_uid = {obj.uid: obj for obj in current if obj.uid}
        cursor = parent.uid
        hops = 0
        while cursor and hops <= len(current):
            if cursor == prop.uid:
                raise ValueError("That parent link would form a cycle")
            anc = by_uid.get(cursor)
            cursor = anc.attach_uid if anc is not None else 0
            hops += 1
    rows = sum(_rig_rows(obj) for obj in current)
    if not prop.attach_uid and rows + 1 > rig_pose.MAX_WIRE_ROWS:
        raise ValueError("The scene holds too many posed bones; reset a pose first")
    position = _finite_triple(position, "Attach offset")
    angles = _finite_triple(angles, "Attach angles")
    candidate = deepcopy(project)
    existing = list(getattr(candidate, "objects", None) or [])
    assign_uids(existing)
    item = existing[index]
    same_frame = bool(prop.attach_uid) and prop.attach_uid == existing[parent_index].uid \
        and prop.attach_bone == target
    item.attach_uid = existing[parent_index].uid
    item.attach_bone = target
    item.position, item.angles, item.scale = position, angles, float(scale)
    candidate.objects = existing
    _prune_anim_timeline(candidate)
    if not same_frame:
        _clear_stale_moves(candidate, item.uid)
    candidate.validate()
    return candidate


def detach(project, index, *, position, angles, scale):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed prop first")
    if not current[index].attach_uid:
        raise ValueError("This prop is not attached to a character")
    position = _finite_triple(position, "Detach position")
    angles = _finite_triple(angles, "Detach angles")
    candidate = deepcopy(project)
    item = candidate.objects[index]
    item.attach_uid, item.attach_bone = 0, ""
    item.position, item.angles, item.scale = position, angles, float(scale)
    _prune_anim_timeline(candidate)
    _clear_stale_moves(candidate, item.uid)
    candidate.validate()
    return candidate


_LIGHT_FIELDS = frozenset(("light_type", "color", "intensity", "radius", "inner_cone",
                           "outer_cone", "cast_shadows", "include_in_players", "visible",
                           "name", "softness", "volumetric_fog", "soft_y",
                           "luminaire_scale", "attach_camera", "natural_falloff",
                           "fog_height_falloff",
                           "mount_mode", "mount_target_uid", "mount_anchor", "mount_offset",
                           "orbit_speed_deg", "mount_lag",
                           "lock_on_mode", "lock_target_uid", "lock_anchor",
                           "isolation_mode", "isolation_target_uid",
                           "beam_haze", "beam_haze_intensity",
                           "beam_haze_g", "beam_haze_falloff",
                           "mesh_path", "mesh_shader", "mesh_unlit", "mesh_emissive_color",
                           "mesh_emissive", "mesh_roughness", "mesh_metallic", "mesh_outline",
                           "text3d_content", "text3d_font", "text3d_size", "text3d_extrude",
                           "text3d_bevel"))


def set_properties(project, index, **changes):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    unknown = set(changes) - _LIGHT_FIELDS
    if unknown:
        raise ValueError("Unknown object property: " + ", ".join(sorted(unknown)))
    if not changes:
        return _cow_project(project)
    candidate = _cow_project_for_index(project, index)
    item = candidate.objects[index]
    for name, value in changes.items():
        if name == "light_type":
            if value not in LIGHT_TYPE_IDS:
                raise ValueError("Choose a light type from the library")
            if item.is_fog_volume:
                if value not in ("omni", "spot"):
                    raise ValueError("Fog volume shape must be box (omni) or sphere (spot)")
                item.light_type = value
            elif item.is_light:
                item.light_type = value
                item.library_id = light_library_id(value)
            else:
                raise ValueError("A placed prop is not a light")
        elif name == "color":
            item.color = [float(v) for v in value]
        elif name in ("cast_shadows", "include_in_players", "visible"):
            if type(value) is not bool:
                raise ValueError(f"{name.replace('_', ' ')} must be true or false")
            setattr(item, name, value)
        elif name == "name":
            item.name = str(value)
        elif name in ("intensity", "radius", "inner_cone", "outer_cone"):
            setattr(item, name, float(value))
        elif name == "softness":
            if not item.is_light and not item.is_plume and not item.is_fog_volume:
                raise ValueError("A placed prop is not a light")
            item.softness = float(value)
        elif name == "fog_height_falloff":
            if not item.is_fog_volume:
                raise ValueError("Only a fog volume has vertical height falloff")
            item.fog_height_falloff = float(value)
        elif name == "volumetric_fog":
            if type(value) is not bool:
                raise ValueError("volumetric fog must be true or false")
            if not item.is_light:
                raise ValueError("Only a light scatters in volumetric fog")
            item.volumetric_fog = value
        elif name == "attach_camera":
            if type(value) is not bool:
                raise ValueError("attach camera must be true or false")
            if not item.is_light:
                raise ValueError("Only a light can attach to the camera")
            item.attach_camera = value
        elif name == "natural_falloff":
            if type(value) is not bool:
                raise ValueError("natural falloff must be true or false")
            if not item.is_light:
                raise ValueError("Only a light has a falloff curve")
            item.natural_falloff = value
        elif name == "soft_y":
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            item.soft_y = None if value is None else float(value)
        elif name == "luminaire_scale":
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            item.luminaire_scale = float(value)
        elif name == "mount_mode":
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            from . import light_mount_wire as lmw
            mode = lmw.normalize_mount_mode(value)
            item.mount_mode = mode
            item.attach_camera = (mode == "camera")
        elif name == "lock_on_mode":
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            from . import light_mount_wire as lmw
            item.lock_on_mode = lmw.normalize_lock_on_mode(value)
        elif name in ("mount_anchor", "lock_anchor"):
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            from . import light_mount_wire as lmw
            setattr(item, name, lmw.normalize_anchor(value))
        elif name in ("mesh_path", "mesh_shader", "text3d_content", "text3d_font"):
            if not item.is_custom_mesh:
                raise ValueError("Only a custom mesh or 3D Text has mesh settings")
            setattr(item, name, str(value))
        elif name == "mesh_unlit":
            if not item.is_custom_mesh:
                raise ValueError("Only a custom mesh or 3D Text has mesh settings")
            if type(value) is not bool:
                raise ValueError("mesh unlit must be true or false")
            item.mesh_unlit = value
        elif name == "mesh_emissive_color":
            if not item.is_custom_mesh:
                raise ValueError("Only a custom mesh or 3D Text has mesh settings")
            item.mesh_emissive_color = [float(v) for v in value]
        elif name in ("mesh_emissive", "mesh_roughness", "mesh_metallic", "mesh_outline",
                      "text3d_size", "text3d_extrude", "text3d_bevel"):
            if not item.is_custom_mesh:
                raise ValueError("Only a custom mesh or 3D Text has mesh settings")
            setattr(item, name, float(value))
        elif name == "isolation_mode":
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            from . import light_mount_wire as lmw
            item.isolation_mode = lmw.normalize_isolation_mode(value)
        elif name in ("mount_target_uid", "lock_target_uid", "isolation_target_uid"):
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            setattr(item, name, max(0, int(value)) & 0xFFFFFFFF)
        elif name == "mount_offset":
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            item.mount_offset = [float(v) for v in value]
        elif name in ("orbit_speed_deg", "mount_lag", "beam_haze_intensity",
                      "beam_haze_g", "beam_haze_falloff"):
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            setattr(item, name, float(value))
        elif name == "beam_haze":
            if type(value) is not bool:
                raise ValueError("beam haze must be true or false")
            if not item.is_light:
                raise ValueError("A placed prop is not a light")
            item.beam_haze = value
        else:
            raise ValueError(f"Unsupported object property: {name}")
    _validate_single_object(candidate, index)
    return candidate


def rename(project, index, name):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if not isinstance(name, str):
        raise ValueError("Enter an object name")
    cleaned = name.strip()
    if not cleaned:
        raise ValueError("Enter an object name")
    cleaned = cleaned[:63]
    candidate = _cow_project_for_index(project, index)
    candidate.objects[index].name = cleaned
    return candidate


def set_model(project, index, model, *, name=None):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if current[index].is_light or current[index].is_plume:
        raise ValueError("A placed light or plume has no model")
    if not isinstance(model, str) or not model.casefold().endswith(".vmdl_c"):
        raise ValueError("Choose a stock model from the catalog")
    candidate = deepcopy(project)
    item = candidate.objects[index]
    if item.model != model:
        from . import rig_pose
        from .object_model import is_character_model
        posable = is_character_model(model) and not item.attach_uid
        pose = rig_pose.default_pose(model) if posable else {}
        others = sum(_rig_rows(obj) for i, obj in enumerate(candidate.objects) if i != index)
        item.rig_pose = pose if others + rig_pose.row_count(pose) <= rig_pose.MAX_WIRE_ROWS else {}
        item.model = model
        if item.uid:
            candidate.objects = [obj for obj in candidate.objects
                                 if obj.attach_uid != item.uid]
            _prune_look_targets(candidate)
            _prune_cinema(candidate)
            _prune_anim_timeline(candidate)
    else:
        item.model = model
    item.name = str(name) if name is not None else _model_label(model)
    candidate.validate()
    return candidate


def set_rig_pose(project, index, pose):
    from . import rig_pose
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if not current[index].is_character:
        raise ValueError("Only a placed character can be posed")
    normalized = rig_pose.validate(pose)
    others = sum(_rig_rows(obj) for i, obj in enumerate(current) if i != index)
    if others + rig_pose.row_count(normalized) > rig_pose.MAX_WIRE_ROWS:
        raise ValueError("The scene holds too many posed bones; reset a pose first")
    target = rig_pose.look_target_uid(normalized)
    if target:
        subject_uid = current[index].uid
        if target == subject_uid or not any(obj.uid == target for obj in current):
            raise ValueError(f"Placed objects entry {index} looks at an object that is not placed")
    candidate = _cow_project_for_index(project, index)
    candidate.objects[index].rig_pose = normalized
    _validate_single_object(candidate, index)
    return candidate


# One-click 3-point hero light rig: (mood label, key, fill, rim) where each
# light is (kelvin, intensity). Preset ids are the wire value of
# ``scene_sandbox_add_three_point_rig`` pose[0].
THREE_POINT_PRESETS = (
    ("Studio neutral", (5600.0, 4.5), (6500.0, 1.8), (7000.0, 5.5)),
    ("Warm noir", (3200.0, 5.2), (5200.0, 1.2), (2600.0, 6.0)),
    ("Cool rim", (4600.0, 4.2), (6800.0, 1.6), (8800.0, 6.5)),
)
THREE_POINT_SCALE_RANGE = (0.25, 4.0)
_THREE_POINT_LIGHTS = (
    ("Key", "barn", 0.35, True, 90.0, -85.0, 110.0, 56.0, 640.0, 18.0, 38.0),
    ("Fill", "spot", 0.75, False, 105.0, 100.0, 78.0, 46.0, 720.0, 26.0, 56.0),
    ("Rim", "spot", 0.25, False, -95.0, 55.0, 118.0, 58.0, 560.0, 16.0, 34.0),
)


def _aim_angles(source, target):
    dx, dy, dz = (target[i] - source[i] for i in range(3))
    yaw = math.degrees(math.atan2(dy, dx))
    pitch = math.degrees(math.atan2(-dz, math.hypot(dx, dy)))
    return [round(pitch, 4) + 0.0, round(math.remainder(yaw, 360.0), 4) + 0.0, 0.0]


def three_point_layout(obj, preset=0):
    from .object_model import kelvin_to_rgb
    if isinstance(preset, bool) or not isinstance(preset, int)             or not 0 <= preset < len(THREE_POINT_PRESETS):
        raise ValueError("Choose a 3-point rig mood")
    position = [float(v) for v in obj.position]
    yaw = math.radians(float(obj.angles[1]))
    low, high = THREE_POINT_SCALE_RANGE
    scale = min(high, max(low, float(obj.scale)))
    forward = (math.cos(yaw), math.sin(yaw), 0.0)
    left = (-math.sin(yaw), math.cos(yaw), 0.0)
    raw_name = obj.name.strip() if isinstance(obj.name, str) else ""
    base = (raw_name or _model_label(obj.model) or "Hero")[:NAME_MAX - 5].rstrip() or "Hero"
    _label, *moods = THREE_POINT_PRESETS[preset]
    lights = []
    for (suffix, light_type, softness, shadows, ahead, side, up, aim, radius, inner,
         outer), (kelvin, intensity) in zip(_THREE_POINT_LIGHTS, moods):
        at = [position[i] + forward[i] * ahead * scale + left[i] * side * scale
              for i in range(3)]
        at[2] += up * scale
        at = [round(v, 4) + 0.0 for v in at]
        target = (position[0], position[1], position[2] + aim * scale)
        lights.append({"name": f"{base} {suffix}", "light_type": light_type,
                       "position": at, "angles": _aim_angles(at, target),
                       "color": list(kelvin_to_rgb(kelvin)), "intensity": intensity,
                       "radius": round(radius * scale, 4), "inner_cone": inner,
                       "outer_cone": outer, "softness": softness, "cast_shadows": shadows})
    return lights


def _unique_light_name(name: str, taken: set[str]) -> str:
    candidate = name[:NAME_MAX]
    if candidate not in taken:
        return candidate
    number = 2
    while True:
        suffix = f" {number}"
        candidate = name[:NAME_MAX - len(suffix)].rstrip() + suffix
        if candidate not in taken:
            return candidate
        number += 1


def add_three_point_rig(project, index, preset=0):
    current = objects(project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed character first")
    subject = current[index]
    if not subject.is_character:
        raise ValueError("Choose a placed character for the 3-point rig")
    if len(current) + 3 > MAX_OBJECTS:
        raise ValueError(f"A 3-point rig needs room for three lights "
                         f"(at most {MAX_OBJECTS} objects in a shot)")
    taken = {obj.name for obj in current if obj.name}
    layout = three_point_layout(subject, preset)
    candidate = _cow_project(project)
    existing = list(getattr(candidate, "objects", None) or [])
    _cow_assign_uids(existing)
    for light in layout:
        shadows = light.pop("cast_shadows")
        name = _unique_light_name(light.pop("name"), taken)
        taken.add(name)
        light_type = light.pop("light_type")
        position = light.pop("position")
        if light_type not in LIGHT_TYPE_IDS:
            raise ValueError("Choose a light type from the library")
        item = PlacedObject(
            library_id=light_library_id(light_type),
            model="",
            position=[float(v) for v in position],
            angles=[float(v) for v in light["angles"]],
            scale=1.0,
            kind="light",
            name=str(name),
            uid=_next_uid(existing),
            light_type=str(light_type),
            color=[float(v) for v in light["color"]],
            intensity=float(light["intensity"]),
            radius=float(light["radius"]),
            inner_cone=float(light["inner_cone"]),
            outer_cone=float(light["outer_cone"]),
            softness=float(light["softness"]),
            cast_shadows=bool(shadows),
        )
        existing.append(item)
        item.validate(f"Placed objects entry {len(existing) - 1}")
    candidate.objects = existing
    if not _is_real_project(candidate):
        candidate.validate()
    return candidate


def light_defaults(light_type):
    if light_type not in LIGHT_TYPE_IDS:
        raise ValueError("Choose a light type from the library")
    return {"color": list(DEFAULT_COLOR), "intensity": DEFAULT_INTENSITY,
            "radius": DEFAULT_RADIUS, "inner_cone": DEFAULT_INNER_CONE,
            "outer_cone": DEFAULT_OUTER_CONE, "cast_shadows": True,
            "include_in_players": False, "visible": True}


def _source_axes(angles):
    pitch, yaw, roll = (math.radians(float(v)) for v in angles)
    sp, cp = math.sin(pitch), math.cos(pitch)
    sy, cy = math.sin(yaw), math.cos(yaw)
    sr, cr = math.sin(roll), math.cos(roll)
    fwd = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return fwd, right, up


def _basis_to_angles(fwd, left, up):
    planar = math.hypot(fwd[0], fwd[1])
    pitch = math.atan2(-fwd[2], planar)
    if planar > 1e-6:
        yaw = math.atan2(fwd[1], fwd[0])
        roll = math.atan2(left[2], up[2])
    else:
        yaw = math.atan2(-left[0], left[1])
        roll = 0.0
    return [
        round(math.degrees(pitch), 3) + 0.0,
        round(math.remainder(math.degrees(yaw), 360.0), 3) + 0.0,
        round(math.degrees(roll), 3) + 0.0,
    ]


def _mat3_mul(a_cols, b_cols):
    out = []
    for col in b_cols:
        out.append((
            a_cols[0][0] * col[0] + a_cols[1][0] * col[1] + a_cols[2][0] * col[2],
            a_cols[0][1] * col[0] + a_cols[1][1] * col[1] + a_cols[2][1] * col[2],
            a_cols[0][2] * col[0] + a_cols[1][2] * col[1] + a_cols[2][2] * col[2],
        ))
    return out


def _mat3_transpose(cols):
    return [
        (cols[0][0], cols[1][0], cols[2][0]),
        (cols[0][1], cols[1][1], cols[2][1]),
        (cols[0][2], cols[1][2], cols[2][2]),
    ]


def world_to_camera_local(position, angles, cam_pos, cam_angles):
    fwd, right, up = _source_axes(cam_angles)
    left = (-right[0], -right[1], -right[2])
    dx = float(position[0]) - float(cam_pos[0])
    dy = float(position[1]) - float(cam_pos[1])
    dz = float(position[2]) - float(cam_pos[2])
    local_pos = [
        round(dx * fwd[0] + dy * fwd[1] + dz * fwd[2], 3) + 0.0,
        round(dx * right[0] + dy * right[1] + dz * right[2], 3) + 0.0,
        round(dx * up[0] + dy * up[1] + dz * up[2], 3) + 0.0,
    ]
    wfwd, wright, wup = _source_axes(angles)
    wleft = (-wright[0], -wright[1], -wright[2])
    loc_cols = _mat3_mul(_mat3_transpose([fwd, left, up]), [wfwd, wleft, wup])
    return local_pos, _basis_to_angles(loc_cols[0], loc_cols[1], loc_cols[2])


def camera_local_to_world(position, angles, cam_pos, cam_angles):
    fwd, right, up = _source_axes(cam_angles)
    left = (-right[0], -right[1], -right[2])
    off_f, off_r, off_u = float(position[0]), float(position[1]), float(position[2])
    world_pos = [
        round(float(cam_pos[i]) + fwd[i] * off_f + right[i] * off_r + up[i] * off_u, 3) + 0.0
        for i in range(3)
    ]
    lfwd, lright, lup = _source_axes(angles)
    lleft = (-lright[0], -lright[1], -lright[2])
    w_cols = _mat3_mul([fwd, left, up], [lfwd, lleft, lup])
    return world_pos, _basis_to_angles(w_cols[0], w_cols[1], w_cols[2])


def clamp_distance(value) -> float:
    try:
        value = float(value)
    except (TypeError, ValueError) as exc:
        raise ValueError("Aim distance must be a number") from exc
    if not DISTANCE_MIN <= value <= DISTANCE_MAX:
        raise ValueError(f"Aim distance must be between {DISTANCE_MIN:g} and {DISTANCE_MAX:g}")
    return value
