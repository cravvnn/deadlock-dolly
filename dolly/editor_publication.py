"""Read desktop state and publish cached native-editor blocks in wire order."""
from __future__ import annotations

import logging
import secrets
import time

LOG = logging.getLogger("dolly.editor_session")


from . import editor_view


def _bridge(app):
    if app.controller.status().get('game_running') is False:
        return None
    return app.controller._native_bridge()


def _value(app, name, default=None):
    value = getattr(app, name, default)
    return value.get() if hasattr(value, "get") else value


def _control(app, name):
    try:
        return _value(app, name, editor_view.MISSING)
    except Exception as exc:
        # Preserve the normalizer's original per-field exception policy.
        return editor_view.ReadError(exc)


def _playback_values(app):
    controls = editor_view.EditorControls(
        speed=_control(app, "speed"),
        rate=_control(app, "rate"),
    )
    return editor_view.playback_values(controls, getattr(app, "_native_editor_config_cache", None))


def _video_values(app):
    controls = editor_view.EditorControls(
        video_fps=_control(app, "video_fps"),
        video_bitrate=_control(app, "video_bitrate"),
        video_codec=_control(app, "video_codec"),
        video_fixed_step=_control(app, "video_fixed_step"),
        video_depth=_control(app, "video_depth"),
        video_depth_exr=_control(app, "video_depth_exr"),
        video_export_speed=_control(app, "video_export_speed"),
    )
    return editor_view.video_values(controls, getattr(app, "_native_editor_config_cache", None))


def _pov_duration(app):
    plan = demo_range_plan(app)
    if plan.get("on") and plan.get("ok") and plan.get("source") in ("pov", "bone"):
        # "Use In/Out range": the POV / bone take lasts exactly the range.
        return float(plan["seconds"])
    controls = editor_view.EditorControls(
        video_pov_duration=_control(app, "video_pov_duration"),
    )
    return editor_view.pov_duration(controls, getattr(app, "_native_editor_config_cache", None))


def export_source(app) -> str:
    """The camera source a recording would use: ``pov``, ``bone`` or ``path``."""
    if _value(app, "video_source", "Camera path") == "Player POV":
        return "pov"
    keys = getattr(getattr(app, "project", None), "keyframes", None) or ()
    if len(keys) == 1 and getattr(keys[0], "source", None) == "attach":
        return "bone"
    return "path"


def demo_range_plan(app) -> dict:
    """What "Use In/Out range" would record for the current export source
    (``ok`` / ``reason``, plus ``on`` when the toggle is set)."""
    from .demo_loop import range_export_window
    controller = getattr(app, "controller", None)
    status_fn = getattr(controller, "demo_workspace_status", None)
    try:
        status = status_fn() if callable(status_fn) else {}
    except Exception:  # noqa: BLE001 - an estimate never fails a publish
        status = {}
    if not status.get("available") or not status.get("loop_complete"):
        return {"ok": False, "on": False, "available": False}
    source = export_source(app)
    project = getattr(app, "project", None)
    rate = status.get("tick_rate") or getattr(project, "tick_rate", None)
    start_tick = getattr(project, "start_tick", None)
    duration = None
    speed_map = None
    if project is not None and source == "path":
        try:
            duration = float(project.duration) if project.is_playable_shot() else None
            if duration is not None and getattr(project, "speed_keys", None):
                from . import speed_curve
                speed_map = speed_curve.project_map(project)
        except Exception:  # noqa: BLE001 - an unplayable shot has no window
            duration = None
    plan = range_export_window(source, in_tick=status["in_tick"], out_tick=status["out_tick"],
                               tick_rate=rate, start_tick=start_tick, duration=duration,
                               speed_map=speed_map)
    raw_ticks = int(status["out_tick"]) - int(status["in_tick"])
    range_ticks = (max(1, int(round(float(plan["seconds"]) * float(rate))))
                   if plan.get("ok") and plan.get("seconds") else raw_ticks)
    plan.update(source=source, available=True, on=bool(status.get("export_range")),
                range_ticks=range_ticks)
    return plan


def _demo_workspace_keys(app):
    from .demo_workspace_wire import keys_from_bindings
    settings = getattr(app, "app_settings", None)
    return keys_from_bindings(getattr(settings, "action_bindings", None) or {})


def demo_workspace_fields(app) -> dict:
    """The DLYDWS01 fields for the open replay (``flags = 0`` in a Stage or
    without a replay)."""
    from . import demo_workspace_wire as wire
    controller = getattr(app, "controller", None)
    status_fn = getattr(controller, "demo_workspace_status", None)
    try:
        status = status_fn() if callable(status_fn) else {}
    except Exception:  # noqa: BLE001 - no workspace, no block
        LOG.debug("Replay workspace status unavailable", exc_info=True)
        status = {}
    if not status.get("available"):
        return {"flags": 0, "keys": _demo_workspace_keys(app)}
    plan = demo_range_plan(app)
    flags = wire.FLAG_AVAILABLE
    flags |= wire.FLAG_LOOP_ON if status.get("loop_enabled") else 0
    flags |= wire.FLAG_LOOP_HELD if status.get("loop_held") else 0
    flags |= wire.FLAG_SEAMLESS if status.get("seamless") else 0
    flags |= wire.FLAG_RANGE_ON if status.get("export_range") else 0
    flags |= wire.FLAG_RANGE_OK if plan.get("ok") else 0
    flags |= wire.FLAG_READ_ONLY if status.get("read_only") else 0
    markers = [(m["tick"], m["color"], m["label"]) for m in status.get("markers", [])][:wire.MAX_MARKERS]
    return {"flags": flags, "in_tick": status.get("in_tick"), "out_tick": status.get("out_tick"),
            "resume_tick": status.get("resume_tick"), "markers": markers,
            "keys": _demo_workspace_keys(app),
            "range_ticks": plan.get("range_ticks", 0) if plan.get("ok") else 0}


