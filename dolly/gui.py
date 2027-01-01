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

from . import (
    __version__, attach_camera, dialogs, editor_session, gui_layout, player_layer, screenshot_ui,
    ui_theme,
)
from .ui import (art, chrome, controls_page, export_page, fonts, library_page as replay_page,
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
_QUIET_SESSION = {"Game not connected", "Game not launched", "Game closed"}
_SETTINGS_COMMIT = threading.Lock()
MOVIE_STOP_ATTEMPTS = 3
TAKE_RESTORE_ATTEMPTS = 3
GAME_EXIT_CLEANUP_ATTEMPTS = 3
CLOSE_STEPS = ("Stopping before closing", "Closing replay connection")
MOVIE_STOP_HELD = (
    "Deadlock did not confirm that the movie audio recording stopped after {attempts} tries, "
    "so it may still be writing the WAV. Dolly kept the recording and stopped retrying on its own. "
    "When Deadlock is responsive again, press Finish recording to try once more.")


def _note_movie_stop_failure(app, audio) -> int:
    previous = getattr(app, "_movie_stop_failures", None)
    attempts = previous[1] + 1 if previous is not None and previous[0] is audio else 1
    app._movie_stop_failures = (audio, attempts)
    return attempts


def recording_progress_text(app, status):
    tracker = getattr(app, "_take_progress", None)
    if tracker is None:
        return None
    line = tracker.update(status)
    if (line is None or tracker.total is None or status.get("capture_waiting")
            or getattr(getattr(app, "video_export", None), "_capture_only", False) is True):
        return None
    dropped = max(0, int(status.get("frames_dropped") or 0))
    return "Recording · " + line + (f" · {dropped:,} missed frames" if dropped else "")


def follow_progress_in_footer(app, progress):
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
    return bool(status and status.get("stage_map") and status.get("game_running") is not False)


STAGE_GAME_AUDIO_HINT = "Stage mode uses Reference SFX (.wav) instead of live game audio."


def stage_sfx_only(stage, app) -> bool:
    ticked = getattr(app, "video_sfx_ref", None)
    return bool(stage) and ticked is not None and bool(ticked.get())


def stage_take_speed(fixed_step, speed, stage):
    return float(speed) if fixed_step or stage else 1.0


def export_shutter(app, fps, speed, *, pov=False):
    from . import shutter
    requested = shutter.parse_samples(getattr(app, "video_shutter_samples", None).get()
                                      if getattr(app, "video_shutter_samples", None) is not None else 1)
    angle = shutter.parse_angle(getattr(app, "video_shutter_angle", None).get()
                                if getattr(app, "video_shutter_angle", None) is not None else 180)
    players = getattr(app, "video_layer_players", None)
    npcs = getattr(app, "video_layer_npcs", None)
    players_hdr = getattr(app, "video_aov_players_hdr", None)
    frozen = getattr(app, "frozen", None)
    if (requested == 1 or not bool(app.video_fixed_step.get())
            or (not pov and frozen is not None and frozen.get())):
        return 1, angle, 0.0
    project = None if pov else getattr(app, "project", None)
    slowest = shutter.min_speed(project, speed)
    uses_players = bool((players is not None and players.get())
                        or (npcs is not None and npcs.get())
                        or (players_hdr is not None and players_hdr.get()))
    max_fps = shutter.MAX_PLAYERS_ENGINE_FPS if uses_players else shutter.MAX_ENGINE_FPS
    return shutter.limit_samples(fps, slowest, requested, angle, max_engine_fps=max_fps), angle, slowest


def take_estimate_text(app):
    try:
        keys = app.project.keyframes
        stage = bool(getattr(app, "_stage_export", False))
        pov = (not stage and getattr(app, "video_source", None) is not None
               and app.video_source.get() == "Player POV")
        range_plan = {}
        if not stage:
            from .editor_publication import demo_range_plan
            range_plan = demo_range_plan(app)
        window = None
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
        aov_norm_est = getattr(app, "video_aov_normal_mode", None)
        layered = (
            any(getattr(app, name, None) is not None and getattr(app, name).get()
                for name in ("video_layer_world", "video_layer_players", "video_layer_npcs",
                             "video_layer_effects", "video_layer_sky", "video_aov_players_hdr",
                             "video_aov_emission", "video_aov_shadows"))
            or (aov_norm_est is not None and aov_norm_est.get() != "Off")
        )
        return capture_estimate.estimate_line(
            frames, capture_estimate.video_seconds(duration, speed, scaled, out_duration), rate,
            per_pass=layered)
    except (AttributeError, ValueError, TypeError, tk.TclError):
        return None


def movie_stop_held(app) -> bool:
    failures = getattr(app, "_movie_stop_failures", None)
    audio = getattr(app, "clip_audio", None)
    return (audio is not None and failures is not None and failures[0] is audio
            and failures[1] >= MOVIE_STOP_ATTEMPTS)


def _offer_fixed_step(app, title, exc) -> bool:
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
        app._when_idle(record_again)
    return True


def _settle_recording(app, doing, proceed) -> bool:
    def recording():
        exporter, controller = getattr(app, "video_export", None), getattr(app, "controller", None)
        return (exporter is not None and exporter.status().get("state") in ACTIVE_STATES
                and (controller is None or controller.status().get("game_running") is not False))
    if not recording():
        return False
    choice = messagebox.askchoice("Recording in progress",
                                  f"A recording is in progress. Finish it before {doing}?",
                                  "Finish", "Discard", parent=app.root)
    if choice is None:
        return True
    if app.busy:
        app.status_text.set("Please wait for the current operation to finish.")
        return True
    if not recording():
        return False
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


WEATHER_SLIDERS = {"intensity": 2, "build_up": 0, "gusts": 2, "wind_direction": 0, "wind_speed": 0,
                   "flake_size": 2, "density": 2, "coating": 2, "height_ceiling": 0,
                   "lens_amount": 2, "lens_size": 2, "lens_slide": 2, "lens_trails": 2,
                   "lens_refraction": 2, "lens_softness": 2, "lens_motion_reaction": 2,
                   "wet_ground": 2}
ATMOSPHERE_SLIDERS = {"fog_alpha": 2, "fog_start": 0, "fog_end": 0, "sky_yaw": 0, "sky_exposure": 2}


def _hex_colour(colour) -> str:
    return "#" + "".join(f"{max(0, min(255, round(float(c) * 255))):02X}" for c in colour[:3])


def _number(value: object) -> str:
    try:
        return f"{float(value):.9g}"
    except (ValueError, TypeError):
        return str(value)


def _replay_modified(modified_ns) -> str:
    try:
        return datetime.fromtimestamp(modified_ns / 1e9).strftime("%Y-%m-%d, %H:%M")
    except (OSError, OverflowError, ValueError):
        return ""


@contextmanager
def _history_group(app, key=None):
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


IDLE_REPLAY_HINT = "Launch the hideout, connect and initialize the unlocker before loading your replay."
IDLE_STAGE_HINT = "Choose a map and press START to open a live stage in Deadlock."


def _set_var(variable, value):
    try:
        current = variable.get()
    except (AttributeError, tk.TclError):
        variable.set(value)
        return
    if current != value:
        variable.set(value)


def _set_widget_state(widget, state):
    try:
        current = str(widget.cget("state"))
    except (AttributeError, tk.TclError):
        widget.configure(state=state)
        return
    if current != state:
        widget.configure(state=state)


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


class _ForwardProp:
    """Descriptor forwarding get/set to an attribute on a lazily initialized helper."""

    def __init__(self, owner_attr: str, field: str):
        self._owner_attr = owner_attr
        self._field = field

    def __get__(self, obj, objtype=None):
        return self if obj is None else getattr(getattr(obj, self._owner_attr), self._field)

    def __set__(self, obj, value):
        setattr(getattr(obj, self._owner_attr), self._field, value)


class DollyApp:
    @property
    def layer_pipeline(self):
        if "_layer_pipeline" not in self.__dict__:
            self._layer_pipeline = LayerPipeline()
        return self._layer_pipeline

    _pending_auto_play = _ForwardProp("layer_pipeline", "pending_auto_play")
    _auto_finish_layered = _ForwardProp("layer_pipeline", "auto_finish_layered")
    _take_playing_seen = _ForwardProp("layer_pipeline", "take_playing_seen")
    _pending_combine = _ForwardProp("layer_pipeline", "pending_combine")
    _pending_capture = _ForwardProp("layer_pipeline", "pending_capture")
    _pipeline_advance = _ForwardProp("layer_pipeline", "advance_pending")
    _base_capture = _ForwardProp("layer_pipeline", "base_capture")
    _layer_queue = _ForwardProp("layer_pipeline", "queue")
    _active_layer_take = _ForwardProp("layer_pipeline", "active_take")

    @property
    def operations(self):
        if "_operations" not in self.__dict__:
            self._operations = OperationQueue()
        return self._operations

    events = _ForwardProp("operations", "events")
    jobs = _ForwardProp("operations", "jobs")
    _dropped_logs = _ForwardProp("operations", "dropped_logs")
    closed = _ForwardProp("operations", "closed")
    busy = _ForwardProp("operations", "busy")

    def _init_vars(self, specs):
        for name, spec in specs.items():
            if isinstance(spec, bool):
                var = tk.BooleanVar(value=spec)
            elif isinstance(spec, float):
                var = tk.DoubleVar(value=spec)
            else:
                var = tk.StringVar(value=spec)
            setattr(self, name, var)

    def __init__(self, root: tk.Tk):
        self.root = root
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
        self._init_vars({
            "game_path": "", "demo_path": "", "protocol": "Netconsole",
            "camera_driver": "Native (experimental)",
            "status_text": "Choose a replay and press START to begin editing.",
            "session_text": "Game not connected", "driver_indicator": "DRIVER · NATIVE",
            "project_text": "Untitled shot", "busy_text": "",
            "start_tick": "0", "tick_rate": "64", "warmup_seconds": "2",
            "interpolation": NEW_SHOT_INTERPOLATION, "rotation": "shortest",
            "standard_aspect": "16:9", "lens_interpolation": "smooth",
            "confetti_enabled": False, "confetti_spawn_height": _number(CONFETTI_SPAWN_HEIGHT_DEFAULT),
            "confetti_despawn_on_ground": False,
            "particles_preset": PARTICLE_LABELS[PARTICLE_DEFAULT],
            "particles_intensity": _number(PARTICLE_INTENSITY_DEFAULT),
            "debug_view": debug_view_label(DEBUG_VIEW_DEFAULT),
            "weather_preset": weather_model.WEATHER_LABELS[weather_model.WEATHER_DEFAULT],
            "weather_include_effects": bool(weather_model.WEATHER_OFF.include_in_effects),
            "weather_hero_wakes": bool(weather_model.WEATHER_OFF.hero_wakes),
            "weather_hero_tracks": bool(weather_model.WEATHER_OFF.hero_tracks),
            "weather_quality": weather_model.WEATHER_QUALITY_LABELS[weather_model.WEATHER_QUALITY_DEFAULT],
            "weather_lens_rain": bool(weather_model.WEATHER_OFF.lens_rain),
            "fog_color_text": "", "sky_choice": skybox.SKY_LABELS[skybox.SKY_OFF], "sky_status": "",
            "scene_mode": "weather", "scene_object_search": "", "scene_object_category": "All",
            "scene_object_count": "0 / 64",
            "scene_catalog_status": "Open Objects and lights to browse Deadlock's stock models.",
            "selected_text": "No camera selected", "path_summary": "0 cameras · 0.00 s",
            "track_name": "", "track_mode": "linear", "restore_value": "",
            "track_time": "0", "track_value": "0", "setup_name": "", "setup_value": "1",
            "shot_time": 0.0, "time_text": "0", "speed": "1", "rate": "120", "smoothing": "Balanced",
            "frozen": False, "hide_hud": True, "seek_relief": True,
            "capture_mode": "Replay timing", "segment_seconds": "3", "show_coordinates": False,
        })
        self.weather_values = {name: tk.DoubleVar(value=getattr(weather_model.WEATHER_OFF, name))
                               for name in WEATHER_SLIDERS}
        self.atmosphere_values = {name: tk.DoubleVar(value=0.0) for name in ATMOSPHERE_SLIDERS}
        self.scene_object_vars = {
            "search": self.scene_object_search,
            **{k: tk.StringVar(value=v) for k, v in (
                ("name", ""), ("pos_x", "0"), ("pos_y", "0"), ("pos_z", "0"),
                ("ang_pitch", "0"), ("ang_yaw", "0"), ("ang_roll", "0"), ("scale", "1"),
                ("light_type", "Spot"), ("color_r", "1.00"), ("color_g", "0.85"), ("color_b", "0.65"),
            )},
            **{k: tk.DoubleVar(value=v) for k, v in (
                ("intensity", 3.0), ("radius", 640.0), ("inner_cone", 22.0),
                ("outer_cone", 42.0), ("softness", 0.0),
            )},
            **{k: tk.BooleanVar(value=v) for k, v in (
                ("cast_shadows", True), ("include_in_players", False), ("visible", True),
            )},
        }
        self._scene_selected = -1
        self._vpk_catalog = self._vpk_catalog_state = None
        self._vpk_catalog_error = ""
        self._vpk_thumbs_warmed = self._vpk_particles_started = False
        self.coordinates_dialog = self.camera_rigs_dialog = None
        self.key_vars = {field: tk.StringVar(value=("1.77777778" if field == "aspect_ratio" else "0")) for field in FIELDS}
        self._tick_rate_prompted = set()
        self.app_settings = self._load_app_settings()
        self._fast_replay_panel = None
        clean = getattr(self.controller, "clean_fast_replay_cache", None)
        if self.app_settings.game_path and callable(clean):
            clean(self.app_settings.game_path)
        _saved_ffmpeg = resolve_ffmpeg(self.app_settings.ffmpeg_path)
        _active_ffmpeg = _saved_ffmpeg or default_ffmpeg_path()
        self._init_vars({
            "allow_mod_overrides": bool(self.app_settings.allow_mod_overrides),
            "skip_game_mods": bool(self.app_settings.skip_game_mods),
            "classic_map_no_snow": bool(self.app_settings.classic_map_no_snow),
            "show_legacy_desktop_editors": bool(getattr(self.app_settings, "full_editor", False)),
            "video_path": str(default_video_path(
                self.project.name,
                Path(self.app_settings.export_folder) if self.app_settings.export_folder else None)),
            "video_source": "Camera path", "video_pov_duration": "10", "export_loop_range": False,
            "video_fps": "60", "video_bitrate": "20 Mbps",
            "video_codec": CODEC_BY_KEY[DEFAULT_CODEC_KEY][0],
            "video_format": dict(CONTAINER_CHOICES)[DEFAULT_CONTAINER],
            "player_processing": "Background", "players_scratch": "",
            "video_fixed_step": True, "video_shutter_samples": "Off", "video_shutter_angle": "180°",
            "video_shutter_profile": "Box", "video_shutter_centered": False,
            "video_shutter_linear": False, "video_odt_mode": "Deadlock", "video_lut_shaper": "sRGB",
            "video_depth": False, "video_depth_exr": False,
            "video_layer_world": False, "video_clean_world_plate": False,
            "video_world_hide_shadows": False, "video_players_edge_aa": True,
            "video_layer_players": False, "video_layer_npcs": False,
            "video_layer_effects": False, "video_layer_sky": False,
            "video_export_speed": "1",
            "ffmpeg_path": str(_active_ffmpeg) if _active_ffmpeg else "",
            "video_status_text": "Launch a replay to record video.",
            "video_game_audio": False, "video_reconstructed_audio": False,
            "video_ae_camera": False, "video_usd_camera": False, "video_hlae_camera": False, "video_sfx_ref": True,
            "video_output_template": file_ops.OUTPUT_TEMPLATE_PRESETS[0][0],
            "video_timing_sidecar": False, "video_save_project": False,
            "video_aov_beauty_hdr": False, "video_aov_players_hdr": False,
            "video_aov_normal_mode": "Off", "video_aov_emission": False,
            "video_aov_shadows": False, "video_aov_shadow_ao": False,
            "video_aov_compression": "ZIP16", "video_aov_multipart": False,
            "video_aov_crypto_hero": False, "video_aov_crypto_object": False,
            "video_aov_crypto_material": False,
            "reshade_runtime_path": getattr(self.app_settings, "reshade_runtime_path", ""),
            "reshade_status_text": "Choose the ReShade runtime to enable its in-game menu.",
            "replay_folder": self.app_settings.replay_folder,
            "launch_options": self.app_settings.launch_options,
        })
        self.full_editor = self.show_legacy_desktop_editors
        self._pov_project = self._take_range = self._fx_adopted_key = None
        self._player_encode_cancel = None
        self._player_encode_progress = 0
        self.video_depth.trace_add("write", self._sync_depth_controls)
        self._take_rates = capture_estimate.RateMemory()
        self._take_progress = capture_estimate.TakeProgress(self._take_rates)
        self.video_sfx_ref.trace_add("write", self._sync_sfx_ref_controls)
        for export_var_name in (
            "video_game_audio", "video_reconstructed_audio", "video_ae_camera",
            "video_usd_camera", "video_sfx_ref", "video_fixed_step", "video_fps",
            "video_export_speed", "video_bitrate", "video_codec",
        ):
            getattr(self, export_var_name).trace_add(
                "write", lambda *_args: self._publish_native_editor_state())
        self._output_template_presets = file_ops.OUTPUT_TEMPLATE_PRESETS
        self._take_sidecar_policy = self._sfx_ref_take = self.clip_audio = None
        self._pending_auto_play = self._auto_finish_layered = self._pipeline_advance = self._take_playing_seen = False
        self._take_play_speed = 1.0
        self._take_stage_speed = self._base_capture = self._active_layer_take = self._pending_combine = None
        self._stage_export = False
        self._layer_queue = []
        self.game_path.set(self.app_settings.game_path)
        self.demo_path.set(self.app_settings.demo_path)
        screenshot_ui.init(self)
        self.editor_move_speed = tk.StringVar(value=_number(self.app_settings.movement_speed))
        self.editor_sensitivity = tk.StringVar(value=_number(self.app_settings.mouse_sensitivity))
        self.replay_search = tk.StringVar()
        from dolly.replays import replay_sort_label
        from dolly.settings import load_replay_sort
        self._saved_replay_sort = load_replay_sort()
        self.replay_sort = tk.StringVar(value=replay_sort_label(self._saved_replay_sort))
        self.replay_sort.trace_add("write", lambda *_: self._save_replay_sort())
        from dolly.settings import load_custom_map_vpk, load_session_mode
        self._saved_session_mode = load_session_mode()
        self.session_mode = tk.StringVar(value=self._saved_session_mode[0])
        self.stage_map = tk.StringVar(value=self._saved_session_mode[1])
        self.custom_map_vpk = tk.StringVar(value=load_custom_map_vpk())
        self.custom_map_note = tk.StringVar(value="")
        self._refresh_custom_map_note()
        for variable in (self.session_mode, self.stage_map):
            variable.trace_add("write", lambda *_: self._session_mode_changed())
        self.replay_summary = tk.StringVar(value="Choose your replay folder.")
        self.startup_progress = tk.StringVar(value="Ready when you are.")
        self.startup_cancel = None
        self._session_origin = None
        self.native_editor_active = False
        self.attach_fields = None
        self.preview_attach = False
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
        self.root.geometry(self._main_size(1200, 810, centered=True))
        self._apply_main_minsize()
        self._build_window()
        self._refresh_project()
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        for key, name in (("f", "File"), ("F", "File"), ("e", "Edit"), ("E", "Edit")):
            self.root.bind(f"<Alt-KeyPress-{key}>", lambda _event, name=name: self.title_bar.open_menu(name))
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
        self._autosave_job = None
        self.root.after(80, self._poll)
        self.root.after(1500, self._tick_tracks_status)
        self.root.after(900, self._check_autosave_recovery)
        self._submit("Looking for Deadlock", _startup_scan, self._startup_scanned)

    def _px(self, value):
        return even_px(getattr(self, "ui_scale", 1.0), value)

    def _chars(self, count):
        return chars(self.root, count) if getattr(self, "ui_scale", 1.0) != 1.0 else count

    def _window_dimensions(self, width, height):
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = chrome.frame_size(menu=False)
        screen_width = max(self.root.winfo_screenwidth(), right - left)
        screen_height = max(self.root.winfo_screenheight(), bottom - top)
        return (min(self._px(width), right - left - frame_width, screen_width - self._px(40)),
                min(self._px(height), bottom - top - frame_height, screen_height - self._px(80)))

    def _window_size(self, width, height, *, centered=False):
        width, height = self._window_dimensions(width, height)
        if not centered:
            return f"{width}x{height}"
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = chrome.frame_size(menu=False)
        x = left + max(0, (right - left - width - frame_width) // 2)
        y = top + max(0, (bottom - top - height - frame_height) // 2)
        return f"{width}x{height}+{x}+{y}"

    def _frameless(self):
        window = getattr(self, "window_chrome", None)
        return bool(window is not None and window.frameless)

    def _frame_size(self):
        return (0, 0) if self._frameless() else chrome.frame_size(menu=False)

    def _bars_px(self):
        return window_bars.bars_px(getattr(self, "ui_scale", 1.0))

    def _main_dimensions(self, width, height):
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
        width, height = self._main_dimensions(width, height)
        if not centered:
            return f"{width}x{height}"
        left, top, right, bottom = chrome.work_area(self.root)
        frame_width, frame_height = self._frame_size()
        x = left + max(0, (right - left - width - frame_width) // 2)
        y = top + max(0, (bottom - top - height - frame_height) // 2)
        return f"{width}x{height}+{x}+{y}"

    def _caption_buttons_shown(self):
        window = getattr(self, "window_chrome", None)
        return window is None or window.frameless or window.skipped in ("quiet", "withdrawn")

    def _finish_window_chrome(self, event=None):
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
            self.title_bar.set_caption_buttons(False)
            self._apply_main_minsize()
            self.root.geometry(self._main_size(1200, 810, centered=True))
            chrome.style_title_bar(self.root)

    def _style(self):
        from . import gui_theme
        gui_theme.initialize(self.root)
        fonts.request_private_fonts(self.root, self.game_path.get())
        fonts.on_change(self.root, lambda: gui_theme.apply_display_fonts(self.root))

    def _request_display_fonts(self):
        if getattr(self, "_font_request_job", None) is not None:
            return

        def request():
            self._font_request_job = None
            fonts.request_private_fonts(self.root, self.game_path.get())
        self._font_request_job = self.root.after_idle(request)

    def _build_menu(self):
        def defer(fn):
            return lambda fn=fn: self.root.after_idle(fn)

        file_menu = self.file_menu = tk.Menu(self.root, tearoff=False)
        file_menu.add_command(label="New shot / scene", accelerator="Ctrl+N", command=defer(self.new))
        file_menu.add_command(label="Open shot / scene…", accelerator="Ctrl+O", command=defer(self.open))
        file_menu.add_command(label="Save", accelerator="Ctrl+S", command=defer(self.save))
        file_menu.add_command(label="Save as…", command=defer(lambda: self.save(save_as=True)))
        file_menu.add_command(label="Recover last autosave…", command=defer(self.recover_autosave))
        file_menu.add_command(label="Rename…", command=defer(self.rename))
        file_menu.add_separator()
        file_menu.add_command(label="Import shot pack (.dlypack)…",
                              command=defer(self.import_shot_pack))
        file_menu.add_command(label="Export shot pack (.dlypack)…",
                              command=defer(self.export_shot_pack))
        file_menu.add_command(label="Export Stage USD (.usda)…",
                              command=defer(self.export_stage_usd))
        file_menu.add_command(label="Export Animation Mod (.vpk)…",
                              command=defer(self.export_animation_mod))
        file_menu.add_separator()
        file_menu.add_command(label="Exit", command=self._on_close)
        self.edit_menu = tk.Menu(self.root, tearoff=False, postcommand=self._refresh_history_menu)
        self.edit_menu.add_command(label="Undo shot edit", accelerator="Ctrl+Z", command=self.undo_shot)
        self.edit_menu.add_command(label="Redo shot edit", accelerator="Ctrl+Y", command=self.redo_shot)

    def _build_window(self):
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
        style.layout("Navigation.TNotebook", [])
        from .ui.stacked_notebook import StackedNotebook
        self.notebook = StackedNotebook(workspace)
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
        self._playback_hosts = {}
        self.navigation = {}
        show_legacy = bool(self.show_legacy_desktop_editors.get())
        legacy_tabs = {self.camera_tab, self.cvar_tab, self.scene_tab}
        for title, icon, tab in (("Home", "home", self.setup_tab), ("Camera", "camera", self.camera_tab),
                                 ("Look", "look", self.cvar_tab), ("Scene", "scene", self.scene_tab),
                                 ("Export", "export", self.export_tab),
                                 ("Tools", "tools", self.tools_tab),
                                 ("Controls", "controls", self.controls_tab),
                                 ("Settings", "settings", self.settings_tab)):
            visible = show_legacy if tab in legacy_tabs else True
            self.notebook.add(tab, text=title, state="normal" if visible else "hidden")
            self.navigation[str(tab)] = self.sidebar.add_item(
                str(tab), title, icon, lambda page=tab: self._select_page(page), visible=visible)
        gui_layout.init_legacy_editor_stubs(self)
        self._build_setup()
        gui_layout.build_settings(self)
        self._build_keybinds()
        self._build_export()
        self._build_tools()
        gui_layout.build_playback(self, workspace)
        self._build_shell()
        self._apply_editor_mode()
        self._refresh_weather()
        self._refresh_citadel_dof()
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
            chrome.style_title_bar(self.root)

    def _build_shell(self):
        self.stop_action = ActionProxy("Stop / restore",
                                       lambda: self._session_operation("Stopping", self.controller.stop),
                                       label="STOP/RESTORE")
        self.stage.set_secondary(self.stop_action)
        self.stage.register_page(str(self.setup_tab), title=replay_page.TITLE, subtitle=replay_page.SUBTITLE,
                                 primary=self.play_replay_button)
        self._show_session_header()
        from .ui import studio_tools_page
        for tab, page in ((self.export_tab, export_page),
                          (self.tools_tab, studio_tools_page),
                          (self.controls_tab, controls_page), (self.settings_tab, settings_page)):
            self.stage.register_page(str(tab), title=page.TITLE, subtitle=page.SUBTITLE)
        self._register_built_legacy_headers()
        self.stage.set_rail_gutter(KitPage.GUTTER)
        self.stage.set_cancel(self.cancel_startup_button)
        self._log_link_text = tk.StringVar(value="Show log")
        self.show_log.trace_add("write", lambda *_args: self._log_link_text.set(
            "Hide log" if self.show_log.get() else "Show log"))
        self.stage.set_links((FooterLink("Open output folder", self._open_output_folder),
                              FooterLink(self._log_link_text, self._toggle_log_link),
                              FooterLink("Export Diagnostics", self._diagnostics),
                              FooterLink("Copy Crash ZIP", self._copy_diagnostics_zip)))
        self.stage.bind_progress(self.startup_bar)
        self.stage.bind_status(self._footer_status, (self.status_text, self.startup_progress, self.busy_text))
        self.stage.bind_session(self.session_text, _session_tone)
        self.stage.bind_context(self._shell_context, (self.busy_text,))
        self.status_label = self.stage.status_label
        self.game_path.trace_add("write", lambda *_args: self._request_display_fonts())
        self.game_path.trace_add("write", lambda *_args: self._refresh_seasonal_map_status())

    def _footer_status(self):
        starting = getattr(self, "startup_cancel", None) is not None
        text = self.startup_progress.get() if starting else self.status_text.get()
        if starting or getattr(self, "busy", False):
            return text, "busy"
        if self.status_text.get() and self.status_text.get() == getattr(self, "_status_error_text", None):
            return text, "error"
        return text, "ready"

    def _shell_context(self):
        return self.busy_text.get()

    def _toggle_log_link(self):
        self.show_log.set(not self.show_log.get())
        self._toggle_log()

    def _build_setup(self):
        gui_layout.build_library(self)

    def _legacy_tab_map(self):
        return {
            str(self.camera_tab): "camera",
            str(self.cvar_tab): "look",
            str(self.scene_tab): "scene",
        }

    def _register_legacy_header(self, kind):
        stage = getattr(self, "stage", None)
        if stage is None or not hasattr(stage, "register_page"):
            return
        if kind == "camera":
            from .ui import camera_page
            stage.register_page(str(self.camera_tab), title=camera_page.TITLE, subtitle=camera_page.SUBTITLE)
        elif kind == "look":
            from .ui import look_page
            stage.register_page(str(self.cvar_tab), title=look_page.TITLE, subtitle=look_page.SUBTITLE)
        elif kind == "scene":
            from .ui import scene_page
            stage.register_page(str(self.scene_tab), title=scene_page.TITLE, subtitle=scene_page.SUBTITLE)

    def _register_built_legacy_headers(self):
        for kind in getattr(self, "_legacy_tabs_built", ()):
            self._register_legacy_header(kind)

    def _ensure_legacy_tab_built(self, tab):
        built = getattr(self, "_legacy_tabs_built", None)
        if built is None:
            built = self._legacy_tabs_built = set()
        kind = self._legacy_tab_map().get(str(tab))
        if kind is None or kind in built:
            return False
        if kind == "camera":
            prev_idx = self._selection_index(getattr(self, "camera_tree", None))
            selected_time = (
                self.project.keyframes[prev_idx].time
                if prev_idx is not None and 0 <= prev_idx < len(self.project.keyframes)
                else None
            )
            gui_layout.build_camera(self)
            built.add("camera")
            self._register_legacy_header("camera")
            segment_entry = getattr(self, "segment_entry", None)
            if segment_entry is not None:
                replay_timing = self.capture_mode.get() == "Replay timing"
                segment_entry.configure(state="disabled" if replay_timing else "normal")
            self._refresh_keys(selected_time)
            roster = getattr(self, "attach_roster", None)
            if roster is not None:
                self._attach_roster_changed(roster)
            bones = getattr(self, "attach_bones", None)
            if bones is not None:
                self._attach_bones_changed(bones)
        elif kind == "look":
            prev_track = self._selection_index(getattr(self, "track_tree", None))
            if getattr(self, "fixed_dialog", None) is None:
                self._build_fixed_dialog()
            gui_layout.build_look(self)
            built.add("look")
            self._register_legacy_header("look")
            self._refresh_tracks(prev_track)
            self._refresh_fixed()
            status = getattr(self, "_poll_controller_status", None)
            if isinstance(status, dict):
                self._sync_debug_view_from_status(status)
        elif kind == "scene":
            gui_layout.build_scene(self)
            built.add("scene")
            self._register_legacy_header("scene")
            self._refresh_weather()
        return True

    def _ensure_legacy_editors_built(self):
        changed = False
        for tab in (self.camera_tab, self.cvar_tab, self.scene_tab):
            if self._ensure_legacy_tab_built(tab):
                changed = True
        return changed

    def _apply_editor_mode(self):
        show_legacy = bool(self.show_legacy_desktop_editors.get())
        legacy_tabs = (self.camera_tab, self.cvar_tab, self.scene_tab)
        if show_legacy:
            self._ensure_legacy_editors_built()
        else:
            current = self.notebook.select()
            if current in {str(tab) for tab in legacy_tabs}:
                self._select_page(self.setup_tab)
        state = "normal" if show_legacy else "hidden"
        for tab in legacy_tabs:
            self.notebook.tab(tab, state=state)
        sidebar = getattr(self, "sidebar", None)
        if sidebar is not None and hasattr(sidebar, "set_visible_items"):
            sidebar.set_visible_items({str(tab): show_legacy for tab in legacy_tabs})
        self._tab_changed()

    def _save_legacy_editors_preference(self):
        DollyApp._save_bool_pref(
            self, "full_editor", self.show_legacy_desktop_editors,
            "Save legacy desktop editors preference",
            on_ok=lambda _on: self._apply_editor_mode(),
            status=lambda on: (
                "Legacy desktop editors (Camera, Look, Scene) enabled."
                if on else
                "Legacy desktop editors hidden. Live editing happens inside Deadlock with F8."
            ),
        )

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
        self._ensure_legacy_tab_built(tab)
        if str(tab) == self.notebook.select():
            self._host_timeline(tab)
            return
        self._switching_tab = True
        try:
            self._fitted_tab = str(tab)
            self._last_synced_tab = str(tab)
            self.notebook.select(tab)
            self._tab_changed(animate_sidebar=False)
            page = self._tall_page(tab)
            if page is not None and getattr(page, "_dirty", False):
                try:
                    page.layout_now()
                except tk.TclError:
                    pass
            bd = getattr(self.root, "_dolly_backdrop", None)
            if bd is not None:
                try:
                    bd.sync()
                except Exception:
                    pass
            # Start the 144 Hz sidebar highlight slide right after switching the active frame.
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
        for name, page in (("camera_tab", "camera_page"), ("cvar_tab", "look_page"), ("scene_tab", "scene_page")):
            if hasattr(self, name) and str(tab) == str(getattr(self, name)):
                return getattr(self, page, None)
        return None

    def _fit_window_to_page(self, tab, *, shown=False):
        self._fitted_tab = str(tab)
        self._grown_window = None

    def _schedule_refit(self, tab, passes=3):
        self._refit_tab = (str(tab), passes)
        if getattr(self, "_refit_job", None) is None:
            self._refit_job = self.root.after_idle(self._refit)

    def _refit(self):
        self._refit_job = None
        tab, passes = self._refit_tab
        try:
            if self.notebook.select() != tab:
                return
            page = self._tall_page(tab)
            if page is None:
                return
            if page.winfo_width() != self.notebook.winfo_width() and passes > 1:
                self._schedule_refit(tab, passes - 1)
                return
            page.layout_now()
        except tk.TclError:
            return
        self._fit_window_to_page(tab, shown=True)

    def _host_timeline(self, tab):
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
        built_now = self._ensure_legacy_tab_built(selected)
        if _event is not None and not built_now and selected == getattr(self, "_last_synced_tab", None):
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
        if built_now:
            page = self._tall_page(selected)
            if page is not None:
                try:
                    page.layout_now()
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
            ws = self._active_demo_workspace()
            entries = getattr(ws, "render_history", None) or ()
            return [e.to_dict() if hasattr(e, "to_dict") else dict(e) for e in reversed(entries)]

        def _recall(row: dict):
            entry = render_history.RenderTakeEntry.from_dict(row) if isinstance(row, dict) else row
            settings = render_history.recall_settings(entry)
            self._apply_recalled_render_settings(settings)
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
            self._loop_range_locks_pov_duration = False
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
        self._loop_range_locks_pov_duration = bool(plan.get("on") and plan.get("ok"))
        combo = getattr(self, "video_pov_duration_combo", None)
        if combo is not None:
            combo.state(["disabled"] if self._loop_range_locks_pov_duration else ["!disabled"])

    def _pov_duration_changed(self, _event=None):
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

        def _radios(label_text, var, choices, pad_x=14):
            r = _row(label_text)
            for val, lbl in choices:
                tk.Radiobutton(
                    r, text=lbl, variable=var, value=val,
                    bg=BG_DARK, fg=TEXT, selectcolor=SURFACE,
                    activebackground=BG_DARK, activeforeground=TEXT,
                    font=(UI_FONT, 9),
                ).pack(side="left", padx=(0, pad_x))

        _radios("Render engine", engine_var, (("eevee", "EEVEE 5.3 (Real-Time NPR)"), ("cycles", "Cycles (Raytraced)")))
        _radios("Map look", variant_var, (
            ("current", "Current installed map"),
            ("classic_no_snow", "Classic (no snow)" + ("" if classic_ready else " [download in Settings]")),
        ), pad_x=12)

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
        ttk.Combobox(
            r_map, textvariable=map_display, state="readonly", width=44,
            values=tuple(map_labels.keys()),
        ).pack(side="left", fill="x", expand=True)

        _radios("Map textures", tex_var, (("1024", "1K Fast (recommended)"), ("0", "Full native (heavy VRAM)")))
        _radios("Slice padding", margin_var, (("400", "10 m (tight)"), ("600", "15 m (balanced)"), ("1200", "30 m (wide)")), pad_x=10)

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
            map_name, comp_w, comp_h = self._blender_scene_context()
            result_holder["options"] = blender_export.BlenderExportOptions(
                render_engine=engine_var.get(),
                map_variant=variant_var.get(),
                map_mode=map_labels.get(map_display.get(), "strict_frustum"),
                map_texture_max_size=int(tex_var.get()),
                visible_margin_u=float(margin_var.get()),
                fps=max(1.0, float(self.video_fps.get() or 60)),
                width=comp_w,
                height=comp_h,
                map_name=map_name,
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

    def _blender_scene_context(self) -> tuple[str, int, int]:
        from . import camera_export

        ctrl = getattr(self, "controller", None)
        map_name = str(getattr(ctrl, "_stage_map", "") or "").strip()
        aspect = float(getattr(getattr(self, "project", None), "standard_aspect", 16.0 / 9.0) or (16.0 / 9.0))
        ctrl_aspect = getattr(ctrl, "standard_aspect", None) if ctrl is not None else None
        if isinstance(ctrl_aspect, (int, float)) and ctrl_aspect > 0.1:
            aspect = float(ctrl_aspect)
        comp_w, comp_h = camera_export.comp_size(aspect)
        return map_name, int(comp_w), int(comp_h)

    def _export_blender(self, destination=None):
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
            map_name, comp_w, comp_h = self._blender_scene_context()
            opts = blender_export.BlenderExportOptions(
                fps=fps, width=comp_w, height=comp_h, map_name=map_name,
            )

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
        from . import camera_export
        jobs = []
        for attribute, export, suffix, label, extra in (
                ("_ae_camera_take", "export_jsx", "_camera.jsx", "After Effects camera", {"video": video.name}),
                ("_usd_camera_take", "export_usda", "_camera.usda", "USD camera", {}),
                ("_hlae_camera_take", "export_hlae_xml", "_camera.xml", "HLAE camera", {})):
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
        info = getattr(self, "video_audio_info", None)
        if info is None:
            return
        text = export_page.AUDIO_INFO
        if stage_sfx_only(getattr(self, "_stage_export", False), self):
            text = f"{STAGE_GAME_AUDIO_HINT} {text}"
        if getattr(info, "text", None) != text:
            info.configure(text=text)

    def _stage_sfx_take(self, stage, speed, project):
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
                "speed_keys": [{"time_s": k.time_s, "speed": k.speed, "ease": k.ease}
                               for k in getattr(project, "speed_keys", None) or ()]}

    def _export_stage_sfx(self, video):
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
            except Exception as exc:
                LOG.exception("Reference SFX failed")
                self._enqueue_log(f"Reference SFX was not written: {exc}")

        worker = threading.Thread(target=export_reference, name="dolly-stage-sfx", daemon=True)
        threads.append(worker)
        worker.start()

    def _remember_export_folder(self, _event=None):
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
            LOG.warning("Could not save the replay sort: %s", exc)

    def _refresh_custom_map_note(self):
        raw = self.custom_map_vpk.get().strip() if hasattr(self, "custom_map_vpk") else ""
        if not raw:
            if hasattr(self, "custom_map_note"):
                self.custom_map_note.set("")
            return
        try:
            from . import custom_maps
            spec = custom_maps.inspect_custom_map_vpk(
                raw, allow_mod_overrides=bool(getattr(self.app_settings, "allow_mod_overrides", False))
            )
            self.custom_map_note.set(spec.weather_note)
        except Exception:
            self.custom_map_note.set("")

    def _browse_custom_map(self):
        from tkinter import filedialog
        path = filedialog.askopenfilename(
            title="Select custom Source 2 map (.vpk)",
            filetypes=[("Source 2 Map VPK", "*.vpk"), ("All files", "*.*")],
        )
        if not path:
            return
        try:
            from . import custom_maps
            from .settings import save_custom_map_vpk
            allow = bool(getattr(self.app_settings, "allow_mod_overrides", False))
            spec = custom_maps.inspect_custom_map_vpk(path, allow_mod_overrides=allow)
            self.custom_map_vpk.set(str(spec.source_path))
            self.custom_map_note.set(spec.weather_note)
            save_custom_map_vpk(str(spec.source_path))
            self.status_text.set(f"Custom Stage map selected: {spec.map_name}")
        except Exception as exc:
            self._error("Custom map VPK", exc)

    def _clear_custom_map(self):
        from .settings import save_custom_map_vpk
        self.custom_map_vpk.set("")
        self.custom_map_note.set("")
        try:
            save_custom_map_vpk("")
        except Exception as exc:
            LOG.warning("Could not clear custom map preference: %s", exc)
        self.status_text.set("Using stock Stage map.")

    def _session_mode_changed(self):
        from dolly.settings import normalize_session_mode, normalize_stage_map, save_session_mode
        chosen = (normalize_session_mode(self.session_mode.get()), normalize_stage_map(self.stage_map.get()))
        self._show_session_header()
        if chosen == self._saved_session_mode:
            return
        try:
            save_session_mode(*chosen)
            self._saved_session_mode = chosen
        except Exception as exc:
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

    def _save_bool_pref(self, field, var, title, *, on_ok=None, status=None):
        enabled = bool(var.get())
        try:
            self._commit_settings(**{field: enabled})
        except Exception as exc:
            var.set(getattr(self.app_settings, field))
            self._error(title, exc)
            return False
        if on_ok is not None:
            on_ok(enabled)
        if status is not None:
            self.status_text.set(status(enabled) if callable(status) else status)
        return True

    def _save_discord_preference(self):
        DollyApp._save_bool_pref(self, "discord_presence", self.discord_presence, "Save Discord preference",
                             on_ok=lambda _on: self._refresh_discord_presence())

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
        DollyApp._save_bool_pref(self, "nvidia_dlss", self.nvidia_dlss, "Save NVIDIA DLSS preference",
                             status="NVIDIA DLSS support preference saved for the next launch.")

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
        def _after(enabled):
            self._vpk_catalog = self._vpk_catalog_state = None
            if getattr(self, "scene_view", None) is not None and self.scene_mode.get() == "objects":
                self._refresh_scene_catalog()
        DollyApp._save_bool_pref(self, 
            "skip_game_mods", self.skip_game_mods, "Save vanilla assets preference", on_ok=_after,
            status=lambda on: ("The next launch will use stock assets only (installed mods skipped)." if on
                               else "The next launch will load installed mods as usual."),
        )

    def _refresh_seasonal_map_status(self):
        view = getattr(self, "library_view", None)
        if view is None or not hasattr(view, "refresh_seasonal_map"):
            return
        from . import seasonal_map
        game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
        view.refresh_seasonal_map(cache_ready=seasonal_map.cache_status(game_path=game or None)["ready"])

    def _save_classic_map_no_snow(self):
        def _after(enabled):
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
        DollyApp._save_bool_pref(self, "classic_map_no_snow", self.classic_map_no_snow,
                             "Save classic map preference", on_ok=_after)

    def _open_seasonal_map_dialog(self):
        from .ui.seasonal_map_dialog import open_seasonal_map_dialog
        game = self.game_path.get().strip() if hasattr(self, "game_path") else ""
        ready = open_seasonal_map_dialog(
            self.root, game_path=game or None, on_changed=self._refresh_seasonal_map_status)
        self._refresh_seasonal_map_status()
        if ready:
            self.status_text.set("Pre-winter Midtown & Hideout maps saved locally and ready for every launch.")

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
        if self.video_depth.get():
            self.video_fixed_step.set(True)
        else:
            self.video_depth_exr.set(False)

    def _sync_sfx_ref_controls(self, *_args):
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
        checkbox = getattr(self, "video_depth_exr_checkbox", None)
        if checkbox is not None:
            try:
                checkbox.configure(state="normal" if self.video_depth.get() else "disabled")
            except tk.TclError:
                pass
        if not self.video_depth.get() and self.video_depth_exr.get():
            self.video_depth_exr.set(False)

    def _layer_toggled(self):
        # Layer and multi-pass AOV takes must align with the color take frame
        # for frame, which only fixed-step engine pacing guarantees.
        if getattr(self, "_refreshing_aov", False):
            return
        aov_normal = getattr(self, "video_aov_normal_mode", None)
        aov_multipass = (
            bool(getattr(self, "video_aov_players_hdr", None) and self.video_aov_players_hdr.get())
            or bool(getattr(self, "video_aov_emission", None) and self.video_aov_emission.get())
            or bool(getattr(self, "video_aov_shadows", None) and self.video_aov_shadows.get())
            or (aov_normal is not None and aov_normal.get() != "Off")
        )
        if (self.video_layer_world.get() or self.video_layer_players.get()
                or (getattr(self, "video_layer_npcs", None) and self.video_layer_npcs.get())
                or self.video_layer_effects.get() or self.video_layer_sky.get()
                or aov_multipass):
            self.video_fixed_step.set(True)
        if not self.video_layer_world.get():
            self.video_clean_world_plate.set(False)
            if getattr(self, "video_world_hide_shadows", None) is not None:
                self.video_world_hide_shadows.set(False)
        clean_cb = getattr(self, "video_clean_world_checkbox", None)
        if clean_cb is not None:
            try:
                clean_cb.configure(state="normal" if self.video_layer_world.get() else "disabled")
            except tk.TclError:
                pass

    def _ffmpeg_available(self):
        return resolve_ffmpeg(self.ffmpeg_path.get().strip() or None) is not None

    def _format_changed(self):
        container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
        codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
        available = self._ffmpeg_available()
        if resolve_container(codec_key, container, ffmpeg_available=available) != container:
            self.video_codec.set(CODEC_BY_KEY[DEFAULT_CODEC_KEY][0])
            container = resolve_container(DEFAULT_CODEC_KEY, container, ffmpeg_available=available)
        self.video_format.set(dict(CONTAINER_CHOICES)[container])
        self._sync_video_extension()

    def _codec_changed(self):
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

    def _build_pov_project(self, range_plan: dict | None = None):
        if range_plan is None:
            from .editor_publication import demo_range_plan
            range_plan = demo_range_plan(self)
        use_range = bool(range_plan.get("on"))
        if use_range and not range_plan.get("ok"):
            raise ValueError(range_plan.get("reason") or "The In/Out range cannot be exported.")
        duration = (float(range_plan["seconds"]) if use_range
                    else float(self.video_pov_duration.get()))
        if not math.isfinite(duration) or not .1 <= duration <= 120:
            raise ValueError("Choose a POV duration between 0.1 and 120 replay seconds.")
        state = self.controller.status()
        tick = state.get("tick")
        if not use_range:
            bridge_fn = getattr(self.controller, "_native_bridge", None)
            bridge = bridge_fn() if callable(bridge_fn) else None
            if bridge is not None:
                try:
                    btick = bridge.status().get("tick")
                    if isinstance(btick, int) and not isinstance(btick, bool) and btick >= 0:
                        tick = btick
                except Exception:
                    pass
        if tick is None or not (state.get("game_ui_visible")
                                or state.get("game_follow_active")):
            raise ValueError("Select a hero in Follow before using Player POV.")
        if use_range:
            tick = int(range_plan["start_tick"])
        return Project(
            name="Player POV", start_tick=int(tick),
            confetti_enabled=self.project.confetti_enabled,
            confetti_spawn_height=self.project.confetti_spawn_height,
            confetti_despawn_on_ground=self.project.confetti_despawn_on_ground,
            particles_preset=self.project.particles_preset,
            particles_intensity=self.project.particles_intensity,
            weather=self.project.weather,
            hud_presets=self.project.hud_presets,
            tick_rate=self.project.tick_rate,
            keyframes=[Keyframe(0, 0, 0, 0, 0, 0, 0), Keyframe(duration, 0, 0, 0, 0, 0, 0)],
        )

    def _preview_pov(self, *, bake_after: bool = False):
        if self.busy:
            self.status_text.set("Finish the current operation before previewing Player POV.")
            return
        try:
            pov_proj = self._build_pov_project()
            speed = _finite(self.speed.get(), "Playback speed")
            if not .05 <= speed <= 4:
                speed = 1.0
        except (ValueError, RuntimeError) as exc:
            self._error("Preview POV", exc)
            return
        self._pending_pov_bake = pov_proj if bake_after else None
        submitted = self._submit(
            "Baking POV path" if bake_after else "Previewing Player POV",
            lambda: self.controller.preview_pov(pov_proj, speed=speed),
            lambda _res=None: None,
        )
        if submitted is False:
            self._pending_pov_bake = None

    def _bake_pov_to_camera_path(self):
        if self.busy:
            self.status_text.set("Finish the current operation before baking POV to Camera path.")
            return
        try:
            pov_proj = self._build_pov_project()
        except (ValueError, RuntimeError) as exc:
            self._error("Bake POV to camera path", exc)
            return
        samples = (self.controller.last_pov_samples()
                   if callable(getattr(self.controller, "last_pov_samples", None)) else [])
        details = getattr(self.controller, "_playback_details", None) or {}
        last_proj = details.get("project") if isinstance(details.get("project"), dict) else None
        last_keys = last_proj.get("keyframes") if isinstance(last_proj, dict) else None
        last_dur = (float(last_keys[-1].get("time", 0.0))
                    if isinstance(last_keys, list) and last_keys and isinstance(last_keys[-1], dict)
                    else None)
        same_segment = (
            details.get("camera_source") == "player_pov"
            and isinstance(last_proj, dict)
            and last_proj.get("start_tick") == pov_proj.start_tick
            and last_dur is not None
            and abs(last_dur - float(pov_proj.duration)) < 1e-3
            and len(samples) >= 4
        )
        if same_segment:
            self._apply_baked_pov_samples(pov_proj, samples)
            return
        # Run one clean preview pass over the POV segment, then bake automatically on finish.
        self._preview_pov(bake_after=True)

    def _apply_baked_pov_samples(self, pov_proj: Project, samples: list[dict]):
        from .proj_follow_wire import simplify_pov_samples_to_keyframes
        baked = simplify_pov_samples_to_keyframes(samples, pov_proj.duration, max_keys=24)
        if len(baked) < 2:
            self.status_text.set("Not enough POV samples were captured to bake a camera path.")
            return
        keys = [
            Keyframe(
                time=k["time"], x=k["x"], y=k["y"], z=k["z"],
                pitch=k["pitch"], yaw=k["yaw"], roll=k["roll"],
                fov=k.get("fov", 90.0),
            )
            for k in baked
        ]
        self.project.start_tick = int(pov_proj.start_tick)
        self.project.keyframes = keys
        if hasattr(self, "video_source"):
            self.video_source.set("Camera path")
            self._video_source_changed()
        if callable(getattr(self, "_refresh_project", None)):
            self._refresh_project()
        if callable(getattr(self, "_refresh_keys", None)):
            self._refresh_keys(0.0)
        if callable(getattr(self, "_mark_dirty", None)):
            self._mark_dirty()
        self._publish_native_editor_state()
        self.status_text.set(
            f"Baked {len(keys)} keyframes from Player POV into Camera path (editable in Curves)."
        )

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
            pov = (not stage and hasattr(self, "video_source")
                   and self.video_source.get() == "Player POV")
            self._pov_project = None
            bone_project = None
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
                    bone_project.start_tick = int(range_plan["start_tick"])
            if pov:
                self._pov_project = self._build_pov_project(range_plan)
            codec_key = CODEC_LABEL_TO_KEY.get(self.video_codec.get(), DEFAULT_CODEC_KEY)
            container = CONTAINER_LABEL_TO_KEY.get(self.video_format.get(), DEFAULT_CONTAINER)
            resolved = resolve_container(codec_key, container,
                                         ffmpeg_available=self._ffmpeg_available())
            if resolved != container:
                container = resolved
                self.video_format.set(dict(CONTAINER_CHOICES)[resolved])
            if self.video_path.get().strip():
                wanted = "." + container
                chosen = Path(self.video_path.get().strip())
                if chosen.suffix.lower() != wanted:
                    chosen = chosen.with_suffix(wanted)
                    self.video_path.set(str(chosen))
                    LOG.info("Output file extension set to %s for the selected format.", wanted)
            layers = tuple(name for name, var in (("world", self.video_layer_world),
                                                  ("players", self.video_layer_players),
                                                  ("npcs", getattr(self, "video_layer_npcs", None)),
                                                  ("effects", self.video_layer_effects),
                                                  ("sky", self.video_layer_sky))
                           if var is not None and var.get())
            shutter_samples, shutter_angle, shutter_min_speed = export_shutter(
                self, int(self.video_fps.get()), float(self.video_export_speed.get()), pov=pov)
            chosen_output = Path(self.video_path.get().strip())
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
            aov_profile = self._current_aov_profile()
            if aov_profile.players_hdr and "players" not in layers:
                layers = layers + ("players",)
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
                                                    for name in ("video_ae_camera", "video_usd_camera", "video_hlae_camera")),
                                   bundle_audio=bool(
                                       (self.video_game_audio.get()
                                        and not stage_sfx_only(stage, self))
                                       or self.video_reconstructed_audio.get()),
                                   container=container,
                                   clean_world_plate=bool(self.video_clean_world_plate.get()
                                                          and self.video_layer_world.get()),
                                   world_hide_shadows=bool(
                                       getattr(self, "video_world_hide_shadows", None)
                                       and self.video_world_hide_shadows.get()
                                       and self.video_layer_world.get()),
                                   players_edge_aa=bool(
                                       getattr(self, "video_players_edge_aa", None).get()
                                       if getattr(self, "video_players_edge_aa", None) is not None
                                       else True),
                                   shutter_samples=shutter_samples, shutter_angle=shutter_angle,
                                   shutter_min_speed=shutter_min_speed,
                                   write_timing_sidecar=write_sidecar,
                                   save_project_copy=save_proj,
                                   aov_profile=aov_profile).validated()
            self._take_sidecar_policy = (
                write_sidecar,
                save_proj,
                copy.deepcopy(self.project) if save_proj else None,
            )
            take_passes = ["color"]
            if getattr(options, "depth_exr", False):
                take_passes.append("depth_exr")
            elif getattr(options, "depth", False):
                take_passes.append("depth")
            take_passes.extend(getattr(options, "layers", ()) or ())
            if getattr(options, "bundle_audio", False):
                take_passes.append("audio")
            if getattr(options, "camera_track", False):
                take_passes.append("camera_track")
            self._pending_render_take_spec = {
                "codec": str(getattr(options, "codec", None) or DEFAULT_CODEC_KEY),
                "passes": tuple(take_passes),
                "fps": int(getattr(options, "fps", 60) or 60),
                "shutter_samples": int(getattr(options, "shutter_samples", 1) or 1),
                "shutter_angle": int(getattr(options, "shutter_angle", 180) or 180),
                "output_path": str(getattr(options, "path", "")),
                "shot_name": str(getattr(self.project, "name", "") or ""),
            }
            if "players" in options.layers or "npcs" in options.layers:
                self._player_layer_frames(options, project=bone_project)
            from .player_encode import resource_policy
            choice = getattr(self, 'player_processing', None)
            self._player_resource_mode = choice.get() if choice is not None else 'Background'
            resource_policy(self._player_resource_mode)
        except (ValueError, KeyError, OSError, RuntimeError) as exc:
            self._error("Record video", exc)
            return
        game_audio = bool(self.video_game_audio.get()) and not stage_sfx_only(stage, self)
        reconstructed = self.video_reconstructed_audio.get()
        if reconstructed and find_viewer() is None:
            if not ask_reconstructed_helper(self.root, size_mb=HELP_SIZE_MB):
                self.status_text.set(
                    "Reconstructed audio helper download cancelled; the video was not started.")
                return
        self._remember_export_folder()
        self._bone_take_project = copy.deepcopy(bone_project)
        project = self._pov_project or bone_project or (
            self.project.playable_copy() if self.project.is_playable_shot() else None)
        frozen = False if pov else self.frozen.get()
        if frozen and project is not None:
            self._warn_frozen_tracks()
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
            window = ((take_range["t0"], take_range["t1"]) if path_range
                      else (0.0, project.duration))
            take_out = speed_curve.window_seconds(
                project, *window, options.speed if options.fixed_step or stage else 1.0)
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
                                    ("_usd_camera_take", "video_usd_camera"),
                                    ("_hlae_camera_take", "video_hlae_camera")):
            ticked = getattr(self, variable, None)
            setattr(self, attribute, camera_take if ticked is not None and ticked.get() else None)
        self._sfx_ref_take = self._stage_sfx_take(stage, speed, camera_project)
        self._pending_auto_play = project is not None
        self._auto_finish_layered = project is not None
        queue = []
        for name in options.layers:
            if name in ("players", "npcs"):
                queue.append((name, "capture"))
                continue
            queue.append((name, "black"))
            if name == "effects":
                queue.append((name, "white"))
        aov_prof = getattr(options, "aov_profile", None)
        if aov_prof is not None:
            if aov_prof.normal_mode == "normal_ws":
                queue.append(("aov", "normal_ws"))
            if aov_prof.emission:
                queue.append(("aov", "emission"))
            if aov_prof.shadows:
                queue.append(("aov", "unshadowed"))
        has_aov = bool(aov_prof is not None and aov_prof.any_enabled())
        self._base_capture = options if (options.layers or queue or has_aov) else None
        self._layer_queue = queue
        self._active_layer_take = None
        self._publish_post_fx_hold()
        self._lost_frames_offer = None if options.fixed_step else "ready"
        self._take_playing_seen = False
        self._take_audit_seen = set()
        self._take_audit_reported = False
        controller = getattr(self, "controller", None)
        game_pid = getattr(controller, "game_pid", None)
        if callable(game_pid):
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
        was_auto = getattr(self, "_auto_finish_layered", False)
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
                        mux_bundled = getattr(self.video_export, "mux_bundled_anim_audio", None)
                        if callable(mux_bundled):
                            status = mux_bundled(status, getattr(audio, "video", None))
                except BaseException as exc:
                    try:
                        exited = self.controller.status().get("game_running") is False
                    except Exception:
                        exited = False
                    if exited and isinstance(exc, Exception):
                        if cancel or status.get("state") != "completed":
                            LOG.warning("Audio capture ended with the game: %s", exc)
                            return status
                        raise
                    movie = getattr(audio, "movie", None)
                    if (getattr(movie, "started", False) is True
                            and getattr(movie, "finished", True) is False):
                        self.clip_audio = audio
                        attempts = _note_movie_stop_failure(self, audio)
                        if attempts >= MOVIE_STOP_ATTEMPTS and isinstance(exc, Exception):
                            raise RuntimeError(MOVIE_STOP_HELD.format(attempts=attempts)) from exc
                    raise
            return status
        if (cancel or self.controller.status().get("playing")
                or (was_auto and getattr(self.video_export, "_capture_only", False) is True)):
            self._layer_queue = []
        done = self._video_operation_done
        if then is not None:
            def done(status):
                self._video_operation_done(status)
                then(status)
        return self._submit("Discarding recording" if cancel else "Finishing video recording",
                            finish, done)

    def _next_take_directory(self):
        base = getattr(self, "_base_capture", None)
        if base is not None:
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
                self.status_text.set("Color take saved. Recording the selected passes…")
            elif not self.layer_pipeline.is_active():
                self._finalize_pending_take_sidecar()
                self._record_completed_render_take(status)
        elif state in ("failed", "cancelled"):
            self._take_sidecar_policy = None
            self._pending_render_take_spec = None
            self._ae_camera_take = self._usd_camera_take = self._sfx_ref_take = None
            screenshot_ui.abandon(self)
            layered = self.layer_pipeline.failed()
            if layered:
                self._submit("Restoring scene layers", self._restore_scene_state,
                             lambda _: None)
        if self._pending_auto_play:
            if state == "recording":
                self._pending_auto_play = False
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
        aov_session = getattr(self.controller, "_aov_pass_session", None)
        if aov_session is not None and aov_session.has_pending_state():
            try:
                aov_session.restore_all(release_render_scale=True)
            except (RuntimeError, ValueError, OSError) as exc:
                LOG.warning("AOV pass settings could not all be restored: %s", exc)
                if strict:
                    errors.append("AOV pass settings: " + str(exc))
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
        self._pending_aov_finalize = None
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
        errors = []
        audio = self.clip_audio
        if audio is not None:
            try:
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

    def _current_aov_profile(self):
        from .aov_profile import AOV_PROFILE_DEFAULT, AovProfile
        normal_map = {
            "Off": "off",
            "World Normals (mat_debug)": "normal_ws",
            "Depth Normals (0-pass)": "depth_geometric",
        }
        comp_map = {"ZIP16": "zip", "ZIPS": "zips", "PIZ": "piz", "None": "none"}
        def _flag(attr):
            var = getattr(self, attr, None)
            return bool(var.get()) if var is not None else False
        norm_var = getattr(self, "video_aov_normal_mode", None)
        comp_var = getattr(self, "video_aov_compression", None)
        prof_var = getattr(self, "video_shutter_profile", None)
        odt_var = getattr(self, "video_odt_mode", None)
        shaper_var = getattr(self, "video_lut_shaper", None)
        normal_mode = normal_map.get(norm_var.get() if norm_var is not None else "Off", "off")
        compression = comp_map.get(comp_var.get() if comp_var is not None else "ZIP16", "zip")
        odt_map = {"Deadlock": "deadlock", "AgX": "agx", "ACES": "aces", "Custom LUT": "custom_lut"}
        shaper_map = {"sRGB": "srgb", "AgX Log": "agx_log", "ACEScct": "acescct"}
        shutter_profile = shutter_module.parse_profile(prof_var.get() if prof_var is not None else "Box")
        odt_mode = odt_map.get(odt_var.get() if odt_var is not None else "Deadlock", "deadlock")
        lut_shaper = shaper_map.get(shaper_var.get() if shaper_var is not None else "sRGB", "srgb")
        profile = AovProfile(
            beauty_hdr=_flag("video_aov_beauty_hdr"),
            players_hdr=_flag("video_aov_players_hdr"),
            normal_mode=normal_mode,
            emission=_flag("video_aov_emission"),
            shadows=_flag("video_aov_shadows"),
            include_ao_in_shadows=_flag("video_aov_shadow_ao"),
            compression=compression,
            multipart=_flag("video_aov_multipart"),
            crypto_hero=_flag("video_aov_crypto_hero"),
            crypto_object=_flag("video_aov_crypto_object"),
            crypto_material=_flag("video_aov_crypto_material"),
            shutter_linear=_flag("video_shutter_linear"),
            shutter_profile=shutter_profile,
            shutter_centered=_flag("video_shutter_centered"),
            odt_mode=odt_mode,
            lut_shaper=lut_shaper,
        )
        return AOV_PROFILE_DEFAULT if profile.is_default() else profile.validate()

    def _finalize_layered_take(self, base):
        aov_profile = getattr(base, "aov_profile", None)
        if aov_profile is not None and aov_profile.any_enabled():
            # Heavy EXR derivation / multi-part packing and console restoration
            # run on the background operation worker in _finish_layered_restore.
            self._pending_aov_finalize = base
        screenshot_ui.audit(self, base)
        DollyApp._finalize_pending_take_sidecar(self, base)
        DollyApp._record_completed_render_take(self, base=base)

    def _finish_layered_restore(self):
        folder = screenshot_ui.restore(self)
        pending = getattr(self, "_pending_aov_finalize", None)
        self._pending_aov_finalize = None
        if pending is not None:
            aov_profile = getattr(pending, "aov_profile", None)
            if aov_profile is not None and aov_profile.any_enabled():
                try:
                    from . import aov_export
                    aov_export.finalize_take_aovs(
                        pending.path.with_suffix(""), aov_profile, log=self._enqueue_log
                    )
                except Exception as exc:  # noqa: BLE001 - report clearly without losing color take
                    LOG.exception("AOV post-processing failed")
                    self._enqueue_log("AOV post-processing failed: " + str(exc))
        return folder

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
            restore=lambda: DollyApp._finish_layered_restore(self),
            restored=lambda folder: screenshot_ui.restored(self, folder),
        )

    def _report_take_audit(self, findings, *, final=False):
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
        try:
            from dolly.export_audit import audit_take
            report = audit_take(base.path.with_suffix(""), speed=self._audit_speed(base))
        except Exception:  # noqa: BLE001 - diagnostics must never fail an export
            LOG.exception("Take audit could not run")
            return
        self._report_take_audit(report.get("findings", ()), final=True)

    def _start_next_layer_take(self):
        layer, pass_name = self._layer_queue.pop(0)
        if pass_name == "capture":
            return self._start_player_capture(layer)
        base = self._base_capture
        folder = base.path.with_suffix("")
        suffix = base.path.suffix
        if layer == "aov":
            aov_dir = folder / "aov" / pass_name
            aov_dir.mkdir(parents=True, exist_ok=True)
            target = aov_dir / (pass_name + suffix)
            def configure_aov():
                self.controller.end_matte_layer()
                self.controller.reset_layer_modes()
                session = self.controller.aov_pass_session()
                session.pin_render_scale()
                if pass_name == "normal_ws":
                    session.begin_normal_ws()
                elif pass_name == "emission":
                    session.begin_emission()
                elif pass_name == "unshadowed":
                    session.begin_unshadowed(include_ao=base.aov_profile.include_ao_in_shadows)
                else:
                    raise ValueError(f"Unknown AOV pass: {pass_name!r}")
            options = VideoOptions(
                target, fps=base.fps, bitrate=base.bitrate, codec=base.codec,
                quality=base.quality, preset=base.preset, ffmpeg_path=base.ffmpeg_path,
                fixed_step=True, speed=base.speed, shot_only=True,
                full_resolution=True, container=base.container, auto_codec=base.auto_codec,
                shutter_samples=base.shutter_samples, shutter_angle=base.shutter_angle,
                shutter_min_speed=base.shutter_min_speed,
                aov_profile=base.aov_profile, aov_pass=pass_name, aov_dir=aov_dir,
            ).validated()
            return self._start_pass(layer, pass_name, options, configure_aov)
        white = pass_name == "white"
        def configure_layer():
            applied = self.controller.apply_layer_mode(
                layer, hide_shadows=bool(layer == "world" and getattr(base, "world_hide_shadows", False)))
            LOG.info("Layer take %s (%s pass) hidden classes: %s", layer, pass_name,
                     ", ".join(applied.get("hidden", ())))
            if layer in ("players", "effects"):
                self.controller.begin_matte_layer()
        if white:
            target = folder / layer / (layer + "_white" + suffix)
            options = self._pass_options(base, target, white_clear=True, shot_only=True,
                                         plate=layer + "_white" if layer == "effects" else layer)
        else:
            target = folder / (layer + suffix)
            layer_plate = "effects_black" if layer == "effects" else ("world" if layer == "sky" else layer)
            clean_world = bool((layer == "world" and base.clean_world_plate) or layer == "sky")
            options = self._pass_options(base, target, layers=(layer,),
                                         plate=layer_plate, clean_world_plate=clean_world)
        return self._start_pass(layer, pass_name, options, configure_layer)

    def _motion_blur_limit_text(self):
        from . import shutter
        try:
            fps = int(self.video_fps.get())
            speed = float(self.video_export_speed.get())
            pov = getattr(self, "video_source", None) is not None and self.video_source.get() == "Player POV"
            requested = shutter.parse_samples(self.video_shutter_samples.get())
            angle = shutter.parse_angle(self.video_shutter_angle.get())
            slowest = shutter.min_speed(None if pov else getattr(self, "project", None), speed)
            uses_players = bool(
                (getattr(self, "video_layer_players", None) and self.video_layer_players.get())
                or (getattr(self, "video_layer_npcs", None) and self.video_layer_npcs.get())
                or (getattr(self, "video_aov_players_hdr", None) and self.video_aov_players_hdr.get())
            )
            max_fps = shutter.MAX_PLAYERS_ENGINE_FPS if uses_players else shutter.MAX_ENGINE_FPS
            return shutter.limit_text(
                fps, slowest, requested,
                shutter.limit_samples(fps, slowest, requested, angle, max_engine_fps=max_fps),
                players_cap=uses_players,
            )
        except (AttributeError, ValueError, TypeError, tk.TclError):
            return ""

    def _audit_speed(self, base):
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
        from . import aov_profile
        base_aov = getattr(base, "aov_profile", aov_profile.AOV_PROFILE_DEFAULT)
        # H2: Forward shutter weighting, centering, scene-linear mode, and ODT to
        # auxiliary passes (with EXR pass toggles off) so World/Sky stay phase-locked
        # and tonemapped identically to Color, while Effects matte plates stay SDR
        # so exact 0.0 / 1.0 black/white difference keying is never compressed by ODT.
        matte_plate = plate in ("effects_black", "effects_white")
        pass_aov = aov_profile.AovProfile(
            shutter_linear=False if matte_plate else base_aov.shutter_linear,
            shutter_profile=base_aov.shutter_profile,
            shutter_centered=base_aov.shutter_centered,
            odt_mode=base_aov.odt_mode,
            lut_shaper=base_aov.lut_shaper,
        )
        return VideoOptions(target, fps=base.fps, bitrate=base.bitrate, codec=base.codec,
                            quality=base.quality, preset=base.preset, ffmpeg_path=base.ffmpeg_path,
                            fixed_step=True, speed=base.speed, layers=layers,
                            white_clear=white_clear, shot_only=shot_only,
                            full_resolution=base.full_resolution, container=base.container,
                            auto_codec=base.auto_codec, plate=plate,
                            clean_world_plate=clean_world_plate,
                            shutter_samples=base.shutter_samples, shutter_angle=base.shutter_angle,
                            shutter_min_speed=base.shutter_min_speed,
                            aov_profile=pass_aov).validated()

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
        speed_map = (speed_curve.project_map(project, base.speed)
                     if project is not None and getattr(project, "speed_keys", None) else None)
        return speed_map.min_speed if speed_map is not None else base.speed

    def _player_layer_frames(self, base, *, project=None):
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
        base = self._base_capture
        plan = getattr(base, "shutter_plan", shutter_module.OFF)
        sub_steps = plan.sub_steps if plan.active else 1
        player_layer.validate_engine_rate(
            base.fps,
            self._players_engine_speed(base, getattr(self, "_pov_project", None) or self.project),
            sub_steps=sub_steps,
        )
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
        out_frames = player_layer.reference_frame_count(
            base.path.with_suffix("") / base.path.name, base.fps)
        frames = out_frames * sub_steps
        dimensions = self.video_export.status()
        required_bytes = player_layer.check_capture_space(
            base.players_scratch or deployment, dimensions.get("width"), dimensions.get("height"), frames)
        LOG.info("Players capture raw storage estimate: %d bytes (%d sub-frames)", required_bytes, frames)
        def arm_capture():
            snow_begin = getattr(self.controller, "begin_snow_suppression", None)
            snow_end = getattr(self.controller, "end_snow_suppression", None)
            if callable(snow_begin):
                snow_begin()
            try:
                player_layer.begin_capture(deployment, owner_offset, frames, back_offset, fps=base.fps, speed=base.speed,
                                           scratch_root=base.players_scratch,
                                           output=base.path.with_suffix("") / layer / (layer + ".mov"),
                                           parent_offset=parent_offset,
                                           target="npcs" if layer == "npcs" else "players")
                if base.players_scratch is not None:
                    from .player_scratch import from_marker
                    LOG.info("%s scratch capture created: %s", layer.capitalize(), from_marker(deployment))
                player_layer.wait_until_armed(deployment)
            except BaseException:
                if callable(snow_end):
                    try:
                        snow_end()
                    except (RuntimeError, ValueError, OSError):
                        LOG.warning("Winter snow setting could not be restored after failed %s arm", layer)
                raise
        LOG.info("%s layer capture armed: %d frames, owner offset %d, back link %d, parent offset %s",
                 layer.capitalize(), frames, owner_offset, back_offset, parent_offset)
        folder = base.path.with_suffix("")
        target = folder / layer / (layer + base.path.suffix)
        target.parent.mkdir(parents=True, exist_ok=True)
        options = self._pass_options(base, target, shot_only=True, plate="players")
        return self._start_pass(layer, "capture", options, arm_capture, capture_only=True)

    def _finish_player_capture(self, layer):
        if getattr(self, "_still_run", None) is not None:
            return screenshot_ui.finish_player_capture(self, layer)
        base = self._base_capture
        if base is None:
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
        snow_end = getattr(self.controller, "end_snow_suppression", None)
        if callable(snow_end):
            try:
                snow_end()
            except (RuntimeError, ValueError, OSError):
                LOG.warning("Winter snow setting could not be restored after %s capture", layer)
        layer_dir = base.path.with_suffix("") / layer
        status = player_layer.wait_for_capture(deployment, timeout=180.0, request_id=request_id)
        if not status.startswith("complete"):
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
            plan = getattr(base, "shutter_plan", shutter_module.OFF)
            edge_aa = bool(getattr(base, "players_edge_aa", True))
            master = encode_in_worker(Path(ffmpeg), data_dir / player_layer.BUNDLE_NAME,
                layer_dir / (layer + ".mov"), fps=base.fps,
                resource_mode=getattr(self, '_player_resource_mode', 'Background'),
                cancel=self._player_encode_cancel,
                progress=lambda count: setattr(self, '_player_encode_progress', count),
                shutter_plan=plan if plan.active else None,
                edge_aa=edge_aa)
            if (layer == "players"
                    and getattr(base, "aov_profile", None) is not None
                    and base.aov_profile.players_hdr):
                exr_dir = base.path.with_suffix("") / "aov" / "players_hdr"
                player_layer.encode_bundle_exr(
                    data_dir / player_layer.BUNDLE_NAME,
                    exr_dir,
                    fps=base.fps,
                    compression=base.aov_profile.compression,
                    cancelled=lambda: bool(self._player_encode_cancel and self._player_encode_cancel.is_set()),
                    shutter_plan=plan if plan.active else None,
                    edge_aa=edge_aa,
                )
                LOG.info("Players linear HDR EXR sequence saved to %s", exr_dir)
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
        base = self._base_capture
        try:
            self.controller.end_matte_layer()
        except (RuntimeError, ValueError, OSError):
            LOG.warning("Matte post-processing could not be restored")
        if base is None:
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
                continue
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
        movie_held = movie_stop_held(self)
        situation = (state, bool(controller_status.get("connected")),
                     bool(controller_status.get("game_running")))
        tries = getattr(self, "_take_restore_tries", None)
        tried = tries[1] if tries is not None and tries[0] == situation else 0
        if state != previous:
            if state == "completed":
                if self.busy:
                    return
                if (self.clip_audio is not None
                        or getattr(self.video_export, "finish_pending", False) is True):
                    if not movie_held:
                        if (tried < TAKE_RESTORE_ATTEMPTS
                                and self._stop_video_recording() is not False):
                            self._take_restore_tries = (situation, tried + 1)
                        return
                else:
                    self._video_operation_done(status)
            elif state in ("failed", "cancelled") and not movie_held:
                if self.clip_audio is not None:
                    if not self.busy:
                        self._stop_video_recording(cancel=True)
                    return
                if state == "failed":
                    message = format_video_status(status)
                    self._log(message)
                    error = RuntimeError(status.get("error") or message)
                    if not _offer_fixed_step(self, "Recording", error):
                        self._error("Recording", error)
            self._last_video_state = state
        active = state in ACTIVE_STATES
        if active or state == previous == "completed":
            self._take_restore_tries = None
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
        if getattr(self, "_pending_pov_bake", None) is not None and not self.busy and not self.playing:
            details = getattr(self.controller, "_playback_details", None) or {}
            if (controller_status.get("playback_error")
                    or not controller_status.get("connected")
                    or (not controller_status.get("playing")
                        and not controller_status.get("shot_finished")
                        and "POV preview finished" not in controller_message
                        and details.get("camera_source") == "player_pov"
                        and details.get("error"))):
                self._pending_pov_bake = None
            elif (not controller_status.get("playing")
                  and details.get("pov_preview_only")
                  and (controller_status.get("shot_finished")
                       or "POV preview finished" in controller_message)):
                bake_proj = self._pending_pov_bake
                self._pending_pov_bake = None
                samples = (self.controller.last_pov_samples()
                           if callable(getattr(self.controller, "last_pov_samples", None)) else [])
                self._apply_baked_pov_samples(bake_proj, samples)
        if (active and getattr(self, "_auto_finish_layered", False) and state == "recording"
                and getattr(self, "_take_playing_seen", False)
                and not self.busy and not self.playing
                and (controller_status.get("shot_finished")
                     or "Native shot finished" in controller_message)):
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
        processing = getattr(self, '_player_encode_cancel', None) is not None
        cancel_text = "Cancel processing" if processing else "Discard recording"
        if str(self.video_cancel_button.cget("text")) != cancel_text:
            self.video_cancel_button.configure(text=cancel_text)
        _set_widget_state(self.video_cancel_button, "normal" if can_stop or processing else "disabled")
        if getattr(self, "blender_card", None) is not None:
            token = getattr(self, "_blender_cancel", None)
            exporting = token is not None and self.busy
            if token is not None and not self.busy:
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
        if getattr(self, "anim_mod_export_button", None) is not None:
            _set_widget_state(self.anim_mod_export_button,
                              "normal" if not active and not self.busy else "disabled")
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
                       getattr(self, "video_codec_combo", None),
                       getattr(self, "video_format_combo", None),
                       getattr(self, "player_processing_combo", None),
                       getattr(self, "video_speed_combo", None)):
            if widget is not None:
                _set_widget_state(widget, combo_state)
        pov_dur_combo = getattr(self, "video_pov_duration_combo", None)
        if pov_dur_combo is not None:
            loop_locked = bool(getattr(self, "_loop_range_locks_pov_duration", False))
            _set_widget_state(
                pov_dur_combo,
                "disabled" if active or self.busy or getattr(self, "_stage_export", False) or loop_locked else "normal",
            )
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
                       getattr(self, "video_hlae_camera_check", None),
                       getattr(self, "video_timing_sidecar_check", None),
                       getattr(self, "video_save_project_check", None)):
            if widget is not None:
                _set_widget_state(widget, check_state)
        tpl_combo = getattr(self, "video_output_template_combo", None)
        if tpl_combo is not None:
            _set_widget_state(tpl_combo, "disabled" if active or self.busy else "readonly")
        sfx_check = getattr(self, "video_sfx_ref_check", None)
        if sfx_check is not None:
            _set_widget_state(sfx_check, check_state if self._stage_export else "disabled")
        game_check = getattr(self, "video_game_audio_check", None)
        if game_check is not None and stage_sfx_only(self._stage_export, self):
            _set_widget_state(game_check, "disabled")
        DollyApp._sync_game_audio_hint(self)
        if self._stage_export:
            _set_var(self.video_reconstructed_audio, False)
            _set_widget_state(self.video_reconstructed_audio_check, "disabled")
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
        from dolly.reshade_setup import runtime_issue, runtime_version_label
        from dolly.runtime import application_root
        widget = getattr(self, "reshade_runtime_path", None)
        selection = (widget.get() if widget is not None
                     else self.app_settings.reshade_runtime_path).strip()
        issue = (runtime_issue(selection, application_root=application_root(), mtime_check_ttl=2.0)
                 if selection else None)
        runtime_label = (runtime_version_label(selection, mtime_check_ttl=2.0)
                         if selection and issue is None else "ReShade")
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
            native_msg = str(shade.get("message") or "").strip()
            prefix = native_msg if native_msg.startswith("ReShade ") and "ready" in native_msg.lower() else f"{runtime_label} ready."
            from dolly.reshade_setup import reshade_log_path, summarize_reshade_log_errors
            from dolly.settings import reshade_config_path
            log_info = summarize_reshade_log_errors(reshade_log_path(reshade_config_path()))
            if log_info.get("summary"):
                _set_var(self.reshade_status_text, prefix + " " + str(log_info["summary"]))
                sig = log_info.get("signature")
                if sig is not None and getattr(self, "_last_reshade_log_error_sig", None) != sig:
                    self._last_reshade_log_error_sig = sig
                    self._log("ReShade: " + str(log_info["summary"]))
                    for err_line in list(log_info.get("error_lines") or ())[:5]:
                        self._log("ReShade log: " + str(err_line))
            else:
                self._last_reshade_log_error_sig = None
                _set_var(self.reshade_status_text, prefix + " " + menu)
        elif state == 1:
            _set_var(self.reshade_status_text, f"Loading {runtime_label}…")
        elif not self.busy:
            if issue:
                _set_var(self.reshade_status_text, "ReShade unavailable: " + issue)
            elif selection and ready:
                _set_var(self.reshade_status_text, f"{runtime_label} selected. Press Enable ReShade to load it.")
            elif selection:
                _set_var(self.reshade_status_text, f"{runtime_label} selected. Launch a replay through Dolly, "
                                                   "then press Enable ReShade (a live session enables it automatically).")
            else:
                _set_var(self.reshade_status_text, "ReShade disabled. Choose any 64-bit ReShade 6.x add-on DLL to enable its in-game menu.")
        _set_widget_state(self.reshade_disable_button,
                          "normal" if ready and state in (1, 2) and not self.busy and not video_active else "disabled")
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
        from dolly.reshade_setup import runtime_issue, runtime_version_label
        from dolly.runtime import application_root
        text = str(selected).strip()
        self.reshade_runtime_path.set(text)
        issue = runtime_issue(text, application_root=application_root()) if text else None
        if issue:
            self.reshade_status_text.set("ReShade unavailable: " + issue)
            self._log("ReShade: " + issue)
            return False
        label = runtime_version_label(text) if text else "ReShade"
        try:
            self._commit_settings(reshade_runtime_path=text)
        except OSError as exc:
            self.reshade_status_text.set("Could not save the ReShade runtime selection: " + str(exc))
            return False
        bridge = self.controller._native_bridge()
        if recording_ready(self.controller.status()) and bridge is not None:
            self.reshade_status_text.set(f"{label} selected. Enabling it now…")
            self._configure_reshade(automatic=True)
        else:
            self.reshade_status_text.set(f"{label} selected. Launch a replay through Dolly, "
                                         "then press Enable ReShade (a live session enables it automatically).")
        return True

    def _open_reshade_custom_folder(self):
        def open_folder():
            from dolly.reshade_setup import ensure_custom_effects_dir, prepare_config
            from dolly.settings import reshade_config_path
            config = reshade_config_path()
            custom_root = ensure_custom_effects_dir(config)
            prepare_config(config)
            os.startfile(str(custom_root))
            msg = (f"Opened custom FX folder ({custom_root}). Drop .fx/.fxh packs into Shaders\\ "
                   "and textures into Textures\\, then click Reload in ReShade.")
            self.reshade_status_text.set(msg)
            self._log(msg)
        self._guard("Open custom ReShade FX folder", open_folder)

    def _open_reshade_log(self):
        def open_log():
            from dolly.reshade_setup import reshade_log_path, summarize_reshade_log_errors
            from dolly.settings import reshade_config_path
            config = reshade_config_path()
            log_file = reshade_log_path(config)
            if log_file.is_file():
                os.startfile(str(log_file))
                info = summarize_reshade_log_errors(log_file)
                detail = f" {info['summary']}" if info.get("summary") else ""
                msg = f"Opened ReShade log ({log_file}).{detail}"
            else:
                log_file.parent.mkdir(parents=True, exist_ok=True)
                os.startfile(str(log_file.parent))
                msg = (f"ReShade.log has not been created yet ({log_file}). "
                       "Opened its folder; launch a session with ReShade enabled to generate it.")
            self.reshade_status_text.set(msg)
            self._log(msg)
        self._guard("Open ReShade log", open_log)

    def _configure_reshade_depth(self):
        def setup_depth():
            from dolly.reshade_setup import configure_depth_preprocessor, list_installed_shaders
            from dolly.settings import reshade_config_path
            config = reshade_config_path()
            configure_depth_preprocessor(config)
            packs = list_installed_shaders(config)
            detail = f" {packs['summary']}" if packs.get("summary") else ""
            msg = ("Deadlock DX11 Reversed-Z depth flags written to ReShade.ini "
                   "(UPSIDE_DOWN=0, REVERSED=1, LOGARITHMIC=0). Click Reload in ReShade."
                   + detail)
            self.reshade_status_text.set(msg)
            self._log(msg)
        self._guard("Setup ReShade Reversed-Z Depth", setup_depth)

    def _browse_reshade_library(self):
        path = _run_file_dialog(self, filedialog.askdirectory, parent=self.root, title="Add a ReShade FX folder")
        if path:
            self._select_reshade_library(path)

    def _select_reshade_library(self, selected):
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
            message = ("FX folder added (subfolders included). Restart the replay if ReShade is already open, "
                       "or drop files into the Custom FX folder and click Reload in ReShade.")
            self.reshade_status_text.set(message)
            self._log(message)
        self._submit("Adding ReShade FX folder", operation, complete)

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
                if summary.get("shaders") is None and summary.get("textures") is None and summary.get("custom_root") is None:
                    self.reshade_status_text.set(
                        "ReShade requested, but no FX library was found. Use Add FX folder... or "
                        "Custom FX folder to point it at your shaders.")
                else:
                    self.reshade_status_text.set(
                        "ReShade requested. Bundled shaders, Custom FX folder, and presets are ready in its menu.")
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
        dialog, tab = DollyApp._open_kara_dialog(self, 
            "advanced_startup_dialog", "Advanced launch · Deadlock Dolly",
            size=(1080, 662), pad=(24, 22, 24, 24))
        dialog.protocol("WM_DELETE_WINDOW", dialog.withdraw)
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
            if not getattr(self, "_replay_refresh_waiting", False):
                self._replay_refresh_waiting = True
                self.root.after(250, self._retry_replay_refresh)
            return
        def finished(entries):
            if self.replay_folder.get().strip() != folder:
                self._refresh_replays()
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
            view.show_workspace(demo_workspace.lookup_badge(entry.name, entry.size_bytes) or "", ())

    def _open_recent_demo_shot(self, path):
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
            "Replay": ("play_pause", "seek_back", "seek_forward") + REPLAY_LOOP_ACTIONS,
            "Interface": ("panel", "game_ui", "framing_grid", "object_picker", "reshade"),
            "Movement": ACTION_ORDER[12:],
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
        view = getattr(self, "controls_view", None)
        if view is None:
            return
        try:
            view.set_listening(action)
        except tk.TclError:
            pass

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
        self._show_listening(action)
        dialog.bind("<Destroy>", lambda event: self._show_listening(None)
                    if event.widget is dialog and self.binding_dialog in (None, dialog) else None, add="+")
        width, height = self._window_dimensions(480, 358)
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
        dialog, body = DollyApp._open_kara_dialog(self, None, "Launch options · Deadlock Dolly", size=(720, 354))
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
                raise ValueError("Close the existing Dolly game session before launching again.")
            game, demo = self.game_path.get().strip(), self.demo_path.get().strip()
            if not game or not demo:
                raise ValueError("Choose your Deadlock executable and a .dem replay first.")
            from .lite_mode import launch_options_for_mode
            options = launch_options_for_mode(self.launch_options.get().strip(), False)
            parse_launch_options(options)
            from .graphics_profiles_ui import launch_options as graphics_launch_options
            graphics_options = graphics_launch_options(self)
            owned = dict(game_path=game, demo_path=demo,
                         replay_folder=self.replay_folder.get().strip(), launch_options=self.launch_options.get().strip())
            replace(self.app_settings, **owned)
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
            custom_raw = self.custom_map_vpk.get().strip() if hasattr(self, "custom_map_vpk") else ""
            custom_spec = None
            if custom_raw:
                from . import custom_maps
                custom_spec = custom_maps.inspect_custom_map_vpk(
                    custom_raw,
                    allow_mod_overrides=bool(getattr(self.app_settings, "allow_mod_overrides", False)),
                )
                self.custom_map_note.set(custom_spec.weather_note)
                stage_map = validate_stage_map(custom_spec.map_name, allow_custom=True)
            else:
                stage_map = validate_stage_map(self.stage_map.get())
            from .lite_mode import launch_options_for_mode
            options = launch_options_for_mode(self.launch_options.get().strip(), False)
            parse_launch_options(options)
            from .graphics_profiles_ui import launch_options as graphics_launch_options
            graphics_options = graphics_launch_options(self)
            owned = dict(game_path=game, launch_options=self.launch_options.get().strip())
            replace(self.app_settings, **owned)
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
                                                   custom_map=custom_spec,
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
        self._attach_fields_retries = 0
        self._submit("Preparing attach camera fields", self._query_attach_fields,
                     self._attach_fields_complete)
        if not hasattr(self, "full_editor") or self.full_editor.get():
            self._select_page(self.camera_tab)

    def _query_attach_fields(self):
        try:
            return attach_camera.query_field_offsets(self.controller)
        except Exception as exc:
            LOG.info("Attach camera fields unavailable: %s", exc)
            return None

    def _attach_fields_complete(self, fields):
        self.attach_fields = fields
        if fields:
            self._attach_fields_retries = 0
            LOG.info("Attach camera schema fields ready: %s", fields)
        elif not getattr(self, "closed", False) and self.controller.status().get("connected"):
            retries = int(getattr(self, "_attach_fields_retries", 0))
            if retries < 3:
                self._attach_fields_retries = retries + 1
                LOG.info("Retrying attach camera schema fields (%d/3) in 2s...", retries + 1)
                session = getattr(self.controller, "_session", None)
                def _retry_attach_fields(expected_session=session):
                    if (getattr(self, "closed", False) or self.attach_fields
                            or getattr(self.controller, "_session", None) is not expected_session
                            or not self.controller.status().get("connected")):
                        return
                    self._submit("Preparing attach camera fields", self._query_attach_fields,
                                 self._attach_fields_complete)
                self.root.after(2000, _retry_attach_fields)
        editor_session.configure(self)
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
        self.capture_generation += 1
        self.hotkey_enabled.set(False)
        if self.capture_hotkey is not None:
            self.capture_hotkey.stop()
            self.capture_hotkey = None

    def _tree(self, parent, columns, labels, widths=None, height=6):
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
        index = self._selection_index(self.camera_tree)
        point = "Eyes"
        if index is not None and 0 <= index < len(self.project.keyframes):
            current = self.project.keyframes[index].attach
            if current:
                point = current.point.title()
        self.attach_point.set(point)
        self.root.after_idle(self._open_bone_picker)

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
        if getattr(self, "citadel_dof_checkbox", None) is None or getattr(self, "citadel_enabled", None) is None:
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
        def check():
            if self.closed or getattr(self, "_closing", False):
                return
            if self.busy:
                self.root.after(100, check)
            else:
                action()
        self.root.after(100, check)

    def _restore_completed(self, _result=None):
        status = self.controller.status()
        pending = bool(status.get("health_panel_restore_pending"))
        if pending and status.get("connected"):
            self._show_restore_guidance()
        elif pending:
            self.status_text.set(
                "The game health panel is still hidden. Reconnect to Deadlock and use Stop / restore to finish.")
        else:
            dialog = getattr(self, "restore_guidance_dialog", None)
            if dialog is not None and dialog.winfo_exists():
                dialog.destroy()
                self.status_text.set("Health panel restored to its saved setting.")
            self.restore_guidance_dialog = None

    def _open_kara_dialog(self, attr, title, *, size=None, minsize=None, icon=False, pad=(24, 22, 24, 20)):
        if attr:
            existing = getattr(self, attr, None)
            if existing is not None and existing.winfo_exists():
                existing.lift()
                return None, None
        dialog = tk.Toplevel(self.root)
        if attr:
            setattr(self, attr, dialog)
        chrome.style_title_bar(dialog)
        if icon:
            apply_window_icon(dialog)
        dialog.title(title)
        dialog.configure(bg=BG)
        if size is not None:
            dialog.geometry(self._window_size(*size))
        if minsize is not None:
            dialog.minsize(*self._window_dimensions(*minsize))
        dialog.transient(self.root)
        body = ttk.Frame(dialog, padding=self._px(pad))
        body.pack(fill="both", expand=True)
        return dialog, body

    def _add_two_col_card(self, body, row_idx, title, rows, *, uniform, pady=(0, 0)):
        card = ttk.Frame(body, style="Rounded.Card.TFrame", padding=self._px(20))
        card.grid(row=row_idx, column=0, sticky="ew", pady=self._px(pady))
        card.columnconfigure((0, 1), weight=1, uniform=uniform)
        ttk.Label(card, text=title, style="CardTitle.TLabel").grid(
            row=0, column=0, columnspan=2, sticky="w", pady=self._px((0, 15)))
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
        return card

    def _show_restore_guidance(self):
        dialog, body = DollyApp._open_kara_dialog(self, "restore_guidance_dialog", "Restore the game health panel")
        if dialog is None:
            return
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
        from . import camera_rigs, editor_dispatch
        dialog, body = DollyApp._open_kara_dialog(self, 
            "camera_rigs_dialog", "Physical camera rigs",
            size=(540, 390), minsize=(500, 360), icon=True,
        )
        if dialog is None:
            return
        body.columnconfigure(0, weight=1)
        title_font = fonts.font(dialog, "page_title")
        title_canvas = tk.Canvas(
            body, bg=BG, height=title_font.metrics("linespace") + self._px(10),
            highlightthickness=0, bd=0,
        )
        title_canvas.create_text(0, self._px(2), text="Physical camera rigs", anchor="nw",
                                 fill=TEXT, font=title_font)
        title_canvas.grid(row=0, column=0, sticky="ew", pady=self._px((0, 12)))

        seed = self.project.keyframes[0] if self.project.keyframes else None
        sx, sy, sz = (seed.x, seed.y, seed.z) if seed is not None else (0.0, 0.0, 64.0)
        rig_type_var = tk.StringVar(value="orbit")
        ease_var = tk.StringVar(value="ease_in_out")
        duration_var = tk.StringVar(value="4.0")
        radius_var = tk.StringVar(value="220.0")
        sweep_var = tk.StringVar(value="360.0")
        lift_var = tk.StringVar(value="0.0")
        DollyApp._add_two_col_card(self, body, 1, "Rig Parameters", (
            ("Rig type", rig_type_var, camera_rigs.RIG_TYPES),
            ("Ease", ease_var, camera_rigs.RIG_EASES),
            ("Duration (s)", duration_var, None),
            ("Radius / Boom", radius_var, None),
            ("Sweep (°)", sweep_var, None),
            ("Lift Z", lift_var, None),
        ), uniform="rig_fields")

        def _compile():
            try:
                sweep = float(sweep_var.get())
                rig = camera_rigs.build_quick_rig(
                    rig_type_var.get(),
                    anchor=(sx, sy, sz),
                    yaw=seed.yaw if seed is not None else 0.0,
                    start_time=seed.time if seed is not None else 0.0,
                    duration=float(duration_var.get()),
                    span=float(radius_var.get()),
                    sweep=sweep,
                    lift=float(lift_var.get()),
                    ease=ease_var.get(),
                    samples=max(camera_rigs.DEFAULT_SAMPLES, int(abs(sweep) // 15) + 1),
                    fov=seed.fov if seed is not None else 90.0,
                    aspect_ratio=seed.aspect_ratio if seed is not None else self.project.standard_aspect,
                    lens_scale=seed.lens_scale if seed is not None else None,
                )
                editor_dispatch.apply_camera_rig(self, rig, publish=self._publish_native_editor_state)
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
        dialog, body = DollyApp._open_kara_dialog(self, 
            "coordinates_dialog", "Camera coordinates & shot timing",
            size=(620, 658), minsize=(580, 600),
        )
        if dialog is None:
            return
        body.columnconfigure(0, weight=1)
        tk.Label(body, text="Camera coordinates & shot timing", bg=BG, fg=TEXT,
                 font=fonts.font(dialog, "page_title"), anchor="w").grid(
                     row=0, column=0, sticky="ew", pady=self._px((0, 15)))
        camera_card = DollyApp._add_two_col_card(self, 
            body, 1, "Camera Coordinates",
            tuple((label, self.key_vars[field], None) for field, label in zip(FIELDS, FIELD_LABELS)),
            uniform="coordinate", pady=(0, 15),
        )
        actions = ttk.Frame(camera_card, style="Card.TFrame")
        actions.grid(row=5, column=0, columnspan=2, sticky="w", pady=self._px((4, 14)))
        ttk.Button(actions, text="Update selected", style="Card.TButton", command=self._update_key).pack(side="left", padx=self._px((0, 10)))
        ttk.Button(actions, text="Add entered camera", style="Card.TButton", command=self._add_key).pack(side="left")
        timing_card = DollyApp._add_two_col_card(self, body, 2, "Shot Timing & Movement", (
            ("Start replay tick", self.start_tick, None), ("Ticks / second", self.tick_rate, None),
            ("Pre-roll (s)", self.warmup_seconds, None),
            ("Position curve", self.interpolation, ("spline", "smooth", "linear", "track")),
            ("Rotation", self.rotation, ("shortest", "unwrapped")),
        ), uniform="timing")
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
        segment_entry = getattr(self, "segment_entry", None)
        if segment_entry is not None:
            segment_entry.configure(state="disabled" if replay_timing else "normal")
        self.capture_hint.set(
            "Replay timing: capture pauses the replay and records its current time."
            if replay_timing else "Timed shot: fly between views; spacing sets their arrival times.")
        self.status_text.set(self.capture_hint.get())

    def _build_fixed_dialog(self):
        self.fixed_dialog, body = DollyApp._open_kara_dialog(self, 
            None, "Fixed camera values", size=(820, 360), minsize=(740, 300), pad=(24, 22, 24, 24),
        )
        self.fixed_dialog.protocol("WM_DELETE_WINDOW", self.fixed_dialog.withdraw)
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
        from . import pose_library
        self._pose_library_indexed = pose_library.ensure_index() is not None

    def _ensure_particle_catalog(self, vpk=None):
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

    def _ensure_vpk_catalog(self):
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
            if category not in (None, "All", "Favorites"):
                rows = vpk_models.search(catalog, query, category, limit=200)
            else:
                raw = vpk_models.search(catalog, query, category, limit=200)
                rows = [r for r in raw if r.category != "Characters"]
                if len(rows) < 200 and len(raw) == 200:
                    rows = [r for r in vpk_models.search(catalog, query, category, limit=None)
                            if r.category != "Characters"][:200]
        view.refresh_catalog(rows, len(catalog.rows))
        if select is not None:
            view.select_catalog(select)

    def _scene_catalog_changed(self):
        self._refresh_scene_catalog()

    def _scene_spawn_point(self):
        keyframes = getattr(self.project, "keyframes", None) or ()
        if not keyframes:
            return [0.0, 0.0, 0.0], 0.0
        key = keyframes[-1]
        radians = math.radians(key.yaw)
        return ([key.x + math.cos(radians) * 240.0,
                 key.y + math.sin(radians) * 240.0, key.z], key.yaw)

    def _scene_after_change(self, message=None, *, merge_key=None):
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
            workspace.anim_changed()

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

    def _scene_list_custom_meshes(self):
        from . import custom_mesh
        return custom_mesh.list_catalog()

    def _scene_import_custom_mesh(self, *, place_after=False, position=None, angles=None):
        import threading
        from . import custom_mesh, object_picker as picks

        if getattr(self, "_custom_mesh_import_inflight", False):
            self.status_text.set("Mesh file picker is already open.")
            return
        self._custom_mesh_import_inflight = True

        def finish_ok(entry):
            self._custom_mesh_import_inflight = False
            def operation():
                view = getattr(self, "scene_view", None)
                if view is not None and view.catalog_source() == "custom":
                    view._custom_rows = custom_mesh.list_catalog()
                    view._redraw_tile_grid()
                if place_after:
                    pos = position if position is not None else self._scene_spawn_point()[0]
                    ang = angles if angles is not None else [0.0, self._scene_spawn_point()[1], 0.0]
                    self.project = picks.place_custom_mesh(
                        self.project, entry.path, pos, name=entry.name, angles=ang)
                    self._scene_selected = len(self.project.objects) - 1
                    self._scene_after_change(f"Imported and placed {entry.name}.")
                else:
                    self.status_text.set(
                        f"Imported {entry.name} ({entry.triangle_count:,} tris) into Custom Library.")
            if place_after:
                try:
                    operation()
                except Exception as exc:
                    self.status_text.set(f"Import failed: {exc}")
                    self._publish_native_editor_state()
            else:
                self._guard("Importing custom mesh", operation)

        def finish_cancel():
            self._custom_mesh_import_inflight = False
            self.status_text.set("Mesh import cancelled.")

        def finish_err(err_msg):
            self._custom_mesh_import_inflight = False
            self.status_text.set(f"Mesh import failed: {err_msg}")
            if place_after:
                self._publish_native_editor_state()
            else:
                messagebox.showerror("Importing custom mesh", err_msg, parent=self.root)

        def worker():
            try:
                chosen = custom_mesh.pick_mesh_file_win32(
                    "Import custom 3D mesh (.glb / .obj)")
                if not chosen:
                    self.root.after(0, finish_cancel)
                    return
                self.root.after(0, lambda: self.status_text.set(
                    f"Importing {Path(chosen).name}..."))
                entry = custom_mesh.import_mesh(chosen)
                self.root.after(0, lambda e=entry: finish_ok(e))
            except Exception as exc:
                msg = str(exc) or exc.__class__.__name__
                self.root.after(0, lambda m=msg: finish_err(m))

        if sys.platform == "win32":
            self.status_text.set("Choose a .glb or .obj mesh file...")
            threading.Thread(target=worker, name="dolly-mesh-import", daemon=True).start()
            return

        # Non-Windows fallback
        def fallback_op():
            try:
                chosen = filedialog.askopenfilename(
                    title="Import custom 3D mesh (.glb / .obj)",
                    filetypes=[("3D Meshes", "*.glb *.obj"), ("glTF Binary", "*.glb"),
                               ("Wavefront OBJ", "*.obj")],
                    parent=self.root,
                )
                if not chosen:
                    finish_cancel()
                    return
                entry = custom_mesh.import_mesh(chosen)
                finish_ok(entry)
            except Exception:
                self._custom_mesh_import_inflight = False
                raise
        self._guard("Importing custom mesh", fallback_op)

    def _scene_add_custom_mesh(self, entry_id):
        from . import custom_mesh, object_picker as picks
        def operation():
            entries = custom_mesh.list_catalog()
            entry = next((e for e in entries if e.id == entry_id), None)
            if entry is None:
                raise ValueError("Choose a custom mesh from the library")
            position, yaw = self._scene_spawn_point()
            self.project = picks.place_custom_mesh(
                self.project, entry.path, position, name=entry.name, angles=[0.0, yaw, 0.0])
            self._scene_selected = len(self.project.objects) - 1
            self._scene_after_change(f"Placed {entry.name}.")
        self._guard("Adding custom mesh", operation)

    def _scene_add_text3d(self, text="DOLLY"):
        from . import object_picker as picks
        def operation():
            position, yaw = self._scene_spawn_point()
            self.project = picks.place_text3d(
                self.project, text, position, angles=[0.0, yaw, 0.0])
            self._scene_selected = len(self.project.objects) - 1
            self._scene_after_change("Placed 3D Text.")
        self._guard("Adding 3D Text", operation)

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
        if getattr(self, "scene_view", None) is None:
            return
        self._refresh_scene_catalog(select=getattr(row, "id", None))
        self._push_scene_sandbox()

    def _scene_camera_pose(self):
        try:
            status = self.controller.status()
        except Exception:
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

    def _scene_color_channel(self, name, label):
        raw = str(self.scene_object_vars[name].get() or "").strip()
        try:
            value = float(raw)
        except (tk.TclError, ValueError) as exc:
            raise ValueError(f"{label} must be a number") from exc
        if not math.isfinite(value) or value < 0.0 or value > 255.0:
            raise ValueError(f"{label} must be between 0 and 1 (or 0 to 255)")
        if value > 1.0:
            value = round(value / 255.0, 4)
            try:
                self.scene_object_vars[name].set(f"{value:g}")
            except tk.TclError:
                pass
        return value

    def _scene_key_object(self, field=None):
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
                    color=[self._scene_color_channel("color_r", "Red"),
                           self._scene_color_channel("color_g", "Green"),
                           self._scene_color_channel("color_b", "Blue")])
            elif field == "intensity":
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
                        from .object_model import PLUME_CONE_MIN
                        inner, outer = 0.0, max(outer, PLUME_CONE_MIN)
                candidate = picks.set_properties(candidate, index,
                                                 inner_cone=inner, outer_cone=outer)
            elif field == "softness":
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
            elif field == "mesh_look":
                if not item.is_custom_mesh:
                    return
                shader_map = {"Lit NPR": "lit_npr", "Lit PBR": "lit_pbr", "Unlit": "unlit"}
                shader = shader_map.get(str(self.scene_object_vars["mesh_shader"].get()), "lit_npr")
                changes = {
                    "mesh_shader": shader,
                    "mesh_unlit": bool(self.scene_object_vars["mesh_unlit"].get()),
                    "mesh_emissive_color": [
                        self._scene_color_channel("mesh_emissive_r", "Emissive R"),
                        self._scene_color_channel("mesh_emissive_g", "Emissive G"),
                        self._scene_color_channel("mesh_emissive_b", "Emissive B"),
                    ],
                    "mesh_emissive": self._scene_number("mesh_emissive", "Glow", 0.0, 20.0),
                    "mesh_roughness": self._scene_number("mesh_roughness", "Roughness", 0.0, 1.0),
                    "mesh_metallic": self._scene_number("mesh_metallic", "Metallic", 0.0, 1.0),
                    "mesh_outline": self._scene_number("mesh_outline", "Outline", 0.0, 4.0),
                }
                if item.is_text3d:
                    changes.update({
                        "text3d_content": str(self.scene_object_vars["text3d_content"].get()),
                        "text3d_font": str(self.scene_object_vars["text3d_font"].get() or "Segoe UI"),
                        "text3d_size": self._scene_number("text3d_size", "Text size", 1.0, 512.0),
                        "text3d_extrude": self._scene_number("text3d_extrude", "Text extrude", 0.0, 128.0),
                        "text3d_bevel": self._scene_number("text3d_bevel", "Text bevel", 0.0, 16.0),
                    })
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
        replay = self.demo_path.get().strip() if hasattr(self, "demo_path") else ""
        project = self.project
        start = project.start_tick / project.tick_rate
        end = start + max(float(project.duration), 0.0)
        if not replay:
            return ("", start, end, "")
        return (str(weather_model.hero_track_store(replay)), start, end, replay)

    def _show_trails_status(self):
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
                from .ui import scene_page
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
        if getattr(self, "closed", False):
            return
        scene_tab = getattr(self, "scene_tab", None)
        notebook = getattr(self, "notebook", None)
        scene_visible = True
        if scene_tab is not None and notebook is not None:
            try:
                scene_visible = notebook.select() == str(scene_tab)
            except tk.TclError:
                scene_visible = False
        if scene_visible:
            try:
                self._show_trails_status()
            except Exception:
                LOG.debug("Hero tracks status failed", exc_info=True)
        self.root.after(1500, self._tick_tracks_status)

    def _refresh_atmosphere(self):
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

    def _run_foreground_dialog(self, pending_attr, open_attr, action):
        setattr(self, pending_attr, False)
        if getattr(self, open_attr, False):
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
            action()
        finally:
            setattr(self, pending_attr, False)
            if root is not None and topmost is not None:
                try:
                    root.attributes("-topmost", topmost)
                except (tk.TclError, AttributeError):
                    pass
                if wc is not None:
                    wc.restyle()

    def _browse_custom_sky(self):
        DollyApp._run_foreground_dialog(self, "_sky_dialog_pending", "_sky_dialog_open", self._sky_browse)

    def _browse_anim_audio(self):
        DollyApp._run_foreground_dialog(self, "_anim_audio_dialog_pending", "_anim_audio_dialog_open", self._anim_audio_browse)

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
        def operation():
            current = self.project.weather
            preset = weather_model.WEATHER_LABEL_TO_ID.get(self.weather_preset.get(), current.preset)
            if preset != current.preset:
                settings = current.with_preset(preset)
            else:
                values = {}
                for name, digits in WEATHER_SLIDERS.items():
                    try:
                        number = float(self.weather_values[name].get())
                    except (tk.TclError, ValueError):
                        number = getattr(current, name)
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
        self._refresh_weather()

    def _show_fixed_values(self):
        if getattr(self, "fixed_dialog", None) is None:
            self._build_fixed_dialog()
            self._refresh_fixed()
        self.fixed_dialog.deiconify()
        self.fixed_dialog.lift()

    def _operation_failure_kind(self):
        layered = getattr(self, "_base_capture", None) is not None
        if not layered:
            return "error"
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
                elif kind == "export_error":
                    self._report_operation_error(label, payload, force_dialog=True)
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
        polled_status = None
        try:
            status = self.controller.status()
            polled_status = status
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
                view.set_mode_enabled(not running and not self.busy)
            on_stage = running and bool(status.get("stage_map"))
            native = status.get("camera_backend") == "native" if running else self.camera_driver.get() == "Native (experimental)"
            self._set_driver_indicator(status.get("camera_backend"), running)
            _set_widget_state(self.smoothing_combo, "disabled" if native or self.playing else "readonly")
            if native and getattr(self, "_smoothing_packed", False):
                self.smoothing_row.pack_forget()
                self._smoothing_packed = False
            elif not native and not getattr(self, "_smoothing_packed", False):
                self.smoothing_row.pack(fill="x", pady=(self._px(10), 0))
                self._smoothing_packed = True
            recording = (self.video_export.status().get("state")
                         if self.video_export is not None else None)
            workspace = getattr(self, "camera_curve_workspace", None)
            if workspace is not None:
                workspace.set_enabled(available and recording not in ACTIVE_STATES
                    and not getattr(self, "_layer_queue", None) and not getattr(self, "_active_layer_take", None)
                    and not getattr(self, "_bone_picker_context", None) and not getattr(self, "preview_attach", False))
            else:
                for curve_name in ("aspect_curve", "rotation_curve", "position_curve"):
                    curve = getattr(self, curve_name, None)
                    if curve is not None:
                        curve.set_enabled(available)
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
            for button in getattr(self, "capture_buttons", ()):
                _set_widget_state(button, "normal" if capture_available else "disabled")
            seek_button = getattr(self, "seek_button", None)
            if seek_button is not None:
                _set_widget_state(seek_button, "disabled" if on_stage else "normal")
            debug_combo = getattr(self, "debug_view_combo", None)
            if debug_combo is not None:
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
                message = IDLE_STAGE_HINT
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
        self._poll_controller_status = polled_status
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
        finally:
            self._poll_controller_status = None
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
                    self._startup_crash_cancel = self.startup_cancel
                self.startup_cancel.set()
            self.root.after_idle(lambda: self._offer_session_graphics(session))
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
        window = getattr(self, "window_chrome", None)
        if window is not None and window.active:
            window.restore()
        else:
            self.root.deiconify()

    def _set_driver_indicator(self, backend, running):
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

    def _report_operation_error(self, title, exc, *, force_dialog=False):
        """Deadlock's missing intro/preload gets an actionable manual load.

        Only one error dialog is allowed at a time. The native dialog runs a
        nested Tk wait, so the interface poll keeps firing while it is open;
        without this guard a burst of failures (for example a Native DOF failure
        on every slider move) would stack modal dialogs and leave the window
        disabled behind them, forcing a hard close.
        """
        if isinstance(exc, StartupAcknowledgementRequired) and not self.closed:
            self.status_text.set(str(exc))
            self.startup_progress.set(str(exc))
            self._log(f"{title}: {exc}")
        elif isinstance(exc, PreloadUnavailableError) and not self.closed:
            self._error(title, exc, offer_unverified_replay=True)
        elif _offer_fixed_step(self, title, exc):
            pass
        elif force_dialog:
            self._error(title, exc, force_dialog=True)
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

    @staticmethod
    def _is_critical_export_or_audio_error(title, exc) -> bool:
        label = str(title or "").casefold()
        if "in-game editor" in label:
            return False
        return any(token in label for token in ("video", "recording", "export", "audio", "mux", "ffmpeg"))

    def _error(self, title, exc, *, offer_unverified_replay=False, force_dialog=False):
        text = str(exc) or type(exc).__name__
        self._status_error_text = text[:240]
        self.status_text.set(text[:240])
        self._log(f"{title}: {text}")
        if self.closed:
            return
        if getattr(self, "_error_dialog_open", False):
            return
        critical = force_dialog or DollyApp._is_critical_export_or_audio_error(title, exc)
        if getattr(self, "native_editor_active", False) is True and not offer_unverified_replay and not critical:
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
        if self.closed:
            return
        if getattr(self, "_error_dialog_open", False):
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
        if not any(getattr(self, name, None) is not None
                   for name in ("camera_curve_workspace", "aspect_curve", "rotation_curve", "position_curve")):
            return
        selected_index = self._selection_index(self.camera_tree)
        shot_time = getattr(self, "shot_time", None)
        current_time = float(shot_time.get()) if shot_time is not None else 0.0
        workspace = getattr(self, "camera_curve_workspace", None)
        if workspace is not None:
            workspace.set_project(self.project, selected_index, current_time)
            return
        for curve_name in ("position_curve", "rotation_curve", "aspect_curve"):
            curve = getattr(self, curve_name, None)
            if curve is not None:
                curve.set_project(self.project, selected_index=selected_index,
                                  current_time=current_time)

    def _anim_curve_context(self):
        objects = list(getattr(self.project, "objects", None) or [])
        return (getattr(self.project, "anim_timeline", None) or {}), objects,             int(getattr(self, "_scene_selected", -1))

    def _edit_anim_curve(self, name, index, pose):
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
            keys = copy.deepcopy(self.project.keyframes)
            key = keys[index]
            key.aspect_ratio = _finite(str(value), "Aspect ratio")
            self._commit_camera(keys, key.time)
            self.status_text.set(f"Camera {index + 1} framing set to {key.aspect_ratio:.4f}. Preview to check the view.")
        self._guard("Edit framing curve", operation)
        self._refresh_curve()

    def _change_unified_curve(self, index, channel, value):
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

    def _curve_edit(self, title, operation, *, require_ready=True):
        if require_ready and not self._shot_edit_ready():
            self._refresh_curve()
            return
        self._guard(title, operation)
        self._refresh_curve()

    def _change_position_curve(self, index, channel, value):
        """Commit one authored world-coordinate edit without retiming or seeking."""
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

        DollyApp._curve_edit(self, "Edit position curve", operation)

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

        DollyApp._curve_edit(self, "Edit rotation curve", operation, require_ready=False)

    def _reset_rotation_curve(self, channel):
        if channel not in CURVE_CHANNELS:
            return

        def operation():
            keys, changed = shot_commands.reset_rotation(self.project.keyframes, channel)
            if changed:
                self._commit_camera(keys)
                self.status_text.set(f"Reset the {channel} curve to the camera keys.")

        DollyApp._curve_edit(self, "Reset rotation curve", operation)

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
                                           else self.project.particles_intensity),
                      aov_profile=(self._current_aov_profile()
                                   if hasattr(self, "video_aov_beauty_hdr")
                                   else self.project.aov_profile))
        changed = any(getattr(self.project, name) != value for name, value in values.items())
        if changed:
            candidate = copy.deepcopy(self.project)
            for name, value in values.items():
                setattr(candidate, name, value)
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
        return shot_commands.selection_index(tree.selection() if tree is not None else ())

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
            key.fov = existing.fov
            key.lens_scale = existing.lens_scale
            key.source = existing.source
            key.source_blend = existing.source_blend
            key.attach = copy.deepcopy(existing.attach)
            key.curve_pitch = existing.curve_pitch
            key.curve_yaw = existing.curve_yaw
            if existing.curve_roll is not None:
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
        if getattr(self, "attach_enabled", None) is None or getattr(self, "attach_bone_combo", None) is None:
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
        if getattr(self, "attach_player_combo", None) is None:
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
        if getattr(self, "attach_bone_combo", None) is None:
            return
        player = self._attach_players.get(self.attach_player.get())
        from .native_effects import model_token
        matches = (isinstance(bones, dict) and player and
                   bones.get("handle") == player.get("handle") and
                   bones.get("model") == model_token(player.get("model_path", "")))
        self.attach_bone_combo.configure(values=bones.get("names", ()) if matches else ())

    def _attach_result_changed(self, result):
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
                (not snap_pending or key.attach.orientation_mode != "legacy")):
            candidate = copy.deepcopy(self.project)
            candidate.keyframes[index].attach.offset = offsets
            if snap_pending and key.attach.orientation_mode == "legacy":
                candidate.keyframes[index].attach.orientation_mode = "rigid"
            candidate.validate()
            self.project = candidate
            with _history_group(self, None if snap_pending else ("attach_fly", index)):
                self._mark_dirty()
            self._refresh_attach_card(candidate.keyframes[index])
        if snap_pending:
            self.preview_attach = True
            self.status_text.set("Attached here. Fly with WASD/mouse to edit the offsets.")
            self._publish_editor()
            hp = getattr(self.project, "hud_presets", None)
            if hp is not None and getattr(hp, "follows_camera_kind", False):
                sync_fn = getattr(self.controller, "sync_live_hud_preset", None)
                if callable(sync_fn):
                    self._submit("Updating HUD preset",
                                 lambda: sync_fn("follow", hp, hero_verified=False))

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
            start_attached_view(self, target, publish=self._publish_editor, open_bone_picker=True)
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
            label.configure(text="Camera: Player POV (Follow), live followed hero view. "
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
                "Dolly preferences", "Dolly could not load your preferences, so this launch uses defaults (capture: K).\n"
                "Open Controls to review and save your shortcuts.\n\n" + detail))
            return AppSettings()

    def _downgrade_legacy_settings(self, settings):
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

    def _handle_capture_hotkey(self, generation=None):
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
        self._capture_view("append" if self.project.keyframes else "start")

    def _start_path_here(self):
        self._capture_view("start")

    def _replace_camera_here(self):
        self._capture_view("replace")

    def _replace_camera_time_here(self):
        self._capture_view("replace_time")

    @staticmethod
    def _valid_tick_rate(value):
        return (isinstance(value, (int, float)) and not isinstance(value, bool)
                and math.isfinite(value) and value > 0)

    def _resolve_replay_tick_rate(self, candidate, *, adopt=False):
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
            anim_capture = None
            if stage_active and (action == "append" or (action == "start" and not candidate.keyframes)):
                from . import anim_timeline
                from .editor_dispatch import _anim_playhead
                playhead = max(0.0, float(_anim_playhead(self)))
                if anim_timeline.has_tracks(getattr(candidate, "anim_timeline", None)) or playhead > 0.0:
                    anim_capture = shot_commands.anim_capture_plan(candidate.keyframes, playhead)
            operation_action = anim_capture[0] if anim_capture else action
            is_replace = action in ("replace", "replace_time")
            selected = self._selection_index(self.camera_tree) if is_replace else None
            if anim_capture and anim_capture[0] == "replace":
                selected = anim_capture[1]
            if is_replace and selected is None:
                raise ValueError("Select the view you want to replace, then frame its new position in the game.")
            capture_rate = candidate.tick_rate
            pause_after_capture = self.app_settings.pause_after_capture
            if replay_timing and action != "replace":
                adopt_rate = (action == "start") or (
                    action == "replace_time" and len(candidate.keyframes) == 1
                )
                capture_rate = self._resolve_replay_tick_rate(candidate, adopt=adopt_rate)
            replace_time_timed = action == "replace_time" and not stage_active and not replay_timing
            if anim_capture:
                time = anim_capture[2]
            elif action == "start":
                time = 0.0
            elif action == "replace":
                time = candidate.keyframes[selected].time
            elif action == "replace_time":
                if stage_active:
                    from .editor_dispatch import _anim_playhead
                    time = max(0.0, float(_anim_playhead(self)))
                elif replay_timing:
                    time = 0.0
                else:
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
                    if replay_timing and action not in ("replace", "replace_time"):
                        key.time = 0.0 if action == "start" else (tick - candidate.start_tick) / capture_rate
                    return key, tick
                if replay_timing and action == "replace_time":
                    key = self.controller.capture_at_replay(None, capture_rate)
                elif replay_timing and action != "replace":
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
                if action == "replace_time":
                    if stage_active:
                        key.time = time
                        shot_commands.finish_capture(candidate, "replace_time", key, None, selected)
                    elif replay_timing:
                        if tick is None:
                            raise ValueError("The replay tick is unavailable. Pause or step the replay and try again.")
                        shot_commands.finish_capture(candidate, "replace_time", key, tick, selected)
                    else:
                        key.time = candidate.keyframes[selected].time
                        shot_commands.finish_capture(candidate, "replace", key, tick, selected)
                else:
                    if (replay_timing and action not in ("replace", "replace_time")
                            and operation_action == "append"
                            and any(abs(existing.time - key.time) <= 1e-6 for existing in candidate.keyframes)):
                        hit_idx = next(
                            i for i, existing in enumerate(candidate.keyframes)
                            if abs(existing.time - key.time) <= 1e-6
                        )
                        if not self._background_dialog(
                                messagebox.askyesno, "Replace existing camera?",
                                f"Camera {hit_idx + 1:02d} already sits at this replay moment.\n\n"
                                f"Replace Camera {hit_idx + 1:02d} with this view?",
                                retry=False):
                            return
                        shot_commands.finish_capture(candidate, "replace", key, tick, hit_idx)
                    else:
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
                view_index = candidate.keyframes.index(key) + 1
                if replace_time_timed:
                    self.status_text.set(
                        f"Replaced view {view_index} at {key.time:g} seconds "
                        "(Timed shot has no replay timeline; drag or edit Arrive time to move it)."
                    )
                elif action == "replace_time":
                    self.status_text.set(f"Moved and replaced view {view_index} at {key.time:g} seconds.")
                else:
                    verb = ("Updated" if anim_capture and operation_action == "replace"
                            else "Replaced" if action == "replace" else "Captured")
                    self.status_text.set(f"{verb} view {view_index} at {key.time:g} seconds. "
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
        self.controller.set_seek_relief(self.seek_relief.get())

    def _apply_playback_speed(self):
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
        self._submit("Applying playback speed",
                     lambda: self.controller.set_playback_speed(speed))

    def _play(self, *, project=None, started=None, speed=None, window=None):
        chosen_speed = speed
        start_time, end_time = (float(window[0]), float(window[1])) if window else (0.0, None)

        def operation():
            if project is None:
                self._offer_replay_tick_rate()
                playback_project = self._snapshot()
            else:
                playback_project = copy.deepcopy(project)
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
        for curve_name in ("aspect_curve", "rotation_curve", "position_curve"):
            curve = getattr(self, curve_name, None)
            if curve is not None:
                curve.set_current_time(float(value))

    def _timeline_limit(self, time=0.0):
        duration = max(0.0, float(self.project.duration))
        if not self.project.keyframes:
            return max(10.0, duration, float(time))
        return max(1.0, duration, min(max(0.0, float(time)), duration))

    def _set_time(self, time):
        slider = getattr(self, "slider", None)
        if slider is not None:
            slider.configure(to=self._timeline_limit(time))
        self.shot_time.set(time)
        self.time_text.set(_number(time))
        for curve_name in ("aspect_curve", "rotation_curve", "position_curve"):
            curve = getattr(self, curve_name, None)
            if curve is not None:
                curve.set_current_time(float(time))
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
        if hasattr(self, "video_aov_beauty_hdr"):
            prof = getattr(self.project, "aov_profile", None)
            if prof is not None:
                norm_labels = {
                    "off": "Off",
                    "normal_ws": "World Normals (mat_debug)",
                    "depth_geometric": "Depth Normals (0-pass)",
                }
                comp_labels = {"zip": "ZIP16", "zips": "ZIPS", "piz": "PIZ", "none": "None"}
                self._refreshing_aov = True
                try:
                    self.video_aov_beauty_hdr.set(bool(prof.beauty_hdr))
                    if hasattr(self, "video_aov_players_hdr"):
                        self.video_aov_players_hdr.set(bool(prof.players_hdr))
                    if hasattr(self, "video_aov_normal_mode"):
                        self.video_aov_normal_mode.set(norm_labels.get(prof.normal_mode, "Off"))
                    if hasattr(self, "video_aov_emission"):
                        self.video_aov_emission.set(bool(prof.emission))
                    if hasattr(self, "video_aov_shadows"):
                        self.video_aov_shadows.set(bool(prof.shadows))
                    if hasattr(self, "video_aov_shadow_ao"):
                        self.video_aov_shadow_ao.set(bool(prof.include_ao_in_shadows))
                    if hasattr(self, "video_aov_compression"):
                        self.video_aov_compression.set(comp_labels.get(prof.compression, "ZIP16"))
                    if hasattr(self, "video_aov_multipart"):
                        self.video_aov_multipart.set(bool(prof.multipart))
                    if hasattr(self, "video_aov_crypto_hero"):
                        self.video_aov_crypto_hero.set(bool(prof.crypto_hero))
                    if hasattr(self, "video_aov_crypto_object"):
                        self.video_aov_crypto_object.set(bool(prof.crypto_object))
                    if hasattr(self, "video_aov_crypto_material"):
                        self.video_aov_crypto_material.set(bool(prof.crypto_material))
                    if hasattr(self, "video_shutter_linear"):
                        self.video_shutter_linear.set(bool(prof.shutter_linear))
                    if hasattr(self, "video_shutter_profile"):
                        self.video_shutter_profile.set(shutter_module.profile_label(prof.shutter_profile))
                    if hasattr(self, "video_shutter_centered"):
                        self.video_shutter_centered.set(bool(prof.shutter_centered))
                    if hasattr(self, "video_odt_mode"):
                        odt_labels = {"deadlock": "Deadlock", "agx": "AgX", "aces": "ACES",
                                      "custom_lut": "Custom LUT"}
                        self.video_odt_mode.set(odt_labels.get(prof.odt_mode, "Deadlock"))
                    if hasattr(self, "video_lut_shaper"):
                        shaper_labels = {"srgb": "sRGB", "agx_log": "AgX Log", "acescct": "ACEScct"}
                        self.video_lut_shaper.set(shaper_labels.get(prof.lut_shaper, "sRGB"))
                finally:
                    self._refreshing_aov = False
        self._refresh_weather()
        try:
            from .editor_dispatch import prepare_sky
            prepare_sky(self)
        except Exception:
            LOG.debug("Sky cache preparation failed", exc_info=True)
        self.controller.standard_aspect = self.project.standard_aspect
        self._refresh_keys()
        self._refresh_tracks()
        self._refresh_fixed()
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
        slider = getattr(self, "slider", None)
        if slider is not None:
            slider.configure(to=self._timeline_limit())
        if hasattr(self, "path_summary"):
            self.path_summary.set(f"{len(self.project.keyframes)} cameras · {self.project.duration:.2f} s")
        if hasattr(self, "selected_text") and not self.camera_tree.selection():
            self.selected_text.set("No camera selected")
        view = getattr(self, "camera_view", None)
        if view is not None:
            view.fit_camera_rows()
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
        slider = getattr(self, "slider", None)
        if slider is not None:
            slider.configure(to=self._timeline_limit())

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
        DollyApp._schedule_autosave(self)
        session = getattr(self, "collab_session", None)
        if session is not None and session.connected:
            session.sync_local_project(self.project)
        if hasattr(self, "native_editor_active"):
            editor_session.configure(self)

    def _snapshot_project_scene_context(self, project):
        ctrl = getattr(self, "controller", None)
        status = ctrl.status() if (ctrl is not None and callable(getattr(ctrl, "status", None))) else {}
        live_stage = str(getattr(ctrl, "_stage_map", "") or status.get("stage_map") or "").strip()
        ui_mode = ""
        if hasattr(self, "session_mode"):
            try:
                ui_mode = str(self.session_mode.get() or "").strip().lower()
            except Exception:
                ui_mode = ""
        if live_stage:
            project.stage_map = live_stage
            project.session_mode = "stage"
        elif ui_mode == "stage" and hasattr(self, "stage_map"):
            try:
                chosen_map = str(self.stage_map.get() or "").strip()
            except Exception:
                chosen_map = ""
            if chosen_map and not project.stage_map:
                project.stage_map = chosen_map
            if not project.session_mode:
                project.session_mode = "stage"
        elif status.get("connected") or getattr(ctrl, "_demo", None):
            if not project.session_mode:
                project.session_mode = "replay"
        if ctrl is not None:
            pin = float(getattr(ctrl, "_exposure_pin_value", 0.0) or 0.0)
            if pin == 0.0 or 0.1 <= pin <= 4.0:
                project.exposure_pin = pin
            if live_stage:
                project.stage_map_events_paused = bool(getattr(ctrl, "_stage_events_paused", False))
            elif status.get("connected"):
                project.replay_hud_visible = bool(getattr(ctrl, "_show_replay_hud", False))
        if getattr(project, "fx_filter", None) is not None and getattr(project.fx_filter, "solo", ""):
            project.fx_filter = project.fx_filter.saved
        return project

    def _schedule_autosave(self):
        root = getattr(self, "root", None)
        if root is None or getattr(self, "closed", False):
            return
        pending = getattr(self, "_autosave_job", None)
        if pending is not None:
            try:
                root.after_cancel(pending)
            except tk.TclError:
                pass
        try:
            self._autosave_job = root.after(20000, self._run_autosave)
        except tk.TclError:
            self._autosave_job = None

    def _run_autosave(self):
        self._autosave_job = None
        if getattr(self, "closed", False) or not getattr(self, "dirty", False):
            return
        try:
            from . import autosave
            project = copy.deepcopy(self.project)
            self._snapshot_project_scene_context(project)
            autosave.write_autosave(
                project,
                file_path=getattr(self, "file_path", None),
                session_mode=project.session_mode,
                stage_map=project.stage_map,
            )
        except Exception:
            LOG.debug("Rolling autosave failed", exc_info=True)

    def _clear_autosave(self):
        pending = getattr(self, "_autosave_job", None)
        if pending is not None and getattr(self, "root", None) is not None:
            try:
                self.root.after_cancel(pending)
            except tk.TclError:
                pass
            self._autosave_job = None
        try:
            from . import autosave
            autosave.clear_autosave()
        except Exception:
            LOG.debug("Clearing autosave failed", exc_info=True)

    def _check_autosave_recovery(self):
        if getattr(self, "closed", False) or getattr(self, "dirty", False) or getattr(self, "file_path", None):
            return
        try:
            from . import autosave
            meta = autosave.read_autosave_meta()
        except Exception:
            return
        if not meta:
            return
        name = meta.get("project_name") or "Untitled shot"
        saved_utc = meta.get("saved_utc") or ""
        when = f" (saved {saved_utc})" if saved_utc else ""
        if messagebox.askyesno(
            "Recover unsaved session?",
            f"Dolly found an unsaved autosave for \"{name}\"{when}.\n\n"
            "Would you like to recover it now?",
            parent=self.root,
        ):
            self.recover_autosave(confirm_discard=False)
        else:
            self._clear_autosave()

    def recover_autosave(self, *, confirm_discard=True):
        if confirm_discard and not self._allow_discard():
            return
        def operation():
            from . import autosave
            project, meta = autosave.load_autosave()
            project.validate()
            orig_raw = meta.get("file_path") or ""
            orig_path = Path(orig_raw) if orig_raw else None
            DollyApp._adopt_loaded_project(self, project, orig_path)
            self.dirty = True
            self._title()
            self.status_text.set(f"Recovered unsaved session: {project.name}. Use File > Save to keep it.")
        self._guard("Recover autosave", operation)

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
            self.status_text.set("Read-only: Viewer. Undo and Redo are off in this Stage Collab room.")
            return
        shot_commands.move_history(
            redo, ready=self._shot_edit_ready, sync=self._sync_options,
            move=lambda direction: self.shot_history.move(direction),
            restore=self._restore_shot_history,
            empty=lambda direction: self.status_text.set("Nothing to redo." if direction else "Nothing to undo."),
        )

    def _restore_shot_history(self, state, redo):
        from .editor_dispatch import anim_audio_stop, reset_unified_undo
        prev_audio = getattr(self.project, "anim_audio", None)
        self.project = state.project
        reset_unified_undo(self)
        if getattr(self.project, "anim_audio", None) != prev_audio:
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
            self.dirty = True
        if not self.dirty:
            return True
        choice = messagebox.askyesnocancel("Save changes?", f"Save changes to {self.project.name}?", parent=self.root)
        if choice is None:
            return False
        return self.save() if choice else True

    def _reset_project_fresh(self):
        from .editor_dispatch import anim_audio_stop
        DollyApp._adopt_loaded_project(
            self,
            Project(name="Untitled shot", keyframes=[], tracks=[], interpolation=NEW_SHOT_INTERPOLATION),
            None, reset_fx_adopted=True, clear_wave_cache=False)

    def _adopt_loaded_project(self, project, file_path, *, reset_fx_adopted=False, clear_wave_cache=True):
        from . import editor_publication
        from .editor_dispatch import anim_audio_stop, reset_unified_undo
        anim_audio_stop(self)
        reset_unified_undo(self)
        editor_publication.close_pov_smooth_sidecar(self)
        if clear_wave_cache:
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
        self.file_path = file_path
        self.dirty = False
        self._session_origin = None
        if reset_fx_adopted:
            self._fx_adopted_key = None
        self._refresh_project()
        self._set_time(0)
        ctrl = getattr(self, "controller", None)
        ctrl_status = ctrl.status() if (ctrl is not None and callable(getattr(ctrl, "status", None))) else {}
        running = bool(ctrl_status.get("game_running"))
        if not running:
            saved_mode = str(getattr(project, "session_mode", "") or "").strip().lower()
            saved_map = str(getattr(project, "stage_map", "") or "").strip()
            if (saved_mode == "stage" or saved_map) and hasattr(self, "session_mode"):
                try:
                    self.session_mode.set("stage")
                except Exception:
                    pass
                if saved_map and hasattr(self, "stage_map"):
                    from .stage_mode import STAGE_MAPS
                    if saved_map in STAGE_MAPS:
                        try:
                            self.stage_map.set(saved_map)
                        except Exception:
                            pass
        elif ctrl is not None and callable(getattr(ctrl, "apply_project_environment", None)):
            try:
                ctrl.apply_project_environment(project)
            except Exception:
                LOG.debug("Live environment restore on project open failed", exc_info=True)

    def _pack_shot_to(self, project, path):
        from . import shot_bundle
        stage_map = getattr(getattr(self, "controller", None), "_stage_map", None) or None
        replay_name = None
        if hasattr(self, "replay_var"):
            raw_replay = (self.replay_var.get() or "").strip()
            if raw_replay:
                replay_name = Path(raw_replay).name
        return shot_bundle.pack_shot(
            project, path, replay_name=replay_name, stage_map=stage_map, include_user_poses=True,
        )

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
        def operation():
            project, source_version = Project.load_versioned(path)
            legacy_project = source_version == 1
            project.validate()
            DollyApp._adopt_loaded_project(self, project, Path(path))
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
        self._saving_shot = True
        LOG.info("Save shot requested: save_as=%s busy=%s existing_file=%s",
                 save_as, self.busy, self.file_path is not None)
        try:
            self._sync_options()
            project = copy.deepcopy(self.project)
            DollyApp._snapshot_project_scene_context(self, project)
            path = self.file_path
            if not save_as and path is not None:
                try:
                    path.parent.mkdir(parents=True, exist_ok=True)
                except OSError:
                    path = None
            if save_as or path is None:
                initial_name = file_ops.suggest_shot_filename(project.name, pack=False)
                if path and path.parent.is_dir():
                    initial_dir = str(path.parent)
                else:
                    try:
                        initial_dir = str(DollyApp._default_shot_save_dir(self))
                    except OSError:
                        initial_dir = str(Path.home())
                if getattr(self, "native_editor_active", False):
                    self.status_text.set("Choose save location in the Dolly window…")
                    editor_session.configure(self)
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
                DollyApp._pack_shot_to(self, project, path)
            else:
                project.save(path)
            self.project = project
            self.shot_history.mark_saved(project)
            self.file_path = path
            self.dirty = self.shot_history.is_dirty(self.project)
            if not self.dirty:
                DollyApp._clear_autosave(self)
            self._title()
            self.status_text.set(f"Saved {path.name}." + (" Newer edits are still unsaved." if self.dirty else ""))
            if hasattr(self, "native_editor_active"):
                editor_session.configure(self)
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
            result = DollyApp._pack_shot_to(self, project, path)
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

    def _anim_mod_status(self, text: str) -> None:
        self.status_text.set(text)
        var = getattr(self, "anim_mod_status_text", None)
        if var is not None:
            try:
                var.set(text)
            except tk.TclError:
                pass

    def _ask_animation_mod_options(self, project, game_path: str):
        from . import rig_pose, scene_bake, source2_assets

        heroes = [
            obj for obj in (getattr(project, "objects", None) or ())
            if getattr(obj, "is_character", False) or "heroes" in str(getattr(obj, "model", "")).lower()
        ]
        if not heroes:
            raise ValueError("Place a Stage hero in the shot before exporting an Animation Mod (.vpk).")

        hero_labels = [f"{obj.name or 'Hero'} (#{obj.uid})" for obj in heroes]
        hero_by_label = dict(zip(hero_labels, heroes))
        sel_idx = int(getattr(self, "_scene_selected", -1) or -1)
        default_hero_label = hero_labels[0]
        all_objs = list(getattr(project, "objects", None) or ())
        if 0 <= sel_idx < len(all_objs):
            chosen_obj = all_objs[sel_idx]
            for lbl, obj in hero_by_label.items():
                if obj.uid == chosen_obj.uid:
                    default_hero_label = lbl
                    break

        def _candidate_clips(hero_obj) -> list[str]:
            found: list[str] = []
            tl = getattr(project, "anim_timeline", None) or {}
            for strip in (tl.get("clips", ()) if isinstance(tl, dict) else ()):
                if isinstance(strip, dict) and int(strip.get("uid", 0) or 0) == int(hero_obj.uid):
                    cpath = str(strip.get("path") or "").strip()
                    if cpath and cpath not in found:
                        found.append(cpath)
            clip_info = rig_pose.clip_of(getattr(hero_obj, "rig_pose", None))
            if clip_info and clip_info.get("path"):
                cpath = str(clip_info["path"]).strip()
                if cpath and cpath not in found:
                    found.append(cpath)
            try:
                vpk = scene_bake.resolve_vpk_path(game_path or None)
                if vpk is not None:
                    archive = source2_assets.StockArchive.open(vpk)
                    model_dir = str(getattr(hero_obj, "model", "")).replace("\\", "/").rsplit("/", 1)[0].lower()
                    if model_dir:
                        for entry in archive.names(prefix=model_dir + "/", suffix=".vnmclip_c"):
                            if entry not in found:
                                found.append(entry)
                            if len(found) >= 80:
                                break
            except Exception:
                pass
            return found

        result_holder: dict[str, object] = {}
        dlg = tk.Toplevel(self.root)
        dlg.title("Export Animation Mod (.vpk)")
        dlg.configure(bg=BG_DARK)
        dlg.resizable(False, False)
        dlg.transient(self.root)
        dlg.grab_set()

        frame = tk.Frame(dlg, bg=BG_DARK, padx=20, pady=18)
        frame.pack(fill="both", expand=True)

        tk.Label(
            frame, text="Export Stage Hero Animation Mod (.vpk)",
            bg=BG_DARK, fg=TEXT, font=(UI_FONT, 13, "bold"), anchor="w",
        ).pack(fill="x", pady=(0, 4))
        tk.Label(
            frame,
            text="Exports the selected Stage hero's animation as a playable Deadlock mod (.vpk) "
                 "that replaces a chosen stock clip, matches original clip FPS and length, "
                 "keeps the hero skeleton untouched, and verifies playback accuracy.",
            bg=BG_DARK, fg=TEXT_MUTED, font=(UI_FONT, 9), justify="left", wraplength=500, anchor="w",
        ).pack(fill="x", pady=(0, 14))

        hero_var = tk.StringVar(master=dlg, value=default_hero_label)
        initial_clips = _candidate_clips(hero_by_label[default_hero_label])
        donor_var = tk.StringVar(master=dlg, value=initial_clips[0] if initial_clips else "")
        default_dir = DollyApp._default_shot_save_dir(self, pack=False)
        default_stem = safe_stem(project.name or "stage_anim")
        out_var = tk.StringVar(master=dlg, value=str(default_dir / f"{default_stem}_mod_dir.vpk"))

        def _row(label_text: str):
            r = tk.Frame(frame, bg=BG_DARK)
            r.pack(fill="x", pady=5)
            tk.Label(
                r, text=label_text, width=16, anchor="w",
                bg=BG_DARK, fg=TEXT, font=(UI_FONT, 9, "bold"),
            ).pack(side="left")
            return r

        r_hero = _row("Stage hero")
        hero_combo = ttk.Combobox(
            r_hero, textvariable=hero_var, state="readonly", width=46, values=tuple(hero_labels),
        )
        hero_combo.pack(side="left", fill="x", expand=True)

        r_clip = _row("Replace clip")
        clip_combo = ttk.Combobox(
            r_clip, textvariable=donor_var, state="normal", width=46, values=tuple(initial_clips),
        )
        clip_combo.pack(side="left", fill="x", expand=True)

        def _hero_changed(_event=None):
            obj = hero_by_label.get(hero_var.get())
            if obj is None:
                return
            clips = _candidate_clips(obj)
            clip_combo.configure(values=tuple(clips))
            if clips and donor_var.get().strip() not in clips:
                donor_var.set(clips[0])

        hero_combo.bind("<<ComboboxSelected>>", _hero_changed)

        r_out = _row("Output VPK")
        tk.Entry(
            r_out, textvariable=out_var, bg=SURFACE, fg=TEXT,
            insertbackground=TEXT, relief="flat", font=(MONO_FONT, 9),
        ).pack(side="left", fill="x", expand=True, padx=(0, 6))

        def _browse_vpk():
            chosen = filedialog.asksaveasfilename(
                parent=dlg,
                title="Save Animation Mod (.vpk)",
                initialdir=str(Path(out_var.get()).parent) if out_var.get().strip() else str(default_dir),
                defaultextension=".vpk",
                initialfile=Path(out_var.get()).name or f"{default_stem}_mod_dir.vpk",
                filetypes=(("Source 2 VPK mod", "*_dir.vpk;*.vpk"), ("All files", "*.*")),
            )
            if chosen:
                out_var.set(chosen)

        tk.Button(
            r_out, text="Browse...", command=_browse_vpk,
            bg=SURFACE, fg=TEXT, relief="flat", padx=10, pady=3, font=(UI_FONT, 9),
        ).pack(side="left")

        err_var = tk.StringVar(master=dlg, value="")
        tk.Label(
            frame, textvariable=err_var, bg=BG_DARK, fg="#e07070",
            font=(UI_FONT, 8), anchor="w", wraplength=500, justify="left",
        ).pack(fill="x", pady=(4, 10))

        btns = tk.Frame(frame, bg=BG_DARK)
        btns.pack(fill="x")

        def _confirm():
            sel_hero = hero_by_label.get(hero_var.get())
            donor = donor_var.get().strip()
            dest = out_var.get().strip()
            if sel_hero is None:
                err_var.set("Choose a Stage hero.")
                return
            if not donor or not donor.lower().endswith(".vnmclip_c"):
                err_var.set("Enter a valid stock donor clip path ending with .vnmclip_c.")
                return
            if not dest:
                err_var.set("Choose an output .vpk file path.")
                return
            result_holder["hero_uid"] = int(sel_hero.uid)
            result_holder["donor_clip_path"] = donor
            result_holder["destination"] = Path(dest)
            dlg.destroy()

        tk.Button(
            btns, text="Cancel", command=dlg.destroy,
            bg=SURFACE, fg=TEXT, relief="flat", padx=14, pady=6, font=(UI_FONT, 9),
        ).pack(side="right", padx=(8, 0))
        tk.Button(
            btns, text="Export Animation Mod (.vpk)", command=_confirm,
            bg=ACCENT, fg=BG_DARK, relief="flat", padx=16, pady=6, font=(UI_FONT, 9, "bold"),
        ).pack(side="right")

        dlg.update_idletasks()
        dlg.wait_window()
        return result_holder if result_holder else None

    def export_animation_mod(self, *, hero_uid=None, donor_clip_path=None, destination=None):
        from . import vnmclip_repack

        if self.busy:
            self._anim_mod_status("Finish the current operation before exporting an animation mod.")
            return False
        try:
            project = self._snapshot()
        except (ValueError, RuntimeError) as exc:
            self._anim_mod_status(str(exc))
            return False

        game_path = (self.game_path.get() or "").strip() if hasattr(self, "game_path") else ""
        if not game_path:
            game_path = str(getattr(self.app_settings, "game_path", "") or "")
        if not game_path:
            self._anim_mod_status("Set your Deadlock game folder in Settings before exporting an animation mod.")
            return False

        if hero_uid is None or donor_clip_path is None or destination is None:
            try:
                chosen = self._ask_animation_mod_options(project, game_path)
            except ValueError as exc:
                self._anim_mod_status(str(exc))
                self._error("Export Animation Mod (.vpk)", exc)
                return False
            if chosen is None:
                return False
            hero_uid = chosen["hero_uid"]
            donor_clip_path = chosen["donor_clip_path"]
            destination = chosen["destination"]

        target_path = Path(destination)
        self._anim_mod_status(f"Exporting Animation Mod ({target_path.name})...")

        def _work():
            return vnmclip_repack.export_stage_animation_mod(
                project,
                int(hero_uid),
                str(donor_clip_path),
                target_path,
                game_root=game_path,
                convert_to_additive=True,
            )

        def _complete(report):
            self._last_vnmclip_report = report
            has_skel = any(vnmclip_repack.is_forbidden_skeleton_path(p) for p in report.vpk_entries)
            skel_note = ".vnmskel_c excluded (verified)" if not has_skel else "WARNING: skeleton entry present"
            summary = (
                f"Exported {Path(report.output_vpk_path).name}: "
                f"{report.frame_count} frames @ {report.effective_fps:.1f} FPS, "
                f"max rot err {report.max_rotation_error_deg:.4f} deg, {skel_note}."
            )
            self._anim_mod_status(summary)
            self._log(summary)

        self._submit("Exporting animation mod (.vpk)", _work, _complete)
        return True

    def freeze_replay_moment_to_stage(self, destination=None):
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
        if getattr(self, "_saving_shot", False):
            return False
        from . import replay_lift

        chosen_filter = filter_mode
        chosen_include_scene = True if include_scene_entities is None else bool(include_scene_entities)
        if chosen_filter is None:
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
            ragdoll_var = tk.BooleanVar(dialog, value=True)
            fx_var = tk.BooleanVar(dialog, value=True)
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

                ttk.Checkbutton(
                    card,
                    text="Include death ragdolls",
                    variable=ragdoll_var,
                    style="Card.TCheckbutton",
                ).grid(row=3, column=1, sticky="w", pady=dp((6, 0)))

                ttk.Checkbutton(
                    card,
                    text="Include ability FX & bullet tracers (1:1 stock .vpcf)",
                    variable=fx_var,
                    style="Card.TCheckbutton",
                ).grid(row=4, column=1, sticky="w", pady=dp((6, 0)))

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
            chosen_include_ragdolls = bool(ragdoll_var.get())
            chosen_include_fx = bool(fx_var.get())
        else:
            chosen_include_ragdolls = True
            chosen_include_fx = True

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
                rm = getattr(project, "replay_moment", None) or {}
                lsum = rm.get("lift_summary") if isinstance(rm, dict) else None
                hero_count = int((lsum or {}).get("heroes", sum(1 for obj in project.objects if obj.is_character)))
                ragdoll_count = int((lsum or {}).get("ragdolls", 0))
                scene_count = int((lsum or {}).get("scene_entities", max(0, len(project.objects) - hero_count)))
                fx_count = int((lsum or {}).get("fx_cues", 0)) + int((lsum or {}).get("tracer_cues", 0))
                parts = [f"{hero_count} heroes"]
                if ragdoll_count:
                    parts.append(f"{ragdoll_count} ragdolls")
                if scene_count:
                    parts.append(f"{scene_count} NPCs/props")
                if fx_count:
                    parts.append(f"{fx_count} FX/tracers")
                self.status_text.set(
                    f"Lifted replay span saved to Stage ({', '.join(parts)}): {path.name}."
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
                    include_ragdolls=chosen_include_ragdolls,
                    include_fx=chosen_include_fx,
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
                    include_ragdolls=chosen_include_ragdolls,
                    include_fx=chosen_include_fx,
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
            DollyApp._adopt_loaded_project(self, result.project, result.shot_path)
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

    def _on_diagnostics_exported(self, exported: Path) -> None:
        copied = dialogs.copy_file_to_clipboard(exported)
        if copied:
            self.status_text.set(
                f"Diagnostics exported to {exported.name} (copied to clipboard — Ctrl+V in Discord)."
            )
        else:
            self.status_text.set(f"Diagnostics exported to {exported.name}.")

    def _diagnostics(self):
        path = _run_file_dialog(
            self, filedialog.asksaveasfilename, parent=self.root, title="Export diagnostics",
            defaultextension=".zip", initialfile="dolly-diagnostics.zip",
            filetypes=(("Diagnostic archive", "*.zip"),))
        if path:
            game_path = self.game_path.get().strip()
            self._submit("Exporting diagnostics",
                         lambda: self.controller.export_diagnostics(path, game_path=game_path),
                         lambda result: self._on_diagnostics_exported(Path(result or path)),
                         allow_during_picker=True)

    def _copy_diagnostics_zip(self):
        game_path = self.game_path.get().strip()
        target_dir = screenshot_ui._output_directory(self)
        target = target_dir / "dolly-diagnostics.zip"
        def _package():
            target_dir.mkdir(parents=True, exist_ok=True)
            return self.controller.export_diagnostics(target, game_path=game_path)
        self._submit("Packaging Crash ZIP",
                     _package,
                     lambda result: self._on_diagnostics_exported(Path(result or target)),
                     allow_during_picker=True)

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
        from . import editor_dispatch

        def operation():
            if self.controller.hero_take_recording_active():
                editor_dispatch.stop_and_bake_hero_take(
                    self, publish=self._publish_native_editor_state,
                )
            else:
                editor_dispatch.start_hero_take(
                    self, publish=self._publish_native_editor_state,
                )

        self._guard("Live Hero Take", operation)

    def _settle_hero_ragdoll(self):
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
                publish=self._publish_native_editor_state,
            )

        self._guard("Ragdoll Pose Settle", operation)

    def import_mocap_to_stage(self, path=None):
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
            candidate = copy.deepcopy(self.project)
            updated_tl = mocap_retarget.import_mocap_to_stage_project(
                candidate, int(actor.uid), Path(chosen), start_s=playhead, foot_lock=True,
            )
            candidate.anim_timeline = updated_tl
            self._commit_project(candidate)
            self._publish_native_editor_state()
            self.status_text.set(f"Imported mocap {Path(chosen).name} onto {actor.name or 'Hero'}.")

        self._guard("Import Mocap", operation)

    def open_moment_finder(self, *, query=""):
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

    def _active_demo_workspace(self):
        ws = getattr(self, "_demo_workspace", None)
        if ws is not None:
            return ws
        return getattr(getattr(self, "controller", None), "_demo_workspace", None)

    def _apply_recalled_render_settings(self, settings: dict) -> None:
        from . import shutter
        if settings.get("fps") and hasattr(self, "video_fps"):
            self.video_fps.set(str(int(round(float(settings["fps"])))))
        if settings.get("codec") and hasattr(self, "video_codec"):
            codec_raw = str(settings["codec"])
            codec_label = CODEC_BY_KEY[codec_raw][0] if codec_raw in CODEC_BY_KEY else codec_raw
            self.video_codec.set(codec_label)
        if "shutter_samples" in settings and hasattr(self, "video_shutter_samples"):
            sample_map = dict(zip(shutter.SAMPLES, shutter.SAMPLE_LABELS))
            self.video_shutter_samples.set(sample_map.get(int(settings["shutter_samples"]), "Off"))
        if "shutter_angle" in settings and hasattr(self, "video_shutter_angle"):
            angle_map = dict(zip(shutter.ANGLES, shutter.ANGLE_LABELS))
            self.video_shutter_angle.set(angle_map.get(int(settings["shutter_angle"]), "180°"))
        if "depth" in settings and hasattr(self, "video_depth"):
            self.video_depth.set(bool(settings["depth"]))
        if "depth_exr" in settings and hasattr(self, "video_depth_exr"):
            self.video_depth_exr.set(bool(settings["depth_exr"]))
        if "layers" in settings:
            active_layers = set(settings.get("layers") or ())
            for name, attr in (("world", "video_layer_world"),
                               ("players", "video_layer_players"),
                               ("npcs", "video_layer_npcs"),
                               ("effects", "video_layer_effects"),
                               ("sky", "video_layer_sky")):
                if hasattr(self, attr):
                    getattr(self, attr).set(name in active_layers)
        if "bundle_audio" in settings and hasattr(self, "video_game_audio"):
            self.video_game_audio.set(bool(settings["bundle_audio"]))
        if "camera_track" in settings and hasattr(self, "video_ae_camera"):
            want_track = bool(settings["camera_track"])
            usd_var = getattr(self, "video_usd_camera", None)
            hlae_var = getattr(self, "video_hlae_camera", None)
            if not want_track:
                self.video_ae_camera.set(False)
                if usd_var is not None:
                    usd_var.set(False)
                if hlae_var is not None:
                    hlae_var.set(False)
            elif not ((usd_var is not None and usd_var.get()) or (hlae_var is not None and hlae_var.get())):
                self.video_ae_camera.set(True)
        for sync_name in ("_sync_depth_controls", "_sync_layer_controls"):
            sync_fn = getattr(self, sync_name, None)
            if callable(sync_fn):
                try:
                    sync_fn()
                except Exception:
                    pass
        publish_fn = getattr(self, "_publish_native_editor_state", None)
        if callable(publish_fn):
            publish_fn()

    def _record_completed_render_take(self, status=None, *, base=None) -> bool:
        spec = getattr(self, "_pending_render_take_spec", None)
        if not spec:
            return False
        self._pending_render_take_spec = None
        from . import render_history
        entry_data = dict(spec)
        if base is not None and getattr(base, "path", None) is not None:
            entry_data["output_path"] = str(base.path)
        elif getattr(getattr(self, "video_export", None), "output_path", None) is not None:
            entry_data["output_path"] = str(self.video_export.output_path)
        if isinstance(status, dict):
            w, h = status.get("width"), status.get("height")
            if isinstance(w, int) and isinstance(h, int) and w > 0 and h > 0:
                entry_data["resolution"] = f"{w}x{h}"
        try:
            entry = render_history.sanitize_entry(entry_data)
        except ValueError:
            LOG.debug("Skipping invalid render history entry: %r", entry_data)
            return False
        ctrl = getattr(self, "controller", None)
        recorder = getattr(ctrl, "record_demo_render_take", None) if ctrl is not None else None
        if callable(recorder):
            try:
                if recorder(entry):
                    return True
            except Exception:  # noqa: BLE001 - history recording must never fail an export
                LOG.debug("Could not persist render history on controller", exc_info=True)
        ws = getattr(self, "_demo_workspace", None)
        if ws is not None:
            try:
                self._demo_workspace = demo_workspace.with_render_take(ws, entry)
                return True
            except Exception:  # noqa: BLE001 - history recording must never fail an export
                LOG.debug("Could not update local render history workspace", exc_info=True)
        return False

    def open_render_history(self, *, recall_index=None):
        from . import render_history

        def operation():
            ws = self._active_demo_workspace()
            entries = list(getattr(ws, "render_history", ()) or ()) if ws is not None else []
            if not entries:
                self.status_text.set("Render Take History: no recorded takes in this workspace yet.")
                return None
            if recall_index is not None and 0 <= int(recall_index) < len(entries):
                recalled = render_history.recall_settings(entries[int(recall_index)])
                self._last_recalled_render_settings = recalled
                self._apply_recalled_render_settings(recalled)
                self.status_text.set(
                    f"Recalled render settings: {recalled.get('preset_summary') or recalled.get('codec')}."
                )
                return recalled
            latest = entries[-1]
            self.status_text.set(
                f"Render Take History: {len(entries)} saved takes (latest: {latest.preset_summary or latest.codec})."
            )
            return entries

        return self._guard("Render Take History", operation)


    def _init_collab(self):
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
        self._title()
        if "scene" in domains or "anim" in domains:
            self._native_object_cache = None
            refresh = getattr(self, "_refresh_objects", None)
            if callable(refresh):
                refresh()
        if "cameras" in domains:
            self._native_editor_config_cache = None
            self._native_camera_selected = None
            try:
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
        self._discard_asked = bool(discard_confirmed)
        # Whether controller.close has run for this close (CloseFlow.tla).
        self._close_submitted = False
        self._closing = True
        if self.playing:
            self._submit(CLOSE_STEPS[0], self.controller.stop, lambda _result: self._finish_close())
        else:
            self._finish_close()

    def _finish_close(self):
        self.playing = False
        if not getattr(self, "_discard_asked", False) and not self._allow_discard():
            self._closing = False
            return
        self._discard_asked = True
        DollyApp._clear_autosave(self)
        editor_session.close(self)
        if self._submit(CLOSE_STEPS[1], self.controller.close, lambda _result: self._destroy()):
            self._close_submitted = True
        else:
            self.root.after(100, self._retry_close)

    def _retry_close(self):
        if (self.closed or not getattr(self, "_closing", False) or not getattr(self, "_discard_asked", False)
                or getattr(self, "_close_submitted", False)):
            return
        if self.busy:
            self.root.after(100, self._retry_close)
        else:
            self._finish_close()

    def _close_after_failure(self):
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
            LOG.warning("Closing Dolly after the replay connection close failed.")
            self._destroy()
            return
        self._close_submitted = True
        if self._submit(CLOSE_STEPS[1], self.controller.close,
                        lambda _result: self._destroy()):
            return
        if self.busy:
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
    whole = max(int(round(seconds)), 0)
    return f"{whole // 60}:{whole % 60:02d}"


def _run_file_dialog(app, opener, *args, **kwargs):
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
    raised_topmost = False
    if root is not None and getattr(app, "native_editor_active", False):
        try:
            if not bool(root.attributes("-topmost")):
                root.attributes("-topmost", True)
                raised_topmost = True
        except (tk.TclError, AttributeError):
            raised_topmost = False
    try:
        return opener(*args, **kwargs)
    finally:
        if raised_topmost and root is not None:
            try:
                root.attributes("-topmost", False)
            except (tk.TclError, AttributeError):
                pass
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
