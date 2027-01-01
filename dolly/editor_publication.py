"""Read desktop state and publish cached native-editor blocks in wire order."""
from __future__ import annotations

import logging
import os
from pathlib import Path
import secrets
import threading
import time

LOG = logging.getLogger("dolly.editor_session")


from . import editor_view
from .shot_history import clone_plain

FX_VPK_FOUND_INTERVAL = 5.0
FX_VPK_MISSING_INTERVAL = 1.0
_DEFAULT_CACHE_DIR_CACHE: tuple[str | None, str] | None = None


def _default_cache_dir_str() -> str:
    global _DEFAULT_CACHE_DIR_CACHE
    local_app = os.environ.get("LOCALAPPDATA")
    cached = _DEFAULT_CACHE_DIR_CACHE
    if cached is not None and cached[0] == local_app:
        return cached[1]
    from . import vpk_models
    text = str(vpk_models.default_cache_dir())
    _DEFAULT_CACHE_DIR_CACHE = (local_app, text)
    return text


def _bridge(app):
    status = getattr(app, "_poll_controller_status", None)
    if status is None:
        status = app.controller.status()
    if status.get('game_running') is False:
        return None
    return app.controller._native_bridge()


def _value(app, name, default=None):
    value = getattr(app, name, default)
    return value.get() if hasattr(value, "get") else value


def _control(app, name):
    try:
        return _value(app, name, editor_view.MISSING)
    except Exception as exc:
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
        return float(plan["seconds"])
    controls = editor_view.EditorControls(
        video_pov_duration=_control(app, "video_pov_duration"),
    )
    return editor_view.pov_duration(controls, getattr(app, "_native_editor_config_cache", None))


def export_source(app) -> str:
    if _value(app, "video_source", "Camera path") == "Player POV":
        return "pov"
    keys = getattr(getattr(app, "project", None), "keyframes", None) or ()
    if len(keys) == 1 and getattr(keys[0], "source", None) == "attach":
        return "bone"
    return "path"


def demo_range_plan(app) -> dict:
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
    auto_pov = source == "pov"
    range_on = bool(plan.get("ok")) if auto_pov else bool(status.get("export_range"))
    plan.update(source=source, available=True, on=range_on, auto=auto_pov,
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
    flags |= wire.FLAG_RANGE_ON if plan.get("on") else 0
    flags |= wire.FLAG_RANGE_OK if plan.get("ok") else 0
    flags |= wire.FLAG_READ_ONLY if status.get("read_only") else 0
    markers = [(m["tick"], m["color"], m["label"]) for m in status.get("markers", [])][:wire.MAX_MARKERS]
    return {"flags": flags, "in_tick": status.get("in_tick"), "out_tick": status.get("out_tick"),
            "resume_tick": status.get("resume_tick"), "markers": markers,
            "keys": _demo_workspace_keys(app),
            "range_ticks": plan.get("range_ticks", 0) if plan.get("ok") else 0}


def publish_anim_layers(app, bridge=None, *, force=False):
    """Explicitly publish DLYLAY01 (and DLYDNS01 dense sidecar) when changed.
    Normal sandbox publication also writes DLYLAY01/DLYDNS01 strictly before DLYANM01."""
    if bridge is None:
        try:
            bridge = _bridge(app)
        except Exception:  # noqa: BLE001 - no game, no block
            return False
    timeline = getattr(getattr(app, "project", None), "anim_timeline", None) or {}
    layers = timeline.get("layers") or []
    dense = timeline.get("dense_streams") or []
    sig = (layers, dense)
    if (not force and getattr(app, "_native_anim_layers_bridge", None) is bridge
            and getattr(app, "_native_anim_layers_cache", None) == sig):
        return False
    ok = False
    if callable(fn := getattr(bridge, "configure_anim_layers", None)):
        try:
            fn(layers)
            ok = True
        except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
            LOG.debug("Animation layers publish deferred", exc_info=True)
    if callable(fn_dense := getattr(bridge, "configure_dense_anim", None)):
        try:
            fn_dense(dense)
            ok = True
        except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
            LOG.debug("Dense anim sidecar publish deferred", exc_info=True)
    if ok:
        app._native_anim_layers_bridge = bridge
        app._native_anim_layers_cache = clone_plain(sig)
    return ok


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
    history = getattr(app, "shot_history", None)
    session_id = getattr(history, "session_id", None)
    if isinstance(session_id, int) and not isinstance(session_id, bool) and 0 < session_id <= 0xFFFFFFFFFFFFFFFF:
        return session_id
    if not getattr(app, "_native_curve_readonly_session", None):
        app._native_curve_readonly_session = secrets.randbits(64) or 1
    return app._native_curve_readonly_session


def _keyframes_signature(keyframes):
    return tuple(
        (
            key.time, key.x, key.y, key.z, key.pitch, key.yaw, key.roll,
            key.fov, key.aspect_ratio, key.source, key.lens_scale,
            key.curve_pitch, key.curve_yaw, key.curve_roll, key.source_blend,
            key.ease, key.ease_bezier,
            tuple((name, t.mode, t.incoming, t.outgoing) for name, t in sorted(key.tangents.items()))
            if key.tangents else (),
            (key.attach.handle, key.attach.entity_id, key.attach.model, key.attach.point,
             key.attach.bone, key.attach.offset, key.attach.smoothing, key.attach.hide_body,
             key.attach.clearance_mode, key.attach.orientation_mode, key.attach.lock_vertical_aim,
             key.attach.dead_eyes_mode, key.attach.dead_eyes_on_respawn)
            if key.attach is not None else None,
        )
        for key in keyframes
    )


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
            tuple((camera.id, camera.name, _keyframes_signature(camera.keyframes)) for camera in cameras),
            tuple((cut.cam_id, cut.start_s, cut.duration_s,
                   getattr(cut, "blend_s", 0.0), getattr(cut, "blend_ease", "smooth"))
                  for cut in cuts), speed)


def _configure_visualization(app, bridge, active, selected, *, cam_sig=None):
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
                         for name, tangent in sorted(key.tangents.items()))
                   if key.tangents else ())
                  for key in project.keyframes)
            if len(project.keyframes) <= MAX_CAMERA_KEYS else len(project.keyframes))
    proj_cam_sig = _camera_signature(project) if cam_sig is None else cam_sig
    vis_sig = (active, selected, project.interpolation, project.rotation_mode,
               project.lens_interpolation, project.standard_aspect, project.duration, keys,
               proj_cam_sig)
    signature = (vis_sig, revision, session_id)
    cached = getattr(app, "_native_visualization_cache", None)
    if getattr(app, "_native_visualization_bridge", None) is bridge:
        if cached == signature:
            return
        if (isinstance(cached, tuple) and len(cached) == 3 and cached[0] == vis_sig
                and getattr(app, "_native_visualization_ok", False)):
            repub = getattr(bridge, "republish_visualization_revision", None)
            if callable(repub):
                app._native_visualization_cache = signature
                try:
                    if repub(revision=revision, session_id=session_id):
                        return
                except (RuntimeError, ValueError, OSError) as exc:
                    LOG.warning("Path guides revision update unavailable: %s", exc)
                    app._native_visualization_ok = False
                    return
    # Remember failures too. Guides are optional; a malformed/oversized shot
    # must not retry compilation or flood logs on every editor poll.
    app._native_visualization_bridge = bridge
    app._native_visualization_cache = signature
    app._native_visualization_ok = False
    try:
        if publish(project, enabled=active, selected_camera=selected, revision=revision,
                   session_id=session_id) is False:
            details = bridge.visualization_diagnostics()
            LOG.warning("Path guides unavailable: %s", details.get("error") or "publication failed")
        else:
            app._native_visualization_ok = True
    except (RuntimeError, ValueError, OSError) as exc:
        LOG.warning("Path guides unavailable: %s", exc)


