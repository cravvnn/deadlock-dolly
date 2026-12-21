"""Coordinate native-editor publication, dispatch and ordered acknowledgements."""
import logging
import time
from .native_bridge import NativeBridgeError, NativeEditorStatusBusy, NativeStatusBusy
from . import bone_picker, editor_publication, editor_dispatch
from .editor_publication import _bridge

LOG = logging.getLogger(__name__)


def configure(app):
    return editor_publication.configure(app)


def dispatch(app, event, bridge):
    return editor_dispatch.dispatch(app, event, bridge, publish=lambda: configure(app))


def snap_is_current(app, bridge):
    context = getattr(app, "_attach_snap_context", None)
    if not context or context["bridge"] is not bridge or context["project"] is not app.project:
        return False
    index = context["index"]
    effective = bone_picker._selected_camera_index(app)
    return (effective == index and
            0 <= index < len(app.project.keyframes) and
            app.project.keyframes[index] == context["key"])


def snap_result_current(app, bridge, config_sequence):
    latest = getattr(bridge, "_editor_attach_sequence", None)
    if latest is None or config_sequence is None:
        return False
    first = (getattr(app, "_attach_snap_context", None) or {}).get("sequence")
    if first is None:
        return config_sequence == latest
    return (latest - config_sequence) & 0xFFFFFFFF <= (latest - first) & 0xFFFFFFFF


SNAP_FAILURES = {
    1: "Attach here could not keep this view: the camera is too far from the player. Fly closer and try again.",
    2: "Attach here could not read the player at this moment. Try again.",
}


def cancel_snap(app, message):
    app._attach_snap_pending = False
    app._attach_snap_started = None
    app._attach_snap_context = None
    if message:
        app.status_text.set(message)


