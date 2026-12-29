"""Bounded, in-memory undo/redo for authored shot data, never game state."""
from copy import copy as shallow_copy, deepcopy
from dataclasses import dataclass, field, fields as dataclass_fields, is_dataclass
from time import monotonic
import secrets

_PRIMITIVE_TYPES = frozenset((int, float, str, bool, type(None), bytes))
_PROJECT_STANDARD_FIELDS: frozenset[str] | None = None


def clone_plain(value):
    """Return a detached structural copy of plain JSON-like containers.

    Avoids ``copy.deepcopy`` memo and dispatch overhead on nested dicts and
    lists of primitives, falling back to ``deepcopy`` for arbitrary objects.
    """
    value_type = type(value)
    prim = _PRIMITIVE_TYPES
    if value_type in prim:
        return value
    if value_type is dict:
        return {k: (v if type(v) in prim else clone_plain(v)) for k, v in value.items()}
    if value_type is list:
        return [v if type(v) in prim else clone_plain(v) for v in value]
    if value_type is tuple:
        return tuple(v if type(v) in prim else clone_plain(v) for v in value)
    return deepcopy(value)


def _clone_keyframes(keyframes):
    from .path import AttachKey, Keyframe
    out = []
    for key in keyframes:
        attach = key.attach
        if attach is not None:
            attach = AttachKey(
                handle=attach.handle,
                entity_id=attach.entity_id,
                model=attach.model,
                point=attach.point,
                bone=attach.bone,
                offset=tuple(attach.offset) if type(attach.offset) is not tuple else attach.offset,
                smoothing=attach.smoothing,
                hide_body=attach.hide_body,
                clearance_mode=attach.clearance_mode,
                orientation_mode=attach.orientation_mode,
                lock_vertical_aim=attach.lock_vertical_aim,
                dead_eyes_mode=attach.dead_eyes_mode,
                dead_eyes_on_respawn=attach.dead_eyes_on_respawn,
            )
        out.append(Keyframe(
            time=key.time,
            x=key.x,
            y=key.y,
            z=key.z,
            pitch=key.pitch,
            yaw=key.yaw,
            roll=key.roll,
            fov=key.fov,
            aspect_ratio=key.aspect_ratio,
            source=key.source,
            attach=attach,
            curve_pitch=key.curve_pitch,
            curve_yaw=key.curve_yaw,
            curve_roll=key.curve_roll,
            source_blend=key.source_blend,
            lens_scale=key.lens_scale,
            tangents=dict(key.tangents),
            ease=key.ease,
            ease_bezier=key.ease_bezier,
        ))
    return out


def clone_placed_object(obj):
    """Fast detached copy of a single ``PlacedObject`` preserving every field."""
    from .object_model import PlacedObject
    if type(obj) is not PlacedObject:
        return deepcopy(obj)
    copied = shallow_copy(obj)
    copied.position = list(obj.position)
    copied.angles = list(obj.angles)
    copied.color = list(obj.color)
    copied.mount_offset = list(obj.mount_offset)
    copied.mesh_emissive_color = list(obj.mesh_emissive_color)
    copied.rig_pose = clone_plain(obj.rig_pose) if obj.rig_pose else {}
    return copied


def _clone_objects(objects):
    return [clone_placed_object(obj) for obj in objects]


def _clone_tracks(tracks):
    from .path import CvarTrack, TrackKey
    return [
        CvarTrack(
            name=track.name,
            keys=[TrackKey(tk.time, clone_plain(tk.value)) for tk in track.keys],
            interpolation=track.interpolation,
            restore_value=clone_plain(track.restore_value),
        )
        for track in tracks
    ]


def _clone_cameras(cameras):
    from .path import ShotCamera
    return [
        ShotCamera(id=cam.id, name=cam.name, keyframes=_clone_keyframes(cam.keyframes))
        for cam in cameras
    ]