def _face_bar_uid(app, timeline):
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
    raw_audio = getattr(project, "anim_audio", None)
    audio_cache = getattr(app, "_anim_audio_validated_cache", None)
    if audio_cache is not None and audio_cache[0] == raw_audio:
        track, track_ver = audio_cache[1], audio_cache[2]
    else:
        try:
            track = anim_audio.validate(raw_audio)
        except (TypeError, ValueError):
            track = None
        track_ver = (audio_cache[2] + 1) if audio_cache is not None else 1
        app._anim_audio_validated_cache = (clone_plain(raw_audio), track, track_ver)
    timeline = getattr(project, "anim_timeline", None) or {}
    poses = timeline.get("poses", []) if isinstance(timeline, dict) else []
    face_peaks: list[float] = []
    if poses:
        duration, _loop = anim_timeline.settings(timeline)
        objects = getattr(project, "objects", None) or ()
        index = getattr(app, "_scene_selected", -1)
        selected_uid = (getattr(objects[index], "uid", 0)
                        if isinstance(index, int) and 0 <= index < len(objects) else 0)
        cached = getattr(app, "_anim_face_bar_cache", None)
        if (isinstance(cached, tuple) and len(cached) == 4
                and cached[0] == selected_uid and cached[1] == duration and cached[2] == poses):
            face_peaks = cached[3]
        else:
            uid = _face_bar_uid(app, timeline)
            if uid:
                try:
                    face_peaks, _spans = anim_audio.compute_face_activity_bars(timeline, uid, duration)
                except (TypeError, ValueError):
                    face_peaks = []
            app._anim_face_bar_cache = (selected_uid, duration, clone_plain(poses), face_peaks)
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
        now = time.monotonic()
        for clip in track["clips"]:
            cpath = clip.get("path") or ""
            if not cpath or cpath in clip_peaks:
                continue
            entry = cache.get(cpath)
            if isinstance(entry, tuple) and len(entry) == 2:
                cached_p, checked_at = entry
                if cached_p or now - checked_at < FX_VPK_MISSING_INTERVAL:
                    if cached_p:
                        clip_peaks[cpath] = cached_p
                    continue
            elif isinstance(entry, list) and entry:
                clip_peaks[cpath] = entry
                continue
            cached_p = _read_wav_mini_peaks(cpath, bars=16)
            cache[cpath] = (cached_p, now)
            if cached_p:
                clip_peaks[cpath] = cached_p
    audition = dict(getattr(app, "_anim_audition_state", None) or {})
    return {"track": track, "face_peaks": list(face_peaks),
            "face_cap_active": active, "face_cap_recording": recording,
            "remote_play_seq": int(getattr(app, "_anim_remote_play_seq", 0) or 0) & 0xFFFFFFFF,
            "remote_play_want": bool(getattr(app, "_anim_remote_play_want", False)),
            "wave_peaks": wave_peaks, "wave_rms": wave_rms, "_wave_token": wave_token,
            "_track_version": track_ver,
            "clip_peaks": clip_peaks, "audition": audition}


def _read_wav_mini_peaks(path: str, *, bars: int = 16) -> list[float]:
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
    track_sig = values["_track_version"] if "_track_version" in values else repr(values["track"])
    return (track_sig, tuple(values["face_peaks"]), values["face_cap_active"],
            values["face_cap_recording"], values["remote_play_seq"], values["remote_play_want"],
            values.get("_wave_token"),
            tuple(sorted((k, tuple(v)) for k, v in (values.get("clip_peaks") or {}).items())),
            bool(aud.get("playing")), aud.get("label", ""), int(aud.get("seq", 0) or 0))


def post_fx_warp_hold(app) -> bool:
    """Whether a layered export or still suppresses lens warp.

    Layered video takes always hold off lens warp so auxiliary plates stay
    aligned with Color. High-res stills honor ``post_fx.still_warp`` so the
    Color plate keeps lens warp when opted in (default True).
    """
    from . import post_fx
    if getattr(app, "_still_run", None) is not None:
        active_take = getattr(app, "_active_layer_take", None)
        if active_take is not None:
            layer = active_take[0] if isinstance(active_take, (tuple, list)) and active_take else active_take
            if str(layer or "").lower() not in ("", "color"):
                return True
        settings = getattr(getattr(app, "project", None), "post_fx", post_fx.POST_FX_DEFAULT)
        still_warp = getattr(settings, "still_warp", True) if isinstance(settings, post_fx.PostFx) else True
        return not bool(still_warp)
    non_still_layered = bool(
        getattr(app, "_base_capture", None) is not None
        or getattr(app, "_layer_queue", None)
        or getattr(app, "_active_layer_take", None)
    )
    if non_still_layered:
        return True
    return False


def publish_post_fx(app, bridge=None, *, force=False, _publish_killfeed=True):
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
        return publish_optical_dof(app, bridge=bridge, force=force,
                                   _publish_killfeed=_publish_killfeed)
    try:
        publish(settings, warp_hold=state[1])
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Post-FX publish deferred", exc_info=True)
        return False
    app._native_post_fx_bridge, app._native_post_fx_cache = bridge, state
    publish_optical_dof(app, bridge=bridge, force=force,
                        _publish_killfeed=_publish_killfeed)
    return True


def publish_optical_dof(app, bridge=None, *, force=False, _publish_killfeed=True):
    """Publish W3-2 Optical DOF (DLYODOF1) and sync engine DOF ConVar suppression."""
    from . import optical_dof
    if bridge is None:
        try:
            bridge = _bridge(app)
        except Exception:  # noqa: BLE001 - no game, no block
            return False
    publish = getattr(bridge, "configure_optical_dof", None)
    if not callable(publish):
        return False
    settings = getattr(getattr(app, "project", None), "optical_dof", optical_dof.OPTICAL_DOF_DEFAULT)
    if not isinstance(settings, optical_dof.OpticalDof):
        settings = optical_dof.OPTICAL_DOF_DEFAULT
    settings = settings.normalized()
    if (not force and getattr(app, "_native_optical_dof_bridge", None) is bridge
            and getattr(app, "_native_optical_dof_cache", None) == settings):
        if _publish_killfeed:
            publish_killfeed(app, bridge=bridge, force=force)
        return False
    try:
        publish(settings)
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Optical DOF publish deferred", exc_info=True)
        return False
    app._native_optical_dof_bridge, app._native_optical_dof_cache = bridge, settings
    ctrl = getattr(app, "controller", None)
    sync_fn = getattr(ctrl, "sync_optical_dof_suppression", None)
    if callable(sync_fn):
        try:
            sync_fn(settings.enabled)
        except Exception:  # noqa: BLE001 - never break UI publish
            LOG.debug("Optical DOF ConVar suppression deferred", exc_info=True)
    if _publish_killfeed:
        publish_killfeed(app, bridge=bridge, force=force)
    return True


def publish_killfeed(app, bridge=None, *, force=False):
    """Publish DLYKFD01 (Drop 2 C3-4 Clean Kill-Feed & Replay Projectile Follow)."""
    from . import killfeed_wire
    if bridge is None:
        try:
            bridge = _bridge(app)
        except Exception:  # noqa: BLE001 - no game, no block
            return False
    publish = getattr(bridge, "configure_killfeed", None)
    if not callable(publish):
        return False
    cfg = getattr(getattr(app, "project", None), "kill_feed", killfeed_wire.KILLFEED_DEFAULT)
    if not isinstance(cfg, killfeed_wire.KillFeedConfig):
        cfg = killfeed_wire.KILLFEED_DEFAULT
    cfg = cfg.normalized()
    idx = getattr(app, "_replay_events_cache", None)
    player_teams = tuple(getattr(idx, "player_teams", ()) or ())
    followed_uid = int(getattr(app, "_followed_replay_userid", 0) or 0)
    followed_team = int(getattr(app, "_followed_replay_team", 0) or 0)
    if followed_uid == 0 and idx is not None:
        ctrl = getattr(app, "controller", None)
        pf = getattr(ctrl, "_participant_follow", None)
        f_target = ""
        if isinstance(pf, dict):
            followed_uid = int(pf.get("userid") or pf.get("slot") or pf.get("player_slot") or 0)
            followed_team = int(pf.get("team") or 0)
            f_target = str(pf.get("identifier") or pf.get("name") or "").strip()
        if not f_target:
            f_target = str(getattr(ctrl, "_follow_target_name", "") or "").strip()
        if not f_target:
            selected = getattr(app, "_selected_follow_hero", None)
            if isinstance(selected, dict):
                f_target = str(selected.get("name") or selected.get("hero") or "").strip()
        if followed_uid == 0 and f_target and getattr(idx, "players", None):
            low = f_target.casefold()
            for slot_i, entry in enumerate(idx.players):
                if isinstance(entry, (tuple, list)) and len(entry) >= 2:
                    pid, pname = int(entry[0]), str(entry[1])
                else:
                    pid, pname = slot_i, str(entry)
                if pname.strip().casefold() == low:
                    followed_uid = pid
                    if slot_i < len(player_teams):
                        followed_team = int(player_teams[slot_i] or 0)
                    break
        if followed_team == 0 and followed_uid != 0 and getattr(idx, "players", None):
            for slot_i, entry in enumerate(idx.players):
                pid = int(entry[0]) if isinstance(entry, (tuple, list)) and len(entry) >= 2 else slot_i
                if pid == followed_uid and slot_i < len(player_teams):
                    followed_team = int(player_teams[slot_i] or 0)
                    break
    sig = (cfg, player_teams, followed_uid, followed_team)
    if (not force and getattr(app, "_native_killfeed_bridge", None) is bridge
            and getattr(app, "_native_killfeed_cache", None) == sig):
        return False
    try:
        publish(cfg, player_teams=player_teams, followed_userid=followed_uid,
                followed_team=followed_team)
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Kill-feed publish deferred", exc_info=True)
        return False
    app._native_killfeed_bridge, app._native_killfeed_cache = bridge, sig
    return True


