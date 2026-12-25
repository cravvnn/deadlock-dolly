"""Bounded, in-memory undo/redo for authored shot data, never game state."""
from copy import deepcopy
from dataclasses import dataclass, fields as dataclass_fields, is_dataclass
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


def _clone_objects(objects):
    from .object_model import PlacedObject
    out = []
    for obj in objects:
        if type(obj) is not PlacedObject:
            out.append(deepcopy(obj))
            continue
        out.append(PlacedObject(
            library_id=obj.library_id,
            model=obj.model,
            position=list(obj.position),
            angles=list(obj.angles),
            scale=obj.scale,
            kind=obj.kind,
            name=obj.name,
            light_type=obj.light_type,
            color=list(obj.color),
            intensity=obj.intensity,
            radius=obj.radius,
            inner_cone=obj.inner_cone,
            outer_cone=obj.outer_cone,
            softness=obj.softness,
            cast_shadows=obj.cast_shadows,
            include_in_players=obj.include_in_players,
            visible=obj.visible,
            uid=obj.uid,
            rig_pose=clone_plain(obj.rig_pose) if obj.rig_pose else {},
            attach_uid=obj.attach_uid,
            attach_bone=obj.attach_bone,
            volumetric_fog=obj.volumetric_fog,
            soft_y=obj.soft_y,
            luminaire_scale=obj.luminaire_scale,
            attach_camera=obj.attach_camera,
            natural_falloff=obj.natural_falloff,
            fog_height_falloff=obj.fog_height_falloff,
        ))
    return out


def clone_project(project):
    """Fast detached copy of a ``dolly.path.Project`` preserving full isolation.

    Deeply immutable frozen dataclasses (weather, cinema, post_fx, fx_filter,
    aov_profile, hud_presets, optical_dof, CameraCut, SpeedKey, CameraRig,
    CameraTangent) are shared safely by reference; all mutable containers and
    records are freshly allocated.
    """
    global _PROJECT_STANDARD_FIELDS
    from .path import CvarTrack, Project, ShotCamera, TrackKey

    if _PROJECT_STANDARD_FIELDS is None:
        _PROJECT_STANDARD_FIELDS = frozenset(f.name for f in dataclass_fields(Project))

    cloned = Project(
        name=project.name,
        keyframes=_clone_keyframes(project.keyframes),
        tracks=[
            CvarTrack(
                name=track.name,
                keys=[TrackKey(tk.time, clone_plain(tk.value)) for tk in track.keys],
                interpolation=track.interpolation,
                restore_value=clone_plain(track.restore_value),
            )
            for track in project.tracks
        ],
        interpolation=project.interpolation,
        rotation_mode=project.rotation_mode,
        start_tick=project.start_tick,
        tick_rate=project.tick_rate,
        warmup_seconds=project.warmup_seconds,
        setup_values={k: clone_plain(v) for k, v in project.setup_values.items()},
        standard_aspect=project.standard_aspect,
        lens_interpolation=project.lens_interpolation,
        confetti_enabled=project.confetti_enabled,
        confetti_spawn_height=project.confetti_spawn_height,
        confetti_despawn_on_ground=project.confetti_despawn_on_ground,
        particles_preset=project.particles_preset,
        particles_intensity=project.particles_intensity,
        objects=_clone_objects(project.objects),
        weather=project.weather,
        anim_timeline=clone_plain(project.anim_timeline),
        anim_audio=clone_plain(project.anim_audio) if project.anim_audio is not None else None,
        cinema=project.cinema,
        post_fx=project.post_fx,
        fx_filter=project.fx_filter,
        cameras=[
            ShotCamera(id=cam.id, name=cam.name, keyframes=_clone_keyframes(cam.keyframes))
            for cam in project.cameras
        ],
        camera_cuts=list(project.camera_cuts),
        active_camera_id=project.active_camera_id,
        speed_keys=list(project.speed_keys),
        camera_rigs=list(project.camera_rigs),
        replay_moment=clone_plain(project.replay_moment) if project.replay_moment is not None else None,
        aov_profile=project.aov_profile,
        hud_presets=project.hud_presets,
        optical_dof=project.optical_dof,
    )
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


def estimate_size(project) -> int:
    """Estimate serialized byte size of a shot snapshot without calling ``repr``."""
    if _is_project_instance(project):
        # Static frozen settings add ~1.5 KiB in repr; walk variable containers directly.
        total = 1600 + len(project.name)
        total += len(project.keyframes) * 260
        for key in project.keyframes:
            if key.attach is not None:
                total += 160 + len(key.attach.model) + len(key.attach.bone)
            if key.tangents:
                total += len(key.tangents) * 48
        for track in project.tracks:
            total += 48 + len(track.name) + len(track.keys) * 32
        if project.setup_values:
            total += _estimate_plain_size(project.setup_values)
        for obj in project.objects:
            total += 280 + len(obj.model) + len(obj.name)
            if obj.rig_pose:
                total += _estimate_plain_size(obj.rig_pose)
        if project.anim_timeline:
            total += _estimate_plain_size(project.anim_timeline)
        if project.anim_audio is not None:
            total += _estimate_plain_size(project.anim_audio)
        for cam in project.cameras:
            total += 48 + len(cam.name) + len(cam.keyframes) * 260
        total += len(project.camera_cuts) * 64 + len(project.speed_keys) * 40 + len(project.camera_rigs) * 240
        if project.replay_moment is not None:
            total += _estimate_plain_size(project.replay_moment)
        return max(1, total)
    return max(1, _estimate_plain_size(project))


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


class ShotHistory:
    def __init__(self, project, *, max_entries=100, max_bytes=16 * 1024 * 1024):
        if max_entries < 2 or max_bytes < 1:
            raise ValueError("Invalid shot history limits")
        self.max_entries, self.max_bytes = max_entries, max_bytes
        self.revision = 0
        self.reset(project)

    def _state(self, project, selected_time=None):
        size = estimate_size(project)
        return ShotState(_clone_entry(project), selected_time, size)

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
        same, hint = _projects_equal(project, self._states[self._index].project, None)
        if same:
            return False
        state = self._state(project, selected_time)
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