def clone_project(project):
    """Fast detached copy of a ``dolly.path.Project`` preserving full isolation.

    Deeply immutable frozen dataclasses (weather, cinema, post_fx, fx_filter,
    aov_profile, hud_presets, optical_dof, kill_feed, CameraCut, SpeedKey,
    CameraRig, CameraTangent) are shared safely by reference; all mutable
    containers and records are freshly allocated.
    """
    global _PROJECT_STANDARD_FIELDS
    from .path import Project

    if _PROJECT_STANDARD_FIELDS is None:
        _PROJECT_STANDARD_FIELDS = frozenset(f.name for f in dataclass_fields(Project))

    cloned = shallow_copy(project)
    cloned.keyframes = _clone_keyframes(project.keyframes)
    cloned.tracks = _clone_tracks(project.tracks)
    cloned.setup_values = {k: clone_plain(v) for k, v in project.setup_values.items()}
    cloned.objects = _clone_objects(project.objects)
    cloned.anim_timeline = clone_plain(project.anim_timeline)
    cloned.anim_audio = clone_plain(project.anim_audio) if project.anim_audio is not None else None
    cloned.cameras = _clone_cameras(project.cameras)
    cloned.camera_cuts = list(project.camera_cuts)
    cloned.speed_keys = list(project.speed_keys)
    cloned.camera_rigs = list(project.camera_rigs)
    cloned.replay_moment = clone_plain(project.replay_moment) if project.replay_moment is not None else None
    if len(project.__dict__) > len(_PROJECT_STANDARD_FIELDS):
        for attr, val in project.__dict__.items():
            if attr not in _PROJECT_STANDARD_FIELDS:
                setattr(cloned, attr, clone_plain(val))
    return cloned


def _is_project_instance(value) -> bool:
    cls = type(value)
    return cls.__name__ == "Project" and cls.__module__ == "dolly.path"


def _clone_entry(project):
    if _is_project_instance(project):
        return clone_project(project)
    return deepcopy(project)


def _estimate_plain_size(value) -> int:
    value_type = type(value)
    if value_type is dict:
        total = 2
        for k, v in value.items():
            total += (len(k) + 6) if type(k) is str else (_estimate_plain_size(k) + 4)
            vt = type(v)
            if vt is float or vt is int:
                total += 8
            elif vt is str:
                total += len(v) + 2
            elif vt is bool or v is None:
                total += 5
            elif vt is list or vt is tuple:
                total += 2
                for item in v:
                    it = type(item)
                    if it is float or it is int:
                        total += 10
                    elif it is str:
                        total += len(item) + 4
                    elif it is bool or item is None:
                        total += 7
                    else:
                        total += _estimate_plain_size(item) + 2
            elif vt is dict:
                total += _estimate_plain_size(v)
            elif vt is bytes:
                total += len(v) + 3
            else:
                total += _estimate_plain_size(v)
        return total
    if value_type is list or value_type is tuple:
        total = 2
        for item in value:
            it = type(item)
            if it is float or it is int:
                total += 10
            elif it is str:
                total += len(item) + 4
            elif it is bool or item is None:
                total += 7
            else:
                total += _estimate_plain_size(item) + 2
        return total
    if value_type is str:
        return len(value) + 2
    if value_type is int or value_type is float:
        return 8
    if value_type is bool or value is None:
        return 5
    if value_type is bytes:
        return len(value) + 3
    if is_dataclass(value) and not isinstance(value, type):
        total = 32
        for val in value.__dict__.values():
            total += _estimate_plain_size(val) + 8
        return total
    return 16


def _estimate_keyframes_size(keyframes) -> int:
    total = len(keyframes) * 260
    for key in keyframes:
        if key.attach is not None:
            total += 160 + len(key.attach.model) + len(key.attach.bone)
        if key.tangents:
            total += len(key.tangents) * 48
    return total


def _estimate_tracks_size(tracks) -> int:
    total = 0
    for track in tracks:
        total += 48 + len(track.name) + len(track.keys) * 32
    return total


def _estimate_object_size(obj) -> int:
    total = 320 + len(obj.model) + len(obj.name)
    if getattr(obj, "mesh_path", ""):
        total += len(obj.mesh_path)
    if getattr(obj, "text3d_content", ""):
        total += len(obj.text3d_content)
    if obj.rig_pose:
        total += _estimate_plain_size(obj.rig_pose)
    return total


def _estimate_cameras_size(cameras) -> int:
    total = 0
    for cam in cameras:
        total += 48 + len(cam.name) + _estimate_keyframes_size(cam.keyframes)
    return total


def _project_sizes(project) -> tuple[dict[str, int], list[int], int]:
    domain_sizes = {
        "keyframes": _estimate_keyframes_size(project.keyframes),
        "tracks": _estimate_tracks_size(project.tracks),
        "setup_values": _estimate_plain_size(project.setup_values) if project.setup_values else 0,
        "anim_timeline": _estimate_plain_size(project.anim_timeline) if project.anim_timeline else 0,
        "anim_audio": _estimate_plain_size(project.anim_audio) if project.anim_audio is not None else 0,
        "cameras": _estimate_cameras_size(project.cameras),
        "camera_cuts": len(project.camera_cuts) * 64,
        "speed_keys": len(project.speed_keys) * 40,
        "camera_rigs": len(project.camera_rigs) * 240,
        "replay_moment": _estimate_plain_size(project.replay_moment) if project.replay_moment is not None else 0,
    }
    obj_sizes = [_estimate_object_size(obj) for obj in project.objects]
    total = max(1, 1600 + len(project.name) + sum(domain_sizes.values()) + sum(obj_sizes))
    return domain_sizes, obj_sizes, total


