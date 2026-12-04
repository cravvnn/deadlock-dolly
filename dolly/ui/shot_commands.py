"""Shared shot-edit transactions; no Tk or engine access.

Desktop and native actions reach these through the same application adapters.
The caller owns prompts, publication, UI refresh and controller capture.
"""
import copy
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
        # Shift by whole ticks; any sub-tick remainder stays on the new first
        # camera so no camera moves off its replay tick.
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
    """Shift a track, retaining its evaluated value at the new shot start."""
    kept = []
    boundary = None
    for key in sorted(track.keys, key=lambda key: key.time):
        time = key.time - offset
        if time <= 0:
            # Earlier keys collapse to the original evaluator's cut value.
            boundary = key
        else:
            kept.append(TrackKey(time, key.value))
    if boundary is not None:
        kept.insert(0, TrackKey(0.0, boundary_value))
    track.keys = kept


# Stage + Anim: a capture within this many seconds of an existing camera
# updates that camera in place instead of adding a twin beside it.
ANIM_CAPTURE_TOLERANCE = 0.02


def anim_capture_plan(keyframes, playhead, tolerance=ANIM_CAPTURE_TOLERANCE):
    """Where a Stage + Anim capture at ``playhead`` lands: ``("replace",
    index, time)`` for the nearest camera within ``tolerance`` (its time is
    kept), else ``("append", None, playhead)`` (or ``"start"`` with no camera
    yet); the key is then inserted sorted by time."""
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


def finish_capture(candidate, action, key, tick, selected=None):
    if action == "start":
        candidate.keyframes = [key]
        if tick is not None:
            candidate.start_tick = int(tick)
        candidate.interpolation = NEW_SHOT_INTERPOLATION
    elif action == "replace":
        # Recapturing the view changes its pose, not the user's saved movement
        # intent. New cameras still start with automatic handles.
        key.tangents = copy.deepcopy(candidate.keyframes[selected].tangents)
        replaced = candidate.keyframes[selected]
        key.ease = replaced.ease
        key.ease_bezier = replaced.ease_bezier
        key.source_blend = replaced.source_blend
        if replaced.source == "attach" and key.source != "attach":
            # A captured view is a free pose. The camera stays on its target
            # with the same point and offsets; only the saved pose is new.
            key.source, key.attach = "attach", copy.deepcopy(replaced.attach)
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
    # Synchronize valid option edits before moving; no-op edits preserve Redo.
    sync()
    state = move(redo)
    if state is None:
        empty(redo)
        return
    restore(state, redo)
