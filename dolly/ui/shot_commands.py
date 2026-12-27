"""Shared shot-edit transactions; no Tk or engine access.

Desktop and native actions reach these through the same application adapters.
The caller owns prompts, publication, UI refresh and controller capture.
"""
import copy
from dataclasses import replace as dc_replace
import math

from ..path import NEW_SHOT_INTERPOLATION, TrackKey


def commit_camera(project, keys):
    candidate, keys = copy.deepcopy((project, list(keys)))
    candidate.keyframes = sorted(keys, key=lambda key: key.time)
    if candidate.keyframes:
        candidate.validate()
    return candidate


def delete_camera(project, index, *, rebase: bool = True):
    """Delete one camera; deleting the leading camera rebases the shot start
    when ``rebase`` is true.

    Shot time zero is anchored to ``start_tick`` (``tick = start_tick + time *
    tick_rate``). Removing the leading camera would otherwise leave a dead
    lead-in ahead of the new first camera and keep the old anchor, so the user
    cannot re-start the shot there. Shift every authored time back by the
    removed offset and advance the anchor by the same number of ticks, so each
    camera and effect keeps its replay tick. In Stage + Anim mode the Anim
    clock owns shot time zero, so callers pass ``rebase=False`` to keep the
    remaining cameras aligned with clips and keys. A multi-camera shot never
    rebases: the other cameras and the cut strips keep their times.
    """
    if not isinstance(index, int) or isinstance(index, bool) \
            or not 0 <= index < len(project.keyframes):
        raise ValueError("Choose a camera to delete.")
    candidate = copy.deepcopy(project)
    candidate.keyframes = sorted(
        (key for i, key in enumerate(candidate.keyframes) if i != index),
        key=lambda key: key.time)
    multicam = bool(candidate.camera_cuts) or len(candidate.cameras) > 1
    if rebase and index == 0 and candidate.keyframes and not multicam:
        ticks = round(candidate.keyframes[0].time * candidate.tick_rate)
        if ticks / candidate.tick_rate - candidate.keyframes[0].time > 1e-9:
            ticks -= 1
        offset = ticks / candidate.tick_rate
        if ticks > 0:
            candidate.start_tick = int(candidate.start_tick + ticks)
            for key in candidate.keyframes:
                key.time = max(0.0, key.time - offset)
            boundary_values = project.evaluate(offset)["cvars"]
            for track in candidate.tracks:
                if track.keys:
                    _rebase_track(track, offset, boundary_values[track.name])
    if candidate.keyframes:
        candidate.validate()
    return candidate


def _rebase_track(track, offset, boundary_value):
    kept = []
    boundary = None
    for key in sorted(track.keys, key=lambda key: key.time):
        time = key.time - offset
        if time <= 0:
            boundary = key
        else:
            kept.append(TrackKey(time, key.value))
    if boundary is not None:
        kept.insert(0, TrackKey(0.0, boundary_value))
    track.keys = kept


ANIM_CAPTURE_TOLERANCE = 0.02


def anim_capture_plan(keyframes, playhead, tolerance=ANIM_CAPTURE_TOLERANCE):
    if (isinstance(playhead, bool) or not isinstance(playhead, (int, float))
            or not math.isfinite(playhead)):
        raise ValueError("The Anim playhead is unavailable. Move the playhead and capture again.")
    playhead = max(0.0, float(playhead))
    nearest = None
    for index, key in enumerate(keyframes):
        distance = abs(key.time - playhead)
        if distance <= tolerance + 1e-9 and (nearest is None or distance < nearest[1]):
            nearest = (index, distance)
    if nearest is not None:
        return "replace", nearest[0], keyframes[nearest[0]].time
    return ("append" if keyframes else "start"), None, playhead


def _copy_replace_metadata(replaced, key):
    key.tangents = copy.deepcopy(replaced.tangents)
    key.ease = replaced.ease
    key.ease_bezier = replaced.ease_bezier
    key.source_blend = replaced.source_blend
    if replaced.source == "attach" and key.source != "attach":
        key.source, key.attach = "attach", copy.deepcopy(replaced.attach)