def publish_demo_workspace(app, bridge=None, *, force=False):
    """Publish the replay loop / bookmark block (DLYDWS01) when it changed."""
    if bridge is None:
        try:
            bridge = _bridge(app)
        except Exception:  # noqa: BLE001 - no game, no block
            return False
    publish = getattr(bridge, "configure_demo_workspace", None)
    if not callable(publish):
        return False
    fields = demo_workspace_fields(app)
    content = repr(sorted(fields.items()))
    if (not force and getattr(app, "_native_demo_workspace_bridge", None) is bridge
            and getattr(app, "_native_demo_workspace_cache", None) == content):
        return False
    revision = (int(getattr(app, "_demo_workspace_revision", 0)) + 1) & 0xFFFFFFFF
    try:
        publish(revision=revision, **fields)
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Replay workspace publish deferred", exc_info=True)
        return False
    app._demo_workspace_revision = revision
    app._native_demo_workspace_bridge, app._native_demo_workspace_cache = bridge, content
    return True


def _attach_state(app, selected, count):
    return editor_view.attach_state(app.project, getattr(app, "attach_roster", None), selected, count)


def visualization_session(app):
    """Stable opened-shot identity, renewed by ShotHistory.reset."""
    history = getattr(app, "shot_history", None)
    session_id = getattr(history, "session_id", None)
    if isinstance(session_id, int) and not isinstance(session_id, bool) and 0 < session_id <= 0xFFFFFFFFFFFFFFFF:
        return session_id
    # A missing journal means there can be no editable native curve. Keep
    # read-only publications identified without retaining a mutable project.
    if not getattr(app, "_native_curve_readonly_session", None):
        app._native_curve_readonly_session = secrets.randbits(64) or 1
    return app._native_curve_readonly_session


def _camera_signature(project):
    """Primitives of the shot's cameras and cut strips (DLYCUT01 and the
    cut-assembled guide path change with them)."""
    cameras = getattr(project, "cameras", None) or ()
    cuts = getattr(project, "camera_cuts", None) or ()
    active_keys = len(getattr(project, "keyframes", None) or ())
    # The speed curve rides in DLYTME01 beside the cut blends.
    speed = tuple((key.time_s, key.speed, key.ease)
                  for key in getattr(project, "speed_keys", None) or ())
    if not cameras and not cuts:
        return (active_keys, speed) if speed else (active_keys,)
    return (getattr(project, "active_camera_id", 0), active_keys,
            tuple((camera.id, camera.name, repr(camera.keyframes)) for camera in cameras),
            tuple((cut.cam_id, cut.start_s, cut.duration_s,
                   getattr(cut, "blend_s", 0.0), getattr(cut, "blend_ease", "smooth"))
                  for cut in cuts), speed)


def _configure_visualization(app, bridge, active, selected):
    publish = getattr(bridge, "publish_visualization", None)
    if publish is None:
        return
    project = app.project
    revision = getattr(getattr(app, "shot_history", None), "revision", 0)
    session_id = visualization_session(app)
    # Keep primitives, not mutable Keyframe objects: replacing an in-place
    # camera must invalidate the published guides. The native path limit also
    # bounds work on the Tk thread for oversized, console-only projects.
    from .native_path import CHANNELS, MAX_CAMERA_KEYS
    from .path import channel_value
    keys = (tuple((key.time, key.source, key.lens_scale, key.ease, key.ease_bezier,
                   *(channel_value(key, name) for name in CHANNELS),
                   tuple((name, tangent.mode, tangent.incoming, tangent.outgoing)
                         for name, tangent in sorted(key.tangents.items())))
                  for key in project.keyframes)
            if len(project.keyframes) <= MAX_CAMERA_KEYS else len(project.keyframes))
    signature = (active, selected, revision, session_id, project.interpolation, project.rotation_mode,
                 project.lens_interpolation, project.standard_aspect, project.duration, keys,
                 _camera_signature(project))
    if (getattr(app, "_native_visualization_bridge", None) is bridge
            and getattr(app, "_native_visualization_cache", None) == signature):
        return
    # Remember failures too. Guides are optional; a malformed/oversized shot
    # must not retry compilation or flood logs on every editor poll.
    app._native_visualization_bridge = bridge
    app._native_visualization_cache = signature
    try:
        if publish(project, enabled=active, selected_camera=selected, revision=revision,
                   session_id=session_id) is False:
            details = bridge.visualization_diagnostics()
            LOG.warning("Path guides unavailable: %s", details.get("error") or "publication failed")
    except (RuntimeError, ValueError, OSError) as exc:
        LOG.warning("Path guides unavailable: %s", exc)


def _face_bar_uid(app, timeline):
    """The character whose facial keys the Anim dock's Face bar shows: the
    selected placed character when it has face keys, else the first one that
    does (0 when none)."""
    from .anim_audio import _FACE_GROUPS
    poses = timeline.get("poses", []) if isinstance(timeline, dict) else []
    keyed = [p.get("uid") for p in poses if isinstance(p, dict) and isinstance(p.get("pose"), dict)
             and any(group in p["pose"] for group in _FACE_GROUPS)]
    if not keyed:
        return 0
    objects = list(getattr(getattr(app, "project", None), "objects", None) or [])
    index = getattr(app, "_scene_selected", -1)
    if isinstance(index, int) and 0 <= index < len(objects):
        uid = getattr(objects[index], "uid", 0)
        if uid in keyed:
            return uid
    return keyed[0]