def estimate_size(project) -> int:
    """Estimate serialized byte size of a shot snapshot without calling ``repr``."""
    if _is_project_instance(project):
        return _project_sizes(project)[2]
    return max(1, _estimate_plain_size(project))


def _clone_project_sharing(project, prev, prev_domain_sizes, prev_obj_sizes):
    """Build a detached copy of ``project`` reusing equal private subtrees from ``prev``.

    ``prev`` is owned exclusively by ``ShotHistory`` (no external references),
    so any field equal to ``prev`` can be shared safely by reference between
    stored snapshots while preserving 100% isolation from caller mutations.
    """
    global _PROJECT_STANDARD_FIELDS
    from .path import Project

    if _PROJECT_STANDARD_FIELDS is None:
        _PROJECT_STANDARD_FIELDS = frozenset(f.name for f in dataclass_fields(Project))

    cloned = shallow_copy(project)
    d_sizes: dict[str, int] = {}

    if project.keyframes == prev.keyframes:
        cloned.keyframes = prev.keyframes
        d_sizes["keyframes"] = prev_domain_sizes["keyframes"]
    else:
        cloned.keyframes = _clone_keyframes(project.keyframes)
        d_sizes["keyframes"] = _estimate_keyframes_size(cloned.keyframes)

    if project.tracks == prev.tracks:
        cloned.tracks = prev.tracks
        d_sizes["tracks"] = prev_domain_sizes["tracks"]
    else:
        cloned.tracks = _clone_tracks(project.tracks)
        d_sizes["tracks"] = _estimate_tracks_size(cloned.tracks)

    if project.setup_values == prev.setup_values:
        cloned.setup_values = prev.setup_values
        d_sizes["setup_values"] = prev_domain_sizes["setup_values"]
    else:
        cloned.setup_values = {k: clone_plain(v) for k, v in project.setup_values.items()}
        d_sizes["setup_values"] = _estimate_plain_size(cloned.setup_values) if cloned.setup_values else 0

    prev_objs = prev.objects
    prev_n = len(prev_objs)
    objs = []
    obj_sizes = []
    for idx, obj in enumerate(project.objects):
        if idx < prev_n and obj == prev_objs[idx]:
            objs.append(prev_objs[idx])
            obj_sizes.append(prev_obj_sizes[idx])
        else:
            copied_obj = clone_placed_object(obj)
            objs.append(copied_obj)
            obj_sizes.append(_estimate_object_size(copied_obj))
    cloned.objects = objs

    if project.anim_timeline == prev.anim_timeline:
        cloned.anim_timeline = prev.anim_timeline
        d_sizes["anim_timeline"] = prev_domain_sizes["anim_timeline"]
    else:
        cloned.anim_timeline = clone_plain(project.anim_timeline)
        d_sizes["anim_timeline"] = _estimate_plain_size(cloned.anim_timeline) if cloned.anim_timeline else 0

    if project.anim_audio == prev.anim_audio:
        cloned.anim_audio = prev.anim_audio
        d_sizes["anim_audio"] = prev_domain_sizes["anim_audio"]
    else:
        cloned.anim_audio = clone_plain(project.anim_audio) if project.anim_audio is not None else None
        d_sizes["anim_audio"] = _estimate_plain_size(cloned.anim_audio) if cloned.anim_audio is not None else 0

    if project.cameras == prev.cameras:
        cloned.cameras = prev.cameras
        d_sizes["cameras"] = prev_domain_sizes["cameras"]
    else:
        cloned.cameras = _clone_cameras(project.cameras)
        d_sizes["cameras"] = _estimate_cameras_size(cloned.cameras)

    if project.camera_cuts == prev.camera_cuts:
        cloned.camera_cuts = prev.camera_cuts
        d_sizes["camera_cuts"] = prev_domain_sizes["camera_cuts"]
    else:
        cloned.camera_cuts = list(project.camera_cuts)
        d_sizes["camera_cuts"] = len(cloned.camera_cuts) * 64

    if project.speed_keys == prev.speed_keys:
        cloned.speed_keys = prev.speed_keys
        d_sizes["speed_keys"] = prev_domain_sizes["speed_keys"]
    else:
        cloned.speed_keys = list(project.speed_keys)
        d_sizes["speed_keys"] = len(cloned.speed_keys) * 40

    if project.camera_rigs == prev.camera_rigs:
        cloned.camera_rigs = prev.camera_rigs
        d_sizes["camera_rigs"] = prev_domain_sizes["camera_rigs"]
    else:
        cloned.camera_rigs = list(project.camera_rigs)
        d_sizes["camera_rigs"] = len(cloned.camera_rigs) * 240

    if project.replay_moment == prev.replay_moment:
        cloned.replay_moment = prev.replay_moment
        d_sizes["replay_moment"] = prev_domain_sizes["replay_moment"]
    else:
        cloned.replay_moment = clone_plain(project.replay_moment) if project.replay_moment is not None else None
        d_sizes["replay_moment"] = _estimate_plain_size(cloned.replay_moment) if cloned.replay_moment is not None else 0

    if len(project.__dict__) > len(_PROJECT_STANDARD_FIELDS):
        for attr, val in project.__dict__.items():
            if attr not in _PROJECT_STANDARD_FIELDS:
                setattr(cloned, attr, clone_plain(val))

    total = max(1, 1600 + len(cloned.name) + sum(d_sizes.values()) + sum(obj_sizes))
    return cloned, d_sizes, obj_sizes, total