FX_LIST_INTERVAL = 0.25


def apply_fx_filter(app, *, force=False):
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
    fast_attached = fast is not None and getattr(fast, "attached", False)
    # Replay hover-blink must NEVER call fast.set_fx_filter (which forces a server seek
    # and demo_resume/demo_pause ticks + live game audio). Clear any stale hover state.
    if getattr(app, "_fx_hover_blink_hash", 0):
        app._fx_hover_blink_hash = 0
    blink_hash = 0
    blink_hide = False
    base_req = fx.server_request() if fast_attached else None
    fast_drifted = bool(
        fast_attached
        and (getattr(app, "_fx_hover_blink_applied", False)
             or (getattr(fast, "fx_request", None) is not None
                 and getattr(fast, "fx_request", None) != base_req))
    )
    signature = (fx, blink_hash if blink_hide else 0, id(getattr(controller, "_session", None)),
                 id(fast) if fast_attached else None,
                 id(console) if console_ready else None)
    if not force and not fast_drifted and getattr(app, "_fx_filter_applied", None) == signature:
        return False
    if not force and not fast_drifted and getattr(app, "_fx_filter_failed_sig", None) == signature:
        return False
    if blink_hash and fast_attached:
        req = dict(base_req)
        if blink_hide:
            if req["solo"] and req["solo"] == blink_hash:
                req = {"hide_all": True, "hidden": req["hidden"], "solo": 0}
            elif not req["hide_all"] and blink_hash not in req["hidden"]:
                req = {**req, "hidden": sorted(set(req["hidden"]) | {blink_hash})}
        try:
            if getattr(fast, "fx_request", None) != req:
                fast.set_fx_filter(**req)
            app._fx_hover_blink_applied = (req != base_req)
            app._fx_filter_applied = signature
            app._fx_filter_failed_sig = None
            return True
        except Exception:  # noqa: BLE001 - transient hover preview must never interrupt editing
            LOG.debug("FX hover-blink deferred", exc_info=True)
            return False
    if not blink_hash and fast_drifted:
        try:
            if getattr(fast, "fx_request", None) != base_req:
                fast.set_fx_filter(**base_req)
            app._fx_hover_blink_applied = False
            app._fx_filter_applied = signature
            app._fx_filter_failed_sig = None
            return True
        except Exception:  # noqa: BLE001 - retry on next tick if replay server is busy
            LOG.debug("FX hover-blink restore deferred", exc_info=True)
            return False
    if not fx.active and not blink_hide and getattr(controller, "_fx_filter", None) is None \
            and not getattr(controller, "_particles_hidden_restore", None):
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
    from . import fx_filter
    game_var = getattr(app, "game_path", None)
    game_raw = game_var.get().strip() if hasattr(game_var, "get") else ""
    if game_raw:
        now = time.monotonic()
        probe_cache = getattr(app, "_fx_vpk_probe_cache", None)
        need_probe = force or probe_cache is None or probe_cache[0] != game_raw
        if not need_probe:
            ttl = FX_VPK_FOUND_INTERVAL if probe_cache[1] is not None else FX_VPK_MISSING_INTERVAL
            need_probe = (now - probe_cache[2]) >= ttl
        if need_probe:
            from . import vpk_models
            vpk_cand = vpk_models.resolve_vpk(game_raw)
            if vpk_cand is not None:
                fx_filter.load_vpk_ability_slots(vpk_cand)
            app._fx_vpk_probe_cache = (game_raw, vpk_cand, now)
    controller = getattr(app, "controller", None)
    if getattr(controller, "_stage_map", None):
        from .editor_dispatch import anim_idle
        anim = getattr(app.project, "anim_timeline", None) or anim_idle(app) or {}
        playhead = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
        fx_cues = anim.get("fx", [])
        if not fx_cues:
            return [], True, True, int(playhead * 1000)
        objects = getattr(app.project, "objects", None) or ()
        owners_pairs = tuple((int(obj.uid), str(obj.name)) for obj in objects if getattr(obj, "uid", 0))
        stage_cache = getattr(app, "_fx_stage_items_cache", None)
        if (not force and stage_cache is not None
                and stage_cache[0] == playhead and stage_cache[1] == owners_pairs
                and stage_cache[2] == fx_cues):
            return stage_cache[3]
        owners = dict(owners_pairs)
        result = (fx_filter.stage_items(fx_cues, playhead, owners), True, True,
                  int(playhead * 1000))
        app._fx_stage_items_cache = (playhead, owners_pairs, clone_plain(fx_cues), result)
        return result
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


def _publish_cached(app, bridge, prefix, sig, fn, *args, **kwargs):
    b_attr, c_attr = f"{prefix}_bridge", f"{prefix}_cache"
    if getattr(app, b_attr, None) is bridge and getattr(app, c_attr, None) == sig:
        return False
    fn(*args, **kwargs)
    setattr(app, b_attr, bridge)
    setattr(app, c_attr, sig)
    return True


class _SandboxSnapshot:
    """Detached content snapshot for ``configure_scene_sandbox`` deduplication."""

    __slots__ = ("scalars", "obj_fields", "rig_poses", "rig_rows", "anim", "cam_sig")

    def __init__(self, scalars, obj_fields, rig_poses, rig_rows, anim, cam_sig):
        self.scalars = scalars
        self.obj_fields = obj_fields
        self.rig_poses = rig_poses
        self.rig_rows = rig_rows
        self.anim = anim
        self.cam_sig = cam_sig


def _sandbox_object_fields(o):
    return (
        o.uid, o.library_id, o.model, list(o.position), list(o.angles), o.scale,
        o.name, o.light_type, list(o.color), o.intensity, o.radius, o.inner_cone,
        o.outer_cone, o.cast_shadows, o.include_in_players, o.visible,
        o.attach_uid, o.attach_bone, o.softness, o.volumetric_fog,
        o.attach_camera, o.natural_falloff, o.soft_y, o.luminaire_scale,
        o.mount_mode, o.mount_target_uid, o.mount_anchor, list(o.mount_offset),
        o.orbit_speed_deg, o.mount_lag, o.lock_on_mode, o.lock_target_uid,
        o.lock_anchor, o.isolation_mode, o.isolation_target_uid,
        o.beam_haze, o.beam_haze_intensity, o.beam_haze_g, o.beam_haze_falloff,
    )


def _sandbox_object_matches(o, snap) -> bool:
    return (
        o.uid == snap[0]
        and o.library_id == snap[1]
        and o.model == snap[2]
        and o.position == snap[3]
        and o.angles == snap[4]
        and o.scale == snap[5]
        and o.name == snap[6]
        and o.light_type == snap[7]
        and o.color == snap[8]
        and o.intensity == snap[9]
        and o.radius == snap[10]
        and o.inner_cone == snap[11]
        and o.outer_cone == snap[12]
        and o.cast_shadows == snap[13]
        and o.include_in_players == snap[14]
        and o.visible == snap[15]
        and o.attach_uid == snap[16]
        and o.attach_bone == snap[17]
        and o.softness == snap[18]
        and o.volumetric_fog == snap[19]
        and o.attach_camera == snap[20]
        and o.natural_falloff == snap[21]
        and o.soft_y == snap[22]
        and o.luminaire_scale == snap[23]
        and o.mount_mode == snap[24]
        and o.mount_target_uid == snap[25]
        and o.mount_anchor == snap[26]
        and o.mount_offset == snap[27]
        and o.orbit_speed_deg == snap[28]
        and o.mount_lag == snap[29]
        and o.lock_on_mode == snap[30]
        and o.lock_target_uid == snap[31]
        and o.lock_anchor == snap[32]
        and o.isolation_mode == snap[33]
        and o.isolation_target_uid == snap[34]
        and o.beam_haze == snap[35]
        and o.beam_haze_intensity == snap[36]
        and o.beam_haze_g == snap[37]
        and o.beam_haze_falloff == snap[38]
    )