def _face_capture_state(app):
    """(active, recording) of the desktop Face Capture window."""
    window = getattr(app, "_face_capture_window", None)
    if window is None or getattr(window, "_closed", False):
        return False, False
    recording = bool(getattr(window, "_recording", False))
    active = recording or getattr(window, "_active_source", None) is not None
    return bool(active), recording


def anim_audio_values(app):
    """What the DLYAUD01 block carries for ``app`` (editor_wire.pack_anim_audio)."""
    from . import anim_audio, anim_timeline
    project = getattr(app, "project", None)
    try:
        track = anim_audio.validate(getattr(project, "anim_audio", None))
    except (TypeError, ValueError):
        track = None
    timeline = getattr(project, "anim_timeline", None) or {}
    face_peaks: list[float] = []
    uid = _face_bar_uid(app, timeline)
    if uid:
        duration, _loop = anim_timeline.settings(timeline)
        key = (uid, duration, repr(timeline.get("poses")))
        cached = getattr(app, "_anim_face_bar_cache", None)
        if cached is not None and cached[0] == key:
            face_peaks = cached[1]
        else:
            try:
                face_peaks, _spans = anim_audio.compute_face_activity_bars(timeline, uid, duration)
            except (TypeError, ValueError):
                face_peaks = []
            app._anim_face_bar_cache = (key, face_peaks)
    active, recording = _face_capture_state(app)
    wave_peaks: list[float] = []
    wave_rms: list[float] = []
    wave_token = None
    if track and track.get("path"):
        cached_wave = getattr(app, "_anim_audio_wave_cache", None)
        if cached_wave is not None and cached_wave[0] == track["path"]:
            wave_peaks, wave_rms = cached_wave[1], cached_wave[2]
            wave_token = (cached_wave[0], len(wave_peaks), len(wave_rms))
    clip_peaks: dict[str, list[float]] = {}
    if track and track.get("clips"):
        cache = getattr(app, "_anim_clip_peaks_cache", None)
        if not isinstance(cache, dict):
            cache = {}
            app._anim_clip_peaks_cache = cache
        for clip in track["clips"]:
            cpath = clip.get("path") or ""
            if not cpath or cpath in clip_peaks:
                continue
            cached_p = cache.get(cpath)
            if cached_p is None:
                cached_p = _read_wav_mini_peaks(cpath, bars=16)
                cache[cpath] = cached_p
            if cached_p:
                clip_peaks[cpath] = cached_p
    audition = dict(getattr(app, "_anim_audition_state", None) or {})
    return {"track": track, "face_peaks": list(face_peaks),
            "face_cap_active": active, "face_cap_recording": recording,
            "remote_play_seq": int(getattr(app, "_anim_remote_play_seq", 0) or 0) & 0xFFFFFFFF,
            "remote_play_want": bool(getattr(app, "_anim_remote_play_want", False)),
            "wave_peaks": wave_peaks, "wave_rms": wave_rms, "_wave_token": wave_token,
            "clip_peaks": clip_peaks, "audition": audition}


