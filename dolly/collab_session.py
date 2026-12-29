"""Live Stage Collab session: one Dolly in a shared Stage room.

``CollabSession`` connects this Dolly to a collab room (the relay, or a LAN
host this Dolly may run itself) on a dedicated background asyncio thread, so
the Tk interface and the native editor poll never wait on the network.

Shared state is the room's ``CollabDocument``: a last-writer-wins map over
namespaced keys (``collab_protocol.ID_NAMESPACES``). This module maps a
:class:`dolly.path.Project` onto those keys and back:

* ``scene:<uid>``   one placed object (``PlacedObject.to_dict`` minus uid and
  rig pose), ``rig:<uid>`` its character pose, so a transform and a pose
  edited by two people at once both survive;
* ``weather:<group>`` / ``atmo:<field>`` the weather and the sky & fog layer;
* ``anim_meta``, ``anim_strip:``, ``anim_pose:``, ``anim_move:``,
  ``anim_fx:`` the Anim timeline (its Stage FX cues included), keyed by
  what each item animates and when, so concurrent keys on different objects
  merge;
* ``cam:<id>`` each shot camera's name and keys, ``anim_cut:<start>`` its cut
  strips;
* ``stage:meta`` the host's map, map-events switch and replay pre-roll.

The Anim timeline, shot cameras and cuts are *per player* in a room: the
session stores this user's under ``tl:<peer id>:*`` (``tl:5:strip:x`` is
``anim_strip:x``; ``collab_protocol.split_timeline_key``), so one person's
timeline never overwrites another's. Only the scene, weather, sky & fog and
``stage:meta`` are one shared set. Following a peer with ``mirror_timeline``
on shows that peer's timeline live ("True Follow"); this user's own is kept
aside and put back when the follow ends. ``copy_peer_timeline`` copies a
peer's timeline into this user's own (one Undo step), and the host's
``push_timeline_to_room`` (``stage:timeline_push``) has every peer do that.

Everything the UI touches happens on the thread that calls :meth:`poll`
(Tk's). The network thread only posts snapshots and events into a queue:

* local edits: :meth:`sync_local_project` diffs the project against the last
  synced view (``_last_flat``) and sends only the keys this user changed
  (throttled to 15 Hz during a live drag). A Viewer's edits are not sent;
  they are put back to the room's values.
* remote edits: the room's document arrives as a flat map; the keys that
  differ from ``_last_flat`` are patched into ``app.project`` *and* into every
  ShotHistory state (``ShotHistory.rebase``), so Undo keeps stepping through
  only this user's own edits and never reverts a collaborator's. The apply
  runs under ``_applying_remote``, so it never echoes back to the room.
* presence: the local camera, selection, drag and activity go out at up to
  15 Hz while they change and not at all while they hold still; the room,
  its peers and their cameras are published to the game as the DLYPER01 block
  (``collab_wire``) at up to 30 Hz.
"""
from __future__ import annotations

import asyncio
import concurrent.futures
import contextlib
import copy
import logging
import math
import queue
import socket
import threading
import time
from dataclasses import replace
from typing import Any, Callable, Iterable, Mapping
from urllib.parse import urlsplit

from . import collab_protocol as cp
from . import collab_wire as cw
from .collab_crdt import CollabDocument, _as_flat, _clone_json

LOG = logging.getLogger("dolly.collab")


class _Delete:
    def __repr__(self) -> str:
        return "DELETE"


DELETE = _Delete()
_MISSING = object()

WEATHER_GROUPS = {
    "preset": ("preset",),
    "quality": ("quality",),
    "intensity": ("intensity",),
    "wind": ("wind_direction", "wind_speed", "gusts"),
    "precip": ("build_up", "flake_size", "density", "height_ceiling", "hero_wakes", "include_in_effects"),
    "ground": ("coating", "wet_ground", "hero_tracks"),
    "lens": ("lens_rain", "lens_amount", "lens_size", "lens_slide", "lens_trails", "lens_refraction",
             "lens_softness", "lens_motion_reaction"),
}
ATMO_FIELDS = {
    "fog_color": "fog_color", "fog_opacity": "fog_alpha", "fog_start": "fog_start", "fog_end": "fog_end",
    "fog_clear_indoors": "fog_clear_indoors", "sky_kind": "sky", "sky_path": "sky_path",
    "sky_yaw": "sky_yaw", "sky_exposure": "sky_exposure", "sky_tint": "sky_tint",
}
_COLOR_FIELDS = ("fog_color", "sky_tint")
ANIM_LISTS = (("clips", "anim_strip"), ("poses", "anim_pose"), ("moves", "anim_move"),
              ("fx", "anim_fx"), ("constraints", "anim_con"))
_ANIM_NAMESPACES = {ns: name for name, ns in ANIM_LISTS}
_CAMERA_NAMESPACES = ("cam", "anim_cut")
TIMELINE_FIELDS = ("anim_timeline", "keyframes", "cameras", "camera_cuts", "cinema", "speed_keys",
                   "active_camera_id")
TIMELINE_DOMAINS = frozenset({"anim", "cameras"})
TIMELINE_PUSH_KEY = "stage:timeline_push"


def _plain(value: Any) -> Any:
    if isinstance(value, dict):
        return {str(k): _plain(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_plain(v) for v in value]
    return value


def _scene_items(project) -> dict:
    out = {}
    for obj in getattr(project, "objects", None) or ():
        uid = int(getattr(obj, "uid", 0) or 0)
        if not uid:
            continue
        try:
            data = obj.to_dict()
        except (ValueError, TypeError) as exc:
            LOG.debug("collab: skipped an invalid placed object %s: %s", uid, exc)
            continue
        pose = data.pop("rig_pose", None)
        data.pop("uid", None)
        out[f"scene:{uid}"] = data
        if pose:
            out[f"rig:{uid}"] = _plain(pose)
    return out


def _weather_items(weather) -> dict:
    out = {}
    for key, fields in WEATHER_GROUPS.items():
        if len(fields) == 1:
            out[f"weather:{key}"] = _plain(getattr(weather, fields[0]))
        else:
            out[f"weather:{key}"] = {name: _plain(getattr(weather, name)) for name in fields}
    for key, name in ATMO_FIELDS.items():
        out[f"atmo:{key}"] = _plain(getattr(weather, name))
    out["atmo:sky_path"] = sky_share_name(getattr(weather, "sky_path", ""))
    return out


def _post_fx_items(project) -> dict:
    from . import post_fx
    settings = getattr(project, "post_fx", None)
    if not isinstance(settings, post_fx.PostFx):
        settings = post_fx.POST_FX_DEFAULT
    return {f"post_fx:{group}": _plain(value) for group, value in settings.to_dict().items()}


def _patch_post_fx(project, changes: Mapping):
    from . import post_fx
    current = getattr(project, "post_fx", None)
    if not isinstance(current, post_fx.PostFx):
        current = post_fx.POST_FX_DEFAULT
    data = current.to_dict()
    defaults = post_fx.POST_FX_DEFAULT.to_dict()
    for key, value in changes.items():
        namespace, _, group = key.partition(":")
        if namespace != "post_fx" or group not in data:
            continue
        if value is DELETE or value is None:
            data[group] = defaults[group]
        elif isinstance(value, dict):
            data[group] = {**data[group], **value}
    return post_fx.PostFx.from_dict(data)


def _fx_filter_items(project) -> dict:
    from . import fx_filter
    settings = getattr(project, "fx_filter", None)
    if not isinstance(settings, fx_filter.FxFilter):
        settings = fx_filter.FX_FILTER_DEFAULT
    return {f"fx_filter:{name}": _plain(value) for name, value in settings.saved.to_dict().items()}


def _patch_fx_filter(project, changes: Mapping):
    from . import fx_filter
    current = getattr(project, "fx_filter", None)
    if not isinstance(current, fx_filter.FxFilter):
        current = fx_filter.FX_FILTER_DEFAULT
    data = current.saved.to_dict()
    defaults = fx_filter.FX_FILTER_DEFAULT.to_dict()
    for key, value in changes.items():
        namespace, _, name = key.partition(":")
        if namespace != "fx_filter" or name not in data:
            continue
        data[name] = defaults[name] if value is DELETE or value is None else value
    return fx_filter.FxFilter.from_dict(data)


def sky_share_name(path: Any) -> str:
    text = str(path or "").replace("\\", "/").rstrip("/")
    return text.rsplit("/", 1)[-1]


def _resolve_sky_path(remote: Any, current: str) -> str:
    text = str(remote or "")
    if not text:
        return ""
    name = sky_share_name(text)
    if current and sky_share_name(current).casefold() == name.casefold():
        return current
    from pathlib import PureWindowsPath
    if PureWindowsPath(text).is_absolute():
        import os
        if os.path.isfile(text):
            return text
    return ""


def _anim_ident(name: str, item: Mapping, index: int) -> str:
    try:
        if name in ("fx", "constraints"):
            return str(int(item["id"]))
        if name == "clips":
            return f"{int(item['uid'])}@{float(item['start_s']):.4f}"
        return f"{int(item['uid'])}@{float(item['time_s']):.4f}"
    except (KeyError, TypeError, ValueError):
        return f"i{index}"


def _anim_items(timeline) -> dict:
    out: dict = {}
    if not isinstance(timeline, dict) or not timeline:
        return out
    out["anim_meta"] = {"duration_s": _plain(timeline.get("duration_s")), "loop": _plain(timeline.get("loop"))}
    for name, namespace in ANIM_LISTS:
        seen: dict[str, int] = {}
        for index, item in enumerate(timeline.get(name) or ()):
            ident = _anim_ident(name, item, index)
            count = seen.get(ident, 0)
            seen[ident] = count + 1
            if count:
                ident = f"{ident}#{count}"
            out[f"{namespace}:{ident}"] = _plain(item)
    return out


def _anim_sort_key(name: str, item: Mapping):
    try:
        if name in ("fx", "constraints"):
            return (int(item.get("id", 0)), 0.0)
        return (int(item.get("uid", 0)), float(item.get("start_s" if name == "clips" else "time_s", 0.0)))
    except (TypeError, ValueError):
        return (0, 0.0)


def _anim_from_items(items: Mapping) -> dict:
    from . import anim_timeline
    lists: dict[str, list] = {name: [] for name, _ns in ANIM_LISTS}
    meta = None
    for key, value in items.items():
        if key == "anim_meta":
            meta = value
            continue
        namespace = key.split(":", 1)[0]
        name = _ANIM_NAMESPACES.get(namespace)
        if name is not None and isinstance(value, dict):
            lists[name].append(value)
    if not any(lists.values()):
        return {}
    timeline: dict = {}
    if isinstance(meta, dict):
        if meta.get("duration_s") is not None:
            timeline["duration_s"] = meta["duration_s"]
        if meta.get("loop") is not None:
            timeline["loop"] = meta["loop"]
    for name, _ns in ANIM_LISTS:
        if lists[name]:
            timeline[name] = sorted(lists[name], key=lambda item, n=name: _anim_sort_key(n, item))
    return anim_timeline.validate(timeline)


def _camera_items(project) -> dict:
    from .path import ShotCamera, _cut_dict, _keyframe_dict, default_camera_name
    out: dict = {}
    keyframes = list(getattr(project, "keyframes", None) or ())
    cameras = list(getattr(project, "cameras", None) or ())
    cuts = list(getattr(project, "camera_cuts", None) or ())
    speed_keys = list(getattr(project, "speed_keys", None) or ())
    if speed_keys:
        out["anim_speed"] = {"keys": [{"time_s": float(k.time_s), "speed": float(k.speed),
                                       "ease": k.ease} for k in speed_keys]}
    if not keyframes and not cameras and not cuts:
        return out
    for camera in cameras or [ShotCamera(0, default_camera_name(0))]:
        try:
            keys = project.camera_keys(camera.id)
            out[f"cam:{camera.id}"] = {"name": camera.name, "keyframes": [_keyframe_dict(k) for k in keys]}
        except (ValueError, TypeError, AttributeError) as exc:
            LOG.debug("collab: skipped camera %s: %s", getattr(camera, "id", "?"), exc)
    for cut in cuts:
        out[f"anim_cut:{float(cut.start_s):.4f}"] = _plain(_cut_dict(cut))
    return out


def _valid_cuts(raw: Iterable[Mapping], ids: set) -> list:
    from .path import (BLEND_EASES, BLEND_MAX, CUT_MIN, CUT_TIME_LIMIT, MAX_CAMERA_CUTS,
                       CameraCut)
    cuts = []
    for value in raw:
        try:
            cam_id, start, length = value["cam_id"], float(value["start_s"]), float(value["duration_s"])
        except (KeyError, TypeError, ValueError):
            continue
        if (isinstance(cam_id, bool) or not isinstance(cam_id, (int, float)) or cam_id != int(cam_id)
                or int(cam_id) not in ids or not math.isfinite(start) or not math.isfinite(length)
                or start < 0.0 or length < CUT_MIN - 1e-9 or start + length > CUT_TIME_LIMIT):
            continue
        blend, ease = value.get("blend_s", 0.0), value.get("blend_ease", "smooth")
        if (isinstance(blend, bool) or not isinstance(blend, (int, float))
                or not math.isfinite(blend) or blend < 0.0 or ease not in BLEND_EASES):
            blend, ease = 0.0, "smooth"
        blend = min(float(blend), BLEND_MAX, length)
        cuts.append(CameraCut(int(cam_id), start, length, blend,
                              ease if blend > 0 else "smooth"))
    cuts.sort(key=lambda cut: (cut.start_s, cut.cam_id, cut.duration_s))
    kept: list = []
    previous_end = -math.inf
    for cut in cuts:
        if cut.start_s < previous_end - 1e-9:
            continue
        kept.append(cut)
        previous_end = cut.end_s
        if len(kept) >= MAX_CAMERA_CUTS:
            break
    return kept


def _valid_speed(raw) -> list:
    from .path import (CUT_TIME_LIMIT, MAX_SPEED_KEYS, SPEED_EASES, SPEED_KEY_GAP, SPEED_MAX,
                       SPEED_MIN, SpeedKey)
    entries = raw.get("keys") if isinstance(raw, dict) else None
    if not isinstance(entries, list):
        return []
    keys = []
    for value in entries:
        if not isinstance(value, dict):
            continue
        time, speed = value.get("time_s"), value.get("speed")
        if any(isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v)
               for v in (time, speed)):
            continue
        if not 0.0 <= time <= CUT_TIME_LIMIT:
            continue
        ease = value.get("ease")
        keys.append(SpeedKey(float(time), min(SPEED_MAX, max(SPEED_MIN, float(speed))),
                             ease if ease in SPEED_EASES else "smooth"))
    keys.sort(key=lambda key: key.time_s)
    kept: list = []
    for key in keys:
        if kept and key.time_s < kept[-1].time_s + SPEED_KEY_GAP - 1e-9:
            continue
        kept.append(key)
        if len(kept) >= MAX_SPEED_KEYS:
            break
    return kept


