"""Dependency-free desktop editor for local Deadlock replay shots.

The UI thread owns every Tk object. Game operations run on one worker, and
worker results/log messages travel through an event queue polled by Tk.
"""
from __future__ import annotations

from contextlib import contextmanager
import copy
from dataclasses import fields, replace
from datetime import datetime
import json
import logging
import math
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
import tkinter as tk
from tkinter import filedialog, ttk

from dolly import __version__, attach_camera, dialogs, dof_preflight, editor_session, gui_layout, player_layer, screenshot_ui, ui_theme
from .ui import (art, camera_page, chrome, controls_page, export_page, fonts, library_page as replay_page, look_page,
                 scene_page,
                 settings_page, shot_commands, widgets, window_bars, window_chrome)
from .ui.action_proxy import ActionProxy
from .ui.backdrop import Backdrop
from .ui.boil import BoilClock
from .ui.chrome import FooterLink, Stage
from .ui.confirm import ask_reconstructed_helper
from .ui import text_dialog as simpledialog
from .ui import question_dialog as messagebox
from .ui.kit_page import KitPage
from .ui.scale import (UI_SCALE_ID_TO_LABEL, UI_SCALE_LABEL_TO_ID, apply_ui_scale,
                       chars, enable_dpi_awareness, even_px, px, ui_scale)
from .ui.stage_page import end_gap
from .ui.sidebar import Sidebar
from dolly.editor_actions import (ACTION_LABELS, ACTION_ORDER, OBJECT_PICKER_ENABLED, SCENE_BUILDER_ACTIONS,
                                   REPLAY_LOOP_ACTIONS, SCENE_STUDIO_ACTIONS, SCENE_TRANSFORM_ACTIONS,
                                   default_action_bindings)
from dolly.replays import discover_replays, find_replay_folder, parse_launch_options
from dolly.bindings import CaptureBinding, DEFAULT_BINDING
from dolly.branding import apply_window_icon
from dolly.controller import (Controller, PreloadUnavailableError, StartupAcknowledgementRequired,
                              tick_rate_advice, tick_rates_match)
from dolly.clip_audio import ClipAudioCapture
from dolly.curve import POSITION_CHANNELS, POSITION_LIMIT
from dolly.display import focus_window
from dolly import demo_workspace
from dolly import skybox
from dolly import shutter as shutter_module
from dolly import weather as weather_model
from dolly import encoder_select
from dolly.ffmpeg_color import REC709_FRAME_TAGS, REC709_OUTPUT_ARGS, REC709_SCALE
from dolly.ffmpeg_run import last_line, remove_partial, run_ffmpeg, scaled_timeout
from dolly.hotkey import CaptureHotkey
from dolly.launcher import discover_game, recover_pending, validate_game
from dolly.launcher import recover_at_startup, resolve_gameinfo_conflict
from dolly.gameinfo_transaction import GameinfoConflict
from dolly.launch_errors import LaunchError as _LaunchError
from dolly.launcher import discover_game, recover_pending
from dolly.memory_watch import PausedMemoryWatch
from dolly.navigation import CameraMotion
from dolly.path import (AttachKey, CONFETTI_SPAWN_HEIGHT_DEFAULT, CURVE_CHANNELS,
                        CvarTrack, Keyframe, NEW_SHOT_INTERPOLATION, PROJECT_NAME_LIMIT, Project, TrackKey,
                        parse_cvar_value, format_cvar_value, channel_value)
from dolly.settings import AppSettings, load_settings, save_settings
from dolly.shot_history import ShotHistory
from dolly.particles import (LABEL_TO_ID, PARTICLE_DEFAULT, PARTICLE_INTENSITY_DEFAULT,
                             PARTICLE_INTENSITY_MAX, PARTICLE_INTENSITY_MIN, PARTICLE_LABELS)
from dolly.debug_view import DEBUG_VIEW_DEFAULT, debug_view_id, debug_view_label
from dolly.smoothing import smoothing_window
from dolly.source2viewer import HELP_SIZE_MB, find_viewer
from dolly import capture_estimate
from dolly import file_ops
from dolly import speed_curve
from dolly.video_export import (ACTIVE_STATES, BITRATE_PRESETS, CODEC_BY_KEY, CODEC_CHOICES,
                                CODEC_LABEL_TO_KEY, CONTAINER_CHOICES, CONTAINER_LABEL_TO_KEY,
                                DEFAULT_CODEC_KEY, DEFAULT_CONTAINER, LOST_FRAMES_ERROR, VideoExport, VideoOptions,
                                bundled_ffmpeg_path, default_ffmpeg_path, default_video_path,
                                finalize_take_sidecar, format_video_status, recording_ready,
                                resolve_container, resolve_ffmpeg, safe_stem, templated_video_path,
                                video_suffix)


FIELDS = ("time", "x", "y", "z", "pitch", "yaw", "roll", "aspect_ratio")
FIELD_LABELS = ("Shot seconds", "X", "Y", "Height · Z", "Pitch °", "Yaw °", "Bank °", "Aspect ratio")
_T = ui_theme.TOKENS
_F = ui_theme.FONT_SIZES
FAMILY = ui_theme.FONT_FAMILY
MONO = ui_theme.FONT_MONO
BG = _T["bg"]
PANEL = _T["panel"]
PANEL_ALT = _T["panel_alt"]
FIELD = _T["field"]
EDGE = _T["edge"]
TEXT = _T["text"]
MUTED = _T["muted"]
STRONG = _T["strong"]
ACCENT = _T["accent"]
ACCENT_HOVER = _T["accent_hover"]
ACCENT_INK = _T["accent_ink"]
BUTTON = _T["button"]
BUTTON_HOVER = _T["button_hover"]
DISABLED_BG = _T["disabled_bg"]
DISABLED_FG = _T["disabled_fg"]
SELECTED = _T["selected"]
SELECTED_INK = _T["selected_ink"]
TRACK = _T["track"]
WARN_BG = _T["warn_bg"]
LOG = logging.getLogger("dolly")
ASPECT_PRESETS = {"16:9": 16 / 9, "16:10": 16 / 10, "21:9": 21 / 9, "4:3": 4 / 3}
# Header game-status tones: resting states read dim, trouble reads as an error.
_QUIET_SESSION = {"Game not connected", "Game not launched", "Game closed"}
# Serializes preference commits between settings workers and the GUI thread.
_SETTINGS_COMMIT = threading.Lock()
# Finish/Discard attempts at an unconfirmed endmovie before Dolly stops retrying
# on its own. The movie audio owner is still kept: the engine may be recording.
MOVIE_STOP_ATTEMPTS = 3
# Automatic tries at restoring a failed or discarded take's game settings.
TAKE_RESTORE_ATTEMPTS = 3
# Automatic tries at clearing a closed game's session state.
GAME_EXIT_CLEANUP_ATTEMPTS = 3
# The close's own worker steps. Only their failures finish a requested close;
# other work that fails while the save question is open reports as usual.
CLOSE_STEPS = ("Stopping before closing", "Closing replay connection")
MOVIE_STOP_HELD = (
    "Deadlock did not confirm that the movie audio recording stopped after {attempts} tries, "
    "so it may still be writing the WAV. Dolly kept the recording and stopped retrying on its own. "
    "When Deadlock is responsive again, press Finish recording to try once more.")


def _note_movie_stop_failure(app, audio) -> int:
    """Count unconfirmed stops for this one movie audio owner."""
    previous = getattr(app, "_movie_stop_failures", None)
    attempts = previous[1] + 1 if previous is not None and previous[0] is audio else 1
    app._movie_stop_failures = (audio, attempts)
    return attempts


def recording_progress_text(app, status):
    """'Recording · 1,810 / 15,720 frames · about 21 min left', or None.

    Players capture-only takes keep their own waiting/scratch wording.
    """
    tracker = getattr(app, "_take_progress", None)
    if tracker is None:
        return None
    line = tracker.update(status)
    # A free-camera take has no known length; it keeps the usual status.
    if (line is None or tracker.total is None or status.get("capture_waiting")
            or getattr(getattr(app, "video_export", None), "_capture_only", False) is True):
        return None
    dropped = max(0, int(status.get("frames_dropped") or 0))
    return "Recording · " + line + (f" · {dropped:,} missed frames" if dropped else "")


def follow_progress_in_footer(app, progress):
    """The action bar's status line follows the take, like the Recording card.

    It replaces only routine text (empty, the controller's latest status such
    as "Playing native camera path...", or its own earlier progress), so a
    message written there during the take stays; when the take stops
    recording, the line hands over to the card's text (finalizing, saved...).
    """
    status_text = getattr(app, "status_text", None)
    if status_text is None:
        return
    current = status_text.get()
    shown = getattr(app, "_footer_progress", None)
    if progress is not None:
        if (not current or current == shown
                or current == getattr(app, "_last_controller_message", None)):
            _set_var(app.status_text, progress)
            app._footer_progress = progress
    elif shown is not None:
        if current == shown:
            _set_var(app.status_text, app.video_status_text.get())
        app._footer_progress = None


def stage_status_active(status) -> bool:
    """True while ``status`` (controller.status()) describes a live stage."""
    return bool(status and status.get("stage_map") and status.get("game_running") is not False)


STAGE_GAME_AUDIO_HINT = "Stage mode uses Reference SFX (.wav) instead of live game audio."


def stage_sfx_only(stage, app) -> bool:
    """A Stage take with Export reference SFX ticked writes one working WAV
    (``<stem>_sfx_ref.wav`` plus its cue list) and no live game-audio capture,
    which a live stage would only fill with silence."""
    ticked = getattr(app, "video_sfx_ref", None)
    return bool(stage) and ticked is not None and bool(ticked.get())


def stage_take_speed(fixed_step, speed, stage):
    """The speed a take's shot plays at: Export speed for a fixed-step take,
    and on a live stage also for a real-time take (the stage camera and its
    animation follow the shot clock); a real-time replay take records 1x."""
    return float(speed) if fixed_step or stage else 1.0


def export_shutter(app, fps, speed, *, pov=False):
    """The motion-blur choice a take uses: ``(samples, angle, min_speed)``.

    Off (1) without Fixed-step, with the Players layer or for a frozen replay
    take; otherwise the desktop choice lowered to the largest preset whose
    engine rate fits (a speed curve's slowest speed counts)."""
    from . import shutter
    requested = shutter.parse_samples(getattr(app, "video_shutter_samples", None).get()
                                      if getattr(app, "video_shutter_samples", None) is not None else 1)
    angle = shutter.parse_angle(getattr(app, "video_shutter_angle", None).get()
                                if getattr(app, "video_shutter_angle", None) is not None else 180)
    players = getattr(app, "video_layer_players", None)
    frozen = getattr(app, "frozen", None)
    if (requested == 1 or not bool(app.video_fixed_step.get())
            or (players is not None and players.get())
            or (not pov and frozen is not None and frozen.get())):
        return 1, angle, 0.0
    project = None if pov else getattr(app, "project", None)
    slowest = shutter.min_speed(project, speed)
    return shutter.limit_samples(fps, slowest, requested, angle), angle, slowest


def take_estimate_text(app):
    """Size of the next take from the current Export settings, or None."""
    try:
        keys = app.project.keyframes
        stage = bool(getattr(app, "_stage_export", False))
        pov = (not stage and getattr(app, "video_source", None) is not None
               and app.video_source.get() == "Player POV")
        range_plan = {}
        if not stage:
            from .editor_publication import demo_range_plan
            range_plan = demo_range_plan(app)
        window = None  # a speed-curve camera path's shot window
        if range_plan.get("on") and range_plan.get("ok"):
            duration = float(range_plan["seconds"])
            if "t0" in range_plan:
                window = (float(range_plan["t0"]), float(range_plan["t1"]))
        elif pov or (not stage and len(keys) == 1 and keys[0].source == "attach"):
            duration = float(app.video_pov_duration.get())
        elif app.project.is_playable_shot():
            duration = app.project.shot_duration()
            window = (0.0, duration)
        else:
            return None
        fixed = bool(app.video_fixed_step.get())
        speed = float(app.video_export_speed.get())
        # A live stage plays a real-time take at Export speed too.
        scaled = fixed or stage
        out_duration = None
        if window is not None and getattr(app.project, "speed_keys", None):
            out_duration = speed_curve.window_seconds(app.project, *window,
                                                      speed if scaled else 1.0)
        frames = capture_estimate.take_frames(duration, int(app.video_fps.get()), speed, scaled,
                                              out_duration=out_duration)
        if frames is None:
            return None
        depth = bool(app.video_depth.get())
        from . import shutter
        sub_steps = shutter.plan(*export_shutter(app, int(app.video_fps.get()), speed, pov=pov)[:2]).sub_steps
        rate = (app._take_rates.rate(depth, bool(app.video_depth_exr.get()), sub_steps=sub_steps)
                if fixed else None)
        layered = any(getattr(app, name, None) is not None and getattr(app, name).get()
                      for name in ("video_layer_world", "video_layer_players", "video_layer_effects", "video_layer_sky"))
        return capture_estimate.estimate_line(
            frames, capture_estimate.video_seconds(duration, speed, scaled, out_duration), rate,
            per_pass=layered)
    except (AttributeError, ValueError, TypeError, tk.TclError):
        return None


def movie_stop_held(app) -> bool:
    """True once the retained movie audio owner used up its automatic retries."""
    failures = getattr(app, "_movie_stop_failures", None)
    audio = getattr(app, "clip_audio", None)
    return (audio is not None and failures is not None and failures[0] is audio
            and failures[1] >= MOVIE_STOP_ATTEMPTS)


def _offer_fixed_step(app, title, exc) -> bool:
    """Ask once whether to retake a real-time take that lost frames as fixed-step.

    The poll and the finish operation both report the failed take; the first
    report asks and the second is only logged. True means it was handled here.
    """
    text = str(exc)
    offer = getattr(app, "_lost_frames_offer", None)
    if offer not in ("ready", "asked") or not text.startswith(LOST_FRAMES_ERROR):
        return False
    app._status_error_text = text[:240]
    app.status_text.set(text[:240])
    app._log(f"{title}: {text}")
    if offer == "asked":
        return True
    app._lost_frames_offer = "asked"
    if app._background_dialog(messagebox.askyesno, "Recording lost frames",
                              "This real-time take lost frames and was discarded. "
                              "Turn on fixed-step export and record again?", retry=False):
        app.video_fixed_step.set(True)

        def record_again():
            if app.video_export.status().get("state") not in ACTIVE_STATES:
                app._start_video_recording()
        # The failed take's settings are restored first.
        app._when_idle(record_again)
    return True


def _settle_recording(app, doing, proceed) -> bool:
    """Ask what to do with a take in progress before closing or disconnecting.

    False means there is nothing to ask and the caller carries on. Otherwise
    the take is finished or discarded first and ``proceed`` runs once that is
    done; it does not run when the user cancels or the take could not be ended.
    """
    def recording():
        exporter, controller = getattr(app, "video_export", None), getattr(app, "controller", None)
        # A closed game has nothing left to finish; its take fails on its own.
        return (exporter is not None and exporter.status().get("state") in ACTIVE_STATES
                and (controller is None or controller.status().get("game_running") is not False))
    if not recording():
        return False
    choice = messagebox.askchoice("Recording in progress",
                                  f"A recording is in progress. Finish it before {doing}?",
                                  "Finish", "Discard", parent=app.root)
    if choice is None:
        return True
    # The window keeps polling behind the question, so the take can have ended.
    if app.busy:
        app.status_text.set("Please wait for the current operation to finish.")
        return True
    if not recording():
        return False
    # The remaining layer passes are skipped either way.
    app._layer_queue = []

    def ended(status):
        if status.get("state") in ("completed", "cancelled"):
            app._when_idle(proceed)
    app._stop_video_recording(cancel=not choice, then=ended)
    return True


def _session_tone(text):
    if text in _QUIET_SESSION:
        return "dim"
    if text == "Session needs attention" or text.startswith("Disconnected"):
        return "error"
    return "muted"



# Scene page sliders: the WeatherSettings field and the decimals it keeps (as the drawer shows them).
WEATHER_SLIDERS = {"intensity": 2, "build_up": 0, "gusts": 2, "wind_direction": 0, "wind_speed": 0,
                   "flake_size": 2, "density": 2, "coating": 2, "height_ceiling": 0,
                   "lens_amount": 2, "lens_size": 2, "lens_slide": 2, "lens_trails": 2,
                   "lens_refraction": 2, "lens_softness": 2, "lens_motion_reaction": 2,
                   "wet_ground": 2}
# Scene page Sky and fog sliders (fog_alpha is shown in percent and kept to 0.01).
ATMOSPHERE_SLIDERS = {"fog_alpha": 2, "fog_start": 0, "fog_end": 0, "sky_yaw": 0, "sky_exposure": 2}


def _hex_colour(colour) -> str:
    return "#" + "".join(f"{max(0, min(255, round(float(c) * 255))):02X}" for c in colour[:3])


def _number(value: object) -> str:
    """Human-friendly round-trip formatting for editable numeric cells."""
    try:
        return f"{float(value):.9g}"
    except (ValueError, TypeError):
        return str(value)


def _replay_modified(modified_ns) -> str:
    """The replay list's Modified text; blank for a time Windows cannot show."""
    try:
        return datetime.fromtimestamp(modified_ns / 1e9).strftime("%Y-%m-%d, %H:%M")
    except (OSError, OverflowError, ValueError):
        return ""


@contextmanager
def _history_group(app, key=None):
    """Merge the history steps made inside into ``key``'s undo step (None: their own)."""
    previous_group = getattr(app, "_history_edit_group", None)
    app._history_edit_group = key
    try:
        yield
    finally:
        app._history_edit_group = previous_group


def _changed_settings(old, new) -> dict:
    return {item.name: getattr(new, item.name) for item in fields(new)
            if item.compare and getattr(old, item.name) != getattr(new, item.name)}


def _finite(value: str, label: str) -> float:
    try:
        number = float(value)
    except ValueError as exc:
        raise ValueError(f"{label} must be a number.") from exc
    if not math.isfinite(number):
        raise ValueError(f"{label} must be finite.")
    return number


# The controller's message before any launch, and its Stage mode counterpart.
IDLE_REPLAY_HINT = "Launch the hideout, connect and initialize the unlocker before loading your replay."
IDLE_STAGE_HINT = "Choose a map and press START to open a live stage in Deadlock."


def _set_var(variable, value):
    """Assign a Tk variable only when it changes.

    The status poll runs several times a second; re-setting identical strings
    makes Tk redraw labels and comboboxes for no visible change, which is the
    main source of idle stutter in dropdowns, sliders and scrolling.
    """
    try:
        current = variable.get()
    except (AttributeError, tk.TclError):
        variable.set(value)
        return
    if current != value:
        variable.set(value)


def _set_widget_state(widget, state):
    """Apply a widget state only when it differs, for the same reason."""
    try:
        current = str(widget.cget("state"))
    except (AttributeError, tk.TclError):
        widget.configure(state=state)
        return
    if current != state:
        widget.configure(state=state)


def _binding_event_key(event):
    from .ui.binding_capture import key_from_event
    return key_from_event(event)


# Bound pending UI events so a chatty failure loop cannot grow memory without
# limit. Log lines may be dropped (and are reported); command results never are.
from .ui.operations import EVENT_QUEUE_LIMIT, OperationQueue
from .ui.layer_pipeline import LayerPipeline, recover_export_failure


def _startup_scan():
    """Find Deadlock, then finish any interrupted session's recovery.

    Recovery failures are reported, never fatal; a conflict is returned so the
    desktop can offer the user's choice once the window is ready.
    """
    path = discover_game()
    try:
        recovery = recover_at_startup()
    except GameinfoConflict as conflict:
        recovery = conflict
    except (_LaunchError, OSError) as exc:
        recovery = exc
    return path, recovery


def _layer_frame_count(layer_dir, folder, black) -> int:
    """Frames in a matte pass from its shot metadata, or 0 when unknown."""
    for sidecar in (Path(str(black) + ".shot.json"), layer_dir / "shot.json", folder / "shot.json"):
        try:
            if not sidecar.is_file() or sidecar.stat().st_size > 64 * 1024 * 1024:
                continue
            frames = json.loads(sidecar.read_text(encoding="utf-8")).get("frames_written")
        except (OSError, ValueError, AttributeError, RecursionError):
            continue
        if type(frames) is int and frames > 0:
            return frames
    return 0


class DollyApp:
    @property
    def layer_pipeline(self):
        if "_layer_pipeline" not in self.__dict__:
            self._layer_pipeline = LayerPipeline()
        return self._layer_pipeline

    @property
    def _pending_auto_play(self):
        return self.layer_pipeline.pending_auto_play

    @_pending_auto_play.setter
    def _pending_auto_play(self, value):
        self.layer_pipeline.pending_auto_play = value

    @property
    def _auto_finish_layered(self):
        return self.layer_pipeline.auto_finish_layered

    @_auto_finish_layered.setter
    def _auto_finish_layered(self, value):
        self.layer_pipeline.auto_finish_layered = value

    @property
    def _take_playing_seen(self):
        return self.layer_pipeline.take_playing_seen

    @_take_playing_seen.setter
    def _take_playing_seen(self, value):
        self.layer_pipeline.take_playing_seen = value

    @property
    def _pending_combine(self):
        return self.layer_pipeline.pending_combine

    @_pending_combine.setter
    def _pending_combine(self, value):
        self.layer_pipeline.pending_combine = value

    @property
    def _pending_capture(self):
        return self.layer_pipeline.pending_capture

    @_pending_capture.setter
    def _pending_capture(self, value):
        self.layer_pipeline.pending_capture = value

    @property
    def _pipeline_advance(self):
        return self.layer_pipeline.advance_pending

    @_pipeline_advance.setter
    def _pipeline_advance(self, value):
        self.layer_pipeline.advance_pending = value

    @property
    def _base_capture(self):
        return self.layer_pipeline.base_capture

    @_base_capture.setter
    def _base_capture(self, value):
        self.layer_pipeline.base_capture = value

    @property
    def _layer_queue(self):
        return self.layer_pipeline.queue

    @_layer_queue.setter
    def _layer_queue(self, value):
        self.layer_pipeline.queue = value

    @property
    def _active_layer_take(self):
        return self.layer_pipeline.active_take

    @_active_layer_take.setter
    def _active_layer_take(self, value):
        self.layer_pipeline.active_take = value

    @property
    def operations(self):
        if "_operations" not in self.__dict__:
            self._operations = OperationQueue()
        return self._operations

    @property
    def events(self):
        return self.operations.events

    @events.setter
    def events(self, value):
        self.operations.events = value

    @property
    def jobs(self):
        return self.operations.jobs

    @jobs.setter
    def jobs(self, value):
        self.operations.jobs = value

    @property
    def _dropped_logs(self):
        return self.operations.dropped_logs

    @_dropped_logs.setter
    def _dropped_logs(self, value):
        self.operations.dropped_logs = value

    @property
    def closed(self):
        return self.operations.closed

    @closed.setter
    def closed(self, value):
        self.operations.closed = value

    @property
    def busy(self):
        return self.operations.busy

    @busy.setter
    def busy(self, value):
        self.operations.busy = value

    def __init__(self, root: tk.Tk):
        self.root = root
        # USER-ADDITIONS UPDATE 20: Dolly's own title bar replaces the Windows caption. Tk has to
        # know the window is frameless before its Windows frame exists, so this comes before
        # anything that creates it: setting the window icon does (hidden test windows keep their
        # native frame).
        self.window_chrome = window_chrome.WindowChrome(self.root)
        self.window_chrome.prepare()
        apply_window_icon(root)
        self.root.title("Deadlock Dolly — Untitled shot")
        if not hasattr(self.root, "_dolly_ui_scale"):
            from .settings import load_ui_scale
            apply_ui_scale(self.root, load_ui_scale())
        self.ui_scale = ui_scale(self.root)
        self._operations = OperationQueue()
        self._memory_watch = PausedMemoryWatch()
        self._take_audit_seen: set[str] = set()
        self._take_audit_reported = False
        self.closed = False
        self._discord_presence = None
        self._closing = False
        self.busy = False
        self._error_dialog_open = False
        self.dirty = False
        self.file_path: Path | None = None
        self.project = Project(name="Untitled shot", keyframes=[], tracks=[],
                               interpolation=NEW_SHOT_INTERPOLATION)
        self.shot_history = ShotHistory(self.project)
        self.controller = Controller(log_callback=self._enqueue_log)
        self.video_export = VideoExport(self.controller)
        self.worker = self.operations.start(self._operation_failure_kind)
        self.game_path = tk.StringVar()
        self.demo_path = tk.StringVar()
        self.protocol = tk.StringVar(value="Netconsole")
        self.camera_driver = tk.StringVar(value="Native (experimental)")
        self.status_text = tk.StringVar(value="Choose a replay and press START to begin editing.")
        self.session_text = tk.StringVar(value="Game not connected")
        self.driver_indicator = tk.StringVar(value="DRIVER · NATIVE")
        self.project_text = tk.StringVar(value="Untitled shot")
        self.busy_text = tk.StringVar(value="")
        self.start_tick = tk.StringVar(value="0")
        self.tick_rate = tk.StringVar(value="64")
        self.warmup_seconds = tk.StringVar(value="2")
        self.interpolation = tk.StringVar(value=NEW_SHOT_INTERPOLATION)
        self.rotation = tk.StringVar(value="shortest")
        self.standard_aspect = tk.StringVar(value="16:9")
        self.lens_interpolation = tk.StringVar(value="smooth")
        self.confetti_enabled = tk.BooleanVar(value=False)
        self.confetti_spawn_height = tk.StringVar(value=_number(CONFETTI_SPAWN_HEIGHT_DEFAULT))
        self.confetti_despawn_on_ground = tk.BooleanVar(value=False)
        self.particles_preset = tk.StringVar(value=PARTICLE_LABELS[PARTICLE_DEFAULT])
        self.particles_intensity = tk.StringVar(value=_number(PARTICLE_INTENSITY_DEFAULT))
        # Session-only rendering debug view on Look (never persisted in shots or settings).
        self.debug_view = tk.StringVar(value=debug_view_label(DEBUG_VIEW_DEFAULT))
        # Scene page: the shot's weather (Project.weather), shown and edited as plain values.
        self.weather_preset = tk.StringVar(value=weather_model.WEATHER_LABELS[weather_model.WEATHER_DEFAULT])
        self.weather_values = {name: tk.DoubleVar(value=getattr(weather_model.WEATHER_OFF, name))
                               for name in WEATHER_SLIDERS}
        self.weather_include_effects = tk.BooleanVar(value=weather_model.WEATHER_OFF.include_in_effects)
        self.weather_hero_wakes = tk.BooleanVar(value=weather_model.WEATHER_OFF.hero_wakes)
        self.weather_hero_tracks = tk.BooleanVar(value=weather_model.WEATHER_OFF.hero_tracks)
        self.weather_quality = tk.StringVar(
            value=weather_model.WEATHER_QUALITY_LABELS[weather_model.WEATHER_QUALITY_DEFAULT])
        self.weather_lens_rain = tk.BooleanVar(value=weather_model.WEATHER_OFF.lens_rain)
        # Scene page: Sky and fog (fog opacity shown in percent).
        self.atmosphere_values = {name: tk.DoubleVar(value=0.0) for name in ATMOSPHERE_SLIDERS}
        self.fog_color_text = tk.StringVar(value="")
        self.sky_choice = tk.StringVar(value=skybox.SKY_LABELS[skybox.SKY_OFF])
        self.sky_status = tk.StringVar(value="")
        # Scene page: Objects and lights (stock VPK props plus Dolly's five lights).
        self.scene_mode = tk.StringVar(value="weather")
        self.scene_object_search = tk.StringVar()
        self.scene_object_category = tk.StringVar(value="All")
        self.scene_object_count = tk.StringVar(value="0 / 64")
        self.scene_catalog_status = tk.StringVar(
            value="Open Objects and lights to browse Deadlock's stock models.")
        self.scene_object_vars = {
            "search": self.scene_object_search,
            "name": tk.StringVar(),
            "pos_x": tk.StringVar(value="0"), "pos_y": tk.StringVar(value="0"),
            "pos_z": tk.StringVar(value="0"),
            "ang_pitch": tk.StringVar(value="0"), "ang_yaw": tk.StringVar(value="0"),
            "ang_roll": tk.StringVar(value="0"), "scale": tk.StringVar(value="1"),
            "light_type": tk.StringVar(value="Spot"),
            "color_r": tk.StringVar(value="1.00"), "color_g": tk.StringVar(value="0.85"),
            "color_b": tk.StringVar(value="0.65"),
            "intensity": tk.DoubleVar(value=3.0), "radius": tk.DoubleVar(value=640.0),
            "inner_cone": tk.DoubleVar(value=22.0), "outer_cone": tk.DoubleVar(value=42.0),
            "softness": tk.DoubleVar(value=0.0),
            "cast_shadows": tk.BooleanVar(value=True),
            "include_in_players": tk.BooleanVar(value=False),
            "visible": tk.BooleanVar(value=True),
        }
        self._scene_selected = -1
        self._vpk_catalog = None
        self._vpk_catalog_state = None
        self._vpk_catalog_error = ""
        self._vpk_thumbs_warmed = False
        # Stage FX: vpk_particles.idx is (re)built once per session, off Tk.
        self._vpk_particles_started = False
        self.selected_text = tk.StringVar(value="No camera selected")
        self.path_summary = tk.StringVar(value="0 cameras · 0.00 s")
        self.coordinates_dialog = None
        self.camera_rigs_dialog = None
        self.key_vars = {field: tk.StringVar(value=("1.77777778" if field == "aspect_ratio" else "0")) for field in FIELDS}
        self.track_name = tk.StringVar()
        self.track_mode = tk.StringVar(value="linear")
        self.restore_value = tk.StringVar()
        self.track_time = tk.StringVar(value="0")
        self.track_value = tk.StringVar(value="0")
        self.setup_name = tk.StringVar()
        self.setup_value = tk.StringVar(value="1")
        self.shot_time = tk.DoubleVar(value=0.0)
        self.time_text = tk.StringVar(value="0")
        self.speed = tk.StringVar(value="1")
        self.rate = tk.StringVar(value="120")
        self.smoothing = tk.StringVar(value="Balanced")
        self.frozen = tk.BooleanVar(value=False)
        self.hide_hud = tk.BooleanVar(value=True)
        self.seek_relief = tk.BooleanVar(value=True)
        self.capture_mode = tk.StringVar(value="Replay timing")
        self.segment_seconds = tk.StringVar(value="3")
        self._tick_rate_prompted = set()
        self.show_coordinates = tk.BooleanVar(value=False)
        self.app_settings = self._load_app_settings()
        self.allow_mod_overrides = tk.BooleanVar(value=self.app_settings.allow_mod_overrides)
        self.skip_game_mods = tk.BooleanVar(value=self.app_settings.skip_game_mods)
        self.classic_map_no_snow = tk.BooleanVar(value=self.app_settings.classic_map_no_snow)
        self._fast_replay_panel = None
        # Stub demos a crashed session left in game/citadel/dolly_stream_cache.
        clean = getattr(self.controller, "clean_fast_replay_cache", None)
        if self.app_settings.game_path and callable(clean):
            clean(self.app_settings.game_path)
        # Retain the legacy variable for internal callers; every desktop page is available.
        self.full_editor = tk.BooleanVar(value=True)
        self.video_path = tk.StringVar(value=str(default_video_path(self.project.name,
            Path(self.app_settings.export_folder) if self.app_settings.export_folder else None)))
        self.video_source = tk.StringVar(value="Camera path")
        self.video_pov_duration = tk.StringVar(value="10")
        self._pov_project = None
        # "Use In/Out range" (B-12), mirrored with the controller's session flag.
        self.export_loop_range = tk.BooleanVar(value=False)
        self._take_range = None
        self._fx_adopted_key = None
        self.video_fps = tk.StringVar(value="60")
        self.video_bitrate = tk.StringVar(value="20 Mbps")
        self.video_codec = tk.StringVar(value=CODEC_BY_KEY[DEFAULT_CODEC_KEY][0])
        self.video_format = tk.StringVar(value=dict(CONTAINER_CHOICES)[DEFAULT_CONTAINER])
        self.player_processing = tk.StringVar(value="Background")
        self.players_scratch = tk.StringVar(value="")
        self._player_encode_cancel = None
        self._player_encode_progress = 0
        self.video_fixed_step = tk.BooleanVar(value=True)
        # Sub-frame motion blur (B-18); dropdown labels, see dolly.shutter.
        self.video_shutter_samples = tk.StringVar(value="Off")
        self.video_shutter_angle = tk.StringVar(value="180°")
        self.video_depth = tk.BooleanVar(value=False)
        self.video_depth_exr = tk.BooleanVar(value=False)
        # The EXR sequence requires the depth master; follow the variable so
        # the gate also covers in-game depth changes (editor events).
        self.video_depth.trace_add("write", self._sync_depth_controls)
        self.video_layer_world = tk.BooleanVar(value=False)
        self.video_clean_world_plate = tk.BooleanVar(value=False)
        self.video_layer_players = tk.BooleanVar(value=False)
        self.video_layer_effects = tk.BooleanVar(value=False)
        self.video_layer_sky = tk.BooleanVar(value=False)
        self.video_export_speed = tk.StringVar(value="1")
        _saved_ffmpeg = resolve_ffmpeg(self.app_settings.ffmpeg_path)
        _active_ffmpeg = _saved_ffmpeg or default_ffmpeg_path()
        self.ffmpeg_path = tk.StringVar(value=str(_active_ffmpeg) if _active_ffmpeg else "")
        self.video_status_text = tk.StringVar(value="Launch a replay to record video.")
        # Measured capture speed of this session's finished takes (the estimate's time).
        self._take_rates = capture_estimate.RateMemory()
        self._take_progress = capture_estimate.TakeProgress(self._take_rates)
        self.video_game_audio = tk.BooleanVar(value=False)
        self.video_reconstructed_audio = tk.BooleanVar(value=False)
        self.video_ae_camera = tk.BooleanVar(value=False)
        self.video_usd_camera = tk.BooleanVar(value=False)
        # Stage takes with clips or FX: a reference SFX track beside the video.
        self.video_sfx_ref = tk.BooleanVar(value=True)
        self.video_sfx_ref.trace_add("write", self._sync_sfx_ref_controls)
        self._output_template_presets = file_ops.OUTPUT_TEMPLATE_PRESETS
        self.video_output_template = tk.StringVar(value=file_ops.OUTPUT_TEMPLATE_PRESETS[0][0])
        self.video_timing_sidecar = tk.BooleanVar(value=False)
        self.video_save_project = tk.BooleanVar(value=False)
        self._take_sidecar_policy = None
        self._sfx_ref_take = None
        self.clip_audio = None
        self._pending_auto_play = False
        self._take_play_speed = 1.0
        self._take_stage_speed = None
        self._stage_export = False
        # Layered takes capture exactly the authored path, so they finish
        # themselves when the shot completes instead of waiting for a manual
        # Finish press (post-shot frames carry no replay time anyway).
        self._auto_finish_layered = False
        self._base_capture = None
        self._layer_queue = []
        self._active_layer_take = None
        self._pending_combine = None
        self._pipeline_advance = False
        # Set once the active take's shot has actually started playing, so a
        # stale "shot finished" message cannot finish a fresh take early.
        self._take_playing_seen = False
        self.reshade_runtime_path = tk.StringVar(value=getattr(self.app_settings, "reshade_runtime_path", ""))
        self.reshade_status_text = tk.StringVar(value="Choose the ReShade runtime to enable its in-game menu.")
        self.game_path.set(self.app_settings.game_path)
        self.demo_path.set(self.app_settings.demo_path)
        self.replay_folder = tk.StringVar(value=self.app_settings.replay_folder)
        self.launch_options = tk.StringVar(value=self.app_settings.launch_options)
        screenshot_ui.init(self)
        self.editor_move_speed = tk.StringVar(value=_number(self.app_settings.movement_speed))
        self.editor_sensitivity = tk.StringVar(value=_number(self.app_settings.mouse_sensitivity))
        self.replay_search = tk.StringVar()
        from dolly.replays import replay_sort_label
        from dolly.settings import load_replay_sort
        self._saved_replay_sort = load_replay_sort()
        self.replay_sort = tk.StringVar(value=replay_sort_label(self._saved_replay_sort))
        self.replay_sort.trace_add("write", lambda *_: self._save_replay_sort())
        from dolly.settings import load_session_mode
        self._saved_session_mode = load_session_mode()
        self.session_mode = tk.StringVar(value=self._saved_session_mode[0])
        self.stage_map = tk.StringVar(value=self._saved_session_mode[1])
        for variable in (self.session_mode, self.stage_map):
            variable.trace_add("write", lambda *_: self._session_mode_changed())
        self.replay_summary = tk.StringVar(value="Choose your replay folder.")
        self.startup_progress = tk.StringVar(value="Ready when you are.")
        self.startup_cancel = None
        self._session_origin = None
        self.native_editor_active = False
        # Live schema offsets for the attach camera; queried once per session
        # after startup and republished by editor_session.configure.
        self.attach_fields = None
        self.preview_attach = False
        # Object Picker mode: a session-only toggle entered by its bindable key.
        self.object_picker_open = False
        self.object_picker_selected = -1
        self.replay_entries = []
        self.binding_feedback = tk.StringVar(value="Choose a shortcut below. Clear removes it; Reset restores that action's default.")
        self.capture_binding = self.app_settings.capture_binding
        self.hotkey_enabled = tk.BooleanVar(value=False)
        self.hotkey_label = tk.StringVar(value=self._capture_binding_label())
        self.capture_hotkey = None
        self.capture_hotkey_checkboxes = []
        self.capture_generation = 0
        self.binding_dialog = None
        self.capture_hint = tk.StringVar(value="Move the replay free camera, then capture each view. Capture pauses a playing replay; the views form a smooth path.")
        self.show_log = tk.BooleanVar(value=False)
        self.playing = False
        self.dragging = False
        self._last_controller_message = ""
        self._style()
        self._build_menu()
        # The Figma frame: a 1200 x 810 design px page area (1800 x 1215 screen pixels at
        # 150 %) between the 26 px title bar and the 29 px link bar (Frame 79, [design reference]).
        self.root.geometry(self._main_size(1200, 810, centered=True))
        self._apply_main_minsize()
        self._build_window()
        self._refresh_project()
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        # The title bar's menus open from the keyboard as the native menu bar's did.
        for key, name in (("f", "File"), ("F", "File"), ("e", "Edit"), ("E", "Edit")):
            self.root.bind(f"<Alt-KeyPress-{key}>", lambda _event, name=name: self.title_bar.open_menu(name))
        # The custom frame takes over once the window has mapped (the page builders may
        # already have mapped it, unseen: it stays transparent until then). Bound on the
        # window's own tag (not on every child's <Map>), and unbound once it has run.
        self._window_chrome_map = None
        if self.root.winfo_ismapped():
            self._finish_window_chrome()
        else:
            tag = window_chrome.window_tag(self.root)
            self._window_chrome_map = (tag, self.root.bind_class(tag, "<Map>", self._finish_window_chrome, add="+"))
        self.root.bind("<Control-s>", lambda _event: self.save())
        self.root.bind("<Control-o>", lambda _event: self.open())
        self.root.bind("<Control-n>", lambda _event: self.new())
        self.root.bind("<Control-z>", self._history_shortcut)
        self.root.bind("<Control-y>", lambda event: self._history_shortcut(event, True))
        self.root.bind("<Control-Shift-Z>", lambda event: self._history_shortcut(event, True))
        self._init_collab()
        self.root.after(80, self._poll)
        self.root.after(1500, self._tick_tracks_status)
        self._submit("Looking for Deadlock", _startup_scan, self._startup_scanned)

    def _px(self, value):
        """Design pixels (a number or a padding tuple) at this window's display scale."""
        # Bare test objects (DollyApp.__new__) draw at 100 %.
        return even_px(getattr(self, "ui_scale", 1.0), value)

    def _chars(self, count):
        """A ttk ``width`` of ``count`` characters, kept at its 100 % size in design px."""
        return chars(self.root, count) if getattr(self, "ui_scale", 1.0) != 1.0 else count

    def _window_dimensions(self, width, height):
        """A dialog's design-px client size in screen pixels, clamped so its framed window fits the work area."""
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = chrome.frame_size(menu=False)
        # Tk reports the primary display size even when the owner is on a
        # larger monitor. Do not let that smaller size cap the chosen work area.
        screen_width = max(self.root.winfo_screenwidth(), right - left)
        screen_height = max(self.root.winfo_screenheight(), bottom - top)
        return (min(self._px(width), right - left - frame_width, screen_width - self._px(40)),
                min(self._px(height), bottom - top - frame_height, screen_height - self._px(80)))

    def _window_size(self, width, height, *, centered=False):
        """Tk geometry for a dialog's design-px client size; ``centered`` also centres it on the work area."""
        width, height = self._window_dimensions(width, height)
        if not centered:
            return f"{width}x{height}"
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = chrome.frame_size(menu=False)
        x = left + max(0, (right - left - width - frame_width) // 2)
        y = top + max(0, (bottom - top - height - frame_height) // 2)
        return f"{width}x{height}+{x}+{y}"

    def _frameless(self):
        """Whether Dolly draws the main window's whole frame (its own title bar, no Windows caption)."""
        window = getattr(self, "window_chrome", None)
        return bool(window is not None and window.frameless)

    def _frame_size(self):
        """Width and height the main window's frame adds round its client area (none when frameless)."""
        return (0, 0) if self._frameless() else chrome.frame_size(menu=False)

    def _bars_px(self):
        """Screen px of the title bar and the link bar (USER-ADDITIONS UPDATE 20)."""
        return window_bars.bars_px(getattr(self, "ui_scale", 1.0))

    def _main_dimensions(self, width, height):
        """The main window's client size for a ``width`` x ``height`` design-px page area.

        The client is the stage plus the title and link bars (USER-ADDITIONS UPDATE 20), so
        every page keeps the area it had under the native caption. Clamped so the window with
        its frame fits the monitor's work area; a framed window also keeps clear of the screen
        edges, as before (the frameless one fits its work area exactly).
        """
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = self._frame_size()
        width = min(self._px(width), right - left - frame_width)
        height = min(self._px(height) + self._bars_px(), bottom - top - frame_height)
        if not self._frameless():
            width = min(width, max(self.root.winfo_screenwidth(), right - left) - self._px(40))
            height = min(height, max(self.root.winfo_screenheight(), bottom - top) - self._px(80))
        return width, height

    def _main_minsize(self):
        """Comfortable minimum main window size that fits Windows half-screen tiling
        and never locks a high-DPI or small screen at 100% height."""
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = self._frame_size()
        work_w = max(480, right - left - frame_width)
        work_h = max(420, bottom - top - frame_height)
        min_w = min(self._px(920), int(work_w * 0.90))
        min_h = min(self._px(640) + self._bars_px(), int(work_h * 0.90))
        return max(480, min_w), max(420, min_h)

    def _apply_main_minsize(self):
        min_w, min_h = self._main_minsize()
        self.root.minsize(min_w, min_h)
        window = getattr(self, "window_chrome", None)
        if window is not None and hasattr(window, "set_min_size"):
            window.set_min_size(min_w, min_h)

    def _main_size(self, width, height, *, centered=False):
        """Tk geometry of the main window for a design-px page area; ``centered`` centres it on the work area."""
        width, height = self._main_dimensions(width, height)
        if not centered:
            return f"{width}x{height}"
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = self._frame_size()
        x = left + max(0, (right - left - width - frame_width) // 2)
        y = top + max(0, (bottom - top - height - frame_height) // 2)
        return f"{width}x{height}+{x}+{y}"

    def _caption_buttons_shown(self):
        """Whether the title bar draws minimize/maximize/close: not beside a native caption.

        Hidden test and capture windows (and the hidden bundle self-test) keep a native frame
        nobody sees; they draw the buttons too, so they look like the real window.
        """
        window = getattr(self, "window_chrome", None)
        return window is None or window.frameless or window.skipped in ("quiet", "withdrawn")

    def _finish_window_chrome(self, event=None):
        """On the first map: the custom frame takes over, or the window keeps its native one."""
        if event is not None and event.widget is not self.root:
            return
        if getattr(self, "_window_chrome_done", False):
            return
        self._window_chrome_done = True
        binding, self._window_chrome_map = getattr(self, "_window_chrome_map", None), None
        if binding is not None:
            widgets.safe_unbind(self.root, "<Map>", binding[1], tag=binding[0])
        window = self.window_chrome
        if window.frameless:
            if window.finish():
                self._edge_resizer = window_chrome.EdgeResizer(self.root, window)
                self._edge_resizer.attach()
                return
            # The native frame is back: its caption has the buttons, and it takes its own space.
            # The window was sized and centred for no frame (it may fill the work area exactly):
            # size it again so the framed window fits the work area.
            self.title_bar.set_caption_buttons(False)
            self._apply_main_minsize()
            self.root.geometry(self._main_size(1200, 810, centered=True))
            chrome.style_title_bar(self.root)

    def _style(self):
        from . import gui_theme
        gui_theme.initialize(self.root)
        # Valve's display faces load privately from the user's own game install
        # when it has them; the named fonts update in place, so a later game
        # path (discovery, Browse) can still upgrade them.
        fonts.request_private_fonts(self.root, self.game_path.get())
        fonts.on_change(self.root, lambda: gui_theme.apply_display_fonts(self.root))

    def _request_display_fonts(self):
        """Look for the display faces in a newly chosen game folder, once per burst of edits."""
        if getattr(self, "_font_request_job", None) is not None:
            return

        def request():
            self._font_request_job = None
            fonts.request_private_fonts(self.root, self.game_path.get())
        self._font_request_job = self.root.after_idle(request)

    def _build_menu(self):
        """The File and Edit menus, opened from the title bar (USER-ADDITIONS UPDATE 20).

        Commands that open native modal dialogs (file pickers, prompts) are
        deferred via ``after_idle`` so ``TitleBar.open_menu`` finishes
        ``menu.tk_popup`` and releases its menu grab before Win32 enters a
        modal COM dialog loop.
        """
        def defer(fn):
            return lambda fn=fn: self.root.after_idle(fn)

        file_menu = self.file_menu = tk.Menu(self.root, tearoff=False)
        file_menu.add_command(label="New shot / scene", accelerator="Ctrl+N", command=defer(self.new))
        file_menu.add_command(label="Open shot / scene…", accelerator="Ctrl+O", command=defer(self.open))
        file_menu.add_command(label="Save", accelerator="Ctrl+S", command=defer(self.save))
        file_menu.add_command(label="Save as…", command=defer(lambda: self.save(save_as=True)))
        file_menu.add_command(label="Rename…", command=defer(self.rename))
        file_menu.add_separator()
        file_menu.add_command(label="Import shot pack (.dlypack)…",
                              command=defer(self.import_shot_pack))
        file_menu.add_command(label="Export shot pack (.dlypack)…",
                              command=defer(self.export_shot_pack))
        file_menu.add_command(label="Export Stage USD (.usda)…",
                              command=defer(self.export_stage_usd))
        file_menu.add_separator()
        file_menu.add_command(label="Exit", command=self._on_close)
        self.edit_menu = tk.Menu(self.root, tearoff=False, postcommand=self._refresh_history_menu)
        self.edit_menu.add_command(label="Undo shot edit", accelerator="Ctrl+Z", command=self.undo_shot)
        self.edit_menu.add_command(label="Redo shot edit", accelerator="Ctrl+Y", command=self.redo_shot)

    def _build_window(self):
        # The title bar on top and the link bar at the bottom span the window (UPDATE 20); between
        # them the sidebar column sits beside the stage canvas. Pages stay in the hidden-tab
        # notebook placed on the stage, so notebook.select() still switches them.
        self.root.columnconfigure(1, weight=1)
        self.root.rowconfigure(0, minsize=px(self.ui_scale, window_bars.TOP_HEIGHT))
        self.root.rowconfigure(1, weight=1)
        self.root.rowconfigure(2, minsize=px(self.ui_scale, window_bars.BOTTOM_HEIGHT))
        self.title_bar = window_bars.TitleBar(self.root, scale=self.ui_scale, chrome=self.window_chrome,
                                              menus=(("File", self.file_menu), ("Edit", self.edit_menu)),
                                              on_close=self._on_close)
        self.title_bar.set_caption_buttons(self._caption_buttons_shown())
        self.title_bar.set_title("Untitled shot")
        self.title_bar.grid(row=0, column=0, columnspan=2, sticky="ew")
        self.link_bar = window_bars.LinkBar(self.root, scale=self.ui_scale)
        self.link_bar.grid(row=2, column=0, columnspan=2, sticky="ew")
        # One posterized clock per window moves the backdrop, stickers, busy dot
        # and progress line together; the backdrop registers first.
        self.boil = BoilClock.of(self.root)
        assets = art.load(self.root)
        self.backdrop = Backdrop(self.root, scale=self.ui_scale, assets=assets)
        self.backdrop.install()
        self.sidebar = Sidebar(self.root, scale=self.ui_scale, version=__version__,
                               driver_var=self.driver_indicator, assets=assets)
        self.sidebar.grid(row=1, column=0, sticky="ns")
        self.stage = Stage(self.root, scale=self.ui_scale, backdrop=self.backdrop)
        self.stage.grid(row=1, column=1, sticky="nsew")
        self.update_notice_parent = self.stage.notice_host
        workspace = self.stage.workspace
        style = ttk.Style(self.root)
        style.layout("Navigation.TNotebook.Tab", [])
        # No client element either: clam's draws a fixed 2 px border, which
        # would frame the Replay page's backdrop in the window colour.
        style.layout("Navigation.TNotebook", [])
        self.notebook = ttk.Notebook(workspace, style="Navigation.TNotebook")
        self.notebook.grid(row=0, column=0, sticky="nsew")
        self.setup_tab = ttk.Frame(self.notebook)
        self.camera_tab = ttk.Frame(self.notebook)
        self.cvar_tab = ttk.Frame(self.notebook)
        self.scene_tab = ttk.Frame(self.notebook)
        self.settings_tab = ttk.Frame(self.notebook)
        self.controls_tab = ttk.Frame(self.notebook)
        self.export_tab = ttk.Frame(self.notebook)
        self.tools_tab = ttk.Frame(self.notebook)
        self.replays_tab = self.setup_tab
        # Shot Playback host cards by notebook tab (the docks of Camera and Look).
        self._playback_hosts = {}
        self.navigation = {}
        for title, icon, tab in (("Home", "home", self.setup_tab), ("Camera", "camera", self.camera_tab),
                                 ("Look", "look", self.cvar_tab), ("Scene", "scene", self.scene_tab),
                                 ("Export", "export", self.export_tab),
                                 ("Tools", "tools", self.tools_tab),
                                 ("Controls", "controls", self.controls_tab),
                                 ("Settings", "settings", self.settings_tab)):
            self.notebook.add(tab, text=title)
            self.navigation[str(tab)] = self.sidebar.add_item(
                str(tab), title, icon, lambda page=tab: self._select_page(page))
        self._build_setup()
        gui_layout.build_settings(self)
        self._build_keybinds()
        gui_layout.build_camera(self)
        self._build_fixed_dialog()
        gui_layout.build_look(self)
        gui_layout.build_scene(self)
        self._refresh_weather()
        self._refresh_citadel_dof()
        self._build_export()
        self._build_tools()
        self._apply_editor_mode()
        # Shot Playback is built after the notebook so it stacks above every page.
        gui_layout.build_playback(self, workspace)
        self._build_shell()
        self.notebook.bind("<<NotebookTabChanged>>", self._tab_changed)
        self._tab_changed()
        self.log_dialog = tk.Toplevel(self.root)
        chrome.style_title_bar(self.log_dialog)
        self.log_dialog.title("Dolly activity log")
        self.log_dialog.geometry(self._window_size(880, 458))
        self.log_dialog.configure(bg=BG)
        self.log_dialog.transient(self.root)
        self.log_dialog.protocol("WM_DELETE_WINDOW", self._close_log)
        self.log_frame = ttk.Frame(self.log_dialog, padding=self._px((24, 22, 24, 24)))
        self.log_frame.pack(fill="both", expand=True)
        tk.Label(self.log_frame, text="Dolly activity log", bg=BG, fg=TEXT,
                 font=fonts.font(self.log_dialog, "page_title"), anchor="w").pack(
                     fill="x", pady=self._px((0, 15)))
        log_card = ttk.Frame(self.log_frame, style="Rounded.Card.TFrame", padding=self._px(20))
        log_card.pack(fill="both", expand=True)
        self.log_widget = tk.Text(log_card, height=3, bg=FIELD, fg=TEXT, relief="flat",
                                  padx=self._px(14), pady=self._px(12),
                                  font=(MONO, -self._px(12)), wrap="word", state="disabled")
        self.log_widget.pack(side="left", fill="both", expand=True)
        scroll = ttk.Scrollbar(log_card, command=self.log_widget.yview)
        scroll.pack(side="right", fill="y")
        self.log_widget.configure(yscrollcommand=scroll.set)
        for entry in getattr(self, "_early_log", ()):
            self._log(entry)
        self._early_log = []
        self.log_dialog.withdraw()
        if not self._frameless():
            chrome.style_title_bar(self.root)   # the native caption stays: recolour it

    def _build_shell(self):
        """Header, footer links, status line and stickers on the stage (Figma [design reference], [design reference])."""
        self.stop_action = ActionProxy("Stop / restore",
                                       lambda: self._session_operation("Stopping", self.controller.stop),
                                       label="STOP/RESTORE")
        self.stage.set_secondary(self.stop_action)
        self.stage.register_page(str(self.setup_tab), title=replay_page.TITLE, subtitle=replay_page.SUBTITLE,
                                 primary=self.play_replay_button)
        self._show_session_header()
        # START stays Replay's; the other pages take their header copy from their modules.
        from .ui import studio_tools_page
        for tab, page in ((self.camera_tab, camera_page), (self.cvar_tab, look_page),
                          (self.scene_tab, scene_page), (self.export_tab, export_page),
                          (self.tools_tab, studio_tools_page),
                          (self.controls_tab, controls_page), (self.settings_tab, settings_page)):
            self.stage.register_page(str(tab), title=page.TITLE, subtitle=page.SUBTITLE)
        # The kit pages' rail sits in a gutter right of the page column (PLAN-5 N8).
        self.stage.set_rail_gutter(KitPage.GUTTER)
        # CANCEL follows cancel_startup_button exactly: the poll enables it while
        # a startup can still be cancelled, and pressing it disables it again.
        self.stage.set_cancel(self.cancel_startup_button)
        self._log_link_text = tk.StringVar(value="Show log")
        self.show_log.trace_add("write", lambda *_args: self._log_link_text.set(
            "Hide log" if self.show_log.get() else "Show log"))
        self.stage.set_links((FooterLink("Open output folder", self._open_output_folder),
                              FooterLink(self._log_link_text, self._toggle_log_link),
                              FooterLink("Export Diagnostics", self._diagnostics)))
        self.stage.bind_progress(self.startup_bar)
        self.stage.bind_status(self._footer_status, (self.status_text, self.startup_progress, self.busy_text))
        self.stage.bind_session(self.session_text, _session_tone)
        self.stage.bind_context(self._shell_context, (self.busy_text,))
        self.status_label = self.stage.status_label
        self.game_path.trace_add("write", lambda *_args: self._request_display_fonts())
        self.game_path.trace_add("write", lambda *_args: self._refresh_seasonal_map_status())

    def _footer_status(self):
        """(text, dot state): startup progress while starting, otherwise the status message."""
        starting = getattr(self, "startup_cancel", None) is not None
        text = self.startup_progress.get() if starting else self.status_text.get()
        if starting or getattr(self, "busy", False):
            return text, "busy"
        if self.status_text.get() and self.status_text.get() == getattr(self, "_status_error_text", None):
            return text, "error"
        return text, "ready"

    def _shell_context(self):
        """Header right, second line: the current work, if any (the shot name is the window title)."""
        return self.busy_text.get()

    def _toggle_log_link(self):
        self.show_log.set(not self.show_log.get())
        self._toggle_log()

    def _build_setup(self):
        gui_layout.build_library(self)

    def _apply_editor_mode(self):
        # Old saved full_editor=False values must not hide desktop tools.
        self.full_editor.set(True)
        for tab in (self.camera_tab, self.cvar_tab, self.scene_tab):
            self.notebook.tab(tab, state="normal")
        self._tab_changed()

    def _save_layout_paths(self):
        def save():
            self._commit_settings(game_path=self.game_path.get(),
                                  replay_folder=self.replay_folder.get(), demo_path=self.demo_path.get())
            self.status_text.set("Game and replay paths saved.")
        self._guard("Save paths", save)

    def _open_output_folder(self):
        def open_folder():
            path = Path(self.video_path.get()).expanduser().resolve().parent
            if not path.is_dir():
                raise ValueError("Choose an existing output folder first.")
            os.startfile(str(path))
        self._guard("Open output folder", open_folder)

    def _select_page(self, tab):
        """Switch to ``tab`` with Shot Playback already in that page's host card.

        Camera and Look pin the shared playback frame in their docks and show in a
        window tall enough for their cards. Adopting the frame and sizing the window
        before the switch lets the page lay out once at its final size;
        ``<<NotebookTabChanged>>`` (still the fallback) would lay it out twice. The page
        already shown keeps the window as it is.

        Never send ``WM_SETREDRAW`` to the top-level HWND here: Win32 clears
        ``WS_VISIBLE`` on ``WM_SETREDRAW(FALSE)``, which discards ``WS_EX_LAYERED``
        child card surfaces and causes Tk to mark the window ``withdrawn`` during
        ``root.geometry`` / ``update_idletasks``.
        """
        if str(tab) == self.notebook.select():
            self._host_timeline(tab)
            return
        self._switching_tab = True
        try:
            self._host_timeline(tab)
            self._fitted_tab = str(tab)
            self.notebook.select(tab)
            self._last_synced_tab = None
            self._tab_changed(animate_sidebar=False)
            page = self._tall_page(tab)
            if page is not None:
                try:
                    page.layout_now()
                except tk.TclError:
                    pass
            try:
                self.root.update_idletasks()
            except tk.TclError:
                pass
            bd = getattr(self.root, "_dolly_backdrop", None)
            if bd is not None:
                try:
                    bd._catch_up()
                except Exception:
                    pass
            try:
                from .ui.stage_page import refresh_retained_surfaces
                refresh_retained_surfaces(self.root)
            except Exception:
                pass
            # Start the 144 Hz sidebar highlight slide AFTER notebook/layout settle so it gets its full 200 ms.
            sidebar = getattr(self, "sidebar", None)
            if sidebar is not None:
                try:
                    if sidebar.winfo_exists():
                        sidebar.select(str(tab))
                except tk.TclError:
                    pass
        finally:
            self._switching_tab = False

    def _tall_page(self, tab):
        """The kit page of ``tab`` when it is Camera, Look or Scene (shown in a taller window), else None."""
        for name, page in (("camera_tab", "camera_page"), ("cvar_tab", "look_page"), ("scene_tab", "scene_page")):
            if hasattr(self, name) and str(tab) == str(getattr(self, name)):
                return getattr(self, page, None)
        return None

    def _height_page(self, tab):
        """The page whose cards set ``tab``'s window height: Camera takes Look's, Look its own.

        USER-ADDITIONS UPDATE 19: Camera opens as tall as Look (Look shows every card), and
        Camera's bento scrolls inside that height.
        """
        # Scene opens as tall as Look too, so switching between the three never resizes the window.
        if any(hasattr(self, name) and str(tab) == str(getattr(self, name)) for name in ("camera_tab", "scene_tab")):
            return getattr(self, "look_page", None) or self._tall_page(tab)
        return self._tall_page(tab)

    def _page_height(self, tab):
        """Client height (px) for Camera or Look: every card of Look with no page scroll; None elsewhere.

        USER-ADDITIONS UPDATE 17.3 and 19. The shell's header rows, the cards of
        :meth:`_height_page` as laid out now (adopting Shot Playback lays the page out,
        :meth:`_host_timeline`), the pinned Shot Playback card (the same card on both pages)
        with Replay's gap under it, and the footer rows; the stage uses its design rows from
        ``chrome.DESIGN_HEIGHT`` up, its compact rows below. The client is that stage plus
        the rows outside it: the title and link bars (USER-ADDITIONS UPDATE 20).
        """
        page, stage = self._height_page(tab), getattr(self, "stage", None)
        if page is None or stage is None:
            return None
        s = self.ui_scale
        host = getattr(self, "_playback_hosts", {}).get(str(tab))
        # Unpinned (a very short window) the card is the last card of the content instead.
        docked = 0
        if host is not None and host.adopted is not None and host.mode == "dock":
            docked = px(s, page.DOCK_TOP_GAP) + host.card_height()
        notice = stage.notice_host.winfo_reqheight()

        def height(row):
            top = px(s, chrome.PAGE_TOP[row])
            if notice > 1:
                top = max(top, px(s, chrome.NOTICE_TOP[row]) + notice + px(s, chrome.NOTICE_GAP))
            return top + page.content_height + docked + end_gap(s, row == 1) + px(s, chrome.PAGE_BOTTOM[row])
        needed = height(0)
        if needed < px(s, chrome.DESIGN_HEIGHT):
            needed = height(1)
        if stage.winfo_height() > 1:
            needed += max(0, self.root.winfo_height() - stage.winfo_height())
        else:
            needed += self._bars_px()
        return needed

    def _laid_out_for_switch(self, page):
        """Whether ``page`` (hidden) was laid out at the width it gets when shown.

        Hidden notebook pages keep the width they last had; one never shown lays out at
        its design width. A window resized on another page leaves it stale until shown.
        """
        width = self.notebook.winfo_width()
        if page.winfo_width() > 1:
            return page.winfo_width() == width
        spec = page.spec
        design = spec.main + spec.gap + spec.side if spec is not None else 613
        return px(self.ui_scale, design) + px(self.ui_scale, page.GUTTER) == width

    def _fit_window_to_page(self, tab, *, shown=False):
        """Keep one steady outer window height across all tabs; taller pages scroll smoothly inside."""
        self._fitted_tab = str(tab)
        self._grown_window = None

    def _schedule_refit(self, tab, passes=3):
        """Fit the window to ``tab`` once it shows at its width (a few idle passes at most)."""
        self._refit_tab = (str(tab), passes)
        if getattr(self, "_refit_job", None) is None:
            self._refit_job = self.root.after_idle(self._refit)

    def _refit(self):
        self._refit_job = None
        tab, passes = self._refit_tab
        try:
            if self.notebook.select() != tab:
                return   # left before it ran
            page = self._tall_page(tab)
            if page.winfo_width() != self.notebook.winfo_width() and passes > 1:
                self._schedule_refit(tab, passes - 1)
                return
            page.layout_now()
        except tk.TclError:
            return   # closed before it ran
        self._fit_window_to_page(tab, shown=True)

    def _host_timeline(self, tab):
        """Hand ``timeline_frame`` to ``tab``'s Shot Playback card, or hide it (PLAN-5 N10).

        One host at a time: the frame is released from the page that held it, and the
        handover is one ``place`` and one ``place_forget`` (nothing is created).
        """
        frame = getattr(self, "timeline_frame", None)
        if frame is None:
            return
        host = getattr(self, "_playback_hosts", {}).get(str(tab))
        current = getattr(frame, "_kit_host", None)
        if current is not None and current is not host:
            current.release(frame)
        if host is not None:
            host.adopt(frame)

    def _tab_changed(self, _event=None, *, animate_sidebar=True):
        if not hasattr(self, "timeline_frame"):
            return
        selected = self.notebook.select()
        if _event is not None and selected == getattr(self, "_last_synced_tab", None):
            return
        self._last_synced_tab = selected
        if animate_sidebar:
            sidebar = getattr(self, "sidebar", None)
            if sidebar is not None:
                try:
                    if sidebar.winfo_exists():
                        sidebar.select(selected)
                except tk.TclError:
                    pass
        stage = getattr(self, "stage", None)
        if stage is not None:
            try:
                if stage.winfo_exists():
                    stage.show_page(selected)
            except tk.TclError:
                pass
        if selected == str(getattr(self, "tools_tab", "")):
            tools_page = getattr(self, "tools_page", None)
            if tools_page is not None:
                try:
                    tools_page.layout_now()
                except tk.TclError:
                    pass
            tools_view = getattr(self, "tools_view", None)
            if tools_view is not None and not getattr(self, "_replay_index_running", False):
                try:
                    if not getattr(self, "_tools_catalog_loaded", False):
                        self._tools_catalog_loaded = True
                        tools_view.refresh_moments()
                    tools_view.refresh_history()
                except Exception:
                    pass
        self._host_timeline(selected)
        self._fitted_tab = str(selected)

    def _build_export(self):
        gui_layout.build_export(self)

    def _build_tools(self):
        from . import render_history, replay_catalog
        from .ui import studio_tools_page

        self._replay_index_cancel: threading.Event | None = None
        self._replay_index_running = False
        self._tools_catalog_loaded = False

        def _post_ui(fn):
            try:
                if self.root.winfo_exists():
                    self.root.after(0, fn)
            except tk.TclError:
                pass

        def _index_folder():
            if self._replay_index_running:
                cancel_ev = self._replay_index_cancel
                if cancel_ev is not None:
                    cancel_ev.set()
                tools_view = getattr(self, "tools_view", None)
                if tools_view is not None:
                    tools_view.set_indexing(True, "Cancelling replay indexing…")
                self.status_text.set("Cancelling replay indexing…")
                return

            initial_dir = ""
            try:
                raw_dir = str(self.replay_folder.get() or "").strip()
                if raw_dir and Path(raw_dir).is_dir():
                    initial_dir = raw_dir
            except Exception:
                initial_dir = ""

            folder = filedialog.askdirectory(
                title="Select replay folder to index into Replay Catalog",
                initialdir=initial_dir or None,
                parent=self.root,
            )
            if not folder:
                return

            folder_path = Path(folder)
            cancel_ev = threading.Event()
            self._replay_index_cancel = cancel_ev
            self._replay_index_running = True
            tools_view = getattr(self, "tools_view", None)
            if tools_view is not None:
                tools_view.set_indexing(True, f"Scanning {folder_path.name}…")
            self.status_text.set(f"Indexing replays in {folder_path.name}…")

            def _worker():
                last_refresh = [0.0]

                def _on_progress(done: int, total: int, res):
                    name = Path(str(res.demo_path)).name
                    msg = f"Indexing {done} / {total} · {name}…"
                    now = time.monotonic()
                    should_refresh = (
                        res.status == "indexed"
                        and res.moment_count > 0
                        and (now - last_refresh[0]) >= 1.25
                    )
                    if should_refresh:
                        last_refresh[0] = now

                    def _apply_progress():
                        if not self._replay_index_running:
                            return
                        tv = getattr(self, "tools_view", None)
                        if tv is not None:
                            if should_refresh:
                                tv.refresh_moments(status_override=msg)
                            else:
                                tv.set_indexing(True, msg)
                        self.status_text.set(msg)
                    _post_ui(_apply_progress)

                try:
                    with replay_catalog.ReplayCatalog() as cat:
                        summary = cat.index_folder(
                            folder_path,
                            progress_callback=_on_progress,
                            cancel_event=cancel_ev,
                        )
                except Exception as exc:
                    err = str(exc) or exc.__class__.__name__
                    def _apply_error():
                        self._replay_index_running = False
                        self._replay_index_cancel = None
                        tv = getattr(self, "tools_view", None)
                        if tv is not None:
                            tv.set_indexing(False, f"Indexing failed: {err}")
                        self.status_text.set(f"Replay Catalog indexing failed: {err}")
                    _post_ui(_apply_error)
                    return

                def _apply_done():
                    self._replay_index_running = False
                    self._replay_index_cancel = None
                    self._tools_catalog_loaded = True
                    parts = [f"{summary.indexed} new", f"{summary.skipped} cached"]
                    if summary.failed:
                        parts.append(f"{summary.failed} failed")
                    prefix = "Indexing cancelled" if summary.cancelled else "Indexed"
                    done_msg = f"{prefix}: {' · '.join(parts)}."
                    tv = getattr(self, "tools_view", None)
                    if tv is not None:
                        tv.set_indexing(False)
                        tv.refresh_moments(status_override=done_msg)
                    self.status_text.set(f"Replay Catalog: {done_msg}")
                _post_ui(_apply_done)

            threading.Thread(target=_worker, name="dolly-replay-index", daemon=True).start()

        def _search(query: str, hero: str) -> list[dict]:
            with replay_catalog.ReplayCatalog() as cat:
                hits = cat.search_moments(query, hero=hero or None, limit=80)
            return [
                {
                    "demo_path": h.demo_path,
                    "hero": h.hero or h.player_name,
                    "player_name": h.player_name,
                    "kind": h.kind,
                    "tick": h.tick,
                    "time_s": h.time_s,
                    "label": h.description,
                    "match_id": h.match_id,
                }
                for h in hits
            ]

        def _jump(row: dict):
            demo = str(row.get("demo_path") or "").strip()
            tick = int(row.get("tick") or 0)
            if demo and Path(demo).exists():
                self.demo_path.set(demo)
                self._select_page(self.setup_tab)
                self.status_text.set(f"Selected {Path(demo).name} @ tick {tick} from Moment Finder.")

        def _load_history() -> list[dict]:
            ws = getattr(self, "_demo_workspace", None)
            entries = getattr(ws, "render_history", None) or ()
            return [e.to_dict() if hasattr(e, "to_dict") else dict(e) for e in entries]

        def _recall(row: dict):
            entry = render_history.RenderTake.from_dict(row) if isinstance(row, dict) else row
            settings = render_history.recall_settings(entry)
            if settings.get("fps") and hasattr(self, "video_fps"):
                self.video_fps.set(str(int(round(float(settings["fps"])))))
            if settings.get("codec") and hasattr(self, "video_codec"):
                self.video_codec.set(str(settings["codec"]))
            self._select_page(self.export_tab)
            self.status_text.set("Recalled render settings onto Export tab.")

        def _reveal(row: dict):
            out = str(row.get("output_path") or "").strip()
            if out and Path(out).parent.exists():
                os.startfile(str(Path(out).parent))

        actions = studio_tools_page.ToolsActions(
            index_replay_folder=_index_folder,
            search_moments=_search,
            jump_to_moment=_jump,
            freeze_replay_moment=self.freeze_replay_moment_to_stage,
            lift_replay_span=self.lift_replay_span_to_stage,
            import_mocap=self.import_mocap_to_stage,
            open_face_capture=self._open_face_capture,
            open_sound_browser=self._open_sound_browser,
            browse_anim_audio=self._browse_anim_audio,
            toggle_hero_take=self._toggle_hero_take,
            settle_hero_ragdoll=self._settle_hero_ragdoll,
            open_stage_collab=self._open_stage_collab,
            load_render_history=_load_history,
            recall_render_take=_recall,
            reveal_render_take=_reveal,
            export_diagnostics=self._diagnostics,
            check_dof=self._check_dof,
            refresh_previews=self._refresh_character_previews,
            recover_game_config=self._recover_game_config,
        )
        self.tools_view = studio_tools_page.StudioToolsPage(self.tools_tab, actions)
        self.tools_page = self.tools_view.tools_page

    def _video_source_changed(self, _event=None):
        from .editor_publication import demo_range_plan
        pov = self.video_source.get() == "Player POV"
        single_attach = len(self.project.keyframes) == 1 and self.project.keyframes[0].source == "attach"
        plan = demo_range_plan(self) if pov else {}
        pov_auto_range = bool(pov and plan.get("available") and plan.get("ok"))
        self.video_pov_controls.set_visible((pov and not pov_auto_range) or single_attach)
        hint = getattr(self, "video_pov_hint", None)
        if hint is not None:
            hint.set_visible(pov)
        self.video_start_button.configure(text="Record POV" if pov else "Record video")
        self._sync_export_loop_range()
        self._update_export_camera_note()
        self._publish_native_editor_state()

    def _export_loop_range_changed(self, _event=None):
        """The desktop "Use In/Out range" check mirrors the controller's session flag."""
        variable = getattr(self, "export_loop_range", None)
        setter = getattr(self.controller, "set_export_loop_range", None)
        if variable is None or not callable(setter):
            return
        try:
            setter(bool(variable.get()))
        except (ValueError, RuntimeError) as exc:
            variable.set(False)
            self.status_text.set(str(exc))
        self._sync_export_loop_range()
        self._publish_native_editor_state()

    def _sync_export_loop_range(self):
        """Show, enable and label the "Use In/Out range" row from the open replay."""
        view = getattr(self, "export_view", None)
        row = getattr(view, "video_range_row", None)
        variable = getattr(self, "export_loop_range", None)
        if row is None or variable is None:
            return
        from .editor_publication import demo_range_plan
        from .demo_workspace import format_time
        from .demo_loop import format_duration
        plan = demo_range_plan(self)
        pov = getattr(self, "video_source", None) is not None and self.video_source.get() == "Player POV"
        single_attach = len(self.project.keyframes) == 1 and self.project.keyframes[0].source == "attach"
        pov_auto_range = bool(pov and plan.get("available") and plan.get("ok"))
        pov_controls = getattr(self, "video_pov_controls", None)
        if pov_controls is not None:
            show_dur = (pov and not pov_auto_range) or single_attach
            pov_controls.set_visible(show_dur)
        available = bool(plan.get("available"))
        pov_row = getattr(view, "video_pov_range_row", None)
        if pov_row is not None:
            row.set_visible(available and not pov)
            pov_row.set_visible(available and pov)
        else:
            row.set_visible(available)
        self._range_row_visible = available
        if not available:
            if variable.get():
                variable.set(False)
            return
        if variable.get() != bool(plan.get("on")):
            variable.set(bool(plan.get("on")))
        check = getattr(view, "video_range_check", None)
        if check is not None and not pov:
            check.state(["!disabled"] if plan.get("ok") else ["disabled"])
        status = self.controller.demo_workspace_status()
        rate = status.get("tick_rate") or getattr(self.project, "tick_rate", 64) or 64
        if plan.get("ok"):
            text = (f"{format_time(status['in_tick'] / rate)} – {format_time(status['out_tick'] / rate)}"
                    f" · {format_duration(plan['seconds'])}")
        else:
            text = plan.get("reason", "")
        if view.video_range_text.get() != text:
            view.video_range_text.set(text)
        combo = getattr(self, "video_pov_duration_combo", None)
        if combo is not None:
            combo.state(["disabled"] if plan.get("on") and plan.get("ok") else ["!disabled"])

    def _pov_duration_changed(self, _event=None):
        """Desktop Replay seconds: the in-game Export drawer follows at once."""
        self._publish_native_editor_state()

    def _publish_native_editor_state(self):
        """Republish DLYEDIT1 now rather than on the next editor poll.

        Export choices made on the desktop (camera source, Replay seconds) must
        reach the in-game Export drawer immediately. Without a game there is
        nothing to publish, and a failed publication only waits for the poll.
        """
        if getattr(self, "closed", False) or getattr(self, "_editor_closed", False):
            return
        try:
            editor_session.configure(self)
        except Exception:  # noqa: BLE001 - the regular poll republishes it
            LOG.debug("Native editor publication deferred to the next poll", exc_info=True)

    def _output_template_root(self) -> Path:
        configured = getattr(getattr(self, "app_settings", None), "export_folder", "") or ""
        if configured:
            p = Path(configured)
            if p.is_dir():
                return p
        current = Path(self.video_path.get().strip()) if self.video_path.get().strip() else None
        if current is not None and current.parent.is_dir():
            return current.parent
        videos = Path.home() / "Videos"
        return videos if videos.is_dir() else Path.home()

    def _suggested_video_path(self, directory: Path | None = None) -> Path:
        base_dir = directory if (directory is not None and directory.is_dir()) else self._output_template_root()
        label = self.video_output_template.get() if hasattr(self, "video_output_template") else ""
        template = file_ops.OUTPUT_TEMPLATE_BY_LABEL.get(label, file_ops.DEFAULT_OUTPUT_TEMPLATE)
        codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
        container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
        suffix = video_suffix(codec_key, container, ffmpeg_available=self._ffmpeg_available())
        stage_map = getattr(getattr(self, "controller", None), "_stage_map", None) or ""
        demo_name = stage_map or (self.replay_var.get().strip() if hasattr(self, "replay_var") else "")
        try:
            fps = int(self.video_fps.get())
        except (TypeError, ValueError):
            fps = 60
        tick = int(getattr(self.project, "start_tick", 0) or 0)
        hero = ""
        if getattr(self.project, "objects", None):
            for obj in self.project.objects:
                if getattr(obj, "is_character", False) and getattr(obj, "name", ""):
                    hero = obj.name
                    break
        if template == file_ops.DEFAULT_OUTPUT_TEMPLATE:
            return default_video_path(self.project.name, base_dir).with_suffix(suffix)
        try:
            return templated_video_path(
                template, base_dir,
                shot_name=self.project.name,
                demo_name=demo_name,
                hero_name=hero,
                tick=tick,
                pass_name="color",
                fps=fps,
                suffix=suffix,
            )
        except ValueError:
            return default_video_path(self.project.name, base_dir).with_suffix(suffix)

    def _output_template_changed(self, *_args):
        if self.busy or self.video_export.status().get("state") in ACTIVE_STATES:
            return
        self.video_path.set(str(self._suggested_video_path()))

    def _browse_video(self):
        if self.busy or self.video_export.status().get("state") in ACTIVE_STATES:
            return
        current = Path(self.video_path.get())
        codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
        container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
        suffix = video_suffix(codec_key, container, ffmpeg_available=self._ffmpeg_available())
        filetypes = {"mp4": (("MP4 video", "*.mp4"),),
                     "mkv": (("Matroska video", "*.mkv"),),
                     "mov": (("QuickTime movie", "*.mov"),)}[
                         resolve_container(codec_key, container,
                                           ffmpeg_available=self._ffmpeg_available())]
        path = _run_file_dialog(self, filedialog.asksaveasfilename, parent=self.root, title="Record video", defaultextension=suffix,
                                initialdir=str(current.parent), initialfile=current.name,
                                filetypes=filetypes, confirmoverwrite=False)
        if path:
            self.video_path.set(path)
            self._remember_export_folder()

    def _cancel_blender_export(self):
        token = getattr(self, "_blender_cancel", None)
        if token is not None:
            token.set()
            self._blender_status("Cancelling Blender export\u2026")

    def _blender_status(self, text):
        self.status_text.set(text)
        variable = getattr(self, "blender_status_text", None)
        if variable is not None:
            _set_var(variable, text)

    def _blender_auto_path(self):
        """In-game exports have no file dialog: save beside the video output, never overwrite."""
        chosen = self.video_path.get().strip()
        folder = Path(chosen).expanduser().parent if chosen else None
        if folder is None or not folder.is_dir():
            remembered = getattr(self.app_settings, "export_folder", None)
            folder = Path(remembered) if remembered else None
        if folder is None or not folder.is_dir():
            raise ValueError("Choose an output file on the desktop Export tab first.")
        stem = Path(chosen).stem if chosen else ""
        stem = safe_stem(stem or self.project.name)
        for index in range(1, 1000):
            candidate = folder / (f"{stem}.blend" if index == 1 else f"{stem}-{index}.blend")
            if not candidate.exists() and not candidate.is_symlink():
                return candidate
        raise ValueError("Too many .blend files with this name; choose another output name.")

    def _ask_blender_export_options(self):
        """Kara-styled modal dialog for choosing Blender (.blend) export options."""
        from . import blender_export, seasonal_map

        try:
            exe, ver = blender_export.find_blender()
            detected_label = f"Blender {ver[0]}.{ver[1]}.{ver[2]} ({exe.name})"
            detected_path = str(exe)
        except FileNotFoundError as exc:
            detected_label = str(exc)
            detected_path = ""

        game_path = (self.game_path.get() or "").strip() if hasattr(self, "game_path") else ""
        classic_on = bool(getattr(self, "classic_map_no_snow", None) and self.classic_map_no_snow.get())
        classic_ready = bool(seasonal_map.cache_status(game_path=game_path or None).get("ready"))
        default_variant = "classic_no_snow" if (classic_on and classic_ready) else "current"

        result_holder = {}
        dlg = tk.Toplevel(self.root)
        dlg.title("Export to Blender (.blend)")
        dlg.configure(bg=BG_DARK)
        dlg.resizable(False, False)
        dlg.transient(self.root)
        dlg.grab_set()

        frame = tk.Frame(dlg, bg=BG_DARK, padx=20, pady=18)
        frame.pack(fill="both", expand=True)

        tk.Label(
            frame, text="Export Shot to Blender (.blend)",
            bg=BG_DARK, fg=TEXT, font=(UI_FONT, 13, "bold"), anchor="w",
        ).pack(fill="x", pady=(0, 4))
        tk.Label(
            frame,
            text="Builds a 1:1 Deadlock-parity Blender 5.3+ scene with real-time EEVEE Material "
                 "Lighting NPR shaders, Cycles GPU support, real map lighting, and occlusion culling.",
            bg=BG_DARK, fg=TEXT_MUTED, font=(UI_FONT, 9), justify="left", wraplength=460, anchor="w",
        ).pack(fill="x", pady=(0, 14))

        engine_var = tk.StringVar(master=dlg, value="eevee")
        variant_var = tk.StringVar(master=dlg, value=default_variant)
        tex_var = tk.StringVar(master=dlg, value="1024")
        margin_var = tk.StringVar(master=dlg, value="600")
        blender_var = tk.StringVar(master=dlg, value=detected_path)

        def _row(label_text):
            r = tk.Frame(frame, bg=BG_DARK)
            r.pack(fill="x", pady=5)
            tk.Label(
                r, text=label_text, width=16, anchor="w",
                bg=BG_DARK, fg=TEXT, font=(UI_FONT, 9, "bold"),
            ).pack(side="left")
            return r

        r_eng = _row("Render engine")
        for val, lbl in (("eevee", "EEVEE 5.3 (Real-Time NPR)"), ("cycles", "Cycles (Raytraced)")):
            tk.Radiobutton(
                r_eng, text=lbl, variable=engine_var, value=val,
                bg=BG_DARK, fg=TEXT, selectcolor=SURFACE,
                activebackground=BG_DARK, activeforeground=TEXT,
                font=(UI_FONT, 9),
            ).pack(side="left", padx=(0, 14))

        r_var = _row("Map look")
        for val, lbl in (
            ("current", "Current installed map"),
            ("classic_no_snow", "Classic (no snow)" + ("" if classic_ready else " [download in Settings]")),
        ):
            tk.Radiobutton(
                r_var, text=lbl, variable=variant_var, value=val,
                bg=BG_DARK, fg=TEXT, selectcolor=SURFACE,
                activebackground=BG_DARK, activeforeground=TEXT,
                font=(UI_FONT, 9),
            ).pack(side="left", padx=(0, 12))

        r_map = _row("Map slicing")
        map_labels = {
            "Visible Frustum Only (Fastest — Nothing Behind Camera)": "strict_frustum",
            "Visible + Behind-Camera Shadow Shell": "full_with_shell",
            "Visible Map + Wide Margin": "visible_only",
            "Full Map (unsliced — heavy)": "full_unsliced",
            "Heroes & Camera Only": "none",
        }
        map_display = tk.StringVar(
            master=dlg, value="Visible Frustum Only (Fastest — Nothing Behind Camera)"
        )
        map_combo = ttk.Combobox(
            r_map, textvariable=map_display, state="readonly", width=44,
            values=tuple(map_labels.keys()),
        )
        map_combo.pack(side="left", fill="x", expand=True)

        r_tex = _row("Map textures")
        for val, lbl in (("1024", "1K Fast (recommended)"), ("0", "Full native (heavy VRAM)")):
            tk.Radiobutton(
                r_tex, text=lbl, variable=tex_var, value=val,
                bg=BG_DARK, fg=TEXT, selectcolor=SURFACE,
                activebackground=BG_DARK, activeforeground=TEXT,
                font=(UI_FONT, 9),
            ).pack(side="left", padx=(0, 14))

        r_pad = _row("Slice padding")
        for val, lbl in (("400", "10 m (tight)"), ("600", "15 m (balanced)"), ("1200", "30 m (wide)")):
            tk.Radiobutton(
                r_pad, text=lbl, variable=margin_var, value=val,
                bg=BG_DARK, fg=TEXT, selectcolor=SURFACE,
                activebackground=BG_DARK, activeforeground=TEXT,
                font=(UI_FONT, 9),
            ).pack(side="left", padx=(0, 10))

        r_bl = _row("Blender 5.3+")
        tk.Entry(
            r_bl, textvariable=blender_var, bg=SURFACE, fg=TEXT,
            insertbackground=TEXT, relief="flat", font=(MONO_FONT, 9),
        ).pack(side="left", fill="x", expand=True, padx=(0, 6))

        def _browse_blender():
            chosen = filedialog.askopenfilename(
                parent=dlg, title="Select blender.exe (Blender 5.3 or newer)",
                filetypes=(("Blender executable", "blender.exe"), ("All files", "*.*")),
            )
            if chosen:
                blender_var.set(chosen)

        tk.Button(
            r_bl, text="Browse...", command=_browse_blender,
            bg=SURFACE, fg=TEXT, relief="flat", padx=10, pady=3, font=(UI_FONT, 9),
        ).pack(side="left")

        tk.Label(
            frame, text=detected_label, bg=BG_DARK, fg=TEXT_MUTED,
            font=(UI_FONT, 8), anchor="w", wraplength=460, justify="left",
        ).pack(fill="x", pady=(4, 14))

        btns = tk.Frame(frame, bg=BG_DARK)
        btns.pack(fill="x")

        def _confirm():
            result_holder["options"] = blender_export.BlenderExportOptions(
                render_engine=engine_var.get(),
                map_variant=variant_var.get(),
                map_mode=map_labels.get(map_display.get(), "strict_frustum"),
                map_texture_max_size=int(tex_var.get()),
                visible_margin_u=float(margin_var.get()),
                fps=max(1.0, float(self.video_fps.get() or 60)),
                blender_path=blender_var.get().strip(),
            )
            dlg.destroy()

        tk.Button(
            btns, text="Cancel", command=dlg.destroy,
            bg=SURFACE, fg=TEXT, relief="flat", padx=14, pady=6, font=(UI_FONT, 9),
        ).pack(side="right", padx=(8, 0))
        tk.Button(
            btns, text="Choose .blend & Export", command=_confirm,
            bg=ACCENT, fg=BG_DARK, relief="flat", padx=16, pady=6, font=(UI_FONT, 9, "bold"),
        ).pack(side="right")

        dlg.update_idletasks()
        dlg.wait_window()
        return result_holder.get("options")

    def _export_blender(self, destination=None):
        """Export the current Stage or Replay shot directly to an editable Blender (.blend) scene."""
        from . import blender_export

        if self.busy:
            self._blender_status("Finish the current operation before exporting to Blender.")
            return
        try:
            project = self._snapshot()
            fps = max(1.0, float(self.video_fps.get() or 60))
        except (ValueError, RuntimeError) as exc:
            self._blender_status(str(exc))
            return

        game_path = (self.game_path.get() or "").strip() if hasattr(self, "game_path") else ""
        if not game_path:
            game_path = str(getattr(self.app_settings, "game_path", "") or "")
        if not game_path:
            self._blender_status("Set your Deadlock game folder in Settings before exporting to Blender.")
            return

        status_fn = getattr(getattr(self, "controller", None), "status", None)
        ctrl_status = status_fn() if callable(status_fn) else None
        is_stage = stage_status_active(ctrl_status) or bool(getattr(project, "objects", None))
        is_live_replay = bool(ctrl_status and ctrl_status.get("live") and not stage_status_active(ctrl_status))

        if destination is None:
            opts = self._ask_blender_export_options()
            if opts is None:
                return
            default_stem = safe_stem(project.name or "shot")
            destination = _run_file_dialog(
                self, filedialog.asksaveasfilename, parent=self.root,
                title="Export Shot to Blender (.blend)",
                defaultextension=".blend", initialfile=f"{default_stem}.blend",
                filetypes=(("Blender scene", "*.blend"),))
            if not destination:
                return
        else:
            opts = blender_export.BlenderExportOptions(fps=fps)

        token = self._blender_cancel = threading.Event()
        self._blender_status("Preparing Blender (.blend) export\u2026")

        def _progress(msg):
            try:
                self.root.after(0, lambda m=msg: self._blender_status(m))
            except Exception:
                pass

        def _work():
            if is_live_replay and not is_stage:
                return blender_export.export_replay_to_blender(
                    self.controller, project, destination,
                    game_path=game_path, options=opts,
                    cancel_event=token, progress=_progress,
                )
            return blender_export.export_project_to_blender(
                project, destination,
                game_path=game_path, options=opts,
                cancel_event=token, progress=_progress,
            )

        def complete(result):
            self._blender_cancel = None
            self._blender_status(
                f"Saved {result.output_blend.name} ({result.render_engine}, "
                f"{result.map_ring1_objects} map + {result.map_ring2_shadow_shell_objects} shell, "
                f"{result.heroes} heroes, {result.seconds:.1f}s)."
            )
            self._log("Blender scene saved to " + str(result.output_blend))

        self._submit("Exporting Blender scene", _work, complete)

    def _export_camera(self, video, status=None):
        """Freeze UI intent, then validate and write optional exports on the worker."""
        from . import camera_export
        jobs = []
        for attribute, export, suffix, label, extra in (
                ("_ae_camera_take", "export_jsx", "_camera.jsx", "After Effects camera", {"video": video.name}),
                ("_usd_camera_take", "export_usda", "_camera.usda", "USD camera", {})):
            pending = getattr(self, attribute, None)
            setattr(self, attribute, None)
            if pending is not None:
                jobs.append((pending, export, video.with_name(video.stem + suffix), label, extra))
        if not jobs:
            return
        recorded_status = dict(status or {})

        def export_recorded_camera():
            messages = []
            project, fps, speed, pov, *extra = jobs[0][0]
            shutter_plan = extra[0] if extra else None
            camera_data = video.with_name(video.name + ".camera-track.json")
            try:
                take = camera_export.load_take(project, fps,
                    camera_data=camera_data if camera_data.is_file() else None,
                    speed=speed, pov=pov, video_frames=recorded_status.get("frames_written"),
                    expected_status=recorded_status, require_recorded=True,
                    shutter_plan=shutter_plan)
            except (OSError, ValueError) as exc:
                return [f"{label} was not saved: {exc}" for _, _, _, label, _ in jobs]
            for pending, export, path, label, extra in jobs:
                try:
                    warnings = getattr(camera_export, export)(project, path, fps, take=take, **extra)
                except (OSError, ValueError) as exc:
                    messages.append(f"{label} was not saved: {exc}")
                    continue
                messages.append(f"{label} saved to {path}")
                messages.extend(f"{label}: {warning}" for warning in warnings)
            return messages

        def exported(messages):
            for message in messages:
                self._log(message)
            failures = [message for message in messages if "was not saved:" in message]
            if failures:
                self.status_text.set("Video saved; camera export failed. See the log for details.")

        self._submit("Exporting recorded camera", export_recorded_camera, exported)

    def _sync_game_audio_hint(self):
        """The audio row's info bubble says why Include game audio is off for
        a Stage take that writes Reference SFX (Replay keeps the plain note)."""
        info = getattr(self, "video_audio_info", None)
        if info is None:
            return
        text = export_page.AUDIO_INFO
        if stage_sfx_only(getattr(self, "_stage_export", False), self):
            text = f"{STAGE_GAME_AUDIO_HINT} {text}"
        if getattr(info, "text", None) != text:
            info.configure(text=text)

    def _stage_sfx_take(self, stage, speed, project):
        """What the reference SFX of a Stage take needs, frozen at record
        start (None when the option is off or the shot has no clips or FX)."""
        from . import stage_sfx
        ticked = getattr(self, "video_sfx_ref", None)
        timeline = getattr(self.project, "anim_timeline", None)
        if not stage or ticked is None or not ticked.get() or not stage_sfx.has_sources(timeline):
            return None
        objects = [{"uid": obj.uid, "model": getattr(obj, "model", "") or ""}
                   for obj in getattr(self.project, "objects", ())]
        game_path = getattr(self, "game_path", None)
        game = game_path.get() if game_path is not None else None
        ffmpeg_var = getattr(self, "ffmpeg_path", None)
        ffmpeg = ffmpeg_var.get().strip() if ffmpeg_var is not None else ""
        return {"timeline": copy.deepcopy(timeline), "objects": objects, "speed": float(speed),
                "duration_s": float(getattr(project, "duration", 0.0) or 0.0), "game": game,
                "ffmpeg": ffmpeg or "auto",
                # A speed curve retimes the cues; the take's map rebuilds from these.
                "speed_keys": [{"time_s": k.time_s, "speed": k.speed, "ease": k.ease}
                               for k in getattr(project, "speed_keys", None) or ()]}

    def _export_stage_sfx(self, video):
        """Write the reference SFX of the finished Stage take on a tracked worker.
        Never fails the export: every problem is a log line."""
        take, self._sfx_ref_take = getattr(self, "_sfx_ref_take", None), None
        if take is None or video is None:
            return
        video = Path(video)
        cancel = getattr(self, "_sfx_ref_cancel", None)
        if cancel is None:
            cancel = threading.Event()
            self._sfx_ref_cancel = cancel
        if cancel.is_set():
            return
        threads = getattr(self, "_sfx_ref_threads", None)
        if threads is None:
            threads = []
            self._sfx_ref_threads = threads
        threads[:] = [t for t in threads if t.is_alive()]

        def export_reference():
            # Its own thread: the recorded-camera export may hold the worker,
            # and a reference track must never block or fail the take.
            from . import stage_sfx, vpk_models
            try:
                try:
                    vpk = vpk_models.resolve_vpk(take["game"]) if take["game"] else None
                except (OSError, ValueError):
                    vpk = None
                clip_paths = None
                clips = take["timeline"].get("clips") if isinstance(take["timeline"], dict) else ()
                if vpk is not None and any(isinstance(c, dict) and not c.get("path") for c in clips or ()):
                    try:
                        clip_paths = vpk_models.clip_paths(vpk)
                    except (OSError, ValueError):
                        clip_paths = None
                speed_map = None
                if take.get("speed_keys") and take["duration_s"] > 0:
                    from .path import SpeedKey
                    keys = [SpeedKey(k["time_s"], k["speed"], k["ease"])
                            for k in take["speed_keys"]]
                    speed_map = speed_curve.compile_map(keys, take["duration_s"], take["speed"])
                result = stage_sfx.export_reference(
                    take["timeline"], take["objects"], video, duration_s=take["duration_s"],
                    speed=take["speed"], vpk_path=vpk, ffmpeg=take.get("ffmpeg", "auto"),
                    clip_paths=clip_paths, cancel=cancel, speed_map=speed_map)
                if cancel.is_set():
                    return
                self._enqueue_log(result.message())
                if result.cues is not None:
                    self._enqueue_log("Reference SFX cue sheet saved to " + str(result.cues))
                for problem in result.problems[:5]:
                    self._enqueue_log("Reference SFX: " + problem)
            except Exception as exc:  # a reference track never fails the export
                LOG.exception("Reference SFX failed")
                self._enqueue_log(f"Reference SFX was not written: {exc}")

        worker = threading.Thread(target=export_reference, name="dolly-stage-sfx", daemon=True)
        threads.append(worker)
        worker.start()

    def _remember_export_folder(self, _event=None):
        """Persist explicit destination edits, never generated per-layer paths."""
        settings = getattr(self, "app_settings", None)
        if settings is None:
            return
        try:
            raw = self.video_path.get().strip()
            if not raw:
                return
            folder = Path(raw).expanduser().absolute().parent
            # An incomplete edit or an unplugged drive must not erase the last choice.
            if not folder.is_dir() or str(folder) == settings.export_folder:
                return
            self._commit_settings(export_folder=str(folder))
        except (OSError, ValueError) as exc:
            self._error("Save export folder", exc)

    def _browse_ffmpeg(self):
        if self.busy or self.video_export.status().get("state") in ACTIVE_STATES:
            return
        current = Path(self.ffmpeg_path.get()) if self.ffmpeg_path.get() else None
        path = _run_file_dialog(
            self, filedialog.askopenfilename,
            parent=self.root, title="Select ffmpeg.exe",
            initialdir=str(current.parent) if current and current.parent.is_dir() else None,
            filetypes=(("FFmpeg", "ffmpeg.exe"), ("Executable", "*.exe"), ("All files", "*.*")))
        if path:
            self.ffmpeg_path.set(path)
            self._save_ffmpeg_preference()

    def _browse_players_scratch(self):
        folder = _run_file_dialog(self, filedialog.askdirectory, parent=self.root, title="Players scratch folder")
        if folder:
            self.players_scratch.set(folder)

    def _save_ffmpeg_preference(self):
        saved = False

        def save():
            nonlocal saved
            selected = self.ffmpeg_path.get().strip()
            bundled = bundled_ffmpeg_path()
            if selected and not Path(selected).is_file():
                raise ValueError("Choose an existing FFmpeg executable.")
            custom = "" if bundled and selected and Path(selected).resolve() == bundled.resolve() else selected
            self._commit_settings(ffmpeg_path=custom)
            self._prewarm_auto_encoder()
            saved = True

        self._guard("Save FFmpeg preference", save)
        return saved

    def _prewarm_auto_encoder(self):
        """Start Auto's test encode now so Record never waits for it on Tk."""
        if CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY) != "auto":
            return
        ffmpeg = resolve_ffmpeg(self.ffmpeg_path.get().strip() or None)
        if ffmpeg is not None:
            encoder_select.prewarm(ffmpeg)

    def _use_bundled_ffmpeg(self):
        if self.busy or self.video_export.status().get("state") in ACTIVE_STATES:
            return
        bundled = bundled_ffmpeg_path()
        if bundled:
            self.ffmpeg_path.set(str(bundled))
            if self._save_ffmpeg_preference():
                self.status_text.set("Using bundled FFmpeg.")
            return
        if getattr(sys, "frozen", False):
            message = ("Bundled FFmpeg is missing from this Dolly folder (antivirus or an "
                       "incomplete extract may have removed it). Re-extract Dolly or click "
                       "\"Browse FFmpeg...\" to choose an ffmpeg.exe.")
            status = "Bundled FFmpeg is missing. Re-extract Dolly or use Browse FFmpeg..."
        else:
            message = ("Bundled FFmpeg is not present in this checkout. Click \"Browse FFmpeg...\" "
                       "to pick an ffmpeg.exe, or run tools/fetch_ffmpeg.py --destination "
                       "third_party/ffmpeg to stage the pinned build.")
            status = "Bundled FFmpeg is not present. Use Browse FFmpeg... or run tools/fetch_ffmpeg.py."
        self.status_text.set(status)
        try:
            visible = bool(self.root.winfo_viewable())
        except Exception:
            visible = False
        if visible:
            self._background_dialog(messagebox.showinfo, "Bundled FFmpeg", message, retry=False)

    def _check_updates(self):
        if hasattr(self, "update_manager"):
            self.update_manager.check()

    def _save_update_preference(self):
        def save():
            self._commit_settings(auto_updates=self.auto_updates.get())
        self._guard("Save update preference", save)

    def start_discord_presence(self):
        # Real desktop entry only. Bundle self-tests and constructed test UIs
        # must never publish activity to a maintainer's Discord account.
        if self._discord_presence is None and not self.closed:
            try:
                from .discord_presence import RichPresence
                self._discord_presence = RichPresence()
                self._refresh_discord_presence()
                self._discord_presence.start()
            except Exception:
                LOG.debug("Discord presence startup unavailable", exc_info=True)

    def _commit_settings(self, **owned):
        """Save only the owned fields over the latest preferences.

        Settings workers call this too. Rebuilding from the current settings
        under the lock keeps a Discord or DLSS toggle made while they ran.
        """
        with _SETTINGS_COMMIT:
            settings = replace(self.app_settings, **owned)
            save_settings(settings)
            self.app_settings = settings
        return settings

    def _save_replay_sort(self):
        from dolly.replays import replay_sort_id
        from dolly.settings import save_replay_sort
        sort_id = replay_sort_id(self.replay_sort.get())
        if sort_id is None or sort_id == self._saved_replay_sort:
            return
        try:
            save_replay_sort(sort_id)
            self._saved_replay_sort = sort_id
        except Exception as exc:
            # Sorting still works for this session; only remembering it failed.
            LOG.warning("Could not save the replay sort: %s", exc)

    def _session_mode_changed(self):
        """Remember Replay | Stage and the map; the header names what START opens."""
        from dolly.settings import normalize_session_mode, normalize_stage_map, save_session_mode
        chosen = (normalize_session_mode(self.session_mode.get()), normalize_stage_map(self.stage_map.get()))
        self._show_session_header()
        if chosen == self._saved_session_mode:
            return
        try:
            save_session_mode(*chosen)
            self._saved_session_mode = chosen
        except Exception as exc:
            # The mode still applies for this session; only remembering it failed.
            LOG.warning("Could not save the session mode: %s", exc)

    def _show_session_header(self):
        stage = getattr(self, "stage", None)
        if stage is None or not hasattr(stage, "register_page"):
            return
        is_stage = self.session_mode.get() == "stage"
        title = replay_page.STAGE_TITLE if is_stage else replay_page.TITLE
        subtitle = replay_page.STAGE_SUBTITLE if is_stage else replay_page.SUBTITLE
        stage.register_page(str(self.setup_tab), title=title, subtitle=subtitle,
                            primary=self.play_replay_button)

    def _save_discord_preference(self):
        # Sharing controls remain available during playback and exports.
        try:
            self._commit_settings(discord_presence=self.discord_presence.get())
        except Exception as exc:
            self.discord_presence.set(self.app_settings.discord_presence)
            self._error("Save Discord preference", exc)
            return
        self._refresh_discord_presence()

    def _refresh_discord_presence(self, status=None):
        service = getattr(self, "_discord_presence", None)
        if service is None:
            return
        try:
            if status is not None:
                self._discord_controller_status = status
            else:
                status = getattr(self, "_discord_controller_status", {})
            from .discord_presence import activity_for
            service.update(activity_for(status, {"state": getattr(self, "_last_video_state", "idle")},
                cameras=len(self.project.keyframes),
                processing_players=bool(getattr(self, "_player_encode_cancel", None))),
                enabled=self.app_settings.discord_presence)
            _set_var(self.discord_status, service.status)
        except Exception:
            LOG.debug("Discord activity update unavailable", exc_info=True)

    def _save_dlss_preference(self):
        try:
            self._commit_settings(nvidia_dlss=self.nvidia_dlss.get())
        except Exception as exc:
            self.nvidia_dlss.set(self.app_settings.nvidia_dlss)
            self._error("Save NVIDIA DLSS preference", exc)
            return
        self.status_text.set("NVIDIA DLSS support preference saved for the next launch.")

    def _save_ui_scale_preference(self):
        choice_var = getattr(self, "ui_scale_choice", None)
        if choice_var is None:
            return
        label = str(choice_var.get() or "")
        scale_id = UI_SCALE_LABEL_TO_ID.get(label, "auto")
        try:
            self._commit_settings(ui_scale=scale_id)
        except Exception as exc:
            choice_var.set(UI_SCALE_ID_TO_LABEL.get(getattr(self.app_settings, "ui_scale", "auto"), "Auto (Windows DPI)"))
            self._error("Save interface scale", exc)
            return
        status_var = getattr(self, "ui_scale_status", None)
        if status_var is not None:
            status_var.set(f"Saved ({label}). Click Restart Dolly to apply the new interface scale.")
        self.status_text.set(f"Interface scale set to {label}. Restart Dolly to apply.")

    def _restart_for_ui_scale(self):
        if self.busy:
            self.status_text.set("Wait for the current operation to finish before restarting Dolly.")
            return
        if self.dirty and not messagebox.askyesno(
            "Restart Dolly?",
            "You have unsaved shot changes. Restart Dolly now to apply the new interface scale?",
            parent=self.root,
        ):
            return
        import subprocess
        try:
            if getattr(sys, "frozen", False):
                cmd = [sys.executable]
            else:
                cmd = [sys.executable, "-m", "dolly"]
            if self.file_path is not None and self.file_path.exists():
                cmd.append(str(self.file_path))
            subprocess.Popen(cmd, cwd=str(Path.cwd()))
        except Exception as exc:
            self._error("Restart Dolly", exc)
            return
        self._on_close()

    def _save_mod_preference(self):
        def save():
            self._commit_settings(allow_mod_overrides=self.allow_mod_overrides.get())
            self.status_text.set(
                "Mixed mod packs will load on the next launch. UI, shader and "
                "post-processing overrides may appear in captures.")
        self._guard("Save mod loading preference", save)

    def _save_skip_game_mods(self):
        enabled = bool(self.skip_game_mods.get())
        try:
            self._commit_settings(skip_game_mods=enabled)
        except Exception as exc:
            self.skip_game_mods.set(self.app_settings.skip_game_mods)
            self._error("Save vanilla assets preference", exc)
            return
        self._vpk_catalog = None
        self._vpk_catalog_state = None
        if getattr(self, "scene_view", None) is not None and self.scene_mode.get() == "objects":
            self._refresh_scene_catalog()
        self.status_text.set("The next launch will use stock assets only (installed mods skipped)." if enabled
                             else "The next launch will load installed mods as usual.")

    def _refresh_seasonal_map_status(self):
        view = getattr(self, "library_view", None)
        if view is None or not hasattr(view, "refresh_seasonal_map"):
            return
        from . import seasonal_map
        game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
        view.refresh_seasonal_map(cache_ready=seasonal_map.cache_status(game_path=game or None)["ready"])

    def _save_classic_map_no_snow(self):
        enabled = bool(self.classic_map_no_snow.get())
        try:
            self._commit_settings(classic_map_no_snow=enabled)
        except Exception as exc:
            self.classic_map_no_snow.set(self.app_settings.classic_map_no_snow)
            self._error("Save classic map preference", exc)
            return
        self._refresh_seasonal_map_status()
        if enabled:
            from . import seasonal_map
            game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
            ready = seasonal_map.cache_status(game_path=game or None)["ready"]
            self.status_text.set(
                "Saved pre-winter maps (Midtown & Hideout) and snow-off will apply on the next launch."
                if ready else
                "Seasonal snow will be turned off with the dusk skybox on the next launch. "
                "Click Full map to download the pre-winter maps once (~1.5 GB) and save them locally."
            )
            if not ready:
                self._open_seasonal_map_dialog()
        else:
            self.status_text.set("The next launch will use Deadlock's current seasonal map as usual.")

    def _open_seasonal_map_dialog(self):
        from .ui.seasonal_map_dialog import open_seasonal_map_dialog
        game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
        ready = open_seasonal_map_dialog(
            self.root, game_path=game or None, on_changed=self._refresh_seasonal_map_status)
        self._refresh_seasonal_map_status()
        if ready:
            self.status_text.set("Pre-winter Midtown & Hideout maps saved locally and ready for every launch.")

    def _fetch_match_replay_inline(self, raw_match_id=None):
        """Fetch a replay by Match ID directly from the inline Replay Home bar."""
        import threading
        from . import replay_fetch, ui_theme
        page = getattr(self, "library_page", None)
        if page is None:
            return self._open_match_fetch_dialog()
        cancel_event = getattr(self, "_match_fetch_cancel", None)
        if getattr(self, "_match_fetch_busy", False):
            if cancel_event is not None:
                cancel_event.set()
            return
        raw = (raw_match_id if raw_match_id is not None else page.match_id_var.get()).strip()
        tokens = ui_theme.TOKENS

        def set_status(text, *, warn=False):
            if not text:
                page.match_fetch_status_var.set("")
                page.match_fetch_status_label.pack_forget()
                return
            page.match_fetch_status_label.configure(
                foreground=tokens["warn"] if warn else tokens["muted"])
            page.match_fetch_status_var.set(text)
            if not page.match_fetch_status_label.winfo_manager():
                page.match_fetch_status_label.pack(fill="x", pady=(8, 0))

        try:
            match_id = replay_fetch.parse_match_id(raw)
        except replay_fetch.InvalidMatchIdError as exc:
            set_status(str(exc), warn=True)
            return

        self._match_fetch_busy = True
        cancel_event = threading.Event()
        self._match_fetch_cancel = cancel_event
        page.match_id_entry.configure(state="disabled")
        page.fetch_match_button.configure(text="Cancel", style="TButton")
        set_status(f"Resolving match {match_id}...")
        game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
        folder = self.replay_folder.get().strip() if hasattr(self, "replay_folder") else ""
        search_dirs = [folder] if folder else []

        def finish_ui():
            self._match_fetch_busy = False
            page.match_id_entry.configure(state="normal")
            page.fetch_match_button.configure(text="Fetch", style="Primary.TButton")

        def on_progress(downloaded, total):
            def update():
                if not self._match_fetch_busy:
                    return
                mb = downloaded / (1024 * 1024)
                if total and total > 0:
                    tot_mb = total / (1024 * 1024)
                    set_status(f"Downloading match {match_id}... {mb:.1f} / {tot_mb:.1f} MB")
                else:
                    set_status(f"Downloading match {match_id}... {mb:.1f} MB")
            self.root.after(0, update)

        def worker():
            try:
                result = replay_fetch.fetch_match_replay(
                    match_id,
                    search_dirs=search_dirs,
                    game_path=game or None,
                    destination_dir=folder or None,
                    cancel_check=cancel_event.is_set,
                    progress_callback=on_progress,
                )
            except replay_fetch.ReplayFetchCancelledError:
                self.root.after(0, lambda: (finish_ui(), set_status("")))
                return
            except Exception as exc:  # noqa: BLE001
                msg = str(exc)
                self.root.after(0, lambda: (finish_ui(), set_status(msg, warn=True)))
                return

            def on_done():
                finish_ui()
                self.demo_path.set(str(result.path))
                if not folder:
                    self.replay_folder.set(str(result.path.parent))
                self._refresh_replays()
                summary = (
                    f"Found local replay for match {result.match_id}."
                    if result.from_cache
                    else f"Fetched {result.path.name}."
                )
                set_status(summary)
                self.status_text.set(f"{summary} Press START to begin.")
            self.root.after(0, on_done)

        threading.Thread(target=worker, daemon=True, name="dolly-match-fetch-inline").start()

    def _open_match_fetch_dialog(self):
        from .ui.match_fetch_dialog import open_match_fetch_dialog
        game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
        folder = self.replay_folder.get().strip() if hasattr(self, "replay_folder") else ""

        def on_fetched(result):
            self.demo_path.set(str(result.path))
            if not folder:
                self.replay_folder.set(str(result.path.parent))
            self._refresh_replays()
            if result.from_cache:
                self.status_text.set(f"Found local replay for match {result.match_id}. Press START to begin.")
            else:
                self.status_text.set(
                    f"Fetched replay for match {result.match_id} ({result.path.name}). Press START to begin."
                )

        open_match_fetch_dialog(
            self.root,
            game_path=game or None,
            replay_folder=folder or None,
            on_fetched=on_fetched,
        )

    def _open_fast_replay_panel(self):
        """Live replay controls: entity filters, loop region, stepping."""
        from .ui.fast_replay_panel import FastReplayActions, FastReplayPanel
        panel = getattr(self, "_fast_replay_panel", None)
        if panel is not None and panel.exists():
            panel.show()
            return
        controller = self.controller

        def step(ticks):
            project = self.project

            def complete(result):
                if self.project is project and project.keyframes:
                    self._set_time(max(0, (result["tick"] - project.start_tick) / project.tick_rate))
            self._submit("Stepping replay ticks", lambda: controller.step_replay_ticks(int(ticks)), complete)

        actions = FastReplayActions(
            set_filter=lambda mask: self._submit("Hiding replay entities",
                                                 lambda: controller.set_replay_filter(mask)),
            set_loop=lambda enabled, in_tick, out_tick: self._submit(
                "Setting the replay loop", lambda: controller.set_replay_loop(enabled, in_tick, out_tick)),
            step=step,
            play_pause=lambda: self._submit("Toggling replay playback", controller.toggle_replay),
            current_tick=lambda: (controller.fast_replay_status().get("tick")
                                  if controller.fast_replay_status().get("active")
                                  else controller.status().get("tick")),
            seek_tick=lambda tick: self._submit("Jumping to bookmark",
                                                lambda: controller.seek_replay_tick(int(tick))),
            add_marker=lambda tick, label: self._submit("Adding replay bookmark",
                                                        lambda: controller.add_demo_marker(int(tick), label)),
            remove_marker=lambda tick: self._submit("Removing replay bookmark",
                                                    lambda: controller.remove_demo_marker(int(tick))),
            save_notes=lambda text: self._submit("Saving replay notes",
                                                 lambda: controller.set_demo_notes(text)))
        self._fast_replay_panel = FastReplayPanel(self.root, actions, on_error=self._error)
        self._fast_replay_panel.refresh(controller.fast_replay_status())

    def _refresh_fast_replay_panel(self):
        panel = getattr(self, "_fast_replay_panel", None)
        if panel is None:
            return
        if not panel.exists():
            self._fast_replay_panel = None
            return
        try:
            panel.refresh(self.controller.fast_replay_status())
        except Exception:  # noqa: BLE001 - a status read never breaks the poll
            LOG.debug("Fast Replay Engine status unavailable", exc_info=True)

    def _fast_scrub(self, shot_time):
        """Dragging the shot timeline scrubs the streamed replay live."""
        controller = self.controller
        active = getattr(controller, "_fast_active", None)
        if getattr(self, "playing", False) or not callable(active) or not active():
            return
        project = self.project
        try:
            controller.scrub_replay_tick(int(round(project.start_tick + float(shot_time) * project.tick_rate)))
        except (RuntimeError, ValueError):
            LOG.debug("Fast Replay Engine scrub skipped", exc_info=True)

    def _depth_toggled(self):
        # A depth master is a paired, render-paced export: capture exactly one
        # frame per Present so color and depth cannot diverge. Fixed-step is
        # the default for it and can still be turned off for a real-time take.
        if self.video_depth.get():
            self.video_fixed_step.set(True)
        else:
            self.video_depth_exr.set(False)

    def _sync_sfx_ref_controls(self, *_args):
        """Immediately update Include game audio state and hint when Reference SFX toggles."""
        check = getattr(self, "video_game_audio_check", None)
        if check is not None and getattr(self, "_stage_export", False):
            try:
                if stage_sfx_only(True, self):
                    check.configure(state="disabled")
                elif not self.busy:
                    check.configure(state="normal")
            except tk.TclError:
                pass
        self._sync_game_audio_hint()

    def _sync_depth_controls(self, *_args):
        """Gate the EXR sequence control on the depth master in both UIs.

        A depth change can come from this window or from the in-game panel, so
        the gate follows the variable instead of one control's click. While the
        depth master is off the EXR control is greyed out (the in-game panel
        greys it the same way), and an EXR tick never survives without depth.
        """
        checkbox = getattr(self, "video_depth_exr_checkbox", None)
        if checkbox is not None:
            try:
                checkbox.configure(state="normal" if self.video_depth.get() else "disabled")
            except tk.TclError:
                pass
        if not self.video_depth.get() and self.video_depth_exr.get():
            self.video_depth_exr.set(False)

    def _layer_toggled(self):
        # Layer takes must align with the color take frame for frame, which
        # only the fixed-step engine pacing guarantees.
        if (self.video_layer_world.get() or self.video_layer_players.get()
                or self.video_layer_effects.get() or self.video_layer_sky.get()):
            self.video_fixed_step.set(True)
        if not self.video_layer_world.get():
            self.video_clean_world_plate.set(False)
        clean_cb = getattr(self, "video_clean_world_checkbox", None)
        if clean_cb is not None:
            try:
                clean_cb.configure(state="normal" if self.video_layer_world.get() else "disabled")
            except tk.TclError:
                pass

    def _ffmpeg_available(self):
        return resolve_ffmpeg(self.ffmpeg_path.get().strip() or None) is not None

    def _format_changed(self):
        """Keep the encoder and the output extension valid for the container."""
        container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
        codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
        available = self._ffmpeg_available()
        if resolve_container(codec_key, container, ffmpeg_available=available) != container:
            # Lossless is MKV-only; the built-in writer (and Auto without
            # FFmpeg) is MP4-only. Show what will actually be written.
            self.video_codec.set(CODEC_BY_KEY[DEFAULT_CODEC_KEY][0])
            container = resolve_container(DEFAULT_CODEC_KEY, container, ffmpeg_available=available)
        self.video_format.set(dict(CONTAINER_CHOICES)[container])
        self._sync_video_extension()

    def _codec_changed(self):
        """Show the container the chosen encoder actually needs."""
        codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
        container = resolve_container(codec_key,
                                      CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER),
                                      ffmpeg_available=self._ffmpeg_available())
        self.video_format.set(dict(CONTAINER_CHOICES)[container])
        self._sync_video_extension()
        self._prewarm_auto_encoder()

    def _sync_video_extension(self):
        if not self.video_path.get().strip():
            return
        codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
        container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
        wanted = video_suffix(codec_key, container, ffmpeg_available=self._ffmpeg_available())
        chosen = Path(self.video_path.get().strip())
        if chosen.suffix.lower() != wanted:
            self.video_path.set(str(chosen.with_suffix(wanted)))

    def _start_video_recording(self):
        if getattr(self, "_bone_picker_context", None):
            self.status_text.set("Finish or cancel Bone Picker before recording.")
            return
        if self.busy:
            self.status_text.set("Finish the current operation before starting a recording.")
            return
        self._playback_failure_recovery_pending = False
        try:
            controller = getattr(self, "controller", None)
            status_fn = getattr(controller, "status", None)
            stage = stage_status_active(status_fn() if callable(status_fn) else None)
            # A live stage records its camera path; Player POV reads a replay.
            pov = (not stage and hasattr(self, "video_source")
                   and self.video_source.get() == "Player POV")
            self._pov_project = None
            bone_project = None
            # "Use In/Out range" (B-12): the take records the replay loop region once.
            from .editor_publication import demo_range_plan
            range_plan = {} if stage else demo_range_plan(self)
            use_range = bool(range_plan.get("on"))
            if use_range and not range_plan.get("ok"):
                raise ValueError(range_plan.get("reason") or "The In/Out range cannot be exported.")
            self._take_range = range_plan if use_range else None
            if not stage and not pov and len(self.project.keyframes) == 1 and self.project.keyframes[0].source == "attach":
                from .bone_picker import timed_attachment
                bone_project = timed_attachment(
                    self.project, range_plan["seconds"] if use_range else self.video_pov_duration.get())
                if use_range:
                    # The bone take starts with the replay sought to In.
                    bone_project.start_tick = int(range_plan["start_tick"])
            if pov:
                duration = (float(range_plan["seconds"]) if use_range
                            else float(self.video_pov_duration.get()))
                if not math.isfinite(duration) or not .1 <= duration <= 120:
                    raise ValueError("Choose a POV duration between 0.1 and 120 replay seconds.")
                state = self.controller.status()
                tick = state.get("tick")
                if tick is None or not (state.get("game_ui_visible")
                                        or state.get("game_follow_active")):
                    raise ValueError("Choose Player POV, then select a hero with Follow, "
                                     "or press F9 to select a hero.")
                if use_range:
                    tick = int(range_plan["start_tick"])
                self._pov_project = Project(name="Player POV", start_tick=int(tick),
                    confetti_enabled=self.project.confetti_enabled,
                    confetti_spawn_height=self.project.confetti_spawn_height,
                    confetti_despawn_on_ground=self.project.confetti_despawn_on_ground,
                    particles_preset=self.project.particles_preset,
                    particles_intensity=self.project.particles_intensity,
                    weather=self.project.weather,
                    tick_rate=self.project.tick_rate,
                    keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0), Keyframe(duration, 0, 0, 0, 0, 0, 0)])
            codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
            container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
            resolved = resolve_container(codec_key, container,
                                         ffmpeg_available=self._ffmpeg_available())
            if resolved != container:
                # The lossless codec is MKV-only and the built-in writer is
                # MP4-only; show the container actually used.
                container = resolved
                self.video_format.set(dict(CONTAINER_CHOICES)[resolved])
            # Correct a hand-typed extension instead of failing after the user
            # prepared a shot.
            if self.video_path.get().strip():
                wanted = "." + container
                chosen = Path(self.video_path.get().strip())
                if chosen.suffix.lower() != wanted:
                    chosen = chosen.with_suffix(wanted)
                    self.video_path.set(str(chosen))
                    LOG.info("Output file extension set to %s for the selected format.", wanted)
            layers = tuple(name for name, var in (("world", self.video_layer_world),
                                                  ("players", self.video_layer_players),
                                                  ("effects", self.video_layer_effects),
                                                  ("sky", self.video_layer_sky))
                           if var.get())
            shutter_samples, shutter_angle, shutter_min_speed = export_shutter(
                self, int(self.video_fps.get()), float(self.video_export_speed.get()), pov=pov)
            chosen_output = Path(self.video_path.get().strip())
            # When an allowlisted output template introduced subfolders inside the
            # user's existing export folder, create them safely before validation.
            template_root = self._output_template_root().resolve()
            if not chosen_output.parent.exists():
                try:
                    chosen_output.parent.resolve().relative_to(template_root)
                except ValueError:
                    pass
                else:
                    if template_root.is_dir() and file_ops._plain_path(template_root):
                        chosen_output.parent.mkdir(parents=True, exist_ok=True)
            write_sidecar = bool(getattr(self, "video_timing_sidecar", None) and self.video_timing_sidecar.get())
            save_proj = bool(getattr(self, "video_save_project", None) and self.video_save_project.get())
            options = VideoOptions(chosen_output, int(self.video_fps.get()),
                                   BITRATE_PRESETS[self.video_bitrate.get()], codec=codec_key,
                                   ffmpeg_path=self.ffmpeg_path.get().strip() or None,
                                   fixed_step=bool(self.video_fixed_step.get()),
                                   speed=float(self.video_export_speed.get()),
                                   depth=bool(self.video_depth.get()),
                                   depth_exr=bool(self.video_depth_exr.get()),
                                   layers=layers, shot_only=pov or bone_project is not None,
                                   players_scratch=(getattr(self, "players_scratch", None).get().strip() or None) if getattr(self, "players_scratch", None) is not None else None,
                                   camera_track=any(getattr(self, name, None) is not None and getattr(self, name).get()
                                                    for name in ("video_ae_camera", "video_usd_camera")),
                                   bundle_audio=bool(
                                       (self.video_game_audio.get()
                                        and not stage_sfx_only(stage, self))
                                       or self.video_reconstructed_audio.get()),
                                   container=container,
                                   clean_world_plate=bool(self.video_clean_world_plate.get()
                                                          and self.video_layer_world.get()),
                                   shutter_samples=shutter_samples, shutter_angle=shutter_angle,
                                   shutter_min_speed=shutter_min_speed,
                                   write_timing_sidecar=write_sidecar,
                                   save_project_copy=save_proj).validated()
            self._take_sidecar_policy = (
                write_sidecar,
                save_proj,
                copy.deepcopy(self.project) if save_proj else None,
            )
            if "players" in options.layers:
                self._player_layer_frames(options, project=bone_project)
            from .player_encode import resource_policy
            choice = getattr(self, 'player_processing', None)
            self._player_resource_mode = choice.get() if choice is not None else 'Background'
            resource_policy(self._player_resource_mode)
        except (ValueError, KeyError, OSError, RuntimeError) as exc:
            self._error("Record video", exc)
            return
        # A Stage take with Reference SFX writes that one working WAV: the
        # live stage's game-audio capture would only add a silent second file.
        game_audio = bool(self.video_game_audio.get()) and not stage_sfx_only(stage, self)
        reconstructed = self.video_reconstructed_audio.get()
        # Asked before this take's state is set up: a declined download must
        # not leave a queued layer run that never starts.
        if reconstructed and find_viewer() is None:
            if not ask_reconstructed_helper(self.root, size_mb=HELP_SIZE_MB):
                self.status_text.set(
                    "Reconstructed audio helper download cancelled; the video was not started.")
                return
        self._remember_export_folder()
        # The generated endpoint belongs to this take, not the authored shot.
        # Keep the single attached view editable for another chosen duration.
        self._bone_take_project = copy.deepcopy(bone_project)
        project = self._pov_project or bone_project or (
            self.project.playable_copy() if self.project.is_playable_shot() else None)
        frozen = False if pov else self.frozen.get()
        if frozen and project is not None:
            self._warn_frozen_tracks()
        # Export speed applies to fixed-step takes, and on a live stage also to
        # a real-time take (its shot plays at that speed); a real-time replay
        # take records at 1x.
        speed = stage_take_speed(options.fixed_step, options.speed, stage)
        self._take_play_speed = speed
        self._take_stage_speed = speed if stage and not options.fixed_step else None
        tracker = getattr(self, "_take_progress", None)
        take_range = getattr(self, "_take_range", None)
        path_range = bool(take_range and take_range.get("source") == "path")
        take_seconds = (take_range["seconds"] if path_range
                        and project is not None else project.duration if project is not None else None)
        take_out = None
        if project is not None and not pov and getattr(project, "speed_keys", None):
            # A speed curve: the take's output length through the curve.
            window = ((take_range["t0"], take_range["t1"]) if path_range
                      else (0.0, project.duration))
            take_out = speed_curve.window_seconds(
                project, *window, options.speed if options.fixed_step or stage else 1.0)
        # A frozen replay take records sharp (VideoExport skips motion blur there).
        shutter_plan = options.shutter_plan if not frozen else shutter_module.OFF
        if tracker is not None:
            tracker.begin(
                capture_estimate.take_frames(take_seconds, options.fps, options.speed,
                                             options.fixed_step or stage, out_duration=take_out)
                if project is not None else None,
                depth=getattr(options, "depth", False), depth_exr=getattr(options, "depth_exr", False),
                fixed_step=options.fixed_step, sub_steps=shutter_plan.sub_steps)
        camera_project = project or Project.from_dict(self.project.to_dict())
        camera_take = (camera_project, options.fps, speed, pov, shutter_plan)
        for attribute, variable in (("_ae_camera_take", "video_ae_camera"),
                                    ("_usd_camera_take", "video_usd_camera")):
            ticked = getattr(self, variable, None)
            setattr(self, attribute, camera_take if ticked is not None and ticked.get() else None)
        self._sfx_ref_take = self._stage_sfx_take(stage, speed, camera_project)
        self._pending_auto_play = project is not None
        # Every take that plays an authored project ends with that shot: the path
        # clamps at its last camera, so nothing further can be captured for it.
        # Finishing here writes the manifest and sidecars instead of leaving the
        # recorder open. A plain colour take used to stay open until someone
        # pressed Finish recording, and because a finished shot stops producing
        # frames, the status line froze and looked complete while the video was
        # still unfinalized -- closing either app then left an unusable file.
        # Free-camera recordings author no project and stay manual.
        self._auto_finish_layered = project is not None
        self._base_capture = options if options.layers else None
        # Players need a real alpha channel: their layer is recorded by the
        # native ownership capture (players plus their equipment, no NPCs).
        # Every other layer records a black and white pass and combines them.
        queue = []
        for name in options.layers:
            if name == "players":
                queue.append((name, "capture"))
                continue
            queue.append((name, "black"))
            if name == "effects":
                queue.append((name, "white"))
        self._layer_queue = queue
        self._active_layer_take = None
        self._publish_post_fx_hold()
        # Layered runs are always fixed-step, so the offer never restarts half a run.
        self._lost_frames_offer = None if options.fixed_step else "ready"
        self._take_playing_seen = False
        self._take_audit_seen = set()
        self._take_audit_reported = False
        controller = getattr(self, "controller", None)
        game_pid = getattr(controller, "game_pid", None)
        if callable(game_pid):
            # Bring the game into view for recording. Capture also works if Windows
            # refuses this request or desktop controls take focus during setup.
            focus_window(game_pid())
        game_executable = self.game_path.get() if game_audio or reconstructed else None
        take_start_time = (float(take_range["t0"])
                           if take_range and take_range.get("source") == "path" else 0.0)
        start_engine_seconds = (float(project.start_tick) / float(project.tick_rate) + take_start_time
                                if project is not None else None)
        def start():
            if options.fixed_step and reconstructed and start_engine_seconds is None:
                raise RuntimeError("Fixed-step reconstructed audio needs a camera path or POV shot.")
            audio = None
            if game_audio or reconstructed:
                bridge = self.controller._native_bridge()
                if bridge is None:
                    raise RuntimeError("The native media bridge is not connected")
                color = options.path.with_suffix("") / options.path.name
                audio = ClipAudioCapture(color, game_audio=game_audio, reconstructed=reconstructed,
                                         bridge=bridge, game=validate_game(game_executable).executable,
                                         game_pid=self.controller.game_pid(),
                                         controller=self.controller,
                                         movie_fps=options.fps * shutter_plan.sub_steps,
                                         fixed_step=options.fixed_step,
                                         speed=options.speed if options.fixed_step else 1.0,
                                         start_engine_seconds=start_engine_seconds)
                audio.start()
            try:
                status = self.video_export.start(
                    options, project=project, frozen=frozen, pov=pov,
                    start_time=take_start_time,
                    duration_seconds=take_seconds if path_range else None,
                    before_record=audio.start_movie if audio is not None else None)
            except BaseException:
                if audio:
                    if self.video_export.status().get("state") in ACTIVE_STATES:
                        self.clip_audio = audio
                    else:
                        audio.cancel()
                raise
            self.clip_audio = audio
            return status
        self._submit("Preparing replay and recording", start, self._video_operation_done)

    def _stop_video_recording(self, cancel=False, then=None):
        encoding_cancel = getattr(self, '_player_encode_cancel', None)
        if cancel and encoding_cancel is not None:
            encoding_cancel.set()
            self.status_text.set("Cancelling Players processing; raw capture will be kept.")
            return
        if self.busy:
            self.status_text.set("Finish the current operation before stopping the recording.")
            return
        self._auto_finish_layered = False
        def finish():
            status = self.video_export.stop(cancel=cancel)
            audio = self.clip_audio
            self.clip_audio = None
            if audio:
                try:
                    if cancel or status.get("state") != "completed":
                        audio.cancel()
                    else:
                        folder = audio.finish(status)
                        if folder:
                            status = {**status, "reconstructed_folder": str(folder)}
                        # Bundled game audio is muxed in; mix the shot's
                        # opted-in Anim audio track on top of it.
                        mux_bundled = getattr(self.video_export, "mux_bundled_anim_audio", None)
                        if callable(mux_bundled):
                            status = mux_bundled(status, getattr(audio, "video", None))
                except BaseException as exc:
                    try:
                        exited = self.controller.status().get("game_running") is False
                    except Exception:
                        exited = False
                    if exited and isinstance(exc, Exception):
                        # The game took its audio recording with it; there is
                        # nothing left to confirm or retry.
                        if cancel or status.get("state") != "completed":
                            LOG.warning("Audio capture ended with the game: %s", exc)
                            return status
                        raise
                    # Until the game confirms endmovie it keeps writing the
                    # movie WAV. Keep the owner so Finish or Discard retries.
                    movie = getattr(audio, "movie", None)
                    if (getattr(movie, "started", False) is True
                            and getattr(movie, "finished", True) is False):
                        self.clip_audio = audio
                        attempts = _note_movie_stop_failure(self, audio)
                        if attempts >= MOVIE_STOP_ATTEMPTS and isinstance(exc, Exception):
                            raise RuntimeError(MOVIE_STOP_HELD.format(attempts=attempts)) from exc
                    raise
            return status
        if self.controller.status().get("playing"):
            # An early Finish ends this take, including its queued passes.
            # Do not silently export longer layer takes than the color video.
            # The base capture stays, so the run still ends with its scene restore.
            self._layer_queue = []
        done = self._video_operation_done
        if then is not None:
            def done(status):
                self._video_operation_done(status)
                then(status)
        return self._submit("Discarding recording" if cancel else "Finishing video recording",
                            finish, done)

    def _next_take_directory(self):
        """The folder that receives new takes, never the inside of a take."""
        base = getattr(self, "_base_capture", None)
        if base is not None:
            # A layered run's side takes and alpha combines live inside the
            # base take folder. Suggest the next take beside that folder
            # instead of nesting every later take one level deeper.
            return base.path.parent
        output = self.video_export.output_path
        if output is None:
            return Path(self.video_path.get()).parent
        return self.video_export.output_directory or output.parent

    def _video_operation_done(self, status):
        state = status.get("state", "idle")
        if state == "completed" and getattr(self.video_export, "finish_pending", False) is True:
            if not self.busy:
                self._stop_video_recording()
            return
        self.video_status_text.set(format_video_status(status))
        self.status_text.set(self.video_status_text.get())
        if "layer" not in status:
            # A layer step's result is not the recorder's state; recording it
            # made the next poll treat the last finished take as a new one.
            self._last_video_state = state
        if state == "completed" and self.video_export.output_path:
            if status.get("reconstructed_folder"):
                self._log("Reconstructed audio saved to " + status["reconstructed_folder"])
            master = status.get("master")
            if master:
                self._log("Layer alpha (ProRes 4444) saved to " + str(master)
                          + " — open in After Effects, Resolve, Premiere, or VLC.")
            elif getattr(self, "_active_layer_take", None) is None:
                self._log("Video saved to " + str(self.video_export.output_path))
                self._export_camera(self.video_export.output_path, status)
                self._export_stage_sfx(self.video_export.output_path)
            directory = self._next_take_directory()
            if not directory.is_dir():
                directory = Path(self.video_path.get()).parent
            self.video_path.set(str(self._suggested_video_path(directory)))
        if state == "completed":
            audit = status.get("audit") if isinstance(status, dict) else None
            if isinstance(audit, dict):
                self._report_take_audit(audit.get("findings", ()))
            if self.layer_pipeline.completed(status):
                # The color take of a layered run just landed. Say so, because
                # the selected pass takes start immediately afterwards.
                self.status_text.set("Color take saved. Recording the selected passes…")
            elif not self.layer_pipeline.is_active():
                # Single-pass take finished: finalize or clean up the internal
                # timing sidecar and optional project copy. Layered runs defer
                # this until _finalize_layered_take runs after export_audit.
                self._finalize_pending_take_sidecar()
        elif state in ("failed", "cancelled"):
            self._take_sidecar_policy = None
            self._ae_camera_take = self._usd_camera_take = self._sfx_ref_take = None
            screenshot_ui.abandon(self)
            layered = self.layer_pipeline.failed()
            if layered:
                self._submit("Restoring scene layers", self._restore_scene_state,
                             lambda _: None)
        if self._pending_auto_play:
            # Starting only acknowledges the request; render resources and the
            # encoder may still be initializing. Play needs responsive views.
            if state == "recording":
                self._pending_auto_play = False
                # The take's shot is playing once its start returns. Do not
                # wait for a poll to see it: a short shot can end first.
                def started(_result=None):
                    self._take_playing_seen = True
                if getattr(self, "_pov_project", None) is not None:
                    project = self._pov_project
                    speed = getattr(self, "_take_play_speed", 1.0)
                    def start_pov():
                        try:
                            self.controller.play_pov(project, speed)
                        except Exception:
                            self.video_export.stop(cancel=True)
                            raise
                    self._submit("Starting POV segment", start_pov, started)
                elif getattr(self, "_bone_take_project", None) is not None:
                    self._play(project=self._bone_take_project, started=started)
                else:
                    stage_speed = getattr(self, "_take_stage_speed", None)
                    self._take_stage_speed = None
                    take_range = getattr(self, "_take_range", None)
                    window = ((take_range["t0"], take_range["t1"])
                              if take_range and take_range.get("source") == "path" else None)
                    self._play(started=started, speed=stage_speed, window=window)
            elif state in ("failed", "cancelled", "completed", "idle"):
                self._pending_auto_play = False
                self._take_stage_speed = None
        self._advance_layer_pipeline()
        if state in ("failed", "cancelled") or (state == "completed" and not (
                self._base_capture or self._layer_queue or self._active_layer_take or
                self._pending_capture or self._pending_combine)):
            self._bone_take_project = None
            self._take_stage_speed = None
            self._take_range = None

    def _restore_scene_state(self, *, strict=False):
        errors = []
        try:
            self.controller.end_matte_layer()
        except (RuntimeError, ValueError, OSError) as exc:
            if strict:
                errors.append("matte settings: " + str(exc))
        try:
            self.controller.reset_layer_modes()
        except (RuntimeError, ValueError, OSError) as exc:
            LOG.warning("Scene classes could not all be restored: %s", exc)
            if strict:
                errors.append("scene classes: " + str(exc))
        if errors:
            raise RuntimeError(" ".join(errors))

    def _clear_layer_pipeline(self):
        self.layer_pipeline.clear()
        self._bone_take_project = None
        screenshot_ui.abandon(self)
        self._publish_post_fx_hold()

    def _publish_post_fx_hold(self):
        """Republish the Post-FX block when a layered take starts or ends (its
        warp hold keeps the Color take aligned with the extra layers)."""
        from .editor_publication import publish_post_fx
        if getattr(self, "controller", None) is not None:
            publish_post_fx(self)

    def _recover_export_failure(self, *, cancel=False):
        stop_recording = (lambda: self.video_export.stop(cancel=True)) if cancel else self.video_export.stop
        restore_scene = (lambda: self._restore_scene_state(strict=True)) if cancel else self._restore_scene_state
        stop_camera = self.controller.stop
        if cancel:
            def guarded(action):
                def restore():
                    self.controller._require_demo(require_tick=False)
                    return action()
                return restore
            # Players Stop validates the pinned session/replay through native
            # readback before its file request. A netcon prerequisite here can
            # prevent the request that lets a busy renderer drain in the first
            # place. The recorder still requires console identity after the ack,
            # before releasing its reservation or restoring runtime settings.
            if getattr(self.video_export, "_capture_only", False) is not True:
                stop_recording = guarded(stop_recording)
            stop_camera, restore_scene = (guarded(action) for action in (stop_camera, restore_scene))
        errors = recover_export_failure(stop_recording, stop_camera, restore_scene)
        if cancel:
            pending = self.controller.pending_export_restoration()
            if pending:
                errors.append("Restoration remains pending: " + ", ".join(pending) + ".")
        return errors

    def _abort_failed_export(self, reason):
        """Worker recovery for a camera-thread failure after capture started."""
        errors = []
        audio = self.clip_audio
        if audio is not None:
            try:
                # Cancelling movie/source audio can write to the game too.
                self.controller._require_demo(require_tick=False)
                audio.cancel()
            except Exception as exc:
                LOG.exception("Could not cancel audio after playback failed")
                errors.append("audio: " + str(exc))
            else:
                self.clip_audio = None
        try:
            errors.extend(self._recover_export_failure(cancel=True))
        except Exception as exc:
            # Reporting recovery failures must preserve the triggering camera
            # error, including an unexpected failure to inspect its journals.
            LOG.exception("Could not complete failed-export recovery")
            errors.append("recovery: " + str(exc))
        pending = (" Recovery still needs attention: " + " ".join(errors)) if errors else ""
        raise RuntimeError("Export stopped because capture or camera playback failed: " + str(reason)
                           + " Completed takes and Players scratch data were kept. "
                             "Record a new take after correcting the reported problem." + pending)

    def _finalize_pending_take_sidecar(self, base=None):
        policy = getattr(self, "_take_sidecar_policy", None)
        if policy is None:
            return
        output_path = base.path if base is not None else self.video_export.output_path
        if output_path is None:
            return
        keep_timing, save_proj, proj_copy = policy
        self._take_sidecar_policy = None
        if base is not None:
            candidate = base.path.with_suffix("")
            take_folder = candidate if candidate.is_dir() else getattr(self.video_export, "_layer_folder", None)
        else:
            take_folder = getattr(self.video_export, "_layer_folder", None)
        res = finalize_take_sidecar(
            output_path,
            folder=take_folder,
            keep_timing_sidecar=keep_timing,
            project=proj_copy,
            save_project_copy=save_proj,
        )
        if res.get("project_copy"):
            self._log("Reloadable shot project saved to " + str(res["project_copy"]))
        if res.get("timing_sidecar"):
            self._log("NLE timing sidecar saved to " + str(res["timing_sidecar"]))

    def _finalize_layered_take(self, base):
        screenshot_ui.audit(self, base)
        DollyApp._finalize_pending_take_sidecar(self, base)

    def _advance_layer_pipeline(self):
        self.layer_pipeline.advance(
            busy=self.busy,
            recorder_active=lambda: self.video_export.status().get("state") in ACTIVE_STATES,
            submit=self._submit,
            not_enqueued=lambda: not self.operations.busy,
            finish_capture=self._finish_player_capture,
            combine=self._combine_layer,
            start_next=self._start_next_layer_take,
            complete=self._video_operation_done,
            audit=lambda base: DollyApp._finalize_layered_take(self, base),
            restore=lambda: screenshot_ui.restore(self),
            restored=lambda folder: screenshot_ui.restored(self, folder),
        )

    def _report_take_audit(self, findings, *, final=False):
        """Log new take-validation findings once, and one pass line per run.

        The validator is diagnostic only: findings never change an export's
        result and duplicate lines are suppressed between the color folder
        check and the final layered check.
        """
        findings = [str(item) for item in findings]
        seen = getattr(self, "_take_audit_seen", set())
        for finding in findings:
            if finding not in seen:
                self._log("Take audit: " + finding)
        self._take_audit_seen = set(findings)
        if final:
            if not findings and not getattr(self, "_take_audit_reported", False):
                self._log("Take audit: all recorded layers passed validation.")
            self._take_audit_reported = True

    def _audit_finished_layers(self, base):
        """Validate the finished layered take folder; never fatal."""
        try:
            from dolly.export_audit import audit_take
            report = audit_take(base.path.with_suffix(""), speed=self._audit_speed(base))
        except Exception:  # noqa: BLE001 - diagnostics must never fail an export
            LOG.exception("Take audit could not run")
            return
        self._report_take_audit(report.get("findings", ()), final=True)

    def _start_next_layer_take(self):
        """Worker step: hide the layer's classes and start its next pass."""
        layer, pass_name = self._layer_queue.pop(0)
        if pass_name == "capture":
            return self._start_player_capture(layer)
        base = self._base_capture
        folder = base.path.with_suffix("")
        # Every generated take keeps the color take's container. The lossless
        # codec requires .mkv, and a hard-coded .mp4 used to abort the layered
        # export with "The output filename must end in .mkv."
        suffix = base.path.suffix
        white = pass_name == "white"
        def configure_layer():
            # Preparation calls Stop/restore, so apply filtering afterwards.
            applied = self.controller.apply_layer_mode(layer)
            LOG.info("Layer take %s (%s pass) hidden classes: %s", layer, pass_name,
                     ", ".join(applied.get("hidden", ())))
            if layer in ("players", "effects"):
                self.controller.begin_matte_layer()
        if white:
            # The black pass created the layer folder; this pass writes the
            # white matte beside it and skips frames like every layer take.
            target = folder / layer / (layer + "_white" + suffix)
            options = self._pass_options(base, target, white_clear=True, shot_only=True,
                                         plate=layer + "_white" if layer == "effects" else layer)
        else:
            # The layer selection gives the take its own subfolder; the native
            # recorder captures the filtered color into it.
            target = folder / (layer + suffix)
            layer_plate = "effects_black" if layer == "effects" else ("world" if layer == "sky" else layer)
            clean_world = bool((layer == "world" and base.clean_world_plate) or layer == "sky")
            options = self._pass_options(base, target, layers=(layer,),
                                         plate=layer_plate, clean_world_plate=clean_world)
        return self._start_pass(layer, pass_name, options, configure_layer)

    def _motion_blur_limit_text(self):
        """The Motion blur row's muted line when the engine cap lowers the choice."""
        from . import shutter
        try:
            fps = int(self.video_fps.get())
            speed = float(self.video_export_speed.get())
            pov = getattr(self, "video_source", None) is not None and self.video_source.get() == "Player POV"
            requested = shutter.parse_samples(self.video_shutter_samples.get())
            angle = shutter.parse_angle(self.video_shutter_angle.get())
            slowest = shutter.min_speed(None if pov else getattr(self, "project", None), speed)
            return shutter.limit_text(fps, slowest, requested,
                                      shutter.limit_samples(fps, slowest, requested, angle))
        except (AttributeError, ValueError, TypeError, tk.TclError):
            return ""

    def _audit_speed(self, base):
        """The constant take speed the audit checks a motion-blur step rate
        against; None for other takes (a speed curve, POV or a frozen take)."""
        if not getattr(base, "shutter_plan", None) or not base.shutter_plan.active:
            return None
        project = getattr(self, "project", None)
        frozen = getattr(self, "frozen", None)
        if (getattr(project, "speed_keys", None) or getattr(self, "_pov_project", None) is not None
                or (frozen is not None and frozen.get())):
            return None
        return float(base.speed)

    @staticmethod
    def _pass_options(base, target, *, layers=(), white_clear=False, shot_only=False,
                      plate="color", clean_world_plate=False):
        """A layer run's extra pass, recorded like the color take ``base``."""
        return VideoOptions(target, fps=base.fps, bitrate=base.bitrate, codec=base.codec,
                            quality=base.quality, preset=base.preset, ffmpeg_path=base.ffmpeg_path,
                            fixed_step=True, speed=base.speed, layers=layers,
                            white_clear=white_clear, shot_only=shot_only,
                            full_resolution=base.full_resolution, container=base.container,
                            auto_codec=base.auto_codec, plate=plate,
                            clean_world_plate=clean_world_plate,
                            shutter_samples=base.shutter_samples, shutter_angle=base.shutter_angle,
                            shutter_min_speed=base.shutter_min_speed).validated()

    def _start_pass(self, layer, pass_name, options, before_record, **start_options):
        self._active_layer_take = (layer, pass_name)
        if getattr(self, "_take_progress", None) is not None:
            self._take_progress.layer_pass()
        self._pending_auto_play = True
        self._auto_finish_layered = True
        self._take_playing_seen = False
        pov_project = getattr(self, "_pov_project", None)
        bone_project = copy.deepcopy(getattr(self, "_bone_take_project", None))
        take_range = getattr(self, "_take_range", None)
        take_start_time = (float(take_range["t0"])
                           if (take_range and take_range.get("source") == "path"
                               and pov_project is None and bone_project is None) else 0.0)
        if take_start_time:
            start_options = {**start_options, "start_time": take_start_time}
        return self.video_export.start(options, project=pov_project or bone_project or self._snapshot(),
                                       before_record=before_record, pov=pov_project is not None,
                                       **start_options)

    @staticmethod
    def _players_engine_speed(base, project) -> float:
        """The export speed whose fixed-step clock the Players layer must
        sustain: a speed curve's slowest effective speed, else Export speed."""
        speed_map = (speed_curve.project_map(project, base.speed)
                     if project is not None and getattr(project, "speed_keys", None) else None)
        return speed_map.min_speed if speed_map is not None else base.speed

    def _player_layer_frames(self, base, *, project=None):
        """Preflight estimate; actual capture uses the completed color take's count."""
        project = project or getattr(self, "_pov_project", None) or self.project
        player_layer.validate_engine_rate(base.fps, self._players_engine_speed(base, project))
        if project is None or not project.is_playable_shot():
            raise RuntimeError("The players layer needs a camera path so its frames match the color take.")
        take_range = getattr(self, "_take_range", None)
        path_range = bool(take_range and take_range.get("source") == "path"
                          and getattr(self, "_pov_project", None) is None)
        if path_range:
            duration = float(take_range["seconds"])
        else:
            duration = project.shot_duration()
        if getattr(project, "speed_keys", None):
            window = (take_range["t0"], take_range["t1"]) if path_range else (0.0, duration)
            frames = int(math.ceil(
                speed_curve.window_seconds(project, *window, base.speed) * base.fps - 1e-6))
        else:
            frames = int(math.ceil(duration * base.fps / base.speed - 1e-6))
        if not player_layer.MIN_FRAMES <= frames <= player_layer.MAX_FRAMES:
            raise RuntimeError("The players layer supports %d..%d frames at %d FPS."
                               % (player_layer.MIN_FRAMES, player_layer.MAX_FRAMES, base.fps))
        return frames

    def _start_player_capture(self, layer):
        """Worker step: arm the native players-only capture, then record its take.

        Unlike the other layers this hides no scene classes: the native capture
        selects the exact draws owned by player pawns (and their equipment), so
        NPCs stay out while the world stays in for occlusion. Every class must
        be visible though: a previous layer take (for example the world layer)
        hides the skinned objects, and the capture would then seal no frames.
        """
        base = self._base_capture
        player_layer.validate_engine_rate(
            base.fps, self._players_engine_speed(base, getattr(self, "_pov_project", None)
                                                 or self.project))
        deployment = self.controller.deployment_directory()
        if deployment is None:
            raise RuntimeError("Launch the game through Dolly before recording the players layer.")
        self.controller.reset_layer_modes()
        LOG.info("Scene classes restored for the players layer capture.")
        layout = self.controller._request(
            "schema_detailed_class_layout " + player_layer.OWNER_LAYOUT_CLASS, timeout=5)
        owner_offset = player_layer.parse_owner_offset(str(layout))
        parent_offset = player_layer.parse_parent_offset(str(layout))
        entity_layout = self.controller._request(
            "schema_detailed_class_layout " + player_layer.ENTITY_LAYOUT_CLASS, timeout=5)
        back_offset = player_layer.parse_scene_node_offset(str(entity_layout))
        frames = player_layer.reference_frame_count(
            base.path.with_suffix("") / base.path.name, base.fps)
        dimensions = self.video_export.status()
        required_bytes = player_layer.check_capture_space(
            base.players_scratch or deployment, dimensions.get("width"), dimensions.get("height"), frames)
        LOG.info("Players capture raw storage estimate: %d bytes", required_bytes)
        def arm_capture():
            player_layer.begin_capture(deployment, owner_offset, frames, back_offset, fps=base.fps, speed=base.speed,
                                       scratch_root=base.players_scratch,
                                       output=base.path.with_suffix("") / layer / (layer + ".mov"),
                                       parent_offset=parent_offset)
            if base.players_scratch is not None:
                from .player_scratch import from_marker
                LOG.info("Players scratch capture created: %s", from_marker(deployment))
            player_layer.wait_until_armed(deployment)
        LOG.info("Players layer capture armed: %d frames, owner offset %d, back link %d, parent offset %s",
                 frames, owner_offset, back_offset, parent_offset)
        folder = base.path.with_suffix("")
        # Match the color take's container: lossless FFV1 takes (stills) need .mkv.
        target = folder / layer / (layer + base.path.suffix)
        target.parent.mkdir(parents=True, exist_ok=True)
        options = self._pass_options(base, target, shot_only=True, plate="players")
        return self._start_pass(layer, "capture", options, arm_capture, capture_only=True)

    def _finish_player_capture(self, layer):
        """Worker step: wait for the capture, then write the alpha layer master."""
        if getattr(self, "_still_run", None) is not None:
            return screenshot_ui.finish_player_capture(self, layer)
        base = self._base_capture
        if base is None:
            # A cancel, discard or competing stop tore the layered run down after
            # this step was queued. There is nothing left to finalize; raising
            # here would only stack a confusing error on top of the real cause.
            LOG.warning("Players layer finalize skipped: the layered run was already torn down")
            return {"state": "cancelled", "layer": layer, "reason": "run_torn_down"}
        deployment = self.controller.deployment_directory()
        if deployment is None:
            raise RuntimeError("The players layer capture directory is gone.")
        try:
            request_id = player_layer.capture_request_id(deployment)
        except (OSError, RuntimeError):
            request_id = None
        try:
            player_layer.request_stop(deployment)
        except OSError as exc:
            LOG.warning("Players layer stop request failed: %s", exc)
        layer_dir = base.path.with_suffix("") / layer
        status = player_layer.wait_for_capture(deployment, timeout=180.0, request_id=request_id)
        if not status.startswith("complete"):
            # Do not leave an empty Players folder behind when the capture
            # aborts before producing a frame. The color take and diagnostics
            # remain available for a retry.
            try:
                if layer_dir.is_dir() and not any(layer_dir.iterdir()):
                    layer_dir.rmdir()
            except OSError:
                pass
            raise RuntimeError("The players layer capture did not finish cleanly: "
                               + (status or "no status was reported"))
        ffmpeg = resolve_ffmpeg(base.ffmpeg_path) or bundled_ffmpeg_path()
        if ffmpeg is None:
            raise RuntimeError("The players layer needs ffmpeg for its alpha master.")
        from .player_encode import encode_in_worker
        from . import player_scratch
        data_dir = player_scratch.from_marker(deployment)
        if data_dir != Path(deployment):
            player_scratch.update(data_dir, 'captured')
            LOG.info("Players scratch capture: %s", data_dir)
        self._player_encode_cancel = threading.Event()
        self._player_encode_progress = 0
        try:
            master = encode_in_worker(Path(ffmpeg), data_dir / player_layer.BUNDLE_NAME,
                layer_dir / (layer + ".mov"), fps=base.fps,
                resource_mode=getattr(self, '_player_resource_mode', 'Background'),
                cancel=self._player_encode_cancel,
                progress=lambda count: setattr(self, '_player_encode_progress', count))
        except InterruptedError:
            if data_dir != Path(deployment):
                try:
                    player_scratch.update(data_dir, 'cancelled')
                except OSError:
                    LOG.warning("Could not update cancelled Players scratch status", exc_info=True)
            return {"state": "cancelled", "layer": layer, "reason": "processing_cancelled"}
        except Exception as exc:
            if data_dir != Path(deployment):
                try:
                    player_scratch.update(data_dir, 'encode_failed', error=exc)
                except OSError:
                    LOG.warning("Could not update failed Players scratch status", exc_info=True)
            raise
        finally:
            self._player_encode_cancel = None
        leftovers = player_layer.cleanup_capture(deployment, layer_dir)
        if leftovers:
            LOG.warning("Players MOV saved; could not remove intermediates: %s", ", ".join(leftovers))
        LOG.info("Players layer alpha master saved to %s", master)
        return {"state": "completed", "layer": layer, "master": str(master)}

    def _combine_layer(self, layer):
        """Build the RGBA layer master from its black and white passes.

        alpha = 1 - (white - black); the black pass is the premultiplied color.
        Works for opaque character pixels and additive particles alike.
        """
        base = self._base_capture
        try:
            self.controller.end_matte_layer()
        except (RuntimeError, ValueError, OSError):
            LOG.warning("Matte post-processing could not be restored")
        if base is None:
            # The layered run was torn down before this queued combine ran; the
            # matte state is restored above and there is nothing left to build.
            LOG.warning("Layer alpha combine skipped: the layered run was already torn down")
            return {"state": "cancelled", "layer": layer, "reason": "run_torn_down"}
        folder = base.path.with_suffix("")
        layer_dir = folder / layer
        suffix = base.path.suffix
        black = layer_dir / (layer + suffix)
        white = layer_dir / (layer + "_white" + suffix)
        master = layer_dir / (layer + ".mov")
        # Encode beside the master; a failed or killed combine must not leave
        # a truncated file under the deliverable's name.
        partial = layer_dir / (layer + ".partial.mov")
        if not black.is_file() or not white.is_file():
            raise RuntimeError("The " + layer + " matte passes are incomplete.")
        ffmpeg = resolve_ffmpeg(base.ffmpeg_path) or bundled_ffmpeg_path()
        if ffmpeg is None:
            raise RuntimeError("Layer alpha needs ffmpeg; the matte passes are kept.")
        args = [str(ffmpeg), "-hide_banner", "-loglevel", "error", "-y",
                "-i", str(black), "-i", str(white),
                "-filter_complex",
                "[0:v]scale=in_range=tv:out_range=pc,format=gbrp[b];"
                "[1:v]scale=in_range=tv:out_range=pc,format=gbrp[w];"
                "[w][b]blend=all_mode=difference[d];"
                "[d]format=gray,negate[a];"
                f"[b][a]alphamerge,{REC709_SCALE},format=yuva444p10le,{REC709_FRAME_TAGS}[out]",
                "-map", "[out]", "-an",
                "-c:v", "prores_ks", "-profile:v", "4444",
                "-pix_fmt", "yuva444p10le", *REC709_OUTPUT_ARGS, "-vendor", "apl0", str(partial)]
        from dolly.runtime import external_program_environment
        try:
            with external_program_environment() as environment:
                result = run_ffmpeg(args, timeout=scaled_timeout(
                    300.0, 0.5, _layer_frame_count(layer_dir, folder, black)),
                    env=environment, partial=partial)
            failure = None
            if result.returncode != 0 or not partial.is_file():
                failure = last_line(result)
            else:
                os.replace(partial, master)
        except subprocess.TimeoutExpired:
            failure = "FFmpeg timed out"
        except (OSError, subprocess.SubprocessError) as exc:
            failure = str(exc) or type(exc).__name__
        if failure is not None:
            remove_partial(partial)
            raise RuntimeError("The " + layer + " alpha combine failed: " + failure
                               + " (matte passes kept)")
        sidecar = layer_dir / "shot.json"
        if sidecar.is_file():
            try:
                meta = json.loads(sidecar.read_text(encoding="utf-8"))
                meta["video_file"] = layer + ".mov"
                sidecar.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
            except (OSError, ValueError):
                LOG.warning("Layer sidecar could not be updated for %s", layer)
        for path in (black, white, layer_dir / (layer + "_white" + suffix + ".shot.json"),
                     layer_dir / (layer + suffix + ".shot.json")):
            if os.environ.get("DOLLY_KEEP_MATTE") == "1":
                break
            if path == master:
                continue  # A MOV take's black pass had the master's name and was replaced by it.
            try:
                if path.is_file():
                    path.unlink()
            except OSError:
                LOG.warning("Intermediate matte file could not be removed: %s", path)
        LOG.info("Layer alpha master saved to %s", master)
        return {"state": "completed", "layer": layer, "master": str(master)}

    def _refresh_video(self, controller_status):
        self._stage_export = stage_status_active(controller_status)
        status = self.video_export.status()
        state = status.get("state", "idle")
        previous = getattr(self, "_last_video_state", "idle")
        playback_error = controller_status.get("playback_error")
        capture_error = (status.get("error") if state == "failed"
                         and getattr(self.video_export, "_capture_only", False) is True else None)
        generation = controller_status.get("recording_generation")
        recovery_pending = (getattr(self, "_playback_failure_recovery_pending", False)
                            if generation is None else
                            getattr(self, "_playback_failure_recovery_generation", None) == generation)
        if (((state in ACTIVE_STATES and playback_error and not controller_status.get("playing"))
             or capture_error)
                and not self.busy and not getattr(self, "_pending_auto_play", False)
                and not recovery_pending):
            # Camera and Players telemetry can fail outside the operation
            # worker. Request capture stop and restore the scene before
            # accepting another camera operation.
            # Clear queued passes now so the failure cannot advance the run.
            self._clear_layer_pipeline()
            self._playback_failure_recovery_pending = True
            previous_generation = getattr(self, "_playback_failure_recovery_generation", None)
            self._playback_failure_recovery_generation = generation
            submitted = self._submit("Restoring failed export",
                                     lambda reason=str(capture_error or playback_error): self._abort_failed_export(reason))
            if submitted is False:
                self._playback_failure_recovery_pending = False
                self._playback_failure_recovery_generation = previous_generation
            return
        if (getattr(self, "_pending_auto_play", False) and state == "recording"
                and not self.busy):
            self._video_operation_done(status)
        # After MOVIE_STOP_ATTEMPTS unconfirmed endmovie replies the poll stops
        # retrying; the final message was shown once and Finish stays enabled.
        movie_held = movie_stop_held(self)
        # Every failed automatic finish or restore ends in an error dialog, so
        # the tries are bounded. A changed connection (the user reconnected) is
        # a new chance.
        situation = (state, bool(controller_status.get("connected")),
                     bool(controller_status.get("game_running")))
        tries = getattr(self, "_take_restore_tries", None)
        tried = tries[1] if tries is not None and tries[0] == situation else 0
        if state != previous:
            if state == "completed":
                if self.busy:
                    return  # Final camera export needs the operation worker.
                if (self.clip_audio is not None
                        or getattr(self.video_export, "finish_pending", False) is True):
                    if not movie_held:
                        # Out of tries, Finish recording stays for a manual one.
                        if (tried < TAKE_RESTORE_ATTEMPTS
                                and self._stop_video_recording() is not False):
                            self._take_restore_tries = (situation, tried + 1)
                        return
                else:
                    self._video_operation_done(status)
            elif state in ("failed", "cancelled") and not movie_held:
                if self.clip_audio is not None:
                    # Its audio capture is stopped on the worker; a busy poll
                    # (the game just exited) waits instead of dropping it. A
                    # take can also be discarded by a failed shot start.
                    if not self.busy:
                        self._stop_video_recording(cancel=True)
                    return
                if state == "failed":
                    message = format_video_status(status)
                    self._log(message)
                    # A take can fail after playback started, when no worker is
                    # waiting for it. Surface the reason instead of only the log.
                    error = RuntimeError(status.get("error") or message)
                    if not _offer_fixed_step(self, "Recording", error):
                        self._error("Recording", error)
            self._last_video_state = state
        active = state in ACTIVE_STATES
        if active or state == previous == "completed":
            # A new take, or this one finished: later tries start from zero.
            self._take_restore_tries = None
        # A take that failed on its own (the recorder stopped, the game exited,
        # a rejected start) is still reserved until the worker lets it go;
        # without that no later recording can start.
        unreleased = (getattr(self.video_export, "finish_pending", False) is True
                      and getattr(self.video_export, "_capture_only", False) is not True)
        if (state in ("failed", "cancelled") and not self.busy
                and tried < TAKE_RESTORE_ATTEMPTS
                and ((getattr(self, "_pov_project", None) is not None
                      and getattr(self.controller, "_pov_active", False))
                     or getattr(self.controller, "_export_resolution", None) is not None
                     or getattr(self.controller, "_export_timing", None) is not None
                     or unreleased)):
            self._layer_queue = []
            self._auto_finish_layered = False
            if self._submit("Restoring recording settings", self.video_export.stop) is not False:
                self._take_restore_tries = (situation, tried + 1)
        ready = recording_ready(controller_status)
        controller_message = str(controller_status.get("message") or "")
        if controller_status.get("playing") or "Playing native camera path" in controller_message:
            self._take_playing_seen = True
        if (active and getattr(self, "_auto_finish_layered", False) and state == "recording"
                and getattr(self, "_take_playing_seen", False)
                and not self.busy and not self.playing
                and (controller_status.get("shot_finished")
                     or "Native shot finished" in controller_message)):
            # A layered take ends with its authored path. Finishing here writes
            # the manifest, preview and shot sidecar instead of leaving the
            # recorder open until the game closes. The finish is a state, not
            # only the status line: the paused camera can start and replace
            # that line before this poll runs while Dolly is idle.
            self._auto_finish_layered = False
            self._stop_video_recording()
        progress = recording_progress_text(self, status)
        if progress is not None:
            _set_var(self.video_status_text, progress)
        elif state == "idle" and ready:
            estimate = take_estimate_text(self)
            _set_var(self.video_status_text, "Ready to record · " + estimate if estimate
                     else format_video_status(status))
        else:
            _set_var(self.video_status_text,
                     "Launch a replay to record video." if state == "idle" and not ready
                     else format_video_status(status))
        follow_progress_in_footer(self, progress)
        _set_widget_state(self.video_start_button,
                          "normal" if ready and not active and not self.busy else "disabled")
        screenshot_ui.refresh(self, ready and not active and not self.busy)
        can_stop = state in ("starting", "recording") and not self.busy
        _set_widget_state(self.video_stop_button,
                          "normal" if can_stop or (movie_held and not self.busy) else "disabled")
        # While Players frames are still encoding the same button cancels that instead.
        processing = getattr(self, '_player_encode_cancel', None) is not None
        cancel_text = "Cancel processing" if processing else "Discard recording"
        if str(self.video_cancel_button.cget("text")) != cancel_text:
            self.video_cancel_button.configure(text=cancel_text)
        _set_widget_state(self.video_cancel_button, "normal" if can_stop or processing else "disabled")
        if getattr(self, "blender_card", None) is not None:
            token = getattr(self, "_blender_cancel", None)
            exporting = token is not None and self.busy
            if token is not None and not self.busy:
                # Failed or cancelled exports end through the error path; drop the token.
                self._blender_cancel = None
                if token.is_set():
                    self._blender_status("Blender export cancelled; no .blend was written.")
            _set_widget_state(self.blender_export_button,
                              "normal" if not active and not self.busy else "disabled")
            _set_widget_state(self.blender_cancel_button,
                              "normal" if exporting and not token.is_set() else "disabled")
            if not exporting and token is None:
                current = self.blender_status_text.get()
                if current == export_page.LAUNCH_HINT:
                    _set_var(self.blender_status_text,
                             "Ready: exports Stage or Replay shots to .blend.")
        if processing:
            _set_var(self.video_status_text,
                     "Building Players MOV: %d frames converted (%s)." %
                     (self._player_encode_progress, getattr(self, '_player_resource_mode', 'Background')))
        entry_state = "disabled" if active or self.busy else "normal"
        for widget in (self.video_path_entry, self.video_browse_button,
                       getattr(self, "ffmpeg_path_entry", None), getattr(self, "ffmpeg_browse_button", None),
                       getattr(self, "players_scratch_entry", None), getattr(self, "players_scratch_browse", None)):
            if widget is not None:
                _set_widget_state(widget, entry_state)
        combo_state = "disabled" if active or self.busy else "readonly"
        for widget in (self.video_fps_combo, self.video_bitrate_combo,
                       getattr(self, "video_source_combo", None),
                       getattr(self, "video_pov_duration_combo", None),
                       getattr(self, "video_codec_combo", None),
                       getattr(self, "video_format_combo", None),
                       getattr(self, "player_processing_combo", None),
                       getattr(self, "video_speed_combo", None)):
            if widget is not None:
                _set_widget_state(widget, combo_state)
        if active or self.busy:
            for widget in (getattr(self, "video_blur_combo", None),
                           getattr(self, "video_shutter_combo", None)):
                if widget is not None:
                    _set_widget_state(widget, "disabled")
        else:
            export_view = getattr(self, "export_view", None)
            if export_view is not None and hasattr(export_view, "sync_motion_blur"):
                export_view.sync_motion_blur()
        check_state = "disabled" if active or self.busy else "normal"
        for widget in (self.video_game_audio_check, self.video_reconstructed_audio_check, getattr(self, "video_ae_camera_check", None),
                       getattr(self, "video_usd_camera_check", None),
                       getattr(self, "video_timing_sidecar_check", None),
                       getattr(self, "video_save_project_check", None)):
            if widget is not None:
                _set_widget_state(widget, check_state)
        tpl_combo = getattr(self, "video_output_template_combo", None)
        if tpl_combo is not None:
            _set_widget_state(tpl_combo, "disabled" if active or self.busy else "readonly")
        sfx_check = getattr(self, "video_sfx_ref_check", None)
        if sfx_check is not None:
            # Reference SFX reads the Stage Anim timeline: Stage takes only.
            _set_widget_state(sfx_check, check_state if self._stage_export else "disabled")
        # Stage + Reference SFX: one working WAV, so live game audio is off
        # (Replay keeps its Include game audio choice untouched).
        game_check = getattr(self, "video_game_audio_check", None)
        if game_check is not None and stage_sfx_only(self._stage_export, self):
            _set_widget_state(game_check, "disabled")
        DollyApp._sync_game_audio_hint(self)  # fake apps in tests lack the bound method
        if self._stage_export:
            # Reconstructed audio rebuilds a replay's voices: a live stage has none.
            _set_var(self.video_reconstructed_audio, False)
            _set_widget_state(self.video_reconstructed_audio_check, "disabled")
            # A live stage records its camera path: Player POV and its replay
            # duration read a replay's players and ticks. Blender scene export
            # plus After Effects and USD camera files stay available.
            source = getattr(self, "video_source", None)
            if source is not None and source.get() != "Camera path":
                source.set("Camera path")
                self._video_source_changed()
            for widget in (getattr(self, "video_source_combo", None),
                           getattr(self, "video_pov_duration_combo", None)):
                if widget is not None:
                    _set_widget_state(widget, "disabled")
        _set_widget_state(self.reshade_configure_button,
                          "normal" if ready and not active and not self.busy and not self.playing
                          else "disabled")
        _set_widget_state(self.reshade_forget_button,
                          "normal" if not active and not self.busy and not self.playing else "disabled")
        self._refresh_reshade(controller_status, active)
        self._advance_layer_pipeline()

    def _refresh_reshade(self, controller_status, video_active=False):
        bridge = (None if controller_status.get('game_running') is False
                  else self.controller._native_bridge())
        ready = recording_ready(controller_status)
        try:
            shade = bridge.media_status().get("reshade", {}) if bridge is not None else {}
            state = int(shade.get("state", 0))
        except (RuntimeError, ValueError, TypeError, OSError) as exc:
            # Optional media telemetry must not stop the camera/session UI or
            # repeat the same failure in the log ten times every second.
            message = "ReShade status unavailable: " + str(exc)
            _set_var(self.reshade_status_text, message)
            _set_widget_state(self.reshade_disable_button, "disabled")
            _set_widget_state(self.reshade_configure_button, "disabled")
            signature = (id(bridge), message)
            if getattr(self, "_last_reshade_status_error", None) != signature:
                self._last_reshade_status_error = signature
                self._log(message)
            return
        self._last_reshade_status_error = None
        from dolly.reshade_setup import runtime_issue
        from dolly.runtime import application_root
        widget = getattr(self, "reshade_runtime_path", None)
        selection = (widget.get() if widget is not None
                     else self.app_settings.reshade_runtime_path).strip()
        issue = runtime_issue(selection, application_root=application_root()) if selection else None
        # Selecting a runtime must be possible without a live session; the
        # worker explains that a DirectX 11 replay is still required if pressed.
        _set_widget_state(
            self.reshade_configure_button,
            "normal" if selection and issue is None and not video_active and not self.busy
            and not self.playing else "disabled")
        if state == 3:
            _set_var(self.reshade_status_text,
                     "ReShade unavailable: " + str(shade.get("message") or "Runtime loading failed."))
        elif state == 2:
            binding = self.app_settings.reshade_binding
            menu = "Menu open." if shade.get("open") else (f"{binding.label} opens its menu." if binding else "Set its menu shortcut in Controls.")
            _set_var(self.reshade_status_text, "ReShade ready. " + menu)
        elif state == 1:
            _set_var(self.reshade_status_text, "Loading ReShade…")
        elif not self.busy:
            if issue:
                _set_var(self.reshade_status_text, "ReShade unavailable: " + issue)
            elif selection and ready:
                _set_var(self.reshade_status_text, "ReShade runtime selected. Press Enable ReShade to load it.")
            elif selection:
                _set_var(self.reshade_status_text, "ReShade runtime selected. Launch a replay through Dolly, "
                                                   "then press Enable ReShade (a live session enables it automatically).")
            else:
                _set_var(self.reshade_status_text, "ReShade disabled. Choose a runtime DLL to enable its in-game menu.")
        _set_widget_state(self.reshade_disable_button,
                          "normal" if ready and state in (1, 2) and not self.busy and not video_active else "disabled")
        # A selected runtime is opt-in and remembered across launches. Make one
        # attempt per bridge; a bad DLL must never create a retry/modal loop.
        if (ready and not self.busy and not self.playing and not video_active
                and self.app_settings.reshade_runtime_path
                and getattr(self, "_auto_reshade_bridge", None) is not bridge):
            self._auto_reshade_bridge = bridge
            self._configure_reshade(automatic=True)

    def _browse_reshade(self):
        path = _run_file_dialog(self, filedialog.askopenfilename, parent=self.root, title="Choose the ReShade runtime", filetypes=(("ReShade runtime", "*.dll"),))
        if path:
            self._select_reshade_runtime(path)

    def _select_reshade_runtime(self, selected):
        """Remember a chosen runtime immediately and explain the next step.

        Browsing used to fill only the entry: the path was never saved, the
        status text never changed, and a user could reasonably conclude the DLL
        was rejected. Persisting here also lets the next session auto-enable it.
        """
        from dolly.reshade_setup import runtime_issue
        from dolly.runtime import application_root
        text = str(selected).strip()
        self.reshade_runtime_path.set(text)
        issue = runtime_issue(text, application_root=application_root()) if text else None
        if issue:
            self.reshade_status_text.set("ReShade unavailable: " + issue)
            self._log("ReShade: " + issue)
            return False
        try:
            self._commit_settings(reshade_runtime_path=text)
        except OSError as exc:
            self.reshade_status_text.set("Could not save the ReShade runtime selection: " + str(exc))
            return False
        bridge = self.controller._native_bridge()
        if recording_ready(self.controller.status()) and bridge is not None:
            self.reshade_status_text.set("ReShade runtime selected. Enabling it now…")
            self._configure_reshade(automatic=True)
        else:
            self.reshade_status_text.set("ReShade runtime selected. Launch a replay through Dolly, "
                                         "then press Enable ReShade (a live session enables it automatically).")
        return True

    def _browse_reshade_library(self):
        path = _run_file_dialog(self, filedialog.askdirectory, parent=self.root, title="Choose the ReShade FX library folder")
        if path:
            self._select_reshade_library(path)

    def _select_reshade_library(self, selected):
        """Point ReShade at a chosen FX library folder.

        The folder is merged into Dolly's private ReShade configuration, so it
        survives updates and applies the next time the runtime loads. This is
        the fix ReShade's menu asks for when it cannot find effect files.
        """
        from dolly.reshade_setup import library_issue
        issue = library_issue(selected)
        if issue:
            self.reshade_status_text.set("ReShade unavailable: " + issue)
            self._log("ReShade: " + issue)
            return
        def operation():
            from dolly.reshade_setup import prepare_config
            from dolly.settings import reshade_config_path
            return prepare_config(reshade_config_path(), library_root=selected)
        def complete(summary):
            if summary.get("library_shaders") is None and summary.get("library_textures") is None:
                self.reshade_status_text.set(
                    "No shader files were found in that folder; ReShade was not changed.")
                return
            message = ("ReShade FX library saved. It loads with the next ReShade start; "
                       "restart the replay if ReShade is already open.")
            self.reshade_status_text.set(message)
            self._log(message)
        self._submit("Choosing the ReShade FX library", operation, complete)

    def _configure_reshade(self, automatic=False):
        def operation():
            from dolly.reshade_setup import runtime_issue
            from dolly.runtime import application_root
            from dolly.settings import reshade_config_path
            selected = self.app_settings.reshade_runtime_path if automatic else self.reshade_runtime_path.get().strip()
            issue = runtime_issue(selected, application_root=application_root()) if selected else None
            if issue:
                raise ValueError(issue)
            path = Path(selected).expanduser().absolute()
            if path.suffix.lower() != ".dll":
                raise ValueError("Choose the 64-bit ReShade runtime DLL.")
            config = reshade_config_path()
            self._auto_reshade_bridge = self.controller._native_bridge()
            def configure():
                bridge = self.controller._native_bridge()
                if bridge is None or not recording_ready(self.controller.status()):
                    raise RuntimeError("Launch a DirectX 11 replay through Dolly before enabling ReShade.")
                from dolly.reshade_setup import discover_library, prepare_config
                summary = prepare_config(config, library_root=discover_library(path))
                bridge.configure_reshade(str(path), str(config))
                self._commit_settings(reshade_runtime_path=str(path))
                return summary
            def complete(summary):
                if summary.get("shaders") is None and summary.get("textures") is None:
                    self.reshade_status_text.set(
                        "ReShade requested, but no FX library was found. Use Browse FX library... "
                        "to point it at your shaders.")
                else:
                    self.reshade_status_text.set("ReShade requested. Dolly's shader library and editable presets are ready in its menu.")
            self._submit("Enabling ReShade", configure, complete)
        if automatic:
            try:
                operation()
            except (RuntimeError, ValueError, OSError) as exc:
                self.reshade_status_text.set("ReShade unavailable: " + str(exc))
                self._log("ReShade: " + str(exc))
        else:
            self._guard("ReShade", operation)

    def _disable_reshade(self):
        def operation():
            bridge = self.controller._native_bridge()
            if bridge is None:
                return
            self._auto_reshade_bridge = bridge
            self._submit("Disabling ReShade", bridge.disable_reshade)
        self._guard("ReShade", operation)

    def _forget_reshade(self):
        def operation():
            if self.video_export.status().get("state") in ACTIVE_STATES:
                raise RuntimeError("Finish recording before changing ReShade.")
            bridge = self.controller._native_bridge()
            self._auto_reshade_bridge = bridge
            def forget():
                warning = ""
                if bridge is not None:
                    try:
                        bridge.disable_reshade()
                    except (RuntimeError, ValueError, OSError) as exc:
                        warning = "Current ReShade could not be disabled: " + str(exc)
                self._commit_settings(reshade_runtime_path="")
                return warning
            def complete(warning):
                self.reshade_runtime_path.set("")
                message = "Runtime forgotten. ReShade will not load on the next launch."
                if warning:
                    message += " " + warning
                    self._log(warning)
                self.reshade_status_text.set(message)
                self.status_text.set(message)
            self._submit("Forgetting ReShade runtime", forget, complete)
        self._guard("ReShade", operation)

    def _open_advanced_startup(self):
        self.advanced_startup_dialog.deiconify()
        self.advanced_startup_dialog.lift()

    def _check_game_build(self):
        """Hash the installed modules and report Native camera compatibility."""
        from dolly import compatibility
        from dolly.launcher import LaunchError, game_pins, validate_game
        path = self.game_path.get().strip()
        if not path:
            self.native_status_text.set("Choose the Deadlock folder first.")
            return
        try:
            paths = validate_game(path)
            report = compatibility.scan_game_modules(paths.game_dir, pins=game_pins())
        except (compatibility.CompatibilityError, LaunchError, OSError) as exc:
            self.native_status_text.set(str(exc))
            return
        self.native_status_text.set(report.describe())
        self._log(report.details())

    def _build_advanced_startup(self):
        dialog = tk.Toplevel(self.root)
        self.advanced_startup_dialog = dialog
        chrome.style_title_bar(dialog)
        dialog.title("Advanced launch · Deadlock Dolly")
        dialog.configure(bg=BG)
        dialog.geometry(self._window_size(1080, 662))
        dialog.transient(self.root)
        dialog.protocol("WM_DELETE_WINDOW", dialog.withdraw)
        tab = ttk.Frame(dialog, padding=self._px((24, 22, 24, 24)))
        tab.pack(fill="both", expand=True)
        tab.columnconfigure(0, weight=1)
        tk.Label(tab, text="Advanced launch · Deadlock Dolly", bg=BG, fg=TEXT,
                 font=fonts.font(dialog, "page_title"), anchor="w").grid(
                     row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        intro = ttk.Frame(tab, style="Rounded.Card.TFrame", padding=self._px(20))
        intro.grid(row=1, column=0, sticky="ew")
        intro.columnconfigure(1, weight=1)
        ttk.Label(intro, text="Local Replay Session", style="CardTitle.TLabel").grid(row=0, column=0, columnspan=3, sticky="w", pady=self._px((0, 13)))
        ttk.Label(intro, text="Deadlock executable", style="CardMuted.TLabel").grid(row=1, column=0, sticky="w", padx=self._px((0, 14)))
        ttk.Entry(intro, textvariable=self.game_path, style="Card.TEntry").grid(row=1, column=1, sticky="ew")
        ttk.Button(intro, text="Browse…", style="Card.TButton", command=self._browse_game).grid(row=1, column=2, padx=self._px((9, 0)))
        ttk.Label(intro, text="Replay file · .dem", style="CardMuted.TLabel").grid(row=2, column=0, sticky="w", padx=self._px((0, 14)), pady=self._px((10, 0)))
        ttk.Entry(intro, textvariable=self.demo_path, style="Card.TEntry").grid(row=2, column=1, sticky="ew", pady=self._px((10, 0)))
        ttk.Button(intro, text="Browse…", style="Card.TButton", command=self._browse_demo).grid(row=2, column=2, padx=self._px((9, 0)), pady=self._px((10, 0)))
        connection = ttk.Frame(intro, style="Card.TFrame")
        connection.grid(row=3, column=0, columnspan=3, sticky="ew", pady=self._px((12, 0)))
        ttk.Label(connection, text="Console link", style="CardMuted.TLabel").pack(side="left", padx=self._px((0, 9)))
        ttk.Combobox(connection, textvariable=self.protocol, values=("Netconsole", "VConsole"), state="readonly", width=self._chars(13), style="Card.TCombobox").pack(side="left")
        ttk.Label(connection, text="Developer mode  ·  -insecure", style="CardMuted.TLabel").pack(side="right")
        driver = ttk.Frame(intro, style="Card.TFrame")
        driver.grid(row=4, column=0, columnspan=3, sticky="ew", pady=self._px((10, 0)))
        ttk.Label(driver, text="Camera driver", style="CardMuted.TLabel").pack(side="left", padx=self._px((0, 9)))
        self.camera_driver_combo = ttk.Combobox(driver, textvariable=self.camera_driver,
            values=("Native (experimental)", "Console (legacy)"), state="readonly", width=self._chars(23), style="Card.TCombobox")
        self.camera_driver_combo.pack(side="left")
        ttk.Label(driver, text="Choose before launch. Native follows rendered views.",
                  style="CardMuted.TLabel").pack(side="left", padx=self._px((12, 0)))
        compat = ttk.Frame(intro, style="Card.TFrame")
        compat.grid(row=5, column=0, columnspan=3, sticky="ew", pady=self._px((10, 0)))
        self.native_status_text = tk.StringVar(
            value="Check the installed Deadlock build against Dolly's reviewed Native camera profiles.")
        ttk.Label(compat, textvariable=self.native_status_text, style="CardMuted.TLabel",
                  wraplength=self._px(790), justify="left").pack(side="left", fill="x", expand=True)
        ttk.Button(compat, text="Check game build", style="Card.TButton", command=self._check_game_build).pack(side="right", padx=self._px((12, 0)))
        flow = ttk.Frame(tab, padding=self._px((0, 14)))
        flow.grid(row=2, column=0, sticky="ew")
        for column in range(3):
            flow.columnconfigure(column, weight=1, uniform="startup")
        steps = (
            ("01  Open the hideout", "Launch, then wait for the pre-lobby to load.",
             (("launch_button", "Launch hideout", self._launch, "Card.Primary.TButton"),
              ("connect_button", "Connect", self._connect, "Card.TButton"))),
            ("02  Prepare the replay", "Initialize the unlocker before loading a demo.",
             (("initialize_button", "Initialize unlocker", self._initialize_unlocker, "Card.TButton"),
              ("load_replay_button", "Load replay", self._load_replay, "Card.TButton"))),
            ("03  Start creating", "Once the replay loads, check camera support.",
             (("probe_button", "Check camera support", self._probe, "Card.TButton"),
              ("disconnect_button", "Disconnect", self._disconnect, "Card.TButton"))),
        )
        for column, (title, subtitle, buttons) in enumerate(steps):
            card = ttk.Frame(flow, style="Rounded.Card.TFrame", padding=self._px(20))
            card.grid(row=0, column=column, sticky="nsew", padx=self._px((0 if column == 0 else 5, 0 if column == 2 else 5)))
            card.columnconfigure(0, weight=1)
            ttk.Label(card, text=title, style="CardTitle.TLabel").grid(row=0, column=0, sticky="w")
            ttk.Label(card, text=subtitle, style="CardMuted.TLabel", wraplength=self._px(240)).grid(row=1, column=0, sticky="w", pady=self._px((6, 12)))
            for row, (attribute, label, command, style) in enumerate(buttons, 2):
                button = ttk.Button(card, text=label, command=command, style=style,
                                    state="normal" if attribute == "launch_button" else "disabled")
                button.grid(row=row, column=0, sticky="ew", pady=self._px((0, 6)))
                setattr(self, attribute, button)
        note = ttk.Frame(tab, style="Rounded.Card.TFrame", padding=self._px(20))
        note.grid(row=3, column=0, sticky="ew")
        tab.bind("<Configure>", lambda event: note.grid() if event.height >= self._px(465) else note.grid_remove())
        ttk.Label(note, text="Frame → Capture → Fly → Capture", style="CardTitle.TLabel").pack(anchor="w")
        ttk.Label(note, text="Open Cameras to capture your free-camera view, shape the framing curve, and play the complete shot.\n"
                  "The replay resumes with the path; HUD visibility returns after playback. Close this session before playing normally.",
                  style="CardMuted.TLabel", wraplength=self._px(900), justify="left").pack(anchor="w", pady=self._px((6, 0)))

        dialog.withdraw()

    def _refresh_replays(self):
        folder = self.replay_folder.get().strip()
        if not folder:
            self.replay_entries = []
            self._filter_replays()
            self.replay_summary.set("Choose the folder containing your .dem replays.")
            return
        if self.busy:
            # Read the chosen folder once the current operation finishes.
            if not getattr(self, "_replay_refresh_waiting", False):
                self._replay_refresh_waiting = True
                self.root.after(250, self._retry_replay_refresh)
            return
        def finished(entries):
            if self.replay_folder.get().strip() != folder:
                self._refresh_replays()  # The folder changed during the read.
                return
            self.replay_entries = entries
            self._filter_replays()
        self._submit("Reading replay folder", lambda: discover_replays(folder), finished)

    def _retry_replay_refresh(self):
        self._replay_refresh_waiting = False
        if not self.closed:
            self._refresh_replays()

    def _filter_replays(self):
        from dolly.replays import sorted_replay_indices
        search = self.replay_search.get().strip().casefold()
        selected_path = self.demo_path.get()
        self.replay_tree.delete(*self.replay_tree.get_children())
        total = 0
        for index in sorted_replay_indices(self.replay_entries, self.replay_sort.get()):
            entry = self.replay_entries[index]
            if search and search not in entry.name.casefold():
                continue
            size = f"{entry.size_bytes / (1024 * 1024):.1f} MB"
            modified = _replay_modified(entry.modified_ns)
            # One index lookup per row: no replay file is opened here.
            badge = demo_workspace.lookup_badge(entry.name, entry.size_bytes) or ""
            self.replay_tree.insert("", "end", iid=str(index), values=(entry.name, size, modified, badge))
            if str(entry.path) == selected_path:
                self.replay_tree.selection_set(str(index))
            total += 1
        if not self.replay_tree.selection():
            view = getattr(self, "library_view", None)
            if view is not None and hasattr(view, "show_workspace"):
                view.show_workspace("", ())
        self.replay_summary.set(f"{total} replay{'s' if total != 1 else ''}" + (" matching your search" if search else ""))

    def _select_replay(self, _event=None):
        selection = self.replay_tree.selection()
        if selection:
            self.demo_path.set(str(self.replay_entries[int(selection[0])].path))
            self._show_replay_workspace(selection[0])

    def _show_replay_workspace(self, iid):
        """Selecting a replay reads its real workspace on the worker (the key needs
        the .dem fingerprint), repairs a stale index entry and fills the strip."""
        view = getattr(self, "library_view", None)
        try:
            entry = self.replay_entries[int(iid)]
        except (IndexError, ValueError, TypeError):
            return
        if view is None or not hasattr(view, "show_workspace"):
            return

        def read():
            loaded = demo_workspace.repair_index(entry.path)
            if loaded is None or loaded.state not in ("ok", "newer"):
                return None
            return demo_workspace.summary(loaded.workspace), list(loaded.workspace.recent_shots)

        def shown(result):
            if self.closed:
                return
            summary, shots = result or ("", [])
            try:
                if self.replay_tree.exists(iid):
                    self.replay_tree.set(iid, "workspace", summary)
                if self.replay_tree.selection() == (iid,):
                    view.show_workspace(summary, shots)
            except tk.TclError:
                pass

        if self.busy or self._submit("Reading replay workspace", read, shown) is False:
            # The queue is busy: show the index's badge without the shots.
            view.show_workspace(demo_workspace.lookup_badge(entry.name, entry.size_bytes) or "", ())

    def _open_recent_demo_shot(self, path):
        """A recent-shot chip: choose its replay, then open the shot (with the
        usual unsaved-changes prompt)."""
        if not self._allow_discard():
            return
        self._use_selected_replay()
        DollyApp.open_path(self, path)

    def _use_selected_replay(self):
        self._select_replay()
        if self.demo_path.get().strip():
            self._select_page(self.setup_tab)
            self.status_text.set("Replay selected. Press START to begin.")

    def _browse_replay_folder(self):
        folder = _run_file_dialog(self, filedialog.askdirectory, parent=self.root, title="Choose replay folder", initialdir=self.replay_folder.get() or None)
        if folder:
            self.replay_folder.set(folder)
            self._refresh_replays()

    def _build_keybinds(self):
        from .ui.controls_page import ControlsActions, ControlsPage
        groups = {
            "Camera": ("capture", "replace", "play_path", "record_video", "clear_camera_path",
                       "stop", "previous_view", "next_view", "flight", "level_view"),
            # B-12 adds the loop region and bookmark shortcuts to the Replay group.
            "Replay": ("play_pause", "seek_back", "seek_forward") + REPLAY_LOOP_ACTIONS,
            "Interface": ("panel", "game_ui", "framing_grid", "object_picker", "reshade"),
            "Movement": ACTION_ORDER[12:],
            # The Scene Builder tab's rebindable viewport transforms and Studio controls.
            "Object Transforms": SCENE_TRANSFORM_ACTIONS,
            "Scene Studio": SCENE_STUDIO_ACTIONS,
        }
        records = [(action, "Toggle ReShade menu" if action == "reshade" else ACTION_LABELS[action], group)
                   for group, actions in groups.items() for action in actions
                   if action != "object_picker" or OBJECT_PICKER_ENABLED]
        commands = ControlsActions(
            change_binding=self._record_binding, clear_binding=self._clear_editor_binding,
            reset_binding=self._reset_editor_binding, reset_all=self._reset_editor_bindings,
            save_movement=self._save_movement_settings, save_sensitivity=self._save_mouse_sensitivity)
        self.controls_view = ControlsPage(self.controls_tab, records, commands,
            movement_speed=self.editor_move_speed, mouse_sensitivity=self.editor_sensitivity,
            feedback=self.binding_feedback)
        self._refresh_bindings()

    def _refresh_bindings(self, selected=None):
        if hasattr(self, "controls_view"):
            self.controls_view.refresh({**self.app_settings.action_bindings,
                                        "reshade": self.app_settings.reshade_binding})

    def _save_editor_binding(self, action, binding):
        from .ui.binding_capture import binding_settings
        if self.busy or self.playing:
            message = "Stop playback and finish the current operation before changing shortcuts."
            self.binding_feedback.set(message)
            self.status_text.set(message)
            return False
        try:
            settings = binding_settings(self.app_settings, action, binding)
        except ValueError as error:
            self.binding_feedback.set(str(error))
            self.status_text.set(str(error))
            return False
        if settings == self.app_settings:
            self.binding_feedback.set("This shortcut is already set.")
            self.status_text.set("This shortcut is already set.")
            return True
        label = "Toggle ReShade menu" if action == "reshade" else ACTION_LABELS[action]
        return self._persist_preferences(settings, f"{label}: {binding.label if binding else 'Unbound'}.")

    def _clear_editor_binding(self, action):
        self._save_editor_binding(action, None)

    def _reset_editor_binding(self, action):
        from .settings import DEFAULT_RESHADE_BINDING
        default = DEFAULT_RESHADE_BINDING if action == "reshade" else default_action_bindings()[action]
        self._save_editor_binding(action, default)

    def _show_listening(self, action):
        """The Controls keycap of ``action`` in its Listening face (None: no keycap listens)."""
        view = getattr(self, "controls_view", None)
        if view is None:
            return
        try:
            view.set_listening(action)
        except tk.TclError:
            pass   # the page is closing with the window

    def _record_binding(self, action="capture"):
        from .ui.binding_capture import BindingCapture, SideMouseCapture, key_from_event, modifiers_from_event
        if self.busy or self.playing:
            message = "Stop playback and finish the current operation before changing shortcuts."
            self.binding_feedback.set(message)
            self.status_text.set(message)
            return
        if self.binding_dialog is not None and self.binding_dialog.winfo_exists():
            self.binding_dialog.lift()
            return
        capture = BindingCapture(self.app_settings, action)
        self._binding_capture = capture
        dialog = self.binding_dialog = tk.Toplevel(self.root)
        chrome.style_title_bar(dialog)
        dialog.title("Change shortcut")
        dialog.configure(bg=BG)
        # The shortcut's keycap on Controls shows Listening while this dialog is open.
        self._show_listening(action)
        dialog.bind("<Destroy>", lambda event: self._show_listening(None)
                    if event.widget is dialog and self.binding_dialog in (None, dialog) else None, add="+")
        width, height = self._window_dimensions(480, 358)
        # Centred on the editor, kept with its frame inside the monitor's work area.
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = chrome.frame_size(menu=False)
        x = max(left, min(self.root.winfo_rootx() + (self.root.winfo_width()-width)//2,
                          right-width-frame_width))
        y = max(top, min(self.root.winfo_rooty() + (self.root.winfo_height()-height)//2,
                         bottom-height-frame_height))
        dialog.geometry(f"{width}x{height}+{x}+{y}")
        dialog.resizable(False, False)
        dialog.transient(self.root)
        body = ttk.Frame(dialog, padding=self._px((24, 22, 24, 20)))
        body.pack(fill="both", expand=True)
        label = "Toggle ReShade menu" if action == "reshade" else ACTION_LABELS[action]
        tk.Label(body, text="Change shortcut", bg=BG, fg=TEXT,
                 font=fonts.font(dialog, "page_title"), anchor="w").pack(fill="x", pady=self._px((0, 15)))
        buttons = ttk.Frame(body)
        buttons.pack(side="bottom", fill="x")
        card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        card.pack(fill="x")
        ttk.Label(card, text=label, style="CardTitle.TLabel").pack(anchor="w", pady=self._px((0, 15)))
        value = tk.StringVar(dialog)
        feedback = tk.StringVar(dialog)
        keycap = tk.Frame(card, bg=FIELD, highlightbackground=ui_theme.TOKENS["accent"],
                          highlightthickness=max(1, self._px(1)))
        keycap.pack(fill="x", pady=self._px((0, 15)))
        tk.Label(keycap, textvariable=value, bg=FIELD, fg=TEXT,
                 font=fonts.font(dialog, "body"), anchor="center").pack(fill="x", pady=self._px(8))
        feedback_box = ttk.Frame(card, style="Card.TFrame", height=self._px(45))
        feedback_box.pack(fill="x", pady=self._px((0, 15)))
        feedback_box.pack_propagate(False)
        ttk.Label(feedback_box, textvariable=feedback, style="CardMuted.TLabel",
                  wraplength=self._px(390)).pack(fill="both", expand=True)
        capture_tag = "DollyBindingCapture" + str(dialog.winfo_id())
        side_mouse = None
        escape_modifiers = 0
        focus_after = None
        def close():
            nonlocal side_mouse, focus_after
            capture.cancel()
            if focus_after is not None:
                dialog.after_cancel(focus_after)
                focus_after = None
            if side_mouse is not None:
                side_mouse.stop()
                side_mouse = None
            dialog.unbind_class(capture_tag, "<KeyPress>")
            dialog.unbind_class(capture_tag, "<KeyRelease>")
            dialog.unbind_class(capture_tag, "<ButtonPress>")
            if self.binding_dialog is dialog:
                self.binding_dialog = None
                self._show_listening(None)
            if dialog.winfo_exists():
                dialog.destroy()
        def refresh():
            nonlocal side_mouse
            if capture.ready:
                value.set(capture.candidate.label)
                feedback.set("Ready to save. Choose Record again to try another shortcut.")
            else:
                value.set("Press a shortcut...")
                feedback.set(capture.error or "Press a key or mouse button, with any modifiers. Escape cancels. F7 is reserved for the console.")
            save.configure(state="normal" if capture.ready else "disabled")
            again.configure(state="normal" if capture.ready else "disabled")
            if capture.ready and side_mouse is not None:
                side_mouse.stop()
            elif capture.listening:
                if side_mouse is None:
                    def side_button(key, modifiers):
                        if capture.listening:
                            capture.press(key, modifiers)
                            refresh()
                    side_mouse = SideMouseCapture(dialog, side_button)
                if not side_mouse.running:
                    side_mouse.start()
        def record_again():
            nonlocal capture, escape_modifiers
            escape_modifiers = 0
            capture = self._binding_capture = BindingCapture(self.app_settings, action)
            refresh()
            dialog.focus_set()
        def save_shortcut():
            try:
                settings = capture.settings_for(self.app_settings)
            except ValueError as error:
                feedback.set(str(error))
                save.configure(state="disabled")
                return
            if settings == self.app_settings:
                self.binding_feedback.set("Shortcut unchanged.")
                close()
            elif self._persist_preferences(settings, f"{label}: {capture.candidate.label}."):
                close()
            else:
                feedback.set("Finish the current operation and stop playback before saving.")
        save = ttk.Button(buttons, text="Save shortcut", command=save_shortcut, style="Primary.TButton")
        save.pack(side="right")
        ttk.Button(buttons, text="Cancel", command=close).pack(side="right", padx=self._px((0, 10)))
        capture_actions = ttk.Frame(card, style="Card.TFrame")
        capture_actions.pack(anchor="w")
        again = ttk.Button(capture_actions, text="Record again", command=record_again, style="Card.TButton")
        again.pack(side="left", padx=self._px((0, 10)))
        def use_escape():
            nonlocal capture, escape_modifiers
            modifiers, escape_modifiers = escape_modifiers, 0
            if side_mouse is not None and side_mouse.keyboard_blocked():
                capture.focus_lost()
                feedback.set("Focus this window and release the Windows key before recording a shortcut.")
                return
            if capture.ready:
                capture = self._binding_capture = BindingCapture(self.app_settings, action)
            capture.bind_escape(modifiers)
            refresh()
        escape_button = ttk.Button(capture_actions, text="Use Escape as the shortcut", command=use_escape,
                                   style="Card.TButton")
        escape_button.pack(side="left")
        def escape_pressed(event):
            nonlocal escape_modifiers
            escape_modifiers = modifiers_from_event(event)
        escape_button.bind("<ButtonPress-1>", escape_pressed)
        escape_button.bind("<KeyPress>", escape_pressed)
        def record(event):
            key = key_from_event(event)
            mouse = str(event.type) in ("4", "ButtonPress")
            if key == "Escape":
                close()
                return "break"
            if not capture.listening:
                if mouse:
                    return None if key is None else "break"
                modifiers = modifiers_from_event(event)
                if key == "Tab" and modifiers in (0, 4):
                    return
                if key in ("Space", "Enter") and not modifiers and isinstance(event.widget, ttk.Button):
                    return
                return "break"
            if str(event.type) in ("3", "KeyRelease"):
                capture.release(key)
            elif not mouse or key is not None:
                if not mouse and side_mouse is not None and side_mouse.keyboard_blocked():
                    capture.focus_lost()
                    capture.error = "Focus this window and release the Windows key before recording a shortcut."
                else:
                    capture.press(key, modifiers_from_event(event))
            refresh()
            # Primary clicks operate Cancel/Save; keyboard events belong only
            # to the recorder, before ttk or the application's Ctrl+S handlers.
            return None if mouse and key is None else "break"
        for sequence in ("<KeyPress>", "<KeyRelease>", "<ButtonPress>"):
            dialog.bind_class(capture_tag, sequence, record)
        def add_tag(widget):
            widget.bindtags((capture_tag, *widget.bindtags()))
            for child in widget.winfo_children():
                add_tag(child)
        add_tag(dialog)
        def check_focus():
            nonlocal focus_after
            focus_after = None
            target = dialog.focus_get()
            while target is not None and target is not dialog:
                target = getattr(target, "master", None)
            if target is None:
                capture.focus_lost()
        def focus_out(_event):
            nonlocal focus_after
            if focus_after is None:
                focus_after = dialog.after_idle(check_focus)
        dialog.bind("<FocusOut>", focus_out, add="+")
        dialog.protocol("WM_DELETE_WINDOW", close)
        dialog.grab_set()
        dialog.focus_set()
        refresh()

    def _reset_editor_bindings(self):
        if not self.busy and not self.playing and messagebox.askyesno("Restore bindings", "Restore all editor shortcuts to their defaults?", parent=self.root):
            from dolly.settings import DEFAULT_RESHADE_BINDING
            settings = replace(self.app_settings, capture_binding=DEFAULT_BINDING,
                               action_bindings=default_action_bindings(), reshade_binding=DEFAULT_RESHADE_BINDING)
            self._persist_preferences(settings, "Default editor shortcuts restored.")

    def _save_movement_settings(self):
        def operation():
            settings = replace(self.app_settings,
                movement_speed=_finite(self.editor_move_speed.get(), "Movement speed"),
                mouse_sensitivity=_finite(self.editor_sensitivity.get(), "Mouse sensitivity"))
            self._persist_preferences(settings, "Movement settings saved.")
        self._guard("Movement settings", operation)

    def _save_mouse_sensitivity(self):
        def operation():
            settings = replace(self.app_settings,
                mouse_sensitivity=_finite(self.editor_sensitivity.get(), "Mouse sensitivity"))
            self._persist_preferences(settings, f"Mouse sensitivity saved ({settings.mouse_sensitivity:.3g}).")
        self._guard("Mouse sensitivity", operation)

    def _persist_preferences(self, settings, message, saved=None):
        if self.busy or self.playing:
            self.status_text.set("Finish the current operation and stop playback before saving preferences.")
            return False
        settings = replace(settings, game_path=self.game_path.get().strip(),
                           demo_path=self.demo_path.get().strip(), replay_folder=self.replay_folder.get().strip())
        capture_changed = settings.action_bindings.get("capture") != self.app_settings.action_bindings.get("capture")
        old_helper = self.capture_hotkey if capture_changed else None
        if old_helper is not None:
            self.capture_generation += 1
            self.hotkey_enabled.set(False)
        owned = _changed_settings(self.app_settings, settings)
        def save():
            if old_helper is not None:
                old_helper.stop()
            return self._commit_settings(**owned)
        def complete(settings):
            if old_helper is not None:
                self.capture_hotkey = None
            self.capture_binding = settings.capture_binding
            self.hotkey_label.set(self._capture_binding_label())
            self._refresh_bindings()
            self.binding_feedback.set(message)
            self.status_text.set(message)
            if saved is not None:
                saved()
            editor_session.configure(self)
        return self._submit("Saving preferences", save, complete)

    def _open_launch_options(self):
        dialog = tk.Toplevel(self.root)
        chrome.style_title_bar(dialog)
        dialog.title("Launch options · Deadlock Dolly")
        dialog.configure(bg=BG)
        dialog.geometry(self._window_size(720, 354))
        dialog.transient(self.root)
        body = ttk.Frame(dialog, padding=self._px((24, 22, 24, 20)))
        body.pack(fill="both", expand=True)
        body.columnconfigure(0, weight=1)
        tk.Label(body, text="Launch options · Deadlock Dolly", bg=BG, fg=TEXT,
                 font=fonts.font(dialog, "page_title"), anchor="w").grid(
                     row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        card.grid(row=1, column=0, sticky="ew")
        card.columnconfigure(0, weight=1)
        ttk.Label(card, text="Launch Options", style="CardTitle.TLabel").grid(row=0, column=0, sticky="w")
        flags = ttk.Frame(card, style="Card.TFrame")
        flags.grid(row=1, column=0, sticky="w", pady=self._px((15, 15)))
        ttk.Label(flags, text="Always included:", style="Card.TLabel").pack(side="left", padx=self._px((0, 6)))
        for flag in ("-dev", "-insecure", "-console", "-dx11"):
            tk.Label(flags, text=flag, bg=FIELD, fg=TEXT, font=(MONO, -self._px(12)),
                     padx=self._px(8), pady=self._px(3)).pack(side="left", padx=self._px((0, 6)))
        ttk.Label(card, text="Additional display options", style="CardMuted.TLabel").grid(row=2, column=0, sticky="w", pady=self._px((0, 8)))
        value = tk.StringVar(value=self.launch_options.get())
        ttk.Entry(card, textvariable=value, style="Card.TEntry").grid(row=3, column=0, sticky="ew")
        ttk.Label(card, text="Examples: -windowed -w 1920 -h 1080\nReplay loading, console connection and security settings are managed by Dolly.", style="CardMuted.TLabel", wraplength=self._px(620)).grid(row=4, column=0, sticky="w", pady=self._px((15, 0)))
        def save():
            def operation():
                text = value.get().strip()
                parse_launch_options(text)
                candidate = replace(self.app_settings, launch_options=text)
                # Start uses these only once they are saved.
                if self._persist_preferences(candidate, "Launch options saved for the next session.",
                                             lambda: self.launch_options.set(text)):
                    dialog.destroy()
            self._guard("Launch options", operation)
        ttk.Button(body, text="Save options", style="Primary.TButton", command=save).grid(row=2, column=0, sticky="e", pady=self._px((24, 0)))

    @staticmethod
    def _normalize_demo_ref(demo_path):
        text = str(demo_path or "").strip()
        if not text:
            return ""
        try:
            return os.path.normcase(os.path.normpath(os.path.abspath(text)))
        except OSError:
            return os.path.normcase(text)

    def _project_work_summary(self):
        """Short labels describing authored work currently open in ``self.project``."""
        project = getattr(self, "project", None)
        if project is None:
            return []
        parts = []
        objects = getattr(project, "objects", None) or ()
        if objects:
            parts.append(f"{len(objects)} placed {'object' if len(objects) == 1 else 'objects'}")
        keyframes = getattr(project, "keyframes", None) or ()
        if keyframes:
            parts.append(f"{len(keyframes)} {'camera' if len(keyframes) == 1 else 'cameras'}")
        timeline = getattr(project, "anim_timeline", None)
        has_anim = False
        if isinstance(timeline, dict):
            from . import anim_timeline
            has_anim = anim_timeline.has_tracks(timeline) or bool(timeline.get("fx"))
        if has_anim:
            parts.append("animation tracks")
        if not parts and getattr(self, "dirty", False):
            parts.append("unsaved edits")
        return parts

    def _confirm_session_carryover(self, target_mode, target_ref):
        """Prompt before carrying an existing scene across Stage/Replay or into a
        different .dem replay. Returns True to proceed with launch, False to cancel."""
        items = self._project_work_summary()
        if not items:
            return True
        origin = getattr(self, "_session_origin", None)
        project = self.project
        has_stage_scene = bool(getattr(project, "objects", None)) or (
            isinstance(getattr(project, "anim_timeline", None), dict)
            and bool(project.anim_timeline.get("clips") or project.anim_timeline.get("poses")
                     or project.anim_timeline.get("moves") or project.anim_timeline.get("fx")))
        def _join_summary(parts):
            if len(parts) == 1:
                return parts[0]
            if len(parts) == 2:
                return f"{parts[0]} and {parts[1]}"
            return f"{', '.join(parts[:-1])}, and {parts[-1]}"

        if origin is not None:
            origin_mode, origin_ref = origin
            if origin_mode == target_mode:
                if not origin_ref or not target_ref or origin_ref == target_ref:
                    return True
                summary = _join_summary(items)
                if target_mode == "replay":
                    prev_name = Path(origin_ref).name or "the previous replay"
                    next_name = Path(target_ref).name or "this replay"
                    message = (f"You are switching to a different replay ({next_name}), and your current "
                               f"shot still has {summary} from {prev_name}.\n\n"
                               "Would you like to save first and start fresh, start fresh without saving, "
                               "or keep this scene?")
                else:
                    message = (f"You are switching to a different stage map ({target_ref}), and your current "
                               f"shot still has {summary} from {origin_ref}.\n\n"
                               "Would you like to save first and start fresh, start fresh without saving, "
                               "or keep this scene?")
            else:
                from_label = "Stage mode" if origin_mode == "stage" else "Replay mode"
                to_label = "Replay mode" if target_mode == "replay" else "Stage mode"
                summary = _join_summary(items)
                message = (f"Your current shot still has {summary} from {from_label}. "
                           f"Starting {to_label} will carry them into the new session unless you start fresh.\n\n"
                           "Would you like to save first?")
        elif target_mode == "replay" and has_stage_scene:
            summary = _join_summary(items)
            message = (f"Your current shot has {summary} from a Stage scene. "
                       "Starting Replay mode will carry them into the replay unless you start fresh.\n\n"
                       "Would you like to save first?")
        else:
            return True
        choice = messagebox.askthreechoice(
            "Keep current scene?",
            message,
            "Save & start fresh",
            "Start fresh",
            "Keep scene",
            parent=self.root,
        )
        if choice is None:
            return False
        if choice == "first":
            if not self.save():
                return False
            self._reset_project_fresh()
            return True
        if choice == "second":
            self._reset_project_fresh()
            return True
        return True

    def _start_editing_session(self):
        mode = getattr(self, "session_mode", None)
        if mode is not None and mode.get() == "stage":
            return self._start_stage_session()
        def operation():
            if self.controller.status().get("startup_stage") == "waiting_game_screen":
                return self._resume_startup()
            if self.controller.status().get("game_running"):
                # Before anything below resets the running session's editor setup.
                raise ValueError("Close the existing Dolly game session before launching again.")
            game, demo = self.game_path.get().strip(), self.demo_path.get().strip()
            if not game or not demo:
                raise ValueError("Choose your Deadlock executable and a .dem replay first.")
            from .lite_mode import launch_options_for_mode
            # Discard the retired UI flag from older preferences. Our rebuilt
            # helper uses the same editor for every normal native launch.
            options = launch_options_for_mode(self.launch_options.get().strip(), False)
            parse_launch_options(options)
            from .graphics_profiles_ui import launch_options as graphics_launch_options
            graphics_options = graphics_launch_options(self)
            owned = dict(game_path=game, demo_path=demo,
                         replay_folder=self.replay_folder.get().strip(), launch_options=self.launch_options.get().strip())
            replace(self.app_settings, **owned)  # Validate before launching.
            if getattr(self, "busy", False) is True or isinstance(getattr(self, "_bone_picker_context", None), dict):
                raise ValueError("Finish the current operation before launching a new session.")
            demo_ref = self._normalize_demo_ref(demo)
            if not self._confirm_session_carryover("replay", demo_ref):
                return
            cancel = threading.Event()
            protocol = "vconsole" if self.protocol.get() == "VConsole" else "netcon"
            native = self.camera_driver.get() == "Native (experimental)"
            mod_options = self._mod_launch_options()
            self._disable_external_input()
            self.attach_fields = None
            def start():
                if not native and cancel.is_set():
                    raise RuntimeError("Console startup cancelled before launch.")
                self._commit_settings(**owned)
                if native:
                    return self.controller.start_editing(game, demo, protocol=protocol, native=True,
                        launch_options=options, cancel_event=cancel,
                        **mod_options, **graphics_options)
                if cancel.is_set():
                    raise RuntimeError("Console startup cancelled before launch.")
                return self.controller.launch(game, demo, protocol=protocol, native=False,
                    launch_options=options, **mod_options, **graphics_options)
            def complete(result):
                if native:
                    self._editing_started(result)
                else:
                    self._session_origin = ("replay", demo_ref)
                    self.startup_cancel = None
                    self.startup_bar.stop()
                    self._session_result(result)
                    self._open_advanced_startup()
                    message = ("Console startup cancelled. The launched game remains open."
                               if cancel.is_set() else
                               "Console startup: wait for the hideout, then Connect, Initialize unlocker, "
                               "Load replay and Check camera support in Startup controls.")
                    self.startup_progress.set(message)
                    self.status_text.set(message)
            if self._submit("Starting replay editor", start, complete):
                self.startup_cancel = cancel
                self.startup_progress.set("Launching Deadlock and preparing the hideout…")
                self.startup_bar.start(15)
        self._guard("Start replay editor", operation)

    def _start_stage_session(self):
        """START in Stage mode: the same worker, cancel and progress as Replay, no replay."""
        def operation():
            if self.controller.status().get("game_running"):
                raise ValueError("Close the existing Dolly game session before launching again.")
            game = self.game_path.get().strip()
            if not game:
                raise ValueError("Choose your Deadlock executable first.")
            if self.camera_driver.get() != "Native (experimental)":
                raise ValueError("Stage mode needs the Native camera driver. Choose Native (experimental) "
                                 "in Launch Setup, then start the stage again.")
            from .stage_mode import validate_stage_map
            stage_map = validate_stage_map(self.stage_map.get())
            from .lite_mode import launch_options_for_mode
            options = launch_options_for_mode(self.launch_options.get().strip(), False)
            parse_launch_options(options)
            from .graphics_profiles_ui import launch_options as graphics_launch_options
            graphics_options = graphics_launch_options(self)
            owned = dict(game_path=game, launch_options=self.launch_options.get().strip())
            replace(self.app_settings, **owned)  # Validate before launching.
            if getattr(self, "busy", False) is True or isinstance(getattr(self, "_bone_picker_context", None), dict):
                raise ValueError("Finish the current operation before launching a new session.")
            if not self._confirm_session_carryover("stage", stage_map):
                return
            cancel = threading.Event()
            protocol = "vconsole" if self.protocol.get() == "VConsole" else "netcon"
            mod_options = self._mod_launch_options()
            self._disable_external_input()
            self.attach_fields = None

            def start():
                self._commit_settings(**owned)
                return self.controller.start_stage(game, stage_map, protocol=protocol, native=True,
                                                   launch_options=options, cancel_event=cancel,
                                                   **mod_options, **graphics_options)
            if self._submit("Starting stage editor", start, self._editing_started):
                self.startup_cancel = cancel
                self.startup_progress.set("Launching Deadlock and preparing the stage...")
                self.startup_bar.start(15)
        self._guard("Start stage editor", operation)

    def _resume_startup(self):
        cancel = threading.Event()
        demo = self.demo_path.get().strip()
        if self._submit("Checking startup again",
                        lambda: self.controller.resume_startup(demo, cancel_event=cancel),
                        self._editing_started):
            self.startup_cancel = cancel
            self.startup_progress.set("Rechecking the existing hideout and preload…")
            self.startup_bar.start(15)

    def _editing_started(self, result):
        self.startup_cancel = None
        self.startup_bar.stop()
        # Keep the driver the user selected; the live indicator reports which
        # backend the running session actually uses.
        if isinstance(result, dict) and result.get("stage_map"):
            self._session_origin = ("stage", str(result["stage_map"]))
            from .stage_mode import STAGE_READY_MESSAGE
            self.startup_progress.set(STAGE_READY_MESSAGE)
        else:
            demo = getattr(self.controller, "_demo", None) or self.demo_path.get().strip()
            if demo:
                self._session_origin = ("replay", self._normalize_demo_ref(demo))
            self.startup_progress.set("Replay paused and ready. Return to Deadlock to frame your first camera.")
        self.status_text.set("Use your editor shortcut to open the in-game panel. F7 opens the console.")
        graphics = self.controller._startup_evidence.get("graphics_profile", {})
        if graphics.get("warning"):
            self.status_text.set(graphics["warning"])
            self._log(json.dumps(graphics, indent=2))
        if not (isinstance(result, dict) and result.get("stage_map")):
            self._offer_replay_tick_rate(result)
        editor_session.configure(self)
        self._ensure_pose_library_index()
        self._ensure_particle_catalog()
        self._submit("Preparing attach camera fields", self._query_attach_fields,
                     self._attach_fields_complete)
        if not hasattr(self, "full_editor") or self.full_editor.get():
            self._select_page(self.camera_tab)

    def _query_attach_fields(self):
        """Worker: read the attach schema offsets once; failure only disables attach."""
        try:
            return attach_camera.query_field_offsets(self.controller)
        except Exception as exc:
            LOG.info("Attach camera fields unavailable: %s", exc)
            return None

    def _attach_fields_complete(self, fields):
        self.attach_fields = fields
        if fields:
            LOG.info("Attach camera schema fields ready: %s", fields)
        editor_session.configure(self)
        # Keep the configured in-game capture shortcut (Mouse5 by default) active
        # without requiring a manual Home/Stage checkbox toggle in Console mode.
        if (not getattr(self, "native_editor_active", False)
                and self.app_settings.action_bindings.get("capture") is not None
                and (self.capture_hotkey is None or not self.capture_hotkey.running)):
            self._change_capture_listener(self.capture_binding, True)

    def _cancel_startup(self):
        if self.startup_cancel is not None:
            self.startup_cancel.set()
            self.startup_progress.set("Cancelling startup and restoring the editing session…")
            self.cancel_startup_button.configure(state="disabled")

    def _disable_external_input(self):
        """Prevent legacy polling from competing with native editor input."""
        self.capture_generation += 1
        self.hotkey_enabled.set(False)
        if self.capture_hotkey is not None:
            self.capture_hotkey.stop()
            self.capture_hotkey = None

    def _tree(self, parent, columns, labels, widths=None, height=6):
        """Only data lists scroll; editor panels retain their available width.

        The holder is a plain panel frame (a ttk frame repaints its whole area on
        every expose, PLAN-5 PR4). On a kit card no ttk ``Card.`` frame sits above
        the rail for the theme's surface matching to find, so the rail names its
        card style itself.
        """
        frame = tk.Frame(parent, background=PANEL, borderwidth=0, highlightthickness=0, takefocus=0)
        frame.columnconfigure(0, weight=1)
        frame.rowconfigure(0, weight=1)
        tree = ttk.Treeview(frame, columns=columns, show="headings", selectmode="browse", height=height)
        for index, (column, label) in enumerate(zip(columns, labels)):
            tree.heading(column, text=label)
            width = widths[index] if widths else self._px(80)
            tree.column(column, width=width, minwidth=self._px(45), anchor="e", stretch=True)
        tree.grid(row=0, column=0, sticky="nsew")
        yscroll = ttk.Scrollbar(frame, orient="vertical", command=tree.yview, style="Card.Vertical.TScrollbar")
        yscroll.grid(row=0, column=1, sticky="ns")
        tree.configure(yscrollcommand=yscroll.set)
        return frame, tree

    def _attach_point_picker(self):
        """"Bone Picker..." chosen as the attach point: keep the key's own point, open the picker.

        The Camera page calls this from its ``attach_point`` trace; the dropdown goes back
        to the selected camera's current point (or Eyes) while the picker runs.
        """
        index = self._selection_index(self.camera_tree)
        point = "Eyes"
        if index is not None and 0 <= index < len(self.project.keyframes):
            current = self.project.keyframes[index].attach
            if current:
                point = current.point.title()
        self.attach_point.set(point)
        self.root.after_idle(self._open_bone_picker)

    # Citadel DOF (the game's own depth of field) authors the same shot values
    # as the Effects tracks and applies them through the existing preview.
    def _citadel_playhead(self):
        try:
            value = float(self.shot_time.get())
        except (TypeError, ValueError):
            value = 0.0
        return max(0.0, value if math.isfinite(value) else 0.0)

    @staticmethod
    def _focus_to_slider(value):
        return math.log(1.0 + max(0.0, float(value))) / math.log(10001.0)

    @staticmethod
    def _slider_to_focus(value):
        return math.exp(min(1.0, max(0.0, float(value))) * math.log(10001.0)) - 1.0

    def _refresh_citadel_dof(self):
        if not hasattr(self, "citadel_dof_checkbox") or not hasattr(self, "citadel_enabled"):
            return
        from dolly.editor_dof import citadel_values_at
        enabled, sensor, focus = citadel_values_at(self.project, self._citadel_playhead())
        self.citadel_enabled.set(enabled)
        self.citadel_sensor.set(sensor)
        self.citadel_sensor_text.set(f"Sensor size · {sensor:.2f}")
        self.citadel_focus_internal.set(self._focus_to_slider(focus))
        self.citadel_focus_text.set(f"Focus distance · {focus:.0f} in")

    def _commit_citadel_dof(self, control, value, label):
        if self.busy or self.playing:
            self.status_text.set("Pause playback and finish the current operation before editing DOF.")
            self._refresh_citadel_dof()
            return
        from dolly.editor_dof import edited_citadel_project
        at = self._citadel_playhead()
        try:
            candidate = edited_citadel_project(self.project, at, control, value)
        except ValueError as exc:
            self._error("Citadel DOF", exc)
            self._refresh_citadel_dof()
            return
        def complete(_result):
            self.project = candidate
            self._mark_dirty()
            self._refresh_tracks()
            self._refresh_fixed()
            self.status_text.set(label + " applied at the paused moment.")
        self._submit("Applying Citadel DOF", lambda: self.controller.apply(candidate, at), complete)

    def _toggle_citadel_dof(self):
        self._commit_citadel_dof(0, bool(self.citadel_enabled.get()), "Citadel DOF")

    def _citadel_sensor_changed(self):
        try:
            value = float(self.citadel_sensor.get())
        except (TypeError, ValueError):
            return
        self.citadel_sensor_text.set(f"Sensor size · {value:.2f}")

    def _citadel_sensor_commit(self):
        value = min(3.0, max(.5, round(float(self.citadel_sensor.get()) / .05) * .05))
        self.citadel_sensor.set(value)
        self.citadel_sensor_text.set(f"Sensor size · {value:.2f}")
        self._commit_citadel_dof(1, value, "Sensor size")

    def _citadel_focus_changed(self):
        focus = self._slider_to_focus(self.citadel_focus_internal.get())
        self.citadel_focus_text.set(f"Focus distance · {focus:.0f} in")

    def _citadel_focus_commit(self):
        focus = min(10000.0, max(0.0, round(self._slider_to_focus(self.citadel_focus_internal.get()))))
        self.citadel_focus_internal.set(self._focus_to_slider(focus))
        self.citadel_focus_text.set(f"Focus distance · {focus:.0f} in")
        self._commit_citadel_dof(2, focus, "Focus distance")

    def _sync_debug_view_from_status(self, status):
        if not hasattr(self, "debug_view"):
            return
        active = status.get("debug_view", DEBUG_VIEW_DEFAULT) if isinstance(status, dict) else DEBUG_VIEW_DEFAULT
        _set_var(self.debug_view, debug_view_label(active))

    def _debug_view_changed(self):
        status = self.controller.status()
        recording = self.video_export.status().get("state") if self.video_export is not None else None
        if (self.busy or self.playing or status.get("playing")
                or status.get("startup_stage") not in ("replay_ready", "editing_ready")
                or recording in ACTIVE_STATES
                or getattr(self, "_layer_queue", None)
                or getattr(self, "_active_layer_take", None)
                or getattr(self, "_blender_cancel", None) is not None):
            self._sync_debug_view_from_status(status)
            self.status_text.set("Pause playback and finish exports before changing the debug view.")
            return
        try:
            option_id = debug_view_id(self.debug_view.get())
        except ValueError:
            self._sync_debug_view_from_status(status)
            return
        def complete(applied):
            _set_var(self.debug_view, debug_view_label(applied or DEBUG_VIEW_DEFAULT))
            editor_session.configure(self)
        if not self._submit("Changing debug view", lambda: self.controller.set_debug_view(option_id), complete):
            self._sync_debug_view_from_status(self.controller.status())

    def _session_operation(self, label, function):
        if self.busy and function in (self.controller.stop, self.controller.pause):
            if self.controller.cancel_replay_recovery():
                self.status_text.set("Cancelling replay preparation…")
                return True
        if self.busy:
            self.status_text.set("Please wait for the current operation to finish.")
            return False
        if function == self.controller.stop:
            function = lambda: self.controller.stop(preserve_speed=True)
            return self._submit(label, function, self._restore_completed)
        return self._submit(label, function)

    def _disconnect(self):
        from .editor_dispatch import anim_audio_stop
        anim_audio_stop(self)
        self._fx_solo = ""
        def disconnect():
            return self._session_operation("Disconnecting", self.controller.disconnect)
        if self.busy:
            return disconnect()
        if not _settle_recording(self, "disconnecting", disconnect):
            return disconnect()

    def _when_idle(self, action):
        """Run ``action`` on the window's thread once no operation is running."""
        def check():
            if self.closed or getattr(self, "_closing", False):
                return  # A close in progress drops queued work such as Record again.
            if self.busy:
                self.root.after(100, check)
            else:
                action()
        # Never right away: the caller may be about to start its own operation.
        self.root.after(100, check)

    def _restore_completed(self, _result=None):
        status = self.controller.status()
        pending = bool(status.get("health_panel_restore_pending"))
        if pending and status.get("connected"):
            # Surface the held panel for every camera backend. The saved setting
            # is only restored once a valid hero view exists, so tell the user how
            # to finish it instead of leaving the panel silently hidden.
            self._show_restore_guidance()
        elif pending:
            # Keep it visible even after the game connection is gone.
            self.status_text.set(
                "The game health panel is still hidden. Reconnect to Deadlock and use Stop / restore to finish.")
        else:
            dialog = getattr(self, "restore_guidance_dialog", None)
            if dialog is not None and dialog.winfo_exists():
                dialog.destroy()
                self.status_text.set("Health panel restored to its saved setting.")
            self.restore_guidance_dialog = None

    def _show_restore_guidance(self):
        dialog = getattr(self, "restore_guidance_dialog", None)
        if dialog is not None and dialog.winfo_exists():
            dialog.lift()
            return
        dialog = tk.Toplevel(self.root)
        self.restore_guidance_dialog = dialog
        chrome.style_title_bar(dialog)
        dialog.title("Restore the game health panel")
        dialog.configure(bg=BG)
        dialog.transient(self.root)
        body = ttk.Frame(dialog, padding=self._px((24, 22, 24, 20)))
        body.pack(fill="both", expand=True)
        tk.Label(body, text="Restore the game health panel", bg=BG, fg=TEXT,
                 font=fonts.font(dialog, "page_title"), anchor="w").pack(
                     fill="x", pady=self._px((0, 15)))
        card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        card.pack(fill="x")
        ttk.Label(card, text="One More Step to Restore", style="CardTitle.TLabel").pack(anchor="w")
        ttk.Label(card, wraplength=self._px(448), justify="left", style="Card.TLabel", text=(
            "The health and ability panel is still hidden because the game is in free camera. "
            "Dolly is keeping your original setting until a hero view is ready."
        )).pack(fill="x", pady=self._px((14, 14)))
        for number, instruction in enumerate((
            "Open replay controls below.",
            "Select a hero and wait for the camera to follow that hero.",
            "Return to Dolly and click Restore after selection.",
        ), start=1):
            row = ttk.Frame(card, style="Card.TFrame")
            row.pack(fill="x", pady=self._px((0, 8 if number < 3 else 0)))
            tk.Label(row, text=f"{number}.", bg=ui_theme.TOKENS["button"], fg=TEXT,
                     font=fonts.font(dialog, "small"), width=2).pack(side="left", padx=self._px((0, 10)))
            ttk.Label(row, text=instruction, style="CardMuted.TLabel", wraplength=self._px(410),
                      justify="left").pack(side="left", fill="x", expand=True)
        ttk.Label(body, wraplength=self._px(490), style="Muted.TLabel", text=(
            "You can leave this window open. Restore checks the hero view before showing the panel."
        )).pack(fill="x", pady=self._px((15, 20)))
        actions = ttk.Frame(body)
        actions.pack(anchor="e")
        ttk.Button(actions, text="Open replay controls",
                   command=self._open_restore_replay_controls).pack(side="left")
        ttk.Button(actions, text="Restore after selection", style="Primary.TButton", command=lambda:
                   self._session_operation("Restoring game controls", self.controller.stop)
                   ).pack(side="left", padx=self._px((10, 0)))

    def _open_restore_replay_controls(self):
        def open_controls():
            self.controller.toggle_console(False)
            self.controller.toggle_game_ui(True)
        def focused(_result):
            pid = self.controller.game_pid()
            if pid is not None:
                focus_window(pid)
            self.status_text.set("Select a hero in Deadlock, then return here and click Restore after selection.")
        return self._submit("Opening replay controls", open_controls, focused)

    def _open_camera_rigs(self):
        """Kara-styled desktop dialog for authoring and compiling physical camera rigs."""
        from . import branding, camera_rigs, editor_dispatch
        if self.camera_rigs_dialog is not None and self.camera_rigs_dialog.winfo_exists():
            self.camera_rigs_dialog.lift()
            return
        dialog = tk.Toplevel(self.root)
        self.camera_rigs_dialog = dialog
        chrome.style_title_bar(dialog)
        branding.apply_window_icon(dialog)
        dialog.title("Physical camera rigs")
        dialog.configure(bg=BG)
        dialog.geometry(self._window_size(540, 390))
        dialog.minsize(*self._window_dimensions(500, 360))
        dialog.transient(self.root)
        body = ttk.Frame(dialog, padding=self._px((24, 22, 24, 20)))
        body.pack(fill="both", expand=True)
        body.columnconfigure(0, weight=1)
        title_font = fonts.font(dialog, "page_title")
        title_h = title_font.metrics("linespace") + self._px(10)
        title_canvas = tk.Canvas(
            body, bg=BG, height=title_h, highlightthickness=0, bd=0,
        )
        title_canvas.create_text(
            0, self._px(2), text="Physical camera rigs", anchor="nw",
            fill=TEXT, font=title_font,
        )
        title_canvas.grid(row=0, column=0, sticky="ew", pady=self._px((0, 12)))
        card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        card.grid(row=1, column=0, sticky="ew")
        card.columnconfigure((0, 1), weight=1, uniform="rig_fields")
        ttk.Label(card, text="Rig Parameters", style="CardTitle.TLabel").grid(
            row=0, column=0, columnspan=2, sticky="w", pady=self._px((0, 15)))

        seed = self.project.keyframes[0] if self.project.keyframes else None
        sx = seed.x if seed is not None else 0.0
        sy = seed.y if seed is not None else 0.0
        sz = seed.z if seed is not None else 64.0
        rig_type_var = tk.StringVar(value="orbit")
        ease_var = tk.StringVar(value="ease_in_out")
        duration_var = tk.StringVar(value="4.0")
        radius_var = tk.StringVar(value="220.0")
        sweep_var = tk.StringVar(value="360.0")
        lift_var = tk.StringVar(value="0.0")

        rows = (
            ("Rig type", rig_type_var, camera_rigs.RIG_TYPES),
            ("Ease", ease_var, camera_rigs.RIG_EASES),
            ("Duration (s)", duration_var, None),
            ("Radius / Boom", radius_var, None),
            ("Sweep (°)", sweep_var, None),
            ("Lift Z", lift_var, None),
        )
        for index, (label, var, values) in enumerate(rows):
            cell = ttk.Frame(card, style="Card.TFrame")
            cell.grid(row=1 + index // 2, column=index % 2, sticky="ew",
                      padx=self._px((0, 20 if index % 2 == 0 else 0)), pady=self._px((0, 10)))
            cell.columnconfigure(0, minsize=self._px(104))
            cell.columnconfigure(1, weight=1)
            ttk.Label(cell, text=label, style="CardMuted.TLabel").grid(
                row=0, column=0, sticky="w", padx=self._px((0, 10)))
            widget = (ttk.Combobox(cell, textvariable=var, values=values, state="readonly",
                                   width=1, style="Card.TCombobox")
                      if values else ttk.Entry(cell, textvariable=var, width=1, style="Card.TEntry"))
            widget.grid(row=0, column=1, sticky="ew")

        def _compile():
            try:
                rtype = rig_type_var.get()
                start_t = seed.time if seed is not None else 0.0
                dur = float(duration_var.get())
                span = float(radius_var.get())
                a0 = seed.yaw if seed is not None else 0.0
                sweep = float(sweep_var.get())
                a1 = a0 + sweep
                lift = float(lift_var.get())
                samples = max(camera_rigs.DEFAULT_SAMPLES, int(abs(sweep) // 15) + 1)
                fov = seed.fov if seed is not None else 90.0
                aspect = seed.aspect_ratio if seed is not None else self.project.standard_aspect
                lens = seed.lens_scale if seed is not None else None
                rig = camera_rigs.build_quick_rig(
                    rtype,
                    anchor=(sx, sy, sz),
                    yaw=a0,
                    start_time=start_t,
                    duration=dur,
                    span=span,
                    sweep=sweep,
                    lift=lift,
                    ease=ease_var.get(),
                    samples=samples,
                    fov=fov,
                    aspect_ratio=aspect,
                    lens_scale=lens,
                )
                editor_dispatch.apply_camera_rig(self, rig, publish=self._publish_native_editor)
            except Exception as exc:
                self.status_text.set(str(exc))

        actions = ttk.Frame(body)
        actions.grid(row=2, column=0, sticky="ew", pady=self._px((18, 0)))
        right_buttons = ttk.Frame(actions)
        right_buttons.pack(side="right")
        ttk.Button(right_buttons, text="Close", style="TButton",
                   command=dialog.destroy).pack(side="left")
        ttk.Button(right_buttons, text="Compile rig to keys", style="Primary.TButton",
                   command=_compile).pack(side="left", padx=self._px((10, 0)))

    def _open_coordinates(self):
        if self.coordinates_dialog is not None and self.coordinates_dialog.winfo_exists():
            self.coordinates_dialog.lift()
            return
        dialog = tk.Toplevel(self.root)
        self.coordinates_dialog = dialog
        chrome.style_title_bar(dialog)
        dialog.title("Camera coordinates & shot timing")
        dialog.configure(bg=BG)
        dialog.geometry(self._window_size(620, 658))
        dialog.minsize(*self._window_dimensions(580, 600))
        dialog.transient(self.root)
        body = ttk.Frame(dialog, padding=self._px((24, 22, 24, 20)))
        body.pack(fill="both", expand=True)
        body.columnconfigure(0, weight=1)
        tk.Label(body, text="Camera coordinates & shot timing", bg=BG, fg=TEXT,
                 font=fonts.font(dialog, "page_title"), anchor="w").grid(
                     row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        camera_card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        camera_card.grid(row=1, column=0, sticky="ew", pady=self._px((0, 15)))
        camera_card.columnconfigure((0, 1), weight=1, uniform="coordinate")
        ttk.Label(camera_card, text="Camera Coordinates", style="CardTitle.TLabel").grid(
            row=0, column=0, columnspan=2, sticky="w", pady=self._px((0, 15)))
        for index, (field, label) in enumerate(zip(FIELDS, FIELD_LABELS)):
            cell = ttk.Frame(camera_card, style="Card.TFrame")
            cell.grid(row=1 + index // 2, column=index % 2, sticky="ew", padx=self._px((0, 20 if index % 2 == 0 else 0)), pady=self._px((0, 10)))
            cell.columnconfigure(0, minsize=self._px(104))
            cell.columnconfigure(1, weight=1)
            ttk.Label(cell, text=label, style="CardMuted.TLabel").grid(row=0, column=0, sticky="w", padx=self._px((0, 10)))
            entry = ttk.Entry(cell, textvariable=self.key_vars[field], width=1, style="Card.TEntry")
            entry.grid(row=0, column=1, sticky="ew")
        actions = ttk.Frame(camera_card, style="Card.TFrame")
        actions.grid(row=5, column=0, columnspan=2, sticky="w", pady=self._px((4, 14)))
        ttk.Button(actions, text="Update selected", style="Card.TButton", command=self._update_key).pack(side="left", padx=self._px((0, 10)))
        ttk.Button(actions, text="Add entered camera", style="Card.TButton", command=self._add_key).pack(side="left")
        timing_card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        timing_card.grid(row=2, column=0, sticky="ew")
        timing_card.columnconfigure((0, 1), weight=1, uniform="timing")
        ttk.Label(timing_card, text="Shot Timing & Movement", style="CardTitle.TLabel").grid(
            row=0, column=0, columnspan=2, sticky="w", pady=self._px((0, 15)))
        for index, (label, variable, values) in enumerate((("Start replay tick", self.start_tick, None), ("Ticks / second", self.tick_rate, None),
                                                         ("Pre-roll (s)", self.warmup_seconds, None),
                                                         ("Position curve", self.interpolation, ("smooth", "spline", "linear", "track")),
                                                         ("Rotation", self.rotation, ("shortest", "unwrapped")))):
            cell = ttk.Frame(timing_card, style="Card.TFrame")
            cell.grid(row=1 + index // 2, column=index % 2, sticky="ew", padx=self._px((0, 20 if index % 2 == 0 else 0)), pady=self._px((0, 10)))
            cell.columnconfigure(0, minsize=self._px(104))
            cell.columnconfigure(1, weight=1)
            ttk.Label(cell, text=label, style="CardMuted.TLabel").grid(row=0, column=0, sticky="w", padx=self._px((0, 10)))
            widget = (ttk.Combobox(cell, textvariable=variable, values=values, state="readonly", width=1, style="Card.TCombobox")
                      if values else ttk.Entry(cell, textvariable=variable, width=1, style="Card.TEntry"))
            widget.grid(row=0, column=1, sticky="ew")
        actions = ttk.Frame(timing_card, style="Card.TFrame")
        actions.grid(row=4, column=0, columnspan=2, sticky="ew", pady=self._px((5, 0)))
        ttk.Button(actions, text="Use current replay tick", style="Card.TButton", command=self._use_current_tick).pack(side="left")
        ttk.Button(actions, text="Retime to replay", style="Card.TButton", command=self._retime_to_replay).pack(side="left", padx=self._px(10))
        ttk.Button(actions, text="Retry seek", style="Card.TButton", command=self._retry_last_seek).pack(side="left", padx=self._px((0, 10)))
        ttk.Button(actions, text="Apply settings", style="Card.TButton", command=self._apply_options).pack(side="left")
        ttk.Label(body, text="Captured positions stay in view coordinates. Height is Z.\nBank uses Dolly’s last applied value; capture starts with bank 0.",
                  style="Muted.TLabel", wraplength=self._px(570)).grid(row=3, column=0, sticky="w", pady=self._px((15, 20)))
        ttk.Button(body, text="Done", style="Primary.TButton", command=dialog.destroy).grid(row=4, column=0, sticky="e")

    def _capture_mode_changed(self, _event=None):
        replay_timing = self.capture_mode.get() == "Replay timing"
        self.segment_entry.configure(state="disabled" if replay_timing else "normal")
        self.capture_hint.set(
            "Replay timing: capture pauses the replay and records its current time."
            if replay_timing else "Timed shot: fly between views; spacing sets their arrival times.")
        self.status_text.set(self.capture_hint.get())

    def _build_fixed_dialog(self):
        """The Fixed camera values window (opened from Look's "Fixed values…")."""
        self.fixed_dialog = tk.Toplevel(self.root)
        chrome.style_title_bar(self.fixed_dialog)
        self.fixed_dialog.title("Fixed camera values")
        self.fixed_dialog.geometry(self._window_size(820, 360))
        self.fixed_dialog.minsize(*self._window_dimensions(740, 300))
        self.fixed_dialog.configure(bg=BG)
        self.fixed_dialog.transient(self.root)
        self.fixed_dialog.protocol("WM_DELETE_WINDOW", self.fixed_dialog.withdraw)
        body = ttk.Frame(self.fixed_dialog, padding=self._px((24, 22, 24, 24)))
        body.pack(fill="both", expand=True)
        body.rowconfigure(1, weight=1)
        body.columnconfigure(0, weight=1)
        tk.Label(body, text="Fixed camera values", bg=BG, fg=TEXT,
                 font=fonts.font(self.fixed_dialog, "page_title"), anchor="w").grid(
                     row=0, column=0, columnspan=2, sticky="ew", pady=self._px((0, 15)))
        setup = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        setup.grid(row=1, column=0, sticky="nsew", padx=self._px((0, 15)))
        setup.rowconfigure(1, weight=1)
        setup.columnconfigure(0, weight=1)
        ttk.Label(setup, text="Fixed Values", style="CardTitle.TLabel").grid(row=0, column=0, sticky="w", pady=self._px((0, 15)))
        frame, self.setup_tree = self._tree(setup, ("name", "value"), ("Variable", "Value"), self._px((250, 80)), height=6)
        self.setup_tree.column("name", anchor="w")
        frame.grid(row=1, column=0, sticky="nsew")
        fixed_form = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20),
                               width=self._px(280), height=self._px(152))
        fixed_form.grid(row=1, column=1, sticky="new")
        fixed_form.grid_propagate(False)
        fixed_form.columnconfigure(0, weight=1)
        ttk.Entry(fixed_form, textvariable=self.setup_name, width=1, style="Card.TEntry").grid(row=0, column=0, sticky="ew")
        ttk.Entry(fixed_form, textvariable=self.setup_value, width=1, style="Card.TEntry").grid(row=1, column=0, sticky="ew", pady=self._px((10, 0)))
        actions = ttk.Frame(fixed_form, style="Card.TFrame")
        actions.grid(row=2, column=0, sticky="e", pady=self._px((10, 0)))
        ttk.Button(actions, text="Remove", style="Card.TButton", command=self._remove_fixed).pack(side="left")
        ttk.Button(actions, text="Set value", style="Card.Primary.TButton", command=self._set_fixed).pack(side="left", padx=self._px((10, 0)))
        self.setup_tree.bind("<<TreeviewSelect>>", self._select_fixed)
        self.fixed_dialog.withdraw()

    def _particles_changed(self):
        def operation():
            self._sync_options()
            self.controller.set_native_particles(
                self.project.confetti_enabled,
                self.project.confetti_spawn_height,
                self.project.confetti_despawn_on_ground,
                self.project.particles_preset,
                self.project.particles_intensity,
            )
            label = PARTICLE_LABELS.get(self.project.particles_preset,
                                        self.project.particles_preset)
            if not self.project.confetti_enabled:
                self.status_text.set(f"{label} disabled for this shot.")
                return
            message = (f"{label} enabled at {self.project.confetti_spawn_height:g} units, "
                       f"intensity {self.project.particles_intensity:g}x")
            if self.project.particles_preset == PARTICLE_DEFAULT:
                message += (". Despawns on ground." if self.project.confetti_despawn_on_ground
                            else ". Remains on the ground.")
            self.status_text.set(message)
        self._guard("Particles", operation)

    def _refresh_weather(self):
        """Show the shot's weather on the Scene page (after a load, undo or an edit in game)."""
        if not hasattr(self, "weather_preset"):
            return
        settings = self.project.weather
        self.weather_preset.set(weather_model.preset_label(settings.preset))
        for name, variable in self.weather_values.items():
            variable.set(getattr(settings, name))
        self.weather_include_effects.set(settings.include_in_effects)
        self.weather_hero_wakes.set(settings.hero_wakes)
        self.weather_hero_tracks.set(settings.hero_tracks)
        if hasattr(self, "weather_quality"):
            self.weather_quality.set(
                weather_model.WEATHER_QUALITY_LABELS.get(settings.quality, "Standard"))
        self.weather_lens_rain.set(settings.lens_rain)
        if hasattr(self, "atmosphere_values"):
            self._refresh_atmosphere()
        view = getattr(self, "scene_view", None)
        if view is not None:
            view.set_enabled(settings.enabled)
            self._show_trails_status()
            self._refresh_objects()

    def _ensure_pose_library_index(self):
        if getattr(self, "_pose_library_indexed", False):
            return
        # The Rig drawer's Pose Library lists poses.idx: write it once per
        # session so the built-in and saved poses are there from the first open.
        from . import pose_library
        self._pose_library_indexed = pose_library.ensure_index() is not None

    def _ensure_particle_catalog(self, vpk=None):
        """Write vpk_particles.idx for the Browse FX popup once per VPK path.

        Runs on a worker thread: the directory walk takes a moment and a
        missing or changing VPK must never block the Stage or the editor.
        """
        from . import vpk_models, vpk_particles
        try:
            path = vpk or vpk_models.resolve_vpk(self.game_path.get())
        except Exception:  # noqa: BLE001 - an unreadable install path only skips the index
            path = None
        if path is None:
            return
        target = Path(path)
        if getattr(self, "_vpk_particles_target", None) == target:
            return
        self._vpk_particles_target = target

        def build():
            try:
                catalog = vpk_particles.ensure_catalog(target)
                from . import vpk_particle_thumbs
                cache = vpk_particles.default_cache_dir()
                build_key = vpk_particle_thumbs.build_hash(catalog.size, catalog.mtime_ns)
                vpk_particle_thumbs.ensure_particle_thumbnail_build(
                    cache, build_key=build_key)
                prewarm = list(catalog.favorites())
                if len(prewarm) < 48:
                    seen = {row.id for row in prewarm}
                    for row in catalog.rows:
                        if row.id not in seen:
                            prewarm.append(row)
                            if len(prewarm) >= 48:
                                break
                vpk_particle_thumbs.request_particle_thumbnails(
                    prewarm, cache_dir=cache, vpk_path=catalog.vpk, build_key=build_key)
            except Exception:  # noqa: BLE001 - Browse FX shows its own empty state
                if getattr(self, "_vpk_particles_target", None) == target:
                    self._vpk_particles_target = None
                LOG.debug("Stage FX catalog skipped", exc_info=True)

        threading.Thread(target=build, name="dolly-fx-catalog", daemon=True).start()

    # -- Scene: objects and lights ---------------------------------------------------------------
    def _ensure_vpk_catalog(self):
        """The stock model catalog for `game_path`, refreshing when mods or Vanilla mode change."""
        from . import vpk_models, vpk_thumbnails
        path = vpk_models.resolve_vpk(self.game_path.get())
        if path is None:
            raise ValueError("Choose the Deadlock installation to browse its stock models")
        skip_var = getattr(self, "skip_game_mods", None)
        skip_mods = bool(skip_var.get()) if skip_var is not None else False
        try:
            resolved_key = str(path.resolve()).casefold()
        except OSError:
            resolved_key = str(path).casefold()
        mod_sig = vpk_models.mod_fingerprint(path, skip_mods=skip_mods)
        state = (resolved_key, skip_mods, mod_sig)
        if self._vpk_catalog is not None and getattr(self, "_vpk_catalog_state", None) == state:
            return self._vpk_catalog
        catalog = vpk_models.load_catalog(path, skip_mods=skip_mods)
        self._vpk_catalog = catalog
        self._vpk_catalog_state = state
        self._vpk_catalog_error = ""
        self._ensure_pose_library_index()
        self._ensure_particle_catalog(path)
        cache = vpk_models.default_cache_dir()
        if not self._vpk_thumbs_warmed:
            queue = vpk_thumbnails.shared_queue(cache_dir=cache, vpk_path=catalog.vpk)
            queue.request(catalog.favorites())
            for light_type in vpk_thumbnails.LIGHT_TYPES:
                queue.submit_light(light_type)
            self._vpk_thumbs_warmed = True
        return catalog

    def _refresh_scene_mode(self):
        view = getattr(self, "scene_view", None)
        if view is None:
            return
        mode = "objects" if self.scene_mode.get() == "objects" else "weather"
        view.set_mode(mode)
        if mode == "objects":
            self._refresh_scene_catalog()
        self._refresh_objects()

    def _scene_mode_changed(self, mode):
        self._set_scene_mode(mode)

    def _set_scene_mode(self, mode):
        self.scene_mode.set("objects" if mode == "objects" else "weather")
        self._refresh_scene_mode()

    def _refresh_scene_catalog(self, *, select=None):
        view = getattr(self, "scene_view", None)
        if view is None:
            return
        from . import vpk_models
        try:
            catalog = self._ensure_vpk_catalog()
        except (OSError, ValueError) as exc:
            self._vpk_catalog_error = str(exc)
            view.refresh_catalog([], 0, str(exc))
            return
        source = view.catalog_source() if hasattr(view, "catalog_source") else "props"
        query = self.scene_object_search.get()
        if source == "characters":
            sub = view.character_subcategory() if hasattr(view, "character_subcategory") else "Heroes"
            rows = vpk_models.search_characters(catalog, query, sub, limit=200)
        else:
            category = self.scene_object_category.get()
            if category == "Characters":
                category = "All"
                self.scene_object_category.set("All")
            rows = [r for r in vpk_models.search(catalog, query, category, limit=None)
                    if r.category != "Characters"][:200]
        view.refresh_catalog(rows, len(catalog.rows))
        if select is not None:
            view.select_catalog(select)

    def _scene_catalog_changed(self):
        self._refresh_scene_catalog()

    def _scene_spawn_point(self):
        """A world point in front of the last saved camera, at its eye height."""
        keyframes = getattr(self.project, "keyframes", None) or ()
        if not keyframes:
            return [0.0, 0.0, 0.0], 0.0
        key = keyframes[-1]
        radians = math.radians(key.yaw)
        return ([key.x + math.cos(radians) * 240.0,
                 key.y + math.sin(radians) * 240.0, key.z], key.yaw)

    def _scene_after_change(self, message=None, *, merge_key=None):
        # A removed object takes its timeline tracks with it (same Undo step).
        from .editor_dispatch import _anim_prune
        _anim_prune(self)
        previous = getattr(self, "_history_edit_group", None)
        self._history_edit_group = merge_key
        try:
            self._mark_dirty()
        finally:
            self._history_edit_group = previous
        self._refresh_objects()
        self._push_scene_sandbox()
        if message:
            self.status_text.set(message)

    def _push_scene_sandbox(self):
        """Publish the placed list immediately (the poll also does this)."""
        from . import vpk_models
        if hasattr(self, "_ensure_pose_library_index"):
            self._ensure_pose_library_index()
        if hasattr(self, "_ensure_particle_catalog"):
            self._ensure_particle_catalog()
        active = self.scene_mode.get() == "objects"
        try:
            # The animation timeline travels with every publication: a
            # publication without it would clear DLYANM01 in the game.
            self.controller.set_native_scene_sandbox(
                list(self.project.objects), active=active, selected=self._scene_selected,
                cache_dir=str(vpk_models.default_cache_dir()),
                prewarmed=self._vpk_thumbs_warmed,
                anim=(getattr(self.project, "anim_timeline", None)
                      or dict(getattr(self, "_anim_idle", None) or {})),
                anim_playhead=float(getattr(self, "_anim_playhead", 0.0) or 0.0),
                anim_playhead_epoch=int(getattr(self, "_anim_playhead_epoch", 0) or 0) & 0xFFFFFFFF,
                anim_autokey=bool(getattr(self, "_anim_autokey_enabled", False)),
                cameras=self.project)
        except Exception:  # a closed or old bridge must not block the desktop edit
            LOG.debug("Scene sandbox publication skipped", exc_info=True)

    def _refresh_objects(self):
        view = getattr(self, "scene_view", None)
        if view is None or not hasattr(self, "scene_object_vars"):
            return
        objects = list(getattr(self.project, "objects", None) or [])
        if not -1 <= self._scene_selected < len(objects):
            self._scene_selected = -1
        self.scene_object_count.set(f"{len(objects)} / 64")
        view.refresh_objects(objects, self._scene_selected)
        workspace = getattr(self, "camera_curve_workspace", None)
        if workspace is not None:
            workspace.anim_changed()  # the Curves card's Move / Face graphs follow

    def _scene_select_object(self, index):
        objects = list(getattr(self.project, "objects", None) or [])
        if 0 <= index < len(objects):
            self._scene_selected = int(index)
        else:
            self._scene_selected = -1
        self._refresh_objects()
        self._push_scene_sandbox()

    def _scene_add_prop(self, model_id=None):
        from . import object_picker as picks, vpk_models
        def operation():
            catalog = self._ensure_vpk_catalog()
            if model_id is None:
                view = getattr(self, "scene_view", None)
                row = view.selected_catalog() if view is not None else None
                if row is None:
                    raise ValueError("Choose a stock model first")
            else:
                row = catalog.by_id(int(model_id))
            position, yaw = self._scene_spawn_point()
            self.project = picks.place_stock_prop(
                self.project, row.model, position, name=row.name,
                angles=[0.0, yaw, 0.0])
            self._scene_selected = len(self.project.objects) - 1
            self._scene_after_change(f"Placed {row.name}.")
        self._guard("Adding prop", operation)

    def _scene_add_light(self, label):
        from . import object_picker as picks
        from .vpk_thumbnails import LIGHT_LABELS
        def operation():
            if str(label) == "Plume":
                position, _yaw = self._scene_spawn_point()
                self.project = picks.place_plume(self.project, position)
                self._scene_selected = len(self.project.objects) - 1
                self._scene_after_change("Placed a volumetric plume.")
                return
            if str(label) == "Fog volume":
                position, _yaw = self._scene_spawn_point()
                self.project = picks.place_fog_volume(self.project, position)
                self._scene_selected = len(self.project.objects) - 1
                self._scene_after_change("Placed a localized fog volume.")
                return
            light_type = next((key for key, text in LIGHT_LABELS.items()
                               if text == str(label)), None)
            if light_type is None:
                raise ValueError("Choose a light type from the library")
            position, _yaw = self._scene_spawn_point()
            self.project = picks.place_light(self.project, light_type, position)
            self._scene_selected = len(self.project.objects) - 1
            self._scene_after_change(f"Placed a {LIGHT_LABELS[light_type]} light.")
        self._guard("Adding light", operation)

    def _scene_delete_object(self):
        from . import object_picker as picks
        def operation():
            if self._scene_selected < 0:
                raise ValueError("Choose a placed object first")
            self.project = picks.remove(self.project, self._scene_selected)
            self._scene_selected = picks.select(self.project, self._scene_selected)
            self._scene_after_change("Removed the placed object.")
        self._guard("Deleting object", operation)

    def _scene_duplicate_object(self):
        from . import object_picker as picks
        def operation():
            if self._scene_selected < 0:
                raise ValueError("Choose a placed object first")
            self.project = picks.duplicate(self.project, self._scene_selected)
            self._scene_selected = len(self.project.objects) - 1
            clone = self.project.objects[-1]
            self._scene_after_change(f"Duplicated {clone.name or 'the placed object'}.")
        self._guard("Duplicating object", operation)

    def _scene_clear_objects(self):
        from . import object_picker as picks
        def operation():
            count = len(getattr(self.project, "objects", None) or ())
            if not count:
                self.status_text.set("There are no placed objects to clear.")
                return
            self.project = picks.clear_objects(self.project)
            self._scene_selected = -1
            noun = "object" if count == 1 else "objects"
            self._scene_after_change(f"Cleared {count} placed {noun}.")
        self._guard("Clearing objects", operation)

    def _scene_confirm_clear(self):
        count = len(getattr(self.project, "objects", None) or ())
        if not count:
            return False
        noun = "object" if count == 1 else "objects"
        return bool(messagebox.askyesno(
            "Clear all placed objects?",
            f"Remove all {count} placed {noun} from this shot? Ctrl+Z restores them.",
            parent=self.root))

    def _scene_toggle_favorite(self, row=None):
        from . import vpk_models, vpk_thumbnails
        def operation():
            catalog = self._ensure_vpk_catalog()
            selected = row
            if selected is None:
                view = getattr(self, "scene_view", None)
                selected = view.selected_catalog() if view is not None else None
            if selected is None:
                raise ValueError("Choose a stock model first")
            cache = vpk_models.default_cache_dir()
            favorite = vpk_models.toggle_favorite(selected.model, cache_dir=cache)
            self._vpk_catalog = vpk_models.apply_user_favorites(catalog, cache)
            if favorite:
                vpk_thumbnails.shared_queue(cache_dir=cache, vpk_path=catalog.vpk).submit(
                    selected.model, selected.category)
            self._refresh_scene_catalog(select=selected.id)
            self._native_sandbox_bridge = None
            self._native_sandbox_cache = None
            self._push_scene_sandbox()
            self.status_text.set(
                f"{selected.name} is {'now a favorite' if favorite else 'no longer a favorite'}.")
        self._guard("Changing favorite", operation)

    def _scene_favorites_changed(self, row, _favorite=False):
        """A favorite toggled from the in-game drawer: follow it on this page."""
        if getattr(self, "scene_view", None) is None:
            return
        self._refresh_scene_catalog(select=getattr(row, "id", None))
        self._push_scene_sandbox()

    def _scene_camera_pose(self):
        """x, y, z, pitch, yaw, roll of the paused camera, else the last camera."""
        try:
            status = self.controller.status()
        except Exception:  # a stopped session still allows the saved-camera fallback
            status = {}
        if isinstance(status, dict) and status.get("paused_camera"):
            pose = status.get("applied_pose")
            if isinstance(pose, (list, tuple)) and len(pose) >= 6:
                values = [float(value) for value in pose[:6]]
                if all(math.isfinite(value) for value in values):
                    return values
        keys = list(getattr(self.project, "keyframes", None) or ())
        if keys:
            key = keys[-1]
            return [float(key.x), float(key.y), float(key.z),
                    float(key.pitch), float(key.yaw), float(key.roll)]
        raise ValueError("Pause the replay on a camera view before aiming from the camera")

    def _scene_aim_from_camera(self):
        from . import object_picker as picks
        from .editor_dispatch import _commit_edit, _shown_move_project
        def operation():
            if self._scene_selected < 0:
                raise ValueError("Choose a placed object first")
            index = self._scene_selected
            label = self.project.objects[index].name or "the placed object"
            pose = self._scene_camera_pose()
            base = _shown_move_project(self, self.project, index)
            candidate = picks.aim_from_camera(base, index, pose[:3], pose[3:6])
            _commit_edit(self, candidate, index, move=True)
            self._scene_after_change(f"Aimed {label} from the camera.")
        self._guard("Aiming object from camera", operation)

    def _scene_focus_camera(self):
        from . import object_picker as picks
        from .video_export import ACTIVE_STATES
        def operation():
            if self._scene_selected < 0:
                raise ValueError("Choose a placed object first")
            if (self.playing or getattr(self, "preview_attach", False)
                    or getattr(self.controller, "_follow_active", False) is True):
                raise ValueError("Pause the replay and detach the camera before focusing the camera.")
            status = self.controller.status()
            video = getattr(self, "video_export", None)
            recording = video.status().get("state") if video is not None else None
            if status.get("playing") or recording in ACTIVE_STATES:
                raise ValueError("Pause the replay and finish recording before focusing the camera.")
            item = self.project.objects[self._scene_selected]
            pose = picks.focus_pose(item)
            project = self.project
            try:
                shot_time = float(self.shot_time.get())
            except (tk.TclError, ValueError):
                shot_time = 0.0
            label = item.name or "the placed object"

            def complete(_frame):
                self.status_text.set(f"Camera focused on {label}.")
                self._publish_editor()

            if not self._submit("Focusing camera",
                                lambda: self.controller.focus_paused_camera(
                                    project, shot_time, pose), complete):
                return
        self._guard("Focusing camera", operation)

    def _scene_number(self, name, label, low=-1e9, high=1e9):
        try:
            value = float(self.scene_object_vars[name].get())
        except (tk.TclError, ValueError) as exc:
            raise ValueError(f"{label} must be a number") from exc
        if not math.isfinite(value) or not low <= value <= high:
            raise ValueError(f"{label} is outside the supported range")
        return value

    def _scene_key_object(self, field=None):
        """The Scene tab's \u25c6: toggle the selected object's move key (a light's
        look, softness included) at the Anim playhead, matching the native drawer."""
        from .editor_dispatch import _anim_of, _anim_playhead, _scene_anim_key
        def operation():
            if self._scene_selected < 0 or self._scene_selected >= len(self.project.objects):
                raise ValueError("Choose a placed object first")
            playhead = float(_anim_playhead(self))
            uid = int(getattr(self.project.objects[self._scene_selected], "uid", 0) or 0)
            moves = _anim_of(self).get("moves", ())
            nearest, existing = 0.02 + 1e-9, None
            for idx, key in enumerate(moves):
                if key.get("uid") != uid:
                    continue
                gap = abs(float(key.get("time_s", 0.0)) - playhead)
                if gap <= nearest:
                    nearest, existing = gap, idx
            if existing is not None:
                event = {"action": "scene_anim_move_key", "value": float(existing),
                         "pose": [3.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]}
            else:
                event = {"action": "scene_anim_move_key", "value": float(self._scene_selected),
                         "pose": [0.0, playhead, 0.0, 0.0, 0.0, 0.0, 0.0]}
            _scene_anim_key(self, event, self._push_scene_sandbox, "moves")
        self._guard("Keying object", operation)

    def _scene_object_changed(self, field):
        from . import object_picker as picks
        from .editor_dispatch import _commit_edit, _shown_move_project
        def operation():
            if self._scene_selected < 0:
                raise ValueError("Choose a placed object first")
            index = self._scene_selected
            item = self.project.objects[index]
            key_fields = ("transform", "color", "intensity", "radius", "inner_cone", "outer_cone",
                          "softness", "soft_reflection")
            base = _shown_move_project(self, self.project, index) if (
                field in key_fields or field == "flags") else self.project
            candidate = base
            visible_changed = False
            if field == "transform":
                candidate = picks.set_transform(
                    candidate, index,
                    position=[self._scene_number("pos_x", "Position X"),
                              self._scene_number("pos_y", "Position Y"),
                              self._scene_number("pos_z", "Position Z")],
                    angles=[self._scene_number("ang_pitch", "Pitch"),
                            self._scene_number("ang_yaw", "Yaw"),
                            self._scene_number("ang_roll", "Roll")],
                    scale=self._scene_number("scale", "Scale", 0.05, 20.0))
                name = self.scene_object_vars["name"].get()
                if str(name) != item.name:
                    candidate = picks.set_properties(candidate, index, name=str(name))
            elif field == "light_type":
                from .vpk_thumbnails import LIGHT_LABEL_TO_TYPE
                light_type = LIGHT_LABEL_TO_TYPE.get(str(self.scene_object_vars["light_type"].get()))
                if light_type is None:
                    raise ValueError("Choose a light type from the library")
                candidate = picks.set_properties(candidate, index, light_type=light_type)
            elif field == "flags":
                visible = bool(self.scene_object_vars["visible"].get())
                visible_changed = visible != bool(base.objects[index].visible)
                light_extras = {}
                if item.is_light:
                    for key in ("volumetric_fog", "attach_camera", "natural_falloff"):
                        var = self.scene_object_vars.get(key)
                        if var is not None:
                            light_extras[key] = bool(var.get())
                attach_changed = (
                    "attach_camera" in light_extras
                    and bool(base.objects[index].attach_camera) != light_extras["attach_camera"]
                )
                target_proj = candidate if (visible_changed or attach_changed) else self.project
                if attach_changed:
                    from .editor_dispatch import _live_camera_pose
                    cam = _live_camera_pose(self)
                    if cam is not None:
                        cam_pos, cam_ang = cam
                        src = target_proj.objects[index]
                        if light_extras["attach_camera"]:
                            new_pos, new_ang = picks.world_to_camera_local(
                                src.position, src.angles, cam_pos, cam_ang)
                        else:
                            new_pos, new_ang = picks.camera_local_to_world(
                                src.position, src.angles, cam_pos, cam_ang)
                        target_proj = picks.set_transform(
                            target_proj, index, position=new_pos, angles=new_ang)
                candidate = picks.set_properties(
                    target_proj, index,
                    visible=visible,
                    cast_shadows=bool(self.scene_object_vars["cast_shadows"].get()),
                    include_in_players=bool(self.scene_object_vars["include_in_players"].get()),
                    **light_extras)
            elif field == "color":
                candidate = picks.set_properties(
                    candidate, index,
                    color=[self._scene_number("color_r", "Red", 0.0, 1.0),
                           self._scene_number("color_g", "Green", 0.0, 1.0),
                           self._scene_number("color_b", "Blue", 0.0, 1.0)])
            elif field == "intensity":
                # A plume or fog volume's intensity is its density (0..4).
                value = self._scene_number("intensity", "Intensity", 0.0, 100.0)
                if item.is_plume or item.is_fog_volume:
                    from .object_model import PLUME_DENSITY_MAX
                    value = min(value, PLUME_DENSITY_MAX)
                candidate = picks.set_properties(candidate, index, intensity=value)
            elif field == "radius":
                value = self._scene_number("radius", "Radius", 16.0, 16384.0)
                if item.is_plume:
                    from .object_model import PLUME_RADIUS_MAX, PLUME_RADIUS_MIN
                    value = min(max(value, PLUME_RADIUS_MIN), PLUME_RADIUS_MAX)
                candidate = picks.set_properties(candidate, index, radius=value)
            elif field in ("inner_cone", "outer_cone"):
                if item.is_fog_volume:
                    from .fog_volumes import FOG_ASPECT_MAX, FOG_ASPECT_MIN
                    inner = self._scene_number("inner_cone", "Width Y ratio",
                                               FOG_ASPECT_MIN, FOG_ASPECT_MAX)
                    outer = self._scene_number("outer_cone", "Height Z ratio",
                                               FOG_ASPECT_MIN, FOG_ASPECT_MAX)
                else:
                    inner = self._scene_number("inner_cone", "Inner cone", 0.0, 89.0)
                    outer = self._scene_number("outer_cone", "Outer cone", 1.0, 89.5)
                    if item.is_plume:
                        # A plume has one cone (89.5 spreads every way).
                        from .object_model import PLUME_CONE_MIN
                        inner, outer = 0.0, max(outer, PLUME_CONE_MIN)
                candidate = picks.set_properties(candidate, index,
                                                 inner_cone=inner, outer_cone=outer)
            elif field == "softness":
                # A light's softness, plume's jet speed, or fog volume's edge falloff.
                if not (item.is_light or item.is_plume or item.is_fog_volume):
                    return
                percent = self._scene_number("softness", "Softness", 0.0, 100.0)
                candidate = picks.set_properties(
                    candidate, index, softness=round(percent / 100.0, 4) + 0.0)
            elif field == "soft_reflection":
                if not item.is_light or item.light_type in ("directional", "ortho"):
                    return
                shown = base.objects[index]
                from .object_model import SOFT_REFLECTION_INTENSITY_CAP, SOFT_REFLECTION_SOFTNESS
                changes = {"softness": SOFT_REFLECTION_SOFTNESS}
                if shown.intensity > SOFT_REFLECTION_INTENSITY_CAP:
                    changes["intensity"] = SOFT_REFLECTION_INTENSITY_CAP
                candidate = picks.set_properties(candidate, index, **changes)
            else:
                raise ValueError(f"Unsupported object edit: {field}")
            if candidate is base and candidate is self.project:
                return
            if candidate.objects[index] == self.project.objects[index] and not (
                    field in key_fields or visible_changed):
                return
            # One undo step per object/control gesture: a slider release or a
            # typed value after another commit of the same control coalesces.
            kind = {"inner_cone": "cone", "outer_cone": "cone"}.get(field, field)
            if field in key_fields or visible_changed:
                _commit_edit(self, candidate, index, move=True)
            else:
                self.project = candidate
            self._scene_after_change(
                merge_key=f"sandbox:{kind}:{int(getattr(item, 'uid', 0) or 0)}")
        self._guard("Editing object", operation)
        self._refresh_objects()

    def _scene_request_thumbnails(self, rows):
        from . import vpk_models, vpk_thumbnails
        catalog = self._vpk_catalog
        vpk_thumbnails.request_thumbnails(
            rows, cache_dir=vpk_models.default_cache_dir(),
            vpk_path=catalog.vpk if catalog is not None else None)

    def _scene_thumbnail_file(self, model, _category=""):
        from . import vpk_models, vpk_thumbnails
        path = vpk_thumbnails.thumbnail_path(str(model), vpk_models.default_cache_dir())
        try:
            return str(path) if path.stat().st_size > 8 else ""
        except OSError:
            return ""

    def _hero_tracks_window(self):
        """The open replay's hero track store, the shot's replay time window (s) and the
        replay itself: what the game fills while it plays that replay and draws tracks for.
        No replay: an empty path."""
        replay = self.demo_path.get().strip() if hasattr(self, "demo_path") else ""
        project = self.project
        start = project.start_tick / project.tick_rate
        end = start + max(float(project.duration), 0.0)
        if not replay:
            return ("", start, end, "")
        return (str(weather_model.hero_track_store(replay)), start, end, replay)

    def _show_trails_status(self):
        """The Scene page's tracks line: how much of the shot the replay's store has seen."""
        view = getattr(self, "scene_view", None)
        if view is None:
            return
        settings = self.project.weather
        store, start, end, _replay = self._hero_tracks_window()
        if not settings.hero_tracks:
            text = "Hero tracks: off for this shot."
        elif settings.preset not in weather_model.TRACK_PRESETS:
            text = "Hero tracks: shown in snow, sand, dust and ash."
        elif not store:
            text = "Hero tracks: open a replay to see them."
        else:
            from .replay_tracks import READER, replay_cells_file
            ranges = (weather_model.track_ranges(store) +
                      weather_model.track_ranges(replay_cells_file(_replay)))
            cover = weather_model.track_coverage(ranges, start, end)
            reading = READER.state(_replay).state == "reading"
            if cover >= 1.0:
                text = "Hero tracks: ready for this shot."
            elif reading:
                text = "Hero tracks: reading them from the replay…"
            elif cover <= 0.0:
                text = scene_page.TRAILS_NONE
            else:
                until = weather_model.track_covered_until(ranges, start) - start
                total = end - start
                if until > 0.05:
                    text = (f"Hero tracks: ready to {_clock(until)} of {_clock(total)}. "
                            "They fill in as the shot plays.")
                else:
                    text = (f"Hero tracks: ready for {int(cover * 100)}% of the shot. "
                            "They fill in as it plays.")
        if view.trails_status.get() != text:
            view.trails_status.set(text)

    def _warn_frozen_tracks(self):
        """A frozen take records one replay moment without playing the shot, so its tracks are
        those already kept for the replay. Say so when the shot has not been played through."""
        settings = self.project.weather
        store, start, end, _replay = self._hero_tracks_window()
        if not store or not settings.enabled or not settings.tracks_shown:
            return
        from .replay_tracks import replay_cells_file
        ranges = (weather_model.track_ranges(store) +
                  weather_model.track_ranges(replay_cells_file(_replay)))
        if weather_model.track_coverage(ranges, start, end) < 1.0:
            self._log("Hero tracks: this shot has not been played through yet, so a frozen take "
                      "shows only the tracks walked so far. Play the shot once for all of them.")

    def _tick_tracks_status(self):
        """Refresh the tracks line while Dolly runs (the game fills the store as it plays)."""
        if getattr(self, "closed", False):
            return
        try:
            self._show_trails_status()
        except Exception:  # a status line never stops the editor
            LOG.debug("Hero tracks status failed", exc_info=True)
        self.root.after(1500, self._tick_tracks_status)

    def _refresh_atmosphere(self):
        """Show the shot's sky and fog on the Scene page (an embedder without them skips it)."""
        if not hasattr(self, "atmosphere_values"):
            return
        settings = self.project.weather
        for name, variable in self.atmosphere_values.items():
            value = getattr(settings, name)
            variable.set(value * 100.0 if name == "fog_alpha" else value)
        self.fog_color_text.set(_hex_colour(settings.fog_color))
        self.sky_choice.set(skybox.SKY_LABELS[settings.sky])
        if settings.sky == skybox.SKY_CUSTOM:
            status = (f"Custom: {Path(settings.sky_path).name}" if settings.sky_path
                      else "Browse for a .png, .jpg or .hdr panorama.")
        elif skybox.is_stock(settings.sky):
            status = "Read from the game's files (cached on first use)."
        else:
            status = ""
        self.sky_status.set(status)

    def _apply_atmosphere(self, settings, message, merge_key=None):
        """One Undo step for a sky or fog change, sent to the game as the weather is."""
        settings.validate()
        current = self.project.weather
        if settings == current:
            return
        self.project = replace(self.project, weather=settings)
        previous = getattr(self, "_history_edit_group", None)
        self._history_edit_group = merge_key
        try:
            self._mark_dirty()
        finally:
            self._history_edit_group = previous
        from .editor_dispatch import prepare_sky
        prepare_sky(self, settings)
        self.controller.set_native_weather(settings, self.project.start_tick)
        if message:
            self.status_text.set(message)

    def _atmosphere_changed(self):
        """Apply the Sky and fog card's values to the shot."""
        def operation():
            current = self.project.weather
            values = {}
            for name, digits in ATMOSPHERE_SLIDERS.items():
                try:
                    number = float(self.atmosphere_values[name].get())
                except (tk.TclError, ValueError):
                    continue
                if name == "fog_alpha":
                    number /= 100.0
                if round(number, digits) != round(getattr(current, name), digits):
                    values[name] = round(number, digits)
            if values.get("fog_start", current.fog_start) >= values.get("fog_end", current.fog_end):
                if "fog_start" in values:
                    values["fog_end"] = min(weather_model.FOG_END_MAX, values["fog_start"] + 100.0)
                else:
                    values["fog_start"] = max(weather_model.FOG_START_MIN, values["fog_end"] - 100.0)
            sky = skybox.SKY_LABEL_TO_ID.get(self.sky_choice.get(), current.sky)
            settings = replace(current, sky=sky, **values)
            message = None
            if sky != current.sky:
                message = (f"Sky: {skybox.sky_label(sky)}." if sky != skybox.SKY_CUSTOM or settings.sky_path
                           else "Browse for a custom sky image.")
            self._apply_atmosphere(settings, message)
        self._guard("Sky and fog", operation)
        self._refresh_atmosphere()

    def _fog_color_pick(self):
        from tkinter import colorchooser

        def operation():
            current = self.project.weather
            chosen = colorchooser.askcolor(color=_hex_colour(current.fog_color), parent=self.root,
                                           title="Fog colour")
            if not chosen or chosen[0] is None:
                return
            colour = tuple(round(max(0.0, min(255.0, float(c))) / 255.0, 4) for c in chosen[0][:3])
            self._apply_atmosphere(replace(current, fog_color=colour), "Fog colour changed.")
        self._guard("Fog colour", operation)
        self._refresh_atmosphere()

    def _browse_custom_sky(self):
        """Kara asked for Custom image: the desktop file picker, brought in
        front of the game. Cancelling keeps the previous sky."""
        self._sky_dialog_pending = False
        if getattr(self, "_sky_dialog_open", False):
            return
        root = getattr(self, "root", None)
        wc = getattr(self, "window_chrome", None)
        frameless = wc is not None and wc.active
        topmost = None
        try:
            if root is not None:
                try:
                    if frameless:
                        ensure = getattr(wc, "ensure_restored", None)
                        if callable(ensure):
                            ensure()
                        elif wc.minimized():
                            wc.restore()
                    else:
                        topmost = bool(root.attributes("-topmost"))
                        root.deiconify()
                        root.attributes("-topmost", True)
                    root.lift()
                    root.focus_force()
                except (tk.TclError, AttributeError):
                    topmost = None
            self._sky_browse()
        finally:
            self._sky_dialog_pending = False
            if root is not None and topmost is not None:
                try:
                    root.attributes("-topmost", topmost)
                except (tk.TclError, AttributeError):
                    pass
                if wc is not None:
                    wc.restyle()

    def _browse_anim_audio(self):
        """The Anim dock's M menu (or File) asked for Import audio: the desktop
        file picker, brought in front of the game. Cancelling keeps the track."""
        self._anim_audio_dialog_pending = False
        if getattr(self, "_anim_audio_dialog_open", False):
            return
        root = getattr(self, "root", None)
        wc = getattr(self, "window_chrome", None)
        frameless = wc is not None and wc.active
        topmost = None
        try:
            if root is not None:
                try:
                    if frameless:
                        ensure = getattr(wc, "ensure_restored", None)
                        if callable(ensure):
                            ensure()
                        elif wc.minimized():
                            wc.restore()
                    else:
                        topmost = bool(root.attributes("-topmost"))
                        root.deiconify()
                        root.attributes("-topmost", True)
                    root.lift()
                    root.focus_force()
                except (tk.TclError, AttributeError):
                    topmost = None
            self._anim_audio_browse()
        finally:
            self._anim_audio_dialog_pending = False
            if root is not None and topmost is not None:
                try:
                    root.attributes("-topmost", topmost)
                except (tk.TclError, AttributeError):
                    pass
                if wc is not None:
                    wc.restyle()

    def _anim_audio_browse(self):
        from . import anim_audio
        from .editor_dispatch import anim_audio_ffmpeg, anim_audio_load_pcm, anim_audio_stop

        self._anim_audio_dialog_open = True
        try:
            path = _run_file_dialog(
                self, filedialog.askopenfilename,
                parent=self.root, title="Import Anim audio",
                filetypes=(("Audio", "*.wav *.mp3 *.ogg *.flac *.m4a *.aac *.opus"),
                           ("All files", "*.*")))
        finally:
            self._anim_audio_dialog_open = False
        if not path:
            self.status_text.set("Anim audio import cancelled; the track is unchanged.")
            return
        path = os.path.normpath(os.path.abspath(path))
        ffmpeg = anim_audio_ffmpeg(self)
        base = getattr(self.project, "anim_audio", None)

        def work():
            return anim_audio.load_track_studio(base, path, ffmpeg=ffmpeg)

        def done(loaded):
            from .editor_dispatch import _scene_changed
            track, pcm, rate, channels, wave_peaks, wave_rms = loaded
            anim_audio_stop(self)
            validated = anim_audio.validate(track)
            self.project = replace(self.project, anim_audio=validated)
            anim_audio_load_pcm(self, path, pcm, rate, channels=channels,
                                wave_peaks=wave_peaks, wave_rms=wave_rms)
            bpm = (validated or {}).get("bpm", 0.0)
            detail = f" · {bpm:.0f} BPM" if bpm else ""
            _scene_changed(self, lambda: editor_session.configure(self),
                           f"Anim audio: {Path(path).name}{detail}.")

        self._submit("Analyzing Anim audio", work, done)

    def _anim_set_playing(self, playing):
        """Start or pause the in-game Anim dock's playback (Face Capture's
        "Sync with Anim playback"): a new remote Play request the dock picks
        up from the DLYAUD01 block."""
        self._anim_remote_play_seq = (int(getattr(self, "_anim_remote_play_seq", 0) or 0) + 1)             & 0xFFFFFFFF
        self._anim_remote_play_want = bool(playing)
        self._anim_playing = bool(playing)
        try:
            editor_session.configure(self)
        except Exception:  # a closed or old bridge must not block the desktop
            LOG.debug("Anim playback request publication skipped", exc_info=True)
        return True

    def _close_anim_audio(self):
        player, self._anim_audio_player = getattr(self, "_anim_audio_player", None), None
        if player is not None:
            try:
                player.close()
            except Exception:
                LOG.debug("Anim audio player cleanup failed during shutdown", exc_info=True)
        module = sys.modules.get("dolly.anim_audio")
        shutdown = getattr(module, "shutdown_all_players", None) if module is not None else None
        if callable(shutdown):
            try:
                shutdown()
            except Exception:
                LOG.debug("Anim audio shutdown failed", exc_info=True)

    def _sky_browse(self):
        def operation():
            self._sky_dialog_open = True
            try:
                path = _run_file_dialog(
                    self, filedialog.askopenfilename,
                    parent=self.root, title="Custom sky image",
                    filetypes=(("Sky images", "*.png *.jpg *.jpeg *.hdr"), ("All files", "*.*")))
            finally:
                self._sky_dialog_open = False
            if not path:
                current = self.project.weather
                self.status_text.set(
                    f"Sky: {Path(current.sky_path).name}." if current.sky == skybox.SKY_CUSTOM
                    and current.sky_path else "Custom sky cancelled; the sky is unchanged.")
                return
            path = os.path.normpath(os.path.abspath(path))
            skybox.validate_custom_path(path)
            settings = replace(self.project.weather, sky=skybox.SKY_CUSTOM, sky_path=path)
            self._apply_atmosphere(settings, f"Sky: {Path(path).name}.")
        self._guard("Custom sky", operation)
        self._refresh_atmosphere()

    def _atmosphere_reset(self, sky=False):
        def operation():
            current = self.project.weather
            settings = current.with_sky_reset() if sky else current.with_fog_reset()
            self._apply_atmosphere(settings, "Sky reset to the map's own sky." if sky
                                   else "Fog layer reset.")
        self._guard("Sky and fog", operation)
        self._refresh_atmosphere()

    def _weather_changed(self):
        """Apply the Scene page's values to the shot and send them to the game."""
        def operation():
            current = self.project.weather
            preset = weather_model.WEATHER_LABEL_TO_ID.get(self.weather_preset.get(), current.preset)
            if preset != current.preset:
                # A new preset fills its own wind, gusts, coating and ceiling, as in game.
                settings = current.with_preset(preset)
            else:
                values = {}
                for name, digits in WEATHER_SLIDERS.items():
                    try:
                        number = float(self.weather_values[name].get())
                    except (tk.TclError, ValueError):
                        number = getattr(current, name)
                    # A value the slider did not move keeps its full precision (it may come from the game).
                    if round(number, digits) != round(getattr(current, name), digits):
                        values[name] = round(number, digits)
                quality = (weather_model.WEATHER_QUALITY_LABEL_TO_ID.get(
                               self.weather_quality.get(), current.quality)
                           if hasattr(self, "weather_quality") else current.quality)
                settings = replace(current, include_in_effects=bool(self.weather_include_effects.get()),
                                   hero_wakes=bool(self.weather_hero_wakes.get()),
                                   hero_tracks=bool(self.weather_hero_tracks.get()),
                                   quality=quality,
                                   lens_rain=bool(self.weather_lens_rain.get()), **values)
            settings.validate()
            if settings == current:
                return
            self.project = replace(self.project, weather=settings)
            self._mark_dirty()
            self.controller.set_native_weather(settings, self.project.start_tick)
            label = weather_model.preset_label(settings.preset)
            self.status_text.set(f"Weather: {label}." if settings.enabled else "Weather off for this shot.")
        self._guard("Weather", operation)
        # Refused (busy or playing) or not: the page shows what the shot holds.
        self._refresh_weather()

    def _show_fixed_values(self):
        self.fixed_dialog.deiconify()
        self.fixed_dialog.lift()

    def _operation_failure_kind(self):
        layered = getattr(self, "_base_capture", None) is not None
        if not layered:
            return "error"
        # Only run recording recovery when a capture actually engaged. A layered
        # run can fail in its preflight (for example the Players disk-space
        # check) before any recorder or replay work, and there is nothing to
        # recover then; doing so only delays the error and can confuse state.
        exporter = getattr(self, "video_export", None)
        controller = getattr(self, "controller", None)
        engaged = ((exporter is not None and exporter.status().get("state") in ACTIVE_STATES)
                   or (controller is not None and controller.status().get("playing"))
                   or (controller is not None
                       and getattr(controller, "_recording_replay", None) is not None))
        if engaged:
            self._recover_export_failure()
            return "export_error"
        self._clear_layer_pipeline()
        return "error"

    def _recover_game_config(self):
        def complete(restored):
            self._background_dialog(messagebox.showinfo, "Game configuration",
                f"Recovered or cleaned {len(restored)} session(s)." if restored else
                "No pending recovery or temporary-folder cleanup is needed.")
        # recover_pending verifies that Deadlock is closed and retains any
        # conflicting user/Steam changes. The usual worker owns this action.
        self._submit("Recovering game configuration", recover_pending, complete)

    def _submit(self, label, function, callback=None, *, allow_during_picker=False):
        return self.operations.submit(
            label, function, callback,
            blocked=bool(getattr(self, "_bone_picker_context", None)) and not allow_during_picker,
            started=lambda name: self.busy_text.set(name + "\u2026"),
            rejected=lambda message: self.status_text.set(message),
        )

    def _enqueue_log(self, *parts):
        self.operations.enqueue_log(*parts)

    def _log(self, text):
        # An idle callback can report a startup error before the activity-log
        # window exists (for example when the window manager processes idle
        # work while a Toplevel is being created). Preserve it until then.
        if not hasattr(self, "log_widget"):
            if not hasattr(self, "_early_log"):
                self._early_log = []
            self._early_log.append(text)
            return
        self.log_widget.configure(state="normal")
        self.log_widget.insert("end", str(text).rstrip() + "\n")
        if int(self.log_widget.index("end-1c").split(".")[0]) > 1200:
            self.log_widget.delete("1.0", "200.0")
        self.log_widget.see("end")
        self.log_widget.configure(state="disabled")

    def _poll(self):
        if self.closed:
            return
        try:
            self._poll_once()
        except Exception:
            LOG.exception("Dolly's interface poll failed; the window will keep updating.")
        finally:
            if not self.closed:
                self.root.after(self._poll_delay(), self._poll)

    def _poll_delay(self):
        """Poll fast while live editing or a session is active."""
        if time.monotonic() < getattr(self, "_editor_active_until", 0.0):
            return 20
        session = getattr(self, "collab_session", None)
        if session is not None and session.active:
            return 33   # Stage Collab presence and remote edits at up to 30 Hz
        if (getattr(self, "playing", False) or getattr(self, "busy", False)
                or getattr(self, "startup_cancel", None) is not None
                or getattr(self, "_poll_connected", False)):
            return 100
        return 250

    def _adopt_demo_fx_filter(self):
        """An untitled, clean, keyless shot with the default FX filter adopts the
        open replay's remembered filter (no dirty mark, no Undo step)."""
        controller = self.controller
        status_fn = getattr(controller, "demo_workspace_status", None)
        get_fx = getattr(controller, "demo_workspace_fx_filter", None)
        if not callable(status_fn) or not callable(get_fx):
            return False
        try:
            status = status_fn()
        except Exception:  # noqa: BLE001 - adoption is a convenience only
            return False
        key = status.get("key") if status.get("available") else None
        if key is None:
            self._fx_adopted_key = None
            return False
        if key == getattr(self, "_fx_adopted_key", None):
            return False
        self._fx_adopted_key = key
        from .fx_filter import FX_FILTER_DEFAULT
        project = self.project
        fx = get_fx()
        if (fx is None or fx == FX_FILTER_DEFAULT or self.file_path is not None or self.dirty
                or project.keyframes or getattr(project, "fx_filter", FX_FILTER_DEFAULT) != FX_FILTER_DEFAULT):
            return False
        self.project = replace(project, fx_filter=fx)
        history = getattr(self, "shot_history", None)
        if history is not None:
            history.reset(self.project)
        return True

    def _poll_once(self):
        if self.closed:
            return
        self._poll_collab()
        self._refresh_fast_replay_panel()
        for kind, label, payload in self.operations.pending_events():
            if kind == "capture_hotkey":
                self._handle_capture_hotkey(payload)
            elif kind == "log":
                self._log(payload)
            elif kind in ("error", "export_error"):
                self.busy = False
                self.busy_text.set("")
                if getattr(self, "_closing", False) and label in CLOSE_STEPS:
                    # The user asked to close Dolly and a teardown step (such as
                    # Stop) failed, often because the game was already closed
                    # from its own window. Still run the file-level close and
                    # exit rather than leaving the window open behind an error.
                    LOG.warning("Close-time failure; finishing the close anyway: %s", payload)
                    self._log(f"{label}: {payload}")
                    self._close_after_failure()
                    return
                if kind == "export_error":
                    self._clear_layer_pipeline()
                cancelled = (self.startup_cancel is not None and self.startup_cancel.is_set()
                             and getattr(self, "_startup_crash_cancel", None) is not self.startup_cancel)
                if self.startup_cancel is not None:
                    self.startup_cancel = None
                    self.startup_bar.stop()
                    self.startup_progress.set("Startup cancelled." if cancelled else str(payload))
                if cancelled:
                    self.status_text.set("Startup cancelled. You can choose a replay and try again.")
                    self._log(str(payload))
                elif isinstance(payload, GameinfoConflict):
                    self._ask_gameinfo_conflict(payload)
                else:
                    self._report_operation_error(label, payload)
            elif kind == "done":
                self.busy = False
                self.busy_text.set("")
                result, callback = payload
                self.status_text.set(label + " complete.")
                if callback:
                    try:
                        callback(result)
                    except Exception as exc:
                        self._error(label, exc)
                if self.closed:
                    return
        try:
            status = self.controller.status()
            self._handle_game_exit(status)
            self.playing = bool(status.get("playing"))
            self._adopt_demo_fx_filter()
            self._sync_export_loop_range()
            was_connected = bool(getattr(self, "_poll_connected", False))
            connected = bool(status.get("connected"))
            self._poll_connected = connected
            if connected and not self.busy:
                sync_pause = getattr(self.controller, "sync_external_replay_pause", None)
                if callable(sync_pause):
                    try:
                        sync_pause()
                    except Exception:  # noqa: BLE001 - external sync must never break GUI poll
                        LOG.debug("External replay pause sync failed", exc_info=True)
            if was_connected and not connected:
                from .editor_dispatch import anim_audio_stop
                anim_audio_stop(self)
                self._fx_solo = ""
            stage = str(status.get("startup_stage", "not_launched"))
            stage_labels = {
                "not_launched": "Game not launched",
                "waiting_hideout": "Waiting for hideout",
                "waiting_preload_intro": "Preparing Deadlock intro",
                "waiting_game_screen": "Dismiss the game screen, then check startup again",
                "preload_unavailable": "Deadlock intro/preload not detected",
                "waiting_replay_camera": "Waiting for replay intro camera",
                "preloading": "Preloading map and shaders",
                "preload_ready": "Preload complete — opening replay",
                "waiting_console": "Connecting to Deadlock",
                "initializing_unlocker": "Preparing camera commands",
                "checking_camera": "Checking camera support",
                "entering_editor": "Starting paused editor",
                "editing_ready": "Paused editor ready",
                "connected": "Connected — initialize in hideout",
                "unlocker_ready": "Unlocker ready — load replay",
                "loading_replay": "Replay requested — wait for loading",
                "loading_stage": "Loading stage map",
                "recovering_replay": "Preparing replay",
                "cancelled": "Replay preparation cancelled",
                "replay_ready": "Replay ready",
                "stage_ready": "Stage ready",
                "failed": "Session needs attention",
                "game_closed": "Game closed",
            }
            session_label = stage_labels.get(stage, "Game connected" if connected else "Game not connected")
            if not connected and stage in ("connected", "unlocker_ready", "loading_replay", "loading_stage",
                                           "replay_ready", "stage_ready", "editing_ready"):
                session_label = "Disconnected — reconnect to continue"
            _set_var(self.session_text, "Playing camera path" if self.playing else session_label)
            if self.startup_cancel is not None and not self.startup_cancel.is_set():
                _set_var(self.startup_progress, str(status.get("message") or session_label))
            _set_widget_state(self.play_replay_button,
                              "normal" if not self.busy and not self.playing else "disabled")
            view = getattr(self, "library_view", None)
            play_text = ("Check startup again" if stage == "waiting_game_screen"
                         else view.start_title() if view is not None else "Open replay in Dolly")
            if getattr(self, "_last_play_replay_text", None) != play_text:
                self.play_replay_button.configure(text=play_text)
                self._last_play_replay_text = play_text
            _set_widget_state(self.cancel_startup_button,
                              "normal" if self.startup_cancel is not None
                              and not self.startup_cancel.is_set() else "disabled")
            unlocker_ready = bool(status.get("unlocker_ready"))
            available = not self.busy and not self.playing
            _set_widget_state(self.speed_combo, "normal" if available else "disabled")
            _set_widget_state(self.rate_combo, "readonly" if available else "disabled")
            running = bool(status.get("game_running"))
            driver_state = "disabled" if running or self.busy else "readonly"
            _set_widget_state(self.camera_driver_combo, driver_state)
            home_driver_combo = getattr(self, "home_camera_driver_combo", None)
            if home_driver_combo is not None:
                _set_widget_state(home_driver_combo, driver_state)
            if view is not None:
                # Replay | Stage and the map follow the driver: fixed while a game runs.
                view.set_mode_enabled(not running and not self.busy)
            on_stage = running and bool(status.get("stage_map"))
            native = status.get("camera_backend") == "native" if running else self.camera_driver.get() == "Native (experimental)"
            self._set_driver_indicator(status.get("camera_backend"), running)
            _set_widget_state(self.smoothing_combo, "disabled" if native or self.playing else "readonly")
            if native and getattr(self, "_smoothing_packed", False):
                self.smoothing_row.pack_forget()
                self._smoothing_packed = False
            elif not native and not getattr(self, "_smoothing_packed", False):
                # Back in its place in Playback options: 10 px below the row above it.
                self.smoothing_row.pack(fill="x", pady=(self._px(10), 0))
                self._smoothing_packed = True
            if hasattr(self, "camera_curve_workspace"):
                recording = self.video_export.status().get("state") if self.video_export is not None else None
                self.camera_curve_workspace.set_enabled(available and recording not in ACTIVE_STATES
                    and not getattr(self, "_layer_queue", None) and not getattr(self, "_active_layer_take", None)
                    and not getattr(self, "_bone_picker_context", None) and not getattr(self, "preview_attach", False))
            else:
                self.aspect_curve.set_enabled(available)
                if hasattr(self, "rotation_curve"):
                    self.rotation_curve.set_enabled(available)
                if hasattr(self, "position_curve"):
                    self.position_curve.set_enabled(available)
            startup_buttons = (
                (self.launch_button, available),
                (self.connect_button, available and not connected and stage not in ("not_launched", "game_closed")),
                (self.initialize_button, available and connected and not unlocker_ready),
                (self.load_replay_button, available and connected and unlocker_ready and stage != "loading_replay"
                 and not on_stage),
                (self.probe_button, available and connected and unlocker_ready and stage in ("loading_replay", "replay_ready", "failed", "cancelled")),
                (self.disconnect_button, not self.busy and connected),
            )
            for button, enabled in startup_buttons:
                _set_widget_state(button, "normal" if enabled else "disabled")
            capture_available = available and connected and stage in ("replay_ready", "editing_ready")
            for button in self.capture_buttons:
                _set_widget_state(button, "normal" if capture_available else "disabled")
            # A stage has no replay timeline: Seek replay stays off while one runs.
            seek_button = getattr(self, "seek_button", None)
            if seek_button is not None:
                _set_widget_state(seek_button, "disabled" if on_stage else "normal")
            debug_combo = getattr(self, "debug_view_combo", None)
            if debug_combo is not None:
                recording = self.video_export.status().get("state") if self.video_export is not None else None
                debug_available = (capture_available and recording not in ACTIVE_STATES
                                   and not getattr(self, "_layer_queue", None)
                                   and not getattr(self, "_active_layer_take", None)
                                   and getattr(self, "_blender_cancel", None) is None)
                _set_widget_state(debug_combo, "readonly" if debug_available else "disabled")
                if not self.busy:
                    self._sync_debug_view_from_status(status)
            message = str(status.get("message") or "")
            mode = getattr(self, "session_mode", None)
            if message == IDLE_REPLAY_HINT and mode is not None and mode.get() == "stage":
                message = IDLE_STAGE_HINT   # nothing launched yet: name what START opens
            if message and message != self._last_controller_message:
                self._last_controller_message = message
                self.status_text.set(message)
            if not self.busy:
                tick = status.get("tick")
                _set_var(self.busy_text, f"Replay tick {int(tick):,}" if tick is not None else "")
            if self.playing and not self.dragging:
                self._set_time(float(status.get("time", self.shot_time.get())))
        except Exception as exc:
            self._log("Status unavailable: " + str(exc))
        else:
            try:
                self._refresh_video(status)
                self._refresh_discord_presence(status)
                self._last_video_poll_error = None
            except (RuntimeError, ValueError, TypeError, OSError) as exc:
                message = "Media status unavailable: " + str(exc)
                self.video_status_text.set(message)
                if getattr(self, "_last_video_poll_error", None) != message:
                    self._last_video_poll_error = message
                    self._log(message)
            self._check_paused_memory(status)
        self._refresh_renderer_pressure()
        try:
            editor_session.poll(self)
            capture_state = "disabled" if self.native_editor_active else "normal"
            for checkbox in getattr(self, "capture_hotkey_checkboxes", ()):
                _set_widget_state(checkbox, capture_state)
            if self.native_editor_active:
                binding = self.app_settings.action_bindings.get("capture")
                _set_var(self.hotkey_enabled, binding is not None)
                _set_var(self.hotkey_label, "Native capture · " + (binding.label if binding else "Unbound"))
            else:
                _set_var(self.hotkey_label, self._capture_binding_label())
        except Exception as exc:
            self._log("Editor connection unavailable: " + str(exc))
        if getattr(self, "_dropped_logs", 0):
            dropped, self._dropped_logs = self._dropped_logs, 0
            self._log(f"Interface log backlog dropped {dropped} line(s) to stay responsive.")
        self._check_capture_listener()

    def _check_paused_memory(self, status):
        """Warn once when the paused engine keeps committing memory.

        The first user's pause-time OOM reproduced on every camera backend, so
        this is a read-only early warning, never an automatic action. It only
        reads counters for the PID Dolly launched and owns.
        """
        watch = getattr(self, "_memory_watch", None)
        if watch is None:
            return
        getter = getattr(self.controller, "game_pid", None)
        pid = getter() if callable(getter) else None
        paused = (bool(status.get("game_running")) and not status.get("playing")
                  and status.get("tick") is not None)
        warning = watch.observe(pid, paused=paused, tick=status.get("tick"))
        if warning:
            self._log(warning)
            self.status_text.set(warning)

    def _refresh_renderer_pressure(self):
        """Warn before the engine's DX11 buffer queue hits its fatal capacity.

        The native overlay reacts on its own by pausing in-game drawing; this
        only surfaces a human-readable message so a silent crash becomes a
        recoverable warning.
        """
        controller = getattr(self, "controller", None)
        getter = getattr(controller, "_native_bridge", None)
        if not callable(getter):
            return
        bridge = getter()
        latest = getattr(bridge, "latest_graphics", None)
        if bridge is None or not callable(latest):
            return
        try:
            sample = latest() or {}
        except (RuntimeError, ValueError, TypeError, OSError):
            return
        pending = sample.get("pending_count")
        if not isinstance(pending, int) or pending < 20000:
            return
        capacity = sample.get("capacity")
        capacity = capacity if isinstance(capacity, int) and capacity > 0 else 32767
        self.status_text.set(
            f"Renderer buffer queue near capacity ({pending:,}/{capacity:,}). "
            "Dolly paused its in-game drawing; stop replay skipping or playback to recover.")

    def _handle_game_exit(self, status):
        session = getattr(self.controller,'_session',None)
        if status.get('game_running'):
            self._last_game_session = session
            return
        if session is None or getattr(self,'_last_game_session',None) is not session:
            return
        if getattr(self,'_game_exit_shown',None) is not session:
            self._game_exit_shown = session
            self.playing = False
            self.preview_attach = False
            self._bone_picker_context = None
            editor_session.cancel_snap(self, None)
            self.native_editor_active = False
            self._native_editor_bridge = self._native_visualization_bridge = None
            self._native_visualization_cache = None
            if hasattr(self, "debug_view"):
                _set_var(self.debug_view, debug_view_label(DEBUG_VIEW_DEFAULT))
            # If Deadlock exits while a multi-pass layered export is queued
            # (e.g., while a Players encode is finishing), drop any remaining
            # game-capture passes so completing the encode does not try to
            # launch a new layer pass against a closed game.
            if (getattr(self, "_layer_queue", None) or getattr(self, "_active_layer_take", None)
                    or getattr(self, "_pending_combine", None)):
                had_pending = bool(getattr(self, "_layer_queue", None))
                self._layer_queue = []
                self._active_layer_take = None
                self._pending_combine = None
                self._pending_auto_play = False
                self._auto_finish_layered = False
                if had_pending:
                    self._log("Deadlock closed before the remaining layer passes ran.")
            wc = getattr(self, 'window_chrome', None)
            if wc is not None and wc.active:
                minimized = wc.minimized()
            else:
                try:
                    minimized = self.root.state() == 'iconic'
                except (tk.TclError, AttributeError):
                    minimized = False
            if minimized:
                self._restore_from_taskbar()
            if self.startup_cancel is not None:
                if status.get('startup_stage') == 'failed':
                    # A crash ends this startup; its error is not a user cancel.
                    self._startup_crash_cancel = self.startup_cancel
                self.startup_cancel.set()
            self.root.after_idle(lambda: self._offer_session_graphics(session))
        # Marked done only on success: a failed cleanup (the camera worker was
        # still stopping) is resubmitted by a later poll, a bounded number of times.
        tries = getattr(self,'_game_exit_cleanup_tries',None)
        tried = tries[1] if tries is not None and tries[0] is session else 0
        if (not self.busy and getattr(self,'_game_exit_cleanup',None) is not session
                and tried < GAME_EXIT_CLEANUP_ATTEMPTS):
            if getattr(self,'_base_capture',None) is not None:
                self._clear_layer_pipeline()
            def cleaned(_result):
                self._game_exit_cleanup = session
            if self._submit('Clearing closed game session',self.controller.recover_dead_session,cleaned):
                self._game_exit_cleanup_tries = (session, tried + 1)

    def _offer_session_graphics(self, session):
        """Offer to keep graphics the user changed in-game during this session.

        Only Dolly's own session files are read and only the Dolly profile
        library is written; normal Deadlock settings are never touched.
        """
        from . import editing_session, graphics_profiles
        if self.closed:
            return
        try:
            found = editing_session.session_graphics(session.session_dir)
        except (AttributeError, OSError, ValueError, graphics_profiles.LaunchError):
            return
        if not found:
            return
        if getattr(self, "_error_dialog_open", False):
            # One dialog at a time (see _error); offer again once it is closed.
            self.root.after(1000, lambda: self._offer_session_graphics(session))
            return
        changed = "\n".join(f"{graphics_profiles.FIELD_LABELS[key]}: {value}"
                            for key, value in sorted(found["changes"].items()))
        profile = found["profile"]
        failure = None
        self._error_dialog_open = True
        try:
            if profile:
                save = messagebox.askchoice(
                    "Save graphics changes?",
                    f"You changed graphics in this Dolly session:\n{changed}\n\n"
                    f"Save them to your Dolly profile \"{profile['name']}\"? "
                    "Your normal Deadlock settings are not affected.",
                    f"Save to {profile['name']}", "Don't save", parent=self.root)
                if not save:
                    return
                editing_session.save_session_graphics(session.session_dir, profile_id=profile["id"])
                message = f"Saved this session's graphics to \"{profile['name']}\"."
            else:
                save = messagebox.askchoice(
                    "Save graphics changes?",
                    f"You changed graphics in this Dolly session:\n{changed}\n\n"
                    "Save them as a Dolly profile for future replays? "
                    "Your normal Deadlock settings are not affected.",
                    "Save as a profile", "Don't save", parent=self.root)
                if not save:
                    return
                name = simpledialog.askstring("Save graphics profile", "Profile name (for example, Recording):",
                                              parent=self.root)
                if not name or not name.strip():
                    return
                saved = editing_session.save_session_graphics(session.session_dir, name=name)
                message = f"Saved this session's graphics as \"{saved['name']}\" and selected it for the next replay."
        except (OSError, ValueError, graphics_profiles.LaunchError) as exc:
            failure = exc
        finally:
            self._error_dialog_open = False
        if failure is not None:
            self._error("Graphics profiles", failure)
            return
        panel = getattr(self, "graphics_profiles", None)
        if panel is not None:
            try:
                panel.refresh()
            except (OSError, ValueError, graphics_profiles.LaunchError):
                pass
        self.status_text.set(message)

    def _restore_from_taskbar(self):
        """Bring the minimized window back, activated as a click on its taskbar button does.

        USER-ADDITIONS UPDATE 20: Tk still treats Dolly's frameless window as override-redirect
        and would show it without activating it, so Windows restores it
        (:meth:`.window_chrome.WindowChrome.restore`); a window with the native frame deiconifies.
        """
        window = getattr(self, "window_chrome", None)
        if window is not None and window.active:
            window.restore()
        else:
            self.root.deiconify()

    def _set_driver_indicator(self, backend, running):
        """Show the camera driver actually in use, live once a session runs."""
        indicator = getattr(self, "driver_indicator", None)
        if indicator is None:
            return
        driver = getattr(self, "camera_driver", None)
        selected = driver.get() if driver is not None else "Native (experimental)"
        if running and backend in ("native", "console"):
            active = backend
        else:
            active = "native" if selected == "Native (experimental)" else "console"
        if active == "native":
            _set_var(indicator, "DRIVER · NATIVE")
            style = "Pill.TLabel"
        else:
            _set_var(indicator, "DRIVER · CONSOLE LEGACY")
            style = "PillConsole.TLabel"
        label = getattr(self, "driver_indicator_label", None)
        if label is not None and label.cget("style") != style:
            label.configure(style=style)

    def _report_operation_error(self, title, exc):
        """Deadlock's missing intro/preload gets an actionable manual load.

        Only one error dialog is allowed at a time. The native dialog runs a
        nested Tk wait, so the interface poll keeps firing while it is open;
        without this guard a burst of failures (for example a Native DOF failure
        on every slider move) would stack modal dialogs and leave the window
        disabled behind them, forcing a hard close.
        """
        if isinstance(exc, StartupAcknowledgementRequired) and not self.closed:
            # The user handles the stock game screen. This action must never
            # substitute the explicit unverified replay load for normal checks.
            self.status_text.set(str(exc))
            self.startup_progress.set(str(exc))
            self._log(f"{title}: {exc}")
        elif isinstance(exc, PreloadUnavailableError) and not self.closed:
            self._error(title, exc, offer_unverified_replay=True)
        elif _offer_fixed_step(self, title, exc):
            pass
        else:
            self._error(title, exc)

    def _offer_unverified_replay(self, title, exc):
        text = str(exc) or type(exc).__name__
        self.status_text.set(text[:240])
        self._log(f"{title}: {text}")
        if messagebox.askyesno("Deadlock intro/preload not detected",
                               text + "\n\nLoad the selected replay now without the preload check?",
                               parent=self.root):
            self._load_replay()

    def _error(self, title, exc, *, offer_unverified_replay=False):
        """Show one error dialog at a time; further errors are logged only.

        Every error path funnels through here, so two modal dialogs can never
        stack. The native dialog disables the owner window while it is open; if a
        second dialog ran at the same time, the two enable/disable cycles could
        interleave and leave the main window permanently disabled (which reads as
        an unclickable, "not responding" Dolly). The dialog is also topmost, so
        it stays visible over a fullscreen game. When one is already open, or
        Dolly is closing, the message is only logged and shown in the status.
        """
        text = str(exc) or type(exc).__name__
        # Remembered first, so the footer status trace already sees an error.
        self._status_error_text = text[:240]
        self.status_text.set(text[:240])
        self._log(f"{title}: {text}")
        if self.closed:
            return
        if getattr(self, "_error_dialog_open", False):
            return
        if getattr(self, "native_editor_active", False) is True and not offer_unverified_replay:
            # The in-game editor is up: a modal dialog would open behind the
            # fullscreen game and block Tk (and with it the in-game UI). The
            # status line, which the game shows, carries the message instead.
            return
        self._error_dialog_open = True
        try:
            if offer_unverified_replay:
                self._offer_unverified_replay(title, exc)
            else:
                dialogs.show_error(self.root, title, text)
        finally:
            self._error_dialog_open = False

    def _background_dialog(self, show, title, message, *, retry=True):
        """Show a dialog for a result that arrived in the background.

        Same rule as _error: one dialog at a time, none after close. If another
        is open the notice waits for it (``retry``) or is skipped, returning None.
        """
        if self.closed:
            return None
        if getattr(self, "_error_dialog_open", False):
            if retry:
                self.root.after(1000, lambda: self._background_dialog(show, title, message))
            return None
        self._error_dialog_open = True
        try:
            return show(title, message, parent=self.root)
        finally:
            self._error_dialog_open = False

    def _guard(self, title, function):
        if self.busy or self.playing:
            self.status_text.set("Stop path playback and finish the current operation before editing the shot.")
            return None
        try:
            return function()
        except Exception as exc:
            self._error(title, exc)
            return None

    def _startup_scanned(self, result):
        path, recovery = result
        self._discovered(path)
        if isinstance(recovery, GameinfoConflict):
            self._ask_gameinfo_conflict(recovery)
        elif isinstance(recovery, Exception):
            self._log(f"Game configuration recovery needs attention: {recovery}")
        elif recovery:
            self._log(f"Restored the game configuration from {len(recovery)} unfinished Dolly session(s).")

    def _ask_gameinfo_conflict(self, conflict):
        """The user's explicit choice; Dolly never overwrites outside changes itself."""
        if self.closed:
            return
        if getattr(self, "_error_dialog_open", False):
            # One dialog at a time (see _error). Nothing was changed; the same
            # question comes back before the next launch.
            self.status_text.set("Deadlock's gameinfo.gi was changed outside Dolly. Dolly will ask what to do before the next launch.")
            self._log("Game configuration choice postponed: another dialog is open.")
            return
        self._error_dialog_open = True
        try:
            choice = messagebox.askchoice(
                "Game configuration changed",
                "Something changed Deadlock's gameinfo.gi while Dolly's version was in place "
                "(for example a mod manager or a Steam file check). Dolly did not overwrite it.\n\n"
                f"Current file: {conflict.target}\nYour original, saved by Dolly: {conflict.backup}\n\n"
                "Put your original back, or keep the current file?",
                "Put my original back", "Keep the current file", parent=self.root)
        finally:
            self._error_dialog_open = False
        if choice is None:
            self.status_text.set("Game configuration left unchanged. Dolly will ask again before the next launch.")
            return

        def complete(_restored):
            self.status_text.set("Original gameinfo.gi restored." if choice
                                 else "Kept the current gameinfo.gi.")

        self._submit("Resolving game configuration",
                     lambda: resolve_gameinfo_conflict(conflict.session_dir, keep_current=not choice),
                     complete)

    def _discovered(self, path):
        if path and not self.game_path.get():
            self.game_path.set(str(path))
        if self.game_path.get() and not self.replay_folder.get():
            self.replay_folder.set(str(find_replay_folder(self.game_path.get())))
        self._request_display_fonts()
        self.status_text.set("Choose a replay and press START to begin.")
        if self.replay_folder.get() and Path(self.replay_folder.get()).is_dir():
            self._refresh_replays()

    def _browse_game(self):
        path = _run_file_dialog(self, filedialog.askopenfilename, parent=self.root, title="Find Deadlock executable", filetypes=(("Deadlock executable", "*.exe"), ("All files", "*.*")))
        if path:
            self.game_path.set(path)
            self.replay_folder.set(str(find_replay_folder(path)))
            if Path(self.replay_folder.get()).is_dir():
                self._refresh_replays()

    def _browse_demo(self):
        path = _run_file_dialog(self, filedialog.askopenfilename, parent=self.root, title="Choose local replay", filetypes=(("Deadlock replay", "*.dem"),))
        if path:
            self.demo_path.set(path)
            self.replay_folder.set(str(Path(path).parent))

    def _repair_selected_replay(self):
        """Offer an experimental repair as a new file; leave the source alone."""
        if self.busy:
            self.status_text.set("Please wait for the current operation to finish.")
            return
        selected = self.demo_path.get().strip()
        if not selected:
            self._error("Replay repair", ValueError("Choose a replay to repair first."))
            return
        source = Path(selected)
        destination = _run_file_dialog(
            self, filedialog.asksaveasfilename,
            parent=self.root, title="Save experimental repaired replay",
            initialdir=str(source.parent), initialfile=source.stem + "-repaired.dem",
            defaultextension=".dem", filetypes=(("Deadlock replay", "*.dem"),))
        if not destination:
            return
        from .replay_repair import repair_replay

        def finished(path):
            self.status_text.set("Replay copy saved. Select it to try it in Deadlock.")
            self._background_dialog(
                messagebox.showinfo, "Replay copy saved",
                "The experimental copy was saved to:\n" + str(path) +
                "\n\nThe original replay was not changed. Open the copy to test whether it plays.")

        self._submit("Repairing replay", lambda: repair_replay(source, Path(destination)), finished)

    def _launch(self):
        game, demo = self.game_path.get().strip(), self.demo_path.get().strip()
        if not game or not demo:
            self._error("Choose game and replay", ValueError("Select the Deadlock executable and a local .dem replay first."))
            return
        from .lite_mode import launch_options_for_mode
        try:
            options = launch_options_for_mode(self.launch_options.get().strip(), False)
            parse_launch_options(options)
        except ValueError as exc:
            self._error("Launch options", exc)
            return
        protocol = "vconsole" if self.protocol.get() == "VConsole" else "netcon"
        native = self.camera_driver.get() == "Native (experimental)"
        from .graphics_profiles_ui import launch_options as graphics_launch_options
        try:
            graphics_options = graphics_launch_options(self)
        except (OSError, ValueError, RuntimeError) as exc:
            self._error("Graphics profiles", exc)
            return
        mod_options = self._mod_launch_options()
        self._submit("Launching hideout", lambda: self.controller.launch(game, demo, protocol=protocol, native=native,
                     launch_options=options, **mod_options, **graphics_options), self._session_result)

    def _mod_launch_options(self):
        mod_options = {"allow_mod_overrides": True} if self.allow_mod_overrides.get() else {}
        skip = getattr(self, "skip_game_mods", None)
        if skip is not None and skip.get():
            mod_options["skip_game_mods"] = True
        classic = getattr(self, "classic_map_no_snow", None)
        if classic is not None and classic.get():
            mod_options["classic_map_no_snow"] = True
        if getattr(self.app_settings, "nvidia_dlss", False):
            mod_options["nvidia_dlss"] = True
        return mod_options

    def _session_result(self, result):
        if result is not None:
            self._log(json.dumps(result, indent=2, default=str))
        self.status_text.set("Game launched. Wait for the pre-lobby / hideout to fully load, then connect and initialize the unlocker.")

    def _connect(self):
        self._submit("Connecting to game", self.controller.connect, lambda result: self._show_result(result, "Connected. In the fully loaded pre-lobby / hideout, click Initialize unlocker in hideout."))

    def _initialize_unlocker(self):
        self._submit("Initializing unlocker in hideout", self.controller.initialize_unlocker,
                     lambda result: self._show_result(result, "Unlocker initialized. Click Load replay, then wait for the replay to finish loading."))

    def _load_replay(self):
        self._submit("Loading selected replay", self.controller.load_replay,
                     lambda result: self._show_result(result, "Replay requested. Wait for the replay to finish loading, then click Check camera support."))

    def _probe(self):
        self._submit("Checking camera support", self.controller.probe, self._probe_result)

    def _show_result(self, result, status):
        if result is not None:
            self._log(json.dumps(result, indent=2, default=str))
        self.status_text.set(status)

    def _probe_result(self, result):
        self._log(json.dumps(result, indent=2, default=str))
        message = result.get("message") if isinstance(result, dict) else None
        self.status_text.set(str(message or "Camera support check finished. Open the activity log for the results."))
        if isinstance(result, dict) and result.get("graphics_profile", {}).get("warning"):
            self.status_text.set(result["graphics_profile"]["warning"])
        self._offer_replay_tick_rate(result)

    def _read_standard_aspect(self):
        raw = self.standard_aspect.get().strip()
        if raw in ASPECT_PRESETS:
            value = ASPECT_PRESETS[raw]
        elif ":" in raw:
            parts = raw.split(":")
            if len(parts) != 2:
                raise ValueError("Normal aspect must be a ratio such as 16:9 or a number such as 1.77778.")
            width, height = (_finite(part, "Normal aspect") for part in parts)
            if width <= 0 or height <= 0:
                raise ValueError("Normal aspect dimensions must be greater than zero.")
            value = width / height
        else:
            value = _finite(raw, "Normal aspect")
        if not .5 <= value <= 4:
            raise ValueError("Normal aspect must be between 0.5 and 4.")
        return value

    def _refresh_curve(self):
        if not any(hasattr(self, name) for name in ("aspect_curve", "rotation_curve", "position_curve")):
            return
        selected_index = self._selection_index(self.camera_tree)
        shot_time = getattr(self, "shot_time", None)
        current_time = float(shot_time.get()) if shot_time is not None else 0.0
        if hasattr(self, "camera_curve_workspace"):
            self.camera_curve_workspace.set_project(self.project, selected_index, current_time)
            return
        if hasattr(self, "position_curve"):
            self.position_curve.set_project(self.project, selected_index=selected_index,
                                            current_time=current_time)
        if hasattr(self, "rotation_curve"):
            self.rotation_curve.set_project(self.project, selected_index=selected_index,
                                            current_time=current_time)
        if hasattr(self, "aspect_curve"):
            self.aspect_curve.set_project(self.project, selected_index=selected_index,
                                          current_time=current_time)

    def _anim_curve_context(self):
        """What the Curves card's Move / Face graphs show: the anim timeline, the
        placed objects and the Scene page's selected object."""
        objects = list(getattr(self.project, "objects", None) or [])
        return (getattr(self.project, "anim_timeline", None) or {}), objects,             int(getattr(self, "_scene_selected", -1))

    def _edit_anim_curve(self, name, index, pose):
        """One Move / Face graph edit through the keyframe action the in-game
        Curves dock sends (one Undo step); False when it was refused."""
        from .editor_dispatch import _scene_anim_key
        if name not in ("moves", "poses"):
            raise ValueError("Choose a Move or Face key")
        if not self._shot_edit_ready():
            return False
        action = "scene_anim_move_key" if name == "moves" else "scene_anim_pose_key"

        def operation():
            _scene_anim_key(self, {"action": action, "value": float(index), "pose": list(pose)},
                            self._push_scene_sandbox, name)
            return True
        return bool(self._guard("Edit curve", operation))

    def _preview_camera_curve(self, project, gesture=None):
        """Offer a temporary path guide without committing or moving the view."""
        from dolly import curve_preview
        curve_preview.offer_desktop(self, project, gesture)

    def _select_curve_key(self, index):
        if self.busy or self.playing or not 0 <= index < len(self.project.keyframes):
            return
        self.camera_tree.selection_set(str(index))
        self.camera_tree.see(str(index))
        self._select_key()

    def _change_curve_key(self, index, time, value):
        def operation():
            if not 0 <= index < len(self.project.keyframes):
                raise ValueError("That camera is no longer present in this shot.")
            # The framing graph changes framing only; replay timing is edited
            # explicitly in the inspector, never incidentally by a graph drag.
            keys = copy.deepcopy(self.project.keyframes)
            key = keys[index]
            key.aspect_ratio = _finite(str(value), "Aspect ratio")
            self._commit_camera(keys, key.time)
            self.status_text.set(f"Camera {index + 1} framing set to {key.aspect_ratio:.4f}. Preview to check the view.")
        self._guard("Edit framing curve", operation)
        self._refresh_curve()

    def _change_unified_curve(self, index, channel, value):
        """Admission shared by the desktop lanes; keep ordinary edit/history paths."""
        from dolly.curve_workspace import LABELS, valid_value
        from dolly.path import channel_value
        if not self._shot_edit_ready():
            self._refresh_curve()
            return
        if (channel not in LABELS or not isinstance(index, int) or isinstance(index, bool)
                or not 0 <= index < len(self.project.keyframes) or not valid_value(channel, value)):
            raise ValueError("Choose an existing camera and a valid curve value.")
        key = self.project.keyframes[index]
        if key.source != "free":
            raise ValueError("Attached cameras follow their target. Edit attachment offsets instead.")
        if value == channel_value(key, channel):
            return
        with _history_group(self):
            if channel in POSITION_CHANNELS:
                self._change_position_curve(index, channel, value)
            elif channel in CURVE_CHANNELS:
                self._change_rotation_curve(index, channel, value)
            else:
                self._change_curve_key(index, key.time, value)

    def _change_camera_ease(self, index, ease, bezier=None):
        """Commit one camera segment ease (the Ease bar or a gold Bezier handle) as one
        Undo step: a preset ("linear", "smooth", "step") or custom handles."""
        if not self._shot_edit_ready():
            self._refresh_curve()
            return False

        def operation():
            if (not isinstance(index, int) or isinstance(index, bool)
                    or not 0 <= index < len(self.project.keyframes) - 1):
                raise ValueError("Choose a camera key with a next key to ease toward.")
            selected = self._selection_index(self.camera_tree)
            if selected not in (index, index + 1):
                raise ValueError("The selected camera changed. Select its ease again.")
            candidate = copy.deepcopy(self.project)
            if not candidate.set_camera_ease(index, ease, bezier):
                return False
            candidate.validate()
            with _history_group(self):
                self._commit_project(candidate, candidate.keyframes[selected].time)
            label = ("custom Bezier" if bezier is not None else
                     {"linear": "Linear", "smooth": "Easy Ease", "step": "Step"}.get(ease, "the shot's"))
            self.status_text.set(f"Camera {index + 1:02d} to {index + 2:02d}: {label} ease. "
                                 "Preview to check the move.")
            return True

        try:
            return self._guard("Edit camera ease", operation)
        finally:
            self._refresh_curve()

    def _change_speed_curve(self, op, index=None, time_s=None, speed=None, ease=None):
        """Commit one Speed lane edit (``speed_curve`` op 0 add, 1 edit, 2 ease, 3 delete,
        4 reset) as one Undo step. An add returns the new key's index."""
        if not self._shot_edit_ready():
            self._refresh_curve()
            return False
        session = getattr(self, "collab_session", None)
        if session is not None and session.is_read_only_viewer():
            self.status_text.set("Read-only: Viewer. Speed curve edits are off in this Stage Collab room.")
            self._refresh_curve()
            return False
        if session is not None and getattr(session, "mirroring_timeline", False):
            self.status_text.set("Viewing a peer's timeline. Stop following or Copy to mine before editing.")
            self._refresh_curve()
            return False

        def operation():
            project, added = self.project, None
            if op == speed_curve.SPEED_ADD:
                candidate, added = speed_curve.add_key(project, time_s, speed, ease or "smooth")
            elif op == speed_curve.SPEED_EDIT:
                candidate = speed_curve.edit_key(project, index, time_s, speed)
            elif op == speed_curve.SPEED_EASE:
                candidate = speed_curve.set_ease(project, index, ease)
            elif op == speed_curve.SPEED_DELETE:
                candidate = speed_curve.delete_key(project, index)
            elif op == speed_curve.SPEED_RESET:
                candidate = speed_curve.reset(project)
            else:
                raise ValueError("Unknown speed curve edit.")
            if candidate is project:
                return added if added is not None else False
            # Keep the selected camera selected: the edit is the shot's clock, not a camera.
            selected = self._selection_index(self.camera_tree)
            select_time = project.keyframes[selected].time if selected is not None else None
            with _history_group(self):
                self._commit_project(candidate, select_time)
            out = speed_curve.out_duration(candidate)
            self.status_text.set(f"Speed curve: {len(candidate.speed_keys)} key"
                                 f"{'s' if len(candidate.speed_keys) != 1 else ''}, output "
                                 f"{speed_curve.format_seconds(out)}." if candidate.speed_keys else
                                 "Speed curve reset to a constant 1.0x.")
            return added if added is not None else True

        try:
            return self._guard("Edit speed curve", operation)
        finally:
            self._refresh_curve()

    def _change_camera_tangent(self, index, channel, mode, incoming=None, outgoing=None):
        """Commit one XYZ handle gesture through the normal shot/history path."""
        if not self._shot_edit_ready():
            self._refresh_curve()
            return False

        def operation():
            if (not isinstance(index, int) or isinstance(index, bool)
                    or not 0 <= index < len(self.project.keyframes)
                    or channel not in POSITION_CHANNELS):
                raise ValueError("Choose an existing camera and X, Y or Z.")
            if self.project.interpolation != "smooth":
                raise ValueError("Arrival and departure handles are editable in Smooth interpolation.")
            key = self.project.keyframes[index]
            if key.source != "free":
                raise ValueError("Attached cameras follow their target. Edit a free camera's handles.")
            if self._selection_index(self.camera_tree) != index:
                raise ValueError("The selected camera changed. Select its handles again.")
            candidate = copy.deepcopy(self.project)
            if not candidate.set_camera_tangent(index, channel, mode,
                                                 incoming=incoming, outgoing=outgoing):
                return False
            candidate.validate()
            with _history_group(self):
                self._commit_project(candidate, key.time)
            self.status_text.set(
                f"Camera {index + 1:02d} {channel.upper()} arrival/departure: {mode.title()}. "
                "Preview to check the move.")
            return True

        try:
            return self._guard("Edit arrival/departure", operation)
        finally:
            self._refresh_curve()

    def _change_position_curve(self, index, channel, value):
        """Commit one authored world-coordinate edit without retiming or seeking."""
        if not self._shot_edit_ready():
            self._refresh_curve()
            return

        def operation():
            if channel not in POSITION_CHANNELS:
                raise ValueError("Choose X, Y or Z for the position graph.")
            if (not isinstance(index, int) or isinstance(index, bool)
                    or not 0 <= index < len(self.project.keyframes)):
                raise ValueError("That camera is no longer present in this shot.")
            key = self.project.keyframes[index]
            if key.source != "free":
                raise ValueError("Attached cameras follow their target. Edit a free-camera key's position.")
            position = _finite(str(value), f"Camera {channel.upper()} position")
            if abs(position) > POSITION_LIMIT:
                raise ValueError("Camera position must be between -100,000,000 and 100,000,000 world units.")
            if position == getattr(key, channel):
                return
            keys = copy.deepcopy(self.project.keyframes)
            setattr(keys[index], channel, position)
            self._commit_camera(keys, key.time)
            self.status_text.set(f"Camera {index + 1} {channel.upper()} set to {position:g} world units.")

        self._guard("Edit position curve", operation)
        self._refresh_curve()

    def _change_rotation_curve(self, index, channel, value):
        if channel not in CURVE_CHANNELS:
            return

        def operation():
            if not 0 <= index < len(self.project.keyframes):
                raise ValueError("That camera is no longer present in this shot.")
            keys = copy.deepcopy(self.project.keyframes)
            key = keys[index]
            degrees = _finite(str(value), f"Rotation curve {channel}")
            setattr(key, "curve_" + channel, degrees)
            self._commit_camera(keys, key.time)
            self.status_text.set(f"Camera {index + 1} {channel} curve set to {degrees:.2f}°. "
                                 "Preview to check the view.")

        self._guard("Edit rotation curve", operation)
        self._refresh_curve()

    def _reset_rotation_curve(self, channel):
        if channel not in CURVE_CHANNELS:
            return
        if not self._shot_edit_ready():
            self._refresh_curve()
            return

        def operation():
            keys, changed = shot_commands.reset_rotation(self.project.keyframes, channel)
            if changed:
                self._commit_camera(keys)
                self.status_text.set(f"Reset the {channel} curve to the camera keys.")

        self._guard("Reset rotation curve", operation)
        self._refresh_curve()

    def _reset_aspect(self):
        def operation():
            index = self._selection_index(self.camera_tree)
            if index is None:
                raise ValueError("Select a camera to reset its framing.")
            self._sync_options()
            keys = shot_commands.reset_aspect(self.project, index)
            self._commit_camera(keys, keys[index].time)
            self.status_text.set("Selected camera reset to normal aspect.")
        self._guard("Reset framing", operation)

    def _apply_options(self):
        self._guard("Shot settings", self._sync_options)

    def _sync_options(self):
        def numeric(variable, original, label):
            raw = variable.get()
            value = _finite(raw, label)
            # A refreshed text field displays a rounded number. Merely syncing
            # that field must not introduce an edit or erase Redo after Undo.
            return original if raw.strip() == _number(original) else value
        tick = numeric(self.start_tick, self.project.start_tick, "Shot start tick")
        rate = numeric(self.tick_rate, self.project.tick_rate, "Ticks per second")
        warmup_var = getattr(self, "warmup_seconds", None)
        warmup = (numeric(warmup_var, self.project.warmup_seconds, "Replay pre-roll")
                  if warmup_var is not None else self.project.warmup_seconds)
        if tick < 0 or int(tick) != tick:
            raise ValueError("Shot start tick must be a non-negative whole number.")
        if rate <= 0:
            raise ValueError("Ticks per second must be greater than zero.")
        if not 0.0 <= warmup <= 600.0:
            raise ValueError("Replay pre-roll must be between 0 and 600 seconds.")
        confetti_enabled = getattr(self, "confetti_enabled", None)
        confetti_height = getattr(self, "confetti_spawn_height", None)
        confetti_despawn = getattr(self, "confetti_despawn_on_ground", None)
        preset_variable = getattr(self, "particles_preset", None)
        intensity_variable = getattr(self, "particles_intensity", None)
        aspect = self._read_standard_aspect()
        aspect_display = next((label for label, value in ASPECT_PRESETS.items()
                               if abs(value - self.project.standard_aspect) < 1e-7),
                              _number(self.project.standard_aspect))
        if self.standard_aspect.get().strip() == aspect_display:
            aspect = self.project.standard_aspect
        values = dict(start_tick=int(tick), tick_rate=rate, warmup_seconds=float(warmup),
                      interpolation=self.interpolation.get(),
                      rotation_mode=self.rotation.get(), standard_aspect=aspect,
                      lens_interpolation=self.lens_interpolation.get(),
                      confetti_enabled=(bool(confetti_enabled.get()) if confetti_enabled is not None
                                        else self.project.confetti_enabled),
                      confetti_spawn_height=(numeric(confetti_height, self.project.confetti_spawn_height, "Particle spawn height")
                                             if confetti_height is not None else self.project.confetti_spawn_height),
                      confetti_despawn_on_ground=(bool(confetti_despawn.get()) if confetti_despawn is not None
                                                  else self.project.confetti_despawn_on_ground),
                      particles_preset=(LABEL_TO_ID.get(preset_variable.get(),
                                                        self.project.particles_preset)
                                        if preset_variable is not None
                                        else self.project.particles_preset),
                      particles_intensity=(numeric(intensity_variable, self.project.particles_intensity, "Particle intensity")
                                           if intensity_variable is not None
                                           else self.project.particles_intensity))
        changed = any(getattr(self.project, name) != value for name, value in values.items())
        if changed:
            candidate = copy.deepcopy(self.project)
            for name, value in values.items():
                setattr(candidate, name, value)
            # Settings are validated even before the first camera is captured.
            candidate.validate()
            self.project = candidate
            self._mark_dirty()
            self._refresh_curve()
        self.controller.standard_aspect = self.project.standard_aspect
        self.status_text.set("Shot timing and framing are ready.")

    def _snapshot(self):
        still = screenshot_ui.snapshot(self)
        if still is not None:
            return still
        self._sync_options()
        candidate = copy.deepcopy(self.project)
        candidate.validate()
        if not candidate.keyframes:
            raise ValueError("Capture or add at least one camera keyframe first.")
        return candidate

    def _selection_index(self, tree):
        return shot_commands.selection_index(tree.selection())

    def _read_key(self):
        values = {field: _finite(self.key_vars[field].get(), label) for field, label in zip(FIELDS, FIELD_LABELS)}
        return Keyframe(**values)

    def _commit_camera(self, keys, select_time=None):
        self._commit_project(shot_commands.commit_camera(self.project, keys), select_time)

    def _commit_project(self, candidate, select_time=None):
        self.project = candidate
        self._mark_dirty()
        self._refresh_keys(select_time)
        history = getattr(self, "shot_history", None)
        if history is not None:
            history.select(select_time)

    def _add_key(self):
        def operation():
            key = self._read_key()
            if any(existing.time == key.time for existing in self.project.keyframes):
                raise ValueError("A keyframe already exists at that shot time. Select it and use Update view.")
            self._commit_camera([*self.project.keyframes, key], key.time)
        self._guard("Add keyframe", operation)

    def _update_key(self):
        def operation():
            index = self._selection_index(self.camera_tree)
            if index is None:
                raise ValueError("Select a camera keyframe to update.")
            key = self._read_key()
            existing = self.project.keyframes[index]
            key.fov = existing.fov  # Legacy metadata stays intact.
            key.lens_scale = existing.lens_scale
            key.source = existing.source
            key.source_blend = existing.source_blend
            key.attach = copy.deepcopy(existing.attach)
            key.curve_pitch = existing.curve_pitch
            key.curve_yaw = existing.curve_yaw
            if existing.curve_roll is not None:
                # Bank shows the roll curve value; an edited Bank replaces it.
                shown = float(_number(existing.curve_roll))
                key.curve_roll = existing.curve_roll if key.roll == shown else key.roll
                key.roll = existing.roll
            key.tangents = copy.deepcopy(existing.tangents)
            key.ease = existing.ease
            key.ease_bezier = existing.ease_bezier
            keys = list(self.project.keyframes)
            if any(i != index and existing.time == key.time for i, existing in enumerate(keys)):
                raise ValueError("Another keyframe already exists at that shot time.")
            keys[index] = key
            self._commit_camera(keys, key.time)
        self._guard("Update keyframe", operation)

    def _delete_key(self):
        if not self._shot_edit_ready():
            return
        index = self._selection_index(self.camera_tree)
        if index is not None and 0 <= index < len(self.project.keyframes):
            def operation():
                from . import anim_timeline
                status_fn = getattr(getattr(self, "controller", None), "status", None)
                stage_active = bool((status_fn() if callable(status_fn) else {}).get("stage_map"))
                rebase = not (stage_active and anim_timeline.has_tracks(
                    getattr(self.project, "anim_timeline", None)))
                candidate = shot_commands.delete_camera(self.project, index, rebase=rebase)
                rebased = rebase and index == 0 and bool(candidate.keyframes)
                selected_time = (candidate.keyframes[min(index, len(candidate.keyframes) - 1)].time
                                 if candidate.keyframes else None)
                self._commit_project(candidate, selected_time)
                if rebased:
                    # Deleting the leading camera moved the shot start to the
                    # new first camera; reflect the new anchor and shifted
                    # effect times.
                    self.start_tick.set(_number(candidate.start_tick))
                    self._refresh_tracks()
                if not candidate.keyframes:
                    self._set_time(0)
                    self.preview_attach = False
                self.status_text.set(
                    f"Camera {index + 1:02d} deleted. The shot now starts at the new first camera."
                    if rebased else f"Camera {index + 1:02d} deleted. Undo restores it.")
            self._guard("Delete keyframe", operation)

    def _select_key(self, _event=None):
        index = self._selection_index(self.camera_tree)
        if index is not None and index < len(self.project.keyframes):
            key = self.project.keyframes[index]
            history = getattr(self, "shot_history", None)
            if history is not None:
                history.select(key.time)
            for field in FIELDS:
                self.key_vars[field].set(_number(channel_value(key, field) if field == "roll" else getattr(key, field)))
            self._set_time(key.time)
            if hasattr(self, "selected_text"):
                self.selected_text.set(f"Camera {index + 1:02d}")
            self._refresh_curve()
            self._refresh_attach_card(key)

    def _refresh_attach_card(self, key):
        if not hasattr(self, "attach_enabled"):
            return
        self.attach_enabled.set(key.source == "attach")
        self.source_blend.set(_number(key.source_blend))
        attach = key.attach if isinstance(key.attach, AttachKey) else None
        if attach is None:
            for variable in self.attach_vars.values():
                variable.set("0")
            self.attach_smoothing.set("0")
            self.attach_lock_vertical_aim.set(False)
            self.attach_hide.set(True)
            self.attach_clearance.set("Exact offset")
            self.attach_point.set("Eyes")
            self.attach_bone.set("head")
            self.attach_bone_combo.configure(state="disabled")
            return
        for variable, value in zip(self.attach_vars.values(), attach.offset):
            variable.set(_number(value))
        self.attach_smoothing.set(_number(attach.smoothing))
        self.attach_lock_vertical_aim.set(attach.lock_vertical_aim)
        self.attach_hide.set(bool(attach.hide_body))
        self.attach_clearance.set("Automatic clearance" if attach.clearance_mode == "auto" else "Exact offset")
        self.attach_point.set(attach.point.title())
        self.attach_bone.set(attach.bone or "head")
        self.attach_bone_combo.configure(state="normal" if attach.point == "bone" else "disabled")
        for label, player in self._attach_players.items():
            if (player.get("handle") == attach.handle
                    and str(player.get("model_path") or "") == attach.model):
                self.attach_player.set(label)
                break

    def _attach_roster_changed(self, roster):
        """Update the live player picker from the native roster block."""
        if not hasattr(self, "attach_player_combo"):
            return
        players = roster.get("players", []) if isinstance(roster, dict) else []
        available = bool(roster.get("available")) if isinstance(roster, dict) else False
        self._attach_players = {}
        values = []
        for player in players:
            if not isinstance(player, dict):
                continue
            path = str(player.get("model_path") or "")
            label = "%s · %d" % (attach_camera.hero_name(path),
                                 int(player.get("entity_index", 0) or 0))
            self._attach_players[label] = player
            values.append(label)
        if not available:
            values = ["(live schema offsets unavailable)"]
        elif not values:
            values = ["(no players in the loaded replay)"]
        if list(self.attach_player_combo.cget("values")) != values:
            current = self.attach_player.get()
            self.attach_player_combo.configure(values=values)
            self.attach_player.set(current if current in values else values[0])
        if not available:
            self.attach_note.configure(text="The session has not published attach offsets yet.")
        elif players:
            self.attach_note.configure(text="Live roster: %d player(s)." % len(players))
        else:
            self.attach_note.configure(text="No players in the loaded replay yet.")

    def _attach_bones_changed(self, bones):
        if not hasattr(self, "attach_bone_combo"):
            return
        player = self._attach_players.get(self.attach_player.get())
        from .native_effects import model_token
        matches = (isinstance(bones, dict) and player and
                   bones.get("handle") == player.get("handle") and
                   bones.get("model") == model_token(player.get("model_path", "")))
        self.attach_bone_combo.configure(values=bones.get("names", ()) if matches else ())

    def _attach_result_changed(self, result):
        """Apply native snap / attached-fly offsets to the selected attach key."""
        preview = bool(getattr(self, "preview_attach", False))
        snap_pending = bool(getattr(self, "_attach_snap_pending", False))
        if not (preview or snap_pending) or (preview and snap_pending):
            return
        from .bone_picker import _selected_camera_index
        index = _selected_camera_index(self)
        if index is None or not 0 <= index < len(self.project.keyframes):
            return
        key = self.project.keyframes[index]
        if key.source != "attach" or not isinstance(key.attach, AttachKey):
            return
        from .native_effects import model_token
        bridge = self.controller._native_bridge()
        if snap_pending and not editor_session.snap_is_current(self, bridge):
            editor_session.cancel_snap(self, "Attach cancelled because the selected camera changed.")
            return
        current = (editor_session.snap_result_current(self, bridge, result.get("config_sequence"))
                   if snap_pending else result.get("config_sequence") == getattr(bridge, "_editor_attach_sequence", None))
        if (not bridge or not current or
                result.get("handle") != key.attach.handle or
                (key.attach.entity_id and result.get("entity_index") != key.attach.entity_id) or
                result.get("model") != model_token(key.attach.model) or
                result.get("point") != ("eyes", "weapon", "bone").index(key.attach.point)):
            return
        editor_session.cancel_snap(self, None)
        offsets = tuple(float(value) for value in result.get("offset") or ())
        if len(offsets) != 6:
            return
        if not (offsets == tuple(key.attach.offset) and
                (not snap_pending or key.attach.orientation_mode == "rigid")):
            candidate = copy.deepcopy(self.project)
            candidate.keyframes[index].attach.offset = offsets
            if snap_pending:
                candidate.keyframes[index].attach.orientation_mode = "rigid"
            candidate.validate()
            self.project = candidate
            # Attached flight reports new offsets on every poll; keep the whole
            # flight as one undo step so it cannot push older edits out of history.
            with _history_group(self, None if snap_pending else ("attach_fly", index)):
                self._mark_dirty()
            self._refresh_attach_card(candidate.keyframes[index])
        if snap_pending:
            # Attach here stored the free camera's view; attach with it now.
            self.preview_attach = True
            self.status_text.set("Attached here. Fly with WASD/mouse to edit the offsets.")
            self._publish_editor()

    def _apply_attach(self, apply_all):
        def operation():
            index = self._selection_index(self.camera_tree)
            if index is None:
                raise ValueError("Select a camera keyframe first.")
            candidate = copy.deepcopy(self.project)
            targets = range(len(candidate.keyframes)) if apply_all else (index,)
            attach = None
            if self.attach_enabled.get():
                player = self._attach_players.get(self.attach_player.get())
                if player is None:
                    raise ValueError("Choose a live player from the roster first.")
                model_path = str(player.get("model_path") or "")
                if not model_path:
                    raise ValueError("The selected player has no readable model identity yet.")
                offsets = tuple(_finite(self.attach_vars[name].get(), "Attach offset")
                                for name in ("x", "y", "z", "pitch", "yaw", "roll"))
                selected_attach = candidate.keyframes[index].attach
                lock_vertical_aim = bool(self.attach_lock_vertical_aim.get())
                changing_lock = any(
                    isinstance(candidate.keyframes[target].attach, AttachKey) and
                    candidate.keyframes[target].attach.lock_vertical_aim != lock_vertical_aim
                    for target in targets)
                if changing_lock and (getattr(self, "_attach_snap_pending", False) or
                                      not self._shot_edit_ready()):
                    raise ValueError("Detach and finish Attach here or recording before changing vertical aim lock.")
                attach = AttachKey(handle=int(player.get("handle", 0)),
                                   entity_id=int(player.get("entity_index", 0) or 0),
                                   model=model_path,
                                   point=self.attach_point.get().lower(),
                                   bone=self.attach_bone.get().strip() if self.attach_point.get() == "Bone" else "",
                                   offset=offsets,
                                   smoothing=_finite(self.attach_smoothing.get(), "Attach smoothing"),
                                   hide_body=bool(self.attach_hide.get()),
                                   clearance_mode="auto" if self.attach_clearance.get() == "Automatic clearance" else "exact",
                                   orientation_mode=selected_attach.orientation_mode
                                   if isinstance(selected_attach, AttachKey) else "legacy",
                                   lock_vertical_aim=lock_vertical_aim)
            for target in targets:
                candidate.keyframes[target].source_blend = float(self.source_blend.get())
                candidate.keyframes[target].source = "attach" if attach else "free"
                candidate.keyframes[target].attach = copy.deepcopy(attach)
            candidate.validate()
            self.project = candidate
            self._mark_dirty()
            self._refresh_keys(self.project.keyframes[index].time)
        self._guard("Apply attach camera", operation)

    def _publish_editor(self):
        """Publish desktop editor state to the native panel; Tk updates itself."""
        editor_session.configure(self)

    def _open_bone_picker(self):
        from .bone_picker import open_picker, start_attached_view
        def open_or_start():
            if self.project.keyframes:
                return open_picker(self, publish=self._publish_editor)
            player = self._attach_players.get(self.attach_player.get())
            if not player:
                raise ValueError("Choose a player before opening Bone Picker.")
            def target(key):
                key.source = "attach"
                key.attach = AttachKey(handle=int(player.get("handle", 0)),
                    entity_id=int(player.get("entity_index", 0) or 0),
                    model=str(player.get("model_path") or ""))
            start_attached_view(self, target, publish=self._publish_editor)
        self._guard("Bone Picker", open_or_start)

    def _cancel_bone_picker(self):
        from .bone_picker import close_picker
        self._guard("Bone Picker", lambda: close_picker(self, publish=self._publish_editor))

    def _update_export_camera_note(self):
        label = getattr(self, "export_camera_note", None)
        if label is None:
            return
        if hasattr(self, "video_pov_controls"):
            from .editor_publication import demo_range_plan
            pov = self.video_source.get() == "Player POV"
            single_attach = len(self.project.keyframes) == 1 and self.project.keyframes[0].source == "attach"
            plan = demo_range_plan(self) if pov else {}
            pov_auto_range = bool(pov and plan.get("available") and plan.get("ok"))
            self.video_pov_controls.set_visible((pov and not pov_auto_range) or single_attach)
        if hasattr(self, "video_source") and self.video_source.get() == "Player POV":
            label.configure(text="Camera: Player POV (F9 / normal replay), Deadlock's selected hero view. "
                                 "The saved camera path is unchanged.")
        else:
            label.configure(text="Camera: " + attach_camera.camera_summary(self.project))

    def _load_app_settings(self):
        try:
            settings = load_settings()
            if settings.legacy_replay_sort is not None:
                settings = self._downgrade_legacy_settings(settings)
            for warning in settings.migration_warnings:
                self._enqueue_log(warning)
            if settings.migration_warnings:
                self.root.after(300, lambda text="\n\n".join(settings.migration_warnings): self._background_dialog(messagebox.showinfo, "Keybind settings", text))
            return settings
        except (ValueError, OSError) as exc:
            self._enqueue_log(f"Preferences could not be loaded; using defaults. {exc}")
            self.root.after(200, lambda detail=str(exc): self._background_dialog(
                messagebox.showwarning,
                "Dolly preferences", "Dolly could not load your preferences, so this launch uses defaults (capture: Ctrl+Alt+K).\n"
                "Open Controls to review and save your shortcuts.\n\n" + detail))
            return AppSettings()

    def _downgrade_legacy_settings(self, settings):
        """Move 0.7.58's replay sort to library.json; save settings.json as 11.

        Every Dolly copy shares settings.json, and older ones refuse version 12.
        A sort already saved in library.json wins. Failures only log: the
        settings still load, and the next launch tries again.
        """
        from dolly.settings import library_state_path, save_replay_sort
        cleaned = replace(settings, legacy_replay_sort=None)
        try:
            if not library_state_path().exists():
                save_replay_sort(settings.legacy_replay_sort)
            save_settings(cleaned)
            self._enqueue_log("Saved preferences in the format every Dolly version can read.")
        except (ValueError, OSError) as exc:
            self._enqueue_log(f"Could not rewrite preferences for older Dolly versions: {exc}")
        return cleaned

    def _capture_binding_label(self):
        if self.app_settings.action_bindings.get("capture") is None:
            return "In-game capture · Unbound"
        return "In-game capture · " + self.capture_binding.label

    def _show_keybinds(self, action="capture"):
        self._select_page(self.controls_tab)
        self.controls_view.reveal_action(action)

    def _check_capture_listener(self):
        """Reflect an unexpected input-worker exit once, without a modal loop."""
        helper = self.capture_hotkey
        if (self.closed or self.busy or not self.hotkey_enabled.get()
                or helper is None or helper.running):
            return
        self.capture_generation += 1
        self.hotkey_enabled.set(False)
        detail = helper.last_error or "The input listener stopped."
        message = f"In-game capture stopped: {detail} Enable it again to retry."
        self.status_text.set(message[:240])
        self._log(message)
        LOG.warning(message)
        # Retain the helper so the next enable or shutdown can finish cleanup.

    def _handle_capture_hotkey(self, generation=None):
        # A queued press from a disabled or replaced listener must never become
        # a later camera capture after another worker operation completes.
        if (self.closed or not self.hotkey_enabled.get()
                or generation != self.capture_generation
                or self.capture_hotkey is None or not self.capture_hotkey.running
                or not self.capture_hotkey.is_game_focused()):
            return
        if not self.busy and not self.playing and self.root.grab_current() is None:
            self.capture_here()
        else:
            self.status_text.set("Capture shortcut ignored while Dolly is busy. Finish the current operation, then try again.")

    def _change_capture_listener(self, binding, enabled):
        if getattr(self, "native_editor_active", False):
            self.hotkey_enabled.set(bool(self.app_settings.action_bindings.get("capture")))
            self.status_text.set("Native capture uses your Controls settings while the in-game editor has control.")
            return False
        if self.closed or self.busy:
            self.hotkey_enabled.set(bool(self.capture_hotkey and self.capture_hotkey.running))
            self.status_text.set("Finish the current operation before changing the capture shortcut.")
            return False
        previous_settings = self.app_settings
        old_helper = self.capture_hotkey
        self.capture_generation += 1
        generation = self.capture_generation
        # Invalidate all queued presses before the worker stops the listener.
        self.hotkey_enabled.set(False)
        def change():
            settings = previous_settings
            if old_helper is not None:
                try:
                    old_helper.stop()
                except Exception as exc:
                    return settings, old_helper, False, exc
            if not enabled:
                return settings, None, True, None
            helper = None
            try:
                helper = CaptureHotkey(
                    lambda: self.events.put(("capture_hotkey", "", generation)),
                    self.controller.game_pid, binding=binding)
                helper.start()
            except Exception as exc:
                if helper is not None:
                    try:
                        helper.stop()
                    except Exception:
                        LOG.exception("Capture shortcut cleanup failed after enable error")
                        return settings, helper, False, exc
                return settings, None, False, exc
            return settings, helper, True, None
        def changed(result):
            # The listener owns no preference: keep commits made while it changed.
            settings, helper, succeeded, error = result
            self.capture_binding = settings.capture_binding
            self.hotkey_label.set(self._capture_binding_label())
            self._refresh_bindings()
            self.capture_hotkey = helper
            self.hotkey_enabled.set(bool(succeeded and enabled))
            if error is not None:
                self._error("Capture binding", RuntimeError("In-game capture is disabled. " + str(error)))
            elif enabled:
                self.status_text.set(binding.label + " captures a view while your Dolly-launched Deadlock window is focused.")
            else:
                self.status_text.set("In-game capture shortcut disabled.")
        return self._submit("Enabling capture shortcut" if enabled else "Disabling capture shortcut", change, changed)

    def _toggle_capture_hotkey(self):
        if self.app_settings.action_bindings.get("capture") is None:
            self.hotkey_enabled.set(False)
            self.status_text.set("Assign a Capture camera shortcut in Controls first.")
            return
        self._change_capture_listener(self.capture_binding, self.hotkey_enabled.get())

    def capture_here(self):
        """UI-thread entry point shared by the capture button and global hotkey."""
        self._capture_view("append" if self.project.keyframes else "start")

    def _start_path_here(self):
        self._capture_view("start")

    def _replace_camera_here(self):
        self._capture_view("replace")

    @staticmethod
    def _valid_tick_rate(value):
        return (isinstance(value, (int, float)) and not isinstance(value, bool)
                and math.isfinite(value) and value > 0)

    def _resolve_replay_tick_rate(self, candidate, *, adopt=False):
        """Use the loaded replay's own ticks/second for replay-timed capture.

        The replay file's CDemoFileInfo is authoritative (32 and 64 tick
        recordings are both current). A camera-less shot adopts the rate
        silently; an existing path is retimed with confirmation so two time
        bases never mix. Declining blocks the capture instead of writing a
        camera against the wrong clock. Returns the rate the capture must use.
        """
        try:
            detected = self.controller.replay_tick_rate()
        except Exception:
            LOG.exception("Could not read the loaded replay's tick rate")
            detected = None
        if not self._valid_tick_rate(detected) or tick_rates_match(detected, candidate.tick_rate):
            return float(candidate.tick_rate)
        advice = tick_rate_advice(detected, candidate.tick_rate)
        if not adopt and candidate.keyframes:
            key = (round(float(detected), 3), round(float(candidate.tick_rate), 3))
            if key not in self._tick_rate_prompted:
                answer = self._background_dialog(
                    messagebox.askyesno, "Replay tick rate",
                    advice + "\n\nRetime this shot to the replay and continue?", retry=False)
                if answer is None:
                    raise ValueError(advice + " Close the open dialog, then capture again.")
                self._tick_rate_prompted.add(key)
                adopt = bool(answer)
            if not adopt:
                raise ValueError(advice)
        candidate.retime(float(detected))
        self.status_text.set(f"This replay runs at {float(detected):.3g} ticks/second; the shot now uses it.")
        return float(candidate.tick_rate)

    def _offer_replay_tick_rate(self, result=None):
        """Check the loaded replay against the open shot and offer a retime."""
        detected = result.get("replay_tick_rate") if isinstance(result, dict) else None
        if not self._valid_tick_rate(detected):
            try:
                detected = self.controller.replay_tick_rate()
            except Exception:
                LOG.exception("Could not read the loaded replay's tick rate")
                return
        if not self._valid_tick_rate(detected) or tick_rates_match(detected, self.project.tick_rate):
            return
        candidate = copy.deepcopy(self.project)
        try:
            self._resolve_replay_tick_rate(candidate, adopt=not candidate.keyframes)
        except ValueError as exc:
            self.status_text.set(str(exc))
            return
        if tick_rates_match(candidate.tick_rate, self.project.tick_rate):
            return
        self.project = candidate
        self._refresh_project()
        self._mark_dirty()
        self._set_time(0)
        self.status_text.set(f"Shot retimed to this replay's {float(candidate.tick_rate):.3g} ticks/second. "
                             "Camera and effect times now match the replay.")

    def _capture_view(self, action, native_snapshot=None, *, replacement_confirmed=False):
        if getattr(self, "_bone_picker_context", None):
            self.status_text.set("Finish or cancel Bone Picker before capturing a camera.")
            return
        if action == "append" and not self.project.keyframes:
            action = "start"
        def operation():
            self._sync_options()
            original = self.project
            candidate = copy.deepcopy(original)
            stage_active = bool(self.controller.status().get("stage_map"))
            replay_timing = (not stage_active) and self.capture_mode.get() == "Replay timing"
            # Stage + Anim: a new capture lands at the Anim playhead whenever
            # Anim tracks exist or the playhead was scrubbed past 0.0 s (the
            # native dock commits its clock before the capture event), updating
            # a camera already within 0.02 s in place. Replay mode and an
            # untouched Stage timeline at 0.0 s keep segment spacing.
            anim_capture = None
            # An explicit new path ("start" over existing cameras) still resets.
            if stage_active and (action == "append" or (action == "start" and not candidate.keyframes)):
                from . import anim_timeline
                from .editor_dispatch import _anim_playhead
                playhead = max(0.0, float(_anim_playhead(self)))
                if anim_timeline.has_tracks(getattr(candidate, "anim_timeline", None)) or playhead > 0.0:
                    anim_capture = shot_commands.anim_capture_plan(candidate.keyframes, playhead)
            operation_action = anim_capture[0] if anim_capture else action
            selected = self._selection_index(self.camera_tree) if action == "replace" else None
            if anim_capture and anim_capture[0] == "replace":
                selected = anim_capture[1]
            if action == "replace" and selected is None:
                raise ValueError("Select the view you want to replace, then frame its new position in the game.")
            capture_rate = candidate.tick_rate
            pause_after_capture = self.app_settings.pause_after_capture
            if replay_timing and action != "replace":
                capture_rate = self._resolve_replay_tick_rate(candidate, adopt=(action == "start"))
            if anim_capture:
                time = anim_capture[2]
            elif action == "start":
                time = 0.0
            elif action == "replace":
                time = candidate.keyframes[selected].time
            else:
                seconds = _finite(self.segment_seconds.get(), "Seconds between views") if not replay_timing else 0.0
                if not replay_timing and seconds <= 0:
                    raise ValueError("Seconds between views must be greater than zero.")
                time = candidate.keyframes[-1].time + seconds
            def capture():
                self.controller.standard_aspect = candidate.standard_aspect
                if native_snapshot is not None:
                    key, tick = self.controller.capture_native_snapshot(
                        native_snapshot, time=time, pause=pause_after_capture)
                    if replay_timing and action != "replace":
                        key.time = 0.0 if action == "start" else (tick - candidate.start_tick) / capture_rate
                    return key, tick
                if replay_timing and action != "replace":
                    start_tick = None if action == "start" else candidate.start_tick
                    key = self.controller.capture_at_replay(start_tick, capture_rate)
                else:
                    key = self.controller.capture(time)
                return key, self.controller.status().get("tick")
            def captured(result):
                key, tick = result
                if self.project is not original:
                    raise ValueError("The shot changed during capture. Capture again to add this view to the current shot.")
                if operation_action == "start":
                    if candidate.keyframes and not replacement_confirmed and not self._background_dialog(
                            messagebox.askyesno, "Start a new camera path?",
                            "Replace the current camera path with this captured view? Existing lens and depth-of-field tracks will be kept.",
                            retry=False):
                        if getattr(self, "_error_dialog_open", False):
                            self.status_text.set("Close the open dialog, then capture the view again.")
                        return
                if anim_capture:
                    key.time = anim_capture[2]
                shot_commands.finish_capture(candidate, operation_action, key, tick, selected)
                self.project = candidate
                self.start_tick.set(_number(candidate.start_tick))
                self.tick_rate.set(_number(candidate.tick_rate))
                self.interpolation.set(candidate.interpolation)
                self._mark_dirty()
                self._refresh_keys(key.time)
                self._set_time(key.time)
                if not hasattr(self, "full_editor") or self.full_editor.get():
                    self._select_page(self.camera_tab)
                verb = ("Updated" if anim_capture and operation_action == "replace"
                        else "Replaced" if action == "replace" else "Captured")
                self.status_text.set(f"{verb} view {candidate.keyframes.index(key) + 1} at {key.time:g} seconds. "
                                     "Fly to the next position and use Add camera here.")
                if action == "start" and tick is None:
                    self.status_text.set("Starting view captured, but the replay start tick is unavailable. "
                                         "Export diagnostics before normal playback, or select Frozen preview for a paused-scene path.")
            self._submit("Capturing free-camera view", capture, captured)
        self._guard("Capture view", operation)

    def _use_current_tick(self):
        if self.busy or self.playing:
            self.status_text.set("Stop playback and finish the current operation before changing shot timing.")
            return
        self._submit("Reading replay tick", self.controller.current_tick, self._set_start_tick)

    def _retime_to_replay(self):
        """Explicit one-step repair for a shot authored at another replay rate."""
        if self.busy or self.playing:
            self.status_text.set("Stop playback and finish the current operation before retiming the shot.")
            return
        detected = None
        try:
            detected = self.controller.replay_tick_rate()
        except Exception:
            LOG.exception("Could not read the loaded replay's tick rate")
        if not self._valid_tick_rate(detected):
            self.status_text.set("Load a replay through Dolly first; its tick rate is read from the replay file.")
            return
        if tick_rates_match(detected, self.project.tick_rate):
            self.status_text.set(f"This shot already matches the replay's {float(detected):.3g} ticks/second.")
            return
        if not messagebox.askyesno(
                "Retime shot",
                f"Replay: {float(detected):.3g} ticks/second\nShot: {float(self.project.tick_rate):.3g} ticks/second\n\n"
                "Retime this shot so its camera and effect times match the replay?",
                parent=self.root):
            return
        candidate = copy.deepcopy(self.project)
        candidate.retime(float(detected))
        self.project = candidate
        self.tick_rate.set(_number(candidate.tick_rate))
        self._refresh_project()
        self._mark_dirty()
        self._set_time(0)
        self.status_text.set(f"Shot retimed to this replay's {float(detected):.3g} ticks/second. "
                             "Camera and effect times now match the replay.")

    def _set_start_tick(self, tick):
        self.start_tick.set(str(int(tick)))
        self._sync_options()
        self.status_text.set(f"Shot start set to replay tick {int(tick):,}.")

    def _apply_selected(self):
        index = self._selection_index(self.camera_tree)
        if index is None:
            self._error("Apply selected view", ValueError("Select a camera keyframe first."))
            return
        self._set_time(self.project.keyframes[index].time)
        self._apply_frame()

    def _current_time(self):
        time = _finite(self.time_text.get(), "Shot time")
        if time < 0:
            raise ValueError("Shot time must be non-negative.")
        self._set_time(time)
        return time

    def _apply_frame(self):
        def operation():
            project, time = self._snapshot(), self._current_time()
            self._submit("Previewing frame", lambda: self.controller.apply(project, time))
        self._guard("Preview frame", operation)

    def _seek(self, *, allow_stage=False):
        def operation():
            status = self.controller.status()
            stage_active = bool(status.get("stage_map") and status.get("game_running") is not False)
            if stage_active and not allow_stage:
                raise ValueError("A stage has no replay to seek. Play the shot or move the camera instead.")
            project, time = self._snapshot(), self._current_time()
            label = "Positioning stage camera" if stage_active else "Seeking replay"
            self._submit(label, lambda: self.controller.seek(project, time))
        self._guard("Seek stage" if allow_stage else "Seek replay", operation)

    def _retry_last_seek(self):
        def operation():
            project = self._snapshot()
            self._submit("Retrying replay seek", lambda: self.controller.retry_last_seek(project))
        self._guard("Retry seek", operation)

    def _set_seek_relief(self):
        """Toggle the native render relief that prevents seek-time overload."""
        self.controller.set_seek_relief(self.seek_relief.get())

    def _apply_playback_speed(self):
        """Apply the desktop speed to the running or paused replay."""
        if self.closed or self.busy:
            return
        try:
            speed = _finite(self.speed.get(), "Playback speed")
        except ValueError:
            return
        if not .05 <= speed <= 4:
            return
        if not self.controller.status().get("connected"):
            return
        # Always sent: a take, Play or a new game session can have returned the
        # replay to 1x since this speed was last chosen.
        self._submit("Applying playback speed",
                     lambda: self.controller.set_playback_speed(speed))

    def _play(self, *, project=None, started=None, speed=None, window=None):
        """Play the shot; ``window`` ``(t0, t1)`` records only that part
        ("Use In/Out range" on a camera path)."""
        chosen_speed = speed
        start_time, end_time = (float(window[0]), float(window[1])) if window else (0.0, None)

        def operation():
            # One last chance to repair a shot authored at another replay rate
            # before the path runs; the controller only warns from here.
            if project is None:
                self._offer_replay_tick_rate()
                playback_project = self._snapshot()
            else:
                playback_project = copy.deepcopy(project)
            # Play shot always runs the complete shot, independently of the
            # selected key or the cursor used for single-frame previews.
            # A real-time stage take plays at its Export speed.
            speed = (_finite(chosen_speed, "Export speed") if chosen_speed is not None
                     else _finite(self.speed.get(), "Playback speed"))
            if not .05 <= speed <= 4:
                raise ValueError("Playback speed must be between 0.05 and 4.")
            rate, frozen, hide_hud = int(self.rate.get()), self.frozen.get(), self.hide_hud.get()
            if rate not in (30, 60, 120):
                raise ValueError("Choose a playback update rate of 30, 60, or 120.")
            smoothing = self.smoothing.get().lower()
            smoothing_window(smoothing)
            options = {"end": end_time} if end_time is not None else {}
            submitted = self._submit("Starting shot playback", lambda: self.controller.play(
                playback_project, time=start_time, speed=speed, rate=rate, frozen=frozen, hide_hud=hide_hud,
                smoothing=smoothing, **options), started)
            if submitted:
                self._set_time(start_time)
        self._guard("Play shot", operation)

    def _slide(self, value):
        self.time_text.set(f"{float(value):.3f}".rstrip("0").rstrip("."))
        if getattr(self, "dragging", False):
            self._fast_scrub(float(value))
        if hasattr(self, "aspect_curve"):
            self.aspect_curve.set_current_time(float(value))
        if hasattr(self, "rotation_curve"):
            self.rotation_curve.set_current_time(float(value))
        if hasattr(self, "position_curve"):
            self.position_curve.set_current_time(float(value))

    def _timeline_limit(self, time=0.0):
        """Keep the scrubber on the authored shot, not a fixed 10-second tail."""
        duration = max(0.0, float(self.project.duration))
        if not self.project.keyframes:
            return max(10.0, duration, float(time))
        return max(1.0, duration, min(max(0.0, float(time)), duration))

    def _set_time(self, time):
        self.slider.configure(to=self._timeline_limit(time))
        self.shot_time.set(time)
        self.time_text.set(_number(time))
        if hasattr(self, "aspect_curve"):
            self.aspect_curve.set_current_time(float(time))
        if hasattr(self, "rotation_curve"):
            self.rotation_curve.set_current_time(float(time))
        if hasattr(self, "position_curve"):
            self.position_curve.set_current_time(float(time))
        if not getattr(self, "playing", False):
            self._refresh_citadel_dof()

    def _selected_track(self):
        index = self._selection_index(self.track_tree)
        if index is None or index >= len(self.project.tracks):
            raise ValueError("Select a camera-variable track first.")
        return index, self.project.tracks[index]

    def _track_settings(self, keys):
        raw_restore = self.restore_value.get().strip()
        return CvarTrack(name=self.track_name.get().strip(), keys=keys, interpolation=self.track_mode.get(),
                         restore_value=parse_cvar_value(self.track_name.get().strip(), raw_restore, "Restore value") if raw_restore else None)

    def _commit_tracks(self, tracks, selected=None):
        candidate = copy.deepcopy(self.project)
        candidate.tracks = tracks
        candidate.validate()
        self.project = candidate
        self._mark_dirty()
        self._refresh_tracks(selected)

    def _create_track(self):
        def operation():
            # A new track begins with the entered key, so it is valid immediately.
            key = TrackKey(time=_finite(self.track_time.get(), "Shot seconds"), value=parse_cvar_value(self.track_name.get().strip(), self.track_value.get(), "Camera value"))
            track = self._track_settings([key])
            if any(existing.name == track.name for existing in self.project.tracks):
                raise ValueError("That variable already has a track. Select it to add keys or update settings.")
            self._commit_tracks([*self.project.tracks, track], len(self.project.tracks))
        self._guard("Create camera track", operation)

    def _update_track(self):
        def operation():
            index, existing = self._selected_track()
            track = self._track_settings(copy.deepcopy(existing.keys))
            tracks = copy.deepcopy(self.project.tracks)
            tracks[index] = track
            self._commit_tracks(tracks, index)
        self._guard("Update track settings", operation)

    def _remove_track(self):
        def operation():
            index, _ = self._selected_track()
            self._commit_tracks([track for i, track in enumerate(self.project.tracks) if i != index])
        self._guard("Remove camera track", operation)

    def _select_track(self, _event=None):
        self.value_tree.delete(*self.value_tree.get_children())
        try:
            _, track = self._selected_track()
        except ValueError:
            return
        self.track_name.set(track.name)
        self.track_mode.set(track.interpolation)
        self.restore_value.set("" if track.restore_value is None else format_cvar_value(track.restore_value))
        for index, key in enumerate(track.keys):
            self.value_tree.insert("", "end", iid=str(index), values=(_number(key.time), format_cvar_value(key.value)))

    def _select_value(self, _event=None):
        index = self._selection_index(self.value_tree)
        if index is None:
            return
        try:
            _, track = self._selected_track()
            key = track.keys[index]
        except (ValueError, IndexError):
            return
        self.track_time.set(_number(key.time))
        self.track_value.set(format_cvar_value(key.value))

    def _put_value(self):
        def operation():
            index, existing = self._selected_track()
            key = TrackKey(time=_finite(self.track_time.get(), "Shot seconds"), value=parse_cvar_value(existing.name, self.track_value.get(), "Camera value"))
            tracks = copy.deepcopy(self.project.tracks)
            tracks[index].keys = sorted([*(item for item in existing.keys if item.time != key.time), key], key=lambda item: item.time)
            self._commit_tracks(tracks, index)
        self._guard("Add camera-variable key", operation)

    def _delete_value(self):
        def operation():
            track_index, track = self._selected_track()
            index = self._selection_index(self.value_tree)
            if index is None:
                raise ValueError("Select a value key to delete.")
            if len(track.keys) <= 1:
                raise ValueError("A track needs at least one key. Use Remove selected track to remove it entirely.")
            tracks = copy.deepcopy(self.project.tracks)
            tracks[track_index].keys = [key for i, key in enumerate(track.keys) if i != index]
            self._commit_tracks(tracks, track_index)
        self._guard("Delete camera-variable key", operation)

    def _set_fixed(self):
        def operation():
            candidate = copy.deepcopy(self.project)
            name = self.setup_name.get().strip()
            candidate.setup_values[name] = parse_cvar_value(name, self.setup_value.get(), "Fixed camera value")
            candidate.validate()
            self.project = candidate
            self._mark_dirty()
            self._refresh_fixed()
        self._guard("Set fixed camera value", operation)

    def _remove_fixed(self):
        if self.busy or self.playing:
            self.status_text.set("Stop playback and finish the current operation before editing the shot.")
            return
        selected = self.setup_tree.selection()
        if selected:
            name = self.setup_tree.item(selected[0], "values")[0]
            self.project.setup_values.pop(name, None)
            self._mark_dirty()
            self._refresh_fixed()

    def _select_fixed(self, _event=None):
        selected = self.setup_tree.selection()
        if selected:
            name, value = self.setup_tree.item(selected[0], "values")
            self.setup_name.set(name)
            self.setup_value.set(value)

    def _dof_preset(self):
        def operation():
            candidate = copy.deepcopy(self.project)
            end = candidate.duration if candidate.duration > 0 else 5.0
            values = {"r_citadel_depthoffield_enable": 1.0, "r_depth_of_field": 1.0}
            tracks = [
                CvarTrack("r_citadel_depthoffield_focus_distance", [TrackKey(0.0, 200.0), TrackKey(end, 600.0)], "smooth"),
                CvarTrack("r_citadel_depthoffield_aperture_diameter", [TrackKey(0.0, 0.1), TrackKey(end, 0.6)], "smooth"),
            ]
            names = {track.name for track in candidate.tracks}
            if names.intersection(track.name for track in tracks):
                if not messagebox.askyesno("Replace depth-of-field tracks?", "Replace the existing focus and aperture tracks with the preset?", parent=self.root):
                    return
            preset_names = {track.name for track in tracks}
            candidate.tracks = [track for track in candidate.tracks if track.name not in preset_names] + tracks
            candidate.setup_values.update(values)
            candidate.validate()
            self.project = candidate
            self._mark_dirty()
            self._refresh_tracks()
            self._refresh_fixed()
            self.status_text.set("Depth-of-field preset added. Focus and aperture values are editable; verify the look in your replay.")
        self._guard("Depth-of-field preset", operation)

    def _range_dof_preset(self):
        def operation():
            candidate = copy.deepcopy(self.project)
            name = "r_dof_override_ranges"
            if any(track.name == name for track in candidate.tracks):
                if not messagebox.askyesno("Replace range DOF track?", "Replace the existing four-component range track with the preset?", parent=self.root):
                    return
            end = candidate.duration if candidate.duration > 0 else 5.0
            # Verified generic DOF defaults; four zeros disables this override.
            from .editor_dof import DEFAULT_RANGES
            ranges = DEFAULT_RANGES
            track = CvarTrack(name, [TrackKey(0.0, ranges), TrackKey(end, ranges)], "smooth")
            candidate.tracks = [existing for existing in candidate.tracks if existing.name != name] + [track]
            candidate.setup_values.update({"r_depth_of_field": 1.0, "r_dof_override": 1.0})
            candidate.validate()
            self.project = candidate
            self._mark_dirty()
            self._refresh_tracks(len(candidate.tracks) - 1)
            self._refresh_fixed()
            self.status_text.set("Range DOF added. Edit four numbers: near blurry, near crisp, far crisp, far blurry.")
        self._guard("Range depth-of-field preset", operation)

    def _refresh_project(self):
        self.start_tick.set(_number(self.project.start_tick))
        self.tick_rate.set(_number(self.project.tick_rate))
        if hasattr(self, "warmup_seconds"):
            self.warmup_seconds.set(_number(self.project.warmup_seconds))
        self.interpolation.set(self.project.interpolation)
        self.rotation.set(self.project.rotation_mode)
        standard_label = next((label for label, value in ASPECT_PRESETS.items()
                               if abs(value - self.project.standard_aspect) < 1e-7), _number(self.project.standard_aspect))
        self.standard_aspect.set(standard_label)
        self.lens_interpolation.set(self.project.lens_interpolation)
        if hasattr(self, "confetti_enabled"):
            self.confetti_enabled.set(self.project.confetti_enabled)
            self.confetti_spawn_height.set(_number(self.project.confetti_spawn_height))
            self.confetti_despawn_on_ground.set(self.project.confetti_despawn_on_ground)
        if hasattr(self, "particles_preset"):
            self.particles_preset.set(PARTICLE_LABELS.get(self.project.particles_preset,
                                                          self.project.particles_preset))
            self.particles_intensity.set(_number(self.project.particles_intensity))
        self._refresh_weather()
        try:   # a stock sky's cache is built in the background (read-only game files)
            from .editor_dispatch import prepare_sky
            prepare_sky(self)
        except Exception:
            LOG.debug("Sky cache preparation failed", exc_info=True)
        self.controller.standard_aspect = self.project.standard_aspect
        self._refresh_keys()
        self._refresh_tracks()
        self._refresh_fixed()
        # The Scene list (and its selection clamp) follows the new project
        # before the game is told about it.
        self._refresh_objects()
        self._title()
        if hasattr(self, "native_editor_active"):
            editor_session.configure(self)

    def _refresh_keys(self, selected_time=None):
        self.camera_tree.delete(*self.camera_tree.get_children())
        for index, key in enumerate(self.project.keyframes):
            self.camera_tree.insert("", "end", iid=str(index), values=(f"Camera {index + 1:02d}", *((f"{key.aspect_ratio:.4f}".rstrip("0").rstrip(".") if field == "aspect_ratio" else _number(getattr(key, field))) for field in FIELDS)))
            if selected_time is not None and key.time == selected_time:
                self.camera_tree.selection_set(str(index))
                self.camera_tree.see(str(index))
        self.slider.configure(to=self._timeline_limit())
        if hasattr(self, "path_summary"):
            self.path_summary.set(f"{len(self.project.keyframes)} cameras · {self.project.duration:.2f} s")
        if hasattr(self, "selected_text") and not self.camera_tree.selection():
            self.selected_text.set("No camera selected")
        view = getattr(self, "camera_view", None)
        if view is not None:
            view.fit_camera_rows()   # the Cameras table follows the shot (3 to 8 rows, as the bento allows)
        self._refresh_curve()
        self._update_export_camera_note()
        export_view = getattr(self, "export_view", None)
        if export_view is not None and hasattr(export_view, "sync_speed_curve"):
            export_view.sync_speed_curve()
        if selected_time is not None:
            self._select_key()

    def _refresh_tracks(self, selected=None):
        self.track_tree.delete(*self.track_tree.get_children())
        for index, track in enumerate(self.project.tracks):
            self.track_tree.insert("", "end", iid=str(index), values=(track.name,))
        if selected is not None and selected < len(self.project.tracks):
            self.track_tree.selection_set(str(selected))
            self.track_tree.see(str(selected))
        self._select_track()
        self.slider.configure(to=self._timeline_limit())

    def _refresh_fixed(self):
        self.setup_tree.delete(*self.setup_tree.get_children())
        for index, (name, value) in enumerate(sorted(self.project.setup_values.items())):
            self.setup_tree.insert("", "end", iid=str(index), values=(name, format_cvar_value(value)))
        self._refresh_citadel_dof()

    def _title(self):
        marker = " *" if self.dirty else ""
        self.project_text.set(self.project.name + marker)
        self.root.title(f"Deadlock Dolly — {self.project.name}{marker}")
        if getattr(self, "title_bar", None) is not None:
            self.title_bar.set_title(self.project.name + marker)

    def _mark_dirty(self):
        history = getattr(self, "shot_history", None)
        if history is not None:
            index = self._selection_index(self.camera_tree)
            selected_time = (self.project.keyframes[index].time
                             if index is not None and 0 <= index < len(self.project.keyframes) else None)
            history.record(self.project, selected_time,
                           merge_key=getattr(self, "_history_edit_group", None))
        self.dirty = True
        self._title()
        session = getattr(self, "collab_session", None)
        if session is not None and session.connected:
            session.sync_local_project(self.project)
        if hasattr(self, "native_editor_active"):
            editor_session.configure(self)

    def _shot_edit_ready(self):
        video = getattr(self, "video_export", None)
        recording_state = video.status().get("state") if video is not None else None
        if recording_state in ACTIVE_STATES:
            self.status_text.set("Wait for the recording to finish saving before editing cameras."
                                 if recording_state == "finalizing" else
                                 "Finish recording before editing cameras.")
            return False
        if getattr(self, "_layer_queue", None) or getattr(self, "_active_layer_take", None):
            self.status_text.set("Finish recording before editing cameras.")
            return False
        if (self.busy or self.playing or getattr(self, "_pending_capture", None)
                or getattr(self, "_bone_picker_context", None) or getattr(self, "preview_attach", False)):
            self.status_text.set("Stop playback/recording and detach any live bone preview before editing the shot.")
            return False
        return True

    def _refresh_history_menu(self):
        history = self.shot_history
        self.edit_menu.entryconfigure(0, state="normal" if history.can_undo else "disabled")
        self.edit_menu.entryconfigure(1, state="normal" if history.can_redo else "disabled")

    def _history_shortcut(self, event, redo=False):
        if event.widget.winfo_class() in ("Entry", "TEntry", "Text", "Spinbox", "TSpinbox", "TCombobox"):
            return None
        (self.redo_shot if redo else self.undo_shot)()
        return "break"

    def _move_shot_history(self, redo=False):
        session = getattr(self, "collab_session", None)
        if session is not None and session.is_read_only_viewer():
            # A Viewer's Undo would only be put back by the room, and the revert
            # would cost this user's own Undo journal.
            self.status_text.set("Read-only: Viewer. Undo and Redo are off in this Stage Collab room.")
            return
        shot_commands.move_history(
            redo, ready=self._shot_edit_ready, sync=self._sync_options,
            move=lambda direction: self.shot_history.move(direction),
            restore=self._restore_shot_history,
            empty=lambda direction: self.status_text.set("Nothing to redo." if direction else "Nothing to undo."),
        )

    def _restore_shot_history(self, state, redo):
        prev_audio = getattr(self.project, "anim_audio", None)
        self.project = state.project
        if getattr(self.project, "anim_audio", None) != prev_audio:
            from .editor_dispatch import anim_audio_stop
            anim_audio_stop(self)
        self.dirty = self.shot_history.is_dirty(self.project)
        self._native_editor_config_cache = None
        self._native_attach_cache = None
        self._native_camera_selected = None
        self._refreshing_shot_history = True
        try:
            self._refresh_project()
            self._refresh_keys(state.selected_time)
            self._set_time(state.selected_time or 0)
        finally:
            self._refreshing_shot_history = False
        editor_session.configure(self)
        self.status_text.set("Shot edit redone." if redo else "Shot edit undone.")

    def undo_shot(self):
        self._guard("Undo shot edit", self._move_shot_history)

    def redo_shot(self):
        self._guard("Redo shot edit", lambda: self._move_shot_history(True))

    def _allow_discard(self):
        if getattr(self, "_saving_shot", False):
            return False
        if self.playing or self.busy:
            messagebox.showinfo("Finish the current operation", "Stop path playback and wait for the current operation before changing projects.", parent=self.root)
            return False
        try:
            self._sync_options()
        except ValueError:
            # Invalid uncommitted timing fields still deserve a discard prompt.
            self.dirty = True
        if not self.dirty:
            return True
        choice = messagebox.askyesnocancel("Save changes?", f"Save changes to {self.project.name}?", parent=self.root)
        if choice is None:
            return False
        return self.save() if choice else True

    def _reset_project_fresh(self):
        """Clear the open shot/scene to a fresh Untitled shot without prompting."""
        from .editor_dispatch import anim_audio_stop
        anim_audio_stop(self)
        self.project = Project(name="Untitled shot", keyframes=[], tracks=[],
                               interpolation=self.interpolation.get())
        self.shot_history.reset(self.project)
        self._native_camera_page = 0
        self._scene_selected = -1
        self._anim_playhead = 0.0
        self._anim_playhead_epoch = (int(getattr(self, "_anim_playhead_epoch", 0) or 0) + 1) & 0xFFFFFFFF
        self._anim_idle = {}
        self._anim_clipboard = None
        self._anim_clip_staged = None
        self._fx_solo = ""
        self.file_path = None
        self.dirty = False
        self._session_origin = None
        # A New shot with a replay open adopts the replay's remembered FX filter.
        self._fx_adopted_key = None
        self._refresh_project()
        self._set_time(0)

    def new(self):
        if not self._allow_discard():
            return
        DollyApp._reset_project_fresh(self)

    def _default_shot_save_dir(self, *, pack: bool = False) -> Path:
        if pack:
            return file_ops.categorized_save_dir("pack", create=True)
        stage_active = bool(getattr(getattr(self, "controller", None), "_stage_map", None))
        return file_ops.categorized_save_dir("stage" if stage_active else "replay", create=True)

    def open(self):
        if not self._allow_discard():
            return
        LOG.info("Opening Open camera shot dialog.")
        cur_path = getattr(self, "file_path", None)
        if cur_path and Path(cur_path).parent.is_dir():
            initial_dir = str(Path(cur_path).parent)
        else:
            initial_dir = str(DollyApp._default_shot_save_dir(self))
        path = _run_file_dialog(
            self, filedialog.askopenfilename, parent=self.root, title="Open camera shot",
            initialdir=initial_dir,
            filetypes=(("Dolly shot or pack", "*.dolly.json *.json *.dlypack"),
                       ("Dolly shot", "*.dolly.json *.json"),
                       ("Dolly shot pack", "*.dlypack"),
                       ("All files", "*.*")))
        if not path:
            LOG.info("Open shot cancelled.")
            return
        if Path(path).suffix.casefold() == ".dlypack":
            DollyApp.import_shot_pack_path(self, path)
            return
        DollyApp.open_path(self, path)

    def open_path(self, path):
        """Load a saved Dolly shot/scene JSON from ``path``."""
        def operation():
            project, source_version = Project.load_versioned(path)
            legacy_project = source_version == 1
            project.validate()
            from .editor_dispatch import anim_audio_stop
            anim_audio_stop(self)
            self._anim_audio_wave_cache = None
            self.project = project
            self.shot_history.reset(self.project)
            self._native_camera_page = 0
            self._scene_selected = -1
            self._anim_playhead = 0.0
            self._anim_playhead_epoch = (int(getattr(self, "_anim_playhead_epoch", 0) or 0) + 1) & 0xFFFFFFFF
            self._anim_idle = {}
            self._anim_clipboard = None
            self._anim_clip_staged = None
            self._fx_solo = ""
            self.file_path = Path(path)
            self.dirty = False
            self._session_origin = None
            self._refresh_project()
            self._set_time(0)
            if self.full_editor.get():
                self._select_page(self.camera_tab)
            if legacy_project:
                self.status_text.set("Shot imported: camera positions and timing are preserved. Framing starts at normal aspect; old FOV values are kept as inactive metadata.")
            else:
                self.status_text.set(f"Opened {Path(path).name}.")
            LOG.info("Opened camera shot: %s", path)
            DollyApp._link_opened_shot_to_demo(self, path, project)
            self._offer_replay_tick_rate()
        self._guard("Open shot", operation)

    def save(self, save_as=False):
        if getattr(self, "_saving_shot", False):
            LOG.info("Save shot ignored: a save dialog is already open.")
            return False
        # Worker operations publish edits on Tk's thread. Saving the currently
        # visible shot does not require an idle game or worker queue.
        self._saving_shot = True
        LOG.info("Save shot requested: save_as=%s busy=%s existing_file=%s",
                 save_as, self.busy, self.file_path is not None)
        try:
            self._sync_options()
            project = copy.deepcopy(self.project)
            path = self.file_path
            if save_as or path is None:
                initial_name = file_ops.suggest_shot_filename(project.name, pack=False)
                initial_dir = str(path.parent) if (path and path.parent.is_dir()) else str(DollyApp._default_shot_save_dir(self))
                LOG.info("Opening Save camera shot dialog.")
                chosen = _run_file_dialog(
                    self, filedialog.asksaveasfilename, parent=self.root, title="Save camera shot",
                    initialdir=initial_dir,
                    defaultextension=file_ops.SHOT_EXTENSION, initialfile=initial_name,
                    filetypes=(("Dolly shot", "*.dolly.json *.json"),
                               ("Dolly shot pack", "*.dlypack"),
                               ("All files", "*.*")))
                if not chosen:
                    LOG.info("Save shot cancelled.")
                    return False
                path = Path(chosen)
            if path.suffix.casefold() == ".dlypack":
                from . import shot_bundle
                stage_map = getattr(getattr(self, "controller", None), "_stage_map", None) or None
                replay_name = None
                if hasattr(self, "replay_var"):
                    raw_replay = (self.replay_var.get() or "").strip()
                    if raw_replay:
                        replay_name = Path(raw_replay).name
                shot_bundle.pack_shot(
                    project, path, replay_name=replay_name, stage_map=stage_map,
                    include_user_poses=True,
                )
            else:
                project.save(path)
            self.shot_history.mark_saved(project)
            self.file_path = path
            # Native events/worker completions can edit the shot while Tk's
            # modal picker is running. Those later changes remain unsaved.
            self.dirty = self.shot_history.is_dirty(self.project)
            self._title()
            self.status_text.set(f"Saved {path.name}." + (" Newer edits are still unsaved." if self.dirty else ""))
            LOG.info("Saved camera shot: %s; newer_edits=%s", path, self.dirty)
            self._link_saved_shot_to_demo(path)
            return True
        except Exception as exc:
            LOG.exception("Save shot failed")
            self._error("Save shot", exc)
            return False
        finally:
            self._saving_shot = False

    def export_shot_pack(self):
        """Bundle the current shot and its non-Valve assets into a portable ``.dlypack``."""
        from . import shot_bundle

        if getattr(self, "_saving_shot", False):
            return False
        self._saving_shot = True
        try:
            self._sync_options()
            project = copy.deepcopy(self.project)
            initial_name = file_ops.suggest_shot_filename(project.name, pack=True)
            chosen = _run_file_dialog(
                self, filedialog.asksaveasfilename, parent=self.root,
                title="Export portable shot pack",
                initialdir=str(DollyApp._default_shot_save_dir(self, pack=True)),
                defaultextension=shot_bundle.PACK_EXTENSION,
                initialfile=initial_name,
                filetypes=(("Dolly shot pack", "*.dlypack"),))
            if not chosen:
                return False
            path = Path(chosen)
            stage_map = getattr(getattr(self, "controller", None), "_stage_map", None) or None
            replay_name = None
            if hasattr(self, "replay_var"):
                raw_replay = (self.replay_var.get() or "").strip()
                if raw_replay:
                    replay_name = Path(raw_replay).name
            result = shot_bundle.pack_shot(
                project, path, replay_name=replay_name, stage_map=stage_map,
                include_user_poses=True,
            )
            note = f"Exported {result.path.name} ({result.member_count} files, SHA-256 verified)."
            if result.warnings:
                note += " " + result.warnings[0]
            self.status_text.set(note)
            LOG.info("Exported shot pack: %s (%d members, sha256=%s)",
                     result.path, result.member_count, result.sha256[:12])
            return True
        except Exception as exc:
            LOG.exception("Export shot pack failed")
            self._error("Export shot pack", exc)
            return False
        finally:
            self._saving_shot = False

    def export_stage_usd(self, destination=None):
        """Export the current Stage scene (camera, lights, props, actors) to ASCII ``.usda``."""
        from . import stage_usd_export

        if getattr(self, "_saving_shot", False):
            return False
        self._saving_shot = True
        try:
            self._sync_options()
            project = copy.deepcopy(self.project)
            try:
                fps = float(self.video_fps.get())
            except (AttributeError, TypeError, ValueError):
                fps = 60.0
            if not math.isfinite(fps) or fps <= 0:
                fps = 60.0
            if destination is None:
                stem = file_ops.sanitize_path_segment(project.name, fallback="Stage")
                chosen = _run_file_dialog(
                    self, filedialog.asksaveasfilename, parent=self.root,
                    title="Export Stage USD",
                    initialdir=str(DollyApp._default_shot_save_dir(self, pack=False)),
                    defaultextension=".usda",
                    initialfile=f"{stem}_stage.usda",
                    filetypes=(("USD ASCII stage", "*.usda"),))
                if not chosen:
                    return False
                path = Path(chosen)
            else:
                path = Path(destination)
            stage_map = getattr(getattr(self, "controller", None), "_stage_map", None) or None
            warnings = stage_usd_export.export_stage_usd(
                project, path, fps, map_name=stage_map, overwrite=True,
            )
            note = f"Exported Stage USD: {path.name}."
            if warnings:
                note += " " + warnings[0]
            self.status_text.set(note)
            self._log(f"Stage USD saved to {path}")
            for warning in warnings:
                self._log(f"Stage USD: {warning}")
            return True
        except Exception as exc:
            LOG.exception("Export Stage USD failed")
            self._error("Export Stage USD", exc)
            return False
        finally:
            self._saving_shot = False

    def freeze_replay_moment_to_stage(self, destination=None):
        """Snapshot the current replay beat into an editable Stage ``.dolly.json``."""
        if getattr(self, "_saving_shot", False):
            return False
        self._saving_shot = True
        try:
            project, _ = self.controller.freeze_replay_moment_to_stage(save=False)
            if destination is None:
                stage_dir = file_ops.categorized_save_dir("stage", create=True)
                initial_name = file_ops.suggest_shot_filename(project.name, pack=False)
                chosen = _run_file_dialog(
                    self, filedialog.asksaveasfilename, parent=self.root,
                    title="Freeze Replay Moment to Stage",
                    initialdir=str(stage_dir),
                    defaultextension=file_ops.SHOT_EXTENSION,
                    initialfile=initial_name,
                    filetypes=(("Dolly shot project", "*.dolly.json"), ("JSON", "*.json")))
                if not chosen:
                    return False
                path = Path(chosen)
            else:
                path = Path(destination)
            project.save(path)
            hero_count = sum(1 for obj in project.objects if obj.is_character)
            self.status_text.set(
                f"Frozen moment saved to Stage ({hero_count} heroes): {path.name}."
            )
            self._log(f"Frozen replay moment saved to {path}")
            return True
        except Exception as exc:
            LOG.exception("Freeze Replay Moment to Stage failed")
            self._error("Freeze Replay Moment to Stage", exc)
            return False
        finally:
            self._saving_shot = False

    def lift_replay_span_to_stage(
        self,
        *,
        filter_mode=None,
        destination=None,
        include_scene_entities=None,
    ):
        """Capture an animated replay span into an editable Stage ``.dolly.json``."""
        if getattr(self, "_saving_shot", False):
            return False
        from . import replay_lift

        chosen_filter = filter_mode
        chosen_include_scene = True if include_scene_entities is None else bool(include_scene_entities)
        if chosen_filter is None:
            # Show a compact Kara-styled dialog confirming span and hero filter.
            bridge = self.controller._native_bridge() if hasattr(self.controller, "_native_bridge") else None
            status = bridge.status() if bridge is not None else {}
            cur_tick = int((status or {}).get("tick", 0) or 0)
            tick_rate = float((status or {}).get("tick_rate", 64.0) or 64.0)
            ws = getattr(self.controller, "_demo_workspace", None)
            loop_in = getattr(ws, "loop_in", None) if ws is not None else None
            loop_out = getattr(ws, "loop_out", None) if ws is not None else None
            s_tick, e_tick, span_src = replay_lift.resolve_lift_span(
                cur_tick, tick_rate, loop_in=loop_in, loop_out=loop_out
            )
            span_s = max(0.5, (e_tick - s_tick) / max(1.0, tick_rate))
            span_label = (
                f"In–Out loop · {span_s:.1f} s (ticks {s_tick:,}–{e_tick:,})"
                if span_src == "loop"
                else f"3.0 s window · ticks {s_tick:,}–{e_tick:,}"
            )

            from . import branding, ui_theme as _ui_theme
            from .sound_browser_ui import KaraSegmentSwitch
            from .ui import kit_styles as _kit_styles
            from .ui.kit_controls import KitButton

            tokens = _ui_theme.TOKENS
            dp = self._px
            dialog = tk.Toplevel(self.root)
            dialog.withdraw()
            result = {"ok": False}
            filter_var = tk.StringVar(dialog, value="near_camera")
            scene_var = tk.BooleanVar(dialog, value=chosen_include_scene)
            try:
                chrome.style_title_bar(dialog)
                branding.apply_window_icon(dialog)
                dialog.title("Lift Replay Span to Stage")
                dialog.configure(bg=tokens["bg"])
                dialog.resizable(False, False)
                dialog.transient(self.root)
                try:
                    _kit_styles.install(dialog)
                except tk.TclError:
                    pass

                outer = ttk.Frame(dialog, padding=dp((24, 22, 24, 20)))
                outer.pack(fill="both", expand=True)
                outer.columnconfigure(0, weight=1)

                title_font = fonts.font(dialog, "page_title")
                title_h = title_font.metrics("linespace") + dp(10)
                title_canvas = tk.Canvas(
                    outer, height=title_h, bg=tokens["bg"], highlightthickness=0, bd=0,
                )
                title_canvas.create_text(
                    0, dp(2), anchor="nw", text="Lift Replay Span to Stage",
                    fill=tokens["text"], font=title_font,
                )
                title_canvas.pack(fill="x", pady=dp((0, 4)))
                ttk.Label(
                    outer,
                    text="Extract animated hero trajectories and clip timing from this replay into a Stage project.",
                    style="Muted.TLabel",
                    wraplength=dp(460),
                    justify="left",
                ).pack(fill="x", pady=dp((0, 14)))

                card = ttk.Frame(outer, style="Rounded.Card.TFrame", padding=dp(20))
                card.pack(fill="x", pady=dp((0, 18)))
                card.columnconfigure(1, weight=1)

                ttk.Label(card, text="Span", style="CardMuted.TLabel").grid(
                    row=0, column=0, sticky="w", padx=dp((0, 16)), pady=dp((0, 14)),
                )
                ttk.Label(card, text=span_label, style="Chip.Card.TLabel").grid(
                    row=0, column=1, sticky="w", pady=dp((0, 14)),
                )

                ttk.Label(card, text="Heroes", style="CardMuted.TLabel").grid(
                    row=1, column=0, sticky="w", padx=dp((0, 16)),
                )
                label_to_key = {
                    replay_lift.HERO_FILTER_LABELS[k]: k for k in replay_lift.HERO_FILTERS
                }
                segments = tuple(
                    (replay_lift.HERO_FILTER_LABELS[k], 108 if k == "near_camera" else 84)
                    for k in replay_lift.HERO_FILTERS
                )
                seg = KaraSegmentSwitch(
                    card,
                    segments,
                    replay_lift.HERO_FILTER_LABELS[filter_var.get()],
                    on_change=lambda lbl: filter_var.set(label_to_key.get(lbl, "near_camera")),
                )
                seg.grid(row=1, column=1, sticky="w")

                ttk.Label(card, text="Scene", style="CardMuted.TLabel").grid(
                    row=2, column=0, sticky="w", padx=dp((0, 16)), pady=dp((12, 0)),
                )
                ttk.Checkbutton(
                    card,
                    text="Include nearby Guardians, Walkers, Troopers & props",
                    variable=scene_var,
                    style="Card.TCheckbutton",
                ).grid(row=2, column=1, sticky="w", pady=dp((12, 0)))

                def _close(ok: bool):
                    result["ok"] = ok
                    if not dialog.winfo_exists():
                        return
                    try:
                        dialog.grab_release()
                    except tk.TclError:
                        pass
                    dialog.destroy()

                btns = ttk.Frame(outer)
                btns.pack(fill="x")
                KitButton(
                    btns, text="Lift to Stage", kind="primary", width=116, surface=tokens["bg"],
                    command=lambda: _close(True),
                ).pack(side="right")
                KitButton(
                    btns, text="Cancel", kind="secondary", width=84, surface=tokens["bg"],
                    command=lambda: _close(False),
                ).pack(side="right", padx=dp((0, 10)))

                dialog.protocol("WM_DELETE_WINDOW", lambda: _close(False))
                dialog.bind("<Return>", lambda _e: _close(True))
                dialog.bind("<Escape>", lambda _e: _close(False))
                dialog.update_idletasks()
                w, h = dialog.winfo_reqwidth(), dialog.winfo_reqheight()
                try:
                    x = self.root.winfo_rootx() + max(0, (self.root.winfo_width() - w) // 2)
                    y = self.root.winfo_rooty() + max(0, (self.root.winfo_height() - h) // 2)
                    dialog.geometry(f"+{x}+{y}")
                except tk.TclError:
                    pass
                dialog.deiconify()
                dialog.lift()
                try:
                    dialog.grab_set()
                except tk.TclError:
                    pass
                self.root.wait_window(dialog)
            except Exception:
                try:
                    if dialog.winfo_exists():
                        dialog.destroy()
                except tk.TclError:
                    pass
                raise
            if not result["ok"]:
                return False
            chosen_filter = filter_var.get()
            chosen_include_scene = bool(scene_var.get())

        self._saving_shot = True
        self.status_text.set("Lifting animated replay span to Stage…")

        def _save_lifted(project):
            try:
                if destination is None:
                    stage_dir = file_ops.categorized_save_dir("stage", create=True)
                    initial_name = file_ops.suggest_shot_filename(project.name, pack=False)
                    chosen = _run_file_dialog(
                        self, filedialog.asksaveasfilename, parent=self.root,
                        title="Save Lifted Stage Project",
                        initialdir=str(stage_dir),
                        defaultextension=file_ops.SHOT_EXTENSION,
                        initialfile=initial_name,
                        filetypes=(("Dolly shot project", "*.dolly.json"), ("JSON", "*.json")))
                    if not chosen:
                        self.status_text.set("Lift Replay Span cancelled.")
                        return False
                    path = Path(chosen)
                else:
                    path = Path(destination)
                project.save(path)
                hero_count = sum(1 for obj in project.objects if obj.is_character)
                scene_count = max(0, len(project.objects) - hero_count)
                scene_note = f", {scene_count} map objects" if scene_count else ""
                self.status_text.set(
                    f"Lifted replay span saved to Stage ({hero_count} heroes{scene_note}): {path.name}."
                )
                self._log(f"Lifted replay span saved to {path}")
                return True
            except Exception as exc:
                LOG.exception("Lift Replay Span to Stage save failed")
                self._error("Lift Replay Span to Stage", exc)
                return False
            finally:
                self._saving_shot = False

        if destination is not None:
            try:
                self.root.update_idletasks()
                project, _ = self.controller.lift_replay_span_to_stage(
                    filter_mode=chosen_filter,
                    save=False,
                    include_scene_entities=chosen_include_scene,
                )
            except Exception as exc:
                self._saving_shot = False
                LOG.exception("Lift Replay Span to Stage failed")
                self._error("Lift Replay Span to Stage", exc)
                return False
            return _save_lifted(project)

        def _worker():
            try:
                project, _ = self.controller.lift_replay_span_to_stage(
                    filter_mode=chosen_filter,
                    save=False,
                    include_scene_entities=chosen_include_scene,
                )
            except Exception as exc:
                LOG.exception("Lift Replay Span to Stage failed")

                def _fail(err=exc):
                    self._saving_shot = False
                    self._error("Lift Replay Span to Stage", err)

                try:
                    self.root.after(0, _fail)
                except tk.TclError:
                    self._saving_shot = False
                return

            try:
                self.root.after(0, lambda p=project: _save_lifted(p))
            except tk.TclError:
                self._saving_shot = False

        threading.Thread(target=_worker, name="dolly-replay-lift", daemon=True).start()
        return True

    def import_shot_pack(self):
        """Choose a ``.dlypack`` (or ``.dolly.json``) and unpack/open it in one click."""
        if not self._allow_discard():
            return
        chosen = _run_file_dialog(
            self, filedialog.askopenfilename, parent=self.root,
            title="Import shot or portable shot pack",
            initialdir=str(self._default_shot_save_dir(pack=True)),
            filetypes=(("Dolly shot or pack", "*.dlypack *.dolly.json *.json"),
                       ("Dolly shot pack", "*.dlypack"),
                       ("Dolly shot", "*.dolly.json *.json"),
                       ("All files", "*.*")))
        if not chosen:
            return
        DollyApp.import_shot_pack_path(self, chosen)

    def import_shot_pack_path(self, pack_path, destination_dir=None):
        """Verify, unpack, and open a ``.dlypack`` (or open a ``.dolly.json`` directly)."""
        src_check = Path(pack_path)
        if src_check.suffix.casefold() == ".json":
            DollyApp.open_path(self, src_check)
            return
        from . import shot_bundle

        def operation():
            src = Path(pack_path)
            if destination_dir is None:
                base_dir = src.parent / f"{safe_stem(src.stem)}_unpacked"
                target_dir = base_dir
                for suffix in range(2, 100):
                    if not target_dir.exists():
                        break
                    target_dir = src.parent / f"{safe_stem(src.stem)}_unpacked_{suffix}"
            else:
                target_dir = Path(destination_dir)
            result = shot_bundle.unpack_shot(src, target_dir, import_poses=True)
            from .editor_dispatch import anim_audio_stop
            anim_audio_stop(self)
            self._anim_audio_wave_cache = None
            self.project = result.project
            self.shot_history.reset(self.project)
            self._native_camera_page = 0
            self._scene_selected = -1
            self._anim_playhead = 0.0
            self._anim_playhead_epoch = (int(getattr(self, "_anim_playhead_epoch", 0) or 0) + 1) & 0xFFFFFFFF
            self._anim_idle = {}
            self._anim_clipboard = None
            self._anim_clip_staged = None
            self._fx_solo = ""
            self.file_path = result.shot_path
            self.dirty = False
            self._session_origin = None
            self._refresh_project()
            self._set_time(0)
            session = getattr(self, "collab_session", None)
            if session is not None and session.connected:
                session.sync_local_project(self.project)
            if self.full_editor.get():
                self._select_page(self.camera_tab)
            details = []
            if result.imported_lut:
                details.append("LUT")
            if any(k.startswith("assets/audio/") for k in result.assets):
                details.append("audio")
            if any(k.startswith("assets/sky/") for k in result.assets):
                details.append("sky")
            if result.imported_poses:
                details.append(f"{result.imported_poses} pose{'s' if result.imported_poses != 1 else ''}")
            if result.prefabs:
                details.append(f"{len(result.prefabs)} prefab{'s' if len(result.prefabs) != 1 else ''}")
            extra = f" ({', '.join(details)})" if details else ""
            self.status_text.set(f"Imported {src.name}{extra}.")
            LOG.info("Imported shot pack: %s -> %s", src, result.extracted_dir)
            DollyApp._link_opened_shot_to_demo(self, result.shot_path, result.project)
            self._offer_replay_tick_rate()

        self._guard("Import shot pack", operation)

    def _link_opened_shot_to_demo(self, path, project):
        """An opened shot anchored inside the open replay joins its recent shots."""
        status_fn = getattr(getattr(self, "controller", None), "demo_workspace_status", None)
        try:
            status = status_fn() if callable(status_fn) else {}
        except Exception:  # noqa: BLE001 - best effort
            return
        if not isinstance(status, dict) or not status.get("available"):
            return
        start = getattr(project, "start_tick", 0) or 0
        total = status.get("total_ticks")
        if start > 0 and (total is None or start < total):
            DollyApp._link_saved_shot_to_demo(self, path)

    def _link_saved_shot_to_demo(self, path):
        """Remember a saved shot in the open replay's workspace sidecar (best effort)."""
        record = getattr(self.controller, "record_demo_linked_shot", None)
        if record is None:
            return
        try:
            record(str(path))
        except Exception:  # noqa: BLE001 - the shot itself is already saved
            LOG.warning("Could not link the saved shot to the replay workspace", exc_info=True)

    def rename(self):
        if self.busy or self.playing:
            self.status_text.set("Stop playback and finish the current operation before renaming the shot.")
            return
        name = simpledialog.askstring("Rename shot", "Shot name", initialvalue=self.project.name, parent=self.root)
        if name and name.strip():
            name = name.strip()
            if len(name) > PROJECT_NAME_LIMIT:
                self.status_text.set(f"Shot names can be at most {PROJECT_NAME_LIMIT} characters; "
                                     f"this one has {len(name)}. The name was not changed.")
                return
            self.project.name = name
            self._mark_dirty()

    def _diagnostics(self):
        path = _run_file_dialog(
            self, filedialog.asksaveasfilename, parent=self.root, title="Export diagnostics",
            defaultextension=".zip", initialfile="dolly-diagnostics.zip",
            filetypes=(("Diagnostic archive", "*.zip"),))
        if path:
            # The saved game location finds crash dumps when nothing was launched since Dolly opened.
            game_path = self.game_path.get().strip()
            self._submit("Exporting diagnostics",
                         lambda: self.controller.export_diagnostics(path, game_path=game_path),
                         lambda result: self.status_text.set(f"Diagnostics exported to {Path(result or path).name}."),
                         allow_during_picker=True)

    def _check_dof(self):
        game_path = self.game_path.get().strip()
        self._submit("Checking Native DOF support", lambda: self.controller.dof_preflight(game_path),
                     self._dof_checked)

    def _dof_checked(self, report):
        if not report:
            return
        self._background_dialog(messagebox.showinfo, "Native DOF support", dof_preflight.format_report(report))
        self.status_text.set(dof_preflight.summary(report))

    def _refresh_character_previews(self):
        from . import vpk_thumbnails
        game_path = self.game_path.get().strip() if hasattr(self, "game_path") else ""

        def work():
            return vpk_thumbnails.refresh_character_thumbnails(game_path=game_path or None)

        def done(result):
            if not result:
                return
            removed, queued = result
            if queued:
                msg = (f"Refreshed {removed} cached 3D character preview"
                       f"{'s' if removed != 1 else ''} and queued {queued} for re-rendering.")
            elif removed:
                msg = (f"Cleared {removed} cached 3D character preview"
                       f"{'s' if removed != 1 else ''} — they will regenerate with your current skins.")
            else:
                msg = "3D character preview cache cleared — previews will render with your current skins."
            self.status_text.set(msg)

        self._submit("Refreshing 3D character previews", work, done)

    def _open_face_capture(self):
        from . import face_capture_ui
        face_capture_ui.open_face_capture_window(self)

    def _open_sound_browser(self):
        from . import sound_browser_ui
        sound_browser_ui.open_sound_browser_window(self)

    def _toggle_hero_take(self):
        """Start or stop-and-bake a Stage live Play-Hero take (L2-13)."""
        from . import editor_dispatch

        def operation():
            if self.controller.hero_take_recording_active():
                editor_dispatch.stop_and_bake_hero_take(
                    self, publish=self._publish_native_editor,
                )
            else:
                editor_dispatch.start_hero_take(
                    self, publish=self._publish_native_editor,
                )

        self._guard("Live Hero Take", operation)

    def _settle_hero_ragdoll(self):
        """Run deterministic ragdoll pose settle on the selected Stage hero (L2-14)."""
        from . import editor_dispatch, ragdoll_settle

        def operation():
            objects = list(getattr(self.project, "objects", None) or ())
            idx = int(getattr(self, "_scene_selected", -1))
            floor_z = 0.0
            if 0 <= idx < len(objects) and getattr(objects[idx], "is_character", False):
                pos = getattr(objects[idx], "position", (0.0, 0.0, 0.0)) or (0.0, 0.0, 0.0)
                floor_z = float(pos[2])
            editor_dispatch.settle_actor_ragdoll(
                self,
                surface=ragdoll_settle.FlatFloorSurface(floor_z),
                publish=self._publish_native_editor,
            )

        self._guard("Ragdoll Pose Settle", operation)

    def import_mocap_to_stage(self, path=None):
        """Retarget an external .bvh or .glb/.gltf clip onto the selected Stage hero (L2-08)."""
        from . import mocap_retarget

        def operation():
            objects = list(getattr(self.project, "objects", None) or ())
            idx = int(getattr(self, "_scene_selected", -1))
            actor = objects[idx] if (0 <= idx < len(objects) and getattr(objects[idx], "is_character", False)) else next(
                (o for o in objects if getattr(o, "is_character", False)), None
            )
            if actor is None:
                raise ValueError("Place or select a Stage hero actor before importing mocap.")
            chosen = path
            if chosen is None:
                chosen = _run_file_dialog(
                    self, filedialog.askopenfilename, parent=self.root,
                    title="Import Mocap (.bvh / .glb)",
                    filetypes=(("Mocap files", "*.bvh *.glb *.gltf"), ("BVH", "*.bvh"), ("glTF", "*.glb *.gltf")),
                )
            if not chosen:
                return
            playhead = float(getattr(self, "_anim_playhead_s", 0.0) or 0.0)
            updated_tl = mocap_retarget.import_mocap_to_stage_project(
                self.project, int(actor.uid), Path(chosen), start_s=playhead, foot_lock=True,
            )
            self.project.anim_timeline = updated_tl
            self._commit_shot_edit(f"Import mocap onto {actor.name or 'Hero'}")
            self._publish_native_editor()
            self.status_text.set(f"Imported mocap {Path(chosen).name} onto {actor.name or 'Hero'}.")

        self._guard("Import Mocap", operation)

    def open_moment_finder(self, *, query=""):
        """Search indexed cross-demo moments via SQLite ReplayCatalog (L1-01)."""
        from . import replay_catalog

        def operation():
            folder = (self.replay_folder.get() or "").strip() if hasattr(self, "replay_folder") else ""
            with replay_catalog.ReplayCatalog() as cat:
                if folder and Path(folder).is_dir():
                    summary = cat.index_folder(Path(folder))
                    indexed_msg = f"Indexed {summary.indexed} new / {summary.skipped} cached demos."
                else:
                    indexed_msg = "Showing cached replay catalog."
                matches = cat.search_moments(query, limit=50)
                stats = cat.stats()
            self.status_text.set(
                f"Moment Finder: {len(matches)} moments across {stats.demo_count} demos. {indexed_msg}"
            )
            return matches

        return self._guard("Moment Finder", operation)

    def open_render_history(self, *, recall_index=None):
        """Inspect bounded 20-entry Render Take History and optionally 1-click recall settings (L1-06)."""
        from . import render_history

        def operation():
            ws = getattr(self, "_demo_workspace", None)
            entries = list(getattr(ws, "render_history", ()) or ()) if ws is not None else []
            if not entries:
                self.status_text.set("Render Take History: no recorded takes in this workspace yet.")
                return None
            if recall_index is not None and 0 <= int(recall_index) < len(entries):
                recalled = render_history.recall_settings(entries[int(recall_index)])
                self._last_recalled_render_settings = recalled
                self.status_text.set(
                    f"Recalled render settings: {recalled.get('preset_summary') or recalled.get('codec')}."
                )
                return recalled
            latest = entries[0]
            self.status_text.set(
                f"Render Take History: {len(entries)} saved takes (latest: {latest.preset_summary or latest.codec})."
            )
            return entries

        return self._guard("Render Take History", operation)

    # -- Stage Collab ------------------------------------------------------------

    def _init_collab(self):
        """The Stage Collab seat; idle (no thread, no socket) until a room is hosted or joined."""
        from .collab_session import CollabSession
        from .settings import CollabPrefs, load_collab_prefs
        try:
            prefs = load_collab_prefs()
        except (OSError, ValueError):
            prefs = CollabPrefs()
        self.collab_prefs = prefs
        self._collab_bridge = None
        self.collab_session = CollabSession(
            display_name=prefs.collab_display_name, relay_url=prefs.collab_relay_url,
            lan_port=prefs.collab_lan_port, publisher=self._publish_collab_block,
            camera_getter=self._collab_camera_pose, camera_setter=self._collab_move_camera,
            model_checker=self._collab_model_available, on_project_changed=self._collab_project_changed,
            map_getter=lambda: getattr(self.controller, "_stage_map", None) or "",
            # The game follows a peer's camera itself every frame from DLYPER01.
            native_follow=True)
        self.collab_session.app = self

    def _poll_collab(self):
        session = getattr(self, "collab_session", None)
        if session is None:
            return
        from .editor_publication import _bridge
        bridge = _bridge(self)
        if bridge is not self._collab_bridge:
            # A game was launched, restarted or closed: its mapping starts without
            # the room, so publish DLYPER01 to the new one on this poll.
            self._collab_bridge = bridge
            session.republish()
        try:
            session.poll(self)
        except Exception:
            LOG.exception("Stage Collab poll failed; the room keeps running.")
        window = getattr(self, "_stage_collab_window", None)
        if window is not None:
            window.refresh_if_due()

    def _open_stage_collab(self):
        from . import collab_ui
        collab_ui.open_stage_collab_window(self)

    def _publish_collab_block(self, data):
        """DLYPER01 into the live game's mapping. False while no game runs, so the
        session publishes it again once one is attached."""
        from .editor_publication import _bridge
        bridge = _bridge(self)
        publish = getattr(bridge, "publish_collab_state", None)
        if not callable(publish):
            self._collab_bridge = None
            return False
        self._collab_bridge = bridge
        publish(data)
        return True

    def _collab_camera_pose(self):
        """The live native camera as [x, y, z, pitch, yaw, roll, fov], or None."""
        if self._collab_bridge is None:
            return None
        from .editor_dispatch import _live_camera_pose
        pose = _live_camera_pose(self)
        if pose is None:
            return None
        fov = None
        try:
            live_fov = float((self._collab_bridge.status() or {}).get("applied_fov", 0.0))
            if math.isfinite(live_fov) and 1.0 < live_fov < 179.0:
                fov = live_fov
        except Exception:
            fov = None
        if fov is None:
            keys = self.project.keyframes
            fov = keys[-1].fov if keys else 90.0
        return [*pose[0], *pose[1], fov]

    def _collab_move_camera(self, pose, force=False):
        """Jump / follow / summon: teleport the paused camera; the shot and Undo stay as they are.

        Following streams poses at the session's ``FOLLOW_INTERVAL_S``; the
        teleport runs at most that often. ``force`` (Jump, Summon, the last
        Follow step) always goes through."""
        if self.busy or self.playing or getattr(self, "preview_attach", False):
            return
        now = time.monotonic()
        interval = getattr(self.collab_session, "FOLLOW_INTERVAL_S", 0.2) * 0.9
        if not force and now - getattr(self, "_collab_camera_moved", 0.0) < interval:
            return
        self._collab_camera_moved = now
        target = {"x": pose[0], "y": pose[1], "z": pose[2], "pitch": pose[3], "yaw": pose[4], "roll": pose[5]}
        project = self.project
        from .editor_publication import _value
        shot_time = float(_value(self, "shot_time", 0) or 0)
        self._submit("Moving to a collaborator's view",
                     lambda: self.controller.focus_paused_camera(project, shot_time, target))

    def _collab_model_available(self, model):
        """Whether a remote placed model is in this install's catalog (True when unknown)."""
        catalog = getattr(self, "_vpk_catalog", None)
        if catalog is None:
            return True
        models = getattr(self, "_collab_catalog_models", None)
        if models is None or models[0] is not catalog:
            from .vpk_models import canonical_model_path
            known = {canonical_model_path(row.model).casefold() for row in catalog.rows}
            models = self._collab_catalog_models = (catalog, known)
        from .vpk_models import canonical_model_path
        low = canonical_model_path(model).casefold()
        return low in models[1] or low.startswith(("models/heroes", "models/npc"))

    def _collab_project_changed(self, project, domains):
        """A collaborator changed the Stage: refresh the desktop and republish to the game."""
        self._title()
        if "scene" in domains or "anim" in domains:
            self._native_object_cache = None
            refresh = getattr(self, "_refresh_objects", None)
            if callable(refresh):
                refresh()
        if "cameras" in domains:
            # A collaborator's camera edit re-indexes the keys: rebuild the
            # camera tree and the native editor's camera list.
            self._native_editor_config_cache = None
            self._native_camera_selected = None
            try:
                # No re-selection: selecting a key would also move this user's playhead.
                self._refresh_keys()
            except Exception:
                LOG.debug("Stage Collab camera refresh deferred", exc_info=True)
        if "weather" in domains:
            refresh = getattr(self, "_refresh_weather", None)
            if callable(refresh):
                refresh()
            try:
                from .editor_dispatch import prepare_sky
                prepare_sky(self, project.weather)
                self.controller.set_native_weather(project.weather, project.start_tick)
            except Exception:
                LOG.debug("Stage Collab weather publish deferred", exc_info=True)
        if hasattr(self, "native_editor_active"):
            editor_session.configure(self)

    def _toggle_log(self):
        if self.show_log.get():
            self.log_dialog.deiconify()
            self.log_dialog.lift()
        else:
            self.log_dialog.withdraw()

    def _close_log(self):
        self.show_log.set(False)
        self.log_dialog.withdraw()

    def _on_close(self, discard_confirmed=False):
        cancel_index = getattr(self, "_replay_index_cancel", None)
        if cancel_index is not None:
            cancel_index.set()
        collab_win = getattr(self, "_stage_collab_window", None)
        if collab_win is not None:
            try:
                collab_win.close()
            except Exception:
                pass
        fc_win = getattr(self, "_face_capture_window", None)
        if fc_win is not None:
            try:
                fc_win.close()
            except Exception:
                pass
        player = getattr(self, "_anim_audio_player", None)
        if player is not None:
            try:
                player.stop()
            except Exception:
                LOG.debug("Anim audio stop failed while closing", exc_info=True)
        self._cancel_blender_export()
        if self.busy:
            messagebox.showinfo("Operation in progress", "Wait for the current operation to finish before closing Dolly.", parent=self.root)
            return
        if _settle_recording(self, "closing", lambda: self._on_close(discard_confirmed)):
            return
        # Whether the unsaved-changes question was already answered for this close.
        self._discard_asked = bool(discard_confirmed)
        # Whether controller.close has run for this close (CloseFlow.tla).
        self._close_submitted = False
        # Record the user's intent to close now, so a failure in any teardown
        # step (for example the game already exited) still closes the window
        # instead of stacking an error dialog behind an unclosable app.
        self._closing = True
        if self.playing:
            self._submit(CLOSE_STEPS[0], self.controller.stop, lambda _result: self._finish_close())
        else:
            self._finish_close()

    def _finish_close(self):
        self.playing = False
        if not getattr(self, "_discard_asked", False) and not self._allow_discard():
            # The user chose to keep editing; cancel the pending close intent.
            self._closing = False
            return
        self._discard_asked = True
        editor_session.close(self)
        if self._submit(CLOSE_STEPS[1], self.controller.close, lambda _result: self._destroy()):
            self._close_submitted = True
        else:
            # Work started while the save question was open; close once it ends.
            self.root.after(100, self._retry_close)

    def _retry_close(self):
        if (self.closed or not getattr(self, "_closing", False) or not getattr(self, "_discard_asked", False)
                or getattr(self, "_close_submitted", False)):
            return  # Closed, kept open, or a newer close took over.
        if self.busy:
            self.root.after(100, self._retry_close)
        else:
            self._finish_close()

    def _close_after_failure(self):
        """Finish a requested close after a teardown step failed.

        The controller close restores gameinfo and hands off deployment cleanup;
        it must still run, but even if it reports a problem the window closes.
        Run it on the worker when possible and fall back to a direct close so the
        window can never be left open.
        """
        self.playing = False
        self.busy = False
        if not getattr(self, "_discard_asked", False):
            # The failed step ran before the unsaved-changes question; a
            # failure must not close Dolly over an unsaved shot unasked.
            if not self._allow_discard():
                self._closing = False
                return
            self._discard_asked = True
        if getattr(self, "_close_submitted", False):
            # controller.close itself failed. It can fail every time (a pending
            # gameinfo conflict raises on each restore); retrying would loop
            # forever. Its cleanup handoff already ran in its finally block,
            # and the next Dolly start recovers anything left.
            LOG.warning("Closing Dolly after the replay connection close failed.")
            self._destroy()
            return
        self._close_submitted = True
        if self._submit(CLOSE_STEPS[1], self.controller.close,
                        lambda _result: self._destroy()):
            return
        if self.busy:
            # Work started while the save question was open; never close the
            # replay connection beside it. Close once it ends.
            self._close_submitted = False
            self.root.after(100, self._retry_close)
            return
        try:
            self.controller.close()
        except Exception:  # noqa: BLE001 - the window must close regardless
            LOG.exception("Ignoring controller close failure while closing the window")
        self._destroy()

    def _destroy(self):
        fc_win = getattr(self, "_face_capture_window", None)
        if fc_win is not None:
            try:
                fc_win.close()
            except Exception:
                LOG.debug("Face capture window cleanup failed during shutdown", exc_info=True)
        for mod_name, fn_name in (
            ("dolly.face_capture", "shutdown_all_receivers"),
            ("dolly.webcam_face", "shutdown_all_trackers"),
        ):
            mod = sys.modules.get(mod_name)
            if mod is not None:
                fn = getattr(mod, fn_name, None)
                if callable(fn):
                    try:
                        fn()
                    except Exception:
                        LOG.debug("Face capture backend shutdown failed", exc_info=True)
        self._close_anim_audio()
        session = getattr(self, "collab_session", None)
        if session is not None:
            try:
                session.shutdown()
            except Exception:
                LOG.debug("Stage Collab shutdown failed", exc_info=True)
        presence = getattr(self, "_discord_presence", None)
        if presence is not None:
            try:
                presence.close()
            except Exception:
                LOG.debug("Discord presence shutdown unavailable", exc_info=True)
        editor_session.close(self)
        self.capture_generation += 1
        self.hotkey_enabled.set(False)
        if self.capture_hotkey is not None:
            try:
                self.capture_hotkey.stop()
            except Exception:
                LOG.exception("Capture shortcut cleanup failed during editor shutdown")
            self.capture_hotkey = None
        self.closed = True
        sfx_cancel = getattr(self, "_sfx_ref_cancel", None)
        if sfx_cancel is not None:
            sfx_cancel.set()
        for worker in getattr(self, "_sfx_ref_threads", ()):
            if worker.is_alive():
                worker.join(timeout=2.0)
        self.operations.shutdown()
        # A page switch may still have its window fit waiting for idle.
        for name in ("_fit_job", "_refit_job"):
            job = getattr(self, name, None)
            if job is not None:
                try:
                    self.root.after_cancel(job)
                except tk.TclError:
                    pass
                setattr(self, name, None)
        self.root.destroy()


def _clock(seconds):
    """m:ss for a span of the shot."""
    whole = max(int(round(seconds)), 0)
    return f"{whole // 60}:{whole % 60:02d}"


def _run_file_dialog(app, opener, *args, **kwargs):
    """Run a native Tk file dialog safely over Dolly's frameless WindowChrome.

    Releases any active Tk menu grab first so Win32's modal dialog never
    interleaves with a Tk grab, lets a minimized frameless window finish
    restoring before the modal disables it, and on exit guarantees the owner
    HWND is re-enabled, restyled, repainted (including WS_EX_LAYERED child
    sheets), and brought back to the foreground.
    """
    from .ui.stage_page import refresh_retained_surfaces
    root = getattr(app, "root", None)
    hwnd = None
    user32 = None
    was_visible = False
    if root is not None:
        try:
            grab = root.grab_current()
            if grab is not None:
                grab.grab_release()
        except (tk.TclError, AttributeError):
            pass
        try:
            was_visible = str(root.wm_state()) != "withdrawn"
        except (tk.TclError, AttributeError):
            was_visible = False
        if sys.platform == "win32" and was_visible:
            try:
                import ctypes
                from ctypes import wintypes
                user32 = ctypes.WinDLL("user32")
                user32.IsIconic.argtypes = (wintypes.HWND,)
                user32.IsIconic.restype = wintypes.BOOL
                user32.EnableWindow.argtypes = (wintypes.HWND, wintypes.BOOL)
                user32.EnableWindow.restype = wintypes.BOOL
                user32.BringWindowToTop.argtypes = (wintypes.HWND,)
                user32.BringWindowToTop.restype = wintypes.BOOL
                user32.SetForegroundWindow.argtypes = (wintypes.HWND,)
                user32.SetForegroundWindow.restype = wintypes.BOOL
                wc = getattr(app, "window_chrome", None)
                raw_hwnd = (getattr(wc.hwnd, "value", wc.hwnd)
                            if (wc is not None and wc.active and wc.hwnd)
                            else int(root.wm_frame(), 16))
                if raw_hwnd:
                    hwnd = wintypes.HWND(raw_hwnd)
                    if user32.IsIconic(hwnd) and wc is not None:
                        ensure = getattr(wc, "ensure_restored", None)
                        if callable(ensure):
                            ensure()
                        else:
                            wc.restore()
                    user32.EnableWindow(hwnd, True)
                    if not user32.IsIconic(hwnd):
                        user32.BringWindowToTop(hwnd)
                        user32.SetForegroundWindow(hwnd)
            except Exception:
                hwnd = None
                user32 = None
    try:
        return opener(*args, **kwargs)
    finally:
        if root is not None:
            try:
                grab = root.grab_current()
                if grab is not None:
                    grab.grab_release()
            except (tk.TclError, AttributeError):
                pass
            if user32 is not None and hwnd is not None:
                try:
                    user32.EnableWindow(hwnd, True)
                    if not user32.IsIconic(hwnd):
                        user32.BringWindowToTop(hwnd)
                        user32.SetForegroundWindow(hwnd)
                except Exception:
                    pass
            wc = getattr(app, "window_chrome", None)
            if wc is not None and wc.active:
                wc.restyle()
            iconic = False
            if user32 is not None and hwnd is not None and was_visible:
                try:
                    iconic = bool(user32.IsIconic(hwnd))
                    if not iconic:
                        user32.BringWindowToTop(hwnd)
                        user32.SetForegroundWindow(hwnd)
                except Exception:
                    pass
            if was_visible and not iconic:
                try:
                    if str(root.wm_state()) not in ("withdrawn", "iconic"):
                        root.lift()
                        root.focus_force()
                except (tk.TclError, AttributeError):
                    pass
                refresh_retained_surfaces(root)
                try:
                    root.after_idle(lambda r=root: refresh_retained_surfaces(r))
                except (tk.TclError, AttributeError):
                    pass


def main(*, initial_shot=None):
    # Before the first window: Windows then draws Dolly at the display's real
    # DPI (sharp) and Tk reports it, so every design size scales by ui_scale.
    LOG.info("DPI aware: %s", enable_dpi_awareness())
    root = tk.Tk()
    app = None
    try:
        app = DollyApp(root)
        app.start_discord_presence()
        app._prewarm_auto_encoder()
        from .update_ui import UpdateUI
        app.update_manager = UpdateUI(app, skip_startup="--updated" in sys.argv)
        if initial_shot:
            target = Path(initial_shot)
            root.after_idle(lambda p=target: app.open_path(p))
        root.mainloop()
    finally:
        # USER-ADDITIONS UPDATE 20: Windows must never call Dolly's window procedure once Python
        # stops running the window, and a failed start must not leave it invisible.
        window_chrome.release(root)
        if app is not None and app._discord_presence is not None:
            app._discord_presence.close()


if __name__ == "__main__":
    main()