def _read_wav_mini_peaks(path: str, *, bars: int = 16) -> list[float]:
    """Fast pure-Python peak envelope for short WAV clips (for in-game Voice/SFX pills)."""
    import struct as _struct
    import wave as _wave
    from pathlib import Path as _Path
    try:
        p = _Path(path)
        if not p.is_file() or p.suffix.casefold() != ".wav":
            return []
        with _wave.open(str(p), "rb") as wf:
            nframes = wf.getnframes()
            sw = wf.getsampwidth()
            nch = wf.getnchannels()
            if nframes <= 0 or sw != 2 or nch <= 0:
                return []
            raw = wf.readframes(min(nframes, 48000 * 15))
        total_samples = len(raw) // (2 * nch)
        if total_samples <= 0:
            return []
        stride = max(1, total_samples // (bars * 64))
        vals = _struct.unpack(f"<{len(raw) // 2}h", raw)
        out: list[float] = []
        for b in range(bars):
            i0 = (b * total_samples) // bars
            i1 = max(i0 + 1, ((b + 1) * total_samples) // bars)
            peak = 0
            for f in range(i0, i1, stride):
                s = abs(vals[f * nch])
                if s > peak:
                    peak = s
            out.append(round(min(1.0, peak / 32768.0), 3))
        top = max(out, default=0.0)
        if top > 0.05:
            out = [round(min(1.0, v / top), 3) for v in out]
        return out
    except Exception:
        return []


def _anim_audio_signature(values):
    aud = values.get("audition") or {}
    return (repr(values["track"]), tuple(values["face_peaks"]), values["face_cap_active"],
            values["face_cap_recording"], values["remote_play_seq"], values["remote_play_want"],
            values.get("_wave_token"),
            tuple(sorted((k, tuple(v)) for k, v in (values.get("clip_peaks") or {}).items())),
            bool(aud.get("playing")), aud.get("label", ""), int(aud.get("seq", 0) or 0))


def post_fx_warp_hold(app) -> bool:
    """Whether a layered export or a still is recording: the lens warp holds off
    so the Color take stays aligned with its extra layers."""
    return bool(getattr(app, "_base_capture", None) is not None
                or getattr(app, "_layer_queue", None)
                or getattr(app, "_active_layer_take", None)
                or getattr(app, "_still_run", None) is not None)


def publish_post_fx(app, bridge=None, *, force=False):
    """Publish the shot's Post-FX (DLYPFX01) when it, the warp hold or the
    bridge changed since the last publish."""
    from . import post_fx
    if bridge is None:
        try:
            bridge = _bridge(app)
        except Exception:  # noqa: BLE001 - no game, no block
            return False
    publish = getattr(bridge, "configure_post_fx", None)
    if not callable(publish):
        return False
    settings = getattr(getattr(app, "project", None), "post_fx", post_fx.POST_FX_DEFAULT)
    if not isinstance(settings, post_fx.PostFx):
        settings = post_fx.POST_FX_DEFAULT
    state = (settings, post_fx_warp_hold(app))
    if (not force and getattr(app, "_native_post_fx_bridge", None) is bridge
            and getattr(app, "_native_post_fx_cache", None) == state):
        return False
    try:
        publish(settings, warp_hold=state[1])
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Post-FX publish deferred", exc_info=True)
        return False
    app._native_post_fx_bridge, app._native_post_fx_cache = bridge, state
    return True


# How often the replay stream's live effect list is re-read while the
# editor runs (the FX drawer's rows follow the tick at this rate).
FX_LIST_INTERVAL = 0.25


def apply_fx_filter(app, *, force=False):
    """Send the shot's effective FX filter (saved filter plus session solo) to
    the game when it, or the game session, changed. Runs on the operation
    worker; while another operation runs it retries on the next publish."""
    from .editor_dispatch import fx_filter_effective
    from .export_timing import console_connected
    controller = getattr(app, "controller", None)
    apply = getattr(controller, "apply_fx_filter", None)
    if not callable(apply):
        return False
    fx = fx_filter_effective(app)
    fast = getattr(controller, "_fast", None)
    console = getattr(controller, "_console", None)
    alive = getattr(controller, "_alive", None)
    console_ready = bool(console_connected(console) and (alive() if callable(alive) else True))
    signature = (fx, id(getattr(controller, "_session", None)),
                 id(fast) if fast is not None and getattr(fast, "attached", False) else None,
                 id(console) if console_ready else None)
    if not force and getattr(app, "_fx_filter_applied", None) == signature:
        return False
    if not force and getattr(app, "_fx_filter_failed_sig", None) == signature:
        return False
    if not fx.active and getattr(controller, "_fx_filter", None) is None \
            and not getattr(controller, "_particles_hidden_restore", None):
        # Nothing was ever filtered: nothing to send or restore.
        app._fx_filter_applied = signature
        app._fx_filter_failed_sig = None
        return False
    submit = getattr(app, "_submit", None)
    if callable(submit):
        if getattr(app, "busy", False):
            return False
        def run():
            try:
                result = apply(fx)
            except Exception:
                if getattr(app, "_fx_filter_applied", None) == signature:
                    app._fx_filter_applied = None
                app._fx_filter_failed_sig = signature
                raise
            app._fx_filter_applied = signature
            app._fx_filter_failed_sig = None
            return result
        if submit("Applying the FX filter", run) is False:
            return False
        return True
    try:
        apply(fx)
    except Exception:  # noqa: BLE001 - a closed game must never break an edit
        LOG.debug("FX filter apply deferred", exc_info=True)
        return False
    app._fx_filter_applied = signature
    app._fx_filter_failed_sig = None
    return True


def _fx_filter_key(app) -> int:
    """The FX filter chord as vk | modifiers << 16 (0 when cleared)."""
    settings = getattr(app, "app_settings", None)
    bindings = getattr(settings, "action_bindings", None) or {}
    binding = bindings.get("scene_fx_filter")
    if binding is None:
        return 0
    try:
        return int(binding.vk) | (int(binding.modifiers) << 16)
    except (AttributeError, TypeError, ValueError):
        return 0


def fx_filter_items(app, *, force=False):
    """The effects the FX filter lists: the Stage's placed FX cues, or the
    replay stream's systems around the handed tick (re-read at most every
    ``FX_LIST_INTERVAL``). Returns ``(items, available, stage, tick)``."""
    from . import fx_filter
    controller = getattr(app, "controller", None)
    if getattr(controller, "_stage_map", None):
        from .editor_dispatch import anim_idle
        anim = getattr(app.project, "anim_timeline", None) or anim_idle(app) or {}
        playhead = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
        owners = {int(obj.uid): str(obj.name) for obj in (getattr(app.project, "objects", None) or ())
                  if getattr(obj, "uid", 0)}
        return fx_filter.stage_items(anim.get("fx", []), playhead, owners), True, True, \
            int(playhead * 1000)
    list_fx = getattr(controller, "replay_fx_list", None)
    if not callable(list_fx):
        return [], False, False, 0
    now = time.monotonic()
    cached = getattr(app, "_fx_list_cache", None)
    if not force and cached is not None and now - getattr(app, "_fx_list_at", 0.0) < FX_LIST_INTERVAL:
        return cached
    reply = list_fx()
    if reply is None:
        result = ([], False, False, 0)
    else:
        result = (fx_filter.items_from_server(reply), True, False, int(reply.get("tick", 0) or 0))
    app._fx_list_cache, app._fx_list_at = result, now
    return result


def publish_fx_filter(app, bridge=None, *, force=False):
    """Publish the live FX filter block (DLYFXF01) when its rows, the filter,
    the chord or the bridge changed."""
    from . import fx_filter
    from .editor_dispatch import fx_filter_effective
    if bridge is None:
        try:
            bridge = _bridge(app)
        except Exception:  # noqa: BLE001 - no game, no block
            return False
    publish = getattr(bridge, "configure_fx_filter", None)
    if not callable(publish):
        return False
    fx = fx_filter_effective(app)
    try:
        items, available, stage, tick = fx_filter_items(app, force=force)
    except Exception:  # noqa: BLE001 - a stream hiccup keeps the last rows
        LOG.debug("FX list unavailable", exc_info=True)
        items, available, stage, tick = [], False, False, 0
    rows = fx_filter.rows(items, fx) if available else []
    key = _fx_filter_key(app)
    content = (tuple(rows), fx, available, stage, key)
    if (not force and getattr(app, "_native_fx_filter_bridge", None) is bridge
            and getattr(app, "_native_fx_filter_cache", None) == content):
        return False
    revision = (int(getattr(app, "_fx_filter_revision", 0)) + 1) & 0xFFFFFFFF
    try:
        publish(items, fx, available=available, stage=stage, revision=revision, tick=tick, key=key)
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("FX filter publish deferred", exc_info=True)
        return False
    app._fx_filter_revision = revision
    app._fx_filter_rows = [item for item, _flags in rows]
    app._native_fx_filter_bridge, app._native_fx_filter_cache = bridge, content
    return True


def configure(app):
    # After close() the controller still reports the editor active until its
    # disconnect finishes; never re-enable it while that close runs.
    if getattr(app, "_refreshing_shot_history", False) or getattr(app, "_editor_closed", False):
        return
    bridge = _bridge(app)
    if bridge is None or getattr(app, "closed", False):
        return
    # The shot's grade shows whether or not the in-game editor is open.
    publish_post_fx(app, bridge)
    # So does its FX filter: the game withholds what it hides, and the Stage
    # FX spawner reads the published block.
    apply_fx_filter(app)
    publish_fx_filter(app, bridge)
    # The replay loop region and bookmarks (flags 0 in a Stage / without a replay).
    publish_demo_workspace(app, bridge)
    status = app.controller.status()
    was_active = bool(getattr(app, "native_editor_active", False))
    active = bool(was_active or status.get("native_editor_active"))
    active = active and bool(status.get("connected"))
    if not active and getattr(app, "_bone_picker_context", None):
        # A lost editor never sends the picker's finish/cancel event, and an
        # open picker blocks every desktop operation, including Connect.
        from .bone_picker import discard
        discard(app)
    # start_flight enables native input before its acknowledgement reaches the
    # controller. Do not turn it off while the startup worker is still arming.
    if not active and not was_active:
        return
    if not active:
        app.native_editor_active = False
    if active and not getattr(app, "native_editor_active", False):
        app.native_editor_active = True
        if hasattr(app, "_disable_external_input"):
            app._disable_external_input()
    settings = app.app_settings
    count = len(app.project.keyframes)
    selected = app._selection_index(app.camera_tree)
    selected = selected if selected is not None and 0 <= selected < count else 0
    playhead = float(_value(app, "shot_time", 0) or 0)
    playback_speed, playback_rate = _playback_values(app)
    video_fps, video_bitrate, video_encoder, video_fixed_step, video_speed, video_depth, video_depth_exr = _video_values(app)
    stage_active = bool(status.get("stage_map"))
    values = editor_view.editor_values(
        active=active, settings=settings, project=app.project, selected=selected,
        count=count, playhead=playhead, status=status, busy=app.busy,
        playback=(playback_speed, playback_rate),
        video=(video_fps, video_bitrate, video_encoder, video_fixed_step, video_speed, video_depth, video_depth_exr),
        message=str(_value(app, "status_text", "")),
        video_pov=_value(app, "video_source", "Camera path") == "Player POV",
        pov_duration=_pov_duration(app),
        layers={layer: _value(app, "video_layer_" + layer, False) for layer in ("world", "players", "effects", "sky")},
        video_ae_camera=bool(_value(app, "video_ae_camera", False)),
        video_usd_camera=bool(_value(app, "video_usd_camera", False)),
        video_sfx_ref=stage_active and bool(_value(app, "video_sfx_ref", False)),
        video_clean_world_plate=bool(_value(app, "video_clean_world_plate", False)),
        renderlock_exporting=bool(getattr(app, "_renderlock_cancel", None) is not None and app.busy),
    )
    # Motion blur (B-18): the Export drawer mirrors the desktop row's choice;
    # native shows it inert without Fixed-step or with the Players layer.
    from . import shutter
    values["video_shutter_samples"] = shutter.parse_samples(_value(app, "video_shutter_samples", "Off"))
    values["video_shutter_angle"] = shutter.parse_angle(_value(app, "video_shutter_angle", "180°"))
    # A Stage session (no replay) hides the native Replay-only controls and
    # keeps the stage fixed-step rate in sync with controller export timing.
    values["stage"] = stage_active
    # One snapshot of the export timing, read and published under its lock so
    # the worker's suspend / resume can never be overwritten by a stale read.
    from .export_timing import stage_fixed_step_rate, timing_lock
    with timing_lock(app.controller):
        values["stage_fixed_step_fps"] = stage_fixed_step_rate(app.controller) if stage_active else 0
        # A UI refresh must not overwrite an owner chosen by F7/F8/F9 in-game.
        # Explicit owner changes are handled only by command transitions below.
        if getattr(app, "_native_editor_config_cache", None) != values or getattr(app, "_native_editor_bridge", None) is not bridge:
            bridge.configure_editor(**values)
            app._native_editor_config_cache = values
            app._native_editor_bridge = bridge
    _configure_visualization(app, bridge, active, selected)
    from . import curve_preview
    curve_preview.configure(app, bridge, active=active, selected=selected)
    publish_cameras = getattr(bridge, "configure_editor_cameras", None)
    history = getattr(app, "shot_history", None)
    if callable(publish_cameras) and history is not None:
        from .editor_wire import CAMERA_LIST_COUNT
        first = getattr(app, "_native_camera_page", 0)
        first = min(first, max(0, count - CAMERA_LIST_COUNT))
        if first % CAMERA_LIST_COUNT:
            first = max(0, count - CAMERA_LIST_COUNT)
        if selected != getattr(app, "_native_camera_selected", None) and not first <= selected < first + CAMERA_LIST_COUNT:
            first = min(selected // CAMERA_LIST_COUNT * CAMERA_LIST_COUNT, max(0, count - CAMERA_LIST_COUNT))
        app._native_camera_selected = selected
        app._native_camera_page = first
        camera_values = (history.revision, first, history.can_undo, history.can_redo)
        if (getattr(app, "_native_cameras_bridge", None) is not bridge
                or getattr(app, "_native_cameras_cache", None) != camera_values):
            publish_cameras(app.project, history.revision, first,
                            can_undo=history.can_undo, can_redo=history.can_redo)
            app._native_cameras_bridge, app._native_cameras_cache = bridge, camera_values
    # The in-game Scene drawer shows the shot's weather from the published block.
    publish_weather = getattr(bridge, "set_weather", None)
    if callable(publish_weather):
        weather_start = (0 if getattr(getattr(app, "controller", None), "_stage_map", None)
                         else app.project.start_tick)
        signature = (app.project.weather, weather_start)
        if (getattr(app, "_native_weather_cache", None) != signature
                or getattr(app, "_native_weather_bridge", None) is not bridge):
            publish_weather(app.project.weather, weather_start)
            app._native_weather_cache, app._native_weather_bridge = signature, bridge
    # Hero tracks: the open replay's track store (the game fills it whenever the replay
    # plays, whatever the weather) and the shot's time window it draws tracks for.
    publish_trails = getattr(bridge, "set_hero_trails", None)
    window_of = getattr(app, "_hero_tracks_window", None)
    if callable(publish_trails) and callable(window_of):
        signature = window_of()
        if (getattr(app, "_native_trails_cache", None) != signature
                or getattr(app, "_native_trails_bridge", None) is not bridge):
            store, _start, _end, replay = signature
            # Tracks anywhere in the replay: the game uploads what can show around the moment.
            publish_trails(store_path=store, window_start=0.0, window_end=1e7, replay=replay)
            app._native_trails_cache, app._native_trails_bridge = signature, bridge
        if signature[3]:
            # The replay's own hero positions, read once in the background (the game adopts
            # them into the store when they are ready).
            from .replay_tracks import READER
            READER.request(signature[3])
    publish_lite = getattr(bridge, "configure_lite_replay", None)
    if callable(publish_lite) and history is not None:
        fast_status_fn = getattr(getattr(app, "controller", None), "fast_replay_status", None)
        fast_status = fast_status_fn() if callable(fast_status_fn) else {}
        classic_f9 = bool(isinstance(fast_status, dict) and fast_status.get("classic_f9"))
        can_return_fast = bool(isinstance(fast_status, dict) and fast_status.get("can_return"))
        signature = (history.revision, app._native_camera_page, app.project.start_tick,
                     app.project.tick_rate, status.get("total_ticks"), classic_f9, can_return_fast)
        if getattr(app, "_lite_replay_cache", None) != signature or getattr(app, "_lite_replay_bridge", None) is not bridge:
            try:
                publish_lite(
                    app.project,
                    history.revision,
                    app._native_camera_page,
                    status.get("total_ticks"),
                    classic_f9=classic_f9,
                    can_return_fast=can_return_fast,
                )
            except TypeError:
                publish_lite(app.project, history.revision, app._native_camera_page, status.get("total_ticks"))
            app._lite_replay_cache, app._lite_replay_bridge = signature, bridge
    publish_grid = getattr(bridge, "configure_framing_grid", None)
    publish_events = getattr(bridge, 'configure_replay_events', None)
    if callable(publish_events) and active:
        from .replay_events import ReplayEventReader
        reader = getattr(app, '_replay_event_reader', None)
        if reader is None:
            reader = app._replay_event_reader = ReplayEventReader()
        index = reader.snapshot(getattr(app.controller, '_demo', None))
        if (getattr(app, '_replay_events_cache', None) != index
                or getattr(app, '_replay_events_bridge', None) is not bridge):
            publish_events(index)
            app._replay_events_cache, app._replay_events_bridge = index, bridge
    if callable(publish_grid):
        grid_binding = settings.action_bindings.get("framing_grid")
        from .cinema import FramingGuide
        guide = getattr(app, "framing_guide", None)
        if not isinstance(guide, FramingGuide):
            guide = FramingGuide()
        grid = (active, bool(settings.framing_grid_enabled), grid_binding, guide)
        if (getattr(app, "_native_grid_bridge", None) is not bridge
                or getattr(app, "_native_grid_cache", None) != grid):
            if guide == FramingGuide():
                publish_grid(enabled=active and grid[1], binding=grid_binding)
            else:
                publish_grid(enabled=active and grid[1], binding=grid_binding, guide=guide)
            app._native_grid_bridge, app._native_grid_cache = bridge, grid
    publish_cinema = getattr(bridge, "configure_cinema", None)
    if callable(publish_cinema):
        from .cinema import CINEMA_DEFAULT, CinemaSettings
        cinema_settings = getattr(app.project, "cinema", CINEMA_DEFAULT)
        if not isinstance(cinema_settings, CinemaSettings):
            cinema_settings = CINEMA_DEFAULT
        if (getattr(app, "_native_cinema_bridge", None) is not bridge
                or getattr(app, "_native_cinema_cache", None) != cinema_settings):
            publish_cinema(cinema_settings)
            app._native_cinema_bridge, app._native_cinema_cache = bridge, cinema_settings
    publish_level = getattr(bridge, "configure_level_view", None)
    if callable(publish_level):
        level = (active, settings.action_bindings.get("level_view"),
                 round(float(getattr(app.project, "standard_aspect", 0.0) or 0.0), 6))
        if (getattr(app, "_native_level_bridge", None) is not bridge
                or getattr(app, "_native_level_cache", None) != level):
            publish_level(binding=level[1] if active else None,
                          standard_aspect=level[2] if active else None)
            app._native_level_bridge, app._native_level_cache = bridge, level
    publish_scene_keys = getattr(bridge, "configure_scene_keys", None)
    if callable(publish_scene_keys):
        from .editor_actions import SCENE_BUILDER_ACTIONS
        scene_keys = {name: settings.action_bindings.get(name) for name in SCENE_BUILDER_ACTIONS}
        cached = tuple(scene_keys[name] for name in SCENE_BUILDER_ACTIONS)
        if (getattr(app, "_native_scene_keys_bridge", None) is not bridge
                or getattr(app, "_native_scene_keys_cache", None) != cached):
            publish_scene_keys(scene_keys)
            app._native_scene_keys_bridge, app._native_scene_keys_cache = bridge, cached
    publish_debug_view = getattr(bridge, "configure_editor_debug_view", None)
    if callable(publish_debug_view):
        from .debug_view import DEBUG_VIEW_DEFAULT, DEBUG_VIEW_IDS
        from .video_export import ACTIVE_STATES
        current_view = status.get("debug_view", DEBUG_VIEW_DEFAULT)
        view_index = DEBUG_VIEW_IDS.index(current_view) if current_view in DEBUG_VIEW_IDS else 0
        video_export = getattr(app, "video_export", None)
        recording = video_export.status().get("state") if video_export is not None else None
        debug_available = (
            active
            and not app.busy
            and not getattr(app, "playing", False)
            and not status.get("playing")
            and status.get("startup_stage") in ("replay_ready", "editing_ready")
            and recording not in ACTIVE_STATES
            and not getattr(app, "_layer_queue", None)
            and not getattr(app, "_active_layer_take", None)
            and getattr(app, "_renderlock_cancel", None) is None
        )
        exposure_pin = float(status.get("exposure_pin", 0.0) or 0.0)
        debug_state = (view_index, bool(debug_available), round(exposure_pin, 2))
        if (getattr(app, "_native_debug_view_bridge", None) is not bridge
                or getattr(app, "_native_debug_view_cache", None) != debug_state):
            try:
                publish_debug_view(view_index, available=bool(debug_available), exposure_pin=exposure_pin)
            except TypeError:
                publish_debug_view(view_index, available=bool(debug_available))
            app._native_debug_view_bridge, app._native_debug_view_cache = bridge, debug_state
    publish_dof = getattr(bridge, "configure_editor_dof", None)
    if callable(publish_dof):
        from .editor_dof import published_values_at
        dof = (active, published_values_at(app.project, max(0.0, playhead)))
        if (getattr(app, "_native_dof_bridge", None) is not bridge
                or getattr(app, "_native_dof_cache", None) != dof):
            publish_dof(dof[1], enabled=active)
            app._native_dof_bridge, app._native_dof_cache = bridge, dof
    publish_citadel = getattr(bridge, "configure_editor_citadel_dof", None)
    if callable(publish_citadel):
        from .editor_dof import published_citadel_values_at
        enabled, sensor, focus = published_citadel_values_at(app.project, max(0.0, playhead))
        citadel = (active, enabled, round(sensor, 6), round(focus, 6))
        if (getattr(app, "_native_citadel_dof_bridge", None) is not bridge
                or getattr(app, "_native_citadel_dof_cache", None) != citadel):
            publish_citadel(sensor, focus, available=active, enabled=active and enabled)
            app._native_citadel_dof_bridge, app._native_citadel_dof_cache = bridge, citadel
    publish_objects = getattr(bridge, "configure_object_picker", None)
    if callable(publish_objects) and active:
        from .editor_actions import OBJECT_PICKER_ENABLED
        objects = list(getattr(app.project, "objects", None) or [])
        # WIP integration: never let the mode open or a binding reach native
        # while disabled, so its key cannot fire in a published build.
        open_ = OBJECT_PICKER_ENABLED and bool(getattr(app, "object_picker_open", False))
        payload = (tuple((o.library_id, o.model, tuple(o.position), tuple(o.angles), o.scale)
                         for o in objects), open_, int(getattr(app, "object_picker_selected", -1)))
        if (getattr(app, "_native_object_bridge", None) is not bridge
                or getattr(app, "_native_object_cache", None) != payload):
            binding = settings.action_bindings.get("object_picker") if OBJECT_PICKER_ENABLED else None
            publish_objects(objects, active=open_, selected=payload[2], binding=binding)
            app._native_object_bridge, app._native_object_cache = bridge, payload
    publish_sandbox = getattr(bridge, "configure_scene_sandbox", None)
    if callable(publish_sandbox) and active:
        from . import rig_pose, vpk_models
        objects = list(getattr(app.project, "objects", None) or [])
        mode = getattr(app, "scene_mode", None)
        sandbox_active = bool(mode is not None and str(mode.get()) == "objects")
        sandbox_selected = int(getattr(app, "_scene_selected", -1))
        # A stale selection (a project opened or replaced under it) never
        # reaches the wire.
        sandbox_selected = sandbox_selected if -1 <= sandbox_selected < len(objects) else -1
        cache = str(vpk_models.default_cache_dir())
        # The animation timeline and the dock's committed playhead (session
        # state, never in the shot history).
        from .editor_dispatch import anim_idle
        anim = getattr(app.project, "anim_timeline", None) or anim_idle(app)
        anim_playhead = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
        anim_playhead_epoch = int(getattr(app, "_anim_playhead_epoch", 0) or 0) & 0xFFFFFFFF
        anim_autokey = bool(getattr(app, "_anim_autokey_enabled", False))
        signature = (tuple((obj.uid, obj.library_id, obj.model, tuple(obj.position),
                            tuple(obj.angles), obj.scale, obj.name, obj.light_type,
                            tuple(obj.color), obj.intensity, obj.radius, obj.inner_cone,
                            obj.outer_cone, obj.cast_shadows, obj.include_in_players,
                            obj.visible, tuple(rig_pose.wire_rows(obj.rig_pose)),
                            obj.attach_uid, obj.attach_bone, obj.softness,
                            obj.volumetric_fog, obj.attach_camera, obj.natural_falloff,
                            obj.soft_y, obj.luminaire_scale)
                           for obj in objects),
                     sandbox_active, sandbox_selected, cache,
                     bool(getattr(app, "_vpk_thumbs_warmed", False)),
                     repr(anim), anim_playhead, anim_playhead_epoch, anim_autokey,
                     _camera_signature(app.project))
        if (getattr(app, "_native_sandbox_bridge", None) is not bridge
                or getattr(app, "_native_sandbox_cache", None) != signature):
            publish_sandbox(objects, active=sandbox_active, selected=sandbox_selected,
                            cache_dir=cache,
                            prewarmed=bool(getattr(app, "_vpk_thumbs_warmed", False)),
                            anim=anim, anim_playhead=anim_playhead,
                            anim_playhead_epoch=anim_playhead_epoch,
                            anim_autokey=anim_autokey, cameras=app.project)
            app._native_sandbox_bridge, app._native_sandbox_cache = bridge, signature
    publish_audio = getattr(bridge, "configure_anim_audio", None)
    if callable(publish_audio) and active:
        audio_values = anim_audio_values(app)
        signature = _anim_audio_signature(audio_values)
        if (getattr(app, "_native_anim_audio_bridge", None) is not bridge
                or getattr(app, "_native_anim_audio_cache", None) != signature):
            publish_audio(audio_values)
            app._native_anim_audio_bridge, app._native_anim_audio_cache = bridge, signature
    publish_follow = getattr(bridge, "configure_editor_follow", None)
    if callable(publish_follow):
        from .follow_camera import FollowSettings
        from .replay_camera import CLIENT_SHA256
        settings = getattr(app.controller, '_follow_settings', None)
        if not isinstance(settings, FollowSettings):
            settings = FollowSettings()
        evidence = getattr(app.controller, '_startup_evidence', {})
        identity = evidence.get('replay_camera_identity', {})
        follow_available = active and identity.get('client_sha256') == CLIENT_SHA256
        capability_available = getattr(bridge, 'capability_available', None)
        if follow_available and callable(capability_available):
            follow_available = capability_available('follow')
        transaction = getattr(app.controller, '_follow_transaction', None)
        pending = bool((transaction is not None and transaction.originals)
                       or getattr(app.controller, '_follow_mode_original', None) is not None)
        following = getattr(app.controller, '_follow_active', False) is True
        show_hud = getattr(app.controller, '_show_replay_hud', False) is True
        follow = (settings, bool(follow_available), following, pending, show_hud)
        if (getattr(app, '_native_follow_bridge', None) is not bridge
                or getattr(app, '_native_follow_cache', None) != follow):
            publish_follow(settings, available=bool(follow_available), active=following, pending=pending, show_hud=show_hud)
            app._native_follow_bridge, app._native_follow_cache = bridge, follow
    publish_attach = getattr(bridge, "configure_editor_attach", None)
    fields = getattr(app, "attach_fields", None)
    if callable(publish_attach) and fields and active:
        picker_context = getattr(app, "_bone_picker_context", None)
        if picker_context:
            from .bone_picker import still_current
            if not still_current(app, picker_context):
                app._bone_picker_context = None
                picker_context = None
                app.preview_attach = False
        preview = bool(getattr(app, "preview_attach", False))
        snap_request = int(getattr(app, "_attach_snap_request", 0))
        attach_state = _attach_state(app, selected, count)
        if picker_context:
            # Roster refreshes may reorder UI rows while the exact handle/model
            # stays unchanged. Keep this transaction's wire request stable;
            # native sampling still revalidates entity/model ownership.
            attach_state = picker_context.setdefault("attach_state", attach_state)
        attach = (tuple(sorted(fields.items())), attach_state, preview,
                  snap_request, bool(picker_context))
        if (getattr(app, "_native_attach_bridge", None) is not bridge
                or getattr(app, "_native_attach_cache", None) != attach):
            kwargs = dict(preview=preview, snap_request=snap_request)
            if picker_context:
                kwargs["picker"] = True
            sequence = publish_attach(dict(fields), attach[1], **kwargs)
            # Native latches the first picker=True sequence as the session.
            if picker_context and picker_context.get("request") is None:
                picker_context["request"] = sequence
            snap_context = getattr(app, "_attach_snap_context", None)
            if (snap_context and getattr(app, "_attach_snap_pending", False)
                    and snap_context.get("sequence") is None):
                snap_context["sequence"] = sequence
            app._native_attach_bridge, app._native_attach_cache = bridge, attach