def _sandbox_matches(snap, objects, scalars, anim, cam_sig, rig_pose) -> bool:
    if (not isinstance(snap, _SandboxSnapshot)
            or snap.scalars != scalars
            or snap.cam_sig != cam_sig
            or len(snap.obj_fields) != len(objects)):
        return False
    for index, (o, fields) in enumerate(zip(objects, snap.obj_fields)):
        if not _sandbox_object_matches(o, fields):
            return False
        if o.rig_pose != snap.rig_poses[index]:
            rows = tuple(rig_pose.wire_rows(o.rig_pose))
            if rows != snap.rig_rows[index]:
                return False
            snap.rig_poses[index] = clone_plain(o.rig_pose)
    return snap.anim == anim


def _build_sandbox_snapshot(prev, objects, scalars, anim, cam_sig, rig_pose) -> _SandboxSnapshot:
    obj_fields = [_sandbox_object_fields(o) for o in objects]
    prev_ok = isinstance(prev, _SandboxSnapshot) and len(prev.rig_poses) == len(objects)
    rig_poses = []
    rig_rows = []
    for index, o in enumerate(objects):
        if prev_ok and o.rig_pose == prev.rig_poses[index]:
            rig_poses.append(prev.rig_poses[index])
            rig_rows.append(prev.rig_rows[index])
        else:
            rig_poses.append(clone_plain(o.rig_pose))
            rig_rows.append(tuple(rig_pose.wire_rows(o.rig_pose)))
    anim_snap = prev.anim if (isinstance(prev, _SandboxSnapshot) and prev.anim == anim) else clone_plain(anim)
    return _SandboxSnapshot(scalars, obj_fields, rig_poses, rig_rows, anim_snap, cam_sig)