def _cameras_from_items(project, items: Mapping) -> dict:
    from .path import (LATEST_FORMAT_VERSION, MAX_CAMERAS, ShotCamera, _parse_keyframes,
                       default_camera_name, validate_camera_name)
    cams: dict[int, dict] = {}
    raw_cuts = []
    for key, value in items.items():
        namespace, _, ident = key.partition(":")
        if namespace == "cam" and ident.isdigit() and isinstance(value, dict) and int(ident) < MAX_CAMERAS:
            cams[int(ident)] = value
        elif namespace == "anim_cut" and isinstance(value, dict):
            raw_cuts.append(value)
    speed_keys = _valid_speed(items.get("anim_speed"))
    if not cams:
        return {"keyframes": [], "cameras": [], "camera_cuts": [], "active_camera_id": 0,
                "speed_keys": speed_keys}
    if 0 not in cams:
        cams[0] = {"name": default_camera_name(0), "keyframes": []}
    ids = sorted(cams)
    cuts = _valid_cuts(raw_cuts, set(ids))
    active = int(getattr(project, "active_camera_id", 0) or 0)
    if active not in ids:
        active = ids[0]
    parsed = {cam_id: _parse_keyframes(cams[cam_id].get("keyframes", []), LATEST_FORMAT_VERSION)
              for cam_id in ids}
    names = {}
    for cam_id in ids:
        name = cams[cam_id].get("name") or default_camera_name(cam_id)
        try:
            names[cam_id] = validate_camera_name(name)
        except ValueError:
            names[cam_id] = default_camera_name(cam_id)
    single = ids == [0] and names[0] == default_camera_name(0) and not cuts
    cameras = [] if single else [ShotCamera(cam_id, names[cam_id], [] if cam_id == active else parsed[cam_id])
                                 for cam_id in ids]
    return {"keyframes": parsed[active], "cameras": cameras, "camera_cuts": cuts,
            "active_camera_id": active, "speed_keys": speed_keys}


def _cinema_items(project) -> dict:
    from .cinema import CINEMA_DEFAULT, CinemaSettings
    settings = getattr(project, "cinema", None)
    if not isinstance(settings, CinemaSettings) or settings == CINEMA_DEFAULT:
        return {}
    try:
        return {"anim_cinema": _plain(settings.to_dict())}
    except (ValueError, TypeError) as exc:
        LOG.debug("collab: skipped invalid cinema settings: %s", exc)
        return {}


def _cinema_from_items(project, items: Mapping, *, objects=None):
    from . import cinema
    raw = items.get("anim_cinema")
    if not isinstance(raw, dict):
        return cinema.CINEMA_DEFAULT
    try:
        parsed = cinema.CinemaSettings.from_dict(raw)
    except (ValueError, TypeError) as exc:
        LOG.warning("collab: ignored remote cinema settings: %s", exc)
        return cinema.CINEMA_DEFAULT
    objs = getattr(project, "objects", None) if objects is None else objects
    return cinema.prune(parsed, objs)


def project_to_flat(project, *, map_name: str = "", map_events_paused: bool = False) -> dict:
    flat: dict = {}
    flat.update(_scene_items(project))
    weather = getattr(project, "weather", None)
    if weather is not None:
        flat.update(_weather_items(weather))
    flat.update(_anim_items(getattr(project, "anim_timeline", None)))
    flat.update(_camera_items(project))
    flat.update(_cinema_items(project))
    flat.update(_post_fx_items(project))
    flat.update(_fx_filter_items(project))
    flat["stage:meta"] = {"map_name": str(map_name or ""), "map_events_paused": bool(map_events_paused),
                          "warmup_seconds": float(getattr(project, "warmup_seconds", 0.0) or 0.0)}
    return {key: value for key, value in flat.items() if cp.is_valid_key(key)}


def project_to_stage_state(project, *, map_name: str = "", map_events_paused: bool = False) -> dict:
    from .collab_crdt import group_flat_map
    return group_flat_map(project_to_flat(project, map_name=map_name, map_events_paused=map_events_paused))


def diff_flat(old: Mapping, new: Mapping) -> dict:
    changes = {}
    for key in set(old) | set(new):
        if key not in new:
            changes[key] = DELETE
        elif key not in old or old[key] != new[key]:
            changes[key] = new[key]
    return changes


def _domain_of(key: str) -> str:
    if key in ("anim_meta",):
        return "anim"
    if key in ("anim_cinema", "anim_speed"):
        return "cameras"
    if key == "stage:meta":
        return "stage"
    if key == TIMELINE_PUSH_KEY:
        return "push"
    if key.startswith(cp.TIMELINE_NAMESPACE + ":"):
        return "timeline"
    namespace = key.split(":", 1)[0]
    if namespace in ("scene", "rig"):
        return "scene"
    if namespace in ("weather", "atmo"):
        return "weather"
    if namespace == "post_fx":
        return "post_fx"
    if namespace == "fx_filter":
        return "fx_filter"
    if namespace in _ANIM_NAMESPACES:
        return "anim"
    if namespace in _CAMERA_NAMESPACES:
        return "cameras"
    return "other"


def changed_domains(changes: Iterable[str]) -> set[str]:
    return {_domain_of(key) for key in changes}


def _uid_of(key: str) -> int:
    ident = key.split(":", 1)[1] if ":" in key else ""
    return int(ident) if ident.isdigit() and 0 < int(ident) <= 0xFFFFFFFF else 0


_SIMPLE_POSE_KEYS = frozenset({"preset", "controls", "bones"})


def _pose_row_count(pose: dict, rig_pose_mod) -> int:
    if not pose:
        return 0
    if _SIMPLE_POSE_KEYS.issuperset(pose):
        return ((1 if pose.get("preset", "bind") != "bind" else 0)
                + len(pose.get("controls") or ())
                + len(pose.get("bones") or ()))
    return rig_pose_mod.row_count(pose)


def _fast_replace(obj, updates: Mapping):
    """Shallow-copy a mutable dataclass without __post_init__, avoiding dataclasses.replace overhead."""
    cls = type(obj)
    params = getattr(cls, "__dataclass_params__", None)
    if params is not None and not params.frozen and not hasattr(cls, "__post_init__"):
        copied = copy.copy(obj)
        for name, value in updates.items():
            setattr(copied, name, value)
        return copied
    return replace(obj, **updates)


def _clone_placed_object(obj):
    copied = copy.copy(obj)
    copied.position = list(obj.position)
    copied.angles = list(obj.angles)
    copied.color = list(obj.color)
    copied.rig_pose = _clone_json(obj.rig_pose) if obj.rig_pose else {}
    return copied


def _find_uid_index(objects: list, uid: int, hints: dict[int, int]) -> int:
    hint = hints.get(uid)
    if hint is not None and hint < len(objects) and getattr(objects[hint], "uid", 0) == uid:
        return hint
    for i, obj in enumerate(objects):
        if getattr(obj, "uid", 0) == uid:
            hints[uid] = i
            return i
    return -1


class _PreparedSceneUpdate:
    __slots__ = ("uid", "base_obj", "is_character", "has_explicit_pose", "insert_obj", "has_link",
                 "insert_has_link", "rig_rows", "insert_rig_rows")

    def __init__(self, uid: int, base_obj, is_character: bool, has_explicit_pose: bool, insert_obj,
                 has_link: bool, insert_has_link: bool, rig_rows: int, insert_rig_rows: int):
        self.uid = uid
        self.base_obj = base_obj
        self.is_character = is_character
        self.has_explicit_pose = has_explicit_pose
        self.insert_obj = insert_obj
        self.has_link = has_link
        self.insert_has_link = insert_has_link
        self.rig_rows = rig_rows
        self.insert_rig_rows = insert_rig_rows


class _PreparedRigUpdate:
    __slots__ = ("uid", "pose", "has_look_target", "rig_rows")

    def __init__(self, uid: int, pose: dict, has_look_target: bool, rig_rows: int):
        self.uid = uid
        self.pose = pose
        self.has_look_target = has_look_target
        self.rig_rows = rig_rows