_ABSENT = object()
_DATACLASS_COMPARE_FIELDS: dict[type, tuple[str, ...]] = {}


def _dataclass_compare_fields(cls: type) -> tuple[str, ...] | None:
    """Field names for generated dataclass __eq__, or None for custom equality."""
    cached = _DATACLASS_COMPARE_FIELDS.get(cls)
    if cached is not None:
        return cached
    params = getattr(cls, "__dataclass_params__", None)
    eq_fn = getattr(cls, "__eq__", None)
    code = getattr(eq_fn, "__code__", None)
    if params is None or not params.eq or code is None or code.co_filename != "<string>":
        return None
    fields = tuple(name for name, info in cls.__dataclass_fields__.items() if info.compare)
    _DATACLASS_COMPARE_FIELDS[cls] = fields
    return fields


def _projects_equal(a, b, hint=None):
    """Exact equality between two project snapshots with an O(1) difference witness.

    Returns ``(is_equal, next_hint)``. When ``hint`` still points to a differing
    field or object slot, inequality is proved in O(1) without walking the rest
    of the scene; otherwise falls back to an exact field-by-field comparison.
    """
    if a is b:
        return True, None
    cls = type(a)
    if cls is not type(b):
        return a == b, None
    fields = _dataclass_compare_fields(cls)
    if fields is None:
        return a == b, None

    if hint is not None:
        kind = hint[0]
        if kind == "obj_idx":
            idx = hint[1]
            oa = getattr(a, "objects", _ABSENT)
            ob = getattr(b, "objects", _ABSENT)
            if type(oa) is list and type(ob) is list and idx < len(oa) and idx < len(ob):
                xa, xb = oa[idx], ob[idx]
                if xa is not xb and xa != xb:
                    return False, hint
        elif kind == "obj_len":
            oa = getattr(a, "objects", _ABSENT)
            ob = getattr(b, "objects", _ABSENT)
            if type(oa) is list and type(ob) is list and len(oa) != len(ob):
                return False, hint
        elif kind == "attr":
            name = hint[1]
            va = getattr(a, name, _ABSENT)
            vb = getattr(b, name, _ABSENT)
            if va is not vb and va != vb:
                return False, hint

    for name in fields:
        va = getattr(a, name)
        vb = getattr(b, name)
        if va is vb:
            continue
        if name == "objects" and type(va) is list and type(vb) is list:
            if len(va) != len(vb):
                return False, ("obj_len",)
            for idx, (xa, xb) in enumerate(zip(va, vb)):
                if xa is not xb and xa != xb:
                    return False, ("obj_idx", idx)
        elif va != vb:
            return False, ("attr", name)
    return True, None


@dataclass
class ShotState:
    project: object
    selected_time: float | None = None
    size: int = 0
    _domain_sizes: dict[str, int] | None = field(default=None, repr=False, compare=False)
    _obj_sizes: list[int] | None = field(default=None, repr=False, compare=False)