def _shift_shot_forward(candidate, delta, *, skip_key_index=None):
    for i, other in enumerate(candidate.keyframes):
        if i != skip_key_index:
            other.time += delta
    for track in candidate.tracks:
        track.keys = [dc_replace(tk, time=tk.time + delta) for tk in track.keys]
    for camera in candidate.cameras:
        if camera.id != candidate.active_camera_id:
            for other in camera.keyframes:
                other.time += delta
    if candidate.camera_cuts:
        candidate.camera_cuts = [dc_replace(cut, start_s=cut.start_s + delta) for cut in candidate.camera_cuts]
    if candidate.speed_keys:
        candidate.speed_keys = [dc_replace(sk, time_s=sk.time_s + delta) for sk in candidate.speed_keys]


def finish_capture(candidate, action, key, tick, selected=None):
    if action == "start":
        candidate.keyframes = [key]
        if tick is not None:
            candidate.start_tick = int(tick)
        candidate.interpolation = NEW_SHOT_INTERPOLATION
    elif action == "replace":
        replaced = candidate.keyframes[selected]
        _copy_replace_metadata(replaced, key)
        candidate.keyframes[selected] = key
    elif action == "replace_time":
        replaced = candidate.keyframes[selected]
        _copy_replace_metadata(replaced, key)
        if tick is not None:
            if isinstance(tick, bool) or not isinstance(tick, int) or tick < 0:
                raise ValueError("The replay tick is unavailable. Pause or step the replay and try again.")
            new_tick = int(tick)
            old_start = candidate.start_tick
            if len(candidate.keyframes) == 1:
                delta = (old_start - new_tick) / candidate.tick_rate
                candidate.start_tick = new_tick
                key.time = 0.0
                if delta > 0:
                    _shift_shot_forward(candidate, delta, skip_key_index=0)
                elif delta < 0:
                    multicam = bool(candidate.camera_cuts) or len(candidate.cameras) > 1
                    if not multicam:
                        offset = -delta
                        boundary_values = candidate.evaluate(offset)["cvars"]
                        for track in candidate.tracks:
                            if track.keys:
                                _rebase_track(track, offset, boundary_values[track.name])
                candidate.keyframes[0] = key
            elif new_tick < old_start:
                delta = (old_start - new_tick) / candidate.tick_rate
                candidate.start_tick = new_tick
                _shift_shot_forward(candidate, delta, skip_key_index=selected)
                key.time = 0.0
                if any(i != selected and abs(existing.time - key.time) <= 1e-6
                       for i, existing in enumerate(candidate.keyframes)):
                    raise ValueError(
                        "Another camera already sits at this moment. "
                        "Move the timeline slightly or delete that camera first."
                    )
                candidate.keyframes[selected] = key
            else:
                new_time = (new_tick - old_start) / candidate.tick_rate
                if any(i != selected and abs(existing.time - new_time) <= 1e-6
                       for i, existing in enumerate(candidate.keyframes)):
                    raise ValueError(
                        "Another camera already sits at this moment. "
                        "Move the timeline slightly or delete that camera first."
                    )
                key.time = new_time
                candidate.keyframes[selected] = key
        else:
            if any(i != selected and abs(existing.time - key.time) <= 1e-6
                   for i, existing in enumerate(candidate.keyframes)):
                raise ValueError(
                    "Another camera already sits at this moment. "
                    "Move the timeline slightly or delete that camera first."
                )
            candidate.keyframes[selected] = key
    else:
        if key.time < 0:
            # The in-game Capture path can report a tick before the shot's start
            # (replay scrubbed back); refuse it clearly instead of failing later
            # in Project.validate with "timestamps must be nonnegative".
            raise ValueError("Replay is before this shot's start. Start a new path here or choose Timed shot.")
        if any(existing.time == key.time for existing in candidate.keyframes):
            raise ValueError("This replay moment already has a view. Advance the replay, use Replace selected camera, "
                             "or choose Timed shot to add several views while paused.")
        candidate.keyframes.append(key)
    candidate.keyframes.sort(key=lambda item: item.time)
    candidate.validate()


def reset_rotation(keys, channel):
    keys = copy.deepcopy(keys)
    changed = False
    for key in keys:
        if getattr(key, "curve_" + channel) is not None:
            setattr(key, "curve_" + channel, None)
            changed = True
    return keys, changed


def reset_aspect(project, index):
    keys = copy.deepcopy(project.keyframes)
    keys[index].aspect_ratio = project.standard_aspect
    return keys


def selection_index(selected):
    return int(selected[0]) if selected else None


def move_history(redo, *, ready, sync, move, restore, empty):
    if not ready():
        return
    sync()
    state = move(redo)
    if state is None:
        empty(redo)
        return
    restore(state, redo)