class _PreparedFlatChanges:
    """Pre-parsed remote flat patch applied once to ``app.project`` and across ShotHistory.

    Parses and validates each incoming remote object/pose once instead of
    re-validating all untouched scene objects on every undo history entry.
    """

    def __init__(self, changes: Mapping, context: Mapping | None = None):
        self.changes = changes
        self.context = context or {}
        self.domains = changed_domains(changes) if changes else set()
        self._scene_deletes: set[int] = set()
        self._scene_updates: list[_PreparedSceneUpdate] = []
        self._rig_updates: list[_PreparedRigUpdate] = []
        self._adds_plume = False
        self._adds_fog = False
        self._uid_hints: dict[int, int] = {}
        self._char_cache: dict[tuple[str, str, str], bool] = {}
        self._rig_pose_mod = None
        self._cinema_mod = None
        self._max_plumes = 0
        self._max_fog_volumes = 0
        self._weather_fields: dict | None = None
        self._weather_memo: tuple | None = None
        self._post_fx_memo: tuple | None = None
        self._fx_filter_memo: tuple | None = None
        self._warmup: float | None = None

        if "scene" in self.domains:
            self._prepare_scene()
        if "weather" in self.domains:
            self._prepare_weather()
        meta = changes.get("stage:meta")
        if isinstance(meta, dict) and meta.get("warmup_seconds") is not None:
            try:
                warmup = float(meta["warmup_seconds"])
                if math.isfinite(warmup):
                    self._warmup = warmup
            except (TypeError, ValueError):
                pass

    def _prepare_scene(self) -> None:
        from . import cinema, rig_pose
        from .object_library import MAX_FOG_VOLUMES, MAX_PLUMES
        from .object_model import PlacedObject

        self._rig_pose_mod = rig_pose
        self._cinema_mod = cinema
        self._max_plumes = MAX_PLUMES
        self._max_fog_volumes = MAX_FOG_VOLUMES

        changes, context = self.changes, self.context
        scene_keys = sorted((k for k in changes if k.startswith("scene:")), key=_uid_of)
        rig_keys = [k for k in changes if k.startswith("rig:")]
        for key in scene_keys:
            uid = _uid_of(key)
            if not uid:
                continue
            value = changes[key]
            if value is DELETE or value is None:
                self._scene_deletes.add(uid)
                continue
            rig_key = f"rig:{uid}"
            has_explicit_pose = rig_key in changes
            data = {**_clone_json(value), "uid": uid}
            try:
                base_obj = PlacedObject.from_dict(data)
                if has_explicit_pose:
                    raw_pose = changes[rig_key]
                    pose = {} if raw_pose is DELETE or raw_pose is None else rig_pose.validate(_clone_json(raw_pose))
                    if pose:
                        base_obj = replace(base_obj, rig_pose=pose)
                        base_obj.validate()
                    insert_obj = base_obj
                else:
                    ctx_pose = context.get(rig_key) or {}
                    if ctx_pose:
                        try:
                            ins = replace(base_obj, rig_pose=rig_pose.validate(_clone_json(ctx_pose)))
                            ins.validate()
                            insert_obj = ins
                        except (ValueError, TypeError, KeyError) as exc:
                            LOG.warning("collab: ignored a remote object %s: %s", uid, exc)
                            insert_obj = None
                    else:
                        insert_obj = base_obj
            except (ValueError, TypeError, KeyError) as exc:
                LOG.warning("collab: ignored a remote object %s: %s", uid, exc)
                continue
            is_char = base_obj.is_character
            has_link = bool(base_obj.attach_uid or rig_pose.look_target_uid(base_obj.rig_pose))
            insert_has_link = has_link if insert_obj is base_obj else (
                bool(insert_obj.attach_uid or rig_pose.look_target_uid(insert_obj.rig_pose))
                if insert_obj is not None else False
            )
            rig_rows = _pose_row_count(base_obj.rig_pose, rig_pose) + (1 if base_obj.attach_uid else 0)
            insert_rig_rows = rig_rows if insert_obj is base_obj else (
                (_pose_row_count(insert_obj.rig_pose, rig_pose) + (1 if insert_obj.attach_uid else 0))
                if insert_obj is not None else 0
            )
            if base_obj.is_plume:
                self._adds_plume = True
            if base_obj.is_fog_volume:
                self._adds_fog = True
            self._scene_updates.append(_PreparedSceneUpdate(
                uid, base_obj, is_char, has_explicit_pose, insert_obj,
                has_link, insert_has_link, rig_rows, insert_rig_rows,
            ))
        for key in rig_keys:
            uid = _uid_of(key)
            if not uid or f"scene:{uid}" in changes or uid in self._scene_deletes:
                continue
            raw_pose = changes[key]
            try:
                pose = {} if raw_pose is DELETE or raw_pose is None else rig_pose.validate(_clone_json(raw_pose))
            except (ValueError, TypeError) as exc:
                LOG.warning("collab: ignored a remote pose for %s: %s", uid, exc)
                continue
            self._rig_updates.append(_PreparedRigUpdate(
                uid, pose, bool(rig_pose.look_target_uid(pose)), _pose_row_count(pose, rig_pose),
            ))

    def _prepare_weather(self) -> None:
        fields: dict = {}
        for key, value in self.changes.items():
            if value is DELETE or value is None:
                continue
            namespace, _, ident = key.partition(":")
            if namespace == "weather" and ident in WEATHER_GROUPS:
                group = WEATHER_GROUPS[ident]
                if len(group) == 1:
                    fields[group[0]] = value
                elif isinstance(value, dict):
                    fields.update({name: value[name] for name in group if name in value})
            elif namespace == "atmo" and ident in ATMO_FIELDS:
                fields[ATMO_FIELDS[ident]] = value
        self._weather_fields = fields

    def _is_character(self, obj) -> bool:
        key = (obj.kind, obj.library_id, obj.model)
        cached = self._char_cache.get(key)
        if cached is None:
            cached = obj.is_character
            self._char_cache[key] = cached
        return cached

    def _apply_scene(self, objects: list, *, detach: bool) -> list:
        rig_pose = self._rig_pose_mod
        result = list(objects)
        op_count = len(self._scene_deletes) + len(self._scene_updates) + len(self._rig_updates)
        use_index = op_count > 4
        index = {getattr(obj, "uid", 0): i for i, obj in enumerate(result) if getattr(obj, "uid", 0)} if use_index else None

        def locate(uid: int) -> int:
            if index is not None:
                return index.get(uid, -1)
            return _find_uid_index(result, uid, self._uid_hints)

        removed: set[int] = set()
        if self._scene_deletes:
            for uid in self._scene_deletes:
                if locate(uid) >= 0:
                    removed.add(uid)

        needs_sanitize = bool(removed)
        delta_rows = 0

        for u in self._scene_updates:
            pos = locate(u.uid)
            if pos >= 0:
                existing = result[pos]
                if u.has_explicit_pose:
                    old_rows = (_pose_row_count(existing.rig_pose, rig_pose) if existing.rig_pose else 0) + (
                        1 if existing.attach_uid else 0)
                    obj = _clone_placed_object(u.base_obj) if detach else u.base_obj
                    delta_rows += u.rig_rows - old_rows
                else:
                    existing_pose = existing.rig_pose
                    if existing_pose:
                        if not u.is_character:
                            LOG.warning("collab: ignored a remote object %s: only a character model can hold a rig pose",
                                        u.uid)
                            continue
                        obj = _clone_placed_object(u.base_obj) if detach else copy.copy(u.base_obj)
                        obj.rig_pose = _clone_json(existing_pose) if detach else existing_pose
                    else:
                        obj = _clone_placed_object(u.base_obj) if detach else u.base_obj
                    delta_rows += (1 if u.base_obj.attach_uid else 0) - (1 if existing.attach_uid else 0)
                result[pos] = obj
                if u.has_link:
                    needs_sanitize = True
            else:
                if u.insert_obj is None:
                    continue
                obj = _clone_placed_object(u.insert_obj) if detach else u.insert_obj
                new_pos = len(result)
                result.append(obj)
                if index is not None:
                    index[u.uid] = new_pos
                else:
                    self._uid_hints[u.uid] = new_pos
                delta_rows += u.insert_rig_rows
                if u.insert_has_link:
                    needs_sanitize = True

        for r in self._rig_updates:
            if r.uid in removed:
                continue
            pos = locate(r.uid)
            if pos < 0:
                continue
            existing = result[pos]
            if r.pose and not self._is_character(existing):
                raise ValueError(f"Objects entry {pos} only a character model can hold a rig pose")
            old_rows = _pose_row_count(existing.rig_pose, rig_pose) if existing.rig_pose else 0
            copied = copy.copy(existing)
            copied.rig_pose = _clone_json(r.pose) if detach and r.pose else r.pose
            result[pos] = copied
            delta_rows += r.rig_rows - old_rows
            if r.has_look_target:
                needs_sanitize = True

        if removed:
            result = [obj for obj in result if getattr(obj, "uid", 0) not in removed]
            self._uid_hints.clear()

        if needs_sanitize:
            result = _sanitize_links(result)

        if self._adds_plume and sum(1 for obj in result if obj.is_plume) > self._max_plumes:
            raise ValueError(f"Objects can hold at most {self._max_plumes} volumetric plumes")
        if self._adds_fog and sum(1 for obj in result if obj.is_fog_volume) > self._max_fog_volumes:
            raise ValueError(f"Objects can hold at most {self._max_fog_volumes} localized fog volumes")
        if delta_rows > 0:
            rig_rows = sum((_pose_row_count(obj.rig_pose, rig_pose) if obj.rig_pose else 0)
                           + (1 if obj.attach_uid else 0) for obj in result)
            if rig_rows > rig_pose.MAX_WIRE_ROWS:
                raise ValueError(
                    f"Objects can store at most {rig_pose.MAX_WIRE_ROWS} pose entries across all characters")
        return result

    def _apply_weather(self, weather):
        if self._weather_memo is not None and self._weather_memo[0] is weather:
            return self._weather_memo[1]
        fields = dict(self._weather_fields or {})
        if "sky_path" in fields:
            fields["sky_path"] = _resolve_sky_path(fields["sky_path"], getattr(weather, "sky_path", "") or "")
        for name in _COLOR_FIELDS:
            if name in fields:
                fields[name] = tuple(float(c) for c in fields[name])
        if not fields:
            out = weather
        else:
            candidate = replace(weather, **fields)
            candidate.validate()
            out = candidate
        self._weather_memo = (weather, out)
        return out

    def apply(self, project, *, detach: bool = True):
        if not self.changes:
            return project
        domains = self.domains
        changes = self.changes
        updates: dict = {}
        if "scene" in domains:
            try:
                updates["objects"] = self._apply_scene(list(getattr(project, "objects", None) or ()),
                                                       detach=detach)
            except ValueError as exc:
                LOG.warning("collab: ignored remote placed objects: %s", exc)
        if "weather" in domains:
            try:
                weather = self._apply_weather(project.weather)
                if weather != project.weather:
                    updates["weather"] = weather
            except (ValueError, TypeError) as exc:
                LOG.warning("collab: ignored remote weather: %s", exc)
        if "post_fx" in domains:
            try:
                cur = getattr(project, "post_fx", None)
                if self._post_fx_memo is not None and self._post_fx_memo[0] is cur:
                    settings = self._post_fx_memo[1]
                else:
                    settings = _patch_post_fx(project, changes)
                    self._post_fx_memo = (cur, settings)
                if settings != cur:
                    updates["post_fx"] = settings
            except (ValueError, TypeError) as exc:
                LOG.warning("collab: ignored remote Post-FX: %s", exc)
        if "fx_filter" in domains:
            try:
                cur = getattr(project, "fx_filter", None)
                if self._fx_filter_memo is not None and self._fx_filter_memo[0] is cur:
                    settings = self._fx_filter_memo[1]
                else:
                    settings = _patch_fx_filter(project, changes)
                    self._fx_filter_memo = (cur, settings)
                if settings != cur:
                    updates["fx_filter"] = settings
            except (ValueError, TypeError) as exc:
                LOG.warning("collab: ignored remote FX filter: %s", exc)
        if "anim" in domains:
            items = _anim_items(getattr(project, "anim_timeline", None))
            _merge(items, changes, lambda key: _domain_of(key) == "anim")
            try:
                updates["anim_timeline"] = _anim_from_items(items)
            except (ValueError, TypeError) as exc:
                LOG.warning("collab: ignored a remote Anim timeline: %s", exc)
        if "cameras" in domains:
            items = {**_camera_items(project), **_cinema_items(project)}
            _merge(items, changes, lambda key: _domain_of(key) == "cameras")
            try:
                updates.update(_cameras_from_items(project, items))
            except (ValueError, TypeError, KeyError) as exc:
                LOG.warning("collab: ignored remote cameras: %s", exc)
            if "anim_cinema" in changes:
                updates["cinema"] = _cinema_from_items(project, items, objects=updates.get("objects"))
        if "objects" in updates:
            cinema = self._cinema_mod
            current_cinema = updates.get("cinema", getattr(project, "cinema", None))
            if isinstance(current_cinema, cinema.CinemaSettings) and (
                    current_cinema.look_at_uid or current_cinema.focus_uid):
                pruned = cinema.prune(current_cinema, updates["objects"])
                if pruned != current_cinema:
                    updates["cinema"] = pruned
        if self._warmup is not None and self._warmup != getattr(project, "warmup_seconds", None):
            updates["warmup_seconds"] = self._warmup
        return _fast_replace(project, updates) if updates else project

    def apply_for_history(self, project):
        return self.apply(project, detach=False)


def _patch_objects(objects: list, changes: Mapping, context: Mapping) -> list:
    from . import rig_pose
    from .object_model import PlacedObject
    result = list(objects)
    index = {getattr(obj, "uid", 0): i for i, obj in enumerate(result) if getattr(obj, "uid", 0)}
    scene_keys = sorted((k for k in changes if k.startswith("scene:")), key=_uid_of)
    rig_keys = [k for k in changes if k.startswith("rig:")]
    removed: set[int] = set()
    for key in scene_keys:
        uid = _uid_of(key)
        if not uid:
            continue
        value = changes[key]
        if value is DELETE or value is None:
            if uid in index:
                removed.add(uid)
            continue
        rig_key = f"rig:{uid}"
        if rig_key in changes:
            pose = changes[rig_key]
            pose = {} if pose is DELETE or pose is None else pose
        elif uid in index:
            pose = result[index[uid]].rig_pose
        else:
            pose = context.get(rig_key) or {}
        data = {**_clone_json(value), "uid": uid}
        try:
            obj = PlacedObject.from_dict(data)
            if pose:
                obj = replace(obj, rig_pose=rig_pose.validate(_clone_json(pose)))
                obj.validate()
        except (ValueError, TypeError, KeyError) as exc:
            LOG.warning("collab: ignored a remote object %s: %s", uid, exc)
            continue
        if uid in index:
            result[index[uid]] = obj
        else:
            index[uid] = len(result)
            result.append(obj)
    for key in rig_keys:
        uid = _uid_of(key)
        if not uid or f"scene:{uid}" in changes or uid not in index or uid in removed:
            continue
        pose = changes[key]
        try:
            pose = {} if pose is DELETE or pose is None else rig_pose.validate(_clone_json(pose))
        except (ValueError, TypeError) as exc:
            LOG.warning("collab: ignored a remote pose for %s: %s", uid, exc)
            continue
        result[index[uid]] = replace(result[index[uid]], rig_pose=pose)
    if removed:
        result = [obj for obj in result if getattr(obj, "uid", 0) not in removed]
    return _sanitize_links(result)


def _sanitize_links(objects: list) -> list:
    from . import rig_pose
    result = list(objects)
    uids = {getattr(obj, "uid", 0) for obj in result if getattr(obj, "uid", 0)}
    by_uid = {getattr(obj, "uid", 0): i for i, obj in enumerate(result) if getattr(obj, "uid", 0)}

    def detach(i: int) -> None:
        result[i] = replace(result[i], attach_uid=0, attach_bone="")

    for i, obj in enumerate(result):
        parent = int(getattr(obj, "attach_uid", 0) or 0)
        if parent and (parent not in uids or parent == obj.uid):
            detach(i)
    for i in range(len(result)):
        start = result[i]
        walk, steps = int(getattr(start, "attach_uid", 0) or 0), 0
        while walk and steps <= len(result):
            if walk == start.uid:
                detach(i)
                break
            parent_index = by_uid.get(walk)
            walk = int(getattr(result[parent_index], "attach_uid", 0) or 0) if parent_index is not None else 0
            steps += 1
    for i, obj in enumerate(result):
        pose = getattr(obj, "rig_pose", None)
        target = rig_pose.look_target_uid(pose)
        if target and (target == obj.uid or target not in uids):
            try:
                pose = rig_pose.with_look_target(pose, None)
            except (ValueError, TypeError):
                cleared = dict(pose)
                cleared.pop("look_target", None)
                pose = cleared
            result[i] = replace(obj, rig_pose=pose)
        if isinstance(pose, dict) and isinstance(pose.get("ik"), dict):
            ik_block = pose["ik"]
            changed = False
            next_pose = pose
            for limb_name in rig_pose.IK_LIMBS:
                entry = ik_block.get(limb_name)
                if not isinstance(entry, dict):
                    continue
                if entry.get("target_space") == "object":
                    t_uid = int(entry.get("target_space_uid", 0) or 0)
                    if not t_uid or t_uid == obj.uid or t_uid not in uids:
                        next_pose = rig_pose.with_ik_space(next_pose, limb_name, for_pole=False, space="model")
                        changed = True
                if entry.get("pole_space") == "object":
                    p_uid = int(entry.get("pole_space_uid", 0) or 0)
                    if not p_uid or p_uid == obj.uid or p_uid not in uids:
                        next_pose = rig_pose.with_ik_space(next_pose, limb_name, for_pole=True, space="model")
                        changed = True
            if changed:
                result[i] = replace(result[i], rig_pose=next_pose)
    return result