class ShotHistory:
    def __init__(self, project, *, max_entries=100, max_bytes=16 * 1024 * 1024):
        if max_entries < 2 or max_bytes < 1:
            raise ValueError("Invalid shot history limits")
        self.max_entries, self.max_bytes = max_entries, max_bytes
        self.revision = 0
        self.reset(project)

    def _state(self, project, selected_time=None):
        if _is_project_instance(project):
            cloned = clone_project(project)
            d_sizes, obj_sizes, size = _project_sizes(cloned)
            return ShotState(cloned, selected_time, size, d_sizes, obj_sizes)
        size = estimate_size(project)
        return ShotState(_clone_entry(project), selected_time, size)

    def _state_sharing(self, project, prev_state: ShotState, selected_time=None):
        if (_is_project_instance(project) and _is_project_instance(prev_state.project)
                and prev_state._domain_sizes is not None and prev_state._obj_sizes is not None):
            cloned, d_sizes, obj_sizes, size = _clone_project_sharing(
                project, prev_state.project, prev_state._domain_sizes, prev_state._obj_sizes
            )
            return ShotState(cloned, selected_time, size, d_sizes, obj_sizes)
        return self._state(project, selected_time)

    def reset(self, project):
        self.session_id = secrets.randbits(64) or 1
        self._states = [self._state(project)]
        self._diff_hints = [None]
        self._index = 0
        self._saved = self._states[0].project
        self._merge_key = None
        self._merge_time = 0
        self._advance()

    def _advance(self):
        self.revision = (self.revision + 1) & 0xffffffff or 1

    @property
    def can_undo(self):
        return self._index > 0

    @property
    def can_redo(self):
        return self._index + 1 < len(self._states)

    def select(self, selected_time):
        self._states[self._index].selected_time = selected_time

    def record(self, project, selected_time=None, *, merge_key=None):
        prev_state = self._states[self._index]
        same, hint = _projects_equal(project, prev_state.project, None)
        if same:
            return False
        state = self._state_sharing(project, prev_state, selected_time)
        now = monotonic()
        if len(self._diff_hints) != len(self._states):
            self._diff_hints = [None] * len(self._states)
        if (merge_key is not None and merge_key == self._merge_key and self._index > 0
                and self._index == len(self._states) - 1 and now - self._merge_time <= .35):
            self._states[self._index] = state
            self._diff_hints[self._index] = None
        else:
            self._states[self._index + 1:] = [state]
            self._diff_hints[self._index + 1:] = [hint]
            self._index += 1
        self._merge_key, self._merge_time = merge_key, now
        total = sum(item.size for item in self._states)
        while len(self._states) > 1 and (len(self._states) > self.max_entries or total > self.max_bytes):
            total -= self._states.pop(0).size
            self._diff_hints.pop(0)
            self._diff_hints[0] = None
            self._index -= 1
        self._advance()
        return True

    def rebase(self, transform, *, advance_revision=False):
        """Carry a remote (Stage Collab) edit into every recorded state.

        ``transform(project) -> project`` patches one state. The index and the
        merge stream stay put, so Undo / Redo keep stepping through only this
        user's own edits and never revert a collaborator's. The saved marker is
        left alone: a remote edit makes the shot unsaved.

        ``advance_revision`` (a remote camera edit re-indexed the shot's keys)
        moves the revision on, so queued native actions naming an old camera
        key go stale. Two neighbouring states the patch made identical (a
        refused Viewer or locked edit put back) collapse into one, so Undo
        never offers a step that changes nothing.
        """
        if len(self._diff_hints) != len(self._states):
            self._diff_hints = [None] * len(self._states)
        for state in self._states:
            state.project = transform(state.project)
            state._domain_sizes = None
            state._obj_sizes = None
        collapsed = False
        position = 1
        while position < len(self._states):
            same, hint = _projects_equal(
                self._states[position].project,
                self._states[position - 1].project,
                self._diff_hints[position],
            )
            if same:
                del self._states[position]
                del self._diff_hints[position]
                if position < len(self._diff_hints):
                    self._diff_hints[position] = None
                if position <= self._index:
                    self._index -= 1
                collapsed = True
            else:
                self._diff_hints[position] = hint
                position += 1
        if collapsed:
            self._merge_key = None
        if advance_revision or collapsed:
            self._advance()

    def mark_saved(self, project):
        current = self._states[self._index].project
        self._saved = current if project == current else _clone_entry(project)
        self._merge_key = None

    def is_dirty(self, project):
        return project != self._saved

    def move(self, redo=False):
        if not (self.can_redo if redo else self.can_undo):
            return None
        self._merge_key = None
        self._index += 1 if redo else -1
        self._advance()
        state = self._states[self._index]
        return ShotState(_clone_entry(state.project), state.selected_time, state.size)
