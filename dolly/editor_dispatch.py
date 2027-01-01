"""Native editor action handlers; publication is an injected callback."""
from __future__ import annotations

from dataclasses import replace
from .weather import WEATHER_IDS, WEATHER_QUALITY_IDS, preset_label as weather_label
from .particles import (PARTICLE_IDS, PARTICLE_INTENSITY_MAX, PARTICLE_INTENSITY_MIN,
                        PARTICLE_LABELS)

WEATHER_FIELDS = {
    "set_weather_preset": "preset", "set_weather_intensity": "intensity",
    "set_weather_build_up": "build_up", "set_wind_direction": "wind_direction",
    "set_wind_speed": "wind_speed", "set_wind_gusts": "gusts",
    "set_weather_hero_wakes": "hero_wakes", "set_flake_size": "flake_size",
    "set_precipitation_density": "density", "set_weather_coating": "coating",
    "set_weather_height_ceiling": "height_ceiling",
    "set_weather_include_effects": "include_in_effects",
    "set_weather_hero_tracks": "hero_tracks",
    "set_weather_quality": "quality",
    "set_lens_rain": "lens_rain", "set_lens_amount": "lens_amount", "set_lens_size": "lens_size",
    "set_lens_slide": "lens_slide", "set_lens_trails": "lens_trails",
    "set_lens_refraction": "lens_refraction", "set_lens_softness": "lens_softness",
    "set_lens_motion_reaction": "lens_motion_reaction", "set_wet_ground": "wet_ground",
}
WEATHER_SWITCHES = ("hero_wakes", "include_in_effects", "lens_rain", "hero_tracks")
import copy
import logging
import math
import time
from .editor_wire import (
    ANIM_LAYER_OP_ADD, ANIM_LAYER_OP_BAKE_DOWN, ANIM_LAYER_OP_DELETE,
    ANIM_LAYER_OP_DELETE_POSE_KEY, ANIM_LAYER_OP_DELETE_WEIGHT_KEY,
    ANIM_LAYER_OP_DUPLICATE, ANIM_LAYER_OP_KEY_POSE, ANIM_LAYER_OP_MERGE_ALL,
    ANIM_LAYER_OP_MOVE_ORDER, ANIM_LAYER_OP_RESET_KEYS,
    ANIM_LAYER_OP_RETIME_POSE_KEY, ANIM_LAYER_OP_SELECT,
    ANIM_LAYER_OP_SET_MASK, ANIM_LAYER_OP_SET_MODE,
    ANIM_LAYER_OP_SET_POSE_KEY_BONE, ANIM_LAYER_OP_SET_POSE_KEY_EASING,
    ANIM_LAYER_OP_SET_POSE_KEY_FACE, ANIM_LAYER_OP_SET_WEIGHT,
    ANIM_LAYER_OP_SET_WEIGHT_KEY, ANIM_LAYER_OP_TOGGLE_LOCK,
    ANIM_LAYER_OP_TOGGLE_MUTE, ANIM_LAYER_OP_TOGGLE_SOLO,
    ATMOSPHERE_EXTRA_ACTIONS, ATTACH_OFFSET_LIMIT, CAMERA_INTERP_ORDER, CAMERA_RIG_ACTIONS,
    CINEMA_ACTIONS,
    CONSTRAINT_OP_ADD, CONSTRAINT_OP_BAKE, CONSTRAINT_OP_HANDOFF, CONSTRAINT_OP_REMOVE,
    CONSTRAINT_OP_SET_INFLUENCE, CONSTRAINT_OP_TOGGLE_MUTE,
    CURVE_SCULPT_TARGET_BONE, CURVE_SCULPT_TARGET_CAMERA,
    CURVE_SCULPT_TARGET_FACE, CURVE_SCULPT_TARGET_MOVE,
    DEMO_WORKSPACE_ACTIONS, DOF_ACTIONS, EXPOSURE_AND_PLATE_ACTIONS, FX_FILTER_ACTIONS,
    HERO_TAKE_ACTIONS, HERO_TAKE_OP_CANCEL, HERO_TAKE_OP_START, HERO_TAKE_OP_STOP_BAKE,
    LENS_ACTIONS, POST_FX_ACTIONS, RAGDOLL_PRESETS, RAGDOLL_SETTLE_ACTIONS,
    SCENE_APPEARANCE_EXTRA_ACTIONS, STAGE_CONSTRAINT_ACTIONS,
    STAGE_SETTING_ACTIONS, SURFACE_ACTIONS,
)
from .native_effects import model_token
from .path import AttachKey, channel_value
from . import (
    anim_audio, anim_layers, anim_timeline, camera_cuts, camera_rigs, cinema,
    curve_sculpt, fx_filter, object_picker as picks, post_fx, rig_pose,
    shutter, skybox, speed_curve, stage_constraints, stage_fx,
    vpk_clip_events, vpk_models, vpk_particles, vpk_sounds, vpk_thumbnails,
)
from .editor_wire import CAMERA_LIST_COUNT
from .video_export import ACTIVE_STATES, BITRATE_PRESETS

LOG = logging.getLogger("dolly.editor_session")
from .editor_view import VIDEO_FPS, VIDEO_BITRATE_MBPS, CODEC_MAX


from .editor_publication import _value, visualization_session
from .editor_view import codec_label as _codec_label


def _req_num(val, err, lo=None, hi=None):
    if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val):
        raise ValueError(err)
    if (lo is not None and val < lo) or (hi is not None and val > hi):
        raise ValueError(err)
    return float(val)


def _req_int(val, err, lo=None, hi=None):
    num = _req_num(val, err, lo=lo, hi=hi)
    if num != int(num):
        raise ValueError(err)
    return int(num)


def _req_bool01(val, err):
    if isinstance(val, bool) or not isinstance(val, (int, float)) or val not in (0, 1):
        raise ValueError(err)
    return bool(val)


def _scene_target(app, event, err="Choose a placed object first"):
    index = _scene_index(event)
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError(err)
    return index, current, current[index]


def _rgb_and_merge(event, value, *, choose_err, chan_err, merge_err):
    pose = event.get("pose") or ()
    if value != 0 or len(pose) < 4:
        raise ValueError(choose_err)
    channels = tuple(_req_num(ch, chan_err, 0.0, 1.0) for ch in pose[:3])
    if pose[3] not in (0, 1):
        raise ValueError(merge_err)
    return channels, bool(pose[3])


def _select(app, index, *, view=True):
    if not app.project.keyframes:
        app.status_text.set("Capture a camera first.")
        return
    if view and getattr(app, "preview_attach", False):
        raise ValueError("Detach the camera before changing views.")
    index = max(0, min(len(app.project.keyframes) - 1, index))
    app.camera_tree.selection_set(str(index))
    app.camera_tree.see(str(index))
    app._select_key()
    if not view:
        return
    key = app.project.keyframes[index]
    project = app._snapshot()
    app._submit("Viewing saved camera", lambda: app.controller.select_paused_camera(project, key.time))


def _object_picker_open(app, bridge, publish):
    from .editor_actions import OBJECT_PICKER_ENABLED
    if not OBJECT_PICKER_ENABLED:
        raise ValueError("The Object Picker is not available in this build.")
    app.object_picker_open = True
    app.object_picker_selected = -1
    app._native_object_cache = None
    app.status_text.set("Object Picker open. Click in the scene to place the selected object.")
    publish()


def _object_picker_cancel(app, publish):
    app.object_picker_open = False
    app.object_picker_selected = -1
    app._native_object_cache = None
    app.status_text.set("Object Picker closed.")
    publish()


def _object_place(app, event, publish):
    pose = event.get("pose") or ()
    if len(pose) < 3 or any(not math.isfinite(pose[i]) for i in range(3)):
        raise ValueError("Object placement point is invalid")
    index = event.get("value")
    from .object_library import OBJECT_IDS
    if not math.isfinite(index) or index != int(index) or not 0 <= int(index) < len(OBJECT_IDS):
        raise ValueError("Choose an object from the library")
    library_id = OBJECT_IDS[int(index)]
    camera_yaw = (app.project.keyframes[-1].yaw if app.project.keyframes else 0.0)
    candidate = picks.place(app.project, library_id, [pose[0], pose[1], pose[2]],
                            angles=[0.0, camera_yaw, 0.0])
    app.project = candidate
    app.object_picker_selected = len(candidate.objects) - 1
    app._native_object_cache = None
    app._mark_dirty()
    app.status_text.set(f"Placed {library_id}. Click again to add another, or press Delete.")
    publish()


def _object_select(app, event, publish):
    index = event.get("value")
    if not math.isfinite(index) or index != int(index):
        raise ValueError("Object selection is invalid")
    app.object_picker_selected = picks.select(app.project, int(index))
    app._native_object_cache = None
    publish()


def _object_delete(app, event, publish):
    index = event.get("value")
    if not math.isfinite(index) or index != int(index):
        raise ValueError("Object deletion index is invalid")
    app.project = picks.remove(app.project, int(index))
    app.object_picker_selected = picks.select(app.project, int(index))
    app._native_object_cache = None
    app._mark_dirty()
    app.status_text.set("Removed the placed object.")
    publish()


def _object_transform(app, event, publish):
    """Commit one gizmo drag: value = index, pose = position[3], angles[3], scale."""
    index = event.get("value")
    pose = event.get("pose") or ()
    if not math.isfinite(index) or index != int(index):
        raise ValueError("Object transform index is invalid")
    if len(pose) < 7 or any(not math.isfinite(pose[i]) for i in range(7)):
        raise ValueError("Object transform is invalid")
    app.project = picks.set_transform(
        app.project, int(index),
        position=[pose[0], pose[1], pose[2]],
        angles=[pose[3], pose[4], pose[5]],
        scale=pose[6])
    app._native_object_cache = None
    app._mark_dirty()
    publish()


def _scene_catalog(app):
    loader = getattr(app, "_ensure_vpk_catalog", None)
    if callable(loader):
        return loader()
    catalog = getattr(app, "_vpk_catalog", None)
    if catalog is None:
        game_path = getattr(app, "game_path", None)
        catalog = vpk_models.load_catalog(game_path.get() if hasattr(game_path, "get") else game_path)
        app._vpk_catalog = catalog
    return catalog


def _scene_index(event):
    value = event.get("value")
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or not math.isfinite(value) or value != int(value):
        raise ValueError("Scene sandbox object selection is invalid")
    return int(value)


def _scene_point(event, default=(0.0, 0.0, 0.0)):
    pose = event.get("pose") or ()
    if len(pose) < 3:
        return list(default)
    if any(isinstance(pose[i], bool) or not isinstance(pose[i], (int, float))
           or not math.isfinite(pose[i]) for i in range(3)):
        raise ValueError("Scene sandbox placement point is invalid")
    return [float(pose[i]) for i in range(3)]


def _scene_drop_angles(event):
    pose = event.get("pose") or ()
    if len(pose) < 5:
        return None
    yaw = pose[4]
    if isinstance(yaw, bool) or not isinstance(yaw, (int, float)) \
            or not math.isfinite(yaw) or yaw == 0:
        return None
    return [0.0, float(math.remainder(float(yaw), 360.0)), 0.0]


def _scene_position(app):
    keyframes = getattr(app.project, "keyframes", None) or ()
    if not keyframes:
        return [0.0, 0.0, 0.0], 1.0
    key = keyframes[-1]
    forward = 240.0
    radians = math.radians(key.yaw)
    return ([key.x + math.cos(radians) * forward,
             key.y + math.sin(radians) * forward, key.z], key.yaw)


ATMOSPHERE_ACTIONS = ("set_fog_color", "set_fog_opacity", "set_fog_start", "set_fog_end",
                      "set_sky", "set_sky_yaw", "set_sky_exposure", "reset_atmosphere",
                      "set_fog_clear_indoors", "set_sky_tint")
_ATMOSPHERE_SLIDERS = {"set_fog_opacity": "fog_alpha", "set_fog_start": "fog_start",
                       "set_fog_end": "fog_end", "set_sky_yaw": "sky_yaw",
                       "set_sky_exposure": "sky_exposure"}


def prepare_sky(app, settings=None):
    settings = settings if settings is not None else app.project.weather
    if not settings.sky_on or not skybox.is_stock(settings.sky):
        return False
    game_path = getattr(app, "game_path", None)
    path = game_path.get() if hasattr(game_path, "get") else game_path
    return skybox.prepare_async(settings.sky, path or None)


def _atmosphere_action(app, action, event, publish):
    value = _req_num(event.get("value"), "Sky and fog values must be numbers.")
    current = app.project.weather
    merge_key = None
    if action == "set_fog_color":
        channels, merge = _rgb_and_merge(
            event, value, choose_err="Choose a fog colour.",
            chan_err="Fog colour channels must be between 0 and 1.",
            merge_err="Fog colour merge flag must be 0 or 1.")
        settings = replace(current, fog_color=channels)
        merge_key = "weather:fog_color" if merge else None
        message = "Fog colour changed."
    elif action == "set_fog_clear_indoors":
        on = _req_bool01(value, "Clear indoors fog must be on or off.")
        settings = replace(current, fog_clear_indoors=on)
        message = "Clear indoors fog enabled." if on else "Clear indoors fog disabled."
    elif action == "set_sky_tint":
        channels, merge = _rgb_and_merge(
            event, value, choose_err="Choose a sky tint colour.",
            chan_err="Sky tint channels must be between 0 and 1.",
            merge_err="Sky tint merge flag must be 0 or 1.")
        settings = replace(current, sky_tint=channels)
        merge_key = "weather:sky_tint" if merge else None
        message = "Sky tint changed."
    elif action in _ATMOSPHERE_SLIDERS:
        field = _ATMOSPHERE_SLIDERS[action]
        number = float(value) / 100.0 if field == "fog_alpha" else float(value)
        changes = {field: number}
        if field == "fog_start" and number >= current.fog_end:
            changes["fog_end"] = min(40000.0, max(number + 100.0, 100.0))
        elif field == "fog_end" and number <= current.fog_start:
            changes["fog_start"] = max(0.0, number - 100.0)
        settings = replace(current, **changes)
        merge_key = f"weather:{field}"
        message = None
    elif action == "set_sky":
        index = int(value)
        if index != value or not 0 <= index < len(skybox.SKY_IDS):
            raise ValueError("Choose a sky from the list.")
        sky = skybox.SKY_IDS[index]
        if sky == skybox.SKY_CUSTOM and (not current.sky_path or current.sky == skybox.SKY_CUSTOM):
            browse = getattr(app, "_browse_custom_sky", None)
            root = getattr(app, "root", None)
            after = getattr(root, "after", None)
            if callable(browse) and callable(after):
                if not getattr(app, "_sky_dialog_pending", False) and not getattr(app, "_sky_dialog_open", False):
                    app._sky_dialog_pending = True
                    after(0, browse)
                app.status_text.set("Choose a custom sky image (.png, .jpg or .hdr).")
            else:
                app.status_text.set("Choose a custom sky image on the desktop Scene page.")
            publish()
            return
        settings = replace(current, sky=sky)
        message = f"Sky: {skybox.sky_label(sky)}."
    else:
        if value not in (0, 1):
            raise ValueError("Choose the fog or the sky to reset.")
        settings = current.with_sky_reset() if value else current.with_fog_reset()
        message = "Sky reset to the map's own sky." if value else "Fog layer reset."
    settings.validate()
    if settings == current:
        publish()
        return
    app.project = replace(app.project, weather=settings)
    previous = getattr(app, "_history_edit_group", None)
    app._history_edit_group = merge_key
    try:
        if hasattr(app, "_refresh_weather"):
            app._refresh_weather()
        app._mark_dirty()
    finally:
        app._history_edit_group = previous
    prepare_sky(app, settings)
    app.controller.set_native_weather(settings, app.project.start_tick)
    if message:
        app.status_text.set(message)
    publish()


def _scene_changed(app, publish, message=None, merge_key=None):
    _anim_prune(app)
    batch_merge = getattr(app, "_anim_batch_merge_key", None)
    if isinstance(batch_merge, dict):
        effective_merge = batch_merge["drag"] if merge_key is not None else batch_merge["once"]
    elif batch_merge is not None:
        effective_merge = batch_merge
    else:
        effective_merge = merge_key
    previous = getattr(app, "_history_edit_group", None)
    app._history_edit_group = effective_merge
    try:
        refresh = getattr(app, "_refresh_objects", None)
        if callable(refresh):
            refresh()
        app._mark_dirty()
    finally:
        app._history_edit_group = previous
    if message:
        app.status_text.set(message)
    publish()


def _scene_uid(app, index):
    try:
        if index < 0:
            return 0
        return int(getattr(app.project.objects[index], "uid", 0) or 0)
    except (AttributeError, IndexError, TypeError, ValueError):
        return 0


def _scene_merge_key(app, index, kind):
    return f"sandbox:{kind}:{_scene_uid(app, index)}"


def _scene_sandbox_active(app, event, publish):
    value = event.get("value")
    if value not in (0, 1):
        raise ValueError("The Scene sandbox switch must be on or off")
    setter = getattr(app, "_set_scene_mode", None)
    if callable(setter):
        setter("objects" if value else "weather")
    else:
        mode = getattr(app, "scene_mode", None)
        if mode is not None:
            mode.set("objects" if value else "weather")
    publish()


def _scene_place_prop(app, event, publish):
    catalog = _scene_catalog(app)
    row = catalog.by_id(_scene_index(event))
    position = _scene_point(event, _scene_position(app)[0])
    app.project = picks.place_stock_prop(app.project, row.model, position,
                                        name=row.name, angles=_scene_drop_angles(event))
    app._scene_selected = len(app.project.objects) - 1
    _scene_changed(app, publish, f"Placed {row.name}.")


SCENE_SANDBOX_PLACE_PLUME = 5
SCENE_SANDBOX_PLACE_FOG_VOLUME = 6


def _scene_place_light(app, event, publish):
    from .object_library import LIGHT_LABELS, LIGHT_TYPES
    index = _scene_index(event)
    if index == SCENE_SANDBOX_PLACE_PLUME:
        _scene_place_plume(app, event, publish)
        return
    if index == SCENE_SANDBOX_PLACE_FOG_VOLUME:
        _scene_place_fog_volume(app, event, publish)
        return
    if not 0 <= index < len(LIGHT_TYPES):
        raise ValueError("Choose a light type from the library")
    light_type = LIGHT_TYPES[index]
    position = _scene_point(event, _scene_position(app)[0])
    app.project = picks.place_light(app.project, light_type, position,
                                    angles=_scene_drop_angles(event))
    app._scene_selected = len(app.project.objects) - 1
    _scene_changed(app, publish, f"Placed a {LIGHT_LABELS[light_type]} light.")


def _scene_place_plume(app, event, publish):
    position = _scene_point(event, _scene_position(app)[0])
    drop = _scene_drop_angles(event)
    angles = [-90.0, drop[1], 0.0] if drop else None
    app.project = picks.place_plume(app.project, position, angles=angles)
    app._scene_selected = len(app.project.objects) - 1
    name = app.project.objects[-1].name or "a volumetric plume"
    _scene_changed(app, publish, f"Placed {name}.")


def _scene_place_fog_volume(app, event, publish):
    position = _scene_point(event, _scene_position(app)[0])
    drop = _scene_drop_angles(event)
    angles = [0.0, drop[1], 0.0] if drop else None
    app.project = picks.place_fog_volume(app.project, position, angles=angles)
    app._scene_selected = len(app.project.objects) - 1
    name = app.project.objects[-1].name or "a fog volume"
    _scene_changed(app, publish, f"Placed {name}.")


def _scene_place_mesh(app, event, publish):
    from . import custom_mesh
    mode = _scene_index(event)
    position = _scene_point(event, _scene_position(app)[0])
    drop = _scene_drop_angles(event)
    angles = [0.0, drop[1], 0.0] if drop else None
    if mode == 0:
        # Request desktop file import dialog
        importer = getattr(app, "_scene_import_custom_mesh", None)
        if callable(importer):
            root = getattr(app, "root", None)
            after = getattr(root, "after", None)
            if callable(after):
                after(0, lambda: importer(place_after=True, position=position, angles=angles))
            else:
                importer(place_after=True, position=position, angles=angles)
            app.status_text.set("Choose a .glb or .obj mesh file on the desktop.")
            publish()
            return
        raise ValueError("Import custom meshes from the desktop Scene > Library > Custom tab.")
    if mode == 1:
        app.project = picks.place_text3d(app.project, "DOLLY", position, angles=angles)
        app._scene_selected = len(app.project.objects) - 1
        name = app.project.objects[-1].name or "3D Text"
        _scene_changed(app, publish, f"Placed {name}.")
        return
    cat_index = mode - 2
    entries = custom_mesh.list_catalog()
    if not 0 <= cat_index < len(entries):
        raise ValueError("Choose a custom mesh from the catalog")
    entry = entries[cat_index]
    app.project = picks.place_custom_mesh(app.project, entry.path, position,
                                          name=entry.name, angles=angles)
    app._scene_selected = len(app.project.objects) - 1
    _scene_changed(app, publish, f"Placed {entry.name}.")


def _scene_set_mesh_look(app, event, publish):
    from . import camera_cuts, custom_mesh
    from .object_model import MESH_SHADERS
    index = _scene_index(event)
    pose = list(event.get("pose") or (0.0,) * 7)
    if len(pose) < 7 or any(not isinstance(v, (int, float)) or not math.isfinite(v) for v in pose[:7]):
        raise ValueError("Mesh look parameters are invalid")
    op = int(pose[0])
    if pose[0] != op or not 0 <= op <= 5:
        raise ValueError("Unknown mesh look operation")
    objects = list(getattr(app.project, "objects", None) or ())
    if not 0 <= index < len(objects) or not objects[index].is_custom_mesh:
        raise ValueError("Choose a custom mesh or 3D Text first")
    changes = {}
    if op == 0:
        sm = int(pose[1])
        if pose[1] != sm or not 0 <= sm < len(MESH_SHADERS):
            raise ValueError("Unknown mesh shader mode")
        changes["mesh_shader"] = MESH_SHADERS[sm]
        changes["mesh_unlit"] = bool(int(round(pose[2])))
    elif op == 1:
        changes["mesh_emissive_color"] = [
            max(0.0, min(1.0, float(pose[1]))),
            max(0.0, min(1.0, float(pose[2]))),
            max(0.0, min(1.0, float(pose[3]))),
        ]
        changes["mesh_emissive"] = max(0.0, min(20.0, float(pose[4])))
    elif op == 2:
        changes["mesh_roughness"] = max(0.0, min(1.0, float(pose[1])))
        changes["mesh_metallic"] = max(0.0, min(1.0, float(pose[2])))
        changes["mesh_outline"] = max(0.0, min(4.0, float(pose[3])))
    elif op == 3:
        changes["text3d_size"] = max(1.0, min(512.0, float(pose[1])))
        changes["text3d_extrude"] = max(0.0, min(128.0, float(pose[2])))
        changes["text3d_bevel"] = max(0.0, min(16.0, float(pose[3])))
        fidx = int(round(pose[4]))
        if 0 <= fidx < len(custom_mesh.FONT_PRESETS):
            changes["text3d_font"] = custom_mesh.FONT_PRESETS[fidx]
    elif op in (4, 5):
        words = [int(pose[i]) & 0xFFFFFFFF for i in range(1, 7)]
        raw = b"".join(w.to_bytes(4, "little") for w in words).split(b"\0", 1)[0]
        chunk = raw.decode("utf-8", errors="ignore")
        if op == 4:
            changes["text3d_content"] = chunk
            if chunk.strip():
                changes["name"] = chunk.strip()[:32]
        else:
            existing = str(objects[index].text3d_content or "")
            combined = (existing + chunk)[:175]
            changes["text3d_content"] = combined
    app.project = picks.set_properties(app.project, index, **changes)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, f"mesh_look:{op}"))


def _scene_select(app, event, publish):
    app._scene_selected = picks.select(app.project, _scene_index(event))
    refresh = getattr(app, "_refresh_objects", None)
    if callable(refresh):
        refresh()
    publish()


def _scene_delete(app, event, publish):
    index = _scene_index(event)
    app.project = picks.remove(app.project, index)
    app._scene_selected = picks.select(app.project, index)
    _scene_changed(app, publish, "Removed the placed object.")


def _shown_move_project(app, project, index):
    timeline = getattr(project, "anim_timeline", None) or {}
    if not timeline:
        return project
    objects = list(getattr(project, "objects", None) or ())
    if not 0 <= index < len(objects):
        return project
    obj = objects[index]
    uid = int(getattr(obj, "uid", 0) or 0)
    if not uid or not anim_timeline.has_track(timeline, "moves", uid):
        return project
    shown = anim_timeline.evaluate_move(timeline, uid, _anim_playhead(app))
    if shown is None:
        return project
    updates = {
        "position": list(shown["position"]),
        "angles": list(shown["angles"]),
        "scale": float(shown["scale"]),
        "visible": bool(shown.get("visible", obj.visible)),
    }
    if getattr(obj, "is_light", False) or getattr(obj, "is_plume", False) \
            or getattr(obj, "is_fog_volume", False):
        for field in ("intensity", "radius", "inner_cone", "outer_cone", "softness"):
            if field in shown:
                updates[field] = float(shown[field])
        if "color" in shown:
            updates["color"] = list(shown["color"])
    objects[index] = replace(obj, **updates)
    return replace(project, objects=objects)


def _scene_transform(app, event, publish):
    index = _scene_index(event)
    pose = event.get("pose") or ()
    if len(pose) < 7 or any(isinstance(pose[i], bool) or not isinstance(pose[i], (int, float))
                            or not math.isfinite(pose[i]) for i in range(7)):
        raise ValueError("Scene sandbox transform is invalid")
    base = _shown_move_project(app, app.project, index)
    _commit_edit(app, picks.set_transform(
        base, index, position=[pose[0], pose[1], pose[2]],
        angles=[pose[3], pose[4], pose[5]], scale=pose[6]), index, move=True)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, "transform"))


def _scene_pose_values(event, count):
    pose = event.get("pose") or ()
    if len(pose) < count:
        raise ValueError("Scene sandbox value is missing")
    values = []
    for index in range(count):
        value = pose[index]
        if isinstance(value, bool) or not isinstance(value, (int, float)) \
                or not math.isfinite(value):
            raise ValueError("Scene sandbox value is invalid")
        values.append(float(value))
    return values


def _scene_set(app, event, publish, *, kind, move=None, **changes):
    index = _scene_index(event)
    key_move = (kind in ("color", "intensity", "radius", "cone", "softness", "soft_reflection")
                if move is None else bool(move))
    base = _shown_move_project(app, app.project, index) if key_move else app.project
    _commit_edit(app, picks.set_properties(base, index, **changes), index, move=key_move)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, kind))


def _scene_set_light_type(app, event, publish):
    from . import light_mount_wire
    from .object_library import LIGHT_TYPES
    index = _scene_index(event)
    value = _scene_pose_values(event, 1)[0]
    if value != int(value) or not 0 <= int(value) < len(LIGHT_TYPES):
        raise ValueError("Choose a light type from the library")
    new_type = LIGHT_TYPES[int(value)]
    objects = list(getattr(app.project, "objects", None) or ())
    changes = {"light_type": new_type}
    if 0 <= index < len(objects) and getattr(objects[index], "is_light", False):
        cur = objects[index]
        # Lossless switch: preserve uid, position, angles, mount/lock/haze,
        # and Anim timeline move keys while rescaling intensity between
        # Local (spot/omni/barn) and Parallel (directional/ortho) types.
        changes["intensity"] = light_mount_wire.lossless_light_type_intensity(
            cur.intensity, cur.light_type, new_type)
    app.project = picks.set_properties(app.project, index, **changes)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, "light_type"))


def _scene_sandbox_light_mount(app, event, publish):
    from . import light_mount_wire as lmw
    raw_uid = event.get("value")
    if (isinstance(raw_uid, bool) or not isinstance(raw_uid, (int, float))
            or not math.isfinite(raw_uid) or raw_uid != int(raw_uid) or int(raw_uid) <= 0):
        raise ValueError("Light mount requires a valid light uid.")
    uid = int(raw_uid)
    objects = list(getattr(app.project, "objects", None) or ())
    index = next((i for i, o in enumerate(objects) if getattr(o, "uid", 0) == uid), -1)
    if index < 0 or not getattr(objects[index], "is_light", False):
        raise ValueError("Choose a placed light first.")
    pose = _scene_pose_values(event, 7)
    op = int(pose[0])
    if pose[0] != op or not 0 <= op <= 5:
        raise ValueError("Unknown light mount operation.")
    changes = {}
    if op == 0:
        mode = int(pose[1])
        if pose[1] != mode or not 0 <= mode < len(lmw.MOUNT_MODES):
            raise ValueError("Unknown light mount mode.")
        anchor = int(pose[3])
        if pose[3] != anchor or not 0 <= anchor < len(lmw.ANCHOR_POINTS):
            raise ValueError("Unknown light mount anchor.")
        changes = {
            "mount_mode": lmw.MOUNT_MODES[mode],
            "mount_target_uid": max(0, int(pose[2])) & 0xFFFFFFFF,
            "mount_anchor": lmw.ANCHOR_POINTS[anchor],
        }
    elif op == 1:
        changes = {
            "mount_offset": [
                max(-lmw.MAX_OFFSET, min(lmw.MAX_OFFSET, float(pose[1]))),
                max(-lmw.MAX_OFFSET, min(lmw.MAX_OFFSET, float(pose[2]))),
                max(-lmw.MAX_OFFSET, min(lmw.MAX_OFFSET, float(pose[3]))),
            ],
        }
    elif op == 2:
        changes = {
            "orbit_speed_deg": max(-lmw.MAX_ORBIT_SPEED, min(lmw.MAX_ORBIT_SPEED, float(pose[1]))),
            "mount_lag": max(0.0, min(lmw.MAX_LAG_SECONDS, float(pose[2]))),
        }
    elif op == 3:
        lock_mode = int(pose[1])
        if pose[1] != lock_mode or lock_mode not in (0, 1):
            raise ValueError("Light lock-on mode must be off or target.")
        anchor = int(pose[3])
        if pose[3] != anchor or not 0 <= anchor < len(lmw.ANCHOR_POINTS):
            raise ValueError("Unknown light lock-on anchor.")
        changes = {
            "lock_on_mode": lmw.LOCK_ON_MODES[lock_mode],
            "lock_target_uid": max(0, int(pose[2])) & 0xFFFFFFFF,
            "lock_anchor": lmw.ANCHOR_POINTS[anchor],
        }
    elif op == 4:
        iso_mode = int(pose[1])
        if pose[1] != iso_mode or not 0 <= iso_mode < len(lmw.ISOLATION_MODES):
            raise ValueError("Unknown hero isolation mode.")
        iso_uid = max(0, int(pose[2])) & 0xFFFFFFFF
        if lmw.ISOLATION_MODES[iso_mode] != "specific_hero":
            iso_uid = 0
        changes = {
            "isolation_mode": lmw.ISOLATION_MODES[iso_mode],
            "isolation_target_uid": iso_uid,
        }
    elif op == 5:
        changes = {
            "beam_haze": bool(int(pose[1]) != 0),
            "beam_haze_intensity": max(lmw.MIN_HAZE_INTENSITY,
                                       min(lmw.MAX_HAZE_INTENSITY, float(pose[2]))),
            "beam_haze_g": max(lmw.MIN_HAZE_G,
                               min(lmw.MAX_HAZE_G, float(pose[3]))),
            "beam_haze_falloff": max(lmw.MIN_HAZE_FALLOFF,
                                     min(lmw.MAX_HAZE_FALLOFF, float(pose[4]))),
        }
    app.project = picks.set_properties(app.project, index, **changes)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, f"light_mount_{op}"))


def _scene_set_color(app, event, publish):
    _scene_set(app, event, publish, kind="color", color=_scene_pose_values(event, 3))


def _scene_set_intensity(app, event, publish):
    _scene_set(app, event, publish, kind="intensity", intensity=_scene_pose_values(event, 1)[0])


def _scene_set_radius(app, event, publish):
    _scene_set(app, event, publish, kind="radius", radius=_scene_pose_values(event, 1)[0])


def _scene_set_softness(app, event, publish):
    from .object_model import LUMINAIRE_SCALE_MAX, LUMINAIRE_SCALE_MIN
    pose = event.get("pose")
    count = len(pose) if isinstance(pose, (list, tuple)) else 0
    if count >= 5 and _scene_pose_values(event, 5)[4]:
        preset_val = _scene_pose_values(event, 5)[4]
        index = _scene_index(event)
        objects = list(getattr(app.project, "objects", None) or ())
        if 0 <= index < len(objects) and getattr(objects[index], "is_fog_volume", False):
            _scene_fog_preset(app, event, publish, preset_val)
        else:
            _scene_plume_preset(app, event, publish, preset_val)
        return
    if count == 1:
        value, intensity = _scene_pose_values(event, 1)[0], 0.0
        soft_y, luminaire = -1.0, 0.0
    elif count < 4:
        value, intensity = _scene_pose_values(event, 2)
        soft_y, luminaire = -1.0, 0.0
    else:
        value, intensity, soft_y, luminaire = _scene_pose_values(event, 4)
    if not 0.0 <= value <= 1.0:
        raise ValueError("Light softness must be between 0 and 100 %")
    if not (soft_y == -1.0 or 0.0 <= soft_y <= 1.0) \
            or not (luminaire == 0.0 or LUMINAIRE_SCALE_MIN <= luminaire <= LUMINAIRE_SCALE_MAX):
        raise ValueError("Light barn softness or luminaire scale is out of range")
    changes = {"softness": round(value, 4) + 0.0}
    index = _scene_index(event)
    objects = list(getattr(app.project, "objects", None) or ())
    if 0 <= index < len(objects) and getattr(objects[index], "is_fog_volume", False):
        if soft_y >= 0.0:
            changes["fog_height_falloff"] = round(soft_y, 4) + 0.0
    elif luminaire:
        changes["soft_y"] = None if soft_y == -1.0 else round(soft_y, 4) + 0.0
        changes["luminaire_scale"] = round(luminaire, 4) + 0.0
    if intensity:
        from .object_model import INTENSITY_MAX, INTENSITY_MIN
        if not INTENSITY_MIN <= intensity <= INTENSITY_MAX:
            raise ValueError("Light intensity is out of range")
        changes["intensity"] = round(intensity, 4) + 0.0
    _scene_set(app, event, publish, kind="soft_reflection" if intensity else "softness", **changes)


SCENE_PLUME_PRESET_COUNT = 4


def _scene_plume_preset(app, event, publish, value):
    if value != int(value) or not 1 <= int(value) <= len(picks.PLUME_PRESET_IDS):
        raise ValueError("Choose a plume preset")
    index = _scene_index(event)
    objects = list(getattr(app.project, "objects", None) or ())
    if not (0 <= index < len(objects) and objects[index].is_plume):
        raise ValueError("Presets apply to a volumetric plume")
    preset = picks.PLUME_PRESET_IDS[int(value) - 1]
    _scene_set(app, event, publish, kind="plume_preset", move=True,
               **picks.plume_preset_changes(preset))


def _scene_fog_preset(app, event, publish, value):
    from . import fog_volumes, object_picker as picks
    if value != int(value) or not 1 <= int(value) <= len(fog_volumes.FOG_VOLUME_PRESET_IDS):
        raise ValueError("Choose a fog volume preset")
    index = _scene_index(event)
    objects = list(getattr(app.project, "objects", None) or ())
    if not (0 <= index < len(objects) and getattr(objects[index], "is_fog_volume", False)):
        raise ValueError("Presets apply to a localized fog volume")
    preset = fog_volumes.FOG_VOLUME_PRESET_IDS[int(value) - 1]
    _scene_set(app, event, publish, kind="fog_preset", move=True,
               **picks.fog_preset_changes(preset))


def _scene_set_cone(app, event, publish):
    inner, outer = _scene_pose_values(event, 2)
    _scene_set(app, event, publish, kind="cone", inner_cone=inner, outer_cone=outer)


def _live_camera_pose(app):
    def _extract(src):
        if not isinstance(src, dict):
            return None
        for key in ("applied_pose", "original_pose", "pose"):
            pose = src.get(key)
            if not pose or len(pose) < 6:
                continue
            vals = []
            ok = True
            for v in pose[:6]:
                if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v):
                    ok = False
                    break
                vals.append(float(v))
            if not ok:
                continue
            if key == "applied_pose" and all(v == 0.0 for v in vals) and src.get("original_pose"):
                continue
            return vals[:3], vals[3:6]
        return None

    controller = getattr(app, "controller", None)
    getter = getattr(controller, "_native_bridge", None)
    bridge = getter() if callable(getter) else getattr(controller, "native", None)
    if bridge is not None and hasattr(bridge, "status"):
        try:
            extracted = _extract(bridge.status())
            if extracted is not None:
                return extracted
        except Exception:
            pass
    return _extract(getattr(app, "_native_editor_status", None))


def _scene_set_flags(app, event, publish):
    from .object_wire import (SCENE_SANDBOX_ROW_FLAG_PLAYERS,
                              SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA,
                              SCENE_SANDBOX_ROW_FLAG_CUSTOM_MESH,
                              SCENE_SANDBOX_ROW_FLAG_NATURAL_FALLOFF,
                              SCENE_SANDBOX_ROW_FLAG_PLUME,
                              SCENE_SANDBOX_ROW_FLAG_RETIRED_LIGHT_MODE,
                              SCENE_SANDBOX_ROW_FLAG_RIG,
                              SCENE_SANDBOX_ROW_FLAG_SHADOWS,
                              SCENE_SANDBOX_ROW_FLAG_VISIBLE,
                              SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG)
    raw = _scene_pose_values(event, 1)[0]
    allowed = (0b1111 | SCENE_SANDBOX_ROW_FLAG_RIG | SCENE_SANDBOX_ROW_FLAG_RETIRED_LIGHT_MODE
               | SCENE_SANDBOX_ROW_FLAG_PLUME | SCENE_SANDBOX_ROW_FLAG_CUSTOM_MESH
               | SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG | SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA
               | SCENE_SANDBOX_ROW_FLAG_NATURAL_FALLOFF)
    if raw != int(raw) or int(raw) < 0 or int(raw) & ~allowed:
        raise ValueError("Unknown scene sandbox flags")
    flags = int(raw)
    visible = bool(flags & SCENE_SANDBOX_ROW_FLAG_VISIBLE)
    index = _scene_index(event)
    light_extras = {}
    objects = list(getattr(app.project, "objects", None) or ())
    if 0 <= index < len(objects) and objects[index].is_light:
        light_extras["volumetric_fog"] = bool(flags & SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG)
        light_extras["attach_camera"] = bool(flags & SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA)
        light_extras["natural_falloff"] = bool(flags & SCENE_SANDBOX_ROW_FLAG_NATURAL_FALLOFF)
    elif flags & (SCENE_SANDBOX_ROW_FLAG_VOLUMETRIC_FOG | SCENE_SANDBOX_ROW_FLAG_ATTACH_CAMERA
                  | SCENE_SANDBOX_ROW_FLAG_NATURAL_FALLOFF):
        raise ValueError("Only a light supports fog, camera-mount, or falloff flags")
    if flags & SCENE_SANDBOX_ROW_FLAG_PLUME and not (
            0 <= index < len(objects) and objects[index].is_plume):
        raise ValueError("Unknown scene sandbox flags")
    shown_proj = _shown_move_project(app, app.project, index)
    shown_objs = list(getattr(shown_proj, "objects", None) or ())
    visible_changed = (0 <= index < len(shown_objs)
                       and bool(shown_objs[index].visible) != visible)
    attach_changed = (
        "attach_camera" in light_extras and 0 <= index < len(shown_objs)
        and bool(shown_objs[index].attach_camera) != light_extras["attach_camera"]
    )
    if attach_changed:
        cam = _live_camera_pose(app)
        if cam is not None:
            cam_pos, cam_ang = cam
            src = shown_objs[index]
            if light_extras["attach_camera"]:
                new_pos, new_ang = picks.world_to_camera_local(
                    src.position, src.angles, cam_pos, cam_ang)
            else:
                new_pos, new_ang = picks.camera_local_to_world(
                    src.position, src.angles, cam_pos, cam_ang)
            updated = picks.set_transform(shown_proj, index, position=new_pos, angles=new_ang)
            updated = picks.set_properties(
                updated, index, visible=visible,
                cast_shadows=bool(flags & SCENE_SANDBOX_ROW_FLAG_SHADOWS),
                include_in_players=bool(flags & SCENE_SANDBOX_ROW_FLAG_PLAYERS), **light_extras)
            _commit_edit(app, updated, index, move=True)
            _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, "flags"))
            return
    _scene_set(app, event, publish, kind="flags", move=visible_changed,
               visible=visible,
               cast_shadows=bool(flags & SCENE_SANDBOX_ROW_FLAG_SHADOWS),
               include_in_players=bool(flags & SCENE_SANDBOX_ROW_FLAG_PLAYERS), **light_extras)


def _scene_set_model(app, event, publish):
    index = _scene_index(event)
    values = _scene_pose_values(event, 1)
    catalog_id = values[0]
    if catalog_id != int(catalog_id):
        raise ValueError("Choose a model from the stock catalog")
    row = _scene_catalog(app).by_id(int(catalog_id))
    current = picks.objects(app.project)
    uid = current[index].uid if 0 <= index < len(current) else 0
    app.project = picks.set_model(app.project, index, row.model, name=row.name)
    if uid:
        updated = picks.objects(app.project)
        app._scene_selected = next((i for i, obj in enumerate(updated) if obj.uid == uid), -1)
    _scene_changed(app, publish, f"Changed the prop to {row.name}.")


def _scene_request_thumbnail(app, event, publish):
    from .vpk_models import default_cache_dir
    catalog = _scene_catalog(app)
    row = catalog.by_id(_scene_index(event))
    vpk_thumbnails.shared_queue(cache_dir=default_cache_dir(),
                                vpk_path=catalog.vpk).submit(row.model, row.category)
    publish()


def _scene_prewarm(app, event, publish):
    from .vpk_models import default_cache_dir
    if event.get("value") not in (0, 0.0):
        raise ValueError("Invalid scene sandbox prewarm request")
    catalog = _scene_catalog(app)
    cache = default_cache_dir()
    vpk_thumbnails.request_thumbnails(catalog.favorites(), cache_dir=cache,
                                      vpk_path=catalog.vpk)
    queue = vpk_thumbnails.shared_queue(cache_dir=cache, vpk_path=catalog.vpk)
    for light_type in vpk_thumbnails.LIGHT_TYPES:
        queue.submit_light(light_type)
    app._vpk_thumbs_warmed = True
    publish()


def _scene_duplicate(app, event, publish):
    index = _scene_index(event)
    app.project = picks.duplicate(app.project, index)
    app._scene_selected = len(app.project.objects) - 1
    clone = app.project.objects[-1]
    label = clone.name or "the placed object"
    _scene_changed(app, publish, f"Duplicated {label}.")


def _scene_clear_all(app, event, publish):
    if event.get("value") not in (0, 0.0):
        raise ValueError("Invalid scene sandbox clear request")
    count = len(getattr(app.project, "objects", None) or ())
    if not count:
        app.status_text.set("There are no placed objects to clear.")
        publish()
        return
    app.project = picks.clear_objects(app.project)
    app._scene_selected = -1
    noun = "object" if count == 1 else "objects"
    _scene_changed(app, publish, f"Cleared {count} placed {noun}.")


def _scene_toggle_favorite(app, event, publish):
    from . import vpk_models, vpk_thumbnails
    cache = vpk_models.default_cache_dir()
    catalog = _scene_catalog(app)
    row = catalog.by_id(_scene_index(event))
    favorite = vpk_models.toggle_favorite(row.model, cache_dir=cache)
    updated = vpk_models.apply_user_favorites(catalog, cache)
    if hasattr(app, "_vpk_catalog"):
        app._vpk_catalog = updated
    if favorite:
        vpk_thumbnails.shared_queue(cache_dir=cache, vpk_path=updated.vpk).submit(
            row.model, row.category)
    # A favorite-only change is not part of the rows' transform signature. Drop
    # the publication cache so editor_session.configure republishes the sandbox
    # block with a fresh sequence; native then re-reads vpk_models.idx.
    app._native_sandbox_bridge = None
    app._native_sandbox_cache = None
    changed = getattr(app, "_scene_favorites_changed", None)
    if callable(changed):
        changed(row, favorite)
    app.status_text.set(f"{row.name} is {'now a favorite' if favorite else 'no longer a favorite'}.")
    publish()


def _scene_focus_camera(app, event, publish):
    index = _scene_index(event)
    objects = list(getattr(app.project, "objects", None) or ())
    if not 0 <= index < len(objects):
        raise ValueError("Choose a placed object first")
    if getattr(app, "playing", False) or getattr(app, "preview_attach", False) \
            or getattr(app.controller, "_follow_active", False) is True:
        raise ValueError("Pause the replay and detach the camera before focusing the camera.")
    status = app.controller.status()
    video = getattr(app, "video_export", None)
    recording = video.status().get("state") if video is not None else None
    if status.get("playing") or recording in ACTIVE_STATES:
        raise ValueError("Pause the replay and finish recording before focusing the camera.")
    target = objects[index]
    by_uid = {obj.uid: obj for obj in objects if obj.uid}
    steps = 0
    while target.attach_uid and steps < len(objects):
        parent = by_uid.get(target.attach_uid)
        if parent is None:
            break
        target = parent
        steps += 1
    anim = _anim_of(app)
    if target.uid and anim.get("moves"):
        playhead = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
        moved = anim_timeline.evaluate_move(anim, target.uid, playhead)
        if moved is not None:
            from dataclasses import replace
            target = replace(target, position=list(moved["position"]),
                             angles=list(moved["angles"]), scale=float(moved["scale"]))
    raw_pose = event.get("pose")
    if isinstance(raw_pose, (list, tuple)) and len(raw_pose) >= 3:
        try:
            offset = tuple(float(raw_pose[i]) for i in range(3))
        except (TypeError, ValueError):
            offset = (0.0, 0.0, 0.0)
        if all(math.isfinite(v) for v in offset) and any(v != 0.0 for v in offset):
            from dataclasses import replace
            target = replace(target, position=tuple(
                float(target.position[i]) + offset[i] for i in range(3)))
    pose = picks.focus_pose(target)
    project = app.project
    shot_time = float(_value(app, "shot_time", 0) or 0)
    label = objects[index].name or "the placed object"

    def complete(_frame):
        app.status_text.set(f"Camera focused on {label}.")
        publish()

    if not app._submit("Focusing camera",
                       lambda: app.controller.focus_paused_camera(project, shot_time, pose),
                       complete):
        publish()


def _scene_aim_from_camera(app, event, publish):
    index = _scene_index(event)
    position = _scene_pose_values(event, 6)
    base = _shown_move_project(app, app.project, index)
    _commit_edit(app, picks.aim_from_camera(base, index, position[:3], position[3:6]),
                 index, move=True)
    label = app.project.objects[index].name or "the placed object"
    _scene_changed(app, publish, f"Aimed {label} from the camera.")


def _scene_rig_key(value, *, allow_zero=False):
    if value != int(value):
        raise ValueError("Choose a bone from the list")
    key = int(value)
    if allow_zero and key == 0:
        return 0
    if not rig_pose.BONE_KEY_BIT <= key <= 0xFFFFFFFF:
        raise ValueError("Choose a bone from the list")
    return key


def _preserve_bind_mode(previous, pose):
    validated = rig_pose.validate(pose)
    if (validated and rig_pose.preset_of(previous) == "bind"
            and rig_pose.preset_of(validated) == "bind"):
        return rig_pose.with_preset(validated, "bind")
    return validated


def _active_layer_of(app, uid: int) -> dict | None:
    timeline = _anim_of(app)
    for layer in timeline.get("layers") or ():
        if int(layer.get("uid", 0) or 0) == int(uid) and layer.get("active"):
            return layer
    return None


def _upsert_layer_pose_key(layer: dict, time_s: float, pose: dict, *, easing: str = "smooth") -> dict:
    t = round(max(0.0, min(anim_timeline.DURATION_MAX, float(time_s))), 4) + 0.0
    pkeys = list(layer.get("pose_keys") or [])
    clean_pose = anim_timeline.pose_layers(pose)
    for i, existing in enumerate(pkeys):
        if abs(float(existing["time_s"]) - t) < anim_timeline.SAME_TIME:
            updated = dict(existing)
            updated["time_s"] = t
            updated["pose"] = clean_pose
            pkeys[i] = updated
            break
    else:
        pkeys.append({
            "key_id": anim_layers.next_key_id(layer),
            "time_s": t,
            "easing": easing if easing in anim_timeline.EASINGS else "smooth",
            "pose": clean_pose,
        })
    pkeys.sort(key=lambda k: (float(k["time_s"]), int(k["key_id"])))
    layer["pose_keys"] = pkeys
    return layer


def _commit_active_layer_edit(app, index: int, edit_fn, *, publish, message=None,
                              merge_key=None) -> bool:
    """If the character at ``index`` has an active animation layer, route the
    rig edit onto that layer's pose key at the current playhead time instead of
    overwriting Base. Refuses edits when the active layer is locked."""
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        return False
    target = current[index]
    uid = int(getattr(target, "uid", 0) or 0)
    if not uid or not getattr(target, "is_character", False):
        return False
    active = _active_layer_of(app, uid)
    if active is None:
        return False
    if active.get("locked"):
        raise ValueError(f"Layer '{active.get('name', 'Layer')}' is locked.")
    timeline = copy.deepcopy(_anim_of(app))
    layers = list(timeline.get("layers") or [])
    lid = int(active["layer_id"])
    layer = next((l for l in layers if int(l["layer_id"]) == lid and int(l["uid"]) == uid), None)
    if layer is None:
        return False
    playhead = _anim_playhead(app)
    cur_pose = anim_layers.evaluate_layer_pose(layer, playhead) or {}
    new_pose = edit_fn(cur_pose)
    if anim_timeline.pose_layers(new_pose) == anim_timeline.pose_layers(cur_pose) and any(
        abs(float(k["time_s"]) - playhead) < anim_timeline.SAME_TIME
        for k in (layer.get("pose_keys") or ())
    ):
        return True
    _upsert_layer_pose_key(layer, playhead, new_pose)
    timeline["layers"] = anim_layers.validate(layers)
    duration, loop = anim_timeline.settings(timeline)
    timeline["duration_s"] = max(duration, math.ceil(playhead - 1e-4)) if playhead > duration else duration
    timeline["loop"] = loop
    _anim_set(app, anim_timeline.validate(timeline))
    _scene_changed(app, publish, message, merge_key=merge_key)
    return True


def _scene_rig_control(app, event, publish):
    control, degrees = _scene_pose_values(event, 2)
    name = rig_pose.CONTROL_IDS[_req_int(control, "Choose a pose control", 0, len(rig_pose.CONTROL_IDS) - 1)]
    index, _current, target = _scene_target(app, event)
    if _commit_active_layer_edit(
        app, index, lambda p: rig_pose.with_control(p, name, degrees),
        publish=publish, merge_key=_scene_merge_key(app, index, f"rig:layer:{name}"),
    ):
        return
    shown = _shown_rig_pose(app, target)
    pose = _preserve_bind_mode(shown, rig_pose.with_control(shown, name, degrees))
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, f"rig:{name}"))


def _scene_rig_bone(app, event, publish):
    key, pitch, yaw, roll = _scene_pose_values(event, 4)
    key = _scene_rig_key(key)
    index, _current, target = _scene_target(app, event)
    if _commit_active_layer_edit(
        app, index, lambda p: rig_pose.with_bone(p, key, (pitch, yaw, roll)),
        publish=publish, merge_key=_scene_merge_key(app, index, f"rig:layer:{key:08x}"),
    ):
        return
    shown = _shown_rig_pose(app, target)
    pose = _preserve_bind_mode(shown, rig_pose.with_bone(shown, key, (pitch, yaw, roll)))
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    _scene_changed(app, publish, merge_key=_scene_merge_key(app, index, f"rig:{key:08x}"))


def _scene_rig_reset(app, event, publish):
    key = _scene_rig_key(_scene_pose_values(event, 1)[0], allow_zero=True)
    index, _current, target = _scene_target(app, event)
    shown = _shown_rig_pose(app, target)
    label = target.name or "the character"
    if key:
        pose, message = _preserve_bind_mode(shown, rig_pose.without_bone(shown, key)), f"Reset one bone of {label}."
    else:
        pose, message = _preserve_bind_mode(shown, rig_pose.reset_pose(shown)), f"Reset the pose of {label}."
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    _scene_changed(app, publish, message)


def _scene_rig_preset(app, event, publish):
    preset = rig_pose.PRESETS[_req_int(_scene_pose_values(event, 1)[0], "Choose Posed or Bind", 0, len(rig_pose.PRESETS) - 1)]
    index, _current, target = _scene_target(app, event)
    app.project = picks.set_rig_pose(app.project, index, rig_pose.with_preset(target.rig_pose, preset))
    label = target.name or "the character"
    _scene_changed(app, publish,
                   f"{label} shows its pose." if preset == rig_pose.POSED
                   else f"{label} previews its bind pose; the pose is kept.")


def _scene_clip_name(path):
    if not path:
        return "the clip"
    stem = path.rsplit("/", 1)[-1].split(".", 1)[0]
    return " ".join(word.capitalize() for word in stem.split("_") if word) or "the clip"


def _scene_clip_path(app, identity):
    try:
        catalog = _scene_catalog(app)
        vpk = getattr(catalog, "vpk", None)
        if not vpk:
            return None
        return vpk_models.clip_paths(vpk).get(identity)
    except (OSError, ValueError):
        return None


def _scene_rig_clip(app, event, publish):
    index = _scene_index(event)
    identity, time_s, speed, flags, merge = _scene_pose_values(event, 5)
    if identity != int(identity) or not 0 <= identity <= 0xFFFFFFFF:
        raise ValueError("Choose a clip from the list")
    if flags != int(flags) or not 0 <= flags <= 7 or merge not in (0, 1):
        raise ValueError("The clip settings are invalid")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    label = current[index].name or "the character"
    pose = current[index].rig_pose
    identity, flags = int(identity), int(flags)
    if not identity:
        if not rig_pose.clip_of(pose):
            return
        app.project = picks.set_rig_pose(
            app.project, index, _preserve_bind_mode(pose, rig_pose.with_clip(pose, None)))
        _scene_changed(app, publish, f"{label} stopped its clip.")
        return
    previous = rig_pose.clip_of(pose)
    clip = {"time": time_s, "speed": speed,
            "loop": bool(flags & rig_pose.CLIP_FLAG_LOOP),
            "in_place": bool(flags & rig_pose.CLIP_FLAG_IN_PLACE),
            "paused": bool(flags & rig_pose.CLIP_FLAG_PAUSED)}
    if previous.get("clip_id") == identity:
        path = previous.get("path")
    else:
        path = _scene_clip_path(app, identity)
    if path:
        clip["path"] = path
    else:
        clip["clip_id"] = identity
    base_pose = pose
    if not clip["paused"]:
        pose = rig_pose.without_leg_pins(pose)
    app.project = picks.set_rig_pose(
        app.project, index, _preserve_bind_mode(base_pose, rig_pose.with_clip(pose, clip)))
    _refresh_active_clip_events(app, only_uid=getattr(current[index], "uid", 0))
    message = None
    if previous.get("clip_id") != identity:
        message = f"{label} plays {_scene_clip_name(path)}."
    merge_key = _scene_merge_key(app, index, "rig:clip") if merge else None
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_rig_freeze(app, event, publish):
    index = _scene_index(event)
    token, slot, total, key, pitch, yaw, roll = _scene_pose_values(event, 7)
    if any(value != int(value) for value in (token, slot, total, key)) or token < 1 \
            or not 0 <= total <= rig_pose.MAX_BONES_PER_OBJECT:
        raise ValueError("The frozen pose is invalid")
    token, slot, total, key = int(token), int(slot), int(total), int(key)
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    uid = _scene_uid(app, index)
    pending = getattr(app, "_scene_rig_freeze_pending", None)
    if slot == 0:
        pending = {"index": index, "uid": uid, "token": token, "total": total, "bones": {}}
    elif not pending or (pending["index"], pending["uid"], pending["token"], pending["total"]) \
            != (index, uid, token, total) or len(pending["bones"]) != slot:
        app._scene_rig_freeze_pending = None
        raise ValueError("The frozen pose arrived out of order; freeze again")
    if total:
        if slot >= total:
            raise ValueError("The frozen pose is invalid")
        pending["bones"][rig_pose.key_text(_scene_rig_key(key))] = [pitch, yaw, roll]
    elif slot or key:
        raise ValueError("The frozen pose is invalid")
    if len(pending["bones"]) < total:
        app._scene_rig_freeze_pending = pending
        return
    app._scene_rig_freeze_pending = None
    shown = _shown_rig_pose(app, current[index])
    pose = _preserve_bind_mode(shown, rig_pose.frozen(shown, pending["bones"]))
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    label = current[index].name or "the character"
    count = len(pending["bones"])
    _scene_changed(app, publish,
                   f"Froze {label}'s clip frame into {count} bone{'s' if count != 1 else ''}.")


def _scene_rig_cloth(app, event, publish):
    index = _scene_index(event)
    flags, stiffness, damping, gravity, wind, merge = _scene_pose_values(event, 6)
    if flags != int(flags) or not 0 <= flags <= 7 or merge not in (0, 1):
        raise ValueError("The cloth settings are invalid")
    for name, value in (("stiffness", stiffness), ("damping", damping), ("gravity", gravity),
                        ("wind", wind)):
        low, high = rig_pose.CLOTH_RANGES[name]
        if not low <= value <= high:
            raise ValueError(f"Cloth {name} must be between {low:g} and {high:g}")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    shown = _shown_rig_pose(app, current[index])
    flags = int(flags)
    cloth = {"enabled": bool(flags & rig_pose.CLOTH_FLAG_ENABLED),
             "freeze": bool(flags & rig_pose.CLOTH_FLAG_FREEZE),
             "tails": bool(flags & rig_pose.CLOTH_FLAG_TAILS),
             "stiffness": stiffness, "damping": damping, "gravity": gravity, "wind": wind}
    previous = rig_pose.cloth_of(shown)
    pose = _preserve_bind_mode(shown, rig_pose.with_cloth(shown, cloth))
    if rig_pose.cloth_of(pose) == previous:
        return
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True,
                 cloth=True)
    label = current[index].name or "the character"
    updated = rig_pose.cloth_of(pose)
    message = None
    if updated["enabled"] != previous["enabled"]:
        message = f"Cloth simulation {'on' if updated['enabled'] else 'off'} for {label}."
    elif updated["freeze"] != previous["freeze"]:
        message = f"{'Froze' if updated['freeze'] else 'Released'} the drape of {label}."
    elif updated["tails"] != previous["tails"]:
        message = f"Tail physics {'on' if updated['tails'] else 'off'} for {label}."
    merge_key = _scene_merge_key(app, index, "rig:cloth") if merge else None
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_rig_detail(app, event, publish):
    index = _scene_index(event)
    values = _scene_pose_values(event, 7)
    if values[0] == SCENE_RIG_DETAIL_LOOK_TARGET:
        _scene_rig_look_target(app, index, values[1:], publish)
        return
    if values[0] in (SCENE_RIG_DETAIL_ROOT, SCENE_RIG_DETAIL_ROOT_MERGE):
        _scene_rig_root(app, index, values, publish)
        return
    group, low, high, merge, *rest = values
    if group == SCENE_RIG_DETAIL_FACE_LR:
        group_idx = rig_pose.DETAIL_GROUPS.index("face_lr")
    elif group == int(group) and 0 <= int(group) < len(rig_pose.DETAIL_GROUPS) and int(group) != SCENE_RIG_DETAIL_LOOK_TARGET:
        group_idx = int(group)
    else:
        raise ValueError("The hands, face, extras or expression settings are invalid")
    packed = (low, high)
    if merge not in (0, 1, 2) or (merge == 2 and group_idx not in (1, 3, 4)) or any(rest) \
            or any(v != int(v) or not 0 <= v < 1 << 32 for v in packed):
        raise ValueError("The hands, face, extras or expression settings are invalid")
    name = rig_pose.DETAIL_GROUPS[group_idx]
    values = [(int(word) >> (8 * at) & 0xFF) - rig_pose.DETAIL_BIAS
              for word in packed for at in range(4)]
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if _commit_active_layer_edit(
        app, index, lambda p: rig_pose.with_details(p, name, values),
        publish=publish,
        merge_key=_scene_merge_key(app, index, f"rig:layer:{name}") if merge == 1 else None,
    ):
        return
    shown = _shown_rig_pose(app, current[index])
    previous = rig_pose.details_of(shown, name)
    pose = _preserve_bind_mode(shown, rig_pose.with_details(shown, name, values))
    updated = rig_pose.details_of(pose, name)
    if updated == previous:
        return
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    label = current[index].name or "the character"
    message = None
    if merge == 2 and not updated:
        message = f"Reset the face of {label}."
    elif name == "face_expr" and updated.get("preset", "none") != previous.get("preset", "none"):
        preset = updated.get("preset", "none")
        if preset == "none":
            message = f"Cleared the expression of {label}."
        else:
            title = rig_pose.FACE_PRESET_LABELS[rig_pose.FACE_PRESETS.index(preset)]
            message = f"{title} expression on {label}."
    elif not updated:
        message = f"Reset the {'expression' if name == 'face_expr' else name} of {label}."
    elif bool(updated.get("look_at")) != bool(previous.get("look_at")):
        message = f"{label} {'looks at' if updated.get('look_at') else 'stops looking at'} the camera."
    if merge == 2:
        merge_key = _scene_merge_key(app, index, "rig:detail:face_reset")
    elif merge == 1:
        merge_key = _scene_merge_key(app, index, f"rig:detail:{name}")
    else:
        merge_key = None
    _scene_changed(app, publish, message, merge_key=merge_key)


SCENE_RIG_DETAIL_LOOK_TARGET = 4
SCENE_RIG_DETAIL_ROOT = 5
SCENE_RIG_DETAIL_ROOT_MERGE = 6
SCENE_RIG_DETAIL_FACE_LR = 7


def _scene_rig_root(app, index, values, publish):
    kind, x, y, z, pitch, yaw, roll = values
    if any(abs(v) > rig_pose.ROOT_POS_LIMIT for v in (x, y, z)) \
            or any(abs(v) > rig_pose.ROOT_ROT_LIMIT for v in (pitch, yaw, roll)):
        raise ValueError("The Root is out of range")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if not getattr(current[index], "is_character", False):
        raise ValueError("Only a character has a Root")
    merge = kind == SCENE_RIG_DETAIL_ROOT_MERGE
    if _commit_active_layer_edit(
        app, index, lambda p: rig_pose.with_root(p, (x, y, z), (pitch, yaw, roll)),
        publish=publish,
        merge_key=_scene_merge_key(app, index, "rig:layer:root") if merge else None,
    ):
        return
    shown = _shown_rig_pose(app, current[index])
    pose = _preserve_bind_mode(shown, rig_pose.with_root(shown, (x, y, z), (pitch, yaw, roll)))
    if rig_pose.root_of(pose) == rig_pose.root_of(shown):
        return
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    label = current[index].name or "the character"
    merge = kind == SCENE_RIG_DETAIL_ROOT_MERGE
    message = None
    if not merge and rig_pose.root_of(pose) == ([0.0] * 3, [0.0] * 3):
        message = f"Reset the Root of {label}."
    merge_key = _scene_merge_key(app, index, "rig:root") if merge else None
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_rig_look_target(app, index, values, publish):
    mode, first, y, z, merge, rest = values
    if mode not in (0, 1, 2) or merge not in (0, 1) or rest:
        raise ValueError("The look target is invalid")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    label = current[index].name or "the character"
    if mode == 0:
        if first or y or z:
            raise ValueError("The camera look target carries no values")
        target, message = None, f"{label} looks at the viewport camera."
    elif mode == 1:
        if first != int(first) or not 0 < first <= 0xFFFFFFFF or y or z:
            raise ValueError("The look target object is invalid")
        uid = int(first)
        found = next((obj for obj in current if obj.uid == uid), None)
        if found is None or uid == current[index].uid:
            raise ValueError("Choose another placed object to look at")
        target = {"mode": "object", "uid": uid}
        message = f"{label} looks at {found.name or 'the placed object'}."
    else:
        target = {"mode": "point", "pos": [round(first, 4) + 0.0, round(y, 4) + 0.0,
                                           round(z, 4) + 0.0]}
        message = None if merge else f"{label} looks at a world point."
    base = current[index].rig_pose
    pose = _preserve_bind_mode(base, rig_pose.with_look_target(base, target))
    if rig_pose.look_target_of(pose) == rig_pose.look_target_of(base):
        publish()
        return
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index)
    merge_key = _scene_merge_key(app, index, "rig:look_target") if merge else None
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_rig_ik(app, event, publish):
    """Limb IK of one character (``editor_wire.SANDBOX_IK_ACTIONS``).
    ``pose[6]`` is the undo mode: 0 is its own step (a toggle, a section
    Reset), 1 merges a drag or a slider into the previous drag step of the
    same character, and a whole number from 2 is a batch token: every event of
    one Pin feet or Off click carries the same token and so becomes exactly one
    step that never merges with an earlier or later edit."""
    index = _scene_index(event)
    op, a, b, c, d, e, merge = _scene_pose_values(event, 7)
    if op != int(op) or not 0 <= op <= 7 \
            or merge != int(merge) or not 0 <= merge <= 0x7FFFFFFF:
        raise ValueError("The limb IK settings are invalid")
    op = int(op)
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    pose = shown = _shown_rig_pose(app, current[index])
    label = current[index].name or "the character"
    message = None
    if op < len(rig_pose.IK_LIMBS):
        limb = rig_pose.IK_LIMBS[op]
        existing_ik = rig_pose.ik_of(pose)
        target_space = str((existing_ik.get(limb) or {}).get("target_space") or "model")
        target_limit = (
            rig_pose.IK_WORLD_TARGET_LIMIT
            if target_space == "world"
            else rig_pose.IK_TARGET_LIMIT
        )
        if e not in (0, 1) or abs(d) > rig_pose.IK_ROLL_LIMIT \
                or any(abs(v) > target_limit for v in (a, b, c)):
            raise ValueError("The limb IK settings are invalid")
        was = limb in existing_ik
        pose = rig_pose.with_ik_limb(pose, limb, (a, b, c) if e else None, d)
        if bool(e) != was:
            name = rig_pose.IK_LIMB_LABELS[op]
            message = f"{name} IK {'on' if e else 'off'} for {label}."
    elif op == rig_pose.IK_PELVIS_PART:
        if any((b, c, d, e)) or abs(a) > rig_pose.IK_PELVIS_LIMIT:
            raise ValueError("The pelvis height is invalid")
        pose = rig_pose.with_pelvis(pose, a)
    elif op == 5:
        if any((a, b, c, d, e)):
            raise ValueError("The limb IK reset is invalid")
        pose = rig_pose.without_ik(pose)
        message = f"Reset the limb IK of {label}."
    elif op == 7:
        if a not in (0, 1) or any((b, c, d, e)):
            raise ValueError("The leg stretch setting is invalid")
        pose = rig_pose.with_ik_stretch(pose, bool(a))
        message = f"Legs {'stretch' if a else 'lock to their limit'} for {label}."
    else:
        if e:
            raise ValueError("The baked bone is invalid")
        pose = rig_pose.with_bone(pose, _scene_rig_key(a), (b, c, d))
    if rig_pose.validate(pose) == rig_pose.validate(shown):
        return
    pose = _preserve_bind_mode(shown, pose)
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    merge = int(merge)
    if merge == 0:
        merge_key = None
    elif merge == 1:
        merge_key = _scene_merge_key(app, index, "rig:ik")
    else:
        merge_key = _scene_merge_key(app, index, f"rig:ik:batch:{merge}")
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_rig_face_pins(app, event, publish):
    """Atomic 14-Pin 3D Viewport Face Controls commit (Action 270 / C5-5).
    Applies up to 8 changed Detail channels across face / face_expr / face_lr
    in one ShotHistory Undo step."""
    index = _scene_index(event)
    values = _scene_pose_values(event, 7)
    if any(v != int(v) for v in values):
        raise ValueError("Face pin values must be whole numbers")
    count = int(values[4])
    reserved = int(values[5])
    merge = int(values[6])
    if not 1 <= count <= 8 or reserved != 0 or merge not in (0, 1, 2):
        raise ValueError("Face pin packet header is invalid")
    deltas: dict[int, int] = {}
    for i in range(count):
        word = int(values[i // 2])
        if not 0 <= word < (1 << 32):
            raise ValueError("Face pin packed word is out of range")
        pair = (word & 0xFFFF) if (i % 2 == 0) else ((word >> 16) & 0xFFFF)
        raw_id = pair & 0xFF
        raw_val = (pair >> 8) & 0xFF
        if not 1 <= raw_id <= len(rig_pose.DETAILS):
            raise ValueError("Face pin detail id is out of range")
        deltas[raw_id - 1] = raw_val - rig_pose.DETAIL_BIAS
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if _commit_active_layer_edit(
        app, index, lambda p: rig_pose.with_face_pin_deltas(p, deltas),
        publish=publish,
        merge_key=_scene_merge_key(app, index, "rig:layer:face_pins") if merge == 1 else None,
    ):
        return
    shown = _shown_rig_pose(app, current[index])
    pose = _preserve_bind_mode(shown, rig_pose.with_face_pin_deltas(shown, deltas))
    if rig_pose.validate(pose) == rig_pose.validate(shown):
        return
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    merge_key = _scene_merge_key(app, index, "rig:face_pins") if merge == 1 else None
    _scene_changed(app, publish, None, merge_key=merge_key)


def _scene_rig_ik_space(app, event, publish):
    """Visible IK Pole Diamonds (+-180 deg) & Zero-Pop Space Switching (Action 271 / C5-6).
    pose[0] packs op | (limb << 4) | (space << 8) | (merge << 12):
      op 0: set pole position (pose[1..3] = pole_xyz)
      op 1: clear pole back to Roll mode (pose[1] = roll)
      op 2: zero-pop switch target space (pose[1..3] = converted_xyz, pose[4] = uid, pose[5] = bone_key)
      op 3: zero-pop switch pole space (pose[1..3] = converted_xyz, pose[4] = uid, pose[5] = bone_key)
    """
    from . import stage_constraints
    index = _scene_index(event)
    header, x, y, z, ref_uid_f, ref_bone_f, reserved = _scene_pose_values(event, 7)
    if header != int(header) or header < 0 or reserved != 0:
        raise ValueError("IK pole/space header is invalid")
    bits = int(header)
    op = bits & 0xF
    limb_idx = (bits >> 4) & 0xF
    space_idx = (bits >> 8) & 0xF
    merge = (bits >> 12) & 0xF
    if op not in (0, 1, 2, 3) or not 0 <= limb_idx < len(rig_pose.IK_LIMBS) \
            or space_idx >= len(rig_pose.IK_SPACES) or merge not in (0, 1, 2):
        raise ValueError("IK pole/space command parameters are out of range")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    actor = current[index]
    shown = _shown_rig_pose(app, actor)
    limb = rig_pose.IK_LIMBS[limb_idx]
    label = actor.name or "the character"
    limb_label = rig_pose.IK_LIMB_LABELS[limb_idx]
    message = None
    if op == 0:
        pose = rig_pose.with_ik_pole(shown, limb, (x, y, z))
    elif op == 1:
        pose = rig_pose.with_ik_pole(shown, limb, None, roll=x)
        message = f"{limb_label} pole back to Roll mode for {label}."
    else:
        for_pole = op == 3
        space = rig_pose.IK_SPACES[space_idx]
        uid = 0
        bone = ""
        if space == "object":
            if ref_uid_f != int(ref_uid_f) or not 0 < int(ref_uid_f) <= 0xFFFFFFFF:
                raise ValueError("Choose a valid target object for IK Object space")
            uid = int(ref_uid_f)
            if uid == actor.uid or not any(getattr(o, "uid", 0) == uid for o in current):
                raise ValueError("IK Object space target must be another placed object")
            constraints = (_anim_of(app).get("constraints") or ())
            if stage_constraints.would_create_cycle(constraints, current, actor.uid, uid):
                raise ValueError("Cannot switch IK space: that target would create a dependency cycle.")
            if ref_bone_f:
                if ref_bone_f != int(ref_bone_f) or not (rig_pose.BONE_KEY_BIT < int(ref_bone_f) <= 0xFFFFFFFF):
                    raise ValueError("IK Object space bone key is invalid")
                bone = f"{int(ref_bone_f):08x}"
        pose = rig_pose.with_ik_space(
            shown, limb, for_pole=for_pole, space=space, uid=uid, bone=bone, point=(x, y, z)
        )
        what = "pole" if for_pole else "target"
        message = f"{limb_label} {what} space -> {space.title()} for {label}."
    if rig_pose.validate(pose) == rig_pose.validate(shown):
        return
    pose = _preserve_bind_mode(shown, pose)
    _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
    merge_key = _scene_merge_key(app, index, f"rig:ik_space:{limb_idx}") if merge == 1 else None
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_rig_mesh_groups(app, event, publish):
    index = _scene_index(event)
    op, low, high, *rest = _scene_pose_values(event, 7)
    if op not in (0, 1) or any(rest) \
            or any(v != int(v) or not 0 <= v < 1 << 32 for v in (low, high)) \
            or (op == 1 and (low or high)):
        raise ValueError("The bodygroup settings are invalid")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    pose = current[index].rig_pose
    mask = None if op == 1 else int(low) | int(high) << 32
    if rig_pose.mesh_mask_of(pose) == mask:
        return
    app.project = picks.set_rig_pose(
        app.project, index, _preserve_bind_mode(pose, rig_pose.with_mesh_mask(pose, mask)))
    label = current[index].name or "the character"
    message = f"Reset the bodygroups of {label}." if mask is None else None
    _scene_changed(app, publish, message)


def _scene_rig_prop(app, event, publish):
    """Hero extra prop (``editor_wire.SANDBOX_APPEARANCE_ACTIONS``): spawn
    entry ``pose[0]`` onto the character at ``value`` (its bone, its curated
    offset), or remove it when the character already holds it. One undo step
    either way."""
    from . import hero_props
    index = _scene_index(event)
    identity, *rest = _scene_pose_values(event, 7)
    if identity != int(identity) or not 0 <= identity < len(hero_props.HERO_PROPS) \
            or any(rest):
        raise ValueError("Choose a valid hero prop or weapon")
    identity = int(identity)
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    character = current[index]
    project, added = picks.toggle_hero_prop(app.project, index, identity)
    app.project = project
    updated = picks.objects(project)
    wanted_uid = character.uid or (index + 1)
    app._scene_selected = next((i for i, obj in enumerate(updated)
                                if obj.uid == wanted_uid),
                               index if 0 <= index < len(updated) else -1)
    label = character.name or "the character"
    prop = hero_props.HERO_PROPS[identity].label
    _scene_changed(app, publish,
                   f"{label} {'holds' if added else 'put away'} the {prop}.")


def _scene_attach(app, event, publish):
    """Prop attachment (``editor_wire.SANDBOX_ATTACH_ACTIONS``): attach the prop
    to a character's socket or any bone with its bone-local offset, or detach
    it at its baked world pose. One undo step either way; the prop stays
    selected."""
    index, op, parent, target = rig_pose.decode_attach_request(event.get("value"))
    values = _scene_pose_values(event, 7)
    position, angles, scale = values[0:3], values[3:6], values[6]
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed prop first")
    label = current[index].name or "the prop"
    if op == rig_pose.ATTACH_OP_DETACH:
        project = picks.detach(app.project, index, position=position, angles=angles,
                               scale=scale)
        message = f"Detached {label}."
    else:
        text = rig_pose.attach_target_text(target)
        project = picks.attach(app.project, index, parent, text, position=position,
                               angles=angles, scale=scale)
        holder = current[parent].name or "the character"
        where = text.replace("_", " ") if text in rig_pose.ATTACH_POINTS else "a bone"
        message = f"Attached {label} to {holder} ({where})."
    uid = current[index].uid
    before = sum(1 for key in _anim_of(app).get("moves", []) if uid and key["uid"] == uid)
    after = sum(1 for key in (getattr(project, "anim_timeline", None) or {}).get("moves", [])
                if uid and key["uid"] == uid)
    if after < before:
        cleared = before - after
        message = message[:-1] + (f"; cleared its {cleared} move "
                                  f"{'key' if cleared == 1 else 'keys'} from the old space.")
    app.project = project
    app._scene_selected = index
    _scene_changed(app, publish, message)


def _scene_add_three_point_rig(app, event, publish):
    index = _scene_index(event)
    preset, *rest = _scene_pose_values(event, 7)
    if preset != int(preset) or not 0 <= preset < len(picks.THREE_POINT_PRESETS) or any(rest):
        raise ValueError("Choose a 3-point rig mood")
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed character first")
    app.project = picks.add_three_point_rig(app.project, index, int(preset))
    app._scene_selected = index
    label = current[index].name or "the character"
    mood = picks.THREE_POINT_PRESETS[int(preset)][0]
    _scene_changed(app, publish, f"Added {mood} 3-point rig around {label}.")


def _scene_rig_target(app, event):
    index = _scene_index(event)
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    if not current[index].is_character:
        raise ValueError("Only a placed character can be posed")
    return index, current[index]


def _scene_rig_mirror(app, event, publish):
    if any(_scene_pose_values(event, 7)):
        raise ValueError("The mirror request is invalid")
    index, character = _scene_rig_target(app, event)
    shown = rig_pose.validate(_shown_rig_pose(app, character))
    mirrored = rig_pose.mirror_pose(shown)
    if mirrored == shown:
        return
    mirrored = _preserve_bind_mode(shown, mirrored)
    _commit_edit(app, picks.set_rig_pose(app.project, index, mirrored), index, pose=True)
    _scene_changed(app, publish, f"Mirrored the pose of {character.name or 'the character'}.")


def _scene_rig_pose_lib(app, event, publish):
    from . import pose_library
    op, identity, *rest = _scene_pose_values(event, 7)
    if op not in (0, 1, 2) or identity != int(identity)             or not 0 <= identity <= pose_library.MAX_POSE_ID or any(rest)             or (op == 1 and identity):
        raise ValueError("The Pose Library request is invalid")
    op, identity = int(op), int(identity)
    index, character = _scene_rig_target(app, event)
    label = character.name or "the character"
    if op == 0:
        entry = pose_library.get_pose(identity)
        shown = _shown_rig_pose(app, character)
        pose = _preserve_bind_mode(shown, pose_library.apply_layers(shown, entry["pose"]))
        _commit_edit(app, picks.set_rig_pose(app.project, index, pose), index, pose=True)
        _scene_changed(app, publish, f"Applied '{entry['name']}' to {label}.")
        return
    if op == 1:
        layers = pose_library.extract_layers(_shown_rig_pose(app, character))
        if not layers:
            app.status_text.set(f"Pose {label} first before saving to the library.")
            publish()
            return
        entry = pose_library.save_pose(pose_library.unique_name(f"{label} Pose"), layers)
        message = f"Saved '{entry['name']}' to Pose Library."
    else:
        entry = pose_library.delete_pose(identity)
        message = f"Removed '{entry['name']}' from Pose Library."
    app.status_text.set(message)
    publish()


def _cinema_uid(event, label):
    value = event.get("value")
    if isinstance(value, bool) or not isinstance(value, (int, float))             or not math.isfinite(value) or value != int(value) or not 0 <= value <= 0xFFFFFFFF:
        raise ValueError(f"Choose a {label} target")
    return int(value)


def _cinema_target(app, event, label):
    uid = _cinema_uid(event, label)
    if uid and not cinema.is_replay_hero_uid(uid) \
            and not any(obj.uid == uid for obj in picks.objects(app.project)):
        raise ValueError(f"The {label} target is not in the scene")
    return uid


def _cinema_anchor(value):
    if value != int(value) or not 0 <= value < len(cinema.ANCHORS):
        raise ValueError("Choose an anchor: Origin, Pelvis, Chest or Head")
    return cinema.ANCHORS[int(value)]


def _cinema_commit(app, publish, updated, message, gesture):
    current = getattr(app.project, "cinema", cinema.CINEMA_DEFAULT)
    updated.validate()
    if updated == current:
        publish()
        return
    app.project = replace(app.project, cinema=updated)
    _scene_changed(app, publish, message,
                   merge_key=(f"cinema:{gesture}" if gesture is not None else None))


def _set_framing_guide(app, event, publish):
    aspect, opacity, guides, social_safe, *rest = _scene_pose_values(event, 7)
    raw_value = event.get("value")
    if isinstance(raw_value, bool) or raw_value not in (0, 0.0) or any(rest)             or aspect != int(aspect) or not 0 <= aspect < len(cinema.ASPECT_PRESETS)             or opacity != int(opacity) or not 0 <= opacity <= 100             or guides != int(guides) or not 0 <= guides <= cinema.GUIDE_BITS             or social_safe != int(social_safe) or not 0 <= social_safe < len(cinema.SOCIAL_SAFE_PRESETS):
        raise ValueError("The viewport guide request is invalid")
    guide = cinema.FramingGuide(int(guides), int(aspect), int(opacity), int(social_safe))
    enabled = guide.active
    label = cinema.ASPECT_PRESETS[guide.aspect][0]
    message = (("Viewport guides on" + (f" ({label} matte)." if guide.aspect else "."))
               if enabled else "Viewport guides off.")
    if bool(app.app_settings.framing_grid_enabled) == enabled:
        app.framing_guide = guide
        app.status_text.set(message)
        publish()
        return

    def saved(_settings):
        app.framing_guide = guide
        app.status_text.set(message)
        publish()

    app._submit("Saving framing guide",
                lambda: app._commit_settings(framing_grid_enabled=enabled),
                saved)


def _set_camera_look_at(app, event, publish):
    anchor, weight, ox, oy, oz, *rest = _scene_pose_values(event, 7)
    if any(rest) or not cinema.WEIGHT_MIN <= weight <= cinema.WEIGHT_MAX             or any(abs(v) > cinema.OFFSET_LIMIT for v in (ox, oy, oz)):
        raise ValueError("The Look-At request is invalid")
    uid = _cinema_target(app, event, "Look-At")
    current = getattr(app.project, "cinema", cinema.CINEMA_DEFAULT)
    updated = replace(current, look_at_uid=uid, look_at_anchor=_cinema_anchor(anchor),
                      look_at_weight=round(weight, 4) + 0.0,
                      look_at_offset=(ox + 0.0, oy + 0.0, oz + 0.0))
    message = "Camera Look-At off." if not uid else "Camera looks at " + _cinema_name(app, uid) + "."
    _cinema_commit(app, publish, updated, message, "look_at")


def _set_camera_focus_target(app, event, publish):
    anchor, offset, smoothing, *rest = _scene_pose_values(event, 7)
    if any(rest) or not cinema.FOCUS_OFFSET_MIN <= offset <= cinema.FOCUS_OFFSET_MAX             or not cinema.SMOOTHING_MIN <= smoothing <= cinema.SMOOTHING_MAX:
        raise ValueError("The focus target request is invalid")
    uid = _cinema_target(app, event, "focus")
    current = getattr(app.project, "cinema", cinema.CINEMA_DEFAULT)
    updated = replace(current, focus_uid=uid, focus_anchor=_cinema_anchor(anchor),
                      focus_offset=round(offset, 3) + 0.0,
                      focus_smoothing=round(smoothing, 3) + 0.0)
    message = "Manual focus." if not uid else "Focus follows " + _cinema_name(app, uid) + "."
    _cinema_commit(app, publish, updated, message, "focus")


def _set_camera_shake(app, event, publish):
    value = event.get("value")
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) \
            or value != int(value):
        raise ValueError("The camera shake request is invalid")
    ival = int(value)
    if ival in (cinema.SHAKE_KEY_OP_ADD, cinema.SHAKE_KEY_OP_DELETE, cinema.SHAKE_KEY_OP_CLEAR):
        _set_camera_shake_key(app, ival - cinema.SHAKE_KEY_OP_ADD, event, publish)
        return
    intensity, speed, seed, *rest = _scene_pose_values(event, 7)
    if not 0 <= ival < len(cinema.SHAKE_PRESETS) or any(rest) \
            or not cinema.INTENSITY_MIN <= intensity <= cinema.INTENSITY_MAX \
            or not cinema.SPEED_MIN <= speed <= cinema.SPEED_MAX \
            or seed != int(seed) or not cinema.SEED_MIN <= seed <= cinema.SEED_MAX:
        raise ValueError("The camera shake request is invalid")
    preset = cinema.SHAKE_PRESETS[ival]
    current = getattr(app.project, "cinema", cinema.CINEMA_DEFAULT)
    updated = replace(current, shake_preset=preset, shake_intensity=round(intensity, 4) + 0.0,
                      shake_speed=round(speed, 4) + 0.0, shake_seed=int(seed))
    from . import editor_publication, phys_shake_wire as psw
    cur_phys = getattr(app.project, "physical_shake", psw.PHYSICAL_SHAKE_DEFAULT)
    if not isinstance(cur_phys, psw.PhysicalShakeConfig):
        cur_phys = psw.PHYSICAL_SHAKE_DEFAULT
    recipe = psw.physical_recipe(preset)
    synced_phys = replace(
        recipe,
        enabled=(preset != "off" and intensity > 0.0),
        amount=(round(intensity, 4) + 0.0 if preset != "off" else 0.0),
        seed=int(seed),
        apply_mask=cur_phys.apply_mask,
        knocks=cur_phys.knocks,
    ).validate()
    message = ("Camera shake off." if preset == "off"
               else f"Camera shake: {cinema.SHAKE_LABELS[preset]}.")
    updated.validate()
    if updated == current and synced_phys == cur_phys:
        publish()
        return
    app.project = replace(app.project, cinema=updated, physical_shake=synced_phys)
    _scene_changed(app, publish, message, merge_key="cinema:shake")
    editor_publication.publish_phys_shake(app, force=True)


def _set_camera_shake_key(app, op, event, publish):
    p = _scene_pose_values(event, 7)
    current = getattr(app.project, "cinema", cinema.CINEMA_DEFAULT)
    keys = list(current.shake_keys)
    if op == 0:
        t, intensity, speed, *rest = p
        if any(rest) or not 0.0 <= t <= cinema.SHAKE_KEY_TIME_MAX \
                or not cinema.INTENSITY_MIN <= intensity <= cinema.INTENSITY_MAX \
                or not cinema.SPEED_MIN <= speed <= cinema.SPEED_MAX:
            raise ValueError("The camera shake keyframe values are out of range")
        t = round(float(t), 2) + 0.0
        new_key = cinema.ShakeKey(t, round(float(intensity), 4) + 0.0,
                                  round(float(speed), 4) + 0.0).validate()
        replaced = False
        for i, existing in enumerate(keys):
            if abs(existing.time - t) <= 0.05:
                keys[i] = new_key
                replaced = True
                break
        if not replaced:
            if len(keys) >= cinema.MAX_SHAKE_KEYS:
                raise ValueError(f"At most {cinema.MAX_SHAKE_KEYS} camera shake keyframes are supported")
            keys.append(new_key)
        keys.sort(key=lambda k: k.time)
        deduped = []
        for k in keys:
            if deduped and abs(k.time - deduped[-1].time) < 1e-4:
                deduped[-1] = k
            else:
                deduped.append(k)
        updated = replace(current, shake_keys=tuple(deduped))
        message = f"Shake key at {t:.2f} s ({round(intensity * 100):.0f}%)."
    elif op == 1:
        idx, *rest = p
        if any(rest) or idx != int(idx) or not 0 <= int(idx) < len(keys):
            raise ValueError("The camera shake keyframe index is invalid")
        removed = keys.pop(int(idx))
        updated = replace(current, shake_keys=tuple(keys))
        message = f"Deleted shake key at {removed.time:.2f} s."
    else:
        if any(p):
            raise ValueError("The camera shake clear request is invalid")
        updated = replace(current, shake_keys=())
        message = "Cleared camera shake keyframes."
    _cinema_commit(app, publish, updated, message, None)


def _cinema_name(app, uid):
    if cinema.is_replay_hero_uid(uid):
        entity_index = cinema.replay_hero_entity_index(uid)
        roster = getattr(app, "attach_roster", None)
        players = roster.get("players", ()) if isinstance(roster, dict) else ()
        for entry in players:
            if isinstance(entry, dict) and entry.get("entity_index") == entity_index:
                label = str(entry.get("label") or entry.get("hero") or entry.get("name") or "")
                if not label:
                    model_path = str(entry.get("model_path") or "")
                    if model_path:
                        stem = model_path.replace("\\", "/").rsplit("/", 1)[-1].split(".", 1)[0]
                        label = stem.replace("_", " ").strip().title()
                if label:
                    return f"{label} ({entity_index})"
        return f"hero ({entity_index})"
    obj = next((obj for obj in picks.objects(app.project) if obj.uid == uid), None)
    return (obj.name if obj is not None and obj.name else "the object")


def _scene_rename(app, event, publish):
    index = _scene_index(event)
    values = _scene_pose_values(event, 7)
    if values[6] != 0.0:
        raise ValueError("The rename request is invalid")
    name = camera_cuts.decode_name(values[:6])
    current = picks.objects(app.project)
    if not 0 <= index < len(current):
        raise ValueError("Choose a placed object first")
    updated = picks.rename(app.project, index, name)
    app.project = updated
    _scene_changed(app, publish, f"Renamed to {name}.")


def _anim_of(app):
    return getattr(app.project, "anim_timeline", None) or anim_idle(app)


def anim_idle(app) -> dict:
    idle = getattr(app, "_anim_idle", None)
    return dict(idle) if isinstance(idle, dict) else {}


def _anim_playhead(app):
    duration, _loop = anim_timeline.settings(_anim_of(app))
    try:
        playhead = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
    except (TypeError, ValueError):
        playhead = 0.0
    return min(duration, max(0.0, playhead)) if math.isfinite(playhead) else 0.0


def _anim_set(app, timeline):
    app.project = replace(app.project, anim_timeline=timeline)


def _anim_needs_prune(timeline: dict, objects) -> bool:
    uids: set[int] = set()
    chars: set[int] = set()
    for obj in objects or ():
        uid = getattr(obj, "uid", 0) if not isinstance(obj, dict) else obj.get("uid", 0)
        if uid:
            uids.add(uid)
            is_char = obj.get("is_character", False) if isinstance(obj, dict) else getattr(obj, "is_character", False)
            if is_char:
                chars.add(uid)
    for item in timeline.get("clips", ()):
        if item.get("uid") not in chars:
            return True
    for item in timeline.get("poses", ()):
        if item.get("uid") not in chars:
            return True
    for item in timeline.get("moves", ()):
        if item.get("uid") not in uids:
            return True
    for cue in timeline.get("fx", ()):
        cuid = cue.get("uid", 0)
        if cuid:
            if cuid not in uids:
                return True
            if cue.get("anchor", "origin") != "origin" and cuid not in chars:
                return True
        cp_tracks = cue.get("cp_tracks")
        if cp_tracks:
            for tr in cp_tracks.values():
                tuid = tr.get("target_uid", 0)
                if tuid:
                    if tuid not in uids:
                        return True
                    if tr.get("target_anchor", "origin") != "origin" and tuid not in chars:
                        return True
    for con in timeline.get("constraints", ()):
        if con.get("slave_uid") not in uids:
            return True
        tuid = con.get("target_uid", 0)
        if tuid and tuid not in uids:
            return True
    for layer in timeline.get("layers", ()):
        if layer.get("uid") not in chars:
            return True
    for ds in timeline.get("dense_streams", ()):
        if ds.get("uid") not in chars:
            return True
    return False


def _anim_prune(app):
    timeline = getattr(getattr(app, "project", None), "anim_timeline", None)
    if not timeline:
        return
    if not _anim_needs_prune(timeline, app.project.objects):
        return
    pruned = anim_timeline.prune(timeline, app.project.objects)
    if pruned != timeline:
        _anim_set(app, pruned)


def _anim_autokey_on(app) -> bool:
    return bool(getattr(app, "_anim_autokey_enabled", False))


def _shown_rig_pose(app, obj, time_s=None):
    stored = getattr(obj, "rig_pose", None) or {}
    timeline = _anim_of(app)
    uid = int(getattr(obj, "uid", 0) or 0)
    if not timeline or not uid or not getattr(obj, "is_character", False):
        return stored
    playhead = _anim_playhead(app) if time_s is None else time_s
    layers = anim_timeline.evaluate_pose(timeline, uid, playhead)
    cloth = anim_timeline.evaluate_cloth(timeline, uid, playhead)
    if layers is None and cloth is None:
        return stored
    shown = {name: value for name, value in rig_pose.validate(stored).items()
             if layers is None or name not in anim_timeline.POSE_LAYERS}
    if layers is not None:
        shown.update(layers)
    if cloth is not None:
        shown = rig_pose.with_cloth(shown, cloth)
    return _preserve_bind_mode(stored, shown)


def _autokeyed(app, project, index, *, move=False, pose=False, cloth=False):
    timeline = getattr(project, "anim_timeline", None) or {}
    enabled = _anim_autokey_on(app)
    if not timeline and not enabled:
        return project
    if not timeline and enabled:
        timeline = anim_idle(app)
    try:
        obj = project.objects[index]
    except (AttributeError, IndexError, TypeError):
        return project
    uid = int(getattr(obj, "uid", 0) or 0)
    if not uid:
        return project
    playhead = _anim_playhead(app)
    if move and (enabled or anim_timeline.has_track(timeline, "moves", uid)):
        timeline, _key = anim_timeline.capture_move(timeline, uid, playhead, obj)
    if pose and getattr(obj, "is_character", False):
        if cloth:
            if enabled or anim_timeline.has_cloth_track(timeline, uid):
                timeline, _key = anim_timeline.capture_pose(
                    timeline, uid, playhead, obj.rig_pose, cloth=True)
        elif enabled or anim_timeline.has_track(timeline, "poses", uid):
            timeline, _key = anim_timeline.capture_pose(
                timeline, uid, playhead, obj.rig_pose, cloth=None)
    if timeline == (getattr(project, "anim_timeline", None) or {}):
        return project
    return replace(project, anim_timeline=timeline)


def _commit_edit(app, project, index, *, move=False, pose=False, cloth=False):
    app.project = _autokeyed(app, project, index, move=move, pose=pose, cloth=cloth)


def _anim_index(event, limit):
    value = event.get("value")
    if isinstance(value, bool) or not isinstance(value, (int, float)) \
            or value != int(value) or not 0 <= value < limit:
        raise ValueError("Choose a timeline item first")
    return int(value)


def _anim_label(app, uid):
    for obj in getattr(app.project, "objects", ()):
        if obj.uid == uid:
            return obj.name or "the object"
    return "the object"


def _selected_hero_actor(app, actor_uid=None):
    objects = list(getattr(app.project, "objects", None) or ())
    if actor_uid is not None:
        uid = int(actor_uid)
        for obj in objects:
            if int(getattr(obj, "uid", 0) or 0) == uid:
                return uid, str(getattr(obj, "model", "") or ""), obj.name or "the actor"
        raise ValueError("Selected actor is no longer in the Stage scene.")
    selected = int(getattr(app, "_scene_selected", -1))
    if 0 <= selected < len(objects):
        obj = objects[selected]
        if getattr(obj, "is_character", False):
            return int(obj.uid), str(getattr(obj, "model", "") or ""), obj.name or "the actor"
    for obj in objects:
        if getattr(obj, "is_character", False):
            return int(obj.uid), str(getattr(obj, "model", "") or ""), obj.name or "the actor"
    raise ValueError("Place or select a Stage hero actor before recording a live take.")


def _hero_id_from_model(model_hint: str) -> str:
    if not model_hint:
        return ""
    parts = model_hint.replace("\\", "/").split("/")
    for idx, part in enumerate(parts):
        if part in ("heroes_staging", "heroes_wip", "heroes") and idx + 1 < len(parts):
            return parts[idx + 1]
    return ""


def _actor_object_by_uid(app, uid: int):
    for obj in getattr(app.project, "objects", ()) or ():
        if int(getattr(obj, "uid", 0) or 0) == int(uid):
            return obj
    return None


def start_hero_take(app, actor_uid=None, *, publish=None, sample_hz=30.0,
                    hero_id="", sampler=None, enter_play_hero=True,
                    bake_mode="dense", capture_vfx=True):
    uid, model_hint, label = _selected_hero_actor(app, actor_uid)
    actor_obj = _actor_object_by_uid(app, uid)
    actor_pos = getattr(actor_obj, "position", None) if actor_obj is not None else None
    actor_ang = getattr(actor_obj, "angles", None) if actor_obj is not None else None
    start_s = _anim_playhead(app)
    resolved_hero = str(hero_id or "") or _hero_id_from_model(model_hint)
    app.controller.start_hero_take_recording(
        uid,
        start_time_s=start_s,
        hero_id=resolved_hero,
        model_path=model_hint,
        actor_position=actor_pos,
        actor_angles=actor_ang,
        sample_hz=sample_hz,
        sampler=sampler,
        enter_play_hero=enter_play_hero,
        bake_mode=bake_mode,
        capture_vfx=capture_vfx,
    )
    app.status_text.set(f"Recording live hero take for {label} from {start_s:.2f} s.")
    if callable(publish):
        publish()
    return uid


def _bake_captured_hero_take(app, *, uid, start_s, hero_id, samples, native_capture=None,
                             bake_mode=None, capture_vfx=None, publish=None,
                             cancel=False, available_clips=None, **bake_kwargs):
    from . import hero_take_recorder as htr
    pub = publish if callable(publish) else (lambda: None)
    has_native = (
        isinstance(native_capture, dict)
        and not native_capture.get("cancelled")
        and len(native_capture.get("frames") or ()) >= 2
    )
    if cancel or (not samples and not has_native) or uid <= 0:
        app.status_text.set(
            "Live hero take cancelled." if cancel else "Live hero take stopped (no samples captured)."
        )
        pub()
        return None
    label = _anim_label(app, uid)
    actor_obj = _actor_object_by_uid(app, uid)
    model_path = bake_kwargs.pop("model_path", None)
    if model_path is None and actor_obj is not None:
        model_path = str(getattr(actor_obj, "model", "") or "") or None
    if "scale" not in bake_kwargs and actor_obj is not None:
        raw_scale = getattr(actor_obj, "scale", 1.0)
        if isinstance(raw_scale, (int, float)) and not isinstance(raw_scale, bool) and math.isfinite(raw_scale):
            bake_kwargs["scale"] = float(raw_scale)
    if "visible" not in bake_kwargs and actor_obj is not None:
        bake_kwargs["visible"] = bool(getattr(actor_obj, "visible", True))
    is_char = bool(getattr(actor_obj, "is_character", True)) if actor_obj is not None else True
    opts_fn = getattr(app.controller, "hero_take_options", None)
    ctrl_opts = opts_fn() if callable(opts_fn) else {}
    resolved_mode = bake_mode or ctrl_opts.get("bake_mode", "dense")
    resolved_vfx = bool(ctrl_opts.get("capture_vfx", True)) if capture_vfx is None else bool(capture_vfx)

    if has_native and available_clips is None:
        updated, summary = htr.bake_native_live_take_to_timeline(
            _anim_of(app),
            uid,
            native_capture,
            start_time_s=start_s,
            bake_mode=resolved_mode,
            capture_vfx=resolved_vfx,
            scale=bake_kwargs.get("scale", 1.0),
            visible=bake_kwargs.get("visible", True),
            is_character=is_char,
        )
    else:
        vpk_path = bake_kwargs.pop("vpk_path", None)
        if available_clips is None and vpk_path is None:
            catalog = getattr(app, "_vpk_catalog", None)
            if catalog is None:
                try:
                    catalog = _scene_catalog(app)
                except Exception:
                    catalog = None
            if catalog is not None and getattr(catalog, "vpk", None):
                vpk_path = catalog.vpk
        updated, summary = htr.bake_hero_take_to_timeline(
            _anim_of(app),
            uid,
            samples,
            start_time_s=start_s,
            hero_id=hero_id,
            model_path=model_path,
            available_clips=available_clips,
            vpk_path=vpk_path,
            **bake_kwargs,
        )
    wrote_any = (
        summary.move_keys_written > 0
        or summary.clip_strips_written > 0
        or summary.pose_keys_written > 0
        or summary.dense_frames_written > 0
        or summary.fx_cues_written > 0
    )
    if wrote_any:
        if (actor_obj is not None and is_char
                and (summary.dense_frames_written > 0 or summary.pose_keys_written > 0)):
            # Ensure the actor sits in Posed mode on its idle base without a stale clip
            # or prior static bone/control offsets fighting the captured full-body take.
            existing_pose = dict(getattr(actor_obj, "rig_pose", None) or {})
            for stale in ("clip", "controls", "bones", "root_pos", "root_rot"):
                existing_pose.pop(stale, None)
            existing_pose["preset"] = rig_pose.POSED
            clean_pose = rig_pose.validate(existing_pose)
            objects = list(getattr(app.project, "objects", None) or ())
            for oi, obj in enumerate(objects):
                if int(getattr(obj, "uid", 0) or 0) == int(uid):
                    if callable(getattr(app.project, "validate", None)):
                        app.project = picks.set_rig_pose(app.project, oi, clean_pose)
                    else:
                        obj.rig_pose = clean_pose
                    break
        _anim_set(app, updated)
        app._anim_playhead = float(start_s)
        parts = [f"{summary.move_keys_written} move keys"]
        if summary.dense_frames_written > 0:
            parts.append(f"30 Hz full-body ({summary.dense_frames_written} frames)")
        elif summary.pose_keys_written > 0:
            parts.append(f"{summary.pose_keys_written} pose keys")
        elif summary.clip_strips_written > 0:
            parts.append(f"{summary.clip_strips_written} clip strips")
        if summary.fx_cues_written > 0:
            parts.append(f"{summary.fx_cues_written} ability/gun FX")
        msg = f"Baked live take onto {label}: " + ", ".join(parts) + "."
        _scene_changed(app, pub, msg)
    else:
        app.status_text.set(f"Live hero take for {label} produced no timeline tracks.")
        pub()
    return summary


def stop_and_bake_hero_take(app, *, publish=None, cancel=False, available_clips=None,
                            **bake_kwargs):
    recorder = app.controller.stage_hero_take_recorder()
    uid = recorder.actor_uid
    start_s = recorder.start_time_s
    hero_id = recorder.hero_id
    samples = app.controller.stop_hero_take_recording(cancel=cancel)
    consume = getattr(app.controller, "consume_native_live_take", None)
    native_capture = consume() if callable(consume) else None
    return _bake_captured_hero_take(
        app,
        uid=uid,
        start_s=start_s,
        hero_id=hero_id,
        samples=samples,
        native_capture=native_capture,
        publish=publish,
        cancel=cancel,
        available_clips=available_clips,
        **bake_kwargs,
    )


def settle_actor_ragdoll(
    app,
    actor_uid=None,
    *,
    time_s=None,
    surface=None,
    impulse=(0.0, 0.0, 0.0),
    angular_velocity=(0.0, 0.0, 0.0),
    config=None,
    easing=None,
    publish=None,
    apply_to_actor=True,
    write_move_key=True,
):
    """Run deterministic capsule-chain ragdoll settle on a Stage hero actor and
    commit the settled Pose + Move keyframes as a single Undo-safe step."""
    from . import anim_timeline, object_picker as picks, ragdoll_settle
    uid, _model_hint, label = _selected_hero_actor(app, actor_uid)
    objects = list(getattr(app.project, "objects", None) or ())
    actor_index = -1
    actor_obj = None
    for idx, obj in enumerate(objects):
        if int(getattr(obj, "uid", 0) or 0) == uid:
            actor_index = idx
            actor_obj = obj
            break
    if actor_obj is None or actor_index < 0:
        raise ValueError("Selected actor is no longer in the Stage scene.")

    target_time = _anim_playhead(app) if time_s is None else float(time_s)
    pos = getattr(actor_obj, "position", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
    angles = getattr(actor_obj, "angles", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
    origin = (float(pos[0]), float(pos[1]), float(pos[2]))
    yaw = float(angles[1]) if len(angles) >= 2 else 0.0
    scale = float(getattr(actor_obj, "scale", 1.0) or 1.0)
    visible = bool(getattr(actor_obj, "visible", True))
    base_pose = _shown_rig_pose(app, actor_obj, target_time)
    key_easing = anim_timeline.DEFAULT_EASING if easing is None else easing

    updated_timeline, result = ragdoll_settle.settle_ragdoll_to_timeline(
        _anim_of(app),
        uid,
        target_time,
        origin,
        yaw=yaw,
        surface=surface,
        impulse=impulse,
        angular_velocity=angular_velocity,
        config=config,
        easing=key_easing,
        base_pose=base_pose,
        actor_scale=scale,
        actor_visible=visible,
        write_move_key=write_move_key,
    )

    candidate = app.project
    if apply_to_actor:
        if getattr(actor_obj, "is_character", False):
            candidate = picks.set_rig_pose(candidate, actor_index, result.rig_pose_patch)
        if write_move_key:
            candidate = picks.set_transform(
                candidate,
                actor_index,
                position=list(result.root_position),
                angles=[0.0, result.root_yaw, 0.0],
                scale=scale,
            )
    app.project = replace(candidate, anim_timeline=updated_timeline)
    pub = publish if callable(publish) else (lambda: None)
    state_word = "settled" if result.settled else "captured"
    msg = (f"Ragdoll {state_word} for {label} at {target_time:.2f} s "
           f"({result.steps_run} steps, KE {result.final_kinetic_energy:.1f}).")
    _scene_changed(app, pub, msg)
    return result


def _stage_base_transforms(app, time_s=None) -> dict:
    timeline = _anim_of(app)
    t = _anim_playhead(app) if time_s is None else float(time_s)
    out = {}
    for obj in getattr(app.project, "objects", None) or ():
        uid = int(getattr(obj, "uid", 0) or 0)
        if not uid:
            continue
        move = anim_timeline.evaluate_move(timeline, uid, t)
        if move is not None:
            pos = list(move["position"])
            ang = list(move["angles"])
        else:
            raw_p = getattr(obj, "position", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
            raw_a = getattr(obj, "angles", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
            pos = [float(raw_p[0]), float(raw_p[1]), float(raw_p[2])]
            ang = [float(raw_a[0]), float(raw_a[1]), float(raw_a[2])]
        out[uid] = (pos, ang)
    return out


def add_stage_constraint(
    app,
    slave_uid,
    target_uid,
    *,
    kind="parent",
    target_anchor="origin",
    target_bone="",
    influence=1.0,
    maintain_offset=True,
    time_s=None,
    anchor_resolver=None,
    publish=None,
):
    timeline = _anim_of(app)
    existing = timeline.get("constraints", [])
    if stage_constraints.would_create_cycle(existing, picks.objects(app.project), int(slave_uid), int(target_uid)):
        raise ValueError("Cannot add constraint: that target would create a dependency cycle.")
    base = _stage_base_transforms(app, time_s=time_s) if maintain_offset else None
    updated, created = stage_constraints.add_constraint(
        existing,
        slave_uid=int(slave_uid),
        target_uid=int(target_uid),
        kind=kind,
        target_anchor=target_anchor,
        target_bone=target_bone,
        influence=influence,
        maintain_offset=maintain_offset,
        base_transforms=base,
        anchor_resolver=anchor_resolver,
    )
    _anim_set(app, anim_timeline.set_constraints(timeline, updated))
    pub = publish if callable(publish) else (lambda: None)
    _scene_changed(app, pub, f"Added {kind} constraint #{created['id']} on object {slave_uid}.")
    return created


def handoff_stage_prop(
    app,
    prop_uid,
    new_target_uid,
    *,
    time_s=None,
    new_target_anchor="hand_r",
    new_target_bone="",
    kind="parent",
    transition_s=0.0,
    anchor_resolver=None,
    publish=None,
):
    timeline = _anim_of(app)
    existing = timeline.get("constraints", [])
    if stage_constraints.would_create_cycle(existing, picks.objects(app.project), int(prop_uid), int(new_target_uid)):
        raise ValueError("Cannot hand off prop: that target would create a dependency cycle.")
    t = _anim_playhead(app) if time_s is None else float(time_s)
    base = _stage_base_transforms(app, time_s=t)
    updated, created = stage_constraints.handoff_prop_constraint(
        existing,
        prop_uid=int(prop_uid),
        new_target_uid=int(new_target_uid),
        time_s=t,
        base_transforms=base,
        new_target_anchor=new_target_anchor,
        new_target_bone=new_target_bone,
        kind=kind,
        transition_s=transition_s,
        anchor_resolver=anchor_resolver,
    )
    _anim_set(app, anim_timeline.set_constraints(timeline, updated))
    pub = publish if callable(publish) else (lambda: None)
    _scene_changed(app, pub, f"Handed off prop {prop_uid} to {new_target_uid} at {t:.2f} s.")
    return created


def bake_stage_constraints(
    app,
    slave_uid,
    *,
    t_start=0.0,
    t_end=None,
    fps=30.0,
    remove_constraints=False,
    easing="linear",
    anchor_resolver=None,
    publish=None,
):
    timeline = _anim_of(app)
    duration, _ = anim_timeline.settings(timeline)
    end_s = duration if t_end is None else float(t_end)
    template = None
    for obj in getattr(app.project, "objects", None) or ():
        if int(getattr(obj, "uid", 0) or 0) == int(slave_uid):
            template = anim_timeline.move_values(obj)
            break
    baked_tl, _updated_cons, keys_written = stage_constraints.bake_constraints_to_timeline(
        timeline,
        timeline.get("constraints", []),
        slave_uid=int(slave_uid),
        t_start=float(t_start),
        t_end=end_s,
        fps=float(fps),
        base_transforms_fn=lambda ts: _stage_base_transforms(app, time_s=ts),
        anchor_resolver=anchor_resolver,
        remove_constraints=remove_constraints,
        easing=easing,
        object_template=template,
    )
    _anim_set(app, baked_tl)
    pub = publish if callable(publish) else (lambda: None)
    _scene_changed(
        app, pub, f"Baked {keys_written} move keys for object {slave_uid} ({t_start:.2f}..{end_s:.2f} s)."
    )
    return keys_written


def _scene_anim_timeline(app, event, publish):
    op, value, *rest = _scene_pose_values(event, 7)
    raw_val = event.get("value", 0)
    if op in (4, 5):
        if any(rest) or isinstance(raw_val, bool) or not isinstance(raw_val, (int, float)) or raw_val != int(raw_val) or int(raw_val) <= 0:
            raise ValueError("Choose a valid actor for the live take stream")
        uid = int(raw_val)
        timeline = _anim_of(app)
        if not any(int(s.get("uid", 0)) == uid for s in (timeline.get("dense_streams") or ())):
            return
        if op == 4:
            _anim_set(app, anim_timeline.delete_dense_stream(timeline, uid))
            _scene_changed(app, publish, f"Removed live take of {_anim_label(app, uid)}.")
            return
        if not 0.0 <= value <= anim_timeline.DURATION_MAX:
            raise ValueError("Live take start must stay inside the timeline")
        _anim_set(app, anim_timeline.retime_dense_stream(timeline, uid, value))
        _scene_changed(app, publish, f"Moved live take of {_anim_label(app, uid)} to {value:.2f} s.")
        return
    if op not in (0, 1, 2, 3) or any(rest) or raw_val not in (0, 0.0):
        raise ValueError("The timeline settings are invalid")
    timeline = _anim_of(app)
    if op == 3:
        if value not in (0, 1):
            raise ValueError("Auto-Key must be on or off")
        if bool(value) == _anim_autokey_on(app):
            return
        app._anim_autokey_enabled = bool(value)
        app.status_text.set("Auto-Key on: edits key the object at the playhead."
                            if value else "Auto-Key off.")
        publish()
        return
    if op == 1:
        duration, _loop = anim_timeline.settings(timeline)
        if not -1e-4 <= value <= duration + 1e-4:
            raise ValueError("The playhead must stay inside the timeline")
        clamped = min(duration, max(0.0, value))
        app._anim_playhead = round(clamped, 4) + 0.0
        app._anim_playhead_epoch = (int(getattr(app, "_anim_playhead_epoch", 0) or 0) + 1) & 0xFFFFFFFF
        _refresh_active_clip_events(app)
        publish()
        return
    if op == 0:
        if not anim_timeline.DURATION_MIN <= value <= anim_timeline.DURATION_MAX:
            raise ValueError("The timeline lasts 1 to 300 seconds")
        updated = anim_timeline.set_duration(timeline, value)
        message = f"The timeline lasts {value:g} s."
    else:
        if value not in (0, 1):
            raise ValueError("Loop must be on or off")
        updated = anim_timeline.set_loop(timeline, bool(value))
        message = "The timeline loops." if value else "The timeline plays once."
    if not updated:
        idle = anim_idle(app)
        duration, loop = anim_timeline.settings(timeline)
        if op == 0:
            duration = round(value, 4) + 0.0
        else:
            loop = bool(value)
        app._anim_idle = {"duration_s": duration, "loop": loop}
        if op == 0:
            app._anim_playhead = min(_anim_playhead(app), duration)
        if app._anim_idle != idle:
            app.status_text.set(message)
        publish()
        return
    if updated == timeline:
        return
    _anim_set(app, updated)
    _scene_changed(app, publish, message)


def _anim_chain(app, event, publish, values):
    _op, a, length, blend, speed, flags, promote = values
    index = _anim_index(event, len(app.project.objects))
    obj = app.project.objects[index]
    if not obj.is_character:
        raise ValueError("Clip strips go on a character")
    if a != int(a) or not 0 < a <= 0xFFFFFFFF or flags != int(flags) \
            or not 0 <= flags <= 3 or not 0.0 <= blend <= anim_timeline.CHAIN_BLEND_MAX \
            or not anim_timeline.STRIP_MIN <= length <= anim_timeline.DURATION_MAX \
            or not (promote == 0 or anim_timeline.STRIP_MIN <= promote
                    <= anim_timeline.DURATION_MAX):
        raise ValueError("The clip chain is invalid")
    identity, flags = int(a), int(flags)
    timeline = _anim_of(app)
    label = obj.name or "The character"
    chained = True
    promoted = False
    active = rig_pose.clip_of(obj.rig_pose)
    playhead = _anim_playhead(app)
    if promote and active and not anim_timeline.chain_count(timeline, obj.uid):
        timeline, _strip = anim_timeline.chain_strip(
            timeline, obj.uid, active["clip_id"], promote, blend, path=active.get("path"),
            speed=active["speed"], loop=active["loop"], in_place=active["in_place"],
            at_time=playhead)
        promoted = True
        chained = active["clip_id"] != identity
    path = _scene_clip_path(app, identity)
    if chained:
        timeline, _strip = anim_timeline.chain_strip(
            timeline, obj.uid, identity, length, blend, path=path, speed=speed,
            loop=bool(flags & anim_timeline.STRIP_LOOP),
            in_place=bool(flags & anim_timeline.STRIP_IN_PLACE), at_time=playhead)
    stored = rig_pose.without_leg_pins(obj.rig_pose)
    if active:
        stored = rig_pose.with_clip(stored, None)
    if stored != rig_pose.validate(obj.rig_pose):
        app.project = picks.set_rig_pose(app.project, index, stored)
    _anim_set(app, timeline)
    count = anim_timeline.chain_count(timeline, obj.uid)
    _scene_changed(app, publish, f"{label} chains {_scene_clip_name(path)} "
                                 f"({count} clip{'s' if count != 1 else ''} in chain).")


def _anim_duplicate_after(app, event, publish, values):
    _op, blend, *rest = values
    if any(rest) or not 0.0 <= blend <= anim_timeline.CHAIN_BLEND_MAX:
        raise ValueError("The clip chain is invalid")
    timeline = _anim_of(app)
    source = timeline["clips"][_anim_index(event, len(timeline.get("clips", [])))]
    timeline, _strip = anim_timeline.chain_strip(
        timeline, source["uid"], source["clip_id"], source["duration_s"], blend,
        path=source.get("path"), trim_in=source["trim_in_s"], speed=source["speed"],
        loop=source["loop"], in_place=source["in_place"])
    _anim_set(app, timeline)
    count = anim_timeline.chain_count(timeline, source["uid"])
    _scene_changed(app, publish, f"{_anim_label(app, source['uid'])} chains another "
                                 f"{_scene_clip_name(source.get('path'))} ({count} clips in chain).")


def _anim_bake_strip_root_motion(app, publish, index):
    from . import anim_timeline, vpk_clip_events
    timeline = _anim_of(app)
    strips = timeline.get("clips", [])
    if not 0 <= index < len(strips):
        raise ValueError("Choose a clip strip first")
    strip = strips[index]
    obj = _stage_fx_target(app, int(strip["uid"]))
    path = strip.get("path") or _scene_clip_path(app, strip.get("clip_id"))
    archive = _stage_archive(app) if path else None
    if archive is None:
        raise ValueError("The stock Deadlock VPK is needed to read this clip's root motion")
    motion = vpk_clip_events.read_clip_root_motion(archive, path)
    if motion is None or not motion.has_root_motion:
        raise ValueError("This clip has no root motion to bake")

    def _sample(clip_time_s, loop):
        return vpk_clip_events.sample_clip_root_motion(motion, clip_time_s, loop=loop)

    updated, written = anim_timeline.bake_strip_root_motion_to_moves(
        timeline, index,
        list(getattr(obj, "position", (0.0, 0.0, 0.0))),
        list(getattr(obj, "angles", (0.0, 0.0, 0.0))),
        float(getattr(obj, "scale", 1.0) or 1.0),
        _sample,
    )
    _anim_set(app, updated)
    label = obj.name or "Character"
    _scene_changed(
        app, publish,
        f"Baked {written} Move keys for {label} (set In place) — edit in Curves -> Move.",
    )


def _scene_anim_clip(app, event, publish):
    values = _scene_pose_values(event, 7)
    op, a, b, c, d, e, merge = values
    if op == 3:
        _anim_chain(app, event, publish, values)
        return
    if op == 4:
        _anim_duplicate_after(app, event, publish, values)
        return
    timeline = _anim_of(app)
    if op == 0:
        index = _anim_index(event, len(app.project.objects))
        obj = app.project.objects[index]
        if not obj.is_character:
            raise ValueError("Clip strips go on a character")
        if a != int(a) or not 0 < a <= 0xFFFFFFFF or e != int(e) or merge:
            raise ValueError("The clip strip is invalid")
        sflags = anim_timeline.decode_strip_flags(int(e))
        identity = int(a)
        path = _scene_clip_path(app, identity)
        timeline, _strip = anim_timeline.add_strip(
            timeline, obj.uid, identity, b, max(anim_timeline.STRIP_MIN, c), path=path,
            speed=d, loop=sflags["loop"], in_place=sflags["in_place"],
            mask=sflags["mask"], additive=sflags["additive"], weight=sflags["weight"])
        stored = (rig_pose.without_leg_pins(obj.rig_pose)
                  if anim_timeline.strip_drives_legs(sflags["mask"])
                  else rig_pose.validate(obj.rig_pose))
        if rig_pose.clip_of(stored):
            stored = rig_pose.with_clip(stored, None)
        if stored != rig_pose.validate(obj.rig_pose):
            app.project = picks.set_rig_pose(app.project, index, stored)
        _anim_set(app, timeline)
        _scene_changed(app, publish, f"{obj.name or 'The character'} plays "
                                     f"{_scene_clip_name(path)} at {b:.2f} s.")
        return
    index = _anim_index(event, len(timeline.get("clips", [])))
    if op == 1:
        if e != int(e) or merge not in (0, 1):
            raise ValueError("The clip strip is invalid")
        sflags = anim_timeline.decode_strip_flags(int(e))
        updated = anim_timeline.update_strip(
            timeline, index, start=a, length=b, trim_in=c, speed=d,
            loop=sflags["loop"], in_place=sflags["in_place"],
            mask=sflags["mask"], additive=sflags["additive"], weight=sflags["weight"])
        if updated == timeline:
            return
        uid = timeline["clips"][index]["uid"]
        _anim_set(app, updated)
        _scene_changed(app, publish, merge_key=f"anim:clip:{index}:{uid}" if merge else None)
        return
    if op == 2:
        if any((a, b, c, d, e, merge)):
            raise ValueError("The clip strip is invalid")
        uid = timeline["clips"][index]["uid"]
        _anim_set(app, anim_timeline.delete_strip(timeline, index))
        _scene_changed(app, publish, f"Removed a clip strip from {_anim_label(app, uid)}.")
        return
    if op == 5:
        if any((a, b, c, d, e, merge)):
            raise ValueError("The clip strip is invalid")
        _anim_bake_strip_root_motion(app, publish, index)
        return
    raise ValueError("The clip strip is invalid")


def _scene_anim_key(app, event, publish, name):
    op, a, *rest = _scene_pose_values(event, 7)
    merge = rest[-1]
    with_cloth = name == "poses" and op in (0, 3) and rest[0] == 1
    if op == 4:
        retime, new_time = rest[1], rest[2]
        if retime not in (0, 1) or (not retime and new_time) or rest[3] or merge not in (0, 1) \
                or a != int(a):
            raise ValueError("The keyframe edit is invalid")
        timeline = _anim_of(app)
        noun = "pose" if name == "poses" else "move"
        index = _anim_index(event, len(timeline.get(name, [])))
        uid = timeline[name][index]["uid"]
        updated = anim_timeline.set_key_value(timeline, name, index, int(a), rest[0])
        if retime:
            updated = anim_timeline.retime_key(updated, name, index, new_time)
        if updated == timeline:
            return
        _anim_set(app, updated)
        _scene_changed(app, publish, f"Edited a {noun} key of {_anim_label(app, uid)}.",
                       merge_key=f"anim:{noun}:value:{index}:{uid}" if merge else None)
        return
    if op == 5:
        handles = (a, rest[0], rest[1], rest[2])
        if rest[3] or merge \
                or not all(anim_timeline.BEZIER_X_RANGE[0] <= x <= anim_timeline.BEZIER_X_RANGE[1]
                           for x in handles[0::2]) \
                or not all(anim_timeline.BEZIER_Y_RANGE[0] <= y <= anim_timeline.BEZIER_Y_RANGE[1]
                           for y in handles[1::2]):
            raise ValueError("The Bezier handles are invalid")
        timeline = _anim_of(app)
        noun = "pose" if name == "poses" else "move"
        index = _anim_index(event, len(timeline.get(name, [])))
        uid = timeline[name][index]["uid"]
        updated = anim_timeline.set_key_bezier(timeline, name, index, handles)
        if updated == timeline:
            return
        _anim_set(app, updated)
        _scene_changed(app, publish,
                       f"Shaped the ease of a {noun} key of {_anim_label(app, uid)}.")
        return
    easing_override = None
    if name == "moves" and op == 0 and len(rest) >= 2 and rest[1] in (1, 2, 3) and rest[1] == int(rest[1]):
        easing_override = anim_timeline.EASINGS[int(rest[1]) - 1]
    tail_start = 2 if (name == "moves" and op == 0 and len(rest) >= 2 and rest[1] in (0, 1, 2, 3)) else (1 if with_cloth else 0)
    if op not in (0, 1, 2, 3) or (name == "moves" and op == 0 and rest[0] != 0) \
            or any(rest[tail_start:-1]) or merge not in (0, 1) \
            or (merge and op != 1):
        raise ValueError("The keyframe edit is invalid")
    timeline = _anim_of(app)
    noun = "pose" if name == "poses" else "move"
    if op == 0:
        index = _anim_index(event, len(app.project.objects))
        obj = app.project.objects[index]
        if name == "poses":
            if not obj.is_character:
                raise ValueError("Pose keys go on a character")
            pose_easing = easing_override or anim_timeline.DEFAULT_POSE_EASING
            active_layer = None if with_cloth else _active_layer_of(app, obj.uid)
            if active_layer is not None:
                if active_layer.get("locked"):
                    raise ValueError(f"Layer '{active_layer.get('name', 'Layer')}' is locked.")
                tl_copy = copy.deepcopy(timeline)
                layers = list(tl_copy.get("layers") or [])
                lid = int(active_layer["layer_id"])
                layer = next((l for l in layers if int(l["layer_id"]) == lid and int(l["uid"]) == obj.uid), None)
                if layer is not None:
                    cur_p = anim_layers.evaluate_layer_pose(layer, a)
                    if cur_p is None:
                        cur_p = {} if layer.get("mode") == "additive" else anim_timeline.pose_layers(_shown_rig_pose(app, obj, a))
                    _upsert_layer_pose_key(layer, a, cur_p, easing=pose_easing)
                    tl_copy["layers"] = anim_layers.validate(layers)
                    dur, lp = anim_timeline.settings(tl_copy)
                    tl_copy["duration_s"] = max(dur, math.ceil(a - 1e-4)) if a > dur else dur
                    tl_copy["loop"] = lp
                    _anim_set(app, anim_timeline.validate(tl_copy))
                    _scene_changed(app, publish, f"Keyed layer '{layer['name']}' at {a:.2f} s.")
                    return
            timeline, _key = anim_timeline.capture_pose(
                timeline, obj.uid, a, _shown_rig_pose(app, obj, a),
                easing=pose_easing, cloth=True if with_cloth else None)
        else:
            shown = anim_timeline.evaluate_move(timeline, obj.uid, a)
            source = obj
            if shown is not None:
                source = {"kind": obj.resolved_kind,
                          **anim_timeline.move_values(obj), **shown}
            move_easing = easing_override or anim_timeline.DEFAULT_MOVE_EASING
            timeline, _key = anim_timeline.capture_move(
                timeline, obj.uid, a, source, easing=move_easing)
        _anim_set(app, timeline)
        what = "cloth" if with_cloth else noun
        _scene_changed(app, publish,
                       f"Keyed the {what} of {obj.name or 'the object'} at {a:.2f} s.")
        return
    index = _anim_index(event, len(timeline.get(name, [])))
    uid = timeline[name][index]["uid"]
    if op == 1:
        updated = anim_timeline.retime_key(timeline, name, index, a)
        if updated == timeline:
            return
        _anim_set(app, updated)
        _scene_changed(app, publish,
                       merge_key=f"anim:{noun}:{index}:{uid}" if merge else None)
    elif op == 2:
        if a != int(a) or not 0 <= a < len(anim_timeline.EASINGS):
            raise ValueError("Choose Linear, Smooth or Step")
        updated = anim_timeline.set_key_easing(timeline, name, index,
                                               anim_timeline.EASINGS[int(a)])
        if updated == timeline:
            return
        _anim_set(app, updated)
        _scene_changed(app, publish, f"{anim_timeline.EASING_LABELS[int(a)]} easing.")
    else:
        if a:
            raise ValueError("The keyframe edit is invalid")
        if with_cloth:
            _anim_set(app, anim_timeline.clear_cloth_key(timeline, index))
            _scene_changed(app, publish, f"Removed a cloth key of {_anim_label(app, uid)}.")
        else:
            _anim_set(app, anim_timeline.delete_key(timeline, name, index))
            _scene_changed(app, publish, f"Removed a {noun} key of {_anim_label(app, uid)}.")


def _camera_commit(app, publish, candidate, message, *, merge_key=None):
    switched = candidate.active_camera_id != app.project.active_camera_id
    app.project = candidate
    if switched:
        app._native_camera_selected = None
        app._native_camera_page = 0
        refresh = getattr(app, "_refresh_keys", None)
        if callable(refresh):
            refresh(None)
    _scene_changed(app, publish, message, merge_key=merge_key)


def _capture_key_label(app) -> str:
    settings = getattr(app, "settings", None)
    if settings is None:
        return ""
    bindings = getattr(settings, "bindings", None)
    binding = bindings.get("capture") if isinstance(bindings, dict) else None
    if binding is None:
        binding = getattr(settings, "capture_binding", None)
    if binding is None:
        return ""
    vk = binding.vk() if callable(getattr(binding, "vk", None)) else 0
    if not vk:
        return ""
    label = binding.label() if callable(getattr(binding, "label", None)) else ""
    return label.strip() if isinstance(label, str) else ""


def _scene_anim_camera(app, event, publish):
    values = _scene_pose_values(event, 7)
    raw = event.get("value")
    if not camera_cuts.valid_action(0, raw, values):
        raise ValueError("The camera request is invalid")
    cam_id, op = int(raw), int(values[0])
    project = app.project
    capture_key = _capture_key_label(app)
    if op == camera_cuts.CAMERA_SELECT:
        if cam_id == project.active_camera_id:
            return
        candidate = camera_cuts.select_camera(project, cam_id)
        hint = (f"{capture_key} captures into it." if capture_key
                else "Right-click the camera lane to capture into it.")
        _camera_commit(app, publish, candidate,
                       f"Editing {candidate.camera_name(cam_id)}: {hint}")
    elif op == camera_cuts.CAMERA_ADD:
        candidate, cam_id = camera_cuts.add_camera(project)
        hint = (f"Press {capture_key} to capture its first key." if capture_key
                else "Right-click the camera lane to capture its first key.")
        _camera_commit(app, publish, candidate,
                       f"Added {candidate.camera_name(cam_id)}. {hint}")
    elif op == camera_cuts.CAMERA_RENAME:
        previous = project.camera_name(cam_id)
        name = camera_cuts.decode_name(values[1:7]).strip()
        if name == previous:
            publish()
            return
        candidate = camera_cuts.rename_camera(project, cam_id, name)
        _camera_commit(app, publish, candidate, f"Renamed {previous} to {name}.")
    else:
        name = project.camera_name(cam_id)
        candidate = camera_cuts.delete_camera(project, cam_id)
        _camera_commit(app, publish, candidate, f"Deleted {name} and its cut strips.")


PIP_KEY_SNAP_S = 0.05
PIP_KEY_TIME_TOLERANCE_S = 1e-2
PIP_MAX_TIME_S = 86400.0
PIP_MAX_TOKEN = 1 << 31


def _pip_payload(event):
    from .editor_wire import PIP_OP_EDIT_KEY, PIP_OP_INSERT_AND_EDIT
    from .path import MAX_CAMERAS
    pose, raw = event.get("pose"), event.get("value")
    if (not isinstance(pose, (tuple, list)) or len(pose) != 7
            or any(isinstance(item, bool) or not isinstance(item, (int, float))
                   or not math.isfinite(item) for item in pose)
            or isinstance(raw, bool) or not isinstance(raw, (int, float))
            or not math.isfinite(raw) or raw != int(raw) or not 0 <= raw < MAX_CAMERAS):
        raise ValueError("Invalid camera preview edit")
    op, target, dpitch, dyaw, zoom, token, key_time = (float(item) for item in pose)
    if (op not in (PIP_OP_EDIT_KEY, PIP_OP_INSERT_AND_EDIT)
            or abs(dpitch) > 180 or abs(dyaw) > 360
            or (zoom != 0 and not .25 <= zoom <= 4)
            or token != int(token) or not 0 <= token <= PIP_MAX_TOKEN):
        raise ValueError("Invalid camera preview edit")
    if dpitch == 0 and dyaw == 0 and zoom in (0, 1):
        raise ValueError("Invalid camera preview edit")
    if op == PIP_OP_EDIT_KEY:
        if target != int(target) or target < 0 or not 0 <= key_time <= PIP_MAX_TIME_S:
            raise ValueError("Invalid camera preview edit")
    elif not 0 <= target <= PIP_MAX_TIME_S or key_time != 0:
        raise ValueError("Invalid camera preview edit")
    return int(raw), int(op), target, dpitch, dyaw, zoom, int(token), key_time


def _pip_snap_tick(app, time_s):
    controller = getattr(app, "controller", None)
    if getattr(controller, "_stage_map", None):
        return time_s
    rate = getattr(app.project, "tick_rate", None)
    if isinstance(rate, bool) or not isinstance(rate, (int, float)) or not math.isfinite(rate) or rate <= 0:
        return time_s
    return max(0.0, round(time_s * rate) / rate)


def _pip_camera_edit(app, event, publish):
    from .editor_wire import PIP_OP_EDIT_KEY
    from .path import Keyframe
    cam_id, op, target, dpitch, dyaw, zoom, token, key_time = _pip_payload(event)
    if getattr(app, "playing", False):
        raise ValueError("Stop path playback before editing the preview camera.")
    ready = getattr(app, "_shot_edit_ready", None)
    if callable(ready) and not ready():
        publish()
        return
    project = app.project
    if cam_id not in project.camera_ids():
        raise ValueError("That camera is not in the shot anymore.")
    keys = copy.deepcopy(project.camera_keys(cam_id))
    if not keys:
        raise ValueError("No keys yet: capture the camera first.")
    name = project.camera_name(cam_id)
    inserted = False
    if op == PIP_OP_EDIT_KEY:
        index = int(target)
        if index >= len(keys) or abs(keys[index].time - key_time) > PIP_KEY_TIME_TOLERANCE_S:
            raise ValueError("The camera changed. Aim again in the preview.")
    else:
        time_s = _pip_snap_tick(app, float(target))
        near = min(range(len(keys)), key=lambda i: abs(keys[i].time - time_s))
        if len(keys) == 1 or abs(keys[near].time - time_s) <= PIP_KEY_SNAP_S:
            index = 0 if len(keys) == 1 else near
        else:
            owner = max((i for i, key in enumerate(keys) if key.time <= time_s), default=0)
            if keys[owner].source != "free":
                raise ValueError("Attach camera: edit its offsets in the Camera drawer.")
            sample = project.camera_view(cam_id).evaluate(time_s)
            lens = sample.get("lens_scale")
            keys.append(Keyframe(time=time_s, x=float(sample["x"]), y=float(sample["y"]),
                                 z=float(sample["z"]), pitch=float(sample["pitch"]),
                                 yaw=float(sample["yaw"]), roll=float(sample["roll"]),
                                 fov=float(sample["fov"]),
                                 aspect_ratio=float(sample["aspect_ratio"]),
                                 lens_scale=float(lens) if lens is not None else None))
            keys.sort(key=lambda key: key.time)
            index = next(i for i, key in enumerate(keys) if key.time == time_s)
            inserted = True
    key = keys[index]
    if key.source != "free":
        raise ValueError("Attach camera: edit its offsets in the Camera drawer.")
    if dpitch:
        field = "pitch" if key.curve_pitch is None else "curve_pitch"
        setattr(key, field, min(89.0, max(-89.0, getattr(key, field) + dpitch)))
    if dyaw:
        field = "yaw" if key.curve_yaw is None else "curve_yaw"
        setattr(key, field, getattr(key, field) + dyaw)
    if zoom:
        key.aspect_ratio = min(4.0, max(.5, key.aspect_ratio * zoom))
    candidate = copy.deepcopy(project)
    if cam_id == project.active_camera_id:
        candidate.keyframes = keys
    else:
        candidate.camera_entry(cam_id).keyframes = keys
    candidate.validate()
    if candidate == project:
        publish()
        return
    merge_key = (f"pip_insert:{cam_id}:{token}" if inserted else f"pip_fov:{cam_id}:{token}") \
        if token else None
    if token and getattr(app, "_pip_merge_token", None) == (cam_id, token):
        merge_key = getattr(app, "_pip_merge_key", merge_key)
    app._pip_merge_token, app._pip_merge_key = ((cam_id, token), merge_key) if token else (None, None)
    message = (f"{name}: new key {index + 1} at {key.time:.2f} s from the preview." if inserted
               else f"{name} key {index + 1} reframed from the preview.")
    _camera_commit(app, publish, candidate, message, merge_key=merge_key)
    if cam_id == candidate.active_camera_id:
        refresh = getattr(app, "_refresh_keys", None)
        if callable(refresh):
            refresh(key.time)


def _scene_anim_cut(app, event, publish):
    values = _scene_pose_values(event, 7)
    raw = event.get("value")
    if not camera_cuts.valid_action(1, raw, values):
        raise ValueError("The cut strip edit is invalid")
    index, op = int(raw), int(values[0])
    project = app.project
    if op == camera_cuts.CUT_ADD:
        candidate, _index = camera_cuts.add_cut(project, index, values[1], values[2])
        _camera_commit(app, publish, candidate,
                       f"Cut to {candidate.camera_name(index)} at {values[1]:.2f} s.")
        return
    if op == camera_cuts.CUT_EDIT:
        candidate = camera_cuts.edit_cut(project, index, values[1], values[2])
        if candidate is project:
            return
        cut = candidate.camera_cuts[index]
        _camera_commit(app, publish, candidate,
                       f"{candidate.camera_name(cut.cam_id)} plays {cut.start_s:.2f} s to "
                       f"{cut.end_s:.2f} s.",
                       merge_key=f"anim:cut:{index}" if values[6] else None)
    elif op == camera_cuts.CUT_SWITCH:
        candidate = camera_cuts.switch_cut(project, index, int(values[1]))
        if candidate is project:
            return
        _camera_commit(app, publish, candidate,
                       f"Cut switched to {candidate.camera_name(int(values[1]))}.")
    elif op == camera_cuts.CUT_SPLIT:
        second = int(values[2]) - 1 if values[2] else None
        candidate, _index = camera_cuts.split_cut(project, index, values[1], second)
        _camera_commit(app, publish, candidate,
                       f"Split the cut at {values[1]:.2f} s." if second is None else
                       f"Cut to {candidate.camera_name(second)} at {values[1]:.2f} s.")
    elif op == camera_cuts.CUT_BLEND:
        from .path import BLEND_EASES
        candidate = camera_cuts.set_cut_blend(project, index, values[1],
                                              BLEND_EASES[int(values[2])])
        if candidate is project:
            return
        cut = candidate.camera_cuts[index]
        name = candidate.camera_name(cut.cam_id)
        _camera_commit(app, publish, candidate,
                       f"{name} blends in over {cut.blend_s:.2f} s." if cut.blend_s
                       else f"{name} hard cuts.",
                       merge_key=f"anim:cut:blend:{index}" if values[6] else None)
    else:
        candidate = camera_cuts.delete_cut(project, index)
        _camera_commit(app, publish, candidate, "Deleted the cut strip.")


def _speed_message(project, prefix: str) -> str:
    output = speed_curve.format_seconds(speed_curve.out_duration(project))
    return f"{prefix} Output {output}."


def _scene_anim_speed(app, event, publish):
    from .path import SPEED_EASES
    values = _scene_pose_values(event, 7)
    raw = event.get("value")
    if not speed_curve.valid_action(raw, values):
        raise ValueError("The speed key edit is invalid")
    index, op = int(raw), int(values[0])
    project = app.project
    merge_key = None
    if op == speed_curve.SPEED_ADD:
        candidate, index = speed_curve.add_key(project, values[1], values[2] or None,
                                               SPEED_EASES[int(values[3])])
        key = candidate.speed_keys[index]
        message = _speed_message(candidate,
                                 f"Speed key at {key.time_s:.2f} s: {key.speed:.2f}x.")
    elif op == speed_curve.SPEED_EDIT:
        candidate = speed_curve.edit_key(project, index, values[1], values[2])
        key = candidate.speed_keys[index]
        message = _speed_message(candidate,
                                 f"Speed key at {key.time_s:.2f} s: {key.speed:.2f}x.")
        merge_key = f"anim:speed:{index}" if values[6] else None
    elif op == speed_curve.SPEED_EASE:
        candidate = speed_curve.set_ease(project, index, SPEED_EASES[int(values[1])])
        message = f"Speed key {index + 1} eases {SPEED_EASES[int(values[1])]}."
    elif op == speed_curve.SPEED_DELETE:
        candidate = speed_curve.delete_key(project, index)
        message = _speed_message(candidate, "Deleted the speed key.")
    else:
        candidate = speed_curve.reset(project)
        message = "Speed reset to 1.0x."
    if candidate is project:
        return
    _camera_commit(app, publish, candidate, message, merge_key=merge_key)


(CLIP_BEGIN, CLIP_STAGE, CLIP_COPY, CLIP_PASTE, CLIP_DUPLICATE,
 CLIP_BATCH_EASING, CLIP_REVERSE, CLIP_SPACE_EVEN, CLIP_SCALE,
 CLIP_PASTE_TO_TARGET) = range(10)
CLIP_KINDS = {1: "clips", 2: "poses", 3: "moves", 5: "fx", 8: "cuts"}
CLIP_MASK_BITS = 48
CLIP_CHUNK = 5 * CLIP_MASK_BITS


def _clipboard_item(app, name, index):
    if name == "cuts":
        cuts = app.project.camera_cuts
        if not 0 <= index < len(cuts):
            raise ValueError("Choose a cut strip on the Camera lane first")
        return cuts[index]
    items = _anim_of(app).get(name, [])
    if not 0 <= index < len(items):
        raise ValueError("Choose a timeline item first")
    return copy.deepcopy(items[index])


def _clipboard_span(name, item):
    if name == "cuts":
        return item.start_s, item.end_s
    if name == "fx":
        return float(item["start_s"]), stage_fx.cue_end(item)
    return anim_timeline.item_span(name, item)


def _clipboard_paste(app, publish, items, target, *, duplicate=False, stack_fx=False):
    from . import anim_timeline, camera_cuts, stage_fx
    if not items:
        raise ValueError("Copy a clip, key, effect or cut first")
    objects = getattr(app.project, "objects", None) or ()
    all_uids = {int(obj.uid) for obj in objects if getattr(obj, "uid", 0)}
    char_uids = {int(obj.uid) for obj in objects
                 if getattr(obj, "uid", 0) and getattr(obj, "is_character", False)}
    cam_ids = set(app.project.camera_ids())
    valid = []
    for name, item in items:
        if name in ("clips", "poses"):
            if int(item.get("uid", 0) or 0) in char_uids:
                valid.append((name, item))
        elif name == "moves":
            if int(item.get("uid", 0) or 0) in all_uids:
                valid.append((name, item))
        elif name == "fx":
            uid = int(item.get("uid", 0) or 0)
            if uid == 0 or uid in all_uids:
                valid.append((name, item))
        elif name == "cuts":
            if item.cam_id in cam_ids:
                valid.append((name, item))
    if not valid:
        raise ValueError("The copied timeline items' targets are no longer in the shot")
    items = valid
    timeline = _anim_of(app)
    duration, _loop = anim_timeline.settings(timeline)
    cues = [item for name, item in items if name == "fx"]
    stacked_fx = stage_fx.stack_cues(timeline.get("fx", []), cues) if stack_fx and cues else None
    shifted = [(name, item) for name, item in items
               if stacked_fx is None or name != "fx"]
    spans = [_clipboard_span(name, item) for name, item in shifted]
    offset = anim_timeline.paste_offset(spans, target, duration, grow=duplicate)
    anim_items = [(name, item) for name, item in items if name in anim_timeline.CLIPBOARD_LISTS]
    cuts = [item for name, item in items if name == "cuts"]
    updated = timeline
    if anim_items:
        updated = anim_timeline.paste_items(updated, anim_items, offset, grow=duplicate)
    if cues:
        if stacked_fx is not None:
            pasted_fx = stacked_fx
        else:
            pasted_fx = stage_fx.paste_cues(updated.get("fx", []), cues, offset)
        updated = anim_timeline.set_fx(updated, pasted_fx)
    project = app.project
    if cuts:
        project = camera_cuts.paste_cuts(project, cuts, offset)
    if updated != timeline:
        project = replace(project, anim_timeline=updated)
    if project == app.project:
        publish()
        return
    count = len(items)
    if spans:
        start = offset + min(start for start, _end in spans)
    else:
        start = min(float(item["start_s"]) for item in cues)
    _camera_commit(app, publish, project,
                   f"{'Duplicated' if duplicate else 'Pasted'} {count} timeline "
                   f"item{'s' if count != 1 else ''} at {start:.2f} s.")


def _scene_anim_clipboard(app, event, publish):
    """The Anim dock's clipboard (scene_anim_clipboard, 208): stage the
    selection, copy it, paste it at the playhead, duplicate it, or run
    atomic batch timing/easing operations."""
    values = _scene_pose_values(event, 7)
    op = event.get("value")
    if (isinstance(op, bool) or not isinstance(op, (int, float)) or op != int(op)
            or not CLIP_BEGIN <= op <= CLIP_PASTE_TO_TARGET):
        raise ValueError("The timeline clipboard action is invalid")
    op = int(op)
    if op == CLIP_BEGIN:
        if any(values):
            raise ValueError("The timeline clipboard action is invalid")
        app._anim_clip_staged = []
        app._anim_clip_staged_indices = []
        return
    if op == CLIP_STAGE:
        kind, first = values[0], values[1]
        if kind not in CLIP_KINDS or first != int(first) or first < 0 or first % CLIP_CHUNK:
            raise ValueError("The timeline clipboard selection is invalid")
        name = CLIP_KINDS[int(kind)]
        staged = list(getattr(app, "_anim_clip_staged", None) or [])
        staged_indices = list(getattr(app, "_anim_clip_staged_indices", None) or [])
        for chunk, mask in enumerate(values[2:7]):
            if mask != int(mask) or not 0 <= mask < 1 << CLIP_MASK_BITS:
                raise ValueError("The timeline clipboard selection is invalid")
            mask = int(mask)
            for bit in range(CLIP_MASK_BITS):
                if mask >> bit & 1:
                    index = int(first) + chunk * CLIP_MASK_BITS + bit
                    staged.append((name, _clipboard_item(app, name, index)))
                    staged_indices.append((name, index))
        app._anim_clip_staged = staged
        app._anim_clip_staged_indices = staged_indices
        return
    staged = list(getattr(app, "_anim_clip_staged", None) or [])
    staged_indices = list(getattr(app, "_anim_clip_staged_indices", None) or [])
    if op == CLIP_COPY:
        if any(values):
            raise ValueError("The timeline clipboard action is invalid")
        app._anim_clip_staged = []
        app._anim_clip_staged_indices = []
        if not staged:
            raise ValueError("Select a clip, key, effect or cut to copy")
        app._anim_clipboard = staged
        count = len(staged)
        app.status_text.set(f"Copied {count} timeline item{'s' if count != 1 else ''}. "
                            "Ctrl+V pastes at the playhead; Ctrl+Shift+V pastes onto selected object.")
        publish()
        return
    if op == CLIP_PASTE:
        if any(values[1:]) or not 0.0 <= values[0] <= anim_timeline.DURATION_MAX:
            raise ValueError("The timeline clipboard action is invalid")
        _clipboard_paste(app, publish, list(getattr(app, "_anim_clipboard", None) or []), values[0])
        return
    if op == CLIP_PASTE_TO_TARGET:
        if (any(values[2:]) or not 0.0 <= values[0] <= anim_timeline.DURATION_MAX
                or values[1] != int(values[1]) or not 1 <= int(values[1]) <= 0xffffffff):
            raise ValueError("The timeline clipboard action is invalid")
        target_uid = int(values[1])
        copied = list(getattr(app, "_anim_clipboard", None) or [])
        if not copied:
            raise ValueError("Copy keys or clips from a character or prop first")
        retargetable = [(n, item) for n, item in copied if n in ("clips", "poses", "moves")]
        if not retargetable:
            raise ValueError("Copy pose keys, move keys or clips to paste onto another object")
        source_uids = {int(item.get("uid", 0) or 0) for _n, item in retargetable}
        if len(source_uids) != 1:
            raise ValueError("Copy keys from a single character or prop to paste onto another object")
        objects = getattr(app.project, "objects", None) or ()
        all_uids = {int(obj.uid) for obj in objects if getattr(obj, "uid", 0)}
        char_uids = {int(obj.uid) for obj in objects
                     if getattr(obj, "uid", 0) and getattr(obj, "is_character", False)}
        if target_uid not in all_uids:
            raise ValueError("Select a character or prop in the shot first")
        if any(n in ("clips", "poses") for n, _item in retargetable) and target_uid not in char_uids:
            raise ValueError("Pose keys and clips can only paste onto a character")
        retargeted = []
        for name, item in retargetable:
            copy_item = copy.deepcopy(item)
            copy_item["uid"] = target_uid
            retargeted.append((name, copy_item))
        _clipboard_paste(app, publish, retargeted, values[0])
        return
    if op in (CLIP_BATCH_EASING, CLIP_REVERSE, CLIP_SPACE_EVEN, CLIP_SCALE):
        app._anim_clip_staged = []
        app._anim_clip_staged_indices = []
        key_targets = [(n, idx) for n, idx in staged_indices if n in ("poses", "moves")]
        if not key_targets:
            raise ValueError("Select pose or move keys first")
        timeline = _anim_of(app)
        if op == CLIP_BATCH_EASING:
            if any(values[1:]) or values[0] != int(values[0]) or not 0 <= int(values[0]) <= 2:
                raise ValueError("The timeline easing action is invalid")
            ease_name = anim_timeline.EASINGS[int(values[0])]
            updated = anim_timeline.batch_set_key_easing(timeline, key_targets, ease_name)
            msg = f"Set {len(key_targets)} key{'s' if len(key_targets) != 1 else ''} to {ease_name.title()}."
        elif op == CLIP_REVERSE:
            if any(values):
                raise ValueError("The timeline reverse action is invalid")
            updated = anim_timeline.reverse_keys(timeline, key_targets)
            msg = f"Reversed timing of {len(key_targets)} keys."
        elif op == CLIP_SPACE_EVEN:
            if any(values):
                raise ValueError("The timeline spacing action is invalid")
            updated = anim_timeline.space_keys_evenly(timeline, key_targets)
            msg = f"Spaced {len(key_targets)} keys evenly."
        else:
            factor = float(values[0])
            if any(values[1:]) or not 0.25 <= factor <= 4.0 or abs(factor - 1.0) < 1e-4:
                raise ValueError("The timeline scale action is invalid")
            updated = anim_timeline.scale_keys(timeline, key_targets, factor, grow=True)
            msg = f"Scaled timing of {len(key_targets)} keys by {factor:g}x."
        if updated != timeline:
            _camera_commit(app, publish, replace(app.project, anim_timeline=updated), msg)
        else:
            publish()
        return
    if (any(values[2:]) or not 0.0 <= values[0] <= anim_timeline.DURATION_MAX
            or not 0.0 <= values[1] <= anim_timeline.CHAIN_BLEND_MAX):
        raise ValueError("The timeline clipboard action is invalid")
    playhead = values[0]
    clip_blend = values[1]
    app._anim_clip_staged = []
    app._anim_clip_staged_indices = []
    if not staged:
        raise ValueError("Select a clip, key, effect or cut to duplicate")
    timeline = _anim_of(app)
    cues = [item for name, item in staged if name == "fx"]
    fx_stacks = bool(cues) and stage_fx.stack_cues(timeline.get("fx", []), cues) is not None
    placed = [(name, item) for name, item in staged if not (fx_stacks and name == "fx")]
    if not placed:
        _clipboard_paste(app, publish, staged, 0.0, duplicate=True, stack_fx=True)
        return
    spans = [_clipboard_span(name, item) for name, item in placed]
    first = min(start for start, _end in spans)
    if any(name in ("clips", "fx", "cuts") for name, _item in placed):
        end_max = max(end for _start, end in spans)
        clip_spans = [_clipboard_span(name, item) for name, item in placed if name == "clips"]
        if clip_spans and clip_blend > 0.0 and not any(name == "cuts" for name, _item in placed):
            min_len = min(max(0.0, end - start) for start, end in clip_spans)
            overlap = min(clip_blend, min_len * 0.5)
            target = max(0.0, end_max - overlap)
        else:
            target = end_max
    elif all(abs(playhead - start) >= anim_timeline.SAME_TIME for start, _end in spans):
        target = playhead
    else:
        target = first + anim_timeline.DUPLICATE_NUDGE
    _clipboard_paste(app, publish, staged, target, duplicate=True, stack_fx=fx_stacks)


def _stage_fx_catalog(app):
    catalog = vpk_particles.read_index()
    if catalog is not None:
        return catalog
    game_path = getattr(app, "game_path", None)
    path = game_path.get() if hasattr(game_path, "get") else game_path
    return vpk_particles.ensure_catalog(path)


def _scene_anim_fx_favorite(app, event, publish):
    raw = event.get("value")
    if isinstance(raw, bool) or not isinstance(raw, (int, float)) or not math.isfinite(raw) \
            or raw != int(raw) or not 0 <= raw < vpk_particles._MAX_EFFECTS:
        raise ValueError("Choose an effect in Browse FX first")
    if any(event.get("pose") or ()):
        raise ValueError("The favorite request is invalid")
    cache = vpk_particles.default_cache_dir()
    row = _stage_fx_catalog(app).by_id(int(raw))
    favorite = vpk_particles.toggle_favorite(row.path, cache_dir=cache)
    app.status_text.set(f"{row.name} is now a favorite." if favorite
                        else f"{row.name} is no longer a favorite.")
    publish()


ANIM_AUDIO_IMPORT, ANIM_AUDIO_ADD_MARKER, ANIM_AUDIO_REMOVE_MARKER = 0, 1, 2
ANIM_AUDIO_TOGGLE_SNAP, ANIM_AUDIO_DETECT_BEATS, ANIM_AUDIO_SET_GAIN = 3, 4, 5
ANIM_AUDIO_TOGGLE_MUTE, ANIM_AUDIO_TOGGLE_EXPORT, ANIM_AUDIO_CLEAR = 6, 7, 8
ANIM_AUDIO_PLAYBACK, ANIM_AUDIO_MOVE_MARKER, ANIM_AUDIO_RENAME_MARKER = 9, 10, 11
ANIM_AUDIO_TOGGLE_BUS_MUTE, ANIM_AUDIO_TOGGLE_BUS_SOLO = 12, 13
ANIM_AUDIO_CYCLE_DUCK, ANIM_AUDIO_TOGGLE_STEMS = 14, 15
ANIM_AUDIO_SCAN_SOUNDS, ANIM_AUDIO_DROP_SOUND = 16, 17
ANIM_AUDIO_DROP_CONVO, ANIM_AUDIO_AUDITION_SOUND = 18, 19
ANIM_AUDIO_REMOVE_CLIP, ANIM_AUDIO_MOVE_CLIP = 20, 21
_BUS_BY_INDEX = ("music", "voice", "sfx")


def _decode_marker_label(values) -> str:
    """Decode up to 24 UTF-8 bytes packed as four 48-bit little-endian ints in values[2..5]."""
    raw = bytearray()
    for word in values[2:6]:
        if not math.isfinite(word) or word < 0.0 or word >= float(1 << 48):
            raise ValueError("The marker label payload is invalid")
        chunk = int(word)
        for shift in range(0, 48, 8):
            raw.append((chunk >> shift) & 0xFF)
    return bytes(raw).split(b"\x00", 1)[0].decode("utf-8", errors="replace").strip()


def anim_audio_ffmpeg(app):
    var = getattr(app, "ffmpeg_path", None)
    try:
        value = var.get() if hasattr(var, "get") else var
    except Exception:  # noqa: BLE001 - a destroyed Tk variable
        return None
    text = str(value).strip() if value else ""
    return text or None


def anim_audio_player(app, *, create=True):
    player = getattr(app, "_anim_audio_player", None)
    if player is None and create:
        player = app._anim_audio_player = anim_audio.AnimAudioPlayer()
    return player


def anim_audio_load_pcm(app, path: str, pcm, sample_rate: int, *, channels: int = 2,
                        wave_peaks=None, wave_rms=None) -> bool:
    if not path:
        return False
    player = anim_audio_player(app)
    try:
        player.load_pcm(pcm, int(sample_rate), channels=int(channels), path=str(path))
    except Exception as exc:  # noqa: BLE001 - decode failures stay in the status line
        LOG.warning("Anim audio could not be buffered: %s", exc)
        return False
    if wave_peaks is not None and wave_rms is not None:
        app._anim_audio_wave_cache = (str(path), list(wave_peaks), list(wave_rms))
    app._anim_audio_load_failed = None
    return True


def anim_audio_load_samples(app, path: str, samples, sample_rate: int) -> bool:
    if not path:
        return False
    player = anim_audio_player(app)
    try:
        player.load_samples(samples, int(sample_rate), path=str(path))
    except Exception as exc:  # noqa: BLE001 - decode failures stay in the status line
        LOG.warning("Anim audio could not be buffered: %s", exc)
        return False
    app._anim_audio_load_failed = None
    return True


def anim_audio_load_player(app, track=None) -> bool:
    if track is None:
        track = anim_audio.validate(getattr(app.project, "anim_audio", None))
    path = (track or {}).get("path", "")
    if not path:
        return False
    player = anim_audio_player(app)
    if player.loaded and player.path == path:
        return True
    try:
        player.load(path, ffmpeg=anim_audio_ffmpeg(app))
    except Exception as exc:  # noqa: BLE001 - decode failures stay in the status line
        if getattr(app, "_anim_audio_load_failed", None) != path:
            app._anim_audio_load_failed = path
            LOG.warning("Anim audio could not be loaded: %s", exc)
            app.status_text.set(f"Anim audio could not be played: {exc}")
        return False
    app._anim_audio_load_failed = None
    return True


def anim_audio_stop(app):
    app._anim_audio_play_gen = int(getattr(app, "_anim_audio_play_gen", 0) or 0) + 1
    player = anim_audio_player(app, create=False)
    if player is not None:
        player.stop()


def _anim_audio_commit(app, publish, track, message, *, merge_key=None):
    track = anim_audio.validate(track)
    if track == anim_audio.validate(getattr(app.project, "anim_audio", None)):
        publish()
        return False
    app.project = replace(app.project, anim_audio=track)
    _scene_changed(app, publish, message, merge_key=merge_key)
    if getattr(app, "_anim_playing", False):
        player = anim_audio_player(app, create=False)
        pos = player.position_s() if player is not None else None
        loop = getattr(app, "_anim_audio_last_loop", (0.0, 0.0))
        if pos is None:
            anchor = getattr(app, "_anim_audio_play_anchor", None)
            if anchor is not None:
                pos = max(0.0, anchor[0] + max(0.0, time.monotonic() - anchor[1]))
                if loop[1] - loop[0] > 0.05 and pos >= loop[1]:
                    pos = loop[0] + ((pos - loop[0]) % (loop[1] - loop[0]))
        if pos is not None:
            _anim_audio_playback(app, (ANIM_AUDIO_PLAYBACK, 1.0, float(pos), float(loop[0]), float(loop[1]), 0.0, 0.0))
    return True


def _anim_audio_playback(app, values):
    import threading
    playing, playhead, loop_start, loop_end = values[1] >= 0.5, values[2], values[3], values[4]
    app._anim_playing = bool(playing)
    app._anim_audio_last_loop = (float(loop_start), float(loop_end))
    if playing:
        app._anim_audio_play_anchor = (max(0.0, float(playhead)), time.monotonic())
    else:
        app._anim_audio_play_anchor = None
    track = anim_audio.validate(getattr(app.project, "anim_audio", None))
    has_clips = bool(track and track.get("clips"))
    has_primary = bool(track and track.get("path"))
    if not playing or not track or (not has_primary and not has_clips):
        anim_audio_stop(app)
        return
    player = anim_audio_player(app)
    looping = loop_end - loop_start > 0.05

    if has_clips:
        mix_key = anim_audio.playback_mix_key(track)

        def start_mixed():
            current = anim_audio.validate(getattr(app.project, "anim_audio", None))
            if not current or anim_audio.playback_mix_key(current) != mix_key or not getattr(app, "_anim_playing", False):
                return
            player.play(
                max(0.0, playhead), offset_s=0.0, gain_db=0.0, muted=False,
                loop_start=loop_start if looping else None,
                loop_end=loop_end if looping else None)

        if player.loaded and player.path == mix_key:
            start_mixed()
            return

        clip_cache = getattr(app, "_anim_audio_clip_cache", None)
        if not isinstance(clip_cache, dict):
            clip_cache = app._anim_audio_clip_cache = {}
        ffmpeg = anim_audio_ffmpeg(app)
        root = getattr(app, "root", None)
        after = getattr(root, "after", None) if root is not None else None
        if not callable(after):
            pcm, rate, ch = anim_audio.mix_track_playback(track, ffmpeg=ffmpeg, clip_cache=clip_cache)
            if len(pcm) > 0:
                player.load_pcm(pcm, rate, channels=ch, path=mix_key)
                start_mixed()
            else:
                anim_audio_stop(app)
            return

        gen = int(getattr(app, "_anim_audio_play_gen", 0) or 0) + 1
        app._anim_audio_play_gen = gen

        def mix_bg():
            try:
                pcm, rate, ch = anim_audio.mix_track_playback(track, ffmpeg=ffmpeg, clip_cache=clip_cache)
            except Exception as exc:  # noqa: BLE001
                LOG.warning("Anim multi-bus audio mix failed: %s", exc)
                return

            def finish_mix():
                if getattr(app, "_anim_audio_play_gen", 0) != gen or getattr(app, "closed", False):
                    return
                if len(pcm) > 0:
                    player.load_pcm(pcm, rate, channels=ch, path=mix_key)
                    start_mixed()
                else:
                    player.stop()

            try:
                after(0, finish_mix)
            except Exception:
                pass

        threading.Thread(target=mix_bg, name="dolly-anim-audio-mix", daemon=True).start()
        return

    path = track["path"]

    def start_loaded():
        current = anim_audio.validate(getattr(app.project, "anim_audio", None))
        if not current or current.get("path") != path or not getattr(app, "_anim_playing", False):
            return
        player.play(
            max(0.0, playhead), offset_s=current["offset_s"], gain_db=current["gain_db"],
            muted=anim_audio.bus_effective_muted(current, current.get("bus", anim_audio.DEFAULT_BUS)),
            loop_start=loop_start if looping else None,
            loop_end=loop_end if looping else None)

    if player.loaded and player.path == path:
        start_loaded()
        return

    root = getattr(app, "root", None)
    after = getattr(root, "after", None) if root is not None else None
    if not callable(after):
        if anim_audio_load_player(app, track):
            start_loaded()
        return

    gen = int(getattr(app, "_anim_audio_play_gen", 0) or 0) + 1
    app._anim_audio_play_gen = gen
    ffmpeg = anim_audio_ffmpeg(app)

    def decode_bg():
        try:
            pcm, rate, channels = anim_audio.load_audio_playback(path, ffmpeg=ffmpeg)
            wave_peaks, wave_rms = anim_audio.compute_waveform_profile(
                pcm, channels=channels, num_bins=anim_audio.WAVE_BINS, is_int16=True)
        except Exception as exc:  # noqa: BLE001 - report decode failures on UI thread
            err = str(exc)
            def report_err():
                if getattr(app, "_anim_audio_play_gen", 0) != gen or getattr(app, "closed", False):
                    return
                if getattr(app, "_anim_audio_load_failed", None) != path:
                    app._anim_audio_load_failed = path
                    LOG.warning("Anim audio could not be loaded: %s", err)
                    app.status_text.set(f"Anim audio could not be played: {err}")
            try:
                after(0, report_err)
            except Exception:
                pass
            return

        def finish_load():
            if getattr(app, "_anim_audio_play_gen", 0) != gen or getattr(app, "closed", False):
                return
            if anim_audio_load_pcm(app, path, pcm, rate, channels=channels,
                                   wave_peaks=wave_peaks, wave_rms=wave_rms):
                try:
                    from . import editor_session
                    editor_session.configure(app)
                except Exception:
                    pass
                start_loaded()
        try:
            after(0, finish_load)
        except Exception:
            pass

    threading.Thread(target=decode_bg, name="dolly-anim-audio-load", daemon=True).start()


def _anim_audio_detect_beats(app, publish, track):
    path = track.get("path", "") if track else ""
    if not path:
        app.status_text.set("Import audio on the Anim timeline first.")
        publish()
        return
    ffmpeg = anim_audio_ffmpeg(app)

    def work():
        return anim_audio.analyze_anim_audio(path, ffmpeg=ffmpeg)

    def done(analyzed):
        current = anim_audio.validate(getattr(app.project, "anim_audio", None))
        if not current or current.get("path") != path or not analyzed:
            publish()
            return
        beats = len(analyzed.get("beats", ()))
        bpm = analyzed.get("bpm", 0.0)
        _anim_audio_commit(app, publish, {**current, "bpm": bpm, "beats": analyzed.get("beats", [])},
                           f"Detected {beats} beat{'s' if beats != 1 else ''}"
                           + (f" at {bpm:.0f} BPM." if bpm else "."))

    submit = getattr(app, "_submit", None)
    if callable(submit):
        submit("Detecting beats", work, done)
    else:
        done(work())


def _scene_anim_audio(app, event, publish):
    raw = event.get("value", 0)
    if isinstance(raw, bool) or not isinstance(raw, (int, float)) or raw != 0:
        raise ValueError("The audio request is invalid")
    values = _scene_pose_values(event, 7)
    op = _req_int(values[0], "The audio request is invalid", ANIM_AUDIO_IMPORT, ANIM_AUDIO_MOVE_CLIP)
    if op == ANIM_AUDIO_PLAYBACK:
        _anim_audio_playback(app, values)
        return
    track = anim_audio.validate(getattr(app.project, "anim_audio", None))

    def _marker_at(raw_idx):
        markers = (track or {}).get("markers", [])
        idx = _req_int(raw_idx, "That marker is no longer on the timeline", 0, len(markers) - 1)
        return idx, markers[idx]

    def _bus_at(raw_idx):
        return _BUS_BY_INDEX[_req_int(raw_idx, "Audio bus index is out of range", 0, len(_BUS_BY_INDEX) - 1)]

    def _sync_single_mute(updated):
        player = anim_audio_player(app, create=False)
        if player is not None and updated and not updated.get("clips"):
            player.set_muted(anim_audio.bus_effective_muted(
                updated, updated.get("bus", anim_audio.DEFAULT_BUS)))

    if op == ANIM_AUDIO_IMPORT:
        browse, after = getattr(app, "_browse_anim_audio", None), getattr(getattr(app, "root", None), "after", None)
        if callable(browse) and callable(after):
            if not getattr(app, "_anim_audio_dialog_pending", False) and not getattr(app, "_anim_audio_dialog_open", False):
                app._anim_audio_dialog_pending = True
                after(0, browse)
            app.status_text.set("Choose an audio file for the Anim timeline.")
        else:
            app.status_text.set("Import Anim audio from the desktop File menu.")
        publish()
    elif op == ANIM_AUDIO_ADD_MARKER:
        time_s = _req_num(values[1], "The marker time is out of range", 0.0, anim_audio.TIME_LIMIT)
        updated = anim_audio.add_marker(track, time_s)
        added = [m for m in updated["markers"] if abs(m["time_s"] - round(time_s, 4)) < 1e-6]
        _anim_audio_commit(app, publish, updated, f"Marker {added[0]['label'] if added else 'Marker'} at {time_s:.2f} s.")
    elif op == ANIM_AUDIO_REMOVE_MARKER:
        idx, marker = _marker_at(values[1])
        _anim_audio_commit(app, publish, anim_audio.remove_marker(track, idx), f"Removed marker {marker['label']}.")
    elif op == ANIM_AUDIO_TOGGLE_SNAP:
        updated = anim_audio.toggle_snap_beats(track)
        _anim_audio_commit(app, publish, updated,
                           "Snap to beats on." if updated and updated["snap_beats"] else "Snap to beats off.")
    elif op == ANIM_AUDIO_DETECT_BEATS:
        _anim_audio_detect_beats(app, publish, track)
    elif op in (ANIM_AUDIO_SET_GAIN, ANIM_AUDIO_TOGGLE_MUTE):
        if not track or not track.get("path"):
            raise ValueError("Import audio on the Anim timeline first")
        if op == ANIM_AUDIO_SET_GAIN:
            updated = anim_audio.set_gain_db(track, values[1])
            committed = _anim_audio_commit(app, publish, updated, f"Audio gain {updated['gain_db']:+.1f} dB.",
                                           merge_key="anim_audio:gain")
        else:
            updated = anim_audio.toggle_mute(track)
            committed = _anim_audio_commit(app, publish, updated, "Audio muted." if updated["muted"] else "Audio unmuted.")
        if committed:
            player = anim_audio_player(app, create=False)
            if player is not None and not updated.get("clips"):
                (player.set_gain_db(updated["gain_db"]) if op == ANIM_AUDIO_SET_GAIN
                 else player.set_muted(updated["muted"]))
    elif op == ANIM_AUDIO_TOGGLE_EXPORT:
        if not track or (not track.get("path") and not track.get("clips")):
            raise ValueError("Import audio on the Anim timeline first")
        updated = anim_audio.toggle_export(track)
        _anim_audio_commit(app, publish, updated,
                           "Anim audio will be added to MP4 exports." if updated["include_in_export"]
                           else "Anim audio stays out of MP4 exports.")
    elif op == ANIM_AUDIO_MOVE_MARKER:
        idx, marker = _marker_at(values[1])
        new_time = _req_num(values[2], "The marker time is out of range", 0.0, anim_audio.TIME_LIMIT)
        _anim_audio_commit(app, publish, anim_audio.move_marker(track, idx, new_time),
                           f"Moved marker {marker['label']} to {new_time:.2f} s.")
    elif op == ANIM_AUDIO_RENAME_MARKER:
        idx, _marker = _marker_at(values[1])
        new_label = _decode_marker_label(values)
        if not new_label:
            publish()
            return
        _anim_audio_commit(app, publish, anim_audio.rename_marker(track, idx, new_label), f"Renamed marker to {new_label}.")
    elif op in (ANIM_AUDIO_TOGGLE_BUS_MUTE, ANIM_AUDIO_TOGGLE_BUS_SOLO):
        bus = _bus_at(values[1])
        if op == ANIM_AUDIO_TOGGLE_BUS_MUTE:
            updated = anim_audio.toggle_bus_mute(track, bus)
            muted_now = bool(updated and anim_audio.bus_effective_muted(updated, bus))
            msg = f"{anim_audio.BUS_LABELS[bus]} bus {'muted' if muted_now else 'unmuted'}."
        else:
            updated = anim_audio.toggle_bus_solo(track, bus)
            solo_now = (updated or {}).get("bus_solo", "")
            msg = f"Soloing {anim_audio.BUS_LABELS[solo_now]} bus." if solo_now else "Audio bus solo cleared."
        if _anim_audio_commit(app, publish, updated, msg):
            _sync_single_mute(updated)
    elif op == ANIM_AUDIO_CYCLE_DUCK:
        if int(values[1]) == 1:
            updated = anim_audio.cycle_duck_amount_db(track)
            depth = (updated or {}).get("duck_amount_db", anim_audio.DUCK_DEFAULT_DB)
            _anim_audio_commit(app, publish, updated, f"Music auto-duck set to {depth:+.0f} dB.")
        else:
            updated = anim_audio.toggle_auto_duck(track)
            on = bool(updated and updated.get("auto_duck"))
            _anim_audio_commit(app, publish, updated,
                               "Music auto-ducking enabled." if on else "Music auto-ducking disabled.")
    elif op == ANIM_AUDIO_TOGGLE_STEMS:
        updated = anim_audio.toggle_export_stems(track)
        on = bool(updated and updated.get("export_stems"))
        _anim_audio_commit(app, publish, updated,
                           "Multi-bus WAV stems will be written on export." if on
                           else "Multi-bus WAV stem export disabled.")
    elif op == ANIM_AUDIO_SCAN_SOUNDS:
        _anim_audio_scan_sounds(app, publish)
    elif op == ANIM_AUDIO_DROP_SOUND:
        _anim_audio_drop_sound(app, publish, int(values[1]), float(values[2]), int(values[3]))
    elif op == ANIM_AUDIO_DROP_CONVO:
        _anim_audio_drop_convo(app, publish, int(values[1]), float(values[2]), float(values[3]))
    elif op == ANIM_AUDIO_AUDITION_SOUND:
        _anim_audio_audition(app, publish, int(values[1]), int(values[2]))
    elif op in (ANIM_AUDIO_REMOVE_CLIP, ANIM_AUDIO_MOVE_CLIP):
        clip_id = int(values[1])
        if op == ANIM_AUDIO_MOVE_CLIP:
            new_start = _req_num(values[2], "Clip start time is out of range", 0.0, anim_audio.TIME_LIMIT)
        if not any(c["id"] == clip_id for c in (track or {}).get("clips", [])):
            publish()
            return
        if op == ANIM_AUDIO_REMOVE_CLIP:
            _anim_audio_commit(app, publish, anim_audio.remove_clip(track, clip_id), "Removed audio clip from timeline.")
        else:
            _anim_audio_commit(app, publish, anim_audio.update_clip(track, clip_id, start_s=round(new_start, 4)),
                               f"Moved audio clip to {new_start:.2f} s.", merge_key=f"anim_audio:move_clip:{clip_id}")
    else:
        if not track:
            publish()
            return
        anim_audio_stop(app)
        app._anim_audio_wave_cache = None
        _anim_audio_commit(app, publish, anim_audio.clear_audio(track), "Cleared the Anim audio and its markers.")


def _anim_audio_post_ui(app, fn):
    root = getattr(app, "root", None)
    after = getattr(root, "after", None) if root is not None else None
    if callable(after):
        try:
            after(0, fn)
            return
        except Exception:
            pass
    fn()


def _resolve_sound_vpk(app):
    game = getattr(app, "game_path", None)
    raw = game.get().strip() if hasattr(game, "get") else (str(game).strip() if game else "")
    if raw:
        found = vpk_models.resolve_vpk(raw)
        if found is not None:
            return found
    return None


def _anim_audio_scan_sounds(app, publish):
    import threading
    if getattr(app, "_vpk_sounds_scanning", False):
        return
    app._vpk_sounds_scanning = True
    vpk_hint = _resolve_sound_vpk(app)

    def work():
        try:
            vpk_sounds.load_or_scan(vpk_hint)
        except Exception:
            LOG.debug("Background VPK sound scan failed", exc_info=True)
        finally:
            app._vpk_sounds_scanning = False
            _anim_audio_post_ui(app, publish)

    threading.Thread(target=work, name="dolly-vpk-sound-scan", daemon=True).start()


def _anim_audio_drop_sound(app, publish, sound_id: int, start_s: float, bus_code: int):
    import threading
    if sound_id < 0 or not 0.0 <= start_s <= anim_audio.TIME_LIMIT:
        raise ValueError("Invalid sound drop payload")
    bus_override = None if bus_code == 0 else ("voice" if bus_code == 1 else "sfx")
    vpk_hint = _resolve_sound_vpk(app)

    def work():
        try:
            catalog = vpk_sounds.load_or_scan(vpk_hint)
            row = catalog.by_id(sound_id)
            wav, dur = vpk_sounds.extract_sound_wav(
                catalog.vpk, row.path, ffmpeg=anim_audio_ffmpeg(app),
            )
            bus = bus_override or row.default_bus
            label = f"{row.hero_name} {row.convo_turn:02d}" if row.convo_turn else row.name

            def commit():
                cur = anim_audio.validate(getattr(app.project, "anim_audio", None))
                updated = anim_audio.add_clip(
                    cur, wav, bus=bus, start_s=round(start_s, 4),
                    duration_s=round(dur, 4), name=label,
                )
                _anim_audio_commit(app, publish, updated,
                                   f"Added {label} to {anim_audio.BUS_LABELS[bus]} at {start_s:.2f} s.")

            _anim_audio_post_ui(app, commit)
        except Exception as exc:
            err = str(exc)
            def report_err():
                app.status_text.set(f"Could not add sound: {err}")
                publish()
            _anim_audio_post_ui(app, report_err)

    threading.Thread(target=work, name="dolly-vpk-sound-drop", daemon=True).start()


def _anim_audio_drop_convo(app, publish, convo_idx: int, start_s: float, gap_s: float):
    import threading
    if convo_idx < 0 or not 0.0 <= start_s <= anim_audio.TIME_LIMIT:
        raise ValueError("Invalid conversation drop payload")
    gap = max(0.0, min(5.0, float(gap_s)))
    vpk_hint = _resolve_sound_vpk(app)

    def work():
        try:
            catalog = vpk_sounds.load_or_scan(vpk_hint)
            if convo_idx >= len(catalog.conversations):
                return
            convo = catalog.conversations[convo_idx]
            extracted: list[tuple[str, float, str]] = []
            for turn in convo.turns:
                wav, dur = vpk_sounds.extract_sound_wav(
                    catalog.vpk, turn.path, ffmpeg=anim_audio_ffmpeg(app),
                )
                label = f"{turn.hero_name} {turn.convo_turn:02d}" if turn.convo_turn else turn.name
                extracted.append((str(wav), float(dur), label))

            def commit():
                cur = anim_audio.validate(getattr(app.project, "anim_audio", None))
                cursor = max(0.0, start_s)
                for wav, dur, label in extracted:
                    cur = anim_audio.add_clip(
                        cur, wav, bus="voice", start_s=round(cursor, 4),
                        duration_s=round(dur, 4), name=label,
                    )
                    cursor += max(0.05, dur) + gap
                _anim_audio_commit(
                    app, publish, cur,
                    f"Added {convo.title} ({len(extracted)} turns) to Voice at {start_s:.2f} s.",
                )

            _anim_audio_post_ui(app, commit)
        except Exception as exc:
            err = str(exc)
            def report_err():
                app.status_text.set(f"Could not add conversation: {err}")
                publish()
            _anim_audio_post_ui(app, report_err)

    threading.Thread(target=work, name="dolly-vpk-convo-drop", daemon=True).start()


def _anim_audio_audition(app, publish, sound_id: int, convo_idx: int):
    import threading
    import time

    gen = int(getattr(app, "_anim_audition_gen", 0) or 0) + 1
    app._anim_audition_gen = gen
    player = getattr(app, "_anim_audition_player", None)
    if player is None:
        player = app._anim_audition_player = anim_audio.AnimAudioPlayer()
    player.stop()

    def set_state(playing: bool, label: str = "", dur_s: float = 0.0, pos_s: float = 0.0):
        seq = int((getattr(app, "_anim_audition_state", None) or {}).get("seq", 0)) + 1
        app._anim_audition_state = {
            "playing": playing, "label": label, "dur_s": dur_s, "pos_s": pos_s, "seq": seq,
        }
        _anim_audio_post_ui(app, publish)

    if sound_id < 0 and convo_idx < 0:
        set_state(False)
        return

    vpk_hint = _resolve_sound_vpk(app)

    def work():
        try:
            catalog = vpk_sounds.load_or_scan(vpk_hint)
            queue: list[tuple[object, str]] = []
            if convo_idx >= 0:
                if convo_idx >= len(catalog.conversations):
                    return
                for turn in catalog.conversations[convo_idx].turns:
                    lbl = f"{turn.hero_name} {turn.convo_turn:02d}" if turn.convo_turn else turn.name
                    queue.append((turn, lbl))
            else:
                row = catalog.by_id(sound_id)
                lbl = f"{row.hero_name} {row.convo_turn:02d}" if row.convo_turn else row.name
                queue.append((row, lbl))
            for row, lbl in queue:
                if getattr(app, "_anim_audition_gen", 0) != gen or getattr(app, "closed", False):
                    return
                wav, dur = vpk_sounds.extract_sound_wav(
                    catalog.vpk, row.path, ffmpeg=anim_audio_ffmpeg(app),
                )
                if getattr(app, "_anim_audition_gen", 0) != gen:
                    return
                player.load(str(wav), ffmpeg=anim_audio_ffmpeg(app))
                player.play(0.0, offset_s=0.0, gain_db=0.0, muted=False)
                set_state(True, lbl, float(dur), 0.0)
                end_at = time.monotonic() + max(0.15, float(dur)) + 0.12
                while time.monotonic() < end_at:
                    if getattr(app, "_anim_audition_gen", 0) != gen or getattr(app, "closed", False):
                        player.stop()
                        return
                    time.sleep(0.05)
            if getattr(app, "_anim_audition_gen", 0) == gen:
                set_state(False)
        except Exception:
            LOG.debug("In-game sound audition failed", exc_info=True)
            if getattr(app, "_anim_audition_gen", 0) == gen:
                set_state(False)

    threading.Thread(target=work, name="dolly-vpk-audition", daemon=True).start()


def _scene_open_face_capture(app, event, publish):
    raw = event.get("value", 0)
    if isinstance(raw, bool) or not isinstance(raw, (int, float)) or raw != 0 \
            or any(event.get("pose") or ()):
        raise ValueError("The Face Capture request is invalid")
    opener = getattr(app, "_open_face_capture", None)
    root = getattr(app, "root", None)
    after = getattr(root, "after", None)
    if callable(opener) and callable(after):
        after(0, opener)
        app.status_text.set("Opening Face Capture on the desktop.")
    else:
        app.status_text.set("Open Face Capture from the desktop File menu.")
    publish()


def _stage_fx_target(app, uid):
    if not uid:
        return None
    for obj in getattr(app.project, "objects", ()):
        if obj.uid == uid:
            return obj
    raise ValueError("The effect's target is not in the scene")


def _stage_fx_anchor(obj, anchor):
    if obj is None or not getattr(obj, "is_character", False):
        return "origin"
    return stage_fx.ANCHORS[int(anchor)]


def _stage_fx_world(app, obj, offset, time_s):
    """Where an attached cue's offset sits in the world (the object's shown
    position at ``time_s`` plus the offset), for a detach."""
    position = list(getattr(obj, "position", (0.0, 0.0, 0.0)))
    shown = anim_timeline.evaluate_move(_anim_of(app), obj.uid, time_s)
    if shown is not None:
        position = list(shown["position"])
    limit = stage_fx.POSITION_LIMIT
    return [min(limit, max(-limit, float(a) + float(b))) for a, b in zip(position, offset)]


def _stage_fx_muzzle_anchor(obj, path, anchor):
    """A shooting / muzzle-flash effect on a character snaps to its gun's
    muzzle (no offset); anything else keeps ``anchor``. Returns the anchor
    name and whether it snapped."""
    from . import vpk_clip_events
    name = anchor if isinstance(anchor, str) else _stage_fx_anchor(obj, anchor)
    if (obj is None or not getattr(obj, "is_character", False)
            or not vpk_clip_events.is_muzzle_fx(path) or name.startswith("muzzle")):
        return name, False
    return "muzzle", True


def _scene_anim_fx_add(app, event, publish):
    values = _scene_pose_values(event, 7)
    raw = event.get("value")
    if not stage_fx.valid_action(0, raw, values):
        raise ValueError("The effect request is invalid")
    if int(raw) == stage_fx.ADD_SENTINEL:
        raise ValueError("Choose an effect in Browse FX first")
    row = _stage_fx_catalog(app).by_id(int(raw))
    uid, anchor, start, length, *point = values
    obj = _stage_fx_target(app, int(uid))
    anchor_name, snapped = _stage_fx_muzzle_anchor(obj, row.path, anchor)
    if snapped:
        point = [0.0, 0.0, 0.0]
    timeline = _anim_of(app)
    cues, _index = stage_fx.add_cue(
        timeline.get("fx", []), row.path, start_s=start, duration_s=length, uid=int(uid),
        anchor=anchor_name, position=point,
        name=row.name)
    _anim_set(app, anim_timeline.set_fx(timeline, cues))
    where = f" on {obj.name or 'the object'}" if obj is not None else ""
    _scene_changed(app, publish, f"Added {row.name}{where} at {start:.2f} s.")


def _stage_archive(app):
    from . import source2_assets
    try:
        vpk = getattr(_scene_catalog(app), "vpk", None)
    except (OSError, ValueError):
        return None
    return source2_assets.open_archive(vpk)


def _stage_fx_add_many(app, publish, timeline, rows, message):
    cues = timeline.get("fx", [])
    room = stage_fx.MAX_FX_CUES - len(cues)
    if room <= 0:
        raise ValueError(f"The timeline holds at most {stage_fx.MAX_FX_CUES} effects")
    added = min(len(rows), room)
    for row in rows[:added]:
        path = row.pop("path")
        cues, _index = stage_fx.add_cue(cues, path, name=stage_fx.display_name(path), **row)
    _anim_set(app, anim_timeline.set_fx(timeline, cues))
    text = message(added) if callable(message) else message
    if len(rows) > room:
        text += f" ({len(rows) - room} more did not fit)"
    _scene_changed(app, publish, text + ".")


def _scene_anim_clip_fx(app, publish, strip_index):
    timeline = _anim_of(app)
    strips = timeline.get("clips", [])
    if strip_index >= len(strips):
        raise ValueError("Choose a clip strip first")
    strip = strips[strip_index]
    obj = _stage_fx_target(app, int(strip["uid"]))
    path = strip.get("path") or _scene_clip_path(app, strip.get("clip_id"))
    label = vpk_clip_events.clip_label(path) if path else "this clip"
    archive = _stage_archive(app) if path else None
    if archive is None:
        raise ValueError("The stock Deadlock VPK is needed to read the clip's FX events")
    events = vpk_clip_events.read_clip_events(archive, path)
    rows = (vpk_clip_events.clip_fx_cues(strip, events, limit=vpk_clip_events.MAX_EVENTS)
            if events is not None else [])
    rows = [row for row in rows if archive.exists(row["path"] + "_c")]
    if not rows:
        app.status_text.set("No stock FX events in this clip.")
        publish()
        return
    for row in rows:
        row["uid"] = obj.uid
        row["anchor"] = _stage_fx_anchor(obj, stage_fx.ANCHORS.index(row["anchor"]))
        row["anchor"], _snapped = _stage_fx_muzzle_anchor(obj, row["path"], row["anchor"])
    _stage_fx_add_many(
        app, publish, timeline, rows,
        lambda n: f"Added {n} FX {'cue' if n == 1 else 'cues'} from {label}")


def _scene_anim_muzzle(app, publish, values):
    _op, uid, start, anchor, length, *_rest = values
    obj = _stage_fx_target(app, int(uid))
    if not getattr(obj, "is_character", False):
        raise ValueError("A muzzle flash rides a character")
    archive = _stage_archive(app)
    path = vpk_clip_events.muzzle_flash_for(getattr(obj, "model", ""),
                                            archive.exists if archive is not None else None)
    row = {"path": path, "start_s": start, "duration_s": length, "uid": obj.uid,
           "anchor": stage_fx.ANCHORS[int(anchor)]}
    name = obj.name or "the character"
    _stage_fx_add_many(app, publish, _anim_of(app), [row],
                       f"Added a muzzle flash on {name} at {start:.2f} s")


def _scene_anim_fx_edit(app, event, publish):
    values = _scene_pose_values(event, 7)
    raw = event.get("value")
    if not stage_fx.valid_action(1, raw, values):
        raise ValueError("The effect edit is invalid")
    op = int(values[0])
    if op == stage_fx.EDIT_CLIP_FX:
        _scene_anim_clip_fx(app, publish, int(values[1]))
        return
    if op == stage_fx.EDIT_MUZZLE:
        _scene_anim_muzzle(app, publish, values)
        return
    timeline = _anim_of(app)
    cues = timeline.get("fx", [])
    index = int(raw)
    if index >= len(cues):
        raise ValueError("Choose an effect on the timeline first")
    cue, message, merge_key = cues[index], None, None
    if op == stage_fx.EDIT_PLACE:
        which = int(values[4])
        updated = stage_fx.place_cue(cues, index, which, values[1:4])
        if which == stage_fx.PLACE_RESET:
            message = f"{cue['name']} is back on its anchor."
        else:
            merge_key = f"fx:{cue['id']}:place:{which}" if values[6] else None
    elif op == stage_fx.EDIT_DELETE:
        updated = stage_fx.delete_cue(cues, index)
        message = f"Removed {cue['name']} from the timeline."
    elif op == stage_fx.EDIT_MOVE:
        updated = stage_fx.update_cue(cues, index, start_s=values[1], duration_s=values[2])
        message = f"{cue['name']} plays {values[1]:.2f} s to {values[1] + values[2]:.2f} s."
    elif op == stage_fx.EDIT_CP_KEY:
        cp = int(values[1])
        updated = stage_fx.set_cp_key(
            cues, index, cp, values[2], values[3:6], interp=stage_fx.CP_INTERP_MODES[int(values[6])])
        message = f"{cue['name']} CP{cp} key set at {values[2]:.2f} s."
    elif op == stage_fx.EDIT_CP_TRACK:
        cp, subop = int(values[1]), int(values[2])
        if subop == stage_fx.CP_TRACK_SET:
            tuid = int(values[4])
            tobj = _stage_fx_target(app, tuid)
            updated = stage_fx.set_cp_track(
                cues, index, cp, interp=stage_fx.CP_INTERP_MODES[int(values[3])],
                target_uid=tuid, target_anchor=_stage_fx_anchor(tobj, values[5]))
            message = f"{cue['name']} CP{cp} updated."
        elif subop == stage_fx.CP_TRACK_DELETE_KEY:
            updated = stage_fx.delete_cp_key(cues, index, cp, values[3])
            message = f"Removed {cue['name']} CP{cp} key."
        else:
            updated = stage_fx.clear_cp_track(cues, index, cp)
            message = f"Cleared {cue['name']} CP{cp}."
    else:
        uid = int(values[1])
        obj = _stage_fx_target(app, uid)
        position = list(cue["position"])
        if uid != cue["uid"]:
            if obj is not None:
                position = [0.0, 0.0, 0.0]
            else:
                prev = next((o for o in getattr(app.project, "objects", ()) if o.uid == cue["uid"]), None)
                if prev is not None:
                    position = _stage_fx_world(app, prev, cue["position"], cue["start_s"])
        track = int(values[5])
        updated = stage_fx.update_cue(cues, index, uid=uid, anchor=_stage_fx_anchor(obj, values[2]),
                                      position=position, scale=values[3], cp1_radius=values[4], track=track)
        if uid != cue["uid"]:
            message = (f"{cue['name']} rides {obj.name or 'the object'}." if obj is not None
                       else f"{cue['name']} stays in the world.")
        elif track != int(cue.get("track", 0)):
            message = f"{cue['name']} moved to FX {track + 1}."
        else:
            merge_key = f"fx:{cue['id']}:tune"
    if updated == cues:
        return
    _anim_set(app, anim_timeline.set_fx(timeline, updated))
    _scene_changed(app, publish, message, merge_key=merge_key)


def _native_operation(app, label, function, bridge, *, complete=None):
    def run():
        try:
            return function()
        except Exception:
            try:
                state = bridge.editor_status()
                # F9 suspends input optimistically before the worker runs.
                # A failed opening must not be mistaken for confirmed
                # game-UI ownership; keep Dolly's retry controls available.
                confirmed_ui = app.controller.status().get("game_ui_visible", False)
                unprobed_disabled = (state.get("input_mode") == "disabled"
                                     and getattr(app.controller, "_probe_result", None) is None)
                owner = ("console" if state.get("console_open")
                         else "game_ui" if confirmed_ui
                         else "disabled" if unprobed_disabled
                         else "panel")
                bridge.configure_editor(owner=owner)
            except (RuntimeError, ValueError, OSError):
                LOG.exception("Could not restore native input after a failed action")
            raise
    return app._submit(label, run) if complete is None else app._submit(label, run, complete)


def _pose_matches_key(app, index, pose):
    try:
        key = app.project.keyframes[index]
    except (IndexError, TypeError):
        return False
    for axis, name in enumerate(("x", "y", "z", "pitch", "yaw", "roll")):
        if not math.isfinite(pose[axis]):
            return False
        tolerance = 1.0 if axis < 3 else .05
        difference = pose[axis] - channel_value(key, name)
        if axis >= 3:
            difference = (difference + 180) % 360 - 180
        if abs(difference) > tolerance:
            return False
    return True


PARKED_TICK_TOLERANCE = 4


def _replay_tick(app, bridge):
    try:
        status = bridge.status() if bridge is not None else app.controller.status()
        tick = status.get("tick")
    except Exception:  # noqa: BLE001 - an unreadable tick only disables parked edits
        return None
    if isinstance(tick, bool) or not isinstance(tick, (int, float)) or not math.isfinite(tick):
        return None
    return tick


def _tick_matches_key(app, index, tick):
    if tick is None:
        return False
    try:
        project = app.project
        key = project.keyframes[index]
        key_tick = project.start_tick + key.time * project.tick_rate
    except (IndexError, TypeError, AttributeError):
        return False
    return abs(tick - key_tick) <= PARKED_TICK_TOLERANCE


_COLLAB_LOCAL_ACTIONS = frozenset({
    "scene_sandbox_active", "scene_sandbox_select", "scene_sandbox_request_thumbnail",
    "scene_sandbox_prewarm", "scene_sandbox_toggle_favorite", "scene_sandbox_focus_camera",
    "scene_anim_fx_favorite", "scene_anim_audio", "scene_open_face_capture",
    "object_picker_open", "object_picker_cancel", "object_select",
}) | frozenset(DEMO_WORKSPACE_ACTIONS)
_COLLAB_LOCAL_OPS = {
    "scene_anim_timeline": frozenset({1, 3}),
    "scene_anim_camera": frozenset({0}),
}
_COLLAB_CAMERA_ACTIONS = frozenset({
    "capture", "replace", "replace_time", "set_camera_interpolation",
    "delete_camera", "clear_camera_path", "reset_camera_path", "set_camera_time",
    "set_camera_roll", "set_camera_position", "set_camera_curve_value", "set_camera_position_tangents",
    "set_camera_ease", "set_framing", "undo_shot", "redo_shot",
    "set_attach_target", "set_attach_point", "set_attach_offsets", "set_attach_smoothing",
    "set_attach_hide", "attach_cycle_target", "attach_cycle_point", "attach_reset",
    "attach_snap", "set_attach_bone", "set_source_blend", "set_attach_vertical_aim_lock",
    "set_attach_dead_eyes",
    "set_camera_look_at", "set_camera_focus_target", "set_camera_shake",
    "pip_camera_edit", "apply_camera_rig",
    "set_wave2_camera", "move_spline_node", "set_cut_attach",
    "set_pov_smoothing", "set_physical_shake", "set_projectile_follow_v2",
    "unified_timeline_history",
})
_COLLAB_VIEWER_ONLY_BLOCKED = frozenset({
    "start_video", "take_screenshot", "export_blender", "export_vnmclip_mod",
    "set_video_fps", "set_video_bitrate", "set_video_encoder", "set_video_fixed_step",
    "set_video_speed", "set_video_depth", "set_video_depth_exr",
    "set_video_shutter_samples", "set_video_shutter_angle",
    "set_video_layer_world", "set_video_layer_players", "set_video_layer_effects",
    "set_video_aov",
    "set_video_source", "set_pov_duration", "set_pause_after_capture",
    "set_video_ae_camera", "set_video_usd_camera", "set_video_sfx_ref",
    "set_framing_guide", "set_camera_look_at", "set_camera_focus_target",
    "set_citadel_dof_enabled", "set_citadel_dof_sensor_size", "set_citadel_dof_focus_distance",
    "set_particle_preset", "set_particle_intensity", "set_confetti_enabled",
    "set_confetti_spawn_height", "set_confetti_despawn_on_ground", "set_debug_view",
    "toggle_citadel_glow", "toggle_healthbars", "near_player_opacity_fix",
    "destroy_ragdolls", "reshade",
    "set_wave2_post_fx", "set_shader_curve", "scene_pose_library_v2",
    "set_post_fx_optics",
    "set_actor_look", "reserved_vdb_volume", "set_dxr_sun",
}) | frozenset(DOF_ACTIONS) | frozenset(CINEMA_ACTIONS) | frozenset(LENS_ACTIONS) \
   | frozenset(STAGE_SETTING_ACTIONS) | frozenset(SCENE_APPEARANCE_EXTRA_ACTIONS) \
   | frozenset(EXPOSURE_AND_PLATE_ACTIONS) | frozenset(POST_FX_ACTIONS) \
   | frozenset(FX_FILTER_ACTIONS)
# Actions that change one placed object (``value`` is its index): refused while
# another peer holds that object's lock. ``scene_sandbox_attach`` packs its
# indices and is handled on its own; ``scene_sandbox_clear_all`` is refused while
# any object is locked.
_COLLAB_LOCKED_ACTIONS = frozenset({
    "scene_sandbox_transform", "scene_sandbox_delete", "scene_sandbox_rename",
    "scene_sandbox_aim_from_camera", "scene_sandbox_add_three_point_rig",
    "scene_sandbox_set_color", "scene_sandbox_set_cone", "scene_sandbox_set_flags",
    "scene_sandbox_set_intensity", "scene_sandbox_set_light_type", "scene_sandbox_set_model",
    "scene_sandbox_set_radius", "scene_sandbox_set_softness",
    "scene_sandbox_set_mesh_look",
    "scene_sandbox_rig_bone", "scene_sandbox_rig_clip", "scene_sandbox_rig_cloth",
    "scene_sandbox_rig_control", "scene_sandbox_rig_detail", "scene_sandbox_rig_face_pins",
    "scene_sandbox_rig_freeze", "scene_sandbox_rig_ik", "scene_sandbox_rig_ik_space",
    "scene_sandbox_rig_mesh_groups", "scene_sandbox_rig_mirror",
    "scene_sandbox_rig_pose_lib", "scene_sandbox_rig_preset", "scene_sandbox_rig_prop",
    "scene_sandbox_rig_reset", "object_transform", "object_delete",
})


def _event_op(event):
    pose = (event or {}).get("pose") or ()
    try:
        op = pose[0]
    except (IndexError, TypeError):
        return None
    if isinstance(op, bool) or not isinstance(op, (int, float)) or not math.isfinite(op) or op != int(op):
        return None
    return int(op)


def collab_stage_edit(action, event=None) -> bool:
    if action in _COLLAB_LOCAL_ACTIONS:
        return False
    if action in _COLLAB_LOCAL_OPS:
        return _event_op(event) not in _COLLAB_LOCAL_OPS[action]
    return (action.startswith(("scene_sandbox_", "scene_anim_", "object_"))
            or action in WEATHER_FIELDS or action in SURFACE_ACTIONS
            or action in ATMOSPHERE_ACTIONS or action in ATMOSPHERE_EXTRA_ACTIONS
            or action == "scene_curve_sculpt"
            or action in STAGE_CONSTRAINT_ACTIONS or action in HERO_TAKE_ACTIONS
            or action in RAGDOLL_SETTLE_ACTIONS
            or (action in POST_FX_ACTIONS and action != "browse_post_fx_lut")
            or action == "set_post_fx_optics"
            or action == "map_edit_action"
            or (action in FX_FILTER_ACTIONS and action != "set_fx_solo"))


def _collab_session(app):
    session = getattr(app, "collab_session", None)
    return session if session is not None and getattr(session, "connected", False) is True else None


def _collab_lock_targets(app, action, event):
    if action == "scene_sandbox_attach":
        try:
            index, op, parent, _target = rig_pose.decode_attach_request(event.get("value"))
        except (ValueError, TypeError):
            return []
        indices = (index, parent) if op == rig_pose.ATTACH_OP_ATTACH else (index,)
        return [uid for uid in (_scene_uid(app, i) for i in indices) if uid]
    if action not in _COLLAB_LOCKED_ACTIONS:
        return []
    try:
        uid = _scene_uid(app, _scene_index(event))
    except ValueError:
        return []
    return [uid] if uid else []


def _collab_guard(app, action, event):
    session = _collab_session(app)
    if session is None:
        return
    shared = collab_stage_edit(action, event)
    if not shared and action not in _COLLAB_CAMERA_ACTIONS and action not in _COLLAB_VIEWER_ONLY_BLOCKED:
        return
    if session.is_read_only_viewer() is True:
        raise ValueError("Read-only: the host made you a Viewer in this Stage Collab room.")
    if (getattr(session, "mirroring_timeline", False) is True
            and (action in _COLLAB_CAMERA_ACTIONS or (shared and action.startswith("scene_anim_")))):
        name = session.mirror_peer_name() or "the followed collaborator"
        raise ValueError(f"Viewing {name}'s timeline — click Copy to mine or Stop following "
                         "to edit your own.")
    if not shared or getattr(session, "is_host", False) is True:
        return
    for uid in _collab_lock_targets(app, action, event):
        if session.locked_by_other(uid):
            raise ValueError(f"Locked: {session.lock_owner_name(uid)} is moving that object.")
    if action == "scene_sandbox_clear_all":
        held = getattr(session, "locked_uids_by_others", None)
        locked = held() if callable(held) else set()
        placed = {int(getattr(obj, "uid", 0) or 0) for obj in getattr(app.project, "objects", None) or ()}
        uid = next(iter(sorted(locked & placed)), 0)
        if uid:
            raise ValueError(f"Locked: {session.lock_owner_name(uid)} is moving an object; "
                             "clear the Stage once they let go.")


def _collab_after(app, action, event):
    session = _collab_session(app)
    if session is None:
        return
    if action in ("scene_sandbox_select", "object_select"):
        try:
            session.set_selected(_scene_uid(app, _scene_index(event)))
        except ValueError:
            pass
        return
    if not collab_stage_edit(action, event):
        if action in _COLLAB_CAMERA_ACTIONS:
            session.sync_local_project(app.project)
        return
    if action in ("scene_sandbox_transform", "object_transform"):
        try:
            index = _scene_index(event)
        except ValueError:
            index = -1
        uid = _scene_uid(app, index)
        if uid:
            name = getattr(app.project.objects[index], "name", "") or f"object {uid}"
            session.note_drag(uid, name)
    elif action.startswith("scene_sandbox_rig"):
        session.set_activity("Posing a character")
    elif action in WEATHER_FIELDS or action in SURFACE_ACTIONS:
        session.set_activity("Tweaking weather")
    elif action in ATMOSPHERE_ACTIONS or action in ATMOSPHERE_EXTRA_ACTIONS:
        session.set_activity("Tweaking sky & fog")
    elif action in POST_FX_ACTIONS or action == "set_post_fx_optics":
        session.set_activity("Grading the look")
    elif action in FX_FILTER_ACTIONS:
        session.set_activity("Filtering effects")
    elif action.startswith("scene_anim_"):
        session.set_activity("Animating")
    elif action.startswith(("scene_sandbox_set_", "scene_sandbox_place_light")):
        session.set_activity("Lighting")
    session.sync_local_project(app.project)


def _collab_int(value, label, low=0, high=0xFFFFFFFF):
    if (isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value)
            or value != int(value) or not low <= value <= high):
        raise ValueError(f"Stage Collab {label} is invalid.")
    return int(value)


def _collab_command(app, event, publish):
    from . import collab_protocol as cp, collab_wire
    from .editor_wire import COLLAB_OPS
    pose = list(event.get("pose") or ())
    if not pose:
        raise ValueError("Stage Collab command is missing its operation.")
    op = COLLAB_OPS[_collab_int(pose[0], "operation", 0, len(COLLAB_OPS) - 1)]
    value = event.get("value", 0)
    arg = pose[1] if len(pose) > 1 else 0
    if op == "open_desktop_dialog":
        opener = getattr(app, "_open_stage_collab", None)
        if not callable(opener):
            raise ValueError("Open Stage Collab from the desktop File menu.")
        root = getattr(app, "root", None)
        after = getattr(root, "after", None)
        if callable(after):
            after(0, opener)
        else:
            opener()
        app.status_text.set("Stage Collab is open on the desktop.")
        publish()
        return
    session = getattr(app, "collab_session", None)
    if session is None:
        raise ValueError("Stage Collab is not available in this build.")
    lan = _collab_int(value, "mode", 0, 1) == 1 if op in ("host_room", "join_room") else False
    if op == "host_room":
        role = "editor" if _collab_int(arg, "default role", 0, 1) else "viewer"
        stage_map = getattr(getattr(app, "controller", None), "_stage_map", None) or ""
        if lan:
            session.host_lan(project=app.project, default_role=role, map_name=stage_map)
        else:
            session.host_relay(app.project, default_role=role, map_name=stage_map)
        app.status_text.set("Opening a Stage Collab room...")
    elif op == "join_room":
        if len(pose) < 4:
            raise ValueError("Stage Collab join is missing its room code.")
        code = collab_wire.decode_room_code_chunks(pose[1:1 + collab_wire.COLLAB_CODE_CHUNKS])
        if not code:
            raise ValueError("Enter a room code to join.")
        if lan and ":" in code and not cp.is_room_code(code):
            session.lan_host = code
            app.status_text.set(f"LAN host set to {code}. Now enter the room code.")
            publish()
            return
        if lan:
            session.join_lan(session.lan_host, code, app.project)
        else:
            session.join_relay(code, app.project)
        app.status_text.set("Joining the Stage Collab room...")
    elif op == "leave_room":
        session.leave(wait=False)
        app.status_text.set("Left the Stage Collab room.")
    elif op == "copy_code":
        text = session.share_text()
        if not text:
            raise ValueError("Host or join a room first.")
        root = getattr(app, "root", None)
        if root is not None:
            root.clipboard_clear()
            root.clipboard_append(text)
        app.status_text.set(f"Copied {text} to the clipboard.")
    elif op == "jump_to_peer":
        session.jump_to_peer(_collab_int(value, "peer"))
    elif op == "follow_peer":
        session.follow(_collab_int(value, "peer"))
    elif op == "set_role":
        session.set_peer_role(_collab_int(value, "peer"),
                              "editor" if _collab_int(arg, "role", 0, 1) else "viewer")
    elif op == "workshop_mode":
        session.set_workshop_mode("editor" if _collab_int(value, "default role", 0, 1) else "viewer",
                                  apply_to_existing=bool(_collab_int(arg, "apply flag", 0, 1)))
    elif op == "kick_peer":
        session.kick_peer(_collab_int(value, "peer"))
    elif op == "summon_all":
        session.summon_all()
    elif op == "drag_lock":
        uid = _collab_int(value, "object", 1)
        if _collab_int(arg, "lock flag", 0, 1):
            name = next((obj.name for obj in getattr(app.project, "objects", ()) if obj.uid == uid), "")
            session.acquire_lock(uid, name)
        else:
            session.release_lock(uid)
    elif op == "copy_peer_timeline":
        session.copy_peer_timeline(_collab_int(value, "peer", 1))
        app.status_text.set("Copied the collaborator's timeline into yours.")
    elif op == "push_timeline_all":
        session.push_timeline_to_room()
        app.status_text.set("Pushed your timeline to the room.")
    elif op == "set_display_name":
        _collab_set_display_name(app, session, _collab_int(value, "name mode", 0, 1) == 1, pose)
    elif op == "set_passcode":
        if len(pose) < 2:
            raise ValueError("Stage Collab passcode is missing.")
        session.set_passcode(collab_wire.decode_room_code_chunks(pose[1:1 + collab_wire.COLLAB_CODE_CHUNKS]))
        app.status_text.set("Room passcode set." if session.passcode else "Room passcode cleared.")
    elif op == "set_timeline_mirror":
        session.set_timeline_mirror(_collab_int(value, "mirror flag", 0, 1) == 1)
        app.status_text.set("Following shows the collaborator's timeline." if session.mirror_timeline
                            else "Following keeps your own timeline.")
    elif op == "set_local_playback":
        session.set_local_playback(playing=_collab_int(value, "playing flag", 0, 1) == 1,
                                   playhead_s=_collab_seconds(arg, "playhead"),
                                   loop=_collab_int(pose[2] if len(pose) > 2 else 0, "loop flag", 0, 1) == 1,
                                   duration_s=_collab_seconds(pose[3] if len(pose) > 3 else 0, "duration"),
                                   clean_view=_collab_int(pose[4] if len(pose) > 4 else 0, "clean view flag", 0, 1) == 1)
        return
    publish()


def _collab_seconds(value, label):
    if (isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value)
            or not 0.0 <= value <= 86400.0):
        raise ValueError(f"Stage Collab {label} is invalid.")
    return float(value)


def _collab_set_display_name(app, session, use_steam, pose):
    from . import collab_wire, settings
    if use_steam:
        name = settings.default_collab_display_name()
    else:
        if len(pose) < 2:
            raise ValueError("Stage Collab display name is missing.")
        name = collab_wire.decode_room_code_chunks(pose[1:1 + collab_wire.COLLAB_CODE_CHUNKS])
    name = session.set_display_name(name) or name
    prefs = getattr(app, "collab_prefs", None)
    try:
        updated = settings.CollabPrefs(
            collab_display_name=name,
            collab_relay_url=getattr(prefs, "collab_relay_url", "") or getattr(session, "relay_url", "") or "",
            collab_lan_port=getattr(prefs, "collab_lan_port", None) or getattr(session, "lan_port", 47830))
        settings.save_collab_prefs(updated)
        app.collab_prefs = updated
    except (OSError, ValueError) as exc:
        LOG.warning("Stage Collab display name not saved: %s", exc)
    app.status_text.set(f"Stage Collab name: {name}" + (" (from Steam)" if use_steam else ""))


def _post_fx_index(value, label):
    if (isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value)
            or value != int(value)):
        raise ValueError(f"{label} is invalid.")
    return int(value)


def _post_fx_recording(app):
    video = getattr(app, "video_export", None)
    state = video.status().get("state") if video is not None else None
    return (state in ACTIVE_STATES or getattr(app, "_layer_queue", None)
            or getattr(app, "_active_layer_take", None)
            or getattr(app, "_still_run", None) is not None)


def _post_fx_commit(app, settings, publish, message):
    app.project = replace(app.project, post_fx=settings.validate())
    app._mark_dirty()
    app.status_text.set(message)
    refresh = getattr(app, "_refresh_post_fx", None)
    if callable(refresh):
        refresh()
    publish()
    return post_fx


def _post_fx_action(app, event, publish):
    action = event["action"]
    if getattr(app, "playing", False) or _post_fx_recording(app):
        app.status_text.set("Stop playback or recording before changing Post-FX.")
        publish()
        return
    current = getattr(app.project, "post_fx", post_fx.POST_FX_DEFAULT)
    pose = event.get("pose") or ()
    if action == "set_post_fx_toggle":
        index = _post_fx_index(event.get("value"), "Post-FX switch")
        on = pose[0] if len(pose) else None
        if on not in (0, 1):
            raise ValueError("Post-FX switches must be on or off.")
        settings = current.with_toggle(index, bool(on))
        label = post_fx.TOGGLE_LABELS[index]
        _post_fx_commit(app, settings, publish, f"{label} {'on' if on else 'off'}.")
    elif action == "set_post_fx_scalar":
        index = _post_fx_index(event.get("value"), "Post-FX control")
        if not len(pose):
            raise ValueError("Post-FX value is missing.")
        settings = current.with_scalar(index, pose[0])
        _post_fx_commit(app, settings, publish, "Post-FX updated.")
    elif action == "set_post_fx_warp_mode":
        index = _post_fx_index(event.get("value"), "Lens warp mode")
        settings = current.with_warp_mode(index)
        _post_fx_commit(app, settings, publish,
                        f"Lens warp: {post_fx.WARP_LABELS[settings.warp_mode]}.")
    elif action == "set_post_fx_optics":
        op = event.get("value")
        if isinstance(op, bool) or not isinstance(op, (int, float)) or op != int(op) or not 0 <= int(op) <= 4:
            raise ValueError("Invalid Post-FX optics op.")
        op_i = int(op)
        from dataclasses import replace as _pfx_replace
        if op_i == 0:
            on = bool(pose[0]) if len(pose) else False
            settings = _pfx_replace(current, moustache_enabled=on).validate()
            _post_fx_commit(app, settings, publish, f"Moustache warp {'on' if on else 'off'}.")
        elif op_i == 1:
            if len(pose) < 2:
                raise ValueError("Moustache warp k1/k2 missing.")
            k1 = max(-0.35, min(0.35, float(pose[0])))
            k2 = max(-0.25, min(0.25, float(pose[1])))
            settings = _pfx_replace(current, moustache_enabled=True, warp_k1=k1, warp_k2=k2).validate()
            _post_fx_commit(app, settings, publish, "Moustache lens warp updated.")
        elif op_i == 2:
            on = bool(pose[0]) if len(pose) else False
            settings = _pfx_replace(current, glass_edge_enabled=on).validate()
            _post_fx_commit(app, settings, publish, f"Glass-edge optics {'on' if on else 'off'}.")
        elif op_i == 3:
            if len(pose) < 4:
                raise ValueError("Glass-edge parameters missing.")
            settings = _pfx_replace(
                current, glass_edge_enabled=True,
                edge_ca=max(0.0, min(1.0, float(pose[0]))),
                edge_softness=max(0.0, min(1.0, float(pose[1]))),
                glass_rim=max(0.0, min(1.0, float(pose[2]))),
                barrel_ring=max(0.0, min(1.0, float(pose[3]))),
            ).validate()
            _post_fx_commit(app, settings, publish, "Glass-edge optics updated.")
        elif op_i == 4:
            on = bool(pose[0]) if len(pose) else True
            settings = _pfx_replace(current, still_warp=on).validate()
            _post_fx_commit(app, settings, publish, f"High-res still warp {'on' if on else 'off'}.")
    elif action == "set_post_fx_lut_preset":
        index = _post_fx_index(event.get("value"), "LUT preset")
        if index == post_fx.CUSTOM_PRESET and not current.lut_file:
            _post_fx_browse(app, publish)
            return
        settings = current.with_preset(index)
        label = post_fx.PRESET_LABELS[settings.lut_preset]
        if settings.lut_preset == "custom":
            label = settings.lut_file
        _post_fx_commit(app, settings, publish, f"Color LUT: {label}.")
    elif action == "browse_post_fx_lut":
        if event.get("value") != 0:
            raise ValueError("Load .cube takes no value.")
        _post_fx_browse(app, publish)
    elif action == "reset_post_fx":
        if event.get("value") != 0:
            raise ValueError("Reset Post-FX takes no value.")
        from . import wave2_wire
        w2 = dict(getattr(app, "_wave2_post_fx", None) or wave2_wire.default_post_fx_ext())
        rays_were_on = bool(w2.get("god_rays"))
        if rays_were_on:
            w2["god_rays"] = False
            w2["god_rays_intensity"] = 0.55
            w2["god_rays_decay"] = 0.94
            w2["god_rays_tint"] = 0.35
            app._wave2_post_fx = w2
            bridge_obj = getattr(getattr(app, "controller", None), "native_bridge", None)
            if bridge_obj is not None and hasattr(bridge_obj, "configure_wave2_post_fx"):
                bridge_obj.configure_wave2_post_fx(w2)
        if current == post_fx.POST_FX_DEFAULT:
            app.status_text.set("Post-FX reset; every effect is off." if rays_were_on
                                else "Post-FX is already off.")
            publish()
            return
        _post_fx_commit(app, post_fx.POST_FX_DEFAULT, publish, "Post-FX reset; every effect is off.")


def _post_fx_browse(app, publish):
    root = getattr(app, "root", None)
    after = getattr(root, "after", None)
    if not callable(after):
        app.status_text.set("Load a .cube file from the desktop Look page.")
        publish()
        return
    if getattr(app, "_post_fx_dialog_pending", False):
        return
    app._post_fx_dialog_pending = True
    app.status_text.set("Choose a .cube LUT on the desktop.")
    publish()

    def browse():
        try:
            path = _post_fx_choose_file(app)
        finally:
            app._post_fx_dialog_pending = False
        if not path:
            app.status_text.set("No .cube chosen; the LUT is unchanged.")
            publish()
            return
        if getattr(app, "playing", False) or _post_fx_recording(app):
            app.status_text.set("Stop playback or recording before changing Post-FX.")
            publish()
            return
        try:
            _collab_guard(app, "browse_post_fx_lut", {"action": "browse_post_fx_lut", "value": 0})
        except (ValueError, PermissionError, RuntimeError) as exc:
            app.status_text.set(str(exc))
            publish()
            return
        post_fx_import(app, path, publish)

    after(0, browse)


def _post_fx_choose_file(app):
    from tkinter import filedialog
    kwargs = dict(parent=getattr(app, "root", None), title="Load a .cube LUT",
                  filetypes=(("3D LUT", "*.cube"), ("All files", "*.*")))
    try:
        from .gui import _run_file_dialog
    except ImportError:
        return filedialog.askopenfilename(**kwargs)
    return _run_file_dialog(app, filedialog.askopenfilename, **kwargs)


def post_fx_import(app, path, publish):
    try:
        name = post_fx.import_cube_file(path)
    except ValueError as exc:
        app.status_text.set(f"LUT not loaded: {exc}")
        publish()
        return None
    current = getattr(app.project, "post_fx", post_fx.POST_FX_DEFAULT)
    settings = current.with_preset(post_fx.CUSTOM_PRESET, lut_file=name)
    _post_fx_commit(app, settings, publish, f"Color LUT: {name}.")
    return name


def _fx_filter_row(app, event, hash_value):
    rows = getattr(app, "_fx_filter_rows", None) or ()
    value = event.get("value")
    if isinstance(value, (int, float)) and not isinstance(value, bool) and value == int(value) \
            and 0 <= int(value) < len(rows) and rows[int(value)].hash == hash_value:
        return rows[int(value)]
    for row in rows:
        if row.hash == hash_value:
            return row
    raise ValueError("That effect is no longer listed; pick it again.")


def fx_filter_effective(app):
    saved = getattr(getattr(app, "project", None), "fx_filter", fx_filter.FX_FILTER_DEFAULT)
    if not isinstance(saved, fx_filter.FxFilter):
        saved = fx_filter.FX_FILTER_DEFAULT
    session = _collab_session(app)
    if session is not None and getattr(session, "connected", False) and session.is_read_only_viewer():
        return saved
    solo = getattr(app, "_fx_solo", "") or ""
    return replace(saved, solo=solo) if solo else saved


def _fx_filter_commit(app, saved, solo, publish, message):
    saved = replace(saved, solo="").validate()
    if saved != getattr(app.project, "fx_filter", fx_filter.FX_FILTER_DEFAULT):
        app.project = replace(app.project, fx_filter=saved)
        app._mark_dirty()
    app._fx_solo = solo
    remember = getattr(getattr(app, "controller", None), "remember_demo_fx_filter", None)
    if callable(remember):
        try:
            remember(saved)
        except Exception:  # noqa: BLE001 - the workspace never blocks a filter edit
            LOG.debug("Replay workspace could not remember the FX filter", exc_info=True)
    app.status_text.set(message)
    from .editor_publication import apply_fx_filter, publish_fx_filter
    apply_fx_filter(app, force=True)
    publish_fx_filter(app, force=True)
    publish()


def _fx_filter_action(app, event, publish):
    action = event["action"]
    pose = event.get("pose") or ()
    if action == "set_fx_solo" and len(pose) >= 3 and pose[2] == 1 and event.get("value") == 0:
        app._fx_hover_blink_hash = 0
        app._fx_hover_blink_started = 0.0
        from .editor_publication import apply_fx_filter
        apply_fx_filter(app, force=True)
        return
    if getattr(app, "playing", False) or _post_fx_recording(app):
        app.status_text.set("Stop playback or recording before changing the FX filter.")
        publish()
        return
    current = fx_filter_effective(app)
    saved = current.saved
    solo = current.solo
    if action == "set_fx_hidden":
        if len(pose) < 3 or pose[0] not in (0, 1):
            raise ValueError("Hiding an effect needs the effect and on or off.")
        row = _fx_filter_row(app, event, fx_filter.join_hash(pose[1], pose[2]))
        saved = saved.with_hidden(row.path, bool(pose[0]))
        if pose[0] and solo == row.path:
            solo = ""
        _fx_filter_commit(app, saved, solo, publish,
                          f"{row.name} {'hidden' if pose[0] else 'shown'}.")
    elif action == "set_fx_solo":
        value = event.get("value")
        is_blink = len(pose) >= 3 and pose[2] == 1
        if is_blink:
            if value == 0:
                app._fx_hover_blink_hash = 0
                app._fx_hover_blink_started = 0.0
                from .editor_publication import apply_fx_filter
                apply_fx_filter(app, force=True)
                return
            if value != 1 or len(pose) < 2:
                raise ValueError("Hover blink needs an effect.")
            blink_hash = fx_filter.join_hash(pose[0], pose[1])
            if not blink_hash:
                raise ValueError("Hover blink needs a valid effect id.")
            import time as _time
            app._fx_hover_blink_hash = blink_hash
            app._fx_hover_blink_started = _time.monotonic()
            from .editor_publication import apply_fx_filter
            apply_fx_filter(app, force=True)
            return
        if value == 0:
            _fx_filter_commit(app, saved, "", publish, "Solo off; every effect shows again.")
            return
        if value != 1 or len(pose) < 2:
            raise ValueError("Solo needs an effect.")
        row = _fx_filter_row(app, event, fx_filter.join_hash(pose[0], pose[1]))
        _fx_filter_commit(app, saved, row.path, publish,
                          f"Solo: {row.name}. Applies to exports while on; not saved.")
    elif action == "set_fx_hide_all":
        value = event.get("value")
        if value not in (0, 1):
            raise ValueError("Hide all particles must be on or off.")
        _fx_filter_commit(app, saved.with_hide_all(bool(value)), solo, publish,
                          "All particles hidden." if value else "Particles show again.")
    elif action == "reset_fx_filter":
        if event.get("value") != 0:
            raise ValueError("Reset filters takes no value.")
        if not current.active:
            app.status_text.set("No FX filter is set.")
            publish()
            return
        _fx_filter_commit(app, fx_filter.FX_FILTER_DEFAULT, "", publish,
                          "FX filters reset; every effect shows.")


def _whole(value, low, high, what):
    if (isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value)
            or value != int(value) or not low <= value <= high):
        raise ValueError(f"Choose a valid {what}.")
    return int(value)


_DEMO_ENGINE_ACTIONS = frozenset({"set_loop_in", "set_loop_out", "toggle_loop_region",
                                  "clear_loop_region", "set_loop_range"})


def _demo_workspace_action(app, event, bridge, publish):
    from .demo_loop import STAGE_REFUSAL
    from .demo_workspace_wire import unpack_label_pose
    from .editor_publication import publish_demo_workspace
    action = event["action"]
    controller = app.controller
    value = event.get("value", 0)
    pose = list(event.get("pose") or ())

    def refuse(message):
        app.status_text.set(message)
        publish_demo_workspace(app, force=True)
        publish()

    if getattr(controller, "_stage_map", None):
        return refuse(STAGE_REFUSAL)
    status = controller.demo_workspace_status()
    if not status.get("available"):
        return refuse("Open a replay to set a loop region or bookmarks.")
    if status.get("read_only"):
        return refuse("This replay's workspace is read-only here (it was saved by a newer Dolly).")
    if action != "dismiss_demo_resume" and (getattr(app, "playing", False) or _post_fx_recording(app)):
        return refuse("Stop playback or recording before changing the loop or bookmarks.")
    max_tick = 0x7FFFFFFF
    if action in ("set_loop_in", "set_loop_out"):
        tick = _whole(value, -1, max_tick, "replay tick")
        tick = None if tick < 0 else tick
        call = (lambda: controller.set_loop_in(tick)) if action == "set_loop_in" \
            else (lambda: controller.set_loop_out(tick))
    elif action == "toggle_loop_region":
        mode = _whole(value, 0, 2, "loop toggle")
        if not status.get("loop_complete"):
            return refuse("Set In ([) and Out (]) first.")
        call = lambda: controller.toggle_loop_region(None if mode == 2 else bool(mode))  # noqa: E731
    elif action == "clear_loop_region":
        _whole(value, 0, 0, "loop command")
        call = controller.clear_loop_region
    elif action == "set_loop_range":
        _whole(value, 0, 0, "loop command")
        if len(pose) < 2:
            raise ValueError("A loop range needs In and Out.")
        in_tick = _whole(pose[0], 0, max_tick, "loop In tick")
        out_tick = _whole(pose[1], 0, max_tick, "loop Out tick")
        call = lambda: controller.set_loop_range(in_tick, out_tick)  # noqa: E731
    elif action == "set_demo_marker":
        tick = _whole(value, 0, max_tick, "replay tick")
        color = _whole(pose[0] if pose else 0, 0, 7, "bookmark colour")
        label = unpack_label_pose(pose[1:7]) if len(pose) >= 7 else ""
        call = lambda: controller.set_demo_marker(tick, label, color)  # noqa: E731
    elif action == "remove_demo_marker":
        tick = _whole(value, 0, max_tick, "replay tick")
        call = lambda: controller.remove_demo_marker(tick)  # noqa: E731
    elif action == "set_export_loop_range":
        enabled = bool(_whole(value, 0, 1, "range export toggle"))
        call = lambda: controller.set_export_loop_range(enabled)  # noqa: E731
    else:
        _whole(value, 0, 0, "resume command")
        call = controller.dismiss_demo_resume

    def guarded():
        try:
            call()
        except (ValueError, RuntimeError) as exc:
            return str(exc)
        return None

    def done(error=None):
        if error:
            app.status_text.set(error)
        elif action == "set_export_loop_range":
            app.status_text.set("Exports record the In/Out range." if controller.loop_export_window()
                                else "Exports record the whole shot.")
        elif action == "remove_demo_marker":
            app.status_text.set("Bookmark removed.")
        publish_demo_workspace(app, force=True)
        publish()

    if action in _DEMO_ENGINE_ACTIONS and getattr(controller, "_fast", None) is not None:
        _native_operation(app, "Setting the replay loop", guarded, bridge, complete=done)
        return True
    done(guarded())
    return True


def dispatch(app, event, bridge, *, publish):
    action = event["action"]
    domains = _unified_undo_domains_for(action, event)
    if not domains:
        return _dispatch_inner(app, event, bridge, publish=publish)
    before = {d: _capture_domain_slice(app, d) for d in domains}
    result = _dispatch_inner(app, event, bridge, publish=publish)
    if result is False:
        return result
    changed = []
    for d in domains:
        after = _capture_domain_slice(app, d)
        if after != before[d]:
            changed.append((d, before[d], after))
    if changed:
        coord = unified_undo_coordinator(app)
        app._unified_undo_touched = True
        if len(changed) > 1:
            with coord.group():
                for d, b_val, a_val in changed:
                    coord.record(d, label=action, before=b_val, after=a_val)
        else:
            d, b_val, a_val = changed[0]
            coord.record(d, label=action, before=b_val, after=a_val)
    return result


def _dispatch_inner(app, event, bridge, *, publish):
    action = event["action"]
    _collab_guard(app, action, event)
    previous = getattr(app, "_history_edit_group", None)
    if action == "apply_camera_rig":
        _dispatch_apply_camera_rig(app, event, publish)
        return True
    if action == "scene_stage_constraint":
        _dispatch_stage_constraint(app, event, publish)
        return True
    if action == "scene_hero_take":
        _dispatch_hero_take(app, event, bridge, publish)
        return True
    if action == "scene_ragdoll_settle":
        _dispatch_ragdoll_settle(app, event, publish)
        return True
    if action in ("set_wave2_post_fx", "set_wave2_camera", "move_spline_node",
                  "set_shader_curve", "set_cut_attach", "scene_pose_library_v2"):
        _dispatch_wave2_action(app, action, event, bridge, publish)
        return True
    if action == "replay_lift_to_stage":
        from . import replay_lift
        raw_val = _whole(event.get("value", 0), 0, 11, "replay lift op")
        if raw_val == 11:
            app.controller._replay_lift_state = 0
            app._replay_lift_pending_path = None
            app._replay_lift_pending_project = None
            publish()
            return True
        # 10 = Open the freshly lifted Stage shot in-place without restarting Deadlock.
        if raw_val == 10:
            pending_proj = getattr(app, "_replay_lift_pending_project", None)
            pending_path = getattr(app, "_replay_lift_pending_path", None)
            if pending_proj is None and pending_path is None:
                app.controller._replay_lift_state = 0
                app.status_text.set("No lifted Stage shot is waiting to open.")
                publish()
                return True
            app.controller._replay_lift_state = 3
            app.status_text.set("Loading Midtown & spawning lifted heroes...")
            publish()

            def run_open_stage():
                try:
                    stage_map = (
                        getattr(pending_proj, "stage_map", None)
                        or (getattr(pending_proj, "replay_moment", None) or {}).get("stage_map")
                        or "dl_midtown"
                    )
                    app.controller.transition_replay_to_stage_in_place(stage_map=stage_map)
                    return ("ok", pending_proj, pending_path)
                except Exception as exc:  # noqa: BLE001
                    return ("err", str(exc), None)

            def finish_open_stage(outcome=None):
                kind = outcome[0] if isinstance(outcome, tuple) and outcome else "err"
                if kind == "ok":
                    proj_obj, saved_p = outcome[1], outcome[2]
                    if proj_obj is not None and callable(getattr(app, "_adopt_loaded_project", None)):
                        app._adopt_loaded_project(proj_obj, saved_p)
                    elif proj_obj is not None:
                        app.project = proj_obj
                        app.file_path = saved_p
                    app.controller._replay_lift_state = 0
                    app._replay_lift_pending_path = None
                    app._replay_lift_pending_project = None
                    app.status_text.set("Stage ready with lifted replay shot.")
                else:
                    err = outcome[1] if isinstance(outcome, tuple) and len(outcome) > 1 else "Failed to open Stage."
                    app.controller._replay_lift_state = 4
                    app.status_text.set(f"Open in Stage failed: {err}")
                publish()

            _native_operation(
                app,
                "Opening lifted shot in Stage",
                run_open_stage,
                bridge,
                complete=finish_open_stage,
            )
            return True

        if getattr(app.controller, "_stage_map", None):
            app.status_text.set("Lift to Stage is available only in Replay sessions.")
            return True
        mode_id = _whole(raw_val, 0, 2, "hero filter")
        pose = event.get("pose") or ()
        s_tick = int(pose[0]) if len(pose) > 0 and pose[0] > 0 else None
        e_tick = int(pose[1]) if len(pose) > 1 and pose[1] > 0 else None
        sel_handle = int(pose[2]) if len(pose) > 2 and pose[2] > 0 else 0
        cam_src_id = int(pose[3]) if len(pose) > 3 and pose[3] >= 0 else 0
        include_scene_entities = not (len(pose) > 4 and int(pose[4]) == 1)
        include_ragdolls = not (len(pose) > 5 and int(pose[5]) == 1)
        include_fx = not (len(pose) > 6 and int(pose[6]) == 1)
        filter_mode = replay_lift.normalize_filter_mode(mode_id)
        camera_source = replay_lift.normalize_camera_source(cam_src_id)
        if filter_mode == "selected" and sel_handle <= 0:
            try:
                cur_status = app.controller.status() or {}
                sel_handle = int(cur_status.get("attach_player_handle") or 0)
            except Exception:  # noqa: BLE001
                sel_handle = 0
        replay_keys = (
            list(getattr(app.project, "keyframes", ()) or ())
            if camera_source == "campath"
            else None
        )
        app.controller._replay_lift_state = 1
        app.status_text.set("Sampling replay span, ragdolls, FX & camera motion...")
        publish()

        def run_lift():
            try:
                proj, saved = app.controller.lift_replay_span_to_stage(
                    filter_mode=filter_mode,
                    start_tick=s_tick,
                    end_tick=e_tick,
                    selected_handle=sel_handle,
                    save=True,
                    camera_source=camera_source,
                    replay_keyframes=replay_keys,
                    include_scene_entities=include_scene_entities,
                    include_ragdolls=include_ragdolls,
                    include_fx=include_fx,
                )
                rm = getattr(proj, "replay_moment", None) or {}
                lsum = rm.get("lift_summary") if isinstance(rm, dict) else None
                heroes = int((lsum or {}).get("heroes", sum(1 for o in proj.objects if o.is_character)))
                ragdolls = int((lsum or {}).get("ragdolls", 0))
                scene_objs = int((lsum or {}).get("scene_entities", max(0, len(proj.objects) - heroes)))
                fx_cues = int((lsum or {}).get("fx_cues", 0))
                tracer_cues = int((lsum or {}).get("tracer_cues", 0))
                parts = [f"{heroes} hero(es)"]
                if ragdolls:
                    parts.append(f"{ragdolls} ragdoll(s)")
                if scene_objs:
                    parts.append(f"{scene_objs} NPC/prop(s)")
                if fx_cues or tracer_cues:
                    parts.append(f"{fx_cues + tracer_cues} FX/tracer(s)")
                cam_note = "camera path" if camera_source == "campath" else "live F9 camera"
                summary_txt = " + ".join(parts) + f" + {cam_note}"
                msg = (
                    f"Lifted {summary_txt}: {saved.name}"
                    if saved
                    else f"Lifted {summary_txt} to Stage."
                )
                return ("ok", proj, saved, msg)
            except Exception as exc:  # noqa: BLE001
                return ("err", None, None, f"Lift to Stage failed: {exc}")

        def finish_lift(outcome=None):
            if isinstance(outcome, tuple) and len(outcome) >= 4 and outcome[0] == "ok":
                app._replay_lift_pending_project = outcome[1]
                app._replay_lift_pending_path = outcome[2]
                app.controller._replay_lift_state = 2
                app.status_text.set(outcome[3])
            else:
                err_msg = (
                    outcome[3]
                    if isinstance(outcome, tuple) and len(outcome) >= 4
                    else "Lift to Stage failed."
                )
                app.controller._replay_lift_state = 4
                app.status_text.set(err_msg)
            publish()

        _native_operation(
            app,
            "Lifting replay span to Stage",
            run_lift,
            bridge,
            complete=finish_lift,
        )
        return True

    if action == "set_camera_roll":
        app._history_edit_group = (action, event.get("value"))
    else:
        app._history_edit_group = ((action, app._selection_index(app.camera_tree),
                                    float(_value(app, "shot_time", 0) or 0))
                                   if action.startswith("set_") and action not in (
                                       "set_camera_curve_value", "set_camera_position_tangents",
                                       "set_camera_ease", "set_debug_view") else None)
    if action == "set_post_fx_scalar":
        app._history_edit_group = (action, event.get("value"))
    elif action in POST_FX_ACTIONS or action == "set_post_fx_optics" or action in FX_FILTER_ACTIONS or action in DEMO_WORKSPACE_ACTIONS:
        app._history_edit_group = None
    try:
        result = _dispatch(app, event, bridge, publish=publish)
    finally:
        app._history_edit_group = previous
    if result is not False:
        try:
            _collab_after(app, action, event)
        except Exception:  # noqa: BLE001 - the room must never break a local edit
            LOG.warning("Stage Collab could not sync %s", action, exc_info=True)
    return result


_NATIVE_OPS = {
    "play_pause": ("Toggling replay playback", "toggle_replay"),
    "destroy_ragdolls": ("Clearing ragdolls", "destroy_ragdolls"),
    "toggle_citadel_glow": ("Toggling Citadel glow", "toggle_citadel_glow"),
    "toggle_healthbars": ("Toggling health bars", "toggle_healthbars"),
    "near_player_opacity_fix": ("Toggling near-player opacity", "near_player_opacity_fix"),
    "toggle_no_pop_in": ("Toggling no pop-in", "toggle_no_pop_in"),
    "toggle_auto_exposure_lock": ("Toggling auto-exposure lock", "toggle_auto_exposure_lock"),
}


def _active_live_hud_kind(app):
    from .follow_camera import MODE_HERO_CHASE
    ctrl = getattr(app, "controller", None)
    if getattr(ctrl, "_follow_active", False) is True:
        follow_settings = getattr(ctrl, "_follow_settings", None)
        if (_value(app, "video_source", "Camera path") == "Player POV"
                or getattr(follow_settings, "mode", None) != MODE_HERO_CHASE):
            return "pov", True
        return "follow", False
    if (getattr(app, "preview_attach", False) is True
            or _value(app, "video_source", "Camera path") == "Player POV"):
        return "pov", True
    if getattr(app, "playing", False) is True:
        return "path", False
    return "free", False


def _sync_live_hud_presets(app, bridge, *, camera_kind=None, hero_verified=None, force=False):
    from .hud_presets import HUD_PRESETS_DEFAULT, HudPresets
    project = getattr(app, "project", None)
    hp = getattr(project, "hud_presets", HUD_PRESETS_DEFAULT)
    if not isinstance(hp, HudPresets):
        hp = HUD_PRESETS_DEFAULT
    if not force and not hp.follows_camera_kind:
        return
    if camera_kind is None:
        camera_kind, hero_verified = _active_live_hud_kind(app)
    hv = bool(hero_verified)
    sync_fn = getattr(getattr(app, "controller", None), "sync_live_hud_preset", None)
    if not callable(sync_fn):
        return
    _native_operation(app, "Updating HUD preset",
                      lambda: sync_fn(camera_kind, hp, hero_verified=hv), bridge)


def _set_citadel_dof_action(app, action, event, publish):
    from . import editor_dof
    actions = editor_dof.CITADEL_ACTIONS
    if action not in actions:
        raise ValueError("Unsupported Citadel DOF control")
    if app.controller.status().get("playing") or getattr(app, "playing", False):
        raise ValueError("Pause shot playback before editing DOF.")
    at = float(_value(app, "shot_time", 0) or 0)
    candidate = editor_dof.edited_citadel_project(app.project, at, actions.index(action), event["value"])

    def complete(_result):
        app.project = candidate
        app._mark_dirty()
        app._refresh_tracks()
        app._refresh_fixed()
        publish()

    app._submit("Applying Citadel DOF", lambda: app.controller.preview_native_effects(candidate, at), complete)


def _set_confetti_or_particle(app, action, event, publish):
    value = event["value"]
    if action.startswith("set_confetti_"):
        if action == "set_confetti_spawn_height":
            h = _req_num(value, "Confetti spawn height must be between 100 and 1500 units.", 100, 1500)
            changes = {"confetti_spawn_height": float(round(h))}
        else:
            on = _req_bool01(value, "Confetti switch must be on or off.")
            changes = {"confetti_enabled" if action == "set_confetti_enabled" else "confetti_despawn_on_ground": on}
        app.project = replace(app.project, **changes)
        if hasattr(app, "confetti_enabled"):
            app.confetti_enabled.set(app.project.confetti_enabled)
            app.confetti_spawn_height.set(f"{app.project.confetti_spawn_height:g}")
            app.confetti_despawn_on_ground.set(app.project.confetti_despawn_on_ground)
        app._mark_dirty()
        app.controller.set_native_confetti(
            app.project.confetti_enabled, app.project.confetti_spawn_height,
            app.project.confetti_despawn_on_ground)
        app.status_text.set(
            (f"Confetti rain enabled at {app.project.confetti_spawn_height:g} units; "
             + ("despawns on ground." if app.project.confetti_despawn_on_ground else "remains on the ground."))
            if app.project.confetti_enabled else "Confetti rain disabled for this shot.")
    else:
        _req_num(value, "Particle values must be numbers.")
        if action == "set_particle_preset":
            idx = _req_int(value, "Choose a particle preset from the library.", 0, len(PARTICLE_IDS) - 1)
            changes = {"particles_preset": PARTICLE_IDS[idx]}
        else:
            changes = {"particles_intensity": _req_num(value, "Particle intensity is out of range.",
                                                       PARTICLE_INTENSITY_MIN, PARTICLE_INTENSITY_MAX)}
        app.project = replace(app.project, **changes)
        if hasattr(app, "particles_preset"):
            app.particles_preset.set(PARTICLE_LABELS[app.project.particles_preset])
            app.particles_intensity.set(f"{app.project.particles_intensity:g}")
        app._mark_dirty()
        app.controller.set_native_particles(
            app.project.confetti_enabled, app.project.confetti_spawn_height,
            app.project.confetti_despawn_on_ground, app.project.particles_preset,
            app.project.particles_intensity)
        app.status_text.set(f"Particles: {PARTICLE_LABELS[app.project.particles_preset]}.")
    publish()


def _set_weather_field(app, action, event, publish):
    value = _req_num(event["value"], "Weather values must be numbers.")
    current, field = app.project.weather, WEATHER_FIELDS[action]
    if field == "preset":
        settings = current.with_preset(WEATHER_IDS[_req_int(value, "Choose a weather preset from the library.",
                                                            0, len(WEATHER_IDS) - 1)])
    elif field == "quality":
        settings = replace(current, quality=WEATHER_QUALITY_IDS[_req_int(
            value, "Weather quality must be standard or high.", 0, len(WEATHER_QUALITY_IDS) - 1)])
    elif field in WEATHER_SWITCHES:
        settings = replace(current, **{field: _req_bool01(value, "Weather switches must be on or off.")})
    else:
        settings = replace(current, **{field: float(value)})
    settings.validate()
    app.project = replace(app.project, weather=settings)
    if hasattr(app, "_refresh_weather"):
        app._refresh_weather()
    app._mark_dirty()
    app.controller.set_native_weather(settings, app.project.start_tick)
    app.status_text.set(f"Weather: {weather_label(settings.preset)}.")
    publish()


def _attach_mutate(app, publish, fn, *, require_err=None):
    def mutate(key):
        if require_err is not None and not isinstance(key.attach, AttachKey):
            raise ValueError(require_err)
        fn(key)
    _attach_edit(app, mutate)
    publish()


def _dispatch(app, event, bridge, *, publish):
    action = event["action"]
    if action == "save_shot":
        app.save()
        return True
    if action in ("preview_camera_curve_value", "preview_camera_position_tangents", "clear_camera_curve_preview"):
        from . import curve_preview
        if action == "clear_camera_curve_preview":
            curve_preview.clear_native(app, event)
        else:
            curve_preview.offer_native(app, event, bridge, tangent=action == "preview_camera_position_tangents")
        return True
    if (action == "scene_anim_audio" and len(event.get("pose") or ()) > 0
            and event["pose"][0] == ANIM_AUDIO_PLAYBACK):
        _scene_anim_audio(app, event, publish)
        return True
    if action == "collab_command":
        if app.busy and _event_op(event) in (5, 12):
            return False
        _collab_command(app, event, publish)
        return True
    if app.busy:
        return False
    if action in ("replace", "replace_time") and getattr(app, "_skip_next_replace", False):
        app._skip_next_replace = False
        return True
    if (action not in ("replace", "replace_time")
            and not (action == "scene_anim_timeline" and _event_op(event) == 1)
            and getattr(app, "_skip_next_replace", False)):
        app._skip_next_replace = False
    if action in ("open_bone_picker", "cancel_bone_picker", "finish_bone_picker"):
        from .bone_picker import dispatch as picker_dispatch
        return picker_dispatch(app, event, bridge, publish=publish)
    if getattr(app, "_bone_picker_context", None):
        if action in ("game_ui", "console", "stop", "flight", "panel"):
            from .bone_picker import close_picker
            close_picker(app, resume=False, publish=publish)
        else:
            raise ValueError("Finish or cancel Bone Picker before using other camera controls.")
    if (action in ("flight", "panel") and getattr(app, "preview_attach", False)
            and bridge.status().get("state") in ("fault", "stopped", "probe")):
        app.preview_attach = False
        app._native_attach_cache = None
        publish()
    if action == "clear_camera_path":
        if app.playing:
            app.status_text.set("Stop path playback before clearing cameras.")
            publish()
            return True
        if not app._shot_edit_ready():
            publish()
            return True
        history = getattr(app, "shot_history", None)
        if history is None or event["pose"][0] != history.revision:
            raise ValueError("The camera list changed. Try again.")
        cleared = len(app.project.keyframes)
        if not cleared:
            app.status_text.set("No cameras to clear.")
            publish()
            return True
        candidate = copy.deepcopy(app.project)
        candidate.keyframes = []
        candidate.validate()
        app._commit_project(candidate)
        app._native_camera_page = 0
        app.status_text.set(
            f"Cleared {cleared} {'camera' if cleared == 1 else 'cameras'}. Ctrl+Z to undo."
        )
        publish()
    elif action == "reset_camera_path":
        if app.playing:
            raise ValueError("Stop path playback before resetting the camera path.")
        app._capture_view("start", native_snapshot=event, replacement_confirmed=True)
    elif action in ("set_camera_curve_value", "select_curve_camera"):
        if action == "set_camera_curve_value":
            from .curve_preview import finish_native
            finish_native(app)
        if _edit_camera_curve(app, event, bridge, select=action == "select_curve_camera"):
            publish()
    elif action == "set_camera_position_tangents":
        from .curve_preview import finish_native
        finish_native(app)
        if _edit_camera_position_tangents(app, event, bridge):
            publish()
    elif action == "set_camera_ease":
        from .curve_preview import finish_native
        finish_native(app)
        if _edit_camera_ease(app, event, bridge):
            publish()
    elif action == "set_camera_interpolation":
        if app.playing:
            raise ValueError("Stop path playback before changing the path curve.")
        if not app._shot_edit_ready():
            publish()
            return True
        code = _req_int(event.get("value"), "Choose a valid path curve mode.", 0, len(CAMERA_INTERP_ORDER) - 1)
        mode = CAMERA_INTERP_ORDER[code]
        if app.project.interpolation != mode:
            candidate = copy.deepcopy(app.project)
            candidate.interpolation = mode
            candidate.validate()
            if hasattr(app, "interpolation") and app.interpolation is not None:
                app.interpolation.set(mode)
            app._commit_project(candidate)
            if hasattr(app, "_refresh_curve"):
                app._refresh_curve()
            labels = {"track": "Track", "spline": "Spline", "smooth": "Smooth", "linear": "Linear"}
            app.status_text.set(f"Path curve set to {labels[mode]}.")
        publish()
    elif action in ("select_camera", "view_camera", "seek_camera", "delete_camera", "undo_shot", "redo_shot",
                    "camera_page", "set_camera_time", "set_camera_roll"):
        pose = event.get("pose") or ()
        paired_replace = (action == "select_camera" and len(pose) >= 5
                          and pose[4] == FULL_SHOT_CAMERA_TARGET and pose[2] == 1)
        try:
            history = getattr(app, "shot_history", None)
            revision = pose[0]
            if history is None or revision != history.revision:
                raise ValueError("The camera list changed. Select the camera again.")
            if not app._shot_edit_ready():
                if paired_replace:
                    app._skip_next_replace = True
                return True
            value = event["value"]
            if not math.isfinite(value) or value != int(value):
                raise ValueError("Invalid in-game camera selection")
            _check_full_shot_target(app, action, value, pose)
            if action in ("undo_shot", "redo_shot"):
                if value != 0:
                    raise ValueError("Invalid shot history action")
                (app.redo_shot if action == "redo_shot" else app.undo_shot)()
            elif action == "camera_page":
                total = len(app.project.keyframes)
                if (value < 0 or value > max(0, total - 1)
                        or value % CAMERA_LIST_COUNT and value != max(0, total - CAMERA_LIST_COUNT)):
                    raise ValueError("Invalid camera list page")
                app._native_camera_page = int(value)
                publish()
            elif action in ("set_camera_time", "set_camera_roll"):
                if not 0 <= value < len(app.project.keyframes):
                    raise ValueError("Selected in-game camera no longer exists")
                _edit_camera_value(app, action, int(value), pose[1],
                                   snap_to_tick=pose[2] == 1)
                publish()
            else:
                if not 0 <= value < len(app.project.keyframes):
                    raise ValueError("Selected in-game camera no longer exists")
                if action == "seek_camera":
                    if app.controller.status().get("playing"):
                        raise ValueError("Pause shot playback before seeking a saved camera.")
                    project = app._snapshot()
                    shot_time = project.keyframes[int(value)].time
                _select(app, int(value), view=action == "view_camera")
                if action == "seek_camera":
                    _native_operation(app, "Seeking saved camera",
                                      lambda: app.controller.seek(project, shot_time), bridge)
                elif action == "delete_camera":
                    app._delete_key()
                publish()
        except ValueError:
            if paired_replace:
                app._skip_next_replace = True
            raise
    elif action in ("capture", "replace", "replace_time"):
        operation = (action if action in ("replace", "replace_time")
                     else ("append" if app.project.keyframes else "start"))
        snapshot = dict(event)
        # New native builds put the rendered horizontal FOV in the otherwise
        # unused Capture/Replace/ReplaceTime value. Zero remains the legacy wire value.
        if event.get("value", 0) != 0:
            snapshot["horizontal_fov"] = event["value"]
        app._capture_view(operation, native_snapshot=snapshot)
    elif action == "set_framing":
        factor = event["pose"][6]
        native_index = event["value"]
        if (not math.isfinite(factor) or factor <= 0
                or not math.isfinite(native_index) or native_index != int(native_index)
                or native_index < -1):
            raise ValueError("Invalid in-game framing edit")
        index = app._selection_index(app.camera_tree)
        if index is None:
            index = int(native_index)
        parked = (isinstance(index, int) and 0 <= index < len(app.project.keyframes)
                  and _pose_matches_key(app, index, event["pose"])
                  and _tick_matches_key(app, index, _replay_tick(app, bridge)))
        if not parked:
            app.status_text.set("Live framing updated. Capture a camera to save it.")
        elif not app._shot_edit_ready():
            publish()
        else:
            keys = copy.deepcopy(app.project.keyframes)
            key = keys[index]
            value = max(.5, min(4.0, round(key.aspect_ratio * factor, 4)))
            if value != key.aspect_ratio:
                key.aspect_ratio = value
                app._commit_camera(keys, key.time)
                app.status_text.set(f"Camera {index + 1} framing set to {value:.4f}.")
    elif action.startswith("set_citadel_dof_"):
        _set_citadel_dof_action(app, action, event, publish)
    elif action.startswith("set_confetti_") or action in ("set_particle_preset", "set_particle_intensity"):
        _set_confetti_or_particle(app, action, event, publish)
    elif action in POST_FX_ACTIONS or action == "set_post_fx_optics":
        _post_fx_action(app, event, publish)
    elif action in FX_FILTER_ACTIONS:
        _fx_filter_action(app, event, publish)
    elif action in DEMO_WORKSPACE_ACTIONS:
        _demo_workspace_action(app, event, bridge, publish)
    elif action in WEATHER_FIELDS:
        _set_weather_field(app, action, event, publish)
    elif action in ATMOSPHERE_ACTIONS:
        _atmosphere_action(app, action, event, publish)
    elif action == "set_replay_hud":
        if event['value'] not in (0, 1):
            raise ValueError('Choose whether to show the replay HUD.')
        _native_operation(app, 'Changing replay HUD',
                          lambda: app.controller.set_replay_hud(bool(event['value'])), bridge)
    elif action == "set_hud_preset":
        from .hud_presets import CAMERA_KINDS, HUD_PRESETS, HUD_PRESETS_DEFAULT, HudPresets
        raw = event.get("value")
        if isinstance(raw, bool) or not isinstance(raw, (int, float)) or raw != int(raw) or raw < 0:
            raise ValueError("Invalid HUD preset setting.")
        code = int(raw)
        current_hp = getattr(app.project, "hud_presets", HUD_PRESETS_DEFAULT)
        if not isinstance(current_hp, HudPresets):
            current_hp = HUD_PRESETS_DEFAULT
        if code in (256, 257):
            updated_hp = current_hp.with_enabled(code == 257)
            msg = f"HUD follows camera kind {'on' if updated_hp.follows_camera_kind else 'off'}."
        else:
            kind_i, preset_i = divmod(code, 16)
            if not (0 <= kind_i < len(CAMERA_KINDS) and 0 <= preset_i < len(HUD_PRESETS)):
                raise ValueError("Invalid HUD camera kind or preset.")
            updated_hp = current_hp.with_enabled(True).with_kind_preset(
                CAMERA_KINDS[kind_i], HUD_PRESETS[preset_i]
            )
            msg = f"{CAMERA_KINDS[kind_i].title()} HUD preset: {HUD_PRESETS[preset_i]}."
        app.project.hud_presets = updated_hp
        if hasattr(app, "_mark_dirty"):
            app._mark_dirty()
        app.status_text.set(msg)
        publish()
        _sync_live_hud_presets(app, bridge, force=True)
    elif action == "viewport_pick_commit":
        from . import viewport_pick
        viewport_pick.handle_pick_commit(app, event, bridge, publish)
    elif action == "set_kill_feed_config":
        from . import editor_publication, killfeed_wire as kfw
        raw_op = event.get("value")
        pose = event.get("pose") or ()
        if (isinstance(raw_op, bool) or not isinstance(raw_op, (int, float))
                or not math.isfinite(raw_op) or raw_op != int(raw_op)
                or not 0 <= int(raw_op) <= 13 or len(pose) < 1):
            raise ValueError("Invalid kill-feed or POV configuration payload.")
        op = int(raw_op)
        cur = getattr(app.project, "kill_feed", kfw.KILLFEED_DEFAULT)
        if not isinstance(cur, kfw.KillFeedConfig):
            cur = kfw.KILLFEED_DEFAULT
        cur = cur.normalized()
        if op == 12:
            # Replay F9 / True POV toggle (replaces legacy F9 native Deadlock UI handoff).
            want_raw = int(pose[0])
            ctrl = getattr(app, "controller", None)
            currently_on = bool(cur.true_pov_active or getattr(ctrl, "_follow_active", False))
            want_on = (not currently_on) if want_raw == 2 else bool(want_raw)
            toggle_pov = getattr(ctrl, "toggle_true_pov", None)
            if callable(toggle_pov):
                selected_hero = getattr(app, "_selected_follow_hero", None)
                def _applied_pov(_status=None):
                    app.project.kill_feed = cur.updated(true_pov_active=want_on)
                    editor_publication.publish_killfeed(app, bridge=bridge, force=True)
                    publish()
                _native_operation(
                    app,
                    "Switching True POV",
                    lambda: toggle_pov(enabled=want_on, roster_player=selected_hero),
                    bridge,
                    complete=_applied_pov,
                )
            else:
                app.project.kill_feed = cur.updated(true_pov_active=want_on)
                editor_publication.publish_killfeed(app, bridge=bridge, force=True)
                publish()
            return "handled"
        updates = {}
        msg = "Updated clean killfeed."
        if op == 0:
            updates["enabled"] = bool(int(pose[0]))
            msg = f"Clean killfeed {'on' if updates['enabled'] else 'off'}."
        elif op == 1:
            idx = max(0, min(len(kfw.FILTER_MODES) - 1, int(pose[0])))
            updates["filter_mode"] = kfw.FILTER_MODES[idx]
        elif op == 2:
            updates["target_player"] = max(0, int(pose[0]))
        elif op == 3:
            t = int(pose[0])
            updates["target_team"] = t if t in (0, 2, 3) else 0
        elif op == 4:
            idx = max(0, min(len(kfw.CORNERS) - 1, int(pose[0])))
            updates["corner"] = kfw.CORNERS[idx]
        elif op == 5:
            updates["max_rows"] = max(1, min(8, int(pose[0])))
        elif op == 6:
            updates["duration_s"] = max(1.0, min(15.0, float(pose[0])))
        elif op == 7:
            updates["fade_s"] = max(0.0, min(3.0, float(pose[0])))
        elif op == 8:
            updates["scale"] = max(0.65, min(1.60, float(pose[0])))
        elif op == 9:
            updates["show_portraits"] = bool(int(pose[0]))
        elif op == 10:
            updates["team_colors"] = bool(int(pose[0]))
        elif op == 11:
            updates["projectile_follow"] = bool(int(pose[0]))
            if len(pose) > 1:
                updates["projectile_return_hero"] = bool(int(pose[1]))
            if len(pose) > 2:
                updates["projectile_behind"] = max(24.0, min(900.0, float(pose[2])))
            if len(pose) > 3:
                updates["projectile_height"] = max(-200.0, min(300.0, float(pose[3])))
            if len(pose) > 4:
                updates["projectile_return_s"] = max(0.0, min(3.0, float(pose[4])))
            msg = f"Projectile follow {'on' if updates['projectile_follow'] else 'off'}."
        elif op == 13:
            updates["ally_enemy_minimap"] = bool(int(pose[0]))
            msg = ("HUD team colors: Ally-green / Enemy-red."
                   if updates["ally_enemy_minimap"]
                   else "HUD team colors: Amber / Sapphire.")
            set_colors = getattr(getattr(app, "controller", None), "set_ally_enemy_team_colors", None)
            if callable(set_colors):
                _native_operation(app, "Updating team colors",
                                  lambda: set_colors(bool(updates["ally_enemy_minimap"])), bridge)
        app.project.kill_feed = cur.updated(**updates)
        if hasattr(app, "_mark_dirty"):
            app._mark_dirty()
        app.status_text.set(msg)
        editor_publication.publish_killfeed(app, bridge=bridge, force=True)
        publish()
    elif action in ("render_queue_add_current", "render_queue_pause_resume",
                    "render_queue_skip_job", "render_queue_retry_job",
                    "render_queue_cancel_all"):
        _dispatch_render_queue_action(app, action, event, bridge, publish)
    elif action == "film_strip_action":
        _dispatch_film_strip_action(app, event, bridge, publish)
    elif action == "set_optical_still_config":
        _dispatch_optical_still_action(app, event, bridge, publish)
    elif action == "set_pov_smoothing":
        _dispatch_set_pov_smoothing(app, event, bridge, publish)
    elif action == "set_physical_shake":
        _dispatch_set_physical_shake(app, event, bridge, publish)
    elif action == "set_projectile_follow_v2":
        _dispatch_set_projectile_follow_v2(app, event, bridge, publish)
    elif action == "map_edit_action":
        _dispatch_map_edit_action(app, event, bridge, publish)
    elif action == "export_vnmclip_mod":
        _dispatch_export_vnmclip_mod(app, event, bridge, publish)
    elif action == "unified_timeline_history":
        _dispatch_unified_timeline_history(app, event, bridge, publish)
    elif action == "set_actor_look":
        _dispatch_actor_look_action(app, event, bridge, publish)
    elif action == "reserved_vdb_volume":
        return True
    elif action == "set_dxr_sun":
        _dispatch_dxr_sun_action(app, event, bridge, publish)
    elif action == "object_picker_open":
        _object_picker_open(app, bridge, publish)
    elif action == "object_picker_cancel":
        _object_picker_cancel(app, publish)
    elif action in _SIMPLE_EVENT_HANDLERS:
        _SIMPLE_EVENT_HANDLERS[action](app, event, publish)
    elif action in ("scene_anim_pose_key", "scene_anim_move_key"):
        _scene_anim_key(app, event, publish,
                        "poses" if action == "scene_anim_pose_key" else "moves")
    elif action == "framing_grid":
        enabled = not app.app_settings.framing_grid_enabled
        from .cinema import FramingGuide
        guide = getattr(app, "framing_guide", None)
        if enabled and isinstance(guide, FramingGuide) and not guide.active:
            app.framing_guide = FramingGuide(opacity=guide.opacity)
        app.status_text.set("Framing guide " + ("on." if enabled else "off."))
        app._submit("Saving framing guide",
                    lambda: app._commit_settings(framing_grid_enabled=enabled),
                    lambda _settings: publish())
    elif action == "set_pause_after_capture":
        value = event["value"]
        if isinstance(value, bool) or not isinstance(value, (int, float)) or value not in (0, 1):
            raise ValueError("Pause after capture must be on or off.")
        def saved(settings):
            app.status_text.set("Capture will pause the replay." if settings.pause_after_capture
                                else "Capture will keep the replay running.")
            publish()
        app._submit("Saving capture playback preference",
                    lambda: app._commit_settings(pause_after_capture=bool(value)), saved)
    elif action in _NATIVE_OPS:
        op_label, op_method = _NATIVE_OPS[action]
        _native_operation(app, op_label, getattr(app.controller, op_method), bridge)
    elif action == "play_path":
        status_fn = getattr(getattr(app, "controller", None), "status", None)
        st = status_fn() if callable(status_fn) else {}
        if event.get("value") == 1.0 and not st.get("stage_map") and hasattr(app, "video_source"):
            app.video_source.set("Player POV")
        if (not st.get("stage_map")
                and _value(app, "video_source", "Camera path") == "Player POV"
                and (st.get("game_follow_active") or st.get("game_ui_visible"))
                and callable(getattr(app, "_preview_pov", None))):
            app._preview_pov()
        else:
            app._play()
    elif action == "prepare_cinematic":
        token = event["value"]
        pose = event.get("pose") or ()
        history = getattr(app, "shot_history", None)
        if (isinstance(token, bool) or not math.isfinite(token) or token != int(token)
                or not 0 < token <= 0xffffffff or history is None or not pose
                or pose[0] != history.revision or len(app.project.keyframes) < 2
                or app.playing or getattr(app, "preview_attach", False)):
            raise ValueError("Review the current path before preparing a cinematic.")
        token, revision = int(token), history.revision
        project, snapshot = app.project, app._snapshot()
        bridge.configure_editor_cinematic(token, revision, 1)
        app._native_cinematic_request = (token, revision)

        status_fn = getattr(getattr(app, "controller", None), "status", None)
        stage_active = bool(status_fn().get("stage_map")) if callable(status_fn) else False
        if stage_active:
            bridge.configure_editor_cinematic(token, revision, 2)
            app._set_time(0)
            return True

        def prepare():
            try:
                return app.controller.seek(snapshot, 0)
            except Exception:
                try:
                    bridge.configure_editor_cinematic(token, revision, 3)
                except Exception:
                    LOG.warning("Could not report the cancelled cinematic", exc_info=True)
                raise

        def prepared(result):
            unchanged = (app.project is project and app.shot_history.revision == revision
                         and getattr(app, '_native_cinematic_request', None) == (token, revision))
            bridge.configure_editor_cinematic(token, revision, 2 if unchanged else 3)
            if unchanged:
                app._set_time(0)

        if not app._submit("Preparing cinematic", prepare, prepared):
            bridge.configure_editor_cinematic(token, revision, 3)
    elif action == "seek_replay_tick":
        value = event["value"]
        if (isinstance(value, bool) or not math.isfinite(value) or value != int(value)
                or not 0 <= value <= 2147483647):
            raise ValueError("Choose a valid replay tick")
        status = app.controller.status() or {}
        if getattr(app, "preview_attach", False) or status.get("playing"):
            raise ValueError("Pause the shot and detach the camera before seeking")
        active = getattr(app.controller, "_fast_active", None)
        following_player = (
            status.get("participant_follow_player_id") is not None
            or bool(status.get("game_follow_active"))
            or (callable(getattr(app.controller, "_participant_follow_current", None))
                and app.controller._participant_follow_current() is not None)
        )
        if callable(active) and active() and not following_player:
            app.controller.scrub_replay_tick(int(value))
            return True
        _native_operation(app, "Seeking replay tick", lambda: app.controller.seek_replay_tick(int(value)), bridge)
    elif action == "focus_replay_player":
        from .replay_player_focus import ReplayPlayerUnavailable, ReplayPlayerDeferred
        value = event['value']
        index = getattr(app, '_replay_events_cache', None)
        if (isinstance(value, bool) or not isinstance(value, (int, float))
                or not math.isfinite(value) or value != int(value) or not 0 < value < 0x7fff
                or index is None or index.status != 2
                or int(value) not in {player[0] for player in index.players}
                or getattr(app, 'preview_attach', False)):
            raise ValueError('Choose an available replay player and detach the bone camera.')
        def focus():
            try:
                return app.controller.follow_replay_player(int(value))
            except (ReplayPlayerUnavailable,ReplayPlayerDeferred) as exc:
                return str(exc)

        def focused(message):
            if message:
                app.status_text.set(message)
                publish()

        _native_operation(app, 'Following replay player', focus, bridge, complete=focused)
    elif action == "seek_shot":
        value = event["value"]
        if (not math.isfinite(value) or not app.project.keyframes
                or not 0 <= value <= app.project.duration):
            raise ValueError("Choose a time within the current shot.")
        if app.controller.status().get("playing") or getattr(app, "playing", False):
            raise ValueError("Pause shot playback before seeking an in-between view.")
        app._set_time(value)
        app._seek(allow_stage=True)
    elif action == "set_stage_map_events":
        on = _req_bool01(event["value"], "Pause map events must be on or off.")
        if not getattr(app.controller, "_stage_map", None):
            raise ValueError("Pause map events is a Stage setting.")
        _native_operation(app, "Pausing map events" if on else "Resuming map events",
                          lambda: app.controller.set_stage_map_events(on), bridge)
    elif action == "set_exposure_pin":
        pin = _req_num(event.get("value"), "Exposure pin must be 0 (auto) or between 0.1 and 4.0.")
        if pin != 0 and not 0.1 <= pin <= 4.0:
            raise ValueError("Exposure pin must be 0 (auto) or between 0.1 and 4.0.")
        _native_operation(app, "Updating exposure pin",
                          lambda v=pin: app.controller.set_exposure_pin(v), bridge)
    elif action == "set_debug_view":
        from .debug_view import DEBUG_VIEW_DEFAULT, DEBUG_VIEW_IDS, debug_view_label
        value = event["value"]
        if (isinstance(value, bool) or not isinstance(value, (int, float))
                or not math.isfinite(value) or value != int(value)
                or not 0 <= int(value) < len(DEBUG_VIEW_IDS)):
            raise ValueError("Choose a valid debug view.")
        status = app.controller.status()
        video_export = getattr(app, "video_export", None)
        recording = video_export.status().get("state") if video_export is not None else None
        if (getattr(app, "playing", False) or status.get("playing")
                or status.get("startup_stage") not in ("replay_ready", "editing_ready")
                or recording in ACTIVE_STATES
                or getattr(app, "_layer_queue", None)
                or getattr(app, "_active_layer_take", None)
                or getattr(app, "_blender_cancel", None) is not None):
            publish()
            raise ValueError("Pause playback and finish exports before changing the debug view.")
        option_id = DEBUG_VIEW_IDS[int(value)]

        def applied_view(applied):
            if hasattr(app, "_sync_debug_view_from_status"):
                app._sync_debug_view_from_status({"debug_view": applied or DEBUG_VIEW_DEFAULT})
            elif hasattr(app, "debug_view") and hasattr(app.debug_view, "set"):
                app.debug_view.set(debug_view_label(applied or DEBUG_VIEW_DEFAULT))
            publish()

        _native_operation(app, "Changing debug view",
                          lambda: app.controller.set_debug_view(option_id), bridge,
                          complete=applied_view)
    elif action == "start_video":
        status_fn = getattr(getattr(app, "controller", None), "status", None)
        st = status_fn() if callable(status_fn) else {}
        if event.get("value") == 1.0 and not st.get("stage_map") and hasattr(app, "video_source"):
            app.video_source.set("Player POV")
        app._start_video_recording()
    elif action == "export_blender":
        app._export_blender(destination=app._blender_auto_path())
    elif action == "cancel_blender":
        app._cancel_blender_export()
    elif action == "stop_video":
        app._stop_video_recording(cancel=False)
    elif action == "take_screenshot":
        from . import screenshot_ui
        raw_val = float(event.get("value", 0.0) or 0.0)
        mode = "still" if int(round(raw_val)) == 1 else "hero_plate"
        screenshot_ui.start(app, mode=mode)
    elif action == "stop":
        preparation = getattr(app, '_native_cinematic_request', None)
        app._native_cinematic_request = None
        if preparation:
            bridge.configure_editor_cinematic(*preparation, 3)
        if getattr(app, "preview_attach", False):
            app.preview_attach = False
            app._native_attach_cache = None
            publish()
        _native_operation(app, "Stopping and restoring",
                          lambda: app.controller.stop(preserve_speed=True), bridge)
    elif action in ("previous_view", "next_view", "select_view"):
        selected = app._selection_index(app.camera_tree)
        if action == "select_view":
            value = event["value"]
            if not math.isfinite(value) or value != int(value) or not 0 <= value < len(app.project.keyframes):
                raise ValueError("Selected in-game camera no longer exists")
            selected = int(value)
        else:
            selected = (selected if selected is not None else 0) + (-1 if action == "previous_view" else 1)
        _select(app, selected)
    elif action == "step_replay_ticks":
        if getattr(app, "preview_attach", False):
            raise ValueError("Detach the camera before stepping with a fixed view.")
        value = event["value"]
        if isinstance(value, bool) or value not in (-25, -10, -5, -2, -1, 1, 2, 5, 10, 25):
            raise ValueError("Choose a tick step of 1, 2, 5, 10 or 25.")
        project = app.project
        def complete(result):
            if app.project is project and project.keyframes:
                app._set_time(max(0, (result["tick"] - project.start_tick) / project.tick_rate))
        app._submit("Stepping replay ticks", lambda: app.controller.step_replay_ticks(int(value)), complete)
    elif action in ("seek_back", "seek_forward"):
        delta = -1.0 if action == "seek_back" else 1.0
        _native_operation(app, "Seeking replay", lambda: app.controller.seek_relative(delta, tick_rate=app.project.tick_rate), bridge)
    elif action == "console":
        _native_operation(app, "Toggling game console", lambda: app.controller.toggle_console(enabled=bool(event["value"])), bridge)
    elif action == "game_ui":
        _native_operation(app, "Switching replay UI", lambda: app.controller.toggle_game_ui(enabled=bool(event["value"])), bridge)
    elif action == "flight":
        # A failed target lookup must not remain cached across an explicit retry
        # (for example after returning from the game UI or seeking).
        app._native_attach_cache = None
        publish()
        def enter_flight():
            res = app.controller.enter_native_flight()
            hp = getattr(app.project, "hud_presets", None)
            if hp is not None and getattr(hp, "follows_camera_kind", False):
                sync_fn = getattr(app.controller, "sync_live_hud_preset", None)
                if callable(sync_fn):
                    sync_fn("free", hp, hero_verified=False)
            return res
        _native_operation(app, "Entering free camera", enter_flight, bridge)
    elif action == "stop_game_follow":
        def stop_follow():
            res = app.controller.stop_game_follow()
            hp = getattr(app.project, "hud_presets", None)
            if hp is not None and getattr(hp, "follows_camera_kind", False):
                sync_fn = getattr(app.controller, "sync_live_hud_preset", None)
                if callable(sync_fn):
                    sync_fn("free", hp, hero_verified=False)
            return res
        _native_operation(app, "Restoring Game Follow settings", stop_follow, bridge)
    elif action == "panel":
        if event["value"] == 1:
            if (callable(getattr(app.controller, "hero_take_recording_active", None))
                    and app.controller.hero_take_recording_active()):
                # Stop sampling on the worker thread BEFORE leaving Play-Hero so
                # camera handoff never adds dead tail frames and native pose solving
                # never stalls the desktop UI thread.
                recorder = app.controller.stage_hero_take_recorder()
                take_uid = recorder.actor_uid
                take_start = recorder.start_time_s
                take_hero = recorder.hero_id
                def return_from_live_take():
                    captured = app.controller.stop_hero_take_recording(cancel=False)
                    consume = getattr(app.controller, "consume_native_live_take", None)
                    native_cap = consume() if callable(consume) else None
                    app.controller.toggle_game_ui(enabled=False)
                    bridge.configure_editor(owner="panel")
                    return (captured, native_cap)
                def bake_after_return(result):
                    captured, native_cap = result
                    _bake_captured_hero_take(
                        app,
                        uid=take_uid,
                        start_s=take_start,
                        hero_id=take_hero,
                        samples=captured,
                        native_capture=native_cap,
                        publish=publish,
                    )
                _native_operation(app, "Finishing live hero take", return_from_live_take, bridge,
                                  complete=bake_after_return)
            else:
                def return_to_editor():
                    if (_value(app, "video_source", "Camera path") == "Player POV"
                            or getattr(app.controller, "_follow_active", False) is True):
                        app.controller.open_pov_panel()
                    else:
                        app.controller.toggle_game_ui(enabled=False)
                    bridge.configure_editor(owner="panel")
                _native_operation(app, "Opening in-game editor", return_to_editor, bridge)
        elif event["value"] == 2:
            _native_operation(app, "Activating viewport orbit",
                              lambda: app.controller.enter_native_flight(owner="panel"), bridge)
    elif action == "start_game_follow":
        from .follow_camera import FollowSettings, MODE_HERO_CHASE, MODE_PLAYER_VIEW
        if getattr(app, 'preview_attach', False):
            raise ValueError('Detach the bone preview before Game Follow.')
        pose = event['pose']
        if pose[2] == -1:
            mode = int(pose[3])
            custom_flag = int(pose[4])
            steady_flag = int(pose[5])
            if (pose[3] != mode or mode not in (MODE_HERO_CHASE, MODE_PLAYER_VIEW)
                    or pose[4] != custom_flag or custom_flag not in (0, 1)
                    or pose[5] != steady_flag or steady_flag not in (0, 1)
                    or pose[6] != 0):
                raise ValueError('Invalid Game Follow update.')
            settings = FollowSettings(distance=event['value'], shoulder=pose[0], height=pose[1],
                                      mode=mode, custom_offsets=bool(custom_flag),
                                      steady_crouch=bool(steady_flag))
            settings.values()
            _native_operation(app, 'Updating Game Follow',
                              lambda: app.controller.update_game_follow(settings), bridge)
            return True
        prev = getattr(app.controller, '_follow_settings', None)
        mode = prev.mode if isinstance(prev, FollowSettings) else MODE_PLAYER_VIEW
        custom_offsets = prev.custom_offsets if isinstance(prev, FollowSettings) else False
        steady_crouch = prev.steady_crouch if isinstance(prev, FollowSettings) else False
        settings = FollowSettings(distance=event['value'], shoulder=pose[0], height=pose[1],
                                  mode=mode, custom_offsets=custom_offsets,
                                  steady_crouch=steady_crouch)
        settings.values()
        roster = bridge.editor_roster()
        index = int(pose[2])
        players = roster.get('players', []) if isinstance(roster, dict) else []
        if (pose[2] != index or not 0 <= index < len(players)
                or players[index].get('handle') != pose[3]
                or players[index].get('entity_index') != pose[4]
                or pose[5] != (players[index].get('model', 0) & 0xffffffff)
                or pose[6] != (players[index].get('model', 0) >> 32)):
            raise ValueError('The player list changed. Select the hero again.')
        player = dict(players[index])
        def start_follow():
            status = bridge.status()
            if not status.get('paused'):
                if getattr(app.controller, '_fast_active', lambda: False)():
                    app.controller._fast.pause()
                else:
                    app.controller._request('demo_pause', timeout=2.0, allow_error=True)
                app.controller._wait_paused_native_view(bridge, int(status.get('frame_count', 0)))
            res = app.controller.start_selected_game_follow(settings, player, _from_panel=True)
            app._selected_follow_hero = dict(player)
            hp = getattr(app.project, "hud_presets", None)
            if hp is not None and getattr(hp, "follows_camera_kind", False):
                sync_fn = getattr(app.controller, "sync_live_hud_preset", None)
                if callable(sync_fn):
                    from .follow_camera import MODE_HERO_CHASE
                    is_chase = getattr(settings, "mode", None) == MODE_HERO_CHASE
                    sync_fn("follow" if is_chase else "pov", hp, hero_verified=(not is_chase))
            return res

        def follow_ready(_res):
            # Auto-switch Export Source to Player POV when no 2-key camera path exists
            # so users can go straight from selecting a hero to previewing/recording POV.
            if (len(getattr(app.project, "keyframes", ())) < 2
                    and hasattr(app, "video_source")
                    and app.video_source.get() != "Player POV"):
                app.video_source.set("Player POV")
                if callable(getattr(app, "_video_source_changed", None)):
                    app._video_source_changed()
            editor_publication.publish_proj_follow_v2(app, bridge=bridge, force=True)
            publish()

        _native_operation(app, 'Starting Game Follow', start_follow, bridge, complete=follow_ready)
    elif action == "set_video_source":
        if event["value"] not in (0, 1):
            raise ValueError("Unknown video camera source")
        app.video_source.set("Player POV" if event["value"] else "Camera path")
        app._video_source_changed()
        publish()
        _sync_live_hud_presets(app, bridge)
    elif action == "set_pov_duration":
        value = event["value"]
        if not math.isfinite(value) or not .1 <= value <= 120:
            raise ValueError("POV duration must be between 0.1 and 120 seconds")
        app.video_pov_duration.set(f"{value:g}")
        publish()
    elif action == "set_speed":
        value = event["value"]
        if not math.isfinite(value) or not 1 <= value <= 10000:
            raise ValueError("Movement speed must be between 1 and 10,000")
        def saved(_settings):
            if hasattr(app, "editor_move_speed"):
                app.editor_move_speed.set(f"{value:g}")
            publish()
        app._submit("Saving movement speed", lambda: app._commit_settings(movement_speed=value), saved)
    elif action in ("set_playback_speed", "set_playback_rate"):
        value = event["value"]
        if isinstance(value, bool) or not isinstance(value, (float, int)) or not math.isfinite(value):
            raise ValueError("Playback option must be a finite number")
        if action == "set_playback_speed":
            if not .05 <= value <= 4:
                raise ValueError("Playback speed must be between 0.05 and 4.")
            if getattr(app.controller, "_export_timing", None) is not None:
                app.status_text.set("Stop the fixed-step export before changing playback speed.")
                publish()
                return True
            app.speed.set(f"{value:g}")
            app._submit("Applying playback speed", lambda: app.controller.set_playback_speed(value))
        else:
            if app.controller.status().get("playing") or getattr(app, "playing", False):
                app.status_text.set("Stop path playback before changing the update rate.")
                return True
            if value not in (30, 60, 120):
                raise ValueError("Choose a playback update rate of 30, 60, or 120.")
            app.rate.set(str(int(value)))
        publish()
    elif action in ("set_video_fps", "set_video_bitrate", "set_video_encoder"):
        value = event["value"]
        if isinstance(value, bool) or not isinstance(value, (float, int)) or not math.isfinite(value):
            raise ValueError("Export option must be a finite number")
        if value != int(value):
            raise ValueError("Export option must be a whole number")
        value = int(value)
        if action == "set_video_fps":
            if value not in VIDEO_FPS:
                raise ValueError("Video FPS must be 30, 60, 120, 300, or 600.")
            app.video_fps.set(str(value))
        elif action == "set_video_bitrate":
            if value not in VIDEO_BITRATE_MBPS:
                raise ValueError("Video bitrate must be 10, 20, or 40 Mbps.")
            label = next((name for name, bps in BITRATE_PRESETS.items()
                          if bps == value * 1_000_000), None)
            if label is None:
                raise ValueError("Video bitrate must be 10, 20, or 40 Mbps.")
            app.video_bitrate.set(label)
        else:
            if not 0 <= value <= CODEC_MAX:
                raise ValueError("Unknown video encoder.")
            app.video_codec.set(_codec_label(value))
        publish()
    elif action in _VIDEO_BOOL_ACTIONS:
        attr, err, stage_only = _VIDEO_BOOL_ACTIONS[action]
        if event["value"] not in (0, 1):
            raise ValueError(err)
        if stage_only and not getattr(app.controller, "_stage_map", None):
            raise ValueError("Reference SFX export belongs to Stage takes.")
        getattr(app, attr).set(bool(event["value"]))
        publish()
    elif action == "set_video_fixed_step":
        app.video_fixed_step.set(bool(event["value"]))
        publish()
    elif action == "set_video_shutter_samples":
        if event["value"] not in shutter.SAMPLES:
            raise ValueError("Motion blur samples must be Off, 4, 8, 16 or 32.")
        app.video_shutter_samples.set(shutter.sample_label(int(event["value"])))
        publish()
    elif action == "set_video_shutter_angle":
        if event["value"] not in shutter.ANGLES:
            raise ValueError("Shutter angle must be 90, 180 or 360 degrees.")
        app.video_shutter_angle.set(shutter.angle_label(int(event["value"])))
        publish()
    elif action == "set_video_depth":
        if event["value"] not in (0, 1):
            raise ValueError("Depth master must be on or off.")
        app.video_depth.set(bool(event["value"]))
        if app.video_depth.get():
            app.video_fixed_step.set(True)
        else:
            app.video_depth_exr.set(False)
        publish()
    elif action == "set_video_depth_exr":
        if event["value"] not in (0, 1):
            raise ValueError("Depth EXR sequence must be on or off.")
        app.video_depth_exr.set(bool(event["value"]) and bool(app.video_depth.get()))
        publish()
    elif action in ("set_video_layer_world", "set_video_layer_players", "set_video_layer_effects",
                    "set_video_layer_sky", "set_video_clean_world_plate"):
        if event["value"] not in (0, 1):
            raise ValueError("Video layer must be on or off.")
        var = getattr(app, action.removeprefix("set_"), None)
        if var is not None:
            var.set(bool(event["value"]))
        app._layer_toggled()
        publish()
    elif action == "set_video_aov":
        raw = event["value"]
        if (isinstance(raw, bool) or not isinstance(raw, (int, float))
                or not math.isfinite(raw) or raw != int(raw) or raw < 0 or raw >= 21 * 256):
            raise ValueError("Invalid Cinema HDR AOV setting.")
        field, val = divmod(int(raw), 256)
        bool_fields = {
            0: "video_aov_beauty_hdr",
            1: "video_aov_players_hdr",
            2: "video_aov_emission",
            3: "video_aov_shadows",
            4: "video_aov_shadow_ao",
            5: "video_aov_multipart",
            8: "video_aov_crypto_hero",
            9: "video_aov_crypto_object",
            10: "video_aov_crypto_material",
            12: "video_shutter_centered",
            13: "video_shutter_linear",
            16: "video_world_hide_shadows",
            17: "video_layer_npcs",
            18: "video_players_edge_aa",
            19: "video_game_audio",
            20: "video_reconstructed_audio",
        }
        if field in bool_fields:
            if val not in (0, 1):
                raise ValueError("AOV switch must be on or off.")
            if field == 20 and val == 1 and getattr(getattr(app, "controller", None), "_stage_map", None):
                raise ValueError("Reconstructed audio is only available in Replay mode.")
            var = getattr(app, bool_fields[field], None)
            if var is not None:
                var.set(bool(val))
            if field == 3 and not val:
                ao_var = getattr(app, "video_aov_shadow_ao", None)
                if ao_var is not None:
                    ao_var.set(False)
            if field in (1, 2, 3, 17):
                toggle_fn = getattr(app, "_layer_toggled", None)
                if callable(toggle_fn):
                    toggle_fn()
        elif field == 6:
            labels = ("Off", "World Normals (mat_debug)", "Depth Normals (0-pass)")
            if not 0 <= val < len(labels):
                raise ValueError("Invalid AOV normal mode.")
            var = getattr(app, "video_aov_normal_mode", None)
            if var is not None:
                var.set(labels[val])
        elif field == 7:
            labels = ("ZIP16", "ZIPS", "None")
            if not 0 <= val < len(labels):
                raise ValueError("Invalid AOV EXR compression.")
            var = getattr(app, "video_aov_compression", None)
            if var is not None:
                var.set(labels[val])
        elif field == 11:
            labels = shutter.PROFILE_LABELS
            if not 0 <= val < len(labels):
                raise ValueError("Invalid shutter weight profile.")
            var = getattr(app, "video_shutter_profile", None)
            if var is not None:
                var.set(labels[val])
        elif field == 14:
            labels = shutter.ODT_LABELS
            if not 0 <= val < len(labels):
                raise ValueError("Invalid ODT display transform.")
            var = getattr(app, "video_odt_mode", None)
            if var is not None:
                var.set(labels[val])
        elif field == 15:
            labels = shutter.LUT_SHAPER_LABELS
            if not 0 <= val < len(labels):
                raise ValueError("Invalid LUT shaper.")
            var = getattr(app, "video_lut_shaper", None)
            if var is not None:
                var.set(labels[val])
        else:
            raise ValueError("Unknown Cinema HDR AOV field.")
        if callable(getattr(app, "_layer_toggled", None)):
            app._layer_toggled()
        export_page = getattr(app, "export_page", None)
        if export_page is not None:
            if callable(getattr(export_page, "sync_pass_options", None)):
                export_page.sync_pass_options()
            if callable(getattr(export_page, "sync_motion_blur", None)):
                export_page.sync_motion_blur()
        publish()
    elif action == "set_video_speed":
        value = event["value"]
        if (isinstance(value, bool) or not isinstance(value, (int, float))
                or not math.isfinite(value) or not .05 <= value <= 4):
            raise ValueError("Export speed must be between 0.05 and 4.")
        app.video_export_speed.set(f"{value:g}")
        publish()
    elif action in ("set_attach_target", "attach_cycle_target"):
        roster = getattr(app, "attach_roster", None)
        players = roster.get("players", []) if isinstance(roster, dict) else []
        if not players:
            app.status_text.set("No live players are available for the attach camera yet.")
            return True
        requested = int(event["value"]) if action == "set_attach_target" else -1

        def mutate_target(key):
            if action == "set_attach_target":
                if not 0 <= requested < len(players):
                    raise ValueError("The selected attach player is no longer in the roster.")
                player = players[requested]
            else:
                current = -1
                for position, candidate in enumerate(players):
                    if (isinstance(key.attach, AttachKey)
                            and candidate.get("handle") == key.attach.handle
                            and str(candidate.get("model_path") or "") == key.attach.model):
                        current = position
                        break
                step = -1 if float(event.get("value", 1)) < 0 else 1
                if current < 0:
                    next_idx = len(players) - 1 if step < 0 else 0
                else:
                    next_idx = (current + step) % len(players)
                player = players[next_idx]
            attach = key.attach if isinstance(key.attach, AttachKey) else AttachKey()
            attach.handle = int(player.get("handle", 0))
            attach.entity_id = int(player.get("entity_index", 0) or 0)
            attach.model = str(player.get("model_path") or "")
            key.attach = attach
            key.source = "attach"

        if not app.project.keyframes:
            from .bone_picker import start_attached_view
            start_attached_view(app, mutate_target, publish=publish, open_bone_picker=False)
            return True
        _attach_edit(app, mutate_target)
        publish()
    elif action in ("set_attach_point", "attach_cycle_point"):
        requested = int(event["value"]) if action == "set_attach_point" else -1
        if action == "set_attach_point" and requested not in (0, 1, 2):
            raise ValueError("Unknown attach point.")

        def mutate_point(key):
            key.attach.point = (("eyes", "weapon", "bone")[requested] if action == "set_attach_point"
                                else ("weapon" if key.attach.point == "eyes" else "eyes"))
            key.attach.bone = (key.attach.bone or "head") if key.attach.point == "bone" else ""

        _attach_mutate(app, publish, mutate_point,
                       require_err="Choose a live player before changing the attach point.")
    elif action == "set_attach_bone":
        bones = bridge.editor_bones()
        index = int(event["value"])
        pose = event.get("pose") or ()
        if (not bones or not pose or pose[0] != bones["sequence"] or
                event["value"] != index or not 0 <= index < len(bones["names"])):
            raise ValueError("The bone picker changed; select the bone again.")

        def mutate_bone(key):
            attach = key.attach
            if (not isinstance(attach, AttachKey) or attach.handle != bones["handle"] or
                    attach.entity_id != bones["entity_id"] or model_token(attach.model) != bones["model"]):
                raise ValueError("The bone picker belongs to a different player.")
            attach.point = "bone"
            attach.bone = bones["names"][index]

        _attach_edit(app, mutate_bone)
    elif action == "set_attach_offsets":
        pose = event.get("pose") or []
        if len(pose) != 7 or any(not math.isfinite(c) for c in pose):
            raise ValueError("Attach offsets must be finite numbers.")
        offsets = tuple(float(c) for c in pose[:6])
        if any(abs(c) > ATTACH_OFFSET_LIMIT for c in offsets):
            raise ValueError("Attach offsets are outside the supported range.")
        _attach_mutate(app, publish, lambda key: setattr(key.attach, "offset", offsets),
                       require_err="Choose a live player before editing offsets.")
    elif action == "set_attach_smoothing":
        smoothing = _req_num(event["value"], "Attach smoothing must be between 0 and 5 seconds.", 0, 5)
        _attach_mutate(app, publish, lambda key: setattr(key.attach, "smoothing", smoothing),
                       require_err="Choose a live player before setting smoothing.")
    elif action == "set_attach_hide":
        if event["value"] not in (0, 1, 2, 3):
            raise ValueError("Attach visibility and clearance choice is invalid.")
        hide = bool(int(event["value"]) & 1)
        clearance = "auto" if int(event["value"]) & 2 else "exact"

        def mutate_hide(key):
            key.attach.hide_body = hide
            key.attach.clearance_mode = clearance

        _attach_mutate(app, publish, mutate_hide, require_err="Choose a live player before hiding the body.")
    elif action == "set_attach_vertical_aim_lock":
        if isinstance(event["value"], bool) or event["value"] not in (0, 1):
            raise ValueError("Vertical aim lock must be on or off.")
        pose = event.get("pose") or ()
        from .bone_picker import _selected_camera_index
        index = _selected_camera_index(app)
        history = getattr(app, "shot_history", None)
        if (len(pose) != 7 or history is None or pose[0] != history.revision or
                index is None or pose[1] != index):
            raise ValueError("The camera changed. Select it and try again.")
        if getattr(app, "_attach_snap_pending", False):
            raise ValueError("Wait for Attach here to finish before changing vertical aim lock.")
        if not app._shot_edit_ready():
            return True

        def mutate_aim(key):
            if not isinstance(key.attach, AttachKey) or key.attach.point not in ("bone", "weapon"):
                raise ValueError("Choose a bone or weapon before changing vertical aim lock.")
            key.attach.lock_vertical_aim = bool(event["value"])

        _attach_edit(app, mutate_aim)
        app.status_text.set("Vertical aim lock changed. Snap again to keep the current view.")
        publish()
    elif action == "set_attach_dead_eyes":
        raw_op = event.get("value")
        pose = event.get("pose") or ()
        if (isinstance(raw_op, bool) or not isinstance(raw_op, (int, float))
                or raw_op != int(raw_op) or not 0 <= int(raw_op) <= 2 or not len(pose)):
            raise ValueError("Invalid Dead-Eyes attach option.")
        op_i = int(raw_op)
        v_raw = pose[0]
        if isinstance(v_raw, bool) or not isinstance(v_raw, (int, float)) or v_raw != int(v_raw):
            raise ValueError("Invalid Dead-Eyes value.")
        v_i = int(v_raw)

        def mutate_dead_eyes(key):
            if not isinstance(key.attach, AttachKey):
                raise ValueError("Select an attached camera before editing Dead-Eyes.")
            if op_i == 0:
                modes = ("off", "hold", "ragdoll")
                if not 0 <= v_i < len(modes):
                    raise ValueError("Dead-Eyes mode must be off, hold, or ragdoll.")
                key.attach.dead_eyes_mode = modes[v_i]
            elif op_i == 1:
                if v_i not in (0, 1):
                    raise ValueError("Free-aim must be on or off.")
                key.attach.orientation_mode = "free" if v_i else "legacy"
            elif op_i == 2:
                respawns = ("hold", "reacquire")
                if not 0 <= v_i < len(respawns):
                    raise ValueError("Respawn mode must be hold or reacquire.")
                key.attach.dead_eyes_on_respawn = respawns[v_i]

        _attach_edit(app, mutate_dead_eyes)
        app.status_text.set("Dead-Eyes attach option updated.")
        publish()
    elif action == "set_source_blend":
        value = float(event["value"])
        if not math.isfinite(value) or not 0 <= value <= 10:
            raise ValueError("Source blend must be between 0 and 10 seconds")
        _attach_edit(app, lambda key: setattr(key, "source_blend", value))
        publish()
    elif action == "attach_reset":
        from .editor_session import cancel_snap
        app.preview_attach = False
        cancel_snap(app, None)

        def mutate_reset(key):
            key.source = "free"
            key.attach = None

        _attach_edit(app, mutate_reset)
        publish()
    elif action == "attach_preview":
        if event["value"] not in (0, 1):
            raise ValueError("Attach preview must be on or off.")
        if getattr(app, "_attach_snap_pending", False):
            if event["value"] == 1:
                return True
            from .editor_session import cancel_snap
            cancel_snap(app, None)
        if event["value"] == 1 and getattr(app.controller, "_follow_active", False) is True:
            project = app.project

            def prepare_after_follow():
                app.controller.enter_native_flight(owner="panel")
                st = bridge.status()
                if not st.get("paused"):
                    app.controller.toggle_replay()
                    app.controller._wait_paused_native_view(bridge, int(st.get("frame_count", 0)))

            def attached_after_follow(_):
                if app.project is not project:
                    raise ValueError("The shot changed while switching from Follow. Select the camera again.")
                _request_snap(app, bridge, publish)

            app._submit("Switching Follow to attached camera", prepare_after_follow, attached_after_follow)
            return True
        if event["value"] == 1 and not getattr(app, "preview_attach", False):
            st = bridge.status() if callable(getattr(bridge, "status", None)) else {}
            if st.get("paused") is False and callable(getattr(app, "_submit", None)):
                project = app.project

                def pause_for_attach():
                    app.controller.toggle_replay()
                    app.controller._wait_paused_native_view(bridge, int(st.get("frame_count", 0)))

                def attached_after_pause(_):
                    if app.project is not project:
                        raise ValueError("The shot changed while pausing for attach. Try again.")
                    _request_snap(app, bridge, publish)

                app._submit("Pausing replay for attach", pause_for_attach, attached_after_pause)
                return True
            _request_snap(app, bridge, publish)
            return True
        app.preview_attach = bool(event["value"])
        app.status_text.set("Attach preview on. Fly with WASD/mouse to edit the offsets."
                            if app.preview_attach else "Attach preview off.")
        publish()
        if not app.preview_attach:
            def detach_camera():
                res = app.controller.enter_native_flight(owner="panel")
                hp = getattr(app.project, "hud_presets", None)
                if hp is not None and getattr(hp, "follows_camera_kind", False):
                    sync_fn = getattr(app.controller, "sync_live_hud_preset", None)
                    if callable(sync_fn):
                        sync_fn("free", hp, hero_verified=False)
                return res
            _native_operation(app, "Detaching camera", detach_camera, bridge)
    else:
        raise ValueError("The native editor requested an unsupported UI action")
    return True


def _request_snap(app, bridge, publish):
    from .bone_picker import _selected_camera_index
    index = _selected_camera_index(app, select_default=True)
    if index is None or not 0 <= index < len(app.project.keyframes):
        raise ValueError("Select an attached camera before attaching.")
    selected = app.project.keyframes[index]
    if selected.source != "attach" or not isinstance(selected.attach, AttachKey):
        raise ValueError("Select an attached camera before attaching.")
    app._attach_snap_context = {
        "project": app.project, "index": index, "key": copy.deepcopy(selected), "bridge": bridge,
    }
    app._attach_snap_request = int(getattr(app, "_attach_snap_request", 0)) + 1
    app._attach_snap_pending = True
    app._attach_snap_started = time.monotonic()
    app.status_text.set("Attaching here...")
    publish()


def _panel_gate(app, bridge, noun):
    if not app._shot_edit_ready():
        return False
    state = bridge.editor_status()
    if (not state.get("enabled") or not state.get("ready") or not state.get("focused")
            or not state.get("paused") or state.get("input_mode") != "panel"):
        app.status_text.set(f"{noun} edit cancelled. Pause the replay and return to Dolly's controls.")
        return False
    return True


def _selected_matches(app, index, noun):
    selected = app._selection_index(app.camera_tree)
    selected = selected if selected is not None and 0 <= selected < len(app.project.keyframes) else 0
    if selected != index:
        app.status_text.set(f"{noun} edit cancelled because the selected camera changed.")
        return False
    return True


def _validate_camera_curve_event(app, event, err):
    pose, val = event.get("pose"), event.get("value")
    if (not isinstance(pose, (tuple, list)) or len(pose) != 7
            or any(isinstance(x, bool) or not isinstance(x, (int, float)) or not math.isfinite(x) for x in pose)
            or isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val)
            or val != int(val) or pose[6] != 0
            or any(p != int(p) or not 0 <= p <= 0xFFFFFFFF for p in pose[4:6])):
        raise ValueError(err)
    return pose, int(val)


def _check_curve_session(app, revision, pose):
    session_id = int(pose[4]) | int(pose[5]) << 32
    history = getattr(app, "shot_history", None)
    if history is None or revision != history.revision or not session_id or session_id != visualization_session(app):
        raise ValueError("The shot changed. Select the camera again.")


def _edit_camera_position_tangents(app, event, bridge):
    from .native_path import MAX_CAMERA_KEYS
    from .path import POSITION_CHANNELS, TANGENT_MODES

    pose, encoded = _validate_camera_curve_event(app, event, "Invalid in-game arrival/departure edit")
    if not 0 <= encoded < MAX_CAMERA_KEYS * 12 or pose[0] != int(pose[0]) or not 1 <= pose[0] <= 0xFFFFFFFF:
        raise ValueError("Invalid in-game arrival/departure edit")
    index, remainder = divmod(encoded, 12)
    axis, mode_number = divmod(remainder, 4)
    revision, incoming, outgoing, anchor = pose[:4]
    _check_curve_session(app, revision, pose)
    if index >= len(app.project.keyframes):
        raise ValueError("Choose a camera for its arrival/departure controls.")
    mode, name = TANGENT_MODES[mode_number], POSITION_CHANNELS[axis]
    if (mode in ("auto", "flat") and (incoming != 0 or outgoing != 0)
            or mode == "linked" and incoming != outgoing):
        raise ValueError("Auto and Flat use zero slope payloads; Linked arrival/departure slopes must match.")
    key = app.project.keyframes[index]
    if key.time != anchor:
        raise ValueError("The camera timing changed. Select the camera again.")
    if key.source != "free":
        raise ValueError("Curves edit free-camera keys. Use attachment offsets for a tracked camera.")
    if app.project.interpolation != "smooth":
        raise ValueError("Arrival/departure controls apply in Smooth mode; saved handles are preserved in other modes.")
    if not _panel_gate(app, bridge, "Arrival/departure") or not _selected_matches(app, index, "Arrival/departure"):
        return False
    candidate = copy.deepcopy(app.project)
    slopes = {} if mode in ("auto", "flat") else dict(incoming=float(incoming), outgoing=float(outgoing))
    if not candidate.set_camera_tangent(index, name, mode, **slopes):
        return False
    app._commit_project(candidate, key.time)
    app.status_text.set(f"Camera {index + 1:02d} {name.upper()} arrival/departure set to {mode.title()}. Preview to check the move.")
    return True


CAMERA_EASE_LABELS = {"linear": "Linear", "smooth": "Easy Ease", "step": "Step"}


def _edit_camera_ease(app, event, bridge):
    from .path import camera_ease_from_word
    pose, index = _validate_camera_curve_event(app, event, "Invalid in-game camera ease")
    if pose[1] != 0 or pose[2] != int(pose[2]) or not 0 <= pose[2] <= 0xFFFFFFFF:
        raise ValueError("Invalid in-game camera ease")
    revision, anchor = pose[0], pose[3]
    _check_curve_session(app, revision, pose)
    if not 0 <= index < len(app.project.keyframes) - 1:
        raise ValueError("Ease shapes the segment from a camera key to the next one.")
    ease, bezier = camera_ease_from_word(int(pose[2]))
    key = app.project.keyframes[index]
    if key.time != anchor:
        raise ValueError("The camera timing changed. Select the camera again.")
    if not _panel_gate(app, bridge, "Ease"):
        return False
    candidate = copy.deepcopy(app.project)
    if not candidate.set_camera_ease(index, ease, bezier):
        return False
    candidate.validate()
    selected = app._selection_index(app.camera_tree) if hasattr(app, "_selection_index") else None
    select_time = (candidate.keyframes[selected].time
                   if selected is not None and 0 <= selected < len(candidate.keyframes)
                   else key.time)
    app._commit_project(candidate, select_time)
    label = ("Custom ease" if bezier is not None else
             CAMERA_EASE_LABELS[ease] if ease is not None else "The shot's interpolation")
    app.status_text.set(f"Camera {index + 1:02d} to {index + 2:02d}: {label}. "
                        "Preview to check the move.")
    return True


def _edit_camera_curve(app, event, bridge, *, select=False):
    """Commit one full-shot value gesture, with no game seek or live preview."""
    pose, index = _validate_camera_curve_event(app, event, "Invalid in-game curve edit")
    revision, channel, value, anchor = pose[:4]
    _check_curve_session(app, revision, pose)
    if (channel != int(channel) or not 0 <= channel <= 6
            or abs(value) > 1e8 or not 0 <= index < len(app.project.keyframes)
            or (select and (channel != 0 or value != 0))
            or (not select and channel == 6 and not .5 <= value <= 4)):
        raise ValueError("Choose a valid camera curve value (aspect ratio 0.5 to 4).")
    channel = int(channel)
    key = app.project.keyframes[index]
    if key.time != anchor:
        raise ValueError("The camera timing changed. Select the camera again.")
    if not select and key.source != "free":
        raise ValueError("Curves edit free-camera keys. Use attachment offsets for a tracked camera.")
    if not _panel_gate(app, bridge, "Curve"):
        return False
    if select:
        app._native_camera_page = index // CAMERA_LIST_COUNT * CAMERA_LIST_COUNT
        _select(app, index, view=False)
        return True
    if not _selected_matches(app, index, "Curve"):
        return False
    from .native_path import CHANNELS
    name = CHANNELS[channel]
    if abs(channel_value(key, name)) > 1e8:
        raise ValueError("This authored value is outside the in-game curve editor range.")
    if value == channel_value(key, name):
        return False
    keys = copy.deepcopy(app.project.keyframes)
    field = "curve_" + name if 3 <= channel <= 5 else name
    setattr(keys[index], field, float(value))
    app._commit_camera(keys, key.time)
    unit = " units" if channel < 3 else (" degrees" if channel < 6 else "")
    app.status_text.set(f"Camera {index + 1:02d} {name.replace('_', ' ')} set to {value:g}{unit}. Preview to check the move.")
    return True


FULL_SHOT_CAMERA_TARGET = 1


def _check_full_shot_target(app, action, value, pose):
    if len(pose) < 5 or pose[4] != FULL_SHOT_CAMERA_TARGET:
        return
    if action not in ("select_camera", "delete_camera", "set_camera_time"):
        raise ValueError("Invalid in-game camera selection")
    keys = app.project.keyframes
    if (not 0 <= value < len(keys) or not math.isfinite(pose[3])
            or abs(keys[int(value)].time - pose[3]) > 1e-6):
        raise ValueError("The camera list changed. Select the camera again.")


def _edit_camera_value(app, action, index, value, *, snap_to_tick=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError("Invalid in-game camera edit")
    keys = copy.deepcopy(app.project.keyframes)
    key = keys[index]
    if action == "set_camera_time":
        if not snap_to_tick and value < 0:
            raise ValueError("Camera arrival times cannot be negative.")
        edit = float(value)
        if snap_to_tick:
            start, rate = app.project.start_tick, app.project.tick_rate
            if (isinstance(start, bool) or not isinstance(start, int) or start < 0
                    or isinstance(rate, bool) or not isinstance(rate, (int, float))
                    or not math.isfinite(rate) or rate <= 0):
                raise ValueError("The shot's replay clock is unavailable. Check the start tick and tick rate.")
            total = app.controller.status().get("total_ticks")
            maximum = total - 1 if isinstance(total, int) and not isinstance(total, bool) else 2147483647
            if maximum < start:
                raise ValueError("The shot starts beyond the end of this replay.")
            raw_tick = round(start + edit * rate)
            tick = min(maximum, max(0, raw_tick))
            if tick < start:
                from .ui import shot_commands as _sc
                candidate = copy.deepcopy(app.project)
                delta = (start - tick) / rate
                occupied_ticks = {round(start + other.time * rate) for i, other in enumerate(candidate.keyframes) if i != index}
                while tick in occupied_ticks and tick > 0:
                    tick -= 1
                    delta = (start - tick) / rate
                if tick in occupied_ticks:
                    raise ValueError("There is no free replay tick for this camera.")
                candidate.start_tick = tick
                _sc._shift_shot_forward(candidate, delta, skip_key_index=index)
                candidate.keyframes[index].time = 0.0
                candidate.keyframes.sort(key=lambda item: item.time)
                candidate.validate()
                app._commit_project(candidate, 0.0)
                app.status_text.set(f"Camera {index + 1:02d} moved to tick {tick} (0.000 s).")
                return
            occupied = {round(start + other.time * rate) for i, other in enumerate(keys) if i != index}
            if tick in occupied:
                forward = tick
                while forward in occupied and forward <= maximum:
                    forward += 1
                if forward <= maximum:
                    tick = forward
                else:
                    while tick in occupied and tick >= start:
                        tick -= 1
                    if tick < start:
                        raise ValueError("There is no free replay tick for this camera.")
            key.time = (tick - start) / rate
            app._commit_camera(keys, key.time)
            app.status_text.set(f"Camera {index + 1:02d} arrives at tick {tick} ({key.time:.3f} s).")
            return
        for _ in range(16):
            if not any(i != index and abs(other.time - edit) < 1e-6
                       for i, other in enumerate(keys)):
                break
            edit += 0.001
        else:
            raise ValueError("Another camera already arrives at that time.")
        key.time = edit
        app._commit_camera(keys, key.time)
        app.status_text.set(f"Camera {index + 1:02d} arrives at {key.time:.2f} s.")
    else:
        setattr(key, "roll" if key.curve_roll is None else "curve_roll", float(value))
        app._commit_camera(keys, key.time)
        app.status_text.set(f"Camera {index + 1:02d} bank set to {float(value):.1f}°.")


def _attach_edit(app, mutate):
    count = len(app.project.keyframes)
    if not count:
        app.status_text.set("Select a camera view before editing the attach camera.")
        return
    index = app._selection_index(app.camera_tree)
    if index is None or not 0 <= index < count:
        index = 0
    keys = copy.deepcopy(app.project.keyframes)
    key = keys[index]
    mutate(key)
    app._commit_camera(keys, key.time)


def apply_camera_rig(app, rig, *, publish=None, replace_existing=True,
                     save_rig=True, sync_cinema=False):
    candidate = camera_rigs.apply_rig_to_project(
        app.project, rig, replace_existing=replace_existing,
        save_rig=save_rig, sync_cinema=sync_cinema)
    select_time = candidate.keyframes[0].time if candidate.keyframes else None
    app._commit_project(candidate, select_time)
    label = rig.name or camera_rigs.RIG_LABELS.get(rig.rig_type, rig.rig_type.title())
    app.status_text.set(
        f"Compiled {label} rig ({len(candidate.keyframes)} camera keys). Preview to check the move."
    )
    if callable(publish):
        publish()
    return candidate


def _dispatch_apply_camera_rig(app, event, publish):
    vals = _scene_pose_values(event, 7)
    type_idx = int(vals[0])
    if vals[0] == 10.0:
        app._stage_bone_cam_offsets = tuple(float(vals[i]) for i in range(1, 7))
        return
    if vals[0] == 11.0:
        hero_uid = int(event.get("value", 0) or 0)
        start_s = max(0.0, float(vals[1]))
        dur_s = max(0.25, min(60.0, float(vals[2])))
        lock_aim = bool(vals[4])
        sample_hz = float(vals[5]) if vals[5] >= 2.0 else 12.0
        bone_z = float(vals[6]) if vals[6] != 0.0 else 64.0
        offsets = getattr(app, "_stage_bone_cam_offsets", (-95.0, 0.0, 12.0, 0.0, 0.0, 0.0))
        seed = app.project.keyframes[-1] if getattr(app.project, "keyframes", None) else None
        fov = float(seed.fov) if seed is not None else 90.0
        aspect = float(seed.aspect_ratio) if seed is not None else float(app.project.standard_aspect)
        new_keys = camera_rigs.build_stage_bone_camera_keyframes(
            app.project,
            hero_uid=hero_uid,
            start_s=start_s,
            duration_s=dur_s,
            offsets=offsets,
            lock_vertical_aim=lock_aim,
            bone_z_offset=bone_z,
            sample_hz=sample_hz,
            fov=fov,
            aspect_ratio=aspect,
        )
        end_s = start_s + dur_s
        existing = [k for k in (app.project.keyframes or []) if not (start_s - 1e-4 <= k.time <= end_s + 1e-4)]
        merged = sorted(existing + new_keys, key=lambda k: float(k.time))
        record = getattr(app, "_record_history", None)
        if callable(record):
            record("Append Stage bone camera")
        app.project.keyframes = merged
        if hasattr(app, "_refresh"):
            app._refresh()
        app.status_text.set(
            f"Appended bone camera ({len(new_keys)} keys, {start_s:.2f}s–{end_s:.2f}s)."
        )
        publish()
        return

    ease_idx = int(vals[1])
    if vals[0] != type_idx or not 1 <= type_idx <= len(camera_rigs.RIG_TYPES):
        raise ValueError("Choose a camera rig type (Rail, Crane, Orbit, or Tripod).")
    ease_order = ("linear", "ease_in_out", "ease_in", "ease_out")
    if vals[1] != ease_idx or not 0 <= ease_idx < len(ease_order):
        raise ValueError("Choose a camera rig ease curve.")
    rig_type = camera_rigs.RIG_TYPES[type_idx - 1]
    ease = ease_order[ease_idx]
    duration, span, sweep, lift = vals[2], vals[3], vals[4], vals[5]
    samples = int(vals[6]) if vals[6] >= 2 else 0

    anchor = None
    yaw = 0.0
    live = _live_camera_pose(app)
    if live is not None:
        anchor = tuple(float(v) for v in live[0])
        yaw = float(live[1][1])
    cinema_cfg = getattr(app.project, "cinema", None)
    look_uid = int(getattr(cinema_cfg, "look_at_uid", 0) or 0)
    if look_uid:
        base_map = _stage_base_transforms(app)
        if look_uid in base_map:
            pos = base_map[look_uid][0]
            anchor = (float(pos[0]), float(pos[1]), float(pos[2]) + 48.0)
    seed = None
    if getattr(app.project, "keyframes", None):
        sel_fn = getattr(app, "_selection_index", None)
        idx = sel_fn(app.camera_tree) if callable(sel_fn) and hasattr(app, "camera_tree") else None
        seed = app.project.keyframes[idx] if idx is not None and 0 <= idx < len(app.project.keyframes) else app.project.keyframes[-1]
    if anchor is None:
        if seed is not None:
            anchor = (float(seed.x), float(seed.y), float(seed.z))
            yaw = float(seed.yaw)
        else:
            anchor = (0.0, 0.0, 64.0)
    start_t = float(seed.time) if seed is not None else 0.0
    fov = float(seed.fov) if seed is not None else 90.0
    aspect = float(seed.aspect_ratio) if seed is not None else float(app.project.standard_aspect)
    lens = seed.lens_scale if seed is not None else None
    rig = camera_rigs.build_quick_rig(
        rig_type,
        anchor=anchor,
        yaw=yaw,
        start_time=start_t,
        duration=duration,
        span=span,
        sweep=sweep,
        lift=lift,
        ease=ease,
        samples=samples,
        fov=fov,
        aspect_ratio=aspect,
        lens_scale=lens,
    )
    apply_camera_rig(app, rig, publish=publish)


def _dispatch_stage_constraint(app, event, publish):
    vals = _scene_pose_values(event, 6)
    op = int(vals[0])
    objects = list(getattr(app.project, "objects", None) or ())
    raw_val = event.get("value", 0)
    if isinstance(raw_val, bool) or not isinstance(raw_val, (int, float)) or raw_val != int(raw_val) or raw_val < 0:
        raise ValueError("Invalid stage constraint target.")
    val_int = int(raw_val)

    def _obj_uid(idx: int, role: str) -> int:
        if not 0 <= idx < len(objects):
            raise ValueError(f"Choose a valid {role} object.")
        uid = int(getattr(objects[idx], "uid", 0) or 0)
        if uid <= 0:
            raise ValueError(f"Selected {role} has no scene UID.")
        return uid

    kind_names = stage_constraints.KINDS
    anchor_names = stage_constraints.ANCHORS
    easing_names = stage_constraints.EASINGS

    if op == CONSTRAINT_OP_ADD:
        slave_uid = _obj_uid(val_int, "constrained")
        target_uid = _obj_uid(int(vals[1]), "target")
        kind = kind_names[max(0, min(len(kind_names) - 1, int(vals[2])))]
        anchor = anchor_names[max(0, min(len(anchor_names) - 1, int(vals[3])))]
        maintain = bool(int(vals[4]))
        influence = max(0.0, min(1.0, float(vals[5])))
        add_stage_constraint(
            app, slave_uid, target_uid, kind=kind, target_anchor=anchor,
            influence=influence, maintain_offset=maintain, publish=publish,
        )
        return
    if op == CONSTRAINT_OP_HANDOFF:
        prop_uid = _obj_uid(val_int, "prop")
        target_uid = _obj_uid(int(vals[1]), "hand-off target")
        kind = kind_names[max(0, min(len(kind_names) - 1, int(vals[2])))]
        anchor = anchor_names[max(0, min(len(anchor_names) - 1, int(vals[3])))]
        transition_s = max(0.0, min(5.0, float(vals[4])))
        handoff_stage_prop(
            app, prop_uid, target_uid, new_target_anchor=anchor,
            kind=kind, transition_s=transition_s, publish=publish,
        )
        return
    if op == CONSTRAINT_OP_BAKE:
        slave_uid = _obj_uid(val_int, "constrained")
        remove_after = bool(int(vals[1]))
        fps = float(vals[2]) if vals[2] >= 10.0 else 30.0
        bake_stage_constraints(
            app, slave_uid, fps=fps, remove_constraints=remove_after, publish=publish,
        )
        return

    timeline = _anim_of(app)
    existing = copy.deepcopy(list(timeline.get("constraints", [])))
    match_idx = next((i for i, c in enumerate(existing) if int(c.get("id", 0)) == val_int), -1)
    if match_idx < 0:
        raise ValueError(f"Constraint #{val_int} no longer exists.")

    if op == CONSTRAINT_OP_SET_INFLUENCE:
        infl = max(0.0, min(1.0, float(vals[1])))
        key_it = bool(int(vals[2]))
        ease = easing_names[max(0, min(len(easing_names) - 1, int(vals[3])))]
        if key_it:
            existing[match_idx] = stage_constraints.set_influence_key(
                existing[match_idx], _anim_playhead(app), infl, easing=ease,
            )
            msg = f"Keyed constraint #{val_int} influence to {infl * 100:.0f} %."
        else:
            existing[match_idx]["influence"] = round(infl, 4) + 0.0
            msg = f"Set constraint #{val_int} influence to {infl * 100:.0f} %."
        _anim_set(app, anim_timeline.set_constraints(timeline, existing))
        _scene_changed(app, publish, msg)
        return
    if op == CONSTRAINT_OP_TOGGLE_MUTE:
        muted = bool(int(vals[1]))
        existing[match_idx]["muted"] = muted
        _anim_set(app, anim_timeline.set_constraints(timeline, existing))
        _scene_changed(app, publish, f"{'Muted' if muted else 'Unmuted'} constraint #{val_int}.")
        return
    if op == CONSTRAINT_OP_REMOVE:
        del existing[match_idx]
        _anim_set(app, anim_timeline.set_constraints(timeline, existing))
        _scene_changed(app, publish, f"Removed constraint #{val_int}.")
        return
    raise ValueError(f"Unknown stage constraint operation {op}.")


def _dispatch_hero_take(app, event, bridge, publish):
    vals = _scene_pose_values(event, 2)
    op = int(vals[0])
    opt_bits = int(vals[1]) if len(vals) > 1 else 0
    bake_mode = "pose_keys" if (opt_bits & 1) else "dense"
    capture_vfx = not bool(opt_bits & 2)
    if op == HERO_TAKE_OP_START:
        index = _scene_index(event)
        objects = list(getattr(app.project, "objects", None) or ())
        actor_uid = int(objects[index].uid) if 0 <= index < len(objects) else None
        alive_fn = getattr(app.controller, "_alive", None)
        is_live = callable(alive_fn) and alive_fn() and getattr(app.controller, "_console", None) is not None
        if is_live and bridge is not None and callable(getattr(app, "_submit", None)):
            uid, model_hint, label = _selected_hero_actor(app, actor_uid)
            actor_obj = _actor_object_by_uid(app, uid)
            actor_pos = getattr(actor_obj, "position", None) if actor_obj is not None else None
            actor_ang = getattr(actor_obj, "angles", None) if actor_obj is not None else None
            start_s = _anim_playhead(app)
            resolved_hero = _hero_id_from_model(model_hint)
            def begin_live_take():
                return app.controller.start_hero_take_recording(
                    uid,
                    start_time_s=start_s,
                    hero_id=resolved_hero,
                    model_path=model_hint,
                    actor_position=actor_pos,
                    actor_angles=actor_ang,
                    enter_play_hero=True,
                    bake_mode=bake_mode,
                    capture_vfx=capture_vfx,
                )
            def finish_start(_result):
                app.status_text.set(f"Recording live hero take for {label} from {start_s:.2f} s.")
                if callable(publish):
                    publish()
            _native_operation(app, "Starting live hero take", begin_live_take, bridge,
                              complete=finish_start)
            return
        start_hero_take(app, actor_uid, publish=publish, bake_mode=bake_mode,
                        capture_vfx=capture_vfx)
        return
    if op == HERO_TAKE_OP_STOP_BAKE or op == HERO_TAKE_OP_CANCEL:
        cancel = op == HERO_TAKE_OP_CANCEL
        alive_fn = getattr(app.controller, "_alive", None)
        is_live = callable(alive_fn) and alive_fn() and getattr(app.controller, "_console", None) is not None
        if is_live and bridge is not None and callable(getattr(app, "_submit", None)):
            recorder = app.controller.stage_hero_take_recorder()
            take_uid = recorder.actor_uid
            take_start_s = recorder.start_time_s
            take_hero_id = recorder.hero_id
            def finish_take_worker():
                samples = app.controller.stop_hero_take_recording(cancel=cancel)
                consume = getattr(app.controller, "consume_native_live_take", None)
                native_capture = consume() if callable(consume) else None
                return (samples, native_capture)
            def complete_take(res):
                samples, native_capture = res if isinstance(res, tuple) else ([], None)
                _bake_captured_hero_take(
                    app,
                    uid=take_uid,
                    start_s=take_start_s,
                    hero_id=take_hero_id,
                    samples=samples,
                    native_capture=native_capture,
                    publish=publish,
                    cancel=cancel,
                )
            _native_operation(
                app,
                "Cancelling live hero take" if cancel else "Baking live hero take",
                finish_take_worker,
                bridge,
                complete=complete_take,
            )
            return
        stop_and_bake_hero_take(app, publish=publish, cancel=cancel)
        return
        return
    raise ValueError(f"Unknown hero take operation {op}.")


def _dispatch_wave2_action(app, action, event, bridge, publish):
    """Handle Wave 2 in-game actions (IDs 251..256): God Rays/Viewfinder, Camera
    Guard/Clip/Modifiers, 3D Spline Node Drag, ReShade Shader Curves,
    Multi-Cam Cut Attach, and Pose Library v2 partial-mask apply/save."""
    from . import pose_library, wave2_wire

    pose = list(event.get("pose") or (0.0,) * 7)
    pose += [0.0] * max(0, 7 - len(pose))
    val = float(event.get("value", 0.0) or 0.0)

    if action in ("set_wave2_post_fx", "set_wave2_camera"):
        op = int(round(pose[0]))
        if action == "set_wave2_post_fx":
            attr, bridge_fn, default_fn = "_wave2_post_fx", "configure_wave2_post_fx", wave2_wire.default_post_fx_ext
            cfg = dict(getattr(app, attr, None) or default_fn())
            if op in (0, 2, 3):
                cfg[{0: "god_rays", 2: "focus_peaking", 3: "zebras"}[op]] = bool(pose[1] >= 0.5)
            elif op == 1:
                cfg.update(god_rays_intensity=float(pose[1]), god_rays_decay=float(pose[2]), god_rays_tint=float(pose[3]))
            elif op == 4:
                cfg["peaking_color"] = max(0, min(3, int(round(pose[1]))))
            elif op == 5:
                cfg.update(focus_distance=float(pose[1]), focus_band=float(pose[2]), peaking_strength=float(pose[3]))
            elif op == 6:
                cfg["zebra_threshold"] = float(pose[1])
            elif op == 7:
                cfg["pre_tonemap_post_fx"] = bool(pose[1] >= 0.5)
                cfg["odt_mode"] = max(0, min(3, int(round(pose[2]))))
                cfg["lut_shaper"] = max(0, min(2, int(round(pose[3]))))
            elif op in (8, 9, 10, 11, 12, 13, 14, 15, 16):
                from . import optical_dof as odof_mod
                proj = getattr(app, "project", None)
                cur = getattr(proj, "optical_dof", odof_mod.OPTICAL_DOF_DEFAULT)
                if not isinstance(cur, odof_mod.OpticalDof):
                    cur = odof_mod.OPTICAL_DOF_DEFAULT
                status_msg = ""
                if op == 8:
                    fl = int(round(pose[1])) & odof_mod.FLAG_MASK
                    nxt = cur.updated(
                        enabled=bool(fl & odof_mod.FLAG_ENABLED),
                        rack_link=bool(fl & odof_mod.FLAG_RACK_LINK),
                        catseye_enabled=bool(fl & odof_mod.FLAG_CATSEYE),
                        autofocus_lock=bool(fl & odof_mod.FLAG_AUTOFOCUS_LOCK),
                        blades=int(round(pose[2])),
                        quality=odof_mod.QUALITY_FROM_CODE.get(int(round(pose[3])), "balanced"),
                    )
                elif op == 9:
                    nxt = cur.updated(
                        aperture_fstop=float(pose[1]),
                        focal_length_mm=float(pose[2]),
                        focus_distance=float(pose[3]),
                        sensor_width_mm=float(pose[4]),
                    )
                elif op == 10:
                    nxt = cur.updated(
                        max_coc_px=float(pose[1]),
                        blade_rotation=float(pose[2]),
                        anamorphic_squeeze=float(pose[3]),
                        catseye_strength=float(pose[4]),
                    )
                elif op == 11:
                    nxt = cur.updated(
                        bokeh_highlight_boost=float(pose[1]),
                        bokeh_threshold=float(pose[2]),
                        near_bias=float(pose[3]),
                        far_bias=float(pose[4]),
                        pull_push_strength=float(pose[5]),
                    )
                elif op == 12:
                    t_key = float(pose[1])
                    ease_raw = int(round(pose[6]))
                    ease_arg = ease_raw if 0 <= ease_raw < len(odof_mod.EASING_MODES) else None
                    nxt = cur.upsert_keyframe(
                        t_key,
                        focus_distance=float(pose[2]),
                        aperture_fstop=float(pose[3]),
                        focal_length_mm=float(pose[4]),
                        max_coc_px=float(pose[5]),
                        easing=ease_arg,
                    )
                    status_msg = f"Keyframed Optical DOF at {t_key:.2f}s ({len(nxt.keyframes)} keys)."
                elif op == 13:
                    t_key = float(pose[1])
                    nxt = cur.delete_keyframe(t_key)
                    status_msg = f"Removed Optical DOF key at {t_key:.2f}s ({len(nxt.keyframes)} left)."
                elif op == 14:
                    nxt = cur.clear_keyframes()
                    status_msg = "Cleared Optical DOF keyframes."
                elif op == 15:
                    t_key = float(pose[1])
                    ease_code = max(0, min(len(odof_mod.EASING_MODES) - 1, int(round(pose[2]))))
                    nxt = cur.set_keyframe_easing(t_key, ease_code)
                    status_msg = f"Optical DOF easing: {odof_mod.EASING_LABELS[ease_code]}."
                else:
                    old_t = float(pose[1])
                    new_t = float(pose[2])
                    nxt = cur.retime_keyframe(old_t, new_t)
                    status_msg = f"Moved Optical DOF key to {new_t:.2f}s."
                if proj is not None:
                    record = getattr(app, "_record_undo", None)
                    if callable(record) and cur != nxt:
                        record()
                    proj.optical_dof = nxt
                    mark = getattr(app, "_mark_dirty", None)
                    if callable(mark) and cur != nxt:
                        prev_grp = getattr(app, "_history_edit_group", None)
                        app._history_edit_group = f"optical_dof:{op}" if op in (9, 10, 11, 12) else None
                        try:
                            mark()
                        finally:
                            app._history_edit_group = prev_grp
                pub_odof = getattr(bridge, "configure_optical_dof", None) if bridge is not None else None
                if callable(pub_odof):
                    pub_odof(nxt)
                ctrl = getattr(app, "controller", None)
                sync_fn = getattr(ctrl, "sync_optical_dof_suppression", None)
                if callable(sync_fn):
                    try:
                        sync_fn(nxt.enabled)
                    except Exception:  # noqa: BLE001 - never break dispatch
                        pass
                if status_msg and hasattr(app, "status_text"):
                    app.status_text.set(status_msg)
                publish()
                return
        else:
            attr, bridge_fn, default_fn = "_wave2_camera", "configure_wave2_camera", wave2_wire.default_camera_ext
            cfg = dict(getattr(app, attr, None) or default_fn())
            if op in (0, 2, 5):
                cfg[{0: "collision_guard", 2: "clip_override", 5: "spline_drag"}[op]] = bool(pose[1] >= 0.5)
            elif op == 1:
                cfg.update(collision_cushion=float(pose[1]), floor_clearance=float(pose[2]))
            elif op == 3:
                cfg.update(near_clip=max(1.0, min(128.0, float(pose[1]))),
                           far_clip=max(512.0, min(65536.0, float(pose[2]))))
            elif op == 6:
                kind_name = wave2_wire.MOD_KIND_NAMES.get(int(round(pose[1])), "none")
                if kind_name != "none":
                    mods = [dict(m) for m in (cfg.get("modifiers") or ())]
                    found = next((m for m in mods if m.get("kind") == kind_name), None)
                    if found is None:
                        found = {"kind": kind_name, "enabled": False, "weight": 1.0,
                                 "p0": 0.0, "p1": 0.0, "p2": 0.0, "p3": 0.0, "seed": 1}
                        mods.append(found)
                    found["enabled"] = bool(pose[2] >= 0.5)
                    found["weight"] = max(0.0, min(1.0, float(pose[3])))
                    cfg["modifiers"] = mods[:wave2_wire.MAX_CAMERA_MODS]
        setattr(app, attr, cfg)
        if bridge is not None and hasattr(bridge, bridge_fn):
            getattr(bridge, bridge_fn)(cfg)
        publish()
        return

    if action == "move_spline_node":
        idx = int(round(val))
        keys = getattr(app.project, "keyframes", None)
        if not keys or not (0 <= idx < len(keys)):
            raise ValueError("Choose a valid camera spline node to move.")
        old_key = keys[idx]
        from dataclasses import replace
        updated = replace(
            old_key,
            x=round(float(pose[0]), 3),
            y=round(float(pose[1]), 3),
            z=round(float(pose[2]), 3),
            pitch=round(max(-89.0, min(89.0, float(pose[3]))), 3),
            yaw=round(((float(pose[4]) + 180.0) % 360.0) - 180.0, 3),
            roll=round(max(-180.0, min(180.0, float(pose[5]))), 3),
        )
        new_keys = list(keys)
        new_keys[idx] = updated
        app.project.keyframes = new_keys
        if hasattr(app, "_commit_shot_edit"):
            app._commit_shot_edit(f"Move camera spline node {idx + 1}")
        elif hasattr(app, "shot_history") and hasattr(app.shot_history, "push"):
            app.shot_history.push(app.project, f"Move camera spline node {idx + 1}")
        publish()
        return

    if action == "set_shader_curve":
        curves = [dict(c) for c in (getattr(app, "_wave2_shader_curves", None) or ())]
        presets = ("Exposure", "BloomIntensity", "DOF_Blur")
        op = int(round(pose[0]))
        if op == 0:
            pidx = max(0, min(len(presets) - 1, int(round(pose[1]))))
            uname = presets[pidx]
            if not any(c.get("uniform_name") == uname for c in curves) and len(curves) < wave2_wire.MAX_SHADER_CURVES:
                curves.append({"uniform_name": uname, "component_mask": 1, "base_value": float(pose[2]), "keys": []})
        elif op == 1:
            ci = int(round(val))
            if 0 <= ci < len(curves):
                kt = round(max(0.0, float(pose[1])), 3)
                kv = float(pose[2])
                ks = [(t, v) for (t, v) in (curves[ci].get("keys") or ()) if abs(t - kt) > 0.05]
                ks.append((kt, kv))
                ks.sort(key=lambda item: item[0])
                curves[ci]["keys"] = ks[:wave2_wire.MAX_SHADER_CURVE_KEYS]
                curves[ci]["base_value"] = kv
        elif op == 2:
            ci = int(round(val))
            if 0 <= ci < len(curves):
                curves.pop(ci)
        elif op == 3:
            ci = int(round(val))
            if 0 <= ci < len(curves):
                kt = round(max(0.0, float(pose[1])), 3)
                ks = [(t, v) for (t, v) in (curves[ci].get("keys") or ()) if abs(t - kt) > 0.05]
                curves[ci]["keys"] = ks
        elif op == 4:
            # Pin an arbitrary discovered ReShade uniform name packed across pose[1..6] (5 bytes/double).
            raw = bytearray()
            for slot in range(6):
                chunk = int(round(float(pose[1 + slot])))
                for b in range(5):
                    ch = (chunk >> (b * 8)) & 0xFF
                    if ch == 0:
                        break
                    raw.append(ch)
                else:
                    continue
                break
            uname = raw.decode("ascii", errors="ignore").strip()[:31]
            if uname and not any(c.get("uniform_name") == uname for c in curves) and len(curves) < wave2_wire.MAX_SHADER_CURVES:
                curves.append({"uniform_name": uname, "component_mask": 1, "base_value": float(val), "keys": []})
        elif op == 5:
            ci = int(round(val))
            if 0 <= ci < len(curves):
                curves[ci]["base_value"] = float(pose[1])
        app._wave2_shader_curves = curves
        if bridge is not None and hasattr(bridge, "configure_wave2_shader_curves"):
            bridge.configure_wave2_shader_curves(curves)
        publish()
        return

    if action == "set_cut_attach":
        slots = dict(getattr(app, "_wave2_cut_attach", None) or {})
        cam_id = max(0, min(wave2_wire.MAX_CUT_ATTACH_SLOTS - 1, int(round(val))))
        role_id = max(0, min(4, int(round(pose[0]))))
        if role_id == 0:
            slots.pop(cam_id, None)
        else:
            slots[cam_id] = {
                "enabled": True,
                "role_id": role_id,
                "target_handle": int(round(pose[3])) if pose[3] > 0 else 0,
                "point": max(0, min(2, int(round(pose[1])))),
                "lock_vertical_aim": bool(pose[2] >= 0.5),
                "bone_key": 0,
                "offsets": [-95.0, 0.0, 12.0, 0.0, 0.0, 0.0],
                "fov": 90.0,
            }
        app._wave2_cut_attach = slots
        if hasattr(app, "project") and app.project is not None:
            setattr(app.project, "cut_attach", slots)
        if bridge is not None and hasattr(bridge, "configure_wave2_cut_attach"):
            bridge.configure_wave2_cut_attach(slots)
        publish()
        return

    if action == "scene_pose_library_v2":
        idx = int(round(val))
        objs = getattr(app.project, "objects", None) or ()
        if not (0 <= idx < len(objs)):
            raise ValueError("Choose a placed character for Pose Library v2.")
        actor = objs[idx]
        op = int(round(pose[0]))
        entry_id = int(round(pose[1]))
        mask_idx = max(0, min(len(pose_library.MASK_MODES) - 1, int(round(pose[2]))))
        mask = pose_library.MASK_MODES[mask_idx]
        if op == 1:
            current = dict(getattr(actor, "rig_pose", None) or {})
            hero_tag = str(getattr(actor, "name", "") or "")
            pose_library.save_pose(
                f"{hero_tag or 'Hero'} ({mask.title()})",
                current,
                hero_tag=hero_tag,
                layer_mask=mask,
                render_thumbnail=True,
            )
            if hasattr(app, "status_text"):
                app.status_text.set(f"Saved {mask} pose with 96x96 thumbnail.")
        else:
            entries = pose_library.list_poses()
            chosen = next((e for e in entries if int(e.get("id", -1)) == entry_id), None)
            if chosen is not None:
                current = dict(getattr(actor, "rig_pose", None) or {})
                merged = pose_library.apply_pose_with_mask(current, chosen.get("pose") or {}, mask=mask)
                actor.rig_pose = merged
                if hasattr(app, "_commit_shot_edit"):
                    app._commit_shot_edit(f"Apply {mask} pose")
        publish()
        return


def _dispatch_ragdoll_settle(app, event, publish):
    from . import ragdoll_settle
    vals = _scene_pose_values(event, 2)
    preset_idx = max(0, min(len(RAGDOLL_PRESETS) - 1, int(vals[0])))
    strength = max(0.0, min(1200.0, float(vals[1])))
    index = _scene_index(event)
    objects = list(getattr(app.project, "objects", None) or ())
    if not 0 <= index < len(objects):
        raise ValueError("Select a Stage hero actor first.")
    actor = objects[index]
    uid = int(getattr(actor, "uid", 0) or 0)
    pos = getattr(actor, "position", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
    angles = getattr(actor, "angles", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
    yaw_rad = math.radians(float(angles[1]) if len(angles) >= 2 else 0.0)
    fwd = (math.cos(yaw_rad), math.sin(yaw_rad))
    left = (-math.sin(yaw_rad), math.cos(yaw_rad))
    preset = RAGDOLL_PRESETS[preset_idx]
    if preset == "forward":
        impulse = (fwd[0] * strength, fwd[1] * strength, 40.0)
    elif preset == "back":
        impulse = (-fwd[0] * strength, -fwd[1] * strength, 40.0)
    elif preset == "left":
        impulse = (left[0] * strength, left[1] * strength, 40.0)
    elif preset == "right":
        impulse = (-left[0] * strength, -left[1] * strength, 40.0)
    else:
        impulse = (0.0, 0.0, 0.0)
    surface = ragdoll_settle.FlatFloorSurface(float(pos[2]))
    settle_actor_ragdoll(app, uid, impulse=impulse, surface=surface, publish=publish)


def remove_camera_rig(app, rig_id, *, publish=None):
    candidate = camera_rigs.remove_rig(app.project, rig_id)
    app._commit_project(candidate)
    app.status_text.set("Removed the saved camera rig (baked keyframes kept).")
    if callable(publish):
        publish()
    return candidate


_VIDEO_BOOL_ACTIONS = {
    "set_video_ae_camera": ("video_ae_camera", "After Effects camera export must be on or off.", False),
    "set_video_usd_camera": ("video_usd_camera", "USD camera export must be on or off.", False),
    "set_video_sfx_ref": ("video_sfx_ref", "Reference SFX export must be on or off.", True),
}


def _scene_anim_layer(app, event, publish):
    """Animation Layer stack CRUD & operations (Action 275 / Drop 7A).

    Wire layout:
      value   = character PlacedObject.uid (>= 1)
      pose[0] = op (ANIM_LAYER_OP_ADD=0 .. ANIM_LAYER_OP_DELETE_POSE_KEY=17)
      pose[1] = layer_id (0 = Base, >0 = target layer id)
      pose[2..6] = op-specific parameters
    """
    uid = _req_int(event.get("value"), "Choose a character first", 1, 0xFFFFFFFF)
    values = _scene_pose_values(event, 7)
    op = _req_int(values[0], "Animation layer operation is invalid", 0, ANIM_LAYER_OP_SET_POSE_KEY_BONE)
    layer_id = _req_int(values[1], "Animation layer id is invalid", 0, 0xFFFFFFFF)

    obj = next((o for o in picks.objects(app.project) if int(getattr(o, "uid", 0) or 0) == uid), None)
    if obj is None or not getattr(obj, "is_character", False):
        raise ValueError("Animation layers belong on a placed character")
    label = obj.name or "the character"

    timeline = copy.deepcopy(_anim_of(app))
    duration, loop = anim_timeline.settings(timeline)
    timeline.setdefault("duration_s", duration)
    timeline.setdefault("loop", loop)
    layers = copy.deepcopy(anim_layers.validate(timeline.get("layers") or []))

    def _find_layer(lid: int) -> dict:
        found = next((l for l in layers if int(l["uid"]) == uid and int(l["layer_id"]) == lid), None)
        if found is None:
            raise ValueError(f"Animation layer {lid} not found for {label}")
        return found

    def _normalize_order() -> None:
        char_ls = [l for l in layers if int(l["uid"]) == uid]
        char_ls.sort(key=lambda l: (int(l.get("order", 0)), int(l["layer_id"])))
        for idx, l in enumerate(char_ls):
            l["order"] = idx

    message = None
    merge_key = None

    if op == ANIM_LAYER_OP_ADD:
        mode_idx = _req_int(values[2], "Layer mode must be Override or Additive", 0, len(anim_layers.LAYER_MODES) - 1) if values[2] else 1
        mask_idx = _req_int(values[3], "Layer mask is invalid", 0, len(anim_layers.LAYER_MASKS) - 1) if values[3] else 0
        layers, new_id = anim_layers.add_layer(
            layers, uid,
            mode=anim_layers.LAYER_MODES[mode_idx],
            mask=anim_layers.LAYER_MASKS[mask_idx],
            select=True,
        )
        message = f"Added animation layer {new_id} on {label}."
    elif op == ANIM_LAYER_OP_DELETE:
        target = _find_layer(layer_id)
        was_active = bool(target.get("active"))
        layers = [l for l in layers if not (int(l["uid"]) == uid and int(l["layer_id"]) == layer_id)]
        _normalize_order()
        if was_active:
            for l in layers:
                if int(l["uid"]) == uid:
                    l.pop("active", None)
        message = f"Deleted layer '{target['name']}' on {label}."
    elif op == ANIM_LAYER_OP_SELECT:
        if layer_id == 0:
            for l in layers:
                if int(l["uid"]) == uid:
                    l.pop("active", None)
            message = f"Selected Base layer on {label}."
        else:
            target = _find_layer(layer_id)
            for l in layers:
                if int(l["uid"]) == uid:
                    l.pop("active", None)
            target["active"] = True
            message = f"Selected layer '{target['name']}' on {label}."
    elif op == ANIM_LAYER_OP_SET_MODE:
        target = _find_layer(layer_id)
        mode_idx = _req_int(values[2], "Layer mode must be Override or Additive", 0, len(anim_layers.LAYER_MODES) - 1)
        target["mode"] = anim_layers.LAYER_MODES[mode_idx]
        message = f"Layer '{target['name']}' mode: {target['mode'].capitalize()}."
    elif op == ANIM_LAYER_OP_SET_MASK:
        target = _find_layer(layer_id)
        mask_idx = _req_int(values[2], "Layer mask is invalid", 0, len(anim_layers.LAYER_MASKS) - 1)
        target["mask"] = anim_layers.LAYER_MASKS[mask_idx]
        message = f"Layer '{target['name']}' mask: {anim_layers.LAYER_MASK_LABELS[mask_idx]}."
    elif op == ANIM_LAYER_OP_SET_WEIGHT:
        target = _find_layer(layer_id)
        weight = max(0.0, min(1.0, float(values[2])))
        target["weight"] = round(weight, 4) + 0.0
        if values[6] == 1:
            merge_key = f"anim:layer:weight:{uid}:{layer_id}"
        message = f"Layer '{target['name']}' weight: {int(round(weight * 100))}%."
    elif op == ANIM_LAYER_OP_TOGGLE_MUTE:
        target = _find_layer(layer_id)
        if target.get("muted"):
            target.pop("muted", None)
        else:
            target["muted"] = True
        message = f"{'Muted' if target.get('muted') else 'Unmuted'} layer '{target['name']}'."
    elif op == ANIM_LAYER_OP_TOGGLE_SOLO:
        target = _find_layer(layer_id)
        if target.get("solo"):
            target.pop("solo", None)
        else:
            target["solo"] = True
        message = f"{'Soloed' if target.get('solo') else 'Unsoloed'} layer '{target['name']}'."
    elif op == ANIM_LAYER_OP_TOGGLE_LOCK:
        target = _find_layer(layer_id)
        if target.get("locked"):
            target.pop("locked", None)
        else:
            target["locked"] = True
        message = f"{'Locked' if target.get('locked') else 'Unlocked'} layer '{target['name']}'."
    elif op == ANIM_LAYER_OP_MOVE_ORDER:
        target = _find_layer(layer_id)
        delta = -1 if values[2] < 0 else (1 if values[2] > 0 else 0)
        if delta == 0:
            return
        char_ls = [l for l in layers if int(l["uid"]) == uid]
        char_ls.sort(key=lambda l: (int(l.get("order", 0)), int(l["layer_id"])))
        pos = next(i for i, l in enumerate(char_ls) if int(l["layer_id"]) == layer_id)
        new_pos = max(0, min(len(char_ls) - 1, pos + delta))
        if new_pos == pos:
            return
        char_ls[pos], char_ls[new_pos] = char_ls[new_pos], char_ls[pos]
        for idx, l in enumerate(char_ls):
            l["order"] = idx
        message = f"Reordered layer '{target['name']}' on {label}."
    elif op == ANIM_LAYER_OP_SET_WEIGHT_KEY:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        t = round(max(0.0, min(anim_timeline.DURATION_MAX, float(values[2]))), 4) + 0.0
        w = round(max(0.0, min(1.0, float(values[3]))), 4) + 0.0
        e_idx = _req_int(values[4], "Weight key easing is invalid", 0, len(anim_timeline.EASINGS) - 1) if values[4] else 1
        wkeys = list(target.get("weight_keys") or [])
        for i, wk in enumerate(wkeys):
            if abs(float(wk["time_s"]) - t) < anim_timeline.SAME_TIME:
                wkeys[i] = {"time_s": t, "weight": w, "easing": anim_timeline.EASINGS[e_idx]}
                break
        else:
            wkeys.append({"time_s": t, "weight": w, "easing": anim_timeline.EASINGS[e_idx]})
        wkeys.sort(key=lambda k: float(k["time_s"]))
        target["weight_keys"] = wkeys
        if t > timeline["duration_s"]:
            timeline["duration_s"] = min(anim_timeline.DURATION_MAX, float(math.ceil(t - 1e-4)))
        if values[6] == 1:
            merge_key = f"anim:layer:wkey:{uid}:{layer_id}"
        message = f"Keyed layer '{target['name']}' weight at {t:.2f} s."
    elif op == ANIM_LAYER_OP_DELETE_WEIGHT_KEY:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        t = float(values[2])
        wkeys = list(target.get("weight_keys") or [])
        if not wkeys:
            return
        best = min(range(len(wkeys)), key=lambda i: abs(float(wkeys[i]["time_s"]) - t))
        if abs(float(wkeys[best]["time_s"]) - t) > 0.05:
            return
        wkeys.pop(best)
        if wkeys:
            target["weight_keys"] = wkeys
        else:
            target.pop("weight_keys", None)
        message = f"Removed weight key on layer '{target['name']}'."
    elif op == ANIM_LAYER_OP_BAKE_DOWN:
        _find_layer(layer_id)
        layers, new_poses = anim_layers.bake_layer_down(layers, timeline.get("poses") or [], uid, layer_id)
        if new_poses:
            timeline["poses"] = new_poses
        else:
            timeline.pop("poses", None)
        message = f"Baked animation layer down on {label}."
    elif op == ANIM_LAYER_OP_MERGE_ALL:
        if not any(int(l["uid"]) == uid for l in layers):
            return
        layers, new_poses = anim_layers.merge_all_to_base(layers, timeline.get("poses") or [], uid)
        if new_poses:
            timeline["poses"] = new_poses
        else:
            timeline.pop("poses", None)
        message = f"Merged all animation layers to Base on {label}."
    elif op == ANIM_LAYER_OP_DUPLICATE:
        src = _find_layer(layer_id)
        char_ls = [l for l in layers if int(l["uid"]) == uid]
        if len(char_ls) >= anim_layers.MAX_LAYERS_PER_CHAR:
            raise ValueError(f"At most {anim_layers.MAX_LAYERS_PER_CHAR} layers per character")
        clone = copy.deepcopy(src)
        clone["layer_id"] = anim_layers.next_layer_id(layers)
        clone["name"] = f"{src['name']} Copy"[:anim_layers.NAME_BYTES - 1]
        clone["order"] = int(src.get("order", 0)) + 1
        clone.pop("locked", None)
        for l in layers:
            if int(l["uid"]) == uid:
                l.pop("active", None)
                if int(l.get("order", 0)) >= clone["order"]:
                    l["order"] = int(l.get("order", 0)) + 1
        clone["active"] = True
        layers.append(clone)
        _normalize_order()
        message = f"Duplicated layer '{src['name']}' on {label}."
    elif op == ANIM_LAYER_OP_RESET_KEYS:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        target.pop("pose_keys", None)
        target.pop("weight_keys", None)
        message = f"Cleared keys on layer '{target['name']}'."
    elif op == ANIM_LAYER_OP_KEY_POSE:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        t = round(max(0.0, min(anim_timeline.DURATION_MAX, float(values[2]))), 4) + 0.0
        e_idx = _req_int(values[3], "Pose key easing is invalid", 0, len(anim_timeline.EASINGS) - 1) if values[3] else 1
        cur_p = anim_layers.evaluate_layer_pose(target, t)
        if cur_p is None:
            cur_p = {} if target["mode"] == "additive" else anim_timeline.pose_layers(_shown_rig_pose(app, obj, t))
        _upsert_layer_pose_key(target, t, cur_p, easing=anim_timeline.EASINGS[e_idx])
        if t > timeline["duration_s"]:
            timeline["duration_s"] = min(anim_timeline.DURATION_MAX, float(math.ceil(t - 1e-4)))
        message = f"Keyed layer '{target['name']}' at {t:.2f} s."
    elif op == ANIM_LAYER_OP_DELETE_POSE_KEY:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        pkeys = list(target.get("pose_keys") or [])
        if not pkeys:
            return
        by_time = (values[3] == 1)
        removed = False
        if not by_time and values[2] == int(values[2]) and int(values[2]) >= 1:
            kid = int(values[2])
            for i, pk in enumerate(pkeys):
                if int(pk["key_id"]) == kid:
                    pkeys.pop(i)
                    removed = True
                    break
        if not removed:
            t = float(values[2])
            best = min(range(len(pkeys)), key=lambda i: abs(float(pkeys[i]["time_s"]) - t))
            if abs(float(pkeys[best]["time_s"]) - t) <= 0.05:
                pkeys.pop(best)
                removed = True
        if not removed:
            return
        if pkeys:
            target["pose_keys"] = pkeys
        else:
            target.pop("pose_keys", None)
        message = f"Removed pose key on layer '{target['name']}'."
    elif op == ANIM_LAYER_OP_RETIME_POSE_KEY:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        kid = _req_int(values[2], "Pose key id is invalid", 1, 0xFFFFFFFF)
        new_t = round(max(0.0, min(anim_timeline.DURATION_MAX, float(values[3]))), 4) + 0.0
        pkeys = list(target.get("pose_keys") or [])
        pos = next((i for i, pk in enumerate(pkeys) if int(pk["key_id"]) == kid), None)
        if pos is None:
            return
        if any(i != pos and abs(float(pk["time_s"]) - new_t) < anim_timeline.SAME_TIME
               for i, pk in enumerate(pkeys)):
            return
        updated_pk = dict(pkeys[pos])
        updated_pk["time_s"] = new_t
        pkeys[pos] = updated_pk
        pkeys.sort(key=lambda k: (float(k["time_s"]), int(k["key_id"])))
        target["pose_keys"] = pkeys
        if new_t > timeline["duration_s"]:
            timeline["duration_s"] = min(anim_timeline.DURATION_MAX, float(math.ceil(new_t - 1e-4)))
        if values[6] == 1:
            merge_key = f"anim:layer:retime:{uid}:{layer_id}:{kid}"
        message = f"Moved pose key on '{target['name']}' to {new_t:.2f} s."
    elif op == ANIM_LAYER_OP_SET_POSE_KEY_EASING:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        kid = _req_int(values[2], "Pose key id is invalid", 1, 0xFFFFFFFF)
        e_idx = _req_int(values[3], "Pose key easing is invalid", 0, len(anim_timeline.EASINGS) - 1)
        pkeys = list(target.get("pose_keys") or [])
        pos = next((i for i, pk in enumerate(pkeys) if int(pk["key_id"]) == kid), None)
        if pos is None:
            return
        updated_pk = dict(pkeys[pos])
        updated_pk["easing"] = anim_timeline.EASINGS[e_idx]
        pkeys[pos] = updated_pk
        target["pose_keys"] = pkeys
        message = f"{anim_timeline.EASING_LABELS[e_idx]} easing on '{target['name']}'."
    elif op == ANIM_LAYER_OP_SET_POSE_KEY_FACE:
        target = _find_layer(layer_id)
        if target.get("locked"):
            raise ValueError(f"Layer '{target['name']}' is locked.")
        kid = _req_int(values[2], "Pose key id is invalid", 1, 0xFFFFFFFF)
        det_idx = _req_int(values[3], "Face detail channel is invalid", 0, len(rig_pose.DETAIL_IDS) - 1)
        dname = rig_pose.DETAIL_IDS[det_idx]
        if dname not in anim_timeline.FACE_CURVE_DETAILS and dname not in anim_timeline.FACE_LR_CURVE_DETAILS:
            raise ValueError("Choose a face channel")
        val = float(values[4])
        if not math.isfinite(val):
            raise ValueError("Key value must be finite")
        retime = int(values[5]) == 1
        new_t = round(max(0.0, min(anim_timeline.DURATION_MAX, float(values[6]))), 4) + 0.0 if retime else 0.0
        pkeys = list(target.get("pose_keys") or [])
        pos = next((i for i, pk in enumerate(pkeys) if int(pk["key_id"]) == kid), None)
        if pos is None:
            return
        updated_pk = dict(pkeys[pos])
        grp = next(g for g, names in rig_pose.GROUP_DETAILS.items() if dname in names)
        lo, hi = rig_pose.DETAIL_RANGES[dname]
        cur_vals = rig_pose.detail_values(updated_pk.get("pose") or {}, grp)
        cur_vals[rig_pose.GROUP_DETAILS[grp].index(dname)] = int(round(max(lo, min(hi, val))))
        updated_pk["pose"] = anim_timeline.pose_layers(
            rig_pose.with_details(updated_pk.get("pose") or {}, grp, cur_vals)
        )
        if retime and not any(i != pos and abs(float(pk["time_s"]) - new_t) < anim_timeline.SAME_TIME
                              for i, pk in enumerate(pkeys)):
            updated_pk["time_s"] = new_t
            if new_t > timeline["duration_s"]:
                timeline["duration_s"] = min(anim_timeline.DURATION_MAX, float(math.ceil(new_t - 1e-4)))
        pkeys[pos] = updated_pk
        pkeys.sort(key=lambda k: (float(k["time_s"]), int(k["key_id"])))
        target["pose_keys"] = pkeys
        message = f"Edited face key on '{target['name']}'."
    elif op == ANIM_LAYER_OP_SET_POSE_KEY_BONE:
        bone_key = _scene_rig_key(values[3])
        lim = float(rig_pose.BONE_ANGLE_LIMIT)
        ang = tuple(round(max(-lim, min(lim, float(v))), 3) + 0.0 for v in values[4:7])
        if layer_id == 0:
            poses = list(timeline.get("poses") or [])
            idx = _req_int(values[2], "Pose key index is invalid", 0, max(0, len(poses) - 1))
            if idx >= len(poses) or int(poses[idx]["uid"]) != uid:
                return
            updated_pk = dict(poses[idx])
            updated_pk["pose"] = anim_timeline.pose_layers(
                rig_pose.with_bone(updated_pk.get("pose") or {}, bone_key, ang)
            )
            poses[idx] = updated_pk
            timeline["poses"] = poses
            message = f"Edited bone curve on {label}."
        else:
            target = _find_layer(layer_id)
            if target.get("locked"):
                raise ValueError(f"Layer '{target['name']}' is locked.")
            kid = _req_int(values[2], "Pose key id is invalid", 1, 0xFFFFFFFF)
            pkeys = list(target.get("pose_keys") or [])
            pos = next((i for i, pk in enumerate(pkeys) if int(pk["key_id"]) == kid), None)
            if pos is None:
                return
            updated_pk = dict(pkeys[pos])
            updated_pk["pose"] = anim_timeline.pose_layers(
                rig_pose.with_bone(updated_pk.get("pose") or {}, bone_key, ang)
            )
            pkeys[pos] = updated_pk
            target["pose_keys"] = pkeys
            message = f"Edited bone curve on '{target['name']}'."

    if layers:
        timeline["layers"] = anim_layers.validate(layers)
    else:
        timeline.pop("layers", None)
    _anim_set(app, anim_timeline.validate(timeline))
    _scene_changed(app, publish, message, merge_key=merge_key)


def _scene_curve_sculpt(app, event, publish):
    """Feathered S2FM Curve Sculpting & 6 SO(3) / Scalar Filters (Action 276 / Drop 7A).

    Applies one feathered ``[t0, t1, t2, t3]`` filter pass across Camera, Move,
    Bone (Base or Layer), or Face/FaceLR (Base or Layer) as ONE atomic
    ``ShotHistory`` Undo commit.
    """
    uid = _req_int(event.get("value"), "Curve sculpt target id is invalid", 0, 0xFFFFFFFF)
    values = _scene_pose_values(event, 7)
    packed_word = _req_int(values[0], "Curve sculpt header is invalid", 0, 0xFFFFFFFF)
    target_kind, filter_idx, falloff_idx, channel_idx, strength = curve_sculpt.unpack_curve_sculpt_word(packed_word)
    if target_kind >= 4 or filter_idx >= len(curve_sculpt.FILTER_KINDS) or falloff_idx >= len(curve_sculpt.FALLOFF_KINDS):
        raise ValueError("Curve sculpt filter or falloff is out of range")
    layer_id = _req_int(values[1], "Curve sculpt layer id is invalid", 0, 0xFFFFFFFF)
    bone_key_or_detail = _req_int(values[2], "Curve sculpt bone/detail id is invalid", 0, 0xFFFFFFFF)
    t0, t1, t2, t3 = (float(values[3]), float(values[4]), float(values[5]), float(values[6]))
    filter_name = curve_sculpt.FILTER_KINDS[filter_idx]
    falloff_name = curve_sculpt.FALLOFF_KINDS[falloff_idx]
    window = curve_sculpt.FeatherWindow(t0=t0, t1=t1, t2=t2, t3=t3, falloff=falloff_name)
    playhead = _anim_playhead(app)

    if target_kind == CURVE_SCULPT_TARGET_CAMERA:
        keys = list(getattr(app.project, "keyframes", None) or ())
        if len(keys) < 2:
            return
        candidate = copy.deepcopy(app.project)
        ckeys = list(candidate.keyframes)
        cam_scalar_attrs = ("x", "y", "z", "pitch", "yaw", "roll", "fov")
        if channel_idx in (7, 255):
            q_samples = [
                (float(k.time), anim_layers.euler_deg_to_quat(float(k.pitch), float(k.yaw), float(k.roll)))
                for k in ckeys
            ]
            filtered, kept = curve_sculpt.apply_quat_filter(
                q_samples, filter_name, window, strength, playhead_time=playhead,
            )
            if filter_name == "geodesic_rdp":
                if len(kept) >= 2:
                    ckeys = [ckeys[i] for i in kept]
            else:
                for i, (_t, q) in enumerate(filtered):
                    p, y, r = anim_layers.quat_to_euler_deg(q)
                    ckeys[i] = replace(ckeys[i], pitch=p, yaw=y, roll=r)
        elif 0 <= channel_idx < len(cam_scalar_attrs):
            attr = cam_scalar_attrs[channel_idx]
            s_samples = [(float(k.time), float(getattr(k, attr))) for k in ckeys]
            default_v = 90.0 if attr == "fov" else 0.0
            filtered, kept = curve_sculpt.apply_scalar_filter(
                s_samples, filter_name, window, strength,
                default_value=default_v, playhead_time=playhead,
            )
            if filter_name == "geodesic_rdp":
                if len(kept) >= 2:
                    ckeys = [ckeys[i] for i in kept]
            else:
                for i, (_t, val) in enumerate(filtered):
                    if attr == "fov":
                        val = max(10.0, min(170.0, val))
                    ckeys[i] = replace(ckeys[i], **{attr: round(val, 4) + 0.0})
        else:
            raise ValueError("Camera curve sculpt channel is out of range")
        candidate.keyframes = ckeys
        if candidate.cameras:
            for cam in candidate.cameras:
                if cam.id == candidate.active_camera_id:
                    cam.keyframes = list(ckeys)
                    break
        candidate.validate()
        app.project = candidate
        refresh = getattr(app, "_refresh_keys", None)
        if callable(refresh):
            refresh(None)
        _scene_changed(app, publish, f"Sculpted camera curve ({filter_name.replace('_', ' ')}).")
        return

    if uid == 0:
        raise ValueError("Choose a placed object for curve sculpting")
    timeline = copy.deepcopy(_anim_of(app))

    def _dense_insert_times(existing_ts: list[float], max_extra: int) -> list[float]:
        """Return new uniform sample times inside [t0, t3] so sculpting filters
        match the live dashed preview 1:1 even on sparse (2 to 5 key) tracks."""
        if filter_name == "geodesic_rdp" or max_extra <= 0 or not existing_ts:
            return []
        lo_t = max(0.0, float(t0))
        hi_t = min(float(anim_timeline.DURATION_MAX), float(t3))
        wspan = hi_t - lo_t
        if wspan < 0.05:
            return []
        in_win = sum(1 for ts in existing_ts if lo_t - 1e-4 <= ts <= hi_t + 1e-4)
        want = min(max_extra, max(8, int(round(wspan * 10.0))))
        if in_win >= want:
            return []
        n_steps = max(2, want)
        out_ts: list[float] = []
        for s_i in range(n_steps + 1):
            ts = round(lo_t + wspan * (s_i / n_steps), 4) + 0.0
            if any(abs(ts - ex) < 0.025 for ex in existing_ts):
                continue
            if any(abs(ts - prev) < 0.025 for prev in out_ts):
                continue
            out_ts.append(ts)
            if len(out_ts) >= max_extra:
                break
        return out_ts

    if target_kind == CURVE_SCULPT_TARGET_MOVE:
        all_moves = list(timeline.get("moves") or [])
        char_indices = [i for i, m in enumerate(all_moves) if int(m["uid"]) == uid]
        char_indices.sort(key=lambda i: float(all_moves[i]["time_s"]))
        if not char_indices:
            return
        mv_headroom = max(0, min(32, anim_timeline.MAX_MOVE_KEYS - len(all_moves) - 2))
        extra_ts = _dense_insert_times([float(all_moves[i]["time_s"]) for i in char_indices], mv_headroom)
        if extra_ts:
            template = all_moves[char_indices[0]]
            for ts in extra_ts:
                ev = anim_timeline.evaluate_move(timeline, uid, ts) or {}
                mk = {
                    "uid": uid, "time_s": ts, "easing": "smooth",
                    "position": list(ev.get("position", template["position"])),
                    "angles": list(ev.get("angles", template["angles"])),
                    "scale": float(ev.get("scale", template.get("scale", 1.0))),
                }
                for lf in ("intensity", "softness", "color", "radius", "inner_cone", "outer_cone"):
                    if lf in ev:
                        mk[lf] = list(ev[lf]) if isinstance(ev[lf], (list, tuple)) else ev[lf]
                all_moves.append(mk)
            all_moves.sort(key=lambda m: (float(m["time_s"]), int(m["uid"])))
            char_indices = [i for i, m in enumerate(all_moves) if int(m["uid"]) == uid]
            char_indices.sort(key=lambda i: float(all_moves[i]["time_s"]))
            if max(extra_ts) > float(timeline.get("duration_s", 0.0)):
                timeline["duration_s"] = min(anim_timeline.DURATION_MAX, float(math.ceil(max(extra_ts) - 1e-4)))
        if channel_idx in (7, 255):
            q_samples = [
                (float(all_moves[i]["time_s"]), anim_layers.euler_deg_to_quat(*all_moves[i]["angles"]))
                for i in char_indices
            ]
            filtered, kept = curve_sculpt.apply_quat_filter(
                q_samples, filter_name, window, strength, playhead_time=playhead,
            )
            if filter_name == "geodesic_rdp":
                drop = {char_indices[j] for j in range(len(char_indices)) if j not in set(kept)}
                all_moves = [m for idx, m in enumerate(all_moves) if idx not in drop]
            else:
                for j, (_t, q) in enumerate(filtered):
                    p, y, r = anim_layers.quat_to_euler_deg(q)
                    all_moves[char_indices[j]]["angles"] = [p, y, r]
        elif 0 <= channel_idx <= 6:
            def _read_mv(m: dict) -> float:
                if channel_idx < 3:
                    return float(m["position"][channel_idx])
                if channel_idx < 6:
                    return float(m["angles"][channel_idx - 3])
                return float(m.get("scale", 1.0))

            s_samples = [(float(all_moves[i]["time_s"]), _read_mv(all_moves[i])) for i in char_indices]
            default_v = 1.0 if channel_idx == 6 else 0.0
            filtered, kept = curve_sculpt.apply_scalar_filter(
                s_samples, filter_name, window, strength,
                default_value=default_v, playhead_time=playhead,
            )
            if filter_name == "geodesic_rdp":
                drop = {char_indices[j] for j in range(len(char_indices)) if j not in set(kept)}
                all_moves = [m for idx, m in enumerate(all_moves) if idx not in drop]
            else:
                for j, (_t, val) in enumerate(filtered):
                    mk = all_moves[char_indices[j]]
                    if channel_idx < 3:
                        mk["position"][channel_idx] = round(max(-anim_timeline.POSITION_LIMIT, min(anim_timeline.POSITION_LIMIT, val)), 4) + 0.0
                    elif channel_idx < 6:
                        mk["angles"][channel_idx - 3] = round(max(-anim_timeline.ANGLE_LIMIT, min(anim_timeline.ANGLE_LIMIT, val)), 4) + 0.0
                    else:
                        lo, hi = anim_timeline.SCALE_RANGE
                        mk["scale"] = round(max(lo, min(hi, val)), 4) + 0.0
        else:
            raise ValueError("Move curve sculpt channel is out of range")
        timeline["moves"] = all_moves
        _anim_set(app, anim_timeline.validate(timeline))
        _scene_changed(app, publish, f"Sculpted move curve ({filter_name.replace('_', ' ')}).")
        return

    # Bone or Face target: operates on Base timeline["poses"] (layer_id == 0)
    # or on a specific Animation Layer's pose_keys (layer_id > 0).
    target_layer = None
    if layer_id > 0:
        layers = list(timeline.get("layers") or [])
        target_layer = next(
            (l for l in layers if int(l["uid"]) == uid and int(l["layer_id"]) == layer_id),
            None,
        )
        if target_layer is None:
            raise ValueError(f"Animation layer {layer_id} not found")
        if target_layer.get("locked"):
            raise ValueError(f"Layer '{target_layer['name']}' is locked.")
        key_list = list(target_layer.get("pose_keys") or [])
        key_indices = sorted(range(len(key_list)), key=lambda i: float(key_list[i]["time_s"]))
    else:
        key_list = list(timeline.get("poses") or [])
        key_indices = [i for i, k in enumerate(key_list) if int(k["uid"]) == uid]
        key_indices.sort(key=lambda i: float(key_list[i]["time_s"]))

    if not key_indices:
        return

    # Auto-sample sparse pose spans inside [t0, t3] so Sculpt Apply matches the
    # live dashed preview 1:1 while leaving all keys outside [t0, t3] untouched.
    if target_layer is not None:
        total_layer_keys = sum(len(l.get("pose_keys") or ()) for l in (timeline.get("layers") or ()))
        pose_headroom = max(0, min(32, anim_layers.MAX_POSE_KEYS - total_layer_keys - 2))
    else:
        pose_headroom = max(0, min(32, anim_timeline.MAX_POSE_KEYS - len(key_list) - 2))
    extra_pose_ts = _dense_insert_times([float(key_list[i]["time_s"]) for i in key_indices], pose_headroom)
    if extra_pose_ts:
        for ts in extra_pose_ts:
            if target_layer is not None:
                ev_pose = anim_layers.evaluate_layer_pose(target_layer, ts) or {}
                key_list.append({
                    "key_id": anim_layers.next_key_id({"pose_keys": key_list}),
                    "time_s": ts,
                    "easing": "smooth",
                    "pose": anim_timeline.pose_layers(ev_pose),
                })
            else:
                ev_pose = anim_timeline.evaluate_pose(timeline, uid, ts) or {}
                key_list.append({
                    "uid": uid,
                    "time_s": ts,
                    "easing": "smooth",
                    "pose": anim_timeline.pose_layers(ev_pose),
                })
        if target_layer is not None:
            key_list.sort(key=lambda k: (float(k["time_s"]), int(k["key_id"])))
            key_indices = list(range(len(key_list)))
        else:
            key_list.sort(key=lambda k: (float(k["time_s"]), int(k["uid"])))
            key_indices = [i for i, k in enumerate(key_list) if int(k["uid"]) == uid]
            key_indices.sort(key=lambda i: float(key_list[i]["time_s"]))
        if max(extra_pose_ts) > float(timeline.get("duration_s", 0.0)):
            timeline["duration_s"] = min(anim_timeline.DURATION_MAX, float(math.ceil(max(extra_pose_ts) - 1e-4)))

    if target_kind == CURVE_SCULPT_TARGET_BONE:
        if bone_key_or_detail == 0:
            raise ValueError("Choose a bone for SO(3) curve sculpting")
        bhex = rig_pose.key_text(bone_key_or_detail)
        q_samples = []
        for i in key_indices:
            ang = (key_list[i].get("pose") or {}).get("bones", {}).get(bhex, (0.0, 0.0, 0.0))
            q_samples.append((float(key_list[i]["time_s"]), anim_layers.euler_deg_to_quat(float(ang[0]), float(ang[1]), float(ang[2]))))
        filtered, kept = curve_sculpt.apply_quat_filter(
            q_samples, filter_name, window, strength, playhead_time=playhead,
        )
        if filter_name == "geodesic_rdp":
            kept_set = set(kept)
            drop_indices: set[int] = set()
            for j, ki in enumerate(key_indices):
                if j in kept_set:
                    continue
                pose_clean = rig_pose.without_bone(key_list[ki].get("pose") or {}, bone_key_or_detail)
                if not pose_clean and not key_list[ki].get("cloth"):
                    drop_indices.add(ki)
                else:
                    key_list[ki]["pose"] = pose_clean
            key_list = [k for idx, k in enumerate(key_list) if idx not in drop_indices]
        else:
            for j, (_t, q) in enumerate(filtered):
                p, y, r = anim_layers.quat_to_euler_deg(q)
                ki = key_indices[j]
                key_list[ki]["pose"] = anim_timeline.pose_layers(
                    rig_pose.with_bone(key_list[ki].get("pose") or {}, bone_key_or_detail, (p, y, r))
                )
    else:
        # CURVE_SCULPT_TARGET_FACE (Face / FaceExpr / FaceLR / Details)
        detail_idx = bone_key_or_detail if bone_key_or_detail < len(rig_pose.DETAILS) else channel_idx
        if not 0 <= detail_idx < len(rig_pose.DETAILS):
            raise ValueError("Face curve sculpt channel is out of range")
        dname, group_name, lo, hi = rig_pose.DETAILS[detail_idx]
        s_samples = [
            (float(key_list[i]["time_s"]), float(((key_list[i].get("pose") or {}).get(group_name) or {}).get(dname, 0)))
            for i in key_indices
        ]
        filtered, kept = curve_sculpt.apply_scalar_filter(
            s_samples, filter_name, window, strength,
            default_value=0.0, playhead_time=playhead,
        )
        if filter_name == "geodesic_rdp":
            kept_set = set(kept)
            drop_indices = set()
            for j, ki in enumerate(key_indices):
                if j in kept_set:
                    continue
                pose_copy = copy.deepcopy(key_list[ki].get("pose") or {})
                grp = dict(pose_copy.get(group_name) or {})
                grp.pop(dname, None)
                if grp:
                    pose_copy[group_name] = grp
                else:
                    pose_copy.pop(group_name, None)
                pose_clean = anim_timeline.pose_layers(pose_copy)
                if not pose_clean and not key_list[ki].get("cloth"):
                    drop_indices.add(ki)
                else:
                    key_list[ki]["pose"] = pose_clean
            key_list = [k for idx, k in enumerate(key_list) if idx not in drop_indices]
        else:
            for j, (_t, val) in enumerate(filtered):
                ki = key_indices[j]
                ival = int(round(max(lo, min(hi, val))))
                pose_copy = copy.deepcopy(key_list[ki].get("pose") or {})
                grp = dict(pose_copy.get(group_name) or {})
                if ival != 0:
                    grp[dname] = ival
                else:
                    grp.pop(dname, None)
                if grp:
                    pose_copy[group_name] = grp
                else:
                    pose_copy.pop(group_name, None)
                key_list[ki]["pose"] = anim_timeline.pose_layers(pose_copy)

    if target_layer is not None:
        if key_list:
            target_layer["pose_keys"] = key_list
        else:
            target_layer.pop("pose_keys", None)
        timeline["layers"] = anim_layers.validate(timeline["layers"])
    else:
        if key_list:
            timeline["poses"] = key_list
        else:
            timeline.pop("poses", None)
    _anim_set(app, anim_timeline.validate(timeline))
    _scene_changed(app, publish, f"Sculpted curve ({filter_name.replace('_', ' ')}).")


_SIMPLE_EVENT_HANDLERS = {
    "object_place": _object_place,
    "object_select": _object_select,
    "object_delete": _object_delete,
    "object_transform": _object_transform,
    "scene_sandbox_active": _scene_sandbox_active,
    "scene_sandbox_place_prop": _scene_place_prop,
    "scene_sandbox_place_light": _scene_place_light,
    "scene_sandbox_place_mesh": _scene_place_mesh,
    "scene_sandbox_set_mesh_look": _scene_set_mesh_look,
    "scene_sandbox_select": _scene_select,
    "scene_sandbox_delete": _scene_delete,
    "scene_sandbox_transform": _scene_transform,
    "scene_sandbox_set_light_type": _scene_set_light_type,
    "scene_sandbox_light_mount": _scene_sandbox_light_mount,
    "scene_sandbox_set_color": _scene_set_color,
    "scene_sandbox_set_intensity": _scene_set_intensity,
    "scene_sandbox_set_radius": _scene_set_radius,
    "scene_sandbox_set_softness": _scene_set_softness,
    "scene_sandbox_add_three_point_rig": _scene_add_three_point_rig,
    "scene_sandbox_rig_mirror": _scene_rig_mirror,
    "scene_sandbox_rig_pose_lib": _scene_rig_pose_lib,
    "set_framing_guide": _set_framing_guide,
    "set_camera_look_at": _set_camera_look_at,
    "set_camera_focus_target": _set_camera_focus_target,
    "set_camera_shake": _set_camera_shake,
    "scene_sandbox_set_cone": _scene_set_cone,
    "scene_sandbox_set_flags": _scene_set_flags,
    "scene_sandbox_set_model": _scene_set_model,
    "scene_sandbox_request_thumbnail": _scene_request_thumbnail,
    "scene_sandbox_prewarm": _scene_prewarm,
    "scene_sandbox_duplicate": _scene_duplicate,
    "scene_sandbox_clear_all": _scene_clear_all,
    "scene_sandbox_toggle_favorite": _scene_toggle_favorite,
    "scene_sandbox_focus_camera": _scene_focus_camera,
    "scene_sandbox_aim_from_camera": _scene_aim_from_camera,
    "scene_sandbox_rig_control": _scene_rig_control,
    "scene_sandbox_rig_bone": _scene_rig_bone,
    "scene_sandbox_rig_reset": _scene_rig_reset,
    "scene_sandbox_rig_preset": _scene_rig_preset,
    "scene_sandbox_rig_clip": _scene_rig_clip,
    "scene_sandbox_rig_freeze": _scene_rig_freeze,
    "scene_sandbox_rig_cloth": _scene_rig_cloth,
    "scene_sandbox_rig_detail": _scene_rig_detail,
    "scene_sandbox_rig_ik": _scene_rig_ik,
    "scene_sandbox_rig_face_pins": _scene_rig_face_pins,
    "scene_sandbox_rig_ik_space": _scene_rig_ik_space,
    "scene_sandbox_rig_mesh_groups": _scene_rig_mesh_groups,
    "scene_sandbox_rig_prop": _scene_rig_prop,
    "scene_anim_timeline": _scene_anim_timeline,
    "scene_anim_clip": _scene_anim_clip,
    "scene_anim_fx_add": _scene_anim_fx_add,
    "scene_anim_fx_edit": _scene_anim_fx_edit,
    "scene_anim_fx_favorite": _scene_anim_fx_favorite,
    "scene_sandbox_attach": _scene_attach,
    "scene_sandbox_rename": _scene_rename,
    "scene_anim_camera": _scene_anim_camera,
    "pip_camera_edit": _pip_camera_edit,
    "scene_anim_cut": _scene_anim_cut,
    "scene_anim_speed": _scene_anim_speed,
    "scene_anim_clipboard": _scene_anim_clipboard,
    "scene_anim_audio": _scene_anim_audio,
    "scene_open_face_capture": _scene_open_face_capture,
    "scene_anim_layer": _scene_anim_layer,
    "scene_curve_sculpt": _scene_curve_sculpt,
}


def _ensure_render_queue_engine(app):
    engine = getattr(app, "render_queue_engine", None)
    if engine is None:
        from .render_queue import RenderQueueEngine, default_desktop_queue_dir
        qdir = default_desktop_queue_dir()
        engine = RenderQueueEngine([], state_path=qdir / "desktop_queue.state.json")
        app.render_queue_engine = engine
    return engine


def _dispatch_render_queue_action(app, action: str, event: dict, bridge, publish) -> None:
    from pathlib import Path
    import secrets
    from .render_queue import QueueItemSpec, default_desktop_queue_dir
    from .video_export import safe_stem

    engine = _ensure_render_queue_engine(app)
    val = float(event.get("value", 0.0) or 0.0)
    pose = event.get("pose") or ()

    if action == "render_queue_add_current":
        if callable(getattr(app, "_queue_add_current_shot", None)):
            app._queue_add_current_shot()
        else:
            qdir = default_desktop_queue_dir()
            shots_dir = qdir / "desktop_queue.shots"
            shots_dir.mkdir(parents=True, exist_ok=True)
            item_id = f"shot-{len(engine.order) + 1:03d}-{secrets.token_hex(2)}"
            shot_file = shots_dir / f"{item_id}.dolly.json"
            proj = getattr(app, "project", None)
            if proj is not None and callable(getattr(proj, "save", None)):
                proj.save(shot_file)
            name = (getattr(proj, "name", "") or "Untitled shot") if proj is not None else "Untitled shot"
            out_raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
            out_dir = Path(out_raw).parent if out_raw else qdir
            out_path = out_dir / f"{safe_stem(name)}_{item_id}.mp4"
            fps = int(app.video_fps.get()) if hasattr(app, "video_fps") else 60
            mode = "stage" if getattr(getattr(app, "controller", None), "_stage_map", None) else "replay"
            overrides = {
                "write_timing_sidecar": bool(
                    getattr(app, "video_timing_sidecar", None) and app.video_timing_sidecar.get()
                ),
                "save_project_copy": bool(
                    getattr(app, "video_save_project", None) and app.video_save_project.get()
                ),
            }
            spec = QueueItemSpec(
                item_id=item_id,
                shot_path=shot_file,
                output_path=out_path,
                shot_name=name,
                kind="shot",
                mode=mode,
                fps=fps,
                overrides=overrides,
            )
            engine.add_item(spec)
        app.status_text.set(f"Added shot to render queue ({len(engine.order)} total).")
    elif action == "render_queue_pause_resume":
        op = int(round(val))
        if op == 2 or (op == 0 and engine.status == "running"):
            engine.request_pause()
            app.status_text.set("Render queue pausing after active shot.")
        else:
            if engine.status in ("paused", "paused_after_crash", "cancelled", "faulted"):
                engine.resume()
            if callable(getattr(app, "_queue_start_runner", None)):
                app._queue_start_runner()
            app.status_text.set("Render queue ready / running.")
    elif action == "render_queue_skip_job":
        item_hash = int(round(float(pose[0]))) if pose else 0
        target_id = engine.item_id_for_hash(item_hash) if item_hash else engine.active_item_id()
        if target_id is None:
            target_id = engine.next_runnable_item_id()
        if target_id is not None:
            if target_id == engine.active_item_id() and callable(getattr(app, "_queue_skip_active", None)):
                app._queue_skip_active(target_id)
            else:
                engine.skip_item(target_id)
            app.status_text.set(f"Skipped queue item {target_id}.")
    elif action == "render_queue_retry_job":
        item_hash = int(round(float(pose[0]))) if pose else 0
        target_id = engine.item_id_for_hash(item_hash) if item_hash else None
        if target_id is not None:
            engine.retry_item(target_id)
            app.status_text.set(f"Queued {target_id} for retry.")
        else:
            count = engine.retry_all_failed()
            app.status_text.set(f"Re-queued {count} failed/interrupted item(s).")
    elif action == "render_queue_cancel_all":
        if callable(getattr(app, "_queue_cancel_all", None)):
            app._queue_cancel_all()
        else:
            engine.cancel_all()
        app.status_text.set("Render queue cancelled.")

    if callable(getattr(app, "_refresh_render_queue_ui", None)):
        app._refresh_render_queue_ui()
    from . import editor_publication
    editor_publication.publish_render_queue(app, bridge=bridge, force=True)
    publish()


def _dispatch_film_strip_action(app, event, bridge, publish):
    """Dispatch Drop 5 (C4-5/C4-6) Multi-Shot .dlyfilm Strip & 4-Way Hot Switcher actions."""
    from . import editor_publication, film as film_mod, film_export, film_wire as fwire
    from .render_queue import RenderQueueEngine, default_desktop_queue_dir
    from .video_export import safe_stem
    from pathlib import Path
    import secrets

    op = int(round(float(event.get("value", 0.0) or 0.0)))
    pose = event.get("pose") or ()
    shot_hash = int(round(float(pose[0]))) & 0xFFFFFFFF if len(pose) > 0 else 0

    film_obj = getattr(app, "active_film", None)
    if film_obj is None:
        film_obj = film_mod.Film(name="Untitled Film")
        app.active_film = film_obj
        app.active_film_path = None

    def _find_shot_by_hash(target_hash: int):
        for sh in film_obj.shots:
            if fwire.shot_hash32(sh.shot_id) == target_hash:
                return sh
        return None

    def _sync_film():
        base_dir = Path(app.active_film_path).parent if getattr(app, "active_film_path", None) else None
        staged_custom = getattr(getattr(app.controller, "_session", None), "custom_map", None) or {}
        staged_map = staged_custom.get("map_name") if isinstance(staged_custom, dict) else None
        try:
            app._film_preflight_report = film_mod.preflight_film(
                film_obj, base_dir=base_dir, staged_custom_map=staged_map
            )
        except Exception:
            app._film_preflight_report = None
        panel = getattr(app, "film_strip_panel", None)
        if panel is not None and hasattr(panel, "set_film"):
            try:
                panel.set_film(
                    film_obj,
                    film_path=getattr(app, "active_film_path", None),
                    active_shot_id=getattr(app, "_active_film_shot_id", None),
                    dirty=bool(getattr(app, "_film_dirty", False)),
                    emit=False,
                )
            except Exception:
                pass
        editor_publication.publish_film_strip(app, bridge=bridge, force=True)
        publish()

    if op == 0:  # add_current
        proj = getattr(app, "project", None)
        if proj is None:
            app.status_text.set("No active shot to add to film sequence.")
            _sync_film()
            return
        shot_path = getattr(app, "file_path", None)
        if shot_path is None or not Path(shot_path).is_file():
            fdir = default_desktop_queue_dir() / "film_shots"
            fdir.mkdir(parents=True, exist_ok=True)
            stem = safe_stem(getattr(proj, "name", "") or "shot")
            shot_path = fdir / f"{stem}_{secrets.token_hex(3)}.dolly.json"
            proj.save(shot_path)
        ctrl = getattr(app, "controller", None)
        stage_map = getattr(ctrl, "_stage_map", None) if ctrl is not None else None
        demo_path = str(getattr(ctrl, "_demo", "") or "") if (ctrl is not None and not stage_map) else ""
        try:
            shot = film_mod.film_shot_from_project(
                proj,
                shot_path,
                demo_path=demo_path or None,
                stage_map=stage_map,
            )
            added_shot = film_mod.add_shot(film_obj, shot)
            app.active_film = film_obj
            app._active_film_shot_id = added_shot.shot_id
            app._film_dirty = True
            app._film_status_line = f"Added {added_shot.label}"
            app.status_text.set(f"Added '{added_shot.label}' to film ({len(film_obj.shots)} shots).")
        except ValueError as exc:
            app._film_status_line = "Add shot failed"
            app.status_text.set(f"Could not add shot to film: {exc}")
        _sync_film()
        return

    if op == 1:  # jump_shot (4-way hot switch!)
        target = _find_shot_by_hash(shot_hash)
        if target is None:
            app.status_text.set("Film shot not found.")
            _sync_film()
            return
        app._film_switching = True
        app._film_status_line = f"Switching to {target.label}..."
        app.status_text.set(f"Hot-switching to {target.mode.title()} shot '{target.label}'...")
        editor_publication.publish_film_strip(app, bridge=bridge, force=True)
        publish()

        def _run_jump():
            try:
                from .path import Project
                base_dir = Path(app.active_film_path).parent if getattr(app, "active_film_path", None) else None
                shot_p = film_mod.resolve_film_asset_path(target.shot_path, base_dir=base_dir, field_name="shot_path")
                demo_p = (
                    film_mod.resolve_film_asset_path(target.demo_path, base_dir=base_dir, field_name="demo_path")
                    if target.demo_path
                    else None
                )
                app.controller.switch_session_for_shot(
                    target.mode,
                    demo_path=demo_p,
                    stage_map=target.stage_map or "dl_midtown",
                )
                loaded = Project.load(shot_p)
                return ("ok", loaded, shot_p, target)
            except Exception as exc:  # noqa: BLE001
                return ("err", str(exc), None, target)

        def _finish_jump(outcome=None):
            app._film_switching = False
            if isinstance(outcome, tuple) and outcome and outcome[0] == "ok":
                proj_obj, shot_p, tgt = outcome[1], outcome[2], outcome[3]
                if callable(getattr(app, "_adopt_loaded_project", None)):
                    app._adopt_loaded_project(proj_obj, shot_p)
                else:
                    app.project = proj_obj
                    app.file_path = shot_p
                app._active_film_shot_id = tgt.shot_id
                app._film_status_line = f"Active: {tgt.label}"
                app.status_text.set(f"Switched to '{tgt.label}'.")
            else:
                err = outcome[1] if isinstance(outcome, tuple) and len(outcome) > 1 else "Switch failed."
                app._film_status_line = "Switch failed"
                app.status_text.set(f"Film hot-switch failed: {err}")
            _sync_film()

        _native_operation(app, f"Switching to {target.label}", _run_jump, bridge, complete=_finish_jump)
        return

    if op == 2:  # move_shot
        target = _find_shot_by_hash(shot_hash)
        delta = int(round(float(pose[1]))) if len(pose) > 1 else 0
        if target is not None and delta:
            if film_mod.move_shot(film_obj, target.shot_id, delta):
                app._film_dirty = True
                app.status_text.set(f"Moved '{target.label}'.")
        _sync_film()
        return

    if op == 3:  # cycle_transition
        target = _find_shot_by_hash(shot_hash)
        tr_code = int(round(float(pose[1]))) if len(pose) > 1 else 0
        tr_dur = float(pose[2]) if len(pose) > 2 else 0.4
        if target is not None and 0 <= tr_code < len(film_mod.VALID_TRANSITIONS):
            tr_name = film_mod.VALID_TRANSITIONS[tr_code]
            try:
                shot_idx = next(i for i, sh in enumerate(film_obj.shots) if sh.shot_id == target.shot_id)
                prev_sh = film_obj.shots[shot_idx - 1] if shot_idx > 0 else None
                clamped_dur = (
                    0.0
                    if tr_name == "cut" or prev_sh is None
                    else film_mod.clamp_transition_duration_s(prev_sh, target, tr_dur)
                )
                if tr_name != "cut" and clamped_dur <= 0.0:
                    tr_name = "cut"
                film_mod.update_shot(
                    film_obj,
                    target.shot_id,
                    transition_in=tr_name,
                    transition_duration_s=clamped_dur,
                )
                app._film_dirty = True
                app.status_text.set(f"Set transition before '{target.label}' to {tr_name}.")
            except (StopIteration, ValueError) as exc:
                app.status_text.set(f"Could not set transition: {exc}")
        _sync_film()
        return

    if op == 4:  # remove_shot
        target = _find_shot_by_hash(shot_hash)
        if target is not None:
            if film_mod.remove_shot(film_obj, target.shot_id):
                app._film_dirty = True
                app.status_text.set(f"Removed '{target.label}' from film.")
        _sync_film()
        return

    if op == 5:  # queue_stitch
        out_raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
        out_dir = Path(out_raw).parent if out_raw else default_desktop_queue_dir()
        out_path = out_dir / f"{safe_stem(film_obj.name or 'film')}_stitched.mp4"
        engine = getattr(app, "render_queue_engine", None)
        if engine is None:
            qdir = default_desktop_queue_dir()
            engine = RenderQueueEngine([], state_path=qdir / "desktop_queue.state.json")
            app.render_queue_engine = engine
        staged_custom = getattr(getattr(app.controller, "_session", None), "custom_map", None) or {}
        staged_map = staged_custom.get("map_name") if isinstance(staged_custom, dict) else None
        base_dir = Path(app.active_film_path).parent if getattr(app, "active_film_path", None) else None
        try:
            added = engine.enqueue_film(
                film_obj,
                output_path=out_path,
                film_path=getattr(app, "active_film_path", None),
                base_dir=base_dir,
                staged_custom_map=staged_map,
            )
            if callable(getattr(app, "_refresh_render_queue_ui", None)):
                app._refresh_render_queue_ui()
            editor_publication.publish_render_queue(app, bridge=bridge, force=True)
            app._film_status_line = f"Queued {len(added)} jobs"
            app.status_text.set(f"Queued {len(added) - 1} shot(s) + stitch -> {out_path.name}.")
        except Exception as exc:  # noqa: BLE001
            app.status_text.set(f"Queue film failed: {exc}")
        _sync_film()
        return

    if op == 6:  # export_nle (.otio / .edl)
        out_raw = app.video_path.get().strip() if hasattr(app, "video_path") else ""
        out_dir = Path(out_raw).parent if out_raw else default_desktop_queue_dir()
        out_dir.mkdir(parents=True, exist_ok=True)
        stem = safe_stem(film_obj.name or "film")
        clips_dir = out_dir / f"{stem}_stitched_clips"
        clips = [
            clips_dir / f"{idx:03d}_{safe_stem(sh.shot_id)}.mp4"
            for idx, sh in enumerate(film_obj.enabled_shots(), 1)
        ]
        try:
            otio_p = film_export.export_otio(film_obj, clips, out_dir / f"{stem}.otio")
            edl_p = film_export.export_edl(film_obj, clips, out_dir / f"{stem}.edl")
            app._film_status_line = f"Exported {otio_p.name} & {edl_p.name}"
            app.status_text.set(f"Exported NLE timelines: {otio_p.name} and {edl_p.name}.")
        except Exception as exc:  # noqa: BLE001
            app.status_text.set(f"NLE export failed: {exc}")
        _sync_film()
        return

    if op == 7:  # toggle_enabled
        target = _find_shot_by_hash(shot_hash)
        if target is not None:
            try:
                film_mod.update_shot(film_obj, target.shot_id, enabled=not target.enabled)
                app._film_dirty = True
            except ValueError as exc:
                app.status_text.set(f"Could not toggle shot: {exc}")
        _sync_film()
        return


def _dispatch_optical_still_action(app, event: dict, bridge, publish) -> None:
    """Action 269: configure True-Lens optical still samples, 4K-16K tiled still, & 4x SSAA."""
    from . import optical_still_wire as owire
    op = int(round(float(event.get("value", 0.0) or 0.0)))
    pose = event.get("pose") or ()
    p0 = float(pose[0]) if len(pose) > 0 else 0.0
    cfg = getattr(app, "_optical_still_prefs", None)
    if not isinstance(cfg, dict):
        cfg = {"still_samples": 1, "tiled_preset": 0, "ssaa": 1, "video_ssaa_4x": False, "video_joint_dof": False}
        app._optical_still_prefs = cfg
    if op == 0:  # still optical samples: 1, 16, 32, 64
        n = int(round(p0))
        cfg["still_samples"] = n if n in (1, 16, 32, 64) else 1
        app.status_text.set(f"Optical still samples set to {cfg['still_samples']}x.")
    elif op == 1:  # tiled still preset: 0=window, 1=4K, 2=8K, 3=16K
        cfg["tiled_preset"] = max(0, min(3, int(round(p0))))
        labels = ("Window", "4K tiled", "8K tiled", "16K tiled")
        app.status_text.set(f"Still resolution preset: {labels[cfg['tiled_preset']]}.")
    elif op == 2:  # tiled SSAA: 1, 2, 4
        s = int(round(p0))
        cfg["ssaa"] = s if s in (1, 2, 4) else 1
        app.status_text.set(f"Still SSAA set to {cfg['ssaa']}x.")
    elif op == 3:  # video 4x Halton SSAA toggle
        cfg["video_ssaa_4x"] = bool(int(round(p0)))
        app.status_text.set(f"Video 4x Halton SSAA {'on' if cfg['video_ssaa_4x'] else 'off'}.")
    elif op == 4:  # video joint 3D Sobol Optical DOF x shutter toggle
        cfg["video_joint_dof"] = bool(int(round(p0)))
        app.status_text.set(f"Joint Optical DOF x Shutter {'on' if cfg['video_joint_dof'] else 'off'}.")
    elif op == 5:  # clear active DLYOPT01 override immediately
        if bridge is not None and callable(getattr(bridge, "clear_optical_still", None)):
            bridge.clear_optical_still()
        app.status_text.set("Optical still projection override cleared.")
    publish()


# ---------------------------------------------------------------------------
# Stage Clip Events evaluation (CNmBodyGroupEvent / CNmClothEvent)
# ---------------------------------------------------------------------------


def _cached_clip_events(app, archive, clip_path: str):
    if archive is None or not clip_path:
        return None
    cache = getattr(app, "_clip_events_cache", None)
    if not isinstance(cache, dict):
        cache = {}
        app._clip_events_cache = cache
    key = (id(archive), str(clip_path))
    if key in cache:
        return cache[key]
    events = vpk_clip_events.read_clip_events(archive, clip_path)
    if len(cache) >= 256:
        cache.clear()
    cache[key] = events
    return events


def evaluate_stage_clip_events(
    app,
    uid: int,
    time_s: float | None = None,
    *,
    archive=None,
) -> vpk_clip_events.ActiveClipEventState:
    """Evaluate active clip bodygroup and cloth events for Stage hero ``uid`` at ``time_s``."""
    proj = getattr(app, "project", None)
    if proj is None or not uid:
        return vpk_clip_events.ActiveClipEventState(0.0, {}, {})
    t = _anim_playhead(app) if time_s is None else float(time_s)
    if not math.isfinite(t):
        t = 0.0

    timeline = getattr(proj, "anim_timeline", None) or {}
    strips = timeline.get("clips", ()) if isinstance(timeline, dict) else ()
    active_strip = None
    for strip in strips:
        if not isinstance(strip, dict) or int(strip.get("uid", 0) or 0) != int(uid):
            continue
        s0 = float(strip.get("start_s", 0.0) or 0.0)
        s1 = s0 + float(strip.get("duration_s", 0.0) or 0.0)
        if s0 - 1e-6 <= t <= s1 + 1e-6:
            if active_strip is None or s0 >= float(active_strip.get("start_s", 0.0) or 0.0):
                active_strip = strip

    clip_path = ""
    clip_t = 0.0
    loop = True
    if active_strip is not None:
        clip_path = active_strip.get("path") or _scene_clip_path(app, active_strip.get("clip_id")) or ""
        trim = float(active_strip.get("trim_in_s", 0.0) or 0.0)
        speed = float(active_strip.get("speed", 1.0) or 1.0)
        start_s = float(active_strip.get("start_s", 0.0) or 0.0)
        clip_t = trim + max(0.0, t - start_s) * max(0.0, speed)
        loop = bool(active_strip.get("loop", True))
    else:
        for obj in getattr(proj, "objects", None) or ():
            if int(getattr(obj, "uid", 0) or 0) == int(uid):
                clip = rig_pose.clip_of(getattr(obj, "rig_pose", None))
                if clip:
                    clip_path = clip.get("path") or _scene_clip_path(app, clip.get("clip_id")) or ""
                    clip_t = float(clip.get("time", 0.0) or 0.0)
                    loop = bool(clip.get("loop", True))
                break

    if not clip_path:
        return vpk_clip_events.ActiveClipEventState(0.0, {}, {})

    if archive is not None:
        eff_archive = archive
    else:
        try:
            eff_archive = _stage_archive(app)
        except Exception:  # noqa: BLE001 - optional stock archive lookup
            eff_archive = None
    events = _cached_clip_events(app, eff_archive, clip_path)
    if events is None:
        return vpk_clip_events.ActiveClipEventState(0.0, {}, {})
    if events.duration_s > 0.0:
        clip_t = (clip_t % events.duration_s) if loop else max(0.0, min(events.duration_s, clip_t))
    return vpk_clip_events.evaluate_clip_events_at_time(events, clip_t)


def _refresh_active_clip_events(app, *, only_uid: int = 0) -> None:
    proj = getattr(app, "project", None)
    if proj is None:
        return
    try:
        archive = _stage_archive(app)
    except Exception:  # noqa: BLE001 - optional stock archive lookup
        return
    if archive is None:
        return
    store = getattr(app, "_active_clip_events", None)
    if not isinstance(store, dict):
        store = {}
        app._active_clip_events = store
    objects = getattr(proj, "objects", None) or ()
    for obj in objects:
        uid = int(getattr(obj, "uid", 0) or 0)
        if not uid or (only_uid and uid != int(only_uid)):
            continue
        if not getattr(obj, "is_character", False):
            continue
        try:
            state = evaluate_stage_clip_events(app, uid, archive=archive)
            if state.body_groups or state.cloth_enabled is not None or state.active_cloth_effects:
                store[uid] = state
            else:
                store.pop(uid, None)
        except Exception:  # noqa: BLE001 - best-effort runtime cache
            pass


# ---------------------------------------------------------------------------
# Wave D1 + C8-1 + Map Edit Actions (279..284) & Unified Undo Coordinator
# ---------------------------------------------------------------------------

_UNIFIED_CAMERA_ACTIONS = frozenset({
    "capture", "replace", "replace_time", "set_camera_interpolation",
    "delete_camera", "clear_camera_path", "reset_camera_path",
    "set_camera_time", "set_camera_roll", "set_camera_position",
    "set_camera_curve_value", "set_camera_position_tangents",
    "set_camera_ease", "set_framing",
    "set_attach_target", "set_attach_point", "set_attach_offsets",
    "set_attach_smoothing", "set_attach_hide", "attach_cycle_target",
    "attach_cycle_point", "attach_reset", "set_attach_bone",
    "set_source_blend", "set_attach_vertical_aim_lock", "set_attach_dead_eyes",
    "set_camera_look_at", "set_camera_focus_target", "set_camera_shake",
    "pip_camera_edit", "apply_camera_rig",
    "set_wave2_camera", "move_spline_node", "set_cut_attach",
    "set_pov_smoothing", "set_physical_shake",
})
_UNIFIED_STAGE_ACTIONS = frozenset({
    "object_place", "object_delete", "object_transform",
    "scene_ragdoll_settle", "scene_pose_library_v2",
    "set_post_fx_optics", "reset_atmosphere",
    "set_actor_look", "set_dxr_sun",
}) | frozenset(WEATHER_FIELDS) | frozenset(SURFACE_ACTIONS) | frozenset(ATMOSPHERE_ACTIONS) \
   | frozenset(ATMOSPHERE_EXTRA_ACTIONS) | frozenset(POST_FX_ACTIONS) | frozenset(FX_FILTER_ACTIONS)
_UNIFIED_STAGE_NON_EDIT = frozenset({
    "scene_sandbox_active", "scene_sandbox_select", "scene_sandbox_request_thumbnail",
    "scene_sandbox_prewarm", "scene_sandbox_toggle_favorite", "scene_sandbox_focus_camera",
    "browse_post_fx_lut", "set_fx_solo",
})
_UNIFIED_ANIM_NON_EDIT = frozenset({
    "scene_anim_fx_favorite", "scene_open_face_capture",
})


def unified_undo_coordinator(app):
    """Return (or lazily create) the app's cross-dock UnifiedUndoCoordinator."""
    from . import edit_order
    coord = getattr(app, "_unified_undo", None)
    if coord is None:
        coord = edit_order.UnifiedUndoCoordinator()
        app._unified_undo = coord
    return coord


def reset_unified_undo(app) -> None:
    """Clear the app's UnifiedUndoCoordinator when opening/resetting a project."""
    coord = getattr(app, "_unified_undo", None)
    if coord is not None:
        coord.clear()
    app._unified_undo_touched = False


def _unified_undo_domains_for(action: str, event: dict) -> tuple[str, ...]:
    if action in ("undo_shot", "redo_shot", "unified_timeline_history", "export_vnmclip_mod"):
        return ()
    if action == "map_edit_action":
        raw_val = event.get("value", 0)
        try:
            op = int(raw_val) & 0xFFFF
        except (TypeError, ValueError):
            return ()
        if op in (3, 4, 5, 6, 7, 8):
            return ("map",)
        return ()
    if action == "set_projectile_follow_v2":
        raw_val = event.get("value", 0)
        try:
            op = int(raw_val)
        except (TypeError, ValueError):
            return ("camera",)
        return ("camera", "map") if op == 3 else ("camera",)
    if action == "film_strip_action":
        raw_val = event.get("value", 0)
        try:
            op = int(round(float(raw_val or 0)))
        except (TypeError, ValueError):
            return ()
        return ("film",) if op in (0, 2, 3, 4, 7) else ()
    if action in _UNIFIED_CAMERA_ACTIONS:
        return ("camera",)
    if action == "scene_curve_sculpt":
        return ("camera", "anim")
    if action in ("scene_stage_constraint", "scene_hero_take"):
        return ("anim", "stage") if action == "scene_hero_take" else ("anim",)
    if action.startswith("scene_anim_"):
        if action in _UNIFIED_ANIM_NON_EDIT:
            return ()
        if action == "scene_anim_timeline" and _event_op(event) in (1, 3):
            return ()
        if action == "scene_anim_camera":
            return () if _event_op(event) == 0 else ("camera", "anim")
        if action == "scene_anim_clip":
            return ("anim", "stage")
        return ("anim",)
    if action.startswith("scene_sandbox_"):
        if action in _UNIFIED_STAGE_NON_EDIT:
            return ()
        if action in ("scene_sandbox_delete", "scene_sandbox_clear_all"):
            return ("stage", "camera", "anim")
        return ("stage",)
    if action in _UNIFIED_STAGE_ACTIONS and action not in _UNIFIED_STAGE_NON_EDIT:
        return ("stage",)
    return ()


def _capture_domain_slice(app, domain: str):
    from . import map_edits, phys_shake_wire, pov_smooth_wire, proj_follow_wire
    from .shot_history import _clone_cameras, _clone_keyframes, _clone_objects, clone_plain
    if domain == "film":
        return (
            copy.deepcopy(getattr(app, "active_film", None)),
            getattr(app, "_active_film_shot_id", None),
        )
    proj = getattr(app, "project", None)
    if proj is None:
        return None
    if domain == "map":
        return getattr(proj, "map_edits", map_edits.MAP_EDITS_DEFAULT)
    if domain == "camera":
        return (
            _clone_keyframes(getattr(proj, "keyframes", ()) or ()),
            _clone_cameras(getattr(proj, "cameras", ()) or ()),
            list(getattr(proj, "camera_cuts", ()) or ()),
            int(getattr(proj, "active_camera_id", 0) or 0),
            getattr(proj, "interpolation", "smooth"),
            getattr(proj, "rotation_mode", "shortest"),
            getattr(proj, "lens_interpolation", "smooth"),
            getattr(proj, "cinema", cinema.CINEMA_DEFAULT),
            getattr(proj, "pov_smoothing", pov_smooth_wire.POV_SMOOTH_DEFAULT),
            getattr(proj, "physical_shake", phys_shake_wire.PHYSICAL_SHAKE_DEFAULT),
            getattr(proj, "proj_follow_v2", proj_follow_wire.PROJ_FOLLOW_V2_DEFAULT),
            clone_plain(getattr(proj, "wave2_camera", None)),
        )
    if domain == "anim":
        return (
            clone_plain(getattr(proj, "anim_timeline", {}) or {}),
            list(getattr(proj, "speed_keys", ()) or ()),
            clone_plain(getattr(proj, "anim_audio", None)),
        )
    if domain == "stage":
        return (
            _clone_objects(getattr(proj, "objects", ()) or ()),
            getattr(proj, "weather", None),
            getattr(proj, "post_fx", None),
            getattr(proj, "fx_filter", None),
            getattr(proj, "actor_look", None),
            getattr(proj, "dxr_sun", None),
            getattr(proj, "optical_dof", None),
        )
    return None


def _restore_domain_slice(app, domain: str, snap, bridge=None) -> None:
    from . import editor_publication
    from .shot_history import _clone_cameras, _clone_keyframes, _clone_objects, clone_plain
    if snap is None:
        return
    if domain == "film":
        film_obj, active_shot_id = snap
        app.active_film = copy.deepcopy(film_obj)
        app._active_film_shot_id = active_shot_id
        app._film_dirty = True
        panel = getattr(app, "film_strip_panel", None)
        if panel is not None and hasattr(panel, "set_film") and app.active_film is not None:
            try:
                panel.set_film(
                    app.active_film,
                    film_path=getattr(app, "active_film_path", None),
                    active_shot_id=active_shot_id,
                    dirty=True,
                    emit=False,
                )
            except Exception:
                pass
        editor_publication.publish_film_strip(app, bridge=bridge, force=True)
        return
    proj = getattr(app, "project", None)
    if proj is None:
        return
    if domain == "map":
        proj.map_edits = snap
        editor_publication.publish_map_edits(app, bridge=bridge, force=True)
        return
    if domain == "camera":
        (keyframes, cameras, cuts, active_cam, interp, rot_mode, lens_interp,
         cine, pov_cfg, phys_cfg, proj_v2, wave2_cam) = snap
        proj.keyframes = _clone_keyframes(keyframes)
        proj.cameras = _clone_cameras(cameras)
        proj.camera_cuts = list(cuts)
        proj.active_camera_id = active_cam
        proj.interpolation = interp
        proj.rotation_mode = rot_mode
        proj.lens_interpolation = lens_interp
        proj.cinema = cine
        proj.pov_smoothing = pov_cfg
        proj.physical_shake = phys_cfg
        proj.proj_follow_v2 = proj_v2
        if hasattr(proj, "wave2_camera") or wave2_cam is not None:
            proj.wave2_camera = clone_plain(wave2_cam)
        editor_publication.publish_phys_shake(app, bridge=bridge, force=True)
        editor_publication.publish_pov_smooth(app, bridge=bridge, force=True)
        editor_publication.publish_proj_follow_v2(app, bridge=bridge, force=True)
        return
    if domain == "anim":
        anim_tl, speed_keys, anim_audio = snap
        proj.anim_timeline = clone_plain(anim_tl)
        proj.speed_keys = list(speed_keys)
        if hasattr(proj, "anim_audio") or anim_audio is not None:
            proj.anim_audio = clone_plain(anim_audio)
        return
    if domain == "stage":
        objs, weather_s, post_fx_s, fx_filter_s = snap[:4]
        proj.objects = _clone_objects(objs)
        if weather_s is not None:
            proj.weather = weather_s
        if post_fx_s is not None:
            proj.post_fx = post_fx_s
        if fx_filter_s is not None:
            proj.fx_filter = fx_filter_s
        if len(snap) >= 6:
            actor_look_s, dxr_s = snap[4:6]
            if actor_look_s is not None:
                proj.actor_look = actor_look_s
                editor_publication.publish_actor_look(app, bridge=bridge, force=True)
            if dxr_s is not None:
                proj.dxr_sun = dxr_s
                editor_publication.publish_dxr_sun(app, bridge=bridge, force=True)
        if len(snap) >= 7 and snap[6] is not None:
            proj.optical_dof = snap[6]
            editor_publication.publish_optical_dof(app, bridge=bridge, force=True)


def _dispatch_set_pov_smoothing(app, event: dict, bridge, publish) -> None:
    """Action 279: D1-1 Zero-Phase Lookahead POV Smoothing."""
    from . import editor_publication, pov_smooth_wire as psw
    op = _whole(event.get("value", 0), 0, 2, "POV smoothing op")
    pose = _scene_pose_values(event, 7)
    current = getattr(app.project, "pov_smoothing", psw.POV_SMOOTH_DEFAULT)
    if not isinstance(current, psw.PovSmoothConfig):
        current = psw.POV_SMOOTH_DEFAULT
    updated = psw.apply_editor_op(current, op, pose)
    app.project.pov_smoothing = updated
    if hasattr(app, "_mark_dirty"):
        prev = getattr(app, "_history_edit_group", None)
        app._history_edit_group = None if op == psw.OP_RESET else f"pov_smooth:{op}"
        try:
            app._mark_dirty()
        finally:
            app._history_edit_group = prev
    if updated.enabled:
        editor_publication.trigger_pov_smooth_sidecar(app, bridge=bridge)
    else:
        editor_publication.close_pov_smooth_sidecar(app)
    editor_publication.publish_pov_smooth(app, bridge=bridge, force=True)
    if op == psw.OP_RESET:
        msg = "POV smoothing reset."
    elif op == psw.OP_SET_CORE:
        msg = (f"POV smoothing on ({round(updated.amount * 100):.0f}%, {updated.lookahead_ms:.0f} ms)."
               if updated.enabled else "POV smoothing off.")
    else:
        msg = "Updated POV smoothing fine controls."
    if hasattr(app, "status_text"):
        app.status_text.set(msg)
    publish()


def _dispatch_set_physical_shake(app, event: dict, bridge, publish) -> None:
    """Action 280: D1-2 Unified Physical Camera Shake & Timeline Knocks."""
    from . import editor_publication, phys_shake_wire as psw
    op = _whole(event.get("value", 0), 0, 5, "physical shake op")
    pose = _scene_pose_values(event, 7)
    current = getattr(app.project, "physical_shake", psw.PHYSICAL_SHAKE_DEFAULT)
    if not isinstance(current, psw.PhysicalShakeConfig):
        current = psw.PHYSICAL_SHAKE_DEFAULT
    updated = psw.apply_editor_op(current, op, pose)
    app.project.physical_shake = updated

    # Keep legacy cinema shake preset synced when applying a physical recipe.
    if op == psw.OP_APPLY_RECIPE:
        preset_idx = max(0, min(len(cinema.SHAKE_PRESETS) - 1, int(round(pose[0]))))
        preset_name = cinema.SHAKE_PRESETS[preset_idx]
        cur_cinema = getattr(app.project, "cinema", cinema.CINEMA_DEFAULT)
        if not isinstance(cur_cinema, cinema.CinemaSettings):
            cur_cinema = cinema.CINEMA_DEFAULT
        app.project.cinema = replace(
            cur_cinema,
            shake_preset=preset_name,
            shake_intensity=round(max(0.0, min(3.0, updated.amount)), 4) + 0.0,
            shake_seed=int(updated.seed),
        )

    merge_key = f"phys_shake:{op}" if op in (psw.OP_SET_PARAMS, psw.OP_SET_FLAGS) else None
    if hasattr(app, "_mark_dirty"):
        prev = getattr(app, "_history_edit_group", None)
        app._history_edit_group = merge_key
        try:
            app._mark_dirty()
        finally:
            app._history_edit_group = prev
    editor_publication.publish_phys_shake(app, bridge=bridge, force=True)
    if op == psw.OP_APPLY_RECIPE:
        preset_idx = max(0, min(len(cinema.SHAKE_PRESETS) - 1, int(round(pose[0]))))
        preset_name = cinema.SHAKE_PRESETS[preset_idx]
        msg = ("Physical shake off." if preset_name == "off"
               else f"Physical shake preset: {cinema.SHAKE_LABELS[preset_name]}.")
    elif op == psw.OP_ADD_KNOCK:
        msg = f"Added shake knock at {pose[0]:.2f} s ({len(updated.knocks)} total)."
    elif op == psw.OP_DELETE_KNOCK:
        msg = f"Removed shake knock ({len(updated.knocks)} left)."
    elif op == psw.OP_CLEAR_KNOCKS:
        msg = "Cleared all shake knocks."
    elif op == psw.OP_SET_FLAGS:
        msg = "Physical shake on." if updated.enabled else "Physical shake off."
    else:
        msg = f"Physical shake updated (amount {updated.amount:.2f}, weight {updated.weight_kg:.1f} kg)."
    if hasattr(app, "status_text"):
        app.status_text.set(msg)
    publish()


def _dispatch_set_projectile_follow_v2(app, event: dict, bridge, publish) -> None:
    """Action 281: D1-4 / v3 Projectile-Follow, Attach ADS Sub-Framing, and Invert Map."""
    from . import editor_publication, killfeed_wire as kfw, map_edits as me, proj_follow_wire as pfw
    op = _whole(event.get("value", 0), 0, 5, "projectile follow v2 op")
    pose = _scene_pose_values(event, 7)
    cur = getattr(app.project, "proj_follow_v2", pfw.PROJ_FOLLOW_V2_DEFAULT)
    if not isinstance(cur, pfw.ProjFollowV2Settings):
        cur = pfw.PROJ_FOLLOW_V2_DEFAULT
    cur = cur.normalized()

    if op == pfw.OP_SET_SLOTS_AND_TIMING:
        updated = cur.updated(
            slot_mask=int(round(pose[0])),
            blend_in_s=float(pose[1]),
            blend_out_s=float(pose[2]),
            hold_s=float(pose[3]),
            particle_fallback=bool(pose[4] >= 0.5),
        )
        msg = (f"Projectile follow updated (slots 0x{updated.slot_mask:X}, "
               f"blend {updated.blend_in_s:.2f}/{updated.blend_out_s:.2f} s).")
    elif op == pfw.OP_SET_AIMING:
        updated = cur.updated(
            attach_aiming=bool(pose[0] >= 0.5),
            aiming_offset=(float(pose[1]), float(pose[2]), float(pose[3])),
            aiming_fov=float(pose[4]),
            aiming_zoom_game=bool(pose[5] >= 0.5),
            aiming_blend_s=float(pose[6]),
        )
        msg = "Attach ADS aiming framing on." if updated.attach_aiming else "Attach ADS aiming framing off."
    elif op == pfw.OP_SET_AIMING_ROT:
        updated = cur.updated(
            aiming_rotate=(float(pose[0]), float(pose[1]), float(pose[2])),
            aiming_hold_s=float(pose[3]),
        )
        msg = "Updated Attach ADS aiming rotation."
    elif op == pfw.OP_SET_FRAMING_V3:
        updated = cur.updated(
            allow_other_owners=bool(pose[0] >= 0.5),
            camera_angle=int(round(pose[1])),
            side_offset=float(pose[2]),
        )
        angle_names = ("Chase behind", "Side track", "Front look-back")
        aname = angle_names[updated.camera_angle] if 0 <= updated.camera_angle < 3 else "Chase behind"
        scope = "any nearby cast" if updated.allow_other_owners else "followed hero only"
        msg = f"Projectile framing: {aname} ({scope}, side {updated.side_offset:+.0f} u)."
    elif op == pfw.OP_SET_TARGET_AND_BAKE:
        updated = cur
        target_idx = max(0, min(32767, int(round(pose[0]))))
        want_bake = bool(pose[1] >= 0.5)
        if not want_bake:
            cur_kf = getattr(app.project, "kill_feed", kfw.KILLFEED_DEFAULT)
            if not isinstance(cur_kf, kfw.KillFeedConfig):
                cur_kf = kfw.KILLFEED_DEFAULT
            app.project.kill_feed = cur_kf.updated(projectile_target=target_idx)
            editor_publication.publish_killfeed(app, bridge=bridge, force=True)
            msg = (f"Locked projectile target #{target_idx}."
                   if target_idx else "Projectile target set to Auto.")
        else:
            if callable(getattr(app, "_bake_pov_to_camera_path", None)):
                app._bake_pov_to_camera_path()
            return
    else:  # OP_SET_INVERT_MAP
        inv = bool(pose[0] >= 0.5)
        updated = cur.updated(invert_map=inv)
        msg = "Invert map on." if inv else "Invert map off."

    app.project.proj_follow_v2 = updated
    cur_map = getattr(app.project, "map_edits", me.MAP_EDITS_DEFAULT)
    if not isinstance(cur_map, me.MapEditsState):
        cur_map = me.MAP_EDITS_DEFAULT
    if cur_map.invert_map != updated.invert_map:
        app.project.map_edits = replace(cur_map, invert_map=updated.invert_map).normalized()

    if hasattr(app, "_mark_dirty"):
        app._mark_dirty()
    editor_publication.publish_proj_follow_v2(app, bridge=bridge, force=True)
    editor_publication.publish_map_edits(app, bridge=bridge, force=True)
    if hasattr(app, "status_text"):
        app.status_text.set(msg)
    publish()


def _dispatch_map_edit_action(app, event: dict, bridge, publish) -> None:
    """Action 282: Interactive Map Pieces & Click-to-Mute Map Lamps (ops 0..10)."""
    from . import editor_publication, map_edits as me
    raw_val = event.get("value", 0)
    if (isinstance(raw_val, bool) or not isinstance(raw_val, (int, float))
            or not math.isfinite(raw_val) or raw_val != int(raw_val) or raw_val < 0):
        raise ValueError("Invalid map edit action value")
    ival = int(raw_val)
    op = ival & 0xFFFF
    uid_hi = (ival >> 16) & 0xFFFF
    if not 0 <= op <= me.OP_TOGGLE_ALL_LIGHTS_OFF:
        raise ValueError(f"Unknown map edit op: {op}")

    pose = _scene_pose_values(event, 7)
    cur = getattr(app.project, "map_edits", me.MAP_EDITS_DEFAULT)
    if not isinstance(cur, me.MapEditsState):
        cur = me.MAP_EDITS_DEFAULT
    cur = cur.normalized()
    if not cur.map_name:
        stage_map = str(getattr(getattr(app, "controller", None), "_stage_map", "") or "").strip()
        if stage_map:
            cur = replace(cur, map_name=stage_map).normalized()

    persistent = False
    msg = ""
    if op == me.OP_TOGGLE_PIECE_PICK:
        on = pose[0] >= 0.5
        updated = replace(
            cur,
            piece_pick_mode=on,
            lamp_pick_mode=(False if on else cur.lamp_pick_mode),
        ).normalized()
        msg = "Map piece pick mode on." if on else "Map piece pick mode off."
    elif op == me.OP_TOGGLE_LAMP_PICK:
        on = pose[0] >= 0.5
        updated = replace(
            cur,
            lamp_pick_mode=on,
            piece_pick_mode=(False if on else cur.piece_pick_mode),
        ).normalized()
        msg = "Map lamp pick mode on." if on else "Map lamp pick mode off."
    elif op == me.OP_SELECT_OR_TOUCH:
        key_lo = int(round(pose[0])) & 0xFFFFFFFF
        key_hi = int(round(pose[1])) & 0xFFFFFFFF
        piece_key = key_lo | (key_hi << 32)
        kind = me.KIND_LAMP if int(round(pose[2])) == me.KIND_LAMP else me.KIND_PIECE
        orig_pos = (float(pose[3]), float(pose[4]), float(pose[5]))
        raw_sz = float(pose[6]) if (math.isfinite(float(pose[6])) and float(pose[6]) > 0.0) else 64.0
        raw_int = int(round(raw_sz))
        if raw_int >= 65536:
            sx = float(raw_int & 0xFFFF)
            sy = float((raw_int >> 16) & 0xFFFF)
            szz = float((raw_int >> 32) & 0xFFFF)
            orig_size = (sx if sx > 0.0 else 1.0, sy if sy > 0.0 else 1.0, szz if szz > 0.0 else 1.0)
        else:
            orig_size = (raw_sz, raw_sz, raw_sz)
        label = str(event.get("label") or "")
        updated = me.select_or_touch(
            cur, orig_pos, orig_size, kind=kind, piece_key=piece_key, label=label
        )
        sel_row = updated.selected_row()
        msg = f"Selected map {sel_row.kind}: {sel_row.label}." if sel_row else "Map piece limit reached."
    elif op == me.OP_SET_HIDDEN:
        uid = (int(round(pose[0])) & 0xFFFFFFFF) or uid_hi
        hidden = pose[1] >= 0.5
        updated = me.set_hidden(cur, uid, hidden)
        persistent = (updated != cur)
        msg = "Hid map piece." if hidden else "Unhid map piece."
    elif op == me.OP_TRANSFORM:
        uid = uid_hi or cur.selected_uid
        pos = (float(pose[0]), float(pose[1]), float(pose[2]))
        angles = (float(pose[3]), float(pose[4]), float(pose[5]))
        scale = float(pose[6]) if (math.isfinite(float(pose[6])) and float(pose[6]) > 0.0) else 1.0
        updated = me.transform_piece(cur, uid, pos, angles, scale)
        persistent = (updated != cur)
        msg = "Transformed map piece."
    elif op == me.OP_RESET_ONE:
        uid = (int(round(pose[0])) & 0xFFFFFFFF) or uid_hi
        updated = me.reset_one(cur, uid)
        persistent = (updated != cur)
        msg = "Restored map piece to original."
    elif op == me.OP_RESTORE_ALL_PIECES:
        updated = me.restore_all_pieces(cur)
        persistent = (updated != cur)
        msg = "Restored all map pieces."
    elif op == me.OP_TOGGLE_LAMP_MUTE:
        key_lo = int(round(pose[0])) & 0xFFFFFFFF
        key_hi = int(round(pose[1])) & 0xFFFFFFFF
        piece_key = key_lo | (key_hi << 32)
        orig_pos = (float(pose[2]), float(pose[3]), float(pose[4]))
        rad = float(pose[5]) if (math.isfinite(float(pose[5])) and float(pose[5]) > 0.0) else 256.0
        label = str(event.get("label") or "")
        updated = me.toggle_lamp_mute(cur, orig_pos, rad, piece_key=piece_key, label=label)
        persistent = (updated != cur)
        muted_now = len([r for r in updated.rows if r.is_lamp and r.hidden])
        msg = f"Updated map lamp mute ({muted_now} muted)."
    elif op == me.OP_RESTORE_ALL_LAMPS:
        updated = me.restore_all_lamps(cur)
        persistent = (updated != cur)
        msg = "Restored all map lamps."
    elif op == me.OP_TOGGLE_ALL_LIGHTS_OFF:
        on = pose[0] >= 0.5
        updated = replace(
            cur,
            all_lights_off=on,
            lamp_pick_mode=(False if on else cur.lamp_pick_mode),
        ).normalized()
        persistent = (updated.all_lights_off != cur.all_lights_off)
        msg = "Turned all map lights off." if on else "Restored map lights."
    else:  # OP_SELECT_UID
        uid = (int(round(pose[0])) & 0xFFFFFFFF) or uid_hi
        updated = me.select_uid(cur, uid)
        msg = f"Selected map edit #{updated.selected_uid}." if updated.selected_uid else "Cleared map selection."

    app.project.map_edits = updated
    if persistent and hasattr(app, "_mark_dirty"):
        merge_key = f"map_edit:transform:{updated.selected_uid}" if op == me.OP_TRANSFORM else None
        prev = getattr(app, "_history_edit_group", None)
        app._history_edit_group = merge_key
        try:
            app._mark_dirty()
        finally:
            app._history_edit_group = prev
    editor_publication.publish_map_edits(app, bridge=bridge, force=True)
    if msg and hasattr(app, "status_text"):
        app.status_text.set(msg)
    publish()


def _resolve_vnmclip_export_args(app, event: dict):
    from pathlib import Path
    from .video_export import safe_stem
    proj = getattr(app, "project", None)
    if proj is None:
        raise ValueError("Open a Stage shot before exporting an animation mod.")

    raw_uid = event.get("value", 0)
    if isinstance(raw_uid, bool) or not isinstance(raw_uid, (int, float)) or not math.isfinite(raw_uid):
        raise ValueError("Invalid hero uid for animation mod export.")
    hero_uid = int(round(raw_uid)) & 0xFFFFFFFF

    objects = list(getattr(proj, "objects", None) or ())
    hero = None
    if hero_uid > 0:
        for obj in objects:
            if int(getattr(obj, "uid", 0) or 0) == hero_uid:
                hero = obj
                break
    if hero is None:
        sel = int(getattr(app, "_scene_selected", -1) or -1)
        if 0 <= sel < len(objects) and getattr(objects[sel], "is_character", False):
            hero = objects[sel]
        else:
            for obj in objects:
                if getattr(obj, "is_character", False):
                    hero = obj
                    break
    if hero is not None and hero_uid == 0:
        hero_uid = int(getattr(hero, "uid", 0) or 0)

    pose = event.get("pose") or ()
    donor_clip = str(event.get("donor_clip_path") or "").strip()
    timeline = getattr(proj, "anim_timeline", None) or {}
    strips = [
        s for s in (timeline.get("clips", ()) if isinstance(timeline, dict) else ())
        if isinstance(s, dict) and (not hero_uid or int(s.get("uid", 0) or 0) == hero_uid)
    ]

    if not donor_clip and len(pose) > 0:
        p0 = float(pose[0] or 0.0)
        if math.isfinite(p0) and p0 > 0.0 and p0 == int(p0):
            code = int(p0)
            resolved = _scene_clip_path(app, code)
            if resolved:
                donor_clip = resolved
            elif 0 <= code < len(strips):
                donor_clip = strips[code].get("path") or _scene_clip_path(app, strips[code].get("clip_id")) or ""

    if not donor_clip and len(pose) >= 7:
        words = [int(pose[i]) & 0xFFFFFFFF for i in range(1, 7)]
        if any(words[2:]):
            raw_bytes = b"".join(w.to_bytes(4, "little") for w in words)
            decoded = raw_bytes.split(b"\0", 1)[0].decode("utf-8", errors="ignore").strip()
            if decoded.lower().endswith(".vnmclip_c"):
                donor_clip = decoded
        elif words[0] or words[1]:
            want_hash = words[0] | (words[1] << 32)
            gp_var = getattr(app, "game_path", None)
            gp_hint = (gp_var.get() if hasattr(gp_var, "get") else str(gp_var or "")).strip()
            if not gp_hint:
                gp_hint = str(getattr(getattr(app, "app_settings", None), "game_path", "") or "").strip()
            try:
                from . import scene_bake, source2_assets
                vpk = scene_bake.resolve_vpk_path(event.get("game_root") or gp_hint or None)
                if vpk is not None and hero is not None:
                    archive = source2_assets.StockArchive.open(vpk)
                    model_dir = str(getattr(hero, "model", "")).replace("\\", "/").rsplit("/", 1)[0].lower()
                    if model_dir:
                        for entry in archive.names(prefix=model_dir + "/", suffix=".vnmclip_c"):
                            h = 14695981039346656037
                            for ch in entry.encode("utf-8"):
                                h = ((h ^ ch) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
                            if h == want_hash:
                                donor_clip = entry
                                break
            except Exception:
                pass

    if not donor_clip and strips:
        first = strips[0]
        donor_clip = first.get("path") or _scene_clip_path(app, first.get("clip_id")) or ""

    if not donor_clip and hero is not None:
        clip = rig_pose.clip_of(getattr(hero, "rig_pose", None))
        if clip:
            donor_clip = clip.get("path") or _scene_clip_path(app, clip.get("clip_id")) or ""

    if not donor_clip:
        raise ValueError("Select a Stage hero with a stock donor .vnmclip_c clip before exporting.")

    out_raw = event.get("output_vpk_path")
    if out_raw:
        out_path = Path(str(out_raw))
    else:
        video_var = getattr(app, "video_path", None)
        v_raw = (video_var.get() if hasattr(video_var, "get") else str(video_var or "")).strip()
        base_dir = Path(v_raw).parent if v_raw else Path.cwd()
        hero_stem = safe_stem(getattr(hero, "name", "") if hero is not None else f"hero_{hero_uid}")
        clip_stem = safe_stem(Path(donor_clip).name.split(".", 1)[0])
        out_path = base_dir / "mods" / f"{hero_stem}_{clip_stem}_dir.vpk"

    game_root = event.get("game_root")
    if not game_root:
        gp_var = getattr(app, "game_path", None)
        game_root = (gp_var.get() if hasattr(gp_var, "get") else str(gp_var or "")).strip()
    if not game_root:
        game_root = str(getattr(getattr(app, "app_settings", None), "game_path", "") or "").strip() or None

    hero_label = (getattr(hero, "name", "") if hero is not None else "") or f"Hero #{hero_uid}"
    return proj, hero_uid, hero_label, donor_clip, out_path, game_root


def _dispatch_export_vnmclip_mod(app, event: dict, bridge, publish) -> None:
    """Action 283: C8-1 Export Stage hero animation as a playable Deadlock .vpk mod."""
    from pathlib import Path
    import threading
    from . import vnmclip_repack
    from .shot_history import clone_project

    proj, hero_uid, hero_label, donor_clip, out_path, game_root = _resolve_vnmclip_export_args(app, event)
    snapshot = clone_project(proj) if type(proj).__name__ == "Project" else copy.deepcopy(proj)
    if hasattr(app, "status_text"):
        app.status_text.set(f"Exporting animation mod for {hero_label}...")
    publish()

    def _work():
        return vnmclip_repack.export_stage_animation_mod(
            snapshot,
            hero_uid,
            donor_clip,
            out_path,
            game_root=game_root,
            convert_to_additive=True,
        )

    def _done(report):
        app._last_vnmclip_report = report
        name = Path(report.output_vpk_path).name
        msg = (
            f"Exported {name} ({report.frame_count}f @ {report.effective_fps:.1f} FPS, "
            f"max rot err {report.max_rotation_error_deg:.4f} deg, .vnmskel_c excluded)."
        )
        if hasattr(app, "status_text"):
            app.status_text.set(msg)
        log_fn = getattr(app, "_log", None)
        if callable(log_fn):
            log_fn(msg)
        publish()

    submit = getattr(app, "_submit", None)
    if callable(submit):
        submit("Exporting animation mod (.vpk)", _work, _done)
        return

    def _on_ui(fn):
        root = getattr(app, "root", None)
        after = getattr(root, "after", None) if root is not None else None
        if callable(after):
            try:
                after(0, fn)
                return
            except Exception:
                pass
        fn()

    def _thread_run():
        try:
            report = _work()
        except Exception as exc:  # noqa: BLE001
            LOG.exception("Animation mod export failed")
            err_msg = str(exc)
            def _fail():
                app._last_vnmclip_error = err_msg
                if hasattr(app, "status_text"):
                    app.status_text.set(f"Animation mod export failed: {err_msg}")
                publish()
            _on_ui(_fail)
            return
        def _ok():
            app._last_vnmclip_error = None
            _done(report)
        _on_ui(_ok)

    worker = threading.Thread(target=_thread_run, name="dolly-vnmclip-export", daemon=True)
    app._vnmclip_export_thread = worker
    worker.start()


def _dispatch_unified_timeline_history(app, event: dict, bridge, publish) -> None:
    """Action 284: D1-5 Unified 1-Step Cross-Dock Timeline Undo / Redo / Group."""
    op = _whole(event.get("value", 0), 0, 3, "unified timeline history op")
    coord = unified_undo_coordinator(app)

    if op == 2:  # begin_group
        coord.begin_group()
        publish()
        return
    if op == 3:  # end_group
        coord.end_group()
        publish()
        return

    def _sync_shot_history():
        sh = getattr(app, "shot_history", None)
        proj = getattr(app, "project", None)
        if sh is not None and hasattr(sh, "reset") and proj is not None:
            try:
                sh.reset(proj)
            except Exception:
                pass

    touched = bool(getattr(app, "_unified_undo_touched", False))
    redo = (op == 1)
    if redo:
        if not coord.can_redo:
            redo_fn = getattr(app, "redo_shot", None)
            if not touched and callable(redo_fn):
                redo_fn()
            elif hasattr(app, "status_text"):
                app.status_text.set("Nothing to redo.")
            publish()
            return
        step = coord.redo()
        if step is not None and step.applied:
            for entry in step.edits:
                _restore_domain_slice(app, entry.domain, entry.after, bridge=bridge)
            app.dirty = True
            _sync_shot_history()
            for refresh_name in ("_refresh_objects", "_refresh_project"):
                fn = getattr(app, refresh_name, None)
                if callable(fn):
                    try:
                        fn()
                    except Exception:
                        pass
            joined = ", ".join(step.domains)
            if hasattr(app, "status_text"):
                app.status_text.set(f"Redid {joined} edit.")
        publish()
        return

    # op == 0: undo
    if not coord.can_undo:
        undo_fn = getattr(app, "undo_shot", None)
        if not touched and callable(undo_fn):
            undo_fn()
        elif hasattr(app, "status_text"):
            app.status_text.set("Nothing to undo.")
        publish()
        return
    step = coord.undo()
    if step is not None and step.applied:
        for entry in step.edits:
            _restore_domain_slice(app, entry.domain, entry.before, bridge=bridge)
        app.dirty = True
        _sync_shot_history()
        for refresh_name in ("_refresh_objects", "_refresh_project"):
            fn = getattr(app, refresh_name, None)
            if callable(fn):
                try:
                    fn()
                except Exception:
                    pass
        joined = ", ".join(step.domains)
        if hasattr(app, "status_text"):
            app.status_text.set(f"Undid {joined} edit.")
    publish()


# ---------------------------------------------------------------------------
# Frontier D2 Actions (285, 287): Actor Look, DXR Sun
# ---------------------------------------------------------------------------

def _padded_pose_values(event: dict, count: int = 7) -> list[float]:
    raw_pose = event.get("pose") or ()
    vals: list[float] = []
    for item in list(raw_pose)[:count]:
        if isinstance(item, bool) or not isinstance(item, (int, float)):
            raise ValueError("Action pose values must be numbers")
        f = float(item)
        vals.append(f if math.isfinite(f) else 0.0)
    if len(vals) < count:
        vals.extend([0.0] * (count - len(vals)))
    return vals


def _dispatch_actor_look_action(app, event: dict, bridge, publish) -> None:
    """Action 285: C8-2 Per-Instance Native Actor Look (DLYMAT01)."""
    from . import actor_look_wire as aw, editor_publication

    raw_val = event.get("value", 0)
    if isinstance(raw_val, bool) or not isinstance(raw_val, (int, float)) or not math.isfinite(raw_val):
        raise ValueError("Invalid actor look action value")
    pose = _padded_pose_values(event, 7)
    cur = getattr(app.project, "actor_look", aw.ACTOR_LOOK_DEFAULT)
    if not isinstance(cur, aw.ActorLookConfig):
        cur = aw.ACTOR_LOOK_DEFAULT
    updated = aw.apply_action(cur, raw_val, pose)
    op = int(round(float(raw_val)))
    merge_ops = (
        aw.OP_SET_TINT, aw.OP_SET_EMISSIVE, aw.OP_SET_RIM,
        aw.OP_SET_SURFACE, aw.OP_SET_GRADE, aw.OP_SET_SHADOW_TINT,
    )
    uid_key = max(0, int(round(pose[0]))) if math.isfinite(pose[0]) else 0
    merge_key = f"actor_look:{op}:{uid_key}" if op in merge_ops else None
    if op == aw.OP_RESET:
        msg = "Actor look reset."
    elif op == aw.OP_SET_PRESET:
        pid = max(0, min(aw.PRESET_COUNT - 1, int(round(pose[1])) if math.isfinite(pose[1]) else 0))
        msg = f"Actor look preset: {aw.PRESET_LABELS[pid]}."
    elif op == aw.OP_SET_ENABLED:
        msg = "Actor look enabled." if updated.active else "Actor look disabled."
    else:
        msg = "Updated actor look."

    app.project.actor_look = updated
    if hasattr(app, "_mark_dirty"):
        prev = getattr(app, "_history_edit_group", None)
        app._history_edit_group = merge_key
        try:
            app._mark_dirty()
        finally:
            app._history_edit_group = prev

    editor_publication.publish_actor_look(app, bridge=bridge, force=True)
    if hasattr(app, "status_text"):
        app.status_text.set(msg)
    publish()


def _dispatch_dxr_sun_action(app, event: dict, bridge, publish) -> None:
    """Action 287: C8-3 DXR 1.1 Differential Sun Visibility & Sun Shadows (DLYDXR01)."""
    from . import dxr_sun_wire as dsw, editor_publication

    raw_val = event.get("value", 0)
    if (isinstance(raw_val, bool) or not isinstance(raw_val, (int, float))
            or not math.isfinite(raw_val) or raw_val != int(raw_val)):
        raise ValueError("Invalid DXR sun action op")
    op = int(raw_val)
    if not 0 <= op < dsw.OP_COUNT:
        raise ValueError(f"Unknown DXR sun op: {op}")

    pose = _padded_pose_values(event, 7)
    cur = getattr(app.project, "dxr_sun", dsw.DXR_SUN_DEFAULT)
    if not isinstance(cur, dsw.DxrSunConfig):
        cur = dsw.DXR_SUN_DEFAULT
    updated = dsw.apply_action(cur, op, pose)
    app.project.dxr_sun = updated

    merge_ops = (
        dsw.OP_SET_ANGLES, dsw.OP_SET_LOOK,
        dsw.OP_SET_SUN_COLOR, dsw.OP_SET_SHADOW_TINT,
    )
    merge_key = f"dxr_sun:{op}" if op in merge_ops else None
    if hasattr(app, "_mark_dirty"):
        prev = getattr(app, "_history_edit_group", None)
        app._history_edit_group = merge_key
        try:
            app._mark_dirty()
        finally:
            app._history_edit_group = prev

    editor_publication.publish_dxr_sun(app, bridge=bridge, force=True)
    if op == dsw.OP_RESET:
        msg = "DXR sun reset."
    elif op == dsw.OP_SET_ENABLED:
        msg = "DXR sun shadows on." if updated.enabled else "DXR sun shadows off."
    elif op == dsw.OP_SET_PRESET:
        msg = f"DXR sun preset: {dsw.PRESET_NAMES[updated.preset].replace('_', ' ')}."
    else:
        msg = "Updated DXR sun."
    if hasattr(app, "status_text"):
        app.status_text.set(msg)
    publish()