def _patch_weather(weather, changes: Mapping):
    fields: dict = {}
    for key, value in changes.items():
        if value is DELETE or value is None:
            continue
        namespace, _, ident = key.partition(":")
        if namespace == "weather" and ident in WEATHER_GROUPS:
            group = WEATHER_GROUPS[ident]
            if len(group) == 1:
                fields[group[0]] = value
            elif isinstance(value, dict):
                fields.update({name: value[name] for name in group if name in value})
        elif namespace == "atmo" and ident in ATMO_FIELDS:
            fields[ATMO_FIELDS[ident]] = value
    if "sky_path" in fields:
        fields["sky_path"] = _resolve_sky_path(fields["sky_path"], getattr(weather, "sky_path", "") or "")
    for name in _COLOR_FIELDS:
        if name in fields:
            fields[name] = tuple(float(c) for c in fields[name])
    if not fields:
        return weather
    candidate = replace(weather, **fields)
    candidate.validate()
    return candidate


def apply_flat_changes(project, changes: Mapping, context: Mapping | None = None):
    if not changes:
        return project
    return _PreparedFlatChanges(changes, context).apply(project, detach=True)


def is_shared_key(key: str) -> bool:
    return cp.is_valid_key(key) and _domain_of(key) in ("scene", "weather", "post_fx", "fx_filter",
                                                        "stage")


def shared_flat(flat: Mapping) -> dict:
    return {key: value for key, value in flat.items() if is_shared_key(key)}


def timeline_flat(project) -> dict:
    flat: dict = {}
    flat.update(_anim_items(getattr(project, "anim_timeline", None)))
    flat.update(_camera_items(project))
    flat.update(_cinema_items(project))
    return {key: value for key, value in flat.items() if cp.is_valid_key(key)}


def owned_timeline(flat: Mapping, owner: int) -> dict:
    out = {}
    for key, value in flat.items():
        parsed = cp.split_timeline_key(key)
        if parsed is not None and parsed[0] == owner:
            out[parsed[1]] = value
    return out


def timeline_to_owner(flat: Mapping, owner: int) -> dict:
    out = {}
    for key, value in flat.items():
        room_key = cp.timeline_key(owner, key)
        if room_key is not None and cp.is_valid_key(room_key):
            out[room_key] = value
    return out


def timeline_owners(flat: Mapping) -> set[int]:
    owners = set()
    for key in flat:
        owner = cp.timeline_owner(key)
        if owner:
            owners.add(owner)
    return owners


def timeline_snapshot(project) -> dict:
    from .cinema import CINEMA_DEFAULT, CinemaSettings
    out = {}
    for name in TIMELINE_FIELDS:
        value = getattr(project, name, None)
        if name == "anim_timeline":
            out[name] = copy.deepcopy(value) if isinstance(value, dict) else {}
        elif name == "cinema":
            out[name] = value if isinstance(value, CinemaSettings) else CINEMA_DEFAULT
        elif name == "active_camera_id":
            out[name] = int(value or 0)
        else:
            out[name] = list(value or ())
    return out


def timeline_fields_from_items(project, items: Mapping) -> dict:
    fields = {"anim_timeline": _anim_from_items(items)}
    fields.update(_cameras_from_items(project, items))
    fields["cinema"] = _cinema_from_items(project, items)
    return fields


def _merge(items: dict, changes: Mapping, accept: Callable[[str], bool]) -> None:
    for key, value in changes.items():
        if not accept(key):
            continue
        if value is DELETE or value is None:
            items.pop(key, None)
        else:
            items[key] = copy.deepcopy(value)


def apply_stage_state_to_project(project, state: Mapping):
    remote = _as_flat(state)
    local = project_to_flat(project)
    changes = diff_flat(local, remote)
    if "stage:meta" not in remote:
        changes.pop("stage:meta", None)
    return apply_flat_changes(project, changes, remote)


def _lan_address() -> str:
    with contextlib.suppress(OSError):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.connect(("10.255.255.255", 1))
            address = probe.getsockname()[0]
            if address and not address.startswith("0."):
                return address
    return "127.0.0.1"


def _role_text(role: Any) -> str:
    if isinstance(role, (int, float)) and not isinstance(role, bool):
        return cp.ROLE_EDITOR if int(role) == 1 else cp.ROLE_VIEWER
    return role if role in cp.ASSIGNABLE_ROLES else cp.ROLE_EDITOR


def _pose7(value: Any) -> list[float] | None:
    if value is None:
        return None
    if isinstance(value, dict):
        value = [value.get(name) for name in ("x", "y", "z", "pitch", "yaw", "roll")] + [value.get("fov", 90.0)]
    elif (isinstance(value, (list, tuple)) and len(value) == 2
          and all(isinstance(part, (list, tuple)) for part in value)):
        value = list(value[0]) + list(value[1])
    if not isinstance(value, (list, tuple)) or len(value) < 6:
        return None
    numbers = list(value[:7]) + ([90.0] if len(value) < 7 else [])
    out = []
    for number in numbers:
        if isinstance(number, bool) or not isinstance(number, (int, float)) or not math.isfinite(number):
            return None
        out.append(round(float(number), 2))
    if not 1.0 <= out[6] <= 179.0:
        out[6] = 90.0
    return out


def _lerp_angle(a: float, b: float, t: float) -> float:
    return a + math.remainder(b - a, 360.0) * t