def poll(app):
    if getattr(app, "closed", False) or getattr(app, "_editor_closed", False):
        return
    bridge = _bridge(app)
    if bridge is None:
        app.native_editor_active = False
        cancel_snap(app, None)
        bone_picker.discard(app)
        app._native_editor_bridge = None
        app._native_visualization_bridge = None
        app._native_visualization_cache = None
        return
    try:
        if getattr(app, "_attach_snap_pending", False) and not snap_is_current(app, bridge):
            cancel_snap(app, "Attach cancelled because the selected camera changed.")
        if (not getattr(app, "native_editor_active", False) and not app.busy
                and app.controller.status().get("connected")):
            recovery = bridge.editor_status()
            if recovery.get("enabled"):
                app.native_editor_active = True
                if hasattr(app, "_disable_external_input"):
                    app._disable_external_input()
        configure(app)
        if not getattr(app, "native_editor_active", False):
            app._native_editor_error = None
            return
        roster_now = time.monotonic()
        if roster_now - getattr(app, "_attach_roster_at", 0.0) >= 2.0:
            app._attach_roster_at = roster_now
            roster = None
            busy = False
            reader = getattr(bridge, "editor_roster", None)
            if callable(reader):
                try:
                    roster = reader()
                except NativeStatusBusy:
                    busy = True
                except (NativeBridgeError, ValueError, OSError):
                    roster = None
            if not busy:
                app.attach_roster = roster
                handler = getattr(app, "_attach_roster_changed", None)
                if callable(handler):
                    handler(roster)
            bones = None
            busy = False
            reader = getattr(bridge, "editor_bones", None)
            if callable(reader):
                try:
                    bones = reader()
                except NativeStatusBusy:
                    busy = True
                except (NativeBridgeError, ValueError, OSError):
                    pass
            if not busy:
                app.attach_bones = bones
                handler = getattr(app, "_attach_bones_changed", None)
                if callable(handler):
                    handler(bones)
        result_reader = getattr(bridge, "editor_attach_result", None)
        if callable(result_reader):
            attach_result = None
            try:
                attach_result = result_reader()
            except (NativeBridgeError, ValueError, OSError):
                attach_result = None
            if attach_result and attach_result.get("valid") and not getattr(app, "_bone_picker_context", None):
                sequence = attach_result.get("sequence")
                identity = (bridge, sequence)
                if sequence and identity != getattr(app, "_attach_result_sequence", None):
                    app._attach_result_sequence = identity
                    handler = getattr(app, "_attach_result_changed", None)
                    if callable(handler):
                        handler(attach_result)
            elif attach_result and attach_result.get("snap_failure"):
                identity = (bridge, attach_result.get("sequence"))
                if identity != getattr(app, "_attach_result_sequence", None):
                    app._attach_result_sequence = identity
                    if (getattr(app, "_attach_snap_pending", False) and
                            snap_result_current(app, bridge, attach_result.get("config_sequence"))):
                        cancel_snap(app, SNAP_FAILURES.get(attach_result["snap_failure"], SNAP_FAILURES[2]))
        snap_started = getattr(app, "_attach_snap_started", None)
        if (getattr(app, "_attach_snap_pending", False) and snap_started is not None
                and time.monotonic() - snap_started > 5):
            cancel_snap(app, "Attach here did not finish. Pause, check the player, and try again.")
        status = bridge.editor_status()
        app._native_editor_status = status
        dropped = status.get("dropped_events", 0)
        seen_bridge, seen = getattr(app, "_native_editor_dropped", (None, 0))
        app._native_editor_dropped = (bridge, dropped)
        if dropped > seen or (seen_bridge is not bridge and 0 < dropped < seen):
            app.status_text.set("The editor was busy; an in-game action was ignored. Retry the action.")
        events = status.get("events", ())
        if events:
            app._editor_active_until = time.monotonic() + 0.6
        _anim_batch_actions = {"scene_anim_clip", "scene_anim_pose_key",
                               "scene_anim_move_key", "scene_anim_fx_add",
                               "scene_anim_fx_edit", "scene_anim_cut"}
        _sandbox_batch_actions = {"scene_sandbox_transform"}
        anim_events = [ev for ev in events if ev.get("action") in _anim_batch_actions]
        anim_batch_key = None
        if len(anim_events) >= 2:
            sig = tuple(sorted((ev.get("action"), int(ev.get("value", 0))) for ev in anim_events))
            anim_batch_key = {
                "once": ("anim:batch", anim_events[0].get("sequence")),
                "drag": ("anim:batch:drag", sig),
            }
        sandbox_events = [ev for ev in events if ev.get("action") in _sandbox_batch_actions]
        sandbox_batch_key = (
            ("sandbox:batch:transform", sandbox_events[0].get("sequence"))
            if len(sandbox_events) >= 2 else None
        )
        previous_batch = getattr(app, "_anim_batch_merge_key", None)
        try:
            for event in events:
                if app.busy and event.get("action") not in ("save_shot", "collab_command"):
                    break
                action = event.get("action")
                if action in _anim_batch_actions and anim_batch_key is not None:
                    app._anim_batch_merge_key = anim_batch_key
                elif action in _sandbox_batch_actions and sandbox_batch_key is not None:
                    app._anim_batch_merge_key = sandbox_batch_key
                else:
                    app._anim_batch_merge_key = None
                try:
                    accepted = dispatch(app, event, bridge)
                except NativeStatusBusy:
                    break
                except (RuntimeError, ValueError, OSError) as exc:
                    LOG.exception("Native editor action failed: %s", event["action"])
                    app._error("In-game editor", exc)
                    accepted = True
                if accepted is False:
                    break
                bridge.acknowledge_editor_event(event["sequence"])
        finally:
            app._anim_batch_merge_key = previous_batch
        app._native_editor_error = None
    except NativeEditorStatusBusy:
        return
    except NativeBridgeError as exc:
        if str(exc) != getattr(app, "_native_editor_error", None):
            app._native_editor_error = str(exc)
            LOG.error("Native editor: %s", exc)
            app.status_text.set(str(exc))
    except (ValueError, OSError) as exc:
        if str(exc) != getattr(app, "_native_editor_error", None):
            app._native_editor_error = str(exc)
            LOG.exception("Native editor configuration failed")
            app.status_text.set(str(exc))


def close(app):
    app._editor_closed = True
    app._bone_picker_context = None
    from . import curve_preview
    curve_preview.clear(app)
    bridge = _bridge(app)
    if bridge is not None:
        try:
            bridge.configure_editor(enabled=False, owner="disabled")
        except (NativeBridgeError, OSError, ValueError):
            pass
    app.native_editor_active = False
    app._native_editor_config_cache = None
    app._native_visualization_bridge = None
    app._native_visualization_cache = None