def configure(app):
    if getattr(app, "_refreshing_shot_history", False) or getattr(app, "_editor_closed", False):
        return
    if getattr(app, "_editor_publish_defer_depth", 0) > 0:
        try:
            app._editor_publish_pending = True
            return
        except (AttributeError, TypeError):
            pass
    status = getattr(app, "_poll_controller_status", None)
    if status is None:
        status = app.controller.status()
    bridge = _bridge(app)
    if bridge is None or getattr(app, "closed", False):
        return
    publish_post_fx(app, bridge, _publish_killfeed=False)
    apply_fx_filter(app)
    publish_fx_filter(app, bridge)
    publish_demo_workspace(app, bridge)
    publish_wave_d1(app, bridge=bridge)
    publish_frontier_d2(app, bridge=bridge)
    was_active = bool(getattr(app, "native_editor_active", False))
    active = bool(was_active or status.get("native_editor_active")) and bool(status.get("connected"))
    if not active and getattr(app, "_bone_picker_context", None):
        from .bone_picker import discard
        discard(app)
    if not active and not was_active:
        publish_killfeed(app, bridge=bridge)
        return
    if not active:
        app.native_editor_active = False
    elif not getattr(app, "native_editor_active", False):
        app.native_editor_active = True
        if hasattr(app, "_disable_external_input"):
            app._disable_external_input()
    settings = app.app_settings
    count = len(app.project.keyframes)
    selected = app._selection_index(app.camera_tree)
    selected = selected if selected is not None and 0 <= selected < count else 0
    playhead = float(_value(app, "shot_time", 0) or 0)
    playback = _playback_values(app)
    video = _video_values(app)
    stage_active = bool(status.get("stage_map"))
    values = editor_view.editor_values(
        active=active, settings=settings, project=app.project, selected=selected,
        count=count, playhead=playhead, status=status, busy=app.busy,
        playback=playback, video=video, message=str(_value(app, "status_text", "")),
        video_pov=_value(app, "video_source", "Camera path") == "Player POV",
        pov_duration=_pov_duration(app),
        layers={layer: _value(app, "video_layer_" + layer, False) for layer in ("world", "players", "npcs", "effects", "sky")},
        video_ae_camera=bool(_value(app, "video_ae_camera", False)),
        video_usd_camera=bool(_value(app, "video_usd_camera", False)),
        video_sfx_ref=stage_active and bool(_value(app, "video_sfx_ref", False)),
        video_game_audio=bool(_value(app, "video_game_audio", False)),
        video_reconstructed_audio=(not stage_active) and bool(_value(app, "video_reconstructed_audio", False)),
        video_clean_world_plate=bool(_value(app, "video_clean_world_plate", False)),
        video_world_hide_shadows=bool(_value(app, "video_world_hide_shadows", False)),
        video_players_edge_aa=bool(_value(app, "video_players_edge_aa", True)),
        blender_exporting=bool(getattr(app, "_blender_cancel", None) is not None and app.busy),
    )
    from . import curve_preview, shutter
    values["video_shutter_samples"] = shutter.parse_samples(_value(app, "video_shutter_samples", "Off"))
    values["video_shutter_angle"] = shutter.parse_angle(_value(app, "video_shutter_angle", "180°"))
    values["video_shutter_profile"] = shutter.parse_profile(_value(app, "video_shutter_profile", "Box"))
    values["video_shutter_centered"] = bool(_value(app, "video_shutter_centered", False))
    values["video_shutter_linear"] = bool(_value(app, "video_shutter_linear", False))
    _odt_labels = {"Deadlock": "deadlock", "AgX": "agx", "ACES": "aces", "Custom LUT": "custom_lut"}
    values["video_odt_mode"] = _odt_labels.get(str(_value(app, "video_odt_mode", "Deadlock")), "deadlock")
    _aov_norm_labels = {
        "Off": "off",
        "World Normals (mat_debug)": "normal_ws",
        "Depth Normals (0-pass)": "depth_geometric",
    }
    _aov_comp_labels = {"ZIP16": "zip", "ZIPS": "zips", "None": "none"}
    values["video_aov_beauty_hdr"] = bool(_value(app, "video_aov_beauty_hdr", False))
    values["video_aov_players_hdr"] = bool(_value(app, "video_aov_players_hdr", False))
    values["video_aov_emission"] = bool(_value(app, "video_aov_emission", False))
    values["video_aov_shadows"] = bool(_value(app, "video_aov_shadows", False))
    values["video_aov_shadow_ao"] = bool(_value(app, "video_aov_shadow_ao", False))
    values["video_aov_multipart"] = bool(_value(app, "video_aov_multipart", False))
    values["video_aov_crypto_hero"] = bool(_value(app, "video_aov_crypto_hero", False))
    values["video_aov_crypto_object"] = bool(_value(app, "video_aov_crypto_object", False))
    values["video_aov_crypto_material"] = bool(_value(app, "video_aov_crypto_material", False))
    values["video_aov_normal_mode"] = _aov_norm_labels.get(
        str(_value(app, "video_aov_normal_mode", "Off")), "off")
    values["video_aov_compression"] = _aov_comp_labels.get(
        str(_value(app, "video_aov_compression", "ZIP16")), "zip")
    values["stage"] = stage_active
    # One snapshot of export timing, read and published under its lock so worker
    # suspend/resume cannot be overwritten by a stale read.
    from .export_timing import stage_fixed_step_rate, timing_lock
    with timing_lock(app.controller):
        values["stage_fixed_step_fps"] = stage_fixed_step_rate(app.controller) if stage_active else 0
        # A UI refresh must not overwrite an owner chosen by F7/F8/F9 in-game.
        if getattr(app, "_native_editor_config_cache", None) != values or getattr(app, "_native_editor_bridge", None) is not bridge:
            bridge.configure_editor(**values)
            app._native_editor_config_cache = values
            app._native_editor_bridge = bridge
    proj_cam_sig = _camera_signature(app.project)
    _configure_visualization(app, bridge, active, selected, cam_sig=proj_cam_sig)
    curve_preview.configure(app, bridge, active=active, selected=selected)

    history = getattr(app, "shot_history", None)
    if callable(fn := getattr(bridge, "configure_editor_cameras", None)) and history is not None:
        from .editor_wire import CAMERA_LIST_COUNT
        first = min(getattr(app, "_native_camera_page", 0), max(0, count - CAMERA_LIST_COUNT))
        if first % CAMERA_LIST_COUNT:
            first = max(0, count - CAMERA_LIST_COUNT)
        if selected != getattr(app, "_native_camera_selected", None) and not first <= selected < first + CAMERA_LIST_COUNT:
            first = min(selected // CAMERA_LIST_COUNT * CAMERA_LIST_COUNT, max(0, count - CAMERA_LIST_COUNT))
        app._native_camera_selected, app._native_camera_page = selected, first
        _publish_cached(app, bridge, "_native_cameras",
                        (history.revision, first, history.can_undo, history.can_redo),
                        fn, app.project, history.revision, first,
                        can_undo=history.can_undo, can_redo=history.can_redo)
    if callable(fn := getattr(bridge, "set_weather", None)):
        weather_start = 0 if getattr(getattr(app, "controller", None), "_stage_map", None) else app.project.start_tick
        _publish_cached(app, bridge, "_native_weather", (app.project.weather, weather_start),
                        fn, app.project.weather, weather_start)
    if callable(fn := getattr(bridge, "set_hero_trails", None)) and callable(window_of := getattr(app, "_hero_tracks_window", None)):
        sig = window_of()
        _publish_cached(app, bridge, "_native_trails", sig, fn,
                        store_path=sig[0], window_start=0.0, window_end=1e7, replay=sig[3])
        if sig[3]:
            from .replay_tracks import READER
            READER.request(sig[3])
    if history is not None and callable(fn := getattr(bridge, "configure_lite_replay", None)):
        timed_shot = str(_value(app, "capture_mode", "Replay timing")) == "Timed shot"
        sig = (history.revision, app._native_camera_page, app.project.start_tick,
               app.project.tick_rate, status.get("total_ticks"), timed_shot)
        def _send_lite_replay():
            try:
                fn(app.project, history.revision, app._native_camera_page,
                   status.get("total_ticks"), timed_shot=timed_shot)
            except TypeError:
                fn(app.project, history.revision, app._native_camera_page,
                   status.get("total_ticks"))
        _publish_cached(app, bridge, "_lite_replay", sig, _send_lite_replay)
    if active and callable(fn := getattr(bridge, "configure_replay_events", None)):
        from .replay_events import ReplayEventReader
        reader = getattr(app, "_replay_event_reader", None) or setattr(app, "_replay_event_reader", ReplayEventReader()) or app._replay_event_reader
        index = reader.snapshot(getattr(app.controller, "_demo", None))
        _publish_cached(app, bridge, "_replay_events", index, fn, index)
    publish_killfeed(app, bridge=bridge)
    if callable(fn := getattr(bridge, "configure_framing_grid", None)):
        from .cinema import FramingGuide
        grid_binding = settings.action_bindings.get("framing_grid")
        guide = getattr(app, "framing_guide", None)
        guide = guide if isinstance(guide, FramingGuide) else FramingGuide()
        grid = (active, bool(settings.framing_grid_enabled), grid_binding, guide)
        grid_kw = {"enabled": active and grid[1], "binding": grid_binding}
        if guide != FramingGuide():
            grid_kw["guide"] = guide
        _publish_cached(app, bridge, "_native_grid", grid, fn, **grid_kw)
    if callable(fn := getattr(bridge, "configure_cinema", None)):
        from .cinema import CINEMA_DEFAULT, CinemaSettings
        cs = getattr(app.project, "cinema", CINEMA_DEFAULT)
        cs = cs if isinstance(cs, CinemaSettings) else CINEMA_DEFAULT
        _publish_cached(app, bridge, "_native_cinema", cs, fn, cs)
    if callable(fn := getattr(bridge, "configure_level_view", None)):
        level = (active, settings.action_bindings.get("level_view"),
                 round(float(getattr(app.project, "standard_aspect", 0.0) or 0.0), 6))
        _publish_cached(app, bridge, "_native_level", level, fn,
                        binding=level[1] if active else None, standard_aspect=level[2] if active else None)
    if callable(fn := getattr(bridge, "configure_extra_keys", None)):
        extra = (active, settings.action_bindings.get("record_video"), settings.action_bindings.get("clear_camera_path"))
        _publish_cached(app, bridge, "_native_extra_keys", extra, fn,
                        record_binding=extra[1] if active else None, clear_binding=extra[2] if active else None)
    if callable(fn := getattr(bridge, "configure_scene_keys", None)):
        from .editor_actions import SCENE_BUILDER_ACTIONS
        scene_keys = {name: settings.action_bindings.get(name) for name in SCENE_BUILDER_ACTIONS}
        _publish_cached(app, bridge, "_native_scene_keys", tuple(scene_keys.values()), fn, scene_keys)
    if callable(fn := getattr(bridge, "configure_editor_debug_view", None)):
        from .debug_view import DEBUG_VIEW_DEFAULT, DEBUG_VIEW_IDS
        from .video_export import ACTIVE_STATES
        current_view = status.get("debug_view", DEBUG_VIEW_DEFAULT)
        view_index = DEBUG_VIEW_IDS.index(current_view) if current_view in DEBUG_VIEW_IDS else 0
        ve = getattr(app, "video_export", None)
        recording = ve.status().get("state") if ve is not None else None
        debug_available = (
            active and not app.busy and not getattr(app, "playing", False) and not status.get("playing")
            and status.get("startup_stage") in ("replay_ready", "editing_ready")
            and recording not in ACTIVE_STATES and not getattr(app, "_layer_queue", None)
            and not getattr(app, "_active_layer_take", None) and getattr(app, "_blender_cancel", None) is None
        )
        exposure_pin = float(status.get("exposure_pin", 0.0) or 0.0)
        def _send_debug():
            try:
                fn(view_index, available=bool(debug_available), exposure_pin=exposure_pin)
            except TypeError:
                fn(view_index, available=bool(debug_available))
        _publish_cached(app, bridge, "_native_debug_view",
                        (view_index, bool(debug_available), round(exposure_pin, 2)), _send_debug)
    if callable(fn := getattr(bridge, "configure_editor_citadel_dof", None)):
        from .editor_dof import published_citadel_values_at
        enabled, sensor, focus = published_citadel_values_at(app.project, max(0.0, playhead))
        _publish_cached(app, bridge, "_native_citadel_dof",
                        (active, enabled, round(sensor, 6), round(focus, 6)),
                        fn, sensor, focus, available=active, enabled=active and enabled)
    if active and callable(fn := getattr(bridge, "configure_object_picker", None)):
        from .editor_actions import OBJECT_PICKER_ENABLED
        objects = list(getattr(app.project, "objects", None) or [])
        hidden_uid_fn = getattr(app.controller, "hero_take_hidden_uid", None)
        hidden_uid = int(hidden_uid_fn() or 0) if callable(hidden_uid_fn) else 0
        if hidden_uid:
            from dataclasses import replace as _dc_replace
            objects = [
                _dc_replace(o, visible=False) if int(getattr(o, "uid", 0) or 0) == hidden_uid else o
                for o in objects
            ]
        open_ = OBJECT_PICKER_ENABLED and bool(getattr(app, "object_picker_open", False))
        payload = (tuple((o.library_id, o.model, tuple(o.position), tuple(o.angles), o.scale) for o in objects),
                   open_, int(getattr(app, "object_picker_selected", -1)))
        binding = settings.action_bindings.get("object_picker") if OBJECT_PICKER_ENABLED else None
        _publish_cached(app, bridge, "_native_object", payload, fn,
                        objects, active=open_, selected=payload[2], binding=binding)
    if active and callable(fn := getattr(bridge, "configure_scene_sandbox", None)):
        from . import rig_pose
        from .editor_dispatch import anim_idle
        objects = list(getattr(app.project, "objects", None) or [])
        hidden_uid_fn = getattr(app.controller, "hero_take_hidden_uid", None)
        hidden_uid = int(hidden_uid_fn() or 0) if callable(hidden_uid_fn) else 0
        if hidden_uid:
            from dataclasses import replace as _dc_replace
            objects = [
                _dc_replace(o, visible=False) if int(getattr(o, "uid", 0) or 0) == hidden_uid else o
                for o in objects
            ]
        mode = getattr(app, "scene_mode", None)
        sandbox_active = bool(mode is not None and str(mode.get()) == "objects")
        sel = int(getattr(app, "_scene_selected", -1))
        sandbox_selected = sel if -1 <= sel < len(objects) else -1
        cache = _default_cache_dir_str()
        anim = getattr(app.project, "anim_timeline", None) or anim_idle(app)
        if hidden_uid and isinstance(anim, dict) and anim.get("moves"):
            anim = dict(anim)
            anim["moves"] = [
                ({**m, "visible": False} if int(m.get("uid", 0) or 0) == hidden_uid else m)
                for m in anim["moves"]
            ]
        anim_playhead = float(getattr(app, "_anim_playhead", 0.0) or 0.0)
        anim_playhead_epoch = int(getattr(app, "_anim_playhead_epoch", 0) or 0) & 0xFFFFFFFF
        anim_autokey = bool(getattr(app, "_anim_autokey_enabled", False))
        prewarmed = bool(getattr(app, "_vpk_thumbs_warmed", False))
        scalars = (sandbox_active, sandbox_selected, cache, prewarmed,
                   anim_playhead, anim_playhead_epoch, anim_autokey)
        cam_sig = proj_cam_sig
        prev_snap = getattr(app, "_native_sandbox_cache", None)
        if (getattr(app, "_native_sandbox_bridge", None) is not bridge
                or not _sandbox_matches(prev_snap, objects, scalars, anim, cam_sig, rig_pose)):
            kwargs = dict(
                active=sandbox_active, selected=sandbox_selected, cache_dir=cache,
                prewarmed=prewarmed, anim=anim, anim_playhead=anim_playhead,
                anim_playhead_epoch=anim_playhead_epoch, anim_autokey=anim_autokey,
                cameras=app.project,
            )
            if getattr(bridge, "_supports_partial_sandbox_publish", False):
                kwargs["skip_unchanged"] = True
            fn(objects, **kwargs)
            app._native_sandbox_bridge = bridge
            app._native_sandbox_cache = _build_sandbox_snapshot(
                prev_snap, objects, scalars, anim, cam_sig, rig_pose)
    if active and callable(fn := getattr(bridge, "configure_anim_audio", None)):
        audio_values = anim_audio_values(app)
        _publish_cached(app, bridge, "_native_anim_audio", _anim_audio_signature(audio_values), fn, audio_values)
    if callable(fn := getattr(bridge, "configure_editor_follow", None)):
        from .follow_camera import FollowSettings
        from .replay_camera import follow_supported_for_client
        fsettings = getattr(app.controller, "_follow_settings", None)
        fsettings = fsettings if isinstance(fsettings, FollowSettings) else FollowSettings()
        identity = getattr(app.controller, "_startup_evidence", {}).get("replay_camera_identity", {})
        follow_available = active and follow_supported_for_client(identity.get("client_sha256"))
        cap_fn = getattr(bridge, "capability_available", None)
        if follow_available and callable(cap_fn):
            follow_available = cap_fn("follow")
        tx = getattr(app.controller, "_follow_transaction", None)
        pending = bool((tx is not None and tx.originals) or getattr(app.controller, "_follow_mode_original", None) is not None)
        following = getattr(app.controller, "_follow_active", False) is True
        show_hud = getattr(app.controller, "_show_replay_hud", False) is True
        from .hud_presets import HUD_PRESETS_DEFAULT, HudPresets
        hud_presets = getattr(getattr(app, "project", None), "hud_presets", HUD_PRESETS_DEFAULT)
        if not isinstance(hud_presets, HudPresets):
            hud_presets = HUD_PRESETS_DEFAULT
        _publish_cached(
            app, bridge, "_native_follow",
            (fsettings, bool(follow_available), following, pending, show_hud, hud_presets),
            fn, fsettings, available=bool(follow_available), active=following, pending=pending,
            show_hud=show_hud, hud_presets=hud_presets)
    fields = getattr(app, "attach_fields", None)
    if active and fields and callable(fn := getattr(bridge, "configure_editor_attach", None)):
        picker_context = getattr(app, "_bone_picker_context", None)
        if picker_context:
            from .bone_picker import still_current
            if not still_current(app, picker_context):
                app._bone_picker_context = picker_context = None
                app.preview_attach = False
        preview = bool(getattr(app, "preview_attach", False))
        snap_request = int(getattr(app, "_attach_snap_request", 0))
        attach_state = _attach_state(app, selected, count)
        if picker_context:
            # Keep this transaction's wire request stable while roster refreshes reorder UI rows.
            attach_state = picker_context.setdefault("attach_state", attach_state)
        attach = (tuple(sorted(fields.items())), attach_state, preview, snap_request, bool(picker_context))
        if getattr(app, "_native_attach_bridge", None) is not bridge or getattr(app, "_native_attach_cache", None) != attach:
            kwargs = dict(preview=preview, snap_request=snap_request, **({"picker": True} if picker_context else {}))
            sequence = fn(dict(fields), attach[1], **kwargs)
            if picker_context and picker_context.get("request") is None:
                picker_context["request"] = sequence
            snap_context = getattr(app, "_attach_snap_context", None)
            if snap_context and getattr(app, "_attach_snap_pending", False) and snap_context.get("sequence") is None:
                snap_context["sequence"] = sequence
            app._native_attach_bridge, app._native_attach_cache = bridge, attach
    if callable(fn := getattr(bridge, "configure_render_queue", None)):
        publish_render_queue(app, bridge=bridge)
    if callable(fn := getattr(bridge, "configure_film_strip", None)):
        publish_film_strip(app, bridge=bridge)


def publish_render_queue(app, *, bridge=None, force: bool = False):
    """Publish DLYQUE01 read-only render queue snapshot for Kara ExportQueue drawer."""
    if bridge is None:
        ctrl = getattr(app, "controller", None)
        bridge = ctrl._native_bridge() if ctrl is not None and hasattr(ctrl, "_native_bridge") else None
    if bridge is None or not callable(getattr(bridge, "configure_render_queue", None)):
        return 0
    engine = getattr(app, "render_queue_engine", None)
    from . import render_queue_wire as qwire
    snap = engine.to_wire_snapshot() if engine is not None else qwire.QueueWireSnapshot()
    sig = (snap.queue_state, snap.flags, snap.total_count, snap.completed_count,
           snap.failed_count, snap.skipped_count, snap.active_index, snap.wal_generation,
           round(snap.active_progress, 3), snap.status_line, snap.rows)
    if not force and getattr(app, "_native_rq_bridge", None) is bridge and getattr(app, "_native_rq_cache", None) == sig:
        return 0
    seq = bridge.configure_render_queue(snap)
    app._native_rq_bridge, app._native_rq_cache = bridge, sig
    return seq


def publish_film_strip(app, *, bridge=None, force: bool = False):
    """Publish DLYFLM01 Multi-Shot Film Strip snapshot for Kara ExportFilm drawer."""
    if bridge is None:
        ctrl = getattr(app, "controller", None)
        bridge = ctrl._native_bridge() if ctrl is not None and hasattr(ctrl, "_native_bridge") else None
    if bridge is None or not callable(getattr(bridge, "configure_film_strip", None)):
        return 0
    from . import film_wire as fwire
    film_obj = getattr(app, "active_film", None)
    active_shot_id = str(getattr(app, "_active_film_shot_id", "") or "")
    switching = bool(getattr(app, "_film_switching", False))
    dirty = bool(getattr(app, "_film_dirty", False))
    preflight = getattr(app, "_film_preflight_report", None)
    status_line = str(getattr(app, "_film_status_line", "") or "")
    if film_obj is not None:
        snap = fwire.build_film_wire_snapshot(
            film_obj,
            active_shot_id=active_shot_id,
            switching=switching,
            dirty=dirty,
            preflight_report=preflight,
            status_line=status_line,
        )
    else:
        snap = fwire.FilmWireSnapshot()
    sig = (
        snap.flags, snap.shot_count, snap.active_index, snap.window_start,
        snap.total_duration_ms, snap.film_name, snap.status_line, snap.rows,
    )
    if (not force and getattr(app, "_native_film_bridge", None) is bridge
            and getattr(app, "_native_film_cache", None) == sig):
        return 0
    seq = bridge.configure_film_strip(snap)
    app._native_film_bridge, app._native_film_cache = bridge, sig
    return seq


def _resolve_wave_d1_bridge(app, bridge=None):
    if bridge is not None:
        return bridge
    try:
        resolved = _bridge(app)
        if resolved is not None:
            return resolved
    except Exception:
        pass
    ctrl = getattr(app, "controller", None)
    fn = getattr(ctrl, "_native_bridge", None)
    if callable(fn):
        try:
            return fn()
        except Exception:
            return None
    return None


def _write_wave_d1_block(bridge, method_name: str, obj, offset: int, seq_attr: str, pack_fn, *, force: bool = False):
    fn = getattr(bridge, method_name, None)
    if callable(fn):
        if force:
            try:
                res = fn(obj, force=True)
            except TypeError:
                res = fn(obj)
        else:
            res = fn(obj)
        return int(res) if isinstance(res, int) and res > 0 else (0 if res is False else 2)
    raw_fn = getattr(bridge, "publish_wire_block", None)
    if callable(raw_fn):
        res = raw_fn(offset, pack_fn(obj), seq_attr)
        return int(res) if isinstance(res, int) and res > 0 else (0 if res is False else 2)
    return 0


def _pov_smooth_lock(app) -> threading.Lock:
    lock = getattr(app, "_pov_smooth_lock", None)
    if lock is None:
        lock = threading.Lock()
        app._pov_smooth_lock = lock
    return lock


def _active_replay_demo_path(app) -> Path | None:
    ctrl = getattr(app, "controller", None)
    if ctrl is not None and getattr(ctrl, "_stage_map", None):
        return None
    candidates = []
    if ctrl is not None:
        demo = getattr(ctrl, "_demo", None)
        if demo:
            candidates.append(demo)
    demo_var = getattr(app, "demo_path", None)
    if demo_var is not None:
        raw = demo_var.get() if hasattr(demo_var, "get") else demo_var
        if raw:
            candidates.append(raw)
    for item in candidates:
        try:
            p = Path(str(item).strip())
            if p.suffix.casefold() == ".dem" and p.is_file():
                return p
        except (OSError, ValueError):
            continue
    return None


def _desired_pov_slot(app, config) -> int:
    slot = int(getattr(config, "target_slot", 0) or 0)
    if slot > 0:
        return slot
    followed = int(getattr(app, "_followed_replay_userid", 0) or 0)
    if followed == 0:
        pf = getattr(getattr(app, "controller", None), "_participant_follow", None)
        if isinstance(pf, dict):
            followed = int(pf.get("slot") or pf.get("player_slot") or pf.get("userid") or 0)
    return followed if followed > 0 else 0


def _pick_pov_track(app, bundle, config):
    tracks = getattr(bundle, "tracks", None) or {}
    if not tracks:
        return None
    desired = _desired_pov_slot(app, config)
    if desired > 0:
        tr = tracks.get(desired)
        return tr if (tr is not None and tr.samples) else None
    for key in sorted(tracks):
        if tracks[key].samples:
            return tracks[key]
    return None


def close_pov_smooth_sidecar(app) -> None:
    """Cancel any running POV lookahead extraction and close the DLYPVS01 sidecar."""
    with _pov_smooth_lock(app):
        app._pov_smooth_job_gen = int(getattr(app, "_pov_smooth_job_gen", 0) or 0) + 1
        cancel = getattr(app, "_pov_smooth_cancel", None)
        if cancel is not None:
            cancel.set()
            app._pov_smooth_cancel = None
        app._pov_smooth_pending_sig = None
        app._pov_smooth_sidecar_meta = None
        app._pov_smooth_sidecar_sig = None
        sidecar = getattr(app, "_pov_smooth_sidecar", None)
        app._pov_smooth_sidecar = None
    if sidecar is not None:
        try:
            sidecar.close()
        except Exception:
            LOG.debug("POV smoothing sidecar close failed", exc_info=True)


def trigger_pov_smooth_sidecar(app, *, bridge=None, synchronous: bool = False) -> bool:
    """Extract replay POV views off the UI thread and publish the DLYPVS01 sidecar."""
    from . import pov_smooth_wire as psw, pov_smoothing as pov
    cfg = getattr(getattr(app, "project", None), "pov_smoothing", psw.POV_SMOOTH_DEFAULT)
    if not isinstance(cfg, psw.PovSmoothConfig):
        cfg = psw.POV_SMOOTH_DEFAULT
    if not cfg.enabled:
        close_pov_smooth_sidecar(app)
        return False

    demo_path = _active_replay_demo_path(app)
    if demo_path is None:
        return False
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    token = str(getattr(target_bridge, "token", "") or "")
    try:
        st = demo_path.stat()
        demo_key = (str(demo_path), st.st_mtime_ns, st.st_size)
    except OSError:
        return False

    desired_slot = _desired_pov_slot(app, cfg)
    authored_sig = (demo_key, token, desired_slot, tuple(sorted(cfg.to_dict().items())))
    lock = _pov_smooth_lock(app)
    with lock:
        if (getattr(app, "_pov_smooth_sidecar_sig", None) == authored_sig
                and getattr(app, "_pov_smooth_sidecar_meta", None) is not None):
            return True
        if not synchronous and getattr(app, "_pov_smooth_pending_sig", None) == authored_sig:
            return True
        prev_cancel = getattr(app, "_pov_smooth_cancel", None)
        if prev_cancel is not None:
            prev_cancel.set()
        cancel = threading.Event()
        gen = int(getattr(app, "_pov_smooth_job_gen", 0) or 0) + 1
        app._pov_smooth_job_gen = gen
        app._pov_smooth_cancel = cancel
        app._pov_smooth_pending_sig = authored_sig

    def _run():
        try:
            views_cache = getattr(app, "_pov_smooth_views_cache", None)
            if isinstance(views_cache, tuple) and len(views_cache) == 2 and views_cache[0] == demo_key:
                bundle = views_cache[1]
            else:
                bundle = pov.extract_views(demo_path, cancel_event=cancel)
                with lock:
                    if cancel.is_set() or getattr(app, "_pov_smooth_job_gen", 0) != gen:
                        return
                    app._pov_smooth_views_cache = (demo_key, bundle)
            if cancel.is_set() or getattr(app, "_pov_smooth_job_gen", 0) != gen:
                return
            track = _pick_pov_track(app, bundle, cfg)
            if track is None:
                with lock:
                    if getattr(app, "_pov_smooth_job_gen", 0) == gen:
                        app._pov_smooth_sidecar_meta = None
                        app._pov_smooth_sidecar_sig = None
                        app._pov_smooth_pending_sig = None
                publish_pov_smooth(app, bridge=target_bridge, force=True)
                return
            samples = pov.smooth_pov_track(track, cfg)
            if cancel.is_set() or getattr(app, "_pov_smooth_job_gen", 0) != gen:
                return
            with lock:
                if cancel.is_set() or getattr(app, "_pov_smooth_job_gen", 0) != gen:
                    return
                sidecar = getattr(app, "_pov_smooth_sidecar", None)
                if sidecar is None or getattr(sidecar, "token", None) != token:
                    if sidecar is not None:
                        try:
                            sidecar.close()
                        except Exception:
                            pass
                    sidecar = pov.PovSmoothSidecar(token)
                    app._pov_smooth_sidecar = sidecar
                meta = sidecar.publish(samples, target_slot=track.slot, tick_rate=track.tick_rate)
                app._pov_smooth_sidecar_meta = meta
                app._pov_smooth_sidecar_sig = authored_sig
                app._pov_smooth_pending_sig = None
            publish_pov_smooth(app, bridge=target_bridge, force=True)
        except Exception:  # noqa: BLE001 - causal fallback stays active if views extraction fails
            LOG.debug("POV smoothing lookahead sidecar unavailable", exc_info=True)
            with lock:
                if getattr(app, "_pov_smooth_job_gen", 0) == gen:
                    app._pov_smooth_pending_sig = None

    if synchronous:
        _run()
        return True
    worker = threading.Thread(target=_run, name="dolly-pov-smooth", daemon=True)
    app._pov_smooth_thread = worker
    worker.start()
    return True


def publish_phys_shake(app, bridge=None, *, force: bool = False) -> int:
    """Publish DLYPSHK1 (Unified Physical Camera Shake & Timeline Knocks)."""
    from . import phys_shake_wire as psw
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    if target_bridge is None:
        return 0
    cfg = getattr(getattr(app, "project", None), "physical_shake", psw.PHYSICAL_SHAKE_DEFAULT)
    if not isinstance(cfg, psw.PhysicalShakeConfig):
        cfg = psw.PHYSICAL_SHAKE_DEFAULT
    cfg.validate()
    if (not force
            and getattr(app, "_native_phys_shake_bridge", None) is target_bridge
            and getattr(app, "_native_phys_shake_cache", None) == cfg):
        return 0
    try:
        seq = _write_wave_d1_block(
            target_bridge, "configure_phys_shake", cfg,
            psw.OFFSET, "_phys_shake_sequence",
            lambda c: psw.pack(c, sequence=2),
        )
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Physical shake publish deferred", exc_info=True)
        return 0
    if seq:
        app._native_phys_shake_bridge = target_bridge
        app._native_phys_shake_cache = cfg
    return seq


def publish_pov_smooth(app, bridge=None, *, force: bool = False) -> int:
    """Publish DLYPOVS1 (Zero-Phase Lookahead POV Smoothing config)."""
    from . import pov_smooth_wire as psw
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    if target_bridge is None:
        return 0
    cfg = getattr(getattr(app, "project", None), "pov_smoothing", psw.POV_SMOOTH_DEFAULT)
    if not isinstance(cfg, psw.PovSmoothConfig):
        cfg = psw.POV_SMOOTH_DEFAULT
    cfg.validate()

    effective = cfg
    if cfg.enabled:
        meta = getattr(app, "_pov_smooth_sidecar_meta", None)
        sidecar = getattr(app, "_pov_smooth_sidecar", None)
        token = str(getattr(target_bridge, "token", "") or "")
        if (isinstance(meta, dict) and sidecar is not None
                and str(meta.get("sidecar_token", "")) == token
                and int(meta.get("sample_count", 0) or 0) > 0):
            effective = sidecar.config_with_sidecar(cfg, meta)
        if _active_replay_demo_path(app) is not None:
            trigger_pov_smooth_sidecar(app, bridge=target_bridge)
    elif getattr(app, "_pov_smooth_sidecar", None) is not None:
        close_pov_smooth_sidecar(app)

    if (not force
            and getattr(app, "_native_pov_smooth_bridge", None) is target_bridge
            and getattr(app, "_native_pov_smooth_cache", None) == effective):
        return 0
    try:
        seq = _write_wave_d1_block(
            target_bridge, "configure_pov_smooth", effective,
            psw.OFFSET, "_pov_smooth_sequence",
            lambda c: psw.pack(c, sequence=2),
        )
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("POV smoothing publish deferred", exc_info=True)
        return 0
    if seq:
        app._native_pov_smooth_bridge = target_bridge
        app._native_pov_smooth_cache = effective
    return seq


def publish_proj_follow_v2(app, bridge=None, *, force: bool = False) -> int:
    """Publish DLYPRJ02 (Projectile-Follow v2 & Attach ADS Sub-Framing)."""
    from . import proj_follow_wire as pfw
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    if target_bridge is None:
        return 0
    cfg = getattr(getattr(app, "project", None), "proj_follow_v2", pfw.PROJ_FOLLOW_V2_DEFAULT)
    if not isinstance(cfg, pfw.ProjFollowV2Settings):
        cfg = pfw.PROJ_FOLLOW_V2_DEFAULT
    ctrl = getattr(app, "controller", None)
    attach_offsets = getattr(app, "attach_fields", None)
    if not isinstance(attach_offsets, dict) or not (
        attach_offsets.get("owner_entity") or attach_offsets.get("pawn_controller")
    ):
        attach_offsets = getattr(ctrl, "_attach_offsets", None) or attach_offsets
    if isinstance(attach_offsets, dict):
        owner_off = int(attach_offsets.get("owner_entity") or 0)
        ctrl_off = int(attach_offsets.get("pawn_controller") or 0)
        if owner_off or ctrl_off:
            cfg = cfg.updated(owner_entity_offset=owner_off, pawn_controller_offset=ctrl_off)
    cfg = cfg.normalized()
    if (not force
            and getattr(app, "_native_proj_follow_v2_bridge", None) is target_bridge
            and getattr(app, "_native_proj_follow_v2_cache", None) == cfg):
        return 0
    try:
        seq = _write_wave_d1_block(
            target_bridge, "configure_proj_follow_v2", cfg,
            pfw.OFFSET, "_proj_follow_v2_sequence",
            lambda c: pfw.pack_proj_follow_v2(c, seq=2),
        )
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Projectile follow v2 publish deferred", exc_info=True)
        return 0
    if seq:
        app._native_proj_follow_v2_bridge = target_bridge
        app._native_proj_follow_v2_cache = cfg
    return seq


def publish_map_edits(app, bridge=None, *, force: bool = False) -> int:
    """Publish DLYMAP01 (Interactive Map Pieces & Click-to-Mute Map Lamps)."""
    from dataclasses import replace as _dc_replace
    from . import map_edits as me
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    if target_bridge is None:
        return 0
    state = getattr(getattr(app, "project", None), "map_edits", me.MAP_EDITS_DEFAULT)
    if not isinstance(state, me.MapEditsState):
        state = me.MAP_EDITS_DEFAULT
    state = state.normalized()
    proj_v2 = getattr(getattr(app, "project", None), "proj_follow_v2", None)
    if proj_v2 is not None and bool(getattr(proj_v2, "invert_map", False)) != bool(state.invert_map):
        state = _dc_replace(state, invert_map=bool(proj_v2.invert_map)).normalized()
    if not state.map_name:
        stage_map = str(getattr(getattr(app, "controller", None), "_stage_map", "") or "").strip()
        if stage_map:
            state = _dc_replace(state, map_name=stage_map).normalized()
    if (not force
            and getattr(app, "_native_map_edits_bridge", None) is target_bridge
            and getattr(app, "_native_map_edits_cache", None) == state):
        return 0
    try:
        seq = _write_wave_d1_block(
            target_bridge, "configure_map_edits", state,
            me.OFFSET, "_map_edits_sequence",
            lambda s: me.pack_map_edit_wire(s, seq=2),
        )
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Map edits publish deferred", exc_info=True)
        return 0
    if seq:
        app._native_map_edits_bridge = target_bridge
        app._native_map_edits_cache = state
    return seq


def publish_actor_look(app, bridge=None, force: bool = False) -> int:
    """Publish DLYMAT01 (C8-2 Per-Instance Native Actor Look)."""
    from . import actor_look_wire as aw
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    if target_bridge is None:
        return 0
    cfg = getattr(getattr(app, "project", None), "actor_look", aw.ACTOR_LOOK_DEFAULT)
    if not isinstance(cfg, aw.ActorLookConfig):
        cfg = aw.ACTOR_LOOK_DEFAULT
    cfg.validate()
    if (not force
            and getattr(app, "_native_actor_look_bridge", None) is target_bridge
            and getattr(app, "_native_actor_look_cache", None) == cfg):
        return 0
    try:
        seq = _write_wave_d1_block(
            target_bridge, "configure_actor_look", cfg,
            aw.OFFSET, "_actor_look_sequence",
            lambda c: aw.pack(2, c),
            force=force,
        )
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("Actor look publish deferred", exc_info=True)
        return 0
    if seq:
        app._native_actor_look_bridge = target_bridge
        app._native_actor_look_cache = cfg
    return seq


def publish_dxr_sun(app, bridge=None, force: bool = False) -> int:
    """Publish DLYDXR01 (C8-3 DXR 1.1 Differential Sun Visibility & Sun Shadows)."""
    from . import dxr_sun_wire
    target_bridge = _resolve_wave_d1_bridge(app, bridge)
    if target_bridge is None:
        return 0
    cfg = getattr(getattr(app, "project", None), "dxr_sun", dxr_sun_wire.DXR_SUN_DEFAULT)
    if not isinstance(cfg, dxr_sun_wire.DxrSunConfig):
        cfg = dxr_sun_wire.DXR_SUN_DEFAULT
    cfg.validate()
    if (not force
            and getattr(app, "_native_dxr_sun_bridge", None) is target_bridge
            and getattr(app, "_native_dxr_sun_cache", None) == cfg):
        return 0
    try:
        seq = _write_wave_d1_block(
            target_bridge, "configure_dxr_sun", cfg,
            dxr_sun_wire.OFFSET, "_dxr_sun_sequence",
            lambda c: dxr_sun_wire.pack(2, c),
            force=force,
        )
    except Exception:  # noqa: BLE001 - a closed bridge must never break an edit
        LOG.debug("DXR sun publish deferred", exc_info=True)
        return 0
    if seq:
        app._native_dxr_sun_bridge = target_bridge
        app._native_dxr_sun_cache = cfg
    return seq


def publish_frontier_d2(app, bridge=None, force: bool = False) -> dict[str, int]:
    """Publish Frontier D2 wire blocks (DLYMAT01, DLYDXR01)."""
    return {
        "actor_look": publish_actor_look(app, bridge=bridge, force=force),
        "dxr_sun": publish_dxr_sun(app, bridge=bridge, force=force),
    }


def publish_wave_d1(app, bridge=None, *, force: bool = False) -> dict[str, int]:
    """Publish all four Wave D1 wire blocks (DLYPSHK1, DLYPOVS1, DLYPRJ02, DLYMAP01)."""
    return {
        "phys_shake": publish_phys_shake(app, bridge=bridge, force=force),
        "pov_smooth": publish_pov_smooth(app, bridge=bridge, force=force),
        "proj_follow_v2": publish_proj_follow_v2(app, bridge=bridge, force=force),
        "map_edits": publish_map_edits(app, bridge=bridge, force=force),
    }


def publish_all(app, bridge=None, *, force: bool = False) -> dict[str, int]:
    """Publish Wave D1 and Frontier D2 blocks alongside session startup / full refresh."""
    results = publish_wave_d1(app, bridge=bridge, force=force)
    results.update(publish_frontier_d2(app, bridge=bridge, force=force))
    publish_killfeed(app, bridge=bridge, force=force)
    publish_render_queue(app, bridge=bridge, force=force)
    publish_film_strip(app, bridge=bridge, force=force)
    return results