class CollabSession:

    PRESENCE_INTERVAL_S = 1.0 / 15.0
    PUBLISH_INTERVAL_S = 1.0 / 30.0
    SYNC_INTERVAL_S = 1.0 / 15.0
    FOLLOW_INTERVAL_S = 0.2
    FOLLOW_SMOOTHING = 0.5
    DRAG_RELEASE_S = 0.6
    # A held drag lock is renewed by presence; resend it this often even while
    # the gizmo holds still, well inside the room's ``LOCK_TTL_S`` (15 s).
    DRAG_KEEPALIVE_S = 5.0
    RECONNECT_STORM_MAX = 5
    RECONNECT_STORM_WINDOW_S = 60.0
    STOP_TIMEOUT_S = 3.0
    THREAD_NAME = "dolly-collab-loop"

    def __init__(self, *, display_name: str = "Player", relay_url: str | None = None,
                 lan_port: int = cp.DEFAULT_LAN_PORT, passcode: str = "",
                 publisher: Callable[[bytes], Any] | None = None,
                 camera_getter: Callable[[], Any] | None = None,
                 camera_setter: Callable[[list[float]], Any] | None = None,
                 model_checker: Callable[[str], bool] | None = None,
                 on_project_changed: Callable[[Any, set], Any] | None = None,
                 map_getter: Callable[[], str] | None = None,
                 clock: Callable[[], float] = time.monotonic,
                 client_options: Mapping | None = None, server_options: Mapping | None = None,
                 native_follow: bool = False, mirror_timeline: bool = True):
        """``native_follow``: the game drives Follow itself from DLYPER01 (every frame),
        so the session moves the camera only for Jump, Summon and the one clean
        sync when a follow stops. Off, the session eases the camera at 5 Hz."""
        self.display_name = display_name or "Player"
        self.native_follow = bool(native_follow)
        self.mirror_timeline = bool(mirror_timeline)
        self.local_playback = {"playing": False, "playhead_s": 0.0, "loop": False, "duration_s": 0.0,
                               "clean_view": False}
        self.relay_url = relay_url or cp.relay_url()
        self.lan_port = int(lan_port)
        self.lan_host = f"127.0.0.1:{self.lan_port}"
        self.passcode = passcode or ""
        self.publisher = publisher
        self.camera_getter = camera_getter
        self.camera_setter = camera_setter
        self.model_checker = model_checker
        self.on_project_changed = on_project_changed
        self.map_getter = map_getter
        self.clock = clock
        self.client_options = dict(client_options or {})
        self.server_options = dict(server_options or {})
        self.app = None
        self._lock = threading.RLock()
        self._events: queue.SimpleQueue = queue.SimpleQueue()
        self._loop: asyncio.AbstractEventLoop | None = None
        self._thread: threading.Thread | None = None
        self._client = None
        self._server = None
        self._pump_task = None
        self._generation = 0
        self._reset_room()
        self._last_block: bytes | None = None
        self._last_block_at = -1e9
        self._uid_lane: int | None = None

    def _reset_room(self) -> None:
        self.state = cw.STATE_DISCONNECTED
        self.mode = cw.MODE_RELAY
        self.room_code = ""
        self.notice = ""
        self.warning = ""
        self.is_hosting = False
        self.peer_id = 0
        self.role: str | None = None
        self.default_role = cp.ROLE_EDITOR
        self.room_map = ""
        self.peers: list[dict] = []
        self.presence: dict[int, dict] = {}
        self.lock_info: dict = {}
        self._net_version: int = 0
        self._last_block_sig: tuple | None = None
        self._doc_post: tuple[dict, int] | None = None
        self._posted_doc_id = 0
        self._posted_version = 0
        self._doc_dirty_full = False
        self._doc_full: dict | None = None
        self._doc_delta: dict[str, Any] = {}
        self._doc_applied = 0
        self._doc_has_post = False
        self._deferred_remote: dict[str, Any] = {}
        self._loop_applied = 0
        self._last_flat: dict = {}
        self._local_batches: dict[int, set] = {}
        self._next_batch = 0
        self._pending_project = None
        self._synced_project = None
        self._synced_anim_idle: dict | None = None
        self._last_sync_at = -1e9
        self._applying_remote = False
        self.follow_peer_id = 0
        self.selected_uid = 0
        self.dragging_uid = 0
        self.activity = "Idle"
        self._drag_deadline = 0.0
        self._camera_pose: list[float] | None = None
        self._last_presence: tuple | None = None
        self._last_presence_at = -1e9
        self._follow_applied: list[float] | None = None
        self._follow_at = -1e9
        self._missing_models: list[str] = []
        self._missing_sky = ""
        self._share_url = ""
        self._own_timeline_backup: dict | None = None
        self._own_idle_backup: dict | None = None
        self._mirror_peer = 0
        self._mirror_applied: tuple | None = None
        self._mirror_idle_shown: dict | None = None
        self._mirror_snapshots: list[dict] = []
        self._mirror_suspended = 0
        self._push_seq_seen: int | None = None
        self._synced_role: str | None = None

    @property
    def connected(self) -> bool:
        return self.state == cw.STATE_CONNECTED and self._client is not None

    @property
    def active(self) -> bool:
        return self.state in (cw.STATE_CONNECTING, cw.STATE_CONNECTED)

    @property
    def is_host(self) -> bool:
        return self.connected and self.role == cp.ROLE_HOST

    def can_edit(self) -> bool:
        return self.connected and self.role in cp.WRITE_ROLES

    @property
    def mirroring_timeline(self) -> bool:
        return bool(self._mirror_peer)

    def peer_name(self, peer_id: int) -> str:
        return (self.peer(int(peer_id or 0)) or {}).get("name") or f"Peer {peer_id}"

    def mirror_peer_name(self) -> str:
        return self.peer_name(self._mirror_peer) if self._mirror_peer else ""

    def is_read_only_viewer(self) -> bool:
        return self.connected and self.role == cp.ROLE_VIEWER

    def status_text(self) -> str:
        if self.state == cw.STATE_CONNECTING:
            return "Connecting..."
        if self.state == cw.STATE_ERROR:
            return self.notice or "Connection failed."
        if not self.connected:
            return self.notice or "Not in a room."
        role = (self.role or "viewer").title()
        where = "LAN" if self.mode == cw.MODE_LAN else "Relay"
        text = f"{cp.format_room_code(self.room_code)} · {where} · {len(self.peers)} in room · You: {role}"
        if self.role == cp.ROLE_VIEWER:
            text += " (read-only)"
        return text

    def configure(self, *, display_name: str | None = None, relay_url: str | None = None,
                  lan_port: int | None = None, passcode: str | None = None) -> None:
        if display_name is not None and display_name.strip():
            self.display_name = display_name.strip()[:cp.MAX_NAME_CHARS]
        if relay_url is not None and relay_url.strip():
            self.relay_url = relay_url.strip()
        if lan_port is not None:
            self.lan_port = int(lan_port)
        if passcode is not None:
            self.passcode = passcode

    def set_display_name(self, name: str) -> str:
        clean = cp.clamp_string(name, cp.MAX_NAME_CHARS)
        clean = "".join(ch for ch in clean if ch.isprintable()).strip()
        if not clean:
            raise ValueError("Enter a display name")
        self.display_name = clean
        if self.connected:
            self._send_presence(self.clock(), force=True)
        return clean

    def set_passcode(self, passcode: str) -> None:
        text = str(passcode or "")
        if len(text) > cp.MAX_PASSCODE_CHARS:
            raise ValueError(f"A passcode holds at most {cp.MAX_PASSCODE_CHARS} characters")
        self.passcode = text

    def set_timeline_mirror(self, enabled: bool) -> None:
        self.mirror_timeline = bool(enabled)
        self._mirror_suspended = 0
        self._update_mirror()

    def set_local_playback(self, *, playing: bool, playhead_s: float, loop: bool = False,
                           duration_s: float = 0.0, clean_view: bool = False) -> None:
        def seconds(value):
            try:
                number = float(value)
            except (TypeError, ValueError):
                return 0.0
            return min(max(number, 0.0), cp.MAX_TIMELINE_SECONDS) if math.isfinite(number) else 0.0
        self.local_playback = {"playing": bool(playing), "playhead_s": seconds(playhead_s),
                               "loop": bool(loop), "duration_s": seconds(duration_s),
                               "clean_view": bool(clean_view)}

    def _ensure_loop(self) -> asyncio.AbstractEventLoop:
        if self._thread is not None and self._thread.is_alive() and self._loop is not None:
            return self._loop
        loop = asyncio.new_event_loop()
        ready = threading.Event()

        def run() -> None:
            asyncio.set_event_loop(loop)
            loop.call_soon(ready.set)
            try:
                loop.run_forever()
            finally:
                with contextlib.suppress(Exception):
                    pending = [t for t in asyncio.all_tasks(loop) if not t.done()]
                    for task in pending:
                        task.cancel()
                    if pending:
                        loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
                    loop.run_until_complete(loop.shutdown_asyncgens())
                loop.close()

        thread = threading.Thread(target=run, name=self.THREAD_NAME, daemon=True)
        thread.start()
        ready.wait(5.0)
        self._loop, self._thread = loop, thread
        return loop

    def _submit(self, coro) -> concurrent.futures.Future:
        loop = self._loop
        if loop is None or self._thread is None or not self._thread.is_alive():
            coro.close()
            future: concurrent.futures.Future = concurrent.futures.Future()
            future.set_exception(ConnectionError("Not connected to a Stage Collab room"))
            return future
        return asyncio.run_coroutine_threadsafe(coro, loop)

    def _stop_loop(self, timeout: float) -> None:
        loop, thread = self._loop, self._thread
        self._loop = self._thread = None
        if loop is not None and not loop.is_closed():
            with contextlib.suppress(RuntimeError):
                loop.call_soon_threadsafe(loop.stop)
        if thread is not None and thread is not threading.current_thread():
            thread.join(timeout)

    def host_relay(self, project=None, *, relay_url: str | None = None, passcode: str | None = None,
                   default_role: Any = cp.ROLE_EDITOR, room_code: str | None = None,
                   map_name: str = "") -> concurrent.futures.Future:
        url = relay_url or self.relay_url
        return self._start(cw.MODE_RELAY, url, room_code or cp.generate_room_code(), create=True,
                           passcode=passcode, default_role=_role_text(default_role), project=project,
                           map_name=map_name)

    def join_relay(self, room_code: str, project=None, *, relay_url: str | None = None,
                   passcode: str | None = None) -> concurrent.futures.Future:
        url = relay_url or self.relay_url
        return self._start(cw.MODE_RELAY, url, cp.normalize_room_code(room_code), create=False,
                           passcode=passcode, project=project)

    def host_lan(self, bind_host: str = "0.0.0.0", port: int | None = None, project=None, *,
                 passcode: str | None = None, default_role: Any = cp.ROLE_EDITOR,
                 room_code: str | None = None, map_name: str = "") -> concurrent.futures.Future:
        port = self.lan_port if port is None else int(port)
        return self._start(cw.MODE_LAN, None, room_code or cp.generate_room_code(), create=True,
                           passcode=passcode, default_role=_role_text(default_role), project=project,
                           map_name=map_name, serve=(bind_host, port))

    def join_lan(self, url_or_host_port: str, room_code: str | None = None, project=None, *,
                 passcode: str | None = None) -> concurrent.futures.Future:
        text = (url_or_host_port or "").strip()
        if not text:
            raise ValueError("Enter the host's address (host:port)")
        if "://" not in text:
            text = "ws://" + text
        parts = urlsplit(text)
        if parts.scheme not in ("ws", "wss") or not parts.hostname:
            raise ValueError("Enter the host's address as host:port or a ws:// URL")
        if "/room/" in parts.path:
            code = cp.normalize_room_code(parts.path.split("/room/", 1)[1].strip("/"))
        elif room_code:
            code = cp.normalize_room_code(room_code)
        else:
            raise ValueError("Enter the room code")
        port = parts.port or self.lan_port
        host = parts.hostname
        self.lan_host = f"[{host}]:{port}" if ":" in host else f"{host}:{port}"
        base = f"{parts.scheme}://{self.lan_host}"
        return self._start(cw.MODE_LAN, base, code, create=False, passcode=passcode, project=project)

    def _start(self, mode: int, url: str | None, code: str, *, create: bool, passcode: str | None,
               default_role: str | None = None, project=None, map_name: str = "",
               serve: tuple[str, int] | None = None) -> concurrent.futures.Future:
        if self.active:
            raise RuntimeError("Leave the current Stage Collab room first")
        self._restore_own_timeline()
        if self._thread is not None:
            self._stop_loop(self.STOP_TIMEOUT_S)
        with self._lock:
            self._reset_room()
            self._generation += 1
            generation = self._generation
            self.state = cw.STATE_CONNECTING
            self.mode = mode
            self.room_code = code
            self.is_hosting = create
        self.passcode = self.passcode if passcode is None else passcode
        map_name = map_name or (self.map_getter() if callable(self.map_getter) else "") or ""
        self.room_map = map_name
        if not create and self.app is not None:
            self.app._fx_solo = ""
        if project is None and self.app is not None:
            project = self.app.project
        initial = shared_flat(project_to_flat(project, map_name=map_name)) if project is not None else {}
        self._last_flat = dict(initial)
        self._synced_project = project
        self._ensure_loop()
        options = dict(self.client_options)
        return self._submit(self._connect(generation, url, code, create=create,
                                          passcode=self.passcode, default_role=default_role,
                                          map_name=map_name, seed=initial if create else None,
                                          serve=serve, options=options))

    def _current(self, generation: int) -> bool:
        with self._lock:
            return generation == self._generation

    async def _connect(self, generation: int, url: str | None, code: str, *, create: bool, passcode: str,
                       default_role: str | None, map_name: str, seed: dict | None,
                       serve: tuple[str, int] | None, options: dict) -> dict:
        from .collab_ws import CollabLanServer, CollabWsClient
        server = client = None
        cancelled = ConnectionError("Stage Collab join was cancelled")
        try:
            if serve is not None:
                server = CollabLanServer(serve[0], serve[1], **self.server_options)
                await server.start()
                public = server.host if server.host not in ("0.0.0.0", "", "::") else _lan_address()
                with self._lock:
                    if generation != self._generation:
                        raise cancelled
                    self._server = server
                    url = server.url
                    self._share_url = f"ws://{public}:{server.port}/room/{code}"
                    self.lan_host = f"{public}:{server.port}"
            client = CollabWsClient(url, code, name=self.display_name, passcode=passcode or None, create=create,
                                    map_name=map_name, default_role=default_role if create else None,
                                    **options)
            welcome = await client.connect()
            if not self._current(generation):
                raise cancelled
            if create and seed:
                await client.update_stage(seed)
                if not self._current(generation):
                    raise cancelled
            with self._lock:
                if generation != self._generation:
                    raise cancelled
                self._client = client
                self._room_from_client(client)
                self.room_map = client.room_map or map_name
                self._post_doc(client)
                self._pump_task = asyncio.create_task(self._pump(client, generation), name="collab-pump")
                self.state = cw.STATE_CONNECTED
                self.notice = ("Hosting " if create else "Joined ") + cp.format_room_code(code)
                self._events.put(("connected", self.peer_id))
            return welcome
        except BaseException as exc:
            with self._lock:
                current = generation == self._generation
                if self._client is client and client is not None:
                    self._client = None
                if self._server is server and server is not None:
                    self._server = None
                if current:
                    self.state = cw.STATE_ERROR
                    self.notice = _error_text(exc)
                    self._events.put(("failed", self.notice))
            if client is not None:
                with contextlib.suppress(Exception):
                    await client.close()
            if server is not None:
                with contextlib.suppress(Exception):
                    await server.stop()
            raise

    def _room_from_client(self, client) -> None:
        with self._lock:
            self.peer_id = client.peer_id or 0
            self.role = client.role
            self.default_role = client.default_role or cp.ROLE_EDITOR
            self.peers = [dict(p) for p in client.peers]
            self.lock_info = copy.deepcopy(client.lock_info)
            live = {p.get("peer_id") for p in self.peers}
            self.presence = {pid: info for pid, info in self.presence.items() if pid in live}
            for peer in self.peers:
                pid = peer.get("peer_id")
                if pid != self.peer_id and pid not in self.presence:
                    self.presence[pid] = {"pose": None, "selected_uid": peer.get("selected_uid", 0),
                                          "dragging_uid": peer.get("dragging_uid", 0),
                                          "follow_peer_id": peer.get("follow_peer_id", 0),
                                          "activity": peer.get("activity", "")}
            self._net_version += 1

    def _post_doc(self, client) -> None:
        doc = client.document
        if isinstance(doc, CollabDocument):
            doc_id = id(doc)
            changed = doc.changed_keys_since(self._posted_version) if doc_id == self._posted_doc_id else None
            if changed is None:
                flat = doc.flat_map()
                with self._lock:
                    self._doc_dirty_full = True
                    self._doc_full = flat
                    self._doc_delta.clear()
                    self._doc_applied = self._loop_applied
                    self._doc_has_post = True
                self._posted_doc_id = doc_id
                self._posted_version = doc.version
                return
            if changed:
                delta: dict[str, Any] = {}
                for key in changed:
                    op = doc.entry(key)
                    delta[key] = DELETE if (op is None or op.deleted) else _clone_json(op.value)
                with self._lock:
                    if self._doc_dirty_full and self._doc_full is not None:
                        for key, val in delta.items():
                            if val is DELETE:
                                self._doc_full.pop(key, None)
                            else:
                                self._doc_full[key] = val
                    else:
                        self._doc_delta.update(delta)
                    self._doc_applied = self._loop_applied
                    self._doc_has_post = True
                self._posted_version = doc.version
                return
            with self._lock:
                if self._loop_applied > self._doc_applied:
                    self._doc_applied = self._loop_applied
                    self._doc_has_post = True
            return
        flat = doc.flat_map()
        with self._lock:
            self._doc_dirty_full = True
            self._doc_full = flat
            self._doc_delta.clear()
            self._doc_applied = self._loop_applied
            self._doc_has_post = True

    async def _pump(self, client, generation: int) -> None:
        reconnect_times: list[float] = []
        while True:
            try:
                message = await client.recv()
            except asyncio.CancelledError:
                return
            if generation != self._generation:
                return
            kind = message.get("t")
            if kind in (cp.T_OP, cp.T_SNAPSHOT, cp.T_PONG, cp.T_ERR, cp.T_WELCOME):
                self._post_doc(client)
            if kind == cp.T_PRESENCE:
                pid = cp.parse_uid(message.get("from"))
                if pid:
                    with self._lock:
                        self.presence[pid] = {
                            "pose": _pose7(message.get("pose")),
                            "selected_uid": cp.parse_uid(message.get("selected_uid")),
                            "dragging_uid": cp.parse_uid(message.get("dragging_uid")),
                            "follow_peer_id": cp.parse_uid(message.get("follow_peer_id")),
                            "activity": cp.clamp_string(message.get("activity"), cp.MAX_ACTIVITY_CHARS),
                            "playhead_s": cp.clamp_seconds(message.get("playhead_s")) or 0.0,
                            "duration_s": cp.clamp_seconds(message.get("duration_s")) or 0.0,
                            "playing": message.get("playing") is True,
                            "loop": message.get("loop") is True,
                            "clean_view": message.get("clean_view") is True,
                        }
                        self._net_version += 1
            elif kind in (cp.T_PEERS, cp.T_LOCKS, cp.T_WELCOME):
                self._room_from_client(client)
                if kind == cp.T_PEERS:
                    self._events.put(("peers", None))
            elif kind == cp.T_SUMMON:
                self._events.put(("summon", {"pose": _pose7(message.get("pose")),
                                             "name": message.get("name", ""), "from": message.get("from")}))
            elif kind == cp.T_ERR:
                self._events.put(("error", {"code": message.get("code", ""), "msg": message.get("msg", "")}))
            elif kind == "closed":
                if generation != self._generation:
                    return
                if client.kicked is not None:
                    self._events.put(("ended", "The host removed you from the room."))
                    return
                if message.get("code") in (cp.CLOSE_NORMAL, cp.CLOSE_GOING_AWAY):
                    self._events.put(("ended", "The room closed."))
                    return
                now = self.clock()
                cutoff = now - self.RECONNECT_STORM_WINDOW_S
                reconnect_times = [t for t in reconnect_times if t >= cutoff]
                if len(reconnect_times) >= self.RECONNECT_STORM_MAX:
                    self._events.put(("ended", "Disconnected: room connection kept dropping."))
                    return
                reconnect_times.append(now)
                try:
                    await client.reconnect(attempts=3)
                    if not self._current(generation):
                        return
                    self._room_from_client(client)
                    self._post_doc(client)
                    self._events.put(("reconnect", client.peer_id or 0))
                    continue
                except Exception as exc:  # noqa: BLE001 - reported to the user
                    self._events.put(("ended", "Lost the room: " + _error_text(exc)))
                    return

    @staticmethod
    async def _teardown(task, client, server) -> None:
        if task is not None:
            task.cancel()
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await task
        if client is not None:
            with contextlib.suppress(Exception):
                await asyncio.wait_for(client.close(cp.CLOSE_NORMAL, "left"), 2.0)
        if server is not None:
            with contextlib.suppress(Exception):
                await asyncio.wait_for(server.stop(), 3.0)

    def leave(self, *, wait: bool = True, timeout: float | None = None, notice: str = "Left the room.") -> None:
        timeout = self.STOP_TIMEOUT_S if timeout is None else timeout
        with self._lock:
            self._generation += 1
            task, client, server = self._pump_task, self._client, self._server
            self._pump_task = self._client = self._server = None
        loop, thread = self._loop, self._thread
        if loop is not None and thread is not None and thread.is_alive():
            future = self._submit(self._teardown(task, client, server))
            if wait:
                with contextlib.suppress(Exception):
                    future.result(timeout)
                self._stop_loop(timeout)
            else:
                def stop(_future, loop=loop) -> None:
                    if not loop.is_closed():
                        with contextlib.suppress(RuntimeError):
                            loop.call_soon_threadsafe(loop.stop)
                future.add_done_callback(stop)
                self._loop = self._thread = None
        self._set_uid_lane(None)
        self._restore_own_timeline()
        was = self.state
        with self._lock:
            self._reset_room()
            self.notice = notice if was != cw.STATE_DISCONNECTED else ""
        self._publish_block(self.clock(), force=True)

    def shutdown(self) -> None:
        self.leave(wait=True, timeout=2.0, notice="")

    def _own_timeline_project(self, project):
        if self._mirror_peer and self._own_timeline_backup is not None:
            return replace(project, **self._own_timeline_backup)
        return project

    def _own_idle_meta(self) -> dict | None:
        raw = (self._own_idle_backup if self._mirror_peer and self._own_idle_backup is not None
               else getattr(self.app, "_anim_idle", None) if self.app is not None else None)
        if not isinstance(raw, dict) or not raw:
            return None
        from . import anim_timeline
        try:
            duration, loop = anim_timeline.idle_settings(raw)
        except (TypeError, ValueError):
            return None
        return {"duration_s": duration, "loop": bool(loop)}

    def _local_flat(self, project) -> dict:
        meta = dict(self._last_flat.get("stage:meta") or {})
        flat = shared_flat(project_to_flat(project, map_name=meta.get("map_name", ""),
                                           map_events_paused=bool(meta.get("map_events_paused", False))))
        if self.peer_id:
            own = timeline_flat(self._own_timeline_project(project))
            if "anim_meta" not in own:
                idle = self._own_idle_meta()
                if idle is not None:
                    own["anim_meta"] = idle
            flat.update(timeline_to_owner(own, self.peer_id))
        for key, value in self._last_flat.items():
            if key not in flat and not is_shared_key(key) and cp.timeline_owner(key) != self.peer_id:
                flat[key] = value
        if (self._missing_sky and flat.get("atmo:sky_path") == ""
                and self._last_flat.get("atmo:sky_path") == self._missing_sky):
            flat["atmo:sky_path"] = self._missing_sky
        if self.is_host:
            local_map = self.map_getter() if callable(self.map_getter) else ""
            if local_map:
                flat["stage:meta"]["map_name"] = local_map
        return flat

    def sync_local_project(self, project, *, force: bool = False) -> None:
        if self._applying_remote or not self.connected or project is None:
            return
        self._pending_project = project
        if force or self.clock() - self._last_sync_at >= self.SYNC_INTERVAL_S:
            self._flush_local()

    def _flush_local(self) -> None:
        project, self._pending_project = self._pending_project, None
        if project is None or not self.connected:
            return
        self._last_sync_at = self.clock()
        self._synced_project = project
        self._synced_anim_idle = self._own_idle_meta()
        changes = {key: value for key, value in diff_flat(self._last_flat, self._local_flat(project)).items()
                   if cp.may_write_key(key, self.peer_id, self.role)}
        if not changes:
            return
        if not self.can_edit():
            shared = {key: value for key, value in changes.items() if not cp.timeline_owner(key)}
            if not shared:
                return
            self.notice = "Read-only: you are a Viewer in this room."
            revert = {key: self._last_flat.get(key, DELETE) for key in shared}
            self._apply_to_app(revert, self._last_flat)
            return
        locked = self._locked_keys(changes)
        if locked:
            owner = self.lock_owner_name(_uid_of(next(iter(locked))))
            self.notice = f"Locked: {owner} is moving that object."
            revert = {key: self._last_flat.get(key, DELETE) for key in locked}
            for key in locked:
                changes.pop(key)
            self._apply_to_app(revert, self._last_flat)
            if not changes:
                return
        self._send_changes(changes)

    def _send_changes(self, changes: Mapping) -> None:
        changes = dict(changes)
        self._next_batch += 1
        batch = self._next_batch
        self._local_batches[batch] = set(changes)
        for key, value in changes.items():
            if value is DELETE:
                self._last_flat.pop(key, None)
            else:
                self._last_flat[key] = value
        self._submit(self._send_local(batch, changes))

    def _locked_keys(self, changes: Mapping) -> set:
        if self.is_host:
            return set()
        keys = set()
        for key in changes:
            uid = cp.lock_uid_for_key(key)
            if uid and self.locked_by_other(uid):
                keys.add(key)
        return keys

    async def _send_local(self, batch: int, changes: Mapping) -> None:
        client = self._client
        try:
            if client is None or not client.can_edit:
                return
            ops = []
            for key, value in changes.items():
                try:
                    ops.append(client.document.local_delete(key) if value is DELETE
                               else client.document.local_set(key, value))
                except (ValueError, TypeError) as exc:
                    LOG.warning("collab: could not send %s: %s", key, exc)
            self._loop_applied = max(self._loop_applied, batch)
            self._post_doc(client)
            if ops:
                await client.send_ops(ops)
        except Exception as exc:  # noqa: BLE001 - surfaced as a notice
            self._events.put(("error", {"code": "send", "msg": _error_text(exc)}))
        finally:
            self._loop_applied = max(self._loop_applied, batch)
            if client is not None:
                self._post_doc(client)

    def _apply_remote(self) -> None:
        with self._lock:
            if not self._doc_has_post:
                return
            dirty_full = self._doc_dirty_full
            full_flat = self._doc_full
            delta = self._doc_delta
            applied = self._doc_applied
            self._doc_dirty_full = False
            self._doc_full = None
            self._doc_delta = {}
            self._doc_has_post = False
        for batch in [b for b in self._local_batches if b <= applied]:
            del self._local_batches[batch]
        inflight = set().union(*self._local_batches.values()) if self._local_batches else set()
        if dirty_full:
            self._deferred_remote.clear()
            remote = {key: value for key, value in (full_flat or {}).items()
                      if cp.is_valid_key(key) and _domain_of(key) not in TIMELINE_DOMAINS}
            if self._push_seq_seen is None:
                self._push_seq_seen = _push_seq(remote.get(TIMELINE_PUSH_KEY))
            for key in inflight:
                if cp.is_valid_key(key) and _domain_of(key) not in TIMELINE_DOMAINS:
                    self._deferred_remote[key] = remote.get(key, DELETE)
            changes = {key: value for key, value in diff_flat(self._last_flat, remote).items() if key not in inflight}
            if not changes:
                return
            for key, value in changes.items():
                if value is DELETE:
                    self._last_flat.pop(key, None)
                else:
                    self._last_flat[key] = value
            meta = remote.get("stage:meta")
            if isinstance(meta, dict):
                self.room_map = str(meta.get("map_name") or self.room_map)
        else:
            effective: dict[str, Any] = {}
            if self._deferred_remote:
                for key in list(self._deferred_remote):
                    if key not in inflight:
                        effective[key] = self._deferred_remote.pop(key)
            for key, value in delta.items():
                if not cp.is_valid_key(key) or _domain_of(key) in TIMELINE_DOMAINS:
                    continue
                if key in inflight:
                    self._deferred_remote[key] = value
                    continue
                effective[key] = value
            if not effective:
                return
            if self._push_seq_seen is None:
                self._push_seq_seen = _push_seq(self._last_flat.get(TIMELINE_PUSH_KEY))
            changes = {}
            for key, value in effective.items():
                if value is DELETE:
                    if key in self._last_flat:
                        changes[key] = DELETE
                        self._last_flat.pop(key, None)
                else:
                    old = self._last_flat.get(key, _MISSING)
                    if old is _MISSING or old != value:
                        changes[key] = value
                        self._last_flat[key] = value
            if not changes:
                return
            meta = changes.get("stage:meta")
            if isinstance(meta, dict):
                self.room_map = str(meta.get("map_name") or self.room_map)
        self._check_models(changes)
        self._apply_to_app(changes, self._last_flat)
        self._check_sky(changes)
        if self._mirror_peer and any(cp.timeline_owner(key) == self._mirror_peer for key in changes):
            self._apply_mirror()
        if TIMELINE_PUSH_KEY in changes:
            self._on_timeline_push(changes[TIMELINE_PUSH_KEY])

    def _apply_to_app(self, changes: Mapping, context: Mapping) -> None:
        """Patch room-keyed ``changes`` into ``app.project`` and every Undo state.

        Shared keys always apply; this user's own ``tl:<peer id>:*`` keys apply
        as the project's timeline (into the kept timeline while mirroring a
        followed peer); other peers' timelines never touch the project.
        """
        app = self.app
        if app is None or not changes:
            return
        shared = {key: value for key, value in changes.items() if is_shared_key(key)}
        mine = owned_timeline(changes, self.peer_id) if self.peer_id else {}
        if not shared and not mine:
            return
        history_changes = {**shared, **mine}
        app_changes = shared if self._mirror_peer else history_changes
        self._applying_remote = True
        try:
            if self._mirror_peer and mine and self._own_timeline_backup is not None:
                kept = apply_flat_changes(replace(app.project, **self._own_timeline_backup), mine, context)
                self._own_timeline_backup = timeline_snapshot(kept)
            history_patch = _PreparedFlatChanges(history_changes, context)
            app_patch = history_patch if app_changes is history_changes else _PreparedFlatChanges(app_changes, context)
            project = app_patch.apply(app.project, detach=True)
            domains = app_patch.domains
            history = getattr(app, "shot_history", None)
            if history is not None and hasattr(history, "rebase"):
                history.rebase(history_patch.apply_for_history,
                               advance_revision="cameras" in history_patch.domains)
            if not app_changes:
                return
            app.project = project
            self._synced_project = project
            if hasattr(app, "dirty"):
                app.dirty = True
            if callable(self.on_project_changed):
                self.on_project_changed(project, domains)
        except Exception:  # noqa: BLE001 - a bad remote value must never take the UI down
            LOG.exception("collab: could not apply a remote Stage edit")
        finally:
            self._applying_remote = False

    def _check_models(self, changes: Mapping) -> None:
        if not callable(self.model_checker):
            return
        missing = []
        for key, value in changes.items():
            if not key.startswith("scene:") or not isinstance(value, dict):
                continue
            model = value.get("model") or ""
            if not model:
                continue
            try:
                ok = bool(self.model_checker(model))
            except Exception:  # noqa: BLE001 - an unreadable catalog is not a missing model
                ok = True
            if not ok:
                missing.append(model.replace("\\", "/").rsplit("/", 1)[-1])
        if missing:
            for name in missing:
                if name not in self._missing_models:
                    self._missing_models.append(name)
            shown = ", ".join(self._missing_models[:2])
            extra = len(self._missing_models) - 2
            self.warning = f"Missing custom model: {shown}" + (f" (+{extra})" if extra > 0 else "")

    def _check_sky(self, changes: Mapping) -> None:
        if "atmo:sky_path" not in changes:
            return
        name = changes["atmo:sky_path"]
        name = name if isinstance(name, str) else ""
        weather = getattr(getattr(self.app, "project", None), "weather", None)
        local = getattr(weather, "sky_path", "") or ""
        self._missing_sky = name if name and not local else ""
        if self._missing_sky:
            self.warning = f"Missing custom sky: {sky_share_name(name)} (the map's sky shows here)"
        elif self.warning.startswith("Missing custom sky"):
            self.warning = ""

    def set_selected(self, uid: int) -> None:
        self.selected_uid = int(uid or 0)

    def set_activity(self, text: str) -> None:
        self.activity = cp.clamp_string(text, cp.MAX_ACTIVITY_CHARS) or "Idle"

    def set_camera_pose(self, pose: Any) -> None:
        pose = _pose7(pose)
        if pose is not None:
            self._camera_pose = pose

    def _send_presence(self, now: float, *, force: bool = False) -> None:
        if not self.connected:
            return
        following = bool(self.follow_peer_id)
        if not following and callable(self.camera_getter):
            with contextlib.suppress(Exception):
                self.set_camera_pose(self.camera_getter())
        send_pose = None if following else self._camera_pose
        playback = ({"playing": False, "playhead_s": 0.0, "loop": False, "duration_s": 0.0, "clean_view": False}
                    if self._mirror_peer else self.local_playback)
        signature = (tuple(send_pose) if send_pose else None, self.selected_uid,
                     self.dragging_uid, self.follow_peer_id, self.activity, self.display_name,
                     playback["playing"], round(playback["playhead_s"], 3), playback["loop"],
                     round(playback["duration_s"], 3), bool(playback.get("clean_view")))
        keepalive = bool(self.dragging_uid) and now - self._last_presence_at >= self.DRAG_KEEPALIVE_S
        if signature == self._last_presence and not force and not keepalive:
            return   # holding still: nothing goes out (a held drag lock is renewed every few seconds)
        if now - self._last_presence_at < self.PRESENCE_INTERVAL_S and not force:
            return
        self._last_presence, self._last_presence_at = signature, now
        client = self._client
        if client is None:
            return
        self._submit(client.presence(pose=send_pose, selected_uid=self.selected_uid,
                                     dragging_uid=self.dragging_uid, follow_peer_id=self.follow_peer_id,
                                     activity=self.activity, playhead_s=playback["playhead_s"],
                                     duration_s=playback["duration_s"], playing=playback["playing"],
                                     loop=playback["loop"], clean_view=bool(playback.get("clean_view")),
                                     name=self.display_name))

    # -- locks ---------------------------------------------------------------------------
    def _lock_entry(self, uid: int):
        with self._lock:
            info = self.lock_info.get(str(uid)) or self.lock_info.get(uid)
            return dict(info) if isinstance(info, dict) else None

    def lock_owner(self, uid: int) -> int:
        info = self._lock_entry(uid)
        return int(info.get("peer_id", 0) or 0) if info else 0

    def lock_owner_name(self, uid: int) -> str:
        info = self._lock_entry(uid)
        return (info.get("name") if info else "") or "Someone"

    def locked_by_other(self, uid: int) -> bool:
        owner = self.lock_owner(uid)
        with self._lock:
            mine = self.peer_id
        return bool(owner) and owner != mine

    def locked_uids_by_others(self) -> set[int]:
        """Every object uid another peer holds a lock on."""
        with self._lock:
            locks = dict(self.lock_info)
            mine = self.peer_id
        held = set()
        for uid, info in locks.items():
            owner = int(info.get("peer_id", 0) or 0) if isinstance(info, dict) else 0
            if owner and owner != mine:
                with contextlib.suppress(TypeError, ValueError):
                    held.add(int(uid))
        return held

    def acquire_lock(self, uid: int, label: str = "") -> concurrent.futures.Future:
        uid = int(uid)
        if not self.can_edit():
            raise PermissionError("Viewers cannot move objects")
        if self.locked_by_other(uid) and not self.is_host:
            raise PermissionError(f"Locked by {self.lock_owner_name(uid)}")
        self.dragging_uid = uid
        self.selected_uid = uid
        self.activity = f"Moving {label}" if label else f"Moving object {uid}"
        self._drag_deadline = 0.0
        future = self._submit(self._client.lock(uid))
        self._send_presence(self.clock(), force=True)
        return future

    def release_lock(self, uid: int | None = None) -> concurrent.futures.Future | None:
        uid = int(uid or self.dragging_uid or 0)
        if not uid:
            return None
        if self.dragging_uid == uid:
            self.dragging_uid = 0
            self.activity = "Idle"
        self._drag_deadline = 0.0
        future = self._submit(self._client.unlock(uid)) if self._client is not None else None
        self._send_presence(self.clock(), force=True)
        return future

    def note_drag(self, uid: int, label: str = "") -> None:
        """A live gizmo drag step on ``uid``: hold its lock until the drag goes quiet."""
        if not uid or not self.can_edit():
            return
        if self.dragging_uid != uid:
            if self.dragging_uid:
                self.release_lock(self.dragging_uid)
            with contextlib.suppress(PermissionError):
                self.acquire_lock(uid, label)
        self._drag_deadline = self.clock() + self.DRAG_RELEASE_S

    def _expire_drag(self, now: float) -> None:
        if self.dragging_uid and self._drag_deadline and now >= self._drag_deadline:
            self.release_lock(self.dragging_uid)

    def _require_host(self) -> None:
        if not self.is_host:
            raise PermissionError("Only the room's host can do that")

    def set_peer_role(self, peer_id: int, role: Any) -> concurrent.futures.Future:
        self._require_host()
        return self._submit(self._client.set_role(int(peer_id), _role_text(role)))

    def set_workshop_mode(self, default_role: Any, apply_to_existing: bool = True) -> concurrent.futures.Future:
        self._require_host()
        return self._submit(self._client.workshop(_role_text(default_role),
                                                  apply_to_existing=bool(apply_to_existing)))

    def kick_peer(self, peer_id: int, reason: str = "") -> concurrent.futures.Future:
        self._require_host()
        return self._submit(self._client.kick(int(peer_id), reason))

    def summon_all(self, pose: Any = None) -> concurrent.futures.Future:
        self._require_host()
        if pose is None and callable(self.camera_getter):
            with contextlib.suppress(Exception):
                self.set_camera_pose(self.camera_getter())
        pose = _pose7(pose) if pose is not None else self._camera_pose
        if pose is None:
            raise ValueError("Move the camera first; there is no view to summon everyone to")
        return self._submit(self._client.summon(pose))

    def peer(self, peer_id: int) -> dict | None:
        with self._lock:
            return next((dict(p) for p in self.peers if p.get("peer_id") == peer_id), None)

    def peer_pose(self, peer_id: int) -> list[float] | None:
        with self._lock:
            info = self.presence.get(int(peer_id)) or {}
            pose = info.get("pose")
            return list(pose) if pose else None

    def jump_to_peer(self, peer_id: int) -> list[float]:
        pose = self.peer_pose(peer_id)
        if pose is None:
            raise ValueError("That collaborator has not shared a camera yet")
        self._move_camera(pose, force=True)
        name = (self.peer(peer_id) or {}).get("name") or f"Peer {peer_id}"
        self.notice = f"Jumped to {name}'s view."
        return pose

    def _follow_creates_cycle(self, target_peer_id: int) -> bool:
        if not target_peer_id or not self.peer_id:
            return False
        with self._lock:
            follows = {pid: int((info or {}).get("follow_peer_id") or 0)
                       for pid, info in self.presence.items()}
        cursor = int(target_peer_id)
        visited: set[int] = set()
        while cursor and cursor not in visited:
            if cursor == self.peer_id:
                return True
            visited.add(cursor)
            cursor = follows.get(cursor, 0)
        return False

    def follow(self, peer_id: int) -> None:
        peer_id = int(peer_id or 0)
        if peer_id and peer_id == self.peer_id:
            raise ValueError("You cannot follow yourself")
        if peer_id and self.peer(peer_id) is None:
            raise ValueError("That collaborator is no longer in the room")
        if peer_id and self._follow_creates_cycle(peer_id):
            name = (self.peer(peer_id) or {}).get("name") or f"Peer {peer_id}"
            raise ValueError(f"{name} is already following you")
        self.follow_peer_id = peer_id
        self._follow_applied = None
        self._follow_at = -1e9
        self._mirror_suspended = 0
        name = (self.peer(peer_id) or {}).get("name") if peer_id else ""
        self._update_mirror()
        if peer_id:
            self.notice = f"Following {name}" + (" (viewing their timeline)." if self._mirror_peer else ".")
        else:
            self.notice = "Stopped following."

    def _move_camera(self, pose: list[float], *, force: bool = False) -> None:
        self._camera_pose = list(pose)
        if not callable(self.camera_setter):
            return
        if force:
            try:
                self.camera_setter(list(pose), force=True)
                return
            except TypeError:
                pass
        self.camera_setter(list(pose))

    def _follow_tick(self, now: float) -> None:
        if not self.follow_peer_id:
            return
        if self.peer(self.follow_peer_id) is None:
            self.follow_peer_id = 0
            self.notice = "The collaborator you followed left."
            return
        if self._follow_creates_cycle(self.follow_peer_id):
            name = (self.peer(self.follow_peer_id) or {}).get("name") or f"Peer {self.follow_peer_id}"
            self.follow_peer_id = 0
            self._follow_applied = None
            self._mirror_suspended = 0
            self.notice = f"Stopped following {name} because they are following you."
            return
        if self.native_follow:
            return   # the game follows from DLYPER01 every frame; no 5 Hz teleports
        target = self.peer_pose(self.follow_peer_id)
        if target is None or now - self._follow_at < self.FOLLOW_INTERVAL_S:
            return
        current = self._follow_applied or self._camera_pose or target
        if current == target:
            return
        t = self.FOLLOW_SMOOTHING
        smoothed = [current[i] + (target[i] - current[i]) * t for i in range(3)]
        smoothed += [_lerp_angle(current[i], target[i], t) for i in range(3, 6)]
        smoothed.append(current[6] + (target[6] - current[6]) * t)
        final = all(abs(smoothed[i] - target[i]) < 0.5 for i in range(7))
        if final:
            smoothed = list(target)
        smoothed = [round(v, 2) for v in smoothed]
        self._follow_applied = smoothed
        self._follow_at = now
        with contextlib.suppress(Exception):
            self._move_camera(smoothed, force=final)

    def _notify_timeline(self, project) -> None:
        app = self.app
        app.project = project
        self._synced_project = project
        if callable(self.on_project_changed):
            self._applying_remote = True
            try:
                self.on_project_changed(project, {"anim", "cameras"})
            except Exception:  # noqa: BLE001 - a refresh failure must never take the UI down
                LOG.exception("collab: could not refresh after a timeline change")
            finally:
                self._applying_remote = False

    def _mirror_target(self) -> int:
        if not (self.connected and self.mirror_timeline and self.follow_peer_id):
            return 0
        if self._mirror_suspended == self.follow_peer_id or self.peer(self.follow_peer_id) is None:
            return 0
        return self.follow_peer_id

    def _peer_idle_meta(self, peer_id: int, items: Mapping) -> dict | None:
        from . import anim_timeline
        meta = items.get("anim_meta")
        if isinstance(meta, dict):
            try:
                duration, loop = anim_timeline.idle_settings(meta)
                return {"duration_s": duration, "loop": bool(loop)}
            except (TypeError, ValueError):
                pass
        with self._lock:
            info = dict(self.presence.get(int(peer_id)) or {})
        dur = cp.clamp_seconds(info.get("duration_s"))
        if dur and dur >= anim_timeline.DURATION_MIN:
            try:
                duration, loop = anim_timeline.idle_settings(
                    {"duration_s": min(dur, anim_timeline.DURATION_MAX), "loop": bool(info.get("loop", True))})
                return {"duration_s": duration, "loop": bool(loop)}
            except (TypeError, ValueError):
                pass
        return None

    def _update_mirror(self) -> None:
        target = self._mirror_target() if self.app is not None else 0
        if target == self._mirror_peer:
            if target and self._mirror_applied is not None:
                items = owned_timeline(self._last_flat, target)
                want_idle = self._peer_idle_meta(target, items)
                if self._mirror_fields() != self._mirror_applied or want_idle != self._mirror_idle_shown:
                    self._apply_mirror()
            return
        if self._mirror_peer:
            self._restore_own_timeline()
        if target and getattr(self.app, "project", None) is not None:
            self._own_timeline_backup = timeline_snapshot(self.app.project)
            raw_idle = getattr(self.app, "_anim_idle", None)
            self._own_idle_backup = dict(raw_idle) if isinstance(raw_idle, dict) else None
            self._mirror_peer = target
            self._mirror_snapshots = []
            self._apply_mirror()

    def _mirror_fields(self) -> tuple:
        project = getattr(self.app, "project", None)
        return tuple(id(getattr(project, name, None)) for name in TIMELINE_FIELDS[:-1])

    def _apply_mirror(self) -> None:
        app = self.app
        if app is None or not self._mirror_peer:
            return
        items = owned_timeline(self._last_flat, self._mirror_peer)
        try:
            fields = timeline_fields_from_items(app.project, items)
        except (ValueError, TypeError, KeyError) as exc:
            LOG.warning("collab: could not show %s's timeline: %s", self.mirror_peer_name(), exc)
            return
        mirrored_idle = self._peer_idle_meta(self._mirror_peer, items)
        if not fields.get("anim_timeline"):
            app._anim_idle = dict(mirrored_idle) if mirrored_idle is not None else None
        self._mirror_idle_shown = mirrored_idle
        project = replace(app.project, **fields)
        snapshot = timeline_snapshot(project)
        if snapshot not in self._mirror_snapshots:
            self._mirror_snapshots = (self._mirror_snapshots + [snapshot])[-32:]
        self._notify_timeline(project)
        self._mirror_applied = self._mirror_fields()

    def _restore_own_timeline(self) -> None:
        backup, idle_backup, mirrors = self._own_timeline_backup, self._own_idle_backup, self._mirror_snapshots
        self._mirror_peer = 0
        self._own_timeline_backup = None
        self._own_idle_backup = None
        self._mirror_applied = None
        self._mirror_idle_shown = None
        self._mirror_snapshots = []
        app = self.app
        if backup is None or app is None or getattr(app, "project", None) is None:
            return
        app._anim_idle = dict(idle_backup) if isinstance(idle_backup, dict) else None
        history = getattr(app, "shot_history", None)
        if mirrors and history is not None and hasattr(history, "rebase"):
            def own(state):
                return replace(state, **backup) if timeline_snapshot(state) in mirrors else state
            with contextlib.suppress(Exception):
                history.rebase(own)
        self._notify_timeline(replace(app.project, **backup))

    def copy_peer_timeline(self, peer_id: int, *, notice: str | None = None) -> None:
        peer_id = int(peer_id or 0)
        app = self.app
        if not self.connected or app is None:
            raise ConnectionError("Not connected to a Stage Collab room")
        if not self.can_edit():
            raise PermissionError("Read-only: Viewers cannot change their timeline in this room")
        if not peer_id or peer_id == self.peer_id:
            raise ValueError("Pick another collaborator's timeline to copy")
        items = owned_timeline(self._last_flat, peer_id)
        if not items:
            raise ValueError(f"{self.peer_name(peer_id)} has no timeline to copy yet")
        if self._mirror_peer:
            self._mirror_suspended = self.follow_peer_id
            self._restore_own_timeline()
        fields = timeline_fields_from_items(app.project, items)
        if not fields.get("anim_timeline"):
            copied_idle = self._peer_idle_meta(peer_id, items)
            if copied_idle is not None:
                app._anim_idle = dict(copied_idle)
        project = replace(app.project, **fields)
        history = getattr(app, "shot_history", None)
        if history is not None and hasattr(history, "record"):
            history.record(project)
        if hasattr(app, "dirty"):
            app.dirty = True
        self._notify_timeline(project)
        self.sync_local_project(project, force=True)
        self.notice = notice or f"Copied {self.peer_name(peer_id)}'s timeline into yours."

    def push_timeline_to_room(self) -> concurrent.futures.Future | None:
        self._require_host()
        if self.app is not None and getattr(self.app, "project", None) is not None:
            self._pending_project = self.app.project
            self._flush_local()
        if not owned_timeline(self._last_flat, self.peer_id):
            raise ValueError("Your timeline is empty; there is nothing to push")
        seq = max(_push_seq(self._last_flat.get(TIMELINE_PUSH_KEY)), self._push_seq_seen or 0) + 1
        self._push_seq_seen = seq
        self._send_changes({TIMELINE_PUSH_KEY: {"from_peer_id": self.peer_id, "seq": seq}})
        self.notice = "Pushed your timeline to everyone in the room."
        return None

    def _on_timeline_push(self, value: Any) -> None:
        seq = _push_seq(value)
        source = cp.parse_uid(value.get("from_peer_id")) if isinstance(value, dict) else 0
        if seq <= (self._push_seq_seen or 0):
            return
        self._push_seq_seen = seq
        if not source or source == self.peer_id:
            return
        if (self.peer(source) or {}).get("role") != cp.ROLE_HOST:
            return
        name = self.peer_name(source)
        if not self.can_edit():
            self.notice = f"{name} shared their timeline (follow them to watch it)."
            return
        try:
            self.copy_peer_timeline(source, notice=f"Host shared their timeline: {name}'s is now yours "
                                                   "(Undo puts yours back).")
        except (ValueError, PermissionError, ConnectionError) as exc:
            self.notice = str(exc)

    def _sync_own_timeline(self) -> None:
        app = self.app
        if app is not None and getattr(app, "project", None) is not None and self.connected:
            self._pending_project = app.project
            self._flush_local()

    def _has_own_timeline(self) -> bool:
        from .cinema import CINEMA_DEFAULT, CinemaSettings
        project = getattr(self.app, "project", None)
        if project is None:
            return False
        if self._mirror_peer and self._own_timeline_backup is not None:
            source = self._own_timeline_backup
            cin = source.get("cinema")
            return bool(source["anim_timeline"] or source["keyframes"] or source["cameras"]
                        or source["camera_cuts"]
                        or (isinstance(cin, CinemaSettings) and cin != CINEMA_DEFAULT))
        cin = getattr(project, "cinema", None)
        return bool(getattr(project, "anim_timeline", None) or getattr(project, "keyframes", None)
                    or getattr(project, "cameras", None) or getattr(project, "camera_cuts", None)
                    or (isinstance(cin, CinemaSettings) and cin != CINEMA_DEFAULT))

    def share_text(self) -> str:
        if not self.room_code:
            return ""
        if self.mode == cw.MODE_LAN:
            return self._share_url or f"ws://{self.lan_host}/room/{self.room_code}"
        return cp.format_room_code(self.room_code)

    def poll(self, app=None) -> None:
        """Run on the UI thread (Tk's poll): sync, apply remote edits, presence, DLYPER01."""
        if app is not None:
            self.app = app
        now = self.clock()
        self._drain_events()
        if self.connected:
            current = getattr(self.app, "project", None) if self.app is not None else None
            idle_now = self._own_idle_meta()
            if (current is not None and not self._applying_remote
                    and (current is not self._synced_project or idle_now != self._synced_anim_idle)):
                self._pending_project = current
            if self._pending_project is not None and now - self._last_sync_at >= self.SYNC_INTERVAL_S:
                self._flush_local()
            if self.role != self._synced_role:
                self._synced_role = self.role
                if self.can_edit():
                    self._sync_own_timeline()
            self._apply_remote()
            self._expire_drag(now)
            self._send_presence(now)
            self._follow_tick(now)
            self._update_mirror()
        elif self._mirror_peer:
            self._restore_own_timeline()
        self._publish_block(now)

    def _drain_events(self) -> None:
        while True:
            try:
                kind, payload = self._events.get_nowait()
            except queue.Empty:
                return
            if kind in ("connected", "reconnect"):
                if self.connected and payload:
                    self._set_uid_lane(int(payload))
                    self._sync_own_timeline()
            elif kind == "summon":
                pose = payload.get("pose")
                if pose is not None:
                    self.follow_peer_id = 0
                    with contextlib.suppress(Exception):
                        self._move_camera(pose, force=True)
                    self.notice = f"{payload.get('name') or 'The host'} summoned everyone to their view."
            elif kind == "error":
                self.notice = _room_error_text(payload)
            elif kind == "ended":
                self.leave(wait=False, notice=str(payload))
            elif kind == "failed":
                self._stop_loop(0.5)

    def collab_block(self) -> bytes:
        """The DLYPER01 block for the current room."""
        with self._lock:
            peers_info = [dict(p) for p in self.peers]
            presence = {pid: dict(info) for pid, info in self.presence.items()}
            locks = dict(self.lock_info)
        rows = []
        lock_by_owner: dict[int, int] = {}
        for uid, info in locks.items():
            if isinstance(info, dict) and info.get("peer_id"):
                lock_by_owner.setdefault(int(info["peer_id"]), int(uid))
        owners = timeline_owners(self._last_flat)
        for peer in peers_info:
            pid = int(peer.get("peer_id") or 0)
            flags = 0
            name = peer.get("name", "")
            if pid == self.peer_id:
                flags |= cw.PEER_IS_SELF
                name = self.display_name or name
                playback = self.local_playback
                has_timeline = self._has_own_timeline()
                row = {"pose": self._camera_pose, "selected_uid": self.selected_uid,
                       "dragging_uid": self.dragging_uid, "follow_peer_id": self.follow_peer_id,
                       "activity": self.activity}
            else:
                info = presence.get(pid) or {}
                playback = info
                has_timeline = pid in owners
                row = {"pose": info.get("pose"), "selected_uid": info.get("selected_uid", 0),
                       "dragging_uid": info.get("dragging_uid") or lock_by_owner.get(pid, 0),
                       "follow_peer_id": info.get("follow_peer_id", 0),
                       "activity": info.get("activity") or peer.get("activity", "")}
            if self.peer_id and row["follow_peer_id"] == self.peer_id and pid != self.peer_id:
                flags |= cw.PEER_FOLLOWING_ME
            timeline_flags = ((cw.PEER_TL_PLAYING if playback.get("playing") else 0)
                              | (cw.PEER_TL_LOOP if playback.get("loop") else 0)
                              | (cw.PEER_TL_HAS_TIMELINE if has_timeline else 0)
                              | (cw.PEER_TL_CLEAN_VIEW if playback.get("clean_view") else 0))
            rows.append({**row, "peer_id": pid, "role": peer.get("role"), "flags": flags,
                         "color": peer.get("color", 0), "name": name,
                         "playhead_s": playback.get("playhead_s", 0.0),
                         "duration_s": playback.get("duration_s", 0.0), "timeline_flags": timeline_flags})
        flags = 0
        if self.follow_peer_id:
            flags |= cw.FLAG_FOLLOW_ACTIVE
        if self.passcode:
            flags |= cw.FLAG_HAS_PASSCODE
        if self.warning:
            flags |= cw.FLAG_HAS_WARNING
        if self._mirror_peer:
            flags |= cw.FLAG_MIRROR_TIMELINE
        if self.mirror_timeline:
            flags |= cw.FLAG_MIRROR_PREF
        notice = self.warning or self.notice
        if self.is_read_only_viewer() and not self.warning:
            notice = "Read-only: you are a Viewer"
        return cw.pack_collab_state(
            state=self.state, mode=self.mode, local_peer_id=self.peer_id,
            local_role=cw.role_code(self.role) if self.role else cw.ROLE_VIEWER,
            default_role=cw.role_code(self.default_role), flags=flags, follow_peer_id=self.follow_peer_id,
            room_code=cp.format_room_code(self.room_code) if self.room_code else "", notice=notice,
            peers=rows)

    def _block_state_sig(self) -> tuple:
        pb = self.local_playback
        with self._lock:
            net_ver = self._net_version
            n_peers = len(self.peers)
            n_pres = len(self.presence)
            n_locks = len(self.lock_info)
        return (
            net_ver,
            n_peers,
            n_pres,
            n_locks,
            self.state,
            self.mode,
            self.peer_id,
            self.role,
            self.default_role,
            self.room_code,
            bool(self.passcode),
            self.warning,
            self.notice,
            self.follow_peer_id,
            self.mirror_timeline,
            self._mirror_peer,
            self.display_name,
            self._camera_pose,
            self.selected_uid,
            self.dragging_uid,
            self.activity,
            bool(pb.get("playing")),
            bool(pb.get("loop")),
            bool(pb.get("clean_view")),
            pb.get("playhead_s", 0.0),
            pb.get("duration_s", 0.0),
            self._has_own_timeline(),
            frozenset(timeline_owners(self._last_flat)),
        )

    def _publish_block(self, now: float, *, force: bool = False) -> None:
        """Publish DLYPER01. A publisher returning ``False`` (no game attached) leaves the
        block unpublished, so it goes out as soon as a game appears."""
        if not callable(self.publisher):
            return
        if not force and now - self._last_block_at < self.PUBLISH_INTERVAL_S:
            return
        sig = self._block_state_sig()
        if not force and self._last_block is not None and sig == self._last_block_sig:
            return
        data = self.collab_block()
        if data == self._last_block and not force:
            self._last_block_sig = sig
            return
        try:
            published = self.publisher(data)
        except Exception:  # noqa: BLE001 - the game may not be running
            LOG.debug("collab: could not publish DLYPER01", exc_info=True)
            return
        self._last_block_at = now
        self._last_block = data if published is not False else None
        self._last_block_sig = sig if published is not False else None

    def _set_uid_lane(self, peer_id: int | None) -> None:
        from . import object_picker, stage_fx
        object_picker.set_uid_lane(peer_id)
        stage_fx.set_id_lane(peer_id)
        self._uid_lane = peer_id

    def republish(self) -> None:
        """Publish DLYPER01 again on the next poll (e.g. a new game session)."""
        self._last_block = None
        self._last_block_sig = None


def _push_seq(value: Any) -> int:
    return cp.parse_uid(value.get("seq")) if isinstance(value, dict) else 0


def _error_text(exc: BaseException) -> str:
    from .collab_ws import CollabError
    if isinstance(exc, CollabError):
        return {
            cp.E_BAD_PASSCODE: "Wrong passcode.",
            cp.E_ROOM_FULL: "That room is full.",
            cp.E_NO_ROOM: "No room with that code.",
            cp.E_ROOM_EXISTS: "A room with that code is already open.",
            cp.E_BAD_VERSION: "That room runs a different Dolly collab version.",
        }.get(exc.code, str(exc) or exc.code)
    if isinstance(exc, (asyncio.TimeoutError, TimeoutError)):
        return "The room did not answer in time."
    if isinstance(exc, OSError):
        return f"Could not reach the room: {exc.strerror or exc}"
    return str(exc) or type(exc).__name__


def _room_error_text(payload: Mapping) -> str:
    code = payload.get("code")
    if code == cp.E_READ_ONLY:
        return "Read-only: the host made you a Viewer."
    if code == cp.E_LOCKED:
        return payload.get("msg") or "Someone else is moving that object."
    if code == cp.E_NOT_HOST:
        return "Only the host can do that."
    return payload.get("msg") or str(code or "Room error")


__all__ = [
    "CollabSession", "DELETE", "apply_flat_changes", "apply_stage_state_to_project", "changed_domains",
    "diff_flat", "project_to_flat", "project_to_stage_state", "owned_timeline", "shared_flat",
    "timeline_flat", "timeline_to_owner", "timeline_fields_from_items", "TIMELINE_PUSH_KEY",
]
